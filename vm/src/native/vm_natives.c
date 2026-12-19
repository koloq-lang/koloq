/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* `lang.vm` (0x1F01-0x1F02): what a program reads of the VM it runs in -- its heaps, its
 * collections, its actors and their mailboxes (kqvm_vm_metrics_collect, rt_admin.c), or the
 * calling actor's alone (kqvm_vm_metrics_own). Reads only. */
#include <stdio.h>

#include "kqvm/actor.h"
#include "kqvm/cpu.h"
#include "kqvm/native.h"
#include "kqvm/opcode.h"

#define KQVM_NATIVE_ID_VM_METRICS 0x1F01u
#define KQVM_NATIVE_ID_VM_OWN 0x1F02u

/* The fields of lang.vm.VmMetrics, "|"-joined in the order the struct declares them (vm.kq
 * unpacks them); the durations in seconds. */
static int kqvm_native_vm_write(kqvm_cpu_t* cpu, const kqvm_vm_metrics_t* m) {
    char packed[384];
    int len = snprintf(packed, sizeof(packed), "%llu|%llu|%llu|%.17g|%.17g|%lu|%lu|%llu|%lu",
                       (unsigned long long)m->heap_size, (unsigned long long)m->heap_used,
                       (unsigned long long)m->gc_count, (double)m->gc_time_ns / 1e9,
                       (double)m->gc_pause_max_ns / 1e9, (unsigned long)m->actors, (unsigned long)m->heaps_held,
                       (unsigned long long)m->mailbox_total, (unsigned long)m->mailbox_max);
    uint64_t addr = kqvm_cpu_alloc_string_result(cpu, packed, (size_t)len);
    kqvm_native_write_stack(cpu, 0, kqvm_val_address(KQVM_TYPE_STRING, addr));
    return 1;
}

/* vm_metrics() -> string: the whole program. */
static int kqvm_native_vm_metrics(kqvm_cpu_t* cpu) {
    kqvm_vm_metrics_t m;
    (void)kqvm_vm_metrics_collect(cpu, &m);
    return kqvm_native_vm_write(cpu, &m);
}

/* vm_own() -> string: the calling actor alone. */
static int kqvm_native_vm_own(kqvm_cpu_t* cpu) {
    kqvm_vm_metrics_t m;
    kqvm_vm_metrics_own(cpu, &m);
    return kqvm_native_vm_write(cpu, &m);
}

int kqvm_native_dispatch_vm(kqvm_cpu_t* cpu, uint32_t native_id) {
    switch (native_id) {
        case KQVM_NATIVE_ID_VM_METRICS: return kqvm_native_vm_metrics(cpu);
        case KQVM_NATIVE_ID_VM_OWN: return kqvm_native_vm_own(cpu);
        default:
            cpu->fault_opcode = KQVM_OP_CALLN;
            cpu->status = KQVM_STATUS_FAULTED;
            return 0;
    }
}
