/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* The runtime's arrays, exceptions, syscalls, the uncaught-exception stack trace, and the vtables.
 * Part of the runtime (runtime.c and the rt_*.c beside it); what the parts share is in
 * runtime_internal.h. */
#include "kqvm/cpu.h"
#include "kqvm/names.h"
#include "kqvm/profile.h"

#include <math.h>
#include <stdarg.h>
#include <stdint.h> /* INT64_MIN, for kqvm_int_binop's own DIV/MOD guard */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "kqvm/actor.h"
#include "kqvm/compact.h"
#include "kqvm/debug.h"
#include "kqvm/dynlib.h"
#include "kqvm/native.h"
#include "kqvm/actor_glue.h"
#include "kqvm/opcode.h"
#include "kqvm/pal.h"
#include "runtime_internal.h"

/* ---- Array helpers ---------------------------------------------------
 * A dynamic array has the INDIRECT layout: its header holds a
 * pointer to a separately-allocated element buffer, so growth is a
 * fresh allocation + one pointer write, never touching the header's own
 * address. A fixed array has the INLINE layout (below).
 *
 * Header layout (24 bytes, offsets fixed by the VM's array
 * layout, not a literal C struct -- same
 * "control the bytes directly" approach as the value-slot codec):
 *   [0]  size:u32       live element count
 *   [4]  capacity:u32   allocated element slots
 *   [8]  type_id:u16    the array's own composite type id (RTTI key)
 *   [10] is_dynamic:u8
 *   [11] layout:u8      0 = INLINE, 1 = INDIRECT (see below)
 * INLINE (layout 0, 16-byte header): elements packed right after the
 * header in the SAME allocation -- every fixed array (`array<T,N>`,
 * N>0, always is_dynamic=0).
 * INDIRECT (layout 1, 24-byte header): elements reached through an
 * 8-byte offset at [16] -- every dynamic array, whatever its element
 * type. The first element buffer follows the header in the same
 * allocation (kqvm_array_create); growth allocates a separate buffer and
 * rewrites the pointer, so the header/handle itself never moves.
 * Natives that build arrays directly (map_natives.c, text_natives.c)
 * write this same header, and the collector's mark phase reads it too
 * (gc/trace.c), so a change to this layout is a change to every one of
 * them.
 */
/* KQVM_ARR_OFF_*, KQVM_ARR_*_HEADER_SIZE, and KQVM_ARR_LAYOUT_* now live in
 * rtti.h (shared with gc/trace.c's mark phase, which needs the same
 * layout knowledge with no kqvm_cpu_t available).
 */

/* kqvm_array_view_t itself is declared in cpu.h now (shared with src/native/
 * files) -- see that header's own doc comment.
 */

int kqvm_array_load(kqvm_cpu_t* cpu, uint64_t header, kqvm_array_view_t* view) {
    uint32_t type_id32;
    uint8_t layout;
    /* A null handle (an array field never allocated) or one outside this
     * memory: a fault, never a read through it -- every array opcode goes
     * through here and faults cleanly on a 0 return. */
    if (header == 0 || header > (uint64_t)cpu->mem->size ||
        (uint64_t)cpu->mem->size - header < KQVM_ARR_INLINE_HEADER_SIZE) {
        return 0;
    }
    const uint8_t* h = kqvm_obj_at(cpu->mem, header);   /* a shared array (frozen) lies below heap_base */
    memcpy(&view->size, h + KQVM_ARR_OFF_SIZE, sizeof(view->size));
    memcpy(&view->capacity, h + KQVM_ARR_OFF_CAPACITY, sizeof(view->capacity));
    memcpy(&type_id32, h + KQVM_ARR_OFF_TYPE_ID, sizeof(type_id32));
    layout = h[KQVM_ARR_OFF_LAYOUT];
    view->array_type = type_id32;
    view->is_indirect = (layout == KQVM_ARR_LAYOUT_INDIRECT);
    if (view->is_indirect) {
        memcpy(&view->elements_off, h + KQVM_ARR_OFF_ELEMENTS_PTR, sizeof(view->elements_off));
    } else {
        view->elements_off = header + KQVM_ARR_INLINE_HEADER_SIZE;
    }

    /* Resolved here too, not only in kqvm_array_create: a header can be
     * written by anything that allocates an array (natives, the loader's own
     * constant arrays), and one TYPEDEF id left unresolved makes the whole
     * view meaningless -- element_type 0, elem_size 0, and every opcode that
     * reads it fails far from the cause. */
    const kqvm_rtti_table_t* rtti = cpu->rtti;
    size_t fidx = (size_t)type_id32 - KQVM_USER_TYPE_ID_START;
    if (rtti != NULL && rtti->facts_valid && type_id32 >= KQVM_USER_TYPE_ID_START && fidx < KQVM_RTTI_FACTS(rtti) &&
        rtti->facts[fidx].array_ok) {
        /* the type, its element and the element size, computed at freeze (three RTTI
         * lookups at every array access otherwise: about 17 % of cmp_array under Linux) */
        const kqvm_type_facts_t* f = &rtti->facts[fidx];
        view->array_type = f->array_type;
        view->element_type = f->array_element_type;
        view->elem_size = f->array_elem_size;
    } else {
        view->array_type = kqvm_rtti_true_type_id(rtti, view->array_type);
        const kqvm_type_desc_t* desc = kqvm_rtti_get(rtti, view->array_type);
        if (desc == NULL) {
            return 0;
        }
        view->element_type = desc->element_type_id;
        view->elem_size = kqvm_rtti_array_element_size(rtti, view->element_type);
    }
    if (view->elem_size == 0 || view->size > view->capacity ||
        view->elements_off > (uint64_t)cpu->mem->size ||
        (uint64_t)view->capacity * view->elem_size > (uint64_t)cpu->mem->size - view->elements_off) {
        return 0;
    }
    return 1;
}

