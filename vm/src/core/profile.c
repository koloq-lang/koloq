/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* The execution profiler of `bin/kqvm-prof` (include/kqvm/profile.h): a calling context tree,
 * built from the VM's frame depth. Compiled into every binary, empty unless
 * KQVM_ENABLE_PROFILE is 1. */

/* Feature-test macros before every system header (as pal_posix.c): under -std=c99 glibc hides
 * clock_gettime, CLOCK_THREAD_CPUTIME_ID and strdup without _POSIX_C_SOURCE (the Linux build
 * of kqvm-prof fails without it); on macOS _POSIX_C_SOURCE alone restricts the headers further,
 * _DARWIN_C_SOURCE gives them back. Other targets ignore both. */
#define _POSIX_C_SOURCE 200809L
#define _DARWIN_C_SOURCE

#include "kqvm/profile.h"

#if KQVM_ENABLE_PROFILE

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#if defined(_WIN32)
#include <windows.h>
#else
#include <signal.h>
#include <unistd.h>
#endif

#define KQVM_OPCODE_TABLE
#include "kqvm/opcode.h"
#include "kqvm/cpu.h"
#include "kqvm/pal.h"
#include "kqvm/vm.h"
#include "kqvm/program.h"
#include "kqvm/debuginfo.h"
#include "kqvm/memory.h"
#include "kqvm/gc.h"
#include "kqvm/rtti.h"
#include "kqvm/frozen.h"
#include <stddef.h>
#include "kqvm/version.h"

/* The profiler's clock: read at every tick, native end and stack change, so its cost is the
 * profiler's. On macOS CLOCK_UPTIME_RAW costs 8 ns against 19 for CLOCK_MONOTONIC (measured
 * 2026-11-07); every time the profile holds comes from this one clock. */
#if defined(__APPLE__)
static inline uint64_t prof_clock(void) { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW); }
#else
static inline uint64_t prof_clock(void) { return pal_time_monotonic_ns(); }
#endif

/* ---- Functions: a Koloq function, a native, a kind of collection ----------------------- */

/* PROF_WAIT: the part of a native's sample its thread spent waiting, not working (sampled: the
 * elapsed time less the thread's CPU time), a child of the native's node; and the VM's own wait
 * for a reply outside a native (kqvm_profile_wait_begin), a child of the function that waits. */
enum { PROF_KOLOQ = 0, PROF_NATIVE = 1, PROF_GC = 2, PROF_WAIT = 3 };

/* Keyed by the function descriptor's address; a native or a collection by the address of its
 * own byte in these arrays, which no descriptor can share. The name copied at first sight (a
 * library unloaded before the dump leaves no dangling name). */
static char prof_native_keys[65536];
static char prof_wait_keys[65536];
static char prof_gc_keys[KQVM_PROFILE_GC_KINDS];
static const char* const prof_gc_names[KQVM_PROFILE_GC_KINDS] = {"[gc young]", "[gc mature]", "[gc old]", "[gc full]",
                                                                 "[gc compact]"};

typedef struct prof_fn {
    const void* key;
    char* name;
    int kind;
    /* summed over its nodes at the dump */
    uint64_t self_ns, incl_ns, self_plus_ns, instrs, calls, allocs, alloc_bytes;
    /* the callers / callees view (KQVM_PROFILE_CALLERS) */
    uint64_t rel_ns, rel_calls;
} prof_fn_t;


/* ---- The calling context tree's types ---------------------------------------------------- */

/* Node 0 is the root (no function): every stack's bottom frame is its child. A node's
 * children are created after it, so a node's index is above its parent's. */
typedef struct prof_node {
    uint32_t fn;
    uint32_t parent;
    uint32_t last_fn, last_child;        /* the child found last: a call repeated from the same place skips the hash */
    uint64_t self_ns, instrs, calls, allocs, alloc_bytes;
} prof_node_t;

/* ---- The shadow stacks' types: one stack per VM ------------------------------------------- */

#define PROF_PSEUDO ((size_t)-1)        /* the depth of a native's or a collection's frame */

typedef struct prof_frame {
    uint32_t node;
    const void* key;                     /* the function's key (fast test of the top) */
    size_t depth;                        /* vm->depth of a Koloq frame; PROF_PSEUDO otherwise */
    uint64_t cpu_began;                  /* a native's frame: the thread's CPU time when it started */
    uint64_t entered;                    /* when it was pushed (the timeline's start) */
} prof_frame_t;

typedef struct prof_stack {
    const void* vm;                      /* NULL: what runs before any VM (or outside one) */
    prof_frame_t* frames;
    size_t n, cap;
} prof_stack_t;

/* ---- The state of one thread -------------------------------------------------------------
 *
 * Every worker thread has its own state (a VM runs on one thread at a time, and its actors'
 * VMs on whichever worker takes them): no lock on any hook. The states are listed, and the
 * dump merges them into one (prof_merge), the functions matched by their key. `S` is the
 * calling thread's state, or the merged one during the dump. */
typedef struct prof_state {
    prof_fn_t* fns;                      /* dense, by index */
    uint32_t fn_count, fn_cap;
    uint32_t* fn_index;                  /* open addressing on the key: index + 1, 0 empty */
    uint32_t fn_index_cap;
    prof_node_t* nodes;
    uint32_t node_count, node_cap;
    uint32_t* node_index;                /* open addressing on (parent, fn): index + 1 */
    uint32_t node_index_cap;
    prof_stack_t* stacks;
    size_t stack_count, stack_cap;
    prof_stack_t* cur;                   /* the stack whose top is running; NULL while the thread waits */
    uint64_t since;                      /* when the current top started running */
    uint64_t cpu_since;                  /* sampling: the thread's CPU time at `since` */
    uint64_t ops[256];
    uint64_t* pairs;                     /* 256 x 256, KQVM_PROFILE_NGRAMS=1 */
    unsigned last_op;
    uint64_t native_calls[65536];
    uint64_t native_ns[65536];
    uint64_t native_cpu_ns[65536];       /* the thread's CPU time in each native: wall - cpu is waiting */
    uint64_t runs;                       /* the VM runs it made (a message, or the program's main) */
    uint64_t cpu_ns;                     /* its CPU time, read at the end of each run */
    const kqvm_vm_t* last_vm;             /* sampling: the VM it ran last (a collection's stack) */
    /* KQVM_PROFILE_TIMELINE: the spans of the frames that lasted the threshold: node, start, length */
    uint32_t* span_node;
    int32_t* span_thread;
    uint64_t* span_start;
    uint64_t* span_len;
    size_t span_count, span_cap;
    int id;
    uint32_t gen;                        /* the window its stacks belong to (prof_gen) */
    struct prof_state* next;
} prof_state_t;

#if defined(_MSC_VER)
#define PROF_TLS __declspec(thread)
#else
#define PROF_TLS __thread
#endif

/* The calling thread's state. A function that uses the state reads it once into a local `S`
 * (PROF_STATE): on macOS every access to a thread-local variable is a call. */
static PROF_TLS prof_state_t* prof_tls;
#define PROF_STATE prof_state_t* S = prof_tls
static prof_state_t* prof_states;        /* every thread's, newest first */
static int prof_state_count;
static pal_mutex_t* prof_states_mutex;

#define prof_fns (S->fns)
#define prof_fn_count (S->fn_count)
#define prof_fn_cap (S->fn_cap)
#define prof_fn_index (S->fn_index)
#define prof_fn_index_cap (S->fn_index_cap)
#define prof_nodes (S->nodes)
#define prof_node_count (S->node_count)
#define prof_node_cap (S->node_cap)
#define prof_node_index (S->node_index)
#define prof_node_index_cap (S->node_index_cap)
#define prof_stacks (S->stacks)
#define prof_stack_count (S->stack_count)
#define prof_stack_cap (S->stack_cap)
#define prof_cur (S->cur)
#define prof_since (S->since)
#define prof_ops (S->ops)
#define prof_pairs (S->pairs)
#define prof_last_op (S->last_op)
#define prof_native_calls (S->native_calls)
#define prof_native_ns (S->native_ns)
#define prof_native_cpu_ns (S->native_cpu_ns)

static prof_state_t* prof_state_new(void) {
    prof_state_t* st = calloc(1, sizeof *st);
    if (st == NULL) return NULL;
    st->last_op = 256;
    return st;
}

/* The calling thread's state, made and listed on its first hook. */
static int prof_me(void) {
    if (prof_tls != NULL) return 1;
    prof_state_t* st = prof_state_new();
    if (st == NULL) return 0;
    if (prof_states_mutex == NULL) prof_states_mutex = pal_mutex_create();   /* the first hook: the main thread */
    if (prof_states_mutex != NULL) pal_mutex_lock(prof_states_mutex);
    st->id = prof_state_count++;
    st->next = prof_states;
    prof_states = st;
    if (prof_states_mutex != NULL) pal_mutex_unlock(prof_states_mutex);
    prof_tls = st;
    return 1;
}

/* The calling thread's CPU time (POSIX: CLOCK_THREAD_CPUTIME_ID; Windows: GetThreadTimes),
 * 0 where it cannot be read. */
static uint64_t prof_thread_cpu_ns(void) {
#if defined(_WIN32)
    FILETIME c, e, k, u;
    if (!GetThreadTimes(GetCurrentThread(), &c, &e, &k, &u)) return 0;
    uint64_t kt = ((uint64_t)k.dwHighDateTime << 32) | k.dwLowDateTime;
    uint64_t ut = ((uint64_t)u.dwHighDateTime << 32) | u.dwLowDateTime;
    return (kt + ut) * 100u;
#else
    struct timespec t;
    if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t) != 0) return 0;
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
#endif
}

static uint32_t prof_fn_of(const void* key, const char* name, int kind) {
    PROF_STATE;
    if ((prof_fn_count + 1) * 2 >= prof_fn_index_cap) {
        uint32_t cap = prof_fn_index_cap == 0 ? 4096 : prof_fn_index_cap * 2;
        uint32_t* n = calloc(cap, sizeof *n);
        if (n == NULL) return 0;
        for (uint32_t i = 0; i < prof_fn_count; i++) {
            uint32_t h = (uint32_t)(((uintptr_t)prof_fns[i].key >> 3) & (cap - 1));
            while (n[h] != 0) h = (h + 1) & (cap - 1);
            n[h] = i + 1;
        }
        free(prof_fn_index);
        prof_fn_index = n;
        prof_fn_index_cap = cap;
    }
    uint32_t h = (uint32_t)(((uintptr_t)key >> 3) & (prof_fn_index_cap - 1));
    while (prof_fn_index[h] != 0) {
        if (prof_fns[prof_fn_index[h] - 1].key == key) return prof_fn_index[h] - 1;
        h = (h + 1) & (prof_fn_index_cap - 1);
    }
    if (prof_fn_count == prof_fn_cap) {
        uint32_t cap = prof_fn_cap == 0 ? 1024 : prof_fn_cap * 2;
        prof_fn_t* n = realloc(prof_fns, cap * sizeof *n);
        if (n == NULL) return 0;
        prof_fns = n;
        prof_fn_cap = cap;
    }
    prof_fn_t* f = &prof_fns[prof_fn_count];
    memset(f, 0, sizeof *f);
    f->key = key;
    f->name = strdup(name != NULL ? name : "<root>");
    f->kind = kind;
    prof_fn_index[h] = prof_fn_count + 1;
    return prof_fn_count++;
}

/* A Koloq function's name, by its module's RTTI; NULL for the root or none. */
static const char* prof_koloq_name(const kqvm_vm_t* vm, const kqvm_fn_t* fn) {
    if (fn == NULL || vm == NULL || fn == &vm->root_fn) return NULL;
    const kqvm_prog_t* module = fn->module != NULL ? fn->module : vm->prog;
    const kqvm_rtti_table_t* names = module != NULL && module->rtti != NULL ? module->rtti : vm->cpu->rtti;
    return kqvm_rtti_string(names, fn->name_idx);
}

static uint32_t prof_koloq_fn(const kqvm_vm_t* vm, const kqvm_fn_t* fn) {
    return prof_fn_of(fn, prof_koloq_name(vm, fn), PROF_KOLOQ);
}

/* ---- The calling context tree ------------------------------------------------------------ */



static uint32_t prof_node_hash(uint32_t parent, uint32_t fn, uint32_t cap) {
    uint64_t k = ((uint64_t)parent << 32) | fn;
    k ^= k >> 33;
    k *= 0xff51afd7ed558ccdULL;
    k ^= k >> 33;
    return (uint32_t)(k & (cap - 1));
}

static int prof_tree_init(void) {
    PROF_STATE;
    if (prof_node_count > 0) return 1;
    prof_node_cap = 4096;
    prof_nodes = calloc(prof_node_cap, sizeof *prof_nodes);
    if (prof_nodes == NULL) return 0;
    prof_node_count = 1;                 /* the root */
    return 1;
}

static uint32_t prof_child(uint32_t parent, uint32_t fn) {
    PROF_STATE;
    if (!prof_tree_init()) return 0;
    if (prof_nodes[parent].last_child != 0 && prof_nodes[parent].last_fn == fn) return prof_nodes[parent].last_child;
    if ((prof_node_count + 1) * 2 >= prof_node_index_cap) {
        uint32_t cap = prof_node_index_cap == 0 ? 8192 : prof_node_index_cap * 2;
        uint32_t* n = calloc(cap, sizeof *n);
        if (n == NULL) return 0;
        for (uint32_t i = 1; i < prof_node_count; i++) {
            uint32_t h = prof_node_hash(prof_nodes[i].parent, prof_nodes[i].fn, cap);
            while (n[h] != 0) h = (h + 1) & (cap - 1);
            n[h] = i + 1;
        }
        free(prof_node_index);
        prof_node_index = n;
        prof_node_index_cap = cap;
    }
    uint32_t h = prof_node_hash(parent, fn, prof_node_index_cap);
    while (prof_node_index[h] != 0) {
        prof_node_t* c = &prof_nodes[prof_node_index[h] - 1];
        if (c->parent == parent && c->fn == fn) {
            prof_nodes[parent].last_fn = fn;
            prof_nodes[parent].last_child = prof_node_index[h] - 1;
            return prof_node_index[h] - 1;
        }
        h = (h + 1) & (prof_node_index_cap - 1);
    }
    if (prof_node_count == prof_node_cap) {
        uint32_t cap = prof_node_cap * 2;
        prof_node_t* n = realloc(prof_nodes, cap * sizeof *n);
        if (n == NULL) return 0;
        prof_nodes = n;
        prof_node_cap = cap;
    }
    prof_node_t* c = &prof_nodes[prof_node_count];
    memset(c, 0, sizeof *c);
    c->fn = fn;
    c->parent = parent;
    prof_node_index[h] = prof_node_count + 1;
    prof_nodes[parent].last_fn = fn;
    prof_nodes[parent].last_child = prof_node_count;
    return prof_node_count++;
}

