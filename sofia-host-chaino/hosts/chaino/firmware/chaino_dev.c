/* Shared local RP2040 hardware device engine (Pin, Adc, Pwm, Neopixel, Tone). */
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "chaino_dev.h"

typedef struct ch_PinSlot {
    uint8_t active;
    uint8_t mode;
} ch_PinSlot;

typedef struct ch_PwmSlot {
    uint8_t active;
    uint8_t slice;
    uint8_t chan;
    double duty;
} ch_PwmSlot;

typedef struct ch_PwmSliceState {
    uint8_t refcount;
    uint8_t tone_owned; /* 1 when claimed exclusively by Tone */
    uint8_t tone_pin;
    uint32_t tone_gen;
    uint32_t div16;
    uint16_t top;
    double actual_hz;
    uint8_t chan_pin[2];
    uint8_t chan_used[2];
} ch_PwmSliceState;

typedef struct ch_NeoSlot {
    uint8_t active;
    uint8_t pin;
    uint8_t order;
    uint8_t bpp;
    int sm;
    uint16_t count;
    double brightness;
    uint64_t last_tx_end_us;
    uint8_t pixels[RP_NEO_MAX_LEDS * 4u];
} ch_NeoSlot;

static uint8_t g_pin_owner[RP_MAX_PINS];
static uint32_t g_pin_gen[RP_MAX_PINS];
static ch_PinSlot g_pins[RP_MAX_PINS];
static ch_PwmSlot g_pwms[RP_MAX_PINS];
static ch_PwmSliceState g_pwm_slices[RP_PWM_SLICES];
static ch_NeoSlot g_neo_slots[RP_NEO_MAX_INST];
static uint32_t g_neo_tx_words[RP_NEO_MAX_LEDS];

static void set_err(char *err, size_t cap, const char *fmt, ...) {
    va_list ap;
    if (err == NULL || cap == 0)
        return;
    va_start(ap, fmt);
    vsnprintf(err, cap, fmt, ap);
    va_end(ap);
}

const char *chaino_dev_owner_name(uint8_t kind) {
    switch (kind) {
    case RP_OWN_PIN:      return "Pin";
    case RP_OWN_ADC:      return "Adc";
    case RP_OWN_PWM:      return "Pwm";
    case RP_OWN_NEOPIXEL: return "Neopixel";
    case RP_OWN_TONE:     return "Tone";
    case RP_OWN_I2C:      return "I2c";
    case RP_OWN_SPI:      return "Spi";
    case RP_OWN_UART:     return "Uart";
    case RP_OWN_PIO:      return "Pio";
    default:              return "unknown";
    }
}

uint8_t chaino_dev_pin_owner_kind(uint32_t pin) {
    return pin < RP_MAX_PINS ? g_pin_owner[pin] : RP_OWN_NONE;
}

int chaino_dev_is_user_gpio(int64_t pin) {
    if (pin < 0 || pin >= (int64_t)RP_MAX_PINS)
        return 0;
    return (RP_USER_GPIO_MASK & (1u << (uint32_t)pin)) != 0u;
}

int chaino_dev_is_adc_pin(int64_t pin) {
    return pin >= (int64_t)RP_ADC_MIN_PIN && pin <= (int64_t)RP_ADC_MAX_PIN && chaino_dev_is_user_gpio(pin);
}

static int check_gpio_free(uint32_t pin, char *err, size_t cap) {
    if (!chaino_dev_is_user_gpio((int64_t)pin)) {
        if (pin < RP_MAX_PINS)
            set_err(err, cap, "GPIO %u is reserved by the board (%s profile)", (unsigned)pin, CH_BOARD_NAME);
        else
            set_err(err, cap, "pin %u is out of range for %s", (unsigned)pin, CH_BOARD_NAME);
        return -1;
    }
    if (g_pin_owner[pin] != RP_OWN_NONE) {
        set_err(err, cap, "GPIO %u is already in use by %s; reuse that object or call close() first",
                (unsigned)pin, chaino_dev_owner_name(g_pin_owner[pin]));
        return -1;
    }
    return 0;
}

uint32_t chaino_dev_pin_gen(uint32_t pin) {
    return pin < RP_MAX_PINS ? g_pin_gen[pin] : 0u;
}

void chaino_dev_pin_bump_gen(uint32_t pin) {
    if (pin < RP_MAX_PINS) {
        g_pin_gen[pin]++;
        rp_hal_gpio_set_gen(pin, g_pin_gen[pin]);
    }
}

/* ---------------- Pin ---------------- */

