/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
#ifndef KQVM_MAP_LAYOUT_H
#define KQVM_MAP_LAYOUT_H

/* Heap layout of the native map.
 *
 * base/map.kqa is the SINGLE SOURCE OF TRUTH for this layout and declares
 * the four `.export required` types the natives allocate, which is how the
 * GC keeps tracing every map through RTTI. These constants mirror it, and
 * live here rather than in map_natives.c because a second reader needs
 * them: the actor-boundary deep copy (src/core/deepcopy.c), which has to
 * REBUILD a map in another heap and so cannot be conservative the way the
 * GC's marking is.
 *
 * RTTI names the blocks, but the layout is this file's: the natives build
 * the header, the entries array and the index at the sizes and strides below,
 * whatever a program's base library declares (a toolchain built before them --
 * the published seed -- declares another layout). `value` holds the value
 * ITSELF -- a heap reference or a plain number, told apart only by the
 * `val_kind` beside it -- and `key` is a string only when `key_kind` says so.
 * The collector, the compactor and the actor copy read the header and the
 * entries through this file, never by their declared types.
 */

#include "kqvm/cpu.h"

/* The map is a COMPACT DICTIONARY (the design of CPython's dict):
 * the entries in insertion order, dense, in one array; and an index, a power-of-two
 * table of int32 (0 empty, KQVM_MAP_INDEX_FREED a removed entry's slot, else the
 * entry's position + 1) probed linearly from `hash & (capacity - 1)`. A lookup
 * reads the small index, then one entry; keys() returns the insertion order.
 *
 * The header (a block of KQVM_MAP_HEADER_SIZE bytes, whatever size a base library
 * declares for `__koloq_map_header`): */
#define KQVM_MAP_OFF_BUCKETS 0u          /* the entries array (`__koloq_map_buckets`) */
#define KQVM_MAP_OFF_CAPACITY 8u         /* the index's slots, a power of two */
#define KQVM_MAP_OFF_SIZE 12u            /* the live entries */
#define KQVM_MAP_OFF_INDEX 16u           /* the index: a block of bytes (STR_VALUE), never scanned */
#define KQVM_MAP_OFF_USED 24u            /* the entries appended, removed ones included */
#define KQVM_MAP_OFF_ENTRY_CAP 28u       /* the entries the array holds */
#define KQVM_MAP_HEADER_SIZE 32u
/* One entry of the entries array, at the stride KQVM_MAP_ENTRY_SIZE whatever element
 * type the array declares. `meta` is 0 for a removed entry (or a slot not used
 * yet), else the key's hash (31 bits) with bit 31 set; `key` the string when
 * `key_kind` is KQVM_TYPE_STRING, else the integer key itself (`key_kind` its
 * tag); `value` the value ITSELF, a reference only when `val_kind` says so. */
#define KQVM_MAP_ENTRY_OFF_KEY 0u
#define KQVM_MAP_ENTRY_OFF_VALUE 8u
#define KQVM_MAP_ENTRY_OFF_META 16u
#define KQVM_MAP_ENTRY_OFF_KEY_KIND 20u  /* uint32, a type id */
#define KQVM_MAP_ENTRY_OFF_VAL_KIND 24u  /* uint32, a type id */
#define KQVM_MAP_ENTRY_SIZE 28u
#define KQVM_MAP_META_USED 0x80000000u
#define KQVM_MAP_INDEX_FREED 0xFFFFFFFFu

/* Resolves (once per CPU) the four map types by their base/map.kqa names
 * into cpu->map_type_*. Returns 1 when all four are present, 0 when the
 * program does not link map.kqo at all (and therefore holds no map).
 */
int kqvm_map_types(kqvm_cpu_t* cpu);

/* put (0x0512), contains (0x0514), size (0x0516) and the `m[k]` read (0x0519) with their
 * arguments in the VM's slots `slots[i]`, read in place (kqvm_slot_val) and read again after
 * an allocation (a compaction may patch them), and their result in `*out` (left untouched
 * when the call throws): the direct path of the frame-register VM, without the adapter's
 * native stack (map_natives.c). 1 when the call ran, 0 on a fault. */
/* A new empty map (its header; the entries come with the first put), 0 when the program links
 * no map or the heap is full. The caller roots it. */
uint64_t kqvm_map_new(kqvm_cpu_t* cpu);

/* Puts `value` (its tag is the entry's value kind) under `key` (an integer or a string) in the
 * map `m`, as `m[key] = value` does; 1 when done, 0 when `m` is no map, the key is of another
 * kind, or the heap is full. The caller roots `m`, the key and the value. */
int kqvm_map_put_value(kqvm_cpu_t* cpu, uint64_t m, kqvm_val_t key, kqvm_val_t value);

struct kqvm_slot;
int kqvm_map_native_slots(kqvm_cpu_t* cpu, uint32_t native_id, struct kqvm_slot* const* slots, unsigned n, kqvm_val_t* out);

#endif /* KQVM_MAP_LAYOUT_H */
