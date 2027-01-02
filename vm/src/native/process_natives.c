/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* `process` (23 ids, `0x1001`-`0x1017`): launching and
 * communicating with subprocesses. Every OS interaction goes
 * through the PAL's child-process and descriptor families (pal.h):
 * fork/execvp/waitpid/kill/poll on POSIX, CreateProcessW and friends on
 * Windows -- the PAL is extended rather than `#ifdef _WIN32` scattered
 * through the natives.
 *
 * The design:
 *   - Natives never throw a Koloq-visible exception; every native returns a
 *     plain sentinel on failure (-1 for a handle, "" for a string, `false`
 *     for a bool) and the pure-Koloq wrapper (`process.kq`) throws
 *     `ProcessException` itself.
 *   - The opaque `int64` handle Koloq code carries (`Child.handle`) indexes
 *     the `_children`-equivalent table below (`g_kqvm_proc_children`) --
 *     same 1-based-dense-never-reused-handle discipline as every other
 *     handle table in this codebase (`io.file`, `hash`'s streaming state,
 *     `fs.watch`'s own watcher table).
 *   - `Command`'s own builder methods are pure Koloq; `proc_start` is the
 *     single native call point, receiving the FULLY RESOLVED argv/env/cwd/
 *     redirection state -- env is resolved to a flat key/value list
 *     entirely on the Koloq side (`Command._resolve_env`), so this native
 *     never has to guess "inherit vs replace": an EMPTY `env_keys_joined`
 *     means "inherit this process's own real environment" (`execvp`'s own
 *     default via the untouched `environ`). Hence
 *     `env_clear()` with zero `env()` calls afterward is
 *     INDISTINGUISHABLE from "no env override at all" (both resolve to an
 *     empty joined string), so the child ends up INHERITING the real
 *     environment rather than getting a genuinely empty one: a known
 *     limit of the joined-string encoding.
 *   - Args/env keys/values cross the native boundary newline-joined (same
 *     convention as `OS_ENV_KEYS`/`FS_LIST_DIR`) -- a literal embedded
 *     newline in an argument/key/value is a known, already-accepted
 *     limitation of that convention elsewhere in this whole VM.
 *   - Pipes are binary at the OS level; `Child.stdin/stdout/stderr` decode/
 *     encode UTF-8 on the Koloq side (`ChildStdin`/`ChildStdout`,
 *     process.kq) via `io.stream.Writer`/`Reader`'s own text contract,
 *     while `Command.output()`'s `Output.stdout`/`stderr` stay raw
 *     `array<uint8>`.
 *   - `proc_start`/`proc_wait`/`proc_try_wait`/`proc_pipe_read`/
 *     `proc_communicate` are the FIVE natives that can genuinely block for
 *     an externally-controlled time (fork/exec contention, the child's own
 *     lifetime, however long it takes to fill/drain a pipe) -- routed
 *     through the generic blocking-native-call mechanism (cpu.h,
 *     `kqvm_cpu_blocking_resume`/`_start`), the 6th through 10th real
 *     consumers after `sys_sleep`, `fs_lock`, `io.read_line`/`read_char`,
 *     and `fs_watch_poll`/`close`; the other six stay plain
 *     (`kill`/`signal`/`pid`/`pipe_write`/`pipe_close`/`take_output`).
 *   - `proc_communicate` drains stdout+stderr CONCURRENTLY via
 *     `pal_fd_wait_readable` (poll(2) on POSIX, a wait on overlapped
 *     reads on Windows) on
 *     both pipe fds at once, exactly avoiding the textbook subprocess
 *     deadlock a sequential read would risk (the child can fill its stderr
 *     OS pipe buffer and block while the parent is still stuck draining
 *     stdout, which then never arrives either) -- the reason it exists
 *     instead of two sequential `PROC_PIPE_READ` calls.
 *   - `proc_signal`'s own Koloq-level `sig` ordinal is looked up by NAME
 *     against this platform's own `<signal.h>` macros (`SIGHUP`, `SIGUSR1`,
 *     ...), never a hardcoded Linux-numbered constant -- macOS/BSD assigns
 *     different raw integers to several of these (`SIGUSR1`=30 vs Linux's
 *     10, `SIGCHLD`=20 vs 17, ...), so a hardcoded Linux table would send
 *     the WRONG signal on this platform. An ordinal with no such signal
 *     sends nothing and answers false, never a guessed number.
 *   - `ExitStatus`'s own raw code convention (`__proc_wait`'s return, see
 *     process.kq's own `_make_exit_status`): non-negative on a normal
 *     exit (`WEXITSTATUS`), `-signum` on signal termination (`WTERMSIG`,
 *     PASSED THROUGH UNCONVERTED -- the RAW platform signal number, not a
 *     re-mapped Koloq-level ordinal, as the OS reported it, unchanged).
 *     SIGTERM happens to be 15 on
 *     both Linux and macOS, so `signalled_signal_number=15` in the real
 *     conformance program's own `.ref` is platform-stable.
 *   - A child started on a pseudo-terminal (`proc_pty_start`, pal_pty_spawn) is an
 *     entry of the same table, with its terminal (`pty`) and no pipe: wait, kill,
 *     terminate, signal and pid are the natives of any child, and it leads its own
 *     process group. Its terminal is read and written as BYTES (`array<uint8>`): a
 *     chunk may end in the middle of an escape sequence or of a UTF-8 character,
 *     which only the caller can put together again. `proc_pty_read`, `_ready`
 *     (with a delay) and `_write` are blocking calls; a hang-up (`proc_pty_close`)
 *     from the thread of another actor ends them (pal.h).
 */
#include "kqvm/native.h"

#if KQVM_ENABLE_PROCESS
#include "kqvm/opcode.h"
#include "kqvm/pal.h"

#include <stdio.h>
#include <stdlib.h>
#include <errno.h>
#include <string.h>

#define KQVM_NATIVE_ID_PROC_START 0x1001u
#define KQVM_NATIVE_ID_PROC_WAIT 0x1002u
#define KQVM_NATIVE_ID_PROC_KILL 0x1003u
#define KQVM_NATIVE_ID_PROC_PIPE_READ 0x1004u
#define KQVM_NATIVE_ID_PROC_PIPE_WRITE 0x1005u
#define KQVM_NATIVE_ID_PROC_PIPE_CLOSE 0x1006u
#define KQVM_NATIVE_ID_PROC_TRY_WAIT 0x1007u
#define KQVM_NATIVE_ID_PROC_PID 0x1008u
#define KQVM_NATIVE_ID_PROC_SIGNAL 0x1009u
#define KQVM_NATIVE_ID_PROC_COMMUNICATE 0x100Au
#define KQVM_NATIVE_ID_PROC_TAKE_OUTPUT 0x100Bu
#define KQVM_NATIVE_ID_PROC_PIPE_READY 0x100Cu
#define KQVM_NATIVE_ID_PROC_COMMUNICATE_TIMEOUT 0x100Du
#define KQVM_NATIVE_ID_PROC_START_GROUP 0x100Eu
#define KQVM_NATIVE_ID_PROC_TERMINATE 0x100Fu
#define KQVM_NATIVE_ID_PROC_SIGNAL_OF 0x1010u
#define KQVM_NATIVE_ID_PROC_PTY_START 0x1011u
#define KQVM_NATIVE_ID_PROC_PTY_READ 0x1012u
#define KQVM_NATIVE_ID_PROC_PTY_WRITE 0x1013u
#define KQVM_NATIVE_ID_PROC_PTY_RESIZE 0x1014u
#define KQVM_NATIVE_ID_PROC_PTY_READY 0x1015u
#define KQVM_NATIVE_ID_PROC_PTY_CLOSE 0x1016u
#define KQVM_NATIVE_ID_PROC_PTY_AVAILABLE 0x1017u

#define KQVM_PROC_STDIO_INHERIT 0
#define KQVM_PROC_STDIO_PIPE 1
#define KQVM_PROC_STDIO_NULL 2

/* ---- Child handle table -- 1-based dense handles, never reused. -------- */

typedef struct {
    pal_process_t* proc;
    pal_pty_t* pty; /* its pseudo-terminal (proc_pty_start), NULL for a child on pipes */
    int stdin_fd;  /* parent's write end, -1 if not piped */
    int stdout_fd; /* parent's read end, -1 if not piped */
    int stderr_fd; /* parent's read end, -1 if not piped */
    int reaped;
    int32_t exit_code; /* valid only once `reaped` */

    int have_comm;
    uint8_t* comm_stdout;
    size_t comm_stdout_len;
    uint8_t* comm_stderr;
    size_t comm_stderr_len;
    uint32_t refs; /* the objects that own it: Child, ChildStdin, ChildStdout, Pty, PtyReader (gc.h) */
} kqvm_proc_child_t;

static pal_mutex_t* g_kqvm_proc_mutex = NULL;
static kqvm_proc_child_t** g_kqvm_proc_slots = NULL;
static size_t g_kqvm_proc_slot_count = 0;
static size_t g_kqvm_proc_slot_cap = 0;

static void kqvm_proc_retain(uint64_t handle);
static void kqvm_proc_release(uint64_t handle);

void kqvm_process_module_init(void) {
    if (g_kqvm_proc_mutex == NULL) {
        g_kqvm_proc_mutex = pal_mutex_create();
    }
    kqvm_gc_final_set_kind(KQVM_GC_FINAL_PROCESS_CHILD, kqvm_proc_release, kqvm_proc_retain);
}

void kqvm_process_module_destroy(void) {
    for (size_t i = 0; i < g_kqvm_proc_slot_count; i++) {
        kqvm_proc_child_t* c = g_kqvm_proc_slots[i];
        if (c == NULL) {
            continue;
        }
        pal_fd_close(c->stdin_fd);
        pal_fd_close(c->stdout_fd);
        pal_fd_close(c->stderr_fd);
        pal_pty_free(c->pty);
        pal_process_free(c->proc);
        free(c->comm_stdout);
        free(c->comm_stderr);
        free(c);
    }
    free(g_kqvm_proc_slots);
    g_kqvm_proc_slots = NULL;
    g_kqvm_proc_slot_count = 0;
    g_kqvm_proc_slot_cap = 0;
    pal_mutex_destroy(g_kqvm_proc_mutex);
    g_kqvm_proc_mutex = NULL;
}

