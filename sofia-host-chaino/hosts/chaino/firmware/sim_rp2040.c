/* PC Chaino RP2040 Hardware & Dual-Core Firmware Simulator (v5: Chaino/Hana + Tone + S2 Virtual I2C Bus).
   Links the exact production firmware modules (rp_alloc.c, rp_crc.c, rp_flash.c, rp_proto.c,
   chaino_dev.c, chaino_proto.c, rp_host.c, sofia-script/2-c) with:
   - Strict 2 MB NOR Flash emulator (4 KB erase, 256 B page align, no 0->1 flips, Config A/B + Slot A/B)
   - Board profiles: CH_BOARD_HANA (GP26..29 ADC, GP8 M/S, GP16 NeoPixel) & CH_BOARD_PICO (GP26..28 ADC)
   - Realistic 8-slice x 2-channel PWM + Tone timer/LOW-on-stop + PIO0 Neopixel trace
   - S2 Virtual I2C1 Bus TCP client (SOFIA_SIM_I2C_BUS=127.0.0.1:<port>) for multi-process Master/Slave tests */
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <fcntl.h>
#include <io.h>
#include <windows.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <pthread.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#endif

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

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
#include "rp_seed.h"
#include <time.h>

#define RP_FW_VERSION       CH_FW_VERSION "-sim"
#define RP_MAX_LOADABLE_SFC (80u * 1024u)

/* ---------------- Platform primitives ---------------- */

#ifdef _WIN32
typedef SOCKET sim_sock_t;
#define SIM_INVALID_SOCK INVALID_SOCKET
static CRITICAL_SECTION g_tx_lock;
static CRITICAL_SECTION g_vm_lock;
static CRITICAL_SECTION g_i2c_lock;
static LARGE_INTEGER g_qpc_freq;
static LARGE_INTEGER g_qpc_start;

static void plat_init(void) {
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
    InitializeCriticalSection(&g_tx_lock);
    InitializeCriticalSection(&g_vm_lock);
    InitializeCriticalSection(&g_i2c_lock);
    QueryPerformanceFrequency(&g_qpc_freq);
    QueryPerformanceCounter(&g_qpc_start);
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
}
static uint64_t plat_micros(void) {
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    return (uint64_t)((now.QuadPart - g_qpc_start.QuadPart) * 1000000LL / g_qpc_freq.QuadPart);
}
static void plat_sleep_ms(uint32_t ms) { Sleep(ms); }
static void tx_lock(void) { EnterCriticalSection(&g_tx_lock); }
static void tx_unlock(void) { LeaveCriticalSection(&g_tx_lock); }
static void vm_lock(void) { EnterCriticalSection(&g_vm_lock); }
static void vm_unlock(void) { LeaveCriticalSection(&g_vm_lock); }
static void i2c_lock(void) { EnterCriticalSection(&g_i2c_lock); }
static void i2c_unlock(void) { LeaveCriticalSection(&g_i2c_lock); }
static void sim_sock_close(sim_sock_t s) { if (s != SIM_INVALID_SOCK) closesocket(s); }
#else
typedef int sim_sock_t;
#define SIM_INVALID_SOCK (-1)
static pthread_mutex_t g_tx_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t g_vm_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t g_i2c_lock = PTHREAD_MUTEX_INITIALIZER;
static uint64_t g_start_us = 0;

static uint64_t raw_micros(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000u + (uint64_t)(ts.tv_nsec / 1000u);
}
static void plat_init(void) { g_start_us = raw_micros(); }
static uint64_t plat_micros(void) { return raw_micros() - g_start_us; }
static void plat_sleep_ms(uint32_t ms) { usleep((useconds_t)ms * 1000u); }
static void tx_lock(void) { pthread_mutex_lock(&g_tx_lock); }
static void tx_unlock(void) { pthread_mutex_unlock(&g_tx_lock); }
static void vm_lock(void) { pthread_mutex_lock(&g_vm_lock); }
static void vm_unlock(void) { pthread_mutex_unlock(&g_vm_lock); }
static void i2c_lock(void) { pthread_mutex_lock(&g_i2c_lock); }
static void i2c_unlock(void) { pthread_mutex_unlock(&g_i2c_lock); }
static void sim_sock_close(sim_sock_t s) { if (s != SIM_INVALID_SOCK) close(s); }
#endif

/* ---------------- Strict 2 MB NOR Flash Emulator ---------------- */

static uint8_t g_flash[RP_FLASH_TOTAL_BYTES];
static const char *g_flash_path = NULL;

static void flash_sim_load(const char *path) {
    memset(g_flash, 0xFF, sizeof g_flash);
    g_flash_path = path;
    if (path == NULL)
        return;
    FILE *f = fopen(path, "rb");
    if (f != NULL) {
        size_t n = fread(g_flash, 1, sizeof g_flash, f);
        (void)n;
        fclose(f);
    }
}

static void flash_sim_save(void) {
    if (g_flash_path == NULL)
        return;
    FILE *f = fopen(g_flash_path, "wb");
    if (f != NULL) {
        fwrite(g_flash, 1, sizeof g_flash, f);
        fclose(f);
    }
}

const uint8_t *rp_hal_flash_xip_ptr(uint32_t flash_offset) {
    if (flash_offset >= RP_FLASH_TOTAL_BYTES)
        return NULL;
    return &g_flash[flash_offset];
}

static int flash_erase_checked(uint32_t flash_offset, uint32_t min_off, uint32_t max_off) {
    if ((flash_offset & (RP_FLASH_SECTOR_SIZE - 1u)) != 0u)
        return -1;
    if (flash_offset < min_off || flash_offset + RP_FLASH_SECTOR_SIZE > max_off)
        return -1;
    memset(&g_flash[flash_offset], 0xFF, RP_FLASH_SECTOR_SIZE);
    flash_sim_save();
    return 0;
}

static int flash_prog_checked(uint32_t flash_offset, const uint8_t *data, size_t len,
                              uint32_t min_off, uint32_t max_off) {
    if ((flash_offset & (RP_FLASH_PAGE_SIZE - 1u)) != 0u)
        return -1;
    if ((len & (RP_FLASH_PAGE_SIZE - 1u)) != 0u || len == 0)
        return -1;
    if (flash_offset < min_off || flash_offset + len > max_off)
        return -1;
    for (size_t i = 0; i < len; i++) {
        uint8_t cur = g_flash[flash_offset + i];
        uint8_t want = data[i];
        if ((cur & want) != want) {
            fprintf(stderr, "[sim] NOR violation at 0x%06X: cur=0x%02X want=0x%02X\n",
                    (unsigned)(flash_offset + i), (unsigned)cur, (unsigned)want);
            return -2;
        }
    }
    for (size_t i = 0; i < len; i++)
        g_flash[flash_offset + i] &= data[i];
    flash_sim_save();
    return 0;
}

int rp_hal_flash_erase_sector(uint32_t flash_offset) {
    return flash_erase_checked(flash_offset, RP_SLOT_A_OFFSET, RP_FLASH_TOTAL_BYTES);
}

int rp_hal_flash_program_page(uint32_t flash_offset, const uint8_t *data, size_t len) {
    return flash_prog_checked(flash_offset, data, len, RP_SLOT_A_OFFSET, RP_FLASH_TOTAL_BYTES);
}

int rp_hal_flash_cfg_erase_sector(uint32_t flash_offset) {
    if (flash_offset != RP_CFG_A_OFFSET && flash_offset != RP_CFG_B_OFFSET) return -1;
    return flash_erase_checked(flash_offset, RP_CFG_A_OFFSET, RP_SLOT_A_OFFSET);
}

int rp_hal_flash_cfg_program_page(uint32_t flash_offset, const uint8_t *data, size_t len) {
    return flash_prog_checked(flash_offset, data, len, RP_CFG_A_OFFSET, RP_SLOT_A_OFFSET);
}

/* ---------------- Simulated Peripherals HAL ---------------- */

static volatile uint8_t g_rp_stop_flag = 0;
static volatile int g_eof = 0;
static int g_led_state = 0;
static uint8_t g_board_role = CH_ROLE_MASTER;
static int g_sim_addr_override = -1;
static uint8_t g_chain_addr = CH_I2C_ADDR_DEFAULT;
static char g_sim_board_id_str[17] = "SIMCHAINO0000001";

static uint8_t g_gpio_out[30];
static uint8_t g_gpio_pad[30];
static uint8_t g_gpio_irq[30];
static uint32_t g_isr_pin_gen[30];

static rp_PinEvent g_ev_ring[64];
static volatile uint32_t g_ev_head = 0, g_ev_tail = 0, g_ev_drops = 0;

typedef struct SimPwmSlice {
    int enabled;
    uint32_t div16;
    uint16_t top;
    uint16_t level[2];
} SimPwmSlice;

static SimPwmSlice g_sim_pwm[8];

/* Tone virtual alarm slots */
typedef struct SimToneSlot {
    int             active;
    uint32_t        pin;
    uint8_t         chan;
    int             has_deadline;
    uint64_t        start_us;
    uint64_t        deadline_us;
    uint32_t        gen;
    ch_ToneExpireFn on_expire;
} SimToneSlot;

static SimToneSlot g_sim_tone[8];

static FILE *sim_tone_trace_open(void) {
    const char *p = getenv("SOFIA_SIM_TONE_TRACE");
    if (!p || !p[0]) return NULL;
    return fopen(p, "a");
}

