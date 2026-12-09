/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* `signal` (5 ids, 0x1101-0x1105: 0x1105 `signal_interrupt`, koloq-repl's R3): OS signal
 * interception, default-restoration, masking, and self-emission.
 * Delivery model (matches signal.md's own design intent: "delivery as a
 * message to an actor", never a reentrant handler call) and the whole
 * async-signal-safety-critical machinery (the real OS handler, the self-
 * pipe, the dedicated delivery thread, the actual mailbox posting) live
 * in `kqvm_signal_manager_*` (cpu.c) and PAL (`pal_signal_*`, pal.h) --
 * this file is pure CALN ABI plumbing over that engine-level API, exactly
 * like every other native module's own split between "reads/writes the
 * operand stack" and "does the real work".
 *
 * Every native here returns `false` (never faults) on any failure --
 * unavailable on this platform, `sig` not interceptable (`SIGKILL`/
 * `SIGSTOP`), or `SIGUSR1` (reserved by this runtime's own fault-
 * escalation mechanism) -- natives never throw; the pure-Koloq `signal`
 * module raises `SignalException` itself, the convention established
 * by `convert`/`os`/`sys` too.
 */
#include "kqvm/native.h"

#if KQVM_ENABLE_SIGNAL
#include "kqvm/opcode.h"

#define KQVM_NATIVE_ID_SIGNAL_NOTIFY 0x1101u
#define KQVM_NATIVE_ID_SIGNAL_RESET 0x1102u
#define KQVM_NATIVE_ID_SIGNAL_RAISE 0x1103u
#define KQVM_NATIVE_ID_SIGNAL_IGNORE 0x1104u
#define KQVM_NATIVE_ID_SIGNAL_INTERRUPT 0x1105u

/* (sig: int32, target: actor_ref) -> bool. */
static int kqvm_native_signal_notify(kqvm_cpu_t* cpu) {
    size_t d0, d1;
    kqvm_val_t sig_v = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_val_t target_v = kqvm_native_read_stack(cpu, d0, &d1);
    int ok = kqvm_signal_manager_notify((int32_t)sig_v.as.i64, target_v.as.u64);
    kqvm_native_write_stack(cpu, d0 + d1, kqvm_val_bool(ok));
    return 1;
}

static int kqvm_native_signal_reset(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t sig_v = kqvm_native_read_stack(cpu, 0, &d0);
    int ok = kqvm_signal_manager_reset((int32_t)sig_v.as.i64);
    kqvm_native_write_stack(cpu, d0, kqvm_val_bool(ok));
    return 1;
}

static int kqvm_native_signal_raise(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t sig_v = kqvm_native_read_stack(cpu, 0, &d0);
    int ok = kqvm_signal_manager_raise((int32_t)sig_v.as.i64);
    kqvm_native_write_stack(cpu, d0, kqvm_val_bool(ok));
    return 1;
}

static int kqvm_native_signal_ignore(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t sig_v = kqvm_native_read_stack(cpu, 0, &d0);
    int ok = kqvm_signal_manager_ignore((int32_t)sig_v.as.i64);
    kqvm_native_write_stack(cpu, d0, kqvm_val_bool(ok));
    return 1;
}

/* (sig: int32) -> bool: the calling CPU's code interrupted by `sig`. */
static int kqvm_native_signal_interrupt(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t sig_v = kqvm_native_read_stack(cpu, 0, &d0);
    int ok = kqvm_signal_manager_interrupt((int32_t)sig_v.as.i64, cpu);
    kqvm_native_write_stack(cpu, d0, kqvm_val_bool(ok));
    return 1;
}

int kqvm_native_dispatch_signal(kqvm_cpu_t* cpu, uint32_t native_id) {
    switch (native_id) {
        case KQVM_NATIVE_ID_SIGNAL_NOTIFY: return kqvm_native_signal_notify(cpu);
        case KQVM_NATIVE_ID_SIGNAL_RESET: return kqvm_native_signal_reset(cpu);
        case KQVM_NATIVE_ID_SIGNAL_RAISE: return kqvm_native_signal_raise(cpu);
        case KQVM_NATIVE_ID_SIGNAL_IGNORE: return kqvm_native_signal_ignore(cpu);
        case KQVM_NATIVE_ID_SIGNAL_INTERRUPT: return kqvm_native_signal_interrupt(cpu);
        default:
            cpu->fault_opcode = KQVM_OP_CALLN;
            cpu->status = KQVM_STATUS_FAULTED;
            return 0;
    }
}
#endif /* KQVM_ENABLE_SIGNAL */
