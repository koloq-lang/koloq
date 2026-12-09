/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
#include "kqvm/memory.h"

#include <stdlib.h>
#include <string.h>
#if defined(_MSC_VER)
#include <intrin.h> /* _BitScanForward64 */
#endif

#include "kqvm/debug.h"
#include "kqvm/frozen.h"
#include "kqvm/pal.h"

/* The arena is reserved, then committed as it is used (pal.h): the
 * stack and anything below the heap at once, the heap one chunk at a time as
 * its high-water mark rises (kqvm_mem_commit_heap). A no-op on POSIX, where
 * the system over-commits; on Windows, what keeps an untouched
 * `--heap-size` -- per actor -- from being charged against RAM + page file. */
#define KQVM_MEM_COMMIT_CHUNK ((size_t)1 << 20)

/* Commits the arena's ranges that are used from the start: [0, below_heap)
 * (a program's globals; 0 for an actor, whose globals live elsewhere) and the
 * stack. 0 when the system is out of commit. */
int kqvm_mem_commit_fixed(kqvm_mem_t* mem, size_t below_heap) {
    return pal_mem_commit(mem->buf, 0, below_heap) &&
           pal_mem_commit(mem->buf, mem->stack_base, mem->stack_top - mem->stack_base);
}

int kqvm_mem_commit_heap(kqvm_mem_t* mem, size_t heap_end) {
    if (heap_end <= mem->heap_committed) {
        return 1;
    }
    size_t want = (heap_end + KQVM_MEM_COMMIT_CHUNK - 1) / KQVM_MEM_COMMIT_CHUNK * KQVM_MEM_COMMIT_CHUNK;
    if (want > mem->heap_size) {
        want = mem->heap_size;
    }
    if (!pal_mem_commit(mem->buf, mem->heap_base + mem->heap_committed, want - mem->heap_committed)) {
        return 0;
    }
    mem->heap_committed = want;
    return 1;
}

int kqvm_mem_init(kqvm_mem_t* mem, size_t heap_size, size_t stack_size) {
    memset(mem, 0, sizeof(*mem));

    size_t total = heap_size + stack_size;
    mem->buf = (uint8_t*)pal_mem_reserve(total); /* lazily zeroed, see pal.h */
    if (mem->buf == NULL) {
        return 0;
    }
    mem->size = total;

    /* DATA/POOL/BSS stay zero-sized until the loader lands. */
    mem->heap_base = 0;
    mem->heap_size = heap_size;
    mem->heap_used = 0;
    mem->heap_committed = 0;
    kqvm_heap_free_lists_init(mem);
    kqvm_gc_init(&mem->gc);

    mem->stack_base = heap_size;
    mem->stack_top = heap_size + stack_size;

    if (!kqvm_mem_commit_fixed(mem, 0) || !kqvm_heap_starts_init(mem)) {
        kqvm_mem_destroy(mem);
        return 0;
    }
    return 1;
}

int kqvm_mem_init_shared(kqvm_mem_t* mem, const kqvm_globals_t* globals, size_t heap_size, size_t stack_size) {
    memset(mem, 0, sizeof(*mem));

    size_t heap_base = (globals != NULL) ? globals->total_size : 0;
    size_t total = heap_base + heap_size + stack_size;
    /* Only the heap and the stack are reserved: [0, heap_base) is the shared range, in
     * `globals->buf` (kqvm_mem_ptr, kqvm_obj_at), and an actor reserving it too cost every actor
     * the globals and the frozen region in address space. `buf` is the reservation moved back by
     * heap_base (computed on integers: it points outside the reservation), so an address means
     * the same in every arena; a direct access below heap_base faults instead of reading zeros.
     * This actor's own DATA/POOL/BSS fields stay at their memset zero. */
    uint8_t* arena = (uint8_t*)pal_mem_reserve(heap_size + stack_size); /* lazily zeroed, see pal.h */
    if (arena == NULL) {
        return 0;
    }
    mem->buf = (uint8_t*)((uintptr_t)arena - (uintptr_t)heap_base);
    mem->unreserved_below = heap_base;
    mem->size = total;
    mem->globals = globals;

    mem->heap_base = heap_base;
    mem->heap_size = heap_size;
    mem->shared_below = (globals != NULL) ? heap_base : 0;   /* below it, the globals' buffer (kqvm_obj_at) */
    mem->heap_used = 0;
    mem->heap_committed = 0;
    kqvm_heap_free_lists_init(mem);
    kqvm_gc_init(&mem->gc);

    mem->stack_base = heap_base + heap_size;
    mem->stack_top = heap_base + heap_size + stack_size;

    if (!kqvm_mem_commit_fixed(mem, 0) || !kqvm_heap_starts_init(mem)) {
        kqvm_mem_destroy(mem);
        return 0;
    }
    return 1;
}

uint8_t* kqvm_mem_ptr(kqvm_mem_t* mem, uint64_t addr) {
    if (mem->globals != NULL && addr < (uint64_t)mem->globals->total_size) {
        return mem->globals->buf + addr;
    }
    return mem->buf + addr;
}

/* Same predicate kqvm_mem_ptr itself branches on -- kept as one place so
 * kqvm_mem_global_lock/_unlock can't disagree with each other (or with
 * kqvm_mem_ptr) about which addresses are global.
 */
static int kqvm_mem_addr_is_global(const kqvm_mem_t* mem, uint64_t addr) {
    /* the frozen region is inside [0, total_size) but never changes: no lock */
    return mem->globals != NULL && addr < (uint64_t)mem->globals->total_size &&
           !kqvm_frozen_contains(mem->globals->frozen, addr);
}

void kqvm_mem_global_lock(kqvm_mem_t* mem, uint64_t addr) {
    if (kqvm_mem_addr_is_global(mem, addr) && mem->globals->mutex != NULL) {
        pal_mutex_lock(mem->globals->mutex);
    }
}

void kqvm_mem_global_unlock(kqvm_mem_t* mem, uint64_t addr) {
    if (kqvm_mem_addr_is_global(mem, addr) && mem->globals->mutex != NULL) {
        pal_mutex_unlock(mem->globals->mutex);
    }
}

