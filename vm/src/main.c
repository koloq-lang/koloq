/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* main.c -- bin/kqvm: runs an executable on the frame-register VM.
 *
 * `kqvm <file.kqx> [--heap-size N] [--stack-size N] ...`; the exit code is the
 * program's halt code, 1 on a load error or a fault.
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "kqvm/native_mask.h"
#include "kqvm/reflect_boxes.h"
#include "kqvm/kit.h"
#include "kqvm/program.h"
#include "kqvm/vm.h"
#include "kqvm/version.h"
#include "kqvm/pal.h"
#include "kqvm/begun_option.h"
#include "kqvm/determinism.h"
#include "kqvm/native.h"
#include "kqvm/kqvm_config.h"
#include "kqvm/unicode_names.h"
#include "kqvm/actor.h"
#include "kqvm/dynlib.h"
#include "kqvm/frozen.h"
#include "kqvm/log_host.h"
#include "kqvm/resource_host.h"
#include "kqvm/link.h"
#include "kqvm/remote.h"
#include "kqvm/call_context.h"
#include "kqvm/cpu.h"
#include "kqvm/profile.h"
#include "kqvm/names.h"
#include "kqvm/timespan.h"
#if KQVM_ENABLE_DEBUG
#include "kqvm/dap.h"

/* `kqvm-dbg --dap-server` (1): the program is named by the client's `launch`, as
 * kqvm-dbg's; the DAP server takes stdin and stdout (main.c).
 * `kqvm-dbg --dap-listen <address>` (2): the program runs at once, and a client attaches over
 * a local socket when it likes (include/kqvm/dap.h). */
static int g_dap_mode = 0;
static const char* g_dap_listen = NULL;
/* `kqvm-dbg --isolated`: the program is a copy that speaks to no one (native_mask.h). */
static int g_isolated = 0;

/* Under --isolated, each interception told: to the DAP client, else on standard error. */
static void kqvm_isolated_report(uint64_t actor_id, const char* event, const char* what) {
    (void)actor_id;
    char text[700];
    if (strcmp(event, "message") == 0) {
        snprintf(text, sizeof text, "message to %s intercepted", what);
    } else if (strcmp(event, "native") == 0 && strncmp(what, "the native ", 11) == 0) {
        snprintf(text, sizeof text, "native %s refused: the copy is isolated", what + 11);
    } else {
        snprintf(text, sizeof text, "%s %s refused: the copy is isolated", event, what);
    }
    if (g_dap_mode != 0) {
        kqvm_dap_console(text);
    } else {
        fprintf(stderr, "kqvm-dbg: %s\n", text);
    }
}
#endif

/* `kqvm --layouts <program>`: the layouts its RTTI carries, printed instead of running it. */
static int g_print_layouts = 0;
/* `--limit`: the classes of natives the whole program is refused (native_mask.h), 0 for none. */
static uint32_t g_limit_classes = 0;

/* The classes `--limit` names, `system,process`: their bits; -1 for a name it does not know. */
static int64_t kqvm_parse_limit(const char* text) {
    uint32_t classes = 0;
    const char* p = text;
    while (*p != '\0') {
        const char* end = strchr(p, ',');
        size_t n = end != NULL ? (size_t)(end - p) : strlen(p);
        if (n == 7 && strncmp(p, "service", 7) == 0) classes |= KQVM_NATIVE_CLASS_BIT(KQVM_NATIVE_SERVICE);
        else if (n == 6 && strncmp(p, "system", 6) == 0) classes |= KQVM_NATIVE_CLASS_BIT(KQVM_NATIVE_SYSTEM);
        else if (n == 7 && strncmp(p, "process", 7) == 0) classes |= KQVM_NATIVE_CLASS_BIT(KQVM_NATIVE_PROCESS);
        else return -1;
        p += n;
        if (*p == ',') p++;
    }
    return (int64_t)classes;
}

#define KQVM_DEFAULT_HEAP_SIZE (1024u * 1024u)
#define KQVM_DEFAULT_STACK_SIZE (1024u * 1024u)

/* The native modules' process-wide state, as main.c sets it up (kqvm_modules_init
 * there: these two are its copies). */
static void kqvm_modules_init(void) {
    kqvm_native_mask_module_init();
    kqvm_reflect_box_module_init();
#if KQVM_ENABLE_RANDOM
    kqvm_random_module_init();
#endif
#if KQVM_ENABLE_HASH
    kqvm_hash_module_init();
#endif
#if KQVM_ENABLE_IO
    kqvm_io_module_init();
#endif
#if KQVM_ENABLE_FS
    kqvm_fs_module_init();
#endif
#if KQVM_ENABLE_FS_WATCH
    kqvm_fs_watch_module_init();
#endif
#if KQVM_ENABLE_PROCESS
    kqvm_process_module_init();
#endif
#if KQVM_ENABLE_UNICODE
    kqvm_unicode_module_init();
#endif
#if KQVM_ENABLE_TERM
    kqvm_term_module_init();
#endif
#if KQVM_ENABLE_REGEX
    kqvm_regex_module_init();
#endif
#if KQVM_ENABLE_CRYPTO
    kqvm_crypto_module_init();
#endif
#if KQVM_ENABLE_COMPRESS
    kqvm_compress_module_init();
#endif
#if KQVM_ENABLE_NET
    kqvm_net_module_init();
#endif
#if KQVM_ENABLE_NET && KQVM_ENABLE_NET_TLS && KQVM_ENABLE_CRYPTO
    kqvm_tls_module_init();
#endif
#if KQVM_ENABLE_FFI
    kqvm_ffi_module_init();
#endif
}

static void kqvm_modules_destroy(void) {
    /* the links first: their readers and TLS sessions, before the tables they came from (a run
     * that had actors shut them down already, before its registry went) */
    kqvm_link_shutdown();
#if KQVM_ENABLE_UNICODE && KQVM_ENABLE_UNICODE_NAMES
    /* No matching _init: the character-name file is opened on FIRST USE, never
     * at startup, so a program that asks for no name never touches it. This
     * only releases it if one did. */
    kqvm_uni_names_shutdown();
#endif
#if KQVM_ENABLE_FFI
    kqvm_ffi_module_destroy();
#endif
#if KQVM_ENABLE_NET && KQVM_ENABLE_NET_TLS && KQVM_ENABLE_CRYPTO
    kqvm_tls_module_destroy();
#endif
#if KQVM_ENABLE_NET
    kqvm_net_module_destroy();
#endif
#if KQVM_ENABLE_CRYPTO
    kqvm_crypto_module_destroy();
#endif
#if KQVM_ENABLE_COMPRESS
    kqvm_compress_module_destroy();
#endif
#if KQVM_ENABLE_REGEX
    kqvm_regex_module_destroy();
#endif
#if KQVM_ENABLE_TERM
    kqvm_term_module_destroy();
#endif
#if KQVM_ENABLE_UNICODE
    kqvm_unicode_module_destroy();
#endif
#if KQVM_ENABLE_PROCESS
    kqvm_process_module_destroy();
#endif
#if KQVM_ENABLE_FS_WATCH
    kqvm_fs_watch_module_destroy();
#endif
#if KQVM_ENABLE_FS
    kqvm_fs_module_destroy();
#endif
#if KQVM_ENABLE_IO
    kqvm_io_module_destroy();
#endif
#if KQVM_ENABLE_RANDOM
    kqvm_random_module_destroy();
#endif
}