static void sim_tone_check_timers(void) {
    uint64_t now = plat_micros();
    for (uint8_t s = 0; s < 8u; s++) {
        SimToneSlot *t = &g_sim_tone[s];
        if (t->active && t->has_deadline && now >= t->deadline_us) {
            uint32_t pin = t->pin;
            uint32_t gen = t->gen;
            uint64_t elapsed_ms = (now - t->start_us) / 1000u;
            ch_ToneExpireFn cb = t->on_expire;
            t->active = 0;
            t->has_deadline = 0;
            t->on_expire = NULL;
            if (pin < 30u) {
                g_gpio_out[pin] = 0u;
                g_gpio_pad[pin] = 0u;
            }
            g_sim_pwm[s].level[t->chan] = 0;
            g_sim_pwm[s].enabled = 0;
            FILE *tf = sim_tone_trace_open();
            if (tf) {
                fprintf(tf, "EXPIRE pin=%u slice=%u gen=%u elapsed_ms=%llu out_low=1\n",
                        (unsigned)pin, (unsigned)s, (unsigned)gen, (unsigned long long)elapsed_ms);
                fclose(tf);
            }
            if (cb) cb(s, gen);
        }
    }
}

uint32_t rp2040_seed(void) { return 0x12345678u; }
uint64_t rp_hal_millis(void) { sim_tone_check_timers(); return plat_micros() / 1000u; }
uint64_t rp_hal_micros(void) { sim_tone_check_timers(); return plat_micros(); }
static volatile int g_sim_exit_active = 0;
static uint64_t g_sim_exit_deadline_us = 0;
static sf_State *g_sim_exit_vm = NULL;

void rp_hal_begin_exit_hooks(void *vm_state, uint32_t budget_ms) {
    g_sim_exit_vm = (sf_State *)vm_state;
    g_sim_exit_deadline_us = plat_micros() + (uint64_t)budget_ms * 1000u;
    g_sim_exit_active = 1;
}

void rp_hal_end_exit_hooks(void) {
    g_sim_exit_active = 0;
    g_sim_exit_vm = NULL;
    g_sim_exit_deadline_us = 0;
}

int rp_hal_stop_requested(void) {
    if (g_sim_exit_active) {
        if (plat_micros() >= g_sim_exit_deadline_us) {
            if (g_sim_exit_vm) sf_request_stop(g_sim_exit_vm);
            return 1;
        }
        return 0;
    }
    return g_rp_stop_flag != 0;
}
void rp_hal_sleep_us_step(uint32_t us) {
    uint64_t end = plat_micros() + (uint64_t)us;
    while (!rp_hal_stop_requested() && plat_micros() < end) {
        sim_tone_check_timers();
        uint64_t now = plat_micros();
        if (now < end) {
            uint64_t rem = end - now;
            if (rem > 2000u)
                plat_sleep_ms(1);
            else if (rem > 50u)
                plat_sleep_ms(0); /* yield without 15.6ms Windows tick quantization */
        }
    }
    sim_tone_check_timers();
}
void rp_hal_sleep_ms_step(uint32_t ms) {
    rp_hal_sleep_us_step(ms * 1000u);
}

void rp_hal_delay_ms_raw(uint32_t ms) {
    uint64_t end = plat_micros() + (uint64_t)ms * 1000u;
    while (plat_micros() < end) {
        sim_tone_check_timers();
        uint64_t rem = end - plat_micros();
        if (rem > 2000u)
            plat_sleep_ms(1);
        else
            plat_sleep_ms(0);
    }
    sim_tone_check_timers();
}

void rp_hal_delay_us_raw(uint32_t us) {
    uint64_t end = plat_micros() + (uint64_t)us;
    while (plat_micros() < end) {
        sim_tone_check_timers();
        uint64_t rem = end - plat_micros();
        if (rem > 2000u)
            plat_sleep_ms(1);
        else
            plat_sleep_ms(0);
    }
    sim_tone_check_timers();
}

uint32_t rp_hal_rand32(void) {
    static uint32_t s = 0u;
    if (s == 0u) {
        uint64_t t = plat_micros();
#ifdef _WIN32
        uint32_t pid = (uint32_t)GetCurrentProcessId();
#else
        uint32_t pid = (uint32_t)getpid();
#endif
        s = (uint32_t)(t ^ (t >> 32)) ^ (pid * 0x9E3779B9u) ^ (uint32_t)time(NULL);
        if (s == 0u) s = 0xA5A5F00Du;
    }
    s ^= s << 13;
    s ^= s >> 17;
    s ^= s << 5;
    return s;
}

void rp_hal_led(int on) { g_led_state = on ? 1 : 0; }
void rp_hal_led_restore(void) { g_led_state = 0; }
int rp_hal_read_role(void) { return (int)g_board_role; }
void rp_hal_status_rgb(uint8_t r, uint8_t g, uint8_t b) { (void)r; (void)g; (void)b; }
double rp_hal_temp_c(void) { return 24.5; }
void rp_hal_board_id(char out_hex[17]) { memcpy(out_hex, g_sim_board_id_str, 17); }

static void sim_gpio_trace(const char *ev, uint32_t pin, int val) {
    const char *p = getenv("SOFIA_SIM_GPIO_TRACE");
    if (!p || !p[0]) return;
    FILE *f = fopen(p, "a");
    if (f) {
        fprintf(f, "%s addr=0x%02X pin=%u val=%d\n", ev, (unsigned)g_chain_addr, (unsigned)pin, val);
        fclose(f);
    }
}

int rp_hal_gpio_init(uint32_t pin, int mode, int initial_out) {
    if (pin >= 30u) return -1;
    if (mode == RP_PIN_OUT) {
        g_gpio_out[pin] = initial_out ? 1u : 0u;
        g_gpio_pad[pin] = g_gpio_out[pin];
    } else if (mode == RP_PIN_IN_PULL_UP) {
        g_gpio_pad[pin] = 1u;
    } else {
        g_gpio_pad[pin] = 0u;
    }
    sim_gpio_trace("INIT", pin, (int)g_gpio_pad[pin]);
    return 0;
}
void rp_hal_gpio_deinit(uint32_t pin) {
    if (pin < 30u) {
        g_gpio_irq[pin] = 0;
        g_gpio_out[pin] = 0;
        g_gpio_pad[pin] = 0;
        sim_gpio_trace("DEINIT", pin, 0);
    }
}
int rp_hal_gpio_read(uint32_t pin) { return pin < 30u ? g_gpio_pad[pin] : 0; }
int rp_hal_gpio_get_out_level(uint32_t pin) { return pin < 30u ? g_gpio_out[pin] : 0; }
void rp_hal_gpio_write(uint32_t pin, int value) {
    if (pin < 30u) {
        g_gpio_out[pin] = value ? 1u : 0u;
        g_gpio_pad[pin] = g_gpio_out[pin];
        sim_gpio_trace("WRITE", pin, (int)g_gpio_out[pin]);
    }
}
int rp_hal_gpio_irq_enable(uint32_t pin, uint32_t edge_mask) {
    uint32_t mask = edge_mask & RP_EDGE_BOTH;
    if (pin >= 30u) return -1;
    g_gpio_irq[pin] = (uint8_t)mask;
    if (mask != 0u) {
        const char *pulse = getenv("SOFIA_SIM_PIN_PULSE");
        if (pulse && pulse[0] && (uint32_t)atoi(pulse) == pin) {
            const char *edge_env = getenv("SOFIA_SIM_PIN_EDGE");
            uint8_t emit_events = RP_EDGE_FALL;
            if (edge_env && strcmp(edge_env, "rise") == 0)
                emit_events = RP_EDGE_RISE;
            else if (edge_env && strcmp(edge_env, "both") == 0)
                emit_events = RP_EDGE_BOTH;
            if ((emit_events & RP_EDGE_FALL) && (mask & RP_EDGE_FALL)) {
                uint32_t next = (g_ev_head + 1u) & 63u;
                if (next != g_ev_tail) {
                    g_ev_ring[g_ev_head].pin = (uint8_t)pin;
                    g_ev_ring[g_ev_head].events = RP_EDGE_FALL;
                    g_ev_ring[g_ev_head].level = 0u;
                    g_ev_ring[g_ev_head].pad = 0u;
                    g_ev_ring[g_ev_head].gen = g_isr_pin_gen[pin];
                    g_ev_head = next;
                } else ++g_ev_drops;
            }
            if ((emit_events & RP_EDGE_RISE) && (mask & RP_EDGE_RISE)) {
                uint32_t next = (g_ev_head + 1u) & 63u;
                if (next != g_ev_tail) {
                    g_ev_ring[g_ev_head].pin = (uint8_t)pin;
                    g_ev_ring[g_ev_head].events = RP_EDGE_RISE;
                    g_ev_ring[g_ev_head].level = 1u;
                    g_ev_ring[g_ev_head].pad = 0u;
                    g_ev_ring[g_ev_head].gen = g_isr_pin_gen[pin];
                    g_ev_head = next;
                } else ++g_ev_drops;
            }
        }
    }
    return 0;
}
void rp_hal_gpio_set_gen(uint32_t pin, uint32_t gen) {
    if (pin < 30u) g_isr_pin_gen[pin] = gen;
}
int rp_hal_pin_event_pop(rp_PinEvent *out) {
    if (g_ev_tail == g_ev_head) return 0;
    *out = g_ev_ring[g_ev_tail];
    g_ev_tail = (g_ev_tail + 1u) & 63u;
    return 1;
}
void rp_hal_pin_event_clear(void) { g_ev_tail = g_ev_head; g_ev_drops = 0; }
uint32_t rp_hal_pin_event_drops(void) { return g_ev_drops; }

/* PWM hardware register model (125 MHz RP2040 clk_sys) */
uint32_t rp_hal_pwm_sys_hz(void) { return 125000000u; }

int rp_hal_pwm_channel_open(uint32_t pin, uint8_t slice, uint8_t chan,
                            uint32_t div16, uint16_t top, int first_on_slice) {
    if (pin >= 30u || slice >= 8u || chan > 1u) return -1;
    if (first_on_slice) {
        g_sim_pwm[slice].enabled = 1;
        g_sim_pwm[slice].div16 = div16;
        g_sim_pwm[slice].top = top;
        g_sim_pwm[slice].level[0] = 0;
        g_sim_pwm[slice].level[1] = 0;
    } else {
        g_sim_pwm[slice].level[chan] = 0;
    }
    return 0;
}