void kqvm_mem_heap_reset(kqvm_mem_t* mem) {
    kqvm_gc_final_all(&mem->gc);
    uint64_t* remembered = mem->gc.remembered;
    uint32_t remembered_cap = mem->gc.remembered_cap;
    uint64_t* mark_stack = mem->gc.mark_stack;
    uint32_t mark_cap = mem->gc.mark_cap;
    kqvm_gc_init(&mem->gc);
    mem->gc.remembered = remembered;
    mem->gc.remembered_cap = remembered_cap;
    mem->gc.mark_stack = mark_stack;
    mem->gc.mark_cap = mark_cap;
    mem->heap_used = 0;
    kqvm_heap_free_lists_init(mem);
#ifdef KQVM_HEAP_VALIDATE
    if (mem->block_starts != NULL) {
        memset(mem->block_starts, 0, mem->block_starts_size);
    }
#endif
}

void kqvm_mem_destroy(kqvm_mem_t* mem) {
    kqvm_gc_final_all(&mem->gc);   /* the native states the heap's objects owned */
    if (mem->buf != NULL) {
        pal_mem_release(mem->buf + mem->unreserved_below, mem->size - mem->unreserved_below);
    }
    free(mem->gc.remembered);
    mem->gc.remembered = NULL;
    free(mem->gc.mark_stack);
    mem->gc.mark_stack = NULL;
    mem->gc.mark_count = mem->gc.mark_cap = 0;
    mem->gc.remembered_count = mem->gc.remembered_cap = 0;
#ifdef KQVM_HEAP_VALIDATE
    if (mem->block_starts != NULL) {
        pal_mem_release(mem->block_starts, mem->block_starts_size);
    }
#endif
    memset(mem, 0, sizeof(*mem));
}

/* ---- Free-list allocator -------------------------------------------------
 * First-fit intrusive free list over a block layout of
 * [header][payload capacity][4-byte footer]. The footer is a copy of
 * `block_size`, written for EVERY block (free or live), so kqvm_heap_free
 * can always find the immediately-preceding block's header in O(1) for
 * backward coalescing regardless of whether that neighbor happens to be
 * free. A free block's payload area holds this allocator's own
 * next/prev links (kqvm_free_link_t) instead of object data -- it never
 * holds fewer than KQVM_HEAP_MIN_BLOCK_SIZE total bytes, specifically so
 * there's always room for those two links once a block is freed.
 */

#define KQVM_HEAP_HEADER_SIZE ((uint32_t)sizeof(kqvm_obj_header_t)) /* 16 */
#define KQVM_HEAP_FOOTER_SIZE ((uint32_t)sizeof(uint32_t))         /* 4 */
/* 16, not 8, and NOT an arbitrary choice: it must be at least
 * KQVM_HEAP_HEADER_SIZE, or every live block gets a shadow that the
 * conservative stack scan cannot tell apart from a real object.
 *
 * kqvm_heap_resolve_object_type validates a candidate object address by
 * taking `addr - KQVM_HEAP_HEADER_SIZE` as a header offset and requiring it
 * to be block-aligned. With an 8-byte alignment and a 16-byte header, a
 * real block at H means `H - 8` is ALSO a legally-aligned header offset,
 * so the address `H + 8` looks exactly as valid as the real `H + 16` --
 * one bogus candidate per block, everywhere, structurally. Nothing rejects
 * it but the footer check, which reads whatever bytes happen to sit at
 * `H - 8 + block_size - 4`; sooner or later they agree by chance, the GC
 * marks the shadow, and `h->mark = 1` lands at `H - 8 + 13` = `H + 5` --
 * the second byte of the REAL block's block_size. Observed as 40 turning
 * into 296 while the footer still said 40 (110_gc_class_array_compaction
 * under bin/kqvm_gcstress, candidate 0x364C against the block at 0x3644).
 *
 * At 16 the shadow cannot exist: every real block start is 16-aligned and
 * `H - 8` is not. A 16-aligned position INSIDE a block whose bytes happen
 * to form a plausible header with a matching footer remained, and it did
 * happen: the object-start table below is what rejects it.
 *
 * Costs at most 8 bytes of padding per block; KQVM_HEAP_MIN_BLOCK_SIZE is
 * already a multiple of 16.
 */
#ifdef KQVM_HEAP_VALIDATE
#include <stdio.h>
#endif

/* ---- Object-start table ----------------------------------------------------
 * The collector's conservative scan hands kqvm_heap_resolve_object_type any
 * word found on the stack, and an "ambiguous" slot may hold any address. A
 * header and its footer agreeing is NOT proof that an object starts there:
 * an array's own data can read as one. A syntax tree's `columns`
 * (array<int32>) held three nodes in a row at column 12; read as a header
 * 4 bytes before the first, that is `block_size` 12 with the footer 12 found
 * at +8 -- a match -- and the collector's `mark = 1` landed on the second
 * byte of the third value, which became 268. One stack word pointing there
 * was enough, and whether one did depended on the length of the program's
 * argument.
 *
 * So the heap records where its objects start, one bit per KQVM_HEAP_ALIGN
 * bytes -- every block starts on that grid: set when a block is allocated,
 * cleared when it is freed, rewritten by a compaction. The lookup is exact
 * and still O(1); the table costs 1/128 of the heap, reserved apart from
 * the arena so that no program address reaches it.
 */
int kqvm_heap_starts_init(kqvm_mem_t* mem) {
#ifndef KQVM_HEAP_VALIDATE
    (void)mem;
    return 1; /* no table in the shipped VM */
#else
    size_t size = (mem->heap_size / KQVM_HEAP_ALIGN + 7) / 8 + 1;
    mem->block_starts = (uint8_t*)pal_mem_reserve(size); /* zeroed, see pal.h */
    if (mem->block_starts == NULL) {
        return 0;
    }
    mem->block_starts_size = size;
    if (!pal_mem_commit(mem->block_starts, 0, size)) {
        pal_mem_release(mem->block_starts, size);
        mem->block_starts = NULL;
        mem->block_starts_size = 0;
        return 0;
    }
    return 1;
#endif
}

/* The exact answer by walking the blocks: `addr` is an object start iff the
 * walk lands exactly on its header. Linear in the number of blocks -- the
 * cost of asking about a word nobody vouches for, paid only by the debugger,
 * reflection on a bare `address` and the collector's stack-walk fallback
 * only. kqvm_heap_resolve_object_type's own checks precede it. */
static kqvm_obj_header_t* kqvm_heap_header_at(kqvm_mem_t* mem, size_t header_offset);

