/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* DAP server of `kqvm-dbg`: Variables: the scopes of a frame and the values they expand to.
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

/* ---- Variables --------------------------------------------------------
 *
 * Not as a heap address for a string or an array, nor raw bytes for a
 * struct: the values are shown as a Koloq programmer reads
 * them: "text", true, 'z', array<int32> [3] and Point, expandable into
 * elements and fields. The display is free; only the DAP protocol is fixed,
 * see doc/vm/dev/18-debugger.md.
 */

/* The frames of `view_cpu`, innermost first -- the running one (the frame the hook synced: `vm->fn`,
 * `vm->pc` at the instruction about to run, `vm->base`), then each caller from its call info,
 * shown on its call's word (`ret_pc - 1`: a call's result lands in its slot, the next word may
 * be the next line's). Stops at a function that is not the program's (a library, the VM's
 * root) or at the root of a message or a nested call (the sentinel word). Called with mx held. */
int kqvm_dap_walk(kqvm_dap_frame_t* out, int max) {
    const kqvm_vm_t* vm = g_dap.view_cpu != NULL ? kqvm_dap_vm(g_dap.view_cpu) : NULL;
    int n = 0;
    if (vm == NULL) {
        return 0;
    }
    uint32_t off;
    if (!kqvm_dap_cur_offset(g_dap.view_cpu, &off) || max <= 0) {
        return 0;
    }
    memset(&out[0], 0, sizeof out[0]);
    out[0].offset = off;
    out[0].fn = vm->fn;
    out[0].base = vm->base;
    n = 1;
    for (size_t d = vm->depth; d > 0 && n < max; d--) {
        const kqvm_ci_t* ci = &vm->calls[d - 1];
        const kqvm_fn_t* fn = ci->fn;
        if (ci->ret_pc == &vm->sentinel_word || fn == NULL || fn->code == NULL ||
            (fn->module != NULL && fn->module != vm->prog) ||
            ci->ret_pc <= fn->code || ci->ret_pc > fn->code + fn->count) {
            break;
        }
        memset(&out[n], 0, sizeof out[n]);
        out[n].offset = fn->start + (uint32_t)(ci->ret_pc - fn->code) - 1u;
        out[n].fn = fn;
        out[n].base = ci->base;
        n++;
    }
    return n;
}

/* printf-format checking where the compiler offers it (GCC, Clang); MSVC has
 * no such attribute. */
#if defined(__GNUC__) || defined(__clang__)
#define KQVM_DAP_PRINTF_LIKE(fmt_idx, args_idx) __attribute__((format(printf, fmt_idx, args_idx)))
#else
#define KQVM_DAP_PRINTF_LIKE(fmt_idx, args_idx)
#endif
void kqvm_dap_text(kqvm_dap_text_t* t, const char* fmt, ...) {
    if (t->len >= sizeof(t->buf) - 1) {
        return;
    }
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(t->buf + t->len, sizeof(t->buf) - t->len, fmt, ap);
    va_end(ap);
    if (n > 0) {
        t->len += (size_t)n;
        if (t->len > sizeof(t->buf) - 1) {
            t->len = sizeof(t->buf) - 1;
        }
    }
}

const kqvm_rtti_table_t* kqvm_dap_rtti(void) {
    return g_dap.root_cpu->rtti;
}

/* A type as the source spells it: int32, string, array<int32>, Point. */
static void kqvm_dap_type_name(kqvm_type_id_t id, kqvm_dap_text_t* t, int depth) {
    static const char* prims[] = {"int8", "int16", "int32", "int64", "uint8", "uint16", "uint32", "uint64",
                                  "float32", "float64", "bool", "char", "string", "string", "pool",
                                  "address", "char", "actor", "future"};
    if (id < sizeof(prims) / sizeof(prims[0])) {
        kqvm_dap_text(t, "%s", prims[id]);
        return;
    }
    const kqvm_type_desc_t* d = kqvm_rtti_get(kqvm_dap_rtti(), id);
    if (d == NULL || depth > 8) {
        kqvm_dap_text(t, "type#%u", (unsigned)id);
        return;
    }
    if (d->kind == KQVM_TDK_ARRAY || d->kind == KQVM_TDK_POINTER || d->kind == KQVM_TDK_FUTURE) {
        kqvm_dap_text(t, "%s<", d->kind == KQVM_TDK_ARRAY ? "array" : d->kind == KQVM_TDK_POINTER ? "pointer" : "future");
        kqvm_dap_type_name(d->element_type_id, t, depth + 1);
        kqvm_dap_text(t, ">");
        return;
    }
    const char* written = kqvm_rtti_written_name(kqvm_dap_rtti(), d);
    const char* name = written != NULL ? written : kqvm_rtti_string(kqvm_dap_rtti(), d->name_idx);
    kqvm_dap_text(t, "%s", (name != NULL && name[0] != '\0') ? name : "?");
}

char* kqvm_dap_type_str(kqvm_type_id_t id) {
    kqvm_dap_text_t t = {{0}, 0};
    kqvm_dap_type_name(id, &t, 0);
    return kqvm_dap_strdup(t.buf);
}