void rp_hal_pwm_slice_set_freq(uint8_t slice, uint32_t div16, uint16_t top) {
    if (slice < 8u) {
        g_sim_pwm[slice].div16 = div16;
        g_sim_pwm[slice].top = top;
    }
}

void rp_hal_pwm_channel_set_level(uint8_t slice, uint8_t chan, uint16_t level) {
    if (slice < 8u && chan <= 1u)
        g_sim_pwm[slice].level[chan] = level;
}

void rp_hal_pwm_channel_close(uint32_t pin, uint8_t slice, uint8_t chan, int stop_slice) {
    (void)pin;
    if (slice < 8u && chan <= 1u)
        g_sim_pwm[slice].level[chan] = 0;
    if (stop_slice && slice < 8u)
        g_sim_pwm[slice].enabled = 0;
}

/* Tone virtual HAL */
int rp_hal_tone_open(uint32_t pin, uint8_t slice, uint8_t chan) {
    if (pin >= 30u || slice >= 8u || chan > 1u) return -1;
    g_sim_tone[slice].active = 0;
    g_sim_tone[slice].pin = pin;
    g_sim_tone[slice].chan = chan;
    g_sim_tone[slice].has_deadline = 0;
    g_sim_tone[slice].on_expire = NULL;
    g_gpio_out[pin] = 0u;
    g_gpio_pad[pin] = 0u;
    FILE *tf = sim_tone_trace_open();
    if (tf) {
        fprintf(tf, "OPEN pin=%u slice=%u\n", (unsigned)pin, (unsigned)slice);
        fclose(tf);
    }
    return 0;
}

int rp_hal_tone_start(uint32_t pin, uint8_t slice, uint8_t chan,
                      uint32_t div16, uint16_t top, uint32_t duration_ms,
                      uint32_t gen, ch_ToneExpireFn on_expire) {
    if (pin >= 30u || slice >= 8u || chan > 1u) return -1;
    uint64_t now = plat_micros();
    g_sim_pwm[slice].enabled = 1;
    g_sim_pwm[slice].div16 = div16;
    g_sim_pwm[slice].top = top;
    g_sim_pwm[slice].level[chan] = (uint16_t)((uint32_t)(top + 1u) / 2u);

    g_sim_tone[slice].active = 1;
    g_sim_tone[slice].pin = pin;
    g_sim_tone[slice].chan = chan;
    g_sim_tone[slice].gen = gen;
    g_sim_tone[slice].on_expire = on_expire;
    g_sim_tone[slice].start_us = now;
    g_sim_tone[slice].has_deadline = (duration_ms > 0u) ? 1 : 0;
    g_sim_tone[slice].deadline_us = now + (uint64_t)duration_ms * 1000u;

    double hz = (double)rp_hal_pwm_sys_hz() / (((double)div16 / 16.0) * (double)(top + 1u));
    FILE *tf = sim_tone_trace_open();
    if (tf) {
        fprintf(tf, "START pin=%u slice=%u hz=%.2f dur_ms=%u gen=%u\n",
                (unsigned)pin, (unsigned)slice, hz, (unsigned)duration_ms, (unsigned)gen);
        fclose(tf);
    }
    return 0;
}

void rp_hal_tone_stop(uint32_t pin, uint8_t slice, uint8_t chan) {
    if (slice < 8u) {
        g_sim_tone[slice].active = 0;
        g_sim_tone[slice].has_deadline = 0;
        g_sim_tone[slice].on_expire = NULL;
        g_sim_pwm[slice].level[chan <= 1u ? chan : 0u] = 0;
        g_sim_pwm[slice].enabled = 0;
    }
    if (pin < 30u) {
        g_gpio_out[pin] = 0u;
        g_gpio_pad[pin] = 0u;
    }
    FILE *tf = sim_tone_trace_open();
    if (tf) {
        fprintf(tf, "STOP pin=%u slice=%u out_low=1\n", (unsigned)pin, (unsigned)slice);
        fclose(tf);
    }
}

void rp_hal_tone_close(uint32_t pin, uint8_t slice, uint8_t chan) {
    rp_hal_tone_stop(pin, slice, chan);
    FILE *tf = sim_tone_trace_open();
    if (tf) {
        fprintf(tf, "CLOSE pin=%u slice=%u\n", (unsigned)pin, (unsigned)slice);
        fclose(tf);
    }
}

/* ADC mock (GP26=2048, GP27=1024, GP28=4095, GP29=3072 on Hana) */
int rp_hal_adc_init(uint32_t pin) {
    return (pin >= RP_ADC_MIN_PIN && pin <= RP_ADC_MAX_PIN) ? 0 : -1;
}
void rp_hal_adc_deinit(uint32_t pin) { (void)pin; }
uint16_t rp_hal_adc_read_raw(uint32_t pin) {
    if (pin == 26u) return 2048u;
    if (pin == 27u) return 1024u;
    if (pin == 28u) return 4095u;
    if (pin == 29u && RP_ADC_MAX_PIN >= 29u) return 3072u;
    return 0u;
}

/* Neopixel virtual PIO0 */
typedef struct SimNeoSm {
    int claimed;
    uint32_t pin;
    uint8_t bpp;
} SimNeoSm;

static SimNeoSm g_sim_neo[RP_NEO_MAX_INST];

static void sim_neo_wait_us(uint64_t target_us) {
    while (plat_micros() < target_us) {
        if (target_us - plat_micros() > 1500u)
            plat_sleep_ms(1);
    }
}

static FILE *sim_neo_trace_open(void) {
    const char *p = getenv("SOFIA_SIM_NEOPIXEL_TRACE");
    if (p == NULL || p[0] == '\0')
        return NULL;
    return fopen(p, "a");
}

int rp_hal_neopixel_open(uint32_t pin, uint8_t bpp, int *out_sm) {
    if (pin >= 30u || (bpp != 3u && bpp != 4u) || out_sm == NULL)
        return -1;
    for (int i = 0; i < (int)RP_NEO_MAX_INST; i++) {
        if (!g_sim_neo[i].claimed) {
            g_sim_neo[i].claimed = 1;
            g_sim_neo[i].pin = pin;
            g_sim_neo[i].bpp = bpp;
            g_gpio_out[pin] = 0u;
            g_gpio_pad[pin] = 0u;
            sim_neo_wait_us(plat_micros() + (uint64_t)RP_NEO_RESET_US);
            *out_sm = i;
            FILE *tf = sim_neo_trace_open();
            if (tf != NULL) {
                fprintf(tf, "OPEN sm=%d pin=%u bpp=%u\n", i, (unsigned)pin, (unsigned)bpp);
                fclose(tf);
            }
            return 0;
        }
    }
    return -1;
}

void rp_hal_neopixel_send(int sm, uint8_t bpp, const uint32_t *words, uint16_t count, uint64_t *last_end_us) {
    uint64_t now, gap_us = 0u;
    if (sm < 0 || sm >= (int)RP_NEO_MAX_INST || !g_sim_neo[sm].claimed || words == NULL || count == 0u)
        return;
    if (last_end_us != NULL && *last_end_us != 0u) {
        uint64_t target = *last_end_us + (uint64_t)RP_NEO_RESET_US;
        if (plat_micros() < target)
            sim_neo_wait_us(target);
        now = plat_micros();
        gap_us = now - *last_end_us;
    } else {
        gap_us = (uint64_t)RP_NEO_RESET_US;
    }
    sim_neo_wait_us(plat_micros() + (uint64_t)(bpp == 4u ? 48u : 38u));
    if (last_end_us != NULL)
        *last_end_us = plat_micros();

    FILE *tf = sim_neo_trace_open();
    if (tf != NULL) {
        fprintf(tf, "FRAME sm=%d pin=%u bpp=%u count=%u gap_us=%llu words=",
                sm, (unsigned)g_sim_neo[sm].pin, (unsigned)bpp, (unsigned)count,
                (unsigned long long)gap_us);
        for (uint16_t i = 0; i < count; i++) {
            fprintf(tf, "%s%08X", i ? "," : "", (unsigned)words[i]);
        }
        fputc('\n', tf);
        fclose(tf);
    }
}

void rp_hal_neopixel_close(uint32_t pin, int sm, uint64_t *last_end_us) {
    uint64_t latch_us = 0u;
    if (last_end_us != NULL && *last_end_us != 0u) {
        uint64_t target = *last_end_us + (uint64_t)RP_NEO_RESET_US;
        if (plat_micros() < target)
            sim_neo_wait_us(target);
        latch_us = plat_micros() - *last_end_us;
    }
    if (sm >= 0 && sm < (int)RP_NEO_MAX_INST) {
        g_sim_neo[sm].claimed = 0;
    }
    if (pin < 30u) {
        g_gpio_out[pin] = 0u;
        g_gpio_pad[pin] = 0u;
    }
    FILE *tf = sim_neo_trace_open();
    if (tf != NULL) {
        fprintf(tf, "CLOSE sm=%d pin=%u latch_us=%llu\n", sm, (unsigned)pin, (unsigned long long)latch_us);
        fclose(tf);
    }
}

/* ---------------- S2 Virtual I2C1 Bus TCP Client ---------------- */

static char g_i2c_bus_spec[128] = "";
static sim_sock_t g_i2c_sock = SIM_INVALID_SOCK;

static int sock_send_all(sim_sock_t s, const uint8_t *buf, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        int n = send(s, (const char *)(buf + sent), (int)(len - sent), 0);
        if (n <= 0) return -1;
        sent += (size_t)n;
    }
    return 0;
}

