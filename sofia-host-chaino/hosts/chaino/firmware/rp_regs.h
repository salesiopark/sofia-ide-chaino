/* Single source of truth for Chaino host modules (v7: multi-module chaino / rpp / hana / oled).
   Included by both firmware/rp_host.c (real implementations) and firmware/hostlist_gen.c
   (with RP_REGS_STUBS=1) so host_api_hash is always identical between firmware and PC tools. */
#ifndef RP_REGS_H
#define RP_REGS_H

#include "sofia.h"
#include "rp_hal.h"

#ifdef RP_REGS_STUBS
static void rp_stub_fn(sf_Call *c) { (void)c; }
#define RP_FN(sym)   rp_stub_fn
#define RP_DATA(sz)  0
#define RP_FREE(fn)  NULL
#else
/* Module-level runtime utilities */
static void rp_fn_sleep(sf_Call *c);
static void rp_fn_poll(sf_Call *c);
static void rp_fn_millis(sf_Call *c);
static void rp_fn_memused(sf_Call *c);
static void rp_fn_onexit(sf_Call *c);
static void rp_fn_deviceexit(sf_Call *c);
static void rp_fn_note(sf_Call *c);
static void rp_fn_scan(sf_Call *c);
static void rp_bind_module(sf_Call *c);
static void rp_module_call(sf_Call *c);

/* Chaino base class */
static void ch_board_init(sf_Call *c);
static void ch_board_getaddr(sf_Call *c);
static void ch_board_setaddr(sf_Call *c);
static void ch_board_islocal(sf_Call *c);
static void ch_board_who(sf_Call *c);
static void ch_board_getversion(sf_Call *c);
static void ch_board_ping(sf_Call *c);
static void ch_board_tempc(sf_Call *c);
static void ch_board_close(sf_Call *c);
static void ch_board_free(sf_State *S, void *data);

/* RPP MCU classes (inherit chaino.Chaino) & Hana subclass (inherits rpp.Rp2040) */
static void ch_rp2040_init(sf_Call *c);
static void ch_rp2350_init(sf_Call *c);
static void ch_rpp_pin(sf_Call *c);
static void ch_rpp_adc(sf_Call *c);
static void ch_rpp_pwm(sf_Call *c);
static void ch_rpp_neopixel(sf_Call *c);
static void ch_rpp_tone(sf_Call *c);
static void ch_hana_init(sf_Call *c);

/* Device classes (global local-only constructors + board-bound rpp.* subclasses) */
static void rp_pin_init(sf_Call *c);
static void rp_pin_init_local(sf_Call *c);
static void rp_pin_read(sf_Call *c);
static void rp_pin_write(sf_Call *c);
static void rp_pin_toggle(sf_Call *c);
static void rp_pin_setoutput(sf_Call *c);
static void rp_pin_setinput(sf_Call *c);
static void rp_pin_getmode(sf_Call *c);
static void rp_pin_onchange(sf_Call *c);
static void rp_pin_close(sf_Call *c);
static void rp_pin_free(sf_State *S, void *data);

static void rp_adc_init(sf_Call *c);
static void rp_adc_init_local(sf_Call *c);
static void rp_adc_read(sf_Call *c);
static void rp_adc_close(sf_Call *c);
static void rp_adc_free(sf_State *S, void *data);

static void rp_pwm_init(sf_Call *c);
static void rp_pwm_init_local(sf_Call *c);
static void rp_pwm_setduty(sf_Call *c);
static void rp_pwm_getduty(sf_Call *c);
static void rp_pwm_setfreq(sf_Call *c);
static void rp_pwm_getfreq(sf_Call *c);
static void rp_pwm_close(sf_Call *c);
static void rp_pwm_free(sf_State *S, void *data);

static void rp_neo_init(sf_Call *c);
static void rp_neo_set(sf_Call *c);
static void rp_neo_get(sf_Call *c);
static void rp_neo_fill(sf_Call *c);
static void rp_neo_setbrightness(sf_Call *c);
static void rp_neo_getbrightness(sf_Call *c);
static void rp_neo_getcount(sf_Call *c);
static void rp_neo_show(sf_Call *c);
static void rp_neo_close(sf_Call *c);
static void rp_neo_free(sf_State *S, void *data);

static void ch_tone_init(sf_Call *c);
static void ch_tone_init_local(sf_Call *c);
static void ch_tone_play(sf_Call *c);
static void ch_tone_stop(sf_Call *c);
static void ch_tone_close(sf_Call *c);
static void ch_tone_free(sf_State *S, void *data);

/* Global user bus primitives (I2c, Spi, Uart, Pio) */
static void rp_i2c_init(sf_Call *c);
static void rp_i2c_scan(sf_Call *c);
static void rp_i2c_write(sf_Call *c);
static void rp_i2c_read(sf_Call *c);
static void rp_i2c_writeread(sf_Call *c);
static void rp_i2c_setfreq(sf_Call *c);
static void rp_i2c_getfreq(sf_Call *c);
static void rp_i2c_close(sf_Call *c);
static void rp_i2c_free(sf_State *S, void *data);

static void rp_spi_init(sf_Call *c);
static void rp_spi_write(sf_Call *c);
static void rp_spi_read(sf_Call *c);
static void rp_spi_transfer(sf_Call *c);
static void rp_spi_setfreq(sf_Call *c);
static void rp_spi_getfreq(sf_Call *c);
static void rp_spi_close(sf_Call *c);
static void rp_spi_free(sf_State *S, void *data);

