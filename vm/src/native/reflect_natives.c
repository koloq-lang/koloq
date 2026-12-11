/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* `lang.reflect` (17 ids, 0x1501-0x1512): boxing
 * (`Any`), field access by name, method/function invocation by name, and
 * dynamic instantiation -- invocation through the frame-register VM's
 * reentrant call (kqvm_nested_call_hook).
 *
 * Conventions: a native never throws -- a failed lookup answers an `Any`
 * whose `_box` is MAX_UINT64 (or false), and reflect.kq throws
 * ReflectException. Resolution is by name + arity only; a value is passed
 * only to a parameter of its type (or of a class it derives from).
 *
 * Boxes: an `Any` holds a handle the VM made (reflect_boxes.h), never an
 * address. Every native takes the value and its type from the box the handle
 * names, and refuses a handle it did not make or one of another actor's heap:
 * the `_type_id` an `Any` carries is for `type()`, not for the natives.
 *
 * GC rule, as in every native that allocates more than once: an address a
 * native holds only in a C local is invisible to the collector. Before
 * each allocation that could collect it, the value is written to the
 * native's own reply slot under the OBJREF tag: a tagged slot is a root,
 * and an `address` one would be opaque to the collector.
 */
#include "kqvm/reflect_boxes.h"
#include "kqvm/native.h"

#if KQVM_ENABLE_REFLECT
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "kqvm/actor.h"
#include "kqvm/actor_glue.h"
#include "kqvm/dynlib.h"
#include "kqvm/map_layout.h"
#include "kqvm/opcode.h"
#include "kqvm/pal.h"

#define KQVM_NATIVE_ID_REFLECT_BOX 0x1501u
#define KQVM_NATIVE_ID_REFLECT_UNBOX 0x1502u
#define KQVM_NATIVE_ID_REFLECT_TO_STRING 0x1504u
#define KQVM_NATIVE_ID_REFLECT_GET_FIELD 0x1505u
#define KQVM_NATIVE_ID_REFLECT_SET_FIELD 0x1506u
#define KQVM_NATIVE_ID_REFLECT_HAS_FIELD 0x1507u
#define KQVM_NATIVE_ID_REFLECT_INVOKE 0x1508u
#define KQVM_NATIVE_ID_REFLECT_INVOKE_VOID 0x1509u
#define KQVM_NATIVE_ID_REFLECT_HAS_METHOD 0x150Au
#define KQVM_NATIVE_ID_REFLECT_CALL 0x150Bu
#define KQVM_NATIVE_ID_REFLECT_CALL_VOID 0x150Cu
#define KQVM_NATIVE_ID_REFLECT_HAS_FUNCTION 0x150Du
#define KQVM_NATIVE_ID_REFLECT_GET_GLOBAL 0x150Eu
#define KQVM_NATIVE_ID_REFLECT_SET_GLOBAL 0x150Fu
#define KQVM_NATIVE_ID_REFLECT_CREATE 0x1510u
#define KQVM_NATIVE_ID_REFLECT_GLOBAL_TYPE_BY_NAME 0x1511u
#define KQVM_NATIVE_ID_REFLECT_SPAWN 0x1512u

/* `_box` of the sentinel Any, and the "no such type" answer. */
#define KQVM_REFLECT_NOT_FOUND UINT64_MAX
/* What reflect_create gives for an abstract class, never created: another sentinel, told apart by its caller. */
#define KQVM_REFLECT_ABSTRACT (UINT64_MAX - 1u)

/* A field or method declared private or protected is invisible here. */
#define KQVM_REFLECT_HIDDEN (KQVM_MODIFIER_PRIVATE | KQVM_MODIFIER_PROTECTED)

#define KQVM_REFLECT_MAX_ARGS 32

typedef enum {
    KQVM_RK_PRIMITIVE, /* stored inline, boxed as a heap copy */
    KQVM_RK_STRING,    /* the value IS an address */
    KQVM_RK_REFERENCE, /* class / array / pointer: the value IS an address */
    KQVM_RK_VALUE,     /* struct / tuple / variant: bytes, boxed as a heap copy */
    KQVM_RK_ENUM,      /* an int32 */
    KQVM_RK_UNKNOWN
} kqvm_reflect_kind_t;

static int kqvm_reflect_fault(kqvm_cpu_t* cpu) {
    cpu->fault_opcode = KQVM_OP_CALLN;
    cpu->status = KQVM_STATUS_FAULTED;
    return 0;
}

static kqvm_reflect_kind_t kqvm_reflect_kind(kqvm_cpu_t* cpu, kqvm_type_id_t type_id) {
    if (type_id == KQVM_TYPE_STRING) {
        return KQVM_RK_STRING;
    }
    if (type_id < KQVM_USER_TYPE_ID_START) {
        return kqvm_primitive_size(type_id) > 0 ? KQVM_RK_PRIMITIVE : KQVM_RK_UNKNOWN;
    }
    const kqvm_type_desc_t* d = kqvm_rtti_get_true(cpu->rtti, type_id);
    if (d == NULL) {
        return KQVM_RK_UNKNOWN;
    }
    switch (d->kind) {
        case KQVM_TDK_CLASS:
        case KQVM_TDK_ARRAY:
        case KQVM_TDK_POINTER:
            return KQVM_RK_REFERENCE;
        case KQVM_TDK_STRUCT:
        case KQVM_TDK_TUPLE:
        case KQVM_TDK_VARIANT:
            return KQVM_RK_VALUE;
        case KQVM_TDK_ENUM:
            return KQVM_RK_ENUM;
        default:
            return KQVM_RK_UNKNOWN;
    }
}

/* Byte width of an inline (primitive or enum) value. */
static size_t kqvm_reflect_width(kqvm_cpu_t* cpu, kqvm_type_id_t type_id) {
    if (kqvm_reflect_kind(cpu, type_id) == KQVM_RK_ENUM) {
        return 4;
    }
    return kqvm_primitive_size(type_id);
}

/* The object a class reference designates: `addr`, or the start of the object whose view it
 * is (a later base's or an interface's hidden word). */
static uint64_t kqvm_reflect_object_start(kqvm_cpu_t* cpu, uint64_t addr) {
    uint64_t start = 0;
    if (addr != 0 && kqvm_heap_object_start(cpu->mem, addr, &start) && start != 0) {
        return start;
    }
    return addr;
}

/* The ACTUAL class of the instance `addr` designates (its heap header), else
 * `static_id` -- a reference typed as a base class or an interface boxes its real class, and
 * the box holds the object itself (kqvm_reflect_object_start). */
static kqvm_type_id_t kqvm_reflect_dynamic_type(kqvm_cpu_t* cpu, kqvm_type_id_t static_id, uint64_t addr) {
    const kqvm_type_desc_t* d = kqvm_rtti_get_true(cpu->rtti, static_id);
    if (d == NULL || d->kind != KQVM_TDK_CLASS || addr == 0) {
        return static_id;
    }
    kqvm_type_id_t actual;
    if (kqvm_heap_object_type_at(cpu->mem, kqvm_reflect_object_start(cpu, addr), &actual) &&
        actual >= KQVM_USER_TYPE_ID_START) {
        return actual;
    }
    return static_id;
}

/* The reference of type `target` to the object `addr` designates: the object itself, or its
 * view as `target` when `target` is a later base or an interface of its class (what `cast`
 * gives). A box holds the object; a slot or a field of type `target` holds that view. */
