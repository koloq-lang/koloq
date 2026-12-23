/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* DAP server of `kqvm-dbg` -- see include/kqvm/dap.h.
 *
 * Taking over the standard streams (private protocol copies, program output
 * into relayed pipes) goes through the PAL's descriptor family:
 * dup/pipe/poll on POSIX, the CRT descriptor layer and a PeekNamedPipe scan on
 * Windows. The rest is portable C.
 */

#include "kqvm/kqvm_config.h"

#if KQVM_ENABLE_DEBUG

#define KQVM_OPCODE_TABLE         /* kqvm's opcode table (opcode.h, through vm.h): `disassemble` */
#include "kqvm/cpu.h"
#include "kqvm/opcode.h"
#include "kqvm/dap.h"
#include "kqvm/vm.h"   /* the frames are read from the VM's structures, with no call into core */
#include "kqvm/dap_json.h"
#include "kqvm/debuginfo.h"
#include "kqvm/pal.h"
#include "kqvm/memory.h"
#include "kqvm/actor.h"
#include "kqvm/rtti.h"
#include "kqvm/verify.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include "dap_internal.h"
#include <string.h>

/* strdup is POSIX, not C99: glibc hides it under -std=c99 (macOS does not). */
char* kqvm_dap_strdup(const char* s) {
    size_t n = strlen(s) + 1;
    char* out = (char*)malloc(n);
    if (out != NULL) {
        memcpy(out, s, n);
    }
    return out;
}

/* ---- The program's standard input ------------------------------------------ */

/* The program's descriptor 0 is the null device by default: the protocol keeps the
 * adapter's own input. `launch` may give it `stdin` (a text) or `stdinFile` (a file's
 * bytes): a pipe takes descriptor 0, and a detached thread writes the bytes into it and
 * closes it, so input larger than the pipe's buffer does not block the adapter, and the
 * program sees the end of its input once it has read everything. */
typedef struct {
    int fd;
    char* data;
    size_t len;
} kqvm_dap_stdin_feed_t;

static void kqvm_dap_stdin_writer(void* arg) {
    kqvm_dap_stdin_feed_t* feed = (kqvm_dap_stdin_feed_t*)arg;
    (void)pal_fd_write_all(feed->fd, feed->data, feed->len);   /* EPIPE if the program closed it: SIGPIPE is ignored */
    pal_fd_close(feed->fd);
    free(feed->data);
    free(feed);
}

/* NULL on success, else the launch error's message. Takes `data` (malloc'd). */
static const char* kqvm_dap_feed_stdin(char* data, size_t len) {
    int p[2];
    kqvm_dap_stdin_feed_t* feed = (kqvm_dap_stdin_feed_t*)malloc(sizeof(*feed));
    if (feed == NULL || !pal_fd_pipe(p)) {
        free(feed);
        free(data);
        return "Cannot create the program's standard input";
    }
    pal_fd_set_private(p[1]);                   /* a child process must not keep it open: no end of input */
    pal_fd_redirect(p[0], 0);
    pal_fd_close(p[0]);
    feed->fd = p[1];
    feed->data = data;
    feed->len = len;
    if (!pal_thread_create_detached(kqvm_dap_stdin_writer, feed)) {
        pal_fd_close(p[1]);                      /* the program reads an empty input */
        free(data);
        free(feed);
        return "Cannot create the program's standard input";
    }
    return NULL;
}

static char* kqvm_dap_read_file(const char* path, size_t* out_len) {
    FILE* f = fopen(path, "rb");
    if (f == NULL) {
        return NULL;
    }
    size_t cap = 4096, len = 0;
    char* buf = (char*)malloc(cap);
    while (buf != NULL) {
        size_t n = fread(buf + len, 1, cap - len, f);
        len += n;
        if (n == 0) {
            break;
        }
        if (len == cap) {
            char* grown = (char*)realloc(buf, cap * 2);
            if (grown == NULL) {
                free(buf);
                buf = NULL;
                break;
            }
            buf = grown;
            cap *= 2;
        }
    }
    int failed = ferror(f);
    fclose(f);
    if (failed) {
        free(buf);
        return NULL;
    }
    *out_len = len;
    return buf;
}

/* ---- Session state: its type in dap_internal.h ----------------------------- */

volatile int kqvm_dap_active = 0;
kqvm_dap_t g_dap;

/* ---- Messages ---------------------------------------------------------------- */

/* Writes all of `data` to the client: the attached connection (`sock`), or the protocol's
 * descriptor `fd` (`--dap-server`). */
static int kqvm_dap_write_all(pal_socket_t sock, int fd, const char* data, size_t len) {
    if (sock == PAL_SOCKET_INVALID) {
        return pal_fd_write_all(fd, data, len);
    }
    while (len > 0) {
        long n = pal_socket_send(sock, data, len);
        if (n <= 0) {
            return 0;
        }
        data += n;
        len -= (size_t)n;
    }
    return 1;
}

/* Reads at most `cap` bytes from the client, as kqvm_dap_write_all writes: 0 at the end. */
static long kqvm_dap_read_some(pal_socket_t sock, void* buf, size_t cap) {
    return sock == PAL_SOCKET_INVALID ? pal_fd_read(g_dap.proto_in, buf, cap) : pal_socket_recv(sock, buf, cap);
}

/* One framed message, `Content-Length` first. */
static void kqvm_dap_write_framed(pal_socket_t sock, int fd, const char* text, size_t len) {
    char header[64];
    int hn = snprintf(header, sizeof(header), "Content-Length: %zu\r\n\r\n", len);
    if (kqvm_dap_write_all(sock, fd, header, (size_t)hn)) {
        (void)kqvm_dap_write_all(sock, fd, text, len);
    }
}

/* ASCII case-insensitive prefix test -- strncasecmp is POSIX, not C99, and
 * MSVC lacks it. Header names are ASCII by the protocol's definition. */
static int kqvm_dap_has_prefix_ci(const char* s, const char* prefix) {
    for (; *prefix != '\0'; s++, prefix++) {
        char a = *s, b = *prefix;
        if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
        if (b >= 'A' && b <= 'Z') b = (char)(b - 'A' + 'a');
        if (a != b) {
            return 0;
        }
    }
    return 1;
}

