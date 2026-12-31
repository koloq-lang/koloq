/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* cpu.c -- the dispatch loop of the frame-register VM, kqvm.
 *
 * The instruction families -- moves and loads, integer and float arithmetic,
 * bits, comparisons, jumps, calls, narrow, halt, objects and fields (the fields
 * table), arrays, strings, globals, exceptions and actors -- and the natives,
 * through an adapter that presents their arguments on the native stack; the
 * collector walks this VM's frames (kqvm_vm_stack_walk). An opcode the VM does not
 * implement faults with its number, so a test says exactly what it lacks.
 *
 * Every integer operation computes in the width of its opcode (I: 32 bits, L: 64)
 * and wraps there: Koloq's integer rule (spec 5.3). The narrow types
 * are reached with NARROW after an I operation.
 */
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <math.h>

#include "kqvm/native_mask.h"
#include "kqvm/vm.h"
#include "kqvm/frozen.h"
#include "kqvm/program.h"
#include "kqvm/pal.h"
#include "kqvm/native.h"
#include "kqvm/gc.h"
#include "kqvm/profile.h"
#include "kqvm/map_layout.h"
#include "kqvm/compact.h"
#include "kqvm/actor_glue.h"
#include "kqvm/debug.h"      /* KQVM_DEBUG_HOOK: nothing in kqvm, the debugger's stop in kqvm-dbg */

#define KQVM_OPCODE_TABLE
#include "kqvm/opcode.h"
#include "runtime_internal.h"

static int kqvm_vm_stack_walk(kqvm_cpu_t* cpu, kqvm_gc_stack_sink_t sink, void* ctx, void* walk_ctx);

/* ---- set-up ------------------------------------------------------------ */

static int kqvm_vm_init_common(kqvm_vm_t* vm, kqvm_cpu_t* cpu, const kqvm_prog_t* prog, size_t call_cap);

int kqvm_trace_load = 0;
int kqvm_trace_cast = 0;
int kqvm_trace_actors = 0;
int kqvm_trace_gc = 0;

/* Sets *p to 1 and says whether it was 0: atomic, under MSVC too (no __atomic_* there). */
#if defined(_MSC_VER)
#include <intrin.h>
static int kqvm_take_once(volatile long* p) {
    return _InterlockedExchange(p, 1) == 0;
}
#else
static int kqvm_take_once(volatile long* p) {
    return __atomic_exchange_n(p, 1, __ATOMIC_ACQ_REL) == 0;
}
#endif

int kqvm_vm_init(kqvm_vm_t* vm, kqvm_cpu_t* cpu, const kqvm_prog_t* prog) {
    /* the trace switches, read by the first VM only, before any worker reads them (they run
     * messages this VM posts): a later VM rewrote them while the workers of a previous registry
     * still read them, a race under TSan (test_vm_actors_supervision on macOS). */
    static volatile long trace_read = 0;
    if (kqvm_take_once(&trace_read)) {
        kqvm_trace_load = getenv("KQVM_TRACE_LOAD") != NULL;
        kqvm_trace_cast = getenv("KQVM_TRACE_CAST") != NULL;
        kqvm_trace_actors = getenv("KQVM_TRACE_ACTORS") != NULL;
        kqvm_trace_gc = getenv("KQVM_TRACE_GC") != NULL;
    }
    if (!kqvm_vm_init_common(vm, cpu, prog, 1024)) return 0;
    vm->fn = &prog->fns[prog->entry];
    vm->base = vm->stack;
    vm->pc = vm->fn->code;
    memset(vm->stack, 0, (size_t)vm->fn->frame_size * sizeof(kqvm_slot_t));
    cpu->status = KQVM_STATUS_RUNNING;
    return 1;
}

int kqvm_vm_init_actor(kqvm_vm_t* vm, kqvm_cpu_t* cpu, const kqvm_prog_t* prog) {
    /* 16 calls to start, doubled as needed: the 1024 of the main VM (32 KB) cost each actor a
     * page it never used, 16 KB under macOS */
    if (!kqvm_vm_init_common(vm, cpu, prog, 16)) return 0;
    vm->fn = &vm->root_fn;
    vm->base = vm->stack;
    vm->pc = &vm->sentinel_word;
    cpu->status = KQVM_STATUS_RUNNING;
    return 1;
}

static int kqvm_vm_nested_find(kqvm_cpu_t* cpu, const char* symbol, kqvm_nested_target_t* out);
static int kqvm_vm_nested_find_in(kqvm_cpu_t* cpu, const kqvm_dynlib_t* lib, int only, const char* symbol,
                                 kqvm_nested_target_t* out);
static int kqvm_vm_nested_call(kqvm_cpu_t* cpu, uint64_t fnref, int has_self, uint64_t self_addr,
                               const kqvm_val_t* args, size_t nargs, kqvm_type_id_t ret_type, kqvm_val_t* out_ret);

static uint32_t kqvm_vm_frames_now(kqvm_cpu_t* cpu, kqvm_call_frame_t* out, uint32_t max);
static int kqvm_vm_stack_each(kqvm_cpu_t* cpu, kqvm_vm_frame_sink_t frame, kqvm_vm_value_sink_t value, void* ctx);

static int kqvm_vm_init_common(kqvm_vm_t* vm, kqvm_cpu_t* cpu, const kqvm_prog_t* prog, size_t call_cap) {
    memset(vm, 0, sizeof *vm);
    cpu->vm = vm;                                     /* the natives that run Koloq code find this VM */
    /* The runtime's hooks into this file, set by the first VM only (the program's, before any
     * message runs): an actor's VM is set up by the thread that spawns it while the other workers
     * read these -- written again at each spawn, even with the same values, they raced (TSan:
     * kqvm_vm_before_await reading kqvm_nested_call_hook). */
    if (kqvm_vm_handled_hook == NULL) {
        kqvm_nested_find_hook = kqvm_vm_nested_find;
        kqvm_nested_find_in_hook = kqvm_vm_nested_find_in;
        kqvm_nested_call_hook = kqvm_vm_nested_call;
        kqvm_vm_frames_hook = kqvm_vm_frames_now;
        kqvm_vm_stack_each_hook = kqvm_vm_stack_each;
        kqvm_vm_handled_hook = kqvm_vm_handled_signals;
    }
    /* the synthetic root of a message: one slot, the result; its code is the sentinel */
    vm->sentinel_word = KQVM_ABC(KQVM_OP_HALT, 0, 0, 0);
    vm->root_fn.code = &vm->sentinel_word;
    vm->root_fn.count = 1;
    vm->root_fn.frame_size = 1;
    vm->root_fn.return_type = KQVM_TYPE_NONE;
    vm->cpu = cpu;
    vm->prog = prog;
    kqvm_mem_t* mem = cpu->mem;
    uintptr_t lo = (uintptr_t)(mem->buf + mem->stack_base);
    uintptr_t hi = (uintptr_t)(mem->buf + mem->stack_top);
    lo = (lo + 15u) & ~(uintptr_t)15u;
    hi &= ~(uintptr_t)15u;
    if (hi <= lo + 16u * (64u + KQVM_REG_SLOTS)) {
        return 0; /* no room for a window */
    }
    /* the bottom of the region: the register slots (EXC, the parked exceptions), below the
     * frames; the top: the native stack, which the natives' arguments and reply (and the
     * runtime's helpers) grow down from -- the two never meet the registers (with the
     * registers at the top, a native's arguments would be written over them) */
    vm->regs = (kqvm_slot_t*)lo;
    memset(vm->regs, 0, KQVM_REG_SLOTS * sizeof(kqvm_slot_t));
    lo += KQVM_REG_SLOTS * sizeof(kqvm_slot_t);
    vm->stack = (kqvm_slot_t*)lo;
    vm->stack_slots = (size_t)(hi - lo) / sizeof(kqvm_slot_t);
    vm->stack_slots -= 4u;                                   /* KQVM_NATIVE_REPLY_BYTES at the top */
    vm->call_cap = call_cap;
    vm->calls = (kqvm_ci_t*)pal_alloc(vm->call_cap * sizeof(kqvm_ci_t));
    if (vm->calls == NULL) {
        return 0;
    }
    cpu->stack_walk = kqvm_vm_stack_walk;
    cpu->stack_walk_ctx = vm;
    kqvm_dynlib_load_hook = kqvm_dynlib_load_program;   /* a `.kqd` of version 2 loads through program.c */
    return 1;
}

void kqvm_vm_free(kqvm_vm_t* vm) {
    if (vm->cpu != NULL && vm->cpu->stack_walk_ctx == vm) {
        vm->cpu->stack_walk = NULL;
        vm->cpu->stack_walk_ctx = NULL;
    }
    pal_free(vm->calls);
    vm->calls = NULL;
    pal_free(vm->spawn_error);
    vm->spawn_error = NULL;
    for (size_t i = 0; i < vm->vtable_count; i++) {
        for (uint32_t s = 0; s < vm->vtables[i].secondary_count; s++) {
            pal_free(vm->vtables[i].secondaries[s].fns);
            pal_free(vm->vtables[i].secondaries[s].shifts);
            pal_free(vm->vtables[i].secondaries[s].self_types);
        }
        pal_free(vm->vtables[i].secondaries);
        pal_free(vm->vtables[i].fns);
    }
    pal_free(vm->vtables);
    vm->vtables = NULL;
    vm->vtable_count = vm->vtable_cap = 0;
}

kqvm_slot_t kqvm_vm_root_slot(const kqvm_vm_t* vm, unsigned k) {
    return vm->stack[k];
}

/* ---- values: slots <-> kqvm_val_t, memory ---------------------------------- */

/* A slot holds a float32 widened to double; kqvm_val_t holds it as a float. */
static inline kqvm_val_t kqvm_vm_val_of(const kqvm_slot_t* s) {
    return kqvm_slot_val(s);
}

static inline void kqvm_vm_slot_of(kqvm_slot_t* s, kqvm_val_t v) {
    s->tag = v.tag;
    s->aux = 0;
    if (v.tag == KQVM_TYPE_FLOAT64) s->v.f = v.as.f64;
    else if (v.tag == KQVM_TYPE_FLOAT32) s->v.f = (double)v.as.f32;
    else s->v.u = v.as.u64;
}

/* Reads the value of type `t` at `addr` into `s`; 0 when the address is not in
 * memory, or the type is a by-value composite (copied into slots apart). */
/* The variant arm whose type the tagged value is (a string constant of K[] is a string, nil
 * is the arm tag 0 of no arm); 0 when none. */
static int kqvm_vm_variant_arm_of(const kqvm_vm_t* vm, kqvm_type_id_t variant_t, const kqvm_slot_t* s, uint32_t* arm_tag) {
    const kqvm_type_desc_t* d = kqvm_rtti_get_true(vm->cpu->rtti, variant_t);
    if (d == NULL || d->kind != KQVM_TDK_VARIANT) return 0;
    uint32_t tag = s->tag == KQVM_TYPE_POOL ? KQVM_TYPE_STRING : s->tag;
    for (uint32_t i = 0; i < d->variant_arm_count; i++) {
        if (d->variant_arms[i].type_id == tag) { *arm_tag = d->variant_arms[i].tag_value; return 1; }
    }
    return 0;
}
static int kqvm_vm_is_variant_type(const kqvm_vm_t* vm, kqvm_type_id_t t) {
    if (t < KQVM_USER_TYPE_ID_START) return 0;
    const kqvm_type_desc_t* d = kqvm_rtti_get_true(vm->cpu->rtti, t);
    return d != NULL && d->kind == KQVM_TDK_VARIANT;
}
static int kqvm_vm_store_typed(kqvm_vm_t* vm, uint64_t addr, kqvm_type_id_t t, const kqvm_slot_t* s);
static inline int kqvm_vm_is_composite_tag(const kqvm_vm_t* vm, uint32_t tag);
/* The type whose width a value of type `t` takes in memory: an enum is an int32 there (RTTI lays
 * it out on 4 bytes; a user id is otherwise an 8-byte reference, and an enum field read as one
 * carried its neighbour's bytes in the high word -- `cast<int32>(e.kind)` gave INT32_MAX). */
static kqvm_type_id_t kqvm_vm_width_type(const kqvm_vm_t* vm, kqvm_type_id_t t) {
    return (t >= KQVM_USER_TYPE_ID_START && kqvm_rtti_is_enum(vm->cpu->rtti, t)) ? KQVM_TYPE_INT32 : t;
}

/* The load-time verifier bounds every slot
 * operand by its frame, but a by-value composite spans 1 + n slots, n from a type known at run
 * time; a file that tags a slot with a wide composite (`cast`) must fault, not copy past the
 * stack. Each copy of a composite into or out of slots is bounded by this VM's slot region (its
 * registers and frames, below the native stack). */
static inline int kqvm_vm_slots_room(const kqvm_vm_t* vm, const kqvm_slot_t* s, uint64_t n) {
    const kqvm_slot_t* lo = vm->regs;
    const kqvm_slot_t* hi = vm->stack + vm->stack_slots;
    return s >= lo && s <= hi && (uint64_t)(hi - s) >= n;
}
#define KQVM_PAYLOAD_SLOTS(bytes) (((uint64_t)(bytes) + 15u) / 16u)
/* `bytes` at the arena address `addr` lie in the slot region (a by-value field in a slot's payload) */
static inline int kqvm_vm_slot_bytes_room(const kqvm_vm_t* vm, uint64_t addr, uint64_t bytes) {
    uint64_t lo = (uint64_t)((const uint8_t*)vm->regs - vm->cpu->mem->buf);
    uint64_t hi = (uint64_t)((const uint8_t*)(vm->stack + vm->stack_slots) - vm->cpu->mem->buf);
    return addr >= lo && addr <= hi && hi - addr >= bytes;
}
/* `bytes` at `addr` do not straddle the end of the slot region: an address outside it (the heap,
 * a global) is not this check's; one inside must fit (a composite field of a slot's payload) */
static inline int kqvm_vm_span_ok(const kqvm_vm_t* vm, uint64_t addr, uint64_t bytes) {
    uint64_t lo = (uint64_t)((const uint8_t*)vm->regs - vm->cpu->mem->buf);
    uint64_t hi = (uint64_t)((const uint8_t*)(vm->stack + vm->stack_slots) - vm->cpu->mem->buf);
    return addr < lo || addr >= hi || hi - addr >= bytes;
}

static int kqvm_vm_load_typed(kqvm_vm_t* vm, kqvm_slot_t* s, uint64_t addr, kqvm_type_id_t t);

/* kqvm_vm_load_typed for a variant `t`, apart: what reads no variant pays nothing for it. */
#if defined(_MSC_VER)
__declspec(noinline)
#else
__attribute__((noinline))
#endif
static int kqvm_vm_load_variant(kqvm_vm_t* vm, kqvm_slot_t* s, uint64_t addr, kqvm_type_id_t t) {
    kqvm_mem_t* mem = vm->cpu->mem;
    const kqvm_type_desc_t* vd = kqvm_rtti_get_true(vm->cpu->rtti, t);
    if (vd == NULL) return 0;
    /* a variant held in memory (a module's variable): the arm's tag (u32), then the value in the arm's width; tag 0 = nil */
    if (addr == 0 || !kqvm_mem_span_in(mem->size, addr, 4u)) return 0;
    uint32_t arm_tag; memcpy(&arm_tag, kqvm_mem_ptr(mem, addr), 4);
    const kqvm_variant_arm_t* a = NULL;
    for (uint32_t k = 0; arm_tag != 0 && k < vd->variant_arm_count; k++) {
        if (vd->variant_arms[k].tag_value == arm_tag) { a = &vd->variant_arms[k]; break; }
    }
    if (a == NULL) { s->tag = KQVM_TYPE_ADDRESS; s->aux = 0; s->v.u = 0; return 1; }
    kqvm_type_id_t arm = a->type_id;
    int resolved = a->boxed_pointer != 0 && vm->cpu->rtti->facts_valid;
    if (resolved || (arm >= KQVM_USER_TYPE_ID_START && kqvm_vm_is_composite_tag(vm, kqvm_rtti_true_type_id(vm->cpu->rtti, arm)))) {
        /* a struct or a tuple the variant holds inline: a variant's slot holds it by a pointer to its bytes */
        kqvm_type_id_t arm_true = resolved ? a->boxed_type : kqvm_rtti_true_type_id(vm->cpu->rtti, arm);
        kqvm_type_id_t pt = resolved ? a->boxed_pointer : kqvm_rtti_pointer_to(vm->cpu->rtti, arm_true);
        if (pt == 0) pt = kqvm_rtti_pointer_to(vm->cpu->rtti, arm);
        uint32_t arm_size = resolved ? a->boxed_size : kqvm_rtti_type_size(vm->cpu->rtti, arm);
        if (pt == 0 || !kqvm_mem_span_in(mem->size, addr, 4u + (uint64_t)arm_size)) return 0;
        if (addr >= mem->heap_base && addr < mem->heap_base + mem->heap_used) {
            /* held in a heap object (an array's element, a field): the bytes copied into a block of
             * their own, the pointer to it. A typed pointer in a slot is an object start to the
             * collector, which writes its mark in the header it reads before it: the element's
             * own address, inside the array, had it write the mark into the elements before it.
             * The allocation may collect, never compact: the object holding `addr` is held by
             * the instruction's operand, and stays where it is. */
            size_t box = kqvm_cpu_heap_alloc(vm->cpu, arm_true, arm_size > 0 ? arm_size : 1u);
            if (box == 0) return 0;
            memcpy(mem->buf + box, mem->buf + addr + 4, arm_size);
            s->tag = pt; s->aux = 0; s->v.u = (uint64_t)box;
            return 1;
        }
        /* in a module's variable or a slot's payload: the bytes in place, no object of the heap */
        s->tag = pt; s->aux = 0; s->v.u = addr + 4;
        return 1;
    }
    return kqvm_vm_load_typed(vm, s, addr + 4, arm);
}

static int kqvm_vm_load_typed(kqvm_vm_t* vm, kqvm_slot_t* s, uint64_t addr, kqvm_type_id_t t) {
    kqvm_mem_t* mem = vm->cpu->mem;
    KQVM_MEM_ACCESS_HOOK(mem, (size_t)addr, kqvm_rtti_field_storage_size(vm->cpu->rtti, t), 0);   /* a read (a global, a field): data breakpoints (nvmdbg) */
    { int trace_load = kqvm_trace_load;
      if (trace_load && t >= KQVM_USER_TYPE_ID_START) { const kqvm_type_desc_t* d0 = kqvm_rtti_get(vm->cpu->rtti, t); const kqvm_type_desc_t* d1 = kqvm_rtti_get_true(vm->cpu->rtti, t);
          fprintf(stderr, "kqvm: load type %u at 0x%llx: kind %d parents %u -> true kind %d\n", (unsigned)t, (unsigned long long)addr, d0 ? (int)d0->kind : -1, d0 ? (unsigned)d0->parent_count : 0u, d1 ? (int)d1->kind : -1); } }
    if (kqvm_vm_is_variant_type(vm, t)) return kqvm_vm_load_variant(vm, s, addr, t);
    if (t >= KQVM_USER_TYPE_ID_START) t = kqvm_rtti_true_type_id(vm->cpu->rtti, t);   /* a typedef: its base type's width (`typedef Id int32`) */
    if (t >= KQVM_USER_TYPE_ID_START && kqvm_vm_is_composite_tag(vm, t)) {
        /* a struct or a tuple held in memory (a global): its bytes into the slot's payload slots,
         * the slot tagged with its type (so `mov d, [g]` loads a global struct) */
        uint32_t size = kqvm_rtti_type_size(vm->cpu->rtti, t);
        if (size == 0 || addr == 0 || !kqvm_mem_span_in(mem->size, addr, size)) return 0;
        if (!kqvm_vm_slots_room(vm, s, 1u + KQVM_PAYLOAD_SLOTS(size))) return 0;
        s->tag = t; s->aux = 0; s->v.u = 0;
        memcpy((uint8_t*)(s + 1), kqvm_mem_ptr(mem, addr), size);
        return 1;
    }
    kqvm_type_id_t wt = kqvm_vm_width_type(vm, t);
    size_t width = kqvm_primitive_size(wt);
    if (width == 0 || addr == 0 || !kqvm_mem_span_in(mem->size, addr, width)) return 0;
    if (t >= KQVM_USER_TYPE_ID_START && kqvm_rtti_is_value_composite(vm->cpu->rtti, t)) return 0;
    kqvm_vm_slot_of(s, kqvm_val_decode(wt, kqvm_mem_ptr(mem, addr)));   /* a global: the root's image, in an actor too */
    if (wt != t) s->tag = t;                                             /* an enum: its int32 read, the slot tagged with the enum */
    if (t == KQVM_TYPE_POOL) s->tag = KQVM_TYPE_STRING;                   /* a global typed by its string constant: a string to the natives, as a K[] entry is */
    return 1;
}

/* A global held whole in one aligned word of at most 8 bytes -- a number, a bool, a char, an
 * enum (`typedef` of one included) --: its width, else 0. Such a global is read and written by
 * one atomic access, without the globals' lock: actors that read a module constant no longer
 * queue on a lock taken for every `loadg` (a reference or a composite still takes it: its
 * import copies an object, its bytes are several words). */
static size_t kqvm_vm_global_scalar_width(const kqvm_vm_t* vm, kqvm_type_id_t t, uint64_t addr, kqvm_type_id_t* tag) {
#if KQVM_HOST_LITTLE_ENDIAN /* the format is little-endian: a word of the host is a word of the file */
    if (t >= KQVM_USER_TYPE_ID_START) {
        t = kqvm_rtti_true_type_id(vm->cpu->rtti, t);
        if (t >= KQVM_USER_TYPE_ID_START && !kqvm_rtti_is_enum(vm->cpu->rtti, t)) return 0;
    }
    *tag = t;
    kqvm_type_id_t wt = kqvm_vm_width_type(vm, t);
    if (wt > KQVM_TYPE_CHAR) return 0;
    size_t width = kqvm_primitive_size(wt);
    if (width == 0 || width > 8 || addr == 0 || (addr % width) != 0) return 0;
    if (!kqvm_mem_span_in(vm->cpu->mem->size, addr, width)) return 0;
    return width;
#else
    (void)vm; (void)t; (void)addr; (void)tag;
    return 0;
#endif
}

/* One access to a scalar global, whole and without a lock: acquiring loads and releasing
 * stores where the compiler has __atomic_*; under MSVC (which has none) its interlocked
 * intrinsics, atomic on x64 and ARM64 alike, where a volatile access would not order on ARM64. */
#if defined(_MSC_VER)
#include <intrin.h>
#define KQVM_GLOBAL_LOAD8(p) ((uint8_t)_InterlockedCompareExchange8((volatile char*)(void*)(p), 0, 0))
#define KQVM_GLOBAL_LOAD16(p) ((uint16_t)_InterlockedCompareExchange16((volatile short*)(void*)(p), 0, 0))
#define KQVM_GLOBAL_LOAD32(p) ((uint32_t)_InterlockedCompareExchange((volatile long*)(void*)(p), 0, 0))
#define KQVM_GLOBAL_LOAD64(p) ((uint64_t)_InterlockedCompareExchange64((volatile __int64*)(void*)(p), 0, 0))
#define KQVM_GLOBAL_STORE8(p, v) ((void)_InterlockedExchange8((volatile char*)(void*)(p), (char)(v)))
#define KQVM_GLOBAL_STORE16(p, v) ((void)_InterlockedExchange16((volatile short*)(void*)(p), (short)(v)))
#define KQVM_GLOBAL_STORE32(p, v) ((void)_InterlockedExchange((volatile long*)(void*)(p), (long)(v)))
#define KQVM_GLOBAL_STORE64(p, v) ((void)_InterlockedExchange64((volatile __int64*)(void*)(p), (__int64)(v)))
#else
#define KQVM_GLOBAL_LOAD8(p) __atomic_load_n((uint8_t*)(void*)(p), __ATOMIC_ACQUIRE)
#define KQVM_GLOBAL_LOAD16(p) __atomic_load_n((uint16_t*)(void*)(p), __ATOMIC_ACQUIRE)
#define KQVM_GLOBAL_LOAD32(p) __atomic_load_n((uint32_t*)(void*)(p), __ATOMIC_ACQUIRE)
#define KQVM_GLOBAL_LOAD64(p) __atomic_load_n((uint64_t*)(void*)(p), __ATOMIC_ACQUIRE)
#define KQVM_GLOBAL_STORE8(p, v) __atomic_store_n((uint8_t*)(void*)(p), (uint8_t)(v), __ATOMIC_RELEASE)
#define KQVM_GLOBAL_STORE16(p, v) __atomic_store_n((uint16_t*)(void*)(p), (uint16_t)(v), __ATOMIC_RELEASE)
#define KQVM_GLOBAL_STORE32(p, v) __atomic_store_n((uint32_t*)(void*)(p), (uint32_t)(v), __ATOMIC_RELEASE)
#define KQVM_GLOBAL_STORE64(p, v) __atomic_store_n((uint64_t*)(void*)(p), (uint64_t)(v), __ATOMIC_RELEASE)
#endif

/* `loadg` of a scalar global (kqvm_vm_global_scalar_width): one acquiring load. */
static void kqvm_vm_load_scalar_global(kqvm_vm_t* vm, kqvm_slot_t* s, uint64_t addr, kqvm_type_id_t t, size_t width) {
    kqvm_mem_t* mem = vm->cpu->mem;
    KQVM_MEM_ACCESS_HOOK(mem, (size_t)addr, width, 0);
    uint8_t* p = kqvm_mem_ptr(mem, addr);
    uint8_t bytes[8] = {0};
    switch (width) {
        case 1: { uint8_t v = KQVM_GLOBAL_LOAD8(p); memcpy(bytes, &v, 1); break; }
        case 2: { uint16_t v = KQVM_GLOBAL_LOAD16(p); memcpy(bytes, &v, 2); break; }
        case 4: { uint32_t v = KQVM_GLOBAL_LOAD32(p); memcpy(bytes, &v, 4); break; }
        default: { uint64_t v = KQVM_GLOBAL_LOAD64(p); memcpy(bytes, &v, 8); break; }
    }
    kqvm_type_id_t wt = kqvm_vm_width_type(vm, t);
    kqvm_vm_slot_of(s, kqvm_val_decode(wt, bytes));
    if (wt != t) s->tag = t;                                             /* an enum: its int32 read, the slot tagged with the enum */
}

/* `storeg` of a scalar global from a slot of the same family (an integer into an integer, a float
 * into a float): one releasing store; 0 when the slot needs the conversion of kqvm_vm_store_typed. */
static int kqvm_vm_store_scalar_global(kqvm_vm_t* vm, uint64_t addr, kqvm_type_id_t t, size_t width, const kqvm_slot_t* s) {
    kqvm_type_id_t wt = kqvm_vm_width_type(vm, t);
    int field_float = wt == KQVM_TYPE_FLOAT32 || wt == KQVM_TYPE_FLOAT64;
    int slot_float = s->tag == KQVM_TYPE_FLOAT32 || s->tag == KQVM_TYPE_FLOAT64;
    if (field_float != slot_float) return 0;
    kqvm_mem_t* mem = vm->cpu->mem;
    KQVM_MEM_ACCESS_HOOK(mem, (size_t)addr, width, 1);
    uint8_t* p = kqvm_mem_ptr(mem, addr);
    if (wt == KQVM_TYPE_FLOAT64) {
        double d = s->v.f; uint64_t v; memcpy(&v, &d, 8);
        KQVM_GLOBAL_STORE64(p, v);
    } else if (wt == KQVM_TYPE_FLOAT32) {
        float f = (float)s->v.f; uint32_t v; memcpy(&v, &f, 4);
        KQVM_GLOBAL_STORE32(p, v);
    } else if (width == 8) {
        KQVM_GLOBAL_STORE64(p, s->v.u);
    } else if (width == 4) {
        KQVM_GLOBAL_STORE32(p, s->v.u);
    } else if (width == 2) {
        KQVM_GLOBAL_STORE16(p, s->v.u);
    } else {
        KQVM_GLOBAL_STORE8(p, s->v.u);
    }
    return 1;
}

static int kqvm_vm_store_typed(kqvm_vm_t* vm, uint64_t addr, kqvm_type_id_t t, const kqvm_slot_t* s) {
    kqvm_mem_t* mem = vm->cpu->mem;
    /* a primitive field or element straight from the slot -- the bytes the path below
     * writes through kqvm_val_encode, which gcc does not inline (16.6 % of cmp_class under
     * Linux). An integer of the slot into an integer field: its low `width` bytes; a float into a
     * float field: the slot's double at the field's width. A float into an integer field or the
     * reverse takes the path below, unchanged. */
#if KQVM_HOST_LITTLE_ENDIAN /* the format is little-endian: the host order is its order */
    if (t <= KQVM_TYPE_OBJREF) {
        int field_float = t == KQVM_TYPE_FLOAT32 || t == KQVM_TYPE_FLOAT64;
        int slot_float = s->tag == KQVM_TYPE_FLOAT32 || s->tag == KQVM_TYPE_FLOAT64;
        size_t width = kqvm_primitive_size(t);
        if (field_float == slot_float && width != 0) {
            if (addr == 0 || !kqvm_mem_span_in(mem->size, addr, width)) return 0;
            uint8_t* dst = kqvm_mem_ptr(mem, addr);
            if (t == KQVM_TYPE_FLOAT64) {
                double d = s->v.f;
                memcpy(dst, &d, 8);
            } else if (t == KQVM_TYPE_FLOAT32) {
                float f = (float)s->v.f;
                memcpy(dst, &f, 4);
            } else if (width == 8) {
                uint64_t u = s->v.u;
                memcpy(dst, &u, 8);
            } else if (width == 4) {
                uint32_t u = (uint32_t)s->v.u;
                memcpy(dst, &u, 4);
            } else if (width == 2) {
                uint16_t u = (uint16_t)s->v.u;
                memcpy(dst, &u, 2);
            } else {
                *dst = (uint8_t)s->v.u;
            }
            return 1;
        }
    }
#endif
    if (kqvm_vm_is_variant_type(vm, t)) {
        if (addr == 0 || !kqvm_mem_span_in(mem->size, addr, 4u)) return 0;
        uint32_t arm_tag = 0;
        if (s->v.u == 0 && (s->tag == KQVM_TYPE_ADDRESS || s->tag == KQVM_SLOT_EMPTY || kqvm_vm_is_variant_type(vm, (kqvm_type_id_t)s->tag))) {
            memcpy(kqvm_mem_ptr(mem, addr), &arm_tag, 4); return 1;                /* nil: untyped, an empty slot, or a `null` constant typed by the variant */
        }
        if (s->tag >= KQVM_USER_TYPE_ID_START && !kqvm_vm_is_variant_type(vm, (kqvm_type_id_t)s->tag)) {
            /* a struct or a tuple held by its pointer (the generator's box, a load above): its bytes inline */
            const kqvm_type_desc_t* pd = kqvm_rtti_get(vm->cpu->rtti, (kqvm_type_id_t)s->tag);
            if (pd != NULL && pd->kind == KQVM_TDK_POINTER) {
                kqvm_type_id_t elem = kqvm_rtti_true_type_id(vm->cpu->rtti, pd->element_type_id);
                if (kqvm_vm_is_composite_tag(vm, elem)) {
                    kqvm_slot_t as_arm = *s; as_arm.tag = elem;
                    uint32_t at = 0;
                    if (!kqvm_vm_variant_arm_of(vm, t, &as_arm, &at)) return 0;
                    uint32_t w = kqvm_rtti_type_size(vm->cpu->rtti, elem);
                    if (s->v.u == 0 || !kqvm_mem_span_in(mem->size, s->v.u, w) || !kqvm_mem_span_in(mem->size, addr, 4u + (uint64_t)w)) return 0;
                    memmove(kqvm_mem_ptr(mem, addr + 4), kqvm_mem_ptr(mem, s->v.u), w);
                    memcpy(kqvm_mem_ptr(mem, addr), &at, 4);
                    return 1;
                }
            }
        }
        if (!kqvm_vm_variant_arm_of(vm, t, s, &arm_tag)) {
            int trace_store = kqvm_trace_load;
            if (trace_store) fprintf(stderr, "kqvm: store into variant type %u at 0x%llx: no arm for a slot tagged %u (value 0x%llx)\n", (unsigned)t, (unsigned long long)addr, (unsigned)s->tag, (unsigned long long)s->v.u);
            return 0;
        }
        kqvm_type_id_t arm;
        if (!kqvm_rtti_variant_type_by_tag(vm->cpu->rtti, kqvm_rtti_true_type_id(vm->cpu->rtti, t), arm_tag, &arm)) return 0;
        if (!kqvm_vm_store_typed(vm, addr + 4, arm, s)) return 0;
        memcpy(kqvm_mem_ptr(mem, addr), &arm_tag, 4);
        { int trace_vs = kqvm_trace_load;
          if (trace_vs) fprintf(stderr, "kqvm: variant %u stored at 0x%llx: arm %u (slot tagged %u, value 0x%llx)\n", (unsigned)t, (unsigned long long)addr, (unsigned)arm_tag, (unsigned)s->tag, (unsigned long long)s->v.u); }
        return 1;
    }
    if (t >= KQVM_USER_TYPE_ID_START) t = kqvm_rtti_true_type_id(vm->cpu->rtti, t);   /* a typedef: its base type's width */
    if (t >= KQVM_USER_TYPE_ID_START && kqvm_vm_is_composite_tag(vm, t)) {
        /* a struct or a tuple of the same type: its payload slots' bytes into memory */
        uint32_t size = kqvm_rtti_type_size(vm->cpu->rtti, t);
        if (size == 0 || addr == 0 || !kqvm_mem_span_in(mem->size, addr, size)) return 0;
        if ((kqvm_type_id_t)s->tag != t) return 0;
        if (!kqvm_vm_slots_room(vm, s, 1u + KQVM_PAYLOAD_SLOTS(size))) return 0;
        memcpy(kqvm_mem_ptr(mem, addr), (const uint8_t*)(s + 1), size);
        return 1;
    }
    t = kqvm_vm_width_type(vm, t);                                       /* an enum: stored as its int32 (4 bytes, as RTTI lays it out) */
    size_t width = kqvm_primitive_size(t);
    if (width == 0 || addr == 0 || !kqvm_mem_span_in(mem->size, addr, width)) return 0;
    if (t >= KQVM_USER_TYPE_ID_START && kqvm_rtti_is_value_composite(vm->cpu->rtti, t)) return 0;
    kqvm_val_t v = kqvm_vm_val_of(s);
    /* a float of the other width: the slot holds a double either way, re-encoded at the field's width */
    if (t == KQVM_TYPE_FLOAT64 && s->tag == KQVM_TYPE_FLOAT32) v.as.f64 = s->v.f;
    else if (t == KQVM_TYPE_FLOAT32 && s->tag == KQVM_TYPE_FLOAT64) v.as.f32 = (float)s->v.f;
    v.tag = t; /* stored in the field's width, whatever the slot's exact tag */
    kqvm_val_encode(v, kqvm_mem_ptr(mem, addr));
    return 1;
}

