/* Chaino I2C binary protocol v1/v2 implementation:
   - v1: fixed 64B frames, CRC-16/CCITT-FALSE (4-bit nibble LUT)
   - v2: negotiated via SESSION_BEGIN CH_FLAG_V2_DUAL; 32B SHORT / 64B LONG dual-fixed frames
         with destination I2C address folded into CRC-16 (zero extra wire bytes)
   - ISR RECEIVED constant frame + adaptive us backoff + per-node session + telemetry stats */
#include "chaino_proto.h"
#include "chaino_dev.h"
#include "chaino_oled_engine.h"
#include "rp_flash.h"
#include "rp_hal.h"
#include "rp_proto.h"

#include <stdio.h>
#include <string.h>

/* ---------------- CRC-16/CCITT-FALSE (4-bit nibble LUT, 32B ROM) ---------------- */

static const uint16_t k_crc16_nibble[16] = {
    0x0000u, 0x1021u, 0x2042u, 0x3063u, 0x4084u, 0x50A5u, 0x60C6u, 0x70E7u,
    0x8108u, 0x9129u, 0xA14Au, 0xB16Bu, 0xC18Cu, 0xD1ADu, 0xE1CEu, 0xF1EFu
};

static uint16_t crc16_update(uint16_t crc, const uint8_t *data, size_t len) {
    for (size_t i = 0; i < len; i++) {
        uint8_t b = data[i];
        crc = (uint16_t)((crc << 4) ^ k_crc16_nibble[((crc >> 12) ^ (b >> 4)) & 0x0Fu]);
        crc = (uint16_t)((crc << 4) ^ k_crc16_nibble[((crc >> 12) ^ (b & 0x0Fu)) & 0x0Fu]);
    }
    return crc;
}

uint16_t chaino_crc16(const uint8_t *data, size_t len) {
    return crc16_update(0xFFFFu, data, len);
}

uint16_t chaino_crc16_addr(const uint8_t *data, size_t len, uint8_t addr) {
    uint16_t crc = crc16_update(0xFFFFu, data, len);
    return crc16_update(crc, &addr, 1u);
}

void chaino_put_f32(uint8_t *p, float v) {
    uint32_t u = 0;
    memcpy(&u, &v, 4);
    rp_put_u32(p, u);
}

float chaino_get_f32(const uint8_t *p) {
    uint32_t u = rp_get_u32(p);
    float v = 0.0f;
    memcpy(&v, &u, 4);
    return v;
}

void chaino_put_f64(uint8_t *p, double v) {
    uint64_t u = 0;
    memcpy(&u, &v, 8);
    for (int i = 0; i < 8; i++) p[i] = (uint8_t)((u >> (i * 8)) & 0xFFu);
}

double chaino_get_f64(const uint8_t *p) {
    uint64_t u = 0;
    for (int i = 0; i < 8; i++) u |= ((uint64_t)p[i]) << (i * 8);
    double v = 0.0;
    memcpy(&v, &u, 8);
    return v;
}

size_t chaino_op_frame_size(uint8_t op) {
    switch (op) {
        case CH_OP_TEMP_C:
        case CH_OP_SESSION_END:
        case CH_OP_HEARTBEAT:
        case CH_OP_PIN_OPEN:
        case CH_OP_PIN_READ:
        case CH_OP_PIN_WRITE:
        case CH_OP_PIN_TOGGLE:
        case CH_OP_PIN_SET_MODE:
        case CH_OP_PIN_GET_MODE:
        case CH_OP_PIN_CLOSE:
        case CH_OP_ADC_OPEN:
        case CH_OP_ADC_READ:
        case CH_OP_ADC_CLOSE:
        case CH_OP_PWM_OPEN:
        case CH_OP_PWM_SET_DUTY:
        case CH_OP_PWM_GET_DUTY:
        case CH_OP_PWM_SET_FREQ:
        case CH_OP_PWM_GET_FREQ:
        case CH_OP_PWM_CLOSE:
        case CH_OP_TONE_OPEN:
        case CH_OP_TONE_PLAY:
        case CH_OP_TONE_STOP:
        case CH_OP_TONE_CLOSE:
        case CH_OP_NEO_OPEN:
        case CH_OP_NEO_CLOSE:
        case CH_OP_OLED_OPEN:
        case CH_OP_OLED_CLOSE:
        case CH_OP_OLED_CONFIG:
        case CH_OP_OLED_CLEAR:
        case CH_OP_OLED_FLUSH:
        case CH_OP_OLED_OBJ_NEW:
        case CH_OP_OLED_OBJ_REMOVE:
        case CH_OP_OLED_GROUP_OP:
            return CH_FRAME_SHORT;
        default:
            return CH_FRAME_SIZE;
    }
}

void chaino_frame_encode_ex(const ch_Frame *f, uint8_t proto_ver, uint8_t addr,
                            uint8_t *out, size_t frame_len) {
    if (frame_len != CH_FRAME_SHORT) frame_len = CH_FRAME_SIZE;
    uint8_t max_payload = (frame_len == CH_FRAME_SHORT) ? CH_PAYLOAD_SHORT : CH_PAYLOAD_MAX;
    memset(out, 0, frame_len);
    uint8_t plen = f->len > max_payload ? max_payload : f->len;
    out[0] = CH_FRAME_MAGIC;
    out[1] = (proto_ver == CH_PROTO_VER_2) ? CH_PROTO_VER_2 : CH_PROTO_VER;
    out[2] = f->op;
    out[3] = f->status;
    rp_put_u32(out + 4, f->session_id);
    rp_put_u32(out + 8, f->seq);
    out[12] = plen;
    out[13] = f->flags;
    if (plen > 0) memcpy(out + 14, f->payload, plen);
    uint16_t crc = (out[1] == CH_PROTO_VER_2)
                       ? chaino_crc16_addr(out, frame_len - 2u, addr)
                       : chaino_crc16(out, frame_len - 2u);
    rp_put_u16(out + frame_len - 2u, crc);
}

int chaino_frame_decode_ex(const uint8_t *raw, size_t frame_len, uint8_t addr,
                           ch_Frame *out, uint8_t *out_ver) {
    if (frame_len != CH_FRAME_SHORT && frame_len != CH_FRAME_SIZE) return -1;
    if (raw[0] != CH_FRAME_MAGIC) return -1;
    uint8_t ver = raw[1];
    if (ver != CH_PROTO_VER && ver != CH_PROTO_VER_2) return -3;
    if (ver == CH_PROTO_VER && frame_len != CH_FRAME_SIZE) return -1;
    uint8_t max_payload = (frame_len == CH_FRAME_SHORT) ? CH_PAYLOAD_SHORT : CH_PAYLOAD_MAX;
    uint8_t plen = raw[12];
    if (plen > max_payload) return -1;
    uint16_t want_crc = rp_get_u16(raw + frame_len - 2u);
    uint16_t got_crc = (ver == CH_PROTO_VER_2)
                           ? chaino_crc16_addr(raw, frame_len - 2u, addr)
                           : chaino_crc16(raw, frame_len - 2u);
    if (want_crc != got_crc) return -2;

    memset(out, 0, sizeof(*out));
    out->op = raw[2];
    out->status = raw[3];
    out->session_id = rp_get_u32(raw + 4);
    out->seq = rp_get_u32(raw + 8);
    out->len = plen;
    out->flags = raw[13];
    if (plen > 0) memcpy(out->payload, raw + 14, plen);
    if (out_ver) *out_ver = ver;
    return 0;
}

void chaino_frame_encode(const ch_Frame *f, uint8_t out[CH_FRAME_SIZE]) {
    chaino_frame_encode_ex(f, CH_PROTO_VER, 0u, out, CH_FRAME_SIZE);
}

int chaino_frame_decode(const uint8_t raw[CH_FRAME_SIZE], ch_Frame *out) {
    return chaino_frame_decode_ex(raw, CH_FRAME_SIZE, 0u, out, NULL);
}

static void set_err(char *err, size_t cap, const char *msg) {
    if (err && cap > 0) {
        snprintf(err, cap, "%s", msg ? msg : "chaino error");
    }
}

/* ---------------- Master RPC ---------------- */