/* Caller must hold g_kqvm_proc_mutex. */
static int64_t kqvm_proc_table_add_locked(kqvm_proc_child_t* c) {
    if (g_kqvm_proc_slot_count == g_kqvm_proc_slot_cap) {
        size_t new_cap = (g_kqvm_proc_slot_cap == 0) ? 8 : g_kqvm_proc_slot_cap * 2;
        g_kqvm_proc_slots = (kqvm_proc_child_t**)realloc(g_kqvm_proc_slots, new_cap * sizeof(kqvm_proc_child_t*));
        g_kqvm_proc_slot_cap = new_cap;
    }
    g_kqvm_proc_slots[g_kqvm_proc_slot_count] = c;
    g_kqvm_proc_slot_count++;
    return (int64_t)g_kqvm_proc_slot_count;
}

/* Caller must hold g_kqvm_proc_mutex. NULL for an unknown handle. */
static kqvm_proc_child_t* kqvm_proc_table_get_locked(int64_t handle) {
    if (handle < 1 || handle > (int64_t)g_kqvm_proc_slot_count) {
        return NULL;
    }
    return g_kqvm_proc_slots[handle - 1];
}

/* A Child, or one of its pipes (ChildStdin, ChildStdout), owns the child's entry (gc.h). */
static void kqvm_proc_retain(uint64_t handle) {
    if (g_kqvm_proc_mutex == NULL) {
        return;
    }
    pal_mutex_lock(g_kqvm_proc_mutex);
    kqvm_proc_child_t* c = kqvm_proc_table_get_locked((int64_t)handle);
    if (c != NULL) {
        c->refs++;
    }
    pal_mutex_unlock(g_kqvm_proc_mutex);
}

/* The collector freed an owner: at the last, the entry goes -- its pipes closed, the system's
 * handles of the process released, the output kept by `communicate` freed. The process itself
 * runs on (as when a program never waits for it); it is never killed here. Before, an entry, its
 * pipes and its buffers stayed until the VM ended, `wait()` or not. */
static void kqvm_proc_release(uint64_t handle) {
    if (g_kqvm_proc_mutex == NULL) {
        return;
    }
    kqvm_proc_child_t* gone = NULL;
    pal_mutex_lock(g_kqvm_proc_mutex);
    kqvm_proc_child_t* c = kqvm_proc_table_get_locked((int64_t)handle);
    if (c != NULL && c->refs > 0 && --c->refs == 0) {
        gone = c;
        g_kqvm_proc_slots[handle - 1] = NULL;
    }
    pal_mutex_unlock(g_kqvm_proc_mutex);
    if (gone != NULL) {
        pal_fd_close(gone->stdin_fd);
        pal_fd_close(gone->stdout_fd);
        pal_fd_close(gone->stderr_fd);
        pal_pty_free(gone->pty);   /* hangs the terminal up: its session gets SIGHUP */
        pal_process_free(gone->proc);
        free(gone->comm_stdout);
        free(gone->comm_stderr);
        free(gone);
    }
}

/* ---- String helpers ----------------------------------------------------
 * A joined string ("a\nb\nc") -> a NULL-terminated `char**` (argv-shaped).
 * An empty string yields a zero-length (just-the-NULL-terminator) array.
 */
static char** kqvm_proc_split_lines(const char* joined, size_t len, int* out_count) {
    int count = 0;
    if (len > 0) {
        count = 1;
        for (size_t i = 0; i < len; i++) {
            if (joined[i] == '\n') {
                count++;
            }
        }
    }
    char** out = (char**)malloc((size_t)(count + 1) * sizeof(char*));
    if (len == 0) {
        out[0] = NULL;
        *out_count = 0;
        return out;
    }
    int idx = 0;
    size_t start = 0;
    for (size_t i = 0; i <= len; i++) {
        if (i == len || joined[i] == '\n') {
            size_t piece_len = i - start;
            char* piece = (char*)malloc(piece_len + 1);
            memcpy(piece, joined + start, piece_len);
            piece[piece_len] = '\0';
            out[idx++] = piece;
            start = i + 1;
        }
    }
    out[idx] = NULL;
    *out_count = count;
    return out;
}

/* What process.kq's _fields builds -- each element ENDED by a NUL
 * ("a\0b\0"), so that one may hold a newline and an empty one is kept;
 * "" is no element. A non-empty string with no NUL at all comes from a program
 * linked with an earlier stdlib (elements joined by "\n"): split on the
 * newlines. */
static char** kqvm_proc_split_fields(const char* joined, size_t len, int* out_count) {
    if (len > 0 && memchr(joined, '\0', len) == NULL) {
        return kqvm_proc_split_lines(joined, len, out_count);
    }
    int count = 0;
    for (size_t i = 0; i < len; i++) {
        if (joined[i] == '\0') {
            count++;
        }
    }
    char** out = (char**)malloc((size_t)(count + 1) * sizeof(char*));
    int idx = 0;
    size_t start = 0;
    for (size_t i = 0; i < len && idx < count; i++) {
        if (joined[i] == '\0') {
            size_t piece_len = i - start;
            char* piece = (char*)malloc(piece_len + 1);
            memcpy(piece, joined + start, piece_len);
            piece[piece_len] = '\0';
            out[idx++] = piece;
            start = i + 1;
        }
    }
    out[idx] = NULL;
    *out_count = idx;
    return out;
}

static void kqvm_proc_free_lines(char** lines, int count) {
    for (int i = 0; i < count; i++) {
        free(lines[i]);
    }
    free(lines);
}

/* Reads a string argument at `offset` into a heap copy (NUL-terminated);
 * returns NULL for a non-STRING/oversized argument (caller treats that as
 * empty).
 */
static char* kqvm_proc_read_string_copy_len(kqvm_cpu_t* cpu, size_t offset, size_t* out_delta, size_t* out_len) {
    *out_len = 0;
    kqvm_val_t v = kqvm_native_read_stack(cpu, offset, out_delta);
    if (v.tag != KQVM_TYPE_STRING) {
        return NULL;
    }
    uint32_t len;
    const uint8_t* bytes = kqvm_string_bytes(cpu->mem, v.as.u64, &len);
    if (bytes == NULL) {
        return NULL;
    }
    char* copy = (char*)malloc((size_t)len + 1);
    memcpy(copy, bytes, len);
    copy[len] = '\0';
    *out_len = len;
    return copy;
}

static char* kqvm_proc_read_string_copy(kqvm_cpu_t* cpu, size_t offset, size_t* out_delta) {
    size_t len;
    return kqvm_proc_read_string_copy_len(cpu, offset, out_delta, &len);
}

/* ---- Spawn --------------------------------------------------------------
 * proc_start(prog, args_joined, env_keys_joined, env_vals_joined, cwd,
 *             stdin_mode, stdout_mode, stderr_mode, is_shell) -> int64;
 * proc_start_group(the same..., new_group) -> int64, the same with the
 * choice of a process group of the child's own (pal_spawn_spec_t.new_group).
 * Routed through the blocking mechanism (a spawn may wait on the
 * system): fork/exec/PATH-resolution contention is
 * bounded in practice but not instantaneous by contract.
 */
typedef struct {
    char* prog;
    char** args;
    int args_count;
    char** env_keys;
    int env_count;
    char** env_vals;
    char* cwd;
    int32_t stdin_mode;
    int32_t stdout_mode;
    int32_t stderr_mode;
    int is_shell;
    int new_group;
    int on_pty;    /* proc_pty_start: on a pseudo-terminal of pty_cols x pty_rows */
    int32_t pty_cols;
    int32_t pty_rows;
} kqvm_proc_start_ctx_t;

static void kqvm_proc_start_ctx_free(kqvm_proc_start_ctx_t* ctx) {
    free(ctx->prog);
    kqvm_proc_free_lines(ctx->args, ctx->args_count);
    kqvm_proc_free_lines(ctx->env_keys, ctx->env_count);
    kqvm_proc_free_lines(ctx->env_vals, ctx->env_count);
    free(ctx->cwd);
    free(ctx);
}