int kqvm_heap_find_object_type_slow(kqvm_mem_t* mem, uint64_t addr, kqvm_type_id_t* out_type) {
    if (addr < mem->heap_base + KQVM_HEAP_HEADER_SIZE) {
        return 0;
    }
    size_t header_offset = addr - KQVM_HEAP_HEADER_SIZE;
    size_t end = mem->heap_base + mem->heap_used;
    if (header_offset < mem->heap_base || header_offset >= end ||
        (header_offset - mem->heap_base) % KQVM_HEAP_ALIGN != 0) {
        return 0;
    }
    size_t cursor = mem->heap_base;
    while (cursor < end) {
        const kqvm_obj_header_t* h = kqvm_heap_header_at(mem, cursor);
        if (h->block_size == 0 || cursor + h->block_size > end) {
            return 0; /* corrupt: as every heap walk, stop */
        }
        if (cursor == header_offset) {
            if (h->type_id == KQVM_HEAP_FREE_TYPE_ID) {
                return 0;
            }
            *out_type = (kqvm_type_id_t)h->type_id;
            return 1;
        }
        if (cursor > header_offset) {
            return 0; /* inside the previous block */
        }
        cursor += h->block_size;
    }
    return 0;
}

void kqvm_heap_starts_reset(kqvm_mem_t* mem) {
#ifndef KQVM_HEAP_VALIDATE
    (void)mem;
    return;
#else
    /* Only the part the heap ever reached can hold a bit. */
    size_t used = (mem->heap_used / KQVM_HEAP_ALIGN + 7) / 8 + 1;
    memset(mem->block_starts, 0, used < mem->block_starts_size ? used : mem->block_starts_size);
#endif
}

/* KQVM_HEAP_ALIGN and KQVM_HEAP_MIN_BLOCK_SIZE are in memory.h: compaction
 * (src/gc/compact.c) lays blocks out by the same rules. */
#define KQVM_HEAP_FREE_NIL32 ((uint32_t)0xFFFFFFFFu)

typedef struct kqvm_free_link {
    uint32_t next_free; /* a header offset in KQVM_HEAP_ALIGN units from heap_base (kqvm_heap_link_to), or KQVM_HEAP_FREE_NIL32 */
    uint32_t prev_free;
} kqvm_free_link_t;

/* Segregated free lists, bucketed by block size, so kqvm_heap_alloc's
 * search only ever walks blocks in (or just above) the size class that
 * could actually satisfy the request, instead of the entire free list.
 *
 * A single intrusive free list (the original design) degrades badly on
 * a real, long-running program: a generational GC with a large young
 * threshold (KQVM_GC_YOUNG_THRESHOLD_DEFAULT) lets many allocations of
 * mixed sizes accumulate between collections, so a sweep's dead objects
 * end up interleaved with survivors rather than in long contiguous
 * runs -- coalescing (kqvm_heap_free's own O(1) boundary-tag merge)
 * still runs correctly, it just can't merge across a live object sitting
 * between two dead ones. The result is a free list whose length grows
 * with total allocation churn, not with actual fragmentation -- measured
 * on a real workload (kqdis.kqx, the native disassembler, self-
 * disassembling its own ~600KB binary) at 40,000-65,000 entries after a
 * few million allocations, with individual kqvm_heap_alloc calls scanning
 * tens of thousands of nodes -- confirmed via `sample` to be the single
 * largest cost in the whole interpreter for that workload, by roughly an
 * order of magnitude over every other function combined.
 *
 * Classes 0..47 are exact 8-byte-wide buckets covering every block size
 * from KQVM_HEAP_MIN_BLOCK_SIZE(32) up to 408 bytes -- fine enough that
 * most real objects (short strings, small arrays, class instances) land
 * in a bucket holding only their own size or very close to it. Classes
 * 48..62 double from 512 upward for larger blocks (rarer, so coarser
 * buckets cost little). Class 63 is a catch-all for anything bigger
 * still. A block is placed in the SMALLEST class whose own bucket could
 * hold it; kqvm_heap_alloc starts its search at that same class (still
 * doing a real, bounded first-fit scan within it, since a bucket can
 * hold a narrow RANGE of sizes, not just one exact size) and only
 * advances to the next class up when the current one is exhausted.
 */
#define KQVM_HEAP_SMALL_CLASS_COUNT 48u
#define KQVM_HEAP_SMALL_CLASS_STEP 8u
#define KQVM_HEAP_SMALL_CLASS_MAX (KQVM_HEAP_MIN_BLOCK_SIZE + (KQVM_HEAP_SMALL_CLASS_COUNT - 1) * KQVM_HEAP_SMALL_CLASS_STEP) /* 408 */
#define KQVM_HEAP_LARGE_CLASS_BASE 512u

/* The index of the lowest bit set in `m` (not 0). */
static inline unsigned kqvm_heap_lowest_bit(uint64_t m) {
#if defined(_MSC_VER)
    unsigned long i;
    _BitScanForward64(&i, m);
    return (unsigned)i;
#else
    return (unsigned)__builtin_ctzll(m);
#endif
}

static unsigned kqvm_heap_size_class(uint32_t block_size) {
    if (block_size <= KQVM_HEAP_SMALL_CLASS_MAX) {
        return (block_size - KQVM_HEAP_MIN_BLOCK_SIZE) / KQVM_HEAP_SMALL_CLASS_STEP;
    }
    unsigned cls = KQVM_HEAP_SMALL_CLASS_COUNT;
    uint32_t bound = KQVM_HEAP_LARGE_CLASS_BASE;
    while (cls + 1u < KQVM_HEAP_NUM_SIZE_CLASSES && block_size > bound) {
        bound <<= 1;
        cls++;
    }
    return cls;
}

static size_t kqvm_heap_align_up(size_t n, size_t align) {
    return (n + align - 1) & ~(align - 1);
}

static kqvm_obj_header_t* kqvm_heap_header_at(kqvm_mem_t* mem, size_t header_offset) {
    return (kqvm_obj_header_t*)(mem->buf + header_offset);
}

static void kqvm_heap_write_footer(kqvm_mem_t* mem, size_t header_offset, uint32_t block_size) {
    size_t footer_offset = header_offset + block_size - KQVM_HEAP_FOOTER_SIZE;
    memcpy(mem->buf + footer_offset, &block_size, sizeof(block_size));
}

static kqvm_free_link_t* kqvm_heap_free_link(kqvm_mem_t* mem, size_t header_offset) {
    return (kqvm_free_link_t*)(mem->buf + header_offset + KQVM_HEAP_HEADER_SIZE);
}

/* A link counts KQVM_HEAP_ALIGN units, not bytes: every block starts 16-aligned from heap_base, so
 * 32 bits reach 64 GiB. A byte offset past 4 GiB (`--heap-size 6G`) was truncated, and a free list
 * ran in a cycle through offset 0 (the compiler run on kqvm). The smallest block has
 * no room for wider links: its 4-byte footer follows them. */
