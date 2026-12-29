/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* native_mask.c -- the classes of the natives and the masks of limited actors (native_mask.h). */
#include "kqvm/native_mask.h"

#include <stdlib.h>
#include <string.h>

#include "kqvm/pal.h"

/* The class of the native `id`: by its family (the high byte of its number), then the
 * natives of a family whose class is not the family's. */
uint32_t kqvm_native_class_of(uint32_t id) {
    switch (id) {
        case 0x0906u: return KQVM_NATIVE_PROCESS;   /* os_exit */
        case 0x0908u: return KQVM_NATIVE_PURE;      /* os_error: the last error's text */
        case 0x0905u: return KQVM_NATIVE_PURE;      /* os_platform */
        case 0x050Au: return KQVM_NATIVE_PROCESS;   /* actor_find: the node's directory */
        case 0x0D04u: return KQVM_NATIVE_PURE;      /* gc_stats */
        case 0x0D07u: return KQVM_NATIVE_PURE;      /* gc_is_enabled */
        case 0x0D09u: return KQVM_NATIVE_PURE;      /* gc_freeze: what `freeze` compiles to */
        case 0x0F04u: case 0x0F0Cu: return KQVM_NATIVE_SERVICE;   /* crypto_random_bytes, crypto_random_int */
        case 0x150Fu: return KQVM_NATIVE_PROCESS;   /* reflect_set_global */
        case 0x1609u: case 0x160Au: case 0x160Bu: case 0x160Cu:
            return KQVM_NATIVE_PROCESS;   /* an actor's image: captured, spawned, kept for its restart */
        case 0x052Eu: case 0x052Fu: case 0x0530u: case 0x0531u:
            return KQVM_NATIVE_PROCESS;   /* the node's arrival policy */
        case 0x1C02u: return KQVM_NATIVE_PROCESS;   /* log_host_take: the host's log */
        default: break;
    }
    switch (id >> 8) {
        case 0x02u: return KQVM_NATIVE_SYSTEM;      /* io: the console, files */
        case 0x04u: return (id <= 0x0405u) ? KQVM_NATIVE_SERVICE : KQVM_NATIVE_SYSTEM;   /* the time; the machine */
        case 0x08u: return KQVM_NATIVE_SERVICE;     /* random */
        case 0x09u: return KQVM_NATIVE_SYSTEM;      /* os: arguments, the environment */
        case 0x0Au: return KQVM_NATIVE_SYSTEM;      /* fs */
        case 0x0Du: return KQVM_NATIVE_PROCESS;     /* gc: the collector of the process */
        case 0x0Eu: return KQVM_NATIVE_SYSTEM;      /* net */
        case 0x10u: return KQVM_NATIVE_SYSTEM;      /* process */
        case 0x11u: return KQVM_NATIVE_SYSTEM;      /* signal */
        case 0x1Eu: return KQVM_NATIVE_SERVICE;     /* resources served by the host: the package's own files */
        case 0x20u: return KQVM_NATIVE_SERVICE;     /* metrics: the process's counters and health */
        case 0x12u: return KQVM_NATIVE_PROCESS;     /* dynlib */
        case 0x17u: return KQVM_NATIVE_PROCESS;     /* ffi */
        case 0x18u: return KQVM_NATIVE_SERVICE;     /* tz: the time zones */
        case 0x19u: return KQVM_NATIVE_SYSTEM;      /* term */
        case 0x1Au: return KQVM_NATIVE_SYSTEM;      /* tls */
        case 0x1Cu: return KQVM_NATIVE_SERVICE;     /* log */
        case 0x1Du: return KQVM_NATIVE_PROCESS;     /* net.link: the links of the node */
        case 0x1Fu: return KQVM_NATIVE_PROCESS;     /* lang.vm: the heaps and actors of the process */
        default: return KQVM_NATIVE_PURE;
    }
}

/* The class of the runtime call `function`: the administration of the actors and of the
 * collector touch the whole process; the trace dump nothing. */
uint32_t kqvm_syscall_class_of(uint64_t function) {
    if (function == 0xFEu || function == 0xFFu) return KQVM_NATIVE_PURE;
    return KQVM_NATIVE_PROCESS;
}

