#include "heaplens.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int demo_tcache(bool no_color, bool safe_linking, bool as_json) {
    hl_arena_t arena;
    if (hl_arena_init(&arena, 4096, safe_linking) != 0) {
        return 1;
    }
    void *a = hl_malloc(&arena, 16);
    void *b = hl_malloc(&arena, 16);
    void *c = hl_malloc(&arena, 16);
    (void)c;

    hl_free(&arena, a);
    hl_free(&arena, b);

    if (as_json) {
        hl_export_json(&arena, stdout);
    } else {
        printf("[*] Allocated three 0x20 chunks (A, B, C); freed A then B (safe_linking=%s)\n",
               safe_linking ? "ON" : "OFF");
        hl_dump_heap(&arena, stdout, no_color);
        hl_dump_bins(&arena, stdout, no_color);
        hl_dump_stats(&arena, stdout, no_color);

        hl_status_t st = hl_free(&arena, b);
        printf("\n[*] Double-free check on B -> %s\n", hl_status_str(st));
    }

    hl_arena_destroy(&arena);
    return 0;
}

static int demo_coalesce(bool no_color, bool safe_linking, bool as_json) {
    hl_arena_t arena;
    if (hl_arena_init(&arena, 4096, safe_linking) != 0) {
        return 1;
    }
    /* Requests above the 64-bin tcache range (chunk > 0x410) skip tcache and
     * land in the unsorted list, where adjacent frees coalesce. */
    void *p1 = hl_malloc(&arena, 0x500);
    void *p2 = hl_malloc(&arena, 0x500);
    void *guard = hl_malloc(&arena, 16);
    (void)guard;

    hl_free(&arena, p1);
    hl_free(&arena, p2);

    if (as_json) {
        hl_export_json(&arena, stdout);
    } else {
        printf("[*] Freed two contiguous 0x510 chunks -> backward coalesced into a single unsorted chunk:\n");
        hl_dump_heap(&arena, stdout, no_color);
        hl_dump_bins(&arena, stdout, no_color);
        hl_dump_stats(&arena, stdout, no_color);
    }

    hl_arena_destroy(&arena);
    return 0;
}

static int demo_realloc(bool no_color, bool safe_linking, bool as_json) {
    hl_arena_t arena;
    if (hl_arena_init(&arena, 4096, safe_linking) != 0) {
        return 1;
    }
    unsigned char *buf = hl_malloc(&arena, 0x100);
    if (!buf) {
        hl_arena_destroy(&arena);
        return 1;
    }
    memset(buf, 0xab, 0x100);
    void *before = buf;

    unsigned char *shrunk = hl_realloc(&arena, buf, 0x40);
    bool shrink_in_place = (shrunk == before);
    bool payload_ok = memcmp(shrunk, buf, 0x40) == 0;

    unsigned char *grown = hl_realloc(&arena, shrunk, 0x800);
    bool grow_in_place = (grown == before);
    bool grow_payload_ok = memcmp(grown, shrunk, 0x40) == 0;

    if (as_json) {
        hl_export_json(&arena, stdout);
    } else {
        printf("[*] realloc 0x100 -> 0x40: %s (payload=%s)\n",
               shrink_in_place ? "shrunk in place" : "moved",
               payload_ok ? "intact" : "CORRUPT");
        printf("[*] realloc 0x40 -> 0x800: %s (payload=%s)\n",
               grow_in_place ? "grew into wilderness" : "moved",
               grow_payload_ok ? "intact" : "CORRUPT");
        hl_dump_heap(&arena, stdout, no_color);
        hl_dump_stats(&arena, stdout, no_color);
    }

    hl_free(&arena, grown);
    hl_arena_destroy(&arena);
    return 0;
}

static int demo_aligned(bool no_color, bool safe_linking, bool as_json) {
    hl_arena_t arena;
    if (hl_arena_init(&arena, 4096, safe_linking) != 0) {
        return 1;
    }
    void *p64 = hl_aligned_alloc(&arena, 64, 100);
    void *p256 = hl_aligned_alloc(&arena, 256, 40);
    if (!p64 || !p256) {
        hl_arena_destroy(&arena);
        return 1;
    }
    memset(p64, 0x5a, 100);
    memset(p256, 0xa5, 40);

    size_t usable = 0;
    hl_status_t st = hl_usable_size_in(&arena, p64, &usable);

    if (as_json) {
        hl_export_json(&arena, stdout);
    } else {
        printf("[*] aligned_alloc(64, 100) -> %p (%%64 = %" PRIuPTR ")\n",
               p64, (uintptr_t)p64 % 64);
        printf("[*] aligned_alloc(256, 40) -> %p (%%256 = %" PRIuPTR ")\n",
               p256, (uintptr_t)p256 % 256);
        printf("[*] usable_size_in(p64) -> %zu bytes (%s)\n", usable, hl_status_str(st));
        hl_dump_heap(&arena, stdout, no_color);
        hl_dump_stats(&arena, stdout, no_color);
    }

    hl_free(&arena, p64);
    hl_free(&arena, p256);
    hl_arena_destroy(&arena);
    return 0;
}

