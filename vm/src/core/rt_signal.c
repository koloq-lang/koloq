/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* The `os.signal` module's manager, the supervised restarts, the reentrant native -> Koloq call, and the dynamic-library family.
 * Part of the runtime (runtime.c and the rt_*.c beside it); what the parts share is in
 * runtime_internal.h. */
#include "kqvm/determinism.h"
#include "kqvm/cpu.h"
#include "kqvm/profile.h"

#include <math.h>
#include <stdarg.h>
#include <stdint.h> /* INT64_MIN, for kqvm_int_binop's own DIV/MOD guard */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "kqvm/actor.h"
#include "kqvm/frozen.h"
#include "kqvm/gc.h"
#include "kqvm/compact.h"
#include "kqvm/debug.h"
#include "kqvm/dynlib.h"
#include "kqvm/native.h"
#include "kqvm/actor_glue.h"
#include "kqvm/opcode.h"
#include "kqvm/pal.h"
#include "runtime_internal.h"

/* ---- `os.signal` module ---------------------------------------------------
 * Module-global (not registry-linked like kqvm_timer_manager_t -- nothing
 * else in the actor runtime needs to REACH this, unlike timers, which
 * ACTOR_SCHEDULE_TIMER's own opcode handlers call into directly): a
 * dedicated background thread reads a self-pipe (PAL owns the actual
 * signal handler and the pipe itself, see pal.h's own doc comment) and,
 * for whichever OS signal fired, posts on_os_signal(sig) to the currently-
 * registered target actor's mailbox via kqvm_actor_mailbox_post_and_
 * schedule -- the SAME primitive kqvm_timer_deliver_fire already uses
 * from ITS OWN background thread, the closest existing analog (a
 * foreign-thread callback posting a synthetic message with no compiled
 * call site).
 */
#define KQVM_SIGNAL_TARGET_TABLE_SIZE 64 /* generous -- covers every real POSIX signal number pal_signal_os_number ever returns */

typedef struct {
    int active;
    uint64_t actor_id;
    int32_t sig_value; /* the Koloq Signal enum's own value -- posted as on_os_signal's argument, NOT the OS signum */
    /* os.signal.interrupt: the signal sets interrupt_pending on a CPU instead of posting a
     * message -- the actor `actor_id` names (its own CPU), or `root_cpu`, the program's root,
     * which is no actor and lives as long as the run (actor_id 0 then). */
    int interrupt;
    kqvm_cpu_t* root_cpu;
} kqvm_signal_target_t;

typedef struct {
    kqvm_actor_registry_t* registry;
    pal_mutex_t* mutex; /* protects targets[] -- read by the delivery thread, written by notify/reset/ignore */
    kqvm_signal_target_t targets[KQVM_SIGNAL_TARGET_TABLE_SIZE]; /* indexed by OS signum */
    uint8_t flush_on_kill[KQVM_SIGNAL_TARGET_TABLE_SIZE];    /* kqvm_signal_manager_flush_on_kill */
    pal_thread_t* thread;
    int stopped; /* under the mutex: kqvm_signal_manager_stop ran -- nothing is delivered any more */
} kqvm_signal_manager_t;

static kqvm_signal_manager_t g_kqvm_signal_manager;
static int g_kqvm_signal_manager_ready = 0;

/* Signal.SIGKILL/SIGSTOP (not interceptable/maskable, per POSIX) and
 * Signal.SIGUSR1 (reserved by THIS runtime's own fault-escalation
 * mechanism, vm/dev 16.7's onError/fatal-crash handling -- letting a
 * Koloq program install its own handler for it, or raise() it and
 * trigger that mechanism unexpectedly, would be a real hazard). The same
 * reserved set is applied uniformly by all
 * four operations below, `raise` included.
 */
static int kqvm_signal_value_is_reserved(int32_t sig_value) {
    return sig_value == 9 || sig_value == 19 || sig_value == 10;
}

/* Delivery-thread body: blocks on the self-pipe, and for each signal that
 * fires, posts on_os_signal(sig) to whichever actor is CURRENTLY registered
 * for it (read fresh under the mutex every time -- a later notify() for
 * the same signal correctly replaces the earlier target for every
 * subsequent delivery: one target per signal number, one shared
 * delivery path for all of them). A target with no live actor, or no
 * `on_os_signal` method (must be `virtual`, per os/signal/signal.kq's own contract --
 * kqvm_actor_lifecycle_target's own by-name vtable lookup), is a silent
 * no-op, identical to a fired timer with no onTimer method.
 */
