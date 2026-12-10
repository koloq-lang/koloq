/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
#ifndef KQVM_MEMORY_H
#define KQVM_MEMORY_H

/* Address-space layout and the Koloq-visible STACK region: DATA -> POOL
 * -> BSS -> the dynamic libraries' region -> HEAP -> STACK, all inside one
 * flat buffer addressed by byte offset (not raw C pointers -- offsets
 * survive a heap-compaction move, compact.h).
 *
 * The heap is a free-list allocator under a generational collector
 * (gc.h). The root owns DATA/POOL/BSS; every spawned actor has a private
 * heap and stack of its own (kqvm_mem_init_shared) and reaches the shared
 * globals through kqvm_globals_t and kqvm_mem_ptr.
 */

#include <stddef.h>
#include <stdint.h>

#include "kqvm/gc.h"
#include "kqvm/pal.h"
#include "kqvm/types.h"
#include "kqvm/debug.h" /* KQVM_MEM_ACCESS_HOOK for the inline stack codec below */

/* Number of segregated free-list size-class buckets (memory.c's own
 * kqvm_heap_size_class) -- shared here so kqvm_mem_t can size its bucket
 * array without memory.c's allocator internals leaking into this header.
 */
#define KQVM_HEAP_NUM_SIZE_CLASSES 64u

/* Shared, process-wide DATA/POOL/BSS globals storage -- owned
 * once (the root's own kqvm_program_t), shared by POINTER across the root
 * and every spawned actor's own private kqvm_mem_t (see kqvm_mem_t.globals
 * below), matching the language's own semantics: a write to a global
 * from any actor must be visible to every other actor. Never
 * reallocated after load -- DATA/POOL/BSS sizes are fixed once a .kqx
 * is loaded, unlike the heap -- so sharing a raw pointer across worker
 * threads is safe without needing a stop-the-world-style barrier just
 * to spawn an actor; a shared GROWABLE buffer would need one.
 */
struct kqvm_cpu;
struct kqvm_frozen_region;

typedef struct kqvm_globals {
    uint8_t* buf;
    size_t data_base, data_size;
    size_t pool_base, pool_size;
    size_t bss_base, bss_size;
    size_t total_size; /* data_size + pool_size + bss_size -- every sharing actor's own heap_base */

    /* Coarse lock over every byte in [0, total_size) -- vm/dev 2.6's
     * answer to the concurrent-globals-mutation gap vm/dev 15.10 both
     * left open. NULL is a legitimate, NULL-safe state (no locking --
     * matches every hand-built `kqvm_globals_t` in existing tests, which
     * never exercise real concurrency and were never updated to create
     * one): only a caller that actually shares this struct across
     * worker threads needs to `pal_mutex_create()` it. See
     * kqvm_mem_global_lock/_unlock (this header) for the one place that
     * reads it.
     */
    pal_mutex_t* mutex;

    /* The root's own CPU, or NULL (every hand-built view in the tests). A
     * global that holds a heap object holds an offset into the ROOT's heap,
     * which an actor cannot read in its own: an actor that reads such a
     * global gets a deep copy of the object, made from this CPU's heap
     * under `mutex` (runtime.c, kqvm_actor_import_global). Set by main.c once the root CPU exists. */
    struct kqvm_cpu* root_cpu;

    /* The frozen region (frozen.h), inside [0, total_size): read by every actor in place, never
     * changed once a block is sealed -- so its addresses take no lock. NULL without one. */
    struct kqvm_frozen_region* frozen;
} kqvm_globals_t;

