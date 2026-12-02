# heaplens

[![CI](https://github.com/AceOfH34rts/heaplens/actions/workflows/ci.yml/badge.svg)](https://github.com/AceOfH34rts/heaplens/actions/workflows/ci.yml)
[![Release](https://img.shields.io/github/v/release/AceOfH34rts/heaplens)](https://github.com/AceOfH34rts/heaplens/releases)
[![License: MIT](https://img.shields.io/badge/license-MIT-blue.svg)](LICENSE)

**`heaplens`** is a userland dynamic memory allocator, hardening verifier, and heap-state visualizer written in C. Modeled on `glibc`'s `ptmalloc2`, it implements boundary-tag chunk management, 64 per-size `tcache` bins, `glibc >= 2.32` **Safe-Linking (`PROTECT_PTR`)**, `tcache->key` double-free detection, unsorted-bin coalescing, aligned allocation, in-place `realloc` shrink/grow, a thread-safe arena, live telemetry, and JSON state export.

---

## Features

- **Complete Allocator Primitives:** `hl_malloc`, `hl_calloc`, `hl_aligned_alloc`, `hl_realloc`, `hl_reallocarray`, `hl_free`, `hl_usable_size`, and full-arena invariant verification (`hl_audit`).
- **glibc-Equivalent `tcache`:** 64 bins × 7 entries covering chunk sizes `0x20`–`0x410`, matching `glibc`'s default `tcache` reach.
- **In-Place `realloc`:** Shrinking splits the surplus back into the unsorted list without moving the payload; growing consumes the wilderness when the chunk abuts `top`. Only a genuine non-adjacent resize falls back to allocate-copy-free.
- **Aligned Allocation:** `hl_aligned_alloc` supports power-of-two alignments ≥ 16 via a synthetic header while keeping the real chunk a normal boundary-tag chunk, so audit and coalescing stay coherent.
- **Thread-Safe Arena:** A single arena is protected by an acquire/release `atomic_flag` spinlock, so cooperating threads can share one allocator instance without a global malloc lock.
- **Validated Usable Size:** `hl_usable_size_in` returns a status and bounds-checks the pointer against the owning arena (`HL_ERR_BOUNDS`, `HL_ERR_UNALIGNED`, `HL_ERR_CORRUPT_SIZE`) before trusting any header.
- **Configurable Safe-Linking (`--no-safe-linking`):** Compare `glibc >= 2.32` ASLR-masked `fd` pointers `(pos >> 12) ^ ptr` directly against legacy unmasked singly-linked `tcache` chains.
- **Hardening Diagnostics:** Deterministic detection of `tcache` double-frees, unaligned freelist pointer corruption, out-of-arena bounds violations, and `size` vs. `prev_size` mismatches.
- **Live Telemetry:** `hl_stats` reports per-state chunk/byte accounting, largest free extent, fragmentation, `tcache` occupancy, and a rolled-up invariant audit.
- **Visual & Structured Output:** Renders physical chunk tables, freelist chains, and telemetry in ANSI/ASCII or exports machine-readable JSON (`--json`).

---

## Build & Test

```bash
make
make test
sudo make install PREFIX=/usr/local
```

`make test` builds the allocator and test harness with `-std=c17 -Wall -Wextra -Werror`, runs the full unit/stress suite (including a four-thread concurrency test), and exercises every CLI/JSON path. The suite is also clean under AddressSanitizer, UndefinedBehaviorSanitizer, and ThreadSanitizer.

---

## Usage

```bash
# Inspect tcache LIFO ordering, Safe-Linking mangled pointers & double-free guards
heaplens demo tcache

# Compare legacy pre-glibc-2.32 raw tcache pointers in JSON format
heaplens --no-safe-linking --json demo tcache

# Inspect unsorted-bin backward coalescing (chunks above the tcache range)
heaplens demo coalesce

# Watch realloc shrink in place, then grow into the wilderness
heaplens demo realloc

# Exercise aligned allocation and validated usable-size reporting
heaplens demo aligned

# Render full telemetry for a mixed workload
heaplens demo stats

# Evaluate PROTECT_PTR / REVEAL_PTR pointer arithmetic
heaplens safelink 0x7ffff7c01010 0x7ffff7c01030

# Execute a scripted allocation/reallocation trace
heaplens script workload.txt
```

### Script Commands

`alloc`, `zalloc`, `aligned`, `realloc`, `reallocarray`, `free`, `usable`, `dump`, `bins`, `stats`, `json`, `audit`.

### Physical Layout Output

```text
=== Arena Physical Layout [base=0x77ce595ea000, cap=0x1000, safe_linking=ON] ===
  +------------------+--------+------------+--------------------------------------+
  | Chunk Header     | Size   | Flags      | State / Metadata                     |
  +------------------+--------+------------+--------------------------------------+
  | 0x77ce595ea000 | 0x0020 | PREV_INUSE | FREE (tcache[0]) fd_raw=0x00077ce595ea |
  | 0x77ce595ea020 | 0x0020 | PREV_INUSE | FREE (tcache[0]) fd_raw=0x77c925bb35fa |
  | 0x77ce595ea040 | 0x0020 | PREV_INUSE | ALLOCATED user=0x77ce595ea050 usable=0x10 |
  | 0x77ce595ea060 | 0x0fa0 | PREV_INUSE | TOP CHUNK (wilderness)                 |
  +------------------+--------+------------+--------------------------------------+
```

### Telemetry Output

```text
=== Arena Telemetry ===
  Capacity          : 0x1000 (4096 bytes)
  Physical chunks   : 4
  Allocated chunks  : 1 (32 bytes)
  Free chunks       : 3 (4064 bytes)
    top             : 3552 bytes
    tcache          : 2 chunks, 512 bytes
    unsorted        : 0 chunks, 0 bytes
  Largest free      : 3552 bytes
  Fragmentation     : 12%
  Tcache occupancy  : 0%
  Invariant audit   : OK
```

---

## Documentation

See [`docs/INTERNALS.md`](docs/INTERNALS.md) for chunk header layout, Safe-Linking equations, aligned-allocation headers, and consolidation invariants.

## License

MIT — see [LICENSE](LICENSE).
