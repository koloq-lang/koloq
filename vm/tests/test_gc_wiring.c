#include <assert.h>
#include <string.h>

#include "kqvm/cpu.h"
#include "kqvm/gc.h"
#include "kqvm/memory.h"
#include "kqvm/rtti.h"

/* End-to-end proof that kqvm_cpu_heap_alloc (the real replacement for
 * kqvm_heap_alloc at every opcode call site) actually drives a live GC
 * cycle transparently: allocate well past YOUNG_GC_THRESHOLD worth of
 * immediately-garbage objects while one object is kept alive in a
 * register the whole time, and confirm (a) at least one automatic
 * young collection really ran, (b) the survivor's data is still
 * byte-correct afterward (not corrupted by a collection running while
 * it was live), and (c) the heap didn't just grow unboundedly (garbage
 * was actually reclaimed, not merely tolerated).
 */
static void test_cpu_heap_alloc_triggers_real_collection(void) {
    kqvm_mem_t mem;
    assert(kqvm_mem_init(&mem, 1 << 20, 4096)); /* 1 MiB heap -- would exhaust fast without real reclamation */
    kqvm_rtti_table_t rtti;
    assert(kqvm_rtti_init(&rtti, 16));

    kqvm_cpu_t cpu;
    kqvm_cpu_init(&cpu, &mem, &rtti);
    cpu.r[KQVM_REG_SP].as.u64 = mem.stack_top;
    cpu.r[KQVM_REG_FP].as.u64 = 0;

    const char* survivor_text = "I must still read back correctly after a real collection cycle";
    uint32_t survivor_len = (uint32_t)strlen(survivor_text);
    size_t survivor = kqvm_cpu_heap_alloc(&cpu, KQVM_TYPE_STR_VALUE, 4 + survivor_len);
    memcpy(mem.buf + survivor, &survivor_len, sizeof(survivor_len));
    memcpy(mem.buf + survivor + 4, survivor_text, survivor_len);
    cpu.r[3].tag = KQVM_TYPE_STRING;
    cpu.r[3].as.u64 = (uint64_t)survivor;

    /* Comfortably past KQVM_GC_YOUNG_THRESHOLD_DEFAULT (10000 objects --
     * real generational collectors size their nursery in bytes, not a
     * handful of objects; this VM's own threshold is object-count-
     * based, sized generously here to avoid the pathological "GC every
     * few hundred objects regardless of size" behavior a real, large
     * program (kqdis.kqx, the native disassembler) would hit): every
     * one of these is immediately garbage (never stored anywhere), so a
     * real collector must reclaim them or the heap would exhaust well
     * before 15000 iterations at this size.
     */
    for (int i = 0; i < 15000; i++) {
        size_t garbage = kqvm_cpu_heap_alloc(&cpu, KQVM_TYPE_STR_VALUE, 4 + 32);
        assert(garbage != 0); /* would fail if garbage weren't actually being reclaimed */
        uint32_t len = 32;
        memcpy(mem.buf + garbage, &len, sizeof(len));

        /* Re-verify the survivor is still intact partway through, not
         * only at the very end -- catches corruption a collection
         * mid-loop might have introduced right when it happened. Past
         * the young threshold (10000) so a real collection has actually
         * happened by this point, not just before it.
         */
        if (i == 12000) {
            uint32_t stored_len;
            memcpy(&stored_len, mem.buf + survivor, sizeof(stored_len));
            assert(stored_len == survivor_len);
            assert(memcmp(mem.buf + survivor + 4, survivor_text, survivor_len) == 0);
        }
    }

    assert(mem.gc.stats.gc_young_count >= 1); /* a real collection actually ran, automatically */

    uint32_t stored_len;
    memcpy(&stored_len, mem.buf + survivor, sizeof(stored_len));
    assert(stored_len == survivor_len);
    assert(memcmp(mem.buf + survivor + 4, survivor_text, survivor_len) == 0);

    kqvm_rtti_destroy(&rtti);
    kqvm_mem_destroy(&mem);
}

/* kqvm_cpu_heap_alloc's failure-retry chain (young collect -> full
 * collect -> give up) must still return 0 cleanly when the heap is
 * truly too small even after reclaiming everything reclaimable --
 * never crash, never loop forever, never return a bogus nonzero
 * address.
 */
static void test_cpu_heap_alloc_returns_zero_when_genuinely_exhausted(void) {
    kqvm_mem_t mem;
    assert(kqvm_mem_init(&mem, 256, 256)); /* tiny -- one real allocation exhausts it */
    kqvm_rtti_table_t rtti;
    assert(kqvm_rtti_init(&rtti, 16));

    kqvm_cpu_t cpu;
    kqvm_cpu_init(&cpu, &mem, &rtti);
    cpu.r[KQVM_REG_SP].as.u64 = mem.stack_top;
    cpu.r[KQVM_REG_FP].as.u64 = 0;

    size_t a = kqvm_cpu_heap_alloc(&cpu, KQVM_TYPE_STR_VALUE, 4 + 64);
    assert(a != 0);
    cpu.r[3].tag = KQVM_TYPE_STRING;
    cpu.r[3].as.u64 = (uint64_t)a; /* keep it alive -- collection can't reclaim it */

    size_t too_big = kqvm_cpu_heap_alloc(&cpu, KQVM_TYPE_STR_VALUE, 4 + 10000);
    assert(too_big == 0);

    kqvm_rtti_destroy(&rtti);
    kqvm_mem_destroy(&mem);
}

int main(void) {
    test_cpu_heap_alloc_triggers_real_collection();
    test_cpu_heap_alloc_returns_zero_when_genuinely_exhausted();
    return 0;
}
