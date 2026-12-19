#include <assert.h>
#include <string.h>

#include "kqvm/cpu.h"
#include "kqvm/gc.h"
#include "kqvm/memory.h"
#include "kqvm/rtti.h"

static size_t alloc_string(kqvm_mem_t* mem, const char* s) {
    uint32_t len = (uint32_t)strlen(s);
    size_t p = kqvm_heap_alloc(mem, KQVM_TYPE_STR_VALUE, 4 + len);
    memcpy(mem->buf + p, &len, sizeof(len));
    memcpy(mem->buf + p + 4, s, len);
    return p;
}

static void init_isolated_cpu(kqvm_cpu_t* cpu, kqvm_mem_t* mem, const kqvm_rtti_table_t* rtti) {
    kqvm_cpu_init(cpu, mem, rtti);
    cpu->r[KQVM_REG_SP].as.u64 = mem->stack_top; /* empty operand stack */
    cpu->r[KQVM_REG_FP].as.u64 = 0;              /* no frames -- isolates from stack scanning */
}

/* A full young collection: an unreachable object gets freed, a
 * register-reachable one survives (mark cleared, gc_survived
 * incremented), stats/counters update.
 */
static void test_collect_young_frees_unreachable_keeps_reachable(void) {
    kqvm_mem_t mem;
    assert(kqvm_mem_init(&mem, 65536, 4096));
    kqvm_rtti_table_t rtti;
    assert(kqvm_rtti_init(&rtti, 16));

    size_t reachable = alloc_string(&mem, "kept alive by a register");
    size_t unreachable = alloc_string(&mem, "nobody points at me");

    kqvm_cpu_t cpu;
    init_isolated_cpu(&cpu, &mem, &rtti);
    cpu.r[3].tag = KQVM_TYPE_STRING;
    cpu.r[3].as.u64 = (uint64_t)reachable;

    size_t collected = kqvm_gc_collect_young(&cpu);

    assert(collected == 1);
    assert(kqvm_heap_header(&mem, reachable)->mark == 0);
    assert(kqvm_heap_header(&mem, reachable)->gc_survived == 1);
    assert(mem.gc.stats.gc_young_count == 1);
    assert(mem.gc.allocation_since_gc == 0);

    /* The freed block's address is provably reused, not just counted. */
    size_t reused = alloc_string(&mem, "recycled");
    assert(reused == unreachable);

    kqvm_rtti_destroy(&rtti);
    kqvm_mem_destroy(&mem);
}

/* A promoted (MATURE) object's field is mutated to point at a brand-new
 * YOUNG string AFTER promotion; a further young collection must still
 * discover and protect that new string, and must still correctly free
 * the OLD string the field no longer references. The trap:
 * kqvm_gc_sweep_generation
 * only clears `mark` for objects matching the generation it swept, so
 * a promoted object's mark bit -- once set by whatever mark phase last
 * scanned it while it was still YOUNG -- must not survive a
 * young-only sweep: the NEXT mark phase would see KQVM_GC_ALREADY_MARKED
 * for it (stale from before) and skip re-scanning its content
 * entirely, so a field mutated after promotion would never be re-discovered
 * as a root -- exactly this scenario, which would leave `after`
 * unprotected and get it swept out from under a still-reachable holder.
 */
