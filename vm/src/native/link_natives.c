/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* `net.link` (21 ids, 0x1D01-0x1D15): a link to another node given its two connections
 * (link.h); an actor of this node bound to its identity, and a reference to an actor by its
 * identity (remote.h). `adopt` takes the connections out of `net.socket`'s or `net.tls`'s table
 * -- they are the link's from then on, refused or not -- and makes the handshake on a background
 * thread (kqvm_cpu_blocking_start): it waits for the peer. A refusal is kept as a link that is not
 * open, so that its handle says why. Only in a node: `kqvm --host` with its identity (`--node`), or a
 * participant, a program that gave itself one (`participate`) -- `--host` stops an actor alone when
 * it fails, which a participant does not ask of the program.
 *
 * Failure handling is soft, as every native's: the Koloq side raises LinkException. */
#include "kqvm/native.h"

#if KQVM_ENABLE_NET

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "kqvm/actor.h"
#include "kqvm/cpu.h"
#include "kqvm/link.h"
#include "kqvm/opcode.h"
#include "kqvm/pal.h"
#include "kqvm/remote.h"
#include "kqvm/rtti.h"

#define KQVM_NATIVE_ID_LINK_ADOPT   0x1D01u
#define KQVM_NATIVE_ID_LINK_IS_OPEN 0x1D02u
#define KQVM_NATIVE_ID_LINK_PEER    0x1D03u
#define KQVM_NATIVE_ID_LINK_REASON  0x1D04u
#define KQVM_NATIVE_ID_LINK_STATUS  0x1D05u
#define KQVM_NATIVE_ID_LINK_CLOSE   0x1D06u
#define KQVM_NATIVE_ID_LINK_WATCH   0x1D07u
#define KQVM_NATIVE_ID_LINK_IS_NODE 0x1D08u
#define KQVM_NATIVE_ID_LINK_BIND    0x1D09u
#define KQVM_NATIVE_ID_LINK_UNBIND  0x1D0Au
#define KQVM_NATIVE_ID_LINK_REMOTE  0x1D0Bu
#define KQVM_NATIVE_ID_LINK_MOVED   0x1D0Cu
#define KQVM_NATIVE_ID_LINK_DECLARE_LOST 0x1D0Du
#define KQVM_NATIVE_ID_LINK_PARTICIPATE 0x1D0Eu
#define KQVM_NATIVE_ID_LINK_IDENTITY 0x1D0Fu
#define KQVM_NATIVE_ID_LINK_REMOTE_RAISING 0x1D10u
#define KQVM_NATIVE_ID_LINK_HOLD 0x1D11u
#define KQVM_NATIVE_ID_LINK_HELD_TEXT 0x1D12u
#define KQVM_NATIVE_ID_LINK_HELD_EPOCH 0x1D13u
#define KQVM_NATIVE_ID_LINK_DELIVER 0x1D14u
#define KQVM_NATIVE_ID_LINK_FAIL 0x1D15u
#define KQVM_NATIVE_ID_LINK_DELIVER_LOCAL 0x1D16u
#define KQVM_NATIVE_ID_LINK_SET_HELD_LIMIT 0x1D17u
#define KQVM_NATIVE_ID_LINK_HELD_LIMIT 0x1D18u

static void kqvm_link_read_text(kqvm_cpu_t* cpu, uint64_t str_addr, char* out, size_t cap) {
    uint32_t len = 0;
    const uint8_t* bytes = kqvm_string_bytes(cpu->mem, str_addr, &len);
    if (bytes == NULL) len = 0;
    if ((size_t)len >= cap) len = (uint32_t)(cap - 1);
    if (len > 0) memcpy(out, bytes, len);
    out[len] = '\0';
}

static void kqvm_link_write_text(kqvm_cpu_t* cpu, size_t delta, const char* text) {
    uint64_t addr = kqvm_cpu_alloc_string_result(cpu, text, strlen(text));
    kqvm_native_write_stack(cpu, delta, kqvm_val_address(KQVM_TYPE_STRING, addr));
}

/* Whether this process is a node: an identity, and `kqvm --host` or a participant. */
static int kqvm_link_in_node(kqvm_cpu_t* cpu) {
    if (kqvm_link_is_participant()) return 1;
    return cpu->actor_registry != NULL && cpu->actor_registry->fatal_stops_actor && kqvm_link_node()[0] != '\0';
}

/* The connection a handle of `net.socket` (`tls` 0) or of `net.tls` (1) names, taken out of its
 * table. 0 when it names none live (or, under TLS, one not handshaken). */
