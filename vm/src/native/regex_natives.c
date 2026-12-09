/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* `regex` (8 ids, `0x1301`-`0x1308`) -- the first Tier 2 module, and the
 * first native module in this VM backed by a third-party library.
 *
 * The module's semantics are those of PYTHON'S `re`, not of RE2
 * (doc/lang/guide/59-regex.md), implemented here with PCRE2 -- both are
 * backtracking engines whose syntax is a superset of RE2's. But
 * "backtracking like Python" is not the same as "Python",
 * and four differences had to be handled rather than inherited. Each was
 * MEASURED against libpcre2-8 before being coded around, not assumed:
 *
 *   1. PCRE2 reports BYTE offsets; a Koloq string is indexed in CODE
 *      POINTS, and `regex_find`'s result is fed straight into
 *      `text.substring(start, end)` by regex.kq. Verified: matching "b"
 *      in "eeb" (e-acute twice, 2 bytes each) reports [4,5); the answer
 *      Koloq needs is [2,3). Every bound this file returns therefore goes
 *      through kqvm_utf8_codepoint_count, and the `pos` argument goes the
 *      other way through kqvm_utf8_byte_offset.
 *
 *   2. `\d`/`\w`/`\b` are Unicode-aware in Python 3 for `str` patterns,
 *      unconditionally. PCRE2 is ASCII-only unless told otherwise.
 *      Verified: `\d` against U+0660 (Arabic-Indic zero) does not match
 *      under PCRE2_UTF alone, and does match with PCRE2_UCP. So UCP is
 *      not optional here -- it is what makes the flag `RegexFlags.UNICODE`
 *      the no-op the module documents it as, instead of a silent
 *      behaviour difference on every non-ASCII digit.
 *
 *   3. `regex_replace` takes a PYTHON `re.sub` template (`\1`, `\g<name>`,
 *      `\g<1>`, `\\`). pcre2_substitute speaks `$1`/`${name}` instead, and
 *      -- worse than erroring -- it passes an unrecognised `\1` through
 *      LITERALLY and still reports success: substituting "\2:\1" over
 *      "bob@example" returns the string "\2:\1". A silently wrong answer
 *      is the one outcome this port cannot ship, so pcre2_substitute is
 *      not used at all; the template is expanded here, over the ovector
 *      of a plain pcre2_match loop.
 *
 *   4. `regex_split` must reproduce Python's re.split, which INTERLEAVES
 *      the captured groups between the segments when the pattern has any
 *      (a group that did not participate yields ""). PCRE2 has no split
 *      at all, so this is implemented over the same match loop.
 *
 * Known, accepted divergence in the permissive direction: PCRE2 compiles
 * a few constructs Python's `re` rejects -- backtracking-control verbs
 * (`(*ACCEPT)`) and conditional groups (`(?(1)a|b)`) are the two that
 * were checked. A pattern using one gets a handle here where a strict
 * `re` gives -1. Not worth a syntax pre-validator: the failure is
 * that a program which SHOULD throw does not, on patterns no Koloq
 * program in the corpus writes. (Atomic groups `(?>...)` and possessive
 * quantifiers `a++`, the usual suspects, are part of the `re` dialect
 * too, so they are no divergence.)
 *
 * Failure handling is uniformly SOFT:
 * a native in this VM cannot raise a Koloq-visible exception, so an
 * invalid pattern yields the handle -1 (regex.kq turns that into a
 * throw), an unknown handle yields the empty/false/unchanged answer, and
 * a malformed replacement template returns the original text rather than
 * faulting the VM.
 */

#include "kqvm/native.h"

#if KQVM_ENABLE_REGEX

#include <stdlib.h>
#include <string.h>

#define PCRE2_CODE_UNIT_WIDTH 8
#include <pcre2.h>

#include "kqvm/cpu.h"
#include "kqvm/memory.h"
#include "kqvm/opcode.h"
#include "kqvm/pal.h"
#include "kqvm/rtti.h"

/* Koloq-side flag bits (regex.kq's RegexFlags): the values regex.kq
 * passes, bit for bit. UNICODE (0x10) is accepted and
 * ignored: PCRE2_UCP is on unconditionally, see note 2 above.
 */
#define KQVM_REGEX_FLAG_IGNORE_CASE 0x01u
#define KQVM_REGEX_FLAG_MULTILINE   0x02u
#define KQVM_REGEX_FLAG_DOTALL      0x04u
#define KQVM_REGEX_FLAG_IGNORE_WS   0x08u

/* ---- Handle table -------------------------------------------------------
 * 1-based dense handles. A compiled pattern is immutable and shared by every
 * actor ("compile once, reuse everywhere"), and nothing tells the VM when a
 * Regex object dies (no finaliser): a table of every compile would grow
 * without end -- about 0.27 KB per compile. The table is therefore a cache:
 * compiling a pattern with the same flags again answers the handle it already
 * has, so it grows with the distinct patterns a program compiles, not with
 * its compiles.
 *
 * The mutex guards the table and its index. A reader copies its slot under it
 * (kqvm_regex_get): the slot array moves when it grows, so an unlocked read
 * while another actor compiles could go through a freed array. A
 * stored code is never freed while the VM runs (`regex_free` leaves a cached
 * pattern alone: another Regex may hold the same handle).
 */
typedef struct kqvm_regex_slot {
    pcre2_code* code;
    uint32_t group_count; /* capture groups, excluding group 0 */
    uint32_t flags;       /* the Koloq flags it was compiled with (the cache's key, with the pattern) */
    uint8_t* pattern;     /* a copy of the pattern's bytes */
    uint32_t pattern_len;
    uint64_t hash;
} kqvm_regex_slot_t;