static int demo_stats(bool no_color, bool safe_linking, bool as_json) {
    hl_arena_t arena;
    if (hl_arena_init(&arena, 8192, safe_linking) != 0) {
        return 1;
    }
    void *small[32];
    for (int i = 0; i < 32; i++) {
        small[i] = hl_malloc(&arena, (size_t)(i % 7) * 32 + 16);
        memset(small[i], i, (size_t)(i % 7) * 32 + 16);
    }
    for (int i = 0; i < 32; i += 2) {
        hl_free(&arena, small[i]);
        small[i] = NULL;
    }

    if (as_json) {
        hl_export_json(&arena, stdout);
    } else {
        hl_dump_heap(&arena, stdout, no_color);
        hl_dump_bins(&arena, stdout, no_color);
        hl_dump_stats(&arena, stdout, no_color);
    }

    for (int i = 0; i < 32; i++) {
        if (small[i]) {
            hl_free(&arena, small[i]);
        }
    }
    hl_arena_destroy(&arena);
    return 0;
}

static void print_usable(hl_arena_t *arena, void *ptr) {
    size_t usable = 0;
    hl_status_t st = hl_usable_size_in(arena, ptr, &usable);
    printf("[usable ] %p -> %s", ptr, hl_status_str(st));
    if (st == HL_OK) {
        printf(" (usable=%zu)\n", usable);
    } else {
        printf("\n");
    }
}

static int run_script(const char *path, bool no_color, bool safe_linking) {
    FILE *fp = fopen(path, "r");
    if (!fp) {
        perror("fopen");
        return 1;
    }

    hl_arena_t arena;
    if (hl_arena_init(&arena, 8192, safe_linking) != 0) {
        fclose(fp);
        return 1;
    }

    void *slots[64] = {0};
    char line[256];
    while (fgets(line, sizeof(line), fp)) {
        char cmd[32] = {0};
        unsigned int id = 0;
        size_t sz = 0;
        size_t arg2 = 0;
        if (sscanf(line, "%31s", cmd) != 1 || cmd[0] == '#') {
            continue;
        }
        if (strcmp(cmd, "alloc") == 0 && sscanf(line, "%*s %u %zu", &id, &sz) == 2 && id < 64) {
            slots[id] = hl_malloc(&arena, sz);
            printf("[alloc  ] slot[%u] = %p (req=%zu, usable=%zu)\n",
                   id, slots[id], sz, slots[id] ? hl_usable_size(slots[id]) : 0);
        } else if (strcmp(cmd, "zalloc") == 0 &&
                   sscanf(line, "%*s %u %zu %zu", &id, &sz, &arg2) == 3 && id < 64) {
            slots[id] = hl_calloc(&arena, sz, arg2);
            printf("[zalloc ] slot[%u] = %p (nmemb=%zu, size=%zu)\n", id, slots[id], sz, arg2);
        } else if (strcmp(cmd, "aligned") == 0 &&
                   sscanf(line, "%*s %u %zu %zu", &id, &arg2, &sz) == 3 && id < 64) {
            slots[id] = hl_aligned_alloc(&arena, arg2, sz);
            printf("[aligned] slot[%u] = %p (align=%zu, req=%zu)\n", id, slots[id], arg2, sz);
        } else if (strcmp(cmd, "realloc") == 0 &&
                   sscanf(line, "%*s %u %zu", &id, &sz) == 2 && id < 64) {
            slots[id] = hl_realloc(&arena, slots[id], sz);
            printf("[realloc] slot[%u] = %p (new_req=%zu)\n", id, slots[id], sz);
        } else if (strcmp(cmd, "reallocarray") == 0 &&
                   sscanf(line, "%*s %u %zu %zu", &id, &sz, &arg2) == 3 && id < 64) {
            slots[id] = hl_reallocarray(&arena, slots[id], sz, arg2);
            printf("[reallocarray] slot[%u] = %p (nmemb=%zu, size=%zu)\n", id, slots[id], sz, arg2);
        } else if (strcmp(cmd, "free") == 0 && sscanf(line, "%*s %u", &id) == 1 && id < 64) {
            void *ptr = slots[id];
            hl_status_t st = hl_free(&arena, ptr);
            printf("[free   ] slot[%u] (%p) -> %s\n", id, ptr, hl_status_str(st));
            slots[id] = NULL;
        } else if (strcmp(cmd, "usable") == 0 && sscanf(line, "%*s %u", &id) == 1 && id < 64) {
            print_usable(&arena, slots[id]);
        } else if (strcmp(cmd, "stats") == 0) {
            hl_dump_stats(&arena, stdout, no_color);
        } else if (strcmp(cmd, "dump") == 0) {
            hl_dump_heap(&arena, stdout, no_color);
        } else if (strcmp(cmd, "bins") == 0) {
            hl_dump_bins(&arena, stdout, no_color);
        } else if (strcmp(cmd, "json") == 0) {
            hl_export_json(&arena, stdout);
        } else if (strcmp(cmd, "audit") == 0) {
            printf("[audit  ] %s\n", hl_status_str(hl_audit(&arena)));
        }
    }

    hl_arena_destroy(&arena);
    fclose(fp);
    return 0;
}