/* Stamps `seq` and writes one framed message. Takes ownership of `msg`. */
static void kqvm_dap_send(kqvm_json_t* msg) {
    pal_mutex_lock(g_dap.write_mx);
    kqvm_json_set(msg, "seq", kqvm_json_int(g_dap.seq++));
    size_t len = 0;
    char* text = kqvm_json_write(msg, &len);
    /* attached by `--dap-listen` and no client: what is sent goes nowhere */
    if (text != NULL && !(g_dap.listening && g_dap.proto_sock == PAL_SOCKET_INVALID)) {
        kqvm_dap_write_framed(g_dap.proto_sock, g_dap.proto_out, text, len);
    }
    free(text);
    pal_mutex_unlock(g_dap.write_mx);
    kqvm_json_free(msg);
}

/* A response to `req`. `body` (owned) is omitted when NULL, like the
 * reference, which leaves out an empty body. */
void kqvm_dap_respond(const kqvm_json_t* req, int success, kqvm_json_t* body, const char* message) {
    kqvm_json_t* r = kqvm_json_object();
    kqvm_json_set(r, "type", kqvm_json_string("response"));
    kqvm_json_set(r, "request_seq", kqvm_json_int(kqvm_json_get_int(req, "seq", 0)));
    const char* command = kqvm_json_get_string(req, "command");
    kqvm_json_set(r, "command", kqvm_json_string(command != NULL ? command : ""));
    kqvm_json_set(r, "success", kqvm_json_bool(success));
    if (body != NULL) {
        kqvm_json_set(r, "body", body);
    }
    if (message != NULL) {
        kqvm_json_set(r, "message", kqvm_json_string(message));
    }
    kqvm_dap_send(r);
}

void kqvm_dap_event(const char* event, kqvm_json_t* body) {
    kqvm_json_t* e = kqvm_json_object();
    kqvm_json_set(e, "type", kqvm_json_string("event"));
    kqvm_json_set(e, "event", kqvm_json_string(event));
    if (body != NULL) {
        kqvm_json_set(e, "body", body);
    }
    kqvm_dap_send(e);
}

/* ---- Reading requests -------------------------------------------------------- */

/* Reads one `Content-Length` framed message from `sock` (PAL_SOCKET_INVALID: the protocol's
 * input). NULL at end of input. */
static kqvm_json_t* kqvm_dap_read_message_on(pal_socket_t sock) {
    size_t content_length = 0;
    char line[256];
    size_t pos = 0;
    for (;;) {
        char c;
        if (kqvm_dap_read_some(sock, &c, 1) <= 0) {
            return NULL; /* end of input, or an error */
        }
        if (c == '\n') {
            if (pos > 0 && line[pos - 1] == '\r') {
                pos--;
            }
            line[pos] = '\0';
            if (pos == 0) {
                if (content_length > 0) {
                    break; /* end of the header block */
                }
                continue;
            }
            if (kqvm_dap_has_prefix_ci(line, "Content-Length:")) {
                content_length = (size_t)strtoull(line + 15, NULL, 10);
            }
            pos = 0;
            continue;
        }
        if (pos + 1 < sizeof(line)) {
            line[pos++] = c;
        }
    }
    char* body = (char*)malloc(content_length + 1);
    if (body == NULL) {
        return NULL;
    }
    size_t got = 0;
    while (got < content_length) {
        long n = kqvm_dap_read_some(sock, body + got, content_length - got);
        if (n <= 0) {
            free(body);
            return NULL;
        }
        got += (size_t)n;
    }
    kqvm_json_t* msg = kqvm_json_parse(body, content_length);
    free(body);
    return msg != NULL ? msg : kqvm_json_object(); /* malformed: ignored below */
}

/* The next request of the client. */
kqvm_json_t* kqvm_dap_read_message(void) {
    return kqvm_dap_read_message_on(g_dap.proto_sock);
}

/* ---- Request handlers (request thread) ------------------------------------------ */

void kqvm_dap_on_initialize(const kqvm_json_t* req) {
    kqvm_json_t* caps = kqvm_json_object();
    kqvm_json_set(caps, "supportsConfigurationDoneRequest", kqvm_json_bool(1));
    kqvm_json_set(caps, "supportsEvaluateForHovers", kqvm_json_bool(1));
    kqvm_json_set(caps, "supportsReadMemoryRequest", kqvm_json_bool(1));
    kqvm_json_set(caps, "supportsDisassembleRequest", kqvm_json_bool(1));
    kqvm_json_set(caps, "supportsDataBreakpoints", kqvm_json_bool(1));
    kqvm_json_set(caps, "supportsDataBreakpointBytes", kqvm_json_bool(1));
    kqvm_json_set(caps, "supportsStepBack", kqvm_json_bool(0));
    kqvm_json_set(caps, "supportsSetVariable", kqvm_json_bool(0));
    kqvm_json_set(caps, "supportsRestartFrame", kqvm_json_bool(0));
    kqvm_json_set(caps, "supportsGotoTargetsRequest", kqvm_json_bool(0));
    kqvm_json_set(caps, "supportsStepInTargetsRequest", kqvm_json_bool(0));
    kqvm_json_set(caps, "supportsCompletionsRequest", kqvm_json_bool(0));
    kqvm_json_set(caps, "supportsModulesRequest", kqvm_json_bool(0));
    kqvm_json_set(caps, "supportsExceptionInfoRequest", kqvm_json_bool(1));
    kqvm_json_t* filters = kqvm_json_array();
    struct {
        const char* filter;
        const char* label;
        int def;
    } fl[] = {
        {"uncaught", "Uncaught Exceptions", 1},
        {"actor_panic", "Actor Crash / Panic (Before Supervision)", 1},
        {"all", "All Exceptions", 0},
    };
    for (size_t i = 0; i < sizeof(fl) / sizeof(fl[0]); i++) {
        kqvm_json_t* f = kqvm_json_object();
        kqvm_json_set(f, "filter", kqvm_json_string(fl[i].filter));
        kqvm_json_set(f, "label", kqvm_json_string(fl[i].label));
        kqvm_json_set(f, "default", kqvm_json_bool(fl[i].def));
        kqvm_json_push(filters, f);
    }
    kqvm_json_set(caps, "exceptionBreakpointFilters", filters);
    kqvm_json_set(caps, "supportTerminateDebuggee", kqvm_json_bool(1));
    kqvm_json_set(caps, "supportsLoadedSourcesRequest", kqvm_json_bool(1));
    kqvm_json_set(caps, "supportsDelayedStackTraceLoading", kqvm_json_bool(0));
    kqvm_json_set(caps, "supportsValueFormattingOptions", kqvm_json_bool(0));
    kqvm_json_set(caps, "supportsExceptionOptions", kqvm_json_bool(0));
    kqvm_json_set(caps, "supportsLogPoints", kqvm_json_bool(1));
    kqvm_json_set(caps, "supportsConditionalBreakpoints", kqvm_json_bool(1));
    /* Function breakpoints: kqvm_dap_on_set_function_breakpoints. */
    kqvm_json_set(caps, "supportsFunctionBreakpoints", kqvm_json_bool(1));
    kqvm_json_set(caps, "supportsHitConditionalBreakpoints", kqvm_json_bool(1));
    kqvm_json_set(caps, "supportsTerminateThreadsRequest", kqvm_json_bool(1));
    kqvm_json_set(caps, "supportsSteppingGranularity", kqvm_json_bool(1)); /* next/stepIn/stepOut by instruction */
    kqvm_dap_respond(req, 1, caps, NULL);
    /* `initialized` is sent once the program is loaded (launch), when the
     * adapter can actually accept breakpoints -- the protocol's intent. The
     * reference sends it here, and a breakpoint set before `launch` then
     * resolves to nothing. */
}