static pal_mutex_t* g_kqvm_regex_mutex = NULL;
static kqvm_regex_slot_t* g_kqvm_regex_slots = NULL;
static size_t g_kqvm_regex_slot_count = 0;
static size_t g_kqvm_regex_slot_capacity = 0;
static uint32_t* g_kqvm_regex_index = NULL;   /* open addressing: a handle, 0 for empty */
static size_t g_kqvm_regex_index_size = 0;    /* a power of two, at least twice the count */

void kqvm_regex_module_init(void) {
    if (g_kqvm_regex_mutex == NULL) {
        g_kqvm_regex_mutex = pal_mutex_create();
    }
}

void kqvm_regex_module_destroy(void) {
    if (g_kqvm_regex_mutex == NULL) {
        return;
    }
    pal_mutex_lock(g_kqvm_regex_mutex);
    for (size_t i = 0; i < g_kqvm_regex_slot_count; i++) {
        if (g_kqvm_regex_slots[i].code != NULL) {
            pcre2_code_free(g_kqvm_regex_slots[i].code);
        }
        free(g_kqvm_regex_slots[i].pattern);
    }
    free(g_kqvm_regex_slots);
    free(g_kqvm_regex_index);
    g_kqvm_regex_slots = NULL;
    g_kqvm_regex_index = NULL;
    g_kqvm_regex_slot_count = 0;
    g_kqvm_regex_slot_capacity = 0;
    g_kqvm_regex_index_size = 0;
    pal_mutex_unlock(g_kqvm_regex_mutex);
    pal_mutex_destroy(g_kqvm_regex_mutex);
    g_kqvm_regex_mutex = NULL;
}

/* FNV-1a of the pattern's bytes, then of the flags. */
static uint64_t kqvm_regex_key_hash(const uint8_t* pat, uint32_t len, uint32_t flags) {
    uint64_t h = 1469598103934665603ull;
    for (uint32_t i = 0; i < len; i++) {
        h = (h ^ pat[i]) * 1099511628211ull;
    }
    for (int i = 0; i < 4; i++) {
        h = (h ^ ((flags >> (8 * i)) & 0xFFu)) * 1099511628211ull;
    }
    return h;
}

/* Caller must hold g_kqvm_regex_mutex. The handle compiled from (pat, flags), or 0. */
static uint64_t kqvm_regex_find_locked(const uint8_t* pat, uint32_t len, uint32_t flags, uint64_t hash) {
    if (g_kqvm_regex_index_size == 0) {
        return 0;
    }
    size_t mask = g_kqvm_regex_index_size - 1;
    for (size_t i = (size_t)hash & mask;; i = (i + 1) & mask) {
        uint32_t h = g_kqvm_regex_index[i];
        if (h == 0) {
            return 0;
        }
        const kqvm_regex_slot_t* s = &g_kqvm_regex_slots[h - 1];
        if (s->hash == hash && s->flags == flags && s->pattern_len == len && s->code != NULL &&
            (len == 0 || memcmp(s->pattern, pat, len) == 0)) {
            return h;
        }
    }
}

/* Caller must hold g_kqvm_regex_mutex. Puts `handle` in the index, which grows to stay half empty. */
static int kqvm_regex_index_put_locked(uint32_t handle) {
    if ((g_kqvm_regex_slot_count + 1) * 2 > g_kqvm_regex_index_size) {
        size_t size = g_kqvm_regex_index_size == 0 ? 64 : g_kqvm_regex_index_size * 2;
        uint32_t* index = (uint32_t*)calloc(size, sizeof(uint32_t));
        if (index == NULL) {
            return 0;
        }
        for (size_t i = 0; i < g_kqvm_regex_index_size; i++) {
            uint32_t h = g_kqvm_regex_index[i];
            if (h != 0) {
                size_t j = (size_t)g_kqvm_regex_slots[h - 1].hash & (size - 1);
                while (index[j] != 0) j = (j + 1) & (size - 1);
                index[j] = h;
            }
        }
        free(g_kqvm_regex_index);
        g_kqvm_regex_index = index;
        g_kqvm_regex_index_size = size;
    }
    size_t mask = g_kqvm_regex_index_size - 1;
    size_t j = (size_t)g_kqvm_regex_slots[handle - 1].hash & mask;
    while (g_kqvm_regex_index[j] != 0) j = (j + 1) & mask;
    g_kqvm_regex_index[j] = handle;
    return 1;
}