static int kqvm_dap_new_var(kqvm_type_id_t type_id, uint64_t place) {
    if (g_dap.var_len == g_dap.var_cap) {
        size_t cap = g_dap.var_cap == 0 ? 32 : g_dap.var_cap * 2;
        void* grown = realloc(g_dap.vars, cap * sizeof(*g_dap.vars));
        if (grown == NULL) {
            return 0;
        }
        g_dap.vars = grown;
        g_dap.var_cap = cap;
    }
    g_dap.vars[g_dap.var_len].type_id = type_id;
    g_dap.vars[g_dap.var_len].place = place;
    g_dap.vars[g_dap.var_len].cpu = g_dap.view_cpu;
    return KQVM_DAP_VAR_BASE + (int)g_dap.var_len++;
}

void kqvm_dap_quote(kqvm_dap_text_t* t, const uint8_t* bytes, uint32_t len) {
    kqvm_dap_text(t, "\"");
    uint32_t shown = len > 200 ? 200 : len;
    for (uint32_t i = 0; i < shown; i++) {
        uint8_t c = bytes[i];
        if (c == '"' || c == '\\') kqvm_dap_text(t, "\\%c", c);
        else if (c == '\n') kqvm_dap_text(t, "\\n");
        else if (c == '\t') kqvm_dap_text(t, "\\t");
        else if (c < 0x20) kqvm_dap_text(t, "\\x%02x", c);
        else kqvm_dap_text(t, "%c", c);
    }
    kqvm_dap_text(t, len > shown ? "...\"" : "\"");
}

/* Formats the value of type `type_id` stored at `place`. Returns its
 * variablesReference (0 when it does not expand); *mem_ref gets the heap
 * address a reference points to (0 when none). */