/* The live actor registry, NULL once the program is tearing it down. */
kqvm_actor_registry_t* kqvm_dap_registry(void) {
    return g_dap.root_cpu != NULL && !g_dap.actors_done ? g_dap.root_cpu->actor_registry : NULL;
}

/* The CPU of DAP thread `tid`, which is the actor id: the program's for the root's (1),
 * actor tid's own otherwise; NULL when there is none. mx held. */
kqvm_cpu_t* kqvm_dap_thread_cpu(int64_t tid) {
    if (tid == (int64_t)KQVM_ACTOR_ROOT_ID) {
        return g_dap.root_cpu;
    }
    kqvm_actor_registry_t* reg = kqvm_dap_registry();
    if (reg == NULL || tid < 2) {
        return NULL;
    }
    kqvm_actor_t* a = kqvm_actor_lookup(reg, (uint64_t)tid);
    return a != NULL ? &a->cpu : NULL; /* an actor lives until the registry does */
}


/* Where `cpu` is while the program is stopped: the stop position, the
 * instruction a parked CPU is about to run, the one a blocked CPU is inside
 * (a reply wait, a blocking call) -- or, for an actor between two messages,
 * the sentinel its last message returned to (outside the program). */


/* Whether the request thread may read `cpu`'s VM -- its position, its frames, its heap: when
 * nothing writes them. The CPU that stopped; one parked at an instruction; one no thread runs
 * (kqvm_dap_on_exec: an actor between messages or waiting, the root in a wait in place). One
 * that runs native code is read once it reaches an instruction and parks. mx held. */
int kqvm_dap_cpu_readable(kqvm_cpu_t* cpu) {
    if (cpu == NULL) {
        return 0;
    }
    if (cpu == KQVM_DBG_LOAD(&g_dap.stop_cpu)) {
        return 1;
    }
    for (size_t i = 0; i < g_dap.parked_len; i++) {
        if (g_dap.parked[i] == cpu) {
            return 1;
        }
    }
    for (size_t i = 0; i < g_dap.exec_len; i++) {
        if (g_dap.exec[i].cpu == cpu) {
            return g_dap.exec[i].depth == 0;
        }
    }
    return 1;
}

/* A thread starts running `cpu` (`running`: a worker takes an actor's message, the root returns
 * from a wait in place) or stops running it (the message is done, the root waits). One that
 * starts while the program is stopped waits first for the resume: a stopped program changes in
 * no CPU a request may be reading. mx taken. */
void kqvm_dap_on_exec(kqvm_cpu_t* cpu, int running) {
    pal_mutex_lock(g_dap.mx);
    if (running) {
        while (KQVM_DBG_LOAD(&g_dap.stopped) && cpu != KQVM_DBG_LOAD(&g_dap.stop_cpu)) {
            pal_cond_wait(g_dap.resume_cv, g_dap.mx);
        }
    }
    size_t i = 0;
    while (i < g_dap.exec_len && g_dap.exec[i].cpu != cpu) {
        i++;
    }
    /* a CPU no thread runs that leaves a run it never entered (a wait outside a worker's message)
     * stays not running */
    if (running && i == g_dap.exec_len && g_dap.exec_len < sizeof(g_dap.exec) / sizeof(g_dap.exec[0])) {
        g_dap.exec[g_dap.exec_len].cpu = cpu;
        g_dap.exec[g_dap.exec_len].depth = 0;
        g_dap.exec_len++;
    }
    /* exec_len never passes the array's size (the entry above is guarded); the second bound says
     * so to gcc, whose -O3 cannot see it and reports an index past the array (-Warray-bounds). */
    if (i < g_dap.exec_len && i < sizeof(g_dap.exec) / sizeof(g_dap.exec[0])) {
        g_dap.exec[i].depth += running ? 1 : -1;
        if (g_dap.exec[i].depth == 0) {
            g_dap.exec[i] = g_dap.exec[--g_dap.exec_len];
        }
    }
    if (!running && KQVM_DBG_LOAD(&g_dap.stopped)) {
        pal_cond_broadcast(g_dap.cv); /* a stop waiting for the others to park: this one waits */
    }
    pal_mutex_unlock(g_dap.mx);
}

/* Points the request at thread `tid`. Returns 1 when it is inside the
 * program's code (it has frames); 0 for an unknown thread, an actor
 * waiting for its next message, or a thread that runs native code (view_native set, and no
 * view: nothing of it is read). mx held, while stopped. */
int kqvm_dap_view_thread(int64_t tid) {
    kqvm_cpu_t* cpu = kqvm_dap_thread_cpu(tid);
    g_dap.view_native = cpu != NULL && !kqvm_dap_cpu_readable(cpu);
    if (g_dap.view_native) {
        g_dap.view_cpu = NULL;
        return 0;
    }
    g_dap.view_cpu = cpu;
    uint32_t off;
    return cpu != NULL && kqvm_dap_cur_offset(cpu, &off);
}

/* The TEXT offset the viewed thread is at (view_cpu, after kqvm_dap_view_thread). */
int kqvm_dap_view_offset(uint32_t* out) {
    return g_dap.view_cpu != NULL && kqvm_dap_cur_offset(g_dap.view_cpu, out);
}

