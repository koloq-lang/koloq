/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* `fs.watch` (4 ids, `0x0A13`-`0x0A16`): observe
 * create/modify/delete events on a file or directory tree. One
 * background POLLING thread
 * per open watcher, snapshotting the watched entry (`{path: (mtime_ns,
 * size)}`, recursively for a directory tree when asked) every
 * `interval_ms` and diffing it against the previous snapshot: a path
 * that appeared is CREATED, one that vanished is DELETED, one whose
 * mtime or size changed is MODIFIED. No OS-specific backend (inotify/
 * FSEvents/ReadDirectoryChangesW) -- portable by design (fs/watch/
 * watch.kq's own top comment).
 *
 * Dispatched from WITHIN `kqvm_native_dispatch_fs`'s own switch
 * (fs_natives.c), not from cpu.c's top-level module-range dispatch --
 * `fs.watch`'s own 4 ids (`0x0A13`-`0x0A16`) fall INSIDE `fs`'s own
 * wider `0x0A01`-`0x0A1A` band, so a second top-level MIN/MAX entry
 * would never be reached (see native.h's own comment on both bands).
 *
 * Three distinct pieces of concurrency, each using EXISTING PAL
 * primitives (pal_thread_create/_join, pal_mutex_*, pal_cond_*,
 * pal_time_monotonic_ns) already proven by the actor scheduler/timer
 * manager (vm/dev 15.15) and by the generic blocking-native-call
 * mechanism (kqvm_cpu_blocking_start/_resume) -- no new PAL primitive
 * needed:
 *   1. Each open watcher owns ONE persistent, JOINABLE background
 *      thread (`pal_thread_create`, not the generic blocking
 *      mechanism's own detached one-shot threads) that loops until
 *      `close`, re-scanning the tree every `interval_ms` and pushing
 *      diffed events onto the watcher's own queue.
 *   2. `fs_watch_poll` (`FS_WATCH_POLL`) is the SECOND real per-call
 *      user of the generic blocking-native-call mechanism's own
 *      memory-touching capability after `io.read_line`/`read_char`
 *      (io_natives.c): its own `work` function waits on the watcher's
 *      condvar for the first queued event (bounded by `timeout_ms`, or
 *      unbounded for `timeout_ms < 0`, matching `Watcher.next()`'s own
 *      "blocks forever" contract), then drains and joins every
 *      currently-queued event into one `"\n"`-joined `"<kind>\t<path>"`
 *      string -- allocated directly inside `work`, same reasoning as
 *      `read_line`'s own string allocation (each actor's own `kqvm_mem_t`
 *      is private, so no cross-actor GC hazard: a collection touches
 *      only the heap it was called with).
 *   3. `fs_watch_close` (`FS_WATCH_CLOSE`) also runs through the
 *      generic mechanism: it signals the watcher's own stop flag,
 *      `pal_thread_join`s the polling thread (bounded by however long
 *      the CURRENT scan/sleep cycle takes to notice, never unbounded),
 *      then frees the watcher entirely.
 *
 * `fs_watch_open` (`FS_WATCH_OPEN`) itself stays fully synchronous
 * (never routed through the blocking mechanism): its initial scan runs
 * on the calling thread, so a large initial tree momentarily stalls a
 * worker thread -- a documented, accepted cost.
 *
 * One known, deliberately unexercised narrowing: `fs_watch_close`
 * frees the watcher the moment its own background thread has joined,
 * without waiting for any `fs_watch_poll` call that might ALREADY be
 * mid-flight on a different blocking-mechanism worker thread for the
 * SAME handle -- a real conformance program never calls `poll`/`close`
 * concurrently on one watcher (this whole VM's own root/synchronous
 * execution model means one Koloq actor's own calls are never actually
 * concurrent with each other), so this theoretical use-after-free is
 * documented, not engineered around with reference counting.
 */
#include "kqvm/native.h"

#if KQVM_ENABLE_FS_WATCH
#include "kqvm/opcode.h"
#include "kqvm/pal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define KQVM_NATIVE_ID_FS_WATCH_OPEN 0x0A13u
#define KQVM_NATIVE_ID_FS_WATCH_POLL 0x0A14u
#define KQVM_NATIVE_ID_FS_WATCH_CLOSE 0x0A15u
#define KQVM_NATIVE_ID_FS_WATCH_IS_OPEN 0x0A16u

#define KQVM_FS_WATCH_MIN_INTERVAL_MS 20
#define KQVM_FS_WATCH_DEFAULT_INTERVAL_MS 500

/* ---- Snapshot: a growable {path, mtime_ns, size} array, linearly
 * scanned for membership -- watched trees in real conformance programs
 * are small, so O(n) lookups stay well within budget; this file stays
 * self-contained (no shared hash-table helper), matching every other
 * native module's own established convention.
 */
typedef struct {
    char* path;
    int64_t mtime_ns;
    int64_t size;
} kqvm_fs_watch_entry_t;

typedef struct {
    kqvm_fs_watch_entry_t* items;
    size_t len;
    size_t cap;
} kqvm_fs_watch_snapshot_t;

static void kqvm_fs_watch_snapshot_init(kqvm_fs_watch_snapshot_t* s) {
    s->items = NULL;
    s->len = 0;
    s->cap = 0;
}

static void kqvm_fs_watch_snapshot_free(kqvm_fs_watch_snapshot_t* s) {
    for (size_t i = 0; i < s->len; i++) {
        free(s->items[i].path);
    }
    free(s->items);
    s->items = NULL;
    s->len = 0;
    s->cap = 0;
}

static void kqvm_fs_watch_snapshot_add(kqvm_fs_watch_snapshot_t* s, const char* path, int64_t mtime_ns, int64_t size) {
    if (s->len == s->cap) {
        size_t new_cap = (s->cap == 0) ? 16 : s->cap * 2;
        s->items = (kqvm_fs_watch_entry_t*)realloc(s->items, new_cap * sizeof(kqvm_fs_watch_entry_t));
        s->cap = new_cap;
    }
    size_t plen = strlen(path);
    char* copy = (char*)malloc(plen + 1);
    memcpy(copy, path, plen + 1);
    s->items[s->len].path = copy;
    s->items[s->len].mtime_ns = mtime_ns;
    s->items[s->len].size = size;
    s->len++;
}

static const kqvm_fs_watch_entry_t* kqvm_fs_watch_snapshot_find(const kqvm_fs_watch_snapshot_t* s, const char* path) {
    for (size_t i = 0; i < s->len; i++) {
        if (strcmp(s->items[i].path, path) == 0) {
            return &s->items[i];
        }
    }
    return NULL;
}

/* Recursively (when `recursive`) scans `dir`'s children into `out`,
 * never following a symlink for a CHILD entry: a link is reported as
 * itself (lstat), never as its target, so a link into the watched tree
 * cannot loop the scan. Child paths are joined with the platform's
 * separator -- "\" on Windows.
 */
static void kqvm_fs_watch_scan_dir(const char* dir, int recursive, kqvm_fs_watch_snapshot_t* out) {
    pal_dir_t* d = pal_dir_open(dir);
    if (d == NULL) {
        return;
    }
    const char* sep = pal_path_separator();
    const char* name;
    while ((name = pal_dir_next(d)) != NULL) {
        char path[4096];
        int n = snprintf(path, sizeof(path), "%s%s%s", dir, sep, name);
        if (n < 0 || (size_t)n >= sizeof(path)) {
            continue;
        }
        pal_file_info_t info;
        if (!pal_file_info(path, 0, &info)) {
            continue;
        }
        kqvm_fs_watch_snapshot_add(out, path, info.mtime_ns, info.size);
        if (recursive && info.type == PAL_FILE_TYPE_DIRECTORY) {
            kqvm_fs_watch_scan_dir(path, recursive, out);
        }
    }
    pal_dir_close(d);
}

/* The root entry itself follows a symlink (a watched path given as a
 * link watches its target); its children never do.
 */
static void kqvm_fs_watch_scan(const char* root, int recursive, kqvm_fs_watch_snapshot_t* out) {
    pal_file_info_t info;
    if (!pal_file_info(root, 1, &info)) {
        return;
    }
    kqvm_fs_watch_snapshot_add(out, root, info.mtime_ns, info.size);
    if (info.type == PAL_FILE_TYPE_DIRECTORY) {
        kqvm_fs_watch_scan_dir(root, recursive, out);
    }
}

/* ---- Event queue: a plain singly-linked list, appended at the tail,
 * fully drained (and freed) by every fs_watch_poll call.
 */
typedef struct kqvm_fs_watch_event {
    struct kqvm_fs_watch_event* next;
    const char* kind; /* static string literal, never freed */
    char* path;       /* owned, freed when the node is freed */
} kqvm_fs_watch_event_t;

typedef struct {
    char* path;
    uint64_t interval_ms;
    int recursive;

    pal_mutex_t* mutex;
    pal_cond_t* cond;
    int stop;

    kqvm_fs_watch_snapshot_t snapshot; /* owned by the polling thread only */
    kqvm_fs_watch_event_t* queue_head; /* protected by `mutex` */
    kqvm_fs_watch_event_t* queue_tail;

    pal_thread_t* thread;
} kqvm_fs_watcher_t;

static void kqvm_fs_watch_enqueue_locked(kqvm_fs_watcher_t* w, const char* kind, const char* path) {
    kqvm_fs_watch_event_t* node = (kqvm_fs_watch_event_t*)malloc(sizeof(kqvm_fs_watch_event_t));
    size_t plen = strlen(path);
    node->path = (char*)malloc(plen + 1);
    memcpy(node->path, path, plen + 1);
    node->kind = kind;
    node->next = NULL;
    if (w->queue_tail != NULL) {
        w->queue_tail->next = node;
    } else {
        w->queue_head = node;
    }
    w->queue_tail = node;
}

static void kqvm_fs_watch_diff_and_enqueue_locked(kqvm_fs_watcher_t* w, const kqvm_fs_watch_snapshot_t* prev,
                                                  const kqvm_fs_watch_snapshot_t* current) {
    for (size_t i = 0; i < current->len; i++) {
        const kqvm_fs_watch_entry_t* e = &current->items[i];
        const kqvm_fs_watch_entry_t* p = kqvm_fs_watch_snapshot_find(prev, e->path);
        if (p == NULL) {
            kqvm_fs_watch_enqueue_locked(w, "created", e->path);
        } else if (p->mtime_ns != e->mtime_ns || p->size != e->size) {
            kqvm_fs_watch_enqueue_locked(w, "modified", e->path);
        }
    }
    for (size_t i = 0; i < prev->len; i++) {
        const kqvm_fs_watch_entry_t* e = &prev->items[i];
        if (kqvm_fs_watch_snapshot_find(current, e->path) == NULL) {
            kqvm_fs_watch_enqueue_locked(w, "deleted", e->path);
        }
    }
}

/* The persistent per-watcher polling thread: sleeps up to
 * `interval_ms` (woken early only by `stop`), rescans, diffs against
 * the previous snapshot, enqueues events, repeats -- mirrors
 * `_Watcher._run`'s own `while not self._stop.wait(interval_s)` loop.
 */
static void kqvm_fs_watch_thread_main(void* arg) {
    kqvm_fs_watcher_t* w = (kqvm_fs_watcher_t*)arg;
    for (;;) {
        pal_mutex_lock(w->mutex);
        if (w->stop) {
            pal_mutex_unlock(w->mutex);
            break;
        }
        uint64_t deadline = pal_time_monotonic_ns() + w->interval_ms * 1000000ULL;
        while (!w->stop) {
            if (!pal_cond_timedwait(w->cond, w->mutex, deadline)) {
                break; /* interval elapsed -> time to rescan */
            }
        }
        int stop_now = w->stop;
        pal_mutex_unlock(w->mutex);
        if (stop_now) {
            break;
        }

        kqvm_fs_watch_snapshot_t current;
        kqvm_fs_watch_snapshot_init(&current);
        kqvm_fs_watch_scan(w->path, w->recursive, &current);

        pal_mutex_lock(w->mutex);
        kqvm_fs_watch_diff_and_enqueue_locked(w, &w->snapshot, &current);
        kqvm_fs_watch_snapshot_free(&w->snapshot);
        w->snapshot = current;
        pal_cond_broadcast(w->cond);
        pal_mutex_unlock(w->mutex);
    }
}

/* ---- Open-watcher handle table -- 1-based dense handles, never
 * reused (same discipline as every other handle table in this
 * codebase); a closed slot is freed and set to NULL.
 */
static pal_mutex_t* g_kqvm_fs_watch_table_mutex = NULL;
static kqvm_fs_watcher_t** g_kqvm_fs_watch_slots = NULL;
static size_t g_kqvm_fs_watch_slot_count = 0;
static size_t g_kqvm_fs_watch_slot_cap = 0;

void kqvm_fs_watch_module_init(void) {
    if (g_kqvm_fs_watch_table_mutex == NULL) {
        g_kqvm_fs_watch_table_mutex = pal_mutex_create();
    }
}

void kqvm_fs_watch_module_destroy(void) {
    /* Best-effort: close any still-open watcher (a well-behaved program
     * always calls close() itself; this only guards process teardown).
     */
    for (size_t i = 0; i < g_kqvm_fs_watch_slot_count; i++) {
        kqvm_fs_watcher_t* w = g_kqvm_fs_watch_slots[i];
        if (w == NULL) {
            continue;
        }
        pal_mutex_lock(w->mutex);
        w->stop = 1;
        pal_cond_broadcast(w->cond);
        pal_mutex_unlock(w->mutex);
        pal_thread_join(w->thread);
        kqvm_fs_watch_snapshot_free(&w->snapshot);
        kqvm_fs_watch_event_t* node = w->queue_head;
        while (node != NULL) {
            kqvm_fs_watch_event_t* next = node->next;
            free(node->path);
            free(node);
            node = next;
        }
        pal_cond_destroy(w->cond);
        pal_mutex_destroy(w->mutex);
        free(w->path);
        free(w);
    }
    free(g_kqvm_fs_watch_slots);
    g_kqvm_fs_watch_slots = NULL;
    g_kqvm_fs_watch_slot_count = 0;
    g_kqvm_fs_watch_slot_cap = 0;
    pal_mutex_destroy(g_kqvm_fs_watch_table_mutex);
    g_kqvm_fs_watch_table_mutex = NULL;
}

/* Caller must hold g_kqvm_fs_watch_table_mutex. */
static int64_t kqvm_fs_watch_table_add_locked(kqvm_fs_watcher_t* w) {
    if (g_kqvm_fs_watch_slot_count == g_kqvm_fs_watch_slot_cap) {
        size_t new_cap = (g_kqvm_fs_watch_slot_cap == 0) ? 8 : g_kqvm_fs_watch_slot_cap * 2;
        g_kqvm_fs_watch_slots = (kqvm_fs_watcher_t**)realloc(g_kqvm_fs_watch_slots, new_cap * sizeof(kqvm_fs_watcher_t*));
        g_kqvm_fs_watch_slot_cap = new_cap;
    }
    g_kqvm_fs_watch_slots[g_kqvm_fs_watch_slot_count] = w;
    g_kqvm_fs_watch_slot_count++;
    return (int64_t)g_kqvm_fs_watch_slot_count;
}

/* Caller must hold g_kqvm_fs_watch_table_mutex. NULL for an unknown/
 * already-closed handle.
 */
static kqvm_fs_watcher_t* kqvm_fs_watch_table_get_locked(int64_t handle) {
    if (handle < 1 || handle > (int64_t)g_kqvm_fs_watch_slot_count) {
        return NULL;
    }
    return g_kqvm_fs_watch_slots[handle - 1];
}

/* ---- Natives ------------------------------------------------------ */

/* fs_watch_open(path: string, interval_ms: int64, recursive: bool) ->
 * int64 (handle, or -1 on failure). Fully synchronous -- see this
 * file's own top comment for why.
 */
static int kqvm_native_fs_watch_open(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t path_v = kqvm_native_read_stack(cpu, 0, &d0);
    size_t d1;
    kqvm_val_t interval_v = kqvm_native_read_stack(cpu, d0, &d1);
    size_t d2;
    kqvm_val_t recursive_v = kqvm_native_read_stack(cpu, d0 + d1, &d2);
    size_t delta = d0 + d1 + d2;

    if (path_v.tag != KQVM_TYPE_STRING) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    uint32_t plen;
    const uint8_t* pbytes = kqvm_string_bytes(cpu->mem, path_v.as.u64, &plen);
    char path[4096];
    kqvm_native_os_error_begin(cpu);
    if (pbytes == NULL || plen >= sizeof(path)) {
        kqvm_native_os_error_set(cpu, PAL_OSERR_ENAMETOOLONG);
        kqvm_native_write_stack(cpu, delta, kqvm_val_i64(KQVM_TYPE_INT64, -1));
        return 1;
    }
    memcpy(path, pbytes, plen);
    path[plen] = '\0';

    pal_file_info_t root_info;
    if (!pal_file_info(path, 1, &root_info)) {
        kqvm_native_os_error_capture(cpu);
        kqvm_native_write_stack(cpu, delta, kqvm_val_i64(KQVM_TYPE_INT64, -1));
        return 1;
    }

    int64_t interval_ms = interval_v.as.i64;
    if (interval_ms <= 0) {
        interval_ms = KQVM_FS_WATCH_DEFAULT_INTERVAL_MS;
    } else if (interval_ms < KQVM_FS_WATCH_MIN_INTERVAL_MS) {
        interval_ms = KQVM_FS_WATCH_MIN_INTERVAL_MS;
    }

    kqvm_fs_watcher_t* w = (kqvm_fs_watcher_t*)malloc(sizeof(kqvm_fs_watcher_t));
    size_t path_len = strlen(path);
    w->path = (char*)malloc(path_len + 1);
    memcpy(w->path, path, path_len + 1);
    w->interval_ms = (uint64_t)interval_ms;
    w->recursive = (recursive_v.as.i64 != 0);
    w->mutex = pal_mutex_create();
    w->cond = pal_cond_create();
    w->stop = 0;
    kqvm_fs_watch_snapshot_init(&w->snapshot);
    kqvm_fs_watch_scan(w->path, w->recursive, &w->snapshot);
    w->queue_head = NULL;
    w->queue_tail = NULL;
    w->thread = pal_thread_create(kqvm_fs_watch_thread_main, w);

    pal_mutex_lock(g_kqvm_fs_watch_table_mutex);
    int64_t handle = kqvm_fs_watch_table_add_locked(w);
    pal_mutex_unlock(g_kqvm_fs_watch_table_mutex);
    kqvm_native_write_stack(cpu, delta, kqvm_val_i64(KQVM_TYPE_INT64, handle));
    return 1;
}

typedef struct {
    kqvm_fs_watcher_t* w;
    int64_t timeout_ms;
} kqvm_fs_watch_poll_ctx_t;

static kqvm_val_t kqvm_fs_watch_poll_work(kqvm_cpu_t* cpu, void* raw_ctx, int* out_faulted) {
    kqvm_fs_watch_poll_ctx_t* ctx = (kqvm_fs_watch_poll_ctx_t*)raw_ctx;
    kqvm_fs_watcher_t* w = ctx->w;
    int64_t timeout_ms = ctx->timeout_ms;
    free(ctx);
    *out_faulted = 0;

    pal_mutex_lock(w->mutex);
    if (timeout_ms < 0) {
        while (w->queue_head == NULL) {
            pal_cond_wait(w->cond, w->mutex);
        }
    } else if (timeout_ms > 0) {
        uint64_t deadline = pal_time_monotonic_ns() + (uint64_t)timeout_ms * 1000000ULL;
        while (w->queue_head == NULL) {
            if (!pal_cond_timedwait(w->cond, w->mutex, deadline)) {
                break;
            }
        }
    }
    kqvm_fs_watch_event_t* node = w->queue_head;
    w->queue_head = NULL;
    w->queue_tail = NULL;
    pal_mutex_unlock(w->mutex);

    char* text = NULL;
    size_t text_len = 0;
    size_t text_cap = 0;
    int first = 1;
    while (node != NULL) {
        kqvm_fs_watch_event_t* next = node->next;
        size_t klen = strlen(node->kind);
        size_t plen = strlen(node->path);
        size_t need = (first ? 0u : 1u) + klen + 1u + plen;
        if (text_len + need > text_cap) {
            size_t new_cap = (text_cap == 0) ? 256 : text_cap * 2;
            while (new_cap < text_len + need) {
                new_cap *= 2;
            }
            text = (char*)realloc(text, new_cap);
            text_cap = new_cap;
        }
        if (!first) {
            text[text_len++] = '\n';
        }
        memcpy(text + text_len, node->kind, klen);
        text_len += klen;
        text[text_len++] = '\t';
        memcpy(text + text_len, node->path, plen);
        text_len += plen;
        first = 0;

        free(node->path);
        free(node);
        node = next;
    }

    uint64_t addr = kqvm_cpu_alloc_string_result(cpu, text, text_len);
    if (text != NULL) {
        free(text);
    }
    return kqvm_val_address(KQVM_TYPE_STRING, addr);
}

/* fs_watch_poll(handle: int64, timeout_ms: int64) -> string.
 * `timeout_ms < 0` blocks for the first event (unbounded), `0` never
 * waits, `> 0` waits at most that long for the first one -- matches
 * `Watcher.next`/`poll`/`drain`'s own three call shapes exactly.
 */
static int kqvm_native_fs_watch_poll(kqvm_cpu_t* cpu) {
    if (kqvm_cpu_blocking_resume(cpu, KQVM_NATIVE_ID_FS_WATCH_POLL)) {
        return 1;
    }
    size_t d0;
    kqvm_val_t handle_v = kqvm_native_read_stack(cpu, 0, &d0);
    size_t d1;
    kqvm_val_t timeout_v = kqvm_native_read_stack(cpu, d0, &d1);
    size_t delta = d0 + d1;

    pal_mutex_lock(g_kqvm_fs_watch_table_mutex);
    kqvm_fs_watcher_t* w = kqvm_fs_watch_table_get_locked(handle_v.as.i64);
    pal_mutex_unlock(g_kqvm_fs_watch_table_mutex);
    if (w == NULL) {
        uint64_t addr = kqvm_cpu_alloc_string_result(cpu, NULL, 0);
        kqvm_native_write_stack(cpu, delta, kqvm_val_address(KQVM_TYPE_STRING, addr));
        return 1;
    }

    kqvm_fs_watch_poll_ctx_t* ctx = (kqvm_fs_watch_poll_ctx_t*)pal_alloc(sizeof(kqvm_fs_watch_poll_ctx_t));
    ctx->w = w;
    ctx->timeout_ms = timeout_v.as.i64;
    return kqvm_cpu_blocking_start(cpu, KQVM_NATIVE_ID_FS_WATCH_POLL, 1, delta, kqvm_fs_watch_poll_work, ctx);
}

static kqvm_val_t kqvm_fs_watch_close_work(kqvm_cpu_t* cpu, void* raw_ctx, int* out_faulted) {
    (void)cpu;
    kqvm_fs_watcher_t* w = (kqvm_fs_watcher_t*)raw_ctx;
    *out_faulted = 0;

    pal_mutex_lock(w->mutex);
    w->stop = 1;
    pal_cond_broadcast(w->cond);
    pal_mutex_unlock(w->mutex);
    pal_thread_join(w->thread);

    kqvm_fs_watch_snapshot_free(&w->snapshot);
    kqvm_fs_watch_event_t* node = w->queue_head;
    while (node != NULL) {
        kqvm_fs_watch_event_t* next = node->next;
        free(node->path);
        free(node);
        node = next;
    }
    pal_cond_destroy(w->cond);
    pal_mutex_destroy(w->mutex);
    free(w->path);
    free(w);
    return kqvm_val_bool(1);
}

/* fs_watch_close(handle: int64) -> bool -- false for an already-
 * unknown/closed handle (no-op, no blocking call made).
 */
static int kqvm_native_fs_watch_close(kqvm_cpu_t* cpu) {
    if (kqvm_cpu_blocking_resume(cpu, KQVM_NATIVE_ID_FS_WATCH_CLOSE)) {
        return 1;
    }
    size_t d0;
    kqvm_val_t handle_v = kqvm_native_read_stack(cpu, 0, &d0);

    pal_mutex_lock(g_kqvm_fs_watch_table_mutex);
    int64_t handle = handle_v.as.i64;
    kqvm_fs_watcher_t* w = NULL;
    if (handle >= 1 && handle <= (int64_t)g_kqvm_fs_watch_slot_count) {
        w = g_kqvm_fs_watch_slots[handle - 1];
        g_kqvm_fs_watch_slots[handle - 1] = NULL;
    }
    pal_mutex_unlock(g_kqvm_fs_watch_table_mutex);

    if (w == NULL) {
        kqvm_native_write_stack(cpu, d0, kqvm_val_bool(0));
        return 1;
    }
    return kqvm_cpu_blocking_start(cpu, KQVM_NATIVE_ID_FS_WATCH_CLOSE, 1, d0, kqvm_fs_watch_close_work, w);
}

/* fs_watch_is_open(handle: int64) -> bool. */
static int kqvm_native_fs_watch_is_open(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t handle_v = kqvm_native_read_stack(cpu, 0, &d0);
    pal_mutex_lock(g_kqvm_fs_watch_table_mutex);
    int is_open = (kqvm_fs_watch_table_get_locked(handle_v.as.i64) != NULL);
    pal_mutex_unlock(g_kqvm_fs_watch_table_mutex);
    kqvm_native_write_stack(cpu, d0, kqvm_val_bool(is_open));
    return 1;
}

int kqvm_native_dispatch_fs_watch(kqvm_cpu_t* cpu, uint32_t native_id) {
    switch (native_id) {
        case KQVM_NATIVE_ID_FS_WATCH_OPEN: return kqvm_native_fs_watch_open(cpu);
        case KQVM_NATIVE_ID_FS_WATCH_POLL: return kqvm_native_fs_watch_poll(cpu);
        case KQVM_NATIVE_ID_FS_WATCH_CLOSE: return kqvm_native_fs_watch_close(cpu);
        case KQVM_NATIVE_ID_FS_WATCH_IS_OPEN: return kqvm_native_fs_watch_is_open(cpu);
        default:
            cpu->fault_opcode = KQVM_OP_CALLN;
            cpu->status = KQVM_STATUS_FAULTED;
            return 0;
    }
}
#endif /* KQVM_ENABLE_FS_WATCH */
