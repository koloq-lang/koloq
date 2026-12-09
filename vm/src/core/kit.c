/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
#include "kqvm/kit.h"
#include "kqvm/pal.h"
#include "kqvm/names.h"

#include <string.h>

static int kit_is_separator(char c) {
#if defined(_WIN32)
    return c == '/' || c == '\\';
#else
    return c == '/';
#endif
}

/* The length of `path`'s directory part: up to its last separator, that
 * separator excluded; 0 when it has none. */
static size_t kit_dir_length(const char* path, size_t len) {
    while (len > 0 && !kit_is_separator(path[len - 1])) {
        len--;
    }
    return len > 0 ? len - 1 : 0;
}

/* <prefix><sep><rel>, malloc'd (pal_free), or NULL. */
static char* kit_join(const char* prefix, const char* rel) {
    size_t cap = strlen(prefix) + strlen(rel) + 2;
    char* out = (char*)pal_alloc(cap);
    if (out != NULL && !pal_path_join(prefix, rel, out, cap)) {
        pal_free(out);
        out = NULL;
    }
    return out;
}

char* kqvm_kit_prefix(const char* exe_path) {
    if (exe_path == NULL) {
        return NULL;
    }
    size_t bin = kit_dir_length(exe_path, strlen(exe_path));
    size_t prefix = kit_dir_length(exe_path, bin);
    if (bin == 0 || prefix == 0) {
        return NULL;                                /* no <prefix>/bin/ above the executable */
    }
    char* dir = (char*)pal_alloc(prefix + 1);
    if (dir == NULL) {
        return NULL;
    }
    memcpy(dir, exe_path, prefix);
    dir[prefix] = '\0';
    char* marker = kit_join(dir, kqvm_names_kit_marker());
    int in_kit = marker != NULL && pal_path_exists(marker);
    pal_free(marker);
    if (!in_kit) {
        pal_free(dir);
        return NULL;
    }
    return dir;
}

/* Sets `name` to <prefix>/<rel> when it is unset or empty and, if `must_exist`,
 * when that directory exists. 1 if it set it. */
static int kit_set_missing(const char* name, const char* prefix, const char* rel, int must_exist) {
    char* current = pal_env_get(name);
    int missing = current == NULL || current[0] == '\0';
    pal_free(current);
    if (!missing) {
        return 0;
    }
    char* dir = kit_join(prefix, rel);
    int set = dir != NULL && (!must_exist || pal_path_exists(dir)) && pal_env_set(name, dir);
    pal_free(dir);
    return set;
}

int kqvm_kit_set_env(const char* prefix) {
    if (prefix == NULL) {
        return 0;
    }
    return kit_set_missing("KOLOQ_STD_LIB", prefix, "lib", 0)
         + kit_set_missing("KOLOQ_STD_BIN", prefix, "bin", 0)
         + kit_set_missing("KOLOQ_STD_DOC", prefix, "doc", 1);
}

void kqvm_kit_init(void) {
    char* exe = pal_exe_path();
    char* prefix = kqvm_kit_prefix(exe);
    (void)kqvm_kit_set_env(prefix);
    pal_free(prefix);
    pal_free(exe);
}