/* ---- The shadow stacks: one per VM ------------------------------------------------------- */



static int prof_ngrams = -1;

/* KQVM_PROFILE_MODE=sampled: the interpreter samples itself (kqvm_profile_tick) every
 * KQVM_PROFILE_PERIOD_US microseconds (500 by default) instead of following every call. */
int kqvm_profile_sampled = 0;
static uint64_t prof_period_ns = 500000;
enum { PROF_TICK_INSTRUCTIONS = 256 };   /* the clock read once per this many instructions */
static int prof_cpu = -1;                /* KQVM_PROFILE_CPU=1: each native's CPU time (two clock reads a call) */

static int prof_cpu_on(void) {
    if (prof_cpu < 0) {
        const char* e = getenv("KQVM_PROFILE_CPU");
        prof_cpu = e != NULL && e[0] == '1';
    }
    return prof_cpu;
}
static const char* prof_program = "";
static uint64_t prof_start_ns;           /* when the program was set: the run's start */

/* ---- The window: what is counted (KQVM_PROFILE_START=paused, kqvm_profile_pause/resume) -------
 *
 * While paused, no hook counts anything, nor follows the stacks. A resume opens a new window:
 * every thread drops the stacks it held (prof_gen moved on) and its next instruction rebuilds
 * its stack from the VM's calls; the wall time reported is the windows' sum. */
volatile int kqvm_profile_paused = 0;
static volatile uint32_t prof_gen = 0;
static int prof_windowed = 0;            /* a pause was asked for: the wall time is the windows' */
static uint64_t prof_window_ns = 0;      /* the windows closed so far */
static uint64_t prof_window_since = 0;   /* when the open window opened; 0 while paused */
static pal_mutex_t* prof_window_mutex = NULL;

/* 1 when the calling thread's hook may count; its stacks dropped when a window opened since. */
static int prof_live(prof_state_t* st) {
    if (kqvm_profile_paused) return 0;
    if (st != NULL && st->gen != prof_gen) {
        for (size_t i = 0; i < st->stack_count; i++) st->stacks[i].n = 0;
        st->cur = NULL;
        st->since = kqvm_profile_sampled ? 0 : prof_clock();   /* sampled: the next tick restarts */
        st->gen = prof_gen;
    }
    return 1;
}

void kqvm_profile_pause(void) {
    if (prof_window_mutex != NULL) pal_mutex_lock(prof_window_mutex);
    if (!kqvm_profile_paused) {
        uint64_t now = prof_clock();
        prof_window_ns += prof_window_since != 0 && now > prof_window_since ? now - prof_window_since : 0;
        prof_window_since = 0;
        prof_windowed = 1;
        kqvm_profile_paused = 1;
    }
    if (prof_window_mutex != NULL) pal_mutex_unlock(prof_window_mutex);
}

void kqvm_profile_resume(void) {
    if (prof_window_mutex != NULL) pal_mutex_lock(prof_window_mutex);
    if (kqvm_profile_paused) {
        prof_gen++;
        prof_window_since = prof_clock();
        kqvm_profile_paused = 0;
    }
    if (prof_window_mutex != NULL) pal_mutex_unlock(prof_window_mutex);
}

/* The wall time the profile covers at `now`: the run's, or its windows' once one was paused. */
static uint64_t prof_wall_ns(uint64_t now) {
    if (!prof_windowed) return prof_start_ns != 0 && now > prof_start_ns ? now - prof_start_ns : 0;
    return prof_window_ns + (prof_window_since != 0 && now > prof_window_since ? now - prof_window_since : 0);
}

/* The time since `since`, 0 when a clock read went past it (a read of another worker's
 * clock): never a wrapped difference. */
static uint64_t prof_elapsed(uint64_t now, uint64_t since) {
    return now > since ? now - since : 0;
}

static prof_stack_t* prof_stack_of(const void* vm) {
    PROF_STATE;
    for (size_t i = 0; i < prof_stack_count; i++) {
        if (prof_stacks[i].vm == vm) return &prof_stacks[i];
    }
    if (prof_stack_count == prof_stack_cap) {
        size_t cap = prof_stack_cap == 0 ? 16 : prof_stack_cap * 2;
        prof_stack_t* n = realloc(prof_stacks, cap * sizeof *n);
        if (n == NULL) return NULL;
        /* prof_cur points into the array: keep it pointing at the same stack */
        if (prof_cur != NULL) prof_cur = n + (prof_cur - prof_stacks);
        prof_stacks = n;
        prof_stack_cap = cap;
    }
    prof_stack_t* s = &prof_stacks[prof_stack_count++];
    memset(s, 0, sizeof *s);
    s->vm = vm;
    return s;
}

/* The time since the last change goes to the frame on top of the running stack. */
static void prof_charge(uint64_t now) {
    PROF_STATE;
    if (prof_cur != NULL && prof_cur->n > 0) {
        prof_nodes[prof_cur->frames[prof_cur->n - 1].node].self_ns += prof_elapsed(now, prof_since);
    }
    prof_since = now;
}

/* KQVM_PROFILE_TIMELINE=<microseconds>: a frame that lasts at least that long is a span of the
 * timeline (its thread, its node, its start and length); -1 off. Every call would be too many
 * (25 million in a kqc build): the threshold keeps what a timeline shows. */
static int64_t prof_timeline_min = -2;

static int64_t prof_timeline_threshold(void) {
    if (prof_timeline_min == -2) {
        const char* e = getenv("KQVM_PROFILE_TIMELINE");
        prof_timeline_min = e != NULL && e[0] != '\0' ? (int64_t)strtoll(e, NULL, 10) * 1000 : -1;
        if (prof_timeline_min < -1) prof_timeline_min = -1;
    }
    return prof_timeline_min;
}

/* A frame leaves the stack at `now`: a span when it lasted the threshold. */
static void prof_frame_ended(prof_state_t* st, const prof_frame_t* fr, uint64_t now) {
    int64_t min = prof_timeline_threshold();
    if (min < 0 || now < fr->entered || (int64_t)(now - fr->entered) < min) return;
    if (st->span_count == st->span_cap) {
        size_t cap = st->span_cap == 0 ? 4096 : st->span_cap * 2;
        uint32_t* a = realloc(st->span_node, cap * sizeof *a);
        if (a == NULL) return;
        st->span_node = a;
        uint64_t* b = realloc(st->span_start, cap * sizeof *b);
        if (b == NULL) return;
        st->span_start = b;
        uint64_t* c = realloc(st->span_len, cap * sizeof *c);
        if (c == NULL) return;
        st->span_len = c;
        int32_t* t = realloc(st->span_thread, cap * sizeof *t);
        if (t == NULL) return;
        st->span_thread = t;
        st->span_cap = cap;
    }
    st->span_node[st->span_count] = fr->node;
    st->span_thread[st->span_count] = st->id;
    st->span_start[st->span_count] = fr->entered;
    st->span_len[st->span_count] = now - fr->entered;
    st->span_count++;
}

/* Pops the frames of `s` down to `n` left, each ending at `now`. */
static void prof_pop_to(prof_state_t* st, prof_stack_t* s, size_t n, uint64_t now) {
    while (s->n > n) {
        s->n--;
        prof_frame_ended(st, &s->frames[s->n], now);
    }
}

static int prof_push(prof_stack_t* s, uint32_t fn, const void* key, size_t depth) {
    PROF_STATE;
    if (s->n == s->cap) {
        size_t cap = s->cap == 0 ? 64 : s->cap * 2;
        prof_frame_t* n = realloc(s->frames, cap * sizeof *n);
        if (n == NULL) return 0;
        s->frames = n;
        s->cap = cap;
    }
    uint32_t parent = s->n > 0 ? s->frames[s->n - 1].node : 0;
    uint32_t node = prof_child(parent, fn);
    if (node == 0) return 0;
    prof_nodes[node].calls++;
    s->frames[s->n].node = node;
    s->frames[s->n].key = key;
    s->frames[s->n].depth = depth;
    s->frames[s->n].entered = prof_since;
    s->n++;
    return 1;
}

void kqvm_profile_op(const kqvm_vm_t* vm, const kqvm_fn_t* fn, unsigned op) {
    PROF_STATE;
    if (S == NULL) {
        if (!prof_me()) return;
        S = prof_tls;
    }
    if (!prof_live(S)) return;
    prof_ops[op & 0xFF]++;
    if (prof_ngrams < 0) {
        const char* e = getenv("KQVM_PROFILE_NGRAMS");
        prof_ngrams = e != NULL && e[0] == '1';
    }
    if (prof_ngrams && prof_pairs == NULL) prof_pairs = calloc(256 * 256, sizeof *prof_pairs);   /* each thread its own */
    if (prof_ngrams && prof_pairs != NULL && prof_last_op < 256) prof_pairs[prof_last_op * 256 + (op & 0xFF)]++;
    prof_last_op = op & 0xFF;

    prof_stack_t* s = prof_cur;
    size_t depth = vm->depth;
    /* the common case: the same function, at the same depth, of the same VM */
    if (s != NULL && s->vm == (const void*)vm && s->n > 0) {
        prof_frame_t* top = &s->frames[s->n - 1];
        if (top->key == (const void*)fn && top->depth == depth) {
            prof_nodes[top->node].instrs++;
            return;
        }
    }
    uint64_t now = prof_clock();
    prof_charge(now);
    if (s == NULL || s->vm != (const void*)vm) {
        s = prof_stack_of(vm);
        if (s == NULL) return;
        prof_cur = s;
    }
    if (s->n == 0 && depth > 0) {
        /* a stack dropped when a window opened: rebuilt from the VM's calls, its callers first */
        for (size_t i = 0; i < depth; i++) {
            const kqvm_fn_t* caller = vm->calls[i].fn;
            if (caller == NULL || caller == &vm->root_fn) continue;
            if (!prof_push(s, prof_koloq_fn(vm, caller), caller, i)) return;
        }
    }
    /* Returns and unwinds: the frames above `depth` are gone (a native's or a collection's
     * frame stays: its end hook pops it). */
    while (s->n > 0 && s->frames[s->n - 1].depth != PROF_PSEUDO && s->frames[s->n - 1].depth > depth) prof_pop_to(S, s, s->n - 1, now);
    if (s->n > 0) {
        prof_frame_t* top = &s->frames[s->n - 1];
        if (top->depth == depth && top->key == (const void*)fn) {   /* a return into it */
            prof_nodes[top->node].instrs++;
            return;
        }
        if (top->depth == depth) prof_pop_to(S, s, s->n - 1, now);    /* replaced at its depth: a tail call */
    }
    uint32_t f = prof_koloq_fn(vm, fn);
    if (!prof_push(s, f, fn, depth)) return;
    prof_nodes[s->frames[s->n - 1].node].instrs++;
}

/* A native's or a collection's frame, on the running stack (or the one outside any VM). */
static void prof_push_pseudo(const void* key, const char* name, int kind) {
    if (prof_tls == NULL && !prof_me()) return;
    PROF_STATE;
    if (!prof_tree_init()) return;
    uint64_t now = prof_clock();
    prof_charge(now);
    if (prof_cur == NULL) prof_cur = prof_stack_of(NULL);
    if (prof_cur == NULL) return;
    uint32_t f = prof_fn_of(key, name, kind);
    prof_push(prof_cur, f, key, PROF_PSEUDO);
}

static void prof_pop_pseudo(const void* key) {
    PROF_STATE;
    if (S == NULL) return;
    uint64_t now = prof_clock();
    prof_charge(now);
    prof_stack_t* s = prof_cur;
    if (s == NULL) return;
    /* its frame, and whatever a callback into Koloq left above it */
    for (size_t i = s->n; i > 0; i--) {
        if (s->frames[i - 1].key == key && s->frames[i - 1].depth == PROF_PSEUDO) {
            prof_pop_to(S, s, i - 1, now);
            return;
        }
    }
}

/* ---- Lines (sampled mode) ------------------------------------------------------------------ */

/* Each sample charges the source lines of its stack: the running line its own time (`self`, and
 * `self_nat` with the native or collection it is in), every line of the stack -- each once, a
 * recursion's too -- the inclusive time. One table for the process, under a mutex: a sample is
 * rare (every period), a word's line looked up once (the cache below), so the lock costs
 * nothing a run would see. A word's line comes from its module's DEBUG section (the program's:
 * cpu->debug; a dynamic library's: its program's), the same table a stack trace reads. */
typedef struct prof_line {
    uint32_t file, line;
    uint64_t self_ns, self_nat_ns, incl_ns, samples;
    uint64_t alloc_bytes;                /* the allocation samples whose running line it was */
    uint64_t stamp;                      /* the last sample that charged it inclusive time */
} prof_line_t;

typedef struct prof_pc_line {
    const kqvm_fn_t* fn;
    uint32_t word;                       /* the word's index in the function */
    uint32_t row;                        /* index + 1 into prof_lines; UINT32_MAX: no line */
} prof_pc_line_t;

static pal_mutex_t* prof_lines_mutex;
static char** prof_files;
static char** prof_file_packages;      /* each file's package, "" when its DEBUG section names none */
static uint32_t prof_file_count, prof_file_cap;
static prof_line_t* prof_lines;
static uint32_t prof_line_count, prof_line_cap;
static uint32_t* prof_line_index;        /* open addressing on (file, line): row + 1 */
static uint32_t prof_line_index_cap;
static prof_pc_line_t* prof_pc_lines;    /* open addressing on (fn, word) */
static uint32_t prof_pc_line_cap, prof_pc_line_used;
static uint64_t prof_line_seq;

static uint64_t prof_mix(uint64_t h) {
    h ^= h >> 33; h *= 0xff51afd7ed558ccdull; h ^= h >> 33; h *= 0xc4ceb9fe1a85ec53ull; h ^= h >> 33;
    return h;
}

static char* prof_strdup(const char* s) {
    size_t n = strlen(s);
    char* copy = malloc(n + 1);
    if (copy != NULL) memcpy(copy, s, n + 1);
    return copy;
}

/* A file by its path and its unit's package (two packages may both have a `main.kq`). */
static uint32_t prof_file_of(const char* path, const char* package) {
    for (uint32_t i = 0; i < prof_file_count; i++) {   /* a program has a few hundred files at most */
        if (strcmp(prof_files[i], path) == 0 && strcmp(prof_file_packages[i], package) == 0) return i;
    }
    if (prof_file_count == prof_file_cap) {
        uint32_t cap = prof_file_cap == 0 ? 64 : prof_file_cap * 2;
        char** a = realloc(prof_files, cap * sizeof *a);
        if (a == NULL) return UINT32_MAX;
        prof_files = a;
        char** b = realloc(prof_file_packages, cap * sizeof *b);
        if (b == NULL) return UINT32_MAX;
        prof_file_packages = b;
        prof_file_cap = cap;
    }
    char* p = prof_strdup(path);         /* a library's strings go when it is unloaded */
    char* k = prof_strdup(package);
    if (p == NULL || k == NULL) {
        free(p);
        free(k);
        return UINT32_MAX;
    }
    prof_files[prof_file_count] = p;
    prof_file_packages[prof_file_count] = k;
    return prof_file_count++;
}

