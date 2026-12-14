/* A/B Flash slot storage with isolated 256 B header page for atomic NOR commits. */
#ifndef RP_FLASH_H
#define RP_FLASH_H

#include <stddef.h>
#include <stdint.h>
#include "rp_hal.h"

#define RP_SLOT_MAGIC        0x4C534653u /* "SFSL" little-endian */
#define RP_SLOT_FORMAT_VER   1u
#define RP_SFC_FORMAT_VER    4u
#define RP_SLOT_FLAG_AUTORUN 1u
#define RP_SLOT_BODY_OFFSET  RP_FLASH_PAGE_SIZE /* 256: header isolated in page 0 */
#define RP_SLOT_MAX_SFC      (RP_SLOT_SIZE - RP_SLOT_BODY_OFFSET)

typedef struct rp_SlotHeader {
    uint32_t magic;        /* RP_SLOT_MAGIC */
    uint16_t format_ver;   /* RP_SLOT_FORMAT_VER (1) */
    uint16_t flags;        /* bit 0: autorun */
    uint32_t seq;          /* monotonically increasing generation */
    uint32_t sfc_size;     /* .sfc byte length */
    uint32_t sfc_crc32;    /* CRC-32 of .sfc body */
    uint32_t host_hash;    /* expected host_api_hash */
    uint16_t sfc_ver;      /* expected .sfc format version (4) */
    uint8_t  reserved[34]; /* 0 padded */
    uint32_t header_crc32; /* CRC-32 of first 60 bytes */
} rp_SlotHeader;

typedef struct rp_SlotInfo {
    int slot_index;        /* 0 = Slot A, 1 = Slot B, -1 = none */
    uint32_t flash_offset; /* Slot A or Slot B base offset */
    rp_SlotHeader hdr;
    const uint8_t *xip_body;
} rp_SlotInfo;

typedef struct rp_UploadCtx {
    int active;
    int target_slot;       /* 0 = A, 1 = B */
    uint32_t slot_offset;
    uint32_t next_seq;
    uint32_t expected_size;
    uint32_t expected_crc32;
    uint32_t expected_host_hash;
    uint16_t sfc_ver;
    uint16_t flags;
    uint32_t received;     /* body bytes accepted so far */
    uint32_t cur_sector;   /* sector index relative to slot_offset (0, 1, ...) */
    uint32_t sector_fill;  /* bytes filled in sector_buf relative to sector start */
    uint8_t  sector_buf[RP_FLASH_SECTOR_SIZE];
} rp_UploadCtx;

uint32_t rp_slot_offset(int slot_index);
int rp_flash_validate_slot(int slot_index, uint32_t expected_host_hash, rp_SlotInfo *out);
int rp_flash_find_best_slot(uint32_t expected_host_hash, rp_SlotInfo *out);
int rp_flash_erase_slot(int slot_index);

int rp_upload_begin(rp_UploadCtx *ctx, uint32_t sfc_size, uint32_t sfc_crc32,
                    uint16_t sfc_ver, uint16_t flags, uint32_t host_hash);
int rp_upload_chunk(rp_UploadCtx *ctx, uint32_t offset, const uint8_t *data, size_t len);
int rp_upload_commit(rp_UploadCtx *ctx, rp_SlotInfo *out_info);
void rp_upload_abort(rp_UploadCtx *ctx);

/* A/B persistent board config sectors (Config A: 0x17E000, Config B: 0x17F000) */
#define RP_CFG_MAGIC      0x47464343u /* "CCFG" little-endian */
#define RP_CFG_FORMAT_VER 1u

typedef struct rp_ConfigRecord {
    uint32_t magic;        /* RP_CFG_MAGIC */
    uint16_t format_ver;   /* RP_CFG_FORMAT_VER (1) */
    uint8_t  i2c_addr;     /* 0x08..0x77 (default 0x40) */
    uint8_t  reserved0;
    uint32_t gen;          /* monotonically increasing generation */
    uint8_t  reserved[48]; /* 0 padded */
    uint32_t crc32;        /* CRC-32 of first 60 bytes */
} rp_ConfigRecord;

uint8_t rp_cfg_load_addr(void);
uint8_t rp_cfg_get_saved_addr(void); /* latest persisted addr in Flash (updated by rp_cfg_save_addr) */
int rp_cfg_save_addr(uint8_t new_addr);

#endif