static int kqvm_link_take(int64_t handle, int tls, kqvm_link_conn_t* out) {
    out->fd = PAL_SOCKET_INVALID;
    out->tls = NULL;
#if KQVM_ENABLE_NET_TLS && KQVM_ENABLE_CRYPTO
    if (tls) {
        return kqvm_tls_session_take(handle, &out->tls, &out->fd);   /* the link sets its mode */
    }
#else
    if (tls) {
        return 0;
    }
#endif
    pal_socket_t fd = kqvm_net_socket_fd(handle);
    if (fd == PAL_SOCKET_INVALID) {
        return 0;
    }
    kqvm_net_socket_drop(handle);   /* emptied, not closed: the link holds it */
    /* A plain lane reads and writes blocking; the table may have left the socket non-blocking
     * in the system, for the reactor. */
    (void)pal_socket_set_blocking(fd, 1);
    out->fd = fd;
    return 1;
}

typedef struct {
    char peer[KQVM_LINK_NODE_MAX + 2];
    kqvm_link_conn_t control, data;
} kqvm_link_adopt_t;

static kqvm_val_t kqvm_link_adopt_work(kqvm_cpu_t* cpu, void* raw, int* out_faulted) {
    (void)cpu;
    *out_faulted = 0;
    kqvm_link_adopt_t* a = (kqvm_link_adopt_t*)raw;
    char reason[KQVM_LINK_REASON_MAX];
    int status = KQVM_LINK_REFUSED;
    uint64_t h = kqvm_link_open(a->peer, a->control, a->data, reason, sizeof reason, &status);
    if (h == 0) h = kqvm_link_refused(a->peer, status, reason);
    free(a);
    return kqvm_val_i64(KQVM_TYPE_INT64, (int64_t)h);
}

/* link_adopt(peer : string, control : int64, data : int64, tls : bool) -> int64: the link's
 * handle, open or refused (link_status says which); 0 when nothing could be kept. */
static int kqvm_native_link_adopt(kqvm_cpu_t* cpu) {
    if (kqvm_cpu_blocking_resume(cpu, KQVM_NATIVE_ID_LINK_ADOPT)) {
        return 1;
    }
    size_t d0, d1, d2, d3;
    kqvm_val_t peer_v = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_val_t control_v = kqvm_native_read_stack(cpu, d0, &d1);
    kqvm_val_t data_v = kqvm_native_read_stack(cpu, d0 + d1, &d2);
    kqvm_val_t tls_v = kqvm_native_read_stack(cpu, d0 + d1 + d2, &d3);
    size_t delta = d0 + d1 + d2 + d3;
    kqvm_link_adopt_t* a = (kqvm_link_adopt_t*)calloc(1, sizeof *a);
    if (a == NULL) {
        kqvm_native_write_stack(cpu, delta, kqvm_val_i64(KQVM_TYPE_INT64, 0));
        return 1;
    }
    kqvm_link_read_text(cpu, peer_v.as.u64, a->peer, sizeof a->peer);
    int tls = tls_v.as.u64 != 0;
    /* the connections are the link's whatever follows: taken first */
    int have_control = kqvm_link_take(control_v.as.i64, tls, &a->control);
    int have_data = control_v.as.i64 != data_v.as.i64 && kqvm_link_take(data_v.as.i64, tls, &a->data);
    const char* refusal = NULL;
    int status = KQVM_LINK_REFUSED;
    if (!kqvm_link_in_node(cpu)) {
        refusal = "a link is made only in a node: kqvm --host --node NAME, or a participant (net.link.participate)";
        status = KQVM_LINK_UNAVAILABLE;
    } else if (!have_control || !have_data) {
        refusal = tls ? "a connection is closed, given away, or its TLS handshake not done"
                      : "a connection is closed or given away";
    }
    if (refusal != NULL) {
        kqvm_link_conn_drop(&a->control);
        kqvm_link_conn_drop(&a->data);
        uint64_t h = kqvm_link_refused(a->peer, status, refusal);
        free(a);
        kqvm_native_write_stack(cpu, delta, kqvm_val_i64(KQVM_TYPE_INT64, (int64_t)h));
        return 1;
    }
    kqvm_remote_start(cpu);   /* the calls between nodes read from here on, before any frame comes */
    return kqvm_cpu_blocking_start(cpu, KQVM_NATIVE_ID_LINK_ADOPT, 1, delta, kqvm_link_adopt_work, a);
}

