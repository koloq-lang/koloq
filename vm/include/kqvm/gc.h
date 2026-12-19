/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
#ifndef KQVM_GC_H
#define KQVM_GC_H

/* The collector of one heap (each actor has its own): generational mark &
 * sweep in place (trace.c), with a write barrier and a remembered set so a
 * young collection marks only young objects, and a compaction (compact.c,
 * compact.h) when an allocation finds no block. Generations are a
 * classification in each object's header, not separate spaces. The
 * bookkeeping here (gc.c) counts allocations; the allocator
 * (kqvm_cpu_heap_alloc_collecting, runtime.c) starts a young collection when
 * allocation_since_gc reaches young_gc_threshold -- kqvm_gc_on_alloc's
 * return value states the same test, and its callers ignore it.
 */

#include <stddef.h>
#include <stdint.h>

#include "kqvm/types.h"

/* Forward declarations only (not #include "kqvm/memory.h"): memory.h
 * itself includes gc.h (kqvm_mem_t embeds a kqvm_gc_t), so including it
 * back here would be circular. A pointer to an incomplete struct is all
 * these declarations need; gc/trace.c includes memory.h/rtti.h directly
 * for the full definitions its implementation uses.
 */
struct kqvm_mem;
struct kqvm_rtti_table;
struct kqvm_cpu;

/* Generation ids: the literal value stored in kqvm_obj_header_t.generation. */
enum {
    KQVM_GC_GEN_YOUNG  = 0,
    KQVM_GC_GEN_MATURE = 1,
    KQVM_GC_GEN_OLD    = 2
};

/* Real generational collectors (V8, HotSpot, .NET CLR, ...) size their
 * nursery in BYTES (typically single-digit to low double-digit MB,
 * adapted to allocation rate), and cascade into the next generation
 * every few to a couple dozen minor collections -- never a fixed count
 * in the hundreds. This VM's own young_gc_threshold is an OBJECT count,
 * not bytes (kqvm_gc_on_alloc increments allocation_since_gc once per
 * allocation, regardless of size) -- a real unit mismatch against those
 * standards, but changing that unit is a bigger refactor than this
 * default-tuning fix; sized generously here to compensate. The original
 * 500/500/2000 defaults (confirmed via a real profiled workload -- self-
 * disassembling kqdis.kqx, the native disassembler, itself several hundred
 * KB with many thousands of allocations) meant a young collection every
 * ~500 objects (adapted up to at most 32000) and a mature collection only
 * every 500 YOUNG collections -- mature/old garbage effectively never
 * reclaimed for any realistically-sized program, so heap_used (and with
 * it, every subsequent young collection's own O(heap_used) work, GC
 * fix elsewhere in this commit) only ever grew.
 */
/* The young threshold's CAP, expressed in BYTES rather than as a multiple
 * of the object count -- the one place the unit above actually had to be
 * fixed, because it is the cap, not the pacing, that decides whether the
 * collector stays amortised.
 *
 * Pacing is `base + live`, which is correctly amortised on its own: one
 * collection per (base + live) allocations, each costing O(heap), is O(1)
 * per allocation. The previous cap of `base * 64` broke exactly that --
 * past ~640k live objects the collection RATE froze while the cost of each
 * one kept growing with the live set, so a program that keeps what it
 * allocates ran in O(N^2). Measured on the `map` benchmark: the GC's share
 * went 17 % -> 37 % -> 45 % -> 121 % across 200k -> 1.6M entries, and with
 * `gc_disable()` the same curve is linear.
 *
 * A cap is still wanted -- without one the heap grows between collections
 * in proportion to the live set -- but the resource it protects is MEMORY,
 * so that is the unit it belongs in. `threshold * average payload` is the
 * floating garbage tolerated between two young collections; capping that
 * product keeps the nursery bounded while letting the count follow whatever
 * object size the program actually allocates. The average comes from
 * `total_allocated / allocation_count`, both already maintained by
 * kqvm_gc_on_alloc.
 *
 * This does NOT make a young collection generational in COST: without a
 * write barrier every mark phase still re-walks the whole reachable graph
 * (see kqvm_gc_reset_all_marks in gc/trace.c). It makes the collection RATE
 * fall as the live set grows, which is what restores linearity.
 */
#define KQVM_GC_NURSERY_BUDGET_BYTES (64u * 1024u * 1024u)