/* The line entry covering word `offset` of `d` (debuginfo.c's lookup, with its file index):
 * NULL when there is none. */
static const kqvm_debug_line_t* prof_debug_entry(const kqvm_debug_t* d, uint32_t offset) {
    if (d == NULL || d->line_count == 0) return NULL;
    uint32_t lo = 0, hi = d->line_count, best = d->line_count;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2u;
        if (d->lines[mid].offset <= offset) {
            best = mid;
            lo = mid + 1u;
        } else {
            hi = mid;
        }
    }
    return best < d->line_count ? &d->lines[best] : NULL;
}

/* The row of (file, line), made on its first sample; UINT32_MAX when out of memory. */
static uint32_t prof_line_row(uint32_t file, uint32_t line) {
    if (prof_line_count * 2 >= prof_line_index_cap) {
        uint32_t cap = prof_line_index_cap == 0 ? 4096 : prof_line_index_cap * 2;
        uint32_t* idx = calloc(cap, sizeof *idx);
        if (idx == NULL) return UINT32_MAX;
        for (uint32_t i = 0; i < prof_line_count; i++) {
            uint32_t h = (uint32_t)prof_mix(((uint64_t)prof_lines[i].file << 32) | prof_lines[i].line) & (cap - 1);
            while (idx[h] != 0) h = (h + 1) & (cap - 1);
            idx[h] = i + 1;
        }
        free(prof_line_index);
        prof_line_index = idx;
        prof_line_index_cap = cap;
    }
    uint32_t h = (uint32_t)prof_mix(((uint64_t)file << 32) | line) & (prof_line_index_cap - 1);
    while (prof_line_index[h] != 0) {
        const prof_line_t* r = &prof_lines[prof_line_index[h] - 1];
        if (r->file == file && r->line == line) return prof_line_index[h] - 1;
        h = (h + 1) & (prof_line_index_cap - 1);
    }
    if (prof_line_count == prof_line_cap) {
        uint32_t cap = prof_line_cap == 0 ? 2048 : prof_line_cap * 2;
        prof_line_t* a = realloc(prof_lines, cap * sizeof *a);
        if (a == NULL) return UINT32_MAX;
        prof_lines = a;
        prof_line_cap = cap;
    }
    prof_line_t* r = &prof_lines[prof_line_count];
    memset(r, 0, sizeof *r);
    r->file = file;
    r->line = line;
    prof_line_index[h] = prof_line_count + 1;
    return prof_line_count++;
}

/* The DEBUG section of `fn`'s module, NULL when it has none. */
static const kqvm_debug_t* prof_debug_of(const kqvm_vm_t* vm, const kqvm_fn_t* fn) {
    const kqvm_prog_t* module = fn->module != NULL ? fn->module : vm->prog;
    if (module == NULL) return NULL;
    if (module->id == 0) return vm->cpu != NULL ? vm->cpu->debug : NULL;
    /* a dynamic library's program (version 2): a kqvm_program_t around its kqvm_prog_t */
    const kqvm_program_t* p = (const kqvm_program_t*)(const void*)((const char*)module - offsetof(kqvm_program_t, prog));
    return &p->debug;
}

/* The row of the line `pc` is on, `pc` past its instruction as the interpreter leaves it;
 * UINT32_MAX when it has none (no debug information, a word outside the function). */
static uint32_t prof_line_of(const kqvm_vm_t* vm, const kqvm_fn_t* fn, const uint32_t* pc) {
    if (fn == NULL || pc == NULL || fn == &vm->root_fn || pc <= fn->code || pc > fn->code + fn->count) return UINT32_MAX;
    uint32_t word = (uint32_t)(pc - fn->code) - 1u;
    if (prof_pc_line_used * 2 >= prof_pc_line_cap) {
        uint32_t cap = prof_pc_line_cap == 0 ? 8192 : prof_pc_line_cap * 2;
        prof_pc_line_t* t = calloc(cap, sizeof *t);
        if (t == NULL) return UINT32_MAX;
        for (uint32_t i = 0; i < prof_pc_line_cap; i++) {
            if (prof_pc_lines[i].fn == NULL) continue;
            uint32_t h = (uint32_t)prof_mix((uint64_t)(uintptr_t)prof_pc_lines[i].fn ^ ((uint64_t)prof_pc_lines[i].word << 40)) & (cap - 1);
            while (t[h].fn != NULL) h = (h + 1) & (cap - 1);
            t[h] = prof_pc_lines[i];
        }
        free(prof_pc_lines);
        prof_pc_lines = t;
        prof_pc_line_cap = cap;
    }
    uint32_t h = (uint32_t)prof_mix((uint64_t)(uintptr_t)fn ^ ((uint64_t)word << 40)) & (prof_pc_line_cap - 1);
    while (prof_pc_lines[h].fn != NULL) {
        if (prof_pc_lines[h].fn == fn && prof_pc_lines[h].word == word) return prof_pc_lines[h].row;
        h = (h + 1) & (prof_pc_line_cap - 1);
    }
    uint32_t row = UINT32_MAX;
    const kqvm_debug_t* d = prof_debug_of(vm, fn);
    const kqvm_debug_line_t* e = prof_debug_entry(d, fn->start + word);
    /* an entry before the function's start is another function's: the runtime's helpers
     * (__koloq_array_contains...) have no line of their own */
    if (e != NULL && e->offset >= fn->start && e->line > 0 && e->file_index < d->file_count && d->file_path_idx[e->file_index] < d->string_count) {
        uint32_t file = prof_file_of(d->strings[d->file_path_idx[e->file_index]], kqvm_debug_file_package(d, e->file_index));
        if (file != UINT32_MAX) row = prof_line_row(file, e->line);
    }
    prof_pc_lines[h].fn = fn;
    prof_pc_lines[h].word = word;
    prof_pc_lines[h].row = row;
    prof_pc_line_used++;
    return row;
}

/* One sample's lines: the stack of `vm` (its callers at their calls, `fn` at `pc`), `weight` ns;
 * `own` when the running Koloq code is the sample's (not a native or a collection it is in). */
/* `own`: 1 the line's own code ran (self), 0 a native or a collection it called (self+nat),
 * PROF_LINE_WAIT a native it called waited: inclusive time only. */
#define PROF_LINE_WAIT 2
static void prof_sample_lines(const kqvm_vm_t* vm, const kqvm_fn_t* fn, const uint32_t* pc, int own, uint64_t weight) {
    if (prof_lines_mutex == NULL) return;
    pal_mutex_lock(prof_lines_mutex);
    uint64_t seq = ++prof_line_seq;
    uint32_t inner = UINT32_MAX;         /* the innermost caller's line */
    for (size_t i = 0; i < vm->depth; i++) {
        uint32_t r = prof_line_of(vm, vm->calls[i].fn, vm->calls[i].ret_pc);
        if (r != UINT32_MAX) inner = r;
        if (r == UINT32_MAX || prof_lines[r].stamp == seq) continue;
        prof_lines[r].stamp = seq;
        prof_lines[r].incl_ns += weight;
    }
    uint32_t r = prof_line_of(vm, fn, pc);
    if (r != UINT32_MAX) {
        prof_line_t* top = &prof_lines[r];
        if (top->stamp != seq) {
            top->stamp = seq;
            top->incl_ns += weight;
        }
        if (own != PROF_LINE_WAIT) top->self_nat_ns += weight;
        if (own == 1) {
            top->self_ns += weight;
            top->samples++;
        }
    } else if (inner != UINT32_MAX && own != PROF_LINE_WAIT) {
        /* code without a line (a runtime helper): the line that called it ran it */
        prof_lines[inner].self_nat_ns += weight;
    }
    pal_mutex_unlock(prof_lines_mutex);
}

/* ---- Birthplaces (sampled) ----------------------------------------------------------------- */

/* An allocation sample also marks the object it took (KQVM_GC_PROF_SAMPLED in its header) and
 * keeps where it was born: its function and line (a site) and the bytes the sample stands for.
 * A block freed and allocated again gets a fresh header, without the mark: a marked object at
 * the peak's walk is the one the sample took, wherever a compaction moved it
 * (kqvm_profile_moved). The walk then charges each site the samples of its objects still alive:
 * the live bytes born there, estimated as the allocations were. The table is keyed by heap and
 * header; a dead object's entry stays until its block holds another sampled object. Under the
 * heap's mutex. */
typedef struct prof_site {
    const void* fn;                      /* the function's key */
    uint32_t line;                       /* its line row (prof_lines), UINT32_MAX: none */
    char* name;
} prof_site_t;

typedef struct prof_tracked {
    const void* mem;                     /* NULL: empty; (void*)1: a slot freed by a move */
    uint64_t header;
    uint64_t weight;
    uint32_t site;
} prof_tracked_t;

typedef struct prof_site_row {
    uint32_t site;
    uint64_t bytes, objects;
} prof_site_row_t;

#define PROF_TRACKED_GONE ((const void*)1)

static pal_mutex_t* prof_heap_mutex;    /* the heap section's (below) */

static prof_site_t* prof_sites;
static uint32_t prof_site_count, prof_site_cap;
static uint32_t* prof_site_index;        /* open addressing on (fn, line): site + 1 */
static uint32_t prof_site_index_cap;
static prof_tracked_t* prof_tracked;
static size_t prof_tracked_cap, prof_tracked_used;   /* used: slots taken, the freed ones too */
static prof_site_row_t* prof_peak_sites;              /* the peak's live samples by site */
static size_t prof_peak_site_count;

static uint64_t prof_site_hash(const void* fn, uint32_t line) {
    return prof_mix((uint64_t)(uintptr_t)fn ^ ((uint64_t)line << 44));
}

/* The site of (`fn`, `line`), named `name` the first time; UINT32_MAX when out of memory. Under
 * the lines' mutex (the allocation sample holds it). */
static uint32_t prof_site_of(const void* fn, uint32_t line, const char* name) {
    if (prof_site_count * 2 >= prof_site_index_cap) {
        uint32_t cap = prof_site_index_cap == 0 ? 1024 : prof_site_index_cap * 2;
        uint32_t* idx = calloc(cap, sizeof *idx);
        if (idx == NULL) return UINT32_MAX;
        for (uint32_t i = 0; i < prof_site_count; i++) {
            uint32_t h = (uint32_t)prof_site_hash(prof_sites[i].fn, prof_sites[i].line) & (cap - 1);
            while (idx[h] != 0) h = (h + 1) & (cap - 1);
            idx[h] = i + 1;
        }
        free(prof_site_index);
        prof_site_index = idx;
        prof_site_index_cap = cap;
    }
    uint32_t h = (uint32_t)prof_site_hash(fn, line) & (prof_site_index_cap - 1);
    while (prof_site_index[h] != 0) {
        const prof_site_t* s = &prof_sites[prof_site_index[h] - 1];
        if (s->fn == fn && s->line == line) return prof_site_index[h] - 1;
        h = (h + 1) & (prof_site_index_cap - 1);
    }
    if (prof_site_count == prof_site_cap) {
        uint32_t cap = prof_site_cap == 0 ? 512 : prof_site_cap * 2;
        prof_site_t* a = realloc(prof_sites, cap * sizeof *a);
        if (a == NULL) return UINT32_MAX;
        prof_sites = a;
        prof_site_cap = cap;
    }
    prof_sites[prof_site_count].fn = fn;
    prof_sites[prof_site_count].line = line;
    prof_sites[prof_site_count].name = prof_strdup(name != NULL ? name : "?");
    prof_site_index[h] = prof_site_count + 1;
    return prof_site_count++;
}

static size_t prof_tracked_slot(const void* mem, uint64_t header) {
    return (size_t)prof_mix((uint64_t)(uintptr_t)mem ^ (header << 3)) & (prof_tracked_cap - 1);
}

/* Records (mem, header) -> site, weight; replaces an entry of the same block. */
static void prof_track(const void* mem, uint64_t header, uint32_t site, uint64_t weight) {
    if ((prof_tracked_used + 1) * 2 >= prof_tracked_cap) {
        size_t cap = prof_tracked_cap == 0 ? 4096 : prof_tracked_cap * 2;
        prof_tracked_t* old = prof_tracked;
        size_t old_cap = prof_tracked_cap;
        prof_tracked = calloc(cap, sizeof *prof_tracked);
        if (prof_tracked == NULL) {
            prof_tracked = old;
            return;
        }
        prof_tracked_cap = cap;
        prof_tracked_used = 0;
        for (size_t i = 0; i < old_cap; i++) {
            if (old[i].mem == NULL || old[i].mem == PROF_TRACKED_GONE) continue;
            size_t k = prof_tracked_slot(old[i].mem, old[i].header);
            while (prof_tracked[k].mem != NULL) k = (k + 1) & (cap - 1);
            prof_tracked[k] = old[i];
            prof_tracked_used++;
        }
        free(old);
    }
    size_t k = prof_tracked_slot(mem, header);
    size_t freed = SIZE_MAX;
    while (prof_tracked[k].mem != NULL) {
        if (prof_tracked[k].mem == mem && prof_tracked[k].header == header) break;
        if (prof_tracked[k].mem == PROF_TRACKED_GONE && freed == SIZE_MAX) freed = k;
        k = (k + 1) & (prof_tracked_cap - 1);
    }
    if (prof_tracked[k].mem == NULL) {
        if (freed != SIZE_MAX) {
            k = freed;
        } else {
            prof_tracked_used++;
        }
    }
    prof_tracked[k].mem = mem;
    prof_tracked[k].header = header;
    prof_tracked[k].site = site;
    prof_tracked[k].weight = weight;
}

static prof_tracked_t* prof_tracked_find(const void* mem, uint64_t header) {
    if (prof_tracked_cap == 0) return NULL;
    size_t k = prof_tracked_slot(mem, header);
    while (prof_tracked[k].mem != NULL) {
        if (prof_tracked[k].mem == mem && prof_tracked[k].header == header) return &prof_tracked[k];
        k = (k + 1) & (prof_tracked_cap - 1);
    }
    return NULL;
}