/* Unified array allocation: `size` is
 * the initial live element count, `capacity` the allocated slot count
 * (equal to `size` for a fixed/INLINE array); `is_dynamic` selects
 * INDIRECT layout vs. INLINE (every fixed array). Element size comes
 * from kqvm_rtti_array_element_size -- see kqvm_array_load's comment for
 * why that differs from kqvm_primitive_size for a value-composite
 * (STRUCT/TUPLE/VARIANT) element type.
 */
int kqvm_array_create(kqvm_cpu_t* cpu, kqvm_type_id_t array_type, uint32_t size,
                      uint32_t capacity, int is_dynamic, kqvm_val_t* out) {
    /* `typedef Bytes array<uint8, 0>` reaches here as the TYPEDEF's own id,
     * which has no element type and no fixed size of its own. Resolve it to
     * the array it names BEFORE sizing the block, and store the RESOLVED id
     * in the header so every later reader sees a real array type (the
     * element type and the fixed size live on the array, not on the
     * typedef). Without it, a typedef'd array declared
     * inside a generic function body called across modules faults at the
     * first operation on it (vmlang/99_typedef_array_generic_cross_module). */
    array_type = kqvm_rtti_true_type_id(cpu->rtti, array_type);
    const kqvm_type_desc_t* desc = kqvm_rtti_get(cpu->rtti, array_type);
    if (desc == NULL) {
        return 0;
    }
    size_t elem_size = kqvm_rtti_array_element_size(cpu->rtti, desc->element_type_id);
    if (elem_size == 0) {
        return 0;
    }

    int indirect = is_dynamic;
    uint32_t span = is_dynamic ? capacity : size;
    size_t header_size = indirect ? KQVM_ARR_INDIRECT_HEADER_SIZE : KQVM_ARR_INLINE_HEADER_SIZE;
    size_t elem_span = (span > 0) ? span : (indirect ? 1 : 0);
    size_t array_bytes = elem_size * elem_span + header_size;

    size_t header = kqvm_cpu_heap_alloc(cpu, array_type, array_bytes);
    if (header == 0) {
        return 0; /* heap exhausted: kqvm_cpu_heap_alloc returns 0, and `buf + 0` is the DATA/POOL section at the very front of the arena -- writing there corrupts constants that surface much later as an unrelated fault (see kqvm_array_grow's own comment, which documents this exact failure mode from a real workload) */
    }
    uint32_t type_id32 = (uint32_t)array_type;
    memcpy(cpu->mem->buf + header + KQVM_ARR_OFF_SIZE, &size, sizeof(size));
    memcpy(cpu->mem->buf + header + KQVM_ARR_OFF_CAPACITY, &capacity, sizeof(capacity));
    memcpy(cpu->mem->buf + header + KQVM_ARR_OFF_TYPE_ID, &type_id32, sizeof(type_id32));
    cpu->mem->buf[header + KQVM_ARR_OFF_IS_DYNAMIC] = is_dynamic ? 1 : 0;
    cpu->mem->buf[header + KQVM_ARR_OFF_LAYOUT] = indirect ? KQVM_ARR_LAYOUT_INDIRECT : KQVM_ARR_LAYOUT_INLINE;
    if (indirect) {
        /* Element storage starts INLINE right after this same header --
         * a single allocation, no separate unrooted block.
         */
        uint64_t elements_off = (uint64_t)(header + KQVM_ARR_INDIRECT_HEADER_SIZE);
        memcpy(cpu->mem->buf + header + KQVM_ARR_OFF_ELEMENTS_PTR, &elements_off, sizeof(elements_off));
    }

    *out = kqvm_val_address(array_type, (uint64_t)header);
    return 1;
}

/* Doubles capacity (floor 8) by allocating a fresh element buffer and
 * copying -- the old buffer is simply abandoned (no free/realloc here:
 * the collector reclaims it).
 *
 * Returns 0 (and leaves `view`/`header` untouched) when the heap is
 * genuinely exhausted -- kqvm_cpu_heap_alloc's own documented contract
 * (see test_cpu_heap_alloc_returns_zero_when_genuinely_exhausted) is to
 * return 0 rather than crash, so this call site checks the result:
 * trusting it would feed a failed allocation (address 0) straight
 * into `cpu->mem->buf + 0` as a memcpy destination, silently smashing
 * the DATA/POOL section at the very front of the buffer instead of
 * failing cleanly. The damage would surface only much later, as an
 * unrelated-looking fault on the corrupted pool bytes (a STR_GET on a
 * pool string, say), far from its cause.
 */
