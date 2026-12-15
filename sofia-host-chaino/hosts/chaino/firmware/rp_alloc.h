/* Fixed-size SRAM pool allocator for SofiaScript VM (sf_Alloc contract).
   Strictly returns NULL on OOM (never panics) so sf_realloc's GC-and-retry path works. */
#ifndef RP_ALLOC_H
#define RP_ALLOC_H

#include <stddef.h>
#include <stdint.h>

#ifndef RP_VM_POOL_BYTES
#if defined(__UINTPTR_MAX__) && (__UINTPTR_MAX__ > 0xFFFFFFFFu)
/* 64-bit PC simulator: scale byte cap (~1.8x) to match 32-bit RP2040 object capacity */
#define RP_VM_POOL_BYTES (320u * 1024u)
#else
#define RP_VM_POOL_BYTES (176u * 1024u)
#endif
#endif

typedef struct rp_Pool {
    uint8_t *base;
    size_t capacity;
    size_t used;
    size_t peak;
    uint32_t allocs;
    uint32_t frees;
    void *head; /* internal block list */
} rp_Pool;

size_t rp_pool_largest_free(const rp_Pool *pool);
void rp_pool_init(rp_Pool *pool, void *mem, size_t capacity);
void *rp_alloc_cb(void *ud, void *ptr, size_t oldsize, size_t newsize);

#endif