typedef struct kqvm_mem {
    uint8_t* buf;
    size_t   size;

    size_t data_base;
    size_t data_size;

    size_t pool_base;
    size_t pool_size;

    size_t bss_base;
    size_t bss_size;

    /* The region loaded `.kqd` libraries place their DATA/POOL/BSS/GOT in
     * (dynlib.h, doc/format/kqd.md): right after
     * BSS, before the heap, so a library global is a global like any
     * other -- below heap_base, shared by every actor, resolved through
     * kqvm_mem_ptr. Reserved by the .kqx loader; 0/0 everywhere else. */
    size_t dynlib_base;
    size_t dynlib_size;

    /* The frozen region (frozen.h): after the `.kqd` region, on a page boundary, before the heap;
     * below heap_base, so every actor reads it in place. Reserved by the .kqx loader, committed
     * block by block; 0/0 everywhere else. */
    size_t frozen_base;
    size_t frozen_size;

    /* NULL: this kqvm_mem_t owns its own DATA/POOL/BSS bytes inline in
     * `buf` (today's single-buffer layout -- the root, and every
     * existing test, via kqvm_mem_init/kqvm_load_kqx_bytes, unchanged).
     * Non-NULL: an actor's own PRIVATE mem (kqvm_mem_init_shared) --
     * data_base/data_size/pool_base/pool_size/bss_base/bss_size above
     * stay 0 (this mem carries no globals bytes of its own at all), and
     * any address < globals->total_size must be resolved through
     * `globals->buf` instead of this mem's own `buf` -- see
     * kqvm_mem_ptr, the one function that must be used (instead of
     * `mem->buf + addr` directly) for any address that could plausibly
     * be a global's.
     */
    const kqvm_globals_t* globals;

    size_t heap_base;
    /* Below it, an address is shared by every actor and lies in `globals->buf` (kqvm_obj_at): an
     * actor's heap_base; 0 for the root, whose buffer holds that range (and for a mem with no
     * globals). */
    size_t shared_below;
    /* An actor's arena reserves nothing below heap_base -- the shared range lies in the globals'
     * buffer --, so `buf` points that many bytes before its reservation: an address keeps its
     * meaning, a direct access below heap_base faults. 0 for an arena that reserves it all. */
    size_t unreserved_below;
    size_t heap_size;
    size_t heap_used;   /* bump-extend high-water mark, relative to heap_base --
                          * total bytes ever carved into blocks (live, or free
                          * and sitting on the free list), NOT live bytes.
                          * The root's is read by an actor copying a module
                          * `val` while the root allocates:
                          * written with KQVM_HEAP_USED_SET, and read with
                          * KQVM_HEAP_USED on that copy's path. */
    size_t heap_committed; /* bytes of the heap committed so far (pal_mem_commit),
                            * relative to heap_base: always >= heap_used, never
                            * decreases -- a compaction lowers heap_used, not
                            * this. Meaningful on Windows only (pal.h). */

    /* Segregated free lists (memory.c's own kqvm_heap_size_class): bucket
     * i holds the head offset of that size class's own intrusive free
     * list, or KQVM_HEAP_FREE_NIL if that bucket is empty. */
    size_t free_list_heads[KQVM_HEAP_NUM_SIZE_CLASSES];
    /* Bit i set when bucket i is not empty: kqvm_heap_alloc finds the next bucket that can
     * serve it in one step instead of walking every empty one -- after a sweep has merged the
     * small free blocks, a small allocation would cross up to 48 empty buckets. */
    uint64_t free_list_mask;

    /* Where the live objects start: one bit per KQVM_HEAP_ALIGN bytes of the
     * heap, set while an allocated block's header sits there (memory.c,
     * "Object-start table"). An arena of its own, not part of `buf`. */
    uint8_t* block_starts;
    size_t   block_starts_size;

    kqvm_gc_t gc; /* generational classification/threshold bookkeeping (gc.h) */

    size_t stack_base;  /* lowest legal address of the root stack region */
    size_t stack_top;    /* one-past-the-end; SP starts here and grows down */
    /* The frozen region's release (frozen.h): the CPU's place in the region's list of the CPUs
     * that must report, and the last epoch whose full collection it reported. */
    uint64_t frozen_serial;
    uint64_t frozen_reported;
    uint8_t frozen_collect_wanted;   /* a cycle waits for this CPU: it runs a full collection at
                                      * its next chance (a message to an actor at rest, a wait) */
} kqvm_mem_t;

