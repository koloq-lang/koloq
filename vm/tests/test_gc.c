#include <assert.h>
#include <string.h>

#include "kqvm/gc.h"
#include "kqvm/types.h"

static kqvm_obj_header_t make_header(uint8_t generation, uint32_t payload_size) {
    kqvm_obj_header_t h;
    memset(&h, 0, sizeof(h));
    h.type_id = 0x100;
    h.block_size = 0; /* unused by the gc.h hooks */
    h.payload_size = payload_size;
    h.generation = generation;
    h.mark = 0;
    h.gc_survived = 0;
    return h;
}

static void test_gc_init_defaults(void) {
    kqvm_gc_t gc;
    kqvm_gc_init(&gc);

    assert(gc.auto_enabled == 1);
    assert(gc.young_gc_threshold == KQVM_GC_YOUNG_THRESHOLD_DEFAULT);
    assert(gc.mature_gc_threshold == KQVM_GC_MATURE_THRESHOLD_DEFAULT);
    assert(gc.old_gc_threshold == KQVM_GC_OLD_THRESHOLD_DEFAULT);
    assert(gc.allocation_since_gc == 0);
    assert(gc.young_gc_since_mature == 0);
    assert(gc.mature_gc_since_old == 0);

    assert(gc.stats.total_allocated == 0);
    assert(gc.stats.total_freed == 0);
    assert(gc.stats.allocation_count == 0);
    assert(gc.stats.objects_young == 0);
    assert(gc.stats.objects_mature == 0);
    assert(gc.stats.objects_old == 0);
}

static void test_gc_on_alloc_updates_stats_and_triggers_at_threshold(void) {
    kqvm_gc_t gc;
    kqvm_gc_init(&gc);
    gc.young_gc_threshold = 3; /* shrink for a fast test */

    kqvm_obj_header_t a = make_header(KQVM_GC_GEN_YOUNG, 16);
    kqvm_obj_header_t b = make_header(KQVM_GC_GEN_YOUNG, 24);
    kqvm_obj_header_t c = make_header(KQVM_GC_GEN_YOUNG, 8);

    assert(kqvm_gc_on_alloc(&gc, &a) == 0); /* allocation_since_gc = 1 */
    assert(kqvm_gc_on_alloc(&gc, &b) == 0); /* = 2 */
    assert(kqvm_gc_on_alloc(&gc, &c) == 1); /* = 3, hits threshold */

    assert(gc.stats.allocation_count == 3);
    assert(gc.stats.objects_young == 3);
    assert(gc.stats.total_allocated == 16 + 24 + 8);
}

static void test_gc_on_alloc_respects_auto_enabled(void) {
    kqvm_gc_t gc;
    kqvm_gc_init(&gc);
    gc.young_gc_threshold = 1;
    gc.auto_enabled = 0;

    kqvm_obj_header_t a = make_header(KQVM_GC_GEN_YOUNG, 16);
    assert(kqvm_gc_on_alloc(&gc, &a) == 0); /* threshold reached, but auto-collect disabled */
    assert(gc.allocation_since_gc == 1);   /* still counted, just doesn't signal */
}

static void test_gc_on_free_decrements_matching_generation(void) {
    kqvm_gc_t gc;
    kqvm_gc_init(&gc);

    kqvm_obj_header_t young = make_header(KQVM_GC_GEN_YOUNG, 40);
    kqvm_gc_on_alloc(&gc, &young);
    assert(gc.stats.objects_young == 1);
    kqvm_gc_on_free(&gc, &young);
    assert(gc.stats.objects_young == 0);
    assert(gc.stats.total_freed == 40);

    /* on_alloc always marks YOUNG (every object is born young);
     * mature/old objects only exist via promotion, so poke the stat
     * directly here to exercise on_free's other two branches. */
    gc.stats.objects_mature = 1;
    kqvm_obj_header_t mature = make_header(KQVM_GC_GEN_MATURE, 10);
    kqvm_gc_on_free(&gc, &mature);
    assert(gc.stats.objects_mature == 0);

    gc.stats.objects_old = 1;
    kqvm_obj_header_t old = make_header(KQVM_GC_GEN_OLD, 5);
    kqvm_gc_on_free(&gc, &old);
    assert(gc.stats.objects_old == 0);
}

static void test_gc_on_grow_adds_only_the_delta(void) {
    kqvm_gc_t gc;
    kqvm_gc_init(&gc);

    kqvm_gc_on_grow(&gc, 24);
    assert(gc.stats.total_allocated == 24);
}

