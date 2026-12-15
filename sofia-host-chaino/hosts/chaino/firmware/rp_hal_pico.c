/* Pico SDK Hardware Abstraction Layer implementation for Chaino RP2040 firmware
   (Pin, Adc[GP26..28 or GP26..29], Pwm, Tone, Neopixel, I2C1 Master/Slave, Flash Slot & Config A/B). */
#include <stdio.h>
#include <string.h>
#include "pico/stdlib.h"
#include "pico/flash.h"
#include "pico/rand.h"
#include "pico/time.h"
#include "pico/unique_id.h"
#include "hardware/adc.h"
#include "hardware/clocks.h"
#include "hardware/flash.h"
#include "hardware/gpio.h"
#include "hardware/i2c.h"
#include "hardware/irq.h"
#include "hardware/pio.h"
#include "hardware/pwm.h"
#include "hardware/spi.h"
#include "hardware/structs/i2c.h"
#include "hardware/structs/uart.h"
#include "hardware/sync.h"
#include "hardware/timer.h"
#include "hardware/uart.h"

#ifdef CYW43_WL_GPIO_LED_PIN
#include "pico/cyw43_arch.h"
#endif

#include "chaino_oled_engine.h"
#include "rp_hal.h"
#include "rp_seed.h"
#include "rp_host.h"

extern volatile uint8_t g_rp_stop_flag;

/* Lock-free SPSC ring buffer for GPIO IRQ events (ISR producer -> Core 0 consumer, valid cap = 63) */
#define PIN_EV_CAP 64u
static rp_PinEvent g_ev_ring[PIN_EV_CAP];
static volatile uint32_t g_ev_head = 0;
static volatile uint32_t g_ev_tail = 0;
static volatile uint32_t g_ev_drops = 0;
static volatile uint32_t g_isr_pin_gen[30];

static void gpio_irq_cb(uint gpio, uint32_t events) {
    uint32_t head = g_ev_head;
    uint32_t next = (head + 1u) & (PIN_EV_CAP - 1u);
    if (gpio >= 30u)
        return;
    if (next == g_ev_tail) {
        g_ev_drops++;
        return; /* never block inside ISR */
    }
    g_ev_ring[head].pin = (uint8_t)gpio;
    g_ev_ring[head].events = (uint8_t)(events & (GPIO_IRQ_EDGE_RISE | GPIO_IRQ_EDGE_FALL));
    g_ev_ring[head].level = gpio_get(gpio) ? 1u : 0u;
    g_ev_ring[head].pad = 0;
    g_ev_ring[head].gen = g_isr_pin_gen[gpio];
    __dmb();
    g_ev_head = next;
}

uint32_t rp2040_seed(void) {
    return get_rand_32();
}

uint64_t rp_hal_millis(void) {
    return time_us_64() / 1000u;
}

uint64_t rp_hal_micros(void) {
    return time_us_64();
}

void rp_hal_sleep_us_step(uint32_t us) {
    uint64_t end = time_us_64() + (uint64_t)us;
    while (!rp_hal_stop_requested() && time_us_64() < end) {
#if CH_HAS_LOCAL_OLED
        chaino_oled_service(time_us_64());
#endif
        tight_loop_contents();
        uint64_t now = time_us_64();
        if (now < end) {
            uint64_t rem = end - now;
            if (rem > 1000u)
                sleep_us(500);
            else if (rem > 50u)
                sleep_us((uint32_t)(rem / 2u));
        }
    }
}

void rp_hal_sleep_ms_step(uint32_t ms) {
    rp_hal_sleep_us_step(ms * 1000u);
}

void rp_hal_delay_ms_raw(uint32_t ms) {
    if (ms > 0u)
        sleep_ms(ms);
}

void rp_hal_delay_us_raw(uint32_t us) {
    if (us > 0u)
        sleep_us(us);
}

uint32_t rp_hal_rand32(void) {
    return get_rand_32();
}

static volatile uint8_t g_exit_active = 0;
static volatile uint8_t g_exit_timed_out = 0;
static uint64_t g_exit_deadline_us;
static alarm_id_t g_exit_alarm_id = -1;

typedef struct sf_State sf_State;
extern void sf_request_stop(sf_State *S);

static int64_t exit_hook_alarm_cb(alarm_id_t id, void *user_data) {
    (void)id;
    g_exit_timed_out = 1;
    if (user_data != NULL) {
        sf_request_stop((sf_State *)user_data);
    }
    return 0;
}

void rp_hal_begin_exit_hooks(void *vm_state, uint32_t budget_ms) {
    g_exit_timed_out = 0;
    g_exit_deadline_us = time_us_64() + (uint64_t)budget_ms * 1000u;
    g_exit_active = 1;
    __dmb();
    if (budget_ms > 0u) {
        g_exit_alarm_id = add_alarm_in_ms(budget_ms, exit_hook_alarm_cb, vm_state, true);
    }
}

void rp_hal_end_exit_hooks(void) {
    if (g_exit_alarm_id >= 0) {
        cancel_alarm(g_exit_alarm_id);
        g_exit_alarm_id = -1;
    }
    g_exit_active = 0;
    g_exit_timed_out = 0;
    __dmb();
}

int rp_hal_stop_requested(void) {
    if (g_exit_active)
        /* The monotonic deadline also covers an exhausted SDK alarm pool. */
        return g_exit_timed_out != 0 || time_us_64() >= g_exit_deadline_us;
    return g_rp_stop_flag != 0;
}

/* ---------------- Board LED & Role Switch ---------------- */

#ifdef CYW43_WL_GPIO_LED_PIN
static int g_cyw43_ok = 0;
void rp_hal_cyw43_mark_ready(int ok) { g_cyw43_ok = ok; }
#endif

void rp_hal_led_restore(void) {
#if !defined(CYW43_WL_GPIO_LED_PIN) && defined(PICO_DEFAULT_LED_PIN) && !CH_HAS_STATUS_NEO
    gpio_init(PICO_DEFAULT_LED_PIN);
    gpio_set_dir(PICO_DEFAULT_LED_PIN, GPIO_OUT);
    gpio_put(PICO_DEFAULT_LED_PIN, 0);
#endif
}

void rp_hal_led(int on) {
#ifdef CYW43_WL_GPIO_LED_PIN
    if (g_cyw43_ok)
        cyw43_arch_gpio_put(CYW43_WL_GPIO_LED_PIN, on ? 1 : 0);
#elif defined(PICO_DEFAULT_LED_PIN) && !CH_HAS_STATUS_NEO
    if (gpio_get_function(PICO_DEFAULT_LED_PIN) != GPIO_FUNC_SIO) {
        gpio_init(PICO_DEFAULT_LED_PIN);
        gpio_set_dir(PICO_DEFAULT_LED_PIN, GPIO_OUT);
    }
    gpio_put(PICO_DEFAULT_LED_PIN, on ? 1 : 0);
#else
    (void)on;
#endif
}

int rp_hal_read_role(void) {
#if CH_HAS_MS_SWITCH
    gpio_init(CH_PIN_MS_SWITCH);
    gpio_set_dir(CH_PIN_MS_SWITCH, GPIO_IN);
    gpio_pull_down(CH_PIN_MS_SWITCH);
    sleep_us(100);
    return gpio_get(CH_PIN_MS_SWITCH) ? CH_ROLE_SLAVE : CH_ROLE_MASTER;
#else
    return CH_ROLE_MASTER;
#endif
}

/* ---------------- ADC & Temperature ---------------- */

static void ensure_adc_init(void) {
    static int adc_ready = 0;
    if (!adc_ready) {
        adc_init();
        adc_set_temp_sensor_enabled(true);
        adc_ready = 1;
    }
}

double rp_hal_temp_c(void) {
    uint16_t raw;
    double voltage;
    ensure_adc_init();
    adc_select_input(4);
    raw = adc_read();
    voltage = (double)raw * (3.3 / 4096.0);
    return 27.0 - (voltage - 0.706) / 0.001721;
}

void rp_hal_board_id(char out_hex[17]) {
    pico_get_unique_board_id_string(out_hex, 17);
}

int rp_hal_adc_init(uint32_t pin) {
    if (pin < RP_ADC_MIN_PIN || pin > RP_ADC_MAX_PIN)
        return -1;
    ensure_adc_init();
    adc_gpio_init(pin);
    return 0;
}

void rp_hal_adc_deinit(uint32_t pin) {
    if (pin < RP_ADC_MIN_PIN || pin > RP_ADC_MAX_PIN)
        return;
    gpio_deinit(pin);
    gpio_pull_down(pin);
}

uint16_t rp_hal_adc_read_raw(uint32_t pin) {
    if (pin < RP_ADC_MIN_PIN || pin > RP_ADC_MAX_PIN)
        return 0;
    adc_select_input(pin - 26u);
    return adc_read();
}

/* ---------------- GPIO ---------------- */

int rp_hal_gpio_init(uint32_t pin, int mode, int initial_out) {
    if (pin >= 30u)
        return -1;
    gpio_init(pin);
    gpio_disable_pulls(pin);
    if (mode == RP_PIN_OUT) {
        gpio_put(pin, initial_out ? 1 : 0);
        gpio_set_dir(pin, GPIO_OUT);
    } else {
        gpio_set_dir(pin, GPIO_IN);
        if (mode == RP_PIN_IN_PULL_UP)
            gpio_pull_up(pin);
        else if (mode == RP_PIN_IN_PULL_DOWN)
            gpio_pull_down(pin);
    }
    return 0;
}

void rp_hal_gpio_deinit(uint32_t pin) {
    if (pin >= 30u)
        return;
    gpio_set_irq_enabled(pin, GPIO_IRQ_EDGE_RISE | GPIO_IRQ_EDGE_FALL, false);
    gpio_deinit(pin);
    gpio_pull_down(pin);
}

int rp_hal_gpio_read(uint32_t pin) {
    return gpio_get(pin) ? 1 : 0;
}

int rp_hal_gpio_get_out_level(uint32_t pin) {
    return gpio_get_out_level(pin) ? 1 : 0;
}