static const char* kqvm_load_error(kqvm_load_status_t st) {
    switch (st) {
        case KQVM_LOAD_ERR_FILE: return "error[KQVM-E001]: cannot read the file";
        case KQVM_LOAD_ERR_BAD_MAGIC: return "error[KQVM-E002]: not a .kqx file";
        case KQVM_LOAD_ERR_BAD_VERSION: return "error[KQVM-E003]: not a file of this format (version 2)";
        case KQVM_LOAD_ERR_BAD_ENDIAN: return "error[KQVM-E004]: not little-endian";
        case KQVM_LOAD_ERR_TRUNCATED: return "error[KQVM-E005]: truncated";
        case KQVM_LOAD_ERR_OUT_OF_MEMORY: return "error[KQVM-E010]: out of memory";
        case KQVM_LOAD_ERR_BAD_RTTI: return "error[KQVM-E006]: malformed RTTI section";
        case KQVM_LOAD_ERR_BAD_TEXT: return "error[KQVM-E007]: malformed TEXT section";
        case KQVM_LOAD_ERR_BAD_METADATA: return "error[KQVM-E008]: malformed header or metadata section";
        case KQVM_LOAD_ERR_BAD_ABI: return "error[KQVM-E009]: ABI mismatch";
        case KQVM_LOAD_ERR_BAD_CODE: return "error[KQVM-E100]: code refused by the load-time verifier";
        default: return "load error";
    }
}

/* The dynamic libraries the executable was linked with (its imports block, lot
 * 7b.2): each loaded through the registry and initialised, then the imports
 * bound. The VM is set up: a library's `__init__` runs as a nested call. */
static int kqvm_bind_libraries(kqvm_cpu_t* cpu, kqvm_program_t* program, const char* path) {
    for (uint32_t i = 0; i < program->dep_count; i++) {
        uint32_t id = 0;
        int st = KQVM_DYNLIB_OK;
        if (!kqvm_cpu_dynlib_open(cpu, program->dep_names[i], &id, &st)) {
            fprintf(stderr, "kqvm: %s: error[KQVM-E216]: the initialisation of the library '%s' failed\n", path, program->dep_names[i]);
            return 0;
        }
        if (st != KQVM_DYNLIB_OK) {
            /* the file, then why (an API that differs: the
             * registry names the declaration) */
            const char* detail = program->dynlibs != NULL ? program->dynlibs->error_detail : "";
            const char* dep = program->dep_names[i];
            size_t dep_len = strlen(dep);
            int has_ext = dep_len > 4 && kqvm_names_is_dynamic_ext(dep + dep_len - 4);
            /* a detail that carries its own code (an API that differs) is the whole refusal;
             * another one follows the status it details, with the status's code */
            if (detail[0] != '\0' && strstr(detail, "error[KQVM-") != NULL) {
                fprintf(stderr, "kqvm: dl_open '%s%s': %s\n", dep, has_ext ? "" : ".kqd", detail);
            } else if (detail[0] != '\0' && st == KQVM_DYNLIB_ERR_API) {
                /* a library without the compatibility section: a type it shares with the program
                 * has another layout than the one loaded */
                fprintf(stderr, "kqvm: dl_open '%s%s': error[KQVM-E217]: %s\n", dep, has_ext ? "" : ".kqd", detail);
            } else if (detail[0] != '\0') {
                fprintf(stderr, "kqvm: dl_open '%s%s': %s: %s\n", dep, has_ext ? "" : ".kqd",
                        kqvm_dynlib_status_name((kqvm_dynlib_status_t)st), detail);
            } else {
                fprintf(stderr, "kqvm: dl_open '%s%s': %s\n", dep, has_ext ? "" : ".kqd",
                        kqvm_dynlib_status_name((kqvm_dynlib_status_t)st));
            }
            return 0;
        }
    }
    char why[512];
    if (!kqvm_program_bind_imports(program, program->dynlibs, why, sizeof why)) {
        fprintf(stderr, "kqvm: %s: %s\n", path, why);
        return 0;
    }
    return 1;
}

/* A size: a plain number of bytes, or a number followed by k/K, m/M, g/G and an optional b/B,
 * as an actor's descriptor writes it too (kqvm_parse_size_text); 0 when malformed. */
static uint64_t kqvm_parse_size(const char* s) {
    return kqvm_parse_size_text(s, strlen(s));
}

/* A size as --heap-size takes it: in G, M or K when it is a whole number of them, else in bytes. */
static void kqvm_format_size(size_t bytes, char* out, size_t cap) {
    static const struct { size_t unit; const char* suffix; } units[] = {
        {(size_t)1024u * 1024u * 1024u, "G"}, {(size_t)1024u * 1024u, "M"}, {1024u, "K"}};
    for (size_t i = 0; i < sizeof units / sizeof units[0]; i++) {
        if (bytes >= units[i].unit && bytes % units[i].unit == 0) {
            snprintf(out, cap, "%llu%s", (unsigned long long)(bytes / units[i].unit), units[i].suffix);
            return;
        }
    }
    snprintf(out, cap, "%llu bytes", (unsigned long long)bytes);
}

/* KOLOQ_VM_HEAP_SIZE / KOLOQ_VM_STACK_SIZE when no flag set the size (main.c): 1 kept or set,
 * 0 malformed (reported: a deployment's typo must not run on the default in silence). */
static int kqvm_size_from_env(const char* name, size_t* size) {
    char* raw = pal_env_get(name);
    if (raw == NULL || raw[0] == '\0') { pal_free(raw); return 1; }
    uint64_t parsed = kqvm_parse_size(raw);
    if (parsed == 0) {
        fprintf(stderr, "kqvm: invalid %s value: %s\n", name, raw);
        pal_free(raw);
        return 0;
    }
    pal_free(raw);
    *size = (size_t)parsed;
    return 1;
}

/* The command line, the console and the runtime already set up: what kqvm runs for a
 * program, and kqvm's own main below. */
/* The usage lines, on `out`: on standard error when no program is given, in `--help`. */
static void kqvm_print_usage(FILE* out) {
    fprintf(out, "usage: kqvm [--heap-size N] [--stack-size N] [--workers N] [-l DIR]... [--dynlib-size N] [--dynlib-allow LIST] [--frozen-size N] [--frozen-remote-share P] [--remote-timeout DURATION] [--limit CLASSES] [--type-table N|max] [--deterministic [--seed N] [--faults SPEC] [--schedule-log FILE]] [--host [--node NAME]] [--] <file.kqx> [args...]\n"
                 "       kqvm --layouts <file.kqx>    its classes', structs' and enums' layouts, not run\n"
                 "       kqvm --descriptor-keys | --check-descriptor <file>... | --check-runtime-config <file>...\n"
                 "       kqvm --abi | --accepts-abi <identity> | --version | --help\n");
}

