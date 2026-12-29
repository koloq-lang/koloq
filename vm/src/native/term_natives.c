/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* `term` (7 ids, `0x1901`-`0x1907`): TTY detection,
 * terminal size, character display width, raw mode control, and raw
 * keystroke reading. Every OS
 * interaction (TTY test, terminal size, raw mode, timed read) goes through
 * the PAL's terminal family -- termios/select on POSIX, the
 * console API on Windows.
 *
 * `term_char_width` reuses `unicode`'s OWN generated General_Category/
 * East_Asian_Width tables directly (`unicode_data/unicode_tables.h`)
 * -- this is the very reason `term` and `unicode` are
 * scoped as ONE architectural decision, not two: `term_char_width` needs
 * the SAME Unicode Character Database data `unicode` itself needs. Only
 * the small binary-search lookup logic is duplicated here (this whole
 * codebase's own established "each native module stays self-contained"
 * convention), never the tables themselves.
 *
 * `term_raw_enter`/`term_raw_exit`/`term_read_raw` are the ONLY three
 * ids genuinely exercising raw terminal I/O -- and, per the real
 * conformance program's own explicit note (`term/programs/
 * read_password.kq`'s own top comment: "the interactive raw-mode path
 * ... needs a real attached TTY to exercise and is ... left untested
 * here"), NONE of `term`'s own five real conformance programs (this
 * VM's own harness has no TTY attached) actually exercise the
 * interactive keystroke-reading path at all -- only the non-TTY
 * `term_is_atty`-false fallback that `read_password.kq` itself takes.
 * These three are still implemented fully, to the documented
 * behavior, just without the end-to-end proof the other natives
 * have: a narrower verification story for this one corner,
 * not a narrower implementation (the VM's test harness has no TTY
 * to drive them).
 *
 * Raw mode does not discard what was typed ahead: it stays for the next read.
 * `term_read_raw`'s own escape-sequence tokenizer (`kqvm_term_pop_next_
 * token_locked`) is stateful -- ONE global input buffer (never
 * per-handle: there is only ever one real stdin to read raw keystrokes
 * from), recognizing
 * CSI sequences (arrows/function keys, `\x1b[...`), SGR mouse events
 * (`\x1b[<...M`), SS3 sequences (`\x1bO...`), and Alt+key (`\x1b` + one
 * byte) -- reset on `term_raw_exit`.
 * One deliberate, DOCUMENTED, and (per the above) UNEXERCISED narrowing:
 * a plain non-escape "character" token is exactly ONE BYTE here, not
 * one decoded UTF-8 character -- the same byte-vs-character
 * simplification already established elsewhere in this codebase
 * (`__file_read`'s own doc comment, io_natives.c), narrower only for
 * genuinely multi-byte non-ASCII keystrokes, and again, nothing real
 * exercises this path either way.
 *
 * The mouse-drag-event coalescing (`_prune_excess_drag_events`, a live-
 * TUI backpressure optimization with zero effect on token semantics)
 * is ported via a small hand-rolled matcher for the fixed `"\x1b[<32;
 * <digits>;<digits>M"` pattern, not a general regex engine -- one
 * fixed shape is all there is to recognise.
 *
 * `term_read_raw` (blocking on stdin, unboundedly for `timeout_ms < 0`)
 * routes through the generic blocking-native-call mechanism, another
 * real consumer alongside `io.read_line`/`read_char`, `fs_watch_poll`,
 * and `process`'s own five.
 */
#include "kqvm/native.h"

#if KQVM_ENABLE_TERM
#include "kqvm/opcode.h"
#include "kqvm/pal.h"

#include "unicode_data/unicode_tables.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define KQVM_NATIVE_ID_TERM_IS_ATTY 0x1901u
#define KQVM_NATIVE_ID_TERM_GET_SIZE 0x1902u
#define KQVM_NATIVE_ID_TERM_IS_UTF8 0x1903u
#define KQVM_NATIVE_ID_TERM_CHAR_WIDTH 0x1904u
#define KQVM_NATIVE_ID_TERM_RAW_ENTER 0x1905u
#define KQVM_NATIVE_ID_TERM_RAW_EXIT 0x1906u
#define KQVM_NATIVE_ID_TERM_READ_RAW 0x1907u

#define KQVM_TERM_ESC 0x1Bu

/* ---- term_is_atty / term_get_size / term_is_utf8 ------------------------ */

static int kqvm_native_term_is_atty(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t fd_v = kqvm_native_read_stack(cpu, 0, &d0);
    int ok = pal_term_is_atty((int)fd_v.as.i64);
    kqvm_native_write_stack(cpu, d0, kqvm_val_bool(ok));
    return 1;
}

/* "cols,rows" -- COLUMNS/LINES env vars first (an explicit
 * override wins), else the terminal's own size (pal_term_size),
 * else 80x24.
 */
static int kqvm_native_term_get_size(kqvm_cpu_t* cpu) {
    long cols = 0, rows = 0;
    char* env_cols = pal_env_get("COLUMNS");
    char* env_lines = pal_env_get("LINES");
    if (env_cols != NULL && env_lines != NULL) {
        char* endp1 = NULL;
        char* endp2 = NULL;
        long c = strtol(env_cols, &endp1, 10);
        long l = strtol(env_lines, &endp2, 10);
        if (endp1 != env_cols && *endp1 == '\0' && c > 0 && endp2 != env_lines && *endp2 == '\0' && l > 0) {
            cols = c;
            rows = l;
        }
    }
    pal_free(env_cols);
    pal_free(env_lines);
    if (cols <= 0 || rows <= 0) {
        int32_t tc, tr;
        if (pal_term_size(&tc, &tr)) {
            cols = tc;
            rows = tr;
        } else {
            cols = 80;
            rows = 24;
        }
    }
    char buf[32];
    int n = snprintf(buf, sizeof(buf), "%ld,%ld", cols, rows);
    uint64_t addr = kqvm_cpu_alloc_string_result(cpu, buf, (n < 0) ? 0 : (size_t)n);
    kqvm_native_write_stack(cpu, 0, kqvm_val_address(KQVM_TYPE_STRING, addr));
    return 1;
}

/* No direct "stdout encoding" introspection in C:
 * pal_term_is_utf8 asks what drives that
 * encoding -- LANG/LC_ALL on POSIX, the console code page on Windows.
 */
static int kqvm_native_term_is_utf8(kqvm_cpu_t* cpu) {
    kqvm_native_write_stack(cpu, 0, kqvm_val_bool(pal_term_is_utf8()));
    return 1;
}

/* ---- term_char_width: reuses unicode's own generated tables ------------ */

static uint8_t kqvm_term_lookup_range(const kqvm_uni_cat_range_t* table, size_t len, uint32_t cp) {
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

static int kqvm_native_term_char_width(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t cp_v = kqvm_native_read_stack(cpu, 0, &d0);
    int64_t raw = cp_v.as.i64;
    int32_t width = 1;
    if (raw >= 0) {
        uint32_t cp = (uint32_t)raw;
        if (cp < 32 || (cp >= 127 && cp < 160)) {
            width = 0;
        } else if (cp <= 0x10FFFFu) {
            /* Category indices 10-12 are Mc,Me,Mn (unicode's own generator,
             * alphabetical CATEGORIES list) -- "starts with M".
             */
            uint8_t cat = kqvm_term_lookup_range(kqvm_uni_category_table, kqvm_uni_category_table_len, cp);
            int is_mark = (cat >= 10 && cat <= 12);
            if (is_mark || cp == 0x200Bu || cp == 0x200Cu || cp == 0x200Du || cp == 0xFEFFu) {
                width = 0;
            } else {
                /* Width indices: A=0,F=1,H=2,N=3,Na=4,W=5 (unicode's own
                 * generator, alphabetical WIDTHS list) -- F or W is wide.
                 */
                uint8_t w = kqvm_term_lookup_range(kqvm_uni_width_table, kqvm_uni_width_table_len, cp);
                width = (w == 1 || w == 5) ? 2 : 1;
            }
        }
    }
    kqvm_native_write_stack(cpu, d0, kqvm_val_i64(KQVM_TYPE_INT32, width));
    return 1;
}

/* ---- term_raw_enter / term_raw_exit: saved-mode handle table ----------- */

typedef struct {
    pal_term_mode_t* saved; /* NULL once restored */
} kqvm_term_raw_slot_t;

static pal_mutex_t* g_kqvm_term_mutex = NULL;
static kqvm_term_raw_slot_t* g_kqvm_term_slots = NULL;
static size_t g_kqvm_term_slot_count = 0;
static size_t g_kqvm_term_slot_cap = 0;

/* ---- term_read_raw: one global raw-input byte buffer -------------------- */

static pal_mutex_t* g_kqvm_term_input_mutex = NULL;
static char* g_kqvm_term_input_buf = NULL;
static size_t g_kqvm_term_input_len = 0;
static size_t g_kqvm_term_input_cap = 0;
/* Set from the first mouse event read in raw mode until raw mode is left. */
static int g_kqvm_term_mouse_seen = 0;

void kqvm_term_module_init(void) {
    if (g_kqvm_term_mutex == NULL) {
        g_kqvm_term_mutex = pal_mutex_create();
    }
    if (g_kqvm_term_input_mutex == NULL) {
        g_kqvm_term_input_mutex = pal_mutex_create();
    }
}

void kqvm_term_module_destroy(void) {
    int had_raw = 0;
    for (size_t i = 0; i < g_kqvm_term_slot_count; i++) {
        if (g_kqvm_term_slots[i].saved != NULL) {
            pal_term_raw_exit(g_kqvm_term_slots[i].saved, g_kqvm_term_mouse_seen);
            g_kqvm_term_slots[i].saved = NULL;
            had_raw = 1;
        }
    }
    if (had_raw) {
        fputs("\x1b[?1006l\x1b[?1003l\x1b[?1002l\x1b[?1000l\x1b[?25h\x1b[0m", stderr);
        fflush(stderr);
    }
    free(g_kqvm_term_slots);
    g_kqvm_term_slots = NULL;
    g_kqvm_term_slot_count = 0;
    g_kqvm_term_slot_cap = 0;
    pal_mutex_destroy(g_kqvm_term_mutex);
    g_kqvm_term_mutex = NULL;

    free(g_kqvm_term_input_buf);
    g_kqvm_term_input_buf = NULL;
    g_kqvm_term_input_len = 0;
    g_kqvm_term_input_cap = 0;
    g_kqvm_term_mouse_seen = 0;
    pal_mutex_destroy(g_kqvm_term_input_mutex);
    g_kqvm_term_input_mutex = NULL;
}

static int kqvm_native_term_raw_enter(kqvm_cpu_t* cpu) {
    int64_t handle = -1;
    pal_term_mode_t* saved = pal_term_raw_enter();
    if (saved != NULL) {
        pal_mutex_lock(g_kqvm_term_mutex);
        if (g_kqvm_term_slot_count == g_kqvm_term_slot_cap) {
            size_t new_cap = (g_kqvm_term_slot_cap == 0) ? 4 : g_kqvm_term_slot_cap * 2;
            g_kqvm_term_slots =
                (kqvm_term_raw_slot_t*)realloc(g_kqvm_term_slots, new_cap * sizeof(kqvm_term_raw_slot_t));
            g_kqvm_term_slot_cap = new_cap;
        }
        g_kqvm_term_slots[g_kqvm_term_slot_count].saved = saved;
        g_kqvm_term_slot_count++;
        handle = (int64_t)g_kqvm_term_slot_count;
        pal_mutex_unlock(g_kqvm_term_mutex);
    }
    kqvm_native_write_stack(cpu, 0, kqvm_val_i64(KQVM_TYPE_INT64, handle));
    return 1;
}

/* Declared `-> int32` in term.kq's own binding (NOT `-> bool` --
 * this VM's tagged operand stack is
 * width-strict per type, so the native must match the CALLER's own
 * declared/compiled return width, whatever tag would seem natural
 * for the semantically-equivalent value).
 */
static int kqvm_native_term_raw_exit(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t handle_v = kqvm_native_read_stack(cpu, 0, &d0);
    int64_t handle = handle_v.as.i64;
    int ok = 0;
    pal_term_mode_t* saved = NULL;
    pal_mutex_lock(g_kqvm_term_mutex);
    if (handle >= 1 && handle <= (int64_t)g_kqvm_term_slot_count) {
        saved = g_kqvm_term_slots[handle - 1].saved;
        g_kqvm_term_slots[handle - 1].saved = NULL;
    }
    pal_mutex_unlock(g_kqvm_term_mutex);

    if (saved != NULL) {
        /* What was typed ahead stays for the next read, except after mouse
         * events: reports still on their way would be read as typed text.
         */
        pal_mutex_lock(g_kqvm_term_input_mutex);
        int discard = g_kqvm_term_mouse_seen;
        g_kqvm_term_mouse_seen = 0;
        if (discard) {
            g_kqvm_term_input_len = 0;
        }
        pal_mutex_unlock(g_kqvm_term_input_mutex);
        ok = pal_term_raw_exit(saved, discard);
    }

    kqvm_native_write_stack(cpu, d0, kqvm_val_i64(KQVM_TYPE_INT32, ok ? 1 : 0));
    return 1;
}

/* ---- Raw-input buffer + escape-sequence tokenizer ----------------------- */

/* Caller must hold g_kqvm_term_input_mutex. */
static void kqvm_term_input_append_locked(const char* data, size_t len) {
    if (g_kqvm_term_input_len + len > g_kqvm_term_input_cap) {
        size_t new_cap = (g_kqvm_term_input_cap == 0) ? 256 : g_kqvm_term_input_cap * 2;
        while (new_cap < g_kqvm_term_input_len + len) {
            new_cap *= 2;
        }
        g_kqvm_term_input_buf = (char*)realloc(g_kqvm_term_input_buf, new_cap);
        g_kqvm_term_input_cap = new_cap;
    }
    memcpy(g_kqvm_term_input_buf + g_kqvm_term_input_len, data, len);
    g_kqvm_term_input_len += len;
}

/* Caller must hold g_kqvm_term_input_mutex. Extracts and removes the next
 * complete atomic terminal token from the front of the buffer, writing up
 * to `out_cap` bytes into `out`. Returns the token's own true length (may
 * exceed `out_cap`, truncated in `out` -- real tokens are always small).
 * 0 if no complete token is available yet and `drain_all` is false.
 */
static size_t kqvm_term_pop_next_token_locked(char* out, size_t out_cap, int drain_all) {
    if (g_kqvm_term_input_len == 0) {
        return 0;
    }
    unsigned char first = (unsigned char)g_kqvm_term_input_buf[0];
    if (first != KQVM_TERM_ESC) {
        size_t n = (1 < out_cap) ? 1 : out_cap;
        if (n > 0) {
            out[0] = g_kqvm_term_input_buf[0];
        }
        memmove(g_kqvm_term_input_buf, g_kqvm_term_input_buf + 1, g_kqvm_term_input_len - 1);
        g_kqvm_term_input_len -= 1;
        return 1;
    }

    size_t buf_len = g_kqvm_term_input_len;
    if (buf_len == 1) {
        if (drain_all) {
            size_t n = (1 < out_cap) ? 1 : out_cap;
            if (n > 0) {
                out[0] = g_kqvm_term_input_buf[0];
            }
            g_kqvm_term_input_len = 0;
            return 1;
        }
        return 0;
    }

    unsigned char second = (unsigned char)g_kqvm_term_input_buf[1];

    if (second == '[') {
        if (buf_len == 2) {
            return 0;
        }
        unsigned char third = (unsigned char)g_kqvm_term_input_buf[2];
        size_t end_idx = (size_t)-1;
        if (third == '<') {
            for (size_t idx = 3; idx < buf_len; idx++) {
                unsigned char ch = (unsigned char)g_kqvm_term_input_buf[idx];
                if (ch == 'M' || ch == 'm') {
                    end_idx = idx;
                    break;
                }
                if (!((ch >= '0' && ch <= '9') || ch == ';')) {
                    break;
                }
            }
        } else {
            for (size_t idx = 2; idx < buf_len; idx++) {
                unsigned char ch = (unsigned char)g_kqvm_term_input_buf[idx];
                if (ch >= 0x40 && ch <= 0x7E) {
                    end_idx = idx;
                    break;
                }
            }
        }
        if (end_idx != (size_t)-1) {
            size_t tok_len = end_idx + 1;
            size_t n = (tok_len < out_cap) ? tok_len : out_cap;
            memcpy(out, g_kqvm_term_input_buf, n);
            memmove(g_kqvm_term_input_buf, g_kqvm_term_input_buf + tok_len, buf_len - tok_len);
            g_kqvm_term_input_len = buf_len - tok_len;
            return tok_len;
        }
        if (drain_all) {
            size_t n = (buf_len < out_cap) ? buf_len : out_cap;
            memcpy(out, g_kqvm_term_input_buf, n);
            g_kqvm_term_input_len = 0;
            return buf_len;
        }
        return 0;
    }

    if (second == 'O') {
        if (buf_len >= 3) {
            size_t n = (3 < out_cap) ? 3 : out_cap;
            memcpy(out, g_kqvm_term_input_buf, n);
            memmove(g_kqvm_term_input_buf, g_kqvm_term_input_buf + 3, buf_len - 3);
            g_kqvm_term_input_len = buf_len - 3;
            return 3;
        }
        if (drain_all) {
            size_t n = (buf_len < out_cap) ? buf_len : out_cap;
            memcpy(out, g_kqvm_term_input_buf, n);
            g_kqvm_term_input_len = 0;
            return buf_len;
        }
        return 0;
    }

    /* Alt+key: ESC + one byte. */
    {
        size_t n = (2 < out_cap) ? 2 : out_cap;
        memcpy(out, g_kqvm_term_input_buf, n);
        memmove(g_kqvm_term_input_buf, g_kqvm_term_input_buf + 2, buf_len - 2);
        g_kqvm_term_input_len = buf_len - 2;
        return 2;
    }
}

static int kqvm_term_count_substr(const char* hay, size_t hay_len, const char* needle) {
    size_t nlen = strlen(needle);
    int count = 0;
    if (nlen == 0 || nlen > hay_len) {
        return 0;
    }
    for (size_t i = 0; i + nlen <= hay_len; i++) {
        if (memcmp(hay + i, needle, nlen) == 0) {
            count++;
        }
    }
    return count;
}

/* Matches "\x1b[<32;<digits>;<digits>M" starting at `buf[start]`; returns
 * the index of the terminating 'M' (inclusive), or (size_t)-1.
 */
static size_t kqvm_term_match_drag(const char* buf, size_t len, size_t start) {
    static const char PREFIX[] = "\x1b[<32;";
    size_t plen = sizeof(PREFIX) - 1;
    if (start + plen > len || memcmp(buf + start, PREFIX, plen) != 0) {
        return (size_t)-1;
    }
    size_t i = start + plen;
    size_t d1 = i;
    while (i < len && buf[i] >= '0' && buf[i] <= '9') {
        i++;
    }
    if (i == d1 || i >= len || buf[i] != ';') {
        return (size_t)-1;
    }
    i++;
    size_t d2 = i;
    while (i < len && buf[i] >= '0' && buf[i] <= '9') {
        i++;
    }
    if (i == d2 || i >= len || buf[i] != 'M') {
        return (size_t)-1;
    }
    return i;
}

#define KQVM_TERM_MAX_DRAG_MATCHES 256

/* Caller must hold g_kqvm_term_input_mutex. Coalesces a mouse-drag-event
 * flood (more than 3 occurrences of the drag prefix) down to the last 2
 * COMPLETE matches, preserving all surrounding non-drag bytes -- a live-
 * TUI backpressure optimization, zero effect on token semantics.
 */
static void kqvm_term_prune_excess_drag_events_locked(void) {
    if (kqvm_term_count_substr(g_kqvm_term_input_buf, g_kqvm_term_input_len, "\x1b[<32;") <= 3) {
        return;
    }
    size_t starts[KQVM_TERM_MAX_DRAG_MATCHES];
    size_t ends[KQVM_TERM_MAX_DRAG_MATCHES];
    int n = 0;
    for (size_t i = 0; i < g_kqvm_term_input_len && n < KQVM_TERM_MAX_DRAG_MATCHES; i++) {
        size_t end = kqvm_term_match_drag(g_kqvm_term_input_buf, g_kqvm_term_input_len, i);
        if (end != (size_t)-1) {
            starts[n] = i;
            ends[n] = end + 1;
            n++;
            i = end;
        }
    }
    if (n <= 2) {
        return;
    }

    char* out = (char*)malloc(g_kqvm_term_input_len);
    size_t out_len = 0;
    size_t last_end = 0;
    for (int k = 0; k < n - 2; k++) {
        size_t seg_len = starts[k] - last_end;
        memcpy(out + out_len, g_kqvm_term_input_buf + last_end, seg_len);
        out_len += seg_len;
        last_end = ends[k];
    }
    size_t tail_len = g_kqvm_term_input_len - last_end;
    memcpy(out + out_len, g_kqvm_term_input_buf + last_end, tail_len);
    out_len += tail_len;

    memcpy(g_kqvm_term_input_buf, out, out_len);
    g_kqvm_term_input_len = out_len;
    free(out);
}

typedef struct {
    int32_t timeout_ms;
} kqvm_term_read_raw_ctx_t;

static kqvm_val_t kqvm_term_read_raw_work(kqvm_cpu_t* cpu, void* raw_ctx, int* out_faulted) {
    kqvm_term_read_raw_ctx_t* ctx = (kqvm_term_read_raw_ctx_t*)raw_ctx;
    int32_t timeout_ms = ctx->timeout_ms;
    pal_free(ctx);
    *out_faulted = 0;

    char token[64];
    size_t tok_len = 0;
    char chunk[1024];
    int flushed = 0;

    pal_mutex_lock(g_kqvm_term_input_mutex);
    for (;;) {
        kqvm_term_prune_excess_drag_events_locked();
        tok_len = kqvm_term_pop_next_token_locked(token, sizeof(token), 0);
        if (tok_len > 0) {
            break;
        }

        /* A lone/partial escape sequence resolves with a short timeout (40ms)
         * to disambiguate a standalone ESC keypress (a human does not type
         * ESC and the next key within 40ms) -- never LONGER than the caller's own requested wait.
         */
        int64_t wait_ms = (timeout_ms >= 0) ? (int64_t)timeout_ms : -1;
        if (g_kqvm_term_input_len > 0 && g_kqvm_term_input_buf[0] == (char)KQVM_TERM_ESC &&
            (wait_ms < 0 || wait_ms > 40)) {
            wait_ms = 40;
        }
        /* One key at a time: what follows it stays in the terminal, for the next
         * reader of stdin once raw mode is left. A mouse reports in floods, which
         * are read whole to be coalesced.
         */
        size_t want = g_kqvm_term_mouse_seen ? sizeof(chunk) : pal_term_read_min();
        pal_mutex_unlock(g_kqvm_term_input_mutex);

        if (!flushed) {
            pal_flush_stdout();
            flushed = 1;
        }
        long got = pal_term_read(chunk, want, wait_ms);

        pal_mutex_lock(g_kqvm_term_input_mutex);
        if (got > 0) {
            kqvm_term_input_append_locked(chunk, (size_t)got);
            continue;
        }
        if (got == 0 && g_kqvm_term_input_len > 0) {
            tok_len = kqvm_term_pop_next_token_locked(token, sizeof(token), 1);
        }
        break;
    }
    if (tok_len >= 3 && memcmp(token, "\x1b[<", 3) == 0) {
        g_kqvm_term_mouse_seen = 1;
    }
    pal_mutex_unlock(g_kqvm_term_input_mutex);

    if (tok_len == 0) {
        uint64_t addr = kqvm_cpu_alloc_string_result(cpu, NULL, 0);
        return kqvm_val_address(KQVM_TYPE_STRING, addr);
    }
    uint64_t addr = kqvm_cpu_alloc_string_result(cpu, token, tok_len < sizeof(token) ? tok_len : sizeof(token));
    return kqvm_val_address(KQVM_TYPE_STRING, addr);
}

static int kqvm_native_term_read_raw(kqvm_cpu_t* cpu) {
    if (kqvm_cpu_blocking_resume(cpu, KQVM_NATIVE_ID_TERM_READ_RAW)) {
        return 1;
    }
    size_t d0;
    kqvm_val_t timeout_v = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_term_read_raw_ctx_t* ctx = (kqvm_term_read_raw_ctx_t*)pal_alloc(sizeof(kqvm_term_read_raw_ctx_t));
    ctx->timeout_ms = (int32_t)timeout_v.as.i64;
    return kqvm_cpu_blocking_start(cpu, KQVM_NATIVE_ID_TERM_READ_RAW, 1, d0, kqvm_term_read_raw_work, ctx);
}

int kqvm_native_dispatch_term(kqvm_cpu_t* cpu, uint32_t native_id) {
    switch (native_id) {
        case KQVM_NATIVE_ID_TERM_IS_ATTY: return kqvm_native_term_is_atty(cpu);
        case KQVM_NATIVE_ID_TERM_GET_SIZE: return kqvm_native_term_get_size(cpu);
        case KQVM_NATIVE_ID_TERM_IS_UTF8: return kqvm_native_term_is_utf8(cpu);
        case KQVM_NATIVE_ID_TERM_CHAR_WIDTH: return kqvm_native_term_char_width(cpu);
        case KQVM_NATIVE_ID_TERM_RAW_ENTER: return kqvm_native_term_raw_enter(cpu);
        case KQVM_NATIVE_ID_TERM_RAW_EXIT: return kqvm_native_term_raw_exit(cpu);
        case KQVM_NATIVE_ID_TERM_READ_RAW: return kqvm_native_term_read_raw(cpu);
        default:
            cpu->fault_opcode = KQVM_OP_CALLN;
            cpu->status = KQVM_STATUS_FAULTED;
            return 0;
    }
}
#endif /* KQVM_ENABLE_TERM */
