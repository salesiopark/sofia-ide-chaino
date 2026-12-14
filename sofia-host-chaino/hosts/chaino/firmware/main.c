/* SofiaScript Chaino RP2040 Dual-Core Firmware (v0.3.0):
   - Core 1: TinyUSB CDC + COBS framing + immediate HELLO(TLV)/INFO/GET_HOSTLIST/STOP + non-blocking TX + watchdog.
   - Core 0: Boot / M/S Role (Master VM + I2C1 Master OR Slave I2C1 Service Loop) / Safe Mode / Flash A/B slots & Config A/B.
   - isr_hardfault override: records fault PC/LR in watchdog scratch[1..2] and forces watchdog reset. */
#include <stdio.h>
#include <string.h>
#include "pico/stdlib.h"
#include "pico/bootrom.h"
#include "pico/multicore.h"
#include "pico/flash.h"
#include "hardware/gpio.h"
#include "hardware/structs/ioqspi.h"
#include "hardware/structs/sio.h"
#include "hardware/structs/watchdog.h"
#include "hardware/sync.h"
#include "hardware/watchdog.h"
#include "tusb.h"
#ifdef CYW43_WL_GPIO_LED_PIN
#include "pico/cyw43_arch.h"
extern void rp_hal_cyw43_mark_ready(int ok);
#endif

#include "sofia.h"
#include "chaino_dev.h"
#include "chaino_oled_engine.h"
#include "chaino_proto.h"
#include "rp_alloc.h"
#include "rp_crc.h"
#include "rp_flash.h"
#include "rp_hal.h"
#include "rp_host.h"
#include "rp_proto.h"

#define RP_FW_VERSION       CH_FW_VERSION
#define RP_MAX_LOADABLE_SFC (80u * 1024u)
#define RP_WDT_TIMEOUT_MS   4000u
#define RP_STOP_WDT_MS      1500u

/* Linker symbol marking end of firmware image in XIP Flash */
extern char __flash_binary_end[];
extern void rp_usb_set_serial(const char *hex16);

/* Dedicated 176 KB VM arena in SRAM */
static uint8_t g_vm_arena[RP_VM_POOL_BYTES] __attribute__((aligned(8)));
static rp_Pool g_vm_pool;

/* Pre-cached read-only hostlist & hash */
static char g_hostlist_cache[RP_HOSTLIST_CAP];
static size_t g_hostlist_len = 0;
static uint32_t g_host_api_hash = 0;
static char g_board_id[17];

/* Shared inter-core state */
volatile uint8_t g_rp_stop_flag = 0;
static volatile uint32_t g_stop_requested_ms = 0;
static volatile uint32_t g_stop_epoch = 0;
static volatile uint32_t g_run_start_epoch = 0;
static volatile uint8_t g_run_has_epoch = 0;
static volatile uint8_t g_run_pending = 0;
static volatile uint8_t g_board_state = RP_STATE_IDLE;
static volatile uint8_t g_board_role = CH_ROLE_MASTER;
static volatile uint8_t g_chain_addr = CH_I2C_ADDR_DEFAULT;
static volatile uint8_t g_host_seen = 0;
static volatile int8_t g_active_slot = -1;
static volatile uint32_t g_last_mem_used = 0;
static volatile uint32_t g_last_mem_peak = 0;
static sf_State *volatile g_active_vm = NULL;
static spin_lock_t *g_vm_lock = NULL;

static void vm_set_active(sf_State *S) {
    uint32_t irq = spin_lock_blocking(g_vm_lock);
    g_active_vm = S;
    if (S != NULL && (g_rp_stop_flag || (g_run_has_epoch && g_stop_epoch != g_run_start_epoch))) {
        g_rp_stop_flag = 1;
        sf_request_stop(S);
    }
    spin_unlock(g_vm_lock, irq);
}

static void vm_request_stop_locked(void) {
    uint32_t irq = spin_lock_blocking(g_vm_lock);
    if (g_active_vm != NULL)
        sf_request_stop(g_active_vm);
    spin_unlock(g_vm_lock, irq);
}

static void vm_trigger_stop_locked(int force_flag) {
    uint32_t irq = spin_lock_blocking(g_vm_lock);
    g_stop_epoch++;
    if (force_flag || g_board_state == RP_STATE_RUNNING || g_run_pending) {
        g_rp_stop_flag = 1;
        g_stop_requested_ms = to_ms_since_boot(get_absolute_time());
        if (g_active_vm != NULL)
            sf_request_stop(g_active_vm);
    }
    spin_unlock(g_vm_lock, irq);
}

static void vm_clear_stop_idle_locked(void) {
    uint32_t irq = spin_lock_blocking(g_vm_lock);
    if (!g_run_pending || (g_run_has_epoch && g_stop_epoch == g_run_start_epoch)) {
        g_rp_stop_flag = 0;
    }
    spin_unlock(g_vm_lock, irq);
}

