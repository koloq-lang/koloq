/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* program.h -- the .kqx loader (doc/format/kqx.md), for the frame-register VM
 * (vm.h): the header, the DATA, POOL and BSS sections, the type registry, the
 * globals, the debug and metadata sections (read by loader.c), TEXT as 32-bit
 * words, the functions table and the fields table (doc/format/rtti.md) that
 * follows it in the RTTI section.
 */
#ifndef KQVM_PROGRAM_H
#define KQVM_PROGRAM_H

#include <stddef.h>
#include <stdint.h>

#include "kqvm/loader.h"
#include "kqvm/debuginfo.h"
#include "kqvm/vm.h"
#include "kqvm/dynlib.h"

/* A K[] entry of function `fn` that holds a reference to import `import`. */
typedef struct kqvm_kreloc { uint32_t fn, k, import; } kqvm_kreloc_t;

/* One entry of the receivers table: `function_index` (in the unit's functions table)
 * receives signal `signal_rank` of `signal_type` when an object of `class_type` does. */
typedef struct kqvm_receiver {
    kqvm_type_id_t class_type;
    uint32_t function_index;
    kqvm_type_id_t signal_type;
    uint32_t signal_rank;
} kqvm_receiver_t;

typedef struct kqvm_program {
    kqvm_mem_t mem;
    kqvm_rtti_table_t rtti;
    kqvm_debug_t debug;

    uint32_t* text;           /* the words, addressed by index */
    size_t text_words;
    uint32_t entry_point;     /* word index of main's first word (the header's) */

    /* The program the VM runs: `prog.fns` / `prog.fields` point into the
     * allocations below, `prog.entry` is the function whose start is entry_point. */
    kqvm_prog_t prog;
    kqvm_fn_t* fns;
    kqvm_field_t* fields;

    char abi[33];             /* the file's ABI identity, for the refusal message */
    struct kqvm_dynlib_registry* dynlibs; /* the `.kqd` region's registry (an executable); NULL for a library */
    /* The imports block (`IMPT`) an executable carries in its RTTI section:
     * the dynamic libraries it was linked with, by name; the functions it
     * imports, by symbol; the K[] entries holding a reference to one of them. The
     * names point into the RTTI string pool. `imports` is the bound table
     * (`prog.imports`), filled by kqvm_program_bind_imports. */
    const char** dep_names;
    uint32_t dep_count;
    const char** import_names;
    uint32_t import_count;
    kqvm_kreloc_t* krelocs;
    uint32_t kreloc_count;
    const kqvm_fn_t** imports;
    /* The receivers table (`RCVR`, doc/format/rtti.md section 9 bis): the methods that
     * receive a signal, sorted by class. The type ids are the file's, relocated with
     * the fields table's when a `.kqd` is imported. */
    kqvm_receiver_t* receivers;
    uint32_t receiver_count;
    /* The exclusive classes (`XCLS`, doc/format/rtti.md section 9 bis): their type ids, the file's,
     * relocated when a `.kqd` is imported, then marked in the program's table with what rule 4 adds
     * (kqvm_rtti_mark_exclusive). */
    kqvm_type_id_t* exclusives;
    uint32_t exclusive_count;
    /* The types a dynamic library owns (`OWNT`, doc/format/rtti.md section 9 bis): type ids of
     * the file's registry, in increasing order; `has_owned` 0 for a section without the block,
     * which is read as before it (dynlib_load.c, dl_owns). Not relocated: read before the import. */
    kqvm_type_id_t* owned;
    uint32_t owned_count;
    int has_owned;
    /* The signatures of the function values its types hold (`fsig`, doc/format/rtti.md section 9
     * bis), the file's ids, relocated when a `.kqd` is imported, then added to the program's table. */
    kqvm_fsig_t* fsigs;
    uint32_t fsig_count;
    /* The heap whose memory could not be reserved when the load fails with
     * KQVM_LOAD_ERR_OUT_OF_MEMORY there, for the message that names it; 0 otherwise. */
    size_t refused_heap;
    /* What `lang.vm` gives of the program's metadata (doc/format/kqx.md section 10), owned here:
     * `name\nversion` of its package, and the names it declares on the bus, a line
     * `name\tkind\tcontract,...` each; "" when the section has none. `prog.package` and
     * `prog.bus_names` point at them. */
    char* package_text;
    char* bus_text;
} kqvm_program_t;

/* Binds the imports of a loaded executable: each symbol resolved among the
 * libraries of `reg` (its dependencies, loaded by the caller), the K[] references
 * set to the function's reference (KQVM_FNREF). On a miss writes why into `why`
 * and returns 0. */
int kqvm_program_bind_imports(kqvm_program_t* prog, struct kqvm_dynlib_registry* reg, char* why, size_t why_size);

/* The identity this VM accepts (doc/format/kqx.md): the toolchain version without
 * its build metadata, "1.0.0-beta.1" for a version "1.0.0-beta.1+b9.dev". */
const char* kqvm_abi_identity(void);
/* A binary carrying the identity `binary` runs on a VM of identity `reader`: the same
 * identity; or, both reduced (<major>+f<revision>;<version>), the same part before `;` and
 * a version after it that is not newer than the reader's, in SemVer order (a pre-release
 * comes before its version). doc/format/kqx.md, 1.3. */
int kqvm_abi_accepts(const char* reader, const char* binary);

/* Loads an .kqx file (from memory, or from `path`) of major version 2. Another
 * major version is KQVM_LOAD_ERR_BAD_VERSION; an ABI identity other than
 * kqvm_abi_identity() is KQVM_LOAD_ERR_BAD_ABI, with `prog->abi` filled so the
 * caller can name both. On any failure `prog` is left zeroed but for `abi`.
 * `heap_size` is the heap given to the run, which it takes even under the one the program
 * declares; 0 for none given: the declared heap, else 1 MiB. `stack_size` is a minimum. */
kqvm_load_status_t kqvm_load_kqx_bytes(kqvm_program_t* prog, const uint8_t* data, size_t size,
                                       size_t heap_size, size_t stack_size);
kqvm_load_status_t kqvm_load_kqx_file(kqvm_program_t* prog, const char* path,
                                      size_t heap_size, size_t stack_size);
void kqvm_program_destroy(kqvm_program_t* prog);

/* A dynamic library (dynlib.h, kqvm_dynlib_load_hook; doc/format/kqd.md):
 * the first call (`phase` = 0) parses its words and RTTI section into lib->prog, the
 * second (`phase` = 1) remaps its type ids once imported and applies its K[] relocations. */
kqvm_dynlib_status_t kqvm_dynlib_load_program(struct kqvm_dynlib_registry* reg, struct kqvm_dynlib* lib, const uint8_t* data,
                                     size_t size, const struct kqvm_dynlib_header* h, int phase);

#endif /* KQVM_PROGRAM_H */