/* `heap_used` read by another thread. An actor that reads a module `val` holding
 * an object of the root's heap copies it (runtime.c, kqvm_actor_import_global) under the globals
 * lock, which keeps a compaction away; the root still allocates meanwhile, and the copy's bounds
 * check (kqvm_heap_object_type_at) reads the high-water mark the allocation is raising. The value
 * only grows outside a compaction and the object copied is live, below either value: the answer
 * is right, but a plain access is a data race (TSan, test 288). Relaxed atomics where the compiler has
 * them; under MSVC a volatile access, untorn for an aligned size_t (as KQVM_FLAG_LOAD, cpu.h). The
 * owner's other reads stay plain: only its own thread writes the field. */
#if defined(_MSC_VER)
#define KQVM_HEAP_USED(mem) (*(volatile const size_t*)&(mem)->heap_used)
#define KQVM_HEAP_USED_SET(mem, v) ((void)(*(volatile size_t*)&(mem)->heap_used = (size_t)(v)))
#else
#define KQVM_HEAP_USED(mem) __atomic_load_n(&(mem)->heap_used, __ATOMIC_RELAXED)
#define KQVM_HEAP_USED_SET(mem, v) __atomic_store_n(&(mem)->heap_used, (size_t)(v), __ATOMIC_RELAXED)
#endif

/* Whether the `n` bytes at offset `addr` lie inside an arena of `size` bytes. No sum can wrap:
 * a program fabricates addresses (`cast<pointer<T>>(i)`), one just below 2^64 plus a length
 * would come out small and pass `addr + n > size`. */
static inline int kqvm_mem_span_in(uint64_t size, uint64_t addr, uint64_t n) {
    return addr <= size && n <= size - addr;
}

/* The write barrier: call it after writing a reference into the heap object `payload` (its
 * payload offset: the object whose content walk reaches the written reference -- a class or a
 * struct for its field, an array's header for its elements). An object that is young, or
 * remembered already, costs a header read. */
/* The barrier for a reference that may be a view (model B of multiple inheritance, rtti.h): the
 * object it designates is remembered (kqvm_heap_object_start). */
void kqvm_gc_remember_object(kqvm_mem_t* mem, uint64_t addr);

static inline void kqvm_gc_remember(kqvm_mem_t* mem, uint64_t payload) {
    if (payload < mem->heap_base + sizeof(kqvm_obj_header_t) || payload >= mem->heap_base + mem->heap_used) {
        return;                                       /* not a heap object (a global, a stack slot) */
    }
    const kqvm_obj_header_t* h = (const kqvm_obj_header_t*)(mem->buf + payload - sizeof(kqvm_obj_header_t));
    if (h->generation != KQVM_GC_GEN_YOUNG && (h->gc_survived & KQVM_GC_REMEMBERED) == 0) {
        kqvm_gc_remember_slow(mem, payload);
    }
}

/* Sentinel for each `free_list_heads` bucket and for a free block's own
 * intrusive next/prev links (memory.c) -- header offset 0 is a legitimate address
 * (the very first block in the heap), so a distinct out-of-band value is
 * needed rather than reusing 0.
 */
#define KQVM_HEAP_FREE_NIL ((size_t)-1)

/* Block geometry (memory.c explains both): every block starts 16-aligned
 * and spans at least 32 bytes -- header, the free-list links a free block
 * keeps in its payload, footer. Compaction (src/gc/compact.c) relies on
 * the second: any run of free blocks is 0 or >= 32 bytes, so the gap it
 * leaves in front of a pinned object is always a valid free block. */
#define KQVM_HEAP_ALIGN 16u
#define KQVM_HEAP_MIN_BLOCK_SIZE 32u