static void kqvm_signal_manager_run(void* arg) {
    kqvm_signal_manager_t* sm = (kqvm_signal_manager_t*)arg;
    for (;;) {
        uint8_t os_signum;
        if (!pal_signal_pipe_read(&os_signum)) {
            break; /* self-pipe closed -- kqvm_signal_manager_destroy is shutting down */
        }
        if (os_signum >= KQVM_SIGNAL_TARGET_TABLE_SIZE) {
            continue;
        }
        pal_mutex_lock(sm->mutex);
        if (sm->targets[os_signum].active && sm->targets[os_signum].interrupt) {
            /* os.signal.interrupt: the flag the interpreter reads at a call or a backward jump,
             * set under the mutex so that a reset after it clears it for good */
            kqvm_cpu_t* target_cpu = sm->targets[os_signum].root_cpu;
            if (target_cpu == NULL) {
                kqvm_actor_t* a = kqvm_actor_lookup(sm->registry, sm->targets[os_signum].actor_id);
                target_cpu = a != NULL ? &a->cpu : NULL;
            }
            if (target_cpu != NULL) {
                KQVM_FLAG_STORE(&target_cpu->interrupt_pending, 1);
            }
            pal_mutex_unlock(sm->mutex);
            continue;
        }
        int active = sm->targets[os_signum].active;
        uint64_t actor_id = sm->targets[os_signum].actor_id;
        int32_t sig_value = sm->targets[os_signum].sig_value;
        int flush = sm->flush_on_kill[os_signum];
        pal_mutex_unlock(sm->mutex);
        if (!active && flush) {
            /* The default action, once the buffered output is out. */
            fflush(stdout);
            fflush(stderr);
            pal_signal_restore_default(os_signum);
            pal_signal_raise_self(os_signum);
            continue;
        }
        if (!active) {
            continue;
        }

        kqvm_actor_t* actor = kqvm_actor_lookup(sm->registry, actor_id);
        if (actor == NULL) {
            continue;
        }
        /* Under its mailbox_mutex, like a timer's: a stopped actor's heap is given back. */
        pal_mutex_lock(actor->mailbox_mutex);
        int found = 0;
        uint64_t target = 0;
        if (actor->vm != NULL) {
            /* found when it was made: its VM's tables are its own thread's (kqvm_actor_t.os_signal_target) */
            target = actor->os_signal_target;
            found = !actor->heap_released && target != KQVM_ACTOR_NO_HOOK;
        } else if (!actor->heap_released) {
            /* 0 while a restart makes its instance again (kqvm_actor_fresh_instance): nothing to read */
            uint64_t vtable_addr = actor->instance_addr != 0
                ? kqvm_val_decode(KQVM_TYPE_UINT64, actor->mem.buf + actor->instance_addr).as.u64 : 0;
            found = kqvm_actor_hook_target(actor, vtable_addr,
                                               "on_os_signal", &target);
        }
        pal_mutex_unlock(actor->mailbox_mutex);
        if (!found) {
            continue;
        }
        kqvm_val_t sig_arg = kqvm_val_i64(KQVM_TYPE_INT32, sig_value);
        kqvm_actor_mailbox_post_and_schedule(kqvm_actor_dispatch_scheduler(sm->registry, actor), actor, target,
                                             &sig_arg, 1, KQVM_ACTOR_NO_SENDER, KQVM_ACTOR_MSG_CALL, 0, 0, 0);
    }
}

void kqvm_signal_manager_init(kqvm_actor_registry_t* reg) {
    if (g_kqvm_signal_manager_ready) {
        return;
    }
    memset(&g_kqvm_signal_manager, 0, sizeof(g_kqvm_signal_manager));
    g_kqvm_signal_manager.registry = reg;
    g_kqvm_signal_manager.mutex = pal_mutex_create();
    if (!pal_signal_pipe_open()) {
        /* No self-pipe -- every notify() below fails closed (returns
         * false), the "unavailable on this
         * platform" answer; reset/ignore/raise don't need the pipe at
         * all and keep working regardless.
         */
        return;
    }
    g_kqvm_signal_manager.thread = pal_thread_create(kqvm_signal_manager_run, &g_kqvm_signal_manager);
    g_kqvm_signal_manager_ready = (g_kqvm_signal_manager.thread != NULL);
}

/* Whether a signal armed now would be delivered: not once kqvm_signal_manager_stop ran. */
static int kqvm_signal_manager_delivers(void) {
    pal_mutex_lock(g_kqvm_signal_manager.mutex);
    int delivers = !g_kqvm_signal_manager.stopped;
    pal_mutex_unlock(g_kqvm_signal_manager.mutex);
    return delivers;
}

