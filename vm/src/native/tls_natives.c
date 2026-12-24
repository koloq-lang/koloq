/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* `net.tls` (27 ids, `0x1A01`-`0x1A1B`) -- TLS 1.2 / 1.3 security contexts,
 * socket wrapping, handshake, encrypted I/O and peer-certificate
 * introspection.
 *
 * OpenSSL directly, with no wrapper library in between. Much of this file
 * is therefore spelling out, call by call, what a higher-level TLS API does
 * implicitly -- a secure default client context
 * alone is four OpenSSL calls here, and `check_hostname` is a per-SSL
 * property with no OpenSSL equivalent at the context level, which is why the
 * context slot carries it as its own field and `wrap_socket` applies it.
 *
 * THE ONE CROSS-MODULE DEPENDENCY. TLS_WRAP_SOCKET is handed `net.socket`'s
 * own opaque handle, not a descriptor, so this file reaches into that
 * module through kqvm_net_socket_fd / kqvm_net_socket_drop (native.h). The
 * dependency runs one way only (net.tls on net.socket, never the
 * reverse): `net.tls` is built only with `net` (KQVM_ENABLE_NET), never
 * without it.
 *
 * WHY FOUR BLOCKING REGIONS. Handshake, send, recv and shutdown all wait on
 * the peer for an unbounded, externally-controlled time, so they go through
 * kqvm_cpu_io_start (io.h) for the same reason net.socket's calls do: this VM
 * multiplexes several actors onto one worker thread, and an actor parked in
 * a TLS read would stall every actor queued behind it. (Not for the
 * collector: with one heap per actor no collection waits on a thread
 * stuck in a syscall. That hazard does not exist here; the stall
 * does.) Where the system has a poller the socket does not block in the
 * system: an SSL call that wants to read or write is made again when the
 * reactor sees the socket ready, and the actor waits without a thread.
 *
 * A SOCKET THAT DOES NOT WAIT. Over a non-blocking socket (net.socket's
 * set_blocking(false), read at each call: the mode may change between two)
 * the same four calls run in the actor's thread: OpenSSL returns at once,
 * and WANT_READ / WANT_WRITE is no failure -- the session keeps what it
 * waits for, and tls_io_state gives it.
 *
 * Failure handling is uniformly SOFT: -1 for a
 * handle or a byte count, `false` for a predicate, an empty array for a
 * receive, an empty string for an introspection call. `tls.kq` turns each
 * sentinel into the exception its API documents; a native cannot raise one.
 */

#include "kqvm/native.h"

#if KQVM_ENABLE_NET && KQVM_ENABLE_NET_TLS && KQVM_ENABLE_CRYPTO

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>

#include "kqvm/cpu.h"
#include "kqvm/io.h"
#include "kqvm/link.h"
#include "kqvm/memory.h"
#include "kqvm/opcode.h"
#include "kqvm/pal.h"
#include "kqvm/rtti.h"

#define KQVM_NATIVE_ID_TLS_CONTEXT_CREATE          0x1A01u
#define KQVM_NATIVE_ID_TLS_CONTEXT_SET_VERIFY      0x1A02u
#define KQVM_NATIVE_ID_TLS_CONTEXT_LOAD_CA         0x1A03u
#define KQVM_NATIVE_ID_TLS_CONTEXT_LOAD_CERT       0x1A04u
#define KQVM_NATIVE_ID_TLS_CONTEXT_SET_ALPN        0x1A05u
#define KQVM_NATIVE_ID_TLS_CONTEXT_SET_CIPHERS     0x1A06u
#define KQVM_NATIVE_ID_TLS_WRAP_SOCKET             0x1A07u
#define KQVM_NATIVE_ID_TLS_HANDSHAKE               0x1A08u
#define KQVM_NATIVE_ID_TLS_SEND                    0x1A09u
#define KQVM_NATIVE_ID_TLS_RECV                    0x1A0Au
#define KQVM_NATIVE_ID_TLS_GET_PEER_CERT           0x1A0Bu
#define KQVM_NATIVE_ID_TLS_GET_ALPN                0x1A0Cu
#define KQVM_NATIVE_ID_TLS_GET_CIPHER              0x1A0Du
#define KQVM_NATIVE_ID_TLS_GET_VERSION             0x1A0Eu
#define KQVM_NATIVE_ID_TLS_SHUTDOWN                0x1A0Fu
#define KQVM_NATIVE_ID_TLS_CLOSE                   0x1A10u
#define KQVM_NATIVE_ID_TLS_RECV_FAILED             0x1A11u
#define KQVM_NATIVE_ID_TLS_CONTEXT_SET_MIN_VERSION 0x1A12u
#define KQVM_NATIVE_ID_TLS_CONTEXT_CREATE_WITHOUT_ROOTS 0x1A13u
#define KQVM_NATIVE_ID_TLS_CONTEXT_ADD_ANCHORS_PEM 0x1A14u
#define KQVM_NATIVE_ID_TLS_CONTEXT_USE_PEM 0x1A15u
#define KQVM_NATIVE_ID_TLS_GET_PEER_CERT_DER 0x1A16u
#define KQVM_NATIVE_ID_TLS_IO_STATE 0x1A17u
#define KQVM_NATIVE_ID_TLS_RECV_TEXT 0x1A18u
#define KQVM_NATIVE_ID_TLS_CONTEXT_ADD_CRL 0x1A19u
#define KQVM_NATIVE_ID_TLS_CONTEXT_SET_CRL_CHECK 0x1A1Au
#define KQVM_NATIVE_ID_TLS_VERIFY_ERROR 0x1A1Bu

/* net.tls CrlCheck ordinals, as tls.kq declares them. */
#define KQVM_TLS_CRL_NONE  0
#define KQVM_TLS_CRL_LEAF  1
#define KQVM_TLS_CRL_CHAIN 2

/* tls_io_state's bits: the last call stopped because it would have waited, for bytes to read
 * or for room to write; the socket under the session is non-blocking now. */
#define KQVM_TLS_STATE_WOULD_BLOCK 1
#define KQVM_TLS_STATE_WANTS_READ  2
#define KQVM_TLS_STATE_WANTS_WRITE 4
#define KQVM_TLS_STATE_NONBLOCKING 8

/* tls_handshake's answer when the handshake waits for the network. */
#define KQVM_TLS_HANDSHAKE_WAITS 2

/* net.tls VerifyMode ordinals, as tls.kq declares them. */
#define KQVM_TLS_VERIFY_NONE     0
#define KQVM_TLS_VERIFY_OPTIONAL 1
#define KQVM_TLS_VERIFY_REQUIRED 2

/* net.tls TlsVersion ordinals: ANY, TLS_1_2, TLS_1_3. ANY and TLS_1_2 both
 * mean "TLS 1.2 minimum" -- ANY is floored at 1.2 rather than
 * letting an obsolete protocol back in. */
#define KQVM_TLS_VERSION_ANY     0
#define KQVM_TLS_VERSION_1_2     1
#define KQVM_TLS_VERSION_1_3     2

#define KQVM_TLS_MAX_HOSTNAME 256
#define KQVM_TLS_CERT_TEXT    8192

/* ---- Handle tables ------------------------------------------------------
 * Two of them, contexts and sessions, both 1-based dense and never
 * reclaimed -- the same shape as `net.socket`'s and for the same reason
 * (the Koloq side holds a handle across calls and must never find someone
 * else's object behind it). One mutex covers both tables, held only for a
 * lookup or a change of a slot. The calls into a session's SSL hold that
 * session's own lock instead (io_lock): a TlsSocket's reader and writer can
 * be in two actors, and OpenSSL takes one caller at a time. That lock is
 * never held across a wait -- the socket never blocks in the system, and the
 * wait is kqvm_cpu_io_start's -- so a reader waiting for its peer does not
 * keep a writer out.
 */
typedef struct kqvm_tls_ctx_slot {
    SSL_CTX* ctx;          /* NULL when free */
    int is_server;
    /* Verification state OpenSSL keeps per-SSL rather than per-context, so
     * the context has to remember it until wrap_socket can apply it. */
    int verify_mode;
    int check_hostname;
    /* The ALPN list in wire format (length-prefixed), owned here: a client
     * hands it to SSL_CTX_set_alpn_protos, which copies, but a SERVER needs
     * it alive for every later callback, so one owner for both. */
    uint8_t* alpn;
    unsigned int alpn_len;
    /* Whether set_crl_check chose the check: the first revocation list given checks the peer's
     * certificate (LEAF) only when nothing was chosen. */
    int crl_check_set;
} kqvm_tls_ctx_slot_t;

typedef struct kqvm_tls_sess_slot {
    SSL* ssl;              /* NULL when free */
    int64_t sock_handle;   /* net.socket's handle, not the fd */
    pal_socket_t fd;       /* PAL_SOCKET_INVALID once closed */
    int is_server;
    int handshaken;
    int recv_failed;
    int waits;             /* KQVM_TLS_STATE_WANTS_READ or _WRITE: what the last call waits for, or 0 */
    /* The bytes of a character tls_recv_text cut (1 to 3), given first by the next read. */
    uint8_t held[4];
    uint32_t held_len;
    uint32_t refs;         /* the objects that own the session: TlsSocket, its readers and writers (gc.h) */
    /* Taken around every call into the SSL, never across a wait: a TlsSocket's reader and
     * writer are separate objects, so two actors can call into the one session at once, and
     * OpenSSL allows a single caller at a time. Created with the slot, freed with the table. */
    pal_mutex_t* io_lock;
} kqvm_tls_sess_slot_t;

static pal_mutex_t* g_kqvm_tls_mutex = NULL;
static kqvm_tls_ctx_slot_t* g_kqvm_tls_ctxs = NULL;
static size_t g_kqvm_tls_ctx_count = 0;
static size_t g_kqvm_tls_ctx_capacity = 0;
static kqvm_tls_sess_slot_t* g_kqvm_tls_sessions = NULL;
static size_t g_kqvm_tls_session_count = 0;
static size_t g_kqvm_tls_session_capacity = 0;

static void kqvm_tls_retain(uint64_t handle);
static void kqvm_tls_release(uint64_t handle);
static void kqvm_tls_set_link_ops(void);   /* below, after the functions a link calls a session by */

void kqvm_tls_module_init(void) {
    if (g_kqvm_tls_mutex == NULL) {
        g_kqvm_tls_mutex = pal_mutex_create();
    }
    kqvm_gc_final_set_kind(KQVM_GC_FINAL_TLS, kqvm_tls_release, kqvm_tls_retain);
    kqvm_tls_set_link_ops();
}

void kqvm_tls_module_destroy(void) {
    if (g_kqvm_tls_mutex == NULL) {
        return;
    }
    pal_mutex_lock(g_kqvm_tls_mutex);
    for (size_t i = 0; i < g_kqvm_tls_session_count; i++) {
        if (g_kqvm_tls_sessions[i].ssl != NULL) {
            SSL_free(g_kqvm_tls_sessions[i].ssl);
            g_kqvm_tls_sessions[i].ssl = NULL;
        }
        if (g_kqvm_tls_sessions[i].io_lock != NULL) {
            pal_mutex_destroy(g_kqvm_tls_sessions[i].io_lock);
            g_kqvm_tls_sessions[i].io_lock = NULL;
        }
    }
    /* The descriptors themselves belong to net.socket's table, which closes
     * its own in kqvm_net_module_destroy -- closing them here too would be a
     * double close on whatever the process reuses the number for. */
    for (size_t i = 0; i < g_kqvm_tls_ctx_count; i++) {
        if (g_kqvm_tls_ctxs[i].ctx != NULL) {
            SSL_CTX_free(g_kqvm_tls_ctxs[i].ctx);
            g_kqvm_tls_ctxs[i].ctx = NULL;
        }
        free(g_kqvm_tls_ctxs[i].alpn);
        g_kqvm_tls_ctxs[i].alpn = NULL;
    }
    free(g_kqvm_tls_sessions);
    free(g_kqvm_tls_ctxs);
    g_kqvm_tls_sessions = NULL;
    g_kqvm_tls_ctxs = NULL;
    g_kqvm_tls_session_count = g_kqvm_tls_session_capacity = 0;
    g_kqvm_tls_ctx_count = g_kqvm_tls_ctx_capacity = 0;
    pal_mutex_unlock(g_kqvm_tls_mutex);
    pal_mutex_destroy(g_kqvm_tls_mutex);
    g_kqvm_tls_mutex = NULL;
}

/* Caller holds the mutex. 1-based handle, or 0 if the table could not grow. */
static int64_t kqvm_tls_store_ctx_locked(SSL_CTX* ctx, int is_server, int verify_mode,
                                         int check_hostname) {
    if (g_kqvm_tls_ctx_count == g_kqvm_tls_ctx_capacity) {
        size_t new_cap = (g_kqvm_tls_ctx_capacity == 0) ? 4 : g_kqvm_tls_ctx_capacity * 2;
        kqvm_tls_ctx_slot_t* grown =
            (kqvm_tls_ctx_slot_t*)realloc(g_kqvm_tls_ctxs, new_cap * sizeof(kqvm_tls_ctx_slot_t));
        if (grown == NULL) {
            return 0;
        }
        g_kqvm_tls_ctxs = grown;
        g_kqvm_tls_ctx_capacity = new_cap;
    }
    kqvm_tls_ctx_slot_t* slot = &g_kqvm_tls_ctxs[g_kqvm_tls_ctx_count];
    memset(slot, 0, sizeof(*slot));
    slot->ctx = ctx;
    slot->is_server = is_server;
    slot->verify_mode = verify_mode;
    slot->check_hostname = check_hostname;
    g_kqvm_tls_ctx_count++;
    return (int64_t)g_kqvm_tls_ctx_count;
}

static int64_t kqvm_tls_store_session_locked(SSL* ssl, int64_t sock_handle, pal_socket_t fd,
                                             int is_server) {
    if (g_kqvm_tls_session_count == g_kqvm_tls_session_capacity) {
        size_t new_cap = (g_kqvm_tls_session_capacity == 0) ? 4 : g_kqvm_tls_session_capacity * 2;
        kqvm_tls_sess_slot_t* grown =
            (kqvm_tls_sess_slot_t*)realloc(g_kqvm_tls_sessions,
                                          new_cap * sizeof(kqvm_tls_sess_slot_t));
        if (grown == NULL) {
            return 0;
        }
        g_kqvm_tls_sessions = grown;
        g_kqvm_tls_session_capacity = new_cap;
    }
    pal_mutex_t* io_lock = pal_mutex_create();
    if (io_lock == NULL) {
        return 0;
    }
    kqvm_tls_sess_slot_t* slot = &g_kqvm_tls_sessions[g_kqvm_tls_session_count];
    memset(slot, 0, sizeof(*slot));
    slot->io_lock = io_lock;
    slot->ssl = ssl;
    slot->sock_handle = sock_handle;
    slot->fd = fd;
    slot->is_server = is_server;
    g_kqvm_tls_session_count++;
    return (int64_t)g_kqvm_tls_session_count;
}

