#include "heaplens.h"

#include <inttypes.h>

#define C_RST(nc) ((nc) ? "" : "\033[0m")
#define C_GRN(nc) ((nc) ? "" : "\033[1;32m")
#define C_YEL(nc) ((nc) ? "" : "\033[1;33m")
#define C_CYN(nc) ((nc) ? "" : "\033[1;36m")
#define C_MAG(nc) ((nc) ? "" : "\033[1;35m")
#define C_DIM(nc) ((nc) ? "" : "\033[2m")

static int find_in_tcache(const hl_arena_t *a, uintptr_t user_addr) {
    for (int b = 0; b < HL_TCACHE_BINS; b++) {
        uintptr_t cur = a->tcache_heads[b];
        uint8_t steps = 0;
        while (cur != 0 && steps < HL_TCACHE_MAX) {
            if (cur == user_addr) {
                return b;
            }
            if (cur < (uintptr_t)(a->base + HL_HDR_SIZE) ||
                cur >= (uintptr_t)(a->base + a->capacity) ||
                (cur & (HL_ALIGN - 1)) != 0) {
                break;
            }
            const hl_tcache_entry_t *e = (const hl_tcache_entry_t *)cur;
            cur = a->safe_linking
                      ? hl_reveal_ptr((uintptr_t)&e->next_mangled, e->next_mangled)
                      : e->next_mangled;
            steps++;
        }
    }
    return -1;
}

void hl_dump_heap(const hl_arena_t *a, FILE *out, bool nc) {
    fprintf(out, "\n%s=== Arena Physical Layout [base=%p, cap=0x%zx, safe_linking=%s] ===%s\n",
            C_CYN(nc), (void *)a->base, a->capacity,
            a->safe_linking ? "ON" : "OFF", C_RST(nc));
    fprintf(out, "  +------------------+--------+------------+--------------------------------------+\n");
    fprintf(out, "  | Chunk Header     | Size   | Flags      | State / Metadata                     |\n");
    fprintf(out, "  +------------------+--------+------------+--------------------------------------+\n");

    const uint8_t *p = a->base;
    const uint8_t *end = a->base + a->capacity;
    while (p < end) {
        const hl_chunk_t *c = (const hl_chunk_t *)p;
        size_t sz = hl_chunk_size(c);
        if (sz < HL_MIN_CHUNK_SIZE || p + sz > end) {
            fprintf(out, "  | %p | 0x%04zx | CORRUPT    | invalid chunk size                   |\n",
                    (const void *)c, sz);
            break;
        }

        const char *flag_s = hl_prev_inuse(c) ? "PREV_INUSE" : "----------";
        if (c == a->top) {
            fprintf(out, "  | %p | 0x%04zx | %-10s | %sTOP CHUNK (wilderness)%s               |\n",
                    (const void *)c, sz, flag_s, C_MAG(nc), C_RST(nc));
            break;
        }

        const hl_chunk_t *next = (const hl_chunk_t *)(p + sz);
        uintptr_t uaddr = (uintptr_t)(p + HL_HDR_SIZE);
        int tc_bin = find_in_tcache(a, uaddr);

        if (tc_bin >= 0) {
            const hl_tcache_entry_t *e = (const hl_tcache_entry_t *)uaddr;
            fprintf(out, "  | %p | 0x%04zx | %-10s | %sFREE (tcache[%d])%s fd_raw=0x%012" PRIxPTR " |\n",
                    (const void *)c, sz, flag_s, C_YEL(nc), tc_bin, C_RST(nc), e->next_mangled);
        } else if (!hl_prev_inuse(next)) {
            const hl_free_node_t *fn = (const hl_free_node_t *)uaddr;
            fprintf(out, "  | %p | 0x%04zx | %-10s | %sFREE (unsorted)%s fd=%p bk=%p |\n",
                    (const void *)c, sz, flag_s, C_YEL(nc), C_RST(nc),
                    (const void *)fn->fd, (const void *)fn->bk);
        } else {
            fprintf(out, "  | %p | 0x%04zx | %-10s | %sALLOCATED%s user=%p       |\n",
                    (const void *)c, sz, flag_s, C_GRN(nc), C_RST(nc), (const void *)uaddr);
        }

        p += sz;
    }
    fprintf(out, "  +------------------+--------+------------+--------------------------------------+\n");
}

