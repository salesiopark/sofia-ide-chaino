/* Sofia 'oled' host module implementation (included by rp_host.c).
   Implements oled.Oled, Display, Shape, Rect, Circle, RoundRect, Polygon, Line,
   Text, DotMap, Group with board-scoped static object registry (32-bit generation
   handles, explicit sf_unref() lifecycle, zero VM access in rp_host_reset_ex()). */

#include "chaino_oled_engine.h"

#define CH_MAGIC_OLED_OBJ   0x43484F4Cu
#define CH_MAX_OLED_BOARDS  4u
#define CH_OLED_REG_NONE    0xFFu

typedef struct ch_OledObjData {
    uint32_t magic;
    uint8_t  state;
    uint8_t  addr;
    uint8_t  kind;
    uint8_t  board_slot;
    uint8_t  reg_idx;
    uint8_t  pad[3];
    uint32_t handle;
    int      self_ref;
} ch_OledObjData;

typedef struct ch_OledRegEntry {
    uint8_t         used;
    uint8_t         parent_idx;
    uint8_t         first_child;
    uint8_t         next_sibling;
    uint32_t        handle;
    int             self_ref;
    ch_OledObjData *obj_ptr;
} ch_OledRegEntry;

typedef struct ch_OledBoardSlot {
    uint8_t         used;
    uint8_t         addr;
    uint8_t         tx_seq;
    uint8_t         root_head;
    ch_OledRegEntry entries[CH_OLED_MAX_OBJS];
} ch_OledBoardSlot;

static ch_OledBoardSlot g_oled_boards[CH_MAX_OLED_BOARDS];

/* Called from rp_host_reset_ex() AFTER sf_close(S): touches ONLY static tables + local HW */
static void oled_host_reset(void) {
    chaino_oled_reset(1);
    memset(g_oled_boards, 0, sizeof(g_oled_boards));
}

/* ---------------- Board & Registry Helpers ---------------- */

static ch_BoardData *extract_oled_board_arg(sf_Call *c, int arg_idx, const char *cls_name) {
    sf_Value v = sf_arg(c, arg_idx);
    void *raw = sf_objdata(v);
    if (!raw) {
        sf_argerror(c, arg_idx, "must be an oled.Oled instance (use oled.%s(...))", cls_name);
    }
    uint32_t magic = 0;
    memcpy(&magic, raw, sizeof(magic));
    if (magic != CH_MAGIC_BOARD) {
        sf_argerror(c, arg_idx, "must be an oled.Oled instance (use oled.%s(...))", cls_name);
    }
    ch_BoardData *b = (ch_BoardData *)raw;
    if (b->state != RP_OBJ_ACTIVE) {
        sf_error(c, "Oled board is closed");
    }
    if ((b->caps & CH_CAP_OLED) == 0u || b->oled_slot >= CH_MAX_OLED_BOARDS ||
        !g_oled_boards[b->oled_slot].used) {
        sf_argerror(c, arg_idx, "board is not an active oled.Oled instance");
    }
    return b;
}

static ch_BoardData *require_oled_board(sf_Call *c) {
    ch_BoardData *b = (ch_BoardData *)sf_data(c);
    if (!b || b->magic != CH_MAGIC_BOARD || b->state != RP_OBJ_ACTIVE ||
        (b->caps & CH_CAP_OLED) == 0u || b->oled_slot >= CH_MAX_OLED_BOARDS ||
        !g_oled_boards[b->oled_slot].used) {
        sf_error(c, "Oled board is closed");
    }
    return b;
}

static ch_OledObjData *require_oled_obj(sf_Call *c) {
    ch_OledObjData *d = (ch_OledObjData *)sf_data(c);
    if (!d || d->magic != CH_MAGIC_OLED_OBJ || d->state != RP_OBJ_ACTIVE ||
        d->board_slot >= CH_MAX_OLED_BOARDS || !g_oled_boards[d->board_slot].used) {
        sf_error(c, "OLED Display object is removed or its Oled board is closed");
    }
    return d;
}

static uint8_t *reg_head_ptr(ch_OledBoardSlot *bs, uint8_t parent_idx) {
    return (parent_idx == CH_OLED_REG_NONE) ? &bs->root_head : &bs->entries[parent_idx].first_child;
}

static void reg_unlink(ch_OledBoardSlot *bs, uint8_t idx) {
    uint8_t *cur = reg_head_ptr(bs, bs->entries[idx].parent_idx);
    while (*cur != CH_OLED_REG_NONE) {
        if (*cur == idx) {
            *cur = bs->entries[idx].next_sibling;
            bs->entries[idx].next_sibling = CH_OLED_REG_NONE;
            bs->entries[idx].parent_idx = CH_OLED_REG_NONE;
            return;
        }
        cur = &bs->entries[*cur].next_sibling;
    }
    bs->entries[idx].next_sibling = CH_OLED_REG_NONE;
    bs->entries[idx].parent_idx = CH_OLED_REG_NONE;
}

static void reg_append(ch_OledBoardSlot *bs, uint8_t parent_idx, uint8_t idx) {
    uint8_t *cur = reg_head_ptr(bs, parent_idx);
    while (*cur != CH_OLED_REG_NONE) {
        cur = &bs->entries[*cur].next_sibling;
    }
    *cur = idx;
    bs->entries[idx].parent_idx = parent_idx;
    bs->entries[idx].next_sibling = CH_OLED_REG_NONE;
}

static void reg_prepend(ch_OledBoardSlot *bs, uint8_t parent_idx, uint8_t idx) {
    uint8_t *head = reg_head_ptr(bs, parent_idx);
    bs->entries[idx].next_sibling = *head;
    *head = idx;
    bs->entries[idx].parent_idx = parent_idx;
}

static void reg_remove_recursive(sf_State *S, ch_OledBoardSlot *bs, uint8_t idx) {
    if (idx >= CH_OLED_MAX_OBJS || !bs->entries[idx].used) return;
    while (bs->entries[idx].first_child != CH_OLED_REG_NONE) {
        reg_remove_recursive(S, bs, bs->entries[idx].first_child);
    }
    reg_unlink(bs, idx);
    ch_OledRegEntry *e = &bs->entries[idx];
    ch_OledObjData *obj = e->obj_ptr;
    int ref = e->self_ref;
    e->used = 0u;
    e->handle = 0u;
    e->self_ref = 0;
    e->obj_ptr = NULL;
    if (obj && obj->magic == CH_MAGIC_OLED_OBJ) {
        obj->state = RP_OBJ_CLOSED;
        obj->self_ref = 0;
    }
    if (ref != 0) sf_unref(S, ref);
}

static void reg_clear_all(sf_State *S, ch_OledBoardSlot *bs) {
    while (bs->root_head != CH_OLED_REG_NONE) {
        reg_remove_recursive(S, bs, bs->root_head);
    }
    /* Defensive sweep for any stray entry */
    for (uint8_t i = 0u; i < CH_OLED_MAX_OBJS; i++) {
        if (bs->entries[i].used) reg_remove_recursive(S, bs, i);
    }
}

/* ---------------- Value Parsing & Return Helpers ---------------- */

static uint8_t parse_oled_color_val(sf_Call *c, int arg_idx, sf_Value v, int allow_nil) {
    int t = sf_type(v);
    if (t == SF_TYPE_NIL) {
        if (allow_nil) return CH_OLED_COL_NONE;
        sf_argerror(c, arg_idx, "color must be 1, 0, true, or false");
    }
    if (t == SF_TYPE_BOOL) {
        return sf_istrue(v) ? CH_OLED_COL_ON : CH_OLED_COL_OFF;
    }
    if (t == SF_TYPE_NUM) {
        double n = sf_tonumber(v);
        if (n == 0.0) return CH_OLED_COL_OFF;
        if (n == 1.0) return CH_OLED_COL_ON;
        sf_argerror(c, arg_idx, "color number must be 0 or 1");
    }
    sf_argerror(c, arg_idx, "color must be 1, 0, true, false%s", allow_nil ? ", or nil" : "");
}

static uint8_t parse_oled_color_opt(sf_Call *c, int arg_idx, uint8_t def_col, int allow_nil) {
    if (sf_nargs(c) <= arg_idx) return def_col;
    return parse_oled_color_val(c, arg_idx, sf_arg(c, arg_idx), allow_nil);
}

static void ret_oled_color(sf_Call *c, uint8_t col) {
    if (col == CH_OLED_COL_ON) sf_retnum(c, 1.0);
    else if (col == CH_OLED_COL_OFF) sf_retnum(c, 0.0);
    else sf_retnil(c);
}

static float check_finite_f32(sf_Call *c, int arg_idx, double v) {
    if (isnan(v) || isinf(v)) sf_argerror(c, arg_idx, "must be a finite number");
    return (float)v;
}