void kqvm_profile_allocated(kqvm_cpu_t* cpu, size_t addr) {
    uint32_t site = cpu->prof_alloc_site - 1;
    uint64_t weight = cpu->prof_alloc_weight;
    cpu->prof_alloc_site = 0;
    if (addr == 0 || cpu->mem == NULL || prof_heap_mutex == NULL || addr < (uint64_t)sizeof(kqvm_obj_header_t)) return;
    uint64_t header = (uint64_t)addr - (uint64_t)sizeof(kqvm_obj_header_t);
    ((kqvm_obj_header_t*)(cpu->mem->buf + header))->gc_survived |= KQVM_GC_PROF_SAMPLED;
    pal_mutex_lock(prof_heap_mutex);
    prof_track(cpu->mem, header, site, weight);
    pal_mutex_unlock(prof_heap_mutex);
}

void kqvm_profile_moved(const struct kqvm_mem* mem, uint64_t old_header, uint64_t new_header) {
    if (old_header == new_header || prof_heap_mutex == NULL) return;
    pal_mutex_lock(prof_heap_mutex);
    prof_tracked_t* t = prof_tracked_find(mem, old_header);
    if (t != NULL) {
        uint32_t site = t->site;
        uint64_t weight = t->weight;
        t->mem = PROF_TRACKED_GONE;
        prof_track(mem, new_header, site, weight);
    }
    pal_mutex_unlock(prof_heap_mutex);
}

static int prof_site_row_cmp(const void* a, const void* b) {
    const prof_site_row_t* x = a;
    const prof_site_row_t* y = b;
    return x->bytes < y->bytes ? 1 : x->bytes > y->bytes ? -1 : 0;
}

/* ---- The heap (both modes) ----------------------------------------------------------------- */

/* After each collection, a point of the heap's curve: when, on which thread, which heap (each
 * actor has its own), the kind, the live payload bytes (allocated less freed, gc stats: exact
 * after a collection of every generation, an upper bound after a younger one) and the heap's
 * high-water mark. After a collection of every generation (old, full) whose live bytes pass
 * the peak so far, the heap is walked and its objects counted by type: the peak's contents.
 * One table for the process, under a mutex: collections are rare next to instructions. */
typedef struct prof_heap_point {
    uint64_t t_ns, live, used;
    int32_t thread;
    uint32_t heap;
    uint8_t kind;
} prof_heap_point_t;

typedef struct prof_type_row {
    uint32_t type;
    uint64_t objects, bytes;
    char* name;
} prof_type_row_t;

static pal_mutex_t* prof_heap_mutex;
static prof_heap_point_t* prof_heap_points;
static size_t prof_heap_point_count, prof_heap_point_cap;
static const void** prof_heap_keys;      /* a heap's id: its index here (linear: a run has few heaps that collect) */
static uint32_t prof_heap_key_count, prof_heap_key_cap;
static struct {
    uint64_t t_ns, live;
    int32_t thread;
    uint32_t heap;
    prof_type_row_t* types;
    size_t type_count;
} prof_heap_peak;

static uint32_t prof_heap_id(const void* mem) {
    for (uint32_t i = prof_heap_key_count; i > 0; i--) {   /* the newest first: an actor collects in bursts */
        if (prof_heap_keys[i - 1] == mem) return i - 1;
    }
    if (prof_heap_key_count == prof_heap_key_cap) {
        uint32_t cap = prof_heap_key_cap == 0 ? 64 : prof_heap_key_cap * 2;
        const void** a = realloc(prof_heap_keys, cap * sizeof *a);
        if (a == NULL) return UINT32_MAX;
        prof_heap_keys = a;
        prof_heap_key_cap = cap;
    }
    prof_heap_keys[prof_heap_key_count] = mem;
    return prof_heap_key_count++;
}

/* The key of a census row for the element buffer of an array whose elements are of a user type
 * (a struct, a variant...): that buffer carries the element's type id, as one object of that
 * type would, and is told apart by this bit (type ids stay under KQVM_TYPE_TABLE_MAX). */
#define PROF_BUFFER_KEY 0x80000000u

/* A heap block's type, named: a class, a struct, an array or a map by its RTTI name; a string's
 * bytes; a buffer of elements by their type. */
static void prof_type_name(const kqvm_rtti_table_t* rtti, uint32_t type, char* out, size_t cap) {
    static const char* const prim[] = {"int8", "int16", "int32", "int64", "uint8", "uint16", "uint32", "uint64",
                                       "float32", "float64", "bool", "char", "string", "string", "pool", "address",
                                       "wchar", "actor ref", "future", "interior", "object"};
    if (type & PROF_BUFFER_KEY) {
        char elem[140];
        prof_type_name(rtti, type & ~PROF_BUFFER_KEY, elem, sizeof elem);
        snprintf(out, cap, "[%s buffer]", elem);
        return;
    }
    if (type == KQVM_TYPE_STR_VALUE) {
        snprintf(out, cap, "[string]");
        return;
    }
    if (type < sizeof prim / sizeof prim[0]) {
        snprintf(out, cap, "[%s buffer]", prim[type]);
        return;
    }
    const kqvm_type_desc_t* d = rtti != NULL && type >= KQVM_USER_TYPE_ID_START ? kqvm_rtti_get(rtti, (kqvm_type_id_t)type) : NULL;
    const char* written = kqvm_rtti_written_name(rtti, d);   /* the name the source writes, when the binary gives it */
    const char* n = d == NULL ? NULL : written != NULL ? written : kqvm_rtti_string(rtti, d->name_idx);
    if (d != NULL && d->kind == KQVM_TDK_ARRAY) {
        /* an array's header, named by its element type (its RTTI name is "array#<n>") */
        char elem[128];
        if (d->element_type_id < sizeof prim / sizeof prim[0]) {
            snprintf(elem, sizeof elem, "%s", prim[d->element_type_id]);
        } else {
            const kqvm_type_desc_t* e = kqvm_rtti_get(rtti, d->element_type_id);
            const char* en = e != NULL ? kqvm_rtti_string(rtti, e->name_idx) : NULL;
            snprintf(elem, sizeof elem, "%s", en != NULL && en[0] != '\0' && (e == NULL || e->kind != KQVM_TDK_ARRAY) ? en : "array");
        }
        snprintf(out, cap, "array<%s>", elem);
    } else if (d != NULL && d->kind == KQVM_TDK_ENUM) {
        snprintf(out, cap, "[%s buffer]", n != NULL ? n : "enum");   /* an enum is no object: an array's elements */
    } else if (n != NULL && n[0] != '\0') {
        snprintf(out, cap, "%s", n);
    } else {
        snprintf(out, cap, "[type %u]", type);
    }
}

static int prof_offset_cmp(const void* a, const void* b) {
    uint64_t x = *(const uint64_t*)a;
    uint64_t y = *(const uint64_t*)b;
    return x < y ? -1 : x > y ? 1 : 0;
}

/* The headers (block offsets) of the element buffers that the live arrays of `mem` hold in a
 * block of their own, sorted; their count in `*count`. NULL when there is none, or no memory. */
static uint64_t* prof_array_buffers(const kqvm_cpu_t* cpu, const kqvm_mem_t* mem, size_t* count) {
    size_t cap = 0, n = 0;
    uint64_t* list = NULL;
    size_t cursor = mem->heap_base, end = mem->heap_base + mem->heap_used;
    while (cursor < end) {
        const kqvm_obj_header_t* h = (const kqvm_obj_header_t*)(mem->buf + cursor);
        if (h->block_size == 0 || cursor + h->block_size > end) break;
        size_t at = cursor;
        cursor += h->block_size;
        if (h->type_id == KQVM_HEAP_FREE_TYPE_ID || h->type_id < KQVM_USER_TYPE_ID_START) continue;
        const kqvm_type_desc_t* d = kqvm_rtti_get_true(cpu->rtti, (kqvm_type_id_t)h->type_id);
        if (d == NULL || d->kind != KQVM_TDK_ARRAY) continue;
        uint64_t payload = at + sizeof(kqvm_obj_header_t);
        kqvm_array_header_view_t view;
        if (!kqvm_rtti_array_read_header(cpu->rtti, mem->buf, payload, &view) || !view.is_indirect ||
            view.elements_off == payload + KQVM_ARR_INDIRECT_HEADER_SIZE ||
            view.elements_off < mem->heap_base + sizeof(kqvm_obj_header_t) || view.elements_off >= end) {
            continue;
        }
        if (n == cap) {
            size_t ncap = cap == 0 ? 64 : cap * 2;
            uint64_t* l = realloc(list, ncap * sizeof *l);
            if (l == NULL) break;
            list = l;
            cap = ncap;
        }
        list[n++] = view.elements_off - sizeof(kqvm_obj_header_t);
    }
    if (n > 1) qsort(list, n, sizeof *list, prof_offset_cmp);
    *count = n;
    return list;
}

static int prof_type_row_cmp(const void* a, const void* b) {
    const prof_type_row_t* x = a;
    const prof_type_row_t* y = b;
    return x->bytes < y->bytes ? 1 : x->bytes > y->bytes ? -1 : 0;
}

/* Counts the live objects of `mem` by type: the new peak. */
static void prof_heap_walk(const kqvm_cpu_t* cpu, const kqvm_mem_t* mem) {
    size_t cap = 256, count = 0;
    prof_type_row_t* rows = calloc(cap, sizeof *rows);
    uint32_t* index = calloc(1024, sizeof *index);   /* open addressing on the type: row + 1 */
    size_t index_cap = 1024;
    if (rows == NULL || index == NULL) {
        free(rows);
        free(index);
        return;
    }
    prof_site_row_t* sites = prof_site_count > 0 ? calloc(prof_site_count, sizeof *sites) : NULL;
    size_t buffer_count = 0;
    uint64_t* buffers = prof_array_buffers(cpu, mem, &buffer_count);
    size_t cursor = mem->heap_base, end = mem->heap_base + mem->heap_used;
    while (cursor < end) {
        const kqvm_obj_header_t* h = (const kqvm_obj_header_t*)(mem->buf + cursor);
        if (h->block_size == 0 || cursor + h->block_size > end) break;
        size_t at = cursor;
        cursor += h->block_size;
        if (h->type_id == KQVM_HEAP_FREE_TYPE_ID) continue;
        /* the row: the block's type, or the buffer of its elements when an array holds it */
        uint32_t key = h->type_id;
        if (buffers != NULL && key >= KQVM_USER_TYPE_ID_START) {
            uint64_t off = at;
            if (bsearch(&off, buffers, buffer_count, sizeof *buffers, prof_offset_cmp) != NULL) key |= PROF_BUFFER_KEY;
        }
        if (sites != NULL && (h->gc_survived & KQVM_GC_PROF_SAMPLED)) {   /* a sampled object alive: its birthplace */
            const prof_tracked_t* t = prof_tracked_find(mem, at);
            if (t != NULL && t->site < prof_site_count) {
                sites[t->site].site = t->site;
                sites[t->site].bytes += t->weight;
                sites[t->site].objects++;
            }
        }
        if (count * 2 >= index_cap) {
            size_t ncap = index_cap * 2;
            uint32_t* n = calloc(ncap, sizeof *n);
            if (n == NULL) break;
            for (size_t i = 0; i < count; i++) {
                size_t k = (size_t)prof_mix(rows[i].type) & (ncap - 1);
                while (n[k] != 0) k = (k + 1) & (ncap - 1);
                n[k] = (uint32_t)i + 1;
            }
            free(index);
            index = n;
            index_cap = ncap;
        }
        size_t k = (size_t)prof_mix(key) & (index_cap - 1);
        while (index[k] != 0 && rows[index[k] - 1].type != key) k = (k + 1) & (index_cap - 1);
        if (index[k] == 0) {
            if (count == cap) {
                prof_type_row_t* r = realloc(rows, cap * 2 * sizeof *r);
                if (r == NULL) break;
                rows = r;
                cap *= 2;
            }
            memset(&rows[count], 0, sizeof rows[count]);
            rows[count].type = key;
            index[k] = (uint32_t)++count;
        }
        prof_type_row_t* r = &rows[index[k] - 1];
        r->objects++;
        r->bytes += h->payload_size;
    }
    free(index);
    free(buffers);
    qsort(rows, count, sizeof *rows, prof_type_row_cmp);
    for (size_t i = 0; i < count; i++) {
        char name[160];
        prof_type_name(cpu->rtti, rows[i].type, name, sizeof name);   /* named now: a library's RTTI may go */
        rows[i].name = prof_strdup(name);
    }
    if (sites != NULL) {                 /* the sites with a live sample, the most bytes first */
        size_t n = 0;
        for (uint32_t i = 0; i < prof_site_count; i++) {
            if (sites[i].objects > 0) sites[n++] = sites[i];
        }
        qsort(sites, n, sizeof *sites, prof_site_row_cmp);
        free(prof_peak_sites);
        prof_peak_sites = sites;
        prof_peak_site_count = n;
    }
    for (size_t i = 0; i < prof_heap_peak.type_count; i++) free(prof_heap_peak.types[i].name);
    free(prof_heap_peak.types);
    prof_heap_peak.types = rows;
    prof_heap_peak.type_count = count;
}

static int prof_heap_force = -1;        /* KQVM_PROFILE_HEAP=1: a full collection at each new peak */
static PROF_TLS int prof_heap_forcing;   /* inside the collection it started */

void kqvm_profile_heap(kqvm_cpu_t* cpu, int kind) {
    if (cpu == NULL || cpu->mem == NULL || prof_heap_mutex == NULL) return;
    if (prof_heap_force < 0) {
        const char* e = getenv("KQVM_PROFILE_HEAP");
        prof_heap_force = e != NULL && strcmp(e, "1") == 0;
    }
    const kqvm_mem_t* mem = cpu->mem;
    uint64_t live = mem->gc.stats.total_allocated >= mem->gc.stats.total_freed
                        ? mem->gc.stats.total_allocated - mem->gc.stats.total_freed : 0;
    uint64_t now = prof_clock();
    PROF_STATE;
    pal_mutex_lock(prof_heap_mutex);
    uint32_t heap = prof_heap_id(mem);
    if (prof_heap_point_count == prof_heap_point_cap) {
        size_t cap = prof_heap_point_cap == 0 ? 1024 : prof_heap_point_cap * 2;
        prof_heap_point_t* a = realloc(prof_heap_points, cap * sizeof *a);
        if (a != NULL) {
            prof_heap_points = a;
            prof_heap_point_cap = cap;
        }
    }
    uint64_t t = prof_start_ns != 0 && now > prof_start_ns ? now - prof_start_ns : 0;
    if (prof_heap_point_count < prof_heap_point_cap) {
        prof_heap_point_t* p = &prof_heap_points[prof_heap_point_count++];
        p->t_ns = t;
        p->live = live;
        p->used = mem->heap_used;
        p->thread = S != NULL ? S->id : -1;
        p->heap = heap;
        p->kind = (uint8_t)kind;
    }
    if ((kind == KQVM_PROFILE_GC_OLD || kind == KQVM_PROFILE_GC_FULL) && live > prof_heap_peak.live) {
        prof_heap_walk(cpu, mem);
        prof_heap_peak.t_ns = t;
        prof_heap_peak.live = live;
        prof_heap_peak.thread = S != NULL ? S->id : -1;
        prof_heap_peak.heap = heap;
    }
    pal_mutex_unlock(prof_heap_mutex);
    /* KQVM_PROFILE_HEAP=1: a younger collection that passed the last peak by a quarter (or the
     * first): the profiler collects every generation now, so that the walk above counts only
     * what lives -- the run's time includes these collections, said so in the spec */
    int force = prof_heap_force && !prof_heap_forcing && kind != KQVM_PROFILE_GC_OLD && kind != KQVM_PROFILE_GC_FULL &&
                kind != KQVM_PROFILE_GC_COMPACT && live > prof_heap_peak.live + prof_heap_peak.live / 4;
    if (force) {
        prof_heap_forcing = 1;
        kqvm_gc_collect_all(cpu);
        prof_heap_forcing = 0;
    }
}