const char* kqvm_native_family(uint32_t id) {
    switch (id >> 8) {
        case 0x00u: return "math";
        case 0x02u: return "io";
        case 0x04u: return "sys";
        case 0x05u: return "root";
        case 0x06u: return "convert";
        case 0x07u: return "text";
        case 0x08u: return "random";
        case 0x09u: return "os";
        case 0x0Au: return "fs";
        case 0x0Bu: return "hash";
        case 0x0Cu: return "lang.rtti";
        case 0x0Du: return "lang.gc";
        case 0x0Eu: return "net";
        case 0x0Fu: return "crypto";
        case 0x10u: return "process";
        case 0x11u: return "os.signal";
        case 0x12u: return "lang.dynlib";
        case 0x13u: return "regex";
        case 0x14u: return "compress";
        case 0x15u: return "lang.reflect";
        case 0x16u: return "serialize";
        case 0x17u: return "lang.ffi";
        case 0x18u: return "datetime";
        case 0x19u: return "term";
        case 0x1Au: return "net.tls";
        case 0x1Bu: return "unicode";
        case 0x1Cu: return "log";
        case 0x1Fu: return "lang.vm";
        case 0x20u: return "metrics";
        default: return "?";
    }
}

static void kqvm_mask_set(kqvm_native_mask_t* m, uint32_t bit, int on) {
    if (bit >= KQVM_MASK_BITS) return;
    if (on) m->refused[bit >> 3] |= (uint8_t)(1u << (bit & 7u));
    else m->refused[bit >> 3] &= (uint8_t)~(1u << (bit & 7u));
}

/* Every mask made, for the process's life: a handle is its index + 1. Few are made (one per
 * policy of a host), and an actor's CPU points to one without owning it. */
static pal_mutex_t* g_kqvm_mask_mutex = NULL;
static const kqvm_native_mask_t** g_kqvm_masks = NULL;
static uint32_t g_kqvm_mask_count = 0;
static uint32_t g_kqvm_mask_cap = 0;

void kqvm_native_mask_module_init(void) {
    if (g_kqvm_mask_mutex == NULL) g_kqvm_mask_mutex = pal_mutex_create();
}

static void kqvm_mask_lock(void) {
    /* made here only by a host that skips the module setup, before its actors run */
    if (g_kqvm_mask_mutex == NULL) g_kqvm_mask_mutex = pal_mutex_create();
    if (g_kqvm_mask_mutex != NULL) pal_mutex_lock(g_kqvm_mask_mutex);
}
static void kqvm_mask_unlock(void) {
    if (g_kqvm_mask_mutex != NULL) pal_mutex_unlock(g_kqvm_mask_mutex);
}

/* `m` kept with every mask made, for the process's life; NULL (and `m` freed) when the table
 * cannot grow. */
static const kqvm_native_mask_t* kqvm_mask_register(kqvm_native_mask_t* m) {
    kqvm_mask_lock();
    if (g_kqvm_mask_count == g_kqvm_mask_cap) {
        uint32_t cap = g_kqvm_mask_cap == 0 ? 8u : g_kqvm_mask_cap * 2u;
        const kqvm_native_mask_t** grown = (const kqvm_native_mask_t**)realloc((void*)g_kqvm_masks, cap * sizeof *grown);
        if (grown == NULL) {
            kqvm_mask_unlock();
            free(m);
            return NULL;
        }
        g_kqvm_masks = grown;
        g_kqvm_mask_cap = cap;
    }
    g_kqvm_masks[g_kqvm_mask_count++] = m;
    kqvm_mask_unlock();
    return m;
}

const kqvm_native_mask_t* kqvm_native_mask_new(const kqvm_native_mask_t* base, uint32_t classes,
                                             const uint32_t* refused, uint32_t refused_count,
                                             const uint32_t* allowed, uint32_t allowed_count) {
    kqvm_native_mask_t* m = (kqvm_native_mask_t*)calloc(1, sizeof(kqvm_native_mask_t));
    if (m == NULL) return NULL;
    m->classes = classes & 0xFu;
    for (uint32_t id = 0; id < KQVM_MASK_SYSCALL_BASE; id++) {
        if (m->classes & KQVM_NATIVE_CLASS_BIT(kqvm_native_class_of(id))) kqvm_mask_set(m, id, 1);
    }
    for (uint32_t f = 0; f < KQVM_MASK_BITS - KQVM_MASK_SYSCALL_BASE; f++) {
        if (m->classes & KQVM_NATIVE_CLASS_BIT(kqvm_syscall_class_of(f))) kqvm_mask_set(m, KQVM_MASK_SYSCALL_BASE + f, 1);
    }
    for (uint32_t i = 0; i < refused_count; i++) kqvm_mask_set(m, refused[i], 1);
    for (uint32_t i = 0; i < allowed_count; i++) kqvm_mask_set(m, allowed[i], 0);
    if (base != NULL) {
        /* at least what the base refuses: a limited actor never makes a freer one */
        m->classes |= base->classes;
        for (size_t i = 0; i < sizeof m->refused; i++) m->refused[i] |= base->refused[i];
    }
    return kqvm_mask_register(m);
}

