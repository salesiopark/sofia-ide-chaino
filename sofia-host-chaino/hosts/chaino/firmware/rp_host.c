/* Sofia 'chaino' host module implementation (v5: Chaino base class, Hana subclass,
   Pin, Adc, Pwm, Neopixel, Tone, note(), scan(), I2C v1 remote dispatch).
   - Uses chaino_dev_* for local hardware and chaino_proto_* for remote I2C nodes.
   - Zero global target-node state: factory methods pass self explicitly to device init.
   - rp_host_reset() touches ONLY static tables (100% safe after sf_close()). */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "chaino_dev.h"
#include "chaino_oled_engine.h"
#include "chaino_proto.h"
#include "rp_crc.h"
#include "rp_flash.h"
#include "rp_hal.h"
#include "rp_host.h"
#include "rp_proto.h"

#define RP_SLEEP_MAX_MS      86400000.0
#define CH_MAX_REMOTE_NODES  16u

/* Type-safety magic headers for every host C data block */
#define CH_MAGIC_BOARD       0x43484244u
#define CH_MAGIC_PIN         0x4348504Eu
#define CH_MAGIC_ADC         0x43484144u
#define CH_MAGIC_PWM         0x43485057u
#define CH_MAGIC_NEO         0x43484E45u
#define CH_MAGIC_TONE        0x4348544Eu

enum {
    RP_OBJ_UNINIT = 0,
    RP_OBJ_ACTIVE = 1,
    RP_OBJ_CLOSED = 2
};

enum {
    CH_BOARD_KIND_CHAINO = 0,
    CH_BOARD_KIND_RP2040 = 1,
    CH_BOARD_KIND_HANA   = 2,
    CH_BOARD_KIND_RP2350 = 3,
    CH_BOARD_KIND_OLED   = 4
};

#define CH_CAP_GPIO  0x01u
#define CH_CAP_OLED  0x02u

typedef struct ch_BoardData {
    uint32_t magic;
    uint8_t  state;
    uint8_t  addr;       /* 0 = local board, 0x08..0x77 = remote I2C slave */
    uint8_t  board_kind; /* CH_BOARD_KIND_* */
    uint8_t  caps;       /* CH_CAP_* capability bitmask */
    uint8_t  oled_slot;  /* 0..CH_MAX_OLED_BOARDS-1 for oled.Oled, 0xFF otherwise */
} ch_BoardData;

typedef struct ch_PinData {
    uint32_t magic;
    uint8_t  state;
    uint8_t  addr;
    uint8_t  pin;
    int      self_ref;
    int      cb_ref;
} ch_PinData;

typedef struct ch_AdcData {
    uint32_t magic;
    uint8_t  state;
    uint8_t  addr;
    uint8_t  pin;
    int      self_ref;
} ch_AdcData;

typedef struct ch_PwmData {
    uint32_t magic;
    uint8_t  state;
    uint8_t  addr;
    uint8_t  pin;
    int      self_ref;
} ch_PwmData;

typedef struct ch_NeoData {
    uint32_t magic;
    uint8_t  state;
    uint8_t  addr;
    uint8_t  slot_idx;
    uint8_t  order;
    uint8_t  bpp;
    uint16_t count;
    double   brightness;
    int      self_ref;
    /* Used only for remote Neopixel (1..CH_REMOTE_NEO_MAX LEDs) */
    uint8_t  remote_pixels[CH_REMOTE_NEO_MAX * 4u];
} ch_NeoData;

typedef struct ch_ToneData {
    uint32_t magic;
    uint8_t  state;
    uint8_t  addr;
    uint8_t  pin;
    int      self_ref;
} ch_ToneData;

/* Static per-VM tracking tables (never hold VM object pointers) */
typedef struct ch_RemoteNodeTrack {
    uint8_t  active;
    uint8_t  addr;
    uint16_t open_devs;
    uint32_t session_id; /* independent session ID per remote node */
    uint64_t heartbeat_due;
} ch_RemoteNodeTrack;

static char g_fw_version[24] = "0.6.0";
static ch_RemoteNodeTrack g_remote_nodes[CH_MAX_REMOTE_NODES];
#define RP_MAX_EXIT_HOOKS 32u

typedef struct rp_ExitHook {
    uint32_t id;
    int      ref;
} rp_ExitHook;

static int g_local_pin_cb[RP_MAX_PINS];
static uint8_t g_local_pin_edge[RP_MAX_PINS];
static int g_in_callback = 0;
static rp_ExitHook g_exit_hooks[2 * RP_MAX_EXIT_HOOKS];
static uint32_t g_exit_next_id = 1u;
static int g_in_exit_hooks = 0;

/* Include shared registration tables AFTER forward declarations */
#include "rp_regs.h"

void rp_host_set_fw_version(const char *ver) {
    if (ver && ver[0]) snprintf(g_fw_version, sizeof(g_fw_version), "%s", ver);
}

/* ---------------- Remote session tracker ---------------- */

static int remote_find_idx(uint8_t addr) {
    for (uint32_t i = 0; i < CH_MAX_REMOTE_NODES; i++) {
        if (g_remote_nodes[i].active && g_remote_nodes[i].addr == addr) return (int)i;
    }
    return -1;
}

static int remote_ensure_tracked(uint8_t addr) {
    int idx = remote_find_idx(addr);
    if (idx >= 0) return idx;
    for (uint32_t i = 0; i < CH_MAX_REMOTE_NODES; i++) {
        if (!g_remote_nodes[i].active) {
            g_remote_nodes[i].active = 1;
            g_remote_nodes[i].addr = addr;
            g_remote_nodes[i].open_devs = 0;
            g_remote_nodes[i].session_id = 0u;
            g_remote_nodes[i].heartbeat_due = 0;
            return (int)i;
        }
    }
    return -1;
}

static uint32_t remote_session_id(uint8_t addr) {
    int idx = remote_find_idx(addr);
    return (idx >= 0) ? g_remote_nodes[idx].session_id : 0u;
}

static void remote_dev_inc(uint8_t addr) {
    if (addr == 0) return;
    int idx = remote_find_idx(addr);
    if (idx >= 0) g_remote_nodes[idx].open_devs++;
}

static void remote_dev_dec(uint8_t addr) {
    if (addr == 0) return;
    int idx = remote_find_idx(addr);
    if (idx >= 0 && g_remote_nodes[idx].open_devs > 0) g_remote_nodes[idx].open_devs--;
}

static uint16_t remote_dev_count(uint8_t addr) {
    int idx = remote_find_idx(addr);
    return (idx >= 0) ? g_remote_nodes[idx].open_devs : 0u;
}

/* ---------------- Common helpers ---------------- */

static ch_BoardData *extract_board_arg(sf_Call *c, int arg_idx, const char *cls_name) {
    sf_Value v = sf_arg(c, arg_idx);
    void *raw = sf_objdata(v);
    if (!raw) {
        sf_argerror(c, arg_idx, "must be an Rp2040/Hana/Rp2350 board instance (use board.%s(...))", cls_name);
    }
    uint32_t magic = 0;
    memcpy(&magic, raw, sizeof(magic));
    if (magic != CH_MAGIC_BOARD) {
        sf_argerror(c, arg_idx, "must be an Rp2040/Hana/Rp2350 board instance (use board.%s(...))", cls_name);
    }
    ch_BoardData *b = (ch_BoardData *)raw;
    if (b->state != RP_OBJ_ACTIVE) {
        sf_error(c, "Chaino board is closed");
    }
    if ((b->caps & CH_CAP_GPIO) == 0u) {
        sf_argerror(c, arg_idx, "board does not support GPIO/%s (use rpp.Rp2040, hana.Hana, or rpp.Rp2350)", cls_name);
    }
    return b;
}

static ch_BoardData *require_board(sf_Call *c) {
    ch_BoardData *b = (ch_BoardData *)sf_data(c);
    if (!b || b->magic != CH_MAGIC_BOARD || b->state != RP_OBJ_ACTIVE) {
        sf_error(c, "Chaino board is closed");
    }
    return b;
}

static int check_i2c_addr(sf_Call *c, int arg_idx, int64_t addr, int allow_zero) {
    if (allow_zero && addr == 0) return 0;
    if (addr < CH_I2C_ADDR_MIN || addr > CH_I2C_ADDR_MAX) {
        sf_argerror(c, arg_idx, "I2C address must be 0x%02X..0x%02X (got %lld)",
                    CH_I2C_ADDR_MIN, CH_I2C_ADDR_MAX, (long long)addr);
    }
    return (int)addr;
}

static const char *pin_mode_name(uint8_t m) {
    switch (m) {
        case RP_PIN_OUT:          return "output";
        case RP_PIN_IN_PULL_UP:   return "input_pull_up";
        case RP_PIN_IN_PULL_DOWN: return "input_pull_down";
        default:                  return "input";
    }
}

static uint8_t check_neo_order(sf_Call *c, int arg_idx, int64_t ord) {
    if (ord != RP_NEO_GRB && ord != RP_NEO_RGB && ord != RP_NEO_GRBW && ord != RP_NEO_RGBW) {
        sf_argerror(c, arg_idx, "must be rpp.GRB, RGB, GRBW, or RGBW");
    }
    return (uint8_t)ord;
}

static uint8_t check_u8_channel(sf_Call *c, int arg_idx, int64_t v) {
    if (v < 0 || v > 255) {
        sf_argerror(c, arg_idx, "must be from 0 to 255");
    }
    return (uint8_t)v;
}

static double check_unit_ratio(sf_Call *c, int arg_idx, double r) {
    if (isnan(r) || isinf(r) || r < 0.0 || r > 1.0) {
        sf_argerror(c, arg_idx, "must be from 0 to 1");
    }
    return r;
}

static void remote_note_rpc(uint8_t addr, int rc, uint64_t t0) {
    int idx = remote_find_idx(addr);
    if (idx < 0) return;
    ch_RemoteNodeTrack *n = &g_remote_nodes[idx];
    if (rc == CH_RPC_ERR_SESSION_EXPIRED) {
        n->heartbeat_due = 0;
    } else if (rc == CH_RPC_OK && n->heartbeat_due != 0) {
        n->heartbeat_due = t0 + CH_HEARTBEAT_MS;
    }
}

