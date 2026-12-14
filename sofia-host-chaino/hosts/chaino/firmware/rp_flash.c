/* A/B Flash slot manager: isolated header page (+0..255), .sfc body (+256..),
   4 KB sector-buffered erase/program, full XIP CRC-32 verify before atomic header commit. */
#include <string.h>
#include "rp_crc.h"
#include "rp_flash.h"

_Static_assert(sizeof(rp_SlotHeader) == 64, "rp_SlotHeader must be exactly 64 bytes");

uint32_t rp_slot_offset(int slot_index) {
    return slot_index == 0 ? RP_SLOT_A_OFFSET : RP_SLOT_B_OFFSET;
}

static int header_valid(const rp_SlotHeader *h, uint32_t expected_host_hash) {
    uint32_t calc_hcrc;
    if (h->magic != RP_SLOT_MAGIC)
        return 0;
    if (h->format_ver != RP_SLOT_FORMAT_VER)
        return 0;
    if (h->sfc_ver != RP_SFC_FORMAT_VER)
        return 0;
    if (h->sfc_size == 0 || h->sfc_size > RP_SLOT_MAX_SFC)
        return 0;
    if (expected_host_hash != 0 && h->host_hash != expected_host_hash)
        return 0;
    calc_hcrc = rp_crc32(h, offsetof(rp_SlotHeader, header_crc32));
    if (calc_hcrc != h->header_crc32)
        return 0;
    return 1;
}

int rp_flash_validate_slot(int slot_index, uint32_t expected_host_hash, rp_SlotInfo *out) {
    uint32_t base = rp_slot_offset(slot_index);
    const uint8_t *xip = rp_hal_flash_xip_ptr(base);
    rp_SlotHeader hdr;
    const uint8_t *body;
    uint32_t body_crc;

    if (slot_index != 0 && slot_index != 1)
        return 0;
    if (xip == NULL)
        return 0;

    memcpy(&hdr, xip, sizeof hdr);
    if (!header_valid(&hdr, expected_host_hash))
        return 0;

    body = xip + RP_SLOT_BODY_OFFSET;
    body_crc = rp_crc32(body, hdr.sfc_size);
    if (body_crc != hdr.sfc_crc32)
        return 0;

    if (out != NULL) {
        out->slot_index = slot_index;
        out->flash_offset = base;
        out->hdr = hdr;
        out->xip_body = body;
    }
    return 1;
}

int rp_flash_find_best_slot(uint32_t expected_host_hash, rp_SlotInfo *out) {
    rp_SlotInfo a, b;
    int va = rp_flash_validate_slot(0, expected_host_hash, &a);
    int vb = rp_flash_validate_slot(1, expected_host_hash, &b);

    if (!va && !vb) {
        if (out != NULL) {
            memset(out, 0, sizeof *out);
            out->slot_index = -1;
        }
        return 0;
    }
    if (va && (!vb || a.hdr.seq >= b.hdr.seq)) {
        if (out != NULL)
            *out = a;
        return 1;
    }
    if (out != NULL)
        *out = b;
    return 1;
}

int rp_flash_erase_slot(int slot_index) {
    if (slot_index != 0 && slot_index != 1)
        return -1;
    return rp_hal_flash_erase_sector(rp_slot_offset(slot_index));
}

static int flush_sector(rp_UploadCtx *ctx) {
    uint32_t sector_addr = ctx->slot_offset + ctx->cur_sector * RP_FLASH_SECTOR_SIZE;
    uint32_t start_off = (ctx->cur_sector == 0) ? RP_SLOT_BODY_OFFSET : 0u;
    uint32_t end_off = ctx->sector_fill;
    uint32_t aligned_end;

    if (end_off <= start_off)
        return 0;

    if (rp_hal_flash_erase_sector(sector_addr) != 0)
        return -1;

    /* Round up to 256-byte page boundary; unused tail bytes are already 0xFF */
    aligned_end = (end_off + (RP_FLASH_PAGE_SIZE - 1u)) & ~(uint32_t)(RP_FLASH_PAGE_SIZE - 1u);
    if (aligned_end > RP_FLASH_SECTOR_SIZE)
        aligned_end = RP_FLASH_SECTOR_SIZE;

    /* For sector 0, page 0 (+0..255) is intentionally left erased (0xFF) until commit! */
    if (rp_hal_flash_program_page(sector_addr + start_off,
                                  ctx->sector_buf + start_off,
                                  aligned_end - start_off) != 0)
        return -1;

    ctx->cur_sector++;
    ctx->sector_fill = 0;
    memset(ctx->sector_buf, 0xFF, sizeof ctx->sector_buf);
    return 0;
}

