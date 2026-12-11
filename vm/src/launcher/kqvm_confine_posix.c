/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* kqvm-confine -- starts `kqvm` confined, on macOS and Linux (doc/tools/spec/kqvm-confine.md).
 *
 *     kqvm-confine [--memory <size>] [--cpu <cores>] [--files <n>]
 *                 [--read <dir>]... [--temp <dir>] [--channel <fd>]
 *                 [--user <account>] [--check]
 *                 -- <kqvm> [kqvm's options] <program.kqx> [arguments]
 *
 * It sets the limits, then the confinement, then REPLACES itself with `kqvm` (exec): the VM
 * is the process the caller started, its pid, its signals, its exit status. What it cannot
 * apply on this system it refuses (KQVM-E401 to KQVM-E405, status 125), and it never starts
 * `kqvm` without its confinement.
 *
 * macOS: the system's sandbox (sandbox_init), a profile that refuses everything but
 *   - reading the `--read` trees, and the few paths `kqvm` needs to start (confine_defaults);
 *   - reading and writing the `--temp` tree;
 *   - the exec of `kqvm` itself;
 *   - reading the system's values (sysctl), which the C library reads.
 * No network (an inherited `--channel` socket goes on working), no child process, no other
 * exec, no write elsewhere. `--files` is RLIMIT_NOFILE; the system limits neither a process's
 * memory nor its processor time: `--memory` and `--cpu` are refused (KQVM-E401).
 *
 * Linux: Landlock grants the same files (and refuses TCP from its ABI 4, signals to other
 *   processes from its ABI 6); seccomp refuses a new socket, a child process (a clone that is not
 *   a thread), ptrace, another process's memory or signals, io_uring. `--memory` and `--cpu` are
 *   a control group (v2) made beside the caller's own. Without Landlock: refused (KQVM-E401).
 *
 * The others: refused (KQVM-E401) until their confinement is written here.
 *
 * Standalone on purpose: no PAL, no VM code, only libc and the system's own calls.
 */
#define _POSIX_C_SOURCE 200809L
#if defined(__APPLE__)
#define _DARWIN_C_SOURCE
#endif
#if defined(__linux__) && !defined(_GNU_SOURCE)   /* the Makefile defines it for a glibc build */
#define _GNU_SOURCE
#endif

#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <limits.h>
#include <pwd.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#if defined(__linux__)
#include <elf.h>
#include <linux/audit.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <sched.h>
#include <stddef.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#endif
#if defined(__linux__)
/* Landlock's system calls, the same numbers on every processor; a system's headers may predate them */
#ifndef __NR_landlock_create_ruleset
#define __NR_landlock_create_ruleset 444
#endif
#ifndef __NR_landlock_add_rule
#define __NR_landlock_add_rule 445
#endif
#ifndef __NR_landlock_restrict_self
#define __NR_landlock_restrict_self 446
#endif
#endif

#if defined(__APPLE__)
#include <mach-o/fat.h>
#include <mach-o/loader.h>
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#include <sandbox.h>
#endif

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

#include "../../include/kqvm/begun_option.h"

/* The status of a refusal: not one a program gives with os.exit in practice, as `env` and
 * container runtimes use it for their own errors. */
#define CONFINE_REFUSED 125

static void refuse(int code, const char* fmt, ...) {
    va_list ap;
    fprintf(stderr, "kqvm-confine: KQVM-E%d: ", code);
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
    exit(CONFINE_REFUSED);
}

/* ---- The rules of the profile -------------------------------------------------------------- */

enum { RULE_READ_TREE, RULE_READ_ENTRY, RULE_WAY_ENTRY, RULE_WRITE_TREE, RULE_EXEC };

typedef struct {
    int kind;
    char* path;
    const char* why; /* what --check prints beside it */
} confine_rule_t;

static confine_rule_t* g_rules = NULL;
static size_t g_rule_count = 0, g_rule_cap = 0;

static void add_rule(int kind, const char* path, const char* why) {
    for (size_t i = 0; i < g_rule_count; i++) {
        if (g_rules[i].kind == kind && strcmp(g_rules[i].path, path) == 0) {
            return;
        }
    }
    if (g_rule_count == g_rule_cap) {
        size_t cap = g_rule_cap == 0 ? 32 : g_rule_cap * 2;
        confine_rule_t* grown = (confine_rule_t*)realloc(g_rules, cap * sizeof(confine_rule_t));
        if (grown == NULL) {
            refuse(403, "out of memory building the profile");
        }
        g_rules = grown;
        g_rule_cap = cap;
    }
    char* copy = strdup(path);
    if (copy == NULL) {
        refuse(403, "out of memory building the profile");
    }
    g_rules[g_rule_count].kind = kind;
    g_rules[g_rule_count].path = copy;
    g_rules[g_rule_count].why = why;
    g_rule_count++;
}

/* A path the profile can name: absolute, printable, no `"` nor `\` (a profile's string). */
static int path_nameable(const char* p) {
    if (p[0] != '/') {
        return 0;
    }
    for (const unsigned char* c = (const unsigned char*)p; *c != '\0'; c++) {
        if (*c < 0x20 || *c == 0x7f || *c == '"' || *c == '\\') {
            return 0;
        }
    }
    return 1;
}

/* ---- macOS: the way to a path, and the libraries of `kqvm` ---------------------------------- */

#if defined(__APPLE__)

/* `path` (absolute) without its `.` and `..` components, into `out` (PATH_MAX): read where the
 * links on the way were already followed, so `..` is the parent written before it. */
static void normalize(const char* path, char* out) {
    size_t len = 0;
    const char* p = path;
    out[0] = '\0';
    while (*p != '\0') {
        while (*p == '/') {
            p++;
        }
        if (*p == '\0') {
            break;
        }
        const char* end = strchr(p, '/');
        size_t n = end != NULL ? (size_t)(end - p) : strlen(p);
        if (n == 1 && p[0] == '.') {
            /* nothing */
        } else if (n == 2 && p[0] == '.' && p[1] == '.') {
            while (len > 0 && out[len - 1] != '/') {
                len--;
            }
            if (len > 0) {
                len--;
            }
            out[len] = '\0';
        } else if (len + 1 + n < PATH_MAX) {
            out[len++] = '/';
            memcpy(out + len, p, n);
            len += n;
            out[len] = '\0';
        }
        p += n;
    }
    if (len == 0) {
        strcpy(out, "/");
    }
}

/* The entries of every directory and link on the way to `path` (not their contents), the links
 * followed: what the dynamic loader opens to reach a library through /opt/homebrew/opt/... The
 * file at the end, links resolved, is written to `real` (PATH_MAX). 0 when it does not exist. */
static int add_path_entries(const char* path, const char* why, char* real, int depth) {
    if (depth > 32 || path[0] != '/') {
        return 0;
    }
    char cur[PATH_MAX];
    size_t len = 0;
    const char* p = path;
    while (*p != '\0') {
        while (*p == '/') {
            p++;
        }
        if (*p == '\0') {
            break;
        }
        const char* end = strchr(p, '/');
        size_t n = end != NULL ? (size_t)(end - p) : strlen(p);
        if (len + 1 + n >= sizeof cur) {
            return 0;
        }
        cur[len++] = '/';
        memcpy(cur + len, p, n);
        len += n;
        cur[len] = '\0';
        p += n;
        struct stat st;
        if (lstat(cur, &st) != 0) {
            return 0;
        }
        if (S_ISLNK(st.st_mode)) {
            char target[PATH_MAX];
            ssize_t t = readlink(cur, target, sizeof target - 1);
            if (t <= 0) {
                return 0;
            }
            target[t] = '\0';
            if (path_nameable(cur)) {
                add_rule(RULE_WAY_ENTRY, cur, why);
            }
            char joined[PATH_MAX];
            if (target[0] == '/') {
                snprintf(joined, sizeof joined, "%s%s", target, p);
            } else {
                char* slash = strrchr(cur, '/');
                *slash = '\0';
                snprintf(joined, sizeof joined, "%s/%s%s", cur, target, p);
            }
            char next[PATH_MAX];
            normalize(joined, next);
            return add_path_entries(next, why, real, depth + 1);
        }
        if (*p != '\0' && path_nameable(cur)) {
            add_rule(RULE_WAY_ENTRY, cur, why);
        }
    }
    return realpath(path, real) != NULL;
}

static int in_system(const char* p) {
    return strncmp(p, "/usr/lib/", 9) == 0 || strncmp(p, "/System/", 8) == 0;
}

typedef struct {
    char* paths[64];
    int count;
} path_list_t;

static int list_has(const path_list_t* l, const char* p) {
    for (int i = 0; i < l->count; i++) {
        if (strcmp(l->paths[i], p) == 0) {
            return 1;
        }
    }
    return 0;
}

/* The bytes of `file`'s Mach-O image for this machine's architecture (a fat file's slice),
 * malloc'd, its size in *size; NULL when it is none. */
static uint8_t* macho_image(const char* file, size_t* size) {
    FILE* f = fopen(file, "rb");
    if (f == NULL) {
        return NULL;
    }
    uint8_t* all = NULL;
    size_t n = 0, cap = 0;
    for (;;) {
        if (n == cap) {
            cap = cap == 0 ? 1 << 16 : cap * 2;
            if (cap > ((size_t)1 << 30)) {
                break;
            }
            uint8_t* grown = (uint8_t*)realloc(all, cap);
            if (grown == NULL) {
                break;
            }
            all = grown;
        }
        size_t got = fread(all + n, 1, cap - n, f);
        n += got;
        if (got == 0) {
            break;
        }
    }
    fclose(f);
    if (all == NULL || n < sizeof(struct mach_header_64)) {
        free(all);
        return NULL;
    }
    uint32_t magic;
    memcpy(&magic, all, 4);
    if (magic == MH_MAGIC_64) {
        *size = n;
        return all;
    }
    if (magic == FAT_CIGAM || magic == FAT_MAGIC) {
        struct fat_header fh;
        memcpy(&fh, all, sizeof fh);
        uint32_t archs = OSSwapBigToHostInt32(fh.nfat_arch);
#if defined(__arm64__) || defined(__aarch64__)
        cpu_type_t want = CPU_TYPE_ARM64;
#else
        cpu_type_t want = CPU_TYPE_X86_64;
#endif
        for (uint32_t i = 0; i < archs && sizeof fh + (i + 1) * sizeof(struct fat_arch) <= n; i++) {
            struct fat_arch fa;
            memcpy(&fa, all + sizeof fh + i * sizeof fa, sizeof fa);
            if ((cpu_type_t)OSSwapBigToHostInt32((uint32_t)fa.cputype) != want) {
                continue;
            }
            uint32_t off = OSSwapBigToHostInt32(fa.offset), sz = OSSwapBigToHostInt32(fa.size);
            if ((size_t)off + sz > n || sz < sizeof(struct mach_header_64)) {
                break;
            }
            uint8_t* slice = (uint8_t*)malloc(sz);
            if (slice == NULL) {
                break;
            }
            memcpy(slice, all + off, sz);
            free(all);
            memcpy(&magic, slice, 4);
            if (magic != MH_MAGIC_64) {
                free(slice);
                return NULL;
            }
            *size = sz;
            return slice;
        }
    }
    free(all);
    return NULL;
}

/* `name` with its @executable_path, @loader_path and @rpath resolved (the first that exists for
 * @rpath), into `out`; 0 when it cannot be. */
static int resolve_install_name(const char* name, const char* exe_dir, const char* loader_dir,
                                const path_list_t* rpaths, char* out, size_t cap) {
    if (strncmp(name, "@executable_path/", 17) == 0) {
        return snprintf(out, cap, "%s/%s", exe_dir, name + 17) < (int)cap;
    }
    if (strncmp(name, "@loader_path/", 13) == 0) {
        return snprintf(out, cap, "%s/%s", loader_dir, name + 13) < (int)cap;
    }
    if (strncmp(name, "@rpath/", 7) == 0) {
        for (int i = 0; i < rpaths->count; i++) {
            char base[PATH_MAX];
            if (!resolve_install_name(rpaths->paths[i], exe_dir, loader_dir, rpaths, base, sizeof base)) {
                continue;
            }
            if (snprintf(out, cap, "%s/%s", base, name + 7) < (int)cap && access(out, F_OK) == 0) {
                return 1;
            }
        }
        return 0;
    }
    if (name[0] == '@') {
        return 0;
    }
    return snprintf(out, cap, "%s", name) < (int)cap;
}

/* The libraries `image_path` loads, outside the system, added to `seen` and their own in turn;
 * `rpaths` grows with each image's LC_RPATH (the executable's first). */
static void collect_libraries(const char* image_path, const char* exe_dir, path_list_t* seen, path_list_t* rpaths) {
    size_t size = 0;
    uint8_t* img = macho_image(image_path, &size);
    if (img == NULL) {
        return;
    }
    char loader_dir[PATH_MAX];
    snprintf(loader_dir, sizeof loader_dir, "%s", image_path);
    char* slash = strrchr(loader_dir, '/');
    if (slash != NULL) {
        *slash = '\0';
    }
    struct mach_header_64 mh;
    memcpy(&mh, img, sizeof mh);
    /* the rpaths first: a library named @rpath/ may come before them */
    for (int pass = 0; pass < 2; pass++) {
        size_t at = sizeof mh;
        for (uint32_t i = 0; i < mh.ncmds && at + sizeof(struct load_command) <= size; i++) {
            struct load_command lc;
            memcpy(&lc, img + at, sizeof lc);
            if (lc.cmdsize < sizeof lc || at + lc.cmdsize > size) {
                break;
            }
            if (pass == 0 && lc.cmd == LC_RPATH && rpaths->count < 64) {
                struct rpath_command rc;
                memcpy(&rc, img + at, sizeof rc);
                if (rc.path.offset < lc.cmdsize) {
                    const char* rp = (const char*)img + at + rc.path.offset;
                    size_t max = lc.cmdsize - rc.path.offset;
                    char* copy = strndup(rp, max);
                    if (copy != NULL) {
                        rpaths->paths[rpaths->count++] = copy;
                    }
                }
            }
            if (pass == 1 && (lc.cmd == LC_LOAD_DYLIB || lc.cmd == LC_LOAD_WEAK_DYLIB || lc.cmd == LC_REEXPORT_DYLIB ||
                              lc.cmd == LC_LAZY_LOAD_DYLIB || lc.cmd == LC_LOAD_UPWARD_DYLIB)) {
                struct dylib_command dc;
                memcpy(&dc, img + at, sizeof dc);
                if (dc.dylib.name.offset < lc.cmdsize) {
                    char name[PATH_MAX];
                    size_t max = lc.cmdsize - dc.dylib.name.offset;
                    snprintf(name, sizeof name, "%.*s", (int)(max < sizeof name - 1 ? max : sizeof name - 1),
                             (const char*)img + at + dc.dylib.name.offset);
                    char path[PATH_MAX];
                    if (resolve_install_name(name, exe_dir, loader_dir, rpaths, path, sizeof path) &&
                        !in_system(path) && !list_has(seen, path) && seen->count < 64) {
                        char* copy = strdup(path);
                        if (copy != NULL) {
                            seen->paths[seen->count++] = copy;
                            char real[PATH_MAX];
                            if (realpath(path, real) != NULL) {
                                collect_libraries(real, exe_dir, seen, rpaths);
                            }
                        }
                    }
                }
            }
            at += lc.cmdsize;
        }
    }
    free(img);
}

#endif

/* ---- The defaults, from the `kqvm` to start ---------------------------------------------- */

#if defined(__linux__)
/* The program interpreter an ELF file names (PT_INTERP), into `out`; 0 when it names none (a
 * static program) or is not ELF of 64 bits. */
static int elf_interpreter(const char* file, char* out, size_t cap) {
    int ok = 0;
    FILE* f = fopen(file, "rb");
    if (f == NULL) {
        return 0;
    }
    Elf64_Ehdr eh;
    if (fread(&eh, sizeof eh, 1, f) == 1 && memcmp(eh.e_ident, ELFMAG, SELFMAG) == 0 &&
        eh.e_ident[EI_CLASS] == ELFCLASS64 && eh.e_phentsize == sizeof(Elf64_Phdr)) {
        for (unsigned i = 0; i < eh.e_phnum && !ok; i++) {
            Elf64_Phdr ph;
            if (fseek(f, (long)(eh.e_phoff + (Elf64_Off)i * sizeof ph), SEEK_SET) != 0 || fread(&ph, sizeof ph, 1, f) != 1) {
                break;
            }
            if (ph.p_type == PT_INTERP && ph.p_filesz > 1 && ph.p_filesz < cap &&
                fseek(f, (long)ph.p_offset, SEEK_SET) == 0 && fread(out, 1, ph.p_filesz, f) == ph.p_filesz) {
                out[ph.p_filesz - 1] = '\0';
                ok = out[0] == '/';
            }
        }
    }
    fclose(f);
    return ok;
}
#endif

/* The rules every confinement has, and those `kqvm` (resolved: `kqvm_real`) needs to start. */
static void confine_defaults(const char* kqvm_real) {
#if defined(__APPLE__)
    add_rule(RULE_READ_ENTRY, "/", "the root's entry, not its tree");
    add_rule(RULE_READ_TREE, "/usr/lib", "the system's libraries");
    add_rule(RULE_READ_TREE, "/System", "the system's libraries and their cache");
    add_rule(RULE_READ_ENTRY, "/dev/null", "a device");
    add_rule(RULE_READ_ENTRY, "/dev/urandom", "a device");
    add_rule(RULE_READ_ENTRY, "/dev/random", "a device");
#elif defined(__linux__)
    /* Landlock grants a tree, or a file: only those that exist are named */
    static const char* const trees[] = {"/lib", "/lib64", "/usr/lib", "/usr/lib64", "/usr/local/lib",
                                        "/usr/share/zoneinfo"};
    static const char* const files[] = {"/etc/ld.so.cache", "/etc/ld.so.conf", "/etc/localtime", "/proc/meminfo",
                                        "/dev/null", "/dev/urandom", "/dev/random"};
    struct stat st;
    for (size_t i = 0; i < sizeof trees / sizeof trees[0]; i++) {
        char real[PATH_MAX];
        if (realpath(trees[i], real) != NULL && stat(real, &st) == 0 && S_ISDIR(st.st_mode)) {
            add_rule(RULE_READ_TREE, real, "the system's libraries and time zones");
        }
    }
    for (size_t i = 0; i < sizeof files / sizeof files[0]; i++) {
        char real[PATH_MAX];
        if (realpath(files[i], real) != NULL && stat(real, &st) == 0 && !S_ISDIR(st.st_mode)) {
            add_rule(RULE_READ_ENTRY, real, "the loader's cache, the time, a device");
        }
    }
    /* its own entries only: /proc/self is this pid's, which the exec keeps */
    char self[64];
    snprintf(self, sizeof self, "/proc/%ld", (long)getpid());
    if (stat(self, &st) == 0) {
        add_rule(RULE_READ_TREE, self, "the process's own /proc");
    }
#endif
    if (kqvm_real == NULL) {
        return;
    }
    add_rule(RULE_READ_ENTRY, kqvm_real, "kqvm");
    add_rule(RULE_EXEC, kqvm_real, "kqvm, and nothing else");
#if defined(__linux__)
    /* the kernel opens kqvm's program interpreter (the dynamic loader) as it opens kqvm: to execute */
    char interp[PATH_MAX];
    if (elf_interpreter(kqvm_real, interp, sizeof interp)) {
        char real[PATH_MAX];
        if (realpath(interp, real) != NULL && path_nameable(real)) {
            add_rule(RULE_EXEC, real, "kqvm's dynamic loader");
        }
    }
#endif
#if defined(__APPLE__)
    char exe_dir[PATH_MAX];
    snprintf(exe_dir, sizeof exe_dir, "%s", kqvm_real);
    char* slash = strrchr(exe_dir, '/');
    if (slash != NULL) {
        *slash = '\0';
    }
    path_list_t libs = {{0}, 0}, rpaths = {{0}, 0};
    collect_libraries(kqvm_real, exe_dir, &libs, &rpaths);
    for (int i = 0; i < libs.count; i++) {
        char lib_real[PATH_MAX];
        if (add_path_entries(libs.paths[i], "the way to a library of kqvm", lib_real, 0)) {
            char* s = strrchr(lib_real, '/');
            if (s != NULL && s != lib_real) {
                *s = '\0';
                if (path_nameable(lib_real)) {
                    add_rule(RULE_READ_TREE, lib_real, "a library of kqvm");
                }
            }
        }
        free(libs.paths[i]);
    }
    for (int i = 0; i < rpaths.count; i++) {
        free(rpaths.paths[i]);
    }
#endif
}

/* ---- The options ------------------------------------------------------------------------- */

typedef struct {
    const char* memory;
    const char* cpu;
    long files;           /* -1: not given */
    const char* reads[64];
    int read_count;
    const char* temp;
    int channel;          /* -1: none */
    const char* user;
    int check;
    char** command;       /* after `--`: kqvm and its arguments; NULL when absent */
} confine_options_t;

static long parse_count(const char* opt, const char* v, long max) {
    char* end = NULL;
    errno = 0;
    long n = strtol(v, &end, 10);
    if (errno != 0 || end == v || *end != '\0' || n < 0 || n > max) {
        refuse(405, "%s takes a whole number from 0 to %ld, not `%s`", opt, max, v);
    }
    return n;
}

/* The long options, `--check` included; all but it take a value. */
static const char* const LONG_OPTIONS[] = {
    "--check", "--memory", "--cpu", "--files", "--read", "--temp", "--channel", "--user", NULL};

/* Whether `a` is one of the options that take a value. */
static int known_option(const char* a) {
    for (int i = 1; LONG_OPTIONS[i] != NULL; i++) {
        if (strcmp(a, LONG_OPTIONS[i]) == 0) {
            return 1;
        }
    }
    return 0;
}

static void parse_options(int argc, char** argv, confine_options_t* o) {
    memset(o, 0, sizeof *o);
    o->files = -1;
    o->channel = -1;
    int i = 1, dashes = 0;
    for (; i < argc; i++) {
        const char* a = argv[i];
        if (strcmp(a, "--") == 0) {
            i++;
            dashes = 1;
            break;
        }
        if (strcmp(a, "--check") == 0) {
            o->check = 1;
            continue;
        }
        if (strncmp(a, "--", 2) != 0) {
            refuse(405, "`%s` is not an option: the command comes after `--`", a);
        }
        if (!known_option(a)) {
            char begun[256];
            if (kqvm_begun_option(begun, sizeof begun, a, LONG_OPTIONS) > 0) {
                refuse(405, "unknown option %s: %s", a, begun);
            }
            refuse(405, "unknown option %s", a);
        }
        if (i + 1 >= argc) {
            refuse(405, "%s needs a value", a);
        }
        const char* v = argv[++i];
        if (strcmp(a, "--memory") == 0) {
            o->memory = v;
        } else if (strcmp(a, "--cpu") == 0) {
            o->cpu = v;
        } else if (strcmp(a, "--files") == 0) {
            o->files = parse_count(a, v, 1L << 20);
        } else if (strcmp(a, "--read") == 0) {
            if (o->read_count == 64) {
                refuse(405, "more than 64 --read");
            }
            o->reads[o->read_count++] = v;
        } else if (strcmp(a, "--temp") == 0) {
            if (o->temp != NULL) {
                refuse(405, "--temp is given once");
            }
            o->temp = v;
        } else if (strcmp(a, "--channel") == 0) {
            o->channel = (int)parse_count(a, v, INT_MAX);
        } else if (strcmp(a, "--user") == 0) {
            o->user = v;
        } else {
            refuse(405, "unknown option %s", a);
        }
    }
    if (dashes) {
        o->command = argv + i;
        if (i >= argc) {
            refuse(405, "no kqvm after `--`");
        }
    } else if (!o->check) {
        refuse(405, "`--` and the command to start are missing");
    }
}

/* `dir` resolved, which must be a directory the profile can name; refused (KQVM-E405) otherwise. */
static char* real_directory(const char* opt, const char* dir) {
    char* real = realpath(dir, NULL);
    struct stat st;
    if (real == NULL || stat(real, &st) != 0 || !S_ISDIR(st.st_mode)) {
        refuse(405, "%s %s: not a directory", opt, dir);
    }
    if (!path_nameable(real) || strcmp(real, "/") == 0) {
        refuse(405, "%s %s: a directory the confinement cannot name", opt, dir);
    }
    return real;
}

/* ---- What this system applies ------------------------------------------------------------ */

static const char* rule_name(int kind) {
    switch (kind) {
    case RULE_READ_TREE: return "read, the tree";
    case RULE_READ_ENTRY: return "read, the entry";
    case RULE_WAY_ENTRY: return "its attributes, links";
    case RULE_WRITE_TREE: return "read and write, the tree";
    default: return "exec";
    }
}

static void print_check(void) {
#if defined(__APPLE__)
    printf("kqvm-confine: macOS, the system's sandbox\n");
    printf("  --files      yes (RLIMIT_NOFILE)\n");
    printf("  --memory     no: macOS limits no process's memory; kqvm's --heap-size bounds its heap\n");
    printf("  --cpu        no: macOS limits no process's processor time\n");
    printf("  --read       yes\n");
    printf("  --temp       yes\n");
    printf("  --channel    yes: the inherited socket only; no other socket, no network\n");
    printf("  --user       yes, started by the administrator\n");
    printf("  always       no child process, no exec but kqvm's, no write outside --temp;\n");
    printf("               the system's values (sysctl) can be read\n");
#elif defined(__linux__)
    long abi = syscall(__NR_landlock_create_ruleset, NULL, 0, 1U);
    printf("kqvm-confine: Linux, Landlock (%s) and seccomp\n",
           abi >= 1 ? "available" : "NOT available here: every launch is refused, KQVM-E401");
    if (abi >= 1) {
        printf("  Landlock     ABI %ld%s\n", abi, abi >= 4 ? "" : " (TCP refused by seccomp alone)");
    }
    printf("  --files      yes (RLIMIT_NOFILE)\n");
    printf("  --memory     yes: memory.max of a control group (v2) made beside this process's own\n");
    printf("  --cpu        yes: cpu.max of that control group\n");
    printf("  --read       yes\n");
    printf("  --temp       yes\n");
    printf("  --channel    yes: the inherited socket only; no new socket, no network\n");
    printf("  --user       yes, started by the administrator\n");
    printf("  always       no child process, no exec but kqvm's, no write outside --temp,\n");
    printf("               no signal, ptrace or memory access to another process\n");
#else
    printf("kqvm-confine: no confinement on this system yet: every launch is refused (KQVM-E401)\n");
#endif
    printf("  opened by kqvm-confine itself:\n");
    for (size_t i = 0; i < g_rule_count; i++) {
        printf("    %-26s %s  (%s)\n", rule_name(g_rules[i].kind), g_rules[i].path, g_rules[i].why);
    }
}

/* ---- The confinement --------------------------------------------------------------------- */

/* Every descriptor above 2 closed but the channel, which the exec keeps. */
static void close_other_descriptors(int channel) {
    struct rlimit rl;
    long top = 4096;
    if (getrlimit(RLIMIT_NOFILE, &rl) == 0 && rl.rlim_cur != RLIM_INFINITY && (long)rl.rlim_cur < top) {
        top = (long)rl.rlim_cur;
    }
    for (int fd = 3; fd < top; fd++) {
        if (fd != channel) {
            (void)close(fd);
        }
    }
    if (channel >= 0) {
        int flags = fcntl(channel, F_GETFD);
        if (flags < 0 || fcntl(channel, F_SETFD, flags & ~FD_CLOEXEC) != 0) {
            refuse(405, "--channel %d: not an open descriptor", channel);
        }
    }
}

static void become_user(const char* account) {
    if (getuid() != 0 && geteuid() != 0) {
        refuse(404, "--user %s needs the administrator's rights", account);
    }
    struct passwd* pw = getpwnam(account);
    if (pw == NULL) {
        refuse(404, "--user %s: no such account", account);
    }
    if (pw->pw_uid == 0) {
        refuse(404, "--user %s: the administrator's account is not a confinement", account);
    }
    if (initgroups(pw->pw_name, (int)pw->pw_gid) != 0 || setgid(pw->pw_gid) != 0 || setuid(pw->pw_uid) != 0) {
        refuse(404, "--user %s: the system refused the account (%s)", account, strerror(errno));
    }
    if (setuid(0) == 0 || geteuid() == 0) {
        refuse(404, "--user %s: the administrator's rights could not be given up", account);
    }
}

/* A file every system has, which the confinement refuses unless a rule names it. */
#if defined(__APPLE__)
#define PROBE_OUTSIDE "/private/etc/hosts"
#else
#define PROBE_OUTSIDE "/etc/hosts"
#endif

static int covered(const char* path) {
    for (size_t i = 0; i < g_rule_count; i++) {
        size_t n = strlen(g_rules[i].path);
        if (strcmp(g_rules[i].path, path) == 0 ||
            (g_rules[i].kind != RULE_READ_ENTRY && g_rules[i].kind != RULE_WAY_ENTRY && g_rules[i].kind != RULE_EXEC &&
             strncmp(g_rules[i].path, path, n) == 0 && path[n] == '/')) {
            return 1;
        }
    }
    return 0;
}

#if defined(__APPLE__)
static void append(char** buf, size_t* len, size_t* cap, const char* text) {
    size_t n = strlen(text);
    if (*len + n + 1 > *cap) {
        size_t c = *cap == 0 ? 4096 : *cap;
        while (*len + n + 1 > c) {
            c *= 2;
        }
        char* grown = (char*)realloc(*buf, c);
        if (grown == NULL) {
            refuse(403, "out of memory building the profile");
        }
        *buf = grown;
        *cap = c;
    }
    memcpy(*buf + *len, text, n + 1);
    *len += n;
}

static char* sandbox_profile(void) {
    char* p = NULL;
    size_t len = 0, cap = 0;
    append(&p, &len, &cap, "(version 1)\n(deny default)\n(allow sysctl-read)\n(allow signal (target self))\n");
    for (size_t i = 0; i < g_rule_count; i++) {
        const char* head = NULL;
        const char* filter = "literal";
        switch (g_rules[i].kind) {
        case RULE_READ_TREE: head = "(allow file-read*"; filter = "subpath"; break;
        case RULE_READ_ENTRY: head = "(allow file-read*"; break;
        case RULE_WAY_ENTRY: head = "(allow file-read-metadata"; break;
        case RULE_WRITE_TREE: head = "(allow file-read* file-write*"; filter = "subpath"; break;
        default: head = "(allow process-exec"; break;
        }
        append(&p, &len, &cap, head);
        append(&p, &len, &cap, " (");
        append(&p, &len, &cap, filter);
        append(&p, &len, &cap, " \"");
        append(&p, &len, &cap, g_rules[i].path);
        append(&p, &len, &cap, "\"))\n");
    }
    return p;
}
#endif

/* ---- The limits asked ---------------------------------------------------------------------- */

/* "512M", "2G", "1048576": bytes; 0 when it is none. */
static unsigned long long parse_size(const char* v) {
    char* end = NULL;
    errno = 0;
    unsigned long long n = strtoull(v, &end, 10);
    if (errno != 0 || end == v || v[0] == '-') {
        return 0;
    }
    unsigned long long unit = 1;
    if (*end == 'K' || *end == 'k') unit = 1ULL << 10;
    else if (*end == 'M' || *end == 'm') unit = 1ULL << 20;
    else if (*end == 'G' || *end == 'g') unit = 1ULL << 30;
    else if (*end == 'T' || *end == 't') unit = 1ULL << 40;
    else if (*end != '\0') return 0;
    if (unit != 1 && end[1] != '\0') {
        return 0;
    }
    return n > ~0ULL / unit ? 0 : n * unit;
}

/* "0.5", "2": the quota of processor time per 100 ms period, in µs; 0 when it is none. */
static unsigned long long parse_cores(const char* v) {
    char* end = NULL;
    errno = 0;
    double c = strtod(v, &end);
    if (errno != 0 || end == v || *end != '\0' || !(c >= 0.01) || c > 4096) {
        return 0;
    }
    return (unsigned long long)(c * 100000.0 + 0.5);
}

/* ---- Linux: a control group, Landlock, seccomp ------------------------------------------- */

#if defined(__linux__)

/* `text` written whole to `path`; 0 on failure, errno set. */
static int write_file(const char* path, const char* text) {
    int fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0) {
        return 0;
    }
    size_t n = strlen(text);
    ssize_t w = write(fd, text, n);
    int saved = errno;
    close(fd);
    errno = saved;
    return w == (ssize_t)n;
}