static uint32_t kqvm_heap_link_to(const kqvm_mem_t* mem, size_t header_offset) {
    return (uint32_t)((header_offset - mem->heap_base) / KQVM_HEAP_ALIGN);
}

static size_t kqvm_heap_link_from(const kqvm_mem_t* mem, uint32_t link) {
    return link == KQVM_HEAP_FREE_NIL32 ? KQVM_HEAP_FREE_NIL : mem->heap_base + (size_t)link * KQVM_HEAP_ALIGN;
}

void kqvm_heap_free_lists_init(kqvm_mem_t* mem) {
    for (unsigned i = 0; i < KQVM_HEAP_NUM_SIZE_CLASSES; i++) {
        mem->free_list_heads[i] = KQVM_HEAP_FREE_NIL;
    }
    mem->free_list_mask = 0;
}

/* `header_offset`'s own block_size (still valid at every call site --
 * removal always happens before a block's header is repurposed) decides
 * which bucket it's linked into, so callers never need to track/pass a
 * class of their own.
 */
static void kqvm_heap_free_list_remove(kqvm_mem_t* mem, size_t header_offset) {
    kqvm_free_link_t* link = kqvm_heap_free_link(mem, header_offset);
    unsigned cls = kqvm_heap_size_class(kqvm_heap_header_at(mem, header_offset)->block_size);
#ifdef KQVM_HEAP_VALIDATE
    {
        /* Is this block actually IN the list it is about to be unlinked
         * from? A FREE-typed block that was never linked (or was already
         * unlinked) still carries whatever its link words happened to hold. */
        size_t cur = mem->free_list_heads[cls];
        int found = 0;
        size_t guard = 0;
        while (cur != KQVM_HEAP_FREE_NIL && ++guard < 1000000) {
            if (cur == header_offset) { found = 1; break; }
            cur = kqvm_heap_link_from(mem, kqvm_heap_free_link(mem, cur)->next_free);
        }
        if (!found) {
            fprintf(stderr, "[heap] REMOVE of unlisted block %zu (bs=%u type=%u cls=%u) "
                            "prev_free=%u next_free=%u\n",
                    header_offset, kqvm_heap_header_at(mem, header_offset)->block_size,
                    kqvm_heap_header_at(mem, header_offset)->type_id, cls,
                    link->prev_free, link->next_free);
        }
    }
#endif

    if (link->prev_free == KQVM_HEAP_FREE_NIL32) {
        mem->free_list_heads[cls] = kqvm_heap_link_from(mem, link->next_free);
        if (link->next_free == KQVM_HEAP_FREE_NIL32) {
            mem->free_list_mask &= ~((uint64_t)1 << cls);
        }
    } else {
        kqvm_heap_free_link(mem, kqvm_heap_link_from(mem, link->prev_free))->next_free = link->next_free;
    }
    if (link->next_free != KQVM_HEAP_FREE_NIL32) {
        kqvm_heap_free_link(mem, kqvm_heap_link_from(mem, link->next_free))->prev_free = link->prev_free;
    }
}

static void kqvm_heap_free_list_push_front(kqvm_mem_t* mem, size_t header_offset) {
    unsigned cls = kqvm_heap_size_class(kqvm_heap_header_at(mem, header_offset)->block_size);

    size_t* head = &mem->free_list_heads[cls];
    kqvm_free_link_t* link = kqvm_heap_free_link(mem, header_offset);
    link->prev_free = KQVM_HEAP_FREE_NIL32;
    link->next_free = (*head == KQVM_HEAP_FREE_NIL) ? KQVM_HEAP_FREE_NIL32 : kqvm_heap_link_to(mem, *head);
    if (*head != KQVM_HEAP_FREE_NIL) {
        kqvm_heap_free_link(mem, *head)->prev_free = kqvm_heap_link_to(mem, header_offset);
    }
    *head = header_offset;
    mem->free_list_mask |= (uint64_t)1 << cls;
}

/* Marks [header_offset, header_offset+block_size) as one free block and
 * links it into the free list. Does not attempt coalescing -- callers
 * that need it (kqvm_heap_free) do so before calling this.
 */
static void kqvm_heap_make_free_block(kqvm_mem_t* mem, size_t header_offset, uint32_t block_size) {
    kqvm_obj_header_t* h = kqvm_heap_header_at(mem, header_offset);
    h->type_id = KQVM_HEAP_FREE_TYPE_ID;
    h->block_size = block_size;
    h->payload_size = 0;
    h->generation = 0;
    h->mark = 0;
    h->gc_survived = 0;
    kqvm_heap_write_footer(mem, header_offset, block_size);
    kqvm_heap_free_list_push_front(mem, header_offset);
}

void kqvm_heap_add_free_block(kqvm_mem_t* mem, size_t header_offset, uint32_t block_size) {
    kqvm_heap_make_free_block(mem, header_offset, block_size);
}

/* A free block's own pages (between its links and its footer) carry nothing:
 * an allocation zeroes the payload it hands out (kqvm_heap_alloc,
 * kqvm_heap_try_grow), so they may come back as zero pages. Small blocks are
 * left alone -- a page or two, and their neighbours' bytes share them. A
 * free block never uses `payload_size`: 1 there says its pages were given
 * back already; every new free block (split, coalesced) starts at 0
 * (kqvm_heap_make_free_block), so it is given back again as a whole. */
#define KQVM_HEAP_DISCARD_MIN (256u * 1024u)
#define KQVM_HEAP_DISCARDED 1u

size_t kqvm_heap_discard_free_pages(kqvm_mem_t* mem) {
    size_t given = 0;
    for (unsigned cls = kqvm_heap_size_class(KQVM_HEAP_DISCARD_MIN); cls < KQVM_HEAP_NUM_SIZE_CLASSES; cls++) {
        size_t cur = mem->free_list_heads[cls];
        while (cur != KQVM_HEAP_FREE_NIL) {
            kqvm_obj_header_t* h = kqvm_heap_header_at(mem, cur);
            size_t next = kqvm_heap_link_from(mem, kqvm_heap_free_link(mem, cur)->next_free);
            if (h->block_size >= KQVM_HEAP_DISCARD_MIN && h->payload_size != KQVM_HEAP_DISCARDED) {
                size_t from = cur + KQVM_HEAP_HEADER_SIZE + sizeof(kqvm_free_link_t);
                size_t to = cur + h->block_size - KQVM_HEAP_FOOTER_SIZE;
                given += pal_mem_discard(mem->buf, from, to - from);
                h->payload_size = KQVM_HEAP_DISCARDED;
            }
            cur = next;
        }
    }
    return given;
}