/* `kqvm --help`: the usage, then each option. */
static void kqvm_print_help(void) {
    kqvm_print_usage(stdout);
    printf("\nRun a Koloq program (.kqx). The VM's options come before the program; everything after it is\n"
           "the program's (os.args()). A size is a number of bytes, or a number followed by k, m or g.\n\n"
           "options:\n"
           "  --heap-size SIZE          the heap of each actor (KOLOQ_VM_HEAP_SIZE; else the program's, else 1M)\n"
           "  --stack-size SIZE         the call stack of each actor (KOLOQ_VM_STACK_SIZE; else 1M)\n"
           "  --workers N               the threads that run actors (default: one per core)\n"
           "  -l, --lib-dir DIR         where .kqd libraries are searched (repeatable; KOLOQ_LIB_DIR, else ./lib)\n"
           "  --dynlib-size SIZE        the region of the dynamic libraries' globals (default 1M; 0 allows none)\n"
           "  --dynlib-allow LIST       the dynamic libraries the program may load, comma-separated\n"
           "  --frozen-size SIZE        the frozen region (default 64M; 0 allows none)\n"
           "  --frozen-remote-share P   its share, in percent, for values frozen for other nodes' messages (25)\n"
           "  --remote-timeout DURATION how long an await of another node's actor waits when nothing else\n"
           "                            bounds it (30s, 500ms, 2m; at least 1ms; [runtime].remote_timeout; default 30s)\n"
           "  --limit CLASSES           a limited program: refuse the natives of system, process, service\n"
           "  --type-table N|max        the entries of the program's type table (default max)\n"
           "  --deterministic           one worker per pool, what the run draws drawn from a seed\n"
           "  --seed N                  the seed of the deterministic mode\n"
           "  --faults SPEC             faults the deterministic mode injects (drop, full, reorder, delay, kill)\n"
           "  --schedule-log FILE       the deterministic mode's decisions, one a line\n"
           "  --host                    run in a host: an actor nobody supervises stops alone, the program goes on\n"
           "  --node NAME               with --host: the node's identity for net.link\n"
           "  --layouts                 print the program's layouts, without running it\n"
           "  --descriptor-keys         print the keys the VM reads in an actor descriptor and in runtime.toml\n"
           "  --check-descriptor FILE.. read each actor descriptor as a spawn does: ok, or the VM's message\n"
           "  --check-runtime-config FILE..  read each file as KOLOQ_RUNTIME_CONFIG: ok, or the VM's message\n"
           "  --abi                     print the ABI identity a binary must carry to run on this VM\n"
           "  --accepts-abi IDENTITY    exit 0 when a binary of that identity runs on this VM, 1 otherwise\n"
           "  --version                 print the version\n"
           "  -h, --help                print this help\n");
}

static int kqvm_run(int argc, char** argv) {
    const char* path = NULL;
    size_t heap_size = KQVM_DEFAULT_HEAP_SIZE;
    size_t stack_size = KQVM_DEFAULT_STACK_SIZE;
    /* `-l DIR` / `--lib-dir DIR`, repeatable: where `.kqd` libraries are
     * looked for, as main.c (koloq-sweep passes it). */
    enum { KQVM_MAX_LIB_DIRS = 256 };
    const char* lib_dirs[KQVM_MAX_LIB_DIRS];
    size_t lib_dir_count = 0;
    size_t worker_count = 0;                  /* --workers, else the runtime config, else one per core */
    int deterministic = 0;                    /* --deterministic: one worker, what is drawn drawn from a seed */
    int host = 0;                             /* --host: an actor's fatal error stops that actor alone */
    int seed_given = 0;                       /* --seed N: that seed, else one drawn and printed */
    uint64_t seed = 0;
    const char* faults = NULL;                /* --faults SPEC: the faults the deterministic mode injects */
    const char* schedule_log = NULL;          /* --schedule-log FILE: the deterministic mode's decisions */
    int heap_from_flag = 0, stack_from_flag = 0;
    int program_at = 0;                        /* the program's index in argv; what follows is its arguments */
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--") == 0 && path == NULL) {
            /* the end of the VM's options: the program is whatever follows (as main.c) */
            if (i + 1 < argc) { path = argv[i + 1]; program_at = i + 1; }
            break;
        }
#if KQVM_ENABLE_DEBUG
        if (strcmp(argv[i], "--dap-server") == 0) {
            g_dap_mode = 1;
            continue;
        }
        if (strcmp(argv[i], "--isolated") == 0) {
            g_isolated = 1;
            continue;
        }
        if (strcmp(argv[i], "--dap-listen") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "kqvm-dbg: --dap-listen needs an address (a Unix socket's path, or 127.0.0.1:<port>)\n");
                return 1;
            }
            g_dap_mode = 2;
            g_dap_listen = argv[++i];
            continue;
        }
