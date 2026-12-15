#include "rp_host.h"
/* User bus primitives device engine (I2c, Spi, Uart, Pio) — included by chaino_dev.c.
   Shares g_pin_owner[], check_gpio_free(), and set_err() directly with chaino_dev.c. */
#include "chaino_oled_engine.h"

/* ---------------- RP2040 Hardware Pin Capability Masks ---------------- */
#define RP_MASK_I2C0_SDA  ((1u<<0)|(1u<<4)|(1u<<8)|(1u<<12)|(1u<<16)|(1u<<20)|(1u<<24)|(1u<<28))
#define RP_MASK_I2C0_SCL  ((1u<<1)|(1u<<5)|(1u<<9)|(1u<<13)|(1u<<17)|(1u<<21)|(1u<<25)|(1u<<29))

#define RP_MASK_SPI0_RX   ((1u<<0)|(1u<<4)|(1u<<16)|(1u<<20))
#define RP_MASK_SPI0_SCK  ((1u<<2)|(1u<<6)|(1u<<18)|(1u<<22))
#define RP_MASK_SPI0_TX   ((1u<<3)|(1u<<7)|(1u<<19)|(1u<<23))

#define RP_MASK_SPI1_RX   ((1u<<8)|(1u<<12)|(1u<<24)|(1u<<28))
#define RP_MASK_SPI1_SCK  ((1u<<10)|(1u<<14)|(1u<<26))
#define RP_MASK_SPI1_TX   ((1u<<11)|(1u<<15)|(1u<<27))

#define RP_MASK_UART0_TX  ((1u<<0)|(1u<<12)|(1u<<16)|(1u<<28))
#define RP_MASK_UART0_RX  ((1u<<1)|(1u<<13)|(1u<<17)|(1u<<29))

#define RP_MASK_UART1_TX  ((1u<<4)|(1u<<8)|(1u<<20)|(1u<<24))
#define RP_MASK_UART1_RX  ((1u<<5)|(1u<<9)|(1u<<21)|(1u<<25))

static int pin_in_mask(uint32_t pin, uint32_t mask) {
    return (pin < RP_MAX_PINS) && ((mask & (1u << pin)) != 0u);
}

/* ---------------- User I2C0 Master ---------------- */

typedef struct ch_I2c0State {
    uint8_t  active;
    uint8_t  sda;
    uint8_t  scl;
    uint32_t baud_hz;
} ch_I2c0State;

static ch_I2c0State g_i2c0;

static uint32_t i2c0_timeout_us(size_t len, uint32_t baud_hz) {
    uint64_t hz = baud_hz ? baud_hz : RP_I2C0_DEF_HZ;
    /* ~10 bits per byte + 30 ms margin, capped at 600 ms (< 1500 ms STOP watchdog budget) */
    uint64_t us = ((uint64_t)(len + 2u) * 10ull * 1000000ull) / hz + 30000ull;
    if (us < 30000ull) us = 30000ull;
    if (us > 600000ull) us = 600000ull;
    return (uint32_t)us;
}

int chaino_dev_i2c_open(uint32_t sda, uint32_t scl, uint32_t req_hz,
                        uint32_t *out_actual_hz, char *err, size_t err_cap) {
    if (g_i2c0.active) {
        set_err(err, err_cap, "I2C0 controller is already in use (GP%u/GP%u); call close() first",
                (unsigned)g_i2c0.sda, (unsigned)g_i2c0.scl);
        return -1;
    }
    if (req_hz < RP_I2C0_MIN_HZ || req_hz > RP_I2C0_MAX_HZ) {
        set_err(err, err_cap, "I2c frequency must be from %u to %u Hz",
                (unsigned)RP_I2C0_MIN_HZ, (unsigned)RP_I2C0_MAX_HZ);
        return -1;
    }
    if (sda == scl) {
        set_err(err, err_cap, "I2c SDA and SCL pins must be different");
        return -1;
    }
    if (!pin_in_mask(sda, RP_MASK_I2C0_SDA)) {
        set_err(err, err_cap, "GPIO %u is not a valid I2C0 SDA pin (note: I2C1 GP2/3 is reserved for Chaino chain)",
                (unsigned)sda);
        return -1;
    }
    if (!pin_in_mask(scl, RP_MASK_I2C0_SCL)) {
        set_err(err, err_cap, "GPIO %u is not a valid I2C0 SCL pin (note: I2C1 GP2/3 is reserved for Chaino chain)",
                (unsigned)scl);
        return -1;
    }
    if (check_gpio_free(sda, err, err_cap) != 0) return -1;
    if (check_gpio_free(scl, err, err_cap) != 0) return -1;

    uint32_t actual_hz = req_hz;
    if (rp_hal_user_i2c_open(sda, scl, req_hz, &actual_hz) != CH_I2C_OK) {
        set_err(err, err_cap, "failed to initialize I2C0 on GP%u/GP%u", (unsigned)sda, (unsigned)scl);
        return -1;
    }
    g_pin_owner[sda] = RP_OWN_I2C;
    g_pin_owner[scl] = RP_OWN_I2C;
    g_i2c0.active = 1;
    g_i2c0.sda = (uint8_t)sda;
    g_i2c0.scl = (uint8_t)scl;
    g_i2c0.baud_hz = actual_hz;
    if (out_actual_hz) *out_actual_hz = actual_hz;
    return 0;
}

int chaino_dev_i2c_set_freq(uint32_t req_hz, uint32_t *out_actual_hz, char *err, size_t err_cap) {
    if (!g_i2c0.active) { set_err(err, err_cap, "I2c is closed"); return -1; }
    if (req_hz < RP_I2C0_MIN_HZ || req_hz > RP_I2C0_MAX_HZ) {
        set_err(err, err_cap, "I2c frequency must be from %u to %u Hz",
                (unsigned)RP_I2C0_MIN_HZ, (unsigned)RP_I2C0_MAX_HZ);
        return -1;
    }
    uint32_t actual = req_hz;
    if (rp_hal_user_i2c_set_freq(req_hz, &actual) != CH_I2C_OK) {
        set_err(err, err_cap, "failed to change I2C0 frequency");
        return -1;
    }
    g_i2c0.baud_hz = actual;
    if (out_actual_hz) *out_actual_hz = actual;
    return 0;
}

int chaino_dev_i2c_get_freq(uint32_t *out_hz, char *err, size_t err_cap) {
    if (!g_i2c0.active) { set_err(err, err_cap, "I2c is closed"); return -1; }
    if (out_hz) *out_hz = g_i2c0.baud_hz;
    return 0;
}

