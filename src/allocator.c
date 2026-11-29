#define _GNU_SOURCE
#include "heaplens.h"

#include <limits.h>
#include <string.h>
#include <sys/mman.h>

static size_t request_to_chunk_size(size_t req) {
    size_t needed = req + HL_HDR_SIZE;
    if (needed < HL_MIN_CHUNK_SIZE) {
        return HL_MIN_CHUNK_SIZE;
    }
    return (needed + (HL_ALIGN - 1)) & ~(HL_ALIGN - 1);
}

static int size_to_tcache_idx(size_t chunk_sz) {
    if (chunk_sz < HL_MIN_CHUNK_SIZE) {
        return -1;
    }
    size_t idx = (chunk_sz - HL_MIN_CHUNK_SIZE) / HL_ALIGN;
    return (idx < HL_TCACHE_BINS) ? (int)idx : -1;
}

static hl_chunk_t *next_phys_chunk(const hl_arena_t *a, const hl_chunk_t *c) {
    uint8_t *next = (uint8_t *)c + hl_chunk_size(c);
    if (next >= a->base + a->capacity) {
        return NULL;
    }
    return (hl_chunk_t *)next;
}

static uintptr_t encode_fd(const hl_arena_t *a, uintptr_t slot_addr, uintptr_t target) {
    return a->safe_linking ? hl_protect_ptr(slot_addr, target) : target;
}

static uintptr_t decode_fd(const hl_arena_t *a, uintptr_t slot_addr, uintptr_t stored) {
    return a->safe_linking ? hl_reveal_ptr(slot_addr, stored) : stored;
}

static void unsorted_remove(hl_arena_t *a, hl_chunk_t *c) {
    hl_free_node_t *node = (hl_free_node_t *)((uint8_t *)c + HL_HDR_SIZE);
    if (node->bk) {
        hl_free_node_t *bk_node = (hl_free_node_t *)((uint8_t *)node->bk + HL_HDR_SIZE);
        bk_node->fd = node->fd;
    } else {
        a->unsorted_head = node->fd;
    }
    if (node->fd) {
        hl_free_node_t *fd_node = (hl_free_node_t *)((uint8_t *)node->fd + HL_HDR_SIZE);
        fd_node->bk = node->bk;
    }
    node->fd = NULL;
    node->bk = NULL;
}

static void unsorted_push(hl_arena_t *a, hl_chunk_t *c) {
    hl_free_node_t *node = (hl_free_node_t *)((uint8_t *)c + HL_HDR_SIZE);
    node->bk = NULL;
    node->fd = a->unsorted_head;
    if (a->unsorted_head) {
        hl_free_node_t *head_node = (hl_free_node_t *)((uint8_t *)a->unsorted_head + HL_HDR_SIZE);
        head_node->bk = c;
    }
    a->unsorted_head = c;
}

