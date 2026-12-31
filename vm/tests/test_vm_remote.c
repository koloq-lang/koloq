/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* test_vm_remote.c -- calls between two nodes (kqvm/remote.h) on the frame-register VM with its
 * scheduler, the other node ("node-b") played by hand over a link of two pairs of local sockets.
 * Going out: an await through a proxy writes a MESSAGE -- the method by its type, its name and its
 * signature's fingerprint (BLAKE3 of `fnobj(ptr,int64)->int64`, `self` its `ptr`), its arguments,
 * its sequence -- and the REPLY's value comes back; an
 * exception of a class this program has not comes back as RemoteFailureException; a REFUSAL of
 * an unknown method raises UnknownMessageException; the link lost while waiting raises
 * ActorUnreachableException; a link whose queue is full raises LinkSaturatedException, nothing
 * sent; an await carries its delay -- the shorter of its own and what is left of the deadline it runs
 * under -- and its call id, and sends a CANCEL of it when the delay ends. A NOT-HERE that names a node
 * linked moves the proxy there and sends the MESSAGE again; its caller sees only a delay. Coming in: a MESSAGE for an actor bound to its identity runs its method and its REPLY goes
 * back under the caller's correlation; a MESSAGE for no actor here is answered NOT-HERE, one from
 * a caller that is not the link's node and one of a method unknown are refused, one older than the
 * last of its sequence is dropped and counted, a reply that holds a future is answered
 * RemoteFailureException; a call whose CANCEL came first, or whose delay ended before it ran, does
 * not run.
 * Exit 0 = PASS.
 *
 * Counter: n : int64; init(v) { n = v }; get() -> int64 { return n }; sum(x) -> int64 { return n + x }.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "blake3.h"
#include "kqvm/call_context.h"
#include "kqvm/actor.h"
#include "kqvm/actor_glue.h"
#include "kqvm/cpu.h"
#include "kqvm/determinism.h"
#include "kqvm/frame.h"
#include "kqvm/link.h"
#include "kqvm/memory.h"
#include "kqvm/native.h"
#include "kqvm/native_mask.h"
#include "kqvm/pal.h"
#include "kqvm/remote.h"
#include "kqvm/vm.h"
#include "test_socketpair.h"