static int remote_rpc(uint8_t addr, uint8_t op,
                      const uint8_t *req_p, uint8_t req_len,
                      ch_Frame *out_resp, uint32_t timeout_ms,
                      char *err_buf, size_t err_cap) {
    uint64_t t0 = rp_hal_millis();
    int rc = chaino_master_rpc(addr, op, remote_session_id(addr), req_p, req_len,
                               out_resp, timeout_ms, err_buf, err_cap);
    remote_note_rpc(addr, rc, t0);
    return rc;
}

static void rpc_or_error(sf_Call *c, uint8_t addr, uint8_t op,
                         const uint8_t *req_p, uint8_t req_len,
                         ch_Frame *out_resp, uint32_t timeout_ms) {
    char err[128];
    if (remote_rpc(addr, op, req_p, req_len, out_resp, timeout_ms,
                   err, sizeof(err)) != 0) {
        sf_error(c, "%s", err);
    }
}

/* Forward factory call: hana.<Class>(args...) -> chaino.<Class>(hana, args...) */
static void hana_factory_call(sf_Call *c, const char *host_cls_name) {
    (void)require_board(c);
    sf_State *S = sf_state(c);
    int nargs = sf_nargs(c);
    int base = sf_gettop(S);

    if (sf_pushhost(S, host_cls_name) != SF_OK) {
        sf_settop(S, base);
        sf_error(c, "internal error: host class '%s' not found", host_cls_name);
    }
    if (sf_push(S, sf_self(c)) != SF_OK) {
        sf_settop(S, base);
        sf_error(c, "out of memory");
    }
    for (int i = 0; i < nargs; i++) {
        if (sf_push(S, sf_arg(c, i)) != SF_OK) {
            sf_settop(S, base);
            sf_error(c, "out of memory");
        }
    }
    int rc = sf_pcall(S, 1 + nargs);
    if (rc != SF_OK) {
        sf_settop(S, base);
        sf_errorpass(c);
    }
    sf_Value obj = sf_at(S, -1);
    sf_ret(c, obj);
    sf_settop(S, base);
}

/* ---------------- Local Pin IRQ dispatch ---------------- */

/* Core 0 only. Never perform an I2C transaction from an interrupt or Core 1. */
static uint64_t next_heartbeat_check;
static unsigned g_hb_cursor;

static void rp_host_keepalive_step(int max_nodes) {
    if (g_in_exit_hooks || rp_hal_stop_requested() || max_nodes <= 0) return;
    uint64_t now = rp_hal_millis();
    if (now < next_heartbeat_check) return;
    next_heartbeat_check = now + 10u;
    if (rp_is_slave()) {
        chaino_slave_poll_busy();
        return;
    }
    int sent = 0;
    for (unsigned step = 0; step < CH_MAX_REMOTE_NODES && sent < max_nodes; ++step) {
        unsigned idx = (g_hb_cursor + step) % CH_MAX_REMOTE_NODES;
        ch_RemoteNodeTrack *n = &g_remote_nodes[idx];
        if (!n->active || !n->heartbeat_due) continue;
        uint64_t t0 = rp_hal_millis();
        if (t0 < n->heartbeat_due) continue;
        char err[64];
        int rc = chaino_master_rpc(n->addr, CH_OP_HEARTBEAT, n->session_id,
                                   NULL, 0, NULL, 20u, err, sizeof err);
        n->heartbeat_due = rc == CH_RPC_ERR_SESSION_EXPIRED ? 0 : t0 + CH_HEARTBEAT_MS;
        g_hb_cursor = (idx + 1u) % CH_MAX_REMOTE_NODES;
        ++sent;
        if (rc == CH_RPC_ERR_STOPPED) break;
    }
}

void rp_host_keepalive(void) {
    rp_host_keepalive_step((int)CH_MAX_REMOTE_NODES);
}

void rp_host_keepalive_one(void) {
    rp_host_keepalive_step(1);
}

static int dispatch_pin_events(sf_State *S, sf_Call *c, unsigned limit) {
    rp_PinEvent ev;
    if (g_in_exit_hooks || g_in_callback) return 0;
    while (limit-- && rp_hal_pin_event_pop(&ev)) {
        if (rp_hal_stop_requested()) return 0;
        if (ev.pin >= RP_MAX_PINS) continue;
        if (chaino_dev_pin_owner_kind(ev.pin) != RP_OWN_PIN) continue;
        if (ev.gen != chaino_dev_pin_gen(ev.pin)) continue;
        int cb_ref = g_local_pin_cb[ev.pin];
        if (cb_ref == 0) continue;
        if ((ev.events & g_local_pin_edge[ev.pin]) == 0u) continue;

        sf_Value cb = sf_getref(S, cb_ref);
        if (sf_type(cb) != SF_TYPE_FUNC) continue;

        /* Invariant: callers run inside a VM protection point (SF_LOOP_SERVICE or a
           host function), so stack-growth OOM inside sf_push longjmps out directly;
           the return check below is defensive only. */
        int base = sf_gettop(S);
        if (sf_push(S, cb) != SF_OK || sf_pushbool(S, ev.level != 0) != SF_OK) {
            sf_settop(S, base);
            if (!c) return -1;
            sf_errorpass(c);
        }
        g_in_callback++;
        int rc = sf_pcall(S, 1);
        g_in_callback--;
        if (rc != SF_OK) {
            sf_settop(S, base);
            if (!c) return -1; /* VM propagates the protected callback error (including OOM) */
            sf_errorpass(c);   /* preserve S->error intact (OOM identity and original line) */
        }
        sf_settop(S, base);
    }
    return 0;
}

int rp_vm_loop_service(sf_State *S) {
    static uint64_t next_us;
    if (rp_hal_stop_requested()) { sf_request_stop(S); return 0; }
    if (g_in_exit_hooks) return 0;
    uint64_t now = rp_hal_micros();
    if (now < next_us) return 0;
    next_us = now + 1000u;
    rp_host_keepalive();
    rp_runtime_sample(S);
    chaino_oled_service(now);
    return dispatch_pin_events(S, NULL, 4);
}

/* ---------------- Module-level utilities ---------------- */

static void rp_fn_sleep(sf_Call *c) {
    if (g_in_callback > 0) {
        sf_error(c, "sleep cannot be called inside a Pin.onChange callback");
    }
    double ms = sf_num(c, 0);
    if (isnan(ms) || isinf(ms) || ms < 0.0 || ms > RP_SLEEP_MAX_MS) {
        sf_argerror(c, 0, "must be from 0 to %g", RP_SLEEP_MAX_MS);
    }
    uint64_t start_us = rp_hal_micros();
    uint64_t dur_us = (uint64_t)llround(ms * 1000.0);
    while (1) {
        dispatch_pin_events(sf_state(c), c, 64);
        rp_host_keepalive();
        if (!g_in_exit_hooks) rp_runtime_sample(sf_state(c));
        chaino_oled_service(rp_hal_micros());
        if (rp_hal_stop_requested()) {
            sf_request_stop(sf_state(c));
            return;
        }
        uint64_t elapsed_us = rp_hal_micros() - start_us;
        if (elapsed_us >= dur_us) break;
        uint64_t rem_us = dur_us - elapsed_us;
        rp_hal_sleep_us_step(rem_us > 5000u ? 5000u : (uint32_t)rem_us);
    }
}

static void rp_fn_poll(sf_Call *c) {
    if (g_in_callback > 0) {
        sf_error(c, "poll cannot be called inside a Pin.onChange callback");
    }
    dispatch_pin_events(sf_state(c), c, 64);
    rp_host_keepalive();
    if (!g_in_exit_hooks) rp_runtime_sample(sf_state(c));
    chaino_oled_service(rp_hal_micros());
    if (rp_hal_stop_requested()) {
        sf_request_stop(sf_state(c));
    }
}

static void rp_fn_millis(sf_Call *c) {
    sf_retnum(c, (double)rp_hal_micros() / 1000.0);
}

static void rp_fn_memused(sf_Call *c) {
    sf_retnum(c, (double)sf_memused(sf_state(c)));
}

static void register_exit(sf_Call *c, int device) {
    rp_ExitHook *hooks = g_exit_hooks + (device ? RP_MAX_EXIT_HOOKS : 0);
    sf_State *S = sf_state(c);
    sf_Value arg = sf_arg(c, 0);
    int ty = sf_type(arg);
    if (ty == SF_TYPE_FUNC) {
        if (g_in_exit_hooks > 0) {
            sf_error(c, "onExit cannot register new hooks while exiting");
        }
        for (uint32_t i = 0; i < RP_MAX_EXIT_HOOKS; i++) {
            if (hooks[i].ref == 0) {
                int r = sf_ref(S, arg);
                if (r == 0) sf_error(c, "out of memory");
                uint32_t id = g_exit_next_id++;
                if (id == 0u) id = g_exit_next_id++;
                hooks[i].id = id;
                hooks[i].ref = r;
                sf_retnum(c, (double)id);
                return;
            }
        }
        sf_error(c, "too many %s hooks (max %u)", device ? "onDeviceExit" : "onExit", (unsigned)RP_MAX_EXIT_HOOKS);
    } else if (ty == SF_TYPE_NUM) {
        double d = sf_tonumber(arg);
        if (isnan(d) || isinf(d) || floor(d) != d || d < 1.0 || d > 4294967295.0) {
            sf_argerror(c, 0, "invalid onExit handle id");
        }
        uint32_t id = (uint32_t)d;
        for (uint32_t i = 0; i < RP_MAX_EXIT_HOOKS; i++) {
            if (hooks[i].ref != 0 && hooks[i].id == id) {
                int r = hooks[i].ref;
                hooks[i].ref = 0;
                hooks[i].id = 0;
                sf_unref(S, r);
                break;
            }
        }
        return;
    } else if (ty == SF_TYPE_NIL) {
        return;
    } else {
        sf_argerror(c, 0, "must be a function (to register) or handle id (to unregister)");
    }
}

