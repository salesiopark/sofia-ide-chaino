/* Fixed-size coalescing boundary-tag allocator for the 176 KB Sofia VM pool.
   - 8-byte aligned payloads (sufficient for uint64_t / double sf_Value on ARM Cortex-M0+ & x64).
   - Immediate forward + backward coalescing on free.
   - In-place shrink and in-place grow (merging adjacent free block) for realloc.
   - Strictly returns NULL when out of memory; never panics or aborts. */
#include <string.h>
#include "rp_alloc.h"

#define RP_ALIGN 8u
#define RP_ALIGN_UP(x) (((x) + (RP_ALIGN - 1u)) & ~(size_t)(RP_ALIGN - 1u))
#define RP_MIN_SPLIT 16u

typedef struct rp_Block {
    uint32_t size;      /* payload bytes */
    uint32_t flags;     /* bit 0: 1 = used, 0 = free */
    struct rp_Block *prev;
    struct rp_Block *next;
} rp_Block;

#define RP_HDR_SIZE RP_ALIGN_UP(sizeof(rp_Block))
#define RP_USED_BIT 1u

static inline int is_used(const rp_Block *b) {
    return (b->flags & RP_USED_BIT) != 0u;
}

static inline uint8_t *block_payload(rp_Block *b) {
    return (uint8_t *)b + RP_HDR_SIZE;
}

static inline rp_Block *payload_block(void *ptr) {
    return (rp_Block *)((uint8_t *)ptr - RP_HDR_SIZE);
}

void rp_pool_init(rp_Pool *pool, void *mem, size_t capacity) {
    uintptr_t raw = (uintptr_t)mem;
    uintptr_t aligned = (raw + (RP_ALIGN - 1u)) & ~(uintptr_t)(RP_ALIGN - 1u);
    size_t pad = (size_t)(aligned - raw);
    rp_Block *first;

    memset(pool, 0, sizeof *pool);
    if (mem == NULL || capacity <= pad + RP_HDR_SIZE + RP_ALIGN)
        return;

    pool->base = (uint8_t *)aligned;
    pool->capacity = (capacity - pad) & ~(size_t)(RP_ALIGN - 1u);

    first = (rp_Block *)pool->base;
    first->size = (uint32_t)(pool->capacity - RP_HDR_SIZE);
    first->flags = 0u;
    first->prev = NULL;
    first->next = NULL;
    pool->head = first;
}

static void try_split(rp_Block *b, size_t want) {
    size_t rem;
    rp_Block *nb;
    if (b->size < want + RP_HDR_SIZE + RP_MIN_SPLIT)
        return;
    rem = b->size - want - RP_HDR_SIZE;
    nb = (rp_Block *)(block_payload(b) + want);
    nb->size = (uint32_t)rem;
    nb->flags = 0u;
    nb->prev = b;
    nb->next = b->next;
    if (b->next != NULL)
        b->next->prev = nb;
    b->next = nb;
    b->size = (uint32_t)want;
}

static void coalesce(rp_Block *b) {
    /* Merge with next if free */
    if (b->next != NULL && !is_used(b->next)) {
        rp_Block *nx = b->next;
        b->size += (uint32_t)RP_HDR_SIZE + nx->size;
        b->next = nx->next;
        if (nx->next != NULL)
            nx->next->prev = b;
    }
    /* Merge with prev if free */
    if (b->prev != NULL && !is_used(b->prev)) {
        rp_Block *pr = b->prev;
        pr->size += (uint32_t)RP_HDR_SIZE + b->size;
        pr->next = b->next;
        if (b->next != NULL)
            b->next->prev = pr;
    }
}

static void *pool_malloc(rp_Pool *pool, size_t nbytes) {
    size_t want = nbytes == 0 ? RP_ALIGN : RP_ALIGN_UP(nbytes);
    rp_Block *b = (rp_Block *)pool->head;
    rp_Block *best = NULL;

    /* Best-fit scan keeps fragmentation very low on a 176 KB heap */
    while (b != NULL) {
        if (!is_used(b) && b->size >= want) {
            if (best == NULL || b->size < best->size) {
                best = b;
                if (best->size == want)
                    break;
            }
        }
        b = b->next;
    }
    if (best == NULL)
        return NULL;

    try_split(best, want);
    best->flags |= RP_USED_BIT;
    pool->used += best->size + RP_HDR_SIZE;
    if (pool->used > pool->peak)
        pool->peak = pool->used;
    pool->allocs++;
    return block_payload(best);
}

static void pool_free(rp_Pool *pool, void *ptr) {
    rp_Block *b;
    if (ptr == NULL)
        return;
    b = payload_block(ptr);
    if (!is_used(b))
        return;
    b->flags &= ~RP_USED_BIT;
    pool->used -= b->size + RP_HDR_SIZE;
    pool->frees++;
    coalesce(b);
}

void *rp_alloc_cb(void *ud, void *ptr, size_t oldsize, size_t newsize) {
    rp_Pool *pool = (rp_Pool *)ud;
    size_t want;
    rp_Block *b;
    void *np;

    if (pool == NULL || pool->head == NULL)
        return NULL;

    if (newsize == 0) {
        pool_free(pool, ptr);
        return NULL;
    }
    if (ptr == NULL)
        return pool_malloc(pool, newsize);

    want = RP_ALIGN_UP(newsize);
    b = payload_block(ptr);

    /* Shrink or fits in current block */
    if (want <= b->size) {
        size_t old_block_sz = b->size;
        try_split(b, want);
        if (b->size < old_block_sz) {
            pool->used -= (old_block_sz - b->size);
            /* If a split block was created, merge it with the following free block if any */
            if (b->next != NULL && !is_used(b->next))
                coalesce(b->next);
        }
        return ptr;
    }

    /* Try in-place expansion into adjacent free next block */
    if (b->next != NULL && !is_used(b->next) &&
        (size_t)b->size + RP_HDR_SIZE + b->next->size >= want) {
        rp_Block *nx = b->next;
        size_t old_block_sz = b->size;
        b->size += (uint32_t)RP_HDR_SIZE + nx->size;
        b->next = nx->next;
        if (nx->next != NULL)
            nx->next->prev = b;
        try_split(b, want);
        pool->used += (b->size - old_block_sz);
        if (pool->used > pool->peak)
            pool->peak = pool->used;
        return ptr;
    }

    /* Fallback: allocate new, copy min(oldsize, newsize), free old */
    np = pool_malloc(pool, newsize);
    if (np == NULL)
        return NULL;
    {
        size_t copy_n = oldsize < b->size ? oldsize : b->size;
        if (copy_n > newsize)
            copy_n = newsize;
        memcpy(np, ptr, copy_n);
    }
    pool_free(pool, ptr);
    return np;
}

size_t rp_pool_largest_free(const rp_Pool *pool) {
    size_t max = 0;
    for (const rp_Block *b = pool->head; b; b = b->next)
        if (!is_used(b) && b->size > max) max = b->size;
    return max;
}