/* Caller holds the mutex. NULL for an unknown, freed or out-of-range handle. */
static kqvm_tls_ctx_slot_t* kqvm_tls_ctx_locked(int64_t handle) {
    if (handle < 1 || (uint64_t)handle > (uint64_t)g_kqvm_tls_ctx_count) {
        return NULL;
    }
    kqvm_tls_ctx_slot_t* slot = &g_kqvm_tls_ctxs[handle - 1];
    return (slot->ctx != NULL) ? slot : NULL;
}

/* Caller holds the mutex. The slot for a handle that was ever ISSUED, live
 * or not -- `recv_failed` is read through a call SEPARATE from the receive
 * that set it, so it has to survive a close in between, exactly as
 * net.socket's does. */
static kqvm_tls_sess_slot_t* kqvm_tls_session_at_locked(int64_t handle) {
    if (handle < 1 || (uint64_t)handle > (uint64_t)g_kqvm_tls_session_count) {
        return NULL;
    }
    return &g_kqvm_tls_sessions[handle - 1];
}

/* A TlsSocket, or one of its readers or writers, owns the session (gc.h). */
static void kqvm_tls_retain(uint64_t handle) {
    if (g_kqvm_tls_mutex == NULL) {
        return;
    }
    pal_mutex_lock(g_kqvm_tls_mutex);
    kqvm_tls_sess_slot_t* slot = kqvm_tls_session_at_locked((int64_t)handle);
    if (slot != NULL) {
        slot->refs++;
    }
    pal_mutex_unlock(g_kqvm_tls_mutex);
}

/* The collector freed an owner: at the last, the SSL is freed WITHOUT a close_notify (its socket
 * may be closed already, its number reused) -- SSL_set_fd binds the descriptor BIO_NOCLOSE, so
 * nothing is closed here -- and the session gives back its share of the socket (taken by
 * tls_wrap_socket), which net closes at its last owner. After an explicit close the SSL is gone
 * and only that share is given back. */
static void kqvm_tls_release(uint64_t handle) {
    if (g_kqvm_tls_mutex == NULL) {
        return;
    }
    SSL* ssl = NULL;
    int64_t sock_handle = 0;
    pal_mutex_lock(g_kqvm_tls_mutex);
    kqvm_tls_sess_slot_t* slot = kqvm_tls_session_at_locked((int64_t)handle);
    if (slot != NULL && slot->refs > 0 && --slot->refs == 0) {
        ssl = slot->ssl;
        sock_handle = slot->sock_handle;
        slot->ssl = NULL;
        slot->held_len = 0;
        slot->fd = PAL_SOCKET_INVALID;
        slot->handshaken = 0;
        slot->sock_handle = 0;
    }
    pal_mutex_unlock(g_kqvm_tls_mutex);
    if (ssl != NULL) {
        SSL_free(ssl);
        ERR_clear_error();
    }
    if (sock_handle != 0) {
        kqvm_net_socket_release(sock_handle);
    }
}

/* Caller holds the mutex. Only a LIVE session, i.e. one still holding an SSL. */
static kqvm_tls_sess_slot_t* kqvm_tls_session_locked(int64_t handle) {
    kqvm_tls_sess_slot_t* slot = kqvm_tls_session_at_locked(handle);
    return (slot != NULL && slot->ssl != NULL) ? slot : NULL;
}

/* The SSL behind a handle, copied out under the lock so the I/O calls -- the
 * ones that run on a background thread -- never hold it. */
static SSL* kqvm_tls_ssl_of(int64_t handle, pal_socket_t* out_fd) {
    if (g_kqvm_tls_mutex == NULL) {
        return NULL;
    }
    pal_mutex_lock(g_kqvm_tls_mutex);
    kqvm_tls_sess_slot_t* slot = kqvm_tls_session_locked(handle);
    SSL* ssl = (slot != NULL) ? slot->ssl : NULL;
    if (out_fd != NULL) {
        *out_fd = (slot != NULL) ? slot->fd : PAL_SOCKET_INVALID;
    }
    pal_mutex_unlock(g_kqvm_tls_mutex);
    return ssl;
}

/* The session's own lock, for a call into its SSL: taken, and returned, only while the slot
 * still holds `ssl` -- NULL (nothing taken) once a close, a shutdown or a link took it. The
 * lock is taken before the table's and never the other way round. */
static pal_mutex_t* kqvm_tls_io_lock(int64_t handle, SSL* ssl) {
    if (g_kqvm_tls_mutex == NULL) {
        return NULL;
    }
    pal_mutex_lock(g_kqvm_tls_mutex);
    kqvm_tls_sess_slot_t* slot = kqvm_tls_session_at_locked(handle);
    pal_mutex_t* lock = (slot != NULL) ? slot->io_lock : NULL;
    pal_mutex_unlock(g_kqvm_tls_mutex);
    if (lock == NULL) {
        return NULL;
    }
    pal_mutex_lock(lock);
    pal_mutex_lock(g_kqvm_tls_mutex);
    slot = kqvm_tls_session_at_locked(handle);
    int live = slot != NULL && slot->ssl != NULL && (ssl == NULL || slot->ssl == ssl);
    pal_mutex_unlock(g_kqvm_tls_mutex);
    if (!live) {
        pal_mutex_unlock(lock);
        return NULL;
    }
    return lock;
}

/* The session's lock, live session or not: for the calls that take the SSL out of the slot,
 * so that none does while another is inside it. NULL for a handle never issued. */
static pal_mutex_t* kqvm_tls_io_lock_any(int64_t handle) {
    if (g_kqvm_tls_mutex == NULL) {
        return NULL;
    }
    pal_mutex_lock(g_kqvm_tls_mutex);
    kqvm_tls_sess_slot_t* slot = kqvm_tls_session_at_locked(handle);
    pal_mutex_t* lock = (slot != NULL) ? slot->io_lock : NULL;
    pal_mutex_unlock(g_kqvm_tls_mutex);
    if (lock != NULL) {
        pal_mutex_lock(lock);
    }
    return lock;
}

static void kqvm_tls_io_unlock(pal_mutex_t* lock) {
    if (lock != NULL) {
        pal_mutex_unlock(lock);
    }
}

static void kqvm_tls_set_recv_failed(int64_t handle, int failed) {
    pal_mutex_lock(g_kqvm_tls_mutex);
    kqvm_tls_sess_slot_t* slot = kqvm_tls_session_at_locked(handle);
    if (slot != NULL) {
        slot->recv_failed = failed;
    }
    pal_mutex_unlock(g_kqvm_tls_mutex);
}

static void kqvm_tls_mark_handshaken(int64_t handle) {
    pal_mutex_lock(g_kqvm_tls_mutex);
    kqvm_tls_sess_slot_t* slot = kqvm_tls_session_at_locked(handle);
    if (slot != NULL) {
        slot->handshaken = 1;
    }
    pal_mutex_unlock(g_kqvm_tls_mutex);
}

static int kqvm_tls_is_handshaken(int64_t handle) {
    if (g_kqvm_tls_mutex == NULL) {
        return 0;
    }
    pal_mutex_lock(g_kqvm_tls_mutex);
    kqvm_tls_sess_slot_t* slot = kqvm_tls_session_locked(handle);
    int done = (slot != NULL) ? slot->handshaken : 0;
    pal_mutex_unlock(g_kqvm_tls_mutex);
    return done;
}

static void kqvm_tls_set_waits(int64_t handle, int waits) {
    pal_mutex_lock(g_kqvm_tls_mutex);
    kqvm_tls_sess_slot_t* slot = kqvm_tls_session_at_locked(handle);
    if (slot != NULL) {
        slot->waits = waits;
    }
    pal_mutex_unlock(g_kqvm_tls_mutex);
}

/* Whether the socket under a live session is non-blocking now. */
static int kqvm_tls_is_nonblocking(int64_t handle) {
    if (g_kqvm_tls_mutex == NULL) {
        return 0;
    }
    pal_mutex_lock(g_kqvm_tls_mutex);
    kqvm_tls_sess_slot_t* slot = kqvm_tls_session_locked(handle);
    int64_t sock_handle = (slot != NULL) ? slot->sock_handle : 0;
    pal_mutex_unlock(g_kqvm_tls_mutex);
    return sock_handle != 0 && kqvm_net_socket_nonblocking(sock_handle);
}

/* After an SSL call that returned `ret` <= 0: what it waits for (KQVM_TLS_STATE_WANTS_*), or 0
 * when it failed or ended. */
static int kqvm_tls_waits_for(SSL* ssl, int ret) {
    int err = SSL_get_error(ssl, ret);
    if (err == SSL_ERROR_WANT_READ) {
        return KQVM_TLS_STATE_WANTS_READ;
    }
    if (err == SSL_ERROR_WANT_WRITE) {
        return KQVM_TLS_STATE_WANTS_WRITE;
    }
    return 0;
}

/* ---- Stack marshalling -------------------------------------------------- */

static void kqvm_tls_read_text(kqvm_cpu_t* cpu, uint64_t str_addr, char* out, size_t out_cap) {
    uint32_t len = 0;
    const uint8_t* bytes = kqvm_string_bytes(cpu->mem, str_addr, &len);
    if (bytes == NULL || (size_t)len >= out_cap) {
        len = (bytes != NULL && out_cap > 0) ? (uint32_t)(out_cap - 1) : 0;
    }
    if (bytes != NULL && len > 0) {
        memcpy(out, bytes, len);
    }
    out[len] = '\0';
}

static int kqvm_tls_read_bytes(kqvm_cpu_t* cpu, size_t sp_delta, size_t* out_delta,
                               const uint8_t** out_bytes, uint32_t* out_len) {
    kqvm_val_t arr_v = kqvm_native_read_stack(cpu, sp_delta, out_delta);
    if (arr_v.as.u64 == 0) {
        *out_bytes = NULL;
        *out_len = 0;
        return 1;
    }
    kqvm_array_view_t view;
    if (!kqvm_array_load(cpu, arr_v.as.u64, &view)) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    *out_bytes = kqvm_obj_at(cpu->mem, view.elements_off);
    *out_len = view.size;
    return 1;
}

/* Allocates `data` as a fresh array<uint8,0>. Returns the VALUE rather than
 * writing it, so the blocking work function below (which must RETURN its
 * reply) can use it too. */
static kqvm_val_t kqvm_tls_make_bytes(kqvm_cpu_t* cpu, const uint8_t* data, uint32_t len) {
    kqvm_type_id_t byte_array_type;
    if (!kqvm_find_dynamic_array_type(cpu->rtti, KQVM_TYPE_UINT8, &byte_array_type)) {
        return kqvm_val_address(KQVM_TYPE_ADDRESS, 0);
    }
    kqvm_val_t result;
    if (!kqvm_array_create(cpu, byte_array_type, len, len, 1, &result)) {
        return kqvm_val_address(KQVM_TYPE_ADDRESS, 0);
    }
    if (len > 0) {
        kqvm_array_view_t view;
        kqvm_array_load(cpu, result.as.u64, &view);
        memcpy(kqvm_mem_ptr(cpu->mem, view.elements_off), data, len);
    }
    return result;
}

static void kqvm_tls_write_string(kqvm_cpu_t* cpu, size_t delta, const char* text, size_t len) {
    uint64_t addr = kqvm_cpu_alloc_string_result(cpu, text, len);
    kqvm_native_write_stack(cpu, delta, kqvm_val_address(KQVM_TYPE_STRING, addr));
}

/* ---- Context natives ---------------------------------------------------- */

/* Caller holds the mutex. The context's revocation check: its verify parameters, which each
 * SSL made from it after copies (the sessions open keep theirs). */
static void kqvm_tls_apply_crl_check(SSL_CTX* ctx, int check) {
    X509_VERIFY_PARAM* param = SSL_CTX_get0_param(ctx);
    X509_VERIFY_PARAM_clear_flags(param, X509_V_FLAG_CRL_CHECK | X509_V_FLAG_CRL_CHECK_ALL);
    if (check == KQVM_TLS_CRL_LEAF) {
        X509_VERIFY_PARAM_set_flags(param, X509_V_FLAG_CRL_CHECK);
    } else if (check == KQVM_TLS_CRL_CHAIN) {
        X509_VERIFY_PARAM_set_flags(param, X509_V_FLAG_CRL_CHECK | X509_V_FLAG_CRL_CHECK_ALL);
    }
}

/* Adds to `store` each revocation list of `data` -- PEM (one or more X509 CRL blocks) or DER
 * (one) -- how many; 0 when none can be read. */
static int kqvm_tls_add_crls(X509_STORE* store, const uint8_t* data, uint32_t len) {
    int added = 0;
    if (len >= 5 && memcmp(data, "-----", 5) == 0) {
        BIO* bio = BIO_new_mem_buf(data, (int)len);
        X509_CRL* crl = NULL;
        while (bio != NULL && (crl = PEM_read_bio_X509_CRL(bio, NULL, NULL, NULL)) != NULL) {
            if (X509_STORE_add_crl(store, crl) == 1) {
                added++;
            }
            X509_CRL_free(crl);
        }
        BIO_free(bio);
    } else if (len > 0) {
        const unsigned char* p = data;
        X509_CRL* crl = d2i_X509_CRL(NULL, &p, (long)len);
        if (crl != NULL && X509_STORE_add_crl(store, crl) == 1) {
            added++;
        }
        X509_CRL_free(crl);
    }
    ERR_clear_error();
    return added;
}

/* tls_context_add_crl(ctx: int64, crl: array<uint8,0>) -> int32: 0 added, 1 no revocation list
 * could be read, -1 no such context. The first one sets the check to LEAF unless
 * set_crl_check chose. */
static int kqvm_native_tls_context_add_crl(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t ctx_v = kqvm_native_read_stack(cpu, 0, &d0);
    size_t d1;
    const uint8_t* data;
    uint32_t len;
    if (!kqvm_tls_read_bytes(cpu, d0, &d1, &data, &len)) {
        return 0;
    }
    int result = -1;
    pal_mutex_lock(g_kqvm_tls_mutex);
    kqvm_tls_ctx_slot_t* slot = kqvm_tls_ctx_locked(ctx_v.as.i64);
    if (slot != NULL) {
        result = kqvm_tls_add_crls(SSL_CTX_get_cert_store(slot->ctx), data, len) > 0 ? 0 : 1;
        if (result == 0 && !slot->crl_check_set) {
            kqvm_tls_apply_crl_check(slot->ctx, KQVM_TLS_CRL_LEAF);
        }
    }
    pal_mutex_unlock(g_kqvm_tls_mutex);
    kqvm_native_write_stack(cpu, d0 + d1, kqvm_val_i64(KQVM_TYPE_INT32, result));
    return 1;
}