static rp_TxRing g_stdout_ring;
static rp_CmdQueue g_cmd_queue;
static rp_CmdQueue g_resp_queue;
static rp_UploadCtx g_upload;

/* ---------------- HardFault handler ---------------- */

__attribute__((used))
void hardfault_c(uint32_t *stack_frame) {
    watchdog_hw->scratch[0] = watchdog_hw->scratch[0] + 1u;
    watchdog_hw->scratch[1] = stack_frame[6];
    watchdog_hw->scratch[2] = stack_frame[5];
    watchdog_reboot(0, 0, 1);
    while (1) {
        tight_loop_contents();
    }
}

void __attribute__((naked)) isr_hardfault(void) {
    __asm volatile(
        "mov r0, lr\n"
        "movs r1, #4\n"
        "tst r0, r1\n"
        "beq 1f\n"
        "mrs r0, psp\n"
        "b hardfault_c\n"
        "1:\n"
        "mrs r0, msp\n"
        "b hardfault_c\n"
    );
}

/* ---------------- Post-boot BOOTSEL reader (executes from RAM) ---------------- */

static bool __no_inline_not_in_flash_func(read_bootsel_button)(void) {
    const uint CS_PIN_INDEX = 1;
    uint32_t flags = save_and_disable_interrupts();
    hw_write_masked(&ioqspi_hw->io[CS_PIN_INDEX].ctrl,
                    GPIO_OVERRIDE_LOW << IO_QSPI_GPIO_QSPI_SS_CTRL_OEOVER_LSB,
                    IO_QSPI_GPIO_QSPI_SS_CTRL_OEOVER_BITS);
    for (volatile int i = 0; i < 1000; i++) {
        tight_loop_contents();
    }
    bool pressed = !(sio_hw->gpio_hi_in & (1u << CS_PIN_INDEX));
    hw_write_masked(&ioqspi_hw->io[CS_PIN_INDEX].ctrl,
                    GPIO_OVERRIDE_NORMAL << IO_QSPI_GPIO_QSPI_SS_CTRL_OEOVER_LSB,
                    IO_QSPI_GPIO_QSPI_SS_CTRL_OEOVER_BITS);
    restore_interrupts(flags);
    return pressed;
}

/* ---------------- USB TX helpers (called from Core 1 only) ---------------- */

static void cdc_write_all(const uint8_t *buf, size_t len) {
    size_t sent = 0;
    uint32_t t0 = to_ms_since_boot(get_absolute_time());
    if (!tud_mounted())
        return;
    while (sent < len && tud_mounted()) {
        uint32_t avail = tud_cdc_write_available();
        if (avail > 0) {
            uint32_t chunk = (uint32_t)(len - sent);
            if (chunk > avail)
                chunk = avail;
            sent += tud_cdc_write(buf + sent, chunk);
            tud_cdc_write_flush();
        }
        tud_task();
        if (to_ms_since_boot(get_absolute_time()) - t0 > 200u)
            break;
    }
}

static void core1_send_frame(uint8_t type, uint8_t seq, const uint8_t *payload, uint16_t len) {
    uint8_t wire[RP_PROTO_COBS_MAX];
    size_t wlen = rp_frame_encode(type, seq, payload, len, wire);
    cdc_write_all(wire, wlen);
}

static void core0_post_frame(uint8_t type, uint8_t seq, const uint8_t *payload, uint16_t len) {
    rp_Frame f;
    uint32_t t0 = to_ms_since_boot(get_absolute_time());
    f.type = type;
    f.seq = seq;
    f.len = len > RP_PROTO_MAX_PAYLOAD ? RP_PROTO_MAX_PAYLOAD : len;
    if (f.len > 0 && payload != NULL)
        memcpy(f.payload, payload, f.len);
    while (!rp_cmdq_push(&g_resp_queue, &f)) {
        if (!tud_mounted() || to_ms_since_boot(get_absolute_time()) - t0 > 100u)
            break;
        tight_loop_contents();
    }
}

static void core0_send_ack(uint8_t req_type, uint8_t seq, uint8_t code) {
    uint8_t p[2] = { req_type, code };
    core0_post_frame(RP_PKT_ACK, seq, p, 2);
}

static void core0_send_nack(uint8_t req_type, uint8_t seq, uint8_t code, const char *msg) {
    uint8_t p[160];
    size_t mlen = msg != NULL ? strlen(msg) : 0;
    if (mlen > sizeof(p) - 2)
        mlen = sizeof(p) - 2;
    p[0] = req_type;
    p[1] = code;
    if (mlen > 0)
        memcpy(p + 2, msg, mlen);
    core0_post_frame(RP_PKT_NACK, seq, p, (uint16_t)(2u + mlen));
}