#define KQVM_GC_YOUNG_THRESHOLD_DEFAULT  10000u
#define KQVM_GC_MATURE_THRESHOLD_DEFAULT 8u
#define KQVM_GC_OLD_THRESHOLD_DEFAULT    8u
#define KQVM_GC_PROMOTION_THRESHOLD      2u

/* What lang.gc's gc_stats() reports. total_allocated/total_freed count
 * each object's requested PAYLOAD size only, never the allocator's own
 * header/footer/free-list overhead (memory.c's block layout): a fixed
 * per-object amount that means nothing to a Koloq program.
 */
typedef struct kqvm_gc_stats {
    uint64_t total_allocated;
    uint64_t total_freed;
    uint64_t allocation_count;
    uint64_t gc_young_count;
    /* Collections whose stack the typed walk could not parse and the
     * conservative windows scanned instead -- expected to stay at 0. */
    uint64_t stack_walk_fallbacks;
    uint64_t gc_mature_count;
    uint64_t gc_old_count;
    uint64_t gc_full_count;
    double   gc_time_total;
    uint64_t compaction_count;
    uint64_t objects_young;
    uint64_t objects_mature;
    uint64_t objects_old;
    /* The heap's stops for a collection: a young collection that goes on into the mature and
     * old generations is one stop, timed from its start to its end. Stored relaxed by the
     * heap's own thread (kqvm_gc_pause_end), read by another (the program's metrics). */
    uint64_t pause_count;
    uint64_t pause_total_ns;
    uint64_t pause_max_ns;
} kqvm_gc_stats_t;

/* Generational bookkeeping state, one per heap (kqvm_mem_t embeds this).
 * No per-generation set of objects is kept: a sweep walks the heap's
 * blocks and reads each header's own `generation` field. The only side
 * structure is the remembered set (below).
 */
typedef struct kqvm_gc {
    kqvm_gc_stats_t stats;

    int auto_enabled;

    uint32_t allocation_since_gc;
    uint32_t young_gc_threshold; /* current, possibly-adapted value */

    uint32_t young_gc_since_mature;
    uint32_t mature_gc_threshold;

    uint32_t mature_gc_since_old;
    uint32_t old_gc_threshold;
    /* objects_mature after the last mature collection: a young collection that sees the mature
     * generation grown by half since (promotions of what the young mark kept alive) collects it
     * before mature_gc_threshold young collections */
    uint64_t mature_after_last;

    /* The remembered set: every object that is not
     * young and may hold a reference to a young one, by its payload offset; such an object's
     * header carries KQVM_GC_REMEMBERED in gc_survived, so it is listed once. The write barrier
     * (kqvm_gc_remember) adds the object a reference is written into; a promotion adds the promoted
     * object; a full mark rebuilds the set from what it walks. A young collection marks from the
     * roots and these objects' content, and stops at every object that is not young. */
    uint64_t* remembered;
    uint32_t remembered_count;
    uint32_t remembered_cap;
    /* the remembered set may miss objects (a compaction moved them, or nothing rebuilt it yet):
     * the next collection marks in full and rebuilds it */
    int remembered_stale;
    /* The finaliser registry (kqvm_gc_final_*): the heap objects that own a native
     * state, by payload offset, with the state's kind and handle. Open
     * addressing, `final_size` a power of two (0: none yet); a free entry has `addr` 0, a
     * removed one KQVM_GC_FINAL_GONE. Only the heap's own thread touches it. */
    struct kqvm_gc_final* finals;
    uint32_t final_size;
    uint32_t final_count;   /* live entries */
    uint32_t final_used;    /* live and removed entries: the table grows on these */
    /* the states released by a sweep, not yet given back to their module (kqvm_gc_final_drain): a
     * sweep runs inside an allocation, which a native may make holding its module's lock --
     * releasing there would take that lock again and deadlock (a process native does) */
    struct kqvm_gc_final* final_pending;
    uint32_t final_pending_count;
    uint32_t final_pending_cap;
    /* Where the last collection that gave pages back (mature, old, full) left the heap:
     * stats.total_allocated then, and the payload bytes still live. An idle actor collects
     * again once it has allocated twice that much since (kqvm_gc_idle_collection_due). */
    uint64_t idle_allocated_mark;
    uint64_t idle_live_mark;
    /* The objects marked but not yet scanned, (address, type) pairs: past KQVM_GC_MARK_DEPTH
     * nested objects the mark pushes here instead of descending, and the outermost mark
     * scans them -- a list of a million nodes is marked in a bounded C stack. */
    uint64_t* mark_stack;
    uint32_t mark_count;
    uint32_t mark_cap;
    uint32_t mark_depth;
    /* The collections running on this heap, one inside another (a young one starts a mature
     * one), and when the outermost began: one stop of the program (stats.pause_*). */
    uint32_t pause_depth;
    uint64_t pause_start_ns;
} kqvm_gc_t;