static int i2c0_check_addr(uint8_t addr, char *err, size_t err_cap) {
    if (addr < CH_I2C_ADDR_MIN || addr > CH_I2C_ADDR_MAX) {
        set_err(err, err_cap, "I2c address 0x%02X is reserved (valid: 0x08..0x77)", (unsigned)addr);
        return -1;
    }
    return 0;
}

static void i2c0_recover_on_hang(void) {
    uint32_t actual = g_i2c0.baud_hz;
    (void)rp_hal_user_i2c_recover(g_i2c0.sda, g_i2c0.scl, g_i2c0.baud_hz, &actual);
    g_i2c0.baud_hz = actual;
}

int chaino_dev_i2c_scan(uint8_t out_addrs[112], size_t *out_count, int *out_stopped, char *err, size_t err_cap) {
    if (out_stopped) *out_stopped = 0;
    if (!g_i2c0.active) { set_err(err, err_cap, "I2c is closed"); return -1; }
    size_t n = 0;
    for (uint8_t addr = CH_I2C_ADDR_MIN; addr <= CH_I2C_ADDR_MAX; addr++) {
        if (rp_hal_stop_requested()) {
            if (out_stopped) *out_stopped = 1;
            return -1;
        }
        uint8_t dummy = 0;
        rp_host_keepalive();
        int rc = rp_hal_user_i2c_read(addr, &dummy, 1u, 0, 5000u);
        if (rc == 1) {
            if (out_addrs && n < 112u) out_addrs[n] = addr;
            n++;
        } else if (rc == CH_I2C_ERR_TIMEOUT) {
            i2c0_recover_on_hang();
        }
        chaino_oled_service(rp_hal_micros());
    }
    if (out_count) *out_count = n;
    return 0;
}

int chaino_dev_i2c_write(uint8_t addr, const uint8_t *data, size_t len, int *out_stopped, char *err, size_t err_cap) {
    if (out_stopped) *out_stopped = 0;
    if (!g_i2c0.active) { set_err(err, err_cap, "I2c is closed"); return -1; }
    if (i2c0_check_addr(addr, err, err_cap) != 0) return -1;
    if (len == 0u || len > RP_I2C0_MAX_XFER) {
        set_err(err, err_cap, "I2c write length must be from 1 to %u bytes", (unsigned)RP_I2C0_MAX_XFER);
        return -1;
    }
    if (rp_hal_stop_requested()) { if (out_stopped) *out_stopped = 1; return -1; }

    rp_host_keepalive();
    int rc = rp_hal_user_i2c_write(addr, data, len, 0, i2c0_timeout_us(len, g_i2c0.baud_hz));
    if (rc == (int)len) return 0;
    if (rc >= 0) {
        set_err(err, err_cap, "I2c write to 0x%02X partial transfer (%d of %u bytes)",
                (unsigned)addr, rc, (unsigned)len);
        return -1;
    }
    if (rc == CH_I2C_ERR_NACK) {
        set_err(err, err_cap, "I2c NACK from device 0x%02X", (unsigned)addr);
        return -1;
    }
    i2c0_recover_on_hang();
    set_err(err, err_cap, "I2c write to 0x%02X timed out (bus recovered)", (unsigned)addr);
    return -1;
}

int chaino_dev_i2c_read(uint8_t addr, uint8_t *out, size_t len, int *out_stopped, char *err, size_t err_cap) {
    if (out_stopped) *out_stopped = 0;
    if (!g_i2c0.active) { set_err(err, err_cap, "I2c is closed"); return -1; }
    if (i2c0_check_addr(addr, err, err_cap) != 0) return -1;
    if (len == 0u || len > RP_I2C0_MAX_XFER) {
        set_err(err, err_cap, "I2c read length must be from 1 to %u bytes", (unsigned)RP_I2C0_MAX_XFER);
        return -1;
    }
    if (rp_hal_stop_requested()) { if (out_stopped) *out_stopped = 1; return -1; }

    rp_host_keepalive();
    int rc = rp_hal_user_i2c_read(addr, out, len, 0, i2c0_timeout_us(len, g_i2c0.baud_hz));
    if (rc == (int)len) return 0;
    if (rc >= 0) {
        set_err(err, err_cap, "I2c read from 0x%02X partial transfer (%d of %u bytes)",
                (unsigned)addr, rc, (unsigned)len);
        return -1;
    }
    if (rc == CH_I2C_ERR_NACK) {
        set_err(err, err_cap, "I2c NACK from device 0x%02X", (unsigned)addr);
        return -1;
    }
    i2c0_recover_on_hang();
    set_err(err, err_cap, "I2c read from 0x%02X timed out (bus recovered)", (unsigned)addr);
    return -1;
}

int chaino_dev_i2c_write_read(uint8_t addr, const uint8_t *tx, size_t tx_len,
                              uint8_t *rx, size_t rx_len, int *out_stopped, char *err, size_t err_cap) {
    if (out_stopped) *out_stopped = 0;
    if (!g_i2c0.active) { set_err(err, err_cap, "I2c is closed"); return -1; }
    if (i2c0_check_addr(addr, err, err_cap) != 0) return -1;
    if (tx_len == 0u || tx_len > RP_I2C0_MAX_XFER || rx_len == 0u || rx_len > RP_I2C0_MAX_XFER) {
        set_err(err, err_cap, "I2c writeRead lengths must be from 1 to %u bytes", (unsigned)RP_I2C0_MAX_XFER);
        return -1;
    }
    if (rp_hal_stop_requested()) { if (out_stopped) *out_stopped = 1; return -1; }

    /* Repeated START write (nostop=1) followed immediately by read (nostop=0) */
    rp_host_keepalive();
    int rc = rp_hal_user_i2c_write(addr, tx, tx_len, 1, i2c0_timeout_us(tx_len, g_i2c0.baud_hz));
    if (rc != (int)tx_len) {
        /* Reset controller so SDK restart_on_next flag never leaks to next call */
        i2c0_recover_on_hang();
        if (rc >= 0) {
            set_err(err, err_cap, "I2c writeRead write phase partial (%d of %u bytes)", rc, (unsigned)tx_len);
        } else if (rc == CH_I2C_ERR_NACK) {
            set_err(err, err_cap, "I2c NACK from device 0x%02X", (unsigned)addr);
        } else {
            set_err(err, err_cap, "I2c writeRead write phase timed out (bus recovered)");
        }
        return -1;
    }
    if (rp_hal_stop_requested()) {
        i2c0_recover_on_hang();
        if (out_stopped) *out_stopped = 1;
        return -1;
    }
    rc = rp_hal_user_i2c_read(addr, rx, rx_len, 0, i2c0_timeout_us(rx_len, g_i2c0.baud_hz));
    if (rc == (int)rx_len) return 0;
    if (rc >= 0) {
        set_err(err, err_cap, "I2c writeRead read phase partial (%d of %u bytes)", rc, (unsigned)rx_len);
        return -1;
    }
    if (rc == CH_I2C_ERR_NACK) {
        set_err(err, err_cap, "I2c NACK from device 0x%02X during read", (unsigned)addr);
        return -1;
    }
    i2c0_recover_on_hang();
    set_err(err, err_cap, "I2c writeRead read phase timed out (bus recovered)");
    return -1;
}

