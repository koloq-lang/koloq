/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* rt_remote.c -- a call between two nodes (remote.h): MESSAGE written for a call through a proxy,
 * read for an actor of this node, REPLY written for its answer and read for the call that waits.
 *
 * The frames come on the links' reader threads, which hold no CPU: what a frame carries is read in
 * a transit heap typed by the program's types (kqvm_value_transfer_blank), and handed to the actor
 * or to the waiter as a value in transit, as a message of this process hands its arguments. The
 * tables -- the identities bound, the calls waiting, the sequences -- are under one mutex. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "blake3.h"
#include "kqvm/actor.h"
#include "kqvm/actor_glue.h"
#include "kqvm/call_context.h"
#include "kqvm/cpu.h"
#include "kqvm/determinism.h"
#include "kqvm/frame.h"
#include "kqvm/frozen.h"
#include "kqvm/link.h"
#include "kqvm/native.h"
#include "kqvm/remote.h"
#include "kqvm/vm.h"
#include "runtime_internal.h"

#define KQVM_REMOTE_NAME_MAX 512u
#define KQVM_REMOTE_CALLER_ACTOR 1u     /* mesh.CallerKind */
#define KQVM_REMOTE_CALLER_PROGRAM 2u
#define KQVM_REMOTE_CALLER_RUNTIME 5u

/* An actor of this node known by its identity. */
typedef struct kqvm_remote_binding {
    char* url;
    uint64_t epoch;
    uint64_t since;              /* the epoch its incarnation began at (3.1 r. 15 bis) */
    uint64_t actor_id;
    struct kqvm_remote_binding* next;
} kqvm_remote_binding_t;

/* An identity whose actor left this node, and the node that has it now (net.link.moved): what a
 * NOT-HERE for it names, as a node reads its placement (4.8 r. 13 bis). */
typedef struct kqvm_remote_moved {
    char* url;
    char* node;
    struct kqvm_remote_moved* next;
} kqvm_remote_moved_t;

/* A call gone out that waits for its reply: its correlation (the MESSAGE carries it), its link and
 * the number of its frame there, which a REFUSAL or a NOT-HERE names. */
typedef struct kqvm_remote_call {
    uint64_t correlation;
    uint64_t link;
    uint64_t frame;
    char* target;                /* the actor's identity, for the exceptions */
    uint64_t proxy;              /* the proxy it went through, which a NOT-HERE moves */
    uint8_t* bytes;              /* its MESSAGE as written, sent again after a NOT-HERE (malloc'd) */
    size_t len;
    uint8_t redirects;           /* how many NOT-HEREs moved it already */
    kqvm_type_id_t result;       /* the result's type the method declares, which its REPLY is read as; 0 for none */
    char call_id[KQVM_CALL_ID_HEX + 1];   /* its call id, which its CANCEL names */
    uint64_t order;              /* its rank among the calls written here: the order the held ones keep */
    uint64_t written_ns;         /* when its MESSAGE was written: what its delay is counted from */
    uint64_t epoch;              /* the epoch its MESSAGE names its actor at */
    struct kqvm_remote_call* next;
} kqvm_remote_call_t;

/* The calls held for an actor's identity, whose holder was told (net.link's Holder): those that
 * could not leave -- no link open to the node -- or that its node answered NOT-HERE with no node to
 * follow, in the order they were written, those without a reply too (`correlation` 0). From the
 * first one held, through the proxy a holder marked, until kqvm_remote_deliver or kqvm_remote_fail,
 * every call to the identity joins them, whatever proxy it goes by: they share their sender's
 * sequence (seq_next_locked), and one that left before them would make them come late. */
typedef struct kqvm_remote_hold {
    uint64_t proxy;              /* the proxy of the first call held */
    uint64_t holder;             /* the actor told of it, which says what becomes of its calls */
    char* url;
    char* node;                  /* the node the proxy went to ("" for none) */
    kqvm_remote_call_t* calls;   /* by `order` */
    size_t bytes;                /* of their MESSAGEs */
    uint64_t* moved;             /* the other proxies whose calls left by a deliver, repointed when the last one has */
    size_t moved_count;
    struct kqvm_remote_hold* next;
} kqvm_remote_hold_t;

/* What a holder is told once per identity held, kept until it read it (kqvm_remote_notice_take). */
typedef struct kqvm_remote_notice {
    uint64_t id;
    uint64_t holder;             /* the actor it is for */
    char* url;
    uint64_t epoch;
    char* node;
    struct kqvm_remote_notice* next;
} kqvm_remote_notice_t;

/* An actor told of the identities held: its method `__on_held(notice : int64)`, found on its own
 * thread when it first marks a reference. */
typedef struct kqvm_remote_holder {
    uint64_t actor;
    uint64_t target;
    struct kqvm_remote_holder* next;
} kqvm_remote_holder_t;

/* The sequence of a pair: going out, a sender and the identity of an actor of another node, the
 * next number; coming in, a link, a sender's identity and epoch, and an actor of this node, the
 * last number taken. */
typedef struct kqvm_remote_seq {
    uint64_t a, b;               /* out: sender, 0; in: link, actor */
    char* sender;                /* out: the actor's identity; in: the sender's ("" without one) */
    uint64_t epoch;              /* in: the sender's epoch */
    uint64_t number;
    struct kqvm_remote_seq* next;
} kqvm_remote_seq_t;

/* A call from another node that its caller may cancel: the link and the call id it came with, and
 * the token of its message (a reference held); or, `token` NULL, a cancellation that came before
 * its message, kept until `keep_until_ns` (A.9 r. 35). */
typedef struct kqvm_remote_cancel {
    uint64_t link;
    char* call_id;
    kqvm_cancel_token_t* token;
    uint64_t keep_until_ns;
    struct kqvm_remote_cancel* next;
} kqvm_remote_cancel_t;

/* How long, and how many, cancellations that came before their message are kept: the caller's
 * delay is not known before the message comes. */
#define KQVM_REMOTE_EARLY_CANCEL_MS 60000u
#define KQVM_REMOTE_EARLY_CANCEL_MAX 1024u

/* How many NOT-HEREs may move one call to another node before it fails (a loop of moves ends). */
#define KQVM_REMOTE_REDIRECTS_MAX 4u

static pal_mutex_t* g_mutex = NULL;
static kqvm_actor_registry_t* g_reg = NULL;
static const kqvm_rtti_table_t* g_rtti = NULL;
static const kqvm_globals_t* g_globals = NULL;
static kqvm_remote_binding_t* g_bindings = NULL;
static kqvm_remote_moved_t* g_moved = NULL;
static kqvm_remote_call_t* g_calls = NULL;
static kqvm_remote_call_t* g_quiet = NULL;   /* the calls without a reply kept for a NOT-HERE */
static kqvm_remote_seq_t* g_out_seqs = NULL;
static kqvm_remote_seq_t* g_in_seqs = NULL;
static uint64_t g_late = 0;
static uint64_t g_expired = 0;
static kqvm_remote_cancel_t* g_cancels = NULL;
static uint32_t g_early_cancels = 0;
static kqvm_remote_hold_t* g_holds = NULL;
static kqvm_remote_notice_t* g_notices = NULL;
static kqvm_remote_holder_t* g_holders = NULL;
static uint64_t g_next_notice = 0;
static uint64_t g_order = 0;     /* the calls written, counted */
static uint32_t g_marked = 0;    /* the references marked as held, counted: 0, nothing of it is looked at */
static uint32_t g_chained = 0;   /* the actors whose message from another node came with a chain */
static pal_mutex_t* g_member_mutex = NULL;   /* the absent nodes (Nodes declared lost, below) */
static pal_cond_t* g_member_cond = NULL;     /* a node absent, or the end */
static pal_thread_t* g_member_thread = NULL;
static struct kqvm_remote_absent* g_absent = NULL;
static int g_member_stop = 0;

static void remote_on_frame(uint64_t link, int lane, uint8_t kind, const uint8_t* body, size_t len, void* arg);
static void remote_on_lost(uint64_t link, int status, void* arg);
static void member_absent(const char* node, const char* cause);
static void write_control(uint64_t link, kqvm_frame_buf_t* b);
static void on_message_in(uint64_t link, const uint8_t* body, size_t len, int* full);

/* ---- The loopback: this node's link to itself -------------------------------------------------- */

/* A frame posted to KQVM_REMOTE_LOOPBACK is kept in the order it came, and read by a thread of its
 * own as a link's reader reads one of a peer: the calls a holder delivers to an actor of this node
 * (kqvm_remote_deliver_local) are answered by it, and the calls made after them through the same
 * references reach the actor by it. Its frames are numbered as a link numbers them. */
typedef struct loop_frame {
    uint8_t* bytes;              /* the frame, its head included */
    size_t len;
    struct loop_frame* next;
} loop_frame_t;

static pal_mutex_t* g_loop_mutex = NULL;
static pal_cond_t* g_loop_cond = NULL;
static loop_frame_t* g_loop_head = NULL;
static loop_frame_t* g_loop_tail = NULL;
static size_t g_loop_bytes = 0;
static uint64_t g_loop_next = 1;   /* the number of the next frame */
static pal_thread_t* g_loop_thread = NULL;
static int g_loop_stop = 0;
static size_t g_held_limit = 0;    /* kqvm_remote_set_held_limit: 0, the bound of a link's queue */

int kqvm_remote_link_open(uint64_t link) {
    return link == KQVM_REMOTE_LOOPBACK || kqvm_link_is_open(link);
}

/* Read by any actor and set by any other: relaxed atomics, a volatile access under MSVC. */
#if defined(_MSC_VER)
#define HELD_LIMIT_GET() (*(volatile const size_t*)&g_held_limit)
#define HELD_LIMIT_SET(v) ((void)(*(volatile size_t*)&g_held_limit = (size_t)(v)))
#else
#define HELD_LIMIT_GET() __atomic_load_n(&g_held_limit, __ATOMIC_RELAXED)
#define HELD_LIMIT_SET(v) __atomic_store_n(&g_held_limit, (size_t)(v), __ATOMIC_RELAXED)
#endif

size_t kqvm_remote_held_limit(void) {
    size_t set = HELD_LIMIT_GET();
    return set != 0 ? set : kqvm_link_queue_limit();
}

void kqvm_remote_set_held_limit(size_t bytes) {
    HELD_LIMIT_SET(bytes);
}

static int link_peer_of(uint64_t link, char* peer, size_t cap) {
    if (link == KQVM_REMOTE_LOOPBACK) {
        snprintf(peer, cap, "%s", kqvm_link_node());
        return 1;
    }
    return kqvm_link_peer(link, peer, cap);
}

static int link_peer_user_of(uint64_t link, char* user, size_t cap) {
    if (link == KQVM_REMOTE_LOOPBACK) {
        if (cap > 0) user[0] = '\0';   /* no user proved: a node does not prove itself to itself */
        return 1;
    }
    return kqvm_link_peer_user(link, user, cap);
}

static uint64_t link_acked_of(uint64_t link) {
    return link == KQVM_REMOTE_LOOPBACK ? UINT64_MAX : kqvm_link_acked(link);   /* read as it is posted */
}

static void loop_run(void* arg) {
    (void)arg;
    pal_mutex_lock(g_loop_mutex);
    for (;;) {
        while (g_loop_head == NULL && !g_loop_stop) pal_cond_wait(g_loop_cond, g_loop_mutex);
        if (g_loop_head == NULL) break;   /* stopped, and nothing left to read */
        loop_frame_t* f = g_loop_head;
        g_loop_head = f->next;
        if (g_loop_head == NULL) g_loop_tail = NULL;
        g_loop_bytes -= f->len;
        pal_mutex_unlock(g_loop_mutex);
        if (f->len >= 5) remote_on_frame(KQVM_REMOTE_LOOPBACK, 0, f->bytes[4], f->bytes + 5, f->len - 5, NULL);
        free(f->bytes);
        free(f);
        pal_mutex_lock(g_loop_mutex);
    }
    pal_mutex_unlock(g_loop_mutex);
}

/* `frame` (malloc'd, the loopback's from this call on) queued; `number_it` when it is numbered as a
 * link numbers a MESSAGE or a REPLY. Its number in *number (may be NULL). */
static int loop_post(uint8_t* frame, size_t len, int number_it, uint64_t* number) {
    loop_frame_t* f = (loop_frame_t*)calloc(1, sizeof *f);
    if (f == NULL || g_loop_mutex == NULL) {
        free(f);
        free(frame);
        return KQVM_LINK_POST_SATURATED;
    }
    pal_mutex_lock(g_loop_mutex);
    if (g_loop_stop) {
        pal_mutex_unlock(g_loop_mutex);
        free(f);
        free(frame);
        return KQVM_LINK_POST_NOT_OPEN;
    }
    if (g_loop_bytes + len > kqvm_link_queue_limit()) {
        pal_mutex_unlock(g_loop_mutex);
        free(f);
        free(frame);
        return KQVM_LINK_POST_SATURATED;
    }
    if (g_loop_thread == NULL) g_loop_thread = pal_thread_create(loop_run, NULL);
    if (g_loop_thread == NULL) {
        pal_mutex_unlock(g_loop_mutex);
        free(f);
        free(frame);
        return KQVM_LINK_POST_SATURATED;
    }
    uint64_t n = 0;
    if (number_it) {
        n = g_loop_next++;
        for (int i = 0; i < 8; i++) frame[5 + i] = (uint8_t)(n >> (8 * i));
    }
    f->bytes = frame;
    f->len = len;
    if (g_loop_tail != NULL) g_loop_tail->next = f; else g_loop_head = f;
    g_loop_tail = f;
    g_loop_bytes += len;
    pal_cond_signal(g_loop_cond);
    pal_mutex_unlock(g_loop_mutex);
    if (number != NULL) *number = n;
    return KQVM_LINK_POST_QUEUED;
}

/* kqvm_link_post, for the loopback too. */
static int link_post_to(uint64_t link, uint8_t* frame, size_t len, uint64_t* number) {
    if (link != KQVM_REMOTE_LOOPBACK) return kqvm_link_post(link, frame, len, number);
    if (frame == NULL || len < 13 || len > KQVM_LINK_MESSAGE_MAX ||
        (frame[4] != KQVM_FRAME_MESSAGE && frame[4] != KQVM_FRAME_REPLY)) {
        free(frame);
        return KQVM_LINK_POST_INVALID;
    }
    return loop_post(frame, len, 1, number);
}

/* kqvm_link_send, for the loopback too: a frame of the control lane, kept as it is. */
static int link_send_to(uint64_t link, const uint8_t* bytes, size_t len) {
    if (link != KQVM_REMOTE_LOOPBACK) return kqvm_link_send(link, bytes, len);
    if (len < 5) return 0;
    uint8_t* copy = (uint8_t*)malloc(len);
    if (copy == NULL) return 0;
    memcpy(copy, bytes, len);
    return loop_post(copy, len, 0, NULL) == KQVM_LINK_POST_QUEUED;
}

void kqvm_remote_start(kqvm_cpu_t* cpu) {
    /* the first call is the VM's, on the thread that adopts the first link */
    if (g_mutex != NULL || cpu == NULL || cpu->actor_registry == NULL) return;
    g_mutex = pal_mutex_create();
    g_reg = cpu->actor_registry;
    g_rtti = cpu->rtti;
    g_globals = cpu->mem->globals;
    kqvm_link_set_frame_handler(remote_on_frame, NULL);
    kqvm_link_set_lost_handler(remote_on_lost, NULL);
    g_member_mutex = pal_mutex_create();
    g_member_cond = pal_cond_create();
    g_loop_mutex = pal_mutex_create();
    g_loop_cond = pal_cond_create();
}

uint64_t kqvm_remote_late_dropped(void) {
    if (g_mutex == NULL) return 0;
    pal_mutex_lock(g_mutex);
    uint64_t n = g_late;
    pal_mutex_unlock(g_mutex);
    return n;
}

uint64_t kqvm_remote_expired_dropped(void) {
    if (g_mutex == NULL) return 0;
    pal_mutex_lock(g_mutex);
    uint64_t n = g_expired;
    pal_mutex_unlock(g_mutex);
    return n;
}

void kqvm_remote_note_expired(void) {
    if (g_mutex == NULL) return;
    pal_mutex_lock(g_mutex);
    g_expired++;
    pal_mutex_unlock(g_mutex);
}

/* ---- The cancellations ------------------------------------------------------------------------ */

static void cancel_free(kqvm_remote_cancel_t* e) {
    if (e->token == NULL && g_early_cancels > 0) g_early_cancels--;
    kqvm_cancel_token_release(e->token);
    free(e->call_id);
    free(e);
}

/* Under g_mutex: the entries no longer needed taken out -- a message gone (its token held by the
 * table only), a cancellation kept past its time, or every entry of `link` when it is not 0. */
static void cancels_purge_locked(uint64_t now_ns, uint64_t link) {
    for (kqvm_remote_cancel_t** at = &g_cancels; *at != NULL;) {
        kqvm_remote_cancel_t* e = *at;
        int done = (link != 0 && e->link == link) ||
                   (e->token != NULL ? !kqvm_cancel_token_shared(e->token) : now_ns >= e->keep_until_ns);
        if (done) {
            *at = e->next;
            cancel_free(e);
        } else {
            at = &e->next;
        }
    }
}

/* Under g_mutex: the entry of `call_id` from `link`, taken out of the table; NULL for none. */
static kqvm_remote_cancel_t* cancel_take_locked(uint64_t link, const kqvm_frame_str_t* call_id) {
    for (kqvm_remote_cancel_t** at = &g_cancels; *at != NULL; at = &(*at)->next) {
        kqvm_remote_cancel_t* e = *at;
        if (e->link == link && strlen(e->call_id) == call_id->len &&
            memcmp(e->call_id, call_id->bytes, call_id->len) == 0) {
            *at = e->next;
            return e;
        }
    }
    return NULL;
}

/* Under g_mutex: `token` (a reference taken; NULL: a cancellation come first) kept under `call_id`
 * from `link`; 0 when out of memory or, for a cancellation, when as many are kept already. */