/* gc_survived's high bit: the object is in its heap's remembered set. The survival count is
 * the low 15 bits. */
#define KQVM_GC_REMEMBERED   0x8000u
/* bit 14: the last mark found a young object in this one's content (a promotion remembers it
 * only then; a young collection drops a remembered object that holds none) */
#define KQVM_GC_HOLDS_YOUNG  0x4000u
#if KQVM_ENABLE_PROFILE
/* kqvm-prof only: bit 13 marks an object an allocation sample took -- its birthplace is
 * in the profiler's table; a block allocated again gets a header without it. The count keeps
 * 13 bits (promotion is at 2). kqvm's own layout and masks are unchanged. */
#define KQVM_GC_PROF_SAMPLED  0x2000u
#define KQVM_GC_SURVIVED_MASK 0x1FFFu
#define KQVM_GC_KEPT_FLAGS (KQVM_GC_REMEMBERED | KQVM_GC_HOLDS_YOUNG | KQVM_GC_PROF_SAMPLED)
#else
#define KQVM_GC_SURVIVED_MASK 0x3FFFu
#define KQVM_GC_KEPT_FLAGS (KQVM_GC_REMEMBERED | KQVM_GC_HOLDS_YOUNG)
#endif

/* The write barrier's slow path: `payload` (an object of `mem`'s heap that is not young) joins
 * the remembered set. kqvm_gc_remember (memory.h) is the test every write site calls. */
void kqvm_gc_remember_slow(struct kqvm_mem* mem, uint64_t payload);

/* ---- Finalisers ------------------------------------------------------------------------
 * A native whose state lives in C (an OpenSSL context, a socket, an open file, a child process)
 * registers here the heap object that owns it -- a class instance, which an assignment does not
 * copy (an array would be: a token held in a field died at once) -- with the state's kind and
 * handle. The state counts its owners: a copy of a registered object (`mov`, `clone`, a message
 * to another actor, a module `val` an actor reads) is registered too and the kind's `retain`
 * runs (kqvm_gc_final_copy, from the deep copy); each owner the collector frees runs `release`,
 * and the module frees the state at the last one (a socket moved into the actor
 * that serves it would otherwise be closed when the accepting loop's original dies). Registering
 * an object again (a reset) releases its former state; a compaction moves the entries; destroying
 * a heap (an actor that stops) releases what is left. One lock guards every heap's registry (a
 * copy reads another heap's); `retain` and `release` run outside it. */
typedef struct kqvm_gc_final {
    uint64_t addr;     /* the owner's payload offset; 0 free, KQVM_GC_FINAL_GONE removed */
    uint64_t handle;   /* the native state, as its module numbers it */
    uint32_t kind;
} kqvm_gc_final_t;
#define KQVM_GC_FINAL_GONE 1u
/* the kinds of native state with a finaliser */
#define KQVM_GC_FINAL_CRYPTO_HASHER 1u
#define KQVM_GC_FINAL_IO_FILE 2u
#define KQVM_GC_FINAL_NET_SOCKET 3u
#define KQVM_GC_FINAL_PROCESS_CHILD 4u
#define KQVM_GC_FINAL_TLS 5u
#define KQVM_GC_FINAL_REFLECT_BOX 6u
#define KQVM_GC_FINAL_KINDS 8u
typedef void (*kqvm_gc_finalizer_fn)(uint64_t handle);
/* Sets the kind's `release` (one owner fewer: the state goes at the last) and `retain` (one owner
 * more), at a module's init, before any program runs. */
void kqvm_gc_final_set_kind(uint32_t kind, kqvm_gc_finalizer_fn release, kqvm_gc_finalizer_fn retain);
/* Registers the object at `addr` as an owner of the state (kind, handle) -- the module counted
 * this first owner when it made the state; an object registered already: its former state is
 * released first. 0 when out of host memory. */