int kqvm_dap_format(kqvm_type_id_t type_id, uint64_t place, kqvm_dap_text_t* out, uint64_t* mem_ref) {
    kqvm_cpu_t* cpu = g_dap.view_cpu;
    kqvm_mem_t* mem = cpu->mem;
    const uint8_t* p = kqvm_mem_ptr(mem, place);
    *mem_ref = 0;
    if (p == NULL) {
        kqvm_dap_text(out, "<unreadable>");
        return 0;
    }
    switch (type_id) {
        case KQVM_TYPE_INT8: kqvm_dap_text(out, "%d", (int)*(const int8_t*)p); return 0;
        case KQVM_TYPE_UINT8: kqvm_dap_text(out, "%u", (unsigned)*p); return 0;
        case KQVM_TYPE_INT16: { int16_t v; memcpy(&v, p, 2); kqvm_dap_text(out, "%d", (int)v); return 0; }
        case KQVM_TYPE_UINT16: { uint16_t v; memcpy(&v, p, 2); kqvm_dap_text(out, "%u", (unsigned)v); return 0; }
        case KQVM_TYPE_INT32: { int32_t v; memcpy(&v, p, 4); kqvm_dap_text(out, "%d", v); return 0; }
        case KQVM_TYPE_UINT32: { uint32_t v; memcpy(&v, p, 4); kqvm_dap_text(out, "%u", v); return 0; }
        case KQVM_TYPE_INT64: { int64_t v; memcpy(&v, p, 8); kqvm_dap_text(out, "%lld", (long long)v); return 0; }
        case KQVM_TYPE_UINT64: { uint64_t v; memcpy(&v, p, 8); kqvm_dap_text(out, "%llu", (unsigned long long)v); return 0; }
        case KQVM_TYPE_FLOAT32: { float v; memcpy(&v, p, 4); kqvm_dap_text(out, "%.9g", (double)v); return 0; }
        case KQVM_TYPE_FLOAT64: {
            double v;
            memcpy(&v, p, 8);
            char b[40];
            for (int prec = 15; prec <= 17; prec++) { /* shortest text that reads back */
                snprintf(b, sizeof(b), "%.*g", prec, v);
                if (strtod(b, NULL) == v) break;
            }
            kqvm_dap_text(out, "%s", b);
            return 0;
        }
        case KQVM_TYPE_BOOL: kqvm_dap_text(out, "%s", *p ? "true" : "false"); return 0;
        case KQVM_TYPE_CHAR: kqvm_dap_text(out, "'%c'", (char)*p); return 0;
        case KQVM_TYPE_WCHAR: {
            uint32_t cp;
            memcpy(&cp, p, 4);
            char u[5] = {0};
            if (cp < 0x80) u[0] = (char)cp;
            else if (cp < 0x800) { u[0] = (char)(0xC0 | (cp >> 6)); u[1] = (char)(0x80 | (cp & 0x3F)); }
            else if (cp < 0x10000) { u[0] = (char)(0xE0 | (cp >> 12)); u[1] = (char)(0x80 | ((cp >> 6) & 0x3F)); u[2] = (char)(0x80 | (cp & 0x3F)); }
            else { u[0] = (char)(0xF0 | (cp >> 18)); u[1] = (char)(0x80 | ((cp >> 12) & 0x3F)); u[2] = (char)(0x80 | ((cp >> 6) & 0x3F)); u[3] = (char)(0x80 | (cp & 0x3F)); }
            kqvm_dap_text(out, "'%s'", u);
            return 0;
        }
        case KQVM_TYPE_STRING: {
            uint64_t addr;
            memcpy(&addr, p, 8);
            uint32_t len = 0;
            const uint8_t* bytes = addr != 0 ? kqvm_string_bytes(mem, addr, &len) : NULL;
            if (bytes == NULL) {
                kqvm_dap_text(out, addr == 0 ? "nil" : "<unreadable>");
                return 0;
            }
            kqvm_dap_quote(out, bytes, len);
            return 0;
        }
        case KQVM_TYPE_ACTOR_REF: {
            uint64_t v;
            memcpy(&v, p, 8);
            if (v == KQVM_ACTOR_NIL) kqvm_dap_text(out, "nil");
            else if (v == KQVM_ACTOR_ROOT_ID) kqvm_dap_text(out, "main");
            else kqvm_dap_text(out, "actor #%llu", (unsigned long long)v);
            return 0;
        }
        case KQVM_TYPE_ADDRESS: {
            uint64_t v;
            memcpy(&v, p, 8);
            /* An `address` that is the start of a live class instance is
             * that instance (a class parameter is declared `address`). */
            kqvm_type_id_t actual;
            if (v != 0 && kqvm_dap_object_type(mem, v, &actual) && actual >= KQVM_USER_TYPE_ID_START) {
                const kqvm_type_desc_t* d = kqvm_rtti_get_true(kqvm_dap_rtti(), actual);
                if (d != NULL && d->kind == KQVM_TDK_CLASS) {
                    return kqvm_dap_format(actual, place, out, mem_ref);
                }
            }
            kqvm_dap_text(out, v == 0 ? "nil" : "0x%llX", (unsigned long long)v);
            *mem_ref = v;
            return 0;
        }
        default:
            break;
    }
    const kqvm_type_desc_t* d = kqvm_rtti_get_true(kqvm_dap_rtti(), type_id);
    if (d == NULL) {
        kqvm_dap_text(out, "<unknown type>");
        return 0;
    }
    switch (d->kind) {
        case KQVM_TDK_ENUM: { int32_t v; memcpy(&v, p, 4); kqvm_dap_text(out, "%d", v); return 0; }
        case KQVM_TDK_CLASS: {
            uint64_t obj;
            memcpy(&obj, p, 8);
            if (obj == 0) {
                kqvm_dap_text(out, "nil");
                return 0;
            }
            kqvm_type_id_t actual = type_id;
            kqvm_type_id_t found;
            uint64_t start = 0;
            /* a view of a later base or an interface (a hidden word): the object it is part of */
            if (!kqvm_dap_object_type(mem, obj, &found) && kqvm_heap_object_start(mem, obj, &start) &&
                start != 0 && start != obj) {
                obj = start;
            }
            if (kqvm_dap_object_type(mem, obj, &found) && found >= KQVM_USER_TYPE_ID_START) {
                actual = found;
            }
            kqvm_dap_type_name(actual, out, 0);
            /* a frozen object is read-only, shared by the actors of the process */
            kqvm_dap_text(out, kqvm_dap_is_frozen(mem, obj) ? " (frozen, 0x%llX)" : " (0x%llX)", (unsigned long long)obj);
            *mem_ref = obj;
            return kqvm_dap_new_var(actual, obj);
        }
        case KQVM_TDK_ARRAY: {
            uint64_t arr;
            memcpy(&arr, p, 8);
            kqvm_array_view_t view;
            if (arr == 0 || !kqvm_array_load(cpu, arr, &view)) {
                kqvm_dap_text(out, arr == 0 ? "nil" : "<unreadable>");
                return 0;
            }
            kqvm_dap_type_name(type_id, out, 0);
            kqvm_dap_text(out, " [%u]", view.size);
            *mem_ref = arr;
            return view.size > 0 ? kqvm_dap_new_var(type_id, arr) : 0;
        }
        case KQVM_TDK_STRUCT:
        case KQVM_TDK_TUPLE: {
            /* A value composite: stored inline, right here. */
            kqvm_dap_type_name(type_id, out, 0);
            return d->field_count > 0 ? kqvm_dap_new_var(type_id, place) : 0;
        }
        case KQVM_TDK_POINTER: {
            uint64_t v;
            memcpy(&v, p, 8);
            kqvm_dap_text(out, v == 0 ? "nil" : "0x%llX", (unsigned long long)v);
            *mem_ref = v;
            return 0;
        }
        default: {
            uint64_t v;
            memcpy(&v, p, 8);
            kqvm_dap_type_name(type_id, out, 0);
            kqvm_dap_text(out, " (0x%llX)", (unsigned long long)v);
            return 0;
        }
    }
}

/* The type a value is shown with: an `address` holding a class instance is
 * that class (a class parameter is declared `address`). */
kqvm_type_id_t kqvm_dap_shown_type(kqvm_type_id_t type_id, uint64_t place) {
    if (type_id != KQVM_TYPE_ADDRESS) {
        return type_id;
    }
    const uint8_t* p = kqvm_mem_ptr(g_dap.view_cpu->mem, place);
    uint64_t v = 0;
    kqvm_type_id_t actual;
    if (p != NULL) {
        memcpy(&v, p, 8);
    }
    if (v != 0 && kqvm_dap_object_type(g_dap.view_cpu->mem, v, &actual) && actual >= KQVM_USER_TYPE_ID_START) {
        const kqvm_type_desc_t* d = kqvm_rtti_get_true(kqvm_dap_rtti(), actual);
        if (d != NULL && d->kind == KQVM_TDK_CLASS) {
            return actual;
        }
    }
    return type_id;
}