static void usage(const char *prog) {
    fprintf(stderr,
            "heaplens v%s - ptmalloc2-modeled dynamic allocator & Safe-Linking analyzer\n\n"
            "Usage:\n"
            "  %s [flags] demo <tcache|coalesce|realloc|aligned|stats>\n"
            "  %s safelink <slot_addr_hex> <target_ptr_hex>\n"
            "  %s [flags] script <trace_file>\n\n"
            "Flags:\n"
            "  --no-safe-linking   Disable glibc >= 2.32 PROTECT_PTR mangling for comparison\n"
            "  --json              Emit structured JSON arena state\n"
            "  --no-color          Disable ANSI terminal colors\n"
            "  -V, --version       Display version and exit\n\n"
            "Script commands: alloc, zalloc, aligned, realloc, reallocarray, free,\n"
            "                 usable, dump, bins, stats, json, audit\n",
            HEAPLENS_VERSION, prog, prog, prog);
}

int main(int argc, char **argv) {
    bool no_color = false;
    bool safe_linking = true;
    bool as_json = false;

    int idx = 1;
    while (idx < argc && argv[idx][0] == '-') {
        if (strcmp(argv[idx], "--no-color") == 0) {
            no_color = true;
        } else if (strcmp(argv[idx], "--no-safe-linking") == 0) {
            safe_linking = false;
        } else if (strcmp(argv[idx], "--json") == 0) {
            as_json = true;
        } else if (strcmp(argv[idx], "-V") == 0 || strcmp(argv[idx], "--version") == 0) {
            printf("heaplens %s\n", HEAPLENS_VERSION);
            return 0;
        } else {
            usage(argv[0]);
            return 1;
        }
        idx++;
    }

    if (idx >= argc) {
        usage(argv[0]);
        return 1;
    }

    if (strcmp(argv[idx], "demo") == 0 && idx + 1 < argc) {
        if (strcmp(argv[idx + 1], "tcache") == 0) {
            return demo_tcache(no_color, safe_linking, as_json);
        }
        if (strcmp(argv[idx + 1], "coalesce") == 0) {
            return demo_coalesce(no_color, safe_linking, as_json);
        }
        if (strcmp(argv[idx + 1], "realloc") == 0) {
            return demo_realloc(no_color, safe_linking, as_json);
        }
        if (strcmp(argv[idx + 1], "aligned") == 0) {
            return demo_aligned(no_color, safe_linking, as_json);
        }
        if (strcmp(argv[idx + 1], "stats") == 0) {
            return demo_stats(no_color, safe_linking, as_json);
        }
    } else if (strcmp(argv[idx], "safelink") == 0 && idx + 2 < argc) {
        uintptr_t pos = (uintptr_t)strtoull(argv[idx + 1], NULL, 16);
        uintptr_t ptr = (uintptr_t)strtoull(argv[idx + 2], NULL, 16);
        uintptr_t mangled = hl_protect_ptr(pos, ptr);
        printf("pos            = 0x%016" PRIxPTR "\n", pos);
        printf("pos >> 12      = 0x%016" PRIxPTR "\n", pos >> 12);
        printf("target_ptr     = 0x%016" PRIxPTR "\n", ptr);
        printf("PROTECT_PTR    = 0x%016" PRIxPTR "\n", mangled);
        printf("REVEAL_PTR     = 0x%016" PRIxPTR "\n", hl_reveal_ptr(pos, mangled));
        return 0;
    } else if (strcmp(argv[idx], "script") == 0 && idx + 1 < argc) {
        return run_script(argv[idx + 1], no_color, safe_linking);
    }

    usage(argv[0]);
    return 1;
}
