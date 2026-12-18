/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
#ifndef KQVM_DYNLIB_H
#define KQVM_DYNLIB_H

/* `.kqd` dynamic libraries: the search path, the loaded-library registry,
 * the tagged code addresses, loading and unloading. The file format is
 * doc/format/kqd.md.
 *
 * The SEARCH PATH says where a bare `dl_open R, "plugin.kqd"` /
 * `lang.dynlib.load("plugin")` looks for the file. The search (dynlib.c)
 * works as follows:
 *   - a fresh list is ".", "./lib", "/usr/lib/koloq", "/usr/local/lib/koloq";
 *   - each configured library directory is PREPENDED, unless already
 *     present -- so `-l A -l B` searches B, then A, then the defaults, and
 *     the default configured directory "./lib" changes nothing because it
 *     is already in the list;
 *   - a name without the ".kqd" suffix gets it appended;
 *   - an absolute name that exists is used as is; otherwise each directory
 *     is tried in order and the first existing "<dir>/<name>" wins.
 *
 * The configured directories come from the command line (`kqvm -l DIR`,
 * repeatable), else KOLOQ_LIB_DIR (':'-separated), else "./lib" -- the
 * same precedence kqc applies to its own `-l`, so the compiler and the
 * VM look for libraries in the same places. The
 * list is process-global and set once at startup, before any actor runs.
 */

#include <stddef.h>
#include <stdint.h>

#include "kqvm/compat.h"
#include "kqvm/debuginfo.h"
#include "kqvm/loader.h"
#include "kqvm/metadata.h"
#include "kqvm/kqvm_config.h"
#include "kqvm/rtti.h"

/* Resets the list to the four defaults above. */
void kqvm_dynlib_paths_reset(void);

/* Prepends `dir` unless it is already in the list, so it is
 * searched first. Returns 0 only if memory runs out. */
int kqvm_dynlib_add_search_path(const char* dir);

size_t kqvm_dynlib_search_path_count(void);

/* Applies the configured-directory precedence described above: the
 * `count` command-line directories if any, else KOLOQ_LIB_DIR, else
 * "./lib". Resets the list first. Returns 0 only if memory runs out. */
int kqvm_dynlib_configure(const char* const* cli_dirs, size_t count);

/* The directory of the program `program_path` (its `.kqx`) joins the search path, after what -l,
 * KOLOQ_LIB_DIR and ./lib give and before `.` and the system's directories: a package built and
 * installed puts its `.kqx` and its `.kqd` in one `bin/` (koloq spec 9.1 rule 2), and the program
 * runs from anywhere without -l. Nothing for a path with no directory. */
int kqvm_dynlib_add_program_dir(const char* program_path);

/* Finds `name` (DynamicLoader._find_library). On success writes the path
 * into `out` (NUL-terminated) and returns 1; returns 0 if no candidate
 * exists or the path does not fit in `out_size`. */
int kqvm_dynlib_find(const char* name, char* out, size_t out_size);

/* Size of the `.kqd` region the .kqx loader reserves between BSS and the
 * heap (see memory.h's dynlib_base). Process-global like the search path;
 * set by `kqvm --dynlib-size` before the program is loaded. Defaults to
 * KQVM_DYNLIB_DEFAULT_REGION_SIZE (kqvm_config.h). */
size_t kqvm_dynlib_region_size(void);
void kqvm_dynlib_set_region_size(size_t size);

/* Entries of the program's type table, which the types of every loaded `.kqd` share: the
 * capacity the .kqx loader gives it at the least (it is larger when the program has more
 * types), fixed once the program runs -- actors read it without a lock. Set by
 * `kqvm --type-table N` before the program is loaded; KQVM_DYNLIB_PROGRAM_TYPE_TABLE, the most,
 * by default: the table costs only the entries its types write (its pages are taken as they
 * are written, its walks stop at the last one), so a host that loads and unloads packages
 * needs no option. KQVM_DYNLIB_DEFAULT_TYPE_TABLE is the least, and the first capacity of a
 * library's own table, which grows as its ids need. */
#define KQVM_DYNLIB_DEFAULT_TYPE_TABLE 4096u
#define KQVM_DYNLIB_MAX_TYPE_TABLE KQVM_TYPE_TABLE_MAX
#define KQVM_DYNLIB_PROGRAM_TYPE_TABLE KQVM_DYNLIB_MAX_TYPE_TABLE
size_t kqvm_dynlib_type_table(void);
void kqvm_dynlib_set_type_table(size_t entries);