static void core0_send_status(uint8_t state, int8_t slot, const char *msg) {
    uint8_t p[160];
    size_t mlen = msg != NULL ? strlen(msg) : 0;
    if (mlen > sizeof(p) - 10)
        mlen = sizeof(p) - 10;
    p[0] = state;
    p[1] = (uint8_t)slot;
    rp_put_u32(p + 2, g_last_mem_used);
    rp_put_u32(p + 6, g_last_mem_peak);
    if (mlen > 0)
        memcpy(p + 10, msg, mlen);
    core0_post_frame(RP_PKT_STATUS, 0, p, (uint16_t)(10u + mlen));
}

static void core0_send_error(uint8_t kind, const char *msg, size_t mlen) {
    uint8_t p[RP_PROTO_MAX_PAYLOAD];
    if (mlen > sizeof(p) - 1)
        mlen = sizeof(p) - 1;
    p[0] = kind;
    if (mlen > 0 && msg != NULL)
        memcpy(p + 1, msg, mlen);
    core0_post_frame(RP_PKT_ERROR, 0, p, (uint16_t)(1u + mlen));
}

/* ---------------- Core 1: TinyUSB + COBS + immediate STOP/INFO/HOSTLIST ---------------- */

static size_t append_tlv_str(uint8_t *buf, size_t pos, size_t cap, uint8_t tag, const char *s) {
    size_t n = strlen(s);
    if (pos + 2u + n > cap) return pos;
    buf[pos++] = tag;
    buf[pos++] = (uint8_t)n;
    memcpy(buf + pos, s, n);
    return pos + n;
}

static size_t append_tlv_u8(uint8_t *buf, size_t pos, size_t cap, uint8_t tag, uint8_t v) {
    if (pos + 3u > cap) return pos;
    buf[pos++] = tag;
    buf[pos++] = 1u;
    buf[pos++] = v;
    return pos;
}

static void core1_send_info(uint8_t seq, uint8_t hello_flags) {
    uint8_t p[160];
    size_t vlen = strlen(RP_FW_VERSION);
    rp_put_u16(p + 0, RP_SFC_FORMAT_VER);
    p[2] = g_board_state;
    p[3] = (uint8_t)g_active_slot;
    rp_put_u32(p + 4, RP_VM_POOL_BYTES);
    rp_put_u32(p + 8, RP_MAX_LOADABLE_SFC);
    rp_put_u32(p + 12, RP_SLOT_MAX_SFC);
    rp_put_u32(p + 16, g_host_api_hash);
    rp_put_u32(p + 20, watchdog_hw->scratch[1]);
    rp_put_u32(p + 24, watchdog_hw->scratch[2]);
    memcpy(p + 28, g_board_id, 16);
    memcpy(p + 44, RP_FW_VERSION, vlen);
    size_t pos = 44u + vlen;

    if ((hello_flags & RP_HELLO_FLAG_INFO_EXT) != 0u && pos < sizeof(p)) {
        p[pos++] = 0x00u; /* NUL separator before TLV extensions */
        pos = append_tlv_str(p, pos, sizeof(p), 0x01u, "chaino");
        pos = append_tlv_str(p, pos, sizeof(p), 0x02u, "rp2040");
        pos = append_tlv_str(p, pos, sizeof(p), 0x03u, CH_BOARD_NAME);
        pos = append_tlv_u8(p, pos, sizeof(p),  0x04u, 2u);
        pos = append_tlv_u8(p, pos, sizeof(p),  0x05u, g_board_role);
        pos = append_tlv_u8(p, pos, sizeof(p),  0x06u, g_chain_addr);          /* active I2C addr */
        pos = append_tlv_u8(p, pos, sizeof(p),  0x07u, rp_cfg_get_saved_addr()); /* saved Flash addr */
    }
    core1_send_frame(RP_PKT_INFO, seq, p, (uint16_t)pos);
}

static void core1_send_hostlist(uint8_t seq) {
    size_t off = 0;
    const size_t chunk_max = RP_PROTO_MAX_PAYLOAD - 4u;
    if (g_hostlist_len == 0) {
        uint8_t p[4];
        rp_put_u16(p + 0, 0);
        rp_put_u16(p + 2, 0);
        core1_send_frame(RP_PKT_HOSTLIST_CHUNK, seq, p, 4);
        return;
    }
    while (off < g_hostlist_len) {
        uint8_t p[RP_PROTO_MAX_PAYLOAD];
        size_t take = g_hostlist_len - off;
        if (take > chunk_max)
            take = chunk_max;
        rp_put_u16(p + 0, (uint16_t)off);
        rp_put_u16(p + 2, (uint16_t)g_hostlist_len);
        memcpy(p + 4, g_hostlist_cache + off, take);
        core1_send_frame(RP_PKT_HOSTLIST_CHUNK, seq, p, (uint16_t)(4u + take));
        off += take;
    }
}