/* Object-start table (memory.c): the bit of the block whose header is at
 * `header_offset`, which must be KQVM_HEAP_ALIGN-aligned relative to heap_base
 * and inside the heap. Set by an allocation, cleared by a free; a compaction
 * rewrites the table (kqvm_heap_starts_reset, then one set per block moved).
 *
 * A validation-build instrument only. The shipped
 * VM marks through typed roots that are object starts by construction --
 * every local zeroed at its scope's entry, an interior address under its
 * own tag -- and answers an untrusted word (the debugger, reflection on a
 * bare `address`, the stack-walk fallback) with an exact walk of the heap.
 * With KQVM_HEAP_VALIDATE the table comes back, kqvm_heap_resolve_object_type
 * reads it, and kqvm_gc_try_mark_header checks every typed reference it
 * marks against it. Without it, these are no-ops. */
#ifdef KQVM_HEAP_VALIDATE
static inline void kqvm_heap_start_set(kqvm_mem_t* mem, size_t header_offset) {
    size_t bit = (header_offset - mem->heap_base) / KQVM_HEAP_ALIGN;
    mem->block_starts[bit >> 3] |= (uint8_t)(1u << (bit & 7u));
}

static inline void kqvm_heap_start_clear(kqvm_mem_t* mem, size_t header_offset) {
    size_t bit = (header_offset - mem->heap_base) / KQVM_HEAP_ALIGN;
    mem->block_starts[bit >> 3] &= (uint8_t)~(1u << (bit & 7u));
}

static inline int kqvm_heap_start_test(const kqvm_mem_t* mem, size_t header_offset) {
    size_t bit = (header_offset - mem->heap_base) / KQVM_HEAP_ALIGN;
    return (mem->block_starts[bit >> 3] >> (bit & 7u)) & 1;
}
#else
static inline void kqvm_heap_start_set(kqvm_mem_t* mem, size_t header_offset) { (void)mem; (void)header_offset; }
static inline void kqvm_heap_start_clear(kqvm_mem_t* mem, size_t header_offset) { (void)mem; (void)header_offset; }
#endif

/* Creates the table of a memory whose heap_size is set (1, or 0 when the
 * host is out of memory); kqvm_mem_destroy releases it. Without
 * KQVM_HEAP_VALIDATE: nothing to create, 1. */
int kqvm_heap_starts_init(kqvm_mem_t* mem);
/* No object starts anywhere any more (a compaction is about to lay the
 * blocks out again). */
void kqvm_heap_starts_reset(kqvm_mem_t* mem);

/* Opt-in heap diagnostics, compiled only with -DKQVM_HEAP_VALIDATE (see
 * `make bin/kqvm_asan_compactstress`, and memory.c's own doc comment on them for
 * what each one catches that the ordinary builds cannot). */
#ifdef KQVM_HEAP_VALIDATE
void kqvm_heap_validate(kqvm_mem_t* mem, const char* where, size_t hint);
void kqvm_heap_check_payload(kqvm_mem_t* mem, size_t payload_offset, const char* where);
#endif

/* Allocates the whole flat buffer (heap_size + stack_size bytes) and
 * carves out HEAP then STACK inside it. DATA/POOL/BSS stay empty until
 * the loader populates them.
 */
int kqvm_mem_init(kqvm_mem_t* mem, size_t heap_size, size_t stack_size);
void kqvm_mem_destroy(kqvm_mem_t* mem);
/* The heap emptied for another use, its reservation and the pages it committed kept: every
 * object dropped (their native states finalized first), the allocator and the collector as
 * after kqvm_mem_init_shared. */
void kqvm_mem_heap_reset(kqvm_mem_t* mem);