static int failures = 0;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; printf("  FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

#define COUNTER   ((kqvm_type_id_t)(KQVM_USER_TYPE_ID_START + 0))
#define EXC_FIRST ((kqvm_type_id_t)(KQVM_USER_TYPE_ID_START + 1))
#define FN_GET    ((kqvm_type_id_t)(KQVM_USER_TYPE_ID_START + 7))
#define FN_SUM    ((kqvm_type_id_t)(KQVM_USER_TYPE_ID_START + 8))
#define CAPABILITY ((kqvm_type_id_t)(KQVM_USER_TYPE_ID_START + 9))
/* fut's result, made of types without a name of their own, numbered as one binary numbers them */
#define ARR_STR   ((kqvm_type_id_t)(KQVM_USER_TYPE_ID_START + 10))
#define NAMES     ((kqvm_type_id_t)(KQVM_USER_TYPE_ID_START + 11))
#define TUP       ((kqvm_type_id_t)(KQVM_USER_TYPE_ID_START + 12))
#define VAR       ((kqvm_type_id_t)(KQVM_USER_TYPE_ID_START + 13))
#define ARR_FIX   ((kqvm_type_id_t)(KQVM_USER_TYPE_ID_START + 14))
#define FN_FUT    ((kqvm_type_id_t)(KQVM_USER_TYPE_ID_START + 15))
enum { S_COUNTER, S_INIT, S_GET, S_SUM, S_FUT, S_C_INIT, S_C_GET, S_C_SUM, S_C_FUT, S_MESSAGE, S_TARGET, S_DETAIL,
       S_UNREACH, S_STALE, S_SATURATED, S_LARGE, S_UNKNOWN, S_FAILURE, S_REMOTE, S_CAPABILITY, S_ARR_STR, S_NAMES, S_TUP, S_VAR,
       S_ARR_FIX, S_COUNT };
static const char* const strings[S_COUNT] = {
    "Counter", "init", "get", "sum", "fut", "Counter@init", "Counter@get", "Counter@sum", "Counter@fut", "message", "target", "detail",
    "root_ActorUnreachableException", "root_StaleReferenceException", "root_LinkSaturatedException",
    "root_MessageTooLargeException", "root_UnknownMessageException", "root_RemoteFailureException",
    "root_RemoteActorException", "koloq_capability_exception", "array#7", "Names", "tuple#2", "variant#11", "array#3" };
#define EXC_COUNT 6   /* S_UNREACH .. S_FAILURE */
static kqvm_field_t fields[1 + 3 * EXC_COUNT + 1];

/* the ranks of Counter's virtual slots: init 0, get 1, sum 2 */
#define RANK_GET 1u
#define RANK_SUM 2u

/* functions: 0 main_get, 1 main_sum, 2 main_spawn, 3 Counter@init, 4 Counter@get, 5 Counter@sum */
static kqvm_slot_t k[6];   /* K[0] COUNTER, K[1] the proxy, K[2] get by slot, K[3] sum by slot */
static const uint32_t f_main_get[] = {        /* p = the proxy; halt await p.get() */
    KQVM_ABX(KQVM_OP_LOADK, 1, 1),
    KQVM_ABC(KQVM_OP_ACALLW, 1, 2, 0),
    KQVM_ABC(KQVM_OP_HALT, 1, 0, 0),
};
static const uint32_t f_main_sum[] = {        /* p = the proxy; halt await p.sum(7) */
    KQVM_ABX(KQVM_OP_LOADK, 1, 1),
    KQVM_ASBX(KQVM_OP_LOADI, 2, 7),
    KQVM_ABC(KQVM_OP_ACALLW, 1, 3, 1),
    KQVM_ABC(KQVM_OP_HALT, 1, 0, 0),
};
static const uint32_t f_main_spawn[] = {      /* c = spawn Counter(5); halt c */
    KQVM_ASBX(KQVM_OP_LOADI, 2, 5),
    KQVM_ABC(KQVM_OP_ASPAWN, 1, 0, 1),
    KQVM_ABC(KQVM_OP_HALT, 1, 0, 0),
};
static const uint32_t f_c_init[] = { KQVM_ABC(KQVM_OP_SETF, 0, 0, 1), KQVM_ABC(KQVM_OP_RET0, 0, 0, 0) };
static const uint32_t f_c_get[] = { KQVM_ABC(KQVM_OP_GETF, 1, 0, 0), KQVM_ABC(KQVM_OP_RET, 1, 0, 0) };
static const uint32_t f_c_sum[] = { KQVM_ABC(KQVM_OP_GETF, 2, 0, 0), KQVM_ABC(KQVM_OP_ADDL, 2, 2, 1), KQVM_ABC(KQVM_OP_RET, 2, 0, 0) };
static const uint32_t f_c_fut[] = { KQVM_ABX(KQVM_OP_LOADK, 1, 4), KQVM_ABC(KQVM_OP_RET, 1, 0, 0) };   /* a future: no writing */
static const kqvm_fn_t fns[] = {
    { f_main_get, 0, 3, 0, KQVM_TYPE_INT64, 0, 3, 0, 0, k, 6, NULL, 0, NULL, 0, NULL, 0 },
    { f_main_sum, 3, 4, 0, KQVM_TYPE_INT64, 0, 3, 0, 0, k, 6, NULL, 0, NULL, 0, NULL, 0 },
    { f_main_spawn, 7, 3, 0, KQVM_TYPE_INT64, 0, 3, 0, 0, k, 6, NULL, 0, NULL, 0, NULL, 0 },
    { f_c_init, 10, 2, S_C_INIT, KQVM_TYPE_NONE, 2, 2, 0, 0, NULL, 0, NULL, 0, NULL, 0, NULL, 0 },
    { f_c_get, 12, 2, S_C_GET, KQVM_TYPE_INT64, 1, 2, 0, 0, NULL, 0, NULL, 0, NULL, 0, NULL, 0 },
    { f_c_sum, 14, 3, S_C_SUM, KQVM_TYPE_INT64, 2, 3, 0, 0, NULL, 0, NULL, 0, NULL, 0, NULL, 0 },
    { f_c_fut, 17, 2, S_C_FUT, KQVM_TYPE_FUTURE, 1, 2, 0, 0, k, 6, NULL, 0, NULL, 0, NULL, 0 },
};

static kqvm_cpu_t cpu;
static kqvm_prog_t prog;

/* ---- The other node, by hand ---------------------------------------------------------------------- */

typedef struct {
    pal_socket_t control[2], data[2];   /* [0] the link's end, [1] the peer's */
} pairs_t;

static const char* g_peer = "node-b";   /* the node the test plays */

static void write_all(pal_socket_t fd, const uint8_t* b, size_t n) {
    while (n > 0) {
        long w = pal_socket_send(fd, b, n);
        if (w <= 0) return;
        b += w;
        n -= (size_t)w;
    }
}

static int read_exact(pal_socket_t fd, uint8_t* b, size_t n) {
    while (n > 0) {
        long r = pal_socket_recv(fd, b, n);
        if (r <= 0) return 0;
        b += r;
        n -= (size_t)r;
    }
    return 1;
}

static void hello(pal_socket_t fd, int lane, const uint8_t* id) {
    kqvm_link_hello_t h;
    memset(&h, 0, sizeof h);
    h.major = KQVM_LINK_MAJOR;
    h.lane = (uint8_t)lane;
    h.node.bytes = g_peer;
    h.node.len = (uint32_t)strlen(g_peer);
    h.max_frame = KQVM_LINK_MAX_FRAME;
    memcpy(h.link, id, KQVM_LINK_ID_SIZE);
    kqvm_frame_buf_t b;
    kqvm_frame_buf_init(&b);
    kqvm_link_hello_write(&b, &h);
    write_all(fd, b.data, b.len);
    kqvm_frame_buf_free(&b);
}

static int read_hello(pal_socket_t fd) {
    uint8_t store[1024];
    size_t len = 0;
    kqvm_link_hello_t h;
    for (;;) {
        size_t used = 0;
        if (kqvm_link_hello_read(store, len, &h, &used) == KQVM_FRAME_OK) return 1;
        long r = pal_socket_recv(fd, store + len, sizeof store - len);
        if (r <= 0) return 0;
        len += (size_t)r;
    }
}

static void peer_handshake(void* raw) {
    pairs_t* p = (pairs_t*)raw;
    uint8_t id[KQVM_LINK_ID_SIZE];
    for (unsigned i = 0; i < KQVM_LINK_ID_SIZE; i++) id[i] = (uint8_t)(0xB0 + i);
    hello(p->control[1], KQVM_LANE_CONTROL, id);
    read_hello(p->control[1]);
    hello(p->data[1], KQVM_LANE_DATA, id);   /* "node-b" > "node-a": its identifier is the link's */
    read_hello(p->data[1]);
}

static uint64_t open_link(pairs_t* p) {
    CHECK(test_socketpair(p->control) && test_socketpair(p->data), "two pairs of local sockets");
    pal_thread_t* t = pal_thread_create(peer_handshake, p);
    kqvm_link_conn_t c = {p->control[0], NULL};
    kqvm_link_conn_t d = {p->data[0], NULL};
    char reason[KQVM_LINK_REASON_MAX];
    int status = 0;
    uint64_t h = kqvm_link_open(g_peer, c, d, reason, sizeof reason, &status);
    pal_thread_join(t);
    CHECK(h != 0, "the link opens: %s", reason);
    return h;
}

static void close_peer(pairs_t* p) {
    pal_socket_close(p->control[1]);
    pal_socket_close(p->data[1]);
}

/* One frame read whole from `fd`: malloc'd, its length in *len; NULL at the end. */
static uint8_t* read_frame(pal_socket_t fd, size_t* len) {
    uint8_t head[4];
    if (!read_exact(fd, head, 4)) return NULL;
    size_t n = (size_t)head[0] | ((size_t)head[1] << 8) | ((size_t)head[2] << 16) | ((size_t)head[3] << 24);
    uint8_t* b = (uint8_t*)malloc(n + 4);
    memcpy(b, head, 4);
    if (!read_exact(fd, b + 4, n)) {
        free(b);
        return NULL;
    }
    *len = n + 4;
    return b;
}

/* The next frame of the control lane that is not an ACK. */
static uint8_t* read_control(pairs_t* p, size_t* len) {
    for (;;) {
        uint8_t* b = read_frame(p->control[1], len);
        if (b == NULL || b[4] != KQVM_FRAME_ACK) return b;
        free(b);
    }
}

static void send_ack(pairs_t* p, uint64_t number) {
    kqvm_frame_buf_t b;
    kqvm_frame_buf_init(&b);
    kqvm_frame_write_ack(&b, number);
    write_all(p->control[1], b.data, b.len);
    kqvm_frame_buf_free(&b);
}

/* A value written as the link writes it, by the test's CPU. */
static uint8_t* int_value(int64_t v, size_t* len) {
    kqvm_val_t val = kqvm_val_i64(KQVM_TYPE_INT64, v);
    uint8_t* out = NULL;
    char why[128];
    CHECK(kqvm_frame_values_write(&cpu, &val, 1, &out, len, why, sizeof why), "a value written: %s", why);
    return out;
}

static int64_t int_read(const uint8_t* bytes, size_t len, uint32_t n) {
    kqvm_val_t vals[2];
    char why[128];
    cpu.gc_suspended++;
    int ok = kqvm_frame_values_read(&cpu, 0, bytes, len, n, NULL, vals, why, sizeof why);
    cpu.gc_suspended--;
    CHECK(ok, "values read: %s", why);
    return ok ? vals[n - 1].as.i64 : -1;
}

static uint64_t g_number = 0;   /* the peer's data frames, numbered */

static void send_reply(pairs_t* p, uint64_t correlation, uint8_t outcome, const char* cls, const char* text,
                       const uint8_t* value, size_t value_len) {
    kqvm_frame_reply_t r;
    memset(&r, 0, sizeof r);
    r.frame = ++g_number;
    r.correlation = correlation;
    r.outcome = outcome;
    r.class_name.bytes = cls;
    r.class_name.len = (uint32_t)strlen(cls);
    r.text.bytes = text;
    r.text.len = (uint32_t)strlen(text);
    r.value = value;
    r.value_len = value_len;
    kqvm_frame_buf_t b;
    kqvm_frame_buf_init(&b);
    kqvm_frame_write_reply(&b, &r);
    write_all(p->data[1], b.data, b.len);
    kqvm_frame_buf_free(&b);
}

/* ---- Running the program -------------------------------------------------------------------------- */

typedef struct {
    uint32_t entry;
    kqvm_status_t status;
    int halt;
    char headline[256];
} run_t;

static void run_main(void* raw) {
    run_t* r = (run_t*)raw;
    kqvm_vm_t vm;
    prog.entry = r->entry;
    r->status = KQVM_STATUS_FAULTED;
    r->halt = -1;
    r->headline[0] = '\0';
    if (!kqvm_vm_init(&vm, &cpu, &prog)) return;
    cpu.halt_code = -1;
    cpu.status = KQVM_STATUS_RUNNING;
    cpu.last_uncaught_exc_addr = 0;
    r->status = kqvm_vm_run(&vm, 0);
    r->halt = (int)cpu.halt_code;
    if (r->status == KQVM_STATUS_FAULTED && cpu.last_uncaught_exc_addr == 0) {
        snprintf(r->headline, sizeof r->headline, "fault 0x%02X at word %ld", vm.fault_opcode, (long)(vm.pc - vm.fn->code - 1));
    }
    if (cpu.last_uncaught_exc_addr != 0) {
        kqvm_cpu_exception_headline(&cpu, cpu.last_uncaught_exc_addr, r->headline, sizeof r->headline);
    }
    kqvm_vm_free(&vm);
}

/* The program's main `entry` started on a thread of its own: the test plays the peer meanwhile. */
static pal_thread_t* start_main(run_t* r, uint32_t entry) {
    r->entry = entry;
    return pal_thread_create(run_main, r);
}

/* The MESSAGE the program wrote, read on the peer's data lane: 1, its frame in *frame (free it). */
static int read_message(pairs_t* p, kqvm_frame_message_t* m, uint8_t** frame) {
    size_t len = 0;
    *frame = read_frame(p->data[1], &len);
    if (*frame == NULL || (*frame)[4] != KQVM_FRAME_MESSAGE) return 0;
    return kqvm_frame_read_message(*frame + 5, len - 5, m) == KQVM_FRAME_OK;
}

static int str_is(kqvm_frame_str_t s, const char* text) {
    return s.len == strlen(text) && memcmp(s.bytes, text, s.len) == 0;
}

/* ---- The tests ------------------------------------------------------------------------------------ */

static uint8_t g_sig_get[16], g_sig_sum[16], g_sig_fut[16];

static void fingerprint(const char* sig, uint8_t out[16]) {
    blake3_hasher h;
    blake3_hasher_init(&h);
    blake3_hasher_update(&h, sig, strlen(sig));
    blake3_hasher_finalize(&h, out, 16);
}

static void test_going_out(uint64_t proxy, pairs_t* p) {
    printf("going out: a MESSAGE, its REPLY; its call id, its trace under a span of its own\n");
    run_t r;
    static const char parent[] = "00-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-01";
    cpu.msg_trace = kqvm_trace_make(parent, sizeof parent - 1, "vendor=1", 8);   /* the program's trace */
    CHECK(cpu.msg_trace != NULL, "a trace for the program");
    pal_thread_t* t = start_main(&r, 1);   /* await p.sum(7) */
    kqvm_frame_message_t m = {0};
    uint8_t* frame = NULL;
    CHECK(read_message(p, &m, &frame), "a MESSAGE on the data lane");
    uint8_t id_bytes[KQVM_CALL_ID_BYTES];
    CHECK(kqvm_call_id_parse(m.call_id.bytes, m.call_id.len, id_bytes), "its call id, 32 lowercase hex digits: %.*s",
          (int)m.call_id.len, m.call_id.bytes);
    CHECK(m.traceparent.len == 55 && memcmp(m.traceparent.bytes, parent, 36) == 0 &&
              memcmp(m.traceparent.bytes + 36, parent + 36, 16) != 0 && memcmp(m.traceparent.bytes + 52, parent + 52, 3) == 0 &&
              kqvm_traceparent_valid(m.traceparent.bytes, m.traceparent.len) && str_is(m.tracestate, "vendor=1"),
          "its trace: the same trace id and flags, a parent id of its own, the state: %.*s %.*s", (int)m.traceparent.len,
          m.traceparent.bytes, (int)m.tracestate.len, m.tracestate.bytes);
    CHECK(m.frame == 1 && str_is(m.target, "cnx://node-b/counter") && m.target_epoch == 3, "its target and epoch");
    CHECK(str_is(m.type, "Counter") && str_is(m.method, "sum"), "its method by type and name: %.*s %.*s",
          (int)m.type.len, m.type.bytes, (int)m.method.len, m.method.bytes);
    CHECK(m.call_kind == 2 && m.correlation != 0 && m.sequence == 1, "an await, its correlation, sequence 1");
    CHECK(m.caller.kind == 2 && str_is(m.caller.node, "node-a"), "its caller: the program of node-a");
    CHECK(m.arg_count == 1 && int_read(m.args, m.args_len, 1) == 7, "its argument, 7");
    memcpy(g_sig_sum, m.signature, 16);
    uint8_t expected[16];
    fingerprint("fnobj(ptr,int64)->int64", expected);
    CHECK(memcmp(m.signature, expected, 16) == 0, "its signature's fingerprint: BLAKE3 of fnobj(ptr,int64)->int64");
    send_ack(p, m.frame);
    size_t vlen = 0;
    uint8_t* value = int_value(49, &vlen);
    send_reply(p, m.correlation, 0, "", "", value, vlen);
    pal_free(value);
    free(cpu.msg_trace);
    cpu.msg_trace = NULL;
    free(frame);
    pal_thread_join(t);
    CHECK(r.status == KQVM_STATUS_HALTED && r.halt == 49, "the reply's value: status %d halt %d %s", (int)r.status,
          r.halt, r.headline);

    printf("going out: the sequence, an exception from the peer\n");
    t = start_main(&r, 0);   /* await p.get() */
    CHECK(read_message(p, &m, &frame), "a MESSAGE");
    CHECK(str_is(m.method, "get") && m.sequence == 2 && m.arg_count == 0, "get, sequence 2, no argument");
    memcpy(g_sig_get, m.signature, 16);
    fingerprint("fnobj(ptr)->int64", expected);
    CHECK(memcmp(m.signature, expected, 16) == 0, "get's: BLAKE3 of fnobj(ptr)->int64");
    send_ack(p, m.frame);
    send_reply(p, m.correlation, 1, "shop.OutOfStock", "no more", NULL, 0);
    free(frame);
    pal_thread_join(t);
    CHECK(r.status == KQVM_STATUS_FAULTED && strstr(r.headline, "RemoteFailureException") != NULL &&
          strstr(r.headline, "no more") != NULL, "RemoteFailureException with its text: %s", r.headline);

    printf("going out: a REFUSAL\n");
    t = start_main(&r, 0);
    CHECK(read_message(p, &m, &frame), "a MESSAGE");
    send_ack(p, m.frame);
    kqvm_frame_buf_t b;
    kqvm_frame_buf_init(&b);
    kqvm_frame_write_refusal(&b, m.frame, KQVM_REFUSED_UNKNOWN_METHOD, "no such method", 14, 0);
    write_all(p->control[1], b.data, b.len);
    kqvm_frame_buf_free(&b);
    free(frame);
    pal_thread_join(t);
    CHECK(r.status == KQVM_STATUS_FAULTED && strstr(r.headline, "UnknownMessageException") != NULL,
          "UnknownMessageException: %s", r.headline);

    printf("going out: the delay and the call id; a CANCEL when the delay ends\n");
    char tmp[1024], conf[1100];
    FILE* cf = pal_fs_default_temp_dir(tmp, sizeof tmp) ? pal_fs_mkstemp(tmp, "test_vm_remote_", ".toml", conf, sizeof conf) : NULL;
    static const char toml[] = "[runtime]\ncall_wait_timeout = \"200ms\"\n";
    CHECK(cf != NULL && fwrite(toml, 1, sizeof toml - 1, cf) == sizeof toml - 1, "a runtime.toml");
    if (cf != NULL) fclose(cf);
    pal_env_set("KOLOQ_RUNTIME_CONFIG", conf);
    char* error = NULL;
    CHECK(kqvm_runtime_config_load(&error), "a limit of 200 ms: %s", error != NULL ? error : "");
    free(error);
    t = start_main(&r, 0);   /* await p.get(), never answered */
    CHECK(read_message(p, &m, &frame), "a MESSAGE");
    char id[64];
    snprintf(id, sizeof id, "%.*s", (int)m.call_id.len, m.call_id.bytes);
    CHECK(m.delay_ms == 200 && kqvm_call_id_parse(m.call_id.bytes, m.call_id.len, id_bytes) &&
              m.traceparent.len == 0 && m.tracestate.len == 0,
          "its delay, 200 ms, a call id of its own, no trace: %llu %s", (unsigned long long)m.delay_ms, id);
    send_ack(p, m.frame);
    free(frame);
    size_t clen = 0;
    uint8_t* f = read_control(p, &clen);
    kqvm_frame_str_t cancelled = {0};
    CHECK(f != NULL && f[4] == KQVM_FRAME_CANCEL && kqvm_frame_read_cancel(f + 5, clen - 5, &cancelled) == KQVM_FRAME_OK &&
          str_is(cancelled, id), "a CANCEL of that call id");
    free(f);
    pal_thread_join(t);
    CHECK(r.status == KQVM_STATUS_FAULTED, "the caller's delay ended: its await failed (%s; this program has no "
          "ActorTimeoutException class)", r.headline);
    pal_env_unset("KOLOQ_RUNTIME_CONFIG");
    remove(conf);
    kqvm_runtime_config_reset();

    printf("going out: the deadline of the chain of callers bounds the delay\n");
    uint64_t now = kqvm_clock_monotonic_ns();
    cpu.call_deadline_ns = now + 100000000u;   /* 100 ms left */
    uint32_t lim0 = kqvm_cpu_call_limit_ms(&cpu, 0), lim50 = kqvm_cpu_call_limit_ms(&cpu, 50);
    uint32_t lim5000 = kqvm_cpu_call_limit_ms(&cpu, 5000);
    CHECK(lim0 > 0 && lim0 <= 100 && lim50 == 50 && lim5000 > 0 && lim5000 <= 100,
          "the shorter of its own and what is left: %u %u %u", lim0, lim50, lim5000);
    cpu.call_deadline_ns = now - 1u;
    CHECK(kqvm_cpu_call_limit_ms(&cpu, 0) == 1 && kqvm_cpu_call_limit_ms(&cpu, 5000) == 1, "a deadline passed: 1 ms");
    cpu.call_deadline_ns = kqvm_clock_monotonic_ns() + 150000000u;   /* the program runs under 150 ms left */
    t = start_main(&r, 0);   /* await p.get(), no limit of its own */
    CHECK(read_message(p, &m, &frame), "a MESSAGE");
    CHECK(m.delay_ms > 0 && m.delay_ms <= 150, "its delay, what is left of the deadline: %llu",
          (unsigned long long)m.delay_ms);
    send_ack(p, m.frame);
    value = int_value(5, &vlen);
    send_reply(p, m.correlation, 0, "", "", value, vlen);
    pal_free(value);
    free(frame);
    pal_thread_join(t);
    CHECK(r.status == KQVM_STATUS_HALTED && r.halt == 5, "answered in time: %d", r.halt);
    cpu.call_deadline_ns = 0;

    printf("going out: NOT-HERE naming a node linked: the call goes there, its caller sees a delay\n");
    g_peer = "node-c";
    pairs_t q;
    uint64_t to_c = open_link(&q);
    g_peer = "node-b";
    uint64_t to_b = 0;
    char where[64];
    CHECK(kqvm_actor_proxy_route(cpu.actor_registry, proxy, &to_b, where, where, sizeof where, &(uint64_t){0}),
          "the proxy's route");
    t = start_main(&r, 0);   /* await p.get() */
    CHECK(read_message(p, &m, &frame), "a MESSAGE to node-b");
    uint64_t correlation = m.correlation;
    snprintf(id, sizeof id, "%.*s", (int)m.call_id.len, m.call_id.bytes);
    send_ack(p, m.frame);
    kqvm_frame_buf_init(&b);
    kqvm_frame_write_not_here(&b, m.frame, "node-c", 6);
    write_all(p->control[1], b.data, b.len);
    kqvm_frame_buf_free(&b);
    free(frame);
    CHECK(read_message(&q, &m, &frame), "the same MESSAGE again, to node-c");
    CHECK(m.correlation == correlation && str_is(m.method, "get") && str_is(m.target, "cnx://node-b/counter") &&
              str_is(m.call_id, id),
          "its correlation, its method, its target and its call id kept");
    send_ack(&q, m.frame);
    value = int_value(77, &vlen);
    g_number = 0;
    send_reply(&q, m.correlation, 0, "", "", value, vlen);
    pal_free(value);
    free(frame);
    pal_thread_join(t);
    CHECK(r.status == KQVM_STATUS_HALTED && r.halt == 77, "answered from node-c: %d %s", r.halt, r.headline);
    uint64_t now_link = 0;
    CHECK(kqvm_actor_proxy_route(cpu.actor_registry, proxy, &now_link, where, where, sizeof where, &(uint64_t){0}) &&
              now_link == to_c,
          "the proxy goes by node-c's link now");
    (void)kqvm_actor_proxy_set_link(cpu.actor_registry, proxy, to_b);   /* back, for what follows */
    close_peer(&q);
    (void)proxy;
}

static void test_lost_and_saturated(kqvm_actor_registry_t* reg, uint64_t proxy) {
    printf("going out: the link lost while waiting\n");
    pairs_t p;
    uint64_t link = open_link(&p);
    kqvm_actor_proxy_set_link(reg, proxy, link);
    run_t r;
    pal_thread_t* t = start_main(&r, 0);
    kqvm_frame_message_t m;
    uint8_t* frame = NULL;
    CHECK(read_message(&p, &m, &frame), "a MESSAGE");
    free(frame);
    close_peer(&p);
    pal_thread_join(t);
    CHECK(r.status == KQVM_STATUS_FAULTED && strstr(r.headline, "ActorUnreachableException") != NULL,
          "ActorUnreachableException: %s", r.headline);

    printf("going out: the link's queue full\n");
    kqvm_link_set_queue_limit(16);
    link = open_link(&p);
    kqvm_link_set_queue_limit(KQVM_LINK_QUEUE_DEFAULT);
    kqvm_actor_proxy_set_link(reg, proxy, link);
    t = start_main(&r, 0);
    pal_thread_join(t);
    CHECK(r.status == KQVM_STATUS_FAULTED && strstr(r.headline, "LinkSaturatedException") != NULL,
          "LinkSaturatedException: %s", r.headline);
    size_t frames = 9;
    CHECK(kqvm_link_queued(link, NULL, &frames) && frames == 0, "nothing sent");
    close_peer(&p);
}

/* `kqvm-dbg --isolated`: a copy that speaks to no one. An await through a proxy sends nothing and
 * raises CapabilityException; the audit hook hears of it, with the proxy's identity. */
static char g_heard[256];

static void heard(uint64_t actor_id, const char* event, const char* what) {
    (void)actor_id;
    snprintf(g_heard, sizeof g_heard, "%s %s", event, what);
}

static void test_isolated(kqvm_actor_registry_t* reg, uint64_t proxy) {
    printf("going out: a copy that speaks to no one\n");
    pairs_t p;
    uint64_t link = open_link(&p);
    kqvm_actor_proxy_set_link(reg, proxy, link);
    kqvm_isolated = 1;
    kqvm_set_audit_hook(heard);
    g_heard[0] = '\0';
    run_t r;
    pal_thread_t* t = start_main(&r, 0);
    pal_thread_join(t);
    kqvm_isolated = 0;
    kqvm_set_audit_hook(NULL);
    CHECK(r.status == KQVM_STATUS_FAULTED && strstr(r.headline, "the message to cnx://node-b/counter is intercepted") != NULL,
          "CapabilityException, the message intercepted: %s", r.headline);
    CHECK(strcmp(g_heard, "message cnx://node-b/counter") == 0, "the audit hook told: %s", g_heard);
    size_t frames = 9;
    CHECK(kqvm_link_queued(link, NULL, &frames) && frames == 0, "nothing sent");
    close_peer(&p);
}

/* The messages `actor` handled to their end (kqvm_actor_t.busy_messages), read as another thread
 * writes it. */
static uint64_t handled_by(const kqvm_actor_t* actor) {
#if defined(_MSC_VER)
    return *(volatile const uint64_t*)&actor->busy_messages;
#else
    return __atomic_load_n(&actor->busy_messages, __ATOMIC_ACQUIRE);
#endif
}

/* A MESSAGE from the peer: to `target`, `method` with `arg` (none when < 0). */
/* the next MESSAGEs' call id (NULL: one of every call) and delay */
static const char* g_call_id = NULL;
#define CALL_ID_ANY "0123456789abcdef0123456789abcdef"
#define CALL_ID_90 "90909090909090909090909090909090"
#define CALL_ID_91 "91919191919191919191919191919191"
static uint64_t g_delay_ms = 0;
static const char* g_caller_package = NULL;   /* the next MESSAGEs' caller package, `g_caller_package_len` bytes */
static uint32_t g_caller_package_len = 0;
static const char* g_ctx_key = NULL;          /* the next MESSAGEs' one context value, NULL: none */
static const char* g_ctx_value = NULL;

static void send_message(pairs_t* p, const char* target, const char* node, const char* method, const uint8_t sig[16],
                         int64_t arg, uint64_t sequence, uint64_t correlation) {
    kqvm_frame_message_t m;
    memset(&m, 0, sizeof m);
    m.frame = ++g_number;
    m.target.bytes = target;
    m.target.len = (uint32_t)strlen(target);
    m.target_epoch = 1;
    m.sender.bytes = "cnx://node-b/client";
    m.sender.len = 19;
    m.sender_epoch = 1;
    m.sequence = sequence;
    m.type.bytes = "Counter";
    m.type.len = 7;
    m.method.bytes = method;
    m.method.len = (uint32_t)strlen(method);
    memcpy(m.signature, sig, 16);
    m.call_kind = 2;
    m.correlation = correlation;
    m.caller.kind = 1;
    m.caller.package.bytes = g_caller_package != NULL ? g_caller_package : "";
    m.caller.package.len = g_caller_package != NULL ? g_caller_package_len : 0;
    m.caller.node.bytes = node;
    m.caller.node.len = (uint32_t)strlen(node);
    m.call_id.bytes = g_call_id != NULL ? g_call_id : CALL_ID_ANY;
    m.call_id.len = (uint32_t)strlen(m.call_id.bytes);
    m.delay_ms = g_delay_ms;
    if (g_ctx_key != NULL) {
        m.value_count = 1;
        m.keys[0].bytes = g_ctx_key;
        m.keys[0].len = (uint32_t)strlen(g_ctx_key);
        m.values[0].bytes = g_ctx_value;
        m.values[0].len = (uint32_t)strlen(g_ctx_value);
    }
    uint8_t* args = NULL;
    size_t args_len = 0;
    if (arg >= 0) {
        args = int_value(arg, &args_len);
        m.arg_count = 1;
    } else {
        char why[64];
        CHECK(kqvm_frame_values_write(&cpu, NULL, 0, &args, &args_len, why, sizeof why), "no value written: %s", why);
    }
    m.args = args;
    m.args_len = args_len;
    kqvm_frame_buf_t b;
    kqvm_frame_buf_init(&b);
    kqvm_frame_write_message(&b, &m);
    write_all(p->data[1], b.data, b.len);
    kqvm_frame_buf_free(&b);
    pal_free(args);
}

static uint64_t test_coming_in(kqvm_actor_registry_t* reg) {
    printf("coming in: a MESSAGE to an actor of this node, its REPLY\n");
    run_t r;
    pal_thread_t* t = start_main(&r, 2);   /* c = spawn Counter(5) */
    pal_thread_join(t);
    uint64_t counter = (uint64_t)r.halt;
    CHECK(r.status == KQVM_STATUS_HALTED && counter != 0, "a Counter spawned: %d", r.halt);
    CHECK(kqvm_remote_bind(reg, counter, "cnx://node-a/counter", 1, 1), "bound to its identity");
    pairs_t p;
    g_number = 0;
    uint64_t link = open_link(&p);
    /* fut's result is made of types the registry names by their rank (`array#3`): its fingerprint
     * names them by what they are made of, an alias by what it stands for */
    fingerprint("fnobj(ptr)->array<variant<int16,tuple<string,array<string>>>,4>", g_sig_fut);
    send_message(&p, "cnx://node-a/counter", "node-b", "sum", g_sig_sum, 10, 1, 77);
    size_t len = 0;
    uint8_t* f = read_frame(p.data[1], &len);
    kqvm_frame_reply_t reply = {0};
    CHECK(f != NULL && f[4] == KQVM_FRAME_REPLY && kqvm_frame_read_reply(f + 5, len - 5, &reply) == KQVM_FRAME_OK,
          "a REPLY on the data lane");
    if (f != NULL && f[4] == KQVM_FRAME_REPLY) {
        CHECK(reply.correlation == 77 && reply.outcome == 0 && str_is(reply.call_id, CALL_ID_ANY),
              "under the caller's correlation and its call id, a value");
        CHECK(int_read(reply.value, reply.value_len, 1) == 15, "5 + 10");
        send_ack(&p, reply.frame);
    }
    free(f);

    printf("coming in: NOT-HERE, refusals, a late message\n");
    send_message(&p, "cnx://node-a/nobody", "node-b", "sum", g_sig_sum, 1, 1, 78);
    f = read_control(&p, &len);
    CHECK(f != NULL && f[4] == KQVM_FRAME_NOT_HERE, "NOT-HERE for no actor here");
    free(f);
    send_message(&p, "cnx://node-a/counter", "node-c", "sum", g_sig_sum, 1, 2, 79);
    f = read_control(&p, &len);
    uint64_t frame = 0;
    uint8_t reason = 0;
    kqvm_frame_str_t text = {0};
    CHECK(f != NULL && f[4] == KQVM_FRAME_REFUSAL && kqvm_frame_read_refusal(f + 5, len - 5, &frame, &reason, &text, NULL) ==
          KQVM_FRAME_OK && reason == KQVM_REFUSED_RIGHT, "a caller not of the link's node: refused, reason %u", reason);
    free(f);
    /* a caller whose strings hold a unit separator or a NUL, which part its text: refused */
    static const char* const bad_packages[2] = {"sh\x1fop", "sh\0op"};
    for (int i = 0; i < 2; i++) {
        g_caller_package = bad_packages[i];
        g_caller_package_len = 5;
        send_message(&p, "cnx://node-a/counter", "node-b", "sum", g_sig_sum, 1, 2, 79);
        f = read_control(&p, &len);
        CHECK(f != NULL && f[4] == KQVM_FRAME_REFUSAL && kqvm_frame_read_refusal(f + 5, len - 5, &frame, &reason, &text, NULL) ==
              KQVM_FRAME_OK && reason == KQVM_REFUSED_UNREADABLE, "a caller holding %s: refused, reason %u",
              i == 0 ? "U+001F" : "a NUL", reason);
        free(f);
    }
    g_caller_package = NULL;
    g_caller_package_len = 0;
    /* a call id that is not 32 lowercase hexadecimal digits: refused (A.9 r. 18) */
    static const char* const bad_ids[3] = {"", "0123456789ABCDEF0123456789abcdef", "node-b#79"};
    for (int i = 0; i < 3; i++) {
        g_call_id = bad_ids[i];
        send_message(&p, "cnx://node-a/counter", "node-b", "sum", g_sig_sum, 1, 2, 79);
        f = read_control(&p, &len);
        CHECK(f != NULL && f[4] == KQVM_FRAME_REFUSAL && kqvm_frame_read_refusal(f + 5, len - 5, &frame, &reason, &text, NULL) ==
              KQVM_FRAME_OK && reason == KQVM_REFUSED_UNREADABLE, "a call id '%s': refused, reason %u", bad_ids[i], reason);
        free(f);
    }
    g_call_id = NULL;
    send_message(&p, "cnx://node-a/counter", "node-b", "nothing", g_sig_sum, 1, 3, 80);
    f = read_control(&p, &len);
    CHECK(f != NULL && f[4] == KQVM_FRAME_REFUSAL && kqvm_frame_read_refusal(f + 5, len - 5, &frame, &reason, &text, NULL) ==
          KQVM_FRAME_OK && reason == KQVM_REFUSED_UNKNOWN_METHOD, "an unknown method: refused, reason %u", reason);
    free(f);
    send_message(&p, "cnx://node-a/counter", "node-b", "sum", g_sig_get, 1, 3, 80);   /* sum under get's signature */
    f = read_control(&p, &len);
    CHECK(f != NULL && f[4] == KQVM_FRAME_REFUSAL && kqvm_frame_read_refusal(f + 5, len - 5, &frame, &reason, &text, NULL) ==
          KQVM_FRAME_OK && reason == KQVM_REFUSED_UNKNOWN_METHOD, "a method of another signature: refused, reason %u", reason);
    free(f);
    /* a call context that cannot be read, each under its own sequence: a value past 256 bytes, which
     * the frame's reader refuses first (frame.c: the message cannot be read), and an empty key, which
     * the frame carries and the node refuses before it keeps the values. Neither is posted: the
     * Counter handles one message only, the next call's, which answers first. */
    static char long_value[KQVM_CALL_CONTEXT_BYTES + 2];
    memset(long_value, 'v', KQVM_CALL_CONTEXT_BYTES + 1);
    static const char* const bad_keys[2] = {"tenant", ""};
    const char* const bad_values[2] = {long_value, "acme"};
    static const char* const bad_texts[2] = {"the message cannot be read", "a value of the call context cannot be read"};
    kqvm_actor_t* held = kqvm_actor_lookup(reg, counter);
    uint64_t handled = held != NULL ? handled_by(held) : 0;
    for (int i = 0; i < 2; i++) {
        g_ctx_key = bad_keys[i];
        g_ctx_value = bad_values[i];
        send_message(&p, "cnx://node-a/counter", "node-b", "get", g_sig_get, -1, 4 + (uint64_t)i, 84 + (uint64_t)i);
        f = read_control(&p, &len);
        CHECK(f != NULL && f[4] == KQVM_FRAME_REFUSAL && kqvm_frame_read_refusal(f + 5, len - 5, &frame, &reason, &text, NULL) ==
              KQVM_FRAME_OK && reason == KQVM_REFUSED_UNREADABLE && str_is(text, bad_texts[i]),
              "a context %s: refused, reason %u, '%.*s'", i == 0 ? "with a value of 257 bytes (by the frame's reader)"
                                                                : "with an empty key (by the node)",
              reason, f != NULL ? (int)text.len : 0, f != NULL ? text.bytes : "");
        free(f);
    }
    g_ctx_key = NULL;
    g_ctx_value = NULL;
    send_message(&p, "cnx://node-a/counter", "node-b", "get", g_sig_get, -1, 6, 86);
    f = read_frame(p.data[1], &len);
    CHECK(f != NULL && f[4] == KQVM_FRAME_REPLY && kqvm_frame_read_reply(f + 5, len - 5, &reply) == KQVM_FRAME_OK &&
          reply.correlation == 86, "the next reply is the next call's (%llu)", (unsigned long long)reply.correlation);
    free(f);
    for (int i = 0; i < 200 && held != NULL && handled_by(held) == handled; i++) {
        pal_sleep_ms(10);   /* its handling counted as it ends, after its reply went */
    }
    CHECK(held != NULL && handled_by(held) == handled + 1,
          "one message handled: the two refused were never posted (%llu)",
          (unsigned long long)(held != NULL ? handled_by(held) - handled : 0));
    uint64_t late = kqvm_remote_late_dropped();
    send_message(&p, "cnx://node-a/counter", "node-b", "sum", g_sig_sum, 1, 1, 81);   /* sequence 1 again */
    f = read_control(&p, &len);
    CHECK(f != NULL && f[4] == KQVM_FRAME_REFUSAL, "a late message refused");
    free(f);
    CHECK(kqvm_remote_late_dropped() == late + 1, "and counted");
    send_message(&p, "cnx://node-a/counter", "node-b", "fut", g_sig_fut, -1, 7, 83);   /* its reply has no writing */
    f = read_frame(p.data[1], &len);
    CHECK(f != NULL && f[4] == KQVM_FRAME_REPLY && kqvm_frame_read_reply(f + 5, len - 5, &reply) == KQVM_FRAME_OK &&
          reply.correlation == 83 && reply.outcome == 1 && str_is(reply.class_name, "root_RemoteFailureException"),
          "a reply that holds a future: RemoteFailureException");
    free(f);
    send_message(&p, "cnx://node-a/counter", "node-b", "get", g_sig_get, -1, 8, 82);
    f = read_frame(p.data[1], &len);
    CHECK(f != NULL && f[4] == KQVM_FRAME_REPLY && kqvm_frame_read_reply(f + 5, len - 5, &reply) == KQVM_FRAME_OK &&
          reply.correlation == 82 && int_read(reply.value, reply.value_len, 1) == 5, "the next one in order runs");
    free(f);

    printf("coming in: a call id and a delay; a CANCEL before its MESSAGE; a delay ended\n");
    g_call_id = CALL_ID_90;
    g_delay_ms = 5000;
    send_message(&p, "cnx://node-a/counter", "node-b", "sum", g_sig_sum, 2, 9, 90);
    f = read_frame(p.data[1], &len);
    CHECK(f != NULL && f[4] == KQVM_FRAME_REPLY && kqvm_frame_read_reply(f + 5, len - 5, &reply) == KQVM_FRAME_OK &&
          reply.correlation == 90 && int_read(reply.value, reply.value_len, 1) == 7, "with a call id and a delay: run");
    free(f);
    kqvm_frame_buf_t cb;
    kqvm_frame_buf_init(&cb);
    kqvm_frame_write_cancel(&cb, CALL_ID_91, 32);
    write_all(p.control[1], cb.data, cb.len);
    kqvm_frame_buf_free(&cb);
    pal_sleep_ms(100);   /* the CANCEL taken before the MESSAGE comes, by the other lane */
    g_call_id = CALL_ID_91;
    send_message(&p, "cnx://node-a/counter", "node-b", "get", g_sig_get, -1, 10, 91);
    g_call_id = NULL;
    g_delay_ms = 0;
    kqvm_actor_t* actor = kqvm_actor_lookup(reg, counter);
    uint64_t expired = kqvm_remote_expired_dropped();
    CHECK(actor != NULL && kqvm_actor_mailbox_post_remote(kqvm_actor_dispatch_scheduler(reg, actor), actor, k[2].v.u,
                                                         NULL, 0, KQVM_ACTOR_MSG_WAIT, link, 93, 1, NULL, NULL, NULL,
                                                         NULL, (const uint8_t*)CALL_ID_ANY, NULL,
                                                         KQVM_ACTOR_NO_SENDER, NULL) == 1,
          "a call whose delay ended before it runs");
    for (int i = 0; i < 200 && kqvm_remote_expired_dropped() == expired; i++) pal_sleep_ms(10);
    CHECK(kqvm_remote_expired_dropped() == expired + 1, "not run, counted");
    send_message(&p, "cnx://node-a/counter", "node-b", "get", g_sig_get, -1, 11, 92);
    f = read_frame(p.data[1], &len);
    CHECK(f != NULL && f[4] == KQVM_FRAME_REPLY && kqvm_frame_read_reply(f + 5, len - 5, &reply) == KQVM_FRAME_OK &&
          reply.correlation == 92, "the next reply is the next call's: the cancelled one and the late one never ran (%llu)",
          (unsigned long long)reply.correlation);
    free(f);
    close_peer(&p);
    return counter;
}

/* A reference written as the link writes it, then read as if come by `link`: what it became. */
static uint64_t ref_crossed(uint64_t id, uint64_t link, char* why, size_t cap) {
    kqvm_val_t val = kqvm_val_address(COUNTER, id);
    uint8_t* out = NULL;
    size_t len = 0;
    if (!kqvm_frame_values_write(&cpu, &val, 1, &out, &len, why, cap)) return 0;
    kqvm_val_t got;
    cpu.gc_suspended++;
    int ok = kqvm_frame_values_read(&cpu, link, out, len, 1, NULL, &got, why, cap);
    cpu.gc_suspended--;
    pal_free(out);
    return ok ? got.as.u64 : 0;
}

static void test_references(kqvm_actor_registry_t* reg, uint64_t counter) {
    printf("a reference that crosses: by its identity and its epoch\n");
    char why[160] = "";
    CHECK(ref_crossed(counter, 7, why, sizeof why) == counter, "an actor bound here comes back as itself: %s", why);
    uint64_t known = kqvm_actor_proxy_open(reg, "cnx://node-c/other", 2, "Counter");
    CHECK(ref_crossed(known, 7, why, sizeof why) == known, "a proxy already open comes back as itself: %s", why);
    uint64_t link = 0, epoch = 0;
    char url[64], contract[64];
    CHECK(kqvm_actor_proxy_route(reg, known, &link, url, contract, sizeof url, &epoch) && link == 7 && epoch == 2,
          "it goes by the link the reference came by, when it had none: %llu", (unsigned long long)link);
    CHECK(kqvm_actor_proxy_set_link(reg, known, 9) && ref_crossed(known, 7, why, sizeof why) == known &&
          kqvm_actor_proxy_route(reg, known, &link, url, contract, sizeof url, &epoch) && link == 7,
          "a proxy whose link is not open goes by the link the reference came by: %llu", (unsigned long long)link);
    pairs_t kept;
    uint64_t open = open_link(&kept);
    CHECK(kqvm_actor_proxy_set_link(reg, known, open) && ref_crossed(known, 7, why, sizeof why) == known &&
          kqvm_actor_proxy_route(reg, known, &link, url, contract, sizeof url, &epoch) && link == open,
          "a proxy whose link is open keeps it: %llu", (unsigned long long)link);
    kqvm_link_close(open);
    close_peer(&kept);
    uint64_t gone = kqvm_actor_proxy_open(reg, "cnx://node-c/gone", 5, "Counter");
    kqvm_actor_proxy_close(reg, gone);
    uint64_t made = ref_crossed(gone, 7, why, sizeof why);
    CHECK(made == 0, "a proxy forgotten has no identity any more: %s", why);
    run_t r;
    pal_thread_t* t = start_main(&r, 2);   /* c = spawn Counter(5), never bound */
    pal_thread_join(t);
    CHECK(r.status == KQVM_STATUS_HALTED && r.halt != 0, "a Counter spawned");
    why[0] = '\0';
    CHECK(ref_crossed((uint64_t)r.halt, 7, why, sizeof why) == 0 && strstr(why, "without an identity") != NULL,
          "an actor without identity does not leave: %s", why);
    kqvm_val_t arg = kqvm_val_address(COUNTER, (uint64_t)r.halt);
    uint64_t corr = 0;
    int posted = kqvm_remote_post(&cpu, known, 9, "cnx://node-c/other", 2, "Counter", KQVM_METHOD_SLOT_BIT | RANK_SUM,
                                 &arg, 1, KQVM_ACTOR_MSG_WAIT, &corr);
    CHECK(posted == KQVM_POST_UNCROSSABLE && cpu.post_refusal == KQVM_REFUSAL_NO_IDENTITY && corr == 0,
          "a call that passes it is refused before anything leaves: NoIdentityException (%d, %u)", posted,
          (unsigned)cpu.post_refusal);
    cpu.post_refusal = KQVM_REFUSAL_CROSSING;
    kqvm_val_t nil = kqvm_val_address(COUNTER, KQVM_ACTOR_NIL);
    uint8_t* out = NULL;
    size_t len = 0;
    kqvm_val_t got = kqvm_val_none();
    CHECK(kqvm_frame_values_write(&cpu, &nil, 1, &out, &len, why, sizeof why), "nil is written");
    cpu.gc_suspended++;
    CHECK(kqvm_frame_values_read(&cpu, 7, out, len, 1, NULL, &got, why, sizeof why) && got.as.u64 == KQVM_ACTOR_NIL, "and read as nil");
    cpu.gc_suspended--;
    pal_free(out);
}

int main(void) {
    pal_runtime_init();
    pal_net_init();
    setvbuf(stdout, NULL, _IONBF, 0);   /* each line out at once: a hang shows where it is */
    kqvm_mem_t mem;
    kqvm_rtti_table_t rtti;
    if (!kqvm_mem_init(&mem, 4u << 20, 1u << 20) || !kqvm_rtti_init(&rtti, 16)) {
        printf("FAIL: init\n");
        return 1;
    }
    kqvm_rtti_reserve_strings(&rtti, S_COUNT);
    for (unsigned i = 0; i < S_COUNT; i++) kqvm_rtti_set_string(&rtti, i, (const uint8_t*)strings[i], (uint32_t)strlen(strings[i]));
    kqvm_type_id_t n_field[1] = { KQVM_TYPE_INT64 };
    kqvm_type_id_t exc_fields[3] = { KQVM_TYPE_STRING, KQVM_TYPE_STRING, KQVM_TYPE_STRING };
    kqvm_method_desc_t cm[4];
    memset(cm, 0, sizeof cm);
    cm[0].name_idx = S_INIT; cm[1].name_idx = S_GET; cm[2].name_idx = S_SUM; cm[3].name_idx = S_FUT;
    for (int i = 0; i < 4; i++) cm[i].modifiers = KQVM_MODIFIER_VIRTUAL;
    /* the signatures of get and sum: their fingerprints are taken from them. As the compiler writes
     * a method entry, `self` is its first parameter, a `ptr` (the specification 14.2 rule 4) */
    kqvm_type_id_t self_only[1] = { KQVM_TYPE_ADDRESS };
    kqvm_type_id_t self_int[2] = { KQVM_TYPE_ADDRESS, KQVM_TYPE_INT64 };
    CHECK(kqvm_rtti_set_function(&rtti, FN_GET, S_GET) && kqvm_rtti_set_function_signature(&rtti, FN_GET, self_only, 1, KQVM_TYPE_INT64),
          "get's signature");
    CHECK(kqvm_rtti_set_function(&rtti, FN_SUM, S_SUM) && kqvm_rtti_set_function_signature(&rtti, FN_SUM, self_int, 2, KQVM_TYPE_INT64),
          "sum's signature");
    cm[1].signature_type_id = FN_GET;
    cm[2].signature_type_id = FN_SUM;
    /* fut() -> array<variant<int16, tuple<string, Names>>, 4>, Names an alias of array<string> */
    kqvm_type_id_t pair[2] = { KQVM_TYPE_STRING, NAMES };
    kqvm_variant_arm_t arms[2];
    memset(arms, 0, sizeof arms);
    arms[0].tag_value = 1; arms[0].type_id = KQVM_TYPE_INT16;
    arms[1].tag_value = 2; arms[1].type_id = TUP;
    kqvm_rtti_set_array(&rtti, ARR_STR, KQVM_TYPE_STRING, 0);
    kqvm_rtti_set_type_name(&rtti, ARR_STR, S_ARR_STR);
    kqvm_rtti_set_array(&rtti, ARR_FIX, VAR, 4);
    kqvm_rtti_set_type_name(&rtti, ARR_FIX, S_ARR_FIX);
    CHECK(kqvm_rtti_set_typedef(&rtti, NAMES, S_NAMES, ARR_STR) && kqvm_rtti_set_tuple(&rtti, TUP, S_TUP, pair, 2) &&
              kqvm_rtti_set_variant(&rtti, VAR, S_VAR, arms, 2) && kqvm_rtti_set_function(&rtti, FN_FUT, S_FUT) &&
              kqvm_rtti_set_function_signature(&rtti, FN_FUT, self_only, 1, ARR_FIX),
          "fut's signature");
    cm[3].signature_type_id = FN_FUT;
    CHECK(kqvm_rtti_set_class(&rtti, COUNTER, S_COUNTER, NULL, 0, n_field, 1, cm, 4), "Counter");
    kqvm_rtti_set_class_kind(&rtti, COUNTER, 1, 0);
    fields[0] = (kqvm_field_t){ COUNTER, 0, 8, KQVM_TYPE_INT64 };
    for (uint32_t e = 0; e < EXC_COUNT; e++) {
        kqvm_type_id_t et = (kqvm_type_id_t)(EXC_FIRST + e);
        CHECK(kqvm_rtti_set_class(&rtti, et, S_UNREACH + e, NULL, 0, exc_fields, 3, NULL, 0), "exception %u", e);
        for (uint32_t f = 0; f < 3; f++) {
            kqvm_rtti_set_field_meta(&rtti, et, f, S_MESSAGE + f, 0);
            fields[1 + 3 * e + f] = (kqvm_field_t){ et, S_MESSAGE + f, 8 + 8 * f, KQVM_TYPE_STRING };
        }
    }
    /* CapabilityException: what a copy that speaks to no one raises (kqvm_isolated) */
    CHECK(kqvm_rtti_set_class(&rtti, CAPABILITY, S_CAPABILITY, NULL, 0, exc_fields, 1, NULL, 0), "CapabilityException");
    kqvm_rtti_set_field_meta(&rtti, CAPABILITY, 0, S_MESSAGE, 0);
    fields[1 + 3 * EXC_COUNT] = (kqvm_field_t){ CAPABILITY, S_MESSAGE, 8, KQVM_TYPE_STRING };
    kqvm_rtti_freeze(&rtti);

    kqvm_cpu_init(&cpu, &mem, &rtti);
    kqvm_globals_t root_globals;
    memset(&root_globals, 0, sizeof root_globals);
    root_globals.buf = mem.buf;
    root_globals.total_size = mem.heap_base;
    root_globals.root_cpu = &cpu;
    kqvm_actor_registry_t reg;
    kqvm_actor_registry_init(&reg);
    kqvm_scheduler_t sched;
    CHECK(kqvm_scheduler_init(&sched, &reg) && kqvm_scheduler_start(&sched, 2), "scheduler with 2 workers");
    reg.scheduler = &sched;   /* as kqvm does: a wait for a reply from another node blocks, never drains */
    cpu.actor_registry = &reg;
    cpu.globals = &root_globals;
    mem.globals = &root_globals;

    kqvm_link_set_node("node-a");
    kqvm_remote_start(&cpu);
    pairs_t p;
    uint64_t link = open_link(&p);
    uint64_t proxy = kqvm_actor_proxy_open(&reg, "cnx://node-b/counter", 3, "Counter");
    CHECK(kqvm_actor_proxy_set_link(&reg, proxy, link), "the proxy's link");

    k[0].tag = KQVM_TYPE_UINT32; k[0].v.u = COUNTER;
    k[1].tag = KQVM_TYPE_ACTOR_REF; k[1].v.u = proxy;
    k[2].tag = KQVM_TYPE_UINT64; k[2].v.u = KQVM_METHOD_SLOT_BIT | RANK_GET;
    k[3].tag = KQVM_TYPE_UINT64; k[3].v.u = KQVM_METHOD_SLOT_BIT | RANK_SUM;
    k[4].tag = KQVM_TYPE_FUTURE; k[4].v.u = 1;
    memset(&prog, 0, sizeof prog);
    prog.rtti = &rtti; prog.fields = fields; prog.field_count = 1 + 3 * EXC_COUNT + 1;
    prog.fns = fns; prog.fn_count = 7;

    test_going_out(proxy, &p);
    close_peer(&p);
    test_lost_and_saturated(&reg, proxy);
    test_isolated(&reg, proxy);
    test_references(&reg, test_coming_in(&reg));

    kqvm_link_shutdown();
    kqvm_scheduler_shutdown(&sched);
    kqvm_scheduler_destroy(&sched);
    kqvm_actor_registry_destroy(&reg);
    if (root_globals.mutex != NULL) pal_mutex_destroy(root_globals.mutex);
    kqvm_rtti_destroy(&rtti);
    kqvm_mem_destroy(&mem);
    if (failures == 0) {
        printf("test_vm_remote: all passed\n");
        return 0;
    }
    printf("test_vm_remote: %d failure(s)\n", failures);
    return 1;
}
