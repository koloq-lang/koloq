/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* DAP server of `kqvm-dbg`: `evaluate`: expressions on a stopped program.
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

/* ---- evaluate ------------------------------------------------------------
 *
 * A sandboxed evaluator, over the stopped program's memory
 * only -- never a VM call: literals,
 * variables (locals, parameters, globals), `.field`, `[index]`, `.len()`,
 * `len(x)`, arithmetic, bitwise, comparison and logical operators. Also
 * what conditional breakpoints and logpoints evaluate.
 */

void kqvm_ev_free(kqvm_ev_t* v) {
    if (v->kind == EV_STR) {
        free(v->s);
    }
    v->s = NULL;
}

static kqvm_ev_t kqvm_ev_fail(kqvm_ev_ctx_t* c, const char* msg) {
    if (c->error[0] == '\0') {
        snprintf(c->error, sizeof(c->error), "%s", msg);
    }
    kqvm_ev_t v = {EV_NIL, 0, 0, NULL, 0, 0};
    return v;
}

static void kqvm_ev_ws(kqvm_ev_ctx_t* c) {
    while (*c->p == ' ' || *c->p == '\t') c->p++;
}

static int kqvm_ev_accept(kqvm_ev_ctx_t* c, const char* tok) {
    kqvm_ev_ws(c);
    size_t n = strlen(tok);
    if (strncmp(c->p, tok, n) != 0) {
        return 0;
    }
    /* a word operator must end at a word boundary */
    if ((tok[0] >= 'a' && tok[0] <= 'z') && ((c->p[n] >= 'a' && c->p[n] <= 'z') || (c->p[n] >= 'A' && c->p[n] <= 'Z') ||
                                              (c->p[n] >= '0' && c->p[n] <= '9') || c->p[n] == '_')) {
        return 0;
    }
    c->p += n;
    return 1;
}

/* Reads a stored value into a scalar; a reference (class, array,
 * pointer) stays a place. */
static kqvm_ev_t kqvm_ev_load(kqvm_ev_ctx_t* c, kqvm_ev_t v) {
    if (v.kind != EV_PLACE) {
        return v;
    }
    kqvm_type_id_t t = kqvm_dap_shown_type(v.type, v.place);
    const uint8_t* p = kqvm_mem_ptr(g_dap.view_cpu->mem, v.place);
    if (p == NULL) {
        return kqvm_ev_fail(c, "unreadable memory");
    }
    kqvm_ev_t r = {EV_INT, 0, 0, NULL, 0, 0};
    switch (t) {
        case KQVM_TYPE_INT8: r.i = *(const int8_t*)p; return r;
        case KQVM_TYPE_UINT8: case KQVM_TYPE_CHAR: r.i = *p; return r;
        case KQVM_TYPE_INT16: { int16_t x; memcpy(&x, p, 2); r.i = x; return r; }
        case KQVM_TYPE_UINT16: { uint16_t x; memcpy(&x, p, 2); r.i = x; return r; }
        case KQVM_TYPE_INT32: { int32_t x; memcpy(&x, p, 4); r.i = x; return r; }
        case KQVM_TYPE_UINT32: case KQVM_TYPE_WCHAR: { uint32_t x; memcpy(&x, p, 4); r.i = x; return r; }
        case KQVM_TYPE_INT64: case KQVM_TYPE_UINT64: { int64_t x; memcpy(&x, p, 8); r.i = x; return r; }
        case KQVM_TYPE_FLOAT32: { float x; memcpy(&x, p, 4); r.kind = EV_FLOAT; r.f = x; return r; }
        case KQVM_TYPE_FLOAT64: { double x; memcpy(&x, p, 8); r.kind = EV_FLOAT; r.f = x; return r; }
        case KQVM_TYPE_BOOL: r.kind = EV_BOOL; r.i = *p != 0; return r;
        case KQVM_TYPE_STRING: {
            uint64_t addr;
            memcpy(&addr, p, 8);
            uint32_t len = 0;
            const uint8_t* bytes = addr != 0 ? kqvm_string_bytes(g_dap.view_cpu->mem, addr, &len) : NULL;
            if (bytes == NULL) {
                r.kind = EV_NIL;
                return r;
            }
            r.kind = EV_STR;
            r.s = (char*)malloc(len + 1);
            if (r.s != NULL) {
                memcpy(r.s, bytes, len);
                r.s[len] = '\0';
            }
            return r;
        }
        default: {
            const kqvm_type_desc_t* d = kqvm_rtti_get_true(kqvm_dap_rtti(), t);
            if (d != NULL && d->kind == KQVM_TDK_ENUM) {
                int32_t x;
                memcpy(&x, p, 4);
                r.i = x;
                return r;
            }
            v.type = t;
            return v; /* a reference: stays a place */
        }
    }
}