void kqvm_signal_manager_stop(void) {
    if (!g_kqvm_signal_manager_ready) {
        return;
    }
    pal_mutex_lock(g_kqvm_signal_manager.mutex);
    int first = !g_kqvm_signal_manager.stopped;
    g_kqvm_signal_manager.stopped = 1;
    pal_mutex_unlock(g_kqvm_signal_manager.mutex);
    if (!first) {
        return;
    }
    /* Restore every signal this module ever installed a handler for to
     * its OS default BEFORE tearing anything else down -- a stray
     * handler must never fire pointing at an already-closed pipe/freed
     * thread.
     */
    for (int i = 0; i < KQVM_SIGNAL_TARGET_TABLE_SIZE; i++) {
        if (g_kqvm_signal_manager.targets[i].active || g_kqvm_signal_manager.flush_on_kill[i]) {
            pal_signal_restore_default(i);
        }
    }
    /* Two-phase shutdown -- see pal_signal_pipe_shutdown_write's own doc
     * comment (pal.h) for why: closing only the write end unblocks the
     * delivery thread's own in-flight pal_signal_pipe_read (EOF, returns
     * 0) WITHOUT racing it on the read-fd variable that call is still
     * using; only pal_signal_pipe_close (the read end) after the thread
     * has fully exited is safe. A TSan run of this exact file caught the
     * one-phase version (both ends closed together, before the join)
     * racing the delivery thread's own read() the very first time this
     * file ran under it.
     */
    pal_signal_pipe_shutdown_write();
    if (g_kqvm_signal_manager.thread != NULL) {
        pal_thread_join(g_kqvm_signal_manager.thread);
        g_kqvm_signal_manager.thread = NULL;
    }
}

void kqvm_signal_manager_destroy(void) {
    if (!g_kqvm_signal_manager_ready) {
        return;
    }
    kqvm_signal_manager_stop();
    pal_signal_pipe_close();
    pal_mutex_destroy(g_kqvm_signal_manager.mutex);
    memset(&g_kqvm_signal_manager, 0, sizeof(g_kqvm_signal_manager));
    g_kqvm_signal_manager_ready = 0;
}

void kqvm_signal_manager_flush_on_kill(void) {
    if (!g_kqvm_signal_manager_ready) {
        return;
    }
    const int32_t kills[2] = {2, 15}; /* Signal.SIGINT, Signal.SIGTERM */
    for (int i = 0; i < 2; i++) {
        int os_signum = pal_signal_os_number(kills[i]);
        if (os_signum < 0 || os_signum >= KQVM_SIGNAL_TARGET_TABLE_SIZE) {
            continue;
        }
        if (pal_signal_install_unless_ignored(os_signum)) {
            pal_mutex_lock(g_kqvm_signal_manager.mutex);
            g_kqvm_signal_manager.flush_on_kill[os_signum] = 1;
            pal_mutex_unlock(g_kqvm_signal_manager.mutex);
        }
    }
}

/* Under the mutex: the target of `os_signum` given up -- an interruption armed for it and
 * not raised yet is dropped (os.signal.reset after the interrupted call: a Ctrl-C at koloq-repl's
 * prompt must not interrupt the next entry). */
static void kqvm_signal_target_clear(int os_signum) {
    kqvm_signal_target_t* t = &g_kqvm_signal_manager.targets[os_signum];
    if (t->active && t->interrupt) {
        kqvm_cpu_t* target_cpu = t->root_cpu;
        if (target_cpu == NULL) {
            kqvm_actor_t* a = kqvm_actor_lookup(g_kqvm_signal_manager.registry, t->actor_id);
            target_cpu = a != NULL ? &a->cpu : NULL;
        }
        if (target_cpu != NULL) {
            KQVM_FLAG_STORE(&target_cpu->interrupt_pending, 0);
        }
    }
    t->active = 0;
    t->interrupt = 0;
    t->root_cpu = NULL;
}

/* os.signal.interrupt: on `sig_value`, the code `cpu` runs raises
 * os.signal.InterruptedException at its next call or taken backward jump. `cpu` is an actor's
 * (kept by its id, looked up at delivery) or the root's (kept by address: it lives as long
 * as the run). Replaces any earlier target of the signal, a notify's included. */
int kqvm_signal_manager_interrupt(int32_t sig_value, kqvm_cpu_t* cpu) {
    if (!g_kqvm_signal_manager_ready || cpu == NULL || kqvm_signal_value_is_reserved(sig_value) ||
        !kqvm_signal_manager_delivers()) {
        return 0;
    }
    int os_signum = pal_signal_os_number(sig_value);
    if (os_signum < 0 || os_signum >= KQVM_SIGNAL_TARGET_TABLE_SIZE) {
        return 0;
    }
    if (!pal_signal_install(os_signum)) {
        return 0;
    }
    pal_mutex_lock(g_kqvm_signal_manager.mutex);
    kqvm_signal_target_clear(os_signum);
    g_kqvm_signal_manager.targets[os_signum].active = 1;
    g_kqvm_signal_manager.targets[os_signum].interrupt = 1;
    g_kqvm_signal_manager.targets[os_signum].sig_value = sig_value;
    g_kqvm_signal_manager.targets[os_signum].actor_id = cpu->self_actor != NULL ? cpu->self_actor->id : KQVM_ACTOR_ROOT_ID;
    g_kqvm_signal_manager.targets[os_signum].root_cpu = cpu->self_actor != NULL ? NULL : cpu;
    pal_mutex_unlock(g_kqvm_signal_manager.mutex);
    return 1;
}