static int cancel_keep_locked(uint64_t link, const kqvm_frame_str_t* call_id, kqvm_cancel_token_t* token,
                              uint64_t keep_until_ns) {
    if (token == NULL && g_early_cancels >= KQVM_REMOTE_EARLY_CANCEL_MAX) return 0;
    kqvm_remote_cancel_t* e = (kqvm_remote_cancel_t*)calloc(1, sizeof *e);
    char* id = (char*)malloc(call_id->len + 1u);
    if (e == NULL || id == NULL) {
        free(e);
        free(id);
        return 0;
    }
    memcpy(id, call_id->bytes, call_id->len);
    id[call_id->len] = '\0';
    e->link = link;
    e->call_id = id;
    e->token = token;
    e->keep_until_ns = keep_until_ns;
    e->next = g_cancels;
    g_cancels = e;
    if (token == NULL) g_early_cancels++;
    return 1;
}

/* A CANCEL: the message of its call cancelled -- not run if it still waits, seen at its next
 * `await` if it runs; kept for its message when that has not come yet (A.9 r. 35). */
static void on_cancel(uint64_t link, const uint8_t* body, size_t len) {
    kqvm_frame_str_t call_id;
    if (kqvm_frame_read_cancel(body, len, &call_id) != KQVM_FRAME_OK) return;
    uint64_t now = kqvm_clock_monotonic_ns();
    pal_mutex_lock(g_mutex);
    cancels_purge_locked(now, 0);
    kqvm_remote_cancel_t* e = cancel_take_locked(link, &call_id);
    if (e == NULL) {
        (void)cancel_keep_locked(link, &call_id, NULL, now + (uint64_t)KQVM_REMOTE_EARLY_CANCEL_MS * 1000000u);
    } else if (e->token == NULL) {
        e->next = g_cancels;   /* a second one: the first is kept as it was */
        g_cancels = e;
    } else {
        (void)kqvm_cancel_token_cancel(e->token);
        cancel_free(e);
    }
    pal_mutex_unlock(g_mutex);
}

/* The note of `url` taken out of the list, or NULL; under g_mutex. */
static kqvm_remote_moved_t* moved_take_locked(const char* url) {
    for (kqvm_remote_moved_t** at = &g_moved; *at != NULL; at = &(*at)->next) {
        if (strcmp((*at)->url, url) == 0) {
            kqvm_remote_moved_t* m = *at;
            *at = m->next;
            return m;
        }
    }
    return NULL;
}

static void moved_free(kqvm_remote_moved_t* m) {
    if (m == NULL) return;
    free(m->url);
    free(m->node);
    free(m);
}

/* The node an identity of `len` bytes left for, into `node` (`cap` bytes): "" when none is noted;
 * under g_mutex. */
static void moved_node_locked(const char* url, size_t len, char* node, size_t cap) {
    node[0] = '\0';
    for (kqvm_remote_moved_t* m = g_moved; m != NULL; m = m->next) {
        if (strlen(m->url) == len && memcmp(m->url, url, len) == 0) {
            snprintf(node, cap, "%s", m->node);
            return;
        }
    }
}

int kqvm_remote_bind(kqvm_actor_registry_t* reg, uint64_t actor_id, const char* url, uint64_t epoch, uint64_t since) {
    (void)reg;
    if (g_mutex == NULL || url == NULL) return KQVM_REMOTE_BIND_FAILED;
    kqvm_remote_binding_t* b = (kqvm_remote_binding_t*)calloc(1, sizeof *b);
    char* u = strdup(url);
    if (b == NULL || u == NULL) {
        free(b);
        free(u);
        return KQVM_REMOTE_BIND_FAILED;
    }
    b->url = u;
    b->epoch = epoch;
    b->since = since;
    b->actor_id = actor_id;
    pal_mutex_lock(g_mutex);
    for (kqvm_remote_binding_t* o = g_bindings; o != NULL; o = o->next) {
        if (strcmp(o->url, url) == 0) {
            /* one actor to an identity (3.1 r. 16) */
            pal_mutex_unlock(g_mutex);
            free(b);
            free(u);
            return KQVM_REMOTE_BIND_TAKEN;
        }
    }
    b->next = g_bindings;
    g_bindings = b;
    kqvm_remote_moved_t* back = moved_take_locked(url);   /* the actor is here again */
    pal_mutex_unlock(g_mutex);
    moved_free(back);
    return KQVM_REMOTE_BIND_OK;
}

int kqvm_remote_unbind(const char* url) {
    if (g_mutex == NULL || url == NULL) return 0;
    kqvm_remote_binding_t* gone = NULL;
    pal_mutex_lock(g_mutex);
    for (kqvm_remote_binding_t** at = &g_bindings; *at != NULL; at = &(*at)->next) {
        if (strcmp((*at)->url, url) == 0) {
            gone = *at;
            *at = gone->next;
            break;
        }
    }
    pal_mutex_unlock(g_mutex);
    if (gone == NULL) return 0;
    free(gone->url);
    free(gone);
    return 1;
}

int kqvm_remote_moved(const char* url, const char* node) {
    if (g_mutex == NULL || url == NULL || node == NULL) return 0;
    kqvm_remote_moved_t* m = (kqvm_remote_moved_t*)calloc(1, sizeof *m);
    char* u = strdup(url);
    char* n = strdup(node);
    if (m == NULL || u == NULL || n == NULL) {
        free(m);
        free(u);
        free(n);
        return 0;
    }
    m->url = u;
    m->node = n;
    (void)kqvm_remote_unbind(url);
    pal_mutex_lock(g_mutex);
    kqvm_remote_moved_t* before = moved_take_locked(url);   /* the last node said wins */
    m->next = g_moved;
    g_moved = m;
    pal_mutex_unlock(g_mutex);
    moved_free(before);
    return 1;
}

/* ---- A reference by its identity (3.4 r. 12) --------------------------------------------------- */

int kqvm_remote_identity_of(kqvm_actor_registry_t* reg, uint64_t id, char* url, size_t cap, uint64_t* epoch) {
    if (id == KQVM_ACTOR_NIL) return 0;
    if ((id & KQVM_ACTOR_REMOTE_BIT) != 0) return kqvm_actor_proxy_describe(reg, id, url, cap, epoch);
    if (g_mutex == NULL) return 0;   /* nothing bound yet */
    int found = 0;
    pal_mutex_lock(g_mutex);
    for (kqvm_remote_binding_t* b = g_bindings; b != NULL && !found; b = b->next) {
        if (b->actor_id == id) {
            snprintf(url, cap, "%s", b->url);
            *epoch = b->epoch;
            found = 1;
        }
    }
    pal_mutex_unlock(g_mutex);
    return found;
}

uint64_t kqvm_remote_bound(const char* url) {
    uint64_t local = KQVM_ACTOR_NIL;
    if (g_mutex == NULL || url == NULL) return local;   /* nothing bound yet */
    pal_mutex_lock(g_mutex);
    for (kqvm_remote_binding_t* b = g_bindings; b != NULL && local == KQVM_ACTOR_NIL; b = b->next) {
        if (strcmp(b->url, url) == 0) local = b->actor_id;
    }
    pal_mutex_unlock(g_mutex);
    return local;
}

uint64_t kqvm_remote_link_after(uint64_t lost) {
    char peer[KQVM_LINK_NODE_MAX + 1];
    if (lost == 0 || !kqvm_link_peer(lost, peer, sizeof peer)) return 0;
    uint64_t to = kqvm_link_to(peer);
    return to != lost ? to : 0;
}

uint64_t kqvm_remote_reference(kqvm_actor_registry_t* reg, uint64_t link, const char* url, uint64_t epoch,
                              const char* contract) {
    if (reg == NULL) reg = g_reg;   /* read on a link's thread, for the program it runs */
    if (reg == NULL) return KQVM_ACTOR_NIL;
    uint64_t local = kqvm_remote_bound(url);
    if (local != KQVM_ACTOR_NIL) return local;   /* the actor is on this node: itself */
    uint64_t proxy = kqvm_actor_proxy_open(reg, url, epoch, contract);
    if (proxy != 0 && link != 0) {
        /* a proxy already open keeps its link while it is open; a new one, or one whose link was
         * lost, goes by the link the reference came by */
        uint64_t had = 0, had_epoch = 0;
        char u[8], c[8];
        if (kqvm_actor_proxy_route(reg, proxy, &had, u, c, sizeof u, &had_epoch) && (had == 0 || !kqvm_remote_link_open(had))) {
            kqvm_actor_proxy_set_link(reg, proxy, link);
        }
    }
    return proxy;
}
/* ---- A method by three names (3.4 r. 8) -------------------------------------------------------- */

static const char* type_name(const kqvm_rtti_table_t* rtti, kqvm_type_id_t type) {
    const kqvm_type_desc_t* d = kqvm_rtti_get(rtti, type);
    return d != NULL ? kqvm_rtti_string(rtti, d->name_idx) : NULL;
}

/* The rank of the method named `name` among the virtual slots of `type`, or -1. */
static int64_t slot_of(const kqvm_rtti_table_t* rtti, kqvm_type_id_t type, const char* name) {
    uint32_t count = 0;
    uint32_t* slots = kqvm_rtti_virtual_method_slots(rtti, type, &count);
    int64_t rank = -1;
    for (uint32_t i = 0; slots != NULL && i < count && rank < 0; i++) {
        const char* s = kqvm_rtti_string(rtti, slots[i]);
        if (s != NULL && strcmp(s, name) == 0) rank = (int64_t)i;
    }
    pal_free(slots);
    return rank;
}

/* Whether `name` is a position in its binary (`array#2`, `map#1`, `tuple#3`: a digit after the
 * `#`) and no identity: each program numbers its unnamed types in the order it meets them. */
static int positional_name(const char* name) {
    const char* h = strchr(name, '#');
    return h != NULL && h[1] >= '0' && h[1] <= '9';
}

static void signature_text(blake3_hasher* h, const char* text) {
    blake3_hasher_update(h, text, strlen(text));
}

/* How deep a signature's name follows the unnamed types a type is made of. */
#define SIGNATURE_DEPTH 32

/* The name of the type `id` in a signature's name, the same in every program: a primitive's, the
 * name of a type that has one of its own (a class, a struct, an enum), and for a type without
 * one what it is made of, as the source writes it -- `array<string>`, `array<int32,4>`,
 * `tuple<string,bool>`, `variant<int16,bool>`, `ptr<T>`, `future<T>`, `stream<T>`,
 * `fnobj(T,...)->R`. An alias is named by what it stands for, a map `__koloq_map_ptr`. Never
 * the name the registry gives an unnamed type (`array#2`): it is its rank in one binary. */
static void signature_part(const kqvm_rtti_table_t* rtti, kqvm_type_id_t id, blake3_hasher* h, int depth) {
    static const char* const primitives[] = {"int8",   "int16",  "int32",   "int64",   "uint8", "uint16", "uint32",
                                             "uint64", "float32", "float64", "bool",    "char",  "string", "string",
                                             "string", "ptr",    "wchar",   "actor",   "future"};
    /* through the aliases: a map is one of the pointer to its header, the name of which every
     * program has; nothing in a binary ties a map to its key and value types but a name of
     * position several of its maps may carry, so they are not named here -- the method's own
     * name holds the key of its written signature, theirs with it */
    const kqvm_type_desc_t* d = NULL;
    for (int guard = 0; id >= KQVM_USER_TYPE_ID_START && guard < 32; guard++) {
        d = kqvm_rtti_get(rtti, id);
        if (d == NULL || d->kind != KQVM_TDK_TYPEDEF || d->parent_count == 0) break;
        id = d->parent_type_ids[0];
        d = NULL;
    }
    if (id < KQVM_USER_TYPE_ID_START) {
        char number[24];
        const char* text = number;
        if (id < sizeof primitives / sizeof primitives[0]) {
            text = primitives[id];
        } else {
            snprintf(number, sizeof number, "type%u", (unsigned)id);
        }
        signature_text(h, text);
        return;
    }
    const char* name = d != NULL ? kqvm_rtti_string(rtti, d->name_idx) : NULL;
    if (name == NULL) {
        signature_text(h, "unknown");
        return;
    }
    if (!positional_name(name) || depth >= SIGNATURE_DEPTH) {
        signature_text(h, name);
        return;
    }
    char number[24];
    switch (d->kind) {
        case KQVM_TDK_ARRAY:
            signature_text(h, "array<");
            signature_part(rtti, d->element_type_id, h, depth + 1);
            if (d->fixed_size > 0) {
                snprintf(number, sizeof number, ",%u", (unsigned)d->fixed_size);
                signature_text(h, number);
            }
            signature_text(h, ">");
            return;
        case KQVM_TDK_POINTER:
        case KQVM_TDK_FUTURE:
            signature_text(h, d->kind == KQVM_TDK_POINTER ? "ptr<" : d->is_stream ? "stream<" : "future<");
            signature_part(rtti, d->element_type_id, h, depth + 1);
            signature_text(h, ">");
            return;
        case KQVM_TDK_TUPLE:
            signature_text(h, "tuple<");
            for (uint32_t i = 0; i < d->field_count; i++) {
                if (i > 0) signature_text(h, ",");
                signature_part(rtti, d->fields[i].type_id, h, depth + 1);
            }
            signature_text(h, ">");
            return;
        case KQVM_TDK_VARIANT:
            signature_text(h, "variant<");
            for (uint32_t i = 0; i < d->variant_arm_count; i++) {
                if (i > 0) signature_text(h, ",");
                if (d->variant_arms[i].tag_value != i + 1) {   /* a tag that is not its case's rank */
                    snprintf(number, sizeof number, "%u:", (unsigned)d->variant_arms[i].tag_value);
                    signature_text(h, number);
                }
                signature_part(rtti, d->variant_arms[i].type_id, h, depth + 1);
            }
            signature_text(h, ">");
            return;
        case KQVM_TDK_FUNCTION:
            signature_text(h, "fnobj(");
            for (uint32_t i = 0; i < d->field_count; i++) {
                if (i > 0) signature_text(h, ",");
                signature_part(rtti, d->fields[i].type_id, h, depth + 1);
            }
            signature_text(h, ")");
            if (d->element_type_id != KQVM_TYPE_NONE) {
                signature_text(h, "->");
                signature_part(rtti, d->element_type_id, h, depth + 1);
            }
            return;
        default:
            signature_text(h, name);
            return;
    }
}

/* The function type of the method `name` of `type` (its parameters, without `self`, and its result),
 * or NULL. */
static const kqvm_type_desc_t* method_signature(const kqvm_rtti_table_t* rtti, kqvm_type_id_t type, const char* name) {
    const kqvm_type_desc_t* d = kqvm_rtti_get(rtti, type);
    for (uint32_t i = 0; d != NULL && i < d->method_count; i++) {
        const char* m = kqvm_rtti_string(rtti, d->methods[i].name_idx);
        const kqvm_type_desc_t* s = d->methods[i].signature_type_id != 0 ? kqvm_rtti_get(rtti, d->methods[i].signature_type_id)
                                                                       : NULL;
        if (m != NULL && strcmp(m, name) == 0 && s != NULL && s->kind == KQVM_TDK_FUNCTION) return s;
    }
    return NULL;
}

/* The fingerprint of the signature of the method `name` of `type`: the first 16 bytes of
 * the BLAKE3 of the canonical name of its function type, `fnobj(T,...)->R` -- the names of its
 * parameters' types and of its result's (signature_part), `self` with them (the `ptr` the
 * compiler writes first for a method that is not static), without `var` nor `mov`, no `->R` for
 * none. Two programs compiled apart give one method one fingerprint. */
static void signature_of(const kqvm_rtti_table_t* rtti, kqvm_type_id_t type, const char* name, uint8_t out[16]) {
    const kqvm_type_desc_t* f = method_signature(rtti, type, name);
    /* hashed piece by piece: the names whole, however long */
    blake3_hasher h;
    blake3_hasher_init(&h);
    blake3_hasher_update(&h, "fnobj(", 6u);
    for (uint32_t p = 0; f != NULL && p < f->field_count; p++) {
        if (p > 0) blake3_hasher_update(&h, ",", 1u);
        signature_part(rtti, f->fields[p].type_id, &h, 0);
    }
    blake3_hasher_update(&h, ")", 1u);
    if (f != NULL && f->element_type_id != KQVM_TYPE_NONE) {
        blake3_hasher_update(&h, "->", 2u);
        signature_part(rtti, f->element_type_id, &h, 0);
    }
    blake3_hasher_finalize(&h, out, 16);
}

/* The type that declares the method `name` that `type` has: the furthest of its first parents that
 * has it too. */
static kqvm_type_id_t declaring_type(const kqvm_rtti_table_t* rtti, kqvm_type_id_t type, const char* name) {
    for (int depth = 0; depth < 64; depth++) {
        const kqvm_type_desc_t* d = kqvm_rtti_get(rtti, type);
        if (d == NULL || d->parent_count == 0 || slot_of(rtti, d->parent_type_ids[0], name) < 0) break;
        type = d->parent_type_ids[0];
    }
    return type;
}

/* The three names of `method` (a method id of kqvm_vm_actor_post) of the contract `contract`: 1, or
 * 0 when it has none this VM can give. */
static int method_names(const kqvm_rtti_table_t* rtti, const char* contract, uint64_t method, char* type, char* name,
                        uint8_t sig[16]) {
    kqvm_type_id_t named = 0;
    uint32_t rank = 0;
    if ((method & KQVM_METHOD_SLOT_BIT) && (method & KQVM_METHOD_VIA_BIT)) {
        named = KQVM_METHOD_VIA_TYPE(method);
        rank = KQVM_METHOD_VIA_RANK(method);
    } else if (method & KQVM_METHOD_SLOT_BIT) {
        named = kqvm_rtti_find_type_by_name(rtti, contract);
        rank = (uint32_t)(method & ~KQVM_METHOD_SLOT_BIT);
    } else {
        return 0;   /* a function bound by the linker: no slot names it */
    }
    uint32_t count = 0;
    uint32_t* slots = named != 0 ? kqvm_rtti_virtual_method_slots(rtti, named, &count) : NULL;
    const char* m = slots != NULL && rank < count ? kqvm_rtti_string(rtti, slots[rank]) : NULL;
    if (m != NULL) snprintf(name, KQVM_REMOTE_NAME_MAX, "%s", m);
    pal_free(slots);
    if (m == NULL) return 0;
    kqvm_type_id_t owner = declaring_type(rtti, named, name);
    const char* t = type_name(rtti, owner);
    if (t == NULL) return 0;
    snprintf(type, KQVM_REMOTE_NAME_MAX, "%s", t);
    signature_of(rtti, owner, name, sig);
    return 1;
}

/* The method id of the method named so in the class `cls`: KQVM_METHOD_VIA of its declaring type;
 * 0 when the class has no such method, or one of another signature. Found, `params` holds the types
 * declared for the `n` arguments of a call, 0 past them (KQVM_MAX_ACTOR_MSG_ARGS entries): the last
 * `n` of the method's function type, whose first may be `self`. */
