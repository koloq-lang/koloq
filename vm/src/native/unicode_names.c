/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* Loader for the external Unicode character-names file. See
 * include/kqvm/unicode_names.h for why the names are not a linked table, and
 * tools/gen_unicode_tables.py (emit_names_blob) for the file format, which
 * that generator and this file are the only two readers/writers of.
 */
#include "kqvm/unicode_names.h"

#include "kqvm/kqvm_config.h"

#if KQVM_ENABLE_UNICODE_NAMES

#include "kqvm/pal.h"
#include "kqvm/names.h"

#include <stdlib.h>
#include <string.h>
#include <zlib.h>

/* Kept in sync with unicode_natives.c's own KQVM_UNI_VERSION_STRING, which is
 * what unicode_version() returns to programs. A file generated from another
 * Unicode release would answer questions this VM does not claim to answer,
 * so it is refused rather than used. */
#define KQVM_UNI_NAMES_EXPECT_VERSION "16.0.0"

#define KQVM_UNI_NAMES_FORMAT  1u
#define KQVM_UNI_NAMES_HEADER  52u   /* 8 + 4 + 16 + 4+4 + 4+4+4 + 4 */
#define KQVM_UNI_NAMES_IDXENT  20u   /* first_cp, first_rec, raw_len, off, comp_len */

typedef struct {
    uint32_t first_cp;
    uint32_t first_rec;
    uint32_t raw_len;
    uint32_t comp_off;
    uint32_t comp_len;
} kqvm_uni_blk_t;

static struct {
    int loaded;                 /* 0 = not tried yet */
    int status;
    uint8_t* file;              /* whole .dat, owned */
    size_t file_size;
    uint32_t n_entries;
    uint32_t n_blocks;
    const uint8_t* index;       /* into `file` */
    uint32_t perm_off, perm_comp_len, perm_raw_len;
    uint32_t* perm;             /* decompressed lazily, only for cp_of() */
    /* One-block cache. `name()` walks code points in order far more often
     * than at random (a program formatting a string, a test sweeping a
     * range), so a single block is worth much more than its 4 KB. */
    uint8_t* blk;
    uint32_t blk_no;            /* UINT32_MAX = empty */
    uint32_t blk_len;
} g;