/* ---- The frozen region --------------------------------------------------------------------- */

/* What `freeze` copied into the frozen region (frozen.h): its blocks, their objects by type, and
 * the site of each `freeze` -- the function and line that ran it (the line in a sampled profile
 * with debug information). Nothing leaves the region, so these only grow. Under the heap's
 * mutex. */
typedef struct prof_frozen_site {
    uint32_t site;
    uint64_t freezes, bytes, objects;
} prof_frozen_site_t;

static struct {
    uint64_t reserved, used, blocks, bytes;
    prof_type_row_t* types;
    size_t type_count, type_cap;
    prof_frozen_site_t* sites;
    size_t site_count, site_cap;
} prof_frozen;

void kqvm_profile_frozen(kqvm_cpu_t* cpu, uint64_t start, uint64_t size) {
    if (cpu == NULL || cpu->mem == NULL || cpu->mem->globals == NULL || prof_heap_mutex == NULL) return;
    kqvm_frozen_region_t* region = cpu->mem->globals->frozen;
    if (region == NULL) return;
    const kqvm_vm_t* vm = (const kqvm_vm_t*)cpu->vm;
    /* the site: the Koloq function that ran `freeze`, past the runtime's helpers */
    const kqvm_fn_t* fn = vm != NULL ? vm->fn : NULL;
    const uint32_t* pc = vm != NULL ? vm->pc : NULL;
    for (size_t i = vm != NULL ? vm->depth : 0; i > 0 && (fn == NULL || prof_koloq_name(vm, fn) == NULL); i--) {
        fn = vm->calls[i - 1].fn;
        pc = vm->calls[i - 1].ret_pc;
    }
    const char* name = prof_koloq_name(vm, fn);
    uint32_t site = UINT32_MAX;
    if (prof_lines_mutex != NULL) {      /* sampled: the line too, as an allocation sample's */
        pal_mutex_lock(prof_lines_mutex);
        uint32_t r = prof_line_of(vm, fn, pc);
        site = prof_site_of(fn, r, name != NULL ? name : "?");
        pal_mutex_unlock(prof_lines_mutex);
    }
    pal_mutex_lock(region->mutex);
    uint64_t reserved = region->size, used = region->used, blocks = region->block_count;
    pal_mutex_unlock(region->mutex);
    pal_mutex_lock(prof_heap_mutex);
    if (site == UINT32_MAX && prof_lines_mutex == NULL) site = prof_site_of(fn, UINT32_MAX, name != NULL ? name : "?");
    prof_frozen.reserved = reserved;
    if (used > prof_frozen.used) prof_frozen.used = used;
    if (blocks > prof_frozen.blocks) prof_frozen.blocks = blocks;
    /* the block's objects, laid from its start; the pages' rest is zero */
    uint64_t bytes = 0, objects = 0;
    size_t cursor = (size_t)start, end = (size_t)(start + size);
    while (cursor < end) {
        const kqvm_obj_header_t* h = (const kqvm_obj_header_t*)(region->buf + cursor);
        if (h->block_size == 0 || cursor + h->block_size > end) break;
        cursor += h->block_size;
        if (h->type_id == KQVM_HEAP_FREE_TYPE_ID) continue;
        bytes += h->payload_size;
        objects++;
        size_t k = 0;
        while (k < prof_frozen.type_count && prof_frozen.types[k].type != h->type_id) k++;
        if (k == prof_frozen.type_count) {
            if (prof_frozen.type_count == prof_frozen.type_cap) {
                size_t cap = prof_frozen.type_cap == 0 ? 16 : prof_frozen.type_cap * 2;
                prof_type_row_t* a = realloc(prof_frozen.types, cap * sizeof *a);
                if (a == NULL) continue;
                prof_frozen.types = a;
                prof_frozen.type_cap = cap;
            }
            char tname[160];
            prof_type_name(cpu->rtti, h->type_id, tname, sizeof tname);   /* named now: a library's RTTI may go */
            memset(&prof_frozen.types[k], 0, sizeof prof_frozen.types[k]);
            prof_frozen.types[k].type = h->type_id;
            prof_frozen.types[k].name = prof_strdup(tname);
            prof_frozen.type_count++;
        }
        prof_frozen.types[k].objects++;
        prof_frozen.types[k].bytes += h->payload_size;
    }
    prof_frozen.bytes += bytes;
    if (site != UINT32_MAX) {
        size_t k = 0;
        while (k < prof_frozen.site_count && prof_frozen.sites[k].site != site) k++;
        if (k == prof_frozen.site_count && prof_frozen.site_count == prof_frozen.site_cap) {
            size_t cap = prof_frozen.site_cap == 0 ? 16 : prof_frozen.site_cap * 2;
            prof_frozen_site_t* a = realloc(prof_frozen.sites, cap * sizeof *a);
            if (a != NULL) {
                prof_frozen.sites = a;
                prof_frozen.site_cap = cap;
            }
        }
        if (k < prof_frozen.site_cap) {
            if (k == prof_frozen.site_count) {
                memset(&prof_frozen.sites[k], 0, sizeof prof_frozen.sites[k]);
                prof_frozen.sites[k].site = site;
                prof_frozen.site_count++;
            }
            prof_frozen.sites[k].freezes++;
            prof_frozen.sites[k].bytes += bytes;
            prof_frozen.sites[k].objects += objects;
        }
    }
    pal_mutex_unlock(prof_heap_mutex);
}

static int prof_frozen_site_cmp(const void* a, const void* b) {
    const prof_frozen_site_t* x = a;
    const prof_frozen_site_t* y = b;
    return x->bytes < y->bytes ? 1 : x->bytes > y->bytes ? -1 : 0;
}

/* ---- Sampling ------------------------------------------------------------------------------ */

static uint64_t prof_native_begin_instrumented(uint32_t native_id);
static void prof_native_end_instrumented(uint32_t native_id, uint64_t began);

/* The VM's real stack (its callers in vm->calls[], then `fn`), and a native's or a collection's
 * frame above it when `key` is given, charged `weight` ns: one sample. */
static uint32_t prof_stack_node(prof_state_t* S, const kqvm_vm_t* vm, const kqvm_fn_t* fn, const void* key, const char* name,
                                 int kind) {
    if (!prof_tree_init()) return 0;
    (void)S;                             /* the tree is the calling thread's: prof_tls */
    uint32_t node = 0;
    for (size_t i = 0; i < vm->depth; i++) {
        const kqvm_fn_t* f = vm->calls[i].fn;
        if (f == NULL || f == &vm->root_fn) continue;
        node = prof_child(node, prof_koloq_fn(vm, f));
        if (node == 0) return 0;
    }
    if (fn != NULL && fn != &vm->root_fn) {
        node = prof_child(node, prof_koloq_fn(vm, fn));
        if (node == 0) return 0;
    }
    if (key != NULL) {
        node = prof_child(node, prof_fn_of(key, name, kind));
        if (node == 0) return 0;
    }
    return node;
}

static void prof_sample(prof_state_t* S, const kqvm_vm_t* vm, const kqvm_fn_t* fn, const uint32_t* pc, const void* key, const char* name,
                        int kind, uint64_t weight) {
    prof_sample_lines(vm, fn, pc, key == NULL, weight);
    uint32_t node = prof_stack_node(S, vm, fn, key, name, kind);
    if (node == 0) return;
    prof_nodes[node].self_ns += weight;
    prof_nodes[node].calls++;            /* in sampled mode: the node's samples */
}

uint32_t kqvm_profile_tick(const kqvm_vm_t* vm, const kqvm_fn_t* fn, const uint32_t* pc, unsigned op) {
    if (!kqvm_profile_sampled) {
        kqvm_profile_op(vm, fn, op);      /* instrumented: every instruction */
        return 1;
    }
    PROF_STATE;
    if (S == NULL) {
        if (!prof_me()) return PROF_TICK_INSTRUCTIONS;
        S = prof_tls;
    }
    if (!prof_live(S)) return PROF_TICK_INSTRUCTIONS;
    S->last_vm = vm;
    uint64_t now = prof_clock();
    if (prof_since == 0 || now < prof_since) {
        prof_since = now;                /* the thread starts running (or again, after a wait) */
        S->cpu_since = S->cpu_ns != 0 ? S->cpu_ns : prof_thread_cpu_ns();   /* read at its last run's end */
        return PROF_TICK_INSTRUCTIONS;
    }
    if (now - prof_since >= prof_period_ns) {
        prof_sample(S, vm, fn, pc, NULL, NULL, PROF_KOLOQ, now - prof_since);
        prof_since = now;
        S->cpu_since = prof_thread_cpu_ns();   /* about 0.1 us a sample: 0.02 % at 500 us */
    }
    return PROF_TICK_INSTRUCTIONS;
}

/* A native or a collection ends, sampled mode (it began at `began`): when a period has passed
 * since the last sample, one sample of what ran at the moment the period ended -- the native
 * (or collection) if it had begun by then, its caller otherwise. A native's end is a check point
 * far more frequent than the interpreter's tick: crediting it with the whole interval made a
 * native of 3 M short calls 4 times its instrumented share on kqc (2026-11-07). */
static void prof_sample_pseudo(const kqvm_vm_t* vm, const void* key, const char* name, int kind, uint32_t native_id,
                               uint64_t began) {
    PROF_STATE;
    if (S == NULL || vm == NULL) return;
    uint64_t now = prof_clock();
    if (prof_since == 0 || now < prof_since || now - prof_since < prof_period_ns) return;
    uint64_t weight = now - prof_since;
    uint64_t caller = 0;
    if (began > prof_since + prof_period_ns && began <= now) {
        /* it began after the period ended: its caller ran then, and until it began; the rest
         * is its own (the caller credited the whole interval made a long native look like
         * the line that called it) */
        caller = began - prof_since;
        prof_sample(S, vm, vm->fn, vm->pc, NULL, NULL, PROF_KOLOQ, caller);
        weight = now - began;
    }
    /* The thread's CPU time over the interval: what it did not spend working, it spent
     * waiting -- a sleep, an await, a read. The caller's part ran the interpreter: CPU time. */
    uint64_t cpu_now = prof_thread_cpu_ns();
    uint64_t cpu = cpu_now > S->cpu_since ? cpu_now - S->cpu_since : 0;
    prof_since = now;
    S->cpu_since = cpu_now;
    if (weight == 0) return;
    if (kind != PROF_NATIVE) {
        prof_sample(S, vm, vm->fn, vm->pc, key, name, kind, weight);
        return;
    }
    uint64_t work = cpu > caller ? cpu - caller : 0;
    if (work > weight) work = weight;
    uint64_t wait = weight - work;
    if (wait < prof_period_ns) {         /* less than a period: the clocks' noise, or a preemption */
        work = weight;
        wait = 0;
    }
    char native_name[24];                /* named only when sampled: not on every native call */
    snprintf(native_name, sizeof native_name, "[native 0x%04X]", (unsigned)(native_id & 0xFFFF));
    if (work > 0) prof_sample(S, vm, vm->fn, vm->pc, key, native_name, PROF_NATIVE, work);
    if (wait > 0) {
        /* the waiting part: a child of the native's node, out of the lines' self+nat time */
        char wait_name[24];
        snprintf(wait_name, sizeof wait_name, "[wait 0x%04X]", (unsigned)(native_id & 0xFFFF));
        prof_sample_lines(vm, vm->fn, vm->pc, PROF_LINE_WAIT, wait);
        uint32_t node = prof_stack_node(S, vm, vm->fn, key, native_name, PROF_NATIVE);
        if (node != 0) node = prof_child(node, prof_fn_of(&prof_wait_keys[native_id & 0xFFFF], wait_name, PROF_WAIT));
        if (node != 0) {
            prof_nodes[node].self_ns += wait;
            prof_nodes[node].calls++;
        }
    }
    prof_native_ns[native_id & 0xFFFF] += weight;
}

uint64_t kqvm_profile_native_begin(const kqvm_vm_t* vm, uint32_t native_id) {
    if (!prof_live(prof_tls)) return 0;   /* paused: its end counts nothing either */
    if (kqvm_profile_sampled) {
        (void)vm;
        return prof_clock();
    }
    return prof_native_begin_instrumented(native_id);
}

void kqvm_profile_native_end(const kqvm_vm_t* vm, uint32_t native_id, uint64_t began) {
    if (began == 0 || !prof_live(prof_tls)) return;
    if (kqvm_profile_sampled) {
        PROF_STATE;
        if (S == NULL) return;
        prof_native_calls[native_id & 0xFFFF]++;
        prof_sample_pseudo(vm, &prof_native_keys[native_id & 0xFFFF], NULL, PROF_NATIVE, native_id, began);
        return;
    }
    prof_native_end_instrumented(native_id, began);
}

/* The VM's own wait for a reply, outside a native: its frame's key (no native id). */
static char prof_reply_wait_key;
static const char prof_reply_wait_name[] = "[wait reply]";

uint64_t kqvm_profile_wait_begin(void) {
    if (!prof_live(prof_tls)) return 0;   /* paused: its end counts nothing either */
    if (kqvm_profile_sampled) return prof_clock();
    prof_push_pseudo(&prof_reply_wait_key, prof_reply_wait_name, PROF_WAIT);
    return 1;
}

