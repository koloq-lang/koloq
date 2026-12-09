/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* Unicode character names, loaded from an EXTERNAL data file.
 *
 * Why they are not a linked table. Compiled in, the names cost 1 589 257
 * bytes -- 79 % of the whole `unicode` module and ~64 % of the shipped
 * binary -- to serve exactly two API calls, `unicode.name` and
 * `unicode.lookup`. Measured against what other runtimes do:
 * CPython keeps ALL of `unicodedata` in a dynamically loaded
 * extension, 662 KB of rodata per architecture with names included; Java
 * reads a compressed `uniName.dat` from the JDK lazily; ICU keeps
 * `unames.icu` in a separate data file; Go and JavaScript expose no
 * character-name API at all. Nobody links a megabyte and a half of names
 * into their interpreter.
 *
 * So: `unicode_names.dat` (285 KB, zlib-compressed in 4 KB blocks), found
 * through KOLOQ_STD_LIB, loaded on FIRST USE and never before -- a program
 * that does not ask for a character name pays nothing, not even the file
 * open. KQVM_ENABLE_UNICODE_NAMES=0 removes this whole path for targets that
 * have neither the flash nor a filesystem.
 *
 * Format: see emit_names_blob in tools/gen_unicode_tables.py, which is also
 * what writes the file.
 */
#ifndef KQVM_UNICODE_NAMES_H
#define KQVM_UNICODE_NAMES_H

#include <stddef.h>
#include <stdint.h>

/* What unicode_names_status() (native 0x1B0C) reports to a program. The
 * standard library turns 1/2/3 into DISTINCT exception messages: "this VM
 * was built without character names" is a different problem from "the data
 * file is missing", and a user who hits the second one needs to be told
 * WHICH file and WHERE it was looked for, not just that the name is absent.
 * 0 means the names are available and a lookup's answer can be trusted;
 * every other code says why they are not.
 */
#define KQVM_UNI_NAMES_OK         0
#define KQVM_UNI_NAMES_NOT_BUILT  1
#define KQVM_UNI_NAMES_NO_FILE    2
#define KQVM_UNI_NAMES_BAD_FILE   3

/* Longest name in Unicode 16.0.0 is 88 bytes (BOX DRAWINGS LIGHT DIAGONAL
 * UPPER CENTRE TO MIDDLE LEFT AND MIDDLE RIGHT TO LOWER CENTRE). */
#define KQVM_UNI_NAME_MAX 128

/* Loads on first call. Never faults: a missing or unusable file is a status,
 * not a crash. */
int kqvm_uni_names_status(void);

/* Writes cp's name into `out` (KQVM_UNI_NAME_MAX bytes) and returns its
 * length, or 0 when this code point has no explicit name -- which includes
 * every case where the data is unavailable, so callers keep the existing
 * "no name" contract and consult kqvm_uni_names_status() only to explain it.
 * Algorithmic names (Hangul, CJK, ...) are NOT here: they are derived in
 * unicode_natives.c and never reach this file. */
size_t kqvm_uni_names_name_of(uint32_t cp, char* out);

/* The code point named exactly `name`, or -1. */
int64_t kqvm_uni_names_cp_of(const char* name, size_t len);

/* Releases the loaded file. Idempotent; a later call reloads. */
void kqvm_uni_names_shutdown(void);

#endif /* KQVM_UNICODE_NAMES_H */
