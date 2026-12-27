/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* vm.h -- the frame-register VM, kqvm.
 *
 * The format is in doc/format/kqx.md, the opcodes in doc/format/opcodes.md
 * (generated into opcode.h).
 *
 * It shares with the runtime the heap (memory.h), the RTTI (rtti.h), the PAL
 * and, through an adapter, the natives. Its own state is here: 16-byte tagged
 * slots as registers, a window per call, a C-side call stack, 32-bit
 * instructions.
 */
#ifndef KQVM_VM_H
#define KQVM_VM_H

#include <stddef.h>
#include <stdint.h>
#include "kqvm/types.h"
#include "kqvm/memory.h"
#include "kqvm/rtti.h"
#include "kqvm/cpu.h"
#include "kqvm/opcode.h"

/* ---- slots ------------------------------------------------------------- */

/* A frame slot: the tag (a type id), then the 8-byte value, aligned. A by-value
 * composite occupies a tag slot followed by ceil(width / 16) payload slots tagged
 * KQVM_SLOT_CONTINUED, its bytes laid out as in the heap (doc/format/kqx.md). */
typedef struct kqvm_slot {
    uint32_t tag;
    uint32_t aux;             /* unused by the VM; a debugger may mark a slot */
    union {
        int64_t  i;
        uint64_t u;           /* a heap address: an offset into mem->buf, as kqvm_val_t */
        double   f;
    } v;
} kqvm_slot_t;

/* A slot's value: a float32 is held widened to double in the slot, as a float in kqvm_val_t. */
static inline kqvm_val_t kqvm_slot_val(const kqvm_slot_t* s) {
    kqvm_val_t v;
    v.tag = (kqvm_type_id_t)s->tag;
    v.as.u64 = 0;
    if (s->tag == KQVM_TYPE_FLOAT64) v.as.f64 = s->v.f;
    else if (s->tag == KQVM_TYPE_FLOAT32) v.as.f32 = (float)s->v.f;
    else v.as.u64 = s->v.u;
    return v;
}

#define KQVM_SLOT_CONTINUED 0xFFu
#define KQVM_SLOT_EMPTY 0u
#define KQVM_MAX_PARKED 15u
#define KQVM_REG_SLOTS 16u

/* ---- the program ------------------------------------------------------- */

typedef struct kqvm_local {
    uint32_t name_idx;
    kqvm_type_id_t type_id;
    uint8_t slot;             /* the local's first slot */
    uint32_t start, end;      /* live while start <= pc < end (word indexes) */
} kqvm_local_t;

typedef struct kqvm_try {
    uint32_t start, end;      /* [start, end) in words */
    uint32_t handler;
    uint32_t finally_;        /* UINT32_MAX: none */
    kqvm_type_id_t exc_type;
} kqvm_try_t;

typedef struct kqvm_fn {
    const uint32_t* code;     /* the function's words, code[0] at word index `start` of TEXT */
    uint32_t start;           /* word index in TEXT, for the debugger and the GC's live ranges */
    uint32_t count;           /* words */
    uint32_t name_idx;
    kqvm_type_id_t return_type;
    uint8_t param_count;      /* the parameters' SLOTS (a by-value composite: 1 + its payload slots): a call zeroes the window from there */
    uint8_t frame_size;       /* slots the function touches, callee windows excluded */
    uint8_t ret_slots;        /* payload slots of a composite result (0: a scalar or a reference) */
    uint8_t params;           /* the parameter records (the first `params` of `locals`); 0 in a program written in C */
    const kqvm_slot_t* k;      /* K[]: the constants, typed */
    uint16_t k_count;
    const kqvm_try_t* tries;
    uint16_t try_count;
    const kqvm_local_t* locals;
    uint32_t local_count;
    /* the module (program or library) the function belongs to; NULL = the VM's
     * program (a program written by hand, its functions in static arrays) */
    const struct kqvm_prog* module;
    uint32_t field_base;      /* the function's block of the module's fields table: `getf F` reads entry field_base + F (0 in a program written in C: the whole table) */
} kqvm_fn_t;

typedef struct kqvm_field {
    kqvm_type_id_t owner_type;
    uint32_t name_idx;
    uint32_t offset;          /* bytes from the object's start (a class: after the vtable pointer) */
    kqvm_type_id_t type_id;    /* the field's storage type */
} kqvm_field_t;

