/* Single source of truth for the 'chaino' Sofia host module (v5: Chaino/Hana inheritance + Tone + I2C chain).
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
static void rp_fn_micros(sf_Call *c);
static void rp_fn_memused(sf_Call *c);
static void rp_fn_note(sf_Call *c);
static void rp_fn_scan(sf_Call *c);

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

/* Hana subclass (inherits Chaino) */
static void ch_hana_init(sf_Call *c);
static void ch_hana_pin(sf_Call *c);
static void ch_hana_adc(sf_Call *c);
static void ch_hana_pwm(sf_Call *c);
static void ch_hana_neopixel(sf_Call *c);
static void ch_hana_tone(sf_Call *c);

/* Device classes */
static void rp_pin_init(sf_Call *c);
static void rp_pin_read(sf_Call *c);
static void rp_pin_write(sf_Call *c);
static void rp_pin_toggle(sf_Call *c);
static void rp_pin_setmode(sf_Call *c);
static void rp_pin_getmode(sf_Call *c);
static void rp_pin_onchange(sf_Call *c);
static void rp_pin_close(sf_Call *c);
static void rp_pin_free(sf_State *S, void *data);

static void rp_adc_init(sf_Call *c);
static void rp_adc_read(sf_Call *c);
static void rp_adc_close(sf_Call *c);
static void rp_adc_free(sf_State *S, void *data);

static void rp_pwm_init(sf_Call *c);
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
static void ch_tone_play(sf_Call *c);
static void ch_tone_stop(sf_Call *c);
static void ch_tone_close(sf_Call *c);
static void ch_tone_free(sf_State *S, void *data);

#define RP_FN(sym)   sym
#define RP_DATA(sz)  (sz)
#define RP_FREE(fn)  (fn)
#endif

