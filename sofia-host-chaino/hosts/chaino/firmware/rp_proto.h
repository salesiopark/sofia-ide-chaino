/* COBS framing, binary control protocol, non-blocking TX ring buffer, and SPSC command queue.
   Wire frame: [COBS_ENCODE(type:1B | seq:1B | len_le:2B | payload:0..512B | crc32_le:4B)] [0x00] */
#ifndef RP_PROTO_H
#define RP_PROTO_H

#include <stddef.h>
#include <stdint.h>

#define RP_PROTO_MAX_PAYLOAD 512u
#define RP_PROTO_RAW_MAX     (4u + RP_PROTO_MAX_PAYLOAD + 4u)
#define RP_PROTO_COBS_MAX    (RP_PROTO_RAW_MAX + (RP_PROTO_RAW_MAX / 254u) + 4u)

/* Packet types */
enum {
    RP_PKT_HELLO          = 0x01, /* PC -> Board: request INFO */
    RP_PKT_INFO           = 0x02, /* Board -> PC: board/fw/limits info */
    RP_PKT_GET_HOSTLIST   = 0x03, /* PC -> Board: request cached hostlist */
    RP_PKT_HOSTLIST_CHUNK = 0x04, /* Board -> PC: [offset_u16 | total_u16 | bytes...] */
    RP_PKT_STOP           = 0x05, /* PC -> Board: request immediate VM stop */
    RP_PKT_UPLOAD_BEGIN   = 0x06, /* PC -> Board: [sfc_size_u32 | crc32_u32 | sfc_ver_u16 | flags_u16] */
    RP_PKT_UPLOAD_CHUNK   = 0x07, /* PC -> Board: [offset_u32 | data...] */
    RP_PKT_UPLOAD_COMMIT  = 0x08, /* PC -> Board: verify CRC & commit header page */
    RP_PKT_RUN            = 0x09, /* PC -> Board: [slot_i8 (-1=best, 0=A, 1=B)] */
    RP_PKT_ERASE_SLOT     = 0x0A, /* PC -> Board: [slot_i8 (-1=both, 0=A, 1=B)] */
    RP_PKT_BOOTSEL        = 0x0B, /* PC -> Board: reboot into RP2040 ROM UF2 BOOTSEL mode */
    RP_PKT_CHAIN_SCAN     = 0x0C, /* PC -> Board: scan I2C1 Chaino slaves (IDLE only) */
    RP_PKT_CHAIN_SET_ADDR = 0x0D, /* PC -> Board: [target_addr:u8 (0=self) | new_addr:u8] */
    RP_PKT_MODULE_API     = 0x0E, /* PC <-> board: compact JSON (empty if no module) */
    RP_PKT_ACK            = 0x10, /* Board -> PC: [req_type:1 | code:1 | extra...] */
    RP_PKT_NACK           = 0x11, /* Board -> PC: [req_type:1 | code:1 | msg...] */
    RP_PKT_STDOUT         = 0x20, /* Board -> PC: [flags:1 (bit0=dropped) | utf8...] */
    RP_PKT_STATUS         = 0x21, /* Board -> PC: [state:1 | slot:1 | mem_u32 | peak_u32 | msg...] */
    RP_PKT_ERROR          = 0x22, /* Board -> PC: [err_kind:1 | utf8...] */
    RP_PKT_CHAIN_RESULT   = 0x23  /* Board -> PC: scan result [count:u8 | (addr:u8, who_len:u8, who...)...] */
};

/* RP_PKT_HELLO optional payload flags */
#define RP_HELLO_FLAG_INFO_EXT 0x01u

/* Board runtime states */
enum {
    RP_STATE_IDLE    = 0,
    RP_STATE_RUNNING = 1,
    RP_STATE_OOM     = 2,
    RP_STATE_ERROR   = 3,
    RP_STATE_SAFE    = 4,
    RP_STATE_SLAVE   = 5,
    RP_STATE_LOADING = 6,
    RP_STATE_STOPPING = 7
};

/* Error kinds for RP_PKT_ERROR */
enum {
    RP_ERR_RUNTIME   = 1,
    RP_ERR_STOPPED   = 2,
    RP_ERR_LOAD_OOM  = 3,
    RP_ERR_HARDFAULT = 4,
    RP_ERR_UPLOAD    = 5,
    RP_ERR_LOCAL_CLEANUP = 7,
    RP_ERR_CLEANUP   = 6  /* Remote I2C slave SESSION_END cleanup failed; outputs may remain active */
};

typedef struct rp_Frame {
    uint8_t type;
    uint8_t seq;
    uint16_t len;
    uint8_t payload[RP_PROTO_MAX_PAYLOAD];
} rp_Frame;

/* RX COBS stream accumulator */
typedef struct rp_RxParser {
    uint8_t buf[RP_PROTO_COBS_MAX];
    size_t pos;
    int overflow;
} rp_RxParser;

/* Non-blocking SPSC stdout TX ring buffer (Core 0 writes, Core 1 drains) */
#define RP_TX_RING_SIZE 4096u
typedef struct rp_TxRing {
    uint8_t data[RP_TX_RING_SIZE];
    volatile uint32_t head;
    volatile uint32_t tail;
    volatile uint32_t dropped;
    uint32_t reported;
} rp_TxRing;

/* SPSC control frame queue (Core 1 pushes, Core 0 pops) */
#define RP_CMD_Q_CAP 4u
typedef struct rp_CmdQueue {
    rp_Frame items[RP_CMD_Q_CAP];
    volatile uint32_t head;
    volatile uint32_t tail;
} rp_CmdQueue;

/* COBS codec */
size_t rp_cobs_encode(const uint8_t *in, size_t len, uint8_t *out);
int rp_cobs_decode(const uint8_t *in, size_t len, uint8_t *out, size_t out_cap, size_t *out_len);

/* Frame build / parse */
size_t rp_frame_encode(uint8_t type, uint8_t seq, const uint8_t *payload, uint16_t len, uint8_t *out_wire);
void rp_rx_init(rp_RxParser *p);
/* Feed one byte; returns 1 when a valid frame is decoded into *out, 0 if incomplete, -1 on bad frame */
int rp_rx_feed(rp_RxParser *p, uint8_t byte, rp_Frame *out);

/* Non-blocking TX ring buffer */
void rp_txring_init(rp_TxRing *r);
void rp_txring_write(rp_TxRing *r, const char *s, size_t n, int connected);
size_t rp_txring_read(rp_TxRing *r, uint8_t *out, size_t max_len, int *out_had_drop);

/* SPSC command queue */
void rp_cmdq_init(rp_CmdQueue *q);
int rp_cmdq_push(rp_CmdQueue *q, const rp_Frame *f);
/* Control frames have priority except for the end barrier after VM stdout. */
int rp_output_next(rp_CmdQueue *responses, rp_TxRing *ring, int allow_stream, rp_Frame *out);
int rp_cmdq_pop(rp_CmdQueue *q, rp_Frame *out);

/* Little-endian helpers */
static inline void rp_put_u16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}
static inline void rp_put_u32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}
static inline uint16_t rp_get_u16(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}
static inline uint32_t rp_get_u32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

#endif
