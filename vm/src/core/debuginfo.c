/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
#include "kqvm/debuginfo.h"

#include <stdlib.h>
#include <string.h>

#include "kqvm/pal.h"

/* A bounds-checked cursor over the section, so a truncated or hostile file
 * fails the parse instead of reading past the buffer. Mirrors loader.c's own
 * kqvm_reader_t, kept separate because that one is file-static there. */
typedef struct {
    const uint8_t* p;
    size_t left;
    int error;
} kqvm_dbg_reader_t;

static uint32_t kqvm_dbg_u32(kqvm_dbg_reader_t* r) {
    if (r->error || r->left < 4) {
        r->error = 1;
        return 0;
    }
    uint32_t v = (uint32_t)r->p[0] | ((uint32_t)r->p[1] << 8) | ((uint32_t)r->p[2] << 16) |
                 ((uint32_t)r->p[3] << 24);
    r->p += 4;
    r->left -= 4;
    return v;
}

static uint16_t kqvm_dbg_u16(kqvm_dbg_reader_t* r) {
    if (r->error || r->left < 2) {
        r->error = 1;
        return 0;
    }
    uint16_t v = (uint16_t)((uint16_t)r->p[0] | ((uint16_t)r->p[1] << 8));
    r->p += 2;
    r->left -= 2;
    return v;
}

static void kqvm_dbg_skip(kqvm_dbg_reader_t* r, size_t n) {
    if (r->error || r->left < n) {
        r->error = 1;
        return;
    }
    r->p += n;
    r->left -= n;
}

static const uint8_t* kqvm_dbg_bytes(kqvm_dbg_reader_t* r, size_t n) {
    if (r->error || r->left < n) {
        r->error = 1;
        return NULL;
    }
    const uint8_t* at = r->p;
    r->p += n;
    r->left -= n;
    return at;
}

#define KQVM_DBG_HAS_COLUMNS   1u
#define KQVM_DBG_HAS_SCOPES    2u
#define KQVM_DBG_HAS_VARIABLES 4u
#define KQVM_DBG_HAS_INLINE    8u
#define KQVM_DBG_HAS_CHECKSUMS 16u
#define KQVM_DBG_HAS_PACKAGES  32u

/* A line entry's sort key: its offset, then its rank in the table. */
static int kqvm_debug_key_cmp(const void* a, const void* b) {
    uint64_t x = *(const uint64_t*)a;
    uint64_t y = *(const uint64_t*)b;
    return (x < y) ? -1 : ((x > y) ? 1 : 0);
}

/* The entries in offset order, those at one offset in the order recorded: a function's
 * header and its first statement share its first word, and the lookups take the last
 * (kqvm_debug_lookup, the debugger's and the profiler's). qsort promises no order between
 * equal keys -- MSVC's reverses them, and every trace then named the header's line
 * (Windows, resignature C.0) -- so the rank is part of the key. 0 when out of memory. */
static int kqvm_debug_sort_lines(kqvm_debug_line_t* lines, uint32_t count) {
    uint64_t* keys = (uint64_t*)malloc((size_t)count * sizeof(uint64_t));
    kqvm_debug_line_t* sorted = (kqvm_debug_line_t*)malloc((size_t)count * sizeof(kqvm_debug_line_t));
    if (keys == NULL || sorted == NULL) {
        free(keys);
        free(sorted);
        return 0;
    }
    for (uint32_t i = 0; i < count; i++) {
        keys[i] = ((uint64_t)lines[i].offset << 32) | i;
    }
    qsort(keys, count, sizeof(uint64_t), kqvm_debug_key_cmp);
    for (uint32_t i = 0; i < count; i++) {
        sorted[i] = lines[(uint32_t)keys[i]];
    }
    memcpy(lines, sorted, (size_t)count * sizeof(kqvm_debug_line_t));
    free(keys);
    free(sorted);
    return 1;
}

