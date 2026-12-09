/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* loader_internal.h -- what the loader's files share (src/core/loader.c and
 * src/core/program.c). Not a public API: the byte reader, the .kqx header, the
 * RTTI tables (doc/format/rtti.md) and the arena set-up.
 */
#ifndef KQVM_LOADER_INTERNAL_H
#define KQVM_LOADER_INTERNAL_H

#include <stddef.h>
#include <stdint.h>

#include "kqvm/loader.h"
#include "kqvm/memory.h"
#include "kqvm/rtti.h"

/* ---- byte reader ----------------------------------------------------- */

typedef struct kqvm_reader {
    const uint8_t* data;
    size_t size;
    size_t pos;
    int error;
} kqvm_reader_t;

void kqvm_reader_init(kqvm_reader_t* r, const uint8_t* data, size_t size);
const uint8_t* kqvm_reader_bytes(kqvm_reader_t* r, size_t n);
uint8_t kqvm_reader_u8(kqvm_reader_t* r);
uint16_t kqvm_reader_u16(kqvm_reader_t* r);
uint32_t kqvm_reader_u32(kqvm_reader_t* r);
uint32_t kqvm_reader_count(kqvm_reader_t* r, size_t min_wire);   /* a count bounded by the bytes left */
uint64_t kqvm_reader_u64(kqvm_reader_t* r);
int32_t kqvm_reader_i32(kqvm_reader_t* r);
int kqvm_reader_magic(kqvm_reader_t* r, const char* expected4);

/* ---- .kqx header (doc/format/kqx.md section 3) ------------------------ */

#define KQVM_NXE_ABI_SIZE 32

typedef struct kqvm_nxe_header {
    uint8_t version_major, version_minor, endianness;
    uint32_t entry_point;
    uint32_t data_offset, data_size;
    uint32_t bss_size;
    uint32_t pool_offset, pool_size;
    uint32_t text_offset, text_size;
    uint32_t rtti_offset, rtti_size;
    uint32_t debug_offset, debug_size;
    /* The memory the program declares it needs (kqc --heap-size, koloq's
     * heap-size): kept as a minimum over the caller's sizes. 0 = none. */
    uint64_t heap_size, stack_size;
    /* The metadata section (section 9 bis): 0/0 in a 72-byte header. */
    uint32_t metadata_offset, metadata_size;
    /* Major version 2 (a 112-byte header): the ABI identity, NUL-padded; empty otherwise. */
    char abi[KQVM_NXE_ABI_SIZE + 1];
    /* From the revision f6, a header ending at 0x78 (data_offset 0x78 or past it) names the
     * compatibility section (doc/format/compat.md) at 0x70; 0 and 0 otherwise. */
    uint32_t compat_offset, compat_size;
} kqvm_nxe_header_t;

/* Parses the header of either major version: 72 or 80 bytes for version 1, 112
 * for version 2 (data_offset says which). program.c then refuses a major version
 * other than 2. */
kqvm_load_status_t kqvm_parse_header(kqvm_reader_t* r, kqvm_nxe_header_t* h);

/* ---- the RTTI tables shared by both formats ---------------------------- */

int kqvm_parse_string_pool(kqvm_reader_t* r, kqvm_rtti_table_t* rtti);
int kqvm_parse_type_registry(kqvm_reader_t* r, kqvm_rtti_table_t* rtti);
int kqvm_parse_globals_table(kqvm_reader_t* r, uint32_t count, kqvm_rtti_table_t* rtti,
                            uint64_t data_base, uint64_t bss_base);
int kqvm_read_pool_constants_table(kqvm_reader_t* r, uint32_t count,
                                  kqvm_pool_const_t** out, size_t* out_count);
int kqvm_rtti_class_parents_ok(const kqvm_rtti_table_t* rtti);
/* 0, the reason in `why`, when a class among the entries [lo, hi) does not fill a slot of one of
 * its interfaces with a virtual method (the compiler marks it virtual, or writes a relay that
 * is): the class, the interface and the method are named. */
int kqvm_rtti_interfaces_filled(const kqvm_rtti_table_t* rtti, size_t lo, size_t hi, char* why, size_t why_size);
/* 0 (and a message) when a type's size depends on itself: a by-value cycle, whose size has no finite value */
int kqvm_rtti_sizes_acyclic(const kqvm_rtti_table_t* rtti);

/* ---- the arena --------------------------------------------------------- */

/* Lays the program's memory out as doc/format/kqx.md section 10 says --
 * DATA, POOL, BSS, the `.kqd` region, HEAP, STACK -- reserving the whole,
 * committing all but the heap, copying DATA and POOL in. On failure `mem` is
 * left zeroed (nothing to destroy). */
kqvm_load_status_t kqvm_mem_arena_init(kqvm_mem_t* mem,
                                     const uint8_t* data, size_t data_size,
                                     const uint8_t* pool, size_t pool_size,
                                     size_t bss_size, size_t dynlib_size, size_t frozen_size,
                                     size_t heap_size, size_t stack_size);

#endif /* KQVM_LOADER_INTERNAL_H */
