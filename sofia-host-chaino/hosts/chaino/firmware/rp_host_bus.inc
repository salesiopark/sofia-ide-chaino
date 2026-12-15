/* SofiaScript VM bindings for user bus primitives (I2c, Spi, Uart, Pio) — included by rp_host.c.
   Shares a single 2048-byte static scratch buffer across all 4 classes (Core 0 executes one host call at a time)
   to keep OLED static RAM well within budget. */

#define CH_MAGIC_I2C   0x43484932u /* 'CHI2' */
#define CH_MAGIC_SPI   0x43485350u /* 'CHSP' */
#define CH_MAGIC_UART  0x43485541u /* 'CHUA' */
#define CH_MAGIC_PIO   0x43485049u /* 'CHPI' */

typedef struct ch_I2cData {
    uint32_t magic;
    int      self_ref;
    uint8_t  state;
} ch_I2cData;

typedef struct ch_SpiData {
    uint32_t magic;
    int      self_ref;
    uint8_t  inst;
    uint8_t  state;
} ch_SpiData;

typedef struct ch_UartData {
    uint32_t magic;
    int      self_ref;
    uint8_t  inst;
    uint8_t  state;
} ch_UartData;

typedef struct ch_PioData {
    uint32_t magic;
    int      self_ref;
    uint8_t  slot;
    uint8_t  state;
} ch_PioData;

/* Shared 2048-byte scratch buffer:
   - I2c: tx[0..511], rx[512..1023]
   - Spi: tx[0..1023], rx[1024..2047]
   - Uart: buf[0..511]
   - Pio: words[0..511] (2048 bytes) */
static union {
    uint8_t  bytes[2048];
    uint32_t words[512];
} g_bus_scratch;

/* Shared helper: parse Sofia list of integers 0..255 into dst[0..max_len-1] */
static size_t parse_byte_list(sf_Call *c, int arg_idx, uint8_t *dst, size_t max_len) {
    sf_Value v = sf_arg(c, arg_idx);
    if (sf_type(v) != SF_TYPE_LIST) {
        sf_argerror(c, arg_idx, "must be a list of bytes (0..255)");
    }
    size_t n = sf_listlen(v);
    if (n == 0u || n > max_len) {
        sf_argerror(c, arg_idx, "list length must be from 1 to %u (got %u)", (unsigned)max_len, (unsigned)n);
    }
    for (size_t i = 0; i < n; i++) {
        sf_Value item = sf_listget(v, i);
        if (sf_type(item) != SF_TYPE_NUM) {
            sf_argerror(c, arg_idx, "byte at index %u must be an integer 0..255", (unsigned)i);
        }
        double d = sf_tonumber(item);
        if (isnan(d) || isinf(d) || floor(d) != d || d < 0.0 || d > 255.0) {
            sf_argerror(c, arg_idx, "byte at index %u must be an integer 0..255", (unsigned)i);
        }
        dst[i] = (uint8_t)d;
    }
    return n;
}

static void return_byte_list(sf_Call *c, const uint8_t *src, size_t len) {
    sf_State *S = sf_state(c);
    int base = sf_gettop(S);
    sf_pushlist(S);
    for (size_t i = 0; i < len; i++) {
        sf_pushnum(S, (double)src[i]);
        sf_append(S);
    }
    sf_ret(c, sf_at(S, -1));
    sf_settop(S, base);
}

static int32_t opt_pin_arg(sf_Call *c, int arg_idx) {
    if (arg_idx >= sf_nargs(c) || sf_isnil(c, arg_idx)) return -1;
    sf_Value v = sf_arg(c, arg_idx);
    if (sf_type(v) != SF_TYPE_NUM) {
        sf_argerror(c, arg_idx, "pin must be an integer or nil");
    }
    double d = sf_tonumber(v);
    if (isnan(d) || isinf(d) || floor(d) != d || d < 0.0 || d >= (double)RP_MAX_PINS) {
        sf_argerror(c, arg_idx, "invalid GPIO pin");
    }
    return (int32_t)d;
}

static uint32_t opt_timeout_ms(sf_Call *c, int arg_idx, uint32_t def_ms, uint32_t max_ms) {
    if (arg_idx >= sf_nargs(c) || sf_isnil(c, arg_idx)) return def_ms;
    int64_t v = sf_int(c, arg_idx);
    if (v < 0 || v > (int64_t)max_ms) {
        sf_argerror(c, arg_idx, "timeoutMs must be from 0 to %u", (unsigned)max_ms);
    }
    return (uint32_t)v;
}

/* ---------------- I2c Class (I2C0 Master) ---------------- */

static ch_I2cData *require_i2c(sf_Call *c) {
    ch_I2cData *d = (ch_I2cData *)sf_data(c);
    if (!d || d->magic != CH_MAGIC_I2C || d->state != RP_OBJ_ACTIVE) {
        sf_error(c, "I2c is closed");
    }
    return d;
}

static void i2c_release(sf_Call *c, ch_I2cData *d) {
    if (!d || d->state != RP_OBJ_ACTIVE) return;
    d->state = RP_OBJ_CLOSED;
    chaino_dev_i2c_close();
    if (d->self_ref != 0) {
        int r = d->self_ref;
        d->self_ref = 0;
        sf_unref(sf_state(c), r);
    }
}