static void test_collect_young_rescans_promoted_object_after_field_mutation(void) {
    kqvm_mem_t mem;
    assert(kqvm_mem_init(&mem, 65536, 4096));
    kqvm_rtti_table_t rtti;
    assert(kqvm_rtti_init(&rtti, 16));

    kqvm_type_id_t holder_class = (kqvm_type_id_t)KQVM_USER_TYPE_ID_START;
    kqvm_type_id_t fields[1] = {KQVM_TYPE_STRING};
    assert(kqvm_rtti_set_class(&rtti, holder_class, 0, NULL, 0, fields, 1, NULL, 0));
    kqvm_type_id_t field_type;
    assert(kqvm_rtti_class_field_at_offset(&rtti, holder_class, 8, &field_type));
    assert(field_type == KQVM_TYPE_STRING); /* confirms the offset used below */

    uint32_t size = kqvm_rtti_class_size(&rtti, holder_class);
    size_t holder = kqvm_heap_alloc(&mem, holder_class, size);
    memset(mem.buf + holder, 0, size);

    size_t before = alloc_string(&mem, "set before promotion");
    uint64_t ref = (uint64_t)before;
    memcpy(mem.buf + holder + 8, &ref, sizeof(ref));

    kqvm_cpu_t cpu;
    init_isolated_cpu(&cpu, &mem, &rtti);
    cpu.r[3].tag = holder_class;
    cpu.r[3].as.u64 = (uint64_t)holder;
    mem.gc.mature_gc_threshold = 1000; /* isolate from the young->mature cascade under test elsewhere */

    /* KQVM_GC_PROMOTION_THRESHOLD (gc.h) is 2 survived cycles: promotion
     * happens as part of the 2nd sweep, which (for the object being
     * promoted, still YOUNG at the START of that same sweep) also clears
     * its mark bit one final time -- so the very NEXT mark phase still
     * gets a fresh scan "for free" regardless of the bug. A 3rd cycle is
     * needed to actually consume that one free pass and leave the mark
     * bit at its final, no-longer-generation-matched, never-cleared-
     * again state the bug depends on.
     */
    kqvm_gc_collect_young(&cpu);
    kqvm_gc_collect_young(&cpu);
    assert(kqvm_heap_header(&mem, holder)->generation == KQVM_GC_GEN_MATURE);
    kqvm_gc_collect_young(&cpu);

    /* `before` survived the same 2 cycles as `holder` (it was reachable
     * throughout), so it got promoted to MATURE right alongside it --
     * unreachable or not, a young-only sweep below can't touch it
     * either way (wrong generation), so it isn't this test's own signal.
     * Mutate the field to a brand-new (YOUNG) string AFTER promotion:
     * `after` is what a young collection must newly discover as a root
     * through the now-MATURE `holder`.
     */
    size_t after = alloc_string(&mem, "set after promotion");
    ref = (uint64_t)after;
    memcpy(mem.buf + holder + 8, &ref, sizeof(ref));
    /* the write barrier, as SETF calls it: a young collection marks the young objects only,
     * and reaches `after` through the remembered `holder` */
    kqvm_gc_remember(&mem, (uint64_t)holder);

    size_t collected = kqvm_gc_collect_young(&cpu);

    /* Nothing YOUNG is actually unreachable here -- `after` is reachable
     * via `holder`. Before the fix, `holder`'s stale mark bit made
     * kqvm_gc_mark_object skip re-scanning it, so `after` was never
     * discovered as a root at all and got (wrongly) swept as garbage:
     * collected would be 1, and the assertions below would fail.
     */
    assert(collected == 0);
    assert(kqvm_heap_header(&mem, holder)->type_id == holder_class); /* holder itself untouched (MATURE, not swept by a young-only pass) */
    assert(kqvm_heap_header(&mem, after)->type_id == KQVM_TYPE_STR_VALUE); /* `after` survived -- the actual fix */
    uint64_t still_after;
    memcpy(&still_after, mem.buf + holder + 8, sizeof(still_after));
    assert(still_after == (uint64_t)after);

    kqvm_rtti_destroy(&rtti);
    kqvm_mem_destroy(&mem);
}

/* The young threshold adapts to the post-sweep live-object count,
 * exactly matching kqvm_gc_adapt_young_threshold's own already-tested
 * formula (base + live, clamped).
 */
static void test_collect_young_adapts_threshold(void) {
    kqvm_mem_t mem;
    assert(kqvm_mem_init(&mem, 65536, 4096));
    kqvm_rtti_table_t rtti;
    assert(kqvm_rtti_init(&rtti, 16));

    kqvm_cpu_t cpu;
    init_isolated_cpu(&cpu, &mem, &rtti);

    for (int i = 0; i < 5; i++) {
        char name[16];
        name[0] = (char)('a' + i);
        name[1] = '\0';
        size_t s = alloc_string(&mem, name);
        cpu.r[(i % 14) + 1].tag = KQVM_TYPE_STRING; /* keep every one of them alive */
        cpu.r[(i % 14) + 1].as.u64 = (uint64_t)s;
    }

    kqvm_gc_collect_young(&cpu);

    assert(mem.gc.stats.objects_young == 5);
    assert(mem.gc.young_gc_threshold == KQVM_GC_YOUNG_THRESHOLD_DEFAULT + 5);

    kqvm_rtti_destroy(&rtti);
    kqvm_mem_destroy(&mem);
}

/* Enough young collections in a row cascade into a mature collection,
 * which resets young_gc_since_mature and counts as its own gc event.
 */