void rp_hal_gpio_write(uint32_t pin, int value) {
    gpio_put(pin, value ? 1 : 0);
}

int rp_hal_gpio_irq_enable(uint32_t pin, uint32_t edge_mask) {
    uint32_t mask = edge_mask & (GPIO_IRQ_EDGE_RISE | GPIO_IRQ_EDGE_FALL);
    if (pin >= 30u)
        return -1;
    /* Clear all edge enables first so switching e.g. BOTH -> RISING doesn't leave FALL armed */
    gpio_set_irq_enabled(pin, GPIO_IRQ_EDGE_RISE | GPIO_IRQ_EDGE_FALL, false);
    if (mask != 0u) {
        gpio_acknowledge_irq(pin, GPIO_IRQ_EDGE_RISE | GPIO_IRQ_EDGE_FALL);
        gpio_set_irq_enabled_with_callback(pin, mask, true, gpio_irq_cb);
    }
    return 0;
}

void rp_hal_gpio_set_gen(uint32_t pin, uint32_t gen) {
    if (pin < 30u) {
        g_isr_pin_gen[pin] = gen;
        __dmb();
    }
}

int rp_hal_pin_event_pop(rp_PinEvent *out) {
    uint32_t tail = g_ev_tail;
    if (tail == g_ev_head)
        return 0;
    __dmb();
    *out = g_ev_ring[tail];
    g_ev_tail = (tail + 1u) & (PIN_EV_CAP - 1u);
    return 1;
}

void rp_hal_pin_event_clear(void) {
    g_ev_tail = g_ev_head;
    g_ev_drops = 0;
}

uint32_t rp_hal_pin_event_drops(void) {
    return g_ev_drops;
}

/* ---------------- PWM ---------------- */

uint32_t rp_hal_pwm_sys_hz(void) {
    return clock_get_hz(clk_sys);
}

int rp_hal_pwm_channel_open(uint32_t pin, uint8_t slice, uint8_t chan,
                            uint32_t div16, uint16_t top, int first_on_slice) {
    if (pin >= 30u || slice >= 8u || chan > 1u)
        return -1;

    if (first_on_slice) {
        pwm_config cfg = pwm_get_default_config();
        pwm_config_set_clkdiv_int_frac(&cfg, (uint8_t)(div16 >> 4), (uint8_t)(div16 & 0xFu));
        pwm_config_set_wrap(&cfg, top);
        pwm_init(slice, &cfg, true);
        pwm_set_chan_level(slice, chan, 0);
        gpio_set_function(pin, GPIO_FUNC_PWM);
    } else {
        pwm_set_chan_level(slice, chan, 0);
        gpio_set_function(pin, GPIO_FUNC_PWM);
    }
    return 0;
}

void rp_hal_pwm_slice_set_freq(uint8_t slice, uint32_t div16, uint16_t top) {
    if (slice >= 8u)
        return;
    pwm_set_clkdiv_int_frac(slice, (uint8_t)(div16 >> 4), (uint8_t)(div16 & 0xFu));
    pwm_set_wrap(slice, top);
}

void rp_hal_pwm_channel_set_level(uint8_t slice, uint8_t chan, uint16_t level) {
    if (slice >= 8u || chan > 1u)
        return;
    pwm_set_chan_level(slice, chan, level);
}

void rp_hal_pwm_channel_close(uint32_t pin, uint8_t slice, uint8_t chan, int stop_slice) {
    if (slice < 8u && chan <= 1u)
        pwm_set_chan_level(slice, chan, 0);
    if (pin < 30u) {
        gpio_deinit(pin);
        gpio_pull_down(pin);
    }
    if (stop_slice && slice < 8u)
        pwm_set_enabled(slice, false);
}

/* ---------------- Tone (PWM slice + Core 0 hardware alarm, guaranteed LOW on stop) ---------------- */

typedef struct ToneHalSlot {
    alarm_id_t      alarm_id;
    uint32_t        pin;
    uint8_t         chan;
    uint32_t        gen;
    ch_ToneExpireFn on_expire;
} ToneHalSlot;

static ToneHalSlot g_tone_hal[8];

static int64_t tone_alarm_cb(alarm_id_t id, void *user_data) {
    uint8_t slice = (uint8_t)(uintptr_t)user_data;
    if (slice >= 8u) return 0;
    ToneHalSlot *s = &g_tone_hal[slice];
    if (s->alarm_id != id) return 0;
    s->alarm_id = 0;

    /* Force GPIO LOW before stopping PWM counter */
    if (s->pin < 30u) {
        gpio_init(s->pin);
        gpio_put(s->pin, 0);
        gpio_set_dir(s->pin, GPIO_OUT);
    }
    pwm_set_chan_level(slice, s->chan, 0);
    pwm_set_enabled(slice, false);

    if (s->on_expire) s->on_expire(slice, s->gen);
    return 0; /* one-shot */
}

int rp_hal_tone_open(uint32_t pin, uint8_t slice, uint8_t chan) {
    if (pin >= 30u || slice >= 8u || chan > 1u) return -1;
    ToneHalSlot *s = &g_tone_hal[slice];
    if (s->alarm_id > 0) {
        cancel_alarm(s->alarm_id);
        s->alarm_id = 0;
    }
    s->pin = pin;
    s->chan = chan;
    s->gen = 0;
    s->on_expire = NULL;
    gpio_init(pin);
    gpio_put(pin, 0);
    gpio_set_dir(pin, GPIO_OUT);
    return 0;
}

int rp_hal_tone_start(uint32_t pin, uint8_t slice, uint8_t chan,
                      uint32_t div16, uint16_t top, uint32_t duration_ms,
                      uint32_t gen, ch_ToneExpireFn on_expire) {
    if (pin >= 30u || slice >= 8u || chan > 1u) return -1;
    ToneHalSlot *s = &g_tone_hal[slice];

    uint32_t irq = save_and_disable_interrupts();
    if (s->alarm_id > 0) {
        cancel_alarm(s->alarm_id);
        s->alarm_id = 0;
    }
    s->pin = pin;
    s->chan = chan;
    s->gen = gen;
    s->on_expire = on_expire;
    restore_interrupts(irq);

    pwm_config cfg = pwm_get_default_config();
    pwm_config_set_clkdiv_int_frac(&cfg, (uint8_t)(div16 >> 4), (uint8_t)(div16 & 0xFu));
    pwm_config_set_wrap(&cfg, top);
    pwm_init(slice, &cfg, false);
    pwm_set_chan_level(slice, chan, (uint16_t)((uint32_t)(top + 1u) / 2u));
    gpio_set_function(pin, GPIO_FUNC_PWM);
    pwm_set_enabled(slice, true);

    if (duration_ms > 0u) {
        alarm_id_t aid = add_alarm_in_ms(duration_ms, tone_alarm_cb,
                                         (void *)(uintptr_t)slice, false);
        if (aid <= 0) {
            rp_hal_tone_stop(pin, slice, chan);
            return -1;
        }
        irq = save_and_disable_interrupts();
        s->alarm_id = aid;
        restore_interrupts(irq);
    }
    return 0;
}

void rp_hal_tone_stop(uint32_t pin, uint8_t slice, uint8_t chan) {
    if (slice < 8u) {
        ToneHalSlot *s = &g_tone_hal[slice];
        uint32_t irq = save_and_disable_interrupts();
        alarm_id_t aid = s->alarm_id;
        s->alarm_id = 0;
        s->on_expire = NULL;
        restore_interrupts(irq);
        if (aid > 0) cancel_alarm(aid);
    }
    /* Force GPIO LOW BEFORE stopping PWM so output never latches HIGH */
    if (pin < 30u) {
        gpio_init(pin);
        gpio_put(pin, 0);
        gpio_set_dir(pin, GPIO_OUT);
    }
    if (slice < 8u && chan <= 1u) {
        pwm_set_chan_level(slice, chan, 0);
        pwm_set_enabled(slice, false);
    }
}

void rp_hal_tone_close(uint32_t pin, uint8_t slice, uint8_t chan) {
    rp_hal_tone_stop(pin, slice, chan);
    if (pin < 30u) {
        gpio_deinit(pin);
        gpio_pull_down(pin);
    }
}

/* ---------------- Neopixel (PIO0 WS2812/SK6812, 5/5/9 @ 15.2 MHz) ---------------- */

static const uint16_t g_ws2812_insns[4] = {
    0x6821u,
    0x1423u,
    0x1400u,
    0xA442u,
};

static const struct pio_program g_ws2812_prog = {
    .instructions = g_ws2812_insns,
    .length = 4,
    .origin = -1,
};

static uint g_ws2812_offset = 0;
static uint8_t g_ws2812_refcount = 0;

static void neo_wait_latch(uint64_t last_end_us) {
    if (last_end_us != 0u) {
        uint64_t target = last_end_us + (uint64_t)RP_NEO_RESET_US;
        uint64_t now = time_us_64();
        if (now < target)
            sleep_us(target - now);
    }
}

int rp_hal_neopixel_open(uint32_t pin, uint8_t bpp, int *out_sm) {
    int sm;
    pio_sm_config c;
    float div;

    if (pin >= 30u || (bpp != 3u && bpp != 4u) || out_sm == NULL)
        return -1;

    sm = pio_claim_unused_sm(pio0, false);
    if (sm < 0)
        return -1;

    if (g_ws2812_refcount == 0u) {
        if (!pio_can_add_program(pio0, &g_ws2812_prog)) {
            pio_sm_unclaim(pio0, (uint)sm);
            return -1;
        }
        g_ws2812_offset = pio_add_program(pio0, &g_ws2812_prog);
    }

    pio_gpio_init(pio0, pin);
    pio_sm_set_pins_with_mask(pio0, (uint)sm, 0u, 1u << pin);
    pio_sm_set_consecutive_pindirs(pio0, (uint)sm, pin, 1u, true);

    c = pio_get_default_sm_config();
    sm_config_set_wrap(&c, g_ws2812_offset + 0u, g_ws2812_offset + 3u);
    sm_config_set_sideset(&c, 1, false, false);
    sm_config_set_sideset_pins(&c, pin);
    sm_config_set_out_shift(&c, false, true, bpp == 4u ? 32u : 24u);
    sm_config_set_fifo_join(&c, PIO_FIFO_JOIN_TX);
    div = (float)clock_get_hz(clk_sys) / 15200000.0f;
    sm_config_set_clkdiv(&c, div);

    pio_sm_init(pio0, (uint)sm, g_ws2812_offset, &c);
    pio_sm_set_enabled(pio0, (uint)sm, true);

    sleep_us(RP_NEO_RESET_US);

    g_ws2812_refcount++;
    *out_sm = sm;
    return 0;
}