/* "Actor #1 [Worker] (WAITING_MESSAGE)": number, class and state. */
static void kqvm_dap_thread_name(kqvm_actor_registry_t* reg, kqvm_actor_t* a, char* out, size_t cap) {
    char type_name[128] = "";
    size_t n = kqvm_actor_registry_registered_name_of(reg, a->id, type_name, sizeof(type_name) - 1);
    type_name[n < sizeof(type_name) ? n : sizeof(type_name) - 1] = '\0';
    if (type_name[0] == '\0') {
        const kqvm_type_desc_t* d = kqvm_rtti_get(g_dap.root_cpu->rtti, a->class_type_id);
        const char* tn = d != NULL ? kqvm_rtti_string(g_dap.root_cpu->rtti, d->name_idx) : NULL;
        snprintf(type_name, sizeof(type_name), "%s", tn != NULL && tn[0] != '\0' ? tn : "Actor");
    }
    pal_mutex_lock(a->mailbox_mutex);
    size_t msgs = a->mailbox_count;
    pal_mutex_unlock(a->mailbox_mutex);
    char state[64];
    if (!KQVM_DBG_LOAD(&g_dap.stopped)) {
        /* the program runs: where an actor is is its worker's to write, read once the program
         * stops; how it is, the scheduler says (under its lock) */
        int running = 1, blocked = 0;
        if (reg->scheduler != NULL) {
            pal_mutex_lock(reg->scheduler->mutex);
            running = a->sched_running;
            blocked = a->sched_blocked;
            pal_mutex_unlock(reg->scheduler->mutex);
        }
        snprintf(state, sizeof(state), "%s", blocked ? "WAITING_REPLY" : running ? "RUNNING"
                                             : msgs > 0 ? "RUNNABLE" : "WAITING_MESSAGE");
    } else {
        /* an actor's VM is read when nothing writes it (kqvm_dap_cpu_readable); one that runs
         * native code is shown running */
        int readable = kqvm_dap_cpu_readable(&a->cpu);
        int blocked = 0;
        if (reg->scheduler != NULL) {
            pal_mutex_lock(reg->scheduler->mutex);
            blocked = a->sched_blocked;
            pal_mutex_unlock(reg->scheduler->mutex);
        }
        uint32_t busy_off;
        int busy = readable && kqvm_dap_cur_offset(&a->cpu, &busy_off);
        if (!readable) snprintf(state, sizeof(state), "RUNNING");
        else if (a->state == KQVM_ACTOR_RESTARTING) snprintf(state, sizeof(state), "RESTARTING");
        else if (a->cpu.status == KQVM_STATUS_FAULTED) snprintf(state, sizeof(state), "CRASHED");
        else if (busy && blocked) snprintf(state, sizeof(state), "WAITING_REPLY");
        else if (busy) snprintf(state, sizeof(state), "SUSPENDED");
        else if (msgs > 0) snprintf(state, sizeof(state), "RUNNABLE");
        else snprintf(state, sizeof(state), "WAITING_MESSAGE");
    }
    if (msgs > 0) {
        size_t l = strlen(state);
        snprintf(state + l, sizeof(state) - l, ", %zu msgs", msgs);
    }
    snprintf(out, cap, "Actor #%llu [%s] (%s)", (unsigned long long)a->id, type_name, state);
}

void kqvm_dap_on_threads(const kqvm_json_t* req) {
    kqvm_json_t* threads = kqvm_json_array();
    pal_mutex_lock(g_dap.mx);
    int state = g_dap.program_state;
    kqvm_json_t* t = kqvm_json_object();
    kqvm_json_set(t, "id", kqvm_json_int((int64_t)KQVM_ACTOR_ROOT_ID));
    /* stopped, main is paused -- unless it still runs native code: it then runs until it parks */
    int main_paused = KQVM_DBG_LOAD(&g_dap.stopped) && kqvm_dap_cpu_readable(g_dap.root_cpu);
    kqvm_json_set(t, "name", kqvm_json_string(state == 2    ? "Actor #1 [main] (FINISHED)"
                                            : main_paused ? "Actor #1 [main] (PAUSED)"
                                                          : "Actor #1 [main] (RUNNING)"));
    kqvm_json_push(threads, t);
    kqvm_actor_registry_t* reg = kqvm_dap_registry();
    /* the registry's actors in the order of their creation (lang.actor.list's walk): an id is
     * no index, nor dense */
    for (size_t slot = 0; reg != NULL; slot++) {
        pal_mutex_lock(reg->mutex);
        kqvm_actor_t* a = slot < reg->count ? reg->actors[slot] : NULL;
        int past_end = slot >= reg->count;
        pal_mutex_unlock(reg->mutex);
        if (past_end) break;
        if (a == NULL || a->state == KQVM_ACTOR_STOPPED) continue;
        uint64_t id = a->id;
        char name[256];
        kqvm_dap_thread_name(reg, a, name, sizeof(name));
        t = kqvm_json_object();
        kqvm_json_set(t, "id", kqvm_json_int((int64_t)id));
        kqvm_json_set(t, "name", kqvm_json_string(name));
        kqvm_json_push(threads, t);
    }
    pal_mutex_unlock(g_dap.mx);
    kqvm_json_t* body = kqvm_json_object();
    kqvm_json_set(body, "threads", threads);
    kqvm_dap_respond(req, 1, body, NULL);
}

/* Relays whatever the program wrote, then says goodbye. The process ends
 * here when the program is still running: it is this process. */
void kqvm_dap_exit_now(int code) {
    fflush(stdout);
    fflush(stderr);
    pal_process_exit_now(code);
}

void kqvm_dap_on_disconnect(const kqvm_json_t* req) {
    kqvm_dap_respond(req, 1, NULL, NULL);
    pal_mutex_lock(g_dap.mx);
    int state = g_dap.program_state;
    g_dap.disconnected = 1;
    pal_cond_broadcast(g_dap.cv);
    pal_mutex_unlock(g_dap.mx);
    if (state != 2) {
        /* Not finished (or never started): nothing to wait for. The main
         * thread, once the program ends, returns on its own. */
        kqvm_dap_exit_now(0);
    }
}

void kqvm_dap_on_terminate(const kqvm_json_t* req) {
    kqvm_dap_respond(req, 1, NULL, NULL);
    kqvm_dap_event("terminated", NULL);
    /* The debuggee is this process: it ends when the client disconnects,
     * which a client does right after `terminated`. */
}