static uint64_t kqvm_reflect_view_as(kqvm_cpu_t* cpu, uint64_t addr, kqvm_type_id_t target) {
    const kqvm_type_desc_t* td = kqvm_rtti_get_true(cpu->rtti, target);
    if (addr == 0 || td == NULL || td->kind != KQVM_TDK_CLASS) {
        return addr;
    }
    uint64_t start = kqvm_reflect_object_start(cpu, addr);
    kqvm_type_id_t real;
    uint32_t sub;
    if (!kqvm_heap_object_type_at(cpu->mem, start, &real) || real == target ||
        !kqvm_rtti_is_from(cpu->rtti, real, target) || !kqvm_rtti_subobject_offset(cpu->rtti, real, target, &sub)) {
        return addr;
    }
    return start + sub - 8u;
}

static void kqvm_reflect_arg_string(kqvm_cpu_t* cpu, uint64_t addr, char* out, size_t cap) {
    uint32_t len = 0;
    const uint8_t* bytes = kqvm_string_bytes(cpu->mem, addr, &len);
    size_t n = (bytes != NULL) ? ((size_t)len < cap - 1 ? (size_t)len : cap - 1) : 0;
    if (n > 0) {
        memcpy(out, bytes, n);
    }
    out[n] = '\0';
}

/* Writes `value` into own field `index` of the instance at `addr`. */
static void kqvm_reflect_write_own_field(kqvm_cpu_t* cpu, kqvm_type_id_t class_id, uint64_t addr, uint32_t index,
                                        kqvm_val_t value) {
    const kqvm_type_desc_t* desc = kqvm_rtti_get(cpu->rtti, class_id);
    int64_t offset;
    if (desc == NULL || !kqvm_rtti_own_field_offset(cpu->rtti, desc, index, &offset)) {
        return;
    }
    memcpy(kqvm_mem_ptr(cpu->mem, addr + (uint64_t)offset), &value.as, kqvm_primitive_size(value.tag));
}

/* Allocates `Any(_box, _type_id)`, its box written by the caller. Returns its address, 0 on exhaustion or when the
 * program has no `lang_reflect_Any`: a program assembled by hand that calls the natives
 * without linking the library that defines it, told once on stderr. */
static uint64_t kqvm_reflect_new_any(kqvm_cpu_t* cpu, uint64_t addr, uint64_t type_id, kqvm_type_id_t* out_class) {
    kqvm_type_id_t any_class = kqvm_rtti_find_type_by_name(cpu->rtti, "lang_reflect_Any");
    *out_class = any_class;
    if (any_class == 0) {
        static int told = 0;
        if (!told) {
            told = 1;
            fprintf(stderr, "kqvm: a reflect_ native returns a lang_reflect_Any, which the program does not define: "
                            "link the lang library (lang.kqs, module lang.reflect)\n");
        }
        return 0;
    }
    uint64_t any = kqvm_cpu_new_class_instance(cpu, any_class);
    if (any == 0) {
        return 0;
    }
    kqvm_reflect_write_own_field(cpu, any_class, any, 0, kqvm_val_i64(KQVM_TYPE_UINT64, (int64_t)addr));
    kqvm_reflect_write_own_field(cpu, any_class, any, 1, kqvm_val_i64(KQVM_TYPE_UINT64, (int64_t)kqvm_rtti_id_value(cpu->rtti, type_id)));
    return any;
}

/* Writes `Any(box, type_id)` as the native's result at `delta`: the value at `addr` boxed under
 * a handle (reflect_boxes.h) the Any owns, or NOT_FOUND as it is. `addr` is rooted in the reply
 * slot first and read back after the Any is allocated: the allocation may collect, and move it. */
static int kqvm_reflect_return_any(kqvm_cpu_t* cpu, size_t delta, uint64_t addr, uint64_t type_id) {
    int boxed = addr != KQVM_REFLECT_NOT_FOUND && addr != KQVM_REFLECT_ABSTRACT && addr != 0;
    if (boxed) {
        kqvm_native_write_stack(cpu, delta, kqvm_val_address(KQVM_TYPE_OBJREF, addr));
    }
    kqvm_type_id_t any_class;
    uint64_t any = kqvm_reflect_new_any(cpu, addr, type_id, &any_class);
    if (any == 0) {
        return kqvm_reflect_fault(cpu);
    }
    if (boxed) {
        size_t unused;
        addr = kqvm_native_read_stack(cpu, delta, &unused).as.u64;
        uint64_t handle = kqvm_reflect_box_new(cpu->mem, addr, (uint32_t)type_id);
        if (handle == 0 || !kqvm_gc_final_own(&cpu->mem->gc, any, KQVM_GC_FINAL_REFLECT_BOX, handle)) {
            return kqvm_reflect_fault(cpu);
        }
        kqvm_reflect_write_own_field(cpu, any_class, any, 0, kqvm_val_i64(KQVM_TYPE_UINT64, (int64_t)handle));
    }
    kqvm_native_write_stack(cpu, delta, kqvm_val_address(any_class, any));
    return 1;
}

/* Whether a value of type `have` may be read as one of type `want`: the same type, or an
 * object of a class derived from `want`. */
static int kqvm_reflect_type_fits(kqvm_cpu_t* cpu, kqvm_type_id_t have, kqvm_type_id_t want) {
    if (have == want) {
        return 1;
    }
    kqvm_type_id_t h = kqvm_rtti_true_type_id(cpu->rtti, have);
    kqvm_type_id_t w = kqvm_rtti_true_type_id(cpu->rtti, want);
    if (h == w) {
        return 1;
    }
    const kqvm_type_desc_t* wd = w >= KQVM_USER_TYPE_ID_START ? kqvm_rtti_get_true(cpu->rtti, w) : NULL;
    return wd != NULL && wd->kind == KQVM_TDK_CLASS && kqvm_rtti_is_from(cpu->rtti, h, w);
}

/* The value the box `handle` holds, and its type, when it is a box of this actor's heap that
 * `lang.reflect` made; 0 otherwise -- a handle of the program's own making names no value. */
static int kqvm_reflect_open(kqvm_cpu_t* cpu, uint64_t handle, uint64_t* addr, kqvm_type_id_t* type) {
    uint32_t t = 0;
    if (!kqvm_reflect_box_get(cpu->mem, handle, addr, &t)) {
        return 0;
    }
    *type = (kqvm_type_id_t)t;
    return 1;
}

/* Boxes the value `v` of type `type_id` to a heap address: the value's own
 * address for a string or a reference, a fresh heap copy otherwise (a
 * composite read off the stack is ALREADY a fresh heap copy). */
static uint64_t kqvm_reflect_box_value(kqvm_cpu_t* cpu, kqvm_val_t v, kqvm_type_id_t type_id) {
    switch (kqvm_reflect_kind(cpu, type_id)) {
        case KQVM_RK_STRING:
        case KQVM_RK_REFERENCE:
        case KQVM_RK_VALUE:
            return v.as.u64;
        case KQVM_RK_PRIMITIVE:
        case KQVM_RK_ENUM: {
            size_t width = kqvm_reflect_width(cpu, type_id);
            size_t scratch = kqvm_cpu_heap_alloc(cpu, type_id, width > 0 ? width : 1);
            if (scratch != 0 && width > 0) {
                memcpy(kqvm_mem_ptr(cpu->mem, scratch), &v.as, width);
            }
            return scratch;
        }
        default:
            return v.as.u64;
    }
}

/* Boxes the `width`-byte value stored at `src` (a field or a global): a
 * reference or string is read as its address; anything else is copied. */