const kqvm_native_mask_t* kqvm_native_mask_union(const kqvm_native_mask_t* a, const kqvm_native_mask_t* b) {
    int covers = (a->classes & b->classes) == b->classes;
    for (size_t i = 0; covers && i < sizeof a->refused; i++) {
        if ((a->refused[i] & b->refused[i]) != b->refused[i]) covers = 0;
    }
    if (covers) return a;
    kqvm_native_mask_t* m = (kqvm_native_mask_t*)malloc(sizeof(kqvm_native_mask_t));
    if (m == NULL) return NULL;
    m->classes = a->classes | b->classes;
    for (size_t i = 0; i < sizeof m->refused; i++) m->refused[i] = (uint8_t)(a->refused[i] | b->refused[i]);
    return kqvm_mask_register(m);
}

const kqvm_native_mask_t* kqvm_native_mask_of_handle(int64_t handle) {
    const kqvm_native_mask_t* m = NULL;
    kqvm_mask_lock();
    if (handle >= 1 && (uint64_t)handle <= g_kqvm_mask_count) m = g_kqvm_masks[handle - 1];
    kqvm_mask_unlock();
    return m;
}

int64_t kqvm_native_mask_handle(const kqvm_native_mask_t* mask) {
    int64_t handle = 0;
    kqvm_mask_lock();
    for (uint32_t i = 0; i < g_kqvm_mask_count; i++) {
        if (g_kqvm_masks[i] == mask) handle = (int64_t)i + 1;
    }
    kqvm_mask_unlock();
    return handle;
}

static kqvm_audit_hook_t g_kqvm_audit_hook = NULL;

void kqvm_set_audit_hook(kqvm_audit_hook_t hook) {
    g_kqvm_audit_hook = hook;
}

void kqvm_audit(uint64_t actor_id, const char* event, const char* what) {
    kqvm_audit_hook_t hook = g_kqvm_audit_hook;
    if (hook != NULL) hook(actor_id, event, what);
}

int kqvm_isolated = 0;

/* The natives of the class `system` the copy keeps: they read, and change nothing outside; and
 * the console, whose streams are the debugger's. */
static const uint32_t kqvm_isolated_kept[] = {
    0x0201u, 0x0202u, 0x0207u, 0x0208u, 0x020Au,   /* the console: print, println, eprint, eprintln, flush */
    0x0206u,                                    /* io_format_str */
    0x020Bu, 0x020Cu, 0x020Fu, 0x0213u, 0x0217u, 0x0218u,   /* a file opened to read, read, closed */
    0x0410u, 0x0411u, 0x0412u, 0x0413u, 0x0414u, 0x0415u, 0x0416u, 0x0417u, 0x0418u, 0x0419u,
    0x041Au, 0x041Bu, 0x041Cu, 0x041Du, 0x041Eu, /* the machine */
    0x0901u, 0x0902u, 0x0904u, 0x0907u,         /* the arguments, the environment read */
    0x0A01u, 0x0A02u, 0x0A08u, 0x0A0Au, 0x0A0Bu, 0x0A0Du, 0x0A0Eu, 0x0A0Fu, 0x0A10u, 0x0A1Bu,
    0x0A1Cu,                                    /* what fs says of a path, a directory's entries */
};

const kqvm_native_mask_t* kqvm_native_mask_isolated(void) {
    static const kqvm_native_mask_t* made = NULL;
    if (made != NULL) return made;
    /* of the class `process`, what leaves the process; the rest (the collector, the actors'
     * administration, the process's globals) stays the copy's own */
    uint32_t* refused = (uint32_t*)malloc(KQVM_MASK_SYSCALL_BASE * sizeof(uint32_t));
    if (refused == NULL) return NULL;
    uint32_t count = 0;
    for (uint32_t id = 0; id < KQVM_MASK_SYSCALL_BASE; id++) {
        uint32_t family = id >> 8;
        if (id == 0x0906u || family == 0x12u || family == 0x17u || family == 0x1Du) refused[count++] = id;
    }
    made = kqvm_native_mask_new(NULL, KQVM_NATIVE_CLASS_BIT(KQVM_NATIVE_SYSTEM), refused, count, kqvm_isolated_kept,
                               (uint32_t)(sizeof kqvm_isolated_kept / sizeof kqvm_isolated_kept[0]));
    free(refused);
    return made;
}