#endif
        if (strcmp(argv[i], "--version") == 0) {
            printf("kqvm %s\n", KQVM_VERSION);
            return 0;
        }
        if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            kqvm_print_help();
            return 0;
        }
        if (strcmp(argv[i], "--abi") == 0) {
            /* the ABI identity a binary must carry (build/build.sh reads it) */
            printf("%s\n", kqvm_abi_identity());
            return 0;
        }
        if (strcmp(argv[i], "--descriptor-keys") == 0) {
            kqvm_runtime_print_keys(stdout);
            return 0;
        }
        if (strcmp(argv[i], "--check-descriptor") == 0 || strcmp(argv[i], "--check-runtime-config") == 0) {
            /* each file read as the VM reads it, one line each; 1 when any is refused */
            int descriptor = strcmp(argv[i], "--check-descriptor") == 0;
            int refused = 0;
            for (int f = i + 1; f < argc; f++) {
                char* msg = descriptor ? kqvm_runtime_check_descriptor(argv[f]) : kqvm_runtime_check_config(argv[f]);
                if (msg == NULL) {
                    printf("ok\n");
                } else {
                    printf("%s\n", msg);
                    pal_free(msg);
                    refused = 1;
                }
            }
            return refused;
        }
        if (strcmp(argv[i], "--layouts") == 0) {
            /* the program is loaded, its layouts printed, nothing run */
            g_print_layouts = 1;
            continue;
        }
        if (strcmp(argv[i], "--accepts-abi") == 0 && i + 1 < argc) {
            /* 0 when a binary of that identity runs on this VM (build/build.sh asks) */
            return kqvm_abi_accepts(kqvm_abi_identity(), argv[i + 1]) ? 0 : 1;
        }
        if ((strcmp(argv[i], "--heap-size") == 0 || strcmp(argv[i], "--stack-size") == 0) && i + 1 < argc) {
            uint64_t v = kqvm_parse_size(argv[i + 1]);
            if (v == 0) {
                fprintf(stderr, "kqvm: invalid %s value\n", argv[i]);
                return 1;
            }
            if (argv[i][2] == 'h') { heap_size = (size_t)v; heap_from_flag = 1; } else { stack_size = (size_t)v; stack_from_flag = 1; }
            i++;
            continue;
        }
        if (strcmp(argv[i], "--deterministic") == 0) {
            deterministic = 1;
            continue;
        }
        if (strcmp(argv[i], "--host") == 0) {
            host = 1;
            continue;
        }
        if (strcmp(argv[i], "--node") == 0 && i + 1 < argc) {
            /* the node's identity, which its links' handshakes give (net.link) */
            if (argv[i + 1][0] == '\0' || strlen(argv[i + 1]) > KQVM_LINK_NODE_MAX || strchr(argv[i + 1], 0x1F) != NULL) {
                fprintf(stderr, "kqvm: invalid --node value\n");
                return 1;
            }
            kqvm_link_set_node(argv[i + 1]);
            i++;
            continue;
        }
        if (strcmp(argv[i], "--seed") == 0 && i + 1 < argc) {
            char* end;
            const char* text = argv[i + 1];
            unsigned long long parsed = strtoull(text, &end, 10);
            if (end == text || *end != '\0' || text[0] == '-') {
                fprintf(stderr, "kqvm: invalid --seed value\n");
                return 1;
            }
            seed = (uint64_t)parsed;
            seed_given = 1;
            i++;
            continue;
        }
        if (strcmp(argv[i], "--schedule-log") == 0 && i + 1 < argc) {
            schedule_log = argv[i + 1];
            i++;
            continue;
        }
        if (strcmp(argv[i], "--faults") == 0 && i + 1 < argc) {
            faults = argv[i + 1];
            i++;
            continue;
        }
        if (strcmp(argv[i], "--workers") == 0 && i + 1 < argc) {
            char* end;
            long parsed = strtol(argv[i + 1], &end, 10);
            if (end == argv[i + 1] || *end != '\0' || parsed < 1) {
                fprintf(stderr, "kqvm: invalid --workers value\n");
                return 1;
            }
            worker_count = (size_t)parsed;
            i++;
            continue;
        }
        if ((strcmp(argv[i], "-l") == 0 || strcmp(argv[i], "--lib-dir") == 0) && i + 1 < argc) {
            if (lib_dir_count == KQVM_MAX_LIB_DIRS) {
                fprintf(stderr, "kqvm: too many -l/--lib-dir options (at most 256)\n");
                return 2;
            }
            lib_dirs[lib_dir_count++] = argv[i + 1];
            i++;
            continue;
        }
        if (strcmp(argv[i], "--dynlib-size") == 0 && i + 1 < argc) {
            /* as main.c: 0 is a legal size (no library can be loaded) */
            uint64_t v = kqvm_parse_size(argv[i + 1]);
            if (v == 0 && strcmp(argv[i + 1], "0") != 0) {
                fprintf(stderr, "kqvm: invalid --dynlib-size value\n");
                return 1;
            }
            kqvm_dynlib_set_region_size((size_t)v);
            i++;
            continue;
        }
        if (strcmp(argv[i], "--limit") == 0 && i + 1 < argc) {
            /* the natives the whole program is refused, by class: system, process, service */
            int64_t classes = kqvm_parse_limit(argv[i + 1]);
            if (classes <= 0) {
                fprintf(stderr, "kqvm: invalid --limit value (a list of system, process, service)\n");
                return 1;
            }
            g_limit_classes = (uint32_t)classes;
            i++;
            continue;
        }
        if (strcmp(argv[i], "--frozen-size") == 0 && i + 1 < argc) {
            /* the frozen region's reserved size; 0 is legal: nothing can be frozen */
            uint64_t v = kqvm_parse_size(argv[i + 1]);
            if (v == 0 && strcmp(argv[i + 1], "0") != 0) {
                fprintf(stderr, "kqvm: invalid --frozen-size value\n");
                return 1;
            }
            kqvm_frozen_set_region_size((size_t)v);
            i++;
            continue;
        }
        if (strcmp(argv[i], "--frozen-remote-share") == 0 && i + 1 < argc) {
            /* the share of the region, in percent, the values frozen for messages from other nodes may
             * hold while they live */
            char* end = NULL;
            unsigned long p = strtoul(argv[i + 1], &end, 10);
            if (end == argv[i + 1] || *end != '\0' || p > 100u) {
                fprintf(stderr, "kqvm: invalid --frozen-remote-share value (a percentage, 0 to 100)\n");
                return 1;
            }
            kqvm_frozen_set_remote_share((unsigned)p);
            i++;
            continue;
        }
        if (strcmp(argv[i], "--remote-timeout") == 0 && i + 1 < argc) {
            /* never without a limit (Actor Mesh 2.4 r. 1): 0 and what is no duration are refused */
            int64_t ns = 0;
            if (!kqvm_timespan_parse_ns(argv[i + 1], strlen(argv[i + 1]), &ns) || ns < 1000000LL ||
                ns / 1000000LL > 0x7FFFFFFFLL) {
                fprintf(stderr, "kqvm: invalid --remote-timeout value (a duration from 1ms, e.g. 30s)\n");
                return 1;
            }
            kqvm_runtime_config_set_remote_timeout_ms((uint32_t)(ns / 1000000LL));
            i++;
            continue;
        }
        if (strcmp(argv[i], "--type-table") == 0 && i + 1 < argc) {
            /* `max`, or a count of entries: the program's type table, shared with its libraries */
            uint64_t v = strcmp(argv[i + 1], "max") == 0 ? KQVM_DYNLIB_MAX_TYPE_TABLE : kqvm_parse_size(argv[i + 1]);
            if (v == 0 || v > KQVM_DYNLIB_MAX_TYPE_TABLE) {
                fprintf(stderr, "kqvm: invalid --type-table value (an entry count, at most %u, or max)\n", KQVM_DYNLIB_MAX_TYPE_TABLE);
                return 1;
            }
            kqvm_dynlib_set_type_table((size_t)v);
            i++;
            continue;
        }
        if (strcmp(argv[i], "--dynlib-allow") == 0 && i + 1 < argc) {
            kqvm_dynlib_set_allowlist(argv[i + 1]);
            i++;
            continue;
        }
        if (path == NULL && argv[i][0] == '-' && argv[i][1] != '\0') {
            /* as main.c: a typo is not a program path ("failed to load '--hepa-size'") */
            static const char* const long_options[] = {
                "--abi", "--accepts-abi", "--check-descriptor", "--check-runtime-config", "--descriptor-keys",
                "--deterministic", "--dynlib-allow", "--dynlib-size", "--faults", "--frozen-remote-share",
                "--frozen-size", "--heap-size", "--help", "--host", "--layouts", "--lib-dir", "--limit", "--node",
                "--remote-timeout", "--schedule-log", "--seed", "--stack-size", "--type-table", "--version", "--workers",
#if KQVM_ENABLE_DEBUG
                "--dap-listen", "--dap-server", "--isolated",
#endif
                NULL};
            char begun[512];
            if (kqvm_begun_option(begun, sizeof begun, argv[i], long_options) > 0) {
                fprintf(stderr, "kqvm: unknown option %s: %s\n", argv[i], begun);
                return 1;
            }
            fprintf(stderr, "kqvm: unknown option %s\n  (a program path starting with a dash must follow a literal --)\n", argv[i]);
            return 1;
        }
        if (path == NULL) {
            path = argv[i];
            program_at = i;
            break;                             /* what follows the program is its arguments */
        }
    }