int kqvm_array_grow(kqvm_cpu_t* cpu, uint64_t header, kqvm_array_view_t* view) {
    if (!view->is_indirect) {
        /* A fixed array's elements are inline, in the header's own block:
         * there is no element pointer to repoint. Pushing past its size is
         * refused (the caller faults), as by kqvm_array_ensure_capacity. */
        return 0;
    }
    /* Doubled, as a rule. A heap too full for the doubled block, even after a
     * full collection and a compaction, may still hold one a quarter larger
     * than the array: the program goes on rather than stopping on what the
     * next size of block happens to be -- which would hang on a few bytes of a
     * path (a program with 978 KB live in a 1 MiB heap ran out of heap for some
     * lengths of its own path). Not
     * one element at a time: every push would then pay two failed collections
     * and a compaction. The exhaustion the first attempt signalled is
     * withdrawn when the second fits. */
    uint32_t cap = view->capacity;
    uint32_t tries[2];
    tries[0] = (cap == 0) ? 8u : cap * 2u;
    tries[1] = cap + ((cap / 4u > 8u) ? cap / 4u : 8u);
    uint32_t new_cap = 0;
    size_t new_elements = 0;
    int had_exhausted = cpu->heap_exhausted;
    int had_yield = cpu->has_pending_yield;
    uint8_t had_fault_opcode = cpu->fault_opcode;
    /* The elements in a block of their own at the top of the heap (appends, nothing allocated
     * between them): grown in place, no copy, no smaller block left behind (otherwise an
     * array compare program touches 128 MB for a 64 MB array). The element pointer is re-read
     * from the header: a native that pushes while it allocates may hold a view a compaction
     * moved since. */
    uint64_t own;
    memcpy(&own, cpu->mem->buf + header + KQVM_ARR_OFF_ELEMENTS_PTR, sizeof(own));
    kqvm_type_id_t own_type;
    if (cap > 0 && own != header + KQVM_ARR_INDIRECT_HEADER_SIZE && kqvm_heap_object_type_at(cpu->mem, own, &own_type) &&
        kqvm_heap_try_extend(cpu->mem, (size_t)own, view->elem_size * (size_t)tries[0])) {
        view->elements_off = own;
        view->capacity = tries[0];
        memcpy(cpu->mem->buf + header + KQVM_ARR_OFF_CAPACITY, &view->capacity, sizeof(view->capacity));
        return 1;
    }
    for (int t = 0; t < 2 && new_elements == 0; t++) {
        if (tries[t] <= cap || (t > 0 && tries[t] >= tries[t - 1])) {
            continue;
        }
        new_cap = tries[t];
        new_elements = kqvm_cpu_heap_alloc(cpu, view->element_type, view->elem_size * new_cap);
        if (new_elements != 0 && t > 0) {
            /* What the failed attempts signalled (kqvm_cpu_signal_heap_exhausted),
             * withdrawn: the flags as they were before them. */
            cpu->heap_exhausted = (uint8_t)had_exhausted;
            cpu->has_pending_yield = had_yield;
            cpu->fault_opcode = had_fault_opcode;
        }
    }
    if (new_elements == 0) {
        return 0;
    }
    if (view->is_indirect) {
        /* Re-read: the allocation may have compacted the heap, and the old
         * element buffer, reachable only through the header, may have
         * moved (the header itself is pinned: every caller holds it in a
         * register). An inline array's elements are the header's own. */
        memcpy(&view->elements_off, cpu->mem->buf + header + KQVM_ARR_OFF_ELEMENTS_PTR, sizeof(view->elements_off));
    }
    if (view->size > 0) {
        memcpy(cpu->mem->buf + new_elements, kqvm_obj_at(cpu->mem, view->elements_off), view->elem_size * view->size);
    }
    view->elements_off = (uint64_t)new_elements;
    view->capacity = new_cap;
    memcpy(cpu->mem->buf + header + KQVM_ARR_OFF_ELEMENTS_PTR, &view->elements_off, sizeof(view->elements_off));
    memcpy(cpu->mem->buf + header + KQVM_ARR_OFF_CAPACITY, &view->capacity, sizeof(view->capacity));
    /* the header now points at a young buffer, its elements copied there: an older header is
     * remembered (M7 -- the write the collector once missed, `kqdis`) */
    kqvm_gc_remember(cpu->mem, header);
    return 1;
}

int kqvm_array_reserve(kqvm_cpu_t* cpu, uint64_t header, kqvm_array_view_t* view, uint32_t want) {
    if (!view->is_indirect) {
        return 0;                       /* a fixed array's elements are its header's own */
    }
    if (view->capacity >= want) {
        return 1;
    }
    /* the elements in a block of their own at the top of the heap: grown in place, as
     * kqvm_array_grow does -- no copy, and no second block (a body appended to in a heap that
     * holds it once, not twice) */
    uint64_t own;
    memcpy(&own, cpu->mem->buf + header + KQVM_ARR_OFF_ELEMENTS_PTR, sizeof(own));
    kqvm_type_id_t own_type;
    if (view->capacity > 0 && own != header + KQVM_ARR_INDIRECT_HEADER_SIZE && kqvm_heap_object_type_at(cpu->mem, own, &own_type) &&
        kqvm_heap_try_extend(cpu->mem, (size_t)own, view->elem_size * (size_t)want)) {
        view->elements_off = own;
        view->capacity = want;
        memcpy(cpu->mem->buf + header + KQVM_ARR_OFF_CAPACITY, &view->capacity, sizeof(view->capacity));
        return 1;
    }
    /* one block of `want` elements, the elements copied there once: not the doublings of a
     * push at a time (kqvm_array_grow), whose blocks the collector would reclaim one by one */
    size_t new_elements = kqvm_cpu_heap_alloc(cpu, view->element_type, view->elem_size * (size_t)want);
    if (new_elements == 0) {
        return 0;
    }
    /* re-read: the allocation may have compacted the heap and moved the old element block */
    memcpy(&view->elements_off, cpu->mem->buf + header + KQVM_ARR_OFF_ELEMENTS_PTR, sizeof(view->elements_off));
    if (view->size > 0) {
        memcpy(cpu->mem->buf + new_elements, kqvm_obj_at(cpu->mem, view->elements_off), view->elem_size * view->size);
    }
    view->elements_off = (uint64_t)new_elements;
    view->capacity = want;
    memcpy(cpu->mem->buf + header + KQVM_ARR_OFF_ELEMENTS_PTR, &view->elements_off, sizeof(view->elements_off));
    memcpy(cpu->mem->buf + header + KQVM_ARR_OFF_CAPACITY, &view->capacity, sizeof(view->capacity));
    kqvm_gc_remember(cpu->mem, header);  /* an older header pointing at a young block, as kqvm_array_grow */
    return 1;
}

int kqvm_native_new_byte_array(kqvm_cpu_t* cpu, const uint8_t* data, size_t len, kqvm_val_t* out) {
    kqvm_type_id_t byte_array_type;
    if (len > UINT32_MAX || !kqvm_find_dynamic_array_type(cpu->rtti, KQVM_TYPE_UINT8, &byte_array_type)) {
        return 0;
    }
    cpu->alloc_may_compact++;
    int created = kqvm_array_create(cpu, byte_array_type, (uint32_t)len, (uint32_t)len, 1, out);
    cpu->alloc_may_compact--;
    if (!created) {
        return 0;
    }
    if (len > 0) {
        kqvm_array_view_t view;
        kqvm_array_load(cpu, out->as.u64, &view);
        memcpy(kqvm_mem_ptr(cpu->mem, view.elements_off), data, len);
    }
    return 1;
}

