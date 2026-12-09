/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* `.kqd` search path. See include/kqvm/dynlib.h for
 * the rules.
 */
#include "kqvm/dynlib.h"

#include <stdlib.h>
#include <string.h>

#include "kqvm/pal.h"
#include "kqvm/names.h"

static char** g_paths = NULL;
static size_t g_count = 0;
static size_t g_capacity = 0;

static size_t g_region_size = KQVM_DYNLIB_DEFAULT_REGION_SIZE;

size_t kqvm_dynlib_region_size(void) {
    return g_region_size;
}

void kqvm_dynlib_set_region_size(size_t size) {
    g_region_size = size;
}

static size_t g_type_table = KQVM_DYNLIB_PROGRAM_TYPE_TABLE;

size_t kqvm_dynlib_type_table(void) {
    return g_type_table;
}

void kqvm_dynlib_set_type_table(size_t entries) {
    g_type_table = entries < KQVM_DYNLIB_DEFAULT_TYPE_TABLE ? KQVM_DYNLIB_DEFAULT_TYPE_TABLE
                 : entries > KQVM_DYNLIB_MAX_TYPE_TABLE ? KQVM_DYNLIB_MAX_TYPE_TABLE : entries;
}

static const char* const KQVM_DYNLIB_DEFAULT_PATHS[] = {
    ".", "./lib", "/usr/lib/koloq", "/usr/local/lib/koloq",
};

static char* kqvm_dynlib_strdup(const char* s) {
    size_t n = strlen(s);
    char* copy = (char*)pal_alloc(n + 1);
    if (copy != NULL) {
        memcpy(copy, s, n + 1);
    }
    return copy;
}

void kqvm_dynlib_paths_release(void) {
    for (size_t i = 0; i < g_count; i++) {
        pal_free(g_paths[i]);
    }
    pal_free(g_paths);
    g_paths = NULL;
    g_count = 0;
    g_capacity = 0;
}

/* Inserts at `index` (0 = front), growing the array as needed. */
static int kqvm_dynlib_insert(size_t index, const char* dir) {
    if (g_count == g_capacity) {
        size_t cap = g_capacity == 0 ? 8 : g_capacity * 2;
        char** grown = (char**)pal_alloc(cap * sizeof(char*));
        if (grown == NULL) {
            return 0;
        }
        if (g_count > 0) {
            memcpy(grown, g_paths, g_count * sizeof(char*));
        }
        pal_free(g_paths);
        g_paths = grown;
        g_capacity = cap;
    }
    char* copy = kqvm_dynlib_strdup(dir);
    if (copy == NULL) {
        return 0;
    }
    memmove(&g_paths[index + 1], &g_paths[index], (g_count - index) * sizeof(char*));
    g_paths[index] = copy;
    g_count++;
    return 1;
}

void kqvm_dynlib_paths_reset(void) {
    kqvm_dynlib_paths_release();
    size_t n = sizeof(KQVM_DYNLIB_DEFAULT_PATHS) / sizeof(KQVM_DYNLIB_DEFAULT_PATHS[0]);
    for (size_t i = 0; i < n; i++) {
        (void)kqvm_dynlib_insert(g_count, KQVM_DYNLIB_DEFAULT_PATHS[i]);
    }
}

int kqvm_dynlib_add_search_path(const char* dir) {
    if (g_paths == NULL) {
        kqvm_dynlib_paths_reset();
    }
    for (size_t i = 0; i < g_count; i++) {
        if (strcmp(g_paths[i], dir) == 0) {
            return 1;
        }
    }
    return kqvm_dynlib_insert(0, dir);
}

size_t kqvm_dynlib_search_path_count(void) {
    if (g_paths == NULL) {
        kqvm_dynlib_paths_reset();
    }
    return g_count;
}

int kqvm_dynlib_configure(const char* const* cli_dirs, size_t count) {
    kqvm_dynlib_paths_reset();
    if (count > 0) {
        for (size_t i = 0; i < count; i++) {
            if (!kqvm_dynlib_add_search_path(cli_dirs[i])) {
                return 0;
            }
        }
        return 1;
    }
    /* KOLOQ_LIB_DIR, split on the platform's path-list separator with empty
     * entries dropped -- kqc's `[d for d in env.split(":") if d]` on POSIX,
     * ';' on Windows, where ':' follows every drive letter. */
    char* env = kqvm_names_env_get("LIB_DIR");
    const char sep = pal_path_list_separator();
    int any = 0;
    if (env != NULL && env[0] != '\0') {
        const char* p = env;
        while (*p != '\0') {
            const char* end = strchr(p, sep);
            size_t len = end != NULL ? (size_t)(end - p) : strlen(p);
            if (len > 0) {
                char* dir = (char*)pal_alloc(len + 1);
                if (dir == NULL) {
                    pal_free(env);
                    return 0;
                }
                memcpy(dir, p, len);
                dir[len] = '\0';
                int ok = kqvm_dynlib_add_search_path(dir);
                pal_free(dir);
                if (!ok) {
                    pal_free(env);
                    return 0;
                }
                any = 1;
            }
            if (end == NULL) {
                break;
            }
            p = end + 1;
        }
    }
    pal_free(env);
    if (!any) {
        return kqvm_dynlib_add_search_path("./lib");
    }
    return 1;
}

