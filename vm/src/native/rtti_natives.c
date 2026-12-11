/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* `lang.rtti` (28 ids, 0x0C01-0x0C1C): read-only
 * introspection over the RTTI section the compiler already produces --
 * name/kind/size, class hierarchy, fields, methods, container element
 * types, and the current call stack. No native here COMPUTES type
 * metadata; each one just exposes what this VM's own RTTI table
 * (include/kqvm/rtti.h) already knows.
 *
 * `rtti_method_signature`/`lang.rtti.signature(MethodInfo)` resolves
 * across modules: loader.c registers a FUNCTION type for
 * every class method's inline signature, and this native hands back its
 * id. Only a function type's PARAMETER and RETURN types remain unread --
 * nothing in this VM exposes them.
 *
 * One thing this module's own conformance program
 * (tests/lang/modules/lang.rtti/programs/basics.kq) explicitly does NOT
 * exercise, confirmed by reading its own top-of-file comment, not
 * guessed -- left narrower on purpose:
 *   - Actor-vs-plain-CLASS `kind()`: the RTTI table has no ACTOR/CLASS
 *     distinction (both share KQVM_TDK_CLASS, doc/vm/dev/03-types-and-
 *     rtti.md part 3.9) -- `rtti_kind` reports CLASS (5)
 *     uniformly for both, never ACTOR (10). basics.kq uses only plain
 *     classes (`Animal`/`Dog`), never an actor class, so this never
 *     surfaces there.
 * POINTER's own element type (`has_element_type`/`element_type` on a
 * `ptr<T>`) is not exercised by basics.kq either (only ARRAY's own
 * element_type is): a known gap of that program, which the natives below
 * handle all the same.
 */
#include "kqvm/native.h"

#if KQVM_ENABLE_RTTI
#include "kqvm/opcode.h"
#include "kqvm/actor.h" /* type_of an actor reference: its class, from the registry */

#include <string.h>

#define KQVM_NATIVE_ID_RTTI_TYPE_OF 0x0C01u
#define KQVM_NATIVE_ID_RTTI_TYPE_BY_NAME 0x0C02u
#define KQVM_NATIVE_ID_RTTI_NAME 0x0C03u
#define KQVM_NATIVE_ID_RTTI_KIND 0x0C04u
#define KQVM_NATIVE_ID_RTTI_SIZE 0x0C05u
#define KQVM_NATIVE_ID_RTTI_HAS_PARENT 0x0C06u
#define KQVM_NATIVE_ID_RTTI_PARENT 0x0C07u
#define KQVM_NATIVE_ID_RTTI_IS_DERIVED_FROM 0x0C08u
#define KQVM_NATIVE_ID_RTTI_FIELD_COUNT 0x0C09u
#define KQVM_NATIVE_ID_RTTI_FIELD_NAME 0x0C0Au
#define KQVM_NATIVE_ID_RTTI_FIELD_TYPE_ID 0x0C0Bu
#define KQVM_NATIVE_ID_RTTI_FIELD_OFFSET 0x0C0Cu
#define KQVM_NATIVE_ID_RTTI_FIELD_VISIBILITY 0x0C0Du
#define KQVM_NATIVE_ID_RTTI_METHOD_COUNT 0x0C0Eu
#define KQVM_NATIVE_ID_RTTI_METHOD_NAME 0x0C0Fu
#define KQVM_NATIVE_ID_RTTI_METHOD_SIGNATURE 0x0C10u
#define KQVM_NATIVE_ID_RTTI_METHOD_IS_STATIC 0x0C11u
#define KQVM_NATIVE_ID_RTTI_METHOD_IS_VIRTUAL 0x0C12u
#define KQVM_NATIVE_ID_RTTI_METHOD_VISIBILITY 0x0C13u
#define KQVM_NATIVE_ID_RTTI_HAS_ELEMENT_TYPE 0x0C14u
#define KQVM_NATIVE_ID_RTTI_ELEMENT_TYPE 0x0C15u
#define KQVM_NATIVE_ID_RTTI_STACK_TRACE 0x0C16u
#define KQVM_NATIVE_ID_RTTI_BUILD_FIELDS 0x0C17u
#define KQVM_NATIVE_ID_RTTI_BUILD_METHODS 0x0C18u
#define KQVM_NATIVE_ID_RTTI_ALIGN_OF 0x0C19u
#define KQVM_NATIVE_ID_RTTI_METHOD_IS_SIGNAL 0x0C1Au
#define KQVM_NATIVE_ID_RTTI_METHOD_HANDLED_COUNT 0x0C1Bu
#define KQVM_NATIVE_ID_RTTI_METHOD_HANDLED 0x0C1Cu

/* Sentinel for "no such type"/"no parent"/"no element type"/"no
 * signature" -- MAX_UINT64 (real type ids stay far below this, allocated sequentially
 * from KQVM_USER_TYPE_ID_START).
 */
#define KQVM_RTTI_NOT_FOUND 0xFFFFFFFFFFFFFFFFull

/* lang.rtti.TypeKind values -- MUST match `export enum TypeKind` in
 * lib/koloq/rtti/rtti.kq exactly.
 */
#define KQVM_RTTI_KIND_PRIMITIVE 0
#define KQVM_RTTI_KIND_STRUCT 1
#define KQVM_RTTI_KIND_TUPLE 2
#define KQVM_RTTI_KIND_ENUM 3
#define KQVM_RTTI_KIND_VARIANT 4
#define KQVM_RTTI_KIND_CLASS 5
#define KQVM_RTTI_KIND_ARRAY 6
#define KQVM_RTTI_KIND_FUNCTION 8
#define KQVM_RTTI_KIND_FUTURE 11
#define KQVM_RTTI_KIND_INTERFACE 12
#define KQVM_RTTI_KIND_ACTOR_INTERFACE 13
#define KQVM_RTTI_KIND_FLAGS_ENUM 14

