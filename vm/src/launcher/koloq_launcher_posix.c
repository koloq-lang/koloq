/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* koloq-launcher -- the launcher of the tools that run ON the VM, on macOS and Linux.
 *
 * Each tool is a Koloq program, `<bin>/kqx/<tool>.kqx`. This one executable is COPIED
 * under each tool's name (`kqc`, `koloq`, ..., `koloq-dap`); at run time it
 * finds its own file -- links resolved, so a link in /usr/local/bin works -- reads
 * `<name>.launch` beside it (a few `key=value` lines the build writes) and REPLACES
 * itself with:
 *
 *     <vm> [--heap-size <heap>] [<vm_args>...] [<kqx> --] <the caller's args>
 *
 *   vm       the VM's file name, looked for beside the launcher first, then on PATH.
 *            Required.
 *   heap     the default heap; KOLOQ_<NAME>_HEAP_SIZE overrides it (NAME upper-cased,
 *            '-' -> '_').
 *   vm_args  extra VM arguments, separated by blanks (`--dap-server`).
 *   kqx      the program, relative to the launcher's directory. When set it must exist,
 *            and is followed by `--`: everything after the program is the program's.
 *
 * The contract is the Windows launcher's (koloq_launcher_win32.c), so the build writes
 * the same `.launch` files on every system. Here the launcher execs the VM: the VM IS
 * the process the caller started -- its signals, its exit code, its pid -- with nothing
 * left between them. The caller's arguments are passed as they came, never re-split.
 *
 * Standalone on purpose: no PAL, no VM code, only libc.
 */
#define _POSIX_C_SOURCE 200809L
#if defined(__APPLE__)
#define _DARWIN_C_SOURCE
#endif

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <mach-o/dyld.h>
#endif

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

static char g_name[PATH_MAX];

static void nl_error(const char* fmt, const char* a, const char* b) {
    fprintf(stderr, "%s: ", g_name[0] != '\0' ? g_name : "koloq-launcher");
    fprintf(stderr, fmt, a, b);
    fputc('\n', stderr);
}

/* The launcher's own file, absolute, links resolved (malloc'd), or NULL. */
static char* nl_self(const char* argv0) {
    char raw[PATH_MAX];
#if defined(__APPLE__)
    uint32_t size = (uint32_t)sizeof(raw);
    if (_NSGetExecutablePath(raw, &size) == 0) {
        return realpath(raw, NULL);
    }
#elif defined(__linux__)
    ssize_t n = readlink("/proc/self/exe", raw, sizeof(raw) - 1);
    if (n > 0 && (size_t)n < sizeof(raw) - 1) {
        raw[n] = '\0';
        return realpath(raw, NULL);
    }
#endif
    /* No system answer: argv[0] when it names a path. */
    return strchr(argv0, '/') != NULL ? realpath(argv0, NULL) : NULL;
}

typedef struct {
    char vm[PATH_MAX];
    char heap[64];
    char vm_args[1024];
    char kqx[PATH_MAX];
} nl_config_t;

static void nl_trim(char* s) {
    size_t n = strlen(s);
    while (n > 0 && (s[n - 1] == '\r' || s[n - 1] == '\n' || s[n - 1] == ' ' || s[n - 1] == '\t')) {
        s[--n] = '\0';
    }
}

/* `key=value` lines; unknown keys and blank or '#' lines are ignored. */
static int nl_read_config(const char* path, nl_config_t* cfg) {
    FILE* f = fopen(path, "rb");
    if (f == NULL) {
        return 0;
    }
    char line[2048];
    while (fgets(line, sizeof(line), f) != NULL) {
        nl_trim(line);
        if (line[0] == '\0' || line[0] == '#') {
            continue;
        }
        char* eq = strchr(line, '=');
        if (eq == NULL) {
            continue;
        }
        *eq = '\0';
        const char* value = eq + 1;
        char* dst = NULL;
        size_t cap = 0;
        if (strcmp(line, "vm") == 0) {
            dst = cfg->vm;
            cap = sizeof(cfg->vm);
        } else if (strcmp(line, "heap") == 0) {
            dst = cfg->heap;
            cap = sizeof(cfg->heap);
        } else if (strcmp(line, "vm_args") == 0) {
            dst = cfg->vm_args;
            cap = sizeof(cfg->vm_args);
        } else if (strcmp(line, "kqx") == 0) {
            dst = cfg->kqx;
            cap = sizeof(cfg->kqx);
        }
        if (dst != NULL && strlen(value) < cap) {
            memcpy(dst, value, strlen(value) + 1);
        }
    }
    fclose(f);
    return 1;
}

