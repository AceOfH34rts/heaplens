#define _GNU_SOURCE
#include "heaplens.h"

#include <limits.h>
#include <string.h>
#include <sys/mman.h>

/*
 * ptmalloc2-modeled arena.
 *
 * Every chunk carries a 16-byte boundary tag: prev_size and size_flags. The
 * low bits of size_flags hold PREV_INUSE and, for aligned allocations, a
 * synthetic-header marker. User pointers are always chunk + HL_HDR_SIZE.
 *
 * Free chunks live in exactly one of three places:
 *   - tcache  : per-size LIFO, Safe-Linked next pointer, double-free key
 *   - unsorted: doubly linked list, coalesced on free
 *   - top     : wilderness remainder
 * The spinlock keeps the whole arena consistent under concurrent callers.
 */

#define HL_MAX_WALK 4096

static bool request_to_chunk_size(size_t req, size_t *out) {
    if (req > SIZE_MAX - HL_HDR_SIZE - HL_ALIGN) {
        return false;
    }
    size_t needed = req + HL_HDR_SIZE;
    if (needed < HL_MIN_CHUNK_SIZE) {
        needed = HL_MIN_CHUNK_SIZE;
    }
    *out = (needed + (HL_ALIGN - 1)) & ~(HL_ALIGN - 1);
    return true;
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

static hl_free_node_t *node_of(hl_chunk_t *c) {
    return (hl_free_node_t *)((uint8_t *)c + HL_HDR_SIZE);
}

static const hl_free_node_t *node_of_const(const hl_chunk_t *c) {
    return (const hl_free_node_t *)((const uint8_t *)c + HL_HDR_SIZE);
}

static void unsorted_remove(hl_arena_t *a, hl_chunk_t *c) {
    hl_free_node_t *node = node_of(c);
    if (node->bk) {
        node_of(node->bk)->fd = node->fd;
    } else {
        a->unsorted_head = node->fd;
    }
    if (node->fd) {
        node_of(node->fd)->bk = node->bk;
    }
    node->fd = NULL;
    node->bk = NULL;
}

static void unsorted_push(hl_arena_t *a, hl_chunk_t *c) {
    hl_free_node_t *node = node_of(c);
    node->bk = NULL;
    node->fd = a->unsorted_head;
    if (a->unsorted_head) {
        node_of(a->unsorted_head)->bk = c;
    }
    a->unsorted_head = c;
}

static bool unsorted_contains(const hl_arena_t *a, const hl_chunk_t *needle) {
    const hl_chunk_t *cur = a->unsorted_head;
    int guard = 0;
    while (cur && guard++ < HL_MAX_WALK) {
        if (cur == needle) {
            return true;
        }
        cur = node_of_const(cur)->fd;
    }
    return false;
}

/* Return the tcache bin containing this user address, or -1. */
static int tcache_bin_of_user(const hl_arena_t *a, uintptr_t user_addr) {
    for (int b = 0; b < HL_TCACHE_BINS; b++) {
        uintptr_t cur = a->tcache_heads[b];
        int steps = 0;
        while (cur != 0 && steps <= HL_TCACHE_MAX) {
            if (cur == user_addr) {
                return b;
            }
            if ((cur & (HL_ALIGN - 1)) != 0 ||
                cur < (uintptr_t)(a->base + HL_HDR_SIZE) ||
                cur >= (uintptr_t)(a->base + a->capacity)) {
                return -1;
            }
            const hl_tcache_entry_t *e = (const hl_tcache_entry_t *)cur;
            cur = decode_fd(a, (uintptr_t)&e->next_mangled, e->next_mangled);
            steps++;
        }
    }
    return -1;
}

/*
 * Aligned allocations use a synthetic header placed immediately before the
 * returned pointer. HL_ALIGNED marks the header; prev_size stores the real
 * user pointer and size_flags stores the real chunk footprint. The real chunk
 * stays a normal boundary-tag chunk, so audit/coalescing never see the fake.
 */
static bool is_aligned_alloc(const void *user_ptr) {
    const hl_chunk_t *c = (const hl_chunk_t *)((const uint8_t *)user_ptr - HL_HDR_SIZE);
    return (c->size_flags & HL_ALIGNED) != 0;
}

static hl_status_t usable_size_in_locked(const hl_arena_t *a, const void *user_ptr,
                                         size_t *size_out) {
    if (!a || !a->base || !user_ptr || !size_out) {
        return HL_ERR_INVALID_ARG;
    }
    uintptr_t uaddr = (uintptr_t)user_ptr;
    if ((uaddr & (HL_ALIGN - 1)) != 0) {
        return HL_ERR_UNALIGNED;
    }
    if (uaddr < (uintptr_t)(a->base + HL_HDR_SIZE) ||
        uaddr >= (uintptr_t)(a->base + a->capacity)) {
        return HL_ERR_BOUNDS;
    }

    const hl_chunk_t *c = (const hl_chunk_t *)((const uint8_t *)user_ptr - HL_HDR_SIZE);
    uint64_t flags = c->size_flags;
    if (flags & HL_ALIGNED) {
        uintptr_t real_user = (uintptr_t)c->prev_size;
        size_t real_csz = (size_t)(flags & ~HL_FLAGS_MASK);
        if ((real_user & (HL_ALIGN - 1)) != 0 ||
            real_user < (uintptr_t)(a->base + HL_HDR_SIZE) ||
            real_user >= (uintptr_t)(a->base + a->capacity)) {
            return HL_ERR_BOUNDS;
        }
        if (real_csz < HL_MIN_CHUNK_SIZE || (real_csz & (HL_ALIGN - 1)) ||
            real_user + real_csz > (uintptr_t)(a->base + a->capacity)) {
            return HL_ERR_CORRUPT_SIZE;
        }
        size_t usable = real_csz - HL_HDR_SIZE;
        size_t offset = uaddr - real_user;
        if (offset >= usable) {
            return HL_ERR_BOUNDS;
        }
        *size_out = usable - offset;
        return HL_OK;
    }

    size_t csz = (size_t)(flags & ~HL_FLAGS_MASK);
    if (csz < HL_MIN_CHUNK_SIZE || (csz & (HL_ALIGN - 1)) ||
        (uint8_t *)c + csz > a->base + a->capacity) {
        return HL_ERR_CORRUPT_SIZE;
    }
    *size_out = csz - HL_HDR_SIZE;
    return HL_OK;
}

size_t hl_usable_size(const void *user_ptr) {
    if (!user_ptr) {
        return 0;
    }
    const hl_chunk_t *c = (const hl_chunk_t *)((const uint8_t *)user_ptr - HL_HDR_SIZE);
    uint64_t flags = c->size_flags;
    if (flags & HL_ALIGNED) {
        uintptr_t real_user = (uintptr_t)c->prev_size;
        size_t real_csz = (size_t)(flags & ~HL_FLAGS_MASK);
        if (real_csz < HL_MIN_CHUNK_SIZE || (real_csz & (HL_ALIGN - 1))) {
            return 0;
        }
        uintptr_t uaddr = (uintptr_t)user_ptr;
        if (uaddr < real_user) {
            return 0;
        }
        size_t usable = real_csz - HL_HDR_SIZE;
        size_t offset = uaddr - real_user;
        return (offset < usable) ? (usable - offset) : 0;
    }
    size_t csz = (size_t)(flags & ~HL_FLAGS_MASK);
    return (csz >= HL_MIN_CHUNK_SIZE) ? (csz - HL_HDR_SIZE) : 0;
}

hl_status_t hl_usable_size_in(const hl_arena_t *arena, const void *user_ptr,
                              size_t *size_out) {
    if (!arena) {
        return HL_ERR_INVALID_ARG;
    }
    hl_arena_t *a = (hl_arena_t *)arena;
    hl_arena_lock(a);
    hl_status_t st = usable_size_in_locked(arena, user_ptr, size_out);
    hl_arena_unlock(a);
    return st;
}

int hl_arena_init(hl_arena_t *arena, size_t capacity, bool safe_linking) {
    if (!arena || capacity < 256 || capacity > SIZE_MAX - 4095UL) {
        return -1;
    }
    size_t aligned_cap = (capacity + 4095UL) & ~4095UL;
    void *mem = mmap(NULL, aligned_cap, PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (mem == MAP_FAILED) {
        return -1;
    }

    memset(arena, 0, sizeof(*arena));
    atomic_flag_clear(&arena->lock);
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

bool hl_arena_owns(const hl_arena_t *arena, const void *ptr) {
    if (!arena || !arena->base || !ptr) {
        return false;
    }
    uintptr_t p = (uintptr_t)ptr;
    return p >= (uintptr_t)arena->base && p < (uintptr_t)(arena->base + arena->capacity);
}

/* Internal, lock-free workers. Public entry points take the arena spinlock. */
static void *malloc_locked(hl_arena_t *a, size_t req_size);
static void *calloc_locked(hl_arena_t *a, size_t nmemb, size_t size);
static void *aligned_alloc_locked(hl_arena_t *a, size_t alignment, size_t size);
static void *realloc_locked(hl_arena_t *a, void *user_ptr, size_t new_size);
static hl_status_t free_locked(hl_arena_t *a, void *user_ptr);
static hl_status_t audit_locked(const hl_arena_t *a);
static hl_status_t stats_locked(const hl_arena_t *a, hl_stats_t *out);

static void *malloc_locked(hl_arena_t *a, size_t req_size) {
    if (!a->base) {
        a->last_error = HL_ERR_INVALID_ARG;
        return NULL;
    }
    size_t nb = 0;
    if (!request_to_chunk_size(req_size, &nb) || nb > a->capacity) {
        a->last_error = HL_ERR_OOM;
        return NULL;
    }
    int tc_idx = size_to_tcache_idx(nb);

    /* 1. Per-size tcache bin, LIFO. */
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
        hl_chunk_t *c = (hl_chunk_t *)(entry_addr - HL_HDR_SIZE);
        if (hl_chunk_size(c) != nb || c == a->top) {
            a->last_error = HL_ERR_CORRUPT_SIZE;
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

    /* 2. Best-fit scan of the unsorted list, splitting on surplus. */
    hl_chunk_t *best = NULL;
    size_t best_sz = SIZE_MAX;
    for (hl_chunk_t *cur = a->unsorted_head; cur; cur = node_of(cur)->fd) {
        size_t csz = hl_chunk_size(cur);
        if (csz >= nb && csz < best_sz) {
            best = cur;
            best_sz = csz;
            if (csz == nb) {
                break;
            }
        }
    }
    if (best) {
        size_t csz = best_sz;
        unsorted_remove(a, best);
        if (csz - nb >= HL_MIN_CHUNK_SIZE) {
            size_t rem_sz = csz - nb;
            best->size_flags = nb | (best->size_flags & HL_PREV_INUSE);
            hl_chunk_t *rem = (hl_chunk_t *)((uint8_t *)best + nb);
            rem->prev_size = nb;
            rem->size_flags = rem_sz | HL_PREV_INUSE;
            hl_chunk_t *after = next_phys_chunk(a, rem);
            if (after) {
                after->prev_size = rem_sz;
                after->size_flags &= ~HL_PREV_INUSE;
            }
            unsorted_push(a, rem);
        } else {
            hl_chunk_t *after = next_phys_chunk(a, best);
            if (after) {
                after->size_flags |= HL_PREV_INUSE;
            }
        }
        a->last_error = HL_OK;
        return (uint8_t *)best + HL_HDR_SIZE;
    }

    /* 3. Carve from the wilderness. */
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

static void *calloc_locked(hl_arena_t *a, size_t nmemb, size_t size) {
    if (nmemb != 0 && size > SIZE_MAX / nmemb) {
        a->last_error = HL_ERR_OVERFLOW;
        return NULL;
    }
    size_t total = nmemb * size;
    void *p = malloc_locked(a, total);
    if (p) {
        memset(p, 0, total);
    }
    return p;
}

static void *aligned_alloc_locked(hl_arena_t *a, size_t alignment, size_t size) {
    if (alignment == 0 || (alignment & (alignment - 1)) != 0 ||
        alignment < HL_ALIGN) {
        a->last_error = HL_ERR_INVALID_ARG;
        return NULL;
    }
    if (alignment == HL_ALIGN) {
        return malloc_locked(a, size);
    }
    if (size > SIZE_MAX - alignment - 2 * HL_HDR_SIZE) {
        a->last_error = HL_ERR_OVERFLOW;
        return NULL;
    }

    size_t total = size + alignment + 2 * HL_HDR_SIZE;
    void *raw = malloc_locked(a, total);
    if (!raw) {
        return NULL;
    }

    hl_chunk_t *real_chunk = (hl_chunk_t *)((uint8_t *)raw - HL_HDR_SIZE);
    size_t real_csz = hl_chunk_size(real_chunk);
    uintptr_t base_user = (uintptr_t)raw;
    uintptr_t aligned = (base_user + 2 * HL_HDR_SIZE + alignment - 1) & ~(uintptr_t)(alignment - 1);
    if (aligned + size > base_user + (real_csz - HL_HDR_SIZE)) {
        /* Should be impossible given the reservation; fail cleanly. */
        free_locked(a, raw);
        a->last_error = HL_ERR_CORRUPT_SIZE;
        return NULL;
    }

    hl_chunk_t *fake = (hl_chunk_t *)(aligned - HL_HDR_SIZE);
    fake->prev_size = base_user;
    fake->size_flags = real_csz | HL_ALIGNED;
    a->last_error = HL_OK;
    return (void *)aligned;
}

static hl_status_t free_locked(hl_arena_t *a, void *user_ptr) {
    if (!a || !a->base) {
        return (a->last_error = HL_ERR_INVALID_ARG);
    }
    if (!user_ptr) {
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
    if (c->size_flags & HL_ALIGNED) {
        uintptr_t real_user = (uintptr_t)c->prev_size;
        size_t real_csz = (size_t)(c->size_flags & ~HL_FLAGS_MASK);
        if ((real_user & (HL_ALIGN - 1)) != 0 ||
            real_user < (uintptr_t)(a->base + HL_HDR_SIZE) ||
            real_user >= (uintptr_t)(a->base + a->capacity)) {
            return (a->last_error = HL_ERR_BOUNDS);
        }
        if (real_csz < HL_MIN_CHUNK_SIZE || (real_csz & (HL_ALIGN - 1)) ||
            real_user + real_csz > (uintptr_t)(a->base + a->capacity)) {
            return (a->last_error = HL_ERR_CORRUPT_SIZE);
        }
        hl_chunk_t *real_chunk = (hl_chunk_t *)((uint8_t *)real_user - HL_HDR_SIZE);
        if (hl_chunk_size(real_chunk) != real_csz) {
            return (a->last_error = HL_ERR_CORRUPT_SIZE);
        }
        c = real_chunk;
    }

    size_t csz = hl_chunk_size(c);
    if (csz < HL_MIN_CHUNK_SIZE || (csz & (HL_ALIGN - 1)) != 0 ||
        (uint8_t *)c + csz > a->base + a->capacity || c == a->top) {
        return (a->last_error = HL_ERR_CORRUPT_SIZE);
    }

    void *real_user = (uint8_t *)c + HL_HDR_SIZE;
    hl_tcache_entry_t *entry = (hl_tcache_entry_t *)real_user;
    if (entry->key == a->tcache_key_secret) {
        return (a->last_error = HL_ERR_DOUBLE_FREE);
    }

    /* Fast path: tcache keeps adjacent chunks tagged in-use. */
    int tc_idx = size_to_tcache_idx(csz);
    if (tc_idx >= 0 && a->tcache_counts[tc_idx] < HL_TCACHE_MAX) {
        entry->next_mangled =
            encode_fd(a, (uintptr_t)&entry->next_mangled, a->tcache_heads[tc_idx]);
        entry->key = a->tcache_key_secret;
        a->tcache_heads[tc_idx] = (uintptr_t)real_user;
        a->tcache_counts[tc_idx]++;
        return (a->last_error = HL_OK);
    }

    /* Slow path: unsorted list with backward/forward/top coalescing. */
    hl_chunk_t *next = next_phys_chunk(a, c);
    if (!next) {
        return (a->last_error = HL_ERR_CORRUPT_SIZE);
    }
    if (next != a->top && !hl_prev_inuse(next)) {
        /* next believed c was already free */
        return (a->last_error = HL_ERR_DOUBLE_FREE);
    }

    if (!hl_prev_inuse(c)) {
        size_t psize = (size_t)c->prev_size;
        if (psize < HL_MIN_CHUNK_SIZE || (psize & (HL_ALIGN - 1)) != 0) {
            return (a->last_error = HL_ERR_CORRUPT_SIZE);
        }
        hl_chunk_t *prev = (hl_chunk_t *)((uint8_t *)c - psize);
        if ((uint8_t *)prev < a->base || hl_chunk_size(prev) != psize ||
            !unsorted_contains(a, prev)) {
            return (a->last_error = HL_ERR_CORRUPT_SIZE);
        }
        unsorted_remove(a, prev);
        csz += psize;
        c = prev;
    }

    if (next == a->top) {
        size_t top_sz = hl_chunk_size(a->top);
        c->size_flags = (csz + top_sz) | (c->size_flags & HL_PREV_INUSE);
        a->top = c;
        return (a->last_error = HL_OK);
    }

    if (unsorted_contains(a, next)) {
        hl_chunk_t *after = next_phys_chunk(a, next);
        size_t next_sz = hl_chunk_size(next);
        unsorted_remove(a, next);
        csz += next_sz;
        next = after;
        if (!next) {
            return (a->last_error = HL_ERR_CORRUPT_SIZE);
        }
    }

    c->size_flags = csz | (c->size_flags & HL_PREV_INUSE);
    next->prev_size = csz;
    next->size_flags &= ~HL_PREV_INUSE;
    unsorted_push(a, c);
    return (a->last_error = HL_OK);
}

static void *realloc_locked(hl_arena_t *a, void *user_ptr, size_t new_size) {
    if (!user_ptr) {
        return malloc_locked(a, new_size);
    }
    if (new_size == 0) {
        free_locked(a, user_ptr);
        return NULL;
    }

    size_t old_usable = 0;
    hl_status_t st = usable_size_in_locked(a, user_ptr, &old_usable);
    if (st != HL_OK) {
        a->last_error = st;
        return NULL;
    }

    size_t nb = 0;
    if (!request_to_chunk_size(new_size, &nb)) {
        a->last_error = HL_ERR_OVERFLOW;
        return NULL;
    }

    if (!is_aligned_alloc(user_ptr)) {
        hl_chunk_t *c = (hl_chunk_t *)((uint8_t *)user_ptr - HL_HDR_SIZE);
        size_t csz = hl_chunk_size(c);

        /* Shrink in place, returning the surplus to the unsorted list. */
        if (nb <= csz) {
            if (csz - nb >= HL_MIN_CHUNK_SIZE) {
                size_t rem_sz = csz - nb;
                c->size_flags = nb | (c->size_flags & HL_PREV_INUSE);
                hl_chunk_t *rem = (hl_chunk_t *)((uint8_t *)c + nb);
                rem->prev_size = nb;
                rem->size_flags = rem_sz | HL_PREV_INUSE;
                hl_chunk_t *after = next_phys_chunk(a, rem);
                if (after) {
                    after->prev_size = rem_sz;
                    after->size_flags &= ~HL_PREV_INUSE;
                }
                unsorted_push(a, rem);
            }
            a->last_error = HL_OK;
            return user_ptr;
        }

        /* Grow in place when the next physical chunk is the wilderness. */
        hl_chunk_t *next = next_phys_chunk(a, c);
        if (next == a->top) {
            size_t top_sz = hl_chunk_size(next);
            if (csz + top_sz >= nb + HL_MIN_CHUNK_SIZE) {
                size_t new_top_sz = csz + top_sz - nb;
                c->size_flags = nb | (c->size_flags & HL_PREV_INUSE);
                hl_chunk_t *new_top = (hl_chunk_t *)((uint8_t *)c + nb);
                new_top->prev_size = nb;
                new_top->size_flags = new_top_sz | HL_PREV_INUSE;
                a->top = new_top;
                a->last_error = HL_OK;
                return user_ptr;
            }
        }
    }

    void *fresh = malloc_locked(a, new_size);
    if (!fresh) {
        return NULL;
    }
    size_t copy = (old_usable < new_size) ? old_usable : new_size;
    memcpy(fresh, user_ptr, copy);
    free_locked(a, user_ptr);
    return fresh;
}

void *hl_malloc(hl_arena_t *a, size_t req_size) {
    if (!a) {
        return NULL;
    }
    hl_arena_lock(a);
    void *p = malloc_locked(a, req_size);
    hl_arena_unlock(a);
    return p;
}

void *hl_calloc(hl_arena_t *a, size_t nmemb, size_t size) {
    if (!a) {
        return NULL;
    }
    hl_arena_lock(a);
    void *p = calloc_locked(a, nmemb, size);
    hl_arena_unlock(a);
    return p;
}

void *hl_realloc(hl_arena_t *a, void *user_ptr, size_t new_size) {
    if (!a) {
        return NULL;
    }
    hl_arena_lock(a);
    void *p = realloc_locked(a, user_ptr, new_size);
    hl_arena_unlock(a);
    return p;
}

void *hl_reallocarray(hl_arena_t *a, void *user_ptr, size_t nmemb, size_t size) {
    if (!a) {
        return NULL;
    }
    if (nmemb != 0 && size > SIZE_MAX / nmemb) {
        hl_arena_lock(a);
        a->last_error = HL_ERR_OVERFLOW;
        hl_arena_unlock(a);
        return NULL;
    }
    return hl_realloc(a, user_ptr, nmemb * size);
}

void *hl_aligned_alloc(hl_arena_t *a, size_t alignment, size_t size) {
    if (!a) {
        return NULL;
    }
    hl_arena_lock(a);
    void *p = aligned_alloc_locked(a, alignment, size);
    hl_arena_unlock(a);
    return p;
}

hl_status_t hl_free(hl_arena_t *a, void *user_ptr) {
    if (!a) {
        return HL_ERR_INVALID_ARG;
    }
    hl_arena_lock(a);
    hl_status_t st = free_locked(a, user_ptr);
    hl_arena_unlock(a);
    return st;
}

static hl_status_t audit_locked(const hl_arena_t *a) {
    if (!a->base) {
        return HL_ERR_BOUNDS;
    }
    uint8_t *p = a->base;
    uint8_t *end = a->base + a->capacity;
    bool saw_top = false;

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
            saw_top = true;
            break;
        }
        const hl_chunk_t *next = (const hl_chunk_t *)(p + sz);
        if (next >= (const hl_chunk_t *)end) {
            return HL_ERR_CORRUPT_SIZE;
        }
        if (!hl_prev_inuse(next) && next->prev_size != sz) {
            return HL_ERR_CORRUPT_SIZE;
        }
        p += sz;
    }
    if (!saw_top) {
        return HL_ERR_CORRUPT_SIZE;
    }

    for (int b = 0; b < HL_TCACHE_BINS; b++) {
        uintptr_t cur = a->tcache_heads[b];
        int seen = 0;
        while (cur != 0) {
            if (seen >= HL_TCACHE_MAX) {
                return HL_ERR_CORRUPT_SIZE;
            }
            if ((cur & (HL_ALIGN - 1)) != 0) {
                return HL_ERR_UNALIGNED;
            }
            if (cur < (uintptr_t)(a->base + HL_HDR_SIZE) || cur >= (uintptr_t)end) {
                return HL_ERR_BOUNDS;
            }
            const hl_chunk_t *chunk = (const hl_chunk_t *)(cur - HL_HDR_SIZE);
            size_t csz = hl_chunk_size(chunk);
            if (size_to_tcache_idx(csz) != b || chunk == a->top) {
                return HL_ERR_CORRUPT_SIZE;
            }
            const hl_tcache_entry_t *e = (const hl_tcache_entry_t *)cur;
            if (e->key != a->tcache_key_secret) {
                return HL_ERR_CORRUPT_SIZE;
            }
            cur = decode_fd(a, (uintptr_t)&e->next_mangled, e->next_mangled);
            seen++;
        }
        if (seen != a->tcache_counts[b]) {
            return HL_ERR_CORRUPT_SIZE;
        }
    }

    const hl_chunk_t *prev = NULL;
    const hl_chunk_t *cur = a->unsorted_head;
    int guard = 0;
    while (cur) {
        if (guard++ >= HL_MAX_WALK) {
            return HL_ERR_CORRUPT_SIZE;
        }
        if ((uintptr_t)cur < (uintptr_t)(a->base + HL_HDR_SIZE) ||
            (uintptr_t)cur >= (uintptr_t)end ||
            ((uintptr_t)cur & (HL_ALIGN - 1)) != 0) {
            return HL_ERR_BOUNDS;
        }
        size_t csz = hl_chunk_size(cur);
        if (csz < HL_MIN_CHUNK_SIZE || (csz & (HL_ALIGN - 1)) != 0 ||
            (const uint8_t *)cur + csz > end || cur == a->top) {
            return HL_ERR_CORRUPT_SIZE;
        }
        const hl_free_node_t *node = node_of_const(cur);
        if (node->bk != prev) {
            return HL_ERR_CORRUPT_SIZE;
        }
        prev = cur;
        cur = node->fd;
    }
    return HL_OK;
}

static hl_status_t stats_locked(const hl_arena_t *a, hl_stats_t *out) {
    if (!a->base || !out) {
        return HL_ERR_INVALID_ARG;
    }
    memset(out, 0, sizeof(*out));
    out->capacity = a->capacity;

    const uint8_t *p = a->base;
    const uint8_t *end = a->base + a->capacity;
    while (p < end) {
        const hl_chunk_t *c = (const hl_chunk_t *)p;
        size_t sz = hl_chunk_size(c);
        if (sz < HL_MIN_CHUNK_SIZE || p + sz > end) {
            return HL_ERR_CORRUPT_SIZE;
        }
        out->chunk_count++;
        if (c == a->top) {
            out->top_bytes = sz;
            out->free_bytes += sz;
            break;
        }
        uintptr_t uaddr = (uintptr_t)(p + HL_HDR_SIZE);
        if (tcache_bin_of_user(a, uaddr) >= 0) {
            out->tcache_chunks++;
            out->tcache_bytes += sz;
            out->free_bytes += sz;
        } else {
            const hl_chunk_t *next = (const hl_chunk_t *)(p + sz);
            if (next < (const hl_chunk_t *)end && !hl_prev_inuse(next)) {
                out->unsorted_chunks++;
                out->unsorted_bytes += sz;
                out->free_bytes += sz;
                if (sz > out->largest_free_bytes) {
                    out->largest_free_bytes = sz;
                }
            } else {
                out->allocated_chunks++;
                out->allocated_bytes += sz;
            }
        }
        p += sz;
    }

    out->free_chunks = out->tcache_chunks + out->unsorted_chunks + 1;
    if (out->top_bytes > out->largest_free_bytes) {
        out->largest_free_bytes = out->top_bytes;
    }
    for (int b = 0; b < HL_TCACHE_BINS; b++) {
        if (a->tcache_counts[b] > 0) {
            size_t bsz = HL_MIN_CHUNK_SIZE + (size_t)b * HL_ALIGN;
            if (bsz > out->largest_free_bytes) {
                out->largest_free_bytes = bsz;
            }
        }
    }
    if (out->free_bytes > 0) {
        size_t frag = out->free_bytes - out->largest_free_bytes;
        out->fragmentation_pct = (unsigned)((frag * 100U) / out->free_bytes);
    }
    out->tcache_occupancy_pct =
        (unsigned)((out->tcache_chunks * 100U) / (HL_TCACHE_BINS * HL_TCACHE_MAX));
    out->audit = audit_locked(a);
    return HL_OK;
}

hl_status_t hl_audit(const hl_arena_t *arena) {
    if (!arena) {
        return HL_ERR_INVALID_ARG;
    }
    hl_arena_t *a = (hl_arena_t *)arena;
    hl_arena_lock(a);
    hl_status_t st = audit_locked(arena);
    hl_arena_unlock(a);
    return st;
}

hl_status_t hl_stats(const hl_arena_t *arena, hl_stats_t *out) {
    if (!arena || !out) {
        return HL_ERR_INVALID_ARG;
    }
    hl_arena_t *a = (hl_arena_t *)arena;
    hl_arena_lock(a);
    hl_status_t st = stats_locked(arena, out);
    hl_arena_unlock(a);
    return st;
}

const char *hl_status_str(hl_status_t st) {
    switch (st) {
        case HL_OK:               return "OK";
        case HL_ERR_OOM:          return "out of arena memory";
        case HL_ERR_DOUBLE_FREE:  return "double free detected (tcache key / PREV_INUSE)";
        case HL_ERR_UNALIGNED:    return "malloc(): unaligned tcache/chunk address";
        case HL_ERR_CORRUPT_SIZE: return "corrupted size vs. prev_size metadata";
        case HL_ERR_BOUNDS:       return "pointer outside arena bounds";
        case HL_ERR_OVERFLOW:     return "integer multiplication/offset overflow";
        case HL_ERR_INVALID_ARG:  return "invalid argument";
        default:                  return "unknown allocator error";
    }
}