/* lang.rtti.Visibility values -- MUST match `export enum Visibility`. */
#define KQVM_RTTI_VIS_PUBLIC 0
#define KQVM_RTTI_VIS_PROTECTED 1
#define KQVM_RTTI_VIS_PRIVATE 2

/* KQVM_MODIFIER_* membership check: the modifiers are a bitmask, one
 * bit per MODIFIER_*, tested with `&` (this RTTI's own
 * kqvm_method_desc_t/kqvm_field_desc_t.modifiers convention, rtti.h),
 * a field or method carrying any number of them at once.
 */
static int kqvm_rtti_visibility_from_modifiers(uint32_t modifiers) {
    if (modifiers & KQVM_MODIFIER_PRIVATE) {
        return KQVM_RTTI_VIS_PRIVATE;
    }
    if (modifiers & KQVM_MODIFIER_PROTECTED) {
        return KQVM_RTTI_VIS_PROTECTED;
    }
    return KQVM_RTTI_VIS_PUBLIC;
}

/* Uppercase primitive names -- the names reflection reports, the
 * type's UPPERCASE identifier: "INT32", "FLOAT64", "STRING", ...
 * Programs compare against them, so they are part of the module's API.
 * Deliberately a SEPARATE table from value.c's own kqvm_type_name (that
 * one is lowercase, debug/disassembly-oriented, and its own doc comment
 * calls out user-type ids with a "user#N" fallback this module has no
 * use for -- rtti_name resolves a user type id through the real RTTI
 * table's own registered name instead, never through this table).
 */
static const char* kqvm_rtti_primitive_name(kqvm_type_id_t type_id) {
    switch (type_id) {
        case KQVM_TYPE_INT8:      return "INT8";
        case KQVM_TYPE_INT16:     return "INT16";
        case KQVM_TYPE_INT32:     return "INT32";
        case KQVM_TYPE_INT64:     return "INT64";
        case KQVM_TYPE_UINT8:     return "UINT8";
        case KQVM_TYPE_UINT16:    return "UINT16";
        case KQVM_TYPE_UINT32:    return "UINT32";
        case KQVM_TYPE_UINT64:    return "UINT64";
        case KQVM_TYPE_FLOAT32:   return "FLOAT32";
        case KQVM_TYPE_FLOAT64:   return "FLOAT64";
        case KQVM_TYPE_BOOL:      return "BOOL";
        case KQVM_TYPE_CHAR:      return "CHAR";
        case KQVM_TYPE_STRING:    return "STRING";
        case KQVM_TYPE_POOL:      return "POOL";
        case KQVM_TYPE_ADDRESS:   return "ADDRESS";
        case KQVM_TYPE_WCHAR:     return "WCHAR";
        case KQVM_TYPE_ACTOR_REF: return "ACTOR_REF";
        case KQVM_TYPE_FUTURE:    return "FUTURE";
        default:                 return "NONE";
    }
}

static int kqvm_rtti_native_map_kind(const kqvm_type_desc_t* desc) {
    if (desc->kind == KQVM_TDK_CLASS && desc->is_interface) {
        return desc->is_actor ? KQVM_RTTI_KIND_ACTOR_INTERFACE : KQVM_RTTI_KIND_INTERFACE;
    }
    switch (desc->kind) {
        case KQVM_TDK_STRUCT:  return KQVM_RTTI_KIND_STRUCT;
        case KQVM_TDK_TUPLE:   return KQVM_RTTI_KIND_TUPLE;
        case KQVM_TDK_ENUM:    return desc->is_flags ? KQVM_RTTI_KIND_FLAGS_ENUM : KQVM_RTTI_KIND_ENUM;
        case KQVM_TDK_VARIANT: return KQVM_RTTI_KIND_VARIANT;
        case KQVM_TDK_CLASS:   return KQVM_RTTI_KIND_CLASS;
        case KQVM_TDK_ARRAY:   return KQVM_RTTI_KIND_ARRAY;
        case KQVM_TDK_FUTURE:  return KQVM_RTTI_KIND_FUTURE;
        case KQVM_TDK_FUNCTION: return KQVM_RTTI_KIND_FUNCTION;
        default:              return KQVM_RTTI_KIND_PRIMITIVE;
    }
}


static void kqvm_rtti_return_string(kqvm_cpu_t* cpu, const char* text, size_t delta) {
    kqvm_native_write_stack(cpu, delta, kqvm_val_address(KQVM_TYPE_STRING, kqvm_cpu_alloc_string_result(cpu, text, strlen(text))));
}

/* Writes `value` into the `field_index`-th OWN field of the instance at
 * `instance_addr` (already `class_id`-shaped, per
 * kqvm_cpu_new_class_instance, cpu.h -- shared with `serialize`).
 * Returns 0 if the field can't be resolved (shouldn't happen for the
 * three fixed wrapper classes this file uses it for --
 * TypeInfo/FieldInfo/MethodInfo, `root`-guaranteed to exist with
 * exactly the shape their own rtti.kq source declares).
 */
static int kqvm_rtti_native_write_field(kqvm_cpu_t* cpu, kqvm_type_id_t class_id, uint64_t instance_addr,
                                        uint32_t field_index, kqvm_val_t value) {
    const kqvm_type_desc_t* desc = kqvm_rtti_get(cpu->rtti, class_id);
    int64_t offset;
    if (!kqvm_rtti_own_field_offset(cpu->rtti, desc, field_index, &offset)) {
        return 0;
    }
    size_t width = kqvm_primitive_size(value.tag);
    kqvm_mem_global_lock(cpu->mem, instance_addr + (uint64_t)offset);
    memcpy(kqvm_mem_ptr(cpu->mem, instance_addr + (uint64_t)offset), &value.as, width);
    kqvm_mem_global_unlock(cpu->mem, instance_addr + (uint64_t)offset);
    return 1;
}