static void core1_entry(void) {
    rp_RxParser rx;
    rp_Frame frame;
    uint8_t out_buf[RP_PROTO_MAX_PAYLOAD];
    uint8_t rx_chunk[64];

    multicore_lockout_victim_init();
    rp_rx_init(&rx);
    tusb_init();

    while (1) {
        tud_task();

        if (g_rp_stop_flag && g_board_state == RP_STATE_RUNNING) {
            vm_request_stop_locked();
            if (to_ms_since_boot(get_absolute_time()) - g_stop_requested_ms < RP_STOP_WDT_MS)
                watchdog_update();
        } else {
            watchdog_update();
        }

        while (rp_cmdq_pop(&g_resp_queue, &frame)) {
            core1_send_frame(frame.type, frame.seq, frame.payload, frame.len);
        }

        if (tud_mounted() && (tud_cdc_connected() || g_host_seen)) {
            int had_drop = 0;
            size_t n = rp_txring_read(&g_stdout_ring, out_buf + 1, sizeof(out_buf) - 1, &had_drop);
            if (n > 0) {
                out_buf[0] = (uint8_t)(had_drop ? 1u : 0u);
                core1_send_frame(RP_PKT_STDOUT, 0, out_buf, (uint16_t)(1u + n));
            }
        }

        if (tud_cdc_available()) {
            uint32_t count = tud_cdc_read(rx_chunk, sizeof rx_chunk);
            for (uint32_t i = 0; i < count; i++) {
                int r = rp_rx_feed(&rx, rx_chunk[i], &frame);
                if (r != 1)
                    continue;
                g_host_seen = 1;
                if (frame.type == RP_PKT_HELLO) {
                    uint8_t flags = (frame.len >= 1) ? frame.payload[0] : 0u;
                    core1_send_info(frame.seq, flags);
                } else if (frame.type == RP_PKT_GET_HOSTLIST) {
                    core1_send_hostlist(frame.seq);
                } else if (frame.type == RP_PKT_STOP) {
                    vm_trigger_stop_locked(1);
                    if (!rp_cmdq_push(&g_cmd_queue, &frame)) {
                        uint8_t ack[2] = { RP_PKT_STOP, 0 };
                        core1_send_frame(RP_PKT_ACK, frame.seq, ack, 2);
                    }
                } else if ((g_board_state == RP_STATE_RUNNING || g_run_pending) &&
                           (frame.type == RP_PKT_CHAIN_SCAN ||
                            frame.type == RP_PKT_CHAIN_SET_ADDR ||
                            frame.type == RP_PKT_ERASE_SLOT ||
                            frame.type == RP_PKT_RUN)) {
                    /* BUG-04 & BUG-10: reject immediately with BUSY while RUNNING or RUN is queued */
                    static const char busy_msg[] = "board is busy running a program; stop it first";
                    uint8_t nack[2 + sizeof(busy_msg)];
                    nack[0] = frame.type;
                    nack[1] = 0xFBu;
                    memcpy(nack + 2, busy_msg, sizeof(busy_msg) - 1u);
                    core1_send_frame(RP_PKT_NACK, frame.seq, nack, (uint16_t)(2u + sizeof(busy_msg) - 1u));
                } else {
                    int marked_run = 0;
                    if (frame.type == RP_PKT_RUN && g_board_role != CH_ROLE_SLAVE) {
                        uint32_t irq = spin_lock_blocking(g_vm_lock);
                        g_run_start_epoch = g_stop_epoch;
                        g_run_has_epoch = 1;
                        g_run_pending = 1;
                        spin_unlock(g_vm_lock, irq);
                        marked_run = 1;
                    } else if (frame.type == RP_PKT_UPLOAD_BEGIN || frame.type == RP_PKT_BOOTSEL) {
                        vm_trigger_stop_locked(0);
                    }
                    if (!rp_cmdq_push(&g_cmd_queue, &frame)) {
                        if (marked_run) {
                            uint32_t irq = spin_lock_blocking(g_vm_lock);
                            g_run_pending = 0;
                            g_run_has_epoch = 0;
                            spin_unlock(g_vm_lock, irq);
                        }
                        uint8_t nack[2] = { frame.type, 0xFEu };
                        core1_send_frame(RP_PKT_NACK, frame.seq, nack, 2);
                    }
                }
            }
        }
    }
}

/* ---------------- Core 0: Status NeoPixel helper ---------------- */

static void update_idle_status_rgb(void) {
    if (g_board_role == CH_ROLE_SLAVE) {
        if (!chaino_slave_has_active_neo_on_pin(CH_PIN_STATUS_NEO)) {
            rp_hal_status_rgb(0, 24, 0); /* Green = SLAVE */
        }
    } else if (g_board_state == RP_STATE_SAFE) {
        rp_hal_status_rgb(24, 16, 0); /* Amber = SAFE */
    } else {
        rp_hal_status_rgb(24, 0, 0); /* Red = MASTER IDLE */
    }
}

/* ---------------- Core 0: Sofia VM runner & command processor ---------------- */

static void usb_write_cb(void *ud, const char *s, size_t n) {
    (void)ud;
    rp_txring_write(&g_stdout_ring, s, n, (tud_mounted() && (tud_cdc_connected() || g_host_seen)) ? 1 : 0);
}