/* Releases the list (end of process, and between unit tests). */
void kqvm_dynlib_paths_release(void);

/* KOLOQ_DYNLIB_ALLOWLIST (else the `--dynlib-allow` value set here), a
 * comma-separated list matched EXACTLY against the name the program
 * passed, entries whitespace-trimmed and empty ones dropped; a name
 * absent from a set list is refused. Unset = everything is
 * allowed. */
void kqvm_dynlib_set_allowlist(const char* comma_separated);
int kqvm_dynlib_name_allowed(const char* name);

/* ---- Code addresses ------------------------------------------------------
 * A main-program code address is a TEXT byte offset, as it always was. A
 * library's is tagged: bit 62 set, the library's handle id in bits 32-61,
 * the byte offset in its own TEXT in bits 0-31. Every value that would
 * otherwise be "text_address + offset" -- what DL_SYM returns, what a
 * TEXT_BASE_OFFSET relocation writes into a call or a function value --
 * is one of these, so it names its library's instruction stream by itself,
 * whichever stream is running. A handle id is never reused, so a code
 * address that outlives its library resolves to nothing instead of into
 * whatever was loaded next. Bit 62 rather than 63 keeps the value positive
 * as an int64. */
/* A code address is never a heap address. A
 * library's carries KQVM_CODE_LIB_BIT; the main program's, which the
 * bytecode names as a plain TEXT offset, carries KQVM_CODE_MAIN_BIT from
 * the moment MOV_REG_TXT makes it a value: a function value under the
 * `address` tag -- in a register, on the stack, in a funcobj's code word
 * -- is then numerically far beyond every heap, so the collector and the
 * compactor, which translate every `address` root by its block, cannot
 * mistake it for an object. kqvm_cpu_code_at strips the bit; a plain
 * offset (an entry point, a vtable slot) still maps as before. */
#define KQVM_CODE_MAIN_BIT ((uint64_t)1 << 61)
#define KQVM_CODE_MAIN_ADDR(off) (KQVM_CODE_MAIN_BIT | (uint64_t)(off))
#define KQVM_CODE_MAIN_OFF(a) ((uint64_t)(a) & ~KQVM_CODE_MAIN_BIT)
#define KQVM_CODE_LIB_BIT ((uint64_t)1 << 62)
#define KQVM_CODE_LIB_MAX_ID 0x3FFFFFFFu
#define KQVM_CODE_ADDR(id, off) (KQVM_CODE_LIB_BIT | ((uint64_t)(id) << 32) | (uint64_t)(uint32_t)(off))
#define KQVM_CODE_IS_LIB(a) (((uint64_t)(a) & KQVM_CODE_LIB_BIT) != 0)
#define KQVM_CODE_LIB_ID(a) ((uint32_t)(((uint64_t)(a) >> 32) & KQVM_CODE_LIB_MAX_ID))
#define KQVM_CODE_LIB_OFF(a) ((uint32_t)((uint64_t)(a) & 0xFFFFFFFFu))

/* ---- Tables (doc/format/kqd.md sections 4-7) ---------------------------- */
enum {
    KQVM_DYNSYM_FUNCTION = 1,
    KQVM_DYNSYM_DATA = 2,
    KQVM_DYNSYM_TYPE = 3,
    KQVM_DYNSYM_LABEL = 4
};
enum { KQVM_DYNVIS_PUBLIC = 1, KQVM_DYNVIS_PRIVATE = 2, KQVM_DYNVIS_PROTECTED = 3 };
enum { KQVM_DYNBIND_WEAK = 1, KQVM_DYNBIND_STRONG = 2 };
enum {
    KQVM_DYNRELOC_ABSOLUTE = 1,
    KQVM_DYNRELOC_RELATIVE = 2,
    KQVM_DYNRELOC_GOT = 3,
    KQVM_DYNRELOC_PLT = 4,
    KQVM_DYNRELOC_COPY = 5,
    KQVM_DYNRELOC_TEXT_BASE_OFFSET = 6,
    /* The 4 bytes at `offset` in TEXT are a type id of the library's own
     * registry; rewritten with the id the import gave that type in the
     * program's (linker: LinkerSession._type_id_offsets). */
    KQVM_DYNRELOC_TYPE_ID = 7,
    /* The 8 bytes at `offset` in TEXT are the address of one of the
     * library's own globals, linked with a data base of 0: an offset into
     * its DATA | POOL | BSS block, to which the loader adds data_address. */
    KQVM_DYNRELOC_DATA_BASE_OFFSET = 8
};
/* KQVM_DYNSECT_KPOOL (doc/format/kqd.md): a K[] entry of the functions
 * table -- `offset` the function's index, `addend` the entry's -- a type operand
 * to remap (TYPE_ID) or a function reference of this library (TEXT_BASE_OFFSET). */
