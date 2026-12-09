/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* `unicode` (14 ids, `0x1B01`-`0x1B0E`): Unicode normalization
 * (NFC/NFD/NFKC/NFKD), code-point properties (general category, combining
 * class, name/lookup, decimal value, grapheme cluster segmentation/width) and
 * full case mappings (to_upper/to_lower, from the UCD files: see
 * unicode_table_case.c). Backed by GENERATED C tables --
 * `unicode_data/` (this directory), produced by
 * `tools/gen_unicode_tables.py` FROM CPython's `unicodedata` module
 * (Unicode 16.0.0), so results match it byte-for-byte: the SAME data
 * source, not a re-derivation from raw UCD files that could subtly
 * diverge. See that script's own top comment for the exact generation
 * methodology and how to regenerate for a newer Unicode version.
 *
 * Six generated data tables (`unicode_data/unicode_table_*.c`,
 * `unicode_tables.h`): General_Category (range-compressed, 4099
 * ranges), East_Asian_Width (range-compressed, 600 ranges),
 * Canonical_Combining_Class (sparse, 934 nonzero entries), decimal
 * digit value (sparse, 760 entries), canonical+compatibility
 * decomposition (5913 entries; the 11172 Hangul syllables are left out and
 * decompose by UAX 15's arithmetic, kqvm_uni_decompose_cp: 266 KB of data
 * saved), and 34137
 * explicit character names (everything EXCEPT the five big algorithmic
 * naming ranges -- Hangul syllables, CJK Unified/Compatibility
 * Ideographs, Egyptian hieroglyphs, Khitan Small Script, Nushu --
 * which get a tiny formula/pattern here instead of ~110k literal
 * strings). Composition exclusions (85 entries) are derived EMPIRICALLY
 * by the generator, not re-typed from CompositionExclusions.txt: for
 * every 2-code-point canonical decomposition (a, b) of some `cp`, `cp`
 * is excluded iff `unicodedata.normalize("NFC", chr(a)+chr(b)) !=
 * chr(cp)` -- self-consistent with the exact `normalize` this whole
 * generator is grounded in, by construction.
 *
 * `unicode_grapheme_lengths`/`_width` use the
 * Grapheme_Cluster_Break/Extended_Pictographic range tables of
 * `unicode_data/unicode_table_grapheme_break.c` -- UAX 29's default
 * rules (GB1-GB13) only (no Indic_Conjunct_Break/GB9c).
 *
 * The Canonical Composition Algorithm (UAX 15) needs a `(starter,
 * mark) -> composite` map built from every 2-code-point CANONICAL
 * decomposition entry not in the exclusion set -- built ONCE, lazily,
 * into `g_kqvm_uni_compose_map` (`kqvm_unicode_module_init`, same
 * lifecycle discipline as every other module-global state in this
 * codebase). One genuine special case the general table CANNOT cover:
 * Hangul composition (L+V -> LV, LV+T -> LVT) has no table entry, the
 * syllables being out of the table -- handled by the standard Hangul
 * arithmetic instead (`kqvm_uni_compose_pair`'s own first checks),
 * exactly as UAX 15 itself specifies.
 */
#include "kqvm/native.h"

#if KQVM_ENABLE_UNICODE
#include "kqvm/opcode.h"
#include "kqvm/pal.h"

#include "unicode_data/unicode_tables.h"
#include "kqvm/unicode_names.h"

#include <stdlib.h>
#include <string.h>

#define KQVM_NATIVE_ID_UNICODE_NORMALIZE 0x1B01u
#define KQVM_NATIVE_ID_UNICODE_IS_NORMALIZED 0x1B02u
#define KQVM_NATIVE_ID_UNICODE_CODE_POINTS 0x1B03u
#define KQVM_NATIVE_ID_UNICODE_CATEGORY 0x1B04u
#define KQVM_NATIVE_ID_UNICODE_COMBINING_CLASS 0x1B05u
#define KQVM_NATIVE_ID_UNICODE_NAME 0x1B06u
#define KQVM_NATIVE_ID_UNICODE_LOOKUP 0x1B07u
#define KQVM_NATIVE_ID_UNICODE_DECIMAL_VALUE 0x1B08u
#define KQVM_NATIVE_ID_UNICODE_VERSION 0x1B09u
#define KQVM_NATIVE_ID_UNICODE_GRAPHEME_LENGTHS 0x1B0Au
/* Why this exists: the two name calls report "no name" as ""/-1 and never
 * raise (the standard library's wrappers do). That leaves a user unable to
 * tell "this code point genuinely has no name" from "the data file is
 * missing" -- so unicode.kq asks this ONLY on the failure path, and turns
 * 1/2/3 into distinct messages; 0 means the names are loaded. */
#define KQVM_NATIVE_ID_UNICODE_NAMES_STATUS 0x1B0Cu
#define KQVM_NATIVE_ID_UNICODE_GRAPHEME_WIDTH 0x1B0Bu
#define KQVM_NATIVE_ID_UNICODE_TO_UPPER 0x1B0Du
#define KQVM_NATIVE_ID_UNICODE_TO_LOWER 0x1B0Eu

#define KQVM_UNI_MAX_CP 0x10FFFFu
#define KQVM_UNI_VERSION_STRING "16.0.0"

/* ---- Table binary search helpers -------------------------------------- */

/* Range table: value of the LAST entry whose start_cp <= cp. Tables always
 * start at cp 0 and cover the whole [0, 0x110000) space, so this never
 * fails to find an entry.
 */
static uint8_t kqvm_uni_lookup_range(const kqvm_uni_cat_range_t* table, size_t len, uint32_t cp) {
    size_t lo = 0, hi = len;
    while (lo + 1 < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (table[mid].start_cp <= cp) {
            lo = mid;
        } else {
            hi = mid;
        }
    }
    return table[lo].value;
}

static uint8_t kqvm_uni_lookup_sparse_u8(const kqvm_uni_sparse_u8_t* table, size_t len, uint32_t cp) {
    size_t lo = 0, hi = len;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (table[mid].cp < cp) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    if (lo < len && table[lo].cp == cp) {
        return table[lo].value;
    }
    return 0;
}

static int kqvm_uni_lookup_sparse_i8(const kqvm_uni_sparse_i8_t* table, size_t len, uint32_t cp, int not_found) {
    size_t lo = 0, hi = len;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (table[mid].cp < cp) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    if (lo < len && table[lo].cp == cp) {
        return table[lo].value;
    }
    return not_found;
}

static const kqvm_uni_decomp_entry_t* kqvm_uni_find_decomp(uint32_t cp) {
    size_t lo = 0, hi = kqvm_uni_decomp_table_len;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (kqvm_uni_decomp_table[mid].cp < cp) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    if (lo < kqvm_uni_decomp_table_len && kqvm_uni_decomp_table[lo].cp == cp) {
        return &kqvm_uni_decomp_table[lo];
    }
    return NULL;
}

static int kqvm_uni_is_comp_excluded(uint32_t cp) {
    size_t lo = 0, hi = kqvm_uni_comp_exclusions_len;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (kqvm_uni_comp_exclusions[mid] < cp) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    return lo < kqvm_uni_comp_exclusions_len && kqvm_uni_comp_exclusions[lo] == cp;
}

static uint8_t kqvm_uni_combining_class_of(uint32_t cp) {
    return kqvm_uni_lookup_sparse_u8(kqvm_uni_combining_table, kqvm_uni_combining_table_len, cp);
}

/* Category indices 5-9 are Ll,Lm,Lo,Lt,Lu and 10-12 are Mc,Me,Mn (see the
 * generator's own CATEGORIES list, alphabetical) -- "starts with M".
 */
static int kqvm_uni_category_is_mark(uint32_t cp) {
    if (cp > KQVM_UNI_MAX_CP) {
        return 0;
    }
    uint8_t idx = kqvm_uni_lookup_range(kqvm_uni_category_table, kqvm_uni_category_table_len, cp);
    return idx >= 10 && idx <= 12; /* Mc, Me, Mn */
}

static const char* const KQVM_UNI_CATEGORY_NAMES[30] = {
    "Cc", "Cf", "Cn", "Co", "Cs", "Ll", "Lm", "Lo", "Lt", "Lu", "Mc", "Me", "Mn", "Nd", "Nl",
    "No", "Pc", "Pd", "Pe", "Pf", "Pi", "Po", "Ps", "Sc", "Sk", "Sm", "So", "Zl", "Zp", "Zs",
};

/* ---- UTF-8 codec (self-contained; a Koloq string's own raw bytes are
 * already UTF-8, vm/dev 7.1) -- decode assumes well-formed input (this
 * whole codebase's own established convention, matching text_natives.c's
 * own lenient indexing elsewhere: malformed input degrades gracefully,
 * never faults).
 */
static uint32_t* kqvm_uni_utf8_decode(const uint8_t* bytes, uint32_t len, uint32_t* out_count) {
    uint32_t* out = (uint32_t*)malloc((len == 0 ? 1 : len) * sizeof(uint32_t));
    uint32_t n = 0, i = 0;
    while (i < len) {
        uint8_t b0 = bytes[i];
        uint32_t cp;
        uint32_t seq;
        if (b0 < 0x80) {
            cp = b0;
            seq = 1;
        } else if ((b0 & 0xE0) == 0xC0 && i + 1 < len) {
            cp = ((uint32_t)(b0 & 0x1F) << 6) | (bytes[i + 1] & 0x3Fu);
            seq = 2;
        } else if ((b0 & 0xF0) == 0xE0 && i + 2 < len) {
            cp = ((uint32_t)(b0 & 0x0F) << 12) | ((uint32_t)(bytes[i + 1] & 0x3Fu) << 6) | (bytes[i + 2] & 0x3Fu);
            seq = 3;
        } else if ((b0 & 0xF8) == 0xF0 && i + 3 < len) {
            cp = ((uint32_t)(b0 & 0x07) << 18) | ((uint32_t)(bytes[i + 1] & 0x3Fu) << 12) |
                 ((uint32_t)(bytes[i + 2] & 0x3Fu) << 6) | (bytes[i + 3] & 0x3Fu);
            seq = 4;
        } else {
            cp = 0xFFFDu;
            seq = 1;
        }
        out[n++] = cp;
        i += seq;
    }
    *out_count = n;
    return out;
}

static size_t kqvm_uni_utf8_encoded_len(uint32_t cp) {
    if (cp < 0x80u) return 1;
    if (cp < 0x800u) return 2;
    if (cp < 0x10000u) return 3;
    return 4;
}

static void kqvm_uni_utf8_encode_into(uint32_t cp, uint8_t* out, size_t* pos) {
    if (cp < 0x80u) {
        out[(*pos)++] = (uint8_t)cp;
    } else if (cp < 0x800u) {
        out[(*pos)++] = (uint8_t)(0xC0u | (cp >> 6));
        out[(*pos)++] = (uint8_t)(0x80u | (cp & 0x3Fu));
    } else if (cp < 0x10000u) {
        out[(*pos)++] = (uint8_t)(0xE0u | (cp >> 12));
        out[(*pos)++] = (uint8_t)(0x80u | ((cp >> 6) & 0x3Fu));
        out[(*pos)++] = (uint8_t)(0x80u | (cp & 0x3Fu));
    } else {
        out[(*pos)++] = (uint8_t)(0xF0u | (cp >> 18));
        out[(*pos)++] = (uint8_t)(0x80u | ((cp >> 12) & 0x3Fu));
        out[(*pos)++] = (uint8_t)(0x80u | ((cp >> 6) & 0x3Fu));
        out[(*pos)++] = (uint8_t)(0x80u | (cp & 0x3Fu));
    }
}

/* ---- Growable uint32 buffer -------------------------------------------- */

typedef struct {
    uint32_t* data;
    size_t len;
    size_t cap;
} kqvm_u32_buf_t;

static void kqvm_u32_buf_init(kqvm_u32_buf_t* b) {
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
}

static void kqvm_u32_buf_push(kqvm_u32_buf_t* b, uint32_t v) {
    if (b->len == b->cap) {
        size_t new_cap = (b->cap == 0) ? 16 : b->cap * 2;
        b->data = (uint32_t*)realloc(b->data, new_cap * sizeof(uint32_t));
        b->cap = new_cap;
    }
    b->data[b->len++] = v;
}

/* ---- Decomposition ------------------------------------------------------ */

/* `compat_ok`: 0 for NFD's own canonical-only decomposition (stop at a
 * compatibility entry, treat that code point as final), 1 for NFKD's own
 * full decomposition (use whichever entry exists).
 */
#define KQVM_HANGUL_SBASE 0xAC00u
#define KQVM_HANGUL_LBASE 0x1100u
#define KQVM_HANGUL_VBASE 0x1161u
#define KQVM_HANGUL_TBASE 0x11A7u
#define KQVM_HANGUL_LCOUNT 19u
#define KQVM_HANGUL_VCOUNT 21u
#define KQVM_HANGUL_TCOUNT 28u
#define KQVM_HANGUL_NCOUNT (KQVM_HANGUL_VCOUNT * KQVM_HANGUL_TCOUNT)
#define KQVM_HANGUL_SCOUNT (KQVM_HANGUL_LCOUNT * KQVM_HANGUL_NCOUNT)

static void kqvm_uni_decompose_cp(uint32_t cp, int compat_ok, kqvm_u32_buf_t* out) {
    /* A Hangul syllable decomposes by UAX 15's arithmetic (3.12): L V, or L V T. The
     * table leaves the 11 172 syllables out (266 KB of the VM's data saved);
     * their decomposition is canonical and the jamo decompose no further. */
    if (cp >= KQVM_HANGUL_SBASE && cp < KQVM_HANGUL_SBASE + KQVM_HANGUL_SCOUNT) {
        uint32_t s = cp - KQVM_HANGUL_SBASE;
        kqvm_u32_buf_push(out, KQVM_HANGUL_LBASE + s / KQVM_HANGUL_NCOUNT);
        kqvm_u32_buf_push(out, KQVM_HANGUL_VBASE + (s % KQVM_HANGUL_NCOUNT) / KQVM_HANGUL_TCOUNT);
        if (s % KQVM_HANGUL_TCOUNT != 0) {
            kqvm_u32_buf_push(out, KQVM_HANGUL_TBASE + s % KQVM_HANGUL_TCOUNT);
        }
        return;
    }
    const kqvm_uni_decomp_entry_t* e = kqvm_uni_find_decomp(cp);
    if (e == NULL || (!compat_ok && e->is_compat)) {
        kqvm_u32_buf_push(out, cp);
        return;
    }
    for (uint8_t i = 0; i < e->length; i++) {
        kqvm_uni_decompose_cp(kqvm_uni_decomp_pool[e->pool_offset + i], compat_ok, out);
    }
}

/* Canonical Ordering Algorithm (UAX 15): a maximal run of adjacent
 * nonzero-combining-class code points is stable-sorted by class --
 * implemented as bubble-sort restricted to adjacent nonzero-class pairs
 * (provably equivalent to a stable sort of each such run, and the
 * standard reference-implementation shape). O(n^2) worst case, but a
 * combining-mark run is always tiny in real text; simplicity over
 * micro-optimization for a module this narrowly used.
 */
static void kqvm_uni_canonical_order(uint32_t* cps, size_t n) {
    int changed = 1;
    while (changed) {
        changed = 0;
        for (size_t i = 0; i + 1 < n; i++) {
            uint8_t c1 = kqvm_uni_combining_class_of(cps[i]);
            uint8_t c2 = kqvm_uni_combining_class_of(cps[i + 1]);
            if (c1 != 0 && c2 != 0 && c1 > c2) {
                uint32_t tmp = cps[i];
                cps[i] = cps[i + 1];
                cps[i + 1] = tmp;
                changed = 1;
            }
        }
    }
}

/* ---- Canonical Composition Algorithm (UAX 15) -------------------------- */

typedef struct {
    uint64_t key; /* (a << 32) | b */
    uint32_t composed;
} kqvm_uni_compose_entry_t;

static kqvm_uni_compose_entry_t* g_kqvm_uni_compose_map = NULL;
static size_t g_kqvm_uni_compose_map_len = 0;

static int kqvm_uni_compose_entry_cmp(const void* a, const void* b) {
    uint64_t ka = ((const kqvm_uni_compose_entry_t*)a)->key;
    uint64_t kb = ((const kqvm_uni_compose_entry_t*)b)->key;
    if (ka < kb) return -1;
    if (ka > kb) return 1;
    return 0;
}

void kqvm_unicode_module_init(void) {
    if (g_kqvm_uni_compose_map != NULL) {
        return;
    }
    size_t cap = 0;
    for (size_t i = 0; i < kqvm_uni_decomp_table_len; i++) {
        const kqvm_uni_decomp_entry_t* e = &kqvm_uni_decomp_table[i];
        if (!e->is_compat && e->length == 2 && !kqvm_uni_is_comp_excluded(e->cp)) {
            cap++;
        }
    }
    g_kqvm_uni_compose_map = (kqvm_uni_compose_entry_t*)malloc(cap * sizeof(kqvm_uni_compose_entry_t));
    size_t n = 0;
    for (size_t i = 0; i < kqvm_uni_decomp_table_len; i++) {
        const kqvm_uni_decomp_entry_t* e = &kqvm_uni_decomp_table[i];
        if (!e->is_compat && e->length == 2 && !kqvm_uni_is_comp_excluded(e->cp)) {
            uint32_t a = kqvm_uni_decomp_pool[e->pool_offset];
            uint32_t b = kqvm_uni_decomp_pool[e->pool_offset + 1];
            g_kqvm_uni_compose_map[n].key = ((uint64_t)a << 32) | b;
            g_kqvm_uni_compose_map[n].composed = e->cp;
            n++;
        }
    }
    g_kqvm_uni_compose_map_len = n;
    qsort(g_kqvm_uni_compose_map, n, sizeof(kqvm_uni_compose_entry_t), kqvm_uni_compose_entry_cmp);
}

void kqvm_unicode_module_destroy(void) {
    free(g_kqvm_uni_compose_map);
    g_kqvm_uni_compose_map = NULL;
    g_kqvm_uni_compose_map_len = 0;
}

/* `(a, b) -> composed`: Hangul by UAX 15's arithmetic first, L+V -> LV and LV+T -> LVT (the
 * table holds no syllable: kqvm_uni_decompose_cp), then the general table-driven map.
 */
static int kqvm_uni_compose_pair(uint32_t a, uint32_t b, uint32_t* out) {
    if (a >= KQVM_HANGUL_LBASE && a < KQVM_HANGUL_LBASE + KQVM_HANGUL_LCOUNT && b >= KQVM_HANGUL_VBASE &&
        b < KQVM_HANGUL_VBASE + KQVM_HANGUL_VCOUNT) {
        *out = KQVM_HANGUL_SBASE + ((a - KQVM_HANGUL_LBASE) * KQVM_HANGUL_VCOUNT + (b - KQVM_HANGUL_VBASE)) * KQVM_HANGUL_TCOUNT;
        return 1;
    }
    if (a >= KQVM_HANGUL_SBASE && a < KQVM_HANGUL_SBASE + KQVM_HANGUL_SCOUNT &&
        (a - KQVM_HANGUL_SBASE) % KQVM_HANGUL_TCOUNT == 0 && b > KQVM_HANGUL_TBASE &&
        b < KQVM_HANGUL_TBASE + KQVM_HANGUL_TCOUNT) {
        *out = a + (b - KQVM_HANGUL_TBASE);
        return 1;
    }
    uint64_t key = ((uint64_t)a << 32) | b;
    size_t lo = 0, hi = g_kqvm_uni_compose_map_len;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (g_kqvm_uni_compose_map[mid].key < key) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    if (lo < g_kqvm_uni_compose_map_len && g_kqvm_uni_compose_map[lo].key == key) {
        *out = g_kqvm_uni_compose_map[lo].composed;
        return 1;
    }
    return 0;
}

static size_t kqvm_uni_compose(const uint32_t* in, size_t n, uint32_t* out) {
    if (n == 0) {
        return 0;
    }
    out[0] = in[0];
    size_t out_len = 1;
    size_t starter_pos = 0;
    uint8_t last_class = 0;
    for (size_t i = 1; i < n; i++) {
        uint32_t c = in[i];
        uint8_t cc = kqvm_uni_combining_class_of(c);
        uint32_t composed;
        if ((last_class == 0 || cc > last_class) && kqvm_uni_compose_pair(out[starter_pos], c, &composed)) {
            out[starter_pos] = composed;
        } else {
            out[out_len] = c;
            if (cc == 0) {
                starter_pos = out_len;
                last_class = 0;
            } else {
                last_class = cc;
            }
            out_len++;
        }
    }
    return out_len;
}

/* form: 0=NFC, 1=NFD, 2=NFKC, 3=NFKD. Caller frees `*out_cps`. */
static void kqvm_uni_normalize_cps(const uint32_t* in_cps, size_t in_n, int32_t form, uint32_t** out_cps,
                                   size_t* out_n) {
    int compat = (form == 2 || form == 3);
    kqvm_u32_buf_t buf;
    kqvm_u32_buf_init(&buf);
    for (size_t i = 0; i < in_n; i++) {
        kqvm_uni_decompose_cp(in_cps[i], compat, &buf);
    }
    kqvm_uni_canonical_order(buf.data, buf.len);
    if (form == 0 || form == 2) {
        uint32_t* composed = (uint32_t*)malloc((buf.len == 0 ? 1 : buf.len) * sizeof(uint32_t));
        size_t composed_len = kqvm_uni_compose(buf.data, buf.len, composed);
        free(buf.data);
        *out_cps = composed;
        *out_n = composed_len;
    } else {
        *out_cps = buf.data;
        *out_n = buf.len;
    }
}

/* ---- Hangul syllable name generation (UAX-standard Jamo short names,
 * the Jamo_Short_Name values the Unicode Standard's Hangul syllable
 * name algorithm composes: "HANGUL SYLLABLE " + L + V + T, an empty
 * short name adding nothing; the three tables below are in
 * Jamo index order). Only used for `unicode_name`/`unicode_lookup`'s own
 * algorithmic range -- decomposition (needed by normalize) does NOT need
 * these, since Hangul syllables carry their own literal jamo sequence in
 * the generated decomposition table already.
 */
static const char* const KQVM_HANGUL_L_NAMES[19] = {"G",  "GG", "N", "D", "DD", "R", "M", "B", "BB", "S",
                                                     "SS", "",   "J", "JJ", "C", "K", "T", "P", "H"};
static const char* const KQVM_HANGUL_V_NAMES[21] = {"A",  "AE", "YA",  "YAE", "EO", "E",  "YEO", "YE", "O", "WA", "WAE",
                                                     "OE", "YO", "U",   "WEO", "WE", "WI", "YU",  "EU", "YI", "I"};
static const char* const KQVM_HANGUL_T_NAMES[28] = {"",   "G",  "GG", "GS", "N",  "NJ", "NH", "D",  "L",  "LG",
                                                     "LM", "LB", "LS", "LT", "LP", "LH", "M",  "B",  "BS", "S",
                                                     "SS", "NG", "J",  "C",  "K",  "T",  "P",  "H"};

/* Formats "HANGUL SYLLABLE <L><V><T>" into `out` (>= 32 bytes), returns
 * the length, or 0 if `cp` isn't a precomposed Hangul syllable.
 */
static size_t kqvm_uni_hangul_name(uint32_t cp, char* out) {
    if (cp < KQVM_HANGUL_SBASE || cp >= KQVM_HANGUL_SBASE + KQVM_HANGUL_SCOUNT) {
        return 0;
    }
    uint32_t s_index = cp - KQVM_HANGUL_SBASE;
    uint32_t l = s_index / KQVM_HANGUL_NCOUNT;
    uint32_t v = (s_index % KQVM_HANGUL_NCOUNT) / KQVM_HANGUL_TCOUNT;
    uint32_t t = s_index % KQVM_HANGUL_TCOUNT;
    int n = snprintf(out, 48, "HANGUL SYLLABLE %s%s%s", KQVM_HANGUL_L_NAMES[l], KQVM_HANGUL_V_NAMES[v],
                      KQVM_HANGUL_T_NAMES[t]);
    return (n < 0) ? 0 : (size_t)n;
}

/* Reverse: "HANGUL SYLLABLE <L><V><T>" -> cp, or -1. Linear scan over the
 * tiny 19/21/28 jamo-name tables (at most 19*21*28 = 11172 combinations,
 * but each individual match is a handful of string comparisons against
 * short tables, not a scan of all Hangul syllables).
 */
static int64_t kqvm_uni_hangul_lookup(const char* name, size_t len) {
    static const char PREFIX[] = "HANGUL SYLLABLE ";
    size_t prefix_len = sizeof(PREFIX) - 1;
    if (len <= prefix_len || memcmp(name, PREFIX, prefix_len) != 0) {
        return -1;
    }
    const char* rest = name + prefix_len;
    size_t rest_len = len - prefix_len;
    for (uint32_t l = 0; l < KQVM_HANGUL_LCOUNT; l++) {
        size_t llen = strlen(KQVM_HANGUL_L_NAMES[l]);
        if (llen > rest_len || memcmp(rest, KQVM_HANGUL_L_NAMES[l], llen) != 0) {
            continue;
        }
        for (uint32_t v = 0; v < KQVM_HANGUL_VCOUNT; v++) {
            size_t vlen = strlen(KQVM_HANGUL_V_NAMES[v]);
            if (llen + vlen > rest_len || memcmp(rest + llen, KQVM_HANGUL_V_NAMES[v], vlen) != 0) {
                continue;
            }
            for (uint32_t t = 0; t < KQVM_HANGUL_TCOUNT; t++) {
                size_t tlen = strlen(KQVM_HANGUL_T_NAMES[t]);
                if (llen + vlen + tlen == rest_len && memcmp(rest + llen + vlen, KQVM_HANGUL_T_NAMES[t], tlen) == 0) {
                    return (int64_t)(KQVM_HANGUL_SBASE + l * KQVM_HANGUL_NCOUNT + v * KQVM_HANGUL_TCOUNT + t);
                }
            }
        }
    }
    return -1;
}

/* ---- CJK/Egyptian/Khitan/Nushu algorithmic name ranges (pattern:
 * "<PREFIX>-<HEX>", hex == cp, matching this whole file's own top
 * comment). Table order matches the generator's own detection order,
 * cosmetic only.
 */
typedef struct {
    uint32_t lo, hi;
    const char* prefix;
} kqvm_uni_algo_range_t;

static const kqvm_uni_algo_range_t KQVM_UNI_ALGO_RANGES[] = {
    {0x4E00u, 0x9FFFu, "CJK UNIFIED IDEOGRAPH-"},     {0x3400u, 0x4DBFu, "CJK UNIFIED IDEOGRAPH-"},
    {0x20000u, 0x2A6DFu, "CJK UNIFIED IDEOGRAPH-"},   {0x2A700u, 0x2B73Fu, "CJK UNIFIED IDEOGRAPH-"},
    {0x2B740u, 0x2B81Fu, "CJK UNIFIED IDEOGRAPH-"},   {0x2B820u, 0x2CEAFu, "CJK UNIFIED IDEOGRAPH-"},
    {0x2CEB0u, 0x2EBEFu, "CJK UNIFIED IDEOGRAPH-"},   {0x30000u, 0x3134Fu, "CJK UNIFIED IDEOGRAPH-"},
    {0x31350u, 0x323AFu, "CJK UNIFIED IDEOGRAPH-"},   {0xF900u, 0xFAFFu, "CJK COMPATIBILITY IDEOGRAPH-"},
    {0x2F800u, 0x2FA1Fu, "CJK COMPATIBILITY IDEOGRAPH-"}, {0x13000u, 0x1342Fu, "EGYPTIAN HIEROGLYPH-"},
    {0x13460u, 0x143FAu, "EGYPTIAN HIEROGLYPH-"},     {0x18B00u, 0x18CD5u, "KHITAN SMALL SCRIPT CHARACTER-"},
    {0x1B170u, 0x1B2FBu, "NUSHU CHARACTER-"},
};
#define KQVM_UNI_ALGO_RANGES_LEN (sizeof(KQVM_UNI_ALGO_RANGES) / sizeof(KQVM_UNI_ALGO_RANGES[0]))

/* Formats "<PREFIX>-<HEX>" for `cp` if it falls in a known algorithmic
 * range (checked against the CATEGORY table too -- an unassigned hole
 * WITHIN a wide algorithmic block, e.g. an unassigned CJK code point,
 * has no name at all: assignment is checked per code point
 * rather than by a blind range membership test).
 * Returns the length written to `out` (>= 48 bytes), or 0.
 */
static size_t kqvm_uni_algorithmic_name(uint32_t cp, char* out) {
    size_t hn = kqvm_uni_hangul_name(cp, out);
    if (hn > 0) {
        return hn;
    }
    if (cp > KQVM_UNI_MAX_CP) {
        return 0;
    }
    uint8_t cat = kqvm_uni_lookup_range(kqvm_uni_category_table, kqvm_uni_category_table_len, cp);
    if (cat == 2 /* Cn: unassigned */) {
        return 0;
    }
    for (size_t i = 0; i < KQVM_UNI_ALGO_RANGES_LEN; i++) {
        if (cp >= KQVM_UNI_ALGO_RANGES[i].lo && cp <= KQVM_UNI_ALGO_RANGES[i].hi) {
            int n = snprintf(out, 48, "%s%04X", KQVM_UNI_ALGO_RANGES[i].prefix, cp);
            return (n < 0) ? 0 : (size_t)n;
        }
    }
    return 0;
}

/* Reverse of the above -- "<PREFIX>-<HEX>" -> cp, or -1. */
static int64_t kqvm_uni_algorithmic_lookup(const char* name, size_t len) {
    int64_t hangul = kqvm_uni_hangul_lookup(name, len);
    if (hangul >= 0) {
        return hangul;
    }
    for (size_t i = 0; i < KQVM_UNI_ALGO_RANGES_LEN; i++) {
        size_t plen = strlen(KQVM_UNI_ALGO_RANGES[i].prefix);
        if (len <= plen || memcmp(name, KQVM_UNI_ALGO_RANGES[i].prefix, plen) != 0) {
            continue;
        }
        char hex[16];
        size_t hexlen = len - plen;
        if (hexlen == 0 || hexlen >= sizeof(hex)) {
            continue;
        }
        memcpy(hex, name + plen, hexlen);
        hex[hexlen] = '\0';
        char* endp = NULL;
        unsigned long v = strtoul(hex, &endp, 16);
        if (endp != hex && *endp == '\0' && v <= KQVM_UNI_MAX_CP && v >= KQVM_UNI_ALGO_RANGES[i].lo &&
            v <= KQVM_UNI_ALGO_RANGES[i].hi) {
            return (int64_t)v;
        }
    }
    return -1;
}

/* The two name searches live in src/native/unicode_names.c, reading an
 * external file rather than tables linked into the binary (by code point,
 * by name order, and a name pool) --
 * see include/kqvm/unicode_names.h for the why and the measurements.
 */

/* ---- Grapheme cluster break (UAX 29 default rules) --------------------
 * Each code point's break class, the cluster lengths and their display
 * width -- see this file's own top comment on the range tables themselves.
 */
typedef struct {
    uint32_t start_cp, end_cp;
} kqvm_gb_range_t;
#include "unicode_data/unicode_table_grapheme_break.c"

static int kqvm_gb_in_ranges(uint32_t cp, const kqvm_gb_range_t* ranges, size_t len) {
    size_t lo = 0, hi = len;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (cp < ranges[mid].start_cp) {
            hi = mid;
        } else if (cp > ranges[mid].end_cp) {
            lo = mid + 1;
        } else {
            return 1;
        }
    }
    return 0;
}