/* A controller ("memory", "cpu") given to the groups under `parent`: turned on when it is not.
 * 0 when it cannot be: errno set (EBUSY: `parent` holds processes itself, which cgroup v2 forbids
 * to a group that gives controllers to its children). */
static int give_controller(const char* parent, const char* controller) {
    char file[PATH_MAX], line[1024] = "", word[32];
    snprintf(file, sizeof file, "%s/cgroup.subtree_control", parent);
    FILE* f = fopen(file, "r");
    if (f != NULL) {
        if (fgets(line, sizeof line, f) == NULL) {
            line[0] = '\0';
        }
        fclose(f);
    }
    for (char* w = strtok(line, " \n"); w != NULL; w = strtok(NULL, " \n")) {
        if (strcmp(w, controller) == 0) {
            return 1;
        }
    }
    snprintf(word, sizeof word, "+%s", controller);
    return write_file(file, word);
}

/* The limits of --memory and --cpu: a control group (v2) `kqvm-confine-<pid>` made BESIDE this
 * process's own, under their parent, which it enters; the exec keeps it. Beside, not under: a
 * group that holds processes cannot give controllers to its children (cgroup v2), and the caller
 * holds its own. The parent must be the caller's to write -- delegated, its processes in leaves,
 * as a systemd service with Delegate=yes has them. The caller removes the group once kqvm ends. */