/* ---- Exceptions ------------------------------------------------------------
 * The frame-register VM raises and catches (cpu.c); what lives here is the
 * hand-over of an exception raised in C, and the stack-trace array both the VM
 * and `lang.rtti.stack_trace()` build.
 */


/* Materialises `count` captured frames as a `stack_trace` array (an
 * `array<stack_trace_entry, 0>`), the shape both `lang.rtti.stack_trace()`
 * and an exception's own `stack_trace` field hold.
 *
 * The array is zeroed and published to a stack root BEFORE the per-frame name
 * strings are allocated -- the GC never scans the C stack, so an array held
 * only in a C local would be collected by the allocation for frame N, taking
 * the N-1 already written with it.
 */
int kqvm_cpu_build_stack_trace_array(kqvm_cpu_t* cpu, const kqvm_call_frame_t* frames,
                                     uint32_t count, kqvm_type_id_t array_type_id,
                                     kqvm_val_t* out) {
    if (!kqvm_array_create(cpu, array_type_id, count, count, 1, out)) {
        return 0;
    }
    kqvm_array_view_t view;
    kqvm_array_load(cpu, out->as.u64, &view);
    if (count > 0) {
        memset(kqvm_mem_ptr(cpu->mem, view.elements_off), 0, (size_t)count * view.elem_size);
    }
    /* Rooted on the operand stack for the duration of the fill. */
    size_t sp = (size_t)cpu->r[KQVM_REG_SP].as.u64;
    size_t rooted = kqvm_stack_push(cpu->mem, sp, *out);
    cpu->r[KQVM_REG_SP].as.u64 = (uint64_t)rooted;

    for (uint32_t i = 0; i < count; i++) {
        uint64_t str_addr = kqvm_cpu_alloc_string_result(cpu, frames[i].fn_name,
                                                         strlen(frames[i].fn_name));
        kqvm_array_load(cpu, out->as.u64, &view);
        uint64_t entry = view.elements_off + (uint64_t)i * view.elem_size;
        kqvm_val_encode(kqvm_val_i64(KQVM_TYPE_UINT64, (int64_t)frames[i].fn_offset),
                       kqvm_mem_ptr(cpu->mem, entry));
        kqvm_val_encode(kqvm_val_i64(KQVM_TYPE_UINT64, (int64_t)frames[i].call_offset),
                       kqvm_mem_ptr(cpu->mem, entry + 8));
        kqvm_val_encode(kqvm_val_i64(KQVM_TYPE_UINT64, (int64_t)frames[i].fp),
                       kqvm_mem_ptr(cpu->mem, entry + 16));
        kqvm_val_encode(kqvm_val_address(KQVM_TYPE_STRING, str_addr),
                       kqvm_mem_ptr(cpu->mem, entry + 24));
    }
    cpu->r[KQVM_REG_SP].as.u64 = (uint64_t)sp;
    return 1;
}

static kqvm_type_id_t kqvm_exception_object_type_id(kqvm_cpu_t* cpu, uint64_t obj_addr) {
    kqvm_obj_header_t* header = kqvm_heap_header(cpu->mem, (size_t)obj_addr);
    return (kqvm_type_id_t)header->type_id;
}

/* An exception raised outside the bytecode -- a native's, an actor callee's
 * failure: chained to the exception in flight (`throw` from inside a catch
 * records it as the cause, so the original failure is not lost; only when still
 * null, so an explicit `throw X from y` stays), then handed to the
 * frame-register VM, which raises it through its own tries and records its
 * stack trace (kqvm_vm_reraise_uncaught). Always 0: the caller faults the CPU
 * with the exception as uncaught, which is what hands it over. */
int kqvm_raise_or_propagate(kqvm_cpu_t* cpu, uint64_t exc_obj_addr) {
    kqvm_type_id_t exc_type = exc_obj_addr != 0 ? kqvm_exception_object_type_id(cpu, exc_obj_addr) : 0;
    const kqvm_type_desc_t* desc = exc_type != 0 ? kqvm_rtti_get_true(cpu->rtti, exc_type) : NULL;
    int64_t cause_off = -1;
    if (desc != NULL && desc->kind == KQVM_TDK_CLASS &&
        kqvm_rtti_field_offset_by_name(cpu->rtti, exc_type, "cause", &cause_off) && cause_off >= 0) {
        uint64_t existing = 0;
        memcpy(&existing, kqvm_mem_ptr(cpu->mem, exc_obj_addr + (uint64_t)cause_off), sizeof(existing));
        uint64_t in_flight = cpu->r[KQVM_REG_EXC].as.u64;
        if (existing == 0 && in_flight != 0 && in_flight != exc_obj_addr) {
            memcpy(kqvm_mem_ptr(cpu->mem, exc_obj_addr + (uint64_t)cause_off), &in_flight, sizeof(in_flight));
        }
    }
    cpu->last_uncaught_exc_addr = exc_obj_addr;
    return 0;
}

/* ---- Syscalls --------------------------------------------------------
 * 0xFF (debug register/stack dump) and 0xFE (exception stack-trace dump)
 * are pure side effects: they only ever PRINT, never write a
 * register or touch memory, so a program's subsequent state and exit
 * code are identical whether or not the dump text itself is reproduced.
 * This VM no-ops 0xFF; 0xFE prints the uncaught-exception report (below).
 *
 * 0x10 (GC control) is the raw, register-level interface this VM's own
 * hand-written .kqa test programs (13_gc.kqa) drive the collector
 * through directly -- see kqvm_exec_syscall_gc below. Distinct from, and
 * simpler than, the `lang.gc` module a compiled Koloq program calls
 * through its natives (src/native/gc_natives.c, CALN-based).
 *
 * 0x200-0x23F (actor admin/introspection, vm/dev 16.8) are handled by
 * kqvm_exec_syscall_admin -- implemented much further down in this same
 * file (it needs kqvm_actor_dispatch_scheduler and friends, defined
 * later), forward-declared here so this dispatcher can reach it.
 */

