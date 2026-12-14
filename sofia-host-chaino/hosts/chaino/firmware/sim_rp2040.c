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

static volatile uint8_t g_stop_flag = 0;
static volatile int g_eof = 0;
static int g_led_state = 0;
static uint8_t g_sim_role = CH_ROLE_MASTER;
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
int rp_hal_stop_requested(void) { return g_stop_flag != 0; }
void rp_hal_sleep_ms_step(uint32_t ms) {
    uint64_t end = plat_micros() + (uint64_t)ms * 1000u;
    while (!g_stop_flag && plat_micros() < end) {
        sim_tone_check_timers();
        uint64_t rem = end - plat_micros();
        if (rem > 2000u)
            plat_sleep_ms(1);
        else
            plat_sleep_ms(0); /* yield without 15.6ms Windows tick quantization */
    }
    sim_tone_check_timers();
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

void rp_hal_led(int on) { g_led_state = on ? 1 : 0; }
void rp_hal_led_restore(void) { g_led_state = 0; }
int rp_hal_read_role(void) { return (int)g_sim_role; }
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
int rp_hal_gpio_irq_enable(uint32_t pin, int enable) {
    if (pin >= 30u) return -1;
    g_gpio_irq[pin] = enable ? 1u : 0u;
    if (enable) {
        const char *pulse = getenv("SOFIA_SIM_PIN_PULSE");
        if (pulse && pulse[0] && (uint32_t)atoi(pulse) == pin) {
            uint32_t next = (g_ev_head + 1u) & 63u;
            if (next != g_ev_tail) {
                g_ev_ring[g_ev_head].pin = (uint8_t)pin;
                g_ev_ring[g_ev_head].events = RP_EDGE_FALL;
                g_ev_ring[g_ev_head].level = 0u;
                g_ev_ring[g_ev_head].pad = 0u;
                g_ev_ring[g_ev_head].gen = g_isr_pin_gen[pin];
                g_ev_head = next;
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
    if (hdr[0] == 'X' && len == 64u) {
        memcpy(out_frame, tmp, 64u);
        return 1;
    }
    return 0;
}

void rp_hal_i2c_slave_set_tx(const uint8_t frame[64]) {
    i2c_lock();
    if (g_i2c_sock != SIM_INVALID_SOCK) {
        uint8_t hdr[2] = { 'T', 64u };
        if (sock_send_all(g_i2c_sock, hdr, 2) != 0 ||
            sock_send_all(g_i2c_sock, frame, 64u) != 0) {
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

/* ---------------- Dual-core Shared State ---------------- */

static uint8_t g_vm_arena[RP_VM_POOL_BYTES];
static rp_Pool g_vm_pool;
static char g_hostlist_cache[RP_HOSTLIST_CAP];
static size_t g_hostlist_len = 0;
static uint32_t g_host_api_hash = 0;
static char g_board_id[17];

static volatile uint8_t g_board_state = RP_STATE_IDLE;
static volatile uint32_t g_stop_epoch = 0;
static volatile uint32_t g_run_start_epoch = 0;
static volatile uint8_t g_run_has_epoch = 0;
static volatile uint8_t g_run_pending = 0;
static volatile int8_t g_active_slot = -1;
static volatile uint32_t g_last_mem_used = 0;
static volatile uint32_t g_last_mem_peak = 0;
static sf_State *volatile g_active_vm = NULL;

static rp_TxRing g_stdout_ring;
static rp_CmdQueue g_cmd_queue;
static rp_UploadCtx g_upload;

static void vm_set_active(sf_State *S) {
    vm_lock();
    g_active_vm = S;
    if (S != NULL && (g_stop_flag || (g_run_has_epoch && g_stop_epoch != g_run_start_epoch))) {
        g_stop_flag = 1;
        sf_request_stop(S);
    }
    vm_unlock();
}

static void vm_trigger_stop_locked(int force_flag) {
    vm_lock();
    g_stop_epoch++;
    if (force_flag || g_board_state == RP_STATE_RUNNING || g_run_pending) {
        g_stop_flag = 1;
        if (g_active_vm != NULL)
            sf_request_stop(g_active_vm);
    }
    vm_unlock();
}

static void vm_clear_stop_idle_locked(void) {
    vm_lock();
    if (!g_eof && (!g_run_pending || (g_run_has_epoch && g_stop_epoch == g_run_start_epoch))) {
        g_stop_flag = 0;
    }
    vm_unlock();
}

static void send_frame_now(uint8_t type, uint8_t seq, const uint8_t *payload, uint16_t len) {
    uint8_t wire[RP_PROTO_COBS_MAX];
    size_t wlen = rp_frame_encode(type, seq, payload, len, wire);
    tx_lock();
    fwrite(wire, 1, wlen, stdout);
    fflush(stdout);
    tx_unlock();
}

static void flush_stdout_ring(void) {
    uint8_t buf[RP_PROTO_MAX_PAYLOAD];
    int had_drop = 0;
    size_t n = rp_txring_read(&g_stdout_ring, buf + 1, sizeof(buf) - 1, &had_drop);
    if (n > 0) {
        buf[0] = (uint8_t)(had_drop ? 1u : 0u);
        send_frame_now(RP_PKT_STDOUT, 0, buf, (uint16_t)(1u + n));
    }
}

static size_t sim_append_tlv_str(uint8_t *buf, size_t pos, size_t cap, uint8_t tag, const char *s) {
    size_t n = strlen(s);
    if (pos + 2u + n > cap) return pos;
    buf[pos++] = tag;
    buf[pos++] = (uint8_t)n;
    memcpy(buf + pos, s, n);
    return pos + n;
}

static size_t sim_append_tlv_u8(uint8_t *buf, size_t pos, size_t cap, uint8_t tag, uint8_t v) {
    if (pos + 3u > cap) return pos;
    buf[pos++] = tag;
    buf[pos++] = 1u;
    buf[pos++] = v;
    return pos;
}

static void send_info(uint8_t seq, uint8_t hello_flags) {
    uint8_t p[160];
    size_t vlen = strlen(RP_FW_VERSION);
    rp_put_u16(p + 0, RP_SFC_FORMAT_VER);
    p[2] = g_board_state;
    p[3] = (uint8_t)g_active_slot;
    rp_put_u32(p + 4, RP_VM_POOL_BYTES);
    rp_put_u32(p + 8, RP_MAX_LOADABLE_SFC);
    rp_put_u32(p + 12, RP_SLOT_MAX_SFC);
    rp_put_u32(p + 16, g_host_api_hash);
    rp_put_u32(p + 20, 0);
    rp_put_u32(p + 24, 0);
    memcpy(p + 28, g_board_id, 16);
    memcpy(p + 44, RP_FW_VERSION, vlen);
    size_t pos = 44u + vlen;

    if ((hello_flags & RP_HELLO_FLAG_INFO_EXT) != 0u && pos < sizeof(p)) {
        p[pos++] = 0x00u;
        pos = sim_append_tlv_str(p, pos, sizeof(p), 0x01u, "chaino");
        pos = sim_append_tlv_str(p, pos, sizeof(p), 0x02u, "rp2040");
        pos = sim_append_tlv_str(p, pos, sizeof(p), 0x03u, CH_BOARD_NAME);
        pos = sim_append_tlv_u8(p, pos, sizeof(p),  0x04u, 2u);
        pos = sim_append_tlv_u8(p, pos, sizeof(p),  0x05u, g_sim_role);
        pos = sim_append_tlv_u8(p, pos, sizeof(p),  0x06u, g_chain_addr);
        pos = sim_append_tlv_u8(p, pos, sizeof(p),  0x07u, rp_cfg_get_saved_addr());
    }
    send_frame_now(RP_PKT_INFO, seq, p, (uint16_t)pos);
}

static void send_hostlist(uint8_t seq) {
    size_t off = 0;
    const size_t chunk_max = RP_PROTO_MAX_PAYLOAD - 4u;
    while (off < g_hostlist_len) {
        uint8_t p[RP_PROTO_MAX_PAYLOAD];
        size_t take = g_hostlist_len - off;
        if (take > chunk_max) take = chunk_max;
        rp_put_u16(p + 0, (uint16_t)off);
        rp_put_u16(p + 2, (uint16_t)g_hostlist_len);
        memcpy(p + 4, g_hostlist_cache + off, take);
        send_frame_now(RP_PKT_HOSTLIST_CHUNK, seq, p, (uint16_t)(4u + take));
        off += take;
    }
}

static void send_ack(uint8_t req_type, uint8_t seq, uint8_t code) {
    uint8_t p[2] = { req_type, code };
    send_frame_now(RP_PKT_ACK, seq, p, 2);
}

static void send_nack(uint8_t req_type, uint8_t seq, uint8_t code, const char *msg) {
    uint8_t p[160];
    size_t mlen = msg != NULL ? strlen(msg) : 0;
    if (mlen > sizeof(p) - 2) mlen = sizeof(p) - 2;
    p[0] = req_type;
    p[1] = code;
    if (mlen > 0) memcpy(p + 2, msg, mlen);
    send_frame_now(RP_PKT_NACK, seq, p, (uint16_t)(2u + mlen));
}

static void send_status(uint8_t state, int8_t slot, const char *msg) {
    uint8_t p[160];
    size_t mlen = msg != NULL ? strlen(msg) : 0;
    if (mlen > sizeof(p) - 10) mlen = sizeof(p) - 10;
    p[0] = state;
    p[1] = (uint8_t)slot;
    rp_put_u32(p + 2, g_last_mem_used);
    rp_put_u32(p + 6, g_last_mem_peak);
    if (mlen > 0) memcpy(p + 10, msg, mlen);
    send_frame_now(RP_PKT_STATUS, 0, p, (uint16_t)(10u + mlen));
}

static void send_error(uint8_t kind, const char *msg, size_t mlen) {
    uint8_t p[RP_PROTO_MAX_PAYLOAD];
    if (mlen > sizeof(p) - 1) mlen = sizeof(p) - 1;
    p[0] = kind;
    if (mlen > 0 && msg != NULL) memcpy(p + 1, msg, mlen);
    send_frame_now(RP_PKT_ERROR, 0, p, (uint16_t)(1u + mlen));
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
        if (frame.type == RP_PKT_HELLO) {
            uint8_t flags = (frame.len >= 1) ? frame.payload[0] : 0u;
            send_info(frame.seq, flags);
        } else if (frame.type == RP_PKT_GET_HOSTLIST) {
            send_hostlist(frame.seq);
        } else if (frame.type == RP_PKT_STOP) {
            vm_trigger_stop_locked(1);
            while (!rp_cmdq_push(&g_cmd_queue, &frame))
                plat_sleep_ms(1);
        } else if ((g_board_state == RP_STATE_RUNNING || g_run_pending) &&
                   (frame.type == RP_PKT_CHAIN_SCAN ||
                    frame.type == RP_PKT_CHAIN_SET_ADDR ||
                    frame.type == RP_PKT_ERASE_SLOT ||
                    frame.type == RP_PKT_RUN)) {
            send_nack(frame.type, frame.seq, 0xFBu, "board is busy running a program; stop it first");
        } else {
            if (frame.type == RP_PKT_RUN && g_sim_role != CH_ROLE_SLAVE) {
                vm_lock();
                g_run_start_epoch = g_stop_epoch;
                g_run_has_epoch = 1;
                g_run_pending = 1;
                vm_unlock();
            } else if (frame.type == RP_PKT_UPLOAD_BEGIN || frame.type == RP_PKT_BOOTSEL) {
                vm_trigger_stop_locked(0);
            }
            while (!rp_cmdq_push(&g_cmd_queue, &frame))
                plat_sleep_ms(1);
        }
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

static void sim_write_cb(void *ud, const char *s, size_t n) {
    (void)ud;
    if (g_standalone_mode) {
        fwrite(s, 1, n, stdout);
        fflush(stdout);
    } else {
        rp_txring_write(&g_stdout_ring, s, n, 1);
        flush_stdout_ring();
    }
}

static int run_slot(const rp_SlotInfo *slot) {
    sf_State *S;
    int rc;

    vm_lock();
    if (g_run_has_epoch && g_stop_epoch != g_run_start_epoch) {
        g_stop_flag = 1;
    } else if (!g_eof) {
        g_stop_flag = 0;
    }
    g_active_slot = (int8_t)slot->slot_index;
    g_board_state = RP_STATE_RUNNING;
    vm_unlock();

    rp_host_reset();
    rp_pool_init(&g_vm_pool, g_vm_arena, sizeof g_vm_arena);
    S = sf_newstate(rp_alloc_cb, &g_vm_pool);
    if (S == NULL) {
        vm_lock();
        g_board_state = RP_STATE_OOM;
        g_run_pending = 0;
        g_run_has_epoch = 0;
        if (!g_eof) g_stop_flag = 0;
        vm_unlock();
        if (!g_standalone_mode) send_error(RP_ERR_LOAD_OOM, "failed to allocate VM state", 27);
        return 1;
    }

    sf_setwrite(S, sim_write_cb, NULL);
    if (rp_host_register(S) != SF_OK) {
        sf_close(S);
        vm_lock();
        g_board_state = RP_STATE_ERROR;
        g_run_pending = 0;
        g_run_has_epoch = 0;
        if (!g_eof) g_stop_flag = 0;
        vm_unlock();
        return 1;
    }

    vm_set_active(S);
    if (!g_standalone_mode)
        send_status(RP_STATE_RUNNING, g_active_slot, "running");

    /* BUG-09: sf_runbytecode() clears S->stop_req on entry, so if STOP already arrived
       while RUN was queued or initializing, short-circuit immediately without running bytecode. */
    int pre_stopped = 0;
    vm_lock();
    if (g_stop_flag || (g_run_has_epoch && g_stop_epoch != g_run_start_epoch)) {
        g_stop_flag = 1;
        pre_stopped = 1;
    }
    vm_unlock();

    rc = pre_stopped ? SF_ERROR : sf_runbytecode(S, slot->xip_body, slot->hdr.sfc_size);
    flush_stdout_ring();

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
        final_state = RP_STATE_IDLE;
        status_msg = "finished";
    } else if (pre_stopped || sf_stopped(S)) {
        final_state = RP_STATE_IDLE;
        err_kind = RP_ERR_STOPPED;
        snprintf(err_copy, sizeof(err_copy), "program stopped by host");
        err_len = strlen(err_copy);
        status_msg = "stopped";
    } else {
        size_t elen = 0;
        const char *emsg = sf_errormsg(S, &elen);
        err_kind = (strstr(emsg, "not enough memory") != NULL) ? RP_ERR_LOAD_OOM : RP_ERR_RUNTIME;
        final_state = (err_kind == RP_ERR_LOAD_OOM) ? RP_STATE_OOM : RP_STATE_ERROR;
        err_len = elen >= sizeof(err_copy) ? sizeof(err_copy) - 1u : elen;
        if (err_len > 0) memcpy(err_copy, emsg, err_len);
        err_copy[err_len] = '\0';
        status_msg = "error";
    }

    g_board_state = final_state;
    sf_close(S);

    char cleanup_warn[128];
    if (rp_host_reset_ex(cleanup_warn, sizeof(cleanup_warn)) > 0 && cleanup_warn[0]) {
        if (g_standalone_mode) fprintf(stderr, "%s\n", cleanup_warn);
        else send_error(RP_ERR_CLEANUP, cleanup_warn, strlen(cleanup_warn));
    }
    if (err_kind != 0) {
        if (g_standalone_mode) fprintf(stderr, "ERROR: %s\n", err_copy);
        else send_error(err_kind, err_copy, err_len);
    }
    vm_lock();
    g_run_pending = 0;
    g_run_has_epoch = 0;
    if (!g_eof) g_stop_flag = 0;
    vm_unlock();
    if (!g_standalone_mode) {
        send_status(final_state, g_active_slot, status_msg);
    }
    return rc == SF_OK ? 0 : 1;
}

static void handle_command(const rp_Frame *cmd) {
    if (g_sim_role == CH_ROLE_SLAVE) {
        if (cmd->type == RP_PKT_UPLOAD_BEGIN || cmd->type == RP_PKT_UPLOAD_CHUNK ||
            cmd->type == RP_PKT_UPLOAD_COMMIT || cmd->type == RP_PKT_RUN ||
            cmd->type == RP_PKT_ERASE_SLOT || cmd->type == RP_PKT_CHAIN_SCAN) {
            send_nack(cmd->type, cmd->seq, 0x10u,
                      "board is in SLAVE mode; switch M/S to M and reset");
            return;
        }
    }

    switch (cmd->type) {
    case RP_PKT_STOP:
        vm_clear_stop_idle_locked();
        if (g_sim_role == CH_ROLE_SLAVE) {
            chaino_slave_reset_session();
            chaino_oled_flush(rp_hal_micros());
        } else {
            g_board_state = RP_STATE_IDLE;
        }
        send_ack(RP_PKT_STOP, cmd->seq, 0);
        break;

    case RP_PKT_UPLOAD_BEGIN: {
        uint32_t sfc_size, sfc_crc;
        uint16_t sfc_ver, flags;
        int rc;
        vm_clear_stop_idle_locked();
        if (cmd->len < 12) {
            send_nack(RP_PKT_UPLOAD_BEGIN, cmd->seq, 1, "bad payload length");
            break;
        }
        sfc_size = rp_get_u32(cmd->payload + 0);
        sfc_crc  = rp_get_u32(cmd->payload + 4);
        sfc_ver  = rp_get_u16(cmd->payload + 8);
        flags    = rp_get_u16(cmd->payload + 10);
        if (sfc_size > RP_MAX_LOADABLE_SFC) {
            send_nack(RP_PKT_UPLOAD_BEGIN, cmd->seq, 2, "sfc exceeds max_loadable_sfc_bytes");
            break;
        }
        rc = rp_upload_begin(&g_upload, sfc_size, sfc_crc, sfc_ver, flags, g_host_api_hash);
        if (rc != 0)
            send_nack(RP_PKT_UPLOAD_BEGIN, cmd->seq, (uint8_t)(-rc), "upload begin rejected");
        else
            send_ack(RP_PKT_UPLOAD_BEGIN, cmd->seq, (uint8_t)g_upload.target_slot);
        break;
    }

    case RP_PKT_UPLOAD_CHUNK: {
        uint32_t off;
        int rc;
        if (cmd->len < 4) {
            vm_clear_stop_idle_locked();
            send_nack(RP_PKT_UPLOAD_CHUNK, cmd->seq, 1, "short chunk");
            break;
        }
        off = rp_get_u32(cmd->payload + 0);
        rc = rp_upload_chunk(&g_upload, off, cmd->payload + 4, (size_t)(cmd->len - 4u));
        if (rc != 0) {
            vm_clear_stop_idle_locked();
            send_nack(RP_PKT_UPLOAD_CHUNK, cmd->seq, (uint8_t)(-rc), "chunk write failed");
        } else {
            send_ack(RP_PKT_UPLOAD_CHUNK, cmd->seq, 0);
        }
        break;
    }

    case RP_PKT_UPLOAD_COMMIT: {
        rp_SlotInfo info;
        int rc = rp_upload_commit(&g_upload, &info);
        vm_clear_stop_idle_locked();
        if (rc != 0) {
            send_nack(RP_PKT_UPLOAD_COMMIT, cmd->seq, (uint8_t)(-rc), "commit/CRC verify failed");
        } else {
            g_active_slot = (int8_t)info.slot_index;
            send_ack(RP_PKT_UPLOAD_COMMIT, cmd->seq, (uint8_t)info.slot_index);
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
            vm_lock();
            g_run_pending = 0;
            g_run_has_epoch = 0;
            vm_unlock();
            send_nack(RP_PKT_RUN, cmd->seq, 1, "no valid bytecode slot");
            break;
        }
        g_board_state = RP_STATE_RUNNING;
        send_ack(RP_PKT_RUN, cmd->seq, (uint8_t)slot.slot_index);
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
            send_nack(RP_PKT_ERASE_SLOT, cmd->seq, 1, "erase failed");
        else
            send_ack(RP_PKT_ERASE_SLOT, cmd->seq, 0);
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
        send_frame_now(RP_PKT_CHAIN_RESULT, cmd->seq, p, (uint16_t)pos);
        break;
    }

    case RP_PKT_CHAIN_SET_ADDR: {
        if (cmd->len < 2) {
            send_nack(RP_PKT_CHAIN_SET_ADDR, cmd->seq, 1, "bad payload length");
            break;
        }
        uint8_t target = cmd->payload[0];
        uint8_t new_addr = cmd->payload[1];
        if (new_addr < CH_I2C_ADDR_MIN || new_addr > CH_I2C_ADDR_MAX) {
            send_nack(RP_PKT_CHAIN_SET_ADDR, cmd->seq, 2, "address out of range (0x08..0x77)");
            break;
        }
        if (target == 0u) {
            if (rp_cfg_save_addr(new_addr) != 0) {
                send_nack(RP_PKT_CHAIN_SET_ADDR, cmd->seq, 3, "flash config save failed");
            } else {
                /* BUG-08: active g_chain_addr remains unchanged until reboot; TLV 0x07 reports saved addr */
                send_ack(RP_PKT_CHAIN_SET_ADDR, cmd->seq, new_addr);
            }
        } else {
            if (target < CH_I2C_ADDR_MIN || target > CH_I2C_ADDR_MAX) {
                send_nack(RP_PKT_CHAIN_SET_ADDR, cmd->seq, 2,
                          "target address out of range (0 or 0x08..0x77)");
                break;
            }
            if (g_sim_role == CH_ROLE_SLAVE) {
                send_nack(RP_PKT_CHAIN_SET_ADDR, cmd->seq, 0x10u,
                          "slave can only set its own address (target=0)");
                break;
            }
            uint8_t pl[1] = { new_addr };
            ch_Frame resp;
            char err[128];
            if (chaino_master_rpc(target, CH_OP_SET_ADDR, 0u, pl, 1, &resp, 500u,
                                  err, sizeof(err)) != 0) {
                send_nack(RP_PKT_CHAIN_SET_ADDR, cmd->seq, 4, err);
            } else {
                send_ack(RP_PKT_CHAIN_SET_ADDR, cmd->seq, new_addr);
            }
        }
        break;
    }

    default:
        send_nack(cmd->type, cmd->seq, 0xFFu, "unknown command");
        break;
    }
}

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
            if (strcmp(r, "slave") == 0) g_sim_role = CH_ROLE_SLAVE;
            else g_sim_role = CH_ROLE_MASTER;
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

    if (g_sim_role == CH_ROLE_SLAVE) {
        g_board_state = RP_STATE_SLAVE;
        chaino_oled_boot_init(g_chain_addr, 1);
        chaino_slave_init(g_chain_addr, RP_FW_VERSION);
    } else {
        chaino_oled_boot_init(g_chain_addr, 0);
        chaino_master_init(CH_I2C_DEFAULT_HZ);
        chaino_master_cleanup_all_slaves();
    }

    if (g_standalone_mode) {
        rp_SlotInfo slot;
        if (!rp_flash_find_best_slot(g_host_api_hash, &slot)) {
            fprintf(stderr, "sim_chaino: no valid autorun slot in flash\n");
            return 2;
        }
        return run_slot(&slot);
    }

    {
#ifdef _WIN32
        HANDLE th = CreateThread(NULL, 0, core1_thread, NULL, 0, NULL);
#else
        pthread_t th;
        pthread_create(&th, NULL, core1_thread, NULL);
#endif
        while (!g_eof) {
            if (g_sim_role == CH_ROLE_SLAVE) {
                chaino_slave_poll();
                chaino_oled_service(rp_hal_micros());
            }
            sim_tone_check_timers();
            rp_Frame cmd;
            if (rp_cmdq_pop(&g_cmd_queue, &cmd))
                handle_command(&cmd);
            else if (g_sim_role != CH_ROLE_SLAVE)
                plat_sleep_ms(2);
        }
#ifdef _WIN32
        WaitForSingleObject(th, INFINITE);
        CloseHandle(th);
#else
        pthread_join(th, NULL);
#endif
    }
    return 0;
}