int kqvm_signal_manager_notify(int32_t sig_value, uint64_t actor_id) {
    if (!g_kqvm_signal_manager_ready || kqvm_signal_value_is_reserved(sig_value) || !kqvm_signal_manager_delivers()) {
        return 0;
    }
    int os_signum = pal_signal_os_number(sig_value);
    if (os_signum < 0 || os_signum >= KQVM_SIGNAL_TARGET_TABLE_SIZE) {
        return 0;
    }
    if (kqvm_actor_lookup(g_kqvm_signal_manager.registry, actor_id) == NULL) {
        return 0;
    }
    if (!pal_signal_install(os_signum)) {
        return 0;
    }
    pal_mutex_lock(g_kqvm_signal_manager.mutex);
    g_kqvm_signal_manager.targets[os_signum].active = 1;
    g_kqvm_signal_manager.targets[os_signum].actor_id = actor_id;
    g_kqvm_signal_manager.targets[os_signum].sig_value = sig_value;
    g_kqvm_signal_manager.targets[os_signum].interrupt = 0;
    g_kqvm_signal_manager.targets[os_signum].root_cpu = NULL;
    pal_mutex_unlock(g_kqvm_signal_manager.mutex);
    return 1;
}

int kqvm_signal_manager_reset(int32_t sig_value) {
    if (kqvm_signal_value_is_reserved(sig_value)) {
        return 0;
    }
    int os_signum = pal_signal_os_number(sig_value);
    if (os_signum < 0) {
        return 0;
    }
    if (!pal_signal_restore_default(os_signum)) {
        return 0;
    }
    if (g_kqvm_signal_manager_ready && os_signum < KQVM_SIGNAL_TARGET_TABLE_SIZE) {
        pal_mutex_lock(g_kqvm_signal_manager.mutex);
        kqvm_signal_target_clear(os_signum);
        g_kqvm_signal_manager.flush_on_kill[os_signum] = 0;
        pal_mutex_unlock(g_kqvm_signal_manager.mutex);
    }
    return 1;
}

int kqvm_signal_manager_ignore(int32_t sig_value) {
    if (kqvm_signal_value_is_reserved(sig_value)) {
        return 0;
    }
    int os_signum = pal_signal_os_number(sig_value);
    if (os_signum < 0) {
        return 0;
    }
    if (!pal_signal_set_ignore(os_signum)) {
        return 0;
    }
    if (g_kqvm_signal_manager_ready && os_signum < KQVM_SIGNAL_TARGET_TABLE_SIZE) {
        pal_mutex_lock(g_kqvm_signal_manager.mutex);
        kqvm_signal_target_clear(os_signum);
        g_kqvm_signal_manager.flush_on_kill[os_signum] = 0;
        pal_mutex_unlock(g_kqvm_signal_manager.mutex);
    }
    return 1;
}

int kqvm_signal_manager_raise(int32_t sig_value) {
    if (kqvm_signal_value_is_reserved(sig_value)) {
        return 0;
    }
    int os_signum = pal_signal_os_number(sig_value);
    if (os_signum < 0) {
        return 0;
    }
    return pal_signal_raise_self(os_signum);
}

/* ---- Deferred/backoff supervised restarts (vm/dev 16.6) --------------------
 * See kqvm_restart_scheduler_t's own doc comment (actor.h) for why this
 * exists and why it deliberately mirrors kqvm_timer_manager_t's own
 * architecture (min-heap + background thread + condvar wake) rather
 * than a different shape -- structurally the same "run something once,
 * at a future deadline, without blocking a worker" problem, just firing
 * a fixed restart-completion instead of posting to a mailbox, and with
 * no periodic/cancel/name-interning machinery to carry (a deferred
 * restart is always one-shot, never cancelled once armed, and has no
 * name at all) -- a smaller heap, not a smaller architecture.
 */
static int kqvm_restart_less(const kqvm_restart_entry_t* a, const kqvm_restart_entry_t* b) {
    if (a->deadline_ns != b->deadline_ns) {
        return a->deadline_ns < b->deadline_ns;
    }
    return a->seq < b->seq;
}

