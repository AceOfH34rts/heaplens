#include "heaplens.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int demo_tcache(bool no_color) {
    hl_arena_t arena;
    if (hl_arena_init(&arena, 4096, true) != 0) {
        return 1;
    }
    printf("[*] Allocating three 16-byte buffers (0x20 chunks: A, B, C)...\n");
    void *a = hl_malloc(&arena, 16);
    void *b = hl_malloc(&arena, 16);
    void *c = hl_malloc(&arena, 16);

    printf("[*] Freeing A, then B into tcache[0] (glibc Safe-Linking enabled)...\n");
    hl_free(&arena, a);
    hl_free(&arena, b);

    hl_dump_heap(&arena, stdout, no_color);
    hl_dump_bins(&arena, stdout, no_color);

    printf("\n[*] Demonstrating double-free mitigation on B:\n");
    hl_status_t st = hl_free(&arena, b);
    printf("    hl_free(B) -> %s\n", hl_status_str(st));

    (void)c;
    hl_arena_destroy(&arena);
    return 0;
}

static int demo_coalesce(bool no_color) {
    hl_arena_t arena;
    if (hl_arena_init(&arena, 4096, true) != 0) {
        return 1;
    }
    printf("[*] Allocating three 0x100-byte chunks (bypassing tcache range) + guard chunk...\n");
    void *p1 = hl_malloc(&arena, 0xf0);
    void *p2 = hl_malloc(&arena, 0xf0);
    void *guard = hl_malloc(&arena, 24);
    (void)guard;

    printf("[*] Freeing p1 (0x100) then p2 (0x100) -> triggers backward coalescing into 0x200 unsorted chunk:\n");
    hl_free(&arena, p1);
    hl_free(&arena, p2);

    hl_dump_heap(&arena, stdout, no_color);
    hl_dump_bins(&arena, stdout, no_color);

    hl_arena_destroy(&arena);
    return 0;
}

static int run_script(const char *path, bool no_color) {
    FILE *fp = fopen(path, "r");
    if (!fp) {
        perror("fopen");
        return 1;
    }

    hl_arena_t arena;
    if (hl_arena_init(&arena, 4096, true) != 0) {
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
            printf("[alloc] slot[%u] = %p (req=%zu)\n", id, slots[id], sz);
        } else if (strcmp(cmd, "free") == 0 && sscanf(line, "%*s %u", &id) == 1 && id < 64) {
            hl_status_t st = hl_free(&arena, slots[id]);
            printf("[free ] slot[%u] (%p) -> %s\n", id, slots[id], hl_status_str(st));
        } else if (strcmp(cmd, "dump") == 0) {
            hl_dump_heap(&arena, stdout, no_color);
        } else if (strcmp(cmd, "bins") == 0) {
            hl_dump_bins(&arena, stdout, no_color);
        } else if (strcmp(cmd, "audit") == 0) {
            printf("[audit] %s\n", hl_status_str(hl_audit(&arena)));
        }
    }

    hl_arena_destroy(&arena);
    fclose(fp);
    return 0;
}

static void usage(const char *prog) {
    fprintf(stderr,
            "heaplens - ptmalloc2-inspired heap allocator & Safe-Linking visualizer\n\n"
            "Usage:\n"
            "  %s [--no-color] demo tcache\n"
            "  %s [--no-color] demo coalesce\n"
            "  %s safelink <slot_addr_hex> <target_ptr_hex>\n"
            "  %s [--no-color] script <commands.txt>\n",
            prog, prog, prog, prog);
}

int main(int argc, char **argv) {
    bool no_color = false;
    int idx = 1;
    if (idx < argc && strcmp(argv[idx], "--no-color") == 0) {
        no_color = true;
        idx++;
    }
    if (idx >= argc) {
        usage(argv[0]);
        return 1;
    }

    if (strcmp(argv[idx], "demo") == 0 && idx + 1 < argc) {
        if (strcmp(argv[idx + 1], "tcache") == 0) {
            return demo_tcache(no_color);
        }
        if (strcmp(argv[idx + 1], "coalesce") == 0) {
            return demo_coalesce(no_color);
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
        return run_script(argv[idx + 1], no_color);
    }

    usage(argv[0]);
    return 1;
}
