#include "heaplens.h"

#include <assert.h>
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

    assert(hl_free(&a, p1) == HL_OK);
    assert(hl_free(&a, p2) == HL_OK);
    assert(a.tcache_counts[0] == 2);

    /* LIFO order: next malloc(16) returns p2, then p1 */
    void *r1 = hl_malloc(&a, 16);
    void *r2 = hl_malloc(&a, 16);
    assert(r1 == p2);
    assert(r2 == p1);
    assert(hl_audit(&a) == HL_OK);

    hl_arena_destroy(&a);
    printf("[PASS] 16-byte alignment & tcache LIFO ordering\n");
}

static void test_safe_linking_and_double_free(void) {
    hl_arena_t a;
    assert(hl_arena_init(&a, 4096, true) == 0);

    void *x = hl_malloc(&a, 32);
    void *y = hl_malloc(&a, 32);
    assert(hl_free(&a, x) == HL_OK);
    assert(hl_free(&a, y) == HL_OK);

    /* Verify stored fd in y is mangled via (pos >> 12) ^ x */
    hl_tcache_entry_t *ey = (hl_tcache_entry_t *)y;
    uintptr_t expected = hl_protect_ptr((uintptr_t)&ey->next_mangled, (uintptr_t)x);
    assert(ey->next_mangled == expected);
    assert(ey->next_mangled != (uintptr_t)x);

    /* Verify tcache_entry->key catches immediate and delayed double-free */
    assert(hl_free(&a, y) == HL_ERR_DOUBLE_FREE);
    assert(hl_free(&a, x) == HL_ERR_DOUBLE_FREE);

    /* Verify unaligned pointer corruption is caught on pop */
    ey->next_mangled = hl_protect_ptr((uintptr_t)&ey->next_mangled, (uintptr_t)x + 3);
    assert(hl_malloc(&a, 32) == y);
    assert(hl_malloc(&a, 32) == NULL);
    assert(a.last_error == HL_ERR_UNALIGNED);

    hl_arena_destroy(&a);
    printf("[PASS] Safe-Linking PROTECT_PTR, tcache key double-free & alignment checks\n");
}

static void test_tcache_spill_and_coalescing(void) {
    hl_arena_t a;
    assert(hl_arena_init(&a, 8192, true) == 0);

    void *ptrs[9];
    for (int i = 0; i < 9; i++) {
        ptrs[i] = hl_malloc(&a, 16);
        assert(ptrs[i] != NULL);
    }
    void *guard = hl_malloc(&a, 16);
    assert(guard != NULL);

    /* Fill tcache[0] (7 slots), then free ptrs[7] and ptrs[8] -> coalesce in unsorted bin */
    for (int i = 0; i < 9; i++) {
        assert(hl_free(&a, ptrs[i]) == HL_OK);
    }
    assert(a.tcache_counts[0] == 7);
    assert(a.unsorted_head != NULL);
    assert(hl_chunk_size(a.unsorted_head) == 64);
    assert(hl_audit(&a) == HL_OK);

    hl_arena_destroy(&a);
    printf("[PASS] 7-slot tcache saturation, unsorted spill & chunk coalescing\n");
}

int main(void) {
    test_alignment_and_tcache_lifo();
    test_safe_linking_and_double_free();
    test_tcache_spill_and_coalescing();
    return 0;
}