enum { KQVM_DYNSECT_TEXT = 0, KQVM_DYNSECT_DATA = 1, KQVM_DYNSECT_GOT = 2, KQVM_DYNSECT_PLT = 3, KQVM_DYNSECT_KPOOL = 4 };

typedef struct kqvm_dynlib_export {
    const char* name; /* into the library's string pool */
    uint8_t symbol_type;
    uint8_t visibility;
    uint32_t offset;
    uint32_t size;
    uint32_t type_id;
} kqvm_dynlib_export_t;

typedef struct kqvm_dynlib_import {
    const char* name;
    const char* lib_name; /* "" = any library */
    uint8_t symbol_type;
    uint8_t binding;
    uint32_t type_id;
    uint32_t got_offset;
    uint64_t resolved_address; /* 0 until resolved (a WEAK miss stays 0) */
} kqvm_dynlib_import_t;

typedef struct kqvm_dynlib_reloc {
    uint8_t reloc_type;
    uint8_t section;
    uint32_t offset;
    uint32_t symbol_idx; /* < import_count: an import; else import_count + export index */
    int32_t addend;
} kqvm_dynlib_reloc_t;

typedef struct kqvm_dynlib_dep {
    const char* name;
    uint32_t min_version;
    uint32_t flags; /* 0x01 REQUIRED, 0x02 OPTIONAL */
} kqvm_dynlib_dep_t;

/* The file a binary was loaded from, for an image, which names it by its SHA-256 (doc/format/image.md
 * 3): its absolute path, size and modification time as loaded, the hash computed at the first image
 * that asks for it -- from the file read again, so a file changed since is not hashed in its place. */
typedef struct kqvm_binary_file {
    char* path;         /* NULL: loaded from memory, or its file could not be examined */
    int64_t size;
    int64_t mtime_ns;
    int sha256_state;   /* 0 not computed yet, 1 known, -1 cannot be known */
    uint8_t sha256[32];
} kqvm_binary_file_t;

/* Notes in `f` the file at `path` that `size` bytes were loaded from; `f` keeps no path when it
 * cannot be examined or is no longer of that size. */
void kqvm_binary_file_note(kqvm_binary_file_t* f, const char* path, size_t size);
/* Frees what kqvm_binary_file_note made; `f` is then empty. */
void kqvm_binary_file_free(kqvm_binary_file_t* f);