void chaino_dev_i2c_close(void) {
    if (!g_i2c0.active) return;
    rp_hal_user_i2c_close(g_i2c0.sda, g_i2c0.scl);
    if (g_i2c0.sda < RP_MAX_PINS && g_pin_owner[g_i2c0.sda] == RP_OWN_I2C) g_pin_owner[g_i2c0.sda] = RP_OWN_NONE;
    if (g_i2c0.scl < RP_MAX_PINS && g_pin_owner[g_i2c0.scl] == RP_OWN_I2C) g_pin_owner[g_i2c0.scl] = RP_OWN_NONE;
    memset(&g_i2c0, 0, sizeof g_i2c0);
}

/* ---------------- User SPI0/SPI1 Master ---------------- */

typedef struct ch_SpiState {
    uint8_t  active;
    uint8_t  sck;
    int8_t   mosi;
    int8_t   miso;
    uint32_t baud_hz;
} ch_SpiState;

static ch_SpiState g_spi[2];

int chaino_dev_spi_open(uint32_t sck, int32_t mosi, int32_t miso, uint32_t req_hz, uint8_t mode,
                        uint8_t *out_inst, uint32_t *out_actual_hz, char *err, size_t err_cap) {
    if (mosi < 0 && miso < 0) {
        set_err(err, err_cap, "Spi requires at least one of mosi or miso");
        return -1;
    }
    if (mode > 3u) {
        set_err(err, err_cap, "Spi mode must be 0, 1, 2, or 3");
        return -1;
    }
    uint32_t min_hz = rp_hal_spi_min_hz();
    uint32_t max_hz = rp_hal_spi_max_hz();
    if (req_hz < min_hz || req_hz > max_hz) {
        set_err(err, err_cap, "Spi frequency must be from %u to %u Hz", (unsigned)min_hz, (unsigned)max_hz);
        return -1;
    }

    /* Detect SPI0 vs SPI1 from SCK */
    int inst = -1;
    if (pin_in_mask(sck, RP_MASK_SPI0_SCK)) inst = 0;
    else if (pin_in_mask(sck, RP_MASK_SPI1_SCK)) inst = 1;
    else {
        set_err(err, err_cap, "GPIO %u is not a valid SPI SCK pin", (unsigned)sck);
        return -1;
    }

#if CH_HAS_LOCAL_OLED
    if (inst == 0) {
        set_err(err, err_cap, "SPI0 is reserved for the onboard OLED on %s; use SPI1 pins (SCK GP26, MOSI GP15/27, MISO GP28)",
                CH_WHO_NAME);
        return -1;
    }
#endif

    if (mosi >= 0) {
        uint32_t tx_mask = (inst == 0) ? RP_MASK_SPI0_TX : RP_MASK_SPI1_TX;
        if (!pin_in_mask((uint32_t)mosi, tx_mask)) {
            set_err(err, err_cap, "GPIO %d is not a valid SPI%d MOSI pin", (int)mosi, inst);
            return -1;
        }
    }
    if (miso >= 0) {
        uint32_t rx_mask = (inst == 0) ? RP_MASK_SPI0_RX : RP_MASK_SPI1_RX;
        if (!pin_in_mask((uint32_t)miso, rx_mask)) {
            set_err(err, err_cap, "GPIO %d is not a valid SPI%d MISO pin", (int)miso, inst);
            return -1;
        }
    }
    if ((mosi >= 0 && (uint32_t)mosi == sck) || (miso >= 0 && (uint32_t)miso == sck) ||
        (mosi >= 0 && miso >= 0 && mosi == miso)) {
        set_err(err, err_cap, "Spi pins must be distinct");
        return -1;
    }
    if (g_spi[inst].active) {
        set_err(err, err_cap, "SPI%d controller is already in use; call close() first", inst);
        return -1;
    }

    if (check_gpio_free(sck, err, err_cap) != 0) return -1;
    if (mosi >= 0 && check_gpio_free((uint32_t)mosi, err, err_cap) != 0) return -1;
    if (miso >= 0 && check_gpio_free((uint32_t)miso, err, err_cap) != 0) return -1;

    uint32_t actual = req_hz;
    if (rp_hal_spi_open((uint8_t)inst, sck, mosi, miso, req_hz, mode, &actual) != 0) {
        set_err(err, err_cap, "failed to initialize SPI%d", inst);
        return -1;
    }
    g_pin_owner[sck] = RP_OWN_SPI;
    if (mosi >= 0) g_pin_owner[mosi] = RP_OWN_SPI;
    if (miso >= 0) g_pin_owner[miso] = RP_OWN_SPI;
    g_spi[inst].active = 1;
    g_spi[inst].sck = (uint8_t)sck;
    g_spi[inst].mosi = (int8_t)mosi;
    g_spi[inst].miso = (int8_t)miso;
    g_spi[inst].baud_hz = actual;
    if (out_inst) *out_inst = (uint8_t)inst;
    if (out_actual_hz) *out_actual_hz = actual;
    return 0;
}

int chaino_dev_spi_set_freq(uint8_t inst, uint32_t req_hz, uint32_t *out_actual_hz, char *err, size_t err_cap) {
    if (inst > 1u || !g_spi[inst].active) { set_err(err, err_cap, "Spi is closed"); return -1; }
    uint32_t min_hz = rp_hal_spi_min_hz();
    uint32_t max_hz = rp_hal_spi_max_hz();
    if (req_hz < min_hz || req_hz > max_hz) {
        set_err(err, err_cap, "Spi frequency must be from %u to %u Hz", (unsigned)min_hz, (unsigned)max_hz);
        return -1;
    }
    uint32_t actual = req_hz;
    if (rp_hal_spi_set_freq(inst, req_hz, &actual) != 0) {
        set_err(err, err_cap, "failed to change SPI%u frequency", (unsigned)inst);
        return -1;
    }
    g_spi[inst].baud_hz = actual;
    if (out_actual_hz) *out_actual_hz = actual;
    return 0;
}

int chaino_dev_spi_get_freq(uint8_t inst, uint32_t *out_hz, char *err, size_t err_cap) {
    if (inst > 1u || !g_spi[inst].active) { set_err(err, err_cap, "Spi is closed"); return -1; }
    if (out_hz) *out_hz = g_spi[inst].baud_hz;
    return 0;
}