int kqvm_gc_final_add(kqvm_gc_t* gc, uint64_t addr, uint32_t kind, uint64_t handle);
/* The object at `addr` becomes an owner of the state (kind, handle): registered, the kind's
 * `retain` run (`root_native_own`, 0x0527: the classes of `net`, `io.file`...). Already an owner
 * of it: nothing; of another state: that one is released. 0 when out of host memory. */
int kqvm_gc_final_own(kqvm_gc_t* gc, uint64_t addr, uint32_t kind, uint64_t handle);
/* The handle of the state of `kind` the object at `addr` owns: 1 and `*handle`, or 0. */
int kqvm_gc_final_find(const kqvm_gc_t* gc, uint64_t addr, uint32_t kind, uint64_t* handle);
/* The object at `src_addr` of `src` was copied to `dst_addr` of `dst`: when it owns a state, so
 * does the copy (registered, the kind's `retain` run). */
void kqvm_gc_final_copy(kqvm_gc_t* src, uint64_t src_addr, kqvm_gc_t* dst, uint64_t dst_addr);
/* The object at `addr` is being freed: its state is released, the entry goes. */
void kqvm_gc_final_on_free(kqvm_gc_t* gc, uint64_t addr);
/* The objects moved (a compaction): each entry's address becomes `move(ctx, addr)`. */
void kqvm_gc_final_move(kqvm_gc_t* gc, uint64_t (*move)(const void* ctx, uint64_t addr), const void* ctx);
/* Gives the states released since the last drain back to their modules (their `release`), outside
 * any lock: at the start of each native call (kqvm_vm_call_native) and when the heap is destroyed. */
void kqvm_gc_final_drain(kqvm_gc_t* gc);
/* The heap is destroyed: every state left is released, the registry is freed. */
void kqvm_gc_final_all(kqvm_gc_t* gc);

/* Empties the remembered set (its objects' marks cleared) and frees nothing else. */
void kqvm_gc_forget_all(struct kqvm_mem* mem);
/* After a young collection: the remembered objects whose content held no young object at its
 * mark leave the set (a later write puts one back through the barrier). */
void kqvm_gc_prune_remembered(struct kqvm_mem* mem);

void kqvm_gc_init(kqvm_gc_t* gc);

/* Called by kqvm_heap_alloc right after carving out a new block (always
 * YOUNG). Updates allocation_count, objects_young, total_allocated, and
 * the threshold-trigger counter. Returns 1 if a young collection is due
 * (auto_enabled and the threshold reached); the allocator tests the same
 * condition itself before allocating (kqvm_cpu_heap_alloc_collecting).
 */
int kqvm_gc_on_alloc(kqvm_gc_t* gc, const kqvm_obj_header_t* header);

/* 1 when an idle actor's heap is worth a full collection: automatic
 * collection on, and at least KQVM_GC_IDLE_MIN_BYTES allocated since the last collection that
 * gave pages back, and twice what survived it -- so the collections an actor makes between
 * messages cost at most in proportion to what it allocates (an actor holding 300 000 strings
 * and answering 30 000 small messages: +3 %; kqc on kqtc: 893 -> 559 MB at the same time).
 * The scheduler's worker calls it when the actor's message is done and its mailbox empty. */
#define KQVM_GC_IDLE_MIN_BYTES ((uint64_t)1 << 20)
int kqvm_gc_idle_collection_due(const kqvm_gc_t* gc);

/* Called by kqvm_heap_free right before `header` is overwritten into a
 * free-block sentinel. Updates total_freed and the matching
 * objects_<generation> counter from the header's CURRENT state.
 */
void kqvm_gc_on_free(kqvm_gc_t* gc, const kqvm_obj_header_t* header);

/* Called by kqvm_heap_try_grow after a successful in-place enlargement:
 * adds the payload bytes actually gained to total_allocated (callers call
 * it only when growth actually happened, not when the object was already
 * big enough).
 */
void kqvm_gc_on_grow(kqvm_gc_t* gc, size_t payload_bytes_gained);

/* Records that `header`'s object was reached by the mark phase and
 * survived: increments gc_survived's count; kqvm_gc_try_promote resets it.
 */
void kqvm_gc_note_survivor(kqvm_obj_header_t* header);

/* If `header` has survived KQVM_GC_PROMOTION_THRESHOLD cycles and isn't
 * already OLD, promotes it to the next generation, resets gc_survived
 * to 0, and updates objects_<generation> stats. Returns 1 if promoted,
 * 0 otherwise.
 */