#if KQVM_ENABLE_DEBUG
    const char* const* dap_args = NULL;
    int dap_arg_count = 0;
    if (g_dap_mode == 2) {
        char error[1200];
        if (path == NULL) {
            g_dap_mode = 0;
            fprintf(stderr, "kqvm-dbg: --dap-listen needs a program\n");
            return 1;
        }
        if (!kqvm_dap_listen_open(g_dap_listen, error, sizeof(error))) {
            g_dap_mode = 0;
            fprintf(stderr, "kqvm-dbg: %s\n", error);
            return 1;
        }
    }
    if (g_dap_mode == 1) {
        if (!kqvm_dap_start()) {
            fprintf(stderr, "kqvm-dbg: cannot start the DAP server\n");
            return 1;
        }
        path = kqvm_dap_wait_launch(path, &dap_args, &dap_arg_count);
        if (path == NULL) {
            g_dap_mode = 0;                    /* the client left before launching anything: nobody to tell */
            return 0;
        }
    }
#endif
    if (seed_given && !deterministic) {
        fprintf(stderr, "kqvm: --seed needs --deterministic\n");
        return 1;
    }
    if (faults != NULL && !deterministic) {
        fprintf(stderr, "kqvm: --faults needs --deterministic\n");
        return 1;
    }
    if (schedule_log != NULL && !deterministic) {
        fprintf(stderr, "kqvm: --schedule-log needs --deterministic\n");
        return 1;
    }
    if (deterministic && worker_count > 1) {
        fprintf(stderr, "kqvm: --deterministic runs one worker: --workers %zu refused\n", worker_count);
        return 1;
    }
    /* The deterministic mode's options read before the program is loaded: a refusal has nothing
     * to give back. */
    if (faults != NULL) {
        char why[160];
        if (!kqvm_det_faults_configure(faults, why, sizeof why)) {
            fprintf(stderr, "kqvm: --faults: %s\n", why);
            return 1;
        }
    }
    if (schedule_log != NULL && !kqvm_det_log_open(schedule_log)) {
        fprintf(stderr, "kqvm: --schedule-log: cannot write %s\n", schedule_log);
        return 1;
    }
    if (path == NULL) {
        kqvm_print_usage(stderr);
        return 2;
    }
    /* os.args(): the program's path, then its arguments (one leading `--` after the
     * program dropped, as main.c does for the pre-2026-09-25 form `kqvm app.kqx -- a b`) */
#if KQVM_ENABLE_DEBUG
    if (g_dap_mode == 1) {
        kqvm_os_set_program_args(path, dap_args, dap_arg_count);
    } else
#endif
    {
        int first = program_at + 1;
        if (first < argc && strcmp(argv[first], "--") == 0) first++;
        kqvm_os_set_program_args(path, first < argc ? (const char* const*)&argv[first] : NULL, first < argc ? argc - first : 0);
    }
    if ((!heap_from_flag && !kqvm_size_from_env("KOLOQ_VM_HEAP_SIZE", &heap_size)) ||
        (!stack_from_flag && !kqvm_size_from_env("KOLOQ_VM_STACK_SIZE", &stack_size))) {
        return 1;
    }
    if (!kqvm_dynlib_configure(lib_dirs, lib_dir_count) || !kqvm_dynlib_add_program_dir(path)) {
        fprintf(stderr, "kqvm: error[KQVM-E010]: out of memory\n");
        return 1;
    }

    kqvm_modules_init();
    kqvm_program_t program;
#if KQVM_ENABLE_PROFILE
    kqvm_profile_set_program(path);
#endif
    kqvm_actor_set_program_path(path);              /* its runtime/ holds the `.actor` descriptors (actor.c) */
    /* the heap given -- by --heap-size or KOLOQ_VM_HEAP_SIZE -- is the heap, smaller than the one the
     * program declares too; without one, the declared heap, else the VM's default (0: not given) */
    int heap_given = heap_from_flag || getenv("KOLOQ_VM_HEAP_SIZE") != NULL;
    kqvm_load_status_t st = kqvm_load_kqx_file(&program, path, heap_given ? heap_size : 0, stack_size);
    if (st == KQVM_LOAD_ERR_BAD_ABI) {
        fprintf(stderr, "kqvm: %s: error[KQVM-E009]: ABI mismatch: the file was built for %s, this VM is %s\n",
                path, program.abi, kqvm_abi_identity());
        kqvm_modules_destroy();
        return 1;
    }
    if (st != KQVM_LOAD_OK) {
#if KQVM_ENABLE_DEBUG
        if (g_dap_mode) {
            char msg[512];
            snprintf(msg, sizeof msg, "kqvm: %s: %s", path, kqvm_load_error(st));
            kqvm_dap_launch_result(0, msg);     /* the client's `launch` fails with the reason (main.c) */
        }
#endif
        if (st == KQVM_LOAD_ERR_OUT_OF_MEMORY && program.refused_heap > 0) {
            /* the machine would not reserve the heap: a smaller one is the way out, not a larger one */
            char size[32];
            kqvm_format_size(program.refused_heap, size, sizeof size);
            fprintf(stderr, "kqvm: %s: %s: this machine cannot reserve a heap of %s: give a smaller one "
                            "(--heap-size or KOLOQ_VM_HEAP_SIZE; a command of the kit: KOLOQ_<COMMAND>_HEAP_SIZE)\n", path, kqvm_load_error(st), size);
        } else {
            fprintf(stderr, "kqvm: %s: %s\n", path, kqvm_load_error(st));
        }
        kqvm_modules_destroy();
        return 1;
    }
    if (g_print_layouts) {
        kqvm_rtti_print_layouts(&program.rtti, stdout);
        kqvm_program_destroy(&program);
        kqvm_modules_destroy();
        return 0;
    }

    /* the actors' shared view of the globals and their registry, as main.c sets
     * them up (no scheduler yet: the root drains the mailboxes in place) */
    kqvm_globals_t root_globals;
    memset(&root_globals, 0, sizeof root_globals);
    root_globals.buf = program.mem.buf;
    root_globals.data_base = program.mem.data_base;
    root_globals.data_size = program.mem.data_size;
    root_globals.pool_base = program.mem.pool_base;
    root_globals.pool_size = program.mem.pool_size;
    root_globals.bss_base = program.mem.bss_base;
    root_globals.bss_size = program.mem.bss_size;
    root_globals.total_size = program.mem.heap_base;
    /* the frozen region (frozen.h): reserved by the loader below heap_base, its blocks shared */
    kqvm_frozen_region_t frozen_region;
    if (!kqvm_frozen_region_init(&frozen_region, program.mem.buf, program.mem.frozen_base, program.mem.frozen_size)) {
        fprintf(stderr, "kqvm: cannot set up the frozen region\n");
        kqvm_program_destroy(&program);
        kqvm_modules_destroy();
        return 1;
    }
    root_globals.frozen = &frozen_region;
    kqvm_frozen_set_process_region(&frozen_region);
    kqvm_frozen_cpu_join(&frozen_region, &program.mem, KQVM_ACTOR_ROOT_ID);
    if (frozen_region.size > 0) {
        /* a write into a sealed block names the region instead of dying of a bare SIGSEGV */
        (void)pal_mem_guard_region(frozen_region.buf + frozen_region.base, (size_t)frozen_region.size,
                                   "a write into the frozen region: a frozen value is read-only");
    }
    kqvm_actor_registry_t actor_registry;
    kqvm_actor_registry_init(&actor_registry);
    actor_registry.fatal_stops_actor = host;
    (void)kqvm_frozen_helper_start(&frozen_region, &actor_registry);   /* without it, a cycle waits longer */
    {
        /* KQVM_LOG_HOST=stderr: the VM's own host of `log`'s entries, which prints each one as the
         * host of an embedder would take it */
        const char* log_host = getenv("KQVM_LOG_HOST");
        if (log_host != NULL && strcmp(log_host, "stderr") == 0) {
            (void)kqvm_log_host_attach_stderr();
        }
        /* KQVM_RESOURCE_HOST=<dir>: the VM's own host of the package resources, which serves
         * <dir>/<package>/<rel> as the host of an embedder would serve a package's files */
        const char* resource_host = getenv("KQVM_RESOURCE_HOST");
        if (resource_host != NULL && resource_host[0] != '\0') {
            (void)kqvm_resource_host_attach_directory(resource_host);
        }
    }
    kqvm_signal_manager_init(&actor_registry);     /* the `os.signal` module's deliveries, as main.c */
    if (!pal_stdio_is_stream(stdout) && !pal_term_is_atty(1)) {
        kqvm_signal_manager_flush_on_kill();        /* stdout into a file: a kill by a signal still flushes it */
    }
