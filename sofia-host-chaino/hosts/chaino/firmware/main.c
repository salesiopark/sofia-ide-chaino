/* SofiaScript Chaino RP2040 Dual-Core Firmware (v0.5.0):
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

volatile uint8_t g_rp_stop_flag;
static volatile uint8_t g_board_role = CH_ROLE_MASTER;
static volatile uint8_t g_chain_addr = CH_I2C_ADDR_DEFAULT;
static volatile uint8_t g_host_seen;
static spin_lock_t *g_vm_lock;
static rp_CmdQueue g_resp_queue;
static const int g_standalone_mode = 0;
static uint32_t vm_enter(void) { return spin_lock_blocking(g_vm_lock); }
static void vm_leave(uint32_t key) { spin_unlock(g_vm_lock, key); }
static int platform_eof(void) { return 0; }
static uint32_t platform_ms(void) { return to_ms_since_boot(get_absolute_time()); }
static uint32_t platform_fault(unsigned index) { return watchdog_hw->scratch[index]; }

/* Paint only the unused region below this core's current SP, skipping the MPU guard.
   IRQs stay masked during initialization. Never modify a live frame. */
extern uint32_t __StackBottom[], __StackTop[], __StackOneBottom[], __StackOneTop[];
#define STACK_MARK 0xA55ACA3Cu
static volatile uint32_t *stack_floor(int core) {
    return (core ? __StackOneBottom : __StackBottom) + 16;
}
static void stack_mark(int core) {
    uint32_t irq = save_and_disable_interrupts();
    volatile uint32_t *p = stack_floor(core);
    uintptr_t sp;
    __asm volatile("mov %0, sp" : "=r"(sp) :: "memory");
    uintptr_t top = (uintptr_t)(core ? __StackOneTop : __StackTop);
    if (sp > top) sp = top;
    while ((uintptr_t)p + 32u < sp) *p++ = STACK_MARK;
    restore_interrupts(irq);
}
static uint16_t platform_stack_used(int core) {
    volatile uint32_t *p = stack_floor(core);
    uintptr_t top = (uintptr_t)(core ? __StackOneTop : __StackTop);
    while ((uintptr_t)p < top && *p == STACK_MARK) ++p;
    return (uint16_t)(top - (uintptr_t)p);
}
static void core1_send_frame(uint8_t type, uint8_t seq, const uint8_t *payload, uint16_t len);
static void core1_send_hostlist(uint8_t seq);
#include "rp_session.inc"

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

static void core0_post_frame(uint8_t type, uint8_t seq, const uint8_t *payload, uint16_t len) {
    rp_Frame f;
    uint32_t t0 = to_ms_since_boot(get_absolute_time());
    f.type = type;
    f.seq = seq;
    f.len = len > RP_PROTO_MAX_PAYLOAD ? RP_PROTO_MAX_PAYLOAD : len;
    if (f.len > 0 && payload != NULL)
        memcpy(f.payload, payload, f.len);
    while (!rp_cmdq_push(&g_resp_queue, &f)) {
        if (!tud_mounted() || to_ms_since_boot(get_absolute_time()) - t0 > 200u) {
            /* Single-producer (Core 0) counter read by Core 1 INFO snapshots. */
            uint32_t cur = __atomic_load_n(&g_post_errors, __ATOMIC_RELAXED);
            __atomic_store_n(&g_post_errors, cur + 1u, __ATOMIC_RELAXED);
            break;
        }
        tight_loop_contents();
    }
}

/* Core 1 advances one bounded USB transfer per iteration, even when the host
   stops reading. Never interleave two partial COBS frames. */
static rp_CmdQueue g_immediate;
static uint8_t tx_wire[RP_PROTO_COBS_MAX];
static size_t tx_offset, tx_size, list_offset;
static uint32_t tx_progress;
static uint8_t list_seq, list_pending;

static void core1_send_frame(uint8_t type, uint8_t seq, const uint8_t *payload, uint16_t len) {
    rp_Frame f = { .type = type, .seq = seq, .len = len };
    memcpy(f.payload, payload, len);
    if (!rp_cmdq_push(&g_immediate, &f)) ++g_usb_tx_errors;
}

static void core1_send_hostlist(uint8_t seq) {
    list_seq = seq;
    list_offset = 0;
    list_pending = 1;
}

static int next_tx(rp_Frame *f) {
    if (rp_cmdq_pop(&g_immediate, f)) return 1;
    if (rp_output_next(&g_resp_queue, &g_stdout_ring, !list_pending, f)) return 1;
    if (!list_pending) return 0;
    size_t n = g_hostlist_len - list_offset;
    if (n > sizeof f->payload - 4) n = sizeof f->payload - 4;
    f->type = RP_PKT_HOSTLIST_CHUNK;
    f->seq = list_seq;
    f->len = (uint16_t)(4 + n);
    rp_put_u16(f->payload, (uint16_t)list_offset);
    rp_put_u16(f->payload + 2, (uint16_t)g_hostlist_len);
    memcpy(f->payload + 4, g_hostlist_cache + list_offset, n);
    list_offset += n;
    list_pending = list_offset < g_hostlist_len;
    return 1;
}

