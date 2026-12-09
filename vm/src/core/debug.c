/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
#include "kqvm/debug.h"
#include "kqvm/dap.h"

#if KQVM_ENABLE_DEBUG

int kqvm_debug_on_instruction(struct kqvm_cpu* cpu) {
    /* One test when no debugger is attached (kqvm-dbg run as a plain VM). */
    return kqvm_dap_active ? kqvm_dap_on_instruction(cpu) : 0;
}

void kqvm_debug_on_exception(struct kqvm_cpu* cpu, uint64_t exc_obj_addr, uint32_t word, int caught) {
    if (kqvm_dap_active) {
        kqvm_dap_on_exception(cpu, exc_obj_addr, word, caught);
    }
}

size_t kqvm_debug_gc_pins(struct kqvm_mem* mem, uint64_t* out, size_t cap) {
    return kqvm_dap_active && KQVM_DBG_LOAD(&kqvm_debug_mem_watch) ? kqvm_dap_gc_pins(mem, out, cap) : 0;
}

void kqvm_debug_on_wait(struct kqvm_cpu* cpu, int entering) {
    if (kqvm_dap_active) {
        kqvm_dap_on_exec(cpu, !entering);   /* a wait in place: its thread no longer runs it */
    }
}

void kqvm_debug_on_run(struct kqvm_cpu* cpu, int running) {
    if (kqvm_dap_active) {
        kqvm_dap_on_exec(cpu, running);
    }
}

void kqvm_debug_on_actor_spawn(struct kqvm_cpu* cpu) {
    if (kqvm_dap_active) {
        kqvm_dap_on_actor_spawned(cpu);
    }
}

volatile int kqvm_debug_mem_watch = 0;

void kqvm_debug_on_mem_access(struct kqvm_mem* mem, size_t address, size_t size, int is_write) {
    if (kqvm_dap_active) {
        kqvm_dap_on_mem_access(mem, address, size, is_write);
    }
}

#endif