static int kqvm_native_link_is_open(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t h = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_native_write_stack(cpu, d0, kqvm_val_bool(kqvm_link_is_open(h.as.u64)));
    return 1;
}

static int kqvm_native_link_peer(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t h = kqvm_native_read_stack(cpu, 0, &d0);
    char peer[KQVM_LINK_NODE_MAX + 1];
    if (!kqvm_link_peer(h.as.u64, peer, sizeof peer)) peer[0] = '\0';
    kqvm_link_write_text(cpu, d0, peer);
    return 1;
}

static int kqvm_native_link_reason(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t h = kqvm_native_read_stack(cpu, 0, &d0);
    char reason[KQVM_LINK_REASON_MAX];
    if (!kqvm_link_reason(h.as.u64, reason, sizeof reason)) reason[0] = '\0';
    kqvm_link_write_text(cpu, d0, reason);
    return 1;
}

static int kqvm_native_link_status(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t h = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_native_write_stack(cpu, d0, kqvm_val_i64(KQVM_TYPE_INT32, kqvm_link_status(h.as.u64)));
    return 1;
}

static int kqvm_native_link_close(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t h = kqvm_native_read_stack(cpu, 0, &d0);
    int was_open = kqvm_link_is_open(h.as.u64);
    kqvm_link_close(h.as.u64);
    kqvm_native_write_stack(cpu, d0, kqvm_val_bool(was_open));
    return 1;
}

/* link_watch(h : int64) -> bool: the calling actor told when the link is lost. */
static int kqvm_native_link_watch(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t h = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_native_write_stack(cpu, d0, kqvm_val_bool(kqvm_link_watch_by_actor(cpu, h.as.u64)));
    return 1;
}

static int kqvm_native_link_is_node(kqvm_cpu_t* cpu) {
    kqvm_native_write_stack(cpu, 0, kqvm_val_bool(kqvm_link_in_node(cpu)));
    return 1;
}

/* The identity a string holds into `out` (KQVM_REMOTE_URL_MAX bytes): 1; 0 when it is empty or
 * longer than an identity may be. */
static int kqvm_link_read_url(kqvm_cpu_t* cpu, uint64_t str_addr, char* out) {
    uint32_t len = 0;
    const uint8_t* bytes = kqvm_string_bytes(cpu->mem, str_addr, &len);
    if (bytes == NULL || len == 0 || (size_t)len >= KQVM_REMOTE_URL_MAX || memchr(bytes, 0, len) != NULL) return 0;
    memcpy(out, bytes, len);
    out[len] = '\0';
    return 1;
}

/* link_bind(actor : root.Actor, url : string, epoch : uint64, since : uint64) -> int32: 0 bound; 1
 * not a node; 2 the actor nil or not of this node; 3 the identity empty or too long; 4 another actor
 * is bound to it; 5 out of memory; 6 its incarnation begins after its epoch (`since` > `epoch`). */
static int kqvm_native_link_bind(kqvm_cpu_t* cpu) {
    size_t d0, d1, d2, d3;
    kqvm_val_t actor_v = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_val_t url_v = kqvm_native_read_stack(cpu, d0, &d1);
    kqvm_val_t epoch_v = kqvm_native_read_stack(cpu, d0 + d1, &d2);
    kqvm_val_t since_v = kqvm_native_read_stack(cpu, d0 + d1 + d2, &d3);
    size_t delta = d0 + d1 + d2 + d3;
    char url[KQVM_REMOTE_URL_MAX];
    int64_t result = 0;
    uint64_t id = actor_v.as.u64;
    if (!kqvm_link_in_node(cpu)) {
        result = 1;
    } else if (id == KQVM_ACTOR_NIL || (id & KQVM_ACTOR_REMOTE_BIT) != 0 || kqvm_actor_lookup(cpu->actor_registry, id) == NULL) {
        result = 2;
    } else if (!kqvm_link_read_url(cpu, url_v.as.u64, url)) {
        result = 3;
    } else if (since_v.as.u64 > epoch_v.as.u64) {
        result = 6;
    } else {
        kqvm_remote_start(cpu);
        int bound = kqvm_remote_bind(cpu->actor_registry, id, url, epoch_v.as.u64, since_v.as.u64);
        result = bound == KQVM_REMOTE_BIND_OK ? 0 : bound == KQVM_REMOTE_BIND_TAKEN ? 4 : 5;
    }
    kqvm_native_write_stack(cpu, delta, kqvm_val_i64(KQVM_TYPE_INT32, result));
    return 1;
}