static void usb_tx_step(void) {
    static rp_Frame f;
    uint32_t now = platform_ms();
    if (!tud_mounted()) {
        if (tx_size) ++g_usb_tx_errors;
        tx_size = tx_offset = list_pending = g_host_seen = 0;
        /* Abandon stale data on detach, retaining the producer's drop counter. */
        __atomic_store_n(&g_stdout_ring.tail,
                         __atomic_load_n(&g_stdout_ring.head, __ATOMIC_ACQUIRE), __ATOMIC_RELEASE);
        while (rp_cmdq_pop(&g_resp_queue, &f)) ++g_usb_tx_errors;
        while (rp_cmdq_pop(&g_immediate, &f)) ++g_usb_tx_errors;
        return;
    }
    if (tx_size == 0) {
        if (!next_tx(&f)) return;
        tx_size = rp_frame_encode(f.type, f.seq, f.payload, f.len, tx_wire);
        tx_progress = now;
    }
    uint32_t n = tud_cdc_write_available();
    if (n > 64u) n = 64u;
    if (n > tx_size - tx_offset) n = (uint32_t)(tx_size - tx_offset);
    if (n && (n = tud_cdc_write(tx_wire + tx_offset, n)) != 0) {
        tud_cdc_write_flush();
        tx_offset += n;
        tx_progress = now;
        if (tx_offset == tx_size) tx_offset = tx_size = 0;
    } else if (now - tx_progress >= 200u) {
        /* Keep the delimiter pending after a truncated frame to resynchronize. */
        if (tx_offset != tx_size - 1) ++g_usb_tx_errors;
        tx_offset = tx_size - 1;
        tx_progress = now;
    }
}

static inline int stop_feed_ok(uint32_t now, uint32_t started) {
    /* Signed delta guards against any minor clock skew where started == now + 1. */
    return (int32_t)(now - started) < (int32_t)RP_STOP_WDT_MS;
}

static void core1_entry(void) {
    static rp_RxParser rx;
    static rp_Frame frame;
    uint8_t chunk[64];
    stack_mark(1);
    multicore_lockout_victim_init();
    rp_rx_init(&rx);
    rp_cmdq_init(&g_immediate);
    tusb_init();
    for (;;) {
        tud_task();
        int feed = 1;
        if (g_board_state == RP_STATE_STOPPING) {
            /* Read state -> acquire -> g_cleanup_started_ms -> now (paired with
               Core 0 release fence in rp_runtime.inc) so now >= started holds. */
            __atomic_thread_fence(__ATOMIC_ACQUIRE);
            uint32_t started = g_cleanup_started_ms;
            uint32_t now = platform_ms();
            feed = stop_feed_ok(now, started);
        } else if (g_rp_stop_flag && g_run_pending) {
            uint32_t key = vm_enter();
            if (g_active_vm) sf_request_stop(g_active_vm);
            uint32_t started = g_stop_requested_ms;
            vm_leave(key);
            uint32_t now = platform_ms();
            feed = stop_feed_ok(now, started);
        }
        if (feed) watchdog_update();
        if (tud_cdc_available()) {
            uint32_t count = tud_cdc_read(chunk, sizeof chunk);
            for (uint32_t i = 0; i < count; ++i) {
                if (rp_rx_feed(&rx, chunk[i], &frame) != 1) continue;
                g_host_seen = 1;
                receive_command(&frame);
            }
        }
        usb_tx_step();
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

static void vm_write_cb(void *ud, const char *s, size_t n) {
    (void)ud;
    rp_txring_write(&g_stdout_ring, s, n, (tud_mounted() && (tud_cdc_connected() || g_host_seen)) ? 1 : 0);
}

static void platform_start(void) {
    watchdog_hw->scratch[0]++;
    rp_hal_status_rgb(0, 0, 0);
}
static void platform_finish(uint8_t kind, uint32_t elapsed) {
    if (!kind || kind == RP_ERR_STOPPED || elapsed >= 2000u)
        watchdog_hw->scratch[0] = 0;
}
#include "rp_runtime.inc"
static void platform_bootsel(uint8_t seq) {
    send_ack(RP_PKT_BOOTSEL, seq, 0);
    sleep_ms(100);
    reset_usb_boot(0, 0);
}
#include "rp_command.inc"

int main(void) {
    bool safe_mode = false;
    rp_SlotInfo boot_slot;
    uint32_t blink_ms = 0;
    int led_on = 0;

    stack_mark(0);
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
        send_status(RP_STATE_SLAVE, -1, "slave mode");

        /* Slave Core 0 service loop: I2C1 RPC + fixed-FPS OLED service + USB config/BOOTSEL */
        while (1) {
            chaino_slave_poll();
            rp_runtime_sample(NULL);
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
        send_status(RP_STATE_SAFE, -1, "safe mode");
    } else if (rp_flash_find_best_slot(g_host_api_hash, &boot_slot) &&
               (boot_slot.hdr.flags & RP_SLOT_FLAG_AUTORUN) != 0u) {
        uint32_t irq = spin_lock_blocking(g_vm_lock);
        g_run_start_epoch = 0;
        g_run_has_epoch = 1;
        g_run_pending = 1;
        spin_unlock(g_vm_lock, irq);
        run_slot(&boot_slot);
        update_idle_status_rgb();
    } else {
        update_idle_status_rgb();
    }

    /* Main Master IDLE / SAFE control loop */
    while (1) {
        rp_Frame cmd;
        if (rp_cmdq_pop(&g_cmd_queue, &cmd)) {
            handle_command(&cmd);
            if (cmd.type == RP_PKT_RUN) update_idle_status_rgb();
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
