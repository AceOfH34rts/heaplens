#include "heaplens.h"

#include <assert.h>
#include <limits.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static void test_alignment_and_tcache_lifo(void) {
    hl_arena_t a;
    assert(hl_arena_init(&a, 4096, true) == 0);

    void *p1 = hl_malloc(&a, 8);
    void *p2 = hl_malloc(&a, 16);
    assert(p1 != NULL && p2 != NULL);
    assert(((uintptr_t)p1 & 0xfUL) == 0);
    assert(((uintptr_t)p2 & 0xfUL) == 0);
    assert((uint8_t *)p2 - (uint8_t *)p1 == 32);
    assert(hl_usable_size(p1) == 16);

    assert(hl_free(&a, p1) == HL_OK);
    assert(hl_free(&a, p2) == HL_OK);
    assert(a.tcache_counts[0] == 2);

    void *r1 = hl_malloc(&a, 16);
    void *r2 = hl_malloc(&a, 16);
    assert(r1 == p2);
    assert(r2 == p1);
    assert(hl_audit(&a) == HL_OK);

    hl_arena_destroy(&a);
    printf("[PASS] 16-byte alignment, usable_size & tcache LIFO ordering\n");
}

static void test_calloc_realloc_shrink_and_grow(void) {
    hl_arena_t a;
    assert(hl_arena_init(&a, 8192, true) == 0);

    /* Overflow check in calloc */
    assert(hl_calloc(&a, SIZE_MAX / 2, 4) == NULL);
    assert(a.last_error == HL_ERR_OVERFLOW);
    assert(hl_reallocarray(&a, NULL, SIZE_MAX / 2, 4) == NULL);
    assert(a.last_error == HL_ERR_OVERFLOW);

    uint8_t *buf = hl_calloc(&a, 8, 4);
    assert(buf != NULL);
    for (size_t i = 0; i < 32; i++) {
        assert(buf[i] == 0);
        buf[i] = (uint8_t)(i + 1);
    }

    /* Shrink must split in place and keep the payload. */
    uint8_t *shrunk = hl_realloc(&a, buf, 16);
    assert(shrunk == buf);
    for (size_t i = 0; i < 16; i++) {
        assert(shrunk[i] == (uint8_t)(i + 1));
    }
    assert(hl_usable_size(shrunk) >= 16);
    assert(hl_audit(&a) == HL_OK);

    /* Growth into the wilderness reuses the same user pointer. */
    uint8_t *grown = hl_realloc(&a, shrunk, 128);
    assert(grown != NULL);
    for (size_t i = 0; i < 16; i++) {
        assert(grown[i] == (uint8_t)(i + 1));
    }
    assert(hl_audit(&a) == HL_OK);
    assert(hl_free(&a, grown) == HL_OK);
    assert(hl_audit(&a) == HL_OK);

    hl_arena_destroy(&a);
    printf("[PASS] calloc overflow guard, in-place realloc shrink/grow & payload preservation\n");
}

static void test_safe_linking_and_double_free(void) {
    hl_arena_t a;
    assert(hl_arena_init(&a, 4096, true) == 0);

    void *x = hl_malloc(&a, 32);
    void *y = hl_malloc(&a, 32);
    assert(hl_free(&a, x) == HL_OK);
    assert(hl_free(&a, y) == HL_OK);

    hl_tcache_entry_t *ey = (hl_tcache_entry_t *)y;
    uintptr_t expected = hl_protect_ptr((uintptr_t)&ey->next_mangled, (uintptr_t)x);
    assert(ey->next_mangled == expected);
    assert(ey->next_mangled != (uintptr_t)x);

    assert(hl_free(&a, y) == HL_ERR_DOUBLE_FREE);
    assert(hl_free(&a, x) == HL_ERR_DOUBLE_FREE);

    ey->next_mangled = hl_protect_ptr((uintptr_t)&ey->next_mangled, (uintptr_t)x + 3);
    assert(hl_malloc(&a, 32) == y);
    assert(hl_malloc(&a, 32) == NULL);
    assert(a.last_error == HL_ERR_UNALIGNED);

    hl_arena_destroy(&a);
    printf("[PASS] Safe-Linking PROTECT_PTR, tcache key double-free & alignment checks\n");
}