void kqvm_dap_console(const char* text) {
    size_t n = strlen(text);
    char* line = (char*)malloc(n + 2);
    if (line == NULL) {
        return;
    }
    memcpy(line, text, n);
    line[n] = '\n';
    line[n + 1] = '\0';
    kqvm_json_t* body = kqvm_json_object();
    kqvm_json_set(body, "category", kqvm_json_string("console"));
    kqvm_json_set(body, "output", kqvm_json_string(line));
    kqvm_dap_event("output", body);
    free(line);
}

/* ---- The program's output ---------------------------------------------------------- */

/* Sends `n` bytes as one `output` event, holding back an incomplete UTF-8
 * sequence at the end for the next read (a JSON string must be valid). */
static size_t kqvm_dap_relay_chunk(const char* category, const char* data, size_t n) {
    size_t cut = n;
    size_t back = 0;
    while (back < 3 && back < n && (((unsigned char)data[n - 1 - back]) & 0xC0) == 0x80) {
        back++;
    }
    if (back < n) {
        unsigned char lead = (unsigned char)data[n - 1 - back];
        size_t need = (lead >= 0xF0) ? 4 : (lead >= 0xE0) ? 3 : (lead >= 0xC0) ? 2 : 1;
        if (need > back + 1) {
            cut = n - 1 - back; /* the sequence starting at `lead` is not complete */
        }
    }
    if (cut > 0) {
        kqvm_json_t* body = kqvm_json_object();
        kqvm_json_set(body, "category", kqvm_json_string(category));
        kqvm_json_set(body, "output", kqvm_json_string_n(data, cut));
        kqvm_dap_event("output", body);
    }
    return cut;
}

static void kqvm_dap_relay_loop(void* arg) {
    (void)arg;
    struct {
        int fd;
        const char* category;
        char buf[4096 + 4];
        size_t held;
    } s[2] = {{g_dap.out_pipe, "stdout", {0}, 0}, {g_dap.err_pipe, "stderr", {0}, 0}};
    int open_count = 2;
    while (open_count > 0) {
        int fds[2];
        int readable[2];
        int map[2];
        int n = 0;
        for (int i = 0; i < 2; i++) {
            if (s[i].fd >= 0) {
                fds[n] = s[i].fd;
                map[n] = i;
                n++;
            }
        }
        if (pal_fd_wait_readable(fds, n, readable) < 0) {
            break;
        }
        for (int k = 0; k < n; k++) {
            if (!readable[k]) {
                continue;
            }
            int i = map[k];
            long got = pal_fd_read(s[i].fd, s[i].buf + s[i].held, 4096);
            if (got <= 0) {
                if (s[i].held > 0) {
                    kqvm_json_t* body = kqvm_json_object();
                    kqvm_json_set(body, "category", kqvm_json_string(s[i].category));
                    kqvm_json_set(body, "output", kqvm_json_string_n(s[i].buf, s[i].held));
                    kqvm_dap_event("output", body);
                }
                pal_fd_close(s[i].fd);
                s[i].fd = -1;
                open_count--;
                continue;
            }
            size_t total = s[i].held + (size_t)got;
            size_t sent = kqvm_dap_relay_chunk(s[i].category, s[i].buf, total);
            s[i].held = total - sent;
            memmove(s[i].buf, s[i].buf + sent, s[i].held);
        }
    }
}

/* ---- Session control (main thread) --------------------------------------------------- */

/* The session's state, empty: its locks made. 1/0. */
static int kqvm_dap_init_state(void) {
    memset(&g_dap, 0, sizeof(g_dap));
    g_dap.proto_sock = PAL_SOCKET_INVALID;
    g_dap.listen_sock = PAL_SOCKET_INVALID;
    g_dap.seq = 1;
    g_dap.write_mx = pal_mutex_create();
    g_dap.mx = pal_mutex_create();
    g_dap.cv = pal_cond_create();
    g_dap.resume_cv = pal_cond_create();
    g_dap.next_bp_id = 1;
    if (g_dap.write_mx == NULL || g_dap.mx == NULL || g_dap.cv == NULL || g_dap.resume_cv == NULL) {
        return 0;
    }
    return 1;
}

int kqvm_dap_start(void) {
    if (!kqvm_dap_init_state()) {
        return 0;
    }

    /* The protocol keeps the original streams, private to this process (a
     * program's child processes must not inherit them). */
    fflush(stdout);
    g_dap.proto_in = pal_fd_dup_private(0);
    g_dap.proto_out = pal_fd_dup_private(1);
    if (g_dap.proto_in < 0 || g_dap.proto_out < 0) {
        return 0;
    }

    /* The program reads nothing from the protocol, and writes into pipes. */
    int out_p[2], err_p[2];
    int devnull = pal_fd_open_null(0);
    if (devnull < 0 || !pal_fd_pipe(out_p) || !pal_fd_pipe(err_p)) {
        return 0;
    }
    pal_fd_redirect(devnull, 0);
    pal_fd_close(devnull);
    pal_fd_redirect(out_p[1], 1);
    pal_fd_redirect(err_p[1], 2);
    pal_fd_close(out_p[1]);
    pal_fd_close(err_p[1]);
    g_dap.out_pipe = out_p[0];
    g_dap.err_pipe = err_p[0];
    pal_fd_set_private(g_dap.out_pipe);
    pal_fd_set_private(g_dap.err_pipe);
    pal_stdio_line_buffered(stdout); /* a pipe would buffer until exit */
    setvbuf(stderr, NULL, _IONBF, 0);

    g_dap.relay = pal_thread_create(kqvm_dap_relay_loop, NULL);
    /* detached: it ends with the process, never joined */
    return g_dap.relay != NULL && pal_thread_create_detached(kqvm_dap_request_loop, NULL);
}

/* ---- `--dap-listen`: a client attaches to the running program ------------------------- */