static kqvm_json_t* kqvm_dap_variable(const char* name, kqvm_type_id_t type_id, uint64_t place) {
    type_id = kqvm_dap_shown_type(type_id, place);
    kqvm_dap_text_t value = {{0}, 0};
    uint64_t mem_ref = 0;
    int ref = kqvm_dap_format(type_id, place, &value, &mem_ref);
    kqvm_json_t* v = kqvm_json_object();
    kqvm_json_set(v, "name", kqvm_json_string(name));
    kqvm_json_set(v, "value", kqvm_json_string(value.buf));
    char* type = kqvm_dap_type_str(type_id);
    kqvm_json_set(v, "type", kqvm_json_string(type != NULL ? type : ""));
    free(type);
    kqvm_json_set(v, "variablesReference", kqvm_json_int(ref));
    if (mem_ref != 0) {
        char m[32];
        snprintf(m, sizeof(m), "0x%08llX", (unsigned long long)mem_ref);
        kqvm_json_set(v, "memoryReference", kqvm_json_string(m));
    }
    return v;
}



/* kqvm: the locals of frame `fr` live at its word (`kqvm_local_t`: a parameter for the whole
 * function, a local from its declaration to its block's end), read in their slots -- a slot
 * lies in the VM's memory (its stack region), so its value has an address there:
 * a scalar or a reference in the slot's value (8 bytes, little-endian), a struct or a
 * tuple in the payload slots after its tag slot (raw bytes), a float32 -- held as a double --
 * written as a float32 into the slot's `aux`, which the VM leaves to the debugger. The
 * compiler's own temporaries (`$c...`) are not shown; a name's `#n` suffix is dropped. */
/* kqvm: the shown name of the local `l` (its `#n` suffix dropped; 0 for the compiler's own, and
 * the place of its value in the VM's memory (see kqvm_dap_locals). */
int kqvm_dap_local_name(const kqvm_local_t* l, char* name, size_t cap) {
    const char* raw = kqvm_rtti_string(kqvm_dap_rtti(), l->name_idx);
    if (raw == NULL || raw[0] == '\0' || raw[0] == '$' || strncmp(raw, "__", 2) == 0) {
        return 0;
    }
    snprintf(name, cap, "%s", raw);
    char* hash = strchr(name, '#');
    if (hash != NULL) *hash = '\0';
    return 1;
}

uint64_t kqvm_dap_local_place(const kqvm_dap_frame_t* fr, const kqvm_local_t* l) {
    const kqvm_rtti_table_t* rtti = kqvm_dap_rtti();
    kqvm_slot_t* slot = (kqvm_slot_t*)(fr->base + l->slot);
    uint64_t at = (uint64_t)((const uint8_t*)slot - g_dap.view_cpu->mem->buf);
    kqvm_type_id_t tt = l->type_id >= KQVM_USER_TYPE_ID_START ? kqvm_rtti_true_type_id(rtti, l->type_id) : l->type_id;
    if (tt >= KQVM_USER_TYPE_ID_START && kqvm_rtti_is_value_composite(rtti, tt)) {
        return at + sizeof(kqvm_slot_t);             /* the payload slots */
    }
    if (tt == KQVM_TYPE_FLOAT32) {
        float f = (float)slot->v.f;
        memcpy(&slot->aux, &f, sizeof f);
        return at + 4u;
    }
    return at + 8u;
}

static void kqvm_dap_locals(const kqvm_dap_frame_t* fr, kqvm_json_t* list) {
    const kqvm_fn_t* fn = fr->fn;
    kqvm_cpu_t* cpu = g_dap.view_cpu;
    if (fn == NULL || fr->base == NULL || cpu == NULL) {
        return;
    }
    uint32_t pc = fr->offset;
    const char* file;
    uint32_t cur_line = 0, column;
    if (!kqvm_dap_source_of(pc, &file, &cur_line, &column)) {
        cur_line = 0;
    }
    for (uint32_t i = 0; i < fn->local_count; i++) {
        const kqvm_local_t* l = &fn->locals[i];
        if (!(l->start <= pc && pc < l->end)) {
            continue;
        }
        char name[256];
        if (!kqvm_dap_local_name(l, name, sizeof name)) {
            continue;
        }
        /* the rule (kqvm_dap_locals): "n/a" on the line that first writes it, until the
         * write has run -- a local is live from its declaration's first word, and a stop is always on
         * a line's first word: on its declaration's line, it is not written yet */
        const char* dfile;
        uint32_t dline, dcol;
        if (i >= fn->params && cur_line > 0 && l->start != 0 && kqvm_dap_source_of(l->start, &dfile, &dline, &dcol) &&
            dline == cur_line) {
            kqvm_json_t* v = kqvm_json_object();
            kqvm_json_set(v, "name", kqvm_json_string(name));
            kqvm_json_set(v, "value", kqvm_json_string("n/a"));
            char* type = kqvm_dap_type_str(l->type_id);
            kqvm_json_set(v, "type", kqvm_json_string(type != NULL ? type : ""));
            free(type);
            kqvm_json_set(v, "variablesReference", kqvm_json_int(0));
            kqvm_json_push(list, v);
            continue;
        }
        kqvm_json_push(list, kqvm_dap_variable(name, l->type_id, kqvm_dap_local_place(fr, l)));
    }
}