static uint64_t kqvm_reflect_box_at(kqvm_cpu_t* cpu, uint64_t src, kqvm_type_id_t type_id, kqvm_type_id_t* out_type) {
    *out_type = type_id;
    kqvm_reflect_kind_t k = kqvm_reflect_kind(cpu, type_id);
    if (k == KQVM_RK_STRING || k == KQVM_RK_REFERENCE) {
        uint64_t addr = 0;
        memcpy(&addr, kqvm_mem_ptr(cpu->mem, src), sizeof(addr));
        if (k == KQVM_RK_REFERENCE) {
            *out_type = kqvm_reflect_dynamic_type(cpu, type_id, addr);
            if (*out_type != type_id) {
                addr = kqvm_reflect_object_start(cpu, addr);
            }
        }
        return addr;
    }
    size_t width = (k == KQVM_RK_VALUE) ? (size_t)kqvm_rtti_type_size(cpu->rtti, type_id) : kqvm_reflect_width(cpu, type_id);
    size_t copy = kqvm_cpu_heap_alloc(cpu, type_id, width > 0 ? width : 1);
    if (copy != 0 && width > 0) {
        memcpy(kqvm_mem_ptr(cpu->mem, copy), kqvm_mem_ptr(cpu->mem, src), width);
    }
    return copy;
}

/* The value boxed at `addr`, as a `type_id` value ready to push or return
 * (_extract_boxed_value). A composite stays a heap address: the
 * composite-aware push/write copies its bytes. */
static kqvm_val_t kqvm_reflect_unbox_at(kqvm_cpu_t* cpu, uint64_t addr, kqvm_type_id_t type_id) {
    switch (kqvm_reflect_kind(cpu, type_id)) {
        case KQVM_RK_REFERENCE:
            return kqvm_val_address(type_id, kqvm_reflect_view_as(cpu, addr, type_id));
        case KQVM_RK_STRING:
        case KQVM_RK_VALUE:
            return kqvm_val_address(type_id, addr);
        case KQVM_RK_ENUM: {
            kqvm_val_t v = kqvm_val_decode(KQVM_TYPE_INT32, kqvm_mem_ptr(cpu->mem, addr));
            v.tag = type_id;
            return v;
        }
        case KQVM_RK_PRIMITIVE:
            return kqvm_val_decode(type_id, kqvm_mem_ptr(cpu->mem, addr));
        default:
            return kqvm_val_i64(KQVM_TYPE_INT32, 0);
    }
}

/* Copies the value boxed at `value_addr` into the storage at `dst`. */
static void kqvm_reflect_store_at(kqvm_cpu_t* cpu, uint64_t dst, kqvm_type_id_t type_id, uint64_t value_addr) {
    kqvm_reflect_kind_t k = kqvm_reflect_kind(cpu, type_id);
    if (k == KQVM_RK_STRING || k == KQVM_RK_REFERENCE) {
        uint64_t stored = k == KQVM_RK_REFERENCE ? kqvm_reflect_view_as(cpu, value_addr, type_id) : value_addr;
        memcpy(kqvm_mem_ptr(cpu->mem, dst), &stored, sizeof(stored));
        return;
    }
    size_t width = (k == KQVM_RK_VALUE) ? (size_t)kqvm_rtti_type_size(cpu->rtti, type_id) : kqvm_reflect_width(cpu, type_id);
    if (width > 0) {
        memmove(kqvm_mem_ptr(cpu->mem, dst), kqvm_mem_ptr(cpu->mem, value_addr), width);
    }
}

/* ---- box / unbox / to_string ------------------------------------------------ */

static int kqvm_native_reflect_box(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t v = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_type_id_t type_id = v.tag;
    if (type_id == KQVM_TYPE_ADDRESS && v.as.u64 != 0) {
        /* A class parameter is declared `address` in its function's
         * signature, so it arrives here untyped. The language has no source
         * type for a bare address: one that is exactly the start of a live
         * class instance is that instance (kqvm_heap_resolve_object_type
         * checks header and footer). Anything else stays ADDRESS. */
        kqvm_type_id_t actual;
        if (kqvm_heap_resolve_object_type(cpu->mem, v.as.u64, &actual) && actual >= KQVM_USER_TYPE_ID_START) {
            const kqvm_type_desc_t* d = kqvm_rtti_get_true(cpu->rtti, actual);
            if (d != NULL && d->kind == KQVM_TDK_CLASS) {
                type_id = actual;
            }
        }
    } else if (kqvm_reflect_kind(cpu, type_id) == KQVM_RK_REFERENCE) {
        kqvm_type_id_t actual = kqvm_reflect_dynamic_type(cpu, type_id, v.as.u64);
        if (actual != type_id) {
            v.as.u64 = kqvm_reflect_object_start(cpu, v.as.u64);
        }
        type_id = actual;
    }
    /* A map comes untyped (`__koloq_map_create` gives an OBJREF, and a store keeps it): its header
     * block names it, boxed as the map pointer, the type `unbox<map<K, V>>` compares with. */
    if ((type_id == KQVM_TYPE_OBJREF || type_id == KQVM_TYPE_ADDRESS) && v.as.u64 != 0 && kqvm_map_types(cpu)) {
        kqvm_type_id_t held = 0;
        if (kqvm_heap_object_type_at(cpu->mem, v.as.u64, &held) && held == cpu->map_type_header) {
            /* the program's own pointer to the header, the first registered (the one its `map#N`
             * name): the VM may register another later, under the same name */
            for (size_t i = 0; i < cpu->rtti->used; i++) {
                const kqvm_type_desc_t* d = kqvm_rtti_get(cpu->rtti, (kqvm_type_id_t)(KQVM_USER_TYPE_ID_START + i));
                if (d != NULL && d->kind == KQVM_TDK_POINTER && d->element_type_id == cpu->map_type_header) {
                    type_id = (kqvm_type_id_t)(KQVM_USER_TYPE_ID_START + i);
                    break;
                }
            }
        }
    }
    uint64_t addr = kqvm_reflect_box_value(cpu, v, type_id);
    return kqvm_reflect_return_any(cpu, d0, addr, type_id);
}

static int kqvm_native_reflect_unbox(kqvm_cpu_t* cpu) {
    size_t d0, d1, d2;
    kqvm_val_t box_v = kqvm_native_read_stack(cpu, 0, &d0);
    (void)kqvm_native_read_stack(cpu, d0, &d1);
    kqvm_val_t probe_v = kqvm_native_read_stack(cpu, d0 + d1, &d2);
    size_t delta = d0 + d1 + d2;
    /* T is the element type of the probe array<T,0> (serialize_decode's trick). */
    const kqvm_type_desc_t* probe = kqvm_rtti_get(cpu->rtti, probe_v.tag);
    kqvm_type_id_t target = (probe != NULL) ? probe->element_type_id : 0;
    uint64_t addr = 0;
    kqvm_type_id_t held = 0;
    /* the box's value, read as T only when T is its type, or a class it derives from */
    if (target == 0 || !kqvm_reflect_open(cpu, box_v.as.u64, &addr, &held) || !kqvm_reflect_type_fits(cpu, held, target)) {
        kqvm_native_write_stack(cpu, delta, kqvm_val_i64(KQVM_TYPE_INT32, 0));
        return 1;
    }
    kqvm_native_write_stack(cpu, delta, kqvm_reflect_unbox_at(cpu, addr, target));
    return 1;
}

