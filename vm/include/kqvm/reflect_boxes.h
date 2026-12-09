/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* The boxes of `lang.reflect`: each value a reflection native boxes in an `Any`, kept by the
 * VM under a handle. An `Any` holds the handle, never an address: the natives take a box only
 * from this table, so a program cannot make one of an address or a type of its choosing.
 *
 * An entry holds the boxed value's address and type, and the heap it lives in. It is a root of
 * that heap (the collector marks it, the compaction moves it), and lives while the `Any`
 * objects that hold its handle do: the `Any` owns it as a native state (gc.h, the finaliser
 * kind KQVM_GC_FINAL_REFLECT_BOX), a copy of the `Any` (`clone`) retaining it. A handle carries
 * its entry's generation: one whose entry was freed, or that names another heap's entry, is
 * refused. */
#ifndef KQVM_REFLECT_BOXES_H
#define KQVM_REFLECT_BOXES_H

#include <stdint.h>

struct kqvm_mem;

/* A new box of the value at `addr`, of type `type`, in the heap `mem`: its handle, 0 when the
 * table cannot grow. It has no owner yet: the caller makes the `Any` that holds it its owner
 * (kqvm_gc_final_own, which retains it). */
uint64_t kqvm_reflect_box_new(struct kqvm_mem* mem, uint64_t addr, uint32_t type);

/* The value a box holds, when `handle` names a live box of the heap `mem`; 0 otherwise. */
int kqvm_reflect_box_get(const struct kqvm_mem* mem, uint64_t handle, uint64_t* addr, uint32_t* type);

/* Each live box of the heap `mem`, by the address of its value's address (the collector marks
 * it, the compaction rewrites it). */
void kqvm_reflect_box_each(const struct kqvm_mem* mem, void (*visit)(uint64_t* addr, void* ctx), void* ctx);

/* The finaliser kind's release and retain (gc.h), and its registration at start-up. */
void kqvm_reflect_box_module_init(void);

#endif
