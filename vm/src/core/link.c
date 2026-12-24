/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* The links to other nodes (link.h): the handshake on two lanes, a reader per lane, the writers'
 * locks, the data lane's queue and its writer, CLOSE and the loss.
 *
 * THE DATA LANE. Its frames are numbered and queued by kqvm_link_post, and written by the link's
 * writer thread, one unit per frame in turn -- a frame whole, or one CHUNK of a large one -- so
 * that a large frame shares the lane with the frames queued after it. Its reader puts CHUNKs
 * together and gives the frames out in the order of their numbers, then acknowledges them on the
 * control lane; the control lane's reader takes the peer's ACK off the queue. The queue only
 * loses a prefix to an ACK: a frame acknowledged was given out by the peer, and every frame before
 * it too, so all of them were written.
 *
 * THE LOCKS OF A LANE. A plain socket is read by its reader while writers write it: a socket
 * reads and writes from two threads at once, so writers only share `write`, which keeps a frame
 * whole. A TLS session is not safe from two threads at once: every call into it holds `tls` as
 * well, and its socket is non-blocking, so that no thread ever waits for the network holding it
 * (a reader waits for the socket to be readable outside it, a writer to be writable). Without
 * that, two nodes writing to each other at once with full buffers would each hold the lock their
 * own reader needs to drain the other.
 *
 * LIVENESS. A peer that stops without closing its sockets -- a machine down, a process frozen --
 * leaves its link open for ever unless something is heard: the control lane's reader writes a
 * HEARTBEAT when nothing was written there for a while, and loses the link when the peer wrote
 * nothing there for longer (kqvm_link_set_heartbeat). The data lane is not watched: a frame stuck
 * behind a slow reader is not a silence.
 *
 * THE END OF A LINK. Lost once (`lose`): the reason kept, both sockets shut -- which wakes both
 * readers --, the writer woken, and the watcher told. The last of the three threads out closes the
 * sockets and frees the sessions and the queues, holding both lanes' locks, so that no writer is
 * in the middle of one. */
#include "kqvm/link.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define KQVM_LINK_WAIT_SLICE_MS 200
/* T456 TRACE (temporary) */
#define LTR(...) do { char ltr_[256]; int ltr_n = snprintf(ltr_, sizeof ltr_, "[link %llu ms] ", (unsigned long long)(pal_time_monotonic_ns() / 1000000u)); snprintf(ltr_ + ltr_n, sizeof ltr_ - (size_t)ltr_n, __VA_ARGS__); fprintf(stderr, "%s\n", ltr_); fflush(stderr); } while (0)
#define KQVM_LINK_READ_CHUNK 16384u
#define KQVM_LINK_CLOSE_WAIT_MS 2000u   /* how long `close` waits for the peer to close too */

typedef struct kqvm_link_lane {
    kqvm_link_conn_t conn;
    pal_mutex_t* write;          /* one frame at a time */
    pal_mutex_t* tls;            /* every call into the TLS session (NULL without one) */
    uint8_t* buf;                /* what was read and not yet given as a frame */
    size_t len, cap;
} kqvm_link_lane_t;

/* A frame of the data lane going out: queued until its ACK. */
typedef struct kqvm_link_out {
    uint64_t number;
    uint8_t* bytes;              /* the whole frame, its head included */
    size_t len;
    size_t sent;                 /* of its content (after the head), written */
    uint32_t rank;               /* its next CHUNK's */
    int written;                 /* all of it written (or being written) */
    int busy;                    /* the writer is writing it: kept until it is done */
    struct kqvm_link_out* next;
} kqvm_link_out_t;

/* A frame of the data lane coming in, past the last one given out: whole, or in CHUNKs. */
typedef struct kqvm_link_in {
    uint64_t number;
    uint8_t kind;
    uint8_t* bytes;              /* its content (after its head) */
    size_t len, cap;
    size_t seen;                 /* what its CHUNKs held, kept or not */
    uint32_t rank;               /* the next CHUNK's */
    int whole;                   /* its last CHUNK came */
    int too_large;               /* past KQVM_LINK_MESSAGE_MAX: not kept, refused when its turn comes */
    struct kqvm_link_in* next;
} kqvm_link_in_t;

typedef struct kqvm_link {
    uint64_t handle;
    char peer[KQVM_LINK_NODE_MAX + 1];
    /* the user of the system the peer runs as, proven on both lanes of a local link; empty under
     * TLS, where the certificate proves the node and no user */
    char peer_user[KQVM_LINK_USER_MAX + 1];
    uint8_t id[KQVM_LINK_ID_SIZE];
    uint32_t peer_max_frame;
    kqvm_link_lane_t lanes[2];    /* [0] control, [1] data */
    pal_mutex_t* mutex;          /* the state, the reason, the watcher */
    int open;
    int status;                  /* KQVM_LINK_OK while open */
    char reason[KQVM_LINK_REASON_MAX];
    kqvm_link_lost_fn on_lost;
    void* on_lost_arg;
    int told;                    /* the watcher was told */
    int closing;                 /* `close` here: CLOSE written, the peer's end of the stream waited for */
    int threads;                 /* the readers and the writer still running */
    int released;                /* the connections closed */
    uint64_t control_written_ns; /* when a frame was last written on the control lane, under `mutex` */
    /* going out, under `mutex` */
    pal_cond_t* out_cond;        /* a frame queued or acknowledged, the link lost */
    kqvm_link_out_t* out_head;    /* in the order of their numbers */
    kqvm_link_out_t* out_tail;
    size_t out_bytes, out_frames;
    size_t out_limit;
    uint64_t out_next;           /* the number of the next frame */
    uint64_t out_acked;          /* the greatest number the peer acknowledged */
    /* coming in: the data lane's reader's alone */
    kqvm_link_in_t* in_list;      /* by number */
    size_t in_bytes;
    uint64_t in_done;            /* the greatest number given out in order */
    uint64_t in_acked;           /* the greatest acknowledged */
} kqvm_link_t;

static const kqvm_link_tls_ops_t* g_tls_ops = NULL;
static char g_node[KQVM_LINK_NODE_MAX + 1];

static pal_mutex_t* g_links_mutex = NULL;   /* the table, the frame handler, the readers' count */
static pal_cond_t* g_links_cond = NULL;      /* a reader ended */
static kqvm_link_t** g_links = NULL;
static size_t g_link_count = 0, g_link_cap = 0;
static int g_links_down = 0;                 /* kqvm_link_shutdown began: no link opens any more */
static kqvm_link_frame_fn g_on_frame = NULL;
static void* g_on_frame_arg = NULL;
static size_t g_queue_limit = KQVM_LINK_QUEUE_DEFAULT;
static uint32_t g_heartbeat_ms = 0;          /* kqvm_link_set_heartbeat: 0, no HEARTBEAT */
static uint32_t g_silent_ms = 0;             /* 0: a silent peer is waited for */
static kqvm_link_lost_fn g_on_lost = NULL;   /* told of every loss, after the watcher */
static void* g_on_lost_arg = NULL;
static pal_mutex_t* g_counts_mutex = NULL;   /* g_counts alone: taken last, under any other lock */
static kqvm_link_counts_t g_counts;          /* kqvm_link_counts */

void kqvm_link_set_queue_limit(size_t bytes) {
    g_queue_limit = bytes;
}

void kqvm_link_set_heartbeat(uint32_t heartbeat_ms, uint32_t silent_ms) {
    g_heartbeat_ms = heartbeat_ms;
    g_silent_ms = silent_ms;
}

void kqvm_link_set_tls_ops(const kqvm_link_tls_ops_t* ops) {
    g_tls_ops = ops;
}

/* A participant's state: 0 none, 1 being made (its identity written), 2 made. Claimed by a
 * compare-and-swap, so that two actors asking at once make one participant; published once the
 * identity is written, so that whoever sees it made reads the whole identity. */