static void enter_control_group(unsigned long long memory, unsigned long long cpu_quota) {
    FILE* f = fopen("/proc/self/cgroup", "r");
    char line[PATH_MAX], own[PATH_MAX] = "";
    while (f != NULL && fgets(line, sizeof line, f) != NULL) {
        if (strncmp(line, "0::", 3) == 0) {
            snprintf(own, sizeof own, "%s", line + 3);
            own[strcspn(own, "\n")] = '\0';
        }
    }
    if (f != NULL) {
        fclose(f);
    }
    char* slash = strrchr(own, '/');
    if (own[0] != '/' || slash == NULL || slash == own) {
        refuse(402, "no control group (v2) below the root for this process: --memory and --cpu cannot be applied");
    }
    *slash = '\0';
    char parent[PATH_MAX], group[PATH_MAX], file[PATH_MAX], value[64];
    snprintf(parent, sizeof parent, "/sys/fs/cgroup%s", own);
    snprintf(group, sizeof group, "%s/kqvm-confine-%ld", parent, (long)getpid());
    if ((memory > 0 && !give_controller(parent, "memory")) || (cpu_quota > 0 && !give_controller(parent, "cpu"))) {
        refuse(402, "%s cannot give the %s controller to its groups (%s): start kqvm-confine from a leaf of a "
               "delegated group", parent, memory > 0 ? "memory" : "cpu", strerror(errno));
    }
    if (mkdir(group, 0755) != 0) {
        refuse(402, "the control group %s cannot be made (%s): start kqvm-confine from a leaf of a delegated group",
               group, strerror(errno));
    }
    if (memory > 0) {
        snprintf(file, sizeof file, "%s/memory.max", group);
        snprintf(value, sizeof value, "%llu", memory);
        if (!write_file(file, value)) {
            rmdir(group);
            refuse(402, "--memory: the system refused the limit in %s (%s)", group, strerror(errno));
        }
        snprintf(file, sizeof file, "%s/memory.swap.max", group);
        (void)write_file(file, "0");
    }
    if (cpu_quota > 0) {
        snprintf(file, sizeof file, "%s/cpu.max", group);
        snprintf(value, sizeof value, "%llu 100000", cpu_quota);
        if (!write_file(file, value)) {
            rmdir(group);
            refuse(402, "--cpu: the system refused the limit in %s (%s)", group, strerror(errno));
        }
    }
    snprintf(file, sizeof file, "%s/cgroup.procs", group);
    snprintf(value, sizeof value, "%ld", (long)getpid());
    if (!write_file(file, value)) {
        rmdir(group);
        refuse(402, "this process cannot enter its control group %s (%s)", group, strerror(errno));
    }
}