static int kqvm_exec_syscall_gc(kqvm_cpu_t* cpu, uint64_t arg1, uint64_t arg2) {
    size_t collected;
    switch (arg1) {
        case 0: /* gc_collect (full) */
            collected = kqvm_gc_collect_all(cpu);
            break;
        case 1: /* gc_collect young */
            collected = kqvm_gc_collect_young(cpu);
            break;
        case 2: /* gc_collect mature */
            collected = kqvm_gc_collect_mature(cpu);
            break;
        case 3: /* gc_collect old */
            collected = kqvm_gc_collect_old(cpu);
            break;
        case 10: { /* gc_compact: answers the number of objects moved */
            size_t moved_objects = 0;
            kqvm_gc_compact(cpu, &moved_objects, NULL);
            collected = moved_objects;
            break;
        }
        case 20: /* gc_stats -- prints (see the dump syscalls' own comment on unformatted output) */
            return 1;
        default:
            return 0;
    }
    if (arg2 < KQVM_REG_COUNT) {
        cpu->r[(uint8_t)arg2] = kqvm_val_i64(KQVM_TYPE_INT32, (int64_t)collected);
    }
    return 1;
}

/* ---- Uncaught-exception stack trace (syscall 0xFE) ---------------------
 * The compiler wraps every program's `main` in a top-level catch that prints
 * "Koloq VM: Uncaught exception" and then issues this syscall
 * (the compiler's uncaught handler). What it prints is therefore part of a
 * program's observable output, not a debugging aid.
 *
 * Reads the trace the THROW captured on the exception object itself -- by now
 * the frames are long gone -- and resolves each one through the DEBUG
 * section, reading the offending source line off disk so the trace can quote
 * it.
 */

/* One source line, trimmed of leading and trailing whitespace. 0 if the file
 * cannot be read or has fewer lines -- the source is not guaranteed to still
 * be there, and a trace must degrade rather than fail. */
static int kqvm_read_source_line(const char* path, uint32_t line, char* out, size_t out_cap) {
    if (path == NULL || line == 0 || out_cap == 0) {
        return 0;
    }
    FILE* f = pal_fopen(path, "r"); /* UTF-8 path, on Windows too */
    if (f == NULL) {
        return 0;
    }
    char buf[1024];
    uint32_t n = 0;
    int found = 0;
    while (fgets(buf, sizeof(buf), f) != NULL) {
        if (++n == line) {
            found = 1;
            break;
        }
    }
    fclose(f);
    if (!found) {
        return 0;
    }
    char* start = buf;
    while (*start == ' ' || *start == '\t') {
        start++;
    }
    size_t len = strlen(start);
    while (len > 0 && (start[len - 1] == '\n' || start[len - 1] == '\r' ||
                       start[len - 1] == ' ' || start[len - 1] == '\t')) {
        len--;
    }
    if (len >= out_cap) {
        len = out_cap - 1;
    }
    memcpy(out, start, len);
    out[len] = '\0';
    return len > 0;
}

static const char* kqvm_path_basename(const char* path) {
    const char* slash = (path != NULL) ? strrchr(path, '/') : NULL;
    return (slash != NULL) ? slash + 1 : path;
}

/* A line of the uncaught-exception report (syscall 0xFE), on the standard error: the program's
 * output is the program's (a test comparing stdout, a pipe, an assistant reading stderr for
 * why a run failed); the compiler's first line, "Koloq VM: Uncaught exception", is an
 * io_eprintln too. */
static void kqvm_print_line(const char* text) {
    pal_write_stderr((const uint8_t*)text, strlen(text));
    pal_write_stderr((const uint8_t*)"\n", 1);
}

/* root's standard exceptions carry their #extern key in the RTTI; the name
 * a program writes in its `catch` is this one (exception.kq, actor.kq). */
static const char* kqvm_exception_display_name(const char* rtti_name) {
    static const char* const names[][2] = {
        {"koloq_exception", "Exception"},
        {"koloq_index_out_of_bounds_exception", "OutOfBoundException"},
        {"koloq_division_by_zero_exception", "DivisionByZeroException"},
        {"koloq_null_pointer_exception", "NullPointerException"},
        {"koloq_key_not_found_exception", "KeyNotFoundException"},
        {"koloq_type_cast_exception", "TypeCastException"},
        {"koloq_moved_value_exception", "MovedValueException"},
        {"koloq_actor_exception", "ActorException"},
        {"koloq_mailbox_full_exception", "MailboxFullException"},
        {"koloq_actor_stopped_exception", "ActorStoppedException"},
        {"koloq_actor_timeout_exception", "ActorTimeoutException"},
        {"koloq_actor_deadlock_exception", "ActorDeadlockException"},
        {"koloq_actor_cancelled_exception", "CancelledException"},
        {"koloq_actor_arrival_refused_exception", "ArrivalRefusedException"},
    };
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        if (strcmp(rtti_name, names[i][0]) == 0) {
            return names[i][1];
        }
    }
    return rtti_name;
}

/* The exception's type, as a program names it, and its message (`*len` 0
 * when it has none). */
static const char* kqvm_exception_name_and_message(kqvm_cpu_t* cpu, uint64_t exc_addr, const uint8_t** message,
                                                  uint32_t* len) {
    kqvm_type_id_t exc_type = kqvm_exception_object_type_id(cpu, exc_addr);
    const kqvm_type_desc_t* desc = kqvm_rtti_get_true(cpu->rtti, exc_type);
    const char* rtti_name = (desc != NULL) ? kqvm_rtti_string(cpu->rtti, desc->name_idx) : NULL;
    *message = NULL;
    *len = 0;
    int64_t message_off = -1;
    if (kqvm_rtti_field_offset_by_name(cpu->rtti, exc_type, "message", &message_off)) {
        uint64_t str = 0;
        memcpy(&str, kqvm_mem_ptr(cpu->mem, exc_addr + (uint64_t)message_off), sizeof(str));
        *message = (str != 0) ? kqvm_string_bytes(cpu->mem, str, len) : NULL;
        if (*message == NULL) {
            *len = 0;
        }
    }
    /* root's standard exceptions by their name in a `catch`; another by the name its source writes */
    const char* shown = kqvm_exception_display_name(rtti_name != NULL ? rtti_name : "Exception");
    const char* written = kqvm_rtti_written_name(cpu->rtti, desc);
    return shown == rtti_name && written != NULL ? written : shown;
}

