/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
#ifndef KQVM_LOADER_H
#define KQVM_LOADER_H

/* .kqx executable loader. See doc/format/kqx.md and doc/format/rtti.md
 * (Koloq repo) for the binary format this parses -- verified
 * against what the compiler's encoder actually writes (the header,
 * the RTTI section and the type registry)
 * rather than the docs alone: rtti.md's own section 5 omits the type
 * registry's leading type_count field, written by the encoder.
 */

#include <stddef.h>
#include <stdint.h>

#include "kqvm/types.h"
#include "kqvm/debuginfo.h"
#include "kqvm/memory.h"
#include "kqvm/rtti.h"

typedef enum kqvm_load_status {
    KQVM_LOAD_OK = 0,
    KQVM_LOAD_ERR_FILE,         /* couldn't open/read the file */
    KQVM_LOAD_ERR_BAD_MAGIC,    /* not an KQEX file */
    KQVM_LOAD_ERR_BAD_VERSION,  /* unsupported version_major */
    KQVM_LOAD_ERR_BAD_ENDIAN,   /* endianness byte isn't 0 (little-endian) */
    KQVM_LOAD_ERR_TRUNCATED,    /* header or a section extends past EOF */
    KQVM_LOAD_ERR_OUT_OF_MEMORY,
    KQVM_LOAD_ERR_BAD_RTTI,     /* RTTI section malformed / inconsistent */
    KQVM_LOAD_ERR_BAD_TEXT      /* TEXT section malformed */,
    KQVM_LOAD_ERR_BAD_METADATA, /* a header whose data_offset is neither 0x48 nor at least
                                * 0x50, or a malformed metadata section (doc/format/kqx.md
                                * section 9 bis; metadata.h) */
    KQVM_LOAD_ERR_BAD_ABI,      /* the file's ABI identity is not this VM's (program.h,
                                * doc/format/kqx.md) */
    KQVM_LOAD_ERR_BAD_CODE      /* a function refused by the load-time verifier (verify.h) */
} kqvm_load_status_t;

/* One entry of an RTTI section's pool constants table: a constant at
 * `offset` in the POOL section, of type `type_id`. */
typedef struct kqvm_pool_const {
    uint32_t offset;
    kqvm_type_id_t type_id;
} kqvm_pool_const_t;

/* The toolchain's ABI identity (the version without build metadata, release plan
 * L9): what a version 2 file must carry (program.h, dynlib.h). */
const char* kqvm_abi_identity(void);

#endif /* KQVM_LOADER_H */