typedef struct kqvm_prog {
    const kqvm_fn_t* fns;
    uint32_t fn_count;
    uint32_t entry;           /* index of main in fns */
    const kqvm_field_t* fields;
    uint32_t field_count;
    const kqvm_rtti_table_t* rtti;
    /* strings a test program prints (the unit tests: no opcode prints, output
     * goes through natives) */
    const char* const* strings;
    /* Modules (doc/format/kqd.md): the program is module 0, a loaded
     * dynamic library a later id; `modules` lists them by id (the program's own
     * entry included), shared by every VM over the program. A function reference
     * in a slot packs its module's id and its index (KQVM_FNREF). NULL/0 for a
     * program without libraries. */
    uint32_t id;
    const struct kqvm_prog* const* modules;
    uint32_t module_count;
    /* or, for a loaded program, the dynamic library registry its modules are the
     * libraries of (a library's own program points at it too) */
    const struct kqvm_dynlib_registry* dynlibs;
    /* The functions the module imports (doc/format/kqd.md): `callx Bx`
     * calls imports[Bx], bound by the loader once the dependencies are loaded (an
     * executable's block at the end of its RTTI section; a library's KQDL import
     * table). NULL/0 for a module that imports nothing. */
    const struct kqvm_fn* const* imports;
    /* The module's receivers of signals (`RCVR`, doc/format/rtti.md section 9 bis): which of
     * its functions receives which signal for which class, in the module's own type ids.
     * NULL/0 for a module without one. */
    const struct kqvm_receiver* receivers;
    uint32_t receiver_count;
    uint32_t import_count;
    /* A loaded program's package (`name\nversion`) and the names it declares on the bus (a line
     * `name\tkind\tcontract,...` each), which `lang.vm` gives; NULL for a library or a module
     * built without them, read as "". */
    const char* package;
    const char* bus_names;
} kqvm_prog_t;

/* A function reference (an ADDRESS-tagged slot, `loadfn`, `callr`, a message's
 * method id): the module's id in the high word, the function's index in the low. */
/* A function reference: bit 60 set (a zeroed function value, 0, is nil: calling it throws
 * NullPointerException; bit 63 is an actor's vtable slot, KQVM_METHOD_SLOT_BIT, bits 61 and 62
 * the runtime's code addresses, KQVM_CODE_MAIN_BIT and KQVM_CODE_LIB_BIT, which the actor engine
 * reads), the module's id above bit 32, the function's index below. */
#define KQVM_FNREF_BIT (1ull << 60)
#define KQVM_FNREF(module_id, index) (KQVM_FNREF_BIT | (((uint64_t)(module_id)) << 32) | (uint64_t)(uint32_t)(index))
#define KQVM_FNREF_MODULE(ref) ((uint32_t)(((ref) >> 32) & 0x0FFFFFFFu))
#define KQVM_FNREF_INDEX(ref) ((uint32_t)(ref))

/* ---- the running VM ---------------------------------------------------- */

typedef struct kqvm_ci {
    const uint32_t* ret_pc;
    kqvm_slot_t* base;
    const kqvm_fn_t* fn;
    uint16_t ret_slot;
} kqvm_ci_t;

/* kqvm's vtable of a class: function indexes, one per virtual slot, in C memory
 * (cpu.c). An object's first 8 bytes hold its class's index in vm->vtables + 1
 * (0: none), not a heap address: nothing in the heap to keep alive. */
/* Model B (rtti.h): the table of a class seen as one of its later bases -- for
 * each slot of the base's own vtable, the function the real class runs, the
 * `self` it gets (the start of the object plus the shift of the sub-object that
 * implements the method) and that sub-object's class. Built on the first call
 * through a view at `hidden_offset`, kept with the class's vtable. */
/* The first word of an object kqvm instantiates: its class's vtable index plus one,
 * shifted left by one -- even and non-zero, so that bit 0 tells a view's hidden word
 * (rtti.h, KQVM_IS_HIDDEN_WORD) from it without a type lookup. */
#define KQVM_VTABLE_WORD(index1) ((uint64_t)(index1) << 1)
#define KQVM_VTABLE_INDEX1(word) ((word) >> 1)

/* The CPU's register an actor wait's reply comes through (cpu.c's pending_wait_dest_reg). */
#define KQVM_WAIT_REG 1u

