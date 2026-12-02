#ifndef HEAPLENS_H
#define HEAPLENS_H

#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#define HEAPLENS_VERSION  "0.3.0"
#define HL_ALIGN          16UL
#define HL_MIN_CHUNK_SIZE 32UL
#define HL_HDR_SIZE       16UL
#define HL_PREV_INUSE     0x1UL
#define HL_ALIGNED        0x2UL   /* fake header bit: user pointer came from hl_aligned_alloc */
#define HL_FLAGS_MASK     0x7UL

/* glibc's default tcache has 64 bins of 7 entries, covering 0x20..0x410. */
#define HL_TCACHE_BINS    64
#define HL_TCACHE_MAX     7
#define HL_DEFAULT_ARENA  4096UL

typedef enum {
    HL_OK = 0,
    HL_ERR_OOM = -1,
    HL_ERR_DOUBLE_FREE = -2,
    HL_ERR_UNALIGNED = -3,
    HL_ERR_CORRUPT_SIZE = -4,
    HL_ERR_BOUNDS = -5,
    HL_ERR_OVERFLOW = -6,
    HL_ERR_INVALID_ARG = -7
} hl_status_t;

typedef struct hl_chunk {
    uint64_t prev_size;
    uint64_t size_flags;
} hl_chunk_t;

typedef struct hl_tcache_entry {
    uintptr_t next_mangled;
    uintptr_t key;
} hl_tcache_entry_t;

typedef struct hl_free_node {
    struct hl_chunk *fd;
    struct hl_chunk *bk;
} hl_free_node_t;

typedef struct {
    uint8_t *base;
    size_t capacity;
    hl_chunk_t *top;
    uintptr_t tcache_heads[HL_TCACHE_BINS];
    uint8_t tcache_counts[HL_TCACHE_BINS];
    hl_chunk_t *unsorted_head;
    uintptr_t tcache_key_secret;
    bool safe_linking;
    hl_status_t last_error;
    atomic_flag lock;
} hl_arena_t;

/* Arena spinlock. Every public allocator entry point takes it, so a single
 * arena can be shared by cooperating threads without a global malloc lock. */
static inline void hl_arena_lock(hl_arena_t *arena) {
    while (atomic_flag_test_and_set_explicit(&arena->lock, memory_order_acquire)) {
        /* spin */
    }
}

static inline void hl_arena_unlock(hl_arena_t *arena) {
    atomic_flag_clear_explicit(&arena->lock, memory_order_release);
}

typedef struct {
    size_t capacity;          /* usable arena bytes */
    size_t chunk_count;       /* physical chunks including top */
    size_t allocated_chunks;
    size_t free_chunks;       /* top + tcache + unsorted */
    size_t allocated_bytes;   /* chunk footprints, headers included */
    size_t free_bytes;
    size_t top_bytes;
    size_t tcache_bytes;
    size_t unsorted_bytes;
    size_t largest_free_bytes;
    size_t tcache_chunks;
    size_t unsorted_chunks;
    unsigned tcache_occupancy_pct;
    unsigned fragmentation_pct; /* (free - largest) / free * 100 */
    hl_status_t audit;
} hl_stats_t;

/* Safe-Linking pointer mangling (glibc >= 2.32 PROTECT_PTR / REVEAL_PTR) */
static inline uintptr_t hl_protect_ptr(uintptr_t pos, uintptr_t ptr) {
    return (pos >> 12) ^ ptr;
}

static inline uintptr_t hl_reveal_ptr(uintptr_t pos, uintptr_t mangled) {
    return (pos >> 12) ^ mangled;
}

static inline size_t hl_chunk_size(const hl_chunk_t *c) {
    return (size_t)(c->size_flags & ~HL_FLAGS_MASK);
}

static inline bool hl_prev_inuse(const hl_chunk_t *c) {
    return (c->size_flags & HL_PREV_INUSE) != 0;
}

/* Lifecycle & allocation primitives */
int hl_arena_init(hl_arena_t *arena, size_t capacity, bool safe_linking);
void hl_arena_destroy(hl_arena_t *arena);
bool hl_arena_owns(const hl_arena_t *arena, const void *ptr);

void *hl_malloc(hl_arena_t *arena, size_t req_size);
void *hl_calloc(hl_arena_t *arena, size_t nmemb, size_t size);
void *hl_realloc(hl_arena_t *arena, void *user_ptr, size_t new_size);
void *hl_reallocarray(hl_arena_t *arena, void *user_ptr, size_t nmemb, size_t size);
void *hl_aligned_alloc(hl_arena_t *arena, size_t alignment, size_t size);
hl_status_t hl_free(hl_arena_t *arena, void *user_ptr);

/* Bounds-aware usable size. The legacy hl_usable_size() cannot validate a
 * pointer because it has no arena reference; prefer hl_usable_size_in(). */
size_t hl_usable_size(const void *user_ptr);
hl_status_t hl_usable_size_in(const hl_arena_t *arena, const void *user_ptr, size_t *size_out);

/* Verification & telemetry */
hl_status_t hl_audit(const hl_arena_t *arena);
hl_status_t hl_stats(const hl_arena_t *arena, hl_stats_t *out);
const char *hl_status_str(hl_status_t st);

/* Visualization */
void hl_dump_heap(const hl_arena_t *arena, FILE *out, bool no_color);
void hl_dump_bins(const hl_arena_t *arena, FILE *out, bool no_color);
void hl_dump_stats(const hl_arena_t *arena, FILE *out, bool no_color);
void hl_export_json(const hl_arena_t *arena, FILE *out);

#endif /* HEAPLENS_H */
