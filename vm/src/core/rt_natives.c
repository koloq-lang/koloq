/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* Native calls (CALN_IMM): the stack ABI, the root library's natives, the language's equality, and the dispatch.
 * Part of the runtime (runtime.c and the rt_*.c beside it); what the parts share is in
 * runtime_internal.h. */
#include "kqvm/determinism.h"
#include "kqvm/native_mask.h"
#include "kqvm/cpu.h"
#include "kqvm/profile.h"

#include <math.h>
#include <stdarg.h>
#include <stdint.h> /* INT64_MIN, for kqvm_int_binop's own DIV/MOD guard */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "kqvm/actor.h"
#include "kqvm/call_context.h"
#include "kqvm/compact.h"
#include "kqvm/debug.h"
#include "kqvm/dynlib.h"
#include "kqvm/native.h"
#include "kqvm/actor_glue.h"
#include "kqvm/opcode.h"
#include "kqvm/pal.h"
#include "kqvm/remote.h"
#include "kqvm/vm.h"
#include "runtime_internal.h"

/* ---- CALN_IMM: native-function-call dispatch -------------------------------
 * The native catalog is split by module, each gated behind its own
 * `KQVM_ENABLE_<MODULE>` compile-time flag (kqvm_config.h) -- the dispatcher
 * below (`kqvm_native_call`) stays a plain `switch`, not a runtime registry
 * table: every module is either compiled in or compiled OUT entirely (dead-
 * code-eliminated) via that flag, so there is no dynamic
 * registration/lookup step to build. A native's id is fixed by the .kqx
 * format, which every VM shares: no VM may renumber them. Each module is
 * checked against its `.kq` standard-library source and its conformance
 * programs (`tests/lang/modules/<module>/`) rather than hand-authored KQA
 * fixtures.
 *
 * The `actor` ids (4) are handled here, in the core: the actor/future
 * mechanism depends on them.
 */
/* KQVM_NATIVE_ID_ACTOR_AWAIT_ALL/_ANY: defined above kqvm_actor_resume_message,
 * which needs them first. */
/* Sits in the SAME numeric id band as its actor-await siblings above/
 * below (0x0500-0x05FF, "actor/future/root core-runtime functions")
 * but is unrelated to them: backs `m[key]` map indexing (compiler-
 * inserted, no #native in any .kq file -- see kqvm_native_root_map_
 * require's own doc comment below). Found genuinely missing (not
 * merely deferred) via a real conformance program, root/basics.kq --
 * never hardcoded into kqvm_native_call's own switch alongside the four
 * actor-await ids, despite living in the same band.
 */
#define KQVM_NATIVE_ID_ROOT_MAP_REQUIRE 0x0503u
#define KQVM_NATIVE_ID_ROOT_EQUALS 0x0520u           /* (a: T, b: T) -> bool */
#define KQVM_NATIVE_ID_ROOT_ARRAY_INDEX_OF 0x0521u   /* (a: array<T>, v: ptr) -> int32 */
#define KQVM_NATIVE_ID_ROOT_TYPE_CAST_FAILED 0x0522u /* () -- throws TypeCastException */
#define KQVM_NATIVE_ID_ROOT_STRING_BOUND_FAILED 0x0523u /* () -- throws OutOfBoundException */
#define KQVM_NATIVE_ID_ROOT_EXCEPTION_TO_STRING 0x0524u /* (e: Exception) -> string */
#define KQVM_NATIVE_ID_ROOT_ENUM_CAST_FAILED 0x0525u /* (name: string, value: int32) -- throws TypeCastException */
#define KQVM_NATIVE_ID_ROOT_ARRAY_EXTEND 0x0526u     /* (a: array<T>, b: array<T>) -> bool */
#define KQVM_NATIVE_ID_ROOT_NATIVE_OWN 0x0527u      /* (owner: object, kind: int32, handle: int64) -> void, gc.h */
#define KQVM_NATIVE_ID_ROOT_ARRAY_RESIZE 0x052Bu     /* (a: array<T>, size: int32) -> bool */
#define KQVM_NATIVE_ID_ROOT_TEXT_QUOTE 0x052Cu       /* (s: string) -> string */
/* The masks of limited actors (native_mask.h). */
#define KQVM_NATIVE_ID_ACTOR_MASK_NEW 0x0528u        /* (classes: int32, refused: array<int32>, allowed: array<int32>) -> int64 */
#define KQVM_NATIVE_ID_ACTOR_MASK_NEXT_SPAWN 0x0529u /* (mask: int64) -> bool */
#define KQVM_NATIVE_ID_ACTOR_MASK_CLASSES 0x052Au    /* () -> int32 */
/* `self.stop()` and `self.scheduleTimer(name, intervalMs, initialDelay)`:
 * built-in operations of an actor that have no opcode of their own. */
#define KQVM_NATIVE_ID_ACTOR_STOP 0x0506u
#define KQVM_NATIVE_ID_ACTOR_SCHEDULE_TIMER_DELAYED 0x0507u
#define KQVM_NATIVE_ID_ACTOR_WATCH 0x0508u
#define KQVM_NATIVE_ID_ACTOR_UNWATCH 0x0509u
#define KQVM_NATIVE_ID_ACTOR_FIND 0x050Au
#define KQVM_NATIVE_ID_ACTOR_SCHEDULE_AT 0x050Bu
#define KQVM_NATIVE_ID_ACTOR_REPLY_TO 0x050Cu
#define KQVM_NATIVE_ID_ACTOR_CONTEXT_GET 0x050Du        /* (key: string) -> string */
#define KQVM_NATIVE_ID_ACTOR_CONTEXT_SET 0x050Eu        /* (key: string, value: string) -> bool */
#define KQVM_NATIVE_ID_ACTOR_CONTEXT_CANCELLED 0x050Fu  /* () -> bool */
#define KQVM_NATIVE_ID_ACTOR_FUTURE_CANCEL 0x052Du      /* (f: future<T>) -> bool */
#define KQVM_NATIVE_ID_ARRIVAL_HOLD 0x052Eu      /* (a: Actor) -> bool */
#define KQVM_NATIVE_ID_ARRIVAL_RELEASE 0x052Fu   /* (a: Actor) -> int32 */
#define KQVM_NATIVE_ID_ARRIVAL_REFUSE 0x0530u    /* (sender: Actor, target: Actor, until_ms: int64) -> bool */
#define KQVM_NATIVE_ID_ARRIVAL_ALLOW 0x0531u     /* (sender: Actor, target: Actor) -> bool */
#define KQVM_NATIVE_ID_PROFILE_RESUME 0x0532u    /* () : nvmprof counts again */
#define KQVM_NATIVE_ID_PROFILE_PAUSE 0x0533u     /* () : nvmprof stops counting */
#define KQVM_NATIVE_ID_ACTOR_CONTEXT_REMAINING_MS 0x0534u   /* () -> int64 */
#define KQVM_NATIVE_ID_ACTOR_MESSAGE_ID 0x0535u       /* () -> string */
#define KQVM_NATIVE_ID_ACTOR_TRACE_ID 0x0536u         /* () -> string */
#define KQVM_NATIVE_ID_ACTOR_MESSAGE_CALLER 0x0537u   /* () -> string */
#define KQVM_NATIVE_ID_ACTOR_TRACE_BEGIN 0x0538u      /* (traceparent: string, tracestate: string) -> bool */
#define KQVM_NATIVE_ID_ACTOR_EXPIRED 0x0539u          /* (a: Actor) -> int64 */

/* `math`/`io`/`random`/`convert` own id #defines and handler
 * bodies live in dedicated files under src/native/ (math_natives.c,
 * io_natives.c, random_natives.c, convert_natives.c), each exposing one
 * kqvm_native_dispatch_<module> entry point (declared in native.h) that
 * kqvm_native_call's own `default` case below delegates to via a cheap
 * id-range check -- see native.h's own doc comment for why.
 */

/* Reads a caller-pushed argument at [SP + sp_delta] -- 2-byte type tag then
 * a value of that type's own primitive width, 4-byte aligned (the STACK
 * SLOT format PUSH_IMM/POP_REG use, kqvm_slot_decode/kqvm_primitive_slot_
 * size) -- without mutating SP. A native
 * never pops its own arguments, whichever caller invoked it (RESV'd a reply
 * slot, then pushed its arguments, vm/dev 15.7's own established convention)
 * is responsible for its own stack cleanup afterward. `*out_slot_size` is
 * the ALIGNED width just read -- add it to `sp_delta` to reach the NEXT
 * argument, or (with one argument) the reply slot a RESV left right after it.
 */
kqvm_val_t kqvm_native_read_stack(kqvm_cpu_t* cpu, size_t sp_delta, size_t* out_slot_size) {
    size_t addr = (size_t)cpu->r[KQVM_REG_SP].as.u64 + sp_delta;
    /* A value-composite (STRUCT/TUPLE/VARIANT) argument is stored INLINE
     * at its own TRUE size here (kqvm_cpu_stack_push_composite_aware), not
     * the generic 8-byte-reference width kqvm_primitive_slot_size defaults
     * any user type id to: peek the tag first and, for a composite, hand
     * the native the ADDRESS of its bytes in the slot itself (no
     * heap copy). The slot outlives the native call, the stack never
     * moves, and the collector updates the references inside it as a root;
     * the reply slot is a different slot. A native reads those bytes, it
     * never keeps the address (serialize_encode, ffi_marshal_struct).
     */
    kqvm_type_id_t tag = kqvm_slot_tag(cpu->mem->buf + addr);
    if (kqvm_rtti_is_value_composite(cpu->rtti, tag)) {
        size_t width = (size_t)kqvm_rtti_type_size(cpu->rtti, tag);
        *out_slot_size = KQVM_SLOT_SIZE(width);
        return kqvm_val_address(tag, (uint64_t)(addr + KQVM_SLOT_TAG_BYTES));
    }
    kqvm_val_t v = kqvm_slot_decode(cpu->mem->buf + addr);
    *out_slot_size = kqvm_primitive_slot_size(v.tag);
    return v;
}

/* Overwrites the reply slot at [SP + sp_delta] with a native's own result --
 * the slot the caller RESV'd before pushing. Symmetric composite-aware handling to
 * kqvm_native_read_stack above: a native returning a value-composite BY
 * VALUE (e.g. `serialize_decode<struct Simple>`) hands this a BOXED
 * result ({tag, heap-copy address}, matching every other composite-
 * producing path); the reply slot itself (now correctly inline-sized by
 * RESV_IMM, same fix) needs the composite's own TRUE bytes written into
 * it, not the 8-byte pointer kqvm_slot_encode's own RTTI-free default
 * would write.
 */