/* Landlock's structures as the kernel's UAPI gives them (linux/landlock.h), written here: a
 * system's headers may predate them. */
#define LL_CREATE_RULESET_VERSION (1U << 0)
#define LL_RULE_PATH_BENEATH 1
#define LL_FS_EXECUTE (1ULL << 0)
#define LL_FS_WRITE_FILE (1ULL << 1)
#define LL_FS_READ_FILE (1ULL << 2)
#define LL_FS_READ_DIR (1ULL << 3)
#define LL_FS_REMOVE_DIR (1ULL << 4)
#define LL_FS_REMOVE_FILE (1ULL << 5)
#define LL_FS_MAKE_CHAR (1ULL << 6)
#define LL_FS_MAKE_DIR (1ULL << 7)
#define LL_FS_MAKE_REG (1ULL << 8)
#define LL_FS_MAKE_SOCK (1ULL << 9)
#define LL_FS_MAKE_FIFO (1ULL << 10)
#define LL_FS_MAKE_BLOCK (1ULL << 11)
#define LL_FS_MAKE_SYM (1ULL << 12)
#define LL_FS_REFER (1ULL << 13)
#define LL_FS_TRUNCATE (1ULL << 14)
#define LL_FS_IOCTL_DEV (1ULL << 15)
#define LL_NET_BIND_TCP (1ULL << 0)
#define LL_NET_CONNECT_TCP (1ULL << 1)
#define LL_SCOPE_ABSTRACT_UNIX_SOCKET (1ULL << 0)
#define LL_SCOPE_SIGNAL (1ULL << 1)

