#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "kqvm/gc.h"
#include "kqvm/memory.h"

/* Sweeping an unmarked YOUNG object frees it (via kqvm_heap_free, whose
 * own stats hook -- verified separately in test_value.c -- fires as a
 * side effect) and reports it in the returned count.
 */
static void test_sweep_frees_unmarked_object(void) {
    kqvm_mem_t mem;
    assert(kqvm_mem_init(&mem, 65536, 256));

    size_t a = kqvm_heap_alloc(&mem, 0x100, 16);
    kqvm_heap_header(&mem, a)->mark = 0; /* never traced -- unreachable */

    size_t freed = kqvm_gc_sweep_generation(&mem, &mem.gc, KQVM_GC_GEN_YOUNG, 1);

    assert(freed == 1);
    /* Reusing the freed block's address proves it actually went back
     * to the free list, not just that the count says so. */
    size_t b = kqvm_heap_alloc(&mem, 0x101, 16);
    assert(b == a);

    kqvm_mem_destroy(&mem);
}

/* Sweeping a MARKED object keeps it allocated, clears its mark for the
 * next cycle, and increments its survivor count (but doesn't promote it
 * yet -- one survived cycle is below PROMOTION_THRESHOLD).
 */
static void test_sweep_survivor_clears_mark_and_increments(void) {
    kqvm_mem_t mem;
    assert(kqvm_mem_init(&mem, 65536, 256));

    size_t a = kqvm_heap_alloc(&mem, 0x100, 16);
    kqvm_heap_header(&mem, a)->mark = 1; /* simulates a completed mark phase */

    size_t freed = kqvm_gc_sweep_generation(&mem, &mem.gc, KQVM_GC_GEN_YOUNG, 1);

    assert(freed == 0);
    kqvm_obj_header_t* h = kqvm_heap_header(&mem, a);
    assert(h->type_id == 0x100); /* still the same live object */
    assert(h->mark == 0);
    assert(h->gc_survived == 1);
    assert(h->generation == KQVM_GC_GEN_YOUNG);

    kqvm_mem_destroy(&mem);
}

/* A survivor that reaches PROMOTION_THRESHOLD during this sweep is
 * promoted in the same pass: generation advances, gc_survived resets,
 * and the young/mature object counts move together.
 */
static void test_sweep_promotes_at_threshold(void) {
    kqvm_mem_t mem;
    assert(kqvm_mem_init(&mem, 65536, 256));

    size_t a = kqvm_heap_alloc(&mem, 0x100, 16);
    kqvm_obj_header_t* h = kqvm_heap_header(&mem, a);
    h->mark = 1;
    h->gc_survived = KQVM_GC_PROMOTION_THRESHOLD - 1; /* one more survival tips it over */
    mem.gc.stats.objects_young = 1;                  /* what kqvm_heap_alloc's own on_alloc hook already set */

    size_t freed = kqvm_gc_sweep_generation(&mem, &mem.gc, KQVM_GC_GEN_YOUNG, 1);

    assert(freed == 0);
    h = kqvm_heap_header(&mem, a);
    assert(h->generation == KQVM_GC_GEN_MATURE);
    assert(h->gc_survived == 0);
    assert(mem.gc.stats.objects_young == 0);
    assert(mem.gc.stats.objects_mature == 1);

    kqvm_mem_destroy(&mem);
}

/* Sweeping YOUNG must leave a MATURE object completely untouched --
 * neither freed (even though unmarked) nor mark-cleared nor counted.
 */
static void test_sweep_skips_other_generations(void) {
    kqvm_mem_t mem;
    assert(kqvm_mem_init(&mem, 65536, 256));

    size_t a = kqvm_heap_alloc(&mem, 0x100, 16);
    kqvm_obj_header_t* h = kqvm_heap_header(&mem, a);
    h->generation = KQVM_GC_GEN_MATURE;
    h->mark = 0; /* unmarked, but MATURE -- a YOUNG sweep must not free it */

    size_t freed = kqvm_gc_sweep_generation(&mem, &mem.gc, KQVM_GC_GEN_YOUNG, 1);

    assert(freed == 0);
    h = kqvm_heap_header(&mem, a);
    assert(h->type_id == 0x100); /* still there */
    assert(h->generation == KQVM_GC_GEN_MATURE);

    kqvm_mem_destroy(&mem);
}