void kqvm_native_write_stack(kqvm_cpu_t* cpu, size_t sp_delta, kqvm_val_t v) {
    size_t addr = (size_t)cpu->r[KQVM_REG_SP].as.u64 + sp_delta;
    if (kqvm_rtti_is_value_composite(cpu->rtti, v.tag)) {
        size_t width = (size_t)kqvm_rtti_type_size(cpu->rtti, v.tag);
        size_t slot_size = KQVM_SLOT_SIZE(width);
        memset(cpu->mem->buf + addr, 0, slot_size);
        kqvm_slot_put_tag(cpu->mem->buf + addr, v.tag);
        if (width > 0) {
            kqvm_mem_global_lock(cpu->mem, v.as.u64);
            memcpy(cpu->mem->buf + addr + KQVM_SLOT_TAG_BYTES, kqvm_mem_ptr(cpu->mem, v.as.u64), width);
            kqvm_mem_global_unlock(cpu->mem, v.as.u64);
        }
        return;
    }
    kqvm_slot_encode(cpu->mem->buf + addr, v);
}

/* Finds a DYNAMIC array<T> type already registered in `rtti` whose element
 * type is `elem_type_id`. It never synthesizes an array<T> type the
 * calling program did not declare: RTTI is not mutated at run time, and
 * none is needed:
 * every REAL caller of actor.awaitAll<T>() must already carry a concrete
 * array<T> in its own RTTI (kqc needs one to typecheck the call site in
 * the first place), so a missing one is treated as a genuine "shouldn't
 * happen" fault instead of mutating RTTI at runtime.
 *
 * The caller may be the code of a library loaded while running, whose
 * array<T> is not the program's: the types a `.kqd` brings are past `used`
 * (which bounds the program's own), up to `committed`. They are searched too,
 * the program's first; an unloaded library's (retired) are not.
 */
int kqvm_find_dynamic_array_type(const kqvm_rtti_table_t* rtti, kqvm_type_id_t elem_type_id,
                                 kqvm_type_id_t* out_type_id) {
    size_t committed = KQVM_RTTI_COMMITTED(rtti);
    for (size_t i = 0; i < committed; i++) {
        const kqvm_type_desc_t* d = &rtti->entries[i];
        if (d->kind == KQVM_TDK_ARRAY && d->fixed_size == 0 && d->element_type_id == elem_type_id &&
            !d->retired) {
            *out_type_id = (kqvm_type_id_t)(KQVM_USER_TYPE_ID_START + i);
            return 1;
        }
    }
    return 0;
}

/* Raises a real, catchable exception of the class registered under
 * `mangled_name` from ANY native/opcode-handler C code (an actor
 * timeout, a missing map key, an array or string index out of bounds):
 * allocate an instance sized by its own RTTI, explicitly zero the WHOLE
 * payload (kqvm_heap_alloc hands back RAW, possibly-reused bytes -- see
 * ALLOC_STRING_REG_IMM's own doc comment above for why an explicit
 * zero is required here, not optional) rather than zeroing one field
 * by name -- the RTTI has no per-field name tracking to resolve
 * a field by (kqvm_field_desc_t only carries a type_id, see rtti.h),
 * and a whole-payload zero is a strict superset of what a real `@init`
 * body would do for any single field. Deliberately does NOT set an
 * exception message (same reason): no field-name-based write path
 * exists to do so -- catchability
 * (`catch (e: SomeException)`) is what every real caller of this
 * mechanism actually depends on, not the message text (confirmed for
 * `ActorException` by 122_actor_await_timeout.kq, and for
 * `KeyNotFoundException`/`OutOfBoundException` by root's own
 * errors.kq, none of which ever inspect `.message()`). Installs the
 * vtable pointer (kqvm_cpu_get_or_build_vtable) the same way
 * CLASS_INIT_REG_IMM does, then reuses THROW_REG's own
 * `kqvm_raise_or_propagate` unwind/catch search. Returns 0 (cpu->fault_
 * opcode/status set to `opcode`) if `mangled_name` isn't registered at
 * all, or no handler exists anywhere in the frame chain -- 1 otherwise
 * (a handler was found and `cpu->pc` now points at it).
 *
 * Shared by every call site that throws a standard exception by name:
 * `kqvm_native_throw_actor_exception` (`koloq_actor_exception`),
 * `kqvm_native_root_map_require` (`koloq_key_not_found_exception`, just
 * below), and an array read's bounds check
 * (`koloq_index_out_of_bounds_exception`, which a program may `catch (e:
 * OutOfBoundException)`).
 */
int kqvm_cpu_throw_standard_exception_by_name(kqvm_cpu_t* cpu, uint8_t opcode, const char* mangled_name) {
    return kqvm_cpu_throw_exception_with_message(cpu, opcode, mangled_name, NULL, 0);
}

/* A new exception of class `mangled_name` on `cpu`'s heap, its message set (`message` may be
 * NULL): its address, or 0 when the class is unknown or the heap is exhausted. */
uint64_t kqvm_cpu_new_exception(kqvm_cpu_t* cpu, const char* mangled_name, const char* message, size_t len) {
    kqvm_type_id_t exc_type_id = kqvm_rtti_find_type_by_name(cpu->rtti, mangled_name);
    uint32_t size = (exc_type_id != 0) ? kqvm_rtti_type_size(cpu->rtti, exc_type_id) : 0;
    if (size == 0) {
        return 0;
    }
    uint64_t vtable_addr = kqvm_cpu_get_or_build_vtable(cpu, exc_type_id); /* before the instance: see kqvm_cpu_new_class_instance */
    size_t addr = kqvm_cpu_heap_alloc(cpu, exc_type_id, size);
    if (addr == 0) {
        return 0;
    }
    memset(cpu->mem->buf + addr, 0, size);
    kqvm_mem_global_lock(cpu->mem, addr);
    kqvm_val_encode(kqvm_val_address(KQVM_TYPE_ADDRESS, vtable_addr), kqvm_mem_ptr(cpu->mem, addr));
    kqvm_cpu_write_hidden_words(cpu->rtti, cpu->mem, (uint64_t)addr, exc_type_id);
    kqvm_mem_global_unlock(cpu->mem, addr);

    /* The message: a second allocation, so the exception goes on the native
     * root stack first and is read back from it after -- a collection the
     * string's allocation runs may sweep or move it otherwise. */
    int64_t message_off = -1;
    if (message != NULL && len > 0 && kqvm_rtti_field_offset_by_name(cpu->rtti, exc_type_id, "message", &message_off)) {
        int slot = kqvm_cpu_root_push(cpu, (uint64_t)addr);
        uint64_t str = (slot >= 0) ? kqvm_cpu_alloc_string_result(cpu, message, len) : 0;
        if (slot >= 0) {
            addr = (size_t)kqvm_cpu_root_get(cpu, slot);
            kqvm_cpu_root_pop(cpu, 1);
        }
        if (str != 0) {
            kqvm_mem_global_lock(cpu->mem, addr);
            memcpy(kqvm_mem_ptr(cpu->mem, (uint64_t)addr + (uint64_t)message_off), &str, sizeof(str));
            kqvm_mem_global_unlock(cpu->mem, addr);
        }
    }
    return (uint64_t)addr;
}