int chaino_dev_pin_open(uint32_t pin, uint8_t mode, int initial_out, char *err, size_t cap) {
    if (mode > RP_PIN_IN_PULL_DOWN) {
        set_err(err, cap, "mode must be OUT, IN, IN_PULL_UP, or IN_PULL_DOWN");
        return -1;
    }
    if (check_gpio_free(pin, err, cap) != 0)
        return -1;
    if (rp_hal_gpio_init(pin, (int)mode, initial_out ? 1 : 0) != 0) {
        set_err(err, cap, "failed to initialize GPIO %u", (unsigned)pin);
        return -1;
    }
    g_pin_owner[pin] = RP_OWN_PIN;
    g_pins[pin].active = 1;
    g_pins[pin].mode = mode;
    chaino_dev_pin_bump_gen(pin);
    return 0;
}

int chaino_dev_pin_read(uint32_t pin, int *out_val, char *err, size_t cap) {
    if (pin >= RP_MAX_PINS || g_pin_owner[pin] != RP_OWN_PIN || !g_pins[pin].active) {
        set_err(err, cap, "Pin on GPIO %u is not open", (unsigned)pin);
        return -1;
    }
    if (out_val != NULL)
        *out_val = rp_hal_gpio_read(pin) != 0 ? 1 : 0;
    return 0;
}

int chaino_dev_pin_write(uint32_t pin, int val, char *err, size_t cap) {
    if (pin >= RP_MAX_PINS || g_pin_owner[pin] != RP_OWN_PIN || !g_pins[pin].active) {
        set_err(err, cap, "Pin on GPIO %u is not open", (unsigned)pin);
        return -1;
    }
    if (g_pins[pin].mode != RP_PIN_OUT) {
        set_err(err, cap, "Pin.write() requires OUT mode (GPIO %u is an input)", (unsigned)pin);
        return -1;
    }
    rp_hal_gpio_write(pin, val ? 1 : 0);
    return 0;
}

int chaino_dev_pin_toggle(uint32_t pin, char *err, size_t cap) {
    if (pin >= RP_MAX_PINS || g_pin_owner[pin] != RP_OWN_PIN || !g_pins[pin].active) {
        set_err(err, cap, "Pin on GPIO %u is not open", (unsigned)pin);
        return -1;
    }
    if (g_pins[pin].mode != RP_PIN_OUT) {
        set_err(err, cap, "Pin.toggle() requires OUT mode (GPIO %u is an input)", (unsigned)pin);
        return -1;
    }
    rp_hal_gpio_write(pin, rp_hal_gpio_get_out_level(pin) ? 0 : 1);
    return 0;
}

int chaino_dev_pin_set_mode(uint32_t pin, uint8_t mode, int initial_out, int has_init,
                            int irq_active, char *err, size_t cap) {
    int init_val = 0;
    if (pin >= RP_MAX_PINS || g_pin_owner[pin] != RP_OWN_PIN || !g_pins[pin].active) {
        set_err(err, cap, "Pin on GPIO %u is not open", (unsigned)pin);
        return -1;
    }
    if (mode > RP_PIN_IN_PULL_DOWN) {
        set_err(err, cap, "mode must be OUT, IN, IN_PULL_UP, or IN_PULL_DOWN");
        return -1;
    }
    if (has_init && mode != RP_PIN_OUT) {
        set_err(err, cap, "initial value is only allowed for OUT");
        return -1;
    }
    if (mode == RP_PIN_OUT && irq_active) {
        set_err(err, cap, "cannot switch GPIO %u to output while onChange is registered; call onChange(nil) first", (unsigned)pin);
        return -1;
    }
    if (mode == RP_PIN_OUT) {
        init_val = has_init ? (initial_out ? 1 : 0)
                            : (g_pins[pin].mode == RP_PIN_OUT ? rp_hal_gpio_get_out_level(pin) : 0);
    }
    if (rp_hal_gpio_init(pin, (int)mode, init_val) != 0) {
        set_err(err, cap, "failed to change mode on GPIO %u", (unsigned)pin);
        return -1;
    }
    g_pins[pin].mode = mode;
    return 0;
}

int chaino_dev_pin_get_mode(uint32_t pin, uint8_t *out_mode, char *err, size_t cap) {
    if (pin >= RP_MAX_PINS || g_pin_owner[pin] != RP_OWN_PIN || !g_pins[pin].active) {
        set_err(err, cap, "Pin on GPIO %u is not open", (unsigned)pin);
        return -1;
    }
    if (out_mode != NULL)
        *out_mode = g_pins[pin].mode;
    return 0;
}

void chaino_dev_pin_close(uint32_t pin) {
    if (pin < RP_MAX_PINS && g_pin_owner[pin] == RP_OWN_PIN) {
        rp_hal_gpio_deinit(pin);
        chaino_dev_pin_bump_gen(pin);
        g_pin_owner[pin] = RP_OWN_NONE;
        g_pins[pin].active = 0;
    }
}

/* ---------------- Adc ---------------- */

