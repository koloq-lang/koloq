/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* DAP server of `kqvm-dbg`: Breakpoints: by line, their conditions, hit conditions and logpoints, the exception filters, function breakpoints.
 * Part of the DAP server (dap_server.c and the dap_*.c beside it); what the parts share
 * is in dap_internal.h. */

#include "kqvm/kqvm_config.h"

#if KQVM_ENABLE_DEBUG

#include "kqvm/cpu.h"
#include "kqvm/opcode.h"
#include "kqvm/dap.h"
#include "kqvm/vm.h"   /* the frames are read from the VM's structures, with no call into core */
#include "kqvm/dap_json.h"
#include "kqvm/debuginfo.h"
#include "kqvm/pal.h"
#include "kqvm/memory.h"
#include "kqvm/actor.h"
#include "kqvm/rtti.h"
#include "kqvm/verify.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include "dap_internal.h"

/* ---- Breakpoints ---------------------------------------------------------------- */

const char* kqvm_dap_basename(const char* path) {
    return pal_path_basename(path); /* `\` is a separator too on Windows */
}


/* Two paths naming the same file: equal, `/` and `\\` alike. */
static int kqvm_dap_same_path(const char* a, const char* b) {
    for (; *a != '\0' && *b != '\0'; a++, b++) {
        int sa = (*a == '/' || *a == '\\');
        int sb = (*b == '/' || *b == '\\');
        if (sa != sb || (!sa && *a != *b)) {
            return 0;
        }
    }
    return *a == *b;
}

/* The directory `sourceRoots` gives `package`, NULL when none. The files of no package (a
 * program compiled outside one: `kqc primes.kq`) have the root of the key "", when the client
 * gives one. */
static const char* kqvm_dap_root_of(const char* package) {
    if (package == NULL) {
        package = "";
    }
    for (size_t i = 0; i < g_dap.root_count; i++) {
        if (strcmp(g_dap.root_names[i], package) == 0) {
            return g_dap.root_dirs[i];
        }
    }
    return NULL;
}

/* pal_path_join, keeping the separator the root already uses: under Windows
 * a root the client gave as "C:/dir" yields "C:/dir/file", the form the
 * client compares its own paths with, not "C:/dir\file". */
static int kqvm_dap_join_root(const char* root, const char* rel, char* out, size_t cap) {
    if (!pal_path_join(root, rel, out, cap)) {
        return 0;
    }
    size_t len = strlen(root);
    if (strchr(root, '\\') == NULL && strchr(root, '/') != NULL && strncmp(out, root, len) == 0 && out[len] == '\\') {
        out[len] = '/';
    }
    return 1;
}

/* Where DEBUG file `file_index` is on this machine: a relative path
 * against the root of its package (`sourceRoots`; the key "" for a file of
 * no package), else against the program's directory -- the first that exists. Sets
 * `*found` to whether such a file exists; the recorded path otherwise. */
const char* kqvm_dap_resolved_path(uint16_t file_index, int* found) {
    const kqvm_debug_t* d = g_dap.debug;
    *found = 0;
    const char* recorded = kqvm_dap_file_path(file_index);
    if (d == NULL || recorded == NULL) {
        return recorded;
    }
    if (g_dap.resolved == NULL) {
        g_dap.resolved = (char**)calloc(d->file_count > 0 ? d->file_count : 1, sizeof(char*));
        g_dap.resolved_found = (signed char*)malloc(d->file_count > 0 ? d->file_count : 1);
        if (g_dap.resolved == NULL || g_dap.resolved_found == NULL) {
            return recorded;
        }
        memset(g_dap.resolved_found, -1, d->file_count > 0 ? d->file_count : 1);
    }
    if (g_dap.resolved_found[file_index] < 0) {
        char candidate[4200];
        int exists = 0;
        if (pal_path_is_absolute(recorded)) {
            snprintf(candidate, sizeof(candidate), "%s", recorded);
            exists = pal_path_exists(candidate);
        } else {
            const char* root = kqvm_dap_root_of(kqvm_debug_file_package(d, file_index));
            if (root != NULL && kqvm_dap_join_root(root, recorded, candidate, sizeof(candidate)) && pal_path_exists(candidate)) {
                exists = 1;
            } else {
                const char* base = kqvm_dap_basename(g_dap.program);
                snprintf(candidate, sizeof(candidate), "%.*s%s", (int)(base - g_dap.program), g_dap.program, recorded);
                exists = pal_path_exists(candidate);
            }
            if (!exists) {
                snprintf(candidate, sizeof(candidate), "%s", recorded);
            }
        }
        g_dap.resolved[file_index] = kqvm_dap_strdup(candidate);
        g_dap.resolved_found[file_index] = (signed char)exists;
    }
    *found = g_dap.resolved_found[file_index];
    return g_dap.resolved[file_index] != NULL ? g_dap.resolved[file_index] : recorded;
}