struct ll_ruleset_attr {
    uint64_t handled_access_fs;
    uint64_t handled_access_net; /* ABI 4 */
    uint64_t scoped;             /* ABI 6 */
};

struct ll_path_beneath_attr {
    uint64_t allowed_access;
    int32_t parent_fd;
} __attribute__((packed));

/* The rights a file can be given; a directory can be given them all. */
#define LL_FILE_RIGHTS (LL_FS_EXECUTE | LL_FS_WRITE_FILE | LL_FS_READ_FILE | LL_FS_TRUNCATE | LL_FS_IOCTL_DEV)

static void landlock_confine(void) {
    long abi = syscall(__NR_landlock_create_ruleset, NULL, 0, LL_CREATE_RULESET_VERSION);
    if (abi < 1) {
        refuse(401, "Landlock is not available (a kernel 5.13 or later, with Landlock enabled): %s", strerror(errno));
    }
    struct ll_ruleset_attr attr;
    memset(&attr, 0, sizeof attr);
    size_t attr_size = sizeof(uint64_t);
    attr.handled_access_fs = (LL_FS_MAKE_SYM << 1) - 1; /* ABI 1: bits 0 to 12 */
    if (abi >= 2) {
        attr.handled_access_fs |= LL_FS_REFER;
    }
    if (abi >= 3) {
        attr.handled_access_fs |= LL_FS_TRUNCATE;
    }
    if (abi >= 4) {
        attr.handled_access_net = LL_NET_BIND_TCP | LL_NET_CONNECT_TCP; /* no rule: none allowed */
        attr_size = 2 * sizeof(uint64_t);
    }
    if (abi >= 5) {
        attr.handled_access_fs |= LL_FS_IOCTL_DEV;
    }
    if (abi >= 6) {
        attr.scoped = LL_SCOPE_ABSTRACT_UNIX_SOCKET | LL_SCOPE_SIGNAL;
        attr_size = sizeof attr;
    }
    int ruleset = (int)syscall(__NR_landlock_create_ruleset, &attr, attr_size, 0);
    if (ruleset < 0) {
        refuse(403, "Landlock refused the rule set (%s)", strerror(errno));
    }
    for (size_t i = 0; i < g_rule_count; i++) {
        uint64_t rights;
        switch (g_rules[i].kind) {
        case RULE_READ_TREE: rights = LL_FS_READ_FILE | LL_FS_READ_DIR; break;
        case RULE_READ_ENTRY: rights = LL_FS_READ_FILE; break;
        case RULE_WRITE_TREE: rights = attr.handled_access_fs & ~LL_FS_EXECUTE; break;
        case RULE_EXEC: rights = LL_FS_EXECUTE | LL_FS_READ_FILE; break;
        default: continue;
        }
        struct ll_path_beneath_attr beneath;
        beneath.parent_fd = open(g_rules[i].path, O_PATH | O_CLOEXEC);
        if (beneath.parent_fd < 0) {
            refuse(403, "%s cannot be named to Landlock (%s)", g_rules[i].path, strerror(errno));
        }
        struct stat st;
        if (fstat(beneath.parent_fd, &st) == 0 && !S_ISDIR(st.st_mode)) {
            rights &= LL_FILE_RIGHTS;
        }
        beneath.allowed_access = rights & attr.handled_access_fs;
        if (beneath.allowed_access != 0 &&
            syscall(__NR_landlock_add_rule, ruleset, LL_RULE_PATH_BENEATH, &beneath, 0) != 0) {
            refuse(403, "Landlock refused the rule for %s (%s)", g_rules[i].path, strerror(errno));
        }
        close(beneath.parent_fd);
    }
    if (syscall(__NR_landlock_restrict_self, ruleset, 0) != 0) {
        refuse(403, "Landlock could not confine this process (%s)", strerror(errno));
    }
    close(ruleset);
}