/* Like kqvm_mem_init, but for an actor that shares `globals` for its
 * DATA/POOL/BSS instead of owning its own -- `globals` may be
 * NULL, in which case this behaves exactly like kqvm_mem_init (heap_base
 * = 0). When non-NULL, `heap_base` (and therefore `stack_base`/
 * `stack_top`) is offset by `globals->total_size`: the bytes
 * [0, heap_base) of this actor's OWN buffer are reserved, unused
 * padding, never read or written by anyone (every access in that range
 * redirects to `globals->buf` via kqvm_mem_ptr instead) -- reserving
 * them, rather than starting this actor's own heap at 0, is what keeps
 * every address's meaning unambiguous from its numeric value alone: an
 * address < heap_base can ONLY be a global, in ANY actor, ever.
 */
int kqvm_mem_init_shared(kqvm_mem_t* mem, const kqvm_globals_t* globals, size_t heap_size, size_t stack_size);

/* The arena is reserved, then committed as it is used (pal_mem_reserve /
 * pal_mem_commit -- a no-op on POSIX). Whoever lays an arena out
 * commits its fixed ranges -- [0, below_heap) and the stack -- once
 * stack_base/stack_top are set; the heap commits itself as it grows. Both
 * return 0 when the system is out of commit. */
int kqvm_mem_commit_fixed(kqvm_mem_t* mem, size_t below_heap);
int kqvm_mem_commit_heap(kqvm_mem_t* mem, size_t heap_end);

/* Resets every segregated free-list bucket to empty (KQVM_HEAP_FREE_NIL).
 * Called by kqvm_mem_init/kqvm_mem_init_shared and by the .kqx loader
 * (kqvm_load_kqx_bytes, which builds mem->heap_base/heap_size directly
 * rather than through either of those) -- anywhere a fresh kqvm_mem_t's
 * heap bookkeeping is set up from scratch.
 */
void kqvm_heap_free_lists_init(kqvm_mem_t* mem);

/* Marks [header_offset, header_offset + block_size) as one free block and
 * links it into its free list, without coalescing. For compaction's MOVE
 * (src/gc/compact.c), which rebuilds the lists from scratch: every gap it
 * leaves is bounded by live blocks, so there is nothing to coalesce with. */
void kqvm_heap_add_free_block(kqvm_mem_t* mem, size_t header_offset, uint32_t block_size);
/* Gives back to the system the pages inside each free block of at least
 * KQVM_HEAP_DISCARD_MIN bytes (pal_mem_discard), once per block: a heap that
 * grew then emptied keeps its free blocks, whose touched pages would stay
 * resident. Called after the mature, old and full
 * collections (gc/trace.c). Returns the bytes given back. */
size_t kqvm_heap_discard_free_pages(kqvm_mem_t* mem);

/* Free-list allocator: segregated-fit search over size-class
 * buckets (memory.c's own kqvm_heap_size_class), splitting a matching
 * block when its slack is worth keeping as its own free node; falls
 * back to bump-extending the heap's high-water mark when no free block
 * fits. Returns the byte offset of the object's PAYLOAD (i.e. just past
 * its header), or 0 on exhaustion (0 is never a valid payload offset --
 * the header itself always occupies bytes at or after the heap base).
 * `type_id` is stored in the header for the RTTI table to resolve and
 * must not be KQVM_HEAP_FREE_TYPE_ID, which marks a block as free.
 */
size_t kqvm_heap_alloc(kqvm_mem_t* mem, uint32_t type_id, size_t payload_size);
/* The block whose payload starts at `payload_offset` grown in place to hold `payload_size`
 * bytes, when it is the last block of the heap (its end is the bump frontier) and the heap
 * has room: 1, the new bytes zeroed (counted as a new block allocated, the old one freed); 0
 * otherwise (the caller
 * allocates another block). What `realloc` does at the top: an array that grows by appends,
 * with nothing allocated between, keeps one block instead of leaving each smaller one behind
 * (without it, 128 MB touched for a 64 MB array). */
int kqvm_heap_try_extend(kqvm_mem_t* mem, size_t payload_offset, size_t payload_size);
kqvm_obj_header_t* kqvm_heap_header(kqvm_mem_t* mem, size_t payload_offset);