/* Does DEBUG file `file_index` name the client's source path? A file found
 * on this machine is compared by its resolved path (so two files of the
 * same name in two modules or packages are not confused); one not found,
 * by name alone: equal, same base name, or equal once resolved
 * against the program's directory. */
static int kqvm_dap_same_source(uint16_t file_index, const char* requested) {
    int found = 0;
    const char* resolved = kqvm_dap_resolved_path(file_index, &found);
    if (found && requested != NULL) {
        return kqvm_dap_same_path(resolved, requested);
    }
    const char* recorded = kqvm_dap_file_path(file_index);
    if (recorded == NULL || requested == NULL || recorded[0] == '\0' || requested[0] == '\0') {
        return 0;
    }
    if (strcmp(recorded, requested) == 0) {
        return 1;
    }
    if (strcmp(kqvm_dap_basename(recorded), kqvm_dap_basename(requested)) == 0) {
        return 1;
    }
    if (!pal_path_is_absolute(recorded)) {
        char joined[4200];
        const char* base = kqvm_dap_basename(g_dap.program);
        int dir_len = (int)(base - g_dap.program);
        snprintf(joined, sizeof(joined), "%.*s%s", dir_len, g_dap.program, recorded);
        if (strcmp(joined, requested) == 0) {
            return 1;
        }
    }
    return 0;
}

const char* kqvm_dap_file_path(uint16_t file_index) {
    const kqvm_debug_t* d = g_dap.debug;
    if (d == NULL || file_index >= d->file_count) {
        return NULL;
    }
    uint32_t idx = d->file_path_idx[file_index];
    return idx < d->string_count ? d->strings[idx] : NULL;
}


/* The other runs of `line` in `source` after the one at `first`: the first offset of each run
 * of entries of that line (a run starts where the entry before is another line, another file or
 * another function). The compiler gives a statement one run per function, so a line has more
 * than one only where its code was copied: a finally at each exit of its try, a generic
 * function's body in each instance, a lambda's body written on the line that holds it.
 * Returns their number, written to a malloc'd *out (NULL when none). */
static uint32_t kqvm_dap_line_copies(const char* source, uint32_t line, uint32_t first, uint32_t** out) {
    const kqvm_debug_t* d = g_dap.debug;
    uint32_t* list = NULL;
    uint32_t count = 0, cap = 0;
    *out = NULL;
    for (uint32_t i = 0; d != NULL && i < d->line_count; i++) {
        const kqvm_debug_line_t* e = &d->lines[i];
        if (e->line != line || e->offset == first || e->offset >= g_dap.text_size ||
            !kqvm_dap_same_source(e->file_index, source)) {
            continue;
        }
        if (i > 0) {
            const kqvm_debug_line_t* p = &d->lines[i - 1];
            if (p->line == line && p->file_index == e->file_index &&
                kqvm_dap_function_at(p->offset) == kqvm_dap_function_at(e->offset)) {
                continue;               /* the same run, carried on */
            }
        }
        if (count == cap) {
            uint32_t ncap = cap == 0 ? 4u : cap * 2u;
            uint32_t* grown = realloc(list, ncap * sizeof(*list));
            if (grown == NULL) {
                break;                  /* out of memory: the copies found so far */
            }
            list = grown;
            cap = ncap;
        }
        list[count++] = e->offset;
    }
    *out = list;
    return count;
}

/* The instruction a source line breaks on: that line's first bytecode, or,
 * when the line has none, the nearest following line of the same file.
 * Returns 0 when the file has nothing at or after `line`. */
static int kqvm_dap_resolve_line(const char* source, int line, uint32_t* out_offset, int* out_line) {
    const kqvm_debug_t* d = g_dap.debug;
    if (d == NULL) {
        return 0;
    }
    int found = 0;
    uint32_t best_off = 0;
    uint32_t best_line = 0;
    for (uint32_t i = 0; i < d->line_count; i++) {
        const kqvm_debug_line_t* e = &d->lines[i];
        if (e->line < (uint32_t)line || !kqvm_dap_same_source(e->file_index, source)) {
            continue;
        }
        /* lines[] is sorted by offset: the first entry of a line is its
         * first bytecode. */
        if (!found || e->line < best_line) {
            found = 1;
            best_line = e->line;
            best_off = e->offset;
        }
        if (best_line == (uint32_t)line) {
            break;
        }
    }
    if (!found || best_off >= g_dap.text_size) {
        return 0;
    }
    *out_offset = best_off;
    *out_line = (int)best_line;
    return 1;
}

