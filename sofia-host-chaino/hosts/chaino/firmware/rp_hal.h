/* Hardware Abstraction Layer (HAL) for Chaino RP2040 firmware and PC simulator.
   Supports RP2040 board profiles:
     - CH_BOARD_HANA (Chaino_Hana v1 / waveshare_rp2040_zero):
         GP0,1,4,5,6,7,14,15,16,26,27,28,29; ADC GP26..29; I2C1 GP2/3; M/S GP8; Status NeoPixel GP16.
     - CH_BOARD_PICO (Raspberry Pi Pico / Pico W):
         GP0..22, GP26..28; ADC GP26..28; I2C1 GP2/3 (optional). */
#ifndef RP_HAL_H
#define RP_HAL_H

#include <stddef.h>
#include <stdint.h>

/* Flash geometry (2 MiB default: Config A/B 8 KiB right before Slot A/B 512 KiB) */
#ifndef RP_FLASH_TOTAL_BYTES
#define RP_FLASH_TOTAL_BYTES (2u * 1024u * 1024u)
#endif
#define RP_FLASH_SECTOR_SIZE 4096u
#define RP_FLASH_PAGE_SIZE   256u
#define RP_SLOT_SIZE         (256u * 1024u)
#define RP_SLOT_A_OFFSET     (RP_FLASH_TOTAL_BYTES - 2u * RP_SLOT_SIZE)
#define RP_SLOT_B_OFFSET     (RP_FLASH_TOTAL_BYTES - 1u * RP_SLOT_SIZE)
#define RP_CFG_B_OFFSET      (RP_SLOT_A_OFFSET - RP_FLASH_SECTOR_SIZE)
#define RP_CFG_A_OFFSET      (RP_CFG_B_OFFSET - RP_FLASH_SECTOR_SIZE)

/* Board profile selection */
#if defined(CH_BOARD_HANA)
#define CH_BOARD_NAME        "hana"
#define CH_WHO_NAME          "Chaino_Hana"
#define CH_HAS_LOCAL_OLED    0
#ifndef RP_USER_GPIO_MASK
#define RP_USER_GPIO_MASK    0x3C01C0F3u /* GP0,1,4,5,6,7,14,15,16,26,27,28,29 */
#endif
#define RP_ADC_MIN_PIN       26u
#define RP_ADC_MAX_PIN       29u
#define CH_HAS_MS_SWITCH     1
#define CH_PIN_MS_SWITCH     8u
#define CH_HAS_STATUS_NEO    1
#define CH_PIN_STATUS_NEO    16u
#elif defined(CH_BOARD_OLED)
#define CH_BOARD_NAME        "oled"
#define CH_WHO_NAME          "Chaino_Oled"
#define CH_HAS_LOCAL_OLED    1
#ifndef RP_USER_GPIO_MASK
/* Reserve GP2/3 (I2C1), GP4/5/6/7/14 (SPI0 OLED), GP8 (M/S switch) */
#define RP_USER_GPIO_MASK    0x3C018003u /* GP0,1,15,16,26,27,28,29 */
#endif
#define RP_ADC_MIN_PIN       26u
#define RP_ADC_MAX_PIN       29u
#define CH_HAS_MS_SWITCH     1
#define CH_PIN_MS_SWITCH     8u
#define CH_HAS_STATUS_NEO    1
#define CH_PIN_STATUS_NEO    16u
#else
#define CH_BOARD_NAME        "pico"
#define CH_WHO_NAME          "Chaino_Pico"
#define CH_HAS_LOCAL_OLED    0
#ifndef RP_USER_GPIO_MASK
#define RP_USER_GPIO_MASK    0x1C7FFFF3u /* GP0,1,4..22,26..28 (GP2/3 reserved for Chaino I2C1) */
#endif
#define RP_ADC_MIN_PIN       26u
#define RP_ADC_MAX_PIN       28u
#define CH_HAS_MS_SWITCH     0
#define CH_PIN_MS_SWITCH     8u
#define CH_HAS_STATUS_NEO    0
#define CH_PIN_STATUS_NEO    16u
#endif

#if CH_HAS_LOCAL_OLED
#define CH_FW_VERSION "0.4.2"
#else
#define CH_FW_VERSION "0.4.1"
#endif