/* The address, in cpu->mem, of a slot's payload: the slots live in the stack
 * region of that memory, so a by-value composite's fields have addresses. */
static inline uint64_t kqvm_vm_slot_addr(const kqvm_vm_t* vm, const kqvm_slot_t* s) {
    return (uint64_t)((const uint8_t*)s - vm->cpu->mem->buf);
}

/* Strings compare by content (spec 5.5) when both operands are strings. */
static inline int kqvm_vm_is_composite_tag(const kqvm_vm_t* vm, uint32_t tag);
static int kqvm_vm_ref_equal(kqvm_vm_t* vm, const kqvm_slot_t* a, const kqvm_slot_t* b) {
    /* a string constant of K[] keeps its POOL tag: a string all the same */
    if ((a->tag == KQVM_TYPE_STRING || a->tag == KQVM_TYPE_POOL) && (b->tag == KQVM_TYPE_STRING || b->tag == KQVM_TYPE_POOL)) {
        if (a->v.u == b->v.u) return 1;
        if (a->v.u == 0 || b->v.u == 0) return 0;
        uint32_t la, lb;
        const uint8_t* pa = kqvm_string_bytes(vm->cpu->mem, a->v.u, &la);
        const uint8_t* pb = kqvm_string_bytes(vm->cpu->mem, b->v.u, &lb);
        return pa != NULL && pb != NULL && la == lb && memcmp(pa, pb, la) == 0;
    }
    if (a->v.u == b->v.u) return 1;
    /* model B: two views, or a view and its object, are the same object (equal addresses first: the common case) */
    if (a->v.u != 0 && b->v.u != 0 && a->tag >= KQVM_USER_TYPE_ID_START && b->tag >= KQVM_USER_TYPE_ID_START &&
        !kqvm_vm_is_composite_tag(vm, a->tag) && !kqvm_vm_is_composite_tag(vm, b->tag)) {
        uint64_t sa, sb;
        return kqvm_heap_object_start(vm->cpu->mem, a->v.u, &sa) && kqvm_heap_object_start(vm->cpu->mem, b->v.u, &sb) && sa == sb;
    }
    return 0;
}

/* -1, 0, 1 by code points: for UTF-8 the byte order is the code point order. */
static int kqvm_vm_str_cmp(kqvm_vm_t* vm, const kqvm_slot_t* a, const kqvm_slot_t* b, int* ok) {
    uint32_t la, lb;
    const uint8_t* pa = kqvm_string_bytes(vm->cpu->mem, a->v.u, &la);
    const uint8_t* pb = kqvm_string_bytes(vm->cpu->mem, b->v.u, &lb);
    if (pa == NULL || pb == NULL) { *ok = 0; return 0; }
    *ok = 1;
    uint32_t n = la < lb ? la : lb;
    int c = memcmp(pa, pb, n);
    if (c != 0) return c < 0 ? -1 : 1;
    return la == lb ? 0 : (la < lb ? -1 : 1);
}

/* ---- composites by value ---------------------------------------------------
 * A by-value composite in slots is its tag slot followed by ceil(width / 16)
 * payload slots holding its bytes as the heap lays them out -- raw bytes, no tag
 * of their own: the collector learns their extent from the locals table (design
 * part 3, R3). The tag slot's tag is the composite's type: `ssetf` sets it (the
 * fields table knows the owner type), so a local written field by field is a
 * complete composite for `move`, `push`, `seti` and `ret`. */
static inline uint32_t kqvm_vm_composite_slots(const kqvm_vm_t* vm, kqvm_type_id_t t) {
    return (kqvm_rtti_type_size(vm->cpu->rtti, t) + 15u) / 16u;
}

static inline int kqvm_vm_is_composite_tag(const kqvm_vm_t* vm, uint32_t tag) {
    if (tag < KQVM_USER_TYPE_ID_START || tag == KQVM_SLOT_CONTINUED || !kqvm_rtti_is_value_composite(vm->cpu->rtti, (kqvm_type_id_t)tag)) return 0;
    /* a variant is a by-value composite in memory ([arm tag][value]: kqvm_vm_load_typed and
     * kqvm_vm_store_typed convert it) but lives in a slot as its arm's value, tagged by the arm:
     * copied as a composite, an array element or a field of a variant type reached the slot as
     * [its bytes] tagged with the variant (`cast<string>(arr[0])` refused) */
    const kqvm_type_desc_t* d = kqvm_rtti_get_true(vm->cpu->rtti, (kqvm_type_id_t)tag);
    return d == NULL || d->kind != KQVM_TDK_VARIANT;
}

/* Whether a slot tagged `tag` may hold an array (`aown`): an array type, or an untyped address; not a
 * number, a string, a struct or an object. */
static inline int kqvm_vm_may_hold_array(const kqvm_vm_t* vm, uint32_t tag) {
    if (tag == KQVM_TYPE_ADDRESS) return 1;
    if (tag < KQVM_USER_TYPE_ID_START || tag == KQVM_SLOT_CONTINUED) return 0;
    const kqvm_type_desc_t* d = kqvm_rtti_get_true(vm->cpu->rtti, (kqvm_type_id_t)tag);
    return d != NULL && d->kind == KQVM_TDK_ARRAY;
}

/* Copies the composite of type `t` whose bytes are at `src` into the slots at `d`; 0 (nothing
 * written) when its 1 + n slots do not fit in the slot region (V1b). */
int kqvm_vm_composite_to_slots(const kqvm_vm_t* vm, kqvm_slot_t* d, kqvm_type_id_t t, const uint8_t* src) {
    uint32_t width = kqvm_rtti_type_size(vm->cpu->rtti, t);
    uint32_t n = (width + 15u) / 16u;
    if (!kqvm_vm_slots_room(vm, d, 1u + (uint64_t)n)) return 0;
    d->tag = t; d->aux = 0; d->v.u = 0;
    memset(d + 1, 0, (size_t)n * sizeof(kqvm_slot_t));
    memcpy((uint8_t*)(d + 1), src, width);
    return 1;
}

/* ---- virtual methods -------------------------------------------------------
 * kqvm's vtable of a class is an array of function INDEXES (one per virtual
 * slot, in kqvm_rtti_virtual_method_slots' order), built once per class from the
 * RTTI as kqvm_cpu_get_or_build_vtable builds the CPU's one of code addresses:
 * the implementing class is resolved, the function "Class@method" found by name
 * in the program's functions table. The table lives in C memory (vm->vtables):
 * a heap vtable would need rooting across collections, as the CPU roots its
 * vtable cache; the object's first 8 bytes hold the table's index + 1, shifted left
 * by one (KQVM_VTABLE_WORD: even, so that bit 0 tells a view's hidden word from
 * it -- model B, rtti.h). UINT32_MAX in a slot: no implementation. */
/* The module of `fn`: its own, or the VM's program for a function without one. */
static inline const kqvm_prog_t* kqvm_vm_module_of(const kqvm_vm_t* vm, const kqvm_fn_t* fn) {
    return fn->module != NULL ? fn->module : vm->prog;
}

/* Module `id` (not 0) of the VM's program: of its module list, or of the dynamic
 * library registry (a version 2 library's program); NULL when there is none. */
static const kqvm_prog_t* kqvm_vm_module_by_id(const kqvm_vm_t* vm, uint32_t id) {
    if (vm->prog->modules != NULL) {
        return id < vm->prog->module_count ? vm->prog->modules[id] : NULL;
    }
    if (vm->prog->dynlibs != NULL) {
        const kqvm_dynlib_t* lib = kqvm_dynlib_by_id(vm->prog->dynlibs, id);
        return lib != NULL && lib->prog != NULL ? &lib->prog->prog : NULL;
    }
    return NULL;
}

const kqvm_fn_t* kqvm_vm_resolve_fnref(const kqvm_vm_t* vm, uint64_t ref) {
    if ((ref & KQVM_FNREF_BIT) == 0) return NULL;                       /* nil, or not a reference */
    uint32_t id = KQVM_FNREF_MODULE(ref), idx = KQVM_FNREF_INDEX(ref);
    const kqvm_prog_t* module = vm->prog;
    if (id != 0) {
        module = kqvm_vm_module_by_id(vm, id);
    }
    if (module == NULL || idx >= module->fn_count) return NULL;
    return &module->fns[idx];
}

uint64_t kqvm_vm_fnref_of(const kqvm_vm_t* vm, const kqvm_fn_t* fn) {
    const kqvm_prog_t* module = kqvm_vm_module_of(vm, fn);
    return KQVM_FNREF(module->id, (uint32_t)(fn - module->fns));
}

/* The function named `symbol` ("Class@method"): the program's, then each loaded module's. */
static const kqvm_fn_t* kqvm_vm_find_fn_in(const kqvm_rtti_table_t* rt, const kqvm_prog_t* module, const char* symbol) {
    if (module == NULL) return NULL;
    const kqvm_rtti_table_t* names = module->rtti != NULL ? module->rtti : rt;
    for (uint32_t f = 0; f < module->fn_count; f++) {
        const char* name = kqvm_rtti_string(names, module->fns[f].name_idx);
        if (name != NULL && strcmp(name, symbol) == 0) return &module->fns[f];
    }
    return NULL;
}

static const kqvm_fn_t* kqvm_vm_find_fn(const kqvm_vm_t* vm, const char* symbol) {
    const kqvm_fn_t* f = kqvm_vm_find_fn_in(vm->cpu->rtti, vm->prog, symbol);
    for (uint32_t m = 1; f == NULL && vm->prog->modules != NULL && m < vm->prog->module_count; m++) {
        f = kqvm_vm_find_fn_in(vm->cpu->rtti, vm->prog->modules[m], symbol);
    }
    if (f == NULL && vm->prog->modules == NULL && vm->prog->dynlibs != NULL) {
        const kqvm_dynlib_view_t* v = kqvm_dynlib_loaded(vm->prog->dynlibs);
        for (size_t i = 0; f == NULL && v != NULL && i < v->count; i++) {
            if (v->libs[i]->prog != NULL) f = kqvm_vm_find_fn_in(vm->cpu->rtti, &v->libs[i]->prog->prog, symbol);
        }
    }
    return f;
}

const kqvm_fn_t* kqvm_vm_function_named(const kqvm_vm_t* vm, const char* symbol) {
    return kqvm_vm_find_fn(vm, symbol);
}

const char* kqvm_vm_lay_frames(kqvm_vm_t* vm, const kqvm_vm_resume_frame_t* frames, uint32_t count) {
    if (count == 0) return "no frame";
    if ((size_t)count + 1u > vm->call_cap) return "more frames than the actor's call stack holds";
    for (uint32_t i = 0; i < count; i++) {
        const kqvm_vm_resume_frame_t* f = &frames[i];
        if (f->fn == NULL || f->fn->code == NULL) return "a frame of no function";
        if (f->word >= f->fn->count) return "a frame past the end of its function";
        if ((size_t)f->base + f->fn->frame_size > vm->stack_slots || f->base == 0) return "a frame outside the actor's stack";
        if (i + 1 < count && (f->ret_slot > 0xFFu || frames[i + 1].base <= f->base)) {
            return "a frame whose call does not return into it";
        }
    }
    /* the message's synthetic root, its result in slot 0 */
    vm->depth = 0;
    kqvm_ci_t* root = &vm->calls[vm->depth++];
    root->ret_pc = &vm->sentinel_word;
    root->base = vm->stack;
    root->fn = &vm->root_fn;
    root->ret_slot = 0;
    vm->stack[0].tag = KQVM_SLOT_EMPTY; vm->stack[0].v.u = 0;
    for (uint32_t i = 0; i + 1 < count; i++) {
        kqvm_ci_t* ci = &vm->calls[vm->depth++];
        ci->fn = frames[i].fn;
        ci->base = vm->stack + frames[i].base;
        ci->ret_pc = frames[i].fn->code + frames[i].word;
        ci->ret_slot = (uint16_t)frames[i].ret_slot;
    }
    const kqvm_vm_resume_frame_t* top = &frames[count - 1];
    vm->fn = top->fn;
    vm->base = vm->stack + top->base;
    vm->pc = top->fn->code + top->word;
    vm->wait_pc = vm->pc;
    return NULL;
}

/* `symbol` searched in the load `lib` first -- or there alone with `only` -- then as
 * kqvm_vm_find_fn searches. Two versions of one module loaded together define classes of one
 * name: a class's methods are those of the load that defines it. */
static const kqvm_fn_t* kqvm_vm_find_fn_scoped(const kqvm_vm_t* vm, const kqvm_dynlib_t* lib, int only, const char* symbol) {
    if (lib != NULL && lib->prog != NULL) {
        const kqvm_fn_t* f = kqvm_vm_find_fn_in(vm->cpu->rtti, &lib->prog->prog, symbol);
        if (f != NULL || only) return f;
    } else if (only) {
        return NULL;
    }
    return kqvm_vm_find_fn(vm, symbol);
}

/* A method `symbol` ("Class@m") of the class `cls`: searched first in the load that defines it. */
static const kqvm_fn_t* kqvm_vm_find_method(const kqvm_vm_t* vm, kqvm_type_id_t cls, const char* symbol) {
    const kqvm_dynlib_t* owner = vm->prog != NULL ? kqvm_dynlib_owner_of(vm->prog->dynlibs, cls) : NULL;
    return kqvm_vm_find_fn_scoped(vm, owner, 0, symbol);
}

/* ---- nested calls from a native (lang.reflect, an FFI callback) ---- */
static int kqvm_vm_grow_calls(kqvm_vm_t* vm);

/* The function `symbol` names ("Class@method_<sig>", a free function's name): its reference, the
 * types of its parameter records (`self` first for a method) and its result type. */
static int kqvm_vm_nested_find_in(kqvm_cpu_t* cpu, const kqvm_dynlib_t* lib, int only, const char* symbol,
                                 kqvm_nested_target_t* out) {
    kqvm_vm_t* vm = (kqvm_vm_t*)cpu->vm;
    if (vm == NULL || symbol == NULL || out == NULL) return 0;
    const kqvm_fn_t* fn = kqvm_vm_find_fn_scoped(vm, lib, only, symbol);
    if (fn == NULL) return 0;
    memset(out, 0, sizeof *out);
    out->fnref = kqvm_vm_fnref_of(vm, fn);
    out->param_count = fn->params;
    for (uint32_t i = 0; i < fn->params && i < fn->local_count && i < KQVM_NESTED_MAX_PARAMS; i++) {
        out->param_types[i] = fn->locals[i].type_id;
    }
    out->return_type = fn->return_type;
    return 1;
}

static int kqvm_vm_nested_find(kqvm_cpu_t* cpu, const char* symbol, kqvm_nested_target_t* out) {
    return kqvm_vm_nested_find_in(cpu, NULL, 0, symbol, out);
}

/* Runs `fnref` synchronously inside the native that asks: a window above the frame the native
 * was called from (`vm->base`/`vm->fn` are current: the call site synced them), a callinfo entry
 * whose return lands on the sentinel (the form of a message), `self` then the arguments in the
 * window, the loop until the return. The result is the slot below the window. An exception the
 * callee does not catch leaves the CPU faulted with it as uncaught: the native fails, and the
 * native's own call site raises it through the caller's tries (kqvm_vm_reraise_uncaught). */
static int kqvm_vm_nested_call(kqvm_cpu_t* cpu, uint64_t fnref, int has_self, uint64_t self_addr,
                               const kqvm_val_t* args, size_t nargs, kqvm_type_id_t ret_type, kqvm_val_t* out_ret) {
    kqvm_vm_t* vm = (kqvm_vm_t*)cpu->vm;
    if (out_ret != NULL) *out_ret = kqvm_val_none();
    if (vm == NULL || vm->fn == NULL || vm->base == NULL) return 0;
    const kqvm_fn_t* fn = kqvm_vm_resolve_fnref(vm, fnref);
    if (fn == NULL) return 0;
    kqvm_slot_t* top = vm->base + vm->fn->frame_size;
    kqvm_slot_t* stack_end = vm->stack + vm->stack_slots;
    if (top + 1 + fn->frame_size > stack_end) return 0;
    if (vm->depth == vm->call_cap && !kqvm_vm_grow_calls(vm)) return 0;
    kqvm_slot_t* saved_base = vm->base;
    const kqvm_fn_t* saved_fn = vm->fn;
    const uint32_t* saved_pc = vm->pc;
    int saved_done = vm->message_done;
    uint32_t saved_depth = (uint32_t)vm->depth;
    uint64_t saved_native_sp = vm->native_sp;
    /* kqvm_vm_run below sets rest_sp to where the nested run starts: the native that asked goes
     * on after it, and the collector's native-stack range [SP, rest_sp) must be the outer run's again */
    uint64_t saved_rest_sp = vm->rest_sp;
    kqvm_ci_t* ci = &vm->calls[vm->depth++];
    ci->ret_pc = &vm->sentinel_word;
    ci->base = saved_base;
    ci->fn = saved_fn;
    ci->ret_slot = (uint16_t)(top - saved_base);
    top[0].tag = KQVM_SLOT_EMPTY; top[0].aux = 0; top[0].v.u = 0;
    kqvm_slot_t* base = top + 1;
    memset(base, 0, (size_t)fn->frame_size * sizeof(kqvm_slot_t));
    uint32_t k = 0;
    if (has_self) { base[k].tag = KQVM_TYPE_ADDRESS; base[k].v.u = self_addr; k++; }
    for (size_t i = 0; i < nargs && k < fn->frame_size; i++) {
        kqvm_val_t v = args[i];
        if (v.tag >= KQVM_USER_TYPE_ID_START && kqvm_rtti_is_value_composite(cpu->rtti, v.tag) &&
            !kqvm_vm_is_variant_type(vm, v.tag)) {
            uint32_t slots = kqvm_vm_composite_slots(vm, v.tag);
            if (k + 1u + slots > fn->frame_size || v.as.u64 == 0 || !kqvm_mem_span_in(cpu->mem->size, v.as.u64, kqvm_rtti_type_size(cpu->rtti, v.tag))) break;
            if (!kqvm_vm_composite_to_slots(vm, &base[k], v.tag, kqvm_obj_at(cpu->mem, v.as.u64))) break;
            k += 1u + slots;
            continue;
        }
        kqvm_vm_slot_of(&base[k], v);
        k++;
    }
    /* native_sp stays the asking native's: the collector walks its arguments during the run */
    vm->base = base; vm->fn = fn; vm->pc = fn->code; vm->message_done = 0;
    cpu->nested_call_depth++;
    while (!vm->message_done && cpu->status == KQVM_STATUS_RUNNING) {
        kqvm_vm_run(vm, 0);
    }
    cpu->nested_call_depth--;
    int ok = vm->message_done && cpu->status == KQVM_STATUS_RUNNING;
    if (ok && out_ret != NULL && ret_type != 0 && ret_type != KQVM_TYPE_NONE) {
        if (kqvm_vm_is_composite_tag(vm, top[0].tag)) {
            /* a struct or a tuple: its bytes in a block of the heap, the value by its address */
            kqvm_type_id_t ct = (kqvm_type_id_t)top[0].tag;
            uint32_t size = kqvm_rtti_type_size(cpu->rtti, ct);
            uint64_t blk = size != 0 ? (uint64_t)kqvm_cpu_heap_alloc(cpu, ct, size) : 0;
            if (blk == 0) ok = 0;
            else { memcpy(cpu->mem->buf + blk, (const uint8_t*)(top + 1), size); *out_ret = kqvm_val_address(ct, blk); }
        } else {
            *out_ret = kqvm_vm_val_of(&top[0]);
        }
    }
    vm->base = saved_base; vm->fn = saved_fn; vm->pc = saved_pc;
    vm->message_done = saved_done; vm->depth = saved_depth; vm->native_sp = saved_native_sp;
    vm->rest_sp = saved_rest_sp;
    return ok;
}

/* The index + 1 of `class_id`'s table in vm->vtables, built on first use; 0 on failure. */
/* The vtable word of the object at `addr`, as this VM reads it: the word written by
 * `newobj`, or, for an object that came from another heap (a message's argument, a
 * reply, a transferred exception: the copier clears the word, each VM numbers its
 * tables in its own order), the word of its class read off its header, written back.
 * 0 when the object has no class. */
uint64_t kqvm_vm_object_vtable_word(kqvm_vm_t* vm, uint64_t addr) {
    kqvm_cpu_t* cpu = vm->cpu;
    if (addr == 0 || !kqvm_mem_span_in(cpu->mem->size, addr, 8u)) return 0;
    uint64_t word; memcpy(&word, kqvm_obj_at(cpu->mem, addr), 8);
    if (word != 0) return word;
    kqvm_type_id_t t;
    if (!kqvm_heap_object_type_at(cpu->mem, addr, &t)) return 0;
    const kqvm_type_desc_t* d = kqvm_rtti_get(cpu->rtti, t);
    if (d == NULL || d->kind != KQVM_TDK_CLASS) return 0;
    word = KQVM_VTABLE_WORD(kqvm_vm_vtable_index(vm, t));
    /* kept in the object for the next call -- not in a shared (frozen) one, below heap_base: it is
     * sealed, and each VM numbers its tables in its own order */
    if (word != 0 && addr >= (uint64_t)cpu->mem->heap_base) memcpy(cpu->mem->buf + addr, &word, 8);
    return word;
}

/* A reply the engine delivered as a register value (kqvm_actor_open_reply_reg): a struct or a
 * tuple is the fresh copy the transfer made on this heap, carried by its address and tagged
 * `pointer<T>` (or T itself when the program registers no pointer): its bytes into the
 * destination slot's payload, as the caller reserved it (a slot holds the composite). */
void kqvm_vm_reply_to_slot(kqvm_vm_t* vm, kqvm_slot_t* d) {
    kqvm_cpu_t* cpu = vm->cpu;
    kqvm_type_id_t t = (kqvm_type_id_t)d->tag;
    if (t < KQVM_USER_TYPE_ID_START || d->v.u == 0) return;
    const kqvm_type_desc_t* desc = kqvm_rtti_get(cpu->rtti, t);
    if (desc != NULL && desc->kind == KQVM_TDK_POINTER) t = desc->element_type_id;
    if (!kqvm_rtti_is_value_composite(cpu->rtti, t)) return;
    uint64_t addr = d->v.u;
    /* a frozen value crosses as itself, never as a fresh copy (a map is a pointer to its header) */
    if (cpu->mem->globals != NULL && kqvm_frozen_contains(cpu->mem->globals->frozen, addr)) return;
    if (!kqvm_mem_span_in(cpu->mem->size, addr, kqvm_rtti_type_size(cpu->rtti, t))) return;
    (void)kqvm_vm_composite_to_slots(vm, d, t, kqvm_obj_at(cpu->mem, addr));   /* a destination that does not fit keeps the reference */
}

/* The options of actor_spawn_with in `slot`: an array of strings by pairs, a word and its
 * value (`pool`, `name`). 0 for anything else, an odd count or a word this VM does not know. */
static int kqvm_vm_spawn_options(kqvm_vm_t* vm, const kqvm_slot_t* slot, const uint8_t** pool, uint32_t* pool_len,
                                const uint8_t** name, uint32_t* name_len) {
    kqvm_cpu_t* cpu = vm->cpu;
    kqvm_array_view_t view;
    if (slot->v.u == 0 || !kqvm_array_load(cpu, slot->v.u, &view) || view.size % 2 != 0 || view.elem_size != 8) return 0;
    for (uint32_t i = 0; i < view.size; i += 2) {
        uint64_t word_addr, value_addr;
        memcpy(&word_addr, kqvm_mem_ptr(cpu->mem, view.elements_off + (uint64_t)i * 8u), 8);
        memcpy(&value_addr, kqvm_mem_ptr(cpu->mem, view.elements_off + (uint64_t)(i + 1) * 8u), 8);
        uint32_t wl, vl;
        const uint8_t* word = kqvm_string_bytes(cpu->mem, word_addr, &wl);
        const uint8_t* value = kqvm_string_bytes(cpu->mem, value_addr, &vl);
        if (word == NULL || value == NULL) return 0;
        if (wl == 4 && memcmp(word, "pool", 4) == 0) { *pool = value; *pool_len = vl; }
        else if (wl == 4 && memcmp(word, "name", 4) == 0) { *name = value; *name_len = vl; }
        else return 0;
    }
    return 1;
}

static void kqvm_vm_vtable_drop(kqvm_vm_vtable_t* t) {
    for (uint32_t s = 0; s < t->secondary_count; s++) {
        pal_free(t->secondaries[s].fns);
        pal_free(t->secondaries[s].shifts);
        pal_free(t->secondaries[s].self_types);
    }
    pal_free(t->secondaries);
    pal_free(t->fns);
    memset(t, 0, sizeof *t);   /* class_id 0: no class's */
}

uint64_t kqvm_vm_vtable_index(kqvm_vm_t* vm, kqvm_type_id_t class_id) {
    kqvm_cpu_t* cpu = vm->cpu;
    const kqvm_type_desc_t* desc = kqvm_rtti_get(cpu->rtti, class_id);
    uint32_t generation = desc != NULL ? desc->generation : 0;
    for (size_t i = 0; i < vm->vtable_count; i++) {
        if (vm->vtables[i].class_id == class_id) {
            if (vm->vtables[i].type_generation == generation) return (uint64_t)i + 1u;
            kqvm_vm_vtable_drop(&vm->vtables[i]);   /* the class an unloaded library left: no object of it lives */
            break;
        }
    }
    uint32_t slot_count = 0;
    uint32_t* slots = kqvm_rtti_virtual_method_slots(cpu->rtti, class_id, &slot_count);
    const kqvm_fn_t** fns = (const kqvm_fn_t**)pal_alloc((slot_count > 0 ? slot_count : 1u) * sizeof(const kqvm_fn_t*));
    if (fns == NULL) { pal_free(slots); return 0; }
    for (uint32_t i = 0; i < slot_count; i++) {
        const kqvm_fn_t* idx = NULL;
        kqvm_type_id_t impl;
        if (kqvm_rtti_resolve_virtual_impl(cpu->rtti, class_id, slots[i], &impl)) {
            const kqvm_type_desc_t* d = kqvm_rtti_get(cpu->rtti, impl);
            const char* cn = d != NULL ? kqvm_rtti_string(cpu->rtti, d->name_idx) : NULL;
            const char* mn = kqvm_rtti_string(cpu->rtti, slots[i]);
            if (cn != NULL && mn != NULL) {
                char symbol[256];
                snprintf(symbol, sizeof symbol, "%s@%s", cn, mn);
                idx = kqvm_vm_find_method(vm, impl, symbol);
            }
        }
        fns[i] = idx;
    }
    pal_free(slots);
    if (vm->vtable_count == vm->vtable_cap) {
        size_t cap = vm->vtable_cap ? vm->vtable_cap * 2 : 16;
        kqvm_vm_vtable_t* n = (kqvm_vm_vtable_t*)pal_alloc(cap * sizeof *n);
        if (n == NULL) { pal_free(fns); return 0; }
        if (vm->vtables != NULL) { memcpy(n, vm->vtables, vm->vtable_count * sizeof *n); pal_free(vm->vtables); }
        vm->vtables = n; vm->vtable_cap = cap;
    }
    vm->vtables[vm->vtable_count].class_id = class_id;
    vm->vtables[vm->vtable_count].type_generation = generation;
    vm->vtables[vm->vtable_count].fns = fns;
    vm->vtables[vm->vtable_count].count = slot_count;
    vm->vtables[vm->vtable_count].secondaries = NULL;
    vm->vtables[vm->vtable_count].secondary_count = 0;
    vm->vtable_count++;
    return (uint64_t)vm->vtable_count;
}

/* ---- model B: the view of an object as one of its later bases ----------------
 * The base whose hidden word is at `hidden` inside an instance of `class_id`
 * (nested parents included): its id and the offset of its first field. */
static int kqvm_vm_base_at(const kqvm_rtti_table_t* rtti, kqvm_type_id_t class_id, uint32_t base_off, uint32_t hidden,
                           kqvm_type_id_t* out_base, int depth) {
    const kqvm_type_desc_t* desc = kqvm_rtti_get(rtti, class_id);
    if (desc == NULL || desc->kind != KQVM_TDK_CLASS || depth > 64) return 0;
    uint32_t current = 8;
    int later = 0;
    for (uint32_t i = 0; i < desc->parent_count; i++) {
        const kqvm_type_desc_t* pd = kqvm_rtti_get(rtti, desc->parent_type_ids[i]);
        if (pd == NULL || pd->kind != KQVM_TDK_CLASS) continue;
        uint32_t h;
        uint32_t first = kqvm_rtti_place_parent(rtti, desc->parent_type_ids[i], later, &current, &h);
        if (h != 0 && base_off + h == hidden) { *out_base = desc->parent_type_ids[i]; return 1; }
        if (kqvm_vm_base_at(rtti, desc->parent_type_ids[i], base_off + first - 8u, hidden, out_base, depth + 1)) return 1;
        later = 1;
    }
    return 0;
}

/* The secondary table of the class of vtable `vt` for the base whose hidden word is at
 * `hidden` (built once): for each slot of the base's own vtable, the function the real
 * class runs, the shift of `self` from the object's start to the sub-object that
 * implements it, and that sub-object's class. NULL when `hidden` names no base. */
static const kqvm_vm_secondary_t* kqvm_vm_secondary(kqvm_vm_t* vm, uint32_t vt, uint32_t hidden) {
    kqvm_vm_vtable_t* table = &vm->vtables[vt];
    for (uint32_t i = 0; i < table->secondary_count; i++) {
        if (table->secondaries[i].hidden_offset == hidden) return &table->secondaries[i];
    }
    const kqvm_rtti_table_t* rtti = vm->cpu->rtti;
    kqvm_type_id_t base;
    if (!kqvm_vm_base_at(rtti, table->class_id, 0, hidden, &base, 0)) return NULL;
    uint32_t count = 0;
    uint32_t* slots = kqvm_rtti_virtual_method_slots(rtti, base, &count);
    kqvm_vm_secondary_t sec;
    sec.hidden_offset = hidden;
    sec.base = base;
    sec.count = count;
    sec.fns = (const kqvm_fn_t**)pal_alloc((count > 0 ? count : 1u) * sizeof(const kqvm_fn_t*));
    sec.shifts = (uint32_t*)pal_alloc((count > 0 ? count : 1u) * sizeof(uint32_t));
    sec.self_types = (kqvm_type_id_t*)pal_alloc((count > 0 ? count : 1u) * sizeof(kqvm_type_id_t));
    kqvm_vm_secondary_t* grown = (kqvm_vm_secondary_t*)pal_alloc((table->secondary_count + 1u) * sizeof(kqvm_vm_secondary_t));
    if (sec.fns == NULL || sec.shifts == NULL || sec.self_types == NULL || grown == NULL) {
        pal_free(slots); pal_free(sec.fns); pal_free(sec.shifts); pal_free(sec.self_types); pal_free(grown);
        return NULL;
    }
    for (uint32_t j = 0; j < count; j++) {
        const kqvm_fn_t* idx = NULL;
        uint32_t shift = hidden;
        kqvm_type_id_t self_type = base;
        kqvm_type_id_t impl;
        uint32_t name_idx = kqvm_rtti_slot_name(rtti, table->class_id, base, slots[j]);
        if (kqvm_rtti_resolve_virtual_impl(rtti, table->class_id, name_idx, &impl)) {
            const kqvm_type_desc_t* d = kqvm_rtti_get(rtti, impl);
            const char* cn = d != NULL ? kqvm_rtti_string(rtti, d->name_idx) : NULL;
            const char* mn = kqvm_rtti_string(rtti, name_idx);
            uint32_t sub;
            if (cn != NULL && mn != NULL) {
                char symbol[256];
                snprintf(symbol, sizeof symbol, "%s@%s", cn, mn);
                idx = kqvm_vm_find_method(vm, impl, symbol);
            }
            if (kqvm_rtti_subobject_offset(rtti, table->class_id, impl, &sub)) {
                shift = sub - 8u;
                self_type = impl;
            }
        }
        sec.fns[j] = idx;
        sec.shifts[j] = shift;
        sec.self_types[j] = self_type;
    }
    pal_free(slots);
    if (table->secondaries != NULL) {
        memcpy(grown, table->secondaries, table->secondary_count * sizeof(kqvm_vm_secondary_t));
        pal_free(table->secondaries);
    }
    grown[table->secondary_count] = sec;
    table->secondaries = grown;
    table->secondary_count++;
    return &table->secondaries[table->secondary_count - 1u];
}

/* The function rank `rank` of the type `named` runs in the class of table `vt` (its index + 1). */
static const kqvm_fn_t* kqvm_vm_method_through_table(kqvm_vm_t* vm, uint64_t vt, kqvm_type_id_t named, uint32_t rank) {
    if (vt == 0 || vt > vm->vtable_count) return NULL;
    kqvm_vm_vtable_t* table = &vm->vtables[vt - 1];
    uint32_t sub;
    if (named == table->class_id) {
        return rank < table->count ? table->fns[rank] : NULL;
    }
    if (!kqvm_rtti_subobject_offset(vm->cpu->rtti, table->class_id, named, &sub) || sub < 8u) return NULL;
    if (sub == 8u) {                                                    /* on the chain of first bases: its ranks are the class's */
        return rank < table->count ? table->fns[rank] : NULL;
    }
    const kqvm_vm_secondary_t* sec = kqvm_vm_secondary(vm, (uint32_t)(vt - 1), sub - 8u);
    return sec != NULL && rank < sec->count ? sec->fns[rank] : NULL;
}

const kqvm_fn_t* kqvm_vm_method_through(kqvm_vm_t* vm, uint64_t start, kqvm_type_id_t named, uint32_t rank) {
    return kqvm_vm_method_through_table(vm, KQVM_VTABLE_INDEX1(kqvm_vm_object_vtable_word(vm, start)), named, rank);
}

const kqvm_fn_t* kqvm_vm_class_method(kqvm_vm_t* vm, kqvm_type_id_t class_id, uint64_t method_id) {
    if ((method_id & KQVM_METHOD_SLOT_BIT) && (method_id & KQVM_METHOD_VIA_BIT)) {
        return kqvm_vm_method_through_table(vm, kqvm_vm_vtable_index(vm, class_id), KQVM_METHOD_VIA_TYPE(method_id),
                                           KQVM_METHOD_VIA_RANK(method_id));
    }
    if (method_id & KQVM_METHOD_SLOT_BIT) {
        uint64_t slot = method_id & ~KQVM_METHOD_SLOT_BIT;
        uint64_t vt = kqvm_vm_vtable_index(vm, class_id);
        if (vt == 0 || slot >= vm->vtables[vt - 1].count) return NULL;
        return vm->vtables[vt - 1].fns[slot];
    }
    if ((method_id & KQVM_FNREF_BIT) == 0) method_id = KQVM_FNREF(0, (uint32_t)method_id);   /* a function index the linker bound */
    return kqvm_vm_resolve_fnref(vm, method_id);
}

