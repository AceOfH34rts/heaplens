# heaplens [![ci](https://github.com/AceOfH34rts/heaplens/actions/workflows/ci.yml/badge.svg)](https://github.com/AceOfH34rts/heaplens/actions/workflows/ci.yml)

Small C17 heap allocator modeled after `glibc`'s `ptmalloc2` to visualize chunk metadata, `tcache` LIFO bins, `glibc >= 2.32` Safe-Linking (`(pos >> 12) ^ ptr`), `tcache->key` double-free checks, and unsorted bin coalescing in the terminal.

## build

```bash
make
make test
```

## usage

```bash
./bin/heaplens demo tcache
./bin/heaplens demo coalesce
./bin/heaplens safelink 0x7ffff7c01010 0x7ffff7c01030
./bin/heaplens script trace.txt
```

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

## license

MIT