/* One loaded library. Everything is owned by it and released by unload. */
typedef struct kqvm_dynlib {
    uint32_t id;       /* handle id: 1 for the first load, never reused */
    char* name;        /* the name the program passed -- the registry key */
    char* path;        /* where it was found */
    uint32_t ref_count;
    uint8_t flags;

    char** strings;
    size_t string_count;
    kqvm_dynlib_export_t* exports;
    size_t export_count;
    kqvm_dynlib_import_t* imports;
    size_t import_count;
    kqvm_dynlib_reloc_t* relocs;
    size_t reloc_count;
    kqvm_dynlib_dep_t* deps;
    size_t dep_count;

    /* Segments placed in the program's `.kqd` region, laid out DATA | POOL |
     * BSS | GOT from `block_addr` -- the image's segment order minus TEXT, which
     * lives in `text` below, and minus the PLT, which nothing executes (the
     * compiler's implicit-linking trampolines resolve through DL_SYM). All
     * addresses are Koloq addresses (below heap_base, shared by actors). */
    uint64_t block_addr;
    size_t block_size;
    uint64_t data_address, pool_address, bss_address, got_address;
    uint32_t data_size, pool_size, bss_size, got_size;

    /* TEXT, relocated. */
    uint8_t* text;
    size_t text_size;
    kqvm_rtti_table_t rtti;
    kqvm_pool_const_t* pool_consts;
    size_t pool_const_count;
    kqvm_debug_t debug;

    uint32_t init_offset; /* 0 = none */
    uint32_t fini_offset;
    int initialized;

    /* Type import (doc/vm/dev/17, 17.7). `type_map[i]` is the program id
     * of the library's type `i + KQVM_USER_TYPE_ID_START` (0 = none). The
     * types that got NEW ids occupy program-table indexes [type_lo, type_hi);
     * the library's strings answer program-table string indexes
     * [string_base, string_base + rtti.string_count). */
    kqvm_type_id_t* type_map;
    size_t type_map_count;
    size_t type_lo, type_hi;
    uint32_t string_base;
    int types_created; /* this load created the typeset (vs reused one) */
    /* The address of each of its globals in its own block, kept once one of them is shared
     * with another unit (a module's state is the process's, dynlib_load.c): where the state
     * goes back when that unit is unloaded. NULL while it shares none. */
    uint64_t* global_home;
    /* The roots' walks skip a global it shares (kqvm_dynlib_global_shared): the unit that owns
     * it walks it, and a compaction would otherwise patch the same slot twice. */
    /* The blocks of unloaded libraries whose globals it shared, now its own: they hold the
     * shared state and the constants of its pool the state's objects may name, and are freed
     * with it. */
    uint64_t* adopted_addr;
    size_t* adopted_size;
    size_t adopted_count;

    /* Its metadata's API records (metadata.h): the APIs it
     * was compiled against, and the one it offers. */
    kqvm_meta_t meta;
    /* Its compatibility section (compat.h, doc/format/compat.md): what it offers and what it
     * depends on; `present` 0 for a library without one. */
    kqvm_compat_t compat;
    /* The file it was loaded from. */
    kqvm_binary_file_t file;
    /* The library's words, functions, fields and RTTI: a program of the
     * frame-register VM (program.h), loaded through kqvm_dynlib_load_hook; `rtti`
     * is then that program's table (not destroyed here) and `free_program` frees
     * the program. */
    struct kqvm_program* prog;
    int rtti_shared;
    void (*free_program)(struct kqvm_dynlib* lib);
} kqvm_dynlib_t;

/* ---- Registry ------------------------------------------------------------
 * The loaded libraries of one program, and the allocator of its `.kqd`
 * region. One per program, shared by every actor (the region is shared
 * memory, like the globals). Guarded by its own mutex (`mutex` below,
 * kqvm_dynlib_lock/unlock). */
typedef struct kqvm_dynlib_range {
    uint64_t addr;
    size_t size;
} kqvm_dynlib_range_t;

/* The types one library FILE imported (doc/vm/dev/17, 17.12): its range of
 * program type ids and its strings, kept for the rest of the run. Unloading
 * the library only retires them -- an object of one of those types may
 * outlive it, and the GC must still describe it -- and loading the same
 * file again takes the same ids back, which is sound because they are the
 * same types. */
typedef struct kqvm_dynlib_typeset {
    char* path;
    size_t lo, hi;          /* program-table entry indexes */
    uint32_t string_base;   /* program-table string indexes [base, base + count) */
    uint32_t string_count;
    char** strings;         /* owned copies of the library's RTTI strings */
    /* The epoch of the frozen region's release when its library was unloaded, 0 while a load uses
     * it: a range retired that long can be freed once a release cycle that began after it found
     * none of its types (dl_reclaim_types, doc/vm/dev/17). */
    uint64_t retired_epoch;
} kqvm_dynlib_typeset_t;

/* The libraries loaded, as the actors read them without the registry's lock (the methods of a
 * class, the functions by name, the signals' receivers): a list made whole, then published by a
 * releasing store (kqvm_dynlib_loaded). A load or an unload publishes a new one; the one it
 * replaces stays allocated, an actor may still be walking it, until the registry is destroyed. */
typedef struct kqvm_dynlib_view {
    struct kqvm_dynlib_view* older;
    size_t count;
    kqvm_dynlib_t* libs[1];
} kqvm_dynlib_view_t;

/* The strings of the types imported, by program-table string index, as the actors read them
 * (kqvm_rtti_string past the program's own pool): published as kqvm_dynlib_view_t is, at each
 * load that imports types and each import undone. */