static int16_t check_i16_range(sf_Call *c, int arg_idx, int64_t v, int16_t lo, int16_t hi) {
    if (v < (int64_t)lo || v > (int64_t)hi) {
        sf_argerror(c, arg_idx, "must be from %d to %d", (int)lo, (int)hi);
    }
    return (int16_t)v;
}

/* ---------------- Local / Remote Dispatch Wrappers ---------------- */

static void oled_do_config(sf_Call *c, uint8_t addr, uint8_t mask,
                           const ch_OledConfig *inc, ch_OledConfig *outc, uint8_t *out_cnt) {
    if (addr == 0u) {
        char err[128];
        if (chaino_oled_config(mask, inc, outc, rp_hal_micros(), err, sizeof(err)) != 0) {
            sf_error(c, "%s", err);
        }
        if (out_cnt) *out_cnt = chaino_oled_count();
        chaino_oled_service(rp_hal_micros());
        return;
    }
    uint8_t pl[5] = {
        mask,
        inc ? inc->fps : 0u,
        inc ? inc->bg : 0u,
        inc ? inc->contrast : 0u,
        inc ? inc->flags : 0u
    };
    ch_Frame resp;
    rpc_or_error(c, addr, CH_OP_OLED_CONFIG, pl, 5u, &resp, 0u);
    if (resp.len < 5u) sf_error(c, "node 0x%02X: invalid OLED_CONFIG response", addr);
    if (outc) {
        outc->fps = resp.payload[0];
        outc->bg = resp.payload[1];
        outc->contrast = resp.payload[2];
        outc->flags = resp.payload[3];
    }
    if (out_cnt) *out_cnt = resp.payload[4];
}

static void oled_do_xform(sf_Call *c, ch_OledObjData *d, uint8_t mask, const float vals[7]) {
    if (d->addr == 0u) {
        char err[128];
        if (chaino_oled_obj_set_xform(d->handle, mask, vals, err, sizeof(err)) != 0) {
            sf_error(c, "%s", err);
        }
        chaino_oled_service(rp_hal_micros());
        return;
    }
    uint8_t pl[34];
    rp_put_u32(pl + 0, d->handle);
    pl[4] = mask;
    pl[5] = 0u;
    for (int i = 0; i < 7; i++) chaino_put_f32(pl + 6 + i * 4, vals[i]);
    rpc_or_error(c, d->addr, CH_OP_OLED_OBJ_XFORM, pl, 34u, NULL, 0u);
}

static void oled_do_style(sf_Call *c, ch_OledObjData *d, uint16_t mask,
                          uint8_t fill, uint8_t line_col, uint8_t line_w, uint8_t st_flags,
                          uint8_t font_id, uint8_t font_scale, int8_t line_sp,
                          int16_t p0, int16_t p1, int16_t p2, int16_t p3) {
    if (d->addr == 0u) {
        char err[128];
        if (chaino_oled_obj_set_style(d->handle, mask, fill, line_col, line_w, st_flags,
                                      font_id, font_scale, line_sp, p0, p1, p2, p3,
                                      err, sizeof(err)) != 0) {
            sf_error(c, "%s", err);
        }
        chaino_oled_service(rp_hal_micros());
        return;
    }
    uint8_t pl[22];
    rp_put_u32(pl + 0, d->handle);
    rp_put_u16(pl + 4, mask);
    pl[6]  = fill;
    pl[7]  = line_col;
    pl[8]  = line_w;
    pl[9]  = st_flags;
    pl[10] = font_id;
    pl[11] = font_scale;
    pl[12] = (uint8_t)line_sp;
    pl[13] = 0u;
    rp_put_u16(pl + 14, (uint16_t)p0);
    rp_put_u16(pl + 16, (uint16_t)p1);
    rp_put_u16(pl + 18, (uint16_t)p2);
    rp_put_u16(pl + 20, (uint16_t)p3);
    rpc_or_error(c, d->addr, CH_OP_OLED_OBJ_STYLE, pl, 22u, NULL, 0u);
}

static void oled_do_motion(sf_Call *c, ch_OledObjData *d, uint8_t mask,
                           float dx, float dy, float drot, float bsec, uint32_t bcnt) {
    if (d->addr == 0u) {
        char err[128];
        if (chaino_oled_obj_set_motion(d->handle, mask, dx, dy, drot, bsec, bcnt,
                                       err, sizeof(err)) != 0) {
            sf_error(c, "%s", err);
        }
        chaino_oled_service(rp_hal_micros());
        return;
    }
    uint8_t pl[26];
    rp_put_u32(pl + 0, d->handle);
    pl[4] = mask;
    pl[5] = 0u;
    chaino_put_f32(pl + 6, dx);
    chaino_put_f32(pl + 10, dy);
    chaino_put_f32(pl + 14, drot);
    chaino_put_f32(pl + 18, bsec);
    rp_put_u32(pl + 22, bcnt);
    rpc_or_error(c, d->addr, CH_OP_OLED_OBJ_MOTION, pl, 26u, NULL, 0u);
}

static void oled_do_data_chunked(sf_Call *c, ch_OledObjData *d, uint8_t subop,
                                 const uint8_t *bytes, size_t total_len) {
    ch_OledBoardSlot *bs = &g_oled_boards[d->board_slot];
    uint8_t tx_id = ++bs->tx_seq;
    if (tx_id == 0u) tx_id = ++bs->tx_seq;

    if (d->addr == 0u) {
        char err[128];
        if (total_len == 0u) {
            if (chaino_oled_obj_data(d->handle, tx_id, subop, 0u, 0u, NULL, 0u, err, sizeof(err)) != 0)
                sf_error(c, "%s", err);
            return;
        }
        size_t off = 0u;
        while (off < total_len) {
            size_t chunk = total_len - off;
            if (chunk > 38u) chunk = 38u;
            uint8_t fl = (off + chunk < total_len) ? CH_OLED_DATA_FLAG_MORE : 0u;
            if (chaino_oled_obj_data(d->handle, tx_id, subop, fl, (uint16_t)off,
                                     bytes + off, (uint8_t)chunk, err, sizeof(err)) != 0) {
                sf_error(c, "%s", err);
            }
            off += chunk;
        }
        chaino_oled_service(rp_hal_micros());
        return;
    }

    size_t off = 0u;
    do {
        size_t chunk = (total_len > off) ? (total_len - off) : 0u;
        if (chunk > 38u) chunk = 38u;
        uint8_t fl = (off + chunk < total_len) ? CH_OLED_DATA_FLAG_MORE : 0u;
        uint8_t pl[48];
        rp_put_u32(pl + 0, d->handle);
        pl[4] = tx_id;
        pl[5] = subop;
        pl[6] = fl;
        rp_put_u16(pl + 7, (uint16_t)off);
        pl[9] = (uint8_t)chunk;
        if (chunk > 0u) memcpy(pl + 10, bytes + off, chunk);
        rpc_or_error(c, d->addr, CH_OP_OLED_OBJ_DATA, pl, (uint8_t)(10u + chunk), NULL, 0u);
        off += chunk;
    } while (off < total_len);
}

static uint8_t oled_do_get(sf_Call *c, ch_OledObjData *d, uint8_t query,
                           int16_t arg0, int16_t arg1, uint8_t out_buf[CH_PAYLOAD_MAX]) {
    if (d->addr == 0u) {
        chaino_oled_service(rp_hal_micros());
        uint8_t olen = 0u;
        char err[128];
        if (chaino_oled_obj_get(d->handle, query, arg0, arg1, out_buf, &olen, err, sizeof(err)) != 0) {
            sf_error(c, "%s", err);
        }
        return olen;
    }
    uint8_t pl[9];
    rp_put_u32(pl + 0, d->handle);
    pl[4] = query;
    rp_put_u16(pl + 5, (uint16_t)arg0);
    rp_put_u16(pl + 7, (uint16_t)arg1);
    ch_Frame resp;
    rpc_or_error(c, d->addr, CH_OP_OLED_OBJ_GET, pl, 9u, &resp, 0u);
    if (resp.len > 0u) memcpy(out_buf, resp.payload, resp.len);
    return resp.len;
}