#if defined(__x86_64__)
#define CONFINE_AUDIT_ARCH AUDIT_ARCH_X86_64
#elif defined(__aarch64__)
#define CONFINE_AUDIT_ARCH AUDIT_ARCH_AARCH64
#endif

/* The system calls refused, by seccomp: a new socket (the network; the --channel one goes on),
 * a child process (fork, vfork, a clone that is not a thread; clone3, whose flags a filter
 * cannot read, answers ENOSYS and the C library falls back on clone), another process reached
 * (ptrace, its memory, a signal to another pid), io_uring (which opens sockets of its own). An
 * exec other than kqvm's is Landlock's: only kqvm's file may be executed. */
static void seccomp_confine(void) {
#if !defined(CONFINE_AUDIT_ARCH)
    refuse(401, "seccomp: this processor is not one kqvm-confine knows");
#else
    const uint32_t self = (uint32_t)getpid();
    const uint32_t eperm = SECCOMP_RET_ERRNO | (EPERM & SECCOMP_RET_DATA);
    const uint32_t enosys = SECCOMP_RET_ERRNO | (ENOSYS & SECCOMP_RET_DATA);
#define LD_NR BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, nr))
#define LD_ARG0 BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, args[0]))
#define DENY(nr, ret) BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, (nr), 0, 1), BPF_STMT(BPF_RET | BPF_K, (ret))
    struct sock_filter filter[] = {
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, arch)),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, CONFINE_AUDIT_ARCH, 1, 0),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS),
        LD_NR,
