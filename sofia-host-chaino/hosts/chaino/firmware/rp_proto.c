/* COBS codec, frame encoder/decoder, non-blocking TX ring buffer, and SPSC command queue. */
#include <string.h>
#include "rp_crc.h"
#include "rp_proto.h"

size_t rp_cobs_encode(const uint8_t *in, size_t len, uint8_t *out) {
    size_t read_idx = 0;
    size_t write_idx = 1;
    size_t code_idx = 0;
    uint8_t code = 1;

    while (read_idx < len) {
        if (in[read_idx] == 0) {
            out[code_idx] = code;
            code = 1;
            code_idx = write_idx++;
            read_idx++;
        } else {
            out[write_idx++] = in[read_idx++];
            code++;
            if (code == 0xFFu) {
                out[code_idx] = code;
                code = 1;
                code_idx = write_idx++;
            }
        }
    }
    out[code_idx] = code;
    return write_idx;
}

int rp_cobs_decode(const uint8_t *in, size_t len, uint8_t *out, size_t out_cap, size_t *out_len) {
    size_t read_idx = 0;
    size_t write_idx = 0;

    if (len == 0)
        return -1;

    while (read_idx < len) {
        uint8_t code = in[read_idx++];
        uint8_t i;
        if (code == 0)
            return -1;
        if (read_idx + (size_t)(code - 1u) > len)
            return -1;
        for (i = 1; i < code; i++) {
            if (write_idx >= out_cap)
                return -1;
            out[write_idx++] = in[read_idx++];
        }
        if (code < 0xFFu && read_idx < len) {
            if (write_idx >= out_cap)
                return -1;
            out[write_idx++] = 0;
        }
    }
    *out_len = write_idx;
    return 0;
}

size_t rp_frame_encode(uint8_t type, uint8_t seq, const uint8_t *payload, uint16_t len, uint8_t *out_wire) {
    uint8_t raw[RP_PROTO_RAW_MAX];
    uint32_t crc;
    size_t cobs_len;

    if (len > RP_PROTO_MAX_PAYLOAD)
        len = RP_PROTO_MAX_PAYLOAD;

    raw[0] = type;
    raw[1] = seq;
    rp_put_u16(raw + 2, len);
    if (len > 0 && payload != NULL)
        memcpy(raw + 4, payload, len);
    crc = rp_crc32(raw, (size_t)4u + len);
    rp_put_u32(raw + 4 + len, crc);

    cobs_len = rp_cobs_encode(raw, (size_t)8u + len, out_wire);
    out_wire[cobs_len++] = 0x00u; /* frame delimiter */
    return cobs_len;
}

void rp_rx_init(rp_RxParser *p) {
    p->pos = 0;
    p->overflow = 0;
}

int rp_rx_feed(rp_RxParser *p, uint8_t byte, rp_Frame *out) {
    uint8_t raw[RP_PROTO_RAW_MAX];
    size_t raw_len = 0;
    uint16_t plen;
    uint32_t got_crc, calc_crc;

    if (byte == 0x00u) {
        int was_over = p->overflow;
        size_t n = p->pos;
        p->pos = 0;
        p->overflow = 0;
        if (was_over || n == 0)
            return was_over ? -1 : 0;
        if (rp_cobs_decode(p->buf, n, raw, sizeof raw, &raw_len) != 0)
            return -1;
        if (raw_len < 8u)
            return -1;
        plen = rp_get_u16(raw + 2);
        if ((size_t)plen + 8u != raw_len || plen > RP_PROTO_MAX_PAYLOAD)
            return -1;
        got_crc = rp_get_u32(raw + 4 + plen);
        calc_crc = rp_crc32(raw, (size_t)4u + plen);
        if (got_crc != calc_crc)
            return -1;
        out->type = raw[0];
        out->seq = raw[1];
        out->len = plen;
        if (plen > 0)
            memcpy(out->payload, raw + 4, plen);
        return 1;
    }

    if (p->pos < sizeof p->buf)
        p->buf[p->pos++] = byte;
    else
        p->overflow = 1;
    return 0;
}

/* ---------------- Non-blocking TX ring buffer ---------------- */