/* ---- the collector's roots -------------------------------------------------
 * Every frame of the call stack and the current one: slot by slot, by tag. A
 * slot a composite local covers (the functions table, R3: its live range holds
 * the pc) is handed to the sink as the composite at its payload's address, so
 * the collector traces its reference fields; any other slot as its tag and the
 * address of its 8-byte value (an empty slot has tag 0 = int8: nothing to mark).
 * During a native call, the native stack's slots the adapter laid out are walked too. */
typedef struct kqvm_vm_frame {
    const kqvm_slot_t* base;
    const kqvm_fn_t* fn;
    const uint32_t* pc;      /* the next word to run in that frame */
} kqvm_vm_frame_t;

/* `limit`: the slots of the frame that are its own. A caller's frame overlaps its callee's
 * (the callee's window starts inside it: its base is the caller's base + A + 1), so a
 * caller is walked up to the callee's base only -- a slot walked twice is marked twice
 * without harm, but the compactor would translate its address twice (a reference landing
 * in another moved block's old range moved again: the stale references of the stress
 * sweep, 82 cases). The innermost frame is walked whole. */
/* The slots a frame owns in a walk: those below the next frame's base (`limit`), and those
 * from `upper` -- the end of the frames above it -- to its own frame size. A caller's slots
 * past its callee's frame belong to no other frame while the callee runs: walked as nobody's,
 * what they referenced was freed and the caller, running again, handed the freed block to the
 * collector (kqc on kqvm under load: `source` of kqtc.driver.build_module); hand-written code
 * keeps live values there across a call (tests/vm/kqa/10_gc). Each slot is walked once:
 * the compactor patches what it is handed. */
static int kqvm_vm_frame_owns(uint32_t k, uint32_t lim, uint32_t upper, uint32_t frame_size) {
    return k < lim || (k >= upper && k < frame_size);
}

static void kqvm_vm_walk_frame(kqvm_vm_t* vm, const kqvm_vm_frame_t* f, uint32_t limit, uint32_t upper, kqvm_gc_stack_sink_t sink, void* ctx) {
    kqvm_cpu_t* cpu = vm->cpu;
    uint32_t word = f->pc != NULL && f->fn->code != NULL ? (uint32_t)(f->pc - f->fn->code) : 0;
    uint32_t pc_index = f->fn->start + (word > 0 ? word - 1 : 0);
    uint32_t frame_size = f->fn->frame_size;
    uint32_t n_slots = frame_size < limit ? frame_size : limit;
    uint8_t covered[256];
    uint8_t declared[256];          /* the slot of a composite local, live here or not */
    memset(covered, 0, sizeof covered);
    memset(declared, 0, sizeof declared);
    for (uint32_t i = 0; i < f->fn->local_count; i++) {
        const kqvm_local_t* l = &f->fn->locals[i];
        if (!kqvm_vm_is_composite_tag(vm, l->type_id)) continue;
        declared[l->slot] = 1;
        if (!(l->start <= pc_index && pc_index < l->end) && !(l->start == 0 && l->end == UINT32_MAX)) continue;
        uint32_t n = kqvm_vm_composite_slots(vm, l->type_id);
        if (!(((uint32_t)l->slot + n < n_slots) || ((uint32_t)l->slot >= upper && (uint32_t)l->slot + n < frame_size))) continue;
        covered[l->slot] = 1;
        for (uint32_t k = 1; k <= n; k++) covered[l->slot + k] = 1;
        sink(cpu, l->type_id, kqvm_vm_slot_addr(vm, f->base + l->slot + 1), ctx);
    }
    for (uint32_t k = 0; k < frame_size; k++) {
        if (!kqvm_vm_frame_owns(k, n_slots, upper, frame_size) || covered[k]) continue;
        const kqvm_slot_t* s = &f->base[k];
        if (s->tag == KQVM_SLOT_EMPTY || s->tag == KQVM_SLOT_CONTINUED) continue;
        if (kqvm_vm_is_composite_tag(vm, s->tag)) {
            if (declared[k]) {
                /* the tag a composite local left in its slot, out of its live range: the composite
                 * is dead and its payload slots hold what the code put there since -- walked as the
                 * slots they are. Skipping them as the dead composite's payload left a string a
                 * temporary held there unmarked, freed under it (a formatted line printed from a
                 * reused block, seen with a compaction every 100
                 * allocations) */
                continue;
            }
            /* a composite temporary the table does not declare (hand-written tests):
             * trace it from its payload all the same */
            sink(cpu, (kqvm_type_id_t)s->tag, kqvm_vm_slot_addr(vm, s + 1), ctx);
            uint32_t n = kqvm_vm_composite_slots(vm, (kqvm_type_id_t)s->tag);
            k += n;
            continue;
        }
#ifdef KQVM_HEAP_VALIDATE
        /* a reference slot whose value is in the heap but is no object start: a stale
         * reference (its object freed, the block reused) -- said with the frame, where the
         * marker's own message can only name the CPU's position */
        if ((s->tag == KQVM_TYPE_STRING || s->tag == KQVM_TYPE_OBJREF ||
             (s->tag >= KQVM_USER_TYPE_ID_START && !kqvm_rtti_holds_id(cpu->rtti, (kqvm_type_id_t)s->tag))) &&
            s->v.u >= cpu->mem->heap_base && s->v.u < cpu->mem->heap_base + cpu->mem->heap_used) {
            kqvm_type_id_t exact;
            uint64_t start;
            if (!kqvm_heap_object_type_at(cpu->mem, s->v.u, &exact)) {
                /* said before the view's hidden word is read: inside a freed block that read
                 * can fault (its pages given back), and the frame would go unnamed */
                const kqvm_prog_t* module = kqvm_vm_module_of(vm, f->fn);
                const kqvm_rtti_table_t* names = module->rtti != NULL ? module->rtti : cpu->rtti;
                const char* raw = f->fn != &vm->root_fn ? kqvm_rtti_string(names, f->fn->name_idx) : "<root>";
                fprintf(stderr, "[heap] kqvm walk: slot %u of %s (frame size %u, word %u, depth %zu, top %d) tagged %u holds 0x%llx, no object start\n",
                        k, raw != NULL ? raw : "?", (unsigned)f->fn->frame_size, word, vm->depth, limit == UINT32_MAX, (unsigned)s->tag,
                        (unsigned long long)s->v.u);
                for (uint32_t i = 0; i < f->fn->local_count; i++) {
                    const kqvm_local_t* l = &f->fn->locals[i];
                    if (l->slot == k) {
                        fprintf(stderr, "[heap]   local %s, type %u, live words %u..%u (here %u)\n", kqvm_rtti_string(names, l->name_idx),
                                (unsigned)l->type_id, l->start, l->end, pc_index);
                    }
                }
                fflush(stderr);
                if (!kqvm_heap_object_start(cpu->mem, s->v.u, &start)) abort();
            }
        }
#endif
        sink(cpu, (kqvm_type_id_t)s->tag, kqvm_vm_slot_addr(vm, s) + 8u, ctx);
    }
}

/* kqvm_vm_stack_each: the frame being given, to turn an address back into its slot. */
typedef struct {
    const kqvm_vm_t* vm;
    uint64_t base;               /* the address of the frame's first slot */
    kqvm_vm_value_sink_t value;
    void* ctx;
} kqvm_vm_each_t;

static void kqvm_vm_each_sink(kqvm_cpu_t* cpu, kqvm_type_id_t type_id, uint64_t addr, void* ctx) {
    (void)cpu;
    kqvm_vm_each_t* each = (kqvm_vm_each_t*)ctx;
    uint64_t rel = addr - each->base;
    /* a scalar is read 8 bytes into its slot; a composite from the slot after its own */
    uint32_t slot = rel % sizeof(kqvm_slot_t) == 8u ? (uint32_t)(rel / sizeof(kqvm_slot_t))
                                                   : (uint32_t)(rel / sizeof(kqvm_slot_t)) - 1u;
    each->value(each->ctx, slot, type_id, addr);
}

static void kqvm_vm_each_frame(kqvm_vm_t* vm, const kqvm_vm_frame_t* f, uint32_t limit, uint32_t upper,
                              kqvm_vm_frame_sink_t frame, kqvm_vm_each_t* each) {
    const kqvm_prog_t* module = kqvm_vm_module_of(vm, f->fn);
    const kqvm_rtti_table_t* names = module->rtti != NULL ? module->rtti : vm->cpu->rtti;
    const char* name = kqvm_rtti_string(names, f->fn->name_idx);
    uint32_t word = f->pc != NULL && f->fn->code != NULL ? (uint32_t)(f->pc - f->fn->code) : 0;
    frame(each->ctx, name != NULL ? name : "", word, f->base, f->fn->frame_size);
    each->base = kqvm_vm_slot_addr(vm, f->base);
    kqvm_vm_walk_frame(vm, f, limit, upper, kqvm_vm_each_sink, each);
}

static int kqvm_vm_stack_each(kqvm_cpu_t* cpu, kqvm_vm_frame_sink_t frame, kqvm_vm_value_sink_t value, void* ctx) {
    kqvm_vm_t* vm = (kqvm_vm_t*)cpu->vm;
    if (vm == NULL || vm->fn == NULL || vm->base == NULL) {
        return 0;
    }
    kqvm_vm_each_t each = { vm, 0, value, ctx };
    /* the frames' bounds as the collector's walk computes them, from the top down */
    size_t depth = vm->depth;
    uint32_t* limits = (uint32_t*)pal_alloc(sizeof(uint32_t) * 2u * (depth > 0 ? depth : 1));
    if (limits == NULL) {
        return 0;
    }
    const kqvm_slot_t* above_end = vm->base + vm->fn->frame_size;
    for (size_t d = depth; d-- > 0;) {
        const kqvm_ci_t* ci = &vm->calls[d];
        const kqvm_slot_t* next_base = d + 1 < depth ? vm->calls[d + 1].base : vm->base;
        uint32_t limit = UINT32_MAX, upper = UINT32_MAX;
        if (next_base != NULL && ci->base != NULL && next_base > ci->base) limit = (uint32_t)(next_base - ci->base);
        if (above_end != NULL && ci->base != NULL && above_end > ci->base) upper = (uint32_t)(above_end - ci->base);
        else if (above_end != NULL && ci->base != NULL) upper = 0;
        limits[2 * d] = limit;
        limits[2 * d + 1] = upper;
        const kqvm_slot_t* end = ci->base != NULL ? ci->base + ci->fn->frame_size : NULL;
        if (end != NULL && (above_end == NULL || end > above_end)) above_end = end;
    }
    for (size_t d = 0; d < depth; d++) {
        const kqvm_ci_t* ci = &vm->calls[d];
        if (ci->fn == &vm->root_fn || ci->base == NULL) continue;   /* a message's synthetic root */
        kqvm_vm_frame_t f = { ci->base, ci->fn, ci->ret_pc };
        kqvm_vm_each_frame(vm, &f, limits[2 * d], limits[2 * d + 1], frame, &each);
    }
    pal_free(limits);
    if (vm->fn != &vm->root_fn) {
        kqvm_vm_frame_t f = { vm->base, vm->fn, vm->pc };
        kqvm_vm_each_frame(vm, &f, UINT32_MAX, UINT32_MAX, frame, &each);
    }
    return 1;
}

static int kqvm_vm_stack_walk(kqvm_cpu_t* cpu, kqvm_gc_stack_sink_t sink, void* ctx, void* walk_ctx) {
    kqvm_vm_t* vm = (kqvm_vm_t*)walk_ctx;
    int trace = kqvm_trace_gc;              /* KQVM_TRACE_GC: a debugging aid */
    if (trace) {
        fprintf(stderr, "[kqvm gc] walk: depth %zu, current fn %ld frame %u\n", vm->depth, vm->fn != NULL ? (long)(vm->fn - vm->prog->fns) : -1L, vm->fn != NULL ? vm->fn->frame_size : 0u);
        for (size_t d = 0; d < vm->depth; d++) fprintf(stderr, "[kqvm gc]   frame %zu: fn %ld, slot1 tag %u = %llu\n", d, (long)(vm->calls[d].fn - vm->prog->fns), vm->calls[d].base[1].tag, (unsigned long long)vm->calls[d].base[1].v.u);
    }
    /* the end of the frames above each one, from the top down (kqvm_vm_frame_owns) */
    const kqvm_slot_t* above_end = vm->fn != NULL && vm->base != NULL ? vm->base + vm->fn->frame_size : NULL;
    for (size_t d = vm->depth; d-- > 0;) {
        const kqvm_ci_t* ci = &vm->calls[d];
        kqvm_vm_frame_t f = { ci->base, ci->fn, ci->ret_pc };
        const kqvm_slot_t* next_base = d + 1 < vm->depth ? vm->calls[d + 1].base : vm->base;
        uint32_t limit = UINT32_MAX;
        if (next_base != NULL && ci->base != NULL && next_base > ci->base) limit = (uint32_t)(next_base - ci->base);
        uint32_t upper = UINT32_MAX;
        if (above_end != NULL && ci->base != NULL && above_end > ci->base) upper = (uint32_t)(above_end - ci->base);
        else if (above_end != NULL && ci->base != NULL) upper = 0;
        kqvm_vm_walk_frame(vm, &f, limit, upper, sink, ctx);
        const kqvm_slot_t* end = ci->base != NULL ? ci->base + ci->fn->frame_size : NULL;
        if (end != NULL && (above_end == NULL || end > above_end)) above_end = end;
    }
    if (vm->fn != NULL && vm->base != NULL) {
        /* the walk reads liveness at the instruction before `pc`, the one executing; between two
         * instructions (COMPACT_IF_DUE) `pc` is the one about to run, whose locals are the live
         * ones -- the one before it may be a call whose result no local holds yet, or, after a
         * jump, any instruction of the function */
        kqvm_vm_frame_t f = { vm->base, vm->fn, vm->between_instructions ? vm->pc + 1 : vm->pc };
        kqvm_vm_walk_frame(vm, &f, UINT32_MAX, UINT32_MAX, sink, ctx);
    }
    for (uint32_t k = 0; k < KQVM_REG_SLOTS; k++) {                     /* EXC and the parked exceptions */
        const kqvm_slot_t* s = &vm->regs[k];
        if (s->tag != KQVM_SLOT_EMPTY) sink(cpu, (kqvm_type_id_t)s->tag, kqvm_vm_slot_addr(vm, s) + 8u, ctx);
    }
    if (vm->native_sp != 0) {
        /* every native in flight (nested calls stack them downward), and what a runtime helper
         * pushed below the innermost one */
        uint64_t lo = vm->native_sp;
        uint64_t sp_now = cpu->r[KQVM_REG_SP].as.u64;
        if (sp_now > cpu->mem->stack_base && sp_now < lo) lo = sp_now;
        return kqvm_gc_walk_tagged_region(cpu, lo, (uint64_t)cpu->mem->stack_top, sink, ctx);
    }
    /* no native running, but a runtime helper under an instruction of ours (a failed `cast` building its
     * exception's trace: 222, 306 under kqvm_gcstress) roots what it builds on the native stack,
     * below its SP: walked */
    uint64_t sp1 = cpu->r[KQVM_REG_SP].as.u64;
    if (sp1 != 0 && sp1 < vm->rest_sp && vm->rest_sp <= (uint64_t)cpu->mem->stack_top) {
        return kqvm_gc_walk_tagged_region(cpu, sp1, vm->rest_sp, sink, ctx);
    }
    return 1;
}

/* A full collection before a retry, every generation swept: what fails under suspended collections
 * is often young (copies made under `gc_suspended`, which no young collection followed), which a
 * collection of the old generation alone marks but never frees. Always done, whatever it frees -- the
 * count of objects freed is not a success, and 0 (the young collections had freed them already:
 * io/linear under kqvm_gcstress) made the instruction fault where a compaction would have found the room. */
static int kqvm_vm_collect(kqvm_cpu_t* cpu) {
    (void)kqvm_gc_collect_all(cpu);
    return 1;
}

/* A deep copy (`clone`) with the collections suspended: the copies made so far
 * are held by the walker's C tables only, no root, until the result lands in a slot -- a collection
 * mid-copy freed them (203, 195 under kqvm_gcstress). Out of heap halfway: `failed`, and the heap marked
 * exhausted, which the caller's collect-and-copy-again or retry reads. */
static int kqvm_vm_init_transients(kqvm_vm_t* vm, kqvm_cpu_t* cpu, const uint64_t* objects, uint32_t count);

static kqvm_val_t kqvm_vm_deep_copy(kqvm_cpu_t* cpu, kqvm_val_t v, int* failed, char* why, size_t why_size) {
    cpu->gc_suspended++;
    cpu->suspended_alloc_failed = 0;
    uint64_t* rebuilt = NULL;
    uint32_t rebuilt_count = 0;
    kqvm_val_t out = kqvm_deep_copy_value_mode(cpu, cpu, v, KQVM_COPY_CLONE, failed, why, why_size, &rebuilt, &rebuilt_count);
    /* the copies' `transient` fields given again, the collections still suspended: the list holds
     * their addresses, and the copy is not in a slot yet */
    if (!*failed && rebuilt_count > 0 && !kqvm_vm_init_transients((kqvm_vm_t*)cpu->vm, cpu, rebuilt, rebuilt_count)) {
        *failed = 1;
    }
    free(rebuilt);
    cpu->gc_suspended--;
    if (*failed && cpu->suspended_alloc_failed) kqvm_cpu_signal_heap_exhausted(cpu);
    return out;
}

kqvm_val_t kqvm_vm_clone_value(kqvm_cpu_t* cpu, kqvm_val_t v, int* failed, char* why, size_t why_size) {
    return kqvm_vm_deep_copy(cpu, v, failed, why, why_size);
}

/* Runs the `Class@__init_transient__` of the class `cls` of the object at `self`, its parents'
 * first (each at its place in the object, as the constructors run them): a class's function gives
 * its own `transient` fields their initializers. 0 when one failed (an exception it did not
 * catch, left uncaught on the CPU). */
static int kqvm_vm_init_transient_chain(kqvm_vm_t* vm, kqvm_cpu_t* cpu, kqvm_type_id_t cls, uint64_t self, int depth) {
    const kqvm_type_desc_t* d = kqvm_rtti_get(cpu->rtti, cls);
    if (d == NULL || d->kind != KQVM_TDK_CLASS || depth > 64) {
        return 1;
    }
    uint32_t current = 8;
    int later = 0;
    for (uint32_t p = 0; p < d->parent_count; p++) {
        const kqvm_type_desc_t* pd = kqvm_rtti_get(cpu->rtti, d->parent_type_ids[p]);
        if (pd == NULL || pd->kind != KQVM_TDK_CLASS) {
            continue;
        }
        uint64_t base = kqvm_rtti_place_parent(cpu->rtti, d->parent_type_ids[p], later, &current, NULL) - 8u;
        if (!kqvm_vm_init_transient_chain(vm, cpu, d->parent_type_ids[p], self + base, depth + 1)) {
            return 0;
        }
        later = 1;
    }
    for (uint32_t m = 0; m < d->method_count; m++) {
        const char* name = kqvm_rtti_string(cpu->rtti, d->methods[m].name_idx);
        const char* cls_name = kqvm_rtti_string(cpu->rtti, d->name_idx);
        if (name == NULL || cls_name == NULL || strncmp(name, "__init_transient__", 18) != 0) {
            continue;
        }
        char symbol[512];
        snprintf(symbol, sizeof symbol, "%s@%s", cls_name, name);
        kqvm_nested_target_t t;
        kqvm_val_t ret;
        if (!kqvm_vm_nested_find_in(cpu, kqvm_dynlib_owner_of(cpu->dynlibs, cls), 0, symbol, &t)) {
            return 1;                                       /* none: no `transient` field with a value */
        }
        return kqvm_vm_nested_call(cpu, t.fnref, 1, self, NULL, 0, 0, &ret);
    }
    return 1;
}

int kqvm_vm_init_transients_on(kqvm_cpu_t* cpu, const uint64_t* objects, uint32_t count) {
    if (count == 0 || cpu->vm == NULL) {
        return 1;
    }
    cpu->gc_suspended++;
    int ok = kqvm_vm_init_transients((kqvm_vm_t*)cpu->vm, cpu, objects, count);
    cpu->gc_suspended--;
    return ok;
}

/* The `transient` fields of the objects a copy rebuilt (`clone`, a message's arguments, a read by
 * `serialize`), given again: each object's class chain, its own and its parents' functions. */
static int kqvm_vm_init_transients(kqvm_vm_t* vm, kqvm_cpu_t* cpu, const uint64_t* objects, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        kqvm_type_id_t cls;
        if (!kqvm_heap_object_type_at(cpu->mem, objects[i], &cls) ||
            !kqvm_vm_init_transient_chain(vm, cpu, cls, objects[i], 0)) {
            if (cpu->status != KQVM_STATUS_RUNNING) return 0;
        }
    }
    return 1;
}

/* ---- exceptions (design 3.6) -------------------------------------------------
 * The try table of a function is static (doc/format/rtti.md): [start, end) in TEXT
 * word indexes, the handler, the finally block (UINT32_MAX: none), the clause's
 * type (0: catch-all); the clauses of one try statement share start and end. To
 * raise: in the frame of the throw, the innermost try containing the pc with a
 * matching clause takes the exception (EXC = it, pc = handler); a try with a
 * finally but no matching clause runs its finally first, the exception parked
 * (regs[1 + i], a root) until FINALLYEND rethrows it to the outer tries; a frame
 * without a handler is popped and the search goes on at its call site. Nothing
 * catches: the program ends, `vm->uncaught` says what. */
static uint32_t kqvm_vm_pc_index(const kqvm_fn_t* fn, const uint32_t* pc) {
    return fn->start + (uint32_t)(pc - fn->code) - 1u;      /* pc is past the instruction */
}

static void kqvm_vm_set_exc(kqvm_vm_t* vm, uint64_t exc, kqvm_type_id_t type) {
    vm->regs[0].tag = type; vm->regs[0].aux = 0; vm->regs[0].v.u = exc;
}

/* The real class of the object a class reference designates (a view included, model B)
 * and the object's start; 0 when the address is no object of this heap. */
static int kqvm_vm_dynamic_type(kqvm_vm_t* vm, uint64_t addr, kqvm_type_id_t* out_type, uint64_t* out_start) {
    uint64_t start;
    if (addr == 0 || !kqvm_heap_object_start(vm->cpu->mem, addr, &start)) return 0;
    if (!kqvm_heap_object_type_at(vm->cpu->mem, start, out_type)) return 0;
    if (out_start != NULL) *out_start = start;
    return 1;
}

/* The address of the part of class `t` in the object at `addr` (model B: the object's start for its own class
 * and its chain of first bases, a later base's hidden word otherwise); `addr` itself when it is no object of this
 * heap, or one of a class that is not from `t`. What `cast` gives a reference, and an actor's `self` for a method
 * of a base off its first chain. */
uint64_t kqvm_vm_self_view(kqvm_vm_t* vm, uint64_t addr, kqvm_type_id_t t) {
    kqvm_cpu_t* cpu = vm->cpu;
    kqvm_type_id_t dyn;
    uint64_t start;
    if (addr == 0 || t < KQVM_USER_TYPE_ID_START || !kqvm_vm_dynamic_type(vm, addr, &dyn, &start)) return addr;
    if (dyn == t || !kqvm_rtti_is_from(cpu->rtti, dyn, t)) return addr;
    uint32_t sub;
    if (!kqvm_rtti_subobject_offset(cpu->rtti, dyn, t, &sub)) return addr;
    return start + sub - 8u;
}

static kqvm_type_id_t kqvm_vm_object_type(kqvm_vm_t* vm, const kqvm_slot_t* s) {
    kqvm_type_id_t t;
    if (kqvm_vm_dynamic_type(vm, s->v.u, &t, NULL)) return t;
    return (kqvm_type_id_t)s->tag;
}

/* Drops the parked exceptions of frames deeper than `depth`, and at `depth` those of
 * tries starting at or after `start` (statements the unwinding has left). */
static void kqvm_vm_drop_parked(kqvm_vm_t* vm, uint32_t depth, uint32_t start) {
    while (vm->parked_count > 0) {
        uint32_t i = vm->parked_count - 1u;
        int drop = vm->parked[i].depth > depth;
        if (!drop && vm->parked[i].depth == depth) {
            const kqvm_fn_t* fn = vm->parked[i].depth == vm->depth ? vm->fn : vm->calls[vm->parked[i].depth].fn;
            drop = fn->tries[vm->parked[i].try_index].start >= start;
        }
        if (!drop) break;
        /* its slot emptied: a dropped exception is no longer a root */
        vm->regs[1 + i].tag = KQVM_SLOT_EMPTY; vm->regs[1 + i].v.u = 0;
        vm->parked_count--;
    }
    while (vm->finally_count > 0 && vm->finallies[vm->finally_count - 1u].depth > depth) vm->finally_count--;
}

/* The word index of the call a frame is parked at: its return pc is the word after the
 * call. UINT32_MAX for the root of a message or a nested call (the sentinel). */
static uint32_t kqvm_vm_call_index(const kqvm_vm_t* vm, const kqvm_fn_t* fn, const uint32_t* ret_pc) {
    if (fn == NULL || ret_pc == NULL || ret_pc == &vm->sentinel_word || fn == &vm->root_fn) return UINT32_MAX;
    return kqvm_vm_pc_index(fn, ret_pc);
}

/* The live frames from the one at `pc_index` (the word of the call or the throw) out to the
 * root of a message or a nested call, innermost first, then the VM's own root ("unknown":
 * "Koloq VM boot" when printed): a library's tagged with its module id, so that the trace
 * printer finds its debug section. At most `max`, the root included. */
static uint32_t kqvm_vm_frames_at(kqvm_vm_t* vm, uint32_t pc_index, kqvm_call_frame_t* frames, uint32_t max) {
    kqvm_cpu_t* cpu = vm->cpu;
    uint32_t count = 0;
    if (max == 0) return 0;
    const kqvm_fn_t* f = vm->fn;
    uint32_t at = pc_index;
    for (size_t d = vm->depth; count < max - 1u; ) {
        kqvm_call_frame_t* fr = &frames[count];
        const kqvm_prog_t* module = kqvm_vm_module_of(vm, f);
        const kqvm_rtti_table_t* names = module->rtti != NULL ? module->rtti : cpu->rtti;
        fr->fn_offset = f->start;
        fr->call_offset = at;
        if (module->id != 0) {
            fr->fn_offset = KQVM_CODE_ADDR(module->id, (uint32_t)fr->fn_offset);
            fr->call_offset = KQVM_CODE_ADDR(module->id, at);
        }
        fr->fp = 0;
        fr->fn_name[0] = '\0';
        const char* raw = f != &vm->root_fn ? kqvm_rtti_string(names, f->name_idx) : NULL;
        if (raw != NULL) kqvm_rtti_demangle_name(raw, fr->fn_name, sizeof(fr->fn_name));
        if (fr->fn_name[0] == '\0') memcpy(fr->fn_name, "unknown", 8);
        count++;
        if (d == 0) break;
        d--;
        const kqvm_ci_t* ci = &vm->calls[d];
        f = ci->fn;
        at = kqvm_vm_call_index(vm, f, ci->ret_pc);
        if (at == UINT32_MAX) break;                 /* the root of a message or of a nested call */
    }
    memcpy(frames[count].fn_name, "unknown", 8);    /* the VM's own entry: "Koloq VM boot" */
    frames[count].fn_offset = 0; frames[count].call_offset = 0; frames[count].fp = 0;
    count++;
    return count;
}

/* `kqvm_vm_frames_hook`: the frames where the running native was called (`calln`: the pc is
 * past it). */
static uint32_t kqvm_vm_frames_now(kqvm_cpu_t* cpu, kqvm_call_frame_t* out, uint32_t max) {
    kqvm_vm_t* vm = (kqvm_vm_t*)cpu->vm;
    if (vm == NULL || vm->fn == NULL || vm->pc == NULL) return 0;
    return kqvm_vm_frames_at(vm, kqvm_vm_pc_index(vm->fn, vm->pc), out, max);
}

/* Records the throw site on the exception object itself, as the runtime's
 * kqvm_exception_record_throw_site does (runtime.c): `cause` set to the exception a handler
 * handles when a `throw` in that handler names it (THROW with C = 1, vm->throw_cause; spec
 * 9.3: no other raise gets a cause here), `stack_trace` filled with the live frames
 * innermost first (a `stack_trace_entry` each: the function's start, the word of the
 * call or the throw -- a library's tagged with its module id so the trace printer
 * finds its debug section --, no fp, the demangled name) and the VM's own root frame
 * ("unknown": "Koloq VM boot" when printed). A re-thrown exception keeps its original
 * site. The exception is rooted through EXC and the array through the exception's
 * field before anything else is allocated: a collection moves them, so every
 * address is read again after each allocation. Returns 1 once EXC holds the exception
 * (the caller reads its address back from there), 0 when nothing was recorded. */
static int kqvm_vm_record_throw_site(kqvm_vm_t* vm, uint64_t exc, kqvm_type_id_t exc_type, uint32_t pc_index) {
    kqvm_cpu_t* cpu = vm->cpu;
    uint64_t named_cause = vm->throw_cause;                  /* a `throw` in a handler's, once */
    vm->throw_cause = 0;
    if (exc == 0 || exc_type < KQVM_USER_TYPE_ID_START) return 0;
    const kqvm_type_desc_t* desc = kqvm_rtti_get_true(cpu->rtti, exc_type);
    if (desc == NULL || desc->kind != KQVM_TDK_CLASS) return 0;
    int64_t cause_off = -1, trace_off = -1;
    kqvm_rtti_field_offset_by_name(cpu->rtti, exc_type, "cause", &cause_off);
    kqvm_rtti_field_offset_by_name(cpu->rtti, exc_type, "stack_trace", &trace_off);
    if (cause_off >= 0 && kqvm_mem_span_in(cpu->mem->size, exc, (uint64_t)cause_off + 8u)) {
        uint64_t existing = 0;
        memcpy(&existing, cpu->mem->buf + exc + (uint64_t)cause_off, 8);
        if (existing == 0 && named_cause != 0 && named_cause != exc) {
            memcpy(cpu->mem->buf + exc + (uint64_t)cause_off, &named_cause, 8);
        }
    }
    /* from here EXC holds the exception */
    kqvm_vm_set_exc(vm, exc, exc_type);
    if (trace_off < 0 || !kqvm_mem_span_in(cpu->mem->size, exc, (uint64_t)trace_off + 8u)) return 1;
    uint64_t existing_trace = 0;
    memcpy(&existing_trace, cpu->mem->buf + exc + (uint64_t)trace_off, 8);
    if (existing_trace != 0) {
        /* a rethrown exception keeps its site; one the runtime made under this VM (a
         * native's) has an empty trace -- its frame walk sees none of ours: built here */
        kqvm_array_view_t had;
        if (kqvm_array_load(cpu, existing_trace, &had) && had.size > 0) return 1;
    }
    kqvm_type_id_t entry_type = kqvm_rtti_find_type_by_name(cpu->rtti, "stack_trace_entry");
    kqvm_type_id_t array_type;
    if (entry_type == 0 || !kqvm_find_dynamic_array_type(cpu->rtti, entry_type, &array_type)) return 1;
    /* the frames: the throwing one, its callers, the VM's root */
    enum { KQVM_TRACE_MAX = 100 };
    kqvm_call_frame_t frames[KQVM_TRACE_MAX];
    uint32_t count = kqvm_vm_frames_at(vm, pc_index, frames, KQVM_TRACE_MAX);
    /* rooted: the exception in EXC (above), the array in the exception's field */
    kqvm_val_t arr;
    if (!kqvm_array_create(cpu, array_type, count, count, 1, &arr)) return 1;
    exc = vm->regs[0].v.u;
    memcpy(cpu->mem->buf + exc + (uint64_t)trace_off, &arr.as.u64, 8);
    for (uint32_t i = 0; i < count; i++) {
        uint64_t str = kqvm_cpu_alloc_string_result(cpu, frames[i].fn_name, strlen(frames[i].fn_name));
        if (str == 0) return 1;
        exc = vm->regs[0].v.u;
        uint64_t array_addr = 0;
        memcpy(&array_addr, cpu->mem->buf + exc + (uint64_t)trace_off, 8);
        kqvm_array_view_t view;
        if (array_addr == 0 || !kqvm_array_load(cpu, array_addr, &view) || i >= view.size) return 1;
        uint64_t entry = view.elements_off + (uint64_t)i * view.elem_size;
        kqvm_val_encode(kqvm_val_i64(KQVM_TYPE_UINT64, (int64_t)frames[i].fn_offset), kqvm_mem_ptr(cpu->mem, entry));
        kqvm_val_encode(kqvm_val_i64(KQVM_TYPE_UINT64, (int64_t)frames[i].call_offset), kqvm_mem_ptr(cpu->mem, entry + 8));
        kqvm_val_encode(kqvm_val_i64(KQVM_TYPE_UINT64, (int64_t)frames[i].fp), kqvm_mem_ptr(cpu->mem, entry + 16));
        kqvm_val_encode(kqvm_val_address(KQVM_TYPE_STRING, str), kqvm_mem_ptr(cpu->mem, entry + 24));
    }
    return 1;
}

/* 1: execution continues at vm->pc in vm->fn (a handler or a finally); 0: uncaught. */
#if KQVM_ENABLE_DEBUG
/* The debugger's question at a throw (kqvm-dbg): will a handler of the program catch an exception of
 * `exc_type` thrown at word `pc_index`? The search kqvm_vm_raise makes, without unwinding: a try
 * with a finally but no matching clause passes it outward; the root of a message or of a nested
 * call ends it. main's guard -- the catch-all over the entry function's body (function2.kq), the
 * top-level report -- does not count, as a handler without a source line. */
static int kqvm_vm_will_catch(const kqvm_vm_t* vm, kqvm_type_id_t exc_type, uint32_t pc_index) {
    const kqvm_rtti_table_t* rtti = vm->cpu->rtti;
    const kqvm_fn_t* fn = vm->fn;
    const kqvm_fn_t* entry = vm->prog != NULL && vm->prog->entry < vm->prog->fn_count ? &vm->prog->fns[vm->prog->entry] : NULL;
    size_t depth = vm->depth;
    uint32_t max_start = UINT32_MAX;
    while (fn != NULL) {
        for (;;) {
            const kqvm_try_t* best = NULL;
            for (uint32_t i = 0; i < fn->try_count; i++) {
                const kqvm_try_t* t = &fn->tries[i];
                if (t->start <= pc_index && pc_index < t->end && t->start < max_start && (best == NULL || t->start > best->start)) best = t;
            }
            if (best == NULL) break;
            for (uint32_t i = 0; i < fn->try_count; i++) {
                const kqvm_try_t* t = &fn->tries[i];
                if (t->start != best->start || t->end != best->end) continue;
                if (t->exc_type == 0 || t->exc_type == exc_type || kqvm_rtti_is_from(rtti, exc_type, t->exc_type)) {
                    return !(fn == entry && t->exc_type == 0 && t->start == fn->start + 1u);
                }
            }
            max_start = best->start;
        }
        if (depth == 0 || vm->calls[depth - 1u].ret_pc == &vm->sentinel_word) return 0;
        const kqvm_ci_t* ci = &vm->calls[--depth];
        fn = ci->fn;
        if (fn == NULL || ci->ret_pc == NULL) return 0;
        pc_index = fn->start + (uint32_t)(ci->ret_pc - fn->code) - 1u;
        max_start = UINT32_MAX;
    }
    return 0;
}
#endif