int chaino_dev_spi_transfer(uint8_t inst, const uint8_t *tx, uint8_t *rx, size_t len,
                            uint8_t fill_byte, int *out_stopped, char *err, size_t err_cap) {
    if (out_stopped) *out_stopped = 0;
    if (inst > 1u || !g_spi[inst].active) { set_err(err, err_cap, "Spi is closed"); return -1; }
    if (tx && g_spi[inst].mosi < 0) { set_err(err, err_cap, "Spi was opened without MOSI pin"); return -1; }
    if (rx && g_spi[inst].miso < 0) { set_err(err, err_cap, "Spi was opened without MISO pin"); return -1; }
    if (len == 0u || len > RP_SPI_MAX_XFER) {
        set_err(err, err_cap, "Spi transfer length must be from 1 to %u bytes", (unsigned)RP_SPI_MAX_XFER);
        return -1;
    }
    int rc = rp_hal_spi_transfer(inst, tx, rx, len, fill_byte);
    if (rc == -2) { if (out_stopped) *out_stopped = 1; return -1; }
    if (rc != 0) { set_err(err, err_cap, "SPI%u transfer failed", (unsigned)inst); return -1; }
    return 0;
}

void chaino_dev_spi_close(uint8_t inst) {
    if (inst > 1u || !g_spi[inst].active) return;
    ch_SpiState *s = &g_spi[inst];
    rp_hal_spi_close(inst, s->sck, s->mosi, s->miso);
    if (s->sck < RP_MAX_PINS && g_pin_owner[s->sck] == RP_OWN_SPI) g_pin_owner[s->sck] = RP_OWN_NONE;
    if (s->mosi >= 0 && g_pin_owner[s->mosi] == RP_OWN_SPI) g_pin_owner[s->mosi] = RP_OWN_NONE;
    if (s->miso >= 0 && g_pin_owner[s->miso] == RP_OWN_SPI) g_pin_owner[s->miso] = RP_OWN_NONE;
    memset(s, 0, sizeof *s);
    s->mosi = -1;
    s->miso = -1;
}

/* ---------------- User UART0/UART1 ---------------- */

typedef struct ch_UartState {
    uint8_t  active;
    int8_t   tx;
    int8_t   rx;
    uint32_t baud;
} ch_UartState;

static ch_UartState g_uart[2];

int chaino_dev_uart_open(int32_t tx, int32_t rx, uint32_t req_baud,
                         uint8_t *out_inst, uint32_t *out_actual_baud, char *err, size_t err_cap) {
    if (tx < 0 && rx < 0) {
        set_err(err, err_cap, "Uart requires at least one of tx or rx pin");
        return -1;
    }
    if (tx >= 0 && rx >= 0 && tx == rx) {
        set_err(err, err_cap, "Uart TX and RX pins must be different");
        return -1;
    }
    if (req_baud < RP_UART_MIN_BAUD || req_baud > RP_UART_MAX_BAUD) {
        set_err(err, err_cap, "Uart baud rate must be from %u to %u",
                (unsigned)RP_UART_MIN_BAUD, (unsigned)RP_UART_MAX_BAUD);
        return -1;
    }

    int inst = -1;
    if (tx >= 0) {
        if (pin_in_mask((uint32_t)tx, RP_MASK_UART0_TX)) inst = 0;
        else if (pin_in_mask((uint32_t)tx, RP_MASK_UART1_TX)) inst = 1;
        else { set_err(err, err_cap, "GPIO %d is not a valid UART TX pin", (int)tx); return -1; }
    }
    if (rx >= 0) {
        int rx_inst = -1;
        if (pin_in_mask((uint32_t)rx, RP_MASK_UART0_RX)) rx_inst = 0;
        else if (pin_in_mask((uint32_t)rx, RP_MASK_UART1_RX)) rx_inst = 1;
        else { set_err(err, err_cap, "GPIO %d is not a valid UART RX pin", (int)rx); return -1; }
        if (inst >= 0 && rx_inst != inst) {
            set_err(err, err_cap, "Uart TX (GP%d -> UART%d) and RX (GP%d -> UART%d) belong to different controllers",
                    (int)tx, inst, (int)rx, rx_inst);
            return -1;
        }
        inst = rx_inst;
    }
    if (g_uart[inst].active) {
        set_err(err, err_cap, "UART%d controller is already in use; call close() first", inst);
        return -1;
    }
    if (tx >= 0 && check_gpio_free((uint32_t)tx, err, err_cap) != 0) return -1;
    if (rx >= 0 && check_gpio_free((uint32_t)rx, err, err_cap) != 0) return -1;

    uint32_t actual = req_baud;
    if (rp_hal_uart_open((uint8_t)inst, tx, rx, req_baud, &actual) != 0) {
        set_err(err, err_cap, "failed to initialize UART%d", inst);
        return -1;
    }
    if (tx >= 0) g_pin_owner[tx] = RP_OWN_UART;
    if (rx >= 0) g_pin_owner[rx] = RP_OWN_UART;
    g_uart[inst].active = 1;
    g_uart[inst].tx = (int8_t)tx;
    g_uart[inst].rx = (int8_t)rx;
    g_uart[inst].baud = actual;
    if (out_inst) *out_inst = (uint8_t)inst;
    if (out_actual_baud) *out_actual_baud = actual;
    return 0;
}

int chaino_dev_uart_set_baud(uint8_t inst, uint32_t req_baud, uint32_t *out_actual_baud, char *err, size_t err_cap) {
    if (inst > 1u || !g_uart[inst].active) { set_err(err, err_cap, "Uart is closed"); return -1; }
    if (req_baud < RP_UART_MIN_BAUD || req_baud > RP_UART_MAX_BAUD) {
        set_err(err, err_cap, "Uart baud rate must be from %u to %u",
                (unsigned)RP_UART_MIN_BAUD, (unsigned)RP_UART_MAX_BAUD);
        return -1;
    }
    uint32_t actual = req_baud;
    if (rp_hal_uart_set_baud(inst, req_baud, &actual) != 0) {
        set_err(err, err_cap, "failed to set UART%u baud rate", (unsigned)inst);
        return -1;
    }
    g_uart[inst].baud = actual;
    if (out_actual_baud) *out_actual_baud = actual;
    return 0;
}

int chaino_dev_uart_get_baud(uint8_t inst, uint32_t *out_baud, char *err, size_t err_cap) {
    if (inst > 1u || !g_uart[inst].active) { set_err(err, err_cap, "Uart is closed"); return -1; }
    if (out_baud) *out_baud = g_uart[inst].baud;
    return 0;
}