static uint32_t g_master_baud = CH_I2C_DEFAULT_HZ;
static uint32_t g_master_session = 1u;
static uint32_t g_master_seq = 0u;
static int      g_master_ready = 0;
static uint8_t  g_node_v2[128];
static int      g_master_force_v1 = 0;
static ch_I2cStats g_i2c_stats;

void chaino_master_init(uint32_t baud_hz) {
    g_master_baud = baud_hz ? baud_hz : CH_I2C_DEFAULT_HZ;
    g_master_ready = (rp_hal_i2c_master_init(g_master_baud) == CH_I2C_OK);
    memset(g_node_v2, 0, sizeof(g_node_v2));
}

void chaino_master_set_node_v2(uint8_t addr, int enable) {
    if (addr == 0u) {
        g_master_force_v1 = enable ? 0 : 1;
        if (g_master_force_v1) memset(g_node_v2, 0, sizeof(g_node_v2));
        return;
    }
    if (addr < 128u) g_node_v2[addr] = enable ? 1u : 0u;
}

int chaino_master_node_is_v2(uint8_t addr) {
    return (addr < 128u && !g_master_force_v1 && g_node_v2[addr] != 0u) ? 1 : 0;
}

void chaino_master_clear_v2_all(void) {
    memset(g_node_v2, 0, sizeof(g_node_v2));
}

void chaino_master_get_stats(ch_I2cStats *out) {
    if (out) *out = g_i2c_stats;
}

void chaino_master_reset_stats(void) {
    memset(&g_i2c_stats, 0, sizeof(g_i2c_stats));
}

uint32_t chaino_master_new_session(void) {
    uint32_t r = rp_hal_rand32();
    uint64_t t = rp_hal_micros();
    g_master_session ^= r ^ (uint32_t)(t & 0xFFFFFFFFu) ^ 0x9E3779B9u;
    g_master_session += 1u;
    if (g_master_session == 0u) g_master_session = 1u;
    return g_master_session;
}

uint32_t chaino_master_next_seq(void) {
    g_master_seq += 1u;
    if (g_master_seq == 0u) g_master_seq = 1u;
    return g_master_seq;
}

static uint32_t default_rpc_timeout_ms(uint8_t op) {
    if (op == CH_OP_SET_ADDR) return 500u;
    return (g_master_baud >= 400000u) ? 20u : 60u;
}

static uint32_t first_read_settle_us(uint8_t op) {
    if (op == CH_OP_SET_ADDR || op == CH_OP_MODULE_CALL ||
        op == CH_OP_SESSION_BEGIN || op == CH_OP_SESSION_END) {
        return 200u;
    }
    if ((op >= CH_OP_OLED_OPEN && op <= CH_OP_OLED_GROUP_OP) ||
        op == CH_OP_NEO_SHOW_PACK) {
        return 140u;
    }
    return 80u;
}

static void rpc_sleep_us(uint32_t us, int ignore_stop) {
    if (ignore_stop) rp_hal_delay_us_raw(us);
    else rp_hal_sleep_us_step(us);
}

static int op_uses_v2(uint8_t addr, uint8_t op, uint32_t session_id) {
    if (g_master_force_v1 || addr >= 128u || !g_node_v2[addr] || session_id == 0u) return 0;
    if (op == CH_OP_PING || op == CH_OP_WHO || op == CH_OP_VERSION ||
        op == CH_OP_SESSION_BEGIN || op == CH_OP_SET_ADDR || op == CH_OP_MODULE_API) {
        return 0;
    }
    return 1;
}

