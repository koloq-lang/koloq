/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
#ifndef KQVM_DEBUGINFO_H
#define KQVM_DEBUGINFO_H

#include <stddef.h>
#include <stdint.h>

/* The part of a linked program's DEBUG section this VM needs: the mapping
 * from a bytecode offset to a source location.
 *
 * Only the file and line tables are read. Scopes, variables, inline records
 * and file checksums are SKIPPED rather than parsed -- they exist for the
 * debugger track (D0-D4), while the runtime's own use is a single question,
 * asked when a program is already failing: where did this frame come from?
 * (doc/format/kqo.md section 11 gives the full layout; the optional tables
 * are length-prefixed, so skipping them is exact, not a guess.)
 *
 * Absent debug information is not an error: a program built with
 * `kqc --disable-debug` has no section at all, and a stack trace then
 * degrades to function names without locations rather than
 * failing.
 */
typedef struct kqvm_debug_line {
    uint32_t offset; /* bytecode offset this entry starts at */
    uint32_t line;
    uint16_t file_index;
    uint16_t column; /* 0 when the producer emitted no column */
} kqvm_debug_line_t;

typedef struct kqvm_debug {
    char** strings;
    uint32_t string_count;
    uint32_t* file_path_idx; /* index into `strings`, one per file */
    /* index into `strings` of the package of each file's unit, UINT32_MAX
     * when the section names none (its flag HAS_PACKAGES clear) */
    uint32_t* file_package_idx;
    uint32_t file_count;
    kqvm_debug_line_t* lines; /* sorted by `offset` at parse time */
    uint32_t line_count;
} kqvm_debug_t;

/* Parses `size` bytes of a DEBUG section. Returns 0 (and leaves `out`
 * zeroed/empty) for absent, truncated or unrecognised data -- a malformed
 * debug section must never keep a program from running. */
int kqvm_debug_parse(const uint8_t* data, size_t size, kqvm_debug_t* out);
void kqvm_debug_destroy(kqvm_debug_t* d);

/* The source location covering `offset`: the entry with the greatest offset
 * at or below it, which is how a line table addresses a RANGE of bytecode
 * with one record. Returns 0 if there is none. `out_path` points into the
 * section's own string pool and lives as long as it. */
int kqvm_debug_lookup(const kqvm_debug_t* d, uint32_t offset, const char** out_path,
                      uint32_t* out_line, uint32_t* out_column);

/* The package of file `file_index`'s unit, "" when the section names none. */
const char* kqvm_debug_file_package(const kqvm_debug_t* d, uint32_t file_index);

#endif /* KQVM_DEBUGINFO_H */
