/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* The frozen region: the values `freeze` copies once and every actor of the process then
 * reads in place, without a copy.
 *
 * Where: [base, base + size) of the root's buffer, reserved by the .kqx loader after the `.kqd`
 * region and before the heap. Below heap_base, an address there is shared like a global: an
 * actor reads it through kqvm_obj_at (memory.h), the collector and the compaction leave it alone.
 *
 * How: cut in blocks from the start. One `freeze` writes one block -- whole pages, committed
 * as it opens --, then seals it read-only: a write to it kills the process. The region keeps
 * the table of its blocks, which a later release by grace period walks; nothing is released
 * today. Its own mutex guards the table and the bump pointer: freezing is rare.
 *
 * Bounded by `kqvm --frozen-size` (KQVM_FROZEN_DEFAULT_REGION_SIZE): a block that does not fit
 * is refused, and `freeze` raises FrozenException naming the option. */
#ifndef KQVM_FROZEN_H
#define KQVM_FROZEN_H

#include <stddef.h>
#include <stdint.h>

#include "kqvm/pal.h"
#if defined(_MSC_VER)
#include <intrin.h>
#endif
#include "kqvm/types.h"

/* The process's region (one per process: the root's), for the places that hold a value in transit
 * without a CPU at hand; NULL before the program is loaded and after it ends. */
struct kqvm_frozen_region;
void kqvm_frozen_set_process_region(struct kqvm_frozen_region* region);
struct kqvm_frozen_region* kqvm_frozen_process_region(void);

/* The size the next program's region is reserved with (`kqvm --frozen-size`); process-global,
 * set before the program is loaded, as the `.kqd` region's. */
size_t kqvm_frozen_region_size(void);
void kqvm_frozen_set_region_size(size_t size);

/* The share of the region the blocks frozen for messages from other nodes may hold while they live,
 * in percent of its size (`kqvm --frozen-remote-share`, 25 by default); process-global, set before
 * the region is made. */
unsigned kqvm_frozen_remote_share(void);
void kqvm_frozen_set_remote_share(unsigned percent);

typedef struct kqvm_frozen_block {
    uint64_t start;     /* its address, a page boundary */
    uint64_t size;      /* whole pages */
    int sealed;         /* read-only since its value was written */
    uint32_t* refs;     /* the older blocks its value reaches (a table republished holds the
                         * values of the one before it), noted by the copy that froze it */
    uint32_t ref_count;
    uint64_t born;      /* the epoch it was opened in: a cycle releases only older blocks */
    int released;       /* its pages given back, its entry free for another block */
    int remote;         /* frozen for a message from another node: counted in the remote share */
    uint32_t* types;    /* the types imported at run time its value holds (rtti.h, the census): a block
                         * a cycle keeps keeps them */
    uint32_t type_count;
} kqvm_frozen_block_t;

/* A free range of the region, pages a released block gave back. */
typedef struct kqvm_frozen_range {
    uint64_t start;
    uint64_t size;
} kqvm_frozen_range_t;

