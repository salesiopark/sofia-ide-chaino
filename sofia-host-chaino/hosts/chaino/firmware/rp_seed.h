/* Board entropy seed header included via -include rp_seed.h (or -DSF_USER_H='"rp_seed.h"').
   Prevents implicit-declaration errors in GCC 14 when SF_SEED() is expanded in sf_std.c. */
#ifndef RP_SEED_H
#define RP_SEED_H

#include <stdint.h>

uint32_t rp2040_seed(void);
struct sf_State;
int rp_vm_loop_service(struct sf_State *S);
#define SF_LOOP_SERVICE(S) rp_vm_loop_service(S)

#ifndef SF_SEED
#define SF_SEED() rp2040_seed()
#endif

/* Pico SDK's pico_float ROM init defines a global symbol named 'sf_table' (single-float table),
   which collides with SofiaScript's sf_table() API. Rename Sofia's symbol on RP2040 builds. */
#ifdef PICO_BUILD
#define sf_table sofia_sf_table
#endif

#endif
