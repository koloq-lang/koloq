#ifndef KQVM_TEST_SUPPORT_H
#define KQVM_TEST_SUPPORT_H

/* Scratch files and directories for the C unit tests, portable:
 * the platform's temporary directory and path separator instead of a
 * hard-coded "/tmp/...", and the PAL for every filesystem call (UTF-8 paths
 * on Windows too -- a user directory may well hold non-ASCII). On POSIX the
 * temporary directory is "/tmp".
 *
 * Header-only, `static inline`: a test that does not use a helper gets no
 * unused-function warning.
 */

#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "kqvm/pal.h"

/* The platform's path separator, as a string, for building expected paths. */
#define KQVM_TEST_SEP (pal_path_separator())

/* dir + separator + name into `out` (asserting it fits). */
static inline void kqvm_test_join(char* out, size_t cap, const char* dir, const char* name) {
    int n = snprintf(out, cap, "%s%s%s", dir, KQVM_TEST_SEP, name);
    assert(n >= 0 && (size_t)n < cap);
}

/* A path in the temporary directory ("/tmp/<name>" on POSIX). */
static inline void kqvm_test_tmp_path(char* out, size_t cap, const char* name) {
    char dir[1024];
    if (!pal_fs_default_temp_dir(dir, sizeof(dir))) {
        snprintf(dir, sizeof(dir), ".");
    }
    kqvm_test_join(out, cap, dir, name);
}

/* A fresh, empty directory in the temporary directory, named after `prefix`
 * (mkdtemp). Asserts on failure. */
static inline void kqvm_test_make_scratch_dir(char* out, size_t cap, const char* prefix) {
    char dir[1024];
    if (!pal_fs_default_temp_dir(dir, sizeof(dir))) {
        snprintf(dir, sizeof(dir), ".");
    }
    assert(pal_fs_mkdtemp(dir, prefix, "", out, cap));
}

/* Creates a symbolic link for a test that needs one. 1 when it exists. On
 * POSIX that must always work (asserted); on Windows creating a symlink needs
 * the symbolic-link privilege or Developer Mode, so a machine without either
 * SKIPS the symlink checks -- said once on stderr, never silently. */
static inline int kqvm_test_symlink(const char* target, const char* link) {
    if (pal_fs_symlink(target, link)) {
        return 1;
    }
    assert(strcmp(pal_platform_name(), "windows") == 0);
    fprintf(stderr, "  (symlink checks skipped: no symbolic-link privilege on this Windows machine)\n");
    return 0;
}

/* Removes `path` and everything under it; a missing path is not an error. */
static inline void kqvm_test_remove_tree(const char* path) {
    (void)pal_fs_rmdir(path, 1);
}

#endif /* KQVM_TEST_SUPPORT_H */