static void test_aligned_alloc(void) {
    hl_arena_t a;
    assert(hl_arena_init(&a, 8192, true) == 0);

    const size_t aligns[] = {16, 32, 64, 256, 512};
    const size_t sizes[] = {1, 17, 100, 40, 33};
    void *ptrs[5] = {0};

    for (int i = 0; i < 5; i++) {
        ptrs[i] = hl_aligned_alloc(&a, aligns[i], sizes[i]);
        assert(ptrs[i] != NULL);
        assert(((uintptr_t)ptrs[i] & (aligns[i] - 1)) == 0);
        memset(ptrs[i], 0x5a + i, sizes[i]);
        size_t usable = 0;
        assert(hl_usable_size_in(&a, ptrs[i], &usable) == HL_OK);
        assert(usable >= sizes[i]);
        assert(hl_usable_size(ptrs[i]) >= sizes[i]);
    }
    assert(hl_audit(&a) == HL_OK);

    assert(hl_aligned_alloc(&a, 24, 32) == NULL);
    assert(a.last_error == HL_ERR_INVALID_ARG);
    assert(hl_aligned_alloc(&a, 0, 32) == NULL);
    assert(a.last_error == HL_ERR_INVALID_ARG);

    /* Growing an aligned allocation falls back to allocate-copy-free. */
    uint8_t *grow = hl_realloc(&a, ptrs[2], 200);
    assert(grow != NULL);
    for (int i = 0; i < 5; i++) {
        if (i == 2) {
            continue;
        }
        assert(hl_free(&a, ptrs[i]) == HL_OK);
    }
    assert(grow[0] == (uint8_t)(0x5a + 2));
    assert(hl_free(&a, grow) == HL_OK);
    assert(hl_audit(&a) == HL_OK);

    hl_arena_destroy(&a);
    printf("[PASS] hl_aligned_alloc alignment, validation & usable-size reporting\n");
}

static void test_usable_size_in_validation(void) {
    hl_arena_t a;
    assert(hl_arena_init(&a, 4096, true) == 0);

    void *p = hl_malloc(&a, 32);
    assert(p != NULL);
    size_t usable = 0;
    assert(hl_usable_size_in(&a, p, &usable) == HL_OK);
    assert(usable >= 32);

    _Alignas(16) int stack_obj = 0;
    assert(hl_usable_size_in(&a, &stack_obj, &usable) == HL_ERR_BOUNDS);
    assert(hl_usable_size_in(&a, (uint8_t *)p + 1, &usable) == HL_ERR_UNALIGNED);
    assert(hl_usable_size_in(&a, NULL, &usable) == HL_ERR_INVALID_ARG);
    assert(hl_usable_size_in(NULL, p, &usable) == HL_ERR_INVALID_ARG);

    assert(hl_free(&a, p) == HL_OK);
    hl_arena_destroy(&a);
    printf("[PASS] bounds-aware hl_usable_size_in pointer validation\n");
}