/* tls_context_set_crl_check(ctx: int64, check: int32) -> bool: CrlCheck NONE, LEAF or CHAIN. */
static int kqvm_native_tls_context_set_crl_check(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t ctx_v = kqvm_native_read_stack(cpu, 0, &d0);
    size_t d1;
    kqvm_val_t check_v = kqvm_native_read_stack(cpu, d0, &d1);
    int ok = 0;
    pal_mutex_lock(g_kqvm_tls_mutex);
    kqvm_tls_ctx_slot_t* slot = kqvm_tls_ctx_locked(ctx_v.as.i64);
    if (slot != NULL) {
        kqvm_tls_apply_crl_check(slot->ctx, (int)check_v.as.i64);
        slot->crl_check_set = 1;
        ok = 1;
    }
    pal_mutex_unlock(g_kqvm_tls_mutex);
    kqvm_native_write_stack(cpu, d0 + d1, kqvm_val_i64(KQVM_TYPE_BOOL, ok));
    return 1;
}

static int kqvm_tls_apply_min_version(SSL_CTX* ctx, int64_t version) {
    int want = (version == KQVM_TLS_VERSION_1_3) ? TLS1_3_VERSION : TLS1_2_VERSION;
    return SSL_CTX_set_min_proto_version(ctx, want) == 1;
}

/* The roots the system trusts. OpenSSL's default paths are its own directory's cert.pem and
 * certs/, which a POSIX system fills and Windows does not have: there the ROOT store of the
 * current user, which includes the machine's, answers through OpenSSL's winstore. */
static void kqvm_tls_trust_system_roots(SSL_CTX* ctx) {
    SSL_CTX_set_default_verify_paths(ctx);
#ifdef _WIN32
    (void)SSL_CTX_load_verify_store(ctx, "org.openssl.winstore://");
    ERR_clear_error();
#endif
}

/* tls_context_create(is_server: bool, min_version: int32) -> int64. */
static int kqvm_native_tls_context_create(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t server_v = kqvm_native_read_stack(cpu, 0, &d0);
    size_t d1;
    kqvm_val_t version_v = kqvm_native_read_stack(cpu, d0, &d1);
    size_t delta = d0 + d1;

    int is_server = server_v.as.u64 != 0;
    SSL_CTX* ctx = SSL_CTX_new(is_server ? TLS_server_method() : TLS_client_method());
    int64_t handle = -1;
    if (ctx != NULL) {
        int verify_mode = KQVM_TLS_VERIFY_NONE;
        int check_hostname = 0;
        if (!is_server) {
            /* The four calls of a secure default client context:
             * the OS trust store, peer verification required, and (applied
             * per-SSL in wrap_socket, since OpenSSL has no context-level
             * switch for it) hostname checking. Secure by default, so a
             * client that sets nothing else
             * still validates its peer. */
            kqvm_tls_trust_system_roots(ctx);
            SSL_CTX_set_verify(ctx, SSL_VERIFY_PEER, NULL);
            verify_mode = KQVM_TLS_VERIFY_REQUIRED;
            check_hostname = 1;
        } else {
            /* No session ticket written by the handshake itself: a TLS 1.3 server that
             * writes them after reading the client's Finished fails its accept when the
             * client has already closed (Windows answers that write with a reset). The
             * handshake asks for one afterwards, sent with the first write (below). */
            SSL_CTX_set_num_tickets(ctx, 0);
        }
        if (!kqvm_tls_apply_min_version(ctx, version_v.as.i64)) {
            SSL_CTX_free(ctx);
            ctx = NULL;
        } else {
            pal_mutex_lock(g_kqvm_tls_mutex);
            handle = kqvm_tls_store_ctx_locked(ctx, is_server, verify_mode, check_hostname);
            pal_mutex_unlock(g_kqvm_tls_mutex);
            if (handle == 0) {
                SSL_CTX_free(ctx);
                handle = -1;
            }
        }
    }
    kqvm_native_write_stack(cpu, delta, kqvm_val_i64(KQVM_TYPE_INT64, handle));
    return 1;
}

/* tls_context_set_verify(ctx: int64, mode: int32) -> bool. */
static int kqvm_native_tls_context_set_verify(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t ctx_v = kqvm_native_read_stack(cpu, 0, &d0);
    size_t d1;
    kqvm_val_t mode_v = kqvm_native_read_stack(cpu, d0, &d1);
    size_t delta = d0 + d1;

    int mode = (int)mode_v.as.i64;
    int ok = 0;
    pal_mutex_lock(g_kqvm_tls_mutex);
    kqvm_tls_ctx_slot_t* slot = kqvm_tls_ctx_locked(ctx_v.as.i64);
    if (slot != NULL) {
        if (mode == KQVM_TLS_VERIFY_NONE) {
            SSL_CTX_set_verify(slot->ctx, SSL_VERIFY_NONE, NULL);
            slot->check_hostname = 0;
            ok = 1;
        } else if (mode == KQVM_TLS_VERIFY_OPTIONAL) {
            /* "Verify what the peer sends, but tolerate it sending nothing"
             * -- SSL_VERIFY_PEER WITHOUT FAIL_IF_NO_PEER_CERT: a certificate
             * sent is checked, none sent is accepted. */
            SSL_CTX_set_verify(slot->ctx, SSL_VERIFY_PEER, NULL);
            slot->check_hostname = 0;
            ok = 1;
        } else if (mode == KQVM_TLS_VERIFY_REQUIRED) {
            int flags = SSL_VERIFY_PEER;
            if (slot->is_server) {
                /* Only a server can demand a certificate that may not come;
                 * a client always receives one. */
                flags |= SSL_VERIFY_FAIL_IF_NO_PEER_CERT;
            }
            SSL_CTX_set_verify(slot->ctx, flags, NULL);
            /* Only a client verifies the peer's hostname -- a server has no
             * hostname to check a client certificate against. */
            slot->check_hostname = !slot->is_server;
            ok = 1;
        }
        if (ok) {
            slot->verify_mode = mode;
        }
    }
    pal_mutex_unlock(g_kqvm_tls_mutex);
    kqvm_native_write_stack(cpu, delta, kqvm_val_i64(KQVM_TYPE_BOOL, ok ? 1 : 0));
    return 1;
}

/* tls_context_load_ca(ctx: int64, ca_file: string, ca_path: string) -> bool. */
static int kqvm_native_tls_context_load_ca(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t ctx_v = kqvm_native_read_stack(cpu, 0, &d0);
    size_t d1;
    kqvm_val_t file_v = kqvm_native_read_stack(cpu, d0, &d1);
    size_t d2;
    kqvm_val_t path_v = kqvm_native_read_stack(cpu, d0 + d1, &d2);
    size_t delta = d0 + d1 + d2;

    char ca_file[1024];
    char ca_path[1024];
    kqvm_tls_read_text(cpu, file_v.as.u64, ca_file, sizeof(ca_file));
    kqvm_tls_read_text(cpu, path_v.as.u64, ca_path, sizeof(ca_path));

    int ok = 0;
    pal_mutex_lock(g_kqvm_tls_mutex);
    kqvm_tls_ctx_slot_t* slot = kqvm_tls_ctx_locked(ctx_v.as.i64);
    if (slot != NULL) {
        /* An empty string means "not given", not "the file named ''". */
        ok = SSL_CTX_load_verify_locations(slot->ctx,
                                           (ca_file[0] != '\0') ? ca_file : NULL,
                                           (ca_path[0] != '\0') ? ca_path : NULL) == 1;
    }
    pal_mutex_unlock(g_kqvm_tls_mutex);
    kqvm_native_write_stack(cpu, delta, kqvm_val_i64(KQVM_TYPE_BOOL, ok ? 1 : 0));
    return 1;
}

/* The password callback for an encrypted private key -- OpenSSL asks through
 * a callback; the password is its `userdata`. */
static int kqvm_tls_pwd_cb(char* buf, int size, int rwflag, void* userdata) {
    (void)rwflag;
    const char* pwd = (const char*)userdata;
    if (pwd == NULL) {
        return 0;
    }
    int n = (int)strlen(pwd);
    if (n > size) {
        n = size;
    }
    memcpy(buf, pwd, (size_t)n);
    return n;
}

/* tls_context_load_cert(ctx: int64, cert_file: string, key_file: string,
 * pwd: string) -> bool. */
static int kqvm_native_tls_context_load_cert(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t ctx_v = kqvm_native_read_stack(cpu, 0, &d0);
    size_t d1;
    kqvm_val_t cert_v = kqvm_native_read_stack(cpu, d0, &d1);
    size_t d2;
    kqvm_val_t key_v = kqvm_native_read_stack(cpu, d0 + d1, &d2);
    size_t d3;
    kqvm_val_t pwd_v = kqvm_native_read_stack(cpu, d0 + d1 + d2, &d3);
    size_t delta = d0 + d1 + d2 + d3;

    char cert_file[1024];
    char key_file[1024];
    char pwd[256];
    kqvm_tls_read_text(cpu, cert_v.as.u64, cert_file, sizeof(cert_file));
    kqvm_tls_read_text(cpu, key_v.as.u64, key_file, sizeof(key_file));
    kqvm_tls_read_text(cpu, pwd_v.as.u64, pwd, sizeof(pwd));

    int ok = 0;
    pal_mutex_lock(g_kqvm_tls_mutex);
    kqvm_tls_ctx_slot_t* slot = kqvm_tls_ctx_locked(ctx_v.as.i64);
    if (slot != NULL && cert_file[0] != '\0') {
        if (pwd[0] != '\0') {
            SSL_CTX_set_default_passwd_cb(slot->ctx, kqvm_tls_pwd_cb);
            SSL_CTX_set_default_passwd_cb_userdata(slot->ctx, pwd);
        }
        /* An absent key file means the key lives in the certificate file,
         * which is what `load_cert_chain(certfile, keyfile=None)` does. */
        const char* key = (key_file[0] != '\0') ? key_file : cert_file;
        ok = SSL_CTX_use_certificate_chain_file(slot->ctx, cert_file) == 1 &&
             SSL_CTX_use_PrivateKey_file(slot->ctx, key, SSL_FILETYPE_PEM) == 1 &&
             SSL_CTX_check_private_key(slot->ctx) == 1;
        if (pwd[0] != '\0') {
            /* `pwd` is a stack buffer: unhook it before returning, or a
             * later key load would read a dead frame. */
            SSL_CTX_set_default_passwd_cb(slot->ctx, NULL);
            SSL_CTX_set_default_passwd_cb_userdata(slot->ctx, NULL);
        }
    }
    pal_mutex_unlock(g_kqvm_tls_mutex);
    /* OpenSSL leaves the failed attempt's errors on the thread's queue; a
     * later, unrelated call would report them as its own. */
    if (!ok) {
        ERR_clear_error();
    }
    kqvm_native_write_stack(cpu, delta, kqvm_val_i64(KQVM_TYPE_BOOL, ok ? 1 : 0));
    return 1;
}

/* What the PEM natives give back when they fail (0 or a count when they do not). */
#define KQVM_TLS_PEM_NO_CONTEXT    (-1) /* the context handle is unknown or closed */
#define KQVM_TLS_PEM_UNREADABLE    (-2) /* no certificate could be read from the bytes */
#define KQVM_TLS_PEM_BAD_KEY       (-3) /* no private key could be read from the bytes */
#define KQVM_TLS_PEM_BAD_PASSWORD  (-4) /* the key is encrypted and the password does not open it */
#define KQVM_TLS_PEM_KEY_MISMATCH  (-5) /* the key is not the certificate's */
#define KQVM_TLS_PEM_REFUSED       (-6) /* OpenSSL refused the certificate or the key (too weak) */

/* tls_context_create_without_roots(min_version: int32) -> int64: a client context that
 * trusts no certificate authority of the system -- only the anchors added to it
 * (tls_context_add_anchors_pem) -- and that verifies its peer and its host name as
 * tls_context_create does. -1 when OpenSSL cannot make it. */
static int kqvm_native_tls_context_create_without_roots(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t version_v = kqvm_native_read_stack(cpu, 0, &d0);
    SSL_CTX* ctx = SSL_CTX_new(TLS_client_method());
    int64_t handle = -1;
    if (ctx != NULL) {
        SSL_CTX_set_verify(ctx, SSL_VERIFY_PEER, NULL);
        if (!kqvm_tls_apply_min_version(ctx, version_v.as.i64)) {
            SSL_CTX_free(ctx);
        } else {
            pal_mutex_lock(g_kqvm_tls_mutex);
            handle = kqvm_tls_store_ctx_locked(ctx, 0, KQVM_TLS_VERIFY_REQUIRED, 1);
            pal_mutex_unlock(g_kqvm_tls_mutex);
            if (handle == 0) {
                SSL_CTX_free(ctx);
                handle = -1;
            }
        }
    }
    kqvm_native_write_stack(cpu, d0, kqvm_val_i64(KQVM_TYPE_INT64, handle));
    return 1;
}

/* tls_context_add_anchors_pem(ctx: int64, pem: array<uint8>) -> int32: every certificate
 * of the PEM bytes added to the context's trust store, as a certificate authority it
 * trusts; the number added (one already there counts), or KQVM_TLS_PEM_NO_CONTEXT,
 * KQVM_TLS_PEM_UNREADABLE when the bytes hold no certificate. Nothing is read from disk. */
static int kqvm_native_tls_context_add_anchors_pem(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t ctx_v = kqvm_native_read_stack(cpu, 0, &d0);
    size_t d1;
    const uint8_t* pem;
    uint32_t pem_len;
    if (!kqvm_tls_read_bytes(cpu, d0, &d1, &pem, &pem_len)) {
        return 0;
    }
    size_t delta = d0 + d1;
    int32_t result = KQVM_TLS_PEM_UNREADABLE;
    pal_mutex_lock(g_kqvm_tls_mutex);
    kqvm_tls_ctx_slot_t* slot = kqvm_tls_ctx_locked(ctx_v.as.i64);
    if (slot == NULL) {
        result = KQVM_TLS_PEM_NO_CONTEXT;
    } else if (pem != NULL && pem_len > 0) {
        BIO* bio = BIO_new_mem_buf(pem, (int)pem_len);
        X509_STORE* store = SSL_CTX_get_cert_store(slot->ctx);
        int32_t added = 0;
        X509* cert;
        while (bio != NULL && (cert = PEM_read_bio_X509(bio, NULL, NULL, NULL)) != NULL) {
            if (X509_STORE_add_cert(store, cert) == 1 ||
                ERR_GET_REASON(ERR_peek_last_error()) == X509_R_CERT_ALREADY_IN_HASH_TABLE) {
                added++;
            }
            X509_free(cert);
        }
        BIO_free(bio);
        if (added > 0) {
            result = added;
        }
    }
    pal_mutex_unlock(g_kqvm_tls_mutex);
    ERR_clear_error();   /* the end of the PEM is read as an error: not the caller's */
    kqvm_native_write_stack(cpu, delta, kqvm_val_i64(KQVM_TYPE_INT32, result));
    return 1;
}

/* The password of an encrypted key, in bytes: what the PEM reader asks for. */
typedef struct {
    const uint8_t* bytes;
    uint32_t len;
} kqvm_tls_password_t;

static int kqvm_tls_password_bytes_cb(char* buf, int size, int rwflag, void* userdata) {
    (void)rwflag;
    const kqvm_tls_password_t* pwd = (const kqvm_tls_password_t*)userdata;
    if (pwd == NULL || pwd->len == 0 || size <= 0) {
        return 0;
    }
    int n = pwd->len > (uint32_t)size ? size : (int)pwd->len;
    memcpy(buf, pwd->bytes, (size_t)n);
    return n;
}