void rp_hal_neopixel_send(int sm, uint8_t bpp, const uint32_t *words, uint16_t count, uint64_t *last_end_us) {
    uint16_t i;
    if (sm < 0 || words == NULL || count == 0u)
        return;
    if (last_end_us != NULL)
        neo_wait_latch(*last_end_us);

    for (i = 0; i < count; i++) {
        while (pio_sm_is_tx_fifo_full(pio0, (uint)sm))
            tight_loop_contents();
        pio_sm_put(pio0, (uint)sm, words[i]);
    }

    while (!pio_sm_is_tx_fifo_empty(pio0, (uint)sm))
        tight_loop_contents();
    sleep_us(bpp == 4u ? 48u : 38u);

    if (last_end_us != NULL)
        *last_end_us = time_us_64();
}

void rp_hal_neopixel_close(uint32_t pin, int sm, uint64_t *last_end_us) {
    if (last_end_us != NULL)
        neo_wait_latch(*last_end_us);
    if (sm >= 0) {
        pio_sm_set_enabled(pio0, (uint)sm, false);
        pio_sm_unclaim(pio0, (uint)sm);
        if (g_ws2812_refcount > 0u) {
            g_ws2812_refcount--;
            if (g_ws2812_refcount == 0u)
                pio_remove_program(pio0, &g_ws2812_prog, g_ws2812_offset);
        }
    }
    if (pin < 30u) {
        gpio_deinit(pin);
        gpio_pull_down(pin);
    }
}

void rp_hal_status_rgb(uint8_t r, uint8_t g, uint8_t b) {
#if CH_HAS_STATUS_NEO
    int sm = -1;
    if (rp_hal_neopixel_open(CH_PIN_STATUS_NEO, 3u, &sm) == 0) {
        /* Waveshare RP2040-Zero built-in WS2812 uses GRB order on GP16 */
        uint32_t word = ((uint32_t)g << 24) | ((uint32_t)r << 16) | ((uint32_t)b << 8);
        uint64_t last_end = 0;
        rp_hal_neopixel_send(sm, 3u, &word, 1u, &last_end);
        rp_hal_neopixel_close(CH_PIN_STATUS_NEO, sm, &last_end);
    }
#else
    (void)r; (void)g; (void)b;
#endif
}

/* ---------------- Chaino I2C1 Master & Slave ---------------- */

static uint32_t g_i2c_baud = CH_I2C_DEFAULT_HZ;
static int g_i2c_mode = 0; /* 0=off, 1=master, 2=slave */

int rp_hal_i2c_master_init(uint32_t baud_hz) {
    if (g_i2c_mode == 2) rp_hal_i2c_slave_deinit();
    g_i2c_baud = baud_hz ? baud_hz : CH_I2C_DEFAULT_HZ;
    i2c_init(i2c1, g_i2c_baud);
    gpio_set_function(CH_I2C_SDA_PIN, GPIO_FUNC_I2C);
    gpio_set_function(CH_I2C_SCL_PIN, GPIO_FUNC_I2C);
    gpio_pull_up(CH_I2C_SDA_PIN);
    gpio_pull_up(CH_I2C_SCL_PIN);
    g_i2c_mode = 1;
    return CH_I2C_OK;
}

void rp_hal_i2c_master_deinit(void) {
    if (g_i2c_mode == 1) {
        i2c_deinit(i2c1);
        gpio_deinit(CH_I2C_SDA_PIN);
        gpio_deinit(CH_I2C_SCL_PIN);
        g_i2c_mode = 0;
    }
}

static int map_tx_abrt_err(uint32_t src) {
    if (src & I2C_IC_TX_ABRT_SOURCE_ARB_LOST_BITS) return CH_I2C_ERR_ARB_LOST;
    if (src & I2C_IC_TX_ABRT_SOURCE_ABRT_7B_ADDR_NOACK_BITS) return CH_I2C_ERR_NACK;
    if (src & I2C_IC_TX_ABRT_SOURCE_ABRT_TXDATA_NOACK_BITS) return CH_I2C_ERR_PARTIAL;
    return CH_I2C_ERR_BUS;
}

int rp_hal_i2c_master_write(uint8_t addr, const uint8_t *data, size_t len, uint32_t timeout_us) {
    if (g_i2c_mode != 1 || len == 0u) return CH_I2C_ERR_BUS;
    i2c_hw_t *hw = i2c_get_hw(i2c1);
    uint64_t deadline = time_us_64() + (uint64_t)timeout_us;

    hw->enable = 0;
    hw->tar = addr;
    hw->enable = 1;
    (void)hw->clr_tx_abrt;
    (void)hw->clr_stop_det;

    for (size_t i = 0; i < len; i++) {
        uint32_t cmd = (uint32_t)data[i];
        if (i + 1u == len) cmd |= I2C_IC_DATA_CMD_STOP_BITS;
        while (hw->txflr >= 16u) {
            if (hw->raw_intr_stat & I2C_IC_RAW_INTR_STAT_TX_ABRT_BITS) {
                uint32_t src = hw->tx_abrt_source;
                (void)hw->clr_tx_abrt;
                return map_tx_abrt_err(src);
            }
            if (time_us_64() >= deadline) return CH_I2C_ERR_TIMEOUT;
            tight_loop_contents();
        }
        hw->data_cmd = cmd;
    }

    /* Wait for STOP_DET (or TX_ABRT) so the final byte ACK/NACK is definitely observed */
    while (1) {
        uint32_t raw = hw->raw_intr_stat;
        if (raw & I2C_IC_RAW_INTR_STAT_TX_ABRT_BITS) {
            uint32_t src = hw->tx_abrt_source;
            (void)hw->clr_tx_abrt;
            (void)hw->clr_stop_det;
            return map_tx_abrt_err(src);
        }
        if (raw & I2C_IC_RAW_INTR_STAT_STOP_DET_BITS) {
            (void)hw->clr_stop_det;
            /* Final abort check in case abort raced with STOP */
            if (hw->raw_intr_stat & I2C_IC_RAW_INTR_STAT_TX_ABRT_BITS) {
                uint32_t src = hw->tx_abrt_source;
                (void)hw->clr_tx_abrt;
                return map_tx_abrt_err(src);
            }
            return CH_I2C_OK;
        }
        if (time_us_64() >= deadline) return CH_I2C_ERR_TIMEOUT;
        tight_loop_contents();
    }
}

int rp_hal_i2c_master_read(uint8_t addr, uint8_t *out, size_t len, uint32_t timeout_us) {
    if (g_i2c_mode != 1 || len == 0u) return CH_I2C_ERR_BUS;
    i2c_hw_t *hw = i2c_get_hw(i2c1);
    uint64_t deadline = time_us_64() + (uint64_t)timeout_us;

    hw->enable = 0;
    hw->tar = addr;
    hw->enable = 1;
    (void)hw->clr_tx_abrt;
    (void)hw->clr_stop_det;
    while (hw->rxflr > 0u) (void)hw->data_cmd;

    size_t issued = 0u;
    size_t recvd = 0u;
    while (recvd < len) {
        /* Keep at most 12 reads in-flight so RX FIFO (16) never overflows */
        while (issued < len && (issued - recvd) < 12u && hw->txflr < 16u) {
            uint32_t cmd = I2C_IC_DATA_CMD_CMD_BITS;
            if (issued + 1u == len) cmd |= I2C_IC_DATA_CMD_STOP_BITS;
            hw->data_cmd = cmd;
            issued++;
        }
        while (hw->rxflr > 0u && recvd < len) {
            out[recvd++] = (uint8_t)(hw->data_cmd & 0xFFu);
        }
        if (hw->raw_intr_stat & I2C_IC_RAW_INTR_STAT_TX_ABRT_BITS) {
            uint32_t src = hw->tx_abrt_source;
            (void)hw->clr_tx_abrt;
            (void)hw->clr_stop_det;
            return map_tx_abrt_err(src);
        }
        if (recvd < len && time_us_64() >= deadline) return CH_I2C_ERR_TIMEOUT;
        if (recvd < len) tight_loop_contents();
    }
    (void)hw->clr_stop_det;
    return CH_I2C_OK;
}

int rp_hal_i2c_master_recover(void) {
    /* NXP UM10204 §3.1.16 9-clock open-drain bus clear */
    i2c_deinit(i2c1);
    g_i2c_mode = 0;

    gpio_init(CH_I2C_SDA_PIN);
    gpio_init(CH_I2C_SCL_PIN);
    gpio_set_dir(CH_I2C_SDA_PIN, GPIO_IN);
    gpio_set_dir(CH_I2C_SCL_PIN, GPIO_IN);
    gpio_pull_up(CH_I2C_SDA_PIN);
    gpio_pull_up(CH_I2C_SCL_PIN);

    /* Wait up to 2ms for SCL to release */
    uint64_t t0 = time_us_64();
    while (!gpio_get(CH_I2C_SCL_PIN)) {
        if (time_us_64() - t0 > 2000u) return CH_I2C_ERR_BUS;
        sleep_us(20);
    }

    /* Pulse SCL up to 9 times if SDA is held LOW */
    for (int i = 0; i < 9 && !gpio_get(CH_I2C_SDA_PIN); i++) {
        gpio_put(CH_I2C_SCL_PIN, 0);
        gpio_set_dir(CH_I2C_SCL_PIN, GPIO_OUT);
        sleep_us(6);
        gpio_set_dir(CH_I2C_SCL_PIN, GPIO_IN);
        sleep_us(6);
    }

    /* Generate STOP condition: SDA LOW -> SCL HIGH -> SDA HIGH */
    gpio_put(CH_I2C_SDA_PIN, 0);
    gpio_set_dir(CH_I2C_SDA_PIN, GPIO_OUT);
    sleep_us(6);
    gpio_set_dir(CH_I2C_SCL_PIN, GPIO_IN);
    sleep_us(6);
    gpio_set_dir(CH_I2C_SDA_PIN, GPIO_IN);
    sleep_us(6);

    int ok = (gpio_get(CH_I2C_SDA_PIN) && gpio_get(CH_I2C_SCL_PIN));
    if (rp_hal_i2c_master_init(g_i2c_baud) != CH_I2C_OK) return CH_I2C_ERR_BUS;
    return ok ? CH_I2C_OK : CH_I2C_ERR_BUS;
}