#if KQVM_ENABLE_PROFILE
    kqvm_profile_watch_end();                      /* nvmprof: a SIGTERM writes the profile first */
#endif
    {
        /* KQVM_STDOUT_LINES=1: each line written at once, into a file too -- the log of a service
         * (kqapp install --service under launchd), read while it runs and kept when it is killed */
        const char* lines = getenv("KQVM_STDOUT_LINES");
        if (pal_stdio_is_stream(stdout) || (lines != NULL && strcmp(lines, "1") == 0)) {
            pal_stdio_line_buffered(stdout);       /* a server's "listening" reaches its pipe (16 cases waited on it) */
        }
    }
    /* The concurrent scheduler, as main.c starts it: the actors run
     * their messages on worker threads ([runtime.pools.actors].threads, else one per
     * core) and the root blocks on its waits; a named pool counts on it as the
     * default one (an actor spawned without a pool has no other). */
    /* runtime.toml (actor.c): a file the VM cannot use stops it here, naming the file and the line (as main.c) */
    {
#if KQVM_ENABLE_DEBUG
        if (g_dap_mode) {
            kqvm_runtime_config_disable_call_timeouts();   /* a breakpoint in the callee would fail its caller (main.c) */
        }
#endif
        char* runtime_error = NULL;
        if (!kqvm_runtime_config_load(&runtime_error)) {
            fprintf(stderr, "kqvm: error[KQVM-E306]: %s\n", runtime_error != NULL ? runtime_error : "runtime.toml");   /* the VM's name: the cases expect it */
            pal_free(runtime_error);
            kqvm_signal_manager_destroy();
            kqvm_frozen_helper_stop(&frozen_region);
    kqvm_actor_registry_destroy(&actor_registry);
            if (root_globals.mutex != NULL) pal_mutex_destroy(root_globals.mutex);
            kqvm_frozen_region_destroy(&frozen_region);
            kqvm_program_destroy(&program);
            kqvm_modules_destroy();
            return 1;
        }
    }
    kqvm_link_set_heartbeat(kqvm_runtime_config_heartbeat_ms(), kqvm_runtime_config_retired_after_ms());
    if (deterministic) {
        /* before any thread: the streams are fixed for the whole run */
        if (!seed_given) {
            seed = kqvm_det_draw_seed();
            fprintf(stderr, "kqvm: deterministic seed %llu\n", (unsigned long long)seed);
        }
        kqvm_det_configure(seed);
        fprintf(stderr, "kqvm: deterministic mode: cryptographic randomness is NOT secure (it comes from the seed)\n");
#if KQVM_ENABLE_CRYPTO
        if (!kqvm_crypto_deterministic_install()) {
            fprintf(stderr, "kqvm: deterministic mode: OpenSSL's generator could not be drawn from the seed\n");
            kqvm_signal_manager_destroy();
            kqvm_frozen_helper_stop(&frozen_region);
            kqvm_actor_registry_destroy(&actor_registry);
            if (root_globals.mutex != NULL) pal_mutex_destroy(root_globals.mutex);
            kqvm_frozen_region_destroy(&frozen_region);
            kqvm_program_destroy(&program);
            kqvm_modules_destroy();
            return 1;
        }
#endif
        if (schedule_log != NULL) {
            kqvm_det_log("seed %llu", (unsigned long long)seed);   /* opened with the options */
        }
        worker_count = 1;
    }
    if (worker_count == 0) worker_count = kqvm_runtime_config_pool_threads("actors", 6);
    if (worker_count == 0) worker_count = pal_hardware_concurrency();
    kqvm_scheduler_t sched;
    errno = 0;
    if (!kqvm_scheduler_init(&sched, &actor_registry) || !kqvm_scheduler_start(&sched, worker_count)) {
        int start_errno = errno;
        const char* reason = start_errno == EAGAIN ? "EAGAIN" : start_errno == ENOMEM ? "ENOMEM" : NULL;
        if (reason != NULL) {
            fprintf(stderr,
                    "kqvm: error[KQVM-E307]: failed to start the actor scheduler: the system refused a thread "
                    "(%s, with %zu workers): give a smaller heap or fewer threads "
                    "(--heap-size or KOLOQ_VM_HEAP_SIZE; --workers N)\n",
                    reason, worker_count);
        } else {
            fprintf(stderr, "kqvm: error[KQVM-E307]: failed to start the actor scheduler\n");
        }
        kqvm_signal_manager_destroy();
        kqvm_frozen_helper_stop(&frozen_region);
    kqvm_actor_registry_destroy(&actor_registry);
        if (root_globals.mutex != NULL) pal_mutex_destroy(root_globals.mutex);
        kqvm_frozen_region_destroy(&frozen_region);
        kqvm_program_destroy(&program);
        kqvm_modules_destroy();
        return 1;
    }
    actor_registry.scheduler = &sched;
    kqvm_actor_registry_publish_default_pool(&actor_registry, "actors", 6);
    /* the actors' timers (as main.c wires them): a firing posts onTimer to the actor's
     * mailbox; without it the timer instructions fault */
    kqvm_timer_manager_t timers;
    int timers_up = kqvm_timer_manager_init(&timers, &actor_registry);
    if (timers_up && !kqvm_timer_manager_start(&timers)) {
        kqvm_timer_manager_destroy(&timers);        /* a failed init cleaned up by itself */
        timers_up = 0;
    }
    if (!timers_up) {
        fprintf(stderr, "kqvm: error[KQVM-E307]: failed to start the actor timer manager\n");
        kqvm_frozen_helper_stop(&frozen_region);    /* its requests post to the actors: before their scheduler goes */
        kqvm_signal_manager_stop();                    /* its thread posts a signal to its actor: ended before the scheduler goes */
        kqvm_scheduler_shutdown(&sched);
        kqvm_scheduler_destroy(&sched);
        kqvm_signal_manager_destroy();
    kqvm_actor_registry_destroy(&actor_registry);
        if (root_globals.mutex != NULL) pal_mutex_destroy(root_globals.mutex);
        kqvm_frozen_region_destroy(&frozen_region);
        kqvm_program_destroy(&program);
        kqvm_modules_destroy();
        return 1;
    }
    actor_registry.timers = &timers;              /* what the timer instructions look up */
    /* deferred and backoff restarts of supervised actors (vm/dev 16.6), as main.c */
    kqvm_restart_scheduler_t restarts;
    int restarts_up = kqvm_restart_scheduler_init(&restarts, &actor_registry);
    if (restarts_up && !kqvm_restart_scheduler_start(&restarts)) {
        kqvm_restart_scheduler_destroy(&restarts);
        restarts_up = 0;
    }
    if (!restarts_up) {
        fprintf(stderr, "kqvm: error[KQVM-E307]: failed to start the actor restart scheduler\n");
        kqvm_timer_manager_shutdown(&timers);
        kqvm_frozen_helper_stop(&frozen_region);    /* its requests post to the actors: before their scheduler goes */
        kqvm_signal_manager_stop();                    /* its thread posts a signal to its actor: ended before the scheduler goes */
        kqvm_scheduler_shutdown(&sched);
        kqvm_scheduler_destroy(&sched);
        kqvm_signal_manager_destroy();
    kqvm_actor_registry_destroy(&actor_registry);
        kqvm_timer_manager_destroy(&timers);
        if (root_globals.mutex != NULL) pal_mutex_destroy(root_globals.mutex);
        kqvm_frozen_region_destroy(&frozen_region);
        kqvm_program_destroy(&program);
        kqvm_modules_destroy();
        return 1;
    }
    actor_registry.restarts = &restarts;
    kqvm_cpu_t cpu;
    kqvm_cpu_init(&cpu, &program.mem, &program.rtti);
    if (g_limit_classes != 0) {
        /* a limited program: its root and every actor it creates have the mask */
        cpu.native_mask = kqvm_native_mask_new(NULL, g_limit_classes, NULL, 0, NULL, 0);
        if (cpu.native_mask == NULL) {
            fprintf(stderr, "kqvm: out of memory for --limit\n");
            return 1;
        }
    }