/* link_unbind(url : string) -> bool: whether an actor was bound to it. */
static int kqvm_native_link_unbind(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t url_v = kqvm_native_read_stack(cpu, 0, &d0);
    char url[KQVM_REMOTE_URL_MAX];
    int was = kqvm_link_read_url(cpu, url_v.as.u64, url) && kqvm_remote_unbind(url);
    kqvm_native_write_stack(cpu, d0, kqvm_val_bool(was));
    return 1;
}

/* link_moved(url : string, node : string) -> int32: 0 noted; 1 not a node; 3 the identity empty or
 * too long; 5 out of memory; 7 the node empty or too long; 8 the node is this one. */
static int kqvm_native_link_moved(kqvm_cpu_t* cpu) {
    size_t d0, d1;
    kqvm_val_t url_v = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_val_t node_v = kqvm_native_read_stack(cpu, d0, &d1);
    char url[KQVM_REMOTE_URL_MAX];
    char node[KQVM_LINK_NODE_MAX + 1];
    uint32_t node_len = 0;
    const uint8_t* node_bytes = kqvm_string_bytes(cpu->mem, node_v.as.u64, &node_len);
    int64_t result = 0;
    if (!kqvm_link_in_node(cpu)) {
        result = 1;
    } else if (!kqvm_link_read_url(cpu, url_v.as.u64, url)) {
        result = 3;
    } else if (node_bytes == NULL || node_len == 0 || node_len > KQVM_LINK_NODE_MAX ||
               memchr(node_bytes, 0, node_len) != NULL) {
        result = 7;
    } else {
        memcpy(node, node_bytes, node_len);
        node[node_len] = '\0';
        if (strcmp(node, kqvm_link_node()) == 0) {
            result = 8;
        } else {
            kqvm_remote_start(cpu);
            result = kqvm_remote_moved(url, node) ? 0 : 5;
        }
    }
    kqvm_native_write_stack(cpu, d0 + d1, kqvm_val_i64(KQVM_TYPE_INT32, result));
    return 1;
}

/* link_declare_lost(node : string, cause : string) -> int32: 0 declared; 1 not a node; 5 out of
 * memory; 7 the node empty or too long; 8 the node is this one. */
static int kqvm_native_link_declare_lost(kqvm_cpu_t* cpu) {
    size_t d0, d1;
    kqvm_val_t node_v = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_val_t cause_v = kqvm_native_read_stack(cpu, d0, &d1);
    char node[KQVM_LINK_NODE_MAX + 1];
    uint32_t node_len = 0, cause_len = 0;
    const uint8_t* node_bytes = kqvm_string_bytes(cpu->mem, node_v.as.u64, &node_len);
    const uint8_t* cause_bytes = kqvm_string_bytes(cpu->mem, cause_v.as.u64, &cause_len);
    int64_t result = 0;
    if (!kqvm_link_in_node(cpu)) {
        result = 1;
    } else if (node_bytes == NULL || node_len == 0 || node_len > KQVM_LINK_NODE_MAX ||
               memchr(node_bytes, 0, node_len) != NULL) {
        result = 7;
    } else {
        memcpy(node, node_bytes, node_len);
        node[node_len] = '\0';
        char* cause = (char*)malloc((size_t)cause_len + 1u);
        if (strcmp(node, kqvm_link_node()) == 0) {
            result = 8;
        } else if (cause == NULL) {
            result = 5;
        } else {
            if (cause_len > 0 && cause_bytes != NULL) memcpy(cause, cause_bytes, cause_len);
            cause[cause_len] = '\0';
            kqvm_remote_start(cpu);
            result = kqvm_remote_declare_lost(node, cause) ? 0 : 5;
        }
        free(cause);
    }
    kqvm_native_write_stack(cpu, d0 + d1, kqvm_val_i64(KQVM_TYPE_INT32, result));
    return 1;
}

/* link_remote<I>(h : int64, url : string, epoch : uint64, probe : array<I>) -> I: a reference,
 * typed by the contract I (an actor class or an actor interface), to the actor `url` at `epoch`
 * -- the actor bound to it here, or its proxy, which goes by the link `h` when it had no link.
 * Throws LinkException outside a node, when I is no actor type, the identity is empty or too long,
 * or the link is closed. */
static int kqvm_link_remote_by(kqvm_cpu_t* cpu, int raising);

