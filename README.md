# heaplens

[![CI](https://github.com/AceOfH34rts/heaplens/actions/workflows/ci.yml/badge.svg)](https://github.com/AceOfH34rts/heaplens/actions/workflows/ci.yml)
![Language](https://img.shields.io/badge/language-C17-00599C)
![Topic](https://img.shields.io/badge/internals-ptmalloc2%20%2F%20Safe--Linking-blueviolet)
![License](https://img.shields.io/badge/license-MIT-green)

**`heaplens`** is a clean-room C17 educational heap allocator and terminal state visualizer modeled after `glibc`'s `ptmalloc2`. It is designed for studying dynamic allocator metadata transitions, `tcache` LIFO caching, `glibc >= 2.32` **Safe-Linking (`PROTECT_PTR`)**, coalescing invariants, and modern allocator hardening checks.

---

## Modeled Internals & Hardening Checks

```text
  Allocated Chunk (16B aligned)             Free Tcache Chunk (glibc >= 2.32)
  +-------------------+-------------------+ +-------------------+-------------------+
  |     prev_size     |   size | FLAGS    | |     prev_size     |   size | FLAGS    |
  +-------------------+-------------------+ +-------------------+-------------------+
  |              user payload             | | next = (pos>>12)^fd |  tcache->key    |
  |                  ...                  | |                    ...                |
  +---------------------------------------+ +---------------------------------------+
```

- **Boundary Tags (`prev_size` & `PREV_INUSE`):** 16-byte chunk headers tracking physical adjacency and deferred coalescing semantics.
- **Per-Size `tcache` Bins:** 8 fast singly-linked LIFO bins (`0x20`–`0x90`, capacity `7` chunks per bin) preserving `PREV_INUSE` on adjacent chunks.
- **Safe-Linking (`PROTECT_PTR` / `REVEAL_PTR`):** Masks singly-linked `fd` pointers with ASLR page bits `(slot_addr >> 12) ^ target_ptr` and enforces 16-byte alignment on `tcache` pops.
- **Double-Free Detection (`tcache_entry->key`):** Per-arena secret marker written on `tcache` insertion and cleared on allocation, catching both immediate and interleaved double-frees.
- **Unsorted Freelist & Coalescing:** Doubly-linked freelist supporting backward coalescing, forward coalescing, remainder splitting, and wilderness (`top` chunk) consolidation.

---

## Quick Start

```bash
make
make test
```

### Run Built-in Visualizations

```bash
# Visualize tcache LIFO chaining, Safe-Linking mangled pointers & double-free detection
./bin/heaplens demo tcache

# Visualize unsorted bin backward coalescing & guard chunks
./bin/heaplens demo coalesce

# Compute glibc Safe-Linking PROTECT_PTR / REVEAL_PTR values
./bin/heaplens safelink 0x7ffff7c01010 0x7ffff7c01030
```

### Scripted Heap State Exploration

Create a trace file (`trace.txt`):

```text
alloc 0 24
alloc 1 24
alloc 2 24
free 0
free 1
dump
bins
audit
```

Run it through `heaplens`:

```bash
./bin/heaplens script trace.txt
```

---

## Repository Structure

```text
heaplens/
├── include/
│   └── heaplens.h        # Chunk metadata structs, Safe-Linking macros, public API
├── src/
│   ├── allocator.c       # Arena mmap, tcache, unsorted coalescing & hardening checks
│   ├── visualizer.c      # ANSI/ASCII physical layout & freelist chain renderers
│   └── main.c            # Interactive demos, Safe-Linking calculator & trace runner
└── tests/
    └── test_heaplens.c   # Unit suite for LIFO order, Safe-Linking, double-free & spill
```

## License

MIT — see [LICENSE](LICENSE).