static uint64_t method_found(const kqvm_rtti_table_t* rtti, kqvm_type_id_t cls, const kqvm_frame_str_t* type,
                             const kqvm_frame_str_t* name, const uint8_t sig[16], uint32_t n,
                             kqvm_type_id_t* params) {
    char t[KQVM_REMOTE_NAME_MAX], m[KQVM_REMOTE_NAME_MAX];
    if (type->len >= sizeof t || name->len >= sizeof m) return 0;
    memcpy(t, type->bytes, type->len);
    t[type->len] = '\0';
    memcpy(m, name->bytes, name->len);
    m[name->len] = '\0';
    kqvm_type_id_t named = kqvm_rtti_find_type_by_name(rtti, t);
    uint32_t sub = 0;
    if (named == 0 || (named != cls && !kqvm_rtti_subobject_offset(rtti, cls, named, &sub))) return 0;
    int64_t rank = slot_of(rtti, named, m);
    if (rank < 0) return 0;
    uint8_t mine[16];
    signature_of(rtti, named, m, mine);
    if (memcmp(mine, sig, 16) != 0) return 0;
    const kqvm_type_desc_t* f = method_signature(rtti, named, m);
    uint32_t first = f != NULL && f->field_count > n ? f->field_count - n : 0;
    for (uint32_t i = 0; i < KQVM_MAX_ACTOR_MSG_ARGS; i++) {
        params[i] = f != NULL && i < n && first + i < f->field_count ? f->fields[first + i].type_id : 0;
    }
    return KQVM_METHOD_VIA(named, (uint32_t)rank);
}

/* ---- Values read in transit heaps -------------------------------------------------------------- */

/* Why a value of a message could not be frozen again: no refusal, the region full, or the
 * share of the messages from other nodes full. */
enum { FROZEN_ROOM = 0, FROZEN_REGION_FULL = 1, FROZEN_SHARE_FULL = 2 };

/* The `n` values of `bytes`, come by `link`, read each in transit (`out`) as the type `declared`
 * gives it (the method's signature; NULL for an exception); 0 with why, and in
 * `*frozen` what a frozen value lacked room in, when that is why. */
static int values_in_transit(uint64_t link, const uint8_t* bytes, size_t len, uint32_t n, const kqvm_type_id_t* declared,
                             kqvm_val_t* out, char* why, size_t cap, int* frozen) {
    *frozen = FROZEN_ROOM;
    size_t heap = (size_t)1 << 16;
    while (heap < len * 4 && heap < ((size_t)1 << 28)) heap <<= 3;
    for (; heap <= ((size_t)1 << 28); heap <<= 3) {
        kqvm_value_transfer_t* t = kqvm_value_transfer_blank(g_rtti, g_globals, heap);
        if (t == NULL) break;
        kqvm_cpu_t* tc = kqvm_value_transfer_cpu(t);
        tc->frozen_remote = 1;   /* what it freezes again counts in the remote share */
        tc->frozen_refused = (uint8_t)KQVM_FROZEN_OK;
        kqvm_val_t vals[KQVM_MAX_ACTOR_MSG_ARGS];
        if (n <= KQVM_MAX_ACTOR_MSG_ARGS && kqvm_frame_values_read(tc, link, bytes, len, n, declared, vals, why, cap)) {
            tc->frozen_remote = 0;
            if (n == 1) {
                out[0] = kqvm_value_transfer_finish(t, vals[0]);   /* the heap it was read in, given as it is */
                return 1;
            }
            for (uint32_t i = 0; i < n; i++) out[i] = kqvm_value_transfer_wrap(tc, vals[i]);
            kqvm_value_transfer_free(t);
            return 1;
        }
        uint8_t refused = tc->frozen_refused;
        kqvm_value_transfer_free(t);
        if (refused == (uint8_t)KQVM_FROZEN_FULL || refused == (uint8_t)KQVM_FROZEN_SHARE_FULL) {
            *frozen = refused == (uint8_t)KQVM_FROZEN_FULL ? FROZEN_REGION_FULL : FROZEN_SHARE_FULL;
            return 0;
        }
        if (strstr(why, "heap") == NULL) return 0;   /* not for want of room */
    }
    if (why[0] == '\0') snprintf(why, cap, "out of memory");
    return 0;
}

/* The text of a frozen value refused for want of room (`frozen`), on this node, in a message to
 * `target` (`target_len` bytes); `kind` names the message ("call" or "reply"). */
static void frozen_full_text(char* text, size_t cap, int frozen, const char* kind, const uint8_t* target,
                             size_t target_len) {
    const char* node = kqvm_link_node();
    if (node == NULL) node = "";
    int shown = (int)(target_len < 200u ? target_len : 200u);
    if (frozen == FROZEN_SHARE_FULL) {
        snprintf(text, cap,
                 "a frozen value of the %s to '%.*s' finds no room on the node '%s': the share of its frozen region "
                 "for messages from other nodes (%u %%) is full (`kqvm --frozen-remote-share` gives it more)",
                 kind, shown, (const char*)target, node, kqvm_frozen_remote_share());
    } else {
        snprintf(text, cap,
                 "a frozen value of the %s to '%.*s' finds no room on the node '%s': its frozen region is full "
                 "(`kqvm --frozen-size` gives it more)",
                 kind, shown, (const char*)target, node);
    }
}

/* An exception of `type_name` (root), in transit as a callee's failure is (a transfer's address in
 * a UINT64), for the call that waits; NONE when it cannot be made. */
static kqvm_val_t failure_in_transit_after(const char* type_name_, const char* message, const char* target,
                                          const char* detail, uint64_t retry_after_ms) {
    kqvm_value_transfer_t* t = kqvm_value_transfer_blank(g_rtti, g_globals, (size_t)1 << 16);
    if (t == NULL) return kqvm_val_none();
    kqvm_cpu_t* tc = kqvm_value_transfer_cpu(t);
    uint64_t exc = kqvm_actor_new_remote_exception(tc, type_name_, message, target, detail);
    if (exc == 0) {
        kqvm_value_transfer_free(t);
        return kqvm_val_none();
    }
    kqvm_type_id_t etype = 0;
    int64_t off = -1;
    if (retry_after_ms != 0 && kqvm_heap_object_type_at(tc->mem, exc, &etype) &&
        kqvm_rtti_field_offset_by_name(tc->rtti, etype, "retry_after_ms", &off)) {
        int64_t ms = retry_after_ms > (uint64_t)INT64_MAX ? INT64_MAX : (int64_t)retry_after_ms;
        memcpy(kqvm_mem_ptr(tc->mem, exc + (uint64_t)off), &ms, sizeof ms);
    }
    kqvm_val_t v = kqvm_value_transfer_finish(t, kqvm_val_address(KQVM_TYPE_ADDRESS, exc));
    return kqvm_val_u64(KQVM_TYPE_UINT64, v.as.u64);
}

static kqvm_val_t failure_in_transit(const char* type_name_, const char* message, const char* target,
                                    const char* detail) {
    return failure_in_transit_after(type_name_, message, target, detail, 0);
}

/* ---- The calls waiting ----------------------------------------------------------------------- */

/* Under g_mutex: the call `c`, sent, known from now on: a call waiting among the others, one
 * without a reply (kept for the NOT-HERE that may answer it) apart, so that what looks for them
 * does not go through the calls waiting. */
static void call_keep_locked(kqvm_remote_call_t* c) {
    kqvm_remote_call_t** list = c->correlation != 0 ? &g_calls : &g_quiet;
    c->next = *list;
    *list = c;
}

/* Under g_mutex: the call waiting under `correlation` -- or, `correlation` 0, the call sent as the
 * frame `frame` of `link`, with or without a reply --, taken out of the table; NULL for none. */
static kqvm_remote_call_t* call_take_locked(uint64_t correlation, uint64_t link, uint64_t frame) {
    for (kqvm_remote_call_t** at = &g_calls; *at != NULL; at = &(*at)->next) {
        kqvm_remote_call_t* c = *at;
        if (c->link == link && (correlation != 0 ? c->correlation == correlation : c->frame == frame)) {
            *at = c->next;
            return c;
        }
    }
    for (kqvm_remote_call_t** at = &g_quiet; correlation == 0 && *at != NULL; at = &(*at)->next) {
        kqvm_remote_call_t* c = *at;
        if (c->link == link && c->frame == frame) {
            *at = c->next;
            return c;
        }
    }
    return NULL;
}

static void call_free(kqvm_remote_call_t* c) {
    free(c->target);
    free(c->bytes);
    free(c);
}

/* The call failed with `type`, its field `retry_after_ms` set to `retry_after_ms` when the class has
 * one (MailboxFullException). */
static void call_fail_after(kqvm_remote_call_t* c, const char* type, const char* message, const char* detail,
                            uint64_t retry_after_ms) {
    kqvm_val_t failure = failure_in_transit_after(type, message, c->target, detail, retry_after_ms);
    if (failure.tag == KQVM_TYPE_UINT64) {
        kqvm_actor_registry_fail_reply_with(g_reg, c->correlation, failure);
    } else {
        kqvm_actor_registry_fail_reply(g_reg, c->correlation);
    }
    call_free(c);
}

static void call_fail(kqvm_remote_call_t* c, const char* type, const char* message, const char* detail) {
    kqvm_val_t failure = failure_in_transit(type, message, c->target, detail);
    if (failure.tag == KQVM_TYPE_UINT64) {
        kqvm_actor_registry_fail_reply_with(g_reg, c->correlation, failure);
    } else {
        kqvm_actor_registry_fail_reply(g_reg, c->correlation);
    }
    call_free(c);
}

/* The call failed because its actor cannot be reached: the exception of the class its proxy holds
 * (kqvm_actor_new_unreachable_exception), its `handled` saying whether the message may have left. */
static void call_fail_unreachable(kqvm_remote_call_t* c, const char* message, const char* detail, int handled) {
    kqvm_val_t failure = kqvm_val_none();
    kqvm_value_transfer_t* t = kqvm_value_transfer_blank(g_rtti, g_globals, (size_t)1 << 16);
    if (t != NULL) {
        kqvm_cpu_t* tc = kqvm_value_transfer_cpu(t);
        uint64_t exc = kqvm_actor_new_unreachable_exception(tc, g_reg, c->proxy, message, c->target, detail, handled);
        if (exc == 0) {
            kqvm_value_transfer_free(t);
        } else {
            kqvm_val_t v = kqvm_value_transfer_finish(t, kqvm_val_address(KQVM_TYPE_ADDRESS, exc));
            failure = kqvm_val_u64(KQVM_TYPE_UINT64, v.as.u64);
        }
    }
    if (failure.tag == KQVM_TYPE_UINT64) {
        kqvm_actor_registry_fail_reply_with(g_reg, c->correlation, failure);
    } else {
        kqvm_actor_registry_fail_reply(g_reg, c->correlation);
    }
    call_free(c);
}

/* ---- The calls held (net.link's Holder) --------------------------------------------------------- */

#define KQVM_REMOTE_FRAME_HEAD 5u   /* a frame's length and kind, before its content (frame.h) */

/* Under g_mutex: the calls without a reply kept for a NOT-HERE (those of a marked proxy) that their
 * link's peer acknowledged: given out there, and answered nothing. Called at each call made while a
 * reference is marked, it goes through those only: they are the frames of a link's queue, and
 * the ones its peer acknowledged since the last call -- a link's queue at most. */
static void quiet_purge_locked(void) {
    uint64_t link = 0, acked = 0;
    for (kqvm_remote_call_t** at = &g_quiet; *at != NULL;) {
        kqvm_remote_call_t* c = *at;
        if (c->frame == 0) {
            at = &c->next;
            continue;
        }
        if (c->link != link) {
            link = c->link;
            acked = link_acked_of(link);
        }
        if (c->frame <= acked) {
            *at = c->next;
            call_free(c);
        } else {
            at = &c->next;
        }
    }
}

/* Under g_mutex: the calls held for the identity `url`; NULL when none is. */
static kqvm_remote_hold_t* hold_of_locked(const char* url) {
    for (kqvm_remote_hold_t* h = g_holds; h != NULL; h = h->next) {
        if (strcmp(h->url, url) == 0) return h;
    }
    return NULL;
}

static void notice_free(kqvm_remote_notice_t* n) {
    if (n == NULL) return;
    free(n->url);
    free(n->node);
    free(n);
}

/* Under g_mutex: the notice `id` taken out of the list; NULL for none. */
static kqvm_remote_notice_t* notice_take_locked(uint64_t id) {
    for (kqvm_remote_notice_t** at = &g_notices; *at != NULL; at = &(*at)->next) {
        if ((*at)->id == id) {
            kqvm_remote_notice_t* n = *at;
            *at = n->next;
            return n;
        }
    }
    return NULL;
}

#define KQVM_HOLD_KEPT 1
#define KQVM_HOLD_FULL 0        /* the calls held for the node are at their bound */
#define KQVM_HOLD_FAILED (-1)   /* out of memory */

/* Under g_mutex: the call `c` (its MESSAGE kept in `c->bytes`) held for the identity `url`, at its
 * place by `order`, through `proxy` that went by `link`. The first call held for an identity makes
 * its hold, for `holder`, and a notice for it -- the epoch `proxy` names now in it --, its id in
 * *notice (0 for none): hold_tell sends it once the mutex is given back. A later call joins the
 * hold, whatever its proxy, and `holder` is not looked at. KQVM_HOLD_FULL, and nothing kept, when
 * the calls held for the identity's node would pass the bound of a link's queue. */
static int hold_add_locked(uint64_t proxy, uint64_t holder, const char* url, uint64_t link, kqvm_remote_call_t* c,
                           uint64_t* notice) {
    *notice = 0;
    kqvm_remote_hold_t* h = hold_of_locked(url);
    char node[KQVM_LINK_NODE_MAX + 1];
    if (h != NULL) {
        snprintf(node, sizeof node, "%s", h->node);
    } else if (link == 0 || !kqvm_link_peer(link, node, sizeof node)) {
        node[0] = '\0';
    }
    size_t held = 0;
    for (kqvm_remote_hold_t* o = g_holds; o != NULL; o = o->next) {
        if (strcmp(o->node, node) == 0) held += o->bytes;
    }
    size_t limit = kqvm_remote_held_limit();
    if (c->len > limit || held > limit - c->len) return KQVM_HOLD_FULL;
    if (h == NULL) {
        uint64_t at_link = 0, epoch = 0;
        (void)kqvm_actor_proxy_place(g_reg, proxy, &at_link, &epoch);
        h = (kqvm_remote_hold_t*)calloc(1, sizeof *h);
        kqvm_remote_notice_t* n = (kqvm_remote_notice_t*)calloc(1, sizeof *n);
        if (h != NULL) {
            h->url = strdup(url);
            h->node = strdup(node);
        }
        if (n != NULL) {
            n->url = strdup(url);
            n->node = strdup(node);
        }
        if (h == NULL || n == NULL || h->url == NULL || h->node == NULL || n->url == NULL || n->node == NULL) {
            if (h != NULL) {
                free(h->url);
                free(h->node);
                free(h->moved);
                free(h);
            }
            notice_free(n);
            return KQVM_HOLD_FAILED;
        }
        h->proxy = proxy;
        h->holder = holder;
        h->next = g_holds;
        g_holds = h;
        n->id = ++g_next_notice;
        n->holder = holder;
        n->epoch = epoch;
        n->next = g_notices;
        g_notices = n;
        *notice = n->id;
    }
    kqvm_remote_call_t** at = &h->calls;
    while (*at != NULL && (*at)->order < c->order) at = &(*at)->next;
    c->next = *at;
    *at = c;
    c->link = 0;
    c->frame = 0;
    h->bytes += c->len;
    return KQVM_HOLD_KEPT;
}

/* What a call held raises when nobody says where its actor is. */
#define KQVM_HOLD_NOBODY "the actor cannot be reached: the call was held, and its holder cannot say where the actor is"

/* A call that was held fails, nothing of it handled: one that waits raises the unreachable class of
 * its reference with `message` (StaleReferenceException for NULL), one without a reply is dropped
 * and counted. */
static void held_call_fail(kqvm_remote_call_t* c, const char* message, const char* node) {
    if (c->correlation == 0) {
        (void)kqvm_actor_proxy_count_dropped(g_reg, c->proxy);   /* nobody waits: dropped and counted */
        call_free(c);
    } else if (message == NULL) {
        call_fail(c, "root_StaleReferenceException", "the reference names no actor any more", "");
    } else {
        call_fail_unreachable(c, message, node, KQVM_UNREACHABLE_NOT_SENT);
    }
}

/* The holds `gone`, taken out of the table, failed and freed: each of their calls as held_call_fail
 * fails it. How many calls. */
static int64_t holds_fail(kqvm_remote_hold_t* gone, const char* message, const char* detail) {
    int64_t failed = 0;
    while (gone != NULL) {
        kqvm_remote_hold_t* h = gone;
        gone = h->next;
        while (h->calls != NULL) {
            kqvm_remote_call_t* c = h->calls;
            h->calls = c->next;
            failed++;
            held_call_fail(c, message, detail != NULL ? detail : h->node);
        }
        free(h->url);
        free(h->node);
        free(h->moved);
        free(h);
    }
    return failed;
}

/* The calls held for `holder` -- for the identity `url` only, when it is not NULL -- fail: nobody
 * would say what becomes of them. */
static void holds_orphaned(uint64_t holder, const char* url) {
    kqvm_remote_hold_t* gone = NULL;
    pal_mutex_lock(g_mutex);
    for (kqvm_remote_hold_t** at = &g_holds; *at != NULL;) {
        kqvm_remote_hold_t* h = *at;
        if (h->holder == holder && (url == NULL || strcmp(h->url, url) == 0)) {
            *at = h->next;
            h->next = gone;
            gone = h;
        } else {
            at = &h->next;
        }
    }
    pal_mutex_unlock(g_mutex);
    (void)holds_fail(gone, KQVM_HOLD_NOBODY, NULL);
}

/* The actor told of the calls held through `proxy`, while it lives; 0 when the reference is not
 * marked, or its holder stopped: nobody would say what becomes of a call held. */