/* Releases a live block back to the free list, coalescing with an
 * immediately-adjacent free neighbor on either side in O(1) (the
 * boundary-tag footer gives the backward-neighbor lookup). Does not
 * scrub the payload bytes. Not yet called by any GC (lands with mark &
 * sweep); exposed now so the allocator's own unit tests can exercise
 * free/split/coalesce directly.
 */
void kqvm_heap_free(kqvm_mem_t* mem, size_t payload_offset);

/* Attempts to enlarge a live block IN PLACE to hold `new_payload_size`,
 * by absorbing an immediately-following free neighbor (splitting its
 * remainder back onto the free list if there's slack left over).
 * Returns 1 and updates the header's `payload_size` on success, leaving
 * the object at the SAME address; returns 0 (no changes made) if there
 * is no adjacent free block or it isn't big enough, in which case the
 * caller must fall back to alloc + copy + free at a new address.
 */
int kqvm_heap_try_grow(kqvm_mem_t* mem, size_t payload_offset, size_t new_payload_size);

/* Resolves `addr` to a real byte pointer -- the ONE function any
 * dereference of an address that could plausibly be a global's must go
 * through, instead of `mem->buf + addr` directly. Redirects
 * to `mem->globals->buf + addr` when `mem->globals` is set AND `addr`
 * falls below `mem->globals->total_size`; otherwise returns
 * `mem->buf + addr`. A pure pass-through (identical
 * to `mem->buf + addr`) whenever `mem->globals` is NULL -- the root and
 * every existing call site/test, unchanged. Heap/stack-internal code
 * (the allocator, GC sweep, array/string/class content once an object's
 * OWN address is already known to be a heap address) never needs this:
 * only code resolving a MEM operand's address generically -- where
 * local/global/heap are all still possible -- does.
 */
uint8_t* kqvm_mem_ptr(kqvm_mem_t* mem, uint64_t addr);

/* The bytes of the object at `addr`, wherever it lives: an address below `heap_base` is shared
 * by every actor -- a pool string, a `.kqd` global, a frozen value -- and lies in the globals'
 * buffer, any other in this arena. The root owns that range in its own buffer (`globals` NULL).
 * A reader of an object it did not allocate (an element, a field, a string, a map's entries)
 * resolves the object's address through it once, then reads at offsets from the pointer. */
#if defined(__GNUC__) || defined(__clang__)
#define KQVM_UNLIKELY(x) __builtin_expect(!!(x), 0)
#else
#define KQVM_UNLIKELY(x) (x)
#endif
static inline uint8_t* kqvm_obj_at(const kqvm_mem_t* mem, uint64_t addr) {
    if (KQVM_UNLIKELY(addr < (uint64_t)mem->shared_below)) {
        return mem->globals->buf + addr;
    }
    return mem->buf + addr;
}

/* The buffer the object at `addr` lives in, to read it at `base + address`: an object and what
 * it holds are frozen together or not at all, so a reader that walks a structure (a map's
 * index and entries) resolves it once, from its root. */
static inline uint8_t* kqvm_obj_base(const kqvm_mem_t* mem, uint64_t addr) {
    if (KQVM_UNLIKELY(addr < (uint64_t)mem->shared_below)) {
        return mem->globals->buf;
    }
    return mem->buf;
}