static int sock_recv_all(sim_sock_t s, uint8_t *buf, size_t len) {
    size_t got = 0;
    while (got < len) {
        int n = recv(s, (char *)(buf + got), (int)(len - got), 0);
        if (n <= 0) return -1;
        got += (size_t)n;
    }
    return 0;
}

static sim_sock_t i2c_bus_connect(void) {
    const char *spec = g_i2c_bus_spec[0] ? g_i2c_bus_spec : getenv("SOFIA_SIM_I2C_BUS");
    if (!spec || !spec[0]) return SIM_INVALID_SOCK;

    char host[96] = "127.0.0.1";
    int port = 0;
    const char *colon = strchr(spec, ':');
    if (colon) {
        size_t hlen = (size_t)(colon - spec);
        if (hlen > 0 && hlen < sizeof(host)) {
            memcpy(host, spec, hlen);
            host[hlen] = '\0';
        }
        port = atoi(colon + 1);
    } else {
        port = atoi(spec);
    }
    if (port <= 0 || port > 65535) return SIM_INVALID_SOCK;

    sim_sock_t s = socket(AF_INET, SOCK_STREAM, 0);
    if (s == SIM_INVALID_SOCK) return SIM_INVALID_SOCK;

    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port = htons((uint16_t)port);
    inet_pton(AF_INET, host, &sa.sin_addr);

    if (connect(s, (struct sockaddr *)&sa, sizeof(sa)) != 0) {
        sim_sock_close(s);
        return SIM_INVALID_SOCK;
    }
    return s;
}

static int map_bus_status(uint8_t st) {
    if (st == 0u) return CH_I2C_OK;
    if (st == 1u) return CH_I2C_ERR_NACK;
    if (st == 2u) return CH_I2C_ERR_TIMEOUT;
    if (st == 4u) return CH_I2C_ERR_ARB_LOST;
    if (st == 5u) return CH_I2C_ERR_PARTIAL;
    return CH_I2C_ERR_BUS;
}

int rp_hal_i2c_master_init(uint32_t baud_hz) {
    (void)baud_hz;
    i2c_lock();
    if (g_i2c_sock == SIM_INVALID_SOCK) {
        g_i2c_sock = i2c_bus_connect();
        if (g_i2c_sock != SIM_INVALID_SOCK) {
            uint8_t hello[2] = { 'M', 0u };
            if (sock_send_all(g_i2c_sock, hello, 2) != 0) {
                sim_sock_close(g_i2c_sock);
                g_i2c_sock = SIM_INVALID_SOCK;
            }
        }
    }
    i2c_unlock();
    return CH_I2C_OK; /* OK even with no virtual bus attached (writes return NACK) */
}

void rp_hal_i2c_master_deinit(void) {
    i2c_lock();
    sim_sock_close(g_i2c_sock);
    g_i2c_sock = SIM_INVALID_SOCK;
    i2c_unlock();
}

int rp_hal_i2c_master_write(uint8_t addr, const uint8_t *data, size_t len, uint32_t timeout_us) {
    (void)timeout_us;
    if (len > 255u) return CH_I2C_ERR_BUS;
    i2c_lock();
    if (g_i2c_sock == SIM_INVALID_SOCK) {
        i2c_unlock();
        return CH_I2C_ERR_NACK;
    }
    uint8_t hdr[3] = { 'W', addr, (uint8_t)len };
    uint8_t st = 3u;
    if (sock_send_all(g_i2c_sock, hdr, 3) != 0 ||
        sock_send_all(g_i2c_sock, data, len) != 0 ||
        sock_recv_all(g_i2c_sock, &st, 1) != 0) {
        sim_sock_close(g_i2c_sock);
        g_i2c_sock = SIM_INVALID_SOCK;
        i2c_unlock();
        return CH_I2C_ERR_BUS;
    }
    i2c_unlock();
    return map_bus_status(st);
}

int rp_hal_i2c_master_read(uint8_t addr, uint8_t *out, size_t len, uint32_t timeout_us) {
    (void)timeout_us;
    if (len > 255u) return CH_I2C_ERR_BUS;
    i2c_lock();
    if (g_i2c_sock == SIM_INVALID_SOCK) {
        i2c_unlock();
        return CH_I2C_ERR_NACK;
    }
    uint8_t hdr[3] = { 'Q', addr, (uint8_t)len };
    uint8_t st = 3u;
    if (sock_send_all(g_i2c_sock, hdr, 3) != 0 ||
        sock_recv_all(g_i2c_sock, &st, 1) != 0) {
        sim_sock_close(g_i2c_sock);
        g_i2c_sock = SIM_INVALID_SOCK;
        i2c_unlock();
        return CH_I2C_ERR_BUS;
    }
    if (st == 0u) {
        if (sock_recv_all(g_i2c_sock, out, len) != 0) {
            sim_sock_close(g_i2c_sock);
            g_i2c_sock = SIM_INVALID_SOCK;
            i2c_unlock();
            return CH_I2C_ERR_BUS;
        }
    }
    i2c_unlock();
    return map_bus_status(st);
}

int rp_hal_i2c_master_recover(void) {
    i2c_lock();
    if (g_i2c_sock == SIM_INVALID_SOCK) {
        i2c_unlock();
        return CH_I2C_OK;
    }
    uint8_t cmd[2] = { 'C', 0u };
    uint8_t st = 3u;
    if (sock_send_all(g_i2c_sock, cmd, 2) != 0 ||
        sock_recv_all(g_i2c_sock, &st, 1) != 0) {
        sim_sock_close(g_i2c_sock);
        g_i2c_sock = SIM_INVALID_SOCK;
        i2c_unlock();
        return CH_I2C_ERR_BUS;
    }
    i2c_unlock();
    return map_bus_status(st);
}

int rp_hal_i2c_slave_init(uint8_t addr, uint32_t baud_hz) {
    (void)baud_hz;
    i2c_lock();
    if (g_i2c_sock != SIM_INVALID_SOCK) {
        sim_sock_close(g_i2c_sock);
        g_i2c_sock = SIM_INVALID_SOCK;
    }
    g_i2c_sock = i2c_bus_connect();
    if (g_i2c_sock != SIM_INVALID_SOCK) {
        uint8_t reg[2] = { 'R', addr };
        if (sock_send_all(g_i2c_sock, reg, 2) != 0) {
            sim_sock_close(g_i2c_sock);
            g_i2c_sock = SIM_INVALID_SOCK;
        }
    }
    i2c_unlock();
    return CH_I2C_OK;
}

void rp_hal_i2c_slave_deinit(void) {
    i2c_lock();
    sim_sock_close(g_i2c_sock);
    g_i2c_sock = SIM_INVALID_SOCK;
    i2c_unlock();
}

int rp_hal_i2c_slave_has_rx(void) {
    i2c_lock();
    if (g_i2c_sock == SIM_INVALID_SOCK) {
        i2c_unlock();
        return 0;
    }
    fd_set rfds;
    FD_ZERO(&rfds);
    FD_SET(g_i2c_sock, &rfds);
    struct timeval tv = { 0, 0 };
    int sel = select((int)g_i2c_sock + 1, &rfds, NULL, NULL, &tv);
    int has = (sel > 0 && FD_ISSET(g_i2c_sock, &rfds)) ? 1 : 0;
    i2c_unlock();
    return has;
}

int rp_hal_i2c_slave_poll_rx(uint8_t out_frame[64]) {
    sim_tone_check_timers();
    i2c_lock();
    if (g_i2c_sock == SIM_INVALID_SOCK) {
        i2c_unlock();
        return 0;
    }
    fd_set rfds;
    FD_ZERO(&rfds);
    FD_SET(g_i2c_sock, &rfds);
    struct timeval tv = { 0, 1000 }; /* 1ms non-blocking wait */
    int sel = select((int)g_i2c_sock + 1, &rfds, NULL, NULL, &tv);
    if (sel <= 0 || !FD_ISSET(g_i2c_sock, &rfds)) {
        i2c_unlock();
        return 0;
    }
    uint8_t hdr[2];
    if (sock_recv_all(g_i2c_sock, hdr, 2) != 0) {
        sim_sock_close(g_i2c_sock);
        g_i2c_sock = SIM_INVALID_SOCK;
        i2c_unlock();
        return 0;
    }
    uint8_t len = hdr[1];
    uint8_t tmp[256];
    if (len > 0 && sock_recv_all(g_i2c_sock, tmp, len) != 0) {
        sim_sock_close(g_i2c_sock);
        g_i2c_sock = SIM_INVALID_SOCK;
        i2c_unlock();
        return 0;
    }
    i2c_unlock();
    if (hdr[0] == 'X') {
        if (len == 32u || len == 64u) {
            memcpy(out_frame, tmp, len);
            return (int)len;
        }
        return -1; /* invalid frame length */
    }
    return 0;
}

void rp_hal_i2c_slave_set_tx(const uint8_t *frame, size_t len, int require_idle) {
    (void)require_idle;
    if (len != 32u && len != 64u) len = 64u;
    i2c_lock();
    if (g_i2c_sock != SIM_INVALID_SOCK) {
        uint8_t hdr[2] = { 'T', (uint8_t)len };
        if (sock_send_all(g_i2c_sock, hdr, 2) != 0 ||
            sock_send_all(g_i2c_sock, frame, len) != 0) {
            sim_sock_close(g_i2c_sock);
            g_i2c_sock = SIM_INVALID_SOCK;
        }
    }
    i2c_unlock();
}

