/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* test_link.c -- a link to another node (kqvm/link.h) over two pairs of local sockets, the
 * other node played by hand: the handshake on both lanes, the link's identifier taken from the
 * node of the greater identity, refused for another node, a lane taken for the other, another
 * link named on the data lane, another version; a frame read and given out, a frame on the
 * wrong lane, CLOSE from the peer, a lane closed by the peer, `close` here (CLOSE written, both
 * connections shut), a write failing after this node's CLOSE still its close, each loss told once; the data lane: frames given out whole and in the order
 * of their numbers, in chunks, acknowledged, refused past the largest message, a number twice or a
 * chunk out of its rank losing the link; frames posted, numbered, written whole or in chunks with
 * the small ones between, kept to their ACK, a full queue refusing at once; a HEARTBEAT written on
 * a quiet control lane, a peer that beats kept open, a silent one lost.
 * Exit 0 = PASS.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "kqvm/frame.h"
#include "kqvm/link.h"
#include "kqvm/pal.h"
#include "test_socketpair.h"

#ifndef _WIN32
#include <sys/socket.h>
#endif

static int failures = 0;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; printf("  FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

/* ---- The other node, by hand ----------------------------------------------------------------- */

typedef struct {
    pal_socket_t control[2], data[2];   /* [0] the link's end, [1] the peer's */
} pairs_t;

static void pairs_open(pairs_t* p) {
    CHECK(test_socketpair(p->control), "socketpair");
    CHECK(test_socketpair(p->data), "socketpair");
}

static void write_all(pal_socket_t fd, const uint8_t* b, size_t n) {
    while (n > 0) {
        long w = pal_socket_send(fd, b, n);
        if (w <= 0) return;
        b += w;
        n -= (size_t)w;
    }
}

static void hello(pal_socket_t fd, const char* node, int lane, uint16_t major, const uint8_t* id) {
    kqvm_link_hello_t h;
    memset(&h, 0, sizeof h);
    h.major = major;
    h.minor = 0;
    h.lane = (uint8_t)lane;
    h.node.bytes = node;
    h.node.len = (uint32_t)strlen(node);
    h.max_frame = 1u << 20;
    memcpy(h.link, id, KQVM_LINK_ID_SIZE);
    kqvm_frame_buf_t b;
    kqvm_frame_buf_init(&b);
    kqvm_link_hello_write(&b, &h);
    write_all(fd, b.data, b.len);
    kqvm_frame_buf_free(&b);
}

/* The link's hello on `fd`, read whole. */
static int read_hello(pal_socket_t fd, kqvm_link_hello_t* h, uint8_t* store, size_t cap) {
    size_t len = 0;
    for (;;) {
        size_t used = 0;
        if (kqvm_link_hello_read(store, len, h, &used) == KQVM_FRAME_OK) return 1;
        long r = pal_socket_recv(fd, store + len, cap - len);
        if (r <= 0) return 0;
        len += (size_t)r;
    }
}

/* What the peer does during the handshake. */
typedef struct {
    pairs_t* p;
    const char* node;            /* the identity it gives */
    int control_lane, data_lane; /* the lanes it says */
    uint16_t major;
    int other_id;                /* on the data lane: an identifier of another link */
    uint8_t id[KQVM_LINK_ID_SIZE];
    uint8_t seen[KQVM_LINK_ID_SIZE];  /* the identifier the link presented on its data lane */
    char seen_node[64];
} peer_t;

static void peer_run(void* raw) {
    peer_t* q = (peer_t*)raw;
    uint8_t store[1024];
    kqvm_link_hello_t h;
    hello(q->p->control[1], q->node, q->control_lane, q->major, q->id);
    if (!read_hello(q->p->control[1], &h, store, sizeof store)) return;
    snprintf(q->seen_node, sizeof q->seen_node, "%.*s", (int)h.node.len, h.node.bytes);
    /* the identifier of the greater identity: compared as the link compares it */
    const uint8_t* chosen = strcmp(q->node, q->seen_node) > 0 ? q->id : h.link;
    uint8_t mine[KQVM_LINK_ID_SIZE];
    memcpy(mine, chosen, sizeof mine);
    if (q->other_id) mine[0] ^= 0xFF;
    hello(q->p->data[1], q->node, q->data_lane, q->major, mine);
    if (read_hello(q->p->data[1], &h, store, sizeof store)) memcpy(q->seen, h.link, KQVM_LINK_ID_SIZE);
}

static uint64_t open_with(peer_t* q, const char* expected, int* status, char* reason, size_t cap) {
    pal_thread_t* t = pal_thread_create(peer_run, q);
    kqvm_link_conn_t c = {q->p->control[0], NULL};
    kqvm_link_conn_t d = {q->p->data[0], NULL};
    uint64_t h = kqvm_link_open(expected, c, d, reason, cap, status);
    if (h == 0) {
        /* refused: the link closed its ends, the peer wakes */
    }
    pal_thread_join(t);
    return h;
}

static void peer_init(peer_t* q, pairs_t* p, const char* node) {
    memset(q, 0, sizeof *q);
    q->p = p;
    q->node = node;
    q->control_lane = KQVM_LANE_CONTROL;
    q->data_lane = KQVM_LANE_DATA;
    q->major = KQVM_LINK_MAJOR;
    for (unsigned i = 0; i < KQVM_LINK_ID_SIZE; i++) q->id[i] = (uint8_t)(0xA0 + i);
}

static void pairs_close_peer(pairs_t* p) {
    pal_socket_close(p->control[1]);
    pal_socket_close(p->data[1]);
}

/* ---- What the link tells ---------------------------------------------------------------------- */

static pal_mutex_t* g_mutex;   /* made by main */
static pal_cond_t* g_cond;
static int g_lost_count = 0, g_lost_status = 0;
static int g_frames = 0;
static uint8_t g_kind = 0;
static int g_lane = 0;
static char g_body[64];
static uint64_t g_order[16];      /* the numbers of the data frames given, in order */
static int g_order_count = 0;
static size_t g_last_len = 0;
static int g_slow_ms = 0;         /* how long on_frame takes, once it counted its frame */
static int g_frames_done = 0;     /* the frames on_frame is done with */

static void on_lost(uint64_t link, int status, void* arg) {
    (void)link;
    (void)arg;
    pal_mutex_lock(g_mutex);
    g_lost_count++;
    g_lost_status = status;
    pal_cond_broadcast(g_cond);
    pal_mutex_unlock(g_mutex);
}

static void on_frame(uint64_t link, int lane, uint8_t kind, const uint8_t* body, size_t len, void* arg) {
    (void)link;
    (void)arg;
    pal_mutex_lock(g_mutex);
    g_frames++;
    g_kind = kind;
    g_lane = lane;
    if (lane == KQVM_LANE_DATA && len >= 8) {
        uint64_t number = 0;
        for (int i = 7; i >= 0; i--) number = (number << 8) | body[i];
        if (g_order_count < (int)(sizeof g_order / sizeof g_order[0])) g_order[g_order_count++] = number;
        g_last_len = len;
        body += 8;
        len -= 8;
    }
    snprintf(g_body, sizeof g_body, "%.*s", (int)(len < 60 ? len : 60), (const char*)body);
    int slow_ms = g_slow_ms;
    pal_cond_broadcast(g_cond);
    pal_mutex_unlock(g_mutex);
    if (slow_ms > 0) pal_sleep_ms((uint32_t)slow_ms);
    pal_mutex_lock(g_mutex);
    g_frames_done++;
    pal_mutex_unlock(g_mutex);
}

static void reset_seen(void) {
    pal_mutex_lock(g_mutex);
    g_lost_count = 0;
    g_lost_status = 0;
    g_frames = 0;
    g_frames_done = 0;
    g_order_count = 0;
    pal_mutex_unlock(g_mutex);
}

/* Waits for `*what` to reach `n`, 5 s at most. */
static int wait_for(int* what, int n) {
    uint64_t until = pal_time_monotonic_ns() + 5000000000u;
    pal_mutex_lock(g_mutex);
    while (*what < n) {
        if (!pal_cond_timedwait(g_cond, g_mutex, until)) break;
    }
    int got = *what;
    pal_mutex_unlock(g_mutex);
    return got >= n;
}

static void frame(pal_socket_t fd, uint8_t kind, const char* body) {
    uint8_t b[128];
    uint32_t n = (uint32_t)strlen(body) + 1u;
    b[0] = (uint8_t)n; b[1] = (uint8_t)(n >> 8); b[2] = (uint8_t)(n >> 16); b[3] = (uint8_t)(n >> 24);
    b[4] = kind;
    memcpy(b + 5, body, strlen(body));
    write_all(fd, b, 4 + n);
}

/* A whole MESSAGE (or REPLY) of `n` content bytes after its number, malloc'd: its number `number`,
 * then `text`, then 'x's. */
static uint8_t* data_frame(uint8_t kind, uint64_t number, const char* text, size_t n, size_t* len) {
    size_t content = 8 + n;
    uint8_t* b = (uint8_t*)malloc(5 + content);
    uint32_t f = (uint32_t)(content + 1);
    b[0] = (uint8_t)f; b[1] = (uint8_t)(f >> 8); b[2] = (uint8_t)(f >> 16); b[3] = (uint8_t)(f >> 24);
    b[4] = kind;
    for (int i = 0; i < 8; i++) b[5 + i] = (uint8_t)(number >> (8 * i));
    memset(b + 13, 'x', n);
    memcpy(b + 13, text, strlen(text) < n ? strlen(text) : n);
    *len = 5 + content;
    return b;
}

static void send_data(pal_socket_t fd, uint64_t number, const char* text) {
    size_t len = 0;
    uint8_t* b = data_frame(KQVM_FRAME_MESSAGE, number, text, strlen(text), &len);
    write_all(fd, b, len);
    free(b);
}

/* The CHUNK `rank` of the message `number` whose whole frame is `whole`. */
static void send_chunk(pal_socket_t fd, const uint8_t* whole, size_t whole_len, uint64_t number, uint32_t rank) {
    size_t content = whole_len - 5;
    size_t from = (size_t)rank * KQVM_FRAME_CHUNK_SIZE;
    size_t n = content - from < KQVM_FRAME_CHUNK_SIZE ? content - from : KQVM_FRAME_CHUNK_SIZE;
    kqvm_frame_buf_t b;
    kqvm_frame_buf_init(&b);
    kqvm_frame_write_chunk(&b, number, rank, from + n == content, whole[4], whole + 5 + from, n);
    write_all(fd, b.data, b.len);
    kqvm_frame_buf_free(&b);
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

/* One frame read whole from `fd` into `b` (`cap` bytes): its length, 0 at the end. */
static size_t read_frame(pal_socket_t fd, uint8_t* b, size_t cap) {
    if (!read_exact(fd, b, 4)) return 0;
    size_t n = (size_t)b[0] | ((size_t)b[1] << 8) | ((size_t)b[2] << 16) | ((size_t)b[3] << 24);
    if (n + 4 > cap || !read_exact(fd, b + 4, n)) return 0;
    return n + 4;
}

static uint64_t u64_at(const uint8_t* p) {
    uint64_t v = 0;
    for (int i = 7; i >= 0; i--) v = (v << 8) | p[i];
    return v;
}

/* The next frame of the control lane, expected an ACK: its number, or 0. */
static uint64_t read_ack(pal_socket_t fd) {
    uint8_t b[64];
    size_t n = read_frame(fd, b, sizeof b);
    return n == 13 && b[4] == KQVM_FRAME_ACK ? u64_at(b + 5) : 0;
}

static void send_ack(pal_socket_t fd, uint64_t number) {
    kqvm_frame_buf_t b;
    kqvm_frame_buf_init(&b);
    kqvm_frame_write_ack(&b, number);
    write_all(fd, b.data, b.len);
    kqvm_frame_buf_free(&b);
}

/* The peer answering a CLOSE as a node does (A.9 r. 12): it reads the control lane until CLOSE,
 * then closes its two ends. What it read first is kept. */
typedef struct {
    pairs_t* p;
    uint8_t first[64];
    long first_len;
} closer_t;

static void closer_run(void* raw) {
    closer_t* c = (closer_t*)raw;
    c->first_len = pal_socket_recv(c->p->control[1], c->first, sizeof c->first);
    pal_socket_shutdown(c->p->control[1]);
    pal_socket_shutdown(c->p->data[1]);
}

/* `close` on `h`, the peer answering it: what the peer read first in *c. */
static void close_answered(uint64_t h, pairs_t* p, closer_t* c) {
    c->p = p;
    c->first_len = 0;
    pal_thread_t* t = pal_thread_create(closer_run, c);
    kqvm_link_close(h);
    pal_thread_join(t);
}

/* An open link with the peer "node-b", watched. */
static uint64_t open_link(pairs_t* p) {
    pairs_open(p);
    peer_t q;
    peer_init(&q, p, "node-b");
    int status = -1;
    char reason[KQVM_LINK_REASON_MAX];
    uint64_t h = open_with(&q, "node-b", &status, reason, sizeof reason);
    CHECK(h != 0 && status == KQVM_LINK_OK, "the link opens: %s", reason);
    reset_seen();
    CHECK(kqvm_link_watch(h, on_lost, NULL), "watched");
    CHECK(!kqvm_link_watch(h, on_lost, NULL), "watched once");
    return h;
}

/* ---- The tests -------------------------------------------------------------------------------- */

static void test_handshake(void) {
    printf("the handshake on two lanes\n");
    pairs_t p;
    pairs_open(&p);
    peer_t q;
    peer_init(&q, &p, "node-b");
    int status = -1;
    char reason[KQVM_LINK_REASON_MAX];
    uint64_t h = open_with(&q, "node-b", &status, reason, sizeof reason);
    CHECK(h != 0 && status == KQVM_LINK_OK, "opened: %s", reason);
    CHECK(strcmp(q.seen_node, "node-a") == 0, "the link gives its node: '%s'", q.seen_node);
    /* "node-b" > "node-a": the peer's identifier is the link's */
    CHECK(memcmp(q.seen, q.id, KQVM_LINK_ID_SIZE) == 0, "the data lane presents the identifier of the greater node");
    CHECK(kqvm_link_is_open(h), "open");
    char peer[64];
    CHECK(kqvm_link_peer(h, peer, sizeof peer) && strcmp(peer, "node-b") == 0, "its peer");
    CHECK(kqvm_link_status(h) == KQVM_LINK_OK, "status ok");
    closer_t cl;
    close_answered(h, &p, &cl);
    CHECK(!kqvm_link_is_open(h), "closed");
    CHECK(kqvm_link_status(h) == KQVM_LINK_CLOSED, "status closed");
    pairs_close_peer(&p);

    /* a peer whose identity is the smaller: the link's own identifier is presented */
    pairs_open(&p);
    peer_init(&q, &p, "node-0");
    h = open_with(&q, "node-0", &status, reason, sizeof reason);
    CHECK(h != 0, "opened: %s", reason);
    CHECK(memcmp(q.seen, q.id, KQVM_LINK_ID_SIZE) != 0, "the link's identifier, not the peer's");
    close_answered(h, &p, &cl);
    pairs_close_peer(&p);
}

static void refused(const char* what, const char* node, const char* expected, int control_lane, int data_lane,
                    uint16_t major, int other_id, const char* why) {
    pairs_t p;
    pairs_open(&p);
    peer_t q;
    peer_init(&q, &p, node);
    q.control_lane = control_lane;
    q.data_lane = data_lane;
    q.major = major;
    q.other_id = other_id;
    int status = -1;
    char reason[KQVM_LINK_REASON_MAX];
    uint64_t h = open_with(&q, expected, &status, reason, sizeof reason);
    CHECK(h == 0 && status == KQVM_LINK_REFUSED, "%s: refused", what);
    CHECK(strstr(reason, why) != NULL, "%s: why '%s'", what, reason);
    pairs_close_peer(&p);
}

static void test_refusals(void) {
    printf("handshakes refused\n");
    refused("another node", "node-c", "node-b", KQVM_LANE_CONTROL, KQVM_LANE_DATA, KQVM_LINK_MAJOR, 0, "not 'node-b'");
    refused("the lanes crossed", "node-b", "node-b", KQVM_LANE_DATA, KQVM_LANE_CONTROL, KQVM_LINK_MAJOR, 0,
            "control connection");
    refused("another link", "node-b", "node-b", KQVM_LANE_CONTROL, KQVM_LANE_DATA, KQVM_LINK_MAJOR, 1, "another link");
    refused("another version", "node-b", "node-b", KQVM_LANE_CONTROL, KQVM_LANE_DATA, 2, 0, "version 2");
    refused("this node's identity", "node-a", "node-a", KQVM_LANE_CONTROL, KQVM_LANE_DATA, KQVM_LINK_MAJOR, 0,
            "this node's identity");
    uint64_t kept = kqvm_link_refused("node-b", KQVM_LINK_REFUSED, "no");
    char reason[64];
    CHECK(kept != 0 && !kqvm_link_is_open(kept) && kqvm_link_status(kept) == KQVM_LINK_REFUSED, "a refusal kept");
    CHECK(kqvm_link_reason(kept, reason, sizeof reason) && strcmp(reason, "no") == 0, "its reason");
}

static void test_frames_and_losses(void) {
    printf("frames, and the losses\n");
    pairs_t p;
    uint64_t h = open_link(&p);
    send_data(p.data[1], 1, "hello");
    CHECK(wait_for(&g_frames, 1), "a frame read");
    CHECK(g_kind == KQVM_FRAME_MESSAGE && g_lane == KQVM_LANE_DATA && strcmp(g_body, "hello") == 0,
          "the frame given: kind %u lane %d '%s'", (unsigned)g_kind, g_lane, g_body);
    CHECK(read_ack(p.control[1]) == 1, "the frame acknowledged on the control lane");
    frame(p.control[1], 99, "x");                /* an unknown kind: skipped */
    kqvm_frame_buf_t nh;
    kqvm_frame_buf_init(&nh);
    kqvm_frame_write_not_here(&nh, 1, "node-c", 6);
    write_all(p.control[1], nh.data, nh.len);
    kqvm_frame_buf_free(&nh);
    CHECK(wait_for(&g_frames, 2), "the frame after an unknown kind read");
    CHECK(g_kind == KQVM_FRAME_NOT_HERE && g_lane == KQVM_LANE_CONTROL, "the NOT-HERE on the control lane");
    CHECK(g_lost_count == 0, "still open");
    frame(p.control[1], KQVM_FRAME_CLOSE, "");
    CHECK(wait_for(&g_lost_count, 1), "CLOSE from the peer: lost");
    CHECK(g_lost_status == KQVM_LINK_CLOSED, "closed, status %d", g_lost_status);
    char reason[KQVM_LINK_REASON_MAX];
    CHECK(kqvm_link_reason(h, reason, sizeof reason) && strstr(reason, "closed by the peer") != NULL, "why: %s", reason);
    /* both connections shut: the peer reads their end */
    uint8_t b[16];
    CHECK(pal_socket_recv(p.data[1], b, sizeof b) == 0, "the data lane shut too");
    pairs_close_peer(&p);

    h = open_link(&p);
    frame(p.control[1], KQVM_FRAME_MESSAGE, "misplaced");
    CHECK(wait_for(&g_lost_count, 1), "a MESSAGE on the control lane: lost");
    CHECK(kqvm_link_reason(h, reason, sizeof reason) && strstr(reason, "on the control lane") != NULL, "why: %s", reason);
    CHECK(g_lost_status == KQVM_LINK_LOST, "lost");
    pairs_close_peer(&p);

    h = open_link(&p);
    pal_socket_close(p.data[1]);
    CHECK(wait_for(&g_lost_count, 1), "the data lane closed by the peer: lost");
    CHECK(kqvm_link_reason(h, reason, sizeof reason) && strstr(reason, "data lane was closed") != NULL, "why: %s", reason);
    CHECK(pal_socket_recv(p.control[1], b, sizeof b) == 0, "the control lane shut with it");
    pal_socket_close(p.control[1]);

    h = open_link(&p);
    kqvm_frame_buf_t f;
    kqvm_frame_buf_init(&f);
    kqvm_frame_write_ack(&f, 7);
    CHECK(kqvm_link_send(h, f.data, f.len), "a frame written");
    uint8_t got[64];
    long n = pal_socket_recv(p.control[1], got, sizeof got);
    CHECK(n == (long)f.len && memcmp(got, f.data, f.len) == 0, "the ACK on the control lane, whole");
    kqvm_frame_buf_free(&f);
    closer_t cl;
    uint64_t t0 = pal_time_monotonic_ns();
    close_answered(h, &p, &cl);
    CHECK(pal_time_monotonic_ns() - t0 < 1000000000u, "close ends when the peer closes");
    CHECK(wait_for(&g_lost_count, 1), "close: lost, told");
    CHECK(g_lost_status == KQVM_LINK_CLOSED, "closed");
    CHECK(kqvm_link_reason(h, reason, sizeof reason) && strcmp(reason, "closed by this node") == 0, "why: %s", reason);
    CHECK(cl.first_len == 5 && cl.first[4] == KQVM_FRAME_CLOSE, "CLOSE written first");
    kqvm_link_close(h);
    pal_sleep_ms(100);
    CHECK(g_lost_count == 1, "told once: %d", g_lost_count);
    CHECK(!kqvm_link_send(h, (const uint8_t*)"\1\0\0\0\3", 5), "nothing written once closed");
    pairs_close_peer(&p);

    /* watched after the loss: told at once */
    h = open_link(&p);
    pairs_close_peer(&p);
    for (int i = 0; i < 100 && kqvm_link_is_open(h); i++) pal_sleep_ms(20);
    CHECK(!kqvm_link_is_open(h), "lost unwatched");
}

#ifndef _WIN32
/* A write of the link failing after its CLOSE while its readers see no end yet -- the order in
 * which an ACK written just after the CLOSE meets the peer's close (net.link's link_counts, now
 * and then). The writing side of the link's own control end is shut to make that write fail on
 * every system: a peer shutting only its reading side fails the write on Linux, but macOS still
 * accepts it on a Unix socket. */
typedef struct {
    pairs_t* p;
    uint64_t h;
    long first_len;
    int sent;
} half_closer_t;

static void half_closer_run(void* raw) {
    half_closer_t* c = (half_closer_t*)raw;
    uint8_t first[64];
    c->first_len = pal_socket_recv(c->p->control[1], first, sizeof first);
    (void)shutdown(c->p->control[0], SHUT_WR);
    kqvm_frame_buf_t f;
    kqvm_frame_buf_init(&f);
    kqvm_frame_write_ack(&f, 0);
    c->sent = kqvm_link_send(c->h, f.data, f.len);
    kqvm_frame_buf_free(&f);
    pal_socket_shutdown(c->p->control[1]);
    pal_socket_shutdown(c->p->data[1]);
}

static void test_write_after_close(void) {
    printf("a write failing after this node's CLOSE: closed by this node\n");
    pairs_t p;
    uint64_t h = open_link(&p);
    half_closer_t c = {&p, h, 0, -1};
    pal_thread_t* t = pal_thread_create(half_closer_run, &c);
    kqvm_link_close(h);
    pal_thread_join(t);
    CHECK(c.first_len == 5, "CLOSE read: %ld", c.first_len);
    CHECK(c.sent == 0, "the write after the peer's close failed");
    CHECK(wait_for(&g_lost_count, 1), "lost, told");
    CHECK(g_lost_status == KQVM_LINK_CLOSED, "closed, status %d", g_lost_status);
    char reason[KQVM_LINK_REASON_MAX];
    CHECK(kqvm_link_reason(h, reason, sizeof reason) && strcmp(reason, "closed by this node") == 0, "why: %s", reason);
    pal_sleep_ms(100);
    CHECK(g_lost_count == 1, "told once: %d", g_lost_count);
    pairs_close_peer(&p);
}
#endif

/* Waits for the link's queue to hold `frames` frames, 5 s at most. */
static int wait_queued(uint64_t h, size_t frames) {
    for (int i = 0; i < 250; i++) {
        size_t n = 99;
        if (kqvm_link_queued(h, NULL, &n) && n == frames) return 1;
        pal_sleep_ms(20);
    }
    return 0;
}

static void lost_for(uint64_t h, pairs_t* p, const char* what, const char* why) {
    char reason[KQVM_LINK_REASON_MAX];
    CHECK(wait_for(&g_lost_count, 1), "%s: lost", what);
    CHECK(kqvm_link_reason(h, reason, sizeof reason) && strstr(reason, why) != NULL, "%s: why '%s'", what, reason);
    pairs_close_peer(p);
}

static void test_coming_in(void) {
    printf("the data lane coming in: in order, in chunks, acknowledged\n");
    pairs_t p;
    uint64_t h = open_link(&p);
    /* the second before the first: given out in the order of their numbers */
    send_data(p.data[1], 2, "second");
    pal_sleep_ms(50);
    CHECK(g_frames == 0, "a frame before its turn is held");
    send_data(p.data[1], 1, "first");
    CHECK(wait_for(&g_frames, 2), "both given out");
    CHECK(g_order_count == 2 && g_order[0] == 1 && g_order[1] == 2, "in the order of their numbers");
    CHECK(read_ack(p.control[1]) == 2, "acknowledged up to the second, at once");

    /* a large message in chunks, a small one between its chunks: given out whole, in order */
    size_t big_len = 0;
    uint8_t* big = data_frame(KQVM_FRAME_MESSAGE, 3, "large", 150000, &big_len);
    send_chunk(p.data[1], big, big_len, 3, 0);
    send_data(p.data[1], 4, "small");
    send_chunk(p.data[1], big, big_len, 3, 1);
    pal_sleep_ms(50);
    CHECK(g_frames == 2, "nothing given out before the large one is whole");
    send_chunk(p.data[1], big, big_len, 3, 2);
    CHECK(wait_for(&g_frames, 4), "both given out");
    CHECK(g_order_count == 4 && g_order[2] == 3 && g_order[3] == 4, "the large one, then the small one");
    CHECK(read_ack(p.control[1]) == 4, "acknowledged up to the small one");
    free(big);

    /* past the largest message: not kept, refused, its number counted as given out */
    big = data_frame(KQVM_FRAME_MESSAGE, 5, "huge", KQVM_LINK_MESSAGE_MAX, &big_len);
    for (uint32_t r = 0; (size_t)r * KQVM_FRAME_CHUNK_SIZE < big_len - 5; r++) send_chunk(p.data[1], big, big_len, 5, r);
    free(big);
    send_data(p.data[1], 6, "after");
    CHECK(wait_for(&g_frames, 5), "the frame after the refused one given out");
    CHECK(g_order[4] == 6, "the refused one is not given out");
    uint8_t b[512];
    size_t n = read_frame(p.control[1], b, sizeof b);
    uint64_t number = 0;
    uint8_t reason = 0;
    kqvm_frame_str_t text;
    CHECK(n > 5 && b[4] == KQVM_FRAME_REFUSAL && kqvm_frame_read_refusal(b + 5, n - 5, &number, &reason, &text, NULL) == KQVM_FRAME_OK &&
          number == 5 && reason == KQVM_REFUSED_TOO_LARGE, "REFUSAL of the large one, too large");
    uint64_t acked = read_ack(p.control[1]);   /* 5 alone first, when "after" came in a later read */
    if (acked == 5) acked = read_ack(p.control[1]);
    CHECK(acked == 6, "acknowledged past it");
    CHECK(g_lost_count == 0, "still open");
    closer_t cl;
    close_answered(h, &p, &cl);
    pairs_close_peer(&p);

    h = open_link(&p);
    send_data(p.data[1], 1, "a");
    CHECK(wait_for(&g_frames, 1), "given out");
    send_data(p.data[1], 1, "a again");
    lost_for(h, &p, "a number twice", "came twice");

    h = open_link(&p);
    big = data_frame(KQVM_FRAME_MESSAGE, 1, "large", 150000, &big_len);
    send_chunk(p.data[1], big, big_len, 1, 0);
    send_chunk(p.data[1], big, big_len, 1, 2);
    free(big);
    lost_for(h, &p, "a chunk out of its rank", "out of its rank");

    h = open_link(&p);
    frame(p.data[1], KQVM_FRAME_MESSAGE, "short");
    lost_for(h, &p, "a frame without its number", "without its number");

    h = open_link(&p);
    send_ack(p.control[1], 3);
    lost_for(h, &p, "an ACK of nothing", "never written");
}

/* A MESSAGE posted on `h` with `n` bytes after its number: what kqvm_link_post gave. */
static int post(uint64_t h, const char* text, size_t n, uint64_t* number) {
    size_t len = 0;
    uint8_t* b = data_frame(KQVM_FRAME_MESSAGE, 0, text, n, &len);
    return kqvm_link_post(h, b, len, number);
}

static void test_going_out(void) {
    printf("the data lane going out: numbered, queued to the ACK, in chunks, bounded\n");
    pairs_t p;
    uint64_t h = open_link(&p);
    uint64_t number = 0;
    CHECK(post(h, "one", 3, &number) == KQVM_LINK_POST_QUEUED && number == 1, "queued, number 1");
    uint8_t b[KQVM_LINK_MAX_FRAME];
    size_t n = read_frame(p.data[1], b, sizeof b);
    CHECK(n == 5 + 8 + 3 && b[4] == KQVM_FRAME_MESSAGE && u64_at(b + 5) == 1 && memcmp(b + 13, "one", 3) == 0,
          "written whole, its number in it");
    CHECK(wait_queued(h, 1), "kept until its ACK");
    send_ack(p.control[1], 1);
    CHECK(wait_queued(h, 0), "off the queue at its ACK");

    /* a large one, alone: written in chunks, its content whole */
    size_t len = 0;
    uint8_t* large = data_frame(KQVM_FRAME_MESSAGE, 2, "large", 150000, &len);
    CHECK(post(h, "large", 150000, &number) == KQVM_LINK_POST_QUEUED && number == 2, "the large one queued");
    size_t got = 0;
    uint32_t rank = 0;
    int last = 0;
    while (!last) {
        n = read_frame(p.data[1], b, sizeof b);
        kqvm_frame_chunk_t c;
        if (n == 0 || b[4] != KQVM_FRAME_CHUNK || kqvm_frame_read_chunk(b + 5, n - 5, &c) != KQVM_FRAME_OK) break;
        if (c.frame != 2 || c.rank != rank || (rank == 0 && c.kind != KQVM_FRAME_MESSAGE) || got + c.len > len - 5 ||
            memcmp(c.bytes, large + 5 + got, c.len) != 0) break;
        got += c.len;
        rank++;
        last = c.last;
    }
    CHECK(last && rank == 3 && got == len - 5, "three chunks, the content whole: %u chunks, %zu bytes", (unsigned)rank, got);
    free(large);
    CHECK(wait_queued(h, 1), "kept until its ACK");
    send_ack(p.control[1], 2);
    CHECK(wait_queued(h, 0), "off the queue at its ACK");

    /* not a frame of the data lane, or too large: refused */
    uint8_t* odd = data_frame(KQVM_FRAME_ACK, 0, "", 0, &len);
    CHECK(kqvm_link_post(h, odd, len, NULL) == KQVM_LINK_POST_INVALID, "an ACK is not posted");
    CHECK(post(h, "too large", KQVM_LINK_MESSAGE_MAX, NULL) == KQVM_LINK_POST_INVALID, "a message too large is not posted");
    closer_t cl;
    close_answered(h, &p, &cl);
    CHECK(post(h, "late", 4, NULL) == KQVM_LINK_POST_NOT_OPEN, "nothing posted once closed");
    pairs_close_peer(&p);

    /* a bounded queue: full, a frame is refused at once; room again at the ACK */
    kqvm_link_set_queue_limit(4096);
    h = open_link(&p);
    kqvm_link_set_queue_limit(KQVM_LINK_QUEUE_DEFAULT);
    CHECK(post(h, "first", 3000, &number) == KQVM_LINK_POST_QUEUED, "the first fits");
    CHECK(post(h, "second", 3000, NULL) == KQVM_LINK_POST_SATURATED, "the second finds the queue full");
    n = read_frame(p.data[1], b, sizeof b);
    CHECK(n > 0 && u64_at(b + 5) == 1, "the first written");
    send_ack(p.control[1], 1);
    CHECK(wait_queued(h, 0), "the first acknowledged");
    CHECK(post(h, "second", 3000, &number) == KQVM_LINK_POST_QUEUED && number == 2, "room again: number 2");
    n = read_frame(p.data[1], b, sizeof b);
    CHECK(n > 0 && u64_at(b + 5) == 2, "the second written");
    send_ack(p.control[1], 2);
    CHECK(wait_queued(h, 0), "acknowledged");
    close_answered(h, &p, &cl);
    pairs_close_peer(&p);

    /* lost with frames queued: they go with the link */
    h = open_link(&p);
    CHECK(post(h, "kept", 4, NULL) == KQVM_LINK_POST_QUEUED, "queued");
    pairs_close_peer(&p);
    CHECK(wait_for(&g_lost_count, 1), "lost");
    CHECK(post(h, "late", 4, NULL) == KQVM_LINK_POST_NOT_OPEN, "nothing posted once lost");
}

/* ---- A link whose data writer the test holds ------------------------------------------------- */

/* The link's writer runs on its own: a test that must post a frame while another is being written
 * holds that writer. It does so from the lanes' TLS operations (kqvm_link_tls_ops_t), here plain
 * reads and writes of the socket, but for a write of the data lane, which stops while the gate is
 * shut. */
typedef struct {
    pal_socket_t fd;
    int is_data;
} gated_lane_t;

static int g_gate_shut = 0;       /* under g_mutex */
static int g_gate_reached = 0;    /* a write of the data lane stopped at the shut gate */
static int g_gate_freed = 0;      /* the lanes' sessions freed: the link calls no operation any more */

static long gated_read(void* tls, void* buf, size_t cap) {
    gated_lane_t* ln = (gated_lane_t*)tls;
    if (pal_socket_wait(ln->fd, 0, 0) == 0) return -2;   /* non-blocking under TLS */
    return pal_socket_recv(ln->fd, buf, cap);
}

static long gated_write(void* tls, const void* buf, size_t len) {
    gated_lane_t* ln = (gated_lane_t*)tls;
    if (ln->is_data) {
        uint64_t until = pal_time_monotonic_ns() + 5000000000u;
        pal_mutex_lock(g_mutex);
        if (g_gate_shut) {
            g_gate_reached = 1;
            pal_cond_broadcast(g_cond);
        }
        while (g_gate_shut) {
            if (!pal_cond_timedwait(g_cond, g_mutex, until)) break;
        }
        pal_mutex_unlock(g_mutex);
    }
    if (pal_socket_wait(ln->fd, 1, 0) == 0) return -2;
    return pal_socket_send(ln->fd, buf, len);
}

static int gated_pending(void* tls) {
    (void)tls;
    return 0;
}

static int gated_peer(void* tls, uint8_t out[32]) {
    (void)tls;
    memset(out, 0x5A, 32);   /* the same certificate on both lanes */
    return 1;
}

static kqvm_link_node_check_t gated_peer_node(void* tls, const char* node) {
    (void)tls;
    (void)node;
    return KQVM_LINK_NODE_NAMED;
}

static void gated_free(void* tls) {
    (void)tls;
    pal_mutex_lock(g_mutex);
    g_gate_freed++;
    pal_cond_broadcast(g_cond);
    pal_mutex_unlock(g_mutex);
}

static const kqvm_link_tls_ops_t g_gated_ops = {gated_read, gated_write, gated_pending,
                                                gated_peer, gated_peer_node, gated_free};

static void gate_set(int shut) {
    pal_mutex_lock(g_mutex);
    g_gate_shut = shut;
    g_gate_reached = 0;
    pal_cond_broadcast(g_cond);
    pal_mutex_unlock(g_mutex);
}

/* A link as open_link's, its data writer held by gate_set(1). */
static uint64_t open_gated_link(pairs_t* p) {
    static gated_lane_t control, data;
    pairs_open(p);
    peer_t q;
    peer_init(&q, p, "node-b");
    control.fd = p->control[0];
    control.is_data = 0;
    data.fd = p->data[0];
    data.is_data = 1;
    kqvm_link_set_tls_ops(&g_gated_ops);
    pal_thread_t* t = pal_thread_create(peer_run, &q);
    kqvm_link_conn_t c = {p->control[0], &control};
    kqvm_link_conn_t d = {p->data[0], &data};
    int status = -1;
    char reason[KQVM_LINK_REASON_MAX];
    uint64_t h = kqvm_link_open("node-b", c, d, reason, sizeof reason, &status);
    pal_thread_join(t);
    CHECK(h != 0 && status == KQVM_LINK_OK, "the link opens: %s", reason);
    reset_seen();
    CHECK(kqvm_link_watch(h, on_lost, NULL), "watched");
    return h;
}

static void test_interleaving(void) {
    printf("the data lane going out: a small frame between a large one's chunks\n");
    pairs_t p;
    uint64_t h = open_gated_link(&p);
    uint64_t number = 0;
    uint8_t b[KQVM_LINK_MAX_FRAME];
    size_t n = 0;
    /* the small one goes between the chunks of the large one: posted while the writer is held in
     * the first of them, where the writer then finds it */
    gate_set(1);
    CHECK(post(h, "large", 150000, &number) == KQVM_LINK_POST_QUEUED && number == 1, "the large one queued");
    CHECK(wait_for(&g_gate_reached, 1), "the writer is writing the large one");
    CHECK(post(h, "small", 5, &number) == KQVM_LINK_POST_QUEUED && number == 2, "the small one queued");
    gate_set(0);
    uint8_t kinds[8];
    uint64_t numbers[8];
    int count = 0;
    size_t large_bytes = 0;
    while (count < 8) {
        n = read_frame(p.data[1], b, sizeof b);
        if (n == 0) break;
        kinds[count] = b[4];
        numbers[count] = u64_at(b + 5);
        count++;
        if (b[4] == KQVM_FRAME_CHUNK) {
            kqvm_frame_chunk_t c;
            CHECK(kqvm_frame_read_chunk(b + 5, n - 5, &c) == KQVM_FRAME_OK, "a chunk");
            large_bytes += c.len;
            if (c.last) break;
        }
    }
    CHECK(count == 4 && kinds[0] == KQVM_FRAME_CHUNK && numbers[0] == 1 && kinds[1] == KQVM_FRAME_MESSAGE &&
          numbers[1] == 2 && kinds[2] == KQVM_FRAME_CHUNK && kinds[3] == KQVM_FRAME_CHUNK,
          "a chunk of the large one, the small one, the large one's other chunks (%d frames)", count);
    CHECK(large_bytes == 8 + 150000, "the large one's content, all of it: %zu", large_bytes);
    CHECK(wait_queued(h, 2), "both kept");
    send_ack(p.control[1], 2);
    CHECK(wait_queued(h, 0), "both off the queue at the ACK of the greater");
    closer_t cl;
    close_answered(h, &p, &cl);
    pairs_close_peer(&p);
    /* no TLS operations again, as before this test: once the link's threads are done with them */
    CHECK(wait_for(&g_gate_freed, 2), "both sessions freed");
    kqvm_link_set_tls_ops(NULL);
}

/* A peer silent past the delay loses its link; one that writes a HEARTBEAT keeps it; the link's
 * own HEARTBEAT comes when its control lane is quiet. */
static void test_liveness(void) {
    printf("liveness: the heartbeat and a silent peer\n");
    kqvm_link_set_heartbeat(100, 600);
    pairs_t p;
    uint64_t h = open_link(&p);
    uint8_t b[64];
    uint64_t t0 = pal_time_monotonic_ns();
    size_t n = read_frame(p.control[1], b, sizeof b);
    uint64_t waited_ms = (pal_time_monotonic_ns() - t0) / 1000000u;
    CHECK(n == 5 && b[4] == KQVM_FRAME_HEARTBEAT, "a HEARTBEAT on the quiet control lane: %zu bytes, kind %u", n,
          (unsigned)b[4]);
    CHECK(waited_ms < 500, "within the heartbeat: %llu ms", (unsigned long long)waited_ms);
    /* the peer's heartbeats keep the link open past the delay */
    for (int i = 0; i < 10; i++) {
        frame(p.control[1], KQVM_FRAME_HEARTBEAT, "");
        pal_sleep_ms(100);
    }
    CHECK(g_lost_count == 0 && kqvm_link_is_open(h), "open past the delay while the peer beats");
    CHECK(g_frames == 0, "a HEARTBEAT is given to no handler: %d", g_frames);
    /* then silent: lost */
    char reason[KQVM_LINK_REASON_MAX];
    CHECK(wait_for(&g_lost_count, 1), "a silent peer: lost");
    CHECK(g_lost_status == KQVM_LINK_LOST, "lost, status %d", g_lost_status);
    CHECK(kqvm_link_reason(h, reason, sizeof reason) && strcmp(reason, "the peer is silent for 600 ms") == 0, "why: %s",
          reason);
    pairs_close_peer(&p);
    kqvm_link_set_heartbeat(0, 0);
}

/* The shutdown: a link still open is closed and its watcher is not told, then or when its peer
 * closes; a frame handler that was running is waited for, and none runs after; no link opens
 * after it. Run last: the links stay shut down. */
static void test_shutdown(void) {
    printf("the shutdown waits for a handler, tells nobody, and no link opens after it\n");
    pairs_t p;
    uint64_t h = open_link(&p);
    /* a frame whose handler takes 300 ms: the shutdown comes while it runs */
    pal_mutex_lock(g_mutex);
    g_slow_ms = 300;
    pal_mutex_unlock(g_mutex);
    send_data(p.data[1], 1, "slow");
    CHECK(wait_for(&g_frames, 1), "the handler began");
    uint64_t began = pal_time_monotonic_ns();
    kqvm_link_shutdown();
    uint64_t took_ms = (pal_time_monotonic_ns() - began) / 1000000u;
    pal_mutex_lock(g_mutex);
    int done = g_frames_done;
    g_slow_ms = 0;
    pal_mutex_unlock(g_mutex);
    CHECK(done == 1, "the shutdown returned after the handler: %d done, %llu ms", done, (unsigned long long)took_ms);
    CHECK(!kqvm_link_is_open(h), "closed by the shutdown");
    CHECK(kqvm_link_status(h) == KQVM_LINK_CLOSED, "status closed");
    /* what the peer still sends, and its close, reach nobody */
    send_data(p.data[1], 2, "late");
    pairs_close_peer(&p);
    pal_sleep_ms(200);
    pal_mutex_lock(g_mutex);
    int lost = g_lost_count, frames = g_frames;
    done = g_frames_done;
    pal_mutex_unlock(g_mutex);
    CHECK(lost == 0, "the watcher is not told: %d", lost);
    CHECK(frames == 1 && done == 1, "no handler runs after the shutdown: %d begun, %d done", frames, done);

    pairs_open(&p);
    peer_t q;
    peer_init(&q, &p, "node-b");
    int status = -1;
    char reason[KQVM_LINK_REASON_MAX];
    uint64_t again = open_with(&q, "node-b", &status, reason, sizeof reason);
    CHECK(again == 0, "no link opens after the shutdown");
    CHECK(strcmp(reason, "the process is ending") == 0, "why: '%s'", reason);
    pairs_close_peer(&p);
    kqvm_link_shutdown();   /* a second one does nothing more */
}

int main(void) {
    pal_runtime_init();   /* SIGPIPE ignored, as in kqvm: a write to a closed peer fails */
    pal_net_init();
    g_mutex = pal_mutex_create();
    g_cond = pal_cond_create();
    kqvm_link_set_node("node-a");
    kqvm_link_set_frame_handler(on_frame, NULL);
    test_handshake();
    test_refusals();
    test_frames_and_losses();
#ifndef _WIN32
    test_write_after_close();
#endif
    test_coming_in();
    test_going_out();
    test_interleaving();
    test_liveness();
    test_shutdown();
    if (failures == 0) {
        printf("PASS\n");
        return 0;
    }
    printf("FAIL (%d)\n", failures);
    return 1;
}