/* min_block bytes, header+footer+alignment included, for a live block
 * whose payload the caller wants at least `payload_size` bytes of.
 */
static uint32_t kqvm_heap_min_block_size(size_t payload_size) {
    size_t total = KQVM_HEAP_HEADER_SIZE + payload_size + KQVM_HEAP_FOOTER_SIZE;
    total = kqvm_heap_align_up(total, KQVM_HEAP_ALIGN);
    if (total < KQVM_HEAP_MIN_BLOCK_SIZE) {
        total = KQVM_HEAP_MIN_BLOCK_SIZE;
    }
    return (uint32_t)total;
}

#ifdef KQVM_HEAP_VALIDATE
void kqvm_heap_check_payload(kqvm_mem_t* mem, size_t payload_offset, const char* where);
#endif

#ifdef KQVM_HEAP_VALIDATE
/* ---- Opt-in heap diagnostics (-DKQVM_HEAP_VALIDATE) ----------------------
 * Off in every shipped build; `make bin/kqvm_asan_compactstress` turns them
 * on together with ASan, a collection every 64 allocations and a compaction
 * every 128.
 *
 * They exist because the class of bug they catch is invisible to everything
 * else this project runs. An allocator corrupted at allocation time crashes
 * MUCH later, inside the collector's own sweep, with nothing left pointing
 * at the code that caused it -- the plain GC-stress binary reports a bare
 * SIGSEGV in kqvm_heap_free_list_remove, and the ASan binary never collects
 * often enough to get there at all. An earlier investigation of exactly
 * that crash ruled out four suspects by measurement and still could not
 * name the cause; these three checks named it in one run.
 *
 * kqvm_heap_validate walks the heap linearly and then every free list,
 * reporting the FIRST structural violation. Call it around anything that
 * frees in bulk (kqvm_gc_sweep_generation already does, under the same
 * guard).
 */
void kqvm_heap_validate(kqvm_mem_t* mem, const char* where, size_t hint) {
    size_t end = mem->heap_base + mem->heap_used;
    size_t cursor = mem->heap_base;
    size_t prev = (size_t)-1;
    while (cursor < end) {
        kqvm_obj_header_t* h = kqvm_heap_header_at(mem, cursor);
        if (h->block_size == 0 || cursor + h->block_size > end) {
            fprintf(stderr, "[heap] %s(%zu): walk stopped at %zu bs=%u prev=%zu\n",
                    where, hint, cursor, h->block_size, prev);
            return;
        }
        if (((cursor - mem->heap_base) % KQVM_HEAP_ALIGN) != 0) {
            fprintf(stderr, "[heap] %s(%zu): misaligned block %zu (prev %zu)\n",
                    where, hint, cursor, prev);
            return;
        }
        uint32_t foot;
        memcpy(&foot, mem->buf + cursor + h->block_size - KQVM_HEAP_FOOTER_SIZE, sizeof(foot));
        if (foot != h->block_size) {
            fprintf(stderr, "[heap] %s(%zu): block %zu type=%u bs=%u footer=%u MISMATCH (prev %zu)\n",
                    where, hint, cursor, h->type_id, h->block_size, foot, prev);
            return;
        }
        if (kqvm_heap_start_test(mem, cursor) != (h->type_id != KQVM_HEAP_FREE_TYPE_ID)) {
            fprintf(stderr, "[heap] %s(%zu): block %zu type=%u: object-start bit is %d\n",
                    where, hint, cursor, h->type_id, kqvm_heap_start_test(mem, cursor));
            return;
        }
        for (size_t inner = cursor + KQVM_HEAP_ALIGN; inner < cursor + h->block_size; inner += KQVM_HEAP_ALIGN) {
            if (kqvm_heap_start_test(mem, inner)) {
                fprintf(stderr, "[heap] %s(%zu): object-start bit inside block %zu, at %zu\n",
                        where, hint, cursor, inner);
                return;
            }
        }
        prev = cursor;
        cursor += h->block_size;
    }
    for (unsigned cls = 0; cls < KQVM_HEAP_NUM_SIZE_CLASSES; cls++) {
        size_t cur = mem->free_list_heads[cls];
        size_t guard = 0;
        uint32_t expect_prev = KQVM_HEAP_FREE_NIL32;
        while (cur != KQVM_HEAP_FREE_NIL) {
            if (cur < mem->heap_base || cur >= end ||
                ((cur - mem->heap_base) % KQVM_HEAP_ALIGN) != 0) {
                fprintf(stderr, "[heap] %s(%zu): cls %u node %zu out of range/misaligned\n",
                        where, hint, cls, cur);
                return;
            }
            kqvm_obj_header_t* h = kqvm_heap_header_at(mem, cur);
            if (h->type_id != KQVM_HEAP_FREE_TYPE_ID) {
                fprintf(stderr, "[heap] %s(%zu): cls %u node %zu is LIVE type=%u bs=%u\n",
                        where, hint, cls, cur, h->type_id, h->block_size);
                return;
            }
            if (kqvm_heap_size_class(h->block_size) != cls) {
                fprintf(stderr, "[heap] %s(%zu): node %zu bs=%u in cls %u, belongs in %u\n",
                        where, hint, cur, h->block_size, cls, kqvm_heap_size_class(h->block_size));
                return;
            }
            kqvm_free_link_t* link = kqvm_heap_free_link(mem, cur);
            if (link->prev_free != expect_prev) {
                fprintf(stderr, "[heap] %s(%zu): node %zu prev_free=%u expected %u\n",
                        where, hint, cur, link->prev_free, expect_prev);
                return;
            }
            expect_prev = kqvm_heap_link_to(mem, cur);
            cur = kqvm_heap_link_from(mem, link->next_free);
            if (++guard > 1000000) {
                fprintf(stderr, "[heap] %s(%zu): cls %u free list cycles\n", where, hint, cls);
                return;
            }
        }
    }
}

/* The check the whole-heap walk CANNOT make, and the one that mattered: a
 * block wrongly swallowed into a bigger free block leaves a heap that still
 * walks consistently end to end -- it simply no longer contains that block.
 * Only asking after a specific object finds it. */