int kqvm_gc_try_promote(kqvm_gc_t* gc, kqvm_obj_header_t* header);

/* Adapts young_gc_threshold to `live_objects` (objects_young +
 * objects_mature + objects_old right after a young sweep): target =
 * KQVM_GC_YOUNG_THRESHOLD_DEFAULT + live_objects, clamped to [default,
 * default*64] -- the base is the default, never the already-adapted
 * current threshold. Called by kqvm_gc_collect_young after its sweep;
 * exposed so the formula is testable on its own.
 */
void kqvm_gc_adapt_young_threshold(kqvm_gc_t* gc, uint64_t live_objects);

/* ---- Mark phase (gc/trace.c) ----------------------------------------
 * An RTTI-driven tracer of the object graph, for the kinds that hold
 * references: STRUCT, TUPLE, ARRAY (INLINE and INDIRECT layouts),
 * VARIANT (active arm only), CLASS (vtable, inherited and own fields),
 * map entries, and TYPEDEF (resolved to its aliased type). An actor
 * reference is an id in the registry, not a heap address: each actor's
 * heap is collected on its own.
 *
 * The visited/cycle guard is the header's own `mark` byte: the walk's
 * only effect is to set `mark` on every live object it reaches, for a
 * sweep to read afterward. A reference field's pointee is resolved by
 * its own header, not by the field's declared type, so a base-typed
 * field holding a derived instance is traced as the derived class.
 */

/* Marks `value` (of static/declared type `type_id`) and everything
 * transitively reachable from it. Call directly for anything already
 * holding a resolved value (a register, a decoded stack slot, a global)
 * -- STRUCT/TUPLE/VARIANT pass their own address as `value` (a register
 * or slot holding a value composite holds the address of its copy),
 * everything else passes its literal value.
 * A safe no-op for any type_id that cannot possibly reference the heap
 * (a plain primitive), and for a value that turns out not to be a real,
 * live, not-yet-marked object's address.
 */
void kqvm_gc_mark_value(struct kqvm_mem* mem, const struct kqvm_rtti_table* rtti,
                        kqvm_type_id_t type_id, uint64_t value);

/* ---- Root scanning (gc/trace.c) --------------------------------------
 * The full mark: every mark cleared (the remembered set rebuilt from what
 * the walk finds), then every object reachable from `cpu`'s live state
 * marked, transitively through kqvm_gc_mark_value. The roots
 * (kqvm_gc_scan_roots): 1) the registers -- EXC included, since it can hold
 * a live exception object mid-unwind; 2) the stack by its own description
 * (kqvm_gc_walk_stack), every value with its type; a stack the walk cannot
 * parse falls back to a conservative scan of its 2-byte windows, counted
 * in stats.stack_walk_fallbacks; 3) the globals (DATA/BSS, via the RTTI
 * globals table); 4) the per-CPU vtable cache (cpu->vtable_cache_addr[]):
 * once every instance of a class is unreachable, the cache is a cached
 * vtable's only reference, and freeing it would corrupt the next virtual
 * call through it (kqvm_gc_scan_vtable_cache); 5) what C code holds across
 * an allocation (kqvm_cpu_root_push); 6) under the debugger, its pins.
 * Afterwards every header's `mark` says whether the object is reachable
 * from the CURRENT state, for a sweep (kqvm_gc_sweep_generation) to read.
 * A young collection marks the young objects only, from the same roots and
 * the remembered set (trace.c, KQVM_GC_YOUNG_MARK).
 */
void kqvm_gc_collect_roots(struct kqvm_cpu* cpu);

/* ---- Sweep phase (gc/gc.c) --------------------------------------------
 * Sweeps every LIVE object of `target_gen`: frees the ones NOT marked
 * reachable by the most recent kqvm_gc_collect_roots (via kqvm_heap_free),
 * and for every SURVIVING one, clears its mark bit (ready for the next
 * cycle) and runs it through kqvm_gc_note_survivor + kqvm_gc_try_promote
 * in one combined step.
 *
 * Walks the WHOLE heap once regardless of which generation is being
 * swept (no per-generation index exists -- see kqvm_gc_t): a live object
 * of a DIFFERENT generation keeps its gc_survived count, and its mark is
 * cleared only with `clear_others` (below).
 *
 * Internally two passes: the first only walks and classifies (marking
 * cannot safely happen mid-walk, since kqvm_heap_free's coalescing can
 * merge blocks the walk hasn't reached yet, corrupting cursor
 * advancement -- so it only records which payload offsets need
 * freeing); the second actually frees them once the walk itself is
 * done and coalescing can no longer interfere with it.
 *
 * Returns the number of objects freed.
 */