int chaino_dev_adc_open(uint32_t pin, char *err, size_t cap) {
    if (!chaino_dev_is_adc_pin((int64_t)pin)) {
        set_err(err, cap, "ADC pin must be GP%u..GP%u on %s",
                (unsigned)RP_ADC_MIN_PIN, (unsigned)RP_ADC_MAX_PIN, CH_BOARD_NAME);
        return -1;
    }
    if (check_gpio_free(pin, err, cap) != 0)
        return -1;
    if (rp_hal_adc_init(pin) != 0) {
        set_err(err, cap, "failed to initialize ADC on GPIO %u", (unsigned)pin);
        return -1;
    }
    g_pin_owner[pin] = RP_OWN_ADC;
    return 0;
}

int chaino_dev_adc_read(uint32_t pin, double *out_ratio, char *err, size_t cap) {
    if (pin >= RP_MAX_PINS || g_pin_owner[pin] != RP_OWN_ADC) {
        set_err(err, cap, "Adc on GPIO %u is not open", (unsigned)pin);
        return -1;
    }
    if (out_ratio != NULL) {
        uint16_t raw = rp_hal_adc_read_raw(pin);
        *out_ratio = (double)raw / 4095.0;
    }
    return 0;
}

void chaino_dev_adc_close(uint32_t pin) {
    if (pin < RP_MAX_PINS && g_pin_owner[pin] == RP_OWN_ADC) {
        rp_hal_adc_deinit(pin);
        g_pin_owner[pin] = RP_OWN_NONE;
    }
}

/* ---------------- Pwm ---------------- */

int rp_hal_pwm_calc(double req_hz, uint32_t *out_div16, uint16_t *out_top, double *out_actual_hz) {
    uint64_t sys = (uint64_t)rp_hal_pwm_sys_hz();
    uint64_t div16;
    uint64_t top;
    double actual;
    if (!isfinite(req_hz) || req_hz < RP_PWM_MIN_FREQ || req_hz > RP_PWM_MAX_FREQ)
        return -1;
    /* Choose smallest div16 >= 16 so that top <= 65534 (maximizes duty resolution without overflow) */
    {
        double min_div16 = ((double)sys * 16.0) / (req_hz * 65535.0);
        if (min_div16 < 16.0)
            div16 = 16u;
        else
            div16 = (uint64_t)ceil(min_div16);
    }
    if (div16 > 4095u)
        div16 = 4095u;
    top = (uint64_t)llround(((double)sys * 16.0) / ((double)div16 * req_hz)) - 1u;
    if (top < 1u)
        top = 1u;
    if (top > 65534u)
        top = 65534u;
    actual = ((double)sys * 16.0) / ((double)div16 * (double)(top + 1u));
    if (out_div16) *out_div16 = (uint32_t)div16;
    if (out_top) *out_top = (uint16_t)top;
    if (out_actual_hz) *out_actual_hz = actual;
    return 0;
}

static uint16_t duty_to_level(double ratio, uint16_t top) {
    double v;
    if (ratio <= 0.0) return 0u;
    if (ratio >= 1.0) return (uint16_t)(top + 1u);
    v = ratio * (double)(top + 1u) + 0.5;
    if (v > (double)(top + 1u))
        return (uint16_t)(top + 1u);
    return (uint16_t)v;
}

int chaino_dev_pwm_open(uint32_t pin, double req_hz, char *err, size_t cap) {
    uint8_t slice, chan;
    uint32_t div16 = 0;
    uint16_t top = 0;
    double actual_hz = 0.0;
    ch_PwmSliceState *sl;

    if (check_gpio_free(pin, err, cap) != 0)
        return -1;
    if (!isfinite(req_hz) || req_hz < RP_PWM_MIN_FREQ || req_hz > RP_PWM_MAX_FREQ) {
        set_err(err, cap, "frequency must be a finite number from 8 to 1000000 Hz");
        return -1;
    }
    if (rp_hal_pwm_calc(req_hz, &div16, &top, &actual_hz) != 0) {
        set_err(err, cap, "frequency %.2f Hz cannot be represented on this clock", req_hz);
        return -1;
    }

    slice = (uint8_t)((pin >> 1) & 7u);
    chan = (uint8_t)(pin & 1u);
    sl = &g_pwm_slices[slice];

    if (sl->tone_owned) {
        set_err(err, cap, "PWM slice %u is exclusively used by Tone on GPIO %u; close it or use another slice",
                (unsigned)slice, (unsigned)sl->tone_pin);
        return -1;
    }
    if (sl->chan_used[chan]) {
        set_err(err, cap, "PWM slice %u channel %c is already used by GPIO %u (cannot share same channel)",
                (unsigned)slice, chan ? 'B' : 'A', (unsigned)sl->chan_pin[chan]);
        return -1;
    }
    if (sl->refcount > 0 && (sl->div16 != div16 || sl->top != top)) {
        uint8_t other = sl->chan_pin[chan ^ 1u];
        set_err(err, cap, "PWM slice %u is already in use by GPIO %u at %.2f Hz (requested %.2f Hz)",
                (unsigned)slice, (unsigned)other, sl->actual_hz, req_hz);
        return -1;
    }

    if (rp_hal_pwm_channel_open(pin, slice, chan, div16, top, sl->refcount == 0 ? 1 : 0) != 0) {
        set_err(err, cap, "failed to open PWM on GPIO %u", (unsigned)pin);
        return -1;
    }

    if (sl->refcount == 0) {
        sl->div16 = div16;
        sl->top = top;
        sl->actual_hz = actual_hz;
    }
    sl->refcount++;
    sl->chan_used[chan] = 1;
    sl->chan_pin[chan] = (uint8_t)pin;

    g_pin_owner[pin] = RP_OWN_PWM;
    g_pwms[pin].active = 1;
    g_pwms[pin].slice = slice;
    g_pwms[pin].chan = chan;
    g_pwms[pin].duty = 0.0;
    return 0;
}