static kqvm_val_t kqvm_proc_start_work(kqvm_cpu_t* cpu, void* raw_ctx, int* out_faulted) {
    (void)cpu;
    kqvm_proc_start_ctx_t* ctx = (kqvm_proc_start_ctx_t*)raw_ctx;
    *out_faulted = 0;

    /* envp: an empty joined key list means "inherit the real environment"
     * (the child gets this process's environment -- see this file's
     * own top comment).
     */
    char** envp = NULL;
    if (ctx->env_count > 0) {
        envp = (char**)malloc((size_t)ctx->env_count * sizeof(char*));
        for (int i = 0; i < ctx->env_count; i++) {
            size_t klen = strlen(ctx->env_keys[i]);
            size_t vlen = strlen(ctx->env_vals[i]);
            char* kv = (char*)malloc(klen + 1 + vlen + 1);
            memcpy(kv, ctx->env_keys[i], klen);
            kv[klen] = '=';
            memcpy(kv + klen + 1, ctx->env_vals[i], vlen);
            kv[klen + 1 + vlen] = '\0';
            envp[i] = kv;
        }
    }

    pal_spawn_spec_t spec;
    spec.program = ctx->prog;
    spec.args = (const char* const*)ctx->args;
    spec.arg_count = ctx->args_count;
    spec.env = (const char* const*)envp;
    spec.env_count = ctx->env_count;
    spec.cwd = ctx->cwd;
    spec.shell = ctx->is_shell;
    spec.new_group = ctx->new_group;
    spec.stdio[0] = ctx->stdin_mode;
    spec.stdio[1] = ctx->stdout_mode;
    spec.stdio[2] = ctx->stderr_mode;

    /* Flush stdout before the child starts, or its own output lands AHEAD of
     * everything this process has produced so far.
     *
     * `io.println` and every `io.stream` console writer go through one
     * `stdout` FILE*, which is FULLY buffered whenever stdout is a pipe --
     * which is exactly what a test harness gives it. The child inherits fd 1
     * and writes immediately, while the parent's buffered bytes are still
     * unwritten, so a `sh.eval("echo ...")` (a real /bin/echo -- the shell
     * module has no echo builtin) moved its line from position 27 to
     * position 1 of `modules/shell/basics`. Flushing first keeps the
     * output in the order the program wrote it.
     *
     * The flush belongs to the PARENT, before the spawn (on POSIX, before the
     * fork: after it the buffer is duplicated, and flushing in the child would
     * print the parent's pending output a second time).
     */
    pal_flush_stdout();

    int parent_fds[3] = {-1, -1, -1};
    pal_pty_t* pty = NULL;
    pal_process_t* proc = ctx->on_pty ? pal_pty_spawn(&spec, ctx->pty_cols, ctx->pty_rows, &pty)
                                      : pal_process_spawn(&spec, parent_fds);
    int cause = errno; /* why the spawn failed: kqvm_cpu_blocking_start reads it after this work */

    if (envp != NULL) {
        for (int i = 0; i < ctx->env_count; i++) {
            free(envp[i]);
        }
        free(envp);
    }
    kqvm_proc_start_ctx_free(ctx);
    if (proc == NULL) {
        errno = cause;
        return kqvm_val_i64(KQVM_TYPE_INT64, -1);
    }

    kqvm_proc_child_t* c = (kqvm_proc_child_t*)malloc(sizeof(kqvm_proc_child_t));
    c->proc = proc;
    c->pty = pty;
    c->stdin_fd = parent_fds[0];
    c->stdout_fd = parent_fds[1];
    c->stderr_fd = parent_fds[2];
    c->reaped = 0;
    c->exit_code = 0;
    c->have_comm = 0;
    c->comm_stdout = NULL;
    c->comm_stdout_len = 0;
    c->comm_stderr = NULL;
    c->comm_stderr_len = 0;
    c->refs = 0;

    pal_mutex_lock(g_kqvm_proc_mutex);
    int64_t handle = kqvm_proc_table_add_locked(c);
    pal_mutex_unlock(g_kqvm_proc_mutex);
    return kqvm_val_i64(KQVM_TYPE_INT64, handle);
}

static int kqvm_native_proc_start_common(kqvm_cpu_t* cpu, uint32_t native_id, int with_group) {
    if (kqvm_cpu_blocking_resume(cpu, native_id)) {
        return 1;
    }
    kqvm_native_os_error_clear(cpu); /* the work's own cause comes with its result */
    size_t d0;
    char* prog = kqvm_proc_read_string_copy(cpu, 0, &d0);
    size_t d1;
    size_t args_len, keys_len, vals_len; /* the real lengths: the fields end with NULs */
    char* args_joined = kqvm_proc_read_string_copy_len(cpu, d0, &d1, &args_len);
    size_t d2;
    char* env_keys_joined = kqvm_proc_read_string_copy_len(cpu, d0 + d1, &d2, &keys_len);
    size_t d3;
    char* env_vals_joined = kqvm_proc_read_string_copy_len(cpu, d0 + d1 + d2, &d3, &vals_len);
    size_t d4;
    char* cwd = kqvm_proc_read_string_copy(cpu, d0 + d1 + d2 + d3, &d4);
    size_t off5 = d0 + d1 + d2 + d3 + d4;
    size_t d5;
    kqvm_val_t stdin_v = kqvm_native_read_stack(cpu, off5, &d5);
    size_t off6 = off5 + d5;
    size_t d6;
    kqvm_val_t stdout_v = kqvm_native_read_stack(cpu, off6, &d6);
    size_t off7 = off6 + d6;
    size_t d7;
    kqvm_val_t stderr_v = kqvm_native_read_stack(cpu, off7, &d7);
    size_t off8 = off7 + d7;
    size_t d8;
    kqvm_val_t shell_v = kqvm_native_read_stack(cpu, off8, &d8);
    size_t delta = off8 + d8;
    int new_group = 0;
    if (with_group) {
        size_t d9;
        kqvm_val_t group_v = kqvm_native_read_stack(cpu, delta, &d9);
        new_group = (group_v.as.i64 != 0);
        delta += d9;
    }

    kqvm_proc_start_ctx_t* ctx = (kqvm_proc_start_ctx_t*)malloc(sizeof(kqvm_proc_start_ctx_t));
    ctx->prog = (prog != NULL) ? prog : (char*)calloc(1, 1);
    ctx->args = kqvm_proc_split_fields(args_joined ? args_joined : "", args_len, &ctx->args_count);
    ctx->env_keys = kqvm_proc_split_fields(env_keys_joined ? env_keys_joined : "", keys_len, &ctx->env_count);
    {
        int env_vals_count = 0;
        ctx->env_vals = kqvm_proc_split_fields(env_vals_joined ? env_vals_joined : "", vals_len, &env_vals_count);
    }
    ctx->cwd = (cwd != NULL) ? cwd : (char*)calloc(1, 1);
    ctx->stdin_mode = (int32_t)stdin_v.as.i64;
    ctx->stdout_mode = (int32_t)stdout_v.as.i64;
    ctx->stderr_mode = (int32_t)stderr_v.as.i64;
    ctx->is_shell = (shell_v.as.i64 != 0);
    ctx->new_group = new_group;
    ctx->on_pty = 0;
    ctx->pty_cols = 0;
    ctx->pty_rows = 0;

    free(args_joined);
    free(env_keys_joined);
    free(env_vals_joined);

    return kqvm_cpu_blocking_start(cpu, native_id, 1, delta, kqvm_proc_start_work, ctx);
}

static int kqvm_native_proc_start(kqvm_cpu_t* cpu) {
    return kqvm_native_proc_start_common(cpu, KQVM_NATIVE_ID_PROC_START, 0);
}

static int kqvm_native_proc_start_group(kqvm_cpu_t* cpu) {
    return kqvm_native_proc_start_common(cpu, KQVM_NATIVE_ID_PROC_START_GROUP, 1);
}

/* ---- Wait / try_wait ----------------------------------------------------
 * Both routed through the blocking mechanism (the child's own lifetime is
 * externally controlled: a wait may last as long as the child
 * runs).
 */
/* How long a wait on a child on a pseudo-terminal waits for its output before it looks at
 * the child again. */
#define KQVM_PROC_PTY_WAIT_SLICE_MS 10

/* One step of a wait on `c`: 1 once it has ended (reaped, its status kept), else 0 after
 * `ms` at most. A child on a pseudo-terminal has its output read meanwhile, and kept for
 * its PtyReader (pal_pty_keep): unread, it would hold the child up -- past the terminal's
 * buffer on every system, and at its exit under macOS, which ends a process only once
 * its terminal was emptied. */
static int kqvm_proc_wait_step(kqvm_proc_child_t* c, int64_t ms) {
    int32_t code;
    if (c->reaped) {
        return 1;
    }
    int polled = pal_process_poll(c->proc, &code);
    if (polled == 1) {
        c->reaped = 1;
        c->exit_code = code;
        return 1;
    }
    if (polled < 0) {
        c->reaped = 1;
        c->exit_code = -1;
        return 1;
    }
    if (c->pty != NULL) {
        pal_pty_keep(c->pty, ms);
    } else {
        pal_sleep_ms((uint32_t)ms);
    }
    return 0;
}

static kqvm_val_t kqvm_proc_wait_work(kqvm_cpu_t* cpu, void* raw_ctx, int* out_faulted) {
    (void)cpu;
    kqvm_proc_child_t* c = (kqvm_proc_child_t*)raw_ctx;
    *out_faulted = 0;
    if (c->pty != NULL) {
        while (!kqvm_proc_wait_step(c, KQVM_PROC_PTY_WAIT_SLICE_MS)) {
        }
    } else if (!c->reaped) {
        int32_t code;
        c->reaped = 1;
        c->exit_code = pal_process_wait(c->proc, &code) ? code : -1;
    }
    return kqvm_val_i64(KQVM_TYPE_INT32, c->exit_code);
}

static int kqvm_native_proc_wait(kqvm_cpu_t* cpu) {
    if (kqvm_cpu_blocking_resume(cpu, KQVM_NATIVE_ID_PROC_WAIT)) {
        return 1;
    }
    size_t d0;
    kqvm_val_t handle_v = kqvm_native_read_stack(cpu, 0, &d0);

    pal_mutex_lock(g_kqvm_proc_mutex);
    kqvm_proc_child_t* c = kqvm_proc_table_get_locked(handle_v.as.i64);
    pal_mutex_unlock(g_kqvm_proc_mutex);
    if (c == NULL) {
        kqvm_native_write_stack(cpu, d0, kqvm_val_i64(KQVM_TYPE_INT32, -1));
        return 1;
    }
    return kqvm_cpu_blocking_start(cpu, KQVM_NATIVE_ID_PROC_WAIT, 1, d0, kqvm_proc_wait_work, c);
}

typedef struct {
    kqvm_proc_child_t* c;
    int64_t timeout_ms;
} kqvm_proc_try_wait_ctx_t;

static kqvm_val_t kqvm_proc_try_wait_work(kqvm_cpu_t* cpu, void* raw_ctx, int* out_faulted) {
    (void)cpu;
    kqvm_proc_try_wait_ctx_t* ctx = (kqvm_proc_try_wait_ctx_t*)raw_ctx;
    kqvm_proc_child_t* c = ctx->c;
    int64_t timeout_ms = ctx->timeout_ms;
    if (timeout_ms < 0) {
        timeout_ms = 0;
    }
    pal_free(ctx);
    *out_faulted = 0;

    if (c->reaped) {
        return kqvm_val_bool(1);
    }
    uint64_t deadline = pal_time_monotonic_ns() + (uint64_t)timeout_ms * 1000000ULL;
    for (;;) {
        int32_t code;
        if (c->pty != NULL) {
            uint64_t now = pal_time_monotonic_ns();
            int64_t left = now >= deadline ? 0 : (int64_t)((deadline - now) / 1000000ULL);
            if (kqvm_proc_wait_step(c, left < KQVM_PROC_PTY_WAIT_SLICE_MS ? left : KQVM_PROC_PTY_WAIT_SLICE_MS)) {
                return kqvm_val_bool(1);
            }
        } else if (pal_process_poll(c->proc, &code) == 1) {
            c->reaped = 1;
            c->exit_code = code;
            return kqvm_val_bool(1);
        }
        if (pal_time_monotonic_ns() >= deadline) {
            return kqvm_val_bool(0);
        }
        if (c->pty == NULL) {
            pal_sleep_ms(5);
        }
    }
}