/* Whether the PEM bytes hold an encrypted private key: PKCS#8 ("ENCRYPTED PRIVATE KEY") or
 * the traditional form with its "Proc-Type: 4,ENCRYPTED" header. */
static int kqvm_tls_pem_is_encrypted(const uint8_t* pem, uint32_t len) {
    static const char marker[] = "ENCRYPTED";
    size_t m = sizeof(marker) - 1;
    for (uint32_t i = 0; pem != NULL && i + m <= len; i++) {
        if (memcmp(pem + i, marker, m) == 0) {
            return 1;
        }
    }
    return 0;
}

/* tls_context_use_pem(ctx: int64, chain: array<uint8>, key: array<uint8>,
 * password: array<uint8>) -> int32: the context's own certificate -- the first of the
 * chain's PEM bytes, the others sent with it -- and its private key, from PEM bytes, the
 * key decrypted with the password's bytes when it is encrypted. 0, or one of the
 * KQVM_TLS_PEM_* codes. Nothing is read from disk. */
static int kqvm_native_tls_context_use_pem(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t ctx_v = kqvm_native_read_stack(cpu, 0, &d0);
    size_t d1;
    const uint8_t* chain;
    uint32_t chain_len;
    if (!kqvm_tls_read_bytes(cpu, d0, &d1, &chain, &chain_len)) {
        return 0;
    }
    size_t d2;
    const uint8_t* key;
    uint32_t key_len;
    if (!kqvm_tls_read_bytes(cpu, d0 + d1, &d2, &key, &key_len)) {
        return 0;
    }
    size_t d3;
    kqvm_tls_password_t pwd;
    if (!kqvm_tls_read_bytes(cpu, d0 + d1 + d2, &d3, &pwd.bytes, &pwd.len)) {
        return 0;
    }
    size_t delta = d0 + d1 + d2 + d3;

    int32_t result = 0;
    X509* leaf = NULL;
    STACK_OF(X509)* rest = sk_X509_new_null();
    EVP_PKEY* pkey = NULL;
    BIO* bio = (chain != NULL && chain_len > 0) ? BIO_new_mem_buf(chain, (int)chain_len) : NULL;
    if (bio != NULL) {
        leaf = PEM_read_bio_X509(bio, NULL, NULL, NULL);
        X509* more;
        while (leaf != NULL && rest != NULL && (more = PEM_read_bio_X509(bio, NULL, NULL, NULL)) != NULL) {
            sk_X509_push(rest, more);
        }
        BIO_free(bio);
    }
    if (leaf == NULL || rest == NULL) {
        result = KQVM_TLS_PEM_UNREADABLE;
    } else {
        bio = (key != NULL && key_len > 0) ? BIO_new_mem_buf(key, (int)key_len) : NULL;
        if (bio != NULL) {
            pkey = PEM_read_bio_PrivateKey(bio, NULL, kqvm_tls_password_bytes_cb, &pwd);
            BIO_free(bio);
        }
        if (pkey == NULL) {
            result = kqvm_tls_pem_is_encrypted(key, key_len) ? KQVM_TLS_PEM_BAD_PASSWORD : KQVM_TLS_PEM_BAD_KEY;
        }
    }
    if (result == 0) {
        pal_mutex_lock(g_kqvm_tls_mutex);
        kqvm_tls_ctx_slot_t* slot = kqvm_tls_ctx_locked(ctx_v.as.i64);
        if (slot == NULL) {
            result = KQVM_TLS_PEM_NO_CONTEXT;
        } else if (SSL_CTX_use_certificate(slot->ctx, leaf) != 1) {
            result = KQVM_TLS_PEM_REFUSED;
        } else {
            SSL_CTX_clear_chain_certs(slot->ctx);
            for (int i = 0; result == 0 && i < sk_X509_num(rest); i++) {
                if (SSL_CTX_add1_chain_cert(slot->ctx, sk_X509_value(rest, i)) != 1) {
                    result = KQVM_TLS_PEM_REFUSED;
                }
            }
            if (result == 0 && SSL_CTX_use_PrivateKey(slot->ctx, pkey) != 1) {
                result = ERR_GET_REASON(ERR_peek_last_error()) == X509_R_KEY_VALUES_MISMATCH
                             ? KQVM_TLS_PEM_KEY_MISMATCH : KQVM_TLS_PEM_REFUSED;
            }
            if (result == 0 && SSL_CTX_check_private_key(slot->ctx) != 1) {
                result = KQVM_TLS_PEM_KEY_MISMATCH;
            }
        }
        pal_mutex_unlock(g_kqvm_tls_mutex);
    }
    EVP_PKEY_free(pkey);
    X509_free(leaf);
    sk_X509_pop_free(rest, X509_free);
    ERR_clear_error();   /* a failed attempt leaves its errors on the thread's queue */
    kqvm_native_write_stack(cpu, delta, kqvm_val_i64(KQVM_TYPE_INT32, result));
    return 1;
}

/* A server picks the protocol itself, where a client only advertises a list.
 * Setting the protocols installs both halves; OpenSSL splits them, so
 * this is the server half, driven by the same stored wire-format list.
 *
 * The callback argument is the context HANDLE, not a pointer to its slot:
 * the slot array is realloc'd when the table grows, so a pointer captured at
 * set_alpn time would dangle the moment a later context is created. The list
 * is copied into a local under the mutex; but OpenSSL 3 copies the selected
 * protocol only AFTER the callback returns, so `*out` must not point into
 * that local (ASan: stack-use-after-return, net.tls/client on Linux).
 * It points at the same protocol in `in`, the client's list, which OpenSSL
 * owns for the whole handshake.
 */
static int kqvm_tls_alpn_select_cb(SSL* ssl, const unsigned char** out, unsigned char* outlen,
                                   const unsigned char* in, unsigned int inlen, void* arg) {
    (void)ssl;
    int64_t handle = (int64_t)(intptr_t)arg;
    uint8_t list[512];
    unsigned int list_len = 0;
    pal_mutex_lock(g_kqvm_tls_mutex);
    kqvm_tls_ctx_slot_t* slot = kqvm_tls_ctx_locked(handle);
    if (slot != NULL && slot->alpn != NULL && slot->alpn_len <= sizeof(list)) {
        list_len = slot->alpn_len;
        memcpy(list, slot->alpn, list_len);
    }
    pal_mutex_unlock(g_kqvm_tls_mutex);
    if (list_len == 0) {
        return SSL_TLSEXT_ERR_NOACK;
    }
    unsigned char* chosen = NULL;
    if (SSL_select_next_proto(&chosen, outlen, list, list_len, in, inlen) !=
        OPENSSL_NPN_NEGOTIATED) {
        return SSL_TLSEXT_ERR_NOACK;
    }
    /* `chosen` points into `list`: find the same protocol in `in`. */
    unsigned int i = 0;
    while (i < inlen) {
        unsigned int len = in[i];
        if (i + 1 + len > inlen) {
            break;
        }
        if (len == *outlen && memcmp(in + i + 1, chosen, len) == 0) {
            *out = in + i + 1;
            return SSL_TLSEXT_ERR_OK;
        }
        i += 1 + len;
    }
    return SSL_TLSEXT_ERR_NOACK;
}

/* tls_context_set_alpn(ctx: int64, protocols_csv: string) -> bool. */
static int kqvm_native_tls_context_set_alpn(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t ctx_v = kqvm_native_read_stack(cpu, 0, &d0);
    size_t d1;
    kqvm_val_t csv_v = kqvm_native_read_stack(cpu, d0, &d1);
    size_t delta = d0 + d1;

    char csv[512];
    kqvm_tls_read_text(cpu, csv_v.as.u64, csv, sizeof(csv));

    /* CSV -> ALPN wire format: each protocol as one length byte followed by
     * its name. Empty and blank-only entries are dropped: no
     * zero-length protocol name ever reaches the wire. */
    uint8_t wire[512];
    unsigned int wire_len = 0;
    int malformed = 0;
    const char* p = csv;
    while (*p != '\0' && !malformed) {
        while (*p == ' ' || *p == '\t') { p++; }
        const char* start = p;
        while (*p != '\0' && *p != ',') { p++; }
        const char* stop = p;
        while (stop > start && (stop[-1] == ' ' || stop[-1] == '\t')) { stop--; }
        size_t n = (size_t)(stop - start);
        if (n > 0) {
            if (n > 255 || wire_len + 1 + n > sizeof(wire)) {
                malformed = 1;
                break;
            }
            wire[wire_len++] = (uint8_t)n;
            memcpy(wire + wire_len, start, n);
            wire_len += (unsigned int)n;
        }
        if (*p == ',') { p++; }
    }

    int ok = 0;
    pal_mutex_lock(g_kqvm_tls_mutex);
    kqvm_tls_ctx_slot_t* slot = kqvm_tls_ctx_locked(ctx_v.as.i64);
    if (slot != NULL && !malformed) {
        uint8_t* owned = (wire_len > 0) ? (uint8_t*)malloc(wire_len) : NULL;
        if (wire_len == 0 || owned != NULL) {
            if (wire_len > 0) {
                memcpy(owned, wire, wire_len);
            }
            free(slot->alpn);
            slot->alpn = owned;
            slot->alpn_len = wire_len;
            /* Returns 0 on SUCCESS -- the one OpenSSL setter in this file
             * with inverted truth. */
            ok = SSL_CTX_set_alpn_protos(slot->ctx, slot->alpn, slot->alpn_len) == 0;
            if (ok && slot->is_server) {
                SSL_CTX_set_alpn_select_cb(slot->ctx, kqvm_tls_alpn_select_cb,
                                            (void*)(intptr_t)ctx_v.as.i64);
            }
        }
    }
    pal_mutex_unlock(g_kqvm_tls_mutex);
    kqvm_native_write_stack(cpu, delta, kqvm_val_i64(KQVM_TYPE_BOOL, ok ? 1 : 0));
    return 1;
}

/* tls_context_set_ciphers(ctx: int64, ciphers: string) -> bool. */
static int kqvm_native_tls_context_set_ciphers(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t ctx_v = kqvm_native_read_stack(cpu, 0, &d0);
    size_t d1;
    kqvm_val_t ciphers_v = kqvm_native_read_stack(cpu, d0, &d1);
    size_t delta = d0 + d1;

    char ciphers[512];
    kqvm_tls_read_text(cpu, ciphers_v.as.u64, ciphers, sizeof(ciphers));

    int ok = 0;
    pal_mutex_lock(g_kqvm_tls_mutex);
    kqvm_tls_ctx_slot_t* slot = kqvm_tls_ctx_locked(ctx_v.as.i64);
    if (slot != NULL && ciphers[0] != '\0') {
        ok = SSL_CTX_set_cipher_list(slot->ctx, ciphers) == 1;
    }
    pal_mutex_unlock(g_kqvm_tls_mutex);
    if (!ok) {
        ERR_clear_error();
    }
    kqvm_native_write_stack(cpu, delta, kqvm_val_i64(KQVM_TYPE_BOOL, ok ? 1 : 0));
    return 1;
}

/* tls_context_set_min_version(ctx: int64, version: int32) -> bool. */
static int kqvm_native_tls_context_set_min_version(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t ctx_v = kqvm_native_read_stack(cpu, 0, &d0);
    size_t d1;
    kqvm_val_t version_v = kqvm_native_read_stack(cpu, d0, &d1);
    size_t delta = d0 + d1;

    int ok = 0;
    pal_mutex_lock(g_kqvm_tls_mutex);
    kqvm_tls_ctx_slot_t* slot = kqvm_tls_ctx_locked(ctx_v.as.i64);
    if (slot != NULL) {
        ok = kqvm_tls_apply_min_version(slot->ctx, version_v.as.i64);
    }
    pal_mutex_unlock(g_kqvm_tls_mutex);
    kqvm_native_write_stack(cpu, delta, kqvm_val_i64(KQVM_TYPE_BOOL, ok ? 1 : 0));
    return 1;
}

/* ---- Session setup ------------------------------------------------------ */

/* tls_wrap_socket(ctx: int64, sock_handle: int64, hostname: string,
 * is_server: bool) -> int64. */
static int kqvm_native_tls_wrap_socket(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t ctx_v = kqvm_native_read_stack(cpu, 0, &d0);
    size_t d1;
    kqvm_val_t sock_v = kqvm_native_read_stack(cpu, d0, &d1);
    size_t d2;
    kqvm_val_t host_v = kqvm_native_read_stack(cpu, d0 + d1, &d2);
    size_t d3;
    kqvm_val_t server_v = kqvm_native_read_stack(cpu, d0 + d1 + d2, &d3);
    size_t delta = d0 + d1 + d2 + d3;

    char hostname[KQVM_TLS_MAX_HOSTNAME];
    kqvm_tls_read_text(cpu, host_v.as.u64, hostname, sizeof(hostname));
    int is_server = server_v.as.u64 != 0;
    /* The handle is net.socket's own, so this is where the two native
     * modules meet -- see native.h's note on kqvm_net_socket_fd. */
    pal_socket_t fd = kqvm_net_socket_fd(sock_v.as.i64);

    int64_t handle = -1;
    pal_mutex_lock(g_kqvm_tls_mutex);
    kqvm_tls_ctx_slot_t* slot = kqvm_tls_ctx_locked(ctx_v.as.i64);
    int check_hostname = (slot != NULL) ? slot->check_hostname : 0;
    SSL_CTX* ctx = (slot != NULL) ? slot->ctx : NULL;
    if (ctx != NULL && fd != PAL_SOCKET_INVALID) {
        /* A client that must check a hostname and was given none cannot
         * proceed -- refused before any SSL is made, answered -1 like
         * every other failure to wrap. */
        int usable = is_server || !check_hostname || hostname[0] != '\0';
        SSL* ssl = usable ? SSL_new(ctx) : NULL;
        if (ssl != NULL) {
            /* SSL_set_fd takes an int: on Windows OpenSSL documents passing
             * the SOCKET cast to int (socket values fit), the one place the
             * pal_socket_t is narrowed, by OpenSSL's API and not by us. */
            int ok = SSL_set_fd(ssl, (int)fd) == 1;
            if (ok && !is_server && hostname[0] != '\0') {
                /* SNI, so the peer knows which certificate to send. */
                SSL_set_tlsext_host_name(ssl, hostname);
                if (check_hostname) {
                    /* The per-SSL half of the context's check_hostname: bind
                     * the expected name so verification covers the identity
                     * as well as the chain. Through the verify parameters, as
                     * SSL_set1_host does (deprecated in OpenSSL 4):
                     * a name that parses as an IP address is checked as one. */
                    X509_VERIFY_PARAM* vp = SSL_get0_param(ssl);
                    ok = X509_VERIFY_PARAM_set1_ip_asc(vp, hostname) == 1 ||
                         X509_VERIFY_PARAM_set1_host(vp, hostname, 0) == 1;
                }
            }
            if (ok) {
                /* The handshake is DEFERRED: both sides set their state here
                 * and tls_handshake drives it, matching
                 * do_handshake_on_connect=False. */
                if (is_server) {
                    SSL_set_accept_state(ssl);
                } else {
                    SSL_set_connect_state(ssl);
                }
                handle = kqvm_tls_store_session_locked(ssl, sock_v.as.i64, fd, is_server);
            }
            if (handle <= 0) {
                SSL_free(ssl);
                handle = -1;
            }
        }
    }
    pal_mutex_unlock(g_kqvm_tls_mutex);
    if (handle > 0) {
        kqvm_net_socket_retain(sock_v.as.i64);   /* the session owns its socket too */
    }
    if (handle < 0) {
        ERR_clear_error();
    }
    kqvm_native_write_stack(cpu, delta, kqvm_val_i64(KQVM_TYPE_INT64, handle));
    return 1;
}