static int kqvm_restart_heap_reserve(kqvm_restart_scheduler_t* rs, size_t min_capacity) {
    if (rs->heap_capacity >= min_capacity) {
        return 1;
    }
    size_t new_cap = (rs->heap_capacity == 0) ? 8 : rs->heap_capacity * 2;
    if (new_cap < min_capacity) {
        new_cap = min_capacity;
    }
    kqvm_restart_entry_t** grown = (kqvm_restart_entry_t**)pal_alloc(sizeof(kqvm_restart_entry_t*) * new_cap);
    if (grown == NULL) {
        return 0;
    }
    if (rs->heap != NULL) {
        memcpy(grown, rs->heap, sizeof(kqvm_restart_entry_t*) * rs->heap_count);
        pal_free(rs->heap);
    }
    rs->heap = grown;
    rs->heap_capacity = new_cap;
    return 1;
}

static int kqvm_restart_heap_push(kqvm_restart_scheduler_t* rs, kqvm_restart_entry_t* entry) {
    if (!kqvm_restart_heap_reserve(rs, rs->heap_count + 1)) {
        return 0;
    }
    size_t i = rs->heap_count++;
    rs->heap[i] = entry;
    while (i > 0) {
        size_t parent = (i - 1) / 2;
        if (!kqvm_restart_less(rs->heap[i], rs->heap[parent])) {
            break;
        }
        kqvm_restart_entry_t* tmp = rs->heap[i];
        rs->heap[i] = rs->heap[parent];
        rs->heap[parent] = tmp;
        i = parent;
    }
    return 1;
}

static kqvm_restart_entry_t* kqvm_restart_heap_pop_min(kqvm_restart_scheduler_t* rs) {
    if (rs->heap_count == 0) {
        return NULL;
    }
    kqvm_restart_entry_t* top = rs->heap[0];
    rs->heap_count--;
    if (rs->heap_count > 0) {
        rs->heap[0] = rs->heap[rs->heap_count];
        size_t i = 0;
        for (;;) {
            size_t left = 2 * i + 1;
            size_t right = 2 * i + 2;
            size_t smallest = i;
            if (left < rs->heap_count && kqvm_restart_less(rs->heap[left], rs->heap[smallest])) {
                smallest = left;
            }
            if (right < rs->heap_count && kqvm_restart_less(rs->heap[right], rs->heap[smallest])) {
                smallest = right;
            }
            if (smallest == i) {
                break;
            }
            kqvm_restart_entry_t* tmp = rs->heap[i];
            rs->heap[i] = rs->heap[smallest];
            rs->heap[smallest] = tmp;
            i = smallest;
        }
    }
    return top;
}

static void kqvm_restart_scheduler_notify_change(kqvm_restart_scheduler_t* rs) {
    kqvm_scheduler_t* sched = rs->registry->scheduler;
    if (sched != NULL) {
        pal_mutex_lock(sched->mutex);
        pal_cond_broadcast(sched->cond);
        pal_mutex_unlock(sched->mutex);
    }
}

int kqvm_restart_scheduler_step_locked(kqvm_restart_scheduler_t* rs, uint64_t now, uint64_t* next_deadline) {
    if (rs->heap_count == 0) {
        *next_deadline = UINT64_MAX;
        return 0;
    }
    kqvm_restart_entry_t* top = rs->heap[0];
    if (top->deadline_ns > now) {
        *next_deadline = top->deadline_ns;
        return 0;
    }
    kqvm_restart_heap_pop_min(rs);
    pal_mutex_unlock(rs->mutex);

    /* Complete OUTSIDE rs->mutex -- reinstantiation (heap allocation,
     * onRestart/onStart dispatch) must never run while this
     * scheduler's own mutex is held, same reasoning as
     * kqvm_timer_manager_run's own fire-outside-tm->mutex requirement
     * right above (its own doc comment explains the drain() deadlock
     * this avoids).
     */
    kqvm_actor_restart_complete(rs->registry, top->actor, top->reason, top->reason_len, /*release_claim=*/1);
    pal_free(top);

    pal_mutex_lock(rs->mutex);
    if (rs->pending > 0) {
        rs->pending--;
    }
    pal_mutex_unlock(rs->mutex);
    kqvm_restart_scheduler_notify_change(rs);
    return 1;
}

static void kqvm_restart_scheduler_run(void* arg) {
    kqvm_restart_scheduler_t* rs = (kqvm_restart_scheduler_t*)arg;
    for (;;) {
        pal_mutex_lock(rs->mutex);
        if (!rs->running) {
            pal_mutex_unlock(rs->mutex);
            return;
        }
        uint64_t next_deadline;
        if (kqvm_restart_scheduler_step_locked(rs, kqvm_clock_monotonic_ns(), &next_deadline)) {
            continue;
        }
        if (next_deadline == UINT64_MAX) {
            pal_cond_wait(rs->cond, rs->mutex);
        } else {
            pal_cond_timedwait(rs->cond, rs->mutex, next_deadline);
        }
        pal_mutex_unlock(rs->mutex);
    }
}