static int master_rpc_internal(uint8_t addr, uint8_t op, uint32_t session_id,
                               const uint8_t *req_payload, uint8_t req_len,
                               ch_Frame *out_resp, uint32_t timeout_ms,
                               int max_tx_attempts, int ignore_stop,
                               char *err, size_t err_cap) {
    uint64_t rpc_t0_us = rp_hal_micros();
    if (addr < CH_I2C_ADDR_MIN || addr > CH_I2C_ADDR_MAX) {
        if (err && err_cap > 0) {
            snprintf(err, err_cap, "I2C address 0x%02X out of range (0x08..0x77)", addr);
        }
        g_i2c_stats.rpc_err++;
        return CH_RPC_ERR_COMM;
    }
    if (!g_master_ready) chaino_master_init(g_master_baud);
    if (!g_master_ready) {
        set_err(err, err_cap, "I2C1 master init failed");
        g_i2c_stats.rpc_err++;
        return CH_RPC_ERR_COMM;
    }

    int use_v2 = op_uses_v2(addr, op, session_id);
    uint8_t proto_ver = use_v2 ? CH_PROTO_VER_2 : CH_PROTO_VER;
    size_t frame_len = use_v2 ? chaino_op_frame_size(op) : CH_FRAME_SIZE;
    uint8_t max_payload = (frame_len == CH_FRAME_SHORT) ? CH_PAYLOAD_SHORT : CH_PAYLOAD_MAX;
    if (req_len > max_payload) {
        if (err && err_cap > 0) {
            snprintf(err, err_cap, "I2C payload exceeds %u bytes", (unsigned)max_payload);
        }
        g_i2c_stats.rpc_err++;
        return CH_RPC_ERR_COMM;
    }

    if (timeout_ms == 0u) timeout_ms = default_rpc_timeout_ms(op);
    uint64_t deadline_us = rpc_t0_us + (uint64_t)timeout_ms * 1000u;

    ch_Frame req;
    memset(&req, 0, sizeof(req));
    req.op = op;
    if (op == CH_OP_SESSION_BEGIN) {
        req.flags |= CH_FLAG_LEASE;
        if (!g_master_force_v1) req.flags |= CH_FLAG_V2_DUAL;
    }
    req.status = 0;
    req.session_id = session_id;
    req.seq = chaino_master_next_seq();
    req.len = req_len;
    if (req_len > 0 && req_payload) memcpy(req.payload, req_payload, req_len);

    uint8_t req_wire[CH_FRAME_SIZE];
    chaino_frame_encode_ex(&req, proto_ver, addr, req_wire, frame_len);

    if (use_v2) {
        if (frame_len == CH_FRAME_SHORT) g_i2c_stats.v2_short_rpcs++;
        else g_i2c_stats.v2_long_rpcs++;
    } else {
        g_i2c_stats.v1_rpcs++;
    }

    int tx_attempts = 0;
    int recovered = 0;
    int write_acked = 0;
    int last_err_kind = 0; /* 1=nack, 2=timeout, 3=bus, 4=crc, 5=busy, 6=arb_lost, 7=partial */
    uint32_t wire_reserve_us = (g_master_baud >= 400000u)
                                   ? (uint32_t)(frame_len == CH_FRAME_SHORT ? 2000u : 3800u)
                                   : (uint32_t)(frame_len == CH_FRAME_SHORT ? 7000u : 13000u);

    while (tx_attempts < max_tx_attempts) {
        if (!ignore_stop && rp_hal_stop_requested()) {
            set_err(err, err_cap, "execution stopped");
            g_i2c_stats.rpc_err++;
            return CH_RPC_ERR_STOPPED;
        }
        uint64_t now_us = rp_hal_micros();
        if (now_us >= deadline_us) {
            last_err_kind = (last_err_kind == 0) ? 2 : last_err_kind;
            break;
        }
        uint64_t rem_us64 = deadline_us - now_us;
        uint32_t xfer_us = (rem_us64 > 250000u) ? 250000u : (uint32_t)rem_us64;
        if (xfer_us < 1000u) xfer_us = 1000u;

        if (tx_attempts > 0) g_i2c_stats.retransmits++;
        tx_attempts++;
        g_i2c_stats.writes++;
        g_i2c_stats.bytes_tx += frame_len;
        int wrc = rp_hal_i2c_master_write(addr, req_wire, frame_len, xfer_us);
        if (wrc != CH_I2C_OK) {
            if (wrc == CH_I2C_ERR_ARB_LOST) {
                last_err_kind = 6;
                if (err && err_cap > 0) {
                    snprintf(err, err_cap, "node 0x%02X: I2C bus collision / dual Master (ARB_LOST)", addr);
                }
                g_i2c_stats.rpc_err++;
                return CH_RPC_ERR_BUS_CONFLICT;
            }
            if (wrc == CH_I2C_ERR_NACK) {
                /* Address NACK: node absent, zero bytes written; do NOT trigger bus recovery */
                last_err_kind = 1;
                if (tx_attempts < max_tx_attempts && rp_hal_micros() < deadline_us) {
                    rpc_sleep_us(500u, ignore_stop);
                }
                continue;
            }
            last_err_kind = (wrc == CH_I2C_ERR_TIMEOUT) ? 2 :
                            (wrc == CH_I2C_ERR_PARTIAL) ? 7 : 3;
            if (!recovered) {
                recovered = 1;
                g_i2c_stats.bus_recovers++;
                if (rp_hal_i2c_master_recover() != CH_I2C_OK) {
                    g_master_ready = 0; /* force re-init on next RPC */
                    if (err && err_cap > 0) {
                        snprintf(err, err_cap, "node 0x%02X: I2C BUS_STUCK (recovery failed)", addr);
                    }
                    g_i2c_stats.rpc_err++;
                    return CH_RPC_ERR_COMM;
                }
            }
            continue;
        }

        write_acked = 1;
        /* Brief settle wait so Slave Core 0 can finish fast ops before our first Read */
        uint32_t settle_us = first_read_settle_us(op);
        if (settle_us > 0u) {
            uint64_t tnow = rp_hal_micros();
            if (tnow + settle_us < deadline_us) rpc_sleep_us(settle_us, ignore_stop);
        }

        /* Single-deadline + status-table response polling loop */
        int rx_crc_retries = 0;
        int rx_stale_retries = 0;
        int rx_read_count = 0;
        int need_retransmit = 0;
        uint32_t poll_wait_us = 100u; /* adaptive backoff: 100 -> 200 -> 400 -> 800 -> 1000 us */

        while (1) {
            if (!ignore_stop && rp_hal_stop_requested()) {
                set_err(err, err_cap, "execution stopped");
                g_i2c_stats.rpc_err++;
                return CH_RPC_ERR_STOPPED;
            }
            now_us = rp_hal_micros();
            if (now_us >= deadline_us) {
                if (last_err_kind == 0) last_err_kind = 2;
                need_retransmit = 0;
                break;
            }
            rem_us64 = deadline_us - now_us;
            xfer_us = (rem_us64 > 250000u) ? 250000u : (uint32_t)rem_us64;
            if (xfer_us < 1000u) xfer_us = 1000u;

            uint8_t resp_wire[CH_FRAME_SIZE];
            rx_read_count++;
            g_i2c_stats.reads++;
            g_i2c_stats.bytes_rx += frame_len;
            int rrc = rp_hal_i2c_master_read(addr, resp_wire, frame_len, xfer_us);
            if (rrc != CH_I2C_OK) {
                if (rrc == CH_I2C_ERR_ARB_LOST) {
                    if (err && err_cap > 0) {
                        snprintf(err, err_cap, "node 0x%02X: I2C bus collision / dual Master (ARB_LOST)", addr);
                    }
                    g_i2c_stats.rpc_err++;
                    return CH_RPC_ERR_BUS_CONFLICT;
                }
                if (rrc == CH_I2C_ERR_NACK) {
                    last_err_kind = 1;
                    if (op == CH_OP_SET_ADDR && rp_hal_micros() + 5000u < deadline_us) {
                        rpc_sleep_us(5000u, ignore_stop);
                        continue;
                    }
                    need_retransmit = 1;
                    break;
                }
                last_err_kind = (rrc == CH_I2C_ERR_TIMEOUT) ? 2 :
                                (rrc == CH_I2C_ERR_PARTIAL) ? 7 : 3;
                if (!recovered) {
                    recovered = 1;
                    g_i2c_stats.bus_recovers++;
                    if (rp_hal_i2c_master_recover() != CH_I2C_OK) {
                        g_master_ready = 0;
                        if (err && err_cap > 0) {
                            snprintf(err, err_cap, "node 0x%02X: I2C BUS_STUCK (recovery failed)", addr);
                        }
                        g_i2c_stats.rpc_err++;
                        return CH_RPC_ERR_COMM;
                    }
                }
                if (rx_crc_retries < 2) {
                    rx_crc_retries++;
                    g_i2c_stats.crc_retries++;
                    rpc_sleep_us(200u, ignore_stop);
                    continue;
                }
                need_retransmit = 1;
                break;
            }

            ch_Frame resp;
            uint8_t resp_ver = 0u;
            int drc = chaino_frame_decode_ex(resp_wire, frame_len, addr, &resp, &resp_ver);
            if (drc == -3) {
                if (err && err_cap > 0) {
                    snprintf(err, err_cap, "node 0x%02X: unsupported protocol version %u",
                             addr, (unsigned)resp_wire[1]);
                }
                g_i2c_stats.rpc_err++;
                return CH_RPC_ERR_UNSUPPORTED_VER;
            }
            if (drc != 0) {
                last_err_kind = 4;
                if (rx_crc_retries < 4) {
                    rx_crc_retries++;
                    g_i2c_stats.crc_retries++;
                    continue; /* Read CRC error: immediate re-read without re-sending request */
                }
                need_retransmit = 1;
                break;
            }

            if (resp.status == CH_ST_UNSUPPORTED_VER) {
                if (err && err_cap > 0) {
                    snprintf(err, err_cap, "node 0x%02X: slave rejected unsupported protocol version", addr);
                }
                g_i2c_stats.rpc_err++;
                return CH_RPC_ERR_UNSUPPORTED_VER;
            }

            /* ISR RECEIVED marker: request landed cleanly; wait adaptively for Core 0 result */
            if (resp.status == CH_ST_RECEIVED) {
                last_err_kind = 5;
                g_i2c_stats.received_polls++;
                rpc_sleep_us(poll_wait_us, ignore_stop);
                if (poll_wait_us < 1000u) {
                    poll_wait_us <<= 1;
                    if (poll_wait_us > 1000u) poll_wait_us = 1000u;
                }
                continue;
            }

            if (resp.status == CH_ST_BAD_FRAME) {
                last_err_kind = 4;
                need_retransmit = 1;
                break;
            }

            /* Stale response from a prior request (e.g. legacy v1 slave before Core 0 polls):
               cap retries and reserve wire time so retransmission is always reachable! */
            if (resp.status == CH_ST_NO_REQ ||
                resp.op != req.op ||
                resp.session_id != req.session_id || resp.seq != req.seq) {
                uint64_t rem = (deadline_us > rp_hal_micros()) ? (deadline_us - rp_hal_micros()) : 0u;
                if (rx_stale_retries < 3 &&
                    (tx_attempts >= max_tx_attempts || rem > wire_reserve_us + poll_wait_us)) {
                    rx_stale_retries++;
                    rpc_sleep_us(poll_wait_us, ignore_stop);
                    if (poll_wait_us < 1000u) {
                        poll_wait_us <<= 1;
                        if (poll_wait_us > 1000u) poll_wait_us = 1000u;
                    }
                    continue;
                }
                need_retransmit = 1;
                break;
            }

            if (resp.status == CH_ST_BUSY) {
                last_err_kind = 5;
                g_i2c_stats.busy_polls++;
                rpc_sleep_us(poll_wait_us, ignore_stop);
                if (poll_wait_us < 1000u) {
                    poll_wait_us <<= 1;
                    if (poll_wait_us > 1000u) poll_wait_us = 1000u;
                }
                continue;
            }

            if (resp.status == CH_ST_OK) {
                if (op == CH_OP_SESSION_BEGIN) {
                    g_node_v2[addr] = (!g_master_force_v1 && (resp.flags & CH_FLAG_V2_DUAL)) ? 1u : 0u;
                } else if (op == CH_OP_SESSION_END) {
                    g_node_v2[addr] = 0u;
                }
                uint64_t dt_us = rp_hal_micros() - rpc_t0_us;
                g_i2c_stats.rpc_ok++;
                if (tx_attempts == 1 && rx_read_count == 1) g_i2c_stats.first_read_ok++;
                g_i2c_stats.total_us += dt_us;
                if (dt_us > g_i2c_stats.max_us) g_i2c_stats.max_us = (uint32_t)dt_us;
                if (out_resp) *out_resp = resp;
                return CH_RPC_OK;
            }

            if (resp.status == CH_ST_ERR) {
                char msg[CH_PAYLOAD_MAX + 1];
                memcpy(msg, resp.payload, resp.len);
                msg[resp.len] = '\0';
                if (err && err_cap > 0) {
                    snprintf(err, err_cap, "node 0x%02X: %s", addr,
                             msg[0] ? msg : "remote error");
                }
                g_i2c_stats.rpc_err++;
                return CH_RPC_ERR_REMOTE;
            }

            if (resp.status == CH_ST_SEQ_CONFLICT) {
                if (err && err_cap > 0) {
                    snprintf(err, err_cap, "node 0x%02X: SEQ_CONFLICT (mismatched retry)", addr);
                }
                g_i2c_stats.rpc_err++;
                return CH_RPC_ERR_SEQ_CONFLICT;
            }

            if (resp.status == CH_ST_SESSION_EXPIRED) {
                g_node_v2[addr] = 0u;
                char detail[CH_PAYLOAD_MAX + 1];
                memcpy(detail, resp.payload, resp.len);
                detail[resp.len] = '\0';
                if (err && err_cap > 0) {
                    if (detail[0]) {
                        snprintf(err, err_cap, "node 0x%02X: session expired (%s)", addr, detail);
                    } else {
                        snprintf(err, err_cap,
                                 "node 0x%02X: session expired (slave reset; operation result uncertain)",
                                 addr);
                    }
                }
                g_i2c_stats.rpc_err++;
                return CH_RPC_ERR_SESSION_EXPIRED;
            }

            if (err && err_cap > 0) {
                snprintf(err, err_cap, "node 0x%02X: unknown status %u", addr, (unsigned)resp.status);
            }
            g_i2c_stats.rpc_err++;
            return CH_RPC_ERR_REMOTE;
        }

        if (!need_retransmit) break;
    }

    g_i2c_stats.rpc_err++;
    if (err && err_cap > 0) {
        if (last_err_kind == 1 && !write_acked) {
            snprintf(err, err_cap, "no Chaino node at 0x%02X", addr);
        } else if (last_err_kind == 1) {
            snprintf(err, err_cap, "node 0x%02X: read NACK after write (operation result uncertain)", addr);
        } else if (last_err_kind == 4) {
            snprintf(err, err_cap,
                     "node 0x%02X: CRC/frame error (possible duplicate I2C address or bus noise)",
                     addr);
        } else if (last_err_kind == 5) {
            snprintf(err, err_cap, "node 0x%02X: slave busy timeout (operation result uncertain)", addr);
        } else if (last_err_kind == 7) {
            snprintf(err, err_cap, "node 0x%02X: partial I2C transfer aborted", addr);
        } else if (last_err_kind == 3) {
            snprintf(err, err_cap, "node 0x%02X: I2C bus error", addr);
        } else if (write_acked) {
            snprintf(err, err_cap, "node 0x%02X: I2C response timeout (operation result uncertain)", addr);
        } else {
            snprintf(err, err_cap, "node 0x%02X: I2C timeout", addr);
        }
    }
    return CH_RPC_ERR_COMM;
}