/* ---- Blocking I/O -------------------------------------------------------
 * Handshake, send, recv and shutdown all wait on the peer, so each follows
 * net.socket's shape exactly: resume-check first (before touching the
 * arguments, which are still on the stack where the original call left
 * them), then read arguments, build a heap context, hand it over.
 */

typedef struct kqvm_tls_io_ctx {
    int64_t handle;
    int nonblocking;   /* the call runs in the actor's thread and must not wait */
    SSL* ssl;
    pal_socket_t fd;
    int32_t max_len;
    int64_t timeout_ms;
    uint8_t* payload;
    uint32_t payload_len;
    uint32_t again;    /* over a blocking socket: what the last SSL call waits for (KQVM_IO_*) */
} kqvm_tls_io_ctx_t;

static kqvm_tls_io_ctx_t* kqvm_tls_ctx_new(void) {
    kqvm_tls_io_ctx_t* ctx = (kqvm_tls_io_ctx_t*)pal_alloc(sizeof(kqvm_tls_io_ctx_t));
    if (ctx != NULL) {
        memset(ctx, 0, sizeof(*ctx));
    }
    return ctx;
}

static void kqvm_tls_io_ctx_free(kqvm_tls_io_ctx_t* ctx) {
    if (ctx != NULL) {
        free(ctx->payload);
        pal_free(ctx);
    }
}

/* The call: over a blocking socket, through kqvm_cpu_io_start (io.h) -- the reactor where the
 * system has one, a thread of its own elsewhere; over a non-blocking one, its attempt once,
 * here, in the actor's thread, its cause taken as kqvm_cpu_io_start takes it. */
static int kqvm_tls_start(kqvm_cpu_t* cpu, uint32_t native_id, size_t delta, const kqvm_io_ops_t* ops,
                          kqvm_tls_io_ctx_t* ctx) {
    kqvm_tls_set_waits(ctx->handle, 0);
    if (!ctx->nonblocking) {
        /* The socket never blocks in the system, reactor or not: an SSL call that would wait
         * returns, its lock is let go, and the wait is kqvm_cpu_io_start's -- a reader waiting
         * for the peer never keeps a writer out of the session. Without a reactor, set again
         * at each call: net.socket's set_blocking changes the system's mode there. */
        if (!kqvm_io_reactor_available()) {
            (void)pal_socket_set_blocking(ctx->fd, 0);
        }
        return kqvm_cpu_io_start(cpu, native_id, 1, delta, ctx->fd, ctx->timeout_ms, ops, ctx);
    }
    int faulted = 0;
    uint32_t again = 0;
    kqvm_native_os_error_begin(cpu);
    kqvm_val_t value = ops->attempt(cpu, ctx, &again, &faulted);
    kqvm_native_os_error_capture(cpu);
    kqvm_native_write_stack(cpu, delta, value);
    return 1;
}

/* After an attempt's SSL call that waits over a blocking socket: hands what for to the caller
 * of the attempt, which keeps the context and calls again when the socket is ready. */
static int kqvm_tls_hand_wait(kqvm_tls_io_ctx_t* ctx, uint32_t* again) {
    if (ctx->again == 0) {
        return 0;
    }
    *again = ctx->again;
    ctx->again = 0;
    return 1;
}

/* The socket's time limit, for the calls of a session that wait (the session's socket's). */
static int64_t kqvm_tls_socket_timeout(int64_t handle) {
    if (g_kqvm_tls_mutex == NULL) {
        return 0;
    }
    pal_mutex_lock(g_kqvm_tls_mutex);
    kqvm_tls_sess_slot_t* slot = kqvm_tls_session_locked(handle);
    int64_t sock_handle = (slot != NULL) ? slot->sock_handle : 0;
    pal_mutex_unlock(g_kqvm_tls_mutex);
    return sock_handle != 0 ? kqvm_net_socket_timeout_ms(sock_handle) : 0;
}

/* After an SSL call that returned `ret` <= 0: whether it only waits for the network -- no
 * failure, no cause. Over a non-blocking socket the session then keeps for what; over a
 * blocking one (non-blocking in the system, for the reactor) the attempt waits for it
 * (ctx->again, kqvm_tls_hand_wait). */
static int kqvm_tls_call_waits(kqvm_tls_io_ctx_t* ctx, int ret) {
    int waits = kqvm_tls_waits_for(ctx->ssl, ret);
    if (waits == 0) {
        return 0;
    }
    if (ctx->nonblocking) {
        kqvm_tls_set_waits(ctx->handle, waits);
    } else {
        ctx->again = waits == KQVM_TLS_STATE_WANTS_WRITE ? KQVM_IO_WRITE : KQVM_IO_READ;
    }
    ERR_clear_error();
    pal_os_error_clear();
    return 1;
}

/* Before each SSL call that does I/O (SSL_do_handshake, SSL_read, SSL_write, SSL_shutdown):
 * SSL_get_error reads the thread's OpenSSL error queue, and an error another call left there
 * (a native of crypto or x509, of any actor on this thread) would be read as this call's -- a
 * read that waits would end as a lost session. The queue is emptied, then the system's cause. */
static void kqvm_tls_call_begin(void) {
    ERR_clear_error();
    pal_os_error_clear();
}

/* Whether a failed SSL call failed in the socket, with the system's cause. Read through the PAL:
 * a Winsock failure (a read whose time limit passed, WSAETIMEDOUT) sets WSAGetLastError and
 * never errno. Every SSL call is preceded by pal_os_error_clear. */
static int kqvm_tls_socket_failed(SSL* ssl, int ret) {
    pal_os_error_t cause = pal_os_error_take();
    return SSL_get_error(ssl, ret) == SSL_ERROR_SYSCALL && cause.code != 0;
}

/* After a failed SSL call, in its worker: the system's cause stays for os_error (read by
 * kqvm_cpu_blocking_start after the work) only when the socket failed
 * (kqvm_tls_socket_failed); a failure of the protocol leaves no cause -- what OpenSSL's own
 * calls left in errno or GetLastError on the way is not one. Before ERR_clear_error. */
static void kqvm_tls_keep_socket_cause(SSL* ssl, int ret) {
    int saved = errno;
    if (kqvm_tls_socket_failed(ssl, ret)) {
        errno = saved;
        return;
    }
    pal_os_error_clear();
}

/* An attempt with the session's lock held around its SSL calls (kqvm_tls_io_lock). A session
 * closed meanwhile ends the call as a closed socket ends it (KQVM_IO_ABORT_CLOSED). */
typedef kqvm_val_t (*kqvm_tls_attempt_fn)(kqvm_cpu_t* cpu, void* raw, uint32_t* again, int* out_faulted);
typedef kqvm_val_t (*kqvm_tls_abort_fn)(kqvm_cpu_t* cpu, void* raw, int reason, int* out_faulted);

static kqvm_val_t kqvm_tls_locked(kqvm_tls_attempt_fn call, kqvm_tls_abort_fn abort_call, kqvm_cpu_t* cpu,
                                  void* raw, uint32_t* again, int* out_faulted) {
    kqvm_tls_io_ctx_t* ctx = (kqvm_tls_io_ctx_t*)raw;
    pal_mutex_t* lock = kqvm_tls_io_lock(ctx->handle, ctx->ssl);
    if (lock == NULL) {
        return abort_call(cpu, raw, KQVM_IO_ABORT_CLOSED, out_faulted);
    }
    kqvm_val_t value = call(cpu, raw, again, out_faulted);
    kqvm_tls_io_unlock(lock);
    return value;
}

static kqvm_val_t kqvm_tls_handshake_call(kqvm_cpu_t* cpu, void* raw, uint32_t* again, int* out_faulted) {
    kqvm_tls_io_ctx_t* ctx = (kqvm_tls_io_ctx_t*)raw;
    *out_faulted = 0;
    (void)cpu;
    int32_t result;
    kqvm_tls_call_begin();
    int rc = SSL_do_handshake(ctx->ssl);
    if (rc != 1 && kqvm_tls_call_waits(ctx, rc)) {
        if (kqvm_tls_hand_wait(ctx, again)) {
            return kqvm_val_i64(KQVM_TYPE_INT32, -1);
        }
        kqvm_tls_io_ctx_free(ctx);
        return kqvm_val_i64(KQVM_TYPE_INT32, KQVM_TLS_HANDSHAKE_WAITS);
    }
    if (rc == 1) {
        kqvm_tls_mark_handshaken(ctx->handle);
        if (SSL_is_server(ctx->ssl)) {
            /* The session ticket the handshake no longer writes (see the server context):
             * queued now, it goes out with the server's first write, so a client that
             * exchanges data can resume, and one that closes at once cannot fail the
             * accept. Its result does not matter: without a ticket, no resumption. */
            (void)SSL_new_session_ticket(ctx->ssl);
        }
        result = 0;
    } else if (kqvm_tls_keep_socket_cause(ctx->ssl, rc), SSL_get_verify_result(ctx->ssl) != X509_V_OK) {
        /* The one failure the Koloq side distinguishes: a chain or hostname
         * that did not check out, which tls.kq turns into a different
         * exception from a transport failure. A failed verification also
         * fails the handshake; OpenSSL keeps
         * the verdict on the SSL itself, so testing it first is what
         * makes the certificate error win over the generic one. */
        result = 1;
    } else {
        result = -1;
    }
    if (result != 0) {
        ERR_clear_error();
    }
    kqvm_tls_io_ctx_free(ctx);
    return kqvm_val_i64(KQVM_TYPE_INT32, result);
}

/* A handshake that could not end: failed. */
static kqvm_val_t kqvm_tls_abort_i32(kqvm_cpu_t* cpu, void* raw, int reason, int* out_faulted) {
    (void)cpu;
    (void)reason;
    *out_faulted = 0;
    kqvm_tls_io_ctx_free((kqvm_tls_io_ctx_t*)raw);
    return kqvm_val_i64(KQVM_TYPE_INT32, -1);
}

static kqvm_val_t kqvm_tls_handshake_attempt(kqvm_cpu_t* cpu, void* raw, uint32_t* again, int* out_faulted) {
    return kqvm_tls_locked(kqvm_tls_handshake_call, kqvm_tls_abort_i32, cpu, raw, again, out_faulted);
}

static const kqvm_io_ops_t kqvm_tls_handshake_ops = {kqvm_tls_handshake_attempt, kqvm_tls_abort_i32};

/* tls_handshake(ssl_handle: int64, timeout_ms: int64) -> int32: 0 done, 1 the peer's certificate
 * refused, -1 failed, 2 waiting for the network (a non-blocking socket: tls_io_state says for
 * what). */
static int kqvm_native_tls_handshake(kqvm_cpu_t* cpu) {
    if (kqvm_cpu_blocking_resume(cpu, KQVM_NATIVE_ID_TLS_HANDSHAKE)) {
        return 1;
    }
    kqvm_native_os_error_clear(cpu); /* the work's own cause comes with its result */
    size_t d0;
    kqvm_val_t sess_v = kqvm_native_read_stack(cpu, 0, &d0);
    size_t d1;
    kqvm_val_t timeout_v = kqvm_native_read_stack(cpu, d0, &d1);
    size_t delta = d0 + d1;

    pal_socket_t fd = PAL_SOCKET_INVALID;
    SSL* ssl = kqvm_tls_ssl_of(sess_v.as.i64, &fd);
    kqvm_tls_io_ctx_t* ctx = (ssl != NULL) ? kqvm_tls_ctx_new() : NULL;
    if (ctx == NULL) {
        kqvm_native_write_stack(cpu, delta, kqvm_val_i64(KQVM_TYPE_INT32, -1));
        return 1;
    }
    ctx->handle = sess_v.as.i64;
    ctx->nonblocking = kqvm_tls_is_nonblocking(sess_v.as.i64);
    ctx->ssl = ssl;
    ctx->fd = fd;
    ctx->timeout_ms = timeout_v.as.i64 > 0 ? timeout_v.as.i64 : 0;
    return kqvm_tls_start(cpu, KQVM_NATIVE_ID_TLS_HANDSHAKE, delta, &kqvm_tls_handshake_ops, ctx);
}

static kqvm_val_t kqvm_tls_send_call(kqvm_cpu_t* cpu, void* raw, uint32_t* again, int* out_faulted) {
    kqvm_tls_io_ctx_t* ctx = (kqvm_tls_io_ctx_t*)raw;
    *out_faulted = 0;
    (void)cpu;
    kqvm_tls_call_begin();
    /* Over a non-blocking socket a write may go out in part, and one that waited is made
     * again from the bytes that did not leave, in another array: OpenSSL is told both. */
    if (ctx->nonblocking) {
        SSL_set_mode(ctx->ssl, SSL_MODE_ENABLE_PARTIAL_WRITE | SSL_MODE_ACCEPT_MOVING_WRITE_BUFFER);
    } else {
        SSL_clear_mode(ctx->ssl, SSL_MODE_ENABLE_PARTIAL_WRITE);
    }
    int sent = SSL_write(ctx->ssl, ctx->payload, (int)ctx->payload_len);
    if (sent <= 0 && kqvm_tls_call_waits(ctx, sent)) {
        if (kqvm_tls_hand_wait(ctx, again)) {
            return kqvm_val_i64(KQVM_TYPE_INT32, -1);   /* made again, the same bytes */
        }
        sent = 0;
    } else if (sent <= 0) {
        kqvm_tls_keep_socket_cause(ctx->ssl, sent);
        ERR_clear_error();
    }
    kqvm_tls_io_ctx_free(ctx);
    return kqvm_val_i64(KQVM_TYPE_INT32, (sent < 0) ? -1 : (int64_t)sent);
}

static kqvm_val_t kqvm_tls_send_attempt(kqvm_cpu_t* cpu, void* raw, uint32_t* again, int* out_faulted) {
    return kqvm_tls_locked(kqvm_tls_send_call, kqvm_tls_abort_i32, cpu, raw, again, out_faulted);
}

static const kqvm_io_ops_t kqvm_tls_send_ops = {kqvm_tls_send_attempt, kqvm_tls_abort_i32};