/* `clear_others`: the marks of the other generations are cleared too (a young mark finds
 * every young object unmarked); 0 only between the sweeps of kqvm_gc_collect_all, which read the
 * one mark phase. A young object promoted joins the remembered set. */
size_t kqvm_gc_sweep_generation(struct kqvm_mem* mem, kqvm_gc_t* gc, uint8_t target_gen, int clear_others);

/* ---- Collection orchestration (gc/trace.c) ---------------------------
 * Assembles the mark (kqvm_gc_collect_roots) and sweep
 * (kqvm_gc_sweep_generation) primitives above into full collection
 * cycles, with their cascade: a young collection may trigger a mature one
 * (after mature_gc_threshold young ones, or once the mature generation has
 * doubled since the last mature collection), which may trigger an old
 * one. Each updates gc_<gen>_count/gc_time_total and resets the
 * matching "since last collection" counter; kqvm_gc_collect_young also
 * adapts the young threshold to the post-sweep live-object count
 * (kqvm_gc_adapt_young_threshold) and resets allocation_since_gc.
 *

 * kqvm_gc_sweep_generation promotes the survivors itself, so these three
 * have no separate promotion pass.
 *
 * None of these three touch kqvm_gc_t.auto_enabled -- that only gates
 * the ALLOCATION-side trigger, not a collection already decided on:
 * disabling automatic collection suspends the convenience collections,
 * not the safety net once an allocation has actually failed.
 *
 * Returns the number of objects freed IN THAT GENERATION ONLY (not
 * counting any cascaded collection).
 */
size_t kqvm_gc_collect_young(struct kqvm_cpu* cpu);
size_t kqvm_gc_collect_mature(struct kqvm_cpu* cpu);
size_t kqvm_gc_collect_old(struct kqvm_cpu* cpu);

/* A full collection across all three generations: one full mark, then
 * the sweeps OLD, MATURE, YOUNG (each object examined once, with the mark
 * of that single walk). It does not compact: compaction is the
 * allocator's own step when no block fits (kqvm_gc_compact). Resets every cascade counter (allocation_since_gc,
 * young_gc_since_mature, mature_gc_since_old) and increments
 * gc_full_count/gc_time_total. Intended as the allocator-failure
 * fallback's last tier before OOM: young collect + retry -> full
 * collect + retry -> caller reports exhaustion.
 */
size_t kqvm_gc_collect_all(struct kqvm_cpu* cpu);

/* KQVM_GC_REPORT=1: what the collections cost, process-wide (every actor's heap), written to
 * stderr at exit -- per kind of collection its count, and the time of its phases: the marks
 * reset (a walk of the whole heap), the mark from the roots, the sweep. A measurement only;
 * it changes nothing in the collector. kqvm_gc_report writes it when the variable
 * is set; the counting itself is a few additions per collection. */
void kqvm_gc_report(void);

/* The stack by its own description: every value of the live
 * stack, from SP to the top, handed to `sink` with its type and the address
 * of its bytes -- an RTTI local as a cell, a pushed value as the value of
 * its tagged slot, an inline composite as its own address. Returns 0 when a
 * region could not be parsed (a slot whose tag has no size): the caller
 * decides what to do with such a stack. The collector marks through it; the
 * compactor pins and rewrites through it. */
typedef void (*kqvm_gc_stack_sink_t)(struct kqvm_cpu* cpu, kqvm_type_id_t type_id, uint64_t value_addr, void* ctx);
int kqvm_gc_walk_stack(struct kqvm_cpu* cpu, kqvm_gc_stack_sink_t sink, void* ctx);
/* Walks [lo, hi) of the memory as the native stack's tagged slots (no raw cells):
 * the frame-register VM's adapter lays a native's arguments out that way. */
int kqvm_gc_walk_tagged_region(struct kqvm_cpu* cpu, uint64_t lo, uint64_t hi, kqvm_gc_stack_sink_t sink, void* ctx);

#endif /* KQVM_GC_H */