int chaino_master_rpc(uint8_t addr, uint8_t op, uint32_t session_id,
                      const uint8_t *req_payload, uint8_t req_len,
                      ch_Frame *out_resp, uint32_t timeout_ms,
                      char *err, size_t err_cap) {
    return master_rpc_internal(addr, op, session_id, req_payload, req_len,
                               out_resp, timeout_ms, 3, 0, err, err_cap);
}

int chaino_master_rpc_cleanup(uint8_t addr, uint8_t op, uint32_t session_id,
                              const uint8_t *req_payload, uint8_t req_len,
                              uint32_t timeout_ms, char *err, size_t err_cap) {
    uint32_t t = (timeout_ms == 0u || timeout_ms > 60u) ? 60u : timeout_ms;
    return master_rpc_internal(addr, op, session_id, req_payload, req_len,
                               NULL, t, 2, 1, err, err_cap);
}

/* Read-only passive Chaino v1 probe: reads 64B without writing any bytes.
   Prevents boot cleanup (D2) and scan from writing to non-Chaino I2C peripherals
   (e.g., EEPROMs, OLEDs, IMUs). Returns 1 only on a valid CRC-16 Chaino v1/v2 frame. */
static int chaino_master_probe_passive(uint8_t addr, ch_Frame *out_peek) {
    uint8_t raw[CH_FRAME_SIZE];
    int r = rp_hal_i2c_master_read(addr, raw, CH_FRAME_SIZE, 15000u);
    if (r != CH_I2C_OK) return 0;
    ch_Frame tmp;
    uint8_t ver = 0u;
    if (chaino_frame_decode_ex(raw, CH_FRAME_SIZE, addr, &tmp, &ver) != 0) {
        /* A slave left in v2 SHORT TX state may have a valid 32B frame in its first 32 bytes */
        if (chaino_frame_decode_ex(raw, CH_FRAME_SHORT, addr, &tmp, &ver) != 0) return 0;
    }
    if (out_peek) *out_peek = tmp;
    return 1;
}

void chaino_master_cleanup_all_slaves(void) {
    if (!g_master_ready) chaino_master_init(g_master_baud);
    if (!g_master_ready) return;
    chaino_master_clear_v2_all();
    for (uint32_t addr = CH_I2C_ADDR_MIN; addr <= CH_I2C_ADDR_MAX; addr++) {
        ch_Frame peek;
        if (!chaino_master_probe_passive((uint8_t)addr, &peek)) {
            continue; /* Absent or non-Chaino I2C device: never write a single byte */
        }
        if (peek.status == CH_ST_NO_REQ && peek.session_id == 0u) {
            continue; /* Verified fresh Chaino slave with no prior session */
        }
        char err[64];
        (void)master_rpc_internal((uint8_t)addr, CH_OP_SESSION_END, 0u, NULL, 0u,
                                  NULL, 20u, 1, 1, err, sizeof(err));
    }
}

/* Unified scan implementation (used by both chaino_master_scan and chaino_master_scan_addrs).
   Verifies both WHO and PING (unique 16-byte board ID) so duplicate I2C addresses on identical
   boards collide on PING CRC instead of silently passing WHO. */
static int master_scan_internal(ch_ScanNode *out_nodes, int max_nodes,
                                uint8_t *out_addrs, int max_addrs, int *out_total) {
    if (out_total) *out_total = 0;
    if (!g_master_ready) chaino_master_init(g_master_baud);
    if (!g_master_ready) return 0;

    int total = 0;
    int stored = 0;
    for (uint32_t addr = CH_I2C_ADDR_MIN; addr <= CH_I2C_ADDR_MAX; addr++) {
        if (rp_hal_stop_requested()) break;
        if (!chaino_master_probe_passive((uint8_t)addr, NULL)) continue;
        ch_Frame resp, ping_resp;
        char err[64];
        if (master_rpc_internal((uint8_t)addr, CH_OP_WHO, 0u, NULL, 0u,
                                &resp, 30u, 1, 0, err, sizeof(err)) != CH_RPC_OK) {
            continue;
        }
        if (master_rpc_internal((uint8_t)addr, CH_OP_PING, 0u, NULL, 0u,
                                &ping_resp, 30u, 1, 0, err, sizeof(err)) != CH_RPC_OK) {
            continue; /* Likely duplicate address colliding on unique board ID */
        }
        if (out_nodes && stored < max_nodes) {
            out_nodes[stored].addr = (uint8_t)addr;
            size_t n = resp.len;
            if (n >= sizeof(out_nodes[stored].who)) n = sizeof(out_nodes[stored].who) - 1u;
            memcpy(out_nodes[stored].who, resp.payload, n);
            out_nodes[stored].who[n] = '\0';
            stored++;
        } else if (out_addrs && stored < max_addrs) {
            out_addrs[stored++] = (uint8_t)addr;
        }
        total++;
    }
    if (out_total) *out_total = total;
    return stored;
}

int chaino_master_scan(ch_ScanNode *out_nodes, int max_nodes, int *out_total) {
    return master_scan_internal(out_nodes, max_nodes, NULL, 0, out_total);
}

int chaino_master_scan_addrs(uint8_t out_addrs[CH_I2C_ADDR_COUNT]) {
    return master_scan_internal(NULL, 0, out_addrs, (int)CH_I2C_ADDR_COUNT, NULL);
}