int chaino_dev_uart_write(uint8_t inst, const uint8_t *data, size_t len,
                          size_t *out_written, int *out_stopped, char *err, size_t err_cap) {
    if (out_stopped) *out_stopped = 0;
    if (out_written) *out_written = 0;
    if (inst > 1u || !g_uart[inst].active) { set_err(err, err_cap, "Uart is closed"); return -1; }
    if (g_uart[inst].tx < 0) { set_err(err, err_cap, "Uart was opened without TX pin"); return -1; }
    /* Per-byte timeout scales with baud (min 50ms, e.g. 300 baud = 33ms/byte -> 100ms/byte) */
    uint32_t byte_tmo = (uint32_t)((20000u / (g_uart[inst].baud ? g_uart[inst].baud : 115200u)) + 50u);
    if (byte_tmo > 250u) byte_tmo = 250u;
    for (size_t i = 0; i < len; i++) {
        rp_host_keepalive();
        int rc = rp_hal_uart_write_byte_poll(inst, data[i], byte_tmo);
        if (rc == -2) { if (out_stopped) *out_stopped = 1; return -1; }
        if (rc != 0) { set_err(err, err_cap, "UART%u write timed out after %u bytes", (unsigned)inst, (unsigned)i); return -1; }
    }
    if (out_written) *out_written = len;
    return 0;
}

int chaino_dev_uart_flush(uint8_t inst, uint32_t timeout_ms, int *out_stopped, char *err, size_t err_cap) {
    if (out_stopped) *out_stopped = 0;
    if (inst > 1u || !g_uart[inst].active) { set_err(err, err_cap, "Uart is closed"); return -1; }
    if (g_uart[inst].tx < 0) return 0;
    int rc = rp_hal_uart_tx_flush(inst, timeout_ms);
    if (rc == -2) { if (out_stopped) *out_stopped = 1; return -1; }
    if (rc != 0) { set_err(err, err_cap, "UART%u flush timed out", (unsigned)inst); return -1; }
    return 0;
}

int chaino_dev_uart_available(uint8_t inst, size_t *out_avail, char *err, size_t err_cap) {
    if (inst > 1u || !g_uart[inst].active) { set_err(err, err_cap, "Uart is closed"); return -1; }
    if (out_avail) *out_avail = rp_hal_uart_rx_available(inst);
    return 0;
}

int chaino_dev_uart_read(uint8_t inst, uint8_t *out_buf, size_t max_bytes, uint32_t timeout_ms,
                         size_t *out_len, int *out_stopped, char *err, size_t err_cap) {
    if (out_stopped) *out_stopped = 0;
    if (out_len) *out_len = 0;
    if (inst > 1u || !g_uart[inst].active) { set_err(err, err_cap, "Uart is closed"); return -1; }
    if (g_uart[inst].rx < 0) { set_err(err, err_cap, "Uart was opened without RX pin"); return -1; }
    if (max_bytes > RP_UART_MAX_XFER) max_bytes = RP_UART_MAX_XFER;

    uint64_t deadline = rp_hal_millis() + (uint64_t)timeout_ms;
    size_t got = 0;
    while (got < max_bytes) {
        uint8_t b = 0;
        if (rp_hal_uart_rx_pop(inst, &b)) {
            out_buf[got++] = b;
            continue;
        }
        if (rp_hal_stop_requested()) { if (out_stopped) *out_stopped = 1; return -1; }
        if (timeout_ms == 0u || rp_hal_millis() >= deadline) break;
        chaino_oled_service(rp_hal_micros());
        rp_host_keepalive();
        rp_hal_sleep_ms_step(1u);
    }
    if (out_len) *out_len = got;
    return 0;
}

/* Validate UTF-8 sequence starting at peek offset; returns:
   >0 = complete codepoint byte length (1..4),
    0 = incomplete trailing multibyte sequence (leave unconsumed),
   -1 = invalid UTF-8 byte sequence (error, leave unconsumed). */
static int uart_peek_utf8_len(uint8_t inst, size_t off, size_t avail) {
    uint8_t b0 = 0;
    if (!rp_hal_uart_rx_peek(inst, off, &b0)) return 0;
    if (b0 < 0x80u) return 1;
    int need = 0;
    uint32_t cp = 0;
    if ((b0 & 0xE0u) == 0xC0u) { need = 2; cp = b0 & 0x1Fu; }
    else if ((b0 & 0xF0u) == 0xE0u) { need = 3; cp = b0 & 0x0Fu; }
    else if ((b0 & 0xF8u) == 0xF0u) { need = 4; cp = b0 & 0x07u; }
    else return -1;

    if (off + (size_t)need > avail) {
        /* Validate prefix bytes already present so invalid bytes fail immediately */
        for (size_t k = 1u; off + k < avail; k++) {
            uint8_t bk = 0;
            rp_hal_uart_rx_peek(inst, off + k, &bk);
            if ((bk & 0xC0u) != 0x80u) return -1;
        }
        return 0; /* incomplete valid prefix */
    }
    for (int k = 1; k < need; k++) {
        uint8_t bk = 0;
        rp_hal_uart_rx_peek(inst, off + (size_t)k, &bk);
        if ((bk & 0xC0u) != 0x80u) return -1;
        cp = (cp << 6) | (bk & 0x3Fu);
    }
    if ((need == 2 && cp < 0x80u) ||
        (need == 3 && (cp < 0x800u || (cp >= 0xD800u && cp <= 0xDFFFu))) ||
        (need == 4 && (cp < 0x10000u || cp > 0x10FFFFu))) {
        return -1;
    }
    return need;
}

int chaino_dev_uart_read_str(uint8_t inst, uint8_t *out_buf, size_t max_bytes, uint32_t timeout_ms,
                             size_t *out_len, int *out_stopped, char *err, size_t err_cap) {
    if (out_stopped) *out_stopped = 0;
    if (out_len) *out_len = 0;
    if (inst > 1u || !g_uart[inst].active) { set_err(err, err_cap, "Uart is closed"); return -1; }
    if (g_uart[inst].rx < 0) { set_err(err, err_cap, "Uart was opened without RX pin"); return -1; }
    if (max_bytes > RP_UART_MAX_XFER) max_bytes = RP_UART_MAX_XFER;

    uint64_t deadline = rp_hal_millis() + (uint64_t)timeout_ms;
    size_t valid_len = 0;
    while (1) {
        size_t avail = rp_hal_uart_rx_available(inst);
        size_t scan = 0;
        int bad_utf8 = 0;
        while (scan < avail) {
            int clen = uart_peek_utf8_len(inst, scan, avail);
            if (clen < 0) { bad_utf8 = 1; break; }
            if (clen == 0) break; /* incomplete trailing multibyte char */
            if (scan + (size_t)clen > max_bytes) break;
            scan += (size_t)clen;
        }
        valid_len = scan;
        if (bad_utf8 && valid_len == 0u) {
            set_err(err, err_cap, "Uart readStr: invalid UTF-8 byte in RX buffer (use read() for raw bytes)");
            return -1;
        }
        if (avail == RP_UART_RING_CAP - 1u || valid_len >= max_bytes || (valid_len > 0u && (bad_utf8 || timeout_ms == 0u))) break;
        if (rp_hal_stop_requested()) { if (out_stopped) *out_stopped = 1; return -1; }
        if (timeout_ms == 0u || rp_hal_millis() >= deadline) break;
        chaino_oled_service(rp_hal_micros());
        rp_host_keepalive();
        rp_hal_sleep_ms_step(1u);
    }

    for (size_t i = 0; i < valid_len; i++) {
        uint8_t b = 0;
        rp_hal_uart_rx_pop(inst, &b);
        out_buf[i] = b;
    }
    if (out_len) *out_len = valid_len;
    return 0;
}