typedef struct kqvm_dynlib_strings {
    struct kqvm_dynlib_strings* older;
    uint32_t base;
    uint32_t count;
    const char* strings[1];
} kqvm_dynlib_strings_t;

typedef struct kqvm_dynlib_registry {
    uint8_t* region;       /* host pointer to the region's first byte */
    uint64_t region_addr;  /* its Koloq address */
    size_t region_size;
    kqvm_dynlib_range_t* free_ranges; /* sorted by address, coalesced */
    size_t free_count;
    size_t free_capacity;

    kqvm_dynlib_t** libs;   /* load order: resolve_symbol's search order */
    size_t lib_count;
    size_t lib_capacity;
    /* `libs` as the actors read it (kqvm_dynlib_loaded), and the imported types' strings */
    kqvm_dynlib_view_t* view;
    kqvm_dynlib_strings_t* string_view;
    uint32_t next_id;

    /* The program's type table, into which every library's types are
     * imported (NULL: no import, the unit-test registries). `type_next` is
     * the first free entry index, `program_type_limit` the end of the
     * program's own types, `string_next` the first free string index past
     * the program's own pool. Set by kqvm_dynlib_registry_attach_program. */
    kqvm_rtti_table_t* program_rtti;
    /* The program's functions, by name the markers of the generic instances it made (NULL: no
     * program, the unit-test registries). Set by the loader with program_rtti. */
    const struct kqvm_prog* program_module;
    size_t type_next;
    size_t program_type_limit;
    uint32_t string_next;
    /* The program's type table indexed by a type's name and by its shape (an array's
     * element, a tuple's fields...): open addressing, a key and an entry index per slot, a
     * key in as many slots as entries share it. A lookup checks each entry it finds against
     * the table, so an entry freed or taken again since is never a wrong answer
     * (dynlib_load.c, dl_index_*). */
    uint64_t* type_index_keys;
    uint32_t* type_index_entries;
    size_t type_index_capacity;
    size_t type_index_count;
    kqvm_dynlib_typeset_t* typesets;
    size_t typeset_count;
    size_t typeset_capacity;
    /* The type ranges freed (dl_reclaim_types): entry index `addr`, `size` entries, sorted and
     * coalesced; a load takes its fresh types from here before `type_next`. `reclaimed_at`: the
     * census the last reclaim read (kqvm_frozen_census_done), not read again until it changes. */
    kqvm_dynlib_range_t* free_types;
    size_t free_type_count;
    size_t free_type_capacity;
    uint64_t reclaimed_at;

    /* Bumped by every unload: a CPU whose vtable cache predates it drops
     * the cache, whose entries may hold code addresses of the unloaded
     * library (rt_objects.c, kqvm_cpu_get_or_build_vtable). */
    uint32_t unload_generation;

    /* Serialises loads, unloads and lookups: actors on different workers
     * can open, call into and close libraries concurrently. Taken by the
     * CPU-facing entry points (kqvm_dynlib_lock/unlock); the functions
     * above it assume the caller holds it. NULL in a registry built
     * without one (unit tests). */
    struct pal_mutex* mutex;

    /* The program's metadata (its `api_data` records) and its file
     * name, for the API check of every library it loads (metadata.h);
     * set by the .kqx loader. `error_detail` says why the last
     * load failed when a status alone does not (an API that differs,
     * a malformed metadata section); empty otherwise. */
    kqvm_meta_t program_meta;
    char* program_name;
    /* The program's compatibility section, checked against every library it loads, as the
     * sections of the libraries already loaded are (dynlib_load.c, dl_check_apis). */
    kqvm_compat_t program_compat;
    /* The file the program was loaded from (kqvm_load_kqx_file). */
    kqvm_binary_file_t program_file;
    char error_detail[1024];
    /* The status of the last load through kqvm_cpu_dynlib_open: what lang.dynlib's exception
     * says (dynlib_last_error). */
    int last_status;
} kqvm_dynlib_registry_t;

/* Whether the global `i` of `lib` is another unit's (a module's state shared at load): that
 * unit's table holds it as a root, so the library's does not. */
static inline int kqvm_dynlib_global_shared(const kqvm_dynlib_t* lib, size_t i) {
    return lib->global_home != NULL && lib->rtti.globals[i].address != lib->global_home[i];
}