void kqvm_profile_wait_end(uint64_t began) {
    if (began == 0 || !prof_live(prof_tls)) return;
    if (!kqvm_profile_sampled) {
        prof_pop_pseudo(&prof_reply_wait_key);
        return;
    }
    PROF_STATE;
    if (S == NULL || S->last_vm == NULL) return;
    const kqvm_vm_t* vm = S->last_vm;
    uint64_t now = prof_clock();
    if (prof_since == 0 || now < prof_since || began > now) return;   /* not running: nobody's */
    /* until the wait began, the function ran; then it waited */
    uint64_t from = began > prof_since ? began : prof_since;
    if (from > prof_since) prof_sample(S, vm, vm->fn, vm->pc, NULL, NULL, PROF_KOLOQ, from - prof_since);
    uint64_t wait = now - from;
    if (wait > 0) {
        prof_sample_lines(vm, vm->fn, vm->pc, PROF_LINE_WAIT, wait);
        uint32_t node = prof_stack_node(S, vm, vm->fn, NULL, NULL, PROF_KOLOQ);
        if (node != 0) node = prof_child(node, prof_fn_of(&prof_reply_wait_key, prof_reply_wait_name, PROF_WAIT));
        if (node != 0) {
            prof_nodes[node].self_ns += wait;
            prof_nodes[node].calls++;
        }
    }
    prof_since = now;
    S->cpu_since = prof_thread_cpu_ns();
}

static uint64_t prof_native_begin_instrumented(uint32_t native_id) {
    char name[24];
    snprintf(name, sizeof name, "[native 0x%04X]", (unsigned)(native_id & 0xFFFF));
    prof_push_pseudo(&prof_native_keys[native_id & 0xFFFF], name, PROF_NATIVE);
    PROF_STATE;
    if (S == NULL) return 0;
    if (prof_cpu_on() && prof_cur != NULL && prof_cur->n > 0) prof_cur->frames[prof_cur->n - 1].cpu_began = prof_thread_cpu_ns();
    return prof_since;
}

static void prof_native_end_instrumented(uint32_t native_id, uint64_t began) {
    PROF_STATE;
    if (S == NULL) return;
    uint64_t cpu_began = 0;
    prof_stack_t* s = prof_cur;
    const void* key = &prof_native_keys[native_id & 0xFFFF];
    for (size_t i = s != NULL ? s->n : 0; i > 0; i--) {
        if (s->frames[i - 1].key == key && s->frames[i - 1].depth == PROF_PSEUDO) {
            cpu_began = s->frames[i - 1].cpu_began;
            break;
        }
    }
    uint64_t cpu_end = cpu_began != 0 ? prof_thread_cpu_ns() : 0;
    prof_pop_pseudo(key);
    prof_native_calls[native_id & 0xFFFF]++;
    prof_native_ns[native_id & 0xFFFF] += prof_elapsed(prof_since, began);
    prof_native_cpu_ns[native_id & 0xFFFF] += prof_elapsed(cpu_end, cpu_began);
}

void kqvm_profile_yield(int finished) {
    PROF_STATE;
    if (S == NULL) return;
    if (!prof_live(S)) return;
    if (kqvm_profile_sampled) {
        prof_since = 0;                  /* the wait until the next run is nobody's */
        S->runs++;
        S->cpu_ns = prof_thread_cpu_ns();
        return;
    }
    uint64_t now = prof_clock();
    prof_charge(now);
    /* a finished message's frames end now, not when the VM next runs (its wait is no span) */
    if (finished && prof_cur != NULL) prof_pop_to(S, prof_cur, 0, now);
    prof_cur = NULL;                     /* until its next instruction, the thread runs nothing */
    S->runs++;
    S->cpu_ns = prof_thread_cpu_ns();
}

static int prof_gc_kind_now = KQVM_PROFILE_GC_FULL;   /* sampling: the collection running (per process) */
static uint64_t prof_gc_began;                       /* sampling: when it began */

void kqvm_profile_gc_begin(int kind) {
    if (!prof_live(prof_tls)) return;
    if (kind < 0 || kind >= KQVM_PROFILE_GC_KINDS) kind = KQVM_PROFILE_GC_FULL;
    if (kqvm_profile_sampled) {
        prof_gc_kind_now = kind;
        prof_gc_began = prof_clock();
        return;
    }
    prof_push_pseudo(&prof_gc_keys[kind], prof_gc_names[kind], PROF_GC);
}

void kqvm_profile_gc_end(void) {
    PROF_STATE;
    if (!prof_live(S)) return;
    if (kqvm_profile_sampled) {
        if (S != NULL) prof_sample_pseudo(S->last_vm, &prof_gc_keys[prof_gc_kind_now], prof_gc_names[prof_gc_kind_now], PROF_GC, 0, prof_gc_began);
        return;
    }
    /* the innermost collection on the stack */
    if (S == NULL) return;
    prof_stack_t* s = prof_cur;
    if (s == NULL) return;
    for (size_t i = s->n; i > 0; i--) {
        const char* k = (const char*)s->frames[i - 1].key;
        if (s->frames[i - 1].depth == PROF_PSEUDO && k >= prof_gc_keys && k < prof_gc_keys + KQVM_PROFILE_GC_KINDS) {
            prof_pop_pseudo(k);
            return;
        }
    }
}

static uint64_t prof_alloc_interval = 256 * 1024;   /* KQVM_PROFILE_ALLOC_BYTES: bytes between two allocation samples */

/* Sampled: one allocation sample every prof_alloc_interval bytes (a countdown per thread), the
 * running stack charged the interval -- the bytes it stands for -- and an estimate of the
 * allocations (the interval over this allocation's size); an allocation larger than the
 * interval is its own weight. The line that ran it is charged the bytes too. The VM synced its
 * frames before allocating (a collection may run), so its stack is current. */
static void prof_alloc_sample(prof_state_t* S, kqvm_cpu_t* cpu, size_t bytes) {
    const kqvm_vm_t* vm = cpu != NULL ? (const kqvm_vm_t*)cpu->vm : NULL;
    if (vm == NULL || vm->fn == NULL) return;
    uint64_t weight = bytes > prof_alloc_interval ? bytes : prof_alloc_interval;
    uint32_t node = prof_stack_node(S, vm, vm->fn, NULL, NULL, PROF_KOLOQ);
    if (node != 0) {
        prof_nodes[node].allocs += bytes > 0 ? (weight + bytes - 1) / bytes : 1;
        prof_nodes[node].alloc_bytes += weight;
    }
    if (prof_lines_mutex == NULL) return;
    pal_mutex_lock(prof_lines_mutex);
    uint32_t r = prof_line_of(vm, vm->fn, vm->pc);
    const kqvm_fn_t* born_in = vm->fn;
    if (r == UINT32_MAX) {               /* a runtime helper: the line that called it */
        for (size_t i = vm->depth; i > 0 && r == UINT32_MAX; i--) {
            r = prof_line_of(vm, vm->calls[i - 1].fn, vm->calls[i - 1].ret_pc);
            if (r != UINT32_MAX) born_in = vm->calls[i - 1].fn;
        }
    }
    if (r != UINT32_MAX) prof_lines[r].alloc_bytes += weight;
    /* the object about to be allocated: its birthplace (KQVM_PROFILE_ALLOCATED marks it) */
    uint32_t f = born_in != &vm->root_fn ? prof_koloq_fn(vm, born_in) : UINT32_MAX;
    uint32_t site = prof_site_of(born_in, r, f != UINT32_MAX && f < prof_fn_count ? prof_fns[f].name : "?");
    if (site != UINT32_MAX) {
        cpu->prof_alloc_site = site + 1;
        cpu->prof_alloc_weight = weight;
    }
    pal_mutex_unlock(prof_lines_mutex);
}

void kqvm_profile_alloc(kqvm_cpu_t* cpu, size_t bytes) {
    PROF_STATE;
    if (!prof_live(S)) return;
    if (kqvm_profile_sampled) {           /* the CPU's countdown ran out (KQVM_PROFILE_ALLOC) */
        if (cpu == NULL) return;
        int first = cpu->prof_alloc_left == 0;
        /* the next interval drawn in [interval / 2, interval * 3 / 2): a fixed one aliases with a
         * loop's allocations -- shapes' sampled 539 of one type for 8 of another allocated as
         * often. Its mean is the interval, which each sample stands for. */
        uint64_t r = prof_mix((uint64_t)(uintptr_t)cpu ^ (cpu->prof_alloc_seed += 0x9E3779B97F4A7C15ull));
        cpu->prof_alloc_left = prof_alloc_interval / 2 + r % (prof_alloc_interval > 0 ? prof_alloc_interval : 1);
        if (first) return;               /* a new CPU starts counting: no sample yet */
        if (S == NULL) {
            if (!prof_me()) return;
            S = prof_tls;
        }
        prof_alloc_sample(S, cpu, bytes);
        return;
    }
    if (S != NULL && prof_cur != NULL && prof_cur->n > 0) {
        prof_node_t* n = &prof_nodes[prof_cur->frames[prof_cur->n - 1].node];
        n->allocs++;
        n->alloc_bytes += bytes;
    }
}

/* ---- Asked to end: the profile written all the same ------------------------------------------
 *
 * A node stopped by SIGTERM (CTRL_BREAK on Windows) after its time still writes its profile: the
 * counting paused, the hooks under way given a moment to end, the profile written, the process
 * ended with 143 (128 + SIGTERM). A program that handles the signal itself (`os.signal`) takes
 * it over. */
static void prof_end_requested(void) {
    kqvm_profile_pause();
    pal_sleep_ms(20);
    kqvm_profile_dump();
    kqvm_io_flush_outputs();
    pal_process_exit_now(143);
}

#if defined(_WIN32)
static BOOL WINAPI prof_on_console(DWORD event) {
    if (event != CTRL_BREAK_EVENT) return FALSE;
    prof_end_requested();   /* Windows runs the handler on a thread of its own */
    return TRUE;
}

void kqvm_profile_watch_end(void) {
    (void)SetConsoleCtrlHandler(prof_on_console, TRUE);
}
#else
static int prof_term_pipe[2] = {-1, -1};

static void prof_on_term(int sig) {
    (void)sig;
    char b = 1;
    if (write(prof_term_pipe[1], &b, 1) < 0) return;   /* async-signal-safe: the waiter does the rest */
}

static void prof_term_waiter(void* arg) {
    (void)arg;
    char b;
    while (read(prof_term_pipe[0], &b, 1) != 1) {
    }
    prof_end_requested();
}

void kqvm_profile_watch_end(void) {
    if (pipe(prof_term_pipe) != 0) return;
    if (!pal_thread_create_detached(prof_term_waiter, NULL)) return;
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = prof_on_term;
    sigemptyset(&sa.sa_mask);
    (void)sigaction(SIGTERM, &sa, NULL);
}
#endif

void kqvm_profile_set_program(const char* path) {
    prof_program = path != NULL ? path : "";
    prof_start_ns = prof_clock();
    /* KQVM_PROFILE_START=paused: nothing counted until kqvm_profile_resume (a window) */
    if (prof_window_mutex == NULL) prof_window_mutex = pal_mutex_create();
    prof_window_since = prof_start_ns;
    const char* start = getenv("KQVM_PROFILE_START");
    if (start != NULL && strcmp(start, "paused") == 0) kqvm_profile_pause();
    const char* mode = getenv("KQVM_PROFILE_MODE");
    kqvm_profile_sampled = mode != NULL && strcmp(mode, "sampled") == 0;
    if (kqvm_profile_sampled && prof_lines_mutex == NULL) prof_lines_mutex = pal_mutex_create();
    if (prof_heap_mutex == NULL) prof_heap_mutex = pal_mutex_create();
    const char* period = getenv("KQVM_PROFILE_PERIOD_US");
    if (period != NULL && period[0] != '\0') {
        long long us = strtoll(period, NULL, 10);
        if (us >= 10) prof_period_ns = (uint64_t)us * 1000;   /* under 10 us the clock reads cost more than they show */
    }
    const char* ab = getenv("KQVM_PROFILE_ALLOC_BYTES");
    if (ab != NULL && ab[0] != '\0') {
        long long n = strtoll(ab, NULL, 10);
        if (n >= 1024) prof_alloc_interval = (uint64_t)n;
    }
}

/* ---- The report ---------------------------------------------------------------------------- */

static int prof_by_incl(const void* a, const void* b) {
    const prof_fn_t* x = *(prof_fn_t* const*)a;
    const prof_fn_t* y = *(prof_fn_t* const*)b;
    return x->incl_ns < y->incl_ns ? 1 : x->incl_ns > y->incl_ns ? -1 : 0;
}

static int prof_by_self(const void* a, const void* b) {
    const prof_fn_t* x = *(prof_fn_t* const*)a;
    const prof_fn_t* y = *(prof_fn_t* const*)b;
    return x->self_ns < y->self_ns ? 1 : x->self_ns > y->self_ns ? -1 : 0;
}

static int prof_by_instrs(const void* a, const void* b) {
    const prof_fn_t* x = *(prof_fn_t* const*)a;
    const prof_fn_t* y = *(prof_fn_t* const*)b;
    return x->instrs < y->instrs ? 1 : x->instrs > y->instrs ? -1 : 0;
}

static int prof_by_rel(const void* a, const void* b) {
    const prof_fn_t* x = *(prof_fn_t* const*)a;
    const prof_fn_t* y = *(prof_fn_t* const*)b;
    return x->rel_ns < y->rel_ns ? 1 : x->rel_ns > y->rel_ns ? -1 : 0;
}

/* `name` is `target`, or `target` and the suffix the compiler gives a module's symbols
 * (`work_s70bcb78fcd`): KQVM_PROFILE_CALLERS=work finds it. */
static int prof_name_is(const char* name, const char* target) {
    size_t n = strlen(target);
    if (strncmp(name, target, n) != 0) return 0;
    if (name[n] == '\0') return 1;
    if (name[n] != '_' || name[n + 1] != 's' || name[n + 2] == '\0') return 0;
    for (const char* c = name + n + 2; *c != '\0'; c++) {
        if (!((*c >= '0' && *c <= '9') || (*c >= 'a' && *c <= 'f'))) return 0;
    }
    return 1;
}

static const char* prof_op_name(unsigned op) {
    return kqvm_op_sig[op].valid ? kqvm_op_sig[op].name : "???";
}

static void prof_table(FILE* out, const char* title, prof_fn_t** fns, size_t shown, uint64_t total_ns) {
    fprintf(out, "\n=== %s ===\n", title);
    fprintf(out, "%10s %7s %10s %10s %14s %10s %10s %10s  %s\n", "incl_ms", "share", "self_ms", "self+nat",
            "instructions", "calls", "allocs", "alloc_kb", "function");
    for (size_t i = 0; i < shown; i++) {
        const prof_fn_t* f = fns[i];
        fprintf(out, "%10.1f %6.2f%% %10.1f %10.1f %14llu %10llu %10llu %10llu  %s\n", (double)f->incl_ns / 1e6,
                total_ns ? 100.0 * (double)f->incl_ns / (double)total_ns : 0.0, (double)f->self_ns / 1e6,
                (double)f->self_plus_ns / 1e6, (unsigned long long)f->instrs, (unsigned long long)f->calls,
                (unsigned long long)f->allocs, (unsigned long long)(f->alloc_bytes / 1024), f->name);
    }
}