/* The stored reference a place holds (class/array/pointer/address). */
static uint64_t kqvm_ev_ref(const kqvm_ev_t* v) {
    uint64_t x = 0;
    const uint8_t* p = kqvm_mem_ptr(g_dap.view_cpu->mem, v->place);
    if (p != NULL) memcpy(&x, p, 8);
    return x;
}

static kqvm_ev_t kqvm_ev_expr(kqvm_ev_ctx_t* c);

/* `base.field`: the field's place, on a class instance (by its actual
 * class) or an inline struct/tuple. */
static kqvm_ev_t kqvm_ev_field(kqvm_ev_ctx_t* c, kqvm_ev_t base, const char* field) {
    kqvm_ev_t v = {EV_PLACE, 0, 0, NULL, 0, 0};
    const kqvm_rtti_table_t* rtti = kqvm_dap_rtti();
    const kqvm_type_desc_t* d = kqvm_rtti_get_true(rtti, base.type);
    uint64_t obj;
    kqvm_type_id_t type_of_obj = base.type;
    if (d != NULL && d->kind == KQVM_TDK_CLASS) {
        obj = kqvm_ev_ref(&base);
        if (obj == 0) return kqvm_ev_fail(c, "nil has no fields");
        kqvm_type_id_t actual;
        uint64_t start = 0;
        /* a view of a later base or an interface: the fields are the whole object's */
        if (!kqvm_dap_object_type(g_dap.view_cpu->mem, obj, &actual) &&
            kqvm_heap_object_start(g_dap.view_cpu->mem, obj, &start) && start != 0 && start != obj) {
            obj = start;
        }
        if (kqvm_dap_object_type(g_dap.view_cpu->mem, obj, &actual) && actual >= KQVM_USER_TYPE_ID_START) {
            type_of_obj = actual;
        }
    } else if (d != NULL && (d->kind == KQVM_TDK_STRUCT || d->kind == KQVM_TDK_TUPLE)) {
        obj = base.place; /* inline */
    } else {
        return kqvm_ev_fail(c, "no fields here");
    }
    int64_t off;
    kqvm_type_id_t ftype = 0;
    if (!kqvm_rtti_field_offset_by_name(rtti, type_of_obj, field, &off)) {
        char msg[160];
        snprintf(msg, sizeof(msg), "No field '%s'", field);
        return kqvm_ev_fail(c, msg);
    }
    /* the field's type: search the class and its ancestors */
    const kqvm_type_desc_t* walk = kqvm_rtti_get_true(rtti, type_of_obj);
    for (int depth = 0; walk != NULL && ftype == 0 && depth < 16; depth++) {
        for (uint32_t k = 0; k < walk->field_count; k++) {
            const char* fn = kqvm_rtti_string(rtti, walk->fields[k].name_idx);
            if (fn != NULL && strcmp(fn, field) == 0) {
                ftype = walk->fields[k].type_id;
                break;
            }
        }
        walk = (ftype == 0 && walk->parent_count > 0) ? kqvm_rtti_get_true(rtti, walk->parent_type_ids[0]) : NULL;
    }
    v.type = ftype != 0 ? ftype : KQVM_TYPE_INT64;
    v.place = obj + (uint64_t)off;
    return v;
}