/* Allocates a real `lang.rtti.TypeInfo` wrapping `type_id`. Returns 0
 * (out params untouched) if `lang_rtti_TypeInfo` isn't registered at
 * all -- shouldn't happen for a real compiled caller (every one of
 * these natives is only ever reachable by way of `import lang.rtti`,
 * which pulls its own class declarations into RTTI unconditionally).
 */
static int kqvm_rtti_native_new_type_info(kqvm_cpu_t* cpu, uint64_t type_id, uint64_t* out_addr,
                                          kqvm_type_id_t* out_class_id) {
    kqvm_type_id_t class_id = kqvm_rtti_find_type_by_name(cpu->rtti, "lang_rtti_TypeInfo");
    if (class_id == 0) {
        return 0;
    }
    uint64_t addr = kqvm_cpu_new_class_instance(cpu, class_id);
    if (addr == 0) {
        return 0;
    }
    kqvm_rtti_native_write_field(cpu, class_id, addr, 0, kqvm_val_i64(KQVM_TYPE_UINT64, (int64_t)kqvm_rtti_id_value(cpu->rtti, type_id)));
    *out_addr = addr;
    *out_class_id = class_id;
    return 1;
}

/* Shared by build_fields/build_methods: a real `FieldInfo`/`MethodInfo`
 * instance (`class_name`), `{_owner_id: owner_id, _index: index}`.
 */
static uint64_t kqvm_rtti_native_new_member_info(kqvm_cpu_t* cpu, const char* class_name, uint64_t owner_id,
                                                 int32_t index, kqvm_type_id_t* out_class_id) {
    kqvm_type_id_t class_id = kqvm_rtti_find_type_by_name(cpu->rtti, class_name);
    if (class_id == 0) {
        return 0;
    }
    uint64_t addr = kqvm_cpu_new_class_instance(cpu, class_id);
    if (addr == 0) {
        return 0;
    }
    kqvm_rtti_native_write_field(cpu, class_id, addr, 0, kqvm_val_i64(KQVM_TYPE_UINT64, (int64_t)owner_id));
    kqvm_rtti_native_write_field(cpu, class_id, addr, 1, kqvm_val_i64(KQVM_TYPE_INT32, index));
    *out_class_id = class_id;
    return addr;
}

/* --- type_of / type_by_name / name / kind / size --------------------- */

static int kqvm_native_rtti_type_of(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t value = kqvm_native_read_stack(cpu, 0, &d0);
    uint64_t type_id = (uint64_t)value.tag;

    /* Dynamic (not static/declared) type for a class instance: the slot's
     * own tag is the STATIC type of the reference (e.g. `Animal` for
     * `var a : Animal = Dog()`) -- the true dynamic type lives on the
     * heap allocation's own header, written once at construction time
     * regardless of which static-typed variable later references it.
     * Read through the SAME
     * direct header read kqvm_exception_object_type_id already uses
     * elsewhere in this file for an analogous "read an object's real
     * type off its own header" need.
     */
    const kqvm_type_desc_t* static_desc = kqvm_rtti_get(cpu->rtti, value.tag);
    uint64_t start = 0;
    /* A reference to a later base or an interface is a view: its address is a hidden word
     * inside the object, whose header is at the object's start. */
    if (static_desc != NULL && static_desc->kind == KQVM_TDK_CLASS && value.as.u64 != 0 &&
        kqvm_heap_object_start(cpu->mem, value.as.u64, &start) && start != 0) {
        kqvm_obj_header_t* header = kqvm_heap_header(cpu->mem, (size_t)start);
        if (header != NULL && header->type_id != 0) {
            type_id = (uint64_t)header->type_id;
        }
    }

    /* An actor reference: the class of the actor it names when the VM knows it -- an actor of
     * this program, alive -- and the root class Actor otherwise (a stopped actor, nil, one from
     * elsewhere). */
    if (value.tag == KQVM_TYPE_ACTOR_REF) {
        kqvm_type_id_t actor_class = kqvm_rtti_find_type_by_name(cpu->rtti, "koloq_actor");
        kqvm_actor_t* actor = cpu->actor_registry != NULL && value.as.u64 != 0
                                 ? kqvm_actor_lookup(cpu->actor_registry, value.as.u64)
                                 : NULL;
        if (actor != NULL && actor->state != KQVM_ACTOR_STOPPED && actor->class_type_id != 0) {
            actor_class = actor->class_type_id;
        }
        if (actor_class != 0) {
            type_id = (uint64_t)actor_class;
        }
    }

    uint64_t info_addr;
    kqvm_type_id_t info_class_id;
    if (!kqvm_rtti_native_new_type_info(cpu, type_id, &info_addr, &info_class_id)) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    kqvm_native_write_stack(cpu, d0, kqvm_val_address(info_class_id, info_addr));
    return 1;
}

static int kqvm_native_rtti_type_by_name(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t name_v = kqvm_native_read_stack(cpu, 0, &d0);
    uint32_t len;
    const uint8_t* bytes = kqvm_string_bytes(cpu->mem, name_v.as.u64, &len);
    char name_buf[256];
    size_t copy_len = (len < sizeof(name_buf) - 1) ? len : sizeof(name_buf) - 1;
    memcpy(name_buf, bytes, copy_len);
    name_buf[copy_len] = '\0';

    kqvm_type_id_t found = kqvm_rtti_find_type_by_name(cpu->rtti, name_buf);
    uint64_t result = (found != 0) ? kqvm_rtti_id_value(cpu->rtti, found) : KQVM_RTTI_NOT_FOUND;
    kqvm_native_write_stack(cpu, d0, kqvm_val_i64(KQVM_TYPE_UINT64, (int64_t)result));
    return 1;
}