/* Caller must hold g_kqvm_regex_mutex. Returns the 1-based handle, or 0 (out of memory: nothing kept). */
static uint64_t kqvm_regex_store_locked(pcre2_code* code, uint32_t group_count, const uint8_t* pat, uint32_t len,
                                       uint32_t flags, uint64_t hash) {
    if (g_kqvm_regex_slot_count >= UINT32_MAX - 1u) {
        return 0;
    }
    if (g_kqvm_regex_slot_count == g_kqvm_regex_slot_capacity) {
        size_t new_cap = (g_kqvm_regex_slot_capacity == 0) ? 8 : g_kqvm_regex_slot_capacity * 2;
        kqvm_regex_slot_t* grown =
            (kqvm_regex_slot_t*)realloc(g_kqvm_regex_slots, new_cap * sizeof(kqvm_regex_slot_t));
        if (grown == NULL) {
            return 0;
        }
        g_kqvm_regex_slots = grown;
        g_kqvm_regex_slot_capacity = new_cap;
    }
    uint8_t* copy = (uint8_t*)malloc(len > 0 ? len : 1);
    if (copy == NULL) {
        return 0;
    }
    if (len > 0) {
        memcpy(copy, pat, len);
    }
    kqvm_regex_slot_t* s = &g_kqvm_regex_slots[g_kqvm_regex_slot_count];
    s->code = code;
    s->group_count = group_count;
    s->flags = flags;
    s->pattern = copy;
    s->pattern_len = len;
    s->hash = hash;
    g_kqvm_regex_slot_count++;
    if (!kqvm_regex_index_put_locked((uint32_t)g_kqvm_regex_slot_count)) {
        g_kqvm_regex_slot_count--;
        free(copy);
        return 0;
    }
    return (uint64_t)g_kqvm_regex_slot_count;
}

/* The slot of `handle`, copied under the mutex into `*out`; NULL for an unknown, freed or
 * out-of-range handle, which every caller below turns into its soft
 * failure answer. The copy's code stays valid: a stored code is never freed. */
static const kqvm_regex_slot_t* kqvm_regex_get(int64_t handle, kqvm_regex_slot_t* out) {
    const kqvm_regex_slot_t* found = NULL;
    pal_mutex_lock(g_kqvm_regex_mutex);
    if (handle >= 1 && (uint64_t)handle <= (uint64_t)g_kqvm_regex_slot_count &&
        g_kqvm_regex_slots[handle - 1].code != NULL) {
        *out = g_kqvm_regex_slots[handle - 1];
        found = out;
    }
    pal_mutex_unlock(g_kqvm_regex_mutex);
    return found;
}

/* ---- Growable output buffer (replace/split build strings) -------------- */

typedef struct kqvm_regex_buf {
    char* data;
    size_t len;
    size_t cap;
    int failed;
} kqvm_regex_buf_t;

static void kqvm_regex_buf_append(kqvm_regex_buf_t* b, const char* bytes, size_t n) {
    if (b->failed || n == 0) {
        return;
    }
    if (b->len + n > b->cap) {
        size_t new_cap = (b->cap == 0) ? 64 : b->cap;
        while (new_cap < b->len + n) {
            new_cap *= 2;
        }
        char* grown = (char*)realloc(b->data, new_cap);
        if (grown == NULL) {
            b->failed = 1;
            return;
        }
        b->data = grown;
        b->cap = new_cap;
    }
    memcpy(b->data + b->len, bytes, n);
    b->len += n;
}

/* ---- re.sub-style template expansion ---------------------------------
 * Handles exactly what a template may contain: `\<digit>`, `\g<name>`,
 * `\g<number>` and `\\`. Anything else after a backslash, a trailing
 * backslash, an unterminated `\g<`, an unknown group name or a group
 * number past the pattern's is a bad template: `bad_template` is set
 * and the caller fails the whole substitution -- the original text
 * comes back -- rather than emitting a half-expanded result, the same
 * answer as for any other failure of the substitution.
 */
static void kqvm_regex_expand_template(const char* repl, size_t repl_len, const char* subject,
                                       const PCRE2_SIZE* ovector, uint32_t group_count,
                                       const pcre2_code* code, kqvm_regex_buf_t* out, int* bad_template) {
    size_t i = 0;
    while (i < repl_len) {
        char c = repl[i];
        if (c != '\\') {
            kqvm_regex_buf_append(out, &c, 1);
            i++;
            continue;
        }
        if (i + 1 >= repl_len) {
            *bad_template = 1; /* trailing backslash */
            return;
        }
        char n = repl[i + 1];
        int64_t group = -1;
        if (n == '\\') {
            kqvm_regex_buf_append(out, "\\", 1);
            i += 2;
            continue;
        }
        if (n >= '0' && n <= '9') {
            group = n - '0';
            i += 2;
        } else if (n == 'g' && i + 2 < repl_len && repl[i + 2] == '<') {
            size_t j = i + 3;
            while (j < repl_len && repl[j] != '>') {
                j++;
            }
            if (j >= repl_len) {
                *bad_template = 1; /* unterminated \g< */
                return;
            }
            size_t name_len = j - (i + 3);
            const char* name = repl + i + 3;
            int all_digits = (name_len > 0);
            for (size_t k = 0; k < name_len && all_digits; k++) {
                if (name[k] < '0' || name[k] > '9') {
                    all_digits = 0;
                }
            }
            if (all_digits) {
                group = 0;
                for (size_t k = 0; k < name_len; k++) {
                    group = group * 10 + (name[k] - '0');
                }
            } else {
                char namebuf[128];
                if (name_len == 0 || name_len >= sizeof(namebuf)) {
                    *bad_template = 1;
                    return;
                }
                memcpy(namebuf, name, name_len);
                namebuf[name_len] = '\0';
                int idx = pcre2_substring_number_from_name(code, (PCRE2_SPTR)namebuf);
                if (idx < 0) {
                    *bad_template = 1; /* unknown group name */
                    return;
                }
                group = idx;
            }
            i = j + 1;
        } else {
            /* An unknown escape makes the whole template bad. */
            *bad_template = 1;
            return;
        }

        if (group < 0 || (uint32_t)group > group_count) {
            *bad_template = 1; /* invalid group reference */
            return;
        }
        PCRE2_SIZE gs = ovector[2 * (size_t)group];
        PCRE2_SIZE ge = ovector[2 * (size_t)group + 1];
        if (gs != PCRE2_UNSET && ge != PCRE2_UNSET && ge >= gs) {
            kqvm_regex_buf_append(out, subject + gs, (size_t)(ge - gs));
        }
        /* An unparticipated group expands to "", never an
         * error. */
    }
}