int kqvm_restart_scheduler_init(kqvm_restart_scheduler_t* rs, kqvm_actor_registry_t* reg) {
    rs->registry = reg;
    rs->mutex = pal_mutex_create();
    rs->cond = pal_cond_create();
    if (rs->mutex == NULL || rs->cond == NULL) {
        pal_mutex_destroy(rs->mutex);
        pal_cond_destroy(rs->cond);
        return 0;
    }
    rs->heap = NULL;
    rs->heap_count = 0;
    rs->heap_capacity = 0;
    rs->pending = 0;
    rs->next_seq = 0;
    rs->running = 0;
    rs->shut_down = 0;
    rs->thread = NULL;
    return 1;
}

int kqvm_restart_scheduler_start(kqvm_restart_scheduler_t* rs) {
    pal_mutex_lock(rs->mutex);
    rs->running = 1;
    rs->shut_down = 0;
    pal_mutex_unlock(rs->mutex);
    if (kqvm_det_on()) {
        return 1; /* no thread: kqvm_det_step completes the restarts, on the virtual clock */
    }
    rs->thread = pal_thread_create(kqvm_restart_scheduler_run, rs);
    if (rs->thread == NULL) {
        pal_mutex_lock(rs->mutex);
        rs->running = 0;
        pal_mutex_unlock(rs->mutex);
        return 0;
    }
    return 1;
}

void kqvm_restart_scheduler_schedule(kqvm_restart_scheduler_t* rs, uint32_t delay_ms, kqvm_actor_t* actor,
                                     const char* reason, uint32_t reason_len) {
    kqvm_restart_entry_t* entry = (kqvm_restart_entry_t*)pal_alloc(sizeof(kqvm_restart_entry_t));
    if (entry == NULL) {
        return;
    }
    entry->actor = actor;
    uint32_t copy_len = (reason_len < sizeof(entry->reason)) ? reason_len : (uint32_t)(sizeof(entry->reason) - 1);
    if (copy_len > 0) {
        memcpy(entry->reason, reason, copy_len);
    }
    entry->reason_len = copy_len;

    pal_mutex_lock(rs->mutex);
    if (rs->shut_down) {
        /* The end of the program: no restart completes any more (an actor
         * that fails in its last `onStop` stays failed). */
        pal_mutex_unlock(rs->mutex);
        pal_free(entry);
        return;
    }
    entry->deadline_ns = kqvm_clock_monotonic_ns() + (uint64_t)delay_ms * 1000000ULL;
    entry->seq = rs->next_seq++;
    if (!kqvm_restart_heap_push(rs, entry)) {
        pal_mutex_unlock(rs->mutex);
        pal_free(entry);
        return;
    }
    rs->pending++;
    pal_cond_broadcast(rs->cond);
    pal_mutex_unlock(rs->mutex);
    kqvm_restart_scheduler_notify_change(rs);
}

int kqvm_restart_scheduler_has_pending(kqvm_restart_scheduler_t* rs) {
    if (rs == NULL) {
        return 0;
    }
    pal_mutex_lock(rs->mutex);
    int has = rs->pending > 0;
    pal_mutex_unlock(rs->mutex);
    return has;
}

void kqvm_restart_scheduler_shutdown(kqvm_restart_scheduler_t* rs) {
    if (rs->mutex == NULL) {
        return;
    }
    pal_mutex_lock(rs->mutex);
    rs->running = 0;
    rs->shut_down = 1;
    for (size_t i = 0; i < rs->heap_count; i++) {
        pal_free(rs->heap[i]);
    }
    rs->heap_count = 0;
    rs->pending = 0;
    pal_cond_broadcast(rs->cond);
    pal_mutex_unlock(rs->mutex);

    if (rs->thread != NULL) {
        pal_thread_join(rs->thread);
        rs->thread = NULL;
    }
}

void kqvm_restart_scheduler_destroy(kqvm_restart_scheduler_t* rs) {
    if (rs->heap != NULL) {
        pal_free(rs->heap);
        rs->heap = NULL;
    }
    rs->heap_count = 0;
    rs->heap_capacity = 0;
    pal_mutex_destroy(rs->mutex);
    pal_cond_destroy(rs->cond);
    rs->mutex = NULL;
    rs->cond = NULL;
    if (rs->registry != NULL && rs->registry->restarts == rs) {
        rs->registry->restarts = NULL;
    }
}