void kqvm_heap_check_payload(kqvm_mem_t* mem, size_t payload_offset, const char* where) {
    size_t header_offset = payload_offset - KQVM_HEAP_HEADER_SIZE;
    size_t end = mem->heap_base + mem->heap_used;
    if (header_offset < mem->heap_base || header_offset >= end) {
        fprintf(stderr, "[heap] %s: payload %zu out of heap\n", where, payload_offset);
        return;
    }
    kqvm_obj_header_t* h = kqvm_heap_header_at(mem, header_offset);
    if (h->type_id == KQVM_HEAP_FREE_TYPE_ID) {
        fprintf(stderr, "[heap] %s: payload %zu is ALREADY FREE (bs=%u)\n",
                where, payload_offset, h->block_size);
        return;
    }
    if (h->block_size == 0 || header_offset + h->block_size > end) {
        fprintf(stderr, "[heap] %s: payload %zu bogus bs=%u\n", where, payload_offset,
                h->block_size);
        return;
    }
    uint32_t foot;
    memcpy(&foot, mem->buf + header_offset + h->block_size - KQVM_HEAP_FOOTER_SIZE, sizeof(foot));
    if (foot != h->block_size) {
        fprintf(stderr, "[heap] %s: payload %zu type=%u bs=%u footer=%u\n", where,
                payload_offset, h->type_id, h->block_size, foot);
    }
    /* And confirm it is reachable as a block START from the linear walk. */
    size_t cursor = mem->heap_base;
    while (cursor < end) {
        if (cursor == header_offset) { return; }
        kqvm_obj_header_t* w = kqvm_heap_header_at(mem, cursor);
        if (w->block_size == 0 || cursor + w->block_size > end) { break; }
        cursor += w->block_size;
    }
    fprintf(stderr, "[heap] %s: payload %zu is NOT a block start (SWALLOWED); "
                    "header type=%u bs=%u\n", where, payload_offset, h->type_id, h->block_size);
}
#endif

size_t kqvm_heap_alloc(kqvm_mem_t* mem, uint32_t type_id, size_t payload_size) {
    uint32_t need = kqvm_heap_min_block_size(payload_size);


    /* Segregated-fit: start at the class that would hold a block of
     * exactly `need` bytes, first-fit scanning WITHIN it (a bucket spans
     * a size RANGE, not one exact size, so a real fit check is still
     * required there); every class above that is scanned only for
     * non-emptiness, since by construction (kqvm_heap_size_class picks
     * the smallest class whose bucket could hold a given size) any block
     * in a higher class is already guaranteed to be big enough. See this
     * file's own doc comment on KQVM_HEAP_NUM_SIZE_CLASSES for why a
     * single flat free list doesn't scale for a real, long-running
     * program.
     */
    uint64_t buckets = mem->free_list_mask & (~(uint64_t)0 << kqvm_heap_size_class(need));
    while (buckets != 0) {
        unsigned cls = kqvm_heap_lowest_bit(buckets);
        buckets &= buckets - 1;
        size_t cur = mem->free_list_heads[cls];
        while (cur != KQVM_HEAP_FREE_NIL) {
            kqvm_obj_header_t* h = kqvm_heap_header_at(mem, cur);
            uint32_t block_size = h->block_size;
            size_t next = kqvm_heap_link_from(mem, kqvm_heap_free_link(mem, cur)->next_free);

            if (block_size >= need) {
                kqvm_heap_free_list_remove(mem, cur);

                uint32_t remainder = block_size - need;
                if (remainder >= KQVM_HEAP_MIN_BLOCK_SIZE) {
                    kqvm_heap_make_free_block(mem, cur + need, remainder);
                } else {
                    need = block_size; /* keep the whole block, waste the slack */
                }

                h->type_id = type_id;
                h->block_size = need;
                h->payload_size = (uint32_t)payload_size;
                h->generation = 0;
                h->mark = 0;
                h->gc_survived = 0;
                kqvm_heap_write_footer(mem, cur, need);
                kqvm_heap_start_set(mem, cur);
                /* Every allocation starts zeroed. A reused block still holds
                 * its last occupant's bytes, and a field no constructor
                 * writes kept them: a new exception inherited a dead one's
                 * `stack_trace`, so the throw took it for a rethrow, kept
                 * the dangling array and printed "Stack trace is empty"
                 * (test 197). Stale addresses in fresh objects also feed
                 * the collector -- and a compactor would rewrite them.
                 * Bump memory needs nothing: the arena is lazily zeroed
                 * and heap_used only grows. Cost measured at noise level
                 * (map/class/string/array/gc benches, kqdis self-disassembly). */
                memset(mem->buf + cur + KQVM_HEAP_HEADER_SIZE, 0, payload_size);
                (void)kqvm_gc_on_alloc(&mem->gc, h); /* trigger signal has no consumer until mark & sweep */
                return cur + KQVM_HEAP_HEADER_SIZE;
            }
            cur = next;
        }
    }

    /* No free block fits -- bump-extend the heap's high-water mark. */
    if (mem->heap_used + need > mem->heap_size) {
        return 0; /* exhausted: the caller may collect and try again */
    }
    if (!kqvm_mem_commit_heap(mem, mem->heap_used + need)) {
        return 0; /* out of commit (Windows): the same exhaustion as a full heap */
    }
    size_t header_offset = mem->heap_base + mem->heap_used;
    KQVM_HEAP_USED_SET(mem, mem->heap_used + need);


    kqvm_obj_header_t* header = kqvm_heap_header_at(mem, header_offset);
    header->type_id = type_id;
    header->block_size = need;
    header->payload_size = (uint32_t)payload_size;
    header->generation = 0;
    header->mark = 0;
    header->gc_survived = 0;
    kqvm_heap_write_footer(mem, header_offset, need);
    kqvm_heap_start_set(mem, header_offset);
    (void)kqvm_gc_on_alloc(&mem->gc, header); /* trigger signal has no consumer until mark & sweep */

    return header_offset + KQVM_HEAP_HEADER_SIZE;
}