char* kqvm_dap_dup_opt(const kqvm_json_t* obj, const char* key) {
    const char* v = kqvm_json_get_string(obj, key);
    return (v != NULL && v[0] != '\0') ? kqvm_dap_strdup(v) : NULL;
}

/* Removes the breakpoints of `source` (or every function breakpoint when
 * `functions`). */
static void kqvm_dap_clear_bps(const char* source, int functions) {
    size_t w = 0;
    for (size_t r = 0; r < g_dap.bp_len; r++) {
        struct kqvm_dap_bp* b = &g_dap.bps[r];
        if (functions ? b->is_function : (!b->is_function && strcmp(b->source, source) == 0)) {
            KQVM_DBG_STORE(&g_dap.bp_mark[b->offset], (unsigned char)(KQVM_DBG_LOAD(&g_dap.bp_mark[b->offset]) - 1));
            for (uint32_t c = 0; c < b->copy_count; c++) {
                KQVM_DBG_STORE(&g_dap.bp_mark[b->copies[c]], (unsigned char)(KQVM_DBG_LOAD(&g_dap.bp_mark[b->copies[c]]) - 1));
            }
            free(b->copies);
            KQVM_DBG_STORE(&g_dap.bp_count, KQVM_DBG_LOAD(&g_dap.bp_count) - 1);
            free(b->condition);
            free(b->hit_condition);
            free(b->log_message);
            continue;
        }
        g_dap.bps[w++] = g_dap.bps[r];
    }
    g_dap.bp_len = w;
}

/* Removes every breakpoint, of a source or of a function, and the exception filters: a
 * client that detaches leaves none behind. mx held. */
void kqvm_dap_clear_all_bps(void) {
    kqvm_dap_clear_bps(NULL, 1);
    while (g_dap.bp_len > 0) {
        kqvm_dap_clear_bps(g_dap.bps[0].source, 0);
    }
    g_dap.exc_all = 0;
    g_dap.exc_uncaught = 0;
    g_dap.exc_panic = 0;
}

void kqvm_dap_on_set_breakpoints(const kqvm_json_t* req) {
    kqvm_json_t* args = kqvm_json_get(req, "arguments");
    const char* source = kqvm_json_get_string(kqvm_json_get(args, "source"), "path");
    if (source == NULL) {
        source = "";
    }
    /* The requested lines: `breakpoints` (DAP) or the older `lines`. */
    kqvm_json_t* list = kqvm_json_get(args, "breakpoints");
    kqvm_json_t* lines = kqvm_json_get(args, "lines");
    kqvm_json_t* result = kqvm_json_array();

    pal_mutex_lock(g_dap.mx);
    if (g_dap.bp_mark == NULL) {
        /* No program yet: nothing to resolve against, answered empty. */
        pal_mutex_unlock(g_dap.mx);
        kqvm_json_t* body = kqvm_json_object();
        kqvm_json_set(body, "breakpoints", result);
        kqvm_dap_respond(req, 1, body, NULL);
        return;
    }
    kqvm_dap_clear_bps(source, 0);
    size_t n = 0;
    if (list != NULL && list->kind == KQVM_JSON_ARRAY) {
        n = list->count;
    } else if (lines != NULL && lines->kind == KQVM_JSON_ARRAY) {
        n = lines->count;
    }
    for (size_t i = 0; i < n; i++) {
        int line;
        const kqvm_json_t* item = NULL;
        if (list != NULL && list->kind == KQVM_JSON_ARRAY) {
            item = list->items[i];
            line = (int)kqvm_json_get_int(item, "line", 0);
        } else {
            kqvm_json_t* v = lines->items[i];
            line = (v->kind == KQVM_JSON_NUMBER) ? (int)(v->is_int ? v->i64 : (int64_t)v->num) : 0;
        }
        kqvm_json_t* info = kqvm_json_object();
        uint32_t offset;
        int actual;
        if (kqvm_dap_resolve_line(source, line, &offset, &actual)) {
            if (g_dap.bp_len == g_dap.bp_cap) {
                size_t cap = g_dap.bp_cap == 0 ? 8 : g_dap.bp_cap * 2;
                void* grown = realloc(g_dap.bps, cap * sizeof(*g_dap.bps));
                if (grown != NULL) {
                    g_dap.bps = grown;
                    g_dap.bp_cap = cap;
                }
            }
            if (g_dap.bp_len < g_dap.bp_cap) {
                struct kqvm_dap_bp* bp = &g_dap.bps[g_dap.bp_len++];
                memset(bp, 0, sizeof(*bp));
                bp->id = g_dap.next_bp_id++;
                snprintf(bp->source, sizeof(bp->source), "%s", source);
                bp->line = actual;
                bp->offset = offset;
                bp->condition = kqvm_dap_dup_opt(item, "condition");
                bp->hit_condition = kqvm_dap_dup_opt(item, "hitCondition");
                bp->log_message = kqvm_dap_dup_opt(item, "logMessage");
                KQVM_DBG_STORE(&g_dap.bp_mark[offset], (unsigned char)(KQVM_DBG_LOAD(&g_dap.bp_mark[offset]) + 1));
                /* every copy of the line stops too */
                bp->copy_count = kqvm_dap_line_copies(source, (uint32_t)actual, offset, &bp->copies);
                for (uint32_t c = 0; c < bp->copy_count; c++) {
                    KQVM_DBG_STORE(&g_dap.bp_mark[bp->copies[c]], (unsigned char)(KQVM_DBG_LOAD(&g_dap.bp_mark[bp->copies[c]]) + 1));
                }
                KQVM_DBG_STORE(&g_dap.bp_count, KQVM_DBG_LOAD(&g_dap.bp_count) + 1);
                kqvm_json_set(info, "id", kqvm_json_int(bp->id));
                kqvm_json_set(info, "verified", kqvm_json_bool(1));
                /* The line it will actually stop on: a line with no code
                 * moves to the next one that has some. */
                kqvm_json_set(info, "line", kqvm_json_int(actual));
                if (bp->log_message != NULL) kqvm_json_set(info, "logMessage", kqvm_json_string(bp->log_message));
                if (bp->condition != NULL) kqvm_json_set(info, "condition", kqvm_json_string(bp->condition));
                if (bp->hit_condition != NULL) kqvm_json_set(info, "hitCondition", kqvm_json_string(bp->hit_condition));
            }
        } else {
            char message[1200];
            snprintf(message, sizeof(message), "No code at line %d in %s", line, source);
            kqvm_json_set(info, "id", kqvm_json_int(-1));
            kqvm_json_set(info, "verified", kqvm_json_bool(0));
            kqvm_json_set(info, "line", kqvm_json_int(line));
            kqvm_json_set(info, "message", kqvm_json_string(message));
        }
        kqvm_json_push(result, info);
    }
    pal_mutex_unlock(g_dap.mx);
    kqvm_json_t* body = kqvm_json_object();
    kqvm_json_set(body, "breakpoints", result);
    kqvm_dap_respond(req, 1, body, NULL);
}

