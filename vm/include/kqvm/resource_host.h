/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* The host of a process's package resources.
 *
 * A program that embeds the VM -- the runtime of a cluster -- may serve the files the
 * `resources` module reads (and through it `datetime`, `locale`, `i18n`, `appdata`): it
 * attaches one host, before the program runs. The host names a resource by its package and
 * its path in the package, never by a path of the machine: under a host, `resources.path`,
 * `package_dir` and `roots` raise `ResourceException`. Without a host, `resources` reads
 * the files of its roots itself. No Koloq code attaches or replaces the host: it is the
 * embedder's.
 *
 * The package and the path are checked by `resources` before the host sees them: the
 * package is a name (no `/`, `\` or `..`), the path is relative, `/`-separated, never `..`,
 * without `.` or empty components; "" is the package's own directory. Every function is
 * called on the thread of the actor that reads: several actors call them at once.
 */
#ifndef KQVM_RESOURCE_HOST_H
#define KQVM_RESOURCE_HOST_H

#include <stddef.h>
#include <stdint.h>

/* What `stat` finds. */
#define KQVM_RESOURCE_ABSENT (-1)   /* no such file or directory in the package */
#define KQVM_RESOURCE_DIRECTORY (-2) /* a directory of the package */
#define KQVM_RESOURCE_ERROR (-3)    /* the host could not tell */

typedef struct kqvm_resource_host {
    /* The size in bytes of the file `rel` of `package` (0 or more), or one of the values
     * above. */
    int64_t (*stat)(void* ctx, const char* package, const char* rel);
    /* Up to `length` bytes of the file `rel` of `package` from `offset` into `buf`: the count
     * read, fewer at the end of the file; -1 when the file cannot be read. */
    int64_t (*read)(void* ctx, const char* package, const char* rel, int64_t offset, uint8_t* buf,
                    int64_t length);
    /* The entries of the directory `rel` of `package`, each handed to `each` once, with
     * whether it is a directory, in any order: 1, or 0 when it is no directory of the
     * package. */
    int (*list)(void* ctx, const char* package, const char* rel,
                void (*each)(void* each_ctx, const char* name, int is_dir), void* each_ctx);
    void* ctx;
} kqvm_resource_host_t;

/* Attaches the host, before the program runs: 1, or 0 when one is attached already or a
 * function is missing. The structure is copied. */
int kqvm_resource_host_attach(const kqvm_resource_host_t* host);

/* Detaches the host, after the program has stopped. */
void kqvm_resource_host_detach(void);

/* Attaches the VM's own host, which serves the directory `root` as a cluster would serve a
 * package's files: `<root>/<package>/<rel>` (KQVM_RESOURCE_HOST=<root>). The string is
 * copied. */
int kqvm_resource_host_attach_directory(const char* root);

#endif