static void kqvm_reflect_format_primitive(kqvm_val_t v, kqvm_type_id_t t, char* out, size_t cap) {
    switch (t) {
        case KQVM_TYPE_BOOL:
            snprintf(out, cap, "%s", v.as.u64 ? "True" : "False"); /* capitalised */
            break;
        case KQVM_TYPE_FLOAT32:
        case KQVM_TYPE_FLOAT64: {
            double d = (t == KQVM_TYPE_FLOAT32) ? (double)v.as.f32 : v.as.f64;
            snprintf(out, cap, "%.17g", d);
            /* Shortest form that reads back to the same value. */
            for (int prec = 1; prec <= 17; prec++) {
                char tmp[64];
                snprintf(tmp, sizeof(tmp), "%.*g", prec, d);
                if (strtod(tmp, NULL) == d) {
                    snprintf(out, cap, "%s", tmp);
                    break;
                }
            }
            if (strchr(out, '.') == NULL && strchr(out, 'e') == NULL && strchr(out, 'n') == NULL &&
                strchr(out, 'i') == NULL) {
                strncat(out, ".0", cap - strlen(out) - 1);
            }
            break;
        }
        case KQVM_TYPE_UINT8:
        case KQVM_TYPE_UINT16:
        case KQVM_TYPE_UINT32:
        case KQVM_TYPE_UINT64:
            snprintf(out, cap, "%" PRIu64, v.as.u64);
            break;
        default:
            snprintf(out, cap, "%" PRId64, v.as.i64);
            break;
    }
}

static int kqvm_native_reflect_to_string(kqvm_cpu_t* cpu) {
    size_t d0, d1;
    kqvm_val_t box_v = kqvm_native_read_stack(cpu, 0, &d0);
    (void)kqvm_native_read_stack(cpu, d0, &d1);
    size_t delta = d0 + d1;
    kqvm_val_t addr_v = kqvm_val_i64(KQVM_TYPE_UINT64, 0);
    kqvm_type_id_t t = 0;
    if (!kqvm_reflect_open(cpu, box_v.as.u64, &addr_v.as.u64, &t)) {
        t = 0;
    }
    char text[512];
    text[0] = '\0';
    switch (kqvm_reflect_kind(cpu, t)) {
        case KQVM_RK_STRING: {
            uint32_t len = 0;
            const uint8_t* bytes = kqvm_string_bytes(cpu->mem, addr_v.as.u64, &len);
            uint64_t s = kqvm_cpu_alloc_string_result(cpu, bytes != NULL ? (const char*)bytes : "", bytes != NULL ? len : 0);
            kqvm_native_write_stack(cpu, delta, kqvm_val_address(KQVM_TYPE_STRING, s));
            return 1;
        }
        case KQVM_RK_PRIMITIVE:
        case KQVM_RK_ENUM:
            kqvm_reflect_format_primitive(kqvm_reflect_unbox_at(cpu, addr_v.as.u64, t),
                                         kqvm_reflect_kind(cpu, t) == KQVM_RK_ENUM ? KQVM_TYPE_INT32 : t, text,
                                         sizeof(text));
            break;
        default: {
            const kqvm_type_desc_t* d = kqvm_rtti_get(cpu->rtti, t);
            const char* name = (d != NULL) ? kqvm_rtti_string(cpu->rtti, d->name_idx) : NULL;
            snprintf(text, sizeof(text), "%s@%" PRIu64, name != NULL ? name : "unknown", addr_v.as.u64);
            break;
        }
    }
    uint64_t s = kqvm_cpu_alloc_string_result(cpu, text, strlen(text));
    kqvm_native_write_stack(cpu, delta, kqvm_val_address(KQVM_TYPE_STRING, s));
    return 1;
}

/* ---- Fields ------------------------------------------------------------------- */

/* The field `name` of `type_id`, then of each of its parents in declaration
 * order, recursively: 1 and its type when found PUBLIC, -1 when found hidden,
 * 0 when absent. Every parent, not only the first: under multiple
 * inheritance a field may come from a second parent. */
static int kqvm_reflect_find_field_in(kqvm_cpu_t* cpu, kqvm_type_id_t type_id, const char* name,
                                     kqvm_type_id_t* out_field_type, int depth) {
    const kqvm_type_desc_t* d = kqvm_rtti_get_true(cpu->rtti, type_id);
    if (d == NULL || depth > 64) {
        return 0;
    }
    for (uint32_t i = 0; i < d->field_count; i++) {
        const char* fname = kqvm_rtti_string(cpu->rtti, d->fields[i].name_idx);
        if (fname != NULL && strcmp(fname, name) == 0) {
            if (d->fields[i].modifiers & KQVM_REFLECT_HIDDEN) {
                return -1;
            }
            *out_field_type = d->fields[i].type_id;
            return 1;
        }
    }
    for (uint32_t p = 0; p < d->parent_count; p++) {
        int r = kqvm_reflect_find_field_in(cpu, d->parent_type_ids[p], name, out_field_type, depth + 1);
        if (r != 0) {
            return r;
        }
    }
    return 0;
}

/* A PUBLIC field `name` of an instance of `type_id`, declared there or in any
 * ancestor: its type and its offset in THAT instance. The offset is the
 * concrete type's, not the declaring class's: a second parent's fields come
 * after the first parent's (kqvm_rtti_field_offset_by_name). 0 when absent or
 * not public. */
static int kqvm_reflect_find_field(kqvm_cpu_t* cpu, kqvm_type_id_t type_id, const char* name,
                                  kqvm_type_id_t* out_field_type, int64_t* out_offset) {
    if (kqvm_reflect_find_field_in(cpu, type_id, name, out_field_type, 0) != 1) {
        return 0;
    }
    return out_offset == NULL || kqvm_rtti_field_offset_by_name(cpu->rtti, type_id, name, out_offset);
}

static int kqvm_native_reflect_get_field(kqvm_cpu_t* cpu) {
    size_t d0, d1, d2;
    kqvm_val_t box_v = kqvm_native_read_stack(cpu, 0, &d0);
    (void)kqvm_native_read_stack(cpu, d0, &d1);
    kqvm_val_t name_v = kqvm_native_read_stack(cpu, d0 + d1, &d2);
    size_t delta = d0 + d1 + d2;
    char name[256];
    kqvm_reflect_arg_string(cpu, name_v.as.u64, name, sizeof(name));
    kqvm_type_id_t ftype;
    int64_t off;
    uint64_t addr = 0;
    kqvm_type_id_t type = 0;
    if (!kqvm_reflect_open(cpu, box_v.as.u64, &addr, &type) || addr == 0 ||
        !kqvm_reflect_find_field(cpu, type, name, &ftype, &off)) {
        return kqvm_reflect_return_any(cpu, delta, KQVM_REFLECT_NOT_FOUND, 0);
    }
    kqvm_type_id_t result_type;
    uint64_t boxed = kqvm_reflect_box_at(cpu, addr + (uint64_t)off, ftype, &result_type);
    return kqvm_reflect_return_any(cpu, delta, boxed, result_type);
}