int kqvm_dap_listen_open(const char* address, char* error, size_t cap) {
    static const char loopback[] = "127.0.0.1:";
    int family;
    const char* host;
    uint16_t port = 0;
    if (strncmp(address, loopback, sizeof(loopback) - 1) == 0) {
        const char* digits = address + sizeof(loopback) - 1;
        char* end = NULL;
        unsigned long v = strtoul(digits, &end, 10);
        if (end == digits || *end != '\0' || v == 0 || v > 65535) {
            snprintf(error, cap, "invalid port in %s", address);
            return 0;
        }
        family = PAL_NET_INET;
        host = "127.0.0.1";
        port = (uint16_t)v;
    } else if (strchr(address, '/') != NULL || strchr(address, '\\') != NULL) {
        /* the client's relay is on this machine: a local socket's path (AF_UNIX, Windows too) */
        family = PAL_NET_UNIX;
        host = address;
    } else {
        snprintf(error, cap, "not a local address: %s (a Unix socket's path, or 127.0.0.1:<port>)", address);
        return 0;
    }
    if (!kqvm_dap_init_state() || !pal_net_init()) {
        snprintf(error, cap, "cannot start the DAP server");
        return 0;
    }
    pal_socket_t sock = pal_socket_open(family, PAL_NET_STREAM);
    if (sock == PAL_SOCKET_INVALID || !pal_socket_bind(sock, family, host, port) || !pal_socket_listen(sock, 4)) {
        if (sock != PAL_SOCKET_INVALID) {
            pal_socket_close(sock);
        }
        snprintf(error, cap, "cannot listen on %s", address);
        return 0;
    }
    g_dap.listening = 1;
    g_dap.listen_sock = sock;
    if (family == PAL_NET_UNIX) {
        snprintf(g_dap.listen_path, sizeof(g_dap.listen_path), "%s", address);
    }
    return 1;
}

/* A second client while one is attached: its first request is answered with a refusal, and
 * the connection closed. The client attached sees nothing of it. */
static void kqvm_dap_refuse(void* arg) {
    pal_socket_t sock = (pal_socket_t)(uintptr_t)arg;
    (void)pal_socket_set_timeout_ms(sock, 5000);   /* a client that never asks is not waited for */
    kqvm_json_t* req = kqvm_dap_read_message_on(sock);
    if (req != NULL) {
        kqvm_json_t* r = kqvm_json_object();
        kqvm_json_set(r, "seq", kqvm_json_int(1));
        kqvm_json_set(r, "type", kqvm_json_string("response"));
        kqvm_json_set(r, "request_seq", kqvm_json_int(kqvm_json_get_int(req, "seq", 0)));
        const char* command = kqvm_json_get_string(req, "command");
        kqvm_json_set(r, "command", kqvm_json_string(command != NULL ? command : ""));
        kqvm_json_set(r, "success", kqvm_json_bool(0));
        kqvm_json_set(r, "message", kqvm_json_string("another client is attached"));
        size_t len = 0;
        char* text = kqvm_json_write(r, &len);
        if (text != NULL) {
            kqvm_dap_write_framed(sock, -1, text, len);
            free(text);
        }
        kqvm_json_free(r);
        kqvm_json_free(req);
    }
    pal_socket_close(sock);
}

/* Takes each client that connects: the first is served on a thread of its own (the request
 * loop); one that comes while it is attached is refused. */
static void kqvm_dap_accept_loop(void* arg) {
    (void)arg;
    for (;;) {
        pal_socket_t sock = pal_socket_accept(g_dap.listen_sock);
        if (sock == PAL_SOCKET_INVALID) {
            pal_sleep_ms(10);   /* a connection that failed on its way in: the next one */
            continue;
        }
        pal_mutex_lock(g_dap.write_mx);
        int busy = g_dap.proto_sock != PAL_SOCKET_INVALID;
        if (!busy) {
            g_dap.proto_sock = sock;
            g_dap.seq = 1;
            g_dap.detach_requested = 0;
        }
        pal_mutex_unlock(g_dap.write_mx);
        if (busy) {
            if (!pal_thread_create_detached(kqvm_dap_refuse, (void*)(uintptr_t)sock)) {
                pal_socket_close(sock);
            }
        } else if (!pal_thread_create_detached(kqvm_dap_request_loop, NULL)) {
            kqvm_dap_client_gone();
        }
    }
}

int kqvm_dap_listen_serve(const char* program) {
    /* absolute, as `launch` makes it: the sources the DEBUG section names are found beside it */
    char here[2048];
    if (pal_path_is_absolute(program) || !pal_cwd(here, sizeof(here))) {
        snprintf(g_dap.program, sizeof(g_dap.program), "%s", program);
    } else {
        pal_path_join(here, program, g_dap.program, sizeof(g_dap.program));
    }
    return pal_thread_create_detached(kqvm_dap_accept_loop, NULL);
}

/* The attached client's connection, closed: the next client may attach. */
void kqvm_dap_client_gone(void) {
    pal_mutex_lock(g_dap.write_mx);
    pal_socket_t sock = g_dap.proto_sock;
    g_dap.proto_sock = PAL_SOCKET_INVALID;
    pal_mutex_unlock(g_dap.write_mx);
    if (sock != PAL_SOCKET_INVALID) {
        pal_socket_close(sock);
    }
}

/* `sourceRoots` of `launch` or `attach`: package name -> directory of its sources. The roots
 * a client gave before are replaced, and the sources found through them looked up again. */
static void kqvm_dap_take_source_roots(const kqvm_json_t* args) {
    kqvm_json_t* roots = kqvm_json_get(args, "sourceRoots");
    if (roots == NULL || roots->kind != KQVM_JSON_OBJECT || roots->count == 0) {
        return;
    }
    pal_mutex_lock(g_dap.mx);
    for (size_t i = 0; i < g_dap.root_count; i++) {
        free(g_dap.root_names[i]);
        free(g_dap.root_dirs[i]);
    }
    free(g_dap.root_names);
    free(g_dap.root_dirs);
    g_dap.root_count = 0;
    g_dap.root_names = (char**)calloc(roots->count, sizeof(char*));
    g_dap.root_dirs = (char**)calloc(roots->count, sizeof(char*));
    for (size_t i = 0; g_dap.root_names != NULL && g_dap.root_dirs != NULL && i < roots->count; i++) {
        if (roots->items[i]->kind == KQVM_JSON_STRING && roots->keys[i] != NULL) {
            g_dap.root_names[g_dap.root_count] = kqvm_dap_strdup(roots->keys[i]);
            g_dap.root_dirs[g_dap.root_count] = kqvm_dap_strdup(roots->items[i]->str);
            g_dap.root_count++;
        }
    }
    if (g_dap.resolved != NULL && g_dap.resolved_found != NULL && g_dap.debug != NULL) {
        for (uint32_t i = 0; i < g_dap.debug->file_count; i++) {
            free(g_dap.resolved[i]);
            g_dap.resolved[i] = NULL;
        }
        memset(g_dap.resolved_found, -1, g_dap.debug->file_count > 0 ? g_dap.debug->file_count : 1);
    }
    pal_mutex_unlock(g_dap.mx);
}