/* ---------------- Slave Service Loop (Core 0) ---------------- */

static uint8_t  g_slave_addr = CH_I2C_ADDR_DEFAULT;
static char     g_slave_fw_ver[24] = "0.6.0";
static uint64_t g_lease_deadline;
static uint32_t g_slave_active_session = 0u;
static uint8_t  g_slave_v2_dual = 0u;
static int      g_slave_has_last = 0;
static uint32_t g_slave_last_session = 0u;
static uint32_t g_slave_last_seq = 0u;
static size_t   g_slave_last_req_len = CH_FRAME_SIZE;
static size_t   g_slave_last_resp_len = CH_FRAME_SIZE;
static uint8_t  g_slave_last_req[CH_FRAME_SIZE];
static uint8_t  g_slave_last_resp[CH_FRAME_SIZE];

/* 1-slot pending buffer for frames arriving during poll_busy (e.g. SESSION_END during MODULE_CALL) */
static uint8_t  g_slave_pending_raw[CH_FRAME_SIZE];
static int      g_slave_pending_len = 0;

static void slave_publish_simple_ex(uint8_t op, uint8_t status, uint32_t session_id,
                                    uint32_t seq, const char *msg,
                                    uint8_t proto_ver, size_t frame_len, int require_idle) {
    if (frame_len != CH_FRAME_SHORT) frame_len = CH_FRAME_SIZE;
    uint8_t max_payload = (frame_len == CH_FRAME_SHORT) ? CH_PAYLOAD_SHORT : CH_PAYLOAD_MAX;
    ch_Frame f;
    memset(&f, 0, sizeof(f));
    f.op = op;
    f.status = status;
    f.session_id = session_id;
    f.seq = seq;
    if (msg && msg[0]) {
        size_t n = strlen(msg);
        if (n > max_payload) n = max_payload;
        memcpy(f.payload, msg, n);
        f.len = (uint8_t)n;
    }
    uint8_t wire[CH_FRAME_SIZE];
    chaino_frame_encode_ex(&f, proto_ver, g_slave_addr, wire, frame_len);
    rp_hal_i2c_slave_set_tx(wire, frame_len, require_idle);
}

static void slave_publish_simple(uint8_t op, uint8_t status, uint32_t session_id,
                                 uint32_t seq, const char *msg) {
    slave_publish_simple_ex(op, status, session_id, seq, msg, CH_PROTO_VER, CH_FRAME_SIZE, 1);
}

static void slave_clear_cache(void) {
    g_slave_has_last = 0;
    g_slave_last_session = 0u;
    g_slave_last_seq = 0u;
    g_slave_last_req_len = CH_FRAME_SIZE;
    g_slave_last_resp_len = CH_FRAME_SIZE;
    memset(g_slave_last_req, 0, sizeof(g_slave_last_req));
    memset(g_slave_last_resp, 0, sizeof(g_slave_last_resp));
}

static int slave_op_needs_busy(uint8_t op) {
    return (op == CH_OP_SET_ADDR || op == CH_OP_MODULE_CALL ||
            op == CH_OP_SESSION_BEGIN || op == CH_OP_SESSION_END);
}

void chaino_slave_init(uint8_t self_addr, const char *fw_version) {
    g_slave_addr = (self_addr >= CH_I2C_ADDR_MIN && self_addr <= CH_I2C_ADDR_MAX)
                       ? self_addr : CH_I2C_ADDR_DEFAULT;
    snprintf(g_slave_fw_ver, sizeof(g_slave_fw_ver), "%s",
             (fw_version && fw_version[0]) ? fw_version : "0.6.0");
    g_slave_active_session = 0u;
    g_slave_v2_dual = 0u;
    g_lease_deadline = 0;
    g_slave_pending_len = 0;
    slave_clear_cache();

    rp_hal_i2c_slave_init(g_slave_addr, CH_I2C_DEFAULT_HZ);

    /* Pre-encode constant RECEIVED frames once at boot so ISR publishes them with zero CPU/CRC cost */
    ch_Frame ack;
    memset(&ack, 0, sizeof(ack));
    ack.status = CH_ST_RECEIVED;
    uint8_t ack_v1_64[CH_FRAME_SIZE];
    uint8_t ack_v2_32[CH_FRAME_SHORT];
    uint8_t ack_v2_64[CH_FRAME_SIZE];
    chaino_frame_encode_ex(&ack, CH_PROTO_VER,   g_slave_addr, ack_v1_64, CH_FRAME_SIZE);
    chaino_frame_encode_ex(&ack, CH_PROTO_VER_2, g_slave_addr, ack_v2_32, CH_FRAME_SHORT);
    chaino_frame_encode_ex(&ack, CH_PROTO_VER_2, g_slave_addr, ack_v2_64, CH_FRAME_SIZE);
    rp_hal_i2c_slave_set_rx_acks(ack_v1_64, ack_v2_32, ack_v2_64);

    slave_publish_simple_ex(0u, CH_ST_NO_REQ, 0u, 0u, NULL, CH_PROTO_VER, CH_FRAME_SIZE, 0);
}

void chaino_slave_reset_session(void) {
    chaino_module_reset();
    chaino_dev_reset();
    chaino_oled_reset(1);
    g_slave_active_session = 0u;
    g_slave_v2_dual = 0u;
    g_lease_deadline = 0;
    slave_clear_cache();
}

int chaino_slave_has_active_neo_on_pin(uint32_t pin) {
    return chaino_dev_pin_owner_kind(pin) == RP_OWN_NEOPIXEL;
}