static int kqvm_vm_raise(kqvm_vm_t* vm, uint64_t exc, kqvm_type_id_t exc_type, uint32_t pc_index, uint32_t max_start) {
    kqvm_cpu_t* cpu = vm->cpu;
    KQVM_DEBUG_EXCEPTION_HOOK(cpu, max_start == UINT32_MAX ? exc : 0, pc_index, max_start == UINT32_MAX && kqvm_vm_will_catch(vm, exc_type, pc_index));
    if (max_start == UINT32_MAX && kqvm_vm_record_throw_site(vm, exc, exc_type, pc_index)) {
        exc = vm->regs[0].v.u;                                     /* a throw, not a finally's rethrow: the object may have moved */
    }
    for (;;) {
        const kqvm_fn_t* fn = vm->fn;
        for (;;) {
            /* the innermost try containing pc_index below max_start */
            const kqvm_try_t* best = NULL;
            uint32_t best_i = 0;
            for (uint32_t i = 0; i < fn->try_count; i++) {
                const kqvm_try_t* t = &fn->tries[i];
                if (t->start <= pc_index && pc_index < t->end && t->start < max_start &&
                    (best == NULL || t->start > best->start)) { best = t; best_i = i; }
            }
            if (best == NULL) break;
            for (uint32_t i = 0; i < fn->try_count; i++) {                 /* its clauses, in table order */
                const kqvm_try_t* t = &fn->tries[i];
                if (t->start != best->start || t->end != best->end) continue;
                if (t->exc_type == 0 || t->exc_type == exc_type || kqvm_rtti_is_from(cpu->rtti, exc_type, t->exc_type)) {
                    kqvm_vm_drop_parked(vm, (uint32_t)vm->depth, best->start);
                    kqvm_vm_set_exc(vm, exc, exc_type);
                    vm->pc = fn->code + (t->handler - fn->start);
                    return 1;
                }
            }
            if (best->finally_ != UINT32_MAX) {                            /* run the finally, the exception parked */
                kqvm_vm_drop_parked(vm, (uint32_t)vm->depth, best->start);
                if (vm->parked_count >= KQVM_MAX_PARKED) {
                    vm->uncaught = exc;                                      /* nowhere to park it: the run ends with it */
                    return 0;
                }
                vm->regs[1 + vm->parked_count].tag = exc_type; vm->regs[1 + vm->parked_count].v.u = exc;
                vm->parked[vm->parked_count].depth = (uint32_t)vm->depth;
                vm->parked[vm->parked_count].try_index = best_i;
                vm->parked_count++;
                kqvm_vm_set_exc(vm, exc, exc_type);
                vm->pc = fn->code + (best->finally_ - fn->start);
                return 1;
            }
            max_start = best->start;                                       /* the outer tries */
        }
        if (vm->depth == 0 || vm->calls[vm->depth - 1u].ret_pc == &vm->sentinel_word) {
            /* nothing catches it here, nor in a frame below the root of a nested call (a callback a
             * native runs, `lang.reflect`'s invoke) or of a message: uncaught for that call -- an
             * exception does not cross the native (spec 13.3 rule 5: `callback_exception` printed
             * "crossed", its handler run with C still on the stack, then crashed) */
            vm->uncaught = exc;
            kqvm_vm_set_exc(vm, exc, exc_type);
            return 0;
        }
        kqvm_ci_t* ci = &vm->calls[--vm->depth];
        vm->base = ci->base; vm->fn = ci->fn; vm->pc = ci->ret_pc;
        kqvm_vm_drop_parked(vm, (uint32_t)vm->depth, UINT32_MAX);
        pc_index = kqvm_vm_pc_index(vm->fn, vm->pc);
        max_start = UINT32_MAX;
    }
}

/* Whether a value composite of type `t` holds a string or a reference among its fields, at any
 * depth (`depth` bounds a malformed table). */
static int kqvm_vm_composite_holds_refs(const kqvm_rtti_table_t* rtti, kqvm_type_id_t t, int depth) {
    const kqvm_type_desc_t* d = kqvm_rtti_get(rtti, kqvm_rtti_true_type_id(rtti, t));
    if (d == NULL || depth == 0) {
        return 0;
    }
    for (uint32_t k = 0; k < d->field_count; k++) {
        kqvm_type_id_t ft = d->fields[k].type_id;
        if (ft == KQVM_TYPE_STRING || (ft >= KQVM_USER_TYPE_ID_START && kqvm_rtti_is_reference_field(rtti, ft))) {
            return 1;
        }
        if (ft >= KQVM_USER_TYPE_ID_START && kqvm_rtti_is_value_composite(rtti, ft) &&
            kqvm_vm_composite_holds_refs(rtti, ft, depth - 1)) {
            return 1;
        }
    }
    return 0;
}

/* Whether an actor storing `v` into a global of type `t` would leave in it an object of its own
 * heap: a string built at run time, an array, a map, an object. The global belongs to the root;
 * another actor would read that address in its own heap, and the writer's collector does not
 * count the globals among its roots. A scalar, a literal string (the pool) or null is shared
 * already. A value composite with a string or a reference inside is refused whatever its
 * fields hold. */
static int kqvm_vm_actor_stores_own_object(const kqvm_cpu_t* cpu, const kqvm_slot_t* v, kqvm_type_id_t t) {
    const kqvm_globals_t* g = cpu->mem->globals;
    if (g == NULL || g->root_cpu == NULL || g->root_cpu == cpu) {
        return 0;
    }
    if (t == KQVM_TYPE_STRING || (t >= KQVM_USER_TYPE_ID_START && kqvm_rtti_is_reference_field(cpu->rtti, t))) {
        return v->v.u >= (uint64_t)g->total_size;
    }
    return t >= KQVM_USER_TYPE_ID_START && kqvm_rtti_is_value_composite(cpu->rtti, t) &&
           kqvm_vm_composite_holds_refs(cpu->rtti, t, 8);
}

/* Builds and raises a standard exception by its mangled class name (the message
 * into its `message` field); 0 when the program registers no such class (the
 * caller then faults) or nothing catches it. */
static int kqvm_vm_throw_named(kqvm_vm_t* vm, const char* mangled_name, const char* message, uint32_t pc_index) {
    kqvm_cpu_t* cpu = vm->cpu;
    kqvm_type_id_t t = kqvm_rtti_find_type_by_name(cpu->rtti, mangled_name);
    if (t == 0) return 0;
    uint64_t addr = kqvm_cpu_new_class_instance(cpu, t);
    if (addr == 0) return 0;
    uint64_t vt = KQVM_VTABLE_WORD(kqvm_vm_vtable_index(vm, t));
    if (vt == 0) return 0;
    memcpy(cpu->mem->buf + addr, &vt, 8);
    int64_t off = -1;
    if (message != NULL && kqvm_rtti_field_offset_by_name(cpu->rtti, t, "message", &off)) {
        int slot = kqvm_cpu_root_push(cpu, addr);
        uint64_t str = kqvm_cpu_alloc_string_result(cpu, message, strlen(message));
        if (slot >= 0) { addr = kqvm_cpu_root_get(cpu, slot); kqvm_cpu_root_pop(cpu, 1); }
        if (str != 0) memcpy(cpu->mem->buf + addr + (uint64_t)off, &str, 8);
    }
    return kqvm_vm_raise(vm, addr, t, pc_index, UINT32_MAX);
}

/* An exception the runtime raised under the instruction in flight -- a native,
 * or a callee's failure or a timeout the actor engine delivers to a wait
 * (kqvm_actor_raise_callee_failure, on the spot or into a worker's suspended message)
 * -- found no handler on the CPU and left it FAULTED with it as uncaught: raised
 * again through this VM's tries at vm->pc, as an object of this VM (its vtable word
 * made ours: the engine built it on the runtime's path, or a transfer copied another
 * VM's word). 1 = a handler takes it (vm->base/fn/pc at the handler), 0 = nothing
 * pending, -1 = uncaught here too (FAULTED, last_uncaught_exc_addr kept). */
int kqvm_vm_reraise_uncaught(kqvm_vm_t* vm) {
    kqvm_cpu_t* cpu = vm->cpu;
    if (cpu->status != KQVM_STATUS_FAULTED || cpu->last_uncaught_exc_addr == 0 || vm->fn == NULL) return 0;
    uint64_t exc = cpu->last_uncaught_exc_addr;
    kqvm_obj_header_t* h = kqvm_heap_header(cpu->mem, (size_t)exc);
    if (h == NULL) return -1;
    kqvm_type_id_t t = (kqvm_type_id_t)h->type_id;
    uint64_t vt = KQVM_VTABLE_WORD(kqvm_vm_vtable_index(vm, t));
    if (vt != 0) memcpy(cpu->mem->buf + exc, &vt, 8);
    cpu->last_uncaught_exc_addr = 0;
    cpu->status = KQVM_STATUS_RUNNING;
    cpu->heap_exhausted = 0;
    cpu->has_pending_yield = 0;
    if (!kqvm_vm_raise(vm, exc, t, kqvm_vm_pc_index(vm->fn, vm->pc), UINT32_MAX)) {
        cpu->last_uncaught_exc_addr = vm->uncaught;
        cpu->status = KQVM_STATUS_FAULTED;
        return -1;
    }
    return 1;
}

/* A syscall for kqvm: the CPU's registers the syscall may write are cleared
 * first; the one that changed gives the result slot its tag and value. */
static int kqvm_vm_syscall(kqvm_vm_t* vm, kqvm_slot_t* d, uint64_t function, uint64_t arg1, uint64_t arg2) {
    kqvm_cpu_t* cpu = vm->cpu;
    unsigned dest = arg2 < KQVM_REG_COUNT ? (unsigned)arg2 : 0u;
    kqvm_val_t before0 = cpu->r[0], before = cpu->r[dest];
    cpu->r[0].tag = KQVM_TYPE_INT8; cpu->r[0].as.u64 = 0;
    cpu->r[dest].tag = KQVM_TYPE_INT8; cpu->r[dest].as.u64 = 0;
    if (function == 0xFE) {
        /* the uncaught-exception trace dump reads the CPU's EXC register: this VM's */
        cpu->r[KQVM_REG_EXC] = kqvm_val_address((kqvm_type_id_t)vm->regs[0].tag, vm->regs[0].v.u);
    }
    if (!kqvm_cpu_syscall(cpu, function, arg1, arg2)) return 0;
    const kqvm_val_t* result = NULL;
    if (cpu->r[dest].tag != KQVM_TYPE_INT8 || cpu->r[dest].as.u64 != 0) result = &cpu->r[dest];
    else if (cpu->r[0].tag != KQVM_TYPE_INT8 || cpu->r[0].as.u64 != 0) result = &cpu->r[0];
    if (result != NULL) {
        d->tag = result->tag;
        d->aux = 0;
        d->v.u = result->as.u64;
    }
    cpu->r[0] = before0;
    cpu->r[dest] = before;
    return 1;
}

/* Whether `fn` is the `__init__` of a module: the function that gives its globals their
 * values, which a limited program runs too (only its name says so; asked on a refusal alone). */
static int kqvm_vm_in_module_init(const kqvm_rtti_table_t* rt, const kqvm_fn_t* fn) {
    const char* name = fn != NULL ? kqvm_rtti_string(rt, fn->name_idx) : NULL;
    return name != NULL && strncmp(name, "__init__", 8) == 0;
}

/* ---- natives: the adapter --------------------------------------------------
 * A native reads its arguments and writes its result on the native stack
 * (cpu.h, kqvm_native_read_stack): argument 0 at SP, the next above it, the reply
 * slot above them all. The adapter lays the slots A+1..A+n out that way under
 * a 64-byte reply slot at the top of the stack region that the frames do not
 * use (the frames grow from the bottom), calls the native, reads the reply back
 * into slot A. The natives keep their stack convention; this adapter is what
 * bridges it to the slots. */
#define KQVM_NATIVE_REPLY_BYTES 64u

static int kqvm_vm_call_native(kqvm_vm_t* vm, kqvm_slot_t* d, unsigned n, uint32_t native_id) {
    kqvm_cpu_t* cpu = vm->cpu;
    if (cpu->mem->gc.final_pending_count != 0) {
        /* the native states the last sweeps released, given back with no module lock held (gc.h) */
        kqvm_gc_final_drain(&cpu->mem->gc);
    }
#if KQVM_ENABLE_TEXT
    if (native_id == 0x0710u && n == 2u) {
        /* StringBuilder.append: the builder's bytes and the string from their slots */
#if KQVM_ENABLE_PROFILE
        uint64_t prof_began_ = kqvm_profile_native_begin(vm, native_id);
#endif
        int ok = kqvm_text_buf_append_values(cpu, kqvm_vm_val_of(&d[1]), kqvm_vm_val_of(&d[2]));
#if KQVM_ENABLE_PROFILE
        kqvm_profile_native_end(vm, native_id, prof_began_);
#endif
        return ok;
    }
#endif
    if ((native_id == 0x0512u || native_id == 0x0514u || native_id == 0x0516u || native_id == 0x0519u) && n <= 3u) {
        /* the map's hottest natives read the slots themselves: no native stack laid
         * out, no result decoded -- unless an argument is a struct by value, which the adapter lays out */
        int plain = 1;
        for (unsigned i = 0; i < n; i++) {
            kqvm_type_id_t t = (kqvm_type_id_t)d[1u + i].tag;
            if (t >= KQVM_USER_TYPE_ID_START && kqvm_vm_is_composite_tag(vm, t)) plain = 0;
        }
        if (plain) {
            kqvm_slot_t* const slots[3] = { &d[1], &d[2], &d[3] };   /* read by the native from the slots: a compaction patches them */
            kqvm_val_t out;
            out.tag = KQVM_TYPE_NONE;
            out.as.u64 = 0;
#if KQVM_ENABLE_PROFILE
            uint64_t prof_began_ = kqvm_profile_native_begin(vm, native_id);
#endif
            int ok = kqvm_map_native_slots(cpu, native_id, slots, n, &out);
#if KQVM_ENABLE_PROFILE
            kqvm_profile_native_end(vm, native_id, prof_began_);
#endif
            if (ok && out.tag != KQVM_TYPE_NONE) kqvm_vm_slot_of(d, out);
            return ok;
        }
    }
    kqvm_mem_t* mem = cpu->mem;
    /* below the native stack in use: its top outside a nested call, the arguments of the native
     * that runs one inside it (cpu SP, set below; from the top every time, a native of the
     * nested run would write over the outer native's arguments) */
    size_t sp = mem->stack_top;
    uint64_t in_use = cpu->r[KQVM_REG_SP].as.u64;
    if (in_use > mem->stack_base && in_use < sp) sp = (size_t)in_use;
    size_t need = KQVM_NATIVE_REPLY_BYTES;
    /* where each argument starts: a struct or a tuple by value takes its tag slot and its payload
     * slots (`lang.ffi.callback(f, ...)`: the function value's two words, then the next argument) */
    enum { KQVM_NATIVE_MAX_ARGS = 64 };
    unsigned at[KQVM_NATIVE_MAX_ARGS];
    if (n > KQVM_NATIVE_MAX_ARGS) return 0;
    {
        unsigned k = 1;
        for (unsigned i = 0; i < n; i++) {
            at[i] = k;
            kqvm_type_id_t t = (kqvm_type_id_t)d[k].tag;
            k += 1u + ((t >= KQVM_USER_TYPE_ID_START && kqvm_vm_is_composite_tag(vm, t)) ? kqvm_vm_composite_slots(vm, t) : 0u);
        }
    }
    for (unsigned i = 0; i < n; i++) {
        kqvm_type_id_t t = (kqvm_type_id_t)d[at[i]].tag;
        size_t sz = (t >= KQVM_USER_TYPE_ID_START && kqvm_rtti_is_value_composite(cpu->rtti, t))
                        ? KQVM_SLOT_SIZE(kqvm_rtti_type_size(cpu->rtti, t))
                        : kqvm_primitive_slot_size(t);
        if (sz == 0) return 0;
        need += sz;
    }
    /* the frames end at the highest window in use: stay above it */
    if ((size_t)((uint8_t*)(vm->base + vm->fn->frame_size) - mem->buf) + need > sp) return 0;
    size_t reply = sp - KQVM_NATIVE_REPLY_BYTES;
    memset(mem->buf + reply, 0, KQVM_NATIVE_REPLY_BYTES);
    sp = reply;
    for (unsigned i = n; i > 0; i--) {         /* the first argument is pushed last */
        const kqvm_slot_t* a = &d[at[i - 1]];
        kqvm_type_id_t t = (kqvm_type_id_t)a->tag;
        if (t >= KQVM_USER_TYPE_ID_START && kqvm_rtti_is_value_composite(cpu->rtti, t)) {
            size_t width = kqvm_rtti_type_size(cpu->rtti, t);
            size_t sz = KQVM_SLOT_SIZE(width);
            sp -= sz;
            memset(mem->buf + sp, 0, sz);
            kqvm_slot_put_tag(mem->buf + sp, t);
            memcpy(mem->buf + sp + KQVM_SLOT_TAG_BYTES, (const uint8_t*)(a + 1), width);
        } else {
            sp = kqvm_stack_push(mem, sp, kqvm_vm_val_of(a));
        }
    }
    uint64_t saved_sp = cpu->r[KQVM_REG_SP].as.u64;
    uint64_t outer_native_sp = vm->native_sp;               /* a native that runs a nested call */
    cpu->r[KQVM_REG_SP].as.u64 = (uint64_t)sp;
    vm->native_sp = (uint64_t)sp;
#if KQVM_ENABLE_PROFILE
    uint64_t prof_began_ = kqvm_profile_native_begin(vm, native_id);
    int ok = kqvm_native_call(cpu, native_id);
    kqvm_profile_native_end(vm, native_id, prof_began_);
#else
    int ok = kqvm_native_call(cpu, native_id);
#endif
    vm->native_sp = outer_native_sp;
    cpu->r[KQVM_REG_SP].as.u64 = saved_sp;
    if (!ok) return 0;
    /* the reply, if the native wrote one (an empty slot reads as tag 0 = int8 0:
     * a native without a result leaves d untouched only when the tag is NONE) */
    kqvm_type_id_t tag = kqvm_slot_tag(mem->buf + reply);
    if (tag == KQVM_TYPE_NONE ||
        (tag == 0 && mem->buf[reply + KQVM_SLOT_TAG_BYTES] == 0 && mem->buf[reply + KQVM_SLOT_TAG_BYTES + 1] == 0)) {
        return 1;
    }
    if (kqvm_rtti_is_value_composite(cpu->rtti, (kqvm_type_id_t)tag)) {
        size_t width = kqvm_rtti_type_size(cpu->rtti, (kqvm_type_id_t)tag);
        if (KQVM_SLOT_TAG_BYTES + width > KQVM_NATIVE_REPLY_BYTES) return 0;
        d->tag = tag; d->aux = 0; d->v.u = 0;
        memcpy((uint8_t*)(d + 1), mem->buf + reply + KQVM_SLOT_TAG_BYTES, width);
        return 1;
    }
    kqvm_vm_slot_of(d, kqvm_slot_decode(mem->buf + reply));
    return 1;
}

/* ---- the loop ----------------------------------------------------------- */

static int kqvm_vm_grow_calls(kqvm_vm_t* vm) {
    size_t cap = vm->call_cap * 2;
    kqvm_ci_t* n = (kqvm_ci_t*)pal_alloc(cap * sizeof(kqvm_ci_t));
    if (n == NULL) {
        return 0;
    }
    memcpy(n, vm->calls, vm->depth * sizeof(kqvm_ci_t));
    pal_free(vm->calls);
    vm->calls = n;
    vm->call_cap = cap;
    return 1;
}

/* Wraps an int64 into the narrow type `t`; anything else is returned as is. */
static int64_t kqvm_vm_narrow_int(int64_t v, kqvm_type_id_t t) {
    switch (t) {
        case KQVM_TYPE_INT8: return (int8_t)v;
        case KQVM_TYPE_INT16: return (int16_t)v;
        case KQVM_TYPE_INT32: return (int32_t)v;
        case KQVM_TYPE_UINT8: return (uint8_t)v;
        case KQVM_TYPE_UINT16: return (uint16_t)v;
        case KQVM_TYPE_UINT32: return (int64_t)(uint32_t)v;
        default: return v;
    }
}

/* Direct-threaded dispatch: the GCC/Clang address-of-label extension, as cpu.c
 * (the -Wpedantic warning is silenced around this function only). */
#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wgnu-label-as-value"
#pragma clang diagnostic ignored "-Wgnu-designator"
#elif defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wpedantic"
#endif

/* Out of the interpreter's loop, so that its registers and its layout stay as they were. */
#if defined(__GNUC__) || defined(__clang__)
#define KQVM_OUT_OF_LOOP __attribute__((noinline, cold))
#elif defined(_MSC_VER)
#define KQVM_OUT_OF_LOOP __declspec(noinline)
#else
#define KQVM_OUT_OF_LOOP
#endif

/* The streams' instructions, the frames synced. SNEXT A B / SNEXTW A B C: a stream's next value
 * (`for await`), R[A] whether one came, R[A+1] the value (a struct or a tuple in the slots
 * after it), R[A] false at the end; SNEXTW waits at most R[C] ms. SYIELD A: R[A] given to the
 * reader of the stream the running message answers, the producer waiting for room past its
 * credits. Each wait is a correlation of its own. 1 to go on (a worker may have asked to
 * yield: the value comes with the resume); 0 when the CPU faulted, with an exception as
 * uncaught or not. */
static int kqvm_vm_stream_op_do(kqvm_vm_t* vm, uint32_t w) {
    kqvm_cpu_t* cpu = vm->cpu;
    kqvm_slot_t* ra = &vm->base[KQVM_A(w)];
    uint8_t op = (uint8_t)KQVM_OP(w);
    uint64_t wait;
    if (op == KQVM_OP_SYIELD) {
        int given = kqvm_vm_stream_yield(vm, ra, &wait);
        if (given < 0) return 0;                                      /* cancelled, or a value that crosses no actor */
        if (given > 0 && !kqvm_actor_wait_for_correlation(cpu, wait, (uint8_t)KQVM_WAIT_REG, op, 0)) return 0;
        return 1;
    }
    if (KQVM_A(w) + 2u > vm->fn->frame_size) { cpu->status = KQVM_STATUS_FAULTED; return 0; }
    uint32_t within_ms = 0;
    if (op == KQVM_OP_SNEXTW) {
        int64_t ms = vm->base[KQVM_C(w)].v.i;
        if (ms < 0) {
            static const char negative[] = "within: a negative time limit";
            (void)kqvm_cpu_throw_exception_with_message(cpu, op, "koloq_actor_exception", negative, sizeof negative - 1);
            return 0;
        }
        within_ms = ms == 0 ? 1u : ms > (int64_t)UINT32_MAX ? UINT32_MAX : (uint32_t)ms;
    }
    if (!kqvm_vm_before_await(vm)) return 0;                           /* onBeforeAwait raised: in place of the wait */
    int next = kqvm_vm_stream_next(vm, vm->base[KQVM_B(w)].v.u, &wait);
    if (next == -2) return 0;                                         /* its call refused: the exception raised */
    if (next < 0) {
        pal_print_err("kqvm: invalid or already-consumed stream handle\n");
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    if (next == 0) {
        ra[0].tag = KQVM_TYPE_BOOL; ra[0].aux = 0; ra[0].v.u = 0;
        ra[1].tag = KQVM_TYPE_NONE; ra[1].aux = 0; ra[1].v.u = 0;
        return 1;
    }
    vm->wait_slot = (uint8_t)(KQVM_A(w) + 1u);
    if (!kqvm_actor_wait_for_correlation(cpu, wait, (uint8_t)KQVM_WAIT_REG, op, within_ms)) return 0;
    if (cpu->has_pending_yield || cpu->status != KQVM_STATUS_RUNNING) return 1;
    ra = &vm->base[KQVM_A(w)];                                          /* an exception may have unwound */
    kqvm_vm_slot_of(&ra[1], cpu->r[KQVM_WAIT_REG]);
    ra[0].tag = KQVM_TYPE_BOOL; ra[0].aux = 0; ra[0].v.u = ra[1].tag != KQVM_TYPE_NONE ? 1u : 0u;
    kqvm_vm_reply_to_slot(vm, &ra[1]);
    return 1;
}

/* kqvm_vm_stream_op_do, then what the loop does after a wait: an exception it raised goes
 * through this VM's tries (1, the frames at the handler), a worker that waits yields, a fault
 * ends the run -- 0, with cpu->status and the opcode of the fault set. */
static KQVM_OUT_OF_LOOP int kqvm_vm_stream_op(kqvm_vm_t* vm, uint32_t w) {
    kqvm_cpu_t* cpu = vm->cpu;
    if (!kqvm_vm_stream_op_do(vm, w)) {
        if (cpu->status == KQVM_STATUS_FAULTED && cpu->last_uncaught_exc_addr != 0 && kqvm_vm_reraise_uncaught(vm) == 1) {
            return 1;
        }
        if (cpu->status == KQVM_STATUS_RUNNING) cpu->status = KQVM_STATUS_FAULTED;
        vm->fault_opcode = (uint8_t)KQVM_OP(w);
        return 0;
    }
    if (cpu->has_pending_yield) {
        cpu->has_pending_yield = 0;
        cpu->status = KQVM_STATUS_YIELDED;
        return 0;
    }
    if (cpu->status != KQVM_STATUS_RUNNING) {
        vm->fault_opcode = (uint8_t)KQVM_OP(w);
        return 0;
    }
    return 1;
}

kqvm_status_t kqvm_vm_run(kqvm_vm_t* vm, uint64_t max_steps) {
    kqvm_cpu_t* cpu = vm->cpu;
    vm->rest_sp = cpu->r[KQVM_REG_SP].as.u64;
    kqvm_slot_t* base = vm->base;
    const kqvm_fn_t* fn = vm->fn;
    const kqvm_prog_t* mod = kqvm_vm_module_of(vm, fn);   /* the running function's module */
    const uint32_t* pc = vm->pc;
    kqvm_slot_t* const stack_end = vm->stack + vm->stack_slots;
    uint64_t steps = 0;
    uint32_t w = 0;
    uint32_t kx = 0, nx = 0;     /* a wide form's K index and count, or the short form's B and C */
#if KQVM_ENABLE_PROFILE
    uint32_t prof_left = 1;          /* nvmprof: instructions before its hook (a register, not memory) */
#endif

#define R(k)      base[(k)]
#define RA        R(KQVM_A(w))
#define RB        R(KQVM_B(w))
#define RC        R(KQVM_C(w))
#define SYNC()    do { vm->base = base; vm->fn = fn; vm->pc = pc; vm->steps += steps; steps = 0; } while (0)
#define FAULT()   do { SYNC(); vm->fault_opcode = (uint8_t)KQVM_OP(w); cpu->fault_opcode = vm->fault_opcode; cpu->status = KQVM_STATUS_FAULTED; return cpu->status; } while (0)
/* The value is computed BEFORE the tag is written: the destination may be one of
 * the operands (`eq r1, s, r1`), and a comparison of references reads the tags. */
#define SET_I32(slot, x) do { int32_t set_v_ = (int32_t)(x); (slot).tag = KQVM_TYPE_INT32; (slot).v.i = set_v_; } while (0)
#define SET_I64(slot, x) do { int64_t set_v_ = (int64_t)(x); (slot).tag = KQVM_TYPE_INT64; (slot).v.i = set_v_; } while (0)
#define SET_F64(slot, x) do { double set_v_ = (x); (slot).tag = KQVM_TYPE_FLOAT64; (slot).v.f = set_v_; } while (0)
/* A 64-bit result tagged by its first operand: a uint64 stays one (an int64 tag made every uint64 print signed). */
#define SET_L(slot, src, x) do { int64_t set_v_ = (int64_t)(x); uint32_t set_t_ = (src).tag == KQVM_TYPE_UINT64 ? KQVM_TYPE_UINT64 : KQVM_TYPE_INT64; (slot).tag = set_t_; (slot).v.i = set_v_; } while (0)
#define SET_BOOL(slot, x) do { int set_v_ = (x) ? 1 : 0; (slot).tag = KQVM_TYPE_BOOL; (slot).v.i = set_v_; } while (0)
/* Raises a standard exception from the instruction in flight, or faults when the
 * program registers no such class; then resumes at the handler or ends the run. */
#define THROW_NAMED(name, msg) do {                                                                  \
    SYNC();                                                                                          \
    if (!kqvm_vm_throw_named(vm, (name), (msg), kqvm_vm_pc_index(fn, pc))) {                        \
        if (vm->uncaught != 0) { vm->fault_opcode = (uint8_t)KQVM_OP(w); cpu->last_uncaught_exc_addr = vm->uncaught; cpu->status = KQVM_STATUS_FAULTED; return cpu->status; } \
        FAULT();                                                                                     \
    }                                                                                                \
    base = vm->base; fn = vm->fn; pc = vm->pc; mod = kqvm_vm_module_of(vm, fn);                                                       \
    NEXT();                                                                                          \
} while (0)
/* A standard exception with a formatted message (the index and the length of a bounds error). */
#define THROW_NAMED_FMT(name, ...) do {                                                              \
    char throw_msg_[160];                                                                            \
    snprintf(throw_msg_, sizeof throw_msg_, __VA_ARGS__);                                            \
    THROW_NAMED((name), throw_msg_);                                                                 \
} while (0)
/* Whether the global `g` of `rt` is one a limited actor may not write: its mask refuses the
 * whole process, the global is not CONSTANT, and the code is not its module's __init__. */
#define GLOBAL_REFUSED(rt, g) ((cpu->native_mask->classes & KQVM_NATIVE_CLASS_BIT(KQVM_NATIVE_PROCESS)) != 0 && \
    ((rt)->globals[(g)].flags & KQVM_GLOBAL_CONSTANT) == 0 && !kqvm_vm_in_module_init((rt), fn))
/* A limited actor reads the process's globals, never writes them (Actor Mesh 7.3 rule 11): the
 * host's audit hears of it, then it raises, naming the global. */
#define REFUSE_GLOBAL(rt, g, how) do {                                                               \
    const char* gname_ = kqvm_rtti_string((rt), (rt)->globals[(g)].name_idx);                         \
    kqvm_audit(cpu->actor_id, "global", gname_ != NULL ? gname_ : "?");                               \
    THROW_NAMED_FMT("koloq_capability_exception", "%s the global %s is refused to this actor by its mask", \
                    (how), gname_ != NULL ? gname_ : "?");                                           \
} while (0)
/* A limited actor's runtime call its mask refuses: the host's audit hears of it, then it raises. */
#define REFUSE_SYSCALL(function) do {                                                                \
    char refused_[48];                                                                               \
    snprintf(refused_, sizeof refused_, "the runtime call 0x%03X", (unsigned)(function));            \
    kqvm_audit(cpu->actor_id, "runtime call", refused_);                                              \
    THROW_NAMED_FMT("koloq_capability_exception", "%s is refused to this actor by its mask", refused_); \
} while (0)
#define RAISE_OR_END(exc, type) do {                                                                 \
    SYNC();                                                                                          \
    if (!kqvm_vm_raise(vm, (exc), (type), kqvm_vm_pc_index(fn, pc), UINT32_MAX)) {                   \
        vm->fault_opcode = (uint8_t)KQVM_OP(w); cpu->last_uncaught_exc_addr = vm->uncaught; cpu->status = KQVM_STATUS_FAULTED; return cpu->status; \
    }                                                                                                \
    base = vm->base; fn = vm->fn; pc = vm->pc; mod = kqvm_vm_module_of(vm, fn);                                                       \
    NEXT();                                                                                          \
} while (0)
/* An exception the runtime raised under this instruction -- a native, or a
 * callee's failure the actor engine delivers to a wait (kqvm_actor_raise_callee_
 * failure) -- found no handler on the CPU and left it FAULTED with it as
 * uncaught: raised again through this VM's tries, as an object of this VM (its
 * vtable word made ours: the engine built it on the runtime's path, or a transfer
 * copied another VM's word). A FAULTED CPU without one ends the run as before. */
#define RERAISE_UNCAUGHT_OR_END() do {                                                               \
    if (cpu->status == KQVM_STATUS_FAULTED && cpu->last_uncaught_exc_addr != 0) {                     \
        SYNC();                                                                                      \
        if (kqvm_vm_reraise_uncaught(vm) == 1) {                                                     \
            base = vm->base; fn = vm->fn; pc = vm->pc; mod = kqvm_vm_module_of(vm, fn);              \
            NEXT();                                                                                  \
        }                                                                                            \
    }                                                                                                \
    if (cpu->status == KQVM_STATUS_FAULTED) { vm->fault_opcode = (uint8_t)KQVM_OP(w); return cpu->status; } \
} while (0)
/* No compaction on an allocation that failed: the compactor moves what base's `ptr` slots and
 * fields (untyped addresses: the maps' headers, buckets and entries) still name, and patches
 * nothing there (a GC lot: ADDRESS references that name an object's start rewritten, interior
 * ones pinned). Until then kqvm collects, never compacts, outside the compaction stress build. */
/* An actor's wait on a worker: the engine recorded the pending wait and asked for
 * a yield; the loop stops here, the frames as they are, and resumes at `pc`. */
#define YIELD_IF_ASKED() do {                                                                        \
    if (cpu->has_pending_yield) {                                                                    \
        cpu->has_pending_yield = 0;                                                                  \
        SYNC();                                                                                      \
        cpu->status = KQVM_STATUS_YIELDED;                                                            \
        return cpu->status;                                                                          \
    }                                                                                                \
} while (0)
/* The compaction stress build (bin/kqvm_compactstress's -DKQVM_GC_COMPACT_STRESS):
 * a compaction due since the last allocation runs between two instructions, the
 * frames synced, at this safepoint; the compactor patches
 * the slots through kqvm_vm_stack_walk (the stack is in the memory image). */
#ifdef KQVM_GC_COMPACT_STRESS
#define COMPACT_IF_DUE() do {                                                                        \
    if (cpu->compact_stress_due && cpu->nested_call_depth == 0 && !cpu->gc_suspended) {              \
        SYNC();                                                                                      \
        cpu->compact_stress_due = 0;                                                                 \
        vm->between_instructions = 1;                                                                \
        kqvm_gc_compact(cpu, NULL, NULL);                                                             \
        vm->between_instructions = 0;                                                                \
    }                                                                                                \
} while (0)
#else
#define COMPACT_IF_DUE() do { } while (0)
#endif
/* An allocation that fails after the collections: the heap may be fragmented (a tight heap
 * and the copies of the value semantics: `locale/data`, the "heap nearly full" tests)
 * -- compacted at this safepoint, the frames synced and the slots patched, and the
 * instruction, which wrote nothing yet, run again from its first word (`words`: its
 * length, 2 with an iAx extension); twice at most in a row at one instruction, then the
 * exhaustion it is. Not under a suspension or a nested run. */
