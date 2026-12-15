/* Chaino I2C binary protocol v1/v2 (v1: fixed 64B; v2: negotiated 32B/64B dual-fixed + addr CRC).
   Wire layout (all multi-byte integers little-endian):
     [0]      magic       = 0xC1
     [1]      proto_ver   = 1 (v1, 64B) or 2 (v2, 32B SHORT or 64B LONG, CRC folds target I2C addr)
     [2]      op          = CH_OP_*
     [3]      status      = CH_ST_* (0 in requests)
     [4..7]   session_id  = uint32_t (independent per remote node)
     [8..11]  seq         = uint32_t
     [12]     payload_len = 0..16 (32B SHORT) or 0..48 (64B LONG)
     [13]     flags       = uint8_t (CH_FLAG_*)
     [14..N-3] payload    = 16 bytes (SHORT) or 48 bytes (LONG), unused bytes zero-filled
     [N-2..N-1] crc16     = CRC-16/CCITT-FALSE over [0..N-3] (v2 also folds 1-byte target I2C addr) */
#ifndef CHAINO_PROTO_H
#define CHAINO_PROTO_H

#include <stddef.h>
#include <stdint.h>

/* Opt-in capability flags on SESSION_BEGIN (echoed by Slave if supported). */
#define CH_FLAG_LEASE         0x01u /* 2s lease + 500ms heartbeat */
#define CH_FLAG_V2_DUAL       0x02u /* v2 dual-fixed 32B/64B frames + destination address in CRC-16 */
#define CH_HEARTBEAT_MS       500u
#define CH_LEASE_MS           2000u
#define CH_FRAME_SHORT        32u
#define CH_FRAME_SIZE         64u
#define CH_FRAME_MAGIC        0xC1u
#define CH_PROTO_VER          1u
#define CH_PROTO_VER_2        2u
#define CH_PAYLOAD_SHORT      16u
#define CH_PAYLOAD_MAX        48u
#define CH_SCAN_MAX_NODES     32u
#define CH_I2C_ADDR_COUNT     112u /* 0x08..0x77 inclusive */
#define CH_REMOTE_NEO_MAX     8u   /* 8 LEDs x 4 bytes = 32B fits in one 48B payload */

/* Master RPC return codes (distinguishes comm failure vs stop vs session expired vs remote err) */
enum {
    CH_RPC_OK                  =  0,
    CH_RPC_ERR_COMM            = -1,
    CH_RPC_ERR_STOPPED         = -2,
    CH_RPC_ERR_SESSION_EXPIRED = -3,
    CH_RPC_ERR_REMOTE          = -4,
    CH_RPC_ERR_SEQ_CONFLICT    = -5,
    CH_RPC_ERR_UNSUPPORTED_VER = -6,
    CH_RPC_ERR_BUS_CONFLICT    = -7
};

/* Status codes in response frame byte [3] */
enum {
    CH_ST_OK              = 0,
    CH_ST_ERR             = 1,
    CH_ST_BUSY            = 2,
    CH_ST_BAD_FRAME       = 3,
    CH_ST_NO_REQ          = 4,
    CH_ST_SEQ_CONFLICT    = 5,
    CH_ST_SESSION_EXPIRED = 6,
    CH_ST_RECEIVED        = 7, /* ISR finished receiving frame; Core 0 processing pending */
    CH_ST_UNSUPPORTED_VER = 8  /* Unsupported proto_ver; Master must fail immediately */
};

/* Single source of truth for Chaino I2C op codes */
enum {
    /* System / session / discovery */
    CH_OP_PING            = 0x01,
    CH_OP_WHO             = 0x02,
    CH_OP_VERSION         = 0x03,
    CH_OP_TEMP_C          = 0x04,
    CH_OP_SESSION_BEGIN   = 0x05,
    CH_OP_SESSION_END     = 0x06,
    CH_OP_SET_ADDR        = 0x07,
    CH_OP_HEARTBEAT       = 0x08,

    /* Pin */
    CH_OP_PIN_OPEN        = 0x10,
    CH_OP_PIN_READ        = 0x11,
    CH_OP_PIN_WRITE       = 0x12,
    CH_OP_PIN_TOGGLE      = 0x13,
    CH_OP_PIN_SET_MODE    = 0x14,
    CH_OP_PIN_GET_MODE    = 0x15,
    CH_OP_PIN_CLOSE       = 0x16,

    /* Adc */
    CH_OP_ADC_OPEN        = 0x20,
    CH_OP_ADC_READ        = 0x21,
    CH_OP_ADC_CLOSE       = 0x22,

    /* Pwm */
    CH_OP_PWM_OPEN        = 0x30,
    CH_OP_PWM_SET_DUTY    = 0x31,
    CH_OP_PWM_GET_DUTY    = 0x32,
    CH_OP_PWM_SET_FREQ    = 0x33,
    CH_OP_PWM_GET_FREQ    = 0x34,
    CH_OP_PWM_CLOSE       = 0x35,

    /* Tone */
    CH_OP_TONE_OPEN       = 0x40,
    CH_OP_TONE_PLAY       = 0x41,
    CH_OP_TONE_STOP       = 0x42,
    CH_OP_TONE_CLOSE      = 0x43,

    /* Neopixel (Phase 1 remote 1..8 LEDs) */
    CH_OP_NEO_OPEN        = 0x50,
    CH_OP_NEO_SHOW_PACK   = 0x51,
    CH_OP_NEO_CLOSE       = 0x52,