static int kqvm_gb_is_extended_pictographic(uint32_t cp) {
    return kqvm_gb_in_ranges(cp, kqvm_gb_extended_pictographic, kqvm_gb_extended_pictographic_len);
}

#define KQVM_GB_CLS_OTHER 0
#define KQVM_GB_CLS_CR 1
#define KQVM_GB_CLS_LF 2
#define KQVM_GB_CLS_CONTROL 3
#define KQVM_GB_CLS_EXTEND 4
#define KQVM_GB_CLS_ZWJ 5
#define KQVM_GB_CLS_RI 6
#define KQVM_GB_CLS_PREPEND 7
#define KQVM_GB_CLS_SPACING_MARK 8
#define KQVM_GB_CLS_L 9
#define KQVM_GB_CLS_V 10
#define KQVM_GB_CLS_T 11
#define KQVM_GB_CLS_LV 12
#define KQVM_GB_CLS_LVT 13

#define KQVM_GB_CR 0x000Du
#define KQVM_GB_LF 0x000Au
#define KQVM_GB_ZWJ 0x200Du
#define KQVM_GB_RI_START 0x1F1E6u
#define KQVM_GB_RI_END 0x1F1FFu
#define KQVM_VS15 0xFE0Eu
#define KQVM_VS16 0xFE0Fu