void hl_dump_bins(const hl_arena_t *a, FILE *out, bool nc) {
    fprintf(out, "\n%s=== Tcache & Unsorted Bins ===%s\n", C_CYN(nc), C_RST(nc));
    bool any = false;
    for (int b = 0; b < HL_TCACHE_BINS; b++) {
        if (a->tcache_counts[b] == 0) {
            continue;
        }
        any = true;
        size_t bsz = HL_MIN_CHUNK_SIZE + (size_t)b * HL_ALIGN;
        fprintf(out, "  %stcache[%d]%s (sz=0x%02zx, cnt=%u/%u): ",
                C_YEL(nc), b, C_RST(nc), bsz, a->tcache_counts[b], HL_TCACHE_MAX);

        uintptr_t cur = a->tcache_heads[b];
        for (uint8_t i = 0; i < a->tcache_counts[b] && cur != 0; i++) {
            const hl_tcache_entry_t *e = (const hl_tcache_entry_t *)cur;
            uintptr_t dec = a->safe_linking
                                ? hl_reveal_ptr((uintptr_t)&e->next_mangled, e->next_mangled)
                                : e->next_mangled;
            fprintf(out, "0x%" PRIxPTR " %s(raw_fd=0x%" PRIxPTR ")%s -> ",
                    cur, C_DIM(nc), e->next_mangled, C_RST(nc));
            cur = dec;
        }
        fprintf(out, "NULL\n");
    }

    if (a->unsorted_head) {
        any = true;
        fprintf(out, "  %sunsorted%s: ", C_MAG(nc), C_RST(nc));
        const hl_chunk_t *cur = a->unsorted_head;
        int guard = 0;
        while (cur && guard++ < 64) {
            fprintf(out, "[hdr=%p sz=0x%zx] <-> ", (const void *)cur, hl_chunk_size(cur));
            const hl_free_node_t *fn = (const hl_free_node_t *)((const uint8_t *)cur + HL_HDR_SIZE);
            cur = fn->fd;
        }
        fprintf(out, "NULL\n");
    }

    if (!any) {
        fprintf(out, "  (all freelists empty)\n");
    }
}

void hl_export_json(const hl_arena_t *a, FILE *out) {
    fprintf(out, "{\n");
    fprintf(out, "  \"version\": \"%s\",\n", HEAPLENS_VERSION);
    fprintf(out, "  \"arena_base\": \"0x%" PRIxPTR "\",\n", (uintptr_t)a->base);
    fprintf(out, "  \"capacity\": %zu,\n", a->capacity);
    fprintf(out, "  \"safe_linking\": %s,\n", a->safe_linking ? "true" : "false");
    fprintf(out, "  \"chunks\": [\n");

    const uint8_t *p = a->base;
    const uint8_t *end = a->base + a->capacity;
    bool first = true;
    while (p < end) {
        const hl_chunk_t *c = (const hl_chunk_t *)p;
        size_t sz = hl_chunk_size(c);
        if (sz < HL_MIN_CHUNK_SIZE || p + sz > end) {
            break;
        }
        const char *state = "allocated";
        if (c == a->top) {
            state = "top";
        } else {
            uintptr_t uaddr = (uintptr_t)(p + HL_HDR_SIZE);
            if (find_in_tcache(a, uaddr) >= 0) {
                state = "free_tcache";
            } else if (!hl_prev_inuse((const hl_chunk_t *)(p + sz))) {
                state = "free_unsorted";
            }
        }
        fprintf(out, "    %s{\"header\": \"0x%" PRIxPTR "\", \"size\": %zu, \"prev_inuse\": %s, \"state\": \"%s\"}\n",
                first ? "" : ",", (uintptr_t)c, sz,
                hl_prev_inuse(c) ? "true" : "false", state);
        first = false;
        if (c == a->top) {
            break;
        }
        p += sz;
    }
    fprintf(out, "  ]\n}\n");
}