/* tls_send(ssl_handle: int64, data: array<uint8,0>) -> int32. */
static int kqvm_native_tls_send(kqvm_cpu_t* cpu) {
    if (kqvm_cpu_blocking_resume(cpu, KQVM_NATIVE_ID_TLS_SEND)) {
        return 1;
    }
    kqvm_native_os_error_clear(cpu); /* the work's own cause comes with its result */
    size_t d0;
    kqvm_val_t sess_v = kqvm_native_read_stack(cpu, 0, &d0);
    size_t d1;
    const uint8_t* data;
    uint32_t data_len;
    if (!kqvm_tls_read_bytes(cpu, d0, &d1, &data, &data_len)) {
        return 0;
    }
    size_t delta = d0 + d1;

    pal_socket_t fd = PAL_SOCKET_INVALID;
    SSL* ssl = kqvm_tls_ssl_of(sess_v.as.i64, &fd);
    kqvm_tls_io_ctx_t* ctx = (ssl != NULL) ? kqvm_tls_ctx_new() : NULL;
    if (ctx == NULL) {
        kqvm_native_write_stack(cpu, delta, kqvm_val_i64(KQVM_TYPE_INT32, -1));
        return 1;
    }
    ctx->fd = fd;
    ctx->timeout_ms = kqvm_tls_socket_timeout(sess_v.as.i64);
    /* The payload is COPIED out of the VM heap before the background thread
     * touches it, for the same reason net.socket's send copies: the actor is
     * parked, but its heap is not pinned. */
    ctx->ssl = ssl;
    ctx->handle = sess_v.as.i64;
    ctx->nonblocking = kqvm_tls_is_nonblocking(sess_v.as.i64);
    ctx->payload_len = data_len;
    if (data_len > 0) {
        ctx->payload = (uint8_t*)malloc(data_len);
        if (ctx->payload == NULL) {
            kqvm_tls_io_ctx_free(ctx);
            kqvm_native_write_stack(cpu, delta, kqvm_val_i64(KQVM_TYPE_INT32, -1));
            return 1;
        }
        memcpy(ctx->payload, data, data_len);
    }
    return kqvm_tls_start(cpu, KQVM_NATIVE_ID_TLS_SEND, delta, &kqvm_tls_send_ops, ctx);
}

/* Whether a failed SSL_read was a clean end of stream rather than an error.
 * Three shapes count as "the peer is done":
 *   - SSL_ERROR_ZERO_RETURN, a proper close_notify;
 *   - SSL_ERROR_SSL / UNEXPECTED_EOF_WHILE_READING, OpenSSL 3.x's report of
 *     a peer that closed the TCP connection without one;
 *   - SSL_ERROR_SYSCALL without a cause of the system, the same thing on OpenSSL 1.1.
 * The last two are a peer closing without close_notify, deliberately
 * treated as EOF: an HTTP server answering
 * `Connection: close` does it on every response.
 * A timeout (EAGAIN from SO_RCVTIMEO, WSAETIMEDOUT on Windows) is NOT one of them -- a timeout
 * is an error, and reporting it as EOF would
 * silently truncate a slow response. */
static int kqvm_tls_read_is_eof(SSL* ssl, int ret) {
    int err = SSL_get_error(ssl, ret);
    if (err == SSL_ERROR_ZERO_RETURN) {
        return 1;
    }
    if (err == SSL_ERROR_SYSCALL) {
        return !kqvm_tls_socket_failed(ssl, ret);
    }
    if (err == SSL_ERROR_SSL) {
        unsigned long reason = ERR_GET_REASON(ERR_peek_last_error());
#ifdef SSL_R_UNEXPECTED_EOF_WHILE_READING
        if (reason == SSL_R_UNEXPECTED_EOF_WHILE_READING) {
            return 1;
        }
#else
        (void)reason;
#endif
    }
    return 0;
}

/* Takes at most `cap` of the bytes tls_recv_text kept into `out`; how many. */
static uint32_t kqvm_tls_take_held(int64_t handle, uint8_t* out, uint32_t cap) {
    uint32_t n = 0;
    pal_mutex_lock(g_kqvm_tls_mutex);
    kqvm_tls_sess_slot_t* slot = kqvm_tls_session_at_locked(handle);
    if (slot != NULL && slot->held_len > 0 && cap > 0) {
        n = slot->held_len < cap ? slot->held_len : cap;
        memcpy(out, slot->held, n);
        memmove(slot->held, slot->held + n, slot->held_len - n);
        slot->held_len -= n;
    }
    pal_mutex_unlock(g_kqvm_tls_mutex);
    return n;
}

static kqvm_val_t kqvm_tls_recv_call(kqvm_cpu_t* cpu, void* raw, uint32_t* again, int* out_faulted) {
    kqvm_tls_io_ctx_t* ctx = (kqvm_tls_io_ctx_t*)raw;
    *out_faulted = 0;
    uint32_t want = (ctx->max_len > 0) ? (uint32_t)ctx->max_len : 0;
    uint8_t* buf = (want > 0) ? (uint8_t*)malloc(want) : NULL;
    int got = 0;
    int failed = 0;
    /* What a text read kept comes first: the bytes are the stream's, in its order. */
    uint32_t kept = (buf != NULL) ? kqvm_tls_take_held(ctx->handle, buf, want) : 0;
    if (kept > 0) {
        got = (int)kept;
    } else if (want > 0 && buf != NULL) {
        kqvm_tls_call_begin();
        got = SSL_read(ctx->ssl, buf, (int)want);
        if (got <= 0 && kqvm_tls_call_waits(ctx, got)) {
            if (kqvm_tls_hand_wait(ctx, again)) {
                free(buf);
                return kqvm_val_i64(KQVM_TYPE_INT64, 0);
            }
            got = 0;
        } else if (got <= 0) {
            failed = !kqvm_tls_read_is_eof(ctx->ssl, got);
            if (failed) {
                kqvm_tls_keep_socket_cause(ctx->ssl, got);
            }
            got = 0;
            ERR_clear_error();
        }
    }
    /* An empty array means EOF *or* error, which is exactly why
     * tls_recv_failed exists as a separate call. */
    kqvm_tls_set_recv_failed(ctx->handle, failed);
    kqvm_val_t result = kqvm_tls_make_bytes(cpu, buf, (uint32_t)got);
    free(buf);
    kqvm_tls_io_ctx_free(ctx);
    return result;
}

/* A receive that could not end -- its time limit passed, its socket was closed: failed, as a
 * receive whose system time limit passes fails. */
static kqvm_val_t kqvm_tls_recv_abort(kqvm_cpu_t* cpu, void* raw, int reason, int* out_faulted) {
    (void)reason;
    *out_faulted = 0;
    kqvm_tls_io_ctx_t* ctx = (kqvm_tls_io_ctx_t*)raw;
    kqvm_tls_set_recv_failed(ctx->handle, 1);
    kqvm_tls_io_ctx_free(ctx);
    return kqvm_tls_make_bytes(cpu, NULL, 0);
}

static kqvm_val_t kqvm_tls_recv_attempt(kqvm_cpu_t* cpu, void* raw, uint32_t* again, int* out_faulted) {
    return kqvm_tls_locked(kqvm_tls_recv_call, kqvm_tls_recv_abort, cpu, raw, again, out_faulted);
}

static const kqvm_io_ops_t kqvm_tls_recv_ops = {kqvm_tls_recv_attempt, kqvm_tls_recv_abort};

/* tls_recv(ssl_handle: int64, max_bytes: int32) -> array<uint8,0>. */
static int kqvm_native_tls_recv(kqvm_cpu_t* cpu) {
    if (kqvm_cpu_blocking_resume(cpu, KQVM_NATIVE_ID_TLS_RECV)) {
        return 1;
    }
    kqvm_native_os_error_clear(cpu); /* the work's own cause comes with its result */
    size_t d0;
    kqvm_val_t sess_v = kqvm_native_read_stack(cpu, 0, &d0);
    size_t d1;
    kqvm_val_t max_v = kqvm_native_read_stack(cpu, d0, &d1);
    size_t delta = d0 + d1;

    pal_socket_t fd = PAL_SOCKET_INVALID;
    SSL* ssl = kqvm_tls_ssl_of(sess_v.as.i64, &fd);
    kqvm_tls_io_ctx_t* ctx = (ssl != NULL) ? kqvm_tls_ctx_new() : NULL;
    if (ctx == NULL) {
        /* An unknown session reads as failed, not as a clean EOF --
         * tls_recv_failed answers `true` for one too. */
        kqvm_tls_set_recv_failed(sess_v.as.i64, 1);
        kqvm_native_write_stack(cpu, delta, kqvm_tls_make_bytes(cpu, NULL, 0));
        return 1;
    }
    ctx->handle = sess_v.as.i64;
    ctx->nonblocking = kqvm_tls_is_nonblocking(sess_v.as.i64);
    ctx->ssl = ssl;
    ctx->fd = fd;
    ctx->timeout_ms = kqvm_tls_socket_timeout(sess_v.as.i64);
    ctx->max_len = (int32_t)max_v.as.i64;
    return kqvm_tls_start(cpu, KQVM_NATIVE_ID_TLS_RECV, delta, &kqvm_tls_recv_ops, ctx);
}

/* The length of the longest prefix of `data` that does not end inside a UTF-8 sequence (a lead
 * byte in the last three whose sequence is not complete marks the cut), and the length of the
 * sequence a lead byte starts: net.tls's __tls_utf8_prefix and __tls_utf8_length. */
static uint32_t kqvm_tls_utf8_length(uint8_t lead) {
    return lead >= 0xF0 ? 4u : (lead >= 0xE0 ? 3u : 2u);
}

static uint32_t kqvm_tls_utf8_cut(const uint8_t* data, uint32_t n) {
    for (uint32_t back = 1; back <= 3 && back <= n; back++) {
        uint8_t b = data[n - back];
        if (b < 0x80) {
            return n;
        }
        if (b >= 0xC0) {
            return back < kqvm_tls_utf8_length(b) ? n - back : n;
        }
    }
    return n;
}

/* After an SSL_read into `buf` that returned `ret`: adds what it read to `*len`, or says why it
 * did not -- waits (the session keeps for what), ended (the end of the stream) or failed. */
static void kqvm_tls_text_read(kqvm_tls_io_ctx_t* ctx, int ret, uint32_t* len, int* waits,
                               int* ended, int* failed) {
    if (ret > 0) {
        *len += (uint32_t)ret;
    } else if (kqvm_tls_call_waits(ctx, ret)) {
        *waits = 1;
    } else if (kqvm_tls_read_is_eof(ctx->ssl, ret)) {
        *ended = 1;
        ERR_clear_error();
    } else {
        *failed = 1;
        kqvm_tls_keep_socket_cause(ctx->ssl, ret);
        ERR_clear_error();
    }
}

/* At most `max` bytes, then the 1 to 3 that complete a character the read cut, when they are
 * there; a character still not complete (its bytes not come yet) is kept in the session for the
 * next read, so the bytes given never end inside one -- but at the end of the stream, which
 * gives them all. */
static kqvm_val_t kqvm_tls_recv_text_call(kqvm_cpu_t* cpu, void* raw, uint32_t* again, int* out_faulted) {
    kqvm_tls_io_ctx_t* ctx = (kqvm_tls_io_ctx_t*)raw;
    *out_faulted = 0;
    uint32_t want = (ctx->max_len > 0) ? (uint32_t)ctx->max_len : 0;
    uint8_t* buf = (uint8_t*)malloc((size_t)want + 8);
    uint32_t len = 0;
    int waits = 0;
    int ended = 0;
    int failed = buf == NULL;
    if (buf != NULL) {
        len = kqvm_tls_take_held(ctx->handle, buf, 4);
        kqvm_tls_call_begin();
        if (want > 0) {
            kqvm_tls_text_read(ctx, SSL_read(ctx->ssl, buf + len, (int)want), &len, &waits, &ended, &failed);
        }
        while (!waits && !ended && !failed && len > 0) {
            uint32_t cut = kqvm_tls_utf8_cut(buf, len);
            if (cut == len) {
                break;
            }
            int need = (int)(kqvm_tls_utf8_length(buf[cut]) - (len - cut));
            kqvm_tls_call_begin();
            kqvm_tls_text_read(ctx, SSL_read(ctx->ssl, buf + len, need), &len, &waits, &ended, &failed);
        }
    }
    if (waits && ctx->again != 0) {
        /* Over a blocking socket: what came is given, unless it is no whole character yet --
         * then it is kept, and the call waits for the rest. */
        uint32_t whole = len > 0 ? kqvm_tls_utf8_cut(buf, len) : 0;
        if (whole == 0) {
            pal_mutex_lock(g_kqvm_tls_mutex);
            kqvm_tls_sess_slot_t* slot = kqvm_tls_session_locked(ctx->handle);
            if (slot != NULL && len > 0) {
                memcpy(slot->held, buf, len);
                slot->held_len = len;
            }
            pal_mutex_unlock(g_kqvm_tls_mutex);
            free(buf);
            kqvm_tls_hand_wait(ctx, again);
            return kqvm_val_i64(KQVM_TYPE_INT64, 0);
        }
        ctx->again = 0;
    }
    uint32_t give = failed ? 0 : len;
    if (!failed && !ended) {
        uint32_t cut = kqvm_tls_utf8_cut(buf, len);
        if (cut < len) {
            pal_mutex_lock(g_kqvm_tls_mutex);
            kqvm_tls_sess_slot_t* slot = kqvm_tls_session_locked(ctx->handle);
            if (slot != NULL) {
                memcpy(slot->held, buf + cut, len - cut);
                slot->held_len = len - cut;
            }
            pal_mutex_unlock(g_kqvm_tls_mutex);
            give = cut;
        }
    }
    kqvm_tls_set_recv_failed(ctx->handle, failed);
    kqvm_val_t result = kqvm_tls_make_bytes(cpu, buf, give);
    free(buf);
    kqvm_tls_io_ctx_free(ctx);
    return result;
}

static kqvm_val_t kqvm_tls_recv_text_attempt(kqvm_cpu_t* cpu, void* raw, uint32_t* again, int* out_faulted) {
    return kqvm_tls_locked(kqvm_tls_recv_text_call, kqvm_tls_recv_abort, cpu, raw, again, out_faulted);
}

static const kqvm_io_ops_t kqvm_tls_recv_text_ops = {kqvm_tls_recv_text_attempt, kqvm_tls_recv_abort};

/* tls_recv_text(ssl_handle: int64, max_bytes: int32) -> array<uint8,0>: bytes that never end
 * inside a UTF-8 character (kqvm_tls_recv_text_attempt); empty with tls_recv_failed for a failure,
 * with tls_io_state for a wait, else the end of the stream. */