static int kqvm_native_reflect_set_field(kqvm_cpu_t* cpu) {
    size_t d0, d1, d2, d3, d4;
    kqvm_val_t box_v = kqvm_native_read_stack(cpu, 0, &d0);
    (void)kqvm_native_read_stack(cpu, d0, &d1);
    kqvm_val_t name_v = kqvm_native_read_stack(cpu, d0 + d1, &d2);
    kqvm_val_t value_v = kqvm_native_read_stack(cpu, d0 + d1 + d2, &d3);
    (void)kqvm_native_read_stack(cpu, d0 + d1 + d2 + d3, &d4);
    size_t delta = d0 + d1 + d2 + d3 + d4;
    char name[256];
    kqvm_reflect_arg_string(cpu, name_v.as.u64, name, sizeof(name));
    kqvm_type_id_t ftype;
    int64_t off;
    int ok = 0;
    uint64_t addr = 0, value = 0;
    kqvm_type_id_t type = 0, vtype = 0;
    /* both boxes this actor's, the field's type the value's -- Koloq's own assignment rule */
    if (kqvm_reflect_open(cpu, box_v.as.u64, &addr, &type) && addr != 0 &&
        kqvm_reflect_open(cpu, value_v.as.u64, &value, &vtype) &&
        kqvm_reflect_find_field(cpu, type, name, &ftype, &off) && kqvm_reflect_type_fits(cpu, vtype, ftype)) {
        kqvm_reflect_store_at(cpu, addr + (uint64_t)off, ftype, value);
        ok = 1;
    }
    kqvm_native_write_stack(cpu, delta, kqvm_val_i64(KQVM_TYPE_BOOL, ok));
    return 1;
}

static int kqvm_native_reflect_has_field(kqvm_cpu_t* cpu) {
    size_t d0, d1;
    kqvm_val_t type_v = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_val_t name_v = kqvm_native_read_stack(cpu, d0, &d1);
    char name[256];
    kqvm_reflect_arg_string(cpu, name_v.as.u64, name, sizeof(name));
    kqvm_type_id_t ftype;
    int has = kqvm_reflect_find_field(cpu, kqvm_rtti_value_id(cpu->rtti, type_v.as.u64), name, &ftype, NULL);
    kqvm_native_write_stack(cpu, d0 + d1, kqvm_val_i64(KQVM_TYPE_BOOL, has));
    return 1;
}

/* ---- Invocation -------------------------------------------------------------- */

/* A resolved callee: the frame-register VM's description of it (its code
 * word, its parameters and return type). */
typedef struct kqvm_reflect_callee {
    kqvm_nested_target_t t2;
    uint32_t first_param; /* 1 for a method (skips `self`), 0 for a free function */
    /* What to add to the instance's address to get the `self` the method
     * expects: the offset of its declaring class inside the instance. A
     * method of a second parent reads its fields at that parent's own
     * offsets, and the compiler calls it with `lea self+delta`. */
    uint64_t self_delta;
} kqvm_reflect_callee_t;

static uint32_t kqvm_reflect_arity(const kqvm_reflect_callee_t* c) {
    uint32_t params = c->t2.param_count;
    return params > c->first_param ? params - c->first_param : 0;
}

/* A PUBLIC method `name` (compiled name minus its signature suffix) of
 * `type_id`, then of each of its parents in declaration order, recursively
 * (every parent, not only the first). With `arity` >= 0 only one taking
 * that many explicit arguments matches. Fills `out` when `out` is non-NULL. */
static int kqvm_reflect_find_method_in(kqvm_cpu_t* cpu, kqvm_type_id_t type_id, const char* name, int arity,
                                      kqvm_reflect_callee_t* out, int depth, uint64_t self_delta) {
    {
        const kqvm_type_desc_t* d = kqvm_rtti_get_true(cpu->rtti, type_id);
        if (d == NULL || depth > 64) {
            return 0;
        }
        const char* class_name = kqvm_rtti_string(cpu->rtti, d->name_idx);
        for (uint32_t i = 0; i < d->method_count; i++) {
            if (d->methods[i].modifiers & KQVM_REFLECT_HIDDEN) {
                continue;
            }
            const char* mname = kqvm_rtti_string(cpu->rtti, d->methods[i].name_idx);
            if (mname == NULL || class_name == NULL) {
                continue;
            }
            char plain[256];
            kqvm_rtti_demangle_name(mname, plain, sizeof(plain));
            if (strcmp(plain, name) != 0) {
                continue;
            }
            if (arity < 0 && out == NULL) {
                return 1;
            }
            char symbol[512];
            snprintf(symbol, sizeof(symbol), "%s@%s", class_name, mname);
            kqvm_reflect_callee_t c;
            memset(&c, 0, sizeof c);
            /* the function by its symbol in the frame-register VM's tables: first in the load
             * that defines the class (two versions of one module define classes of one name) */
            const kqvm_dynlib_t* owner = kqvm_dynlib_owner_of(cpu->dynlibs, type_id);
            if (cpu->vm == NULL || kqvm_nested_find_in_hook == NULL ||
                !kqvm_nested_find_in_hook(cpu, owner, 0, symbol, &c.t2)) {
                continue;
            }
            c.first_param = 1;
            c.self_delta = self_delta;
            if (arity >= 0 && (int)kqvm_reflect_arity(&c) != arity) {
                continue;
            }
            if (out != NULL) {
                *out = c;
            }
            return 1;
        }
        /* Parents are laid out one after the other after the vtable: a later
         * parent starts past the fields of those before it, as in
         * kqvm_rtti_field_offset_by_name. */
        uint32_t current = 8;
        int later = 0;
        for (uint32_t p = 0; p < d->parent_count; p++) {
            const kqvm_type_desc_t* pd = kqvm_rtti_get(cpu->rtti, d->parent_type_ids[p]);
            int class_parent = d->kind == KQVM_TDK_CLASS && pd != NULL && pd->kind == KQVM_TDK_CLASS;
            uint64_t base = 0;
            if (class_parent) {
                base = kqvm_rtti_place_parent(cpu->rtti, d->parent_type_ids[p], later, &current, NULL) - 8u;
            }
            if (kqvm_reflect_find_method_in(cpu, d->parent_type_ids[p], name, arity, out, depth + 1,
                                           self_delta + base)) {
                return 1;
            }
            if (class_parent) {
                later = 1;
            }
        }
    }
    return 0;
}

static int kqvm_reflect_find_method(kqvm_cpu_t* cpu, kqvm_type_id_t type_id, const char* name, int arity,
                                   kqvm_reflect_callee_t* out) {
    return kqvm_reflect_find_method_in(cpu, type_id, name, arity, out, 0, 0);
}

/* The value and the type of every Any in the array<Any> at `array_addr`, from their boxes; 0
 * when one is not a box of this actor's heap. */
static int kqvm_reflect_read_args(kqvm_cpu_t* cpu, uint64_t array_addr, uint64_t* addrs, kqvm_type_id_t* types,
                                 uint32_t* count) {
    kqvm_array_view_t view;
    if (array_addr == 0 || !kqvm_array_load(cpu, array_addr, &view)) {
        *count = 0;
        return 1;
    }
    if (view.size > KQVM_REFLECT_MAX_ARGS) {
        return 0;
    }
    kqvm_type_id_t any_class = kqvm_rtti_find_type_by_name(cpu->rtti, "lang_reflect_Any");
    const kqvm_type_desc_t* any_desc = kqvm_rtti_get(cpu->rtti, any_class);
    int64_t off_addr = 0;
    if (any_desc == NULL || !kqvm_rtti_own_field_offset(cpu->rtti, any_desc, 0, &off_addr)) {
        return 0;
    }
    for (uint32_t i = 0; i < view.size; i++) {
        uint64_t any = 0;
        memcpy(&any, kqvm_mem_ptr(cpu->mem, view.elements_off + (uint64_t)i * view.elem_size), sizeof(any));
        uint64_t handle = 0;
        if (any != 0) {
            memcpy(&handle, kqvm_mem_ptr(cpu->mem, any + (uint64_t)off_addr), sizeof(handle));
        }
        if (!kqvm_reflect_open(cpu, handle, &addrs[i], &types[i])) {
            return 0;
        }
    }
    *count = view.size;
    return 1;
}