/* ---- Conditions, hit conditions, logpoints ---------------------------- */

/* The hit conditions understood: "5" / "== 5", "> 5" ">= 5" "< 5" "<= 5"
 * "!= 5", "% 5" / "% 5 == r". */
int kqvm_dap_hit_matches(const char* hc, int count) {
    while (*hc == ' ') hc++;
    if (*hc == '\0') return 1;
    if (*hc == '%') {
        char* end;
        long mod = strtol(hc + 1, &end, 10);
        long want = 0;
        const char* eq = strstr(end, "==");
        if (eq != NULL) want = strtol(eq + 2, NULL, 10);
        return mod != 0 && (count % mod) == want;
    }
    static const char* ops[] = {">=", "<=", "!=", "==", ">", "<"};
    for (int k = 0; k < 6; k++) {
        size_t n = strlen(ops[k]);
        if (strncmp(hc, ops[k], n) == 0) {
            long t = strtol(hc + n, NULL, 10);
            switch (k) {
                case 0: return count >= t;
                case 1: return count <= t;
                case 2: return count != t;
                case 3: return count == t;
                case 4: return count > t;
                default: return count < t;
            }
        }
    }
    return count == strtol(hc, NULL, 10);
}

/* Replaces each {expr} of a logpoint message by its value (strings without
 * quotes, as the language's own interpolation), or <expr: error>. */
static void kqvm_dap_interpolate(const char* msg, kqvm_dap_text_t* out) {
    const char* p = msg;
    while (*p) {
        const char* open = strchr(p, '{');
        const char* close = open != NULL ? strchr(open, '}') : NULL;
        if (open == NULL || close == NULL) {
            kqvm_dap_text(out, "%s", p);
            return;
        }
        kqvm_dap_text(out, "%.*s", (int)(open - p), p);
        char expr[512];
        snprintf(expr, sizeof(expr), "%.*s", (int)(close - open - 1), open + 1);
        char value[512];
        int truthy;
        if (kqvm_dap_eval_text(expr, value, sizeof(value), &truthy, 1)) {
            kqvm_dap_text(out, "%s", value);
        } else {
            kqvm_dap_text(out, "<%s: error>", expr);
        }
        p = close + 1;
    }
}