static kqvm_ev_t kqvm_ev_name(kqvm_ev_ctx_t* c, const char* name) {
    kqvm_ev_t v = {EV_PLACE, 0, 0, NULL, 0, 0};
    const kqvm_rtti_table_t* rtti = kqvm_dap_rtti();
    const kqvm_dap_frame_t* fr = c->frame;
    if (fr != NULL && fr->fn != NULL && fr->base != NULL) {
        /* kqvm: a local live at the frame's word, in its slot */
        for (uint32_t i = 0; i < fr->fn->local_count; i++) {
            const kqvm_local_t* l = &fr->fn->locals[i];
            char local[256];
            if (!(l->start <= fr->offset && fr->offset < l->end) || !kqvm_dap_local_name(l, local, sizeof local)) {
                continue;
            }
            if (strcmp(local, name) == 0) {
                v.type = l->type_id;
                v.place = kqvm_dap_local_place(fr, l);
                return v;
            }
        }
    }
    /* In a method, a field reads without `self.`, as in the source. */
    if (fr != NULL && fr->fn != NULL && strcmp(name, "self") != 0) {
        kqvm_ev_t self = kqvm_ev_name(c, "self");
        if (c->error[0] == '\0') {
            kqvm_ev_t field = kqvm_ev_field(c, kqvm_ev_load(c, self), name);
            if (c->error[0] == '\0') return field;
        }
        c->error[0] = '\0'; /* no such field: a global, maybe */
    }
    for (size_t i = 0; i < rtti->global_count; i++) {
        const char* g = kqvm_rtti_string(rtti, rtti->globals[i].name_idx);
        if (g != NULL && strcmp(g, name) == 0) {
            v.type = rtti->globals[i].type_id;
            v.place = rtti->globals[i].address;
            return v;
        }
    }
    char msg[160];
    snprintf(msg, sizeof(msg), "Unknown variable '%s'", name);
    return kqvm_ev_fail(c, msg);
}

static int64_t kqvm_ev_length(kqvm_ev_ctx_t* c, kqvm_ev_t* v, int* ok) {
    *ok = 1;
    if (v->kind == EV_STR) return (int64_t)strlen(v->s != NULL ? v->s : "");
    if (v->kind == EV_PLACE) {
        const kqvm_type_desc_t* d = kqvm_rtti_get_true(kqvm_dap_rtti(), v->type);
        kqvm_array_view_t view;
        if (d != NULL && d->kind == KQVM_TDK_ARRAY && kqvm_array_load(g_dap.view_cpu, kqvm_ev_ref(v), &view)) {
            return view.size;
        }
    }
    *ok = 0;
    kqvm_ev_fail(c, "len() needs a string or an array");
    return 0;
}