static ch_OledObjData *oled_obj_create_common(sf_Call *c, ch_BoardData *b, uint8_t kind,
                                              uint8_t color, int16_t p0, int16_t p1,
                                              int16_t p2, int16_t p3) {
    ch_OledObjData *d = (ch_OledObjData *)sf_data(c);
    if (!d) sf_error(c, "internal error: missing OLED Display data");
    if (d->state != RP_OBJ_UNINIT) sf_error(c, "OLED Display object is already initialized");

    ch_OledBoardSlot *bs = &g_oled_boards[b->oled_slot];
    uint8_t ridx = CH_OLED_REG_NONE;
    for (uint8_t i = 0u; i < CH_OLED_MAX_OBJS; i++) {
        if (!bs->entries[i].used) { ridx = i; break; }
    }
    if (ridx == CH_OLED_REG_NONE) {
        sf_error(c, "too many OLED objects on this board (max %u)", CH_OLED_MAX_OBJS);
    }

    int self_ref = sf_ref(sf_state(c), sf_self(c));
    if (self_ref == 0) sf_error(c, "out of memory");

    uint32_t handle = 0u;
    if (b->addr == 0u) {
        char err[128];
        if (chaino_oled_obj_new(kind, color, p0, p1, p2, p3, &handle, err, sizeof(err)) != 0) {
            sf_unref(sf_state(c), self_ref);
            sf_error(c, "%s", err);
        }
    } else {
        uint8_t pl[10];
        pl[0] = kind;
        pl[1] = color;
        rp_put_u16(pl + 2, (uint16_t)p0);
        rp_put_u16(pl + 4, (uint16_t)p1);
        rp_put_u16(pl + 6, (uint16_t)p2);
        rp_put_u16(pl + 8, (uint16_t)p3);
        ch_Frame resp;
        char err[128];
        if (chaino_master_rpc(b->addr, CH_OP_OLED_OBJ_NEW, g_vm_session_id,
                              pl, 10u, &resp, 0u, err, sizeof(err)) != 0) {
            sf_unref(sf_state(c), self_ref);
            sf_error(c, "%s", err);
        }
        if (resp.len < 4u) {
            sf_unref(sf_state(c), self_ref);
            sf_error(c, "node 0x%02X: invalid OLED_OBJ_NEW response", b->addr);
        }
        handle = rp_get_u32(resp.payload);
    }

    d->magic = CH_MAGIC_OLED_OBJ;
    d->state = RP_OBJ_ACTIVE;
    d->addr = b->addr;
    d->kind = kind;
    d->board_slot = b->oled_slot;
    d->reg_idx = ridx;
    d->handle = handle;
    d->self_ref = self_ref;

    bs->entries[ridx].used = 1u;
    bs->entries[ridx].parent_idx = CH_OLED_REG_NONE;
    bs->entries[ridx].first_child = CH_OLED_REG_NONE;
    bs->entries[ridx].next_sibling = CH_OLED_REG_NONE;
    bs->entries[ridx].handle = handle;
    bs->entries[ridx].self_ref = self_ref;
    bs->entries[ridx].obj_ptr = d;
    reg_append(bs, CH_OLED_REG_NONE, ridx);
    return d;
}

/* ---------------- oled.Oled Board Class ---------------- */

static void ch_oled_init(sf_Call *c) {
    ch_BoardData *b = (ch_BoardData *)sf_data(c);
    if (!b) sf_error(c, "internal error: missing Oled board data");
    if (b->state != RP_OBJ_UNINIT) sf_error(c, "Oled board is already initialized");

    uint8_t addr = 0u;
    if (sf_nargs(c) >= 1 && !sf_isnil(c, 0)) {
        addr = (uint8_t)check_i2c_addr(c, 0, sf_int(c, 0), 1);
    }
#if !CH_HAS_LOCAL_OLED
    if (addr == 0u) {
        sf_error(c, "this board has no local OLED hardware; pass an I2C address like oled.Oled(0x41)");
    }
#endif

    uint8_t slot = CH_OLED_REG_NONE;
    for (uint8_t i = 0u; i < CH_MAX_OLED_BOARDS; i++) {
        if (!g_oled_boards[i].used) { slot = i; break; }
    }
    if (slot == CH_OLED_REG_NONE) {
        sf_error(c, "too many active Oled instances (max %u)", CH_MAX_OLED_BOARDS);
    }

    /* Base Chaino init (validates/opens I2C session for remote nodes) */
    board_init_impl(c, CH_BOARD_KIND_OLED, CH_CAP_OLED);
    b->oled_slot = slot;

    if (addr == 0u) {
        chaino_oled_open();
    } else {
        ch_Frame resp;
        char err[128];
        if (chaino_master_rpc(addr, CH_OP_OLED_OPEN, g_vm_session_id, NULL, 0u, &resp, 0u,
                              err, sizeof(err)) != 0) {
            b->state = RP_OBJ_CLOSED;
            b->oled_slot = CH_OLED_REG_NONE;
            sf_error(c, "%s", err);
        }
        remote_dev_inc(addr);
    }

    memset(&g_oled_boards[slot], 0, sizeof(g_oled_boards[slot]));
    g_oled_boards[slot].used = 1u;
    g_oled_boards[slot].addr = addr;
    g_oled_boards[slot].root_head = CH_OLED_REG_NONE;
}

static void ch_oled_close(sf_Call *c) {
    ch_BoardData *b = (ch_BoardData *)sf_data(c);
    if (!b || b->magic != CH_MAGIC_BOARD || b->state != RP_OBJ_ACTIVE) return;
    if ((b->caps & CH_CAP_OLED) != 0u && b->oled_slot < CH_MAX_OLED_BOARDS &&
        g_oled_boards[b->oled_slot].used) {
        ch_OledBoardSlot *bs = &g_oled_boards[b->oled_slot];
        reg_clear_all(sf_state(c), bs);
        if (b->addr == 0u) {
            chaino_oled_close();
        } else {
            char err[64];
            (void)chaino_master_rpc(b->addr, CH_OP_OLED_CLOSE, g_vm_session_id,
                                    NULL, 0u, NULL, 0u, err, sizeof(err));
            remote_dev_dec(b->addr);
        }
        bs->used = 0u;
    }
    b->oled_slot = CH_OLED_REG_NONE;
    b->state = RP_OBJ_CLOSED;
}

static void ch_oled_width(sf_Call *c)  { (void)require_oled_board(c); sf_retnum(c, (double)CH_OLED_WIDTH); }
static void ch_oled_height(sf_Call *c) { (void)require_oled_board(c); sf_retnum(c, (double)CH_OLED_HEIGHT); }

static void ch_oled_setfps(sf_Call *c) {
    ch_BoardData *b = require_oled_board(c);
    int16_t fps = check_i16_range(c, 0, sf_int(c, 0), 0, (int16_t)CH_OLED_MAX_FPS);
    ch_OledConfig inc = { (uint8_t)fps, 0, 0, 0 };
    oled_do_config(c, b->addr, CH_OLED_CFG_FPS, &inc, NULL, NULL);
    sf_ret(c, sf_self(c));
}
static void ch_oled_getfps(sf_Call *c) {
    ch_BoardData *b = require_oled_board(c);
    ch_OledConfig outc;
    oled_do_config(c, b->addr, 0u, NULL, &outc, NULL);
    sf_retnum(c, (double)outc.fps);
}
static void ch_oled_setbg(sf_Call *c) {
    ch_BoardData *b = require_oled_board(c);
    uint8_t col = parse_oled_color_val(c, 0, sf_arg(c, 0), 0);
    ch_OledConfig inc = { 0, col, 0, 0 };
    oled_do_config(c, b->addr, CH_OLED_CFG_BG, &inc, NULL, NULL);
    sf_ret(c, sf_self(c));
}
static void ch_oled_getbg(sf_Call *c) {
    ch_BoardData *b = require_oled_board(c);
    ch_OledConfig outc;
    oled_do_config(c, b->addr, 0u, NULL, &outc, NULL);
    sf_retnum(c, (double)outc.bg);
}
static void ch_oled_setcontrast(sf_Call *c) {
    ch_BoardData *b = require_oled_board(c);
    double r = check_unit_ratio(c, 0, sf_num(c, 0));
    ch_OledConfig inc = { 0, 0, (uint8_t)floor(r * 255.0 + 0.5), 0 };
    oled_do_config(c, b->addr, CH_OLED_CFG_CONTRAST, &inc, NULL, NULL);
    sf_ret(c, sf_self(c));
}
static void ch_oled_setinvert(sf_Call *c) {
    ch_BoardData *b = require_oled_board(c);
    ch_OledConfig inc = { 0, 0, 0, sf_bool(c, 0) ? CH_OLED_FLAG_INVERT : 0u };
    oled_do_config(c, b->addr, CH_OLED_CFG_INVERT, &inc, NULL, NULL);
    sf_ret(c, sf_self(c));
}
static void ch_oled_setrotation(sf_Call *c) {
    ch_BoardData *b = require_oled_board(c);
    int64_t deg = sf_int(c, 0);
    if (deg != 0 && deg != 180) sf_argerror(c, 0, "rotation must be 0 or 180");
    ch_OledConfig inc = { 0, 0, 0, (deg == 180) ? CH_OLED_FLAG_ROT180 : 0u };
    oled_do_config(c, b->addr, CH_OLED_CFG_ROT180, &inc, NULL, NULL);
    sf_ret(c, sf_self(c));
}
static void ch_oled_setpower(sf_Call *c) {
    ch_BoardData *b = require_oled_board(c);
    ch_OledConfig inc = { 0, 0, 0, sf_bool(c, 0) ? CH_OLED_FLAG_POWER : 0u };
    oled_do_config(c, b->addr, CH_OLED_CFG_POWER, &inc, NULL, NULL);
    sf_ret(c, sf_self(c));
}
static void ch_oled_freeze(sf_Call *c) {
    ch_BoardData *b = require_oled_board(c);
    ch_OledConfig inc = { 0, 0, 0, sf_bool(c, 0) ? CH_OLED_FLAG_FREEZE : 0u };
    oled_do_config(c, b->addr, CH_OLED_CFG_FREEZE, &inc, NULL, NULL);
    sf_ret(c, sf_self(c));
}
static void ch_oled_flush(sf_Call *c) {
    ch_BoardData *b = require_oled_board(c);
    if (b->addr == 0u) chaino_oled_flush(rp_hal_micros());
    else rpc_or_error(c, b->addr, CH_OP_OLED_FLUSH, NULL, 0u, NULL, 0u);
    sf_ret(c, sf_self(c));
}
static void ch_oled_clear(sf_Call *c) {
    ch_BoardData *b = require_oled_board(c);
    reg_clear_all(sf_state(c), &g_oled_boards[b->oled_slot]);
    if (b->addr == 0u) {
        chaino_oled_clear();
        chaino_oled_service(rp_hal_micros());
    } else {
        rpc_or_error(c, b->addr, CH_OP_OLED_CLEAR, NULL, 0u, NULL, 0u);
    }
    sf_ret(c, sf_self(c));
}
static void ch_oled_getcount(sf_Call *c) {
    ch_BoardData *b = require_oled_board(c);
    uint8_t cnt = 0u;
    oled_do_config(c, b->addr, 0u, NULL, NULL, &cnt);
    sf_retnum(c, (double)cnt);
}

