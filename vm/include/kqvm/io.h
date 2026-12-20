/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* Socket calls that wait without a thread each: the VM's I/O reactor (core/io_reactor.c).
 *
 * A native whose call may wait on a socket gives kqvm_cpu_io_start an attempt and an abort.
 * The attempt makes the call without waiting; it says what it would wait for, if it would. The
 * abort ends the call when it cannot complete: its deadline passed, or its socket was closed
 * under it. Each frees the native's context when it gives the call's value, and only then: an
 * attempt that would wait keeps it for the next.
 *
 * Where the system has a poller (epoll, kqueue), the sockets of net.socket do not block in the
 * system, and an actor's call that would wait yields until the reactor's thread completes it.
 * Elsewhere, and for a call that waits in place (root, the deterministic mode), the call runs
 * as kqvm_cpu_blocking_start runs it. The call resumes through kqvm_cpu_blocking_resume, as
 * any blocking call. */
#ifndef KQVM_IO_H
#define KQVM_IO_H

#include <stddef.h>
#include <stdint.h>

#include "kqvm/cpu.h"
#include "kqvm/pal.h"

/* What an attempt would wait for (PAL_POLL_READ, PAL_POLL_WRITE's values). */
#define KQVM_IO_READ PAL_POLL_READ
#define KQVM_IO_WRITE PAL_POLL_WRITE

/* Why a call is aborted. */
enum { KQVM_IO_ABORT_TIMEOUT = 1, KQVM_IO_ABORT_CLOSED = 2 };

typedef struct {
    /* The call without waiting: its value, or, when it would wait, *out_again set to what for
     * (the value then ignored, the context kept). Its system call's cause is read after it. */
    kqvm_val_t (*attempt)(kqvm_cpu_t* cpu, void* ctx, uint32_t* out_again, int* out_faulted);
    /* The call's value when it cannot complete; KQVM_IO_ABORT_TIMEOUT ends as the system's
     * own time limit would (EAGAIN). */
    kqvm_val_t (*abort)(kqvm_cpu_t* cpu, void* ctx, int reason, int* out_faulted);
} kqvm_io_ops_t;

/* kqvm_cpu_blocking_start's contract, for a call on `fd` with the time limit `timeout_ms`
 * (0 or less: none). */
int kqvm_cpu_io_start(kqvm_cpu_t* cpu, uint32_t native_id, int has_reply, size_t reply_delta,
                      pal_socket_t fd, int64_t timeout_ms, const kqvm_io_ops_t* ops, void* ctx);

/* Whether this process waits on a reactor: the sockets net.socket creates are then left
 * non-blocking in the system. Starts the reactor at its first call. */
int kqvm_io_reactor_available(void);

/* `fd` is about to be closed: every call waiting on it is aborted (KQVM_IO_ABORT_CLOSED).
 * Called before the descriptor is closed. */
void kqvm_io_closing(pal_socket_t fd);

#endif /* KQVM_IO_H */