static void rp_uart_init(sf_Call *c);
static void rp_uart_write(sf_Call *c);
static void rp_uart_available(sf_Call *c);
static void rp_uart_read(sf_Call *c);
static void rp_uart_readstr(sf_Call *c);
static void rp_uart_readline(sf_Call *c);
static void rp_uart_flush(sf_Call *c);
static void rp_uart_clear(sf_Call *c);
static void rp_uart_setbaud(sf_Call *c);
static void rp_uart_getbaud(sf_Call *c);
static void rp_uart_geterrors(sf_Call *c);
static void rp_uart_close(sf_Call *c);
static void rp_uart_free(sf_State *S, void *data);

static void rp_pio_init(sf_Call *c);
static void rp_pio_start(sf_Call *c);
static void rp_pio_stop(sf_Call *c);
static void rp_pio_restart(sf_Call *c);
static void rp_pio_setfreq(sf_Call *c);
static void rp_pio_getfreq(sf_Call *c);
static void rp_pio_put(sf_Call *c);
static void rp_pio_putall(sf_Call *c);
static void rp_pio_get(sf_Call *c);
static void rp_pio_waittxempty(sf_Call *c);
static void rp_pio_txlevel(sf_Call *c);
static void rp_pio_rxlevel(sf_Call *c);
static void rp_pio_clearfifos(sf_Call *c);
static void rp_pio_exec(sf_Call *c);
static void rp_pio_close(sf_Call *c);
static void rp_pio_free(sf_State *S, void *data);

/* OLED module classes */
static void ch_oled_init(sf_Call *c);
static void ch_oled_close(sf_Call *c);
static void ch_oled_width(sf_Call *c);
static void ch_oled_height(sf_Call *c);
static void ch_oled_setfps(sf_Call *c);
static void ch_oled_getfps(sf_Call *c);
static void ch_oled_setbg(sf_Call *c);
static void ch_oled_getbg(sf_Call *c);
static void ch_oled_setcontrast(sf_Call *c);
static void ch_oled_setinvert(sf_Call *c);
static void ch_oled_setrotation(sf_Call *c);
static void ch_oled_setpower(sf_Call *c);
static void ch_oled_freeze(sf_Call *c);
static void ch_oled_flush(sf_Call *c);
static void ch_oled_clear(sf_Call *c);
static void ch_oled_getcount(sf_Call *c);
static void ch_oled_fac_rect(sf_Call *c);
static void ch_oled_fac_circle(sf_Call *c);
static void ch_oled_fac_roundrect(sf_Call *c);
static void ch_oled_fac_polygon(sf_Call *c);
static void ch_oled_fac_shape(sf_Call *c);
static void ch_oled_fac_line(sf_Call *c);
static void ch_oled_fac_text(sf_Call *c);
static void ch_oled_fac_dotmap(sf_Call *c);
static void ch_oled_fac_group(sf_Call *c);

static void ch_disp_init(sf_Call *c);
static void ch_disp_free(sf_State *S, void *data);
static void ch_disp_setx(sf_Call *c);
static void ch_disp_getx(sf_Call *c);
static void ch_disp_sety(sf_Call *c);
static void ch_disp_gety(sf_Call *c);
static void ch_disp_setxy(sf_Call *c);
static void ch_disp_setax(sf_Call *c);
static void ch_disp_getax(sf_Call *c);
static void ch_disp_setay(sf_Call *c);
static void ch_disp_getay(sf_Call *c);
static void ch_disp_setanchor(sf_Call *c);
static void ch_disp_setrot(sf_Call *c);
static void ch_disp_getrot(sf_Call *c);
static void ch_disp_setsx(sf_Call *c);
static void ch_disp_getsx(sf_Call *c);
static void ch_disp_setsy(sf_Call *c);
static void ch_disp_getsy(sf_Call *c);
static void ch_disp_setscale(sf_Call *c);
static void ch_disp_hide(sf_Call *c);
static void ch_disp_show(sf_Call *c);
static void ch_disp_isshown(sf_Call *c);
static void ch_disp_tofront(sf_Call *c);
static void ch_disp_toback(sf_Call *c);
static void ch_disp_remove(sf_Call *c);
static void ch_disp_setdx(sf_Call *c);
static void ch_disp_getdx(sf_Call *c);
static void ch_disp_setdy(sf_Call *c);
static void ch_disp_getdy(sf_Call *c);
static void ch_disp_setdrot(sf_Call *c);
static void ch_disp_getdrot(sf_Call *c);
static void ch_disp_stopmove(sf_Call *c);
static void ch_disp_blink(sf_Call *c);
static void ch_disp_stopblink(sf_Call *c);

static void ch_shape_init(sf_Call *c);
static void ch_shape_setcolor(sf_Call *c);
static void ch_shape_getcolor(sf_Call *c);
static void ch_shape_setlinecolor(sf_Call *c);
static void ch_shape_getlinecolor(sf_Call *c);
static void ch_shape_setlinewidth(sf_Call *c);
static void ch_shape_getlinewidth(sf_Call *c);
static void ch_shape_getwidth(sf_Call *c);
static void ch_shape_getheight(sf_Call *c);
static void ch_shape_setpoints(sf_Call *c);
static void ch_shape_getpoints(sf_Call *c);

static void ch_rect_init(sf_Call *c);
static void ch_rect_setwidth(sf_Call *c);
static void ch_rect_setheight(sf_Call *c);
static void ch_circle_init(sf_Call *c);
static void ch_circle_setradius(sf_Call *c);
static void ch_circle_getradius(sf_Call *c);
static void ch_rr_init(sf_Call *c);
static void ch_rr_setcr(sf_Call *c);
static void ch_rr_getcr(sf_Call *c);
static void ch_poly_init(sf_Call *c);
static void ch_poly_setsides(sf_Call *c);
static void ch_poly_getsides(sf_Call *c);
static void ch_line_init(sf_Call *c);
static void ch_line_setfrom(sf_Call *c);
static void ch_line_setto(sf_Call *c);