static int kqvm_native_proc_try_wait(kqvm_cpu_t* cpu) {
    if (kqvm_cpu_blocking_resume(cpu, KQVM_NATIVE_ID_PROC_TRY_WAIT)) {
        return 1;
    }
    size_t d0;
    kqvm_val_t handle_v = kqvm_native_read_stack(cpu, 0, &d0);
    size_t d1;
    kqvm_val_t timeout_v = kqvm_native_read_stack(cpu, d0, &d1);
    size_t delta = d0 + d1;

    pal_mutex_lock(g_kqvm_proc_mutex);
    kqvm_proc_child_t* c = kqvm_proc_table_get_locked(handle_v.as.i64);
    pal_mutex_unlock(g_kqvm_proc_mutex);
    if (c == NULL) {
        kqvm_native_write_stack(cpu, delta, kqvm_val_bool(0));
        return 1;
    }
    kqvm_proc_try_wait_ctx_t* ctx = (kqvm_proc_try_wait_ctx_t*)pal_alloc(sizeof(kqvm_proc_try_wait_ctx_t));
    ctx->c = c;
    ctx->timeout_ms = timeout_v.as.i64;
    return kqvm_cpu_blocking_start(cpu, KQVM_NATIVE_ID_PROC_TRY_WAIT, 1, delta, kqvm_proc_try_wait_work, ctx);
}

/* ---- Terminate ------------------------------------------------------------
 * proc_terminate(handle, grace_ms) -> bool: SIGTERM to the child's process group
 * (pal_process_terminate), then up to `grace_ms` for the whole group to end --
 * the child is reaped meanwhile, so that its exit leaves only what it started
 * to wait for -- and SIGKILL to the group past it (pal_process_kill). True once
 * that is done; false when the SIGTERM could not be sent (the os error says why).
 * Blocking: the grace is the caller's to choose.
 */
typedef struct {
    kqvm_proc_child_t* c;
    int64_t grace_ms;
} kqvm_proc_terminate_ctx_t;

static kqvm_val_t kqvm_proc_terminate_work(kqvm_cpu_t* cpu, void* raw_ctx, int* out_faulted) {
    (void)cpu;
    kqvm_proc_terminate_ctx_t* ctx = (kqvm_proc_terminate_ctx_t*)raw_ctx;
    kqvm_proc_child_t* c = ctx->c;
    int64_t grace_ms = ctx->grace_ms < 0 ? 0 : ctx->grace_ms;
    pal_free(ctx);
    *out_faulted = 0;

    if (!pal_process_terminate(c->proc)) {
        return kqvm_val_bool(0);   /* errno: kqvm_cpu_blocking_start reads it after this work */
    }
    uint64_t deadline = pal_time_monotonic_ns() + (uint64_t)grace_ms * 1000000ULL;
    for (;;) {
        int32_t code;
        if (!c->reaped && pal_process_poll(c->proc, &code) == 1) {
            c->reaped = 1;
            c->exit_code = code;
        }
        if (!pal_process_group_alive(c->proc)) {
            return kqvm_val_bool(1);
        }
        if (pal_time_monotonic_ns() >= deadline) {
            break;
        }
        if (c->pty != NULL) {
            pal_pty_keep(c->pty, 5);   /* unread, its output would hold the group up */
        } else {
            pal_sleep_ms(5);
        }
    }
    (void)pal_process_kill(c->proc);   /* a group that ended meanwhile has nothing to kill */
    return kqvm_val_bool(1);
}

static int kqvm_native_proc_terminate(kqvm_cpu_t* cpu) {
    if (kqvm_cpu_blocking_resume(cpu, KQVM_NATIVE_ID_PROC_TERMINATE)) {
        return 1;
    }
    kqvm_native_os_error_clear(cpu); /* the work's own cause comes with its result */
    size_t d0;
    kqvm_val_t handle_v = kqvm_native_read_stack(cpu, 0, &d0);
    size_t d1;
    kqvm_val_t grace_v = kqvm_native_read_stack(cpu, d0, &d1);
    size_t delta = d0 + d1;

    pal_mutex_lock(g_kqvm_proc_mutex);
    kqvm_proc_child_t* c = kqvm_proc_table_get_locked(handle_v.as.i64);
    pal_mutex_unlock(g_kqvm_proc_mutex);
    if (c == NULL) {
        kqvm_native_write_stack(cpu, delta, kqvm_val_bool(0));
        return 1;
    }
    kqvm_proc_terminate_ctx_t* ctx = (kqvm_proc_terminate_ctx_t*)pal_alloc(sizeof(kqvm_proc_terminate_ctx_t));
    ctx->c = c;
    ctx->grace_ms = grace_v.as.i64;
    return kqvm_cpu_blocking_start(cpu, KQVM_NATIVE_ID_PROC_TERMINATE, 1, delta, kqvm_proc_terminate_work, ctx);
}

/* ---- Kill / signal / pid (plain, never blocking) ------------------------ */

static int kqvm_native_proc_kill(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t handle_v = kqvm_native_read_stack(cpu, 0, &d0);
    pal_mutex_lock(g_kqvm_proc_mutex);
    kqvm_proc_child_t* c = kqvm_proc_table_get_locked(handle_v.as.i64);
    pal_mutex_unlock(g_kqvm_proc_mutex);
    kqvm_native_os_error_begin(cpu);
    int ok = (c != NULL) && pal_process_kill(c->proc);
    if (c != NULL && !ok) {
        kqvm_native_os_error_capture(cpu);
    }
    kqvm_native_write_stack(cpu, d0, kqvm_val_bool(ok));
    return 1;
}

static int kqvm_native_proc_signal(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t handle_v = kqvm_native_read_stack(cpu, 0, &d0);
    size_t d1;
    kqvm_val_t sig_v = kqvm_native_read_stack(cpu, d0, &d1);
    size_t delta = d0 + d1;

    pal_mutex_lock(g_kqvm_proc_mutex);
    kqvm_proc_child_t* c = kqvm_proc_table_get_locked(handle_v.as.i64);
    pal_mutex_unlock(g_kqvm_proc_mutex);
    /* The platform's own signal number, looked up by NAME (pal_signal_os_number:
     * SIGUSR1 is 30 on macOS, 10 on Linux) -- never a hardcoded number. */
    int os_sig = pal_signal_os_number((int32_t)sig_v.as.i64);
    kqvm_native_os_error_begin(cpu);
    int ok = (c != NULL) && (os_sig >= 0) && pal_process_signal(c->proc, os_sig);
    if (c != NULL && os_sig >= 0 && !ok) {
        kqvm_native_os_error_capture(cpu);
    }
    kqvm_native_write_stack(cpu, delta, kqvm_val_bool(ok));
    return 1;
}

static int kqvm_native_proc_pid(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t handle_v = kqvm_native_read_stack(cpu, 0, &d0);
    pal_mutex_lock(g_kqvm_proc_mutex);
    kqvm_proc_child_t* c = kqvm_proc_table_get_locked(handle_v.as.i64);
    pal_mutex_unlock(g_kqvm_proc_mutex);
    int32_t pid = (c != NULL) ? (int32_t)pal_process_id(c->proc) : -1;
    kqvm_native_write_stack(cpu, d0, kqvm_val_i64(KQVM_TYPE_INT32, pid));
    return 1;
}

/* proc_signal_of(handle) -> int32: the signal the VM ended an ended child with where its
 * exit status cannot say it (pal_process_end_signal), 0 otherwise. */
static int kqvm_native_proc_signal_of(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t handle_v = kqvm_native_read_stack(cpu, 0, &d0);
    pal_mutex_lock(g_kqvm_proc_mutex);
    kqvm_proc_child_t* c = kqvm_proc_table_get_locked(handle_v.as.i64);
    int32_t sig = (c != NULL) ? (int32_t)pal_process_end_signal(c->proc) : 0;
    pal_mutex_unlock(g_kqvm_proc_mutex);
    kqvm_native_write_stack(cpu, d0, kqvm_val_i64(KQVM_TYPE_INT32, sig));
    return 1;
}

/* ---- Pipes ---------------------------------------------------------------
 * `proc_pipe_read` is routed through the blocking mechanism (a pipe stays
 * empty for as long as the child writes nothing) and is a
 * GENUINELY blocking `read(2)` at the OS level -- the parent's own pipe
 * fd is deliberately left in its default BLOCKING mode (never
 * O_NONBLOCK, which would return "" at once whenever nothing was
 * queued yet). `io.stream.Reader.read_all`
 * (ChildStdout's own base class, process.kq/stream.kq) loops calling
 * `read` until it gets BACK an empty string, treating that as EOF --
 * with a non-blocking read, a transient "nothing written YET" (the
 * child simply hasn't gotten around to it) is indistinguishable from
 * true EOF and stops the loop early, silently truncating the captured
 * output (the conformance program's `cat_echoed` check covers it).
 * A non-blocking read only LOOKS right when the child happens to
 * have written everything before `read_all` runs -- the piped `cat`
 * in the conformance program almost always has already produced its
 * output, or even exited, by then -- so the truncation is a timing
 * accident waiting to happen, not a safe behaviour: on a busy machine
 * or with a slower child the EAGAIN path loses data, and nothing
 * reports it. A blocking read here is safe (the
 * mechanism's own worker thread, or -- with no concurrent scheduler --
 * this whole native call already yields nothing else to run anyway) and
 * still bounded in practice by however long the child takes to write
 * something or close its own end.
 */
