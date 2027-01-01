/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* A link to another node (Actor Mesh annex A.9): two connections, the control lane and the data
 * lane, handed to the VM already connected (`net.link`'s `adopt` and `adopt_local`). The VM
 * makes the handshake on each, then holds them: a thread reads each lane, writers share a lock
 * per lane. One connection lost, the link lost: the other is shut at once, and whoever watches
 * the link is told, once.
 *
 * A lane runs over a plain socket, or over a TLS session `net.tls` opened and gave away; the TLS
 * calls come from the functions net.tls registers (kqvm_link_set_tls_ops), so this file does not
 * depend on OpenSSL. Handles are 1-based and never reused, as the natives' tables. */
#ifndef KQVM_LINK_H
#define KQVM_LINK_H

#include <stddef.h>
#include <stdint.h>

#include "kqvm/frame.h"
#include "kqvm/pal.h"

#define KQVM_LINK_MAX_FRAME (KQVM_FRAME_CHUNK_SIZE + 4096u)  /* the longest frame this VM accepts */
#define KQVM_LINK_PAIR_TIMEOUT_MS 10000u                    /* a handshake not done by then: refused */
#define KQVM_LINK_NODE_MAX 255u                             /* the longest node identity */
#define KQVM_LINK_REASON_MAX 256u
#define KQVM_LINK_USER_MAX 255u                             /* the longest user of the system a link proves (a SID's text, 184 at most) */
#define KQVM_LINK_NAME_MAX 255u                             /* the longest package or namespace of a caller */

/* One lane's connection: a socket, and the TLS session over it (NULL for none). */
typedef struct {
    pal_socket_t fd;
    void* tls;
} kqvm_link_conn_t;

/* What a TLS lane needs, given by net.tls. `read` and `write` return a byte count, 0 at the end
 * of the stream, -1 on a failure, -2 when nothing could be done without waiting (the socket is
 * non-blocking under TLS). `pending` is the count of bytes already decrypted. `peer` writes the
 * SHA-256 of the peer's certificate (0 when it showed none). `peer_node` says whether the peer's
 * certificate names `node` as Actor Mesh writes a node's identity in it (7.6 r. 18): a SAN URI
 * `spiffe://<domain>/node/<node>`, the domain that of this side's own certificate --
 * KQVM_LINK_NODE_NAMED, or why not. */
typedef enum {
    KQVM_LINK_NODE_NAMED = 1,
    KQVM_LINK_NODE_NOT_NAMED = 0,     /* the peer's certificate names another node, or none */
    KQVM_LINK_NODE_NO_DOMAIN = -1     /* this side's certificate names no node: no domain to match */
} kqvm_link_node_check_t;

typedef struct {
    long (*read)(void* tls, void* buf, size_t cap);
    long (*write)(void* tls, const void* buf, size_t len);
    int (*pending)(void* tls);
    int (*peer)(void* tls, uint8_t out[32]);
    kqvm_link_node_check_t (*peer_node)(void* tls, const char* node);
    void (*free)(void* tls);
} kqvm_link_tls_ops_t;

void kqvm_link_set_tls_ops(const kqvm_link_tls_ops_t* ops);

/* A connection closed (its TLS session freed first), when it is given to no link. */
void kqvm_link_conn_drop(kqvm_link_conn_t* c);

/* Why a link was refused or lost: the code `net.link` gives (LinkException, `lost`). */
typedef enum {
    KQVM_LINK_OK = 0,
    KQVM_LINK_REFUSED = 1,       /* the handshake failed: another node, version, lane or link */
    KQVM_LINK_LOST = 2,          /* a connection failed or was closed */
    KQVM_LINK_CLOSED = 3,        /* `close` here, or CLOSE from the peer */
    KQVM_LINK_UNAVAILABLE = 4    /* not a node: no identity, not `kqvm --host` */
} kqvm_link_status_t;

/* What the link's readers do with a frame: `body` is its content, after its head; valid only for
 * the call. Called on a reader's thread: a MESSAGE or a REPLY whole and in the order of its number
 * on the data lane's, a NOT-HERE, a CANCEL or a REFUSAL on the control lane's (ACK, CHUNK and
 * CLOSE are the link's own). */
typedef void (*kqvm_link_frame_fn)(uint64_t link, int lane, uint8_t kind, const uint8_t* body, size_t len,
                                  void* arg);
/* The link `link` was lost, `status` why (KQVM_LINK_LOST or KQVM_LINK_CLOSED). Called once, on the
 * thread that saw it. */
typedef void (*kqvm_link_lost_fn)(uint64_t link, int status, void* arg);

/* This node's identity, which its handshakes give (`kqvm --node`); NULL or "" for none. */
void kqvm_link_set_node(const char* node);
const char* kqvm_link_node(void);

/* What kqvm_link_participate says. */
enum {
    KQVM_LINK_PARTICIPATE_OK = 0,
    KQVM_LINK_PARTICIPATE_AGAIN = 1,       /* the program is a participant already */
    KQVM_LINK_PARTICIPATE_OTHER_NAME = 2,  /* `kqvm --node` gave it another identity */
    KQVM_LINK_PARTICIPATE_INVALID = 3      /* the name is empty, holds U+001F or is longer than KQVM_LINK_NODE_MAX */
};
/* Makes of this program a participant (`net.link.participate`): it holds links under the identity
 * `name` as a node does, without `kqvm --host`. Once: a second call is refused, and so is a name
 * other than the one `kqvm --node` gave. Safe from any thread. */
int kqvm_link_participate(const char* name);
/* Whether this program is a participant. */
int kqvm_link_is_participant(void);

/* What this program writes as the package and the namespace of its messages' caller
 * (`net.link.identity`): once, KQVM_LINK_PARTICIPATE_OK, else _AGAIN for a second call, _INVALID for
 * a part longer than KQVM_LINK_NAME_MAX or holding U+001F. Safe from any thread. */
int kqvm_link_set_identity(const char* package, const char* namespace_);
/* What it gave; "" before. */
const char* kqvm_link_package(void);
const char* kqvm_link_namespace(void);

/* The handshake on both lanes with the node `peer`, then the link held: its handle, or 0 with why
 * in `reason` (`cap` bytes) and *status. The connections are the link's from this call on, even
 * when it is refused (then closed). Blocks for the handshake, KQVM_LINK_PAIR_TIMEOUT_MS at most. */
uint64_t kqvm_link_open(const char* peer, kqvm_link_conn_t control, kqvm_link_conn_t data, char* reason, size_t cap,
                       int* status);

/* The frames read are given to `on_frame`; set before the readers deliver anything they read. */
void kqvm_link_set_frame_handler(kqvm_link_frame_fn on_frame, void* arg);
/* Who is told of every link lost, after its watcher (the calls waiting on it): set once, before any
 * link is lost. */
void kqvm_link_set_lost_handler(kqvm_link_lost_fn on_lost, void* arg);

/* Who is told the link is lost: called at once when it is lost already. 0 for an unknown link, or
 * one watched already. */
int kqvm_link_watch(uint64_t link, kqvm_link_lost_fn on_lost, void* arg);

/* The actor running on `cpu` told when the link is lost: its method `__on_link_lost(status : int32)`
 * posted (rt_link.c). Called on that actor's own thread. 1, or 0 (no such method, or watched). */
struct kqvm_cpu;
int kqvm_link_watch_by_actor(struct kqvm_cpu* cpu, uint64_t link);

/* A link refused before it was held, kept so that its handle says why: its handle (0 when
 * nothing can be kept). */
uint64_t kqvm_link_refused(const char* peer, int status, const char* reason);

/* KQVM_LINK_OK while the link is open, else why it is not (kqvm_link_status_t). */
int kqvm_link_status(uint64_t link);

/* Whether the link is open; its peer's identity copied into `peer` (`cap` bytes). */
int kqvm_link_is_open(uint64_t link);
int kqvm_link_peer(uint64_t link, char* peer, size_t cap);
/* The user of the system the link proved its peer runs as, copied into `user` (`cap` bytes): a local
 * link's; "" under TLS, where the certificate proves the node and no user. 0 for an unknown link. */
int kqvm_link_peer_user(uint64_t link, char* user, size_t cap);
/* The open link to the node `peer` (the latest open one when there are several); 0 for none. */
uint64_t kqvm_link_to(const char* peer);
/* Why it was lost ("" while it is open). */
int kqvm_link_reason(uint64_t link, char* reason, size_t cap);

/* The frame `bytes` (its head included) written on the lane its kind belongs to, whole; 0 when the
 * link is not open or the write failed (the link is lost then). For the control lane: a frame of
 * the data lane goes by kqvm_link_post. */
int kqvm_link_send(uint64_t link, const uint8_t* bytes, size_t len);

/* ---- The data lane's frames (A.9 r. 17, 25 to 28, 33, 34) ------------------------------------

   A MESSAGE or a REPLY goes out by kqvm_link_post: the link numbers it (from 1, its first field),
   queues it, and its writer thread writes it -- whole, or past KQVM_FRAME_CHUNK_SIZE in CHUNKs,
   one at a time in turn with the other frames queued, so that a large frame does not hold back
   the small ones on the wire. It stays queued until the peer's ACK names its number or a greater
   one. The queue is bounded in bytes: a frame that finds it full is refused at once, nothing sent.

   Coming in, a frame is given to the frame handler whole -- its CHUNKs put together -- and in the
   order of its number; then the greatest number given out is acknowledged on the control lane. A
   frame past KQVM_LINK_MESSAGE_MAX is not read to its end: it is refused (REFUSAL, reason 5), its
   number counted as given out. */

#define KQVM_LINK_QUEUE_DEFAULT (8u * 1024u * 1024u)   /* the bound of a link's queue, in bytes */
#define KQVM_LINK_MESSAGE_MAX (1024u * 1024u)          /* the largest message, its head included */

/* What kqvm_link_post did. */
typedef enum {
    KQVM_LINK_POST_NOT_OPEN = 0,  /* the link is lost, closed or closing: nothing sent */
    KQVM_LINK_POST_QUEUED = 1,
    KQVM_LINK_POST_SATURATED = 2, /* the queue is full: nothing sent */
    KQVM_LINK_POST_INVALID = 3    /* not a MESSAGE or a REPLY, or too large */
} kqvm_link_post_t;

/* The MESSAGE or REPLY `frame` (`len` bytes, its head included; malloc'd, the link's from this call
 * on, whatever it gives) queued on the data lane; its number in *number (may be NULL). */
int kqvm_link_post(uint64_t link, uint8_t* frame, size_t len, uint64_t* number);

/* The bound of the queues of the links opened after it (KQVM_LINK_QUEUE_DEFAULT until set). */
void kqvm_link_set_queue_limit(size_t bytes);
/* That bound, as it is now: what the calls held for a node are bounded by too (remote.h). */
size_t kqvm_link_queue_limit(void);

/* The liveness of the links: a HEARTBEAT is written on the control lane when nothing was written
 * there for `heartbeat_ms`, and a link whose control lane read nothing for `silent_ms` is lost --
 * "the peer is silent for ...". 0 and 0, the default: neither (the VM sets them from runtime.toml,
 * [membership] heartbeat and retired_after). Read by each link's control reader as it waits. */
void kqvm_link_set_heartbeat(uint32_t heartbeat_ms, uint32_t silent_ms);

/* What the link's queue holds: its bytes and its frames, written or not, not yet acknowledged. */
int kqvm_link_queued(uint64_t link, size_t* bytes, size_t* frames);

/* The greatest number of a frame of `link`'s data lane its peer acknowledged: that frame and every
 * one before it were given out there, and what the peer answered them at once on the control lane
 * (a NOT-HERE, a REFUSAL) was read here before the ACK. 0 for none, or an unknown link. */
uint64_t kqvm_link_acked(uint64_t link);

/* CLOSE written on the control lane, then both connections shut: the link is lost, KQVM_LINK_CLOSED. */
void kqvm_link_close(uint64_t link);

/* Every link closed and its threads ended, at the end of the process: it returns when the last of
 * them ended, with no limit of time -- a handler that was running is waited for until it returns.
 * No watcher (kqvm_link_watch) and no handler (kqvm_link_set_frame_handler,
 * kqvm_link_set_lost_handler) is called once it returned, and no link opens any more
 * (kqvm_link_open refuses, "the process is ending"). The threads of a link call them: it is called
 * while what they reach -- the actors, their registry and their schedulers -- is still there, and
 * from no handler. A second call does nothing more. */
void kqvm_link_shutdown(void);

/* What the links of this process did since it started (lang.vm.metrics): the MESSAGEs and REPLYs
 * queued on a data lane, and those given out whole to the frame handler; the REFUSALs written,
 * by their reason (`refused[r - 1]` for KQVM_REFUSED_RIGHT .. KQVM_REFUSED_FROZEN_FULL); the links
 * held (both handshakes done) and those lost or closed, each once. */
typedef struct {
    uint64_t sent;
    uint64_t received;
    uint64_t refused[KQVM_REFUSED_FROZEN_FULL];
    uint64_t opened;
    uint64_t lost;
} kqvm_link_counts_t;

void kqvm_link_counts(kqvm_link_counts_t* out);

#endif