static void run_slot(const rp_SlotInfo *slot) {
    sf_State *S;
    int rc;
    uint32_t start_ms;

    /* BUG-09: preserve stop flag if STOP/UPLOAD_BEGIN arrived after this RUN was queued */
    {
        uint32_t irq = spin_lock_blocking(g_vm_lock);
        if (g_run_has_epoch && g_stop_epoch != g_run_start_epoch) {
            g_rp_stop_flag = 1;
        } else {
            g_rp_stop_flag = 0;
        }
        g_active_slot = (int8_t)slot->slot_index;
        g_board_state = RP_STATE_RUNNING;
        spin_unlock(g_vm_lock, irq);
    }
    watchdog_hw->scratch[0] = watchdog_hw->scratch[0] + 1u;

    /* Release GP16 status NeoPixel before handing ownership to VM */
    rp_hal_status_rgb(0, 0, 0);

    rp_host_reset();
    rp_pool_init(&g_vm_pool, g_vm_arena, sizeof g_vm_arena);
    S = sf_newstate(rp_alloc_cb, &g_vm_pool);
    if (S == NULL) {
        uint32_t irq = spin_lock_blocking(g_vm_lock);
        g_board_state = RP_STATE_OOM;
        g_run_pending = 0;
        g_run_has_epoch = 0;
        g_rp_stop_flag = 0;
        spin_unlock(g_vm_lock, irq);
        core0_send_error(RP_ERR_LOAD_OOM, "failed to allocate VM state", 27);
        update_idle_status_rgb();
        return;
    }

    sf_setwrite(S, usb_write_cb, NULL);
    if (rp_host_register(S) != SF_OK) {
        sf_close(S);
        uint32_t irq = spin_lock_blocking(g_vm_lock);
        g_board_state = RP_STATE_ERROR;
        g_run_pending = 0;
        g_run_has_epoch = 0;
        g_rp_stop_flag = 0;
        spin_unlock(g_vm_lock, irq);
        core0_send_error(RP_ERR_RUNTIME, "failed to register chaino host", 30);
        update_idle_status_rgb();
        return;
    }

    vm_set_active(S);
    g_last_mem_used = (uint32_t)sf_memused(S);
    g_last_mem_peak = (uint32_t)g_vm_pool.peak;
    core0_send_status(RP_STATE_RUNNING, g_active_slot, "running");

    /* BUG-09: sf_runbytecode() clears S->stop_req on entry, so if STOP already arrived
       while RUN was queued or initializing, short-circuit immediately without running bytecode. */
    int pre_stopped = 0;
    {
        uint32_t irq = spin_lock_blocking(g_vm_lock);
        if (g_rp_stop_flag || (g_run_has_epoch && g_stop_epoch != g_run_start_epoch)) {
            g_rp_stop_flag = 1;
            pre_stopped = 1;
        }
        spin_unlock(g_vm_lock, irq);
    }

    start_ms = to_ms_since_boot(get_absolute_time());
    rc = pre_stopped ? SF_ERROR : sf_runbytecode(S, slot->xip_body, slot->hdr.sfc_size);

    g_last_mem_used = (uint32_t)sf_memused(S);
    g_last_mem_peak = (uint32_t)g_vm_pool.peak;
    vm_set_active(NULL);

    uint8_t final_state = RP_STATE_IDLE;
    const char *status_msg = "finished";
    uint8_t err_kind = 0;
    char err_copy[192];
    size_t err_len = 0;
    err_copy[0] = '\0';

    if (rc == SF_OK && !pre_stopped) {
        watchdog_hw->scratch[0] = 0;
        final_state = RP_STATE_IDLE;
        status_msg = "finished";
    } else if (pre_stopped || sf_stopped(S)) {
        watchdog_hw->scratch[0] = 0;
        final_state = RP_STATE_IDLE;
        err_kind = RP_ERR_STOPPED;
        snprintf(err_copy, sizeof(err_copy), "program stopped by host");
        err_len = strlen(err_copy);
        status_msg = "stopped";
    } else {
        size_t elen = 0;
        const char *emsg = sf_errormsg(S, &elen);
        err_kind = (strstr(emsg, "not enough memory") != NULL) ? RP_ERR_LOAD_OOM : RP_ERR_RUNTIME;
        if (to_ms_since_boot(get_absolute_time()) - start_ms >= 2000u)
            watchdog_hw->scratch[0] = 0;
        final_state = (err_kind == RP_ERR_LOAD_OOM) ? RP_STATE_OOM : RP_STATE_ERROR;
        err_len = elen >= sizeof(err_copy) ? sizeof(err_copy) - 1u : elen;
        if (err_len > 0) memcpy(err_copy, emsg, err_len);
        err_copy[err_len] = '\0';
        status_msg = "error";
    }

    /* Update board state BEFORE cleanup so Core 1 keeps feeding watchdog during remote SESSION_END,
       but defer sending final STATUS until AFTER rp_host_reset_ex() completes (BUG-01 / N1). */
    g_board_state = final_state;

    sf_close(S);

    char cleanup_warn[128];
    if (rp_host_reset_ex(cleanup_warn, sizeof(cleanup_warn)) > 0 && cleanup_warn[0]) {
        core0_send_error(RP_ERR_CLEANUP, cleanup_warn, strlen(cleanup_warn));
    }
    if (err_kind != 0) {
        core0_send_error(err_kind, err_copy, err_len);
    }
    /* Release pending run state right before posting final STATUS so immediate follow-up
       host commands after STATUS are never spuriously rejected as BUSY. */
    {
        uint32_t irq = spin_lock_blocking(g_vm_lock);
        g_run_pending = 0;
        g_run_has_epoch = 0;
        g_rp_stop_flag = 0;
        spin_unlock(g_vm_lock, irq);
    }
    core0_send_status(final_state, g_active_slot, status_msg);
    update_idle_status_rgb();
}