static void kqvm_dap_globals(kqvm_json_t* list) {
    const kqvm_rtti_table_t* rtti = kqvm_dap_rtti();
    for (size_t i = 0; i < rtti->global_count; i++) {
        const char* name = kqvm_rtti_string(rtti, rtti->globals[i].name_idx);
        if (name == NULL || name[0] == '\0' || strncmp(name, "__", 2) == 0) {
            continue; /* the runtime's own, hidden from the user */
        }
        kqvm_json_push(list, kqvm_dap_variable(name, rtti->globals[i].type_id, rtti->globals[i].address));
    }
}

/* The fields of a class instance (its own and its ancestors'), a struct's,
 * or an array's elements. */
static void kqvm_dap_children(const struct kqvm_dap_var* var, kqvm_json_t* list) {
    const kqvm_rtti_table_t* rtti = kqvm_dap_rtti();
    const kqvm_type_desc_t* d = kqvm_rtti_get_true(rtti, var->type_id);
    if (d == NULL) {
        return;
    }
    if (d->kind == KQVM_TDK_ARRAY) {
        kqvm_array_view_t view;
        if (!kqvm_array_load(g_dap.view_cpu, var->place, &view)) {
            return;
        }
        uint32_t shown = view.size > 1000 ? 1000 : view.size;
        for (uint32_t i = 0; i < shown; i++) {
            char name[24];
            snprintf(name, sizeof(name), "[%u]", i);
            kqvm_json_push(list, kqvm_dap_variable(name, view.element_type, view.elements_off + (uint64_t)i * view.elem_size));
        }
        return;
    }
    if (d->kind == KQVM_TDK_CLASS) {
        /* Ancestors' fields first, then its own; offsets resolved by name
         * across the whole hierarchy. */
        for (uint32_t pi = 0; pi < d->parent_count; pi++) {
            struct kqvm_dap_var parent = {d->parent_type_ids[pi], var->place, var->cpu};
            const kqvm_type_desc_t* pd = kqvm_rtti_get_true(rtti, parent.type_id);
            for (uint32_t f = 0; pd != NULL && f < pd->field_count; f++) {
                const char* fname = kqvm_rtti_string(rtti, pd->fields[f].name_idx);
                int64_t off;
                if (fname != NULL && kqvm_rtti_field_offset_by_name(rtti, var->type_id, fname, &off)) {
                    kqvm_json_push(list, kqvm_dap_variable(fname, pd->fields[f].type_id, var->place + (uint64_t)off));
                }
            }
        }
    }
    for (uint32_t f = 0; f < d->field_count; f++) {
        const char* fname = kqvm_rtti_string(rtti, d->fields[f].name_idx);
        int64_t off;
        if (fname != NULL && kqvm_rtti_own_field_offset(rtti, d, f, &off)) {
            kqvm_json_push(list, kqvm_dap_variable(fname, d->fields[f].type_id, var->place + (uint64_t)off));
        }
    }
}

typedef struct {
    const char* name;
    int kind;
    int expensive;
} kqvm_dap_scope_t;

static kqvm_dap_scope_t kqvm_dap_scope(const char* name, int kind, int expensive) {
    kqvm_dap_scope_t sc = {name, kind, expensive};
    return sc;
}

void kqvm_dap_on_scopes(const kqvm_json_t* req) {
    int64_t frame = kqvm_json_get_int(kqvm_json_get(req, "arguments"), "frameId", 0);
    kqvm_json_t* scopes = kqvm_json_array();
    pal_mutex_lock(g_dap.mx);
    kqvm_cpu_t* owner = KQVM_DBG_LOAD(&g_dap.stopped) ? kqvm_dap_thread_cpu(frame / 1000 + 1) : NULL;
    if (owner != NULL && !kqvm_dap_cpu_readable(owner)) {
        /* a thread that runs native code has no frame, nor scopes, yet */
        pal_mutex_unlock(g_dap.mx);
        kqvm_json_free(scopes);
        kqvm_dap_respond(req, 0, NULL, KQVM_DAP_RUNS_NATIVE);
        return;
    }
    if (KQVM_DBG_LOAD(&g_dap.stopped)) {
        int64_t actor = frame / 1000;
        kqvm_dap_scope_t list[6];
        int count = 0;
        char mailbox[64] = "Mailbox";
        list[count++] = kqvm_dap_scope("Locals", KQVM_DAP_SCOPE_LOCALS, 0);
        if (actor > 0) {
            /* An actor: its state, the message it handles, what waits. */
            kqvm_cpu_t* cpu = kqvm_dap_thread_cpu(actor + 1);
            if (cpu != NULL && cpu->self_actor != NULL) {
                pal_mutex_lock(cpu->self_actor->mailbox_mutex);
                snprintf(mailbox, sizeof(mailbox), "Mailbox (%zu pending)", cpu->self_actor->mailbox_count);
                pal_mutex_unlock(cpu->self_actor->mailbox_mutex);
            }
            list[count++] = kqvm_dap_scope("Actor State", KQVM_DAP_SCOPE_STATE, 0);
            list[count++] = kqvm_dap_scope("Current Message", KQVM_DAP_SCOPE_MESSAGE, 0);
            list[count++] = kqvm_dap_scope(mailbox, KQVM_DAP_SCOPE_MAILBOX, 1);
        }
        list[count++] = kqvm_dap_scope("Globals", KQVM_DAP_SCOPE_GLOBALS, 1);
        /* The CPU's registers hold the top frame's state only (the
         * reference shows them in bytecode mode; here always, the TUI's
         * registers panel reads them). */
        if (frame % 1000 == 0) {
            list[count++] = kqvm_dap_scope("Registers", KQVM_DAP_SCOPE_REGISTERS, 0);
        }
        for (int k = 0; k < count; k++) {
            kqvm_json_t* sc = kqvm_json_object();
            kqvm_json_set(sc, "name", kqvm_json_string(list[k].name));
            kqvm_json_set(sc, "variablesReference", kqvm_json_int(frame * 1000 + list[k].kind));
            kqvm_json_set(sc, "expensive", kqvm_json_bool(list[k].expensive));
            kqvm_json_push(scopes, sc);
        }
    }
    pal_mutex_unlock(g_dap.mx);
    kqvm_json_t* body = kqvm_json_object();
    kqvm_json_set(body, "scopes", scopes);
    kqvm_dap_respond(req, 1, body, NULL);
}

