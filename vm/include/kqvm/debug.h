/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
#ifndef KQVM_DEBUG_H
#define KQVM_DEBUG_H

/* Debug hook seams. When KQVM_ENABLE_DEBUG=0 (the
 * `kqvm` release build) these compile to nothing -- not a call, not a
 * branch, not even a cheap pointer check, so the release VM pays
 * nothing for them. When KQVM_ENABLE_DEBUG=1 (`kqvm-dbg`) they call into
 * real hook functions (breakpoints, stepping, data breakpoints, the
 * exception filters: src/debug/dap_server.c). Both `kqvm` and `kqvm-dbg` compile this exact same header and the
 * exact same call sites -- only the macro expansion differs.
 */

#include <stddef.h>
#include <stdint.h>

#include "kqvm/kqvm_config.h"

struct kqvm_cpu; /* forward declaration, avoids a cpu.h <-> debug.h cycle */

#if KQVM_ENABLE_DEBUG

/* Nonzero when the CPU must stop before this instruction (an actor the
 * debugger terminated: its status is set already). */
int kqvm_debug_on_instruction(struct kqvm_cpu* cpu);
/* A load or store of `size` bytes at `address` in `mem` (data
 * breakpoints). Called only while kqvm_debug_mem_watch is set: the
 * debugger sets it while a data breakpoint exists, so the per-access cost
 * is one test otherwise. */
/* A field of the debugger that a thread of the VM reads without a lock while the request thread
 * writes it (under the session's lock): every access whole -- relaxed atomics, a volatile access
 * under MSVC (as KQVM_RTTI_COMMITTED). Only kqvm-dbg has a debugger: kqvm and kqvm-prof pay nothing. */
#if defined(_MSC_VER)
#define KQVM_DBG_LOAD(p) (*(p))
#define KQVM_DBG_STORE(p, v) ((void)(*(p) = (v)))
#else
#define KQVM_DBG_LOAD(p) __atomic_load_n((p), __ATOMIC_RELAXED)
#define KQVM_DBG_STORE(p, v) __atomic_store_n((p), (v), __ATOMIC_RELAXED)
#endif
struct kqvm_mem;
extern volatile int kqvm_debug_mem_watch;
void kqvm_debug_on_mem_access(struct kqvm_mem* mem, size_t address, size_t size, int is_write);
/* An exception thrown at TEXT word `word` (kqvm_vm_raise), and whether a
 * handler of the program will catch it (found without unwinding: main's guard, the top-level
 * report, does not count). */
void kqvm_debug_on_exception(struct kqvm_cpu* cpu, uint64_t exc_obj_addr, uint32_t word, int caught);
/* A CPU blocks in place (`entering`) or returns from it (KQVM_DEBUG_WAIT_HOOK). */
void kqvm_debug_on_wait(struct kqvm_cpu* cpu, int entering);
/* A worker starts (`running`) or ends running an actor's message (KQVM_DEBUG_RUN_HOOK). */
void kqvm_debug_on_run(struct kqvm_cpu* cpu, int running);

/* The heap objects the debugger watches in `mem`: GC roots while watched
 * (gc/trace.c). Returns how many were written to `out`. */
size_t kqvm_debug_gc_pins(struct kqvm_mem* mem, uint64_t* out, size_t cap);

/* A new actor's CPU, registered and not run yet (actor.c). */
void kqvm_debug_on_actor_spawn(struct kqvm_cpu* cpu);

/* The hook before each instruction of the frame-register VM, called from its
 * NEXT() with the frame synced into the VM (`vm->fn`, `vm->pc` at the
 * instruction about to run, `vm->base`) and reloaded after --
 * the debugger reads the frames there, and a `setVariable` may write a slot. */
#define KQVM_DEBUG_HOOK(cpu_ptr)                                                   \
    do {                                                                           \
        vm->base = base; vm->fn = fn; vm->pc = pc;                                 \
        if (kqvm_debug_on_instruction(cpu_ptr)) {                                   \
            return (cpu_ptr)->status;                                              \
        }                                                                          \
        base = vm->base; fn = vm->fn; pc = vm->pc; mod = kqvm_vm_module_of(vm, fn); \
    } while (0)

#define KQVM_DEBUG_ACTOR_SPAWN_HOOK(cpu_ptr) kqvm_debug_on_actor_spawn(cpu_ptr)
/* A CPU blocks in place, its thread waiting (a reply, a blocking native run on it), or returns:
 * while it waits, the debugger reads its position, which does not move. */
#define KQVM_DEBUG_WAIT_HOOK(cpu_ptr, entering) kqvm_debug_on_wait((cpu_ptr), (entering))
/* A worker starts or ends running an actor (a message, its resume): during a stop, it starts
 * after the resume. */
#define KQVM_DEBUG_RUN_HOOK(cpu_ptr, running) kqvm_debug_on_run((cpu_ptr), (running))
#define KQVM_DEBUG_EXCEPTION_HOOK(cpu_ptr, exc, word, caught) kqvm_debug_on_exception((cpu_ptr), (exc), (word), (caught))
#define KQVM_MEM_ACCESS_HOOK(mem_ptr, addr, size, is_write)                     \
    do {                                                                      \
        if (KQVM_DBG_LOAD(&kqvm_debug_mem_watch)) {                             \
            kqvm_debug_on_mem_access((mem_ptr), (addr), (size), (is_write));   \
        }                                                                     \
    } while (0)

#else

#define KQVM_DEBUG_HOOK(cpu_ptr) ((void)0)
#define KQVM_DEBUG_ACTOR_SPAWN_HOOK(cpu_ptr) ((void)0)
#define KQVM_DEBUG_WAIT_HOOK(cpu_ptr, entering) ((void)0)
#define KQVM_DEBUG_RUN_HOOK(cpu_ptr, running) ((void)0)
#define KQVM_DEBUG_EXCEPTION_HOOK(cpu_ptr, exc, word, caught) ((void)0)
#define KQVM_MEM_ACCESS_HOOK(mem_ptr, addr, size, is_write) ((void)0)

#endif

#endif /* KQVM_DEBUG_H */