void kqvm_dynlib_lock(kqvm_dynlib_registry_t* reg);
void kqvm_dynlib_unlock(kqvm_dynlib_registry_t* reg);

typedef enum kqvm_dynlib_status {
    KQVM_DYNLIB_OK = 0,
    KQVM_DYNLIB_ERR_NOT_FOUND,     /* no such file on the search path */
    KQVM_DYNLIB_ERR_DENIED,        /* refused by the allowlist */
    KQVM_DYNLIB_ERR_FILE,          /* found but unreadable */
    KQVM_DYNLIB_ERR_BAD_FORMAT,    /* not a well-formed .kqd */
    KQVM_DYNLIB_ERR_UNSUPPORTED,   /* a relocation kind the linker never emits */
    KQVM_DYNLIB_ERR_REGION_FULL,   /* the `.kqd` region has no room (--dynlib-size) */
    KQVM_DYNLIB_ERR_SYMBOL,        /* a STRONG import resolved nowhere */
    KQVM_DYNLIB_ERR_DEPENDENCY,    /* a REQUIRED dependency failed to load */
    KQVM_DYNLIB_ERR_TYPES_FULL,    /* no room left in the program's type table */
    KQVM_DYNLIB_ERR_OUT_OF_MEMORY,
    KQVM_DYNLIB_ERR_API,           /* compiled against another API: error_detail */
    KQVM_DYNLIB_ERR_BAD_ABI,       /* a version 2 library of another ABI identity: error_detail */
    KQVM_DYNLIB_ERR_BAD_CODE       /* a function refused by the load-time verifier (verify.h): error_detail */
} kqvm_dynlib_status_t;

/* The parsed header of a `.kqd` (kqd.md part 3; version 2 adds `abi_idx`, the string
 * pool index of the ABI identity, at 0x84). */
typedef struct kqvm_dynlib_header {
    uint8_t version;
    uint8_t flags;
    uint32_t num_exports, export_off, export_size;
    uint32_t num_imports, import_off, import_size;
    uint32_t reloc_off, reloc_size;
    uint32_t deps_off, deps_size;
    uint32_t got_off, got_size;
    uint32_t plt_off, plt_size;
    uint32_t data_off, data_size, bss_size;
    uint32_t pool_off, pool_size;
    uint32_t text_off, text_size;
    uint32_t rtti_off, rtti_size;
    uint32_t strpool_off, strpool_size;
    uint32_t debug_off, debug_size;
    uint32_t meta_off, meta_size;
    uint32_t init_offset, fini_offset;
    uint32_t abi_idx;
    /* From the revision f6, a header of 0x90 bytes (its first table, the exports, at 0x90 or
     * past it) names the compatibility section at 0x88; 0 and 0 otherwise. */
    uint32_t compat_off, compat_size;
} kqvm_dynlib_header_t;

/* The frame-register VM's side of a version 2 library (src/core/program.c), reached
 * through a pointer so that bin/kqvm links without core: the first call (`phase` = 0)
 * parses the words and the RTTI section into lib->prog (the region already holds
 * DATA/POOL/BSS/GOT), the second (`phase` = 1), once the types are imported, remaps the type ids of the functions, fields and K[]
 * entries and resolves the K[] relocations. NULL: a version 2 file is unsupported. */
typedef kqvm_dynlib_status_t (*kqvm_dynlib_load_fn)(kqvm_dynlib_registry_t* reg, kqvm_dynlib_t* lib, const uint8_t* data,
                                                 size_t size, const kqvm_dynlib_header_t* h, int phase);
extern kqvm_dynlib_load_fn kqvm_dynlib_load_hook;

void kqvm_dynlib_registry_init(kqvm_dynlib_registry_t* reg, uint8_t* region, uint64_t region_addr,
                              size_t region_size);
void kqvm_dynlib_registry_destroy(kqvm_dynlib_registry_t* reg);

/* Makes `rtti` (the program's, already frozen) the table libraries import
 * their types into, and has it resolve library strings. */
void kqvm_dynlib_registry_attach_program(kqvm_dynlib_registry_t* reg, kqvm_rtti_table_t* rtti);

/* The program id of the type a library exports under `name` (DL_TYPE),
 * or 0. Caller holds the lock. */