void kqvm_scheduler_drain(kqvm_scheduler_t* sched) {
    pal_mutex_lock(sched->mutex);
    while (sched->pending > 0 || kqvm_timer_manager_has_armed(sched->registry->timers) ||
           kqvm_restart_scheduler_has_pending(sched->registry->restarts)) {
        if (kqvm_det_on()) {
            /* no worker runs them: this thread does, one step at a time */
            pal_mutex_unlock(sched->mutex);
            kqvm_det_wait(sched->registry, 0);
            pal_mutex_lock(sched->mutex);
            continue;
        }
        pal_cond_wait(sched->cond, sched->mutex);
    }
    pal_mutex_unlock(sched->mutex);
}

void kqvm_scheduler_shutdown(kqvm_scheduler_t* sched) {
    pal_mutex_lock(sched->mutex);
    sched->shutdown = 1;
    pal_cond_broadcast(sched->cond);
    pal_cond_broadcast(sched->work_cond);
    pal_mutex_unlock(sched->mutex);

    for (size_t i = 0; i < sched->worker_count; i++) {
        pal_thread_join(sched->workers[i]);
    }
    if (sched->workers != NULL) {
        pal_free(sched->workers);
    }
    sched->workers = NULL;
    sched->worker_count = 0;
}

void kqvm_scheduler_destroy(kqvm_scheduler_t* sched) {
    if (sched->workers != NULL) {
        pal_free(sched->workers);
        sched->workers = NULL;
    }
    pal_mutex_destroy(sched->mutex);
    pal_cond_destroy(sched->cond);
    pal_cond_destroy(sched->work_cond);
    sched->mutex = NULL;
    sched->cond = NULL;
    if (sched->registry != NULL && sched->registry->scheduler == sched) {
        sched->registry->scheduler = NULL; /* defensive: a registry outliving its scheduler must fall back to the old drain path, not dangle */
    }
}

/* ---- Reentrant native -> Koloq call -----------------------------------------
 * Runs a Koloq function to completion from inside a native, on THIS CPU and
 * its own stack -- reflect's invoke/call/create (reflect_natives.c)
 * and an FFI callback (ffi_natives.c). The frame is the one a
 * compiled call site builds: the return slot reserved first (composite-aware,
 * like RESV), the arguments pushed last-to-first, then `self` for a method,
 * then a return address -- the actor sentinel, which the drive loop stops at.
 * PC, SP, FP and the current-instruction pointer are put back afterwards;
 * other registers belong to the callee, as after any call.
 *
 * The callee runs synchronously inside the native. An actor wait inside it
 * (`=>`, FUTURE_WAIT, awaitAll/awaitAny, a blocking native) blocks this
 * thread in place, even on a worker, rather than yielding through the
 * native's C frames (nested_call_depth, cpu.h), which a resumed actor
 * could not rebuild. An exception that leaves the callee is not carried across
 * this boundary: the call fails. */
kqvm_nested_find_fn kqvm_nested_find_hook = NULL;
kqvm_nested_find_in_fn kqvm_nested_find_in_hook = NULL;
kqvm_nested_call_fn kqvm_nested_call_hook = NULL;
kqvm_vm_frames_fn kqvm_vm_frames_hook = NULL;
kqvm_vm_stack_each_fn kqvm_vm_stack_each_hook = NULL;
kqvm_vm_handled_fn kqvm_vm_handled_hook = NULL;


/* ---- Dynamic-library family (0xD0-0xD9) -----------------------------------
 * The dynamic-library syscalls over the loader in dynlib_load.c. See
 * doc/format/kqd.md. */


/* DL_OPEN: load (or share) the library and run its init once. A load
 * that fails stops the program, as an uncaught
 * library-not-found or loader error -- with the reason on stderr.
 * Init runs even when the dl_open itself executes
 * inside library code: a nested run is safe here, and
 * a library whose init also runs through the call graph reaching
 * `__init__<module>` is protected by its
 * `__initialized__` guard, which makes the extra run a no-op. */