/* ---- Natives ----------------------------------------------------------- */

static int kqvm_native_regex_compile(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t pattern_v = kqvm_native_read_stack(cpu, 0, &d0);
    size_t d1;
    kqvm_val_t flags_v = kqvm_native_read_stack(cpu, d0, &d1);
    size_t delta = d0 + d1;

    uint32_t pat_len = 0;
    const uint8_t* pat = kqvm_string_bytes(cpu->mem, pattern_v.as.u64, &pat_len);
    if (pat == NULL) {
        kqvm_native_write_stack(cpu, delta, kqvm_val_i64(KQVM_TYPE_INT64, -1));
        return 1;
    }

    uint32_t flags = (uint32_t)flags_v.as.u64;
    /* compiled already with these flags: its handle */
    uint64_t key = kqvm_regex_key_hash(pat, pat_len, flags);
    pal_mutex_lock(g_kqvm_regex_mutex);
    uint64_t cached = kqvm_regex_find_locked(pat, pat_len, flags, key);
    pal_mutex_unlock(g_kqvm_regex_mutex);
    if (cached != 0) {
        kqvm_native_write_stack(cpu, delta, kqvm_val_i64(KQVM_TYPE_INT64, (int64_t)cached));
        return 1;
    }
    uint32_t opts = PCRE2_UTF | PCRE2_UCP;
    if (flags & KQVM_REGEX_FLAG_IGNORE_CASE) { opts |= PCRE2_CASELESS; }
    if (flags & KQVM_REGEX_FLAG_MULTILINE)   { opts |= PCRE2_MULTILINE; }
    if (flags & KQVM_REGEX_FLAG_DOTALL)      { opts |= PCRE2_DOTALL; }
    if (flags & KQVM_REGEX_FLAG_IGNORE_WS)   { opts |= PCRE2_EXTENDED; }

    int errcode = 0;
    PCRE2_SIZE erroffset = 0;
    pcre2_code* code = pcre2_compile((PCRE2_SPTR)pat, (PCRE2_SIZE)pat_len, opts,
                                      &errcode, &erroffset, NULL);
    if (code == NULL) {
        kqvm_native_write_stack(cpu, delta, kqvm_val_i64(KQVM_TYPE_INT64, -1));
        return 1;
    }
    uint32_t group_count = 0;
    pcre2_pattern_info(code, PCRE2_INFO_CAPTURECOUNT, &group_count);

    /* compiled outside the lock; another actor may have stored the same pattern meanwhile */
    pal_mutex_lock(g_kqvm_regex_mutex);
    uint64_t handle = kqvm_regex_find_locked(pat, pat_len, flags, key);
    int stored = handle == 0;
    if (stored) {
        handle = kqvm_regex_store_locked(code, group_count, pat, pat_len, flags, key);
    }
    pal_mutex_unlock(g_kqvm_regex_mutex);
    if (!stored || handle == 0) {
        pcre2_code_free(code);
    }
    if (handle == 0) {
        kqvm_native_write_stack(cpu, delta, kqvm_val_i64(KQVM_TYPE_INT64, -1));
        return 1;
    }
    kqvm_native_write_stack(cpu, delta, kqvm_val_i64(KQVM_TYPE_INT64, (int64_t)handle));
    return 1;
}

/* pcre2_match, which an actor whose messages have a longest (cpu.max_message_ns) runs under a
 * limit of steps that doubles each time it is reached, the deadline tested in between: the work
 * stays under twice the last attempt's, and a pattern that backtracks for long does not hold
 * the actor past its longest. The limit never goes past PCRE2's own (its configured default):
 * a match fails where it failed without a bound. KQVM_REGEX_PAST_DEADLINE when the message ran
 * past its longest, the actor faulted (kqvm_native_past_deadline). */
#define KQVM_REGEX_PAST_DEADLINE (-100000)
static int kqvm_regex_run(kqvm_cpu_t* cpu, const pcre2_code* code, PCRE2_SPTR text, PCRE2_SIZE len, PCRE2_SIZE start,
                         uint32_t options, pcre2_match_data* md) {
    if (cpu->max_message_ns == 0) {
        return pcre2_match(code, text, len, start, options, md, NULL);
    }
    uint32_t ceiling = 10000000u;
    (void)pcre2_config(PCRE2_CONFIG_MATCHLIMIT, &ceiling);
    pcre2_match_context* mc = pcre2_match_context_create(NULL);
    if (mc == NULL) {
        return pcre2_match(code, text, len, start, options, md, NULL);
    }
    uint32_t limit = ceiling < (1u << 16) ? ceiling : (1u << 16);
    int rc;
    for (;;) {
        pcre2_set_match_limit(mc, limit);
        rc = pcre2_match(code, text, len, start, options, md, mc);
        if (rc != PCRE2_ERROR_MATCHLIMIT || limit >= ceiling) {
            break;
        }
        if (kqvm_native_past_deadline(cpu)) {
            rc = KQVM_REGEX_PAST_DEADLINE;
            break;
        }
        limit = limit > ceiling / 2 ? ceiling : limit * 2;
    }
    pcre2_match_context_free(mc);
    return rc;
}