void rp_hal_i2c_slave_set_rx_acks(const uint8_t v1_64[64],
                                  const uint8_t v2_32[32],
                                  const uint8_t v2_64[64]) {
    i2c_lock();
    if (g_i2c_sock != SIM_INVALID_SOCK) {
        uint8_t hdr[2] = { 'A', 160u };
        if (sock_send_all(g_i2c_sock, hdr, 2) != 0 ||
            sock_send_all(g_i2c_sock, v1_64, 64u) != 0 ||
            sock_send_all(g_i2c_sock, v2_32, 32u) != 0 ||
            sock_send_all(g_i2c_sock, v2_64, 64u) != 0) {
            sim_sock_close(g_i2c_sock);
            g_i2c_sock = SIM_INVALID_SOCK;
        }
    }
    i2c_unlock();
}

/* ---------------- Virtual 1.3" SPI OLED Panel (SH1106/SSD1306) ---------------- */

#if CH_HAS_LOCAL_OLED
static uint8_t g_sim_oled_fb[CH_OLED_FB_BYTES];

static void sim_oled_trace(const char *fmt, ...) {
    const char *path = getenv("SOFIA_SIM_OLED_TRACE");
    if (!path || !path[0]) return;
    FILE *f = fopen(path, "a");
    if (!f) return;
    va_list ap;
    va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fputc('\n', f);
    fclose(f);
}

static uint32_t sim_oled_lit_pixels(void) {
    uint32_t cnt = 0u;
    for (size_t i = 0; i < CH_OLED_FB_BYTES; i++) {
        uint8_t b = g_sim_oled_fb[i];
        while (b) { cnt += (b & 1u); b >>= 1; }
    }
    return cnt;
}

int rp_hal_oled_hw_init(void) {
    memset(g_sim_oled_fb, 0, sizeof(g_sim_oled_fb));
    sim_oled_trace("INIT spi_hz=%u col_off=%u", (unsigned)CH_OLED_SPI_HZ, (unsigned)CH_OLED_COL_OFFSET);
    return 0;
}
void rp_hal_oled_hw_set_power(int on) {
    sim_oled_trace("POWER %d", on ? 1 : 0);
}
void rp_hal_oled_hw_set_contrast(uint8_t contrast) {
    sim_oled_trace("CONTRAST %u", (unsigned)contrast);
}
void rp_hal_oled_hw_set_invert(int inv) {
    sim_oled_trace("INVERT %d", inv ? 1 : 0);
}
void rp_hal_oled_hw_set_rotation(int rot180) {
    sim_oled_trace("ROT %d", rot180 ? 180 : 0);
}
void rp_hal_oled_hw_send_page(uint8_t page, const uint8_t data[128]) {
    if (page >= CH_OLED_PAGES) return;
    memcpy(g_sim_oled_fb + (size_t)page * CH_OLED_WIDTH, data, CH_OLED_WIDTH);
    uint32_t crc = rp_crc32(g_sim_oled_fb, CH_OLED_FB_BYTES);
    sim_oled_trace("PAGE p=%u crc=0x%08X lit=%u frames=%u",
                   (unsigned)page, (unsigned)crc, (unsigned)sim_oled_lit_pixels(),
                   (unsigned)chaino_oled_frame_count());
}
#else
int  rp_hal_oled_hw_init(void) { return -1; }
void rp_hal_oled_hw_set_power(int on) { (void)on; }
void rp_hal_oled_hw_set_contrast(uint8_t contrast) { (void)contrast; }
void rp_hal_oled_hw_set_invert(int inv) { (void)inv; }
void rp_hal_oled_hw_set_rotation(int rot180) { (void)rot180; }
void rp_hal_oled_hw_send_page(uint8_t page, const uint8_t data[128]) { (void)page; (void)data; }
#endif

/* ---------------- Virtual User Bus HAL (I2C0, SPI0/1, UART0/1, PIO1) ---------------- */

/* Virtual I2C0: 512B register EEPROM at 0x50 + WHO_AM_I sensor at 0x68 */
static uint8_t  g_sim_i2c0_open = 0;
static uint32_t g_sim_i2c0_hz = RP_I2C0_DEF_HZ;
static uint8_t  g_sim_i2c0_eeprom[512];
static uint16_t g_sim_i2c0_reg = 0;
static int      g_sim_i2c0_fault_armed = 0;

int rp_hal_user_i2c_open(uint32_t sda, uint32_t scl, uint32_t req_hz, uint32_t *out_actual_hz) {
    (void)sda; (void)scl;
    g_sim_i2c0_open = 1;
    g_sim_i2c0_hz = req_hz;
    g_sim_i2c0_reg = 0;
    for (size_t i = 0; i < sizeof(g_sim_i2c0_eeprom); i++) g_sim_i2c0_eeprom[i] = (uint8_t)(i & 0xFFu);
    const char *flt = getenv("SOFIA_SIM_I2C0_FAULT");
    g_sim_i2c0_fault_armed = (flt && flt[0]) ? 1 : 0;
    if (out_actual_hz) *out_actual_hz = g_sim_i2c0_hz;
    return CH_I2C_OK;
}

int rp_hal_user_i2c_set_freq(uint32_t req_hz, uint32_t *out_actual_hz) {
    if (!g_sim_i2c0_open) return CH_I2C_ERR_BUS;
    g_sim_i2c0_hz = req_hz;
    if (out_actual_hz) *out_actual_hz = g_sim_i2c0_hz;
    return CH_I2C_OK;
}

void rp_hal_user_i2c_close(uint32_t sda, uint32_t scl) {
    (void)sda; (void)scl;
    g_sim_i2c0_open = 0;
}

int rp_hal_user_i2c_write(uint8_t addr, const uint8_t *data, size_t len, int nostop, uint32_t timeout_us) {
    (void)nostop; (void)timeout_us;
    if (!g_sim_i2c0_open) return CH_I2C_ERR_BUS;
    if (g_sim_i2c0_fault_armed) {
        const char *flt = getenv("SOFIA_SIM_I2C0_FAULT");
        g_sim_i2c0_fault_armed = 0;
        if (flt && strcmp(flt, "timeout") == 0) return CH_I2C_ERR_TIMEOUT;
        if (flt && strcmp(flt, "partial") == 0) return (len > 1u) ? (int)(len / 2u) : 0;
    }
    if (addr == 0x50u) {
        if (len >= 1u) {
            g_sim_i2c0_reg = data[0];
            for (size_t i = 1u; i < len; i++) {
                g_sim_i2c0_eeprom[(g_sim_i2c0_reg + (i - 1u)) & 511u] = data[i];
            }
        }
        return (int)len;
    }
    if (addr == 0x68u) {
        if (len >= 1u) g_sim_i2c0_reg = data[0];
        return (int)len;
    }
    return CH_I2C_ERR_NACK;
}

int rp_hal_user_i2c_read(uint8_t addr, uint8_t *out, size_t len, int nostop, uint32_t timeout_us) {
    (void)nostop; (void)timeout_us;
    if (!g_sim_i2c0_open) return CH_I2C_ERR_BUS;
    if (addr == 0x50u) {
        for (size_t i = 0; i < len; i++) {
            out[i] = g_sim_i2c0_eeprom[(g_sim_i2c0_reg + i) & 511u];
        }
        g_sim_i2c0_reg = (uint16_t)((g_sim_i2c0_reg + len) & 511u);
        return (int)len;
    }
    if (addr == 0x68u) {
        for (size_t i = 0; i < len; i++) {
            out[i] = ((g_sim_i2c0_reg + i) == 0x75u) ? 0x68u : 0x00u;
        }
        return (int)len;
    }
    return CH_I2C_ERR_NACK;
}

int rp_hal_user_i2c_recover(uint32_t sda, uint32_t scl, uint32_t baud_hz, uint32_t *out_actual_hz) {
    (void)sda; (void)scl;
    g_sim_i2c0_hz = baud_hz;
    if (out_actual_hz) *out_actual_hz = g_sim_i2c0_hz;
    return CH_I2C_OK;
}

/* Virtual SPI0/SPI1: loopback + RP2040 125MHz divider bounds */
static uint8_t  g_sim_spi_open[2];
static uint32_t g_sim_spi_hz[2];

uint32_t rp_hal_spi_min_hz(void) { return 2000u; }
uint32_t rp_hal_spi_max_hz(void) { return 25000000u; }

int rp_hal_spi_open(uint8_t inst, uint32_t sck, int32_t mosi, int32_t miso,
                    uint32_t req_hz, uint8_t mode, uint32_t *out_actual_hz) {
    (void)sck; (void)mosi; (void)miso;
    if (inst > 1u || mode > 3u) return -1;
    g_sim_spi_open[inst] = 1;
    g_sim_spi_hz[inst] = req_hz;
    if (out_actual_hz) *out_actual_hz = req_hz;
    return 0;
}

int rp_hal_spi_set_freq(uint8_t inst, uint32_t req_hz, uint32_t *out_actual_hz) {
    if (inst > 1u || !g_sim_spi_open[inst]) return -1;
    g_sim_spi_hz[inst] = req_hz;
    if (out_actual_hz) *out_actual_hz = req_hz;
    return 0;
}

int rp_hal_spi_transfer(uint8_t inst, const uint8_t *tx, uint8_t *rx, size_t len, uint8_t fill_byte) {
    if (inst > 1u || !g_sim_spi_open[inst]) return -1;
    size_t off = 0;
    while (off < len) {
        if (rp_hal_stop_requested()) return -2;
        size_t chunk = len - off;
        if (chunk > RP_SPI_CHUNK_BYTES) chunk = RP_SPI_CHUNK_BYTES;
        if (rx) {
            if (tx) memcpy(rx + off, tx + off, chunk);
            else memset(rx + off, fill_byte, chunk);
        }
        off += chunk;
    }
    return 0;
}

void rp_hal_spi_close(uint8_t inst, uint32_t sck, int32_t mosi, int32_t miso) {
    (void)sck; (void)mosi; (void)miso;
    if (inst <= 1u) g_sim_spi_open[inst] = 0;
}

