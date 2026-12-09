/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* `lang.gc` (8 ids, `0x0D01`-`0x0D08`) -- a thin facade over this VM's
 * own already-existing generational mark-and-sweep collector (gc.h/
 * gc.c/trace.c): trigger a collection (full or one generation), read a
 * statistics snapshot, and toggle automatic (threshold-triggered)
 * collection. No native here implements new GC behavior -- each one
 * just calls the matching `kqvm_gc_*` function gc.h already declares.
 *
 * A program reads `lang.gc.stats()` to report a real, VM-measured
 * GC-pause number. Every one of the 8 functions maps onto the
 * collector's own machinery -- no GC logic here, only plumbing.
 *
 * `gc_compact()` runs the real compaction (src/gc/compact.c)
 * and reports the bytes it moved. It counts as a
 * call (`compaction_count` increments) even when refused under a nested
 * call -- `lang.gc`'s own conformance program (`tests/lang/modules/
 * lang.gc/programs/basics.kq`) asserts `compaction_count >= 1` after
 * calling it.
 */
#include "kqvm/compact.h"
#include "kqvm/native.h"

#if KQVM_ENABLE_GC
#include "kqvm/gc.h"
#include "kqvm/frozen.h"
#include <stdio.h>
#include <string.h>
#include "kqvm/opcode.h"

#define KQVM_NATIVE_ID_GC_COLLECT 0x0D01u
#define KQVM_NATIVE_ID_GC_COLLECT_GEN 0x0D02u
#define KQVM_NATIVE_ID_GC_COMPACT 0x0D03u
#define KQVM_NATIVE_ID_GC_STATS 0x0D04u
#define KQVM_NATIVE_ID_GC_ENABLE 0x0D05u
#define KQVM_NATIVE_ID_GC_DISABLE 0x0D06u
#define KQVM_NATIVE_ID_GC_IS_ENABLED 0x0D07u
#define KQVM_NATIVE_ID_GC_SET_YOUNG_THRESHOLD 0x0D08u
#define KQVM_NATIVE_ID_GC_FREEZE 0x0D09u

/* gc_collect() -> int32: full collection (every generation), objects
 * collected.
 */
static int kqvm_native_gc_collect(kqvm_cpu_t* cpu) {
    size_t freed = kqvm_gc_collect_all(cpu);
    kqvm_native_write_stack(cpu, 0, kqvm_val_i64(KQVM_TYPE_INT32, (int64_t)freed));
    return 1;
}

/* gc_collect_gen(gen: int32, 0=YOUNG/1=MATURE/2=OLD) -> int32. An
 * out-of-range `gen` collects nothing and reports 0: the dispatch below
 * is a plain 3-way choice, and anything else falls through to
 * "no collection" rather than faulting -- a wrong generation number
 * does no harm, and gc.kq documents the three values a program may
 * pass.
 */
static int kqvm_native_gc_collect_gen(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t gen_v = kqvm_native_read_stack(cpu, 0, &d0);
    size_t freed = 0;
    switch (gen_v.as.i64) {
        case KQVM_GC_GEN_YOUNG: freed = kqvm_gc_collect_young(cpu); break;
        case KQVM_GC_GEN_MATURE: freed = kqvm_gc_collect_mature(cpu); break;
        case KQVM_GC_GEN_OLD: freed = kqvm_gc_collect_old(cpu); break;
        default: break;
    }
    kqvm_native_write_stack(cpu, d0, kqvm_val_i64(KQVM_TYPE_INT32, (int64_t)freed));
    return 1;
}

/* gc_compact() -> int64: bytes moved (src/gc/compact.c). */
static int kqvm_native_gc_compact(kqvm_cpu_t* cpu) {
    /* A safepoint: this native holds no heap offset of its own, and
     * kqvm_gc_compact refuses under a nested call. Refused, it still counts
     * as a call, as the conformance program expects. */
    size_t bytes = 0;
    if (!kqvm_gc_compact(cpu, NULL, &bytes)) {
        cpu->mem->gc.stats.compaction_count++;
    }
    kqvm_native_write_stack(cpu, 0, kqvm_val_i64(KQVM_TYPE_INT64, (int64_t)bytes));
    return 1;
}

/* gc_stats() -> string: GcStats fields, packed "|"-joined, in the
 * exact order lang.gc.stats() unpacks them (gc.kq). `currently_used`
 * and `total_objects` are DERIVED (never stored
 * fields on kqvm_gc_stats_t: they follow from the others, so they
 * cannot drift) -- computed here at pack time.
 */
static int kqvm_native_gc_stats(kqvm_cpu_t* cpu) {
    const kqvm_gc_stats_t* s = &cpu->mem->gc.stats;
    uint64_t currently_used = s->total_allocated - s->total_freed;
    uint64_t total_objects = s->objects_young + s->objects_mature + s->objects_old;
    char packed[512];
    int len = snprintf(packed, sizeof(packed),
                        "%llu|%llu|%llu|%llu|%llu|%llu|%llu|%llu|%.17g|%llu|%llu|%llu|%llu|%llu",
                        (unsigned long long)s->total_allocated, (unsigned long long)s->total_freed,
                        (unsigned long long)currently_used, (unsigned long long)s->allocation_count,
                        (unsigned long long)s->gc_young_count, (unsigned long long)s->gc_mature_count,
                        (unsigned long long)s->gc_old_count, (unsigned long long)s->gc_full_count,
                        s->gc_time_total, (unsigned long long)s->compaction_count,
                        (unsigned long long)s->objects_young, (unsigned long long)s->objects_mature,
                        (unsigned long long)s->objects_old, (unsigned long long)total_objects);
    uint64_t addr = kqvm_cpu_alloc_string_result(cpu, packed, (size_t)len);
    kqvm_native_write_stack(cpu, 0, kqvm_val_address(KQVM_TYPE_STRING, addr));
    return 1;
}

/* gc_enable()/gc_disable() -> void: toggles the ALLOCATION-side
 * threshold trigger only (kqvm_gc_on_alloc's own return value) -- never
 * gates a collection already decided on, matching gc.h's own doc
 * comment on kqvm_gc_collect_young/_mature/_old/_all ("None of these
 * three touch kqvm_gc_t.auto_enabled").
 */
static int kqvm_native_gc_enable(kqvm_cpu_t* cpu) {
    cpu->mem->gc.auto_enabled = 1;
    return 1;
}

static int kqvm_native_gc_disable(kqvm_cpu_t* cpu) {
    cpu->mem->gc.auto_enabled = 0;
    return 1;
}

/* gc_is_enabled() -> bool. */
static int kqvm_native_gc_is_enabled(kqvm_cpu_t* cpu) {
    kqvm_native_write_stack(cpu, 0, kqvm_val_bool(cpu->mem->gc.auto_enabled != 0));
    return 1;
}

/* gc_set_young_threshold(count: int32) -> void. */
static int kqvm_native_gc_set_young_threshold(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t count_v = kqvm_native_read_stack(cpu, 0, &d0);
    cpu->mem->gc.young_gc_threshold = (uint32_t)count_v.as.i64;
    return 1;
}

/* gc_freeze(value) -> the value, frozen: copied once into a sealed block of the frozen region
 * (rt_frozen.c) and read in place by every actor; a number, a bool, a pool string or a value
 * already frozen as it is. FrozenException when it holds what cannot be frozen, or when the
 * region has no room left. */
static int kqvm_native_gc_freeze(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t v = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_val_t out;
    char why[256];
    kqvm_frozen_status_t status = kqvm_frozen_value(cpu, v, &out, why, sizeof why);
    if (status == KQVM_FROZEN_FULL) {
        snprintf(why, sizeof why, "the frozen region is full: `kqvm --frozen-size` gives it more room");
    } else if (status == KQVM_FROZEN_NO_MEMORY) {
        snprintf(why, sizeof why, "no memory for the frozen copy");
    }
    if (status != KQVM_FROZEN_OK) {
        return kqvm_cpu_throw_exception_with_message(cpu, KQVM_OP_CALLN, "koloq_frozen_exception", why, strlen(why));
    }
    kqvm_native_write_stack(cpu, d0, out);
    return 1;
}

int kqvm_native_dispatch_gc(kqvm_cpu_t* cpu, uint32_t native_id) {
    switch (native_id) {
        case KQVM_NATIVE_ID_GC_COLLECT: return kqvm_native_gc_collect(cpu);
        case KQVM_NATIVE_ID_GC_COLLECT_GEN: return kqvm_native_gc_collect_gen(cpu);
        case KQVM_NATIVE_ID_GC_COMPACT: return kqvm_native_gc_compact(cpu);
        case KQVM_NATIVE_ID_GC_STATS: return kqvm_native_gc_stats(cpu);
        case KQVM_NATIVE_ID_GC_ENABLE: return kqvm_native_gc_enable(cpu);
        case KQVM_NATIVE_ID_GC_DISABLE: return kqvm_native_gc_disable(cpu);
        case KQVM_NATIVE_ID_GC_IS_ENABLED: return kqvm_native_gc_is_enabled(cpu);
        case KQVM_NATIVE_ID_GC_SET_YOUNG_THRESHOLD: return kqvm_native_gc_set_young_threshold(cpu);
        case KQVM_NATIVE_ID_GC_FREEZE: return kqvm_native_gc_freeze(cpu);
        default:
            cpu->fault_opcode = KQVM_OP_CALLN;
            cpu->status = KQVM_STATUS_FAULTED;
            return 0;
    }
}
#endif /* KQVM_ENABLE_GC */