static int kqvm_native_regex_match(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t handle_v = kqvm_native_read_stack(cpu, 0, &d0);
    size_t d1;
    kqvm_val_t text_v = kqvm_native_read_stack(cpu, d0, &d1);
    size_t delta = d0 + d1;

    kqvm_regex_slot_t slot_copy;
    const kqvm_regex_slot_t* slot = kqvm_regex_get(handle_v.as.i64, &slot_copy);
    uint32_t text_len = 0;
    const uint8_t* text = kqvm_string_bytes(cpu->mem, text_v.as.u64, &text_len);
    if (slot == NULL || text == NULL) {
        kqvm_native_write_stack(cpu, delta, kqvm_val_i64(KQVM_TYPE_BOOL, 0));
        return 1;
    }
    pcre2_match_data* md = pcre2_match_data_create_from_pattern(slot->code, NULL);
    int rc = (md != NULL)
                 ? kqvm_regex_run(cpu, slot->code, (PCRE2_SPTR)text, (PCRE2_SIZE)text_len, 0, 0, md)
                 : -1;
    if (md != NULL) {
        pcre2_match_data_free(md);
    }
    if (rc == KQVM_REGEX_PAST_DEADLINE) {
        return 0;
    }
    kqvm_native_write_stack(cpu, delta, kqvm_val_i64(KQVM_TYPE_BOOL, (rc >= 0) ? 1 : 0));
    return 1;
}

/* regex_find(handle, text, pos) -> "start,end,g1s,g1e,...,gNs,gNe", all in
 * CODE POINTS, "" if there is no match at or after `pos`; an unparticipated
 * group is "-1,-1". `pos` is a code-point index too (regex.kq passes back a
 * previous match's `end`), so it is converted to bytes on the way in.
 */
static int kqvm_native_regex_find(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t handle_v = kqvm_native_read_stack(cpu, 0, &d0);
    size_t d1;
    kqvm_val_t text_v = kqvm_native_read_stack(cpu, d0, &d1);
    size_t d2;
    kqvm_val_t pos_v = kqvm_native_read_stack(cpu, d0 + d1, &d2);
    size_t delta = d0 + d1 + d2;

    kqvm_regex_slot_t slot_copy;
    const kqvm_regex_slot_t* slot = kqvm_regex_get(handle_v.as.i64, &slot_copy);
    uint32_t text_len = 0;
    const uint8_t* text = kqvm_string_bytes(cpu->mem, text_v.as.u64, &text_len);
    if (slot == NULL || text == NULL) {
        kqvm_native_write_stack(cpu, delta,
                               kqvm_val_address(KQVM_TYPE_STRING, kqvm_cpu_alloc_string_result(cpu, "", 0)));
        return 1;
    }

    int64_t pos_cp = pos_v.as.i64;
    if (pos_cp < 0) {
        pos_cp = 0;
    }
    /* Through the CPU's string cache: find_iter calls this once per match
     * with the previous match's end, so a conversion from byte 0 would make
     * replace_all_fn and find_all quadratic in the text. */
    uint32_t start_byte = kqvm_cpu_utf8_byte_offset_cached(cpu, text_v.as.u64, text, text_len, (size_t)pos_cp);
    if (start_byte == (uint32_t)-1) {
        /* `pos` past the end of the string -- answered "". */
        kqvm_native_write_stack(cpu, delta,
                               kqvm_val_address(KQVM_TYPE_STRING, kqvm_cpu_alloc_string_result(cpu, "", 0)));
        return 1;
    }

    /* A text already found valid is not checked again by PCRE2 (its check
     * runs from the start offset to the end at every match); an
     * invalid one is left to that check, which refuses it. */
    int known_valid = kqvm_cpu_utf8_valid_cached(cpu, text_v.as.u64, text, text_len);
    pcre2_match_data* md = pcre2_match_data_create_from_pattern(slot->code, NULL);
    int rc = (md != NULL) ? kqvm_regex_run(cpu, slot->code, (PCRE2_SPTR)text, (PCRE2_SIZE)text_len,
                                          (PCRE2_SIZE)start_byte, known_valid ? PCRE2_NO_UTF_CHECK : 0, md)
                          : -1;
    if (rc < 0) {
        if (md != NULL) {
            pcre2_match_data_free(md);
        }
        if (rc == KQVM_REGEX_PAST_DEADLINE) {
            return 0;
        }
        kqvm_native_write_stack(cpu, delta,
                               kqvm_val_address(KQVM_TYPE_STRING, kqvm_cpu_alloc_string_result(cpu, "", 0)));
        return 1;
    }

    const PCRE2_SIZE* ov = pcre2_get_ovector_pointer(md);
    kqvm_regex_buf_t out = {NULL, 0, 0, 0};
    char num[24];
    for (uint32_t g = 0; g <= slot->group_count; g++) {
        for (int half = 0; half < 2; half++) {
            PCRE2_SIZE b = ov[2 * (size_t)g + (size_t)half];
            int64_t value;
            if (b == PCRE2_UNSET) {
                value = -1;
            } else if (b >= start_byte) {
                /* Counted from `pos`, whose byte is known: the distance moved,
                 * not the position. */
                value = pos_cp + (int64_t)kqvm_utf8_codepoint_count(text + start_byte, (uint32_t)(b - start_byte));
            } else {
                /* Before `pos`: a group captured in a lookbehind. */
                value = (int64_t)kqvm_utf8_codepoint_count(text, (uint32_t)b);
            }
            int n = snprintf(num, sizeof(num), "%lld", (long long)value);
            if (out.len > 0) {
                kqvm_regex_buf_append(&out, ",", 1);
            }
            kqvm_regex_buf_append(&out, num, (size_t)n);
        }
    }
    pcre2_match_data_free(md);

    uint64_t addr = out.failed ? kqvm_cpu_alloc_string_result(cpu, "", 0)
                               : kqvm_cpu_alloc_string_result(cpu, out.data, out.len);
    free(out.data);
    kqvm_native_write_stack(cpu, delta, kqvm_val_address(KQVM_TYPE_STRING, addr));
    return 1;
}