static uint64_t holder_of(kqvm_actor_registry_t* reg, uint64_t proxy) {
    uint64_t holder = kqvm_actor_proxy_holder(reg, proxy);
    kqvm_actor_t* actor = holder != 0 ? kqvm_actor_lookup(reg, holder) : NULL;
    if (actor == NULL) return 0;
    pal_mutex_lock(actor->mailbox_mutex);
    int alive = !actor->heap_released;
    pal_mutex_unlock(actor->mailbox_mutex);
    return alive ? holder : 0;
}

/* The notice `notice`, of the first call held for the identity `url`, sent to `holder`: its
 * `__on_held` posted to its mailbox, as a link's loss is told (rt_link.c). When it cannot be -- the
 * holder stopped meanwhile, or its mailbox took nothing -- nobody knows of the calls held for the
 * identity: they fail, whatever proxy they went by, and the notice is dropped. */
static void hold_tell(uint64_t holder, uint64_t notice, const char* url) {
    if (notice == 0) return;
    uint64_t target = 0;
    pal_mutex_lock(g_mutex);
    for (kqvm_remote_holder_t* w = g_holders; w != NULL; w = w->next) {
        if (w->actor == holder) target = w->target;
    }
    pal_mutex_unlock(g_mutex);
    kqvm_actor_t* actor = target != 0 ? kqvm_actor_lookup(g_reg, holder) : NULL;
    int alive = 0;
    if (actor != NULL) {
        pal_mutex_lock(actor->mailbox_mutex);
        alive = !actor->heap_released;
        pal_mutex_unlock(actor->mailbox_mutex);
    }
    kqvm_val_t arg = kqvm_val_i64(KQVM_TYPE_INT64, (int64_t)notice);
    if (!alive || !kqvm_actor_mailbox_post_and_schedule(kqvm_actor_dispatch_scheduler(g_reg, actor), actor, target, &arg, 1,
                                                        KQVM_ACTOR_NO_SENDER, KQVM_ACTOR_MSG_CALL, 0, 0, 0)) {
        pal_mutex_lock(g_mutex);
        kqvm_remote_notice_t* n = notice_take_locked(notice);
        pal_mutex_unlock(g_mutex);
        notice_free(n);
        holds_orphaned(holder, url);
    }
}

void kqvm_remote_holder_gone(uint64_t actor) {
    if (g_mutex == NULL || actor == 0) return;
    kqvm_remote_holder_t* was = NULL;
    kqvm_remote_notice_t* unread = NULL;
    pal_mutex_lock(g_mutex);
    for (kqvm_remote_holder_t** at = &g_holders; *at != NULL; at = &(*at)->next) {
        if ((*at)->actor == actor) {
            was = *at;
            *at = was->next;
            break;
        }
    }
    for (kqvm_remote_notice_t** at = &g_notices; was != NULL && *at != NULL;) {
        kqvm_remote_notice_t* n = *at;
        if (n->holder == actor) {
            *at = n->next;
            n->next = unread;
            unread = n;
        } else {
            at = &n->next;
        }
    }
    pal_mutex_unlock(g_mutex);
    if (was == NULL) return;   /* it held nothing */
    free(was);
    while (unread != NULL) {
        kqvm_remote_notice_t* n = unread;
        unread = n->next;
        notice_free(n);
    }
    holds_orphaned(actor, NULL);
}

int kqvm_remote_hold(kqvm_cpu_t* cpu, uint64_t reference) {
    kqvm_actor_registry_t* reg = cpu->actor_registry;
    if (reg == NULL || cpu->actor_id == 0 || reference == KQVM_ACTOR_NIL) return 0;
    if ((reference & KQVM_ACTOR_REMOTE_BIT) == 0) return 1;   /* an actor of this node: always reached */
    kqvm_remote_start(cpu);
    if (g_mutex == NULL) return 0;
    pal_mutex_lock(g_mutex);
    int known = 0;
    for (kqvm_remote_holder_t* w = g_holders; w != NULL && !known; w = w->next) known = w->actor == cpu->actor_id;
    pal_mutex_unlock(g_mutex);
    if (!known) {
        kqvm_actor_t* self = kqvm_actor_lookup(reg, cpu->actor_id);
        uint64_t target = 0;
        if (self == NULL || !kqvm_actor_hook_target(self, kqvm_actor_hook_vtable(self), "__on_held", &target)) return 0;
        kqvm_remote_holder_t* w = (kqvm_remote_holder_t*)calloc(1, sizeof *w);
        if (w == NULL) return 0;
        w->actor = cpu->actor_id;
        w->target = target;
        pal_mutex_lock(g_mutex);
        w->next = g_holders;
        g_holders = w;
        pal_mutex_unlock(g_mutex);
    }
    /* a holder that stopped gives its place: it tells nobody any more */
    uint64_t has = kqvm_actor_proxy_holder(reg, reference);
    uint64_t stopped = has != 0 && has != cpu->actor_id && holder_of(reg, reference) == 0 ? has : 0;
    if (!kqvm_actor_proxy_set_holder(reg, reference, cpu->actor_id, stopped)) return 0;
    pal_mutex_lock(g_mutex);
    g_marked++;
    pal_mutex_unlock(g_mutex);
    return 1;
}

int kqvm_remote_notice_text(uint64_t id, int node, char* out, size_t cap) {
    out[0] = '\0';
    if (g_mutex == NULL) return 0;
    int found = 0;
    pal_mutex_lock(g_mutex);
    for (kqvm_remote_notice_t* n = g_notices; n != NULL && !found; n = n->next) {
        if (n->id == id) {
            snprintf(out, cap, "%s", node ? n->node : n->url);
            found = 1;
        }
    }
    pal_mutex_unlock(g_mutex);
    return found;
}

uint64_t kqvm_remote_notice_take(uint64_t id) {
    if (g_mutex == NULL) return 0;
    pal_mutex_lock(g_mutex);
    kqvm_remote_notice_t* n = notice_take_locked(id);
    pal_mutex_unlock(g_mutex);
    uint64_t epoch = n != NULL ? n->epoch : 0;
    notice_free(n);
    return epoch;
}

/* The MESSAGE kept for the call `c` written again for its actor at `epoch`, its delay less by the
 * time it was held (1 ms at least: a call with a delay keeps one). 0, and the call as it was, when
 * it cannot be. */
static int call_readdress(kqvm_remote_call_t* c, uint64_t epoch) {
    kqvm_frame_message_t* m = (kqvm_frame_message_t*)malloc(sizeof *m);
    if (m == NULL || c->bytes == NULL || c->len <= KQVM_REMOTE_FRAME_HEAD ||
        kqvm_frame_read_message(c->bytes + KQVM_REMOTE_FRAME_HEAD, c->len - KQVM_REMOTE_FRAME_HEAD, m) != KQVM_FRAME_OK) {
        free(m);
        return 0;
    }
    uint64_t now = kqvm_clock_monotonic_ns();
    uint64_t waited_ms = now > c->written_ns ? (now - c->written_ns) / 1000000u : 0;
    m->frame = 0;   /* the link numbers it */
    m->target_epoch = epoch;
    if (m->delay_ms != 0) m->delay_ms = m->delay_ms > waited_ms ? m->delay_ms - waited_ms : 1u;
    kqvm_frame_buf_t b;
    kqvm_frame_buf_init(&b);
    kqvm_frame_write_message(&b, m);
    free(m);   /* its strings were in the bytes written from */
    if (b.failed || b.len > KQVM_LINK_MESSAGE_MAX) {
        kqvm_frame_buf_free(&b);
        return 0;
    }
    free(c->bytes);
    c->bytes = b.data;
    c->len = b.len;
    c->written_ns = now;
    c->epoch = epoch;
    return 1;
}

/* Under g_mutex: another proxy of the identity whose call left by a deliver: it is repointed with
 * the others once no call is held, so that a call made through it meanwhile cannot pass the ones
 * still held. Out of memory, it is repointed at once. */
static void hold_moved_locked(kqvm_remote_hold_t* h, uint64_t proxy, uint64_t link, uint64_t epoch) {
    if (proxy == h->proxy) return;
    for (size_t i = 0; i < h->moved_count; i++) {
        if (h->moved[i] == proxy) return;
    }
    uint64_t* grown = (uint64_t*)realloc(h->moved, (h->moved_count + 1) * sizeof *grown);
    if (grown == NULL) {
        (void)kqvm_actor_proxy_repoint(g_reg, proxy, link, epoch);
        return;
    }
    h->moved = grown;
    h->moved[h->moved_count++] = proxy;
}

/* Under g_mutex: the proxies of a hold all called through, sent to their new place. */
static void hold_repoint_locked(kqvm_remote_hold_t* h, uint64_t link, uint64_t epoch) {
    (void)kqvm_actor_proxy_repoint(g_reg, h->proxy, link, epoch);
    for (size_t i = 0; i < h->moved_count; i++) (void)kqvm_actor_proxy_repoint(g_reg, h->moved[i], link, epoch);
}

int64_t kqvm_remote_deliver(const char* url, uint64_t link, uint64_t epoch) {
    if (g_mutex == NULL || url == NULL) return 0;
    if (!kqvm_link_is_open(link)) return -1;
    for (;;) {
        pal_mutex_lock(g_mutex);
        kqvm_remote_hold_t** at = &g_holds;
        while (*at != NULL && strcmp((*at)->url, url) != 0) at = &(*at)->next;
        kqvm_remote_hold_t* h = *at;
        if (h == NULL) {
            pal_mutex_unlock(g_mutex);
            return 0;
        }
        kqvm_remote_call_t* c = h->calls;
        if (c == NULL) {
            /* all of them left: the reference goes there from now on, before any call through it
             * can find it held no more */
            *at = h->next;
            hold_repoint_locked(h, link, epoch);
            pal_mutex_unlock(g_mutex);
            free(h->url);
            free(h->node);
            free(h->moved);
            free(h);
            continue;
        }
        size_t before = c->len;
        uint8_t* again = call_readdress(c, epoch) ? (uint8_t*)malloc(c->len) : NULL;
        h->bytes += c->len - before;
        if (again == NULL) {
            /* it cannot be written for its new place: it fails alone, and the ones behind it go on */
            h->calls = c->next;
            h->bytes -= c->len;
            char node[KQVM_LINK_NODE_MAX + 1];
            snprintf(node, sizeof node, "%s", h->node);
            pal_mutex_unlock(g_mutex);
            held_call_fail(c, "the actor cannot be reached: the call was held, and could not be written for its new place",
                           node);
            continue;
        }
        uint64_t number = 0;
        memcpy(again, c->bytes, c->len);
        if (kqvm_link_post(link, again, c->len, &number) != KQVM_LINK_POST_QUEUED) {
            /* the link's queue is full, or the link is lost: what is left stays held, in order */
            int64_t left = 0;
            for (kqvm_remote_hold_t* o = g_holds; o != NULL; o = o->next) {
                if (strcmp(o->url, url) != 0) continue;
                for (kqvm_remote_call_t* k = o->calls; k != NULL; k = k->next) left++;
            }
            pal_mutex_unlock(g_mutex);
            return left;
        }
        h->calls = c->next;
        h->bytes -= c->len;
        hold_moved_locked(h, c->proxy, link, epoch);   /* another reference to it */
        c->link = link;
        c->frame = number;
        c->redirects = 0;
        call_keep_locked(c);
        pal_mutex_unlock(g_mutex);
    }
}

/* Under g_mutex: the calls still held for the identity `url`. */
static int64_t held_left_locked(const char* url) {
    int64_t left = 0;
    for (kqvm_remote_hold_t* o = g_holds; o != NULL; o = o->next) {
        if (strcmp(o->url, url) != 0) continue;
        for (kqvm_remote_call_t* k = o->calls; k != NULL; k = k->next) left++;
    }
    return left;
}

int64_t kqvm_remote_deliver_local(const char* url, uint64_t actor, uint64_t epoch) {
    if (g_mutex == NULL || url == NULL) return 0;
    if (kqvm_actor_lookup(g_reg, actor) == NULL) return -1;
    for (;;) {
        pal_mutex_lock(g_mutex);
        kqvm_remote_hold_t** at = &g_holds;
        while (*at != NULL && strcmp((*at)->url, url) != 0) at = &(*at)->next;
        kqvm_remote_hold_t* h = *at;
        if (h == NULL) {
            pal_mutex_unlock(g_mutex);
            return 0;
        }
        kqvm_remote_call_t* c = h->calls;
        if (c == NULL) {
            /* all of them left: the reference goes there from now on, before any call through it
             * can find it held no more */
            *at = h->next;
            hold_repoint_locked(h, KQVM_REMOTE_LOOPBACK, epoch);
            pal_mutex_unlock(g_mutex);
            free(h->url);
            free(h->node);
            free(h->moved);
            free(h);
            continue;
        }
        size_t before = c->len;
        int written = call_readdress(c, epoch);
        h->bytes += c->len - before;
        if (!written) {
            /* it cannot be written for its new place: it fails alone, and the ones behind it go on */
            h->calls = c->next;
            h->bytes -= c->len;
            char node[KQVM_LINK_NODE_MAX + 1];
            snprintf(node, sizeof node, "%s", h->node);
            pal_mutex_unlock(g_mutex);
            held_call_fail(c, "the actor cannot be reached: the call was held, and could not be written for its new place",
                           node);
            continue;
        }
        /* numbered as the loopback numbers a frame, and known before it is read: its REPLY may come
         * before this function returns */
        uint64_t number = g_loop_mutex != NULL ? 0 : 1;
        if (g_loop_mutex != NULL) {
            pal_mutex_lock(g_loop_mutex);
            number = g_loop_next++;
            pal_mutex_unlock(g_loop_mutex);
        }
        for (int i = 0; i < 8; i++) c->bytes[5 + i] = (uint8_t)(number >> (8 * i));
        h->calls = c->next;
        h->bytes -= c->len;
        hold_moved_locked(h, c->proxy, KQVM_REMOTE_LOOPBACK, epoch);
        c->link = KQVM_REMOTE_LOOPBACK;
        c->frame = number;
        c->redirects = 0;
        call_keep_locked(c);
        size_t frame_len = c->len;
        uint64_t corr = c->correlation;   /* c may be answered, and gone, once the message is read */
        uint8_t* frame = (uint8_t*)malloc(frame_len);
        if (frame == NULL) {
            /* out of memory: it stays held, in its place, and the rest with it */
            kqvm_remote_call_t* back = call_take_locked(corr, KQVM_REMOTE_LOOPBACK, number);
            if (back != NULL) {
                back->next = h->calls;
                h->calls = back;
                h->bytes += back->len;
            }
            int64_t left = held_left_locked(url);
            pal_mutex_unlock(g_mutex);
            return left;
        }
        memcpy(frame, c->bytes, frame_len);
        pal_mutex_unlock(g_mutex);
        int full = 0;
        on_message_in(KQVM_REMOTE_LOOPBACK, frame + 5, frame_len - 5, &full);
        free(frame);
        if (full) {
            /* the actor's mailbox has no room: the call goes back to the head of the calls held,
             * and the rest stays held behind it */
            pal_mutex_lock(g_mutex);
            kqvm_remote_call_t* back = call_take_locked(corr, KQVM_REMOTE_LOOPBACK, number);
            kqvm_remote_hold_t* now = hold_of_locked(url);
            if (back != NULL && now != NULL) {
                back->link = 0;
                back->frame = 0;
                back->next = now->calls;
                now->calls = back;
                now->bytes += back->len;
                back = NULL;
            }
            int64_t left = held_left_locked(url);
            pal_mutex_unlock(g_mutex);
            if (back != NULL) held_call_fail(back, "the actor cannot be reached: the call was held, and its identity is held no more", "");
            return left;
        }
    }
}

int64_t kqvm_remote_fail(const char* url, int reason) {
    if (g_mutex == NULL || url == NULL) return 0;
    kqvm_remote_hold_t* gone = NULL;
    pal_mutex_lock(g_mutex);
    for (kqvm_remote_hold_t** at = &g_holds; *at != NULL;) {
        kqvm_remote_hold_t* h = *at;
        if (strcmp(h->url, url) == 0) {
            *at = h->next;
            h->next = gone;
            gone = h;
        } else {
            at = &h->next;
        }
    }
    pal_mutex_unlock(g_mutex);
    switch (reason) {
    case KQVM_REMOTE_FAIL_STALE:
        return holds_fail(gone, NULL, NULL);
    case KQVM_REMOTE_FAIL_FACTORY:
        return holds_fail(gone, "the actor cannot be reached: the call was held, and the factory that makes the actor failed",
                          "the factory of the actor failed");
    case KQVM_REMOTE_FAIL_NO_NODE:
        return holds_fail(gone, "the actor cannot be reached: the call was held, and no node accepts the actor",
                          "no node accepts the actor");
    default:
        return holds_fail(gone, "the actor cannot be reached: the call was held, and nothing of it was handled", NULL);
    }
}

static void remote_on_lost(uint64_t link, int status, void* arg) {
    (void)status;
    (void)arg;
    if (g_mutex == NULL) return;
    char reason[KQVM_LINK_REASON_MAX];
    if (!kqvm_link_reason(link, reason, sizeof reason)) reason[0] = '\0';
    char peer[KQVM_LINK_NODE_MAX + 1];
    if (kqvm_link_peer(link, peer, sizeof peer)) member_absent(peer, reason);   /* its node absent from now on */
    pal_mutex_lock(g_mutex);
    cancels_purge_locked(kqvm_clock_monotonic_ns(), link);   /* their callers are gone with the link */
    pal_mutex_unlock(g_mutex);
    for (;;) {
        pal_mutex_lock(g_mutex);
        kqvm_remote_call_t* c = NULL;
        for (kqvm_remote_call_t** at = &g_calls; *at != NULL; at = &(*at)->next) {
            if ((*at)->link == link) {
                c = *at;
                *at = c->next;
                break;
            }
        }
        for (kqvm_remote_call_t** at = &g_quiet; c == NULL && *at != NULL; at = &(*at)->next) {
            if ((*at)->link == link) {
                c = *at;
                *at = c->next;
                break;
            }
        }
        pal_mutex_unlock(g_mutex);
        if (c == NULL) break;
        if (c->correlation == 0) {
            call_free(c);   /* a call without a reply, kept for a NOT-HERE: nobody to tell */
            continue;
        }
        call_fail_unreachable(c, "the link to the actor's node was lost", reason, KQVM_UNREACHABLE_MAY_HAVE_LEFT);
    }
}

/* ---- Nodes declared lost (Actor Mesh 4.7) ------------------------------------------------------ */

/* A node whose link was lost, not declared yet: declared lost at `until_ns` unless a link to it is
 * open by then. Under g_member_mutex. */
