/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* The mask of a limited actor: the natives and the runtime calls it may not make, and the
 * globals it may not write (Actor Mesh specification 7.3 rules 9 to 11).
 *
 * A mask is made once, never changes and is shared: an actor's CPU points to one, or to none
 * for an ordinary actor. It is given when the actor is created and never taken away; the
 * actors a limited actor creates have at least its mask. A program run with `kqvm --limit`
 * puts one on its root, which every actor then inherits.
 *
 * The natives are sorted in four classes by their number: what touches nothing outside the
 * process, a service a host always grants (the time, randomness, the log), the system (files,
 * the network, processes, the environment, the terminal), the whole process (exit, dynamic
 * libraries, the FFI, collection control, the administration of the actors). A mask refuses
 * classes, and numbers more or fewer.
 *
 * The test is made where a call leaves the interpreter for a native or a runtime call
 * (CALLN, SYSCALL): one load and one branch for an actor without a mask. */
#ifndef KQVM_NATIVE_MASK_H
#define KQVM_NATIVE_MASK_H

#include <stdint.h>

/* The classes of the natives, and their bits in a mask's refused classes. */
#define KQVM_NATIVE_PURE    0u  /* nothing outside the process: text, collections, math, crypto */
#define KQVM_NATIVE_SERVICE 1u  /* what a host always grants: the time, randomness, the log */
#define KQVM_NATIVE_SYSTEM  2u  /* the system: files, the network, processes, the environment */
#define KQVM_NATIVE_PROCESS 3u  /* the whole process: exit, dynamic libraries, the FFI, administration */
#define KQVM_NATIVE_CLASS_BIT(c) (1u << (c))

/* A runtime call (SYSCALL) is tested in the same set, at this offset past every native. */
#define KQVM_MASK_SYSCALL_BASE 0x10000u
#define KQVM_MASK_BITS (KQVM_MASK_SYSCALL_BASE + 0x400u)

typedef struct kqvm_native_mask {
    uint32_t classes;                        /* the classes it refuses (KQVM_NATIVE_CLASS_BIT) */
    uint8_t refused[KQVM_MASK_BITS / 8u];     /* one bit per native number, then per runtime call */
} kqvm_native_mask_t;

/* The lock of the masks' table, made once before any actor runs (main.c's module setup). */
void kqvm_native_mask_module_init(void);

/* The class of the native `id`, and of the runtime call `function`. */
uint32_t kqvm_native_class_of(uint32_t id);
uint32_t kqvm_syscall_class_of(uint64_t function);

/* Whether `mask` refuses the native `id`, the runtime call `function`. */
static inline int kqvm_mask_refuses_native(const kqvm_native_mask_t* mask, uint32_t id) {
    return id < KQVM_MASK_SYSCALL_BASE && (mask->refused[id >> 3] & (1u << (id & 7u))) != 0;
}
static inline int kqvm_mask_refuses_syscall(const kqvm_native_mask_t* mask, uint64_t function) {
    uint64_t bit = KQVM_MASK_SYSCALL_BASE + function;
    return bit >= KQVM_MASK_BITS || (mask->refused[bit >> 3] & (1u << (bit & 7u))) != 0;
}

/* A new mask refusing the classes `classes`, then the natives `refused` and not the natives
 * `allowed` (their numbers), on top of `base` when it is not NULL: the result refuses at least
 * what `base` refuses. Kept for the process's life, as every mask; NULL when out of memory. */
const kqvm_native_mask_t* kqvm_native_mask_new(const kqvm_native_mask_t* base, uint32_t classes,
                                             const uint32_t* refused, uint32_t refused_count,
                                             const uint32_t* allowed, uint32_t allowed_count);

/* A mask refusing what `a` or `b` refuses: `a` itself when it already refuses all of `b`. */
const kqvm_native_mask_t* kqvm_native_mask_union(const kqvm_native_mask_t* a, const kqvm_native_mask_t* b);

/* The mask a handle (`lang.actor`) names, NULL for none; the handle of a mask, made once. */
const kqvm_native_mask_t* kqvm_native_mask_of_handle(int64_t handle);
int64_t kqvm_native_mask_handle(const kqvm_native_mask_t* mask);

/* The module a refusal names for the native `id` (`fs`, `net`), by its number's family. */
const char* kqvm_native_family(uint32_t id);

/* The host's audit sink: told of each refusal, the actor and what it was refused (a native's
 * name, a global's). None by default: the refusal is then the exception alone. */
typedef void (*kqvm_audit_hook_t)(uint64_t actor_id, const char* event, const char* what);
void kqvm_set_audit_hook(kqvm_audit_hook_t hook);
void kqvm_audit(uint64_t actor_id, const char* event, const char* what);

/* `kqvm-dbg --isolated`: the whole VM is a copy that speaks to no one. Its mask (made once,
 * NULL when out of memory) refuses the natives of the class `system` but those that only read
 * -- a file, its metadata, a directory's entries, the environment, the machine --, and of the
 * class `process` those that leave the process: `os.exit`, the dynamic libraries, the FFI, the
 * links between nodes. A message to an actor of another process is intercepted: one without a
 * reply is dropped, one that waits for its reply raises CapabilityException. `io.file.open`
 * refuses every mode but reading. Each refusal goes to the audit hook. */
extern int kqvm_isolated;
const kqvm_native_mask_t* kqvm_native_mask_isolated(void);

#endif
