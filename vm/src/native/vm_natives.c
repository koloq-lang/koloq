/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* `lang.vm` (0x1F01-0x1F04): what a program reads of the VM it runs in -- its heaps, its
 * collections, its actors and their mailboxes (kqvm_vm_metrics_collect, rt_admin.c), or the
 * calling actor's alone (kqvm_vm_metrics_own) -- and of itself: its package and the names it
 * declares on the bus, from its metadata section (program.c). Reads only. */
#include <stdio.h>
#include <string.h>

#include "kqvm/actor.h"
#include "kqvm/cpu.h"
#include "kqvm/native.h"
#include "kqvm/opcode.h"
#include "kqvm/vm.h"

#define KQVM_NATIVE_ID_VM_METRICS 0x1F01u
#define KQVM_NATIVE_ID_VM_OWN 0x1F02u
#define KQVM_NATIVE_ID_VM_PACKAGE 0x1F03u
#define KQVM_NATIVE_ID_VM_BUS_NAMES 0x1F04u

/* The fields of lang.vm.VmMetrics, "|"-joined in the order the struct declares them (vm.kq
 * unpacks them); the durations in seconds. The links' fields come last (an addition at the end:
 * a reader of the first nine ignores them). */
static int kqvm_native_vm_write(kqvm_cpu_t* cpu, const kqvm_vm_metrics_t* m) {
    char packed[768];
    int len = snprintf(packed, sizeof(packed), "%llu|%llu|%llu|%.17g|%.17g|%lu|%lu|%llu|%lu",
                       (unsigned long long)m->heap_size, (unsigned long long)m->heap_used,
                       (unsigned long long)m->gc_count, (double)m->gc_time_ns / 1e9,
                       (double)m->gc_pause_max_ns / 1e9, (unsigned long)m->actors, (unsigned long)m->heaps_held,
                       (unsigned long long)m->mailbox_total, (unsigned long)m->mailbox_max);
    const uint64_t links[] = {m->link_sent,         m->link_received,        m->link_refused[0],
                              m->link_refused[1],   m->link_refused[2],      m->link_refused[3],
                              m->link_refused[4],   m->link_refused[5],      m->link_refused[6],
                              m->link_refused[7],   m->link_expired_dropped, m->link_late_dropped,
                              m->link_opened,       m->link_lost};
    for (size_t i = 0; i < sizeof(links) / sizeof(links[0]) && len > 0 && (size_t)len < sizeof(packed); i++) {
        len += snprintf(packed + len, sizeof(packed) - (size_t)len, "|%llu", (unsigned long long)links[i]);
    }
    uint64_t addr = kqvm_cpu_alloc_string_result(cpu, packed, strlen(packed));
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

/* The program the calling code belongs to: module 0 of the modules a loaded program lists. */
static const kqvm_prog_t* kqvm_native_vm_program(kqvm_cpu_t* cpu) {
    const kqvm_vm_t* vm = (const kqvm_vm_t*)cpu->vm;
    if (vm == NULL || vm->prog == NULL) {
        return NULL;
    }
    if (vm->prog->modules != NULL && vm->prog->module_count > 0 && vm->prog->modules[0] != NULL) {
        return vm->prog->modules[0];
    }
    return vm->prog;
}

static int kqvm_native_vm_text(kqvm_cpu_t* cpu, const char* text) {
    if (text == NULL) {
        text = "";
    }
    uint64_t addr = kqvm_cpu_alloc_string_result(cpu, text, strlen(text));
    kqvm_native_write_stack(cpu, 0, kqvm_val_address(KQVM_TYPE_STRING, addr));
    return 1;
}

/* vm_package() -> string: `name\nversion` of the program's package, "" without one. */
static int kqvm_native_vm_package(kqvm_cpu_t* cpu) {
    const kqvm_prog_t* prog = kqvm_native_vm_program(cpu);
    return kqvm_native_vm_text(cpu, prog != NULL ? prog->package : NULL);
}

/* vm_bus_names() -> string: a line `name\tkind\tcontract,...` per name the program declares
 * on the bus, "" without any. */
static int kqvm_native_vm_bus_names(kqvm_cpu_t* cpu) {
    const kqvm_prog_t* prog = kqvm_native_vm_program(cpu);
    return kqvm_native_vm_text(cpu, prog != NULL ? prog->bus_names : NULL);
}

int kqvm_native_dispatch_vm(kqvm_cpu_t* cpu, uint32_t native_id) {
    switch (native_id) {
        case KQVM_NATIVE_ID_VM_METRICS: return kqvm_native_vm_metrics(cpu);
        case KQVM_NATIVE_ID_VM_OWN: return kqvm_native_vm_own(cpu);
        case KQVM_NATIVE_ID_VM_PACKAGE: return kqvm_native_vm_package(cpu);
        case KQVM_NATIVE_ID_VM_BUS_NAMES: return kqvm_native_vm_bus_names(cpu);
        default:
            cpu->fault_opcode = KQVM_OP_CALLN;
            cpu->status = KQVM_STATUS_FAULTED;
            return 0;
    }
}