static void rp_i2c_init(sf_Call *c) {
    ch_I2cData *d = (ch_I2cData *)sf_data(c);
    if (!d) sf_error(c, "internal error: missing I2c data");
    if (d->state != RP_OBJ_UNINIT) sf_error(c, "I2c is already initialized");

    int64_t sda = sf_int(c, 0);
    int64_t scl = sf_int(c, 1);
    if (sda < 0 || sda >= (int64_t)RP_MAX_PINS) sf_argerror(c, 0, "invalid SDA pin");
    if (scl < 0 || scl >= (int64_t)RP_MAX_PINS) sf_argerror(c, 1, "invalid SCL pin");

    uint32_t req_hz = RP_I2C0_DEF_HZ;
    if (sf_nargs(c) >= 3 && !sf_isnil(c, 2)) {
        int64_t f = sf_int(c, 2);
        if (f < (int64_t)RP_I2C0_MIN_HZ || f > (int64_t)RP_I2C0_MAX_HZ) {
            sf_argerror(c, 2, "frequency must be from %u to %u Hz", (unsigned)RP_I2C0_MIN_HZ, (unsigned)RP_I2C0_MAX_HZ);
        }
        req_hz = (uint32_t)f;
    }

    int self_ref = sf_ref(sf_state(c), sf_self(c));
    if (self_ref == 0) sf_error(c, "out of memory");

    char err[160];
    uint32_t actual = 0;
    if (chaino_dev_i2c_open((uint32_t)sda, (uint32_t)scl, req_hz, &actual, err, sizeof(err)) != 0) {
        sf_unref(sf_state(c), self_ref);
        sf_error(c, "%s", err);
    }
    d->magic = CH_MAGIC_I2C;
    d->self_ref = self_ref;
    d->state = RP_OBJ_ACTIVE;
}

static void rp_i2c_scan(sf_Call *c) {
    (void)require_i2c(c);
    uint8_t addrs[112];
    size_t count = 0;
    int stopped = 0;
    char err[160];
    if (chaino_dev_i2c_scan(addrs, &count, &stopped, err, sizeof(err)) != 0) {
        if (stopped) { sf_request_stop(sf_state(c)); return; }
        sf_error(c, "%s", err);
    }
    return_byte_list(c, addrs, count);
}

static void rp_i2c_write(sf_Call *c) {
    (void)require_i2c(c);
    int64_t addr = sf_int(c, 0);
    if (addr < 0 || addr > 0x7F) sf_argerror(c, 0, "address must be 0x08..0x77");
    size_t n = parse_byte_list(c, 1, g_bus_scratch.bytes, RP_I2C0_MAX_XFER);
    int stopped = 0;
    char err[160];
    if (chaino_dev_i2c_write((uint8_t)addr, g_bus_scratch.bytes, n, &stopped, err, sizeof(err)) != 0) {
        if (stopped) { sf_request_stop(sf_state(c)); return; }
        sf_error(c, "%s", err);
    }
    sf_retnum(c, (double)n);
}

static void rp_i2c_read(sf_Call *c) {
    (void)require_i2c(c);
    int64_t addr = sf_int(c, 0);
    if (addr < 0 || addr > 0x7F) sf_argerror(c, 0, "address must be 0x08..0x77");
    int64_t count = sf_int(c, 1);
    if (count < 1 || count > (int64_t)RP_I2C0_MAX_XFER) {
        sf_argerror(c, 1, "count must be from 1 to %u", (unsigned)RP_I2C0_MAX_XFER);
    }
    int stopped = 0;
    char err[160];
    if (chaino_dev_i2c_read((uint8_t)addr, g_bus_scratch.bytes, (size_t)count, &stopped, err, sizeof(err)) != 0) {
        if (stopped) { sf_request_stop(sf_state(c)); return; }
        sf_error(c, "%s", err);
    }
    return_byte_list(c, g_bus_scratch.bytes, (size_t)count);
}

static void rp_i2c_writeread(sf_Call *c) {
    (void)require_i2c(c);
    int64_t addr = sf_int(c, 0);
    if (addr < 0 || addr > 0x7F) sf_argerror(c, 0, "address must be 0x08..0x77");
    size_t tx_n = parse_byte_list(c, 1, g_bus_scratch.bytes, RP_I2C0_MAX_XFER);
    int64_t rx_n = sf_int(c, 2);
    if (rx_n < 1 || rx_n > (int64_t)RP_I2C0_MAX_XFER) {
        sf_argerror(c, 2, "rxCount must be from 1 to %u", (unsigned)RP_I2C0_MAX_XFER);
    }
    uint8_t *rx_buf = g_bus_scratch.bytes + RP_I2C0_MAX_XFER;
    int stopped = 0;
    char err[160];
    if (chaino_dev_i2c_write_read((uint8_t)addr, g_bus_scratch.bytes, tx_n,
                                  rx_buf, (size_t)rx_n, &stopped, err, sizeof(err)) != 0) {
        if (stopped) { sf_request_stop(sf_state(c)); return; }
        sf_error(c, "%s", err);
    }
    return_byte_list(c, rx_buf, (size_t)rx_n);
}

static void rp_i2c_setfreq(sf_Call *c) {
    (void)require_i2c(c);
    int64_t f = sf_int(c, 0);
    if (f < (int64_t)RP_I2C0_MIN_HZ || f > (int64_t)RP_I2C0_MAX_HZ) {
        sf_argerror(c, 0, "frequency must be from %u to %u Hz", (unsigned)RP_I2C0_MIN_HZ, (unsigned)RP_I2C0_MAX_HZ);
    }
    char err[160];
    uint32_t actual = 0;
    if (chaino_dev_i2c_set_freq((uint32_t)f, &actual, err, sizeof(err)) != 0) sf_error(c, "%s", err);
}

static void rp_i2c_getfreq(sf_Call *c) {
    (void)require_i2c(c);
    uint32_t hz = 0;
    char err[160];
    if (chaino_dev_i2c_get_freq(&hz, err, sizeof(err)) != 0) sf_error(c, "%s", err);
    sf_retnum(c, (double)hz);
}

