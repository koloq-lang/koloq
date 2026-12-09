/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* `random` (2 ids): a single global SplitMix64 generator
 * shared by every caller in the whole VM process (see
 * kqvm_random_module_init's own doc comment, cpu.h, for why this module
 * needs real cross-thread synchronization a
 * single-threaded interpreter never has to consider). Lazily seeded from the clock
 * on first use if `random.seed()` was never called explicitly, so an
 * un-seeded program still gets a non-degenerate sequence; under `kqvm --deterministic`,
 * from the run's seed instead, so that the run replays.
 */
#include "kqvm/native.h"

#if KQVM_ENABLE_RANDOM
#include "kqvm/opcode.h"
#include "kqvm/pal.h"
#include "kqvm/determinism.h"

#define KQVM_NATIVE_ID_RANDOM_SEED 0x0801u
#define KQVM_NATIVE_ID_RANDOM_NEXT 0x0802u

static pal_mutex_t* g_kqvm_random_mutex = NULL;
static uint64_t g_kqvm_random_state = 0;
static int g_kqvm_random_seeded = 0;

void kqvm_random_module_init(void) {
    if (g_kqvm_random_mutex == NULL) {
        g_kqvm_random_mutex = pal_mutex_create();
    }
}

void kqvm_random_module_destroy(void) {
    pal_mutex_destroy(g_kqvm_random_mutex);
    g_kqvm_random_mutex = NULL;
    g_kqvm_random_state = 0;
    g_kqvm_random_seeded = 0;
}

static void kqvm_random_seed_locked(uint64_t value) {
    g_kqvm_random_state = value;
    g_kqvm_random_seeded = 1;
}

static uint64_t kqvm_random_next_locked(void) {
    if (!g_kqvm_random_seeded) {
        kqvm_random_seed_locked(kqvm_det_on() ? kqvm_det_stream_start(KQVM_DET_STREAM_RANDOM)
                                            : (uint64_t)pal_time_monotonic_ns());
    }
    g_kqvm_random_state += 0x9E3779B97F4A7C15ULL;
    uint64_t z = g_kqvm_random_state;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    z = z ^ (z >> 31);
    return z;
}

static int kqvm_native_random_seed(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t arg = kqvm_native_read_stack(cpu, 0, &d0);
    pal_mutex_lock(g_kqvm_random_mutex);
    kqvm_random_seed_locked(arg.as.u64);
    pal_mutex_unlock(g_kqvm_random_mutex);
    return 1;
}

static int kqvm_native_random_next(kqvm_cpu_t* cpu) {
    pal_mutex_lock(g_kqvm_random_mutex);
    uint64_t next = kqvm_random_next_locked();
    pal_mutex_unlock(g_kqvm_random_mutex);
    kqvm_native_write_stack(cpu, 0, kqvm_val_i64(KQVM_TYPE_UINT64, (int64_t)next));
    return 1;
}

int kqvm_native_dispatch_random(kqvm_cpu_t* cpu, uint32_t native_id) {
    switch (native_id) {
        case KQVM_NATIVE_ID_RANDOM_SEED: return kqvm_native_random_seed(cpu);
        case KQVM_NATIVE_ID_RANDOM_NEXT: return kqvm_native_random_next(cpu);
        default:
            cpu->fault_opcode = KQVM_OP_CALLN;
            cpu->status = KQVM_STATUS_FAULTED;
            return 0;
    }
}
#endif /* KQVM_ENABLE_RANDOM */