int chaino_dev_uart_read_line(uint8_t inst, uint8_t *out_buf, size_t cap, uint32_t timeout_ms,
                              int *out_got_line, size_t *out_len, int *out_stopped, char *err, size_t err_cap) {
    if (out_stopped) *out_stopped = 0;
    if (out_got_line) *out_got_line = 0;
    if (out_len) *out_len = 0;
    if (inst > 1u || !g_uart[inst].active) { set_err(err, err_cap, "Uart is closed"); return -1; }
    if (g_uart[inst].rx < 0) { set_err(err, err_cap, "Uart was opened without RX pin"); return -1; }
    if (cap > RP_UART_MAX_XFER) cap = RP_UART_MAX_XFER;

    uint64_t deadline = rp_hal_millis() + (uint64_t)timeout_ms;
    while (1) {
        size_t avail = rp_hal_uart_rx_available(inst);
        int found = -1;
        for (size_t i = 0; i < avail; i++) {
            uint8_t b = 0;
            rp_hal_uart_rx_peek(inst, i, &b);
            if (b == '\n') { found = (int)i; break; }
            if (i >= cap) {
                set_err(err, err_cap, "Uart readLine exceeded %u-byte line limit without newline", (unsigned)cap);
                return -1;
            }
        }
        if (found < 0 && avail >= RP_UART_RING_CAP - 1u) {
            /* The delimiter can never enter a full ring. Discard this bad line
               so the next line can be received, keeping overflow diagnostics. */
            for (size_t i = 0; i < avail; ++i) {
                uint8_t discard;
                rp_hal_uart_rx_pop(inst, &discard);
            }
            set_err(err, err_cap, "Uart readLine: RX buffer full without newline; partial line discarded");
            return -1;
        }
        if (found >= 0) {
            /* Validate UTF-8 before popping so invalid line stays inspectable via read() */
            size_t line_bytes = (size_t)found;
            size_t trim_bytes = line_bytes;
            if (trim_bytes > 0u) {
                uint8_t prev = 0;
                rp_hal_uart_rx_peek(inst, trim_bytes - 1u, &prev);
                if (prev == '\r') trim_bytes--;
            }
            size_t off = 0;
            while (off < trim_bytes) {
                int clen = uart_peek_utf8_len(inst, off, trim_bytes);
                if (clen <= 0) {
                    set_err(err, err_cap, "Uart readLine: invalid UTF-8 in received line (use read() for raw bytes)");
                    return -1;
                }
                off += (size_t)clen;
            }
            for (size_t i = 0; i < trim_bytes; i++) {
                uint8_t b = 0;
                rp_hal_uart_rx_pop(inst, &b);
                out_buf[i] = b;
            }
            /* Consume optional '\r' and '\n' */
            for (size_t i = trim_bytes; i <= line_bytes; i++) {
                uint8_t discard = 0;
                rp_hal_uart_rx_pop(inst, &discard);
            }
            if (out_got_line) *out_got_line = 1;
            if (out_len) *out_len = trim_bytes;
            return 0;
        }
        if (rp_hal_stop_requested()) { if (out_stopped) *out_stopped = 1; return -1; }
        if (timeout_ms == 0u || rp_hal_millis() >= deadline) {
            /* Timeout: keep partial bytes intact in RX ring and return nil */
            return 0;
        }
        chaino_oled_service(rp_hal_micros());
        rp_host_keepalive();
        rp_hal_sleep_ms_step(1u);
    }
}

int chaino_dev_uart_clear(uint8_t inst, char *err, size_t err_cap) {
    if (inst > 1u || !g_uart[inst].active) { set_err(err, err_cap, "Uart is closed"); return -1; }
    rp_hal_uart_rx_clear(inst);
    return 0;
}

int chaino_dev_uart_get_errors(uint8_t inst, rp_UartErrors *out_err, int clear, char *err, size_t err_cap) {
    if (inst > 1u || !g_uart[inst].active) { set_err(err, err_cap, "Uart is closed"); return -1; }
    rp_hal_uart_get_errors(inst, out_err, clear);
    return 0;
}

void chaino_dev_uart_close(uint8_t inst) {
    if (inst > 1u || !g_uart[inst].active) return;
    ch_UartState *u = &g_uart[inst];
    rp_hal_uart_close(inst, u->tx, u->rx);
    if (u->tx >= 0 && g_pin_owner[u->tx] == RP_OWN_UART) g_pin_owner[u->tx] = RP_OWN_NONE;
    if (u->rx >= 0 && g_pin_owner[u->rx] == RP_OWN_UART) g_pin_owner[u->rx] = RP_OWN_NONE;
    memset(u, 0, sizeof *u);
    u->tx = -1;
    u->rx = -1;
}

/* ---------------- User PIO1 State Machines ---------------- */

typedef struct ch_PioSlot {
    uint8_t  active;
    int      sm;
    uint8_t  offset;
    uint8_t  prog_slot;
    uint8_t  len;
    uint8_t  entry;
    uint8_t  fifo_join;
    uint32_t out_pin_mask;
    double   actual_hz;
} ch_PioSlot;

static ch_PioSlot g_pio_slots[RP_PIO_MAX_SLOTS];

