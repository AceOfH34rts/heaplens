# `heaplens` Allocator Internals

## 1. Chunk Geometry & Boundary Tags

Every allocation in a `heaplens` arena carries a 16-byte header (`prev_size` and `size_flags`) rounded to a 16-byte boundary (`HL_ALIGN = 16`, minimum chunk size `0x20`). Because chunk sizes are multiples of 16, the lowest 3 bits of `size_flags` store allocator metadata:

- `HL_PREV_INUSE = 0x1` — the physically preceding chunk is allocated.
- `HL_ALIGNED    = 0x2` — this header is synthetic; the pointer came from `hl_aligned_alloc`.

User pointers are always `chunk + HL_HDR_SIZE` (`0x10`). The arena is one `mmap` region ending in the wilderness `top` chunk, which absorbs the remaining capacity.

## 2. Per-Size `tcache` & Safe-Linking (`PROTECT_PTR`)

`hl_tcache_t` holds `HL_TCACHE_BINS = 64` bins of `HL_TCACHE_MAX = 7` entries each, mirroring `glibc`'s default `tcache`. Bin `i` covers chunk size `0x20 + i * 0x10`, so the reachable range is `0x20`–`0x410`. Chunks in `tcache` retain `PREV_INUSE = 1` on their physical successor to inhibit eager coalescing.

When `safe_linking` is active (default, modeling `glibc >= 2.32`), forward pointers stored at `&entry->next_mangled` are masked with ASLR page-aligned address entropy:

$$\text{PROTECT\_PTR}(\text{pos}, \text{ptr}) = (\text{pos} \gg 12) \oplus \text{ptr}$$

On allocation, `malloc_locked()` decodes `next_mangled` and enforces 16-byte pointer alignment (`HL_ERR_UNALIGNED`) plus arena bounds and size checks (`HL_ERR_BOUNDS`, `HL_ERR_CORRUPT_SIZE`) before updating `tcache_heads[idx]`.

## 3. Double-Free Detection & Coalescing

- **`tcache` Key Guard:** Freeing a chunk into `tcache` stamps `entry->key = arena->tcache_key_secret`; `malloc_locked()` zeroes `entry->key` before returning the buffer. A repeat `hl_free()` on an active `tcache` chunk is rejected with `HL_ERR_DOUBLE_FREE`.
- **Unsorted Consolidation:** Once a `tcache` bin reaches `7` chunks, or when the chunk size exceeds `0x410`, `free_locked()` routes the chunk to the unsorted list and consolidates physically adjacent free neighbors backward (`!PREV_INUSE(c)`), forward (the next chunk is present in the unsorted list), or directly into the wilderness `top` chunk. Backward consolidation validates `prev_size`, chunk size, and unsorted-list membership before unlinking.

Allocation is best-fit over the unsorted list with splitting when the surplus is at least `HL_MIN_CHUNK_SIZE`; otherwise the chunk is consumed whole. When no free chunk fits, the request is carved from `top`.

## 4. In-Place `realloc`

`realloc_locked()` avoids copying whenever the new size fits the existing chunk footprint:

- **Shrink:** if `new_chunk <= old_chunk` and the surplus is at least `HL_MIN_CHUNK_SIZE`, the chunk is split in place and the remainder pushed to the unsorted list. The returned pointer is unchanged.
- **Grow into wilderness:** if the chunk immediately precedes `top` and `old_chunk + top` is large enough, the boundary is advanced and the pointer is preserved.
- **Fallback:** otherwise a fresh chunk is allocated, `min(old_usable, new_size)` bytes are copied, and the old chunk is freed.

Aligned allocations always take the fallback path because their synthetic header is not a real boundary tag.

## 5. Aligned Allocation

`hl_aligned_alloc(arena, alignment, size)` requires a power-of-two `alignment >= 16` (`HL_ERR_INVALID_ARG` otherwise). For `alignment == 16` it delegates to the normal path. Otherwise it reserves `size + alignment + 2 * HL_HDR_SIZE`, carves a normal chunk, and writes a **synthetic header** immediately before the aligned user pointer:

- `prev_size` stores the real user pointer.
- `size_flags` stores the real chunk footprint with `HL_ALIGNED` set.

The real chunk remains a valid boundary-tag chunk, so `audit`, coalescing, and the physical walk only ever see the real header. `free_locked()`, `usable_size_in_locked()`, and `hl_usable_size()` all detect `HL_ALIGNED` and translate back to the real chunk.

## 6. Thread Safety

Each `hl_arena_t` carries an `atomic_flag lock`. Every public entry point that mutates or reads structural state — `hl_malloc`, `hl_calloc`, `hl_realloc`, `hl_reallocarray`, `hl_aligned_alloc`, `hl_free`, `hl_audit`, `hl_stats`, `hl_usable_size_in`, and the visualizers — takes the lock with acquire semantics and releases it with release semantics. Internal `*_locked` workers assume the lock is already held, so the arena is consistent under cooperating threads sharing one instance.

`hl_usable_size()` remains the lock-free convenience accessor mirroring `malloc_usable_size(3)`; it validates the synthetic-header case defensively but does not take the arena lock.

## 7. Telemetry (`hl_stats`)

`stats_locked()` walks every physical chunk once, classifies it as allocated / `tcache` / unsorted / `top`, and accumulates counts and byte totals. It then computes:

- **Fragmentation:** `(free_bytes - largest_free_bytes) / free_bytes`, as a percentage.
- **`tcache` occupancy:** `tcache_chunks / (HL_TCACHE_BINS * HL_TCACHE_MAX)`, as a percentage.
- **Rolled-up audit:** the result of `audit_locked()` in the same locked pass.

`audit_locked()` validates the full physical walk (alignment, minimum size, `prev_size` linkage, single `top` reaching the arena end), every `tcache` chain (bounds, bin/size agreement, `key`, decoded forward links, count agreement), and the unsorted doubly-linked list (`bk` back-links, bounds, sizes).