void rp_txring_init(rp_TxRing *r) {
    r->head = 0;
    r->tail = 0;
    r->dropped = r->reported = 0;
}

/* Single-producer (Core 0) helper: avoids __atomic_fetch_add on Cortex-M0+ (no LDREX/STREX). */
static void txring_add_dropped(rp_TxRing *r, uint32_t delta) {
    uint32_t cur = __atomic_load_n(&r->dropped, __ATOMIC_RELAXED);
    __atomic_store_n(&r->dropped, cur + delta, __ATOMIC_RELAXED);
}

void rp_txring_write(rp_TxRing *r, const char *s, size_t n, int connected) {
    size_t i;
    uint32_t head;
    if (!connected || s == NULL || n == 0) {
        if (n > 0)
            txring_add_dropped(r, (uint32_t)n);
        return;
    }
    head = r->head;
    uint32_t tail = __atomic_load_n(&r->tail, __ATOMIC_ACQUIRE);
    for (i = 0; i < n; i++) {
        uint32_t next = (head + 1u) & (RP_TX_RING_SIZE - 1u);
        if (next == tail) {
            txring_add_dropped(r, (uint32_t)(n - i));
            break;
        }
        r->data[head] = (uint8_t)s[i];
        head = next;
    }
    __atomic_store_n(&r->head, head, __ATOMIC_RELEASE);
}

size_t rp_txring_read(rp_TxRing *r, uint8_t *out, size_t max_len, int *out_had_drop) {
    uint32_t tail = r->tail;
    uint32_t head = __atomic_load_n(&r->head, __ATOMIC_ACQUIRE);
    size_t count = 0;

    if (out_had_drop != NULL) {
        uint32_t dropped = __atomic_load_n(&r->dropped, __ATOMIC_RELAXED);
        *out_had_drop = dropped != r->reported;
        if (tail != head) r->reported = dropped;
    }
    while (tail != head && count < max_len) {
        out[count++] = r->data[tail];
        tail = (tail + 1u) & (RP_TX_RING_SIZE - 1u);
    }
    __atomic_store_n(&r->tail, tail, __ATOMIC_RELEASE);
    return count;
}

/* ---------------- SPSC command queue ---------------- */

void rp_cmdq_init(rp_CmdQueue *q) {
    q->head = 0;
    q->tail = 0;
}

int rp_cmdq_push(rp_CmdQueue *q, const rp_Frame *f) {
    uint32_t head = q->head;
    uint32_t next = (head + 1u) % RP_CMD_Q_CAP;
    if (next == __atomic_load_n(&q->tail, __ATOMIC_ACQUIRE)) return 0;
    q->items[head] = *f;
    __atomic_store_n(&q->head, next, __ATOMIC_RELEASE);
    return 1;
}

static int rp_cmdq_peek(const rp_CmdQueue *q) {
    uint32_t tail = q->tail;
    return tail == __atomic_load_n(&q->head, __ATOMIC_ACQUIRE) ? -1 : q->items[tail].type;
}

int rp_cmdq_pop(rp_CmdQueue *q, rp_Frame *out) {
    uint32_t tail = q->tail;
    if (rp_cmdq_peek(q) < 0) return 0;
    *out = q->items[tail];
    __atomic_store_n(&q->tail, (tail + 1u) % RP_CMD_Q_CAP, __ATOMIC_RELEASE);
    return 1;
}

int rp_output_next(rp_CmdQueue *responses, rp_TxRing *ring, int allow_stream, rp_Frame *out) {
    int type = rp_cmdq_peek(responses);
    int barrier = type == RP_PKT_ERROR ||
                  (type == RP_PKT_STATUS &&
                   responses->items[responses->tail].payload[0] != RP_STATE_RUNNING);
    if (barrier || (type < 0 && allow_stream)) {
        int drop = 0;
        size_t n = rp_txring_read(ring, out->payload + 1, sizeof out->payload - 1, &drop);
        if (n) {
            out->type = RP_PKT_STDOUT;
            out->seq = 0;
            out->len = (uint16_t)(n + 1);
            out->payload[0] = (uint8_t)drop;
            return 1;
        }
    }
    return type >= 0 && rp_cmdq_pop(responses, out);
}
