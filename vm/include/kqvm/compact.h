/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
#ifndef KQVM_COMPACT_H
#define KQVM_COMPACT_H

/*
 * Heap compaction: mostly-copying, one actor heap at a time, in three
 * phases -- PLAN, then PATCH while every object is still in place, then
 * MOVE -- with three rules:
 *
 *   1. The roots are REWRITTEN, not pinned. Every root carries its type: a
 *      register by its tag, a stack value by the typed
 *      walk the collector uses (kqvm_gc_walk_stack), a global by the RTTI
 *      globals table, the heap addresses the CPU keeps in C (vtable cache
 *      and index, actor instance, parked exceptions, a blocking native's
 *      reply) by construction. A reference -- string, address (interior
 *      ones included: the block holding it moves as a whole), array,
 *      class, pointer cell, function value (the handle of its funcobj
 *      record), reference tuple (a funcobj, a closure environment, an
 *      iterator record: a handle by contract) -- is translated; an inline
 *      composite is walked in place; an integer, an enum, a future (a
 *      correlation id), an actor reference (an id) is left alone. A code
 *      address under the `address` tag carries KQVM_CODE_MAIN_BIT or
 *      KQVM_CODE_LIB_BIT (dynlib.h) and so lies far beyond every heap: the
 *      translation leaves it alone by construction. Only a value of a type
 *      the walk cannot name pins, and a debugger watch (its address is in
 *      the client's hands).
 *   2. Compaction runs only at a safepoint, or from an allocation inside
 *      code audited to keep no movable heap offset in a C local
 *      (cpu->alloc_may_compact); never from a native that keeps heap
 *      offsets in C locals. Such a compaction pins the live frame
 *      (pins_live_frame).
 *   3. The globals belong to the ROOT's heap: only the root's compaction
 *      rewrites them (by their RTTI type), an actor's neither rewrites nor
 *      pins through them. An actor that reads a global holding a root heap
 *      object receives a deep copy of it in its own heap
 *      (kqvm_actor_import_global, under the globals lock the root's
 *      compaction also takes), and the language forbids it writing one.
 *
 * PATCH rewrites exactly the fields the tracer marks through.
 */

#include <stddef.h>
#include <stdint.h>

struct kqvm_mem;
struct kqvm_cpu;

/* One live block, in address order. Offsets are HEADER offsets; a payload
 * address is `header + sizeof(kqvm_obj_header_t)`. */
typedef struct kqvm_compact_entry {
    uint64_t old_header;
    uint64_t new_header; /* == old_header when pinned or when nothing below it moved */
    uint32_t block_size; /* kept as is: a block slides whole, slack included */
    uint8_t pinned;
    uint8_t is_buffer; /* an INDIRECT array's element buffer: walked through its array */
} kqvm_compact_entry_t;

typedef struct kqvm_compact_plan {
    kqvm_compact_entry_t* entries; /* ascending old_header */
    size_t count;
    size_t capacity;
    /* Where to start looking for an address (kqvm_compact_plan_find): for each 4 KiB page of
     * the heap from page_lo, the last entry whose header is at or below the page's start. NULL
     * when the host had no memory for it: the search then runs over the whole table. */
    uint32_t* page_first;
    size_t page_count;
    uint64_t page_lo;
    size_t moved;          /* entries whose new_header != old_header */
    size_t bytes_moved;    /* sum of their block sizes */
    size_t pinned;         /* entries pinned */
    size_t new_heap_used;  /* heap_used once moved: the end of the last live block */
    size_t rewritten;      /* slots PATCH rewrote, heap and roots */
    int failed;            /* out of host memory while building */
    /* Where the pins come from: the plan's own accounting, so a
     * stress build can say what still pins on a corpus. A block counts once,
     * under the first source that pinned it. */
    size_t pins_roots_unknown;   /* a root value of a type the walk cannot classify */
    size_t pins_stack_fallback;  /* a stack the typed walk could not read: every word pinned */
    size_t pins_debugger;        /* a data breakpoint's object */
    size_t pins_live_frame;      /* a compaction entered from inside an instruction: its registers and
                                  * innermost frame, which the instruction may hold in C locals */
    size_t pins_heap_ambiguous;  /* an AMBIGUOUS heap slot (compact.c, kqvm_walk_classify) */
    size_t pins_untyped_block;   /* a word of a block the tracer never walks */
    int stack_walk_failed;       /* the typed walk gave up on this stack */
    struct { uint32_t type_id; uint32_t pins; } untyped_types[8];   /* the block types behind pins_untyped_block */
    struct { uint32_t type_id; uint32_t pins; } ambiguous_types[8]; /* the slot types behind pins_heap_ambiguous */
} kqvm_compact_plan_t;

void kqvm_compact_plan_init(kqvm_compact_plan_t* plan);
void kqvm_compact_plan_free(kqvm_compact_plan_t* plan);