static void handle_command(const rp_Frame *cmd) {
    /* In SLAVE mode, reject VM upload/run/erase commands with clear guidance */
    if (g_board_role == CH_ROLE_SLAVE) {
        if (cmd->type == RP_PKT_UPLOAD_BEGIN || cmd->type == RP_PKT_UPLOAD_CHUNK ||
            cmd->type == RP_PKT_UPLOAD_COMMIT || cmd->type == RP_PKT_RUN ||
            cmd->type == RP_PKT_ERASE_SLOT || cmd->type == RP_PKT_CHAIN_SCAN) {
            core0_send_nack(cmd->type, cmd->seq, 0x10u,
                            "board is in SLAVE mode; switch M/S to M and reset");
            return;
        }
    }

    switch (cmd->type) {
    case RP_PKT_STOP:
        vm_clear_stop_idle_locked();
        if (g_board_role == CH_ROLE_SLAVE) {
            chaino_slave_reset_session();
            chaino_oled_flush(rp_hal_micros());
        } else {
            g_board_state = RP_STATE_IDLE;
        }
        core0_send_ack(RP_PKT_STOP, cmd->seq, 0);
        break;

    case RP_PKT_UPLOAD_BEGIN: {
        uint32_t sfc_size, sfc_crc;
        uint16_t sfc_ver, flags;
        int rc;
        /* BUG-12: clear stop flag once prior VM has exited so post-upload scan/RPC works */
        vm_clear_stop_idle_locked();
        if (cmd->len < 12) {
            core0_send_nack(RP_PKT_UPLOAD_BEGIN, cmd->seq, 1, "bad payload length");
            break;
        }
        sfc_size = rp_get_u32(cmd->payload + 0);
        sfc_crc  = rp_get_u32(cmd->payload + 4);
        sfc_ver  = rp_get_u16(cmd->payload + 8);
        flags    = rp_get_u16(cmd->payload + 10);
        if (sfc_size > RP_MAX_LOADABLE_SFC) {
            core0_send_nack(RP_PKT_UPLOAD_BEGIN, cmd->seq, 2, "sfc exceeds max_loadable_sfc_bytes");
            break;
        }
        rc = rp_upload_begin(&g_upload, sfc_size, sfc_crc, sfc_ver, flags, g_host_api_hash);
        if (rc != 0)
            core0_send_nack(RP_PKT_UPLOAD_BEGIN, cmd->seq, (uint8_t)(-rc), "upload begin rejected");
        else
            core0_send_ack(RP_PKT_UPLOAD_BEGIN, cmd->seq, (uint8_t)g_upload.target_slot);
        break;
    }

    case RP_PKT_UPLOAD_CHUNK: {
        uint32_t off;
        int rc;
        if (cmd->len < 4) {
            vm_clear_stop_idle_locked();
            core0_send_nack(RP_PKT_UPLOAD_CHUNK, cmd->seq, 1, "short chunk");
            break;
        }
        off = rp_get_u32(cmd->payload + 0);
        rc = rp_upload_chunk(&g_upload, off, cmd->payload + 4, (size_t)(cmd->len - 4u));
        if (rc != 0) {
            vm_clear_stop_idle_locked();
            core0_send_nack(RP_PKT_UPLOAD_CHUNK, cmd->seq, (uint8_t)(-rc), "chunk write failed");
        } else {
            core0_send_ack(RP_PKT_UPLOAD_CHUNK, cmd->seq, 0);
        }
        break;
    }

    case RP_PKT_UPLOAD_COMMIT: {
        rp_SlotInfo info;
        int rc = rp_upload_commit(&g_upload, &info);
        vm_clear_stop_idle_locked();
        if (rc != 0) {
            core0_send_nack(RP_PKT_UPLOAD_COMMIT, cmd->seq, (uint8_t)(-rc), "commit/CRC verify failed");
        } else {
            g_active_slot = (int8_t)info.slot_index;
            core0_send_ack(RP_PKT_UPLOAD_COMMIT, cmd->seq, (uint8_t)info.slot_index);
        }
        break;
    }

    case RP_PKT_RUN: {
        rp_SlotInfo slot;
        int8_t req = (cmd->len >= 1) ? (int8_t)cmd->payload[0] : -1;
        int ok = (req == 0 || req == 1)
                 ? rp_flash_validate_slot(req, g_host_api_hash, &slot)
                 : rp_flash_find_best_slot(g_host_api_hash, &slot);
        if (!ok) {
            uint32_t irq = spin_lock_blocking(g_vm_lock);
            g_run_pending = 0;
            g_run_has_epoch = 0;
            spin_unlock(g_vm_lock, irq);
            core0_send_nack(RP_PKT_RUN, cmd->seq, 1, "no valid bytecode slot");
            break;
        }
        g_board_state = RP_STATE_RUNNING; /* set BEFORE ACK to close Core 1 BUSY race window (BUG-04) */
        core0_send_ack(RP_PKT_RUN, cmd->seq, (uint8_t)slot.slot_index);
        run_slot(&slot);
        break;
    }

    case RP_PKT_ERASE_SLOT: {
        int8_t req = (cmd->len >= 1) ? (int8_t)cmd->payload[0] : -1;
        int rc = 0;
        if (req == -1) {
            rc |= rp_flash_erase_slot(0);
            rc |= rp_flash_erase_slot(1);
        } else {
            rc = rp_flash_erase_slot(req);
        }
        if (rc != 0)
            core0_send_nack(RP_PKT_ERASE_SLOT, cmd->seq, 1, "erase failed");
        else
            core0_send_ack(RP_PKT_ERASE_SLOT, cmd->seq, 0);
        break;
    }

    case RP_PKT_CHAIN_SCAN: {
        ch_ScanNode nodes[CH_SCAN_MAX_NODES];
        int total = 0;
        int n = chaino_master_scan(nodes, (int)CH_SCAN_MAX_NODES, &total);
        uint8_t p[RP_PROTO_MAX_PAYLOAD];
        size_t pos = 1;
        uint8_t emitted = 0;
        for (int i = 0; i < n; i++) {
            size_t wlen = strlen(nodes[i].who);
            if (wlen > 31u) wlen = 31u;
            if (pos + 2u + wlen + 1u > sizeof(p)) break;
            p[pos++] = nodes[i].addr;
            p[pos++] = (uint8_t)wlen;
            memcpy(p + pos, nodes[i].who, wlen);
            pos += wlen;
            emitted++;
        }
        p[0] = emitted;
        p[pos++] = (uint8_t)(total > 255 ? 255 : total);
        core0_post_frame(RP_PKT_CHAIN_RESULT, cmd->seq, p, (uint16_t)pos);
        break;
    }

    case RP_PKT_CHAIN_SET_ADDR: {
        if (cmd->len < 2) {
            core0_send_nack(RP_PKT_CHAIN_SET_ADDR, cmd->seq, 1, "bad payload length");
            break;
        }
        uint8_t target = cmd->payload[0];
        uint8_t new_addr = cmd->payload[1];
        if (new_addr < CH_I2C_ADDR_MIN || new_addr > CH_I2C_ADDR_MAX) {
            core0_send_nack(RP_PKT_CHAIN_SET_ADDR, cmd->seq, 2, "address out of range (0x08..0x77)");
            break;
        }
        if (target == 0u) {
            if (rp_cfg_save_addr(new_addr) != 0) {
                core0_send_nack(RP_PKT_CHAIN_SET_ADDR, cmd->seq, 3, "flash config save failed");
            } else {
                /* BUG-08: keep g_chain_addr (active addr) unchanged until reboot;
                   rp_cfg_get_saved_addr() now reports new_addr via TLV 0x07 */
                core0_send_ack(RP_PKT_CHAIN_SET_ADDR, cmd->seq, new_addr);
            }
        } else {
            if (target < CH_I2C_ADDR_MIN || target > CH_I2C_ADDR_MAX) {
                core0_send_nack(RP_PKT_CHAIN_SET_ADDR, cmd->seq, 2,
                                "target address out of range (0 or 0x08..0x77)");
                break;
            }
            if (g_board_role == CH_ROLE_SLAVE) {
                core0_send_nack(RP_PKT_CHAIN_SET_ADDR, cmd->seq, 0x10u,
                                "slave can only set its own address (target=0)");
                break;
            }
            uint8_t pl[1] = { new_addr };
            ch_Frame resp;
            char err[128];
            if (chaino_master_rpc(target, CH_OP_SET_ADDR, 0u, pl, 1, &resp, 500u,
                                  err, sizeof(err)) != 0) {
                core0_send_nack(RP_PKT_CHAIN_SET_ADDR, cmd->seq, 4, err);
            } else {
                core0_send_ack(RP_PKT_CHAIN_SET_ADDR, cmd->seq, new_addr);
            }
        }
        break;
    }

    case RP_PKT_BOOTSEL:
        core0_send_ack(RP_PKT_BOOTSEL, cmd->seq, 0);
        sleep_ms(100);
        reset_usb_boot(0, 0);
        break;

    default:
        core0_send_nack(cmd->type, cmd->seq, 0xFFu, "unknown command");
        break;
    }
}