#if defined(__x86_64__)
        /* the x32 calls, another numbering */
        BPF_JUMP(BPF_JMP | BPF_JGE | BPF_K, 0x40000000, 0, 1),
        BPF_STMT(BPF_RET | BPF_K, eperm),
        DENY(__NR_fork, eperm),
        DENY(__NR_vfork, eperm),
#endif
        DENY(__NR_socket, eperm),
#ifdef __NR_clone3
        DENY(__NR_clone3, enosys),
#endif
        DENY(__NR_ptrace, eperm),
        DENY(__NR_process_vm_readv, eperm),
        DENY(__NR_process_vm_writev, eperm),
        DENY(__NR_tkill, eperm),
#ifdef __NR_io_uring_setup
        DENY(__NR_io_uring_setup, eperm),
#endif
        /* clone: a thread only */
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_clone, 0, 4),
        LD_ARG0,
        BPF_JUMP(BPF_JMP | BPF_JSET | BPF_K, CLONE_THREAD, 0, 1),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
        BPF_STMT(BPF_RET | BPF_K, eperm),
        /* kill and tgkill: this process only */
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_kill, 0, 4),
        LD_ARG0,
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, self, 0, 1),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
        BPF_STMT(BPF_RET | BPF_K, eperm),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_tgkill, 0, 4),
        LD_ARG0,
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, self, 0, 1),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
        BPF_STMT(BPF_RET | BPF_K, eperm),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
    };
