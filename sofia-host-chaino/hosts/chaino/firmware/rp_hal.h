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
#define RP_MODULE_OFFSET     0x140000u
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

#define CH_FW_VERSION "0.6.0"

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
#define CH_I2C_DEFAULT_HZ    400000u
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
#define RP_EDGE_BOTH         (RP_EDGE_RISE | RP_EDGE_FALL)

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
void rp_hal_sleep_us_step(uint32_t us);
void rp_hal_delay_ms_raw(uint32_t ms); /* waits real ms ignoring stop flag (used by cleanup RPC) */
void rp_hal_delay_us_raw(uint32_t us); /* waits real us ignoring stop flag (used by cleanup RPC) */
uint32_t rp_hal_rand32(void);          /* hardware ROSC / OS entropy 32-bit random */
int rp_hal_stop_requested(void);
void rp_hal_begin_exit_hooks(void *vm_state, uint32_t budget_ms);
void rp_hal_end_exit_hooks(void);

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
int rp_hal_gpio_irq_enable(uint32_t pin, uint32_t edge_mask);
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
#define CH_I2C_OK            0
#define CH_I2C_ERR_NACK     -1 /* 7-bit address NACK (node absent; zero bytes written) */
#define CH_I2C_ERR_TIMEOUT  -2
#define CH_I2C_ERR_BUS      -3 /* bus stuck or hardware abort */
#define CH_I2C_ERR_ARB_LOST -4 /* arbitration lost (bus collision / dual Master) */
#define CH_I2C_ERR_PARTIAL  -5 /* mid-frame data NACK / partial transfer */

int rp_hal_i2c_master_init(uint32_t baud_hz);
void rp_hal_i2c_master_deinit(void);
int rp_hal_i2c_master_write(uint8_t addr, const uint8_t *data, size_t len, uint32_t timeout_us);
int rp_hal_i2c_master_read(uint8_t addr, uint8_t *out, size_t len, uint32_t timeout_us);
int rp_hal_i2c_master_recover(void); /* 9-clock open-drain SCL recovery + STOP + re-init */

/* I2C1 slave mailbox (ISR copies RX frame [32 or 64B] and feeds TX snapshot; Core 0 runs handler) */
int rp_hal_i2c_slave_init(uint8_t addr, uint32_t baud_hz);
void rp_hal_i2c_slave_deinit(void);
int rp_hal_i2c_slave_has_rx(void); /* non-consuming check so OLED SPI yields to I2C */
/* Returns frame length (32 or 64) if a complete frame arrived, 0 if none, -1 if invalid length */
int rp_hal_i2c_slave_poll_rx(uint8_t out_frame[64]);
/* Atomically updates TX response snapshot (len = 32 or 64).
   When require_idle != 0, skips update if a newer RX frame is already pending. */
void rp_hal_i2c_slave_set_tx(const uint8_t *frame, size_t len, int require_idle);
/* Registers pre-encoded constant RECEIVED frames published directly by ISR on RX completion */
void rp_hal_i2c_slave_set_rx_acks(const uint8_t v1_64[64],
                                  const uint8_t v2_32[32],
                                  const uint8_t v2_64[64]);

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

/* ---------------- User Bus Primitives HAL (I2C0, SPI0/1, UART0/1, PIO1) ---------------- */

/* User I2C0 Master (i2c1 is permanently reserved for Chaino I2C chain) */
#define RP_I2C0_MIN_HZ      10000u
#define RP_I2C0_MAX_HZ      1000000u
#define RP_I2C0_DEF_HZ      100000u
#define RP_I2C0_MAX_XFER    512u

int  rp_hal_user_i2c_open(uint32_t sda, uint32_t scl, uint32_t req_hz, uint32_t *out_actual_hz);
int  rp_hal_user_i2c_set_freq(uint32_t req_hz, uint32_t *out_actual_hz);
void rp_hal_user_i2c_close(uint32_t sda, uint32_t scl);
/* Returns bytes transferred (>=0), CH_I2C_ERR_NACK (-1), CH_I2C_ERR_TIMEOUT (-2), CH_I2C_ERR_BUS (-3) */
int  rp_hal_user_i2c_write(uint8_t addr, const uint8_t *data, size_t len, int nostop, uint32_t timeout_us);
int  rp_hal_user_i2c_read(uint8_t addr, uint8_t *out, size_t len, int nostop, uint32_t timeout_us);
int  rp_hal_user_i2c_recover(uint32_t sda, uint32_t scl, uint32_t baud_hz, uint32_t *out_actual_hz);

/* User SPI0/SPI1 Master (spi0 is reserved on CH_HAS_LOCAL_OLED boards) */
#define RP_SPI_DEF_HZ       1000000u
#define RP_SPI_MAX_XFER     1024u
#define RP_SPI_CHUNK_BYTES  64u

uint32_t rp_hal_spi_min_hz(void);
uint32_t rp_hal_spi_max_hz(void);
int  rp_hal_spi_open(uint8_t inst, uint32_t sck, int32_t mosi, int32_t miso,
                     uint32_t req_hz, uint8_t mode, uint32_t *out_actual_hz);