static void rp_i2c_close(sf_Call *c) {
    ch_I2cData *d = (ch_I2cData *)sf_data(c);
    if (!d || d->magic != CH_MAGIC_I2C) return;
    i2c_release(c, d);
}

static void rp_i2c_free(sf_State *S, void *data) {
    ch_I2cData *d = (ch_I2cData *)data;
    if (!d || d->magic != CH_MAGIC_I2C) return;
    if (d->self_ref != 0) { int r = d->self_ref; d->self_ref = 0; sf_unref(S, r); }
    d->state = RP_OBJ_CLOSED;
}

/* ---------------- Spi Class (SPI0/SPI1 Master) ---------------- */

static ch_SpiData *require_spi(sf_Call *c) {
    ch_SpiData *s = (ch_SpiData *)sf_data(c);
    if (!s || s->magic != CH_MAGIC_SPI || s->state != RP_OBJ_ACTIVE) {
        sf_error(c, "Spi is closed");
    }
    return s;
}

static void spi_release(sf_Call *c, ch_SpiData *s) {
    if (!s || s->state != RP_OBJ_ACTIVE) return;
    s->state = RP_OBJ_CLOSED;
    chaino_dev_spi_close(s->inst);
    if (s->self_ref != 0) {
        int r = s->self_ref;
        s->self_ref = 0;
        sf_unref(sf_state(c), r);
    }
}

static void rp_spi_init(sf_Call *c) {
    ch_SpiData *s = (ch_SpiData *)sf_data(c);
    if (!s) sf_error(c, "internal error: missing Spi data");
    if (s->state != RP_OBJ_UNINIT) sf_error(c, "Spi is already initialized");

    int64_t sck = sf_int(c, 0);
    if (sck < 0 || sck >= (int64_t)RP_MAX_PINS) sf_argerror(c, 0, "invalid SCK pin");
    int32_t mosi = opt_pin_arg(c, 1);
    int32_t miso = opt_pin_arg(c, 2);

    uint32_t req_hz = RP_SPI_DEF_HZ;
    if (sf_nargs(c) >= 4 && !sf_isnil(c, 3)) {
        int64_t f = sf_int(c, 3);
        if (f < (int64_t)rp_hal_spi_min_hz() || f > (int64_t)rp_hal_spi_max_hz()) {
            sf_argerror(c, 3, "frequency must be from %u to %u Hz",
                        (unsigned)rp_hal_spi_min_hz(), (unsigned)rp_hal_spi_max_hz());
        }
        req_hz = (uint32_t)f;
    }
    uint8_t mode = 0u;
    if (sf_nargs(c) >= 5 && !sf_isnil(c, 4)) {
        int64_t m = sf_int(c, 4);
        if (m < 0 || m > 3) sf_argerror(c, 4, "mode must be 0, 1, 2, or 3");
        mode = (uint8_t)m;
    }

    int self_ref = sf_ref(sf_state(c), sf_self(c));
    if (self_ref == 0) sf_error(c, "out of memory");

    uint8_t inst = 0;
    uint32_t actual = 0;
    char err[160];
    if (chaino_dev_spi_open((uint32_t)sck, mosi, miso, req_hz, mode, &inst, &actual, err, sizeof(err)) != 0) {
        sf_unref(sf_state(c), self_ref);
        sf_error(c, "%s", err);
    }
    s->magic = CH_MAGIC_SPI;
    s->self_ref = self_ref;
    s->inst = inst;
    s->state = RP_OBJ_ACTIVE;
}

static void rp_spi_write(sf_Call *c) {
    ch_SpiData *s = require_spi(c);
    size_t n = parse_byte_list(c, 0, g_bus_scratch.bytes, RP_SPI_MAX_XFER);
    int stopped = 0;
    char err[160];
    if (chaino_dev_spi_transfer(s->inst, g_bus_scratch.bytes, NULL, n, 0u, &stopped, err, sizeof(err)) != 0) {
        if (stopped) { sf_request_stop(sf_state(c)); return; }
        sf_error(c, "%s", err);
    }
}

static void rp_spi_read(sf_Call *c) {
    ch_SpiData *s = require_spi(c);
    int64_t count = sf_int(c, 0);
    if (count < 1 || count > (int64_t)RP_SPI_MAX_XFER) {
        sf_argerror(c, 0, "count must be from 1 to %u", (unsigned)RP_SPI_MAX_XFER);
    }
    uint8_t fill = 0u;
    if (sf_nargs(c) >= 2 && !sf_isnil(c, 1)) {
        int64_t fb = sf_int(c, 1);
        if (fb < 0 || fb > 255) sf_argerror(c, 1, "fillByte must be 0..255");
        fill = (uint8_t)fb;
    }
    int stopped = 0;
    char err[160];
    if (chaino_dev_spi_transfer(s->inst, NULL, g_bus_scratch.bytes, (size_t)count, fill, &stopped, err, sizeof(err)) != 0) {
        if (stopped) { sf_request_stop(sf_state(c)); return; }
        sf_error(c, "%s", err);
    }
    return_byte_list(c, g_bus_scratch.bytes, (size_t)count);
}

static void rp_spi_transfer(sf_Call *c) {
    ch_SpiData *s = require_spi(c);
    size_t n = parse_byte_list(c, 0, g_bus_scratch.bytes, RP_SPI_MAX_XFER);
    uint8_t *rx = g_bus_scratch.bytes + RP_SPI_MAX_XFER;
    int stopped = 0;
    char err[160];
    if (chaino_dev_spi_transfer(s->inst, g_bus_scratch.bytes, rx, n, 0u, &stopped, err, sizeof(err)) != 0) {
        if (stopped) { sf_request_stop(sf_state(c)); return; }
        sf_error(c, "%s", err);
    }
    return_byte_list(c, rx, n);
}