static void rp_fn_onexit(sf_Call *c) { register_exit(c, 0); }
static void rp_fn_deviceexit(sf_Call *c) { register_exit(c, 1); }

static unsigned run_exit_queue(sf_State *S, rp_ExitHook *hooks, unsigned budget,
                               unsigned *skipped, unsigned *timeouts) {
    unsigned failed = 0;
    unsigned used = 0;
    for (unsigned i = 0; i < RP_MAX_EXIT_HOOKS; ++i) used += hooks[i].ref != 0;
    if (!used) return 0;
    rp_hal_begin_exit_hooks(S, budget);
    for (;;) {
        rp_ExitHook *last = NULL;
        for (unsigned i = 0; i < RP_MAX_EXIT_HOOKS; ++i) {
            if (hooks[i].ref && (!last || (int32_t)(hooks[i].id - last->id) > 0))
                last = &hooks[i];
        }
        if (!last) break;
        int ref = last->ref;
        *last = (rp_ExitHook){0};
        if (rp_hal_stop_requested()) {
            ++*skipped;
        } else {
            int base = sf_gettop(S);
            if (sf_push(S, sf_getref(S, ref)) != SF_OK || sf_pcall(S, 0) != SF_OK)
                ++failed;
            sf_settop(S, base);
        }
        sf_unref(S, ref);
    }
    if (rp_hal_stop_requested()) ++*timeouts;
    rp_hal_end_exit_hooks();
    return failed;
}

unsigned rp_host_run_exit_hooks(sf_State *S, char *warn, size_t cap) {
    unsigned skipped = 0, timeouts = 0;
    g_in_exit_hooks = 1;
    g_in_callback = 0; /* fatal STOP may have unwound a Pin callback */
    unsigned user = run_exit_queue(S, g_exit_hooks, 150u, &skipped, &timeouts);
    unsigned device = run_exit_queue(S, g_exit_hooks + RP_MAX_EXIT_HOOKS, 150u, &skipped, &timeouts);
    g_in_exit_hooks = 0;
    if (user || device || timeouts || skipped)
        snprintf(warn, cap, "onExit failed=%u, device failed=%u, timeouts=%u, skipped=%u",
                 user, device, timeouts, skipped);
    return user + device + timeouts + skipped;
}

/* Parse musical note name ('C4', 'C#4', 'Db4', '도', '도#', '라4', '시b3') -> Hz */
static int parse_note_hz(const char *s, size_t len, double *out_hz) {
    if (!s || len == 0) return -1;
    int semi = -1;
    size_t pos = 0;
    int octave_optional = 0;

    /* English uppercase C..B */
    if ((unsigned char)s[0] < 0x80u) {
        switch (s[0]) {
            case 'C': semi = 0;  break;
            case 'D': semi = 2;  break;
            case 'E': semi = 4;  break;
            case 'F': semi = 5;  break;
            case 'G': semi = 7;  break;
            case 'A': semi = 9;  break;
            case 'B': semi = 11; break;
            default: return -1;
        }
        pos = 1;
        octave_optional = 0;
    } else if (len >= 3) {
        /* Korean UTF-8 (3 bytes each): 도 레 미 파 솔 라 시 */
        static const struct { const char utf8[4]; int semi; } kmap[] = {
            { "\xEB\x8F\x84", 0  }, /* 도 */
            { "\xEB\xA0\x88", 2  }, /* 레 */
            { "\xEB\xAF\xB8", 4  }, /* 미 */
            { "\xED\x8C\x8C", 5  }, /* 파 */
            { "\xEC\x86\x94", 7  }, /* 솔 */
            { "\xEB\x9D\xBC", 9  }, /* 라 */
            { "\xEC\x8B\x9C", 11 }  /* 시 */
        };
        for (size_t i = 0; i < sizeof(kmap) / sizeof(kmap[0]); i++) {
            if (memcmp(s, kmap[i].utf8, 3) == 0) {
                semi = kmap[i].semi;
                pos = 3;
                octave_optional = 1;
                break;
            }
        }
        if (semi < 0) return -1;
    } else {
        return -1;
    }

    /* Optional accidental: '#' or 'b' */
    if (pos < len && (s[pos] == '#' || s[pos] == 'b')) {
        if (s[pos] == '#') semi += 1;
        else semi -= 1;
        pos++;
    }

    int octave = 4;
    if (pos == len) {
        if (!octave_optional) return -1;
    } else if (pos + 1 == len && s[pos] >= '1' && s[pos] <= '8') {
        octave = s[pos] - '0';
    } else {
        return -1;
    }

    int midi = (octave + 1) * 12 + semi;
    double hz = 440.0 * pow(2.0, ((double)midi - 69.0) / 12.0);
    if (hz < CH_TONE_MIN_HZ || hz > CH_TONE_MAX_HZ) return -1;
    *out_hz = hz;
    return 0;
}

static void rp_fn_note(sf_Call *c) {
    const char *s = sf_str(c, 0);
    size_t len = sf_strlen(c, 0);
    double hz = 0.0;
    if (parse_note_hz(s, len, &hz) != 0) {
        sf_argerror(c, 0,
                    "invalid note '%s' (use 'C4', 'C#4', 'Db4' with octave 1..8, or Korean '도'..'시')",
                    s ? s : "");
    }
    sf_retnum(c, hz);
}

static void rp_fn_scan(sf_Call *c) {
    if (rp_is_slave()) sf_error(c, "scan requires Master mode");
    sf_State *S = sf_state(c);
    uint8_t addrs[CH_I2C_ADDR_COUNT];
    int n = chaino_master_scan_addrs(addrs);

    int base = sf_gettop(S);
    sf_pushlist(S);
    for (int i = 0; i < n; i++) {
        sf_pushnum(S, (double)addrs[i]);
        sf_append(S);
    }
    sf_ret(c, sf_at(S, -1));
    sf_settop(S, base);
}

/* ---------------- Chaino Base Class & Hana Subclass ---------------- */

static void board_init_impl(sf_Call *c, uint8_t kind, uint8_t caps) {
    ch_BoardData *b = (ch_BoardData *)sf_data(c);
    if (!b) sf_error(c, "internal error: missing Chaino board data");
    if (b->state != RP_OBJ_UNINIT) {
        sf_error(c, "Chaino board is already initialized");
    }

    uint8_t addr = 0;
    if (sf_nargs(c) >= 1 && !sf_isnil(c, 0)) {
        addr = (uint8_t)check_i2c_addr(c, 0, sf_int(c, 0), 1);
    }

    if (kind == CH_BOARD_KIND_RP2350) {
#if !defined(CH_MCU_RP2350)
        if (addr == 0) {
            sf_error(c, "RP2350 local hardware is not supported on this RP2040 firmware (use rpp.Rp2040() or hana.Hana())");
        }
#endif
    }

    if (addr != 0) {
        if (rp_is_slave()) sf_error(c, "remote devices require Master mode");
        int existing = remote_find_idx(addr);
        if (existing < 0) {
            unsigned i = 0;
            while (i < CH_MAX_REMOTE_NODES && g_remote_nodes[i].active) ++i;
            if (i == CH_MAX_REMOTE_NODES)
                sf_error(c, "too many remote Chaino nodes open (max %u)", CH_MAX_REMOTE_NODES);
        }
        ch_Frame resp;
        char err[128];
        uint64_t t0 = rp_hal_millis();
        uint32_t node_sess = (existing >= 0) ? g_remote_nodes[existing].session_id
                                             : chaino_master_new_session();
        int rpc_rc = (existing >= 0)
                         ? remote_rpc(addr, CH_OP_PING, NULL, 0, &resp, 0u, err, sizeof(err))
                         : chaino_master_rpc(addr, CH_OP_SESSION_BEGIN, node_sess,
                                             NULL, 0, &resp, 0u, err, sizeof(err));
        if (rpc_rc != 0) {
            /* If node absent, scan bus to give a helpful hint (BUG-03: bounded by stored count) */
            ch_ScanNode found[8];
            int total = 0;
            int nf = chaino_master_scan(found, 8, &total);
            if (nf > 0) {
                char hint[128];
                size_t p = 0;
                for (int i = 0; i < nf && p + 8 < sizeof(hint); i++) {
                    p += (size_t)snprintf(hint + p, sizeof(hint) - p, "%s0x%02X",
                                          i ? ", " : "", found[i].addr);
                }
                if (total > nf && p + 20 < sizeof(hint)) {
                    snprintf(hint + p, sizeof(hint) - p, ", ... (+%d more)", total - nf);
                }
                sf_error(c, "%s (found: %s)", err, hint);
            } else {
                sf_error(c, "%s (found: none)", err);
            }
        }
        /* Duplicate address check: SESSION_BEGIN returns CH_WHO_NAME which is identical on two
           same-model boards at 0x40; PING returns unique 16B board ID so wired-AND triggers CRC error. */
        if (existing < 0) {
            ch_Frame ping_resp;
            char perr[128];
            int prc = chaino_master_rpc(addr, CH_OP_PING, node_sess, NULL, 0,
                                        &ping_resp, 0u, perr, sizeof(perr));
            if (prc != 0) {
                char cerr[64];
                (void)chaino_master_rpc_cleanup(addr, CH_OP_SESSION_END, node_sess,
                                                NULL, 0, 20u, cerr, sizeof(cerr));
                sf_error(c, "node 0x%02X: duplicate I2C address or bus noise (%s)", addr, perr);
            }
        }
        int tracked = remote_ensure_tracked(addr);
        if (tracked < 0) {
            sf_error(c, "too many remote Chaino nodes open (max %u)", CH_MAX_REMOTE_NODES);
        }
        if (existing < 0) {
            g_remote_nodes[tracked].session_id = node_sess;
            if (resp.flags & CH_FLAG_LEASE)
                g_remote_nodes[tracked].heartbeat_due = t0 + CH_HEARTBEAT_MS;
        }
    }

    b->magic = CH_MAGIC_BOARD;
    b->addr = addr;
    b->board_kind = kind;
    b->caps = caps;
    b->oled_slot = 0xFFu;
    b->state = RP_OBJ_ACTIVE;
}