static int kqvm_native_rtti_name(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t type_id_v = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_type_id_t type_id = kqvm_rtti_value_id(cpu->rtti, type_id_v.as.u64);

    if (type_id < KQVM_USER_TYPE_ID_START) {
        kqvm_rtti_return_string(cpu, kqvm_rtti_primitive_name(type_id), d0);
        return 1;
    }
    const kqvm_type_desc_t* desc = kqvm_rtti_get_true(cpu->rtti, type_id);
    const char* name = (desc != NULL) ? kqvm_rtti_string(cpu->rtti, desc->name_idx) : NULL;
    if (name == NULL) {
        name = "unknown";
    }
    /* A function-signature type is named `<method>_<signature-key>`; report
     * the source-level method name, matching rtti_method_name -- the
     * demangling applies to exactly this kind and no other: any other name
     * is reported as it is stored. */
    char demangled[256];
    if (desc != NULL && desc->kind == KQVM_TDK_FUNCTION) {
        kqvm_rtti_demangle_name(name, demangled, sizeof(demangled));
        name = demangled;
    }
    kqvm_rtti_return_string(cpu, name, d0);
    return 1;
}

static int kqvm_native_rtti_kind(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t type_id_v = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_type_id_t type_id = kqvm_rtti_value_id(cpu->rtti, type_id_v.as.u64);

    int kind = KQVM_RTTI_KIND_PRIMITIVE;
    if (type_id >= KQVM_USER_TYPE_ID_START) {
        const kqvm_type_desc_t* desc = kqvm_rtti_get_true(cpu->rtti, type_id);
        if (desc != NULL) {
            kind = kqvm_rtti_native_map_kind(desc);
        }
    }
    kqvm_native_write_stack(cpu, d0, kqvm_val_i64(KQVM_TYPE_INT32, kind));
    return 1;
}

static int kqvm_native_rtti_size(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t type_id_v = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_type_id_t type_id = kqvm_rtti_value_id(cpu->rtti, type_id_v.as.u64);
    uint64_t size = (uint64_t)kqvm_rtti_type_size(cpu->rtti, type_id);
    kqvm_native_write_stack(cpu, d0, kqvm_val_i64(KQVM_TYPE_UINT64, (int64_t)size));
    return 1;
}

/* --- Hierarchy --------------------------------------------------------- */

static int kqvm_native_rtti_has_parent(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t type_id_v = kqvm_native_read_stack(cpu, 0, &d0);
    const kqvm_type_desc_t* desc = kqvm_rtti_get_true(cpu->rtti, kqvm_rtti_value_id(cpu->rtti, type_id_v.as.u64));
    int has_parent = desc != NULL && desc->parent_count > 0;
    kqvm_native_write_stack(cpu, d0, kqvm_val_bool(has_parent));
    return 1;
}

static int kqvm_native_rtti_parent(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t type_id_v = kqvm_native_read_stack(cpu, 0, &d0);
    const kqvm_type_desc_t* desc = kqvm_rtti_get_true(cpu->rtti, kqvm_rtti_value_id(cpu->rtti, type_id_v.as.u64));
    uint64_t result = (desc != NULL && desc->parent_count > 0) ? kqvm_rtti_id_value(cpu->rtti, desc->parent_type_ids[0]) : KQVM_RTTI_NOT_FOUND;
    kqvm_native_write_stack(cpu, d0, kqvm_val_i64(KQVM_TYPE_UINT64, (int64_t)result));
    return 1;
}

static int kqvm_native_rtti_is_derived_from(kqvm_cpu_t* cpu) {
    size_t d0, d1;
    kqvm_val_t type_id_v = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_val_t other_id_v = kqvm_native_read_stack(cpu, d0, &d1);
    int result = kqvm_rtti_is_from(cpu->rtti, kqvm_rtti_value_id(cpu->rtti, type_id_v.as.u64), kqvm_rtti_value_id(cpu->rtti, other_id_v.as.u64));
    kqvm_native_write_stack(cpu, d0 + d1, kqvm_val_bool(result));
    return 1;
}

/* --- Fields -------------------------------------------------------------- */

static int kqvm_native_rtti_field_count(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t type_id_v = kqvm_native_read_stack(cpu, 0, &d0);
    const kqvm_type_desc_t* desc = kqvm_rtti_get_true(cpu->rtti, kqvm_rtti_value_id(cpu->rtti, type_id_v.as.u64));
    int32_t count = (desc != NULL && (desc->kind == KQVM_TDK_CLASS || desc->kind == KQVM_TDK_STRUCT))
                        ? (int32_t)desc->field_count
                        : 0;
    kqvm_native_write_stack(cpu, d0, kqvm_val_i64(KQVM_TYPE_INT32, count));
    return 1;
}

static int kqvm_native_rtti_field_name(kqvm_cpu_t* cpu) {
    size_t d0, d1;
    kqvm_val_t type_id_v = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_val_t index_v = kqvm_native_read_stack(cpu, d0, &d1);
    const kqvm_type_desc_t* desc = kqvm_rtti_get_true(cpu->rtti, kqvm_rtti_value_id(cpu->rtti, type_id_v.as.u64));
    uint32_t idx = (uint32_t)index_v.as.i64;
    const char* name = "";
    if (desc != NULL && idx < desc->field_count) {
        const char* s = kqvm_rtti_string(cpu->rtti, desc->fields[idx].name_idx);
        if (s != NULL) {
            name = s;
        }
    }
    kqvm_rtti_return_string(cpu, name, d0 + d1);
    return 1;
}

static int kqvm_native_rtti_field_type_id(kqvm_cpu_t* cpu) {
    size_t d0, d1;
    kqvm_val_t type_id_v = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_val_t index_v = kqvm_native_read_stack(cpu, d0, &d1);
    const kqvm_type_desc_t* desc = kqvm_rtti_get_true(cpu->rtti, kqvm_rtti_value_id(cpu->rtti, type_id_v.as.u64));
    uint32_t idx = (uint32_t)index_v.as.i64;
    uint64_t result = KQVM_RTTI_NOT_FOUND;
    if (desc != NULL && idx < desc->field_count) {
        result = kqvm_rtti_id_value(cpu->rtti, desc->fields[idx].type_id);
    }
    kqvm_native_write_stack(cpu, d0 + d1, kqvm_val_i64(KQVM_TYPE_UINT64, (int64_t)result));
    return 1;
}