int chaino_dev_pwm_set_duty(uint32_t pin, double ratio, char *err, size_t cap) {
    ch_PwmSlot *p;
    ch_PwmSliceState *sl;
    if (pin >= RP_MAX_PINS || g_pin_owner[pin] != RP_OWN_PWM || !g_pwms[pin].active) {
        set_err(err, cap, "Pwm on GPIO %u is not open", (unsigned)pin);
        return -1;
    }
    if (!isfinite(ratio) || ratio < -RP_DUTY_EPS || ratio > 1.0 + RP_DUTY_EPS) {
        set_err(err, cap, "duty must be from 0 to 1");
        return -1;
    }
    if (ratio < 0.0) ratio = 0.0;
    if (ratio > 1.0) ratio = 1.0;

    p = &g_pwms[pin];
    sl = &g_pwm_slices[p->slice];
    p->duty = ratio;
    rp_hal_pwm_channel_set_level(p->slice, p->chan, duty_to_level(ratio, sl->top));
    return 0;
}

int chaino_dev_pwm_get_duty(uint32_t pin, double *out_ratio, char *err, size_t cap) {
    if (pin >= RP_MAX_PINS || g_pin_owner[pin] != RP_OWN_PWM || !g_pwms[pin].active) {
        set_err(err, cap, "Pwm on GPIO %u is not open", (unsigned)pin);
        return -1;
    }
    if (out_ratio != NULL)
        *out_ratio = g_pwms[pin].duty;
    return 0;
}

int chaino_dev_pwm_set_freq(uint32_t pin, double req_hz, char *err, size_t cap) {
    ch_PwmSlot *p;
    ch_PwmSliceState *sl;
    uint32_t div16 = 0;
    uint16_t top = 0;
    double actual_hz = 0.0;

    if (pin >= RP_MAX_PINS || g_pin_owner[pin] != RP_OWN_PWM || !g_pwms[pin].active) {
        set_err(err, cap, "Pwm on GPIO %u is not open", (unsigned)pin);
        return -1;
    }
    if (!isfinite(req_hz) || req_hz < RP_PWM_MIN_FREQ || req_hz > RP_PWM_MAX_FREQ) {
        set_err(err, cap, "frequency must be a finite number from 8 to 1000000 Hz");
        return -1;
    }
    if (rp_hal_pwm_calc(req_hz, &div16, &top, &actual_hz) != 0) {
        set_err(err, cap, "frequency %.2f Hz cannot be represented on this clock", req_hz);
        return -1;
    }
    p = &g_pwms[pin];
    sl = &g_pwm_slices[p->slice];
    if (sl->div16 == div16 && sl->top == top)
        return 0;
    if (sl->refcount > 1) {
        uint8_t other = sl->chan_pin[p->chan ^ 1u];
        set_err(err, cap, "PWM slice %u is shared with GPIO %u at %.2f Hz; close it or use another slice",
                (unsigned)p->slice, (unsigned)other, sl->actual_hz);
        return -1;
    }
    rp_hal_pwm_slice_set_freq(p->slice, div16, top);
    sl->div16 = div16;
    sl->top = top;
    sl->actual_hz = actual_hz;
    rp_hal_pwm_channel_set_level(p->slice, p->chan, duty_to_level(p->duty, sl->top));
    return 0;
}

int chaino_dev_pwm_get_freq(uint32_t pin, double *out_hz, char *err, size_t cap) {
    if (pin >= RP_MAX_PINS || g_pin_owner[pin] != RP_OWN_PWM || !g_pwms[pin].active) {
        set_err(err, cap, "Pwm on GPIO %u is not open", (unsigned)pin);
        return -1;
    }
    if (out_hz != NULL)
        *out_hz = g_pwm_slices[g_pwms[pin].slice].actual_hz;
    return 0;
}

