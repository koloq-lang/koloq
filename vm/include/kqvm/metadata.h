/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* The API records of a metadata section (doc/format/kqo.md section 5),
 * read by the loaders to check a `.kqd` against whoever loads it
 * (`koloq` specification 9.9, doc/tools/spec/koloq/09-kqp.md).
 *
 * The VM keeps two kinds of record and skips every other one:
 * - `api_data` (tag 20): the API a unit used of a library, one
 *   declaration per item (`module.path.Name#` and 16 hexadecimal digits);
 * - `api_index_data` (tag 21): the API a library offers, written
 *   by the linker into every `.kqs` and `.kqd`;
 * - `package_data` (tag 18) and `bus_data` (tag 23): the package a program
 *   comes from and the names it declares on the bus, which `lang.vm` gives.
 * The check compares strings only: the fingerprints themselves are computed
 * in one place, the Koloq toolchain (kqtc.format.metadata.api).
 */
#ifndef KQVM_METADATA_H
#define KQVM_METADATA_H

#include <stddef.h>

/* One `api_data` record. */
typedef struct kqvm_meta_api {
    char* library;   /* the file name the unit was compiled against */
    char** items;    /* its declarations, as written */
    size_t item_count;
} kqvm_meta_api_t;

typedef struct kqvm_meta {
    kqvm_meta_api_t* apis;
    size_t api_count;
    /* The `api_index_data` entries, sorted by declaration (strcmp);
     * `has_index` is 0 for a section without that record (a library linked
     * before L8, or with no declarations): nothing is checked against it. */
    int has_index;
    char** index_decls;
    char** index_kinds;
    size_t index_count;
    /* The modules the unit defines (`module_data`): a library's own types are those of these
     * modules -- what the loader gives entries of its own at each load. */
    char** modules;
    size_t module_count;
    /* The first `package_data` record: its name and version; NULL without one. */
    char* package_name;
    char* package_version;
    /* The `bus_data` record, as `lang.vm` gives it: a line `name\tkind\tcontract,...` per
     * name, joined by `\n` ("" for none declared); NULL, `has_bus` 0, without the record. */
    int has_bus;
    char* bus_names;
} kqvm_meta_t;

/* Whether the type name `name` is of one of the modules `m` lists: `<module>_...` (a module's
 * dots written `_`), or an instance of a generic with one of them among its arguments. */
int kqvm_meta_names_own_type(const kqvm_meta_t* m, const char* name);

/* Reads a metadata section (block header and payload) into `out`, which it
 * zeroes first. Returns 1 on success, 0 on a malformed or truncated section
 * or out of memory, with the reason in `why` (may be NULL). A section of
 * `size` 0 is an empty one. */
int kqvm_meta_read(const unsigned char* section, size_t size, kqvm_meta_t* out, char* why, size_t why_size);

void kqvm_meta_destroy(kqvm_meta_t* m);

/* The file name of `path`, without its directory. */
const char* kqvm_meta_base_name(const char* path);

#endif