static void test_collect_young_cascades_into_mature(void) {
    kqvm_mem_t mem;
    assert(kqvm_mem_init(&mem, 65536, 4096));
    kqvm_rtti_table_t rtti;
    assert(kqvm_rtti_init(&rtti, 16));

    kqvm_cpu_t cpu;
    init_isolated_cpu(&cpu, &mem, &rtti);
    mem.gc.mature_gc_threshold = 3; /* shrink for a fast test */

    kqvm_gc_collect_young(&cpu);
    kqvm_gc_collect_young(&cpu);
    assert(mem.gc.stats.gc_mature_count == 0); /* not yet -- only 2 of 3 */

    kqvm_gc_collect_young(&cpu);
    assert(mem.gc.stats.gc_mature_count == 1); /* the 3rd tips it over */
    assert(mem.gc.young_gc_since_mature == 0);

    kqvm_rtti_destroy(&rtti);
    kqvm_mem_destroy(&mem);
}

/* Same cascade one level up: enough mature collections trigger an old
 * one.
 */
static void test_collect_mature_cascades_into_old(void) {
    kqvm_mem_t mem;
    assert(kqvm_mem_init(&mem, 65536, 4096));
    kqvm_rtti_table_t rtti;
    assert(kqvm_rtti_init(&rtti, 16));

    kqvm_cpu_t cpu;
    init_isolated_cpu(&cpu, &mem, &rtti);
    mem.gc.old_gc_threshold = 2;

    kqvm_gc_collect_mature(&cpu);
    assert(mem.gc.stats.gc_old_count == 0);

    kqvm_gc_collect_mature(&cpu);
    assert(mem.gc.stats.gc_old_count == 1);
    assert(mem.gc.mature_gc_since_old == 0);

    kqvm_rtti_destroy(&rtti);
    kqvm_mem_destroy(&mem);
}

/* collect_all sweeps every generation in one pass and resets every
 * cascade counter, regardless of where they stood beforehand.
 */
static void test_collect_all_sweeps_every_generation_and_resets_counters(void) {
    kqvm_mem_t mem;
    assert(kqvm_mem_init(&mem, 65536, 4096));
    kqvm_rtti_table_t rtti;
    assert(kqvm_rtti_init(&rtti, 16));

    size_t young_unreachable = alloc_string(&mem, "young garbage");
    size_t mature_unreachable = alloc_string(&mem, "mature garbage");
    kqvm_heap_header(&mem, mature_unreachable)->generation = KQVM_GC_GEN_MATURE;
    size_t old_unreachable = alloc_string(&mem, "old garbage");
    kqvm_heap_header(&mem, old_unreachable)->generation = KQVM_GC_GEN_OLD;

    kqvm_cpu_t cpu;
    init_isolated_cpu(&cpu, &mem, &rtti);
    mem.gc.allocation_since_gc = 42;
    mem.gc.young_gc_since_mature = 7;
    mem.gc.mature_gc_since_old = 3;

    size_t collected = kqvm_gc_collect_all(&cpu);

    assert(collected == 3);
    assert(mem.gc.stats.gc_full_count == 1);
    assert(mem.gc.allocation_since_gc == 0);
    assert(mem.gc.young_gc_since_mature == 0);
    assert(mem.gc.mature_gc_since_old == 0);

    /* All three freed blocks are reusable. */
    size_t a = alloc_string(&mem, "x");
    size_t b = alloc_string(&mem, "y");
    size_t c = alloc_string(&mem, "z");
    (void)young_unreachable;
    assert(a != 0 && b != 0 && c != 0);

    kqvm_rtti_destroy(&rtti);
    kqvm_mem_destroy(&mem);
}

/* A full collection must NOT free a reachable object that its own sweep
 * promotes. kqvm_gc_sweep_generation clears a survivor's mark and promotes
 * it in the same walk, so sweeping YOUNG first would hand the MATURE
 * sweep freshly-promoted, still-reachable objects whose marks it had
 * just cleared -- freeing every one of them (and the same again
 * MATURE -> OLD). The allocator's near-OOM retry runs this path with
 * live objects one young collection away from promotion: a native map's
 * bucket array on a 1 MiB heap, freed out from under the map header,
 * would then be double-freed by the map's own rehash.
 * kqvm_gc_collect_all sweeps oldest-first, so every
 * object is examined exactly once with the mark the single mark step
 * gave it; this pins that down for both promotion steps at once.
 */
