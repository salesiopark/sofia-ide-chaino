/* Chaino 1.3" SPI OLED Retained-Mode Engine (128x64 1bpp, Fixed FPS, Zero-Malloc). */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "chaino_oled_engine.h"

#if !CH_HAS_LOCAL_OLED

/* Non-OLED profiles (Hana / Pico): compile out static OLED pools to keep SRAM free */
void chaino_oled_boot_init(uint8_t active_addr, int is_slave) { (void)active_addr; (void)is_slave; }
void chaino_oled_reset(int show_idle_banner) { (void)show_idle_banner; }
void chaino_oled_open(void) {}
void chaino_oled_close(void) {}
void chaino_oled_clear(void) {}
void chaino_oled_flush(uint64_t now_us) { (void)now_us; }
void chaino_oled_service(uint64_t now_us) { (void)now_us; }
uint8_t chaino_oled_count(void) { return 0u; }
int chaino_oled_config(uint8_t m, const ch_OledConfig *i, ch_OledConfig *o, uint64_t t, char *e, size_t c) {
    (void)m; (void)i; (void)o; (void)t;
    if (e && c) snprintf(e, c, "no local OLED");
    return -1;
}
int chaino_oled_obj_new(uint8_t k, uint8_t col, int16_t p0, int16_t p1, int16_t p2, int16_t p3,
                        uint32_t *oh, char *e, size_t c) {
    (void)k; (void)col; (void)p0; (void)p1; (void)p2; (void)p3; (void)oh;
    if (e && c) snprintf(e, c, "no local OLED");
    return -1;
}
int chaino_oled_obj_remove(uint32_t h) { (void)h; return 0; }
int chaino_oled_obj_set_xform(uint32_t h, uint8_t m, const float v[7], char *e, size_t c) {
    (void)h; (void)m; (void)v;
    if (e && c) snprintf(e, c, "no local OLED");
    return -1;
}
int chaino_oled_obj_set_style(uint32_t h, uint16_t m, uint8_t f, uint8_t lc, uint8_t lw, uint8_t sf,
                              uint8_t fi, uint8_t fs, int8_t ls, int16_t p0, int16_t p1, int16_t p2, int16_t p3,
                              char *e, size_t c) {
    (void)h; (void)m; (void)f; (void)lc; (void)lw; (void)sf; (void)fi; (void)fs; (void)ls;
    (void)p0; (void)p1; (void)p2; (void)p3;
    if (e && c) snprintf(e, c, "no local OLED");
    return -1;
}
int chaino_oled_obj_set_motion(uint32_t h, uint8_t m, float dx, float dy, float dr, float bs, uint32_t bc,
                               char *e, size_t c) {
    (void)h; (void)m; (void)dx; (void)dy; (void)dr; (void)bs; (void)bc;
    if (e && c) snprintf(e, c, "no local OLED");
    return -1;
}
int chaino_oled_obj_data(uint32_t h, uint8_t tx, uint8_t sub, uint8_t fl, uint16_t off,
                         const uint8_t *d, uint8_t len, char *e, size_t c) {
    (void)h; (void)tx; (void)sub; (void)fl; (void)off; (void)d; (void)len;
    if (e && c) snprintf(e, c, "no local OLED");
    return -1;
}
int chaino_oled_obj_get(uint32_t h, uint8_t q, int16_t a0, int16_t a1, uint8_t *op, uint8_t *ol,
                        char *e, size_t c) {
    (void)h; (void)q; (void)a0; (void)a1; (void)op; (void)ol;
    if (e && c) snprintf(e, c, "no local OLED");
    return -1;
}
int chaino_oled_group_op(uint32_t g, uint8_t s, uint32_t ch, char *e, size_t c) {
    (void)g; (void)s; (void)ch;
    if (e && c) snprintf(e, c, "no local OLED");
    return -1;
}
const uint8_t *chaino_oled_framebuffer(void) { return NULL; }
uint32_t chaino_oled_frame_count(void) { return 0u; }
uint32_t chaino_oled_spi_page_count(void) { return 0u; }

#else /* CH_HAS_LOCAL_OLED == 1 */

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define OLED_NO_SLOT  0xFFu
#define OLED_MAX_CATCHUP_TICKS 3u

/* Standard 5x7 ASCII bitmap font (0x20..0x7E, 95 glyphs x 5 columns = 475B in Flash) */
static const uint8_t g_font5x7[95][5] = {
    {0x00,0x00,0x00,0x00,0x00}, /* ' ' */ {0x00,0x00,0x5F,0x00,0x00}, /* '!' */
    {0x00,0x07,0x00,0x07,0x00}, /* '"' */ {0x14,0x7F,0x14,0x7F,0x14}, /* '#' */
    {0x24,0x2A,0x7F,0x2A,0x12}, /* '$' */ {0x23,0x13,0x08,0x64,0x62}, /* '%' */
    {0x36,0x49,0x55,0x22,0x50}, /* '&' */ {0x00,0x05,0x03,0x00,0x00}, /* ''' */
    {0x00,0x1C,0x22,0x41,0x00}, /* '(' */ {0x00,0x41,0x22,0x1C,0x00}, /* ')' */
    {0x14,0x08,0x3E,0x08,0x14}, /* '*' */ {0x08,0x08,0x3E,0x08,0x08}, /* '+' */
    {0x00,0x50,0x30,0x00,0x00}, /* ',' */ {0x08,0x08,0x08,0x08,0x08}, /* '-' */
    {0x00,0x60,0x60,0x00,0x00}, /* '.' */ {0x20,0x10,0x08,0x04,0x02}, /* '/' */
    {0x3E,0x51,0x49,0x45,0x3E}, /* '0' */ {0x00,0x42,0x7F,0x40,0x00}, /* '1' */
    {0x42,0x61,0x51,0x49,0x46}, /* '2' */ {0x21,0x41,0x45,0x4B,0x31}, /* '3' */
    {0x18,0x14,0x12,0x7F,0x10}, /* '4' */ {0x27,0x45,0x45,0x45,0x39}, /* '5' */
    {0x3C,0x4A,0x49,0x49,0x30}, /* '6' */ {0x01,0x71,0x09,0x05,0x03}, /* '7' */
    {0x36,0x49,0x49,0x49,0x36}, /* '8' */ {0x06,0x49,0x49,0x29,0x1E}, /* '9' */
    {0x00,0x36,0x36,0x00,0x00}, /* ':' */ {0x00,0x56,0x36,0x00,0x00}, /* ';' */
    {0x08,0x14,0x22,0x41,0x00}, /* '<' */ {0x14,0x14,0x14,0x14,0x14}, /* '=' */
    {0x00,0x41,0x22,0x14,0x08}, /* '>' */ {0x02,0x01,0x51,0x09,0x06}, /* '?' */
    {0x32,0x49,0x79,0x41,0x3E}, /* '@' */ {0x7E,0x11,0x11,0x11,0x7E}, /* 'A' */
    {0x7F,0x49,0x49,0x49,0x36}, /* 'B' */ {0x3E,0x41,0x41,0x41,0x22}, /* 'C' */
    {0x7F,0x41,0x41,0x22,0x1C}, /* 'D' */ {0x7F,0x49,0x49,0x49,0x41}, /* 'E' */
    {0x7F,0x09,0x09,0x09,0x01}, /* 'F' */ {0x3E,0x41,0x49,0x49,0x7A}, /* 'G' */
    {0x7F,0x08,0x08,0x08,0x7F}, /* 'H' */ {0x00,0x41,0x7F,0x41,0x00}, /* 'I' */
    {0x20,0x40,0x41,0x3F,0x01}, /* 'J' */ {0x7F,0x08,0x14,0x22,0x41}, /* 'K' */
    {0x7F,0x40,0x40,0x40,0x40}, /* 'L' */ {0x7F,0x02,0x0C,0x02,0x7F}, /* 'M' */
    {0x7F,0x04,0x08,0x10,0x7F}, /* 'N' */ {0x3E,0x41,0x41,0x41,0x3E}, /* 'O' */
    {0x7F,0x09,0x09,0x09,0x06}, /* 'P' */ {0x3E,0x41,0x51,0x21,0x5E}, /* 'Q' */
    {0x7F,0x09,0x19,0x29,0x46}, /* 'R' */ {0x46,0x49,0x49,0x49,0x31}, /* 'S' */
    {0x01,0x01,0x7F,0x01,0x01}, /* 'T' */ {0x3F,0x40,0x40,0x40,0x3F}, /* 'U' */
    {0x1F,0x20,0x40,0x20,0x1F}, /* 'V' */ {0x3F,0x40,0x38,0x40,0x3F}, /* 'W' */
    {0x63,0x14,0x08,0x14,0x63}, /* 'X' */ {0x07,0x08,0x70,0x08,0x07}, /* 'Y' */
    {0x61,0x51,0x49,0x45,0x43}, /* 'Z' */ {0x00,0x7F,0x41,0x41,0x00}, /* '[' */
    {0x02,0x04,0x08,0x10,0x20}, /* '\' */ {0x00,0x41,0x41,0x7F,0x00}, /* ']' */
    {0x04,0x02,0x01,0x02,0x04}, /* '^' */ {0x40,0x40,0x40,0x40,0x40}, /* '_' */
    {0x00,0x01,0x02,0x04,0x00}, /* '`' */ {0x20,0x54,0x54,0x54,0x78}, /* 'a' */
    {0x7F,0x48,0x44,0x44,0x38}, /* 'b' */ {0x38,0x44,0x44,0x44,0x20}, /* 'c' */
    {0x38,0x44,0x44,0x48,0x7F}, /* 'd' */ {0x38,0x54,0x54,0x54,0x18}, /* 'e' */
    {0x08,0x7E,0x09,0x01,0x02}, /* 'f' */ {0x0C,0x52,0x52,0x52,0x3E}, /* 'g' */
    {0x7F,0x08,0x04,0x04,0x78}, /* 'h' */ {0x00,0x44,0x7D,0x40,0x00}, /* 'i' */
    {0x20,0x40,0x44,0x3D,0x00}, /* 'j' */ {0x7F,0x10,0x28,0x44,0x00}, /* 'k' */
    {0x00,0x41,0x7F,0x40,0x00}, /* 'l' */ {0x7C,0x04,0x18,0x04,0x78}, /* 'm' */
    {0x7C,0x08,0x04,0x04,0x78}, /* 'n' */ {0x38,0x44,0x44,0x44,0x38}, /* 'o' */
    {0x7C,0x14,0x14,0x14,0x08}, /* 'p' */ {0x08,0x14,0x14,0x18,0x7C}, /* 'q' */
    {0x7C,0x08,0x04,0x04,0x08}, /* 'r' */ {0x48,0x54,0x54,0x54,0x20}, /* 's' */
    {0x04,0x3F,0x44,0x40,0x20}, /* 't' */ {0x3C,0x40,0x40,0x20,0x7C}, /* 'u' */
    {0x1C,0x20,0x40,0x20,0x1C}, /* 'v' */ {0x3C,0x40,0x30,0x40,0x3C}, /* 'w' */
    {0x44,0x28,0x10,0x28,0x44}, /* 'x' */ {0x0C,0x50,0x50,0x50,0x3C}, /* 'y' */
    {0x44,0x64,0x54,0x4C,0x44}, /* 'z' */ {0x00,0x08,0x36,0x41,0x00}, /* '{' */
    {0x00,0x00,0x7F,0x00,0x00}, /* '|' */ {0x00,0x41,0x36,0x08,0x00}, /* '}' */
    {0x08,0x04,0x08,0x10,0x08}  /* '~' */
};

