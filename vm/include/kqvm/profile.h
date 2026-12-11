/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
#ifndef KQVM_PROFILE_H
#define KQVM_PROFILE_H

/* The execution profiler of `bin/kqvm-prof`:
 * where a program's time goes, by call stack, by Koloq function, by opcode and by native.
 *
 * Built only into `bin/kqvm-prof` (`make bin/kqvm-prof`, -DKQVM_ENABLE_PROFILE=1): in every other
 * binary the hooks below expand to nothing, so the release `kqvm` pays nothing.
 *
 * The model: a CALLING CONTEXT TREE. Each node is a function in the context of its callers
 * (main > compile > parse_expr is not main > check > parse_expr); a native call and a
 * collection are nodes too (`[native 0x1402]`, `[gc young]`), children of the frame that made
 * them. Every node counts its SELF time (the time the frame was on top of the stack), its
 * instructions and the heap allocations made while it was on top. From the tree:
 *   - per function: self time, INCLUSIVE time (self plus everything below it; a recursive
 *     function counted once per stack, never twice), and "self + natives + gc" (its self time
 *     and that of the natives and collections it ran itself -- the self time of the previous
 *     profiler, kept to compare);
 *   - per function, its callers and its callees, with their inclusive times;
 *   - the stacks themselves (the flame graph's input), with KQVM_PROFILE_STACKS=<file>: one line
 *     per stack, `main;compile;parse_expr <self ns>` (the "folded" format of flamegraph.pl,
 *     speedscope, Firefox Profiler).
 * The stack is read from the VM (`vm->depth`, maintained by every call, return and unwind):
 * one shadow stack per VM, so actors that take turns on a worker keep their stacks apart.
 * Each worker thread keeps its own state (no lock on a hook), merged at the dump; a VM run that
 * ends (a message done or suspended) leaves the thread charging nobody until its next
 * instruction, so a worker's idle time is no function's. The report has a line per thread
 * (what it ran, its CPU time, its runs). With KQVM_PROFILE_CPU=1, each native's CPU time too
 * (two clock reads a call, off by default): `wall - cpu` is the time it waited (a read, a
 * sleep, an await). With KQVM_PROFILE_TIMELINE=<microseconds>, every frame that lasted that
 * long is a span of the file's timeline (its thread, function, start, length).
 *
 * Report (stderr at exit, or the file KQVM_PROFILE_OUT):
 *   - the function table by inclusive time, then by self time (KQVM_PROFILE_TOP=n functions,
 *     25 by default, 0: all); the section "=== kqvm function profile (instructions) ===" keeps
 *     the line form `count share function` that vm/bench/profile_growth.py reads;
 *   - KQVM_PROFILE_CALLERS=<function>: its callers and its callees;
 *   - per native, per opcode, and with KQVM_PROFILE_NGRAMS=1 each pair of consecutive opcodes.
 * Times are wall time (profile.c's prof_clock), read when the top of a stack changes; the total
 * is every thread's, summed. It costs about twice a plain run, and holds one calling context
 * tree per thread (merged into the biggest at the dump). KQVM_PROFILE_MODE=sampled instead counts
 * down PROF_TICK_INSTRUCTIONS between two clock reads (kqvm_profile_tick) and samples the VM's
 * stack every KQVM_PROFILE_PERIOD_US: about 10 % of a plain run.
 */

#include <stddef.h>
#include <stdint.h>

#ifndef KQVM_ENABLE_PROFILE
#define KQVM_ENABLE_PROFILE 0
#endif

/* The kinds of collection, each its own frame. */
enum {
    KQVM_PROFILE_GC_YOUNG = 0,
    KQVM_PROFILE_GC_MATURE,
    KQVM_PROFILE_GC_OLD,
    KQVM_PROFILE_GC_FULL,
    KQVM_PROFILE_GC_COMPACT,
    KQVM_PROFILE_GC_KINDS
};

#if KQVM_ENABLE_PROFILE

struct kqvm_fn;
struct kqvm_vm;

/* An instruction of `fn` with opcode `op` is about to run, `vm->depth` frames deep. */
void kqvm_profile_op(const struct kqvm_vm* vm, const struct kqvm_fn* fn, unsigned op);
/* Sampling mode (KQVM_PROFILE_MODE=sampled): no hook per instruction but a countdown in the VM;
 * at zero, the clock is read, and when a period has passed the real stack (vm->calls[] and
 * `fn`) is charged the time since the last sample. */
extern int kqvm_profile_sampled;
uint32_t kqvm_profile_tick(const struct kqvm_vm* vm, const struct kqvm_fn* fn, const uint32_t* pc, unsigned op);
/* A native call starts and ends: a frame `[native <id>]` above the running function. */
uint64_t kqvm_profile_native_begin(const struct kqvm_vm* vm, uint32_t native_id);
void kqvm_profile_native_end(const struct kqvm_vm* vm, uint32_t native_id, uint64_t began);
/* The thread blocks for a reply (an await of the root, a call) outside a native, and wakes: the
 * interval is a frame `[wait reply]` above the function that waits, out of its self time --
 * sampled, no instruction runs to sample it; without this, the next sample charged it all to that
 * function. 0 from begin: nothing to end. */
uint64_t kqvm_profile_wait_begin(void);
void kqvm_profile_wait_end(uint64_t began);
/* A collection starts and ends: a frame `[gc <kind>]` above what triggered it. */
void kqvm_profile_gc_begin(int kind);
void kqvm_profile_gc_end(void);
/* A VM run ended (a message done or suspended, the program's main returned): the thread
 * runs nothing until its next instruction, and the time it waits is nobody's. `finished`:
 * the message (or main) is done, its frames end now (KQVM_PROFILE_TIMELINE's spans). */