/* `<Type>: <message>`, or `<Type>` when the message is empty, into `out`
 * (truncated to `cap`); its length. What `onRestart` receives after a crash
 * as its reason, and the line the trace starts with. */
size_t kqvm_exception_headline(kqvm_cpu_t* cpu, uint64_t exc_addr, char* out, size_t cap) {
    const uint8_t* message;
    uint32_t len;
    const char* name = kqvm_exception_name_and_message(cpu, exc_addr, &message, &len);
    int n = (len > 0) ? snprintf(out, cap, "%s: %.*s", name, (int)len, (const char*)message)
                      : snprintf(out, cap, "%s", name);
    return (n < 0) ? 0 : ((size_t)n < cap ? (size_t)n : cap - 1);
}

/* The headline, before the exception's trace, so the report names the
 * exception's message; written in full, however long the message, on the
 * standard error with the rest of the report. */
static void kqvm_print_exception_headline(kqvm_cpu_t* cpu, uint64_t exc_addr) {
    const uint8_t* message;
    uint32_t len;
    const char* name = kqvm_exception_name_and_message(cpu, exc_addr, &message, &len);
    pal_write_stderr((const uint8_t*)name, strlen(name));
    if (len > 0) {
        pal_write_stderr((const uint8_t*)": ", 2);
        pal_write_stderr(message, len);
    }
    pal_write_stderr((const uint8_t*)"\n", 1);
}

/* Prints one exception's headline, then its `Stack Trace (...)` block. */
static void kqvm_dump_one_trace(kqvm_cpu_t* cpu, uint64_t exc_addr, uint32_t max_frames) {
    kqvm_print_exception_headline(cpu, exc_addr);
    kqvm_type_id_t exc_type = kqvm_exception_object_type_id(cpu, exc_addr);
    int64_t trace_off = -1;
    if (!kqvm_rtti_field_offset_by_name(cpu->rtti, exc_type, "stack_trace", &trace_off)) {
        return;
    }
    uint64_t array_addr = 0;
    memcpy(&array_addr, kqvm_mem_ptr(cpu->mem, exc_addr + (uint64_t)trace_off),
           sizeof(array_addr));
    kqvm_array_view_t view;
    if (array_addr == 0 || !kqvm_array_load(cpu, array_addr, &view) || view.size == 0) {
        kqvm_print_line("Stack trace is empty (null array)");
        return;
    }
    uint32_t shown = (max_frames > 0 && max_frames < view.size) ? max_frames : view.size;

    char header[96];
    snprintf(header, sizeof(header), "Stack Trace (%u of %u frames):", shown, view.size);
    kqvm_print_line(header);

    for (uint32_t i = 0; i < shown; i++) {
        uint64_t entry = view.elements_off + (uint64_t)i * view.elem_size;
        kqvm_val_t call_offset = kqvm_val_decode(KQVM_TYPE_UINT64, kqvm_mem_ptr(cpu->mem, entry + 8));
        kqvm_val_t name_ref = kqvm_val_decode(KQVM_TYPE_STRING, kqvm_mem_ptr(cpu->mem, entry + 24));

        uint32_t name_len = 0;
        const uint8_t* name_bytes =
            (name_ref.as.u64 != 0) ? kqvm_string_bytes(cpu->mem, name_ref.as.u64, &name_len) : NULL;
        char name[256];
        size_t copy = (name_bytes != NULL && name_len < sizeof(name)) ? name_len : 0;
        if (copy > 0) {
            memcpy(name, name_bytes, copy);
        }
        name[copy] = '\0';

        /* The outermost frame is the VM's own entry stub: no RTTI function
         * covers it, so the capture named it "unknown" and it has no Koloq
         * source location of its own. */
        if (copy == 0 || strcmp(name, "unknown") == 0 || strcmp(name, "<unknown>") == 0) {
            kqvm_print_line("Koloq VM boot");
            continue;
        }
        kqvm_print_line(name);

        const char* path = NULL;
        uint32_t line = 0, column = 0;
        const kqvm_debug_t* debug = cpu->debug;
        if (KQVM_CODE_IS_LIB(call_offset.as.u64)) {
            /* A library frame: its own debug info, if it is still loaded. */
            kqvm_dynlib_t* lib = NULL;
            if (cpu->dynlibs != NULL) {
                kqvm_dynlib_lock(cpu->dynlibs);
                lib = kqvm_dynlib_by_id(cpu->dynlibs, KQVM_CODE_LIB_ID(call_offset.as.u64));
                kqvm_dynlib_unlock(cpu->dynlibs);
            }
            debug = lib != NULL ? &lib->debug : NULL;
        }
        if (debug != NULL &&
            kqvm_debug_lookup(debug, KQVM_CODE_LIB_OFF(call_offset.as.u64), &path, &line, &column)) {
            char source[512];
            char text[1024];
            if (kqvm_read_source_line(path, line, source, sizeof(source))) {
                if (column > 0) {
                    snprintf(text, sizeof(text), "    %s:%u:%u > %s", kqvm_path_basename(path),
                             line, column, source);
                } else {
                    snprintf(text, sizeof(text), "    %s:%u > %s", kqvm_path_basename(path), line,
                             source);
                }
            } else if (column > 0) {
                snprintf(text, sizeof(text), "    %s:%u:%u", kqvm_path_basename(path), line, column);
            } else {
                snprintf(text, sizeof(text), "    %s:%u", kqvm_path_basename(path), line);
            }
            kqvm_print_line(text);
        }
    }
}