int kqvm_cpu_throw_exception_with_message(kqvm_cpu_t* cpu, uint8_t opcode, const char* mangled_name,
                                         const char* message, size_t len) {
    uint64_t addr = kqvm_cpu_new_exception(cpu, mangled_name, message, len);
    if (addr == 0 || !kqvm_raise_or_propagate(cpu, addr)) {
        cpu->fault_opcode = opcode;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    return 1;
}

/* The subclass of ActorException named `mangled_name`, or ActorException itself for a program
 * linked with a base library that has no such subclass yet: a `catch (e : ActorException)`
 * takes either. */
const char* kqvm_actor_exception_kind(kqvm_cpu_t* cpu, const char* mangled_name) {
    return kqvm_rtti_find_type_by_name(cpu->rtti, mangled_name) != 0 ? mangled_name : "koloq_actor_exception";
}

/* all_responses/first_response(futures, timeoutMs) past their deadline: throws
 * root.ActorTimeoutException with `message`. */
int kqvm_native_throw_await_timeout(kqvm_cpu_t* cpu, const char* message) {
    return kqvm_cpu_throw_exception_with_message(cpu, KQVM_OP_CALLN,
                                                kqvm_actor_exception_kind(cpu, "koloq_actor_timeout_exception"),
                                                message, strlen(message));
}

/* root_map_require(value: ptr) -> ptr -- backs `m[key]` map indexing
 * (compiler-inserted, no #native in any .kq file: the compiler
 * emits the call itself): passes `value` through unchanged,
 * or throws a real, catchable `root.KeyNotFoundException` if it's
 * null (address 0 -- the key was absent from the map). Exception
 * class: `koloq_key_not_found_exception` -- root's own `#extern(
 * type="KeyNotFoundException", key="koloq_key_not_found_exception")`,
 * exception.kq.
 */
static int kqvm_native_root_map_require(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t value = kqvm_native_read_stack(cpu, 0, &d0);
    if (value.as.u64 != 0) {
        /* Passed through with the tag it was pushed with (a class
         * stays a class), `address` only when it came as one. */
        kqvm_type_id_t keep = (value.tag == KQVM_TYPE_STRING ||
                              (value.tag >= KQVM_USER_TYPE_ID_START && kqvm_rtti_is_reference_field(cpu->rtti, value.tag)))
                                 ? value.tag : KQVM_TYPE_ADDRESS;
        kqvm_native_write_stack(cpu, d0, kqvm_val_address(keep, value.as.u64));
        return 1;
    }
    return kqvm_throw_msg(cpu, KQVM_OP_CALLN, "koloq_key_not_found_exception", "key not found");
}

/* root_type_cast_failed() -- `cast<T>(v)` of a variant that holds another
 * member: throws a catchable
 * `root.TypeCastException`. Compiler-inserted, never returns. */
static int kqvm_native_root_type_cast_failed(kqvm_cpu_t* cpu) {
    return kqvm_throw_msg(cpu, KQVM_OP_CALLN, "koloq_type_cast_exception",
                         "the variant does not hold the type it is cast to");
}

/* root_enum_cast_failed(name, value) -- `cast<E>(n)` of an integer that is the
 * value of no member of E: throws a catchable
 * `root.TypeCastException` naming the value and the enum. Compiler-inserted,
 * never returns. The value is on top, the enum's name under it. */
static int kqvm_native_root_enum_cast_failed(kqvm_cpu_t* cpu) {
    size_t d0, d1;
    kqvm_val_t value = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_val_t name = kqvm_native_read_stack(cpu, d0, &d1);
    uint32_t len = 0;
    const uint8_t* bytes = name.as.u64 != 0 ? kqvm_string_bytes(cpu->mem, name.as.u64, &len) : NULL;
    return kqvm_throw_msg(cpu, KQVM_OP_CALLN, "koloq_type_cast_exception", "%lld is not a value of enum %.*s",
                         (long long)(int32_t)value.as.u64, (int)len, bytes != NULL ? (const char*)bytes : "");
}

/* root_string_bound_failed() -- a value longer than the N of the `string<N>`
 * it is given to: throws a catchable
 * `root.OutOfBoundException`. Compiler-inserted, never returns. */
static int kqvm_native_root_string_bound_failed(kqvm_cpu_t* cpu) {
    return kqvm_throw_msg(cpu, KQVM_OP_CALLN, "koloq_index_out_of_bounds_exception",
                         "the string is longer than its string<N> allows");
}

/* ---- Language equality -------------------------------------------------------
 * `==` on two strings, two arrays, two structs or two tuples is a construction
 * of the language, not of the `eq` instruction (guide KQA 11.4): kqc lowers it
 * to str_cmp for strings and to these natives for the rest. They keep the
 * language's semantics -- text for strings, element by element
 * for arrays, field by field for records -- in the runtime library, where
 * they belong, and read their operands where they lie: a record on the stack
 * at its real width, an array element in its buffer, never a heap box. */

/* Two values of type `type_id` stored raw at `pa` and `pb` (array elements, a
 * value behind a pointer): records field by field, a variant by its tag and
 * payload, the rest decoded and compared as the
 * language compares them (kqvm_compare_eq). */
static int kqvm_lang_equal_raw(kqvm_cpu_t* cpu, kqvm_type_id_t type_id, uint64_t pa, uint64_t pb) {
    if (type_id >= KQVM_USER_TYPE_ID_START && kqvm_rtti_is_value_composite(cpu->rtti, type_id)) {
        const kqvm_type_desc_t* d = kqvm_rtti_get_true(cpu->rtti, type_id);
        if (kqvm_desc_is_value_record(d)) {
            return kqvm_composites_structurally_equal(cpu, d, d, pa, pb, 0);
        }
        if (kqvm_desc_is_variant(d)) {
            return kqvm_variants_structurally_equal(cpu, type_id, type_id, pa, pb, 0);
        }
        size_t w = (size_t)kqvm_rtti_type_size(cpu->rtti, type_id);
        return w == 0 || memcmp(kqvm_mem_ptr(cpu->mem, pa), kqvm_mem_ptr(cpu->mem, pb), w) == 0;
    }
    kqvm_val_t a = kqvm_val_decode_scalar_aware(cpu, type_id, pa);
    kqvm_val_t b = kqvm_val_decode_scalar_aware(cpu, type_id, pb);
    return kqvm_lang_equal(cpu, a, b);
}

/* root_equals(a: T, b: T) -> bool: the two operands by value on the stack,
 * each typed by its own slot tag -- a record at its real width, an array or a
 * string as its handle. */
static int kqvm_native_root_equals(kqvm_cpu_t* cpu) {
    size_t sa = (size_t)cpu->r[KQVM_REG_SP].as.u64;
    kqvm_type_id_t ta = kqvm_slot_tag(cpu->mem->buf + sa);
    size_t da = kqvm_cpu_slot_size(cpu, (kqvm_type_id_t)ta);
    size_t sb = sa + da;
    kqvm_type_id_t tb = kqvm_slot_tag(cpu->mem->buf + sb);
    size_t db = kqvm_cpu_slot_size(cpu, (kqvm_type_id_t)tb);
    int eq;
    const kqvm_type_desc_t* ad = (ta >= KQVM_USER_TYPE_ID_START) ? kqvm_rtti_get_true(cpu->rtti, ta) : NULL;
    const kqvm_type_desc_t* bd = (tb >= KQVM_USER_TYPE_ID_START) ? kqvm_rtti_get_true(cpu->rtti, tb) : NULL;
    if (kqvm_desc_is_value_record(ad) && kqvm_desc_is_value_record(bd)) {
        eq = kqvm_composites_structurally_equal(cpu, ad, bd, (uint64_t)(sa + KQVM_SLOT_TAG_BYTES), (uint64_t)(sb + KQVM_SLOT_TAG_BYTES), 0);
    } else if (kqvm_desc_is_variant(ad) && kqvm_desc_is_variant(bd)) {
        eq = kqvm_variants_structurally_equal(cpu, ta, tb, (uint64_t)(sa + KQVM_SLOT_TAG_BYTES), (uint64_t)(sb + KQVM_SLOT_TAG_BYTES), 0);
    } else if (ta == tb && ta >= KQVM_USER_TYPE_ID_START && kqvm_rtti_is_value_composite(cpu->rtti, (kqvm_type_id_t)ta)) {
        size_t w = (size_t)kqvm_rtti_type_size(cpu->rtti, (kqvm_type_id_t)ta);
        eq = memcmp(cpu->mem->buf + sa + KQVM_SLOT_TAG_BYTES, cpu->mem->buf + sb + KQVM_SLOT_TAG_BYTES, w) == 0;
    } else {
        eq = kqvm_lang_equal(cpu, kqvm_slot_decode(cpu->mem->buf + sa), kqvm_slot_decode(cpu->mem->buf + sb));
    }
    kqvm_native_write_stack(cpu, da + db, kqvm_val_bool(eq));
    return 1;
}

/* root_array_index_of(a: array<T>, v: ptr) -> int32: the index of the first
 * element equal to the T stored at `v`, or -1; `contains` and `index_of` of
 * base/array.kqa, whose KQA loop compared every element with `eq`. */
/* `Exception.to_string()` (spec 9.1 rule 1): `"Type: message"`,
 * or the type alone when the message is empty -- the headline of an uncaught
 * exception's trace, with the type as the program names it. */
static int kqvm_native_root_exception_to_string(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t e = kqvm_native_read_stack(cpu, 0, &d0);
    if (e.as.u64 == 0) {
        return kqvm_throw_null(cpu, KQVM_OP_CALLN);
    }
    char text[1024];
    size_t len = kqvm_exception_headline(cpu, e.as.u64, text, sizeof(text));
    uint64_t addr = kqvm_cpu_alloc_string_result(cpu, text, len);
    kqvm_native_write_stack(cpu, d0, kqvm_val_address(KQVM_TYPE_STRING, addr));
    return 1;
}

/* root_text_quote(s) -> string: `s` between double quotes, written as a string literal writes it
 * (spec 1.4 rule 6): `\"`, `\\`, the named escapes, `\xNN` for any other control character --
 * how a string shows inside a struct, a tuple, an array or a map. */
static int kqvm_native_root_text_quote(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t sv = kqvm_native_read_stack(cpu, 0, &d0);
    if (sv.as.u64 == 0) {
        return kqvm_throw_null(cpu, KQVM_OP_CALLN);
    }
    uint32_t len = 0;
    const uint8_t* bytes = kqvm_string_bytes(cpu->mem, sv.as.u64, &len);
    if (bytes == NULL) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    char* out = malloc((size_t)len * 4u + 3u);   /* the source copied first: the result's allocation may move it */
    if (out == NULL) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    size_t n = 0;
    out[n++] = '"';
    for (uint32_t i = 0; i < len; i++) {
        uint8_t c = bytes[i];
        const char* named = NULL;
        switch (c) {
            case '"': named = "\\\""; break;
            case '\\': named = "\\\\"; break;
            case '\n': named = "\\n"; break;
            case '\r': named = "\\r"; break;
            case '\t': named = "\\t"; break;
            case 0: named = "\\0"; break;
            case 7: named = "\\a"; break;
            case 8: named = "\\b"; break;
            case 27: named = "\\e"; break;
            case 12: named = "\\f"; break;
            case 11: named = "\\v"; break;
            default: break;
        }
        if (named != NULL) {
            out[n++] = named[0];
            out[n++] = named[1];
        } else if (c < 0x20 || c == 0x7f) {
            static const char hex[] = "0123456789abcdef";
            out[n++] = '\\';
            out[n++] = 'x';
            out[n++] = hex[c >> 4];
            out[n++] = hex[c & 15];
        } else {
            out[n++] = (char)c;
        }
    }
    out[n++] = '"';
    uint64_t addr = kqvm_cpu_alloc_string_result(cpu, out, n);
    free(out);
    if (addr == 0) {
        return 0;
    }
    kqvm_native_write_stack(cpu, d0, kqvm_val_address(KQVM_TYPE_STRING, addr));
    return 1;
}

/* root_array_extend(a, b) -> bool: the elements of `b` appended to `a` in one block copy, `a`
 * grown once; false, nothing done, when `a` is fixed or the two hold different element
 * types -- `__koloq_array_extend` (base/array.kqa) then appends one element at a time. Its
 * loop of `geti`/`push` would be 11 % of the time of `kqc` compiling a module (3.8 M calls
 * of 2 to 4 elements). The same element type has the same layout
 * in both arrays: the bytes copied are what the pushes stored (a struct inline, a reference,
 * an enum on 4 bytes); `acopy` copies the left side of `a + b` the same way. `b` may be
 * `a`: its size is read before the growth, its elements after. */
/* (owner, kind, handle) -> void: the object `owner` (a class instance of `net`, `io.file`...) becomes an
 * owner of the native state `handle` of `kind` (gc.h): the collector releases it with the object,
 * and the module frees the state at its last owner. A handle below 1 (a failed open)
 * or a null owner registers nothing. */
static int kqvm_native_root_native_own(kqvm_cpu_t* cpu) {
    size_t d0, d1, d2;
    kqvm_val_t owner = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_val_t kind = kqvm_native_read_stack(cpu, d0, &d1);
    kqvm_val_t handle = kqvm_native_read_stack(cpu, d0 + d1, &d2);
    (void)d2;
    if (owner.as.u64 != 0 && handle.as.i64 >= 1) {
        (void)kqvm_gc_final_own(&cpu->mem->gc, owner.as.u64, (uint32_t)kind.as.i64, (uint64_t)handle.as.i64);
    }
    return 1;
}

static int kqvm_native_root_array_extend(kqvm_cpu_t* cpu) {
    size_t d0, d1;
    kqvm_val_t a = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_val_t b = kqvm_native_read_stack(cpu, d0, &d1);
    if (a.as.u64 == 0 || b.as.u64 == 0) {
        return kqvm_throw_null(cpu, KQVM_OP_CALLN);
    }
    kqvm_array_view_t av, bv;
    if (!kqvm_array_load(cpu, a.as.u64, &av) || !kqvm_array_load(cpu, b.as.u64, &bv)) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    int done = 0;
    if (av.is_indirect && av.element_type == bv.element_type && av.elem_size == bv.elem_size &&
        (uint64_t)av.size + bv.size <= UINT32_MAX) {
        uint32_t add = bv.size;
        uint32_t want = av.size + add;
        int grown = 1;
        int had_exhausted = cpu->heap_exhausted;
        int had_yield = cpu->has_pending_yield;
        uint8_t had_fault_opcode = cpu->fault_opcode;
        /* a compaction allowed, as a push's retry has one: without it a large array in a small,
         * fragmented heap fails here and goes one element at a time (a 1 MiB body, 6.6 MiB allocated).
         * The arguments are this frame's, so pinned; the element blocks are read again below. */
        cpu->alloc_may_compact++;
        if (av.capacity < want) {
            /* one block, not a doubling at a time (a 1 MiB append into a small array allocated
             * 6 MiB of blocks): twice the capacity when that holds `want`, so that many small
             * appends stay amortized, else `want` itself; `want` alone when the heap has no room
             * for the double */
            uint64_t target = (uint64_t)av.capacity * 2u;
            if (target < want || target > UINT32_MAX) {
                target = want;
            }
            grown = kqvm_array_reserve(cpu, a.as.u64, &av, (uint32_t)target);
            if (!grown && target > want) {
                grown = kqvm_array_reserve(cpu, a.as.u64, &av, want);
            }
            /* no block that size: the growth of a push, with its collections and its smaller
             * step */
            while (!grown && av.capacity < want) {
                if (!kqvm_array_grow(cpu, a.as.u64, &av)) {
                    break;
                }
                grown = av.capacity >= want;
            }
        }
        cpu->alloc_may_compact--;
        /* the growth may have collected: both views read again (the arguments' slots are roots) */
        if (grown && add > 0) {
            a = kqvm_native_read_stack(cpu, 0, &d0);
            b = kqvm_native_read_stack(cpu, d0, &d1);
            if (!kqvm_array_load(cpu, a.as.u64, &av) || !kqvm_array_load(cpu, b.as.u64, &bv)) {
                cpu->fault_opcode = KQVM_OP_CALLN;
                cpu->status = KQVM_STATUS_FAULTED;
                return 0;
            }
            memmove(kqvm_obj_at(cpu->mem, av.elements_off + (uint64_t)av.size * av.elem_size),
                    kqvm_obj_at(cpu->mem, bv.elements_off), (size_t)add * av.elem_size);
            kqvm_gc_remember(cpu->mem, a.as.u64);      /* the elements copied may be references */
            uint32_t size = av.size + add;
            memcpy(cpu->mem->buf + a.as.u64 + KQVM_ARR_OFF_SIZE, &size, sizeof size);
        }
        /* the exhaustion a failed attempt signalled is withdrawn: when a later one fitted, and
         * when none did -- the element loop then meets it where a push would, with its exception */
        {
            cpu->heap_exhausted = (uint8_t)had_exhausted;
            cpu->has_pending_yield = had_yield;
            cpu->fault_opcode = had_fault_opcode;
        }
        done = grown;
    }
    kqvm_native_write_stack(cpu, d0 + d1, kqvm_val_i64(KQVM_TYPE_BOOL, done));
    return 1;
}

/* root_array_resize(a, size) -> bool: room for `size` elements in `a`, made at once, the block
 * the elements then go into one push at a time without moving (`__koloq_array_resize`,
 * base/array.kqa); false, nothing done, for a fixed array, a size it already holds or less, or a
 * heap without room -- the pushes then grow it as they do, and meet the exhaustion where a push
 * would, with its exception. */
static int kqvm_native_root_array_resize(kqvm_cpu_t* cpu) {
    size_t d0, d1;
    kqvm_val_t a = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_val_t n = kqvm_native_read_stack(cpu, d0, &d1);
    if (a.as.u64 == 0) {
        return kqvm_throw_null(cpu, KQVM_OP_CALLN);
    }
    kqvm_array_view_t av;
    if (!kqvm_array_load(cpu, a.as.u64, &av)) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    int done = 0;
    if (n.as.i64 > (int64_t)av.size && n.as.i64 <= (int64_t)UINT32_MAX) {
        int had_exhausted = cpu->heap_exhausted;
        int had_yield = cpu->has_pending_yield;
        uint8_t had_fault_opcode = cpu->fault_opcode;
        cpu->alloc_may_compact++;      /* as root_array_extend: the argument pinned, the blocks read again */
        done = kqvm_array_reserve(cpu, a.as.u64, &av, (uint32_t)n.as.i64);
        cpu->alloc_may_compact--;
        if (!done) {
            /* the signal of a failed allocation withdrawn: the pushes meet it themselves */
            cpu->heap_exhausted = (uint8_t)had_exhausted;
            cpu->has_pending_yield = had_yield;
            cpu->fault_opcode = had_fault_opcode;
        }
    }
    kqvm_native_write_stack(cpu, d0 + d1, kqvm_val_i64(KQVM_TYPE_BOOL, done));
    return 1;
}

static int kqvm_native_root_array_index_of(kqvm_cpu_t* cpu) {
    size_t d0, d1;
    kqvm_val_t arr = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_val_t v = kqvm_native_read_stack(cpu, d0, &d1);
    kqvm_array_view_t view;
    if (!kqvm_array_load(cpu, arr.as.u64, &view)) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    int32_t found = -1;
    for (uint32_t i = 0; i < view.size; i++) {
        uint64_t elem = view.elements_off + (uint64_t)i * view.elem_size;
        if (kqvm_lang_equal_raw(cpu, view.element_type, elem, v.as.u64)) {
            found = (int32_t)i;
            break;
        }
    }
    kqvm_native_write_stack(cpu, d0 + d1, kqvm_val_i64(KQVM_TYPE_INT32, found));
    return 1;
}

/* The numbers of an `array<int32>`, in a block the caller frees (NULL for none); how many, -1
 * when `v` is not one or the block cannot be had. */
static int32_t kqvm_native_int32_array(kqvm_cpu_t* cpu, kqvm_val_t v, uint32_t** out) {
    *out = NULL;
    if (v.as.u64 == 0) return 0;
    kqvm_array_view_t view;
    if (!kqvm_array_load(cpu, v.as.u64, &view) || view.elem_size != 4u) return -1;
    if (view.size == 0) return 0;
    *out = (uint32_t*)malloc((size_t)view.size * sizeof(uint32_t));
    if (*out == NULL) return -1;
    for (uint32_t i = 0; i < view.size; i++) {
        memcpy(&(*out)[i], kqvm_obj_at(cpu->mem, view.elements_off + (uint64_t)i * 4u), 4u);
    }
    return (int32_t)view.size;
}

/* actor_mask_new(classes, refused, allowed) -> the mask's handle, 0 when it cannot be made: the
 * classes refused (bits of native_mask.h), then natives refused and allowed by number. Made by a
 * limited actor, it refuses at least what the actor's own mask refuses. */
static int kqvm_native_actor_mask_new(kqvm_cpu_t* cpu) {
    size_t d0, d1, d2;
    kqvm_val_t classes = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_val_t refused_v = kqvm_native_read_stack(cpu, d0, &d1);
    kqvm_val_t allowed_v = kqvm_native_read_stack(cpu, d0 + d1, &d2);
    uint32_t* refused = NULL;
    uint32_t* allowed = NULL;
    int64_t handle = 0;
    int32_t nr = kqvm_native_int32_array(cpu, refused_v, &refused);
    int32_t na = kqvm_native_int32_array(cpu, allowed_v, &allowed);
    if (nr >= 0 && na >= 0) {
        const kqvm_native_mask_t* m = kqvm_native_mask_new(cpu->native_mask, (uint32_t)classes.as.i64,
                                                         refused, (uint32_t)nr, allowed, (uint32_t)na);
        if (m != NULL) handle = kqvm_native_mask_handle(m);
    }
    free(refused);
    free(allowed);
    kqvm_native_write_stack(cpu, d0 + d1 + d2, kqvm_val_i64(KQVM_TYPE_INT64, handle));
    return 1;
}

/* actor_mask_next_spawn(mask) -> false for an unknown mask: the next actor this one creates gets
 * `mask` (and never less than this actor's own). */
static int kqvm_native_actor_mask_next_spawn(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t h = kqvm_native_read_stack(cpu, 0, &d0);
    const kqvm_native_mask_t* m = kqvm_native_mask_of_handle(h.as.i64);
    if (m != NULL && cpu->native_mask != NULL) {
        m = kqvm_native_mask_union(m, cpu->native_mask);
    }
    cpu->next_spawn_mask = m;
    kqvm_native_write_stack(cpu, d0, kqvm_val_i64(KQVM_TYPE_BOOL, m != NULL ? 1 : 0));
    return 1;
}

/* actor_mask_classes() -> the classes the calling actor's mask refuses, 0 for none. */
static int kqvm_native_actor_mask_classes(kqvm_cpu_t* cpu) {
    int64_t classes = cpu->native_mask != NULL ? (int64_t)cpu->native_mask->classes : 0;
    kqvm_native_write_stack(cpu, 0, kqvm_val_i64(KQVM_TYPE_INT32, classes));
    return 1;
}

/* Dispatches `native_id` to its C handler -- CALN_IMM's own registry
 * (each native id maps to exactly one C handler).
 * An unregistered id faults cleanly, matching the SYSCALL family's own
 * "unsupported functionality faults rather than silently skipping"
 * convention (this file's Syscalls section comment, above). Returns 0
 * (cpu->fault_opcode/status already set) or 1 on success -- including the
 * "yielded, not done yet" case (cpu->has_pending_yield), which the caller
 * (TARGET(CALN_IMM)) checks separately.
 */
/* Natives that may be re-run from scratch after a compaction: their
 * only effect is their reply slot, and their arguments are still on the
 * stack. A native that consumes input (read_line), writes out, draws a
 * random number, keeps C state across calls (a regex handle table, a hash
 * stream, the string builder's old table) or runs Koloq code (reflect.invoke)
 * must never run twice, and is not listed. */
int kqvm_native_is_pure(uint32_t id) {
    switch (id) {
        /* map: create (an allocation, its header), reads, and keys() which builds an array */
        case 0x0510u: case 0x0513u: case 0x0514u: case 0x0516u: case 0x0518u: case 0x0519u:
        /* convert: parse and format */
        case 0x0601u: case 0x0602u: case 0x0603u: case 0x0604u:
        case 0x0605u: case 0x0606u: case 0x0607u: case 0x0608u:
        /* text: all, the heap builder's three too (new allocates, append changes nothing
         * when it fails, build only reads) */
        case 0x0701u: case 0x0702u: case 0x0703u: case 0x0704u: case 0x0705u:
        case 0x0706u: case 0x0707u: case 0x0708u: case 0x070Cu: case 0x070Du: case 0x070Eu:
        case 0x070Fu: case 0x0710u: case 0x0711u:
        /* hash: the one-shot functions */
        case 0x0B01u: case 0x0B05u: case 0x0B06u: case 0x0B07u: case 0x0B08u:
        /* regex: match, find, replace, split, group queries (not compile/free) */
        case 0x1302u: case 0x1303u: case 0x1304u: case 0x1305u: case 0x1307u: case 0x1308u:
        /* compress: in memory only (not the file functions) */
        case 0x1401u: case 0x1402u: case 0x1403u: case 0x1404u: case 0x1405u: case 0x1406u:
        /* serialize: encode, decode, peek type name, an image's capture, new bytes and restore */
        case 0x1600u: case 0x1601u: case 0x1603u: case 0x1604u: case 0x1605u: case 0x1606u:
            return 1;
        default:
            /* lang.rtti and unicode: every function only reads */
            return (id >= 0x0C01u && id <= 0x0C1Cu) || (id >= 0x1B01u && id <= 0x1B0Bu)
                || (id >= 0x1B0Du && id <= 0x1B0Eu);
    }
}

/* actor_stop(): the actor running the handler stops once the handler
 * returns (kqvm_actor_finish_stop). The root is the program itself: nothing. */
static int kqvm_native_actor_stop(kqvm_cpu_t* cpu) {
    kqvm_actor_t* self = cpu->self_actor;
    if (self != NULL && self->stop_requested == 0) {
        self->stop_requested = 1;
    }
    return 1;
}

/* actor_schedule_timer_delayed(name: string, intervalMs: int64,
 * initialDelay: int64): a periodic timer of the current actor whose first
 * fire comes after `initialDelay`. */
static int kqvm_native_actor_schedule_timer_delayed(kqvm_cpu_t* cpu) {
    size_t d0;
    size_t d1;
    size_t d2;
    kqvm_val_t name = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_val_t interval = kqvm_native_read_stack(cpu, d0, &d1);
    kqvm_val_t delay = kqvm_native_read_stack(cpu, d0 + d1, &d2);
    if (cpu->actor_registry == NULL || cpu->actor_registry->timers == NULL) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    int64_t interval_ms = (int64_t)interval.as.u64;
    int64_t delay_ms = (int64_t)delay.as.u64;
    uint32_t name_len;
    const uint8_t* name_bytes = kqvm_string_bytes(cpu->mem, name.as.u64, &name_len);
    if (!kqvm_timer_manager_schedule_delayed(cpu->actor_registry->timers, cpu->actor_id, name_bytes, name_len,
                                             (uint64_t)(interval_ms > 0 ? interval_ms : 0), 1,
                                             (uint64_t)(delay_ms > 0 ? delay_ms : 0))) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    return 1;
}

/* actor_schedule_at(name: string, atMs: int64): a one-shot timer of the current actor at
 * the wall-clock instant `atMs`, milliseconds since 1970 (UTC). The instant becomes a
 * delay when the timer is armed: a later change of the wall clock does not move it. An
 * instant already past fires at once: its firing is in the mailbox when this returns, before
 * the firings due after it (an instant a few milliseconds ahead when computed can be past by
 * the time the actor arms it), so timers due together run in the order of their instants,
 * whatever order they were armed in and however slowly the actor arms them. */
static int kqvm_native_actor_schedule_at(kqvm_cpu_t* cpu) {
    size_t d0;
    size_t d1;
    kqvm_val_t name = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_val_t at = kqvm_native_read_stack(cpu, d0, &d1);
    if (cpu->actor_registry == NULL || cpu->actor_registry->timers == NULL) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    int64_t now_ms = (int64_t)(kqvm_clock_wall_ns() / 1000000ULL);
    int64_t at_ms = (int64_t)at.as.u64;
    uint32_t name_len;
    const uint8_t* name_bytes = kqvm_string_bytes(cpu->mem, name.as.u64, &name_len);
    int armed;
    if (at_ms >= now_ms) {
        armed = kqvm_timer_manager_schedule(cpu->actor_registry->timers, cpu->actor_id, name_bytes, name_len,
                                            (uint64_t)at_ms - (uint64_t)now_ms, 0);
    } else {
        armed = kqvm_timer_manager_fire_due(cpu->actor_registry->timers, cpu->actor_id, name_bytes, name_len,
                                            (uint64_t)now_ms - (uint64_t)at_ms);
    }
    if (!armed) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    return 1;
}

/* actor_reply_to(f: future<T>, method, type, within: int64): the reply of the call `f` was made
 * for goes, when it comes, to `method` of the current actor, as a message whose one argument is
 * `f`, resolved (`async a.m(x) [within d] replyto self.k`, spec 11.3; rt_reply.c). `method` is
 * the word an actor call names a method with: a function the linker binds, or a virtual
 * method's rank with `type`, the class it is taken in. The compiler writes it right after the
 * call's ACALLA; a reply already there is sent at once. `within` (INT64_MIN: none) bounds the
 * wait: past it the method receives the future failed with ActorTimeoutException, built here,
 * on this actor's heap, where the call is. */
static int kqvm_native_actor_reply_to(kqvm_cpu_t* cpu) {
    size_t d0;
    size_t d1;
    size_t d2;
    size_t d3;
    kqvm_val_t future = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_val_t method = kqvm_native_read_stack(cpu, d0, &d1);
    kqvm_val_t type = kqvm_native_read_stack(cpu, d0 + d1, &d2);
    kqvm_val_t within = kqvm_native_read_stack(cpu, d0 + d1 + d2, &d3);
    if (cpu->actor_registry == NULL || future.as.u64 == 0) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    uint64_t m = method.as.u64;
    if ((m & KQVM_METHOD_SLOT_BIT) && (m & KQVM_METHOD_VIA_BIT)) {
        m = KQVM_METHOD_VIA(type.as.u64, m & 0xFFFFFFu);
    }
    uint64_t timeout = 0;
    uint64_t deadline_ns = 0;
    if (within.as.i64 != INT64_MIN) {
        if (within.as.i64 < 0) {
            static const char negative[] = "within: a negative time limit";
            return kqvm_cpu_throw_exception_with_message(cpu, KQVM_OP_CALLN, "koloq_actor_exception", negative,
                                                        sizeof(negative) - 1);
        }
        uint32_t ms = within.as.i64 == 0 ? 1u : within.as.i64 > (int64_t)UINT32_MAX ? UINT32_MAX : (uint32_t)within.as.i64;
        char text[64];
        int len = snprintf(text, sizeof(text), "call timed out after %u ms", (unsigned)ms);
        uint64_t exc = kqvm_cpu_new_exception(cpu, kqvm_actor_exception_kind(cpu, "koloq_actor_timeout_exception"), text,
                                             (size_t)len);
        kqvm_value_transfer_t* t = exc != 0 ? kqvm_value_transfer_capture(cpu, exc) : NULL;
        if (t == NULL) {
            cpu->fault_opcode = KQVM_OP_CALLN;
            cpu->status = KQVM_STATUS_FAULTED;
            return 0;
        }
        timeout = (uint64_t)(uintptr_t)t;
        deadline_ns = kqvm_clock_monotonic_ns() + (uint64_t)ms * 1000000ULL;
    }
    if (!kqvm_actor_registry_set_reply_to(cpu->actor_registry, future.as.u64, cpu->actor_id, m, timeout, deadline_ns)) {
        kqvm_value_transfer_free((kqvm_value_transfer_t*)(uintptr_t)timeout);
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    return 1;
}

/* find<I>(name: string, probe: array<I, 0>) -> I (lang.actor.find): the actor registered
 * under `name`, seen as the actor interface I, the element type of the probe. Refused with
 * ActorException when no actor has the name or it is stopped, with TypeCastException when
 * its class does not implement I. */
static int kqvm_native_actor_find(kqvm_cpu_t* cpu) {
    size_t d0, d1;
    kqvm_val_t name_v = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_val_t probe_v = kqvm_native_read_stack(cpu, d0, &d1);
    const kqvm_type_desc_t* probe = kqvm_rtti_get(cpu->rtti, probe_v.tag);
    kqvm_type_id_t iface = probe != NULL ? probe->element_type_id : 0;
    kqvm_actor_registry_t* reg = cpu->actor_registry;
    uint32_t len = 0;
    const uint8_t* name = kqvm_string_bytes(cpu->mem, name_v.as.u64, &len);
    char shown[96];
    snprintf(shown, sizeof shown, "%.*s", (int)(len < 64 ? len : 64), name != NULL ? (const char*)name : "");
    char why[320];
    uint64_t id = 0;
    if (reg == NULL || name == NULL || !kqvm_actor_registry_lookup_name(reg, (const char*)name, len, &id)) {
        int n = snprintf(why, sizeof why, "find: no actor is named '%s'", shown);
        return kqvm_cpu_throw_exception_with_message(cpu, KQVM_OP_CALLN, "koloq_actor_exception", why, (size_t)n);
    }
    kqvm_actor_t* actor = kqvm_actor_lookup(reg, id);
    if (actor == NULL || !kqvm_actor_is_alive(reg, actor)) {
        int n = snprintf(why, sizeof why, "find: the actor named '%s' is stopped", shown);
        return kqvm_cpu_throw_exception_with_message(cpu, KQVM_OP_CALLN, "koloq_actor_exception", why, (size_t)n);
    }
    kqvm_type_id_t cls = 0;
    if (!kqvm_actor_class_of(reg, id, &cls) || iface == 0 || !(cls == iface || kqvm_rtti_is_from(cpu->rtti, cls, iface))) {
        const kqvm_type_desc_t* cd = kqvm_rtti_get(cpu->rtti, cls);
        const kqvm_type_desc_t* id_desc = kqvm_rtti_get(cpu->rtti, iface);
        char cn[128], in[128];
        kqvm_rtti_display_type(cpu->rtti, cd, cn, sizeof cn);
        kqvm_rtti_display_type(cpu->rtti, id_desc, in, sizeof in);
        int n = snprintf(why, sizeof why, "find: the actor named '%s' is a %s, which does not implement %s", shown, cn, in);
        return kqvm_cpu_throw_exception_with_message(cpu, KQVM_OP_CALLN, "koloq_type_cast_exception", why, (size_t)n);
    }
    kqvm_native_write_stack(cpu, d0 + d1, kqvm_val_address(KQVM_TYPE_ACTOR_REF, id));
    return 1;
}

/* ---- The call context (call_context.h) -------------------------------------------------------- */

/* actor_context_get(key) -> string: the value of `key` in the current message's call context, ""
 * when it has none. */
static int kqvm_native_actor_context_get(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t key_v = kqvm_native_read_stack(cpu, 0, &d0);
    uint32_t key_len = 0;
    const uint8_t* key = kqvm_string_bytes(cpu->mem, key_v.as.u64, &key_len);
    size_t len = 0;
    const char* value = key != NULL ? kqvm_call_context_get(cpu->call_ctx, (const char*)key, key_len, &len) : NULL;
    uint64_t str = kqvm_cpu_alloc_string_result(cpu, value != NULL ? value : "", value != NULL ? len : 0);
    kqvm_native_write_stack(cpu, d0, kqvm_val_address(KQVM_TYPE_STRING, str));
    return 1;
}

/* actor_context_set(key, value) -> bool: `key` set to `value` for the messages the current one
 * sends from now on (its own context, copied); false for a ninth value, a key or value longer
 * than 256 bytes or an empty key. */
static int kqvm_native_actor_context_set(kqvm_cpu_t* cpu) {
    size_t d0, d1;
    kqvm_val_t key_v = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_val_t value_v = kqvm_native_read_stack(cpu, d0, &d1);
    uint32_t key_len = 0, value_len = 0;
    const uint8_t* key = kqvm_string_bytes(cpu->mem, key_v.as.u64, &key_len);
    const uint8_t* value = kqvm_string_bytes(cpu->mem, value_v.as.u64, &value_len);
    kqvm_call_context_t* next = key != NULL && value != NULL
                                   ? kqvm_call_context_with(cpu->call_ctx, (const char*)key, key_len, (const char*)value,
                                                           value_len)
                                   : NULL;
    if (next != NULL) {
        kqvm_call_context_t* previous = cpu->call_ctx;
        cpu->call_ctx = next;
        kqvm_call_context_release(previous);
    }
    kqvm_native_write_stack(cpu, d0 + d1, kqvm_val_i64(KQVM_TYPE_BOOL, next != NULL ? 1 : 0));
    return 1;
}

/* actor_context_cancelled() -> bool: the current message was cancelled (its own call's future, or a
 * call it descends from). */
static int kqvm_native_actor_context_cancelled(kqvm_cpu_t* cpu) {
    kqvm_native_write_stack(cpu, 0, kqvm_val_i64(KQVM_TYPE_BOOL, kqvm_cancel_token_cancelled(cpu->call_token) ? 1 : 0));
    return 1;
}

/* actor_context_remaining_ms() -> int64: the milliseconds left before the deadline of the current
 * message (call_deadline_ns), rounded down; 0 once it has passed, -1 when it has none. */
static int kqvm_native_actor_context_remaining_ms(kqvm_cpu_t* cpu) {
    int64_t left = -1;
    if (cpu->call_deadline_ns != 0) {
        uint64_t now = kqvm_clock_monotonic_ns();
        left = cpu->call_deadline_ns > now ? (int64_t)((cpu->call_deadline_ns - now) / 1000000u) : 0;
    }
    kqvm_native_write_stack(cpu, 0, kqvm_val_i64(KQVM_TYPE_INT64, left));
    return 1;
}

/* actor_message_caller() -> string: the caller of the message this actor runs (7.6 r. 14), in a hook
 * the caller of the message it runs within, the program outside a message: its kind, a digit 1 to
 * 5, then its ten strings, each after a U+001F (kqvm_remote_caller_of). "" when out of memory. */
static int kqvm_native_actor_message_caller(kqvm_cpu_t* cpu) {
    kqvm_actor_t* self = cpu->self_actor;
    char* text = NULL;
    if (self != NULL && self->msg_caller != NULL) {
        text = strdup(self->msg_caller);   /* a call from another node: what it came with */
    } else {
        text = kqvm_remote_caller_of(cpu->actor_registry, self != NULL,
                                     self != NULL ? self->msg_caller_sender : KQVM_ACTOR_ROOT_ID);
    }
    uint64_t addr = kqvm_cpu_alloc_string_result(cpu, text != NULL ? text : "", text != NULL ? strlen(text) : 0);
    free(text);
    kqvm_native_write_stack(cpu, 0, kqvm_val_address(KQVM_TYPE_STRING, addr));
    return 1;
}

/* actor_message_id() -> string: the call id of the message this CPU runs, 32 lowercase hexadecimal
 * digits (guide 88.9) -- in a hook the one of the message it runs around; a message of this
 * process draws it when first read. "" outside a message, for a signal and a lifecycle message, and
 * when the system gives no random bytes. */
static int kqvm_native_actor_message_id(kqvm_cpu_t* cpu) {
    char hex[KQVM_CALL_ID_HEX + 1] = "";
    if (cpu->msg_call_id_state == 1 && kqvm_call_id_draw(cpu->msg_call_id)) cpu->msg_call_id_state = 2;
    if (cpu->msg_call_id_state == 2) kqvm_call_id_hex(cpu->msg_call_id, hex);
    uint64_t addr = kqvm_cpu_alloc_string_result(cpu, hex, strlen(hex));
    kqvm_native_write_stack(cpu, 0, kqvm_val_address(KQVM_TYPE_STRING, addr));
    return 1;
}

/* actor_trace_id() -> string: the trace id of the message this CPU runs (the 32 digits of its
 * `traceparent`), or of the program's own trace outside a message; "" without a trace. */
static int kqvm_native_actor_trace_id(kqvm_cpu_t* cpu) {
    const char* trace = cpu->msg_trace;
    uint64_t addr = kqvm_cpu_alloc_string_result(cpu, trace != NULL ? trace + 3 : "", trace != NULL ? 32u : 0u);
    kqvm_native_write_stack(cpu, 0, kqvm_val_address(KQVM_TYPE_STRING, addr));
    return 1;
}

/* actor_trace_begin(traceparent, tracestate) -> bool: the program, outside any message, takes the
 * trace `traceparent` (W3C, version 00) and `tracestate` as its own -- the calls it sends from now on
 * carry it, each under a span of its own, as an entry gives its client's trace (guide 88.9).
 * false in an actor (a handling never sets its trace), for a malformed `traceparent`, or out
 * of memory; the trace held before stays then. */
static int kqvm_native_actor_trace_begin(kqvm_cpu_t* cpu) {
    size_t d0, d1;
    kqvm_val_t parent = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_val_t state = kqvm_native_read_stack(cpu, d0, &d1);
    uint32_t p_len = 0, st_len = 0;
    const uint8_t* p = kqvm_string_bytes(cpu->mem, parent.as.u64, &p_len);
    const uint8_t* st = kqvm_string_bytes(cpu->mem, state.as.u64, &st_len);
    char* trace = NULL;
    if (cpu->self_actor == NULL && p != NULL && st != NULL) {
        trace = kqvm_trace_make((const char*)p, p_len, (const char*)st, st_len);
    }
    if (trace != NULL) {
        free(cpu->msg_trace);
        cpu->msg_trace = trace;
    }
    kqvm_native_write_stack(cpu, d0 + d1, kqvm_val_i64(KQVM_TYPE_BOOL, trace != NULL ? 1 : 0));
    return 1;
}

/* actor_expired(a) -> int64: the calls `a` dropped because their deadline passed before they began
 * (kqvm_actor_t.mailbox_expired); -1 for no actor. */
static int kqvm_native_actor_expired(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t a = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_actor_t* actor = cpu->actor_registry != NULL ? kqvm_actor_lookup(cpu->actor_registry, a.as.u64) : NULL;
    int64_t n = -1;
    if (actor != NULL) {
        pal_mutex_lock(actor->mailbox_mutex);
        n = (int64_t)actor->mailbox_expired;
        pal_mutex_unlock(actor->mailbox_mutex);
    }
    kqvm_native_write_stack(cpu, d0, kqvm_val_i64(KQVM_TYPE_INT64, n));
    return 1;
}

/* actor_future_cancel(f) -> bool: cancels the call of `f` before its reply -- its `await` raises
 * CancelledException, and the callee's message is cancelled: not run if it still waits in the
 * mailbox, seen at its next `await` if it runs, and by the calls it made. false when the reply
 * already came or `f` is no pending call. */
static int kqvm_native_actor_future_cancel(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t f = kqvm_native_read_stack(cpu, 0, &d0);
    uint64_t correlation = f.as.u64;
    kqvm_actor_registry_t* reg = cpu->actor_registry;
    uint64_t target_id = (reg != NULL && correlation != 0) ? kqvm_actor_registry_cancel_reply(reg, correlation) : 0;
    if (reg != NULL && correlation != 0) {
        kqvm_actor_stream_cancel(reg, correlation);     /* a stream's reader leaving it (`break`) */
        if (target_id != 0) kqvm_remote_abandon(correlation);   /* a call to another node: its CANCEL goes */
    }
    kqvm_actor_t* target = target_id != 0 ? kqvm_actor_lookup(reg, target_id) : NULL;
    if (target != NULL) {
        pal_mutex_lock(target->mailbox_mutex);
        int found = 0;
        for (kqvm_actor_message_t* m = target->mailbox_head; m != NULL && !found; m = m->next) {
            if (m->token != NULL && m->token->correlation == correlation) {
                (void)kqvm_cancel_token_cancel(m->token);
                found = 1;
            }
        }
        for (kqvm_actor_message_t* m = target->overflow_head; m != NULL && !found; m = m->next) {
            if (m->token != NULL && m->token->correlation == correlation) {
                (void)kqvm_cancel_token_cancel(m->token);
                found = 1;
            }
        }
        if (!found && target->cpu.call_token != NULL && target->cpu.call_token->correlation == correlation) {
            (void)kqvm_cancel_token_cancel(target->cpu.call_token);   /* it runs, or waits in it */
        }
        pal_mutex_unlock(target->mailbox_mutex);
    }
    kqvm_native_write_stack(cpu, d0, kqvm_val_i64(KQVM_TYPE_BOOL, target_id != 0 ? 1 : 0));
    return 1;
}

/* ---- The node's arrival policy (actor.h, kqvm_actor_arrival_*) ----------------- */

/* onBeforeAwait() before awaitAll / awaitAny wait, once: not again when the actor resumes in
 * the same collector. 0 when the hook raised (the CPU faulted with its exception). */
static int kqvm_native_before_await(kqvm_cpu_t* cpu, uint32_t native_id) {
    kqvm_actor_t* self = cpu->self_actor;
    if (self == NULL || cpu->vm == NULL) return 1;
    if (self->await_active && self->await_native_id == native_id) return 1;
    return kqvm_vm_before_await((kqvm_vm_t*)cpu->vm);
}

/* arrival_hold(a) -> bool: the messages to `a` are held out of its mailbox, in order, until
 * arrival_release; false for no actor. */
static int kqvm_native_arrival_hold(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t a = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_actor_t* actor = cpu->actor_registry != NULL ? kqvm_actor_lookup(cpu->actor_registry, a.as.u64) : NULL;
    kqvm_native_write_stack(cpu, d0, kqvm_val_i64(KQVM_TYPE_BOOL, kqvm_actor_arrival_hold(actor)));
    return 1;
}

/* arrival_release(a) -> int32: the messages held for `a` enter its mailbox in order, and it is
 * scheduled; their count (-1 for no actor). */
static int kqvm_native_arrival_release(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t a = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_actor_registry_t* reg = cpu->actor_registry;
    kqvm_actor_t* actor = reg != NULL ? kqvm_actor_lookup(reg, a.as.u64) : NULL;
    int64_t n = -1;
    if (actor != NULL) {
        struct kqvm_scheduler* dispatch = kqvm_actor_dispatch_scheduler(reg, actor);
        if (dispatch != NULL) pal_mutex_lock(dispatch->mutex);
        size_t released = kqvm_actor_arrival_release(actor);
        if (dispatch != NULL) {
            if (released > 0) {
                dispatch->pending += released;
                kqvm_scheduler_enqueue_locked(dispatch, actor);
            }
            pal_mutex_unlock(dispatch->mutex);
        }
        n = (int64_t)released;
    }
    kqvm_native_write_stack(cpu, d0, kqvm_val_i64(KQVM_TYPE_INT32, n > 0x7FFFFFFF ? 0x7FFFFFFF : n));
    return 1;
}

/* arrival_refuse(sender, target, until_ms) -> bool: the messages of `sender` to `target` (the nil
 * actor: any) refused until `until_ms` (ms since the epoch, 0: for good); false when out of memory. */
static int kqvm_native_arrival_refuse(kqvm_cpu_t* cpu) {
    size_t d0, d1, d2;
    kqvm_val_t sender = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_val_t target = kqvm_native_read_stack(cpu, d0, &d1);
    kqvm_val_t until = kqvm_native_read_stack(cpu, d0 + d1, &d2);
    int ok = cpu->actor_registry != NULL &&
             kqvm_actor_arrival_refuse(cpu->actor_registry, sender.as.u64, target.as.u64,
                                      until.as.i64 > 0 ? (uint64_t)until.as.i64 : 0);
    kqvm_native_write_stack(cpu, d0 + d1 + d2, kqvm_val_i64(KQVM_TYPE_BOOL, ok));
    return 1;
}

/* arrival_allow(sender, target) -> bool: the refusal of that pair removed; false when there was none. */
static int kqvm_native_arrival_allow(kqvm_cpu_t* cpu) {
    size_t d0, d1;
    kqvm_val_t sender = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_val_t target = kqvm_native_read_stack(cpu, d0, &d1);
    int ok = cpu->actor_registry != NULL && kqvm_actor_arrival_allow(cpu->actor_registry, sender.as.u64, target.as.u64);
    kqvm_native_write_stack(cpu, d0 + d1, kqvm_val_i64(KQVM_TYPE_BOOL, ok));
    return 1;
}

/* A wait the root makes on its own thread: the debugger reads where it is meanwhile. */
static int kqvm_native_wait_in_place(kqvm_cpu_t* cpu, int (*wait)(kqvm_cpu_t*)) {
    KQVM_DEBUG_WAIT_HOOK(cpu, 1);
    int ok = wait(cpu);
    KQVM_DEBUG_WAIT_HOOK(cpu, 0);
    return ok;
}

int kqvm_native_call(kqvm_cpu_t* cpu, uint32_t native_id) {
    switch (native_id) {
        case KQVM_NATIVE_ID_ACTOR_STOP:
            return kqvm_native_actor_stop(cpu);
        case KQVM_NATIVE_ID_ACTOR_SCHEDULE_TIMER_DELAYED:
            return kqvm_native_actor_schedule_timer_delayed(cpu);
        case KQVM_NATIVE_ID_ACTOR_WATCH:
            return kqvm_native_actor_watch(cpu);
        case KQVM_NATIVE_ID_ACTOR_UNWATCH:
            return kqvm_native_actor_unwatch(cpu);
        case KQVM_NATIVE_ID_ACTOR_FIND:
            return kqvm_native_actor_find(cpu);
        case KQVM_NATIVE_ID_ACTOR_SCHEDULE_AT:
            return kqvm_native_actor_schedule_at(cpu);
        case KQVM_NATIVE_ID_ACTOR_REPLY_TO:
            return kqvm_native_actor_reply_to(cpu);
        case KQVM_NATIVE_ID_ACTOR_CONTEXT_GET:
            return kqvm_native_actor_context_get(cpu);
        case KQVM_NATIVE_ID_ACTOR_CONTEXT_SET:
            return kqvm_native_actor_context_set(cpu);
        case KQVM_NATIVE_ID_ACTOR_CONTEXT_CANCELLED:
            return kqvm_native_actor_context_cancelled(cpu);
        case KQVM_NATIVE_ID_ACTOR_CONTEXT_REMAINING_MS:
            return kqvm_native_actor_context_remaining_ms(cpu);
        case KQVM_NATIVE_ID_ACTOR_MESSAGE_CALLER:
            return kqvm_native_actor_message_caller(cpu);
        case KQVM_NATIVE_ID_ACTOR_MESSAGE_ID:
            return kqvm_native_actor_message_id(cpu);
        case KQVM_NATIVE_ID_ACTOR_TRACE_ID:
            return kqvm_native_actor_trace_id(cpu);
        case KQVM_NATIVE_ID_ACTOR_TRACE_BEGIN:
            return kqvm_native_actor_trace_begin(cpu);
        case KQVM_NATIVE_ID_ACTOR_EXPIRED:
            return kqvm_native_actor_expired(cpu);
        case KQVM_NATIVE_ID_ACTOR_FUTURE_CANCEL:
            return kqvm_native_actor_future_cancel(cpu);
        case KQVM_NATIVE_ID_ARRIVAL_HOLD:
            return kqvm_native_arrival_hold(cpu);
        case KQVM_NATIVE_ID_ARRIVAL_RELEASE:
            return kqvm_native_arrival_release(cpu);
        case KQVM_NATIVE_ID_ARRIVAL_REFUSE:
            return kqvm_native_arrival_refuse(cpu);
        case KQVM_NATIVE_ID_ARRIVAL_ALLOW:
            return kqvm_native_arrival_allow(cpu);
        case KQVM_NATIVE_ID_PROFILE_RESUME:
            /* the profiler's window, for a host that profiles an actor while it is here; nothing
             * outside kqvm-prof */
#if KQVM_ENABLE_PROFILE
            kqvm_profile_resume();
#endif
            return 1;
        case KQVM_NATIVE_ID_PROFILE_PAUSE:
#if KQVM_ENABLE_PROFILE
            kqvm_profile_pause();
#endif
            return 1;
        case KQVM_NATIVE_ID_ACTOR_AWAIT_ALL:
            if (!kqvm_native_before_await(cpu, KQVM_NATIVE_ID_ACTOR_AWAIT_ALL)) return 0;
            return kqvm_cpu_waits_in_place(cpu) ? kqvm_native_wait_in_place(cpu, kqvm_native_await_all_root)
                                              : kqvm_native_await_all_worker(cpu);
        case KQVM_NATIVE_ID_ACTOR_AWAIT_ANY:
            if (!kqvm_native_before_await(cpu, KQVM_NATIVE_ID_ACTOR_AWAIT_ANY)) return 0;
            return kqvm_cpu_waits_in_place(cpu) ? kqvm_native_wait_in_place(cpu, kqvm_native_await_any_root)
                                              : kqvm_native_await_any_worker(cpu);
        case KQVM_NATIVE_ID_ROOT_MAP_REQUIRE:
            return kqvm_native_root_map_require(cpu);
        case KQVM_NATIVE_ID_ROOT_EQUALS:
            return kqvm_native_root_equals(cpu);
        case KQVM_NATIVE_ID_ROOT_ARRAY_INDEX_OF:
            return kqvm_native_root_array_index_of(cpu);
        case KQVM_NATIVE_ID_ROOT_ARRAY_EXTEND:
            return kqvm_native_root_array_extend(cpu);
        case KQVM_NATIVE_ID_ROOT_NATIVE_OWN:
            return kqvm_native_root_native_own(cpu);
        case KQVM_NATIVE_ID_ROOT_ARRAY_RESIZE:
            return kqvm_native_root_array_resize(cpu);
        case KQVM_NATIVE_ID_ROOT_TEXT_QUOTE:
            return kqvm_native_root_text_quote(cpu);
        case KQVM_NATIVE_ID_ACTOR_MASK_NEW:
            return kqvm_native_actor_mask_new(cpu);
        case KQVM_NATIVE_ID_ACTOR_MASK_NEXT_SPAWN:
            return kqvm_native_actor_mask_next_spawn(cpu);
        case KQVM_NATIVE_ID_ACTOR_MASK_CLASSES:
            return kqvm_native_actor_mask_classes(cpu);
        case KQVM_NATIVE_ID_ROOT_TYPE_CAST_FAILED:
            return kqvm_native_root_type_cast_failed(cpu);
        case KQVM_NATIVE_ID_ROOT_STRING_BOUND_FAILED:
            return kqvm_native_root_string_bound_failed(cpu);
        case KQVM_NATIVE_ID_ROOT_EXCEPTION_TO_STRING:
            return kqvm_native_root_exception_to_string(cpu);
        case KQVM_NATIVE_ID_ROOT_ENUM_CAST_FAILED:
            return kqvm_native_root_enum_cast_failed(cpu);
        case KQVM_NATIVE_ID_ACTOR_AWAIT_ALL_TIMEOUT:
            if (!kqvm_native_before_await(cpu, KQVM_NATIVE_ID_ACTOR_AWAIT_ALL_TIMEOUT)) return 0;
            return kqvm_cpu_waits_in_place(cpu) ? kqvm_native_wait_in_place(cpu, kqvm_native_await_all_timeout_root)
                                              : kqvm_native_await_all_timeout_worker(cpu);
        case KQVM_NATIVE_ID_ACTOR_AWAIT_ANY_TIMEOUT:
            if (!kqvm_native_before_await(cpu, KQVM_NATIVE_ID_ACTOR_AWAIT_ANY_TIMEOUT)) return 0;
            return kqvm_cpu_waits_in_place(cpu) ? kqvm_native_wait_in_place(cpu, kqvm_native_await_any_timeout_root)
                                              : kqvm_native_await_any_timeout_worker(cpu);
        default:
            /* Every non-actor module dispatches through its own
             * src/native/<module>_natives.c file -- see native.h's own doc
             * comment for why this is a cheap id-range check per enabled
             * module rather than a case per id here.
             */
            if (native_id >= KQVM_NATIVE_ID_ROOT_MAP_MIN && native_id <= KQVM_NATIVE_ID_ROOT_MAP_MAX) {
                return kqvm_native_dispatch_map(cpu, native_id); /* first: hottest, never optional */
            }
#if KQVM_ENABLE_MATH
            if (native_id >= KQVM_NATIVE_ID_MATH_MIN && native_id <= KQVM_NATIVE_ID_MATH_MAX) {
                return kqvm_native_dispatch_math(cpu, native_id);
            }
#endif
#if KQVM_ENABLE_IO
            if (native_id >= KQVM_NATIVE_ID_IO_MIN && native_id <= KQVM_NATIVE_ID_IO_MAX) {
                return kqvm_native_dispatch_io(cpu, native_id);
            }
#endif
#if KQVM_ENABLE_RANDOM
            if (native_id >= KQVM_NATIVE_ID_RANDOM_MIN && native_id <= KQVM_NATIVE_ID_RANDOM_MAX) {
                return kqvm_native_dispatch_random(cpu, native_id);
            }
#endif
#if KQVM_ENABLE_CONVERT
            if (native_id >= KQVM_NATIVE_ID_CONVERT_MIN && native_id <= KQVM_NATIVE_ID_CONVERT_MAX) {
                return kqvm_native_dispatch_convert(cpu, native_id);
            }
#endif
#if KQVM_ENABLE_TEXT
            if (native_id >= KQVM_NATIVE_ID_TEXT_MIN && native_id <= KQVM_NATIVE_ID_TEXT_MAX) {
                return kqvm_native_dispatch_text(cpu, native_id);
            }
#endif
#if KQVM_ENABLE_HASH
            if (native_id >= KQVM_NATIVE_ID_HASH_MIN && native_id <= KQVM_NATIVE_ID_HASH_MAX) {
                return kqvm_native_dispatch_hash(cpu, native_id);
            }
#endif
#if KQVM_ENABLE_TIME
            if (native_id >= KQVM_NATIVE_ID_TIME_MIN && native_id <= KQVM_NATIVE_ID_TIME_MAX) {
                return kqvm_native_dispatch_time(cpu, native_id);
            }
#endif
#if KQVM_ENABLE_OS
            if (native_id >= KQVM_NATIVE_ID_OS_MIN && native_id <= KQVM_NATIVE_ID_OS_MAX) {
                return kqvm_native_dispatch_os(cpu, native_id);
            }
#endif
#if KQVM_ENABLE_SYS
            if (native_id >= KQVM_NATIVE_ID_SYS_MIN && native_id <= KQVM_NATIVE_ID_SYS_MAX) {
                return kqvm_native_dispatch_sys(cpu, native_id);
            }
#endif
#if KQVM_ENABLE_SIGNAL
            if (native_id >= KQVM_NATIVE_ID_SIGNAL_MIN && native_id <= KQVM_NATIVE_ID_SIGNAL_MAX) {
                return kqvm_native_dispatch_signal(cpu, native_id);
            }
#endif
#if KQVM_ENABLE_RTTI
            if (native_id >= KQVM_NATIVE_ID_RTTI_MIN && native_id <= KQVM_NATIVE_ID_RTTI_MAX) {
                return kqvm_native_dispatch_rtti(cpu, native_id);
            }
#endif
#if KQVM_ENABLE_DYNLIB
            if (native_id >= KQVM_NATIVE_ID_DYNLIB_MIN && native_id <= KQVM_NATIVE_ID_DYNLIB_MAX) {
                return kqvm_native_dispatch_dynlib(cpu, native_id);
            }
#endif
#if KQVM_ENABLE_REFLECT
            if (native_id >= KQVM_NATIVE_ID_REFLECT_MIN && native_id <= KQVM_NATIVE_ID_REFLECT_MAX) {
                return kqvm_native_dispatch_reflect(cpu, native_id);
            }
#endif
            if (native_id >= KQVM_NATIVE_ID_LOG_MIN && native_id <= KQVM_NATIVE_ID_LOG_MAX) {
                return kqvm_native_dispatch_log(cpu, native_id);
            }
            if (native_id >= KQVM_NATIVE_ID_RESOURCE_MIN && native_id <= KQVM_NATIVE_ID_RESOURCE_MAX) {
                return kqvm_native_dispatch_resource(cpu, native_id);
            }
            if (native_id >= KQVM_NATIVE_ID_VM_MIN && native_id <= KQVM_NATIVE_ID_VM_MAX) {
                return kqvm_native_dispatch_vm(cpu, native_id);
            }
            if (native_id >= KQVM_NATIVE_ID_METRICS_MIN && native_id <= KQVM_NATIVE_ID_METRICS_MAX) {
                return kqvm_native_dispatch_metrics(cpu, native_id);
            }
#if KQVM_ENABLE_NET
            if (native_id >= KQVM_NATIVE_ID_LINK_MIN && native_id <= KQVM_NATIVE_ID_LINK_MAX) {
                return kqvm_native_dispatch_link(cpu, native_id);
            }
#endif
#if KQVM_ENABLE_SERIALIZE
            if (native_id >= KQVM_NATIVE_ID_SERIALIZE_MIN && native_id <= KQVM_NATIVE_ID_SERIALIZE_MAX) {
                return kqvm_native_dispatch_serialize(cpu, native_id);
            }
#endif
#if KQVM_ENABLE_FS
            if (native_id >= KQVM_NATIVE_ID_FS_MIN && native_id <= KQVM_NATIVE_ID_FS_MAX) {
                return kqvm_native_dispatch_fs(cpu, native_id);
            }
#endif
#if KQVM_ENABLE_COMPRESS
            if (native_id >= KQVM_NATIVE_ID_COMPRESS_MIN && native_id <= KQVM_NATIVE_ID_COMPRESS_MAX) {
                return kqvm_native_dispatch_compress(cpu, native_id);
            }
#endif
#if KQVM_ENABLE_PROCESS
            if (native_id >= KQVM_NATIVE_ID_PROCESS_MIN && native_id <= KQVM_NATIVE_ID_PROCESS_MAX) {
                return kqvm_native_dispatch_process(cpu, native_id);
            }
#endif
#if KQVM_ENABLE_UNICODE
            if (native_id >= KQVM_NATIVE_ID_UNICODE_MIN && native_id <= KQVM_NATIVE_ID_UNICODE_MAX) {
                return kqvm_native_dispatch_unicode(cpu, native_id);
            }
#endif
#if KQVM_ENABLE_TERM
            if (native_id >= KQVM_NATIVE_ID_TERM_MIN && native_id <= KQVM_NATIVE_ID_TERM_MAX) {
                return kqvm_native_dispatch_term(cpu, native_id);
            }
#endif
#if KQVM_ENABLE_TZ
            if (native_id >= KQVM_NATIVE_ID_TZ_MIN && native_id <= KQVM_NATIVE_ID_TZ_MAX) {
                return kqvm_native_dispatch_tz(cpu, native_id);
            }
#endif
#if KQVM_ENABLE_GC
            if (native_id >= KQVM_NATIVE_ID_GC_MIN && native_id <= KQVM_NATIVE_ID_GC_MAX) {
                return kqvm_native_dispatch_gc(cpu, native_id);
            }
#endif
#if KQVM_ENABLE_REGEX
            if (native_id >= KQVM_NATIVE_ID_REGEX_MIN && native_id <= KQVM_NATIVE_ID_REGEX_MAX) {
                return kqvm_native_dispatch_regex(cpu, native_id);
            }
#endif
#if KQVM_ENABLE_CRYPTO
            if (native_id >= KQVM_NATIVE_ID_CRYPTO_MIN && native_id <= KQVM_NATIVE_ID_CRYPTO_MAX) {
                return kqvm_native_dispatch_crypto(cpu, native_id);
            }
#endif
#if !KQVM_ENABLE_CRYPTO && KQVM_ENABLE_CRYPTO_LITE
            if (kqvm_native_crypto_lite_known(native_id)) {
                return kqvm_native_dispatch_crypto_lite(cpu, native_id);
            }
#endif
#if KQVM_ENABLE_CRYPTO
            if (native_id >= KQVM_NATIVE_ID_CRYPTO_ADV_MIN && native_id <= KQVM_NATIVE_ID_CRYPTO_ADV_MAX) {
                return kqvm_native_dispatch_crypto_adv(cpu, native_id);
            }
#endif
#if KQVM_ENABLE_CRYPTO
            if (native_id >= KQVM_NATIVE_ID_CRYPTO_PKEY_MIN && native_id <= KQVM_NATIVE_ID_CRYPTO_PKEY_MAX) {
                return kqvm_native_dispatch_crypto_pkey(cpu, native_id);
            }
#endif
#if KQVM_ENABLE_NET
            if (native_id >= KQVM_NATIVE_ID_NET_MIN && native_id <= KQVM_NATIVE_ID_NET_MAX) {
                return kqvm_native_dispatch_net(cpu, native_id);
            }
#endif
#if KQVM_ENABLE_NET && KQVM_ENABLE_NET_TLS && KQVM_ENABLE_CRYPTO
            if (native_id >= KQVM_NATIVE_ID_TLS_MIN && native_id <= KQVM_NATIVE_ID_TLS_MAX) {
                return kqvm_native_dispatch_tls(cpu, native_id);
            }
#endif
#if KQVM_ENABLE_FFI
            if (native_id >= KQVM_NATIVE_ID_FFI_MIN && native_id <= KQVM_NATIVE_ID_FFI_MAX) {
                return kqvm_native_dispatch_ffi(cpu, native_id);
            }
#endif
            cpu->unknown_native = 1;
            cpu->fault_opcode = KQVM_OP_CALLN;
            cpu->status = KQVM_STATUS_FAULTED;
            return 0;
    }
}

/* ---- The cause of a native's failure (native.h) ---- */

/* PAL_OSERR_<name>'s name and text, in the order of pal.h's enum (from 1). */
static const struct { const char* name; const char* text; } kqvm_os_errors[] = {
    {"ENOENT", "no such file or directory"},
    {"EACCES", "permission denied"},
    {"EPERM", "operation not permitted"},
    {"EEXIST", "file exists"},
    {"ENOTDIR", "not a directory"},
    {"EISDIR", "is a directory"},
    {"ENOTEMPTY", "directory not empty"},
    {"ENOSPC", "no space left on device"},
    {"EDQUOT", "disk quota exceeded"},
    {"EROFS", "read-only file system"},
    {"EMFILE", "too many open files"},
    {"ENFILE", "too many open files in system"},
    {"ENAMETOOLONG", "file name too long"},
    {"ELOOP", "too many levels of symbolic links"},
    {"EXDEV", "cross-device link"},
    {"EBUSY", "resource busy"},
    {"ETXTBSY", "text file busy"},
    {"EFBIG", "file too large"},
    {"EINVAL", "invalid argument"},
    {"EBADF", "bad file descriptor"},
    {"EIO", "input/output error"},
    {"ENOMEM", "cannot allocate memory"},
    {"ENODEV", "no such device"},
    {"ENXIO", "no such device or address"},
    {"EPIPE", "broken pipe"},
    {"EAGAIN", "resource temporarily unavailable"},
    {"EINTR", "interrupted system call"},
    {"ECONNREFUSED", "connection refused"},
    {"ECONNRESET", "connection reset by peer"},
    {"ECONNABORTED", "connection aborted"},
    {"ETIMEDOUT", "timed out"},
    {"EHOSTUNREACH", "no route to host"},
    {"ENETUNREACH", "network is unreachable"},
    {"ENETDOWN", "network is down"},
    {"EADDRINUSE", "address already in use"},
    {"EADDRNOTAVAIL", "address not available"},
    {"ENOTCONN", "socket is not connected"},
    {"EISCONN", "socket is already connected"},
    {"EAFNOSUPPORT", "address family not supported"},
    {"EPROTONOSUPPORT", "protocol not supported"},
    {"EOPNOTSUPP", "operation not supported"},
    {"EMSGSIZE", "message too long"},
    {"ENOTSOCK", "not a socket"},
    {"EINPROGRESS", "operation in progress"},
    {"EALREADY", "operation already in progress"},
    {"ENOEXEC", "exec format error"},
    {"E2BIG", "argument list too long"},
    {"ESRCH", "no such process"},
    {"ECHILD", "no child processes"},
};

void kqvm_native_os_error_clear(kqvm_cpu_t* cpu) {
    cpu->os_error_kind = PAL_OSERR_NONE;
    cpu->os_error_code = 0;
}

void kqvm_native_os_error_begin(kqvm_cpu_t* cpu) {
    kqvm_native_os_error_clear(cpu);
    pal_os_error_clear();
}

void kqvm_native_os_error_set(kqvm_cpu_t* cpu, int kind) {
    cpu->os_error_kind = kind;
    cpu->os_error_code = 0;
}

void kqvm_native_os_error_capture(kqvm_cpu_t* cpu) {
    pal_os_error_t err = pal_os_error_take();
    cpu->os_error_kind = err.kind;
    cpu->os_error_code = err.code;
}

void kqvm_native_os_error_describe(int kind, int code, char* out, size_t cap) {
    size_t known = sizeof(kqvm_os_errors) / sizeof(kqvm_os_errors[0]);
    if (cap == 0) {
        return;
    }
    if (kind > PAL_OSERR_NONE && (size_t)kind <= known) {
        snprintf(out, cap, "%s (%s)", kqvm_os_errors[kind - 1].text, kqvm_os_errors[kind - 1].name);
    } else if (kind == PAL_OSERR_OTHER) {
        snprintf(out, cap, "system error %d", code);
    } else {
        out[0] = '\0';
    }
}