/* An instruction that may retry after a compaction succeeded: its next failure is a new one, not one "in a row"
 * (`var c = big` in a loop: the third compaction of the loop, each at the same `aown`, faulted -- 340 under a
 * small heap). */
#define RETRY_OK() (vm->compact_retry_pc = NULL)
/* The fault it ends with keeps `heap_exhausted` as the failure left it: set, the launcher names
 * an out of heap (KQVM-E302), not a "fault at opcode" (E304); clear (a pure native that failed
 * otherwise), the fault it is. A site whose failure is an out of heap the flag does not show (a
 * copy under suspension: KQVM_ARRCOPY_HEAP) signals it first (kqvm_cpu_signal_heap_exhausted). */
#define COMPACT_RETRY_OR_FAULT(words) do {                                                           \
    const uint32_t* retry_at_ = pc - (words);                                                        \
    const uint8_t out_of_heap_ = cpu->heap_exhausted;                                                \
    if (cpu->gc_suspended || cpu->nested_call_depth > 0) FAULT();                                    \
    if (vm->compact_retry_pc == retry_at_) { if (++vm->compact_retry_count > 2) FAULT(); }           \
    else { vm->compact_retry_pc = retry_at_; vm->compact_retry_count = 1; }                          \
    SYNC();                                                                                          \
    cpu->heap_exhausted = 0; cpu->has_pending_yield = 0;                                             \
    if (!kqvm_gc_compact(cpu, NULL, NULL)) { cpu->heap_exhausted = out_of_heap_; FAULT(); }           \
    base = vm->base; fn = vm->fn; mod = kqvm_vm_module_of(vm, fn);                                   \
    pc = retry_at_;                                                                                  \
    NEXT();                                                                                          \
} while (0)
/* A value of type `t` read from memory at `addr` into `dst`. A variant holding a struct, read
 * from the heap, is copied into a block of its own (kqvm_vm_load_typed): the frame is synced
 * first for the collection that allocation may run. Out of heap, an instruction `words` long is
 * retried after a compaction; with `words` 0, or where no retry is allowed, it faults. */
#define LOAD_TYPED_OR_FAULT(dst, addr, t, words) do {                                                \
    SYNC();                                                                                          \
    if (!kqvm_vm_load_typed(vm, &(dst), (addr), (t))) {                                               \
        if (cpu->heap_exhausted && (words) > 0) COMPACT_RETRY_OR_FAULT(words);                       \
        FAULT();                                                                                     \
    }                                                                                                \
} while (0)
/* The opcodes and the labels of their bodies, one list: the table of the direct-threaded
 * dispatch (GCC/Clang), or the cases of the switch MSVC dispatches with, since it has no
 * address-of-label. NEXT() goes to either the same way (KQVM_DISPATCH_GOTO). */
#define KQVM_OPCODE_LABELS(X) \
    X(MOVE) X(LOADI) X(LOADK) X(NARROW) X(ADDI) X(ADDIK) X(SUBI) X(SUBIK) X(MULI) X(MULIK) X(DIVI) \
    X(DIVIK) X(MODI) X(MODIK) X(FDIVI) X(NEGI) X(DIVU32) X(MODU32) X(ADDL) X(ADDLK) X(SUBL) X(SUBLK) \
    X(MULL) X(MULLK) X(DIVL) X(DIVLK) X(MODL) X(MODLK) X(FDIVL) X(NEGL) X(DIVU64) X(MODU64) X(ADDF) \
    X(SUBF) X(MULF) X(DIVF) X(MODF) X(FDIVF) X(NEGF) X(I2F) X(F2I) X(ANDI) X(ANDIK) X(ORI) X(ORIK) \
    X(XORI) X(NOTI) X(SHLI) X(SHLIK) X(SHRI) X(SHRIK) X(SHRUI) X(ANDL) X(ANDLK) X(ORL) X(ORLK) X(XORL) \
    X(NOTL) X(SHLL) X(SHLLK) X(SHRL) X(SHRLK) X(SHRUL) X(EQI) X(NEI) X(LTI) X(LEI) X(LTU) X(LEU) X(EQF) \
    X(NEF) X(LTF) X(LEF) X(JMP) X(JZ) X(JNZ) X(JEQI) X(JNEI) X(JLTI) X(JLEI) X(JLTU) X(JLEU) X(JEQIK) \
    X(JNEIK) X(JLTIK) X(JLEIK) X(JGTIK) X(JGEIK) X(JEQF) X(JNEF) X(JLTF) X(JLEF) X(CALLK) X(CALLX) \
    X(RET) X(RET0) X(NOP) X(HALT) X(SYSCALL) X(SYSCALLK) X(ASPAWN) X(ASPAWNP) X(ASPAWNW) X(ACALL) X(ACALLW) X(ACALLWW) X(FWAITW) X(AEMIT) X(ASUB) X(ASUBFROM) X(AUNSUB) \
    X(ACALLA) X(ASELF) X(ASENDER) X(FWAIT) X(ATIMER) X(AONCE) X(ACANCEL) X(ACANCELALL) X(AHASTIMER) \
    X(EXC) X(TRY) X(TRYEND) X(FINALLY) X(FINALLYEND) X(THROW) X(RETHROW) X(LOADG) X(STOREG) X(LEA) \
    X(LEAG) X(EQR) X(NER) X(LTS) X(LES) X(ISNIL) X(JEQR) X(JNER) X(JNIL) X(JNNIL) X(CALLN) X(CALLR) \
    X(CALLM) X(CALLB) X(LOADFN) X(CAST) X(ISTYPE) X(ISFROM) X(ISA) X(NEWOBJ) X(NEWSTR) X(GETF) X(SETF) \
    X(SGETF) X(SSETF) X(GETFX) X(SETFX) X(SGETFX) X(SSETFX) X(NEWARR) X(LEN) X(CAP) X(GETI) X(SETI) \
    X(APUSH) X(APOP) X(SLEN) X(SCAT) X(SCMP) X(SGET) X(SSLICE) X(SSET) X(SCOPY) X(SMEM) X(CLONE) \
    X(MEMCPY) X(AINSERT) X(AREMOVE) X(ACLONE) X(ACOPY) X(AOWN) X(AGETRANGE) X(ASETRANGE) X(AITEMADDR) \
    X(MPUT) X(MGET) X(MHAS) X(NEWARRX) X(ASPAWNX) X(ASPAWNPX) X(ASPAWNWX) X(ACALLX) X(ACALLWX) X(ACALLAX) X(ACALLWWX) \
    X(AEMITX) X(ASUBX) X(ASUBFROMX) X(AUNSUBX) X(SNEXT) X(SNEXTW) X(SYIELD)
#if defined(_MSC_VER)
#define KQVM_DISPATCH_GOTO() goto kqvm_dispatch_
#else
#define KQVM_DISPATCH_GOTO() goto *table[KQVM_OP(w)]
#endif
#define NEXT()    do { COMPACT_IF_DUE(); if (max_steps != 0 && ++steps >= max_steps) { SYNC(); return KQVM_STATUS_RUNNING; } KQVM_DEBUG_HOOK(cpu); w = *pc++; KQVM_PROFILE_OP(vm, fn, pc, KQVM_OP(w)); KQVM_DISPATCH_GOTO(); } while (0)

#if defined(_MSC_VER)
    NEXT();
kqvm_dispatch_:
    switch (KQVM_OP(w)) {
#define KQVM_DISPATCH_CASE(op) case KQVM_OP_##op: goto L_##op;
    KQVM_OPCODE_LABELS(KQVM_DISPATCH_CASE)
#undef KQVM_DISPATCH_CASE
    default: goto L_UNIMPLEMENTED;
    }
#else
    static const void* table[256] = {
#define KQVM_TABLE_ENTRY(op) [KQVM_OP_##op] = &&L_##op,
        KQVM_OPCODE_LABELS(KQVM_TABLE_ENTRY)
#undef KQVM_TABLE_ENTRY
    };

    static int holes_filled = 0;                /* first call: the holes fault (NOP + 1 is HALT, a filled entry: the old test never ran) */
    if (!holes_filled) {
        for (unsigned i = 0; i < 256; i++) {
            if (table[i] == NULL) table[i] = &&L_UNIMPLEMENTED;
        }
        holes_filled = 1;
    }

    NEXT();
#endif

    /* moves and loads */
/* The streams (kqvm_vm_stream_op, out of this loop): SNEXT, SNEXTW, SYIELD -- here, before the
 * other handlers, where they leave the loop as fast as without them (measured). */
L_SNEXT:
L_SNEXTW:
L_SYIELD: {
    SYNC();
    if (!kqvm_vm_stream_op(vm, w)) return cpu->status;               /* faulted, or a worker that yields */
    base = vm->base; fn = vm->fn; pc = vm->pc; mod = kqvm_vm_module_of(vm, fn);
    goto L_NOP;                                                      /* its NEXT */
}
L_MOVE:   if (kqvm_vm_is_composite_tag(vm, RB.tag)) {
              uint32_t n = 1u + kqvm_vm_composite_slots(vm, (kqvm_type_id_t)RB.tag);
              if ((&RA > &RB ? &RA : &RB) + n > stack_end) FAULT();   /* V1b: both operands are frame slots, above the region's start */
              memmove(&RA, &RB, n * sizeof(kqvm_slot_t));
          } else { RA = RB; }
          NEXT();
L_LOADI:  { int32_t v = KQVM_SBX(w); RA.v.i = v; if (RA.tag != KQVM_TYPE_INT64 && RA.tag != KQVM_TYPE_INT32) RA.tag = KQVM_TYPE_INT32; NEXT(); }
L_LOADK:  { uint32_t k = KQVM_BX(w); if (k >= fn->k_count) FAULT(); RA = fn->k[k]; NEXT(); }
L_NARROW: { kqvm_type_id_t t = (kqvm_type_id_t)KQVM_C(w);
            if (t == KQVM_TYPE_FLOAT32) { RA.tag = KQVM_TYPE_FLOAT32; RA.v.f = (double)(float)RB.v.f; }
            else { RA.tag = t; RA.v.i = kqvm_vm_narrow_int(RB.v.i, t); }
            NEXT(); }

    /* int32 */
L_ADDI:   SET_I32(RA, (int32_t)((uint32_t)RB.v.i + (uint32_t)RC.v.i)); NEXT();
L_ADDIK:  SET_I32(RA, (int32_t)((uint32_t)RB.v.i + (uint32_t)KQVM_SC(w))); NEXT();
L_SUBI:   SET_I32(RA, (int32_t)((uint32_t)RB.v.i - (uint32_t)RC.v.i)); NEXT();
L_SUBIK:  SET_I32(RA, (int32_t)((uint32_t)RB.v.i - (uint32_t)KQVM_SC(w))); NEXT();
L_MULI:   SET_I32(RA, (int32_t)((uint32_t)RB.v.i * (uint32_t)RC.v.i)); NEXT();
L_MULIK:  SET_I32(RA, (int32_t)((uint32_t)RB.v.i * (uint32_t)KQVM_SC(w))); NEXT();
L_DIVI:   { int32_t d = (int32_t)RC.v.i; if (d == 0) THROW_NAMED("koloq_division_by_zero_exception", "division by zero"); int32_t a = (int32_t)RB.v.i;
            SET_I32(RA, (a == INT32_MIN && d == -1) ? INT32_MIN : a / d); NEXT(); }
L_DIVIK:  { int32_t d = KQVM_SC(w); if (d == 0) THROW_NAMED("koloq_division_by_zero_exception", "division by zero"); int32_t a = (int32_t)RB.v.i;
            SET_I32(RA, (a == INT32_MIN && d == -1) ? INT32_MIN : a / d); NEXT(); }
L_MODI:   { int32_t d = (int32_t)RC.v.i; if (d == 0) THROW_NAMED("koloq_division_by_zero_exception", "division by zero"); int32_t a = (int32_t)RB.v.i;
            SET_I32(RA, (d == -1) ? 0 : a % d); NEXT(); }
L_MODIK:  { int32_t d = KQVM_SC(w); if (d == 0) THROW_NAMED("koloq_division_by_zero_exception", "division by zero"); int32_t a = (int32_t)RB.v.i;
            SET_I32(RA, (d == -1) ? 0 : a % d); NEXT(); }
L_FDIVI:  { int32_t d = (int32_t)RC.v.i; if (d == 0) THROW_NAMED("koloq_division_by_zero_exception", "division by zero"); int32_t a = (int32_t)RB.v.i;
            int32_t q = (a == INT32_MIN && d == -1) ? INT32_MIN : a / d; if ((a % d != 0) && ((a < 0) != (d < 0))) q--;
            SET_I32(RA, q); NEXT(); }
L_NEGI:   SET_I32(RA, (int32_t)(0u - (uint32_t)RB.v.i)); NEXT();
L_DIVU32: { uint32_t d = (uint32_t)RC.v.i; if (d == 0) FAULT(); RA.tag = KQVM_TYPE_UINT32; RA.v.i = (int64_t)((uint32_t)RB.v.i / d); NEXT(); }
L_MODU32: { uint32_t d = (uint32_t)RC.v.i; if (d == 0) FAULT(); RA.tag = KQVM_TYPE_UINT32; RA.v.i = (int64_t)((uint32_t)RB.v.i % d); NEXT(); }

    /* int64 */
L_ADDL:   SET_L(RA, RB, (int64_t)((uint64_t)RB.v.i + (uint64_t)RC.v.i)); NEXT();
L_ADDLK:  SET_L(RA, RB, (int64_t)((uint64_t)RB.v.i + (uint64_t)(int64_t)KQVM_SC(w))); NEXT();
L_SUBL:   SET_L(RA, RB, (int64_t)((uint64_t)RB.v.i - (uint64_t)RC.v.i)); NEXT();
L_SUBLK:  SET_L(RA, RB, (int64_t)((uint64_t)RB.v.i - (uint64_t)(int64_t)KQVM_SC(w))); NEXT();
L_MULL:   SET_L(RA, RB, (int64_t)((uint64_t)RB.v.i * (uint64_t)RC.v.i)); NEXT();
L_MULLK:  SET_L(RA, RB, (int64_t)((uint64_t)RB.v.i * (uint64_t)(int64_t)KQVM_SC(w))); NEXT();
L_DIVL:   { int64_t d = RC.v.i; if (d == 0) THROW_NAMED("koloq_division_by_zero_exception", "division by zero"); int64_t a = RB.v.i;
            SET_L(RA, RB, (a == INT64_MIN && d == -1) ? INT64_MIN : a / d); NEXT(); }
L_DIVLK:  { int64_t d = KQVM_SC(w); if (d == 0) THROW_NAMED("koloq_division_by_zero_exception", "division by zero"); int64_t a = RB.v.i;
            SET_I64(RA, (a == INT64_MIN && d == -1) ? INT64_MIN : a / d); NEXT(); }
L_MODL:   { int64_t d = RC.v.i; if (d == 0) THROW_NAMED("koloq_division_by_zero_exception", "division by zero"); SET_I64(RA, (d == -1) ? 0 : RB.v.i % d); NEXT(); }
L_MODLK:  { int64_t d = KQVM_SC(w); if (d == 0) THROW_NAMED("koloq_division_by_zero_exception", "division by zero"); SET_I64(RA, (d == -1) ? 0 : RB.v.i % d); NEXT(); }
L_FDIVL:  { int64_t d = RC.v.i; if (d == 0) THROW_NAMED("koloq_division_by_zero_exception", "division by zero"); int64_t a = RB.v.i;
            int64_t q = (a == INT64_MIN && d == -1) ? INT64_MIN : a / d; if ((a % d != 0) && ((a < 0) != (d < 0))) q--;
            SET_I64(RA, q); NEXT(); }
L_NEGL:   SET_L(RA, RB, (int64_t)(0u - (uint64_t)RB.v.i)); NEXT();
L_DIVU64: { uint64_t d = (uint64_t)RC.v.i; if (d == 0) FAULT(); RA.tag = KQVM_TYPE_UINT64; RA.v.u = (uint64_t)RB.v.i / d; NEXT(); }
L_MODU64: { uint64_t d = (uint64_t)RC.v.i; if (d == 0) FAULT(); RA.tag = KQVM_TYPE_UINT64; RA.v.u = (uint64_t)RB.v.i % d; NEXT(); }

    /* float64 */
L_ADDF:   SET_F64(RA, RB.v.f + RC.v.f); NEXT();
L_SUBF:   SET_F64(RA, RB.v.f - RC.v.f); NEXT();
L_MULF:   SET_F64(RA, RB.v.f * RC.v.f); NEXT();
L_DIVF:   { if (RC.v.f == 0.0) THROW_NAMED("koloq_division_by_zero_exception", "division by zero"); SET_F64(RA, RB.v.f / RC.v.f); NEXT(); }
L_MODF:   { if (RC.v.f == 0.0) THROW_NAMED("koloq_division_by_zero_exception", "division by zero"); SET_F64(RA, fmod(RB.v.f, RC.v.f)); NEXT(); }
L_FDIVF:  SET_F64(RA, floor(RB.v.f / RC.v.f)); NEXT();
L_NEGF:   SET_F64(RA, -RB.v.f); NEXT();
L_I2F:    SET_F64(RA, (double)RB.v.i); NEXT();
L_F2I:    { double x = RB.v.f; if (!(x > -9223372036854775808.0 && x < 9223372036854775808.0)) FAULT(); SET_I64(RA, (int64_t)x); NEXT(); }

    /* bits */
L_ANDI:   SET_I32(RA, (int32_t)RB.v.i & (int32_t)RC.v.i); NEXT();
L_ANDIK:  SET_I32(RA, (int32_t)RB.v.i & KQVM_SC(w)); NEXT();
L_ORI:    SET_I32(RA, (int32_t)RB.v.i | (int32_t)RC.v.i); NEXT();
L_ORIK:   SET_I32(RA, (int32_t)RB.v.i | KQVM_SC(w)); NEXT();
L_XORI:   SET_I32(RA, (int32_t)RB.v.i ^ (int32_t)RC.v.i); NEXT();
L_NOTI:   SET_I32(RA, ~(int32_t)RB.v.i); NEXT();
#define SHIFT_COUNT_OR_THROW(c, n) int64_t n = (c); if (n < 0) THROW_NAMED("koloq_index_out_of_bounds_exception", "negative shift count")
L_SHLI:   { SHIFT_COUNT_OR_THROW(RC.v.i, n); SET_I32(RA, n >= 32 ? 0 : (int32_t)((uint32_t)RB.v.i << (uint32_t)n)); NEXT(); }
L_SHLIK:  { uint32_t n = KQVM_C(w); SET_I32(RA, n >= 32 ? 0 : (int32_t)((uint32_t)RB.v.i << n)); NEXT(); }
L_SHRI:   { SHIFT_COUNT_OR_THROW(RC.v.i, n); SET_I32(RA, n >= 32 ? ((int32_t)RB.v.i < 0 ? -1 : 0) : (int32_t)RB.v.i >> (uint32_t)n); NEXT(); }
L_SHRIK:  { uint32_t n = KQVM_C(w); SET_I32(RA, n >= 32 ? ((int32_t)RB.v.i < 0 ? -1 : 0) : (int32_t)RB.v.i >> n); NEXT(); }
L_SHRUI:  { SHIFT_COUNT_OR_THROW(RC.v.i, n); SET_I32(RA, n >= 32 ? 0 : (int32_t)((uint32_t)RB.v.i >> (uint32_t)n)); NEXT(); }
L_ANDL:   SET_L(RA, RB, RB.v.i & RC.v.i); NEXT();
L_ANDLK:  SET_L(RA, RB, RB.v.i & (int64_t)KQVM_SC(w)); NEXT();
L_ORL:    SET_L(RA, RB, RB.v.i | RC.v.i); NEXT();
L_ORLK:   SET_L(RA, RB, RB.v.i | (int64_t)KQVM_SC(w)); NEXT();
L_XORL:   SET_L(RA, RB, RB.v.i ^ RC.v.i); NEXT();
L_NOTL:   SET_L(RA, RB, ~RB.v.i); NEXT();
L_SHLL:   { SHIFT_COUNT_OR_THROW(RC.v.i, n); SET_L(RA, RB, n >= 64 ? 0 : (int64_t)((uint64_t)RB.v.i << (uint64_t)n)); NEXT(); }
L_SHLLK:  { uint32_t n = KQVM_C(w); SET_L(RA, RB, n >= 64 ? 0 : (int64_t)((uint64_t)RB.v.i << n)); NEXT(); }
L_SHRL:   { SHIFT_COUNT_OR_THROW(RC.v.i, n); SET_L(RA, RB, n >= 64 ? (RB.v.i < 0 ? -1 : 0) : RB.v.i >> (uint64_t)n); NEXT(); }
L_SHRLK:  { uint32_t n = KQVM_C(w); SET_L(RA, RB, n >= 64 ? (RB.v.i < 0 ? -1 : 0) : RB.v.i >> n); NEXT(); }
L_SHRUL:  { SHIFT_COUNT_OR_THROW(RC.v.i, n); SET_L(RA, RB, n >= 64 ? 0 : (int64_t)((uint64_t)RB.v.i >> (uint64_t)n)); NEXT(); }

    /* comparisons producing a bool */
L_EQI:    SET_BOOL(RA, RB.v.i == RC.v.i); NEXT();
L_NEI:    SET_BOOL(RA, RB.v.i != RC.v.i); NEXT();
L_LTI:    SET_BOOL(RA, RB.v.i < RC.v.i); NEXT();
L_LEI:    SET_BOOL(RA, RB.v.i <= RC.v.i); NEXT();
L_LTU:    SET_BOOL(RA, RB.v.u < RC.v.u); NEXT();
L_LEU:    SET_BOOL(RA, RB.v.u <= RC.v.u); NEXT();
L_EQF:    SET_BOOL(RA, RB.v.f == RC.v.f); NEXT();
L_NEF:    SET_BOOL(RA, RB.v.f != RC.v.f); NEXT();
L_LTF:    SET_BOOL(RA, RB.v.f < RC.v.f); NEXT();
L_LEF:    SET_BOOL(RA, RB.v.f <= RC.v.f); NEXT();

    /* jumps. A taken backward jump (a loop's back edge: a JMP, or a conditional one) and a call
     * are where an interruption asked by os.signal.interrupt is raised: every loop and every
     * recursion passes one, and the test costs a sign test on a taken jump, the flag's load
     * only on a backward one. The exception is raised at the jump itself, before pc moves: the
     * handler search reads the instruction before pc, and a jump's target may be the first word
     * of a try or of a function, whose previous word is outside it.
 *
 * Do not reduce JUMP to `pc += off`: the test also keeps a conditional jump a predicted
 * branch. Without it clang (arm64) compiles the conditional jumps branch-free (`csel`), so the
 * next opcode's address waits for the comparison: cmp_loop took 0.294 s instead of 0.170 s
 * (17 more csel, 17 fewer indirect branches). */
#define INTERRUPT_IF_ASKED() do {                                                                 \
    uint8_t interrupt_ = KQVM_FLAG_LOAD(&cpu->interrupt_pending);                                      \
    if (interrupt_) {                                                                                \
        KQVM_FLAG_STORE(&cpu->interrupt_pending, 0);                                                  \
        /* lang.actor.stop: the message ends here, no handler runs (kqvm_actor_abandon_message);     \
         * past the longest a message of its class may run: a fault no handler catches (a flag the  \
         * watchdog raised for a message that ended meanwhile is dropped, out of line) */           \
        if (interrupt_ == KQVM_INTERRUPT_STOP ||                                                     \
            (interrupt_ == KQVM_INTERRUPT_DEADLINE && kqvm_cpu_deadline_fault(cpu))) {                \
            SYNC();                                                                                  \
            cpu->status = interrupt_ == KQVM_INTERRUPT_STOP ? KQVM_STATUS_TERMINATED : KQVM_STATUS_FAULTED; \
            return cpu->status;                                                                      \
        }                                                                                            \
        if (interrupt_ != KQVM_INTERRUPT_DEADLINE) {                                                  \
            THROW_NAMED("os_signal_InterruptedException", "interrupted");                            \
        }                                                                                            \
    }                                                                                                \
} while (0)
#define JUMP(off) do { int32_t jump_off_ = (int32_t)(off); if (jump_off_ < 0) INTERRUPT_IF_ASKED(); pc += jump_off_; } while (0)
L_JMP:    JUMP(KQVM_SBX(w)); NEXT();
L_JZ:     if (RA.v.i == 0) JUMP(KQVM_SBX(w)); NEXT();
L_JNZ:    if (RA.v.i != 0) JUMP(KQVM_SBX(w)); NEXT();
L_JEQI:   if (RA.v.i == RB.v.i) JUMP(KQVM_SC(w)); NEXT();
L_JNEI:   if (RA.v.i != RB.v.i) JUMP(KQVM_SC(w)); NEXT();
L_JLTI:   if (RA.v.i <  RB.v.i) JUMP(KQVM_SC(w)); NEXT();
L_JLEI:   if (RA.v.i <= RB.v.i) JUMP(KQVM_SC(w)); NEXT();
L_JLTU:   if (RA.v.u <  RB.v.u) JUMP(KQVM_SC(w)); NEXT();
L_JLEU:   if (RA.v.u <= RB.v.u) JUMP(KQVM_SC(w)); NEXT();
L_JEQIK:  if (RA.v.i == (int64_t)(int8_t)KQVM_B(w)) JUMP(KQVM_SC(w)); NEXT();
L_JNEIK:  if (RA.v.i != (int64_t)(int8_t)KQVM_B(w)) JUMP(KQVM_SC(w)); NEXT();
L_JLTIK:  if (RA.v.i <  (int64_t)(int8_t)KQVM_B(w)) JUMP(KQVM_SC(w)); NEXT();
L_JLEIK:  if (RA.v.i <= (int64_t)(int8_t)KQVM_B(w)) JUMP(KQVM_SC(w)); NEXT();
L_JGTIK:  if (RA.v.i >  (int64_t)(int8_t)KQVM_B(w)) JUMP(KQVM_SC(w)); NEXT();
L_JGEIK:  if (RA.v.i >= (int64_t)(int8_t)KQVM_B(w)) JUMP(KQVM_SC(w)); NEXT();
L_JEQF:   if (RA.v.f == RB.v.f) JUMP(KQVM_SC(w)); NEXT();
L_JNEF:   if (RA.v.f != RB.v.f) JUMP(KQVM_SC(w)); NEXT();
L_JLTF:   if (RA.v.f <  RB.v.f) JUMP(KQVM_SC(w)); NEXT();
L_JLEF:   if (RA.v.f <= RB.v.f) JUMP(KQVM_SC(w)); NEXT();

/* After a return: the callee's own slots -- its frame past its parameters, which a `var`
 * parameter gives back through, and past the result -- are emptied. The callee emptied them
 * when it was entered, so the caller keeps nothing live there; left as they were, the
 * references the callee held stayed roots of the caller's frame until another call reached
 * them, and kept their objects alive. */
#define RELEASE_CALLEE_SLOTS(from, end) do {                                                 \
    kqvm_slot_t* s_ = (from);                                                                 \
    kqvm_slot_t* e_ = (end);                                                                  \
    for (; s_ < e_; s_++) { s_->tag = KQVM_SLOT_EMPTY; s_->v.i = 0; }                         \
} while (0)
    /* calls: the callee's window starts at A+1; its parameters are already there */
#define ENTER_CALL(calleep) do {                                                              \
    INTERRUPT_IF_ASKED();                                  /* R3: raised at the call, in the caller */ \
    const kqvm_fn_t* callee = (calleep);                                                      \
    kqvm_slot_t* nbase = base + KQVM_A(w) + 1;                                                 \
    if (nbase + callee->frame_size > stack_end) { cpu->stack_exhausted = 1; FAULT(); }        \
    if (vm->depth == vm->call_cap && !kqvm_vm_grow_calls(vm)) { cpu->stack_exhausted = 1; FAULT(); } \
    kqvm_ci_t* ci = &vm->calls[vm->depth++];                                                  \
    ci->ret_pc = pc; ci->base = base; ci->fn = fn; ci->ret_slot = (uint16_t)KQVM_A(w);         \
    for (kqvm_slot_t* s = nbase + callee->param_count, * e = nbase + callee->frame_size; s < e; s++) { \
        s->tag = KQVM_SLOT_EMPTY; s->v.i = 0;                                                  \
    }                                                                                         \
    base = nbase; fn = callee; pc = callee->code; mod = kqvm_vm_module_of(vm, callee);          \
} while (0)
L_CALLR:  { if (RB.v.u == 0) THROW_NAMED("koloq_null_pointer_exception", "call of a nil function value");
            const kqvm_fn_t* c = kqvm_vm_resolve_fnref(vm, RB.v.u);
            { int trace_cr = kqvm_trace_load;
              if (trace_cr) fprintf(stderr, "kqvm: callr through 0x%llx (slot tagged %u): %s\n", (unsigned long long)RB.v.u, (unsigned)RB.tag, c ? "resolved" : "unresolved"); }
            if (c == NULL) FAULT();
            ENTER_CALL(c); NEXT(); }
L_CALLB:  { if (KQVM_BX(w) >= mod->fn_count) FAULT(); ENTER_CALL(&mod->fns[KQVM_BX(w)]); NEXT(); }
L_CALLM: {
    kqvm_slot_t* self = &R(KQVM_A(w) + 1);
    if (self->v.u == 0) THROW_NAMED("koloq_null_pointer_exception", "method of a nil object");
    if (!kqvm_mem_span_in(cpu->mem->size, self->v.u, 8u)) FAULT();
    uint64_t vt = kqvm_vm_object_vtable_word(vm, self->v.u);           /* an object from another heap gets its word here */
    uint32_t slot = KQVM_BX(w);
    if (KQVM_IS_HIDDEN_WORD(vt)) {                                       /* a view (model B): the real class's table for this base */
        uint32_t off = KQVM_HIDDEN_WORD_OFFSET(vt);
        if (off == 0 || off > self->v.u) FAULT();
        uint64_t start = self->v.u - off;
        /* the object's own word, given here when no method was called on the object yet (an
         * object a native made: serialize's decoder, reflection) */
        uint64_t mvt = KQVM_VTABLE_INDEX1(kqvm_vm_object_vtable_word(vm, start));
        if (mvt == 0 || mvt > vm->vtable_count) FAULT();
        SYNC();
        const kqvm_vm_secondary_t* sec = kqvm_vm_secondary(vm, (uint32_t)(mvt - 1), off);
        if (sec == NULL || slot >= sec->count || sec->fns[slot] == NULL) FAULT();
        self->v.u = start + sec->shifts[slot];
        self->tag = sec->self_types[slot];
        ENTER_CALL(sec->fns[slot]);
        NEXT();
    }
    vt = KQVM_VTABLE_INDEX1(vt);
    if (vt == 0 || vt > vm->vtable_count || slot >= vm->vtables[vt - 1].count) FAULT();
    const kqvm_fn_t* target = vm->vtables[vt - 1].fns[slot];
    if (target == NULL) FAULT();
    ENTER_CALL(target);
    NEXT();
}
L_LOADFN: { if (KQVM_BX(w) >= mod->fn_count) FAULT(); RA.tag = KQVM_TYPE_ADDRESS; RA.aux = 0; RA.v.u = KQVM_FNREF(mod->id, KQVM_BX(w)); NEXT(); }
L_CALLK: {
    if (KQVM_BX(w) >= mod->fn_count) FAULT();
    ENTER_CALL(&mod->fns[KQVM_BX(w)]);
    NEXT();
}
L_CALLX: {                                     /* an imported function, bound when the module was loaded */
    if (KQVM_BX(w) >= mod->import_count || mod->imports[KQVM_BX(w)] == NULL) FAULT();
    ENTER_CALL(mod->imports[KQVM_BX(w)]);
    NEXT();
}
L_RET: {
    uint32_t n = 1u + fn->ret_slots;
    kqvm_slot_t* src = &RA;
    { int trace_ret = kqvm_trace_load;
      if (trace_ret && fn->ret_slots) fprintf(stderr, "kqvm: ret of %u slots (tag %u) from fn %u: payload 0x%llx 0x%llx; dst slot %u of a frame of %u, src slot %u\n", (unsigned)n, (unsigned)src->tag, (unsigned)fn->return_type, (unsigned long long)src[1].v.u, n > 2 ? (unsigned long long)src[2].v.u : 0ull, vm->depth ? (unsigned)vm->calls[vm->depth - 1].ret_slot : 0u, vm->depth ? (unsigned)vm->calls[vm->depth - 1].fn->frame_size : 0u, (unsigned)KQVM_A(w)); }
    if (vm->depth == 0) {                      /* the entry function returns: the program ends, an integer its exit code */
        int32_t code = fn->return_type <= KQVM_TYPE_UINT64 ? (int32_t)src->v.i : 0;
        memmove(vm->stack, src, n * sizeof(kqvm_slot_t));
        SYNC(); cpu->halt_code = code; cpu->status = KQVM_STATUS_HALTED; return cpu->status;
    }
    kqvm_ci_t* ci = &vm->calls[vm->depth - 1];
    kqvm_slot_t* dst = ci->base + ci->ret_slot;
    if (n > 1u && dst + n > stack_end) FAULT();   /* V1b: the caller's slots, above the region's start */
    vm->depth--;
    if (n == 1) { *dst = *src; } else { memmove(dst, src, n * sizeof(kqvm_slot_t)); }
    RELEASE_CALLEE_SLOTS(dst + n > base + fn->param_count ? dst + n : base + fn->param_count, base + fn->frame_size);
    base = ci->base; fn = ci->fn; pc = ci->ret_pc; mod = kqvm_vm_module_of(vm, fn);
    if (pc == &vm->sentinel_word) { SYNC(); vm->message_done = 1; return KQVM_STATUS_RUNNING; }   /* a message returned */
    NEXT();
}
L_RET0: {
    if (vm->depth == 0) { SYNC(); cpu->halt_code = 0; cpu->status = KQVM_STATUS_HALTED; return cpu->status; }
    kqvm_ci_t* ci = &vm->calls[--vm->depth];
    RELEASE_CALLEE_SLOTS(base + fn->param_count, base + fn->frame_size);
    base = ci->base; fn = ci->fn; pc = ci->ret_pc; mod = kqvm_vm_module_of(vm, fn);
    if (pc == &vm->sentinel_word) { SYNC(); vm->message_done = 1; return KQVM_STATUS_RUNNING; }
    NEXT();
}

    /* system */
L_NOP:    NEXT();
    /* `syscall d, a, b`: the runtime's syscalls (kqvm_cpu_syscall) with R[d] the
     * function, R[a] and R[b] its arguments; the result, when there is one,
     * comes back in R[d] -- the syscalls write the CPU's register named by
     * arg2 (or r[0]), which the slot takes over (the frames do not use those
     * registers). `syscall d, k, b` names the function by the constant k. */