typedef struct kqvm_remote_absent {
    char* node;
    char* cause;                 /* why its link was lost */
    uint64_t until_ns;           /* on pal_time_monotonic_ns */
    struct kqvm_remote_absent* next;
} kqvm_remote_absent_t;

/* "4 s", or "300 ms": how a delay of the membership is said. */
static void member_span(uint32_t ms, char* out, size_t cap) {
    if (ms % 1000u == 0) {
        snprintf(out, cap, "%u s", (unsigned)(ms / 1000u));
    } else {
        snprintf(out, cap, "%u ms", (unsigned)ms);
    }
}

/* The node declared lost with `cause`: its proxies' watches told. */
static void member_declare(const char* node, const char* cause) {
    if (g_reg == NULL) return;
    size_t cap = strlen(node) + strlen(cause) + 32u;
    char* detail = (char*)malloc(cap);
    if (detail == NULL) return;
    snprintf(detail, cap, "node '%s' lost: %s", node, cause);
    (void)kqvm_actor_node_lost(g_reg, node, detail);
    free(detail);
}

static void absent_free(kqvm_remote_absent_t* a) {
    free(a->node);
    free(a->cause);
    free(a);
}

/* Under g_member_mutex: the entry of `node` taken out; NULL for none. */
static kqvm_remote_absent_t* absent_take_locked(const char* node) {
    for (kqvm_remote_absent_t** at = &g_absent; *at != NULL; at = &(*at)->next) {
        if (strcmp((*at)->node, node) == 0) {
            kqvm_remote_absent_t* a = *at;
            *at = a->next;
            return a;
        }
    }
    return NULL;
}

/* The membership's thread: each absent node, at its time, declared lost or forgotten. */
static void member_run(void* arg) {
    (void)arg;
    pal_mutex_lock(g_member_mutex);
    while (!g_member_stop) {
        uint64_t now = pal_time_monotonic_ns();
        kqvm_remote_absent_t* due = NULL;
        uint64_t next = 0;
        for (kqvm_remote_absent_t** at = &g_absent; *at != NULL;) {
            kqvm_remote_absent_t* a = *at;
            if (a->until_ns <= now) {
                *at = a->next;
                a->next = due;
                due = a;
            } else {
                if (next == 0 || a->until_ns < next) next = a->until_ns;
                at = &a->next;
            }
        }
        if (due != NULL) {
            pal_mutex_unlock(g_member_mutex);
            while (due != NULL) {
                kqvm_remote_absent_t* a = due;
                due = a->next;
                if (kqvm_link_to(a->node) == 0) {
                    /* no link to it came back in time */
                    char span[32];
                    member_span(kqvm_runtime_config_retired_after_ms(), span, sizeof span);
                    size_t cap = strlen(a->cause) + 64u;
                    char* cause = (char*)malloc(cap);
                    if (cause != NULL) {
                        snprintf(cause, cap, "%s; no new link within %s", a->cause, span);
                        member_declare(a->node, cause);
                        free(cause);
                    }
                }
                absent_free(a);
            }
            pal_mutex_lock(g_member_mutex);
            continue;
        }
        if (next == 0) {
            pal_cond_wait(g_member_cond, g_member_mutex);
        } else {
            (void)pal_cond_timedwait(g_member_cond, g_member_mutex, next);
        }
    }
    pal_mutex_unlock(g_member_mutex);
}

/* The link to `node` lost, `cause` why: the node absent from now on, declared lost after
 * retired_after unless a link to it opens meanwhile. A later loss puts its time off. */
static void member_absent(const char* node, const char* cause) {
    if (g_member_mutex == NULL || node == NULL || node[0] == '\0') return;
    kqvm_remote_absent_t* a = (kqvm_remote_absent_t*)calloc(1, sizeof *a);
    if (a != NULL) {
        a->node = strdup(node);
        a->cause = strdup(cause != NULL && cause[0] != '\0' ? cause : "its link was lost");
    }
    if (a == NULL || a->node == NULL || a->cause == NULL) {
        if (a != NULL) absent_free(a);
        return;
    }
    a->until_ns = pal_time_monotonic_ns() + (uint64_t)kqvm_runtime_config_retired_after_ms() * 1000000u;
    pal_mutex_lock(g_member_mutex);
    if (g_member_stop) {
        pal_mutex_unlock(g_member_mutex);
        absent_free(a);
        return;
    }
    kqvm_remote_absent_t* old = absent_take_locked(node);
    a->next = g_absent;
    g_absent = a;
    if (g_member_thread == NULL) g_member_thread = pal_thread_create(member_run, NULL);
    pal_cond_broadcast(g_member_cond);
    pal_mutex_unlock(g_member_mutex);
    if (old != NULL) absent_free(old);
}

int kqvm_remote_declare_lost(const char* node, const char* cause) {
    if (g_member_mutex == NULL || node == NULL || node[0] == '\0') return 0;
    pal_mutex_lock(g_member_mutex);
    kqvm_remote_absent_t* old = absent_take_locked(node);
    pal_mutex_unlock(g_member_mutex);
    if (old != NULL) absent_free(old);
    member_declare(node, cause != NULL ? cause : "");
    return 1;
}

void kqvm_remote_stop(void) {
    if (g_loop_mutex != NULL) {
        pal_mutex_lock(g_loop_mutex);
        g_loop_stop = 1;
        pal_thread_t* lt = g_loop_thread;
        g_loop_thread = NULL;
        pal_cond_broadcast(g_loop_cond);
        pal_mutex_unlock(g_loop_mutex);
        if (lt != NULL) pal_thread_join(lt);
        pal_mutex_lock(g_loop_mutex);
        while (g_loop_head != NULL) {
            loop_frame_t* f = g_loop_head;
            g_loop_head = f->next;
            free(f->bytes);
            free(f);
        }
        g_loop_tail = NULL;
        g_loop_bytes = 0;
        pal_mutex_unlock(g_loop_mutex);
    }
    if (g_member_mutex == NULL) return;
    pal_mutex_lock(g_member_mutex);
    g_member_stop = 1;
    pal_thread_t* t = g_member_thread;
    g_member_thread = NULL;
    pal_cond_broadcast(g_member_cond);
    pal_mutex_unlock(g_member_mutex);
    if (t != NULL) pal_thread_join(t);
    pal_mutex_lock(g_member_mutex);
    while (g_absent != NULL) {
        kqvm_remote_absent_t* a = g_absent;
        g_absent = a->next;
        absent_free(a);
    }
    pal_mutex_unlock(g_member_mutex);
}


/* ---- The wait chain ----------------------------------------------------------------------------- */

/* A chain as a message from another node keeps it: a first line, the origin of its deadline -- the
 * name of the actor whose own delay set it, a tab, that delay in ms --, then one line per key of
 * the chain, the first caller first: the key, a tab, the name it shows by. Each line ends by '\n'. */
#define KQVM_REMOTE_ORIGIN_MAX (KQVM_REMOTE_URL_MAX + 32u)   /* an origin line, its '\n' apart */
#define KQVM_REMOTE_CHAIN_LINES_MAX (KQVM_FRAME_MAX_CHAIN * 2u * (KQVM_REMOTE_URL_MAX + 1u))
#define KQVM_REMOTE_CHAIN_CAP (KQVM_REMOTE_ORIGIN_MAX + 1u + KQVM_REMOTE_CHAIN_LINES_MAX)

void kqvm_remote_set_chain(kqvm_actor_t* actor, const char* chain) {
    if (actor->msg_chain == NULL && chain == NULL) return;   /* the common case: nothing to lock */
    char* copy = chain != NULL ? strdup(chain) : NULL;
    if (g_mutex != NULL) pal_mutex_lock(g_mutex);
    char* old = actor->msg_chain;
    actor->msg_chain = copy;
    if (old != NULL && copy == NULL && g_chained > 0) g_chained--;
    if (old == NULL && copy != NULL) g_chained++;
    if (g_mutex != NULL) pal_mutex_unlock(g_mutex);
    free(old);
}

/* The line at `s` of a chain: its two parts, split at its tab (`b` empty without one); the next
 * line, or NULL at the end. */
static const char* chain_line(const char* s, const char** a, size_t* alen, const char** b, size_t* blen) {
    if (s == NULL || *s == '\0') return NULL;
    const char* end = strchr(s, '\n');
    size_t len = end != NULL ? (size_t)(end - s) : strlen(s);
    const char* tab = memchr(s, '\t', len);
    *a = s;
    *alen = tab != NULL ? (size_t)(tab - s) : len;
    *b = tab != NULL ? tab + 1 : s + len;
    *blen = tab != NULL ? len - *alen - 1u : 0;
    return s + len + (end != NULL ? 1u : 0u);
}

/* The key of the actor `id` in a wait chain: its identity's URL, else its name in this process. */
static int chain_key(kqvm_actor_registry_t* reg, uint64_t id, char* out, size_t cap) {
    uint64_t epoch = 0;
    if (kqvm_remote_identity_of(reg, id, out, cap, &epoch)) return 1;
    return kqvm_actor_local_name(id, out, cap) > 0;
}

/* The name the actor `id` shows by: its identity's URL, else its class's canonical name -- never
 * its name in its process (2.4 r. 10); the program, which has neither, as "the program". */
static void chain_name(kqvm_actor_registry_t* reg, const kqvm_rtti_table_t* rtti, uint64_t id, char* out, size_t cap) {
    uint64_t epoch = 0;
    if (kqvm_remote_identity_of(reg, id, out, cap, &epoch)) return;
    kqvm_actor_t* a = id != KQVM_ACTOR_ROOT_ID ? kqvm_actor_lookup(reg, id) : NULL;
    const char* cls = a != NULL ? type_name(rtti, a->class_type_id) : NULL;
    snprintf(out, cap, "%s", cls != NULL ? cls : "the program");
}

/* A line `a`, a tab, `b` added to the chain in `buf` (`*used` bytes, `*count` keys). */
static void chain_add(char* buf, size_t* used, uint16_t* count, const char* a, size_t alen, const char* b, size_t blen) {
    if (alen == 0 || *count >= KQVM_FRAME_MAX_CHAIN || *used + alen + blen + 3u > KQVM_REMOTE_CHAIN_LINES_MAX) return;
    memcpy(buf + *used, a, alen);
    buf[*used + alen] = '\t';
    memcpy(buf + *used + alen + 1u, b, blen);
    buf[*used + alen + 1u + blen] = '\n';
    *used += alen + blen + 2u;
    buf[*used] = '\0';
    (*count)++;
}

/* The wait chain of `sender` (3.5 r. 20) into `buf` (KQVM_REMOTE_CHAIN_CAP bytes), as a message keeps
 * it: for each actor that waits on the sender, directly or through others, the first caller first,
 * the chain its message came with from another node, then the actor's own key -- unless
 * `received_only`, which keeps the chains come from other nodes only. Its origin line is the
 * nearest such chain's: the deadline the sender runs under came with it. Its count of keys. */
static uint16_t chain_build(kqvm_actor_registry_t* reg, const kqvm_rtti_table_t* rtti, uint64_t sender, int received_only, char* buf) {
    uint64_t ids[KQVM_FRAME_MAX_CHAIN];
    size_t n = kqvm_actor_registry_waiters_of(reg, sender, ids, KQVM_FRAME_MAX_CHAIN);
    char origin[KQVM_REMOTE_ORIGIN_MAX] = "\t0";
    char* lines = buf + KQVM_REMOTE_ORIGIN_MAX + 1u;   /* the keys, after room left for the origin */
    size_t used = 0;
    uint16_t count = 0;
    lines[0] = '\0';
    for (size_t i = n; i-- > 0;) {
        kqvm_actor_t* a = ids[i] != KQVM_ACTOR_ROOT_ID ? kqvm_actor_lookup(reg, ids[i]) : NULL;
        if (a != NULL) {
            if (g_mutex != NULL) pal_mutex_lock(g_mutex);
            const char *x, *y;
            size_t xl, yl;
            const char* s = chain_line(a->msg_chain, &x, &xl, &y, &yl);   /* its origin line */
            if (s != NULL) {
                snprintf(origin, sizeof origin, "%.*s\t%.*s", (int)xl, x, (int)yl, y);
                for (const char* t; (t = chain_line(s, &x, &xl, &y, &yl)) != NULL; s = t) {
                    chain_add(lines, &used, &count, x, xl, y, yl);
                }
            }
            if (g_mutex != NULL) pal_mutex_unlock(g_mutex);
        }
        char key[KQVM_REMOTE_URL_MAX], name[KQVM_REMOTE_URL_MAX];
        if (!received_only && chain_key(reg, ids[i], key, sizeof key)) {
            chain_name(reg, rtti, ids[i], name, sizeof name);
            chain_add(lines, &used, &count, key, strlen(key), name, strlen(name));
        }
    }
    size_t olen = strlen(origin);
    memmove(buf + olen + 1u, lines, used + 1u);
    memcpy(buf, origin, olen);
    buf[olen] = '\n';
    return count;
}

/* The origin of the chain `buf`: its name into `out` (empty for none), its delay in ms. */
static uint64_t chain_origin(const char* buf, char* out, size_t cap) {
    const char *a, *b;
    size_t al, bl;
    out[0] = '\0';
    if (chain_line(buf, &a, &al, &b, &bl) == NULL) return 0;
    snprintf(out, cap, "%.*s", (int)al, a);
    return strtoull(b, NULL, 10);
}

/* 1 when `key` is one of the keys of the chain `buf`. */
static int chain_has(const char* buf, const char* key) {
    size_t klen = strlen(key);
    const char *a, *b;
    size_t al, bl;
    const char* s = chain_line(buf, &a, &al, &b, &bl);   /* past its origin line */
    for (const char* t; s != NULL && (t = chain_line(s, &a, &al, &b, &bl)) != NULL; s = t) {
        if (al == klen && memcmp(a, key, al) == 0) return 1;
    }
    return 0;
}

/* The names of the chain `buf`, then `target`, joined by " -> " into `out`. */
static void chain_text(const char* buf, const char* target, char* out, size_t cap) {
    size_t used = 0;
    out[0] = '\0';
    const char *a, *b;
    size_t al, bl;
    const char* s = chain_line(buf, &a, &al, &b, &bl);   /* past its origin line */
    for (const char* t; s != NULL && used < cap && (t = chain_line(s, &a, &al, &b, &bl)) != NULL; s = t) {
        used += (size_t)snprintf(out + used, cap - used, "%.*s -> ", (int)bl, b);
    }
    if (used < cap) (void)snprintf(out + used, cap - used, "%s", target);
}

/* The deadlock the chain `buf` closes on `target` (shown as `target_name`): its text into
 * `cpu->crossing_refused`. */
static void chain_refuse(kqvm_cpu_t* cpu, const char* buf, const char* target_name) {
    char text[sizeof cpu->crossing_refused];
    chain_text(buf, target_name, text, sizeof text);
    snprintf(cpu->crossing_refused, sizeof cpu->crossing_refused, "deadlock: %s", text);
    cpu->post_refusal = KQVM_REFUSAL_DEADLOCK;
}

char* kqvm_remote_timeout_describe(kqvm_cpu_t* cpu, uint64_t target, uint32_t limit_ms, int inherited, char* text,
                                  size_t text_cap, char* origin, size_t origin_cap) {
    kqvm_actor_registry_t* reg = cpu->actor_registry;
    text[0] = '\0';
    origin[0] = '\0';
    if (reg == NULL) return NULL;
    char* buf = (char*)malloc(KQVM_REMOTE_CHAIN_CAP);
    char* names = (char*)malloc(KQVM_REMOTE_CHAIN_LINES_MAX + KQVM_REMOTE_URL_MAX + 2u);
    if (buf == NULL || names == NULL) {
        free(buf);
        free(names);
        return NULL;
    }
    uint64_t sender = cpu->actor_id != 0 ? cpu->actor_id : KQVM_ACTOR_ROOT_ID;
    (void)chain_build(reg, cpu->rtti, sender, 0, buf);
    char target_name[KQVM_REMOTE_URL_MAX] = "";
    if (target != 0) chain_name(reg, cpu->rtti, target, target_name, sizeof target_name);
    uint64_t origin_ms = limit_ms;
    if (inherited == 1) {
        origin_ms = chain_origin(buf, origin, origin_cap);
    } else {
        chain_name(reg, cpu->rtti, sender, origin, origin_cap);
    }
    /* chain(): the names, the first caller first, then the actor called */
    size_t used = 0;
    const char *a, *b;
    size_t al, bl;
    const char* s = chain_line(buf, &a, &al, &b, &bl);   /* past its origin line */
    for (const char* t; s != NULL && (t = chain_line(s, &a, &al, &b, &bl)) != NULL; s = t) {
        memcpy(names + used, b, bl);
        used += bl;
        names[used++] = '\n';
    }
    if (target_name[0] != '\0') used += (size_t)snprintf(names + used, KQVM_REMOTE_URL_MAX + 1u, "%s\n", target_name);
    names[used] = '\0';
    char shown[KQVM_REMOTE_NAME_MAX];
    chain_text(buf, target_name[0] != '\0' ? target_name : "?", shown, sizeof shown);
    if (inherited == 1) {
        snprintf(text, text_cap, "call timed out after %u ms: a deadline inherited from %s (within %llu ms); chain: %s",
                 (unsigned)limit_ms, origin[0] != '\0' ? origin : "the chain of callers", (unsigned long long)origin_ms,
                 shown);
    } else if (inherited == 2) {
        snprintf(text, text_cap, "call timed out after %u ms (the remote default); chain: %s", (unsigned)limit_ms, shown);
    } else {
        snprintf(text, text_cap, "call timed out after %u ms (its own limit); chain: %s", (unsigned)limit_ms, shown);
    }
    free(buf);
    return names;
}

int kqvm_remote_closes_chain(kqvm_cpu_t* cpu, uint64_t target_id) {
    if (g_mutex == NULL) return 0;
    if (g_mutex != NULL) pal_mutex_lock(g_mutex);
    uint32_t chained = g_chained;
    pal_mutex_unlock(g_mutex);
    if (chained == 0) return 0;   /* no handling from another node runs: a cycle is the local graph's */
    char key[KQVM_REMOTE_URL_MAX];
    if (!chain_key(g_reg, target_id, key, sizeof key)) return 0;
    char* buf = (char*)malloc(KQVM_REMOTE_CHAIN_CAP);
    if (buf == NULL) return 0;
    uint64_t sender = cpu->actor_id != 0 ? cpu->actor_id : KQVM_ACTOR_ROOT_ID;
    (void)chain_build(g_reg, g_rtti, sender, 1, buf);
    int closes = chain_has(buf, key);
    if (closes) {
        char name[KQVM_REMOTE_URL_MAX];
        chain_name(g_reg, g_rtti, target_id, name, sizeof name);
        chain_refuse(cpu, buf, name);
    }
    free(buf);
    return closes;
}