static void ch_board_init(sf_Call *c) {
    board_init_impl(c, CH_BOARD_KIND_CHAINO, 0u);
}

static void ch_rp2040_init(sf_Call *c) {
    board_init_impl(c, CH_BOARD_KIND_RP2040, CH_CAP_GPIO);
}

static void ch_rp2350_init(sf_Call *c) {
    board_init_impl(c, CH_BOARD_KIND_RP2350, CH_CAP_GPIO);
}

static void ch_hana_init(sf_Call *c) {
    board_init_impl(c, CH_BOARD_KIND_HANA, CH_CAP_GPIO);
}

static void ch_board_getaddr(sf_Call *c) {
    ch_BoardData *b = require_board(c);
    sf_retnum(c, (double)b->addr);
}

static void ch_board_islocal(sf_Call *c) {
    ch_BoardData *b = require_board(c);
    sf_retbool(c, b->addr == 0);
}

static void ch_board_who(sf_Call *c) {
    ch_BoardData *b = require_board(c);
    if (b->addr == 0) {
        sf_retstr(c, CH_WHO_NAME);
        return;
    }
    ch_Frame resp;
    rpc_or_error(c, b->addr, CH_OP_WHO, NULL, 0, &resp, 0u);
    sf_retlstr(c, (const char *)resp.payload, resp.len);
}

static void ch_board_getversion(sf_Call *c) {
    ch_BoardData *b = require_board(c);
    if (b->addr == 0) {
        sf_retstr(c, g_fw_version);
        return;
    }
    ch_Frame resp;
    rpc_or_error(c, b->addr, CH_OP_VERSION, NULL, 0, &resp, 0u);
    sf_retlstr(c, (const char *)resp.payload, resp.len);
}

static void ch_board_ping(sf_Call *c) {
    ch_BoardData *b = require_board(c);
    if (b->addr == 0) {
        sf_retbool(c, 1);
        return;
    }
    ch_Frame resp;
    char err[64];
    int ok = (remote_rpc(b->addr, CH_OP_PING, NULL, 0, &resp, 0u,
                         err, sizeof(err)) == 0);
    sf_retbool(c, ok);
}

static void ch_board_tempc(sf_Call *c) {
    ch_BoardData *b = require_board(c);
    if (b->addr == 0) {
        sf_retnum(c, rp_hal_temp_c());
        return;
    }
    ch_Frame resp;
    rpc_or_error(c, b->addr, CH_OP_TEMP_C, NULL, 0, &resp, 0u);
    if (resp.len < 8) sf_error(c, "node 0x%02X: invalid tempC response", b->addr);
    sf_retnum(c, chaino_get_f64(resp.payload));
}

static void ch_board_setaddr(sf_Call *c) {
    ch_BoardData *b = require_board(c);
    uint8_t new_addr = (uint8_t)check_i2c_addr(c, 0, sf_int(c, 0), 0);
    if (b->addr == 0) {
        if (rp_cfg_save_addr(new_addr) != 0) {
            sf_error(c, "failed to save I2C address to Flash config");
        }
        return;
    }
    if (remote_dev_count(b->addr) > 0) {
        sf_error(c, "cannot call setAddr while devices are open on node 0x%02X", b->addr);
    }
    uint8_t payload[1] = { new_addr };
    ch_Frame resp;
    rpc_or_error(c, b->addr, CH_OP_SET_ADDR, payload, 1, &resp, 500u);
}

static void ch_board_close(sf_Call *c) {
    ch_BoardData *b = (ch_BoardData *)sf_data(c);
    if (!b || b->magic != CH_MAGIC_BOARD || b->state != RP_OBJ_ACTIVE) return;
    b->state = RP_OBJ_CLOSED;
}

static void ch_board_free(sf_State *S, void *data) {
    (void)S;
    ch_BoardData *b = (ch_BoardData *)data;
    if (b && b->magic == CH_MAGIC_BOARD) b->state = RP_OBJ_CLOSED;
}

/* RPP / Hana device factory methods */
static void ch_rpp_pin(sf_Call *c)      { hana_factory_call(c, "rpp.Pin"); }
static void ch_rpp_adc(sf_Call *c)      { hana_factory_call(c, "rpp.Adc"); }
static void ch_rpp_pwm(sf_Call *c)      { hana_factory_call(c, "rpp.Pwm"); }
static void ch_rpp_neopixel(sf_Call *c) { hana_factory_call(c, "rpp.Neopixel"); }
static void ch_rpp_tone(sf_Call *c)     { hana_factory_call(c, "rpp.Tone"); }

/* Remote close helper (BUG-06): returns 1 if safe to mark closed, 0 if stopped, or raises sf_error */
static int remote_close_or_error(sf_Call *c, const char *cls_name,
                                 uint8_t addr, uint8_t op, uint8_t id_byte) {
    uint8_t pl[1] = { id_byte };
    char err[128];
    int rc = remote_rpc(addr, op, pl, 1, NULL, 0u, err, sizeof(err));
    if (rc == CH_RPC_OK || rc == CH_RPC_ERR_SESSION_EXPIRED) {
        return 1; /* closed remotely (or slave already rebooted so resource is gone) */
    }
    if (rc == CH_RPC_ERR_STOPPED) {
        return 0; /* keep open; rp_host_reset_ex() will send SESSION_END */
    }
    sf_error(c, "failed to close remote %s: %s (retry close())", cls_name, err);
}

/* ---------------- Pin Class ---------------- */

static ch_PinData *require_pin(sf_Call *c) {
    ch_PinData *p = (ch_PinData *)sf_data(c);
    if (!p || p->magic != CH_MAGIC_PIN || p->state != RP_OBJ_ACTIVE) {
        sf_error(c, "Pin is closed");
    }
    return p;
}

static void pin_release(sf_Call *c, ch_PinData *p) {
    if (!p || p->state != RP_OBJ_ACTIVE) return;
    sf_State *S = sf_state(c);
    if (p->addr == 0) {
        p->state = RP_OBJ_CLOSED;
        if (p->pin < RP_MAX_PINS) {
            g_local_pin_cb[p->pin] = 0;
            g_local_pin_edge[p->pin] = 0;
        }
        chaino_dev_pin_close(p->pin);
    } else {
        if (!remote_close_or_error(c, "Pin", p->addr, CH_OP_PIN_CLOSE, p->pin)) return;
        p->state = RP_OBJ_CLOSED;
        remote_dev_dec(p->addr);
    }
    if (p->cb_ref != 0) {
        int r = p->cb_ref;
        p->cb_ref = 0;
        sf_unref(S, r);
    }
    if (p->self_ref != 0) {
        int r = p->self_ref;
        p->self_ref = 0;
        sf_unref(S, r);
    }
}

static void rp_pin_open_common(sf_Call *c, uint8_t addr, int pin_idx) {
    ch_PinData *p = (ch_PinData *)sf_data(c);
    if (!p) sf_error(c, "internal error: missing Pin data");
    if (p->state != RP_OBJ_UNINIT) sf_error(c, "Pin is already initialized");

    int64_t pin_i = sf_int(c, pin_idx);
    if (pin_i < 0 || pin_i >= (int64_t)RP_MAX_PINS) {
        sf_error(c, "argument %d of Pin: invalid GPIO pin %lld", pin_idx, (long long)pin_i);
    }
    uint8_t mode = RP_PIN_IN;
    int init_out = 0;

    int self_ref = sf_ref(sf_state(c), sf_self(c));
    if (self_ref == 0) sf_error(c, "out of memory");

    if (addr == 0) {
        char err[128];
        if (chaino_dev_pin_open((uint32_t)pin_i, mode, init_out, err, sizeof(err)) != 0) {
            sf_unref(sf_state(c), self_ref);
            sf_error(c, "%s", err);
        }
        g_local_pin_cb[pin_i] = 0;
        g_local_pin_edge[pin_i] = 0;
    } else {
        uint8_t pl[3] = { (uint8_t)pin_i, mode, (uint8_t)init_out };
        char err[128];
        if (remote_rpc(addr, CH_OP_PIN_OPEN, pl, 3, NULL, 0u, err, sizeof(err)) != 0) {
            sf_unref(sf_state(c), self_ref);
            sf_error(c, "%s", err);
        }
        remote_dev_inc(addr);
    }

    p->magic = CH_MAGIC_PIN;
    p->addr = addr;
    p->pin = (uint8_t)pin_i;
    p->self_ref = self_ref;
    p->cb_ref = 0;
    p->state = RP_OBJ_ACTIVE;
}

static void rp_pin_init(sf_Call *c) {
    ch_PinData *p = (ch_PinData *)sf_data(c);
    if (!p) sf_error(c, "internal error: missing Pin data");
    if (p->state != RP_OBJ_UNINIT) sf_error(c, "Pin is already initialized");
    ch_BoardData *b = extract_board_arg(c, 0, "Pin");
    rp_pin_open_common(c, b->addr, 1);
}

static void rp_pin_init_local(sf_Call *c) {
    rp_pin_open_common(c, 0u, 0);
}

static void rp_pin_read(sf_Call *c) {
    ch_PinData *p = require_pin(c);
    if (p->addr == 0) {
        int val = 0;
        char err[128];
        if (chaino_dev_pin_read(p->pin, &val, err, sizeof(err)) != 0) sf_error(c, "%s", err);
        sf_retbool(c, val != 0);
        return;
    }
    uint8_t pl[1] = { p->pin };
    ch_Frame resp;
    rpc_or_error(c, p->addr, CH_OP_PIN_READ, pl, 1, &resp, 0u);
    sf_retbool(c, resp.len >= 1 && resp.payload[0] != 0);
}

static void rp_pin_write(sf_Call *c) {
    ch_PinData *p = require_pin(c);
    int v = sf_bool(c, 0) ? 1 : 0;
    if (p->addr == 0) {
        char err[128];
        if (chaino_dev_pin_write(p->pin, v, err, sizeof(err)) != 0) sf_error(c, "%s", err);
        return;
    }
    uint8_t pl[2] = { p->pin, (uint8_t)v };
    rpc_or_error(c, p->addr, CH_OP_PIN_WRITE, pl, 2, NULL, 0u);
}