typedef struct kqvm_frozen_region {
    uint8_t* buf;       /* the root's buffer: addresses are offsets into it */
    uint64_t base;      /* the region's first address */
    uint64_t size;      /* its reserved size; 0: no region */
    uint64_t used;      /* the next block starts at base + used */
    size_t page;        /* pal_mem_page_size() */
    pal_mutex_t* mutex;
    kqvm_frozen_block_t* blocks;
    size_t block_count;
    size_t block_capacity;
    /* Read without the mutex, by every collection and every copy, so in arrays that never move,
     * sized for the most blocks the region can hold (a block is at least a page): */
    uint32_t* page_block;   /* per page: its block's index + 1, 0 for none */
    uint64_t* reached;      /* per block: the last epoch a collection or a copy reached it */
    uint32_t* held;         /* per block: the places outside every heap that hold a value of it --
                             * a value in transit (a transfer, or a frozen value posted as it is) */
    size_t page_count;
    uint64_t epoch;         /* the current epoch of the lazy release, from 1 */
    /* The census of the types imported at run time (rtti.h): the type table the blocks' types are
     * noted in, and the epoch of the last cycle that ended -- every CPU of it reported, the types
     * its kept blocks hold noted -- read by the reclaim of an unloaded library's entries
     * (dynlib_load.c) through kqvm_frozen_census_done. */
    const struct kqvm_rtti_table* rtti;
    uint64_t census_done;
    /* The release (frozen_release in frozen.c), all under the mutex: the CPUs that must report
     * (the root and every actor alive), by serial; the cycle in progress -- its epoch and the
     * serials of the CPUs alive when it began, each to report a full collection of that epoch
     * or to be gone --; the bytes opened since the last cycle began; the free ranges and the
     * block entries released, taken first by the next blocks. */
    struct kqvm_mem** cpus;
    uint64_t* cpu_serials;
    uint64_t* cpu_actor_ids;    /* the actor's id, KQVM_ACTOR_ROOT_ID for the root */
    size_t cpu_count;
    size_t cpu_capacity;
    uint64_t next_serial;
    int cycle_active;
    uint64_t cycle_epoch;
    uint64_t* cycle_serials;
    size_t cycle_count;
    uint64_t opened_since_cycle;
    kqvm_frozen_range_t* free_ranges;
    size_t free_range_count;
    size_t free_range_capacity;
    size_t* free_entries;
    size_t free_entry_count;
    uint64_t released_blocks;   /* how many blocks the cycles gave back, in all */
    /* The helper (rt_frozen.c): a thread woken when a cycle begins, that asks each CPU the cycle
     * waits for to collect -- out of every collection, so that it may take the actors' locks. */
    void* registry;             /* the actors' registry (kqvm_actor_registry_t) */
    pal_cond_t* helper_cond;
    pal_thread_t* helper;
    int helper_stop;
    int requests_pending;
    uint64_t live_bytes;        /* the pages of the blocks not released */
    uint64_t remote_limit;      /* the most bytes the remote blocks alive may hold (the share) */
    uint64_t remote_bytes;      /* the pages of the remote blocks not released */
} kqvm_frozen_region_t;

/* Sets up a region over [base, base + size) of `buf` (reserved, not committed). 1, or 0 when
 * its mutex cannot be created. A size of 0 makes an empty region every block is refused by. */
int kqvm_frozen_region_init(kqvm_frozen_region_t* region, uint8_t* buf, uint64_t base, uint64_t size);
void kqvm_frozen_region_destroy(kqvm_frozen_region_t* region);

/* Opens a block of at least `bytes`, committed and writable: its address, and its index in
 * `*out_index`; 0 when the region has no room left (or the system no commit). */
uint64_t kqvm_frozen_block_open(kqvm_frozen_region_t* region, size_t bytes, size_t* out_index);

/* The same for a value frozen again as a message from another node brings it: the block counts in
 * the remote share. 0 when the share or the region has no room left; `*share_full` says which (1:
 * the share). */
uint64_t kqvm_frozen_block_open_remote(kqvm_frozen_region_t* region, size_t bytes, size_t* out_index, int* share_full);

/* Seals the block `index` read-only once its value is written. 1, or 0 when the system refuses. */
int kqvm_frozen_block_seal(kqvm_frozen_region_t* region, size_t index);

/* What `freeze` gave: the frozen value, or why there is none (FrozenException). */
typedef enum kqvm_frozen_status {
    KQVM_FROZEN_OK = 0,
    KQVM_FROZEN_REFUSED,     /* the value holds what cannot be frozen: `why` says what and where */
    KQVM_FROZEN_FULL,        /* no room left in the region (kqvm --frozen-size) */
    KQVM_FROZEN_SHARE_FULL,  /* no room left in the share of the messages from other nodes
                             * (kqvm --frozen-remote-share) */
    KQVM_FROZEN_NO_MEMORY    /* the system gave no memory for the copy */
} kqvm_frozen_status_t;