static int kqvm_gb_hangul_class(uint32_t cp) {
    if (cp >= KQVM_HANGUL_SBASE && cp < KQVM_HANGUL_SBASE + KQVM_HANGUL_SCOUNT) {
        if ((cp - KQVM_HANGUL_SBASE) % KQVM_HANGUL_TCOUNT == 0) {
            return KQVM_GB_CLS_LV;
        }
        return KQVM_GB_CLS_LVT;
    }
    return -1;
}

static int kqvm_gb_class(uint32_t cp) {
    if (cp == KQVM_GB_CR) return KQVM_GB_CLS_CR;
    if (cp == KQVM_GB_LF) return KQVM_GB_CLS_LF;
    if (cp == KQVM_GB_ZWJ) return KQVM_GB_CLS_ZWJ;
    if (cp >= KQVM_GB_RI_START && cp <= KQVM_GB_RI_END) return KQVM_GB_CLS_RI;
    int hangul = kqvm_gb_hangul_class(cp);
    if (hangul >= 0) return hangul;
    if (kqvm_gb_in_ranges(cp, kqvm_gb_gb_l, kqvm_gb_gb_l_len)) return KQVM_GB_CLS_L;
    if (kqvm_gb_in_ranges(cp, kqvm_gb_gb_v, kqvm_gb_gb_v_len)) return KQVM_GB_CLS_V;
    if (kqvm_gb_in_ranges(cp, kqvm_gb_gb_t, kqvm_gb_gb_t_len)) return KQVM_GB_CLS_T;
    if (kqvm_gb_in_ranges(cp, kqvm_gb_gb_control, kqvm_gb_gb_control_len)) return KQVM_GB_CLS_CONTROL;
    if (kqvm_gb_in_ranges(cp, kqvm_gb_gb_prepend, kqvm_gb_gb_prepend_len)) return KQVM_GB_CLS_PREPEND;
    if (kqvm_gb_in_ranges(cp, kqvm_gb_gb_extend, kqvm_gb_gb_extend_len)) return KQVM_GB_CLS_EXTEND;
    if (kqvm_gb_in_ranges(cp, kqvm_gb_gb_spacing_mark, kqvm_gb_gb_spacing_mark_len)) return KQVM_GB_CLS_SPACING_MARK;
    return KQVM_GB_CLS_OTHER;
}