/* Virtual UART0/UART1: 512B RX ring buffer with TX->RX loopback */
typedef struct SimUartState {
    uint8_t  open;
    uint32_t baud;
    int32_t  rx_pin;
    uint8_t  buf[RP_UART_RING_CAP];
    uint32_t head;
    uint32_t tail;
    rp_UartErrors err;
} SimUartState;

static SimUartState g_sim_uart[2];

int rp_hal_uart_open(uint8_t inst, int32_t tx, int32_t rx, uint32_t req_baud, uint32_t *out_actual_baud) {
    (void)tx;
    if (inst > 1u) return -1;
    memset(&g_sim_uart[inst], 0, sizeof g_sim_uart[inst]);
    g_sim_uart[inst].open = 1;
    g_sim_uart[inst].baud = req_baud;
    g_sim_uart[inst].rx_pin = rx;
    if (out_actual_baud) *out_actual_baud = req_baud;
    return 0;
}

int rp_hal_uart_set_baud(uint8_t inst, uint32_t req_baud, uint32_t *out_actual_baud) {
    if (inst > 1u || !g_sim_uart[inst].open) return -1;
    g_sim_uart[inst].baud = req_baud;
    if (out_actual_baud) *out_actual_baud = req_baud;
    return 0;
}

int rp_hal_uart_write_byte_poll(uint8_t inst, uint8_t b, uint32_t timeout_ms) {
    (void)timeout_ms;
    if (inst > 1u || !g_sim_uart[inst].open) return -1;
    if (rp_hal_stop_requested()) return -2;
    SimUartState *u = &g_sim_uart[inst];
    if (u->rx_pin >= 0) {
        uint32_t next = (u->head + 1u) & (RP_UART_RING_CAP - 1u);
        if (next == u->tail) {
            u->err.overflow++;
        } else {
            u->buf[u->head] = b;
            u->head = next;
        }
    }
    return 0;
}

int rp_hal_uart_tx_flush(uint8_t inst, uint32_t timeout_ms) {
    (void)timeout_ms;
    if (inst > 1u || !g_sim_uart[inst].open) return -1;
    if (rp_hal_stop_requested()) return -2;
    return 0;
}

size_t rp_hal_uart_rx_available(uint8_t inst) {
    if (inst > 1u || !g_sim_uart[inst].open) return 0u;
    return (size_t)((g_sim_uart[inst].head - g_sim_uart[inst].tail) & (RP_UART_RING_CAP - 1u));
}

int rp_hal_uart_rx_peek(uint8_t inst, size_t offset, uint8_t *out_byte) {
    if (inst > 1u || !g_sim_uart[inst].open || !out_byte) return 0;
    size_t avail = rp_hal_uart_rx_available(inst);
    if (offset >= avail) return 0;
    uint32_t idx = (g_sim_uart[inst].tail + (uint32_t)offset) & (RP_UART_RING_CAP - 1u);
    *out_byte = g_sim_uart[inst].buf[idx];
    return 1;
}

int rp_hal_uart_rx_pop(uint8_t inst, uint8_t *out_byte) {
    if (inst > 1u || !g_sim_uart[inst].open || !out_byte) return 0;
    SimUartState *u = &g_sim_uart[inst];
    if (u->tail == u->head) return 0;
    *out_byte = u->buf[u->tail];
    u->tail = (u->tail + 1u) & (RP_UART_RING_CAP - 1u);
    return 1;
}

void rp_hal_uart_rx_clear(uint8_t inst) {
    if (inst <= 1u) g_sim_uart[inst].tail = g_sim_uart[inst].head;
}

void rp_hal_uart_get_errors(uint8_t inst, rp_UartErrors *out_err, int clear) {
    if (inst > 1u || !out_err) return;
    *out_err = g_sim_uart[inst].err;
    if (clear) memset(&g_sim_uart[inst].err, 0, sizeof g_sim_uart[inst].err);
}

void rp_hal_uart_close(uint8_t inst, int32_t tx, int32_t rx) {
    (void)tx; (void)rx;
    if (inst <= 1u) memset(&g_sim_uart[inst], 0, sizeof g_sim_uart[inst]);
}

/* Virtual PIO1: 4 SMs, 32-word instruction memory allocator + dedup + FIFO simulation */
typedef struct SimPioProg {
    uint8_t  active;
    uint8_t  len;
    uint8_t  offset;
    uint8_t  refcount;
    uint16_t insns[RP_PIO_MAX_INSNS];
} SimPioProg;

typedef struct SimPioSm {
    uint8_t  claimed;
    uint8_t  running;
    uint8_t  fifo_join;
    uint8_t  tx_cap;
    uint8_t  rx_cap;
    uint8_t  tx_head, tx_tail, tx_cnt;
    uint8_t  rx_head, rx_tail, rx_cnt;
    uint32_t tx_fifo[8];
    uint32_t rx_fifo[8];
    double   actual_hz;
} SimPioSm;

static SimPioProg g_sim_pio_progs[RP_PIO_MAX_SLOTS];
static SimPioSm   g_sim_pio_sms[RP_PIO_MAX_SLOTS];
static uint32_t   g_sim_pio_imem_mask = 0u; /* 32-bit occupancy bitmask */

static void sim_pio_trace(const char *fmt, ...) {
    const char *path = getenv("SOFIA_SIM_PIO_TRACE");
    if (!path || !path[0]) return;
    FILE *f = fopen(path, "a");
    if (!f) return;
    va_list ap;
    va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fputc('\n', f);
    fclose(f);
}

uint32_t rp_hal_pio_sys_hz(void) { return 125000000u; }

static int sim_pio_calc_hz(double req_hz, double *out_actual) {
    uint32_t sys = rp_hal_pio_sys_hz();
    double min_hz = (double)sys / 65536.0;
    if (req_hz < min_hz || req_hz > (double)sys) return -1;
    uint64_t div256 = (uint64_t)(((double)sys / req_hz) * 256.0 + 0.5);
    if (div256 < 256u) div256 = 256u;
    if (div256 > 65536ull * 256ull) div256 = 65536ull * 256ull;
    if (out_actual) *out_actual = ((double)sys * 256.0) / (double)div256;
    return 0;
}

int rp_hal_pio_open(const rp_PioConfig *cfg, int *out_sm, uint8_t *out_offset,
                    uint8_t *out_prog_slot, double *out_actual_hz, char *err, size_t err_cap) {
    if (!cfg || !cfg->insns || cfg->len < 1u || cfg->len > RP_PIO_MAX_INSNS) {
        if (err && err_cap) snprintf(err, err_cap, "PIO program length must be 1..%u", (unsigned)RP_PIO_MAX_INSNS);
        return -1;
    }
    double actual_hz = 0.0;
    if (sim_pio_calc_hz(cfg->freq_hz, &actual_hz) != 0) {
        if (err && err_cap) snprintf(err, err_cap, "PIO frequency out of hardware range");
        return -1;
    }
    int sm = -1;
    for (int i = 0; i < (int)RP_PIO_MAX_SLOTS; i++) {
        if (!g_sim_pio_sms[i].claimed) { sm = i; break; }
    }
    if (sm < 0) {
        if (err && err_cap) snprintf(err, err_cap, "no free PIO1 state machine available (max 4)");
        return -1;
    }

    int pslot = -1;
    for (int i = 0; i < (int)RP_PIO_MAX_SLOTS; i++) {
        if (g_sim_pio_progs[i].active && g_sim_pio_progs[i].len == cfg->len &&
            memcmp(g_sim_pio_progs[i].insns, cfg->insns, (size_t)cfg->len * sizeof(uint16_t)) == 0) {
            pslot = i;
            g_sim_pio_progs[i].refcount++;
            break;
        }
    }
    if (pslot < 0) {
        for (int i = 0; i < (int)RP_PIO_MAX_SLOTS; i++) {
            if (!g_sim_pio_progs[i].active) { pslot = i; break; }
        }
        if (pslot < 0) {
            if (err && err_cap) snprintf(err, err_cap, "no free PIO1 program slot");
            return -1;
        }
        uint32_t need_mask = (1u << cfg->len) - 1u;
        int found_off = -1;
        for (int off = 32 - (int)cfg->len; off >= 0; off--) {
            if ((g_sim_pio_imem_mask & (need_mask << (uint32_t)off)) == 0u) {
                found_off = off;
                break;
            }
        }
        if (found_off < 0) {
            if (err && err_cap) snprintf(err, err_cap, "insufficient PIO1 instruction memory (32-word limit)");
            return -1;
        }
        g_sim_pio_imem_mask |= (need_mask << (uint32_t)found_off);
        g_sim_pio_progs[pslot].active = 1;
        g_sim_pio_progs[pslot].len = cfg->len;
        g_sim_pio_progs[pslot].offset = (uint8_t)found_off;
        g_sim_pio_progs[pslot].refcount = 1;
        memcpy(g_sim_pio_progs[pslot].insns, cfg->insns, (size_t)cfg->len * sizeof(uint16_t));
    }

    SimPioSm *s = &g_sim_pio_sms[sm];
    memset(s, 0, sizeof *s);
    s->claimed = 1;
    s->running = 0;
    s->fifo_join = cfg->fifo_join;
    s->tx_cap = (cfg->fifo_join == RP_PIO_FIFO_TX) ? 8u : (cfg->fifo_join == RP_PIO_FIFO_RX ? 0u : 4u);
    s->rx_cap = (cfg->fifo_join == RP_PIO_FIFO_RX) ? 8u : (cfg->fifo_join == RP_PIO_FIFO_TX ? 0u : 4u);
    s->actual_hz = actual_hz;

    if (out_sm) *out_sm = sm;
    if (out_offset) *out_offset = g_sim_pio_progs[pslot].offset;
    if (out_prog_slot) *out_prog_slot = (uint8_t)pslot;
    if (out_actual_hz) *out_actual_hz = actual_hz;
    return 0;
}