static int kqvm_native_rtti_field_offset(kqvm_cpu_t* cpu) {
    size_t d0, d1;
    kqvm_val_t type_id_v = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_val_t index_v = kqvm_native_read_stack(cpu, d0, &d1);
    const kqvm_type_desc_t* desc = kqvm_rtti_get_true(cpu->rtti, kqvm_rtti_value_id(cpu->rtti, type_id_v.as.u64));
    int64_t offset = 0;
    kqvm_rtti_own_field_offset(cpu->rtti, desc, (uint32_t)index_v.as.i64, &offset);
    kqvm_native_write_stack(cpu, d0 + d1, kqvm_val_i64(KQVM_TYPE_INT64, offset));
    return 1;
}

static int kqvm_native_rtti_field_visibility(kqvm_cpu_t* cpu) {
    size_t d0, d1;
    kqvm_val_t type_id_v = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_val_t index_v = kqvm_native_read_stack(cpu, d0, &d1);
    const kqvm_type_desc_t* desc = kqvm_rtti_get_true(cpu->rtti, kqvm_rtti_value_id(cpu->rtti, type_id_v.as.u64));
    uint32_t idx = (uint32_t)index_v.as.i64;
    int vis = KQVM_RTTI_VIS_PUBLIC;
    if (desc != NULL && idx < desc->field_count) {
        vis = kqvm_rtti_visibility_from_modifiers(desc->fields[idx].modifiers);
    }
    kqvm_native_write_stack(cpu, d0 + d1, kqvm_val_i64(KQVM_TYPE_INT32, vis));
    return 1;
}

/* --- Methods ------------------------------------------------------------- */

static int kqvm_native_rtti_method_count(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t type_id_v = kqvm_native_read_stack(cpu, 0, &d0);
    const kqvm_type_desc_t* desc = kqvm_rtti_get_true(cpu->rtti, kqvm_rtti_value_id(cpu->rtti, type_id_v.as.u64));
    int32_t count = (desc != NULL && desc->kind == KQVM_TDK_CLASS) ? (int32_t)desc->method_count : 0;
    kqvm_native_write_stack(cpu, d0, kqvm_val_i64(KQVM_TYPE_INT32, count));
    return 1;
}

static int kqvm_native_rtti_method_name(kqvm_cpu_t* cpu) {
    size_t d0, d1;
    kqvm_val_t type_id_v = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_val_t index_v = kqvm_native_read_stack(cpu, d0, &d1);
    const kqvm_type_desc_t* desc = kqvm_rtti_get_true(cpu->rtti, kqvm_rtti_value_id(cpu->rtti, type_id_v.as.u64));
    uint32_t idx = (uint32_t)index_v.as.i64;
    char demangled[256];
    demangled[0] = '\0';
    if (desc != NULL && desc->kind == KQVM_TDK_CLASS && idx < desc->method_count) {
        const char* raw = kqvm_rtti_string(cpu->rtti, desc->methods[idx].name_idx);
        if (raw != NULL) {
            kqvm_rtti_demangle_name(raw, demangled, sizeof(demangled));
        }
    }
    kqvm_rtti_return_string(cpu, demangled, d0 + d1);
    return 1;
}

static int kqvm_native_rtti_method_signature(kqvm_cpu_t* cpu) {
    /* The method's own FUNCTION type id, the same id any function
     * value of that signature carries -- the type that names `fn(params) -> ret`.
     * NOT_FOUND only when there is genuinely no such type: an out-of-range
     * index, a non-class receiver, or a method the producing toolchain
     * wrote no signature id for. */
    size_t d0, d1;
    kqvm_val_t type_id_v = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_val_t index_v = kqvm_native_read_stack(cpu, d0, &d1);
    const kqvm_type_desc_t* desc = kqvm_rtti_get_true(cpu->rtti, kqvm_rtti_value_id(cpu->rtti, type_id_v.as.u64));
    uint32_t idx = (uint32_t)index_v.as.i64;
    uint64_t result = KQVM_RTTI_NOT_FOUND;
    if (desc != NULL && desc->kind == KQVM_TDK_CLASS && idx < desc->method_count &&
        desc->methods[idx].signature_type_id != 0) {
        result = kqvm_rtti_id_value(cpu->rtti, desc->methods[idx].signature_type_id);
    }
    kqvm_native_write_stack(cpu, d0 + d1, kqvm_val_i64(KQVM_TYPE_UINT64, (int64_t)result));
    return 1;
}

static int kqvm_native_rtti_method_is_static(kqvm_cpu_t* cpu) {
    size_t d0, d1;
    kqvm_val_t type_id_v = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_val_t index_v = kqvm_native_read_stack(cpu, d0, &d1);
    const kqvm_type_desc_t* desc = kqvm_rtti_get_true(cpu->rtti, kqvm_rtti_value_id(cpu->rtti, type_id_v.as.u64));
    uint32_t idx = (uint32_t)index_v.as.i64;
    int result = desc != NULL && desc->kind == KQVM_TDK_CLASS && idx < desc->method_count &&
                 (desc->methods[idx].modifiers & KQVM_MODIFIER_STATIC) != 0;
    kqvm_native_write_stack(cpu, d0 + d1, kqvm_val_bool(result));
    return 1;
}

static int kqvm_native_rtti_method_is_virtual(kqvm_cpu_t* cpu) {
    size_t d0, d1;
    kqvm_val_t type_id_v = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_val_t index_v = kqvm_native_read_stack(cpu, d0, &d1);
    const kqvm_type_desc_t* desc = kqvm_rtti_get_true(cpu->rtti, kqvm_rtti_value_id(cpu->rtti, type_id_v.as.u64));
    uint32_t idx = (uint32_t)index_v.as.i64;
    int result = desc != NULL && desc->kind == KQVM_TDK_CLASS && idx < desc->method_count &&
                 (desc->methods[idx].modifiers & KQVM_MODIFIER_VIRTUAL) != 0;
    kqvm_native_write_stack(cpu, d0 + d1, kqvm_val_bool(result));
    return 1;
}