typedef struct {
    int fd;
    int32_t max_bytes;
} kqvm_proc_pipe_read_ctx_t;

static kqvm_val_t kqvm_proc_pipe_read_work(kqvm_cpu_t* cpu, void* raw_ctx, int* out_faulted) {
    kqvm_proc_pipe_read_ctx_t* ctx = (kqvm_proc_pipe_read_ctx_t*)raw_ctx;
    int fd = ctx->fd;
    int32_t max_bytes = ctx->max_bytes;
    pal_free(ctx);
    *out_faulted = 0;

    if (fd < 0 || max_bytes <= 0) {
        uint64_t addr = kqvm_cpu_alloc_string_result(cpu, NULL, 0);
        return kqvm_val_address(KQVM_TYPE_STRING, addr);
    }
    char* buf = (char*)pal_alloc((size_t)max_bytes);
    long got = pal_fd_read(fd, buf, (size_t)max_bytes);
    uint64_t addr;
    if (got > 0) {
        addr = kqvm_cpu_alloc_string_result(cpu, buf, (size_t)got);
    } else {
        addr = kqvm_cpu_alloc_string_result(cpu, NULL, 0);
    }
    pal_free(buf);
    return kqvm_val_address(KQVM_TYPE_STRING, addr);
}

/* proc_pipe_read(handle, stream_id, max) -> string. stream_id: 0=stdout,
 * 1=stderr (Child's own numbering, distinct from proc_pipe_close's own
 * 0=stdin/1=stdout/2=stderr -- both fixed by process.kq).
 */
static int kqvm_native_proc_pipe_read(kqvm_cpu_t* cpu) {
    if (kqvm_cpu_blocking_resume(cpu, KQVM_NATIVE_ID_PROC_PIPE_READ)) {
        return 1;
    }
    size_t d0;
    kqvm_val_t handle_v = kqvm_native_read_stack(cpu, 0, &d0);
    size_t d1;
    kqvm_val_t stream_v = kqvm_native_read_stack(cpu, d0, &d1);
    size_t d2;
    kqvm_val_t max_v = kqvm_native_read_stack(cpu, d0 + d1, &d2);
    size_t delta = d0 + d1 + d2;

    pal_mutex_lock(g_kqvm_proc_mutex);
    kqvm_proc_child_t* c = kqvm_proc_table_get_locked(handle_v.as.i64);
    int fd = -1;
    if (c != NULL) {
        fd = (stream_v.as.i64 == 0) ? c->stdout_fd : c->stderr_fd;
    }
    pal_mutex_unlock(g_kqvm_proc_mutex);

    if (fd < 0) {
        /* Unknown handle or that stream isn't piped -- answered "" at
         * once, synchronously, no blocking call
         * made at all.
         */
        uint64_t addr = kqvm_cpu_alloc_string_result(cpu, NULL, 0);
        kqvm_native_write_stack(cpu, delta, kqvm_val_address(KQVM_TYPE_STRING, addr));
        return 1;
    }

    kqvm_proc_pipe_read_ctx_t* ctx = (kqvm_proc_pipe_read_ctx_t*)pal_alloc(sizeof(kqvm_proc_pipe_read_ctx_t));
    ctx->fd = fd;
    ctx->max_bytes = (int32_t)max_v.as.i64;
    return kqvm_cpu_blocking_start(cpu, KQVM_NATIVE_ID_PROC_PIPE_READ, 1, delta, kqvm_proc_pipe_read_work, ctx);
}

/* proc_pipe_write(handle, data: string) -> int32 (bytes written). */
static int kqvm_native_proc_pipe_write(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t handle_v = kqvm_native_read_stack(cpu, 0, &d0);
    size_t d1;
    kqvm_val_t data_v = kqvm_native_read_stack(cpu, d0, &d1);
    size_t delta = d0 + d1;

    pal_mutex_lock(g_kqvm_proc_mutex);
    kqvm_proc_child_t* c = kqvm_proc_table_get_locked(handle_v.as.i64);
    int fd = (c != NULL) ? c->stdin_fd : -1;
    pal_mutex_unlock(g_kqvm_proc_mutex);

    int32_t written = 0;
    if (fd >= 0 && data_v.tag == KQVM_TYPE_STRING) {
        uint32_t len;
        const uint8_t* bytes = kqvm_string_bytes(cpu->mem, data_v.as.u64, &len);
        if (bytes != NULL && len > 0) {
            written = pal_fd_write_all(fd, bytes, len) ? (int32_t)len : 0;
        }
    }
    kqvm_native_write_stack(cpu, delta, kqvm_val_i64(KQVM_TYPE_INT32, written));
    return 1;
}

/* proc_pipe_close(handle, stream_id) -> void. stream_id: 0=stdin,
 * 1=stdout, 2=stderr.
 */
static int kqvm_native_proc_pipe_close(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t handle_v = kqvm_native_read_stack(cpu, 0, &d0);
    size_t d1;
    kqvm_val_t stream_v = kqvm_native_read_stack(cpu, d0, &d1);
    (void)d1;

    pal_mutex_lock(g_kqvm_proc_mutex);
    kqvm_proc_child_t* c = kqvm_proc_table_get_locked(handle_v.as.i64);
    if (c != NULL) {
        int64_t sid = stream_v.as.i64;
        int* fd_slot = (sid == 0) ? &c->stdin_fd : ((sid == 1) ? &c->stdout_fd : &c->stderr_fd);
        if (*fd_slot >= 0) {
            pal_fd_close(*fd_slot);
            *fd_slot = -1;
        }
    }
    pal_mutex_unlock(g_kqvm_proc_mutex);
    return 1;
}

/* ---- Communicate / take_output ------------------------------------------ */

/* Drains stdout+stderr concurrently, then reaps the child; caches both for
 * proc_take_output. `timeout_ms` < 0: no limit (poll(2) on both fds at once).
 * Otherwise the whole of it -- reading and reaping -- within `timeout_ms`:
 * 0 when the time ran out (the child left running, the end of the bytes read so far
 * kept for the next drain, which goes on from them -- the caller kills the child
 * and drains again), 1 when done. */
/* What a timed drain keeps of one stream: a child that writes
 * without a pause (`yes` writes gigabytes a second) must not fill the VM's
 * memory before its delay runs out. Past it the stream is no longer read: the
 * child blocks on its full pipe, the delay runs out, and the caller kills it
 * (ProcessTimeoutException). An untimed drain keeps everything. */
#define KQVM_PROC_TIMED_KEEP_MAX ((size_t)64u * 1024u * 1024u)

/* What a drain that ran out of time keeps of each stream: its end. It is handed
 * to the program in ProcessOutputTimeoutException, on a heap that may be the
 * default 1 MiB: all that a child wrote in a loop would not fit there. */
#define KQVM_PROC_PARTIAL_KEEP_MAX ((size_t)64u * 1024u)

/* The last bytes of `buf` moved to its start, at most KQVM_PROC_PARTIAL_KEEP_MAX
 * and not from the middle of a UTF-8 character (a cut one would make the whole
 * text ill-formed, and decoded byte by byte). The new length. */
static size_t kqvm_proc_keep_end(uint8_t* buf, size_t len) {
    if (len <= KQVM_PROC_PARTIAL_KEEP_MAX) {
        return len;
    }
    size_t from = len - KQVM_PROC_PARTIAL_KEEP_MAX;
    for (int i = 0; i < 3 && from < len && (buf[from] & 0xC0) == 0x80; i++) {
        from++;
    }
    memmove(buf, buf + from, len - from);
    return len - from;
}

/* A timed drain that ran out of time: the end of what it read, left for the next one.
 * Not for proc_take_output yet (`have_comm` stays unset); freed with the entry. */
static void kqvm_proc_keep_partial(kqvm_proc_child_t* c, uint8_t* const bufs[2], const size_t lens[2]) {
    pal_mutex_lock(g_kqvm_proc_mutex);
    free(c->comm_stdout);
    free(c->comm_stderr);
    c->comm_stdout = bufs[0];
    c->comm_stdout_len = kqvm_proc_keep_end(bufs[0], lens[0]);
    c->comm_stderr = bufs[1];
    c->comm_stderr_len = kqvm_proc_keep_end(bufs[1], lens[1]);
    pal_mutex_unlock(g_kqvm_proc_mutex);
}