/* regex_replace(handle, text, repl, count) -> string. count=1 replaces the
 * first match only, count=0 all of them, and a negative
 * count is read as 0 (unlimited).
 */
static int kqvm_native_regex_replace(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t handle_v = kqvm_native_read_stack(cpu, 0, &d0);
    size_t d1;
    kqvm_val_t text_v = kqvm_native_read_stack(cpu, d0, &d1);
    size_t d2;
    kqvm_val_t repl_v = kqvm_native_read_stack(cpu, d0 + d1, &d2);
    size_t d3;
    kqvm_val_t count_v = kqvm_native_read_stack(cpu, d0 + d1 + d2, &d3);
    size_t delta = d0 + d1 + d2 + d3;

    uint32_t text_len = 0;
    const uint8_t* text = kqvm_string_bytes(cpu->mem, text_v.as.u64, &text_len);
    uint32_t repl_len = 0;
    const uint8_t* repl = kqvm_string_bytes(cpu->mem, repl_v.as.u64, &repl_len);
    kqvm_regex_slot_t slot_copy;
    const kqvm_regex_slot_t* slot = kqvm_regex_get(handle_v.as.i64, &slot_copy);
    if (slot == NULL || text == NULL || repl == NULL) {
        /* Unknown handle: the text comes back unchanged. */
        uint64_t same = (text != NULL) ? kqvm_cpu_alloc_string_result(cpu, (const char*)text, text_len)
                                       : kqvm_cpu_alloc_string_result(cpu, "", 0);
        kqvm_native_write_stack(cpu, delta, kqvm_val_address(KQVM_TYPE_STRING, same));
        return 1;
    }

    int64_t limit = count_v.as.i64;
    if (limit < 0) {
        limit = 0;
    }

    pcre2_match_data* md = pcre2_match_data_create_from_pattern(slot->code, NULL);
    kqvm_regex_buf_t out = {NULL, 0, 0, 0};
    int bad_template = 0;
    PCRE2_SIZE cursor = 0;
    int past_deadline = 0;
    int64_t done = 0;

    while (md != NULL && cursor <= (PCRE2_SIZE)text_len && (limit == 0 || done < limit)) {
        int rc = (done & 1023) == 1023 && kqvm_native_past_deadline(cpu)
                     ? KQVM_REGEX_PAST_DEADLINE
                     : kqvm_regex_run(cpu, slot->code, (PCRE2_SPTR)text, (PCRE2_SIZE)text_len, cursor, 0, md);
        if (rc == KQVM_REGEX_PAST_DEADLINE) {
            past_deadline = 1;
            break;
        }
        if (rc < 0) {
            break;
        }
        const PCRE2_SIZE* ov = pcre2_get_ovector_pointer(md);
        kqvm_regex_buf_append(&out, (const char*)text + cursor, (size_t)(ov[0] - cursor));
        kqvm_regex_expand_template((const char*)repl, repl_len, (const char*)text, ov,
                                   slot->group_count, slot->code, &out, &bad_template);
        if (bad_template) {
            break;
        }
        done++;
        if (ov[1] == ov[0]) {
            /* Empty match: copy one character and step past it, or the loop
             * never advances. Stepping by a whole UTF-8 sequence (not one
             * byte) is what keeps the output valid UTF-8 and every
             * offset on a code point. */
            if (ov[1] >= (PCRE2_SIZE)text_len) {
                cursor = ov[1];
                break;
            }
            uint32_t next = kqvm_utf8_byte_offset(
                text, text_len, kqvm_utf8_codepoint_count(text, (uint32_t)ov[1]) + 1);
            if (next == (uint32_t)-1 || (PCRE2_SIZE)next <= ov[1]) {
                next = (uint32_t)ov[1] + 1;
            }
            kqvm_regex_buf_append(&out, (const char*)text + ov[1], (size_t)((PCRE2_SIZE)next - ov[1]));
            cursor = (PCRE2_SIZE)next;
        } else {
            cursor = ov[1];
        }
    }
    if (md != NULL) {
        pcre2_match_data_free(md);
    }
    if (past_deadline) {
        free(out.data);
        return 0;   /* past its longest: the actor faulted */
    }

    uint64_t addr;
    if (bad_template || out.failed) {
        /* A bad template or a failed buffer: fail
         * soft with the ORIGINAL text, never a half-expanded one. */
        addr = kqvm_cpu_alloc_string_result(cpu, (const char*)text, text_len);
    } else {
        kqvm_regex_buf_append(&out, (const char*)text + cursor, (size_t)((PCRE2_SIZE)text_len - cursor));
        addr = out.failed ? kqvm_cpu_alloc_string_result(cpu, (const char*)text, text_len)
                          : kqvm_cpu_alloc_string_result(cpu, out.data, out.len);
    }
    free(out.data);
    kqvm_native_write_stack(cpu, delta, kqvm_val_address(KQVM_TYPE_STRING, addr));
    return 1;
}