static void rp_pin_toggle(sf_Call *c) {
    ch_PinData *p = require_pin(c);
    if (p->addr == 0) {
        char err[128];
        if (chaino_dev_pin_toggle(p->pin, err, sizeof(err)) != 0) sf_error(c, "%s", err);
        return;
    }
    uint8_t pl[1] = { p->pin };
    rpc_or_error(c, p->addr, CH_OP_PIN_TOGGLE, pl, 1, NULL, 0u);
}

static void rp_pin_apply_mode(sf_Call *c, ch_PinData *p, uint8_t mode, int has_init, int init_out) {
    if (p->addr == 0) {
        char err[128];
        if (chaino_dev_pin_set_mode(p->pin, mode, init_out, has_init,
                                    p->cb_ref != 0, err, sizeof(err)) != 0) {
            sf_error(c, "%s", err);
        }
    } else {
        uint8_t pl[4] = { p->pin, mode, (uint8_t)has_init, (uint8_t)init_out };
        rpc_or_error(c, p->addr, CH_OP_PIN_SET_MODE, pl, 4, NULL, 0u);
    }
    sf_ret(c, sf_self(c));
}

static void rp_pin_setoutput(sf_Call *c) {
    ch_PinData *p = require_pin(c);
    int has_init = 0;
    int init_out = 0;
    if (sf_nargs(c) >= 1 && !sf_isnil(c, 0)) {
        has_init = 1;
        init_out = sf_bool(c, 0) ? 1 : 0;
    }
    rp_pin_apply_mode(c, p, RP_PIN_OUT, has_init, init_out);
}

static void rp_pin_setinput(sf_Call *c) {
    ch_PinData *p = require_pin(c);
    uint8_t mode = RP_PIN_IN;
    if (sf_nargs(c) >= 1 && !sf_isnil(c, 0)) {
        int64_t pull = sf_int(c, 0);
        if (pull != RP_PIN_IN_PULL_UP && pull != RP_PIN_IN_PULL_DOWN) {
            sf_argerror(c, 0, "must be PULL_UP, PULL_DOWN, or nil");
        }
        mode = (uint8_t)pull;
    }
    rp_pin_apply_mode(c, p, mode, 0, 0);
}

static void rp_pin_getmode(sf_Call *c) {
    ch_PinData *p = require_pin(c);
    uint8_t mode = RP_PIN_IN;
    if (p->addr == 0) {
        char err[128];
        if (chaino_dev_pin_get_mode(p->pin, &mode, err, sizeof(err)) != 0) sf_error(c, "%s", err);
    } else {
        uint8_t pl[1] = { p->pin };
        ch_Frame resp;
        rpc_or_error(c, p->addr, CH_OP_PIN_GET_MODE, pl, 1, &resp, 0u);
        mode = (resp.len >= 1) ? resp.payload[0] : RP_PIN_IN;
    }
    sf_retstr(c, pin_mode_name(mode));
}

static void rp_pin_onchange(sf_Call *c) {
    ch_PinData *p = require_pin(c);
    if (p->addr != 0) {
        sf_error(c, "Pin.onChange is only supported on the local board");
    }
    uint8_t cur_mode = 0;
    char err[128];
    if (chaino_dev_pin_get_mode(p->pin, &cur_mode, err, sizeof(err)) != 0) {
        sf_error(c, "%s", err);
    }
    if (sf_nargs(c) == 0 || sf_isnil(c, 0)) {
        rp_hal_gpio_irq_enable(p->pin, 0u);
        chaino_dev_pin_bump_gen(p->pin);
        g_local_pin_cb[p->pin] = 0;
        g_local_pin_edge[p->pin] = 0;
        if (p->cb_ref != 0) {
            int old = p->cb_ref;
            p->cb_ref = 0;
            sf_unref(sf_state(c), old);
        }
        sf_ret(c, sf_self(c));
        return;
    }
    if (cur_mode == RP_PIN_OUT) {
        sf_error(c, "Pin.onChange cannot be attached to an output pin (GP%u)", p->pin);
    }
    uint32_t edge_mask = RP_EDGE_BOTH;
    if (sf_nargs(c) >= 2 && !sf_isnil(c, 1)) {
        int64_t ev = sf_int(c, 1);
        if (ev != (int64_t)RP_EDGE_RISE && ev != (int64_t)RP_EDGE_FALL && ev != (int64_t)RP_EDGE_BOTH) {
            sf_argerror(c, 1, "edge must be RISING, FALLING, or RISING + FALLING");
        }
        edge_mask = (uint32_t)ev;
    }
    int new_ref = sf_ref(sf_state(c), sf_arg(c, 0));
    if (new_ref == 0) sf_error(c, "out of memory");
    chaino_dev_pin_bump_gen(p->pin);
    if (rp_hal_gpio_irq_enable(p->pin, edge_mask) != 0) {
        sf_unref(sf_state(c), new_ref);
        sf_error(c, "failed to enable GPIO IRQ on GP%u", p->pin);
    }
    int old = p->cb_ref;
    p->cb_ref = new_ref;
    g_local_pin_cb[p->pin] = new_ref;
    g_local_pin_edge[p->pin] = (uint8_t)edge_mask;
    if (old != 0) sf_unref(sf_state(c), old);
    sf_ret(c, sf_self(c));
}

static void rp_pin_close(sf_Call *c) {
    ch_PinData *p = (ch_PinData *)sf_data(c);
    if (!p || p->magic != CH_MAGIC_PIN) return;
    pin_release(c, p);
}

static void rp_pin_free(sf_State *S, void *data) {
    ch_PinData *p = (ch_PinData *)data;
    if (!p || p->magic != CH_MAGIC_PIN) return;
    /* In datafree only sf_unref is allowed; hardware cleanup is handled by close()/rp_host_reset() */
    if (p->cb_ref != 0) { int r = p->cb_ref; p->cb_ref = 0; sf_unref(S, r); }
    if (p->self_ref != 0) { int r = p->self_ref; p->self_ref = 0; sf_unref(S, r); }
    p->state = RP_OBJ_CLOSED;
}

/* ---------------- Adc Class ---------------- */

static ch_AdcData *require_adc(sf_Call *c) {
    ch_AdcData *a = (ch_AdcData *)sf_data(c);
    if (!a || a->magic != CH_MAGIC_ADC || a->state != RP_OBJ_ACTIVE) {
        sf_error(c, "Adc is closed");
    }
    return a;
}

static void adc_release(sf_Call *c, ch_AdcData *a) {
    if (!a || a->state != RP_OBJ_ACTIVE) return;
    sf_State *S = sf_state(c);
    if (a->addr == 0) {
        a->state = RP_OBJ_CLOSED;
        chaino_dev_adc_close(a->pin);
    } else {
        if (!remote_close_or_error(c, "Adc", a->addr, CH_OP_ADC_CLOSE, a->pin)) return;
        a->state = RP_OBJ_CLOSED;
        remote_dev_dec(a->addr);
    }
    if (a->self_ref != 0) {
        int r = a->self_ref;
        a->self_ref = 0;
        sf_unref(S, r);
    }
}

static void rp_adc_open_common(sf_Call *c, uint8_t addr, int pin_idx) {
    ch_AdcData *a = (ch_AdcData *)sf_data(c);
    if (!a) sf_error(c, "internal error: missing Adc data");
    if (a->state != RP_OBJ_UNINIT) sf_error(c, "Adc is already initialized");

    int64_t pin_i = sf_int(c, pin_idx);
    if (pin_i < 0 || pin_i >= (int64_t)RP_MAX_PINS) {
        sf_error(c, "argument %d of Adc: invalid ADC pin %lld", pin_idx, (long long)pin_i);
    }

    int self_ref = sf_ref(sf_state(c), sf_self(c));
    if (self_ref == 0) sf_error(c, "out of memory");

    if (addr == 0) {
        char err[128];
        if (chaino_dev_adc_open((uint32_t)pin_i, err, sizeof(err)) != 0) {
            sf_unref(sf_state(c), self_ref);
            sf_error(c, "%s", err);
        }
    } else {
        uint8_t pl[1] = { (uint8_t)pin_i };
        char err[128];
        if (remote_rpc(addr, CH_OP_ADC_OPEN, pl, 1, NULL, 0u, err, sizeof(err)) != 0) {
            sf_unref(sf_state(c), self_ref);
            sf_error(c, "%s", err);
        }
        remote_dev_inc(addr);
    }

    a->magic = CH_MAGIC_ADC;
    a->addr = addr;
    a->pin = (uint8_t)pin_i;
    a->self_ref = self_ref;
    a->state = RP_OBJ_ACTIVE;
}

static void rp_adc_init(sf_Call *c) {
    ch_AdcData *a = (ch_AdcData *)sf_data(c);
    if (!a) sf_error(c, "internal error: missing Adc data");
    if (a->state != RP_OBJ_UNINIT) sf_error(c, "Adc is already initialized");
    ch_BoardData *b = extract_board_arg(c, 0, "Adc");
    rp_adc_open_common(c, b->addr, 1);
}

static void rp_adc_init_local(sf_Call *c) {
    rp_adc_open_common(c, 0u, 0);
}

static void rp_adc_read(sf_Call *c) {
    ch_AdcData *a = require_adc(c);
    if (a->addr == 0) {
        double v = 0.0;
        char err[128];
        if (chaino_dev_adc_read(a->pin, &v, err, sizeof(err)) != 0) sf_error(c, "%s", err);
        sf_retnum(c, v);
        return;
    }
    uint8_t pl[1] = { a->pin };
    ch_Frame resp;
    rpc_or_error(c, a->addr, CH_OP_ADC_READ, pl, 1, &resp, 0u);
    if (resp.len < 8) sf_error(c, "node 0x%02X: invalid ADC response", a->addr);
    sf_retnum(c, chaino_get_f64(resp.payload));
}