/* Splits `cps[0..n)` into extended grapheme clusters, appending each
 * cluster's own code-point length to `out`.
 */
static void kqvm_gb_cluster_lengths(const uint32_t* cps, size_t n, kqvm_u32_buf_t* out) {
    if (n == 0) {
        return;
    }
    int* classes = (int*)malloc(n * sizeof(int));
    for (size_t i = 0; i < n; i++) {
        classes[i] = kqvm_gb_class(cps[i]);
    }
    size_t cluster_start = 0;
    int pictographic_open = kqvm_gb_is_extended_pictographic(cps[0]);
    int ri_run = (classes[0] == KQVM_GB_CLS_RI) ? 1 : 0;
    for (size_t i = 1; i < n; i++) {
        int prev_cls = classes[i - 1];
        int cur_cls = classes[i];
        uint32_t cur_cp = cps[i];
        int no_break;
        if (prev_cls == KQVM_GB_CLS_CR && cur_cls == KQVM_GB_CLS_LF) {
            no_break = 1; /* GB3 */
        } else if (prev_cls == KQVM_GB_CLS_CR || prev_cls == KQVM_GB_CLS_LF || prev_cls == KQVM_GB_CLS_CONTROL ||
                   cur_cls == KQVM_GB_CLS_CR || cur_cls == KQVM_GB_CLS_LF || cur_cls == KQVM_GB_CLS_CONTROL) {
            no_break = 0; /* GB4, GB5 */
        } else if (prev_cls == KQVM_GB_CLS_L &&
                   (cur_cls == KQVM_GB_CLS_L || cur_cls == KQVM_GB_CLS_V || cur_cls == KQVM_GB_CLS_LV ||
                    cur_cls == KQVM_GB_CLS_LVT)) {
            no_break = 1; /* GB6 */
        } else if ((prev_cls == KQVM_GB_CLS_LV || prev_cls == KQVM_GB_CLS_V) &&
                   (cur_cls == KQVM_GB_CLS_V || cur_cls == KQVM_GB_CLS_T)) {
            no_break = 1; /* GB7 */
        } else if ((prev_cls == KQVM_GB_CLS_LVT || prev_cls == KQVM_GB_CLS_T) && cur_cls == KQVM_GB_CLS_T) {
            no_break = 1; /* GB8 */
        } else if (cur_cls == KQVM_GB_CLS_EXTEND || cur_cls == KQVM_GB_CLS_ZWJ) {
            no_break = 1; /* GB9 */
        } else if (cur_cls == KQVM_GB_CLS_SPACING_MARK) {
            no_break = 1; /* GB9a */
        } else if (prev_cls == KQVM_GB_CLS_PREPEND) {
            no_break = 1; /* GB9b */
        } else if (prev_cls == KQVM_GB_CLS_ZWJ && pictographic_open && kqvm_gb_is_extended_pictographic(cur_cp)) {
            no_break = 1; /* GB11 */
        } else if (prev_cls == KQVM_GB_CLS_RI && cur_cls == KQVM_GB_CLS_RI && (ri_run % 2 == 1)) {
            no_break = 1; /* GB12/GB13 */
        } else {
            no_break = 0; /* GB999 */
        }

        if (no_break) {
            if (cur_cls != KQVM_GB_CLS_EXTEND && cur_cls != KQVM_GB_CLS_ZWJ) {
                pictographic_open = kqvm_gb_is_extended_pictographic(cur_cp);
            }
            ri_run = (cur_cls == KQVM_GB_CLS_RI) ? ri_run + 1 : 0;
        } else {
            kqvm_u32_buf_push(out, (uint32_t)(i - cluster_start));
            cluster_start = i;
            pictographic_open = kqvm_gb_is_extended_pictographic(cur_cp);
            ri_run = (cur_cls == KQVM_GB_CLS_RI) ? 1 : 0;
        }
    }
    kqvm_u32_buf_push(out, (uint32_t)(n - cluster_start));
    free(classes);
}

