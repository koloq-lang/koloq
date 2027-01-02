/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* `net.socket` (28 ids, `0x0E01` and `0x0E10`-`0x0E2A`) -- BSD sockets:
 * TCP and UDP, DNS resolution, and the small amount of per-socket state
 * the Koloq-side API reads back (whether the last receive failed, and who
 * the last datagram came from).
 *
 * No third-party dependency: these are direct syscalls. `net.tls`
 * builds on this module -- that one reuses this file's handle
 * table and its blocking discipline, and only adds OpenSSL on top.
 *
 * WHY THE BLOCKING REGION. `accept`, `connect`, `recv` (and its peek),
 * `recvfrom`, `send`, `sendto` and `getaddrinfo` all wait for an unbounded,
 * externally-controlled time. Not for the collector's sake: were the
 * actors to share ONE heap, a thread stuck in a syscall would never
 * reach a safepoint, deadlocking a stop-the-world collection.
 * This VM has no such hazard --
 * every actor owns its heap and no collection waits on another thread.
 * What it DOES have is a worker thread shared between actors: a socket
 * read that parks the worker stalls every other actor queued behind it.
 * So the calls on a socket go through kqvm_cpu_io_start (io.h): where the
 * system has a poller, the socket does not block in the system, and a call
 * that would wait yields the actor until the VM's one reactor thread
 * completes it; elsewhere it runs on a background thread of its own. Either
 * way the other actors on that worker keep running. `getaddrinfo` has no
 * such form and keeps its thread (kqvm_cpu_blocking_start). On a
 * non-blocking socket (set_blocking(false)) the six that can be told not to
 * wait -- accept, send, recv, peek, sendto, recvfrom -- run once in the
 * actor's thread instead, and one that would have waited is no failure:
 * net_socket_io_state says it.
 *
 * Failure handling is uniformly SOFT:
 * -1 for a handle-producing call, `false` for a predicate, an empty
 * array for a receive, an empty string for a resolve. `net.kq` turns each
 * sentinel into the exception its own API documents; a native here cannot
 * raise one.
 */

#include "kqvm/native.h"

#if KQVM_ENABLE_NET

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "kqvm/cpu.h"
#include "kqvm/io.h"
#include "kqvm/memory.h"
#include "kqvm/opcode.h"
#include "kqvm/pal.h"
#include "kqvm/rtti.h"

#define KQVM_NATIVE_ID_NET_RESOLVE            0x0E01u
#define KQVM_NATIVE_ID_NET_SOCKET_CREATE      0x0E10u
#define KQVM_NATIVE_ID_NET_SOCKET_BIND        0x0E11u
#define KQVM_NATIVE_ID_NET_SOCKET_LISTEN      0x0E12u
#define KQVM_NATIVE_ID_NET_SOCKET_ACCEPT      0x0E13u
#define KQVM_NATIVE_ID_NET_SOCKET_CONNECT     0x0E14u
#define KQVM_NATIVE_ID_NET_SOCKET_SEND        0x0E15u
#define KQVM_NATIVE_ID_NET_SOCKET_RECV        0x0E16u
#define KQVM_NATIVE_ID_NET_SOCKET_SETOPT      0x0E17u
#define KQVM_NATIVE_ID_NET_SOCKET_CLOSE       0x0E18u
#define KQVM_NATIVE_ID_NET_SOCKET_SET_BLOCKING 0x0E19u
#define KQVM_NATIVE_ID_NET_SOCKET_SET_TIMEOUT 0x0E1Au
#define KQVM_NATIVE_ID_NET_SOCKET_RECV_FAILED 0x0E1Bu
#define KQVM_NATIVE_ID_NET_SOCKET_SENDTO      0x0E1Cu
#define KQVM_NATIVE_ID_NET_SOCKET_RECVFROM    0x0E1Du
#define KQVM_NATIVE_ID_NET_SOCKET_RECVFROM_IP 0x0E1Eu
#define KQVM_NATIVE_ID_NET_SOCKET_RECVFROM_PORT 0x0E1Fu
#define KQVM_NATIVE_ID_NET_SOCKET_LOCAL_PORT 0x0E20u
#define KQVM_NATIVE_ID_NET_SOCKET_PEER_IDENTITY 0x0E21u
#define KQVM_NATIVE_ID_NET_SOCKET_SET_INHERITABLE 0x0E22u
#define KQVM_NATIVE_ID_NET_SOCKET_HANDLE_TEXT 0x0E23u
#define KQVM_NATIVE_ID_NET_SOCKET_FROM_TEXT 0x0E24u
#define KQVM_NATIVE_ID_NET_SOCKET_SEND_SOCKET 0x0E25u
#define KQVM_NATIVE_ID_NET_SOCKET_RECV_SOCKET 0x0E26u
#define KQVM_NATIVE_ID_NET_SOCKET_FAMILY 0x0E27u
#define KQVM_NATIVE_ID_NET_SOCKET_IO_STATE 0x0E28u
#define KQVM_NATIVE_ID_NET_SOCKET_PEEK 0x0E29u
#define KQVM_NATIVE_ID_NET_SOCKET_PEER_ADDR 0x0E2Au

/* net.AddressFamily / net.SocketType ordinals, as net.kq declares them. */
#define KQVM_NET_AF_INET  0
#define KQVM_NET_AF_INET6 1
#define KQVM_NET_AF_UNIX  2
#define KQVM_NET_SOCK_STREAM 0
#define KQVM_NET_SOCK_DGRAM  1

#define KQVM_NET_MAX_IP_TEXT 108 /* sun_path is the longest address text here */

/* ---- Handle table -------------------------------------------------------
 * 1-based dense handles, never reclaimed -- `close` empties a slot without
 * reusing its index, the same shape as `hash`, `regex` and `crypto`. Each
 * slot also carries the two pieces of per-socket state the Koloq API reads
 * back separately from the call that produced them: whether the last
 * receive FAILED (as opposed to returning a clean EOF, which is also an
 * empty array) and the sender of the last datagram.
 */
typedef struct kqvm_net_slot {
    pal_socket_t fd; /* PAL_SOCKET_INVALID when the slot is free */
    int family;      /* PAL_NET_INET / _INET6 / _UNIX, for address building */
    int recv_failed;
    /* The mode set_blocking set, kept here because Windows cannot read FIONBIO back: a
     * non-blocking socket's calls run in the actor's thread, never on a worker. */
    int nonblocking;
    /* Whether the last receive, send or accept stopped because it would have waited. */
    int would_block;
    /* set_timeout's limit, in milliseconds, for the calls that wait (0: none). */
    int64_t timeout_ms;
    char peer_ip[KQVM_NET_MAX_IP_TEXT];
    uint16_t peer_port;
    uint32_t refs;   /* the objects that own the socket (gc.h): closed at the last */
} kqvm_net_slot_t;

static pal_mutex_t* g_kqvm_net_mutex = NULL;
static kqvm_net_slot_t* g_kqvm_net_slots = NULL;
static size_t g_kqvm_net_slot_count = 0;
static size_t g_kqvm_net_slot_capacity = 0;

static kqvm_net_slot_t* kqvm_net_slot_at_locked(int64_t handle);

/* Where the VM waits on a reactor (io.h), a socket of this module does not block in the
 * system, and the mode Koloq sees (set_blocking) is the slot's alone; elsewhere it blocks, as
 * a new entry says. Set on every socket the table takes. */
static void kqvm_net_system_mode(pal_socket_t fd) {
    (void)pal_socket_set_blocking(fd, !kqvm_io_reactor_available());
}

/* Closes `fd`, the calls that wait on it aborted first. */
static void kqvm_net_close_fd(pal_socket_t fd) {
    kqvm_io_closing(fd);
    pal_socket_close(fd);
}

/* A Socket, or one of its readers or writers (net.socket), owns the socket too (gc.h). */
static void kqvm_net_retain(uint64_t handle) {
    if (g_kqvm_net_mutex == NULL) {
        return;
    }
    pal_mutex_lock(g_kqvm_net_mutex);
    kqvm_net_slot_t* slot = kqvm_net_slot_at_locked((int64_t)handle);
    if (slot != NULL) {
        slot->refs++;
    }
    pal_mutex_unlock(g_kqvm_net_mutex);
}

/* The collector freed an owner: at the last, the socket is closed, as `close` closes it -- a
 * connection or a listener dropped without `close()` kept its descriptor until the process ended. */
static void kqvm_net_release(uint64_t handle) {
    if (g_kqvm_net_mutex == NULL) {
        return;
    }
    pal_mutex_lock(g_kqvm_net_mutex);
    kqvm_net_slot_t* slot = kqvm_net_slot_at_locked((int64_t)handle);
    if (slot != NULL && slot->refs > 0 && --slot->refs == 0 && slot->fd != PAL_SOCKET_INVALID) {
        kqvm_net_close_fd(slot->fd);
        slot->fd = PAL_SOCKET_INVALID;
    }
    pal_mutex_unlock(g_kqvm_net_mutex);
}

void kqvm_net_module_init(void) {
    if (g_kqvm_net_mutex == NULL) {
        g_kqvm_net_mutex = pal_mutex_create();
    }
    kqvm_gc_final_set_kind(KQVM_GC_FINAL_NET_SOCKET, kqvm_net_release, kqvm_net_retain);
    pal_net_init(); /* WSAStartup on Windows; failure surfaces as socket_create's -1 */
}