/* Every non-free block of `mem`'s heap, in address order. Meant to run
 * right after a full collection, when every block still allocated is live.
 * Returns 0 on host allocation failure. */
int kqvm_compact_plan_collect(struct kqvm_mem* mem, kqvm_compact_plan_t* plan);

/* The entry whose block holds `addr` (header, payload or slack), or NULL. */
kqvm_compact_entry_t* kqvm_compact_plan_find(const kqvm_compact_plan_t* plan, uint64_t addr);

/* Pins the block holding `addr`, if any. Returns whether one was found. */
int kqvm_compact_pin_address(kqvm_compact_plan_t* plan, uint64_t addr);

/* The pin pass over the roots (rules 1 and 3 above): pins only what
 * cannot be rewritten -- a root value of a type the walk cannot classify,
 * every word of a stack the typed walk could not read, a debugger watch --
 * and, for a compaction entered from INSIDE an instruction (an allocation
 * that exhausted the heap under alloc_may_compact, cpu.h), what that
 * instruction may still hold in C locals: every register and every value
 * of the innermost frame, conservatively. The audited sites (STR_CAT, the
 * map natives, ...) copy their operands before allocating and were written
 * against exactly that contract; a compaction on request or at the stress
 * safepoint, entered between instructions, pins none of it. Everything
 * else is left for kqvm_compact_patch_roots. */
void kqvm_compact_pin_roots(struct kqvm_cpu* cpu, kqvm_compact_plan_t* plan);

/* The patch pass over the roots: with every object still at its old
 * address, rewrites each reference a root holds -- registers and their
 * interior bases, every typed value of the stack, the root's globals, the
 * CPU's C-held heap addresses -- to its translated value. Counts into
 * plan->rewritten. */
void kqvm_compact_patch_roots(struct kqvm_cpu* cpu, kqvm_compact_plan_t* plan);

/* Pins what the heap itself holds but PATCH could not rewrite safely: the
 * target of every AMBIGUOUS slot -- only a slot of a type
 * the table does not know (`address`, pointer, function value, reference
 * tuple are precise; a future, an actor reference, an enum hold no
 * address) -- and whatever the words of a block the tracer never walks
 * point into (a primitive-typed block other than a string or a vtable).
 * Also flags the element buffers, which are walked through their array.
 * Runs after kqvm_compact_pin_roots, before the layout. On the conformance
 * corpus under kqvm_compactstress nothing pins any more. */
void kqvm_compact_pin_heap(struct kqvm_cpu* cpu, kqvm_compact_plan_t* plan);

/* Assigns each entry its new header offset: movable blocks slide down,
 * packed, in address order; a pinned block stays and the next ones pack
 * after it. The gap left in front of a pinned block is a run of freed
 * blocks, so 0 or >= KQVM_HEAP_MIN_BLOCK_SIZE -- a valid free block. */
void kqvm_compact_plan_layout(struct kqvm_mem* mem, kqvm_compact_plan_t* plan);

/* Where `addr` (an object start or an interior address) will be once the
 * plan is applied. Addresses outside every live block, or inside one that
 * does not move, are returned unchanged. */
uint64_t kqvm_compact_translate(const kqvm_compact_plan_t* plan, uint64_t addr);

/* PATCH: with every object still at its old address, rewrites
 * each PRECISE slot of every live block -- pinned ones included, their own
 * fields may point at blocks that move -- to its translated value. PRECISE
 * is what always holds a heap address when it holds one: a `string`, an
 * array, a non-actor class, a class's vtable slot, an array's element
 * pointer, `reflect.Any._addr`, the map links, and a map value whose
 * `val_kind` is a reference kind. Returns the number of slots rewritten. */
size_t kqvm_compact_patch(struct kqvm_cpu* cpu, kqvm_compact_plan_t* plan);

/* MOVE: slides every moving block down to its new offset, in
 * ascending old-offset order (a destination is never above its source, so
 * no write clobbers a block still to move), rebuilds the free lists from
 * the gaps left in front of pinned blocks, lowers heap_used to the plan's,
 * and zeroes the vacated tail -- memory above heap_used must stay the
 * untouched zeros every bump allocation relies on (kqvm_heap_alloc). Counts
 * one compaction, which also invalidates the CPU's string caches (their
 * GC epoch). Returns the bytes moved. */
size_t kqvm_compact_move(struct kqvm_mem* mem, kqvm_compact_plan_t* plan);

/* A whole compaction of `cpu`'s heap: a full collection, then
 * PLAN, PATCH and MOVE. Only at a safepoint (rule 2 above): refused, and
 * reported as nothing moved, while a nested call (reflect invoke, an FFI
 * callback) has native frames below that may hold heap offsets, or while a
 * copy has collections suspended. The object and byte counts moved are
 * written to the out-parameters (either may be NULL). Returns 1 when it
 * ran. */
int kqvm_gc_compact(struct kqvm_cpu* cpu, size_t* out_objects, size_t* out_bytes);

#endif