/* Appends one string element to a growable list of (offset,length) slices
 * into `text`, plus a flag for the "" used by an unparticipated group.
 */
typedef struct kqvm_regex_seg {
    const char* p;
    size_t n;
} kqvm_regex_seg_t;

typedef struct kqvm_regex_seglist {
    kqvm_regex_seg_t* items;
    size_t count;
    size_t cap;
    int failed;
} kqvm_regex_seglist_t;

static void kqvm_regex_seglist_push(kqvm_regex_seglist_t* l, const char* p, size_t n) {
    if (l->failed) {
        return;
    }
    if (l->count == l->cap) {
        size_t new_cap = (l->cap == 0) ? 8 : l->cap * 2;
        kqvm_regex_seg_t* grown = (kqvm_regex_seg_t*)realloc(l->items, new_cap * sizeof(kqvm_regex_seg_t));
        if (grown == NULL) {
            l->failed = 1;
            return;
        }
        l->items = grown;
        l->cap = new_cap;
    }
    l->items[l->count].p = p;
    l->items[l->count].n = n;
    l->count++;
}

/* regex_split(handle, text) -> array<string,0>, split the `re` way,
 * INCLUDING its group interleaving: with a capturing pattern the
 * captured text appears between the segments, and a group that did not
 * participate contributes "" (an empty string, never
 * a null one).
 */