static void kqvm_dap_status(kqvm_json_t* list, const char* name, const char* value) {
    kqvm_json_t* v = kqvm_json_object();
    kqvm_json_set(v, "name", kqvm_json_string(name));
    kqvm_json_set(v, "value", kqvm_json_string(value));
    kqvm_json_set(v, "type", kqvm_json_string(""));
    kqvm_json_set(v, "variablesReference", kqvm_json_int(0));
    kqvm_json_push(list, v);
}

/* A message's method: its function's source name. `method_id` is the
 * target's TEXT offset, or a vtable slot when its high bit is set. */
static void kqvm_dap_method_name(uint64_t method_id, char* out, size_t cap) {
    if (method_id & (1ULL << 63)) {
        snprintf(out, cap, "<virtual slot %llu>", (unsigned long long)(method_id & ~(1ULL << 63)));
        return;
    }
    const kqvm_function_desc_t* fn = kqvm_dap_function_at((uint32_t)method_id);
    const char* raw = fn != NULL ? kqvm_rtti_string(g_dap.root_cpu->rtti, fn->name_idx) : NULL;
    if (raw != NULL) kqvm_rtti_demangle_name(raw, out, cap);
    else snprintf(out, cap, "0x%08llX", (unsigned long long)method_id);
}

/* A signal as the source names it: `TickerApi.ticked` -- the type that declares it, and its
 * signal of that rank (the signals of a type are ranked in their order among its methods). */
static void kqvm_dap_signal_name(kqvm_type_id_t type, uint32_t rank, char* out, size_t cap) {
    kqvm_dap_text_t t = {{0}, 0};
    kqvm_dap_type_name(type, &t, 0);
    const kqvm_type_desc_t* d = kqvm_rtti_get_true(kqvm_dap_rtti(), type);
    uint32_t seen = 0;
    for (uint32_t i = 0; d != NULL && i < d->method_count; i++) {
        if ((d->methods[i].modifiers & KQVM_MODIFIER_SIGNAL) == 0) continue;
        if (seen++ == rank) {
            const char* name = kqvm_rtti_string(kqvm_dap_rtti(), d->methods[i].name_idx);
            snprintf(out, cap, "%s.%s", t.buf, name != NULL ? name : "?");
            return;
        }
    }
    snprintf(out, cap, "%s#%u", t.buf, (unsigned)rank);
}

/* The virtual methods of `type` in the order of its table -- its parents' first, then its own
 * -- as indexes of the string pool (at most `cap`): what a call through an interface ranks. */
static void kqvm_dap_virtuals(kqvm_type_id_t type, uint32_t* names, uint32_t* n, uint32_t cap, int depth) {
    const kqvm_type_desc_t* d = kqvm_rtti_get_true(kqvm_dap_rtti(), type);
    if (d == NULL || depth > 16) {
        return;
    }
    for (uint32_t p = 0; p < d->parent_count; p++) {
        kqvm_dap_virtuals(d->parent_type_ids[p], names, n, cap, depth + 1);
    }
    for (uint32_t i = 0; i < d->method_count && *n < cap; i++) {
        if ((d->methods[i].modifiers & KQVM_MODIFIER_VIRTUAL) == 0) continue;
        const char* name = kqvm_rtti_string(kqvm_dap_rtti(), d->methods[i].name_idx);
        int seen = 0;
        for (uint32_t k = 0; k < *n && !seen && name != NULL; k++) {
            const char* other = kqvm_rtti_string(kqvm_dap_rtti(), names[k]);
            seen = other != NULL && strcmp(other, name) == 0;
        }
        if (!seen) names[(*n)++] = d->methods[i].name_idx;
    }
}

/* A message's method as its id names it: a function reference (a function of the program, by
 * its index), a method through an interface (the interface and the method's rank in it), or a
 * slot of the receiver's table. */