/* ---- Going out --------------------------------------------------------------------------------- */

void kqvm_remote_abandon(uint64_t correlation) {
    if (g_mutex == NULL || correlation == 0) return;
    pal_mutex_lock(g_mutex);
    kqvm_remote_call_t* c = NULL;
    for (kqvm_remote_call_t** at = &g_calls; *at != NULL; at = &(*at)->next) {
        if ((*at)->correlation == correlation) {
            c = *at;
            *at = c->next;
            break;
        }
    }
    int held = 0;
    for (kqvm_remote_hold_t* h = g_holds; h != NULL && c == NULL; h = h->next) {
        for (kqvm_remote_call_t** at = &h->calls; *at != NULL; at = &(*at)->next) {
            if ((*at)->correlation == correlation) {
                /* held: its message is taken back, and the identity stays held */
                c = *at;
                *at = c->next;
                h->bytes -= c->len;
                held = 1;
                break;
            }
        }
    }
    pal_mutex_unlock(g_mutex);
    if (c == NULL) return;   /* not a call to another node, or answered already */
    if (held) {
        call_free(c);   /* nothing of it is on a node that would read a CANCEL */
        return;
    }
    kqvm_frame_buf_t b;
    kqvm_frame_buf_init(&b);
    kqvm_frame_write_cancel(&b, c->call_id, strlen(c->call_id));
    write_control(c->link, &b);
    call_free(c);
}

/* Under g_mutex: the next number of the sequence of `sender` (0: the senders without identity) to
 * the actor of identity `url` (from 1): one for all the references to it, at any epoch -- the node
 * that reads them keeps one per sender and actor, and a reference its held calls were delivered
 * by may name the actor as another one does. */
static uint64_t seq_next_locked(uint64_t sender, const char* url) {
    for (kqvm_remote_seq_t* s = g_out_seqs; s != NULL; s = s->next) {
        if (s->a == sender && strcmp(s->sender, url) == 0) return ++s->number;
    }
    kqvm_remote_seq_t* s = (kqvm_remote_seq_t*)calloc(1, sizeof *s);
    char* to = strdup(url);
    if (s == NULL || to == NULL) {
        free(s);
        free(to);
        return 0;
    }
    s->a = sender;
    s->b = 0;
    s->sender = to;
    s->epoch = 0;
    s->number = 1;
    s->next = g_out_seqs;
    g_out_seqs = s;
    return 1;
}

static int refuse(kqvm_cpu_t* cpu, uint8_t refusal, const char* url, uint64_t proxy) {
    cpu->post_refusal = refusal;
    cpu->refused_proxy = proxy;
    snprintf(cpu->crossing_refused, sizeof cpu->crossing_refused, "%s", url);
    return KQVM_POST_UNCROSSABLE;
}

int kqvm_remote_post(kqvm_cpu_t* cpu, uint64_t proxy, uint64_t link, const char* url, uint64_t epoch,
                    const char* contract, uint64_t method, const kqvm_val_t* vals, uint32_t n,
                    kqvm_actor_msg_kind_t kind, uint64_t* out_correlation) {
    kqvm_remote_start(cpu);
    if (out_correlation != NULL) *out_correlation = 0;
    char type[KQVM_REMOTE_NAME_MAX], name[KQVM_REMOTE_NAME_MAX];
    kqvm_frame_message_t m;
    memset(&m, 0, sizeof m);
    if (!method_names(cpu->rtti, contract, method, type, name, m.signature)) {
        snprintf(cpu->crossing_refused, sizeof cpu->crossing_refused,
                 "the method has no name another node can read (a call through `%s`)", contract);
        cpu->post_refusal = KQVM_REFUSAL_CROSSING;
        return KQVM_POST_UNCROSSABLE;
    }
    /* an await carries its wait chain (3.5 r. 20), and one whose target is in it is not sent: it would
     * close a cycle of waits across nodes (2.4 r. 11); an async goes without. Both carry the origin
     * of their deadline: the sender when its own delay set it, else the one it inherits. */
    uint64_t waiting = cpu->actor_id != 0 ? cpu->actor_id : KQVM_ACTOR_ROOT_ID;   /* the sender, which will wait */
    char* chain = NULL;
    char origin[KQVM_REMOTE_URL_MAX];
    origin[0] = '\0';
    if (kind != KQVM_ACTOR_MSG_CALL) {
        chain = (char*)malloc(KQVM_REMOTE_CHAIN_CAP);
        if (chain == NULL) return KQVM_POST_FAILED;
        uint16_t keys = chain_build(g_reg, g_rtti, waiting, 0, chain);
        if (kind == KQVM_ACTOR_MSG_WAIT && chain_has(chain, url)) {
            chain_refuse(cpu, chain, url);
            free(chain);
            return KQVM_POST_UNCROSSABLE;
        }
        uint32_t own = kind == KQVM_ACTOR_MSG_WAIT ? cpu->post_own_ms : 0;
        uint32_t limit = kind == KQVM_ACTOR_MSG_WAIT ? cpu->post_delay_ms : kqvm_cpu_call_limit_ms(cpu, 0);
        if (own != 0 && own <= limit) {
            chain_name(g_reg, g_rtti, waiting, origin, sizeof origin);
            m.origin_ms = own;
        } else {
            m.origin_ms = chain_origin(chain, origin, sizeof origin);
        }
        m.origin.bytes = origin;
        m.origin.len = (uint32_t)strlen(origin);
        if (kind == KQVM_ACTOR_MSG_WAIT) {
            const char *a, *b;
            size_t al, bl;
            const char* s = chain_line(chain, &a, &al, &b, &bl);   /* past its origin line */
            uint16_t i = 0;
            for (const char* t; s != NULL && i < keys && (t = chain_line(s, &a, &al, &b, &bl)) != NULL; s = t, i++) {
                m.chain[i].bytes = a;
                m.chain[i].len = (uint32_t)al;
                m.names[i].bytes = b;
                m.names[i].len = (uint32_t)bl;
            }
            m.chain_count = i;
            m.name_count = i;
        }
    }
    /* the arguments written first: one without a writing fails the call, nothing sent (A.9 r. 21) */
    uint8_t* args = NULL;
    size_t args_len = 0;
    char why[160];
    cpu->post_refusal = KQVM_REFUSAL_CROSSING;   /* the writer says when a reference has no identity */
    if (!kqvm_frame_values_write(cpu, vals, n, &args, &args_len, why, sizeof why)) {
        snprintf(cpu->crossing_refused, sizeof cpu->crossing_refused, "%s", why);
        free(chain);
        return KQVM_POST_UNCROSSABLE;
    }
    uint64_t sender = cpu->actor_id != 0 ? cpu->actor_id : KQVM_ACTOR_ROOT_ID;
    uint64_t correlation = 0;
    if (kind != KQVM_ACTOR_MSG_CALL) {
        correlation = kqvm_actor_registry_new_correlation_id(cpu->actor_registry);
        if (correlation == 0) {
            pal_free(args);
            free(chain);
            return KQVM_POST_FAILED;
        }
        kqvm_actor_registry_set_reply_target(cpu->actor_registry, correlation, proxy);
    }
    /* a sender with an identity goes by it, under its own sequence; the senders without one share
     * their node's, one per actor's identity (3.5 r. 16 octies) */
    char sender_url[KQVM_REMOTE_URL_MAX];
    uint64_t sender_epoch = 0;
    int identified = sender != KQVM_ACTOR_ROOT_ID &&
                     kqvm_remote_identity_of(g_reg, sender, sender_url, sizeof sender_url, &sender_epoch);
    if (!identified) {
        sender_url[0] = '\0';
        sender_epoch = 0;
    }
    pal_mutex_lock(g_mutex);
    uint64_t sequence = seq_next_locked(identified ? sender : 0, url);
    int marked = g_marked != 0;   /* no reference is marked as held: nothing more is looked at */
    pal_mutex_unlock(g_mutex);
    const char* node = kqvm_link_node();
    m.frame = 0;   /* the link numbers it */
    m.target.bytes = url;
    m.target.len = (uint32_t)strlen(url);
    m.target_epoch = epoch;
    m.sender.bytes = sender_url;
    m.sender.len = (uint32_t)strlen(sender_url);
    m.sender_epoch = sender_epoch;
    m.sequence = sequence;
    m.type.bytes = type;
    m.type.len = (uint32_t)strlen(type);
    m.method.bytes = name;
    m.method.len = (uint32_t)strlen(name);
    m.call_kind = kind == KQVM_ACTOR_MSG_WAIT ? 2u : kind == KQVM_ACTOR_MSG_ASYNC ? 3u : 1u;
    m.correlation = correlation;
    /* the delay its caller waits, as a duration */
    m.delay_ms = kind == KQVM_ACTOR_MSG_WAIT    ? cpu->post_delay_ms
                 : kind == KQVM_ACTOR_MSG_ASYNC ? kqvm_cpu_call_limit_ms(cpu, 0)
                                               : 0;
    /* its call id, drawn now, with or without a reply (frames.md, "The delay, the call id and CANCEL"): the same when a NOT-HERE
     * sends it again, the one its CANCEL names; and its trace, the sender's under a span of its own */
    char call_id[KQVM_CALL_ID_HEX + 1];
    uint8_t id[KQVM_CALL_ID_BYTES];
    char* trace = kqvm_trace_child(cpu->msg_trace);
    if (!kqvm_call_id_draw(id) || (cpu->msg_trace != NULL && trace == NULL)) {
        free(trace);
        pal_free(args);
        free(chain);
        if (correlation != 0) kqvm_actor_registry_discard_reply(cpu->actor_registry, correlation);
        return KQVM_POST_FAILED;
    }
    kqvm_call_id_hex(id, call_id);
    m.call_id.bytes = call_id;
    m.call_id.len = KQVM_CALL_ID_HEX;
    size_t state_len = 0;
    const char* state = kqvm_trace_state(trace, &state_len);
    m.traceparent.bytes = trace != NULL ? trace : "";
    m.traceparent.len = trace != NULL ? KQVM_TRACEPARENT_LEN : 0;
    m.tracestate.bytes = state;
    m.tracestate.len = (uint32_t)state_len;
    /* its caller as the runtime knows it (7.6 r. 14): the program or the actor that sends, by its URL
     * when it has one, and what the program gave as its package and namespace; the node that reads
     * it puts in `principal` what its link proved, whatever is written here */
    const char* package = kqvm_link_package();
    const char* namespace_ = kqvm_link_namespace();
    m.caller.kind = sender == KQVM_ACTOR_ROOT_ID ? KQVM_REMOTE_CALLER_PROGRAM : KQVM_REMOTE_CALLER_ACTOR;
    m.caller.package.bytes = package;
    m.caller.package.len = (uint32_t)strlen(package);
    m.caller.namespace_.bytes = namespace_;
    m.caller.namespace_.len = (uint32_t)strlen(namespace_);
    m.caller.node.bytes = node;
    m.caller.node.len = (uint32_t)strlen(node);
    m.caller.actor.bytes = sender_url;
    m.caller.actor.len = (uint32_t)strlen(sender_url);
    /* the call context of Koloq (2.4 r. 13 ter): the values the sender's handling inherited or set, and
     * its cancellation, which a call without a reply does not carry -- nobody waits for it */
    const kqvm_call_context_t* ctx = cpu->call_ctx;
    m.value_count = 0;
    for (uint8_t i = 0; ctx != NULL && i < ctx->count && i < KQVM_FRAME_MAX_VALUES; i++) {
        m.keys[i].bytes = ctx->values[i].key;
        m.keys[i].len = ctx->values[i].key_len;
        m.values[i].bytes = ctx->values[i].value;
        m.values[i].len = ctx->values[i].value_len;
        m.value_count++;
    }
    m.cancelled = kind != KQVM_ACTOR_MSG_CALL && kqvm_cancel_token_cancelled(cpu->call_token) ? 1u : 0u;
    m.arg_count = n;
    m.args = args;
    m.args_len = args_len;
    kqvm_frame_buf_t b;
    kqvm_frame_buf_init(&b);
    kqvm_frame_write_message(&b, &m);
    pal_free(args);
    free(chain);
    free(trace);
    int result = KQVM_POST_DONE;
    if (b.failed) {
        kqvm_frame_buf_free(&b);
        result = KQVM_POST_FAILED;
    } else if (b.len > KQVM_LINK_MESSAGE_MAX) {
        kqvm_frame_buf_free(&b);
        result = refuse(cpu, KQVM_REFUSAL_TOO_LARGE, url, proxy);
    } else {
        /* the call waiting is known before its MESSAGE can be answered; while a reference is
         * marked as held, a call without a reply is kept too, whatever its reference, for the
         * NOT-HERE that may answer it once its identity is held: it is held with the others, at
         * its place, where it would be lost (until its frame is acknowledged: quiet_purge_locked) */
        uint64_t holder = marked ? holder_of(cpu->actor_registry, proxy) : 0;
        kqvm_remote_call_t* c = NULL;
        if (correlation != 0 || marked) {
            c = (kqvm_remote_call_t*)calloc(1, sizeof *c);
            char* target = strdup(url);
            if (c == NULL || target == NULL) {
                free(c);
                free(target);
                kqvm_frame_buf_free(&b);
                if (correlation != 0) kqvm_actor_registry_discard_reply(cpu->actor_registry, correlation);
                return KQVM_POST_FAILED;
            }
            c->correlation = correlation;
            c->link = link;
            c->frame = 0;
            c->target = target;
            c->proxy = proxy;
            c->bytes = (uint8_t*)malloc(b.len);   /* kept to be sent again after a NOT-HERE, or held; none, neither */
            if (c->bytes != NULL) {
                memcpy(c->bytes, b.data, b.len);
                c->len = b.len;
            }
            c->redirects = 0;
            const kqvm_type_desc_t* f = method_signature(cpu->rtti, kqvm_rtti_find_type_by_name(cpu->rtti, type), name);
            c->result = f != NULL ? f->element_type_id : 0;
            memcpy(c->call_id, call_id, sizeof c->call_id);
            c->written_ns = kqvm_clock_monotonic_ns();
            c->epoch = epoch;
        }
        /* Known and numbered before any answer is looked up: once the frame is queued, its REPLY may
         * free the call, and its REFUSAL names it by the number. The link never calls back here. */
        int posted = KQVM_LINK_POST_NOT_OPEN;
        int held = 0, held_full = 0;
        uint64_t notice = 0, place_epoch = epoch;
        pal_mutex_lock(g_mutex);
        if (c != NULL) c->order = ++g_order;
        if (marked) quiet_purge_locked();
        int unwritten = 0;
        kqvm_remote_hold_t* joined = marked && c != NULL ? hold_of_locked(url) : NULL;
        if (joined != NULL) {
            /* its identity is held: this call joins the others, behind them, whatever proxy it goes
             * by and whatever link is open -- its sequence comes after theirs */
            kqvm_frame_buf_free(&b);
        } else if (holder != 0 && kqvm_actor_proxy_place(cpu->actor_registry, proxy, &link, &place_epoch) &&
                   place_epoch != epoch) {
            /* its held calls were delivered since its route was read: the reference names its actor
             * at another epoch, by another link, and this call goes there as they did, behind them */
            kqvm_frame_buf_free(&b);
            uint8_t* again = c->bytes != NULL && call_readdress(c, place_epoch) ? (uint8_t*)malloc(c->len) : NULL;
            if (again != NULL) {
                memcpy(again, c->bytes, c->len);
                uint64_t number = 0;
                posted = link_post_to(link, again, c->len, &number);
                if (posted == KQVM_LINK_POST_QUEUED) {
                    c->link = link;
                    c->frame = number;
                    call_keep_locked(c);
                }
            } else {
                unwritten = 1;
            }
        } else {
            uint64_t number = 0;
            posted = link_post_to(link, b.data, b.len, &number);   /* the bytes are the link's now */
            if (posted == KQVM_LINK_POST_QUEUED && c != NULL) {
                c->frame = number;
                call_keep_locked(c);
            }
        }
        if (posted == KQVM_LINK_POST_NOT_OPEN && (holder != 0 || joined != NULL) && !unwritten) {
            /* nothing leads to its node: held for its holder instead of refused */
            if (joined != NULL) holder = joined->holder;
            int kept = c->bytes != NULL ? hold_add_locked(proxy, holder, url, link, c, &notice) : KQVM_HOLD_FAILED;
            held = kept == KQVM_HOLD_KEPT;
            held_full = kept == KQVM_HOLD_FULL;
            unwritten = kept == KQVM_HOLD_FAILED;
        }
        pal_mutex_unlock(g_mutex);
        hold_tell(holder, notice, url);
        if (posted != KQVM_LINK_POST_QUEUED && !held) {
            if (c != NULL) call_free(c);
            if (correlation != 0) kqvm_actor_registry_discard_reply(cpu->actor_registry, correlation);
            if (unwritten) {
                result = KQVM_POST_FAILED;   /* out of memory: neither sent nor held */
            } else if (held_full) {
                /* the calls held for its node are at their bound: raised whatever the call's form */
                result = refuse(cpu, KQVM_REFUSAL_HELD_FULL, url, proxy);
            } else {
                result = kind == KQVM_ACTOR_MSG_CALL ? KQVM_POST_REFUSED
                                                    : refuse(cpu, posted == KQVM_LINK_POST_SATURATED ? KQVM_REFUSAL_SATURATED
                                                                                                    : KQVM_REFUSAL_UNREACHABLE,
                                                             url, proxy);
                if (kind == KQVM_ACTOR_MSG_CALL) (void)kqvm_actor_proxy_count_dropped(cpu->actor_registry, proxy);
            }
            correlation = 0;
        }
    }
    if (result == KQVM_POST_DONE && out_correlation != NULL) *out_correlation = correlation;
    return result;
}

/* ---- Coming in --------------------------------------------------------------------------------- */

static void write_control(uint64_t link, kqvm_frame_buf_t* b) {
    if (!b->failed) (void)link_send_to(link, b->data, b->len);
    kqvm_frame_buf_free(b);
}