static void slave_execute_op(const ch_Frame *req, ch_Frame *resp) {
    char err[CH_PAYLOAD_MAX + 1];
    err[0] = '\0';
    int rc = 0;

    memset(resp, 0, sizeof(*resp));
    resp->op = req->op;
    resp->status = CH_ST_OK;
    resp->session_id = req->session_id;
    resp->seq = req->seq;

    switch (req->op) {
        case CH_OP_PING: {
            char bid[17];
            rp_hal_board_id(bid);
            memcpy(resp->payload, bid, 16);
            resp->len = 16;
            return;
        }
        case CH_OP_WHO: {
            size_t n = strlen(CH_WHO_NAME);
            if (n > CH_PAYLOAD_MAX) n = CH_PAYLOAD_MAX;
            memcpy(resp->payload, CH_WHO_NAME, n);
            resp->len = (uint8_t)n;
            return;
        }
        case CH_OP_VERSION: {
            size_t n = strlen(g_slave_fw_ver);
            if (n > CH_PAYLOAD_MAX) n = CH_PAYLOAD_MAX;
            memcpy(resp->payload, g_slave_fw_ver, n);
            resp->len = (uint8_t)n;
            return;
        }
        case CH_OP_TEMP_C: {
            chaino_put_f64(resp->payload, rp_hal_temp_c());
            resp->len = 8;
            return;
        }
        case CH_OP_SESSION_BEGIN: {
            if (req->session_id == 0u) {
                snprintf(err, sizeof(err), "session_id must be non-zero");
                rc = -1;
                break;
            }
            chaino_module_reset();
            chaino_dev_reset();
            chaino_oled_reset(0);
            slave_clear_cache();
            g_slave_active_session = req->session_id;
            resp->flags = req->flags & (CH_FLAG_LEASE | CH_FLAG_V2_DUAL);
            g_slave_v2_dual = (resp->flags & CH_FLAG_V2_DUAL) ? 1u : 0u;
            g_lease_deadline = (resp->flags & CH_FLAG_LEASE) ? rp_hal_millis() + CH_LEASE_MS : 0;
            size_t n = strlen(CH_WHO_NAME);
            if (n > CH_PAYLOAD_MAX) n = CH_PAYLOAD_MAX;
            memcpy(resp->payload, CH_WHO_NAME, n);
            resp->len = (uint8_t)n;
            return;
        }
        case CH_OP_SESSION_END: {
            if (req->session_id == 0u || req->session_id == g_slave_active_session) {
                chaino_slave_reset_session(); /* BUG-13: invalidate prior session's cached response */
            }
            return;
        }
        case CH_OP_SET_ADDR: {
            if (req->len < 1u) {
                snprintf(err, sizeof(err), "missing new address");
                rc = -1;
                break;
            }
            uint8_t new_addr = req->payload[0];
            if (new_addr < CH_I2C_ADDR_MIN || new_addr > CH_I2C_ADDR_MAX) {
                snprintf(err, sizeof(err), "address 0x%02X out of range", new_addr);
                rc = -1;
                break;
            }
            if (rp_cfg_save_addr(new_addr) != 0) {
                snprintf(err, sizeof(err), "flash config save failed");
                rc = -1;
                break;
            }
            resp->payload[0] = new_addr;
            resp->len = 1;
            return;
        }

        /* ---- Pin ---- */
        case CH_OP_MODULE_CALL:
        case CH_OP_MODULE_API:
            rc = chaino_module_request(req, resp, err, sizeof err);
            break;
        case CH_OP_PIN_OPEN: {
            if (req->len < 3u) { snprintf(err, sizeof(err), "bad PIN_OPEN"); rc = -1; break; }
            rc = chaino_dev_pin_open(req->payload[0], req->payload[1], req->payload[2],
                                     err, sizeof(err));
            break;
        }
        case CH_OP_PIN_READ: {
            if (req->len < 1u) { snprintf(err, sizeof(err), "bad PIN_READ"); rc = -1; break; }
            int v = 0;
            rc = chaino_dev_pin_read(req->payload[0], &v, err, sizeof(err));
            if (rc == 0) { resp->payload[0] = (uint8_t)(v ? 1 : 0); resp->len = 1; }
            break;
        }
        case CH_OP_PIN_WRITE: {
            if (req->len < 2u) { snprintf(err, sizeof(err), "bad PIN_WRITE"); rc = -1; break; }
            rc = chaino_dev_pin_write(req->payload[0], req->payload[1], err, sizeof(err));
            break;
        }
        case CH_OP_PIN_TOGGLE: {
            if (req->len < 1u) { snprintf(err, sizeof(err), "bad PIN_TOGGLE"); rc = -1; break; }
            rc = chaino_dev_pin_toggle(req->payload[0], err, sizeof(err));
            break;
        }
        case CH_OP_PIN_SET_MODE: {
            if (req->len < 4u) { snprintf(err, sizeof(err), "bad PIN_SET_MODE"); rc = -1; break; }
            rc = chaino_dev_pin_set_mode(req->payload[0], req->payload[1],
                                         req->payload[3], req->payload[2], 0,
                                         err, sizeof(err));
            break;
        }
        case CH_OP_PIN_GET_MODE: {
            if (req->len < 1u) { snprintf(err, sizeof(err), "bad PIN_GET_MODE"); rc = -1; break; }
            uint8_t mode = 0;
            rc = chaino_dev_pin_get_mode(req->payload[0], &mode, err, sizeof(err));
            if (rc == 0) { resp->payload[0] = mode; resp->len = 1; }
            break;
        }
        case CH_OP_PIN_CLOSE: {
            if (req->len >= 1u) chaino_dev_pin_close(req->payload[0]);
            return;
        }

        /* ---- Adc ---- */
        case CH_OP_ADC_OPEN: {
            if (req->len < 1u) { snprintf(err, sizeof(err), "bad ADC_OPEN"); rc = -1; break; }
            rc = chaino_dev_adc_open(req->payload[0], err, sizeof(err));
            break;
        }
        case CH_OP_ADC_READ: {
            if (req->len < 1u) { snprintf(err, sizeof(err), "bad ADC_READ"); rc = -1; break; }
            double v = 0.0;
            rc = chaino_dev_adc_read(req->payload[0], &v, err, sizeof(err));
            if (rc == 0) { chaino_put_f64(resp->payload, v); resp->len = 8; }
            break;
        }
        case CH_OP_ADC_CLOSE: {
            if (req->len >= 1u) chaino_dev_adc_close(req->payload[0]);
            return;
        }

        /* ---- Pwm ---- */
        case CH_OP_PWM_OPEN: {
            if (req->len < 9u) { snprintf(err, sizeof(err), "bad PWM_OPEN"); rc = -1; break; }
            double hz = chaino_get_f64(req->payload + 1);
            rc = chaino_dev_pwm_open(req->payload[0], hz, err, sizeof(err));
            break;
        }
        case CH_OP_PWM_SET_DUTY: {
            if (req->len < 9u) { snprintf(err, sizeof(err), "bad PWM_SET_DUTY"); rc = -1; break; }
            double r = chaino_get_f64(req->payload + 1);
            rc = chaino_dev_pwm_set_duty(req->payload[0], r, err, sizeof(err));
            break;
        }
        case CH_OP_PWM_GET_DUTY: {
            if (req->len < 1u) { snprintf(err, sizeof(err), "bad PWM_GET_DUTY"); rc = -1; break; }
            double r = 0.0;
            rc = chaino_dev_pwm_get_duty(req->payload[0], &r, err, sizeof(err));
            if (rc == 0) { chaino_put_f64(resp->payload, r); resp->len = 8; }
            break;
        }
        case CH_OP_PWM_SET_FREQ: {
            if (req->len < 9u) { snprintf(err, sizeof(err), "bad PWM_SET_FREQ"); rc = -1; break; }
            double hz = chaino_get_f64(req->payload + 1);
            rc = chaino_dev_pwm_set_freq(req->payload[0], hz, err, sizeof(err));
            break;
        }
        case CH_OP_PWM_GET_FREQ: {
            if (req->len < 1u) { snprintf(err, sizeof(err), "bad PWM_GET_FREQ"); rc = -1; break; }
            double hz = 0.0;
            rc = chaino_dev_pwm_get_freq(req->payload[0], &hz, err, sizeof(err));
            if (rc == 0) { chaino_put_f64(resp->payload, hz); resp->len = 8; }
            break;
        }
        case CH_OP_PWM_CLOSE: {
            if (req->len >= 1u) chaino_dev_pwm_close(req->payload[0]);
            return;
        }

        /* ---- Tone ---- */
        case CH_OP_TONE_OPEN: {
            if (req->len < 1u) { snprintf(err, sizeof(err), "bad TONE_OPEN"); rc = -1; break; }
            rc = chaino_dev_tone_open(req->payload[0], err, sizeof(err));
            break;
        }
        case CH_OP_TONE_PLAY: {
            if (req->len < 14u) { snprintf(err, sizeof(err), "bad TONE_PLAY"); rc = -1; break; }
            uint8_t pin = req->payload[0];
            uint8_t has_ms = req->payload[1];
            uint32_t ms = rp_get_u32(req->payload + 2);
            double hz = chaino_get_f64(req->payload + 6);
            rc = chaino_dev_tone_play(pin, hz, has_ms, ms, err, sizeof(err));
            break;
        }
        case CH_OP_TONE_STOP: {
            if (req->len < 1u) { snprintf(err, sizeof(err), "bad TONE_STOP"); rc = -1; break; }
            rc = chaino_dev_tone_stop(req->payload[0], err, sizeof(err));
            break;
        }
        case CH_OP_TONE_CLOSE: {
            if (req->len >= 1u) chaino_dev_tone_close(req->payload[0]);
            return;
        }

        /* ---- Neopixel (Phase 1 remote 1..8 LEDs) ---- */
        case CH_OP_NEO_OPEN: {
            if (req->len < 4u) { snprintf(err, sizeof(err), "bad NEO_OPEN"); rc = -1; break; }
            uint8_t pin = req->payload[0];
            uint16_t count = rp_get_u16(req->payload + 1);
            uint8_t order = req->payload[3];
            if (count == 0u || count > CH_REMOTE_NEO_MAX) {
                snprintf(err, sizeof(err), "remote Neopixel supports 1..%u LEDs", CH_REMOTE_NEO_MAX);
                rc = -1;
                break;
            }
            uint8_t slot = 0;
            rc = chaino_dev_neo_open(pin, count, order, &slot, err, sizeof(err));
            if (rc == 0) { resp->payload[0] = slot; resp->len = 1; }
            break;
        }
        case CH_OP_NEO_SHOW_PACK: {
            if (req->len < 2u) { snprintf(err, sizeof(err), "bad NEO_SHOW"); rc = -1; break; }
            uint8_t slot = req->payload[0];
            uint8_t count = req->payload[1];
            if (count > CH_REMOTE_NEO_MAX || (size_t)req->len < 2u + (size_t)count * 4u) {
                snprintf(err, sizeof(err), "bad NEO_SHOW length");
                rc = -1;
                break;
            }
            rc = chaino_dev_neo_show_packed(slot, count, req->payload + 2, err, sizeof(err));
            break;
        }
        case CH_OP_NEO_CLOSE: {
            if (req->len >= 1u) chaino_dev_neo_close(req->payload[0]);
            return;
        }

        /* ---- 1.3" SPI OLED Retained-Mode Engine (0x60..0x6C) ---- */
#if CH_HAS_LOCAL_OLED
        case CH_OP_OLED_OPEN: {
            chaino_oled_open();
            ch_OledConfig cur;
            chaino_oled_config(0u, NULL, &cur, rp_hal_micros(), NULL, 0u);
            rp_put_u16(resp->payload + 0, CH_OLED_WIDTH);
            rp_put_u16(resp->payload + 2, CH_OLED_HEIGHT);
            resp->payload[4] = CH_OLED_MAX_OBJS;
            resp->payload[5] = cur.fps;
            resp->payload[6] = cur.flags;
            resp->len = 7u;
            return;
        }
        case CH_OP_OLED_CLOSE: {
            chaino_oled_close();
            return;
        }
        case CH_OP_OLED_CONFIG: {
            if (req->len < 5u) { snprintf(err, sizeof(err), "bad OLED_CONFIG"); rc = -1; break; }
            ch_OledConfig inc = { req->payload[1], req->payload[2], req->payload[3], req->payload[4] };
            ch_OledConfig outc;
            rc = chaino_oled_config(req->payload[0], &inc, &outc, rp_hal_micros(), err, sizeof(err));
            if (rc == 0) {
                resp->payload[0] = outc.fps;
                resp->payload[1] = outc.bg;
                resp->payload[2] = outc.contrast;
                resp->payload[3] = outc.flags;
                resp->payload[4] = chaino_oled_count();
                resp->len = 5u;
            }
            break;
        }
        case CH_OP_OLED_CLEAR: {
            chaino_oled_clear();
            return;
        }
        case CH_OP_OLED_FLUSH: {
            chaino_oled_flush(rp_hal_micros());
            return;
        }
        case CH_OP_OLED_OBJ_NEW: {
            if (req->len < 10u) { snprintf(err, sizeof(err), "bad OLED_OBJ_NEW"); rc = -1; break; }
            uint32_t h = 0u;
            int16_t p0 = (int16_t)rp_get_u16(req->payload + 2);
            int16_t p1 = (int16_t)rp_get_u16(req->payload + 4);
            int16_t p2 = (int16_t)rp_get_u16(req->payload + 6);
            int16_t p3 = (int16_t)rp_get_u16(req->payload + 8);
            rc = chaino_oled_obj_new(req->payload[0], req->payload[1], p0, p1, p2, p3, &h, err, sizeof(err));
            if (rc == 0) {
                rp_put_u32(resp->payload, h);
                resp->len = 4u;
            }
            break;
        }
        case CH_OP_OLED_OBJ_REMOVE: {
            if (req->len < 4u) { snprintf(err, sizeof(err), "bad OLED_OBJ_REMOVE"); rc = -1; break; }
            chaino_oled_obj_remove(rp_get_u32(req->payload));
            return;
        }
        case CH_OP_OLED_OBJ_XFORM: {
            if (req->len < 34u) { snprintf(err, sizeof(err), "bad OLED_OBJ_XFORM"); rc = -1; break; }
            uint32_t h = rp_get_u32(req->payload + 0);
            uint8_t mask = req->payload[4];
            float vals[7];
            for (int i = 0; i < 7; i++) vals[i] = chaino_get_f32(req->payload + 6 + i * 4);
            rc = chaino_oled_obj_set_xform(h, mask, vals, err, sizeof(err));
            break;
        }
        case CH_OP_OLED_OBJ_STYLE: {
            if (req->len < 22u) { snprintf(err, sizeof(err), "bad OLED_OBJ_STYLE"); rc = -1; break; }
            uint32_t h = rp_get_u32(req->payload + 0);
            uint16_t mask = rp_get_u16(req->payload + 4);
            int16_t p0 = (int16_t)rp_get_u16(req->payload + 14);
            int16_t p1 = (int16_t)rp_get_u16(req->payload + 16);
            int16_t p2 = (int16_t)rp_get_u16(req->payload + 18);
            int16_t p3 = (int16_t)rp_get_u16(req->payload + 20);
            rc = chaino_oled_obj_set_style(h, mask,
                                           req->payload[6], req->payload[7], req->payload[8], req->payload[9],
                                           req->payload[10], req->payload[11], (int8_t)req->payload[12],
                                           p0, p1, p2, p3, err, sizeof(err));
            break;
        }
        case CH_OP_OLED_OBJ_MOTION: {
            if (req->len < 26u) { snprintf(err, sizeof(err), "bad OLED_OBJ_MOTION"); rc = -1; break; }
            uint32_t h = rp_get_u32(req->payload + 0);
            uint8_t mask = req->payload[4];
            float dx = chaino_get_f32(req->payload + 6);
            float dy = chaino_get_f32(req->payload + 10);
            float drot = chaino_get_f32(req->payload + 14);
            float bsec = chaino_get_f32(req->payload + 18);
            uint32_t bcnt = rp_get_u32(req->payload + 22);
            rc = chaino_oled_obj_set_motion(h, mask, dx, dy, drot, bsec, bcnt, err, sizeof(err));
            break;
        }
        case CH_OP_OLED_OBJ_DATA: {
            if (req->len < 10u) { snprintf(err, sizeof(err), "bad OLED_OBJ_DATA"); rc = -1; break; }
            uint32_t h = rp_get_u32(req->payload + 0);
            uint8_t tx_id = req->payload[4];
            uint8_t subop = req->payload[5];
            uint8_t flags = req->payload[6];
            uint16_t off = rp_get_u16(req->payload + 7);
            uint8_t dlen = req->payload[9];
            if ((size_t)req->len < 10u + (size_t)dlen) {
                snprintf(err, sizeof(err), "truncated OLED_OBJ_DATA");
                rc = -1;
                break;
            }
            rc = chaino_oled_obj_data(h, tx_id, subop, flags, off, req->payload + 10, dlen, err, sizeof(err));
            break;
        }
        case CH_OP_OLED_OBJ_GET: {
            if (req->len < 9u) { snprintf(err, sizeof(err), "bad OLED_OBJ_GET"); rc = -1; break; }
            uint32_t h = rp_get_u32(req->payload + 0);
            uint8_t q = req->payload[4];
            int16_t a0 = (int16_t)rp_get_u16(req->payload + 5);
            int16_t a1 = (int16_t)rp_get_u16(req->payload + 7);
            uint8_t olen = 0u;
            rc = chaino_oled_obj_get(h, q, a0, a1, resp->payload, &olen, err, sizeof(err));
            if (rc == 0) resp->len = olen;
            break;
        }
        case CH_OP_OLED_GROUP_OP: {
            if (req->len < 9u) { snprintf(err, sizeof(err), "bad OLED_GROUP_OP"); rc = -1; break; }
            uint32_t gh = rp_get_u32(req->payload + 0);
            uint8_t subop = req->payload[4];
            uint32_t ch = rp_get_u32(req->payload + 5);
            rc = chaino_oled_group_op(gh, subop, ch, err, sizeof(err));
            break;
        }
#endif

        default:
            snprintf(err, sizeof(err), "unsupported op 0x%02X", req->op);
            rc = -1;
            break;
    }

    if (rc == -2) {
        resp->status = CH_ST_SESSION_EXPIRED;
        size_t n = strlen(err);
        if (n > CH_PAYLOAD_MAX) n = CH_PAYLOAD_MAX;
        memcpy(resp->payload, err, n);
        resp->len = (uint8_t)n;
    } else if (rc != 0) {
        resp->status = CH_ST_ERR;
        size_t n = strlen(err);
        if (n > CH_PAYLOAD_MAX) n = CH_PAYLOAD_MAX;
        memcpy(resp->payload, err, n);
        resp->len = (uint8_t)n;
    }
}