#undef LD_NR
#undef LD_ARG0
#undef DENY
    struct sock_fprog prog = {(unsigned short)(sizeof filter / sizeof filter[0]), filter};
    if (prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &prog, 0, 0) != 0) {
        refuse(403, "seccomp refused the filter (%s)", strerror(errno));
    }
#endif
}

#endif

int main(int argc, char** argv) {
    confine_options_t o;
    parse_options(argc, argv, &o);

    /* the paths first: a refusal of an option comes before any refusal of this system */
    char* kqvm_real = NULL;
    if (o.command != NULL) {
        if (strchr(o.command[0], '/') == NULL) {
            refuse(405, "%s: give kqvm's path, not a name looked up on PATH", o.command[0]);
        }
        kqvm_real = realpath(o.command[0], NULL);
        struct stat st;
        if (kqvm_real == NULL || stat(kqvm_real, &st) != 0 || !S_ISREG(st.st_mode) || access(kqvm_real, X_OK) != 0) {
            refuse(405, "%s: not an executable file", o.command[0]);
        }
        if (!path_nameable(kqvm_real)) {
            refuse(405, "%s: a path the confinement cannot name", o.command[0]);
        }
    }
    for (int i = 0; i < o.read_count; i++) {
        add_rule(RULE_READ_TREE, real_directory("--read", o.reads[i]), "--read");
    }
    char* temp_real = NULL;
    if (o.temp != NULL) {
        temp_real = real_directory("--temp", o.temp);
        add_rule(RULE_WRITE_TREE, temp_real, "--temp");
    }
    if (o.channel >= 0) {
        struct stat st;
        if (o.channel <= 2 || fstat(o.channel, &st) != 0 || !S_ISSOCK(st.st_mode)) {
            refuse(405, "--channel %d: not an open socket (above 2)", o.channel);
        }
    }
    confine_defaults(kqvm_real);

    if (o.check) {
        print_check();
        return 0;
    }

    unsigned long long memory = 0, cpu_quota = 0;
    if (o.memory != NULL && (memory = parse_size(o.memory)) == 0) {
        refuse(405, "--memory takes a size (512M, 2G), not `%s`", o.memory);
    }
    if (o.cpu != NULL && (cpu_quota = parse_cores(o.cpu)) == 0) {
        refuse(405, "--cpu takes a number of cores (0.5, 2), not `%s`", o.cpu);
    }

#if !defined(__APPLE__) && !defined(__linux__)
    refuse(401, "no confinement on this system yet: kqvm is not started");
#else
    /* the limits */
#if defined(__APPLE__)
    if (memory > 0) {
        refuse(401, "--memory: macOS limits no process's memory; bound the heap with kqvm's --heap-size");
    }
    if (cpu_quota > 0) {
        refuse(401, "--cpu: macOS limits no process's processor time");
    }
#else
    if (memory > 0 || cpu_quota > 0) {
        enter_control_group(memory, cpu_quota);
    }
#endif
    if (o.files >= 0) {
        struct rlimit rl = {(rlim_t)o.files, (rlim_t)o.files};
        if (setrlimit(RLIMIT_NOFILE, &rl) != 0) {
            refuse(402, "--files %ld: the system refused the limit (%s)", o.files, strerror(errno));
        }
        /* a limit above the system's own is lowered to it without a word: not the one asked */
        struct rlimit got;
        if (getrlimit(RLIMIT_NOFILE, &got) != 0 || got.rlim_cur != (rlim_t)o.files) {
            refuse(402, "--files %ld: the system gives at most %llu", o.files, (unsigned long long)got.rlim_cur);
        }
    }
    close_other_descriptors(o.channel);
    if (o.user != NULL) {
        become_user(o.user);
    }

    /* the confinement */
#if defined(__APPLE__)
    char* profile = sandbox_profile();
    char* err = NULL;
    if (sandbox_init(profile, 0, &err) != 0) {
        refuse(403, "the system refused the confinement: %s", err != NULL ? err : "(no reason given)");
    }
    free(profile);
#else
    if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0) {
        refuse(403, "the process cannot give up gaining rights (%s)", strerror(errno));
    }
    landlock_confine();
    seccomp_confine();
#endif
    /* checked, not trusted: a file outside the confinement must now be refused */
    int probe = covered(PROBE_OUTSIDE) ? -1 : open(PROBE_OUTSIDE, O_RDONLY);
    if (probe >= 0) {
        refuse(403, "the confinement did not take: a file outside it can still be read");
    }
    if (temp_real != NULL) {
        setenv("TMPDIR", temp_real, 1);
    }

    execv(kqvm_real, o.command);
    refuse(403, "%s could not be started under the confinement (%s)", kqvm_real, strerror(errno));
#endif
    return CONFINE_REFUSED;
}