#if defined(_MSC_VER)
#include <intrin.h>
static volatile long g_participant = 0;
#define KQVM_LINK_CLAIM(p) (_InterlockedCompareExchange((p), 1, 0) == 0)
#define KQVM_LINK_PUBLISH(p) ((void)_InterlockedExchange((p), 2))
#define KQVM_LINK_RELEASE(p) ((void)_InterlockedExchange((p), 0))
#define KQVM_LINK_STATE(p) _InterlockedCompareExchange((p), 0, 0)
#else
static long g_participant = 0;
static int kqvm_link_claim(long* p) {
    long expected = 0;
    return __atomic_compare_exchange_n(p, &expected, 1, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
}
#define KQVM_LINK_CLAIM(p) kqvm_link_claim(p)
#define KQVM_LINK_PUBLISH(p) __atomic_store_n((p), 2, __ATOMIC_RELEASE)
#define KQVM_LINK_RELEASE(p) __atomic_store_n((p), 0, __ATOMIC_RELEASE)
#define KQVM_LINK_STATE(p) __atomic_load_n((p), __ATOMIC_ACQUIRE)
#endif

/* The identity a participant gave itself: written once, before its state is published; read only by
 * whoever saw it published. `g_node` is `--node`'s, written before any other thread runs. */
static char g_given[KQVM_LINK_NODE_MAX + 1];

void kqvm_link_set_node(const char* node) {
    if (node == NULL) {
        g_node[0] = '\0';
        return;
    }
    size_t n = strlen(node);
    if (n > KQVM_LINK_NODE_MAX) n = KQVM_LINK_NODE_MAX;
    memcpy(g_node, node, n);
    g_node[n] = '\0';
}

const char* kqvm_link_node(void) {
    return KQVM_LINK_STATE(&g_participant) == 2 ? g_given : g_node;
}

int kqvm_link_participate(const char* name) {
    size_t n = name != NULL ? strlen(name) : 0;
    if (n == 0 || n > KQVM_LINK_NODE_MAX || strchr(name, 0x1F) != NULL) return KQVM_LINK_PARTICIPATE_INVALID;
    if (!KQVM_LINK_CLAIM(&g_participant)) return KQVM_LINK_PARTICIPATE_AGAIN;
    /* claimed: no other call writes the identity now; `--node` wrote its own before any thread ran */
    if (g_node[0] != '\0' && strcmp(g_node, name) != 0) {
        KQVM_LINK_RELEASE(&g_participant);
        return KQVM_LINK_PARTICIPATE_OTHER_NAME;
    }
    /* written apart, then published: a reader of kqvm_link_node sees `--node`'s identity, or this one
     * whole, never one half written */
    memcpy(g_given, name, n);
    g_given[n] = '\0';
    KQVM_LINK_PUBLISH(&g_participant);
    return KQVM_LINK_PARTICIPATE_OK;
}

int kqvm_link_is_participant(void) {
    return KQVM_LINK_STATE(&g_participant) == 2;
}

/* What this program writes as the package and the namespace of the messages it sends: given once,
 * claimed and published as a participant is. */
#if defined(_MSC_VER)
static volatile long g_identity = 0;
#else
static long g_identity = 0;
#endif
static char g_package[KQVM_LINK_NAME_MAX + 1];
static char g_namespace[KQVM_LINK_NAME_MAX + 1];

/* Whether `s` may be a part of a caller: KQVM_LINK_NAME_MAX bytes at most, without a unit separator
 * (U+001F), which parts a caller's text (lang.actor.call_origin). */
static int caller_part_ok(const char* s) {
    return s != NULL && strlen(s) <= KQVM_LINK_NAME_MAX && strchr(s, 0x1F) == NULL;
}

int kqvm_link_set_identity(const char* package, const char* namespace_) {
    if (!caller_part_ok(package) || !caller_part_ok(namespace_)) return KQVM_LINK_PARTICIPATE_INVALID;
    if (!KQVM_LINK_CLAIM(&g_identity)) return KQVM_LINK_PARTICIPATE_AGAIN;
    snprintf(g_package, sizeof g_package, "%s", package);
    snprintf(g_namespace, sizeof g_namespace, "%s", namespace_);
    KQVM_LINK_PUBLISH(&g_identity);
    return KQVM_LINK_PARTICIPATE_OK;
}

const char* kqvm_link_package(void) {
    return KQVM_LINK_STATE(&g_identity) == 2 ? g_package : "";
}

const char* kqvm_link_namespace(void) {
    return KQVM_LINK_STATE(&g_identity) == 2 ? g_namespace : "";
}

static void links_init(void) {
    /* the first link is opened by one native call at a time: the VM's thread that adopts */
    if (g_links_mutex == NULL) {
        g_links_mutex = pal_mutex_create();
        g_links_cond = pal_cond_create();
        g_counts_mutex = pal_mutex_create();
    }
}

/* One more in the counter `n` of g_counts. */
static void count_one(uint64_t* n) {
    pal_mutex_lock(g_counts_mutex);
    (*n)++;
    pal_mutex_unlock(g_counts_mutex);
}

void kqvm_link_counts(kqvm_link_counts_t* out) {
    memset(out, 0, sizeof *out);
    if (g_counts_mutex == NULL) return;   /* no link was ever opened */
    pal_mutex_lock(g_counts_mutex);
    *out = g_counts;
    pal_mutex_unlock(g_counts_mutex);
}

static kqvm_link_t* link_at(uint64_t handle) {
    if (g_links_mutex == NULL) return NULL;
    pal_mutex_lock(g_links_mutex);
    kqvm_link_t* l = (handle >= 1 && handle <= g_link_count) ? g_links[handle - 1] : NULL;
    pal_mutex_unlock(g_links_mutex);
    return l;
}

/* ---- One lane's bytes ---------------------------------------------------------------------- */

static long lane_read_once(kqvm_link_lane_t* ln, void* buf, size_t cap) {
    if (ln->conn.tls != NULL) {
        pal_mutex_lock(ln->tls);
        long n = g_tls_ops->read(ln->conn.tls, buf, cap);
        pal_mutex_unlock(ln->tls);
        return n;
    }
    return pal_socket_recv(ln->conn.fd, buf, cap);
}

/* Some bytes of the lane, waiting `deadline_ns` at most (0: no limit, until `*stop`). A count, 0
 * at the end of the stream, -1 on a failure, -2 when the time is up. */
static long lane_read(kqvm_link_lane_t* ln, void* buf, size_t cap, uint64_t deadline_ns, const int* stop) {
    int idle = 0;
    for (;;) {
        if (stop != NULL && *stop) return 0;
        int ready = 1;
        if (ln->conn.tls == NULL || g_tls_ops->pending(ln->conn.tls) == 0) {
            int64_t slice = KQVM_LINK_WAIT_SLICE_MS;
            if (deadline_ns != 0) {
                uint64_t now = pal_time_monotonic_ns();
                if (now >= deadline_ns) return -2;
                uint64_t left_ms = (deadline_ns - now) / 1000000u + 1;
                if ((int64_t)left_ms < slice) slice = (int64_t)left_ms;
            }
            ready = pal_socket_wait(ln->conn.fd, 0, slice);
            if (ready < 0) LTR("fd %llu wait failed", (unsigned long long)ln->conn.fd);
            if (ready < 0) return -1;
        }
        if (ready == 0) {
            if (++idle % 25 == 0) LTR("fd %llu idle %d slices", (unsigned long long)ln->conn.fd, idle);
            continue;
        }
        long n = lane_read_once(ln, buf, cap);
        LTR("fd %llu read %ld", (unsigned long long)ln->conn.fd, n);
        if (n != -2) return n;   /* -2: a TLS record not whole yet */
    }
}

/* All of `bytes` written; 0 on a failure. The caller holds the lane's `write`. */
static int lane_write_all(kqvm_link_lane_t* ln, const uint8_t* bytes, size_t len) {
    size_t done = 0;
    while (done < len) {
        long n;
        if (ln->conn.tls != NULL) {
            pal_mutex_lock(ln->tls);
            n = g_tls_ops->write(ln->conn.tls, bytes + done, len - done);
            pal_mutex_unlock(ln->tls);
            if (n == -2) {
                if (pal_socket_wait(ln->conn.fd, 1, -1) < 0) return 0;
                continue;
            }
        } else {
            n = pal_socket_send(ln->conn.fd, bytes + done, len - done);
        }
        if (n <= 0) return 0;
        done += (size_t)n;
    }
    return 1;
}

static int lane_keep(kqvm_link_lane_t* ln, const uint8_t* bytes, size_t n) {
    if (ln->len + n > ln->cap) {
        size_t cap = ln->cap == 0 ? KQVM_LINK_READ_CHUNK * 2 : ln->cap;
        while (cap < ln->len + n) cap *= 2;
        uint8_t* grown = (uint8_t*)realloc(ln->buf, cap);
        if (grown == NULL) return 0;
        ln->buf = grown;
        ln->cap = cap;
    }
    memcpy(ln->buf + ln->len, bytes, n);
    ln->len += n;
    return 1;
}

/* ---- The end of a link ----------------------------------------------------------------------- */

/* The sockets closed and the sessions freed, once; both lanes' locks held, so no writer is inside. */
static void link_release(kqvm_link_t* l) {
    pal_mutex_lock(l->lanes[0].write);
    pal_mutex_lock(l->lanes[1].write);
    pal_mutex_lock(l->mutex);
    int first = !l->released;
    l->released = 1;
    pal_mutex_unlock(l->mutex);
    if (first) {
        for (int i = 0; i < 2; i++) {
            kqvm_link_lane_t* ln = &l->lanes[i];
            if (ln->conn.tls != NULL && g_tls_ops != NULL) g_tls_ops->free(ln->conn.tls);
            ln->conn.tls = NULL;
            if (ln->conn.fd != PAL_SOCKET_INVALID) pal_socket_close(ln->conn.fd);
            ln->conn.fd = PAL_SOCKET_INVALID;
            free(ln->buf);
            ln->buf = NULL;
            ln->len = ln->cap = 0;
        }
        pal_mutex_lock(l->mutex);
        kqvm_link_out_t* out = l->out_head;
        l->out_head = l->out_tail = NULL;
        l->out_bytes = l->out_frames = 0;
        pal_mutex_unlock(l->mutex);
        while (out != NULL) {
            kqvm_link_out_t* next = out->next;
            free(out->bytes);
            free(out);
            out = next;
        }
        kqvm_link_in_t* in = l->in_list;
        l->in_list = NULL;
        l->in_bytes = 0;
        while (in != NULL) {
            kqvm_link_in_t* next = in->next;
            free(in->bytes);
            free(in);
            in = next;
        }
    }
    pal_mutex_unlock(l->lanes[1].write);
    pal_mutex_unlock(l->lanes[0].write);
}

/* The link lost, once: why kept, both sockets shut (the readers wake), the writer woken, the
 * watcher told. */
static void link_lose(kqvm_link_t* l, int status, const char* reason) {
    pal_mutex_lock(l->mutex);
    if (!l->open) {
        pal_mutex_unlock(l->mutex);
        return;
    }
    l->open = 0;
    LTR("link %llu lost: %d %s", (unsigned long long)l->handle, status, reason);
    count_one(&g_counts.lost);   /* before anyone is told */
    pal_cond_broadcast(l->out_cond);
    l->status = status;
    snprintf(l->reason, sizeof l->reason, "%s", reason);
    kqvm_link_lost_fn fn = l->on_lost;
    void* arg = l->on_lost_arg;
    if (fn != NULL) l->told = 1;
    /* under the mutex: link_release marks the link released under it before it closes a socket */
    if (!l->released) {
        for (int i = 0; i < 2; i++) {
            if (l->lanes[i].conn.fd != PAL_SOCKET_INVALID) pal_socket_shutdown(l->lanes[i].conn.fd);
        }
    }
    pal_mutex_unlock(l->mutex);
    if (fn != NULL) fn(l->handle, status, arg);
    pal_mutex_lock(g_links_mutex);
    kqvm_link_lost_fn all = g_on_lost;
    void* all_arg = g_on_lost_arg;
    pal_mutex_unlock(g_links_mutex);
    if (all != NULL) all(l->handle, status, all_arg);
    pal_mutex_lock(g_links_mutex);   /* `close` waits for it */
    pal_cond_broadcast(g_links_cond);
    pal_mutex_unlock(g_links_mutex);
}

/* ---- The readers --------------------------------------------------------------------------- */

typedef struct {
    kqvm_link_t* link;
    int lane;                    /* KQVM_LANE_CONTROL or KQVM_LANE_DATA */
} kqvm_link_reader_t;

static const char* lane_name(int lane) {
    return lane == KQVM_LANE_CONTROL ? "control" : "data";
}

/* A frame given to the frame handler. */
static void give_out(kqvm_link_t* l, int lane, uint8_t kind, const uint8_t* body, size_t len) {
    if (lane == KQVM_LANE_DATA) count_one(&g_counts.received);   /* a MESSAGE or a REPLY, whole */
    pal_mutex_lock(g_links_mutex);
    kqvm_link_frame_fn fn = g_on_frame;
    void* arg = g_on_frame_arg;
    pal_mutex_unlock(g_links_mutex);
    if (fn != NULL) fn(l->handle, lane, kind, body, len, arg);
}

static uint64_t read_u64(const uint8_t* p) {
    uint64_t v = 0;
    for (int i = 7; i >= 0; i--) v = (v << 8) | p[i];
    return v;
}

/* ---- The data lane coming in --------------------------------------------------------------- */

/* The most a link holds of frames read before their turn: past it, the peer is not one. */
#define KQVM_LINK_HELD_MAX (4u * KQVM_LINK_QUEUE_DEFAULT)

static void refuse_too_large(kqvm_link_t* l, uint64_t number) {
    static const char text[] = "the message is larger than this node reads";
    kqvm_frame_buf_t b;
    kqvm_frame_buf_init(&b);
    kqvm_frame_write_refusal(&b, number, KQVM_REFUSED_TOO_LARGE, text, sizeof text - 1, 0);
    if (!b.failed) (void)kqvm_link_send(l->handle, b.data, b.len);
    kqvm_frame_buf_free(&b);
}

/* The frames held whose turn came, given out in the order of their numbers. */
static void in_flush(kqvm_link_t* l) {
    while (l->in_list != NULL && l->in_list->number == l->in_done + 1 && l->in_list->whole) {
        kqvm_link_in_t* e = l->in_list;
        l->in_list = e->next;
        l->in_bytes -= e->len;
        if (e->too_large) {
            refuse_too_large(l, e->number);
        } else {
            give_out(l, KQVM_LANE_DATA, e->kind, e->bytes, e->len);
        }
        l->in_done = e->number;
        free(e->bytes);
        free(e);
    }
}

/* The frame held under `number`, made (*made 1) when there is none. NULL when out of memory. */
static kqvm_link_in_t* in_entry(kqvm_link_t* l, uint64_t number, int* made) {
    kqvm_link_in_t** at = &l->in_list;
    while (*at != NULL && (*at)->number < number) at = &(*at)->next;
    *made = 0;
    if (*at != NULL && (*at)->number == number) return *at;
    kqvm_link_in_t* e = (kqvm_link_in_t*)calloc(1, sizeof *e);
    if (e == NULL) return NULL;
    e->number = number;
    e->kind = 0;
    e->bytes = NULL;
    e->len = e->cap = e->seen = 0;
    e->rank = 0;
    e->whole = 0;
    e->too_large = 0;
    e->next = *at;
    *at = e;
    *made = 1;
    return e;
}

static int in_keep(kqvm_link_t* l, kqvm_link_in_t* e, const uint8_t* bytes, size_t n) {
    if (e->len + n > e->cap) {
        size_t cap = e->cap == 0 ? n : e->cap;
        while (cap < e->len + n) cap *= 2;
        uint8_t* grown = (uint8_t*)realloc(e->bytes, cap);
        if (grown == NULL) return 0;
        e->bytes = grown;
        e->cap = cap;
    }
    memcpy(e->bytes + e->len, bytes, n);
    e->len += n;
    l->in_bytes += n;
    return 1;
}

/* A MESSAGE, a REPLY or a CHUNK read on the data lane: 1, or 0 with why (the link is lost). */
static int in_frame(kqvm_link_t* l, uint8_t kind, const uint8_t* body, size_t len, char* why, size_t cap) {
    int made = 0;
    if (kind == KQVM_FRAME_MESSAGE || kind == KQVM_FRAME_REPLY) {
        if (len < 8) {
            snprintf(why, cap, "a frame without its number on the data lane");
            return 0;
        }
        uint64_t number = read_u64(body);
        int large = len + 5 > KQVM_LINK_MESSAGE_MAX;
        if (number == l->in_done + 1) {
            /* its turn: given out from where it was read */
            if (large) {
                refuse_too_large(l, number);
            } else {
                give_out(l, KQVM_LANE_DATA, kind, body, len);
            }
            l->in_done = number;
            in_flush(l);
            return 1;
        }
        kqvm_link_in_t* e = number > l->in_done ? in_entry(l, number, &made) : NULL;
        if (number <= l->in_done || (e != NULL && !made)) {
            snprintf(why, cap, "the frame %llu came twice", (unsigned long long)number);
            return 0;
        }
        if (e == NULL || (!large && !in_keep(l, e, body, len))) {
            snprintf(why, cap, "out of memory on the data lane");
            return 0;
        }
        e->kind = kind;
        e->whole = 1;
        e->too_large = large;
    } else if (kind == KQVM_FRAME_CHUNK) {
        kqvm_frame_chunk_t c;
        if (kqvm_frame_read_chunk(body, len, &c) != KQVM_FRAME_OK) {
            snprintf(why, cap, "a chunk malformed");
            return 0;
        }
        kqvm_link_in_t* e = c.frame > l->in_done ? in_entry(l, c.frame, &made) : NULL;
        if (e == NULL) {
            snprintf(why, cap, c.frame <= l->in_done ? "the frame %llu came twice" : "out of memory on the data lane",
                     (unsigned long long)c.frame);
            return 0;
        }
        if (e->whole || c.rank != e->rank || (c.rank == 0) != (made != 0)) {
            snprintf(why, cap, "a chunk of the frame %llu out of its rank", (unsigned long long)c.frame);
            return 0;
        }
        if (c.rank == 0) e->kind = c.kind;
        e->rank++;
        e->seen += c.len;
        if (!e->too_large && e->seen + 5 > KQVM_LINK_MESSAGE_MAX) {
            /* past the bound: what follows is not kept (A.9 r. 27) */
            e->too_large = 1;
            l->in_bytes -= e->len;
            free(e->bytes);
            e->bytes = NULL;
            e->len = e->cap = 0;
        }
        if (!e->too_large && !in_keep(l, e, c.bytes, c.len)) {
            snprintf(why, cap, "out of memory on the data lane");
            return 0;
        }
        if (c.last) {
            e->whole = 1;
            if (!e->too_large && (e->len < 8 || read_u64(e->bytes) != c.frame)) {
                snprintf(why, cap, "the chunks of the frame %llu name another", (unsigned long long)c.frame);
                return 0;
            }
        }
    } else {
        return 1;
    }
    if (l->in_bytes > KQVM_LINK_HELD_MAX) {
        snprintf(why, cap, "the peer sent more than this node holds before its turn");
        return 0;
    }
    in_flush(l);
    return 1;
}

/* The peer's ACK of `number`: the frames up to it off the queue. 0 for an ACK of a frame never
 * written. */
static void out_drop_acked(kqvm_link_t* l);

static int out_ack(kqvm_link_t* l, uint64_t number) {
    pal_mutex_lock(l->mutex);
    int ok = number < l->out_next;
    for (kqvm_link_out_t* e = l->out_head; ok && e != NULL && e->number <= number; e = e->next) {
        if (!e->written) ok = 0;
    }
    if (ok && number > l->out_acked) {
        l->out_acked = number;
        out_drop_acked(l);
    }
    pal_mutex_unlock(l->mutex);
    return ok;
}

/* The frames whole in the lane's buffer given out; 0 when the link is to be lost (`why`). */
static int lane_deliver(kqvm_link_t* l, int lane, char* why, size_t cap) {
    kqvm_link_lane_t* ln = &l->lanes[lane - 1];
    size_t at = 0;
    int ok = 1;
    for (;;) {
        uint8_t kind = 0;
        uint32_t frame_len = 0;
        kqvm_frame_status_t st = kqvm_frame_head(ln->buf + at, ln->len - at, KQVM_LINK_MAX_FRAME, &kind, &frame_len);
        if (st == KQVM_FRAME_INCOMPLETE) break;
        if (st == KQVM_FRAME_TOO_LONG || st == KQVM_FRAME_MALFORMED) {
            snprintf(why, cap, "a frame %s on the %s lane", st == KQVM_FRAME_TOO_LONG ? "too long" : "malformed",
                     lane_name(lane));
            return 0;
        }
        if (st == KQVM_FRAME_OK) {
            const uint8_t* body = ln->buf + at + 5;
            size_t body_len = frame_len - 5;
            if (kqvm_frame_lane(kind) != lane) {
                snprintf(why, cap, "a frame of kind %u on the %s lane", (unsigned)kind, lane_name(lane));
                return 0;
            }
            if (kind == KQVM_FRAME_CLOSE) {
                snprintf(why, cap, "closed by the peer");
                ok = -1;
                break;
            }
            if (lane == KQVM_LANE_DATA) {
                if (!in_frame(l, kind, body, body_len, why, cap)) return 0;
            } else if (kind == KQVM_FRAME_HEARTBEAT) {
                /* nothing to give: that it came is what the reader notes */
            } else if (kind == KQVM_FRAME_ACK) {
                uint64_t number = 0;
                if (kqvm_frame_read_ack(body, body_len, &number) != KQVM_FRAME_OK || !out_ack(l, number)) {
                    snprintf(why, cap, "an ACK of a frame never written");
                    return 0;
                }
            } else {
                give_out(l, lane, kind, body, body_len);
            }
        }
        at += frame_len;   /* a kind this version does not know: skipped by its length */
    }
    if (at > 0) {
        memmove(ln->buf, ln->buf + at, ln->len - at);
        ln->len -= at;
    }
    if (lane == KQVM_LANE_DATA && l->in_done > l->in_acked) {
        /* what was given out, acknowledged at once (A.9 r. 28) */
        kqvm_frame_buf_t b;
        kqvm_frame_buf_init(&b);
        kqvm_frame_write_ack(&b, l->in_done);
        if (!b.failed && kqvm_link_send(l->handle, b.data, b.len)) l->in_acked = l->in_done;
        kqvm_frame_buf_free(&b);
    }
    return ok;
}

/* ---- The data lane going out --------------------------------------------------------------- */

/* Under `mutex`: the frames acknowledged off the head of the queue, but the one the writer is
 * writing (it is let go when the writer is done with it). */
static void out_drop_acked(kqvm_link_t* l) {
    while (l->out_head != NULL && l->out_head->number <= l->out_acked && !l->out_head->busy) {
        kqvm_link_out_t* e = l->out_head;
        l->out_head = e->next;
        if (l->out_head == NULL) l->out_tail = NULL;
        l->out_bytes -= e->len;
        l->out_frames--;
        free(e->bytes);
        free(e);
    }
    pal_cond_broadcast(l->out_cond);
}

/* One unit of a frame: the frame whole (`chunk` 0), or the CHUNK `rank` of `n` bytes of its
 * content at `from`. Written outside `mutex`; 0 when the lane failed. */
static int out_write_unit(kqvm_link_t* l, const kqvm_link_out_t* e, int chunk, size_t from, size_t n, uint32_t rank,
                          int last) {
    kqvm_link_lane_t* ln = &l->lanes[1];
    kqvm_frame_buf_t b;
    kqvm_frame_buf_init(&b);
    const uint8_t* bytes = e->bytes;
    size_t len = e->len;
    if (chunk) {
        kqvm_frame_write_chunk(&b, e->number, rank, last, e->bytes[4], e->bytes + 5 + from, n);
        if (b.failed) {
            kqvm_frame_buf_free(&b);
            return 0;
        }
        bytes = b.data;
        len = b.len;
    }
    pal_mutex_lock(ln->write);
    pal_mutex_lock(l->mutex);
    int open = l->open && !l->released;
    pal_mutex_unlock(l->mutex);
    int ok = open && lane_write_all(ln, bytes, len);
    pal_mutex_unlock(ln->write);
    kqvm_frame_buf_free(&b);
    return ok;
}

static void link_thread_end(kqvm_link_t* l) {
    pal_mutex_lock(g_links_mutex);
    int last = --l->threads == 0;
    pal_mutex_unlock(g_links_mutex);
    if (last) link_release(l);
    pal_mutex_lock(g_links_mutex);
    pal_cond_broadcast(g_links_cond);
    pal_mutex_unlock(g_links_mutex);
}

/* The writer: one unit of each frame not all written, in turn, until the link is lost. Only it
 * moves `sent`, and it moves it before it writes, so that an ACK, which may come as soon as the
 * last byte is out, finds the frame written; the frame it writes is `busy`, kept until it is done. */
static void link_writer(void* raw) {
    kqvm_link_t* l = (kqvm_link_t*)raw;
    pal_mutex_lock(l->mutex);
    for (;;) {
        kqvm_link_out_t* e = l->out_head;
        while (e != NULL && e->written) e = e->next;
        if (!l->open) break;
        if (e == NULL) {
            pal_cond_wait(l->out_cond, l->mutex);
            continue;
        }
        /* a pass over the frames still to write, a unit each */
        while (e != NULL && l->open) {
            if (e->written) {
                e = e->next;
                continue;
            }
            size_t content = e->len - 5;
            int chunk = content > KQVM_FRAME_CHUNK_SIZE || e->len > l->peer_max_frame;
            size_t from = e->sent;
            size_t n = chunk ? (content - from < KQVM_FRAME_CHUNK_SIZE ? content - from : KQVM_FRAME_CHUNK_SIZE) : content;
            uint32_t rank = e->rank;
            e->sent += n;
            e->rank++;
            e->written = e->sent == content;
            int last = e->written;
            e->busy = 1;
            pal_mutex_unlock(l->mutex);
            int ok = out_write_unit(l, e, chunk, from, n, rank, last);
            pal_mutex_lock(l->mutex);
            e->busy = 0;
            uint64_t after = e->number;
            out_drop_acked(l);   /* `e` may be gone now: the pass goes on from its number */
            if (!ok) {
                pal_mutex_unlock(l->mutex);
                link_lose(l, KQVM_LINK_LOST, "the data lane failed");
                pal_mutex_lock(l->mutex);
                break;
            }
            e = l->out_head;
            while (e != NULL && e->number <= after) e = e->next;
        }
    }
    pal_mutex_unlock(l->mutex);
    LTR("link %llu writer ends", (unsigned long long)l->handle);
    link_thread_end(l);
}

static void link_reader(void* raw) {
    kqvm_link_reader_t* r = (kqvm_link_reader_t*)raw;
    kqvm_link_t* l = r->link;
    int lane = r->lane;
    free(r);
    kqvm_link_lane_t* ln = &l->lanes[lane - 1];
    uint8_t chunk[KQVM_LINK_READ_CHUNK];
    char why[KQVM_LINK_REASON_MAX];
    int status = KQVM_LINK_LOST;
    int ok = lane_deliver(l, lane, why, sizeof why);   /* what came with the handshake */
    /* the control lane's reader keeps the link alive: it writes a HEARTBEAT when nothing was
     * written there for g_heartbeat_ms, and loses the link when nothing was read for g_silent_ms */
    uint32_t beat_ms = lane == KQVM_LANE_CONTROL ? g_heartbeat_ms : 0;
    uint32_t silent_ms = lane == KQVM_LANE_CONTROL ? g_silent_ms : 0;
    uint64_t heard_ns = pal_time_monotonic_ns();
    while (ok == 1) {
        uint64_t written_ns = 0;
        uint64_t deadline_ns = 0;
        if (beat_ms != 0 || silent_ms != 0) {
            pal_mutex_lock(l->mutex);
            written_ns = l->control_written_ns;
            pal_mutex_unlock(l->mutex);
            if (silent_ms != 0) deadline_ns = heard_ns + (uint64_t)silent_ms * 1000000u;
            uint64_t beat_at = written_ns + (uint64_t)beat_ms * 1000000u;
            if (beat_ms != 0 && (deadline_ns == 0 || beat_at < deadline_ns)) deadline_ns = beat_at;
        }
        long n = lane_read(ln, chunk, sizeof chunk, deadline_ns, NULL);
        pal_mutex_lock(l->mutex);
        int open = l->open;
        pal_mutex_unlock(l->mutex);
        if (!open) break;
        if (n == -2) {
            uint64_t now = pal_time_monotonic_ns();
            if (silent_ms != 0 && now - heard_ns >= (uint64_t)silent_ms * 1000000u) {
                if (silent_ms % 1000u == 0) {
                    snprintf(why, sizeof why, "the peer is silent for %u s", (unsigned)(silent_ms / 1000u));
                } else {
                    snprintf(why, sizeof why, "the peer is silent for %u ms", (unsigned)silent_ms);
                }
                ok = 0;
                break;
            }
            if (beat_ms != 0 && now - written_ns >= (uint64_t)beat_ms * 1000000u) {
                kqvm_frame_buf_t b;
                kqvm_frame_buf_init(&b);
                kqvm_frame_write_heartbeat(&b);
                if (!b.failed) (void)kqvm_link_send(l->handle, b.data, b.len);   /* a failure loses the link */
                kqvm_frame_buf_free(&b);
            }
            continue;
        }
        heard_ns = pal_time_monotonic_ns();
        if (n <= 0) {
            snprintf(why, sizeof why, "the %s lane %s", lane_name(lane), n == 0 ? "was closed" : "failed");
            ok = 0;
            break;
        }
        if (!lane_keep(ln, chunk, (size_t)n)) {
            snprintf(why, sizeof why, "out of memory on the %s lane", lane_name(lane));
            ok = 0;
            break;
        }
        ok = lane_deliver(l, lane, why, sizeof why);
    }
    if (ok == -1) status = KQVM_LINK_CLOSED;
    if (ok == 0) {
        pal_mutex_lock(l->mutex);
        int closing = l->closing;
        pal_mutex_unlock(l->mutex);
        if (closing) {
            /* the peer closed after this node's CLOSE: the close this node asked for */
            status = KQVM_LINK_CLOSED;
            snprintf(why, sizeof why, "closed by this node");
        }
    }
    LTR("link %llu reader %d ends: ok %d", (unsigned long long)l->handle, lane, ok);
    if (ok != 1) link_lose(l, status, why);
    link_thread_end(l);
}

/* ---- The handshake ------------------------------------------------------------------------- */

static int hello_send(kqvm_link_lane_t* ln, int lane, const uint8_t id[KQVM_LINK_ID_SIZE]) {
    kqvm_link_hello_t h;
    memset(&h, 0, sizeof h);
    h.major = KQVM_LINK_MAJOR;
    h.minor = KQVM_LINK_MINOR;
    h.lane = (uint8_t)lane;
    const char* self = kqvm_link_node();
    h.node.bytes = self;
    h.node.len = (uint32_t)strlen(self);
    h.max_frame = KQVM_LINK_MAX_FRAME;
    memcpy(h.link, id, KQVM_LINK_ID_SIZE);
    kqvm_frame_buf_t b;
    kqvm_frame_buf_init(&b);
    kqvm_link_hello_write(&b, &h);
    int ok = !b.failed && lane_write_all(ln, b.data, b.len);
    kqvm_frame_buf_free(&b);
    return ok;
}

/* The peer's hello on the lane, read by `deadline_ns`; what follows it kept in the lane's buffer.
 * Its node copied into `node`. 1, or 0 with why. */
static int hello_receive(kqvm_link_lane_t* ln, uint64_t deadline_ns, kqvm_link_hello_t* h, char* node,
                         char* why, size_t cap) {
    uint8_t chunk[512];
    for (;;) {
        size_t used = 0;
        kqvm_frame_status_t st = kqvm_link_hello_read(ln->buf, ln->len, h, &used);
        if (st == KQVM_FRAME_OK) {
            if (h->node.len > KQVM_LINK_NODE_MAX) {
                snprintf(why, cap, "the peer's node identity is too long");
                return 0;
            }
            memcpy(node, h->node.bytes, h->node.len);
            node[h->node.len] = '\0';
            memmove(ln->buf, ln->buf + used, ln->len - used);
            ln->len -= used;
            return 1;
        }
        if (st != KQVM_FRAME_INCOMPLETE || ln->len > 4096) {
            snprintf(why, cap, "the peer's handshake is not one of this protocol");
            return 0;
        }
        long n = lane_read(ln, chunk, sizeof chunk, deadline_ns, NULL);
        if (n == -2) {
            snprintf(why, cap, "no handshake from the peer in %u ms", KQVM_LINK_PAIR_TIMEOUT_MS);
            return 0;
        }
        if (n <= 0) {
            snprintf(why, cap, "the connection %s during the handshake", n == 0 ? "was closed" : "failed");
            return 0;
        }
        if (!lane_keep(ln, chunk, (size_t)n)) {
            snprintf(why, cap, "out of memory");
            return 0;
        }
    }
}

/* Whether the same peer is proven on both connections: the same user of the system on a local
 * socket, the same certificate under TLS. */
static int same_peer(kqvm_link_t* l, char* why, size_t cap) {
    kqvm_link_conn_t* c = &l->lanes[0].conn;
    kqvm_link_conn_t* d = &l->lanes[1].conn;
    if ((c->tls == NULL) != (d->tls == NULL)) {
        snprintf(why, cap, "one lane under TLS and not the other");
        return 0;
    }
    if (c->tls != NULL) {
        uint8_t a[32], b[32];
        if (!g_tls_ops->peer(c->tls, a) || !g_tls_ops->peer(d->tls, b)) {
            snprintf(why, cap, "the peer showed no certificate");
            return 0;
        }
        if (memcmp(a, b, sizeof a) != 0) {
            snprintf(why, cap, "the two lanes show two certificates");
            return 0;
        }
        return 1;
    }
    char ua[KQVM_LINK_USER_MAX + 1], ub[KQVM_LINK_USER_MAX + 1];
    int64_t pa = -1, pb = -1;
    if (!pal_socket_peer_identity(c->fd, ua, sizeof ua, &pa) || !pal_socket_peer_identity(d->fd, ub, sizeof ub, &pb)) {
        snprintf(why, cap, "the system does not say who the peer is (not a local socket)");
        return 0;
    }
    if (strcmp(ua, ub) != 0) {
        snprintf(why, cap, "the two lanes come from two users");
        return 0;
    }
    snprintf(l->peer_user, sizeof l->peer_user, "%s", ua);
    return 1;
}

static int handshake(kqvm_link_t* l, char* why, size_t cap) {
    uint64_t deadline = pal_time_monotonic_ns() + (uint64_t)KQVM_LINK_PAIR_TIMEOUT_MS * 1000000u;
    kqvm_link_lane_t* ctl = &l->lanes[0];
    kqvm_link_lane_t* dat = &l->lanes[1];
    uint8_t mine[KQVM_LINK_ID_SIZE];
    if (!pal_random_bytes(mine, sizeof mine)) {
        snprintf(why, cap, "no random bytes for the link's identifier");
        return 0;
    }
    kqvm_link_hello_t h;
    char node[KQVM_LINK_NODE_MAX + 1];
    /* the control lane first (A.9 r. 7) */
    if (!hello_send(ctl, KQVM_LANE_CONTROL, mine)) {
        snprintf(why, cap, "the control lane failed during the handshake");
        return 0;
    }
    if (!hello_receive(ctl, deadline, &h, node, why, cap)) return 0;
    if (h.major != KQVM_LINK_MAJOR) {
        snprintf(why, cap, "the peer speaks version %u of the protocol, this node %u", (unsigned)h.major,
                 (unsigned)KQVM_LINK_MAJOR);
        return 0;
    }
    if (h.lane != KQVM_LANE_CONTROL) {
        snprintf(why, cap, "the peer took the control connection for its data lane");
        return 0;
    }
    if (strcmp(node, l->peer) != 0) {
        snprintf(why, cap, "the peer is the node '%s', not '%s'", node, l->peer);
        return 0;
    }
    /* under TLS, the identity it announces is the one its certificate proves (7.6 r. 5 and 18);
     * the data lane shows the same certificate (same_peer) */
    if (ctl->conn.tls != NULL) {
        kqvm_link_node_check_t named = g_tls_ops->peer_node(ctl->conn.tls, node);
        if (named == KQVM_LINK_NODE_NO_DOMAIN) {
            snprintf(why, cap, "this node's certificate names no node (no SAN URI spiffe://<domain>/node/<id>)");
            return 0;
        }
        if (named != KQVM_LINK_NODE_NAMED) {
            snprintf(why, cap, "the peer's certificate does not name the node '%s'", node);
            return 0;
        }
    }
    int order = strcmp(kqvm_link_node(), node);
    if (order == 0) {
        snprintf(why, cap, "the peer has this node's identity");
        return 0;
    }
    /* the identifier of the node whose identity is the greater, both drawn alike */
    memcpy(l->id, order > 0 ? mine : h.link, KQVM_LINK_ID_SIZE);
    l->peer_max_frame = h.max_frame;
    /* then the data lane, with that identifier (A.9 r. 8) */
    if (!hello_send(dat, KQVM_LANE_DATA, l->id)) {
        snprintf(why, cap, "the data lane failed during the handshake");
        return 0;
    }
    if (!hello_receive(dat, deadline, &h, node, why, cap)) return 0;
    if (h.major != KQVM_LINK_MAJOR || h.lane != KQVM_LANE_DATA) {
        snprintf(why, cap, "the peer's data lane is not one");
        return 0;
    }
    if (strcmp(node, l->peer) != 0) {
        snprintf(why, cap, "the data lane comes from the node '%s', not '%s'", node, l->peer);
        return 0;
    }
    if (memcmp(h.link, l->id, KQVM_LINK_ID_SIZE) != 0) {
        snprintf(why, cap, "the data lane names another link");
        return 0;
    }
    if (h.max_frame < l->peer_max_frame) l->peer_max_frame = h.max_frame;
    return same_peer(l, why, cap);
}

/* ---- The links --------------------------------------------------------------------------------- */

void kqvm_link_conn_drop(kqvm_link_conn_t* c) {
    if (c->tls != NULL && g_tls_ops != NULL) g_tls_ops->free(c->tls);
    if (c->fd != PAL_SOCKET_INVALID) pal_socket_close(c->fd);
}

static kqvm_link_t* link_new(const char* peer, kqvm_link_conn_t control, kqvm_link_conn_t data) {
    kqvm_link_t* l = (kqvm_link_t*)calloc(1, sizeof *l);
    if (l == NULL) return NULL;
    snprintf(l->peer, sizeof l->peer, "%s", peer);
    l->lanes[0].conn = control;
    l->lanes[1].conn = data;
    l->mutex = pal_mutex_create();
    l->status = KQVM_LINK_OK;
    l->reason[0] = '\0';
    l->on_lost = NULL;
    l->on_lost_arg = NULL;
    l->told = 0;
    l->closing = 0;
    l->threads = 0;
    l->released = 0;
    l->open = 0;
    l->out_cond = pal_cond_create();
    l->out_head = l->out_tail = NULL;
    l->out_bytes = l->out_frames = 0;
    l->out_limit = g_queue_limit;
    l->out_next = 1;
    l->out_acked = 0;
    l->in_list = NULL;
    l->in_bytes = 0;
    l->in_done = 0;
    l->in_acked = 0;
    l->control_written_ns = pal_time_monotonic_ns();   /* its hello */
    for (int i = 0; i < 2; i++) {
        l->lanes[i].write = pal_mutex_create();
        l->lanes[i].tls = l->lanes[i].conn.tls != NULL ? pal_mutex_create() : NULL;
        l->lanes[i].buf = NULL;
        l->lanes[i].len = l->lanes[i].cap = 0;
    }
    return l;
}

static void link_free(kqvm_link_t* l) {
    for (int i = 0; i < 2; i++) {
        free(l->lanes[i].buf);
        if (l->lanes[i].write != NULL) pal_mutex_destroy(l->lanes[i].write);
        if (l->lanes[i].tls != NULL) pal_mutex_destroy(l->lanes[i].tls);
    }
    if (l->out_cond != NULL) pal_cond_destroy(l->out_cond);
    if (l->mutex != NULL) pal_mutex_destroy(l->mutex);
    free(l);
}

/* `l` put in the table: its handle, or 0 when the table cannot grow, or when `l` is open and the
 * links are shut down (*down set, when given): its threads would outlive what they tell. */
static uint64_t link_register(kqvm_link_t* l, int* down) {
    pal_mutex_lock(g_links_mutex);
    if (down != NULL) *down = g_links_down && l->open;
    if (g_links_down && l->open) {
        pal_mutex_unlock(g_links_mutex);
        return 0;
    }
    if (g_link_count == g_link_cap) {
        size_t ncap = g_link_cap == 0 ? 8 : g_link_cap * 2;
        kqvm_link_t** grown = (kqvm_link_t**)realloc(g_links, ncap * sizeof *grown);
        if (grown == NULL) {
            pal_mutex_unlock(g_links_mutex);
            return 0;
        }
        g_links = grown;
        g_link_cap = ncap;
    }
    g_links[g_link_count++] = l;
    l->handle = g_link_count;
    pal_mutex_unlock(g_links_mutex);
    return l->handle;
}

uint64_t kqvm_link_refused(const char* peer, int status, const char* reason) {
    links_init();
    kqvm_link_conn_t none;
    none.fd = PAL_SOCKET_INVALID;
    none.tls = NULL;
    kqvm_link_t* l = link_new(peer != NULL ? peer : "", none, none);
    if (l == NULL) return 0;
    l->status = status;
    l->released = 1;
    snprintf(l->reason, sizeof l->reason, "%s", reason);
    uint64_t h = link_register(l, NULL);
    if (h == 0) link_free(l);
    return h;
}

int kqvm_link_status(uint64_t link) {
    kqvm_link_t* l = link_at(link);
    if (l == NULL) return KQVM_LINK_REFUSED;
    pal_mutex_lock(l->mutex);
    int status = l->status;
    pal_mutex_unlock(l->mutex);
    return status;
}

uint64_t kqvm_link_open(const char* peer, kqvm_link_conn_t control, kqvm_link_conn_t data, char* reason, size_t cap,
                       int* status) {
    *status = KQVM_LINK_REFUSED;
    const char* refusal = NULL;
    if (kqvm_link_node()[0] == '\0') {
        *status = KQVM_LINK_UNAVAILABLE;
        refusal = "this node has no identity";
    } else if ((control.tls != NULL || data.tls != NULL) && g_tls_ops == NULL) {
        refusal = "this VM has no TLS";
    } else if (peer == NULL || peer[0] == '\0' || strlen(peer) > KQVM_LINK_NODE_MAX) {
        refusal = "the peer's identity is empty or too long";
    }
    if (refusal != NULL) {
        snprintf(reason, cap, "%s", refusal);
        kqvm_link_conn_drop(&control);
        kqvm_link_conn_drop(&data);
        return 0;
    }
    links_init();
    kqvm_link_t* l = link_new(peer, control, data);
    if (l == NULL || l->mutex == NULL || l->out_cond == NULL || l->lanes[0].write == NULL || l->lanes[1].write == NULL) {
        snprintf(reason, cap, "out of memory");
        if (l != NULL) link_free(l);
        kqvm_link_conn_drop(&control);
        kqvm_link_conn_drop(&data);
        return 0;
    }
    /* under TLS, no thread may wait for the network inside the session (the locks of a lane) */
    for (int i = 0; i < 2; i++) {
        if (l->lanes[i].conn.tls != NULL) (void)pal_socket_set_blocking(l->lanes[i].conn.fd, 0);
    }
    if (!handshake(l, reason, cap)) {
        kqvm_link_conn_drop(&l->lanes[0].conn);
        kqvm_link_conn_drop(&l->lanes[1].conn);
        link_free(l);
        return 0;
    }
    l->open = 1;
    l->threads = 3;
    int down = 0;
    if (link_register(l, &down) == 0) {
        snprintf(reason, cap, "%s", down ? "the process is ending" : "out of memory");
        kqvm_link_conn_drop(&l->lanes[0].conn);
        kqvm_link_conn_drop(&l->lanes[1].conn);
        link_free(l);
        return 0;
    }
    count_one(&g_counts.opened);   /* before its readers: its loss is counted after it */
    for (int lane = KQVM_LANE_CONTROL; lane <= KQVM_LANE_DATA; lane++) {
        kqvm_link_reader_t* r = (kqvm_link_reader_t*)malloc(sizeof *r);
        int started = 0;
        if (r != NULL) {
            r->link = l;
            r->lane = lane;
            started = pal_thread_create_detached(link_reader, r);
            if (!started) free(r);
        }
        if (!started) {
            link_lose(l, KQVM_LINK_LOST, "no thread to read the link");
            pal_mutex_lock(g_links_mutex);
            int last = --l->threads == 0;
            pal_mutex_unlock(g_links_mutex);
            if (last) link_release(l);
        }
    }
    if (!pal_thread_create_detached(link_writer, l)) {
        link_lose(l, KQVM_LINK_LOST, "no thread to write the link");
        pal_mutex_lock(g_links_mutex);
        int last = --l->threads == 0;
        pal_mutex_unlock(g_links_mutex);
        if (last) link_release(l);
    }
    *status = KQVM_LINK_OK;
    reason[0] = '\0';
    return l->handle;
}

void kqvm_link_set_lost_handler(kqvm_link_lost_fn on_lost, void* arg) {
    links_init();
    pal_mutex_lock(g_links_mutex);
    g_on_lost = on_lost;
    g_on_lost_arg = arg;
    pal_mutex_unlock(g_links_mutex);
}

void kqvm_link_set_frame_handler(kqvm_link_frame_fn on_frame, void* arg) {
    links_init();
    pal_mutex_lock(g_links_mutex);
    g_on_frame = on_frame;
    g_on_frame_arg = arg;
    pal_mutex_unlock(g_links_mutex);
}

int kqvm_link_watch(uint64_t link, kqvm_link_lost_fn on_lost, void* arg) {
    kqvm_link_t* l = link_at(link);
    if (l == NULL) return 0;
    pal_mutex_lock(l->mutex);
    if (l->on_lost != NULL) {
        pal_mutex_unlock(l->mutex);
        return 0;   /* watched once */
    }
    l->on_lost = on_lost;
    l->on_lost_arg = arg;
    int tell = !l->open && !l->told && on_lost != NULL;
    if (tell) l->told = 1;
    int status = l->status;
    pal_mutex_unlock(l->mutex);
    if (tell) on_lost(link, status, arg);
    return 1;
}

int kqvm_link_is_open(uint64_t link) {
    kqvm_link_t* l = link_at(link);
    if (l == NULL) return 0;
    pal_mutex_lock(l->mutex);
    int open = l->open;
    pal_mutex_unlock(l->mutex);
    return open;
}

int kqvm_link_peer(uint64_t link, char* peer, size_t cap) {
    kqvm_link_t* l = link_at(link);
    if (l == NULL) return 0;
    snprintf(peer, cap, "%s", l->peer);
    return 1;
}

int kqvm_link_peer_user(uint64_t link, char* user, size_t cap) {
    kqvm_link_t* l = link_at(link);
    if (l == NULL) return 0;
    snprintf(user, cap, "%s", l->peer_user);
    return 1;
}

uint64_t kqvm_link_to(const char* peer) {
    if (g_links_mutex == NULL || peer == NULL || peer[0] == '\0') return 0;
    /* the latest link of that peer that is open: a later one refused or closed does not hide an
     * earlier one still open. Whether one is open is read with the table unlocked (link_at takes
     * it), from the latest down. */
    size_t next = SIZE_MAX;   /* the index below which to look */
    for (;;) {
        uint64_t candidate = 0;
        pal_mutex_lock(g_links_mutex);
        if (next == SIZE_MAX || next > g_link_count) next = g_link_count;
        for (size_t i = next; i-- > 0;) {
            kqvm_link_t* l = g_links[i];
            if (l != NULL && strcmp(l->peer, peer) == 0) {
                candidate = (uint64_t)(i + 1u);
                next = i;
                break;
            }
        }
        pal_mutex_unlock(g_links_mutex);
        if (candidate == 0) return 0;
        if (kqvm_link_is_open(candidate)) return candidate;
    }
}

int kqvm_link_reason(uint64_t link, char* reason, size_t cap) {
    kqvm_link_t* l = link_at(link);
    if (l == NULL) return 0;
    pal_mutex_lock(l->mutex);
    snprintf(reason, cap, "%s", l->reason);
    pal_mutex_unlock(l->mutex);
    return 1;
}

int kqvm_link_send(uint64_t link, const uint8_t* bytes, size_t len) {
    kqvm_link_t* l = link_at(link);
    if (l == NULL || len < 5) return 0;
    int lane = kqvm_frame_lane(bytes[4]);
    if (lane == 0) return 0;
    kqvm_link_lane_t* ln = &l->lanes[lane - 1];
    pal_mutex_lock(ln->write);
    pal_mutex_lock(l->mutex);
    int open = l->open && !l->released;
    if (open && lane == KQVM_LANE_CONTROL) l->control_written_ns = pal_time_monotonic_ns();
    pal_mutex_unlock(l->mutex);
    /* a REFUSAL's reason follows its head (5 bytes) and the number of the frame it refuses:
     * counted before it is written, so that the peer never sees it before it is counted */
    if (open && bytes[4] == KQVM_FRAME_REFUSAL && len > 13 && bytes[13] >= KQVM_REFUSED_RIGHT &&
        bytes[13] <= KQVM_REFUSED_FROZEN_FULL) {
        count_one(&g_counts.refused[bytes[13] - 1]);
    }
    int ok = open && lane_write_all(ln, bytes, len);
    pal_mutex_unlock(ln->write);
    if (open && !ok) {
        char why[KQVM_LINK_REASON_MAX];
        snprintf(why, sizeof why, "the %s lane failed", lane_name(lane));
        link_lose(l, KQVM_LINK_LOST, why);
    }
    return ok;
}

int kqvm_link_post(uint64_t link, uint8_t* frame, size_t len, uint64_t* number) {
    kqvm_link_t* l = link_at(link);
    if (l == NULL) {
        free(frame);
        return KQVM_LINK_POST_NOT_OPEN;
    }
    if (frame == NULL || len < 13 || len > KQVM_LINK_MESSAGE_MAX ||
        (frame[4] != KQVM_FRAME_MESSAGE && frame[4] != KQVM_FRAME_REPLY)) {
        free(frame);
        return KQVM_LINK_POST_INVALID;
    }
    kqvm_link_out_t* e = (kqvm_link_out_t*)calloc(1, sizeof *e);
    if (e == NULL) {
        free(frame);
        return KQVM_LINK_POST_SATURATED;   /* no room, as a full queue */
    }
    pal_mutex_lock(l->mutex);
    int result = KQVM_LINK_POST_QUEUED;
    if (!l->open || l->closing) {
        result = KQVM_LINK_POST_NOT_OPEN;
    } else if (l->out_bytes + len > l->out_limit) {
        result = KQVM_LINK_POST_SATURATED;   /* at once, never waiting for room (3.4 r. 17 nonies) */
    }
    if (result != KQVM_LINK_POST_QUEUED) {
        pal_mutex_unlock(l->mutex);
        free(frame);
        free(e);
        return result;
    }
    e->number = l->out_next++;
    for (int i = 0; i < 8; i++) frame[5 + i] = (uint8_t)(e->number >> (8 * i));
    e->bytes = frame;
    e->len = len;
    e->sent = 0;
    e->rank = 0;
    e->written = 0;
    e->busy = 0;
    e->next = NULL;
    if (l->out_tail != NULL) {
        l->out_tail->next = e;
    } else {
        l->out_head = e;
    }
    l->out_tail = e;
    l->out_bytes += len;
    l->out_frames++;
    if (number != NULL) *number = e->number;
    count_one(&g_counts.sent);   /* before its writer can write it */
    pal_cond_broadcast(l->out_cond);
    pal_mutex_unlock(l->mutex);
    return KQVM_LINK_POST_QUEUED;
}

int kqvm_link_queued(uint64_t link, size_t* bytes, size_t* frames) {
    kqvm_link_t* l = link_at(link);
    if (l == NULL) return 0;
    pal_mutex_lock(l->mutex);
    if (bytes != NULL) *bytes = l->out_bytes;
    if (frames != NULL) *frames = l->out_frames;
    pal_mutex_unlock(l->mutex);
    return 1;
}

void kqvm_link_close(uint64_t link) {
    kqvm_link_t* l = link_at(link);
    if (l == NULL) return;
    pal_mutex_lock(l->mutex);
    int first = l->open && !l->closing;
    l->closing = 1;
    uint64_t deadline = pal_time_monotonic_ns() + (uint64_t)KQVM_LINK_CLOSE_WAIT_MS * 1000000u;
    /* what is queued goes out first, to its ACK (A.9 r. 12): waited for a little */
    while (first && l->open && l->out_head != NULL && pal_time_monotonic_ns() < deadline) {
        (void)pal_cond_timedwait(l->out_cond, l->mutex, deadline);
    }
    pal_mutex_unlock(l->mutex);
    if (!first) return;
    /* CLOSE, then the peer closes both connections: its end of the stream, read while closing,
     * is this node's close -- waited for a little, then both shut here */
    kqvm_frame_buf_t b;
    kqvm_frame_buf_init(&b);
    kqvm_frame_write_close(&b);
    if (!b.failed) (void)kqvm_link_send(link, b.data, b.len);
    kqvm_frame_buf_free(&b);
    deadline = pal_time_monotonic_ns() + (uint64_t)KQVM_LINK_CLOSE_WAIT_MS * 1000000u;
    pal_mutex_lock(g_links_mutex);
    for (;;) {
        pal_mutex_lock(l->mutex);
        int open = l->open;
        pal_mutex_unlock(l->mutex);
        if (!open || pal_time_monotonic_ns() >= deadline) break;
        (void)pal_cond_timedwait(g_links_cond, g_links_mutex, deadline);
    }
    pal_mutex_unlock(g_links_mutex);
    LTR("link %llu close: waited", (unsigned long long)l->handle);
    link_lose(l, KQVM_LINK_CLOSED, "closed by this node");
}

void kqvm_link_shutdown(void) {
    if (g_links_mutex == NULL) return;
    /* no link opens from now on, and no handler is called for a frame or a loss read from now on:
     * the links counted below are all there is */
    pal_mutex_lock(g_links_mutex);
    g_links_down = 1;
    g_on_frame = NULL;
    g_on_frame_arg = NULL;
    g_on_lost = NULL;
    g_on_lost_arg = NULL;
    size_t n = g_link_count;
    pal_mutex_unlock(g_links_mutex);
    for (size_t i = 0; i < n; i++) {
        kqvm_link_t* l = link_at(i + 1);
        /* nobody is told any more: the process ends */
        pal_mutex_lock(l->mutex);
        l->on_lost = NULL;
        pal_mutex_unlock(l->mutex);
        link_lose(l, KQVM_LINK_CLOSED, "the process ended");
    }
    /* every thread of a link ends by itself -- a reader wakes on its shut socket, the writer on
     * `out_cond`, and a write to a shut socket fails -- and is waited for, however long: one that
     * was telling a loss or giving a frame when the handlers were taken away is inside its handler
     * until it returns, and what a handler reaches is given back as soon as this function returns */
    pal_mutex_lock(g_links_mutex);
    for (;;) {
        int running = 0;
        for (size_t i = 0; i < g_link_count; i++) running += g_links[i]->threads;
        if (running == 0) break;
        LTR("shutdown: %d threads running", running);
        pal_cond_wait(g_links_cond, g_links_mutex);
    }
    pal_mutex_unlock(g_links_mutex);
}