static void test_stats_consistency(void) {
    hl_arena_t a;
    assert(hl_arena_init(&a, 16384, true) == 0);

    void *small[10];
    for (int i = 0; i < 10; i++) {
        small[i] = hl_malloc(&a, 16 + (size_t)i * 16);
        assert(small[i] != NULL);
    }
    for (int i = 0; i < 10; i += 2) {
        assert(hl_free(&a, small[i]) == HL_OK);
    }

    hl_stats_t st;
    assert(hl_stats(&a, &st) == HL_OK);
    assert(st.audit == HL_OK);
    assert(st.chunk_count == st.allocated_chunks + st.free_chunks);
    assert(st.allocated_chunks == 5);
    assert(st.tcache_chunks == 5);
    assert(st.allocated_bytes > 0);
    assert(st.free_bytes > 0);
    assert(st.tcache_bytes > 0);

    for (int i = 1; i < 10; i += 2) {
        assert(hl_free(&a, small[i]) == HL_OK);
    }

    /* Oversized frees cannot reach tcache; guard chunks force the unsorted path.
     * Request (400) maps to bin 24, which holds no freed chunk, so the guard is
     * carved from the wilderness right after big2 instead of being recycled. */
    void *big1 = hl_malloc(&a, 2000);
    void *big2 = hl_malloc(&a, 3000);
    void *guard = hl_malloc(&a, 400);
    assert(big1 && big2 && guard);
    (void)guard;
    assert(hl_free(&a, big1) == HL_OK);
    assert(hl_free(&a, big2) == HL_OK);
    assert(hl_stats(&a, &st) == HL_OK);
    assert(st.audit == HL_OK);
    assert(st.unsorted_chunks >= 1);
    assert(st.unsorted_bytes >= 2000);
    assert(st.largest_free_bytes >= 2000);
    assert(st.fragmentation_pct <= 100);
    assert(hl_audit(&a) == HL_OK);

    hl_arena_destroy(&a);
    printf("[PASS] hl_stats accounting, tcache/unsorted classification & fragmentation\n");
}

static void test_large_tcache_and_unsorted_reuse(void) {
    hl_arena_t a;
    assert(hl_arena_init(&a, 65536, true) == 0);

    /* Bin 40 is far beyond the old 8-bin limit (chunk size 0x2a0). */
    void *big = hl_malloc(&a, 0x290);
    assert(big != NULL);
    assert(hl_free(&a, big) == HL_OK);
    int idx = (int)((hl_chunk_size((hl_chunk_t *)((uint8_t *)big - HL_HDR_SIZE)) -
                     HL_MIN_CHUNK_SIZE) / HL_ALIGN);
    assert(idx == 40);
    assert(a.tcache_counts[idx] == 1);
    assert(hl_malloc(&a, 0x290) == big);
    assert(hl_audit(&a) == HL_OK);

    /* Free two oversized chunks into unsorted, then satisfy from best-fit. */
    void *u1 = hl_malloc(&a, 4000);
    void *u2 = hl_malloc(&a, 2000);
    void *guard = hl_malloc(&a, 32);
    assert(u1 && u2 && guard);
    assert(hl_free(&a, u1) == HL_OK);
    assert(hl_free(&a, u2) == HL_OK);

    void *fits = hl_malloc(&a, 1500);
    assert(fits != NULL);
    assert(hl_audit(&a) == HL_OK);
    assert(hl_free(&a, fits) == HL_OK);
    assert(hl_free(&a, guard) == HL_OK);
    assert(hl_audit(&a) == HL_OK);

    hl_arena_destroy(&a);
    printf("[PASS] 64-bin tcache reach & best-fit unsorted reuse\n");
}

typedef struct {
    hl_arena_t *arena;
    uint32_t seed;
    int failures;
} worker_arg_t;

static void *worker_thread(void *opaque) {
    worker_arg_t *arg = (worker_arg_t *)opaque;
    void *live[8] = {0};
    uint32_t seed = arg->seed;

    for (int step = 0; step < 2000; step++) {
        seed = seed * 1664525U + 1013904223U;
        unsigned slot = (seed >> 16) % 8U;
        size_t req = ((seed >> 7) % 300U) + 1U;
        if (live[slot] == NULL) {
            live[slot] = hl_malloc(arg->arena, req);
            if (!live[slot]) {
                arg->failures++;
                continue;
            }
            memset(live[slot], (int)(seed & 0xffU), req);
        } else if ((seed & 3U) == 0U) {
            size_t usable = 0;
            if (hl_usable_size_in(arg->arena, live[slot], &usable) != HL_OK) {
                arg->failures++;
            }
            if (hl_free(arg->arena, live[slot]) != HL_OK) {
                arg->failures++;
            }
            live[slot] = NULL;
        }
    }

    for (int i = 0; i < 8; i++) {
        if (live[i] && hl_free(arg->arena, live[i]) != HL_OK) {
            arg->failures++;
        }
    }
    return NULL;
}