/* A REFUSAL advising `retry_after_ms` before calling again (0 for none). */
static void send_refusal_after(uint64_t link, uint64_t frame, uint8_t reason, const char* text, uint64_t retry_after_ms) {
    kqvm_frame_buf_t b;
    kqvm_frame_buf_init(&b);
    kqvm_frame_write_refusal(&b, frame, reason, text, strlen(text), retry_after_ms);
    write_control(link, &b);
}

static void send_refusal(uint64_t link, uint64_t frame, uint8_t reason, const char* text) {
    send_refusal_after(link, frame, reason, text, 0);
}

/* Under g_mutex: whether the message `sequence` of `sender` at `epoch` to `actor` by `link` comes
 * in order -- then taken as the last one; a later epoch opens a sequence anew (3.5 r. 16 octies). */
static int seq_in_order_locked(uint64_t link, const kqvm_frame_str_t* sender, uint64_t epoch, uint64_t actor,
                               uint64_t sequence) {
    for (kqvm_remote_seq_t* s = g_in_seqs; s != NULL; s = s->next) {
        if (s->a != link || s->b != actor || strlen(s->sender) != sender->len ||
            memcmp(s->sender, sender->bytes, sender->len) != 0) {
            continue;
        }
        if (epoch > s->epoch) {
            s->epoch = epoch;
            s->number = sequence;
            return 1;
        }
        if (epoch < s->epoch || sequence <= s->number) return 0;
        s->number = sequence;
        return 1;
    }
    kqvm_remote_seq_t* s = (kqvm_remote_seq_t*)calloc(1, sizeof *s);
    char* who = (char*)malloc(sender->len + 1u);
    if (s == NULL || who == NULL) {
        free(s);
        free(who);
        return 1;   /* not kept: taken as it comes */
    }
    memcpy(who, sender->bytes, sender->len);
    who[sender->len] = '\0';
    s->a = link;
    s->b = actor;
    s->sender = who;
    s->epoch = epoch;
    s->number = sequence;
    s->next = g_in_seqs;
    g_in_seqs = s;
    return 1;
}

/* ---- The caller of a message (lang.actor.call_origin) ------------------------------------------ */

#define KQVM_REMOTE_CALLER_PARTS 10u   /* the strings of a caller after its kind (7.6 r. 14) */

/* The text of a caller: its kind, a digit, then each of its ten strings after a U+001F, in the order
 * of 7.6 r. 14. NULL when out of memory, or when a part holds a U+001F or a NUL, which would part it
 * otherwise. */
static char* caller_compose(uint8_t kind, const kqvm_frame_str_t parts[KQVM_REMOTE_CALLER_PARTS]) {
    size_t total = 2u;
    for (unsigned i = 0; i < KQVM_REMOTE_CALLER_PARTS; i++) {
        if (parts[i].len > 0 && (memchr(parts[i].bytes, 0x1F, parts[i].len) != NULL ||
                                 memchr(parts[i].bytes, 0, parts[i].len) != NULL)) {
            return NULL;
        }
        total += 1u + parts[i].len;
    }
    char* text = (char*)malloc(total);
    if (text == NULL) return NULL;
    size_t used = 0;
    text[used++] = (char)('0' + kind);
    for (unsigned i = 0; i < KQVM_REMOTE_CALLER_PARTS; i++) {
        text[used++] = 0x1F;
        if (parts[i].len > 0) memcpy(text + used, parts[i].bytes, parts[i].len);
        used += parts[i].len;
    }
    text[used] = '\0';
    return text;
}

static kqvm_frame_str_t caller_part(const char* s) {
    kqvm_frame_str_t p;
    p.bytes = s;
    p.len = (uint32_t)strlen(s);
    return p;
}

/* The caller of a MESSAGE read from `link`: the frame's, with the user the link proved as its
 * principal. */
static char* caller_text(uint64_t link, const kqvm_frame_caller_t* c) {
    char user[KQVM_LINK_USER_MAX + 1];
    if (!link_peer_user_of(link, user, sizeof user)) user[0] = '\0';
    kqvm_frame_str_t parts[KQVM_REMOTE_CALLER_PARTS] = {
        c->package, c->application, c->signer, c->level, c->namespace_, c->node, c->actor,
        caller_part(user), c->user, c->user_namespace};
    return caller_compose(c->kind, parts);
}

char* kqvm_remote_caller_of(kqvm_actor_registry_t* reg, int in_message, uint64_t sender) {
    uint8_t kind = !in_message || sender == KQVM_ACTOR_ROOT_ID ? KQVM_REMOTE_CALLER_PROGRAM
                   : sender == KQVM_ACTOR_NO_SENDER            ? KQVM_REMOTE_CALLER_RUNTIME
                                                               : KQVM_REMOTE_CALLER_ACTOR;
    char url[KQVM_REMOTE_URL_MAX];
    uint64_t epoch = 0;
    url[0] = '\0';
    if (kind == KQVM_REMOTE_CALLER_ACTOR && !kqvm_remote_identity_of(reg, sender, url, sizeof url, &epoch)) url[0] = '\0';
    /* the runtime is no code of a package: only the node it runs on */
    int code = kind != KQVM_REMOTE_CALLER_RUNTIME;
    kqvm_frame_str_t parts[KQVM_REMOTE_CALLER_PARTS] = {
        caller_part(code ? kqvm_link_package() : ""), caller_part(""), caller_part(""), caller_part(""),
        caller_part(code ? kqvm_link_namespace() : ""), caller_part(kqvm_link_node()), caller_part(url),
        caller_part(""), caller_part(""), caller_part("")};
    return caller_compose(kind, parts);
}

/* The sender of the MESSAGE `m` come by `link`, as `self.sender()` gives it: the proxy of the actor
 * that sent it, by its identity and epoch, going by `link` -- one proxy for an identity and an
 * epoch, the one a reference by identity gives too (net.link.remote); KQVM_ACTOR_NO_SENDER for a
 * sender without an identity (the program, an actor not bound). The identity is what the other node
 * wrote: never an actor of this node, whose identity a message from another cannot claim. */
static uint64_t remote_sender(uint64_t link, const kqvm_frame_message_t* m) {
    char url[KQVM_REMOTE_URL_MAX];
    if (m->sender.len == 0 || m->sender.len >= sizeof url) return KQVM_ACTOR_NO_SENDER;
    memcpy(url, m->sender.bytes, m->sender.len);
    url[m->sender.len] = '\0';
    if (kqvm_remote_bound(url) != KQVM_ACTOR_NIL) return KQVM_ACTOR_NO_SENDER;
    uint64_t proxy = kqvm_remote_reference(g_reg, link, url, m->sender_epoch, "");
    return proxy != KQVM_ACTOR_NIL ? proxy : KQVM_ACTOR_NO_SENDER;
}

/* A MESSAGE read on `link`. By the loopback, and `full` given, a message that finds its actor's
 * mailbox full is neither refused nor answered: *full is set, and the caller keeps it. */
static void on_message_in(uint64_t link, const uint8_t* body, size_t len, int* full) {
    kqvm_frame_message_t* m = (kqvm_frame_message_t*)malloc(sizeof *m);
    if (m == NULL) return;
    if (kqvm_frame_read_message(body, len, m) != KQVM_FRAME_OK) {
        uint64_t frame = len >= 8 ? (uint64_t)body[0] | ((uint64_t)body[1] << 8) | ((uint64_t)body[2] << 16) |
                                        ((uint64_t)body[3] << 24) | ((uint64_t)body[4] << 32) |
                                        ((uint64_t)body[5] << 40) | ((uint64_t)body[6] << 48) |
                                        ((uint64_t)body[7] << 56)
                                  : 0;
        send_refusal(link, frame, KQVM_REFUSED_UNREADABLE, "the message cannot be read");
        free(m);
        return;
    }
    /* its call id, never empty: 32 lowercase hexadecimal digits (A.9 r. 18) */
    uint8_t call_id[KQVM_CALL_ID_BYTES];
    if (!kqvm_call_id_parse(m->call_id.bytes, m->call_id.len, call_id)) {
        send_refusal(link, m->frame, KQVM_REFUSED_UNREADABLE, "the call id is not 32 lowercase hexadecimal digits");
        free(m);
        return;
    }
    /* the caller is the node the link proved (A.9 r. 20) */
    char peer[KQVM_LINK_NODE_MAX + 1];
    if (!link_peer_of(link, peer, sizeof peer) || strlen(peer) != m->caller.node.len ||
        memcmp(peer, m->caller.node.bytes, m->caller.node.len) != 0) {
        send_refusal(link, m->frame, KQVM_REFUSED_RIGHT, "the caller is not the node of the link");
        free(m);
        return;
    }
    /* its caller, as lang.actor.call_origin gives it: what the frame says, but the user the link
     * proved as `principal` (7.6 r. 12; 16.2 r. 7, 8), never what the sender wrote */
    char* caller = caller_text(link, &m->caller);
    if (caller == NULL) {
        send_refusal(link, m->frame, KQVM_REFUSED_UNREADABLE, "the caller cannot be read");
        free(m);
        return;
    }
    /* the actor, by its identity */
    uint64_t actor_id = 0, bound_epoch = 0, bound_since = 0;
    int bound = 0;
    pal_mutex_lock(g_mutex);
    for (kqvm_remote_binding_t* b = g_bindings; b != NULL; b = b->next) {
        if (strlen(b->url) == m->target.len && memcmp(b->url, m->target.bytes, m->target.len) == 0) {
            actor_id = b->actor_id;
            bound_epoch = b->epoch;
            bound_since = b->since;
            bound = 1;
            break;
        }
    }
    /* where it went, when this node was told: what a NOT-HERE says (4.8 r. 13 bis) */
    char moved_to[KQVM_LINK_NODE_MAX + 1];
    moved_node_locked(m->target.bytes, m->target.len, moved_to, sizeof moved_to);
    pal_mutex_unlock(g_mutex);
    kqvm_actor_t* actor = bound ? kqvm_actor_lookup(g_reg, actor_id) : NULL;
    if (actor == NULL) {
        kqvm_frame_buf_t b;
        kqvm_frame_buf_init(&b);
        kqvm_frame_write_not_here(&b, m->frame, moved_to, strlen(moved_to));
        write_control(link, &b);
        free(caller);
        free(m);
        return;
    }
    /* its epoch against the incarnation here (3.1 r. 15, 15 bis): before it began, the reference is
     * stale; after this binding, the actor is elsewhere now -- NOT-HERE, and its proxy redirects */
    if (m->target_epoch < bound_since) {
        send_refusal(link, m->frame, KQVM_REFUSED_STALE, "the reference names an incarnation of the actor before this one");
        free(caller);
        free(m);
        return;
    }
    if (m->target_epoch > bound_epoch) {
        kqvm_frame_buf_t b;
        kqvm_frame_buf_init(&b);
        kqvm_frame_write_not_here(&b, m->frame, moved_to, strlen(moved_to));
        write_control(link, &b);
        free(caller);
        free(m);
        return;
    }
    kqvm_type_id_t params[KQVM_MAX_ACTOR_MSG_ARGS];
    uint64_t method = method_found(g_rtti, actor->class_type_id, &m->type, &m->method, m->signature, m->arg_count,
                                   params);
    if (method == 0) {
        send_refusal(link, m->frame, KQVM_REFUSED_UNKNOWN_METHOD, "the actor has no such method");
        free(caller);
        free(m);
        return;
    }
    pal_mutex_lock(g_mutex);
    /* by the loopback, what the holder delivers is in the order the calls were made, and a call
     * that found no room is sent again with its number: none is read as late */
    int in_order = link == KQVM_REMOTE_LOOPBACK || seq_in_order_locked(link, &m->sender, m->sender_epoch, actor_id, m->sequence);
    if (!in_order) g_late++;
    pal_mutex_unlock(g_mutex);
    if (!in_order) {
        /* came after a later one of its sender: dropped and counted (3.5 r. 16 ter) */
        send_refusal(link, m->frame, KQVM_REFUSED_STALE, "the message came after a later one of its sender");
        free(caller);
        free(m);
        return;
    }
    kqvm_val_t vals[KQVM_MAX_ACTOR_MSG_ARGS];
    char why[160] = "";
    int frozen = FROZEN_ROOM;
    if (m->arg_count > KQVM_MAX_ACTOR_MSG_ARGS ||
        !values_in_transit(link, m->args, m->args_len, m->arg_count, params, vals, why, sizeof why, &frozen)) {
        if (frozen != FROZEN_ROOM) {
            /* a frozen argument finds no room here: refused, nothing runs (A.9 r. 31) */
            char text[KQVM_REMOTE_NAME_MAX];
            frozen_full_text(text, sizeof text, frozen, "call", (const uint8_t*)m->target.bytes, m->target.len);
            send_refusal(link, m->frame, KQVM_REFUSED_FROZEN_FULL, text);
        } else {
            send_refusal(link, m->frame, KQVM_REFUSED_UNREADABLE, why[0] != '\0' ? why : "too many arguments");
        }
        free(caller);
        free(m);
        return;
    }
    kqvm_actor_msg_kind_t kind = m->call_kind == 2u ? KQVM_ACTOR_MSG_WAIT
                                : m->call_kind == 3u ? KQVM_ACTOR_MSG_ASYNC : KQVM_ACTOR_MSG_CALL;
    /* the delay, a duration: its deadline counted from now on this node's clock (A.9 r. 19) */
    uint64_t now = kqvm_clock_monotonic_ns();
    uint64_t delay_ms = m->delay_ms < UINT64_MAX / 2000000u ? m->delay_ms : UINT64_MAX / 2000000u;
    uint64_t deadline = delay_ms != 0 ? now + delay_ms * 1000000u : 0;
    /* a call its caller may cancel: a token of its own, kept under its call id */
    kqvm_cancel_token_t* token = NULL;
    if (kind != KQVM_ACTOR_MSG_CALL && m->call_id.len > 0) {
        pal_mutex_lock(g_mutex);
        cancels_purge_locked(now, 0);
        kqvm_remote_cancel_t* early = cancel_take_locked(link, &m->call_id);
        if (early != NULL && early->token == NULL) {
            /* cancelled before it came: not run, nothing to answer (A.9 r. 35) */
            cancel_free(early);
            pal_mutex_unlock(g_mutex);
            for (uint32_t i = 0; i < m->arg_count; i++) kqvm_value_transfer_drop(vals[i]);
            free(caller);
            free(m);
            return;
        }
        if (early != NULL) cancel_free(early);   /* an id given twice: the later call is the one */
        token = kqvm_cancel_token_new(NULL, 0);
        if (token != NULL) {
            kqvm_cancel_token_retain(token);
            if (!cancel_keep_locked(link, &m->call_id, token, 0)) kqvm_cancel_token_release(token);
        }
        pal_mutex_unlock(g_mutex);
    }
    /* an await's wait chain and the origin of its deadline, kept with its message as a chain is kept
     * (the wait chain section): its handling's own calls carry them on. A key or a name that holds a
     * tab or a line end is dropped; a key without its name shows by itself when it is a URL. */
    char* chain = NULL;
    if (kind != KQVM_ACTOR_MSG_CALL && (m->chain_count > 0 || m->delay_ms != 0)) {
        size_t total = m->origin.len + 32u;
        for (uint16_t i = 0; i < m->chain_count; i++) total += m->chain[i].len + 2u * (KQVM_REMOTE_URL_MAX + 2u);
        chain = (char*)malloc(total);
        if (chain != NULL) {
            int clean = memchr(m->origin.bytes, '\n', m->origin.len) == NULL &&
                        memchr(m->origin.bytes, '\t', m->origin.len) == NULL;
            size_t used = (size_t)snprintf(chain, total, "%.*s\t%llu\n", clean ? (int)m->origin.len : 0,
                                           m->origin.bytes, (unsigned long long)m->origin_ms);
            uint16_t count = 0;
            for (uint16_t i = 0; kind == KQVM_ACTOR_MSG_WAIT && i < m->chain_count; i++) {
                const kqvm_frame_str_t* k = &m->chain[i];
                if (memchr(k->bytes, '\n', k->len) != NULL || memchr(k->bytes, '\t', k->len) != NULL) continue;
                char name[KQVM_REMOTE_URL_MAX];
                const kqvm_frame_str_t* n = m->name_count == m->chain_count ? &m->names[i] : NULL;
                if (n != NULL && n->len < sizeof name && memchr(n->bytes, '\n', n->len) == NULL) {
                    snprintf(name, sizeof name, "%.*s", (int)n->len, n->bytes);
                } else if (k->len >= 6 && memcmp(k->bytes, "local:", 6) == 0) {
                    snprintf(name, sizeof name, "an actor without identity");
                } else {
                    snprintf(name, sizeof name, "%.*s", (int)(k->len < sizeof name ? k->len : sizeof name - 1u), k->bytes);
                }
                chain_add(chain + used, &(size_t){0}, &count, k->bytes, k->len, name, strlen(name));
                used += strlen(chain + used);
            }
        }
    }
    /* the values of its call context, which its handling inherits and its own calls carry on; a
     * cancelled call runs as a call cancelled here: its handling sees it at its next await */
    const char* unready = NULL;   /* why the message is refused before it is posted, NULL: it is not */
    uint8_t reason = KQVM_REFUSED_UNREADABLE;
    /* defensive past the frame's reader, which refuses a text past 256 bytes already: an empty key
     * is the one it lets through */
    for (uint8_t i = 0; i < m->value_count && unready == NULL; i++) {
        if (m->keys[i].len == 0 || m->keys[i].len > KQVM_CALL_CONTEXT_BYTES || m->values[i].len > KQVM_CALL_CONTEXT_BYTES) {
            unready = "a value of the call context cannot be read";
        }
    }
    kqvm_call_context_t* ctx = NULL;
    for (uint8_t i = 0; i < m->value_count && unready == NULL; i++) {
        kqvm_call_context_t* next = kqvm_call_context_with(ctx, m->keys[i].bytes, m->keys[i].len, m->values[i].bytes,
                                                           m->values[i].len);
        kqvm_call_context_release(ctx);
        ctx = next;
        if (ctx == NULL) {
            unready = "out of memory";   /* every value was checked above: only memory is missing */
            reason = KQVM_REFUSED_MAILBOX_FULL;
        }
    }
    /* a call that comes cancelled never runs: without its token, it is refused (a call without a
     * reply carries no cancellation: its flag is not read) */
    int cancelled = kind != KQVM_ACTOR_MSG_CALL && m->cancelled;
    if (unready == NULL && cancelled && token == NULL) {
        unready = "out of memory";
        reason = KQVM_REFUSED_MAILBOX_FULL;
    }
    if (unready != NULL) {
        send_refusal_after(link, m->frame, reason, unready,
                           reason == KQVM_REFUSED_MAILBOX_FULL ? KQVM_ADVISED_DELAY_UNMEASURED_MS : 0);
        for (uint32_t i = 0; i < m->arg_count; i++) kqvm_value_transfer_drop(vals[i]);
        kqvm_call_context_release(ctx);
        kqvm_cancel_token_release(token);
        free(chain);
        free(caller);
        free(m);
        return;
    }
    if (cancelled) kqvm_cancel_token_cancel(token);
    /* its trace, kept for its handling; one that cannot be read is none, never a refusal (frames.md, "The trace") */
    char* trace = kqvm_trace_make(m->traceparent.bytes, m->traceparent.len, m->tracestate.bytes, m->tracestate.len);
    uint32_t retry_ms = 0;
    uint64_t sender = remote_sender(link, m);
    int posted = kqvm_actor_mailbox_post_remote(kqvm_actor_dispatch_scheduler(g_reg, actor), actor, method, vals,
                                               m->arg_count, kind, link, kind == KQVM_ACTOR_MSG_CALL ? 0 : m->correlation,
                                               deadline, token, ctx, chain, caller, call_id, trace, sender, &retry_ms);
    if (posted != 1) {
        for (uint32_t i = 0; i < m->arg_count; i++) kqvm_value_transfer_drop(vals[i]);
        if (posted == KQVM_REMOTE_POST_FULL && link == KQVM_REMOTE_LOOPBACK && full != NULL) {
            *full = 1;   /* the caller keeps the call, and sends it again when there is room */
        } else if (posted == KQVM_REMOTE_POST_FULL) {
            /* refused before it entered (frames.md, "A full mailbox"): its caller, when it waits for a
             * reply, is told how long to wait; a call without a reply is dropped, nothing goes back */
            if (kind != KQVM_ACTOR_MSG_CALL) {
                send_refusal_after(link, m->frame, KQVM_REFUSED_MAILBOX_FULL, "the mailbox is full", retry_ms);
            }
        } else {
            /* no room in this node's memory: refused as a full mailbox, with the delay advised
             * while nothing is measured */
            send_refusal_after(link, m->frame, KQVM_REFUSED_MAILBOX_FULL, "out of memory",
                               KQVM_ADVISED_DELAY_UNMEASURED_MS);
        }
    }
    free(m);
}