static void rp_spi_setfreq(sf_Call *c) {
    ch_SpiData *s = require_spi(c);
    int64_t f = sf_int(c, 0);
    if (f < (int64_t)rp_hal_spi_min_hz() || f > (int64_t)rp_hal_spi_max_hz()) {
        sf_argerror(c, 0, "frequency must be from %u to %u Hz",
                    (unsigned)rp_hal_spi_min_hz(), (unsigned)rp_hal_spi_max_hz());
    }
    uint32_t actual = 0;
    char err[160];
    if (chaino_dev_spi_set_freq(s->inst, (uint32_t)f, &actual, err, sizeof(err)) != 0) sf_error(c, "%s", err);
}

static void rp_spi_getfreq(sf_Call *c) {
    ch_SpiData *s = require_spi(c);
    uint32_t hz = 0;
    char err[160];
    if (chaino_dev_spi_get_freq(s->inst, &hz, err, sizeof(err)) != 0) sf_error(c, "%s", err);
    sf_retnum(c, (double)hz);
}

static void rp_spi_close(sf_Call *c) {
    ch_SpiData *s = (ch_SpiData *)sf_data(c);
    if (!s || s->magic != CH_MAGIC_SPI) return;
    spi_release(c, s);
}

static void rp_spi_free(sf_State *S, void *data) {
    ch_SpiData *s = (ch_SpiData *)data;
    if (!s || s->magic != CH_MAGIC_SPI) return;
    if (s->self_ref != 0) { int r = s->self_ref; s->self_ref = 0; sf_unref(S, r); }
    s->state = RP_OBJ_CLOSED;
}

/* ---------------- Uart Class (UART0/UART1 + 512B RX Ring) ---------------- */

static ch_UartData *require_uart(sf_Call *c) {
    ch_UartData *u = (ch_UartData *)sf_data(c);
    if (!u || u->magic != CH_MAGIC_UART || u->state != RP_OBJ_ACTIVE) {
        sf_error(c, "Uart is closed");
    }
    return u;
}

static void uart_release(sf_Call *c, ch_UartData *u) {
    if (!u || u->state != RP_OBJ_ACTIVE) return;
    u->state = RP_OBJ_CLOSED;
    chaino_dev_uart_close(u->inst);
    if (u->self_ref != 0) {
        int r = u->self_ref;
        u->self_ref = 0;
        sf_unref(sf_state(c), r);
    }
}

static void rp_uart_init(sf_Call *c) {
    ch_UartData *u = (ch_UartData *)sf_data(c);
    if (!u) sf_error(c, "internal error: missing Uart data");
    if (u->state != RP_OBJ_UNINIT) sf_error(c, "Uart is already initialized");

    int32_t tx = opt_pin_arg(c, 0);
    int32_t rx = opt_pin_arg(c, 1);
    uint32_t baud = RP_UART_DEF_BAUD;
    if (sf_nargs(c) >= 3 && !sf_isnil(c, 2)) {
        int64_t b = sf_int(c, 2);
        if (b < (int64_t)RP_UART_MIN_BAUD || b > (int64_t)RP_UART_MAX_BAUD) {
            sf_argerror(c, 2, "baud rate must be from %u to %u",
                        (unsigned)RP_UART_MIN_BAUD, (unsigned)RP_UART_MAX_BAUD);
        }
        baud = (uint32_t)b;
    }

    int self_ref = sf_ref(sf_state(c), sf_self(c));
    if (self_ref == 0) sf_error(c, "out of memory");

    uint8_t inst = 0;
    uint32_t actual = 0;
    char err[160];
    if (chaino_dev_uart_open(tx, rx, baud, &inst, &actual, err, sizeof(err)) != 0) {
        sf_unref(sf_state(c), self_ref);
        sf_error(c, "%s", err);
    }
    u->magic = CH_MAGIC_UART;
    u->self_ref = self_ref;
    u->inst = inst;
    u->state = RP_OBJ_ACTIVE;
}

static void rp_uart_write(sf_Call *c) {
    ch_UartData *u = require_uart(c);
    sf_Value v = sf_arg(c, 0);
    const uint8_t *ptr = NULL;
    size_t len = 0;
    if (sf_type(v) == SF_TYPE_STR) {
        ptr = (const uint8_t *)sf_str(c, 0);
        len = sf_strlen(c, 0);
    } else if (sf_type(v) == SF_TYPE_LIST) {
        size_t n = sf_listlen(v);
        if (n > RP_UART_MAX_XFER) {
            sf_argerror(c, 0, "byte list length must be at most %u", (unsigned)RP_UART_MAX_XFER);
        }
        if (n > 0u) {
            len = parse_byte_list(c, 0, g_bus_scratch.bytes, RP_UART_MAX_XFER);
            ptr = g_bus_scratch.bytes;
        }
    } else {
        sf_argerror(c, 0, "must be a str or a list of bytes (0..255)");
    }

    size_t written = 0;
    int stopped = 0;
    char err[160];
    if (len > 0u && chaino_dev_uart_write(u->inst, ptr, len, &written, &stopped, err, sizeof(err)) != 0) {
        if (stopped) { sf_request_stop(sf_state(c)); return; }
        sf_error(c, "%s", err);
    }
    sf_retnum(c, (double)written);
}

static void rp_uart_available(sf_Call *c) {
    ch_UartData *u = require_uart(c);
    size_t avail = 0;
    char err[160];
    if (chaino_dev_uart_available(u->inst, &avail, err, sizeof(err)) != 0) sf_error(c, "%s", err);
    sf_retnum(c, (double)avail);
}