void chaino_dev_pwm_close(uint32_t pin) {
    if (pin < RP_MAX_PINS && g_pin_owner[pin] == RP_OWN_PWM && g_pwms[pin].active) {
        ch_PwmSlot *p = &g_pwms[pin];
        ch_PwmSliceState *sl = &g_pwm_slices[p->slice];
        int stop_slice = 0;
        if (sl->chan_used[p->chan] && sl->chan_pin[p->chan] == pin) {
            sl->chan_used[p->chan] = 0;
            sl->chan_pin[p->chan] = 0;
            if (sl->refcount > 0)
                sl->refcount--;
            if (sl->refcount == 0) {
                stop_slice = 1;
                sl->div16 = 0;
                sl->top = 0;
                sl->actual_hz = 0.0;
            }
        }
        rp_hal_pwm_channel_close(pin, p->slice, p->chan, stop_slice);
        p->active = 0;
        g_pin_owner[pin] = RP_OWN_NONE;
    }
}

/* ---------------- Neopixel ---------------- */

static uint32_t neo_pack_word(uint8_t order, uint8_t r, uint8_t g, uint8_t b, uint8_t w) {
    switch (order) {
    case RP_NEO_RGB:
        return ((uint32_t)r << 24) | ((uint32_t)g << 16) | ((uint32_t)b << 8);
    case RP_NEO_GRBW:
        return ((uint32_t)g << 24) | ((uint32_t)r << 16) | ((uint32_t)b << 8) | (uint32_t)w;
    case RP_NEO_RGBW:
        return ((uint32_t)r << 24) | ((uint32_t)g << 16) | ((uint32_t)b << 8) | (uint32_t)w;
    case RP_NEO_GRB:
    default:
        return ((uint32_t)g << 24) | ((uint32_t)r << 16) | ((uint32_t)b << 8);
    }
}

static void neo_send_blackout(ch_NeoSlot *sl) {
    uint16_t i;
    for (i = 0; i < sl->count; i++)
        g_neo_tx_words[i] = 0u;
    rp_hal_neopixel_send(sl->sm, sl->bpp, g_neo_tx_words, sl->count, &sl->last_tx_end_us);
}

int chaino_dev_neo_open(uint32_t pin, uint16_t count, uint8_t order,
                        uint8_t *out_slot, char *err, size_t cap) {
    uint8_t bpp, slot_idx;
    int sm = -1;
    ch_NeoSlot *sl;

    if (count < 1u || count > RP_NEO_MAX_LEDS) {
        set_err(err, cap, "count must be from 1 to %u", (unsigned)RP_NEO_MAX_LEDS);
        return -1;
    }
    if (order != RP_NEO_GRB && order != RP_NEO_RGB && order != RP_NEO_GRBW && order != RP_NEO_RGBW) {
        set_err(err, cap, "order must be GRB, RGB, GRBW, or RGBW");
        return -1;
    }
    if (check_gpio_free(pin, err, cap) != 0)
        return -1;

    slot_idx = (uint8_t)RP_NEO_MAX_INST;
    for (uint8_t i = 0; i < (uint8_t)RP_NEO_MAX_INST; i++) {
        if (!g_neo_slots[i].active) {
            slot_idx = i;
            break;
        }
    }
    if (slot_idx >= (uint8_t)RP_NEO_MAX_INST) {
        set_err(err, cap, "all %u Neopixel PIO state machines are in use; call close() first", (unsigned)RP_NEO_MAX_INST);
        return -1;
    }

    bpp = (order == RP_NEO_GRBW || order == RP_NEO_RGBW) ? 4u : 3u;
    if (rp_hal_neopixel_open(pin, bpp, &sm) != 0) {
        set_err(err, cap, "failed to claim PIO state machine for Neopixel on GPIO %u", (unsigned)pin);
        return -1;
    }

    sl = &g_neo_slots[slot_idx];
    memset(sl, 0, sizeof *sl);
    sl->active = 1;
    sl->pin = (uint8_t)pin;
    sl->order = order;
    sl->bpp = bpp;
    sl->sm = sm;
    sl->count = count;
    sl->brightness = 1.0;
    sl->last_tx_end_us = 0u;

    g_pin_owner[pin] = RP_OWN_NEOPIXEL;
    neo_send_blackout(sl);
    if (out_slot != NULL)
        *out_slot = slot_idx;
    return 0;
}

int chaino_dev_neo_find_by_pin(uint32_t pin, uint8_t *out_slot) {
    uint8_t i;
    for (i = 0; i < (uint8_t)RP_NEO_MAX_INST; i++) {
        if (g_neo_slots[i].active && g_neo_slots[i].pin == pin) {
            if (out_slot != NULL)
                *out_slot = i;
            return 0;
        }
    }
    return -1;
}