static void kqvm_dump_stack_trace(kqvm_cpu_t* cpu, uint32_t max_frames) {
    uint64_t exc_addr = cpu->r[KQVM_REG_EXC].as.u64;
    if (exc_addr == 0) {
        return;
    }
    kqvm_dump_one_trace(cpu, exc_addr, max_frames);

    /* Then the chain, each under its own "Caused by:" heading. Bounded, so a
     * cycle built by hand cannot spin here. */
    for (int depth = 0; depth < 16; depth++) {
        kqvm_type_id_t exc_type = kqvm_exception_object_type_id(cpu, exc_addr);
        int64_t cause_off = -1;
        if (!kqvm_rtti_field_offset_by_name(cpu->rtti, exc_type, "cause", &cause_off)) {
            return;
        }
        uint64_t cause = 0;
        memcpy(&cause, kqvm_mem_ptr(cpu->mem, exc_addr + (uint64_t)cause_off), sizeof(cause));
        if (cause == 0 || cause == exc_addr) {
            return;
        }
        kqvm_print_line("Caused by:");
        kqvm_dump_one_trace(cpu, cause, max_frames);
        exc_addr = cause;
    }
}

int kqvm_cpu_syscall(kqvm_cpu_t* cpu, uint64_t function, uint64_t arg1, uint64_t arg2);

int kqvm_exec_syscall(kqvm_cpu_t* cpu, uint64_t function, uint64_t arg1, uint64_t arg2) {
    switch (function) {
        case 0xFF:
            /* Register/stack dump: still a no-op here. Unlike 0xFE below it
             * is not part of any program's own output -- nothing the
             * compiler emits calls it. */
            return 1;
        case 0xFE:
            kqvm_dump_stack_trace(cpu, (uint32_t)arg1);
            return 1;
        case 0x10:
            return kqvm_exec_syscall_gc(cpu, arg1, arg2);
        default:
            if (function >= 0x200 && function <= 0x23F) {
                return kqvm_exec_syscall_admin(cpu, function, arg1, arg2);
            }
            return 0;
    }
}

int kqvm_cpu_syscall(kqvm_cpu_t* cpu, uint64_t function, uint64_t arg1, uint64_t arg2) {
    return kqvm_exec_syscall(cpu, function, arg1, arg2);
}

/* ---- Vtable construction --------------------------------------------------
 * Lazily builds (or returns the already-cached) vtable for `class_id`:
 * one 8-byte slot per virtual-method name it exposes
 * (kqvm_rtti_virtual_method_slots, in the slot order the compiler assumes),
 * each holding the resolved implementation's text-relative start offset.
 * The vtable is cached per CPU (a linear array behind a small index), so
 * a class's vtable is built once and shared by all its instances.
 *
 * At least one slot is reserved even for zero virtual methods: an
 * empty vtable would otherwise request a 0-byte allocation, whose
 * address need not be distinct from the next unrelated allocation's.
 *
 * An unresolved slot (no matching "ImplClass@methodName" function --
 * shouldn't happen for a well-formed program) is explicitly written as
 * 0, a defensive fallback rather than a failed build. A class with
 * zero virtual methods reserves one slot but the loop body never runs
 * for it, so that lone slot stays at whatever kqvm_heap_alloc handed
 * back -- always zero, since every allocation starts zeroed (a reused
 * free-list block included), so no explicit write is needed for that
 * specific case.
 */
/* The code address a vtable of `class_id` holds for the virtual method named
 * `method_name_idx` (one of kqvm_rtti_virtual_method_slots), or 0: what
 * kqvm_cpu_get_or_build_vtable writes, from the RTTI alone -- also how a call
 * to a stopped actor, whose heap and vtable are gone, still finds its
 * method's arguments (kqvm_actor_resolve_method_target). */
uint64_t kqvm_cpu_virtual_slot_target(const kqvm_rtti_table_t* rtti, struct kqvm_dynlib_registry* dynlibs,
                                            kqvm_type_id_t class_id, uint32_t method_name_idx) {
    kqvm_type_id_t impl_class;
    uint64_t target = 0;
    if (kqvm_rtti_resolve_virtual_impl(rtti, class_id, method_name_idx, &impl_class)) {
        const kqvm_type_desc_t* impl_desc = kqvm_rtti_get(rtti, impl_class);
        const char* class_name = (impl_desc != NULL) ? kqvm_rtti_string(rtti, impl_desc->name_idx) : NULL;
        const char* method_name = kqvm_rtti_string(rtti, method_name_idx);
        if (class_name != NULL && method_name != NULL) {
            char symbol[256];
            snprintf(symbol, sizeof(symbol), "%s@%s", class_name, method_name);
            const kqvm_function_desc_t* fn = kqvm_rtti_find_function_by_name(rtti, symbol);
            if (fn != NULL) {
                target = fn->start_offset;
            } else if (dynlibs != NULL) {
                /* A method of a class a `.kqd` defines: its code is in
                 * the library, reached by a tagged code address. */
                kqvm_dynlib_lock(dynlibs);
                target = kqvm_dynlib_function_by_name(dynlibs, symbol);
                kqvm_dynlib_unlock(dynlibs);
            }
        }
    }
    return target;
}