/* Raw I2C1 slave IRQ mailbox:
   - Exact transaction-length validation (32B or 64B only; rejects 63B / 65B+ as invalid)
   - Zero-cost ISR RECEIVED constant frame publish upon RX completion
   - Strict IRQ order: TX_ABRT -> RX_FULL -> STOP/RESTART -> RD_REQ (up to 8B TX FIFO bulk fill) */
static uint8_t g_slv_rx_cur[64];
static uint8_t g_slv_rx_pos = 0;
static uint8_t g_slv_rx_active = 0;
static uint8_t g_slv_rx_overflow = 0;
static uint8_t g_slv_rx_ready[64];
static volatile int8_t  g_slv_rx_ready_len = 0; /* 32, 64, or -1 (invalid length) */
static volatile uint8_t g_slv_rx_flag = 0;

static uint8_t g_slv_tx_bufs[2][64];
static uint8_t g_slv_tx_lens[2] = { 64u, 64u };
static volatile uint8_t g_slv_tx_active = 0;
static uint8_t g_slv_tx_snap[64];
static uint8_t g_slv_tx_snap_len = 64u;
static uint8_t g_slv_tx_pos = 0;
static uint8_t g_slv_tx_in_prog = 0;

static uint8_t g_slv_ack_v1_64[64];
static uint8_t g_slv_ack_v2_32[32];
static uint8_t g_slv_ack_v2_64[64];
static uint8_t g_slv_acks_ready = 0;

static void slv_isr_publish_tx_const(const uint8_t *src, uint8_t len) {
    uint8_t next = (uint8_t)(1u - g_slv_tx_active);
    memcpy(g_slv_tx_bufs[next], src, len);
    g_slv_tx_lens[next] = len;
    __dmb();
    g_slv_tx_active = next;
}

static void slv_isr_finalize_rx(void) {
    if (!g_slv_rx_active) return;
    if (!g_slv_rx_overflow && (g_slv_rx_pos == 32u || g_slv_rx_pos == 64u)) {
        uint8_t len = g_slv_rx_pos;
        memcpy(g_slv_rx_ready, g_slv_rx_cur, len);
        g_slv_rx_ready_len = (int8_t)len;
        __dmb();
        g_slv_rx_flag = 1u;
        if (g_slv_acks_ready) {
            if (len == 32u && g_slv_rx_cur[1] == 2u) {
                slv_isr_publish_tx_const(g_slv_ack_v2_32, 32u);
            } else if (len == 64u && g_slv_rx_cur[1] == 2u) {
                slv_isr_publish_tx_const(g_slv_ack_v2_64, 64u);
            } else {
                slv_isr_publish_tx_const(g_slv_ack_v1_64, 64u);
            }
        }
    } else {
        g_slv_rx_ready_len = -1;
        __dmb();
        g_slv_rx_flag = 1u;
    }
    g_slv_rx_pos = 0;
    g_slv_rx_active = 0;
    g_slv_rx_overflow = 0;
}

static void i2c1_slave_irq_handler(void) {
    i2c_hw_t *hw = i2c_get_hw(i2c1);
    uint32_t stat = hw->intr_stat;

    /* 1. Clear TX_ABRT FIRST before refilling TX FIFO (RP2040 Datasheet §4.3.10.1.3) */
    if (stat & I2C_IC_INTR_STAT_R_TX_ABRT_BITS) {
        (void)hw->clr_tx_abrt;
        g_slv_tx_in_prog = 0;
        g_slv_tx_pos = 0;
    }

    /* 2. Drain RX FIFO using FIRST_DATA_BYTE transaction boundaries */
    if ((stat & I2C_IC_INTR_STAT_R_RX_FULL_BITS) || hw->rxflr > 0u) {
        while (hw->rxflr > 0u) {
            uint32_t cmd = hw->data_cmd;
            if (cmd & I2C_IC_DATA_CMD_FIRST_DATA_BYTE_BITS) {
                if (g_slv_rx_active) slv_isr_finalize_rx();
                g_slv_rx_pos = 0;
                g_slv_rx_overflow = 0;
                g_slv_rx_active = 1u;
            } else if (!g_slv_rx_active) {
                g_slv_rx_active = 1u;
            }
            if (g_slv_rx_pos < 64u) {
                g_slv_rx_cur[g_slv_rx_pos++] = (uint8_t)(cmd & 0xFFu);
            } else {
                g_slv_rx_overflow = 1u;
            }
        }
    }

    /* 3. Finalize RX & reset TX cursor on STOP / RESTART BEFORE handling any new RD_REQ */
    if (stat & I2C_IC_INTR_STAT_R_STOP_DET_BITS) {
        (void)hw->clr_stop_det;
        slv_isr_finalize_rx();
        g_slv_tx_in_prog = 0;
        g_slv_tx_pos = 0;
    }
    if (stat & I2C_IC_INTR_STAT_R_RESTART_DET_BITS) {
        (void)hw->clr_restart_det;
        slv_isr_finalize_rx();
        g_slv_tx_in_prog = 0;
        g_slv_tx_pos = 0;
    }

    /* 4. Feed TX snapshot on RD_REQ (up to 8B bulk push into 16-entry DW_apb_i2c TX FIFO) */
    if (stat & I2C_IC_INTR_STAT_R_RD_REQ_BITS) {
        if (!g_slv_tx_in_prog) {
            uint8_t idx = g_slv_tx_active;
            __dmb();
            uint8_t tlen = g_slv_tx_lens[idx];
            if (tlen != 32u && tlen != 64u) tlen = 64u;
            memcpy(g_slv_tx_snap, g_slv_tx_bufs[idx], tlen);
            g_slv_tx_snap_len = tlen;
            g_slv_tx_pos = 0;
            g_slv_tx_in_prog = 1;
        }
        if (g_slv_tx_pos < g_slv_tx_snap_len) {
            uint8_t pushed = 0u;
            while (pushed < 8u && hw->txflr < 12u && g_slv_tx_pos < g_slv_tx_snap_len) {
                hw->data_cmd = g_slv_tx_snap[g_slv_tx_pos++];
                pushed++;
            }
        } else {
            hw->data_cmd = 0xFFu;
        }
        (void)hw->clr_rd_req;
    }
}

int rp_hal_i2c_slave_init(uint8_t addr, uint32_t baud_hz) {
    if (g_i2c_mode == 1) rp_hal_i2c_master_deinit();
    g_i2c_baud = baud_hz ? baud_hz : CH_I2C_DEFAULT_HZ;
    memset(g_slv_rx_cur, 0, sizeof(g_slv_rx_cur));
    memset(g_slv_rx_ready, 0, sizeof(g_slv_rx_ready));
    memset(g_slv_tx_bufs, 0, sizeof(g_slv_tx_bufs));
    g_slv_tx_lens[0] = 64u;
    g_slv_tx_lens[1] = 64u;
    g_slv_rx_pos = 0;
    g_slv_rx_active = 0;
    g_slv_rx_overflow = 0;
    g_slv_rx_ready_len = 0;
    g_slv_rx_flag = 0;
    g_slv_tx_active = 0;
    g_slv_tx_snap_len = 64u;
    g_slv_tx_pos = 0;
    g_slv_tx_in_prog = 0;
    g_slv_acks_ready = 0;

    i2c_init(i2c1, g_i2c_baud);
    gpio_set_function(CH_I2C_SDA_PIN, GPIO_FUNC_I2C);
    gpio_set_function(CH_I2C_SCL_PIN, GPIO_FUNC_I2C);
    /* Slave leaves pull-ups disconnected (Master provides 4.7k pull-ups on Hana) */
    gpio_disable_pulls(CH_I2C_SDA_PIN);
    gpio_disable_pulls(CH_I2C_SCL_PIN);
    i2c_set_slave_mode(i2c1, true, addr);

    i2c_hw_t *hw = i2c_get_hw(i2c1);
    /* Disable General Call (0x00) ACK and fire STOP_DET only when THIS slave was addressed */
    hw->enable = 0;
    hw->con |= I2C_IC_CON_STOP_DET_IFADDRESSED_BITS;
    hw->ack_general_call = 0u;
    hw->enable = 1;

    hw->intr_mask = I2C_IC_INTR_MASK_M_RX_FULL_BITS |
                    I2C_IC_INTR_MASK_M_RD_REQ_BITS |
                    I2C_IC_INTR_MASK_M_TX_ABRT_BITS |
                    I2C_IC_INTR_MASK_M_STOP_DET_BITS |
                    I2C_IC_INTR_MASK_M_RESTART_DET_BITS;

    irq_set_exclusive_handler(I2C1_IRQ, i2c1_slave_irq_handler);
    irq_set_enabled(I2C1_IRQ, true);
    g_i2c_mode = 2;
    return CH_I2C_OK;
}