static void rp_uart_read(sf_Call *c) {
    ch_UartData *u = require_uart(c);
    size_t max_b = RP_UART_MAX_XFER;
    if (sf_nargs(c) >= 1 && !sf_isnil(c, 0)) {
        int64_t m = sf_int(c, 0);
        if (m < 1 || m > (int64_t)RP_UART_MAX_XFER) {
            sf_argerror(c, 0, "maxBytes must be from 1 to %u", (unsigned)RP_UART_MAX_XFER);
        }
        max_b = (size_t)m;
    }
    uint32_t tmo = opt_timeout_ms(c, 1, 0u, 60000u);
    size_t got = 0;
    int stopped = 0;
    char err[160];
    if (chaino_dev_uart_read(u->inst, g_bus_scratch.bytes, max_b, tmo, &got, &stopped, err, sizeof(err)) != 0) {
        if (stopped) { sf_request_stop(sf_state(c)); return; }
        sf_error(c, "%s", err);
    }
    return_byte_list(c, g_bus_scratch.bytes, got);
}

static void rp_uart_readstr(sf_Call *c) {
    ch_UartData *u = require_uart(c);
    size_t max_b = RP_UART_MAX_XFER;
    if (sf_nargs(c) >= 1 && !sf_isnil(c, 0)) {
        int64_t m = sf_int(c, 0);
        if (m < 1 || m > (int64_t)RP_UART_MAX_XFER) {
            sf_argerror(c, 0, "maxBytes must be from 1 to %u", (unsigned)RP_UART_MAX_XFER);
        }
        max_b = (size_t)m;
    }
    uint32_t tmo = opt_timeout_ms(c, 1, 0u, 60000u);
    size_t got = 0;
    int stopped = 0;
    char err[160];
    if (chaino_dev_uart_read_str(u->inst, g_bus_scratch.bytes, max_b, tmo, &got, &stopped, err, sizeof(err)) != 0) {
        if (stopped) { sf_request_stop(sf_state(c)); return; }
        sf_error(c, "%s", err);
    }
    sf_retlstr(c, (const char *)g_bus_scratch.bytes, got);
}

static void rp_uart_readline(sf_Call *c) {
    ch_UartData *u = require_uart(c);
    uint32_t tmo = opt_timeout_ms(c, 0, 0u, 60000u);
    int got_line = 0;
    size_t len = 0;
    int stopped = 0;
    char err[160];
    if (chaino_dev_uart_read_line(u->inst, g_bus_scratch.bytes, RP_UART_MAX_XFER, tmo,
                                  &got_line, &len, &stopped, err, sizeof(err)) != 0) {
        if (stopped) { sf_request_stop(sf_state(c)); return; }
        sf_error(c, "%s", err);
    }
    if (!got_line) {
        sf_retnil(c);
        return;
    }
    sf_retlstr(c, (const char *)g_bus_scratch.bytes, len);
}

static void rp_uart_flush(sf_Call *c) {
    ch_UartData *u = require_uart(c);
    uint32_t tmo = opt_timeout_ms(c, 0, 500u, 10000u);
    int stopped = 0;
    char err[160];
    if (chaino_dev_uart_flush(u->inst, tmo, &stopped, err, sizeof(err)) != 0) {
        if (stopped) { sf_request_stop(sf_state(c)); return; }
        sf_error(c, "%s", err);
    }
}

static void rp_uart_clear(sf_Call *c) {
    ch_UartData *u = require_uart(c);
    char err[160];
    if (chaino_dev_uart_clear(u->inst, err, sizeof(err)) != 0) sf_error(c, "%s", err);
}

static void rp_uart_setbaud(sf_Call *c) {
    ch_UartData *u = require_uart(c);
    int64_t b = sf_int(c, 0);
    if (b < (int64_t)RP_UART_MIN_BAUD || b > (int64_t)RP_UART_MAX_BAUD) {
        sf_argerror(c, 0, "baud rate must be from %u to %u",
                    (unsigned)RP_UART_MIN_BAUD, (unsigned)RP_UART_MAX_BAUD);
    }
    uint32_t actual = 0;
    char err[160];
    if (chaino_dev_uart_set_baud(u->inst, (uint32_t)b, &actual, err, sizeof(err)) != 0) sf_error(c, "%s", err);
}

static void rp_uart_getbaud(sf_Call *c) {
    ch_UartData *u = require_uart(c);
    uint32_t baud = 0;
    char err[160];
    if (chaino_dev_uart_get_baud(u->inst, &baud, err, sizeof(err)) != 0) sf_error(c, "%s", err);
    sf_retnum(c, (double)baud);
}

static void rp_uart_geterrors(sf_Call *c) {
    ch_UartData *u = require_uart(c);
    int clear = (sf_nargs(c) >= 1 && !sf_isnil(c, 0)) ? (sf_bool(c, 0) ? 1 : 0) : 0;
    rp_UartErrors ue;
    char err[160];
    if (chaino_dev_uart_get_errors(u->inst, &ue, clear, err, sizeof(err)) != 0) sf_error(c, "%s", err);
    sf_State *S = sf_state(c);
    int base = sf_gettop(S);
    sf_pushdict(S);
    sf_pushnum(S, (double)ue.overflow); sf_setkey(S, "overflow");
    sf_pushnum(S, (double)ue.overrun);  sf_setkey(S, "overrun");
    sf_pushnum(S, (double)ue.frame);    sf_setkey(S, "frame");
    sf_pushnum(S, (double)ue.parity);   sf_setkey(S, "parity");
    sf_pushnum(S, (double)ue.brk);      sf_setkey(S, "brk");
    sf_ret(c, sf_at(S, -1));
    sf_settop(S, base);
}