void kqvm_dap_on_attach(const kqvm_json_t* req) {
    if (!g_dap.listening) {
        kqvm_dap_respond(req, 0, NULL, "Attach needs kqvm-dbg --dap-listen: this adapter launches its program");
        return;
    }
    kqvm_dap_take_source_roots(kqvm_json_get(req, "arguments"));
    kqvm_dap_respond(req, 1, NULL, NULL);
    kqvm_json_t* body = kqvm_json_object();
    kqvm_json_set(body, "name", kqvm_json_string(kqvm_dap_basename(g_dap.program)));
    kqvm_json_set(body, "startMethod", kqvm_json_string("attach"));
    kqvm_dap_event("process", body);
    kqvm_dap_event("initialized", NULL); /* breakpoints resolve at once: the program is loaded */
}

const char* kqvm_dap_wait_launch(const char* default_program, const char* const** out_args, int* out_count) {
    for (;;) {
        pal_mutex_lock(g_dap.mx);
        while (g_dap.launch_req == NULL && !g_dap.disconnected) {
            pal_cond_wait(g_dap.cv, g_dap.mx);
        }
        kqvm_json_t* req = g_dap.launch_req;
        pal_mutex_unlock(g_dap.mx);
        if (req == NULL) {
            return NULL;
        }

        kqvm_json_t* args = kqvm_json_get(req, "arguments");
        const char* program = kqvm_json_get_string(args, "program");
        if (program == NULL || program[0] == '\0') {
            program = default_program;
        }
        if (program == NULL || program[0] == '\0') {
            kqvm_dap_launch_result(0, "No program specified");
            continue;
        }
        /* Relative to the request's `cwd`, else to the VM's own. */
        if (pal_path_is_absolute(program)) {
            snprintf(g_dap.program, sizeof(g_dap.program), "%s", program);
        } else {
            const char* cwd = kqvm_json_get_string(args, "cwd");
            char here[2048];
            if (cwd == NULL && pal_cwd(here, sizeof(here))) {
                cwd = here;
            }
            /* pal_path_join: on Windows a rooted "/x" keeps
             * cwd's drive rather than becoming "C:\cwd\/x". */
            pal_path_join(cwd != NULL ? cwd : ".", program, g_dap.program, sizeof(g_dap.program));
        }
        if (!pal_path_exists(g_dap.program)) {
            char message[4200];
            snprintf(message, sizeof(message), "Program not found: %s", g_dap.program);
            kqvm_dap_launch_result(0, message);
            continue;
        }

        g_dap.stop_on_entry = kqvm_json_get_bool(args, "stopOnEntry", 0);

        /* `stdin` (a text) or `stdinFile` (relative to `cwd`, as `program`): the program's input. */
        kqvm_json_t* in_text = kqvm_json_get(args, "stdin");
        const char* in_file = kqvm_json_get_string(args, "stdinFile");
        if (in_text != NULL && in_text->kind == KQVM_JSON_STRING && in_file != NULL) {
            kqvm_dap_launch_result(0, "Give stdin or stdinFile, not both");
            continue;
        }
        if (in_text != NULL && in_text->kind == KQVM_JSON_STRING) {
            char* data = (char*)malloc(in_text->len + 1);
            if (data != NULL) {
                memcpy(data, in_text->str, in_text->len);
            }
            const char* error = data == NULL ? "Cannot create the program's standard input"
                                             : kqvm_dap_feed_stdin(data, in_text->len);
            if (error != NULL) {
                kqvm_dap_launch_result(0, error);
                continue;
            }
        } else if (in_file != NULL && in_file[0] != '\0') {
            char path[4096];
            if (pal_path_is_absolute(in_file)) {
                snprintf(path, sizeof(path), "%s", in_file);
            } else {
                const char* cwd = kqvm_json_get_string(args, "cwd");
                char here[2048];
                if (cwd == NULL && pal_cwd(here, sizeof(here))) {
                    cwd = here;
                }
                pal_path_join(cwd != NULL ? cwd : ".", in_file, path, sizeof(path));
            }
            size_t len = 0;
            char* data = kqvm_dap_read_file(path, &len);
            if (data == NULL) {
                char message[4200];
                snprintf(message, sizeof(message), "Cannot read stdinFile: %s", path);
                kqvm_dap_launch_result(0, message);
                continue;
            }
            const char* error = kqvm_dap_feed_stdin(data, len);
            if (error != NULL) {
                kqvm_dap_launch_result(0, error);
                continue;
            }
        }

        kqvm_dap_take_source_roots(args);

        kqvm_json_t* list = kqvm_json_get(args, "args");
        if (list != NULL && list->kind == KQVM_JSON_ARRAY && list->count > 0) {
            g_dap.args = (char**)calloc(list->count, sizeof(char*));
            for (size_t i = 0; g_dap.args != NULL && i < list->count; i++) {
                if (list->items[i]->kind == KQVM_JSON_STRING) {
                    g_dap.args[g_dap.arg_count++] = kqvm_dap_strdup(list->items[i]->str);
                }
            }
        }
        *out_args = (const char* const*)g_dap.args;
        *out_count = g_dap.arg_count;
        return g_dap.program;
    }
}

void kqvm_dap_launch_result(int ok, const char* message) {
    pal_mutex_lock(g_dap.mx);
    kqvm_json_t* req = g_dap.launch_req;
    g_dap.launch_req = NULL;
    if (ok) {
        g_dap.program_state = 1;
    }
    pal_mutex_unlock(g_dap.mx);
    if (req == NULL) {
        return;
    }
    kqvm_dap_respond(req, ok, NULL, ok ? NULL : message);
    kqvm_json_free(req);
    if (ok) {
        kqvm_json_t* body = kqvm_json_object();
        kqvm_json_set(body, "name", kqvm_json_string(kqvm_dap_basename(g_dap.program)));
        kqvm_json_set(body, "startMethod", kqvm_json_string("launch"));
        kqvm_dap_event("process", body);
        kqvm_dap_event("initialized", NULL); /* now breakpoints can resolve */
    }
}