static int kqvm_native_tls_recv_text(kqvm_cpu_t* cpu) {
    if (kqvm_cpu_blocking_resume(cpu, KQVM_NATIVE_ID_TLS_RECV_TEXT)) {
        return 1;
    }
    kqvm_native_os_error_clear(cpu); /* the work's own cause comes with its result */
    size_t d0;
    kqvm_val_t sess_v = kqvm_native_read_stack(cpu, 0, &d0);
    size_t d1;
    kqvm_val_t max_v = kqvm_native_read_stack(cpu, d0, &d1);
    size_t delta = d0 + d1;

    pal_socket_t fd = PAL_SOCKET_INVALID;
    SSL* ssl = kqvm_tls_ssl_of(sess_v.as.i64, &fd);
    kqvm_tls_io_ctx_t* ctx = (ssl != NULL) ? kqvm_tls_ctx_new() : NULL;
    if (ctx == NULL) {
        kqvm_tls_set_recv_failed(sess_v.as.i64, 1);
        kqvm_native_write_stack(cpu, delta, kqvm_tls_make_bytes(cpu, NULL, 0));
        return 1;
    }
    ctx->handle = sess_v.as.i64;
    ctx->nonblocking = kqvm_tls_is_nonblocking(sess_v.as.i64);
    ctx->ssl = ssl;
    ctx->fd = fd;
    ctx->timeout_ms = kqvm_tls_socket_timeout(sess_v.as.i64);
    ctx->max_len = (int32_t)max_v.as.i64;
    return kqvm_tls_start(cpu, KQVM_NATIVE_ID_TLS_RECV_TEXT, delta, &kqvm_tls_recv_text_ops, ctx);
}

/* tls_recv_failed(ssl_handle: int64) -> bool. */
static int kqvm_native_tls_recv_failed(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t sess_v = kqvm_native_read_stack(cpu, 0, &d0);
    pal_mutex_lock(g_kqvm_tls_mutex);
    kqvm_tls_sess_slot_t* slot = kqvm_tls_session_at_locked(sess_v.as.i64);
    /* An unknown handle answers `true`: no session, no successful read. */
    int failed = (slot != NULL) ? slot->recv_failed : 1;
    pal_mutex_unlock(g_kqvm_tls_mutex);
    kqvm_native_write_stack(cpu, d0, kqvm_val_i64(KQVM_TYPE_BOOL, failed ? 1 : 0));
    return 1;
}

/* tls_io_state(ssl_handle: int64) -> int32: KQVM_TLS_STATE_* bits -- whether the last
 * handshake, send or receive stopped because it would have waited, and for what; whether the
 * socket under the session is non-blocking now. */
static int kqvm_native_tls_io_state(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t sess_v = kqvm_native_read_stack(cpu, 0, &d0);
    int state = 0;
    if (g_kqvm_tls_mutex != NULL) {
        pal_mutex_lock(g_kqvm_tls_mutex);
        kqvm_tls_sess_slot_t* slot = kqvm_tls_session_at_locked(sess_v.as.i64);
        if (slot != NULL && slot->waits != 0) {
            state = KQVM_TLS_STATE_WOULD_BLOCK | slot->waits;
        }
        pal_mutex_unlock(g_kqvm_tls_mutex);
    }
    if (kqvm_tls_is_nonblocking(sess_v.as.i64)) {
        state |= KQVM_TLS_STATE_NONBLOCKING;
    }
    kqvm_native_write_stack(cpu, d0, kqvm_val_i64(KQVM_TYPE_INT32, state));
    return 1;
}

/* ---- Introspection ------------------------------------------------------ */

/* tls_verify_error(ssl_handle: int64) -> string: why the peer's certificate was refused, in
 * the words of net.tls's messages for revocation, OpenSSL's otherwise; "" when it was not. */
static int kqvm_native_tls_verify_error(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t sess_v = kqvm_native_read_stack(cpu, 0, &d0);
    pal_mutex_t* lock = kqvm_tls_io_lock(sess_v.as.i64, NULL);   /* no close frees it meanwhile */
    SSL* ssl = (lock != NULL) ? kqvm_tls_ssl_of(sess_v.as.i64, NULL) : NULL;
    long err = (ssl != NULL) ? SSL_get_verify_result(ssl) : X509_V_OK;
    kqvm_tls_io_unlock(lock);
    const char* text = "";
    switch (err) {
        case X509_V_OK: break;
        case X509_V_ERR_CERT_REVOKED: text = "the certificate is revoked"; break;
        case X509_V_ERR_CRL_HAS_EXPIRED: text = "the revocation list has expired"; break;
        case X509_V_ERR_CRL_NOT_YET_VALID: text = "the revocation list is not valid yet"; break;
        case X509_V_ERR_UNABLE_TO_GET_CRL: text = "no revocation list of the certificate's authority"; break;
        case X509_V_ERR_CRL_SIGNATURE_FAILURE: text = "the revocation list's signature does not check"; break;
        default: text = X509_verify_cert_error_string(err); break;
    }
    kqvm_tls_write_string(cpu, d0, text, strlen(text));
    return 1;
}

/* tls_get_peer_cert(ssl_handle: int64) -> string. */
static int kqvm_native_tls_get_peer_cert(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t sess_v = kqvm_native_read_stack(cpu, 0, &d0);

    pal_mutex_t* lock = kqvm_tls_io_lock(sess_v.as.i64, NULL);   /* no close frees it meanwhile */
    SSL* ssl = (lock != NULL) ? kqvm_tls_ssl_of(sess_v.as.i64, NULL) : NULL;
    X509* cert = (ssl != NULL) ? SSL_get1_peer_certificate(ssl) : NULL;   /* a reference of its own */
    kqvm_tls_io_unlock(lock);
    if (cert == NULL) {
        kqvm_tls_write_string(cpu, d0, "", 0);
        return 1;
    }
    uint8_t* der = NULL;
    int der_len = i2d_X509(cert, &der);
    X509_free(cert);
    if (der_len <= 0) {
        OPENSSL_free(der);
        ERR_clear_error();
        kqvm_tls_write_string(cpu, d0, "", 0);
        return 1;
    }

    /* The same eight `key=value` lines `crypto.x509.parse` produces, minus
     * its `version`/`is_ca` tail -- one formatter for both, so the two
     * spellings cannot drift (native.h, kqvm_crypto_x509_describe). */
    char text[KQVM_TLS_CERT_TEXT];
    size_t len = kqvm_crypto_x509_describe(der, (uint32_t)der_len, text, sizeof(text), 0);
    if (len == 0) {
        /* Fall back to a bare fingerprint rather than losing the cert
         * entirely when the description cannot be built: the
         * caller can still pin it even if nothing else parsed. */
        uint8_t digest[EVP_MAX_MD_SIZE];
        unsigned int digest_len = 0;
        char hex[EVP_MAX_MD_SIZE * 2 + 1];
        hex[0] = '\0';
        if (EVP_Digest(der, (size_t)der_len, digest, &digest_len, EVP_sha256(), NULL) == 1) {
            for (unsigned int i = 0; i < digest_len; i++) {
                snprintf(hex + i * 2, 3, "%02x", digest[i]);
            }
        }
        int n = snprintf(text, sizeof(text),
                         "subject=\nissuer=\ncommon_name=\nsan=\nnot_before=\nnot_after=\n"
                         "serial_number=\nfingerprint_sha256=%s", hex);
        len = (n > 0) ? (size_t)n : 0;
    }
    OPENSSL_free(der);
    kqvm_tls_write_string(cpu, d0, text, len);
    return 1;
}

/* tls_get_peer_cert_der(ssl_handle: int64) -> array<uint8>: the peer's certificate in DER,
 * as `crypto.x509.Certificate.from_der` reads it; empty when the peer sent none. */
static int kqvm_native_tls_get_peer_cert_der(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t sess_v = kqvm_native_read_stack(cpu, 0, &d0);
    pal_mutex_t* lock = kqvm_tls_io_lock(sess_v.as.i64, NULL);   /* no close frees it meanwhile */
    SSL* ssl = (lock != NULL) ? kqvm_tls_ssl_of(sess_v.as.i64, NULL) : NULL;
    X509* cert = (ssl != NULL) ? SSL_get1_peer_certificate(ssl) : NULL;
    kqvm_tls_io_unlock(lock);
    uint8_t* der = NULL;
    int der_len = (cert != NULL) ? i2d_X509(cert, &der) : 0;
    X509_free(cert);
    if (der_len <= 0) {
        der_len = 0;
        ERR_clear_error();
    }
    kqvm_val_t result = kqvm_tls_make_bytes(cpu, der, (uint32_t)der_len);
    OPENSSL_free(der);
    if (result.as.u64 == 0) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    kqvm_native_write_stack(cpu, d0, result);
    return 1;
}

/* tls_get_alpn(ssl_handle: int64) -> string. */
static int kqvm_native_tls_get_alpn(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t sess_v = kqvm_native_read_stack(cpu, 0, &d0);
    pal_mutex_t* lock = kqvm_tls_io_lock(sess_v.as.i64, NULL);   /* no close frees it meanwhile */
    SSL* ssl = (lock != NULL) ? kqvm_tls_ssl_of(sess_v.as.i64, NULL) : NULL;
    const unsigned char* proto = NULL;
    unsigned int proto_len = 0;
    if (ssl != NULL) {
        SSL_get0_alpn_selected(ssl, &proto, &proto_len);
    }
    kqvm_tls_write_string(cpu, d0, (const char*)proto, (proto != NULL) ? proto_len : 0);
    kqvm_tls_io_unlock(lock);   /* after the copy: the name lives in the SSL */
    return 1;
}

/* tls_get_cipher(ssl_handle: int64) -> string. */
static int kqvm_native_tls_get_cipher(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t sess_v = kqvm_native_read_stack(cpu, 0, &d0);
    pal_mutex_t* lock = kqvm_tls_io_lock(sess_v.as.i64, NULL);   /* no close frees it meanwhile */
    SSL* ssl = (lock != NULL) ? kqvm_tls_ssl_of(sess_v.as.i64, NULL) : NULL;
    const char* name = NULL;
    /* Before the handshake there is no negotiated suite, so
     * the answer is empty there, whatever OpenSSL would report. */
    if (ssl != NULL && kqvm_tls_is_handshaken(sess_v.as.i64)) {
        const SSL_CIPHER* cipher = SSL_get_current_cipher(ssl);
        name = (cipher != NULL) ? SSL_CIPHER_get_name(cipher) : NULL;
    }
    kqvm_tls_write_string(cpu, d0, (name != NULL) ? name : "",
                          (name != NULL) ? strlen(name) : 0);
    kqvm_tls_io_unlock(lock);
    return 1;
}

/* tls_get_version(ssl_handle: int64) -> string. */
static int kqvm_native_tls_get_version(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t sess_v = kqvm_native_read_stack(cpu, 0, &d0);
    pal_mutex_t* lock = kqvm_tls_io_lock(sess_v.as.i64, NULL);   /* no close frees it meanwhile */
    SSL* ssl = (lock != NULL) ? kqvm_tls_ssl_of(sess_v.as.i64, NULL) : NULL;
    const char* version = NULL;
    /* Same guard as the cipher: SSL_get_version reports the method's own
     * idea of a version before anything is negotiated; the answer is
     * empty instead. */
    if (ssl != NULL && kqvm_tls_is_handshaken(sess_v.as.i64)) {
        version = SSL_get_version(ssl);
    }
    kqvm_tls_write_string(cpu, d0, (version != NULL) ? version : "",
                          (version != NULL) ? strlen(version) : 0);
    kqvm_tls_io_unlock(lock);
    return 1;
}

/* ---- Teardown ----------------------------------------------------------- */

static kqvm_val_t kqvm_tls_shutdown_attempt(kqvm_cpu_t* cpu, void* raw, uint32_t* again, int* out_faulted) {
    kqvm_tls_io_ctx_t* ctx = (kqvm_tls_io_ctx_t*)raw;
    *out_faulted = 0;
    (void)cpu;
    /* 0 means "our close_notify went out, the peer's has not come back yet";
     * a second call waits for it, which is what makes the descriptor safe to
     * keep using afterwards. Made again after a wait, the call goes on from where it is. */
    kqvm_tls_call_begin();
    int ret = SSL_shutdown(ctx->ssl);
    if (ret == 0 && !ctx->nonblocking) {
        ret = SSL_shutdown(ctx->ssl);
    }
    if (ret < 0 && !ctx->nonblocking) {
        int waits = kqvm_tls_waits_for(ctx->ssl, ret);
        if (waits != 0) {
            ERR_clear_error();
            pal_os_error_clear();
            *again = waits == KQVM_TLS_STATE_WANTS_WRITE ? KQVM_IO_WRITE : KQVM_IO_READ;
            return kqvm_val_i64(KQVM_TYPE_BOOL, 0);
        }
    }
    /* Over a non-blocking socket, close_notify goes out (or would have) and the peer's is not
     * waited for. */
    int ok = ret >= 0 || (ctx->nonblocking && kqvm_tls_waits_for(ctx->ssl, ret) != 0);
    if (!ok) {
        ERR_clear_error();
    }
    SSL_free(ctx->ssl);
    kqvm_tls_io_ctx_free(ctx);
    return kqvm_val_i64(KQVM_TYPE_BOOL, ok ? 1 : 0);
}

/* A shutdown whose peer never answered: the session is freed all the same, and the call
 * failed. */
static kqvm_val_t kqvm_tls_shutdown_abort(kqvm_cpu_t* cpu, void* raw, int reason, int* out_faulted) {
    (void)cpu;
    (void)reason;
    *out_faulted = 0;
    kqvm_tls_io_ctx_t* ctx = (kqvm_tls_io_ctx_t*)raw;
    ERR_clear_error();
    SSL_free(ctx->ssl);
    kqvm_tls_io_ctx_free(ctx);
    return kqvm_val_i64(KQVM_TYPE_BOOL, 0);
}

static const kqvm_io_ops_t kqvm_tls_shutdown_ops = {kqvm_tls_shutdown_attempt, kqvm_tls_shutdown_abort};

/* tls_shutdown(ssl_handle: int64) -> bool -- send close_notify and drop the
 * TLS layer, leaving the TCP socket open and usable under its original
 * net.socket handle.
 *
 * Ending TLS does not create a new plain socket: the one under the
 * session is the same before and after, so there is nothing to
 * re-register on this side: the descriptor never
 * changed and net.socket's slot still holds it. */