L_SYSCALL:  { if (cpu->native_mask != NULL && kqvm_mask_refuses_syscall(cpu->native_mask, RA.v.u)) REFUSE_SYSCALL(RA.v.u);
              SYNC(); if (!kqvm_vm_syscall(vm, &RA, RA.v.u, RB.v.u, RC.v.u)) FAULT(); NEXT(); }
L_SYSCALLK: { if (cpu->native_mask != NULL && kqvm_mask_refuses_syscall(cpu->native_mask, (uint64_t)(uint8_t)KQVM_B(w))) REFUSE_SYSCALL((uint64_t)(uint8_t)KQVM_B(w));
              SYNC(); if (!kqvm_vm_syscall(vm, &RA, (uint64_t)(uint8_t)KQVM_B(w), RA.v.u, RC.v.u)) FAULT(); NEXT(); }
L_HALT:   SYNC(); cpu->halt_code = (int32_t)RA.v.i; cpu->status = KQVM_STATUS_HALTED; return cpu->status;

    /* globals and addresses */
L_LOADG: { uint32_t g = KQVM_BX(w); const kqvm_rtti_table_t* rt = mod->rtti != NULL ? mod->rtti : cpu->rtti;
           if (rt == NULL || g >= rt->global_count) FAULT();
           { kqvm_type_id_t st; size_t sw = kqvm_vm_global_scalar_width(vm, rt->globals[g].type_id, rt->globals[g].address, &st);
             if (sw != 0) {                    /* a number, a bool, a char, an enum: one atomic load, no lock */
                 kqvm_vm_load_scalar_global(vm, &RA, rt->globals[g].address, st, sw);
                 RETRY_OK(); NEXT();
             } }
           /* the globals' lock when actors share them (a composite is several words: no torn read);
            * a CONSTANT global is written by its module's __init__ alone, before any actor reads it */
           int constant = (rt->globals[g].flags & KQVM_GLOBAL_CONSTANT) != 0;
           if (!constant) kqvm_mem_global_lock(cpu->mem, rt->globals[g].address);
           int loaded = kqvm_vm_load_typed(vm, &RA, rt->globals[g].address, rt->globals[g].type_id);
           if (!constant) kqvm_mem_global_unlock(cpu->mem, rt->globals[g].address);
           if (!loaded) FAULT();
           /* a FROZEN global's value is read in place by every actor: no copy */
           if ((rt->globals[g].flags & KQVM_GLOBAL_FROZEN) == 0 &&
               cpu->mem->globals != NULL && cpu->mem->globals->root_cpu != NULL && cpu->mem->globals->root_cpu != cpu) {
               /* an actor reading a global that holds an object of the root's heap: a copy in its own heap
                * (kqvm_actor_import_global: a string, an array, a map; a pool string or a scalar as it is) */
               SYNC();
               kqvm_val_t gv = kqvm_vm_val_of(&RA);
               if (!kqvm_actor_import_global(cpu, (size_t)rt->globals[g].address, rt->globals[g].type_id, &gv)) {
                   cpu->heap_exhausted = 0; cpu->has_pending_yield = 0;
                   if (!kqvm_vm_collect(cpu) || !kqvm_actor_import_global(cpu, (size_t)rt->globals[g].address, rt->globals[g].type_id, &gv)) {
                       COMPACT_RETRY_OR_FAULT(1);
                   }
               }
               kqvm_vm_slot_of(&RA, gv);
           }
           RETRY_OK(); NEXT(); }
L_STOREG: { uint32_t g = KQVM_BX(w); const kqvm_rtti_table_t* rt = mod->rtti != NULL ? mod->rtti : cpu->rtti;
            if (rt == NULL || g >= rt->global_count) FAULT();
            if (cpu->native_mask != NULL && GLOBAL_REFUSED(rt, g)) REFUSE_GLOBAL(rt, g, "writing");
            if (kqvm_vm_actor_stores_own_object(cpu, &RA, rt->globals[g].type_id)) {
                /* an actor writing an object of its heap into a global (spec 11.1 rule 6): refused,
                 * not left pointing into that heap */
                const char* gname = kqvm_rtti_string(rt, rt->globals[g].name_idx);
                THROW_NAMED_FMT("koloq_actor_exception",
                                "an actor cannot store an object of its heap in the global %s (only a number, a bool or a literal string)",
                                gname != NULL ? gname : "?");
            }
            { kqvm_type_id_t st; size_t sw = kqvm_vm_global_scalar_width(vm, rt->globals[g].type_id, rt->globals[g].address, &st);
              if (sw != 0 && kqvm_vm_store_scalar_global(vm, rt->globals[g].address, st, sw, &RA)) NEXT(); }
            kqvm_mem_global_lock(cpu->mem, rt->globals[g].address);
            int stored = kqvm_vm_store_typed(vm, rt->globals[g].address, rt->globals[g].type_id, &RA);
            kqvm_mem_global_unlock(cpu->mem, rt->globals[g].address);
            if (!stored) FAULT();
            NEXT(); }
/* lea: the address of a by-value composite's fields (the payload slots after its tag slot),
 * or of a scalar's or a reference's value (the 8 bytes at the slot's offset 8): `&x` of a
 * local passed to a base function that reads `pointer<T>` (`__koloq_array_index_of`) */
L_LEA:  { int composite = kqvm_vm_is_composite_tag(vm, RB.tag);
          if (!composite && RB.tag == KQVM_SLOT_EMPTY) {
              /* an empty slot is a declared composite not written yet (its tag comes with the first
               * field) -- or an int8 local, whose type id is the empty tag's value (0): the function's
               * locals say which (`&n` with `n : int8` gave the address of the next slot) */
              for (uint32_t li = 0; li < fn->local_count; li++) {
                  const kqvm_local_t* l = &fn->locals[li];
                  if (l->slot == KQVM_B(w)) { composite = kqvm_vm_is_composite_tag(vm, kqvm_rtti_true_type_id(cpu->rtti, l->type_id)); break; }
              }
          }
          /* V1b: the address of a composite's payload covers its whole width, inside the slot region */
          if (composite && kqvm_vm_is_composite_tag(vm, RB.tag) &&
              !kqvm_vm_slots_room(vm, &RB, 1u + kqvm_vm_composite_slots(vm, (kqvm_type_id_t)RB.tag))) FAULT();
          RA.tag = KQVM_TYPE_ADDRESS;
          RA.v.u = composite ? kqvm_vm_slot_addr(vm, &RB + 1) : kqvm_vm_slot_addr(vm, &RB) + 8u;
          NEXT(); }
L_LEAG:   { uint32_t g = KQVM_BX(w); const kqvm_rtti_table_t* rt = mod->rtti != NULL ? mod->rtti : cpu->rtti;
            if (rt == NULL || g >= rt->global_count) FAULT();
            /* the address of a global's bytes: what a field is read and written through, refused
             * to a limited actor as its write is */
            if (cpu->native_mask != NULL && GLOBAL_REFUSED(rt, g)) REFUSE_GLOBAL(rt, g, "taking the address of");
            RA.tag = KQVM_TYPE_ADDRESS; RA.v.u = rt->globals[g].address; NEXT(); }

    /* references and strings */
L_EQR:    SET_BOOL(RA, kqvm_vm_ref_equal(vm, &RB, &RC)); NEXT();
L_NER:    SET_BOOL(RA, !kqvm_vm_ref_equal(vm, &RB, &RC)); NEXT();
L_LTS:    { int ok; int c = kqvm_vm_str_cmp(vm, &RB, &RC, &ok); if (!ok) FAULT(); SET_BOOL(RA, c < 0); NEXT(); }
L_LES:    { int ok; int c = kqvm_vm_str_cmp(vm, &RB, &RC, &ok); if (!ok) FAULT(); SET_BOOL(RA, c <= 0); NEXT(); }
L_ISNIL:  SET_BOOL(RA, RB.v.u == 0); NEXT();
L_JEQR:   if (kqvm_vm_ref_equal(vm, &RA, &RB)) JUMP(KQVM_SC(w)); NEXT();
L_JNER:   if (!kqvm_vm_ref_equal(vm, &RA, &RB)) JUMP(KQVM_SC(w)); NEXT();
L_JNIL:   if (RA.v.u == 0) JUMP(KQVM_SBX(w)); NEXT();
L_JNNIL:  if (RA.v.u != 0) JUMP(KQVM_SBX(w)); NEXT();

    /* natives: `calln d, N, n` is the iABx word (A = d, Bx = N) followed by an iAx
     * word holding n, the argument count (the VM has no catalog of arities) */
L_CALLN: {
    uint32_t n = *pc++ >> 8;
    if (KQVM_A(w) + 1u + n > fn->frame_size) FAULT();
    if (cpu->native_mask != NULL && kqvm_mask_refuses_native(cpu->native_mask, KQVM_BX(w))) {
        /* a limited actor: a native its mask refuses raises, and the host's audit hears of it */
        char refused_[64];
        snprintf(refused_, sizeof refused_, "the native 0x%04X (%s)", (unsigned)KQVM_BX(w), kqvm_native_family(KQVM_BX(w)));
        kqvm_audit(cpu->actor_id, "native", refused_);
        THROW_NAMED_FMT("koloq_capability_exception", "%s is refused to this actor by its mask", refused_);
    }
    SYNC();
    int ok = kqvm_vm_call_native(vm, &RA, n, KQVM_BX(w));
    if (cpu->status == KQVM_STATUS_HALTED) return cpu->status;         /* `os.exit`: the program ends with its code (it faulted) */
    if (!ok && cpu->unknown_native) { cpu->fault_native_id = KQVM_BX(w); FAULT(); }   /* reported by the launcher */
    RERAISE_UNCAUGHT_OR_END();                                        /* a native that threw: through this VM's tries */
    if (!ok && cpu->deadline_exceeded && cpu->status == KQVM_STATUS_FAULTED) {
        /* a long native stopped at its message's deadline (kqvm_native_past_deadline): not called
         * again -- the second call would no longer see the deadline, and run to its end */
        vm->fault_opcode = (uint8_t)KQVM_OP(w);
        return cpu->status;
    }
    if (!ok && kqvm_native_is_pure(KQVM_BX(w))) {
        /* a pure native that failed (an allocation, most likely): a full collection, the call once more */
        cpu->heap_exhausted = 0;
        cpu->has_pending_yield = 0;
        if (kqvm_vm_collect(cpu)) ok = kqvm_vm_call_native(vm, &RA, n, KQVM_BX(w));
        if (cpu->status == KQVM_STATUS_FAULTED) { vm->fault_opcode = (uint8_t)KQVM_OP(w); return cpu->status; }
    }
    if (cpu->heap_exhausted) {
        /* the native ran out of heap with collections suspended (a decoder holding its objects in
         * C) and signalled it (kqvm_cpu_signal_heap_exhausted): its result is not to be trusted. A
         * pure native is run again once after a full collection. */
        cpu->heap_exhausted = 0;
        cpu->has_pending_yield = 0;
        /* not run again: the flag stays set so the launcher names the cause, not "fault at opcode" */
        if (!kqvm_native_is_pure(KQVM_BX(w)) || !kqvm_vm_collect(cpu)) { cpu->heap_exhausted = 1; FAULT(); }
        ok = kqvm_vm_call_native(vm, &RA, n, KQVM_BX(w));
        if (cpu->status == KQVM_STATUS_FAULTED) { vm->fault_opcode = (uint8_t)KQVM_OP(w); return cpu->status; }
        if (cpu->heap_exhausted) COMPACT_RETRY_OR_FAULT(2);          /* still out of heap: compacted, the pure native called again */
    }
    if (!ok && kqvm_native_is_pure(KQVM_BX(w))) COMPACT_RETRY_OR_FAULT(2);
    if (!ok) FAULT();
    if (cpu->has_pending_yield && cpu->self_actor != NULL && cpu->self_actor->await_active) {
        /* a blocking native (`time.sleep` on a worker) started its work and yields: the call is made again when
         * the actor is resumed -- the native then takes its result and clears
         * the wait (kqvm_cpu_blocking_resume). Resumed past the call, the wait stayed active and the actor's next
         * sleep returned at once (a second `nap(400)` replied in 0 ms: runtime_a_late_reply's future) */
        pc -= 2;
    }
    YIELD_IF_ASKED();
    RETRY_OK(); NEXT();
}

    /* objects and fields: K[Bx] holds the type id of a type operand */
L_NEWOBJ: {
    uint32_t k = KQVM_BX(w);
    if (k >= fn->k_count) FAULT();
    SYNC();                                               /* a collection may run: the frames must be current */
    kqvm_type_id_t t = (kqvm_type_id_t)fn->k[k].v.u;
    const kqvm_type_desc_t* desc = kqvm_rtti_get(cpu->rtti, t);
    uint64_t addr;
    if (desc != NULL && desc->kind == KQVM_TDK_CLASS) {   /* actors are classes to the RTTI */
        addr = kqvm_cpu_new_class_instance(cpu, t);
        if (addr != 0) {                                  /* kqvm's own vtable, of function indexes */
            uint64_t vt = KQVM_VTABLE_WORD(kqvm_vm_vtable_index(vm, t));
            if (vt == 0) FAULT();
            memcpy(cpu->mem->buf + addr, &vt, 8);
        }
    } else {
        uint32_t size = kqvm_rtti_type_size(cpu->rtti, t);
        if (size == 0) FAULT();
        addr = (uint64_t)kqvm_cpu_heap_alloc(cpu, t, size);
    }
    if (addr == 0) COMPACT_RETRY_OR_FAULT(1);
    RA.tag = kqvm_cpu_alloc_tag(cpu, t); RA.aux = 0; RA.v.u = addr;
    RETRY_OK(); NEXT();
}
L_NEWSTR: {
    uint32_t capacity = (uint32_t)RB.v.i;
    SYNC();
    size_t addr = kqvm_cpu_heap_alloc(cpu, KQVM_TYPE_STR_VALUE, 4u + capacity);
    if (addr == 0) COMPACT_RETRY_OR_FAULT(1);
    uint32_t zero_len = 0;
    memcpy(cpu->mem->buf + addr, &zero_len, sizeof zero_len);
    RA.tag = KQVM_TYPE_STRING; RA.aux = 0; RA.v.u = (uint64_t)addr;
    RETRY_OK(); NEXT();
}
/* An allocation that failed after a collection: the heap compacted (the frames are synced
 * before every allocating instruction, the slots patched through the stack walk), then the
 * allocation once more. The caller reloads what it holds by offset after `expr`. */
/* Entry `idx` of the function's block of the module's fields table (doc/format/rtti.md). */
#define FIELD_OR_FAULT(idx, fld) const kqvm_field_t* fld; do { uint32_t fidx_ = fn->field_base + (uint32_t)(idx); if (fidx_ >= mod->field_count) FAULT(); fld = &mod->fields[fidx_]; } while (0)
/* A field that is a by-value composite (a struct in a class, a struct in a struct): its bytes
 * copied between the object (or the payload of the by-value slot) and the destination slot's
 * payload, the slot tagged with the field's type -- the typed load/store take scalars only. */
#define LOAD_FIELD_OR_FAULT(dst, addr, f) do { \
    if (kqvm_vm_is_composite_tag(vm, (f)->type_id)) { \
        if (!kqvm_mem_span_in(cpu->mem->size, (addr), kqvm_rtti_type_size(cpu->rtti, (f)->type_id)) || \
            !kqvm_vm_span_ok(vm, (addr), kqvm_rtti_type_size(cpu->rtti, (f)->type_id))) FAULT(); \
        if (!kqvm_vm_composite_to_slots(vm, &(dst), (f)->type_id, kqvm_mem_ptr(cpu->mem, (addr)))) FAULT(); \
    } else LOAD_TYPED_OR_FAULT(dst, addr, (f)->type_id, 0); } while (0)
/* The write barrier: after a store into the heap object `obj` of a value of type `ty`
 * from slot `src` -- a composite (bytes that may hold references) or a value pointing into the
 * heap. FIELD resolves a view (model B); ARRAY takes an array's header as it is. */
#define IN_HEAP_VALUE(u) ((u) >= cpu->mem->heap_base && (u) < cpu->mem->heap_base + cpu->mem->heap_used)
/* A primitive type other than these carries no reference: the collector never follows it
 * (kqvm_gc_mark_value), so no barrier, whatever its value -- even an int field written with a
 * number that falls in the heap's address range: StringBuilder.append's `_len` once the
 * builder's bytes make the heap large. */
#define SCALAR_TYPE(ty) ((ty) < KQVM_USER_TYPE_ID_START && (ty) != KQVM_TYPE_STRING && \
    (ty) != KQVM_TYPE_ADDRESS && (ty) != KQVM_TYPE_OBJREF)
#define BARRIER_FIELD(obj, ty, src) do { if (!SCALAR_TYPE(ty) && \
    (kqvm_vm_is_composite_tag(vm, (ty)) || IN_HEAP_VALUE((src).v.u))) kqvm_gc_remember_object(cpu->mem, (obj)); } while (0)
#define BARRIER_ARRAY(obj, ty, src) do { if (!SCALAR_TYPE(ty) && \
    (kqvm_vm_is_composite_tag(vm, (ty)) || IN_HEAP_VALUE((src).v.u))) kqvm_gc_remember(cpu->mem, (obj)); } while (0)
/* V1b: a by-value field (`sgetf`, `ssetf`) lies in the payload of slot `s`, inside the slot region */
#define SLOT_FIELD_OR_FAULT(s, f) do { \
    if (!kqvm_vm_slot_bytes_room(vm, kqvm_vm_slot_addr(vm, &(s) + 1) + (f)->offset, 8u)) FAULT(); } while (0)   /* a scalar: 8 bytes at most; a composite field checks its width below */
#define STORE_FIELD_OR_FAULT(addr, f, src) do { \
    if (kqvm_vm_is_composite_tag(vm, (f)->type_id)) { \
        uint32_t cw = kqvm_rtti_type_size(cpu->rtti, (f)->type_id); \
        if (!kqvm_mem_span_in(cpu->mem->size, (addr), cw) || !kqvm_vm_span_ok(vm, (addr), cw) || \
            !kqvm_vm_slots_room(vm, &(src), 1u + KQVM_PAYLOAD_SLOTS(cw))) FAULT(); \
        memcpy(kqvm_mem_ptr(cpu->mem, (addr)), (const uint8_t*)(&(src) + 1), cw); \
    } else if (!kqvm_vm_store_typed(vm, (addr), (f)->type_id, &(src))) FAULT(); } while (0)
L_GETF:   { FIELD_OR_FAULT(KQVM_C(w), f); if (RB.v.u == 0) THROW_NAMED("koloq_null_pointer_exception", "null reference");
            { int trace_gf = kqvm_trace_load;
              if (trace_gf) fprintf(stderr, "kqvm: getf of field type %u at object 0x%llx (slot tagged %u) + %u\n", (unsigned)f->type_id, (unsigned long long)RB.v.u, (unsigned)RB.tag, (unsigned)f->offset); }
            LOAD_FIELD_OR_FAULT(RA, RB.v.u + f->offset, f); NEXT(); }
L_SETF:   { FIELD_OR_FAULT(KQVM_B(w), f); if (RA.v.u == 0) THROW_NAMED("koloq_null_pointer_exception", "null reference");
            STORE_FIELD_OR_FAULT(RA.v.u + f->offset, f, RC); BARRIER_FIELD(RA.v.u, f->type_id, RC); NEXT(); }
L_SGETF:  { FIELD_OR_FAULT(KQVM_C(w), f);
            { int trace_sg = kqvm_trace_load;
              if (trace_sg) fprintf(stderr, "kqvm: sgetf slot %u <- slot %u + %u (type %u)\n", (unsigned)KQVM_A(w), (unsigned)KQVM_B(w), (unsigned)f->offset, (unsigned)f->type_id); }
            SLOT_FIELD_OR_FAULT(RB, f); LOAD_FIELD_OR_FAULT(RA, kqvm_vm_slot_addr(vm, &RB + 1) + f->offset, f); NEXT(); }
L_SSETF:  { FIELD_OR_FAULT(KQVM_B(w), f); SLOT_FIELD_OR_FAULT(RA, f); STORE_FIELD_OR_FAULT(kqvm_vm_slot_addr(vm, &RA + 1) + f->offset, f, RC);
            RA.tag = f->owner_type; NEXT(); }
L_GETFX:  { uint32_t idx = *pc++ >> 8; FIELD_OR_FAULT(idx, f); if (RB.v.u == 0) FAULT(); LOAD_FIELD_OR_FAULT(RA, RB.v.u + f->offset, f); NEXT(); }
L_SETFX:  { uint32_t idx = *pc++ >> 8; FIELD_OR_FAULT(idx, f); if (RA.v.u == 0) FAULT(); STORE_FIELD_OR_FAULT(RA.v.u + f->offset, f, RB);
            BARRIER_FIELD(RA.v.u, f->type_id, RB); NEXT(); }
/* the by-value forms of a field index above 255 (a struct of more than 255 fields in slots: 290) */
L_SGETFX: { uint32_t idx = *pc++ >> 8; FIELD_OR_FAULT(idx, f); SLOT_FIELD_OR_FAULT(RB, f); LOAD_FIELD_OR_FAULT(RA, kqvm_vm_slot_addr(vm, &RB + 1) + f->offset, f); NEXT(); }
L_SSETFX: { uint32_t idx = *pc++ >> 8; FIELD_OR_FAULT(idx, f); SLOT_FIELD_OR_FAULT(RA, f); STORE_FIELD_OR_FAULT(kqvm_vm_slot_addr(vm, &RA + 1) + f->offset, f, RB);
            RA.tag = f->owner_type; NEXT(); }

    /* types: K[Bx] holds the type id */
#define TYPE_K_OR_FAULT(kidx, t) kqvm_type_id_t t; do { if ((kidx) >= fn->k_count) FAULT(); t = (kqvm_type_id_t)fn->k[(kidx)].v.u; } while (0)
/* An actor reference (an id, no heap object) is tested as the class the actor was
 * spawned as, read from the registry (as the runtime's kqvm_tested_type does). */
#define ACTOR_CLASS_OF(have, slot) do {                                                              \
    if ((have) == KQVM_TYPE_ACTOR_REF && cpu->actor_registry != NULL) {                               \
        kqvm_type_id_t ac_; if (kqvm_actor_class_of(cpu->actor_registry, (slot).v.u, &ac_)) (have) = ac_; \
    }                                                                                                \
} while (0)
/* A null reference -- an object, an interface view or an actor that is `nil` -- is of no type:
 * `is` and `isfrom` give false for it, whatever its slot is tagged with. A number or an enum
 * worth 0 is not one. */
#define NIL_REFERENCE(slot) ((slot).v.u == 0 && ((slot).tag == KQVM_TYPE_ACTOR_REF ||                     \
    ((slot).tag >= KQVM_USER_TYPE_ID_START && kqvm_rtti_get_true(cpu->rtti, (kqvm_type_id_t)(slot).tag) != NULL && \
     kqvm_rtti_get_true(cpu->rtti, (kqvm_type_id_t)(slot).tag)->kind == KQVM_TDK_CLASS)))
L_ISTYPE: { TYPE_K_OR_FAULT(KQVM_BX(w), t); uint32_t have = RA.tag == KQVM_TYPE_POOL ? KQVM_TYPE_STRING : RA.tag; ACTOR_CLASS_OF(have, RA);   /* a string constant (POOL) is a string */
            if (have != t && have >= KQVM_USER_TYPE_ID_START && t >= KQVM_USER_TYPE_ID_START && kqvm_vm_is_composite_tag(vm, t)) {
                /* a struct or a tuple a variant holds: the pointer to its block (the generator's `box_value`) */
                const kqvm_type_desc_t* pd = kqvm_rtti_get(cpu->rtti, (kqvm_type_id_t)have);
                if (pd != NULL && pd->kind == KQVM_TDK_POINTER && kqvm_rtti_true_type_id(cpu->rtti, pd->element_type_id) == kqvm_rtti_true_type_id(cpu->rtti, t)) have = t;
            }
            { int trace_is = kqvm_trace_cast;
              if (trace_is) fprintf(stderr, "kqvm: istype of a slot tagged %u against %u (value 0x%llx)\n", (unsigned)RA.tag, (unsigned)t, (unsigned long long)RA.v.u); }
            /* A slot tagged with a class may hold an object of a subclass (a global or a field is
             * read under its declared type): `is` asks for the object's own class. */
            if (RA.v.u != 0 && have >= KQVM_USER_TYPE_ID_START && !kqvm_vm_is_composite_tag(vm, have) &&
                (have != t || (kqvm_rtti_get_true(cpu->rtti, (kqvm_type_id_t)have) != NULL &&
                               kqvm_rtti_get_true(cpu->rtti, (kqvm_type_id_t)have)->kind == KQVM_TDK_CLASS))) { kqvm_type_id_t dyn;   /* tagged with it: a map (its block is the base library's) */
                if (kqvm_vm_dynamic_type(vm, RA.v.u, &dyn, NULL)) have = dyn; }
            { int r_ = have == t && !NIL_REFERENCE(RA); SET_BOOL(RA, r_); } NEXT(); }
L_ISFROM: { TYPE_K_OR_FAULT(KQVM_BX(w), t); uint32_t have = RA.tag == KQVM_TYPE_POOL ? KQVM_TYPE_STRING : RA.tag; ACTOR_CLASS_OF(have, RA);
            if (have != t && RA.v.u != 0 && have >= KQVM_USER_TYPE_ID_START && !kqvm_vm_is_composite_tag(vm, have)) { kqvm_type_id_t dyn;
                if (kqvm_vm_dynamic_type(vm, RA.v.u, &dyn, NULL)) have = dyn; }
            { int r_ = !NIL_REFERENCE(RA) && (have == t || kqvm_rtti_is_from(cpu->rtti, (kqvm_type_id_t)have, t)); SET_BOOL(RA, r_); } NEXT(); }
L_ISA:    { uint32_t have = RB.tag == KQVM_TYPE_POOL ? KQVM_TYPE_STRING : RB.tag; kqvm_type_id_t t = (kqvm_type_id_t)RC.v.u; ACTOR_CLASS_OF(have, RB);
            if (have != t && RB.v.u != 0 && have >= KQVM_USER_TYPE_ID_START && !kqvm_vm_is_composite_tag(vm, have)) { kqvm_type_id_t dyn;
                if (kqvm_vm_dynamic_type(vm, RB.v.u, &dyn, NULL)) have = dyn; }
            { int r_ = !NIL_REFERENCE(RB) && (have == t || kqvm_rtti_is_from(cpu->rtti, (kqvm_type_id_t)have, t)); SET_BOOL(RA, r_); } NEXT(); }
L_CAST: {
    TYPE_K_OR_FAULT(KQVM_BX(w), t);
    kqvm_slot_t* a = &RA;
    uint32_t from = a->tag;
    if (from >= KQVM_USER_TYPE_ID_START) from = kqvm_rtti_true_type_id(cpu->rtti, (kqvm_type_id_t)from);   /* a typedef'd source: its base */
    if (t == from) NEXT();
    /* `nil` cast to an actor type stays `nil`, whatever its slot holds it as (an actor place nothing
     * was assigned to holds the integer 0) */
    if (a->v.u == 0 && t >= KQVM_USER_TYPE_ID_START && (from <= KQVM_TYPE_UINT64 || from == KQVM_TYPE_ACTOR_REF ||
        (from >= KQVM_USER_TYPE_ID_START && kqvm_rtti_is_actor_class(cpu->rtti, (kqvm_type_id_t)from))) &&
        kqvm_rtti_is_actor_class(cpu->rtti, t)) NEXT();
    /* an integer widened, its value kept (a signed one to a wider signed, an unsigned one to any wider
     * integer: `cast<int64>(i)` in a loop): extended from its width, inline -- the rule below gives the
     * same value through a call */
    if (from <= KQVM_TYPE_UINT32 && from != KQVM_TYPE_INT64 && t <= KQVM_TYPE_UINT64 && (t & 3u) > (from & 3u) &&
        (from >= KQVM_TYPE_UINT8 || t <= KQVM_TYPE_INT64)) {
        switch (from) {
        case KQVM_TYPE_INT8:   a->v.i = (int8_t)a->v.i; break;
        case KQVM_TYPE_INT16:  a->v.i = (int16_t)a->v.i; break;
        case KQVM_TYPE_INT32:  a->v.i = (int32_t)a->v.i; break;
        case KQVM_TYPE_UINT8:  a->v.u = (uint8_t)a->v.u; break;
        case KQVM_TYPE_UINT16: a->v.u = (uint16_t)a->v.u; break;
        default:              a->v.u = (uint32_t)a->v.u; break;
        }
        a->tag = t; NEXT();
    }
    /* a number made a float (`cast<float64>(i)`): inline, as kqvm_cast_to_float does it -- the raw value by its
     * signedness, rounded to float for float32 (a float32 slot holds its value as a double). The call was 19 % of a
     * loop that converts each index. */
    if ((t == KQVM_TYPE_FLOAT64 || t == KQVM_TYPE_FLOAT32) &&
        (from <= KQVM_TYPE_UINT64 || from == KQVM_TYPE_FLOAT32 || from == KQVM_TYPE_FLOAT64)) {
        double fv = (from == KQVM_TYPE_FLOAT32 || from == KQVM_TYPE_FLOAT64) ? a->v.f
                  : kqvm_type_is_signed_int((kqvm_type_id_t)from) ? (double)a->v.i : (double)a->v.u;
        if (t == KQVM_TYPE_FLOAT32) fv = (double)(float)fv;
        a->v.f = fv; a->tag = t; NEXT();
    }
    if ((from == KQVM_TYPE_ACTOR_REF || (from >= KQVM_USER_TYPE_ID_START && kqvm_rtti_is_actor_class(cpu->rtti, (kqvm_type_id_t)from))) &&
        t >= KQVM_USER_TYPE_ID_START) {
        /* `cast<Peer>(a)` on an actor reference -- an ACTOR_REF, or a value tagged with an actor class,
         * as an element or a field read with its declared type gives it: the same reference, once the
         * actor is checked to be of that class or of one that extends it (the registry knows what it
         * was spawned as) */
        const kqvm_type_desc_t* dd = kqvm_rtti_get(cpu->rtti, t);
        kqvm_type_id_t spawned;
        if (dd != NULL && dd->kind == KQVM_TDK_CLASS) {
            if (cpu->actor_registry != NULL && kqvm_actor_class_of(cpu->actor_registry, a->v.u, &spawned) &&
                (spawned == t || kqvm_rtti_is_from(cpu->rtti, spawned, t))) NEXT();
            if (kqvm_actor_cast_unchecked(cpu, a->v.u)) NEXT();
            {
                char cast_why[300];
                kqvm_actor_cast_refusal(cpu, a->v.u, t, cast_why, sizeof cast_why);
                THROW_NAMED("koloq_type_cast_exception", cast_why);
            }
        }
    }
    /* an untyped value (ADDRESS: what a native or a map gives back as `ptr`) cast to a type:
     * the slot is retagged, its bits are the value's (a map keeps the bits of what was put) */
    if (from == KQVM_TYPE_ADDRESS && t != KQVM_TYPE_STRING) {
        const kqvm_type_desc_t* cd = t >= KQVM_USER_TYPE_ID_START ? kqvm_rtti_get_true(cpu->rtti, t) : NULL;
        if (cd != NULL && cd->kind == KQVM_TDK_CLASS && a->v.u != 0) {
            /* a reference held untyped (an actor's `self`: an actor class tag would be its id) cast to a class it
             * derives from: the view of that class's part (model B); an actor's view stays an address */
            a->v.u = kqvm_vm_self_view(vm, a->v.u, t);
            if (kqvm_rtti_is_actor_class(cpu->rtti, t)) NEXT();
        }
        a->tag = t; NEXT();
    }
    if (from == KQVM_TYPE_ADDRESS && t == KQVM_TYPE_STRING) { a->tag = t; NEXT(); }
    if (from == KQVM_TYPE_OBJREF && t >= KQVM_USER_TYPE_ID_START) {
        /* an untyped reference (the base library's `__koloq_map_create` gives one) named as a pointer type
         * (a map: `map<K, V>` is a typedef of the base library's map pointer): retagged */
        const kqvm_type_desc_t* pt = kqvm_rtti_get_true(cpu->rtti, t);
        if (pt != NULL && pt->kind == KQVM_TDK_POINTER) { a->tag = t; NEXT(); }
    }
    if (from >= KQVM_USER_TYPE_ID_START || t >= KQVM_USER_TYPE_ID_START) {
        const kqvm_type_desc_t* fd = from >= KQVM_USER_TYPE_ID_START ? kqvm_rtti_get(cpu->rtti, (kqvm_type_id_t)from) : NULL;
        const kqvm_type_desc_t* td = t >= KQVM_USER_TYPE_ID_START ? kqvm_rtti_get(cpu->rtti, t) : NULL;
        int from_ptr = fd != NULL && fd->kind == KQVM_TDK_POINTER;
        int to_ptr = td != NULL && td->kind == KQVM_TDK_POINTER;
        /* an integer, or a pointer, cast to a pointer type: the address as it is (`cast<pointer<int8>>(9)`,
         * a pointer typedef'd, `pointer<pointer<T>>` given `&p`) */
        int from_ptr_to_ptr = 0;
        if (from_ptr) {
            const kqvm_type_desc_t* pd = kqvm_rtti_get(cpu->rtti, kqvm_rtti_true_type_id(cpu->rtti, fd->element_type_id));
            from_ptr_to_ptr = pd != NULL && pd->kind == KQVM_TDK_POINTER;
        }
        if (to_ptr && (from <= KQVM_TYPE_UINT64 || (from_ptr && !from_ptr_to_ptr))) { a->tag = t; NEXT(); }
        /* a block of a struct or a tuple just made on the heap (`newobj`: the slot tagged with the
         * composite, holding the block's address) named as the pointer to it: retagged (the GC then
         * follows the pointer; tagged with the composite it read the slots after it as the value) */
        if (to_ptr && from >= KQVM_USER_TYPE_ID_START && !from_ptr) { a->tag = t; NEXT(); }   /* a variant's block, an object too */
        /* a pointer read as a value gives what it points to (guide 13): the pointee loaded at the
         * address, then converted to `t` if that is not its type (`var v : int8 = s.p`, `cast<int32>(p)`,
         * `var f : fn() = q` with `q : pointer<fn()>`) */
        if (from_ptr && (!to_ptr || from_ptr_to_ptr)) {
            if (a->v.u == 0) THROW_NAMED("koloq_null_pointer_exception", "a nil pointer read as a value");
            kqvm_type_id_t pointee = kqvm_rtti_true_type_id(cpu->rtti, fd->element_type_id);
            uint64_t addr = a->v.u;
            if (kqvm_vm_is_composite_tag(vm, pointee)) {
                uint32_t cw = kqvm_rtti_type_size(cpu->rtti, pointee);
                if (KQVM_A(w) + 1u + kqvm_vm_composite_slots(vm, pointee) > fn->frame_size || !kqvm_mem_span_in(cpu->mem->size, addr, cw)) FAULT();
                if (!kqvm_vm_composite_to_slots(vm, a, pointee, kqvm_obj_at(cpu->mem, addr))) FAULT();
            } else LOAD_TYPED_OR_FAULT(*a, addr, pointee, 0);
            { int trace_deref = kqvm_trace_cast;
              if (trace_deref) fprintf(stderr, "kqvm: deref of pointer type %u at 0x%llx as type %u: tag %u value 0x%llx (stack base 0x%llx)\n", (unsigned)from, (unsigned long long)addr, (unsigned)pointee, (unsigned)a->tag, (unsigned long long)a->v.u, (unsigned long long)kqvm_vm_slot_addr(vm, base)); }
            from = a->tag;
            if (from >= KQVM_USER_TYPE_ID_START) from = kqvm_rtti_true_type_id(cpu->rtti, (kqvm_type_id_t)from);
            if (t == from || kqvm_vm_is_composite_tag(vm, pointee)) NEXT();
            /* a variant read through its pointer (`new variant<...>(p_variant)`): the slot holds what it holds,
             * tagged by that member, as a variant's slot always is */
            if (kqvm_vm_is_variant_type(vm, t) && kqvm_vm_is_variant_type(vm, pointee)) NEXT();
            if (from == KQVM_TYPE_ADDRESS) { a->tag = t; NEXT(); }
            /* the pointee is the type asked, named through a typedef (a map: `map<K, V>` is a typedef
             * of the base library's map pointer): retagged */
            if (t >= KQVM_USER_TYPE_ID_START && kqvm_rtti_true_type_id(cpu->rtti, t) == from) { a->tag = t; NEXT(); }
            /* the pointer a pointer to a pointer holds: two libraries loaded at run time may each have
             * their own entry of one pointer type */
            if (to_ptr && from >= KQVM_USER_TYPE_ID_START) {
                const kqvm_type_desc_t* held = kqvm_rtti_get(cpu->rtti, (kqvm_type_id_t)from);
                if (held != NULL && held->kind == KQVM_TDK_POINTER) { a->tag = t; NEXT(); }
            }
        }
    }
    /* numeric conversions: a number, a bool, a character or an enum to a number, or to an enum --
     * the runtime's conversion (guide 8.2: a narrowing conversion saturates, an integer and its
     * unsigned counterpart of the same width reinterpret, a float truncates toward zero then
     * saturates, NaN gives 0; a checked cast that fails throws TypeCastException); a string too
     * (parsed), below. Not inline: one rule for the two VMs. */
    if ((t <= KQVM_TYPE_CHAR || t == KQVM_TYPE_WCHAR || (t >= KQVM_USER_TYPE_ID_START && kqvm_rtti_is_enum(cpu->rtti, t))) &&
        (from <= KQVM_TYPE_CHAR || from == KQVM_TYPE_WCHAR || (from >= KQVM_USER_TYPE_ID_START && kqvm_rtti_is_enum(cpu->rtti, (kqvm_type_id_t)from)))) {
        SYNC();
        kqvm_val_t cast_out;
        int cast_rc = kqvm_cpu_cast_value(cpu, kqvm_vm_val_of(a), t, &cast_out);
        RERAISE_UNCAUGHT_OR_END();                                    /* a checked cast that failed: its exception, through this VM's tries */
        if (cast_rc != 1) FAULT();
        kqvm_vm_slot_of(a, cast_out);
        NEXT();
    }
    if (t >= KQVM_USER_TYPE_ID_START && from >= KQVM_USER_TYPE_ID_START && !kqvm_vm_is_composite_tag(vm, from) &&
        !kqvm_vm_is_composite_tag(vm, t)) {                                /* class up/down cast */
        kqvm_type_id_t dyn = (kqvm_type_id_t)from;
        uint64_t start = a->v.u;
        if (a->v.u != 0 && !kqvm_vm_dynamic_type(vm, a->v.u, &dyn, &start)) FAULT();
        if (a->v.u != 0 && dyn != t && !kqvm_rtti_is_from(cpu->rtti, dyn, t)) THROW_NAMED("koloq_type_cast_exception", "class cast failed");
        if (a->v.u != 0) {                                                 /* model B: the sub-object of `t` -- the object itself, or its view */
            uint32_t sub;
            if (!kqvm_rtti_subobject_offset(cpu->rtti, dyn, t, &sub)) FAULT();
            a->v.u = start + sub - 8u;
        }
        a->tag = t; NEXT();
    }
    if (t >= KQVM_USER_TYPE_ID_START && from < KQVM_USER_TYPE_ID_START && from != KQVM_TYPE_ADDRESS && from != KQVM_TYPE_STRING &&
        from != KQVM_TYPE_POOL && from != KQVM_TYPE_OBJREF && !kqvm_rtti_is_enum(cpu->rtti, t)) {
        /* a number, a bool, a character cast to a class, an array, a map (a variant that held one:
         * `cast<Box>(v)` with `v` holding a bool): no such conversion */
        const kqvm_type_desc_t* td = kqvm_rtti_get_true(cpu->rtti, t);
        if (td != NULL && (td->kind == KQVM_TDK_CLASS || td->kind == KQVM_TDK_ARRAY)) THROW_NAMED("koloq_type_cast_exception", "class cast failed");
    }
    {                                                                      /* strings, characters: the runtime's conversion */
        SYNC();
        kqvm_val_t out;
        int cast_rc = kqvm_cpu_cast_value(cpu, kqvm_vm_val_of(a), t, &out);
        RERAISE_UNCAUGHT_OR_END();                                        /* a string that does not parse: TypeCastException, through this VM's tries */
        if (cast_rc != 1) {
            int trace_cast = kqvm_trace_cast;
            if (trace_cast) fprintf(stderr, "kqvm: cast of a slot tagged %u (true %u) to type %u refused (value 0x%llx)\n", (unsigned)a->tag, (unsigned)from, (unsigned)t, (unsigned long long)a->v.u);
            FAULT();
        }
        kqvm_vm_slot_of(a, out);
        NEXT();
    }
}

    /* arrays: K[B] holds the array type id (array<T> is a registered type) */