/* Oled factory methods */
static void ch_oled_fac_rect(sf_Call *c)      { hana_factory_call(c, "oled.Rect"); }
static void ch_oled_fac_circle(sf_Call *c)    { hana_factory_call(c, "oled.Circle"); }
static void ch_oled_fac_roundrect(sf_Call *c) { hana_factory_call(c, "oled.RoundRect"); }
static void ch_oled_fac_polygon(sf_Call *c)   { hana_factory_call(c, "oled.Polygon"); }
static void ch_oled_fac_shape(sf_Call *c)     { hana_factory_call(c, "oled.Shape"); }
static void ch_oled_fac_line(sf_Call *c)      { hana_factory_call(c, "oled.Line"); }
static void ch_oled_fac_text(sf_Call *c)      { hana_factory_call(c, "oled.Text"); }
static void ch_oled_fac_dotmap(sf_Call *c)    { hana_factory_call(c, "oled.DotMap"); }
static void ch_oled_fac_group(sf_Call *c)     { hana_factory_call(c, "oled.Group"); }

/* ---------------- oled.Display Base Class ---------------- */

static void ch_disp_init(sf_Call *c) {
    sf_error(c, "oled.Display cannot be instantiated directly");
}

static void ch_disp_free(sf_State *S, void *data) {
    ch_OledObjData *d = (ch_OledObjData *)data;
    if (!d || d->magic != CH_MAGIC_OLED_OBJ) return;
    if (d->self_ref != 0) {
        int r = d->self_ref;
        d->self_ref = 0;
        sf_unref(S, r);
    }
    d->state = RP_OBJ_CLOSED;
}

static void ch_disp_setx(sf_Call *c) {
    ch_OledObjData *d = require_oled_obj(c);
    float v[7] = { check_finite_f32(c, 0, sf_num(c, 0)), 0, 0, 0, 0, 0, 0 };
    oled_do_xform(c, d, CH_OLED_XF_X, v);
    sf_ret(c, sf_self(c));
}
static void ch_disp_sety(sf_Call *c) {
    ch_OledObjData *d = require_oled_obj(c);
    float v[7] = { 0, check_finite_f32(c, 0, sf_num(c, 0)), 0, 0, 0, 0, 0 };
    oled_do_xform(c, d, CH_OLED_XF_Y, v);
    sf_ret(c, sf_self(c));
}
static void ch_disp_setxy(sf_Call *c) {
    ch_OledObjData *d = require_oled_obj(c);
    float v[7] = { check_finite_f32(c, 0, sf_num(c, 0)), check_finite_f32(c, 1, sf_num(c, 1)), 0, 0, 0, 0, 0 };
    oled_do_xform(c, d, CH_OLED_XF_X | CH_OLED_XF_Y, v);
    sf_ret(c, sf_self(c));
}
static void ch_disp_setax(sf_Call *c) {
    ch_OledObjData *d = require_oled_obj(c);
    float v[7] = { 0, 0, check_finite_f32(c, 0, sf_num(c, 0)), 0, 0, 0, 0 };
    oled_do_xform(c, d, CH_OLED_XF_AX, v);
    sf_ret(c, sf_self(c));
}
static void ch_disp_setay(sf_Call *c) {
    ch_OledObjData *d = require_oled_obj(c);
    float v[7] = { 0, 0, 0, check_finite_f32(c, 0, sf_num(c, 0)), 0, 0, 0 };
    oled_do_xform(c, d, CH_OLED_XF_AY, v);
    sf_ret(c, sf_self(c));
}
static void ch_disp_setanchor(sf_Call *c) {
    ch_OledObjData *d = require_oled_obj(c);
    float v[7] = { 0, 0, check_finite_f32(c, 0, sf_num(c, 0)), check_finite_f32(c, 1, sf_num(c, 1)), 0, 0, 0 };
    oled_do_xform(c, d, CH_OLED_XF_AX | CH_OLED_XF_AY, v);
    sf_ret(c, sf_self(c));
}
static void ch_disp_setrot(sf_Call *c) {
    ch_OledObjData *d = require_oled_obj(c);
    float v[7] = { 0, 0, 0, 0, check_finite_f32(c, 0, sf_num(c, 0)), 0, 0 };
    oled_do_xform(c, d, CH_OLED_XF_ROT, v);
    sf_ret(c, sf_self(c));
}
static void ch_disp_setsx(sf_Call *c) {
    ch_OledObjData *d = require_oled_obj(c);
    float v[7] = { 0, 0, 0, 0, 0, check_finite_f32(c, 0, sf_num(c, 0)), 0 };
    oled_do_xform(c, d, CH_OLED_XF_SX, v);
    sf_ret(c, sf_self(c));
}
static void ch_disp_setsy(sf_Call *c) {
    ch_OledObjData *d = require_oled_obj(c);
    float v[7] = { 0, 0, 0, 0, 0, 0, check_finite_f32(c, 0, sf_num(c, 0)) };
    oled_do_xform(c, d, CH_OLED_XF_SY, v);
    sf_ret(c, sf_self(c));
}
static void ch_disp_setscale(sf_Call *c) {
    ch_OledObjData *d = require_oled_obj(c);
    float s = check_finite_f32(c, 0, sf_num(c, 0));
    float v[7] = { 0, 0, 0, 0, 0, s, s };
    oled_do_xform(c, d, CH_OLED_XF_SX | CH_OLED_XF_SY, v);
    sf_ret(c, sf_self(c));
}

static void disp_get_xform_field(sf_Call *c, int field_idx) {
    ch_OledObjData *d = require_oled_obj(c);
    uint8_t buf[CH_PAYLOAD_MAX];
    if (oled_do_get(c, d, CH_OLED_GET_XFORM, 0, 0, buf) < 28u) {
        sf_error(c, "invalid OLED xform response");
    }
    sf_retnum(c, (double)chaino_get_f32(buf + field_idx * 4));
}
static void ch_disp_getx(sf_Call *c)  { disp_get_xform_field(c, 0); }
static void ch_disp_gety(sf_Call *c)  { disp_get_xform_field(c, 1); }
static void ch_disp_getax(sf_Call *c) { disp_get_xform_field(c, 2); }
static void ch_disp_getay(sf_Call *c) { disp_get_xform_field(c, 3); }
static void ch_disp_getrot(sf_Call *c){ disp_get_xform_field(c, 4); }
static void ch_disp_getsx(sf_Call *c) { disp_get_xform_field(c, 5); }
static void ch_disp_getsy(sf_Call *c) { disp_get_xform_field(c, 6); }

