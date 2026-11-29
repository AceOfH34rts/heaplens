#include "heaplens.h"

#include <assert.h>
#include <limits.h>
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

static void test_calloc_and_realloc(void) {
    hl_arena_t a;
    assert(hl_arena_init(&a, 8192, true) == 0);

    /* Overflow check in calloc */
    assert(hl_calloc(&a, SIZE_MAX / 2, 4) == NULL);
    assert(a.last_error == HL_ERR_OVERFLOW);

    uint8_t *buf = hl_calloc(&a, 8, 4);
    assert(buf != NULL);
    for (size_t i = 0; i < 32; i++) {
        assert(buf[i] == 0);
        buf[i] = (uint8_t)(i + 1);
    }

    uint8_t *grown = hl_realloc(&a, buf, 128);
    assert(grown != NULL);
    for (size_t i = 0; i < 32; i++) {
        assert(grown[i] == (uint8_t)(i + 1));
    }
    assert(hl_free(&a, grown) == HL_OK);
    assert(hl_audit(&a) == HL_OK);

    hl_arena_destroy(&a);
    printf("[PASS] hl_calloc overflow guard & hl_realloc payload preservation\n");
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

static void test_randomized_fuzz_invariants(void) {
    hl_arena_t a;
    assert(hl_arena_init(&a, 65536, true) == 0);

    void *live[64] = {0};
    uint32_t seed = 0x1337c0deU;

    for (int step = 0; step < 500; step++) {
        seed = seed * 1664525U + 1013904223U;
        unsigned int slot = (seed >> 16) % 64U;
        size_t req = ((seed >> 8) % 240U) + 1U;

        if (live[slot] == NULL) {
            live[slot] = hl_malloc(&a, req);
            if (live[slot]) {
                memset(live[slot], 0x41, req);
            }
        } else {
            assert(hl_free(&a, live[slot]) == HL_OK);
            live[slot] = NULL;
        }
        assert(hl_audit(&a) == HL_OK);
    }

    for (int i = 0; i < 64; i++) {
        if (live[i]) {
            assert(hl_free(&a, live[i]) == HL_OK);
        }
    }
    assert(hl_audit(&a) == HL_OK);
    hl_arena_destroy(&a);
    printf("[PASS] 500-iteration randomized alloc/free stress & arena audit\n");
}

int main(void) {
    test_alignment_and_tcache_lifo();
    test_calloc_and_realloc();
    test_safe_linking_and_double_free();
    test_randomized_fuzz_invariants();
    return 0;
}