#if KQVM_ENABLE_DEBUG
    if (g_isolated) {
        /* a copy: its root and every actor it creates have the isolated mask, with --limit's */
        const kqvm_native_mask_t* isolated = kqvm_native_mask_isolated();
        if (isolated != NULL && cpu.native_mask != NULL) isolated = kqvm_native_mask_union(cpu.native_mask, isolated);
        if (isolated == NULL) {
            fprintf(stderr, "kqvm: out of memory for --isolated\n");
            return 1;
        }
        cpu.native_mask = isolated;
        kqvm_isolated = 1;
        kqvm_set_audit_hook(kqvm_isolated_report);
    }
#endif
    /* the root collects while it waits for a reply, when a release cycle of the frozen region waits for it */
    actor_registry.wait_collect_wanted = kqvm_frozen_wait_collect_wanted;
    actor_registry.wait_collect = kqvm_frozen_wait_collect;
    actor_registry.wait_collect_arg = &cpu;
    cpu.dynlibs = program.dynlibs;             /* the `.kqd` region's registry (NULL without one) */
    cpu.debug = &program.debug;                /* the trace printer and the debugger resolve lines by word */
    cpu.actor_registry = &actor_registry;
    cpu.globals = &root_globals;
    program.mem.globals = &root_globals;
    root_globals.root_cpu = &cpu;
    kqvm_vm_t vm;
    int exit_code = 1;
    if (!kqvm_vm_init(&vm, &cpu, &program.prog)) {
        fprintf(stderr, "kqvm: %s: error[KQVM-E308]: the stack is too small for a frame\n", path);
    } else if (!kqvm_bind_libraries(&cpu, &program, path)) {
        kqvm_vm_free(&vm);                     /* a dependency missing, or its `__init__` faulted: said already */
    } else {
#if KQVM_ENABLE_DEBUG
        if (g_dap_mode == 1) {
            /* loaded and ready: answer `launch` (then `initialized`), let the client set its
             * breakpoints, and start on `configurationDone` (main.c) */
            kqvm_dap_attach(&cpu, &program.debug);
            kqvm_dap_launch_result(1, NULL);
            kqvm_dap_wait_configuration_done();
        }
        if (g_dap_mode == 2) {
            /* loaded: a client may attach from now on, the program does not wait for one */
            kqvm_dap_attach(&cpu, &program.debug);
            if (!kqvm_dap_listen_serve(path)) {
                fprintf(stderr, "kqvm-dbg: cannot start the DAP server\n");
            }
        }
#endif
        kqvm_status_t status = kqvm_vm_run(&vm, 0);
        KQVM_PROFILE_YIELD(1);
        if (status == KQVM_STATUS_HALTED && cpu.exit_requested
#if KQVM_ENABLE_DEBUG
            && g_dap_mode != 1
#endif
           ) {
            /* os.exit from the root: the end, at once -- the outputs flushed, no actor waited for
             * nor stopped (guide 72; an actor blocked in a native `accept` would keep an orderly
             * end waiting). Not under a client that launched it: it waits for the end events; one
             * attached by --dap-listen is told, and the process ends. */
#if KQVM_ENABLE_DEBUG
            if (g_dap_mode == 2) {
                kqvm_dap_program_finished(cpu.halt_code);
            }
#endif
#if KQVM_ENABLE_PROFILE
            kqvm_profile_dump();
#endif
            kqvm_gc_report();
            kqvm_io_flush_outputs();
            pal_process_exit_now(pal_console_close(cpu.halt_code));
        }
        if (status == KQVM_STATUS_HALTED) {
            exit_code = cpu.halt_code;
            /* the end of the program, as main.c: the messages still queued run, then
             * no timer fires and no restart completes any more, then every actor
             * still alive runs `onStop` as its last message */
            kqvm_scheduler_drain(&sched);
            kqvm_timer_manager_shutdown(&timers);
            kqvm_restart_scheduler_shutdown(&restarts);
            kqvm_actor_registry_broadcast_stop(&actor_registry);
            kqvm_scheduler_drain(&sched);
#if KQVM_ENABLE_DEBUG
            if (g_dap_mode) {
                kqvm_dap_actors_done();
            }
#endif
            /* as main.c: a background crash the program never observed, or a future never
             * awaited whose handler failed (spec 11.4 rule 3), must not look like success */
            int unawaited_failures = kqvm_cpu_report_unawaited_failures(&cpu);
            if (actor_registry.fatal_error) {
                fprintf(stderr, "kqvm: error[KQVM-E305]: fatal actor error (actor %llu): %s\n",
                        (unsigned long long)actor_registry.fatal_actor_id, actor_registry.fatal_reason);
                exit_code = 1;
            } else if (unawaited_failures > 0 && exit_code == 0) {
                exit_code = 1;
            }
        } else {
            char why[256];
            if (cpu.last_uncaught_exc_addr != 0 &&
                kqvm_cpu_exception_headline(&cpu, cpu.last_uncaught_exc_addr, why, sizeof why) > 0) {
                fprintf(stderr, "kqvm: %s: uncaught %s\n", path, why);
            }
            const char* fn_name = vm.fn != NULL ? kqvm_rtti_string(&program.rtti, vm.fn->name_idx) : NULL;
            long word = vm.fn != NULL && vm.pc != NULL ? (long)(vm.pc - vm.fn->code - 1) : -1L;
            if (fn_name == NULL) fn_name = "?";
            /* as main.c names the cause (the cases read `kqvm: ...`) */
            if (cpu.stack_exhausted) {
                fprintf(stderr, "kqvm: error[KQVM-E301]: stack overflow at opcode 0x%02X in %s at word %ld -- an endless recursion, or retry with a larger --stack-size\n",
                        vm.fault_opcode, fn_name, word);
            } else if (cpu.heap_exhausted) {
                fprintf(stderr, "kqvm: error[KQVM-E302]: out of heap at opcode 0x%02X in %s at word %ld -- retry with a larger --heap-size\n",
                        vm.fault_opcode, fn_name, word);
            } else if (cpu.unknown_native) {
                fprintf(stderr, "kqvm: error[KQVM-E303]: unknown native function 0x%04X (in %s at word %ld) -- this VM has no native with that id\n",
                        (unsigned)cpu.fault_native_id, fn_name, word);
            } else {
                fprintf(stderr, "kqvm: error[KQVM-E304]: fault at opcode 0x%02X in %s at word %ld (%s)\n", vm.fault_opcode, fn_name, word, path);
            }
        }
        kqvm_vm_free(&vm);
    }
    kqvm_remote_stop();                            /* the membership tells watchers: before the scheduler goes */
    kqvm_link_shutdown();                          /* a link's threads tell its actor of a loss and post the frames read: ended before the scheduler and the registry go */
    kqvm_timer_manager_shutdown(&timers);          /* both stop and join their thread before the scheduler goes */
    kqvm_restart_scheduler_shutdown(&restarts);
    kqvm_frozen_helper_stop(&frozen_region);    /* its requests post to the actors: before their scheduler goes */
    kqvm_signal_manager_stop();                    /* its thread posts a signal to its actor: ended before the scheduler goes */
    kqvm_scheduler_shutdown(&sched);
    if (kqvm_background_work_pending() > 0) {
        /* A blocking call a lang.actor.stop abandoned (a sleep, a read, an accept) is still under
         * way: it delivers into the registry, the scheduler and its actor's memory when it ends,
         * whenever that is, and may never end. Nothing of them is freed: the process ends here,
         * its outputs flushed, as for os.exit. */
#if KQVM_ENABLE_DEBUG
        if (g_dap_mode) {
            kqvm_dap_program_finished(exit_code);
        }
#endif
#if KQVM_ENABLE_PROFILE
        kqvm_profile_dump();
#endif
        kqvm_gc_report();
        kqvm_io_flush_outputs();
        pal_process_exit_now(pal_console_close(exit_code));
    }
    kqvm_scheduler_destroy(&sched);
    kqvm_signal_manager_destroy();
    kqvm_actor_registry_destroy(&actor_registry);
    kqvm_timer_manager_destroy(&timers);
    kqvm_restart_scheduler_destroy(&restarts);
    kqvm_call_context_release(cpu.call_ctx);      /* the root's own context and token (context_set) */
    free(cpu.msg_trace);                          /* the program's own trace (trace_begin) */
    kqvm_cancel_token_release(cpu.call_token);
    if (root_globals.mutex != NULL) pal_mutex_destroy(root_globals.mutex);
    {
        /* KQVM_FROZEN_REPORT=1: the frozen region's blocks, and those a collection or a copy
         * reached in the current epoch (for their release) */
        const char* report = getenv("KQVM_FROZEN_REPORT");
        if (report != NULL && report[0] != '\0' && report[0] != '0') {
            size_t blocks = 0, reached = 0, refs = 0, held = 0, released = 0;
            kqvm_frozen_counts(&frozen_region, &blocks, &reached, &refs, &held, &released);
            fprintf(stderr,
                    "frozen: %zu blocks, %zu reached, %zu references between blocks, %zu held in transit, %zu released\n",
                    blocks, reached, refs, held, released);
        }
    }
    kqvm_frozen_set_process_region(NULL);
    kqvm_frozen_region_destroy(&frozen_region);
    kqvm_program_destroy(&program);
    kqvm_modules_destroy();
    return pal_console_close(exit_code);
}

static int kqvm_main(int argc, char** argv) {
    pal_console_init();     /* as main.c: before any byte reaches stdout */
    pal_runtime_init();     /* SIGPIPE ignored: a write to a closed peer fails with EPIPE, an exception (net.socket/closed_peer) */
    argv = pal_main_args(&argc, argv);
    kqvm_kit_init();         /* an installed kit: KOLOQ_STD_LIB, _BIN, _DOC from its prefix when unset */
    return kqvm_run(argc, argv);
}

#if KQVM_ENABLE_DEBUG
int main(int argc, char** argv) {
    int exit_code = kqvm_main(argc, argv);
    if (g_dap_mode) {
        /* every way the run ends -- a halt, a fault, a load failure -- tells the client,
         * then waits for its `disconnect` (main.c) */
        kqvm_dap_program_finished(exit_code);
    }
    return exit_code;
}
#else
int main(int argc, char** argv) {
    atexit(kqvm_gc_report);                          /* KQVM_GC_REPORT=1: the collections' cost */
#if KQVM_ENABLE_PROFILE
    atexit(kqvm_profile_dump);                       /* `os.exit` ends the process from a native too */
#endif
    return kqvm_main(argc, argv);
}
#endif