/* Freezes `v` (rt_frozen.c): a reference into the CPU's heap is copied into a new sealed block,
 * the copy in `*out`; a number, a bool, a pool string or a value already frozen is `*out` as it
 * is. Not OK: `*out` is `v`, and `why` says what was refused. */
struct kqvm_cpu;
kqvm_frozen_status_t kqvm_frozen_value(struct kqvm_cpu* cpu, kqvm_val_t v, kqvm_val_t* out, char* why, size_t why_size);

/* Whether `addr` lies in the region. */
static inline int kqvm_frozen_contains(const kqvm_frozen_region_t* region, uint64_t addr) {
    return region != NULL && addr >= region->base && addr - region->base < region->size;
}

/* The index of the block `addr` lies in, -1 for none. No lock: a block's pages are entered
 * before its value's address is given to anyone. */
static inline int64_t kqvm_frozen_block_index(const kqvm_frozen_region_t* region, uint64_t addr) {
    if (!kqvm_frozen_contains(region, addr) || region->page_block == NULL) {
        return -1;
    }
    size_t page = (size_t)((addr - region->base) / region->page);
#if defined(_MSC_VER)
    uint32_t entry = *(volatile const uint32_t*)&region->page_block[page];
#else
    uint32_t entry = __atomic_load_n(&region->page_block[page], __ATOMIC_RELAXED);
#endif
    return (int64_t)entry - 1;
}

/* A collection or a copy reached the frozen value at `addr`: its block is held in the current
 * epoch. Nothing when `addr` is not in a block. */
static inline void kqvm_frozen_note_reached(kqvm_frozen_region_t* region, uint64_t addr) {
    int64_t index = kqvm_frozen_block_index(region, addr);
    if (index < 0) {
        return;
    }
#if defined(_MSC_VER)
    *(volatile uint64_t*)&region->reached[index] = *(volatile const uint64_t*)&region->epoch;
#else
    __atomic_store_n(&region->reached[index], __atomic_load_n(&region->epoch, __ATOMIC_RELAXED), __ATOMIC_RELAXED);
#endif
}

/* A place outside every heap takes (`delta` 1) or lets go of (-1) the frozen value at `addr`:
 * its block is held meanwhile, whatever the collections reach. Nothing when `addr` is not in a
 * block. */
/* The current epoch of the release (0 without a region): an unloaded library's range is retired in it. */
static inline uint64_t kqvm_frozen_epoch_now(const kqvm_frozen_region_t* region) {
    if (region == NULL || region->size == 0) {
        return 0;
    }
#if defined(_MSC_VER)
    return *(volatile const uint64_t*)&region->epoch;
#else
    return __atomic_load_n(&region->epoch, __ATOMIC_SEQ_CST);
#endif
}

/* The epoch a copy notes the types it makes in (rtti.h, kqvm_rtti_census_note): the current one's low
 * 32 bits; 0 without a region (no release cycle, nothing noted). */
static inline uint32_t kqvm_frozen_census_epoch(const kqvm_frozen_region_t* region) {
    if (region == NULL || region->size == 0) {
        return 0;
    }
#if defined(_MSC_VER)
    return (uint32_t)*(volatile const uint64_t*)&region->epoch;
#else
    return (uint32_t)__atomic_load_n(&region->epoch, __ATOMIC_RELAXED);
#endif
}

static inline void kqvm_frozen_hold(kqvm_frozen_region_t* region, uint64_t addr, int delta) {
    int64_t index = kqvm_frozen_block_index(region, addr);
    if (index < 0) {
        return;
    }
#if defined(_MSC_VER)
    if (delta > 0) {
        (void)_InterlockedIncrement((volatile long*)&region->held[index]);
    } else {
        (void)_InterlockedDecrement((volatile long*)&region->held[index]);
    }
#else
    if (delta > 0) {
        (void)__atomic_add_fetch(&region->held[index], 1u, __ATOMIC_SEQ_CST);
    } else {
        (void)__atomic_sub_fetch(&region->held[index], 1u, __ATOMIC_SEQ_CST);
    }
#endif
}