    /* 1.3" SPI OLED Retained-Mode Engine (0x60..0x6C) */
    CH_OP_OLED_OPEN       = 0x60,
    CH_OP_OLED_CLOSE      = 0x61,
    CH_OP_OLED_CONFIG     = 0x62,
    CH_OP_OLED_CLEAR      = 0x63,
    CH_OP_OLED_FLUSH      = 0x64,
    CH_OP_OLED_OBJ_NEW    = 0x65,
    CH_OP_OLED_OBJ_REMOVE = 0x66,
    CH_OP_OLED_OBJ_XFORM  = 0x67,
    CH_OP_OLED_OBJ_STYLE  = 0x68,
    CH_OP_OLED_OBJ_MOTION = 0x69,
    CH_OP_OLED_OBJ_DATA   = 0x6A,
    CH_OP_OLED_OBJ_GET    = 0x6B,
    CH_OP_OLED_GROUP_OP   = 0x6C,
    CH_OP_MODULE_CALL     = 0x70,
    CH_OP_MODULE_API      = 0x71
};

typedef struct ch_Frame {
    uint8_t  op;
    uint8_t  status;
    uint32_t session_id;
    uint32_t seq;
    uint8_t  len;
    uint8_t  flags;
    uint8_t  payload[CH_PAYLOAD_MAX];
} ch_Frame;

typedef struct ch_ScanNode {
    uint8_t addr;
    char    who[32];
} ch_ScanNode;

/* Stage 2: I2C1 Master RPC telemetry & latency stats */
typedef struct ch_I2cStats {
    uint32_t rpc_ok;
    uint32_t rpc_err;
    uint32_t writes;
    uint32_t reads;
    uint32_t first_read_ok;
    uint32_t received_polls;
    uint32_t busy_polls;
    uint32_t crc_retries;
    uint32_t retransmits;
    uint32_t bus_recovers;
    uint32_t v2_short_rpcs;
    uint32_t v2_long_rpcs;
    uint32_t v1_rpcs;
    uint64_t bytes_tx;
    uint64_t bytes_rx;
    uint64_t total_us;
    uint32_t max_us;
} ch_I2cStats;

/* CRC-16/CCITT-FALSE (poly 0x1021, init 0xFFFF; check("123456789") == 0x29B1; 4-bit nibble LUT) */
uint16_t chaino_crc16(const uint8_t *data, size_t len);
uint16_t chaino_crc16_addr(const uint8_t *data, size_t len, uint8_t addr);

/* Frame codec (v1 64B and v2 32B/64B dual-fixed + destination addr CRC) */
size_t chaino_op_frame_size(uint8_t op);
void chaino_frame_encode_ex(const ch_Frame *f, uint8_t proto_ver, uint8_t addr,
                            uint8_t *out, size_t frame_len);
/* Returns 0 on OK, -1 bad header/len, -2 CRC mismatch, -3 unsupported proto_ver */
int  chaino_frame_decode_ex(const uint8_t *raw, size_t frame_len, uint8_t addr,
                            ch_Frame *out, uint8_t *out_ver);
void chaino_frame_encode(const ch_Frame *f, uint8_t out[CH_FRAME_SIZE]);
int  chaino_frame_decode(const uint8_t raw[CH_FRAME_SIZE], ch_Frame *out);

/* Little-endian float/double helpers (IEEE 754) */
void   chaino_put_f32(uint8_t *p, float v);
float  chaino_get_f32(const uint8_t *p);
void   chaino_put_f64(uint8_t *p, double v);
double chaino_get_f64(const uint8_t *p);

/* Master side */
void chaino_master_init(uint32_t baud_hz);
uint32_t chaino_master_new_session(void);
uint32_t chaino_master_next_seq(void);
void chaino_master_set_node_v2(uint8_t addr, int enable);
int  chaino_master_node_is_v2(uint8_t addr);
void chaino_master_clear_v2_all(void);
void chaino_master_get_stats(ch_I2cStats *out);
void chaino_master_reset_stats(void);
int chaino_master_rpc(uint8_t addr, uint8_t op, uint32_t session_id,
                      const uint8_t *req_payload, uint8_t req_len,
                      ch_Frame *out_resp, uint32_t timeout_ms,
                      char *err, size_t err_cap);
/* Cleanup-only RPC: ignores STOP flag and uses raw delays so SESSION_END
   completes reliably during STOP / re-run / BOOTSEL teardown. */
int chaino_master_rpc_cleanup(uint8_t addr, uint8_t op, uint32_t session_id,
                              const uint8_t *req_payload, uint8_t req_len,
                              uint32_t timeout_ms, char *err, size_t err_cap);
/* Boot-time best-effort cleanup: send SESSION_END(session=0) to any slave left active after hardfault/reset. */
void chaino_master_cleanup_all_slaves(void);
/* Returns count actually stored in out_nodes (<= max_nodes). Total discovered written to *out_total if non-NULL. */
int chaino_master_scan(ch_ScanNode *out_nodes, int max_nodes, int *out_total);
/* Scans full 0x08..0x77 range without truncation; returns count (0..112). */
int chaino_master_scan_addrs(uint8_t out_addrs[CH_I2C_ADDR_COUNT]);

/* Slave side (Core 0 service loop; ISR only transfers bytes) */
void chaino_slave_init(uint8_t self_addr, const char *fw_version);
void chaino_slave_poll(void);
void chaino_slave_poll_busy(void);
void chaino_slave_reset_session(void);
void chaino_module_reset(void);
void rp_module_request_stop(void); /* cancels active Slave module VM on SESSION_END */
/* Returns 0 on OK, -1 on normal error, -2 on fatal stop/timeout/OOM (slave session was reset) */
int chaino_module_request(const ch_Frame *req, ch_Frame *resp, char *err, size_t cap);
int  chaino_slave_has_active_neo_on_pin(uint32_t pin);

#endif