/* At a breakpoint address: counts the hit of each breakpoint there, runs its
 * logpoint, and returns the stop reason when one of them stops. The
 * conditions read `cpu` (the view) while `mx` is held. */
const char* kqvm_dap_breakpoint_decision(kqvm_cpu_t* cpu, uint32_t offset) {
    const char* reason = NULL;
    pal_mutex_lock(g_dap.mx);
    g_dap.view_cpu = cpu;
    size_t var_len = g_dap.var_len; /* a stop's handed-out values stay valid */
    for (size_t i = 0; i < g_dap.bp_len; i++) {
        struct kqvm_dap_bp* b = &g_dap.bps[i];
        int here = b->offset == offset;
        for (uint32_t c = 0; !here && c < b->copy_count; c++) {
            here = b->copies[c] == offset;
        }
        if (!here) {
            continue;
        }
        b->hit_count++;
        if (b->hit_condition != NULL && !kqvm_dap_hit_matches(b->hit_condition, b->hit_count)) {
            continue;
        }
        if (b->condition != NULL) {
            char value[64];
            int truthy = 0;
            if (!kqvm_dap_eval_text(b->condition, value, sizeof(value), &truthy, 0) || !truthy) {
                continue; /* a condition that fails to evaluate does not stop */
            }
        }
        if (b->log_message != NULL) {
            kqvm_dap_text_t t = {{0}, 0};
            kqvm_dap_interpolate(b->log_message, &t);
            kqvm_dap_text(&t, "\n");
            kqvm_json_t* body = kqvm_json_object();
            kqvm_json_set(body, "category", kqvm_json_string("console"));
            kqvm_json_set(body, "output", kqvm_json_string(t.buf));
            kqvm_dap_event("output", body);
            continue;
        }
        if (reason == NULL) {
            reason = b->is_function ? "function breakpoint" : "breakpoint";
            g_dap.hit_line = b->line;
        }
    }
    g_dap.var_len = var_len;
    pal_mutex_unlock(g_dap.mx);
    return reason;
}

void kqvm_dap_on_evaluate(const kqvm_json_t* req) {
    kqvm_json_t* args = kqvm_json_get(req, "arguments");
    const char* expr = kqvm_json_get_string(args, "expression");
    int64_t frame_id = kqvm_json_get_int(args, "frameId", 0);
    int frame = (int)(frame_id % 1000);
    kqvm_json_t* body = kqvm_json_object();
    pal_mutex_lock(g_dap.mx);
    kqvm_ev_t v;
    kqvm_ev_ctx_t ctx;
    int native = 0;
    if (KQVM_DBG_LOAD(&g_dap.stopped) && !kqvm_dap_view_thread(frame_id / 1000 + 1)) {
        frame = -1; /* no frame: globals only */
        native = g_dap.view_native;
        if (g_dap.view_cpu == NULL && !native) {
            /* the globals are the root's memory: read when it is */
            native = !kqvm_dap_cpu_readable(g_dap.root_cpu);
            if (!native) g_dap.view_cpu = g_dap.root_cpu;
        }
    }
    if (native) {
        kqvm_json_set(body, "result", kqvm_json_string("Error: " KQVM_DAP_RUNS_NATIVE));
        kqvm_json_set(body, "type", kqvm_json_string("error"));
        kqvm_json_set(body, "variablesReference", kqvm_json_int(0));
    } else if (!KQVM_DBG_LOAD(&g_dap.stopped)) {
        kqvm_json_set(body, "result", kqvm_json_string("Error: the program is running"));
        kqvm_json_set(body, "type", kqvm_json_string("error"));
        kqvm_json_set(body, "variablesReference", kqvm_json_int(0));
    } else if (!kqvm_dap_eval(expr != NULL ? expr : "", frame, &v, &ctx)) {
        char msg[200];
        snprintf(msg, sizeof(msg), "Error: %s", ctx.error);
        kqvm_json_set(body, "result", kqvm_json_string(msg));
        kqvm_json_set(body, "type", kqvm_json_string("error"));
        kqvm_json_set(body, "variablesReference", kqvm_json_int(0));
    } else {
        kqvm_dap_text_t t = {{0}, 0};
        const char* type = "int";
        int ref = 0;
        char* owned_type = NULL;
        switch (v.kind) {
            case EV_NIL: kqvm_dap_text(&t, "nil"); type = "nil"; break;
            case EV_INT: kqvm_dap_text(&t, "%lld", (long long)v.i); break;
            case EV_BOOL: kqvm_dap_text(&t, "%s", v.i ? "true" : "false"); type = "bool"; break;
            case EV_FLOAT: {
                char b[40];
                for (int prec = 15; prec <= 17; prec++) {
                    snprintf(b, sizeof(b), "%.*g", prec, v.f);
                    if (strtod(b, NULL) == v.f) break;
                }
                kqvm_dap_text(&t, "%s", b);
                type = "float";
                break;
            }
            case EV_STR: kqvm_dap_quote(&t, (const uint8_t*)v.s, (uint32_t)strlen(v.s)); type = "string"; break;
            default: {
                kqvm_type_id_t shown = kqvm_dap_shown_type(v.type, v.place);
                uint64_t mem_ref;
                ref = kqvm_dap_format(shown, v.place, &t, &mem_ref);
                owned_type = kqvm_dap_type_str(shown);
                type = owned_type != NULL ? owned_type : "";
            }
        }
        kqvm_json_set(body, "result", kqvm_json_string(t.buf));
        kqvm_json_set(body, "type", kqvm_json_string(type));
        kqvm_json_set(body, "variablesReference", kqvm_json_int(ref));
        free(owned_type);
        kqvm_ev_free(&v);
    }
    pal_mutex_unlock(g_dap.mx);
    kqvm_dap_respond(req, 1, body, NULL);
}