int kqvm_debug_parse(const uint8_t* data, size_t size, kqvm_debug_t* out) {
    memset(out, 0, sizeof(*out));
    if (data == NULL || size < 16 || memcmp(data, "DBUG", 4) != 0) {
        return 0;
    }
    kqvm_dbg_reader_t r = {data + 4, size - 4, 0};
    (void)kqvm_dbg_u16(&r); /* version */
    uint16_t flags = kqvm_dbg_u16(&r);
    (void)kqvm_dbg_u32(&r); /* language */
    (void)kqvm_dbg_u32(&r); /* line_entry_count, repeated by the table below */

    /* String pool: count, then length-prefixed bytes -- the same shape the
     * RTTI section's own pool uses. */
    uint32_t string_count = kqvm_dbg_u32(&r);
    if (r.error || string_count > (uint32_t)(size / 4u) + 1u) {
        return 0;
    }
    out->strings = (char**)calloc(string_count > 0 ? string_count : 1, sizeof(char*));
    if (out->strings == NULL) {
        return 0;
    }
    out->string_count = string_count;
    for (uint32_t i = 0; i < string_count; i++) {
        uint32_t len = kqvm_dbg_u32(&r);
        const uint8_t* bytes = kqvm_dbg_bytes(&r, len);
        if (r.error) {
            kqvm_debug_destroy(out);
            return 0;
        }
        char* copy = (char*)malloc((size_t)len + 1);
        if (copy == NULL) {
            kqvm_debug_destroy(out);
            return 0;
        }
        if (len > 0) {
            memcpy(copy, bytes, len);
        }
        copy[len] = '\0';
        out->strings[i] = copy;
    }

    uint32_t file_count = kqvm_dbg_u32(&r);
    if (r.error || file_count > (uint32_t)(size / 4u)) {     /* a count the section cannot hold */
        kqvm_debug_destroy(out);
        return 0;
    }
    out->file_path_idx = (uint32_t*)calloc(file_count > 0 ? file_count : 1, sizeof(uint32_t));
    out->file_package_idx = (uint32_t*)calloc(file_count > 0 ? file_count : 1, sizeof(uint32_t));
    if (out->file_path_idx == NULL || out->file_package_idx == NULL) {
        kqvm_debug_destroy(out);
        return 0;
    }
    out->file_count = file_count;
    for (uint32_t i = 0; i < file_count; i++) {
        out->file_path_idx[i] = kqvm_dbg_u32(&r);
        kqvm_dbg_skip(&r, 1); /* language_id */
        if ((flags & KQVM_DBG_HAS_CHECKSUMS) != 0) {
            kqvm_dbg_skip(&r, 16);
        }
        out->file_package_idx[i] = UINT32_MAX;
        if ((flags & KQVM_DBG_HAS_PACKAGES) != 0) {
            out->file_package_idx[i] = kqvm_dbg_u32(&r);
        }
        if (r.error) {
            kqvm_debug_destroy(out);
            return 0;
        }
    }

    uint32_t line_count = kqvm_dbg_u32(&r);
    if (r.error || line_count > (uint32_t)(size / 4u)) {
        kqvm_debug_destroy(out);
        return 0;
    }
    out->lines = (kqvm_debug_line_t*)calloc(line_count > 0 ? line_count : 1,
                                            sizeof(kqvm_debug_line_t));
    if (out->lines == NULL) {
        kqvm_debug_destroy(out);
        return 0;
    }
    out->line_count = line_count;
    for (uint32_t i = 0; i < line_count; i++) {
        out->lines[i].offset = kqvm_dbg_u32(&r);
        out->lines[i].file_index = kqvm_dbg_u16(&r);
        out->lines[i].line = kqvm_dbg_u32(&r);
        out->lines[i].column = ((flags & KQVM_DBG_HAS_COLUMNS) != 0) ? kqvm_dbg_u16(&r) : 0;
        if (r.error) {
            kqvm_debug_destroy(out);
            return 0;
        }
    }
    /* Sorted once so the lookup is a binary search rather than a
     * linear scan over every entry, per frame, per trace. Not for
     * fewer than two: an empty table may be NULL. */
    if (out->line_count > 1 && !kqvm_debug_sort_lines(out->lines, out->line_count)) {
        kqvm_debug_destroy(out);
        return 0;
    }

    /* The optional tables after this point are not read. */
    return 1;
}

void kqvm_debug_destroy(kqvm_debug_t* d) {
    if (d == NULL) {
        return;
    }
    for (uint32_t i = 0; i < d->string_count; i++) {
        free(d->strings[i]);
    }
    free(d->strings);
    free(d->file_path_idx);
    free(d->file_package_idx);
    free(d->lines);
    memset(d, 0, sizeof(*d));
}

int kqvm_debug_lookup(const kqvm_debug_t* d, uint32_t offset, const char** out_path,
                      uint32_t* out_line, uint32_t* out_column) {
    if (d == NULL || d->line_count == 0) {
        return 0;
    }
    /* The greatest entry at or below `offset`. */
    uint32_t lo = 0, hi = d->line_count;
    uint32_t best = d->line_count;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2u;
        if (d->lines[mid].offset <= offset) {
            best = mid;
            lo = mid + 1u;
        } else {
            hi = mid;
        }
    }
    if (best == d->line_count) {
        return 0;
    }
    const kqvm_debug_line_t* e = &d->lines[best];
    const char* path = NULL;
    if (e->file_index < d->file_count) {
        uint32_t idx = d->file_path_idx[e->file_index];
        if (idx < d->string_count) {
            path = d->strings[idx];
        }
    }
    *out_path = path;
    *out_line = e->line;
    *out_column = e->column;
    return 1;
}

const char* kqvm_debug_file_package(const kqvm_debug_t* d, uint32_t file_index) {
    if (d == NULL || d->file_package_idx == NULL || file_index >= d->file_count) {
        return "";
    }
    uint32_t idx = d->file_package_idx[file_index];
    if (idx == UINT32_MAX || idx >= d->string_count || d->strings[idx] == NULL) {
        return "";
    }
    return d->strings[idx];
}