typedef struct kqvm_vm_secondary {
    uint32_t hidden_offset;
    kqvm_type_id_t base;
    const kqvm_fn_t** fns;    /* NULL: no implementation */
    uint32_t* shifts;
    kqvm_type_id_t* self_types;
    uint32_t count;
} kqvm_vm_secondary_t;

typedef struct kqvm_vm_vtable {
    kqvm_type_id_t class_id;
    /* the generation of `class_id`'s entry when the table was built (rtti.h): an entry an unloaded
     * library left, freed and taken by another load, names another class -- its table is built again */
    uint32_t type_generation;
    const kqvm_fn_t** fns;    /* one per virtual slot, NULL: no implementation; a function of any module */
    uint32_t count;
    kqvm_vm_secondary_t* secondaries;
    uint32_t secondary_count;
} kqvm_vm_vtable_t;

typedef struct kqvm_vm {
    kqvm_cpu_t* cpu;           /* the shared state: mem, rtti, status, halt code; and the
                               * register bank and the native stack the natives' adapter uses */
    const kqvm_prog_t* prog;
    kqvm_slot_t* stack;        /* the slots: the stack region of cpu->mem, 16-byte aligned */
    size_t stack_slots;
    kqvm_ci_t* calls;
    size_t call_cap;
    size_t depth;
    /* the current frame */
    kqvm_slot_t* base;
    const kqvm_fn_t* fn;
    const uint32_t* pc;
    uint64_t steps;
    uint8_t fault_opcode;
    kqvm_vm_vtable_t* vtables;
    size_t vtable_count, vtable_cap;
    /* during a native call: the native stack's slots the adapter laid out, [native_sp, stack_top) */
    uint64_t native_sp;
    /* the CPU's SP when this VM last started to run (kqvm_vm_run): a runtime helper under one of its
     * instructions roots what it builds below it, and the collector walks [SP, rest_sp) -- not up to
     * the stack's top, which an actor's message machinery leaves far above (every collection walked
     * most of the stack: the compiler's actors ran 50 times slower) */
    uint64_t rest_sp;
    /* the compaction retries (cpu.c, COMPACT_RETRY_OR_FAULT): the instruction retried last
     * and how many times in a row -- an allocation that keeps failing is the exhaustion it is */
    const uint32_t* compact_retry_pc;
    int compact_retry_count;
    uint8_t between_instructions;   /* a collection run at a safepoint: `pc` is the next instruction */
    /* the slot an actor wait's reply goes to (`acallw`, `fwait`): the engine delivers it through the CPU's
     * register KQVM_WAIT_REG -- it has 19, and a slot index past them was written beyond `cpu->r`
     * (257_actor_records under ASan) */
    uint8_t wait_slot;
    /* the first word of the call wait (`acallw`, `acallww`) the actor is parked on: an image in
     * progress names it, and its resume runs it again */
    const uint32_t* wait_pc;
    /* set by the resume of an image in progress: the call wait it runs again does not call
     * onBeforeAwait a second time (no hook runs around an image in progress) */
    uint8_t resume_no_hook;

    /* Exceptions. The architecture register EXC and the
     * exceptions parked while a `finally` runs live in slots reserved at the bottom of
     * the stack region, below the frames (`regs`, KQVM_REG_SLOTS of them: the collector walks them as
     * it walks a frame): regs[0] = EXC, regs[1 + i] = parked exception i. */
    kqvm_slot_t* regs;
    struct { uint32_t depth; uint32_t try_index; } parked[KQVM_MAX_PARKED];
    uint32_t parked_count;
    /* the `finally` blocks being run, innermost last: FINALLYEND pops one */
    struct { uint32_t depth; uint32_t try_index; } finallies[KQVM_MAX_PARKED];
    uint32_t finally_count;
    uint64_t uncaught;        /* the exception that ended the program, 0 if none */
    /* the cause a `throw` in a handler names (THROW with C = 1: the exception the handler
     * handles, R[B]), read and cleared by the throw site's record; 0 for any other raise */
    uint64_t throw_cause;

    /* Actors. A message runs as a frame called from the
     * synthetic root frame `root_fn` (one slot: the result), whose code is the
     * sentinel word: a return that lands on it ends the message (`message_done`),
     * the reply is in stack[0]. The VM of an actor belongs to the actor
     * (kqvm_actor_t.vm) and shares the program (`prog`) with the root's VM. */
    kqvm_fn_t root_fn;
    uint32_t sentinel_word;
    int message_done;
    kqvm_type_id_t message_return_type;   /* KQVM_TYPE_NONE when the message replies nothing */
    /* A spawn refused by the class's `.actor` descriptor: its message (pal_alloc'd),
     * thrown as ActorException by the spawn handler, which frees it. */
    char* spawn_error;
} kqvm_vm_t;