static int32_t kqvm_uni_base_char_width(uint32_t cp) {
    if (cp < 32 || (cp >= 127 && cp < 160)) {
        return 0;
    }
    if (kqvm_uni_category_is_mark(cp) || cp == 0x200Bu || cp == 0x200Cu || cp == 0x200Du || cp == 0xFEFFu) {
        return 0;
    }
    if (cp > KQVM_UNI_MAX_CP) {
        return 1;
    }
    uint8_t w = kqvm_uni_lookup_range(kqvm_uni_width_table, kqvm_uni_width_table_len, cp);
    return (w == 1 /* F */ || w == 5 /* W */) ? 2 : 1;
}

static int32_t kqvm_uni_grapheme_width(const uint32_t* cps, size_t n) {
    if (n == 0) {
        return 0;
    }
    if (n == 1) {
        return kqvm_uni_base_char_width(cps[0]);
    }
    int has_vs16 = 0, has_vs15 = 0, has_pictographic = 0;
    for (size_t i = 0; i < n; i++) {
        if (cps[i] == KQVM_VS16) has_vs16 = 1;
        if (cps[i] == KQVM_VS15) has_vs15 = 1;
        if (kqvm_gb_is_extended_pictographic(cps[i])) has_pictographic = 1;
    }
    if (has_vs16 && !has_vs15) {
        return 2;
    }
    if (has_pictographic) {
        return 2;
    }
    if (n == 2 && cps[0] >= KQVM_GB_RI_START && cps[0] <= KQVM_GB_RI_END && cps[1] >= KQVM_GB_RI_START &&
        cps[1] <= KQVM_GB_RI_END) {
        return 2;
    }
    return kqvm_uni_base_char_width(cps[0]);
}