/* Whether the method entry `index` of `type_id` is a signal (the modifier `signal`). */
static int kqvm_native_rtti_method_is_signal(kqvm_cpu_t* cpu) {
    size_t d0, d1;
    kqvm_val_t type_id_v = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_val_t index_v = kqvm_native_read_stack(cpu, d0, &d1);
    const kqvm_type_desc_t* desc = kqvm_rtti_get_true(cpu->rtti, kqvm_rtti_value_id(cpu->rtti, type_id_v.as.u64));
    uint32_t idx = (uint32_t)index_v.as.i64;
    int result = desc != NULL && desc->kind == KQVM_TDK_CLASS && idx < desc->method_count &&
                 (desc->methods[idx].modifiers & KQVM_MODIFIER_SIGNAL) != 0;
    kqvm_native_write_stack(cpu, d0 + d1, kqvm_val_bool(result));
    return 1;
}

/* The signals the method entry `index` of the class `type_id` receives (`handles`), at most
 * `cap`: through the VM's receivers tables; 0 for a signal, a static method, or no VM. */
static uint32_t kqvm_native_rtti_handled(kqvm_cpu_t* cpu, uint64_t type_id, int64_t index, kqvm_type_id_t* types,
                                        uint32_t* ranks, uint32_t cap) {
    const kqvm_type_desc_t* desc = kqvm_rtti_get_true(cpu->rtti, kqvm_rtti_value_id(cpu->rtti, type_id));
    if (desc == NULL || desc->kind != KQVM_TDK_CLASS || index < 0 || (uint64_t)index >= desc->method_count ||
        kqvm_vm_handled_hook == NULL || cpu->vm == NULL) {
        return 0;
    }
    const char* name = kqvm_rtti_string(cpu->rtti, desc->methods[index].name_idx);
    if (name == NULL) return 0;
    return kqvm_vm_handled_hook(cpu, kqvm_rtti_true_type_id(cpu->rtti, kqvm_rtti_value_id(cpu->rtti, type_id)), name, types, ranks, cap);
}

static int kqvm_native_rtti_method_handled_count(kqvm_cpu_t* cpu) {
    size_t d0, d1;
    kqvm_val_t type_id_v = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_val_t index_v = kqvm_native_read_stack(cpu, d0, &d1);
    kqvm_type_id_t types[64];
    uint32_t ranks[64];
    uint32_t n = kqvm_native_rtti_handled(cpu, type_id_v.as.u64, index_v.as.i64, types, ranks, 64);
    kqvm_native_write_stack(cpu, d0 + d1, kqvm_val_i64(KQVM_TYPE_INT32, (int64_t)n));
    return 1;
}

/* The signal `k` the method receives: the type that declares it in the high 32 bits, its rank
 * in the low ones; KQVM_RTTI_NOT_FOUND past the last. */
static int kqvm_native_rtti_method_handled(kqvm_cpu_t* cpu) {
    size_t d0, d1, d2;
    kqvm_val_t type_id_v = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_val_t index_v = kqvm_native_read_stack(cpu, d0, &d1);
    kqvm_val_t k_v = kqvm_native_read_stack(cpu, d0 + d1, &d2);
    kqvm_type_id_t types[64];
    uint32_t ranks[64];
    uint32_t n = kqvm_native_rtti_handled(cpu, type_id_v.as.u64, index_v.as.i64, types, ranks, 64);
    uint64_t result = KQVM_RTTI_NOT_FOUND;
    if (k_v.as.i64 >= 0 && (uint64_t)k_v.as.i64 < n) {
        result = ((uint64_t)types[k_v.as.i64] << 32) | (uint64_t)ranks[k_v.as.i64];
    }
    kqvm_native_write_stack(cpu, d0 + d1 + d2, kqvm_val_i64(KQVM_TYPE_UINT64, (int64_t)result));
    return 1;
}

static int kqvm_native_rtti_method_visibility(kqvm_cpu_t* cpu) {
    size_t d0, d1;
    kqvm_val_t type_id_v = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_val_t index_v = kqvm_native_read_stack(cpu, d0, &d1);
    const kqvm_type_desc_t* desc = kqvm_rtti_get_true(cpu->rtti, kqvm_rtti_value_id(cpu->rtti, type_id_v.as.u64));
    uint32_t idx = (uint32_t)index_v.as.i64;
    int vis = KQVM_RTTI_VIS_PUBLIC;
    if (desc != NULL && desc->kind == KQVM_TDK_CLASS && idx < desc->method_count) {
        vis = kqvm_rtti_visibility_from_modifiers(desc->methods[idx].modifiers);
    }
    kqvm_native_write_stack(cpu, d0 + d1, kqvm_val_i64(KQVM_TYPE_INT32, vis));
    return 1;
}

/* --- Containers (array) -------------------------------------------------- */

static int kqvm_native_rtti_has_element_type(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t type_id_v = kqvm_native_read_stack(cpu, 0, &d0);
    const kqvm_type_desc_t* desc = kqvm_rtti_get_true(cpu->rtti, kqvm_rtti_value_id(cpu->rtti, type_id_v.as.u64));
    int result = desc != NULL && (desc->kind == KQVM_TDK_ARRAY || desc->kind == KQVM_TDK_FUTURE);
    kqvm_native_write_stack(cpu, d0, kqvm_val_bool(result));
    return 1;
}