L_NEWARR: kx = KQVM_B(w); nx = KQVM_C(w); goto B_NEWARR;
L_NEWARRX: kx = *pc++ >> 8; nx = KQVM_B(w);     /* the K index in the extension word, the length slot in B */
B_NEWARR: {
    uint32_t k = kx;
    if (k >= fn->k_count) FAULT();
    kqvm_type_id_t t = (kqvm_type_id_t)fn->k[k].v.u;
    const kqvm_type_desc_t* desc = kqvm_rtti_get(cpu->rtti, kqvm_rtti_true_type_id(cpu->rtti, t));
    if (desc == NULL || desc->kind != KQVM_TDK_ARRAY) FAULT();
    int64_t n = nx != 0 ? R(nx).v.i : (int64_t)desc->fixed_size;
    if (n < 0 || n > UINT32_MAX) FAULT();
    int dynamic = desc->fixed_size == 0;
    kqvm_val_t out;
    SYNC();
    if (!kqvm_array_create(cpu, t, (uint32_t)n, (uint32_t)(dynamic && n < 4 ? 4 : n), dynamic, &out)) COMPACT_RETRY_OR_FAULT(1);
    kqvm_vm_slot_of(&RA, out);
    RETRY_OK(); NEXT();
}
#define ARRAY_VIEW_OR_FAULT(slot, view) kqvm_array_view_t view; do { if ((slot).v.u == 0 || !kqvm_array_load(cpu, (slot).v.u, &view)) FAULT(); } while (0)
L_LEN: {
    if (RB.tag == KQVM_TYPE_STRING) {
        uint32_t len; const uint8_t* b = kqvm_string_bytes(cpu->mem, RB.v.u, &len);
        if (b == NULL) FAULT();
        SET_I64(RA, (int64_t)kqvm_cpu_utf8_codepoint_count_cached(cpu, RB.v.u, b, len)); NEXT();
    }
    if (RB.v.u == 0) THROW_NAMED("koloq_null_pointer_exception", "null reference");   /* a nil array (314) */
    ARRAY_VIEW_OR_FAULT(RB, view);
    SET_I64(RA, (int64_t)view.size); NEXT();
}
L_CAP:    { if (RB.v.u == 0) THROW_NAMED("koloq_null_pointer_exception", "null reference"); ARRAY_VIEW_OR_FAULT(RB, view); SET_I64(RA, (int64_t)view.capacity); NEXT(); }
L_GETI: {
    if (RB.v.u == 0) THROW_NAMED("koloq_null_pointer_exception", "null reference");
    ARRAY_VIEW_OR_FAULT(RB, view);
    int64_t i = RC.v.i;
    if (i < 0 || (uint64_t)i >= view.size) THROW_NAMED_FMT("koloq_index_out_of_bounds_exception", "index %lld out of bounds for length %llu", (long long)i, (unsigned long long)view.size);
    if (kqvm_vm_is_composite_tag(vm, view.element_type)) {
        if (!kqvm_vm_composite_to_slots(vm, &RA, view.element_type, kqvm_obj_at(cpu->mem, view.elements_off + (uint64_t)i * view.elem_size))) FAULT();
    } else LOAD_TYPED_OR_FAULT(RA, view.elements_off + (uint64_t)i * view.elem_size, view.element_type, 1);
    NEXT();
}
L_SETI: {
    if (RA.v.u == 0) THROW_NAMED("koloq_null_pointer_exception", "null reference");
    ARRAY_VIEW_OR_FAULT(RA, view);
    int64_t i = RB.v.i;
    if (i < 0 || (uint64_t)i >= view.size) THROW_NAMED_FMT("koloq_index_out_of_bounds_exception", "index %lld out of bounds for length %llu", (long long)i, (unsigned long long)view.size);
    if (kqvm_vm_is_composite_tag(vm, view.element_type)) {
        if (!kqvm_vm_slots_room(vm, &RC, 1u + KQVM_PAYLOAD_SLOTS(view.elem_size))) FAULT();   /* V1b */
        memcpy(kqvm_obj_at(cpu->mem, view.elements_off + (uint64_t)i * view.elem_size), (const uint8_t*)(&RC + 1), view.elem_size);
    } else if (!kqvm_vm_store_typed(vm, view.elements_off + (uint64_t)i * view.elem_size, view.element_type, &RC)) FAULT();
    BARRIER_ARRAY(RA.v.u, view.element_type, RC);
    NEXT();
}
L_APUSH: {
    if (RA.v.u == 0) THROW_NAMED("koloq_null_pointer_exception", "null reference");
    ARRAY_VIEW_OR_FAULT(RA, view);
    if (!view.is_indirect) FAULT();                                 /* a fixed array does not grow */
    SYNC();
    if (view.size >= view.capacity && !kqvm_array_grow(cpu, RA.v.u, &view)) COMPACT_RETRY_OR_FAULT(1);
    if (kqvm_vm_is_composite_tag(vm, view.element_type)) {
        if (!kqvm_vm_slots_room(vm, &RB, 1u + KQVM_PAYLOAD_SLOTS(view.elem_size))) FAULT();   /* V1b */
        memcpy(kqvm_obj_at(cpu->mem, view.elements_off + (uint64_t)view.size * view.elem_size), (const uint8_t*)(&RB + 1), view.elem_size);
    } else if (!kqvm_vm_store_typed(vm, view.elements_off + (uint64_t)view.size * view.elem_size, view.element_type, &RB)) FAULT();
    BARRIER_ARRAY(RA.v.u, view.element_type, RB);
    uint32_t size = view.size + 1u;
    memcpy(cpu->mem->buf + RA.v.u + KQVM_ARR_OFF_SIZE, &size, sizeof size);
    RETRY_OK(); NEXT();
}
L_APOP: {
    if (RB.v.u == 0) THROW_NAMED("koloq_null_pointer_exception", "null reference");
    ARRAY_VIEW_OR_FAULT(RB, view);
    if (view.size == 0) THROW_NAMED("koloq_index_out_of_bounds_exception", "pop of an empty array");
    uint32_t size = view.size - 1u;
    if (kqvm_vm_is_composite_tag(vm, view.element_type)) {
        /* a struct or a tuple element: its bytes into the slots after the tag (the mirror of `push`) */
        if (!kqvm_vm_composite_to_slots(vm, &RA, view.element_type, kqvm_obj_at(cpu->mem, view.elements_off + (uint64_t)size * view.elem_size))) FAULT();
    } else LOAD_TYPED_OR_FAULT(RA, view.elements_off + (uint64_t)size * view.elem_size, view.element_type, 1);
    memcpy(cpu->mem->buf + RB.v.u + KQVM_ARR_OFF_SIZE, &size, sizeof size);
    NEXT();
}

    /* strings */
L_SLEN: {
    uint32_t len; const uint8_t* b = kqvm_string_bytes(cpu->mem, RB.v.u, &len);
    if (b == NULL) FAULT();
    SET_I64(RA, (int64_t)kqvm_cpu_utf8_codepoint_count_cached(cpu, RB.v.u, b, len)); NEXT();
}
L_SCAT: {
    uint32_t la, lb;
    const uint8_t* pa = kqvm_string_bytes(cpu->mem, RB.v.u, &la);
    const uint8_t* pb = kqvm_string_bytes(cpu->mem, RC.v.u, &lb);
    if (pa == NULL || pb == NULL) FAULT();
    /* the two sources are copied first: a collection the allocation
     * runs could move them and invalidate the pointers */
    uint8_t* tmp = (uint8_t*)pal_alloc((size_t)la + lb + 1u);
    if (tmp == NULL) FAULT();
    memcpy(tmp, pa, la); memcpy(tmp + la, pb, lb);
    SYNC();
    uint64_t addr = kqvm_cpu_alloc_string_result(cpu, (const char*)tmp, (size_t)la + lb);
    pal_free(tmp);
    if (addr == 0) COMPACT_RETRY_OR_FAULT(1);
    RA.tag = KQVM_TYPE_STRING; RA.aux = 0; RA.v.u = addr;
    RETRY_OK(); NEXT();
}
L_SCMP:   { int ok; int c = kqvm_vm_str_cmp(vm, &RB, &RC, &ok); if (!ok) FAULT(); SET_I32(RA, c); NEXT(); }   /* -1, 0, 1: an int32, as the table says */
L_SGET: {
    uint32_t len; const uint8_t* b = kqvm_string_bytes(cpu->mem, RB.v.u, &len);
    if (b == NULL) FAULT();
    int64_t i = RC.v.i;
    if (i < 0) i += (int64_t)kqvm_utf8_codepoint_count(b, len);
    uint32_t off = i < 0 ? (uint32_t)-1 : kqvm_cpu_utf8_byte_offset_cached(cpu, RB.v.u, b, len, (size_t)i);
    if (off == (uint32_t)-1 || off >= len) THROW_NAMED_FMT("koloq_index_out_of_bounds_exception", "index %lld out of bounds for length %llu", (long long)RC.v.i, (unsigned long long)kqvm_utf8_codepoint_count(b, len));
    int seq;
    RA.tag = KQVM_TYPE_WCHAR; RA.aux = 0; RA.v.u = kqvm_utf8_decode_at(b, len, off, &seq);
    NEXT();
}

    /* more arrays: insert, remove, clone, copy, ranges (+ iAx: the second index), item address */
#define ARRAY_SET_SIZE(hdr, n) do { uint32_t sz_ = (uint32_t)(n); memcpy(cpu->mem->buf + (hdr) + KQVM_ARR_OFF_SIZE, &sz_, sizeof sz_); } while (0)
#define ELEM_ADDR(view, i) ((view).elements_off + (uint64_t)(i) * (view).elem_size)
L_AINSERT: {
    ARRAY_VIEW_OR_FAULT(RA, view);
    int64_t i = RB.v.i;
    if (!view.is_indirect || i < 0 || (uint64_t)i > view.size) FAULT();
    SYNC();
    if (view.size >= view.capacity && !kqvm_array_grow(cpu, RA.v.u, &view)) COMPACT_RETRY_OR_FAULT(1);
    memmove(kqvm_obj_at(cpu->mem, ELEM_ADDR(view, i + 1)), kqvm_obj_at(cpu->mem, ELEM_ADDR(view, i)), (size_t)(view.size - (uint32_t)i) * view.elem_size);
    if (kqvm_vm_is_composite_tag(vm, view.element_type)) {
        if (!kqvm_vm_slots_room(vm, &RC, 1u + KQVM_PAYLOAD_SLOTS(view.elem_size))) FAULT();   /* V1b */
        memcpy(kqvm_obj_at(cpu->mem, ELEM_ADDR(view, i)), (const uint8_t*)(&RC + 1), view.elem_size);
    } else if (!kqvm_vm_store_typed(vm, ELEM_ADDR(view, i), view.element_type, &RC)) FAULT();
    BARRIER_ARRAY(RA.v.u, view.element_type, RC);
    ARRAY_SET_SIZE(RA.v.u, view.size + 1u);
    RETRY_OK(); NEXT();
}
L_AREMOVE: {
    ARRAY_VIEW_OR_FAULT(RA, view);
    int64_t i = RB.v.i;
    if (!view.is_indirect || i < 0 || (uint64_t)i >= view.size) FAULT();
    memmove(kqvm_obj_at(cpu->mem, ELEM_ADDR(view, i)), kqvm_obj_at(cpu->mem, ELEM_ADDR(view, i + 1)), (size_t)(view.size - 1u - (uint32_t)i) * view.elem_size);
    ARRAY_SET_SIZE(RA.v.u, view.size - 1u);
    NEXT();
}
L_ACLONE: {
    ARRAY_VIEW_OR_FAULT(RB, view);
    SYNC();
    kqvm_val_t out;
    if (!kqvm_array_create(cpu, view.array_type, view.size, view.capacity, view.is_indirect, &out)) COMPACT_RETRY_OR_FAULT(1);
    kqvm_array_view_t src, dst;                                       /* reloaded: the source may have moved (a compaction), and its view is stale after an allocation */
    if (!kqvm_array_load(cpu, RB.v.u, &src) || !kqvm_array_load(cpu, out.as.u64, &dst)) FAULT();
    if (src.size > 0) memcpy(kqvm_obj_at(cpu->mem, dst.elements_off), kqvm_obj_at(cpu->mem, src.elements_off), (size_t)src.size * src.elem_size);
    kqvm_vm_slot_of(&RA, out);
    RETRY_OK(); NEXT();
}
/* aown: the arrays the value in R[A] holds, made its own -- an array is a value wherever it is
 * written (09-arrays.md 9.1): an array replaced by a copy whose elements' arrays
 * are copied in turn; a struct or a tuple (its bytes in the payload slots) through its fields
 * (deepcopy.c). Any other value is left as it is. The copies allocate with collections
 * suspended: no root holds them until they are written. Types nested past the walker's bound
 * are refused with a CloneException, as `clone` refuses them. */
#define AOWN_TOO_DEEP "a value whose types nest more than 32 levels deep cannot be copied"
L_AOWN: {
    SYNC();
    if (kqvm_vm_is_composite_tag(vm, RA.tag)) {
        if (!kqvm_vm_slots_room(vm, &RA, 1u + kqvm_vm_composite_slots(vm, (kqvm_type_id_t)RA.tag))) FAULT();   /* V1b */
        cpu->gc_suspended++; cpu->suspended_alloc_failed = 0;
        int st = kqvm_copy_arrays_in_value(cpu, (uint8_t*)(&RA + 1), (kqvm_type_id_t)RA.tag);
        cpu->gc_suspended--;
        if (st == KQVM_ARRCOPY_HEAP && kqvm_vm_collect(cpu)) {              /* out of heap under suspension: collected, the copies made again whole */
            cpu->gc_suspended++; cpu->suspended_alloc_failed = 0;
            st = kqvm_copy_arrays_in_value(cpu, (uint8_t*)(&RA + 1), (kqvm_type_id_t)RA.tag);
            cpu->gc_suspended--;
        }
        if (st == KQVM_ARRCOPY_HEAP) { kqvm_cpu_signal_heap_exhausted(cpu); COMPACT_RETRY_OR_FAULT(1); }   /* the fields copied so far are copied again: a copy of a copy */
        if (st == KQVM_ARRCOPY_TOO_DEEP) THROW_NAMED("koloq_clone_exception", AOWN_TOO_DEEP);
        if (st != KQVM_ARRCOPY_OK) FAULT();
    } else if (RA.v.u != 0 && kqvm_vm_may_hold_array(vm, RA.tag)) {
        /* only an array is copied: a variant that may hold one holds a number or a string as well, whose
         * bits are no array header */
        kqvm_array_view_t view;
        if (kqvm_array_load(cpu, RA.v.u, &view)) {
            kqvm_val_t out;
            /* the copy's capacity is its size (an array grown by pushes may hold twice its size) */
            if (!kqvm_array_create(cpu, view.array_type, view.size, view.size, view.is_indirect, &out)) COMPACT_RETRY_OR_FAULT(1);
            kqvm_array_view_t src, dst;
            if (!kqvm_array_load(cpu, RA.v.u, &src) || !kqvm_array_load(cpu, out.as.u64, &dst)) FAULT();
            if (src.size > 0) memcpy(kqvm_obj_at(cpu->mem, dst.elements_off), kqvm_obj_at(cpu->mem, src.elements_off), (size_t)src.size * src.elem_size);
            kqvm_vm_slot_of(&RA, out);
            cpu->gc_suspended++; cpu->suspended_alloc_failed = 0;
            int st = kqvm_copy_arrays_in_elements(cpu, RA.v.u);
            cpu->gc_suspended--;
            if (st == KQVM_ARRCOPY_HEAP && kqvm_vm_collect(cpu)) {          /* out of heap under suspension: collected, the elements' copies made again */
                cpu->gc_suspended++; cpu->suspended_alloc_failed = 0;
                st = kqvm_copy_arrays_in_elements(cpu, RA.v.u);
                cpu->gc_suspended--;
            }
            if (st == KQVM_ARRCOPY_HEAP) { kqvm_cpu_signal_heap_exhausted(cpu); COMPACT_RETRY_OR_FAULT(1); }   /* on the copy already in R[A]: its elements still shared, copied again */
            if (st == KQVM_ARRCOPY_TOO_DEEP) THROW_NAMED("koloq_clone_exception", AOWN_TOO_DEEP);
            if (st != KQVM_ARRCOPY_OK) FAULT();
        }
    }
    RETRY_OK(); NEXT();
}

    /* maps (map_put, map_get, map_has): the map natives' direct path (kqvm_map_native_slots) on the
     * operand slots themselves -- no argument window, no native call, no retag after it (the
     * three instructions that would take 3 MOVEs, a CALLN and a CAST each).
     * A null map or a missing key throws through the CPU (RERAISE_UNCAUGHT_OR_END); a put that
     * runs out of heap faults, as its native did (it is not pure: nothing to call again). */
#define MAP_OP_END(ok) do {                                                                          \
    if (cpu->status == KQVM_STATUS_HALTED) return cpu->status;                                        \
    RERAISE_UNCAUGHT_OR_END();                                                                       \
    if (cpu->heap_exhausted) { cpu->heap_exhausted = 0; cpu->has_pending_yield = 0; FAULT(); }       \
    if (!(ok)) FAULT();                                                                              \
} while (0)
L_MPUT: {
    kqvm_slot_t* const ms[3] = { &RA, &RB, &RC };
    kqvm_val_t out;
    out.tag = KQVM_TYPE_NONE; out.as.u64 = 0;
    SYNC();
    int ok = kqvm_map_native_slots(cpu, 0x0512u, ms, 3u, &out);
    MAP_OP_END(ok);
    YIELD_IF_ASKED();
    NEXT();
}
L_MGET: {
    uint32_t tk = *pc++ >> 8;
    kqvm_slot_t* const ms[3] = { &RB, &RC, &RC };
    kqvm_val_t out;
    out.tag = KQVM_TYPE_NONE; out.as.u64 = 0;
    SYNC();
    int ok = kqvm_map_native_slots(cpu, 0x0519u, ms, 2u, &out);
    MAP_OP_END(ok);
    kqvm_vm_slot_of(&RA, out);
    if (tk != 0xFFFFFFu) {
        /* the value's type: the tag it was put with in the common case, else what CAST does with it
         * (the instruction made a CAST of A to K[tk], which its handler runs) */
        if (tk > 0xFFFFu || tk >= fn->k_count) FAULT();
        if (RA.tag != (uint32_t)fn->k[tk].v.u) {
            w = (uint32_t)KQVM_OP_CAST | ((uint32_t)KQVM_A(w) << 8) | (tk << 16);
            goto L_CAST;
        }
    }
    NEXT();
}
L_MHAS: {
    kqvm_slot_t* const ms[3] = { &RB, &RC, &RC };
    kqvm_val_t out;
    out.tag = KQVM_TYPE_NONE; out.as.u64 = 0;
    SYNC();
    int ok = kqvm_map_native_slots(cpu, 0x0514u, ms, 2u, &out);
    MAP_OP_END(ok);
    kqvm_vm_slot_of(&RA, out);
    NEXT();
}
L_ACOPY: {
    ARRAY_VIEW_OR_FAULT(RA, dst);
    ARRAY_VIEW_OR_FAULT(RB, src);
    if (src.element_type != dst.element_type || src.size > dst.capacity) FAULT();
    if (src.size > 0) memmove(kqvm_obj_at(cpu->mem, dst.elements_off), kqvm_obj_at(cpu->mem, src.elements_off), (size_t)src.size * src.elem_size);
    if (src.size > 0) kqvm_gc_remember(cpu->mem, RA.v.u);       /* the elements copied may be references */
    ARRAY_SET_SIZE(RA.v.u, src.size);
    NEXT();
}
L_AGETRANGE: {
    uint32_t to_slot = *pc++ >> 8;
    ARRAY_VIEW_OR_FAULT(RB, view);
    int64_t from = RC.v.i, to = R(to_slot).v.i;
    if (from < 0 || to < from || (uint64_t)to > view.size) {
        char msg[96]; snprintf(msg, sizeof msg, "range %lld..%lld out of bounds for length %u", (long long)from, (long long)to, (unsigned)view.size);
        THROW_NAMED("koloq_index_out_of_bounds_exception", msg);
    }
    uint32_t n = (uint32_t)(to - from);
    SYNC();
    kqvm_val_t out;
    /* a slice is a growing array, of a fixed array too (`local[1:3]` then `append`) */
    kqvm_type_id_t slice_type = view.array_type;
    if (!view.is_indirect) { kqvm_type_id_t dyn; if (kqvm_find_dynamic_array_type(cpu->rtti, view.element_type, &dyn)) slice_type = dyn; }
    if (!kqvm_array_create(cpu, slice_type, n, n < 4 ? 4 : n, 1, &out)) COMPACT_RETRY_OR_FAULT(2);
    kqvm_array_view_t src, dst;                                       /* re-read: the source may have moved */
    if (!kqvm_array_load(cpu, RB.v.u, &src) || !kqvm_array_load(cpu, out.as.u64, &dst)) FAULT();
    if (n > 0) memcpy(kqvm_obj_at(cpu->mem, dst.elements_off), kqvm_obj_at(cpu->mem, ELEM_ADDR(src, from)), (size_t)n * src.elem_size);
    kqvm_vm_slot_of(&RA, out);
    RETRY_OK(); NEXT();
}
L_ASETRANGE: {
    uint32_t src_slot = *pc++ >> 8;                                   /* setrange a, from, to, s */
    ARRAY_VIEW_OR_FAULT(RA, dst);
    ARRAY_VIEW_OR_FAULT(R(src_slot), src);
    int64_t from = RB.v.i, to = RC.v.i;
    if (from < 0 || to < from || (uint64_t)to > dst.size || (uint64_t)(to - from) > src.size || src.element_type != dst.element_type) FAULT();
    memmove(kqvm_obj_at(cpu->mem, ELEM_ADDR(dst, from)), kqvm_obj_at(cpu->mem, src.elements_off), (size_t)(to - from) * dst.elem_size);
    if (to > from) kqvm_gc_remember(cpu->mem, RA.v.u);          /* the elements copied may be references */
    NEXT();
}
L_AITEMADDR: {
    /* what `geti` throws: an element read where it is (a loop over an array of a variant) throws as its copy did */
    if (RB.v.u == 0) THROW_NAMED("koloq_null_pointer_exception", "null reference");
    ARRAY_VIEW_OR_FAULT(RB, view);
    int64_t i = RC.v.i;
    if (i < 0 || (uint64_t)i >= view.size) THROW_NAMED_FMT("koloq_index_out_of_bounds_exception", "index %lld out of bounds for length %llu", (long long)i, (unsigned long long)view.size);
    RA.tag = KQVM_TYPE_INTERIOR; RA.aux = 0; RA.v.u = ELEM_ADDR(view, i);
    NEXT();
}

    /* objects: deep copy, raw copy */
L_CLONE: {
    SYNC();
    int failed = 0;
    char why[256] = "";
    if (kqvm_vm_is_composite_tag(vm, RB.tag)) {
        /* a struct or a tuple held in slots: its bytes in a block on the heap, deep-copied there as
         * a struct value is copied (an object copied, a pointer shared), the copy back into
         * the slots (the tag slot alone was copied: the fields were shared, `clone h` kept h's object) */
        kqvm_type_id_t ct = (kqvm_type_id_t)RB.tag;
        uint32_t size = kqvm_rtti_type_size(cpu->rtti, ct);
        if (size == 0 || KQVM_A(w) + 1u + kqvm_vm_composite_slots(vm, ct) > fn->frame_size) FAULT();
        uint64_t blk = (uint64_t)kqvm_cpu_heap_alloc(cpu, ct, size);
        if (blk == 0) COMPACT_RETRY_OR_FAULT(1);
        memcpy(cpu->mem->buf + blk, (const uint8_t*)(&RB + 1), size);
        kqvm_val_t cv = kqvm_vm_deep_copy(cpu, kqvm_val_address(ct, blk), &failed, why, sizeof why);   /* tagged with the composite: its leaves walked */
        if (failed && cpu->heap_exhausted && kqvm_vm_collect(cpu)) {
            cpu->heap_exhausted = 0; cpu->has_pending_yield = 0; failed = 0;
            cv = kqvm_vm_deep_copy(cpu, kqvm_val_address(ct, blk), &failed, why, sizeof why);
        }
        if (failed && why[0] != '\0') THROW_NAMED("koloq_clone_exception", why);   /* an exclusive object (CloneException) */
        if (failed && cpu->heap_exhausted) COMPACT_RETRY_OR_FAULT(1);
        if (failed) RERAISE_UNCAUGHT_OR_END();                                     /* a `transient` initializer raised */
        if (failed || cv.as.u64 == 0 || !kqvm_mem_span_in(cpu->mem->size, cv.as.u64, size)) FAULT();
        if (!kqvm_vm_composite_to_slots(vm, &RA, ct, kqvm_obj_at(cpu->mem, cv.as.u64))) FAULT();
        RETRY_OK(); NEXT();
    }
    kqvm_val_t v = kqvm_vm_deep_copy(cpu, kqvm_vm_val_of(&RB), &failed, why, sizeof why);
    if (failed && cpu->heap_exhausted && kqvm_vm_collect(cpu)) {           /* out of heap halfway: collected, copied again */
        cpu->heap_exhausted = 0; cpu->has_pending_yield = 0; failed = 0;
        v = kqvm_vm_deep_copy(cpu, kqvm_vm_val_of(&RB), &failed, why, sizeof why);
    }
    if (failed && why[0] != '\0') THROW_NAMED("koloq_clone_exception", why);       /* an exclusive object (CloneException) */
    if (failed && cpu->heap_exhausted) COMPACT_RETRY_OR_FAULT(1);
    if (failed) RERAISE_UNCAUGHT_OR_END();                                         /* a `transient` initializer raised */
    if (failed) FAULT();
    kqvm_vm_slot_of(&RA, v);
    RETRY_OK(); NEXT();
}
L_MEMCPY: {
    uint64_t dst = RA.v.u, src = RB.v.u; int64_t n = RC.v.i;
    if (n < 0 || dst == 0 || src == 0 || !kqvm_mem_span_in(cpu->mem->size, dst, (uint64_t)n) ||
        !kqvm_mem_span_in(cpu->mem->size, src, (uint64_t)n)) FAULT();
    memmove(kqvm_mem_ptr(cpu->mem, dst), kqvm_mem_ptr(cpu->mem, src), (size_t)n);   /* a module's struct: the root's image */
    NEXT();
}

    /* more strings: slice (+ iAx: the end), set into a buffer, copy into a buffer */
L_SSLICE: {
    uint32_t end_slot = *pc++ >> 8;
    uint32_t len; const uint8_t* b = kqvm_string_bytes(cpu->mem, RB.v.u, &len);
    if (b == NULL) FAULT();
    int64_t from = RC.v.i, to = R(end_slot).v.i;
    uint32_t from_off = from < 0 ? (uint32_t)-1 : kqvm_cpu_utf8_byte_offset_cached(cpu, RB.v.u, b, len, (size_t)from);
    uint32_t to_off = to < from ? (uint32_t)-1 : kqvm_cpu_utf8_byte_offset_cached(cpu, RB.v.u, b, len, (size_t)to);
    if (from_off == (uint32_t)-1 || to_off == (uint32_t)-1 || to_off < from_off) {
        THROW_NAMED_FMT("koloq_index_out_of_bounds_exception", "range %lld..%lld out of bounds for length %llu", (long long)from, (long long)to, (unsigned long long)kqvm_utf8_codepoint_count(b, len));
    }
    uint32_t n = to_off - from_off;
    uint8_t* tmp = (uint8_t*)pal_alloc(n + 1u);
    if (tmp == NULL) FAULT();
    memcpy(tmp, b + from_off, n);
    SYNC();
    uint64_t addr = kqvm_cpu_alloc_string_result(cpu, (const char*)tmp, n);
    pal_free(tmp);
    if (addr == 0) COMPACT_RETRY_OR_FAULT(2);
    RA.tag = KQVM_TYPE_STRING; RA.aux = 0; RA.v.u = addr;
    RETRY_OK(); NEXT();
}
L_SSET: {                                                             /* str_set s, i, c: byte i of the buffer s = c */
    uint32_t len; const uint8_t* b = kqvm_string_bytes(cpu->mem, RA.v.u, &len);
    if (b == NULL) FAULT();
    kqvm_obj_header_t* h = kqvm_heap_header(cpu->mem, (size_t)RA.v.u);
    uint32_t cap = (h != NULL && h->payload_size >= 4u) ? h->payload_size - 4u : 0u;
    int64_t i = RB.v.i;
    if (i < 0 || (uint64_t)i >= cap) FAULT();
    cpu->mem->buf[RA.v.u + 4u + (uint64_t)i] = (uint8_t)RC.v.u;
    if ((uint64_t)i >= len) { uint32_t nl = (uint32_t)i + 1u; memcpy(cpu->mem->buf + RA.v.u, &nl, 4); }
    kqvm_cpu_forget_string_caches(cpu, RA.v.u);                        /* its code points, length, validity changed */
    NEXT();
}
L_SMEM: {                                                             /* str_mem d, s: the bytes of s (a buffer of that capacity holds it) */
    uint32_t len; const uint8_t* b = kqvm_string_bytes(cpu->mem, RB.v.u, &len);
    if (b == NULL) FAULT();
    SET_I64(RA, (int64_t)len); NEXT();
}
L_SCOPY: {                                                            /* str_copy d, s: the bytes of s into the buffer d */
    uint32_t len; const uint8_t* b = kqvm_string_bytes(cpu->mem, RB.v.u, &len);
    if (b == NULL || RA.v.u == 0) FAULT();
    kqvm_obj_header_t* h = kqvm_heap_header(cpu->mem, (size_t)RA.v.u);
    uint32_t cap = (h != NULL && h->payload_size >= 4u) ? h->payload_size - 4u : 0u;
    if (len > cap) FAULT();                                           /* longer than the buffer: a fault */
    memmove(cpu->mem->buf + RA.v.u + 4u, b, len);
    memcpy(cpu->mem->buf + RA.v.u, &len, 4);
    kqvm_cpu_forget_string_caches(cpu, RA.v.u);
    NEXT();
}

    /* actors (actor_glue.c): the arguments are in R[A+1..A+n]; a method operand is a
     * function index, or a vtable slot with bit 63 (the K[] entry says which) */