static void ch_disp_hide(sf_Call *c) {
    ch_OledObjData *d = require_oled_obj(c);
    oled_do_style(c, d, CH_OLED_ST_VISIBLE, 0, 0, 0, 0u, 0, 0, 0, 0, 0, 0, 0);
    sf_ret(c, sf_self(c));
}
static void ch_disp_show(sf_Call *c) {
    ch_OledObjData *d = require_oled_obj(c);
    oled_do_style(c, d, CH_OLED_ST_VISIBLE, 0, 0, 0, CH_OLED_STF_SHOWN, 0, 0, 0, 0, 0, 0, 0);
    sf_ret(c, sf_self(c));
}
static void ch_disp_isshown(sf_Call *c) {
    ch_OledObjData *d = require_oled_obj(c);
    uint8_t buf[CH_PAYLOAD_MAX];
    if (oled_do_get(c, d, CH_OLED_GET_STYLE, 0, 0, buf) < 20u) sf_error(c, "invalid OLED style response");
    sf_retbool(c, buf[3] != 0u);
}
static void ch_disp_tofront(sf_Call *c) {
    ch_OledObjData *d = require_oled_obj(c);
    ch_OledBoardSlot *bs = &g_oled_boards[d->board_slot];
    uint8_t par = bs->entries[d->reg_idx].parent_idx;
    reg_unlink(bs, d->reg_idx);
    reg_append(bs, par, d->reg_idx);
    oled_do_style(c, d, CH_OLED_ST_ORDER, 0, 0, 0, CH_OLED_STF_TO_FRONT, 0, 0, 0, 0, 0, 0, 0);
    sf_ret(c, sf_self(c));
}
static void ch_disp_toback(sf_Call *c) {
    ch_OledObjData *d = require_oled_obj(c);
    ch_OledBoardSlot *bs = &g_oled_boards[d->board_slot];
    uint8_t par = bs->entries[d->reg_idx].parent_idx;
    reg_unlink(bs, d->reg_idx);
    reg_prepend(bs, par, d->reg_idx);
    oled_do_style(c, d, CH_OLED_ST_ORDER, 0, 0, 0, CH_OLED_STF_TO_BACK, 0, 0, 0, 0, 0, 0, 0);
    sf_ret(c, sf_self(c));
}
static void ch_disp_remove(sf_Call *c) {
    ch_OledObjData *d = (ch_OledObjData *)sf_data(c);
    if (!d || d->magic != CH_MAGIC_OLED_OBJ || d->state != RP_OBJ_ACTIVE) return; /* idempotent */
    uint8_t addr = d->addr;
    uint32_t handle = d->handle;
    if (d->board_slot < CH_MAX_OLED_BOARDS && g_oled_boards[d->board_slot].used) {
        reg_remove_recursive(sf_state(c), &g_oled_boards[d->board_slot], d->reg_idx);
    } else {
        d->state = RP_OBJ_CLOSED;
    }
    if (addr == 0u) {
        chaino_oled_obj_remove(handle);
        chaino_oled_service(rp_hal_micros());
    } else {
        uint8_t pl[4];
        rp_put_u32(pl, handle);
        char err[64];
        (void)chaino_master_rpc(addr, CH_OP_OLED_OBJ_REMOVE, g_vm_session_id,
                                pl, 4u, NULL, 0u, err, sizeof(err));
    }
}

static void ch_disp_setdx(sf_Call *c) {
    ch_OledObjData *d = require_oled_obj(c);
    oled_do_motion(c, d, CH_OLED_MO_DX, check_finite_f32(c, 0, sf_num(c, 0)), 0, 0, 0, 0);
    sf_ret(c, sf_self(c));
}
static void ch_disp_setdy(sf_Call *c) {
    ch_OledObjData *d = require_oled_obj(c);
    oled_do_motion(c, d, CH_OLED_MO_DY, 0, check_finite_f32(c, 0, sf_num(c, 0)), 0, 0, 0);
    sf_ret(c, sf_self(c));
}
static void ch_disp_setdrot(sf_Call *c) {
    ch_OledObjData *d = require_oled_obj(c);
    oled_do_motion(c, d, CH_OLED_MO_DROT, 0, 0, check_finite_f32(c, 0, sf_num(c, 0)), 0, 0);
    sf_ret(c, sf_self(c));
}
static void ch_disp_stopmove(sf_Call *c) {
    ch_OledObjData *d = require_oled_obj(c);
    oled_do_motion(c, d, CH_OLED_MO_STOP_MOVE, 0, 0, 0, 0, 0);
    sf_ret(c, sf_self(c));
}
static void disp_get_motion_field(sf_Call *c, int idx) {
    ch_OledObjData *d = require_oled_obj(c);
    uint8_t buf[CH_PAYLOAD_MAX];
    if (oled_do_get(c, d, CH_OLED_GET_MOTION, 0, 0, buf) < 12u) sf_error(c, "invalid OLED motion response");
    sf_retnum(c, (double)chaino_get_f32(buf + idx * 4));
}
static void ch_disp_getdx(sf_Call *c)   { disp_get_motion_field(c, 0); }
static void ch_disp_getdy(sf_Call *c)   { disp_get_motion_field(c, 1); }
static void ch_disp_getdrot(sf_Call *c) { disp_get_motion_field(c, 2); }

static void ch_disp_blink(sf_Call *c) {
    ch_OledObjData *d = require_oled_obj(c);
    double secs = sf_num(c, 0);
    if (isnan(secs) || isinf(secs) || secs <= 0.0 || secs > 3600.0) {
        sf_argerror(c, 0, "blink period must be > 0 and <= 3600 seconds");
    }
    uint32_t cnt = 1u;
    if (sf_nargs(c) >= 2 && !sf_isnil(c, 1)) {
        double cv = sf_num(c, 1);
        if (isinf(cv) && cv > 0.0) cnt = 0u; /* 0 = infinite on wire */
        else if (isnan(cv) || cv < 0.0) sf_argerror(c, 1, "blink count must be >= 0 or math.HUGE");
        else if (cv == 0.0) cnt = 0u;
        else cnt = (cv > 1e9) ? 0u : (uint32_t)cv;
    }
    oled_do_motion(c, d, CH_OLED_MO_BLINK, 0, 0, 0, (float)secs, cnt);
    sf_ret(c, sf_self(c));
}
static void ch_disp_stopblink(sf_Call *c) {
    ch_OledObjData *d = require_oled_obj(c);
    oled_do_motion(c, d, CH_OLED_MO_STOP_BLK, 0, 0, 0, 0, 0);
    sf_ret(c, sf_self(c));
}

/* ---------------- oled.Shape & Subclasses ---------------- */

static size_t pack_points_list(sf_Call *c, int arg_idx, uint8_t out_bytes[CH_OLED_MAX_PTS * 4u]) {
    sf_Value lst = sf_arg(c, arg_idx);
    if (sf_type(lst) != SF_TYPE_LIST) sf_argerror(c, arg_idx, "points must be a list of {x, y} pairs");
    size_t n = sf_listlen(lst);
    if (n < 3u || n > CH_OLED_MAX_PTS) {
        sf_argerror(c, arg_idx, "Shape requires 3 to %u vertices (got %u)", CH_OLED_MAX_PTS, (unsigned)n);
    }
    for (size_t i = 0u; i < n; i++) {
        sf_Value pt = sf_listget(lst, i);
        if (sf_type(pt) != SF_TYPE_LIST || sf_listlen(pt) < 2u) {
            sf_argerror(c, arg_idx, "vertex %u must be {x, y}", (unsigned)(i + 1u));
        }
        sf_Value vx = sf_listget(pt, 0u);
        sf_Value vy = sf_listget(pt, 1u);
        if (sf_type(vx) != SF_TYPE_NUM || sf_type(vy) != SF_TYPE_NUM) {
            sf_argerror(c, arg_idx, "vertex %u coordinates must be numbers", (unsigned)(i + 1u));
        }
        int16_t px = (int16_t)floor(sf_tonumber(vx) + 0.5);
        int16_t py = (int16_t)floor(sf_tonumber(vy) + 0.5);
        rp_put_u16(out_bytes + i * 4u,      (uint16_t)px);
        rp_put_u16(out_bytes + i * 4u + 2u, (uint16_t)py);
    }
    return n * 4u;
}

static void ch_shape_init(sf_Call *c) {
    ch_BoardData *b = extract_oled_board_arg(c, 0, "Shape");
    uint8_t pts_raw[CH_OLED_MAX_PTS * 4u];
    size_t pts_len = pack_points_list(c, 1, pts_raw);
    uint8_t col = parse_oled_color_opt(c, 2, CH_OLED_COL_ON, 1);
    ch_OledObjData *d = oled_obj_create_common(c, b, CH_OLED_KIND_SHAPE, col, 0, 0, 0, 0);
    oled_do_data_chunked(c, d, CH_OLED_DATA_POINTS, pts_raw, pts_len);
}