static int kqvm_native_rtti_element_type(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t type_id_v = kqvm_native_read_stack(cpu, 0, &d0);
    const kqvm_type_desc_t* desc = kqvm_rtti_get_true(cpu->rtti, kqvm_rtti_value_id(cpu->rtti, type_id_v.as.u64));
    uint64_t result = KQVM_RTTI_NOT_FOUND;
    if (desc != NULL && (desc->kind == KQVM_TDK_ARRAY || desc->kind == KQVM_TDK_FUTURE)) {
        result = kqvm_rtti_id_value(cpu->rtti, desc->element_type_id);
    }
    kqvm_native_write_stack(cpu, d0, kqvm_val_i64(KQVM_TYPE_UINT64, (int64_t)result));
    return 1;
}

/* --- Stack trace ----------------------------------------------------------- */

/* Current call stack, from this native's own caller outward: the
 * frame-register VM's frames (kqvm_vm_frames_hook); none on a CPU that runs
 * no code. */
static int kqvm_native_rtti_stack_trace(kqvm_cpu_t* cpu) {
    kqvm_call_frame_t frames[100];
    uint32_t count = (cpu->vm != NULL && kqvm_vm_frames_hook != NULL) ? kqvm_vm_frames_hook(cpu, frames, 100) : 0;

    kqvm_type_id_t entry_type_id = kqvm_rtti_find_type_by_name(cpu->rtti, "stack_trace_entry");
    kqvm_type_id_t array_type_id;
    if (entry_type_id == 0 || !kqvm_find_dynamic_array_type(cpu->rtti, entry_type_id, &array_type_id)) {
        /* root always provides these types -- fail soft with a null
         * reference rather than fault: a case that should not happen in
         * practice gets an answer, not a crash.
         */
        kqvm_native_write_stack(cpu, 0, kqvm_val_address(KQVM_TYPE_ADDRESS, 0));
        return 1;
    }
    kqvm_val_t array_val;
    if (!kqvm_cpu_build_stack_trace_array(cpu, frames, count, array_type_id, &array_val)) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    kqvm_native_write_stack(cpu, 0, array_val);
    return 1;
}

/* --- Fields/methods array construction ------------------------------------ */

static int kqvm_native_rtti_build_fields(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t type_id_v = kqvm_native_read_stack(cpu, 0, &d0);
    const kqvm_type_desc_t* desc = kqvm_rtti_get_true(cpu->rtti, kqvm_rtti_value_id(cpu->rtti, type_id_v.as.u64));
    uint32_t count = (desc != NULL && (desc->kind == KQVM_TDK_CLASS || desc->kind == KQVM_TDK_STRUCT))
                          ? desc->field_count
                          : 0;

    kqvm_type_id_t field_info_class_id = kqvm_rtti_find_type_by_name(cpu->rtti, "lang_rtti_FieldInfo");
    kqvm_type_id_t array_type_id;
    if (field_info_class_id == 0 || !kqvm_find_dynamic_array_type(cpu->rtti, field_info_class_id, &array_type_id)) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    kqvm_val_t array_val;
    if (!kqvm_array_create(cpu, array_type_id, count, count, 1, &array_val)) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    /* Zeroed and published BEFORE the loop, and the view re-loaded after each
     * allocation -- kqvm_rtti_native_new_member_info allocates an instance (and
     * its name string) per member, and the GC never scans the C stack. See
     * kqvm_native_rtti_stack_trace above for the full reasoning. */
    kqvm_array_view_t view;
    kqvm_array_load(cpu, array_val.as.u64, &view);
    if (count > 0) {
        memset(kqvm_mem_ptr(cpu->mem, view.elements_off), 0, (size_t)count * view.elem_size);
    }
    kqvm_native_write_stack(cpu, d0, array_val);

    for (uint32_t i = 0; i < count; i++) {
        kqvm_type_id_t info_class_id;
        uint64_t info_addr =
            kqvm_rtti_native_new_member_info(cpu, "lang_rtti_FieldInfo", type_id_v.as.u64, (int32_t)i, &info_class_id);
        if (info_addr == 0) { /* heap exhausted: info_class_id is not set */
            cpu->fault_opcode = KQVM_OP_CALLN;
            cpu->status = KQVM_STATUS_FAULTED;
            return 0;
        }
        kqvm_array_load(cpu, array_val.as.u64, &view);
        uint64_t elem_addr = view.elements_off + (uint64_t)i * view.elem_size;
        kqvm_val_encode(kqvm_val_address(info_class_id, info_addr), kqvm_mem_ptr(cpu->mem, elem_addr));
    }
    return 1;
}

static int kqvm_native_rtti_build_methods(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t type_id_v = kqvm_native_read_stack(cpu, 0, &d0);
    const kqvm_type_desc_t* desc = kqvm_rtti_get_true(cpu->rtti, kqvm_rtti_value_id(cpu->rtti, type_id_v.as.u64));
    uint32_t count = (desc != NULL && desc->kind == KQVM_TDK_CLASS) ? desc->method_count : 0;

    kqvm_type_id_t method_info_class_id = kqvm_rtti_find_type_by_name(cpu->rtti, "lang_rtti_MethodInfo");
    kqvm_type_id_t array_type_id;
    if (method_info_class_id == 0 || !kqvm_find_dynamic_array_type(cpu->rtti, method_info_class_id, &array_type_id)) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    kqvm_val_t array_val;
    if (!kqvm_array_create(cpu, array_type_id, count, count, 1, &array_val)) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    /* Zeroed and published BEFORE the loop, and the view re-loaded after each
     * allocation -- kqvm_rtti_native_new_member_info allocates an instance (and
     * its name string) per member, and the GC never scans the C stack. See
     * kqvm_native_rtti_stack_trace above for the full reasoning. */
    kqvm_array_view_t view;
    kqvm_array_load(cpu, array_val.as.u64, &view);
    if (count > 0) {
        memset(kqvm_mem_ptr(cpu->mem, view.elements_off), 0, (size_t)count * view.elem_size);
    }
    kqvm_native_write_stack(cpu, d0, array_val);

    for (uint32_t i = 0; i < count; i++) {
        kqvm_type_id_t info_class_id;
        uint64_t info_addr =
            kqvm_rtti_native_new_member_info(cpu, "lang_rtti_MethodInfo", type_id_v.as.u64, (int32_t)i, &info_class_id);
        if (info_addr == 0) { /* heap exhausted: info_class_id is not set */
            cpu->fault_opcode = KQVM_OP_CALLN;
            cpu->status = KQVM_STATUS_FAULTED;
            return 0;
        }
        kqvm_array_load(cpu, array_val.as.u64, &view);
        uint64_t elem_addr = view.elements_off + (uint64_t)i * view.elem_size;
        kqvm_val_encode(kqvm_val_address(info_class_id, info_addr), kqvm_mem_ptr(cpu->mem, elem_addr));
    }
    return 1;
}