kqvm_type_id_t kqvm_dynlib_type_by_name(const kqvm_dynlib_t* lib, const char* name);

/* A type id of the library's own registry as the program's id (the import's
 * mapping); a primitive or unmapped id comes back unchanged. */
kqvm_type_id_t kqvm_dynlib_map_type(const kqvm_dynlib_t* lib, kqvm_type_id_t id);

/* The tagged code address of the function named `name` in any loaded
 * library (a library class's method, for a vtable), or 0. Caller holds
 * the lock. */
uint64_t kqvm_dynlib_function_by_name(const kqvm_dynlib_registry_t* reg, const char* name);

/* DynamicLoader.load_library: allowlist check first; a name already
 * loaded gets its ref count bumped and is returned; otherwise the file is
 * found on the search path, parsed, its dependencies loaded, its segments
 * placed, its imports resolved and its relocations applied, and its TEXT
 * decoded. Running the init function is the CPU's business (kqvm_cpu_dynlib_open, rt_signal.c). */
kqvm_dynlib_status_t kqvm_dynlib_load(kqvm_dynlib_registry_t* reg, const char* name, kqvm_dynlib_t** out);

/* Same, from bytes already in memory (`path` is recorded as given). */
kqvm_dynlib_status_t kqvm_dynlib_load_bytes(kqvm_dynlib_registry_t* reg, const char* name, const char* path,
                                          const uint8_t* data, size_t size, kqvm_dynlib_t** out);

/* Drops one reference; at zero the library is removed and every resource
 * it holds (region block, TEXT, stream, RTTI) released. Returns 1 when it
 * was actually unloaded, 0 while still referenced. */
int kqvm_dynlib_unload(kqvm_dynlib_registry_t* reg, kqvm_dynlib_t* lib);
/* Frees the type ranges of unloaded libraries that the last release cycle of the frozen region found
 * no value of (dynlib_load.c, doc/vm/dev/17), for later loads to take: how many it freed. Under the
 * registry's lock; nothing to do until a new cycle has ended. */
int kqvm_dynlib_reclaim_types(kqvm_dynlib_registry_t* reg);

kqvm_dynlib_t* kqvm_dynlib_by_id(const kqvm_dynlib_registry_t* reg, uint32_t id);

/* The load whose own types include the program table's `id` (the entries it was given), NULL
 * for a type of the program or one shared by name. */
kqvm_dynlib_t* kqvm_dynlib_owner_of(const kqvm_dynlib_registry_t* reg, kqvm_type_id_t id);

/* The libraries loaded, as an actor reads them without the lock (kqvm_dynlib_view_t); NULL
 * before the first load. */
const kqvm_dynlib_view_t* kqvm_dynlib_loaded(const kqvm_dynlib_registry_t* reg);
kqvm_dynlib_t* kqvm_dynlib_by_name(const kqvm_dynlib_registry_t* reg, const char* name);
/* The library loaded as `name`, or else one whose file is `name`.kqd (wherever it was loaded from):
 * a dependency is satisfied by the module already in memory (koloq-repl loads its entries by path,
 * and each names the previous ones by module name). NULL when none. */
kqvm_dynlib_t* kqvm_dynlib_by_module(const kqvm_dynlib_registry_t* reg, const char* name);

const kqvm_dynlib_export_t* kqvm_dynlib_find_export(const kqvm_dynlib_t* lib, const char* name);

/* An export's runtime address (DynamicLoader._create_symbol_info):
 * FUNCTION/LABEL -> a tagged code address, DATA -> data_address + offset,
 * anything else -> block_addr + offset. */
uint64_t kqvm_dynlib_export_address(const kqvm_dynlib_t* lib, const kqvm_dynlib_export_t* exp);

/* DynamicLoader.resolve_symbol: a PUBLIC export named `name`, in
 * `lib_hint` first when given and loaded, then in every library in load
 * order. Returns 1 and fills the outputs when found. */
int kqvm_dynlib_resolve_symbol(const kqvm_dynlib_registry_t* reg, const char* name, const char* lib_hint,
                              uint64_t* out_addr, kqvm_dynlib_t** out_owner,
                              const kqvm_dynlib_export_t** out_export);

const char* kqvm_dynlib_status_name(kqvm_dynlib_status_t st);

#endif
