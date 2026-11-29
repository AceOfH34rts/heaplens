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
    void *p1 = hl_malloc(&arena, 0xf0);
    void *p2 = hl_malloc(&arena, 0xf0);
    void *guard = hl_malloc(&arena, 16);
    (void)guard;

    hl_free(&arena, p1);
    hl_free(&arena, p2);

    if (as_json) {
        hl_export_json(&arena, stdout);
    } else {
        printf("[*] Freed two contiguous 0x100 chunks -> backward coalesced into 0x200 unsorted chunk:\n");
        hl_dump_heap(&arena, stdout, no_color);
        hl_dump_bins(&arena, stdout, no_color);
    }

    hl_arena_destroy(&arena);
    return 0;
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
        if (sscanf(line, "%31s", cmd) != 1 || cmd[0] == '#') {
            continue;
        }
        if (strcmp(cmd, "alloc") == 0 && sscanf(line, "%*s %u %zu", &id, &sz) == 2 && id < 64) {
            slots[id] = hl_malloc(&arena, sz);
            printf("[alloc  ] slot[%u] = %p (req=%zu, usable=%zu)\n",
                   id, slots[id], sz, hl_usable_size(slots[id]));
        } else if (strcmp(cmd, "realloc") == 0 && sscanf(line, "%*s %u %zu", &id, &sz) == 2 && id < 64) {
            slots[id] = hl_realloc(&arena, slots[id], sz);
            printf("[realloc] slot[%u] = %p (new_req=%zu)\n", id, slots[id], sz);
        } else if (strcmp(cmd, "free") == 0 && sscanf(line, "%*s %u", &id) == 1 && id < 64) {
            hl_status_t st = hl_free(&arena, slots[id]);
            printf("[free   ] slot[%u] (%p) -> %s\n", id, slots[id], hl_status_str(st));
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
            "  %s [flags] demo <tcache|coalesce>\n"
            "  %s safelink <slot_addr_hex> <target_ptr_hex>\n"
            "  %s [flags] script <trace_file>\n\n"
            "Flags:\n"
            "  --no-safe-linking   Disable glibc >= 2.32 PROTECT_PTR mangling for comparison\n"
            "  --json              Emit structured JSON arena state\n"
            "  --no-color          Disable ANSI terminal colors\n"
            "  -V, --version       Display version and exit\n",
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