void kqvm_dap_attach(kqvm_cpu_t* root_cpu, const kqvm_debug_t* debug) {
    pal_mutex_lock(g_dap.mx);
    g_dap.root_cpu = root_cpu;
    /* the root runs from the start: its thread is the program's (kqvm_dap_on_exec) */
    g_dap.exec[0].cpu = root_cpu;
    g_dap.exec[0].depth = 1;
    g_dap.exec_len = 1;
    g_dap.debug = debug;
    g_dap.text_size = 0;
    const kqvm_vm_t* vm = kqvm_dap_vm(root_cpu);
    if (vm != NULL && vm->prog != NULL) {
        /* offsets are word indexes, the TEXT ends where its last function does */
        g_dap.fns = (kqvm_function_desc_t*)calloc(vm->prog->fn_count + 1u, sizeof(kqvm_function_desc_t));
        g_dap.fns_len = 0;
        for (uint32_t i = 0; i < vm->prog->fn_count; i++) {
            const kqvm_fn_t* f = &vm->prog->fns[i];
            uint32_t end = f->start + f->count;
            if (end > g_dap.text_size) g_dap.text_size = end;
            if (g_dap.fns != NULL && f->count > 0) {
                kqvm_function_desc_t* d = &g_dap.fns[g_dap.fns_len++];
                d->start_offset = f->start;
                d->end_offset = end - 1u;
                d->name_idx = f->name_idx;
                d->return_type_id = f->return_type;
            }
        }
        /* sorted by their first word, for kqvm_dap_function_at (the loader keeps TEXT order: insertion sort) */
        for (size_t i = 1; g_dap.fns != NULL && i < g_dap.fns_len; i++) {
            kqvm_function_desc_t key = g_dap.fns[i];
            size_t j = i;
            while (j > 0 && g_dap.fns[j - 1].start_offset > key.start_offset) {
                g_dap.fns[j] = g_dap.fns[j - 1];
                j--;
            }
            g_dap.fns[j] = key;
        }
    }
    g_dap.globals_end = root_cpu->globals != NULL ? (uint64_t)root_cpu->globals->total_size : 0;
    g_dap.bp_mark = (volatile unsigned char*)calloc(g_dap.text_size + 1, 1);
    /* stopOnEntry: the program's entry function */
    if (vm != NULL && vm->prog != NULL && vm->prog->entry < vm->prog->fn_count) {
        g_dap.entry_offset = vm->prog->fns[vm->prog->entry].start;
        KQVM_DBG_STORE(&g_dap.entry_pending, g_dap.stop_on_entry);
    }
    pal_mutex_unlock(g_dap.mx);
    kqvm_dap_active = 1;
}

void kqvm_dap_wait_configuration_done(void) {
    pal_mutex_lock(g_dap.mx);
    while (!g_dap.configuration_done && !g_dap.disconnected) {
        pal_cond_wait(g_dap.cv, g_dap.mx);
    }
    pal_mutex_unlock(g_dap.mx);
}

/* A new actor: its thread, before its first instruction. */
void kqvm_dap_on_actor_spawned(kqvm_cpu_t* cpu) {
    pal_mutex_lock(g_dap.mx);
    if (g_dap.started_len == g_dap.started_cap) {
        size_t cap = g_dap.started_cap == 0 ? 16 : g_dap.started_cap * 2;
        void* grown = realloc(g_dap.started, cap * sizeof(*g_dap.started));
        if (grown != NULL) {
            g_dap.started = grown;
            g_dap.started_cap = cap;
        }
    }
    if (g_dap.started_len < g_dap.started_cap) g_dap.started[g_dap.started_len++] = cpu->actor_id;
    pal_mutex_unlock(g_dap.mx);
    kqvm_json_t* body = kqvm_json_object();
    kqvm_json_set(body, "reason", kqvm_json_string("started"));
    kqvm_json_set(body, "threadId", kqvm_json_int((int64_t)cpu->actor_id));
    kqvm_dap_event("thread", body);
}

void kqvm_dap_actors_done(void) {
    pal_mutex_lock(g_dap.mx);
    g_dap.actors_done = 1;
    size_t n = g_dap.started_len;
    g_dap.started_len = 0;
    pal_mutex_unlock(g_dap.mx);
    for (size_t i = 0; i < n; i++) {
        kqvm_json_t* body = kqvm_json_object();
        kqvm_json_set(body, "reason", kqvm_json_string("exited"));
        kqvm_json_set(body, "threadId", kqvm_json_int((int64_t)g_dap.started[i]));
        kqvm_dap_event("thread", body);
    }
}

void kqvm_dap_program_finished(int exit_code) {
    kqvm_dap_active = 0;
    KQVM_DBG_STORE(&kqvm_debug_mem_watch, 0);
    if (g_dap.listening) {
        /* the program's output was never taken; a client attached hears of the end, and the
         * process ends without waiting for it */
        kqvm_json_t* body = kqvm_json_object();
        kqvm_json_set(body, "exitCode", kqvm_json_int(exit_code));
        kqvm_dap_event("exited", body);
        kqvm_dap_event("terminated", NULL);
        if (g_dap.listen_path[0] != '\0') {
            (void)remove(g_dap.listen_path);
        }
        return;
    }
    /* A launch still unanswered: the program failed before running. */
    kqvm_dap_launch_result(0, "The program could not be started");
    /* Relay everything the program wrote: closing the write ends ends the
     * relay once the pipes are drained. */
    fflush(stdout);
    fflush(stderr);
    int devnull = pal_fd_open_null(1);
    if (devnull >= 0) {
        pal_fd_redirect(devnull, 1);
        pal_fd_redirect(devnull, 2);
        pal_fd_close(devnull);
    }
    if (g_dap.relay != NULL) {
        pal_thread_join(g_dap.relay);
        g_dap.relay = NULL;
    }

    pal_mutex_lock(g_dap.mx);
    g_dap.program_state = 2;
    pal_cond_broadcast(g_dap.cv);
    pal_mutex_unlock(g_dap.mx);

    kqvm_json_t* body = kqvm_json_object();
    kqvm_json_set(body, "exitCode", kqvm_json_int(exit_code));
    kqvm_dap_event("exited", body);
    kqvm_dap_event("terminated", NULL);

    pal_mutex_lock(g_dap.mx);
    while (!g_dap.disconnected) {
        pal_cond_wait(g_dap.cv, g_dap.mx);
    }
    pal_mutex_unlock(g_dap.mx);
}

#endif /* KQVM_ENABLE_DEBUG */