/* A free block sitting in the middle of the heap (from an earlier,
 * unrelated free) must not confuse the sweep's own walk -- it should
 * be skipped cleanly via its block_size, exactly like
 * kqvm_heap_resolve_object_type's walk, and the live objects on either
 * side of it must still be swept correctly.
 */
static void test_sweep_walks_past_an_existing_free_block(void) {
    kqvm_mem_t mem;
    assert(kqvm_mem_init(&mem, 65536, 256));

    size_t a = kqvm_heap_alloc(&mem, 0x100, 16);
    size_t b = kqvm_heap_alloc(&mem, 0x101, 16); /* freed below, becomes a mid-heap gap */
    size_t c = kqvm_heap_alloc(&mem, 0x102, 16);
    kqvm_heap_free(&mem, b);

    kqvm_heap_header(&mem, a)->mark = 0; /* unreachable -- should be freed */
    kqvm_heap_header(&mem, c)->mark = 1; /* reachable -- should survive */

    size_t freed = kqvm_gc_sweep_generation(&mem, &mem.gc, KQVM_GC_GEN_YOUNG, 1);

    assert(freed == 1); /* only `a` -- b was already free, not swept again */
    kqvm_obj_header_t* hc = kqvm_heap_header(&mem, c);
    assert(hc->type_id == 0x102);
    assert(hc->mark == 0);
    assert(hc->gc_survived == 1);

    kqvm_mem_destroy(&mem);
}

/* A live block whose TYPE ID is 0 must not be mistaken for a free block.
 *
 * KQVM_TYPE_INT8 is 0, so every `array<int8>` element buffer is allocated
 * with type_id 0. While KQVM_HEAP_FREE_TYPE_ID was also 0, kqvm_heap_free's
 * coalescing read that field, concluded the live buffer was free, and
 * absorbed it -- the array's own bytes then serving as free-list links. The
 * crash landed in the collector's sweep several allocations later, pointing
 * at the allocator rather than at the array.
 *
 * Asserted on the ALLOCATOR's own terms rather than through a program,
 * because the program that found it (vmlang/04_array under GC stress) needs
 * four of its functions together to reproduce and says nothing about why.
 *
 * What is asserted is the NEIGHBOUR'S SIZE, not the int8 block's own header.
 * The first version of this test checked that the int8 block still read as
 * INT8 after its neighbours were freed -- and passed with the bug present,
 * because a block absorbed by the neighbour on its LEFT keeps its now-
 * interior header bytes untouched. The only thing that actually separates
 * the two behaviours is how far the freed neighbour extends.
 */