/* Coarse lock/unlock around ONE access to `addr` -- the "correct first"
 * choice matching every other lock in this VM (vm/dev 2.6): one
 * mutex (`kqvm_globals_t.mutex`) for the WHOLE shared-globals region, not
 * fine-grained per-byte/per-variable locking. A no-op whenever `addr`
 * isn't actually a global (`mem->globals == NULL` -- no shared globals
 * configured at all, every existing test/root-only program -- or `addr
 * >= mem->globals->total_size` -- a private-heap/stack address, the
 * overwhelming majority of memory traffic) or `mem->globals->mutex ==
 * NULL` (constructed without one -- existing hand-built `kqvm_globals_t`
 * tests that never exercise real concurrency; NULL-safe like every other
 * lock in this codebase). Must be called in matching (addr) pairs around
 * exactly the access(es) at that address -- see kqvm_mem_ptr's own call
 * sites in cpu.c for the pattern, and INC_MEM/DEC_MEM's handlers for the
 * one case (read-modify-write) where a SINGLE pair spans both the read
 * and the write instead of two separate pairs, closing the lost-update
 * race a "safe from tearing, but not from interleaving" pair-per-access
 * scheme would still leave open for that specific opcode family. Never
 * call this with two DIFFERENT addresses live at once (e.g. MOV_MEM_MEM,
 * one address at a time, fully unlocked in between) -- the mutex is not
 * recursive.
 */
void kqvm_mem_global_lock(kqvm_mem_t* mem, uint64_t addr);
void kqvm_mem_global_unlock(kqvm_mem_t* mem, uint64_t addr);

/* Exact check: is `addr` exactly the start of some LIVE allocation's
 * payload, and if so what type is it? `addr - header size` must lie
 * inside the used heap and be KQVM_HEAP_ALIGN-aligned relative to
 * heap_base, and an allocated block must start there: the object-start
 * table says so in a validation build (KQVM_HEAP_VALIDATE), a walk of the
 * blocks otherwise -- linear in the number of blocks. The header is then
 * checked against a corrupted heap (not KQVM_HEAP_FREE_TYPE_ID,
 * `block_size` non-zero and within the used heap, footer repeating it).
 * For a caller holding an UNTRUSTED word: the collector's conservative
 * fallback, the debugger (dap_server.c), reflection on a bare `address`.
 * A caller holding a typed reference uses kqvm_heap_object_type_at below.
 */
int kqvm_heap_resolve_object_type(kqvm_mem_t* mem, uint64_t addr, kqvm_type_id_t* out_type);
/* The same answer for a word nobody vouches for, by an exact walk of the
 * heap's blocks from heap_base (O(blocks)): what kqvm_heap_resolve_object_type
 * does without the table. For the debugger, reflection on a
 * bare `address`, the collector's stack-walk fallback. */
int kqvm_heap_find_object_type_slow(kqvm_mem_t* mem, uint64_t addr, kqvm_type_id_t* out_type);

/* The type of the object whose payload starts at `addr`, from its header:
 * bounds, alignment and a free-block check only, no object-start table.
 * For an address the caller KNOWS is an object start -- a typed reference
 * (R2: every memory operand carries its storage type). */
int kqvm_heap_object_type_at(kqvm_mem_t* mem, uint64_t addr, kqvm_type_id_t* out_type);

/* The object a CLASS reference designates: `addr` itself when it is an object
 * start, else -- model B of multiple inheritance (rtti.h, KQVM_HIDDEN_WORD) --
 * the start the hidden word at `addr` points back to, when `addr` is a view of
 * the object as one of its later bases. 0 when it is neither. The collector,
 * the compactor, the actor copy and the frame-register VM's type tests go
 * through it; a non-view reference costs the header check it always did. */
int kqvm_heap_object_start(kqvm_mem_t* mem, uint64_t addr, uint64_t* out_start);

/* Stack slot codec. A slot is self-describing: its type tag first (KQVM_SLOT_TAG_BYTES),
 * then the tag's primitive value bytes, zero-padded to
 * kqvm_primitive_slot_size(tag). Composite (>=0x100) values are not yet
 * supported here (lands with the RTTI table).
 */
/* Stack-slot codec, inline: out of line, one call per slot pushed/popped
 * was ~40% of a call-heavy profile. See the definitions right below and kqvm_val_decode in types.h. */

/* Push decrements sp by the value's slot size and writes it there,
 * returning the new sp. Pop reads at *sp, advances *sp past the slot,
 * and returns the value. Both operate on absolute byte offsets into
 * mem->buf: the stack is offset-addressed, not pointer-addressed.
 */