typedef struct OledObj {
    uint8_t  active;
    uint8_t  kind;
    uint8_t  shown;
    uint8_t  blink_hidden;
    uint32_t gen24; /* 1..0x00FFFFFF */

    /* Scene tree links (index into g_objs, or OLED_NO_SLOT) */
    uint8_t  parent;
    uint8_t  first_child;
    uint8_t  next_sibling;

    /* Transform */
    float    x, y;
    float    ax, ay;
    float    rot;
    float    sx, sy;

    /* Motion & blink */
    float    dx, dy, drot;
    float    blink_secs;
    float    blink_acc;
    uint32_t blink_rem; /* 0 = inactive, 0xFFFFFFFF = infinite */

    /* Style */
    uint8_t  fill_col;
    uint8_t  line_col;
    uint8_t  line_w;
    uint8_t  font_id;
    uint8_t  font_scale;
    int8_t   line_sp;
    uint8_t  aux_slot; /* index into text / poly / dotmap pool, or OLED_NO_SLOT */
    uint8_t  pad;

    /* Geometry params:
       Rect/RR: p0=w, p1=h, p2=corner_r
       Circle:  p0=r
       Polygon: p0=r, p1=sides
       Line:    p0=x1, p1=y1, p2=x2, p3=y2 (relative to initial anchor or absolute)
       Text:    p0=wrap_w (0=none)
       DotMap:  p0=w, p1=h */
    int16_t  p0, p1, p2, p3;
} OledObj;

typedef struct OledPoly {
    uint8_t used;
    uint8_t count;
    int16_t min_x, min_y, max_x, max_y;
    int16_t pts[CH_OLED_MAX_PTS][2];
} OledPoly;

typedef struct OledText {
    uint8_t used;
    uint8_t len;
    char    str[CH_OLED_TEXT_MAX + 1u];
} OledText;

typedef struct OledDotMap {
    uint8_t used;
    uint8_t w;
    uint8_t h;
    uint8_t bits[256]; /* 2bpp packed: 0=none(nil), 1=off(0), 2=on(1) */
} OledDotMap;

typedef struct OledStage {
    uint8_t  active;
    uint8_t  tx_id;
    uint8_t  subop;
    uint32_t handle;
    uint16_t len;
    uint8_t  buf[256];
} OledStage;

typedef struct OledXform2D {
    float tx, ty;
    float a, b, c, d; /* 2x2 linear matrix: x' = a*x + b*y + tx, y' = c*x + d*y + ty */
} OledXform2D;

static OledObj    g_objs[CH_OLED_MAX_OBJS];
static OledText   g_texts[CH_OLED_MAX_TEXTS];
static OledPoly   g_polys[CH_OLED_MAX_POLYS];
static OledDotMap g_dots[CH_OLED_MAX_DOTMAPS];
static OledStage  g_stage;

static uint8_t    g_root_head = OLED_NO_SLOT;
static uint32_t   g_next_gen = 1u;
static uint8_t    g_active_count = 0u;

static ch_OledConfig g_cfg = { CH_OLED_DEFAULT_FPS, CH_OLED_COL_OFF, 0xCFu, CH_OLED_FLAG_POWER };
static uint8_t    g_fb_curr[CH_OLED_FB_BYTES];
static uint8_t    g_fb_prev[CH_OLED_FB_BYTES];
static uint8_t    g_dirty = 1u;
static uint8_t    g_force_refresh = 1u;
static uint8_t    g_pending_pages = 0u;
static uint8_t    g_hw_ready = 0u;
static uint8_t    g_boot_addr = CH_I2C_ADDR_DEFAULT;
static uint8_t    g_boot_is_slave = 0u;
static uint8_t    g_idle_banner_mode = 0u;
static uint64_t   g_last_tick_us = 0u;
static uint32_t   g_frame_count = 0u;
static uint32_t   g_spi_page_count = 0u;

/* ---------------- Little-endian helpers ---------------- */