int kqvm_heap_try_extend(kqvm_mem_t* mem, size_t payload_offset, size_t payload_size) {
    if (payload_offset < mem->heap_base + KQVM_HEAP_HEADER_SIZE) {
        return 0;
    }
    size_t header_offset = payload_offset - KQVM_HEAP_HEADER_SIZE;
    kqvm_obj_header_t* h = kqvm_heap_header_at(mem, header_offset);
    size_t frontier = mem->heap_base + mem->heap_used;
    if (header_offset + h->block_size != frontier) {
        return 0;                                       /* not the last block */
    }
    uint32_t need = kqvm_heap_min_block_size(payload_size);
    if (need <= h->block_size) {
        return 0;
    }
    size_t delta = need - h->block_size;
    if (mem->heap_used + delta > mem->heap_size || !kqvm_mem_commit_heap(mem, mem->heap_used + delta)) {
        return 0;
    }
    uint32_t old_payload = h->payload_size;
    KQVM_HEAP_USED_SET(mem, mem->heap_used + delta);
    h->block_size = need;
    h->payload_size = (uint32_t)payload_size;
    kqvm_heap_write_footer(mem, header_offset, need);
    if (payload_size > old_payload) {
        memset(mem->buf + payload_offset + old_payload, 0, payload_size - old_payload);
    }
    /* counted as the path it replaces counts it: a block of the new size allocated, the old
     * one freed -- the bytes allocated are the same (encoding.codecs/linear compares them),
     * and what is live stays allocated minus freed */
    mem->gc.stats.total_allocated += payload_size;
    mem->gc.stats.total_freed += old_payload;
    return 1;
}

kqvm_obj_header_t* kqvm_heap_header(kqvm_mem_t* mem, size_t payload_offset) {
    return (kqvm_obj_header_t*)(mem->buf + payload_offset - sizeof(kqvm_obj_header_t));
}

void kqvm_heap_free(kqvm_mem_t* mem, size_t payload_offset) {
    size_t header_offset = payload_offset - KQVM_HEAP_HEADER_SIZE;
    kqvm_obj_header_t* h = kqvm_heap_header_at(mem, header_offset);
    size_t block_size = h->block_size;
    size_t frontier = mem->heap_base + mem->heap_used;

    kqvm_gc_on_free(&mem->gc, h); /* read this object's own generation/payload_size before it's overwritten below */
    if (h->gc_survived & KQVM_GC_REMEMBERED) {
        /* a remembered object freed by a native (a map's old entries array): the set would name a
         * reused block -- the next collection marks in full and rebuilds it */
        mem->gc.remembered_stale = 1;
    }
    kqvm_heap_start_clear(mem, header_offset);

    /* Coalesce with the next block if it's free and within the carved
     * region (heap_used is the bump-extend high-water mark, not a "live
     * bytes" count -- see its doc comment in memory.h).
     */
    size_t next_offset = header_offset + block_size;
    if (next_offset < frontier) {
        kqvm_obj_header_t* next_h = kqvm_heap_header_at(mem, next_offset);
        if (next_h->type_id == KQVM_HEAP_FREE_TYPE_ID) {
            kqvm_heap_free_list_remove(mem, next_offset);
            block_size += next_h->block_size;
        }
    }

    /* Coalesce with the previous block via its boundary-tag footer,
     * which sits exactly KQVM_HEAP_FOOTER_SIZE bytes before this header.
     */
    if (header_offset > mem->heap_base) {
        uint32_t prev_block_size;
        memcpy(&prev_block_size, mem->buf + header_offset - KQVM_HEAP_FOOTER_SIZE, sizeof(prev_block_size));
        size_t prev_header_offset = header_offset - prev_block_size;
        kqvm_obj_header_t* prev_h = kqvm_heap_header_at(mem, prev_header_offset);
        if (prev_h->type_id == KQVM_HEAP_FREE_TYPE_ID) {
            kqvm_heap_free_list_remove(mem, prev_header_offset);
            block_size += prev_block_size;
            header_offset = prev_header_offset;
        }
    }

    kqvm_heap_make_free_block(mem, header_offset, (uint32_t)block_size);
}

int kqvm_heap_try_grow(kqvm_mem_t* mem, size_t payload_offset, size_t new_payload_size) {
    size_t header_offset = payload_offset - KQVM_HEAP_HEADER_SIZE;
    kqvm_obj_header_t* h = kqvm_heap_header_at(mem, header_offset);
    uint32_t need = kqvm_heap_min_block_size(new_payload_size);

    if (need <= h->block_size) {
        if (new_payload_size > h->payload_size) {
            /* the slack may hold older bytes: zeroed like any allocation */
            memset(mem->buf + payload_offset + h->payload_size, 0, new_payload_size - h->payload_size);
        }
        h->payload_size = (uint32_t)new_payload_size;
        return 1; /* already big enough, nothing to grow */
    }

    size_t frontier = mem->heap_base + mem->heap_used;
    size_t next_offset = header_offset + h->block_size;
    if (next_offset >= frontier) {
        return 0; /* no neighbor to absorb */
    }
    kqvm_obj_header_t* next_h = kqvm_heap_header_at(mem, next_offset);
    if (next_h->type_id != KQVM_HEAP_FREE_TYPE_ID) {
        return 0; /* neighbor is live */
    }

    uint32_t combined = h->block_size + next_h->block_size;
    if (combined < need) {
        return 0; /* even absorbing the whole neighbor isn't enough */
    }

    kqvm_heap_free_list_remove(mem, next_offset);

    uint32_t remainder = combined - need;
    if (remainder >= KQVM_HEAP_MIN_BLOCK_SIZE) {
        kqvm_heap_make_free_block(mem, header_offset + need, remainder);
    } else {
        need = combined; /* keep the whole combined span, waste the slack */
    }

    size_t old_payload_size = h->payload_size;
    h->block_size = need;
    h->payload_size = (uint32_t)new_payload_size;
    kqvm_heap_write_footer(mem, header_offset, need);
    /* The absorbed span held the old footer and the neighbour's header and
     * free-list links: zeroed like any allocation (kqvm_heap_alloc). */
    memset(mem->buf + payload_offset + old_payload_size, 0, new_payload_size - old_payload_size);
    kqvm_gc_on_grow(&mem->gc, new_payload_size - old_payload_size);
    return 1;
}

/* Exact answer for a word nobody vouches for: is `addr` the start of a live
 * allocation's payload? The header position is computed directly (a payload
 * starts KQVM_HEAP_HEADER_SIZE bytes after its header), checked for bounds and
 * alignment, then CONFIRMED: by the object-start table in a validation build
 * (KQVM_HEAP_VALIDATE), by a walk of the blocks from heap_base otherwise
 * (kqvm_heap_find_object_type_slow, linear in the number of blocks). The
 * answer has to be exact: the collector WRITES the mark into the header it
 * is told about, so a wrong yes corrupts whatever sits there.
 *
 * The header and footer checks that follow (type not free, `block_size`
 * plausible, footer equal to it) cannot fail on a sound heap; they guard
 * against a corrupted one.
 *
 * The cost is why a caller that holds a TYPED reference does not come here:
 * it uses kqvm_heap_object_type_at, which reads the header and trusts it.
 */
