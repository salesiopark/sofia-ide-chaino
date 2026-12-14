/* Shared local RP2040 hardware device engine (Pin, Adc, Pwm, Neopixel, Tone).
   Used identically by both local Sofia calls (addr == 0) and I2C slave service loop,
   eliminating local vs remote behavioral drift. */
#ifndef CHAINO_DEV_H
#define CHAINO_DEV_H

#include <stddef.h>
#include <stdint.h>
#include "rp_hal.h"

#define RP_MAX_PINS       30u
#define RP_PWM_SLICES     8u
#define RP_PWM_DEF_FREQ   1000.0
#define RP_PWM_MIN_FREQ   8.0
#define RP_PWM_MAX_FREQ   1000000.0
#define RP_DUTY_EPS       1e-9

enum {
    RP_OWN_NONE     = 0,
    RP_OWN_PIN      = 1,
    RP_OWN_ADC      = 2,
    RP_OWN_PWM      = 3,
    RP_OWN_NEOPIXEL = 4,
    RP_OWN_TONE     = 5
};

/* Reset and safely release every local hardware resource (uses static tables only;
   100% safe to call after sf_close()). */
void chaino_dev_reset(void);

/* Validation helpers */
int chaino_dev_is_user_gpio(int64_t pin);
int chaino_dev_is_adc_pin(int64_t pin);
uint8_t chaino_dev_pin_owner_kind(uint32_t pin);
const char *chaino_dev_owner_name(uint8_t kind);

/* Pin */
int chaino_dev_pin_open(uint32_t pin, uint8_t mode, int initial_out, char *err, size_t err_cap);
int chaino_dev_pin_read(uint32_t pin, int *out_val, char *err, size_t err_cap);
int chaino_dev_pin_write(uint32_t pin, int val, char *err, size_t err_cap);
int chaino_dev_pin_toggle(uint32_t pin, char *err, size_t err_cap);
int chaino_dev_pin_set_mode(uint32_t pin, uint8_t mode, int initial_out, int has_init,
                            int irq_active, char *err, size_t err_cap);
int chaino_dev_pin_get_mode(uint32_t pin, uint8_t *out_mode, char *err, size_t err_cap);
void chaino_dev_pin_close(uint32_t pin);
uint32_t chaino_dev_pin_gen(uint32_t pin);
void chaino_dev_pin_bump_gen(uint32_t pin);

/* Adc */
int chaino_dev_adc_open(uint32_t pin, char *err, size_t err_cap);
int chaino_dev_adc_read(uint32_t pin, double *out_ratio, char *err, size_t err_cap);
void chaino_dev_adc_close(uint32_t pin);

/* Pwm */
int chaino_dev_pwm_open(uint32_t pin, double req_hz, char *err, size_t err_cap);
int chaino_dev_pwm_set_duty(uint32_t pin, double ratio, char *err, size_t err_cap);
int chaino_dev_pwm_get_duty(uint32_t pin, double *out_ratio, char *err, size_t err_cap);
int chaino_dev_pwm_set_freq(uint32_t pin, double req_hz, char *err, size_t err_cap);
int chaino_dev_pwm_get_freq(uint32_t pin, double *out_hz, char *err, size_t err_cap);
void chaino_dev_pwm_close(uint32_t pin);

/* Neopixel */
int chaino_dev_neo_open(uint32_t pin, uint16_t count, uint8_t order,
                        uint8_t *out_slot, char *err, size_t err_cap);
int chaino_dev_neo_set(uint8_t slot, uint16_t idx, uint8_t r, uint8_t g, uint8_t b,
                       uint8_t w, int has_w, char *err, size_t err_cap);
int chaino_dev_neo_get(uint8_t slot, uint16_t idx, uint8_t out_rgba[4],
                       uint8_t *out_bpp, char *err, size_t err_cap);
int chaino_dev_neo_fill(uint8_t slot, uint8_t r, uint8_t g, uint8_t b,
                        uint8_t w, int has_w, char *err, size_t err_cap);
int chaino_dev_neo_set_brightness(uint8_t slot, double ratio, char *err, size_t err_cap);
int chaino_dev_neo_get_brightness(uint8_t slot, double *out_ratio, char *err, size_t err_cap);
int chaino_dev_neo_get_count(uint8_t slot, uint16_t *out_count, char *err, size_t err_cap);
int chaino_dev_neo_show(uint8_t slot, char *err, size_t err_cap);
int chaino_dev_neo_show_packed(uint8_t slot, uint16_t count, const uint8_t *rgba_bytes,
                               char *err, size_t err_cap);
int chaino_dev_neo_find_by_pin(uint32_t pin, uint8_t *out_slot);
void chaino_dev_neo_close(uint8_t slot);

/* Tone (exclusive PWM slice owner + Core 0 hardware duration alarm) */
int chaino_dev_tone_open(uint32_t pin, char *err, size_t err_cap);
int chaino_dev_tone_play(uint32_t pin, double hz, int has_ms, uint32_t duration_ms,
                         char *err, size_t err_cap);
int chaino_dev_tone_stop(uint32_t pin, char *err, size_t err_cap);
void chaino_dev_tone_close(uint32_t pin);

#endif