/* `main;compile;parse_expr`: the node's path from the root, into `buf`. */
static void prof_path(uint32_t node, char* buf, size_t cap) {
    PROF_STATE;
    uint32_t chain[512];
    size_t n = 0;
    for (uint32_t i = node; i != 0 && n < 512; i = prof_nodes[i].parent) chain[n++] = i;
    size_t at = 0;
    buf[0] = '\0';
    for (size_t k = n; k > 0 && at + 1 < cap; k--) {
        int w = snprintf(buf + at, cap - at, "%s%s", k == n ? "" : ";", prof_fns[prof_nodes[chain[k - 1]].fn].name);
        if (w < 0) break;
        at += (size_t)w;
    }
}

static void prof_write_stacks(const char* path) {
    PROF_STATE;
    FILE* f = pal_fopen(path, "wb");   /* bytes: the same file on every platform */
    if (f == NULL) return;
    char* buf = malloc(65536);
    if (buf != NULL) {
        for (uint32_t i = 1; i < prof_node_count; i++) {
            if (prof_nodes[i].self_ns == 0) continue;
            prof_path(i, buf, 65536);
            fprintf(f, "%s %llu\n", buf, (unsigned long long)prof_nodes[i].self_ns);
        }
        free(buf);
    }
    fclose(f);
}

/* Every thread's state into one: functions matched by key, call contexts by their path. */
static prof_state_t* prof_merge(void) {
    /* the thread with the biggest tree is the base: the others are merged into it, so the
     * dump's peak is that tree, not a copy of it beside it */
    prof_state_t* m = NULL;
    for (prof_state_t* st = prof_states; st != NULL; st = st->next) {
        if (m == NULL || st->node_count > m->node_count) m = st;
    }
    if (m == NULL) return NULL;
    prof_state_t* saved = prof_tls;
    prof_tls = m;
    for (prof_state_t* st = prof_states; st != NULL; st = st->next) {
        if (st == m) continue;
        uint32_t* fmap = calloc(st->fn_count + 1, sizeof *fmap);
        uint32_t* nmap = calloc(st->node_count + 1, sizeof *nmap);
        if (fmap == NULL || nmap == NULL) {
            free(fmap);
            free(nmap);
            continue;
        }
        for (uint32_t i = 0; i < st->fn_count; i++) fmap[i] = prof_fn_of(st->fns[i].key, st->fns[i].name, st->fns[i].kind);
        for (uint32_t i = 1; i < st->node_count; i++) {
            const prof_node_t* src = &st->nodes[i];
            uint32_t g = prof_child(nmap[src->parent], fmap[src->fn]);
            nmap[i] = g;
            if (g == 0) continue;
            prof_node_t* dst = &m->nodes[g];   /* m->nodes may have moved: read after prof_child */
            dst->self_ns += src->self_ns;
            dst->instrs += src->instrs;
            dst->calls += src->calls;
            dst->allocs += src->allocs;
            dst->alloc_bytes += src->alloc_bytes;
        }
        for (int k = 0; k < 256; k++) m->ops[k] += st->ops[k];
        if (st->pairs != NULL) {
            if (m->pairs == NULL) m->pairs = calloc(256 * 256, sizeof *m->pairs);
            for (size_t k = 0; m->pairs != NULL && k < 256 * 256; k++) m->pairs[k] += st->pairs[k];
        }
        for (size_t k = 0; k < st->span_count; k++) {
            /* the span's node in the merged tree; its thread kept */
            uint32_t g = st->span_node[k] < st->node_count ? nmap[st->span_node[k]] : 0;
            if (g == 0) continue;
            if (m->span_count == m->span_cap) {
                size_t cap = m->span_cap == 0 ? 4096 : m->span_cap * 2;
                uint32_t* a = realloc(m->span_node, cap * sizeof *a);
                uint64_t* b = a != NULL ? realloc(m->span_start, cap * sizeof *b) : NULL;
                uint64_t* c = b != NULL ? realloc(m->span_len, cap * sizeof *c) : NULL;
                int32_t* t = c != NULL ? realloc(m->span_thread, cap * sizeof *t) : NULL;
                if (a != NULL) m->span_node = a;
                if (b != NULL) m->span_start = b;
                if (c != NULL) m->span_len = c;
                if (t == NULL) break;
                m->span_thread = t;
                m->span_cap = cap;
            }
            m->span_node[m->span_count] = g;
            m->span_thread[m->span_count] = st->id;
            m->span_start[m->span_count] = st->span_start[k];
            m->span_len[m->span_count] = st->span_len[k];
            m->span_count++;
        }
        for (size_t k = 0; k < 65536; k++) {
            m->native_calls[k] += st->native_calls[k];
            m->native_ns[k] += st->native_ns[k];
            m->native_cpu_ns[k] += st->native_cpu_ns[k];
        }
        free(fmap);
        free(nmap);
        free(st->nodes);
        free(st->node_index);
        st->nodes = NULL;
        st->node_index = NULL;
        st->node_count = st->node_cap = st->node_index_cap = 0;
    }
    prof_tls = saved;
    return m;
}

/* ---- The profile file (KQVM_PROFILE_JSON; Koloq doc/tools/spec/koloq-prof/) ------------ */

static void prof_json_string(FILE* f, const char* str) {
    fputc('"', f);
    for (const unsigned char* c = (const unsigned char*)str; *c != '\0'; c++) {
        if (*c == '"' || *c == '\\') {
            fputc('\\', f);
            fputc(*c, f);
        } else if (*c < 0x20) {
            fprintf(f, "\\u%04x", *c);
        } else {
            fputc(*c, f);
        }
    }
    fputc('"', f);
}

static const char* prof_platform(void) {
#if defined(__APPLE__)
#define PROF_OS "macos"
#elif defined(_WIN32)
#define PROF_OS "windows"
#elif defined(__linux__)
#define PROF_OS "linux"
#else
#define PROF_OS "unknown"
#endif
#if defined(__aarch64__) || defined(__arm64__) || defined(_M_ARM64)
    return PROF_OS "-arm64";
#elif defined(__x86_64__) || defined(_M_X64)
    return PROF_OS "-x86_64";
#else
    return PROF_OS;
#endif
}

typedef struct { int id; uint64_t charged, cpu, runs, calls; } prof_thread_row_t;

/* The merged state `S`, as the file the `koloq-prof` tool reads: format 1. Written before the text
 * report, which takes its natives out as it lists them. */
static void prof_write_json(prof_state_t* S, const char* path, const prof_thread_row_t* rows, int nrows) {
    FILE* f = pal_fopen(path, "wb");
    if (f == NULL) {
        fprintf(stderr, "kqvm-prof: cannot write the profile %s\n", path);
        return;
    }
    uint64_t now = prof_clock();
    fprintf(f, "{\"format\":\"kqprof\",\"version\":1,\"program\":");
    prof_json_string(f, prof_program);
    fprintf(f, ",\"vm\":");
    prof_json_string(f, KQVM_VERSION);
    fprintf(f, ",\"platform\":\"%s\",\"mode\":\"%s\",\"time_unit\":\"ns\",\"wall_ns\":%llu,\"native_cpu\":%s",
            prof_platform(), kqvm_profile_sampled ? "sampled" : "instrumented",
            (unsigned long long)prof_wall_ns(now),
            prof_cpu_on() && !kqvm_profile_sampled ? "true" : "false");
    if (kqvm_profile_sampled) {
        fprintf(f, ",\"sample_period_ns\":%llu,\"alloc_sample_bytes\":%llu", (unsigned long long)prof_period_ns,
                (unsigned long long)prof_alloc_interval);
    }
    fprintf(f, ",\n\"functions\":[");
    for (uint32_t i = 0; i < S->fn_count; i++) {
        const prof_fn_t* fn = &S->fns[i];
        fprintf(f, "%s\n{\"name\":", i == 0 ? "" : ",");
        prof_json_string(f, fn->name);
        fprintf(f, ",\"kind\":\"%s\"", fn->kind == PROF_NATIVE ? "native" : fn->kind == PROF_GC ? "gc" : fn->kind == PROF_WAIT ? "wait" : "koloq");
        if (fn->kind == PROF_NATIVE) {
            fprintf(f, ",\"native_id\":%ld", (long)((const char*)fn->key - prof_native_keys));
        } else if (fn->kind == PROF_WAIT && fn->key != &prof_reply_wait_key) {
            fprintf(f, ",\"native_id\":%ld", (long)((const char*)fn->key - prof_wait_keys));
        }
        fputc('}', f);
    }
    fprintf(f, "],\n\"nodes\":[\n[-1,-1,%llu,0,0,0,0]", (unsigned long long)(S->node_count > 0 ? S->nodes[0].self_ns : 0));
    for (uint32_t i = 1; i < S->node_count; i++) {
        const prof_node_t* n = &S->nodes[i];
        fprintf(f, ",\n[%u,%u,%llu,%llu,%llu,%llu,%llu]", n->fn, n->parent, (unsigned long long)n->self_ns,
                (unsigned long long)n->instrs, (unsigned long long)n->calls, (unsigned long long)n->allocs,
                (unsigned long long)n->alloc_bytes);
    }
    fprintf(f, "],\n\"threads\":[");
    for (int r = nrows; r-- > 0;) {
        fprintf(f, "%s{\"id\":%d,\"charged_ns\":%llu,\"cpu_ns\":%llu,\"runs\":%llu,\"calls\":%llu}", r == nrows - 1 ? "" : ",",
                rows[r].id, (unsigned long long)rows[r].charged, (unsigned long long)rows[r].cpu,
                (unsigned long long)rows[r].runs, (unsigned long long)rows[r].calls);
    }
    fprintf(f, "],\n\"natives\":[");
    int first = 1;
    for (size_t id = 0; id < 65536; id++) {
        if (S->native_calls[id] == 0) continue;
        fprintf(f, "%s{\"id\":%zu,\"calls\":%llu,\"ns\":%llu,\"cpu_ns\":%llu}", first ? "" : ",", id,
                (unsigned long long)S->native_calls[id], (unsigned long long)S->native_ns[id],
                (unsigned long long)S->native_cpu_ns[id]);
        first = 0;
    }
    fprintf(f, "],\n\"opcodes\":[");
    first = 1;
    for (int op = 0; op < 256; op++) {
        if (S->ops[op] == 0) continue;
        fprintf(f, "%s{\"name\":", first ? "" : ",");
        prof_json_string(f, kqvm_op_sig[op].valid ? kqvm_op_sig[op].name : "???");
        fprintf(f, ",\"count\":%llu}", (unsigned long long)S->ops[op]);
        first = 0;
    }
    fprintf(f, "]");
    if (prof_timeline_threshold() >= 0) {
        /* [thread, function, start_ns, length_ns]: the start from the run's own */
        fprintf(f, ",\n\"timeline_min_ns\":%lld,\n\"timeline\":[", (long long)prof_timeline_threshold());
        for (size_t k = 0; k < S->span_count; k++) {
            uint64_t start = S->span_start[k] > prof_start_ns ? S->span_start[k] - prof_start_ns : 0;
            fprintf(f, "%s\n[%d,%u,%llu,%llu]", k == 0 ? "" : ",", S->span_thread[k],
                    S->span_node[k] < S->node_count ? S->nodes[S->span_node[k]].fn : 0u, (unsigned long long)start,
                    (unsigned long long)S->span_len[k]);
        }
        fprintf(f, "]");
    }
    if (prof_heap_point_count > 0) {    /* the heap: its curve, the peak's contents (spec kqprof 3.8) */
        fprintf(f, ",\n\"heap\":{\"collections\":[");
        for (size_t i = 0; i < prof_heap_point_count; i++) {
            const prof_heap_point_t* p = &prof_heap_points[i];
            fprintf(f, "%s[%llu,%d,%u,%u,%llu,%llu]", i == 0 ? "" : ",\n", (unsigned long long)p->t_ns, (int)p->thread,
                    (unsigned)p->heap, (unsigned)p->kind, (unsigned long long)p->live, (unsigned long long)p->used);
        }
        fprintf(f, "]");
        if (prof_heap_peak.types != NULL) {
            fprintf(f, ",\n\"peak\":{\"t_ns\":%llu,\"thread\":%d,\"heap\":%u,\"live_bytes\":%llu,\"types\":[",
                    (unsigned long long)prof_heap_peak.t_ns, (int)prof_heap_peak.thread, (unsigned)prof_heap_peak.heap,
                    (unsigned long long)prof_heap_peak.live);
            for (size_t i = 0; i < prof_heap_peak.type_count; i++) {
                fprintf(f, "%s{\"name\":", i == 0 ? "" : ",\n");
                prof_json_string(f, prof_heap_peak.types[i].name != NULL ? prof_heap_peak.types[i].name : "?");
                fprintf(f, ",\"objects\":%llu,\"bytes\":%llu}", (unsigned long long)prof_heap_peak.types[i].objects,
                        (unsigned long long)prof_heap_peak.types[i].bytes);
            }
            fprintf(f, "]");
            if (prof_peak_site_count > 0) {   /* where the live sampled objects were born */
                fprintf(f, ",\n\"sites\":[");
                for (size_t i = 0; i < prof_peak_site_count; i++) {
                    const prof_site_t* st = &prof_sites[prof_peak_sites[i].site];
                    int file = st->line != UINT32_MAX ? (int)prof_lines[st->line].file : -1;
                    unsigned line = st->line != UINT32_MAX ? prof_lines[st->line].line : 0;
                    fprintf(f, "%s{\"function\":", i == 0 ? "" : ",\n");
                    prof_json_string(f, st->name);
                    fprintf(f, ",\"file\":%d,\"line\":%u,\"bytes\":%llu,\"objects\":%llu}", file, line,
                            (unsigned long long)prof_peak_sites[i].bytes, (unsigned long long)prof_peak_sites[i].objects);
                }
                fprintf(f, "]");
            }
            fprintf(f, "}");
        }
        fprintf(f, "}");
    }
    if (prof_frozen.blocks > 0) {        /* the frozen region: its blocks, their types, each freeze's site (spec kqprof 3.9) */
        fprintf(f, ",\n\"frozen\":{\"reserved_bytes\":%llu,\"used_bytes\":%llu,\"blocks\":%llu,\"bytes\":%llu,\"types\":[",
                (unsigned long long)prof_frozen.reserved, (unsigned long long)prof_frozen.used,
                (unsigned long long)prof_frozen.blocks, (unsigned long long)prof_frozen.bytes);
        qsort(prof_frozen.types, prof_frozen.type_count, sizeof *prof_frozen.types, prof_type_row_cmp);
        for (size_t i = 0; i < prof_frozen.type_count; i++) {
            fprintf(f, "%s{\"name\":", i == 0 ? "" : ",\n");
            prof_json_string(f, prof_frozen.types[i].name != NULL ? prof_frozen.types[i].name : "?");
            fprintf(f, ",\"objects\":%llu,\"bytes\":%llu}", (unsigned long long)prof_frozen.types[i].objects,
                    (unsigned long long)prof_frozen.types[i].bytes);
        }
        fprintf(f, "],\n\"sites\":[");
        qsort(prof_frozen.sites, prof_frozen.site_count, sizeof *prof_frozen.sites, prof_frozen_site_cmp);
        for (size_t i = 0; i < prof_frozen.site_count; i++) {
            const prof_frozen_site_t* r = &prof_frozen.sites[i];
            const prof_site_t* st = &prof_sites[r->site];
            int file = st->line != UINT32_MAX ? (int)prof_lines[st->line].file : -1;
            unsigned line = st->line != UINT32_MAX ? prof_lines[st->line].line : 0;
            fprintf(f, "%s{\"function\":", i == 0 ? "" : ",\n");
            prof_json_string(f, st->name);
            fprintf(f, ",\"file\":%d,\"line\":%u,\"freezes\":%llu,\"bytes\":%llu,\"objects\":%llu}", file, line,
                    (unsigned long long)r->freezes, (unsigned long long)r->bytes, (unsigned long long)r->objects);
        }
        fprintf(f, "]}");
    }
    /* KQVM_PROFILE_SOURCE_ROOTS: where each package's sources are on this machine, one
     * "<package>=<directory>" per line (koloq-prof run --source-root, koloq profile): kept for the
     * readers that look the files up (spec koloq-prof 3.7) */
    char* roots = pal_env_get("KQVM_PROFILE_SOURCE_ROOTS");   /* UTF-8 paths, Windows included */
    if (roots != NULL && roots[0] != '\0') {
        fprintf(f, ",\n\"source_roots\":{");
        int first_root = 1;
        const char* p = roots;
        while (*p != '\0') {
            const char* end = strchr(p, '\n');
            size_t n = end != NULL ? (size_t)(end - p) : strlen(p);
            const char* eq = memchr(p, '=', n);
            if (eq != NULL && eq > p) {
                char name[256], dir[4096];
                size_t kn = (size_t)(eq - p) < sizeof name - 1 ? (size_t)(eq - p) : sizeof name - 1;
                size_t dn = n - (size_t)(eq - p) - 1 < sizeof dir - 1 ? n - (size_t)(eq - p) - 1 : sizeof dir - 1;
                memcpy(name, p, kn);
                name[kn] = '\0';
                memcpy(dir, eq + 1, dn);
                dir[dn] = '\0';
                fprintf(f, "%s", first_root ? "" : ",");
                prof_json_string(f, name);
                fprintf(f, ":");
                prof_json_string(f, dir);
                first_root = 0;
            }
            if (end == NULL) break;
            p = end + 1;
        }
        fprintf(f, "}");
    }
    pal_free(roots);
    if (prof_line_count > 0) {          /* sampled: the source lines (spec kqprof 3.7) */
        fprintf(f, ",\n\"files\":[");
        for (uint32_t i = 0; i < prof_file_count; i++) {
            fprintf(f, "%s{\"path\":", i == 0 ? "" : ",");
            prof_json_string(f, prof_files[i]);
            fprintf(f, ",\"package\":");
            prof_json_string(f, prof_file_packages[i]);
            fprintf(f, "}");
        }
        fprintf(f, "],\n\"lines\":[");
        for (uint32_t i = 0; i < prof_line_count; i++) {
            const prof_line_t* r = &prof_lines[i];
            fprintf(f, "%s[%u,%u,%llu,%llu,%llu,%llu,%llu]", i == 0 ? "" : ",\n", r->file, r->line,
                    (unsigned long long)r->self_ns, (unsigned long long)r->self_nat_ns,
                    (unsigned long long)r->incl_ns, (unsigned long long)r->samples, (unsigned long long)r->alloc_bytes);
        }
        fprintf(f, "]");
    }
    fprintf(f, "}\n");
    fclose(f);
}