void kqvm_profile_yield(int finished);
/* A collection of kind `kind` (KQVM_PROFILE_GC_*) of `cpu`'s heap ends: a point of the heap's curve,
 * and its contents by type when it is the peak after a collection of every generation. */
struct kqvm_cpu;
void kqvm_profile_heap(struct kqvm_cpu* cpu, int kind);
/* A heap allocation of `bytes` payload bytes, made for the frame on top. */
void kqvm_profile_alloc(struct kqvm_cpu* cpu, size_t bytes);
/* `freeze` copied a value into the block [start, start + size) of the frozen region, now sealed:
 * the region's numbers, the block's objects by type, and the site that ran it. */
void kqvm_profile_frozen(struct kqvm_cpu* cpu, uint64_t start, uint64_t size);
/* The program's path, for the report's head. */
void kqvm_profile_set_program(const char* path);
/* Writes the report (stderr, or KQVM_PROFILE_OUT), and the stacks (KQVM_PROFILE_STACKS). */
void kqvm_profile_dump(void);

/* The window counted (KQVM_PROFILE_START=paused starts paused): pause stops every count, resume
 * opens a window again. The natives `profile_pause` and `profile_resume` of `lang.actor`. */
extern volatile int kqvm_profile_paused;
void kqvm_profile_pause(void);
void kqvm_profile_resume(void);
/* SIGTERM (CTRL_BREAK on Windows) writes the profile, then ends the process with 143: installed
 * after the signals' own handlers (main.c), which it replaces for SIGTERM. */
void kqvm_profile_watch_end(void);

/* One decrement and one branch per instruction, on a local of the interpreter loop
 * (`prof_left`, kqvm_vm_run): the hook returns how many instructions until it is called again --
 * 1 in instrumented mode, PROF_TICK_INSTRUCTIONS in sampled mode. */
#define KQVM_PROFILE_OP(vm, fn, pc, op)                                                  \
    do {                                                                            \
        if (--prof_left == 0) prof_left = kqvm_profile_tick((vm), (fn), (pc), (op));     \
    } while (0)
/* sampled: the countdown of the allocating CPU (kqvm_cpu_t.prof_alloc_left) tested inline, the hook
 * called once per interval; instrumented: every allocation */
#define KQVM_PROFILE_ALLOC(cpu, bytes)                                                            \
    do {                                                                                         \
        if (kqvm_profile_sampled && (cpu)->prof_alloc_left > (uint64_t)(bytes))                  \
            (cpu)->prof_alloc_left -= (uint64_t)(bytes);                                         \
        else                                                                                     \
            kqvm_profile_alloc((cpu), (bytes));                                                   \
    } while (0)
/* The object an allocation sample took (its header marked, its birthplace kept), and a
 * marked object a compaction moved */
struct kqvm_mem;
void kqvm_profile_allocated(struct kqvm_cpu* cpu, size_t addr);
void kqvm_profile_moved(const struct kqvm_mem* mem, uint64_t old_header, uint64_t new_header);
#define KQVM_PROFILE_ALLOCATED(cpu, addr)                                                         \
    do {                                                                                         \
        if ((cpu)->prof_alloc_site != 0) kqvm_profile_allocated((cpu), (addr));                  \
    } while (0)
#define KQVM_PROFILE_MOVED(mem, old_header, new_header)                                           \
    do {                                                                                         \
        if (((const kqvm_obj_header_t*)((mem)->buf + (new_header)))->gc_survived & KQVM_GC_PROF_SAMPLED) \
            kqvm_profile_moved((mem), (old_header), (new_header));                                \
    } while (0)
#define KQVM_PROFILE_GC_BEGIN(kind) kqvm_profile_gc_begin(kind)
#define KQVM_PROFILE_GC_END() kqvm_profile_gc_end()
#define KQVM_PROFILE_HEAP(cpu, kind) kqvm_profile_heap((cpu), (kind))
#define KQVM_PROFILE_YIELD(finished) kqvm_profile_yield(finished)
#define KQVM_PROFILE_WAIT_BEGIN() kqvm_profile_wait_begin()
#define KQVM_PROFILE_WAIT_END(began) kqvm_profile_wait_end(began)
#define KQVM_PROFILE_FROZEN(cpu, start, size) kqvm_profile_frozen((cpu), (start), (size))

#else

#define KQVM_PROFILE_OP(vm, fn, pc, op) ((void)0)
#define KQVM_PROFILE_ALLOC(cpu, bytes) ((void)0)
#define KQVM_PROFILE_GC_BEGIN(kind) ((void)0)
#define KQVM_PROFILE_GC_END() ((void)0)
#define KQVM_PROFILE_HEAP(cpu, kind) ((void)0)
#define KQVM_PROFILE_FROZEN(cpu, start, size) ((void)0)
#define KQVM_PROFILE_ALLOCATED(cpu, addr) ((void)0)
#define KQVM_PROFILE_MOVED(mem, old_header, new_header) ((void)0)
#define KQVM_PROFILE_YIELD(finished) ((void)0)
#define KQVM_PROFILE_WAIT_BEGIN() ((uint64_t)0)
#define KQVM_PROFILE_WAIT_END(began) ((void)(began))

#endif /* KQVM_ENABLE_PROFILE */

#endif /* KQVM_PROFILE_H */
