#ifndef HEAPLENS_H
#define HEAPLENS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#define HEAPLENS_VERSION  "0.2.0"
#define HL_ALIGN          16UL
#define HL_MIN_CHUNK_SIZE 32UL
#define HL_HDR_SIZE       16UL
#define HL_PREV_INUSE     0x1UL
#define HL_FLAGS_MASK     0x7UL

#define HL_TCACHE_BINS    8
#define HL_TCACHE_MAX     7
#define HL_DEFAULT_ARENA  4096UL

typedef enum {
    HL_OK = 0,
    HL_ERR_OOM = -1,
    HL_ERR_DOUBLE_FREE = -2,
    HL_ERR_UNALIGNED = -3,
    HL_ERR_CORRUPT_SIZE = -4,
    HL_ERR_BOUNDS = -5,
    HL_ERR_OVERFLOW = -6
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
} hl_arena_t;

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

void *hl_malloc(hl_arena_t *arena, size_t req_size);
void *hl_calloc(hl_arena_t *arena, size_t nmemb, size_t size);
void *hl_realloc(hl_arena_t *arena, void *user_ptr, size_t new_size);
hl_status_t hl_free(hl_arena_t *arena, void *user_ptr);
size_t hl_usable_size(const void *user_ptr);

hl_status_t hl_audit(const hl_arena_t *arena);
const char *hl_status_str(hl_status_t st);

/* Visualization & Telemetry */
void hl_dump_heap(const hl_arena_t *arena, FILE *out, bool no_color);
void hl_dump_bins(const hl_arena_t *arena, FILE *out, bool no_color);
void hl_export_json(const hl_arena_t *arena, FILE *out);

#endif /* HEAPLENS_H */