static inline int chaino_register_tables(sf_State *S,
                                         size_t board_sz, size_t pin_sz, size_t adc_sz,
                                         size_t pwm_sz, size_t neo_sz, size_t tone_sz) {
    (void)board_sz; (void)pin_sz; (void)adc_sz; (void)pwm_sz; (void)neo_sz; (void)tone_sz;

    static const sf_Reg mod_members[] = {
        SF_FUNC("sleep",   RP_FN(rp_fn_sleep),   "n"),
        SF_FUNC("poll",    RP_FN(rp_fn_poll),    ""),
        SF_FUNC("millis",  RP_FN(rp_fn_millis),  ""),
        SF_FUNC("micros",  RP_FN(rp_fn_micros),  ""),
        SF_FUNC("memUsed", RP_FN(rp_fn_memused), ""),
        SF_FUNC("note",    RP_FN(rp_fn_note),    "s"),
        SF_FUNC("scan",    RP_FN(rp_fn_scan),    ""),
        SF_NUM("OUT",          RP_PIN_OUT),
        SF_NUM("IN",           RP_PIN_IN),
        SF_NUM("IN_PULL_UP",   RP_PIN_IN_PULL_UP),
        SF_NUM("IN_PULL_DOWN", RP_PIN_IN_PULL_DOWN),
        SF_NUM("GRB",          RP_NEO_GRB),
        SF_NUM("RGB",          RP_NEO_RGB),
        SF_NUM("GRBW",         RP_NEO_GRBW),
        SF_NUM("RGBW",         RP_NEO_RGBW),
        SF_END
    };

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

    static const sf_Reg hana_methods[] = {
        SF_FUNC("init",     RP_FN(ch_hana_init),     "|i"),
        SF_FUNC("Pin",      RP_FN(ch_hana_pin),      "i|ib"),
        SF_FUNC("Adc",      RP_FN(ch_hana_adc),      "i"),
        SF_FUNC("Pwm",      RP_FN(ch_hana_pwm),      "i|n"),
        SF_FUNC("Neopixel", RP_FN(ch_hana_neopixel), "ii|i"),
        SF_FUNC("Tone",     RP_FN(ch_hana_tone),     "i"),
        SF_END
    };

    static const sf_Reg pin_methods[] = {
        SF_FUNC("init",     RP_FN(rp_pin_init),     "oi|ib"),
        SF_FUNC("read",     RP_FN(rp_pin_read),     ""),
        SF_FUNC("write",    RP_FN(rp_pin_write),    "b"),
        SF_FUNC("toggle",   RP_FN(rp_pin_toggle),   ""),
        SF_FUNC("setMode",  RP_FN(rp_pin_setmode),  "i|b"),
        SF_FUNC("getMode",  RP_FN(rp_pin_getmode),  ""),
        SF_FUNC("onChange", RP_FN(rp_pin_onchange), "|f"),
        SF_FUNC("close",    RP_FN(rp_pin_close),    ""),
        SF_END
    };

    static const sf_Reg adc_methods[] = {
        SF_FUNC("init",  RP_FN(rp_adc_init),  "oi"),
        SF_FUNC("read",  RP_FN(rp_adc_read),  ""),
        SF_FUNC("close", RP_FN(rp_adc_close), ""),
        SF_END
    };

    static const sf_Reg pwm_methods[] = {
        SF_FUNC("init",    RP_FN(rp_pwm_init),    "oi|n"),
        SF_FUNC("setDuty", RP_FN(rp_pwm_setduty), "n"),
        SF_FUNC("getDuty", RP_FN(rp_pwm_getduty), ""),
        SF_FUNC("setFreq", RP_FN(rp_pwm_setfreq), "n"),
        SF_FUNC("getFreq", RP_FN(rp_pwm_getfreq), ""),
        SF_FUNC("close",   RP_FN(rp_pwm_close),   ""),
        SF_END
    };

    static const sf_Reg neo_methods[] = {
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

    static const sf_Reg tone_methods[] = {
        SF_FUNC("init",  RP_FN(ch_tone_init),  "oi"),
        SF_FUNC("play",  RP_FN(ch_tone_play),  "n|i"),
        SF_FUNC("stop",  RP_FN(ch_tone_stop),  ""),
        SF_FUNC("close", RP_FN(ch_tone_close), ""),
        SF_END
    };

    sf_ClassReg board_cls = { "Chaino",   NULL,            NULL, board_methods, RP_DATA(board_sz), RP_FREE(ch_board_free) };
    sf_ClassReg hana_cls  = { "Hana",     "chaino.Chaino", NULL, hana_methods,  0,                 NULL                   };
    sf_ClassReg pin_cls   = { "Pin",      NULL,            NULL, pin_methods,   RP_DATA(pin_sz),   RP_FREE(rp_pin_free)   };
    sf_ClassReg adc_cls   = { "Adc",      NULL,            NULL, adc_methods,   RP_DATA(adc_sz),   RP_FREE(rp_adc_free)   };
    sf_ClassReg pwm_cls   = { "Pwm",      NULL,            NULL, pwm_methods,   RP_DATA(pwm_sz),   RP_FREE(rp_pwm_free)   };
    sf_ClassReg neo_cls   = { "Neopixel", NULL,            NULL, neo_methods,   RP_DATA(neo_sz),   RP_FREE(rp_neo_free)   };
    sf_ClassReg tone_cls  = { "Tone",     NULL,            NULL, tone_methods,  RP_DATA(tone_sz),  RP_FREE(ch_tone_free)  };

    int rc;
    if ((rc = sf_module(S, "chaino", mod_members)) != SF_OK) return rc;
    if ((rc = sf_moduleclass(S, "chaino", &board_cls)) != SF_OK) return rc;
    if ((rc = sf_moduleclass(S, "chaino", &hana_cls)) != SF_OK) return rc;
    if ((rc = sf_moduleclass(S, "chaino", &pin_cls)) != SF_OK) return rc;
    if ((rc = sf_moduleclass(S, "chaino", &adc_cls)) != SF_OK) return rc;
    if ((rc = sf_moduleclass(S, "chaino", &pwm_cls)) != SF_OK) return rc;
    if ((rc = sf_moduleclass(S, "chaino", &neo_cls)) != SF_OK) return rc;
    if ((rc = sf_moduleclass(S, "chaino", &tone_cls)) != SF_OK) return rc;
    return SF_OK;
}

#endif