static void sim_pio_drain_tx(SimPioSm *s, int sm) {
    while (s->running && s->tx_cnt > 0u) {
        uint32_t w = s->tx_fifo[s->tx_tail];
        s->tx_tail = (uint8_t)((s->tx_tail + 1u) & 7u);
        s->tx_cnt--;
        sim_pio_trace("SM%d TX 0x%08X", sm, (unsigned)w);
        if (s->fifo_join == RP_PIO_FIFO_NONE && s->rx_cnt < s->rx_cap) {
            s->rx_fifo[s->rx_head] = w;
            s->rx_head = (uint8_t)((s->rx_head + 1u) & 7u);
            s->rx_cnt++;
        }
    }
}

void rp_hal_pio_start(int sm) {
    if (sm >= 0 && sm < (int)RP_PIO_MAX_SLOTS && g_sim_pio_sms[sm].claimed) {
        g_sim_pio_sms[sm].running = 1;
        sim_pio_drain_tx(&g_sim_pio_sms[sm], sm);
    }
}

void rp_hal_pio_stop(int sm) {
    if (sm >= 0 && sm < (int)RP_PIO_MAX_SLOTS) g_sim_pio_sms[sm].running = 0;
}

void rp_hal_pio_restart(int sm, uint8_t offset, uint8_t entry) {
    (void)offset; (void)entry;
    rp_hal_pio_clear_fifos(sm);
}

int rp_hal_pio_set_freq(int sm, double req_hz, double *out_actual_hz) {
    if (sm < 0 || sm >= (int)RP_PIO_MAX_SLOTS || !g_sim_pio_sms[sm].claimed) return -1;
    double actual = 0.0;
    if (sim_pio_calc_hz(req_hz, &actual) != 0) return -1;
    g_sim_pio_sms[sm].actual_hz = actual;
    if (out_actual_hz) *out_actual_hz = actual;
    return 0;
}

int rp_hal_pio_put(int sm, uint32_t word, uint32_t timeout_ms) {
    if (sm < 0 || sm >= (int)RP_PIO_MAX_SLOTS || !g_sim_pio_sms[sm].claimed) return -1;
    SimPioSm *s = &g_sim_pio_sms[sm];
    uint64_t deadline = rp_hal_micros() + (uint64_t)timeout_ms * 1000u;
    uint64_t wait0 = 0;
    while (s->tx_cnt >= s->tx_cap) {
        if (rp_hal_stop_requested()) return -2;
        uint64_t now = rp_hal_micros();
        if (now >= deadline) return -1;
        if (!wait0) wait0 = now;
        else if (timeout_ms >= 500u && now - wait0 >= 50000u) {
            rp_host_keepalive_one();
        }
        rp_hal_sleep_ms_step(1u);
    }
    s->tx_fifo[s->tx_head] = word;
    s->tx_head = (uint8_t)((s->tx_head + 1u) & 7u);
    s->tx_cnt++;
    sim_pio_drain_tx(s, sm);
    return 0;
}

int rp_hal_pio_put_all(int sm, const uint32_t *words, size_t count, uint32_t timeout_ms) {
    if (sm < 0 || sm >= (int)RP_PIO_MAX_SLOTS || !g_sim_pio_sms[sm].claimed || (!words && count > 0))
        return -1;
    SimPioSm *s = &g_sim_pio_sms[sm];
    uint64_t deadline = rp_hal_micros() + (uint64_t)timeout_ms * 1000u;
    for (size_t i = 0; i < count; i++) {
        uint64_t wait0 = 0; /* reset per word: matches rp_hal_pico.c single-deadline + >=50ms stall rule */
        while (s->tx_cnt >= s->tx_cap) {
            if (rp_hal_stop_requested()) return -2;
            uint64_t now = rp_hal_micros();
            if (now >= deadline) return -1;
            if (!wait0) wait0 = now;
            else if (timeout_ms >= 500u && now - wait0 >= 50000u) {
                rp_host_keepalive_one();
            }
            rp_hal_sleep_ms_step(1u);
        }
        s->tx_fifo[s->tx_head] = words[i];
        s->tx_head = (uint8_t)((s->tx_head + 1u) & 7u);
        s->tx_cnt++;
        sim_pio_drain_tx(s, sm);
    }
    return 0;
}

int rp_hal_pio_get(int sm, uint32_t *out_word, uint32_t timeout_ms) {
    if (sm < 0 || sm >= (int)RP_PIO_MAX_SLOTS || !g_sim_pio_sms[sm].claimed || !out_word) return -1;
    SimPioSm *s = &g_sim_pio_sms[sm];
    uint64_t deadline = rp_hal_micros() + (uint64_t)timeout_ms * 1000u;
    uint64_t wait0 = 0;
    while (s->rx_cnt == 0u) {
        if (rp_hal_stop_requested()) return -2;
        uint64_t now = rp_hal_micros();
        if (now >= deadline) return -1;
        if (!wait0) wait0 = now;
        else if (timeout_ms >= 500u && now - wait0 >= 50000u) {
            rp_host_keepalive_one();
        }
        rp_hal_sleep_ms_step(1u);
    }
    *out_word = s->rx_fifo[s->rx_tail];
    s->rx_tail = (uint8_t)((s->rx_tail + 1u) & 7u);
    s->rx_cnt--;
    return 0;
}

int rp_hal_pio_wait_tx_empty(int sm, uint32_t timeout_ms) {
    if (sm < 0 || sm >= (int)RP_PIO_MAX_SLOTS || !g_sim_pio_sms[sm].claimed) return -1;
    SimPioSm *s = &g_sim_pio_sms[sm];
    uint64_t deadline = rp_hal_micros() + (uint64_t)timeout_ms * 1000u;
    while (s->tx_cnt > 0u) {
        if (rp_hal_stop_requested()) return -2;
        if (timeout_ms >= 500u) rp_host_keepalive_one();
        if (rp_hal_micros() >= deadline) return -1;
        rp_hal_sleep_ms_step(1u);
    }
    return 0;
}

uint8_t rp_hal_pio_tx_level(int sm) {
    return (sm >= 0 && sm < (int)RP_PIO_MAX_SLOTS) ? g_sim_pio_sms[sm].tx_cnt : 0u;
}

uint8_t rp_hal_pio_rx_level(int sm) {
    return (sm >= 0 && sm < (int)RP_PIO_MAX_SLOTS) ? g_sim_pio_sms[sm].rx_cnt : 0u;
}

void rp_hal_pio_clear_fifos(int sm) {
    if (sm >= 0 && sm < (int)RP_PIO_MAX_SLOTS) {
        g_sim_pio_sms[sm].tx_head = g_sim_pio_sms[sm].tx_tail = g_sim_pio_sms[sm].tx_cnt = 0;
        g_sim_pio_sms[sm].rx_head = g_sim_pio_sms[sm].rx_tail = g_sim_pio_sms[sm].rx_cnt = 0;
    }
}

void rp_hal_pio_exec(int sm, uint16_t insn) {
    if (sm >= 0 && sm < (int)RP_PIO_MAX_SLOTS && g_sim_pio_sms[sm].claimed) {
        sim_pio_trace("SM%d EXEC 0x%04X", sm, (unsigned)insn);
    }
}

void rp_hal_pio_close(int sm, uint8_t prog_slot, uint32_t out_pin_mask) {
    (void)out_pin_mask;
    if (sm >= 0 && sm < (int)RP_PIO_MAX_SLOTS) {
        memset(&g_sim_pio_sms[sm], 0, sizeof g_sim_pio_sms[sm]);
    }
    if (prog_slot < RP_PIO_MAX_SLOTS && g_sim_pio_progs[prog_slot].active) {
        if (g_sim_pio_progs[prog_slot].refcount > 0u) g_sim_pio_progs[prog_slot].refcount--;
        if (g_sim_pio_progs[prog_slot].refcount == 0u) {
            uint32_t mask = (1u << g_sim_pio_progs[prog_slot].len) - 1u;
            g_sim_pio_imem_mask &= ~(mask << g_sim_pio_progs[prog_slot].offset);
            memset(&g_sim_pio_progs[prog_slot], 0, sizeof g_sim_pio_progs[prog_slot]);
        }
    }
}

/* PC transport and platform adapters */
static uint32_t vm_enter(void) { vm_lock(); return 0; }
static void vm_leave(uint32_t key) { (void)key; vm_unlock(); }
static uint32_t platform_ms(void) { return (uint32_t)(plat_micros() / 1000u); }
static int platform_eof(void) { return g_eof; }
static uint16_t platform_stack_used(int core) { (void)core; return 0; }
static uint32_t platform_fault(int index) { (void)index; return 0; }
static void platform_start(void) {}
static void platform_finish(uint8_t kind, uint32_t ms) { (void)kind; (void)ms; }
static void core1_send_hostlist(uint8_t seq);
static void core1_send_frame(uint8_t type, uint8_t seq, const uint8_t *payload, uint16_t len);
#include "rp_session.inc"

static void core1_send_frame(uint8_t type, uint8_t seq, const uint8_t *payload, uint16_t len) {
    uint8_t wire[RP_PROTO_COBS_MAX];
    size_t wlen = rp_frame_encode(type, seq, payload, len, wire);
    tx_lock();
    fwrite(wire, 1, wlen, stdout);
    fflush(stdout);
    tx_unlock();
}

static rp_CmdQueue g_resp_queue;
static void flush_stdout_ring(void) {
    rp_Frame frame;
    while (rp_output_next(&g_resp_queue, &g_stdout_ring, 1, &frame))
        core1_send_frame(frame.type, frame.seq, frame.payload, frame.len);
}