static void kqvm_dap_message_method(uint64_t method_id, char* out, size_t cap) {
    if ((method_id & KQVM_METHOD_SLOT_BIT) && (method_id & KQVM_METHOD_VIA_BIT)) {
        kqvm_dap_text_t t = {{0}, 0};
        kqvm_type_id_t type = KQVM_METHOD_VIA_TYPE(method_id);
        uint32_t rank = KQVM_METHOD_VIA_RANK(method_id);
        uint32_t names[256];
        uint32_t n = 0;
        kqvm_dap_type_name(type, &t, 0);
        kqvm_dap_virtuals(type, names, &n, 256, 0);
        const char* name = rank < n ? kqvm_rtti_string(kqvm_dap_rtti(), names[rank]) : NULL;
        if (name != NULL) snprintf(out, cap, "%s.%s", t.buf, name);
        else snprintf(out, cap, "%s#%u", t.buf, (unsigned)rank);
        return;
    }
    if (method_id & KQVM_METHOD_SLOT_BIT) {
        snprintf(out, cap, "<virtual slot %llu>", (unsigned long long)(method_id & ~KQVM_METHOD_SLOT_BIT));
        return;
    }
    uint32_t module = (method_id & KQVM_FNREF_BIT) ? KQVM_FNREF_MODULE(method_id) : 0;
    uint32_t index = KQVM_FNREF_INDEX(method_id);
    const kqvm_vm_t* vm = kqvm_dap_vm(g_dap.root_cpu);
    if (module == 0 && vm != NULL && vm->prog != NULL && index < vm->prog->fn_count) {
        kqvm_dap_method_name(vm->prog->fns[index].start, out, cap);
        return;
    }
    snprintf(out, cap, "<function %u of module %u>", (unsigned)index, (unsigned)module);
}

static void kqvm_dap_sender_name(uint64_t sender, char* out, size_t cap) {
    if (sender == KQVM_ACTOR_NIL) snprintf(out, cap, "nil (System / Timer)");
    else if (sender == KQVM_ACTOR_ROOT_ID) snprintf(out, cap, "main");
    else snprintf(out, cap, "Actor #%llu", (unsigned long long)sender);
}

/* R0..R15 as "dec (0xHEX)" (a float as itself), SP, FP and EXC as
 * "0x%08X" -- the Registers scope. */
/* kqvm: the frame's slots instead of the CPU's registers (unused there) -- r0 to the frame's
 * last slot, a composite's payload slots marked, then EXC (the VM's register slot). */
static void kqvm_dap_slots(const kqvm_vm_t* vm, kqvm_json_t* list) {
    char name[16], text[96];
    const kqvm_fn_t* fn = vm->fn;
    for (uint32_t k = 0; fn != NULL && vm->base != NULL && k < fn->frame_size; k++) {
        const kqvm_slot_t* s = &vm->base[k];
        snprintf(name, sizeof(name), "r%u", (unsigned)k);
        if (s->tag == KQVM_SLOT_EMPTY && s->v.u == 0) {
            snprintf(text, sizeof(text), "empty");
        } else if (s->tag == KQVM_SLOT_CONTINUED) {
            snprintf(text, sizeof(text), "(payload)");
        } else if (s->tag == KQVM_TYPE_FLOAT64 || s->tag == KQVM_TYPE_FLOAT32) {
            snprintf(text, sizeof(text), "%g", s->v.f);
        } else {
            snprintf(text, sizeof(text), "%lld (0x%llX)", (long long)s->v.i, (unsigned long long)s->v.u);
        }
        kqvm_dap_status(list, name, text);
    }
    snprintf(text, sizeof(text), "0x%08llX", (unsigned long long)(vm->regs != NULL ? vm->regs[0].v.u : 0));
    kqvm_dap_status(list, "EXC", text);
}

static void kqvm_dap_registers(const kqvm_cpu_t* cpu, kqvm_json_t* list) {
    static const struct { const char* name; int reg; } special[] = {
        {"SP", KQVM_REG_SP}, {"FP", KQVM_REG_FP}, {"EXC", KQVM_REG_EXC}};
    char name[8], text[64];
    if (kqvm_dap_vm(cpu) != NULL) {
        kqvm_dap_slots(kqvm_dap_vm(cpu), list);
        return;
    }
    for (int i = KQVM_REG_R0; i <= KQVM_REG_R15; i++) {
        const kqvm_val_t* v = &cpu->r[i];
        snprintf(name, sizeof(name), "R%d", i);
        if (v->tag == KQVM_TYPE_FLOAT64) {
            snprintf(text, sizeof(text), "%g", v->as.f64);
        } else if (v->tag == KQVM_TYPE_FLOAT32) {
            snprintf(text, sizeof(text), "%g", (double)v->as.f32);
        } else {
            snprintf(text, sizeof(text), "%lld (0x%llX)", (long long)v->as.i64, (unsigned long long)v->as.u64);
        }
        kqvm_dap_status(list, name, text);
    }
    for (size_t k = 0; k < sizeof(special) / sizeof(special[0]); k++) {
        snprintf(text, sizeof(text), "0x%08llX", (unsigned long long)cpu->r[special[k].reg].as.u64);
        kqvm_dap_status(list, special[k].name, text);
    }
}