static void ch_shape_setcolor(sf_Call *c) {
    ch_OledObjData *d = require_oled_obj(c);
    uint8_t col = parse_oled_color_val(c, 0, sf_arg(c, 0), 1);
    oled_do_style(c, d, CH_OLED_ST_FILL, col, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0);
    sf_ret(c, sf_self(c));
}
static void ch_shape_getcolor(sf_Call *c) {
    ch_OledObjData *d = require_oled_obj(c);
    uint8_t buf[CH_PAYLOAD_MAX];
    if (oled_do_get(c, d, CH_OLED_GET_STYLE, 0, 0, buf) < 20u) sf_error(c, "invalid OLED style response");
    ret_oled_color(c, buf[0]);
}
static void ch_shape_setlinecolor(sf_Call *c) {
    ch_OledObjData *d = require_oled_obj(c);
    uint8_t col = parse_oled_color_val(c, 0, sf_arg(c, 0), 1);
    oled_do_style(c, d, CH_OLED_ST_LINE_COL, 0, col, 0, 0, 0, 0, 0, 0, 0, 0, 0);
    sf_ret(c, sf_self(c));
}
static void ch_shape_getlinecolor(sf_Call *c) {
    ch_OledObjData *d = require_oled_obj(c);
    uint8_t buf[CH_PAYLOAD_MAX];
    if (oled_do_get(c, d, CH_OLED_GET_STYLE, 0, 0, buf) < 20u) sf_error(c, "invalid OLED style response");
    ret_oled_color(c, buf[1]);
}
static void ch_shape_setlinewidth(sf_Call *c) {
    ch_OledObjData *d = require_oled_obj(c);
    int16_t lw = check_i16_range(c, 0, sf_int(c, 0), 1, 8);
    oled_do_style(c, d, CH_OLED_ST_LINE_W, 0, 0, (uint8_t)lw, 0, 0, 0, 0, 0, 0, 0, 0);
    sf_ret(c, sf_self(c));
}
static void ch_shape_getlinewidth(sf_Call *c) {
    ch_OledObjData *d = require_oled_obj(c);
    uint8_t buf[CH_PAYLOAD_MAX];
    if (oled_do_get(c, d, CH_OLED_GET_STYLE, 0, 0, buf) < 20u) sf_error(c, "invalid OLED style response");
    sf_retnum(c, (double)buf[2]);
}
static void ch_shape_getwidth(sf_Call *c) {
    ch_OledObjData *d = require_oled_obj(c);
    uint8_t buf[CH_PAYLOAD_MAX];
    if (oled_do_get(c, d, CH_OLED_GET_STYLE, 0, 0, buf) < 20u) sf_error(c, "invalid OLED style response");
    sf_retnum(c, (double)rp_get_u16(buf + 16));
}
static void ch_shape_getheight(sf_Call *c) {
    ch_OledObjData *d = require_oled_obj(c);
    uint8_t buf[CH_PAYLOAD_MAX];
    if (oled_do_get(c, d, CH_OLED_GET_STYLE, 0, 0, buf) < 20u) sf_error(c, "invalid OLED style response");
    sf_retnum(c, (double)rp_get_u16(buf + 18));
}
static void ch_shape_setpoints(sf_Call *c) {
    ch_OledObjData *d = require_oled_obj(c);
    if (d->kind != CH_OLED_KIND_SHAPE) sf_error(c, "setPoints is only valid on custom oled.Shape");
    uint8_t pts_raw[CH_OLED_MAX_PTS * 4u];
    size_t pts_len = pack_points_list(c, 0, pts_raw);
    oled_do_data_chunked(c, d, CH_OLED_DATA_POINTS, pts_raw, pts_len);
    sf_ret(c, sf_self(c));
}
static void ch_shape_getpoints(sf_Call *c) {
    ch_OledObjData *d = require_oled_obj(c);
    if (d->kind != CH_OLED_KIND_SHAPE) sf_error(c, "getPoints is only valid on custom oled.Shape");
    sf_State *S = sf_state(c);
    int base = sf_gettop(S);
    sf_pushlist(S);
    uint8_t total = 0u, got = 0u;
    do {
        uint8_t buf[CH_PAYLOAD_MAX];
        uint8_t n = oled_do_get(c, d, CH_OLED_GET_POINTS, (int16_t)got, 0, buf);
        if (n < 1u) break;
        total = buf[0];
        uint8_t cnt = (uint8_t)((n - 1u) / 4u);
        if (cnt == 0u) break;
        for (uint8_t i = 0u; i < cnt; i++) {
            int16_t px = (int16_t)rp_get_u16(buf + 1u + i * 4u);
            int16_t py = (int16_t)rp_get_u16(buf + 1u + i * 4u + 2u);
            sf_pushlist(S);
            sf_pushnum(S, (double)px); sf_append(S);
            sf_pushnum(S, (double)py); sf_append(S);
            sf_append(S);
        }
        got = (uint8_t)(got + cnt);
    } while (got < total);
    sf_ret(c, sf_at(S, -1));
    sf_settop(S, base);
}

/* Rect */
static void ch_rect_init(sf_Call *c) {
    ch_BoardData *b = extract_oled_board_arg(c, 0, "Rect");
    int16_t w = check_i16_range(c, 1, sf_int(c, 1), 0, 256);
    int16_t h = check_i16_range(c, 2, sf_int(c, 2), 0, 256);
    uint8_t col = parse_oled_color_opt(c, 3, CH_OLED_COL_ON, 1);
    (void)oled_obj_create_common(c, b, CH_OLED_KIND_RECT, col, w, h, 0, 0);
}
static void ch_rect_setwidth(sf_Call *c) {
    ch_OledObjData *d = require_oled_obj(c);
    int16_t w = check_i16_range(c, 0, sf_int(c, 0), 0, 256);
    oled_do_style(c, d, CH_OLED_ST_P0, 0, 0, 0, 0, 0, 0, 0, w, 0, 0, 0);
    sf_ret(c, sf_self(c));
}
static void ch_rect_setheight(sf_Call *c) {
    ch_OledObjData *d = require_oled_obj(c);
    int16_t h = check_i16_range(c, 0, sf_int(c, 0), 0, 256);
    oled_do_style(c, d, CH_OLED_ST_P1, 0, 0, 0, 0, 0, 0, 0, 0, h, 0, 0);
    sf_ret(c, sf_self(c));
}

/* Circle */
static void ch_circle_init(sf_Call *c) {
    ch_BoardData *b = extract_oled_board_arg(c, 0, "Circle");
    int16_t r = check_i16_range(c, 1, sf_int(c, 1), 0, 128);
    uint8_t col = parse_oled_color_opt(c, 2, CH_OLED_COL_ON, 1);
    (void)oled_obj_create_common(c, b, CH_OLED_KIND_CIRCLE, col, r, 0, 0, 0);
}
static void ch_circle_setradius(sf_Call *c) {
    ch_OledObjData *d = require_oled_obj(c);
    int16_t r = check_i16_range(c, 0, sf_int(c, 0), 0, 128);
    oled_do_style(c, d, CH_OLED_ST_P0, 0, 0, 0, 0, 0, 0, 0, r, 0, 0, 0);
    sf_ret(c, sf_self(c));
}
static void ch_circle_getradius(sf_Call *c) {
    ch_OledObjData *d = require_oled_obj(c);
    uint8_t buf[CH_PAYLOAD_MAX];
    if (oled_do_get(c, d, CH_OLED_GET_STYLE, 0, 0, buf) < 20u) sf_error(c, "invalid OLED style response");
    sf_retnum(c, (double)(int16_t)rp_get_u16(buf + 8));
}

/* RoundRect */
static void ch_rr_init(sf_Call *c) {
    ch_BoardData *b = extract_oled_board_arg(c, 0, "RoundRect");
    int16_t w = check_i16_range(c, 1, sf_int(c, 1), 0, 256);
    int16_t h = check_i16_range(c, 2, sf_int(c, 2), 0, 256);
    uint8_t col = parse_oled_color_opt(c, 3, CH_OLED_COL_ON, 1);
    (void)oled_obj_create_common(c, b, CH_OLED_KIND_ROUNDRECT, col, w, h, -1, 0);
}
static void ch_rr_setcr(sf_Call *c) {
    ch_OledObjData *d = require_oled_obj(c);
    int16_t r = check_i16_range(c, 0, sf_int(c, 0), 0, 128);
    oled_do_style(c, d, CH_OLED_ST_P2, 0, 0, 0, 0, 0, 0, 0, 0, 0, r, 0);
    sf_ret(c, sf_self(c));
}
static void ch_rr_getcr(sf_Call *c) {
    ch_OledObjData *d = require_oled_obj(c);
    uint8_t buf[CH_PAYLOAD_MAX];
    if (oled_do_get(c, d, CH_OLED_GET_STYLE, 0, 0, buf) < 20u) sf_error(c, "invalid OLED style response");
    sf_retnum(c, (double)(int16_t)rp_get_u16(buf + 12));
}

/* Polygon */
static void ch_poly_init(sf_Call *c) {
    ch_BoardData *b = extract_oled_board_arg(c, 0, "Polygon");
    int16_t r = check_i16_range(c, 1, sf_int(c, 1), 0, 128);
    int16_t sides = check_i16_range(c, 2, sf_int(c, 2), 3, (int16_t)CH_OLED_MAX_PTS);
    uint8_t col = parse_oled_color_opt(c, 3, CH_OLED_COL_ON, 1);
    (void)oled_obj_create_common(c, b, CH_OLED_KIND_POLYGON, col, r, sides, 0, 0);
}
static void ch_poly_setsides(sf_Call *c) {
    ch_OledObjData *d = require_oled_obj(c);
    int16_t s = check_i16_range(c, 0, sf_int(c, 0), 3, (int16_t)CH_OLED_MAX_PTS);
    oled_do_style(c, d, CH_OLED_ST_P1, 0, 0, 0, 0, 0, 0, 0, 0, s, 0, 0);
    sf_ret(c, sf_self(c));
}
static void ch_poly_getsides(sf_Call *c) {
    ch_OledObjData *d = require_oled_obj(c);
    uint8_t buf[CH_PAYLOAD_MAX];
    if (oled_do_get(c, d, CH_OLED_GET_STYLE, 0, 0, buf) < 20u) sf_error(c, "invalid OLED style response");
    sf_retnum(c, (double)(int16_t)rp_get_u16(buf + 10));
}