static uint32_t kqvm_uni_rd32(const uint8_t* p) {
    /* Explicit little-endian, like every other format this VM reads -- not a
     * memcpy of host order. */
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void kqvm_uni_blk_at(uint32_t i, kqvm_uni_blk_t* out) {
    const uint8_t* e = g.index + (size_t)i * KQVM_UNI_NAMES_IDXENT;
    out->first_cp  = kqvm_uni_rd32(e);
    out->first_rec = kqvm_uni_rd32(e + 4);
    out->raw_len   = kqvm_uni_rd32(e + 8);
    out->comp_off  = kqvm_uni_rd32(e + 12);
    out->comp_len  = kqvm_uni_rd32(e + 16);
}

static void kqvm_uni_names_fail(int status) {
    if (g.file != NULL) {
        pal_free(g.file);
        g.file = NULL;
    }
    g.status = status;
    g.loaded = 1;
}

/* KOLOQ_STD_LIB/unicode_names.dat. One place, no search path: this file
 * lives with the standard library, the same
 * way a language runtime's Unicode database ships with it (uniName.dat
 * lives in the JDK). A search path would only make "which copy answered?" a question.
 * The variable is read in UTF-8 (pal_env_get): under Windows, getenv gives it in
 * the ANSI code page, and a toolchain under a non-ASCII directory names nothing then. */
static char* kqvm_uni_names_path(void) {
    char* dir = kqvm_names_env_get("STD_LIB");
    if (dir == NULL || dir[0] == '\0') {
        pal_free(dir);
        return NULL;
    }
    size_t dlen = strlen(dir);
    int need_sep = (dlen > 0 && dir[dlen - 1] != '/');
    static const char leaf[] = "unicode_names.dat";
    char* p = (char*)pal_alloc(dlen + (need_sep ? 1u : 0u) + sizeof(leaf));
    if (p == NULL) {
        pal_free(dir);
        return NULL;
    }
    memcpy(p, dir, dlen);
    pal_free(dir);
    if (need_sep) {
        p[dlen++] = '/';
    }
    memcpy(p + dlen, leaf, sizeof(leaf));
    return p;
}

static void kqvm_uni_names_load(void) {
    if (g.loaded) {
        return;
    }
    g.blk_no = 0xFFFFFFFFu;

    char* path = kqvm_uni_names_path();
    if (path == NULL) {
        kqvm_uni_names_fail(KQVM_UNI_NAMES_NO_FILE);
        return;
    }
    uint8_t* data = NULL;
    size_t size = 0;
    int ok = pal_read_file(path, &data, &size);
    pal_free(path);
    if (!ok || data == NULL) {
        kqvm_uni_names_fail(KQVM_UNI_NAMES_NO_FILE);
        return;
    }
    g.file = data;
    g.file_size = size;

    if (size < KQVM_UNI_NAMES_HEADER || !kqvm_names_is_magic(data, KQVM_NAMES_UNI_MAGIC, 8)
            || kqvm_uni_rd32(data + 8) != KQVM_UNI_NAMES_FORMAT) {
        kqvm_uni_names_fail(KQVM_UNI_NAMES_BAD_FILE);
        return;
    }
    /* The version field is 16 NUL-padded bytes; compare as a C string so a
     * shorter version ("9.0.0") cannot prefix-match a longer one. */
    {
        char ver[17];
        memcpy(ver, data + 12, 16);
        ver[16] = '\0';
        if (strcmp(ver, KQVM_UNI_NAMES_EXPECT_VERSION) != 0) {
            kqvm_uni_names_fail(KQVM_UNI_NAMES_BAD_FILE);
            return;
        }
    }

    g.n_entries     = kqvm_uni_rd32(data + 28);
    g.n_blocks      = kqvm_uni_rd32(data + 32);
    g.perm_off      = kqvm_uni_rd32(data + 36);
    g.perm_comp_len = kqvm_uni_rd32(data + 40);
    g.perm_raw_len  = kqvm_uni_rd32(data + 44);
    g.index         = data + KQVM_UNI_NAMES_HEADER;

    /* Every offset this file hands out is used to index into it, so it is
     * validated ONCE here rather than trusted at each use: a truncated or
     * doctored file must be refused, not read past. */
    if (g.n_blocks == 0 || g.n_entries == 0
            || (uint64_t)KQVM_UNI_NAMES_HEADER + (uint64_t)g.n_blocks * KQVM_UNI_NAMES_IDXENT > size
            || (uint64_t)g.perm_off + g.perm_comp_len > size
            || g.perm_raw_len != (uint64_t)g.n_entries * 4u) {
        kqvm_uni_names_fail(KQVM_UNI_NAMES_BAD_FILE);
        return;
    }
    {
        uint32_t i;
        uint32_t prev_cp = 0;
        for (i = 0; i < g.n_blocks; i++) {
            kqvm_uni_blk_t b;
            kqvm_uni_blk_at(i, &b);
            if ((uint64_t)b.comp_off + b.comp_len > size
                    || b.raw_len == 0 || b.raw_len > (1u << 20)
                    || b.first_rec >= g.n_entries
                    || (i > 0 && b.first_cp <= prev_cp)) {
                kqvm_uni_names_fail(KQVM_UNI_NAMES_BAD_FILE);
                return;
            }
            prev_cp = b.first_cp;
        }
    }

    g.status = KQVM_UNI_NAMES_OK;
    g.loaded = 1;
}

/* Decompresses block `i` into the cache. Returns its length, or 0. */
static uint32_t kqvm_uni_names_block(uint32_t i) {
    kqvm_uni_blk_t b;
    uLongf out_len;
    if (g.blk_no == i) {
        return g.blk_len;
    }
    kqvm_uni_blk_at(i, &b);
    if (g.blk == NULL) {
        /* One buffer, sized for the largest block, reused for every block. */
        uint32_t k, max_raw = 0;
        for (k = 0; k < g.n_blocks; k++) {
            kqvm_uni_blk_t t;
            kqvm_uni_blk_at(k, &t);
            if (t.raw_len > max_raw) {
                max_raw = t.raw_len;
            }
        }
        g.blk = (uint8_t*)pal_alloc(max_raw + 1u);
        if (g.blk == NULL) {
            return 0;
        }
        g.blk_len = max_raw;
    }
    out_len = (uLongf)b.raw_len;
    if (uncompress(g.blk, &out_len, g.file + b.comp_off, (uLong)b.comp_len) != Z_OK
            || out_len != b.raw_len) {
        g.blk_no = 0xFFFFFFFFu;
        return 0;
    }
    g.blk[b.raw_len] = '\0'; /* so a malformed last record cannot run away */
    g.blk_no = i;
    g.blk_len = b.raw_len;
    return b.raw_len;
}

/* Walks the decompressed block, calling back with (record index, cp, name).
 * Records are `cp:u32 | name bytes | 0x00`. */
static int kqvm_uni_names_scan(uint32_t blk_i, uint32_t want_cp, uint32_t want_rec,
                              char* out, uint32_t* out_cp) {
    kqvm_uni_blk_t b;
    uint32_t len = kqvm_uni_names_block(blk_i);
    uint32_t p = 0, rec;
    if (len == 0) {
        return 0;
    }
    kqvm_uni_blk_at(blk_i, &b);
    rec = b.first_rec;
    while (p + 4u < len) {
        uint32_t cp = kqvm_uni_rd32(g.blk + p);
        const char* nm = (const char*)(g.blk + p + 4u);
        size_t nlen = strlen(nm);
        if (p + 4u + nlen + 1u > len) {
            return 0;
        }
        if ((out_cp == NULL && cp == want_cp) || (out_cp != NULL && rec == want_rec)) {
            if (nlen >= KQVM_UNI_NAME_MAX) {
                return 0;
            }
            memcpy(out, nm, nlen + 1u);
            if (out_cp != NULL) {
                *out_cp = cp;
            }
            return (int)nlen;
        }
        p += 4u + (uint32_t)nlen + 1u;
        rec++;
    }
    return 0;
}

int kqvm_uni_names_status(void) {
    kqvm_uni_names_load();
    return g.status;
}

size_t kqvm_uni_names_name_of(uint32_t cp, char* out) {
    uint32_t lo = 0, hi;
    kqvm_uni_names_load();
    if (g.status != KQVM_UNI_NAMES_OK) {
        return 0;
    }
    /* Last block whose first_cp <= cp. */
    hi = g.n_blocks;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2u;
        kqvm_uni_blk_t b;
        kqvm_uni_blk_at(mid, &b);
        if (b.first_cp <= cp) {
            lo = mid + 1u;
        } else {
            hi = mid;
        }
    }
    if (lo == 0) {
        return 0;
    }
    return (size_t)kqvm_uni_names_scan(lo - 1u, cp, 0, out, NULL);
}