static int kqvm_native_tls_shutdown(kqvm_cpu_t* cpu) {
    if (kqvm_cpu_blocking_resume(cpu, KQVM_NATIVE_ID_TLS_SHUTDOWN)) {
        return 1;
    }
    kqvm_native_os_error_clear(cpu); /* the work's own cause comes with its result */
    size_t d0;
    kqvm_val_t sess_v = kqvm_native_read_stack(cpu, 0, &d0);

    int nonblocking = kqvm_tls_is_nonblocking(sess_v.as.i64);
    int64_t timeout_ms = kqvm_tls_socket_timeout(sess_v.as.i64);
    /* The slot is emptied BEFORE the work runs, so a second shutdown on the
     * same handle cannot reach an SSL the first one is about to free.
     * Under the session's lock: a call another actor is making into it ends first, and the
     * next finds it closed. The SSL is this call's alone after that.
     */
    pal_mutex_t* lock = kqvm_tls_io_lock_any(sess_v.as.i64);
    pal_mutex_lock(g_kqvm_tls_mutex);
    kqvm_tls_sess_slot_t* slot = kqvm_tls_session_locked(sess_v.as.i64);
    SSL* ssl = (slot != NULL) ? slot->ssl : NULL;
    pal_socket_t fd = (slot != NULL) ? slot->fd : PAL_SOCKET_INVALID;
    if (slot != NULL) {
        slot->ssl = NULL;
        slot->held_len = 0;
        slot->handshaken = 0;
    }
    pal_mutex_unlock(g_kqvm_tls_mutex);
    kqvm_tls_io_unlock(lock);

    kqvm_tls_io_ctx_t* ctx = (ssl != NULL) ? kqvm_tls_ctx_new() : NULL;
    if (ctx == NULL) {
        if (ssl != NULL) {
            SSL_free(ssl);
        }
        kqvm_native_write_stack(cpu, d0, kqvm_val_i64(KQVM_TYPE_BOOL, 0));
        return 1;
    }
    ctx->ssl = ssl;
    ctx->fd = fd;
    ctx->handle = sess_v.as.i64;
    ctx->nonblocking = nonblocking;
    ctx->timeout_ms = timeout_ms;
    return kqvm_tls_start(cpu, KQVM_NATIVE_ID_TLS_SHUTDOWN, d0, &kqvm_tls_shutdown_ops, ctx);
}

/* tls_close(ssl_handle: int64) -> bool -- close the TLS session AND the
 * underlying socket. Idempotent: true even for an unknown or already-closed
 * handle. Not a blocking call: it sends close_notify
 * without waiting for the peer's -- a close must not hang on a peer that
 * never answers. */
static int kqvm_native_tls_close(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t sess_v = kqvm_native_read_stack(cpu, 0, &d0);

    /* Emptied under the session's lock, as shutdown does: a call inside the SSL ends first. */
    pal_mutex_t* lock = kqvm_tls_io_lock_any(sess_v.as.i64);
    pal_mutex_lock(g_kqvm_tls_mutex);
    kqvm_tls_sess_slot_t* slot = kqvm_tls_session_locked(sess_v.as.i64);
    SSL* ssl = (slot != NULL) ? slot->ssl : NULL;
    pal_socket_t fd = PAL_SOCKET_INVALID;
    int64_t sock_handle = 0;
    if (slot != NULL) {
        fd = slot->fd;
        sock_handle = slot->sock_handle;
        slot->ssl = NULL;
        slot->held_len = 0;
        slot->fd = PAL_SOCKET_INVALID;
        slot->handshaken = 0;
    }
    pal_mutex_unlock(g_kqvm_tls_mutex);
    kqvm_tls_io_unlock(lock);

    if (ssl != NULL) {
        SSL_shutdown(ssl);
        SSL_free(ssl);
        ERR_clear_error();
    }
    if (fd != PAL_SOCKET_INVALID) {
        kqvm_io_closing(fd);
        pal_socket_close(fd);
    }
    if (sock_handle != 0) {
        /* net.socket must forget the slot WITHOUT closing it again -- the
         * descriptor is already gone and the number may be reused. */
        kqvm_net_socket_drop(sock_handle);
    }
    kqvm_native_write_stack(cpu, d0, kqvm_val_i64(KQVM_TYPE_BOOL, 1));
    return 1;
}

/* ---- A session given to a link (net.link, link.h) ---------------------
 * `adopt` takes a handshaken session out of this table: the SSL and its socket are the link's
 * from then on, the slot holds neither (its owners find it closed), and net.socket's slot is
 * emptied without closing the descriptor. The link reads and writes the SSL through the
 * functions below, the socket non-blocking: -2 when OpenSSL would wait. */
int kqvm_tls_session_take(int64_t handle, void** out_ssl, pal_socket_t* out_fd) {
    if (g_kqvm_tls_mutex == NULL) {
        return 0;
    }
    pal_mutex_t* lock = kqvm_tls_io_lock_any(handle);   /* as shutdown: a call inside ends first */
    pal_mutex_lock(g_kqvm_tls_mutex);
    kqvm_tls_sess_slot_t* slot = kqvm_tls_session_locked(handle);
    SSL* ssl = NULL;
    pal_socket_t fd = PAL_SOCKET_INVALID;
    int64_t sock_handle = 0;
    if (slot != NULL && slot->handshaken && slot->fd != PAL_SOCKET_INVALID) {
        ssl = slot->ssl;
        fd = slot->fd;
        sock_handle = slot->sock_handle;
        slot->ssl = NULL;
        slot->held_len = 0;
        slot->fd = PAL_SOCKET_INVALID;
        slot->handshaken = 0;
    }
    pal_mutex_unlock(g_kqvm_tls_mutex);
    kqvm_tls_io_unlock(lock);
    if (ssl == NULL) {
        return 0;
    }
    if (sock_handle != 0) {
        kqvm_net_socket_drop(sock_handle);
    }
    *out_ssl = ssl;
    *out_fd = fd;
    return 1;
}

static long kqvm_tls_link_io(SSL* ssl, int ret) {
    if (ret > 0) {
        return ret;
    }
    int err = SSL_get_error(ssl, ret);
    ERR_clear_error();
    if (err == SSL_ERROR_WANT_READ || err == SSL_ERROR_WANT_WRITE) {
        return -2;
    }
    return err == SSL_ERROR_ZERO_RETURN ? 0 : -1;
}

static long kqvm_tls_link_read(void* tls, void* buf, size_t cap) {
    int n = cap > 0x40000000u ? 0x40000000 : (int)cap;
    ERR_clear_error();
    return kqvm_tls_link_io((SSL*)tls, SSL_read((SSL*)tls, buf, n));
}

static long kqvm_tls_link_write(void* tls, const void* buf, size_t len) {
    int n = len > 0x40000000u ? 0x40000000 : (int)len;
    ERR_clear_error();
    return kqvm_tls_link_io((SSL*)tls, SSL_write((SSL*)tls, buf, n));
}

static int kqvm_tls_link_pending(void* tls) {
    return SSL_pending((SSL*)tls);
}

static int kqvm_tls_link_peer(void* tls, uint8_t out[32]) {
    X509* cert = SSL_get1_peer_certificate((SSL*)tls);
    if (cert == NULL) {
        return 0;
    }
    unsigned int len = 0;
    int ok = X509_digest(cert, EVP_sha256(), out, &len) == 1 && len == 32;
    X509_free(cert);
    ERR_clear_error();
    return ok;
}

#define KQVM_TLS_SPIFFE "spiffe://"
#define KQVM_TLS_SPIFFE_NODE "/node/"

/* The length of an ASN.1 string, by the call the OpenSSL in use does not deprecate. */
static size_t kqvm_tls_asn1_len(const ASN1_STRING* s) {
#if OPENSSL_VERSION_PREREQ(4, 1)
    return (size_t)ASN1_STRING_get_length(s);
#else
    return (size_t)ASN1_STRING_length(s);   /* deprecated in 4.1 */
#endif
}

/* The trust domain of `cert`'s node identity: its first SAN URI `spiffe://<domain>/node/<id>`,
 * the domain written into `out` (NUL-ended). 0 when it has none, or a longer one. */
static int kqvm_tls_spiffe_domain(X509* cert, char* out, size_t cap) {
    GENERAL_NAMES* names = X509_get_ext_d2i(cert, NID_subject_alt_name, NULL, NULL);
    int found = 0;
    for (int i = 0; names != NULL && !found && i < sk_GENERAL_NAME_num(names); i++) {
        const GENERAL_NAME* g = sk_GENERAL_NAME_value(names, i);
        if (g->type != GEN_URI) {
            continue;
        }
        const char* uri = (const char*)ASN1_STRING_get0_data(g->d.uniformResourceIdentifier);
        size_t len = kqvm_tls_asn1_len(g->d.uniformResourceIdentifier);
        size_t pre = sizeof KQVM_TLS_SPIFFE - 1;
        if (len <= pre || memcmp(uri, KQVM_TLS_SPIFFE, pre) != 0) {
            continue;
        }
        const char* domain = uri + pre;
        const char* end = memchr(domain, '/', len - pre);
        size_t dlen = end != NULL ? (size_t)(end - domain) : 0;
        size_t rest = len - pre - dlen;
        size_t tag = sizeof KQVM_TLS_SPIFFE_NODE - 1;
        if (dlen == 0 || dlen >= cap || rest <= tag || memcmp(end, KQVM_TLS_SPIFFE_NODE, tag) != 0) {
            continue;
        }
        memcpy(out, domain, dlen);
        out[dlen] = '\0';
        found = 1;
    }
    GENERAL_NAMES_free(names);
    return found;
}

/* Whether `cert` holds the SAN URI `spiffe://<domain>/node/<node>`, byte for byte. */
static int kqvm_tls_names_node(X509* cert, const char* domain, const char* node) {
    char want[KQVM_LINK_NODE_MAX + 300];
    int n = snprintf(want, sizeof want, KQVM_TLS_SPIFFE "%s" KQVM_TLS_SPIFFE_NODE "%s", domain, node);
    if (n <= 0 || (size_t)n >= sizeof want) {
        return 0;
    }
    GENERAL_NAMES* names = X509_get_ext_d2i(cert, NID_subject_alt_name, NULL, NULL);
    int found = 0;
    for (int i = 0; names != NULL && !found && i < sk_GENERAL_NAME_num(names); i++) {
        const GENERAL_NAME* g = sk_GENERAL_NAME_value(names, i);
        if (g->type == GEN_URI && kqvm_tls_asn1_len(g->d.uniformResourceIdentifier) == (size_t)n &&
            memcmp(ASN1_STRING_get0_data(g->d.uniformResourceIdentifier), want, (size_t)n) == 0) {
            found = 1;
        }
    }
    GENERAL_NAMES_free(names);
    return found;
}

static kqvm_link_node_check_t kqvm_tls_link_peer_node(void* tls, const char* node) {
    char domain[256];
    X509* own = SSL_get_certificate((SSL*)tls);   /* not a new reference */
    if (own == NULL || !kqvm_tls_spiffe_domain(own, domain, sizeof domain)) {
        ERR_clear_error();
        return KQVM_LINK_NODE_NO_DOMAIN;
    }
    X509* cert = SSL_get1_peer_certificate((SSL*)tls);
    int named = cert != NULL && kqvm_tls_names_node(cert, domain, node);
    X509_free(cert);
    ERR_clear_error();
    return named ? KQVM_LINK_NODE_NAMED : KQVM_LINK_NODE_NOT_NAMED;
}

static void kqvm_tls_link_free(void* tls) {
    SSL_free((SSL*)tls);   /* its descriptor is bound BIO_NOCLOSE: the link closes it */
    ERR_clear_error();
}

static const kqvm_link_tls_ops_t kqvm_tls_link_ops = {
    kqvm_tls_link_read, kqvm_tls_link_write, kqvm_tls_link_pending, kqvm_tls_link_peer,
    kqvm_tls_link_peer_node, kqvm_tls_link_free
};

static void kqvm_tls_set_link_ops(void) {
    kqvm_link_set_tls_ops(&kqvm_tls_link_ops);
}

int kqvm_native_dispatch_tls(kqvm_cpu_t* cpu, uint32_t native_id) {
    switch (native_id) {
        case KQVM_NATIVE_ID_TLS_CONTEXT_CREATE:   return kqvm_native_tls_context_create(cpu);
        case KQVM_NATIVE_ID_TLS_CONTEXT_SET_VERIFY: return kqvm_native_tls_context_set_verify(cpu);
        case KQVM_NATIVE_ID_TLS_CONTEXT_LOAD_CA:  return kqvm_native_tls_context_load_ca(cpu);
        case KQVM_NATIVE_ID_TLS_CONTEXT_LOAD_CERT: return kqvm_native_tls_context_load_cert(cpu);
        case KQVM_NATIVE_ID_TLS_CONTEXT_SET_ALPN: return kqvm_native_tls_context_set_alpn(cpu);
        case KQVM_NATIVE_ID_TLS_CONTEXT_SET_CIPHERS: return kqvm_native_tls_context_set_ciphers(cpu);
        case KQVM_NATIVE_ID_TLS_WRAP_SOCKET:      return kqvm_native_tls_wrap_socket(cpu);
        case KQVM_NATIVE_ID_TLS_HANDSHAKE:        return kqvm_native_tls_handshake(cpu);
        case KQVM_NATIVE_ID_TLS_SEND:             return kqvm_native_tls_send(cpu);
        case KQVM_NATIVE_ID_TLS_RECV:             return kqvm_native_tls_recv(cpu);
        case KQVM_NATIVE_ID_TLS_GET_PEER_CERT:    return kqvm_native_tls_get_peer_cert(cpu);
        case KQVM_NATIVE_ID_TLS_GET_ALPN:         return kqvm_native_tls_get_alpn(cpu);
        case KQVM_NATIVE_ID_TLS_GET_CIPHER:       return kqvm_native_tls_get_cipher(cpu);
        case KQVM_NATIVE_ID_TLS_GET_VERSION:      return kqvm_native_tls_get_version(cpu);
        case KQVM_NATIVE_ID_TLS_SHUTDOWN:         return kqvm_native_tls_shutdown(cpu);
        case KQVM_NATIVE_ID_TLS_CLOSE:            return kqvm_native_tls_close(cpu);
        case KQVM_NATIVE_ID_TLS_RECV_FAILED:      return kqvm_native_tls_recv_failed(cpu);
        case KQVM_NATIVE_ID_TLS_CONTEXT_SET_MIN_VERSION:
            return kqvm_native_tls_context_set_min_version(cpu);
        case KQVM_NATIVE_ID_TLS_CONTEXT_CREATE_WITHOUT_ROOTS:
            return kqvm_native_tls_context_create_without_roots(cpu);
        case KQVM_NATIVE_ID_TLS_CONTEXT_ADD_ANCHORS_PEM:
            return kqvm_native_tls_context_add_anchors_pem(cpu);
        case KQVM_NATIVE_ID_TLS_CONTEXT_USE_PEM:
            return kqvm_native_tls_context_use_pem(cpu);
        case KQVM_NATIVE_ID_TLS_GET_PEER_CERT_DER:
            return kqvm_native_tls_get_peer_cert_der(cpu);
        case KQVM_NATIVE_ID_TLS_IO_STATE:
            return kqvm_native_tls_io_state(cpu);
        case KQVM_NATIVE_ID_TLS_RECV_TEXT:
            return kqvm_native_tls_recv_text(cpu);
        case KQVM_NATIVE_ID_TLS_CONTEXT_ADD_CRL:
            return kqvm_native_tls_context_add_crl(cpu);
        case KQVM_NATIVE_ID_TLS_CONTEXT_SET_CRL_CHECK:
            return kqvm_native_tls_context_set_crl_check(cpu);
        case KQVM_NATIVE_ID_TLS_VERIFY_ERROR:
            return kqvm_native_tls_verify_error(cpu);
        default: break;
    }
    cpu->fault_opcode = KQVM_OP_CALLN;
    cpu->status = KQVM_STATUS_FAULTED;
    return 0;
}

#endif /* KQVM_ENABLE_NET && KQVM_ENABLE_NET_TLS && KQVM_ENABLE_CRYPTO */
