# heaplens

[![CI](https://github.com/AceOfH34rts/heaplens/actions/workflows/ci.yml/badge.svg)](https://github.com/AceOfH34rts/heaplens/actions/workflows/ci.yml)
[![Release](https://img.shields.io/github/v/release/AceOfH34rts/heaplens)](https://github.com/AceOfH34rts/heaplens/releases)
[![License: MIT](https://img.shields.io/badge/license-MIT-blue.svg)](LICENSE)

**`heaplens`** is a userland dynamic memory allocator, hardening verifier, and heap-state visualizer written in C17. Modeled on `glibc`'s `ptmalloc2`, it implements boundary-tag chunk management, per-size `tcache` bins, `glibc >= 2.32` **Safe-Linking (`PROTECT_PTR`)**, `tcache->key` double-free detection, and unsorted-bin coalescing alongside interactive terminal rendering and JSON state export.

---

## Features

- **Complete Allocator Primitives:** `hl_malloc`, `hl_calloc` (with `SIZE_MAX` multiplication overflow protection), `hl_realloc`, `hl_free`, `hl_usable_size`, and full-arena invariant verification (`hl_audit`).
- **Configurable Safe-Linking (`--no-safe-linking`):** Compare `glibc >= 2.32` ASLR-masked `fd` pointers `(pos >> 12) ^ ptr` directly against legacy unmasked singly-linked `tcache` chains.
- **Hardening Diagnostics:** Deterministic detection of `tcache` double-frees, unaligned freelist pointer corruption, out-of-arena bounds violations, and `size` vs. `prev_size` mismatches.
- **Visual & Structured Output:** Renders physical chunk tables and freelist chains in ANSI/ASCII or exports machine-readable JSON (`--json`).

---

## Build & Test

```bash
make
make test
sudo make install PREFIX=/usr/local
```

---

## Usage

```bash
# Inspect tcache LIFO ordering, Safe-Linking mangled pointers & double-free guards
heaplens demo tcache

# Compare legacy pre-glibc-2.32 raw tcache pointers in JSON format
heaplens --no-safe-linking --json demo tcache

# Inspect unsorted-bin backward coalescing
heaplens demo coalesce

# Evaluate PROTECT_PTR / REVEAL_PTR pointer arithmetic
heaplens safelink 0x7ffff7c01010 0x7ffff7c01030

# Execute a scripted allocation/reallocation trace
heaplens script workload.txt
```

### Physical Layout Output

```text
=== Arena Physical Layout [base=0x77ce595ea000, cap=0x1000, safe_linking=ON] ===
  +------------------+--------+------------+--------------------------------------+
  | Chunk Header     | Size   | Flags      | State / Metadata                     |
  +------------------+--------+------------+--------------------------------------+
  | 0x77ce595ea000 | 0x0020 | PREV_INUSE | FREE (tcache[0]) fd_raw=0x00077ce595ea |
  | 0x77ce595ea020 | 0x0020 | PREV_INUSE | FREE (tcache[0]) fd_raw=0x77c925bb35fa |
  | 0x77ce595ea040 | 0x0020 | PREV_INUSE | ALLOCATED user=0x77ce595ea050          |
  | 0x77ce595ea060 | 0x0fa0 | PREV_INUSE | TOP CHUNK (wilderness)                 |
  +------------------+--------+------------+--------------------------------------+
```

---

## Documentation

See [`docs/INTERNALS.md`](docs/INTERNALS.md) for chunk header layout, Safe-Linking equations, and consolidation invariants.

## License

MIT — see [LICENSE](LICENSE).