/* Records that the block `index` reaches the blocks of the `count` addresses `refs` (its value
 * holds frozen values of older blocks). 1, or 0 out of memory. */
int kqvm_frozen_block_set_refs(kqvm_frozen_region_t* region, size_t index, const uint64_t* refs, size_t count);
/* Records the types imported at run time that the objects of the block `index` carry (its view as a heap,
 * `mem`, walked once at the freeze), typed by `rtti`: a cycle that keeps the block notes them reached
 * (the census, rtti.h). 1, or 0 out of memory. */
struct kqvm_mem;
int kqvm_frozen_block_set_types(kqvm_frozen_region_t* region, size_t index, const struct kqvm_mem* mem,
                                const struct kqvm_rtti_table* rtti);
/* The epoch of the last release cycle that ended (0: none yet), its census complete: an entry of an
 * unloaded library retired before it, which it did not reach, is no value's type any more. */
uint64_t kqvm_frozen_census_done(kqvm_frozen_region_t* region);
/* Begins a release cycle now unless one runs (the reclaim of an unloaded library's entries wants a
 * census): every CPU alive is asked for a full collection. */
void kqvm_frozen_request_cycle(kqvm_frozen_region_t* region);

/* How many blocks the region holds (not released), how many were reached in the current
 * epoch, how many references from a block to an older one, how many blocks a place outside
 * every heap still holds, and how many the cycles released (`KQVM_FROZEN_REPORT=1` prints them
 * at exit). */
void kqvm_frozen_counts(kqvm_frozen_region_t* region, size_t* blocks, size_t* reached, size_t* refs, size_t* held,
                       size_t* released);

/* The release of the blocks no one holds any more. A cycle begins once enough bytes were opened
 * since the last one (KQVM_FROZEN_CYCLE_BYTES, 1 MiB by default; 0: at every full collection):
 * the epoch advances, and each CPU then alive reports a full collection of the new epoch, whose
 * marker notes the blocks it reaches. When every one of them has reported or is gone, a block
 * older than the cycle that no collection and no copy reached in it, that nothing in transit
 * holds, and that no block so kept reaches, is released: its pages writable again, given back
 * to the system, and taken by the next blocks.
 *
 * A CPU joins when it starts (the root, an actor) and leaves once it holds nothing any more
 * (its heap given back); a full collection is bracketed by begins/ends. */
struct kqvm_mem;
void kqvm_frozen_cpu_join(kqvm_frozen_region_t* region, struct kqvm_mem* mem, uint64_t actor_id);
void kqvm_frozen_cpu_leave(kqvm_frozen_region_t* region, struct kqvm_mem* mem);
uint64_t kqvm_frozen_collection_begins(kqvm_frozen_region_t* region);
void kqvm_frozen_collection_ends(kqvm_frozen_region_t* region, struct kqvm_mem* mem, uint64_t epoch);

/* The CPUs a cycle waits for and that have not reported: their actor ids, at most `cap`, each
 * CPU's frozen_collect_wanted set. The helper's (rt_frozen.c), under the region's mutex. */
size_t kqvm_frozen_cycle_laggards(kqvm_frozen_region_t* region, uint64_t* ids, size_t cap);

/* The helper (rt_frozen.c): started with the program, stopped at its end. When a cycle begins it
 * asks each CPU the cycle waits for to run a full collection: an actor at rest by a lifecycle
 * message (KQVM_ACTOR_COLLECT_MARKER), a CPU in a wait by waking it. */
struct kqvm_actor_registry;
int kqvm_frozen_helper_start(kqvm_frozen_region_t* region, struct kqvm_actor_registry* registry);
void kqvm_frozen_helper_stop(kqvm_frozen_region_t* region);
/* The root's waits (kqvm_actor_registry_t.wait_collect): whether a cycle waits for the CPU `arg`,
 * and its full collection then. */
int kqvm_frozen_wait_collect_wanted(void* arg);
void kqvm_frozen_wait_collect(void* arg);

#endif