int kqvm_dynlib_add_program_dir(const char* program_path) {
    if (g_paths == NULL) {
        kqvm_dynlib_paths_reset();
    }
    if (program_path == NULL) {
        return 1;
    }
    size_t len = strlen(program_path);
    size_t cut = len;
    while (cut > 0 && !pal_path_has_separator(program_path + cut - 1)) {
        cut--;
    }
    if (cut == 0) {
        return 1;                                   /* `app.nxe`: its directory is `.`, searched already */
    }
    char* dir = (char*)pal_alloc(cut + 1);
    if (dir == NULL) {
        return 0;
    }
    memcpy(dir, program_path, cut);
    dir[cut] = '\0';
    if (cut > 1) {
        dir[cut - 1] = '\0';                        /* `bin/`: `bin` (`/` stays `/`) */
    }
    for (size_t i = 0; i < g_count; i++) {
        if (strcmp(g_paths[i], dir) == 0) {
            pal_free(dir);
            return 1;                               /* named by -l or KOLOQ_LIB_DIR already */
        }
    }
    /* before the defaults: after -l, KOLOQ_LIB_DIR and ./lib, which keep their precedence */
    size_t at = g_count;
    for (size_t i = 0; i < g_count; i++) {
        if (strcmp(g_paths[i], ".") == 0) {
            at = i;
            break;
        }
    }
    int ok = kqvm_dynlib_insert(at, dir);
    pal_free(dir);
    return ok;
}

/* os.path.join(dir, name) for a relative `name`: one separator between them
 * unless `dir` already ends with one (or is empty) -- '/' on POSIX, '\' on
 * Windows, where a trailing '/' counts too (pal_path_has_separator). */
static int kqvm_dynlib_join(const char* dir, const char* name, char* out, size_t out_size) {
    size_t dlen = strlen(dir);
    size_t nlen = strlen(name);
    int sep = dlen > 0 && !pal_path_has_separator(dir + dlen - 1);
    size_t total = dlen + (size_t)sep + nlen;
    if (total + 1 > out_size) {
        return 0;
    }
    memcpy(out, dir, dlen);
    if (sep) {
        out[dlen] = pal_path_separator()[0];
    }
    memcpy(out + dlen + (size_t)sep, name, nlen + 1);
    return 1;
}

int kqvm_dynlib_find(const char* name, char* out, size_t out_size) {
    if (name == NULL || out == NULL || out_size == 0) {
        return 0;
    }
    /* Ensure the .kqd extension. */
    char with_ext[4096];
    size_t nlen = strlen(name);
    int has_ext = nlen >= 4 && kqvm_names_is_dynamic_ext(name + nlen - 4);
    if (nlen + (has_ext ? 0 : 4) + 1 > sizeof(with_ext)) {
        return 0;
    }
    memcpy(with_ext, name, nlen + 1);
    if (!has_ext) {
        memcpy(with_ext + nlen, kqvm_names_dynamic_ext(), 5);
    }

    if (pal_path_is_absolute(with_ext)) {
        /* os.path.join(dir, "/abs") is "/abs": an absolute name is found
         * only where it is, whatever the search path. */
        if (!pal_path_exists(with_ext) || strlen(with_ext) + 1 > out_size) {
            return 0;
        }
        memcpy(out, with_ext, strlen(with_ext) + 1);
        return 1;
    }

    size_t count = kqvm_dynlib_search_path_count();
    for (size_t i = 0; i < count; i++) {
        if (kqvm_dynlib_join(g_paths[i], with_ext, out, out_size) && pal_path_exists(out)) {
            return 1;
        }
    }
    return 0;
}

/* ---- Allowlist (library_policy.is_dynlib_allowed) ------------------------ */

static char* g_allowlist_option = NULL;

void kqvm_dynlib_set_allowlist(const char* comma_separated) {
    if (g_allowlist_option != NULL) {
        pal_free(g_allowlist_option);
        g_allowlist_option = NULL;
    }
    if (comma_separated != NULL) {
        g_allowlist_option = kqvm_dynlib_strdup(comma_separated);
    }
}

static int kqvm_dynlib_is_space(char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v';
}

/* Whether `name` is one of the comma-separated, whitespace-trimmed,
 * non-empty entries of `list`. Sets *any to whether `list` has at least
 * one non-empty entry. */
static int kqvm_dynlib_list_contains(const char* list, const char* name, int* any) {
    size_t name_len = strlen(name);
    const char* p = list;
    *any = 0;
    int found = 0;
    for (;;) {
        const char* comma = strchr(p, ',');
        const char* end = comma != NULL ? comma : p + strlen(p);
        const char* a = p;
        const char* b = end;
        while (a < b && kqvm_dynlib_is_space(*a)) a++;
        while (b > a && kqvm_dynlib_is_space(b[-1])) b--;
        if (b > a) {
            *any = 1;
            if ((size_t)(b - a) == name_len && memcmp(a, name, name_len) == 0) {
                found = 1;
            }
        }
        if (comma == NULL) {
            break;
        }
        p = comma + 1;
    }
    return found;
}

int kqvm_dynlib_name_allowed(const char* name) {
    /* The environment variable first when it is set and non-empty, then the
     * option when it is non-empty; neither means
     * no restriction. A value made only of commas and blanks is an EMPTY
     * allowlist that denies everything, from either source -- it
     * parses to an empty set, which contains no name. */
    char* env = kqvm_names_env_get("DYNLIB_ALLOWLIST");   /* UTF-8, Windows included */
    int any;
    if (env != NULL && env[0] != '\0') {
        int allowed = kqvm_dynlib_list_contains(env, name, &any);
        pal_free(env);
        return allowed;
    }
    pal_free(env);
    if (g_allowlist_option == NULL || g_allowlist_option[0] == '\0') {
        return 1;
    }
    return kqvm_dynlib_list_contains(g_allowlist_option, name, &any);
}