/* ---- Exceptions ----------------------------------------------------------- */

void kqvm_dap_on_set_exception_breakpoints(const kqvm_json_t* req) {
    kqvm_json_t* filters = kqvm_json_get(kqvm_json_get(req, "arguments"), "filters");
    int all = 0, uncaught = 0, panic = 0;
    for (size_t i = 0; filters != NULL && filters->kind == KQVM_JSON_ARRAY && i < filters->count; i++) {
        const kqvm_json_t* f = filters->items[i];
        if (f->kind != KQVM_JSON_STRING) continue;
        if (strcmp(f->str, "all") == 0) all = 1;
        if (strcmp(f->str, "uncaught") == 0) uncaught = 1;
        if (strcmp(f->str, "actor_panic") == 0) panic = 1;
    }
    pal_mutex_lock(g_dap.mx);
    g_dap.exc_all = all;
    g_dap.exc_uncaught = uncaught;
    g_dap.exc_panic = panic;
    pal_mutex_unlock(g_dap.mx);
    kqvm_json_t* body = kqvm_json_object();
    kqvm_json_set(body, "breakpoints", kqvm_json_array());
    kqvm_dap_respond(req, 1, body, NULL);
}

static void kqvm_dap_report_exception(kqvm_cpu_t* cpu, uint64_t exc_obj_addr);

/* The exception thrown at word `word`; `caught` when a handler of the program takes it
 * (kqvm_vm_will_catch). `uncaught` is for the program, `actor_panic` for an actor's crash --
 * before onError and supervision see it; the stop is on the throw's word. */
void kqvm_dap_on_exception(kqvm_cpu_t* cpu, uint64_t exc_obj_addr, uint32_t word, int caught) {
    if (exc_obj_addr == 0 || kqvm_dap_function_at(word) == NULL) {
        return;                            /* a finally's rethrow (reported at its throw), a library's code */
    }
    int is_actor = cpu->self_actor != NULL;
    if (!g_dap.exc_all && !(is_actor ? g_dap.exc_panic : g_dap.exc_uncaught)) {
        return;
    }
    if (exc_obj_addr == g_dap.last_exc_addr && cpu == g_dap.last_exc_cpu) {
        return;
    }
    if (!g_dap.exc_all && caught) {
        return;
    }
    pal_mutex_lock(g_dap.mx);
    KQVM_DBG_STORE(&g_dap.throw_cpu, cpu);
    KQVM_DBG_STORE(&g_dap.throw_word, word);
    pal_mutex_unlock(g_dap.mx);
    kqvm_dap_report_exception(cpu, exc_obj_addr);
}