static int kqvm_native_link_remote(kqvm_cpu_t* cpu) {
    return kqvm_link_remote_by(cpu, 0);
}

/* link_remote_raising<I, E>(h : int64, url : string, epoch : uint64, probe : array<I>, raises : array<E>)
 * -> I: as link_remote, and a call through the reference whose actor cannot be reached raises E,
 * a class that derives from ActorUnreachableException -- the first class given for the proxy stays,
 * a later one is ignored; for the actor bound here, which is always reached, E is not kept. Throws
 * LinkException as link_remote, and when E does not derive from ActorUnreachableException. */
static int kqvm_native_link_remote_raising(kqvm_cpu_t* cpu) {
    return kqvm_link_remote_by(cpu, 1);
}

/* link_remote, and link_remote_raising when `raising`: its fifth argument, the probe of E. */
static int kqvm_link_remote_by(kqvm_cpu_t* cpu, int raising) {
    size_t d0, d1, d2, d3, d4 = 0;
    kqvm_val_t h = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_val_t url_v = kqvm_native_read_stack(cpu, d0, &d1);
    kqvm_val_t epoch_v = kqvm_native_read_stack(cpu, d0 + d1, &d2);
    kqvm_val_t probe_v = kqvm_native_read_stack(cpu, d0 + d1 + d2, &d3);
    kqvm_val_t raises_v = raising ? kqvm_native_read_stack(cpu, d0 + d1 + d2 + d3, &d4) : kqvm_val_none();
    size_t delta = d0 + d1 + d2 + d3 + d4;
    const char* raises = NULL;
    if (raising) {
        const kqvm_type_desc_t* rp = kqvm_rtti_get(cpu->rtti, raises_v.tag);
        kqvm_type_id_t rt = rp != NULL ? rp->element_type_id : 0;
        const kqvm_type_desc_t* rd = rt != 0 ? kqvm_rtti_get(cpu->rtti, rt) : NULL;
        kqvm_type_id_t base = kqvm_rtti_find_type_by_name(cpu->rtti, "root_ActorUnreachableException");
        if (rd != NULL && base != 0 && kqvm_rtti_is_from(cpu->rtti, rt, base)) {
            raises = kqvm_rtti_string(cpu->rtti, rd->name_idx);
        }
        if (raises == NULL) {
            static const char not_from[] = "the class raised for an unreachable actor derives from ActorUnreachableException";
            return kqvm_cpu_throw_exception_with_message(cpu, KQVM_OP_CALLN, "net_link_LinkException", not_from,
                                                       strlen(not_from));
        }
    }
    const kqvm_type_desc_t* probe = kqvm_rtti_get(cpu->rtti, probe_v.tag);
    kqvm_type_id_t contract = probe != NULL ? probe->element_type_id : 0;
    const kqvm_type_desc_t* cd = contract != 0 ? kqvm_rtti_get(cpu->rtti, contract) : NULL;
    const char* name = cd != NULL ? kqvm_rtti_string(cpu->rtti, cd->name_idx) : NULL;
    char url[KQVM_REMOTE_URL_MAX];
    const char* refusal = NULL;
    uint64_t id = KQVM_ACTOR_NIL;
    if (!kqvm_link_in_node(cpu)) {
        refusal = "a reference by identity is made only in a node: kqvm --host --node NAME, or a participant (net.link.participate)";
    } else if (cd == NULL || cd->kind != KQVM_TDK_CLASS || !cd->is_actor || name == NULL) {
        refusal = "the reference is typed by an actor class or an actor interface";
    } else if (!kqvm_link_read_url(cpu, url_v.as.u64, url)) {
        refusal = "the identity is empty, or longer than 511 bytes";
    } else if (!kqvm_link_is_open(h.as.u64)) {
        refusal = "the link is closed";
    } else {
        kqvm_remote_start(cpu);
        id = kqvm_remote_reference(cpu->actor_registry, h.as.u64, url, epoch_v.as.u64, name);
        if (id == KQVM_ACTOR_NIL) {
            refusal = "out of memory";
        } else if (raises != NULL && (id & KQVM_ACTOR_REMOTE_BIT) != 0 &&
                   !kqvm_actor_proxy_set_unreachable_class(cpu->actor_registry, id, raises)) {
            refusal = "out of memory";
        }
    }
    if (refusal != NULL) {
        return kqvm_cpu_throw_exception_with_message(cpu, KQVM_OP_CALLN, "net_link_LinkException", refusal,
                                                   strlen(refusal));
    }
    kqvm_native_write_stack(cpu, delta, kqvm_val_address(contract, id));
    return 1;
}