/* Sets `vm` up on `cpu` (initialised by kqvm_cpu_init on a memory with a stack):
 * the slots take the stack region, the call stack is allocated. */
int kqvm_vm_init(kqvm_vm_t* vm, kqvm_cpu_t* cpu, const kqvm_prog_t* prog);

/* The trace switches (KQVM_TRACE_LOAD, KQVM_TRACE_CAST, KQVM_TRACE_ACTORS, KQVM_TRACE_GC), read once, by the first
 * kqvm_vm_init of the process: a lazy read at the first use raced between the workers, and
 * a read at each kqvm_vm_init raced with the workers of a previous registry (TSan). */
extern int kqvm_trace_load;
extern int kqvm_trace_cast;
extern int kqvm_trace_actors;
extern int kqvm_trace_gc;
void kqvm_vm_free(kqvm_vm_t* vm);

/* Runs the entry function with `argc` arguments already placed in slots 0..argc-1
 * of the first window, for at most `max_steps` instructions (0: no limit).
 * KQVM_STATUS_HALTED when HALT ran (cpu->halt_code), KQVM_STATUS_FAULTED on a fault
 * (vm->fault_opcode), else the step limit. */
kqvm_status_t kqvm_vm_run(kqvm_vm_t* vm, uint64_t max_steps);

/* The function a reference designates (NULL: no such module or index), and the
 * reference of a function (its module's id and its index). */
const kqvm_fn_t* kqvm_vm_resolve_fnref(const kqvm_vm_t* vm, uint64_t ref);
/* An exception the runtime left uncaught on the CPU under the instruction in flight (a native,
 * a callee's failure the actor engine delivers) raised again through this VM's tries:
 * 1 taken by a handler, 0 none pending, -1 uncaught here too. */
int kqvm_vm_reraise_uncaught(kqvm_vm_t* vm);
uint64_t kqvm_vm_fnref_of(const kqvm_vm_t* vm, const kqvm_fn_t* fn);

/* The index + 1 of `class_id`'s vtable in vm->vtables, built on first use (cpu.c);
 * 0 on failure. An object's first word holds it. */
uint64_t kqvm_vm_vtable_index(kqvm_vm_t* vm, kqvm_type_id_t class_id);
/* The vtable word of the object at `addr` in this VM, derived from its header and written
 * when the object came from another heap with the word cleared (cpu.c). */
/* The address of the part of class `t` in the object at `addr` (model B), `addr` itself when it is no object
 * of this heap or not of a class from `t`: what `cast` gives, and an actor's `self` for a method of a later base. */
uint64_t kqvm_vm_self_view(kqvm_vm_t* vm, uint64_t addr, kqvm_type_id_t t);
uint64_t kqvm_vm_object_vtable_word(kqvm_vm_t* vm, uint64_t addr);

/* An actor call names its method by a rank in a type: `K[m]` with bit 63, and with bit 59 the
 * rank is in the type `K[m + 1]` names (an actor interface, or a class), translated in the
 * receiver's real class (rtti.md 8.3). The method id the message carries keeps that type:
 * bits 63 and 59, the type in bits 24..55, the rank in bits 0..23. Never written in a file. */
#define KQVM_METHOD_SLOT_BIT (1ULL << 63)
#define KQVM_METHOD_VIA_BIT (1ULL << 59)
#define KQVM_METHOD_VIA(type, rank) \
    (KQVM_METHOD_SLOT_BIT | KQVM_METHOD_VIA_BIT | ((uint64_t)(uint32_t)(type) << 24) | ((uint64_t)(rank) & 0xFFFFFFu))
#define KQVM_METHOD_VIA_TYPE(id) ((kqvm_type_id_t)(((id) >> 24) & 0xFFFFFFFFu))
#define KQVM_METHOD_VIA_RANK(id) ((uint32_t)((id) & 0xFFFFFFu))