int chaino_dev_neo_set(uint8_t slot, uint16_t idx, uint8_t r, uint8_t g, uint8_t b,
                       uint8_t w, int has_w, char *err, size_t cap) {
    ch_NeoSlot *sl;
    uint8_t *px;
    if (slot >= RP_NEO_MAX_INST || !g_neo_slots[slot].active) {
        set_err(err, cap, "Neopixel is not open");
        return -1;
    }
    sl = &g_neo_slots[slot];
    if (idx >= sl->count) {
        set_err(err, cap, "index must be from 0 to %u", (unsigned)(sl->count - 1u));
        return -1;
    }
    if (has_w && sl->bpp != 4u) {
        set_err(err, cap, "white channel is only valid for GRBW or RGBW");
        return -1;
    }
    px = &sl->pixels[(size_t)idx * 4u];
    px[0] = r; px[1] = g; px[2] = b; px[3] = has_w ? w : 0u;
    return 0;
}

int chaino_dev_neo_get(uint8_t slot, uint16_t idx, uint8_t out_rgba[4],
                       uint8_t *out_bpp, char *err, size_t cap) {
    ch_NeoSlot *sl;
    if (slot >= RP_NEO_MAX_INST || !g_neo_slots[slot].active) {
        set_err(err, cap, "Neopixel is not open");
        return -1;
    }
    sl = &g_neo_slots[slot];
    if (idx >= sl->count) {
        set_err(err, cap, "index must be from 0 to %u", (unsigned)(sl->count - 1u));
        return -1;
    }
    memcpy(out_rgba, &sl->pixels[(size_t)idx * 4u], 4u);
    if (out_bpp != NULL)
        *out_bpp = sl->bpp;
    return 0;
}

int chaino_dev_neo_fill(uint8_t slot, uint8_t r, uint8_t g, uint8_t b,
                        uint8_t w, int has_w, char *err, size_t cap) {
    ch_NeoSlot *sl;
    uint16_t i;
    if (slot >= RP_NEO_MAX_INST || !g_neo_slots[slot].active) {
        set_err(err, cap, "Neopixel is not open");
        return -1;
    }
    sl = &g_neo_slots[slot];
    if (has_w && sl->bpp != 4u) {
        set_err(err, cap, "white channel is only valid for GRBW or RGBW");
        return -1;
    }
    for (i = 0; i < sl->count; i++) {
        uint8_t *px = &sl->pixels[(size_t)i * 4u];
        px[0] = r; px[1] = g; px[2] = b; px[3] = has_w ? w : 0u;
    }
    return 0;
}

int chaino_dev_neo_set_brightness(uint8_t slot, double ratio, char *err, size_t cap) {
    if (slot >= RP_NEO_MAX_INST || !g_neo_slots[slot].active) {
        set_err(err, cap, "Neopixel is not open");
        return -1;
    }
    if (!isfinite(ratio) || ratio < -RP_DUTY_EPS || ratio > 1.0 + RP_DUTY_EPS) {
        set_err(err, cap, "brightness must be from 0 to 1");
        return -1;
    }
    if (ratio < 0.0) ratio = 0.0;
    if (ratio > 1.0) ratio = 1.0;
    g_neo_slots[slot].brightness = ratio;
    return 0;
}

int chaino_dev_neo_get_brightness(uint8_t slot, double *out_ratio, char *err, size_t cap) {
    if (slot >= RP_NEO_MAX_INST || !g_neo_slots[slot].active) {
        set_err(err, cap, "Neopixel is not open");
        return -1;
    }
    if (out_ratio != NULL)
        *out_ratio = g_neo_slots[slot].brightness;
    return 0;
}

int chaino_dev_neo_get_count(uint8_t slot, uint16_t *out_count, char *err, size_t cap) {
    if (slot >= RP_NEO_MAX_INST || !g_neo_slots[slot].active) {
        set_err(err, cap, "Neopixel is not open");
        return -1;
    }
    if (out_count != NULL)
        *out_count = g_neo_slots[slot].count;
    return 0;
}

int chaino_dev_neo_show(uint8_t slot, char *err, size_t cap) {
    ch_NeoSlot *sl;
    uint16_t i;
    uint32_t bright_u8;
    if (slot >= RP_NEO_MAX_INST || !g_neo_slots[slot].active) {
        set_err(err, cap, "Neopixel is not open");
        return -1;
    }
    sl = &g_neo_slots[slot];
    bright_u8 = (uint32_t)(sl->brightness * 255.0 + 0.5);
    if (bright_u8 > 255u)
        bright_u8 = 255u;

    for (i = 0; i < sl->count; i++) {
        const uint8_t *px = &sl->pixels[(size_t)i * 4u];
        uint8_t r = (uint8_t)(((uint32_t)px[0] * bright_u8 + 127u) / 255u);
        uint8_t g = (uint8_t)(((uint32_t)px[1] * bright_u8 + 127u) / 255u);
        uint8_t b = (uint8_t)(((uint32_t)px[2] * bright_u8 + 127u) / 255u);
        uint8_t w = (uint8_t)(((uint32_t)px[3] * bright_u8 + 127u) / 255u);
        g_neo_tx_words[i] = neo_pack_word(sl->order, r, g, b, w);
    }
    rp_hal_neopixel_send(sl->sm, sl->bpp, g_neo_tx_words, sl->count, &sl->last_tx_end_us);
    return 0;
}