static int kqvm_proc_drain(kqvm_proc_child_t* c, int64_t timeout_ms) {
    int fds[2] = {c->stdout_fd, c->stderr_fd};
    /* What an earlier drain kept (kqvm_proc_keep_partial) is read on from. */
    pal_mutex_lock(g_kqvm_proc_mutex);
    uint8_t* bufs[2] = {c->comm_stdout, c->comm_stderr};
    size_t lens[2] = {c->comm_stdout_len, c->comm_stderr_len};
    c->comm_stdout = NULL;
    c->comm_stdout_len = 0;
    c->comm_stderr = NULL;
    c->comm_stderr_len = 0;
    pal_mutex_unlock(g_kqvm_proc_mutex);
    size_t caps[2] = {lens[0], lens[1]};
    int open_count = (fds[0] >= 0 ? 1 : 0) + (fds[1] >= 0 ? 1 : 0);
    uint64_t deadline = (timeout_ms >= 0) ? pal_time_monotonic_ns() + (uint64_t)timeout_ms * 1000000ULL : 0;

    while (open_count > 0) {
        int wait_fds[2];
        int readable[2] = {0, 0};
        int n = 0;
        int idx_map[2];
        for (int i = 0; i < 2; i++) {
            if (fds[i] >= 0 && (timeout_ms < 0 || lens[i] < KQVM_PROC_TIMED_KEEP_MAX)) {
                wait_fds[n] = fds[i];
                idx_map[n] = i;
                n++;
            }
        }
        if (n == 0) {
            /* Timed, and every open stream is at its bound: only the delay is left. */
            uint64_t now = pal_time_monotonic_ns();
            if (now >= deadline) {
                kqvm_proc_keep_partial(c, bufs, lens);
                return 0;
            }
            uint64_t left_ms = (deadline - now) / 1000000ULL;
            pal_sleep_ms((uint32_t)(left_ms < 10 ? (left_ms > 0 ? left_ms : 1) : 10));
            continue;
        }
        if (timeout_ms < 0) {
            if (pal_fd_wait_readable(wait_fds, n, readable) < 0) {
                break;
            }
        } else {
            /* Bounded: the deadline first (a child that writes without a pause
             * always has bytes waiting), then ask each fd, then wait on the
             * first one a short slice -- pal_fd_ready is the portable bounded
             * wait (POSIX and Windows). */
            if (pal_time_monotonic_ns() >= deadline) {
                kqvm_proc_keep_partial(c, bufs, lens);
                return 0;
            }
            int any = 0;
            for (int k = 0; k < n; k++) {
                readable[k] = pal_fd_ready(wait_fds[k], 0);
                any = any || readable[k];
            }
            if (!any) {
                uint64_t now = pal_time_monotonic_ns();
                if (now >= deadline) {
                    kqvm_proc_keep_partial(c, bufs, lens);
                    return 0;
                }
                int64_t left_ms = (int64_t)((deadline - now) / 1000000ULL);
                readable[0] = pal_fd_ready(wait_fds[0], left_ms < 10 ? left_ms : 10);
                if (!readable[0]) {
                    continue;
                }
            }
        }
        for (int k = 0; k < n; k++) {
            int i = idx_map[k];
            if (readable[k]) {
                char chunk[4096];
                long got = pal_fd_read(fds[i], chunk, sizeof(chunk));
                if (got > 0) {
                    if (lens[i] + (size_t)got > caps[i]) {
                        size_t new_cap = (caps[i] == 0) ? 4096 : caps[i] * 2;
                        while (new_cap < lens[i] + (size_t)got) {
                            new_cap *= 2;
                        }
                        bufs[i] = (uint8_t*)realloc(bufs[i], new_cap);
                        caps[i] = new_cap;
                    }
                    memcpy(bufs[i] + lens[i], chunk, (size_t)got);
                    lens[i] += (size_t)got;
                } else {
                    /* EOF (0) or a real error -- either way this fd is done,
                     * and closed now, as Popen.communicate does: left open
                     * until the VM exits, every output() would leak two pipe ends
                     * (1024 descriptors under systemd's default limit). */
                    pal_mutex_lock(g_kqvm_proc_mutex);
                    int* slot = (i == 0) ? &c->stdout_fd : &c->stderr_fd;
                    if (*slot == fds[i]) {
                        pal_fd_close(*slot);
                        *slot = -1;
                    }
                    pal_mutex_unlock(g_kqvm_proc_mutex);
                    fds[i] = -1;
                    open_count--;
                }
            }
        }
    }

    if (!c->reaped) {
        int32_t code;
        if (timeout_ms < 0) {
            c->reaped = 1;
            c->exit_code = pal_process_wait(c->proc, &code) ? code : -1;
        } else {
            /* The pipes closed; the child may still run (it closed them, or
             * passed them on): reap it within what is left. */
            for (;;) {
                int polled = pal_process_poll(c->proc, &code);
                if (polled == 1) {
                    c->reaped = 1;
                    c->exit_code = code;
                    break;
                }
                if (polled < 0) {
                    c->reaped = 1;
                    c->exit_code = -1;
                    break;
                }
                if (pal_time_monotonic_ns() >= deadline) {
                    kqvm_proc_keep_partial(c, bufs, lens);
                    return 0;
                }
                pal_sleep_ms(5);
            }
        }
    }

    c->have_comm = 1;
    free(c->comm_stdout);
    free(c->comm_stderr);
    c->comm_stdout = bufs[0];
    c->comm_stdout_len = lens[0];
    c->comm_stderr = bufs[1];
    c->comm_stderr_len = lens[1];
    return 1;
}

static kqvm_val_t kqvm_proc_communicate_work(kqvm_cpu_t* cpu, void* raw_ctx, int* out_faulted) {
    (void)cpu;
    *out_faulted = 0;
    (void)kqvm_proc_drain((kqvm_proc_child_t*)raw_ctx, -1);
    return kqvm_val_none();
}

/* proc_communicate(handle) -> void. Drains stdout+stderr concurrently and
 * waits for termination, caching both for proc_take_output.
 */
static int kqvm_native_proc_communicate(kqvm_cpu_t* cpu) {
    if (kqvm_cpu_blocking_resume(cpu, KQVM_NATIVE_ID_PROC_COMMUNICATE)) {
        return 1;
    }
    size_t d0;
    kqvm_val_t handle_v = kqvm_native_read_stack(cpu, 0, &d0);
    (void)d0;

    pal_mutex_lock(g_kqvm_proc_mutex);
    kqvm_proc_child_t* c = kqvm_proc_table_get_locked(handle_v.as.i64);
    pal_mutex_unlock(g_kqvm_proc_mutex);
    if (c == NULL) {
        return 1;
    }
    return kqvm_cpu_blocking_start(cpu, KQVM_NATIVE_ID_PROC_COMMUNICATE, 0, 0, kqvm_proc_communicate_work, c);
}

/* proc_communicate_timeout(handle, timeout_ms) -> bool: proc_communicate,
 * within `timeout_ms` -- true when the child ended and both streams were
 * drained in time, false when the time ran out (the child is left running:
 * process.kq kills it, drains it with proc_communicate and throws
 * ProcessOutputTimeoutException). The reference: Popen.communicate(timeout=). */
typedef struct {
    kqvm_proc_child_t* c;
    int64_t timeout_ms;
} kqvm_proc_communicate_timeout_ctx_t;

static kqvm_val_t kqvm_proc_communicate_timeout_work(kqvm_cpu_t* cpu, void* raw_ctx, int* out_faulted) {
    (void)cpu;
    kqvm_proc_communicate_timeout_ctx_t* ctx = (kqvm_proc_communicate_timeout_ctx_t*)raw_ctx;
    kqvm_proc_child_t* c = ctx->c;
    int64_t timeout_ms = ctx->timeout_ms < 0 ? 0 : ctx->timeout_ms;
    pal_free(ctx);
    *out_faulted = 0;
    return kqvm_val_bool(kqvm_proc_drain(c, timeout_ms));
}

static int kqvm_native_proc_communicate_timeout(kqvm_cpu_t* cpu) {
    if (kqvm_cpu_blocking_resume(cpu, KQVM_NATIVE_ID_PROC_COMMUNICATE_TIMEOUT)) {
        return 1;
    }
    size_t d0;
    kqvm_val_t handle_v = kqvm_native_read_stack(cpu, 0, &d0);
    size_t d1;
    kqvm_val_t timeout_v = kqvm_native_read_stack(cpu, d0, &d1);
    size_t delta = d0 + d1;

    pal_mutex_lock(g_kqvm_proc_mutex);
    kqvm_proc_child_t* c = kqvm_proc_table_get_locked(handle_v.as.i64);
    pal_mutex_unlock(g_kqvm_proc_mutex);
    if (c == NULL) {
        kqvm_native_write_stack(cpu, delta, kqvm_val_bool(1));
        return 1;
    }
    kqvm_proc_communicate_timeout_ctx_t* ctx =
        (kqvm_proc_communicate_timeout_ctx_t*)pal_alloc(sizeof(kqvm_proc_communicate_timeout_ctx_t));
    ctx->c = c;
    ctx->timeout_ms = timeout_v.as.i64;
    return kqvm_cpu_blocking_start(cpu, KQVM_NATIVE_ID_PROC_COMMUNICATE_TIMEOUT, 1, delta,
                                  kqvm_proc_communicate_timeout_work, ctx);
}

/* proc_take_output(handle, stream_id) -> array<uint8,0>. stream_id: 0=
 * stdout, 1=stderr. Empty if proc_communicate was never called.
 */
static int kqvm_native_proc_take_output(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t handle_v = kqvm_native_read_stack(cpu, 0, &d0);
    size_t d1;
    kqvm_val_t stream_v = kqvm_native_read_stack(cpu, d0, &d1);
    size_t delta = d0 + d1;

    pal_mutex_lock(g_kqvm_proc_mutex);
    kqvm_proc_child_t* c = kqvm_proc_table_get_locked(handle_v.as.i64);
    const uint8_t* data = NULL;
    size_t len = 0;
    if (c != NULL && c->have_comm) {
        if (stream_v.as.i64 == 0) {
            data = c->comm_stdout;
            len = c->comm_stdout_len;
        } else {
            data = c->comm_stderr;
            len = c->comm_stderr_len;
        }
    }

    /* The captured output is a C buffer: the result may compact the heap to
     * fit. */
    kqvm_val_t result = kqvm_val_none(); /* read only once created (`created`); MSVC C4701 */
    int created = kqvm_native_new_byte_array(cpu, data, len, &result);
    pal_mutex_unlock(g_kqvm_proc_mutex);

    if (!created) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    kqvm_native_write_stack(cpu, delta, result);
    return 1;
}

/* ---- Readiness ----------------------------------------------------------
 * proc_pipe_ready(handle, stream_id, timeout_ms) -> bool: whether a
 * proc_pipe_read on that stream would return at once -- bytes are waiting,
 * or the stream has ended (the read then returns ""). Waits up to
 * `timeout_ms` for either. What lets a program poll a child without the
 * ambiguity of a non-blocking read, where "" means both "nothing yet" and
 * end of stream (see the Pipes comment above): `read` stays blocking and
 * exact, and a caller that must not block asks this first.
 */
typedef struct {
    int fd;
    int64_t timeout_ms;
} kqvm_proc_pipe_ready_ctx_t;

static int kqvm_proc_fd_ready(int fd, int64_t timeout_ms) {
    return pal_fd_ready(fd, timeout_ms); /* end of stream counts: a read returns "" at once */
}

