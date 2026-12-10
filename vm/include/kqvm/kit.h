/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
#ifndef KQVM_KIT_H
#define KQVM_KIT_H

/* The installed toolchain the running VM belongs to.
 *
 * A toolchain is one directory, wherever it was copied:
 *
 *   <prefix>/bin/kqvm          this VM (kqvm-dbg, kqvm-prof beside it), the tools' launchers
 *   <prefix>/bin/kqx/         the tools
 *   <prefix>/lib/root.kqs   the standard library (root.kqs marks it)
 *   <prefix>/doc/             the documentation and the skills (optional)
 *
 * The toolchain finds its files through KOLOQ_STD_LIB, KOLOQ_STD_BIN and
 * KOLOQ_STD_DOC. At start-up the VM sets those that are missing from its own
 * prefix, so an installed toolchain needs no variable: the natives that read data files
 * (unicode_names.dat, tzdata.dat), the tools that run on this VM and the processes
 * they start all see them. A variable already set wins (a development
 * environment, a check, a user pointing elsewhere). A VM outside a toolchain -- one
 * built in the tree, with no lib/root.kqs beside its bin/ -- sets nothing. */

/* The prefix of the toolchain that holds the executable `exe_path` (absolute, links
 * resolved): the parent of its directory, when <prefix>/lib/root.kqs exists.
 * A malloc'd path (pal_free), or NULL when `exe_path` is not in a toolchain. */
char* kqvm_kit_prefix(const char* exe_path);

/* Sets KOLOQ_STD_LIB=<prefix>/lib, KOLOQ_STD_BIN=<prefix>/bin and, when the
 * directory exists, KOLOQ_STD_DOC=<prefix>/doc -- each only if it is unset or
 * empty. Returns how many it set. */
int kqvm_kit_set_env(const char* prefix);

/* Both, for the running executable (pal_exe_path): what kqvm_main does first. */
void kqvm_kit_init(void);

#endif