/* --- Alignment --------------------------------------------------------------
 * Unlike every other native above, this does NOT just expose existing RTTI
 * metadata -- this VM tracks no per-type alignment at all, only size. A
 * size-based natural-alignment heuristic instead (the alignment a C
 * compiler gives a scalar of that size): the largest power-of-two word width
 * the size can support, capped at 8.
 */
static int kqvm_native_rtti_align_of(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t type_id_v = kqvm_native_read_stack(cpu, 0, &d0);
    uint64_t size = (uint64_t)kqvm_rtti_type_size(cpu->rtti, kqvm_rtti_value_id(cpu->rtti, type_id_v.as.u64));
    uint64_t align;
    if (size >= 8) {
        align = 8;
    } else if (size >= 4) {
        align = 4;
    } else if (size >= 2) {
        align = 2;
    } else {
        align = 1;
    }
    kqvm_native_write_stack(cpu, d0, kqvm_val_i64(KQVM_TYPE_UINT64, (int64_t)align));
    return 1;
}

int kqvm_native_dispatch_rtti(kqvm_cpu_t* cpu, uint32_t native_id) {
    switch (native_id) {
        case KQVM_NATIVE_ID_RTTI_TYPE_OF: return kqvm_native_rtti_type_of(cpu);
        case KQVM_NATIVE_ID_RTTI_TYPE_BY_NAME: return kqvm_native_rtti_type_by_name(cpu);
        case KQVM_NATIVE_ID_RTTI_NAME: return kqvm_native_rtti_name(cpu);
        case KQVM_NATIVE_ID_RTTI_KIND: return kqvm_native_rtti_kind(cpu);
        case KQVM_NATIVE_ID_RTTI_SIZE: return kqvm_native_rtti_size(cpu);
        case KQVM_NATIVE_ID_RTTI_HAS_PARENT: return kqvm_native_rtti_has_parent(cpu);
        case KQVM_NATIVE_ID_RTTI_PARENT: return kqvm_native_rtti_parent(cpu);
        case KQVM_NATIVE_ID_RTTI_IS_DERIVED_FROM: return kqvm_native_rtti_is_derived_from(cpu);
        case KQVM_NATIVE_ID_RTTI_FIELD_COUNT: return kqvm_native_rtti_field_count(cpu);
        case KQVM_NATIVE_ID_RTTI_FIELD_NAME: return kqvm_native_rtti_field_name(cpu);
        case KQVM_NATIVE_ID_RTTI_FIELD_TYPE_ID: return kqvm_native_rtti_field_type_id(cpu);
        case KQVM_NATIVE_ID_RTTI_FIELD_OFFSET: return kqvm_native_rtti_field_offset(cpu);
        case KQVM_NATIVE_ID_RTTI_FIELD_VISIBILITY: return kqvm_native_rtti_field_visibility(cpu);
        case KQVM_NATIVE_ID_RTTI_METHOD_COUNT: return kqvm_native_rtti_method_count(cpu);
        case KQVM_NATIVE_ID_RTTI_METHOD_NAME: return kqvm_native_rtti_method_name(cpu);
        case KQVM_NATIVE_ID_RTTI_METHOD_SIGNATURE: return kqvm_native_rtti_method_signature(cpu);
        case KQVM_NATIVE_ID_RTTI_METHOD_IS_STATIC: return kqvm_native_rtti_method_is_static(cpu);
        case KQVM_NATIVE_ID_RTTI_METHOD_IS_VIRTUAL: return kqvm_native_rtti_method_is_virtual(cpu);
        case KQVM_NATIVE_ID_RTTI_METHOD_VISIBILITY: return kqvm_native_rtti_method_visibility(cpu);
        case KQVM_NATIVE_ID_RTTI_HAS_ELEMENT_TYPE: return kqvm_native_rtti_has_element_type(cpu);
        case KQVM_NATIVE_ID_RTTI_ELEMENT_TYPE: return kqvm_native_rtti_element_type(cpu);
        case KQVM_NATIVE_ID_RTTI_STACK_TRACE: return kqvm_native_rtti_stack_trace(cpu);
        case KQVM_NATIVE_ID_RTTI_BUILD_FIELDS: return kqvm_native_rtti_build_fields(cpu);
        case KQVM_NATIVE_ID_RTTI_BUILD_METHODS: return kqvm_native_rtti_build_methods(cpu);
        case KQVM_NATIVE_ID_RTTI_ALIGN_OF: return kqvm_native_rtti_align_of(cpu);
        case KQVM_NATIVE_ID_RTTI_METHOD_IS_SIGNAL: return kqvm_native_rtti_method_is_signal(cpu);
        case KQVM_NATIVE_ID_RTTI_METHOD_HANDLED_COUNT: return kqvm_native_rtti_method_handled_count(cpu);
        case KQVM_NATIVE_ID_RTTI_METHOD_HANDLED: return kqvm_native_rtti_method_handled(cpu);
        default:
            cpu->fault_opcode = KQVM_OP_CALLN;
            cpu->status = KQVM_STATUS_FAULTED;
            return 0;
    }
}
#endif /* KQVM_ENABLE_RTTI */
