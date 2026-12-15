/* Sofia 'chaino' host module registration and lifecycle hooks. */
#ifndef RP_HOST_H
#define RP_HOST_H

#include <stddef.h>
#include <stdint.h>
#include "sofia.h"

/* Single source of truth for hostlist cache buffer size (shared by main.c and sim_rp2040.c). */
#define RP_HOSTLIST_CAP 8192u

/* Optional: configure firmware version string reported by Chaino.getVersion() on local board. */
void rp_host_set_fw_version(const char *ver);

/* Reset per-VM host state (local hardware FIRST, then active remote I2C sessions via
   stop-immune cleanup RPC). Safe to call before registering chaino and after sf_close().
   Returns number of remote nodes that failed to acknowledge SESSION_END (0 = all clean);
   if warn_buf != NULL and failures > 0, writes a human-readable warning string into warn_buf. */
int rp_host_reset_ex(char *warn_buf, size_t warn_cap);
void rp_host_reset(void);

/* Register Chaino host modules ('chaino', 'rpp', 'hana', and future 'oled') on S. */
int rp_host_register(sf_State *S);

/* Independent LIFO queues for user callbacks and device finalizers. */
unsigned rp_host_run_exit_hooks(sf_State *S, char *warn, size_t cap);
void rp_host_keepalive(void);
void rp_host_keepalive_one(void);
void rp_runtime_sample(sf_State *S);
void rp_module_probe(uint32_t host_hash);
const uint8_t *rp_module_data(size_t *len);
const uint8_t *rp_module_api(size_t *len);
uint32_t rp_module_id(void);
void rp_module_binding(int enable);
int rp_module_invoke(sf_State *S, uint8_t op, const char *data, size_t len);
int rp_is_slave(void);

/* Compute the host API hash from a hostlist text (matching sofia-script/2-c sf_hostapihash). */
uint32_t rp_host_compute_hash_from_list(const char *hostlist, size_t len);

/* Cache hostlist string + host_api_hash into static buffers once at boot using the given allocator. */
int rp_host_build_hostlist_cache(sf_Alloc alloc, void *ud,
                                 char *out_buf, size_t buf_cap, size_t *out_len, uint32_t *out_hash);

#endif