static void test_live_block_with_type_id_zero_is_not_free(void) {
    kqvm_mem_t mem;
    assert(kqvm_mem_init(&mem, 65536, 8192));

    /* Four neighbours in address order: left, the int8 element buffer,
     * right, and a tail that keeps `right` from being the last block. */
    size_t left = kqvm_heap_alloc(&mem, 0x101, 32);
    size_t int8_buf = kqvm_heap_alloc(&mem, KQVM_TYPE_INT8, 32);
    size_t right = kqvm_heap_alloc(&mem, 0x102, 32);
    size_t tail = kqvm_heap_alloc(&mem, 0x103, 32);
    assert(left != 0 && int8_buf != 0 && right != 0 && tail != 0);
    assert(kqvm_heap_header(&mem, int8_buf)->type_id == KQVM_TYPE_INT8);

    uint32_t left_size = kqvm_heap_header(&mem, left)->block_size;
    uint32_t int8_size = kqvm_heap_header(&mem, int8_buf)->block_size;
    uint32_t right_size = kqvm_heap_header(&mem, right)->block_size;

    /* FORWARD coalescing: freeing `left` must not swallow the int8 buffer
     * sitting immediately after it. */
    kqvm_heap_free(&mem, left);
    assert(kqvm_heap_header(&mem, left)->block_size == left_size);

    /* BACKWARD coalescing: freeing `right` must not swallow it either --
     * its footer walk lands on the int8 block's header. */
    kqvm_heap_free(&mem, right);
    assert(kqvm_heap_header(&mem, right)->block_size == right_size);
    assert(kqvm_heap_header(&mem, int8_buf)->type_id == KQVM_TYPE_INT8);
    assert(kqvm_heap_header(&mem, int8_buf)->block_size == int8_size);

    /* And a sweep must still see it as a LIVE block it may reclaim, rather
     * than as a free one it walks straight over: exactly one object is
     * freed. (The int8 header is not re-checked afterwards -- that free
     * legitimately coalesces into the free block on its left, so the block
     * now starts there and these bytes become interior.) */
    kqvm_obj_header_t* h = kqvm_heap_header(&mem, int8_buf);
    h->generation = KQVM_GC_GEN_YOUNG;
    h->mark = 0;
    kqvm_heap_header(&mem, tail)->mark = 1; /* keep the tail out of it */
    assert(kqvm_gc_sweep_generation(&mem, &mem.gc, KQVM_GC_GEN_YOUNG, 1) == 1);

    /* Last, and stated plainly, the invariant all of the above rests on. */
    assert(KQVM_TYPE_INT8 != KQVM_HEAP_FREE_TYPE_ID);

    kqvm_mem_destroy(&mem);
}


/* kqvm_heap_object_type_at: the header's type for an address the
 * caller KNOWS is an object start -- a typed reference. It checks only what
 * costs nothing: the heap bounds, the block alignment, a free block. An
 * aligned INTERIOR address is outside its contract (it would read whatever
 * sits there as a header): that case belongs to kqvm_heap_resolve_object_type
 * and its object-start table, for untrusted words.
 */
static void test_object_type_at_reads_the_header_of_a_typed_reference(void) {
    kqvm_mem_t mem;
    assert(kqvm_mem_init(&mem, 65536, 256));

    size_t a = kqvm_heap_alloc(&mem, 0x100, 16);
    size_t b = kqvm_heap_alloc(&mem, 0x101, 48);
    size_t c = kqvm_heap_alloc(&mem, 0x102, 16);
    kqvm_type_id_t t = 0;

    /* A live object start: its header's type, the same answer as the
     * validated lookup. */
    assert(kqvm_heap_object_type_at(&mem, (uint64_t)a, &t) && t == 0x100);
    assert(kqvm_heap_object_type_at(&mem, (uint64_t)b, &t) && t == 0x101);
    assert(kqvm_heap_object_type_at(&mem, (uint64_t)c, &t) && t == 0x102);
    kqvm_type_id_t v = 0;
    assert(kqvm_heap_resolve_object_type(&mem, (uint64_t)b, &v) && v == t - 1);

    /* Null, below the heap, past the used heap: refused without a read. */
    assert(!kqvm_heap_object_type_at(&mem, 0, &t));
    assert(!kqvm_heap_object_type_at(&mem, (uint64_t)mem.heap_base, &t));
    assert(!kqvm_heap_object_type_at(&mem, (uint64_t)(mem.heap_base + mem.heap_used + 2 * KQVM_HEAP_ALIGN), &t));

    /* Misaligned: no block can start there. */
    assert(!kqvm_heap_object_type_at(&mem, (uint64_t)b + 4, &t));

    /* A freed block: refused, where a stale reference would otherwise read
     * the free-list bookkeeping as a type. */
    kqvm_heap_free(&mem, b);
    assert(!kqvm_heap_object_type_at(&mem, (uint64_t)b, &t));
    assert(kqvm_heap_object_type_at(&mem, (uint64_t)c, &t) && t == 0x102); /* its neighbours unaffected */

    kqvm_mem_destroy(&mem);
}