/* The exception's report: its type, message and stack at the throw (exceptionInfo), then the stop. */
static void kqvm_dap_report_exception(kqvm_cpu_t* cpu, uint64_t exc_obj_addr) {
    int is_actor = cpu->self_actor != NULL;
    g_dap.last_exc_addr = exc_obj_addr;
    g_dap.last_exc_cpu = cpu;

    /* Type name and message, then the stack at the throw. */
    const kqvm_rtti_table_t* rtti = kqvm_dap_rtti();
    kqvm_type_id_t type = 0;
    char type_name[128] = "Exception";
    if (kqvm_heap_resolve_object_type(cpu->mem, exc_obj_addr, &type)) {
        const kqvm_type_desc_t* d = kqvm_rtti_get(rtti, type);
        const char* n = d != NULL ? kqvm_rtti_string(rtti, d->name_idx) : NULL;
        if (n != NULL && n[0] != '\0') snprintf(type_name, sizeof(type_name), "%s", n);
    }
    char message[512] = "";
    int64_t off;
    if (type != 0 && kqvm_rtti_field_offset_by_name(rtti, type, "message", &off)) {
        uint64_t str = 0;
        memcpy(&str, kqvm_mem_ptr(cpu->mem, exc_obj_addr + (uint64_t)off), 8);
        uint32_t len = 0;
        const uint8_t* bytes = str != 0 ? kqvm_string_bytes(cpu->mem, str, &len) : NULL;
        if (bytes != NULL) snprintf(message, sizeof(message), "%.*s", (int)len, (const char*)bytes);
    }
    char desc[760];
    if (is_actor) {
        snprintf(desc, sizeof(desc), "%s: %s in Actor #%llu", type_name, message, (unsigned long long)cpu->actor_id);
    } else {
        snprintf(desc, sizeof(desc), "%s: %s", type_name, message);
    }

    pal_mutex_lock(g_dap.mx);
    g_dap.view_cpu = cpu;
    kqvm_dap_frame_t frames[50];
    int n = kqvm_dap_walk(frames, 50);
    kqvm_dap_text_t trace = {{0}, 0};
    for (int i = 0; i < n; i++) {
        const kqvm_function_desc_t* fn = kqvm_dap_function_at(frames[i].offset);
        char fname[256] = "<unknown>";
        const char* raw = fn != NULL ? kqvm_rtti_string(rtti, fn->name_idx) : NULL;
        if (raw != NULL) kqvm_rtti_demangle_name(raw, fname, sizeof(fname));
        const char* file;
        uint32_t line, col;
        if (kqvm_dap_source_of(frames[i].offset, &file, &line, &col)) {
            kqvm_dap_text(&trace, "%s  at %s (%s:%u)", i > 0 ? "\n" : "", fname, kqvm_dap_basename(file), line);
        } else {
            kqvm_dap_text(&trace, "%s  at %s", i > 0 ? "\n" : "", fname);
        }
    }
    kqvm_json_free(g_dap.exc_info);
    kqvm_json_t* info = kqvm_json_object();
    kqvm_json_set(info, "exceptionId", kqvm_json_string(type_name));
    kqvm_json_set(info, "description", kqvm_json_string(desc));
    kqvm_json_set(info, "breakMode", kqvm_json_string("always"));
    kqvm_json_t* details = kqvm_json_object();
    kqvm_json_set(details, "message", kqvm_json_string(message));
    kqvm_json_set(details, "typeName", kqvm_json_string(type_name));
    char fallback[64];
    snprintf(fallback, sizeof(fallback), is_actor ? "at Actor #%llu" : "at main", (unsigned long long)cpu->actor_id);
    kqvm_json_set(details, "stackTrace", kqvm_json_string(n > 0 ? trace.buf : fallback));
    kqvm_json_set(info, "details", details);
    kqvm_json_set(info, "threadId", kqvm_json_int((int64_t)cpu->actor_id));
    g_dap.exc_info = info;
    pal_mutex_unlock(g_dap.mx);

    kqvm_dap_stop_at(cpu, "exception", desc);
}

void kqvm_dap_on_exception_info(const kqvm_json_t* req) {
    kqvm_json_t* body = NULL;
    pal_mutex_lock(g_dap.mx);
    if (g_dap.exc_info != NULL) {
        size_t len;
        char* text = kqvm_json_write(g_dap.exc_info, &len);
        body = text != NULL ? kqvm_json_parse(text, len) : NULL; /* a copy */
        free(text);
    }
    pal_mutex_unlock(g_dap.mx);
    if (body == NULL) {
        body = kqvm_json_object();
        kqvm_json_set(body, "exceptionId", kqvm_json_string("None"));
        kqvm_json_set(body, "description", kqvm_json_string("No exception"));
        kqvm_json_set(body, "breakMode", kqvm_json_string("never"));
        kqvm_json_set(body, "details", kqvm_json_null());
    }
    kqvm_dap_respond(req, 1, body, NULL);
}

/* ---- Function breakpoints ---------------------------------------------- */

/* The first word of `fn` on another source line than the declaration's. A function has no
 * prologue there: the header's line entry and the first statement's share its first word, and
 * the header's is the one recorded first (the line lookup gives the last). The start when none. */
uint32_t kqvm_dap_function_body(const kqvm_function_desc_t* fn) {
    const char* file;
    uint32_t first = 0, line, col;
    const kqvm_debug_t* d = g_dap.debug;
    int found = 0;
    for (uint32_t i = 0; d != NULL && i < d->line_count; i++) {
        if (d->lines[i].offset == fn->start_offset) { first = d->lines[i].line; found = 1; break; }
        if (d->lines[i].offset > fn->start_offset) break;
    }
    if (!found && !kqvm_dap_source_of(fn->start_offset, &file, &first, &col)) return fn->start_offset;
    for (uint32_t off = fn->start_offset; off <= fn->end_offset; off++) {
        if (kqvm_dap_source_of(off, &file, &line, &col) && line != first) return off;
    }
    return fn->start_offset;
}

