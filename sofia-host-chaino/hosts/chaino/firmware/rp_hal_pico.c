/* Pico SDK Hardware Abstraction Layer implementation for Chaino RP2040 firmware
   (Pin, Adc[GP26..28 or GP26..29], Pwm, Tone, Neopixel, I2C1 Master/Slave, Flash Slot & Config A/B). */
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
#include "hardware/sync.h"
#include "hardware/timer.h"

#ifdef CYW43_WL_GPIO_LED_PIN
#include "pico/cyw43_arch.h"
#endif

#include "chaino_oled_engine.h"
#include "rp_hal.h"
#include "rp_seed.h"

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

void rp_hal_sleep_ms_step(uint32_t ms) {
    uint64_t end = time_us_64() + (uint64_t)ms * 1000u;
    while (!g_rp_stop_flag && time_us_64() < end) {
#if CH_HAS_LOCAL_OLED
        chaino_oled_service(time_us_64());
#endif
        tight_loop_contents();
        if (time_us_64() + 1000u < end)
            sleep_us(500);
    }
}

void rp_hal_delay_ms_raw(uint32_t ms) {
    if (ms > 0u)
        sleep_ms(ms);
}

int rp_hal_stop_requested(void) {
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

int rp_hal_gpio_irq_enable(uint32_t pin, int enable) {
    if (pin >= 30u)
        return -1;
    if (enable) {
        gpio_set_irq_enabled_with_callback(pin, GPIO_IRQ_EDGE_RISE | GPIO_IRQ_EDGE_FALL, true, gpio_irq_cb);
    } else {
        gpio_set_irq_enabled(pin, GPIO_IRQ_EDGE_RISE | GPIO_IRQ_EDGE_FALL, false);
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

int rp_hal_i2c_master_write(uint8_t addr, const uint8_t *data, size_t len, uint32_t timeout_us) {
    if (g_i2c_mode != 1) return CH_I2C_ERR_BUS;
    int rc = i2c_write_timeout_us(i2c1, addr, data, len, false, timeout_us);
    if (rc == (int)len) return CH_I2C_OK;
    if (rc == PICO_ERROR_TIMEOUT) return CH_I2C_ERR_TIMEOUT;
    if (rc == PICO_ERROR_GENERIC) return CH_I2C_ERR_NACK;
    return CH_I2C_ERR_BUS;
}

int rp_hal_i2c_master_read(uint8_t addr, uint8_t *out, size_t len, uint32_t timeout_us) {
    if (g_i2c_mode != 1) return CH_I2C_ERR_BUS;
    int rc = i2c_read_timeout_us(i2c1, addr, out, len, false, timeout_us);
    if (rc == (int)len) return CH_I2C_OK;
    if (rc == PICO_ERROR_TIMEOUT) return CH_I2C_ERR_TIMEOUT;
    if (rc == PICO_ERROR_GENERIC) return CH_I2C_ERR_NACK;
    return CH_I2C_ERR_BUS;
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

/* Raw I2C1 slave IRQ mailbox (avoids SDK pico_i2c_slave FINISH-before-RX_FULL ordering) */
static uint8_t g_slv_rx_cur[64];
static uint8_t g_slv_rx_pos = 0;
static uint8_t g_slv_rx_ready[64];
static volatile uint8_t g_slv_rx_flag = 0;

static uint8_t g_slv_tx_bufs[2][64];
static volatile uint8_t g_slv_tx_active = 0;
static uint8_t g_slv_tx_snap[64];
static uint8_t g_slv_tx_pos = 0;
static uint8_t g_slv_tx_in_prog = 0;

static void i2c1_slave_irq_handler(void) {
    i2c_hw_t *hw = i2c_get_hw(i2c1);
    uint32_t stat = hw->intr_stat;

    /* 1. Drain RX FIFO first using FIRST_DATA_BYTE boundary */
    if (stat & I2C_IC_INTR_STAT_R_RX_FULL_BITS) {
        while (hw->rxflr > 0u) {
            uint32_t cmd = hw->data_cmd;
            if (cmd & I2C_IC_DATA_CMD_FIRST_DATA_BYTE_BITS) {
                g_slv_rx_pos = 0;
            }
            if (g_slv_rx_pos < 64u) {
                g_slv_rx_cur[g_slv_rx_pos++] = (uint8_t)(cmd & 0xFFu);
                if (g_slv_rx_pos == 64u) {
                    memcpy(g_slv_rx_ready, g_slv_rx_cur, 64u);
                    __dmb();
                    g_slv_rx_flag = 1u;
                    g_slv_rx_pos = 0;
                }
            }
        }
    }

    /* 2. Feed TX snapshot byte on RD_REQ */
    if (stat & I2C_IC_INTR_STAT_R_RD_REQ_BITS) {
        if (!g_slv_tx_in_prog) {
            uint8_t idx = g_slv_tx_active;
            __dmb();
            memcpy(g_slv_tx_snap, g_slv_tx_bufs[idx], 64u);
            g_slv_tx_pos = 0;
            g_slv_tx_in_prog = 1;
        }
        uint8_t b = (g_slv_tx_pos < 64u) ? g_slv_tx_snap[g_slv_tx_pos++] : 0xFFu;
        hw->data_cmd = b;
        (void)hw->clr_rd_req;
    }

    /* 3. Reset TX read cursor on STOP / RESTART / TX_ABRT */
    if (stat & I2C_IC_INTR_STAT_R_TX_ABRT_BITS) {
        (void)hw->clr_tx_abrt;
        g_slv_tx_in_prog = 0;
        g_slv_tx_pos = 0;
    }
    if (stat & I2C_IC_INTR_STAT_R_STOP_DET_BITS) {
        (void)hw->clr_stop_det;
        g_slv_tx_in_prog = 0;
        g_slv_tx_pos = 0;
        g_slv_rx_pos = 0;
    }
    if (stat & I2C_IC_INTR_STAT_R_RESTART_DET_BITS) {
        (void)hw->clr_restart_det;
        g_slv_tx_in_prog = 0;
        g_slv_tx_pos = 0;
    }
}

int rp_hal_i2c_slave_init(uint8_t addr, uint32_t baud_hz) {
    if (g_i2c_mode == 1) rp_hal_i2c_master_deinit();
    g_i2c_baud = baud_hz ? baud_hz : CH_I2C_DEFAULT_HZ;
    memset(g_slv_rx_cur, 0, sizeof(g_slv_rx_cur));
    memset(g_slv_rx_ready, 0, sizeof(g_slv_rx_ready));
    memset(g_slv_tx_bufs, 0, sizeof(g_slv_tx_bufs));
    g_slv_rx_pos = 0;
    g_slv_rx_flag = 0;
    g_slv_tx_active = 0;
    g_slv_tx_pos = 0;
    g_slv_tx_in_prog = 0;

    i2c_init(i2c1, g_i2c_baud);
    gpio_set_function(CH_I2C_SDA_PIN, GPIO_FUNC_I2C);
    gpio_set_function(CH_I2C_SCL_PIN, GPIO_FUNC_I2C);
    /* Slave leaves pull-ups disconnected (Master provides 4.7k pull-ups on Hana) */
    gpio_disable_pulls(CH_I2C_SDA_PIN);
    gpio_disable_pulls(CH_I2C_SCL_PIN);
    i2c_set_slave_mode(i2c1, true, addr);

    i2c_hw_t *hw = i2c_get_hw(i2c1);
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
    int got = 0;
    if (g_slv_rx_flag) {
        memcpy(out_frame, g_slv_rx_ready, 64u);
        g_slv_rx_flag = 0;
        got = 1;
    }
    restore_interrupts(irq);
    return got;
}

void rp_hal_i2c_slave_set_tx(const uint8_t frame[64]) {
    uint8_t next = (uint8_t)(1u - g_slv_tx_active);
    memcpy(g_slv_tx_bufs[next], frame, 64u);
    __dmb();
    g_slv_tx_active = next;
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
        0xADu, 0x8Bu,/* DC-DC ON (SH1106; benign on SSD1306) */
        0x8Du, 0x14u,/* Charge pump ON (SSD1306; benign on SH1106) */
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