static inline void kqvm_slot_encode(uint8_t* dst, kqvm_val_t v) {
    size_t slot_size = kqvm_primitive_slot_size(v.tag);
    uint32_t tag = (uint32_t)v.tag;
#if KQVM_HOST_LITTLE_ENDIAN
    /* A primitive slot is written with one or two fixed-width stores
     * instead of memset + variable memcpy (which become real
     * memset/memmove calls, ~10% of a call-heavy profile).
     * Slot layout [4-byte tag][value][zero padding to 4], sizes 4/8/12
     * only; the union's low `width` bytes ARE the value bytes on a
     * little-endian host (the float members alias u64's low bytes), so
     * masking u64 to the width and shifting it past the tag yields
     * exactly what kqvm_val_encode + zero padding writes. */
    if (v.tag < KQVM_USER_TYPE_ID_START && v.tag != KQVM_TYPE_STR_VALUE) {
        size_t width = kqvm_primitive_size(v.tag);
        if (slot_size == KQVM_SLOT_TAG_BYTES) {
            memcpy(dst, &tag, 4);
            return;
        }
        if (slot_size == 8) {
            uint64_t mask = (width == 1) ? 0xFFu : (width == 2) ? 0xFFFFu : 0xFFFFFFFFu;
            uint64_t word = (uint64_t)tag | ((v.as.u64 & mask) << 32);
            memcpy(dst, &word, 8);
            return;
        }
        if (slot_size == 12) {
            memcpy(dst, &tag, 4);
            memcpy(dst + 4, &v.as.u64, 8);
            return;
        }
    }
#endif
    memset(dst, 0, slot_size);
    dst[0] = (uint8_t)(tag & 0xFF);
    dst[1] = (uint8_t)((tag >> 8) & 0xFF);
    dst[2] = (uint8_t)((tag >> 16) & 0xFF);
    dst[3] = (uint8_t)((tag >> 24) & 0xFF);
    kqvm_val_encode(v, dst + KQVM_SLOT_TAG_BYTES);
}

/* Writes the tag of a slot at `dst`. */
static inline void kqvm_slot_put_tag(uint8_t* dst, kqvm_type_id_t t) {
    uint32_t x = (uint32_t)t;
    dst[0] = (uint8_t)(x & 0xFF);
    dst[1] = (uint8_t)((x >> 8) & 0xFF);
    dst[2] = (uint8_t)((x >> 16) & 0xFF);
    dst[3] = (uint8_t)((x >> 24) & 0xFF);
}

/* The tag of the slot at `src`. */
static inline kqvm_type_id_t kqvm_slot_tag(const uint8_t* src) {
    return (kqvm_type_id_t)((uint32_t)src[0] | ((uint32_t)src[1] << 8) | ((uint32_t)src[2] << 16) |
                           ((uint32_t)src[3] << 24));
}

static inline kqvm_val_t kqvm_slot_decode(const uint8_t* src) {
    return kqvm_val_decode(kqvm_slot_tag(src), src + KQVM_SLOT_TAG_BYTES);
}


static inline size_t kqvm_stack_push(kqvm_mem_t* mem, size_t sp, kqvm_val_t v) {
    size_t slot_size = kqvm_primitive_slot_size(v.tag);
    size_t new_sp = sp - slot_size;
    kqvm_slot_encode(mem->buf + new_sp, v);
    KQVM_MEM_ACCESS_HOOK(mem, new_sp, slot_size, 1);
    return new_sp;
}

static inline kqvm_val_t kqvm_stack_pop(kqvm_mem_t* mem, size_t* sp) {
    kqvm_val_t v = kqvm_slot_decode(mem->buf + *sp);
    size_t slot_size = kqvm_primitive_slot_size(v.tag);
    KQVM_MEM_ACCESS_HOOK(mem, *sp, slot_size, 0);
    *sp += slot_size;
    return v;
}


#endif /* KQVM_MEMORY_H */