uint64_t kqvm_cpu_get_or_build_vtable(kqvm_cpu_t* cpu, kqvm_type_id_t class_id) {
    if (cpu->dynlibs != NULL && cpu->vtable_generation != cpu->dynlibs->unload_generation) {
        /* A library was unloaded since this cache was filled: a vtable of one
         * of its classes holds its (now dead) code addresses, and a reload of
         * the same file reuses the same class ids (dynlib_load.c, typesets).
         * Rebuilding everything is cheap next to an unload. The old vtables
         * stay alive through the objects that point at them. */
        cpu->vtable_cache_count = 0;
        memset(cpu->vtable_index_class, 0, sizeof(cpu->vtable_index_class));
        cpu->vtable_generation = cpu->dynlibs->unload_generation;
    }
    size_t slot = (size_t)class_id & (KQVM_VTABLE_INDEX_SIZE - 1u);
    if (cpu->vtable_index_class[slot] == class_id) {
        return cpu->vtable_index_addr[slot];
    }
    for (size_t i = 0; i < cpu->vtable_cache_count; i++) {
        if (cpu->vtable_cache_class[i] == class_id) {
            /* Colliding entries take turns in the index; the scan below is
             * what keeps that correct, so the last one asked for wins. */
            cpu->vtable_index_class[slot] = class_id;
            cpu->vtable_index_addr[slot] = cpu->vtable_cache_addr[i];
            return cpu->vtable_cache_addr[i];
        }
    }

    uint32_t slot_count = 0;
    uint32_t* slots = kqvm_rtti_virtual_method_slots(cpu->rtti, class_id, &slot_count);
    size_t vtable_bytes = (slot_count > 0) ? (size_t)slot_count * 8 : 8;
    size_t vtable_addr = kqvm_cpu_heap_alloc(cpu, KQVM_TYPE_ADDRESS, vtable_bytes);
    if (vtable_addr == 0) {
        /* Heap exhausted, the program stops: nothing written at `buf + 0`,
         * and nothing cached (a cached 0 would outlive a later retry). */
        if (slots != NULL) {
            pal_free(slots);
        }
        return 0;
    }

    for (uint32_t i = 0; i < slot_count; i++) {
        uint64_t target = kqvm_cpu_virtual_slot_target(cpu->rtti, cpu->dynlibs, class_id, slots[i]);
        kqvm_val_encode(kqvm_val_i64(KQVM_TYPE_UINT64, (int64_t)target),
                        cpu->mem->buf + vtable_addr + (size_t)i * 8);
    }
    if (slots != NULL) {
        pal_free(slots);
    }

    /* Always cached, so always a GC root on return: callers allocate the
     * instance right after, and an uncached vtable would be collectable
     * there. A full cache evicts an entry; the evicted vtable lives on
     * through its instances, and its index entry goes with it (the index
     * is not a root). */
    size_t entry = cpu->vtable_cache_count;
    if (entry < KQVM_MAX_VTABLE_CACHE) {
        cpu->vtable_cache_count++;
    } else {
        entry = (size_t)class_id % KQVM_MAX_VTABLE_CACHE;
        kqvm_type_id_t evicted = cpu->vtable_cache_class[entry];
        size_t evicted_slot = (size_t)evicted & (KQVM_VTABLE_INDEX_SIZE - 1u);
        if (cpu->vtable_index_class[evicted_slot] == evicted) {
            cpu->vtable_index_class[evicted_slot] = 0;
        }
    }
    cpu->vtable_cache_class[entry] = class_id;
    cpu->vtable_cache_addr[entry] = (uint64_t)vtable_addr;
    cpu->vtable_index_class[slot] = class_id;
    cpu->vtable_index_addr[slot] = (uint64_t)vtable_addr;
    return (uint64_t)vtable_addr;
}

/* Model B (rtti.h, kqvm_rtti_place_parent): the hidden words of a fresh instance
 * of `class_id` at `addr` in `mem` -- none for a class without a later class
 * parent anywhere in its ancestry, the common case (one range read when the
 * table is frozen). Every site that installs an instance's vtable word calls it. */
void kqvm_cpu_write_hidden_words(const kqvm_rtti_table_t* rtti, kqvm_mem_t* mem, uint64_t addr, kqvm_type_id_t class_id) {
    uint32_t offs[32];
    size_t n = kqvm_rtti_hidden_words(rtti, class_id, offs, 32);
    if (n > 32) {
        n = 32;
    }
    for (size_t i = 0; i < n; i++) {
        uint64_t w = KQVM_HIDDEN_WORD(offs[i]);
        memcpy(mem->buf + addr + offs[i], &w, sizeof w);
    }
}

uint64_t kqvm_cpu_new_class_instance(kqvm_cpu_t* cpu, kqvm_type_id_t class_id) {
    uint32_t size = kqvm_rtti_class_size(cpu->rtti, class_id);
    if (size == 0) {
        return 0;
    }
    /* The vtable BEFORE the instance. Building a vtable allocates, and that
     * allocation may collect: an instance allocated first would then be held
     * by nothing but this C local, freed, and handed back to the caller as a
     * dangling address (a free block that the next allocation of its size
     * class reuses under a live object). The vtable itself is safe across the
     * instance's allocation because it is in the cache, a GC root
     * (kqvm_gc_scan_vtable_cache), when get_or_build returns.
     * Seen as a corrupted free list after ~700 load/unload rounds of a
     * library (test 186): every unload flushes the cache, so vtables are
     * rebuilt, and collections land inside those builds, over and over. */
    /* Under the frame-register VM the first word stays 0: that VM gives an object its own vtable
     * word from the object's type when a method is first called on it (kqvm_vm_object_vtable_word);
     * a vtable address of the CPU's cache there was read as one of its words (a deserialized object's
     * `describe()` faulted in `callm`). */
    uint64_t vtable_addr = cpu->vm != NULL ? 0 : kqvm_cpu_get_or_build_vtable(cpu, class_id);
    size_t addr = kqvm_cpu_heap_alloc(cpu, class_id, size);
    if (addr == 0) {
        return 0;
    }
    kqvm_mem_global_lock(cpu->mem, addr);
    kqvm_val_encode(kqvm_val_address(KQVM_TYPE_ADDRESS, vtable_addr), kqvm_mem_ptr(cpu->mem, addr));
    kqvm_cpu_write_hidden_words(cpu->rtti, cpu->mem, (uint64_t)addr, class_id);
    kqvm_mem_global_unlock(cpu->mem, addr);
    return (uint64_t)addr;
}