/* link_participate(name : string) -> int32: KQVM_LINK_PARTICIPATE_* -- 0 the program holds links
 * under `name` from now on; 1 it is a participant already; 2 `kqvm --node` gave it another
 * identity; 3 the name is empty, holds a NUL or a U+001F (which parts a caller), or is longer than an
 * identity may be. */
static int kqvm_native_link_participate(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t name_v = kqvm_native_read_stack(cpu, 0, &d0);
    uint32_t len = 0;
    const uint8_t* bytes = kqvm_string_bytes(cpu->mem, name_v.as.u64, &len);
    char name[KQVM_LINK_NODE_MAX + 1];
    int64_t result = KQVM_LINK_PARTICIPATE_INVALID;
    if (bytes != NULL && len > 0 && len <= KQVM_LINK_NODE_MAX && memchr(bytes, 0, len) == NULL &&
        memchr(bytes, 0x1F, len) == NULL) {
        memcpy(name, bytes, len);
        name[len] = '\0';
        result = kqvm_link_participate(name);
    }
    kqvm_native_write_stack(cpu, d0, kqvm_val_i64(KQVM_TYPE_INT32, result));
    return 1;
}

/* A string argument copied into `out` (`cap` bytes); 0 when it is longer than `cap` - 1 or holds a NUL. */
static int kqvm_link_read_part(kqvm_cpu_t* cpu, uint64_t str_addr, char* out, size_t cap) {
    uint32_t len = 0;
    const uint8_t* bytes = kqvm_string_bytes(cpu->mem, str_addr, &len);
    if (bytes == NULL) len = 0;
    if ((size_t)len >= cap || (len > 0 && memchr(bytes, 0, len) != NULL)) return 0;
    if (len > 0) memcpy(out, bytes, len);
    out[len] = '\0';
    return 1;
}

/* link_identity(package : string, namespace : string) -> int32: what this program writes as the
 * package and the namespace of its messages' caller (kqvm_link_set_identity) -- 0 given; 1 given
 * already; 3 a part longer than 255 bytes, or holding a NUL or a U+001F. */
static int kqvm_native_link_identity(kqvm_cpu_t* cpu) {
    size_t d0, d1;
    kqvm_val_t package_v = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_val_t namespace_v = kqvm_native_read_stack(cpu, d0, &d1);
    char package[KQVM_LINK_NAME_MAX + 1], namespace_[KQVM_LINK_NAME_MAX + 1];
    int64_t result = KQVM_LINK_PARTICIPATE_INVALID;
    if (kqvm_link_read_part(cpu, package_v.as.u64, package, sizeof package) &&
        kqvm_link_read_part(cpu, namespace_v.as.u64, namespace_, sizeof namespace_)) {
        result = kqvm_link_set_identity(package, namespace_);
    }
    kqvm_native_write_stack(cpu, d0 + d1, kqvm_val_i64(KQVM_TYPE_INT32, result));
    return 1;
}

/* link_hold(reference : root.Actor) -> int32: the reference marked as held for the actor that calls
 * (a `Holder`, told by its `__on_held`); 0 marked, or an actor of this node, which has nothing to
 * mark; 1 not a node; 2 the reference is nil or forgotten, or out of memory. */
static int kqvm_native_link_hold(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t ref_v = kqvm_native_read_stack(cpu, 0, &d0);
    int64_t result = 0;
    if (!kqvm_link_in_node(cpu)) {
        result = 1;
    } else if (!kqvm_remote_hold(cpu, ref_v.as.u64)) {
        result = 2;
    }
    kqvm_native_write_stack(cpu, d0, kqvm_val_i64(KQVM_TYPE_INT32, result));
    return 1;
}

/* link_held_text(notice : int64, what : int32) -> string: what the notice of an identity held
 * says -- its URL (`what` 0) or the node its reference went to (1); "" for a notice unknown. */
static int kqvm_native_link_held_text(kqvm_cpu_t* cpu) {
    size_t d0, d1;
    kqvm_val_t id_v = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_val_t what_v = kqvm_native_read_stack(cpu, d0, &d1);
    char text[KQVM_REMOTE_URL_MAX];
    (void)kqvm_remote_notice_text(id_v.as.u64, what_v.as.i64 != 0, text, sizeof text);
    kqvm_link_write_text(cpu, d0 + d1, text);
    return 1;
}