void rp_hal_i2c_slave_deinit(void) {
    if (g_i2c_mode == 2) {
        irq_set_enabled(I2C1_IRQ, false);
        irq_remove_handler(I2C1_IRQ, i2c1_slave_irq_handler);
        i2c_deinit(i2c1);
        gpio_deinit(CH_I2C_SDA_PIN);
        gpio_deinit(CH_I2C_SCL_PIN);
        g_i2c_mode = 0;
    }
}

int rp_hal_i2c_slave_has_rx(void) {
    return g_slv_rx_flag != 0;
}

int rp_hal_i2c_slave_poll_rx(uint8_t out_frame[64]) {
    if (!g_slv_rx_flag) return 0;
    uint32_t irq = save_and_disable_interrupts();
    int rlen = 0;
    if (g_slv_rx_flag) {
        rlen = (int)g_slv_rx_ready_len;
        if (rlen == 32 || rlen == 64) {
            memcpy(out_frame, g_slv_rx_ready, (size_t)rlen);
        }
        g_slv_rx_flag = 0;
        g_slv_rx_ready_len = 0;
    }
    restore_interrupts(irq);
    return rlen;
}

void rp_hal_i2c_slave_set_tx(const uint8_t *frame, size_t len, int require_idle) {
    if (len != 32u && len != 64u) len = 64u;
    uint32_t irq = save_and_disable_interrupts();
    if (require_idle && g_slv_rx_flag) {
        restore_interrupts(irq);
        return; /* Never overwrite ISR RECEIVED marker for a newer pending request */
    }
    uint8_t next = (uint8_t)(1u - g_slv_tx_active);
    memcpy(g_slv_tx_bufs[next], frame, len);
    g_slv_tx_lens[next] = (uint8_t)len;
    __dmb();
    g_slv_tx_active = next;
    restore_interrupts(irq);
}

void rp_hal_i2c_slave_set_rx_acks(const uint8_t v1_64[64],
                                  const uint8_t v2_32[32],
                                  const uint8_t v2_64[64]) {
    uint32_t irq = save_and_disable_interrupts();
    memcpy(g_slv_ack_v1_64, v1_64, 64u);
    memcpy(g_slv_ack_v2_32, v2_32, 32u);
    memcpy(g_slv_ack_v2_64, v2_64, 64u);
    __dmb();
    g_slv_acks_ready = 1u;
    restore_interrupts(irq);
}

/* ---------------- Flash (flash_safe_execute for dual-core safety) ---------------- */

typedef struct FlashEraseArg {
    uint32_t offset;
} FlashEraseArg;

typedef struct FlashProgArg {
    uint32_t offset;
    const uint8_t *data;
    size_t len;
} FlashProgArg;

static void flash_erase_cb(void *param) {
    FlashEraseArg *a = (FlashEraseArg *)param;
    flash_range_erase(a->offset, RP_FLASH_SECTOR_SIZE);
}

static void flash_prog_cb(void *param) {
    FlashProgArg *a = (FlashProgArg *)param;
    flash_range_program(a->offset, a->data, a->len);
}

const uint8_t *rp_hal_flash_xip_ptr(uint32_t flash_offset) {
    if (flash_offset >= RP_FLASH_TOTAL_BYTES)
        return NULL;
    return (const uint8_t *)(XIP_BASE + flash_offset);
}

int rp_hal_flash_erase_sector(uint32_t flash_offset) {
    FlashEraseArg a;
    if ((flash_offset & (RP_FLASH_SECTOR_SIZE - 1u)) != 0u)
        return -1;
    if (flash_offset < RP_SLOT_A_OFFSET || flash_offset + RP_FLASH_SECTOR_SIZE > RP_FLASH_TOTAL_BYTES)
        return -1;
    a.offset = flash_offset;
    return flash_safe_execute(flash_erase_cb, &a, 2000u) == PICO_OK ? 0 : -1;
}

int rp_hal_flash_program_page(uint32_t flash_offset, const uint8_t *data, size_t len) {
    FlashProgArg a;
    if ((flash_offset & (RP_FLASH_PAGE_SIZE - 1u)) != 0u)
        return -1;
    if ((len & (RP_FLASH_PAGE_SIZE - 1u)) != 0u || len == 0)
        return -1;
    if (flash_offset < RP_SLOT_A_OFFSET || flash_offset + len > RP_FLASH_TOTAL_BYTES)
        return -1;
    a.offset = flash_offset;
    a.data = data;
    a.len = len;
    return flash_safe_execute(flash_prog_cb, &a, 2000u) == PICO_OK ? 0 : -1;
}

int rp_hal_flash_cfg_erase_sector(uint32_t flash_offset) {
    FlashEraseArg a;
    if (flash_offset != RP_CFG_A_OFFSET && flash_offset != RP_CFG_B_OFFSET)
        return -1;
    a.offset = flash_offset;
    return flash_safe_execute(flash_erase_cb, &a, 2000u) == PICO_OK ? 0 : -1;
}

int rp_hal_flash_cfg_program_page(uint32_t flash_offset, const uint8_t *data, size_t len) {
    FlashProgArg a;
    if ((flash_offset & (RP_FLASH_PAGE_SIZE - 1u)) != 0u)
        return -1;
    if ((len & (RP_FLASH_PAGE_SIZE - 1u)) != 0u || len == 0)
        return -1;
    if (flash_offset < RP_CFG_A_OFFSET || flash_offset + len > RP_SLOT_A_OFFSET)
        return -1;
    a.offset = flash_offset;
    a.data = data;
    a.len = len;
    return flash_safe_execute(flash_prog_cb, &a, 2000u) == PICO_OK ? 0 : -1;
}

/* ---------------- 1.3" SPI OLED Hardware HAL (SPI0 @ 4 MHz, SH1106/SSD1306) ---------------- */

#if CH_HAS_LOCAL_OLED

static void oled_spi_cmd(const uint8_t *cmds, size_t n) {
    gpio_put(CH_OLED_SPI_DC_PIN, 0);
    gpio_put(CH_OLED_SPI_CS_PIN, 0);
    spi_write_blocking(spi0, cmds, n);
    gpio_put(CH_OLED_SPI_CS_PIN, 1);
}

static void oled_spi_data(const uint8_t *data, size_t n) {
    gpio_put(CH_OLED_SPI_DC_PIN, 1);
    gpio_put(CH_OLED_SPI_CS_PIN, 0);
    spi_write_blocking(spi0, data, n);
    gpio_put(CH_OLED_SPI_CS_PIN, 1);
}

int rp_hal_oled_hw_init(void) {
    spi_init(spi0, CH_OLED_SPI_HZ);
    spi_set_format(spi0, 8, SPI_CPOL_0, SPI_CPHA_0, SPI_MSB_FIRST);
    gpio_set_function(CH_OLED_SPI_SCK_PIN, GPIO_FUNC_SPI);
    gpio_set_function(CH_OLED_SPI_MOSI_PIN, GPIO_FUNC_SPI);

    gpio_init(CH_OLED_SPI_CS_PIN);
    gpio_set_dir(CH_OLED_SPI_CS_PIN, GPIO_OUT);
    gpio_put(CH_OLED_SPI_CS_PIN, 1);

    gpio_init(CH_OLED_SPI_DC_PIN);
    gpio_set_dir(CH_OLED_SPI_DC_PIN, GPIO_OUT);
    gpio_put(CH_OLED_SPI_DC_PIN, 0);

    gpio_init(CH_OLED_SPI_RST_PIN);
    gpio_set_dir(CH_OLED_SPI_RST_PIN, GPIO_OUT);
    gpio_put(CH_OLED_SPI_RST_PIN, 1);
    sleep_ms(2);
    gpio_put(CH_OLED_SPI_RST_PIN, 0);
    sleep_ms(10);
    gpio_put(CH_OLED_SPI_RST_PIN, 1);
    sleep_ms(10);

    static const uint8_t init_seq[] = {
        0xAEu,       /* Display OFF */
        0xD5u, 0x80u,/* Display clock divide ratio / oscillator freq */
        0xA8u, 0x3Fu,/* Multiplex ratio = 64 */
        0xD3u, 0x00u,/* Display offset = 0 */
        0x40u,       /* Display start line = 0 */
#ifdef CH_OLED_SSD1306
        0x8Du, 0x14u,/* SSD1306 charge pump ON */
#else
        0xADu, 0x8Bu,/* SH1106 DC-DC ON */
#endif
        0xA1u,       /* Segment remap (normal 0 deg) */
        0xC8u,       /* COM scan direction remapped (normal 0 deg) */
        0xDAu, 0x12u,/* COM pins hardware config */
        0x81u, 0xCFu,/* Contrast */
        0xD9u, 0x22u,/* Pre-charge period */
        0xDBu, 0x35u,/* VCOMH deselect level */
        0xA4u,       /* Display follows RAM */
        0xA6u,       /* Normal display (not inverted) */
        0xAFu        /* Display ON */
    };
    oled_spi_cmd(init_seq, sizeof(init_seq));
    return 0;
}

void rp_hal_oled_hw_set_power(int on) {
    uint8_t c = on ? 0xAFu : 0xAEu;
    oled_spi_cmd(&c, 1);
}

void rp_hal_oled_hw_set_contrast(uint8_t contrast) {
    uint8_t c[2] = { 0x81u, contrast };
    oled_spi_cmd(c, 2);
}

void rp_hal_oled_hw_set_invert(int inv) {
    uint8_t c = inv ? 0xA7u : 0xA6u;
    oled_spi_cmd(&c, 1);
}

void rp_hal_oled_hw_set_rotation(int rot180) {
    uint8_t c[2] = { rot180 ? 0xA0u : 0xA1u, rot180 ? 0xC0u : 0xC8u };
    oled_spi_cmd(c, 2);
}

void rp_hal_oled_hw_send_page(uint8_t page, const uint8_t data[128]) {
    if (page >= CH_OLED_PAGES) return;
    uint8_t col = (uint8_t)CH_OLED_COL_OFFSET;
    uint8_t hdr[3] = {
        (uint8_t)(0xB0u | (page & 0x07u)),
        (uint8_t)(col & 0x0Fu),
        (uint8_t)(0x10u | ((col >> 4) & 0x0Fu))
    };
    oled_spi_cmd(hdr, 3);
    oled_spi_data(data, CH_OLED_WIDTH);
}