void kqvm_dap_on_set_function_breakpoints(const kqvm_json_t* req) {
    kqvm_json_t* list = kqvm_json_get(kqvm_json_get(req, "arguments"), "breakpoints");
    kqvm_json_t* result = kqvm_json_array();
    pal_mutex_lock(g_dap.mx);
    if (g_dap.bp_mark != NULL) {
        kqvm_dap_clear_bps(NULL, 1);
    }
    const kqvm_rtti_table_t* rtti = g_dap.root_cpu != NULL ? kqvm_dap_rtti() : NULL;
    for (size_t i = 0; list != NULL && list->kind == KQVM_JSON_ARRAY && i < list->count; i++) {
        const kqvm_json_t* item = list->items[i];
        const char* want = kqvm_json_get_string(item, "name");
        kqvm_json_t* info = kqvm_json_object();
        const kqvm_function_desc_t* found = NULL;
        /* the functions: the RTTI's, or kqvm's as kqvm_dap_attach made them */
        const kqvm_function_desc_t* table = g_dap.fns != NULL ? g_dap.fns : rtti != NULL ? rtti->functions : NULL;
        size_t count = g_dap.fns != NULL ? g_dap.fns_len : rtti != NULL ? rtti->function_count : 0;
        for (size_t f = 0; want != NULL && rtti != NULL && f < count && found == NULL; f++) {
            const char* raw = kqvm_rtti_string(rtti, table[f].name_idx);
            char name[256];
            if (raw == NULL) continue;
            kqvm_rtti_demangle_name(raw, name, sizeof(name));
            /* the source name (`square`, `Counter@hit`) or the compiled one */
            if (strcmp(name, want) == 0 || strcmp(raw, want) == 0) found = &table[f];
        }
        /* Stops on the first instruction of the body, past the ENTER that
         * links the frame: the parameters are readable there. */
        uint32_t at = found != NULL ? kqvm_dap_function_body(found) : 0;
        if (found != NULL && g_dap.bp_mark != NULL && at < g_dap.text_size) {
            if (g_dap.bp_len == g_dap.bp_cap) {
                size_t cap = g_dap.bp_cap == 0 ? 8 : g_dap.bp_cap * 2;
                void* grown = realloc(g_dap.bps, cap * sizeof(*g_dap.bps));
                if (grown != NULL) { g_dap.bps = grown; g_dap.bp_cap = cap; }
            }
            if (g_dap.bp_len < g_dap.bp_cap) {
                struct kqvm_dap_bp* bp = &g_dap.bps[g_dap.bp_len++];
                memset(bp, 0, sizeof(*bp));
                bp->id = g_dap.next_bp_id++;
                bp->is_function = 1;
                bp->offset = at;
                bp->condition = kqvm_dap_dup_opt(item, "condition");
                bp->hit_condition = kqvm_dap_dup_opt(item, "hitCondition");
                KQVM_DBG_STORE(&g_dap.bp_mark[bp->offset], (unsigned char)(KQVM_DBG_LOAD(&g_dap.bp_mark[bp->offset]) + 1));
                KQVM_DBG_STORE(&g_dap.bp_count, KQVM_DBG_LOAD(&g_dap.bp_count) + 1);
                kqvm_json_set(info, "id", kqvm_json_int(bp->id));
                kqvm_json_set(info, "verified", kqvm_json_bool(1));
                const char* file;
                uint32_t line, col;
                if (kqvm_dap_source_of(at, &file, &line, &col)) {
                    bp->line = (int)line;
                    kqvm_json_set(info, "line", kqvm_json_int(line));
                    kqvm_json_set(info, "source", kqvm_dap_source_json(at, file));
                }
            }
        } else {
            char message[300];
            snprintf(message, sizeof(message), "No function named '%s'", want != NULL ? want : "");
            kqvm_json_set(info, "id", kqvm_json_int(-1));
            kqvm_json_set(info, "verified", kqvm_json_bool(0));
            kqvm_json_set(info, "message", kqvm_json_string(message));
        }
        kqvm_json_push(result, info);
    }
    pal_mutex_unlock(g_dap.mx);
    kqvm_json_t* body = kqvm_json_object();
    kqvm_json_set(body, "breakpoints", result);
    kqvm_dap_respond(req, 1, body, NULL);
}

#endif /* KQVM_ENABLE_DEBUG */