static void rp_adc_close(sf_Call *c) {
    ch_AdcData *a = (ch_AdcData *)sf_data(c);
    if (!a || a->magic != CH_MAGIC_ADC) return;
    adc_release(c, a);
}

static void rp_adc_free(sf_State *S, void *data) {
    ch_AdcData *a = (ch_AdcData *)data;
    if (!a || a->magic != CH_MAGIC_ADC) return;
    if (a->self_ref != 0) { int r = a->self_ref; a->self_ref = 0; sf_unref(S, r); }
    a->state = RP_OBJ_CLOSED;
}

/* ---------------- Pwm Class ---------------- */

static ch_PwmData *require_pwm(sf_Call *c) {
    ch_PwmData *p = (ch_PwmData *)sf_data(c);
    if (!p || p->magic != CH_MAGIC_PWM || p->state != RP_OBJ_ACTIVE) {
        sf_error(c, "Pwm is closed");
    }
    return p;
}

static void pwm_release(sf_Call *c, ch_PwmData *p) {
    if (!p || p->state != RP_OBJ_ACTIVE) return;
    sf_State *S = sf_state(c);
    if (p->addr == 0) {
        p->state = RP_OBJ_CLOSED;
        chaino_dev_pwm_close(p->pin);
    } else {
        if (!remote_close_or_error(c, "Pwm", p->addr, CH_OP_PWM_CLOSE, p->pin)) return;
        p->state = RP_OBJ_CLOSED;
        remote_dev_dec(p->addr);
    }
    if (p->self_ref != 0) {
        int r = p->self_ref;
        p->self_ref = 0;
        sf_unref(S, r);
    }
}

static void rp_pwm_open_common(sf_Call *c, uint8_t addr, int pin_idx) {
    ch_PwmData *p = (ch_PwmData *)sf_data(c);
    if (!p) sf_error(c, "internal error: missing Pwm data");
    if (p->state != RP_OBJ_UNINIT) sf_error(c, "Pwm is already initialized");

    int64_t pin_i = sf_int(c, pin_idx);
    if (pin_i < 0 || pin_i >= (int64_t)RP_MAX_PINS) {
        sf_error(c, "argument %d of Pwm: invalid PWM pin %lld", pin_idx, (long long)pin_i);
    }
    double freq = RP_PWM_DEF_FREQ;
    if (sf_nargs(c) >= pin_idx + 2 && !sf_isnil(c, pin_idx + 1)) {
        freq = sf_num(c, pin_idx + 1);
        if (isnan(freq) || isinf(freq) || freq < RP_PWM_MIN_FREQ || freq > RP_PWM_MAX_FREQ) {
            sf_error(c, "argument %d of Pwm: frequency must be from %g to %g Hz", pin_idx + 1, RP_PWM_MIN_FREQ, RP_PWM_MAX_FREQ);
        }
    }

    int self_ref = sf_ref(sf_state(c), sf_self(c));
    if (self_ref == 0) sf_error(c, "out of memory");

    if (addr == 0) {
        char err[128];
        if (chaino_dev_pwm_open((uint32_t)pin_i, freq, err, sizeof(err)) != 0) {
            sf_unref(sf_state(c), self_ref);
            sf_error(c, "%s", err);
        }
    } else {
        uint8_t pl[9];
        pl[0] = (uint8_t)pin_i;
        chaino_put_f64(pl + 1, freq);
        char err[128];
        if (remote_rpc(addr, CH_OP_PWM_OPEN, pl, 9, NULL, 0u, err, sizeof(err)) != 0) {
            sf_unref(sf_state(c), self_ref);
            sf_error(c, "%s", err);
        }
        remote_dev_inc(addr);
    }

    p->magic = CH_MAGIC_PWM;
    p->addr = addr;
    p->pin = (uint8_t)pin_i;
    p->self_ref = self_ref;
    p->state = RP_OBJ_ACTIVE;
}

static void rp_pwm_init(sf_Call *c) {
    ch_PwmData *p = (ch_PwmData *)sf_data(c);
    if (!p) sf_error(c, "internal error: missing Pwm data");
    if (p->state != RP_OBJ_UNINIT) sf_error(c, "Pwm is already initialized");
    ch_BoardData *b = extract_board_arg(c, 0, "Pwm");
    rp_pwm_open_common(c, b->addr, 1);
}

static void rp_pwm_init_local(sf_Call *c) {
    rp_pwm_open_common(c, 0u, 0);
}

static void rp_pwm_setduty(sf_Call *c) {
    ch_PwmData *p = require_pwm(c);
    double r = check_unit_ratio(c, 0, sf_num(c, 0));
    if (p->addr == 0) {
        char err[128];
        if (chaino_dev_pwm_set_duty(p->pin, r, err, sizeof(err)) != 0) sf_error(c, "%s", err);
        return;
    }
    uint8_t pl[9];
    pl[0] = p->pin;
    chaino_put_f64(pl + 1, r);
    rpc_or_error(c, p->addr, CH_OP_PWM_SET_DUTY, pl, 9, NULL, 0u);
}

static void rp_pwm_getduty(sf_Call *c) {
    ch_PwmData *p = require_pwm(c);
    if (p->addr == 0) {
        double r = 0.0;
        char err[128];
        if (chaino_dev_pwm_get_duty(p->pin, &r, err, sizeof(err)) != 0) sf_error(c, "%s", err);
        sf_retnum(c, r);
        return;
    }
    uint8_t pl[1] = { p->pin };
    ch_Frame resp;
    rpc_or_error(c, p->addr, CH_OP_PWM_GET_DUTY, pl, 1, &resp, 0u);
    if (resp.len < 8) sf_error(c, "node 0x%02X: invalid PWM duty response", p->addr);
    sf_retnum(c, chaino_get_f64(resp.payload));
}

static void rp_pwm_setfreq(sf_Call *c) {
    ch_PwmData *p = require_pwm(c);
    double hz = sf_num(c, 0);
    if (isnan(hz) || isinf(hz) || hz < RP_PWM_MIN_FREQ || hz > RP_PWM_MAX_FREQ) {
        sf_argerror(c, 0, "frequency must be from %g to %g Hz", RP_PWM_MIN_FREQ, RP_PWM_MAX_FREQ);
    }
    if (p->addr == 0) {
        char err[128];
        if (chaino_dev_pwm_set_freq(p->pin, hz, err, sizeof(err)) != 0) sf_error(c, "%s", err);
        return;
    }
    uint8_t pl[9];
    pl[0] = p->pin;
    chaino_put_f64(pl + 1, hz);
    rpc_or_error(c, p->addr, CH_OP_PWM_SET_FREQ, pl, 9, NULL, 0u);
}

static void rp_pwm_getfreq(sf_Call *c) {
    ch_PwmData *p = require_pwm(c);
    if (p->addr == 0) {
        double hz = 0.0;
        char err[128];
        if (chaino_dev_pwm_get_freq(p->pin, &hz, err, sizeof(err)) != 0) sf_error(c, "%s", err);
        sf_retnum(c, hz);
        return;
    }
    uint8_t pl[1] = { p->pin };
    ch_Frame resp;
    rpc_or_error(c, p->addr, CH_OP_PWM_GET_FREQ, pl, 1, &resp, 0u);
    if (resp.len < 8) sf_error(c, "node 0x%02X: invalid PWM freq response", p->addr);
    sf_retnum(c, chaino_get_f64(resp.payload));
}

static void rp_pwm_close(sf_Call *c) {
    ch_PwmData *p = (ch_PwmData *)sf_data(c);
    if (!p || p->magic != CH_MAGIC_PWM) return;
    pwm_release(c, p);
}

static void rp_pwm_free(sf_State *S, void *data) {
    ch_PwmData *p = (ch_PwmData *)data;
    if (!p || p->magic != CH_MAGIC_PWM) return;
    if (p->self_ref != 0) { int r = p->self_ref; p->self_ref = 0; sf_unref(S, r); }
    p->state = RP_OBJ_CLOSED;
}

/* ---------------- Neopixel Class ---------------- */

static ch_NeoData *require_neo(sf_Call *c) {
    ch_NeoData *n = (ch_NeoData *)sf_data(c);
    if (!n || n->magic != CH_MAGIC_NEO || n->state != RP_OBJ_ACTIVE) {
        sf_error(c, "Neopixel is closed");
    }
    return n;
}

static void neo_release(sf_Call *c, ch_NeoData *n) {
    if (!n || n->state != RP_OBJ_ACTIVE) return;
    sf_State *S = sf_state(c);
    if (n->addr == 0) {
        n->state = RP_OBJ_CLOSED;
        chaino_dev_neo_close(n->slot_idx);
    } else {
        if (!remote_close_or_error(c, "Neopixel", n->addr, CH_OP_NEO_CLOSE, n->slot_idx)) return;
        n->state = RP_OBJ_CLOSED;
        remote_dev_dec(n->addr);
    }
    if (n->self_ref != 0) {
        int r = n->self_ref;
        n->self_ref = 0;
        sf_unref(S, r);
    }
}