static int pio_collect_window(int8_t base, uint8_t count, int is_output,
                              uint32_t *out_mask, char *err, size_t err_cap) {
    if (base < 0 || count == 0u) return 0;
    for (uint8_t k = 0; k < count; k++) {
        uint32_t p = ((uint32_t)base + k) & 31u; /* RP2040 PIO pin window wraps modulo 32 */
        if (!chaino_dev_is_user_gpio((int64_t)p)) {
            set_err(err, err_cap, "PIO pin window includes reserved/invalid GPIO %u", (unsigned)p);
            return -1;
        }
        if (is_output) {
            if (g_pin_owner[p] != RP_OWN_NONE) {
                set_err(err, err_cap, "PIO output GPIO %u is already in use by %s",
                        (unsigned)p, chaino_dev_owner_name(g_pin_owner[p]));
                return -1;
            }
            *out_mask |= (1u << p);
        }
    }
    return 0;
}

int chaino_dev_pio_open(const rp_PioConfig *cfg, uint8_t *out_slot, double *out_actual_hz,
                        char *err, size_t err_cap) {
    if (!cfg || !cfg->insns || cfg->len < 1u || cfg->len > RP_PIO_MAX_INSNS) {
        set_err(err, err_cap, "Pio program must contain 1 to %u instructions", (unsigned)RP_PIO_MAX_INSNS);
        return -1;
    }
    if (cfg->wrap_target >= cfg->len || cfg->wrap >= cfg->len || cfg->entry >= cfg->len) {
        set_err(err, err_cap, "Pio wrapTarget/wrap/entry must be within 0..%u", (unsigned)(cfg->len - 1u));
        return -1;
    }
    if ((uint32_t)cfg->sideset_bits + (cfg->sideset_opt ? 1u : 0u) > 5u) {
        set_err(err, err_cap, "Pio sidesetBits + sidesetOpt must not exceed 5 bits");
        return -1;
    }
    if (cfg->pull_thresh < 1u || cfg->pull_thresh > 32u || cfg->push_thresh < 1u || cfg->push_thresh > 32u) {
        set_err(err, err_cap, "Pio pullThresh/pushThresh must be from 1 to 32");
        return -1;
    }
    /* Validate JMP instruction targets stay inside [0, len-1] */
    for (uint8_t i = 0; i < cfg->len; i++) {
        uint16_t insn = cfg->insns[i];
        if ((insn & 0xE000u) == 0x0000u) {
            uint8_t target = (uint8_t)(insn & 0x1Fu);
            if (target >= cfg->len) {
                set_err(err, err_cap, "Pio instruction %u JMP target %u is out of program bounds (len=%u)",
                        (unsigned)i, (unsigned)target, (unsigned)cfg->len);
                return -1;
            }
        }
    }

    uint32_t out_mask = 0u;
    if (pio_collect_window(cfg->out_base, cfg->out_count, 1, &out_mask, err, err_cap) != 0) return -1;
    if (pio_collect_window(cfg->set_base, cfg->set_count, 1, &out_mask, err, err_cap) != 0) return -1;
    if (cfg->sideset_bits > 0u) {
        if (pio_collect_window(cfg->sideset_base, cfg->sideset_bits, 1, &out_mask, err, err_cap) != 0) return -1;
    }
    if (pio_collect_window(cfg->in_base, cfg->in_count, 0, &out_mask, err, err_cap) != 0) return -1;
    if (cfg->jmp_pin >= 0 && !chaino_dev_is_user_gpio((int64_t)cfg->jmp_pin)) {
        set_err(err, err_cap, "PIO jmpPin GPIO %d is reserved or invalid", (int)cfg->jmp_pin);
        return -1;
    }

    int slot = -1;
    for (int i = 0; i < (int)RP_PIO_MAX_SLOTS; i++) {
        if (!g_pio_slots[i].active) { slot = i; break; }
    }
    if (slot < 0) {
        set_err(err, err_cap, "all %u Pio state machines are in use; call close() first", (unsigned)RP_PIO_MAX_SLOTS);
        return -1;
    }

    rp_PioConfig hal_cfg = *cfg;
    hal_cfg.out_pin_mask = out_mask;

    int sm = -1;
    uint8_t offset = 0u, pslot = 0u;
    double actual_hz = 0.0;
    if (rp_hal_pio_open(&hal_cfg, &sm, &offset, &pslot, &actual_hz, err, err_cap) != 0) {
        return -1;
    }

    for (uint32_t p = 0; p < RP_MAX_PINS; p++) {
        if (out_mask & (1u << p)) g_pin_owner[p] = RP_OWN_PIO;
    }
    ch_PioSlot *ps = &g_pio_slots[slot];
    ps->active = 1;
    ps->sm = sm;
    ps->offset = offset;
    ps->prog_slot = pslot;
    ps->len = cfg->len;
    ps->entry = cfg->entry;
    ps->fifo_join = cfg->fifo_join;
    ps->out_pin_mask = out_mask;
    ps->actual_hz = actual_hz;
    if (out_slot) *out_slot = (uint8_t)slot;
    if (out_actual_hz) *out_actual_hz = actual_hz;
    return 0;
}

static ch_PioSlot *get_pio_slot(uint8_t slot, char *err, size_t err_cap) {
    if (slot >= RP_PIO_MAX_SLOTS || !g_pio_slots[slot].active) {
        set_err(err, err_cap, "Pio is closed");
        return NULL;
    }
    return &g_pio_slots[slot];
}

int chaino_dev_pio_start(uint8_t slot, char *err, size_t err_cap) {
    ch_PioSlot *ps = get_pio_slot(slot, err, err_cap);
    if (!ps) return -1;
    rp_hal_pio_start(ps->sm);
    return 0;
}

int chaino_dev_pio_stop(uint8_t slot, char *err, size_t err_cap) {
    ch_PioSlot *ps = get_pio_slot(slot, err, err_cap);
    if (!ps) return -1;
    rp_hal_pio_stop(ps->sm);
    return 0;
}

int chaino_dev_pio_restart(uint8_t slot, char *err, size_t err_cap) {
    ch_PioSlot *ps = get_pio_slot(slot, err, err_cap);
    if (!ps) return -1;
    rp_hal_pio_restart(ps->sm, ps->offset, ps->entry);
    return 0;
}

int chaino_dev_pio_set_freq(uint8_t slot, double req_hz, double *out_actual_hz, char *err, size_t err_cap) {
    ch_PioSlot *ps = get_pio_slot(slot, err, err_cap);
    if (!ps) return -1;
    double actual = 0.0;
    if (rp_hal_pio_set_freq(ps->sm, req_hz, &actual) != 0) {
        uint32_t sys = rp_hal_pio_sys_hz();
        set_err(err, err_cap, "Pio frequency must be from %.0f to %u Hz",
                (double)sys / 65536.0 + 1.0, (unsigned)sys);
        return -1;
    }
    ps->actual_hz = actual;
    if (out_actual_hz) *out_actual_hz = actual;
    return 0;
}