/* link_held_epoch(notice : int64) -> uint64: the epoch of the identity the notice names, and the
 * notice given back: read after its texts. 0 for a notice unknown. */
static int kqvm_native_link_held_epoch(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t id_v = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_native_write_stack(cpu, d0, kqvm_val_u64(KQVM_TYPE_UINT64, kqvm_remote_notice_take(id_v.as.u64)));
    return 1;
}

/* link_deliver(url : string, h : int64, epoch : uint64) -> int64: the calls held for `url` sent by
 * the link `h` for the actor at `epoch`, and its references held going there from then on; how
 * many are still held (0: all left). -1 not a node; -2 the link is not open; -3 the identity
 * empty or too long. */
static int kqvm_native_link_deliver(kqvm_cpu_t* cpu) {
    size_t d0, d1, d2;
    kqvm_val_t url_v = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_val_t h = kqvm_native_read_stack(cpu, d0, &d1);
    kqvm_val_t epoch_v = kqvm_native_read_stack(cpu, d0 + d1, &d2);
    char url[KQVM_REMOTE_URL_MAX];
    int64_t result = 0;
    if (!kqvm_link_in_node(cpu)) {
        result = -1;
    } else if (!kqvm_link_read_url(cpu, url_v.as.u64, url)) {
        result = -3;
    } else {
        kqvm_remote_start(cpu);
        result = kqvm_remote_deliver(url, h.as.u64, epoch_v.as.u64);
        if (result < 0) result = -2;
    }
    kqvm_native_write_stack(cpu, d0 + d1 + d2, kqvm_val_i64(KQVM_TYPE_INT64, result));
    return 1;
}

/* link_fail(url : string, reason : int32) -> int64: the calls held for `url` failed -- as
 * unreachable (`reason` 1), as a stale reference (2), because the factory of the actor failed (3)
 * or because no node accepts it (4) --, and its references held no more; how many. -1 not a node;
 * -3 the identity empty or too long; -4 another reason. */
static int kqvm_native_link_fail(kqvm_cpu_t* cpu) {
    size_t d0, d1;
    kqvm_val_t url_v = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_val_t reason_v = kqvm_native_read_stack(cpu, d0, &d1);
    char url[KQVM_REMOTE_URL_MAX];
    int64_t result = 0;
    if (!kqvm_link_in_node(cpu)) {
        result = -1;
    } else if (!kqvm_link_read_url(cpu, url_v.as.u64, url)) {
        result = -3;
    } else if (reason_v.as.i64 < KQVM_REMOTE_FAIL_UNREACHABLE || reason_v.as.i64 > KQVM_REMOTE_FAIL_NO_NODE) {
        result = -4;
    } else {
        kqvm_remote_start(cpu);
        result = kqvm_remote_fail(url, (int)reason_v.as.i64);
    }
    kqvm_native_write_stack(cpu, d0 + d1, kqvm_val_i64(KQVM_TYPE_INT64, result));
    return 1;
}

/* link_deliver_local(url : string, actor : root.Actor, epoch : uint64) -> int64: the calls held for
 * `url` sent to `actor`, which is bound to `url` on this node, in order, and its references held
 * going there; how many are still held (0: all left). -1 not a node; -3 the identity empty or too
 * long; -5 `actor` nil, stopped, or not of this node; -6 `actor` not bound to `url`. */
static int kqvm_native_link_deliver_local(kqvm_cpu_t* cpu) {
    size_t d0, d1, d2;
    kqvm_val_t url_v = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_val_t actor_v = kqvm_native_read_stack(cpu, d0, &d1);
    kqvm_val_t epoch_v = kqvm_native_read_stack(cpu, d0 + d1, &d2);
    char url[KQVM_REMOTE_URL_MAX];
    int64_t result = 0;
    if (!kqvm_link_in_node(cpu)) {
        result = -1;
    } else if (!kqvm_link_read_url(cpu, url_v.as.u64, url)) {
        result = -3;
    } else {
        kqvm_remote_start(cpu);
        uint64_t id = actor_v.as.u64;
        if (id == KQVM_ACTOR_NIL || (id & KQVM_ACTOR_REMOTE_BIT) != 0 || kqvm_actor_lookup(cpu->actor_registry, id) == NULL) {
            result = -5;
        } else if (kqvm_remote_bound(url) != id) {
            result = -6;
        } else {
            result = kqvm_remote_deliver_local(url, id, epoch_v.as.u64);
            if (result < 0) result = -5;
        }
    }
    kqvm_native_write_stack(cpu, d0 + d1 + d2, kqvm_val_i64(KQVM_TYPE_INT64, result));
    return 1;
}