#else

int  rp_hal_oled_hw_init(void) { return -1; }
void rp_hal_oled_hw_set_power(int on) { (void)on; }
void rp_hal_oled_hw_set_contrast(uint8_t contrast) { (void)contrast; }
void rp_hal_oled_hw_set_invert(int inv) { (void)inv; }
void rp_hal_oled_hw_set_rotation(int rot180) { (void)rot180; }
void rp_hal_oled_hw_send_page(uint8_t page, const uint8_t data[128]) { (void)page; (void)data; }

#endif

/* ---------------- User I2C0 Master HAL ---------------- */

int rp_hal_user_i2c_open(uint32_t sda, uint32_t scl, uint32_t req_hz, uint32_t *out_actual_hz) {
    if (sda >= 30u || scl >= 30u) return CH_I2C_ERR_BUS;
    uint32_t actual = i2c_init(i2c0, req_hz);
    gpio_set_function(sda, GPIO_FUNC_I2C);
    gpio_set_function(scl, GPIO_FUNC_I2C);
    gpio_pull_up(sda);
    gpio_pull_up(scl);
    if (out_actual_hz) *out_actual_hz = actual;
    return CH_I2C_OK;
}

int rp_hal_user_i2c_set_freq(uint32_t req_hz, uint32_t *out_actual_hz) {
    uint32_t actual = i2c_set_baudrate(i2c0, req_hz);
    if (out_actual_hz) *out_actual_hz = actual;
    return CH_I2C_OK;
}

void rp_hal_user_i2c_close(uint32_t sda, uint32_t scl) {
    i2c_deinit(i2c0);
    if (sda < 30u) { gpio_deinit(sda); gpio_pull_down(sda); }
    if (scl < 30u) { gpio_deinit(scl); gpio_pull_down(scl); }
}

static uint32_t limit_exit_io(uint32_t timeout_us) {
    if (!g_exit_active) return timeout_us;
    uint64_t now = time_us_64();
    if (now >= g_exit_deadline_us) return 1;
    uint64_t left = g_exit_deadline_us - now;
    return left < timeout_us ? (uint32_t)left : timeout_us;
}

int rp_hal_user_i2c_write(uint8_t addr, const uint8_t *data, size_t len, int nostop, uint32_t timeout_us) {
    int rc = i2c_write_timeout_us(i2c0, addr, data, len, nostop != 0, limit_exit_io(timeout_us));
    if (rc >= 0) return rc;
    if (rc == PICO_ERROR_TIMEOUT) return CH_I2C_ERR_TIMEOUT;
    if (rc == PICO_ERROR_GENERIC) return CH_I2C_ERR_NACK;
    return CH_I2C_ERR_BUS;
}

int rp_hal_user_i2c_read(uint8_t addr, uint8_t *out, size_t len, int nostop, uint32_t timeout_us) {
    int rc = i2c_read_timeout_us(i2c0, addr, out, len, nostop != 0, limit_exit_io(timeout_us));
    if (rc >= 0) return rc;
    if (rc == PICO_ERROR_TIMEOUT) return CH_I2C_ERR_TIMEOUT;
    if (rc == PICO_ERROR_GENERIC) return CH_I2C_ERR_NACK;
    return CH_I2C_ERR_BUS;
}

int rp_hal_user_i2c_recover(uint32_t sda, uint32_t scl, uint32_t baud_hz, uint32_t *out_actual_hz) {
    if (sda >= 30u || scl >= 30u) return CH_I2C_ERR_BUS;
    i2c_deinit(i2c0);

    gpio_init(sda);
    gpio_init(scl);
    gpio_set_dir(sda, GPIO_IN);
    gpio_set_dir(scl, GPIO_IN);
    gpio_pull_up(sda);
    gpio_pull_up(scl);

    /* Wait up to 2 ms for SCL to release */
    uint64_t t0 = time_us_64();
    while (!gpio_get(scl)) {
        if (time_us_64() - t0 > 2000u) {
            (void)rp_hal_user_i2c_open(sda, scl, baud_hz, out_actual_hz);
            return CH_I2C_ERR_BUS;
        }
        sleep_us(20);
    }

    /* Up to 9 open-drain SCL clocks if SDA is stuck LOW (NXP UM10204 §3.1.16) */
    for (int i = 0; i < 9 && !gpio_get(sda); i++) {
        gpio_put(scl, 0);
        gpio_set_dir(scl, GPIO_OUT);
        sleep_us(6);
        gpio_set_dir(scl, GPIO_IN);
        sleep_us(6);
    }

    /* Generate STOP: SDA LOW -> SCL HIGH -> SDA HIGH */
    gpio_put(sda, 0);
    gpio_set_dir(sda, GPIO_OUT);
    sleep_us(6);
    gpio_set_dir(scl, GPIO_IN);
    sleep_us(6);
    gpio_set_dir(sda, GPIO_IN);
    sleep_us(6);

    int ok = (gpio_get(sda) && gpio_get(scl));
    if (rp_hal_user_i2c_open(sda, scl, baud_hz, out_actual_hz) != CH_I2C_OK)
        return CH_I2C_ERR_BUS;
    return ok ? CH_I2C_OK : CH_I2C_ERR_BUS;
}

/* ---------------- User SPI0/SPI1 Master HAL ---------------- */

uint32_t rp_hal_spi_min_hz(void) {
    uint32_t peri = clock_get_hz(clk_peri);
    /* RP2040 PL022 max divider is prescale(254) * postdiv(256) = 65024 */
    uint32_t hw_min = (peri + 65023u) / 65024u;
    return hw_min < 2000u ? 2000u : hw_min;
}

uint32_t rp_hal_spi_max_hz(void) {
    uint32_t half = clock_get_hz(clk_peri) / 2u;
    return half > 25000000u ? 25000000u : half;
}

int rp_hal_spi_open(uint8_t inst, uint32_t sck, int32_t mosi, int32_t miso,
                    uint32_t req_hz, uint8_t mode, uint32_t *out_actual_hz) {
    if (inst > 1u || sck >= 30u || mode > 3u) return -1;
    spi_inst_t *s = inst ? spi1 : spi0;
    uint32_t actual = spi_init(s, req_hz);
    spi_set_format(s, 8u,
                   (mode & 2u) ? SPI_CPOL_1 : SPI_CPOL_0,
                   (mode & 1u) ? SPI_CPHA_1 : SPI_CPHA_0,
                   SPI_MSB_FIRST);
    gpio_set_function(sck, GPIO_FUNC_SPI);
    if (mosi >= 0 && mosi < 30) gpio_set_function((uint32_t)mosi, GPIO_FUNC_SPI);
    if (miso >= 0 && miso < 30) gpio_set_function((uint32_t)miso, GPIO_FUNC_SPI);
    if (out_actual_hz) *out_actual_hz = actual;
    return 0;
}

int rp_hal_spi_set_freq(uint8_t inst, uint32_t req_hz, uint32_t *out_actual_hz) {
    if (inst > 1u) return -1;
    spi_inst_t *s = inst ? spi1 : spi0;
    uint32_t actual = spi_set_baudrate(s, req_hz);
    if (out_actual_hz) *out_actual_hz = actual;
    return 0;
}

int rp_hal_spi_transfer(uint8_t inst, const uint8_t *tx, uint8_t *rx, size_t len, uint8_t fill_byte) {
    if (inst > 1u) return -1;
    spi_inst_t *s = inst ? spi1 : spi0;
    size_t off = 0;
    while (off < len) {
        if (rp_hal_stop_requested()) return -2;
        size_t chunk = len - off;
        rp_host_keepalive();
        if (chunk > RP_SPI_CHUNK_BYTES) chunk = RP_SPI_CHUNK_BYTES;
        if (tx && rx) {
            spi_write_read_blocking(s, tx + off, rx + off, chunk);
        } else if (tx) {
            spi_write_blocking(s, tx + off, chunk);
        } else if (rx) {
            spi_read_blocking(s, fill_byte, rx + off, chunk);
        }
        off += chunk;
#if CH_HAS_LOCAL_OLED
        chaino_oled_service(time_us_64());
#endif
    }
    return 0;
}

void rp_hal_spi_close(uint8_t inst, uint32_t sck, int32_t mosi, int32_t miso) {
    if (inst <= 1u) {
        spi_deinit(inst ? spi1 : spi0);
    }
    if (sck < 30u) { gpio_deinit(sck); gpio_pull_down(sck); }
    if (mosi >= 0 && mosi < 30) { gpio_deinit((uint32_t)mosi); gpio_pull_down((uint32_t)mosi); }
    if (miso >= 0 && miso < 30) { gpio_deinit((uint32_t)miso); gpio_pull_down((uint32_t)miso); }
}

/* ---------------- User UART0/UART1 HAL (512B SPSC RX Ring + IRQ) ---------------- */

typedef struct UartRingState {
    uint8_t  buf[RP_UART_RING_CAP];
    volatile uint32_t head;
    volatile uint32_t tail;
    volatile rp_UartErrors err;
    uint8_t  irq_installed;
} UartRingState;

static UartRingState g_uart_rx[2];

static void uart_irq_service(uint8_t inst) {
    uart_inst_t *u = inst ? uart1 : uart0;
    uart_hw_t *hw = uart_get_hw(u);
    UartRingState *r = &g_uart_rx[inst];

    while (!(hw->fr & UART_UARTFR_RXFE_BITS)) {
        uint32_t dr = hw->dr;
        if (dr & UART_UARTDR_OE_BITS) r->err.overrun++;
        if (dr & UART_UARTDR_FE_BITS) r->err.frame++;
        if (dr & UART_UARTDR_PE_BITS) r->err.parity++;
        if (dr & UART_UARTDR_BE_BITS) r->err.brk++;

        uint32_t head = r->head;
        uint32_t next = (head + 1u) & (RP_UART_RING_CAP - 1u);
        if (next == r->tail) {
            r->err.overflow++;
        } else {
            r->buf[head] = (uint8_t)(dr & 0xFFu);
            __dmb();
            r->head = next;
        }
    }
}