static kqvm_val_t kqvm_proc_pipe_ready_work(kqvm_cpu_t* cpu, void* raw_ctx, int* out_faulted) {
    (void)cpu;
    kqvm_proc_pipe_ready_ctx_t* ctx = (kqvm_proc_pipe_ready_ctx_t*)raw_ctx;
    int ready = kqvm_proc_fd_ready(ctx->fd, ctx->timeout_ms);
    pal_free(ctx);
    *out_faulted = 0;
    return kqvm_val_bool(ready);
}

static int kqvm_native_proc_pipe_ready(kqvm_cpu_t* cpu) {
    if (kqvm_cpu_blocking_resume(cpu, KQVM_NATIVE_ID_PROC_PIPE_READY)) {
        return 1;
    }
    size_t d0;
    kqvm_val_t handle_v = kqvm_native_read_stack(cpu, 0, &d0);
    size_t d1;
    kqvm_val_t stream_v = kqvm_native_read_stack(cpu, d0, &d1);
    size_t d2;
    kqvm_val_t timeout_v = kqvm_native_read_stack(cpu, d0 + d1, &d2);
    size_t delta = d0 + d1 + d2;

    pal_mutex_lock(g_kqvm_proc_mutex);
    kqvm_proc_child_t* c = kqvm_proc_table_get_locked(handle_v.as.i64);
    int fd = -1;
    if (c != NULL) {
        fd = (stream_v.as.i64 == 0) ? c->stdout_fd : c->stderr_fd;
    }
    pal_mutex_unlock(g_kqvm_proc_mutex);

    if (fd < 0) {
        /* Unknown handle or not piped: a read returns "" at once. */
        kqvm_native_write_stack(cpu, delta, kqvm_val_bool(1));
        return 1;
    }
    if (timeout_v.as.i64 <= 0) {
        /* A poll that cannot wait: answered here, no blocking job. */
        kqvm_native_write_stack(cpu, delta, kqvm_val_bool(kqvm_proc_fd_ready(fd, 0)));
        return 1;
    }
    kqvm_proc_pipe_ready_ctx_t* ctx = (kqvm_proc_pipe_ready_ctx_t*)pal_alloc(sizeof(kqvm_proc_pipe_ready_ctx_t));
    ctx->fd = fd;
    ctx->timeout_ms = timeout_v.as.i64;
    return kqvm_cpu_blocking_start(cpu, KQVM_NATIVE_ID_PROC_PIPE_READY, 1, delta, kqvm_proc_pipe_ready_work, ctx);
}

/* ---- Pseudo-terminal -------------------------------------------------------
 * proc_pty_start(prog, args_joined, env_keys_joined, env_vals_joined, cwd,
 *                is_shell, cols, rows) -> int64: proc_start's, the child's three
 * standard streams being a new pseudo-terminal of `cols` x `rows` (pal_pty_spawn).
 * Blocking, as proc_start is.
 */
static int kqvm_native_proc_pty_start(kqvm_cpu_t* cpu) {
    if (kqvm_cpu_blocking_resume(cpu, KQVM_NATIVE_ID_PROC_PTY_START)) {
        return 1;
    }
    kqvm_native_os_error_clear(cpu); /* the work's own cause comes with its result */
    size_t d;
    size_t off = 0;
    char* prog = kqvm_proc_read_string_copy(cpu, off, &d);
    off += d;
    size_t args_len, keys_len, vals_len; /* the real lengths: the fields end with NULs */
    char* args_joined = kqvm_proc_read_string_copy_len(cpu, off, &d, &args_len);
    off += d;
    char* env_keys_joined = kqvm_proc_read_string_copy_len(cpu, off, &d, &keys_len);
    off += d;
    char* env_vals_joined = kqvm_proc_read_string_copy_len(cpu, off, &d, &vals_len);
    off += d;
    char* cwd = kqvm_proc_read_string_copy(cpu, off, &d);
    off += d;
    kqvm_val_t shell_v = kqvm_native_read_stack(cpu, off, &d);
    off += d;
    kqvm_val_t cols_v = kqvm_native_read_stack(cpu, off, &d);
    off += d;
    kqvm_val_t rows_v = kqvm_native_read_stack(cpu, off, &d);
    size_t delta = off + d;

    kqvm_proc_start_ctx_t* ctx = (kqvm_proc_start_ctx_t*)malloc(sizeof(kqvm_proc_start_ctx_t));
    ctx->prog = (prog != NULL) ? prog : (char*)calloc(1, 1);
    ctx->args = kqvm_proc_split_fields(args_joined ? args_joined : "", args_len, &ctx->args_count);
    ctx->env_keys = kqvm_proc_split_fields(env_keys_joined ? env_keys_joined : "", keys_len, &ctx->env_count);
    {
        int env_vals_count = 0;
        ctx->env_vals = kqvm_proc_split_fields(env_vals_joined ? env_vals_joined : "", vals_len, &env_vals_count);
    }
    ctx->cwd = (cwd != NULL) ? cwd : (char*)calloc(1, 1);
    ctx->stdin_mode = KQVM_PROC_STDIO_INHERIT;
    ctx->stdout_mode = KQVM_PROC_STDIO_INHERIT;
    ctx->stderr_mode = KQVM_PROC_STDIO_INHERIT;
    ctx->is_shell = (shell_v.as.i64 != 0);
    ctx->new_group = 0;
    ctx->on_pty = 1;
    ctx->pty_cols = (int32_t)cols_v.as.i64;
    ctx->pty_rows = (int32_t)rows_v.as.i64;

    free(args_joined);
    free(env_keys_joined);
    free(env_vals_joined);

    return kqvm_cpu_blocking_start(cpu, KQVM_NATIVE_ID_PROC_PTY_START, 1, delta, kqvm_proc_start_work, ctx);
}

/* The terminal of `handle`, NULL for an unknown handle or a child on pipes. */
static pal_pty_t* kqvm_proc_pty_of(int64_t handle) {
    pal_mutex_lock(g_kqvm_proc_mutex);
    kqvm_proc_child_t* c = kqvm_proc_table_get_locked(handle);
    pal_pty_t* pty = (c != NULL) ? c->pty : NULL;
    pal_mutex_unlock(g_kqvm_proc_mutex);
    return pty;
}

/* What one proc_pty_read gives at most: `max` is the caller's, and a terminal never has
 * more than a few kilobytes waiting. */
#define KQVM_PROC_PTY_READ_MAX (1024 * 1024)

typedef struct {
    pal_pty_t* pty;
    int32_t max_bytes;
} kqvm_proc_pty_read_ctx_t;

static kqvm_val_t kqvm_proc_pty_bytes(kqvm_cpu_t* cpu, const uint8_t* data, size_t len, int* out_faulted) {
    kqvm_val_t result = kqvm_val_none(); /* read only once created; MSVC C4701 */
    if (!kqvm_native_new_byte_array(cpu, data, len, &result)) {
        *out_faulted = 1;
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return kqvm_val_address(KQVM_TYPE_ADDRESS, 0);
    }
    return result;
}

static kqvm_val_t kqvm_proc_pty_read_work(kqvm_cpu_t* cpu, void* raw_ctx, int* out_faulted) {
    kqvm_proc_pty_read_ctx_t* ctx = (kqvm_proc_pty_read_ctx_t*)raw_ctx;
    pal_pty_t* pty = ctx->pty;
    int32_t max_bytes = ctx->max_bytes > KQVM_PROC_PTY_READ_MAX ? KQVM_PROC_PTY_READ_MAX : ctx->max_bytes;
    pal_free(ctx);
    *out_faulted = 0;

    uint8_t* buf = (uint8_t*)pal_alloc((size_t)max_bytes);
    long got = pal_pty_read(pty, buf, (size_t)max_bytes);
    kqvm_val_t result = kqvm_proc_pty_bytes(cpu, buf, got > 0 ? (size_t)got : 0, out_faulted);
    pal_free(buf);
    return result;
}

/* proc_pty_read(handle, max) -> array<uint8>: what the child wrote to its terminal, `max`
 * bytes at most, waiting for a first byte; empty at the end of the terminal's output
 * (pal_pty_read), once hung up, and for an unknown handle. Blocking.
 */
static int kqvm_native_proc_pty_read(kqvm_cpu_t* cpu) {
    if (kqvm_cpu_blocking_resume(cpu, KQVM_NATIVE_ID_PROC_PTY_READ)) {
        return 1;
    }
    size_t d0;
    kqvm_val_t handle_v = kqvm_native_read_stack(cpu, 0, &d0);
    size_t d1;
    kqvm_val_t max_v = kqvm_native_read_stack(cpu, d0, &d1);
    size_t delta = d0 + d1;

    pal_pty_t* pty = kqvm_proc_pty_of(handle_v.as.i64);
    if (pty == NULL || max_v.as.i64 <= 0) {
        int faulted = 0;
        kqvm_val_t empty = kqvm_proc_pty_bytes(cpu, NULL, 0, &faulted);
        if (faulted) {
            return 0;
        }
        kqvm_native_write_stack(cpu, delta, empty);
        return 1;
    }
    kqvm_proc_pty_read_ctx_t* ctx = (kqvm_proc_pty_read_ctx_t*)pal_alloc(sizeof(kqvm_proc_pty_read_ctx_t));
    ctx->pty = pty;
    ctx->max_bytes = max_v.as.i64 > KQVM_PROC_PTY_READ_MAX ? KQVM_PROC_PTY_READ_MAX : (int32_t)max_v.as.i64;
    return kqvm_cpu_blocking_start(cpu, KQVM_NATIVE_ID_PROC_PTY_READ, 1, delta, kqvm_proc_pty_read_work, ctx);
}

typedef struct {
    pal_pty_t* pty;
    uint8_t* data;
    size_t len;
} kqvm_proc_pty_write_ctx_t;

static kqvm_val_t kqvm_proc_pty_write_work(kqvm_cpu_t* cpu, void* raw_ctx, int* out_faulted) {
    (void)cpu;
    kqvm_proc_pty_write_ctx_t* ctx = (kqvm_proc_pty_write_ctx_t*)raw_ctx;
    *out_faulted = 0;
    int ok = pal_pty_write_all(ctx->pty, ctx->data, ctx->len);
    int cause = errno; /* why it failed: kqvm_cpu_blocking_start reads it after this work */
    free(ctx->data);
    pal_free(ctx);
    errno = cause;
    return kqvm_val_bool(ok);
}