/* Record `rec`'s name and code point, via the block index's first_rec. */
static int kqvm_uni_names_record(uint32_t rec, char* out, uint32_t* out_cp) {
    uint32_t lo = 0, hi = g.n_blocks;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2u;
        kqvm_uni_blk_t b;
        kqvm_uni_blk_at(mid, &b);
        if (b.first_rec <= rec) {
            lo = mid + 1u;
        } else {
            hi = mid;
        }
    }
    if (lo == 0) {
        return 0;
    }
    return kqvm_uni_names_scan(lo - 1u, 0, rec, out, out_cp);
}

int64_t kqvm_uni_names_cp_of(const char* name, size_t len) {
    uint32_t lo = 0, hi;
    char buf[KQVM_UNI_NAME_MAX];
    uint32_t cp = 0;

    kqvm_uni_names_load();
    if (g.status != KQVM_UNI_NAMES_OK || len == 0 || len >= KQVM_UNI_NAME_MAX) {
        return -1;
    }
    if (g.perm == NULL) {
        /* Only a lookup() needs the name-order permutation, so a program that
         * only ever calls name() never pays its 133 KB. */
        uLongf out_len = (uLongf)g.perm_raw_len;
        uint8_t* raw = (uint8_t*)pal_alloc(g.perm_raw_len);
        if (raw == NULL) {
            return -1;
        }
        if (uncompress(raw, &out_len, g.file + g.perm_off, (uLong)g.perm_comp_len) != Z_OK
                || out_len != g.perm_raw_len) {
            pal_free(raw);
            return -1;
        }
        {   /* Stored little-endian; byte-swap in place on a big-endian host. */
            uint32_t i;
            uint32_t* v = (uint32_t*)(void*)raw;
            for (i = 0; i < g.n_entries; i++) {
                v[i] = kqvm_uni_rd32(raw + (size_t)i * 4u);
            }
            g.perm = v;
        }
    }

    hi = g.n_entries;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2u;
        int nlen = kqvm_uni_names_record(g.perm[mid], buf, &cp);
        int cmp;
        if (nlen <= 0) {
            return -1;
        }
        cmp = memcmp(buf, name, ((size_t)nlen < len) ? (size_t)nlen : len);
        if (cmp == 0) {
            cmp = ((size_t)nlen < len) ? -1 : (((size_t)nlen > len) ? 1 : 0);
        }
        if (cmp < 0) {
            lo = mid + 1u;
        } else {
            hi = mid;
        }
    }
    if (lo < g.n_entries) {
        int nlen = kqvm_uni_names_record(g.perm[lo], buf, &cp);
        if (nlen > 0 && (size_t)nlen == len && memcmp(buf, name, len) == 0) {
            return (int64_t)cp;
        }
    }
    return -1;
}

void kqvm_uni_names_shutdown(void) {
    if (g.file != NULL) {
        pal_free(g.file);
    }
    if (g.perm != NULL) {
        pal_free(g.perm);
    }
    if (g.blk != NULL) {
        pal_free(g.blk);
    }
    memset(&g, 0, sizeof(g));
}

#else /* !KQVM_ENABLE_UNICODE_NAMES */

int kqvm_uni_names_status(void) { return KQVM_UNI_NAMES_NOT_BUILT; }
size_t kqvm_uni_names_name_of(uint32_t cp, char* out) { (void)cp; (void)out; return 0; }
int64_t kqvm_uni_names_cp_of(const char* name, size_t len) { (void)name; (void)len; return -1; }
void kqvm_uni_names_shutdown(void) { }

#endif /* KQVM_ENABLE_UNICODE_NAMES */