/* Actor State, Current Message, Mailbox (view set on the actor's thread). */
static void kqvm_dap_actor_scope(int kind, const kqvm_dap_frame_t* frames, int n, kqvm_json_t* list) {
    kqvm_actor_t* a = g_dap.view_cpu != NULL ? g_dap.view_cpu->self_actor : NULL;
    if (a == NULL) {
        kqvm_dap_status(list, "status", "No actor context");
        return;
    }
    char text[256];
    if (kind == KQVM_DAP_SCOPE_STATE) {
        const kqvm_type_desc_t* d = kqvm_rtti_get_true(kqvm_dap_rtti(), a->class_type_id);
        size_t before = list->count;
        if (d != NULL && a->instance_addr != 0) {
            struct kqvm_dap_var self = {a->class_type_id, a->instance_addr, g_dap.view_cpu};
            kqvm_dap_children(&self, list);
        }
        if (list->count == before) {
            kqvm_dap_status(list, "(state)", "No persistent state (stateless actor)");
        }
    } else if (kind == KQVM_DAP_SCOPE_MESSAGE) {
        if (n == 0) {
            kqvm_dap_status(list, "status", "None (Waiting for message)");
            return;
        }
        /* The handler is the outermost frame of the message. */
        const kqvm_function_desc_t* fn = kqvm_dap_function_at(frames[n - 1].offset);
        kqvm_dap_method_name(fn != NULL ? fn->start_offset : 0, text, sizeof(text));
        kqvm_dap_status(list, "method", text);
        kqvm_dap_sender_name(g_dap.view_cpu->current_sender, text, sizeof(text));
        kqvm_dap_status(list, "sender", text);
        if (a->msg_is_signal) {
            kqvm_dap_status(list, "kind", "SIGNAL (no reply)");
            kqvm_dap_signal_name(a->msg_signal_type, a->msg_signal_rank, text, sizeof(text));
            kqvm_dap_status(list, "signal", text);
        } else {
            kqvm_dap_status(list, "kind", a->msg_expects_reply ? "WAIT / ASYNC (a reply is expected)" : "CALL (fire-and-forget)");
        }
        if (a->msg_expects_reply) {
            snprintf(text, sizeof(text), "%llu", (unsigned long long)a->msg_correlation_id);
            kqvm_dap_status(list, "correlationId", text);
        }
    } else {
        pal_mutex_lock(a->mailbox_mutex);
        size_t i = 0;
        for (kqvm_actor_message_t* m = a->mailbox_head; m != NULL && i < 200; m = m->next, i++) {
            char method[160], sender[64], name[24];
            kqvm_dap_message_method(m->method_id, method, sizeof(method));
            kqvm_dap_sender_name(m->sender_id, sender, sizeof(sender));
            if (m->is_signal) {
                char signal[160];
                kqvm_dap_signal_name(m->signal_type, m->signal_rank, signal, sizeof(signal));
                snprintf(text, sizeof(text), "signal %s to %s from %s (%u args)", signal, method, sender, m->arg_count);
            } else {
                snprintf(text, sizeof(text), "%s from %s (%u args)", method, sender, m->arg_count);
            }
            snprintf(name, sizeof(name), "[%zu]", i);
            kqvm_dap_status(list, name, text);
        }
        pal_mutex_unlock(a->mailbox_mutex);
        if (i == 0) {
            kqvm_dap_status(list, "status", "0 messages (empty)");
        }
    }
}

void kqvm_dap_on_variables(const kqvm_json_t* req) {
    int64_t ref = kqvm_json_get_int(kqvm_json_get(req, "arguments"), "variablesReference", 0);
    kqvm_json_t* list = kqvm_json_array();
    int native = 0;
    pal_mutex_lock(g_dap.mx);
    if (KQVM_DBG_LOAD(&g_dap.stopped) && ref > 0) {
        if (ref >= KQVM_DAP_VAR_BASE) {
            size_t idx = (size_t)(ref - KQVM_DAP_VAR_BASE);
            if (idx < g_dap.var_len) {
                struct kqvm_dap_var var = g_dap.vars[idx]; /* copy: children may grow vars */
                g_dap.view_cpu = var.cpu;
                kqvm_dap_children(&var, list);
            }
        } else {
            int64_t frame = ref / 1000, kind = ref % 1000;
            int64_t index = frame % 1000;
            int in_code = kqvm_dap_view_thread(frame / 1000 + 1);
            native = g_dap.view_native;
            kqvm_dap_frame_t frames[50];
            int n = in_code ? kqvm_dap_walk(frames, 50) : 0;
            if (native) {
                /* nothing of a thread that runs native code is read */
            } else if (kind == KQVM_DAP_SCOPE_GLOBALS) {
                /* the globals are the root's memory: read when it is */
                if (g_dap.view_cpu == NULL) g_dap.view_cpu = g_dap.root_cpu;
                native = !kqvm_dap_cpu_readable(g_dap.view_cpu);
                if (!native) kqvm_dap_globals(list);
            } else if (kind == KQVM_DAP_SCOPE_LOCALS) {
                if (index < n && frames[index].fn != NULL) kqvm_dap_locals(&frames[index], list);
            } else if (kind == KQVM_DAP_SCOPE_REGISTERS) {
                kqvm_cpu_t* cpu = kqvm_dap_thread_cpu(frame / 1000 + 1);
                if (cpu != NULL && index == 0) kqvm_dap_registers(cpu, list);
            } else if (g_dap.view_cpu != NULL) {
                kqvm_dap_actor_scope((int)kind, frames, n, list);
            }
        }
    }
    pal_mutex_unlock(g_dap.mx);
    if (native) {
        kqvm_json_free(list);
        kqvm_dap_respond(req, 0, NULL, KQVM_DAP_RUNS_NATIVE);
        return;
    }
    kqvm_json_t* body = kqvm_json_object();
    kqvm_json_set(body, "variables", list);
    kqvm_dap_respond(req, 1, body, NULL);
}

#endif /* KQVM_ENABLE_DEBUG */