/* ---- Marshaling helpers (mirrors every other native module's own) ------ */

static int kqvm_uni_read_string(kqvm_cpu_t* cpu, size_t offset, size_t* out_delta, const uint8_t** out_bytes,
                                uint32_t* out_len) {
    kqvm_val_t v = kqvm_native_read_stack(cpu, offset, out_delta);
    if (v.tag != KQVM_TYPE_STRING) {
        return 0;
    }
    *out_bytes = kqvm_string_bytes(cpu->mem, v.as.u64, out_len);
    return 1;
}

static void kqvm_uni_write_string(kqvm_cpu_t* cpu, size_t delta, const char* text, size_t len) {
    uint64_t addr = kqvm_cpu_alloc_string_result(cpu, text, len);
    kqvm_native_write_stack(cpu, delta, kqvm_val_address(KQVM_TYPE_STRING, addr));
}

static void kqvm_uni_write_int32_array(kqvm_cpu_t* cpu, size_t delta, const uint32_t* values, size_t count) {
    kqvm_type_id_t array_type;
    kqvm_val_t result;
    if (!kqvm_find_dynamic_array_type(cpu->rtti, KQVM_TYPE_INT32, &array_type) ||
        !kqvm_array_create(cpu, array_type, (uint32_t)count, (uint32_t)count, 1, &result)) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return;
    }
    if (count > 0) {
        kqvm_array_view_t view;
        kqvm_array_load(cpu, result.as.u64, &view);
        int32_t* dst = (int32_t*)kqvm_mem_ptr(cpu->mem, view.elements_off);
        for (size_t i = 0; i < count; i++) {
            dst[i] = (int32_t)values[i];
        }
    }
    kqvm_native_write_stack(cpu, delta, result);
}

