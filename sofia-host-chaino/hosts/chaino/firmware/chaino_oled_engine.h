/* Chaino 1.3" SPI OLED Retained-Mode Engine (128x64 1bpp, Fixed FPS, Zero-Malloc).
   Shared by local OLED execution (CH_BOARD_OLED) and I2C slave RPC dispatcher.
   On non-OLED firmware profiles (CH_HAS_LOCAL_OLED == 0), static pools are omitted
   to preserve SRAM; only the protocol/type constants are used by the RPC client. */
#ifndef CHAINO_OLED_ENGINE_H
#define CHAINO_OLED_ENGINE_H

#include <stddef.h>
#include <stdint.h>
#include "rp_hal.h"

#define CH_OLED_MAX_OBJS        48u
#define CH_OLED_MAX_TEXTS       16u
#define CH_OLED_TEXT_MAX        63u  /* max UTF-8/ASCII bytes (+1 NUL = 64B) */
#define CH_OLED_MAX_POLYS       16u
#define CH_OLED_MAX_PTS         12u
#define CH_OLED_MAX_DOTMAPS     8u
#define CH_OLED_DOTMAP_MAX_DIM  32u  /* max 32x32 @ 2bpp = 256B */
#define CH_OLED_MAX_GROUP_DEPTH 4u
#define CH_OLED_DEFAULT_FPS     30u
#define CH_OLED_MAX_FPS         60u

/* 1-bit + transparent color encoding */
enum {
    CH_OLED_COL_OFF  = 0u, /* black pixel */
    CH_OLED_COL_ON   = 1u, /* white pixel */
    CH_OLED_COL_NONE = 2u  /* nil (transparent / no fill / no outline) */
};

/* Display object kinds */
enum {
    CH_OLED_KIND_NONE      = 0u,
    CH_OLED_KIND_RECT      = 1u,
    CH_OLED_KIND_CIRCLE    = 2u,
    CH_OLED_KIND_ROUNDRECT = 3u,
    CH_OLED_KIND_POLYGON   = 4u,
    CH_OLED_KIND_SHAPE     = 5u,
    CH_OLED_KIND_LINE      = 6u,
    CH_OLED_KIND_TEXT      = 7u,
    CH_OLED_KIND_DOTMAP    = 8u,
    CH_OLED_KIND_GROUP     = 9u
};

/* Config masks (CH_OP_OLED_CONFIG) */
#define CH_OLED_CFG_FPS      0x01u
#define CH_OLED_CFG_BG       0x02u
#define CH_OLED_CFG_CONTRAST 0x04u
#define CH_OLED_CFG_INVERT   0x08u
#define CH_OLED_CFG_ROT180   0x10u
#define CH_OLED_CFG_POWER    0x20u
#define CH_OLED_CFG_FREEZE   0x40u

/* Config flag bits */
#define CH_OLED_FLAG_INVERT  0x01u
#define CH_OLED_FLAG_ROT180  0x02u
#define CH_OLED_FLAG_POWER   0x04u
#define CH_OLED_FLAG_FREEZE  0x08u

/* Transform masks (CH_OP_OLED_OBJ_XFORM) */
#define CH_OLED_XF_X         0x01u
#define CH_OLED_XF_Y         0x02u
#define CH_OLED_XF_AX        0x04u
#define CH_OLED_XF_AY        0x08u
#define CH_OLED_XF_ROT       0x10u
#define CH_OLED_XF_SX        0x20u
#define CH_OLED_XF_SY        0x40u

/* Style / Geometry masks (CH_OP_OLED_OBJ_STYLE) */
#define CH_OLED_ST_FILL      0x0001u
#define CH_OLED_ST_LINE_COL  0x0002u
#define CH_OLED_ST_LINE_W    0x0004u
#define CH_OLED_ST_VISIBLE   0x0008u
#define CH_OLED_ST_ORDER     0x0010u
#define CH_OLED_ST_P0        0x0020u /* Rect/RR w, Circle/Poly r, Line x1, Text wrap_w */
#define CH_OLED_ST_P1        0x0040u /* Rect/RR h, Poly sides, Line y1 */
#define CH_OLED_ST_P2        0x0080u /* RR corner_r, Line x2 */
#define CH_OLED_ST_P3        0x0100u /* Line y2 */
#define CH_OLED_ST_FONT      0x0200u /* font_id + font_scale */
#define CH_OLED_ST_LINE_SP   0x0400u /* Text line_spacing */