/* Line */
static void ch_line_init(sf_Call *c) {
    ch_BoardData *b = extract_oled_board_arg(c, 0, "Line");
    int16_t x1 = check_i16_range(c, 1, sf_int(c, 1), -512, 512);
    int16_t y1 = check_i16_range(c, 2, sf_int(c, 2), -512, 512);
    int16_t x2 = check_i16_range(c, 3, sf_int(c, 3), -512, 512);
    int16_t y2 = check_i16_range(c, 4, sf_int(c, 4), -512, 512);
    uint8_t col = parse_oled_color_opt(c, 5, CH_OLED_COL_ON, 1);
    (void)oled_obj_create_common(c, b, CH_OLED_KIND_LINE, col, x1, y1, x2, y2);
}
static void ch_line_setfrom(sf_Call *c) {
    ch_OledObjData *d = require_oled_obj(c);
    int16_t x1 = check_i16_range(c, 0, sf_int(c, 0), -512, 512);
    int16_t y1 = check_i16_range(c, 1, sf_int(c, 1), -512, 512);
    oled_do_style(c, d, CH_OLED_ST_P0 | CH_OLED_ST_P1, 0, 0, 0, 0, 0, 0, 0, x1, y1, 0, 0);
    sf_ret(c, sf_self(c));
}
static void ch_line_setto(sf_Call *c) {
    ch_OledObjData *d = require_oled_obj(c);
    int16_t x2 = check_i16_range(c, 0, sf_int(c, 0), -512, 512);
    int16_t y2 = check_i16_range(c, 1, sf_int(c, 1), -512, 512);
    oled_do_style(c, d, CH_OLED_ST_P2 | CH_OLED_ST_P3, 0, 0, 0, 0, 0, 0, 0, 0, 0, x2, y2);
    sf_ret(c, sf_self(c));
}

/* ---------------- oled.Text ---------------- */

static void ch_text_init(sf_Call *c) {
    ch_BoardData *b = extract_oled_board_arg(c, 0, "Text");
    const char *s = sf_str(c, 1);
    size_t slen = sf_strlen(c, 1);
    if (slen > CH_OLED_TEXT_MAX) slen = CH_OLED_TEXT_MAX;
    uint8_t col = parse_oled_color_opt(c, 2, CH_OLED_COL_ON, 1);
    ch_OledObjData *d = oled_obj_create_common(c, b, CH_OLED_KIND_TEXT, col, 0, 0, 0, 0);
    oled_do_data_chunked(c, d, CH_OLED_DATA_TEXT, (const uint8_t *)s, slen);
}
static void ch_text_settext(sf_Call *c) {
    ch_OledObjData *d = require_oled_obj(c);
    const char *s = sf_str(c, 0);
    size_t slen = sf_strlen(c, 0);
    if (slen > CH_OLED_TEXT_MAX) slen = CH_OLED_TEXT_MAX;
    oled_do_data_chunked(c, d, CH_OLED_DATA_TEXT, (const uint8_t *)s, slen);
    sf_ret(c, sf_self(c));
}
static void ch_text_gettext(sf_Call *c) {
    ch_OledObjData *d = require_oled_obj(c);
    char out[CH_OLED_TEXT_MAX + 1u];
    uint8_t total = 0u, got = 0u;
    do {
        uint8_t buf[CH_PAYLOAD_MAX];
        uint8_t n = oled_do_get(c, d, CH_OLED_GET_TEXT, (int16_t)got, 0, buf);
        if (n < 1u) break;
        total = buf[0];
        if (total > CH_OLED_TEXT_MAX) total = CH_OLED_TEXT_MAX;
        uint8_t chunk = (uint8_t)(n - 1u);
        if (chunk == 0u) break;
        if (got + chunk > total) chunk = (uint8_t)(total - got);
        memcpy(out + got, buf + 1, chunk);
        got = (uint8_t)(got + chunk);
    } while (got < total);
    out[got] = '\0';
    sf_retlstr(c, out, got);
}
static void ch_text_setfont(sf_Call *c) {
    ch_OledObjData *d = require_oled_obj(c);
    const char *name = sf_str(c, 0);
    if (strcmp(name, "basic") != 0) {
        sf_argerror(c, 0, "unsupported font '%s' (available: 'basic')", name);
    }
    uint8_t sc = 1u;
    if (sf_nargs(c) >= 2 && !sf_isnil(c, 1)) {
        int64_t sz = sf_int(c, 1);
        if (sz < 8 || (sz % 8) != 0 || sz > 48) {
            sf_argerror(c, 1, "'basic' font size must be a multiple of 8 (8..48)");
        }
        sc = (uint8_t)(sz / 8);
    }
    oled_do_style(c, d, CH_OLED_ST_FONT, 0, 0, 0, 0, 0u, sc, 0, 0, 0, 0, 0);
    sf_ret(c, sf_self(c));
}
static void ch_text_getfont(sf_Call *c) {
    (void)require_oled_obj(c);
    sf_retstr(c, "basic");
}
static void ch_text_setfontsize(sf_Call *c) {
    ch_OledObjData *d = require_oled_obj(c);
    int64_t sz = sf_int(c, 0);
    if (sz < 8 || (sz % 8) != 0 || sz > 48) {
        sf_argerror(c, 0, "'basic' font size must be a multiple of 8 (8..48)");
    }
    oled_do_style(c, d, CH_OLED_ST_FONT, 0, 0, 0, 0, 0u, (uint8_t)(sz / 8), 0, 0, 0, 0, 0);
    sf_ret(c, sf_self(c));
}
static void ch_text_getfontsize(sf_Call *c) {
    ch_OledObjData *d = require_oled_obj(c);
    uint8_t buf[CH_PAYLOAD_MAX];
    if (oled_do_get(c, d, CH_OLED_GET_STYLE, 0, 0, buf) < 20u) sf_error(c, "invalid OLED style response");
    sf_retnum(c, (double)(buf[5] * 8u));
}
static void ch_text_setwidth(sf_Call *c) {
    ch_OledObjData *d = require_oled_obj(c);
    int16_t w = 0;
    if (sf_nargs(c) >= 1 && !sf_isnil(c, 0)) {
        w = check_i16_range(c, 0, sf_int(c, 0), 1, 256);
    }
    oled_do_style(c, d, CH_OLED_ST_P0, 0, 0, 0, 0, 0, 0, 0, w, 0, 0, 0);
    sf_ret(c, sf_self(c));
}
static void ch_text_setlinesp(sf_Call *c) {
    ch_OledObjData *d = require_oled_obj(c);
    int16_t sp = check_i16_range(c, 0, sf_int(c, 0), -16, 32);
    oled_do_style(c, d, CH_OLED_ST_LINE_SP, 0, 0, 0, 0, 0, 0, (int8_t)sp, 0, 0, 0, 0);
    sf_ret(c, sf_self(c));
}
static void ch_text_getlinesp(sf_Call *c) {
    ch_OledObjData *d = require_oled_obj(c);
    uint8_t buf[CH_PAYLOAD_MAX];
    if (oled_do_get(c, d, CH_OLED_GET_STYLE, 0, 0, buf) < 20u) sf_error(c, "invalid OLED style response");
    sf_retnum(c, (double)(int8_t)buf[6]);
}

/* ---------------- oled.DotMap ---------------- */

