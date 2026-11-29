# `heaplens` Allocator Internals

## 1. Chunk Geometry & Boundary Tags

Every allocation in a `heaplens` arena carries a 16-byte header (`prev_size` and `size_flags`) rounded to a 16-byte boundary (`HL_ALIGN = 16`, minimum chunk size `0x20`). Because chunk sizes are multiples of 16, the lowest 3 bits of `size_flags` store allocator metadata (`HL_PREV_INUSE = 0x1`).

## 2. Per-Size `tcache` & Safe-Linking (`PROTECT_PTR`)

Bins `tcache[0..7]` cover chunk sizes `0x20` through `0x90` (`7` entries maximum per bin). Chunks residing in `tcache` retain `PREV_INUSE = 1` on their physical successor to inhibit eager coalescing.

When `safe_linking` is active (default, modeling `glibc >= 2.32`), forward pointers stored at `&entry->next_mangled` are masked with ASLR page-aligned address entropy:

$$\text{PROTECT\_PTR}(\text{pos}, \text{ptr}) = (\text{pos} \gg 12) \oplus \text{ptr}$$

On allocation, `hl_malloc()` decodes `next_mangled` and enforces 16-byte pointer alignment (`HL_ERR_UNALIGNED`) plus arena bounds validation before updating `tcache_heads[idx]`.

## 3. Double-Free Detection & Coalescing

- **`tcache` Key Guard:** Freeing a chunk into `tcache` stamps `entry->key = arena->tcache_key_secret`; `hl_malloc()` zeroes `entry->key` before returning the buffer. Any repeat `hl_free()` on an active `tcache` chunk aborts with `HL_ERR_DOUBLE_FREE`.
- **Unsorted Consolidation:** Once a `tcache` bin reaches `7` chunks (or when chunk size exceeds `0x90`), `hl_free()` consolidates physically adjacent free neighbors backward (`!PREV_INUSE(c)`), forward (`!PREV_INUSE(next_next)`), or directly into the wilderness `top` chunk.