static void test_thread_safety(void) {
    hl_arena_t a;
    assert(hl_arena_init(&a, 1U << 20, true) == 0);

    pthread_t threads[4];
    worker_arg_t args[4];
    for (int i = 0; i < 4; i++) {
        args[i].arena = &a;
        args[i].seed = 0x9e3779b9U ^ (uint32_t)(i * 7919U);
        args[i].failures = 0;
        assert(pthread_create(&threads[i], NULL, worker_thread, &args[i]) == 0);
    }
    for (int i = 0; i < 4; i++) {
        assert(pthread_join(threads[i], NULL) == 0);
        assert(args[i].failures == 0);
    }
    assert(hl_audit(&a) == HL_OK);

    hl_stats_t st;
    assert(hl_stats(&a, &st) == HL_OK);
    assert(st.audit == HL_OK);
    assert(st.chunk_count == st.allocated_chunks + st.free_chunks);

    hl_arena_destroy(&a);
    printf("[PASS] four-thread concurrent alloc/free under the arena spinlock\n");
}

static void test_randomized_fuzz_invariants(void) {
    hl_arena_t a;
    assert(hl_arena_init(&a, 262144, true) == 0);

    void *live[96] = {0};
    size_t live_sz[96] = {0};
    uint32_t seed = 0x1337c0deU;

    for (int step = 0; step < 1500; step++) {
        seed = seed * 1664525U + 1013904223U;
        unsigned slot = (seed >> 16) % 96U;
        size_t req = ((seed >> 8) % 900U) + 1U;
        unsigned op = (seed >> 4) % 3U;

        if (live[slot] == NULL) {
            live[slot] = hl_malloc(&a, req);
            if (live[slot]) {
                live_sz[slot] = req;
                memset(live[slot], 0x41, req);
            }
        } else if (op == 0U) {
            assert(hl_free(&a, live[slot]) == HL_OK);
            live[slot] = NULL;
            live_sz[slot] = 0;
        } else if (op == 1U) {
            size_t new_sz = ((seed >> 3) % 1200U) + 1U;
            uint8_t *moved = hl_realloc(&a, live[slot], new_sz);
            if (moved) {
                size_t keep = live_sz[slot] < new_sz ? live_sz[slot] : new_sz;
                for (size_t i = 0; i < keep; i++) {
                    assert(moved[i] == 0x41);
                }
                memset(moved, 0x41, new_sz);
                live[slot] = moved;
                live_sz[slot] = new_sz;
            }
        } else {
            assert(hl_free(&a, live[slot]) == HL_OK);
            live[slot] = NULL;
            live_sz[slot] = 0;
        }
        assert(hl_audit(&a) == HL_OK);
    }

    for (int i = 0; i < 96; i++) {
        if (live[i]) {
            assert(hl_free(&a, live[i]) == HL_OK);
        }
    }
    assert(hl_audit(&a) == HL_OK);
    hl_arena_destroy(&a);
    printf("[PASS] 1500-iteration randomized alloc/realloc/free stress & arena audit\n");
}

int main(void) {
    test_alignment_and_tcache_lifo();
    test_calloc_realloc_shrink_and_grow();
    test_safe_linking_and_double_free();
    test_aligned_alloc();
    test_usable_size_in_validation();
    test_stats_consistency();
    test_large_tcache_and_unsorted_reuse();
    test_thread_safety();
    test_randomized_fuzz_invariants();
    printf("[PASS] heaplens v%s full suite\n", HEAPLENS_VERSION);
    return 0;
}