static void uart0_irq_handler(void) { uart_irq_service(0u); }
static void uart1_irq_handler(void) { uart_irq_service(1u); }

int rp_hal_uart_open(uint8_t inst, int32_t tx, int32_t rx, uint32_t req_baud, uint32_t *out_actual_baud) {
    if (inst > 1u) return -1;
    uart_inst_t *u = inst ? uart1 : uart0;
    uint irq_num = inst ? UART1_IRQ : UART0_IRQ;
    irq_handler_t handler = inst ? uart1_irq_handler : uart0_irq_handler;

    memset(&g_uart_rx[inst], 0, sizeof g_uart_rx[inst]);
    uint32_t actual = uart_init(u, req_baud);
    uart_set_hw_flow(u, false, false);
    uart_set_format(u, 8u, 1u, UART_PARITY_NONE);
    uart_set_fifo_enabled(u, true);

    if (tx >= 0 && tx < 30) {
        gpio_set_function((uint32_t)tx, GPIO_FUNC_UART);
    }
    if (rx >= 0 && rx < 30) {
        gpio_set_function((uint32_t)rx, GPIO_FUNC_UART);
        gpio_pull_up((uint32_t)rx); /* avoid floating BREAK flood */
        irq_set_exclusive_handler(irq_num, handler);
        irq_set_enabled(irq_num, true);
        uart_set_irq_enables(u, true, false);
        g_uart_rx[inst].irq_installed = 1;
    }

    if (out_actual_baud) *out_actual_baud = actual;
    return 0;
}

int rp_hal_uart_set_baud(uint8_t inst, uint32_t req_baud, uint32_t *out_actual_baud) {
    if (inst > 1u) return -1;
    uart_inst_t *u = inst ? uart1 : uart0;
    uint32_t actual = uart_set_baudrate(u, req_baud);
    if (out_actual_baud) *out_actual_baud = actual;
    return 0;
}

int rp_hal_uart_write_byte_poll(uint8_t inst, uint8_t b, uint32_t timeout_ms) {
    if (inst > 1u) return -1;
    uart_inst_t *u = inst ? uart1 : uart0;
    uint64_t deadline = time_us_64() + (uint64_t)timeout_ms * 1000u;
    while (!uart_is_writable(u)) {
        if (rp_hal_stop_requested()) return -2;
        if (time_us_64() >= deadline) return -1;
#if CH_HAS_LOCAL_OLED
        chaino_oled_service(time_us_64());
#endif
        tight_loop_contents();
    }
    uart_putc_raw(u, (char)b);
    return 0;
}

int rp_hal_uart_tx_flush(uint8_t inst, uint32_t timeout_ms) {
    if (inst > 1u) return -1;
    uart_inst_t *u = inst ? uart1 : uart0;
    uart_hw_t *hw = uart_get_hw(u);
    uint64_t deadline = time_us_64() + (uint64_t)timeout_ms * 1000u;
    while (hw->fr & UART_UARTFR_BUSY_BITS) {
        if (rp_hal_stop_requested()) return -2;
        if (timeout_ms >= 500u) rp_host_keepalive();
        if (time_us_64() >= deadline) return -1;
#if CH_HAS_LOCAL_OLED
        chaino_oled_service(time_us_64());
#endif
        tight_loop_contents();
    }
    return 0;
}

size_t rp_hal_uart_rx_available(uint8_t inst) {
    if (inst > 1u) return 0u;
    uint32_t head = g_uart_rx[inst].head;
    uint32_t tail = g_uart_rx[inst].tail;
    return (size_t)((head - tail) & (RP_UART_RING_CAP - 1u));
}

int rp_hal_uart_rx_peek(uint8_t inst, size_t offset, uint8_t *out_byte) {
    if (inst > 1u || out_byte == NULL) return 0;
    size_t avail = rp_hal_uart_rx_available(inst);
    if (offset >= avail) return 0;
    __dmb();
    uint32_t idx = (g_uart_rx[inst].tail + (uint32_t)offset) & (RP_UART_RING_CAP - 1u);
    *out_byte = g_uart_rx[inst].buf[idx];
    return 1;
}

int rp_hal_uart_rx_pop(uint8_t inst, uint8_t *out_byte) {
    if (inst > 1u || out_byte == NULL) return 0;
    UartRingState *r = &g_uart_rx[inst];
    uint32_t tail = r->tail;
    if (tail == r->head) return 0;
    __dmb();
    *out_byte = r->buf[tail];
    r->tail = (tail + 1u) & (RP_UART_RING_CAP - 1u);
    return 1;
}

void rp_hal_uart_rx_clear(uint8_t inst) {
    if (inst > 1u) return;
    g_uart_rx[inst].tail = g_uart_rx[inst].head;
}

void rp_hal_uart_get_errors(uint8_t inst, rp_UartErrors *out_err, int clear) {
    if (inst > 1u || out_err == NULL) return;
    uint32_t irq = save_and_disable_interrupts();
    *out_err = g_uart_rx[inst].err;
    if (clear) {
        memset((void *)&g_uart_rx[inst].err, 0, sizeof g_uart_rx[inst].err);
    }
    restore_interrupts(irq);
}

void rp_hal_uart_close(uint8_t inst, int32_t tx, int32_t rx) {
    if (inst <= 1u) {
        uart_inst_t *u = inst ? uart1 : uart0;
        uint irq_num = inst ? UART1_IRQ : UART0_IRQ;
        irq_handler_t handler = inst ? uart1_irq_handler : uart0_irq_handler;
        if (g_uart_rx[inst].irq_installed) {
            irq_set_enabled(irq_num, false);
            uart_set_irq_enables(u, false, false);
            irq_remove_handler(irq_num, handler);
            g_uart_rx[inst].irq_installed = 0;
        }
        uart_deinit(u);
        g_uart_rx[inst].tail = g_uart_rx[inst].head;
    }
    if (tx >= 0 && tx < 30) {
        gpio_deinit((uint32_t)tx);
        gpio_pull_up((uint32_t)tx); /* keep idle HIGH so peer does not see BREAK */
    }
    if (rx >= 0 && rx < 30) {
        gpio_deinit((uint32_t)rx);
        gpio_pull_down((uint32_t)rx);
    }
}

/* ---------------- User PIO1 HAL (pio1 dedicated, 1..31 insns, program dedup) ---------------- */

typedef struct PioProgSlot {
    uint8_t  active;
    uint8_t  len;
    uint8_t  offset;
    uint8_t  refcount;
    uint16_t insns[RP_PIO_MAX_INSNS];
} PioProgSlot;

static PioProgSlot g_pio1_progs[RP_PIO_MAX_SLOTS];

uint32_t rp_hal_pio_sys_hz(void) {
    return clock_get_hz(clk_sys);
}

static int pio_calc_clkdiv(double req_hz, uint16_t *out_int, uint8_t *out_frac, double *out_actual) {
    uint32_t sys = clock_get_hz(clk_sys);
    double min_hz = (double)sys / 65536.0;
    if (req_hz < min_hz || req_hz > (double)sys) return -1;
    double div_f = (double)sys / req_hz;
    uint64_t div256 = (uint64_t)(div_f * 256.0 + 0.5);
    if (div256 < 256u) div256 = 256u;
    if (div256 > (65536ull * 256ull)) div256 = 65536ull * 256ull;
    if (div256 == 65536ull * 256ull) {
        *out_int = 0u; /* RP2040 hardware encodes 65536.0 as int=0, frac=0 */
        *out_frac = 0u;
    } else {
        *out_int = (uint16_t)(div256 >> 8);
        *out_frac = (uint8_t)(div256 & 0xFFu);
    }
    if (out_actual) *out_actual = ((double)sys * 256.0) / (double)div256;
    return 0;
}