/* Runs `c` with the boxed arguments (each read as the PARAMETER's type,
 * _extract_boxed_value), returning its boxed result. `*out_addr` is
 * NOT_FOUND on a resolution failure, 0 for a void call or an unwanted
 * result. Returns 0 only when the callee faulted or halted. */
static int kqvm_reflect_run(kqvm_cpu_t* cpu, const kqvm_reflect_callee_t* c, int has_self, uint64_t self_addr,
                           const uint64_t* arg_addrs, const kqvm_type_id_t* arg_types, uint32_t nargs,
                           int want_return, size_t delta, uint64_t* out_addr, uint64_t* out_type) {
    kqvm_val_t args[KQVM_REFLECT_MAX_ARGS];
    for (uint32_t i = 0; i < nargs; i++) {
        kqvm_type_id_t ptype = c->first_param + i < KQVM_NESTED_MAX_PARAMS ? c->t2.param_types[c->first_param + i] : 0;
        /* an object passed where a class is expected is of that class, as `cast` checks: an
         * object of another load's class of the same name is not (two versions of one module) */
        const kqvm_type_desc_t* pd = ptype >= KQVM_USER_TYPE_ID_START ? kqvm_rtti_get_true(cpu->rtti, ptype) : NULL;
        kqvm_type_id_t real;
        if (pd != NULL && pd->kind == KQVM_TDK_CLASS && arg_addrs[i] != 0 &&
            kqvm_heap_object_type_at(cpu->mem, kqvm_reflect_object_start(cpu, arg_addrs[i]), &real) &&
            !kqvm_rtti_is_from(cpu->rtti, real, kqvm_rtti_true_type_id(cpu->rtti, ptype))) {
            *out_addr = KQVM_REFLECT_NOT_FOUND;
            *out_type = 0;
            return 1;
        }
        /* any other value is read as the parameter's type only when it is of that type */
        if (pd == NULL && !kqvm_reflect_type_fits(cpu, arg_types[i], ptype)) {
            *out_addr = KQVM_REFLECT_NOT_FOUND;
            *out_type = 0;
            return 1;
        }
        args[i] = kqvm_reflect_unbox_at(cpu, arg_addrs[i], ptype);
    }
    kqvm_type_id_t ret_type = c->t2.return_type;
    if (ret_type == KQVM_TYPE_NONE) {
        ret_type = 0;
    }
    kqvm_val_t ret = kqvm_val_none();
    int ran = kqvm_nested_call_hook != NULL &&
              kqvm_nested_call_hook(cpu, c->t2.fnref, has_self, has_self ? self_addr + c->self_delta : self_addr,
                                    args, nargs, want_return ? ret_type : 0, &ret);
    if (!ran) {
        return 0;
    }
    *out_addr = 0;
    *out_type = 0;
    if (want_return && ret_type != 0) {
        /* Rooted before boxing allocates (a returned reference or copy). */
        kqvm_native_write_stack(cpu, delta, kqvm_val_address(KQVM_TYPE_OBJREF, ret.as.u64));
        kqvm_type_id_t t = ret.tag != KQVM_TYPE_NONE ? ret.tag : ret_type;
        if (kqvm_reflect_kind(cpu, t) == KQVM_RK_REFERENCE) {
            kqvm_type_id_t actual = kqvm_reflect_dynamic_type(cpu, t, ret.as.u64);
            if (actual != t) {
                ret.as.u64 = kqvm_reflect_object_start(cpu, ret.as.u64);
            }
            t = actual;
        }
        *out_addr = kqvm_reflect_box_value(cpu, ret, ret.tag != KQVM_TYPE_NONE ? ret.tag : ret_type);
        *out_type = t;
    }
    return 1;
}

static int kqvm_reflect_invoke(kqvm_cpu_t* cpu, int want_return) {
    size_t d0, d1, d2, d3;
    kqvm_val_t box_v = kqvm_native_read_stack(cpu, 0, &d0);
    (void)kqvm_native_read_stack(cpu, d0, &d1);
    kqvm_val_t name_v = kqvm_native_read_stack(cpu, d0 + d1, &d2);
    kqvm_val_t args_v = kqvm_native_read_stack(cpu, d0 + d1 + d2, &d3);
    size_t delta = d0 + d1 + d2 + d3;
    char name[256];
    kqvm_reflect_arg_string(cpu, name_v.as.u64, name, sizeof(name));

    uint64_t arg_addrs[KQVM_REFLECT_MAX_ARGS];
    kqvm_type_id_t arg_types[KQVM_REFLECT_MAX_ARGS];
    uint32_t nargs = 0;
    kqvm_reflect_callee_t c;
    uint64_t result = KQVM_REFLECT_NOT_FOUND, result_type = 0;
    uint64_t self = 0;
    kqvm_type_id_t self_type = 0;
    if (kqvm_reflect_open(cpu, box_v.as.u64, &self, &self_type) && self != 0 &&
        kqvm_reflect_read_args(cpu, args_v.as.u64, arg_addrs, arg_types, &nargs) &&
        kqvm_reflect_find_method(cpu, self_type, name, (int)nargs, &c)) {
        if (!kqvm_reflect_run(cpu, &c, 1, self, arg_addrs, arg_types, nargs, want_return, delta, &result,
                             &result_type)) {
            return 0;
        }
    }
    if (!want_return) {
        kqvm_native_write_stack(cpu, delta, kqvm_val_i64(KQVM_TYPE_BOOL, result != KQVM_REFLECT_NOT_FOUND));
        return 1;
    }
    return kqvm_reflect_return_any(cpu, delta, result, result_type);
}

static int kqvm_native_reflect_has_method(kqvm_cpu_t* cpu) {
    size_t d0, d1;
    kqvm_val_t type_v = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_val_t name_v = kqvm_native_read_stack(cpu, d0, &d1);
    char name[256];
    kqvm_reflect_arg_string(cpu, name_v.as.u64, name, sizeof(name));
    int has = kqvm_reflect_find_method(cpu, kqvm_rtti_value_id(cpu->rtti, type_v.as.u64), name, -1, NULL);
    kqvm_native_write_stack(cpu, d0 + d1, kqvm_val_i64(KQVM_TYPE_BOOL, has));
    return 1;
}

/* create(type_id, args) -> Any: a fresh instance (vtable installed), then
 * the `init` taking as many arguments as `args` holds. */
/* Whether a slot of the class's virtual method table is an abstract method no class redefines:
 * such a class is abstract, and never created (rtti.md, the modifier 128). */
static int kqvm_reflect_class_is_abstract(const kqvm_rtti_table_t* rtti, kqvm_type_id_t class_id) {
    uint32_t count = 0;
    uint32_t* slots = kqvm_rtti_virtual_method_slots(rtti, class_id, &count);
    int abstract = 0;
    for (uint32_t i = 0; i < count && !abstract; i++) {
        kqvm_type_id_t impl;
        if (!kqvm_rtti_resolve_virtual_impl(rtti, class_id, slots[i], &impl)) continue;
        const kqvm_type_desc_t* d = kqvm_rtti_get(rtti, impl);
        for (uint32_t m = 0; d != NULL && m < d->method_count; m++) {
            if (d->methods[m].name_idx == slots[i] && (d->methods[m].modifiers & KQVM_MODIFIER_ABSTRACT) != 0) {
                abstract = 1;
                break;
            }
        }
    }
    pal_free(slots);
    return abstract;
}