static void rp_uart_close(sf_Call *c) {
    ch_UartData *u = (ch_UartData *)sf_data(c);
    if (!u || u->magic != CH_MAGIC_UART) return;
    uart_release(c, u);
}

static void rp_uart_free(sf_State *S, void *data) {
    ch_UartData *u = (ch_UartData *)data;
    if (!u || u->magic != CH_MAGIC_UART) return;
    if (u->self_ref != 0) { int r = u->self_ref; u->self_ref = 0; sf_unref(S, r); }
    u->state = RP_OBJ_CLOSED;
}

/* ---------------- Pio Class (PIO1 State Machine Wrapper) ---------------- */

static ch_PioData *require_pio(sf_Call *c) {
    ch_PioData *p = (ch_PioData *)sf_data(c);
    if (!p || p->magic != CH_MAGIC_PIO || p->state != RP_OBJ_ACTIVE) {
        sf_error(c, "Pio is closed");
    }
    return p;
}

static void pio_release(sf_Call *c, ch_PioData *p) {
    if (!p || p->state != RP_OBJ_ACTIVE) return;
    p->state = RP_OBJ_CLOSED;
    chaino_dev_pio_close(p->slot);
    if (p->self_ref != 0) {
        int r = p->self_ref;
        p->self_ref = 0;
        sf_unref(sf_state(c), r);
    }
}

static int64_t cfg_int_field(sf_Call *c, sf_Value val, const char *k, int64_t lo, int64_t hi) {
    if (sf_type(val) != SF_TYPE_NUM) sf_error(c, "Pio config.%s must be an integer", k);
    double d = sf_tonumber(val);
    if (isnan(d) || isinf(d) || floor(d) != d || d < (double)lo || d > (double)hi) {
        sf_error(c, "Pio config.%s must be an integer from %lld to %lld", k, (long long)lo, (long long)hi);
    }
    return (int64_t)d;
}

static int cfg_bool_field(sf_Call *c, sf_Value val, const char *k) {
    if (sf_type(val) != SF_TYPE_BOOL) sf_error(c, "Pio config.%s must be a bool", k);
    return sf_istrue(val) ? 1 : 0;
}