/* proc_pty_write(handle, data: array<uint8>) -> bool: all of `data` written as the
 * terminal's input, waiting for room (pal_pty_write_all); false when it could not all be
 * written (the os error says why), and for an unknown handle. Blocking: the bytes are
 * copied out of the heap first, as a socket's are.
 */
static int kqvm_native_proc_pty_write(kqvm_cpu_t* cpu) {
    if (kqvm_cpu_blocking_resume(cpu, KQVM_NATIVE_ID_PROC_PTY_WRITE)) {
        return 1;
    }
    kqvm_native_os_error_clear(cpu); /* the work's own cause comes with its result */
    size_t d0;
    kqvm_val_t handle_v = kqvm_native_read_stack(cpu, 0, &d0);
    size_t d1;
    kqvm_val_t arr_v = kqvm_native_read_stack(cpu, d0, &d1);
    size_t delta = d0 + d1;

    const uint8_t* data = NULL;
    uint32_t len = 0;
    if (arr_v.as.u64 != 0) {
        kqvm_array_view_t view;
        if (!kqvm_array_load(cpu, arr_v.as.u64, &view)) {
            cpu->fault_opcode = KQVM_OP_CALLN;
            cpu->status = KQVM_STATUS_FAULTED;
            return 0;
        }
        data = kqvm_obj_at(cpu->mem, view.elements_off);
        len = view.size;
    }
    pal_pty_t* pty = kqvm_proc_pty_of(handle_v.as.i64);
    if (pty == NULL) {
        kqvm_native_write_stack(cpu, delta, kqvm_val_bool(0));
        return 1;
    }
    if (len == 0) {
        kqvm_native_write_stack(cpu, delta, kqvm_val_bool(1));
        return 1;
    }
    uint8_t* copy = (uint8_t*)malloc(len);
    if (copy == NULL) {
        kqvm_native_write_stack(cpu, delta, kqvm_val_bool(0));
        return 1;
    }
    memcpy(copy, data, len);
    kqvm_proc_pty_write_ctx_t* ctx = (kqvm_proc_pty_write_ctx_t*)pal_alloc(sizeof(kqvm_proc_pty_write_ctx_t));
    ctx->pty = pty;
    ctx->data = copy;
    ctx->len = len;
    return kqvm_cpu_blocking_start(cpu, KQVM_NATIVE_ID_PROC_PTY_WRITE, 1, delta, kqvm_proc_pty_write_work, ctx);
}

/* proc_pty_resize(handle, cols, rows) -> bool: the terminal's new size, which the child
 * is told (pal_pty_resize); false when refused (the os error says why). */
static int kqvm_native_proc_pty_resize(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t handle_v = kqvm_native_read_stack(cpu, 0, &d0);
    size_t d1;
    kqvm_val_t cols_v = kqvm_native_read_stack(cpu, d0, &d1);
    size_t d2;
    kqvm_val_t rows_v = kqvm_native_read_stack(cpu, d0 + d1, &d2);
    size_t delta = d0 + d1 + d2;

    pal_pty_t* pty = kqvm_proc_pty_of(handle_v.as.i64);
    kqvm_native_os_error_begin(cpu);
    int64_t cols = cols_v.as.i64;
    int64_t rows = rows_v.as.i64;
    int ok = 0;
    if (pty != NULL && cols >= 1 && rows >= 1 && cols <= 32767 && rows <= 32767) {
        ok = pal_pty_resize(pty, (int)cols, (int)rows);
        if (!ok) {
            kqvm_native_os_error_capture(cpu);
        }
    }
    kqvm_native_write_stack(cpu, delta, kqvm_val_bool(ok));
    return 1;
}

typedef struct {
    pal_pty_t* pty;
    int64_t timeout_ms;
} kqvm_proc_pty_ready_ctx_t;

static kqvm_val_t kqvm_proc_pty_ready_work(kqvm_cpu_t* cpu, void* raw_ctx, int* out_faulted) {
    (void)cpu;
    kqvm_proc_pty_ready_ctx_t* ctx = (kqvm_proc_pty_ready_ctx_t*)raw_ctx;
    int ready = pal_pty_ready(ctx->pty, ctx->timeout_ms);
    pal_free(ctx);
    *out_faulted = 0;
    return kqvm_val_bool(ready);
}

/* proc_pty_ready(handle, timeout_ms) -> bool: whether a proc_pty_read returns at once --
 * bytes are waiting, or the output has ended -- after `timeout_ms` at most
 * (pal_pty_ready). Blocking when it may wait; true for an unknown handle (its read
 * returns at once).
 */
static int kqvm_native_proc_pty_ready(kqvm_cpu_t* cpu) {
    if (kqvm_cpu_blocking_resume(cpu, KQVM_NATIVE_ID_PROC_PTY_READY)) {
        return 1;
    }
    size_t d0;
    kqvm_val_t handle_v = kqvm_native_read_stack(cpu, 0, &d0);
    size_t d1;
    kqvm_val_t timeout_v = kqvm_native_read_stack(cpu, d0, &d1);
    size_t delta = d0 + d1;

    pal_pty_t* pty = kqvm_proc_pty_of(handle_v.as.i64);
    if (pty == NULL) {
        kqvm_native_write_stack(cpu, delta, kqvm_val_bool(1));
        return 1;
    }
    if (timeout_v.as.i64 <= 0) {
        /* A poll that cannot wait: answered here, no blocking job. */
        kqvm_native_write_stack(cpu, delta, kqvm_val_bool(pal_pty_ready(pty, 0)));
        return 1;
    }
    kqvm_proc_pty_ready_ctx_t* ctx = (kqvm_proc_pty_ready_ctx_t*)pal_alloc(sizeof(kqvm_proc_pty_ready_ctx_t));
    ctx->pty = pty;
    ctx->timeout_ms = timeout_v.as.i64;
    return kqvm_cpu_blocking_start(cpu, KQVM_NATIVE_ID_PROC_PTY_READY, 1, delta, kqvm_proc_pty_ready_work, ctx);
}

/* proc_pty_close(handle) -> void: hangs the terminal up (pal_pty_hangup). The entry and
 * its child stay: wait, kill and terminate still answer. */
static int kqvm_native_proc_pty_close(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t handle_v = kqvm_native_read_stack(cpu, 0, &d0);
    (void)d0;
    pal_pty_t* pty = kqvm_proc_pty_of(handle_v.as.i64);
    if (pty != NULL) {
        pal_pty_hangup(pty);
    }
    return 1;
}

/* proc_pty_available() -> bool: whether this system has pseudo-terminals. */
static int kqvm_native_proc_pty_available(kqvm_cpu_t* cpu) {
    kqvm_native_write_stack(cpu, 0, kqvm_val_bool(pal_pty_available()));
    return 1;
}

int kqvm_native_dispatch_process(kqvm_cpu_t* cpu, uint32_t native_id) {
    switch (native_id) {
        case KQVM_NATIVE_ID_PROC_START: return kqvm_native_proc_start(cpu);
        case KQVM_NATIVE_ID_PROC_WAIT: return kqvm_native_proc_wait(cpu);
        case KQVM_NATIVE_ID_PROC_KILL: return kqvm_native_proc_kill(cpu);
        case KQVM_NATIVE_ID_PROC_PIPE_READ: return kqvm_native_proc_pipe_read(cpu);
        case KQVM_NATIVE_ID_PROC_PIPE_WRITE: return kqvm_native_proc_pipe_write(cpu);
        case KQVM_NATIVE_ID_PROC_PIPE_CLOSE: return kqvm_native_proc_pipe_close(cpu);
        case KQVM_NATIVE_ID_PROC_TRY_WAIT: return kqvm_native_proc_try_wait(cpu);
        case KQVM_NATIVE_ID_PROC_PID: return kqvm_native_proc_pid(cpu);
        case KQVM_NATIVE_ID_PROC_SIGNAL: return kqvm_native_proc_signal(cpu);
        case KQVM_NATIVE_ID_PROC_COMMUNICATE: return kqvm_native_proc_communicate(cpu);
        case KQVM_NATIVE_ID_PROC_TAKE_OUTPUT: return kqvm_native_proc_take_output(cpu);
        case KQVM_NATIVE_ID_PROC_PIPE_READY: return kqvm_native_proc_pipe_ready(cpu);
        case KQVM_NATIVE_ID_PROC_COMMUNICATE_TIMEOUT: return kqvm_native_proc_communicate_timeout(cpu);
        case KQVM_NATIVE_ID_PROC_START_GROUP: return kqvm_native_proc_start_group(cpu);
        case KQVM_NATIVE_ID_PROC_TERMINATE: return kqvm_native_proc_terminate(cpu);
        case KQVM_NATIVE_ID_PROC_SIGNAL_OF: return kqvm_native_proc_signal_of(cpu);
        case KQVM_NATIVE_ID_PROC_PTY_START: return kqvm_native_proc_pty_start(cpu);
        case KQVM_NATIVE_ID_PROC_PTY_READ: return kqvm_native_proc_pty_read(cpu);
        case KQVM_NATIVE_ID_PROC_PTY_WRITE: return kqvm_native_proc_pty_write(cpu);
        case KQVM_NATIVE_ID_PROC_PTY_RESIZE: return kqvm_native_proc_pty_resize(cpu);
        case KQVM_NATIVE_ID_PROC_PTY_READY: return kqvm_native_proc_pty_ready(cpu);
        case KQVM_NATIVE_ID_PROC_PTY_CLOSE: return kqvm_native_proc_pty_close(cpu);
        case KQVM_NATIVE_ID_PROC_PTY_AVAILABLE: return kqvm_native_proc_pty_available(cpu);
        default:
            cpu->fault_opcode = KQVM_OP_CALLN;
            cpu->status = KQVM_STATUS_FAULTED;
            return 0;
    }
}
#endif /* KQVM_ENABLE_PROCESS */