int chaino_dev_neo_show_packed(uint8_t slot, uint16_t count, const uint8_t *rgba_bytes,
                               char *err, size_t cap) {
    ch_NeoSlot *sl;
    uint16_t i;
    if (slot >= RP_NEO_MAX_INST || !g_neo_slots[slot].active) {
        set_err(err, cap, "Neopixel is not open");
        return -1;
    }
    sl = &g_neo_slots[slot];
    if (count != sl->count || rgba_bytes == NULL) {
        set_err(err, cap, "Neopixel frame count mismatch");
        return -1;
    }
    for (i = 0; i < count; i++) {
        const uint8_t *p = &rgba_bytes[(size_t)i * 4u];
        g_neo_tx_words[i] = neo_pack_word(sl->order, p[0], p[1], p[2], p[3]);
    }
    rp_hal_neopixel_send(sl->sm, sl->bpp, g_neo_tx_words, sl->count, &sl->last_tx_end_us);
    return 0;
}

void chaino_dev_neo_close(uint8_t slot) {
    ch_NeoSlot *sl;
    if (slot >= RP_NEO_MAX_INST)
        return;
    sl = &g_neo_slots[slot];
    if (!sl->active)
        return;
    neo_send_blackout(sl);
    rp_hal_neopixel_close(sl->pin, sl->sm, &sl->last_tx_end_us);
    if (sl->pin < RP_MAX_PINS && g_pin_owner[sl->pin] == RP_OWN_NEOPIXEL)
        g_pin_owner[sl->pin] = RP_OWN_NONE;
    sl->active = 0;
    sl->sm = -1;
}

/* ---------------- Tone (exclusive PWM slice + Core 0 hardware alarm) ---------------- */

static void tone_expire_cb(uint8_t slice, uint32_t gen) {
    ch_PwmSliceState *sl;
    if (slice >= RP_PWM_SLICES)
        return;
    sl = &g_pwm_slices[slice];
    /* Generation guard: ignore stale alarm if play()/stop()/close() already superseded it */
    if (!sl->tone_owned || sl->tone_gen != gen)
        return;
    rp_hal_tone_stop(sl->tone_pin, slice, (uint8_t)(sl->tone_pin & 1u));
}

int chaino_dev_tone_open(uint32_t pin, char *err, size_t cap) {
    uint8_t slice, chan;
    ch_PwmSliceState *sl;

    if (check_gpio_free(pin, err, cap) != 0)
        return -1;
    slice = (uint8_t)((pin >> 1) & 7u);
    chan = (uint8_t)(pin & 1u);
    sl = &g_pwm_slices[slice];

    if (sl->tone_owned) {
        set_err(err, cap, "PWM slice %u is already used by Tone on GPIO %u; close it or use another slice",
                (unsigned)slice, (unsigned)sl->tone_pin);
        return -1;
    }
    if (sl->refcount > 0) {
        uint8_t other = sl->chan_used[0] ? sl->chan_pin[0] : sl->chan_pin[1];
        set_err(err, cap, "PWM slice %u is already in use by Pwm on GPIO %u; close it or use another slice",
                (unsigned)slice, (unsigned)other);
        return -1;
    }
    if (rp_hal_tone_open(pin, slice, chan) != 0) {
        set_err(err, cap, "failed to open Tone on GPIO %u", (unsigned)pin);
        return -1;
    }

    sl->tone_owned = 1;
    sl->tone_pin = (uint8_t)pin;
    sl->tone_gen++;
    g_pin_owner[pin] = RP_OWN_TONE;
    return 0;
}