int chaino_dev_pio_get_freq(uint8_t slot, double *out_hz, char *err, size_t err_cap) {
    ch_PioSlot *ps = get_pio_slot(slot, err, err_cap);
    if (!ps) return -1;
    if (out_hz) *out_hz = ps->actual_hz;
    return 0;
}

int chaino_dev_pio_put(uint8_t slot, uint32_t word, uint32_t timeout_ms, int *out_stopped, char *err, size_t err_cap) {
    if (out_stopped) *out_stopped = 0;
    ch_PioSlot *ps = get_pio_slot(slot, err, err_cap);
    if (!ps) return -1;
    if (ps->fifo_join == RP_PIO_FIFO_RX) {
        set_err(err, err_cap, "Pio.put() cannot be used when fifoJoin is 'rx'");
        return -1;
    }
    int rc = rp_hal_pio_put(ps->sm, word, timeout_ms);
    if (rc == -2) { if (out_stopped) *out_stopped = 1; return -1; }
    if (rc != 0) { set_err(err, err_cap, "Pio.put() timed out (TX FIFO full; is SM started?)"); return -1; }
    return 0;
}

int chaino_dev_pio_put_all(uint8_t slot, const uint32_t *words, size_t count, uint32_t timeout_ms,
                           int *out_stopped, char *err, size_t err_cap) {
    if (out_stopped) *out_stopped = 0;
    ch_PioSlot *ps = get_pio_slot(slot, err, err_cap);
    if (!ps) return -1;
    if (ps->fifo_join == RP_PIO_FIFO_RX) {
        set_err(err, err_cap, "Pio.putAll() cannot be used when fifoJoin is 'rx'");
        return -1;
    }
    int rc = rp_hal_pio_put_all(ps->sm, words, count, timeout_ms);
    if (rc == -2) { if (out_stopped) *out_stopped = 1; return -1; }
    if (rc != 0) { set_err(err, err_cap, "Pio.putAll() timed out (TX FIFO full; is SM started?)"); return -1; }
    return 0;
}

int chaino_dev_pio_get(uint8_t slot, uint32_t timeout_ms, int *out_got, uint32_t *out_word,
                       int *out_stopped, char *err, size_t err_cap) {
    if (out_stopped) *out_stopped = 0;
    if (out_got) *out_got = 0;
    ch_PioSlot *ps = get_pio_slot(slot, err, err_cap);
    if (!ps) return -1;
    if (ps->fifo_join == RP_PIO_FIFO_TX) {
        set_err(err, err_cap, "Pio.get() cannot be used when fifoJoin is 'tx'");
        return -1;
    }
    uint32_t w = 0;
    int rc = rp_hal_pio_get(ps->sm, &w, timeout_ms);
    if (rc == -2) { if (out_stopped) *out_stopped = 1; return -1; }
    if (rc == 0) {
        if (out_got) *out_got = 1;
        if (out_word) *out_word = w;
    }
    return 0;
}

int chaino_dev_pio_wait_tx_empty(uint8_t slot, uint32_t timeout_ms, int *out_stopped, char *err, size_t err_cap) {
    if (out_stopped) *out_stopped = 0;
    ch_PioSlot *ps = get_pio_slot(slot, err, err_cap);
    if (!ps) return -1;
    int rc = rp_hal_pio_wait_tx_empty(ps->sm, timeout_ms);
    if (rc == -2) { if (out_stopped) *out_stopped = 1; return -1; }
    if (rc != 0) { set_err(err, err_cap, "Pio.waitTxEmpty() timed out"); return -1; }
    return 0;
}

int chaino_dev_pio_tx_level(uint8_t slot, uint8_t *out_lvl, char *err, size_t err_cap) {
    ch_PioSlot *ps = get_pio_slot(slot, err, err_cap);
    if (!ps) return -1;
    if (out_lvl) *out_lvl = rp_hal_pio_tx_level(ps->sm);
    return 0;
}

int chaino_dev_pio_rx_level(uint8_t slot, uint8_t *out_lvl, char *err, size_t err_cap) {
    ch_PioSlot *ps = get_pio_slot(slot, err, err_cap);
    if (!ps) return -1;
    if (out_lvl) *out_lvl = rp_hal_pio_rx_level(ps->sm);
    return 0;
}

int chaino_dev_pio_clear_fifos(uint8_t slot, char *err, size_t err_cap) {
    ch_PioSlot *ps = get_pio_slot(slot, err, err_cap);
    if (!ps) return -1;
    rp_hal_pio_clear_fifos(ps->sm);
    return 0;
}

int chaino_dev_pio_exec(uint8_t slot, uint16_t insn, char *err, size_t err_cap) {
    ch_PioSlot *ps = get_pio_slot(slot, err, err_cap);
    if (!ps) return -1;
    /* Relocate JMP target inside program bounds */
    if ((insn & 0xE000u) == 0x0000u) {
        uint8_t target = (uint8_t)(insn & 0x1Fu);
        if (target >= ps->len) {
            set_err(err, err_cap, "Pio.exec() JMP target %u is out of program bounds (len=%u)",
                    (unsigned)target, (unsigned)ps->len);
            return -1;
        }
        insn = (uint16_t)((insn & 0xFFE0u) | ((target + ps->offset) & 0x1Fu));
    }
    rp_hal_pio_exec(ps->sm, insn);
    return 0;
}

void chaino_dev_pio_close(uint8_t slot) {
    if (slot >= RP_PIO_MAX_SLOTS || !g_pio_slots[slot].active) return;
    ch_PioSlot *ps = &g_pio_slots[slot];
    rp_hal_pio_close(ps->sm, ps->prog_slot, ps->out_pin_mask);
    for (uint32_t p = 0; p < RP_MAX_PINS; p++) {
        if ((ps->out_pin_mask & (1u << p)) && g_pin_owner[p] == RP_OWN_PIO) {
            g_pin_owner[p] = RP_OWN_NONE;
        }
    }
    memset(ps, 0, sizeof *ps);
    ps->sm = -1;
}

/* Fast, non-blocking bus reset called FIRST from chaino_dev_reset():
   PIO SMs off -> UART IRQs off -> deinit peripherals -> release pins. */
static void chaino_bus_reset(void) {
    for (uint8_t i = 0; i < RP_PIO_MAX_SLOTS; i++) {
        chaino_dev_pio_close(i);
        g_pio_slots[i].sm = -1;
    }
    for (uint8_t u = 0; u < 2u; u++) {
        chaino_dev_uart_close(u);
        g_uart[u].tx = -1;
        g_uart[u].rx = -1;
    }
    for (uint8_t s = 0; s < 2u; s++) {
        chaino_dev_spi_close(s);
        g_spi[s].mosi = -1;
        g_spi[s].miso = -1;
    }
    chaino_dev_i2c_close();
}
