/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* The VM's I/O reactor: one thread, one PAL poller, and a heap of deadlines, for the socket
 * calls of actors that would wait (cpu.h, kqvm_cpu_io_start).
 *
 * A call first runs its non-blocking attempt in the actor's thread. When it would wait, the
 * actor yields as for kqvm_cpu_blocking_start -- same correlation, same await state -- and its
 * job goes to the reactor: the socket armed once for the direction the attempt named, and the
 * job's deadline, if it has one, in the heap. When the socket is ready the reactor thread runs
 * the attempt again: done, it resolves the actor's reply; would wait again, it arms the socket
 * once more. When the deadline passes first, or the socket is closed under the call, the job's
 * abort gives the reply instead.
 *
 * Ownership. A job is resolved and freed by the reactor thread alone, after the events of a
 * wait are all handled: a job a deadline or a close ended can still be in the events of the
 * wait in progress, and is skipped there by its state. The registrations are removed by
 * whoever ends the job -- the reactor at a deadline, the closing thread at a close (before the
 * descriptor is closed, so that the number is not yet someone else's).
 *
 * One reactor for the process, as the socket table is one: started at the first call that
 * waits, never stopped (as the blocking calls' threads are never joined). */

#include "kqvm/io.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include "kqvm/actor.h"
#include "kqvm/determinism.h"
#include "kqvm/native.h"
#include "kqvm/opcode.h"
#include "kqvm/pal.h"
#include "runtime_internal.h"

enum {
    JOB_ARMED = 0,      /* armed in the poller, waiting for its event */
    JOB_CLOSED,         /* its socket is being closed: abort with KQVM_IO_ABORT_CLOSED */
};

typedef struct kqvm_io_job {
    struct kqvm_io_job* prev;       /* the list of live jobs, under the reactor's mutex */
    struct kqvm_io_job* next;
    struct kqvm_io_job* next_closed;
    kqvm_actor_registry_t* reg;
    uint64_t correlation_id;
    kqvm_cpu_t* cpu;
    pal_socket_t fd;
    uint32_t interest;
    uint64_t deadline_ns;           /* 0: none */
    size_t heap_index;              /* in the deadline heap, or SIZE_MAX */
    int state;
    const kqvm_io_ops_t* ops;
    void* ctx;
} kqvm_io_job_t;

typedef struct {
    pal_poller_t* poller;
    pal_mutex_t* mutex;
    kqvm_io_job_t* live;            /* every job not yet ended */
    kqvm_io_job_t* closed;          /* jobs a close ended, for the reactor to abort */
    kqvm_io_job_t** heap;           /* deadlines, earliest first */
    size_t heap_len, heap_cap;
} kqvm_io_reactor_t;

static kqvm_io_reactor_t g_reactor;
/* The reactor's state: 0 not tried, 2 starting, 1 running, -1 none here. Read and changed
 * without a lock: acquiring loads, a releasing store and a compare-and-swap where the compiler
 * has __atomic_*; under MSVC (which has none) its interlocked intrinsics, which order on x64
 * and ARM64 alike. */
#if defined(_MSC_VER)
#include <intrin.h>
static volatile long g_reactor_state;
static int reactor_state_load(void) {
    return (int)_InterlockedCompareExchange(&g_reactor_state, 0, 0);
}
static int reactor_state_cas(int expected, int desired) {
    return _InterlockedCompareExchange(&g_reactor_state, desired, expected) == expected;
}
static void reactor_state_store(int state) {
    (void)_InterlockedExchange(&g_reactor_state, state);
}
#else
static int g_reactor_state;
static int reactor_state_load(void) {
    return __atomic_load_n(&g_reactor_state, __ATOMIC_ACQUIRE);
}
static int reactor_state_cas(int expected, int desired) {
    return __atomic_compare_exchange_n(&g_reactor_state, &expected, desired, 0, __ATOMIC_ACQ_REL,
                                       __ATOMIC_ACQUIRE);
}
static void reactor_state_store(int state) {
    __atomic_store_n(&g_reactor_state, state, __ATOMIC_RELEASE);
}
#endif

/* ---- The deadline heap (under the mutex) ---- */

static void heap_swap(size_t a, size_t b) {
    kqvm_io_job_t* t = g_reactor.heap[a];
    g_reactor.heap[a] = g_reactor.heap[b];
    g_reactor.heap[b] = t;
    g_reactor.heap[a]->heap_index = a;
    g_reactor.heap[b]->heap_index = b;
}

static void heap_up(size_t i) {
    while (i > 0) {
        size_t parent = (i - 1) / 2;
        if (g_reactor.heap[parent]->deadline_ns <= g_reactor.heap[i]->deadline_ns) {
            break;
        }
        heap_swap(i, parent);
        i = parent;
    }
}

static void heap_down(size_t i) {
    for (;;) {
        size_t l = 2 * i + 1, r = l + 1, m = i;
        if (l < g_reactor.heap_len && g_reactor.heap[l]->deadline_ns < g_reactor.heap[m]->deadline_ns) {
            m = l;
        }
        if (r < g_reactor.heap_len && g_reactor.heap[r]->deadline_ns < g_reactor.heap[m]->deadline_ns) {
            m = r;
        }
        if (m == i) {
            return;
        }
        heap_swap(i, m);
        i = m;
    }
}

static int heap_push(kqvm_io_job_t* job) {
    if (g_reactor.heap_len == g_reactor.heap_cap) {
        size_t cap = g_reactor.heap_cap ? g_reactor.heap_cap * 2 : 64;
        kqvm_io_job_t** grown = (kqvm_io_job_t**)realloc(g_reactor.heap, cap * sizeof(*grown));
        if (grown == NULL) {
            return 0;
        }
        g_reactor.heap = grown;
        g_reactor.heap_cap = cap;
    }
    job->heap_index = g_reactor.heap_len;
    g_reactor.heap[g_reactor.heap_len++] = job;
    heap_up(job->heap_index);
    return 1;
}

static void heap_remove(kqvm_io_job_t* job) {
    size_t i = job->heap_index;
    if (i == SIZE_MAX) {
        return;
    }
    job->heap_index = SIZE_MAX;
    size_t last = --g_reactor.heap_len;
    if (i != last) {
        g_reactor.heap[i] = g_reactor.heap[last];
        g_reactor.heap[i]->heap_index = i;
        heap_down(i);
        heap_up(i);
    }
}

/* ---- The live list (under the mutex) ---- */

static void live_link(kqvm_io_job_t* job) {
    job->prev = NULL;
    job->next = g_reactor.live;
    if (g_reactor.live != NULL) {
        g_reactor.live->prev = job;
    }
    g_reactor.live = job;
}

static void live_unlink(kqvm_io_job_t* job) {
    if (job->prev != NULL) {
        job->prev->next = job->next;
    } else {
        g_reactor.live = job->next;
    }
    if (job->next != NULL) {
        job->next->prev = job->prev;
    }
    job->prev = job->next = NULL;
}

/* ---- Ending a job (the reactor thread) ---- */

static void job_resolve(kqvm_io_job_t* job, kqvm_val_t value, int faulted, pal_os_error_t cause) {
    if (faulted) {
        kqvm_actor_registry_fail_reply(job->reg, job->correlation_id);
    } else {
        kqvm_actor_registry_resolve_native_reply(job->reg, job->correlation_id, value, cause.kind, cause.code);
    }
    free(job);
    kqvm_background_work_add(-1);
}

static void job_abort(kqvm_io_job_t* job, int reason) {
    int faulted = 0;
    pal_os_error_t cause;
    cause.kind = reason == KQVM_IO_ABORT_TIMEOUT ? PAL_OSERR_EAGAIN : PAL_OSERR_NONE;
    cause.code = reason == KQVM_IO_ABORT_TIMEOUT ? EAGAIN : 0;
    kqvm_val_t value = job->ops->abort(job->cpu, job->ctx, reason, &faulted);
    job_resolve(job, value, faulted, cause);
}

/* The socket of `job` is ready: its attempt again. */
static void job_ready(kqvm_io_job_t* job) {
    pal_mutex_lock(g_reactor.mutex);
    int armed = job->state == JOB_ARMED;
    pal_mutex_unlock(g_reactor.mutex);
    if (!armed) {
        return;                                     /* a close ended it: aborted below */
    }
    int faulted = 0;
    uint32_t again = 0;
    pal_os_error_clear();
    kqvm_val_t value = job->ops->attempt(job->cpu, job->ctx, &again, &faulted);
    pal_os_error_t cause = pal_os_error_take();
    pal_mutex_lock(g_reactor.mutex);
    if (again != 0 && !faulted && job->state == JOB_ARMED) {
        job->interest = again;
        /* Armed under the lock: a close takes it, removes the registration, then closes. */
        int ok = pal_poller_add(g_reactor.poller, job->fd, again, job);
        pal_mutex_unlock(g_reactor.mutex);
        if (ok) {
            return;
        }
        pal_mutex_lock(g_reactor.mutex);
        cause = pal_os_error_take();
    }
    if (job->state != JOB_ARMED) {
        pal_mutex_unlock(g_reactor.mutex);
        return;                                     /* a close ended it meanwhile */
    }
    live_unlink(job);
    heap_remove(job);
    pal_mutex_unlock(g_reactor.mutex);
    if (again != 0 && !faulted) {
        job_abort(job, KQVM_IO_ABORT_CLOSED);       /* it could not be armed again */
        return;
    }
    job_resolve(job, value, faulted, cause);
}

static void reactor_main(void* arg) {
    (void)arg;
    pal_poll_event_t events[128];
    for (;;) {
        pal_mutex_lock(g_reactor.mutex);
        int64_t timeout_ms = -1;
        if (g_reactor.heap_len > 0) {
            uint64_t now = pal_time_monotonic_ns();
            uint64_t due = g_reactor.heap[0]->deadline_ns;
            timeout_ms = due <= now ? 0 : (int64_t)((due - now + 999999u) / 1000000u);
        }
        int pending_closes = g_reactor.closed != NULL;
        pal_mutex_unlock(g_reactor.mutex);
        int n = pal_poller_wait(g_reactor.poller, events, 128, pending_closes ? 0 : timeout_ms);
        for (int i = 0; i < n; ++i) {
            job_ready((kqvm_io_job_t*)events[i].token);
        }

        /* Then what a close or a deadline ended, now that no event of this wait names it. */
        pal_mutex_lock(g_reactor.mutex);
        kqvm_io_job_t* closed = g_reactor.closed;
        g_reactor.closed = NULL;
        kqvm_io_job_t* expired = NULL;
        uint64_t now = pal_time_monotonic_ns();
        while (g_reactor.heap_len > 0 && g_reactor.heap[0]->deadline_ns <= now) {
            kqvm_io_job_t* job = g_reactor.heap[0];
            heap_remove(job);
            live_unlink(job);
            (void)pal_poller_remove(g_reactor.poller, job->fd);
            job->next_closed = expired;
            expired = job;
        }
        pal_mutex_unlock(g_reactor.mutex);
        while (closed != NULL) {
            kqvm_io_job_t* next = closed->next_closed;
            job_abort(closed, KQVM_IO_ABORT_CLOSED);
            closed = next;
        }
        while (expired != NULL) {
            kqvm_io_job_t* next = expired->next_closed;
            job_abort(expired, KQVM_IO_ABORT_TIMEOUT);
            expired = next;
        }
    }
}

/* ---- Starting it ---- */

int kqvm_io_reactor_available(void) {
    int state = reactor_state_load();
    if (state == 0 && reactor_state_cas(0, 2)) {
        /* This thread starts it; the others wait the few calls it takes. KQVM_NO_IO_REACTOR
         * runs the process as a system without a poller does (each wait in a thread of its own),
         * for the tests of that path on a system that has one. */
        state = -1;
        g_reactor.poller = getenv("KQVM_NO_IO_REACTOR") == NULL ? pal_poller_open() : NULL;
        g_reactor.mutex = g_reactor.poller != NULL ? pal_mutex_create() : NULL;
        if (g_reactor.mutex != NULL && pal_thread_create_detached(reactor_main, NULL)) {
            state = 1;
        } else if (g_reactor.poller != NULL) {
            if (g_reactor.mutex != NULL) {
                pal_mutex_destroy(g_reactor.mutex);
                g_reactor.mutex = NULL;
            }
            pal_poller_close(g_reactor.poller);
            g_reactor.poller = NULL;
        }
        reactor_state_store(state);
        return state > 0;
    }
    while ((state = reactor_state_load()) == 2) {
        pal_sleep_ms(1);
    }
    return state > 0;
}

/* ---- Handing a call to it ---- */

/* `job` waits for `interest` on its socket: linked, its deadline in the heap, the socket armed.
 * 0 when it could not be (the job is then untouched and unlinked). */
static int reactor_submit(kqvm_io_job_t* job) {
    pal_mutex_lock(g_reactor.mutex);
    job->state = JOB_ARMED;
    job->heap_index = SIZE_MAX;
    live_link(job);
    int earliest = 0;
    if (job->deadline_ns != 0) {
        if (!heap_push(job)) {
            live_unlink(job);
            pal_mutex_unlock(g_reactor.mutex);
            return 0;
        }
        earliest = job->heap_index == 0;
    }
    if (!pal_poller_add(g_reactor.poller, job->fd, job->interest, job)) {
        heap_remove(job);
        live_unlink(job);
        pal_mutex_unlock(g_reactor.mutex);
        return 0;
    }
    pal_mutex_unlock(g_reactor.mutex);
    if (earliest) {
        pal_poller_wake(g_reactor.poller);          /* its wait may end later than this deadline */
    }
    return 1;
}

void kqvm_io_closing(pal_socket_t fd) {
    if (reactor_state_load() <= 0) {
        return;
    }
    int any = 0;
    pal_mutex_lock(g_reactor.mutex);
    kqvm_io_job_t* job = g_reactor.live;
    while (job != NULL) {
        kqvm_io_job_t* next = job->next;
        if (job->fd == fd) {
            live_unlink(job);
            heap_remove(job);
            job->state = JOB_CLOSED;
            job->next_closed = g_reactor.closed;
            g_reactor.closed = job;
            any = 1;
        }
        job = next;
    }
    if (any) {
        (void)pal_poller_remove(g_reactor.poller, fd);
    }
    pal_mutex_unlock(g_reactor.mutex);
    if (any) {
        pal_poller_wake(g_reactor.poller);
    }
}

/* ---- The call, where it cannot wait on the reactor ---- */

typedef struct {
    const kqvm_io_ops_t* ops;
    void* ctx;
    pal_socket_t fd;
    uint32_t interest;      /* what the first attempt would have waited for; 0: none yet */
    int64_t timeout_ms;
} kqvm_io_wait_t;

/* In place, on a blocking call's thread, or under the deterministic mode: the attempt, and a
 * wait on the one socket between two. A socket left blocking in the system (no reactor on
 * this system) does its waiting inside the attempt itself. */
static kqvm_val_t io_wait_work(kqvm_cpu_t* cpu, void* raw, int* out_faulted) {
    kqvm_io_wait_t w = *(kqvm_io_wait_t*)raw;
    free(raw);
    uint64_t deadline = w.timeout_ms > 0 ? pal_time_monotonic_ns() + (uint64_t)w.timeout_ms * 1000000u : 0;
    uint32_t again = w.interest;
    for (;;) {
        if (again != 0) {
            int64_t left = -1;
            if (deadline != 0) {
                uint64_t now = pal_time_monotonic_ns();
                left = now >= deadline ? 0 : (int64_t)((deadline - now + 999999u) / 1000000u);
            }
            int rc = left == 0 ? 0 : pal_socket_wait(w.fd, (again & KQVM_IO_WRITE) != 0, left);
            if (rc == 0) {
                kqvm_val_t value = w.ops->abort(cpu, w.ctx, KQVM_IO_ABORT_TIMEOUT, out_faulted);
                pal_os_error_clear();
                errno = EAGAIN;                     /* the cause SO_RCVTIMEO leaves */
                return value;
            }
        }
        again = 0;
        pal_os_error_clear();
        kqvm_val_t value = w.ops->attempt(cpu, w.ctx, &again, out_faulted);
        if (again == 0 || *out_faulted) {
            return value;
        }
    }
}

/* ---- The entry point ---- */

static int io_fault(kqvm_cpu_t* cpu) {
    cpu->fault_opcode = KQVM_OP_CALLN;
    cpu->status = KQVM_STATUS_FAULTED;
    return 0;
}

int kqvm_cpu_io_start(kqvm_cpu_t* cpu, uint32_t native_id, int has_reply, size_t reply_delta,
                      pal_socket_t fd, int64_t timeout_ms, const kqvm_io_ops_t* ops, void* ctx) {
    int reactor = kqvm_io_reactor_available();
    int on_reactor = reactor && !kqvm_det_on() && cpu->actor_registry != NULL &&
                     !kqvm_cpu_waits_in_place(cpu) &&
                     kqvm_actor_registry_has_concurrent_scheduler(cpu->actor_registry);
    uint32_t again = 0;
    if (reactor) {
        /* The socket does not block in the system: the attempt first, here -- most calls
         * find their bytes waiting, or room to write, and end without any wait. */
        int faulted = 0;
        kqvm_native_os_error_begin(cpu);
        kqvm_val_t value = ops->attempt(cpu, ctx, &again, &faulted);
        if (again == 0 || faulted) {
            kqvm_native_os_error_capture(cpu);
            if (faulted) {
                return io_fault(cpu);
            }
            if (has_reply) {
                kqvm_native_write_stack(cpu, reply_delta, value);
            }
            return 1;
        }
        pal_os_error_clear();                       /* only would have waited: no cause */
    }
    if (!on_reactor) {
        kqvm_io_wait_t* w = (kqvm_io_wait_t*)malloc(sizeof(*w));
        if (w == NULL) {
            int faulted = 0;
            (void)ops->abort(cpu, ctx, KQVM_IO_ABORT_CLOSED, &faulted);
            return io_fault(cpu);
        }
        w->ops = ops;
        w->ctx = ctx;
        w->fd = fd;
        w->interest = again;
        w->timeout_ms = timeout_ms;
        return kqvm_cpu_blocking_start(cpu, native_id, has_reply, reply_delta, io_wait_work, w);
    }

    kqvm_actor_t* self = cpu->self_actor;
    uint64_t corr = kqvm_actor_registry_new_correlation_id(cpu->actor_registry);
    kqvm_io_job_t* job = corr != 0 ? (kqvm_io_job_t*)calloc(1, sizeof(*job)) : NULL;
    if (job == NULL) {
        int faulted = 0;
        (void)ops->abort(cpu, ctx, KQVM_IO_ABORT_CLOSED, &faulted);
        return io_fault(cpu);
    }
    job->reg = cpu->actor_registry;
    job->correlation_id = corr;
    job->cpu = cpu;
    job->fd = fd;
    job->interest = again;
    job->deadline_ns = timeout_ms > 0 ? pal_time_monotonic_ns() + (uint64_t)timeout_ms * 1000000u : 0;
    job->ops = ops;
    job->ctx = ctx;

    /* Set before the job is armed: the reactor may resolve it at once, on its thread. */
    self->await_active = 1;
    self->await_native_id = native_id;
    self->await_reply_delta = has_reply ? reply_delta : KQVM_BLOCKING_NO_REPLY;
    kqvm_background_work_add(1);
    if (!reactor_submit(job)) {
        kqvm_background_work_add(-1);
        self->await_active = 0;
        free(job);
        int faulted = 0;
        (void)ops->abort(cpu, ctx, KQVM_IO_ABORT_CLOSED, &faulted);
        return io_fault(cpu);
    }
    kqvm_val_t value;
    int faulted;
    if (kqvm_actor_registry_register_native_waiter(cpu->actor_registry, corr, self, &value, &faulted)) {
        self->await_active = 0;                     /* resolved already: no yield */
        if (faulted) {
            return io_fault(cpu);
        }
        if (has_reply) {
            kqvm_native_write_stack(cpu, reply_delta, value);
        }
        return 1;
    }
    kqvm_cpu_request_yield(cpu, corr);
    return 1;
}