/* 1.3" SPI OLED hardware constants (SPI0 @ 4 MHz SH1106 spec max, GP4/5/6/7/14) */
#define CH_OLED_WIDTH        128u
#define CH_OLED_HEIGHT       64u
#define CH_OLED_PAGES        8u
#define CH_OLED_FB_BYTES     1024u
#define CH_OLED_SPI_SCK_PIN  6u
#define CH_OLED_SPI_MOSI_PIN 7u
#define CH_OLED_SPI_CS_PIN   5u
#define CH_OLED_SPI_DC_PIN   4u
#define CH_OLED_SPI_RST_PIN  14u
#define CH_OLED_SPI_HZ       4000000u
#ifdef CH_OLED_SSD1306
#define CH_OLED_COL_OFFSET   0u
#else
#define CH_OLED_COL_OFFSET   2u /* SH1106 132-col RAM -> 128-col panel center offset */
#endif

/* Chaino I2C1 bus pins & defaults */
#define CH_I2C_SDA_PIN       2u
#define CH_I2C_SCL_PIN       3u
#define CH_I2C_DEFAULT_HZ    100000u
#define CH_I2C_ADDR_MIN      0x08u
#define CH_I2C_ADDR_MAX      0x77u
#define CH_I2C_ADDR_DEFAULT  0x40u

/* Combined GPIO mode constants (matching chaino.* Sofia constants, zero value overlap) */
#define RP_PIN_OUT           0
#define RP_PIN_IN            1
#define RP_PIN_IN_PULL_UP    2
#define RP_PIN_IN_PULL_DOWN  3

/* Neopixel color order constants (non-overlapping with RP_PIN_* 0..3) */
#define RP_NEO_GRB           10
#define RP_NEO_RGB           11
#define RP_NEO_GRBW          12
#define RP_NEO_RGBW          13

#define RP_NEO_MAX_INST      4u
#define RP_NEO_MAX_LEDS      256u
#define RP_NEO_RESET_US      300u

/* Tone limits */
#define CH_TONE_MIN_HZ       20.0
#define CH_TONE_MAX_HZ       20000.0
#define CH_TONE_MAX_MS       86400000u

/* Board role */
enum {
    CH_ROLE_MASTER = 0,
    CH_ROLE_SLAVE  = 1
};

/* GPIO IRQ edge bitmask (matches Pico SDK GPIO_IRQ_EDGE_FALL=0x4 / RISE=0x8) */
#define RP_EDGE_FALL         0x04u
#define RP_EDGE_RISE         0x08u

/* GPIO IRQ event pushed from ISR into lock-free SPSC ring buffer */
typedef struct rp_PinEvent {
    uint8_t  pin;
    uint8_t  events; /* RP_EDGE_RISE / RP_EDGE_FALL bits */
    uint8_t  level;  /* sampled gpio_get(pin) inside ISR */
    uint8_t  pad;
    uint32_t gen;    /* pin generation counter at ISR time */
} rp_PinEvent;

/* Time & stop coordination */
uint64_t rp_hal_millis(void);
uint64_t rp_hal_micros(void);
void rp_hal_sleep_ms_step(uint32_t ms);
void rp_hal_delay_ms_raw(uint32_t ms); /* waits real ms ignoring stop flag (used by cleanup RPC) */
int rp_hal_stop_requested(void);

/* Board status LED / NeoPixel, M/S switch, info */
void rp_hal_led(int on);
void rp_hal_led_restore(void);
int rp_hal_read_role(void); /* CH_ROLE_MASTER or CH_ROLE_SLAVE (read at boot) */
void rp_hal_status_rgb(uint8_t r, uint8_t g, uint8_t b); /* Hana GP16 status NeoPixel (safe no-op on Pico) */
double rp_hal_temp_c(void);
void rp_hal_board_id(char out_hex[17]);

/* GPIO & IRQ ring buffer (Core 0 only) */
int rp_hal_gpio_init(uint32_t pin, int mode, int initial_out);
void rp_hal_gpio_deinit(uint32_t pin);
int rp_hal_gpio_read(uint32_t pin);
int rp_hal_gpio_get_out_level(uint32_t pin);
void rp_hal_gpio_write(uint32_t pin, int value);
int rp_hal_gpio_irq_enable(uint32_t pin, int enable);
void rp_hal_gpio_set_gen(uint32_t pin, uint32_t gen);
int rp_hal_pin_event_pop(rp_PinEvent *out);
void rp_hal_pin_event_clear(void);
uint32_t rp_hal_pin_event_drops(void);

/* PWM (8 slices x 2 channels, 64-bit divider calculation, TOP <= 65534) */
uint32_t rp_hal_pwm_sys_hz(void);
int rp_hal_pwm_calc(double req_hz, uint32_t *out_div16, uint16_t *out_top, double *out_actual_hz);
int rp_hal_pwm_channel_open(uint32_t pin, uint8_t slice, uint8_t chan,
                            uint32_t div16, uint16_t top, int first_on_slice);