void kqvm_net_module_destroy(void) {
    if (g_kqvm_net_mutex == NULL) {
        return;
    }
    pal_mutex_lock(g_kqvm_net_mutex);
    for (size_t i = 0; i < g_kqvm_net_slot_count; i++) {
        if (g_kqvm_net_slots[i].fd != PAL_SOCKET_INVALID) {
            kqvm_net_close_fd(g_kqvm_net_slots[i].fd);
        }
    }
    free(g_kqvm_net_slots);
    g_kqvm_net_slots = NULL;
    g_kqvm_net_slot_count = 0;
    g_kqvm_net_slot_capacity = 0;
    pal_mutex_unlock(g_kqvm_net_mutex);
    pal_mutex_destroy(g_kqvm_net_mutex);
    g_kqvm_net_mutex = NULL;
}

/* Caller must hold the mutex. Returns the 1-based handle, or 0. */
static int64_t kqvm_net_store_locked(pal_socket_t fd, int family) {
    if (g_kqvm_net_slot_count == g_kqvm_net_slot_capacity) {
        size_t new_cap = (g_kqvm_net_slot_capacity == 0) ? 8 : g_kqvm_net_slot_capacity * 2;
        kqvm_net_slot_t* grown =
            (kqvm_net_slot_t*)realloc(g_kqvm_net_slots, new_cap * sizeof(kqvm_net_slot_t));
        if (grown == NULL) {
            return 0;
        }
        g_kqvm_net_slots = grown;
        g_kqvm_net_slot_capacity = new_cap;
    }
    kqvm_net_slot_t* slot = &g_kqvm_net_slots[g_kqvm_net_slot_count];
    memset(slot, 0, sizeof(*slot));
    slot->fd = fd;
    slot->family = family;
    g_kqvm_net_slot_count++;
    return (int64_t)g_kqvm_net_slot_count;
}

/* Caller must hold the mutex. The slot for a handle that was ever ISSUED,
 * open or not -- `recv_failed` and the last datagram's sender outlive the
 * socket itself, because the Koloq API reads them through a call SEPARATE
 * from the one that set them and may well close in between. The reference
 * gets this for free (plain dicts keyed by fd, independent of whether the
 * socket object still exists); here it has to be said explicitly, which is
 * what this function and kqvm_net_get_locked below split between them. */
static kqvm_net_slot_t* kqvm_net_slot_at_locked(int64_t handle) {
    if (handle < 1 || (uint64_t)handle > (uint64_t)g_kqvm_net_slot_count) {
        return NULL;
    }
    return &g_kqvm_net_slots[handle - 1];
}

/* Caller must hold the mutex. NULL for an unknown, closed or out-of-range
 * handle -- every caller that needs a LIVE socket turns that into its
 * soft answer (-1, false, empty). */
static kqvm_net_slot_t* kqvm_net_get_locked(int64_t handle) {
    kqvm_net_slot_t* slot = kqvm_net_slot_at_locked(handle);
    return (slot != NULL && slot->fd != PAL_SOCKET_INVALID) ? slot : NULL;
}

/* The fd behind a handle, or -1. Copied out under the lock so the socket
 * calls themselves -- including the ones that run on a background thread --
 * never hold it. */
static pal_socket_t kqvm_net_fd_of(int64_t handle, int* out_family) {
    pal_mutex_lock(g_kqvm_net_mutex);
    kqvm_net_slot_t* slot = kqvm_net_get_locked(handle);
    pal_socket_t fd = (slot != NULL) ? slot->fd : PAL_SOCKET_INVALID;
    if (out_family != NULL) {
        *out_family = (slot != NULL) ? slot->family : -1;
    }
    pal_mutex_unlock(g_kqvm_net_mutex);
    return fd;
}

static void kqvm_net_set_recv_failed(int64_t handle, int failed) {
    pal_mutex_lock(g_kqvm_net_mutex);
    kqvm_net_slot_t* slot = kqvm_net_slot_at_locked(handle);
    if (slot != NULL) {
        slot->recv_failed = failed;
    }
    pal_mutex_unlock(g_kqvm_net_mutex);
}

static void kqvm_net_set_would_block(int64_t handle, int waits) {
    pal_mutex_lock(g_kqvm_net_mutex);
    kqvm_net_slot_t* slot = kqvm_net_slot_at_locked(handle);
    if (slot != NULL) {
        slot->would_block = waits;
    }
    pal_mutex_unlock(g_kqvm_net_mutex);
}

/* Whether the live socket behind a handle is non-blocking (set_blocking(false)). */
static int kqvm_net_is_nonblocking(int64_t handle) {
    pal_mutex_lock(g_kqvm_net_mutex);
    kqvm_net_slot_t* slot = kqvm_net_get_locked(handle);
    int nonblocking = (slot != NULL) ? slot->nonblocking : 0;
    pal_mutex_unlock(g_kqvm_net_mutex);
    return nonblocking;
}

/* After a failed call on a non-blocking socket, on the thread that made it: whether it failed
 * only because it would have waited (EAGAIN, EWOULDBLOCK, WSAEWOULDBLOCK). That is no failure,
 * and leaves no cause. */
static int kqvm_net_would_have_waited(void) {
    if (pal_os_error_take().kind == PAL_OSERR_EAGAIN) {
        pal_os_error_clear();
        return 1;
    }
    return 0;
}

/* ---- The one accessor net.tls reaches through ---------------------------
 * `net.tls` wraps a socket this module owns, and it is handed net.socket's
 * OWN opaque handle rather than an fd, so the socket stays in this
 * module's table, under its lock, for as long as TLS runs over it.
 * Two entry points are enough for that, and they are deliberately the only
 * ones: read the fd, and forget a slot whose fd someone else has already
 * closed.
 *
 * There is no third for `tls_shutdown`. Ending TLS never replaces the
 * plain socket: the fd under the TLS session is the same one before and
 * after, so
 * the slot already holds the right thing and unwrapping is a no-op on this
 * side of the boundary.
 */
pal_socket_t kqvm_net_socket_fd(int64_t handle) {
    if (g_kqvm_net_mutex == NULL) {
        return PAL_SOCKET_INVALID;
    }
    return kqvm_net_fd_of(handle, NULL);
}

/* Whether the socket is non-blocking now: read at each TLS call, since the mode may change
 * between two of them. */
int kqvm_net_socket_nonblocking(int64_t handle) {
    if (g_kqvm_net_mutex == NULL) {
        return 0;
    }
    return kqvm_net_is_nonblocking(handle);
}

int64_t kqvm_net_socket_timeout_ms(int64_t handle) {
    if (g_kqvm_net_mutex == NULL) {
        return 0;
    }
    pal_mutex_lock(g_kqvm_net_mutex);
    kqvm_net_slot_t* slot = kqvm_net_get_locked(handle);
    int64_t timeout_ms = slot != NULL ? slot->timeout_ms : 0;
    pal_mutex_unlock(g_kqvm_net_mutex);
    return timeout_ms;
}

/* Empties a slot WITHOUT closing its fd -- for `tls_close`, which closes the
 * socket itself through OpenSSL and would otherwise leave this module
 * holding a descriptor that is already gone (and closing it a second time at
 * shutdown, possibly onto an unrelated fd the process has since opened). */
/* A TLS session over this socket owns it too (tls_natives.c): kqvm_net_retain and
 * kqvm_net_release for another module. */
void kqvm_net_socket_retain(int64_t handle) {
    kqvm_net_retain((uint64_t)handle);
}

void kqvm_net_socket_release(int64_t handle) {
    kqvm_net_release((uint64_t)handle);
}

void kqvm_net_socket_drop(int64_t handle) {
    if (g_kqvm_net_mutex == NULL) {
        return;
    }
    pal_mutex_lock(g_kqvm_net_mutex);
    kqvm_net_slot_t* slot = kqvm_net_slot_at_locked(handle);
    if (slot != NULL) {
        slot->fd = PAL_SOCKET_INVALID;
        slot->recv_failed = 0;
        slot->peer_ip[0] = '\0';
        slot->peer_port = 0;
    }
    pal_mutex_unlock(g_kqvm_net_mutex);
}

/* ---- Stack marshalling -------------------------------------------------- */