/* A running user callback may service transport, but never another callback.
   Keep the last completed request/response untouched for duplicate suppression.
   Non-heartbeat frames are held in a 1-slot pending buffer; matching SESSION_END
   immediately cancels the running module VM so STOP teardown never times out! */
void chaino_slave_poll_busy(void) {
    uint8_t raw[CH_FRAME_SIZE];
    int rlen = rp_hal_i2c_slave_poll_rx(raw);
    if (rlen == 0) return;
    if (rlen < 0) {
        slave_publish_simple(0u, CH_ST_BAD_FRAME, 0u, 0u, NULL);
        return;
    }
    ch_Frame req;
    uint8_t ver = CH_PROTO_VER;
    int drc = chaino_frame_decode_ex(raw, (size_t)rlen, g_slave_addr, &req, &ver);
    if (drc == -3) {
        slave_publish_simple(0u, CH_ST_UNSUPPORTED_VER, 0u, 0u, NULL);
        return;
    }
    if (drc != 0) {
        size_t flen = (ver == CH_PROTO_VER_2) ? (size_t)rlen : CH_FRAME_SIZE;
        slave_publish_simple_ex(0u, CH_ST_BAD_FRAME, 0u, 0u, NULL, ver, flen, 1);
        return;
    }
    size_t resp_len = (ver == CH_PROTO_VER_2) ? (size_t)rlen : CH_FRAME_SIZE;
    if (req.op == CH_OP_HEARTBEAT) {
        uint64_t now = rp_hal_millis();
        uint8_t status = CH_ST_SESSION_EXPIRED;
        if (g_lease_deadline > now && req.session_id == g_slave_active_session) {
            g_lease_deadline = now + CH_LEASE_MS;
            status = CH_ST_OK;
        }
        slave_publish_simple_ex(req.op, status, req.session_id, req.seq, NULL, ver, resp_len, 1);
        return;
    }
    /* Buffer the frame so chaino_slave_poll() executes it right after the busy callback returns */
    memcpy(g_slave_pending_raw, raw, (size_t)rlen);
    g_slave_pending_len = rlen;
    if (req.op == CH_OP_SESSION_END &&
        (req.session_id == 0u || req.session_id == g_slave_active_session)) {
        rp_module_request_stop();
    }
    slave_publish_simple_ex(req.op, CH_ST_BUSY, req.session_id, req.seq, NULL, ver, resp_len, 1);
}