static void rp_neo_open_common(sf_Call *c, uint8_t addr, int pin_idx) {
    ch_NeoData *n = (ch_NeoData *)sf_data(c);
    if (!n) sf_error(c, "internal error: missing Neopixel data");
    if (n->state != RP_OBJ_UNINIT) sf_error(c, "Neopixel is already initialized");

    int64_t pin_i = sf_int(c, pin_idx);
    if (pin_i < 0 || pin_i >= (int64_t)RP_MAX_PINS) {
        sf_error(c, "argument %d of Neopixel: invalid GPIO pin %lld", pin_idx, (long long)pin_i);
    }
    int64_t count_i = sf_int(c, pin_idx + 1);
    int64_t max_cnt = (addr == 0) ? (int64_t)RP_NEO_MAX_LEDS : (int64_t)CH_REMOTE_NEO_MAX;
    if (count_i < 1 || count_i > max_cnt) {
        sf_error(c, "argument %d of Neopixel: LED count must be from 1 to %lld", pin_idx + 1, (long long)max_cnt);
    }
    uint8_t order = RP_NEO_GRB;
    if (sf_nargs(c) >= pin_idx + 3 && !sf_isnil(c, pin_idx + 2)) {
        order = check_neo_order(c, pin_idx + 2, sf_int(c, pin_idx + 2));
    }

    int self_ref = sf_ref(sf_state(c), sf_self(c));
    if (self_ref == 0) sf_error(c, "out of memory");

    uint8_t slot_idx = 0;
    if (addr == 0) {
        char err[128];
        if (chaino_dev_neo_open((uint32_t)pin_i, (uint16_t)count_i, order,
                                &slot_idx, err, sizeof(err)) != 0) {
            sf_unref(sf_state(c), self_ref);
            sf_error(c, "%s", err);
        }
    } else {
        uint8_t pl[4];
        pl[0] = (uint8_t)pin_i;
        rp_put_u16(pl + 1, (uint16_t)count_i);
        pl[3] = order;
        ch_Frame resp;
        char err[128];
        if (remote_rpc(addr, CH_OP_NEO_OPEN, pl, 4, &resp, 0u, err, sizeof(err)) != 0) {
            sf_unref(sf_state(c), self_ref);
            sf_error(c, "%s", err);
        }
        slot_idx = (resp.len >= 1) ? resp.payload[0] : 0u;
        remote_dev_inc(addr);
    }

    n->magic = CH_MAGIC_NEO;
    n->addr = addr;
    n->slot_idx = slot_idx;
    n->order = order;
    n->bpp = (order == RP_NEO_GRBW || order == RP_NEO_RGBW) ? 4u : 3u;
    n->count = (uint16_t)count_i;
    n->brightness = 1.0;
    memset(n->remote_pixels, 0, sizeof(n->remote_pixels));
    n->self_ref = self_ref;
    n->state = RP_OBJ_ACTIVE;
}

static void rp_neo_init(sf_Call *c) {
    ch_NeoData *n = (ch_NeoData *)sf_data(c);
    if (!n) sf_error(c, "internal error: missing Neopixel data");
    if (n->state != RP_OBJ_UNINIT) sf_error(c, "Neopixel is already initialized");
    ch_BoardData *b = extract_board_arg(c, 0, "Neopixel");
    rp_neo_open_common(c, b->addr, 1);
}

static void rp_neo_set(sf_Call *c) {
    ch_NeoData *n = require_neo(c);
    int64_t idx_i = sf_int(c, 0);
    if (idx_i < 0 || idx_i >= (int64_t)n->count) {
        sf_argerror(c, 0, "must be from 0 to %u", (unsigned)(n->count - 1u));
    }
    uint8_t r = check_u8_channel(c, 1, sf_int(c, 1));
    uint8_t g = check_u8_channel(c, 2, sf_int(c, 2));
    uint8_t b = check_u8_channel(c, 3, sf_int(c, 3));
    int has_w = (sf_nargs(c) >= 5 && !sf_isnil(c, 4));
    uint8_t w = has_w ? check_u8_channel(c, 4, sf_int(c, 4)) : 0u;

    if (has_w && n->bpp == 3u) {
        sf_argerror(c, 4, "white channel is only valid for GRBW or RGBW");
    }

    if (n->addr == 0) {
        char err[128];
        if (chaino_dev_neo_set(n->slot_idx, (uint16_t)idx_i, r, g, b, w, has_w,
                               err, sizeof(err)) != 0) {
            sf_error(c, "%s", err);
        }
        return;
    }
    uint8_t *px = &n->remote_pixels[(size_t)idx_i * 4u];
    px[0] = r; px[1] = g; px[2] = b; px[3] = (n->bpp == 4u) ? w : 0u;
}

static void rp_neo_get(sf_Call *c) {
    ch_NeoData *n = require_neo(c);
    int64_t idx_i = sf_int(c, 0);
    if (idx_i < 0 || idx_i >= (int64_t)n->count) {
        sf_argerror(c, 0, "must be from 0 to %u", (unsigned)(n->count - 1u));
    }
    uint8_t rgba[4] = {0, 0, 0, 0};
    uint8_t bpp = n->bpp;
    if (n->addr == 0) {
        char err[128];
        if (chaino_dev_neo_get(n->slot_idx, (uint16_t)idx_i, rgba, &bpp, err, sizeof(err)) != 0) {
            sf_error(c, "%s", err);
        }
    } else {
        memcpy(rgba, &n->remote_pixels[(size_t)idx_i * 4u], 4);
    }

    sf_State *S = sf_state(c);
    int base = sf_gettop(S);
    sf_pushlist(S);
    sf_pushnum(S, (double)rgba[0]); sf_append(S);
    sf_pushnum(S, (double)rgba[1]); sf_append(S);
    sf_pushnum(S, (double)rgba[2]); sf_append(S);
    if (bpp == 4u) {
        sf_pushnum(S, (double)rgba[3]); sf_append(S);
    }
    sf_ret(c, sf_at(S, -1));
    sf_settop(S, base);
}

static void rp_neo_fill(sf_Call *c) {
    ch_NeoData *n = require_neo(c);
    uint8_t r = check_u8_channel(c, 0, sf_int(c, 0));
    uint8_t g = check_u8_channel(c, 1, sf_int(c, 1));
    uint8_t b = check_u8_channel(c, 2, sf_int(c, 2));
    int has_w = (sf_nargs(c) >= 4 && !sf_isnil(c, 3));
    uint8_t w = has_w ? check_u8_channel(c, 3, sf_int(c, 3)) : 0u;

    if (has_w && n->bpp == 3u) {
        sf_argerror(c, 3, "white channel is only valid for GRBW or RGBW");
    }

    if (n->addr == 0) {
        char err[128];
        if (chaino_dev_neo_fill(n->slot_idx, r, g, b, w, has_w, err, sizeof(err)) != 0) {
            sf_error(c, "%s", err);
        }
        return;
    }
    for (uint16_t i = 0; i < n->count; i++) {
        uint8_t *px = &n->remote_pixels[(size_t)i * 4u];
        px[0] = r; px[1] = g; px[2] = b; px[3] = (n->bpp == 4u) ? w : 0u;
    }
}

static void rp_neo_setbrightness(sf_Call *c) {
    ch_NeoData *n = require_neo(c);
    double r = check_unit_ratio(c, 0, sf_num(c, 0));
    if (n->addr == 0) {
        char err[128];
        if (chaino_dev_neo_set_brightness(n->slot_idx, r, err, sizeof(err)) != 0) {
            sf_error(c, "%s", err);
        }
        return;
    }
    n->brightness = r;
}

static void rp_neo_getbrightness(sf_Call *c) {
    ch_NeoData *n = require_neo(c);
    if (n->addr == 0) {
        double r = 1.0;
        char err[128];
        if (chaino_dev_neo_get_brightness(n->slot_idx, &r, err, sizeof(err)) != 0) {
            sf_error(c, "%s", err);
        }
        sf_retnum(c, r);
        return;
    }
    sf_retnum(c, n->brightness);
}

static void rp_neo_getcount(sf_Call *c) {
    ch_NeoData *n = require_neo(c);
    sf_retnum(c, (double)n->count);
}

static uint8_t scale_ch(uint8_t v, double br) {
    double s = floor((double)v * br + 0.5);
    if (s < 0.0) return 0u;
    if (s > 255.0) return 255u;
    return (uint8_t)s;
}

static void rp_neo_show(sf_Call *c) {
    ch_NeoData *n = require_neo(c);
    if (n->addr == 0) {
        char err[128];
        if (chaino_dev_neo_show(n->slot_idx, err, sizeof(err)) != 0) sf_error(c, "%s", err);
        return;
    }
    uint8_t pl[2u + CH_REMOTE_NEO_MAX * 4u];
    pl[0] = n->slot_idx;
    pl[1] = (uint8_t)n->count;
    for (uint16_t i = 0; i < n->count; i++) {
        const uint8_t *src = &n->remote_pixels[(size_t)i * 4u];
        uint8_t *dst = &pl[2u + (size_t)i * 4u];
        dst[0] = scale_ch(src[0], n->brightness);
        dst[1] = scale_ch(src[1], n->brightness);
        dst[2] = scale_ch(src[2], n->brightness);
        dst[3] = (n->bpp == 4u) ? scale_ch(src[3], n->brightness) : 0u;
    }
    rpc_or_error(c, n->addr, CH_OP_NEO_SHOW_PACK, pl, (uint8_t)(2u + n->count * 4u), NULL, 0u);
}

static void rp_neo_close(sf_Call *c) {
    ch_NeoData *n = (ch_NeoData *)sf_data(c);
    if (!n || n->magic != CH_MAGIC_NEO) return;
    neo_release(c, n);
}

static void rp_neo_free(sf_State *S, void *data) {
    ch_NeoData *n = (ch_NeoData *)data;
    if (!n || n->magic != CH_MAGIC_NEO) return;
    if (n->self_ref != 0) { int r = n->self_ref; n->self_ref = 0; sf_unref(S, r); }
    n->state = RP_OBJ_CLOSED;
}

/* ---------------- Tone Class ---------------- */

static ch_ToneData *require_tone(sf_Call *c) {
    ch_ToneData *t = (ch_ToneData *)sf_data(c);
    if (!t || t->magic != CH_MAGIC_TONE || t->state != RP_OBJ_ACTIVE) {
        sf_error(c, "Tone is closed");
    }
    return t;
}

static void tone_release(sf_Call *c, ch_ToneData *t) {
    if (!t || t->state != RP_OBJ_ACTIVE) return;
    sf_State *S = sf_state(c);
    if (t->addr == 0) {
        t->state = RP_OBJ_CLOSED;
        chaino_dev_tone_close(t->pin);
    } else {
        if (!remote_close_or_error(c, "Tone", t->addr, CH_OP_TONE_CLOSE, t->pin)) return;
        t->state = RP_OBJ_CLOSED;
        remote_dev_dec(t->addr);
    }
    if (t->self_ref != 0) {
        int r = t->self_ref;
        t->self_ref = 0;
        sf_unref(S, r);
    }
}