static void put_u16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}
static void put_u32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}
static void put_f32(uint8_t *p, float v) {
    uint32_t u = 0;
    memcpy(&u, &v, 4);
    put_u32(p, u);
}
static int16_t get_i16(const uint8_t *p) {
    return (int16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

/* ---------------- Handle & Pool Management ---------------- */

static uint32_t make_handle(uint8_t slot, uint32_t gen24) {
    return ((gen24 & 0x00FFFFFFu) << 8) | (uint32_t)slot;
}

static uint32_t alloc_gen(void) {
    uint32_t g = g_next_gen++;
    if (g == 0u || g > 0x00FFFFFFu) {
        g = 1u;
        g_next_gen = 2u;
    }
    return g;
}

static int resolve_slot(uint32_t handle) {
    uint8_t slot = (uint8_t)(handle & 0xFFu);
    uint32_t gen = (handle >> 8) & 0x00FFFFFFu;
    if (slot >= CH_OLED_MAX_OBJS || gen == 0u) return -1;
    if (!g_objs[slot].active || g_objs[slot].gen24 != gen) return -1;
    return (int)slot;
}

static uint8_t *list_head_ptr(uint8_t parent) {
    return (parent == OLED_NO_SLOT) ? &g_root_head : &g_objs[parent].first_child;
}

static void list_unlink(uint8_t slot) {
    uint8_t *cur = list_head_ptr(g_objs[slot].parent);
    while (*cur != OLED_NO_SLOT) {
        if (*cur == slot) {
            *cur = g_objs[slot].next_sibling;
            g_objs[slot].next_sibling = OLED_NO_SLOT;
            g_objs[slot].parent = OLED_NO_SLOT;
            return;
        }
        cur = &g_objs[*cur].next_sibling;
    }
    g_objs[slot].next_sibling = OLED_NO_SLOT;
    g_objs[slot].parent = OLED_NO_SLOT;
}

static void list_append(uint8_t parent, uint8_t slot) {
    uint8_t *cur = list_head_ptr(parent);
    while (*cur != OLED_NO_SLOT) {
        cur = &g_objs[*cur].next_sibling;
    }
    *cur = slot;
    g_objs[slot].parent = parent;
    g_objs[slot].next_sibling = OLED_NO_SLOT;
}

static void list_prepend(uint8_t parent, uint8_t slot) {
    uint8_t *head = list_head_ptr(parent);
    g_objs[slot].next_sibling = *head;
    *head = slot;
    g_objs[slot].parent = parent;
}

static void free_aux(OledObj *o) {
    if (o->aux_slot == OLED_NO_SLOT) return;
    if (o->kind == CH_OLED_KIND_TEXT && o->aux_slot < CH_OLED_MAX_TEXTS) {
        g_texts[o->aux_slot].used = 0u;
    } else if (o->kind == CH_OLED_KIND_SHAPE && o->aux_slot < CH_OLED_MAX_POLYS) {
        g_polys[o->aux_slot].used = 0u;
    } else if (o->kind == CH_OLED_KIND_DOTMAP && o->aux_slot < CH_OLED_MAX_DOTMAPS) {
        g_dots[o->aux_slot].used = 0u;
    }
    o->aux_slot = OLED_NO_SLOT;
}

static void remove_slot_recursive(uint8_t slot) {
    if (slot >= CH_OLED_MAX_OBJS || !g_objs[slot].active) return;
    /* Remove children first */
    while (g_objs[slot].first_child != OLED_NO_SLOT) {
        remove_slot_recursive(g_objs[slot].first_child);
    }
    list_unlink(slot);
    free_aux(&g_objs[slot]);
    if (g_stage.active && (g_stage.handle & 0xFFu) == slot) {
        g_stage.active = 0u;
    }
    g_objs[slot].active = 0u;
    g_objs[slot].kind = CH_OLED_KIND_NONE;
    g_objs[slot].gen24 = 0u;
    if (g_active_count > 0u) g_active_count--;
}

static int is_ancestor(uint8_t maybe_anc, uint8_t node) {
    uint8_t cur = node;
    for (uint8_t guard = 0u; cur != OLED_NO_SLOT && guard <= CH_OLED_MAX_OBJS; guard++) {
        if (cur == maybe_anc) return 1;
        cur = g_objs[cur].parent;
    }
    return 0;
}

static uint8_t subtree_depth(uint8_t slot) {
    uint8_t best = 0u;
    for (uint8_t c = g_objs[slot].first_child; c != OLED_NO_SLOT; c = g_objs[c].next_sibling) {
        uint8_t d = (uint8_t)(1u + subtree_depth(c));
        if (d > best) best = d;
    }
    return best;
}

static uint8_t node_depth(uint8_t slot) {
    uint8_t d = 0u;
    uint8_t cur = g_objs[slot].parent;
    while (cur != OLED_NO_SLOT && d <= CH_OLED_MAX_GROUP_DEPTH + 2u) {
        d++;
        cur = g_objs[cur].parent;
    }
    return d;
}

/* ---------------- Low-level 1bpp Framebuffer Primitives ---------------- */

static inline void fb_set_px(int x, int y, uint8_t col) {
    if (col == CH_OLED_COL_NONE) return;
    if ((unsigned)x >= CH_OLED_WIDTH || (unsigned)y >= CH_OLED_HEIGHT) return;
    size_t idx = (size_t)(y >> 3) * CH_OLED_WIDTH + (size_t)x;
    uint8_t bit = (uint8_t)(1u << (y & 7));
    if (col == CH_OLED_COL_ON) g_fb_curr[idx] |= bit;
    else g_fb_curr[idx] &= (uint8_t)~bit;
}

static void draw_glyph_5x7(int x0, int y0, char ch, uint8_t scale, uint8_t col) {
    unsigned char uc = (unsigned char)ch;
    const uint8_t *cols = NULL;
    static const uint8_t box_glyph[5] = { 0x7F, 0x41, 0x41, 0x41, 0x7F };
    if (uc >= 0x20u && uc <= 0x7Eu) {
        cols = g_font5x7[uc - 0x20u];
    } else {
        cols = box_glyph;
    }
    if (scale < 1u) scale = 1u;
    for (int cx = 0; cx < 5; cx++) {
        uint8_t bits = cols[cx];
        for (int cy = 0; cy < 7; cy++) {
            if (bits & (1u << cy)) {
                for (uint8_t sy = 0; sy < scale; sy++) {
                    for (uint8_t sx = 0; sx < scale; sx++) {
                        fb_set_px(x0 + cx * (int)scale + (int)sx,
                                  y0 + cy * (int)scale + (int)sy, col);
                    }
                }
            }
        }
    }
}

static void draw_text_raw(int x, int y, const char *s, uint8_t scale, uint8_t col) {
    int adv = 6 * (int)(scale ? scale : 1u);
    while (*s) {
        draw_glyph_5x7(x, y, *s++, scale, col);
        x += adv;
    }
}

/* Text measurement & line-wrapping helper */
static void text_measure(const OledObj *o, int *out_w, int *out_h) {
    int sc = (o->font_scale >= 1u) ? (int)o->font_scale : 1;
    int cw = 6 * sc;
    int ch = 8 * sc;
    int lh = ch + (int)o->line_sp;
    if (lh < 1) lh = 1;
    const char *s = (o->aux_slot < CH_OLED_MAX_TEXTS) ? g_texts[o->aux_slot].str : "";
    int wrap_w = (o->p0 > 0) ? (int)o->p0 : 0;
    int max_cols = (wrap_w > 0) ? (wrap_w / cw) : 0;
    if (wrap_w > 0 && max_cols < 1) max_cols = 1;

    int max_w = 0;
    int lines = 1;
    int col = 0;
    for (size_t i = 0; s[i] != '\0'; i++) {
        if (s[i] == '\n') {
            int lw = col * cw;
            if (lw > max_w) max_w = lw;
            col = 0;
            lines++;
            continue;
        }
        if (max_cols > 0 && col >= max_cols) {
            int lw = col * cw;
            if (lw > max_w) max_w = lw;
            col = 0;
            lines++;
        }
        col++;
    }
    int lw = col * cw;
    if (lw > max_w) max_w = lw;
    if (max_w > 0 && sc > 0) max_w -= sc; /* trim trailing 1-char-gap */
    *out_w = max_w;
    *out_h = (lines > 0) ? ((lines - 1) * lh + 7 * sc) : (7 * sc);
}

static void obj_local_size(const OledObj *o, int *out_w, int *out_h) {
    switch (o->kind) {
        case CH_OLED_KIND_RECT:
        case CH_OLED_KIND_ROUNDRECT:
            *out_w = (o->p0 > 0) ? (int)o->p0 : 0;
            *out_h = (o->p1 > 0) ? (int)o->p1 : 0;
            break;
        case CH_OLED_KIND_CIRCLE:
        case CH_OLED_KIND_POLYGON: {
            int r = (o->p0 >= 0) ? (int)o->p0 : 0;
            *out_w = 2 * r + 1;
            *out_h = 2 * r + 1;
            break;
        }
        case CH_OLED_KIND_SHAPE:
            if (o->aux_slot < CH_OLED_MAX_POLYS && g_polys[o->aux_slot].count >= 3u) {
                const OledPoly *pl = &g_polys[o->aux_slot];
                *out_w = (int)(pl->max_x - pl->min_x + 1);
                *out_h = (int)(pl->max_y - pl->min_y + 1);
            } else {
                *out_w = 0; *out_h = 0;
            }
            break;
        case CH_OLED_KIND_LINE: {
            int dx = abs((int)o->p2 - (int)o->p0);
            int dy = abs((int)o->p3 - (int)o->p1);
            *out_w = dx + 1;
            *out_h = dy + 1;
            break;
        }
        case CH_OLED_KIND_TEXT:
            text_measure(o, out_w, out_h);
            break;
        case CH_OLED_KIND_DOTMAP:
            *out_w = (int)o->p0;
            *out_h = (int)o->p1;
            break;
        default:
            *out_w = 0; *out_h = 0;
            break;
    }
}

/* ---------------- 2D Affine Transform Helpers ---------------- */

static OledXform2D xf_identity(void) {
    OledXform2D m = { 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 1.0f };
    return m;
}

static OledXform2D xf_compose(OledXform2D parent, const OledObj *o) {
    float rad = o->rot * (float)(M_PI / 180.0);
    float cs = cosf(rad);
    float sn = sinf(rad);
    /* Local matrix: T(x, y) * R(rot) * S(sx, sy) */
    float la = cs * o->sx;
    float lb = -sn * o->sy;
    float lc = sn * o->sx;
    float ld = cs * o->sy;

    OledXform2D out;
    out.a  = parent.a * la + parent.b * lc;
    out.b  = parent.a * lb + parent.b * ld;
    out.c  = parent.c * la + parent.d * lc;
    out.d  = parent.c * lb + parent.d * ld;
    out.tx = parent.a * o->x + parent.b * o->y + parent.tx;
    out.ty = parent.c * o->x + parent.d * o->y + parent.ty;
    return out;
}

static int xf_is_translation_only(const OledXform2D *m) {
    return fabsf(m->a - 1.0f) < 1e-4f && fabsf(m->d - 1.0f) < 1e-4f &&
           fabsf(m->b) < 1e-4f && fabsf(m->c) < 1e-4f;
}

/* ---------------- Shape Sample Functions (local grid [0..w-1, 0..h-1]) ---------------- */

static float dist_point_seg_sq(float px, float py, float x1, float y1, float x2, float y2) {
    float vx = x2 - x1, vy = y2 - y1;
    float wx = px - x1, wy = py - y1;
    float len2 = vx * vx + vy * vy;
    float t = (len2 > 1e-6f) ? ((wx * vx + wy * vy) / len2) : 0.0f;
    if (t < 0.0f) t = 0.0f;
    else if (t > 1.0f) t = 1.0f;
    float dx = px - (x1 + t * vx);
    float dy = py - (y1 + t * vy);
    return dx * dx + dy * dy;
}

static int point_in_poly_f(float px, float py, const float vx[], const float vy[], int n) {
    int inside = 0;
    for (int i = 0, j = n - 1; i < n; j = i++) {
        if (((vy[i] > py) != (vy[j] > py)) &&
            (px < (vx[j] - vx[i]) * (py - vy[i]) / (vy[j] - vy[i] + 1e-9f) + vx[i])) {
            inside = !inside;
        }
    }
    return inside;
}

static uint8_t sample_rect(const OledObj *o, int lx, int ly, int w, int h) {
    if (lx < 0 || ly < 0 || lx >= w || ly >= h) return CH_OLED_COL_NONE;
    int lw = (o->line_col != CH_OLED_COL_NONE && o->line_w > 0) ? (int)o->line_w : 0;
    if (lw > 0 && (lx < lw || ly < lw || lx >= w - lw || ly >= h - lw)) {
        return o->line_col;
    }
    return o->fill_col;
}

static uint8_t sample_roundrect(const OledObj *o, int lx, int ly, int w, int h) {
    if (lx < 0 || ly < 0 || lx >= w || ly >= h) return CH_OLED_COL_NONE;
    float cr = (float)(o->p2 > 0 ? o->p2 : 0);
    float max_cr = 0.5f * (float)(w < h ? w : h);
    if (cr > max_cr) cr = max_cr;
    float px = (float)lx + 0.5f - 0.5f * (float)w;
    float py = (float)ly + 0.5f - 0.5f * (float)h;
    float bx = 0.5f * (float)w - cr;
    float by = 0.5f * (float)h - cr;
    float qx = fabsf(px) - bx;
    float qy = fabsf(py) - by;
    float mx = qx > 0.0f ? qx : 0.0f;
    float my = qy > 0.0f ? qy : 0.0f;
    float inside_d = (qx > qy ? qx : qy);
    if (inside_d > 0.0f) inside_d = 0.0f;
    float sdf = sqrtf(mx * mx + my * my) + inside_d - cr;
    if (sdf > 0.0f) return CH_OLED_COL_NONE;
    if (o->line_col != CH_OLED_COL_NONE && o->line_w > 0 && sdf > -(float)o->line_w) {
        return o->line_col;
    }
    return o->fill_col;
}

static uint8_t sample_circle(const OledObj *o, int lx, int ly) {
    int r = (o->p0 >= 0) ? (int)o->p0 : 0;
    float dx = (float)(lx - r);
    float dy = (float)(ly - r);
    float d2 = dx * dx + dy * dy;
    float ro = (float)r + 0.5f;
    if (d2 > ro * ro) return CH_OLED_COL_NONE;
    if (o->line_col != CH_OLED_COL_NONE && o->line_w > 0) {
        float ri = ro - (float)o->line_w;
        if (ri <= 0.0f || d2 > ri * ri) return o->line_col;
    }
    return o->fill_col;
}

static uint8_t sample_dotmap(const OledObj *o, int lx, int ly) {
    if (o->aux_slot >= CH_OLED_MAX_DOTMAPS) return CH_OLED_COL_NONE;
    const OledDotMap *dm = &g_dots[o->aux_slot];
    if (lx < 0 || ly < 0 || lx >= (int)dm->w || ly >= (int)dm->h) return CH_OLED_COL_NONE;
    uint32_t idx = (uint32_t)ly * (uint32_t)dm->w + (uint32_t)lx;
    uint8_t v = (dm->bits[idx >> 2] >> ((idx & 3u) * 2u)) & 0x03u;
    if (v == 1u) return CH_OLED_COL_OFF;
    if (v == 2u) return CH_OLED_COL_ON;
    return CH_OLED_COL_NONE;
}

/* Generic rasterizer for grid-based objects (handles translation-only fast path & full affine) */
static void raster_grid_obj(const OledObj *o, const OledXform2D *m,
                            int w, int h,
                            const float *poly_vx, const float *poly_vy, int poly_n) {
    if (w <= 0 || h <= 0) return;
    float ox = o->ax * (float)w;
    float oy = o->ay * (float)h;

    if (xf_is_translation_only(m)) {
        int base_x = (int)floorf(m->tx - ox + 0.5f);
        int base_y = (int)floorf(m->ty - oy + 0.5f);
        int x0 = (base_x < 0) ? -base_x : 0;
        int y0 = (base_y < 0) ? -base_y : 0;
        int x1 = (base_x + w > (int)CH_OLED_WIDTH) ? ((int)CH_OLED_WIDTH - base_x) : w;
        int y1 = (base_y + h > (int)CH_OLED_HEIGHT) ? ((int)CH_OLED_HEIGHT - base_y) : h;
        float lw2 = (float)o->line_w * (float)o->line_w;

        for (int ly = y0; ly < y1; ly++) {
            for (int lx = x0; lx < x1; lx++) {
                uint8_t col = CH_OLED_COL_NONE;
                if (o->kind == CH_OLED_KIND_RECT) col = sample_rect(o, lx, ly, w, h);
                else if (o->kind == CH_OLED_KIND_ROUNDRECT) col = sample_roundrect(o, lx, ly, w, h);
                else if (o->kind == CH_OLED_KIND_CIRCLE) col = sample_circle(o, lx, ly);
                else if (o->kind == CH_OLED_KIND_DOTMAP) col = sample_dotmap(o, lx, ly);
                else if (poly_n >= 3) {
                    float px = (float)lx + 0.5f;
                    float py = (float)ly + 0.5f;
                    if (point_in_poly_f(px, py, poly_vx, poly_vy, poly_n)) {
                        col = o->fill_col;
                        if (o->line_col != CH_OLED_COL_NONE && o->line_w > 0) {
                            for (int i = 0, j = poly_n - 1; i < poly_n; j = i++) {
                                if (dist_point_seg_sq(px, py, poly_vx[j], poly_vy[j], poly_vx[i], poly_vy[i]) <= lw2) {
                                    col = o->line_col;
                                    break;
                                }
                            }
                        }
                    }
                }
                if (col != CH_OLED_COL_NONE) fb_set_px(base_x + lx, base_y + ly, col);
            }
        }
        return;
    }

    /* Full affine transform (rotation / scale / flip): compute screen AABB & inverse map */
    float det = m->a * m->d - m->b * m->c;
    if (fabsf(det) < 1e-6f) return;
    float inv_det = 1.0f / det;
    float ia =  m->d * inv_det;
    float ib = -m->b * inv_det;
    float ic = -m->c * inv_det;
    float id =  m->a * inv_det;

    float cx[4] = { -ox, (float)w - ox, (float)w - ox, -ox };
    float cy[4] = { -oy, -oy, (float)h - oy, (float)h - oy };
    float min_sx = 1e9f, min_sy = 1e9f, max_sx = -1e9f, max_sy = -1e9f;
    for (int i = 0; i < 4; i++) {
        float sx = m->a * cx[i] + m->b * cy[i] + m->tx;
        float sy = m->c * cx[i] + m->d * cy[i] + m->ty;
        if (sx < min_sx) min_sx = sx;
        if (sy < min_sy) min_sy = sy;
        if (sx > max_sx) max_sx = sx;
        if (sy > max_sy) max_sy = sy;
    }
    int x0 = (int)floorf(min_sx); if (x0 < 0) x0 = 0;
    int y0 = (int)floorf(min_sy); if (y0 < 0) y0 = 0;
    int x1 = (int)ceilf(max_sx);  if (x1 > (int)CH_OLED_WIDTH) x1 = (int)CH_OLED_WIDTH;
    int y1 = (int)ceilf(max_sy);  if (y1 > (int)CH_OLED_HEIGHT) y1 = (int)CH_OLED_HEIGHT;
    float lw2 = (float)o->line_w * (float)o->line_w;

    for (int sy = y0; sy < y1; sy++) {
        for (int sx = x0; sx < x1; sx++) {
            float dx = ((float)sx + 0.5f) - m->tx;
            float dy = ((float)sy + 0.5f) - m->ty;
            float fx = ia * dx + ib * dy + ox;
            float fy = ic * dx + id * dy + oy;
            int lx = (int)floorf(fx);
            int ly = (int)floorf(fy);
            if (lx < 0 || ly < 0 || lx >= w || ly >= h) continue;
            uint8_t col = CH_OLED_COL_NONE;
            if (o->kind == CH_OLED_KIND_RECT) col = sample_rect(o, lx, ly, w, h);
            else if (o->kind == CH_OLED_KIND_ROUNDRECT) col = sample_roundrect(o, lx, ly, w, h);
            else if (o->kind == CH_OLED_KIND_CIRCLE) col = sample_circle(o, lx, ly);
            else if (o->kind == CH_OLED_KIND_DOTMAP) col = sample_dotmap(o, lx, ly);
            else if (poly_n >= 3) {
                if (point_in_poly_f(fx, fy, poly_vx, poly_vy, poly_n)) {
                    col = o->fill_col;
                    if (o->line_col != CH_OLED_COL_NONE && o->line_w > 0) {
                        for (int i = 0, j = poly_n - 1; i < poly_n; j = i++) {
                            if (dist_point_seg_sq(fx, fy, poly_vx[j], poly_vy[j], poly_vx[i], poly_vy[i]) <= lw2) {
                                col = o->line_col;
                                break;
                            }
                        }
                    }
                }
            }
            if (col != CH_OLED_COL_NONE) fb_set_px(sx, sy, col);
        }
    }
}

static void draw_line_thick(int x0, int y0, int x1, int y1, int lw, uint8_t col) {
    if (col == CH_OLED_COL_NONE) return;
    int dx = abs(x1 - x0), sx = (x0 < x1) ? 1 : -1;
    int dy = -abs(y1 - y0), sy = (y0 < y1) ? 1 : -1;
    int err = dx + dy;
    int r0 = -(lw - 1) / 2;
    int r1 = r0 + (lw > 0 ? lw : 1);
    for (;;) {
        for (int oy = r0; oy < r1; oy++) {
            for (int ox = r0; ox < r1; ox++) {
                fb_set_px(x0 + ox, y0 + oy, col);
            }
        }
        if (x0 == x1 && y0 == y1) break;
        int e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
}

static void raster_line_obj(const OledObj *o, const OledXform2D *m) {
    uint8_t col = (o->line_col != CH_OLED_COL_NONE) ? o->line_col : o->fill_col;
    if (col == CH_OLED_COL_NONE) return;
    /* Endpoints relative to midpoint so Line.setXY/setRot/setScale work naturally */
    float mid_x = 0.5f * ((float)o->p0 + (float)o->p2);
    float mid_y = 0.5f * ((float)o->p1 + (float)o->p3);
    float lx0 = (float)o->p0 - mid_x, ly0 = (float)o->p1 - mid_y;
    float lx1 = (float)o->p2 - mid_x, ly1 = (float)o->p3 - mid_y;
    int sx0 = (int)floorf(m->a * lx0 + m->b * ly0 + m->tx + 0.5f);
    int sy0 = (int)floorf(m->c * lx0 + m->d * ly0 + m->ty + 0.5f);
    int sx1 = (int)floorf(m->a * lx1 + m->b * ly1 + m->tx + 0.5f);
    int sy1 = (int)floorf(m->c * lx1 + m->d * ly1 + m->ty + 0.5f);
    draw_line_thick(sx0, sy0, sx1, sy1, (int)(o->line_w ? o->line_w : 1u), col);
}

static void raster_text_obj(const OledObj *o, const OledXform2D *m) {
    if (o->fill_col == CH_OLED_COL_NONE || o->aux_slot >= CH_OLED_MAX_TEXTS) return;
    const char *s = g_texts[o->aux_slot].str;
    if (!s[0]) return;
    int tw = 0, th = 0;
    text_measure(o, &tw, &th);
    uint8_t sc = (o->font_scale >= 1u) ? o->font_scale : 1u;
    int cw = 6 * (int)sc;
    int lh = 8 * (int)sc + (int)o->line_sp;
    if (lh < 1) lh = 1;
    int wrap_w = (o->p0 > 0) ? (int)o->p0 : 0;
    int max_cols = (wrap_w > 0) ? (wrap_w / cw) : 0;
    if (wrap_w > 0 && max_cols < 1) max_cols = 1;

    float ox = o->ax * (float)tw;
    float oy = o->ay * (float)th;
    int base_x = (int)floorf(m->tx - ox + 0.5f);
    int base_y = (int)floorf(m->ty - oy + 0.5f);

    int col = 0, row = 0;
    for (size_t i = 0; s[i] != '\0'; i++) {
        if (s[i] == '\n') {
            col = 0; row++;
            continue;
        }
        if (max_cols > 0 && col >= max_cols) {
            col = 0; row++;
        }
        draw_glyph_5x7(base_x + col * cw, base_y + row * lh, s[i], sc, o->fill_col);
        col++;
    }
}

static void render_node(uint8_t slot, OledXform2D parent_xf, uint8_t depth) {
    if (slot >= CH_OLED_MAX_OBJS || depth > CH_OLED_MAX_GROUP_DEPTH + 1u) return;
    const OledObj *o = &g_objs[slot];
    if (!o->active || !o->shown || o->blink_hidden) return;
    if (fabsf(o->sx) < 1e-6f || fabsf(o->sy) < 1e-6f) return;

    OledXform2D m = xf_compose(parent_xf, o);
    if (o->kind == CH_OLED_KIND_GROUP) {
        for (uint8_t c = o->first_child; c != OLED_NO_SLOT; c = g_objs[c].next_sibling) {
            render_node(c, m, (uint8_t)(depth + 1u));
        }
        return;
    }

    int w = 0, h = 0;
    obj_local_size(o, &w, &h);
    if (o->kind == CH_OLED_KIND_LINE) {
        raster_line_obj(o, &m);
    } else if (o->kind == CH_OLED_KIND_TEXT) {
        raster_text_obj(o, &m);
    } else if (o->kind == CH_OLED_KIND_POLYGON) {
        int r = (o->p0 >= 0) ? (int)o->p0 : 0;
        int sides = (o->p1 >= 3 && o->p1 <= (int)CH_OLED_MAX_PTS) ? (int)o->p1 : 3;
        float vx[CH_OLED_MAX_PTS], vy[CH_OLED_MAX_PTS];
        for (int i = 0; i < sides; i++) {
            float ang = -0.5f * (float)M_PI + (2.0f * (float)M_PI * (float)i) / (float)sides;
            vx[i] = (float)r + 0.5f + (float)r * cosf(ang);
            vy[i] = (float)r + 0.5f + (float)r * sinf(ang);
        }
        raster_grid_obj(o, &m, w, h, vx, vy, sides);
    } else if (o->kind == CH_OLED_KIND_SHAPE) {
        if (o->aux_slot < CH_OLED_MAX_POLYS && g_polys[o->aux_slot].count >= 3u) {
            const OledPoly *pl = &g_polys[o->aux_slot];
            float vx[CH_OLED_MAX_PTS], vy[CH_OLED_MAX_PTS];
            for (int i = 0; i < (int)pl->count; i++) {
                vx[i] = (float)(pl->pts[i][0] - pl->min_x) + 0.5f;
                vy[i] = (float)(pl->pts[i][1] - pl->min_y) + 0.5f;
            }
            raster_grid_obj(o, &m, w, h, vx, vy, (int)pl->count);
        }
    } else {
        raster_grid_obj(o, &m, w, h, NULL, NULL, 0);
    }
}

static void render_idle_banner(void) {
    memset(g_fb_curr, 0x00, sizeof(g_fb_curr));
    /* Outer 1px frame */
    for (int x = 0; x < 128; x++) {
        fb_set_px(x, 0, CH_OLED_COL_ON);
        fb_set_px(x, 63, CH_OLED_COL_ON);
    }
    for (int y = 0; y < 64; y++) {
        fb_set_px(0, y, CH_OLED_COL_ON);
        fb_set_px(127, y, CH_OLED_COL_ON);
    }
    draw_text_raw(14, 14, "CHAINO OLED", 1, CH_OLED_COL_ON);
    char line2[24];
    if (g_boot_is_slave) {
        snprintf(line2, sizeof(line2), "SLAVE 0x%02X", (unsigned)g_boot_addr);
    } else {
        snprintf(line2, sizeof(line2), "MASTER READY");
    }
    draw_text_raw(16, 36, line2, 1, CH_OLED_COL_ON);
}

static void render_scene_and_diff(void) {
    if (g_idle_banner_mode && g_active_count == 0u) {
        render_idle_banner();
    } else {
        memset(g_fb_curr, (g_cfg.bg == CH_OLED_COL_ON) ? 0xFF : 0x00, sizeof(g_fb_curr));
        OledXform2D id = xf_identity();
        for (uint8_t s = g_root_head; s != OLED_NO_SLOT; s = g_objs[s].next_sibling) {
            render_node(s, id, 0u);
        }
    }

    uint8_t diff_mask = 0u;
    for (uint8_t p = 0u; p < CH_OLED_PAGES; p++) {
        size_t off = (size_t)p * CH_OLED_WIDTH;
        if (g_force_refresh || memcmp(g_fb_curr + off, g_fb_prev + off, CH_OLED_WIDTH) != 0) {
            diff_mask |= (uint8_t)(1u << p);
        }
    }
    if (diff_mask != 0u) {
        memcpy(g_fb_prev, g_fb_curr, CH_OLED_FB_BYTES);
        g_pending_pages |= diff_mask;
        g_frame_count++;
    }
    g_force_refresh = 0u;
    g_dirty = 0u;
}

static void pump_pending_pages(int yield_for_i2c) {
    if (!g_hw_ready) return;
    for (uint8_t p = 0u; p < CH_OLED_PAGES; p++) {
        uint8_t bit = (uint8_t)(1u << p);
        if ((g_pending_pages & bit) == 0u) continue;
        if (yield_for_i2c && rp_hal_i2c_slave_has_rx()) {
            return; /* yield to incoming I2C frame immediately */
        }
        rp_hal_oled_hw_send_page(p, g_fb_prev + (size_t)p * CH_OLED_WIDTH);
        g_pending_pages &= (uint8_t)~bit;
        g_spi_page_count++;
    }
}

static int step_motion_and_blink(float dt) {
    int changed = 0;
    for (uint8_t i = 0u; i < CH_OLED_MAX_OBJS; i++) {
        OledObj *o = &g_objs[i];
        if (!o->active) continue;
        if (o->dx != 0.0f) { o->x += o->dx * dt; changed = 1; }
        if (o->dy != 0.0f) { o->y += o->dy * dt; changed = 1; }
        if (o->drot != 0.0f) { o->rot += o->drot * dt; changed = 1; }
        if (o->blink_rem != 0u && o->blink_secs > 0.0f) {
            o->blink_acc += dt;
            float half = 0.5f * o->blink_secs;
            if (half < 0.005f) half = 0.005f;
            while (o->blink_acc >= half && o->blink_rem != 0u) {
                o->blink_acc -= half;
                o->blink_hidden = (uint8_t)!o->blink_hidden;
                changed = 1;
                if (!o->blink_hidden && o->blink_rem != 0xFFFFFFFFu) {
                    o->blink_rem--;
                    if (o->blink_rem == 0u) o->blink_acc = 0.0f;
                }
            }
        }
    }
    return changed;
}

/* ---------------- Public Engine API ---------------- */

void chaino_oled_boot_init(uint8_t active_addr, int is_slave) {
    g_boot_addr = active_addr;
    g_boot_is_slave = (uint8_t)(is_slave ? 1u : 0u);
    if (!g_hw_ready) {
        g_hw_ready = (rp_hal_oled_hw_init() == 0) ? 1u : 0u;
    }
    g_force_refresh = 1u;
    chaino_oled_reset(1);
    chaino_oled_flush(rp_hal_micros());
}

void chaino_oled_reset(int show_idle_banner) {
    memset(g_objs, 0, sizeof(g_objs));
    memset(g_texts, 0, sizeof(g_texts));
    memset(g_polys, 0, sizeof(g_polys));
    memset(g_dots, 0, sizeof(g_dots));
    memset(&g_stage, 0, sizeof(g_stage));
    g_root_head = OLED_NO_SLOT;
    g_active_count = 0u;

    g_cfg.fps = CH_OLED_DEFAULT_FPS;
    g_cfg.bg = CH_OLED_COL_OFF;
    g_cfg.contrast = 0xCFu;
    g_cfg.flags = CH_OLED_FLAG_POWER;
    g_idle_banner_mode = (uint8_t)(show_idle_banner ? 1u : 0u);
    g_last_tick_us = rp_hal_micros();
    g_dirty = 1u;

    if (g_hw_ready) {
        rp_hal_oled_hw_set_power(1);
        rp_hal_oled_hw_set_contrast(g_cfg.contrast);
        rp_hal_oled_hw_set_invert(0);
        rp_hal_oled_hw_set_rotation(0);
    }
}

void chaino_oled_open(void) {
    if (!g_hw_ready) {
        g_hw_ready = (rp_hal_oled_hw_init() == 0) ? 1u : 0u;
        g_force_refresh = 1u;
    }
    g_idle_banner_mode = 0u;
    g_last_tick_us = rp_hal_micros();
    g_dirty = 1u;
}

void chaino_oled_close(void) {
    chaino_oled_reset(1);
    chaino_oled_flush(rp_hal_micros());
}

void chaino_oled_clear(void) {
    while (g_root_head != OLED_NO_SLOT) {
        remove_slot_recursive(g_root_head);
    }
    memset(&g_stage, 0, sizeof(g_stage));
    g_idle_banner_mode = 0u;
    g_dirty = 1u;
}

void chaino_oled_flush(uint64_t now_us) {
    g_last_tick_us = now_us;
    render_scene_and_diff();
    pump_pending_pages(0);
}

void chaino_oled_service(uint64_t now_us) {
    if (!g_hw_ready) return;

    /* 1. Drain any remaining dirty pages from previous frame first (yielding to I2C RX) */
    if (g_pending_pages != 0u) {
        pump_pending_pages(1);
        if (g_pending_pages != 0u) return;
    }

    /* 2. Fixed FPS tick */
    if (g_cfg.fps == 0u || (g_cfg.flags & CH_OLED_FLAG_FREEZE) != 0u) {
        return;
    }
    uint64_t period_us = 1000000ull / (uint64_t)g_cfg.fps;
    if (g_last_tick_us == 0u || now_us < g_last_tick_us) {
        g_last_tick_us = now_us;
    }
    uint64_t elapsed = now_us - g_last_tick_us;
    if (elapsed < period_us) {
        return;
    }

    uint32_t ticks = (uint32_t)(elapsed / period_us);
    if (ticks > OLED_MAX_CATCHUP_TICKS) {
        ticks = OLED_MAX_CATCHUP_TICKS;
        g_last_tick_us = now_us;
    } else {
        g_last_tick_us += (uint64_t)ticks * period_us;
    }

    float dt = 1.0f / (float)g_cfg.fps;
    for (uint32_t t = 0u; t < ticks; t++) {
        if (step_motion_and_blink(dt)) g_dirty = 1u;
    }

    if (g_dirty) {
        render_scene_and_diff();
        pump_pending_pages(1);
    }
}

uint8_t chaino_oled_count(void) {
    return g_active_count;
}

int chaino_oled_config(uint8_t mask, const ch_OledConfig *in_cfg, ch_OledConfig *out_cfg,
                       uint64_t now_us, char *err, size_t err_cap) {
    if (in_cfg && mask != 0u) {
        if (mask & CH_OLED_CFG_FPS) {
            if (in_cfg->fps > CH_OLED_MAX_FPS) {
                if (err && err_cap) snprintf(err, err_cap, "fps must be 0..%u", CH_OLED_MAX_FPS);
                return -1;
            }
            g_cfg.fps = in_cfg->fps;
            g_last_tick_us = now_us;
        }
        if (mask & CH_OLED_CFG_BG) {
            g_cfg.bg = (in_cfg->bg != 0u) ? CH_OLED_COL_ON : CH_OLED_COL_OFF;
            g_dirty = 1u;
        }
        if (mask & CH_OLED_CFG_CONTRAST) {
            g_cfg.contrast = in_cfg->contrast;
            if (g_hw_ready) rp_hal_oled_hw_set_contrast(g_cfg.contrast);
        }
        if (mask & CH_OLED_CFG_INVERT) {
            if (in_cfg->flags & CH_OLED_FLAG_INVERT) g_cfg.flags |= CH_OLED_FLAG_INVERT;
            else g_cfg.flags &= (uint8_t)~CH_OLED_FLAG_INVERT;
            if (g_hw_ready) rp_hal_oled_hw_set_invert((g_cfg.flags & CH_OLED_FLAG_INVERT) != 0u);
        }
        if (mask & CH_OLED_CFG_ROT180) {
            if (in_cfg->flags & CH_OLED_FLAG_ROT180) g_cfg.flags |= CH_OLED_FLAG_ROT180;
            else g_cfg.flags &= (uint8_t)~CH_OLED_FLAG_ROT180;
            if (g_hw_ready) rp_hal_oled_hw_set_rotation((g_cfg.flags & CH_OLED_FLAG_ROT180) != 0u);
            g_dirty = 1u;
            /* Every byte pattern is valid image data, including alternating rows (0xAA). */
            g_force_refresh = 1u;
        }
        if (mask & CH_OLED_CFG_POWER) {
            if (in_cfg->flags & CH_OLED_FLAG_POWER) g_cfg.flags |= CH_OLED_FLAG_POWER;
            else g_cfg.flags &= (uint8_t)~CH_OLED_FLAG_POWER;
            if (g_hw_ready) rp_hal_oled_hw_set_power((g_cfg.flags & CH_OLED_FLAG_POWER) != 0u);
        }
        if (mask & CH_OLED_CFG_FREEZE) {
            int was_frozen = (g_cfg.flags & CH_OLED_FLAG_FREEZE) != 0u;
            int now_frozen = (in_cfg->flags & CH_OLED_FLAG_FREEZE) != 0u;
            if (now_frozen) g_cfg.flags |= CH_OLED_FLAG_FREEZE;
            else g_cfg.flags &= (uint8_t)~CH_OLED_FLAG_FREEZE;
            if (was_frozen && !now_frozen) {
                /* Reset tick baseline on unfreeze so animated objects don't jump */
                g_last_tick_us = now_us;
            }
        }
    }
    if (out_cfg) *out_cfg = g_cfg;
    return 0;
}

int chaino_oled_obj_new(uint8_t kind, uint8_t color, int16_t p0, int16_t p1, int16_t p2, int16_t p3,
                        uint32_t *out_handle, char *err, size_t err_cap) {
    if (kind < CH_OLED_KIND_RECT || kind > CH_OLED_KIND_GROUP) {
        if (err && err_cap) snprintf(err, err_cap, "invalid oled object kind");
        return -1;
    }
    uint8_t slot = OLED_NO_SLOT;
    for (uint8_t i = 0u; i < CH_OLED_MAX_OBJS; i++) {
        if (!g_objs[i].active) { slot = i; break; }
    }
    if (slot == OLED_NO_SLOT) {
        if (err && err_cap) snprintf(err, err_cap, "too many OLED objects (max %u)", CH_OLED_MAX_OBJS);
        return -1;
    }

    uint8_t aux = OLED_NO_SLOT;
    if (kind == CH_OLED_KIND_TEXT) {
        for (uint8_t i = 0u; i < CH_OLED_MAX_TEXTS; i++) {
            if (!g_texts[i].used) { aux = i; break; }
        }
        if (aux == OLED_NO_SLOT) {
            if (err && err_cap) snprintf(err, err_cap, "too many OLED Text objects (max %u)", CH_OLED_MAX_TEXTS);
            return -1;
        }
        memset(&g_texts[aux], 0, sizeof(g_texts[aux]));
        g_texts[aux].used = 1u;
    } else if (kind == CH_OLED_KIND_SHAPE) {
        for (uint8_t i = 0u; i < CH_OLED_MAX_POLYS; i++) {
            if (!g_polys[i].used) { aux = i; break; }
        }
        if (aux == OLED_NO_SLOT) {
            if (err && err_cap) snprintf(err, err_cap, "too many OLED Shape objects (max %u)", CH_OLED_MAX_POLYS);
            return -1;
        }
        memset(&g_polys[aux], 0, sizeof(g_polys[aux]));
        g_polys[aux].used = 1u;
    } else if (kind == CH_OLED_KIND_DOTMAP) {
        if (p0 < 1 || p0 > (int16_t)CH_OLED_DOTMAP_MAX_DIM ||
            p1 < 1 || p1 > (int16_t)CH_OLED_DOTMAP_MAX_DIM) {
            if (err && err_cap) snprintf(err, err_cap, "DotMap size must be 1..%u", CH_OLED_DOTMAP_MAX_DIM);
            return -1;
        }
        for (uint8_t i = 0u; i < CH_OLED_MAX_DOTMAPS; i++) {
            if (!g_dots[i].used) { aux = i; break; }
        }
        if (aux == OLED_NO_SLOT) {
            if (err && err_cap) snprintf(err, err_cap, "too many OLED DotMap objects (max %u)", CH_OLED_MAX_DOTMAPS);
            return -1;
        }
        memset(&g_dots[aux], 0, sizeof(g_dots[aux]));
        g_dots[aux].used = 1u;
        g_dots[aux].w = (uint8_t)p0;
        g_dots[aux].h = (uint8_t)p1;
    }

    OledObj *o = &g_objs[slot];
    memset(o, 0, sizeof(*o));
    o->active = 1u;
    o->kind = kind;
    o->shown = 1u;
    o->gen24 = alloc_gen();
    o->parent = OLED_NO_SLOT;
    o->first_child = OLED_NO_SLOT;
    o->next_sibling = OLED_NO_SLOT;
    o->x = 64.0f;
    o->y = 32.0f;
    o->ax = 0.5f;
    o->ay = 0.5f;
    o->sx = 1.0f;
    o->sy = 1.0f;
    o->fill_col = (color <= CH_OLED_COL_NONE) ? color : CH_OLED_COL_ON;
    o->line_col = (kind == CH_OLED_KIND_LINE) ? o->fill_col : CH_OLED_COL_NONE;
    o->line_w = 1u;
    o->font_id = 0u;
    o->font_scale = 1u;
    o->line_sp = 0;
    o->aux_slot = aux;
    o->p0 = p0; o->p1 = p1; o->p2 = p2; o->p3 = p3;

    if (kind == CH_OLED_KIND_ROUNDRECT && p2 < 0) {
        int m = (p0 < p1) ? (int)p0 : (int)p1;
        o->p2 = (int16_t)(m / 5);
    }
    if (kind == CH_OLED_KIND_LINE) {
        o->x = 0.5f * ((float)p0 + (float)p2);
        o->y = 0.5f * ((float)p1 + (float)p3);
    }

    list_append(OLED_NO_SLOT, slot);
    g_active_count++;
    g_idle_banner_mode = 0u;
    g_dirty = 1u;

    if (out_handle) *out_handle = make_handle(slot, o->gen24);
    return 0;
}

int chaino_oled_obj_remove(uint32_t handle) {
    int slot = resolve_slot(handle);
    if (slot < 0) return 0; /* idempotent */
    remove_slot_recursive((uint8_t)slot);
    g_dirty = 1u;
    return 0;
}

int chaino_oled_obj_set_xform(uint32_t handle, uint8_t mask, const float vals[7],
                              char *err, size_t err_cap) {
    int slot = resolve_slot(handle);
    if (slot < 0) {
        if (err && err_cap) snprintf(err, err_cap, "OLED object handle is invalid or removed");
        return -1;
    }
    OledObj *o = &g_objs[slot];
    if (mask & CH_OLED_XF_X)   o->x   = vals[0];
    if (mask & CH_OLED_XF_Y)   o->y   = vals[1];
    if (mask & CH_OLED_XF_AX)  o->ax  = vals[2];
    if (mask & CH_OLED_XF_AY)  o->ay  = vals[3];
    if (mask & CH_OLED_XF_ROT) o->rot = vals[4];
    if (mask & CH_OLED_XF_SX)  o->sx  = vals[5];
    if (mask & CH_OLED_XF_SY)  o->sy  = vals[6];
    g_dirty = 1u;
    return 0;
}

int chaino_oled_obj_set_style(uint32_t handle, uint16_t mask,
                              uint8_t fill, uint8_t line_col, uint8_t line_w, uint8_t st_flags,
                              uint8_t font_id, uint8_t font_scale, int8_t line_sp,
                              int16_t p0, int16_t p1, int16_t p2, int16_t p3,
                              char *err, size_t err_cap) {
    int slot = resolve_slot(handle);
    if (slot < 0) {
        if (err && err_cap) snprintf(err, err_cap, "OLED object handle is invalid or removed");
        return -1;
    }
    OledObj *o = &g_objs[slot];
    if (mask & CH_OLED_ST_FILL) {
        o->fill_col = (fill <= CH_OLED_COL_NONE) ? fill : CH_OLED_COL_ON;
        if (o->kind == CH_OLED_KIND_LINE) o->line_col = o->fill_col;
    }
    if (mask & CH_OLED_ST_LINE_COL) {
        o->line_col = (line_col <= CH_OLED_COL_NONE) ? line_col : CH_OLED_COL_NONE;
        if (o->kind == CH_OLED_KIND_LINE) o->fill_col = o->line_col;
    }
    if (mask & CH_OLED_ST_LINE_W) {
        o->line_w = (line_w < 1u) ? 1u : (line_w > 8u ? 8u : line_w);
    }
    if (mask & CH_OLED_ST_VISIBLE) {
        o->shown = (st_flags & CH_OLED_STF_SHOWN) ? 1u : 0u;
    }
    if (mask & CH_OLED_ST_ORDER) {
        uint8_t par = o->parent;
        if (st_flags & CH_OLED_STF_TO_FRONT) {
            list_unlink((uint8_t)slot);
            list_append(par, (uint8_t)slot);
        } else if (st_flags & CH_OLED_STF_TO_BACK) {
            list_unlink((uint8_t)slot);
            list_prepend(par, (uint8_t)slot);
        }
    }
    if (mask & CH_OLED_ST_P0) o->p0 = p0;
    if (mask & CH_OLED_ST_P1) o->p1 = p1;
    if (mask & CH_OLED_ST_P2) o->p2 = p2;
    if (mask & CH_OLED_ST_P3) o->p3 = p3;
    if (o->kind == CH_OLED_KIND_LINE && (mask & (CH_OLED_ST_P0 | CH_OLED_ST_P1 | CH_OLED_ST_P2 | CH_OLED_ST_P3))) {
        o->x = 0.5f * ((float)o->p0 + (float)o->p2);
        o->y = 0.5f * ((float)o->p1 + (float)o->p3);
    }
    if (mask & CH_OLED_ST_FONT) {
        o->font_id = font_id;
        o->font_scale = (font_scale < 1u) ? 1u : (font_scale > 6u ? 6u : font_scale);
    }
    if (mask & CH_OLED_ST_LINE_SP) {
        o->line_sp = line_sp;
    }
    g_dirty = 1u;
    return 0;
}

int chaino_oled_obj_set_motion(uint32_t handle, uint8_t mask,
                               float dx, float dy, float drot, float blink_secs, uint32_t blink_cnt,
                               char *err, size_t err_cap) {
    int slot = resolve_slot(handle);
    if (slot < 0) {
        if (err && err_cap) snprintf(err, err_cap, "OLED object handle is invalid or removed");
        return -1;
    }
    OledObj *o = &g_objs[slot];
    if (mask & CH_OLED_MO_STOP_MOVE) {
        o->dx = 0.0f; o->dy = 0.0f; o->drot = 0.0f;
    }
    if (mask & CH_OLED_MO_DX)   o->dx = dx;
    if (mask & CH_OLED_MO_DY)   o->dy = dy;
    if (mask & CH_OLED_MO_DROT) o->drot = drot;
    if (mask & CH_OLED_MO_STOP_BLK) {
        o->blink_rem = 0u;
        o->blink_secs = 0.0f;
        o->blink_acc = 0.0f;
        if (o->blink_hidden) { o->blink_hidden = 0u; g_dirty = 1u; }
    }
    if (mask & CH_OLED_MO_BLINK) {
        o->blink_secs = blink_secs;
        o->blink_acc = 0.0f;
        o->blink_rem = (blink_cnt == 0u) ? 0xFFFFFFFFu : blink_cnt;
        o->blink_hidden = 0u;
        g_dirty = 1u;
    }
    return 0;
}

int chaino_oled_obj_data(uint32_t handle, uint8_t tx_id, uint8_t subop, uint8_t flags,
                         uint16_t offset, const uint8_t *data, uint8_t len,
                         char *err, size_t err_cap) {
    int slot = resolve_slot(handle);
    if (slot < 0) {
        if (err && err_cap) snprintf(err, err_cap, "OLED object handle is invalid or removed");
        return -1;
    }
    OledObj *o = &g_objs[slot];

    /* Single-frame immediate DotMap operations */
    if (subop == CH_OLED_DATA_DOTMAP_POINT) {
        if (o->kind != CH_OLED_KIND_DOTMAP || o->aux_slot >= CH_OLED_MAX_DOTMAPS || len < 3u) {
            if (err && err_cap) snprintf(err, err_cap, "invalid DotMap point op");
            return -1;
        }
        OledDotMap *dm = &g_dots[o->aux_slot];
        uint8_t x = data[0], y = data[1], col = data[2];
        if (x < dm->w && y < dm->h) {
            uint32_t idx = (uint32_t)y * (uint32_t)dm->w + (uint32_t)x;
            uint8_t enc = (col == CH_OLED_COL_OFF) ? 1u : ((col == CH_OLED_COL_ON) ? 2u : 0u);
            uint8_t sh = (uint8_t)((idx & 3u) * 2u);
            dm->bits[idx >> 2] = (uint8_t)((dm->bits[idx >> 2] & ~(0x03u << sh)) | (enc << sh));
            g_dirty = 1u;
        }
        return 0;
    }
    if (subop == CH_OLED_DATA_DOTMAP_CLEAR) {
        if (o->kind != CH_OLED_KIND_DOTMAP || o->aux_slot >= CH_OLED_MAX_DOTMAPS) {
            if (err && err_cap) snprintf(err, err_cap, "invalid DotMap clear op");
            return -1;
        }
        OledDotMap *dm = &g_dots[o->aux_slot];
        uint8_t col = (len >= 1u) ? data[0] : CH_OLED_COL_NONE;
        uint8_t enc = (col == CH_OLED_COL_OFF) ? 0x55u : ((col == CH_OLED_COL_ON) ? 0xAAu : 0x00u);
        memset(dm->bits, enc, sizeof(dm->bits));
        g_dirty = 1u;
        return 0;
    }

    /* Multi-chunk atomic staging for Text / Points / DotMap rows */
    if (offset == 0u) {
        g_stage.active = 1u;
        g_stage.tx_id = tx_id;
        g_stage.subop = subop;
        g_stage.handle = handle;
        g_stage.len = 0u;
    } else if (!g_stage.active || g_stage.handle != handle || g_stage.tx_id != tx_id ||
               g_stage.subop != subop || g_stage.len != offset) {
        g_stage.active = 0u;
        if (err && err_cap) snprintf(err, err_cap, "broken OLED chunked transfer");
        return -1;
    }

    if ((uint32_t)offset + (uint32_t)len > sizeof(g_stage.buf)) {
        g_stage.active = 0u;
        if (err && err_cap) snprintf(err, err_cap, "OLED data payload exceeds 256B limit");
        return -1;
    }
    if (len > 0u) {
        memcpy(g_stage.buf + offset, data, len);
        g_stage.len = (uint16_t)(offset + len);
    }

    if (flags & CH_OLED_DATA_FLAG_MORE) {
        return 0; /* wait for remaining chunks before mutating target */
    }

    /* Atomic commit on final chunk */
    uint16_t total = g_stage.len;
    g_stage.active = 0u;

    if (subop == CH_OLED_DATA_TEXT) {
        if (o->kind != CH_OLED_KIND_TEXT || o->aux_slot >= CH_OLED_MAX_TEXTS) {
            if (err && err_cap) snprintf(err, err_cap, "target is not a Text object");
            return -1;
        }
        if (total > CH_OLED_TEXT_MAX) total = CH_OLED_TEXT_MAX;
        memcpy(g_texts[o->aux_slot].str, g_stage.buf, total);
        g_texts[o->aux_slot].str[total] = '\0';
        g_texts[o->aux_slot].len = (uint8_t)total;
        g_dirty = 1u;
        return 0;
    }
    if (subop == CH_OLED_DATA_POINTS) {
        if (o->kind != CH_OLED_KIND_SHAPE || o->aux_slot >= CH_OLED_MAX_POLYS) {
            if (err && err_cap) snprintf(err, err_cap, "target is not a custom Shape object");
            return -1;
        }
        if (total < 12u || (total % 4u) != 0u || (total / 4u) > CH_OLED_MAX_PTS) {
            if (err && err_cap) snprintf(err, err_cap, "Shape requires 3..%u vertices", CH_OLED_MAX_PTS);
            return -1;
        }
        OledPoly *pl = &g_polys[o->aux_slot];
        uint8_t cnt = (uint8_t)(total / 4u);
        int16_t minx = 32767, miny = 32767, maxx = -32768, maxy = -32768;
        for (uint8_t i = 0u; i < cnt; i++) {
            int16_t px = get_i16(g_stage.buf + i * 4u);
            int16_t py = get_i16(g_stage.buf + i * 4u + 2u);
            pl->pts[i][0] = px;
            pl->pts[i][1] = py;
            if (px < minx) minx = px;
            if (py < miny) miny = py;
            if (px > maxx) maxx = px;
            if (py > maxy) maxy = py;
        }
        pl->count = cnt;
        pl->min_x = minx; pl->min_y = miny;
        pl->max_x = maxx; pl->max_y = maxy;
        g_dirty = 1u;
        return 0;
    }
    if (subop == CH_OLED_DATA_DOTMAP_ROWS) {
        if (o->kind != CH_OLED_KIND_DOTMAP || o->aux_slot >= CH_OLED_MAX_DOTMAPS) {
            if (err && err_cap) snprintf(err, err_cap, "target is not a DotMap object");
            return -1;
        }
        OledDotMap *dm = &g_dots[o->aux_slot];
        size_t need = ((size_t)dm->w * (size_t)dm->h + 3u) / 4u;
        if (total < need) {
            if (err && err_cap) snprintf(err, err_cap, "short DotMap bitmap data");
            return -1;
        }
        memcpy(dm->bits, g_stage.buf, need);
        g_dirty = 1u;
        return 0;
    }
    if (err && err_cap) snprintf(err, err_cap, "unknown OLED data subop %u", (unsigned)subop);
    return -1;
}

int chaino_oled_obj_get(uint32_t handle, uint8_t query, int16_t arg0, int16_t arg1,
                        uint8_t *out_payload, uint8_t *out_len, char *err, size_t err_cap) {
    int slot = resolve_slot(handle);
    if (slot < 0) {
        if (err && err_cap) snprintf(err, err_cap, "OLED object handle is invalid or removed");
        return -1;
    }
    const OledObj *o = &g_objs[slot];
    if (query == CH_OLED_GET_XFORM) {
        put_f32(out_payload + 0,  o->x);
        put_f32(out_payload + 4,  o->y);
        put_f32(out_payload + 8,  o->ax);
        put_f32(out_payload + 12, o->ay);
        put_f32(out_payload + 16, o->rot);
        put_f32(out_payload + 20, o->sx);
        put_f32(out_payload + 24, o->sy);
        *out_len = 28u;
        return 0;
    }
    if (query == CH_OLED_GET_STYLE) {
        int w = 0, h = 0;
        obj_local_size(o, &w, &h);
        out_payload[0] = o->fill_col;
        out_payload[1] = o->line_col;
        out_payload[2] = o->line_w;
        out_payload[3] = o->shown;
        out_payload[4] = o->font_id;
        out_payload[5] = o->font_scale;
        out_payload[6] = (uint8_t)o->line_sp;
        out_payload[7] = o->kind;
        put_u16(out_payload + 8,  (uint16_t)o->p0);
        put_u16(out_payload + 10, (uint16_t)o->p1);
        put_u16(out_payload + 12, (uint16_t)o->p2);
        put_u16(out_payload + 14, (uint16_t)o->p3);
        put_u16(out_payload + 16, (uint16_t)w);
        put_u16(out_payload + 18, (uint16_t)h);
        *out_len = 20u;
        return 0;
    }
    if (query == CH_OLED_GET_MOTION) {
        put_f32(out_payload + 0, o->dx);
        put_f32(out_payload + 4, o->dy);
        put_f32(out_payload + 8, o->drot);
        *out_len = 12u;
        return 0;
    }
    if (query == CH_OLED_GET_DOTPOINT) {
        out_payload[0] = sample_dotmap(o, (int)arg0, (int)arg1);
        *out_len = 1u;
        return 0;
    }
    if (query == CH_OLED_GET_TEXT) {
        if (o->kind != CH_OLED_KIND_TEXT || o->aux_slot >= CH_OLED_MAX_TEXTS) {
            if (err && err_cap) snprintf(err, err_cap, "not a Text object");
            return -1;
        }
        const OledText *tx = &g_texts[o->aux_slot];
        uint8_t off = (arg0 >= 0 && arg0 < 255) ? (uint8_t)arg0 : 0u;
        out_payload[0] = tx->len;
        uint8_t rem = (off < tx->len) ? (uint8_t)(tx->len - off) : 0u;
        if (rem > 44u) rem = 44u;
        if (rem > 0u) memcpy(out_payload + 1, tx->str + off, rem);
        *out_len = (uint8_t)(1u + rem);
        return 0;
    }
    if (query == CH_OLED_GET_POINTS) {
        if (o->kind != CH_OLED_KIND_SHAPE || o->aux_slot >= CH_OLED_MAX_POLYS) {
            if (err && err_cap) snprintf(err, err_cap, "not a custom Shape object");
            return -1;
        }
        const OledPoly *pl = &g_polys[o->aux_slot];
        uint8_t start = (arg0 >= 0 && arg0 < 255) ? (uint8_t)arg0 : 0u;
        out_payload[0] = pl->count;
        uint8_t rem = (start < pl->count) ? (uint8_t)(pl->count - start) : 0u;
        if (rem > 10u) rem = 10u; /* 10 * 4B = 40B <= 47B */
        for (uint8_t i = 0u; i < rem; i++) {
            put_u16(out_payload + 1u + i * 4u,      (uint16_t)pl->pts[start + i][0]);
            put_u16(out_payload + 1u + i * 4u + 2u, (uint16_t)pl->pts[start + i][1]);
        }
        *out_len = (uint8_t)(1u + rem * 4u);
        return 0;
    }
    if (err && err_cap) snprintf(err, err_cap, "unknown OLED get query %u", (unsigned)query);
    return -1;
}

int chaino_oled_group_op(uint32_t group_handle, uint8_t subop, uint32_t child_handle,
                         char *err, size_t err_cap) {
    int gslot = resolve_slot(group_handle);
    if (gslot < 0 || g_objs[gslot].kind != CH_OLED_KIND_GROUP) {
        if (err && err_cap) snprintf(err, err_cap, "invalid OLED Group handle");
        return -1;
    }
    if (subop == CH_OLED_GRP_CLEAR) {
        while (g_objs[gslot].first_child != OLED_NO_SLOT) {
            remove_slot_recursive(g_objs[gslot].first_child);
        }
        g_dirty = 1u;
        return 0;
    }
    if (subop == CH_OLED_GRP_ADD) {
        int cslot = resolve_slot(child_handle);
        if (cslot < 0) {
            if (err && err_cap) snprintf(err, err_cap, "invalid OLED child handle");
            return -1;
        }
        if (is_ancestor((uint8_t)cslot, (uint8_t)gslot)) {
            if (err && err_cap) snprintf(err, err_cap, "cannot add a Group to itself or its descendant");
            return -1;
        }
        uint8_t new_depth = (uint8_t)(node_depth((uint8_t)gslot) + 1u + subtree_depth((uint8_t)cslot));
        if (new_depth > CH_OLED_MAX_GROUP_DEPTH) {
            if (err && err_cap) snprintf(err, err_cap, "Group nesting exceeds max depth %u", CH_OLED_MAX_GROUP_DEPTH);
            return -1;
        }
        list_unlink((uint8_t)cslot);
        list_append((uint8_t)gslot, (uint8_t)cslot);
        /* pixel convention: adding to a Group resets child's local position to (0, 0) */
        g_objs[cslot].x = 0.0f;
        g_objs[cslot].y = 0.0f;
        g_dirty = 1u;
        return 0;
    }
    if (err && err_cap) snprintf(err, err_cap, "unknown OLED group op %u", (unsigned)subop);
    return -1;
}

const uint8_t *chaino_oled_framebuffer(void) {
    return g_fb_curr;
}

uint32_t chaino_oled_frame_count(void) {
    return g_frame_count;
}

uint32_t chaino_oled_spi_page_count(void) {
    return g_spi_page_count;
}

#endif /* CH_HAS_LOCAL_OLED */