static int kqvm_native_reflect_create(kqvm_cpu_t* cpu) {
    size_t d0, d1;
    kqvm_val_t type_v = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_val_t args_v = kqvm_native_read_stack(cpu, d0, &d1);
    size_t delta = d0 + d1;
    kqvm_type_id_t class_id = kqvm_rtti_value_id(cpu->rtti, type_v.as.u64);
    const kqvm_type_desc_t* d = kqvm_rtti_get_true(cpu->rtti, class_id);
    uint64_t arg_addrs[KQVM_REFLECT_MAX_ARGS];
    kqvm_type_id_t arg_types[KQVM_REFLECT_MAX_ARGS];
    uint32_t nargs = 0;
    kqvm_reflect_callee_t c;
    if (d != NULL && d->kind == KQVM_TDK_CLASS && kqvm_reflect_class_is_abstract(cpu->rtti, class_id)) {
        return kqvm_reflect_return_any(cpu, delta, KQVM_REFLECT_ABSTRACT, 0);
    }
    if (d == NULL || d->kind != KQVM_TDK_CLASS || !kqvm_reflect_read_args(cpu, args_v.as.u64, arg_addrs, arg_types, &nargs) ||
        !kqvm_reflect_find_method(cpu, class_id, "init", (int)nargs, &c)) {
        return kqvm_reflect_return_any(cpu, delta, KQVM_REFLECT_NOT_FOUND, 0);
    }
    uint64_t instance = kqvm_cpu_new_class_instance(cpu, class_id);
    if (instance == 0) {
        return kqvm_reflect_fault(cpu);
    }
    /* Rooted before the constructor runs and before the Any is allocated. */
    kqvm_native_write_stack(cpu, delta, kqvm_val_address(KQVM_TYPE_OBJREF, instance));
    uint64_t unused_addr, unused_type;
    if (!kqvm_reflect_run(cpu, &c, 1, instance, arg_addrs, arg_types, nargs, 0, delta, &unused_addr, &unused_type)) {
        return 0;
    }
    /* the instance as the constructor left it: a collection may have moved it, its root followed */
    size_t unused;
    instance = kqvm_native_read_stack(cpu, delta, &unused).as.u64;
    return kqvm_reflect_return_any(cpu, delta, instance, class_id);
}

/* `reflect_spawn(type_id) -> Actor`: an actor of the class `type_id` (a type of the program or of a
 * loaded library, `dynlib_type_by_name`) spawned as `spawn` does, by its constructor without an
 * argument: its descriptor applied, then `init`, then `onStart`. The nil actor for a type that is
 * no actor class, an abstract one, or one whose constructor takes arguments (reflect.kq throws
 * ReflectException). Unlike the other natives of this file, a refusal of its descriptor throws
 * ActorException, as a `spawn` does. */
static int kqvm_native_reflect_spawn(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t type_v = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_type_id_t class_id = kqvm_rtti_value_id(cpu->rtti, type_v.as.u64);
    const kqvm_type_desc_t* d = kqvm_rtti_get_true(cpu->rtti, class_id);
    struct kqvm_vm* vm = (struct kqvm_vm*)cpu->vm;
    kqvm_reflect_callee_t c;
    int takes_args = kqvm_reflect_find_method(cpu, class_id, "init", -1, &c) &&
                     !kqvm_reflect_find_method(cpu, class_id, "init", 0, &c);
    if (vm == NULL || d == NULL || d->kind != KQVM_TDK_CLASS || !d->is_actor || takes_args ||
        kqvm_reflect_class_is_abstract(cpu->rtti, class_id)) {
        kqvm_native_write_stack(cpu, d0, kqvm_val_address(KQVM_TYPE_ACTOR_REF, KQVM_ACTOR_NIL));
        return 1;
    }
    uint64_t id = kqvm_vm_actor_spawn(vm, class_id, NULL, 0, NULL, NULL, 0);
    if (id == 0) {
        char* why = kqvm_vm_take_spawn_error(vm);
        if (why == NULL) {
            return kqvm_reflect_fault(cpu);
        }
        int thrown = kqvm_cpu_throw_exception_with_message(cpu, KQVM_OP_CALLN, "koloq_actor_exception", why, strlen(why));
        pal_free(why);
        return thrown;
    }
    kqvm_native_write_stack(cpu, d0, kqvm_val_address(KQVM_TYPE_ACTOR_REF, id));
    return 1;
}

/* ---- Free functions and globals, across every loaded .kqd -------------------- */

/* A PUBLIC export `name` of `kind` in any loaded library, with its owner. */
static int kqvm_reflect_find_export(kqvm_cpu_t* cpu, const char* name, uint8_t kind, uint64_t* out_addr,
                                   kqvm_dynlib_t** out_lib, const kqvm_dynlib_export_t** out_exp) {
    if (cpu->dynlibs == NULL) {
        return 0;
    }
    kqvm_dynlib_lock(cpu->dynlibs);
    int found = kqvm_dynlib_resolve_symbol(cpu->dynlibs, name, NULL, out_addr, out_lib, out_exp) &&
                (*out_exp)->symbol_type == kind;
    kqvm_dynlib_unlock(cpu->dynlibs);
    return found;
}

/* An exported function `name` with the boxed `args`: of any load (`scope` NULL: the loads in
 * their order, the first that exports it) or of the load `scope` alone (Module.call). */
int kqvm_reflect_call_in(kqvm_cpu_t* cpu, const kqvm_dynlib_t* scope, uint64_t name_str, uint64_t args_array,
                        int want_return, size_t delta) {
    char name[256];
    kqvm_reflect_arg_string(cpu, name_str, name, sizeof(name));

    uint64_t result = KQVM_REFLECT_NOT_FOUND, result_type = 0;
    uint64_t code = 0;
    kqvm_dynlib_t* lib = NULL;
    const kqvm_dynlib_export_t* exp = NULL;
    uint64_t arg_addrs[KQVM_REFLECT_MAX_ARGS];
    kqvm_type_id_t arg_types[KQVM_REFLECT_MAX_ARGS];
    uint32_t nargs = 0;
    int exported = 0;
    if (scope == NULL) {
        exported = kqvm_reflect_find_export(cpu, name, KQVM_DYNSYM_FUNCTION, &code, &lib, &exp);
    } else if (cpu->dynlibs != NULL) {
        kqvm_dynlib_lock(cpu->dynlibs);
        exp = kqvm_dynlib_find_export(scope, name);
        exported = exp != NULL && exp->symbol_type == KQVM_DYNSYM_FUNCTION;
        kqvm_dynlib_unlock(cpu->dynlibs);
    }
    if (exported && kqvm_reflect_read_args(cpu, args_array, arg_addrs, arg_types, &nargs)) {
        kqvm_reflect_callee_t c;
        memset(&c, 0, sizeof c);
        c.first_param = 0;
        c.self_delta = 0;
        /* the library's function by its export name, through the frame-register VM's hook */
        int found = cpu->vm != NULL && kqvm_nested_find_in_hook != NULL &&
                    kqvm_nested_find_in_hook(cpu, scope, scope != NULL, name, &c.t2);
        if (found && kqvm_reflect_arity(&c) == nargs) {
            if (!kqvm_reflect_run(cpu, &c, 0, 0, arg_addrs, arg_types, nargs, want_return, delta, &result, &result_type)) {
                return 0;
            }
        }
    }
    if (!want_return) {
        kqvm_native_write_stack(cpu, delta, kqvm_val_i64(KQVM_TYPE_BOOL, result != KQVM_REFLECT_NOT_FOUND));
        return 1;
    }
    return kqvm_reflect_return_any(cpu, delta, result, result_type);
}