static void rp_pio_init(sf_Call *c) {
    ch_PioData *p = (ch_PioData *)sf_data(c);
    if (!p) sf_error(c, "internal error: missing Pio data");
    if (p->state != RP_OBJ_UNINIT) sf_error(c, "Pio is already initialized");

    sf_Value prog_v = sf_arg(c, 0);
    size_t plen = sf_listlen(prog_v);
    if (plen < 1u || plen > RP_PIO_MAX_INSNS) {
        sf_argerror(c, 0, "program must contain 1 to %u instructions (got %u)",
                    (unsigned)RP_PIO_MAX_INSNS, (unsigned)plen);
    }
    uint16_t insns[RP_PIO_MAX_INSNS];
    for (size_t i = 0; i < plen; i++) {
        sf_Value iv = sf_listget(prog_v, i);
        if (sf_type(iv) != SF_TYPE_NUM) sf_argerror(c, 0, "instruction %u must be an integer 0..65535", (unsigned)i);
        double d = sf_tonumber(iv);
        if (isnan(d) || isinf(d) || floor(d) != d || d < 0.0 || d > 65535.0) {
            sf_argerror(c, 0, "instruction %u must be 0..65535", (unsigned)i);
        }
        insns[i] = (uint16_t)d;
    }

    rp_PioConfig cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.insns = insns;
    cfg.len = (uint8_t)plen;
    cfg.wrap_target = 0u;
    cfg.wrap = (uint8_t)(plen - 1u);
    cfg.entry = 0u;
    cfg.freq_hz = 1000000.0;
    cfg.out_base = -1;
    cfg.set_base = -1;
    cfg.in_base = -1;
    cfg.sideset_base = -1;
    cfg.jmp_pin = -1;
    cfg.pull_thresh = 32u;
    cfg.push_thresh = 32u;
    cfg.fifo_join = RP_PIO_FIFO_NONE;
    int has_out_count = 0, has_set_count = 0, has_in_count = 0;
    int auto_start = 0;

    sf_Value cfg_v = sf_arg(c, 1);
    size_t iter = 0;
    const char *key = NULL;
    size_t klen = 0;
    sf_Value val;
    while (sf_nextkey(cfg_v, &iter, &key, &klen, &val)) {
        (void)klen;
        if (strcmp(key, "freq") == 0) {
            if (sf_type(val) != SF_TYPE_NUM) sf_error(c, "Pio config.freq must be a num");
            double f = sf_tonumber(val);
            if (isnan(f) || isinf(f) || f <= 0.0) sf_error(c, "Pio config.freq must be positive");
            cfg.freq_hz = f;
        } else if (strcmp(key, "wrapTarget") == 0) {
            cfg.wrap_target = (uint8_t)cfg_int_field(c, val, key, 0, (int64_t)(plen - 1u));
        } else if (strcmp(key, "wrap") == 0) {
            cfg.wrap = (uint8_t)cfg_int_field(c, val, key, 0, (int64_t)(plen - 1u));
        } else if (strcmp(key, "entry") == 0) {
            cfg.entry = (uint8_t)cfg_int_field(c, val, key, 0, (int64_t)(plen - 1u));
        } else if (strcmp(key, "outBase") == 0) {
            cfg.out_base = (int8_t)cfg_int_field(c, val, key, 0, 29);
        } else if (strcmp(key, "outCount") == 0) {
            cfg.out_count = (uint8_t)cfg_int_field(c, val, key, 1, 32);
            has_out_count = 1;
        } else if (strcmp(key, "setBase") == 0) {
            cfg.set_base = (int8_t)cfg_int_field(c, val, key, 0, 29);
        } else if (strcmp(key, "setCount") == 0) {
            cfg.set_count = (uint8_t)cfg_int_field(c, val, key, 1, 5);
            has_set_count = 1;
        } else if (strcmp(key, "inBase") == 0) {
            cfg.in_base = (int8_t)cfg_int_field(c, val, key, 0, 29);
        } else if (strcmp(key, "inCount") == 0) {
            cfg.in_count = (uint8_t)cfg_int_field(c, val, key, 1, 32);
            has_in_count = 1;
        } else if (strcmp(key, "sidesetBase") == 0) {
            cfg.sideset_base = (int8_t)cfg_int_field(c, val, key, 0, 29);
        } else if (strcmp(key, "sidesetBits") == 0) {
            cfg.sideset_bits = (uint8_t)cfg_int_field(c, val, key, 0, 5);
        } else if (strcmp(key, "sidesetOpt") == 0) {
            cfg.sideset_opt = (uint8_t)cfg_bool_field(c, val, key);
        } else if (strcmp(key, "sidesetPindirs") == 0) {
            cfg.sideset_pindirs = (uint8_t)cfg_bool_field(c, val, key);
        } else if (strcmp(key, "jmpPin") == 0) {
            cfg.jmp_pin = (int8_t)cfg_int_field(c, val, key, 0, 29);
        } else if (strcmp(key, "outShiftRight") == 0) {
            cfg.out_shift_right = (uint8_t)cfg_bool_field(c, val, key);
        } else if (strcmp(key, "autopull") == 0) {
            cfg.autopull = (uint8_t)cfg_bool_field(c, val, key);
        } else if (strcmp(key, "pullThresh") == 0) {
            cfg.pull_thresh = (uint8_t)cfg_int_field(c, val, key, 1, 32);
        } else if (strcmp(key, "inShiftRight") == 0) {
            cfg.in_shift_right = (uint8_t)cfg_bool_field(c, val, key);
        } else if (strcmp(key, "autopush") == 0) {
            cfg.autopush = (uint8_t)cfg_bool_field(c, val, key);
        } else if (strcmp(key, "pushThresh") == 0) {
            cfg.push_thresh = (uint8_t)cfg_int_field(c, val, key, 1, 32);
        } else if (strcmp(key, "fifoJoin") == 0) {
            size_t slen = 0;
            const char *s = sf_tostring(val, &slen);
            if (!s) sf_error(c, "Pio config.fifoJoin must be 'none', 'tx', or 'rx'");
            if (strcmp(s, "none") == 0) cfg.fifo_join = RP_PIO_FIFO_NONE;
            else if (strcmp(s, "tx") == 0) cfg.fifo_join = RP_PIO_FIFO_TX;
            else if (strcmp(s, "rx") == 0) cfg.fifo_join = RP_PIO_FIFO_RX;
            else sf_error(c, "Pio config.fifoJoin must be 'none', 'tx', or 'rx'");
        } else if (strcmp(key, "autoStart") == 0) {
            auto_start = cfg_bool_field(c, val, key);
        } else {
            sf_error(c, "unknown Pio config key '%s'", key);
        }
    }

    if (cfg.out_base >= 0 && !has_out_count) cfg.out_count = 1u;
    if (cfg.set_base >= 0 && !has_set_count) cfg.set_count = 1u;
    if (cfg.in_base >= 0 && !has_in_count) cfg.in_count = 1u;
    if (cfg.sideset_base >= 0 && cfg.sideset_bits == 0u) cfg.sideset_bits = 1u;
    if (cfg.sideset_bits > 0u && cfg.sideset_base < 0) {
        sf_error(c, "Pio config.sidesetBase is required when sidesetBits > 0");
    }

    int self_ref = sf_ref(sf_state(c), sf_self(c));
    if (self_ref == 0) sf_error(c, "out of memory");

    uint8_t slot = 0;
    double actual_hz = 0.0;
    char err[160];
    if (chaino_dev_pio_open(&cfg, &slot, &actual_hz, err, sizeof(err)) != 0) {
        sf_unref(sf_state(c), self_ref);
        sf_error(c, "%s", err);
    }
    p->magic = CH_MAGIC_PIO;
    p->self_ref = self_ref;
    p->slot = slot;
    p->state = RP_OBJ_ACTIVE;
    if (auto_start) {
        (void)chaino_dev_pio_start(slot, err, sizeof(err));
    }
}

static void rp_pio_start(sf_Call *c) {
    ch_PioData *p = require_pio(c);
    char err[160];
    if (chaino_dev_pio_start(p->slot, err, sizeof(err)) != 0) sf_error(c, "%s", err);
}

static void rp_pio_stop(sf_Call *c) {
    ch_PioData *p = require_pio(c);
    char err[160];
    if (chaino_dev_pio_stop(p->slot, err, sizeof(err)) != 0) sf_error(c, "%s", err);
}

static void rp_pio_restart(sf_Call *c) {
    ch_PioData *p = require_pio(c);
    char err[160];
    if (chaino_dev_pio_restart(p->slot, err, sizeof(err)) != 0) sf_error(c, "%s", err);
}

static void rp_pio_setfreq(sf_Call *c) {
    ch_PioData *p = require_pio(c);
    double hz = sf_num(c, 0);
    if (isnan(hz) || isinf(hz) || hz <= 0.0) sf_argerror(c, 0, "frequency must be positive");
    double actual = 0.0;
    char err[160];
    if (chaino_dev_pio_set_freq(p->slot, hz, &actual, err, sizeof(err)) != 0) sf_error(c, "%s", err);
}