/* ---- Natives ------------------------------------------------------------ */

static int kqvm_native_unicode_normalize(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t form_v = kqvm_native_read_stack(cpu, 0, &d0);
    size_t d1;
    const uint8_t* bytes;
    uint32_t len;
    if (!kqvm_uni_read_string(cpu, d0, &d1, &bytes, &len)) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    size_t delta = d0 + d1;

    uint32_t in_count;
    uint32_t* in_cps = kqvm_uni_utf8_decode(bytes, len, &in_count);
    uint32_t* out_cps;
    size_t out_count;
    kqvm_uni_normalize_cps(in_cps, in_count, (int32_t)form_v.as.i64, &out_cps, &out_count);
    free(in_cps);

    size_t total = 0;
    for (size_t i = 0; i < out_count; i++) {
        total += kqvm_uni_utf8_encoded_len(out_cps[i]);
    }
    char* text = (char*)malloc(total == 0 ? 1 : total);
    size_t pos = 0;
    for (size_t i = 0; i < out_count; i++) {
        kqvm_uni_utf8_encode_into(out_cps[i], (uint8_t*)text, &pos);
    }
    free(out_cps);

    kqvm_uni_write_string(cpu, delta, text, total);
    free(text);
    return 1;
}

static int kqvm_native_unicode_is_normalized(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t form_v = kqvm_native_read_stack(cpu, 0, &d0);
    size_t d1;
    const uint8_t* bytes;
    uint32_t len;
    if (!kqvm_uni_read_string(cpu, d0, &d1, &bytes, &len)) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    size_t delta = d0 + d1;

    uint32_t in_count;
    uint32_t* in_cps = kqvm_uni_utf8_decode(bytes, len, &in_count);
    uint32_t* out_cps;
    size_t out_count;
    kqvm_uni_normalize_cps(in_cps, in_count, (int32_t)form_v.as.i64, &out_cps, &out_count);

    int equal = (in_count == out_count);
    if (equal) {
        for (uint32_t i = 0; i < in_count; i++) {
            if (in_cps[i] != out_cps[i]) {
                equal = 0;
                break;
            }
        }
    }
    free(in_cps);
    free(out_cps);
    kqvm_native_write_stack(cpu, delta, kqvm_val_bool(equal));
    return 1;
}

static int kqvm_native_unicode_code_points(kqvm_cpu_t* cpu) {
    size_t d0;
    const uint8_t* bytes;
    uint32_t len;
    if (!kqvm_uni_read_string(cpu, 0, &d0, &bytes, &len)) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    uint32_t count;
    uint32_t* cps = kqvm_uni_utf8_decode(bytes, len, &count);
    kqvm_uni_write_int32_array(cpu, d0, cps, count);
    free(cps);
    return 1;
}

static int kqvm_native_unicode_category(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t cp_v = kqvm_native_read_stack(cpu, 0, &d0);
    uint32_t cp = (uint32_t)cp_v.as.i64;
    const char* name = "Cn";
    if (cp_v.as.i64 >= 0 && cp <= KQVM_UNI_MAX_CP) {
        uint8_t idx = kqvm_uni_lookup_range(kqvm_uni_category_table, kqvm_uni_category_table_len, cp);
        name = KQVM_UNI_CATEGORY_NAMES[idx];
    }
    kqvm_uni_write_string(cpu, d0, name, strlen(name));
    return 1;
}

static int kqvm_native_unicode_combining_class(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t cp_v = kqvm_native_read_stack(cpu, 0, &d0);
    int32_t cls = 0;
    if (cp_v.as.i64 >= 0 && (uint32_t)cp_v.as.i64 <= KQVM_UNI_MAX_CP) {
        cls = kqvm_uni_combining_class_of((uint32_t)cp_v.as.i64);
    }
    kqvm_native_write_stack(cpu, d0, kqvm_val_i64(KQVM_TYPE_INT32, cls));
    return 1;
}

static int kqvm_native_unicode_name(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t cp_v = kqvm_native_read_stack(cpu, 0, &d0);
    char buf[48];
    if (cp_v.as.i64 >= 0 && (uint32_t)cp_v.as.i64 <= KQVM_UNI_MAX_CP) {
        uint32_t cp = (uint32_t)cp_v.as.i64;
        size_t n = kqvm_uni_algorithmic_name(cp, buf);
        if (n > 0) {
            kqvm_uni_write_string(cpu, d0, buf, n);
            return 1;
        }
        char name[KQVM_UNI_NAME_MAX];
        size_t nlen = kqvm_uni_names_name_of(cp, name);
        if (nlen > 0) {
            kqvm_uni_write_string(cpu, d0, name, nlen);
            return 1;
        }
    }
    kqvm_uni_write_string(cpu, d0, "", 0);
    return 1;
}

static int kqvm_native_unicode_lookup(kqvm_cpu_t* cpu) {
    size_t d0;
    const uint8_t* bytes;
    uint32_t len;
    if (!kqvm_uni_read_string(cpu, 0, &d0, &bytes, &len)) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    int64_t cp = -1;
    if (len > 0 && len < 256) {
        cp = kqvm_uni_algorithmic_lookup((const char*)bytes, len);
        if (cp < 0) {
            cp = kqvm_uni_names_cp_of((const char*)bytes, len);
        }
    }
    kqvm_native_write_stack(cpu, d0, kqvm_val_i64(KQVM_TYPE_INT32, (int32_t)cp));
    return 1;
}