static int kqvm_reflect_call(kqvm_cpu_t* cpu, int want_return) {
    size_t d0, d1;
    kqvm_val_t name_v = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_val_t args_v = kqvm_native_read_stack(cpu, d0, &d1);
    return kqvm_reflect_call_in(cpu, NULL, name_v.as.u64, args_v.as.u64, want_return, d0 + d1);
}

static int kqvm_native_reflect_has_function(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t name_v = kqvm_native_read_stack(cpu, 0, &d0);
    char name[256];
    kqvm_reflect_arg_string(cpu, name_v.as.u64, name, sizeof(name));
    uint64_t addr;
    kqvm_dynlib_t* lib;
    const kqvm_dynlib_export_t* exp;
    int has = kqvm_reflect_find_export(cpu, name, KQVM_DYNSYM_FUNCTION, &addr, &lib, &exp);
    kqvm_native_write_stack(cpu, d0, kqvm_val_i64(KQVM_TYPE_BOOL, has));
    return 1;
}

/* A DATA export's type: the export's own type id, in the program's ids. */
static kqvm_type_id_t kqvm_reflect_global_type(const kqvm_dynlib_t* lib, const kqvm_dynlib_export_t* exp) {
    return kqvm_dynlib_map_type(lib, (kqvm_type_id_t)exp->type_id);
}

static int kqvm_native_reflect_get_global(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t name_v = kqvm_native_read_stack(cpu, 0, &d0);
    char name[256];
    kqvm_reflect_arg_string(cpu, name_v.as.u64, name, sizeof(name));
    uint64_t addr;
    kqvm_dynlib_t* lib;
    const kqvm_dynlib_export_t* exp;
    if (!kqvm_reflect_find_export(cpu, name, KQVM_DYNSYM_DATA, &addr, &lib, &exp)) {
        return kqvm_reflect_return_any(cpu, d0, KQVM_REFLECT_NOT_FOUND, 0);
    }
    kqvm_type_id_t t = kqvm_reflect_global_type(lib, exp);
    if (kqvm_reflect_kind(cpu, t) == KQVM_RK_UNKNOWN) {
        return kqvm_reflect_return_any(cpu, d0, KQVM_REFLECT_NOT_FOUND, 0);
    }
    kqvm_type_id_t result_type;
    uint64_t boxed = kqvm_reflect_box_at(cpu, addr, t, &result_type);
    return kqvm_reflect_return_any(cpu, d0, boxed, result_type);
}

static int kqvm_native_reflect_set_global(kqvm_cpu_t* cpu) {
    size_t d0, d1, d2;
    kqvm_val_t name_v = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_val_t value_v = kqvm_native_read_stack(cpu, d0, &d1);
    (void)kqvm_native_read_stack(cpu, d0 + d1, &d2);
    char name[256];
    kqvm_reflect_arg_string(cpu, name_v.as.u64, name, sizeof(name));
    uint64_t addr;
    kqvm_dynlib_t* lib;
    const kqvm_dynlib_export_t* exp;
    int ok = 0;
    uint64_t value = 0;
    kqvm_type_id_t vtype = 0;
    if (kqvm_reflect_open(cpu, value_v.as.u64, &value, &vtype) &&
        kqvm_reflect_find_export(cpu, name, KQVM_DYNSYM_DATA, &addr, &lib, &exp)) {
        kqvm_type_id_t t = kqvm_reflect_global_type(lib, exp);
        if (kqvm_reflect_type_fits(cpu, vtype, t)) {
            kqvm_mem_global_lock(cpu->mem, addr);
            kqvm_reflect_store_at(cpu, addr, t, value);
            kqvm_mem_global_unlock(cpu->mem, addr);
            ok = 1;
        }
    }
    kqvm_native_write_stack(cpu, d0 + d1 + d2, kqvm_val_i64(KQVM_TYPE_BOOL, ok));
    return 1;
}

/* global_type_by_name(name) -> uint64: the program's id of a type of that
 * name in any loaded library (searched by name: type ids differ per library). */
static int kqvm_native_reflect_global_type_by_name(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t name_v = kqvm_native_read_stack(cpu, 0, &d0);
    char name[256];
    kqvm_reflect_arg_string(cpu, name_v.as.u64, name, sizeof(name));
    uint64_t result = KQVM_REFLECT_NOT_FOUND;
    if (cpu->dynlibs != NULL) {
        kqvm_dynlib_lock(cpu->dynlibs);
        for (size_t i = 0; i < cpu->dynlibs->lib_count; i++) {
            kqvm_type_id_t id = kqvm_dynlib_type_by_name(cpu->dynlibs->libs[i], name);
            if (id != 0) {
                result = id;
                break;
            }
        }
        kqvm_dynlib_unlock(cpu->dynlibs);
    }
    kqvm_native_write_stack(cpu, d0, kqvm_val_i64(KQVM_TYPE_UINT64, (int64_t)kqvm_rtti_id_value(cpu->rtti, result)));
    return 1;
}

int kqvm_native_dispatch_reflect(kqvm_cpu_t* cpu, uint32_t native_id) {
    switch (native_id) {
        case KQVM_NATIVE_ID_REFLECT_BOX: return kqvm_native_reflect_box(cpu);
        case KQVM_NATIVE_ID_REFLECT_UNBOX: return kqvm_native_reflect_unbox(cpu);
        case KQVM_NATIVE_ID_REFLECT_TO_STRING: return kqvm_native_reflect_to_string(cpu);
        case KQVM_NATIVE_ID_REFLECT_GET_FIELD: return kqvm_native_reflect_get_field(cpu);
        case KQVM_NATIVE_ID_REFLECT_SET_FIELD: return kqvm_native_reflect_set_field(cpu);
        case KQVM_NATIVE_ID_REFLECT_HAS_FIELD: return kqvm_native_reflect_has_field(cpu);
        case KQVM_NATIVE_ID_REFLECT_INVOKE: return kqvm_reflect_invoke(cpu, 1);
        case KQVM_NATIVE_ID_REFLECT_INVOKE_VOID: return kqvm_reflect_invoke(cpu, 0);
        case KQVM_NATIVE_ID_REFLECT_HAS_METHOD: return kqvm_native_reflect_has_method(cpu);
        case KQVM_NATIVE_ID_REFLECT_CALL: return kqvm_reflect_call(cpu, 1);
        case KQVM_NATIVE_ID_REFLECT_CALL_VOID: return kqvm_reflect_call(cpu, 0);
        case KQVM_NATIVE_ID_REFLECT_HAS_FUNCTION: return kqvm_native_reflect_has_function(cpu);
        case KQVM_NATIVE_ID_REFLECT_GET_GLOBAL: return kqvm_native_reflect_get_global(cpu);
        case KQVM_NATIVE_ID_REFLECT_SET_GLOBAL: return kqvm_native_reflect_set_global(cpu);
        case KQVM_NATIVE_ID_REFLECT_CREATE: return kqvm_native_reflect_create(cpu);
        case KQVM_NATIVE_ID_REFLECT_SPAWN: return kqvm_native_reflect_spawn(cpu);
        case KQVM_NATIVE_ID_REFLECT_GLOBAL_TYPE_BY_NAME: return kqvm_native_reflect_global_type_by_name(cpu);
        default: return kqvm_reflect_fault(cpu);
    }
}
#endif /* KQVM_ENABLE_REFLECT */