/* A spawn that returned 0: the class's `.actor` descriptor refused it (ActorException
 * with its message, in the spawner), the spawner's status already says why, or a fault. */
#define SPAWN_FAILED() do {                                                                          \
    if (vm->spawn_error != NULL) {                                                                   \
        char* spawn_msg = vm->spawn_error;                                                           \
        vm->spawn_error = NULL;                                                                      \
        SYNC();                                                                                      \
        int spawn_thrown = kqvm_vm_throw_named(vm, "koloq_actor_exception", spawn_msg, kqvm_vm_pc_index(fn, pc)); \
        pal_free(spawn_msg);                                                                         \
        if (!spawn_thrown) {                                                                         \
            if (vm->uncaught != 0) { vm->fault_opcode = (uint8_t)KQVM_OP(w); cpu->last_uncaught_exc_addr = vm->uncaught; cpu->status = KQVM_STATUS_FAULTED; return cpu->status; } \
            FAULT();                                                                                 \
        }                                                                                            \
        base = vm->base; fn = vm->fn; pc = vm->pc; mod = kqvm_vm_module_of(vm, fn);                  \
        NEXT();                                                                                      \
    }                                                                                                \
    if (cpu->status != KQVM_STATUS_RUNNING) { vm->fault_opcode = (uint8_t)KQVM_OP(w); return cpu->status; } \
    FAULT();                                                                                         \
} while (0)
/* The time limit `within` gives, in milliseconds, from `slot` (an integer): a negative one raises
 * ActorException; 0 waits for nothing but a reply already there (1 ms: the engine reads 0 as
 * no limit); past 2^32 - 1 ms, that. */
#define WITHIN_MS_OR_THROW(slot, out) do {                                                           \
    int64_t ms_ = (slot).v.i;                                                                       \
    if (ms_ < 0) THROW_NAMED("koloq_actor_exception", "within: a negative time limit");            \
    (out) = ms_ == 0 ? 1u : ms_ > (int64_t)UINT32_MAX ? UINT32_MAX : (uint32_t)ms_;                 \
} while (0)
L_ASPAWN: kx = KQVM_B(w); nx = KQVM_C(w); goto B_ASPAWN;
L_ASPAWNX: kx = *pc++ >> 8; nx = KQVM_B(w);    /* the K index in the extension word, the count in B */
B_ASPAWN: {
    TYPE_K_OR_FAULT(kx, t);
    uint32_t n = nx;
    if (KQVM_A(w) + 1u + n > fn->frame_size) FAULT();
    SYNC();
    uint64_t id = kqvm_vm_actor_spawn(vm, t, &RA + 1, n, NULL, NULL, 0);
    if (id == 0) SPAWN_FAILED();
    RA.tag = KQVM_TYPE_ACTOR_REF; RA.aux = 0; RA.v.u = id;
    NEXT();
}
L_ASPAWNP: kx = KQVM_B(w); nx = KQVM_C(w); goto B_ASPAWNP;
L_ASPAWNPX: kx = *pc++ >> 8; nx = KQVM_B(w);    /* the K index in the extension word, the count in B */
B_ASPAWNP: {                                   /* as aspawn; the pool's name string sits after the init arguments */
    TYPE_K_OR_FAULT(kx, t);
    uint32_t n = nx;
    if (KQVM_A(w) + 2u + n > fn->frame_size) FAULT();
    if (cpu->actor_registry == NULL) FAULT();
    uint32_t pool_len; const uint8_t* pool_name = kqvm_string_bytes(cpu->mem, (&RA)[1 + n].v.u, &pool_len);
    if (pool_name == NULL) FAULT();
    kqvm_scheduler_t* pool = kqvm_actor_registry_get_or_create_pool(cpu->actor_registry, (const char*)pool_name, pool_len, 0);
    if (pool == NULL) FAULT();
    SYNC();
    uint64_t id = kqvm_vm_actor_spawn(vm, t, &RA + 1, n, pool, NULL, 0);
    if (id == 0) SPAWN_FAILED();
    RA.tag = KQVM_TYPE_ACTOR_REF; RA.aux = 0; RA.v.u = id;
    NEXT();
}
L_ASPAWNW: kx = KQVM_B(w); nx = KQVM_C(w); goto B_ASPAWNW;
L_ASPAWNWX: kx = *pc++ >> 8; nx = KQVM_B(w);    /* the K index in the extension word, the count in B */
B_ASPAWNW: {                                   /* as aspawn; its options, an array of strings by pairs, after the init arguments */
    TYPE_K_OR_FAULT(kx, t);
    uint32_t n = nx;
    if (KQVM_A(w) + 2u + n > fn->frame_size) FAULT();
    if (cpu->actor_registry == NULL) FAULT();
    const uint8_t* pool_name = NULL; uint32_t pool_len = 0;
    const uint8_t* actor_name = NULL; uint32_t actor_name_len = 0;
    if (!kqvm_vm_spawn_options(vm, &(&RA)[1 + n], &pool_name, &pool_len, &actor_name, &actor_name_len)) FAULT();
    kqvm_scheduler_t* pool = NULL;
    if (pool_name != NULL) {
        pool = kqvm_actor_registry_get_or_create_pool(cpu->actor_registry, (const char*)pool_name, pool_len, 0);
        if (pool == NULL) FAULT();
    }
    SYNC();
    uint64_t id = kqvm_vm_actor_spawn(vm, t, &RA + 1, n, pool, (const char*)actor_name, actor_name_len);
    if (id == 0) SPAWN_FAILED();
    RA.tag = KQVM_TYPE_ACTOR_REF; RA.aux = 0; RA.v.u = id;
    NEXT();
}
/* An actor call's method: K[m], and with bits 63 and 59 the rank in the type K[m + 1] names
 * (the verifier checked both), which the message carries to its receiver (KQVM_METHOD_VIA). */
/* A call to `nil`, the actor reference that designates no actor (never assigned, or the
 * sender of a message no actor sent): ActorException, whatever the form of the call. */
#define KQVM_NIL_ACTOR_CALL "no actor: the actor reference is nil (it was never assigned, or it is the sender of a message no actor sent)"
#define METHOD_K_OR_FAULT(kidx, m) uint64_t m; do {                                              \
        if ((kidx) >= fn->k_count) FAULT();                                                        \
        m = fn->k[(kidx)].v.u;                                                                     \
        if ((m & KQVM_METHOD_SLOT_BIT) && (m & KQVM_METHOD_VIA_BIT)) {                               \
            if ((kidx) + 1u >= fn->k_count) FAULT();                                               \
            m = KQVM_METHOD_VIA(fn->k[(kidx) + 1u].v.u, m & 0xFFFFFFu);                             \
        }                                                                                          \
    } while (0)
L_ACALL: kx = KQVM_B(w); nx = KQVM_C(w); goto B_ACALL;
L_ACALLX: kx = *pc++ >> 8; nx = KQVM_B(w);    /* the K index in the extension word, the count in B */
B_ACALL: {
    METHOD_K_OR_FAULT(kx, m);
    uint32_t n = nx;
    if (KQVM_A(w) + 1u + n > fn->frame_size) FAULT();
    SYNC();
    if (RA.v.u == KQVM_CPU_NIL_ACTOR) THROW_NAMED("koloq_actor_exception", KQVM_NIL_ACTOR_CALL);
    uint64_t admit = 0;
    uint32_t callee_timeout_ms = 0;
    kqvm_wait_cycle_t cycle;
    int posted = kqvm_vm_actor_post(vm, RA.v.u, m, &RA + 1, n, KQVM_ACTOR_MSG_CALL, NULL, &callee_timeout_ms, &cycle, &admit);
    if (posted == KQVM_POST_UNCROSSABLE) {
        (void)kqvm_actor_throw_uncrossable(cpu, KQVM_OP_ACALL);
        RERAISE_UNCAUGHT_OR_END();
        FAULT();
    }
    if (posted == KQVM_POST_CYCLE) {
        (void)kqvm_actor_throw_deadlock(cpu, &cycle, KQVM_OP_ACALL);
        RERAISE_UNCAUGHT_OR_END();
        FAULT();
    }
    if (posted == KQVM_POST_FAILED) FAULT();
    /* KQVM_POST_REFUSED: a call without a reply that finds the mailbox full is dropped and counted */
    if (admit != 0) {
        /* "wait": the sender waits for its message to enter the mailbox */
        cpu->space_wait_target = RA.v.u;
        if (!kqvm_actor_wait_for_correlation(cpu, admit, (uint8_t)KQVM_WAIT_REG, KQVM_OP_ACALL,
                                            kqvm_runtime_config_call_wait_timeout_ms(callee_timeout_ms))) {
            RERAISE_UNCAUGHT_OR_END();
            FAULT();
        }
        if (cpu->has_pending_yield) { YIELD_IF_ASKED(); }
        if (cpu->status != KQVM_STATUS_RUNNING) { vm->fault_opcode = (uint8_t)KQVM_OP(w); return cpu->status; }
        base = vm->base; fn = vm->fn; pc = vm->pc; mod = kqvm_vm_module_of(vm, fn);   /* an exception may have unwound */
    }
    NEXT();
}
L_ACALLW: vm->wait_pc = pc - 1; kx = KQVM_B(w); nx = KQVM_C(w); goto B_ACALLW;
L_ACALLWX: vm->wait_pc = pc - 1; kx = *pc++ >> 8; nx = KQVM_B(w);    /* the K index in the extension word, the count in B */
B_ACALLW: {
    METHOD_K_OR_FAULT(kx, m);
    uint32_t n = nx;
    if (KQVM_A(w) + 1u + n > fn->frame_size) FAULT();
    SYNC();
    if (RA.v.u == KQVM_CPU_NIL_ACTOR) THROW_NAMED("koloq_actor_exception", KQVM_NIL_ACTOR_CALL);
    if (!kqvm_vm_before_await(vm)) { RERAISE_UNCAUGHT_OR_END(); FAULT(); }   /* onBeforeAwait raised: in place of the await */
    uint64_t correlation;
    uint32_t callee_timeout_ms = 0;                                   /* the target class's [actor].call_wait_timeout */
    kqvm_wait_cycle_t cycle;
    cpu->post_own_ms = kqvm_runtime_config_call_wait_timeout_ms(0);   /* a proxy's: no class here */
    if (cpu->post_own_ms == 0 && cpu->call_deadline_ns == 0 && (RA.v.u & KQVM_ACTOR_REMOTE_BIT) != 0) {
        /* never without a limit: the remote default, when no deadline of the chain bounds it */
        cpu->post_own_ms = kqvm_runtime_config_remote_timeout_ms();
    }
    cpu->post_delay_ms = kqvm_cpu_call_limit_ms(cpu, cpu->post_own_ms);
    cpu->refused_proxy = 0;
    int posted = kqvm_vm_actor_post(vm, RA.v.u, m, &RA + 1, n, KQVM_ACTOR_MSG_WAIT, &correlation, &callee_timeout_ms, &cycle,
                                   NULL);
    cpu->post_delay_ms = 0;
    if (posted != KQVM_POST_DONE) kqvm_cpu_settle_lent(cpu);       /* not sent: its loans taken back */
    if (posted == KQVM_POST_UNCROSSABLE) {
        (void)kqvm_actor_throw_uncrossable(cpu, KQVM_OP_ACALLW);
        RERAISE_UNCAUGHT_OR_END();
        FAULT();
    }
    if (posted == KQVM_POST_REFUSED) {
        (void)kqvm_actor_throw_mailbox_full(cpu, RA.v.u, KQVM_OP_ACALLW);
        RERAISE_UNCAUGHT_OR_END();
        FAULT();
    }
    if (posted == KQVM_POST_CYCLE) {
        /* this wait would close a cycle of waits: ActorException here, naming it (decision L24) */
        (void)kqvm_actor_throw_deadlock(cpu, &cycle, KQVM_OP_ACALLW);
        RERAISE_UNCAUGHT_OR_END();
        FAULT();
    }
    if (!posted) FAULT();
    /* the engine's own opcode for this wait: kqvm_actor_resume_message tells a
     * call wait and a future wait by it when the reply comes to a worker's suspended frame */
    vm->wait_slot = (uint8_t)KQVM_A(w);
    int waited = kqvm_actor_wait_for_correlation(cpu, correlation, (uint8_t)KQVM_WAIT_REG, KQVM_OP_ACALLW,
                                                kqvm_runtime_config_call_wait_timeout_ms(callee_timeout_ms));
    if (!cpu->has_pending_yield) kqvm_cpu_settle_lent(cpu);       /* the wait is over: the loans taken back */
    if (!waited) {
        RERAISE_UNCAUGHT_OR_END();                                    /* the callee failed: its exception, through this VM's tries */
        FAULT();
    }
    if (cpu->has_pending_yield) { YIELD_IF_ASKED(); }               /* a worker: the reply comes with the resume */
    if (cpu->status != KQVM_STATUS_RUNNING) { vm->fault_opcode = (uint8_t)KQVM_OP(w); return cpu->status; }
    kqvm_vm_slot_of(&RA, cpu->r[KQVM_WAIT_REG]);                      /* the root: the reply is in the register */
    kqvm_vm_reply_to_slot(vm, &RA);                                   /* a struct or a tuple: into the slots reserved for it */
    base = vm->base; fn = vm->fn; pc = vm->pc; mod = kqvm_vm_module_of(vm, fn);                        /* an exception may have unwound */
    NEXT();
}
L_ACALLWW: vm->wait_pc = pc - 1; kx = KQVM_B(w); nx = KQVM_C(w); goto B_ACALLWW;
L_ACALLWWX: vm->wait_pc = pc - 1; kx = *pc++ >> 8; nx = KQVM_B(w);    /* the K index in the extension word, the count in B */
B_ACALLWW: {                                   /* as actor_call_wait, at most R[A+1+n] ms (`within`) */
    METHOD_K_OR_FAULT(kx, m);
    uint32_t n = nx;
    if (KQVM_A(w) + 2u + n > fn->frame_size) FAULT();
    SYNC();
    uint32_t within_ms;
    WITHIN_MS_OR_THROW((&RA)[1 + n], within_ms);
    if (RA.v.u == KQVM_CPU_NIL_ACTOR) THROW_NAMED("koloq_actor_exception", KQVM_NIL_ACTOR_CALL);
    if (!kqvm_vm_before_await(vm)) { RERAISE_UNCAUGHT_OR_END(); FAULT(); }   /* onBeforeAwait raised: in place of the await */
    uint64_t correlation;
    uint32_t callee_timeout_ms = 0;                                   /* the class's limit: `within` replaces it */
    kqvm_wait_cycle_t cycle;
    cpu->post_own_ms = within_ms;
    cpu->post_delay_ms = kqvm_cpu_call_limit_ms(cpu, within_ms);
    cpu->refused_proxy = 0;
    cpu->post_within = 1;
    int posted = kqvm_vm_actor_post(vm, RA.v.u, m, &RA + 1, n, KQVM_ACTOR_MSG_WAIT, &correlation, &callee_timeout_ms, &cycle,
                                   NULL);
    cpu->post_within = 0;
    cpu->post_delay_ms = 0;
    if (posted != KQVM_POST_DONE) kqvm_cpu_settle_lent(cpu);       /* not sent: its loans taken back */
    if (posted == KQVM_POST_UNCROSSABLE) {
        (void)kqvm_actor_throw_uncrossable(cpu, KQVM_OP_ACALLWW);
        RERAISE_UNCAUGHT_OR_END();
        FAULT();
    }
    if (posted == KQVM_POST_REFUSED) {
        (void)kqvm_actor_throw_mailbox_full(cpu, RA.v.u, KQVM_OP_ACALLWW);
        RERAISE_UNCAUGHT_OR_END();
        FAULT();
    }
    if (posted == KQVM_POST_CYCLE) {
        /* this wait would close a cycle of waits: ActorException here, naming it (decision L24) */
        (void)kqvm_actor_throw_deadlock(cpu, &cycle, KQVM_OP_ACALLWW);
        RERAISE_UNCAUGHT_OR_END();
        FAULT();
    }
    if (!posted) FAULT();
    /* the engine's own opcode for this wait: kqvm_actor_resume_message tells a
     * call wait and a future wait by it when the reply comes to a worker's suspended frame */
    vm->wait_slot = (uint8_t)KQVM_A(w);
    int waited = kqvm_actor_wait_for_correlation(cpu, correlation, (uint8_t)KQVM_WAIT_REG, KQVM_OP_ACALLWW, within_ms);
    if (!cpu->has_pending_yield) kqvm_cpu_settle_lent(cpu);       /* the wait is over: the loans taken back */
    if (!waited) {
        RERAISE_UNCAUGHT_OR_END();                                    /* the callee failed: its exception, through this VM's tries */
        FAULT();
    }
    if (cpu->has_pending_yield) { YIELD_IF_ASKED(); }               /* a worker: the reply comes with the resume */
    if (cpu->status != KQVM_STATUS_RUNNING) { vm->fault_opcode = (uint8_t)KQVM_OP(w); return cpu->status; }
    kqvm_vm_slot_of(&RA, cpu->r[KQVM_WAIT_REG]);                      /* the root: the reply is in the register */
    kqvm_vm_reply_to_slot(vm, &RA);                                   /* a struct or a tuple: into the slots reserved for it */
    base = vm->base; fn = vm->fn; pc = vm->pc; mod = kqvm_vm_module_of(vm, fn);                        /* an exception may have unwound */
    NEXT();
}
L_ACALLA: kx = KQVM_B(w); nx = KQVM_C(w); goto B_ACALLA;
L_ACALLAX: kx = *pc++ >> 8; nx = KQVM_B(w);    /* the K index in the extension word, the count in B */
B_ACALLA: {
    METHOD_K_OR_FAULT(kx, m);
    uint32_t n = nx;
    if (KQVM_A(w) + 1u + n > fn->frame_size) FAULT();
    SYNC();
    if (RA.v.u == KQVM_CPU_NIL_ACTOR) THROW_NAMED("koloq_actor_exception", KQVM_NIL_ACTOR_CALL);
    uint64_t correlation;
    uint64_t admit = 0;
    uint32_t callee_timeout_ms = 0;
    kqvm_wait_cycle_t cycle;
    uint64_t target_id = RA.v.u;
    int posted = kqvm_vm_actor_post(vm, target_id, m, &RA + 1, n, KQVM_ACTOR_MSG_ASYNC, &correlation, &callee_timeout_ms,
                                   &cycle, &admit);
    if (posted == KQVM_POST_UNCROSSABLE) {
        (void)kqvm_actor_throw_uncrossable(cpu, KQVM_OP_ACALLA);
        RERAISE_UNCAUGHT_OR_END();
        FAULT();
    }
    if (posted == KQVM_POST_CYCLE) {
        (void)kqvm_actor_throw_deadlock(cpu, &cycle, KQVM_OP_ACALLA);
        RERAISE_UNCAUGHT_OR_END();
        FAULT();
    }
    if (posted == KQVM_POST_REFUSED) {
        (void)kqvm_actor_throw_mailbox_full(cpu, target_id, KQVM_OP_ACALLA);
        RERAISE_UNCAUGHT_OR_END();
        FAULT();
    }
    if (posted != KQVM_POST_DONE) FAULT();
    RA.tag = KQVM_TYPE_FUTURE; RA.aux = 0; RA.v.u = correlation;
    if (admit != 0) {
        /* "wait": the future is the caller's already; it waits for its message to enter the mailbox */
        cpu->space_wait_target = target_id;
        if (!kqvm_actor_wait_for_correlation(cpu, admit, (uint8_t)KQVM_WAIT_REG, KQVM_OP_ACALLA,
                                            kqvm_runtime_config_call_wait_timeout_ms(callee_timeout_ms))) {
            RERAISE_UNCAUGHT_OR_END();
            FAULT();
        }
        if (cpu->has_pending_yield) { YIELD_IF_ASKED(); }
        if (cpu->status != KQVM_STATUS_RUNNING) { vm->fault_opcode = (uint8_t)KQVM_OP(w); return cpu->status; }
        base = vm->base; fn = vm->fn; pc = vm->pc; mod = kqvm_vm_module_of(vm, fn);
    }
    NEXT();
}
L_FWAIT: {
    uint64_t correlation = RB.v.u;
    SYNC();
    if (cpu->actor_registry == NULL || !kqvm_actor_registry_has_correlation(cpu->actor_registry, correlation)) {
        /* awaited already, or never a future: an ActorException (spec 11.4 rule 2) */
        THROW_NAMED("koloq_actor_exception", "invalid or already-consumed future handle");
    }
    if (!kqvm_vm_before_await(vm)) { RERAISE_UNCAUGHT_OR_END(); FAULT(); }   /* onBeforeAwait raised: in place of the await */
    {
        kqvm_wait_cycle_t cycle;                                        /* a wait on a future takes part in a cycle too */
        cycle.len = kqvm_actor_registry_begin_wait(cpu->actor_registry, correlation, cpu->actor_id, cycle.path,
                                                  sizeof(cycle.path) / sizeof(cycle.path[0]));
        if (cycle.len != 0) {
            (void)kqvm_actor_throw_deadlock(cpu, &cycle, KQVM_OP_FWAIT);
            RERAISE_UNCAUGHT_OR_END();
            FAULT();
        }
    }
    vm->wait_slot = (uint8_t)KQVM_A(w);
    if (!kqvm_actor_wait_for_correlation(cpu, correlation, (uint8_t)KQVM_WAIT_REG, KQVM_OP_FWAIT,
                                        kqvm_runtime_config_call_wait_timeout_ms(0))) {
        RERAISE_UNCAUGHT_OR_END();                                    /* the callee failed: its exception, through this VM's tries */
        FAULT();
    }
    if (cpu->has_pending_yield) { YIELD_IF_ASKED(); }
    if (cpu->status != KQVM_STATUS_RUNNING) { vm->fault_opcode = (uint8_t)KQVM_OP(w); return cpu->status; }
    kqvm_vm_slot_of(&RA, cpu->r[KQVM_WAIT_REG]);
    kqvm_vm_reply_to_slot(vm, &RA);
    base = vm->base; fn = vm->fn; pc = vm->pc; mod = kqvm_vm_module_of(vm, fn);
    NEXT();
}
L_FWAITW: {                                    /* as future_wait, at most R[C] ms (`within`); past it the future stays valid */
    uint64_t correlation = RB.v.u;
    SYNC();
    uint32_t within_ms;
    WITHIN_MS_OR_THROW(RC, within_ms);
    if (cpu->actor_registry == NULL || !kqvm_actor_registry_has_correlation(cpu->actor_registry, correlation)) {
        /* awaited already, or never a future: an ActorException (spec 11.4 rule 2) */
        THROW_NAMED("koloq_actor_exception", "invalid or already-consumed future handle");
    }
    if (!kqvm_vm_before_await(vm)) { RERAISE_UNCAUGHT_OR_END(); FAULT(); }   /* onBeforeAwait raised: in place of the await */
    {
        kqvm_wait_cycle_t cycle;                                        /* a wait on a future takes part in a cycle too */
        cycle.len = kqvm_actor_registry_begin_wait(cpu->actor_registry, correlation, cpu->actor_id, cycle.path,
                                                  sizeof(cycle.path) / sizeof(cycle.path[0]));
        if (cycle.len != 0) {
            (void)kqvm_actor_throw_deadlock(cpu, &cycle, KQVM_OP_FWAITW);
            RERAISE_UNCAUGHT_OR_END();
            FAULT();
        }
    }
    vm->wait_slot = (uint8_t)KQVM_A(w);
    if (!kqvm_actor_wait_for_correlation(cpu, correlation, (uint8_t)KQVM_WAIT_REG, KQVM_OP_FWAITW,
                                        within_ms)) {
        RERAISE_UNCAUGHT_OR_END();                                    /* the callee failed: its exception, through this VM's tries */
        FAULT();
    }
    if (cpu->has_pending_yield) { YIELD_IF_ASKED(); }
    if (cpu->status != KQVM_STATUS_RUNNING) { vm->fault_opcode = (uint8_t)KQVM_OP(w); return cpu->status; }
    kqvm_vm_slot_of(&RA, cpu->r[KQVM_WAIT_REG]);
    kqvm_vm_reply_to_slot(vm, &RA);
    base = vm->base; fn = vm->fn; pc = vm->pc; mod = kqvm_vm_module_of(vm, fn);
    NEXT();
}
/* A signal's constant: K[m] its rank with bits 63 and 59 (as an interface's method), K[m + 1]
 * the type that declares it. */
#define SIGNAL_K_OR_FAULT(kidx, st, sr) kqvm_type_id_t st; uint32_t sr; do {                    \
        if ((kidx) + 1u >= fn->k_count) FAULT();                                               \
        uint64_t k_ = fn->k[(kidx)].v.u;                                                       \
        if (!(k_ & KQVM_METHOD_SLOT_BIT) || !(k_ & KQVM_METHOD_VIA_BIT)) FAULT();                \
        sr = (uint32_t)(k_ & 0xFFFFFFu);                                                       \
        st = (kqvm_type_id_t)fn->k[(kidx) + 1u].v.u;                                            \
    } while (0)
/* The name a `from` names, `name:<name>`: its bytes past the prefix; another prefix raises
 * ActorException naming it (a prefix this version does not know: `nx:` comes with the bus). */
#define SIGNAL_NAME_OR_THROW(slot, nb, nl) const uint8_t* nb; uint32_t nl; do {                \
        uint32_t len_; const uint8_t* b_ = kqvm_string_bytes(cpu->mem, (slot).v.u, &len_);      \
        if (b_ == NULL) FAULT();                                                               \
        if (len_ < 5 || memcmp(b_, "name:", 5) != 0) {                                         \
            THROW_NAMED_FMT("koloq_actor_exception", "subscribe: '%.*s' names no actor: the form is \"name:<name>\"", \
                            (int)(len_ < 60 ? len_ : 60), (const char*)b_);                    \
        }                                                                                      \
        nb = b_ + 5; nl = len_ - 5;                                                            \
    } while (0)
L_AEMIT: kx = KQVM_B(w); nx = KQVM_C(w); goto B_AEMIT;
L_AEMITX: kx = *pc++ >> 8; nx = KQVM_B(w);    /* the K index in the extension word, the count in B */
B_AEMIT: {                                     /* emit signal m of the running actor with R[A+1..A+n] */
    SIGNAL_K_OR_FAULT(kx, st, sr);
    uint32_t n = nx;
    if (KQVM_A(w) + 1u + n > fn->frame_size) FAULT();
    SYNC();
    cpu->crossing_refused[0] = '\0';
    kqvm_vm_actor_emit(vm, st, sr, &RA + 1, n);
    if (cpu->crossing_refused[0] != '\0') {
        (void)kqvm_actor_throw_uncrossable(cpu, KQVM_OP_AEMIT);
        RERAISE_UNCAUGHT_OR_END();
        FAULT();
    }
    NEXT();
}
L_ASUB: kx = KQVM_B(w); goto B_ASUB;
L_ASUBX: kx = *pc++ >> 8;              /* the K index in the extension word */
B_ASUB: {                                      /* subscribe the running actor to signal m of the actor R[A] */
    SIGNAL_K_OR_FAULT(kx, st, sr);
    if (cpu->actor_registry == NULL) FAULT();
    if (RA.v.u == KQVM_CPU_NIL_ACTOR) THROW_NAMED("koloq_actor_exception", "subscribe: the actor is nil");
    if (!kqvm_actor_subscribe(cpu->actor_registry, cpu->actor_id, st, sr, RA.v.u, NULL, 0)) FAULT();
    NEXT();
}
L_ASUBFROM: kx = KQVM_B(w); goto B_ASUBFROM;
L_ASUBFROMX: kx = *pc++ >> 8;              /* the K index in the extension word */
B_ASUBFROM: {                                  /* subscribe to signal m of the actor named R[A], now or later */
    SIGNAL_K_OR_FAULT(kx, st, sr);
    if (cpu->actor_registry == NULL) FAULT();
    SIGNAL_NAME_OR_THROW(RA, nb, nl);
    if (!kqvm_actor_subscribe(cpu->actor_registry, cpu->actor_id, st, sr, 0, (const char*)nb, nl)) FAULT();
    NEXT();
}
L_AUNSUB: kx = KQVM_B(w); goto B_AUNSUB;
L_AUNSUBX: kx = *pc++ >> 8;              /* the K index in the extension word */
B_AUNSUB: {                                    /* end the subscription to signal m of R[A], a reference or a name */
    SIGNAL_K_OR_FAULT(kx, st, sr);
    if (cpu->actor_registry == NULL) FAULT();
    if (RA.tag == KQVM_TYPE_STRING || RA.tag == KQVM_TYPE_POOL) {
        SIGNAL_NAME_OR_THROW(RA, nb, nl);
        (void)kqvm_actor_unsubscribe(cpu->actor_registry, cpu->actor_id, st, sr, 0, (const char*)nb, nl);
    } else {
        (void)kqvm_actor_unsubscribe(cpu->actor_registry, cpu->actor_id, st, sr, RA.v.u, NULL, 0);
    }
    NEXT();
}
L_ASELF:   RA.tag = KQVM_TYPE_ACTOR_REF; RA.aux = 0; RA.v.u = cpu->actor_id; NEXT();

    /* timers (the engine's timer manager; a firing posts onTimer(name) to the actor) */
#define TIMERS_OR_FAULT() do { if (cpu->actor_registry == NULL || cpu->actor_registry->timers == NULL) FAULT(); } while (0)
#define TIMER_NAME_OR_FAULT(slot, nb, nl) uint32_t nl; const uint8_t* nb; do { nb = kqvm_string_bytes(cpu->mem, (slot).v.u, &nl); if (nb == NULL) FAULT(); } while (0)
L_ATIMER: { TIMERS_OR_FAULT(); TIMER_NAME_OR_FAULT(RA, nb, nl);         /* every R[B] ms, the first after R[C] ms */
            if (!kqvm_timer_manager_schedule_delayed(cpu->actor_registry->timers, cpu->actor_id, nb, nl,
                                                    RB.v.i > 0 ? (uint64_t)RB.v.i : 0u, 1, RC.v.i > 0 ? (uint64_t)RC.v.i : 0u)) FAULT();
            NEXT(); }
L_AONCE:  { TIMERS_OR_FAULT(); TIMER_NAME_OR_FAULT(RA, nb, nl);
            if (!kqvm_timer_manager_schedule(cpu->actor_registry->timers, cpu->actor_id, nb, nl, RB.v.i > 0 ? (uint64_t)RB.v.i : 0u, 0)) FAULT();
            NEXT(); }
L_ACANCEL: { TIMERS_OR_FAULT(); TIMER_NAME_OR_FAULT(RA, nb, nl);
             kqvm_timer_manager_cancel(cpu->actor_registry->timers, cpu->actor_id, nb, nl); NEXT(); }
L_ACANCELALL: { TIMERS_OR_FAULT(); kqvm_timer_manager_cancel_all(cpu->actor_registry->timers, cpu->actor_id); NEXT(); }
L_AHASTIMER: { TIMERS_OR_FAULT(); TIMER_NAME_OR_FAULT(RB, nb, nl);
               SET_BOOL(RA, kqvm_timer_manager_has(cpu->actor_registry->timers, cpu->actor_id, nb, nl)); NEXT(); }
L_ASENDER: RA.tag = KQVM_TYPE_ACTOR_REF; RA.aux = 0; RA.v.u = cpu->current_sender; NEXT();

    /* exceptions */
L_EXC:    RA = vm->regs[0]; NEXT();
L_TRY:    NEXT();                                                   /* a marker: the table is static */
L_TRYEND: NEXT();
L_FINALLY: {
    if (vm->finally_count >= KQVM_MAX_PARKED || KQVM_BX(w) >= fn->try_count) FAULT();
    vm->finallies[vm->finally_count].depth = (uint32_t)vm->depth;
    vm->finallies[vm->finally_count].try_index = KQVM_BX(w);
    vm->finally_count++;
    NEXT();
}
L_FINALLYEND: {
    if (vm->finally_count == 0) NEXT();                             /* a finally reached otherwise: nothing pending */
    uint32_t t = vm->finallies[--vm->finally_count].try_index;
    if (vm->parked_count > 0 && vm->parked[vm->parked_count - 1u].depth == vm->depth &&
        vm->parked[vm->parked_count - 1u].try_index == t) {
        kqvm_slot_t* p = &vm->regs[1 + --vm->parked_count];
        uint64_t exc = p->v.u; kqvm_type_id_t type = (kqvm_type_id_t)p->tag;
        p->tag = KQVM_SLOT_EMPTY; p->v.u = 0;
        SYNC();
        if (!kqvm_vm_raise(vm, exc, type, fn->tries[t].start, fn->tries[t].start)) {   /* the outer tries only */
            vm->fault_opcode = (uint8_t)KQVM_OP(w); cpu->last_uncaught_exc_addr = vm->uncaught; cpu->status = KQVM_STATUS_FAULTED; return cpu->status;
        }
        base = vm->base; fn = vm->fn; pc = vm->pc; mod = kqvm_vm_module_of(vm, fn);
    }
    NEXT();
}
L_THROW: {
    if (RA.v.u == 0) THROW_NAMED("koloq_null_pointer_exception", "throw of a nil reference");
    kqvm_type_id_t t = kqvm_vm_object_type(vm, &RA);
    vm->throw_cause = KQVM_C(w) != 0 ? RB.v.u : 0;            /* a throw in a handler: the exception it handles */
    RAISE_OR_END(RA.v.u, t);
}
L_RETHROW: {
    if (vm->regs[0].v.u == 0) FAULT();
    RAISE_OR_END(vm->regs[0].v.u, (kqvm_type_id_t)vm->regs[0].tag);
}

L_UNIMPLEMENTED:
    FAULT();
}

#if defined(__clang__)
#pragma clang diagnostic pop
#elif defined(__GNUC__)
#pragma GCC diagnostic pop
#endif