void rp_hal_pwm_slice_set_freq(uint8_t slice, uint32_t div16, uint16_t top);
void rp_hal_pwm_channel_set_level(uint8_t slice, uint8_t chan, uint16_t level);
void rp_hal_pwm_channel_close(uint32_t pin, uint8_t slice, uint8_t chan, int stop_slice);

/* Tone (PWM slice owner + Core 0 hardware alarm for duration auto-stop, guaranteed LOW on stop) */
typedef void (*ch_ToneExpireFn)(uint8_t slice, uint32_t gen);
int rp_hal_tone_open(uint32_t pin, uint8_t slice, uint8_t chan);
int rp_hal_tone_start(uint32_t pin, uint8_t slice, uint8_t chan,
                      uint32_t div16, uint16_t top, uint32_t duration_ms,
                      uint32_t gen, ch_ToneExpireFn on_expire);
void rp_hal_tone_stop(uint32_t pin, uint8_t slice, uint8_t chan);
void rp_hal_tone_close(uint32_t pin, uint8_t slice, uint8_t chan);

/* ADC (profile-specific RP_ADC_MIN_PIN .. RP_ADC_MAX_PIN -> channels 0..3) */
int rp_hal_adc_init(uint32_t pin);
void rp_hal_adc_deinit(uint32_t pin);
uint16_t rp_hal_adc_read_raw(uint32_t pin);

/* Neopixel (PIO0 WS2812/SK6812 5/5/9 @ 15.2 MHz, up to RP_NEO_MAX_INST state machines) */
int rp_hal_neopixel_open(uint32_t pin, uint8_t bpp, int *out_sm);
void rp_hal_neopixel_send(int sm, uint8_t bpp, const uint32_t *words, uint16_t count, uint64_t *last_end_us);
void rp_hal_neopixel_close(uint32_t pin, int sm, uint64_t *last_end_us);

/* Chaino I2C1 bus HAL (Master & Slave) */
#define CH_I2C_OK          0
#define CH_I2C_ERR_NACK   -1
#define CH_I2C_ERR_TIMEOUT -2
#define CH_I2C_ERR_BUS    -3

int rp_hal_i2c_master_init(uint32_t baud_hz);
void rp_hal_i2c_master_deinit(void);
int rp_hal_i2c_master_write(uint8_t addr, const uint8_t *data, size_t len, uint32_t timeout_us);
int rp_hal_i2c_master_read(uint8_t addr, uint8_t *out, size_t len, uint32_t timeout_us);
int rp_hal_i2c_master_recover(void); /* 9-clock open-drain SCL recovery + STOP + re-init */

/* I2C1 slave mailbox (ISR copies RX frame and feeds TX snapshot; Core 0 runs handler) */
int rp_hal_i2c_slave_init(uint8_t addr, uint32_t baud_hz);
void rp_hal_i2c_slave_deinit(void);
int rp_hal_i2c_slave_has_rx(void); /* non-consuming check so OLED SPI yields to I2C */
int rp_hal_i2c_slave_poll_rx(uint8_t out_frame[64]); /* returns 1 if a complete 64B request arrived */
void rp_hal_i2c_slave_set_tx(const uint8_t frame[64]); /* atomically updates TX response snapshot */

/* Local 1.3" SPI OLED hardware HAL (implemented in rp_hal_pico.c / sim_rp2040.c) */
int  rp_hal_oled_hw_init(void);
void rp_hal_oled_hw_set_power(int on);
void rp_hal_oled_hw_set_contrast(uint8_t contrast);
void rp_hal_oled_hw_set_invert(int inv);
void rp_hal_oled_hw_set_rotation(int rot180);
void rp_hal_oled_hw_send_page(uint8_t page, const uint8_t data[128]);

/* Flash HAL (offset relative to external Flash start, 0 .. RP_FLASH_TOTAL_BYTES) */
const uint8_t *rp_hal_flash_xip_ptr(uint32_t flash_offset);
int rp_hal_flash_erase_sector(uint32_t flash_offset); /* Slot A/B sectors */
int rp_hal_flash_program_page(uint32_t flash_offset, const uint8_t *data, size_t len);
int rp_hal_flash_cfg_erase_sector(uint32_t flash_offset); /* Config A/B sectors ONLY (0x17E000..0x17FFFF) */
int rp_hal_flash_cfg_program_page(uint32_t flash_offset, const uint8_t *data, size_t len);

#endif