static void test_collect_all_keeps_reachable_objects_promoted_by_its_own_sweep(void) {
    kqvm_mem_t mem;
    assert(kqvm_mem_init(&mem, 65536, 4096));
    kqvm_rtti_table_t rtti;
    assert(kqvm_rtti_init(&rtti, 16));

    /* One promotion away from MATURE, one from OLD -- both reachable. */
    size_t young_kept = alloc_string(&mem, "young, promoted to mature by this very sweep");
    kqvm_heap_header(&mem, young_kept)->gc_survived = KQVM_GC_PROMOTION_THRESHOLD - 1u;
    size_t mature_kept = alloc_string(&mem, "mature, promoted to old by this very sweep");
    kqvm_heap_header(&mem, mature_kept)->generation = KQVM_GC_GEN_MATURE;
    kqvm_heap_header(&mem, mature_kept)->gc_survived = KQVM_GC_PROMOTION_THRESHOLD - 1u;
    size_t garbage = alloc_string(&mem, "unreachable young garbage");

    kqvm_cpu_t cpu;
    init_isolated_cpu(&cpu, &mem, &rtti);
    cpu.r[3].tag = KQVM_TYPE_STRING;
    cpu.r[3].as.u64 = (uint64_t)young_kept;
    cpu.r[4].tag = KQVM_TYPE_STRING;
    cpu.r[4].as.u64 = (uint64_t)mature_kept;

    size_t collected = kqvm_gc_collect_all(&cpu);

    assert(collected == 1); /* only `garbage` */
    assert(kqvm_heap_header(&mem, young_kept)->type_id != KQVM_HEAP_FREE_TYPE_ID);
    assert(kqvm_heap_header(&mem, young_kept)->generation == KQVM_GC_GEN_MATURE);
    assert(kqvm_heap_header(&mem, mature_kept)->type_id != KQVM_HEAP_FREE_TYPE_ID);
    assert(kqvm_heap_header(&mem, mature_kept)->generation == KQVM_GC_GEN_OLD);
    assert(kqvm_heap_header(&mem, garbage)->type_id == KQVM_HEAP_FREE_TYPE_ID);

    /* Neither survivor's block is handed out again. */
    size_t reused = alloc_string(&mem, "recycled");
    assert(reused == garbage);
    assert(reused != young_kept && reused != mature_kept);

    kqvm_rtti_destroy(&rtti);
    kqvm_mem_destroy(&mem);
}

/* A young collection that goes on into the mature and old generations is one stop of the
 * program: the pause counters count it once, and its time covers all three.
 */
static void test_cascade_is_one_pause(void) {
    kqvm_mem_t mem;
    assert(kqvm_mem_init(&mem, 65536, 4096));
    kqvm_rtti_table_t rtti;
    assert(kqvm_rtti_init(&rtti, 16));

    kqvm_cpu_t cpu;
    init_isolated_cpu(&cpu, &mem, &rtti);
    mem.gc.mature_gc_threshold = 1;
    mem.gc.old_gc_threshold = 1;

    kqvm_gc_collect_young(&cpu);
    assert(mem.gc.stats.gc_young_count == 1);
    assert(mem.gc.stats.gc_mature_count == 1);
    assert(mem.gc.stats.gc_old_count == 1);
    assert(mem.gc.stats.pause_count == 1);
    assert(mem.gc.pause_depth == 0);
    assert(mem.gc.stats.pause_max_ns <= mem.gc.stats.pause_total_ns);

    kqvm_gc_collect_all(&cpu);
    assert(mem.gc.stats.pause_count == 2);
    assert(mem.gc.stats.pause_max_ns <= mem.gc.stats.pause_total_ns);

    kqvm_rtti_destroy(&rtti);
    kqvm_mem_destroy(&mem);
}

int main(void) {
    test_collect_young_frees_unreachable_keeps_reachable();
    test_collect_young_rescans_promoted_object_after_field_mutation();
    test_collect_young_adapts_threshold();
    test_collect_young_cascades_into_mature();
    test_collect_mature_cascades_into_old();
    test_collect_all_sweeps_every_generation_and_resets_counters();
    test_collect_all_keeps_reachable_objects_promoted_by_its_own_sweep();
    test_cascade_is_one_pause();
    return 0;
}