static void ch_text_init(sf_Call *c);
static void ch_text_settext(sf_Call *c);
static void ch_text_gettext(sf_Call *c);
static void ch_text_setfont(sf_Call *c);
static void ch_text_getfont(sf_Call *c);
static void ch_text_setfontsize(sf_Call *c);
static void ch_text_getfontsize(sf_Call *c);
static void ch_text_setwidth(sf_Call *c);
static void ch_text_setlinesp(sf_Call *c);
static void ch_text_getlinesp(sf_Call *c);

static void ch_dot_init(sf_Call *c);
static void ch_dot_point(sf_Call *c);
static void ch_dot_getpoint(sf_Call *c);
static void ch_dot_clear(sf_Call *c);

static void ch_grp_init(sf_Call *c);
static void ch_grp_add(sf_Call *c);
static void ch_grp_clear(sf_Call *c);
static void ch_grp_getchild(sf_Call *c);
static void ch_grp_getnumchildren(sf_Call *c);

#define RP_FN(sym)   sym
#define RP_DATA(sz)  (sz)
#define RP_FREE(fn)  (fn)
#endif

static inline int chaino_register_tables(sf_State *S,
                                         size_t board_sz, size_t pin_sz, size_t adc_sz,
                                         size_t pwm_sz, size_t neo_sz, size_t tone_sz,
                                         size_t oled_obj_sz,
                                         size_t i2c_sz, size_t spi_sz, size_t uart_sz, size_t pio_sz) {
    (void)board_sz; (void)pin_sz; (void)adc_sz; (void)pwm_sz; (void)neo_sz; (void)tone_sz; (void)oled_obj_sz;
    (void)i2c_sz; (void)spi_sz; (void)uart_sz; (void)pio_sz;

    /* Core utilities and local I/O constants registered both as pre-declared globals (sf_regs)
       and inside their respective modules ('chaino', 'rpp', 'hana') for backward compatibility. */
#define RP_CORE_UTIL_REGS \
        SF_FUNC("sleep",   RP_FN(rp_fn_sleep),   "n"), \
        SF_FUNC("poll",    RP_FN(rp_fn_poll),    ""), \
        SF_FUNC("millis",  RP_FN(rp_fn_millis),  ""), \
        SF_FUNC("memUsed", RP_FN(rp_fn_memused), ""), \
        SF_FUNC("onExit",  RP_FN(rp_fn_onexit),  "a")

#define RP_PIN_CONST_REGS \
        SF_NUM("PULL_UP",      RP_PIN_IN_PULL_UP), \
        SF_NUM("PULL_DOWN",    RP_PIN_IN_PULL_DOWN), \
        SF_NUM("RISING",       RP_EDGE_RISE), \
        SF_NUM("FALLING",      RP_EDGE_FALL)

#define RP_NEO_CONST_REGS \
        SF_NUM("GRB",          RP_NEO_GRB), \
        SF_NUM("RGB",          RP_NEO_RGB), \
        SF_NUM("GRBW",         RP_NEO_GRBW), \
        SF_NUM("RGBW",         RP_NEO_RGBW)

    static const sf_Reg global_regs[] = {
        RP_CORE_UTIL_REGS,
        RP_PIN_CONST_REGS,
        SF_END
    };

    static const sf_Reg chaino_members[] = {
        RP_CORE_UTIL_REGS,
        SF_FUNC("onDeviceExit", RP_FN(rp_fn_deviceexit), "a"),
        SF_FUNC("note",    RP_FN(rp_fn_note),    "s"),
        SF_FUNC("scan",    RP_FN(rp_fn_scan),    ""),
        SF_FUNC("bindModule", RP_FN(rp_bind_module), "f"),
        SF_FUNC("moduleCall", RP_FN(rp_module_call), "iiis"),
        SF_END
    };
#undef RP_CORE_UTIL_REGS

    static const sf_Reg rpp_members[] = {
        RP_PIN_CONST_REGS,
        RP_NEO_CONST_REGS,
        SF_END
    };

    static const sf_Reg hana_members[] = {
        RP_PIN_CONST_REGS,
        RP_NEO_CONST_REGS,
        SF_END
    };
#undef RP_PIN_CONST_REGS
#undef RP_NEO_CONST_REGS

    static const sf_Reg board_methods[] = {
        SF_FUNC("init",       RP_FN(ch_board_init),       "|i"),
        SF_FUNC("getAddr",    RP_FN(ch_board_getaddr),    ""),
        SF_FUNC("setAddr",    RP_FN(ch_board_setaddr),    "i"),
        SF_FUNC("isLocal",    RP_FN(ch_board_islocal),    ""),
        SF_FUNC("who",        RP_FN(ch_board_who),        ""),
        SF_FUNC("getVersion", RP_FN(ch_board_getversion), ""),
        SF_FUNC("ping",       RP_FN(ch_board_ping),       ""),
        SF_FUNC("tempC",      RP_FN(ch_board_tempc),      ""),
        SF_FUNC("close",      RP_FN(ch_board_close),      ""),
        SF_END
    };

    static const sf_Reg rp2040_methods[] = {
        SF_FUNC("init",     RP_FN(ch_rp2040_init),   "|i"),
        SF_FUNC("Pin",      RP_FN(ch_rpp_pin),       "i"),
        SF_FUNC("Adc",      RP_FN(ch_rpp_adc),       "i"),
        SF_FUNC("Pwm",      RP_FN(ch_rpp_pwm),       "i|n"),
        SF_FUNC("Neopixel", RP_FN(ch_rpp_neopixel),  "ii|i"),
        SF_FUNC("Tone",     RP_FN(ch_rpp_tone),      "i"),
        SF_END
    };

    static const sf_Reg rp2350_methods[] = {
        SF_FUNC("init",     RP_FN(ch_rp2350_init),   "|i"),
        SF_FUNC("Pin",      RP_FN(ch_rpp_pin),       "i"),
        SF_FUNC("Adc",      RP_FN(ch_rpp_adc),       "i"),
        SF_FUNC("Pwm",      RP_FN(ch_rpp_pwm),       "i|n"),
        SF_FUNC("Neopixel", RP_FN(ch_rpp_neopixel),  "ii|i"),
        SF_FUNC("Tone",     RP_FN(ch_rpp_tone),      "i"),
        SF_END
    };

    static const sf_Reg hana_methods[] = {
        SF_FUNC("init",     RP_FN(ch_hana_init),     "|i"),
        SF_END
    };

    /* Global local-only device base classes (addr = 0, no import required) */
    static const sf_Reg global_pin_methods[] = {
        SF_FUNC("init",      RP_FN(rp_pin_init_local), "i"),
        SF_FUNC("read",      RP_FN(rp_pin_read),       ""),
        SF_FUNC("write",     RP_FN(rp_pin_write),      "b"),
        SF_FUNC("toggle",    RP_FN(rp_pin_toggle),     ""),
        SF_FUNC("setOutput", RP_FN(rp_pin_setoutput),  "|b"),
        SF_FUNC("setInput",  RP_FN(rp_pin_setinput),   "|i"),
        SF_FUNC("getMode",   RP_FN(rp_pin_getmode),    ""),
        SF_FUNC("onChange",  RP_FN(rp_pin_onchange),   "|fi"),
        SF_FUNC("close",     RP_FN(rp_pin_close),      ""),
        SF_END
    };

    static const sf_Reg global_adc_methods[] = {
        SF_FUNC("init",  RP_FN(rp_adc_init_local), "i"),
        SF_FUNC("read",  RP_FN(rp_adc_read),       ""),
        SF_FUNC("close", RP_FN(rp_adc_close),      ""),
        SF_END
    };

    static const sf_Reg global_pwm_methods[] = {
        SF_FUNC("init",    RP_FN(rp_pwm_init_local), "i|n"),
        SF_FUNC("setDuty", RP_FN(rp_pwm_setduty),    "n"),
        SF_FUNC("getDuty", RP_FN(rp_pwm_getduty),    ""),
        SF_FUNC("setFreq", RP_FN(rp_pwm_setfreq),    "n"),
        SF_FUNC("getFreq", RP_FN(rp_pwm_getfreq),    ""),
        SF_FUNC("close",   RP_FN(rp_pwm_close),      ""),
        SF_END
    };

    static const sf_Reg global_tone_methods[] = {
        SF_FUNC("init",  RP_FN(ch_tone_init_local), "i"),
        SF_FUNC("play",  RP_FN(ch_tone_play),       "n|i"),
        SF_FUNC("stop",  RP_FN(ch_tone_stop),       ""),
        SF_FUNC("close", RP_FN(ch_tone_close),      ""),
        SF_END
    };

    static const sf_Reg global_i2c_methods[] = {
        SF_FUNC("init",      RP_FN(rp_i2c_init),      "ii|i"),
        SF_FUNC("scan",      RP_FN(rp_i2c_scan),      ""),
        SF_FUNC("write",     RP_FN(rp_i2c_write),     "il"),
        SF_FUNC("read",      RP_FN(rp_i2c_read),      "ii"),
        SF_FUNC("writeRead", RP_FN(rp_i2c_writeread), "ili"),
        SF_FUNC("setFreq",   RP_FN(rp_i2c_setfreq),   "i"),
        SF_FUNC("getFreq",   RP_FN(rp_i2c_getfreq),   ""),
        SF_FUNC("close",     RP_FN(rp_i2c_close),     ""),
        SF_END
    };

    static const sf_Reg global_spi_methods[] = {
        SF_FUNC("init",     RP_FN(rp_spi_init),     "i|aaii"),
        SF_FUNC("write",    RP_FN(rp_spi_write),    "l"),
        SF_FUNC("read",     RP_FN(rp_spi_read),     "i|i"),
        SF_FUNC("transfer", RP_FN(rp_spi_transfer), "l"),
        SF_FUNC("setFreq",  RP_FN(rp_spi_setfreq),  "i"),
        SF_FUNC("getFreq",  RP_FN(rp_spi_getfreq),  ""),
        SF_FUNC("close",    RP_FN(rp_spi_close),    ""),
        SF_END
    };

    static const sf_Reg global_uart_methods[] = {
        SF_FUNC("init",      RP_FN(rp_uart_init),      "aa|i"),
        SF_FUNC("write",     RP_FN(rp_uart_write),     "a"),
        SF_FUNC("available", RP_FN(rp_uart_available), ""),
        SF_FUNC("read",      RP_FN(rp_uart_read),      "|ii"),
        SF_FUNC("readStr",   RP_FN(rp_uart_readstr),   "|ii"),
        SF_FUNC("readLine",  RP_FN(rp_uart_readline),  "|i"),
        SF_FUNC("flush",     RP_FN(rp_uart_flush),     "|i"),
        SF_FUNC("clear",     RP_FN(rp_uart_clear),     ""),
        SF_FUNC("setBaud",   RP_FN(rp_uart_setbaud),   "i"),
        SF_FUNC("getBaud",   RP_FN(rp_uart_getbaud),   ""),
        SF_FUNC("getErrors", RP_FN(rp_uart_geterrors), "|b"),
        SF_FUNC("close",     RP_FN(rp_uart_close),     ""),
        SF_END
    };

    static const sf_Reg global_pio_methods[] = {
        SF_FUNC("init",        RP_FN(rp_pio_init),        "ld"),
        SF_FUNC("start",       RP_FN(rp_pio_start),       ""),
        SF_FUNC("stop",        RP_FN(rp_pio_stop),        ""),
        SF_FUNC("restart",     RP_FN(rp_pio_restart),     ""),
        SF_FUNC("setFreq",     RP_FN(rp_pio_setfreq),     "n"),
        SF_FUNC("getFreq",     RP_FN(rp_pio_getfreq),     ""),
        SF_FUNC("put",         RP_FN(rp_pio_put),         "i|i"),
        SF_FUNC("putAll",      RP_FN(rp_pio_putall),      "l|i"),
        SF_FUNC("get",         RP_FN(rp_pio_get),         "|i"),
        SF_FUNC("waitTxEmpty", RP_FN(rp_pio_waittxempty), "|i"),
        SF_FUNC("txLevel",     RP_FN(rp_pio_txlevel),     ""),
        SF_FUNC("rxLevel",     RP_FN(rp_pio_rxlevel),     ""),
        SF_FUNC("clearFifos",  RP_FN(rp_pio_clearfifos),  ""),
        SF_FUNC("exec",        RP_FN(rp_pio_exec),        "i"),
        SF_FUNC("close",       RP_FN(rp_pio_close),       ""),
        SF_END
    };

    /* Board-bound rpp.* subclasses inherit all methods and C data from global base classes */
    static const sf_Reg rpp_pin_methods[] = {
        SF_FUNC("init", RP_FN(rp_pin_init), "oi"),
        SF_END
    };

    static const sf_Reg rpp_adc_methods[] = {
        SF_FUNC("init", RP_FN(rp_adc_init), "oi"),
        SF_END
    };

    static const sf_Reg rpp_pwm_methods[] = {
        SF_FUNC("init", RP_FN(rp_pwm_init), "oi|n"),
        SF_END
    };

    static const sf_Reg rpp_neo_methods[] = {
        SF_FUNC("init",          RP_FN(rp_neo_init),          "oii|i"),
        SF_FUNC("set",           RP_FN(rp_neo_set),           "iiii|i"),
        SF_FUNC("get",           RP_FN(rp_neo_get),           "i"),
        SF_FUNC("fill",          RP_FN(rp_neo_fill),          "iii|i"),
        SF_FUNC("setBrightness", RP_FN(rp_neo_setbrightness), "n"),
        SF_FUNC("getBrightness", RP_FN(rp_neo_getbrightness), ""),
        SF_FUNC("getCount",      RP_FN(rp_neo_getcount),      ""),
        SF_FUNC("show",          RP_FN(rp_neo_show),          ""),
        SF_FUNC("close",         RP_FN(rp_neo_close),         ""),
        SF_END
    };

    static const sf_Reg rpp_tone_methods[] = {
        SF_FUNC("init", RP_FN(ch_tone_init), "oi"),
        SF_END
    };

    sf_ClassReg global_pin_cls  = { "Pin",      NULL,            NULL, global_pin_methods,  RP_DATA(pin_sz),   RP_FREE(rp_pin_free)  };
    sf_ClassReg global_adc_cls  = { "Adc",      NULL,            NULL, global_adc_methods,  RP_DATA(adc_sz),   RP_FREE(rp_adc_free)  };
    sf_ClassReg global_pwm_cls  = { "Pwm",      NULL,            NULL, global_pwm_methods,  RP_DATA(pwm_sz),   RP_FREE(rp_pwm_free)  };
    sf_ClassReg global_tone_cls = { "Tone",     NULL,            NULL, global_tone_methods, RP_DATA(tone_sz),  RP_FREE(ch_tone_free) };
    sf_ClassReg global_i2c_cls  = { "I2c",      NULL,            NULL, global_i2c_methods,  RP_DATA(i2c_sz),   RP_FREE(rp_i2c_free)  };
    sf_ClassReg global_spi_cls  = { "Spi",      NULL,            NULL, global_spi_methods,  RP_DATA(spi_sz),   RP_FREE(rp_spi_free)  };
    sf_ClassReg global_uart_cls = { "Uart",     NULL,            NULL, global_uart_methods, RP_DATA(uart_sz),  RP_FREE(rp_uart_free) };
    sf_ClassReg global_pio_cls  = { "Pio",      NULL,            NULL, global_pio_methods,  RP_DATA(pio_sz),   RP_FREE(rp_pio_free)  };

    sf_ClassReg board_cls  = { "Chaino",   NULL,            NULL, board_methods,    RP_DATA(board_sz), RP_FREE(ch_board_free) };
    sf_ClassReg rp2040_cls = { "Rp2040",   "chaino.Chaino", NULL, rp2040_methods,   0,                 NULL                   };
    sf_ClassReg rp2350_cls = { "Rp2350",   "chaino.Chaino", NULL, rp2350_methods,   0,                 NULL                   };
    sf_ClassReg hana_cls   = { "Hana",     "rpp.Rp2040",    NULL, hana_methods,     0,                 NULL                   };
    sf_ClassReg pin_cls    = { "Pin",      "Pin",           NULL, rpp_pin_methods,  0,                 NULL                   };
    sf_ClassReg adc_cls    = { "Adc",      "Adc",           NULL, rpp_adc_methods,  0,                 NULL                   };
    sf_ClassReg pwm_cls    = { "Pwm",      "Pwm",           NULL, rpp_pwm_methods,  0,                 NULL                   };
    sf_ClassReg neo_cls    = { "Neopixel", NULL,            NULL, rpp_neo_methods,  RP_DATA(neo_sz),   RP_FREE(rp_neo_free)   };
    sf_ClassReg tone_cls   = { "Tone",     "Tone",          NULL, rpp_tone_methods, 0,                 NULL                   };

    int rc;
    /* 0. Pre-declared global utilities, I/O constants, and local-only hardware classes */
    if ((rc = sf_regs(S, global_regs)) != SF_OK) return rc;
    if ((rc = sf_class(S, &global_pin_cls)) != SF_OK) return rc;
    if ((rc = sf_class(S, &global_adc_cls)) != SF_OK) return rc;
    if ((rc = sf_class(S, &global_pwm_cls)) != SF_OK) return rc;
    if ((rc = sf_class(S, &global_tone_cls)) != SF_OK) return rc;
    if ((rc = sf_class(S, &global_i2c_cls)) != SF_OK) return rc;
    if ((rc = sf_class(S, &global_spi_cls)) != SF_OK) return rc;
    if ((rc = sf_class(S, &global_uart_cls)) != SF_OK) return rc;
    if ((rc = sf_class(S, &global_pio_cls)) != SF_OK) return rc;

    /* 1. Core 'chaino' module (keeps all 7 utilities for backward source compatibility) */
    if ((rc = sf_module(S, "chaino", chaino_members)) != SF_OK) return rc;
    if ((rc = sf_moduleclass(S, "chaino", &board_cls)) != SF_OK) return rc;

    /* 2. RP2040 / RP2350 'rpp' module */
    if ((rc = sf_module(S, "rpp", rpp_members)) != SF_OK) return rc;
    if ((rc = sf_moduleclass(S, "rpp", &rp2040_cls)) != SF_OK) return rc;
    if ((rc = sf_moduleclass(S, "rpp", &rp2350_cls)) != SF_OK) return rc;
    if ((rc = sf_moduleclass(S, "rpp", &pin_cls)) != SF_OK) return rc;
    if ((rc = sf_moduleclass(S, "rpp", &adc_cls)) != SF_OK) return rc;
    if ((rc = sf_moduleclass(S, "rpp", &pwm_cls)) != SF_OK) return rc;
    if ((rc = sf_moduleclass(S, "rpp", &neo_cls)) != SF_OK) return rc;
    if ((rc = sf_moduleclass(S, "rpp", &tone_cls)) != SF_OK) return rc;

    /* 3. Chaino Hana board 'hana' module (inherits rpp.Rp2040) */
    if ((rc = sf_module(S, "hana", hana_members)) != SF_OK) return rc;
    if ((rc = sf_moduleclass(S, "hana", &hana_cls)) != SF_OK) return rc;

    /* 4. 1.3" SPI OLED 'oled' module */
    static const sf_Reg oled_members[] = {
        SF_NUM("ON",  1),
        SF_NUM("OFF", 0),
        SF_END
    };

    static const sf_Reg oled_board_methods[] = {
        SF_FUNC("init",        RP_FN(ch_oled_init),          "|i"),
        SF_FUNC("close",       RP_FN(ch_oled_close),         ""),
        SF_FUNC("width",       RP_FN(ch_oled_width),         ""),
        SF_FUNC("height",      RP_FN(ch_oled_height),        ""),
        SF_FUNC("setFps",      RP_FN(ch_oled_setfps),        "i"),
        SF_FUNC("getFps",      RP_FN(ch_oled_getfps),        ""),
        SF_FUNC("setBg",       RP_FN(ch_oled_setbg),         "a"),
        SF_FUNC("getBg",       RP_FN(ch_oled_getbg),         ""),
        SF_FUNC("setContrast", RP_FN(ch_oled_setcontrast),   "n"),
        SF_FUNC("setInvert",   RP_FN(ch_oled_setinvert),     "b"),
        SF_FUNC("setRotation", RP_FN(ch_oled_setrotation),   "i"),
        SF_FUNC("setPower",    RP_FN(ch_oled_setpower),      "b"),
        SF_FUNC("freeze",      RP_FN(ch_oled_freeze),        "b"),
        SF_FUNC("flush",       RP_FN(ch_oled_flush),         ""),
        SF_FUNC("clear",       RP_FN(ch_oled_clear),         ""),
        SF_FUNC("getCount",    RP_FN(ch_oled_getcount),      ""),
        SF_FUNC("Rect",        RP_FN(ch_oled_fac_rect),      "ii|a"),
        SF_FUNC("Circle",      RP_FN(ch_oled_fac_circle),    "i|a"),
        SF_FUNC("RoundRect",   RP_FN(ch_oled_fac_roundrect), "ii|a"),
        SF_FUNC("Polygon",     RP_FN(ch_oled_fac_polygon),   "ii|a"),
        SF_FUNC("Shape",       RP_FN(ch_oled_fac_shape),     "l|a"),
        SF_FUNC("Line",        RP_FN(ch_oled_fac_line),      "iiii|a"),
        SF_FUNC("Text",        RP_FN(ch_oled_fac_text),      "s|a"),
        SF_FUNC("DotMap",      RP_FN(ch_oled_fac_dotmap),    NULL),
        SF_FUNC("Group",       RP_FN(ch_oled_fac_group),     ""),
        SF_END
    };

    static const sf_Reg disp_methods[] = {
        SF_FUNC("init",       RP_FN(ch_disp_init),      ""),
        SF_FUNC("setX",       RP_FN(ch_disp_setx),      "n"),
        SF_FUNC("getX",       RP_FN(ch_disp_getx),      ""),
        SF_FUNC("setY",       RP_FN(ch_disp_sety),      "n"),
        SF_FUNC("getY",       RP_FN(ch_disp_gety),      ""),
        SF_FUNC("setXY",      RP_FN(ch_disp_setxy),     "nn"),
        SF_FUNC("setAnchor",  RP_FN(ch_disp_setanchor), "nn"),
        SF_FUNC("setAnchorX", RP_FN(ch_disp_setax),     "n"),
        SF_FUNC("getAnchorX", RP_FN(ch_disp_getax),     ""),
        SF_FUNC("setAnchorY", RP_FN(ch_disp_setay),     "n"),
        SF_FUNC("getAnchorY", RP_FN(ch_disp_getay),     ""),
        SF_FUNC("setRot",     RP_FN(ch_disp_setrot),    "n"),
        SF_FUNC("getRot",     RP_FN(ch_disp_getrot),    ""),
        SF_FUNC("setScale",   RP_FN(ch_disp_setscale),  "n"),
        SF_FUNC("setScaleX",  RP_FN(ch_disp_setsx),     "n"),
        SF_FUNC("getScaleX",  RP_FN(ch_disp_getsx),     ""),
        SF_FUNC("setScaleY",  RP_FN(ch_disp_setsy),     "n"),
        SF_FUNC("getScaleY",  RP_FN(ch_disp_getsy),     ""),
        SF_FUNC("hide",       RP_FN(ch_disp_hide),      ""),
        SF_FUNC("show",       RP_FN(ch_disp_show),      ""),
        SF_FUNC("isShown",    RP_FN(ch_disp_isshown),   ""),
        SF_FUNC("toFront",    RP_FN(ch_disp_tofront),   ""),
        SF_FUNC("toBack",     RP_FN(ch_disp_toback),    ""),
        SF_FUNC("remove",     RP_FN(ch_disp_remove),    ""),
        SF_FUNC("setDx",      RP_FN(ch_disp_setdx),     "n"),
        SF_FUNC("getDx",      RP_FN(ch_disp_getdx),     ""),
        SF_FUNC("setDy",      RP_FN(ch_disp_setdy),     "n"),
        SF_FUNC("getDy",      RP_FN(ch_disp_getdy),     ""),
        SF_FUNC("setDrot",    RP_FN(ch_disp_setdrot),   "n"),
        SF_FUNC("getDrot",    RP_FN(ch_disp_getdrot),   ""),
        SF_FUNC("stopMove",   RP_FN(ch_disp_stopmove),  ""),
        SF_FUNC("blink",      RP_FN(ch_disp_blink),     "n|n"),
        SF_FUNC("stopBlink",  RP_FN(ch_disp_stopblink), ""),
        SF_END
    };

    static const sf_Reg shape_methods[] = {
        SF_FUNC("init",         RP_FN(ch_shape_init),         "ol|a"),
        SF_FUNC("setColor",     RP_FN(ch_shape_setcolor),     "a"),
        SF_FUNC("getColor",     RP_FN(ch_shape_getcolor),     ""),
        SF_FUNC("setLineColor", RP_FN(ch_shape_setlinecolor), "a"),
        SF_FUNC("getLineColor", RP_FN(ch_shape_getlinecolor), ""),
        SF_FUNC("setLineWidth", RP_FN(ch_shape_setlinewidth), "i"),
        SF_FUNC("getLineWidth", RP_FN(ch_shape_getlinewidth), ""),
        SF_FUNC("getWidth",     RP_FN(ch_shape_getwidth),     ""),
        SF_FUNC("getHeight",    RP_FN(ch_shape_getheight),    ""),
        SF_FUNC("setPoints",    RP_FN(ch_shape_setpoints),    "l"),
        SF_FUNC("getPoints",    RP_FN(ch_shape_getpoints),    ""),
        SF_END
    };

    static const sf_Reg rect_methods[] = {
        SF_FUNC("init",      RP_FN(ch_rect_init),      "oii|a"),
        SF_FUNC("setWidth",  RP_FN(ch_rect_setwidth),  "i"),
        SF_FUNC("setHeight", RP_FN(ch_rect_setheight), "i"),
        SF_END
    };

    static const sf_Reg circle_methods[] = {
        SF_FUNC("init",      RP_FN(ch_circle_init),      "oi|a"),
        SF_FUNC("setRadius", RP_FN(ch_circle_setradius), "i"),
        SF_FUNC("getRadius", RP_FN(ch_circle_getradius), ""),
        SF_END
    };

    static const sf_Reg rr_methods[] = {
        SF_FUNC("init",            RP_FN(ch_rr_init),      "oii|a"),
        SF_FUNC("setWidth",        RP_FN(ch_rect_setwidth),  "i"),
        SF_FUNC("setHeight",       RP_FN(ch_rect_setheight), "i"),
        SF_FUNC("setCornerRadius", RP_FN(ch_rr_setcr),     "i"),
        SF_FUNC("getCornerRadius", RP_FN(ch_rr_getcr),     ""),
        SF_END
    };

    static const sf_Reg poly_methods[] = {
        SF_FUNC("init",      RP_FN(ch_poly_init),        "oii|a"),
        SF_FUNC("setRadius", RP_FN(ch_circle_setradius), "i"),
        SF_FUNC("getRadius", RP_FN(ch_circle_getradius), ""),
        SF_FUNC("setSides",  RP_FN(ch_poly_setsides),    "i"),
        SF_FUNC("getSides",  RP_FN(ch_poly_getsides),    ""),
        SF_END
    };

    static const sf_Reg line_methods[] = {
        SF_FUNC("init",    RP_FN(ch_line_init),    "oiiii|a"),
        SF_FUNC("setFrom", RP_FN(ch_line_setfrom), "ii"),
        SF_FUNC("setTo",   RP_FN(ch_line_setto),   "ii"),
        SF_END
    };

    static const sf_Reg text_methods[] = {
        SF_FUNC("init",           RP_FN(ch_text_init),       "os|a"),
        SF_FUNC("setText",        RP_FN(ch_text_settext),    "s"),
        SF_FUNC("getText",        RP_FN(ch_text_gettext),    ""),
        SF_FUNC("setColor",       RP_FN(ch_shape_setcolor),  "a"),
        SF_FUNC("getColor",       RP_FN(ch_shape_getcolor),  ""),
        SF_FUNC("setFont",        RP_FN(ch_text_setfont),    "s|i"),
        SF_FUNC("getFont",        RP_FN(ch_text_getfont),    ""),
        SF_FUNC("setFontSize",    RP_FN(ch_text_setfontsize),"i"),
        SF_FUNC("getFontSize",    RP_FN(ch_text_getfontsize),""),
        SF_FUNC("setWidth",       RP_FN(ch_text_setwidth),   "|i"),
        SF_FUNC("setLineSpacing", RP_FN(ch_text_setlinesp),  "i"),
        SF_FUNC("getLineSpacing", RP_FN(ch_text_getlinesp),  ""),
        SF_FUNC("getWidth",       RP_FN(ch_shape_getwidth),  ""),
        SF_FUNC("getHeight",      RP_FN(ch_shape_getheight), ""),
        SF_END
    };

    static const sf_Reg dot_methods[] = {
        SF_FUNC("init",      RP_FN(ch_dot_init),       NULL),
        SF_FUNC("point",     RP_FN(ch_dot_point),      "iia"),
        SF_FUNC("getPoint",  RP_FN(ch_dot_getpoint),   "ii"),
        SF_FUNC("clear",     RP_FN(ch_dot_clear),      "|a"),
        SF_FUNC("getWidth",  RP_FN(ch_shape_getwidth), ""),
        SF_FUNC("getHeight", RP_FN(ch_shape_getheight),""),
        SF_END
    };

    static const sf_Reg grp_methods[] = {
        SF_FUNC("init",           RP_FN(ch_grp_init),           "o"),
        SF_FUNC("add",            RP_FN(ch_grp_add),            "o*"),
        SF_FUNC("clear",          RP_FN(ch_grp_clear),          ""),
        SF_FUNC("getChild",       RP_FN(ch_grp_getchild),       "i"),
        SF_FUNC("getNumChildren", RP_FN(ch_grp_getnumchildren), ""),
        SF_END
    };

    sf_ClassReg oled_cls   = { "Oled",      "chaino.Chaino", NULL, oled_board_methods, 0,                    NULL                };
    sf_ClassReg disp_cls   = { "Display",   NULL,            NULL, disp_methods,       RP_DATA(oled_obj_sz), RP_FREE(ch_disp_free) };
    sf_ClassReg shape_cls  = { "Shape",     "oled.Display",  NULL, shape_methods,      0,                    NULL                };
    sf_ClassReg rect_cls   = { "Rect",      "oled.Shape",    NULL, rect_methods,       0,                    NULL                };
    sf_ClassReg circle_cls = { "Circle",    "oled.Shape",    NULL, circle_methods,     0,                    NULL                };
    sf_ClassReg rr_cls     = { "RoundRect", "oled.Shape",    NULL, rr_methods,         0,                    NULL                };
    sf_ClassReg poly_cls   = { "Polygon",   "oled.Shape",    NULL, poly_methods,       0,                    NULL                };
    sf_ClassReg line_cls   = { "Line",      "oled.Shape",    NULL, line_methods,       0,                    NULL                };
    sf_ClassReg text_cls   = { "Text",      "oled.Display",  NULL, text_methods,       0,                    NULL                };
    sf_ClassReg dot_cls    = { "DotMap",    "oled.Display",  NULL, dot_methods,        0,                    NULL                };
    sf_ClassReg grp_cls    = { "Group",     "oled.Display",  NULL, grp_methods,        0,                    NULL                };

    if ((rc = sf_module(S, "oled", oled_members)) != SF_OK) return rc;
    if ((rc = sf_moduleclass(S, "oled", &oled_cls)) != SF_OK) return rc;
    if ((rc = sf_moduleclass(S, "oled", &disp_cls)) != SF_OK) return rc;
    if ((rc = sf_moduleclass(S, "oled", &shape_cls)) != SF_OK) return rc;
    if ((rc = sf_moduleclass(S, "oled", &rect_cls)) != SF_OK) return rc;
    if ((rc = sf_moduleclass(S, "oled", &circle_cls)) != SF_OK) return rc;
    if ((rc = sf_moduleclass(S, "oled", &rr_cls)) != SF_OK) return rc;
    if ((rc = sf_moduleclass(S, "oled", &poly_cls)) != SF_OK) return rc;
    if ((rc = sf_moduleclass(S, "oled", &line_cls)) != SF_OK) return rc;
    if ((rc = sf_moduleclass(S, "oled", &text_cls)) != SF_OK) return rc;
    if ((rc = sf_moduleclass(S, "oled", &dot_cls)) != SF_OK) return rc;
    if ((rc = sf_moduleclass(S, "oled", &grp_cls)) != SF_OK) return rc;
    return SF_OK;
}

#endif