int  rp_hal_spi_set_freq(uint8_t inst, uint32_t req_hz, uint32_t *out_actual_hz);
/* Returns 0=ok, -1=error, -2=stopped */
int  rp_hal_spi_transfer(uint8_t inst, const uint8_t *tx, uint8_t *rx, size_t len, uint8_t fill_byte);
void rp_hal_spi_close(uint8_t inst, uint32_t sck, int32_t mosi, int32_t miso);

/* User UART0/UART1 (512B lock-free SPSC RX ring per UART fed by IRQ) */
#define RP_UART_RING_CAP    512u
#define RP_UART_MIN_BAUD    300u
#define RP_UART_MAX_BAUD    3000000u
#define RP_UART_DEF_BAUD    115200u
#define RP_UART_MAX_XFER    512u

typedef struct rp_UartErrors {
    uint32_t overflow; /* software RX ring full drops */
    uint32_t overrun;  /* hardware OE */
    uint32_t frame;    /* hardware FE */
    uint32_t parity;   /* hardware PE */
    uint32_t brk;      /* hardware BE */
} rp_UartErrors;

int    rp_hal_uart_open(uint8_t inst, int32_t tx, int32_t rx, uint32_t req_baud, uint32_t *out_actual_baud);
int    rp_hal_uart_set_baud(uint8_t inst, uint32_t req_baud, uint32_t *out_actual_baud);
/* Returns 0=ok, -1=timeout, -2=stopped */
int    rp_hal_uart_write_byte_poll(uint8_t inst, uint8_t b, uint32_t timeout_ms);
int    rp_hal_uart_tx_flush(uint8_t inst, uint32_t timeout_ms);
size_t rp_hal_uart_rx_available(uint8_t inst);
int    rp_hal_uart_rx_peek(uint8_t inst, size_t offset, uint8_t *out_byte);
int    rp_hal_uart_rx_pop(uint8_t inst, uint8_t *out_byte);
void   rp_hal_uart_rx_clear(uint8_t inst);
void   rp_hal_uart_get_errors(uint8_t inst, rp_UartErrors *out_err, int clear);
void   rp_hal_uart_close(uint8_t inst, int32_t tx, int32_t rx);

/* User PIO1 State Machines (pio0 is reserved for built-in Neopixel/status LED) */
#define RP_PIO_MAX_INSNS    31u  /* Pico SDK 1.5.1 UB guard: (1u << 32) is UB */
#define RP_PIO_MAX_SLOTS    4u
#define RP_PIO_MAX_PUTALL   512u
#define RP_PIO_FIFO_NONE    0u
#define RP_PIO_FIFO_TX      1u
#define RP_PIO_FIFO_RX      2u

typedef struct rp_PioConfig {
    const uint16_t *insns;
    uint8_t  len;             /* 1..31 */
    uint8_t  wrap_target;     /* 0..len-1 */
    uint8_t  wrap;            /* 0..len-1 */
    uint8_t  entry;           /* 0..len-1 */
    double   freq_hz;
    int8_t   out_base;        /* -1 if unused */
    uint8_t  out_count;
    int8_t   set_base;        /* -1 if unused */
    uint8_t  set_count;
    int8_t   in_base;         /* -1 if unused */
    uint8_t  in_count;
    int8_t   sideset_base;    /* -1 if unused */
    uint8_t  sideset_bits;    /* sideset pin count 0..5 */
    uint8_t  sideset_opt;     /* 0 or 1 */
    uint8_t  sideset_pindirs; /* 0 or 1 */
    int8_t   jmp_pin;         /* -1 if unused */
    uint8_t  out_shift_right;
    uint8_t  autopull;
    uint8_t  pull_thresh;     /* 1..32 */
    uint8_t  in_shift_right;
    uint8_t  autopush;
    uint8_t  push_thresh;     /* 1..32 */
    uint8_t  fifo_join;       /* RP_PIO_FIFO_* */
    uint32_t out_pin_mask;    /* bitmask of pins to pio_gpio_init + set pindirs=OUT */
} rp_PioConfig;

uint32_t rp_hal_pio_sys_hz(void);
int      rp_hal_pio_open(const rp_PioConfig *cfg, int *out_sm, uint8_t *out_offset,
                         uint8_t *out_prog_slot, double *out_actual_hz, char *err, size_t err_cap);
void     rp_hal_pio_start(int sm);
void     rp_hal_pio_stop(int sm);
void     rp_hal_pio_restart(int sm, uint8_t offset, uint8_t entry);
int      rp_hal_pio_set_freq(int sm, double req_hz, double *out_actual_hz);
/* Returns 0=ok, -1=timeout, -2=stopped */
int      rp_hal_pio_put(int sm, uint32_t word, uint32_t timeout_ms);
int      rp_hal_pio_put_all(int sm, const uint32_t *words, size_t count, uint32_t timeout_ms);
int      rp_hal_pio_get(int sm, uint32_t *out_word, uint32_t timeout_ms);
int      rp_hal_pio_wait_tx_empty(int sm, uint32_t timeout_ms);
uint8_t  rp_hal_pio_tx_level(int sm);
uint8_t  rp_hal_pio_rx_level(int sm);
void     rp_hal_pio_clear_fifos(int sm);
void     rp_hal_pio_exec(int sm, uint16_t insn);
void     rp_hal_pio_close(int sm, uint8_t prog_slot, uint32_t out_pin_mask);

#endif