int hl_arena_init(hl_arena_t *arena, size_t capacity, bool safe_linking) {
    if (!arena || capacity < 256) {
        return -1;
    }
    size_t aligned_cap = (capacity + 4095UL) & ~4095UL;
    void *mem = mmap(NULL, aligned_cap, PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (mem == MAP_FAILED) {
        return -1;
    }

    memset(arena, 0, sizeof(*arena));
    arena->base = (uint8_t *)mem;
    arena->capacity = aligned_cap;
    arena->safe_linking = safe_linking;
    arena->tcache_key_secret = ((uintptr_t)mem >> 4) ^ 0x5a5a5a5a5a5a5a5aULL;
    arena->last_error = HL_OK;

    arena->top = (hl_chunk_t *)arena->base;
    arena->top->prev_size = 0;
    arena->top->size_flags = aligned_cap | HL_PREV_INUSE;
    return 0;
}

void hl_arena_destroy(hl_arena_t *arena) {
    if (arena && arena->base) {
        munmap(arena->base, arena->capacity);
        memset(arena, 0, sizeof(*arena));
    }
}

size_t hl_usable_size(const void *user_ptr) {
    if (!user_ptr) {
        return 0;
    }
    const hl_chunk_t *c = (const hl_chunk_t *)((const uint8_t *)user_ptr - HL_HDR_SIZE);
    size_t csz = hl_chunk_size(c);
    return (csz >= HL_MIN_CHUNK_SIZE) ? (csz - HL_HDR_SIZE) : 0;
}

void *hl_malloc(hl_arena_t *a, size_t req_size) {
    if (!a || !a->base) {
        return NULL;
    }
    if (req_size > a->capacity) {
        a->last_error = HL_ERR_OOM;
        return NULL;
    }
    size_t nb = request_to_chunk_size(req_size);
    int tc_idx = size_to_tcache_idx(nb);

    /* 1. Check per-size tcache bin (LIFO) */
    if (tc_idx >= 0 && a->tcache_counts[tc_idx] > 0) {
        uintptr_t entry_addr = a->tcache_heads[tc_idx];
        if ((entry_addr & (HL_ALIGN - 1)) != 0) {
            a->last_error = HL_ERR_UNALIGNED;
            return NULL;
        }
        if (entry_addr < (uintptr_t)(a->base + HL_HDR_SIZE) ||
            entry_addr >= (uintptr_t)(a->base + a->capacity)) {
            a->last_error = HL_ERR_BOUNDS;
            return NULL;
        }
        hl_tcache_entry_t *e = (hl_tcache_entry_t *)entry_addr;
        uintptr_t next_entry = decode_fd(a, (uintptr_t)&e->next_mangled, e->next_mangled);
        a->tcache_heads[tc_idx] = next_entry;
        a->tcache_counts[tc_idx]--;
        e->key = 0;
        e->next_mangled = 0;
        a->last_error = HL_OK;
        return (void *)entry_addr;
    }

    /* 2. Search unsorted freelist (first-fit with remainder splitting) */
    hl_chunk_t *cur = a->unsorted_head;
    while (cur) {
        size_t csz = hl_chunk_size(cur);
        if (csz >= nb) {
            unsorted_remove(a, cur);
            if (csz - nb >= HL_MIN_CHUNK_SIZE) {
                size_t rem_sz = csz - nb;
                cur->size_flags = nb | (cur->size_flags & HL_PREV_INUSE);
                hl_chunk_t *rem = (hl_chunk_t *)((uint8_t *)cur + nb);
                rem->prev_size = nb;
                rem->size_flags = rem_sz | HL_PREV_INUSE;
                hl_chunk_t *after = next_phys_chunk(a, rem);
                if (after) {
                    after->prev_size = rem_sz;
                    after->size_flags &= ~HL_PREV_INUSE;
                }
                unsorted_push(a, rem);
            } else {
                hl_chunk_t *after = next_phys_chunk(a, cur);
                if (after) {
                    after->size_flags |= HL_PREV_INUSE;
                }
            }
            a->last_error = HL_OK;
            return (uint8_t *)cur + HL_HDR_SIZE;
        }
        hl_free_node_t *n = (hl_free_node_t *)((uint8_t *)cur + HL_HDR_SIZE);
        cur = n->fd;
    }

    /* 3. Carve from wilderness (top chunk) */
    size_t top_sz = hl_chunk_size(a->top);
    if (top_sz < nb + HL_MIN_CHUNK_SIZE) {
        a->last_error = HL_ERR_OOM;
        return NULL;
    }

    hl_chunk_t *alloc = a->top;
    size_t new_top_sz = top_sz - nb;
    alloc->size_flags = nb | (alloc->size_flags & HL_PREV_INUSE);

    hl_chunk_t *new_top = (hl_chunk_t *)((uint8_t *)alloc + nb);
    new_top->prev_size = nb;
    new_top->size_flags = new_top_sz | HL_PREV_INUSE;
    a->top = new_top;

    a->last_error = HL_OK;
    return (uint8_t *)alloc + HL_HDR_SIZE;
}

void *hl_calloc(hl_arena_t *a, size_t nmemb, size_t size) {
    if (!a) {
        return NULL;
    }
    if (nmemb != 0 && size > SIZE_MAX / nmemb) {
        a->last_error = HL_ERR_OVERFLOW;
        return NULL;
    }
    size_t total = nmemb * size;
    void *p = hl_malloc(a, total);
    if (p) {
        memset(p, 0, hl_usable_size(p));
    }
    return p;
}

void *hl_realloc(hl_arena_t *a, void *user_ptr, size_t new_size) {
    if (!a) {
        return NULL;
    }
    if (!user_ptr) {
        return hl_malloc(a, new_size);
    }
    if (new_size == 0) {
        hl_free(a, user_ptr);
        return NULL;
    }

    size_t old_usable = hl_usable_size(user_ptr);
    if (new_size <= old_usable) {
        a->last_error = HL_OK;
        return user_ptr;
    }

    void *fresh = hl_malloc(a, new_size);
    if (!fresh) {
        return NULL;
    }
    memcpy(fresh, user_ptr, old_usable);
    hl_free(a, user_ptr);
    return fresh;
}

hl_status_t hl_free(hl_arena_t *a, void *user_ptr) {
    if (!a || !user_ptr) {
        return HL_OK;
    }
    uintptr_t uaddr = (uintptr_t)user_ptr;
    if ((uaddr & (HL_ALIGN - 1)) != 0) {
        return (a->last_error = HL_ERR_UNALIGNED);
    }
    if (uaddr < (uintptr_t)(a->base + HL_HDR_SIZE) ||
        uaddr >= (uintptr_t)(a->base + a->capacity)) {
        return (a->last_error = HL_ERR_BOUNDS);
    }

    hl_chunk_t *c = (hl_chunk_t *)((uint8_t *)user_ptr - HL_HDR_SIZE);
    size_t csz = hl_chunk_size(c);
    if (csz < HL_MIN_CHUNK_SIZE || (csz & (HL_ALIGN - 1)) != 0 ||
        (uint8_t *)c + csz > a->base + a->capacity || c == a->top) {
        return (a->last_error = HL_ERR_CORRUPT_SIZE);
    }

    int tc_idx = size_to_tcache_idx(csz);
    hl_tcache_entry_t *entry = (hl_tcache_entry_t *)user_ptr;

    /* Glibc tcache key double-free check */
    if (entry->key == a->tcache_key_secret) {
        return (a->last_error = HL_ERR_DOUBLE_FREE);
    }

    /* Fast path: insert into tcache if bin not full (keeps PREV_INUSE set on next chunk) */
    if (tc_idx >= 0 && a->tcache_counts[tc_idx] < HL_TCACHE_MAX) {
        entry->next_mangled = encode_fd(a, (uintptr_t)&entry->next_mangled, a->tcache_heads[tc_idx]);
        entry->key = a->tcache_key_secret;
        a->tcache_heads[tc_idx] = uaddr;
        a->tcache_counts[tc_idx]++;
        return (a->last_error = HL_OK);
    }

    /* Slow path: unsorted bin with backward + forward + top coalescing */
    hl_chunk_t *next = next_phys_chunk(a, c);
    if (!next) {
        return (a->last_error = HL_ERR_CORRUPT_SIZE);
    }
    if (next != a->top && !hl_prev_inuse(next)) {
        return (a->last_error = HL_ERR_DOUBLE_FREE);
    }

    /* Backward coalesce if previous physical chunk is free in unsorted bin */
    if (!hl_prev_inuse(c)) {
        size_t psize = c->prev_size;
        hl_chunk_t *prev = (hl_chunk_t *)((uint8_t *)c - psize);
        if ((uint8_t *)prev < a->base || hl_chunk_size(prev) != psize) {
            return (a->last_error = HL_ERR_CORRUPT_SIZE);
        }
        unsorted_remove(a, prev);
        csz += psize;
        c = prev;
    }

    /* Forward coalesce with top chunk or free next chunk */
    if (next == a->top) {
        size_t top_sz = hl_chunk_size(a->top);
        c->size_flags = (csz + top_sz) | (c->size_flags & HL_PREV_INUSE);
        a->top = c;
        return (a->last_error = HL_OK);
    }

    hl_chunk_t *next_next = next_phys_chunk(a, next);
    if (next_next && !hl_prev_inuse(next_next)) {
        unsorted_remove(a, next);
        csz += hl_chunk_size(next);
        next = next_next;
    }

    c->size_flags = csz | (c->size_flags & HL_PREV_INUSE);
    next->prev_size = csz;
    next->size_flags &= ~HL_PREV_INUSE;
    unsorted_push(a, c);
    return (a->last_error = HL_OK);
}

hl_status_t hl_audit(const hl_arena_t *a) {
    if (!a || !a->base) {
        return HL_ERR_BOUNDS;
    }
    uint8_t *p = a->base;
    uint8_t *end = a->base + a->capacity;
    while (p < end) {
        const hl_chunk_t *c = (const hl_chunk_t *)p;
        size_t sz = hl_chunk_size(c);
        if (sz < HL_MIN_CHUNK_SIZE || (sz & (HL_ALIGN - 1)) != 0 || p + sz > end) {
            return HL_ERR_CORRUPT_SIZE;
        }
        if (c == a->top) {
            if (p + sz != end) {
                return HL_ERR_CORRUPT_SIZE;
            }
            break;
        }
        p += sz;
    }

    for (int b = 0; b < HL_TCACHE_BINS; b++) {
        uintptr_t cur = a->tcache_heads[b];
        uint8_t seen = 0;
        while (cur != 0 && seen <= HL_TCACHE_MAX) {
            if ((cur & (HL_ALIGN - 1)) != 0) {
                return HL_ERR_UNALIGNED;
            }
            if (cur < (uintptr_t)(a->base + HL_HDR_SIZE) || cur >= (uintptr_t)end) {
                return HL_ERR_BOUNDS;
            }
            const hl_tcache_entry_t *e = (const hl_tcache_entry_t *)cur;
            cur = decode_fd(a, (uintptr_t)&e->next_mangled, e->next_mangled);
            seen++;
        }
        if (seen != a->tcache_counts[b]) {
            return HL_ERR_CORRUPT_SIZE;
        }
    }
    return HL_OK;
}

const char *hl_status_str(hl_status_t st) {
    switch (st) {
        case HL_OK:               return "OK";
        case HL_ERR_OOM:          return "out of arena memory";
        case HL_ERR_DOUBLE_FREE:  return "double free detected (tcache key / PREV_INUSE)";
        case HL_ERR_UNALIGNED:    return "malloc(): unaligned tcache/chunk address";
        case HL_ERR_CORRUPT_SIZE: return "corrupted size vs. prev_size metadata";
        case HL_ERR_BOUNDS:       return "pointer outside arena bounds";
        case HL_ERR_OVERFLOW:     return "calloc(): integer multiplication overflow";
        default:                  return "unknown allocator error";
    }
}