/* link_set_held_limit(bytes : int64) -> int32: the most the calls held for a node keep, in bytes,
 * from now on; 0 done; 1 not a node; 2 `bytes` is 0 or less. */
static int kqvm_native_link_set_held_limit(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t bytes_v = kqvm_native_read_stack(cpu, 0, &d0);
    int64_t result = 0;
    if (!kqvm_link_in_node(cpu)) {
        result = 1;
    } else if (bytes_v.as.i64 <= 0) {
        result = 2;
    } else {
        kqvm_remote_start(cpu);
        kqvm_remote_set_held_limit((size_t)bytes_v.as.i64);
    }
    kqvm_native_write_stack(cpu, d0, kqvm_val_i64(KQVM_TYPE_INT32, result));
    return 1;
}

/* link_held_limit() -> int64: that bound as it is now, in bytes; -1 not a node. */
static int kqvm_native_link_held_limit(kqvm_cpu_t* cpu) {
    int64_t result = kqvm_link_in_node(cpu) ? (int64_t)kqvm_remote_held_limit() : -1;
    kqvm_native_write_stack(cpu, 0, kqvm_val_i64(KQVM_TYPE_INT64, result));
    return 1;
}

int kqvm_native_dispatch_link(kqvm_cpu_t* cpu, uint32_t native_id) {
    switch (native_id) {
        case KQVM_NATIVE_ID_LINK_ADOPT: return kqvm_native_link_adopt(cpu);
        case KQVM_NATIVE_ID_LINK_IS_OPEN: return kqvm_native_link_is_open(cpu);
        case KQVM_NATIVE_ID_LINK_PEER: return kqvm_native_link_peer(cpu);
        case KQVM_NATIVE_ID_LINK_REASON: return kqvm_native_link_reason(cpu);
        case KQVM_NATIVE_ID_LINK_STATUS: return kqvm_native_link_status(cpu);
        case KQVM_NATIVE_ID_LINK_CLOSE: return kqvm_native_link_close(cpu);
        case KQVM_NATIVE_ID_LINK_WATCH: return kqvm_native_link_watch(cpu);
        case KQVM_NATIVE_ID_LINK_IS_NODE: return kqvm_native_link_is_node(cpu);
        case KQVM_NATIVE_ID_LINK_BIND: return kqvm_native_link_bind(cpu);
        case KQVM_NATIVE_ID_LINK_UNBIND: return kqvm_native_link_unbind(cpu);
        case KQVM_NATIVE_ID_LINK_REMOTE: return kqvm_native_link_remote(cpu);
        case KQVM_NATIVE_ID_LINK_MOVED: return kqvm_native_link_moved(cpu);
        case KQVM_NATIVE_ID_LINK_DECLARE_LOST: return kqvm_native_link_declare_lost(cpu);
        case KQVM_NATIVE_ID_LINK_PARTICIPATE: return kqvm_native_link_participate(cpu);
        case KQVM_NATIVE_ID_LINK_IDENTITY: return kqvm_native_link_identity(cpu);
        case KQVM_NATIVE_ID_LINK_REMOTE_RAISING: return kqvm_native_link_remote_raising(cpu);
        case KQVM_NATIVE_ID_LINK_HOLD: return kqvm_native_link_hold(cpu);
        case KQVM_NATIVE_ID_LINK_HELD_TEXT: return kqvm_native_link_held_text(cpu);
        case KQVM_NATIVE_ID_LINK_HELD_EPOCH: return kqvm_native_link_held_epoch(cpu);
        case KQVM_NATIVE_ID_LINK_DELIVER: return kqvm_native_link_deliver(cpu);
        case KQVM_NATIVE_ID_LINK_FAIL: return kqvm_native_link_fail(cpu);
        case KQVM_NATIVE_ID_LINK_DELIVER_LOCAL: return kqvm_native_link_deliver_local(cpu);
        case KQVM_NATIVE_ID_LINK_SET_HELD_LIMIT: return kqvm_native_link_set_held_limit(cpu);
        case KQVM_NATIVE_ID_LINK_HELD_LIMIT: return kqvm_native_link_held_limit(cpu);
        default: break;
    }
    cpu->fault_opcode = KQVM_OP_CALLN;
    cpu->status = KQVM_STATUS_FAULTED;
    return 0;
}

#endif