int chaino_dev_tone_play(uint32_t pin, double hz, int has_ms, uint32_t duration_ms,
                         char *err, size_t cap) {
    uint8_t slice, chan;
    uint32_t div16 = 0;
    uint16_t top = 0;
    ch_PwmSliceState *sl;

    if (pin >= RP_MAX_PINS || g_pin_owner[pin] != RP_OWN_TONE) {
        set_err(err, cap, "Tone on GPIO %u is not open", (unsigned)pin);
        return -1;
    }
    if (!isfinite(hz) || hz < CH_TONE_MIN_HZ || hz > CH_TONE_MAX_HZ) {
        set_err(err, cap, "frequency must be a finite number from 20 to 20000 Hz");
        return -1;
    }
    if (has_ms) {
        if (duration_ms == 0u) {
            set_err(err, cap, "duration must be >= 1 ms (omit duration to play continuously until stop())");
            return -1;
        }
        if (duration_ms > CH_TONE_MAX_MS) {
            set_err(err, cap, "duration must be <= %u ms", (unsigned)CH_TONE_MAX_MS);
            return -1;
        }
    }
    if (rp_hal_pwm_calc(hz, &div16, &top, NULL) != 0) {
        set_err(err, cap, "frequency %.2f Hz cannot be represented on this clock", hz);
        return -1;
    }

    slice = (uint8_t)((pin >> 1) & 7u);
    chan = (uint8_t)(pin & 1u);
    sl = &g_pwm_slices[slice];
    sl->tone_gen++;

    if (rp_hal_tone_start(pin, slice, chan, div16, top, has_ms ? duration_ms : 0u,
                          sl->tone_gen, tone_expire_cb) != 0) {
        rp_hal_tone_stop(pin, slice, chan);
        set_err(err, cap, "failed to schedule Tone timer on GPIO %u", (unsigned)pin);
        return -1;
    }
    return 0;
}

int chaino_dev_tone_stop(uint32_t pin, char *err, size_t cap) {
    uint8_t slice, chan;
    if (pin >= RP_MAX_PINS || g_pin_owner[pin] != RP_OWN_TONE) {
        set_err(err, cap, "Tone on GPIO %u is not open", (unsigned)pin);
        return -1;
    }
    slice = (uint8_t)((pin >> 1) & 7u);
    chan = (uint8_t)(pin & 1u);
    g_pwm_slices[slice].tone_gen++;
    rp_hal_tone_stop(pin, slice, chan);
    return 0;
}

void chaino_dev_tone_close(uint32_t pin) {
    if (pin < RP_MAX_PINS && g_pin_owner[pin] == RP_OWN_TONE) {
        uint8_t slice = (uint8_t)((pin >> 1) & 7u);
        uint8_t chan = (uint8_t)(pin & 1u);
        ch_PwmSliceState *sl = &g_pwm_slices[slice];
        sl->tone_gen++;
        rp_hal_tone_close(pin, slice, chan);
        sl->tone_owned = 0;
        sl->tone_pin = 0;
        g_pin_owner[pin] = RP_OWN_NONE;
    }
}

/* ---------------- User Bus Primitives (I2c, Spi, Uart, Pio) ---------------- */
#include "chaino_bus.inc"

/* ---------------- Global Device Reset ---------------- */

void chaino_dev_reset(void) {
    uint32_t p, s, n;
    chaino_bus_reset();
    for (n = 0; n < RP_NEO_MAX_INST; n++) {
        chaino_dev_neo_close((uint8_t)n);
        memset(&g_neo_slots[n], 0, sizeof g_neo_slots[n]);
        g_neo_slots[n].sm = -1;
    }
    for (p = 0; p < RP_MAX_PINS; p++) {
        switch (g_pin_owner[p]) {
        case RP_OWN_PIN:
            chaino_dev_pin_close(p);
            break;
        case RP_OWN_ADC:
            chaino_dev_adc_close(p);
            break;
        case RP_OWN_PWM:
            chaino_dev_pwm_close(p);
            break;
        case RP_OWN_TONE:
            chaino_dev_tone_close(p);
            break;
        default:
            g_pin_owner[p] = RP_OWN_NONE;
            break;
        }
        chaino_dev_pin_bump_gen(p);
    }
    for (s = 0; s < RP_PWM_SLICES; s++) {
        uint32_t prev_gen = g_pwm_slices[s].tone_gen + 1u;
        memset(&g_pwm_slices[s], 0, sizeof g_pwm_slices[s]);
        g_pwm_slices[s].tone_gen = prev_gen;
    }
    rp_hal_pin_event_clear();
}

/* Count shared PIO programs once, including state machines without output pins. */
void chaino_dev_usage(uint8_t *owners, uint8_t *slices, uint8_t *sms, uint8_t *words) {
    unsigned programs = 0;
    *slices = *sms = *words = 0;
    for (unsigned i = 0; i < 30; ++i) {
        owners[i] = g_pin_owner[i];
        if (owners[i] == RP_OWN_PWM || owners[i] == RP_OWN_TONE)
            *slices |= 1u << ((i >> 1) & 7u);
    }
    for (unsigned i = 0; i < RP_PIO_MAX_SLOTS; ++i) {
        const ch_PioSlot *p = &g_pio_slots[i];
        if (!p->active) continue;
        *sms |= 1u << p->sm;
        if (!(programs & (1u << p->prog_slot))) *words += p->len;
        programs |= 1u << p->prog_slot;
    }
}