/* The function rank `rank` of the type `named` runs on the object at `start`: the rank of its
 * own table when `named` is its class or on its chain of first bases, else the rank of the
 * class's secondary table for that base (an interface, a later base). NULL when `named` is
 * not a base of the object's class or the rank is past its table. */
const kqvm_fn_t* kqvm_vm_method_through(kqvm_vm_t* vm, uint64_t start, kqvm_type_id_t named, uint32_t rank);
/* The function the method id `method_id` (a vtable slot with bit 63, a rank in a named type with
 * bits 63 and 59, or a function reference) names in an object of class `class_id`, NULL if none:
 * found in `vm`'s own tables, built there on first use, with no object read. What a VM asks of
 * a class whose instance another thread owns -- the actor a message goes to: that actor's VM and
 * heap are its worker's alone, and its tables grow while it runs. */
const kqvm_fn_t* kqvm_vm_class_method(kqvm_vm_t* vm, kqvm_type_id_t class_id, uint64_t method_id);
/* The composite of type `t` whose bytes are at `src`, into the slots at `d` (its tag slot, then
 * its payload); a reply delivered as a register value (a composite by its address) into the
 * destination slot's payload (cpu.c). */
int kqvm_vm_composite_to_slots(const kqvm_vm_t* vm, kqvm_slot_t* d, kqvm_type_id_t t, const uint8_t* src);   /* 0: it does not fit (V1b) */
void kqvm_vm_reply_to_slot(kqvm_vm_t* vm, kqvm_slot_t* d);

/* Starts the actor's VM on `cpu` with no frame yet (a message brings the first). */
int kqvm_vm_init_actor(kqvm_vm_t* vm, kqvm_cpu_t* cpu, const kqvm_prog_t* prog);

/* One frame of an image in progress made again (serialize, `__image_spawn`): its function, the
 * word it is at, its base in slots from the bottom of the stack, and -- for every frame but the
 * last -- the slot of it the call it made returns into. The last frame is at its call wait. */
typedef struct kqvm_vm_resume_frame {
    const kqvm_fn_t* fn;
    uint32_t word;
    uint32_t base;
    uint32_t ret_slot;
} kqvm_vm_resume_frame_t;

/* The function named `symbol` (its compiled name), searched in the program and every module
 * loaded; NULL when there is none. */
const kqvm_fn_t* kqvm_vm_function_named(const kqvm_vm_t* vm, const char* symbol);
/* The frames of an image in progress laid on the idle VM of an actor, the oldest first under the
 * message's synthetic root, the slots already in vm->stack: the collector walks them from now as
 * it walks a parked actor's. NULL, or why they cannot be laid. */
const char* kqvm_vm_lay_frames(kqvm_vm_t* vm, const kqvm_vm_resume_frame_t* frames, uint32_t count);

/* The slot `k` of the first (entry) window: a test reads results there. */
kqvm_slot_t kqvm_vm_root_slot(const kqvm_vm_t* vm, unsigned k);

/* ---- instruction words ------------------------------------------------- */

#define KQVM_OP(w)   ((w) & 0xFFu)
#define KQVM_A(w)    (((w) >> 8) & 0xFFu)
#define KQVM_B(w)    (((w) >> 16) & 0xFFu)
#define KQVM_C(w)    (((w) >> 24) & 0xFFu)
#define KQVM_SC(w)   ((int32_t)(int8_t)KQVM_C(w))
#define KQVM_BX(w)   (((w) >> 16) & 0xFFFFu)
#define KQVM_SBX(w)  ((int32_t)KQVM_BX(w) - 32767)

#define KQVM_ABC(op, a, b, c)  ((uint32_t)(op) | ((uint32_t)(uint8_t)(a) << 8) | ((uint32_t)(uint8_t)(b) << 16) | ((uint32_t)(uint8_t)(c) << 24))
#define KQVM_ABX(op, a, bx)    ((uint32_t)(op) | ((uint32_t)(uint8_t)(a) << 8) | ((uint32_t)(uint16_t)(bx) << 16))
#define KQVM_ASBX(op, a, sbx)  KQVM_ABX(op, a, (int)(sbx) + 32767)
#define KQVM_AX(op, ax)        ((uint32_t)(op) | ((uint32_t)(ax) << 8))

#endif /* KQVM_VM_H */