/* A large free block's pages go back to the system
 * once, read as zero afterwards, and the block is handed out again as usual
 * (its payload zeroed by the allocation, whatever the pages held). */
static void test_large_free_block_pages_given_back_once(void) {
    kqvm_mem_t mem;
    assert(kqvm_mem_init(&mem, 4u * 1024u * 1024u, 256));

    size_t big = kqvm_heap_alloc(&mem, 0x100, 1024u * 1024u);
    size_t after = kqvm_heap_alloc(&mem, 0x101, 16); /* keeps `big` below the frontier */
    assert(big != 0 && after != 0);
    memset(mem.buf + big, 0xAB, 1024u * 1024u); /* touched, resident */
    kqvm_heap_free(&mem, big);

    size_t given = kqvm_heap_discard_free_pages(&mem);
    assert(given >= 1024u * 1024u - 2u * 64u * 1024u); /* all but a page at each end */
    for (size_t i = 128u * 1024u; i < 896u * 1024u; i += 4096u) {
        assert(mem.buf[big + i] == 0); /* given back: zero pages */
    }
    assert(kqvm_heap_discard_free_pages(&mem) == 0); /* once per block */

    size_t again = kqvm_heap_alloc(&mem, 0x102, 1024u * 1024u);
    assert(again == big);
    for (size_t i = 0; i < 1024u * 1024u; i += 4096u) {
        assert(mem.buf[again + i] == 0);
    }
    kqvm_heap_free(&mem, again);
    assert(kqvm_heap_discard_free_pages(&mem) >= 1024u * 1024u - 2u * 64u * 1024u); /* a new free block */

    kqvm_mem_destroy(&mem);
}

/* Free-list links past 4 GiB: a link is 32 bits; a byte offset there would be truncated beyond
 * 4 GiB, and a list would run in a cycle through offset 0 (`--heap-size 6G`). One bump block of about
 * 4 GiB (never zeroed, so never touched past its header and footer) puts three small blocks past
 * 4 GiB; the first and the third freed are two links of one list, and both come back.
 */
static void test_free_list_links_past_4gib(void) {
    kqvm_mem_t mem;
    size_t heap = (size_t)5 << 30;
    if (!kqvm_mem_init(&mem, heap, 256)) {
        printf("test_free_list_links_past_4gib: skipped (5 GiB not reserved)\n");
        return;
    }
    assert(kqvm_heap_alloc(&mem, 0x100, (size_t)0xF0000000u) != 0);
    assert(kqvm_heap_alloc(&mem, 0x100, (size_t)0x20000000u) != 0);
    size_t a = kqvm_heap_alloc(&mem, 0x101, 16);
    size_t b = kqvm_heap_alloc(&mem, 0x102, 16);
    size_t c = kqvm_heap_alloc(&mem, 0x103, 16);
    size_t d = kqvm_heap_alloc(&mem, 0x104, 16);            /* keeps `c` off the frontier */
    assert(a > ((size_t)4 << 30) && b != 0 && c != 0 && d != 0);

    kqvm_heap_free(&mem, a);
    kqvm_heap_free(&mem, c);                                /* c, then a, in the same list */
    size_t first = kqvm_heap_alloc(&mem, 0x105, 16);
    size_t second = kqvm_heap_alloc(&mem, 0x106, 16);
    assert((first == c && second == a) || (first == a && second == c));

    kqvm_mem_destroy(&mem);
}

int main(void) {
    test_sweep_frees_unmarked_object();
    test_sweep_survivor_clears_mark_and_increments();
    test_sweep_promotes_at_threshold();
    test_sweep_skips_other_generations();
    test_sweep_walks_past_an_existing_free_block();
    test_live_block_with_type_id_zero_is_not_free();
    test_object_type_at_reads_the_header_of_a_typed_reference();
    test_large_free_block_pages_given_back_once();
    test_free_list_links_past_4gib();
    return 0;
}