int rp_upload_begin(rp_UploadCtx *ctx, uint32_t sfc_size, uint32_t sfc_crc32,
                    uint16_t sfc_ver, uint16_t flags, uint32_t host_hash) {
    rp_SlotInfo best;
    int has_best;

    if (ctx == NULL)
        return -1;
    if (sfc_size == 0 || sfc_size > RP_SLOT_MAX_SFC)
        return -2;
    if (sfc_ver != RP_SFC_FORMAT_VER)
        return -3;

    memset(ctx, 0, sizeof *ctx);
    has_best = rp_flash_find_best_slot(0, &best);
    if (has_best) {
        ctx->target_slot = (best.slot_index == 0) ? 1 : 0;
        ctx->next_seq = best.hdr.seq + 1u;
    } else {
        ctx->target_slot = 0;
        ctx->next_seq = 1u;
    }

    ctx->slot_offset = rp_slot_offset(ctx->target_slot);
    ctx->expected_size = sfc_size;
    ctx->expected_crc32 = sfc_crc32;
    ctx->expected_host_hash = host_hash;
    ctx->sfc_ver = sfc_ver;
    ctx->flags = flags;
    ctx->received = 0;
    ctx->cur_sector = 0;
    ctx->sector_fill = RP_SLOT_BODY_OFFSET; /* leave page 0 (+0..255) untouched */
    memset(ctx->sector_buf, 0xFF, sizeof ctx->sector_buf);
    ctx->active = 1;
    return 0;
}

int rp_upload_chunk(rp_UploadCtx *ctx, uint32_t offset, const uint8_t *data, size_t len) {
    size_t pos = 0;
    if (ctx == NULL || !ctx->active)
        return -1;
    if (offset != ctx->received)
        return -2; /* require sequential chunks */
    if (len > ctx->expected_size - ctx->received)
        return -3;

    while (pos < len) {
        uint32_t space = RP_FLASH_SECTOR_SIZE - ctx->sector_fill;
        size_t take = len - pos;
        if (take > space)
            take = space;
        memcpy(ctx->sector_buf + ctx->sector_fill, data + pos, take);
        ctx->sector_fill += (uint32_t)take;
        ctx->received += (uint32_t)take;
        pos += take;
        if (ctx->sector_fill == RP_FLASH_SECTOR_SIZE) {
            if (flush_sector(ctx) != 0) {
                ctx->active = 0;
                return -4;
            }
        }
    }
    return 0;
}

int rp_upload_commit(rp_UploadCtx *ctx, rp_SlotInfo *out_info) {
    const uint8_t *xip_body;
    uint32_t calc_crc;
    uint8_t page0[RP_FLASH_PAGE_SIZE];
    rp_SlotHeader hdr;

    if (ctx == NULL || !ctx->active)
        return -1;
    if (ctx->received != ctx->expected_size) {
        ctx->active = 0;
        return -2;
    }
    if (ctx->sector_fill > ((ctx->cur_sector == 0) ? RP_SLOT_BODY_OFFSET : 0u)) {
        if (flush_sector(ctx) != 0) {
            ctx->active = 0;
            return -3;
        }
    }

    /* Verify entire .sfc body directly from XIP Flash before committing header */
    xip_body = rp_hal_flash_xip_ptr(ctx->slot_offset + RP_SLOT_BODY_OFFSET);
    if (xip_body == NULL) {
        ctx->active = 0;
        return -4;
    }
    calc_crc = rp_crc32(xip_body, ctx->expected_size);
    if (calc_crc != ctx->expected_crc32) {
        ctx->active = 0;
        return -5;
    }

    /* Atomic commit: write header once into untouched page 0 (+0..255) */
    memset(&hdr, 0, sizeof hdr);
    hdr.magic = RP_SLOT_MAGIC;
    hdr.format_ver = RP_SLOT_FORMAT_VER;
    hdr.flags = ctx->flags;
    hdr.seq = ctx->next_seq;
    hdr.sfc_size = ctx->expected_size;
    hdr.sfc_crc32 = ctx->expected_crc32;
    hdr.host_hash = ctx->expected_host_hash;
    hdr.sfc_ver = ctx->sfc_ver;
    hdr.header_crc32 = rp_crc32(&hdr, offsetof(rp_SlotHeader, header_crc32));

    memset(page0, 0xFF, sizeof page0);
    memcpy(page0, &hdr, sizeof hdr);
    if (rp_hal_flash_program_page(ctx->slot_offset, page0, RP_FLASH_PAGE_SIZE) != 0) {
        ctx->active = 0;
        return -6;
    }

    ctx->active = 0;
    if (!rp_flash_validate_slot(ctx->target_slot, ctx->expected_host_hash, out_info))
        return -7;
    return 0;
}