void kqvm_profile_dump(void) {
    static int dumped = 0;                       /* os.exit dumps before _exit; atexit after a return */
    if (dumped) return;
    dumped = 1;
    PROF_STATE;
    if (S != NULL) {
        prof_charge(prof_clock());
        S->cpu_ns = prof_thread_cpu_ns();
    }
    /* each thread's share: what it ran (charged), its CPU time at its last run's end */
    prof_thread_row_t rows[64];
    int nrows = 0;
    for (prof_state_t* st = prof_states; st != NULL && nrows < 64; st = st->next) {
        uint64_t charged = 0, calls = 0;
        for (uint32_t i = 1; i < st->node_count; i++) {
            charged += st->nodes[i].self_ns;
            calls += st->nodes[i].calls;
        }
        if (charged == 0 && calls == 0) continue;
        rows[nrows].id = st->id;
        rows[nrows].charged = charged;
        rows[nrows].cpu = st->cpu_ns;
        rows[nrows].runs = st->runs;
        rows[nrows].calls = calls;
        nrows++;
    }
    prof_state_t* merged = prof_merge();
    if (merged == NULL) return;
    prof_tls = merged;
    S = merged;
    const char* json = getenv("KQVM_PROFILE_JSON");
    if (json != NULL && json[0] != '\0') prof_write_json(S, json, rows, nrows);
    FILE* out = stderr;
    char* path = pal_env_get("KQVM_PROFILE_OUT");   /* UTF-8, Windows included */
    if (path != NULL && path[0] != '\0') {
        FILE* f = pal_fopen(path, "wb");
        if (f != NULL) out = f;
    }
    pal_free(path);
    const char* top_env = getenv("KQVM_PROFILE_TOP");
    size_t top = top_env != NULL ? (size_t)strtoul(top_env, NULL, 10) : 25;

    /* Inclusive times: children have higher indexes than their parents. */
    uint64_t* incl = calloc(prof_node_count + 1, sizeof *incl);
    uint64_t total_ns = 0, total = 0, calls = 0;
    for (uint32_t i = 1; i < prof_node_count && incl != NULL; i++) incl[i] = prof_nodes[i].self_ns;
    for (uint32_t i = prof_node_count; i-- > 1 && incl != NULL;) incl[prof_nodes[i].parent] += incl[i];
    for (uint32_t i = 1; i < prof_node_count; i++) {
        prof_node_t* n = &prof_nodes[i];
        prof_fn_t* f = &prof_fns[n->fn];
        f->self_ns += n->self_ns;
        f->instrs += n->instrs;
        f->calls += n->calls;
        f->allocs += n->allocs;
        f->alloc_bytes += n->alloc_bytes;
        total_ns += n->self_ns;
        total += n->instrs;
        calls += n->calls;
        /* inclusive once per stack: not when an ancestor is the same function (recursion) */
        int outer = 1;
        for (uint32_t a = n->parent; a != 0; a = prof_nodes[a].parent) {
            if (prof_nodes[a].fn == n->fn) {
                outer = 0;
                break;
            }
        }
        if (outer && incl != NULL) f->incl_ns += incl[i];
        /* self + natives + gc: a native's or a collection's self time goes to the nearest Koloq
         * frame under it (the previous profiler's self time) */
        uint32_t owner = i;
        while (owner != 0 && prof_fns[prof_nodes[owner].fn].kind != PROF_KOLOQ) owner = prof_nodes[owner].parent;
        if (owner != 0 && prof_fns[n->fn].kind != PROF_WAIT) prof_fns[prof_nodes[owner].fn].self_plus_ns += n->self_ns;
    }

    prof_fn_t** fns = calloc(prof_fn_count + 1, sizeof *fns);
    size_t n = 0;
    for (uint32_t i = 0; i < prof_fn_count && fns != NULL; i++) fns[n++] = &prof_fns[i];
    size_t shown = top == 0 || top > n ? n : top;

    fprintf(out, "\n=== kqvm profile: %s ===\n", prof_program);
    fprintf(out, "instructions %llu, time %.3f s (every thread's, summed) in %zu functions, %u call contexts, %llu calls\n",
            (unsigned long long)total, (double)total_ns / 1e9, n, prof_node_count > 0 ? prof_node_count - 1 : 0,
            (unsigned long long)calls);
    fprintf(out, "(incl: the function and everything it called, once per stack; self: its own code; self+nat:\n"
                 " its own code and the natives and collections it ran -- the self time before the stacks)\n");
    fprintf(out, "\n=== kqvm threads (each worker's own state, merged above) ===\n");
    fprintf(out, "%8s %12s %12s %10s %12s\n", "thread", "charged_ms", "cpu_ms", "runs", "calls");
    for (int r = nrows; r-- > 0;) {
        fprintf(out, "%8d %12.1f %12.1f %10llu %12llu\n", rows[r].id, (double)rows[r].charged / 1e6, (double)rows[r].cpu / 1e6,
                (unsigned long long)rows[r].runs, (unsigned long long)rows[r].calls);
    }

    if (fns != NULL) {
        qsort(fns, n, sizeof *fns, prof_by_incl);
        prof_table(out, "kqvm functions by inclusive time", fns, shown, total_ns);
        qsort(fns, n, sizeof *fns, prof_by_self);
        prof_table(out, "kqvm functions by self time", fns, shown, total_ns);

        fprintf(out, "\n=== kqvm function profile (instructions) ===\n");
        fprintf(out, "%14s %8s  %s\n", "count", "share", "function");
        qsort(fns, n, sizeof *fns, prof_by_instrs);
        for (size_t i = 0; i < shown; i++) {
            if (fns[i]->kind != PROF_KOLOQ) continue;
            fprintf(out, "%14llu %7.2f%%  %s\n", (unsigned long long)fns[i]->instrs,
                    total ? 100.0 * (double)fns[i]->instrs / (double)total : 0.0, fns[i]->name);
        }
    }

    const char* target = getenv("KQVM_PROFILE_CALLERS");
    if (target != NULL && target[0] != '\0' && fns != NULL && incl != NULL) {
        for (int pass = 0; pass < 2; pass++) {
            for (uint32_t i = 0; i < prof_fn_count; i++) prof_fns[i].rel_ns = prof_fns[i].rel_calls = 0;
            for (uint32_t i = 1; i < prof_node_count; i++) {
                prof_node_t* nd = &prof_nodes[i];
                if (pass == 0 && prof_name_is(prof_fns[nd->fn].name, target) && nd->parent != 0) {
                    prof_fn_t* c = &prof_fns[prof_nodes[nd->parent].fn];       /* a caller */
                    c->rel_ns += incl[i];
                    c->rel_calls += nd->calls;
                }
                if (pass == 1 && nd->parent != 0 && prof_name_is(prof_fns[prof_nodes[nd->parent].fn].name, target)) {
                    prof_fn_t* c = &prof_fns[nd->fn];                          /* a callee */
                    c->rel_ns += incl[i];
                    c->rel_calls += nd->calls;
                }
            }
            fprintf(out, "\n=== kqvm %s of %s (the time of the calls, inclusive) ===\n", pass == 0 ? "callers" : "callees",
                    target);
            fprintf(out, "%10s %10s  %s\n", "ms", "calls", "function");
            qsort(fns, n, sizeof *fns, prof_by_rel);
            for (size_t i = 0; i < n && i < 40 && fns[i]->rel_calls > 0; i++) {
                fprintf(out, "%10.1f %10llu  %s\n", (double)fns[i]->rel_ns / 1e6, (unsigned long long)fns[i]->rel_calls,
                        fns[i]->name);
            }
        }
    }

    fprintf(out, "\n=== kqvm natives (time, including what they call back; cpu with KQVM_PROFILE_CPU=1: the thread's own work) ===\n");
    fprintf(out, "%10s %10s %12s  %s\n", "ms", "cpu_ms", "calls", "native id");
    for (size_t k = 0; k < 40; k++) {
        size_t best = 65536;
        for (size_t id = 0; id < 65536; id++) {
            if (prof_native_calls[id] == 0) continue;
            if (best == 65536 || prof_native_ns[id] > prof_native_ns[best]) best = id;
        }
        if (best == 65536) break;
        fprintf(out, "%10.1f %10.1f %12llu  0x%04zX\n", (double)prof_native_ns[best] / 1e6,
                (double)prof_native_cpu_ns[best] / 1e6, (unsigned long long)prof_native_calls[best], best);
        prof_native_calls[best] = 0;                  /* the dump is the last use: taken out of the next pick */
    }

    fprintf(out, "\n=== kqvm opcode profile ===\n");
    fprintf(out, "%-24s %14s %8s\n", "opcode", "count", "share");
    uint64_t done[256] = {0};
    for (int k = 0; k < 256; k++) {
        int best = -1;
        for (int op = 0; op < 256; op++) {
            if (prof_ops[op] == 0 || done[op]) continue;
            if (best < 0 || prof_ops[op] > prof_ops[best]) best = op;
        }
        if (best < 0) break;
        done[best] = 1;
        fprintf(out, "%-24s %14llu %7.2f%%\n", prof_op_name((unsigned)best), (unsigned long long)prof_ops[best],
                total ? 100.0 * (double)prof_ops[best] / (double)total : 0.0);
    }
    fprintf(out, "%-24s %14llu\n", "TOTAL", (unsigned long long)total);
    fprintf(out, "%-24s %14llu\n", "function entries", (unsigned long long)calls);

    if (prof_ngrams > 0 && prof_pairs != NULL) {
        fprintf(out, "\n=== kqvm opcode pairs (top 40 of the executed stream) ===\n");
        for (int k = 0; k < 40; k++) {
            size_t best = 0;
            for (size_t i = 1; i < 256 * 256; i++) {
                if (prof_pairs[i] > prof_pairs[best]) best = i;
            }
            if (prof_pairs[best] == 0) break;
            fprintf(out, "%12llu %6.2f%%  %s -> %s\n", (unsigned long long)prof_pairs[best],
                    total ? 100.0 * (double)prof_pairs[best] / (double)total : 0.0,
                    prof_op_name((unsigned)(best / 256)), prof_op_name((unsigned)(best % 256)));
            prof_pairs[best] = 0;
        }
    }

    const char* stacks = getenv("KQVM_PROFILE_STACKS");
    if (stacks != NULL && stacks[0] != '\0') prof_write_stacks(stacks);

    free(fns);
    free(incl);
    if (out != stderr) fclose(out);
}

#else

/* ISO C forbids an empty translation unit */
typedef int kqvm_profile_unused_t;

#endif /* KQVM_ENABLE_PROFILE */