static int kqvm_native_unicode_decimal_value(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t cp_v = kqvm_native_read_stack(cpu, 0, &d0);
    int32_t value = -1;
    if (cp_v.as.i64 >= 0 && (uint32_t)cp_v.as.i64 <= KQVM_UNI_MAX_CP) {
        value = kqvm_uni_lookup_sparse_i8(kqvm_uni_decimal_table, kqvm_uni_decimal_table_len, (uint32_t)cp_v.as.i64, -1);
    }
    kqvm_native_write_stack(cpu, d0, kqvm_val_i64(KQVM_TYPE_INT32, value));
    return 1;
}

static int kqvm_native_unicode_names_status(kqvm_cpu_t* cpu) {
    kqvm_native_write_stack(cpu, 0, kqvm_val_i64(KQVM_TYPE_INT32, (int32_t)kqvm_uni_names_status()));
    return 1;
}

static int kqvm_native_unicode_version(kqvm_cpu_t* cpu) {
    kqvm_uni_write_string(cpu, 0, KQVM_UNI_VERSION_STRING, strlen(KQVM_UNI_VERSION_STRING));
    return 1;
}

static int kqvm_native_unicode_grapheme_lengths(kqvm_cpu_t* cpu) {
    size_t d0;
    const uint8_t* bytes;
    uint32_t len;
    if (!kqvm_uni_read_string(cpu, 0, &d0, &bytes, &len)) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    uint32_t count;
    uint32_t* cps = kqvm_uni_utf8_decode(bytes, len, &count);
    kqvm_u32_buf_t lengths;
    kqvm_u32_buf_init(&lengths);
    kqvm_gb_cluster_lengths(cps, count, &lengths);
    free(cps);
    kqvm_uni_write_int32_array(cpu, d0, lengths.data, lengths.len);
    free(lengths.data);
    return 1;
}

static int kqvm_native_unicode_grapheme_width(kqvm_cpu_t* cpu) {
    size_t d0;
    const uint8_t* bytes;
    uint32_t len;
    if (!kqvm_uni_read_string(cpu, 0, &d0, &bytes, &len)) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    uint32_t count;
    uint32_t* cps = kqvm_uni_utf8_decode(bytes, len, &count);
    int32_t width = kqvm_uni_grapheme_width(cps, count);
    free(cps);
    kqvm_native_write_stack(cpu, d0, kqvm_val_i64(KQVM_TYPE_INT32, width));
    return 1;
}

/* The full case mapping of `cp` in `table` (unicode_table_case.c): the entry's
 * code points, or `cp` itself when it has none. */
static const kqvm_uni_case_entry_t* kqvm_uni_find_case(const kqvm_uni_case_entry_t* table, size_t len, uint32_t cp) {
    size_t lo = 0, hi = len;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (table[mid].cp < cp) {
            lo = mid + 1;
        } else if (table[mid].cp > cp) {
            hi = mid;
        } else {
            return &table[mid];
        }
    }
    return NULL;
}

/* to_upper / to_lower: each code point replaced by its full mapping (one code
 * point at a time: no context-dependent rule such as the final sigma). */
static int kqvm_native_unicode_case(kqvm_cpu_t* cpu, const kqvm_uni_case_entry_t* table, size_t table_len) {
    size_t d0;
    const uint8_t* bytes;
    uint32_t len;
    if (!kqvm_uni_read_string(cpu, 0, &d0, &bytes, &len)) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    uint32_t count;
    uint32_t* cps = kqvm_uni_utf8_decode(bytes, len, &count);
    kqvm_u32_buf_t out;
    kqvm_u32_buf_init(&out);
    for (uint32_t i = 0; i < count; i++) {
        const kqvm_uni_case_entry_t* e = kqvm_uni_find_case(table, table_len, cps[i]);
        if (e == NULL) {
            kqvm_u32_buf_push(&out, cps[i]);
        } else {
            for (uint8_t k = 0; k < e->length; k++) {
                kqvm_u32_buf_push(&out, kqvm_uni_case_pool[e->pool_offset + k]);
            }
        }
    }
    free(cps);
    size_t total = 0;
    for (size_t i = 0; i < out.len; i++) {
        total += kqvm_uni_utf8_encoded_len(out.data[i]);
    }
    char* text = (char*)malloc(total == 0 ? 1 : total);
    size_t pos = 0;
    for (size_t i = 0; i < out.len; i++) {
        kqvm_uni_utf8_encode_into(out.data[i], (uint8_t*)text, &pos);
    }
    free(out.data);
    kqvm_uni_write_string(cpu, d0, text, total);
    free(text);
    return 1;
}

int kqvm_native_dispatch_unicode(kqvm_cpu_t* cpu, uint32_t native_id) {
    switch (native_id) {
        case KQVM_NATIVE_ID_UNICODE_NORMALIZE: return kqvm_native_unicode_normalize(cpu);
        case KQVM_NATIVE_ID_UNICODE_IS_NORMALIZED: return kqvm_native_unicode_is_normalized(cpu);
        case KQVM_NATIVE_ID_UNICODE_CODE_POINTS: return kqvm_native_unicode_code_points(cpu);
        case KQVM_NATIVE_ID_UNICODE_CATEGORY: return kqvm_native_unicode_category(cpu);
        case KQVM_NATIVE_ID_UNICODE_COMBINING_CLASS: return kqvm_native_unicode_combining_class(cpu);
        case KQVM_NATIVE_ID_UNICODE_NAME: return kqvm_native_unicode_name(cpu);
        case KQVM_NATIVE_ID_UNICODE_LOOKUP: return kqvm_native_unicode_lookup(cpu);
        case KQVM_NATIVE_ID_UNICODE_DECIMAL_VALUE: return kqvm_native_unicode_decimal_value(cpu);
        case KQVM_NATIVE_ID_UNICODE_VERSION: return kqvm_native_unicode_version(cpu);
        case KQVM_NATIVE_ID_UNICODE_NAMES_STATUS: return kqvm_native_unicode_names_status(cpu);
        case KQVM_NATIVE_ID_UNICODE_GRAPHEME_LENGTHS: return kqvm_native_unicode_grapheme_lengths(cpu);
        case KQVM_NATIVE_ID_UNICODE_GRAPHEME_WIDTH: return kqvm_native_unicode_grapheme_width(cpu);
        case KQVM_NATIVE_ID_UNICODE_TO_UPPER:
            return kqvm_native_unicode_case(cpu, kqvm_uni_upper_table, kqvm_uni_upper_table_len);
        case KQVM_NATIVE_ID_UNICODE_TO_LOWER:
            return kqvm_native_unicode_case(cpu, kqvm_uni_lower_table, kqvm_uni_lower_table_len);
        default:
            cpu->fault_opcode = KQVM_OP_CALLN;
            cpu->status = KQVM_STATUS_FAULTED;
            return 0;
    }
}
#endif /* KQVM_ENABLE_UNICODE */