/* Style flags byte */
#define CH_OLED_STF_SHOWN    0x01u
#define CH_OLED_STF_TO_FRONT 0x02u
#define CH_OLED_STF_TO_BACK  0x04u

/* Motion masks (CH_OP_OLED_OBJ_MOTION) */
#define CH_OLED_MO_DX        0x01u
#define CH_OLED_MO_DY        0x02u
#define CH_OLED_MO_DROT      0x04u
#define CH_OLED_MO_STOP_MOVE 0x08u
#define CH_OLED_MO_BLINK     0x10u
#define CH_OLED_MO_STOP_BLK  0x20u

/* Data subops (CH_OP_OLED_OBJ_DATA) */
enum {
    CH_OLED_DATA_TEXT         = 1u,
    CH_OLED_DATA_POINTS       = 2u,
    CH_OLED_DATA_DOTMAP_ROWS  = 3u,
    CH_OLED_DATA_DOTMAP_POINT = 4u,
    CH_OLED_DATA_DOTMAP_CLEAR = 5u
};
#define CH_OLED_DATA_FLAG_MORE 0x01u

/* Query types (CH_OP_OLED_OBJ_GET) */
enum {
    CH_OLED_GET_XFORM     = 0u,
    CH_OLED_GET_STYLE     = 1u,
    CH_OLED_GET_MOTION    = 2u,
    CH_OLED_GET_DOTPOINT  = 3u,
    CH_OLED_GET_TEXT      = 4u, /* arg0 = offset */
    CH_OLED_GET_POINTS    = 5u  /* arg0 = start vertex index */
};

/* Group ops (CH_OP_OLED_GROUP_OP) */
enum {
    CH_OLED_GRP_ADD   = 0u,
    CH_OLED_GRP_CLEAR = 1u
};

/* Config snapshot */
typedef struct ch_OledConfig {
    uint8_t fps;
    uint8_t bg;
    uint8_t contrast;
    uint8_t flags; /* CH_OLED_FLAG_* */
} ch_OledConfig;

/* Engine API (active when CH_HAS_LOCAL_OLED == 1; safe stubs otherwise) */
void chaino_oled_boot_init(uint8_t active_addr, int is_slave);
void chaino_oled_reset(int show_idle_banner);
void chaino_oled_open(void);
void chaino_oled_close(void);
void chaino_oled_clear(void);
void chaino_oled_flush(uint64_t now_us);
void chaino_oled_service(uint64_t now_us);
uint8_t chaino_oled_count(void);

int  chaino_oled_config(uint8_t mask, const ch_OledConfig *in_cfg, ch_OledConfig *out_cfg,
                        uint64_t now_us, char *err, size_t err_cap);

int  chaino_oled_obj_new(uint8_t kind, uint8_t color, int16_t p0, int16_t p1, int16_t p2, int16_t p3,
                         uint32_t *out_handle, char *err, size_t err_cap);
int  chaino_oled_obj_remove(uint32_t handle);
int  chaino_oled_obj_set_xform(uint32_t handle, uint8_t mask, const float vals[7],
                               char *err, size_t err_cap);
int  chaino_oled_obj_set_style(uint32_t handle, uint16_t mask,
                               uint8_t fill, uint8_t line_col, uint8_t line_w, uint8_t st_flags,
                               uint8_t font_id, uint8_t font_scale, int8_t line_sp,
                               int16_t p0, int16_t p1, int16_t p2, int16_t p3,
                               char *err, size_t err_cap);
int  chaino_oled_obj_set_motion(uint32_t handle, uint8_t mask,
                                float dx, float dy, float drot, float blink_secs, uint32_t blink_cnt,
                                char *err, size_t err_cap);
int  chaino_oled_obj_data(uint32_t handle, uint8_t tx_id, uint8_t subop, uint8_t flags,
                          uint16_t offset, const uint8_t *data, uint8_t len,
                          char *err, size_t err_cap);
int  chaino_oled_obj_get(uint32_t handle, uint8_t query, int16_t arg0, int16_t arg1,
                         uint8_t *out_payload, uint8_t *out_len, char *err, size_t err_cap);
int  chaino_oled_group_op(uint32_t group_handle, uint8_t subop, uint32_t child_handle,
                          char *err, size_t err_cap);

/* Diagnostics / Simulator inspection */
const uint8_t *chaino_oled_framebuffer(void);
uint32_t chaino_oled_frame_count(void);
uint32_t chaino_oled_spi_page_count(void);

#endif