static int kqvm_native_regex_split(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t handle_v = kqvm_native_read_stack(cpu, 0, &d0);
    size_t d1;
    kqvm_val_t text_v = kqvm_native_read_stack(cpu, d0, &d1);
    size_t delta = d0 + d1;

    uint32_t text_len = 0;
    const uint8_t* text = kqvm_string_bytes(cpu->mem, text_v.as.u64, &text_len);
    kqvm_regex_slot_t slot_copy;
    const kqvm_regex_slot_t* slot = kqvm_regex_get(handle_v.as.i64, &slot_copy);

    kqvm_type_id_t array_type_id;
    if (!kqvm_find_dynamic_array_type(cpu->rtti, (kqvm_type_id_t)KQVM_TYPE_STRING, &array_type_id)) {
        /* No `array<string,0>` in this program's RTTI -- a
         * null address is written rather than faulting. */
        kqvm_native_write_stack(cpu, delta, kqvm_val_address(KQVM_TYPE_ADDRESS, 0));
        return 1;
    }
    if (slot == NULL || text == NULL) {
        kqvm_native_write_stack(cpu, delta, kqvm_val_address(KQVM_TYPE_ADDRESS, 0));
        return 1;
    }

    kqvm_regex_seglist_t segs = {NULL, 0, 0, 0};
    pcre2_match_data* md = pcre2_match_data_create_from_pattern(slot->code, NULL);
    PCRE2_SIZE cursor = 0;
    PCRE2_SIZE seg_start = 0;
    uint32_t turns = 0;
    int past_deadline = 0;

    while (md != NULL && cursor <= (PCRE2_SIZE)text_len) {
        int rc = (++turns & 1023u) == 0 && kqvm_native_past_deadline(cpu)
                     ? KQVM_REGEX_PAST_DEADLINE
                     : kqvm_regex_run(cpu, slot->code, (PCRE2_SPTR)text, (PCRE2_SIZE)text_len, cursor, 0, md);
        if (rc == KQVM_REGEX_PAST_DEADLINE) {
            past_deadline = 1;
            break;
        }
        if (rc < 0) {
            break;
        }
        const PCRE2_SIZE* ov = pcre2_get_ovector_pointer(md);
        if (ov[1] == ov[0]) {
            /* A split never happens on an empty match at the very
             * position it just consumed; advance one code point instead of
             * emitting an infinite run of empty segments. */
            if (ov[1] >= (PCRE2_SIZE)text_len) {
                break;
            }
            uint32_t next = kqvm_utf8_byte_offset(
                text, text_len, kqvm_utf8_codepoint_count(text, (uint32_t)ov[1]) + 1);
            cursor = (next == (uint32_t)-1) ? ov[1] + 1 : (PCRE2_SIZE)next;
            continue;
        }
        kqvm_regex_seglist_push(&segs, (const char*)text + seg_start, (size_t)(ov[0] - seg_start));
        for (uint32_t g = 1; g <= slot->group_count; g++) {
            PCRE2_SIZE gs = ov[2 * (size_t)g];
            PCRE2_SIZE ge = ov[2 * (size_t)g + 1];
            if (gs == PCRE2_UNSET || ge == PCRE2_UNSET) {
                kqvm_regex_seglist_push(&segs, "", 0);
            } else {
                kqvm_regex_seglist_push(&segs, (const char*)text + gs, (size_t)(ge - gs));
            }
        }
        seg_start = ov[1];
        cursor = ov[1];
    }
    if (md != NULL) {
        pcre2_match_data_free(md);
    }
    if (past_deadline) {
        free(segs.items);
        return 0;   /* past its longest: the actor faulted */
    }
    kqvm_regex_seglist_push(&segs, (const char*)text + seg_start, (size_t)((PCRE2_SIZE)text_len - seg_start));

    if (segs.failed) {
        free(segs.items);
        kqvm_native_write_stack(cpu, delta, kqvm_val_address(KQVM_TYPE_ADDRESS, 0));
        return 1;
    }

    kqvm_val_t array_val;
    if (!kqvm_array_create(cpu, array_type_id, (uint32_t)segs.count, (uint32_t)segs.count, 1, &array_val)) {
        free(segs.items);
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }

    /* Allocating the segment strings is the delicate part, and getting the
     * order wrong here does not fail visibly -- it corrupts.
     *
     * kqvm_cpu_alloc_string_result goes through kqvm_cpu_heap_alloc, which
     * runs a young collection whenever the threshold is due. The GC's roots
     * are the registers, the VM stack, the globals and the vtable cache
     * (gc_collect_roots, trace.c) -- NOT the C stack. So a heap object held
     * only in a local of this function is not reachable, and a collection
     * landing between two allocations sweeps it. The first draft of this
     * function created the array, then allocated all N strings, then wrote
     * them in: the array itself was unrooted across those N allocations,
     * and a 300-segment split under a plain (not even stressed) GC died
     * with a SIGBUS writing through a freed header's element offset.
     *
     * Two things fix it, and both are needed:
     *
     *   - ZERO the element span first. kqvm_heap_alloc hands back raw,
     *     possibly-reused bytes (ALLOC_STRING_REG_IMM's own doc comment
     *     says so), and kqvm_array_create does not clear them. An array
     *     that the GC can reach must not contain garbage where it expects
     *     element values, so the span is cleared before the array becomes
     *     reachable, not after.
     *
     *   - ROOT the array by writing it to its reply slot NOW, before any
     *     string is allocated, instead of at the end. The slot is on the
     *     VM stack, so from this point the array is a GC root, and each
     *     string written into it is reachable through it. Writing the slot
     *     twice would be harmless; writing it once, early, is simply
     *     correct.
     *
     * With the array rooted and every string stored immediately after it
     * is allocated, the only object ever unrooted is the one the current
     * allocation just returned -- which nothing can collect before it is
     * written. The view is re-read each iteration because it caches a raw
     * heap offset, which a compaction would leave stale; it costs a header
     * read per element.
     */
    kqvm_array_view_t view;
    if (!kqvm_array_load(cpu, array_val.as.u64, &view)) {
        free(segs.items);
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    if (segs.count > 0) {
        memset(kqvm_mem_ptr(cpu->mem, view.elements_off), 0, segs.count * view.elem_size);
    }
    kqvm_native_write_stack(cpu, delta, array_val);

    for (size_t i = 0; i < segs.count; i++) {
        uint64_t str_addr = kqvm_cpu_alloc_string_result(cpu, segs.items[i].p, segs.items[i].n);
        if (!kqvm_array_load(cpu, array_val.as.u64, &view)) {
            break;
        }
        uint64_t elem_addr = view.elements_off + (uint64_t)i * view.elem_size;
        kqvm_val_encode(kqvm_val_address(KQVM_TYPE_STRING, str_addr), kqvm_mem_ptr(cpu->mem, elem_addr));
    }
    free(segs.items);
    return 1;
}

/* A cached pattern is shared by every Regex compiled from it: freeing it would
 * break the others. Nothing in the standard library calls it; it frees nothing. */
static int kqvm_native_regex_free(kqvm_cpu_t* cpu) {
    (void)cpu;
    return 1;
}

static int kqvm_native_regex_group_count(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t handle_v = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_regex_slot_t slot_copy;
    const kqvm_regex_slot_t* slot = kqvm_regex_get(handle_v.as.i64, &slot_copy);
    int32_t count = (slot != NULL) ? (int32_t)slot->group_count : 0;
    kqvm_native_write_stack(cpu, d0, kqvm_val_i64(KQVM_TYPE_INT32, count));
    return 1;
}

static int kqvm_native_regex_group_index(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t handle_v = kqvm_native_read_stack(cpu, 0, &d0);
    size_t d1;
    kqvm_val_t name_v = kqvm_native_read_stack(cpu, d0, &d1);
    size_t delta = d0 + d1;

    kqvm_regex_slot_t slot_copy;
    const kqvm_regex_slot_t* slot = kqvm_regex_get(handle_v.as.i64, &slot_copy);
    uint32_t name_len = 0;
    const uint8_t* name = kqvm_string_bytes(cpu->mem, name_v.as.u64, &name_len);
    int32_t index = -1;
    if (slot != NULL && name != NULL && name_len < 128) {
        char namebuf[128];
        memcpy(namebuf, name, name_len);
        namebuf[name_len] = '\0';
        int idx = pcre2_substring_number_from_name(slot->code, (PCRE2_SPTR)namebuf);
        if (idx > 0) {
            index = idx;
        }
    }
    kqvm_native_write_stack(cpu, delta, kqvm_val_i64(KQVM_TYPE_INT32, index));
    return 1;
}

int kqvm_native_dispatch_regex(kqvm_cpu_t* cpu, uint32_t native_id) {
    switch (native_id) {
        case 0x1301u: return kqvm_native_regex_compile(cpu);
        case 0x1302u: return kqvm_native_regex_match(cpu);
        case 0x1303u: return kqvm_native_regex_find(cpu);
        case 0x1304u: return kqvm_native_regex_replace(cpu);
        case 0x1305u: return kqvm_native_regex_split(cpu);
        case 0x1306u: return kqvm_native_regex_free(cpu);
        case 0x1307u: return kqvm_native_regex_group_count(cpu);
        case 0x1308u: return kqvm_native_regex_group_index(cpu);
        default: break;
    }
    cpu->fault_opcode = KQVM_OP_CALLN;
    cpu->status = KQVM_STATUS_FAULTED;
    return 0;
}

#endif /* KQVM_ENABLE_REGEX */