static kqvm_ev_t kqvm_ev_primary(kqvm_ev_ctx_t* c) {
    kqvm_ev_ws(c);
    kqvm_ev_t v = {EV_NIL, 0, 0, NULL, 0, 0};
    const char* p = c->p;
    if (*p == '(') {
        c->p++;
        v = kqvm_ev_expr(c);
        if (!kqvm_ev_accept(c, ")")) {
            kqvm_ev_free(&v);
            return kqvm_ev_fail(c, "missing ')'");
        }
    } else if (*p == '"') {
        p++;
        char buf[1024];
        size_t n = 0;
        while (*p && *p != '"' && n < sizeof(buf) - 1) {
            if (*p == '\\' && p[1]) {
                p++;
                buf[n++] = *p == 'n' ? '\n' : *p == 't' ? '\t' : *p;
                p++;
            } else {
                buf[n++] = *p++;
            }
        }
        if (*p != '"') return kqvm_ev_fail(c, "unterminated string");
        buf[n] = '\0';
        c->p = p + 1;
        v.kind = EV_STR;
        v.s = kqvm_dap_strdup(buf);
    } else if (*p == '\'') {
        if (p[1] == '\0' || p[2] != '\'') return kqvm_ev_fail(c, "bad character literal");
        v.kind = EV_INT;
        v.i = (unsigned char)p[1];
        c->p = p + 3;
    } else if (*p >= '0' && *p <= '9') {
        char* end;
        if (p[0] == '0' && (p[1] == 'b' || p[1] == 'B')) {
            v.kind = EV_INT;
            v.i = (int64_t)strtoull(p + 2, &end, 2);
        } else {
            long long ll = strtoll(p, &end, 0); /* decimal, 0x hex */
            if (*end == '.' || *end == 'e' || *end == 'E') {
                v.kind = EV_FLOAT;
                v.f = strtod(p, &end);
            } else {
                v.kind = EV_INT;
                v.i = ll;
            }
        }
        c->p = end;
    } else if ((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || *p == '_') {
        char name[128];
        size_t n = 0;
        while (((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') || *p == '_') &&
               n < sizeof(name) - 1) {
            name[n++] = *p++;
        }
        name[n] = '\0';
        c->p = p;
        if (strcmp(name, "true") == 0 || strcmp(name, "false") == 0) {
            v.kind = EV_BOOL;
            v.i = name[0] == 't';
        } else if (strcmp(name, "nil") == 0) {
            v.kind = EV_NIL;
        } else if (strcmp(name, "len") == 0 && kqvm_ev_accept(c, "(")) {
            kqvm_ev_t arg = kqvm_ev_load(c, kqvm_ev_expr(c));
            if (!kqvm_ev_accept(c, ")")) {
                kqvm_ev_free(&arg);
                return kqvm_ev_fail(c, "missing ')'");
            }
            int ok;
            v.kind = EV_INT;
            v.i = kqvm_ev_length(c, &arg, &ok);
            kqvm_ev_free(&arg);
        } else {
            v = kqvm_ev_name(c, name);
        }
    } else {
        return kqvm_ev_fail(c, "unexpected character");
    }

    /* postfix: .field, .len(), [index] */
    for (;;) {
        if (c->error[0] != '\0') {
            return v;
        }
        if (kqvm_ev_accept(c, "[")) {
            kqvm_ev_t idx = kqvm_ev_load(c, kqvm_ev_expr(c));
            if (!kqvm_ev_accept(c, "]") || idx.kind != EV_INT) {
                kqvm_ev_free(&idx);
                kqvm_ev_free(&v);
                return kqvm_ev_fail(c, "bad index");
            }
            kqvm_ev_t base = kqvm_ev_load(c, v);
            if (base.kind == EV_STR) {
                size_t len = strlen(base.s);
                if (idx.i < 0 || (size_t)idx.i >= len) {
                    kqvm_ev_free(&base);
                    return kqvm_ev_fail(c, "index out of range");
                }
                kqvm_ev_t ch = {EV_STR, 0, 0, NULL, 0, 0};
                char one[2] = {base.s[idx.i], '\0'};
                ch.s = kqvm_dap_strdup(one);
                kqvm_ev_free(&base);
                v = ch;
                continue;
            }
            const kqvm_type_desc_t* d = base.kind == EV_PLACE ? kqvm_rtti_get_true(kqvm_dap_rtti(), base.type) : NULL;
            kqvm_array_view_t view;
            if (d == NULL || d->kind != KQVM_TDK_ARRAY || !kqvm_array_load(g_dap.view_cpu, kqvm_ev_ref(&base), &view)) {
                return kqvm_ev_fail(c, "not an array");
            }
            if (idx.i < 0 || (uint64_t)idx.i >= view.size) {
                return kqvm_ev_fail(c, "index out of range");
            }
            v.kind = EV_PLACE;
            v.type = view.element_type;
            v.place = view.elements_off + (uint64_t)idx.i * view.elem_size;
            c->elem_array = kqvm_ev_ref(&base);
            c->elem_index = (uint64_t)idx.i;
            c->elem_place = v.place;
            continue;
        }
        if (kqvm_ev_accept(c, ".")) {
            kqvm_ev_ws(c);
            char field[128];
            size_t n = 0;
            while (((*c->p >= 'a' && *c->p <= 'z') || (*c->p >= 'A' && *c->p <= 'Z') || (*c->p >= '0' && *c->p <= '9') ||
                    *c->p == '_') && n < sizeof(field) - 1) {
                field[n++] = *c->p++;
            }
            field[n] = '\0';
            if (strcmp(field, "len") == 0 && kqvm_ev_accept(c, "(")) {
                if (!kqvm_ev_accept(c, ")")) return kqvm_ev_fail(c, "missing ')'");
                kqvm_ev_t base = kqvm_ev_load(c, v);
                int ok;
                int64_t len = kqvm_ev_length(c, &base, &ok);
                kqvm_ev_free(&base);
                v.kind = EV_INT;
                v.i = len;
                continue;
            }
            kqvm_ev_t base = kqvm_ev_load(c, v);
            if (base.kind != EV_PLACE) {
                kqvm_ev_free(&base);
                return kqvm_ev_fail(c, "no fields here");
            }
            v = kqvm_ev_field(c, base, field);
            if (c->error[0] != '\0') return v;
            continue;
        }
        return v;
    }
}

static int kqvm_ev_is_num(const kqvm_ev_t* v) {
    return v->kind == EV_INT || v->kind == EV_FLOAT || v->kind == EV_BOOL;
}

static double kqvm_ev_as_f(const kqvm_ev_t* v) {
    return v->kind == EV_FLOAT ? v->f : (double)v->i;
}

static int kqvm_ev_truthy(const kqvm_ev_t* v) {
    switch (v->kind) {
        case EV_NIL: return 0;
        case EV_BOOL: case EV_INT: return v->i != 0;
        case EV_FLOAT: return v->f != 0.0;
        case EV_STR: return v->s != NULL && v->s[0] != '\0';
        default: return kqvm_ev_ref(v) != 0;
    }
}

static kqvm_ev_t kqvm_ev_unary(kqvm_ev_ctx_t* c) {
    if (kqvm_ev_accept(c, "-")) {
        kqvm_ev_t v = kqvm_ev_load(c, kqvm_ev_unary(c));
        if (v.kind == EV_INT) v.i = -v.i;
        else if (v.kind == EV_FLOAT) v.f = -v.f;
        else return kqvm_ev_fail(c, "'-' needs a number");
        return v;
    }
    if (kqvm_ev_accept(c, "not") || kqvm_ev_accept(c, "!")) {
        kqvm_ev_t v = kqvm_ev_load(c, kqvm_ev_unary(c));
        kqvm_ev_t r = {EV_BOOL, !kqvm_ev_truthy(&v), 0, NULL, 0, 0};
        kqvm_ev_free(&v);
        return r;
    }
    if (kqvm_ev_accept(c, "~")) {
        kqvm_ev_t v = kqvm_ev_load(c, kqvm_ev_unary(c));
        if (v.kind != EV_INT) return kqvm_ev_fail(c, "'~' needs an integer");
        v.i = ~v.i;
        return v;
    }
    return kqvm_ev_primary(c);
}

/* Binary operators, lowest precedence first. */
static const char* const kqvm_ev_levels[][6] = {
    {"or", "||", NULL},
    {"and", "&&", NULL},
    {"==", "!=", "<=", ">=", "<", ">"},
    {"|", NULL},
    {"^", NULL},
    {"&", NULL},
    {"<<", ">>", NULL},
    {"+", "-", NULL},
    {"*", "/", "%", NULL},
};
#define KQVM_EV_LEVELS ((int)(sizeof(kqvm_ev_levels) / sizeof(kqvm_ev_levels[0])))

static kqvm_ev_t kqvm_ev_apply(kqvm_ev_ctx_t* c, const char* op, kqvm_ev_t a, kqvm_ev_t b) {
    kqvm_ev_t r = {EV_BOOL, 0, 0, NULL, 0, 0};
    if (strcmp(op, "or") == 0 || strcmp(op, "||") == 0) { r.i = kqvm_ev_truthy(&a) || kqvm_ev_truthy(&b); goto done; }
    if (strcmp(op, "and") == 0 || strcmp(op, "&&") == 0) { r.i = kqvm_ev_truthy(&a) && kqvm_ev_truthy(&b); goto done; }
    if (strcmp(op, "==") == 0 || strcmp(op, "!=") == 0) {
        int eq;
        if (a.kind == EV_STR && b.kind == EV_STR) eq = strcmp(a.s, b.s) == 0;
        else if (a.kind == EV_NIL || b.kind == EV_NIL) {
            kqvm_ev_t* o = a.kind == EV_NIL ? &b : &a;
            eq = o->kind == EV_NIL || (o->kind == EV_PLACE && kqvm_ev_ref(o) == 0);
        } else if (kqvm_ev_is_num(&a) && kqvm_ev_is_num(&b)) {
            eq = (a.kind == EV_FLOAT || b.kind == EV_FLOAT) ? kqvm_ev_as_f(&a) == kqvm_ev_as_f(&b) : a.i == b.i;
        } else if (a.kind == EV_PLACE && b.kind == EV_PLACE) eq = kqvm_ev_ref(&a) == kqvm_ev_ref(&b);
        else eq = 0;
        r.i = op[0] == '=' ? eq : !eq;
        goto done;
    }
    if (op[0] == '<' || op[0] == '>') {
        if (strcmp(op, "<<") == 0 || strcmp(op, ">>") == 0) {
            if (a.kind != EV_INT || b.kind != EV_INT) { r = kqvm_ev_fail(c, "shift needs integers"); goto done; }
            r.kind = EV_INT;
            r.i = op[0] == '<' ? (int64_t)((uint64_t)a.i << (b.i & 63)) : a.i >> (b.i & 63);
            goto done;
        }
        int cmp;
        if (a.kind == EV_STR && b.kind == EV_STR) cmp = strcmp(a.s, b.s);
        else if (kqvm_ev_is_num(&a) && kqvm_ev_is_num(&b)) {
            double x = kqvm_ev_as_f(&a), y = kqvm_ev_as_f(&b);
            if (a.kind != EV_FLOAT && b.kind != EV_FLOAT) cmp = a.i < b.i ? -1 : a.i > b.i;
            else cmp = x < y ? -1 : x > y;
        } else { r = kqvm_ev_fail(c, "cannot compare these values"); goto done; }
        if (strcmp(op, "<") == 0) r.i = cmp < 0;
        else if (strcmp(op, "<=") == 0) r.i = cmp <= 0;
        else if (strcmp(op, ">") == 0) r.i = cmp > 0;
        else r.i = cmp >= 0;
        goto done;
    }
    if (strcmp(op, "+") == 0 && (a.kind == EV_STR || b.kind == EV_STR)) {
        if (a.kind != EV_STR || b.kind != EV_STR) { r = kqvm_ev_fail(c, "'+' on a string needs two strings"); goto done; }
        r.kind = EV_STR;
        r.s = (char*)malloc(strlen(a.s) + strlen(b.s) + 1);
        if (r.s != NULL) { strcpy(r.s, a.s); strcat(r.s, b.s); }
        goto done;
    }
    if (!kqvm_ev_is_num(&a) || !kqvm_ev_is_num(&b)) { r = kqvm_ev_fail(c, "operator needs numbers"); goto done; }
    if (op[0] == '|' || op[0] == '^' || op[0] == '&' || op[0] == '%') {
        if (a.kind == EV_FLOAT || b.kind == EV_FLOAT) { r = kqvm_ev_fail(c, "operator needs integers"); goto done; }
        r.kind = EV_INT;
        if (op[0] == '%') {
            if (b.i == 0) { r = kqvm_ev_fail(c, "division by zero"); goto done; }
            r.i = a.i % b.i;
        } else r.i = op[0] == '|' ? (a.i | b.i) : op[0] == '^' ? (a.i ^ b.i) : (a.i & b.i);
        goto done;
    }
    if (a.kind == EV_FLOAT || b.kind == EV_FLOAT) {
        double x = kqvm_ev_as_f(&a), y = kqvm_ev_as_f(&b);
        r.kind = EV_FLOAT;
        if (op[0] == '/' && y == 0.0) { r = kqvm_ev_fail(c, "division by zero"); goto done; }
        r.f = op[0] == '+' ? x + y : op[0] == '-' ? x - y : op[0] == '*' ? x * y : x / y;
        goto done;
    }
    r.kind = EV_INT;
    if (op[0] == '/' && b.i == 0) { r = kqvm_ev_fail(c, "division by zero"); goto done; }
    r.i = op[0] == '+' ? a.i + b.i : op[0] == '-' ? a.i - b.i : op[0] == '*' ? a.i * b.i : a.i / b.i;
done:
    kqvm_ev_free(&a);
    kqvm_ev_free(&b);
    return r;
}

static kqvm_ev_t kqvm_ev_level(kqvm_ev_ctx_t* c, int level) {
    if (level >= KQVM_EV_LEVELS) {
        return kqvm_ev_unary(c);
    }
    kqvm_ev_t left = kqvm_ev_level(c, level + 1);
    for (;;) {
        if (c->error[0] != '\0') return left;
        const char* op = NULL;
        for (int k = 0; k < 6 && kqvm_ev_levels[level][k] != NULL; k++) {
            /* `<` must not eat `<<`, nor `|` eat `||`, nor `&` eat `&&` */
            const char* cand = kqvm_ev_levels[level][k];
            kqvm_ev_ws(c);
            size_t n = strlen(cand);
            if (strncmp(c->p, cand, n) == 0 && n == 1 && (c->p[1] == cand[0] || (cand[0] != '=' && c->p[1] == '=' &&
                                                                                      (cand[0] == '<' || cand[0] == '>')))) {
                continue;
            }
            if (kqvm_ev_accept(c, cand)) {
                op = cand;
                break;
            }
        }
        if (op == NULL) return left;
        kqvm_ev_t right = kqvm_ev_level(c, level + 1);
        left = kqvm_ev_apply(c, op, kqvm_ev_load(c, left), kqvm_ev_load(c, right));
    }
}

static kqvm_ev_t kqvm_ev_expr(kqvm_ev_ctx_t* c) {
    return kqvm_ev_level(c, 0);
}

/* Evaluates `text` in frame `frame_index` of the stopped program. Called
 * with mx held, while stopped. Returns 0 with ctx->error set on failure. */
int kqvm_dap_eval(const char* text, int frame_index, kqvm_ev_t* out, kqvm_ev_ctx_t* ctx) {
    kqvm_dap_frame_t frames[50];
    int n = kqvm_dap_walk(frames, 50);
    memset(ctx, 0, sizeof(*ctx));
    ctx->p = text;
    ctx->frame = (frame_index >= 0 && frame_index < n) ? &frames[frame_index] : NULL;
    /* An optional {expr} wrapping is accepted and dropped. */
    kqvm_ev_ws(ctx);
    size_t tl = strlen(ctx->p);
    char buf[1024];
    if (tl >= 2 && ctx->p[0] == '{' && ctx->p[tl - 1] == '}' && tl < sizeof(buf)) {
        memcpy(buf, ctx->p + 1, tl - 2);
        buf[tl - 2] = '\0';
        ctx->p = buf;
    }
    if (*ctx->p == '\0') {
        snprintf(ctx->error, sizeof(ctx->error), "Empty expression");
        return 0;
    }
    *out = kqvm_ev_expr(ctx);
    kqvm_ev_ws(ctx);
    if (ctx->error[0] == '\0' && *ctx->p != '\0') {
        snprintf(ctx->error, sizeof(ctx->error), "unexpected text: %.40s", ctx->p);
    }
    ctx->frame = NULL; /* frames[] ends with this call */
    if (ctx->error[0] != '\0') {
        kqvm_ev_free(out);
        return 0;
    }
    return 1;
}

/* Evaluates `text` in the innermost frame (mx held, stop context set) into
 * display text; `raw_strings` leaves strings unquoted. */
int kqvm_dap_eval_text(const char* text, char* out, size_t cap, int* truthy, int raw_strings) {
    kqvm_ev_t v;
    kqvm_ev_ctx_t ctx;
    if (!kqvm_dap_eval(text, 0, &v, &ctx)) {
        return 0;
    }
    kqvm_ev_t loaded = kqvm_ev_load(&ctx, v);
    if (ctx.error[0] != '\0') {
        return 0;
    }
    *truthy = kqvm_ev_truthy(&loaded);
    kqvm_dap_text_t t = {{0}, 0};
    switch (loaded.kind) {
        case EV_NIL: kqvm_dap_text(&t, "nil"); break;
        case EV_INT: kqvm_dap_text(&t, "%lld", (long long)loaded.i); break;
        case EV_BOOL: kqvm_dap_text(&t, "%s", loaded.i ? "true" : "false"); break;
        case EV_FLOAT: {
            char b[40];
            for (int prec = 15; prec <= 17; prec++) {
                snprintf(b, sizeof(b), "%.*g", prec, loaded.f);
                if (strtod(b, NULL) == loaded.f) break;
            }
            kqvm_dap_text(&t, "%s", b);
            break;
        }
        case EV_STR:
            if (raw_strings) kqvm_dap_text(&t, "%s", loaded.s);
            else kqvm_dap_quote(&t, (const uint8_t*)loaded.s, (uint32_t)strlen(loaded.s));
            break;
        default: {
            uint64_t mem_ref;
            (void)kqvm_dap_format(kqvm_dap_shown_type(loaded.type, loaded.place), loaded.place, &t, &mem_ref);
        }
    }
    kqvm_ev_free(&loaded);
    snprintf(out, cap, "%s", t.buf);
    return 1;
}

#endif /* KQVM_ENABLE_DEBUG */