static void ch_dot_init(sf_Call *c) {
    if (sf_nargs(c) < 2) sf_error(c, "DotMap expects (oled, rows) or (oled, w, h)");
    ch_BoardData *b = extract_oled_board_arg(c, 0, "DotMap");
    sf_Value a1 = sf_arg(c, 1);

    if (sf_type(a1) == SF_TYPE_LIST) {
        size_t h = sf_listlen(a1);
        if (h < 1u || h > CH_OLED_DOTMAP_MAX_DIM) {
            sf_argerror(c, 1, "DotMap height must be 1..%u", CH_OLED_DOTMAP_MAX_DIM);
        }
        sf_Value r0 = sf_listget(a1, 0u);
        if (sf_type(r0) != SF_TYPE_LIST) sf_argerror(c, 1, "DotMap rows must be a list of lists");
        size_t w = sf_listlen(r0);
        if (w < 1u || w > CH_OLED_DOTMAP_MAX_DIM) {
            sf_argerror(c, 1, "DotMap width must be 1..%u", CH_OLED_DOTMAP_MAX_DIM);
        }
        uint8_t packed[256];
        memset(packed, 0, sizeof(packed));
        for (size_t y = 0u; y < h; y++) {
            sf_Value row = sf_listget(a1, y);
            if (sf_type(row) != SF_TYPE_LIST || sf_listlen(row) != w) {
                sf_argerror(c, 1, "row %u length mismatch (expected %u)", (unsigned)(y + 1u), (unsigned)w);
            }
            for (size_t x = 0u; x < w; x++) {
                uint8_t col = parse_oled_color_val(c, 1, sf_listget(row, x), 1);
                uint8_t enc = (col == CH_OLED_COL_OFF) ? 1u : ((col == CH_OLED_COL_ON) ? 2u : 0u);
                size_t idx = y * w + x;
                packed[idx >> 2] |= (uint8_t)(enc << ((idx & 3u) * 2u));
            }
        }
        ch_OledObjData *d = oled_obj_create_common(c, b, CH_OLED_KIND_DOTMAP, CH_OLED_COL_NONE,
                                                   (int16_t)w, (int16_t)h, 0, 0);
        size_t need = (w * h + 3u) / 4u;
        oled_do_data_chunked(c, d, CH_OLED_DATA_DOTMAP_ROWS, packed, need);
        return;
    }

    if (sf_nargs(c) < 3) sf_error(c, "DotMap(w, h) requires both width and height");
    int16_t w = check_i16_range(c, 1, sf_int(c, 1), 1, (int16_t)CH_OLED_DOTMAP_MAX_DIM);
    int16_t h = check_i16_range(c, 2, sf_int(c, 2), 1, (int16_t)CH_OLED_DOTMAP_MAX_DIM);
    (void)oled_obj_create_common(c, b, CH_OLED_KIND_DOTMAP, CH_OLED_COL_NONE, w, h, 0, 0);
}

static void ch_dot_point(sf_Call *c) {
    ch_OledObjData *d = require_oled_obj(c);
    int64_t x = sf_int(c, 0);
    int64_t y = sf_int(c, 1);
    uint8_t col = parse_oled_color_val(c, 2, sf_arg(c, 2), 1);
    if (x >= 0 && x < (int64_t)CH_OLED_DOTMAP_MAX_DIM && y >= 0 && y < (int64_t)CH_OLED_DOTMAP_MAX_DIM) {
        uint8_t pt[3] = { (uint8_t)x, (uint8_t)y, col };
        oled_do_data_chunked(c, d, CH_OLED_DATA_DOTMAP_POINT, pt, 3u);
    }
    sf_ret(c, sf_self(c));
}

static void ch_dot_getpoint(sf_Call *c) {
    ch_OledObjData *d = require_oled_obj(c);
    int64_t x = sf_int(c, 0);
    int64_t y = sf_int(c, 1);
    if (x < 0 || x >= (int64_t)CH_OLED_DOTMAP_MAX_DIM || y < 0 || y >= (int64_t)CH_OLED_DOTMAP_MAX_DIM) {
        sf_retnil(c);
        return;
    }
    uint8_t buf[CH_PAYLOAD_MAX];
    if (oled_do_get(c, d, CH_OLED_GET_DOTPOINT, (int16_t)x, (int16_t)y, buf) < 1u) {
        sf_retnil(c);
        return;
    }
    ret_oled_color(c, buf[0]);
}

static void ch_dot_clear(sf_Call *c) {
    ch_OledObjData *d = require_oled_obj(c);
    uint8_t col = parse_oled_color_opt(c, 0, CH_OLED_COL_NONE, 1);
    oled_do_data_chunked(c, d, CH_OLED_DATA_DOTMAP_CLEAR, &col, 1u);
    sf_ret(c, sf_self(c));
}

/* ---------------- oled.Group ---------------- */

static void ch_grp_init(sf_Call *c) {
    ch_BoardData *b = extract_oled_board_arg(c, 0, "Group");
    (void)oled_obj_create_common(c, b, CH_OLED_KIND_GROUP, CH_OLED_COL_NONE, 0, 0, 0, 0);
}

static int reg_is_ancestor(const ch_OledBoardSlot *bs, uint8_t maybe_anc, uint8_t node) {
    uint8_t cur = node;
    for (uint8_t g = 0u; cur != CH_OLED_REG_NONE && g <= CH_OLED_MAX_OBJS; g++) {
        if (cur == maybe_anc) return 1;
        cur = bs->entries[cur].parent_idx;
    }
    return 0;
}

static void ch_grp_add(sf_Call *c) {
    ch_OledObjData *gd = require_oled_obj(c);
    if (gd->kind != CH_OLED_KIND_GROUP) sf_error(c, "not a Group");
    int nargs = sf_nargs(c);
    if (nargs < 1) sf_error(c, "Group.add expects at least 1 Display object");
    ch_OledBoardSlot *bs = &g_oled_boards[gd->board_slot];

    for (int i = 0; i < nargs; i++) {
        void *raw = sf_objdata(sf_arg(c, i));
        ch_OledObjData *cd = (ch_OledObjData *)raw;
        if (!cd || cd->magic != CH_MAGIC_OLED_OBJ || cd->state != RP_OBJ_ACTIVE) {
            sf_argerror(c, i, "must be an active oled.Display object");
        }
        if (cd->board_slot != gd->board_slot) {
            sf_argerror(c, i, "cannot add a Display object belonging to another Oled board");
        }
        if (reg_is_ancestor(bs, cd->reg_idx, gd->reg_idx)) {
            sf_argerror(c, i, "cannot add a Group to itself or its descendant");
        }
        if (gd->addr == 0u) {
            char err[128];
            if (chaino_oled_group_op(gd->handle, CH_OLED_GRP_ADD, cd->handle, err, sizeof(err)) != 0) {
                sf_error(c, "%s", err);
            }
        } else {
            uint8_t pl[9];
            rp_put_u32(pl + 0, gd->handle);
            pl[4] = CH_OLED_GRP_ADD;
            rp_put_u32(pl + 5, cd->handle);
            rpc_or_error(c, gd->addr, CH_OP_OLED_GROUP_OP, pl, 9u, NULL, 0u);
        }
        reg_unlink(bs, cd->reg_idx);
        reg_append(bs, gd->reg_idx, cd->reg_idx);
    }
    if (gd->addr == 0u) chaino_oled_service(rp_hal_micros());
    sf_ret(c, sf_self(c));
}

static void ch_grp_clear(sf_Call *c) {
    ch_OledObjData *gd = require_oled_obj(c);
    if (gd->kind != CH_OLED_KIND_GROUP) sf_error(c, "not a Group");
    ch_OledBoardSlot *bs = &g_oled_boards[gd->board_slot];
    while (bs->entries[gd->reg_idx].first_child != CH_OLED_REG_NONE) {
        reg_remove_recursive(sf_state(c), bs, bs->entries[gd->reg_idx].first_child);
    }
    if (gd->addr == 0u) {
        char err[128];
        if (chaino_oled_group_op(gd->handle, CH_OLED_GRP_CLEAR, 0u, err, sizeof(err)) != 0) {
            sf_error(c, "%s", err);
        }
        chaino_oled_service(rp_hal_micros());
    } else {
        uint8_t pl[9];
        rp_put_u32(pl + 0, gd->handle);
        pl[4] = CH_OLED_GRP_CLEAR;
        rp_put_u32(pl + 5, 0u);
        rpc_or_error(c, gd->addr, CH_OP_OLED_GROUP_OP, pl, 9u, NULL, 0u);
    }
    sf_ret(c, sf_self(c));
}

static void ch_grp_getchild(sf_Call *c) {
    ch_OledObjData *gd = require_oled_obj(c);
    int64_t k = sf_int(c, 0);
    if (k < 0) { sf_retnil(c); return; }
    ch_OledBoardSlot *bs = &g_oled_boards[gd->board_slot];
    uint8_t cur = bs->entries[gd->reg_idx].first_child;
    int64_t idx = 0;
    while (cur != CH_OLED_REG_NONE) {
        if (idx == k) {
            int ref = bs->entries[cur].self_ref;
            if (ref != 0) sf_ret(c, sf_getref(sf_state(c), ref));
            else sf_retnil(c);
            return;
        }
        cur = bs->entries[cur].next_sibling;
        idx++;
    }
    sf_retnil(c);
}

static void ch_grp_getnumchildren(sf_Call *c) {
    ch_OledObjData *gd = require_oled_obj(c);
    ch_OledBoardSlot *bs = &g_oled_boards[gd->board_slot];
    uint8_t cur = bs->entries[gd->reg_idx].first_child;
    uint32_t cnt = 0u;
    while (cur != CH_OLED_REG_NONE && cnt <= CH_OLED_MAX_OBJS) {
        cnt++;
        cur = bs->entries[cur].next_sibling;
    }
    sf_retnum(c, (double)cnt);
}