static void on_message(uint64_t link, const uint8_t* body, size_t len) {
    on_message_in(link, body, len, NULL);
}

static void on_reply(uint64_t link, const uint8_t* body, size_t len) {
    kqvm_frame_reply_t r;
    if (kqvm_frame_read_reply(body, len, &r) != KQVM_FRAME_OK) return;
    pal_mutex_lock(g_mutex);
    kqvm_remote_call_t* c = call_take_locked(r.correlation, link, 0);
    pal_mutex_unlock(g_mutex);
    if (c == NULL) return;   /* no call waits for it any more */
    char why[160] = "";
    int frozen = FROZEN_ROOM;
    if (r.outcome == 0) {
        kqvm_val_t v;
        if (r.value_len == 0) {
            /* no value: the method has no result */
            kqvm_actor_registry_resolve_reply(g_reg, c->correlation, kqvm_val_none());
            call_free(c);
        } else if (values_in_transit(link, r.value, r.value_len, 1, &c->result, &v, why, sizeof why, &frozen)) {
            kqvm_actor_registry_resolve_reply(g_reg, c->correlation, v);
            call_free(c);
        } else if (frozen != FROZEN_ROOM) {
            /* a frozen value of the reply finds no room on this node, the caller's */
            char text[KQVM_REMOTE_NAME_MAX];
            const char* t = c->target != NULL ? c->target : "";
            frozen_full_text(text, sizeof text, frozen, "reply", (const uint8_t*)t, strlen(t));
            call_fail(c, "koloq_frozen_exception", text, "");
        } else {
            call_fail(c, "root_RemoteFailureException", "the reply cannot be read", why);
        }
        return;
    }
    /* an exception: its own class when this program has it, else RemoteFailureException (3.4 r. 16) */
    kqvm_val_t v;
    if (r.value_len > 0 && values_in_transit(link, r.value, r.value_len, 1, NULL, &v, why, sizeof why, &frozen) &&
        v.tag == KQVM_TYPE_TRANSFER) {
        kqvm_actor_registry_fail_reply_with(g_reg, c->correlation, kqvm_val_u64(KQVM_TYPE_UINT64, v.as.u64));
        call_free(c);
        return;
    }
    char cls[KQVM_REMOTE_NAME_MAX], text[KQVM_REMOTE_NAME_MAX];
    snprintf(cls, sizeof cls, "%.*s", (int)r.class_name.len, r.class_name.bytes);
    snprintf(text, sizeof text, "%.*s", (int)r.text.len, r.text.bytes);
    /* an exception whose object has no writing (a field that cannot be written: a pointer of the
     * program's own) comes back by its class and its text when this program has that class */
    kqvm_type_id_t known = cls[0] != '\0' ? kqvm_rtti_find_type_by_name(g_rtti, cls) : 0;
    kqvm_type_id_t root = known != 0 ? kqvm_rtti_find_type_by_name(g_rtti, "koloq_exception") : 0;
    if (root != 0 && kqvm_rtti_is_from(g_rtti, known, root)) {
        call_fail(c, cls, text, "");
        return;
    }
    call_fail(c, "root_RemoteFailureException", text[0] != '\0' ? text : "the call failed on the actor's node", cls);
}

static void on_refusal(uint64_t link, const uint8_t* body, size_t len) {
    uint64_t frame = 0;
    uint8_t reason = 0;
    kqvm_frame_str_t text;
    uint64_t retry_after_ms = 0;
    if (kqvm_frame_read_refusal(body, len, &frame, &reason, &text, &retry_after_ms) != KQVM_FRAME_OK) return;
    pal_mutex_lock(g_mutex);
    kqvm_remote_call_t* c = call_take_locked(0, link, frame);
    pal_mutex_unlock(g_mutex);
    if (c == NULL) return;
    if (c->correlation == 0) {
        /* a call without a reply, kept for a NOT-HERE: refused, dropped -- and counted when its
         * reference is marked, as it was before any was kept */
        if (kqvm_actor_proxy_holder(g_reg, c->proxy) != 0) (void)kqvm_actor_proxy_count_dropped(g_reg, c->proxy);
        call_free(c);
        return;
    }
    char detail[KQVM_REMOTE_NAME_MAX];
    snprintf(detail, sizeof detail, "%.*s", (int)text.len, text.bytes);
    const char* type = "root_ArrivalRefusedException";
    const char* message = "the call was refused on the actor's node";
    switch (reason) {
    case KQVM_REFUSED_UNKNOWN_METHOD:
        type = "root_UnknownMessageException";
        message = "the actor's node knows no such method";
        break;
    case KQVM_REFUSED_TOO_LARGE:
        type = "root_MessageTooLargeException";
        message = "the message is larger than the actor's node reads";
        break;
    case KQVM_REFUSED_STALE:
        type = "root_StaleReferenceException";
        message = "the reference names no actor any more";
        break;
    case KQVM_REFUSED_MAILBOX_FULL:
        /* its node advises how long to wait: MailboxFullException.retry_after_ms */
        call_fail_after(c, "koloq_mailbox_full_exception", "the mailbox is full", detail, retry_after_ms);
        return;
    case KQVM_REFUSED_FROZEN_FULL:
        /* the actor's node says what lacked room, where, for which actor: its text is the message */
        type = "koloq_frozen_exception";
        message = detail[0] != '\0' ? detail : "a frozen value of the call finds no room on the actor's node";
        break;
    default:
        break;
    }
    call_fail(c, type, message, detail);
}

static void on_not_here(uint64_t link, const uint8_t* body, size_t len) {
    uint64_t frame = 0;
    kqvm_frame_str_t node;
    if (kqvm_frame_read_not_here(body, len, &frame, &node) != KQVM_FRAME_OK) return;
    pal_mutex_lock(g_mutex);
    kqvm_remote_call_t* c = call_take_locked(0, link, frame);
    pal_mutex_unlock(g_mutex);
    if (c == NULL) return;
    char detail[KQVM_LINK_NODE_MAX + 1];
    snprintf(detail, sizeof detail, "%.*s", (int)node.len, node.bytes);
    uint64_t holder = c->bytes != NULL ? holder_of(g_reg, c->proxy) : 0;
    if (c->correlation == 0 && holder == 0) {
        /* a call without a reply through a reference nobody marked, kept only to join the calls
         * held for its identity: lost as before when none is */
        pal_mutex_lock(g_mutex);
        int url_held = c->bytes != NULL && hold_of_locked(c->target) != NULL;
        pal_mutex_unlock(g_mutex);
        if (!url_held) {
            call_free(c);
            return;
        }
    }
    /* the node that has the actor, when it is named and a link to it is open: the proxy goes there,
     * and the MESSAGE goes again, at most a few times -- its caller sees only a delay (3.5 r. 17) */
    uint64_t to = detail[0] != '\0' ? kqvm_link_to(detail) : 0;
    if (to != 0 && to != link && c->bytes != NULL && c->redirects < KQVM_REMOTE_REDIRECTS_MAX &&
        (c->correlation != 0 || holder != 0)) {
        uint8_t* again = (uint8_t*)malloc(c->len);
        if (again != NULL) {
            memcpy(again, c->bytes, c->len);
            (void)kqvm_actor_proxy_set_link(g_reg, c->proxy, to);
            c->redirects++;
            pal_mutex_lock(g_mutex);
            c->link = to;
            c->frame = 0;
            call_keep_locked(c);
            /* numbered under the lock, as in kqvm_remote_post: its REPLY may free the call */
            uint64_t number = 0;
            if (kqvm_link_post(to, again, c->len, &number) == KQVM_LINK_POST_QUEUED) {
                c->frame = number;
                pal_mutex_unlock(g_mutex);
                return;
            }
            kqvm_remote_call_t* back = call_take_locked(c->correlation, to, 0);
            pal_mutex_unlock(g_mutex);
            if (back == NULL) return;   /* the link lost meanwhile: failed there already */
            c = back;
        }
    }
    /* no node to follow: held for the holder of its reference, when it has one, at its place among
     * the calls written -- the ones answered so after it come behind it */
    kqvm_remote_hold_t* joined = NULL;
    if (holder == 0 && c->bytes != NULL) {
        /* through a reference nobody marked, to an identity held: held with the others */
        pal_mutex_lock(g_mutex);
        joined = hold_of_locked(c->target);
        if (joined != NULL) holder = joined->holder;
        pal_mutex_unlock(g_mutex);
    }
    if (holder != 0) {
        uint64_t notice = 0, at_link = 0, at_epoch = 0, proxy = c->proxy;
        int kept = KQVM_HOLD_FAILED;
        pal_mutex_lock(g_mutex);
        if (hold_of_locked(c->target) == NULL && kqvm_actor_proxy_place(g_reg, proxy, &at_link, &at_epoch) &&
            at_link != 0 && (at_link != link || at_epoch != c->epoch) && c->redirects < KQVM_REMOTE_REDIRECTS_MAX) {
            /* its reference was sent elsewhere, or names its actor at another epoch, since it was
             * written (its held calls delivered while it was on its way): it follows them there,
             * written for the epoch they went with */
            uint8_t* again = call_readdress(c, at_epoch) ? (uint8_t*)malloc(c->len) : NULL;
            uint64_t number = 0;
            if (again != NULL) memcpy(again, c->bytes, c->len);
            if (again != NULL && link_post_to(at_link, again, c->len, &number) == KQVM_LINK_POST_QUEUED) {
                c->redirects++;
                c->link = at_link;
                c->frame = number;
                call_keep_locked(c);
                pal_mutex_unlock(g_mutex);
                return;
            }
        }
        char url[KQVM_REMOTE_URL_MAX];
        snprintf(url, sizeof url, "%s", c->target);
        kept = hold_add_locked(proxy, holder, url, link, c, &notice);
        pal_mutex_unlock(g_mutex);
        hold_tell(holder, notice, url);   /* the call may fail there: not read again once held */
        if (kept == KQVM_HOLD_KEPT) return;
        if (kept == KQVM_HOLD_FULL && c->correlation != 0) {
            call_fail(c, "root_LinkSaturatedException",
                      "the calls held for the actor's node are at their bound: the call was not handled", "");
            return;
        }
    }
    if (c->correlation == 0) {
        /* dropped, and counted when its reference is marked: one nobody marked was never counted */
        if (kqvm_actor_proxy_holder(g_reg, c->proxy) != 0) (void)kqvm_actor_proxy_count_dropped(g_reg, c->proxy);
        call_free(c);
        return;
    }
    call_fail_unreachable(c, "the actor is not on the node of the link", detail, KQVM_UNREACHABLE_NOT_SENT);
}

static void remote_on_frame(uint64_t link, int lane, uint8_t kind, const uint8_t* body, size_t len, void* arg) {
    (void)lane;
    (void)arg;
    switch (kind) {
    case KQVM_FRAME_MESSAGE: on_message(link, body, len); break;
    case KQVM_FRAME_REPLY: on_reply(link, body, len); break;
    case KQVM_FRAME_REFUSAL: on_refusal(link, body, len); break;
    case KQVM_FRAME_NOT_HERE: on_not_here(link, body, len); break;
    case KQVM_FRAME_CANCEL: on_cancel(link, body, len); break;
    default: break;
    }
}

/* ---- The reply --------------------------------------------------------------------------------- */

uint64_t kqvm_remote_reply_write(kqvm_actor_t* actor, int failed, kqvm_val_t value, uint64_t exception, uint8_t** frame,
                                size_t* frame_len) {
    *frame = NULL;
    *frame_len = 0;
    uint64_t link = actor->msg_remote_link;
    kqvm_frame_reply_t r;
    memset(&r, 0, sizeof r);
    r.frame = 0;   /* the link numbers it */
    r.correlation = actor->msg_remote_correlation;
    /* the call id of the message it answers (A.9 r. 22) */
    char call_id[KQVM_CALL_ID_HEX + 1] = "";
    if (actor->cpu.msg_call_id_state == 2) kqvm_call_id_hex(actor->cpu.msg_call_id, call_id);
    r.call_id.bytes = call_id;
    r.call_id.len = (uint32_t)strlen(call_id);
    r.outcome = failed ? 1u : 0u;
    char why[160] = "";
    uint8_t* bytes = NULL;
    size_t bytes_len = 0;
    char cls[KQVM_REMOTE_NAME_MAX] = "";
    char text[KQVM_REMOTE_NAME_MAX] = "";
    kqvm_cpu_t* cpu = &actor->cpu;
    if (failed) {
        kqvm_val_t exc = kqvm_val_address(KQVM_TYPE_ADDRESS, exception);
        kqvm_type_id_t etype = 0;
        if (exception != 0 && !kqvm_heap_object_type_at(cpu->mem, exception, &etype)) etype = 0;
        const char* name = etype != 0 ? type_name(cpu->rtti, etype) : NULL;
        snprintf(cls, sizeof cls, "%s", name != NULL ? name : "");
        int64_t off = -1;
        if (etype != 0 && kqvm_rtti_field_offset_by_name(cpu->rtti, etype, "message", &off)) {
            uint64_t str = 0;
            memcpy(&str, kqvm_mem_ptr(cpu->mem, exception + (uint64_t)off), sizeof str);
            uint32_t slen = 0;
            const uint8_t* s = str != 0 ? kqvm_string_bytes(cpu->mem, str, &slen) : NULL;
            if (s != NULL) snprintf(text, sizeof text, "%.*s", (int)slen, (const char*)s);
        }
        /* the exception as a value when it has a writing; its class and its text otherwise */
        if (exception == 0 || !kqvm_frame_values_write(cpu, &exc, 1, &bytes, &bytes_len, why, sizeof why)) {
            bytes = NULL;
            bytes_len = 0;
        }
    } else if (value.tag == KQVM_TYPE_NONE) {
        /* a method without a result: a reply without a value, which its caller only waits for */
        bytes = NULL;
        bytes_len = 0;
    } else if (!kqvm_frame_values_write(cpu, &value, 1, &bytes, &bytes_len, why, sizeof why)) {
        /* a reply with no writing: the caller gets the failure, the call was handled */
        r.outcome = 1;
        snprintf(cls, sizeof cls, "root_RemoteFailureException");
        snprintf(text, sizeof text, "the reply cannot be written: %s", why);
        bytes = NULL;
        bytes_len = 0;
    }
    cpu->post_refusal = KQVM_REFUSAL_CROSSING;   /* what the writer noted is for a send, not a reply */
    r.class_name.bytes = cls;
    r.class_name.len = (uint32_t)strlen(cls);
    r.text.bytes = text;
    r.text.len = (uint32_t)strlen(text);
    r.value = bytes;
    r.value_len = bytes_len;
    kqvm_frame_buf_t b;
    kqvm_frame_buf_init(&b);
    kqvm_frame_write_reply(&b, &r);
    pal_free(bytes);
    if (!b.failed && b.len > KQVM_LINK_MESSAGE_MAX) {
        /* too large: the failure, which says the call was handled (A.9 r. 24) */
        kqvm_frame_buf_free(&b);
        kqvm_frame_buf_init(&b);
        static const char large[] = "mesh.ReplyTooLargeException";
        static const char said[] = "the reply is larger than a link carries; the call was handled";
        r.outcome = 1;
        r.class_name.bytes = large;
        r.class_name.len = (uint32_t)(sizeof large - 1);
        r.text.bytes = said;
        r.text.len = (uint32_t)(sizeof said - 1);
        r.value = NULL;
        r.value_len = 0;
        kqvm_frame_write_reply(&b, &r);
    }
    if (b.failed) {
        kqvm_frame_buf_free(&b);
        return 0;
    }
    *frame = b.data;   /* the caller's now */
    *frame_len = b.len;
    return link;
}

void kqvm_remote_reply_send(uint64_t link, uint8_t* frame, size_t frame_len) {
    if (link == 0 || frame == NULL) {
        free(frame);
        return;
    }
    /* a link lost meanwhile: its caller is failed there; a queue full: the reply is lost, and the
     * caller's own delay ends its wait (3.4 r. 17) */
    (void)link_post_to(link, frame, frame_len, NULL);
}