static void ch_tone_open_common(sf_Call *c, uint8_t addr, int pin_idx) {
    ch_ToneData *t = (ch_ToneData *)sf_data(c);
    if (!t) sf_error(c, "internal error: missing Tone data");
    if (t->state != RP_OBJ_UNINIT) sf_error(c, "Tone is already initialized");

    int64_t pin_i = sf_int(c, pin_idx);
    if (pin_i < 0 || pin_i >= (int64_t)RP_MAX_PINS) {
        sf_error(c, "argument %d of Tone: invalid Tone pin %lld", pin_idx, (long long)pin_i);
    }

    int self_ref = sf_ref(sf_state(c), sf_self(c));
    if (self_ref == 0) sf_error(c, "out of memory");

    if (addr == 0) {
        char err[128];
        if (chaino_dev_tone_open((uint32_t)pin_i, err, sizeof(err)) != 0) {
            sf_unref(sf_state(c), self_ref);
            sf_error(c, "%s", err);
        }
    } else {
        uint8_t pl[1] = { (uint8_t)pin_i };
        char err[128];
        if (remote_rpc(addr, CH_OP_TONE_OPEN, pl, 1, NULL, 0u, err, sizeof(err)) != 0) {
            sf_unref(sf_state(c), self_ref);
            sf_error(c, "%s", err);
        }
        remote_dev_inc(addr);
    }

    t->magic = CH_MAGIC_TONE;
    t->addr = addr;
    t->pin = (uint8_t)pin_i;
    t->self_ref = self_ref;
    t->state = RP_OBJ_ACTIVE;
}

static void ch_tone_init(sf_Call *c) {
    ch_ToneData *t = (ch_ToneData *)sf_data(c);
    if (!t) sf_error(c, "internal error: missing Tone data");
    if (t->state != RP_OBJ_UNINIT) sf_error(c, "Tone is already initialized");
    ch_BoardData *b = extract_board_arg(c, 0, "Tone");
    ch_tone_open_common(c, b->addr, 1);
}

static void ch_tone_init_local(sf_Call *c) {
    ch_tone_open_common(c, 0u, 0);
}

static void ch_tone_play(sf_Call *c) {
    ch_ToneData *t = require_tone(c);
    double hz = sf_num(c, 0);
    if (isnan(hz) || isinf(hz) || hz < CH_TONE_MIN_HZ || hz > CH_TONE_MAX_HZ) {
        sf_argerror(c, 0, "frequency must be from %g to %g Hz", CH_TONE_MIN_HZ, CH_TONE_MAX_HZ);
    }
    int has_ms = 0;
    uint32_t ms = 0;
    if (sf_nargs(c) >= 2 && !sf_isnil(c, 1)) {
        int64_t ms_i = sf_int(c, 1);
        if (ms_i == 0) {
            sf_argerror(c, 1, "duration cannot be 0 (omit ms to play continuously until stop())");
        }
        if (ms_i < 1 || ms_i > (int64_t)CH_TONE_MAX_MS) {
            sf_argerror(c, 1, "duration must be from 1 to %u ms", CH_TONE_MAX_MS);
        }
        has_ms = 1;
        ms = (uint32_t)ms_i;
    }

    if (t->addr == 0) {
        char err[128];
        if (chaino_dev_tone_play(t->pin, hz, has_ms, ms, err, sizeof(err)) != 0) {
            sf_error(c, "%s", err);
        }
        return;
    }
    uint8_t pl[14];
    pl[0] = t->pin;
    pl[1] = (uint8_t)has_ms;
    rp_put_u32(pl + 2, ms);
    chaino_put_f64(pl + 6, hz);
    rpc_or_error(c, t->addr, CH_OP_TONE_PLAY, pl, 14, NULL, 0u);
}

static void ch_tone_stop(sf_Call *c) {
    ch_ToneData *t = require_tone(c);
    if (t->addr == 0) {
        char err[128];
        if (chaino_dev_tone_stop(t->pin, err, sizeof(err)) != 0) sf_error(c, "%s", err);
        return;
    }
    uint8_t pl[1] = { t->pin };
    rpc_or_error(c, t->addr, CH_OP_TONE_STOP, pl, 1, NULL, 0u);
}

static void ch_tone_close(sf_Call *c) {
    ch_ToneData *t = (ch_ToneData *)sf_data(c);
    if (!t || t->magic != CH_MAGIC_TONE) return;
    tone_release(c, t);
}

static void ch_tone_free(sf_State *S, void *data) {
    ch_ToneData *t = (ch_ToneData *)data;
    if (!t || t->magic != CH_MAGIC_TONE) return;
    if (t->self_ref != 0) { int r = t->self_ref; t->self_ref = 0; sf_unref(S, r); }
    t->state = RP_OBJ_CLOSED;
}

/* ---------------- User Bus Primitives (I2c, Spi, Uart, Pio) ---------------- */
#include "rp_host_bus.inc"

/* ---------------- OLED Module Implementation ---------------- */
#include "rp_host_oled.inc"
#include "rp_module.inc"

/* ---------------- Host Lifecycle & Hostlist Cache ---------------- */

int rp_host_reset_ex(char *warn_buf, size_t warn_cap) {
    g_module_ref = 0;
    g_module_binding = 0;
    if (warn_buf && warn_cap > 0) warn_buf[0] = '\0';

    /* 1. Reset local RP2040 hardware resources FIRST (N3: immediate local safety) */
    chaino_dev_reset();
    oled_host_reset();
    memset(g_local_pin_cb, 0, sizeof(g_local_pin_cb));
    memset(g_local_pin_edge, 0, sizeof(g_local_pin_edge));
    memset(g_exit_hooks, 0, sizeof(g_exit_hooks));
    g_exit_next_id = 1u;
    g_in_exit_hooks = 0;
    g_in_callback = 0;
    next_heartbeat_check = 0;
    g_hb_cursor = 0;

    /* 2. End any active remote I2C sessions via stop-immune cleanup RPC (BUG-01/N1)
          Bounded total budget (300 ms) and per-node cap (60 ms) to stay well within watchdog. */
    uint64_t total_deadline = rp_hal_millis() + 300u;
    int fail_count = 0;
    size_t wpos = 0;

    for (uint32_t i = 0; i < CH_MAX_REMOTE_NODES; i++) {
        if (!g_remote_nodes[i].active) continue;
        uint8_t addr = g_remote_nodes[i].addr;
        uint32_t node_sess = g_remote_nodes[i].session_id;
        g_remote_nodes[i].heartbeat_due = 0;
        g_remote_nodes[i].active = 0;
        g_remote_nodes[i].addr = 0;
        g_remote_nodes[i].open_devs = 0;
        g_remote_nodes[i].session_id = 0u;

        uint64_t now = rp_hal_millis();
        uint32_t rem = (now < total_deadline) ? (uint32_t)(total_deadline - now) : 0u;
        uint32_t node_budget = (rem > 60u) ? 60u : rem;
        char err[64];
        int rc = (node_budget > 0u)
                     ? chaino_master_rpc_cleanup(addr, CH_OP_SESSION_END, node_sess,
                                                 NULL, 0, node_budget, err, sizeof(err))
                     : CH_RPC_ERR_COMM;
        if (rc != CH_RPC_OK && rc != CH_RPC_ERR_SESSION_EXPIRED) {
            fail_count++;
            if (warn_buf && warn_cap > 0) {
                if (wpos == 0) {
                    wpos += (size_t)snprintf(warn_buf, warn_cap,
                                             "warning: failed to reset remote node(s): 0x%02X", addr);
                } else if (wpos + 8 < warn_cap) {
                    wpos += (size_t)snprintf(warn_buf + wpos, warn_cap - wpos, ", 0x%02X", addr);
                }
            }
        }
    }

    /* 3. Clear negotiated v2 capabilities for the next VM run */
    chaino_master_clear_v2_all();
    return fail_count;
}

void rp_host_reset(void) {
    (void)rp_host_reset_ex(NULL, 0);
}

int rp_host_register(sf_State *S) {
    return chaino_register_tables(S,
                                  sizeof(ch_BoardData),
                                  sizeof(ch_PinData),
                                  sizeof(ch_AdcData),
                                  sizeof(ch_PwmData),
                                  sizeof(ch_NeoData),
                                  sizeof(ch_ToneData),
                                  sizeof(ch_OledObjData),
                                  sizeof(ch_I2cData),
                                  sizeof(ch_SpiData),
                                  sizeof(ch_UartData),
                                  sizeof(ch_PioData));
}

uint32_t rp_host_compute_hash_from_list(const char *hostlist, size_t len) {
    if (len > 0 && hostlist[len - 1] == '\n') len--;
    return len ? rp_crc32(hostlist, len) : 0u;
}

typedef struct HostBuf {
    char  *buf;
    size_t cap;
    size_t len;
    int    overflow;
} HostBuf;

static void host_write_cb(void *ud, const char *s, size_t n) {
    HostBuf *hb = (HostBuf *)ud;
    if (hb->len + n >= hb->cap) {
        hb->overflow = 1;
        return;
    }
    memcpy(hb->buf + hb->len, s, n);
    hb->len += n;
    hb->buf[hb->len] = '\0';
}

int rp_host_build_hostlist_cache(sf_Alloc alloc, void *ud,
                                 char *out_buf, size_t buf_cap,
                                 size_t *out_len, uint32_t *out_hash) {
    sf_State *S = sf_newstate(alloc, ud);
    if (!S) return -1;
    int rrc = rp_host_register(S);
    if (rrc != SF_OK) {
        sf_close(S);
        return -(10 + rrc);
    }
    HostBuf hb = { out_buf, buf_cap, 0, 0 };
    if (buf_cap > 0) out_buf[0] = '\0';
    int rc = sf_hostlist(S, host_write_cb, &hb);
    sf_close(S);
    if (rc != SF_OK) return -(100 + rc);
    if (hb.overflow) return -200;
    if (out_len) *out_len = hb.len;
    if (out_hash) *out_hash = rp_host_compute_hash_from_list(out_buf, hb.len);
    if (out_hash) rp_module_probe(*out_hash);
    return 0;
}