int kqvm_heap_resolve_object_type(kqvm_mem_t* mem, uint64_t addr, kqvm_type_id_t* out_type) {
    if (addr < mem->heap_base + KQVM_HEAP_HEADER_SIZE) {
        return 0;
    }
    size_t header_offset = addr - KQVM_HEAP_HEADER_SIZE;
    size_t end = mem->heap_base + mem->heap_used;
    if (header_offset < mem->heap_base || header_offset >= end) {
        return 0;
    }
    /* Every block starts at heap_base + k*KQVM_HEAP_ALIGN (block sizes are
     * rounded up to KQVM_HEAP_ALIGN by kqvm_heap_min_block_size, on bump
     * allocation and on free-list splits alike), so a candidate that isn't
     * cannot be a real header -- and MUST be rejected before the header is
     * dereferenced below, not after: `addr` here can be any 8-byte word the
     * conservative stack scan (gc/trace.c) pulled off the stack, and reading
     * an kqvm_obj_header_t through a misaligned pointer is undefined
     * behavior (UBSan flags it on every run of a real program; x86 merely
     * tolerates it, an ARM/Pico build would trap). Found by an
     * -fsanitize=address,undefined sweep.
     */
    if ((header_offset - mem->heap_base) % KQVM_HEAP_ALIGN != 0) {
        return 0;
    }
    /* Exact: an allocated block starts here, or nothing does -- the
     * object-start table in a validation build, the walk of the blocks
     * otherwise. The checks below decide nothing on
     * a sound heap; they stay as the guard against a corrupted one. */
#ifdef KQVM_HEAP_VALIDATE
    if (!kqvm_heap_start_test(mem, header_offset)) {
        return 0;
    }
#else
    {
        kqvm_type_id_t walked;
        if (!kqvm_heap_find_object_type_slow(mem, addr, &walked)) {
            return 0;
        }
    }
#endif
    kqvm_obj_header_t* h = kqvm_heap_header_at(mem, header_offset);
    if (h->type_id == KQVM_HEAP_FREE_TYPE_ID) {
        return 0;
    }
    if (h->block_size == 0 || header_offset + h->block_size > end) {
        return 0; /* corrupt/implausible -- can't be a real block */
    }
    uint32_t footer;
    memcpy(&footer, mem->buf + header_offset + h->block_size - KQVM_HEAP_FOOTER_SIZE, sizeof(footer));
    if (footer != h->block_size) {
        return 0; /* boundary tags disagree -- not a real header */
    }
    *out_type = (kqvm_type_id_t)h->type_id;
    return 1;
}

/* The type of the object whose payload STARTS at `addr`, read from its
 * header -- for a caller that already holds a typed reference to it (a
 * register or slot tagged with a class, an array or a string; a field of
 * reference type reached through RTTI; an actor's own instance). Such an
 * address is an object start by construction (every memory operand
 * carries its storage type), so the object-start table has nothing left
 * to decide: this checks the bounds and the alignment, reads the header
 * and rejects a free block, nothing more. kqvm_heap_resolve_object_type
 * above stays for the callers that hold an UNTRUSTED word -- the
 * collector's conservative scan, the debugger, reflection on a bare
 * `address`.
 */
int kqvm_heap_object_type_at(kqvm_mem_t* mem, uint64_t addr, kqvm_type_id_t* out_type) {
    if (addr < mem->heap_base + KQVM_HEAP_HEADER_SIZE) {
        /* a frozen object (frozen.h): below heap_base, its header in the globals' buffer */
        const kqvm_frozen_region_t* frozen = mem->globals != NULL ? mem->globals->frozen : NULL;
        if (frozen != NULL && addr >= KQVM_HEAP_HEADER_SIZE && kqvm_frozen_contains(frozen, addr - KQVM_HEAP_HEADER_SIZE)) {
            const kqvm_obj_header_t* fh = (const kqvm_obj_header_t*)(const void*)(frozen->buf + addr - KQVM_HEAP_HEADER_SIZE);
            if (fh->type_id == KQVM_HEAP_FREE_TYPE_ID || fh->block_size == 0) {
                return 0;
            }
            *out_type = (kqvm_type_id_t)fh->type_id;
            return 1;
        }
        return 0;
    }
    size_t header_offset = addr - KQVM_HEAP_HEADER_SIZE;
    if (header_offset >= mem->heap_base + KQVM_HEAP_USED(mem) ||
        (header_offset - mem->heap_base) % KQVM_HEAP_ALIGN != 0) {
        return 0;
    }
    const kqvm_obj_header_t* h = kqvm_heap_header_at(mem, header_offset);
    if (h->type_id == KQVM_HEAP_FREE_TYPE_ID || h->block_size == 0) {
        return 0;
    }
    *out_type = (kqvm_type_id_t)h->type_id; /* the header widens it to 32 bits */
    return 1;
}

void kqvm_gc_remember_object(kqvm_mem_t* mem, uint64_t addr) {
    uint64_t start;
    if (kqvm_heap_object_start(mem, addr, &start)) {
        kqvm_gc_remember(mem, start);
    }
}

int kqvm_heap_object_start(kqvm_mem_t* mem, uint64_t addr, uint64_t* out_start) {
    kqvm_type_id_t t;
    if (kqvm_heap_object_type_at(mem, addr, &t)) {
        *out_start = addr;
        return 1;
    }
    /* a view: the hidden word of a later base, (offset << 1) | 1 (rtti.h). Bounded without
     * `addr + 8`: a slot holding -1 under a reference type wrapped that sum to 7, passed,
     * and the word was read at buf - 1 (a SIGBUS in the collector, kqc on kqvm under load). */
    size_t used = KQVM_HEAP_USED(mem);
    if (addr < mem->heap_base || addr >= mem->heap_base + used ||
        mem->heap_base + used - addr < 8u) {
        return 0;
    }
    uint64_t word;
    memcpy(&word, mem->buf + addr, sizeof word);
    if ((word & 1u) == 0) {
        return 0;
    }
    uint64_t off = word >> 1;
    if (off == 0 || off > addr || !kqvm_heap_object_type_at(mem, addr - off, &t)) {
        return 0;
    }
    *out_start = addr - off;
    return 1;
}

/* kqvm_slot_encode / kqvm_slot_decode / kqvm_stack_push / kqvm_stack_pop are
 * static inline in memory.h. */