static int kqvm_net_read_bytes(kqvm_cpu_t* cpu, size_t sp_delta, size_t* out_delta,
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

/* Allocates `data` as a fresh array<uint8,0>. Returns the VALUE to write,
 * rather than writing it, so the blocking work functions below (which must
 * RETURN their reply) can use it too. `data` is a C buffer: the heap may be
 * compacted for the array (cpu.h, alloc_may_compact), or a receive on a
 * fragmented heap would stop the program out of heap with most of it free. */
static kqvm_val_t kqvm_net_make_bytes(kqvm_cpu_t* cpu, const uint8_t* data, uint32_t len) {
    kqvm_val_t result;
    if (!kqvm_native_new_byte_array(cpu, data, len, &result)) {
        return kqvm_val_address(KQVM_TYPE_ADDRESS, 0);
    }
    return result;
}

static kqvm_val_t kqvm_net_make_string(kqvm_cpu_t* cpu, const char* text, size_t len) {
    return kqvm_val_address(KQVM_TYPE_STRING, kqvm_cpu_alloc_string_result(cpu, text, len));
}

/* Reads a STRING argument into a fixed buffer (every address text this
 * module takes is an IP literal or a socket path, both bounded). */
static void kqvm_net_read_text(kqvm_cpu_t* cpu, uint64_t str_addr, char* out, size_t out_cap) {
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

/* ---- Non-blocking natives ----------------------------------------------- */

/* A PAL call whose failure (0) gives the cause os_error reads (net.socket's messages): the
 * thread's last error is cleared before it and taken right after it fails. */
static int kqvm_net_caught(kqvm_cpu_t* cpu, int ok) {
    if (!ok) {
        kqvm_native_os_error_capture(cpu);
    }
    return ok;
}
#define KQVM_NET_CAUSE(cpu, call) (kqvm_native_os_error_begin(cpu), kqvm_net_caught((cpu), (call)))

static int kqvm_native_net_socket_create(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t fam_v = kqvm_native_read_stack(cpu, 0, &d0);
    size_t d1;
    kqvm_val_t type_v = kqvm_native_read_stack(cpu, d0, &d1);
    size_t delta = d0 + d1;

    /* net.kq's ordinals ARE the PAL's (PAL_NET_*, KQVM_NET_* above);
     * pal_socket_open refuses anything else with PAL_SOCKET_INVALID. The
     * slot keeps this ordinal: the PAL builds every address from it. */
    int family = (int)fam_v.as.i64;
    kqvm_native_os_error_begin(cpu);
    pal_socket_t fd = pal_socket_open(family, (int)type_v.as.i64);
    if (fd == PAL_SOCKET_INVALID) {
        kqvm_native_os_error_capture(cpu);
    }
    int64_t handle = -1;
    if (fd != PAL_SOCKET_INVALID) {
        kqvm_net_system_mode(fd);
        pal_mutex_lock(g_kqvm_net_mutex);
        handle = kqvm_net_store_locked(fd, family);
        pal_mutex_unlock(g_kqvm_net_mutex);
        if (handle == 0) {
            pal_socket_close(fd);
            handle = -1;
        }
    }
    kqvm_native_write_stack(cpu, delta, kqvm_val_i64(KQVM_TYPE_INT64, handle));
    return 1;
}

/* bind/connect/sendto share this argument shape: (fd, ip_text, ip_v4, port).
 * `ip_v4` is read and ignored -- the socket's OWN family decides how the
 * address is built, so a caller's guess cannot contradict it. */
static int kqvm_net_read_addr_args(kqvm_cpu_t* cpu, size_t start, size_t* out_delta,
                                   char* ip_out, size_t ip_cap, uint16_t* out_port) {
    size_t d_ip;
    kqvm_val_t ip_v = kqvm_native_read_stack(cpu, start, &d_ip);
    size_t d_v4;
    (void)kqvm_native_read_stack(cpu, start + d_ip, &d_v4);
    size_t d_port;
    kqvm_val_t port_v = kqvm_native_read_stack(cpu, start + d_ip + d_v4, &d_port);
    kqvm_net_read_text(cpu, ip_v.as.u64, ip_out, ip_cap);
    *out_port = (uint16_t)port_v.as.u64;
    *out_delta = d_ip + d_v4 + d_port;
    return 1;
}

static int kqvm_native_net_socket_bind(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t fd_v = kqvm_native_read_stack(cpu, 0, &d0);
    char ip[KQVM_NET_MAX_IP_TEXT];
    uint16_t port;
    size_t drest;
    kqvm_net_read_addr_args(cpu, d0, &drest, ip, sizeof(ip), &port);
    size_t delta = d0 + drest;

    int family;
    pal_socket_t fd = kqvm_net_fd_of(fd_v.as.i64, &family);
    int ok = 0;
    kqvm_native_os_error_begin(cpu);
    if (fd != PAL_SOCKET_INVALID) {
        /* SO_REUSEADDR where it means "rebind a port in TIME_WAIT",
         * a server restarting at once -- see pal_socket_bind in pal.h for why not on
         * Windows. */
        ok = KQVM_NET_CAUSE(cpu, pal_socket_bind(fd, family, ip, port));
    }
    kqvm_native_write_stack(cpu, delta, kqvm_val_i64(KQVM_TYPE_BOOL, ok ? 1 : 0));
    return 1;
}

static int kqvm_native_net_socket_listen(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t fd_v = kqvm_native_read_stack(cpu, 0, &d0);
    size_t d1;
    kqvm_val_t backlog_v = kqvm_native_read_stack(cpu, d0, &d1);
    size_t delta = d0 + d1;

    pal_socket_t fd = kqvm_net_fd_of(fd_v.as.i64, NULL);
    kqvm_native_os_error_begin(cpu);
    int ok = (fd != PAL_SOCKET_INVALID) && KQVM_NET_CAUSE(cpu, pal_socket_listen(fd, (int)backlog_v.as.i64));
    kqvm_native_write_stack(cpu, delta, kqvm_val_i64(KQVM_TYPE_BOOL, ok ? 1 : 0));
    return 1;
}

static int kqvm_native_net_socket_setopt(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t fd_v = kqvm_native_read_stack(cpu, 0, &d0);
    size_t d1;
    kqvm_val_t level_v = kqvm_native_read_stack(cpu, d0, &d1);
    size_t d2;
    kqvm_val_t opt_v = kqvm_native_read_stack(cpu, d0 + d1, &d2);
    size_t d3;
    kqvm_val_t val_v = kqvm_native_read_stack(cpu, d0 + d1 + d2, &d3);
    size_t delta = d0 + d1 + d2 + d3;

    pal_socket_t fd = kqvm_net_fd_of(fd_v.as.i64, NULL);
    int value = (int)val_v.as.i64;
    kqvm_native_os_error_begin(cpu);
    int ok = (fd != PAL_SOCKET_INVALID) &&
             KQVM_NET_CAUSE(cpu, pal_socket_set_option(fd, (int)level_v.as.i64, (int)opt_v.as.i64, value));
    kqvm_native_write_stack(cpu, delta, kqvm_val_i64(KQVM_TYPE_BOOL, ok ? 1 : 0));
    return 1;
}

static int kqvm_native_net_socket_close(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t fd_v = kqvm_native_read_stack(cpu, 0, &d0);
    pal_mutex_lock(g_kqvm_net_mutex);
    kqvm_net_slot_t* slot = kqvm_net_get_locked(fd_v.as.i64);
    if (slot != NULL) {
        kqvm_net_close_fd(slot->fd);
        slot->fd = PAL_SOCKET_INVALID;
        slot->recv_failed = 0;
        slot->peer_ip[0] = '\0';
        slot->peer_port = 0;
    }
    pal_mutex_unlock(g_kqvm_net_mutex);
    /* Idempotent: true even for a handle that was already closed or never
     * existed: closing twice is not an error. */
    kqvm_native_write_stack(cpu, d0, kqvm_val_i64(KQVM_TYPE_BOOL, 1));
    return 1;
}

static int kqvm_native_net_socket_set_blocking(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t fd_v = kqvm_native_read_stack(cpu, 0, &d0);
    size_t d1;
    kqvm_val_t blocking_v = kqvm_native_read_stack(cpu, d0, &d1);
    size_t delta = d0 + d1;

    pal_socket_t fd = kqvm_net_fd_of(fd_v.as.i64, NULL);
    int ok = 0;
    kqvm_native_os_error_begin(cpu);
    if (fd != PAL_SOCKET_INVALID) {
        /* Over a reactor the socket stays non-blocking in the system: the mode is the slot's. */
        ok = kqvm_io_reactor_available() || KQVM_NET_CAUSE(cpu, pal_socket_set_blocking(fd, blocking_v.as.u64 != 0));
    }
    if (ok) {
        pal_mutex_lock(g_kqvm_net_mutex);
        kqvm_net_slot_t* slot = kqvm_net_get_locked(fd_v.as.i64);
        if (slot != NULL) {
            slot->nonblocking = blocking_v.as.u64 == 0;
        }
        pal_mutex_unlock(g_kqvm_net_mutex);
    }
    kqvm_native_write_stack(cpu, delta, kqvm_val_i64(KQVM_TYPE_BOOL, ok ? 1 : 0));
    return 1;
}

static int kqvm_native_net_socket_set_timeout(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t fd_v = kqvm_native_read_stack(cpu, 0, &d0);
    size_t d1;
    kqvm_val_t millis_v = kqvm_native_read_stack(cpu, d0, &d1);
    size_t delta = d0 + d1;

    pal_socket_t fd = kqvm_net_fd_of(fd_v.as.i64, NULL);
    int ok = 0;
    kqvm_native_os_error_begin(cpu);
    if (fd != PAL_SOCKET_INVALID) {
        /* <= 0 means "no timeout" -- pal_socket_set_timeout_ms's own rule. */
        ok = KQVM_NET_CAUSE(cpu, pal_socket_set_timeout_ms(fd, millis_v.as.i64));
    }
    if (ok) {
        /* Kept for the calls that wait on the reactor, where the system's limit never acts. */
        pal_mutex_lock(g_kqvm_net_mutex);
        kqvm_net_slot_t* slot = kqvm_net_get_locked(fd_v.as.i64);
        if (slot != NULL) {
            slot->timeout_ms = millis_v.as.i64 > 0 ? millis_v.as.i64 : 0;
        }
        pal_mutex_unlock(g_kqvm_net_mutex);
    }
    kqvm_native_write_stack(cpu, delta, kqvm_val_i64(KQVM_TYPE_BOOL, ok ? 1 : 0));
    return 1;
}

/* net_socket_io_state(fd) -> int32: bit 1, the last receive, send or accept stopped because it
 * would have waited; bit 8, the socket is non-blocking now (tls_io_state's bits). */
static int kqvm_native_net_socket_io_state(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t fd_v = kqvm_native_read_stack(cpu, 0, &d0);
    pal_mutex_lock(g_kqvm_net_mutex);
    kqvm_net_slot_t* slot = kqvm_net_slot_at_locked(fd_v.as.i64);
    int state = 0;
    if (slot != NULL) {
        state = (slot->would_block ? 1 : 0) |
                ((slot->nonblocking && slot->fd != PAL_SOCKET_INVALID) ? 8 : 0);
    }
    pal_mutex_unlock(g_kqvm_net_mutex);
    kqvm_native_write_stack(cpu, d0, kqvm_val_i64(KQVM_TYPE_INT32, state));
    return 1;
}

static int kqvm_native_net_socket_recv_failed(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t fd_v = kqvm_native_read_stack(cpu, 0, &d0);
    pal_mutex_lock(g_kqvm_net_mutex);
    kqvm_net_slot_t* slot = kqvm_net_slot_at_locked(fd_v.as.i64);
    int failed = (slot != NULL) ? slot->recv_failed : 0;
    pal_mutex_unlock(g_kqvm_net_mutex);
    kqvm_native_write_stack(cpu, d0, kqvm_val_i64(KQVM_TYPE_BOOL, failed ? 1 : 0));
    return 1;
}

static int kqvm_native_net_socket_recvfrom_ip(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t fd_v = kqvm_native_read_stack(cpu, 0, &d0);
    char ip[KQVM_NET_MAX_IP_TEXT];
    pal_mutex_lock(g_kqvm_net_mutex);
    kqvm_net_slot_t* slot = kqvm_net_slot_at_locked(fd_v.as.i64);
    snprintf(ip, sizeof(ip), "%s", (slot != NULL) ? slot->peer_ip : "");
    pal_mutex_unlock(g_kqvm_net_mutex);
    kqvm_native_write_stack(cpu, d0, kqvm_net_make_string(cpu, ip, strlen(ip)));
    return 1;
}

static int kqvm_native_net_socket_recvfrom_port(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t fd_v = kqvm_native_read_stack(cpu, 0, &d0);
    pal_mutex_lock(g_kqvm_net_mutex);
    kqvm_net_slot_t* slot = kqvm_net_slot_at_locked(fd_v.as.i64);
    uint16_t port = (slot != NULL) ? slot->peer_port : 0;
    pal_mutex_unlock(g_kqvm_net_mutex);
    kqvm_native_write_stack(cpu, d0, kqvm_val_i64(KQVM_TYPE_UINT16, (int64_t)port));
    return 1;
}

/* net_socket_local_port(fd: int64) -> uint16 -- getsockname's port (the one the
 * system picked for a bind to port 0); 0 when the socket is unknown or unbound. */
static int kqvm_native_net_socket_local_port(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t fd_v = kqvm_native_read_stack(cpu, 0, &d0);
    pal_mutex_lock(g_kqvm_net_mutex);
    kqvm_net_slot_t* slot = kqvm_net_slot_at_locked(fd_v.as.i64);
    pal_socket_t fd = (slot != NULL) ? slot->fd : PAL_SOCKET_INVALID;
    pal_mutex_unlock(g_kqvm_net_mutex);
    uint16_t port = 0;
    kqvm_native_os_error_begin(cpu);
    if (fd == PAL_SOCKET_INVALID || !KQVM_NET_CAUSE(cpu, pal_socket_local_port(fd, &port))) {
        port = 0;
    }
    kqvm_native_write_stack(cpu, d0, kqvm_val_i64(KQVM_TYPE_UINT16, (int64_t)port));
    return 1;
}

/* net_socket_peer_addr(fd: int64) -> string -- getpeername's address as "<port>|<ip>"; ""
 * when it cannot be read (the cause for os_error). Never waits. */
static int kqvm_native_net_socket_peer_addr(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t fd_v = kqvm_native_read_stack(cpu, 0, &d0);
    pal_socket_t fd = kqvm_net_fd_of(fd_v.as.i64, NULL);
    char text[160];
    text[0] = '\0';
    kqvm_native_os_error_begin(cpu);
    char ip[128];
    uint16_t port = 0;
    if (fd != PAL_SOCKET_INVALID && KQVM_NET_CAUSE(cpu, pal_socket_peer_addr(fd, ip, sizeof(ip), &port))) {
        snprintf(text, sizeof(text), "%u|%s", (unsigned)port, ip);
    }
    kqvm_native_write_stack(cpu, d0, kqvm_net_make_string(cpu, text, strlen(text)));
    return 1;
}

/* ---- Local sockets: the peer, inheritance, passing a socket ---- */

/* net_socket_peer_identity(fd) -> string: "<user>|<process>", "" when it cannot be read (the
 * cause for os_error). */
static int kqvm_native_net_socket_peer_identity(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t fd_v = kqvm_native_read_stack(cpu, 0, &d0);
    pal_socket_t fd = kqvm_net_fd_of(fd_v.as.i64, NULL);
    char text[320];
    text[0] = '\0';
    kqvm_native_os_error_begin(cpu);
    char user[256];
    int64_t pid = 0;
    if (fd != PAL_SOCKET_INVALID && KQVM_NET_CAUSE(cpu, pal_socket_peer_identity(fd, user, sizeof(user), &pid))) {
        snprintf(text, sizeof(text), "%s|%lld", user, (long long)pid);
    }
    kqvm_native_write_stack(cpu, d0, kqvm_net_make_string(cpu, text, strlen(text)));
    return 1;
}

/* net_socket_set_inheritable(fd, on) -> bool */
static int kqvm_native_net_socket_set_inheritable(kqvm_cpu_t* cpu) {
    size_t d0, d1;
    kqvm_val_t fd_v = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_val_t on_v = kqvm_native_read_stack(cpu, d0, &d1);
    pal_socket_t fd = kqvm_net_fd_of(fd_v.as.i64, NULL);
    kqvm_native_os_error_begin(cpu);
    int ok = fd != PAL_SOCKET_INVALID && KQVM_NET_CAUSE(cpu, pal_socket_set_inheritable(fd, on_v.as.u64 != 0));
    kqvm_native_write_stack(cpu, d0 + d1, kqvm_val_bool(ok));
    return 1;
}

/* net_socket_handle_text(fd) -> string: what a child is given, "" for a closed socket. */
static int kqvm_native_net_socket_handle_text(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t fd_v = kqvm_native_read_stack(cpu, 0, &d0);
    pal_socket_t fd = kqvm_net_fd_of(fd_v.as.i64, NULL);
    char text[32];
    text[0] = '\0';
    if (fd != PAL_SOCKET_INVALID) {
        (void)pal_socket_handle_text(fd, text, sizeof(text));
    }
    kqvm_native_write_stack(cpu, d0, kqvm_net_make_string(cpu, text, strlen(text)));
    return 1;
}

/* A socket this process got (inherited, received) in the table: its handle, -1 when full. */
static int64_t kqvm_net_adopt(pal_socket_t fd) {
    int family = pal_socket_family(fd);
    kqvm_net_system_mode(fd);
    pal_mutex_lock(g_kqvm_net_mutex);
    int64_t handle = kqvm_net_store_locked(fd, family < 0 ? PAL_NET_INET : family);
    pal_mutex_unlock(g_kqvm_net_mutex);
    if (handle == 0) {
        pal_socket_close(fd);
        return -1;
    }
    return handle;
}

/* net_socket_from_text(text) -> int64: the socket a parent gave, -1 when the text names none. */
static int kqvm_native_net_socket_from_text(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t text_v = kqvm_native_read_stack(cpu, 0, &d0);
    char text[64];
    kqvm_net_read_text(cpu, text_v.as.u64, text, sizeof(text));
    kqvm_native_os_error_begin(cpu);
    pal_socket_t fd = pal_socket_from_text(text);
    int64_t handle = -1;
    if (fd == PAL_SOCKET_INVALID) {
        kqvm_native_os_error_capture(cpu);
    } else {
        handle = kqvm_net_adopt(fd);
    }
    kqvm_native_write_stack(cpu, d0, kqvm_val_i64(KQVM_TYPE_INT64, handle));
    return 1;
}

/* net_socket_send_socket(over, sock) -> bool: `sock` passed to the peer of `over`. */
static int kqvm_native_net_socket_send_socket(kqvm_cpu_t* cpu) {
    size_t d0, d1;
    kqvm_val_t over_v = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_val_t sock_v = kqvm_native_read_stack(cpu, d0, &d1);
    pal_socket_t over = kqvm_net_fd_of(over_v.as.i64, NULL);
    pal_socket_t sock = kqvm_net_fd_of(sock_v.as.i64, NULL);
    kqvm_native_os_error_begin(cpu);
    int ok = over != PAL_SOCKET_INVALID && sock != PAL_SOCKET_INVALID &&
             KQVM_NET_CAUSE(cpu, pal_socket_send_socket(over, sock));
    kqvm_native_write_stack(cpu, d0 + d1, kqvm_val_bool(ok));
    return 1;
}

/* net_socket_family(fd) -> int32: AddressFamily's ordinal, -1 when closed or unknown. */
static int kqvm_native_net_socket_family(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t fd_v = kqvm_native_read_stack(cpu, 0, &d0);
    int family = -1;
    pal_socket_t fd = kqvm_net_fd_of(fd_v.as.i64, &family);
    kqvm_native_write_stack(cpu, d0, kqvm_val_i64(KQVM_TYPE_INT32, fd != PAL_SOCKET_INVALID ? family : -1));
    return 1;
}

/* ---- Blocking natives ---------------------------------------------------
 * Each call that may wait is an attempt and an abort (io.h). Over a blocking socket the call
 * goes through kqvm_cpu_io_start: where the system has a poller the socket does not block in
 * the system, the attempt runs first in the actor's thread, and a call that would wait yields
 * the actor until the reactor completes it -- no thread per waiting call; elsewhere the attempt
 * blocks on a thread of its own, as before. Over a non-blocking socket (set_blocking(false))
 * the attempt runs once, in the actor's thread, and one that would have waited is no failure:
 * net_socket_io_state says it.
 *
 * The shape of a native is always the same: resume-check first (before touching the
 * arguments, which are still on the stack exactly where the original call left them), read
 * arguments, build a heap context, hand it over. The context is freed by the attempt or the
 * abort that gives the call's value, never by one that would wait.
 */

typedef struct kqvm_net_io_ctx {
    int64_t handle;
    pal_socket_t fd;
    int family;
    int32_t max_len;
    uint16_t port;
    char ip[KQVM_NET_MAX_IP_TEXT];
    uint8_t* payload;
    uint32_t payload_len;
    uint32_t sent;     /* the bytes of `payload` gone already (a blocking send sends them all) */
    int connecting;    /* a connect in progress: the next attempt reads its outcome */
    char host[256];
    int nonblocking;   /* the call runs in the actor's thread and must not wait */
    int peek;          /* a receive that leaves the bytes waiting (MSG_PEEK) */
    int read_first;    /* accept/recv/peek/recvfrom: a readable socket cannot make the call wait */
    int64_t timeout_ms;
} kqvm_net_io_ctx_t;

static kqvm_net_io_ctx_t* kqvm_net_ctx_new(void) {
    kqvm_net_io_ctx_t* ctx = (kqvm_net_io_ctx_t*)pal_alloc(sizeof(kqvm_net_io_ctx_t));
    if (ctx != NULL) {
        memset(ctx, 0, sizeof(*ctx));
    }
    return ctx;
}

static void kqvm_net_ctx_free(kqvm_net_io_ctx_t* ctx) {
    if (ctx != NULL) {
        free(ctx->payload);
        pal_free(ctx);
    }
}

/* The socket's mode, its time limit: read when the call starts. */
static void kqvm_net_ctx_socket(kqvm_net_io_ctx_t* ctx, int64_t handle) {
    ctx->handle = handle;
    pal_mutex_lock(g_kqvm_net_mutex);
    kqvm_net_slot_t* slot = kqvm_net_get_locked(handle);
    ctx->nonblocking = slot != NULL ? slot->nonblocking : 0;
    ctx->timeout_ms = slot != NULL ? slot->timeout_ms : 0;
    pal_mutex_unlock(g_kqvm_net_mutex);
}

/* The call on a socket: through the reactor (or a thread) when the socket blocks; on a
 * non-blocking one, its attempt once, here, in the actor's thread -- it cannot wait, and a
 * worker would cost more than the call -- its cause taken as kqvm_cpu_io_start takes it. */
static int kqvm_net_start(kqvm_cpu_t* cpu, uint32_t native_id, size_t delta, const kqvm_io_ops_t* ops,
                          kqvm_net_io_ctx_t* ctx) {
    kqvm_net_set_would_block(ctx->handle, 0);
    /* Without a poller (Windows) a blocking call would cost a thread even when its bytes are
     * there. A read-side call on a socket that polls readable is tried here, in the actor's
     * thread, with the socket non-blocking for the length of the try: another actor may have
     * taken the bytes, or the connection may have gone, and the try must never wait. One that
     * would have waited falls back to the thread, its context intact; a thread of the same
     * socket that meets the brief non-blocking mode only waits again (io_wait_work). */
    if (!ctx->nonblocking && ctx->read_first && !kqvm_io_reactor_available() &&
        pal_socket_wait(ctx->fd, 0, 0) == 1 && pal_socket_set_blocking(ctx->fd, 0)) {
        int faulted = 0;
        uint32_t again = 0;
        pal_socket_t fd = ctx->fd;                  /* the attempt frees ctx when it ends the call */
        kqvm_native_os_error_begin(cpu);
        kqvm_val_t value = ops->attempt(cpu, ctx, &again, &faulted);
        kqvm_native_os_error_capture(cpu);
        (void)pal_socket_set_blocking(fd, 1);
        if (again == 0 || faulted) {
            if (faulted) {
                cpu->fault_opcode = KQVM_OP_CALLN;
                cpu->status = KQVM_STATUS_FAULTED;
                return 0;
            }
            kqvm_native_write_stack(cpu, delta, value);
            return 1;
        }
        pal_os_error_clear();                       /* only would have waited: no cause */
    }
    if (!ctx->nonblocking) {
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

/* After a failed call: whether it only would have waited. Over a non-blocking socket the
 * socket then says it (no failure, no cause); over a blocking one the attempt waits for
 * `interest` instead (*again). */
static int kqvm_net_waits(kqvm_net_io_ctx_t* ctx, uint32_t interest, uint32_t* again) {
    if (!kqvm_net_would_have_waited()) {
        return 0;
    }
    if (ctx->nonblocking) {
        kqvm_net_set_would_block(ctx->handle, 1);
    } else {
        *again = interest;
    }
    return 1;
}

static kqvm_val_t kqvm_net_accept_attempt(kqvm_cpu_t* cpu, void* raw, uint32_t* again, int* out_faulted) {
    kqvm_net_io_ctx_t* ctx = (kqvm_net_io_ctx_t*)raw;
    *out_faulted = 0;
    (void)cpu;
    int64_t handle = -1;
    pal_socket_t conn = pal_socket_accept(ctx->fd);
    if (conn == PAL_SOCKET_INVALID) {
        if (kqvm_net_waits(ctx, KQVM_IO_READ, again) && *again != 0) {
            return kqvm_val_i64(KQVM_TYPE_INT64, -1);
        }
    } else {
        /* A connection's entry says blocking, whatever its listener: some systems give it the
         * listener's mode, others not. */
        kqvm_net_system_mode(conn);
        pal_mutex_lock(g_kqvm_net_mutex);
        handle = kqvm_net_store_locked(conn, ctx->family);
        pal_mutex_unlock(g_kqvm_net_mutex);
        if (handle == 0) {
            pal_socket_close(conn);
            handle = -1;
        }
    }
    kqvm_net_ctx_free(ctx);
    return kqvm_val_i64(KQVM_TYPE_INT64, handle);
}

/* The value of a call that could not complete, for the calls whose failure is -1. */
static kqvm_val_t kqvm_net_abort_i64(kqvm_cpu_t* cpu, void* raw, int reason, int* out_faulted) {
    (void)cpu;
    (void)reason;
    *out_faulted = 0;
    kqvm_net_ctx_free((kqvm_net_io_ctx_t*)raw);
    return kqvm_val_i64(KQVM_TYPE_INT64, -1);
}

static kqvm_val_t kqvm_net_abort_i32(kqvm_cpu_t* cpu, void* raw, int reason, int* out_faulted) {
    (void)cpu;
    (void)reason;
    *out_faulted = 0;
    kqvm_net_ctx_free((kqvm_net_io_ctx_t*)raw);
    return kqvm_val_i64(KQVM_TYPE_INT32, -1);
}

static kqvm_val_t kqvm_net_abort_bool(kqvm_cpu_t* cpu, void* raw, int reason, int* out_faulted) {
    (void)cpu;
    (void)reason;
    *out_faulted = 0;
    kqvm_net_ctx_free((kqvm_net_io_ctx_t*)raw);
    return kqvm_val_i64(KQVM_TYPE_BOOL, 0);
}

static const kqvm_io_ops_t kqvm_net_accept_ops = {kqvm_net_accept_attempt, kqvm_net_abort_i64};

static int kqvm_native_net_socket_accept(kqvm_cpu_t* cpu) {
    if (kqvm_cpu_blocking_resume(cpu, KQVM_NATIVE_ID_NET_SOCKET_ACCEPT)) {
        return 1;
    }
    kqvm_native_os_error_clear(cpu); /* the work's own cause comes with its result */
    size_t d0;
    kqvm_val_t fd_v = kqvm_native_read_stack(cpu, 0, &d0);
    int family;
    pal_socket_t fd = kqvm_net_fd_of(fd_v.as.i64, &family);
    kqvm_net_io_ctx_t* ctx = fd != PAL_SOCKET_INVALID ? kqvm_net_ctx_new() : NULL;
    if (ctx == NULL) {
        kqvm_native_write_stack(cpu, d0, kqvm_val_i64(KQVM_TYPE_INT64, -1));
        return 1;
    }
    ctx->fd = fd;
    ctx->family = family;
    kqvm_net_ctx_socket(ctx, fd_v.as.i64);
    ctx->read_first = 1;
    return kqvm_net_start(cpu, KQVM_NATIVE_ID_NET_SOCKET_ACCEPT, d0, &kqvm_net_accept_ops, ctx);
}

static kqvm_val_t kqvm_net_recv_socket_attempt(kqvm_cpu_t* cpu, void* raw, uint32_t* again,
                                               int* out_faulted) {
    kqvm_net_io_ctx_t* ctx = (kqvm_net_io_ctx_t*)raw;
    *out_faulted = 0;
    (void)cpu;
    pal_socket_t got = pal_socket_recv_socket(ctx->fd);
    if (got == PAL_SOCKET_INVALID && kqvm_net_waits(ctx, KQVM_IO_READ, again) && *again != 0) {
        return kqvm_val_i64(KQVM_TYPE_INT64, -1);
    }
    int64_t handle = got != PAL_SOCKET_INVALID ? kqvm_net_adopt(got) : -1;
    kqvm_net_ctx_free(ctx);
    return kqvm_val_i64(KQVM_TYPE_INT64, handle);
}

static const kqvm_io_ops_t kqvm_net_recv_socket_ops = {kqvm_net_recv_socket_attempt, kqvm_net_abort_i64};

/* net_socket_recv_socket(over) -> int64: a socket the peer of `over` passed, -1 on failure;
 * blocking, as accept is. */
static int kqvm_native_net_socket_recv_socket(kqvm_cpu_t* cpu) {
    if (kqvm_cpu_blocking_resume(cpu, KQVM_NATIVE_ID_NET_SOCKET_RECV_SOCKET)) {
        return 1;
    }
    kqvm_native_os_error_clear(cpu); /* the work's own cause comes with its result */
    size_t d0;
    kqvm_val_t fd_v = kqvm_native_read_stack(cpu, 0, &d0);
    pal_socket_t fd = kqvm_net_fd_of(fd_v.as.i64, NULL);
    kqvm_net_io_ctx_t* ctx = fd != PAL_SOCKET_INVALID ? kqvm_net_ctx_new() : NULL;
    if (ctx == NULL) {
        kqvm_native_write_stack(cpu, d0, kqvm_val_i64(KQVM_TYPE_INT64, -1));
        return 1;
    }
    ctx->fd = fd;
    kqvm_net_ctx_socket(ctx, fd_v.as.i64);
    ctx->nonblocking = 0;   /* waits whatever the socket's mode, as it always has */
    return kqvm_cpu_io_start(cpu, KQVM_NATIVE_ID_NET_SOCKET_RECV_SOCKET, 1, d0, fd, ctx->timeout_ms,
                             &kqvm_net_recv_socket_ops, ctx);
}

static kqvm_val_t kqvm_net_connect_attempt(kqvm_cpu_t* cpu, void* raw, uint32_t* again, int* out_faulted) {
    kqvm_net_io_ctx_t* ctx = (kqvm_net_io_ctx_t*)raw;
    *out_faulted = 0;
    (void)cpu;
    int ok;
    if (ctx->connecting) {
        ok = pal_socket_connect_finish(ctx->fd);
    } else {
        ok = pal_socket_connect(ctx->fd, ctx->family, ctx->ip, ctx->port);
        if (!ok && !ctx->nonblocking) {
            /* Under way in a socket that does not block in the system: done when it can be
             * written to. (A local socket whose listener's queue is full says EAGAIN.) */
            int kind = pal_os_error_take().kind;
            if (kind == PAL_OSERR_EINPROGRESS || kind == PAL_OSERR_EAGAIN) {
                pal_os_error_clear();
                ctx->connecting = 1;
                *again = KQVM_IO_WRITE;
                return kqvm_val_i64(KQVM_TYPE_BOOL, 0);
            }
        }
    }
    kqvm_net_ctx_free(ctx);
    return kqvm_val_i64(KQVM_TYPE_BOOL, ok ? 1 : 0);
}

static const kqvm_io_ops_t kqvm_net_connect_ops = {kqvm_net_connect_attempt, kqvm_net_abort_bool};

static int kqvm_native_net_socket_connect(kqvm_cpu_t* cpu) {
    if (kqvm_cpu_blocking_resume(cpu, KQVM_NATIVE_ID_NET_SOCKET_CONNECT)) {
        return 1;
    }
    kqvm_native_os_error_clear(cpu); /* the work's own cause comes with its result */
    size_t d0;
    kqvm_val_t fd_v = kqvm_native_read_stack(cpu, 0, &d0);
    char ip[KQVM_NET_MAX_IP_TEXT];
    uint16_t port;
    size_t drest;
    kqvm_net_read_addr_args(cpu, d0, &drest, ip, sizeof(ip), &port);
    size_t delta = d0 + drest;

    int family;
    pal_socket_t fd = kqvm_net_fd_of(fd_v.as.i64, &family);
    kqvm_net_io_ctx_t* ctx = (fd != PAL_SOCKET_INVALID) ? kqvm_net_ctx_new() : NULL;
    if (ctx == NULL) {
        kqvm_native_write_stack(cpu, delta, kqvm_val_i64(KQVM_TYPE_BOOL, 0));
        return 1;
    }
    ctx->fd = fd;
    ctx->family = family;
    ctx->port = port;
    snprintf(ctx->ip, sizeof(ctx->ip), "%s", ip);
    kqvm_net_ctx_socket(ctx, fd_v.as.i64);
    return kqvm_net_start(cpu, KQVM_NATIVE_ID_NET_SOCKET_CONNECT, delta, &kqvm_net_connect_ops, ctx);
}

/* A send over a non-blocking socket is one call: the bytes that went (0 when it would have
 * waited). Over a blocking one every byte goes before the call ends, as a blocking send
 * does: the attempt goes on from what is gone, and waits only for room. */
static kqvm_val_t kqvm_net_send_attempt(kqvm_cpu_t* cpu, void* raw, uint32_t* again, int* out_faulted) {
    kqvm_net_io_ctx_t* ctx = (kqvm_net_io_ctx_t*)raw;
    *out_faulted = 0;
    (void)cpu;
    long result;
    for (;;) {
        long sent = pal_socket_send(ctx->fd, ctx->payload + ctx->sent, (size_t)(ctx->payload_len - ctx->sent));
        if (sent < 0) {
            if (kqvm_net_waits(ctx, KQVM_IO_WRITE, again)) {
                if (*again != 0) {
                    return kqvm_val_i64(KQVM_TYPE_INT32, -1);
                }
                result = 0;
            } else {
                result = ctx->sent > 0 ? (long)ctx->sent : -1;
            }
            break;
        }
        ctx->sent += (uint32_t)sent;
        if (ctx->nonblocking || ctx->sent >= ctx->payload_len) {
            result = ctx->nonblocking ? sent : (long)ctx->sent;
            break;
        }
    }
    kqvm_net_ctx_free(ctx);
    return kqvm_val_i64(KQVM_TYPE_INT32, result);
}

/* A send that could not end: the bytes gone already, or -1. */
static kqvm_val_t kqvm_net_send_abort(kqvm_cpu_t* cpu, void* raw, int reason, int* out_faulted) {
    (void)cpu;
    (void)reason;
    *out_faulted = 0;
    kqvm_net_io_ctx_t* ctx = (kqvm_net_io_ctx_t*)raw;
    int64_t result = ctx->sent > 0 ? (int64_t)ctx->sent : -1;
    kqvm_net_ctx_free(ctx);
    return kqvm_val_i64(KQVM_TYPE_INT32, result);
}

static const kqvm_io_ops_t kqvm_net_send_ops = {kqvm_net_send_attempt, kqvm_net_send_abort};

/* The payload is COPIED out of the VM heap before another thread touches it: the actor
 * resumes only when the call ends, but its heap is not otherwise pinned, and a copy is
 * cheaper to reason about than a lifetime rule. 0 when it could not be. */
static int kqvm_net_ctx_payload(kqvm_net_io_ctx_t* ctx, const uint8_t* data, uint32_t len) {
    ctx->payload_len = len;
    if (len > 0) {
        ctx->payload = (uint8_t*)malloc(len);
        if (ctx->payload == NULL) {
            return 0;
        }
        memcpy(ctx->payload, data, len);
    }
    return 1;
}

static int kqvm_native_net_socket_send(kqvm_cpu_t* cpu) {
    if (kqvm_cpu_blocking_resume(cpu, KQVM_NATIVE_ID_NET_SOCKET_SEND)) {
        return 1;
    }
    kqvm_native_os_error_clear(cpu); /* the work's own cause comes with its result */
    size_t d0;
    kqvm_val_t fd_v = kqvm_native_read_stack(cpu, 0, &d0);
    size_t d1;
    const uint8_t* data;
    uint32_t data_len;
    if (!kqvm_net_read_bytes(cpu, d0, &d1, &data, &data_len)) {
        return 0;
    }
    size_t delta = d0 + d1;

    pal_socket_t fd = kqvm_net_fd_of(fd_v.as.i64, NULL);
    kqvm_net_io_ctx_t* ctx = (fd != PAL_SOCKET_INVALID) ? kqvm_net_ctx_new() : NULL;
    if (ctx == NULL || !kqvm_net_ctx_payload(ctx, data, data_len)) {
        kqvm_net_ctx_free(ctx);
        kqvm_native_write_stack(cpu, delta, kqvm_val_i64(KQVM_TYPE_INT32, -1));
        return 1;
    }
    ctx->fd = fd;
    kqvm_net_ctx_socket(ctx, fd_v.as.i64);
    return kqvm_net_start(cpu, KQVM_NATIVE_ID_NET_SOCKET_SEND, delta, &kqvm_net_send_ops, ctx);
}

static kqvm_val_t kqvm_net_recv_attempt(kqvm_cpu_t* cpu, void* raw, uint32_t* again, int* out_faulted) {
    kqvm_net_io_ctx_t* ctx = (kqvm_net_io_ctx_t*)raw;
    *out_faulted = 0;
    uint32_t want = (ctx->max_len > 0) ? (uint32_t)ctx->max_len : 0;
    uint8_t* buf = (want > 0) ? (uint8_t*)malloc(want) : NULL;
    long got = 0;
    if (want > 0 && buf != NULL) {
        got = ctx->peek ? pal_socket_peek(ctx->fd, buf, want) : pal_socket_recv(ctx->fd, buf, want);
    }
    /* A clean EOF is `got == 0` and is NOT a failure; only a negative return
     * is, unless it only would have waited. All three produce an empty array,
     * which is exactly why net_socket_recv_failed and net_socket_io_state
     * exist as separate calls. */
    int waits = got < 0 && kqvm_net_waits(ctx, KQVM_IO_READ, again);
    if (waits && *again != 0) {
        free(buf);
        return kqvm_val_i64(KQVM_TYPE_INT64, 0);
    }
    kqvm_net_set_recv_failed(ctx->handle, got < 0 && !waits);
    kqvm_val_t result = kqvm_net_make_bytes(cpu, buf, (got > 0) ? (uint32_t)got : 0);
    free(buf);
    kqvm_net_ctx_free(ctx);
    return result;
}

/* A receive that could not end -- its time limit passed, its socket was closed: failed, as a
 * receive whose system time limit passes fails. */
static kqvm_val_t kqvm_net_recv_abort(kqvm_cpu_t* cpu, void* raw, int reason, int* out_faulted) {
    (void)reason;
    *out_faulted = 0;
    kqvm_net_io_ctx_t* ctx = (kqvm_net_io_ctx_t*)raw;
    kqvm_net_set_recv_failed(ctx->handle, 1);
    kqvm_net_ctx_free(ctx);
    return kqvm_net_make_bytes(cpu, NULL, 0);
}

static const kqvm_io_ops_t kqvm_net_recv_ops = {kqvm_net_recv_attempt, kqvm_net_recv_abort};

/* net_socket_recv(fd, max) and net_socket_peek(fd, max) -> array<uint8>: the bytes received,
 * or, for a peek, the bytes waiting, left for the next receive. `native_id` resumes the call. */
static int kqvm_net_receive(kqvm_cpu_t* cpu, uint32_t native_id, int peek) {
    if (kqvm_cpu_blocking_resume(cpu, native_id)) {
        return 1;
    }
    kqvm_native_os_error_clear(cpu); /* the work's own cause comes with its result */
    size_t d0;
    kqvm_val_t fd_v = kqvm_native_read_stack(cpu, 0, &d0);
    size_t d1;
    kqvm_val_t max_v = kqvm_native_read_stack(cpu, d0, &d1);
    size_t delta = d0 + d1;

    pal_socket_t fd = kqvm_net_fd_of(fd_v.as.i64, NULL);
    kqvm_net_io_ctx_t* ctx = (fd != PAL_SOCKET_INVALID) ? kqvm_net_ctx_new() : NULL;
    if (ctx == NULL) {
        kqvm_net_set_recv_failed(fd_v.as.i64, 1);
        kqvm_native_write_stack(cpu, delta, kqvm_net_make_bytes(cpu, NULL, 0));
        return 1;
    }
    ctx->fd = fd;
    kqvm_net_ctx_socket(ctx, fd_v.as.i64);
    ctx->max_len = (int32_t)max_v.as.i64;
    ctx->peek = peek;
    ctx->read_first = 1;
    return kqvm_net_start(cpu, native_id, delta, &kqvm_net_recv_ops, ctx);
}

static int kqvm_native_net_socket_recv(kqvm_cpu_t* cpu) {
    return kqvm_net_receive(cpu, KQVM_NATIVE_ID_NET_SOCKET_RECV, 0);
}

static int kqvm_native_net_socket_peek(kqvm_cpu_t* cpu) {
    return kqvm_net_receive(cpu, KQVM_NATIVE_ID_NET_SOCKET_PEEK, 1);
}

static kqvm_val_t kqvm_net_sendto_attempt(kqvm_cpu_t* cpu, void* raw, uint32_t* again, int* out_faulted) {
    kqvm_net_io_ctx_t* ctx = (kqvm_net_io_ctx_t*)raw;
    *out_faulted = 0;
    (void)cpu;
    long sent = pal_socket_sendto(ctx->fd, ctx->family, ctx->ip, ctx->port, ctx->payload,
                                  (size_t)ctx->payload_len);
    if (sent < 0 && kqvm_net_waits(ctx, KQVM_IO_WRITE, again)) {
        if (*again != 0) {
            return kqvm_val_i64(KQVM_TYPE_INT32, -1);
        }
        sent = 0;
    }
    kqvm_net_ctx_free(ctx);
    return kqvm_val_i64(KQVM_TYPE_INT32, (sent < 0) ? -1 : (int64_t)sent);
}

static const kqvm_io_ops_t kqvm_net_sendto_ops = {kqvm_net_sendto_attempt, kqvm_net_abort_i32};

static int kqvm_native_net_socket_sendto(kqvm_cpu_t* cpu) {
    if (kqvm_cpu_blocking_resume(cpu, KQVM_NATIVE_ID_NET_SOCKET_SENDTO)) {
        return 1;
    }
    kqvm_native_os_error_clear(cpu); /* the work's own cause comes with its result */
    size_t d0;
    kqvm_val_t fd_v = kqvm_native_read_stack(cpu, 0, &d0);
    size_t d1;
    const uint8_t* data;
    uint32_t data_len;
    if (!kqvm_net_read_bytes(cpu, d0, &d1, &data, &data_len)) {
        return 0;
    }
    char ip[KQVM_NET_MAX_IP_TEXT];
    uint16_t port;
    size_t drest;
    kqvm_net_read_addr_args(cpu, d0 + d1, &drest, ip, sizeof(ip), &port);
    size_t delta = d0 + d1 + drest;

    int family;
    pal_socket_t fd = kqvm_net_fd_of(fd_v.as.i64, &family);
    kqvm_net_io_ctx_t* ctx = (fd != PAL_SOCKET_INVALID) ? kqvm_net_ctx_new() : NULL;
    if (ctx == NULL || !kqvm_net_ctx_payload(ctx, data, data_len)) {
        kqvm_net_ctx_free(ctx);
        kqvm_native_write_stack(cpu, delta, kqvm_val_i64(KQVM_TYPE_INT32, -1));
        return 1;
    }
    ctx->fd = fd;
    ctx->family = family;
    ctx->port = port;
    snprintf(ctx->ip, sizeof(ctx->ip), "%s", ip);
    kqvm_net_ctx_socket(ctx, fd_v.as.i64);
    return kqvm_net_start(cpu, KQVM_NATIVE_ID_NET_SOCKET_SENDTO, delta, &kqvm_net_sendto_ops, ctx);
}

static kqvm_val_t kqvm_net_recvfrom_attempt(kqvm_cpu_t* cpu, void* raw, uint32_t* again, int* out_faulted) {
    kqvm_net_io_ctx_t* ctx = (kqvm_net_io_ctx_t*)raw;
    *out_faulted = 0;
    uint32_t want = (ctx->max_len > 0) ? (uint32_t)ctx->max_len : 0;
    uint8_t* buf = (want > 0) ? (uint8_t*)malloc(want) : NULL;
    char from[KQVM_NET_MAX_IP_TEXT];
    uint16_t from_port = 0;
    from[0] = '\0';
    long got = (want > 0 && buf != NULL)
                   ? pal_socket_recvfrom(ctx->fd, buf, want, from, sizeof(from), &from_port)
                   : 0;
    uint32_t wait_for = 0;
    int waits = got < 0 && kqvm_net_would_have_waited();
    if (waits && !ctx->nonblocking) {
        wait_for = KQVM_IO_READ;
    }
    if (wait_for != 0) {
        free(buf);
        *again = wait_for;
        return kqvm_val_i64(KQVM_TYPE_INT64, 0);
    }
    pal_mutex_lock(g_kqvm_net_mutex);
    kqvm_net_slot_t* slot = kqvm_net_slot_at_locked(ctx->handle);
    if (slot != NULL) {
        slot->recv_failed = (got < 0) && !waits;
        slot->would_block = waits;
        if (got >= 0) {
            snprintf(slot->peer_ip, sizeof(slot->peer_ip), "%s", from);
            slot->peer_port = from_port;
        }
    }
    pal_mutex_unlock(g_kqvm_net_mutex);
    kqvm_val_t result = kqvm_net_make_bytes(cpu, buf, (got > 0) ? (uint32_t)got : 0);
    free(buf);
    kqvm_net_ctx_free(ctx);
    return result;
}

static const kqvm_io_ops_t kqvm_net_recvfrom_ops = {kqvm_net_recvfrom_attempt, kqvm_net_recv_abort};

static int kqvm_native_net_socket_recvfrom(kqvm_cpu_t* cpu) {
    if (kqvm_cpu_blocking_resume(cpu, KQVM_NATIVE_ID_NET_SOCKET_RECVFROM)) {
        return 1;
    }
    kqvm_native_os_error_clear(cpu); /* the work's own cause comes with its result */
    size_t d0;
    kqvm_val_t fd_v = kqvm_native_read_stack(cpu, 0, &d0);
    size_t d1;
    kqvm_val_t max_v = kqvm_native_read_stack(cpu, d0, &d1);
    size_t delta = d0 + d1;

    pal_socket_t fd = kqvm_net_fd_of(fd_v.as.i64, NULL);
    kqvm_net_io_ctx_t* ctx = (fd != PAL_SOCKET_INVALID) ? kqvm_net_ctx_new() : NULL;
    if (ctx == NULL) {
        kqvm_net_set_recv_failed(fd_v.as.i64, 1);
        kqvm_native_write_stack(cpu, delta, kqvm_net_make_bytes(cpu, NULL, 0));
        return 1;
    }
    ctx->fd = fd;
    kqvm_net_ctx_socket(ctx, fd_v.as.i64);
    ctx->max_len = (int32_t)max_v.as.i64;
    ctx->read_first = 1;
    return kqvm_net_start(cpu, KQVM_NATIVE_ID_NET_SOCKET_RECVFROM, delta, &kqvm_net_recvfrom_ops, ctx);
}

/* The resolved addresses, '\n'-joined and de-duplicated as they arrive from
 * pal_net_resolve. */
typedef struct {
    char joined[2048];
    size_t used;
} kqvm_net_resolved_t;

static void kqvm_net_resolve_add(const char* text, void* raw) {
    kqvm_net_resolved_t* r = (kqvm_net_resolved_t*)raw;
    size_t tlen = strlen(text);
    /* Duplicate check over what is already joined, line by line. */
    size_t pos = 0;
    while (pos < r->used) {
        size_t end = pos;
        while (end < r->used && r->joined[end] != '\n') {
            end++;
        }
        if (end - pos == tlen && memcmp(r->joined + pos, text, tlen) == 0) {
            return;
        }
        pos = end + 1;
    }
    if (r->used + tlen + 1 >= sizeof(r->joined)) {
        return;
    }
    if (r->used > 0) {
        r->joined[r->used++] = '\n';
    }
    memcpy(r->joined + r->used, text, tlen);
    r->used += tlen;
    r->joined[r->used] = '\0';
}

static kqvm_val_t kqvm_net_resolve_work(kqvm_cpu_t* cpu, void* raw, int* out_faulted) {
    kqvm_net_io_ctx_t* ctx = (kqvm_net_io_ctx_t*)raw;
    *out_faulted = 0;

    /* Newline-joined, DE-DUPLICATED text list -- the same array<string,0>
     * avoidance convention fs_list_dir uses, and the same dedup the
     * reference does (getaddrinfo reports one entry per socket type, so a
     * plain join repeats every address two or three times). */
    kqvm_net_resolved_t r;
    r.used = 0;
    r.joined[0] = '\0';
    pal_net_resolve(ctx->host, kqvm_net_resolve_add, &r);
    kqvm_val_t result = kqvm_net_make_string(cpu, r.joined, r.used);
    kqvm_net_ctx_free(ctx);
    return result;
}

static int kqvm_native_net_resolve(kqvm_cpu_t* cpu) {
    if (kqvm_cpu_blocking_resume(cpu, KQVM_NATIVE_ID_NET_RESOLVE)) {
        return 1;
    }
    kqvm_native_os_error_clear(cpu); /* the work's own cause comes with its result */
    size_t d0;
    kqvm_val_t host_v = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_net_io_ctx_t* ctx = kqvm_net_ctx_new();
    if (ctx == NULL) {
        kqvm_native_write_stack(cpu, d0, kqvm_net_make_string(cpu, "", 0));
        return 1;
    }
    kqvm_net_read_text(cpu, host_v.as.u64, ctx->host, sizeof(ctx->host));
    return kqvm_cpu_blocking_start(cpu, KQVM_NATIVE_ID_NET_RESOLVE, 1, d0,
                                   kqvm_net_resolve_work, ctx);
}

int kqvm_native_dispatch_net(kqvm_cpu_t* cpu, uint32_t native_id) {
    switch (native_id) {
        case KQVM_NATIVE_ID_NET_RESOLVE:              return kqvm_native_net_resolve(cpu);
        case KQVM_NATIVE_ID_NET_SOCKET_CREATE:        return kqvm_native_net_socket_create(cpu);
        case KQVM_NATIVE_ID_NET_SOCKET_BIND:          return kqvm_native_net_socket_bind(cpu);
        case KQVM_NATIVE_ID_NET_SOCKET_LISTEN:        return kqvm_native_net_socket_listen(cpu);
        case KQVM_NATIVE_ID_NET_SOCKET_ACCEPT:        return kqvm_native_net_socket_accept(cpu);
        case KQVM_NATIVE_ID_NET_SOCKET_CONNECT:       return kqvm_native_net_socket_connect(cpu);
        case KQVM_NATIVE_ID_NET_SOCKET_SEND:          return kqvm_native_net_socket_send(cpu);
        case KQVM_NATIVE_ID_NET_SOCKET_RECV:          return kqvm_native_net_socket_recv(cpu);
        case KQVM_NATIVE_ID_NET_SOCKET_SETOPT:        return kqvm_native_net_socket_setopt(cpu);
        case KQVM_NATIVE_ID_NET_SOCKET_CLOSE:         return kqvm_native_net_socket_close(cpu);
        case KQVM_NATIVE_ID_NET_SOCKET_SET_BLOCKING:  return kqvm_native_net_socket_set_blocking(cpu);
        case KQVM_NATIVE_ID_NET_SOCKET_SET_TIMEOUT:   return kqvm_native_net_socket_set_timeout(cpu);
        case KQVM_NATIVE_ID_NET_SOCKET_RECV_FAILED:   return kqvm_native_net_socket_recv_failed(cpu);
        case KQVM_NATIVE_ID_NET_SOCKET_IO_STATE:   return kqvm_native_net_socket_io_state(cpu);
        case KQVM_NATIVE_ID_NET_SOCKET_SENDTO:        return kqvm_native_net_socket_sendto(cpu);
        case KQVM_NATIVE_ID_NET_SOCKET_RECVFROM:      return kqvm_native_net_socket_recvfrom(cpu);
        case KQVM_NATIVE_ID_NET_SOCKET_RECVFROM_IP:   return kqvm_native_net_socket_recvfrom_ip(cpu);
        case KQVM_NATIVE_ID_NET_SOCKET_RECVFROM_PORT: return kqvm_native_net_socket_recvfrom_port(cpu);
        case KQVM_NATIVE_ID_NET_SOCKET_LOCAL_PORT: return kqvm_native_net_socket_local_port(cpu);
        case KQVM_NATIVE_ID_NET_SOCKET_PEER_IDENTITY: return kqvm_native_net_socket_peer_identity(cpu);
        case KQVM_NATIVE_ID_NET_SOCKET_SET_INHERITABLE: return kqvm_native_net_socket_set_inheritable(cpu);
        case KQVM_NATIVE_ID_NET_SOCKET_HANDLE_TEXT: return kqvm_native_net_socket_handle_text(cpu);
        case KQVM_NATIVE_ID_NET_SOCKET_FROM_TEXT: return kqvm_native_net_socket_from_text(cpu);
        case KQVM_NATIVE_ID_NET_SOCKET_SEND_SOCKET: return kqvm_native_net_socket_send_socket(cpu);
        case KQVM_NATIVE_ID_NET_SOCKET_RECV_SOCKET: return kqvm_native_net_socket_recv_socket(cpu);
        case KQVM_NATIVE_ID_NET_SOCKET_FAMILY: return kqvm_native_net_socket_family(cpu);
        case KQVM_NATIVE_ID_NET_SOCKET_PEEK: return kqvm_native_net_socket_peek(cpu);
        case KQVM_NATIVE_ID_NET_SOCKET_PEER_ADDR: return kqvm_native_net_socket_peer_addr(cpu);
        default: break;
    }
    cpu->fault_opcode = KQVM_OP_CALLN;
    cpu->status = KQVM_STATUS_FAULTED;
    return 0;
}

#endif /* KQVM_ENABLE_NET */