int rp_hal_pio_open(const rp_PioConfig *cfg, int *out_sm, uint8_t *out_offset,
                    uint8_t *out_prog_slot, double *out_actual_hz, char *err, size_t err_cap) {
    if (!cfg || !cfg->insns || cfg->len < 1u || cfg->len > RP_PIO_MAX_INSNS) {
        if (err && err_cap) snprintf(err, err_cap, "PIO program length must be 1..%u", (unsigned)RP_PIO_MAX_INSNS);
        return -1;
    }
    uint16_t div_int = 1u;
    uint8_t div_frac = 0u;
    double actual_hz = 0.0;
    if (pio_calc_clkdiv(cfg->freq_hz, &div_int, &div_frac, &actual_hz) != 0) {
        if (err && err_cap) snprintf(err, err_cap, "PIO frequency out of hardware range");
        return -1;
    }

    int sm = pio_claim_unused_sm(pio1, false);
    if (sm < 0) {
        if (err && err_cap) snprintf(err, err_cap, "no free PIO1 state machine available (max 4)");
        return -1;
    }

    /* Deduplicate identical PIO1 programs by instruction content */
    int pslot = -1;
    for (int i = 0; i < (int)RP_PIO_MAX_SLOTS; i++) {
        if (g_pio1_progs[i].active && g_pio1_progs[i].len == cfg->len &&
            memcmp(g_pio1_progs[i].insns, cfg->insns, (size_t)cfg->len * sizeof(uint16_t)) == 0) {
            pslot = i;
            g_pio1_progs[i].refcount++;
            break;
        }
    }
    if (pslot < 0) {
        for (int i = 0; i < (int)RP_PIO_MAX_SLOTS; i++) {
            if (!g_pio1_progs[i].active) { pslot = i; break; }
        }
        if (pslot < 0) {
            pio_sm_unclaim(pio1, (uint)sm);
            if (err && err_cap) snprintf(err, err_cap, "no free PIO1 program slot");
            return -1;
        }
        struct pio_program prog;
        prog.instructions = cfg->insns;
        prog.length = cfg->len;
        prog.origin = -1;
        if (!pio_can_add_program(pio1, &prog)) {
            pio_sm_unclaim(pio1, (uint)sm);
            if (err && err_cap) snprintf(err, err_cap, "insufficient PIO1 instruction memory (32-word limit)");
            return -1;
        }
        uint offset = pio_add_program(pio1, &prog);
        g_pio1_progs[pslot].active = 1;
        g_pio1_progs[pslot].len = cfg->len;
        g_pio1_progs[pslot].offset = (uint8_t)offset;
        g_pio1_progs[pslot].refcount = 1;
        memcpy(g_pio1_progs[pslot].insns, cfg->insns, (size_t)cfg->len * sizeof(uint16_t));
    }

    uint8_t off = g_pio1_progs[pslot].offset;

    /* Initialize driven pins cleanly (LOW + OUT pindirs, isolated to out_pin_mask) */
    for (uint32_t p = 0; p < 30u; p++) {
        if (cfg->out_pin_mask & (1u << p)) {
            pio_gpio_init(pio1, p);
        }
    }
    if (cfg->out_pin_mask != 0u) {
        pio_sm_set_pins_with_mask(pio1, (uint)sm, 0u, cfg->out_pin_mask);
        pio_sm_set_pindirs_with_mask(pio1, (uint)sm, cfg->out_pin_mask, cfg->out_pin_mask);
    }

    pio_sm_config c = pio_get_default_sm_config();
    sm_config_set_wrap(&c, (uint)(off + cfg->wrap_target), (uint)(off + cfg->wrap));
    sm_config_set_clkdiv_int_frac(&c, div_int, div_frac);
    if (cfg->out_base >= 0) sm_config_set_out_pins(&c, (uint)cfg->out_base, cfg->out_count);
    if (cfg->set_base >= 0) sm_config_set_set_pins(&c, (uint)cfg->set_base, cfg->set_count);
    if (cfg->in_base >= 0)  sm_config_set_in_pins(&c, (uint)cfg->in_base);
    if (cfg->sideset_base >= 0 && cfg->sideset_bits > 0u) {
        uint total_bits = (uint)cfg->sideset_bits + (cfg->sideset_opt ? 1u : 0u);
        sm_config_set_sideset(&c, total_bits, cfg->sideset_opt != 0, cfg->sideset_pindirs != 0);
        sm_config_set_sideset_pins(&c, (uint)cfg->sideset_base);
    }
    if (cfg->jmp_pin >= 0) sm_config_set_jmp_pin(&c, (uint)cfg->jmp_pin);
    sm_config_set_out_shift(&c, cfg->out_shift_right != 0, cfg->autopull != 0, cfg->pull_thresh);
    sm_config_set_in_shift(&c, cfg->in_shift_right != 0, cfg->autopush != 0, cfg->push_thresh);
    if (cfg->fifo_join == RP_PIO_FIFO_TX) {
        sm_config_set_fifo_join(&c, PIO_FIFO_JOIN_TX);
    } else if (cfg->fifo_join == RP_PIO_FIFO_RX) {
        sm_config_set_fifo_join(&c, PIO_FIFO_JOIN_RX);
    }

    pio_sm_init(pio1, (uint)sm, (uint)(off + cfg->entry), &c);
    pio_sm_set_enabled(pio1, (uint)sm, false);

    if (out_sm) *out_sm = sm;
    if (out_offset) *out_offset = off;
    if (out_prog_slot) *out_prog_slot = (uint8_t)pslot;
    if (out_actual_hz) *out_actual_hz = actual_hz;
    return 0;
}

void rp_hal_pio_start(int sm) {
    if (sm >= 0 && sm < 4) pio_sm_set_enabled(pio1, (uint)sm, true);
}

void rp_hal_pio_stop(int sm) {
    if (sm >= 0 && sm < 4) pio_sm_set_enabled(pio1, (uint)sm, false);
}

void rp_hal_pio_restart(int sm, uint8_t offset, uint8_t entry) {
    if (sm < 0 || sm >= 4) return;
    pio_sm_clear_fifos(pio1, (uint)sm);
    pio_sm_restart(pio1, (uint)sm);
    pio_sm_exec(pio1, (uint)sm, pio_encode_jmp((uint)(offset + entry)));
}

int rp_hal_pio_set_freq(int sm, double req_hz, double *out_actual_hz) {
    if (sm < 0 || sm >= 4) return -1;
    uint16_t div_int = 1u;
    uint8_t div_frac = 0u;
    if (pio_calc_clkdiv(req_hz, &div_int, &div_frac, out_actual_hz) != 0) return -1;
    pio_sm_set_clkdiv_int_frac(pio1, (uint)sm, div_int, div_frac);
    return 0;
}

int rp_hal_pio_put(int sm, uint32_t word, uint32_t timeout_ms) {
    if (sm < 0 || sm >= 4) return -1;
    uint64_t deadline = time_us_64() + (uint64_t)timeout_ms * 1000u;
    uint64_t wait0 = 0;
    while (pio_sm_is_tx_fifo_full(pio1, (uint)sm)) {
        if (rp_hal_stop_requested()) return -2;
        uint64_t now = time_us_64();
        if (now >= deadline) return -1;
        if (!wait0) wait0 = now;
        else if (now - wait0 >= 50000u) {
            if (timeout_ms >= 500u) rp_host_keepalive_one();
#if CH_HAS_LOCAL_OLED
            chaino_oled_service(now);
#endif
        }
        tight_loop_contents();
    }
    pio_sm_put(pio1, (uint)sm, word);
    return 0;
}

int rp_hal_pio_put_all(int sm, const uint32_t *words, size_t count, uint32_t timeout_ms) {
    if (sm < 0 || sm >= 4 || (!words && count > 0)) return -1;
    uint64_t deadline = time_us_64() + (uint64_t)timeout_ms * 1000u;
    for (size_t i = 0; i < count; i++) {
        uint64_t wait0 = 0; /* reset per word: only service keepalive after >=50ms stall */
        while (pio_sm_is_tx_fifo_full(pio1, (uint)sm)) {
            if (rp_hal_stop_requested()) return -2;
            uint64_t now = time_us_64();
            if (now >= deadline) return -1;
            if (!wait0) wait0 = now;
            else if (timeout_ms >= 500u && now - wait0 >= 50000u) {
                rp_host_keepalive_one();
            }
            tight_loop_contents();
        }
        pio_sm_put(pio1, (uint)sm, words[i]);
    }
    return 0;
}

int rp_hal_pio_get(int sm, uint32_t *out_word, uint32_t timeout_ms) {
    if (sm < 0 || sm >= 4 || !out_word) return -1;
    uint64_t deadline = time_us_64() + (uint64_t)timeout_ms * 1000u;
    uint64_t wait0 = 0;
    while (pio_sm_is_rx_fifo_empty(pio1, (uint)sm)) {
        if (rp_hal_stop_requested()) return -2;
        uint64_t now = time_us_64();
        if (now >= deadline) return -1;
        if (!wait0) wait0 = now;
        else if (now - wait0 >= 50000u) {
            if (timeout_ms >= 500u) rp_host_keepalive_one();
#if CH_HAS_LOCAL_OLED
            chaino_oled_service(now);
#endif
        }
        tight_loop_contents();
    }
    *out_word = pio_sm_get(pio1, (uint)sm);
    return 0;
}

int rp_hal_pio_wait_tx_empty(int sm, uint32_t timeout_ms) {
    if (sm < 0 || sm >= 4) return -1;
    uint64_t deadline = time_us_64() + (uint64_t)timeout_ms * 1000u;
    while (!pio_sm_is_tx_fifo_empty(pio1, (uint)sm)) {
        if (rp_hal_stop_requested()) return -2;
        if (timeout_ms >= 500u) rp_host_keepalive_one();
        if (time_us_64() >= deadline) return -1;
#if CH_HAS_LOCAL_OLED
        chaino_oled_service(time_us_64());
#endif
        tight_loop_contents();
    }
    return 0;
}

uint8_t rp_hal_pio_tx_level(int sm) {
    if (sm < 0 || sm >= 4) return 0u;
    return (uint8_t)pio_sm_get_tx_fifo_level(pio1, (uint)sm);
}

uint8_t rp_hal_pio_rx_level(int sm) {
    if (sm < 0 || sm >= 4) return 0u;
    return (uint8_t)pio_sm_get_rx_fifo_level(pio1, (uint)sm);
}

void rp_hal_pio_clear_fifos(int sm) {
    if (sm >= 0 && sm < 4) pio_sm_clear_fifos(pio1, (uint)sm);
}

void rp_hal_pio_exec(int sm, uint16_t insn) {
    if (sm >= 0 && sm < 4) pio_sm_exec(pio1, (uint)sm, insn);
}

void rp_hal_pio_close(int sm, uint8_t prog_slot, uint32_t out_pin_mask) {
    if (sm >= 0 && sm < 4) {
        pio_sm_set_enabled(pio1, (uint)sm, false);
        pio_sm_clear_fifos(pio1, (uint)sm);
        pio_sm_unclaim(pio1, (uint)sm);
    }
    if (prog_slot < RP_PIO_MAX_SLOTS && g_pio1_progs[prog_slot].active) {
        if (g_pio1_progs[prog_slot].refcount > 0u) g_pio1_progs[prog_slot].refcount--;
        if (g_pio1_progs[prog_slot].refcount == 0u) {
            struct pio_program prog;
            prog.instructions = g_pio1_progs[prog_slot].insns;
            prog.length = g_pio1_progs[prog_slot].len;
            prog.origin = -1;
            pio_remove_program(pio1, &prog, g_pio1_progs[prog_slot].offset);
            memset(&g_pio1_progs[prog_slot], 0, sizeof g_pio1_progs[prog_slot]);
        }
    }
    for (uint32_t p = 0; p < 30u; p++) {
        if (out_pin_mask & (1u << p)) {
            gpio_deinit(p);
            gpio_pull_down(p);
        }
    }
}