static void core1_send_hostlist(uint8_t seq) {
    size_t off = 0;
    const size_t chunk_max = RP_PROTO_MAX_PAYLOAD - 4u;
    while (off < g_hostlist_len) {
        uint8_t p[RP_PROTO_MAX_PAYLOAD];
        size_t take = g_hostlist_len - off;
        if (take > chunk_max) take = chunk_max;
        rp_put_u16(p + 0, (uint16_t)off);
        rp_put_u16(p + 2, (uint16_t)g_hostlist_len);
        memcpy(p + 4, g_hostlist_cache + off, take);
        core1_send_frame(RP_PKT_HOSTLIST_CHUNK, seq, p, (uint16_t)(4u + take));
        off += take;
    }
}

/* ---------------- Core 1 thread: COBS RX over stdin ---------------- */

static void core1_rx_loop(void) {
    rp_RxParser rx;
    rp_Frame frame;
    int ch;
    rp_rx_init(&rx);
    while ((ch = fgetc(stdin)) != EOF) {
        if (rp_rx_feed(&rx, (uint8_t)ch, &frame) != 1)
            continue;
        receive_command(&frame);
    }
    g_eof = 1;
    vm_trigger_stop_locked(1);
}

#ifdef _WIN32
static DWORD WINAPI core1_thread(LPVOID arg) { (void)arg; core1_rx_loop(); return 0; }
#else
static void *core1_thread(void *arg) { (void)arg; core1_rx_loop(); return NULL; }
#endif

/* ---------------- Core 0: Sofia VM runner ---------------- */

static int g_standalone_mode = 0;

static void vm_write_cb(void *ud, const char *s, size_t n) {
    (void)ud;
    if (g_standalone_mode) {
        fwrite(s, 1, n, stdout);
        fflush(stdout);
    } else {
        rp_txring_write(&g_stdout_ring, s, n, 1);
        flush_stdout_ring();
    }
}

static void core0_post_frame(uint8_t type, uint8_t seq, const uint8_t *data, uint16_t len) {
    rp_Frame frame = { .type = type, .seq = seq, .len = len };
    memcpy(frame.payload, data, len);
    if (!rp_cmdq_push(&g_resp_queue, &frame)) {
        uint32_t cur = __atomic_load_n(&g_post_errors, __ATOMIC_RELAXED);
        __atomic_store_n(&g_post_errors, cur + 1u, __ATOMIC_RELAXED);
    }
    flush_stdout_ring();
}
#include "rp_runtime.inc"
static void platform_bootsel(uint8_t seq) {
    send_nack(RP_PKT_BOOTSEL, seq, 0xFFu, "BOOTSEL requires hardware");
}
#include "rp_command.inc"

int main(int argc, char **argv) {
    const char *flash_file = NULL;

    plat_init();
    rp_host_set_fw_version(RP_FW_VERSION);

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--flash") == 0 && i + 1 < argc) {
            flash_file = argv[++i];
        } else if (strcmp(argv[i], "--standalone-boot") == 0) {
            g_standalone_mode = 1;
        } else if (strcmp(argv[i], "--role") == 0 && i + 1 < argc) {
            const char *r = argv[++i];
            if (strcmp(r, "slave") == 0) g_board_role = CH_ROLE_SLAVE;
            else g_board_role = CH_ROLE_MASTER;
        } else if (strcmp(argv[i], "--addr") == 0 && i + 1 < argc) {
            g_sim_addr_override = (int)strtol(argv[++i], NULL, 0);
        } else if (strcmp(argv[i], "--i2c-bus") == 0 && i + 1 < argc) {
            snprintf(g_i2c_bus_spec, sizeof(g_i2c_bus_spec), "%s", argv[++i]);
        } else if (strcmp(argv[i], "--board-id") == 0 && i + 1 < argc) {
            snprintf(g_sim_board_id_str, sizeof(g_sim_board_id_str), "%-16.16s", argv[++i]);
        }
    }

    flash_sim_load(flash_file);
    uint8_t loaded_addr = rp_cfg_load_addr();
    g_chain_addr = (g_sim_addr_override >= (int)CH_I2C_ADDR_MIN && g_sim_addr_override <= (int)CH_I2C_ADDR_MAX)
                       ? (uint8_t)g_sim_addr_override
                       : loaded_addr;

    rp_txring_init(&g_stdout_ring);
    rp_cmdq_init(&g_cmd_queue);
    rp_cmdq_init(&g_resp_queue);
    rp_hal_board_id(g_board_id);

    rp_pool_init(&g_vm_pool, g_vm_arena, sizeof g_vm_arena);
    int hl_rc = rp_host_build_hostlist_cache(rp_alloc_cb, &g_vm_pool,
                                             g_hostlist_cache, sizeof g_hostlist_cache,
                                             &g_hostlist_len, &g_host_api_hash);
    if (hl_rc != 0) {
        fprintf(stderr, "sim_chaino: failed to build hostlist cache (rc=%d, used=%u, peak=%u)\n",
                hl_rc, (unsigned)g_vm_pool.used, (unsigned)g_vm_pool.peak);
        return 1;
    }

    if (g_board_role == CH_ROLE_SLAVE) {
        g_board_state = RP_STATE_SLAVE;
        chaino_oled_boot_init(g_chain_addr, 1);
        chaino_slave_init(g_chain_addr, RP_FW_VERSION);
    } else {
        const char *sim_safe = getenv("SOFIA_SIM_SAFE");
        if (sim_safe && sim_safe[0] && strcmp(sim_safe, "0") != 0)
            g_board_state = RP_STATE_SAFE;
        chaino_oled_boot_init(g_chain_addr, 0);
        chaino_master_init(CH_I2C_DEFAULT_HZ);
        const char *force_v1 = getenv("SOFIA_SIM_FORCE_V1");
        if (force_v1 && force_v1[0] && strcmp(force_v1, "0") != 0)
            chaino_master_set_node_v2(0u, 0);
        chaino_master_cleanup_all_slaves();
    }

    if (g_standalone_mode) {
        rp_SlotInfo slot;
        if (!rp_flash_find_best_slot(g_host_api_hash, &slot)) {
            fprintf(stderr, "sim_chaino: no valid autorun slot in flash\n");
            return 2;
        }
        int s_rc = run_slot(&slot);
        const char *sp = getenv("SOFIA_SIM_I2C_STATS");
        if (sp && sp[0] && g_board_role != CH_ROLE_SLAVE) {
            ch_I2cStats st;
            chaino_master_get_stats(&st);
            FILE *sf = fopen(sp, "w");
            if (sf) {
                fprintf(sf, "{\"rpc_ok\":%u,\"rpc_err\":%u,\"writes\":%u,\"reads\":%u,"
                            "\"first_read_ok\":%u,\"received_polls\":%u,\"busy_polls\":%u,"
                            "\"crc_retries\":%u,\"retransmits\":%u,\"bus_recovers\":%u,"
                            "\"v2_short_rpcs\":%u,\"v2_long_rpcs\":%u,\"v1_rpcs\":%u,"
                            "\"bytes_tx\":%llu,\"bytes_rx\":%llu,\"total_us\":%llu,\"max_us\":%u}\n",
                        st.rpc_ok, st.rpc_err, st.writes, st.reads,
                        st.first_read_ok, st.received_polls, st.busy_polls,
                        st.crc_retries, st.retransmits, st.bus_recovers,
                        st.v2_short_rpcs, st.v2_long_rpcs, st.v1_rpcs,
                        (unsigned long long)st.bytes_tx, (unsigned long long)st.bytes_rx,
                        (unsigned long long)st.total_us, st.max_us);
                fclose(sf);
            }
        }
        return s_rc;
    }

    {
#ifdef _WIN32
        HANDLE th = CreateThread(NULL, 0, core1_thread, NULL, 0, NULL);
#else
        pthread_t th;
        pthread_create(&th, NULL, core1_thread, NULL);
#endif
        while (!g_eof) {
            if (g_board_role == CH_ROLE_SLAVE) {
                chaino_slave_poll();
                rp_runtime_sample(NULL);
                chaino_oled_service(rp_hal_micros());
            }
            sim_tone_check_timers();
            rp_Frame cmd;
            if (rp_cmdq_pop(&g_cmd_queue, &cmd))
                handle_command(&cmd);
            else if (g_board_role != CH_ROLE_SLAVE)
                plat_sleep_ms(2);
        }
#ifdef _WIN32
        WaitForSingleObject(th, INFINITE);
        CloseHandle(th);
#else
        pthread_join(th, NULL);
#endif
    }
    {
        const char *sp = getenv("SOFIA_SIM_I2C_STATS");
        if (sp && sp[0] && g_board_role != CH_ROLE_SLAVE) {
            ch_I2cStats st;
            chaino_master_get_stats(&st);
            FILE *sf = fopen(sp, "w");
            if (sf) {
                fprintf(sf, "{\"rpc_ok\":%u,\"rpc_err\":%u,\"writes\":%u,\"reads\":%u,"
                            "\"first_read_ok\":%u,\"received_polls\":%u,\"busy_polls\":%u,"
                            "\"crc_retries\":%u,\"retransmits\":%u,\"bus_recovers\":%u,"
                            "\"v2_short_rpcs\":%u,\"v2_long_rpcs\":%u,\"v1_rpcs\":%u,"
                            "\"bytes_tx\":%llu,\"bytes_rx\":%llu,\"total_us\":%llu,\"max_us\":%u}\n",
                        st.rpc_ok, st.rpc_err, st.writes, st.reads,
                        st.first_read_ok, st.received_polls, st.busy_polls,
                        st.crc_retries, st.retransmits, st.bus_recovers,
                        st.v2_short_rpcs, st.v2_long_rpcs, st.v1_rpcs,
                        (unsigned long long)st.bytes_tx, (unsigned long long)st.bytes_rx,
                        (unsigned long long)st.total_us, st.max_us);
                fclose(sf);
            }
        }
    }
    return 0;
}