int main(void) {
    bool safe_mode = false;
    rp_SlotInfo boot_slot;
    uint32_t blink_ms = 0;
    int led_on = 0;

    rp_host_set_fw_version(RP_FW_VERSION);
    rp_txring_init(&g_stdout_ring);
    rp_cmdq_init(&g_cmd_queue);
    rp_cmdq_init(&g_resp_queue);
    g_vm_lock = spin_lock_init(spin_lock_claim_unused(true));

    /* Read Flash unique ID & Config address BEFORE launching Core 1 */
    rp_hal_board_id(g_board_id);
    rp_usb_set_serial(g_board_id);
    g_chain_addr = rp_cfg_load_addr();
    g_board_role = (uint8_t)rp_hal_read_role();

#ifdef CYW43_WL_GPIO_LED_PIN
    rp_hal_cyw43_mark_ready(cyw43_arch_init() == 0 ? 1 : 0);
#endif
    rp_hal_led_restore();

    /* Safety check: firmware binary must not overlap Config A (0x17E000) or Slot A */
    if ((uintptr_t)__flash_binary_end >= (uintptr_t)(XIP_BASE + RP_CFG_A_OFFSET)) {
        while (1) {
            rp_hal_led(1); sleep_ms(80);
            rp_hal_led(0); sleep_ms(80);
        }
    }

    /* Cache hostlist + host_api_hash once at boot using the VM arena */
    rp_pool_init(&g_vm_pool, g_vm_arena, sizeof g_vm_arena);
    if (rp_host_build_hostlist_cache(rp_alloc_cb, &g_vm_pool,
                                     g_hostlist_cache, sizeof g_hostlist_cache,
                                     &g_hostlist_len, &g_host_api_hash) != 0) {
        safe_mode = true;
    }

    /* Safe Mode check BEFORE launching Core 1 */
    if (watchdog_hw->scratch[0] >= 3u) {
        safe_mode = true;
    } else if (read_bootsel_button()) {
        safe_mode = true;
    }

    watchdog_enable(RP_WDT_TIMEOUT_MS, true);
    multicore_launch_core1(core1_entry);

    if (g_board_role == CH_ROLE_SLAVE) {
        g_board_state = RP_STATE_SLAVE;
        chaino_oled_boot_init(g_chain_addr, 1);
        chaino_slave_init(g_chain_addr, RP_FW_VERSION);
        update_idle_status_rgb();
        core0_send_status(RP_STATE_SLAVE, -1, "slave mode");

        /* Slave Core 0 service loop: I2C1 RPC + fixed-FPS OLED service + USB config/BOOTSEL */
        while (1) {
            chaino_slave_poll();
            chaino_oled_service(rp_hal_micros());
            rp_Frame cmd;
            if (rp_cmdq_pop(&g_cmd_queue, &cmd)) {
                handle_command(&cmd);
            } else {
                tight_loop_contents();
            }
        }
    }

    /* Master mode */
    chaino_oled_boot_init(g_chain_addr, 0);
    chaino_master_init(CH_I2C_DEFAULT_HZ);
    /* D2: best-effort reset of any remote slave outputs left active across master hardfault/reboot */
    chaino_master_cleanup_all_slaves();

    if (safe_mode) {
        watchdog_hw->scratch[0] = 0;
        g_board_state = RP_STATE_SAFE;
        update_idle_status_rgb();
        core0_send_status(RP_STATE_SAFE, -1, "safe mode");
    } else if (rp_flash_find_best_slot(g_host_api_hash, &boot_slot) &&
               (boot_slot.hdr.flags & RP_SLOT_FLAG_AUTORUN) != 0u) {
        uint32_t irq = spin_lock_blocking(g_vm_lock);
        g_run_start_epoch = 0;
        g_run_has_epoch = 1;
        g_run_pending = 1;
        spin_unlock(g_vm_lock, irq);
        run_slot(&boot_slot);
    } else {
        update_idle_status_rgb();
    }

    /* Main Master IDLE / SAFE control loop */
    while (1) {
        rp_Frame cmd;
        if (rp_cmdq_pop(&g_cmd_queue, &cmd)) {
            handle_command(&cmd);
        } else {
            uint32_t now = to_ms_since_boot(get_absolute_time());
            uint32_t period = (g_board_state == RP_STATE_SAFE) ? 150u : 800u;
            if (now - blink_ms >= period) {
                blink_ms = now;
                led_on = !led_on;
                rp_hal_led(led_on);
            }
            sleep_ms(5);
        }
    }
}