static int nl_is_executable(const char* path) {
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode) && access(path, X_OK) == 0;
}

/* `name` on PATH, into `out`. 1 if found. */
static int nl_on_path(const char* name, char* out, size_t cap) {
    const char* path = getenv("PATH");
    while (path != NULL && *path != '\0') {
        const char* end = strchr(path, ':');
        size_t len = end != NULL ? (size_t)(end - path) : strlen(path);
        if (len > 0 && len + strlen(name) + 2 <= cap) {
            memcpy(out, path, len);
            out[len] = '/';
            strcpy(out + len + 1, name);
            if (nl_is_executable(out)) {
                return 1;
            }
        }
        path = end != NULL ? end + 1 : NULL;
    }
    return 0;
}

int main(int argc, char** argv) {
    char* self = nl_self(argc > 0 ? argv[0] : "");
    if (self == NULL) {
        fprintf(stderr, "koloq-launcher: cannot find its own file\n");
        return 1;
    }
    /* dir = everything up to the last '/'; name = the rest. */
    char* slash = strrchr(self, '/');
    if (slash == NULL || strlen(slash + 1) >= sizeof(g_name)) {
        return 1;
    }
    strcpy(g_name, slash + 1);
    slash[1] = '\0';
    const char* dir = self; /* ends with '/' */

    char path[PATH_MAX];
    if (snprintf(path, sizeof(path), "%s%s.launch", dir, g_name) >= (int)sizeof(path)) {
        return 1;
    }
    static nl_config_t cfg;
    if (!nl_read_config(path, &cfg) || cfg.vm[0] == '\0') {
        nl_error("missing or incomplete %s (rebuild: build/build.sh tools)%s", path, "");
        return 1;
    }

    /* The VM: beside the launcher, else on PATH. */
    char vm[PATH_MAX];
    if (snprintf(vm, sizeof(vm), "%s%s", dir, cfg.vm) >= (int)sizeof(vm)) {
        return 1;
    }
    if (!nl_is_executable(vm) && !nl_on_path(cfg.vm, vm, sizeof(vm))) {
        nl_error("no VM found -- neither %s%s nor one on PATH", dir, cfg.vm);
        return 1;
    }

    /* At most: vm, --heap-size, heap, the vm_args, kqx, --, the caller's args, NULL. */
    size_t vm_arg_count = 0;
    for (const char* c = cfg.vm_args; *c != '\0'; c++) {
        vm_arg_count++;                             /* an upper bound: one per character */
    }
    char** args = (char**)malloc(sizeof(char*) * ((size_t)argc + vm_arg_count + 6));
    if (args == NULL) {
        return 1;
    }
    size_t n = 0;
    args[n++] = vm;

    char heap_var[PATH_MAX];
    if (cfg.heap[0] != '\0') {
        snprintf(heap_var, sizeof(heap_var), "KOLOQ_%s_HEAP_SIZE", g_name);
        for (char* c = heap_var; *c != '\0'; c++) {
            *c = (*c == '-') ? '_' : (char)toupper((unsigned char)*c);
        }
        const char* h = getenv(heap_var);
        args[n++] = "--heap-size";
        args[n++] = (h != NULL && h[0] != '\0') ? (char*)h : cfg.heap;
    }
    for (char* tok = strtok(cfg.vm_args, " \t"); tok != NULL; tok = strtok(NULL, " \t")) {
        args[n++] = tok;
    }
    char kqx[PATH_MAX];
    if (cfg.kqx[0] != '\0') {
        if (snprintf(kqx, sizeof(kqx), "%s%s", dir, cfg.kqx) >= (int)sizeof(kqx)) {
            return 1;
        }
        struct stat st;
        if (stat(kqx, &st) != 0) {
            nl_error("missing %s (rebuild: build/build.sh tools)%s", kqx, "");
            return 1;
        }
        args[n++] = kqx;
        args[n++] = "--";
    }
    for (int i = 1; i < argc; i++) {
        args[n++] = argv[i];
    }
    args[n] = NULL;

    execv(vm, args);
    nl_error("cannot start %s: %s", vm, strerror(errno));
    return 1;
}