void chaino_slave_poll(void) {
    if (g_lease_deadline && rp_hal_millis() >= g_lease_deadline) {
        chaino_slave_reset_session();
        chaino_oled_flush(rp_hal_micros());
        slave_publish_simple_ex(0u, CH_ST_NO_REQ, 0u, 0u, NULL, CH_PROTO_VER, CH_FRAME_SIZE, 1);
    }

    uint8_t raw[CH_FRAME_SIZE];
    int rlen = 0;
    if (g_slave_pending_len > 0) {
        rlen = g_slave_pending_len;
        memcpy(raw, g_slave_pending_raw, (size_t)rlen);
        g_slave_pending_len = 0;
    } else {
        rlen = rp_hal_i2c_slave_poll_rx(raw);
    }
    if (rlen == 0) return;
    if (rlen < 0) {
        slave_publish_simple(0u, CH_ST_BAD_FRAME, 0u, 0u, NULL);
        return;
    }

    ch_Frame req;
    uint8_t ver = CH_PROTO_VER;
    int drc = chaino_frame_decode_ex(raw, (size_t)rlen, g_slave_addr, &req, &ver);
    if (drc == -3) {
        slave_publish_simple(0u, CH_ST_UNSUPPORTED_VER, 0u, 0u, NULL);
        return;
    }
    if (drc != 0) {
        size_t flen = (raw[1] == CH_PROTO_VER_2 && (rlen == (int)CH_FRAME_SHORT || rlen == (int)CH_FRAME_SIZE))
                          ? (size_t)rlen : CH_FRAME_SIZE;
        uint8_t rver = (raw[1] == CH_PROTO_VER_2) ? CH_PROTO_VER_2 : CH_PROTO_VER;
        slave_publish_simple_ex(0u, CH_ST_BAD_FRAME, 0u, 0u, NULL, rver, flen, 1);
        return;
    }

    /* Validate v2 op-specific frame length */
    size_t resp_len = (ver == CH_PROTO_VER_2) ? chaino_op_frame_size(req.op) : CH_FRAME_SIZE;
    if (ver == CH_PROTO_VER_2 && (size_t)rlen != resp_len) {
        slave_publish_simple_ex(0u, CH_ST_BAD_FRAME, 0u, 0u, NULL, ver, (size_t)rlen, 1);
        return;
    }

    /* BUG-13: Check active session validity for device ops BEFORE g_slave_v2_dual / dedup cache,
       so a rebooted Slave always returns CH_ST_SESSION_EXPIRED (even on v2 SHORT frames!) */
    if (req.op >= 0x10u && req.op != CH_OP_MODULE_API &&
        (req.session_id == 0u || req.session_id != g_slave_active_session)) {
        slave_publish_simple_ex(req.op, CH_ST_SESSION_EXPIRED, req.session_id, req.seq, NULL, ver, resp_len, 1);
        return;
    }

    /* A heartbeat never replaces the last device response used for deduplication. */
    if (req.op == CH_OP_HEARTBEAT) {
        int live = g_lease_deadline && req.session_id == g_slave_active_session;
        if (live) g_lease_deadline = rp_hal_millis() + CH_LEASE_MS;
        slave_publish_simple_ex(req.op, live ? CH_ST_OK : CH_ST_SESSION_EXPIRED,
                                req.session_id, req.seq, NULL, ver, resp_len, 1);
        return;
    }

    /* Reject v2 frames on an active v1-only session (except idempotent SESSION_END after reboot) */
    if (ver == CH_PROTO_VER_2 && !g_slave_v2_dual && req.op != CH_OP_SESSION_END) {
        slave_publish_simple_ex(0u, CH_ST_BAD_FRAME, 0u, 0u, NULL, ver, resp_len, 1);
        return;
    }

    /* N2 fix: Session-scoped deduplication applies ONLY when session_id != 0. */
    if (req.session_id != 0u &&
        g_slave_has_last &&
        req.session_id == g_slave_last_session &&
        req.seq == g_slave_last_seq) {
        if ((size_t)rlen == g_slave_last_req_len &&
            memcmp(raw, g_slave_last_req, (size_t)rlen) == 0) {
            rp_hal_i2c_slave_set_tx(g_slave_last_resp, g_slave_last_resp_len, 1);
            return;
        }
        slave_publish_simple_ex(req.op, CH_ST_SEQ_CONFLICT, req.session_id, req.seq, NULL, ver, resp_len, 1);
        return;
    }

    /* Only slow blocking ops publish BUSY; fast ops rely on ISR RECEIVED marker */
    if (slave_op_needs_busy(req.op)) {
        slave_publish_simple_ex(req.op, CH_ST_BUSY, req.session_id, req.seq, NULL, ver, resp_len, 1);
    }

    ch_Frame resp;
    slave_execute_op(&req, &resp);
    if (g_lease_deadline && req.session_id == g_slave_active_session && resp.status == CH_ST_OK)
        g_lease_deadline = rp_hal_millis() + CH_LEASE_MS;

    uint8_t resp_wire[CH_FRAME_SIZE];
    chaino_frame_encode_ex(&resp, ver, g_slave_addr, resp_wire, resp_len);

    /* Cache session-scoped requests (session_id != 0) for at-most-once retry replay */
    if (req.session_id != 0u && req.session_id == g_slave_active_session) {
        memcpy(g_slave_last_req, raw, (size_t)rlen);
        memcpy(g_slave_last_resp, resp_wire, resp_len);
        g_slave_last_req_len = (size_t)rlen;
        g_slave_last_resp_len = resp_len;
        g_slave_last_session = req.session_id;
        g_slave_last_seq = req.seq;
        g_slave_has_last = 1;
    }

    if (g_slave_pending_len == 0) {
        rp_hal_i2c_slave_set_tx(resp_wire, resp_len, 1);
    }
}