int kqvm_cpu_dynlib_open(kqvm_cpu_t* cpu, const char* name, uint32_t* out_id, int* out_status) {
    *out_id = 0;
    *out_status = KQVM_DYNLIB_ERR_NOT_FOUND;
    if (cpu->dynlibs == NULL) {
        return 1;
    }
    kqvm_dynlib_t* lib = NULL;
    kqvm_dynlib_lock(cpu->dynlibs);
    cpu->dynlibs->error_detail[0] = '\0';         /* what a failure says is this load's, not an earlier one's */
    kqvm_dynlib_status_t st = kqvm_dynlib_load(cpu->dynlibs, name, &lib);
    cpu->dynlibs->last_status = (int)st;
    if (st == KQVM_DYNLIB_OK) {
        *out_id = lib->id;
    }
    kqvm_dynlib_unlock(cpu->dynlibs);
    if (st == KQVM_DYNLIB_ERR_TYPES_FULL && cpu->mem->globals != NULL && cpu->mem->globals->frozen != NULL) {
        /* The table is full: the ranges unloaded libraries left are freed once a census finds no value
         * of their types (dynlib_load.c). Two cycles, each ended by this CPU's full collection when no
         * other CPU is alive -- the one that runs, then one that began after every range was retired --
         * and the load once more; otherwise the cycles end later, for a later load. */
        for (int pass = 0; pass < 2; pass++) {
            kqvm_frozen_request_cycle(cpu->mem->globals->frozen);
            (void)kqvm_gc_collect_all(cpu);
            if (cpu->mem->gc.final_pending_count != 0) {
                kqvm_gc_final_drain(&cpu->mem->gc);   /* the boxes of `Any` objects swept let go of their values */
            }
        }
        kqvm_dynlib_lock(cpu->dynlibs);
        cpu->dynlibs->error_detail[0] = '\0';
        st = kqvm_dynlib_load(cpu->dynlibs, name, &lib);
        cpu->dynlibs->last_status = (int)st;
        if (st == KQVM_DYNLIB_OK) {
            *out_id = lib->id;
        }
        kqvm_dynlib_unlock(cpu->dynlibs);
    }
    *out_status = (int)st;
    if (st != KQVM_DYNLIB_OK) {
        return 1;
    }
    /* The `__init__` of every library the load brought in and not yet initialised
     * -- the dependencies before the library that named them (the registry lists
     * them in load order) --, each run once, outside the lock. */
    for (;;) {
        uint64_t init_fnref = 0;                 /* `init_offset` is the library's `__init__`'s index + 1 */
        kqvm_dynlib_lock(cpu->dynlibs);
        for (size_t i = 0; i < cpu->dynlibs->lib_count; i++) {
            kqvm_dynlib_t* l = cpu->dynlibs->libs[i];
            if (l->init_offset == 0 || l->initialized) {
                continue;
            }
            l->initialized = 1;
            init_fnref = (1ull << 60) | ((uint64_t)l->id << 32) | (uint64_t)(l->init_offset - 1u);   /* KQVM_FNREF(id, index) */
            break;
        }
        kqvm_dynlib_unlock(cpu->dynlibs);
        if (init_fnref == 0) {
            return 1;
        }
        if (cpu->vm != NULL && kqvm_nested_call_hook != NULL &&
            !kqvm_nested_call_hook(cpu, init_fnref, 0, 0, NULL, 0, 0, NULL)) {
            return 0;                       /* the init faulted: cpu->status says so */
        }
    }
}

/* DL_CLOSE: drop one reference; at zero run fini (if init ran) and unload.
 * 1 when the library was actually unloaded, 0 otherwise (unknown handle,
 * or still referenced). */
int kqvm_cpu_dynlib_close(kqvm_cpu_t* cpu, uint64_t handle, int32_t* out_result) {
    *out_result = 0;
    if (cpu->dynlibs == NULL) {
        return 1;
    }
    /* The last reference of a library whose `__init__` ran: its `__fini__` runs first, outside
     * the lock as `__init__` does (`fini_offset` is its index + 1) */
    uint64_t fini_fnref = 0;
    kqvm_dynlib_lock(cpu->dynlibs);
    kqvm_dynlib_t* lib = kqvm_dynlib_by_id(cpu->dynlibs, (uint32_t)handle);
    if (lib != NULL && lib->ref_count == 1 && lib->initialized && lib->fini_offset != 0) {
        fini_fnref = (1ull << 60) | ((uint64_t)lib->id << 32) | (uint64_t)(lib->fini_offset - 1u);   /* KQVM_FNREF(id, index) */
    }
    kqvm_dynlib_unlock(cpu->dynlibs);
    if (lib == NULL) {
        return 1;
    }
    if (fini_fnref != 0 && cpu->vm != NULL && kqvm_nested_call_hook != NULL &&
        !kqvm_nested_call_hook(cpu, fini_fnref, 0, 0, NULL, 0, 0, NULL)) {
        return 0;                           /* the fini faulted: cpu->status says so */
    }
    kqvm_dynlib_lock(cpu->dynlibs);
    lib = kqvm_dynlib_by_id(cpu->dynlibs, (uint32_t)handle);
    if (lib != NULL) {
        if (lib->ref_count == 1) {
            lib->initialized = 0;
        }
        *out_result = kqvm_dynlib_unload(cpu->dynlibs, lib) ? 1 : 0;
    }
    kqvm_dynlib_unlock(cpu->dynlibs);
    return 1;
}