void rp_upload_abort(rp_UploadCtx *ctx) {
    if (ctx != NULL)
        ctx->active = 0;
}

/* ---------------- A/B Persistent Board Config (Config A/B: 0x17E000 / 0x17F000) ---------------- */

_Static_assert(sizeof(rp_ConfigRecord) == 64, "rp_ConfigRecord must be exactly 64 bytes");

static int cfg_record_valid(const rp_ConfigRecord *r) {
    uint32_t calc;
    if (r->magic != RP_CFG_MAGIC || r->format_ver != RP_CFG_FORMAT_VER)
        return 0;
    if (r->i2c_addr < CH_I2C_ADDR_MIN || r->i2c_addr > CH_I2C_ADDR_MAX)
        return 0;
    calc = rp_crc32(r, offsetof(rp_ConfigRecord, crc32));
    return calc == r->crc32;
}

static int cfg_read_sector(int which, rp_ConfigRecord *out) {
    uint32_t off = which == 0 ? RP_CFG_A_OFFSET : RP_CFG_B_OFFSET;
    const uint8_t *xip = rp_hal_flash_xip_ptr(off);
    rp_ConfigRecord rec;
    if (xip == NULL)
        return 0;
    memcpy(&rec, xip, sizeof rec);
    if (!cfg_record_valid(&rec))
        return 0;
    if (out != NULL)
        *out = rec;
    return 1;
}

static volatile uint8_t g_cfg_saved_addr = (uint8_t)CH_I2C_ADDR_DEFAULT;

uint8_t rp_cfg_get_saved_addr(void) {
    return g_cfg_saved_addr;
}

uint8_t rp_cfg_load_addr(void) {
    rp_ConfigRecord a, b;
    int va = cfg_read_sector(0, &a);
    int vb = cfg_read_sector(1, &b);
    uint8_t res;
    if (!va && !vb)
        res = (uint8_t)CH_I2C_ADDR_DEFAULT;
    else if (va && (!vb || a.gen >= b.gen))
        res = a.i2c_addr;
    else
        res = b.i2c_addr;
    g_cfg_saved_addr = res;
    return res;
}

int rp_cfg_save_addr(uint8_t new_addr) {
    rp_ConfigRecord a, b, rec;
    int va, vb, target;
    uint32_t next_gen, off;
    uint8_t page[RP_FLASH_PAGE_SIZE];

    if (new_addr < CH_I2C_ADDR_MIN || new_addr > CH_I2C_ADDR_MAX)
        return -1;

    va = cfg_read_sector(0, &a);
    vb = cfg_read_sector(1, &b);
    if (va && (!vb || a.gen >= b.gen)) {
        if (a.i2c_addr == new_addr) {
            g_cfg_saved_addr = new_addr;
            return 0; /* already saved: avoid unnecessary Flash wear */
        }
        target = 1;
        next_gen = a.gen + 1u;
    } else if (vb) {
        if (b.i2c_addr == new_addr) {
            g_cfg_saved_addr = new_addr;
            return 0;
        }
        target = 0;
        next_gen = b.gen + 1u;
    } else {
        target = 0;
        next_gen = 1u;
    }

    memset(&rec, 0, sizeof rec);
    rec.magic = RP_CFG_MAGIC;
    rec.format_ver = RP_CFG_FORMAT_VER;
    rec.i2c_addr = new_addr;
    rec.gen = next_gen;
    rec.crc32 = rp_crc32(&rec, offsetof(rp_ConfigRecord, crc32));

    memset(page, 0xFF, sizeof page);
    memcpy(page, &rec, sizeof rec);

    off = target == 0 ? RP_CFG_A_OFFSET : RP_CFG_B_OFFSET;
    if (rp_hal_flash_cfg_erase_sector(off) != 0)
        return -1;
    if (rp_hal_flash_cfg_program_page(off, page, sizeof page) != 0)
        return -1;

    /* Verify written record via XIP */
    if (!cfg_read_sector(target, &a) || a.i2c_addr != new_addr || a.gen != next_gen)
        return -1;
    g_cfg_saved_addr = new_addr;
    return 0;
}
