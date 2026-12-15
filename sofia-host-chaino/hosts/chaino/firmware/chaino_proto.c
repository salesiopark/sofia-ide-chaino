/* Chaino I2C binary protocol v1 implementation (Master RPC + Cleanup RPC + Slave service loop). */
#include "chaino_proto.h"
#include "chaino_dev.h"
#include "chaino_oled_engine.h"
#include "rp_flash.h"
#include "rp_hal.h"
#include "rp_proto.h"

#include <stdio.h>
#include <string.h>

/* ---------------- CRC-16/CCITT-FALSE ---------------- */

uint16_t chaino_crc16(const uint8_t *data, size_t len) {
    uint16_t crc = 0xFFFFu;
    for (size_t i = 0; i < len; i++) {
        crc ^= (uint16_t)((uint16_t)data[i] << 8);
        for (int b = 0; b < 8; b++) {
            if (crc & 0x8000u) crc = (uint16_t)((crc << 1) ^ 0x1021u);
            else crc = (uint16_t)(crc << 1);
        }
    }
    return crc;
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

void chaino_frame_encode(const ch_Frame *f, uint8_t out[CH_FRAME_SIZE]) {
    memset(out, 0, CH_FRAME_SIZE);
    uint8_t plen = f->len > CH_PAYLOAD_MAX ? CH_PAYLOAD_MAX : f->len;
    out[0] = CH_FRAME_MAGIC;
    out[1] = CH_PROTO_VER;
    out[2] = f->op;
    out[3] = f->status;
    rp_put_u32(out + 4, f->session_id);
    rp_put_u32(out + 8, f->seq);
    out[12] = plen;
    out[13] = f->flags;
    if (plen > 0) memcpy(out + 14, f->payload, plen);
    uint16_t crc = chaino_crc16(out, 62u);
    rp_put_u16(out + 62, crc);
}

int chaino_frame_decode(const uint8_t raw[CH_FRAME_SIZE], ch_Frame *out) {
    if (raw[0] != CH_FRAME_MAGIC || raw[1] != CH_PROTO_VER) return -1;
    uint8_t plen = raw[12];
    if (plen > CH_PAYLOAD_MAX) return -1;
    uint16_t want_crc = rp_get_u16(raw + 62);
    uint16_t got_crc = chaino_crc16(raw, 62u);
    if (want_crc != got_crc) return -2;

    memset(out, 0, sizeof(*out));
    out->op = raw[2];
    out->status = raw[3];
    out->session_id = rp_get_u32(raw + 4);
    out->seq = rp_get_u32(raw + 8);
    out->len = plen;
    out->flags = raw[13];
    if (plen > 0) memcpy(out->payload, raw + 14, plen);
    return 0;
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

void chaino_master_init(uint32_t baud_hz) {
    g_master_baud = baud_hz ? baud_hz : CH_I2C_DEFAULT_HZ;
    g_master_ready = (rp_hal_i2c_master_init(g_master_baud) == CH_I2C_OK);
}

uint32_t chaino_master_new_session(void) {
    uint64_t t = rp_hal_micros();
    g_master_session ^= (uint32_t)(t & 0xFFFFFFFFu) ^ 0x9E3779B9u;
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

static void rpc_sleep_ms(uint32_t ms, int ignore_stop) {
    if (ignore_stop) rp_hal_delay_ms_raw(ms);
    else rp_hal_sleep_ms_step(ms);
}

static int master_rpc_internal(uint8_t addr, uint8_t op, uint32_t session_id,
                               const uint8_t *req_payload, uint8_t req_len,
                               ch_Frame *out_resp, uint32_t timeout_ms,
                               int max_tx_attempts, int ignore_stop,
                               char *err, size_t err_cap) {
    if (addr < CH_I2C_ADDR_MIN || addr > CH_I2C_ADDR_MAX) {
        if (err && err_cap > 0) {
            snprintf(err, err_cap, "I2C address 0x%02X out of range (0x08..0x77)", addr);
        }
        return CH_RPC_ERR_COMM;
    }
    if (!g_master_ready) chaino_master_init(g_master_baud);
    if (!g_master_ready) {
        set_err(err, err_cap, "I2C1 master init failed");
        return CH_RPC_ERR_COMM;
    }
    if (req_len > CH_PAYLOAD_MAX) {
        set_err(err, err_cap, "I2C payload exceeds 48 bytes");
        return CH_RPC_ERR_COMM;
    }

    if (timeout_ms == 0u) timeout_ms = default_rpc_timeout_ms(op);
    uint64_t deadline_ms = rp_hal_millis() + (uint64_t)timeout_ms;

    ch_Frame req;
    memset(&req, 0, sizeof(req));
    req.op = op;
    if (op == CH_OP_SESSION_BEGIN) req.flags |= CH_FLAG_LEASE;
    req.status = 0;
    req.session_id = session_id;
    req.seq = chaino_master_next_seq();
    req.len = req_len;
    if (req_len > 0 && req_payload) memcpy(req.payload, req_payload, req_len);

    uint8_t req_wire[CH_FRAME_SIZE];
    chaino_frame_encode(&req, req_wire);

    int tx_attempts = 0;
    int recovered = 0;
    int last_err_kind = 0; /* 1=nack, 2=timeout, 3=bus, 4=crc, 5=busy */

    while (tx_attempts < max_tx_attempts) {
        if (!ignore_stop && rp_hal_stop_requested()) {
            set_err(err, err_cap, "execution stopped");
            return CH_RPC_ERR_STOPPED;
        }
        uint64_t now = rp_hal_millis();
        if (now >= deadline_ms) {
            last_err_kind = (last_err_kind == 0) ? 2 : last_err_kind;
            break;
        }
        uint32_t rem_ms = (uint32_t)(deadline_ms - now);
        uint32_t xfer_us = rem_ms * 1000u;
        if (xfer_us > 250000u) xfer_us = 250000u;

        tx_attempts++;
        int wrc = rp_hal_i2c_master_write(addr, req_wire, CH_FRAME_SIZE, xfer_us);
        if (wrc != CH_I2C_OK) {
            if (wrc == CH_I2C_ERR_NACK) {
                /* NACK is normal when absent; do NOT trigger bus recovery */
                last_err_kind = 1;
                if (tx_attempts < max_tx_attempts && rp_hal_millis() < deadline_ms) {
                    rpc_sleep_ms(1u, ignore_stop);
                }
                continue;
            }
            last_err_kind = (wrc == CH_I2C_ERR_TIMEOUT) ? 2 : 3;
            if (!recovered) {
                recovered = 1;
                if (rp_hal_i2c_master_recover() != CH_I2C_OK) {
                    if (err && err_cap > 0) {
                        snprintf(err, err_cap, "node 0x%02X: I2C BUS_STUCK (recovery failed)", addr);
                    }
                    return CH_RPC_ERR_COMM;
                }
            }
            continue;
        }

        /* Write succeeded; poll response without re-sending request on CRC error */
        int rx_crc_retries = 0;
        int rx_stale_retries = 0;
        int need_retransmit = 0;

        while (1) {
            if (!ignore_stop && rp_hal_stop_requested()) {
                set_err(err, err_cap, "execution stopped");
                return CH_RPC_ERR_STOPPED;
            }
            now = rp_hal_millis();
            if (now >= deadline_ms) {
                if (last_err_kind == 0) last_err_kind = 2;
                need_retransmit = 0;
                break;
            }
            rem_ms = (uint32_t)(deadline_ms - now);
            xfer_us = rem_ms * 1000u;
            if (xfer_us > 250000u) xfer_us = 250000u;

            uint8_t resp_wire[CH_FRAME_SIZE];
            int rrc = rp_hal_i2c_master_read(addr, resp_wire, CH_FRAME_SIZE, xfer_us);
            if (rrc != CH_I2C_OK) {
                if (rrc == CH_I2C_ERR_NACK) {
                    last_err_kind = 1;
                    if (op == CH_OP_SET_ADDR && rp_hal_millis() + 5u < deadline_ms) {
                        rpc_sleep_ms(5u, ignore_stop);
                        continue;
                    }
                    need_retransmit = 1;
                    break;
                }
                last_err_kind = (rrc == CH_I2C_ERR_TIMEOUT) ? 2 : 3;
                if (!recovered) {
                    recovered = 1;
                    if (rp_hal_i2c_master_recover() != CH_I2C_OK) {
                        if (err && err_cap > 0) {
                            snprintf(err, err_cap, "node 0x%02X: I2C BUS_STUCK (recovery failed)", addr);
                        }
                        return CH_RPC_ERR_COMM;
                    }
                }
                if (rx_crc_retries < 2) {
                    rx_crc_retries++;
                    rpc_sleep_ms(1u, ignore_stop);
                    continue;
                }
                need_retransmit = 1;
                break;
            }

            ch_Frame resp;
            if (chaino_frame_decode(resp_wire, &resp) != 0) {
                last_err_kind = 4;
                if (rx_crc_retries < 4) {
                    rx_crc_retries++;
                    rpc_sleep_ms(1u, ignore_stop);
                    continue;
                }
                need_retransmit = 1;
                break;
            }

            if (resp.status == CH_ST_BAD_FRAME) {
                last_err_kind = 4;
                need_retransmit = 1;
                break;
            }

            if (resp.status == CH_ST_NO_REQ ||
                resp.op != req.op ||
                resp.session_id != req.session_id || resp.seq != req.seq) {
                if (rx_stale_retries < 12) {
                    rx_stale_retries++;
                    rpc_sleep_ms(1u, ignore_stop);
                    continue;
                }
                need_retransmit = 1;
                break;
            }

            if (resp.status == CH_ST_BUSY) {
                last_err_kind = 5;
                rpc_sleep_ms(1u, ignore_stop);
                continue;
            }

            if (resp.status == CH_ST_OK) {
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
                return CH_RPC_ERR_REMOTE;
            }

            if (resp.status == CH_ST_SEQ_CONFLICT) {
                if (err && err_cap > 0) {
                    snprintf(err, err_cap, "node 0x%02X: SEQ_CONFLICT (mismatched retry)", addr);
                }
                return CH_RPC_ERR_SEQ_CONFLICT;
            }

            if (resp.status == CH_ST_SESSION_EXPIRED) {
                if (err && err_cap > 0) {
                    snprintf(err, err_cap,
                             "node 0x%02X: session expired (slave reset; operation result uncertain)",
                             addr);
                }
                return CH_RPC_ERR_SESSION_EXPIRED;
            }

            if (err && err_cap > 0) {
                snprintf(err, err_cap, "node 0x%02X: unknown status %u", addr, (unsigned)resp.status);
            }
            return CH_RPC_ERR_REMOTE;
        }

        if (!need_retransmit) break;
    }

    if (err && err_cap > 0) {
        if (last_err_kind == 1) {
            snprintf(err, err_cap, "no Chaino node at 0x%02X", addr);
        } else if (last_err_kind == 4) {
            snprintf(err, err_cap,
                     "node 0x%02X: CRC/frame error (possible duplicate I2C address or bus noise)",
                     addr);
        } else if (last_err_kind == 5) {
            snprintf(err, err_cap, "node 0x%02X: slave busy timeout", addr);
        } else if (last_err_kind == 3) {
            snprintf(err, err_cap, "node 0x%02X: I2C bus error", addr);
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
   (e.g., EEPROMs, OLEDs, IMUs). Returns 1 only on a valid CRC-16 Chaino v1 frame. */
static int chaino_master_probe_passive(uint8_t addr, ch_Frame *out_peek) {
    uint8_t raw[CH_FRAME_SIZE];
    int r = rp_hal_i2c_master_read(addr, raw, CH_FRAME_SIZE, 15000u);
    if (r != CH_I2C_OK) return 0;
    ch_Frame tmp;
    if (chaino_frame_decode(raw, &tmp) != 0) return 0;
    if (out_peek) *out_peek = tmp;
    return 1;
}

void chaino_master_cleanup_all_slaves(void) {
    if (!g_master_ready) chaino_master_init(g_master_baud);
    if (!g_master_ready) return;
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

int chaino_master_scan(ch_ScanNode *out_nodes, int max_nodes, int *out_total) {
    if (out_total) *out_total = 0;
    if (!g_master_ready) chaino_master_init(g_master_baud);
    if (!g_master_ready) return 0;

    int total = 0;
    int stored = 0;
    for (uint32_t addr = CH_I2C_ADDR_MIN; addr <= CH_I2C_ADDR_MAX; addr++) {
        if (rp_hal_stop_requested()) break;
        if (!chaino_master_probe_passive((uint8_t)addr, NULL)) continue;
        ch_Frame resp;
        char err[64];
        if (master_rpc_internal((uint8_t)addr, CH_OP_WHO, 0u, NULL, 0u,
                                &resp, 30u, 1, 0, err, sizeof(err)) == CH_RPC_OK) {
            if (out_nodes && stored < max_nodes) {
                out_nodes[stored].addr = (uint8_t)addr;
                size_t n = resp.len;
                if (n >= sizeof(out_nodes[stored].who)) n = sizeof(out_nodes[stored].who) - 1u;
                memcpy(out_nodes[stored].who, resp.payload, n);
                out_nodes[stored].who[n] = '\0';
                stored++;
            }
            total++;
        }
    }
    if (out_total) *out_total = total;
    return stored;
}

int chaino_master_scan_addrs(uint8_t out_addrs[CH_I2C_ADDR_COUNT]) {
    if (!g_master_ready) chaino_master_init(g_master_baud);
    if (!g_master_ready) return 0;

    int count = 0;
    for (uint32_t addr = CH_I2C_ADDR_MIN; addr <= CH_I2C_ADDR_MAX; addr++) {
        if (rp_hal_stop_requested()) break;
        if (!chaino_master_probe_passive((uint8_t)addr, NULL)) continue;
        ch_Frame resp;
        char err[64];
        if (master_rpc_internal((uint8_t)addr, CH_OP_WHO, 0u, NULL, 0u,
                                &resp, 30u, 1, 0, err, sizeof(err)) == CH_RPC_OK) {
            if (out_addrs && count < (int)CH_I2C_ADDR_COUNT) {
                out_addrs[count] = (uint8_t)addr;
            }
            count++;
        }
    }
    return count;
}

/* ---------------- Slave Service Loop (Core 0) ---------------- */

static uint8_t  g_slave_addr = CH_I2C_ADDR_DEFAULT;
static char     g_slave_fw_ver[24] = "0.3.1";
static uint64_t g_lease_deadline;
static uint32_t g_slave_active_session = 0u;
static int      g_slave_has_last = 0;
static uint32_t g_slave_last_session = 0u;
static uint32_t g_slave_last_seq = 0u;
static uint8_t  g_slave_last_req[CH_FRAME_SIZE];
static uint8_t  g_slave_last_resp[CH_FRAME_SIZE];

static void slave_publish_simple(uint8_t op, uint8_t status, uint32_t session_id,
                                 uint32_t seq, const char *msg) {
    ch_Frame f;
    memset(&f, 0, sizeof(f));
    f.op = op;
    f.status = status;
    f.session_id = session_id;
    f.seq = seq;
    if (msg && msg[0]) {
        size_t n = strlen(msg);
        if (n > CH_PAYLOAD_MAX) n = CH_PAYLOAD_MAX;
        memcpy(f.payload, msg, n);
        f.len = (uint8_t)n;
    }
    uint8_t wire[CH_FRAME_SIZE];
    chaino_frame_encode(&f, wire);
    rp_hal_i2c_slave_set_tx(wire);
}

static void slave_clear_cache(void) {
    g_slave_has_last = 0;
    g_slave_last_session = 0u;
    g_slave_last_seq = 0u;
    memset(g_slave_last_req, 0, sizeof(g_slave_last_req));
    memset(g_slave_last_resp, 0, sizeof(g_slave_last_resp));
}

void chaino_slave_init(uint8_t self_addr, const char *fw_version) {
    g_slave_addr = (self_addr >= CH_I2C_ADDR_MIN && self_addr <= CH_I2C_ADDR_MAX)
                       ? self_addr : CH_I2C_ADDR_DEFAULT;
    snprintf(g_slave_fw_ver, sizeof(g_slave_fw_ver), "%s",
             (fw_version && fw_version[0]) ? fw_version : "0.3.1");
    g_slave_active_session = 0u;
    g_lease_deadline = 0;
    slave_clear_cache();

    rp_hal_i2c_slave_init(g_slave_addr, CH_I2C_DEFAULT_HZ);
    slave_publish_simple(0u, CH_ST_NO_REQ, 0u, 0u, NULL);
}

void chaino_slave_reset_session(void) {
    chaino_module_reset();
    chaino_dev_reset();
    chaino_oled_reset(1);
    g_slave_active_session = 0u;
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
            resp->flags = req->flags & CH_FLAG_LEASE;
            g_lease_deadline = resp->flags ? rp_hal_millis() + CH_LEASE_MS : 0;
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

    if (rc != 0) {
        resp->status = CH_ST_ERR;
        size_t n = strlen(err);
        if (n > CH_PAYLOAD_MAX) n = CH_PAYLOAD_MAX;
        memcpy(resp->payload, err, n);
        resp->len = (uint8_t)n;
    }
}

/* A running user callback may service transport, but never another callback.
   Keep the last completed request/response untouched for duplicate suppression. */
void chaino_slave_poll_busy(void) {
    uint8_t raw[CH_FRAME_SIZE];
    ch_Frame req;
    if (!rp_hal_i2c_slave_poll_rx(raw) || chaino_frame_decode(raw, &req) != 0) return;
    uint8_t status = CH_ST_BUSY;
    if (req.op == CH_OP_HEARTBEAT) {
        uint64_t now = rp_hal_millis();
        if (g_lease_deadline > now && req.session_id == g_slave_active_session) {
            g_lease_deadline = now + CH_LEASE_MS;
            status = CH_ST_OK;
        } else status = CH_ST_SESSION_EXPIRED;
    }
    slave_publish_simple(req.op, status, req.session_id, req.seq, NULL);
}

void chaino_slave_poll(void) {
    if (g_lease_deadline && rp_hal_millis() >= g_lease_deadline) {
        chaino_slave_reset_session();
        chaino_oled_flush(rp_hal_micros());
        slave_publish_simple(0u, CH_ST_NO_REQ, 0u, 0u, NULL);
    }
    uint8_t raw[CH_FRAME_SIZE];
    if (!rp_hal_i2c_slave_poll_rx(raw)) return;

    ch_Frame req;
    if (chaino_frame_decode(raw, &req) != 0) {
        slave_publish_simple(0u, CH_ST_BAD_FRAME, 0u, 0u, NULL);
        return;
    }

    /* BUG-13: Check active session validity for device ops BEFORE consulting dedup cache,
       so an expired/ended session can never replay a stale cached response. */
    if (req.op >= 0x10u && req.op != CH_OP_MODULE_API &&
        (req.session_id == 0u || req.session_id != g_slave_active_session)) {
        slave_publish_simple(req.op, CH_ST_SESSION_EXPIRED, req.session_id, req.seq, NULL);
        return;
    }

    /* A heartbeat never replaces the last device response used for deduplication. */
    if (req.op == CH_OP_HEARTBEAT) {
        int live = g_lease_deadline && req.session_id == g_slave_active_session;
        if (live) g_lease_deadline = rp_hal_millis() + CH_LEASE_MS;
        slave_publish_simple(req.op, live ? CH_ST_OK : CH_ST_SESSION_EXPIRED,
                             req.session_id, req.seq, NULL);
        return;
    }

    /* N2 fix: Session-scoped deduplication applies ONLY when session_id != 0.
       Session-0 system ops (WHO/PING/SESSION_END/USB SET_ADDR) are idempotent and must
       never collide with seq=1 after a master reboot. */
    if (req.session_id != 0u &&
        g_slave_has_last &&
        req.session_id == g_slave_last_session &&
        req.seq == g_slave_last_seq) {
        if (memcmp(raw, g_slave_last_req, CH_FRAME_SIZE) == 0) {
            rp_hal_i2c_slave_set_tx(g_slave_last_resp);
            return;
        }
        slave_publish_simple(req.op, CH_ST_SEQ_CONFLICT, req.session_id, req.seq, NULL);
        return;
    }

    /* Mark BUSY while Core 0 executes device/Flash work */
    slave_publish_simple(req.op, CH_ST_BUSY, req.session_id, req.seq, NULL);

    ch_Frame resp;
    slave_execute_op(&req, &resp);
    if (g_lease_deadline && req.session_id == g_slave_active_session && resp.status == CH_ST_OK)
        g_lease_deadline = rp_hal_millis() + CH_LEASE_MS;

    uint8_t resp_wire[CH_FRAME_SIZE];
    chaino_frame_encode(&resp, resp_wire);

    /* Cache session-scoped requests (session_id != 0) for at-most-once retry replay */
    if (req.session_id != 0u && req.session_id == g_slave_active_session) {
        memcpy(g_slave_last_req, raw, CH_FRAME_SIZE);
        memcpy(g_slave_last_resp, resp_wire, CH_FRAME_SIZE);
        g_slave_last_session = req.session_id;
        g_slave_last_seq = req.seq;
        g_slave_has_last = 1;
    }

    rp_hal_i2c_slave_set_tx(resp_wire);
}