static void rp_pio_getfreq(sf_Call *c) {
    ch_PioData *p = require_pio(c);
    double hz = 0.0;
    char err[160];
    if (chaino_dev_pio_get_freq(p->slot, &hz, err, sizeof(err)) != 0) sf_error(c, "%s", err);
    sf_retnum(c, hz);
}

static void rp_pio_put(sf_Call *c) {
    ch_PioData *p = require_pio(c);
    int64_t w = sf_int(c, 0);
    if (w < 0 || w > 0xFFFFFFFFll) sf_argerror(c, 0, "word must be uint32 (0..4294967295)");
    uint32_t tmo = opt_timeout_ms(c, 1, 250u, 10000u);
    int stopped = 0;
    char err[160];
    if (chaino_dev_pio_put(p->slot, (uint32_t)w, tmo, &stopped, err, sizeof(err)) != 0) {
        if (stopped) { sf_request_stop(sf_state(c)); return; }
        sf_error(c, "%s", err);
    }
}

static void rp_pio_putall(sf_Call *c) {
    ch_PioData *p = require_pio(c);
    sf_Value v = sf_arg(c, 0);
    size_t n = sf_listlen(v);
    if (n == 0u) return;
    if (n > RP_PIO_MAX_PUTALL) {
        sf_argerror(c, 0, "word list length must be at most %u (got %u)",
                    (unsigned)RP_PIO_MAX_PUTALL, (unsigned)n);
    }
    for (size_t i = 0; i < n; i++) {
        sf_Value item = sf_listget(v, i);
        if (sf_type(item) != SF_TYPE_NUM) sf_argerror(c, 0, "word at index %u must be uint32", (unsigned)i);
        double d = sf_tonumber(item);
        if (isnan(d) || isinf(d) || floor(d) != d || d < 0.0 || d > 4294967295.0) {
            sf_argerror(c, 0, "word at index %u must be uint32 (0..4294967295)", (unsigned)i);
        }
        g_bus_scratch.words[i] = (uint32_t)d;
    }
    uint32_t tmo = opt_timeout_ms(c, 1, 250u, 10000u);
    int stopped = 0;
    char err[160];
    if (chaino_dev_pio_put_all(p->slot, g_bus_scratch.words, n, tmo, &stopped, err, sizeof(err)) != 0) {
        if (stopped) { sf_request_stop(sf_state(c)); return; }
        sf_error(c, "%s", err);
    }
}

static void rp_pio_get(sf_Call *c) {
    ch_PioData *p = require_pio(c);
    uint32_t tmo = opt_timeout_ms(c, 0, 0u, 10000u);
    int got = 0, stopped = 0;
    uint32_t w = 0;
    char err[160];
    if (chaino_dev_pio_get(p->slot, tmo, &got, &w, &stopped, err, sizeof(err)) != 0) {
        if (stopped) { sf_request_stop(sf_state(c)); return; }
        sf_error(c, "%s", err);
    }
    if (!got) { sf_retnil(c); return; }
    sf_retnum(c, (double)w);
}

static void rp_pio_waittxempty(sf_Call *c) {
    ch_PioData *p = require_pio(c);
    uint32_t tmo = opt_timeout_ms(c, 0, 250u, 10000u);
    int stopped = 0;
    char err[160];
    if (chaino_dev_pio_wait_tx_empty(p->slot, tmo, &stopped, err, sizeof(err)) != 0) {
        if (stopped) { sf_request_stop(sf_state(c)); return; }
        sf_error(c, "%s", err);
    }
}

static void rp_pio_txlevel(sf_Call *c) {
    ch_PioData *p = require_pio(c);
    uint8_t lvl = 0;
    char err[160];
    if (chaino_dev_pio_tx_level(p->slot, &lvl, err, sizeof(err)) != 0) sf_error(c, "%s", err);
    sf_retnum(c, (double)lvl);
}

static void rp_pio_rxlevel(sf_Call *c) {
    ch_PioData *p = require_pio(c);
    uint8_t lvl = 0;
    char err[160];
    if (chaino_dev_pio_rx_level(p->slot, &lvl, err, sizeof(err)) != 0) sf_error(c, "%s", err);
    sf_retnum(c, (double)lvl);
}

static void rp_pio_clearfifos(sf_Call *c) {
    ch_PioData *p = require_pio(c);
    char err[160];
    if (chaino_dev_pio_clear_fifos(p->slot, err, sizeof(err)) != 0) sf_error(c, "%s", err);
}

static void rp_pio_exec(sf_Call *c) {
    ch_PioData *p = require_pio(c);
    int64_t insn = sf_int(c, 0);
    if (insn < 0 || insn > 0xFFFF) sf_argerror(c, 0, "instruction must be 0..65535");
    char err[160];
    if (chaino_dev_pio_exec(p->slot, (uint16_t)insn, err, sizeof(err)) != 0) sf_error(c, "%s", err);
}

static void rp_pio_close(sf_Call *c) {
    ch_PioData *p = (ch_PioData *)sf_data(c);
    if (!p || p->magic != CH_MAGIC_PIO) return;
    pio_release(c, p);
}

static void rp_pio_free(sf_State *S, void *data) {
    ch_PioData *p = (ch_PioData *)data;
    if (!p || p->magic != CH_MAGIC_PIO) return;
    if (p->self_ref != 0) { int r = p->self_ref; p->self_ref = 0; sf_unref(S, r); }
    p->state = RP_OBJ_CLOSED;
}