static void test_gc_note_survivor_and_promote(void) {
    kqvm_gc_t gc;
    kqvm_gc_init(&gc);

    kqvm_obj_header_t obj = make_header(KQVM_GC_GEN_YOUNG, 16);
    kqvm_gc_on_alloc(&gc, &obj); /* objects_young = 1 */

    kqvm_gc_note_survivor(&obj);
    assert(obj.gc_survived == 1);
    assert(kqvm_gc_try_promote(&gc, &obj) == 0); /* below PROMOTION_THRESHOLD (2) */
    assert(obj.generation == KQVM_GC_GEN_YOUNG);

    kqvm_gc_note_survivor(&obj);
    assert(obj.gc_survived == 2);
    assert(kqvm_gc_try_promote(&gc, &obj) == 1);
    assert(obj.generation == KQVM_GC_GEN_MATURE);
    assert(obj.gc_survived == 0); /* reset on promotion: each generation counts afresh */
    assert(gc.stats.objects_young == 0);
    assert(gc.stats.objects_mature == 1);

    /* MATURE -> OLD needs the same two-survivor cycle again. */
    kqvm_gc_note_survivor(&obj);
    kqvm_gc_note_survivor(&obj);
    assert(kqvm_gc_try_promote(&gc, &obj) == 1);
    assert(obj.generation == KQVM_GC_GEN_OLD);
    assert(gc.stats.objects_mature == 0);
    assert(gc.stats.objects_old == 1);
}

static void test_gc_try_promote_caps_at_old(void) {
    kqvm_gc_t gc;
    kqvm_gc_init(&gc);

    kqvm_obj_header_t obj = make_header(KQVM_GC_GEN_OLD, 16);
    obj.gc_survived = 5; /* well past the threshold */

    assert(kqvm_gc_try_promote(&gc, &obj) == 0); /* can't promote from OLD */
    assert(obj.generation == KQVM_GC_GEN_OLD);
    assert(obj.gc_survived == 5); /* untouched -- OLD is final, nothing to count */
}

static void test_gc_adapt_young_threshold_formula(void) {
    kqvm_gc_t gc;
    kqvm_gc_init(&gc);

    kqvm_gc_adapt_young_threshold(&gc, 0);
    assert(gc.young_gc_threshold == KQVM_GC_YOUNG_THRESHOLD_DEFAULT);

    kqvm_gc_adapt_young_threshold(&gc, 100);
    assert(gc.young_gc_threshold == KQVM_GC_YOUNG_THRESHOLD_DEFAULT + 100);

    /* The cap is a BYTE budget on the floating garbage the nursery may
     * hold (KQVM_GC_NURSERY_BUDGET_BYTES), divided by the program's OWN
     * measured average payload -- no longer a fixed multiple of the
     * object-count default, which bounded a count while saying nothing
     * about the memory that count stands for. With 1 KiB objects the
     * nursery may hold budget/1024 of them, whatever the live set.
     */
    gc.stats.allocation_count = 1000;
    gc.stats.total_allocated = 1000u * 1024u;
    kqvm_gc_adapt_young_threshold(&gc, 100000000);
    assert(gc.young_gc_threshold == KQVM_GC_NURSERY_BUDGET_BYTES / 1024u);

    /* A larger average buys a smaller count for the same bytes -- that
     * equivalence is the whole point of measuring in bytes.
     */
    gc.stats.total_allocated = 1000u * 4096u;
    kqvm_gc_adapt_young_threshold(&gc, 100000000);
    assert(gc.young_gc_threshold == KQVM_GC_NURSERY_BUDGET_BYTES / 4096u);

    /* ...but never below the floor: an average so large that the budget
     * would allow fewer than the default must not make collection MORE
     * frequent than an unadapted GC.
     */
    gc.stats.total_allocated = 1000ull * KQVM_GC_NURSERY_BUDGET_BYTES;
    kqvm_gc_adapt_young_threshold(&gc, 100000000);
    assert(gc.young_gc_threshold == KQVM_GC_YOUNG_THRESHOLD_DEFAULT);

    /* Formula always reads the CLASS-level default as `base`, not the
     * current (already-adapted) threshold -- calling it again with the
     * same live count must not compound.
     */
    gc.stats.allocation_count = 0;
    gc.stats.total_allocated = 0;
    kqvm_gc_adapt_young_threshold(&gc, 100);
    assert(gc.young_gc_threshold == KQVM_GC_YOUNG_THRESHOLD_DEFAULT + 100);
}

int main(void) {
    test_gc_init_defaults();
    test_gc_on_alloc_updates_stats_and_triggers_at_threshold();
    test_gc_on_alloc_respects_auto_enabled();
    test_gc_on_free_decrements_matching_generation();
    test_gc_on_grow_adds_only_the_delta();
    test_gc_note_survivor_and_promote();
    test_gc_try_promote_caps_at_old();
    test_gc_adapt_young_threshold_formula();
    return 0;
}
