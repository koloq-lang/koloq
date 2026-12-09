/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* `time` (4 ids, 0x0402-0x0405): wall clock, monotonic
 * clock, sleep, and local UTC offset -- all nanosecond `int64` (the
 * native ids are literally
 * named `SYS_TIME`/`SYS_MONOTONIC`/`SYS_SLEEP`/`SYS_UTC_OFFSET` in the
 * shared catalog, a naming quirk -- they belong to the `time`
 * Tier-1 module, NOT the separate `sys` module (metrics/identity,
 * `0x0410`+), per the VM's own module split).
 *
 * `sys_sleep` runs on the generic "blocking native call" mechanism
 * (`kqvm_cpu_blocking_resume`/`_start`, cpu.h's own doc comment has the
 * full design) -- a worker-dispatched actor's own sleep runs on a
 * background thread and yields instead of stalling every OTHER actor
 * sharing that same worker; root's own sleep (or any sleep when no
 * concurrent scheduler is active) is a plain, synchronous
 * `pal_sleep_ms` -- nothing else is multiplexed onto root's OS thread
 * anyway.
 */
#include "kqvm/native.h"

#if KQVM_ENABLE_TIME
#include "kqvm/opcode.h"
#include "kqvm/pal.h"
#include "kqvm/determinism.h"
#include "kqvm/actor.h"

#define KQVM_NATIVE_ID_TIME_SYS_TIME 0x0402u
#define KQVM_NATIVE_ID_TIME_SYS_SLEEP 0x0403u
#define KQVM_NATIVE_ID_TIME_SYS_MONOTONIC 0x0404u
#define KQVM_NATIVE_ID_TIME_SYS_UTC_OFFSET 0x0405u
#define KQVM_NATIVE_ID_TIME_TIMER_CLOCK_MANUAL 0x0406u
#define KQVM_NATIVE_ID_TIME_TIMER_CLOCK_ADVANCE 0x0407u

static int kqvm_native_time_sys_time(kqvm_cpu_t* cpu) {
    kqvm_native_write_stack(cpu, 0, kqvm_val_i64(KQVM_TYPE_INT64, (int64_t)kqvm_clock_wall_ns()));
    return 1;
}

static int kqvm_native_time_sys_monotonic(kqvm_cpu_t* cpu) {
    kqvm_native_write_stack(cpu, 0, kqvm_val_i64(KQVM_TYPE_INT64, (int64_t)kqvm_clock_monotonic_ns()));
    return 1;
}

/* (ns: int64) -> void -- no RESV_IMM at the call site. `ns <= 0` is a
 * no-op, returning at once. `pal_sleep_ms`'s own millisecond
 * granularity is the only sleep primitive this PAL exposes; a positive
 * sub-millisecond request is rounded UP to 1ms rather than truncated to a
 * no-op, so "sleep for some positive ns" never silently becomes "don't
 * sleep at all" -- the real conformance programs only ever request whole
 * milliseconds anyway (0, 1, 5), so this rounding never actually applies
 * to them.
 */
typedef struct {
    int64_t ns;
} kqvm_sys_sleep_ctx_t;

static kqvm_val_t kqvm_sys_sleep_work(kqvm_cpu_t* cpu, void* raw_ctx, int* out_faulted) {
    (void)cpu;
    kqvm_sys_sleep_ctx_t* ctx = (kqvm_sys_sleep_ctx_t*)raw_ctx;
    int64_t ns = ctx->ns;
    pal_free(ctx);
    *out_faulted = 0;
    if (ns > 0) {
        uint64_t ms64 = (uint64_t)ns / 1000000ULL;
        if (ms64 == 0) {
            ms64 = 1;
        } else if (ms64 > 0xFFFFFFFFu) {
            ms64 = 0xFFFFFFFFu;
        }
        pal_sleep_ms((uint32_t)ms64);
    }
    return kqvm_val_none();
}

static int kqvm_native_time_sys_sleep(kqvm_cpu_t* cpu) {
    if (kqvm_cpu_blocking_resume(cpu, KQVM_NATIVE_ID_TIME_SYS_SLEEP)) {
        return 1;
    }
    size_t d0;
    kqvm_val_t ns_v = kqvm_native_read_stack(cpu, 0, &d0);
    if (kqvm_det_on()) {
        return kqvm_cpu_sleep_virtual(cpu, KQVM_NATIVE_ID_TIME_SYS_SLEEP, ns_v.as.i64);
    }
    kqvm_sys_sleep_ctx_t* ctx = (kqvm_sys_sleep_ctx_t*)pal_alloc(sizeof(kqvm_sys_sleep_ctx_t));
    if (ctx == NULL) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    ctx->ns = ns_v.as.i64;
    return kqvm_cpu_blocking_start(cpu, KQVM_NATIVE_ID_TIME_SYS_SLEEP, 0, 0, kqvm_sys_sleep_work, ctx);
}

static int kqvm_native_time_sys_utc_offset(kqvm_cpu_t* cpu) {
    /* the deterministic mode is in UTC: the same run on every machine */
    kqvm_native_write_stack(cpu, 0, kqvm_val_i64(KQVM_TYPE_INT64, kqvm_det_on() ? 0 : pal_time_utc_offset_ns()));
    return 1;
}

/* `timer_clock_manual() -> void`: the actors' timers on the test bench's clock from now on
 * (Actor Mesh 9.6 rule 10): they fire only as `timer_clock_advance` moves it; the time of the system,
 * an `await`'s deadline, stay real. Nothing without a timer manager. */
static int kqvm_native_time_timer_clock_manual(kqvm_cpu_t* cpu) {
    if (cpu->actor_registry != NULL && cpu->actor_registry->timers != NULL) {
        kqvm_timer_manager_set_manual(cpu->actor_registry->timers);
    }
    return 1;
}

/* `timer_clock_advance(ms: int64) -> void`: the test bench's clock `ms` milliseconds on, the timers
 * then due firing in the order of their deadlines (0 or less: none); nothing before
 * `timer_clock_manual`. */
static int kqvm_native_time_timer_clock_advance(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t ms = kqvm_native_read_stack(cpu, 0, &d0);
    if (ms.as.i64 > 0 && cpu->actor_registry != NULL && cpu->actor_registry->timers != NULL) {
        kqvm_timer_manager_advance(cpu->actor_registry->timers, (uint64_t)ms.as.i64);
    }
    return 1;
}

int kqvm_native_dispatch_time(kqvm_cpu_t* cpu, uint32_t native_id) {
    switch (native_id) {
        case KQVM_NATIVE_ID_TIME_SYS_TIME: return kqvm_native_time_sys_time(cpu);
        case KQVM_NATIVE_ID_TIME_SYS_MONOTONIC: return kqvm_native_time_sys_monotonic(cpu);
        case KQVM_NATIVE_ID_TIME_SYS_SLEEP: return kqvm_native_time_sys_sleep(cpu);
        case KQVM_NATIVE_ID_TIME_SYS_UTC_OFFSET: return kqvm_native_time_sys_utc_offset(cpu);
        case KQVM_NATIVE_ID_TIME_TIMER_CLOCK_MANUAL: return kqvm_native_time_timer_clock_manual(cpu);
        case KQVM_NATIVE_ID_TIME_TIMER_CLOCK_ADVANCE: return kqvm_native_time_timer_clock_advance(cpu);
        default:
            cpu->fault_opcode = KQVM_OP_CALLN;
            cpu->status = KQVM_STATUS_FAULTED;
            return 0;
    }
}
#endif /* KQVM_ENABLE_TIME */
