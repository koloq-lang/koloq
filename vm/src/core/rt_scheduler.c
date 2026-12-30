/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* The concurrent scheduler (kqvm_scheduler_t) and the actors' timers.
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
#include "kqvm/compact.h"
#include "kqvm/debug.h"
#include "kqvm/dynlib.h"
#include "kqvm/native.h"
#include "kqvm/actor_glue.h"
#include "kqvm/remote.h"
#include "kqvm/opcode.h"
#include "kqvm/pal.h"
#include "runtime_internal.h"

/* ---- Concurrent scheduler (kqvm_scheduler_t) -------------------------------
 * A real worker-pool implementation with
 * process-one/schedule/drain operations -- run-queue
 * plus a mutex+condvar, an actor enqueued at most once (sched_queued/
 * sched_running/sched_blocked on kqvm_actor_t itself, guarded by
 * `sched->mutex`), a worker releasing an actor re-checks its mailbox
 * under the SAME lock acquisition that clears sched_running, closing
 * the race where a message posted while the actor is being released
 * would otherwise be left unscheduled. main.c starts one
 * (kqvm_scheduler_start) and runs every program's actors on it.
 */

/* Shared run-queue enqueue, used by both kqvm_scheduler_schedule (NEW
 * work -- bumps `pending`) and kqvm_scheduler_wake (RESUMING existing
 * work -- does not) -- see those two functions' own doc comments
 * (actor.h) for why that distinction matters to drain(). Refuses to
 * enqueue an actor that's already queued, running, OR blocked
 * (`sched_blocked`, vm/dev 15.9) on its own ACTOR_CALL_WAIT/FUTURE_WAIT --
 * whichever of those releases it will notice and re-queue it itself.
 * `sched_running` alone is ALSO what keeps a GROUP supervision restart
 * (vm/dev 16.5) safe from a concurrent dispatch: `kqvm_actor_restart`
 * (cpu.c) claims it, exactly as if a real worker had just dequeued the
 * actor, for the actor's own WHOLE restart -- `kqvm_actor_t.state`
 * itself is purely observational (RESTARTING/RUNNABLE), never consulted
 * here. Caller must already hold `sched->mutex`.
 */
void kqvm_scheduler_enqueue_locked(kqvm_scheduler_t* sched, kqvm_actor_t* actor) {
    if (!actor->sched_queued && !actor->sched_running && !actor->sched_blocked) {
        actor->sched_next = NULL;
        if (sched->run_queue_tail != NULL) {
            sched->run_queue_tail->sched_next = actor;
        } else {
            sched->run_queue_head = actor;
        }
        sched->run_queue_tail = actor;
        actor->sched_queued = 1;
    }
    pal_cond_signal(sched->work_cond);   /* one worker: the others stay asleep */
    pal_cond_broadcast(sched->cond);     /* the other waiters on the scheduler */

}

int kqvm_scheduler_hold(kqvm_scheduler_t* sched, kqvm_actor_t* actor) {
    pal_mutex_lock(sched->mutex);
    int busy = actor->sched_running || actor->sched_blocked || actor->sched_resume_pending || actor->restart_pending ||
               actor->restart_waits_worker || actor->state != KQVM_ACTOR_RUNNABLE || actor->stop_marked ||
               actor->heap_released || actor->cpu.status == KQVM_STATUS_YIELDED ||
               actor->cpu.status == KQVM_STATUS_FAULTED;
    if (!busy && actor->sched_queued) {
        /* between two messages, waiting for a worker: out of the run queue while held */
        kqvm_actor_t* prev = NULL;
        kqvm_actor_t* at = sched->run_queue_head;
        while (at != NULL && at != actor) {
            prev = at;
            at = at->sched_next;
        }
        if (at == actor) {
            if (prev != NULL) prev->sched_next = actor->sched_next;
            else sched->run_queue_head = actor->sched_next;
            if (sched->run_queue_tail == actor) sched->run_queue_tail = prev;
            actor->sched_next = NULL;
            actor->sched_queued = 0;
        } else {
            busy = 1;
        }
    }
    if (!busy) {
        actor->sched_running = 1;            /* no worker takes it, no post enqueues it */
    }
    pal_mutex_unlock(sched->mutex);
    return !busy;
}

int kqvm_scheduler_hold_waiting(kqvm_scheduler_t* sched, kqvm_actor_t* actor) {
    pal_mutex_lock(sched->mutex);
    int parked = actor->sched_blocked && !actor->sched_running && !actor->sched_queued &&
                 !actor->sched_resume_pending && !actor->restart_pending && !actor->restart_waits_worker &&
                 actor->state == KQVM_ACTOR_RUNNABLE && !actor->stop_marked && !actor->heap_released &&
                 actor->cpu.status == KQVM_STATUS_YIELDED && actor->cpu.has_pending_wait &&
                 !actor->cpu.pending_wait_faulted && actor->cpu.nested_call_depth == 0;
    if (parked) {
        /* claimed as a worker claims it: a wake records its resume and leaves it to the release */
        actor->sched_blocked = 0;
        actor->sched_running = 1;
    }
    pal_mutex_unlock(sched->mutex);
    return parked;
}

/* Parks `actor`, which its worker or its holder leaves on a wait whose reply has not come,
 * `sched->mutex` held. A lang.actor.stop asked while it was still theirs found it running and
 * could not wake it: the correlation that ends the wait is returned, for the caller to wake it
 * (kqvm_actor_wake_stopped) once the lock is let go; 0 when no stop was asked. */
static uint64_t kqvm_scheduler_park_locked(kqvm_scheduler_t* sched, kqvm_actor_t* actor) {
    actor->sched_blocked = 1;
    pal_cond_broadcast(sched->cond);
    return actor->stop_interrupted ? actor->wait_wake_id : 0;
}

/* Files `actor`, which its worker or its holder leaves on a wait, `sched->mutex` held: queued
 * for its resume when a wake came for it while it was theirs -- kqvm_scheduler_wake, or one
 * that named the very wait it is in (kqvm_scheduler_wake_wait, kqvm_actor_end_wait_timed_out)
 * --, else parked (kqvm_scheduler_park_locked, whose result this returns). A wake asked for
 * another wait, one that ended while the actor ran, is dropped here. A deadline's is posted as
 * any end of a wait is (`wait_outcome`), for the worker that takes the actor to write. */
static uint64_t kqvm_scheduler_file_waiting_locked(kqvm_scheduler_t* sched, kqvm_actor_t* actor) {
    uint64_t asked = actor->sched_wake_asked_id;
    uint64_t timed_out = actor->sched_timeout_asked_id;
    actor->sched_wake_asked_id = 0;
    actor->sched_timeout_asked_id = 0;
    if (asked != 0 && asked == actor->wait_wake_id) {
        actor->sched_resume_pending = 1;
    }
    if (timed_out != 0 && timed_out == actor->wait_wake_id) {
        actor->wait_outcome.kind = KQVM_WAIT_TIMED_OUT;
        actor->sched_resume_pending = 1;
    }
    if (actor->sched_resume_pending) {
        kqvm_scheduler_enqueue_locked(sched, actor);
        return 0;
    }
    return kqvm_scheduler_park_locked(sched, actor);
}

void kqvm_scheduler_release_waiting(kqvm_scheduler_t* sched, kqvm_actor_t* actor) {
    uint64_t wake = 0;
    pal_mutex_lock(sched->mutex);
    actor->sched_running = 0;
    wake = kqvm_scheduler_file_waiting_locked(sched, actor);
    pal_mutex_unlock(sched->mutex);
    if (wake != 0) {
        kqvm_actor_wake_stopped(sched->registry, actor, wake);
    }
}

void kqvm_scheduler_release_hold(kqvm_scheduler_t* sched, kqvm_actor_t* actor) {
    pal_mutex_lock(sched->mutex);
    actor->sched_running = 0;
    pal_mutex_lock(actor->mailbox_mutex);
    int has_mail = actor->mailbox_count > 0;
    pal_mutex_unlock(actor->mailbox_mutex);
    if (has_mail) {
        kqvm_scheduler_enqueue_locked(sched, actor);
    } else {
        pal_cond_broadcast(sched->cond);
    }
    pal_mutex_unlock(sched->mutex);
}

/* vm/dev 15.10's flake fix (see actor.h's own doc comment for the full
 * race this closes): posting a message and making it visible to the
 * scheduler must happen as ONE atomic unit under `sched->mutex`, not as
 * two separate calls -- a worker's own `has_more_mail` re-check
 * (`kqvm_scheduler_worker_main`, below) also runs under `sched->mutex`,
 * so holding it across the ENTIRE post-then-notify sequence here is
 * what guarantees a worker can never observe the freshly-posted message
 * before this same function's own `pending++` is already visible.
 */
int kqvm_actor_mailbox_post_and_schedule(kqvm_scheduler_t* sched, kqvm_actor_t* actor, uint64_t method_id,
                                         const kqvm_val_t* args, uint32_t arg_count, uint64_t sender_id,
                                         kqvm_actor_msg_kind_t kind, uint64_t correlation_id,
                                         uint32_t timer_name_idx, int is_lifecycle) {
    if (sched == NULL) {
        return kqvm_actor_mailbox_post(actor, method_id, args, arg_count, sender_id, kind, correlation_id,
                                       timer_name_idx, is_lifecycle);
    }
    pal_mutex_lock(sched->mutex);
    int ok = kqvm_actor_mailbox_post(actor, method_id, args, arg_count, sender_id, kind, correlation_id,
                                     timer_name_idx, is_lifecycle);
    if (ok) {
        sched->pending++;
        kqvm_scheduler_enqueue_locked(sched, actor);
    }
    pal_mutex_unlock(sched->mutex);
    return ok;
}

int kqvm_actor_mailbox_post_remote(kqvm_scheduler_t* sched, kqvm_actor_t* actor, uint64_t method_id, const kqvm_val_t* args,
                                  uint32_t arg_count, kqvm_actor_msg_kind_t kind, uint64_t link,
                                  uint64_t remote_correlation, uint64_t deadline_ns, struct kqvm_cancel_token* token,
                                  struct kqvm_call_context* ctx, char* chain, char* caller, const uint8_t* call_id,
                                  char* trace, uint64_t sender_id, uint32_t* retry_ms) {
    if (sched == NULL) {
        return kqvm_actor_mailbox_post_remote_unscheduled(actor, method_id, args, arg_count, kind, link,
                                                         remote_correlation, deadline_ns, token, ctx, chain, caller,
                                                         call_id, trace, sender_id, retry_ms);
    }
    pal_mutex_lock(sched->mutex);
    int ok = kqvm_actor_mailbox_post_remote_unscheduled(actor, method_id, args, arg_count, kind, link,
                                                       remote_correlation, deadline_ns, token, ctx, chain, caller,
                                                       call_id, trace, sender_id, retry_ms);
    if (ok == 1) {
        sched->pending++;
        kqvm_scheduler_enqueue_locked(sched, actor);
    }
    pal_mutex_unlock(sched->mutex);
    return ok;
}

int kqvm_actor_mailbox_post_recorded_and_schedule(kqvm_scheduler_t* sched, kqvm_actor_t* actor, uint64_t method_id,
                                                const kqvm_val_t* args, uint32_t arg_count, uint64_t sender_id,
                                                kqvm_actor_msg_kind_t kind, uint64_t correlation_id,
                                                uint32_t timer_name_idx, uint64_t first_arrival_ms, const uint8_t* fields,
                                                uint32_t fields_len, uint64_t bound_epoch,
                                   struct kqvm_call_context* ctx, struct kqvm_cancel_token* token) {
    if (sched == NULL) {
        return kqvm_actor_mailbox_post_recorded(actor, method_id, args, arg_count, sender_id, kind, correlation_id,
                                              timer_name_idx, first_arrival_ms, fields, fields_len, bound_epoch, ctx, token);
    }
    pal_mutex_lock(sched->mutex);
    int ok = kqvm_actor_mailbox_post_recorded(actor, method_id, args, arg_count, sender_id, kind, correlation_id,
                                            timer_name_idx, first_arrival_ms, fields, fields_len, bound_epoch, ctx, token);
    if (ok) {
        sched->pending++;
        kqvm_scheduler_enqueue_locked(sched, actor);
    }
    pal_mutex_unlock(sched->mutex);
    return ok;
}

#ifdef KQVM_CAPTURE_STRESS
/* How many round trips the capture stress made, and how many images were refused (by the first
 * reason seen): written on standard error at the end when KQVM_CAPSTRESS_REPORT is set, so that a
 * run says how much of it was really captured. */
static pal_mutex_t* g_capstress_mutex = NULL;
static uint64_t g_capstress_made = 0;
static uint64_t g_capstress_refused = 0;
static char g_capstress_first_refusal[256];

static void kqvm_capstress_report(void) {
    fprintf(stderr, "kqvm_capstress: %llu made again, %llu refused%s%s\n", (unsigned long long)g_capstress_made,
            (unsigned long long)g_capstress_refused, g_capstress_refused > 0 ? " -- first: " : "",
            g_capstress_refused > 0 ? g_capstress_first_refusal : "");
}

/* Before the first worker starts (kqvm_scheduler_start): the counters' lock, and the report. */
static void kqvm_capstress_init(void) {
    if (g_capstress_mutex == NULL) {
        g_capstress_mutex = pal_mutex_create();
        if (getenv("KQVM_CAPSTRESS_REPORT") != NULL) {
            atexit(kqvm_capstress_report);
        }
    }
}

static void kqvm_capstress_count(int made, const char* why) {
    pal_mutex_lock(g_capstress_mutex);
    if (made > 0) {
        g_capstress_made++;
    } else if (made == 0) {
        if (g_capstress_refused++ == 0) {
            snprintf(g_capstress_first_refusal, sizeof g_capstress_first_refusal, "%s", why);
        }
    }
    pal_mutex_unlock(g_capstress_mutex);
}
#endif

/* The CPU fields the end of a wait sets, written by the thread that runs `actor` next. */
static void kqvm_actor_apply_wait_outcome(kqvm_actor_t* actor) {
    kqvm_cpu_t* cpu = &actor->cpu;
    const kqvm_wait_outcome_t* o = &actor->wait_outcome;
    switch (o->kind) {
    case KQVM_WAIT_NONE:
        return;
    case KQVM_WAIT_REPLY:
        cpu->r[o->dest_reg] = o->value;
        break;
    case KQVM_WAIT_NATIVE_REPLY:
        cpu->pending_wait_native_value = o->value;
        cpu->os_error_kind = o->os_error_kind;
        cpu->os_error_code = o->os_error_code;
        break;
    case KQVM_WAIT_FAILED:
        cpu->pending_wait_faulted = 1;
        cpu->pending_wait_failure = o->value;
        break;
    case KQVM_WAIT_TIMED_OUT:
        cpu->pending_wait_timed_out = 1;
        break;
    }
    cpu->has_pending_wait = 0;
    actor->wait_outcome.kind = KQVM_WAIT_NONE;
}

/* Takes `actor`, which follows `prev` in `sched`'s queue (NULL: it is the head), out of the
 * queue and claims it (`sched_running`), `sched->mutex` held; `*resume` and `*stopped` say how
 * kqvm_scheduler_run_taken runs it. */
static void kqvm_scheduler_take_locked(kqvm_scheduler_t* sched, kqvm_actor_t* prev, kqvm_actor_t* actor, int* resume,
                                      int* stopped) {
    if (prev == NULL) {
        sched->run_queue_head = actor->sched_next;
    } else {
        prev->sched_next = actor->sched_next;
    }
    if (sched->run_queue_tail == actor) {
        sched->run_queue_tail = prev;
    }
    actor->sched_next = NULL;
    actor->sched_queued = 0;
    actor->sched_running = 1;
    *resume = actor->sched_resume_pending;
    actor->sched_resume_pending = 0;
    if (*resume) {
        kqvm_actor_apply_wait_outcome(actor);
    }
    *stopped = actor->state == KQVM_ACTOR_STOPPED; /* kqvm_actor_terminate, under this lock */
}

/* Runs (or resumes) one message of `actor`, which the caller took from `sched`'s queue
 * (kqvm_scheduler_take_locked), then files it: parked, queued again, restarted or idle. Called
 * without `sched->mutex`; a worker's loop, and the deterministic mode's step (kqvm_det_step). */
static void kqvm_scheduler_run_taken(kqvm_scheduler_t* sched, kqvm_actor_t* actor, int resume, int stopped) {
#ifdef KQVM_CAPTURE_STRESS
    int ran_lifecycle = 0;     /* onStart, onActivate...: no capture after them (see below) */
#endif
    uint64_t slice_began = kqvm_clock_monotonic_ns();   /* the worker's time on it: kqvm_actor_busy_add */
    /* Run (or resume) exactly one message, OUTSIDE the scheduler
     * lock -- this is the whole point: other workers keep servicing
     * OTHER actors while this one runs, and kqvm_actor_mailbox_pop/
     * kqvm_actor_run_one_message/kqvm_actor_resume_message/
     * kqvm_actor_registry_resolve_reply each take only the (per-actor
     * or per-registry) lock they individually need, never this one.
     */
    KQVM_DEBUG_RUN_HOOK(&actor->cpu, 1);   /* under a debugger stopped: after the resume */
    if (resume) {
        kqvm_actor_resume_message(sched->registry, actor, stopped);
    } else {
        kqvm_actor_message_t* msg = kqvm_actor_mailbox_pop(actor);
#ifdef KQVM_CAPTURE_STRESS
        ran_lifecycle = msg != NULL && msg->is_lifecycle;
#endif
        if (msg != NULL) {
            if (!stopped && actor->cpu.status != KQVM_STATUS_FAULTED) {
                kqvm_actor_run_one_message(sched->registry, actor, msg);
            } else {
                kqvm_actor_fail_skipped_message(sched->registry, msg, stopped);
            }
            kqvm_actor_message_destroy(msg);
        }
    }
    KQVM_DEBUG_RUN_HOOK(&actor->cpu, 0);
    kqvm_actor_busy_add(actor, kqvm_clock_monotonic_ns() - slice_began, actor->cpu.status != KQVM_STATUS_YIELDED);
    if (actor->cpu.max_message_ns != 0 && actor->cpu.status != KQVM_STATUS_YIELDED) {
        /* its message is done: the watchdog has nothing to time */
#if defined(_MSC_VER)
        *(volatile uint64_t*)&actor->cpu.message_started_ns = 0;
#else
        __atomic_store_n(&actor->cpu.message_started_ns, 0, __ATOMIC_RELAXED);
#endif
    }

    pal_mutex_lock(sched->mutex);
    if (actor->restart_waits_worker) {
        /* This worker has left the actor: its deferred restart may now
         * rebuild it (kqvm_actor_restart_complete waits for this). */
        actor->restart_waits_worker = 0;
        pal_cond_broadcast(sched->cond);
    }
    if (actor->state == KQVM_ACTOR_RESTARTING) {
        /* A deferred (backoff) restart claimed ownership of this
         * actor synchronously, before kqvm_actor_drive returned here
         * (kqvm_actor_restart_schedule, vm/dev 16.6) -- `sched_running`
         * must stay held EXACTLY as it is until the restart
         * scheduler's own background thread completes the restart
         * and releases the claim itself (kqvm_actor_restart_complete,
         * release_claim=1); clearing it here, or re-checking/
         * re-enqueueing this actor's mailbox now, would let a fresh
         * dispatch race the still-pending reinstantiation exactly
         * like the group-restart TSan bug this same single-mechanism
         * discipline (vm/dev 16.5) already closed for good. `pending`
         * still decrements normally below -- the crashed message
         * itself genuinely finished running; kqvm_restart_scheduler_
         * has_pending (wired into this scheduler's own drain, above)
         * is what keeps drain() correctly blocked in the meantime.
         */
        if (sched->pending > 0) {
            sched->pending--;
        }
        pal_cond_broadcast(sched->cond);
        pal_mutex_unlock(sched->mutex);
        return;
    }
#ifdef KQVM_CAPTURE_STRESS
    /* not after a lifecycle message: the activation that follows a resume would be captured
     * in its turn, activated again, and so on for ever */
    if (!ran_lifecycle && actor->state != KQVM_ACTOR_STOPPED && actor->state != KQVM_ACTOR_RESTARTING && !actor->restart_pending &&
        !actor->heap_released && actor->vm != NULL && actor->instance_addr != 0 &&
        actor->cpu.status != KQVM_STATUS_YIELDED && actor->cpu.status != KQVM_STATUS_FAULTED) {
        /* The capture stress (kqvm_capstress): its message done, the actor -- still this worker's --
         * is captured, its state dropped and made again from the image. One the image cannot
         * hold (a socket, a future in a field) runs on as it is; one that cannot be made again
         * fails, and says why. */
        pal_mutex_unlock(sched->mutex);
        char why[256];
        (void)kqvm_actor_passivate(sched->registry, actor);   /* as before an ordered departure; out of
                                                                 * the lock: it may post to itself */
        /* The instance is dropped and made again by kqvm_actor_fresh_instance, which publishes it
         * under the actor's mailbox_mutex for the signal and timer threads. */
        int made = kqvm_image_roundtrip_actor(actor, why, sizeof why);
        kqvm_capstress_count(made, why);
        if (made > 0) {
            (void)kqvm_actor_post_activate(sched->registry, actor, 1);   /* before what waits */
        }
        if (made < 0) {
            fprintf(stderr, "kqvm_capstress: actor %llu could not be made again from its image: %s\n",
                    (unsigned long long)actor->id, why);
            actor->cpu.status = KQVM_STATUS_FAULTED;
        }
        pal_mutex_lock(sched->mutex);
    }
    if (actor->state != KQVM_ACTOR_STOPPED && actor->state != KQVM_ACTOR_RESTARTING && !actor->restart_pending &&
        !actor->heap_released && actor->vm != NULL && actor->instance_addr != 0 &&
        actor->cpu.status == KQVM_STATUS_YIELDED && actor->cpu.has_pending_wait && !actor->cpu.pending_wait_faulted) {
        /* Parked on a wait, and still this worker's: captured in progress -- its state and its
         * frames --, dropped, and made again from the image in place, still waiting for its reply.
         * A wait the image does not hold (on a future, on several replies) is counted refused. */
        pal_mutex_unlock(sched->mutex);
        char why[256];
        int made = kqvm_image_roundtrip_waiting(actor, why, sizeof why);
        kqvm_capstress_count(made, why);
        if (made < 0) {
            fprintf(stderr, "kqvm_capstress: actor %llu could not be made again from its image in progress: %s\n",
                    (unsigned long long)actor->id, why);
            abort();                         /* its frames are gone: nothing can go on from them */
        }
        pal_mutex_lock(sched->mutex);
    }
#endif
    if (actor->state != KQVM_ACTOR_STOPPED && !actor->restart_pending && !actor->heap_released &&
        actor->cpu.status != KQVM_STATUS_YIELDED && actor->cpu.status != KQVM_STATUS_FAULTED &&
        kqvm_gc_idle_collection_due(&actor->mem.gc)) {
        /* Idle: its message done, nothing waiting in its mailbox. An actor
         * that no longer allocates never collects again, so what its last
         * messages left would stay resident as long as it lives (VM defect
         * 165: kqc's unit actors, about 100 alive at once, waiting for the
         * driver to ask for their results -- 893 -> 559 MB on kqtc). A
         * full collection, which gives the free pages back
         * (kqvm_heap_discard_free_pages), when the actor has allocated
         * twice what survived its last one. Still ours (`sched_running`):
         * nothing else touches its heap; the lock is let go for the
         * collection, and a stop or a restart that arrives meanwhile is
         * handled just below, a message by the mailbox check further on. */
        pal_mutex_lock(actor->mailbox_mutex);
        int idle = actor->mailbox_count == 0;
        pal_mutex_unlock(actor->mailbox_mutex);
        if (idle) {
            pal_mutex_unlock(sched->mutex);
            (void)kqvm_gc_collect_all(&actor->cpu);
            /* the native states it freed go back now: this actor may not run a
             * native again for long (kqvm_gc_final_drain) */
            kqvm_gc_final_drain(&actor->mem.gc);
            pal_mutex_lock(sched->mutex);
        }
    }
    if (actor->state == KQVM_ACTOR_STOPPED && actor->cpu.status != KQVM_STATUS_YIELDED &&
        !actor->heap_released) {
        /* Stopped and waiting for nothing: it runs nothing again, and its
         * heap goes back now. Still ours (`sched_running`),
         * so no restart claims it meanwhile (kqvm_actor_restart_claim
         * declines a stopped actor anyway); the lock is let go for the
         * release itself, which may unmap a large heap. */
        pal_mutex_unlock(sched->mutex);
        kqvm_actor_release_heap(actor);
        kqvm_remote_holder_gone(actor->id);   /* the calls held for it have nobody to say where they go */
        pal_mutex_lock(sched->mutex);
    }
    if (actor->restart_pending && actor->state != KQVM_ACTOR_STOPPED &&
        actor->cpu.status != KQVM_STATUS_YIELDED) {
        /* A group restart found it busy: restarted now,
         * still ours (`sched_running`), which the restart gives back. Its
         * message counts in `pending` until then, so drain() cannot see
         * the program end in between. */
        char reason[sizeof(actor->restart_pending_reason)];
        uint32_t reason_len = actor->restart_pending_reason_len;
        memcpy(reason, actor->restart_pending_reason, reason_len);
        pal_mutex_unlock(sched->mutex);
        kqvm_actor_restart_complete(sched->registry, actor, reason, reason_len, /*release_claim=*/1);
        pal_mutex_lock(sched->mutex);
        if (sched->pending > 0) {
            sched->pending--;
        }
        pal_cond_broadcast(sched->cond);
        pal_mutex_unlock(sched->mutex);
        return;
    }
    actor->sched_running = 0;
    if (actor->cpu.status == KQVM_STATUS_YIELDED) {
        /* Blocked on its OWN ACTOR_CALL_WAIT/FUTURE_WAIT (part
         * vm/dev 15.9) -- parked, not idle: still counts toward `pending`
         * (this message isn't done, just suspended), so no
         * pending-- here, and nothing to do about its mailbox.
         * Normally kqvm_actor_registry_complete_reply (actor.c, from
         * whichever thread eventually resolves or fails what it's
         * waiting on) is the only thing that will ever release it
         * again (kqvm_scheduler_wake) -- but that can race ahead of
         * US: kqvm_actor_registry_register_waiter (actor.c) makes
         * this actor visible to a resolver the MOMENT it registers,
         * which can be WHILE this worker is still unwinding the
         * yield back out of kqvm_cpu_run, still holding `sched_running
         * == 1` -- kqvm_scheduler_wake's own enqueue attempt then
         * finds this actor NOT enqueueable yet (sched_running still
         * set) and gives up on the enqueue, but still records
         * `sched_resume_pending = 1` before doing so. So: if that
         * already happened by the time we get here (resume_pending
         * already 1), the wake is real and was simply too early to
         * enqueue itself -- finish what it started (enqueue now)
         * instead of parking as if nothing had happened yet, or the
         * wakeup would be silently lost forever. Otherwise (the
         * ordinary case), park as usual.
         */
        uint64_t wake = kqvm_scheduler_file_waiting_locked(sched, actor);
        pal_mutex_unlock(sched->mutex);
        if (wake != 0) {
            kqvm_actor_wake_stopped(sched->registry, actor, wake);
        }
        return;
    }
    /* A wake that came while it ran, for a wait it is no longer in: forgotten, or the next
     * dispatch would resume a message that is over. */
    actor->sched_resume_pending = 0;
    actor->sched_wake_asked_id = 0;
    actor->sched_timeout_asked_id = 0;
    actor->wait_outcome.kind = KQVM_WAIT_NONE;
    if (sched->pending > 0) {
        sched->pending--;
    }
    /* Re-queue if more mail arrived while we were running -- reading
     * mailbox_count needs actor->mailbox_mutex, nested INSIDE
     * sched->mutex (already held): the one place in the codebase
     * that acquires both, always in this fixed order, per
     * kqvm_actor_t's own mailbox_mutex doc comment.
     */
    pal_mutex_lock(actor->mailbox_mutex);
    int has_more_mail = (actor->mailbox_count > 0);
    pal_mutex_unlock(actor->mailbox_mutex);
    if (has_more_mail) {
        kqvm_scheduler_enqueue_locked(sched, actor);
    } else {
        pal_cond_broadcast(sched->cond);
    }
    pal_mutex_unlock(sched->mutex);
}

static void kqvm_scheduler_worker_main(void* arg) {
    kqvm_scheduler_t* sched = (kqvm_scheduler_t*)arg;
    for (;;) {
        pal_mutex_lock(sched->mutex);
        while (sched->run_queue_head == NULL && !sched->shutdown) {
            pal_cond_wait(sched->work_cond, sched->mutex);
        }
        if (sched->run_queue_head == NULL && sched->shutdown) {
            pal_mutex_unlock(sched->mutex);
            return;
        }
        kqvm_actor_t* actor = sched->run_queue_head;
        int resume, stopped;
        kqvm_scheduler_take_locked(sched, NULL, actor, &resume, &stopped);
        pal_mutex_unlock(sched->mutex);
        kqvm_scheduler_run_taken(sched, actor, resume, stopped);
    }
}

int kqvm_actor_terminate(kqvm_actor_registry_t* reg, kqvm_actor_t* actor) {
    kqvm_scheduler_t* sched = kqvm_actor_dispatch_scheduler(reg, actor);
    if (sched != NULL) pal_mutex_lock(sched->mutex);
    int result;
    if (actor->state == KQVM_ACTOR_RESTARTING) {
        result = 0;
    } else {
        /* The worker reads the state under this lock before it runs or
         * resumes anything for this actor: from now on it fails each
         * message instead (kqvm_scheduler_worker_main). */
        actor->state = KQVM_ACTOR_STOPPED;
        result = actor->sched_running ? 2 : 1;
    }
    if (sched != NULL) pal_mutex_unlock(sched->mutex);
    if (result != 0) {
        kqvm_actor_gone(reg, actor, KQVM_GONE_STOPPED);   /* its watchers are told, once */
    }
    return result;
}

int kqvm_actor_is_alive(kqvm_actor_registry_t* reg, kqvm_actor_t* actor) {
    kqvm_scheduler_t* sched = kqvm_actor_dispatch_scheduler(reg, actor);
    if (sched != NULL) pal_mutex_lock(sched->mutex);
    int alive = actor->state != KQVM_ACTOR_STOPPED;
    if (sched != NULL) pal_mutex_unlock(sched->mutex);
    return alive;
}

int kqvm_actor_take_stop_interrupted(kqvm_actor_registry_t* reg, kqvm_actor_t* actor) {
    kqvm_scheduler_t* sched = kqvm_actor_dispatch_scheduler(reg, actor);
    if (sched != NULL) pal_mutex_lock(sched->mutex);
    int was_set = actor->stop_interrupted;
    actor->stop_interrupted = 0;
    if (sched != NULL) pal_mutex_unlock(sched->mutex);
    return was_set;
}

/* The message that asked the actor to stop (`self.stop()`), or its `onStop`,
 * has come to its end or is waiting (kqvm_actor_drive). Asked: its timers are
 * cancelled and `onStop` posted -- every message queued before it, or sent
 * meanwhile, is failed when its turn comes (kqvm_actor_run_one_message), so a
 * caller waiting on one gets an ActorException. `onStop` done: the actor is
 * KQVM_ACTOR_STOPPED. A message that waits is not done; a crash that restarts
 * the actor forgets the request (kqvm_actor_restart_complete). */
void kqvm_actor_finish_stop(kqvm_actor_registry_t* reg, kqvm_actor_t* actor) {
    kqvm_cpu_t* cpu = &actor->cpu;
    if (cpu->status == KQVM_STATUS_YIELDED || actor->state == KQVM_ACTOR_RESTARTING ||
        actor->state == KQVM_ACTOR_STOPPED) {
        return;
    }
    if (actor->stop_requested == 1) {
        if (reg->timers != NULL) {
            kqvm_timer_manager_cancel_all(reg->timers, actor->id);
        }
        uint64_t vtable_addr = kqvm_actor_hook_vtable(actor);
        uint64_t target;
        if (cpu->status == KQVM_STATUS_RUNNING &&
            kqvm_actor_hook_target(actor, vtable_addr, "onStop",
                                       &target)) {
            actor->stop_target = target;
            actor->stop_requested = 2;
            kqvm_actor_mailbox_post_and_schedule(kqvm_actor_dispatch_scheduler(reg, actor), actor, target, NULL, 0,
                                                 KQVM_ACTOR_NO_SENDER, KQVM_ACTOR_MSG_CALL, 0, 0, 1);
            return;
        }
        actor->stop_requested = 3; /* no `onStop` to run (or the handler crashed): stopped now */
    }
    if (actor->stop_requested == 3) {
        actor->stop_requested = 0;
        if (reg->timers != NULL) {
            kqvm_timer_manager_cancel_all(reg->timers, actor->id); /* one `onStop` may have armed */
        }
        /* `[restart].policy = "always"`: an actor that stops itself comes back,
         * like a systemd unit with Restart=always that exits cleanly -- through
         * the crash path's strategy, budget and backoff. Past the budget it
         * just stays stopped: stopping is not a failure. */
        kqvm_supervision_config_t* cfg = actor->supervision;
        if (cfg != NULL && cfg->restart_policy == KQVM_RESTART_ALWAYS && !actor->stop_marked) {
            int restarted = (cfg->strategy == KQVM_SUPERVISION_ONE_FOR_ONE)
                                ? kqvm_actor_supervise_crash_one_for_one(reg, actor, cfg, "actor stopped")
                                : kqvm_actor_supervise_crash_group(reg, actor, cfg, "actor stopped");
            if (restarted) {
                return;
            }
        }
        kqvm_actor_terminate(reg, actor);
    }
}

void kqvm_actor_registry_broadcast_stop(kqvm_actor_registry_t* reg) {
    pal_mutex_lock(reg->mutex);
    size_t count = reg->count;
    kqvm_actor_t** live = (kqvm_actor_t**)pal_alloc(sizeof(kqvm_actor_t*) * (count > 0 ? count : 1));
    size_t live_count = 0;
    if (live != NULL) {
        for (size_t i = 0; i < count; i++) {
            kqvm_actor_t* actor = reg->actors[i];
            if (actor != NULL) {
                live[live_count++] = actor;
            }
        }
    }
    pal_mutex_unlock(reg->mutex);
    for (size_t i = 0; i < live_count; i++) {
        kqvm_actor_t* actor = live[i];
        kqvm_cpu_t* cpu = &actor->cpu;
        /* Its status and stop request are its worker's: read once no worker
         * runs it. One that runs gets `onStop` posted anyway:
         * its worker drops it if the actor has faulted, and a second `onStop`
         * is skipped (stop_requested). */
        struct kqvm_scheduler* dispatch = kqvm_actor_dispatch_scheduler(reg, actor);
        int skip = 0;
        if (dispatch != NULL) {
            pal_mutex_lock(dispatch->mutex);
            skip = actor->state == KQVM_ACTOR_STOPPED;
            if (!actor->sched_running) {
                skip = skip || cpu->status == KQVM_STATUS_FAULTED || actor->stop_requested != 0;
            }
            pal_mutex_unlock(dispatch->mutex);
        } else {
            skip = actor->state == KQVM_ACTOR_STOPPED || cpu->status == KQVM_STATUS_FAULTED ||
                   actor->stop_requested != 0;
        }
        if (skip) {
            continue;
        }
        uint64_t vtable_addr = kqvm_actor_hook_vtable(actor);
        uint64_t target;
        if (kqvm_actor_hook_target(actor, vtable_addr, "onStop",
                                       &target)) {
            kqvm_actor_mailbox_post_and_schedule(kqvm_actor_dispatch_scheduler(reg, actor), actor, target, NULL, 0,
                                                 KQVM_ACTOR_NO_SENDER, KQVM_ACTOR_MSG_CALL, 0, 0, 1);
        }
    }
    pal_free(live);
}

int kqvm_scheduler_init(kqvm_scheduler_t* sched, kqvm_actor_registry_t* reg) {
    sched->registry = reg;
    sched->mutex = pal_mutex_create();
    sched->cond = pal_cond_create();
    sched->work_cond = pal_cond_create();
    if (sched->mutex == NULL || sched->cond == NULL || sched->work_cond == NULL) {
        pal_mutex_destroy(sched->mutex);
        pal_cond_destroy(sched->cond);
        pal_cond_destroy(sched->work_cond);
        return 0;
    }
    sched->run_queue_head = NULL;
    sched->run_queue_tail = NULL;
    sched->pending = 0;
    sched->shutdown = 0;
    sched->workers = NULL;
    sched->worker_count = 0;
    return 1;
}

int kqvm_scheduler_start(kqvm_scheduler_t* sched, size_t worker_count) {
#ifdef KQVM_CAPTURE_STRESS
    kqvm_capstress_init();
#endif
    if (kqvm_det_on()) {
        /* the deterministic mode: no worker; whoever waits runs the actors (kqvm_det_step) */
        sched->workers = NULL;
        sched->worker_count = 0;
        return 1;
    }
    if (worker_count == 0) {
        worker_count = 1;
    }
    sched->workers = (pal_thread_t**)pal_alloc(sizeof(pal_thread_t*) * worker_count);
    if (sched->workers == NULL) {
        return 0;
    }
    size_t started = 0;
    for (; started < worker_count; started++) {
        sched->workers[started] = pal_thread_create(kqvm_scheduler_worker_main, sched);
        if (sched->workers[started] == NULL) {
            break;
        }
    }
    sched->worker_count = started;
    return started == worker_count;
}

static void kqvm_scheduler_wake_locked(kqvm_scheduler_t* sched, kqvm_actor_t* actor) {
    /* Parked, or still with its worker on the way to park. Otherwise it is queued for its resume
     * already, or waits for nothing, and a late wake must resume nothing. The caller holds the
     * one claim on the wait it ends (the registry's entry): this wake names no wait. */
    if (actor->sched_blocked || actor->sched_running) {
        actor->sched_blocked = 0;
        actor->sched_resume_pending = 1;
        kqvm_scheduler_enqueue_locked(sched, actor);
    }
}

void kqvm_scheduler_wake(kqvm_scheduler_t* sched, kqvm_actor_t* actor) {
    pal_mutex_lock(sched->mutex);
    kqvm_scheduler_wake_locked(sched, actor);
    pal_mutex_unlock(sched->mutex);
}

void kqvm_actor_end_wait(kqvm_scheduler_t* sched, kqvm_actor_t* actor, const kqvm_wait_outcome_t* outcome) {
    if (sched == NULL) {   /* no worker: the caller's thread is the one that runs the actor */
        actor->wait_outcome = *outcome;
        kqvm_actor_apply_wait_outcome(actor);
        return;
    }
    pal_mutex_lock(sched->mutex);
    /* parked, on its way to park, or queued already for a resume another wake asked */
    if (actor->sched_blocked || actor->sched_running || actor->sched_resume_pending) {
        actor->wait_outcome = *outcome;
        kqvm_scheduler_wake_locked(sched, actor);
    }
    pal_mutex_unlock(sched->mutex);
}

void kqvm_scheduler_wake_wait(kqvm_scheduler_t* sched, kqvm_actor_t* actor, uint64_t wake_id) {
    pal_mutex_lock(sched->mutex);
    if (actor->sched_blocked) {
        /* parked: `wait_wake_id` is readable (its doc comment, actor.h) */
        if (actor->wait_wake_id == wake_id) {
            kqvm_scheduler_wake_locked(sched, actor);
        }
    } else if (actor->sched_running && wake_id > actor->sched_wake_asked_id) {
        /* with its worker: on the way to park on that wait, or past it already, which only its
         * worker can tell (kqvm_scheduler_file_waiting_locked). One wait is kept of those asked,
         * the one the actor may still be in: these wakes come from any thread, late or not, and
         * each names a gate, minted as its await first waits -- the latest minted. */
        actor->sched_wake_asked_id = wake_id;
    }
    pal_mutex_unlock(sched->mutex);
}

void kqvm_actor_end_wait_timed_out(kqvm_scheduler_t* sched, kqvm_actor_t* actor, uint64_t wake_id) {
    kqvm_wait_outcome_t outcome = {0};
    outcome.kind = KQVM_WAIT_TIMED_OUT;
    if (sched == NULL) {   /* no worker: the caller's thread is the one that runs the actor */
        actor->wait_outcome = outcome;
        kqvm_actor_apply_wait_outcome(actor);
        return;
    }
    pal_mutex_lock(sched->mutex);
    if (actor->sched_blocked) {
        if (actor->wait_wake_id == wake_id) {
            actor->wait_outcome = outcome;
            kqvm_scheduler_wake_locked(sched, actor);
        }
    } else if (actor->sched_running) {
        /* with its worker, which decides as it files the actor. Deadlines are delivered one at a
         * time, each after its claim in the registry, and a wait's claim is gone before the actor
         * starts another wait: the last one asked is the one it may still be in. */
        actor->sched_timeout_asked_id = wake_id;
    } else if (actor->sched_resume_pending && actor->wait_wake_id == wake_id) {
        /* woken from that wait already -- by a reply of any actor -- and queued for its resume,
         * which no worker took yet: it resumes on its deadline instead. Dropped here, the
         * deadline would be lost: the actor would look at its futures and wait again, with no
         * timer left to end the wait. */
        actor->wait_outcome = outcome;
    }
    pal_mutex_unlock(sched->mutex);
}

void kqvm_actor_wake_stopped(kqvm_actor_registry_t* reg, kqvm_actor_t* actor, uint64_t correlation_id) {
    kqvm_scheduler_t* sched = kqvm_actor_dispatch_scheduler(reg, actor);
    if (sched != NULL && kqvm_actor_registry_timeout_waiter(reg, correlation_id, actor, 0)) {
        kqvm_scheduler_wake(sched, actor);
    }
}

/* ---- Actor timers (vm/dev 15.15) --------------------------------------------
 * See kqvm_timer_manager_t's own doc comment (actor.h) for the overall
 * design (single background thread + min-heap, lazy cancellation). Lives
 * here rather than actor.c for the same reason kqvm_scheduler_t does: the
 * fire callback needs kqvm_actor_lifecycle_target/kqvm_actor_dispatch_
 * scheduler/kqvm_actor_mailbox_post_and_schedule, all static to this file.
 */

static int kqvm_timer_less(const kqvm_timer_entry_t* a, const kqvm_timer_entry_t* b) {
    if (a->deadline_ns != b->deadline_ns) {
        return a->deadline_ns < b->deadline_ns;
    }
    return a->seq < b->seq;
}

static int kqvm_timer_heap_reserve(kqvm_timer_manager_t* tm, size_t min_capacity) {
    if (tm->heap_capacity >= min_capacity) {
        return 1;
    }
    size_t new_cap = (tm->heap_capacity == 0) ? 8 : tm->heap_capacity * 2;
    if (new_cap < min_capacity) {
        new_cap = min_capacity;
    }
    kqvm_timer_entry_t** grown = (kqvm_timer_entry_t**)pal_alloc(sizeof(kqvm_timer_entry_t*) * new_cap);
    if (grown == NULL) {
        return 0;
    }
    if (tm->heap != NULL) {
        memcpy(grown, tm->heap, sizeof(kqvm_timer_entry_t*) * tm->heap_count);
        pal_free(tm->heap);
    }
    tm->heap = grown;
    tm->heap_capacity = new_cap;
    return 1;
}

/* The monotonic deadline `ms` milliseconds after `now_ns`. A delay is an int64 of
 * milliseconds, up to some 292 million years: one past what nanoseconds hold saturates
 * to the farthest deadline, a timer that never fires, rather than wrapping to a near one. */
static uint64_t kqvm_timer_deadline_after(uint64_t now_ns, uint64_t ms) {
    if (ms > (UINT64_MAX - now_ns) / 1000000ULL) {
        return UINT64_MAX;
    }
    return now_ns + ms * 1000000ULL;
}

/* The next deadline of a periodic timer that fired at `deadline_ns`, on the grid it was armed on:
 * the first `deadline_ns + k * interval` after `now_ns`. A late timer -- a slow fire, an image
 * resumed after its deadline -- fires once for the periods it missed and keeps its grid. */
static uint64_t kqvm_timer_next_on_grid(uint64_t deadline_ns, uint64_t interval_ms, uint64_t now_ns) {
    if (interval_ms == 0 || interval_ms > UINT64_MAX / 1000000ULL) {
        return kqvm_timer_deadline_after(now_ns, interval_ms);
    }
    uint64_t step = interval_ms * 1000000ULL;
    uint64_t k = now_ns >= deadline_ns ? (now_ns - deadline_ns) / step + 1 : 1;
    if (k > (UINT64_MAX - deadline_ns) / step) {
        return UINT64_MAX;
    }
    return deadline_ns + k * step;
}

/* Caller must already hold tm->mutex. */
static int kqvm_timer_heap_push(kqvm_timer_manager_t* tm, kqvm_timer_entry_t* entry) {
    if (!kqvm_timer_heap_reserve(tm, tm->heap_count + 1)) {
        return 0;
    }
    size_t i = tm->heap_count++;
    tm->heap[i] = entry;
    while (i > 0) {
        size_t parent = (i - 1) / 2;
        if (!kqvm_timer_less(tm->heap[i], tm->heap[parent])) {
            break;
        }
        kqvm_timer_entry_t* tmp = tm->heap[i];
        tm->heap[i] = tm->heap[parent];
        tm->heap[parent] = tmp;
        i = parent;
    }
    return 1;
}

/* A user timer's real deadline while the test bench holds the clock: none it reaches while the
 * timer is not due on that clock; due, as far in the past as it is late there, so that the due ones
 * fire at once and in their order. tm->mutex held. */
#define KQVM_TIMER_PARKED (UINT64_MAX - 1u)
static uint64_t kqvm_timer_real_deadline(const kqvm_timer_manager_t* tm, uint64_t manual_deadline_ns) {
    if (manual_deadline_ns > tm->manual_now_ns) {
        return KQVM_TIMER_PARKED;
    }
    uint64_t now = kqvm_clock_monotonic_ns();
    uint64_t late = tm->manual_now_ns - manual_deadline_ns;
    return late < now ? now - late : 0;
}

/* The heap made again after deadlines changed in place. tm->mutex held. */
static void kqvm_timer_heap_rebuild(kqvm_timer_manager_t* tm) {
    size_t n = tm->heap_count;
    tm->heap_count = 0;
    for (size_t i = 0; i < n; i++) {
        (void)kqvm_timer_heap_push(tm, tm->heap[i]);   /* in place: never past `i`, no allocation */
    }
}

/* Caller must already hold tm->mutex. Returns NULL if the heap is empty. */
static kqvm_timer_entry_t* kqvm_timer_heap_pop_min(kqvm_timer_manager_t* tm) {
    if (tm->heap_count == 0) {
        return NULL;
    }
    kqvm_timer_entry_t* top = tm->heap[0];
    tm->heap_count--;
    if (tm->heap_count > 0) {
        tm->heap[0] = tm->heap[tm->heap_count];
        size_t i = 0;
        for (;;) {
            size_t left = 2 * i + 1;
            size_t right = 2 * i + 2;
            size_t smallest = i;
            if (left < tm->heap_count && kqvm_timer_less(tm->heap[left], tm->heap[smallest])) {
                smallest = left;
            }
            if (right < tm->heap_count && kqvm_timer_less(tm->heap[right], tm->heap[smallest])) {
                smallest = right;
            }
            if (smallest == i) {
                break;
            }
            kqvm_timer_entry_t* tmp = tm->heap[i];
            tm->heap[i] = tm->heap[smallest];
            tm->heap[smallest] = tmp;
            i = smallest;
        }
    }
    return top;
}

static int kqvm_timer_active_reserve(kqvm_timer_manager_t* tm, size_t min_capacity) {
    if (tm->active_capacity >= min_capacity) {
        return 1;
    }
    size_t new_cap = (tm->active_capacity == 0) ? 8 : tm->active_capacity * 2;
    if (new_cap < min_capacity) {
        new_cap = min_capacity;
    }
    kqvm_timer_entry_t** grown = (kqvm_timer_entry_t**)pal_alloc(sizeof(kqvm_timer_entry_t*) * new_cap);
    if (grown == NULL) {
        return 0;
    }
    if (tm->active != NULL) {
        memcpy(grown, tm->active, sizeof(kqvm_timer_entry_t*) * tm->active_count);
        pal_free(tm->active);
    }
    tm->active = grown;
    tm->active_capacity = new_cap;
    return 1;
}

/* Caller must already hold tm->mutex. */
static int kqvm_timer_active_add(kqvm_timer_manager_t* tm, kqvm_timer_entry_t* entry) {
    if (!kqvm_timer_active_reserve(tm, tm->active_count + 1)) {
        return 0;
    }
    tm->active[tm->active_count++] = entry;
    return 1;
}

/* Caller must already hold tm->mutex. */
static kqvm_timer_entry_t* kqvm_timer_active_find(kqvm_timer_manager_t* tm, uint64_t actor_id, uint32_t name_idx) {
    for (size_t i = 0; i < tm->active_count; i++) {
        if (tm->active[i]->actor_id == actor_id && tm->active[i]->name_idx == name_idx) {
            return tm->active[i];
        }
    }
    return NULL;
}

/* Swap-remove (active[] is an unordered set, not a queue) -- a no-op if
 * `entry` isn't present. Caller must already hold tm->mutex.
 */
static void kqvm_timer_active_remove(kqvm_timer_manager_t* tm, kqvm_timer_entry_t* entry) {
    for (size_t i = 0; i < tm->active_count; i++) {
        if (tm->active[i] == entry) {
            tm->active[i] = tm->active[tm->active_count - 1];
            tm->active_count--;
            return;
        }
    }
}

static int kqvm_timer_name_reserve(kqvm_timer_manager_t* tm, uint32_t min_capacity) {
    if (tm->name_capacity >= min_capacity) {
        return 1;
    }
    uint32_t new_cap = (tm->name_capacity == 0) ? 8 : tm->name_capacity * 2;
    if (new_cap < min_capacity) {
        new_cap = min_capacity;
    }
    char** grown_names = (char**)pal_alloc(sizeof(char*) * new_cap);
    uint32_t* grown_lens = (uint32_t*)pal_alloc(sizeof(uint32_t) * new_cap);
    if (grown_names == NULL || grown_lens == NULL) {
        pal_free(grown_names);
        pal_free(grown_lens);
        return 0;
    }
    if (tm->names != NULL) {
        memcpy(grown_names, tm->names, sizeof(char*) * tm->name_count);
        memcpy(grown_lens, tm->name_lens, sizeof(uint32_t) * tm->name_count);
        pal_free(tm->names);
        pal_free(tm->name_lens);
    }
    tm->names = grown_names;
    tm->name_lens = grown_lens;
    tm->name_capacity = new_cap;
    return 1;
}

/* Caller must already hold tm->mutex. Returns -1 if `name` was never interned. */
static int kqvm_timer_find_name_idx(kqvm_timer_manager_t* tm, const uint8_t* name, uint32_t name_len) {
    for (uint32_t i = 1; i < tm->name_count; i++) {
        if (tm->name_lens[i] == name_len && memcmp(tm->names[i], name, name_len) == 0) {
            return (int)i;
        }
    }
    return -1;
}

/* Caller must already hold tm->mutex. Returns 0 (allocation failure) or
 * the (already-existing or freshly-interned) index -- never 0 on
 * success, index 0 is the permanent sentinel (kqvm_timer_entry_t.name_idx
 * doc comment, actor.h).
 */
static uint32_t kqvm_timer_intern_name(kqvm_timer_manager_t* tm, const uint8_t* name, uint32_t name_len) {
    int existing = kqvm_timer_find_name_idx(tm, name, name_len);
    if (existing > 0) {
        return (uint32_t)existing;
    }
    if (tm->name_count == 0) {
        if (!kqvm_timer_name_reserve(tm, 1)) {
            return 0;
        }
        tm->names[0] = NULL;
        tm->name_lens[0] = 0;
        tm->name_count = 1;
    }
    if (!kqvm_timer_name_reserve(tm, tm->name_count + 1)) {
        return 0;
    }
    char* copy = (char*)pal_alloc(name_len > 0 ? name_len : 1);
    if (copy == NULL) {
        return 0;
    }
    if (name_len > 0) {
        memcpy(copy, name, name_len);
    }
    uint32_t idx = tm->name_count;
    tm->names[idx] = copy;
    tm->name_lens[idx] = name_len;
    tm->name_count++;
    return idx;
}

/* Wakes a thread blocked in kqvm_scheduler_drain purely because a timer
 * was armed (no messages pending at all) once that armed-count drops:
 * a CANCEL (kqvm_timer_manager_cancel/_cancel_all), with NO message ever
 * posted, and a one-shot FIRE's own `in_flight--`. `in_flight`
 * (kqvm_timer_manager_t's own doc comment, actor.h) keeps
 * `kqvm_timer_manager_has_armed` reporting armed across a one-shot's own
 * `active_count` drop until its message has actually posted
 * (`sched->pending++`) and stays incremented until AFTER that post
 * returns -- but a worker can run the message to completion (`pending--`
 * and its broadcast) before the timer thread gets to `in_flight--`, so
 * that broadcast alone is NOT enough: the decrement wakes drain() again
 * (seen as a ~50% hang of test_actor_timers on Windows). Deliberately
 * does NOT need to notify on a fresh `schedule()` either -- arming only
 * ever makes drain()'s wait condition MORE true, never less, so nothing
 * waiting could be incorrectly kept asleep by skipping it there.
 *
 * Only wakes the registry's DEFAULT scheduler (`reg->scheduler`, read
 * unguarded -- set once before any concurrency begins and never
 * reassigned after, same convention as every other unguarded read of
 * this field) -- main.c never drains a NAMED pool independently (vm/dev 15.10),
 * so this is the only scheduler anything could ever actually be blocked
 * in kqvm_scheduler_drain on today; a named pool drained independently in
 * the future would need this generalized to iterate `named_pools` too.
 */
static void kqvm_timer_manager_notify_change(kqvm_timer_manager_t* tm) {
    kqvm_scheduler_t* sched = tm->registry->scheduler;
    if (sched != NULL) {
        pal_mutex_lock(sched->mutex);
        pal_cond_broadcast(sched->cond);
        pal_mutex_unlock(sched->mutex);
    }
}

/* Timer-thread callback (called OUTSIDE tm->mutex, vm/dev 15.15 -- see
 * kqvm_timer_manager_t's own `in_flight` doc comment, actor.h, for why
 * firing WHILE HOLDING tm->mutex, the obvious way to meet
 * the SAME atomicity requirement, deadlocks against kqvm_scheduler_
 * drain): delivers onTimer(name) to `actor_id`'s mailbox as a
 * completely ordinary message -- NEVER bypasses the mailbox queue, runs
 * in normal FIFO order like any other.
 * Specifically:
 * a stale/destroyed actor id, or a class that doesn't implement
 * `onTimer` at all (lifecycle_target returns 0), is silently a no-op --
 * the SAME "a hook a class doesn't implement is simply never posted"
 * convention every other lifecycle hook already follows (vm/dev 15.6). The
 * `name` argument itself is NOT captured here -- it's materialised
 * lazily, on the RECEIVING actor's own heap, only once this message
 * actually runs (kqvm_actor_begin_message, below) -- keeps heap
 * allocation off the timer thread, which owns no actor heap.
 * A `periodic` timer's firing is not posted while one of it still waits in the
 * mailbox (kqvm_actor_mailbox_post_timer): a hook slower than its period does
 * not pile its firings up ahead of the actor's other messages.
 */
static void kqvm_timer_deliver_fire(kqvm_timer_manager_t* tm, uint64_t actor_id, uint32_t name_idx, uint64_t epoch,
                                    uint64_t due_ns, int periodic) {
    kqvm_actor_registry_t* reg = tm->registry;
    kqvm_actor_t* actor = kqvm_actor_lookup(reg, actor_id);
    if (actor == NULL) {
        return;
    }
    /* Deliberately NOT also checking `actor->cpu.status`/`actor->state`
     * here -- unlike `kqvm_actor_lookup` (reg->mutex-protected), those
     * fields are touched by whichever WORKER currently owns this actor
     * with no lock of their own (safe there only because the scheduler's
     * own sched_running/sched_queued invariant already guarantees "at
     * most one owner at a time" -- this timer thread is never that
     * owner). A TSan run of this file caught exactly that: reading
     * `cpu.status` from here raced a worker's own unsynchronized write
     * in kqvm_actor_begin_message. Every OTHER message-posting call site
     * (ACTOR_CALL, ACTOR_CALL_WAIT/ASYNC's shared setup) already posts
     * unconditionally, the same way, trusting the worker's own dequeue-
     * time check (kqvm_scheduler_worker_main, `actor->cpu.status !=
     * KQVM_STATUS_FAULTED`) -- run under the SAME ownership invariant, so
     * genuinely race-free -- to skip a FAULTED target's message instead
     * of running it. This function now matches that same convention.
     */
    /* Its heap is read under its mailbox_mutex: a stopped actor's is given
     * back, and a stopped actor has no timer left to run. */
    pal_mutex_lock(actor->mailbox_mutex);
    int found = 0;
    uint64_t target = 0;
    if (actor->vm != NULL) {
        /* found when it was made: its VM's tables are its own thread's (kqvm_actor_t.timer_target) */
        target = actor->timer_target;
        found = !actor->heap_released && target != KQVM_ACTOR_NO_HOOK;
    } else if (!actor->heap_released) {
        /* 0 while a restart makes its instance again (kqvm_actor_fresh_instance): nothing to read */
        uint64_t vtable_addr = actor->instance_addr != 0
            ? kqvm_val_decode(KQVM_TYPE_UINT64, actor->mem.buf + actor->instance_addr).as.u64 : 0;
        found = kqvm_actor_hook_target(actor, vtable_addr, "onTimer",
                                           &target);
    }
    /* a bounded mailbox that is full: the firing is dropped and counted ([mailbox] limit) */
    uint32_t limit = actor->supervision != NULL ? actor->supervision->mailbox_limit : 0;
    if (found && limit != 0 && actor->mailbox_counted >= limit) {
        actor->mailbox_dropped++;
        found = 0;
    }
    pal_mutex_unlock(actor->mailbox_mutex);
    if (!found) {
        return;
    }
    /* it arrives at its deadline: an image writes that instant as its first arrival; it runs under
     * the epoch of the instance that armed it only, and after the firings due before it */
    kqvm_scheduler_t* sched = kqvm_actor_dispatch_scheduler(reg, actor);
    if (sched == NULL) {
        kqvm_actor_mailbox_post_timer(actor, target, name_idx, pal_time_wall_ms(), epoch, due_ns, periodic);
        return;
    }
    pal_mutex_lock(sched->mutex);
    if (kqvm_actor_mailbox_post_timer(actor, target, name_idx, pal_time_wall_ms(), epoch, due_ns, periodic)) {
        sched->pending++;
        kqvm_scheduler_enqueue_locked(sched, actor);
    }
    pal_mutex_unlock(sched->mutex);
}

/* Timer-thread callback for an KQVM_TIMER_KIND_INTERNAL_WAIT entry (the
 * deadline of a _timeout await) -- called OUTSIDE tm->mutex, same
 * convention as kqvm_timer_deliver_fire above. Unlike a USER timer, this
 * never posts a message: it tries to atomically CLAIM `correlation_id`
 * (kqvm_actor_registry_timeout_waiter) -- the SAME private gate the
 * waiting actor itself registered against (kqvm_actor_t.await_gate_
 * correlation_id's own doc comment, actor.h). Losing that race (a normal
 * resolution, or the actor's own cleanup on success, already removed the
 * entry) is a silent no-op -- exactly the "whichever happens first wins,
 * exactly once" contract kqvm_actor_registry_timeout_waiter documents.
 * Winning it means this actor is genuinely still waiting: deliver the
 * timeout the same way kqvm_actor_registry_complete_reply delivers an
 * ordinary reply (kqvm_actor_end_wait, on whichever scheduler actually
 * dispatches this actor).
 */
static void kqvm_timer_deliver_timeout(kqvm_timer_manager_t* tm, uint64_t actor_id, uint64_t correlation_id) {
    kqvm_actor_registry_t* reg = tm->registry;
    kqvm_actor_t* actor = kqvm_actor_lookup(reg, actor_id);
    if (actor == NULL) {
        return;
    }
    /* a future awaited `within` a time limit stays valid past it: the waiter says, read under the registry's lock */
    if (!kqvm_actor_registry_timeout_waiter(reg, correlation_id, actor, -1)) {
        return;
    }
    /* The claim is the deadline's, but the actor is not always parked on that wait: one in a
     * `_timeout` await is also woken by the replies of any actor, and may be running -- to look
     * at its futures again, or past the await already. So the end names the wait
     * (kqvm_actor_end_wait_timed_out). */
    kqvm_actor_end_wait_timed_out((actor->pool != NULL) ? actor->pool : reg->scheduler, actor, correlation_id);
}

/* One step of the manager at `now`, `tm->mutex` held: the earliest entry taken when it is due
 * (fired, or dropped when cancelled) -- 1, the lock let go --, else 0 with the lock still held
 * and `*next_deadline` the earliest deadline (UINT64_MAX: none armed), so that a thread can wait
 * for it without missing an entry armed meanwhile. The timer thread's loop, on the machine's
 * clock; the deterministic mode's step (kqvm_det_step), on the virtual one. */
static int kqvm_timer_manager_step_locked(kqvm_timer_manager_t* tm, uint64_t now, uint64_t* next_deadline) {
    if (tm->heap_count == 0) {
        *next_deadline = UINT64_MAX;
        return 0;
    }
    kqvm_timer_entry_t* top = tm->heap[0];
    if (top->cancelled) {
        kqvm_timer_heap_pop_min(tm);
        pal_free(top);
        pal_mutex_unlock(tm->mutex);
        return 1;
    }
    if (top->deadline_ns > now) {
        *next_deadline = top->deadline_ns;
        return 0;
    }

    kqvm_timer_heap_pop_min(tm);
    if (top->cancelled) {
        pal_free(top);
        pal_mutex_unlock(tm->mutex);
        return 1;
    }
    kqvm_timer_entry_kind_t fire_kind = top->kind;
    uint64_t fire_actor_id = top->actor_id;
    uint32_t fire_name_idx = top->name_idx;
    uint64_t fire_epoch = top->epoch;
    uint64_t fire_due_ns = top->deadline_ns;
    int fire_periodic = top->periodic;
    uint64_t fire_correlation_id = top->correlation_id;
    void* fire_payload = top->payload;
    int track_in_flight = 0;
    if (fire_kind == KQVM_TIMER_KIND_USER && top->periodic) {
        tm->next_seq++;
        if (tm->manual) {
            top->manual_deadline_ns = kqvm_timer_next_on_grid(top->manual_deadline_ns, top->interval_ms, tm->manual_now_ns);
            top->deadline_ns = kqvm_timer_real_deadline(tm, top->manual_deadline_ns);
        } else {
            top->deadline_ns = kqvm_timer_next_on_grid(top->deadline_ns, top->interval_ms, now);
        }
        top->seq = tm->next_seq;
        kqvm_timer_heap_push(tm, top); /* re-arm -- active[] already points at this SAME entry, untouched */
    } else if (fire_kind == KQVM_TIMER_KIND_USER) {
        kqvm_timer_active_remove(tm, top);
        /* Keep kqvm_timer_manager_has_armed reporting "armed" across
         * the active_count drop below until the fire's own message
         * has actually landed (in_flight--, after the post) -- see
         * that field's own doc comment (actor.h) for the deadlock
         * this avoids: firing WHILE STILL HOLDING tm->mutex (the
         * obvious way to close the SAME atomicity
         * gap) directly deadlocks against kqvm_scheduler_drain, which
         * acquires `sched->mutex` THEN this manager's `mutex` (the
         * exact reverse order a fire held while posting would need).
         */
        tm->in_flight++;
        track_in_flight = 1;
        pal_free(top);
    } else {
        /* KQVM_TIMER_KIND_INTERNAL_WAIT (and REPLY_DEADLINE): never in active[] and never
         * tracked by in_flight (that field's own doc comment,
         * actor.h) -- it has nothing to do with drain()'s own
         * quiescence, see KQVM_TIMER_KIND_INTERNAL_WAIT's own kind
         * doc comment (actor.h).
         */
        pal_free(top);
    }
    pal_mutex_unlock(tm->mutex);

    /* Fire OUTSIDE tm->mutex -- posting/claiming takes its own locks
     * (registry, mailbox, scheduler), and must never do so while
     * this manager's own mutex is held (see in_flight's own doc
     * comment just above).
     */
    if (fire_kind == KQVM_TIMER_KIND_USER) {
        kqvm_timer_deliver_fire(tm, fire_actor_id, fire_name_idx, fire_epoch, fire_due_ns, fire_periodic);
    } else if (fire_kind == KQVM_TIMER_KIND_REPLY_DEADLINE) {
        kqvm_actor_registry_expire_reply(tm->registry, fire_correlation_id);
    } else if (fire_kind == KQVM_TIMER_KIND_NATIVE_DONE) {
        kqvm_actor_registry_resolve_native_reply(tm->registry, fire_correlation_id, kqvm_val_none(), 0, 0);
    } else if (fire_kind == KQVM_TIMER_KIND_DELIVER) {
        kqvm_actor_deliver_delayed(tm->registry, fire_payload, 1);
        pal_mutex_lock(tm->mutex);
        tm->in_flight--;
        pal_mutex_unlock(tm->mutex);
        kqvm_timer_manager_notify_change(tm);
    } else {
        kqvm_timer_deliver_timeout(tm, fire_actor_id, fire_correlation_id);
    }

    if (track_in_flight) {
        pal_mutex_lock(tm->mutex);
        tm->in_flight--;
        pal_mutex_unlock(tm->mutex);
        /* A worker may run the message (pending-- and its broadcast)
         * BEFORE this decrement: a drain woken by that broadcast still
         * saw in_flight > 0 and went back to sleep, so this drop must
         * wake it again itself. */
        kqvm_timer_manager_notify_change(tm);
    }
    return 1;
}

static void kqvm_timer_manager_run(void* arg) {
    kqvm_timer_manager_t* tm = (kqvm_timer_manager_t*)arg;
    for (;;) {
        pal_mutex_lock(tm->mutex);
        if (!tm->running) {
            pal_mutex_unlock(tm->mutex);
            return;
        }
        uint64_t next_deadline;
        if (kqvm_timer_manager_step_locked(tm, kqvm_clock_monotonic_ns(), &next_deadline)) {
            continue;
        }
        if (next_deadline >= KQVM_TIMER_PARKED) {   /* none, or only timers the test bench's clock holds */
            pal_cond_wait(tm->cond, tm->mutex);
        } else {
            pal_cond_timedwait(tm->cond, tm->mutex, next_deadline);
        }
        pal_mutex_unlock(tm->mutex);
    }
}

int kqvm_timer_manager_init(kqvm_timer_manager_t* tm, kqvm_actor_registry_t* reg) {
    tm->registry = reg;
    tm->mutex = pal_mutex_create();
    tm->cond = pal_cond_create();
    if (tm->mutex == NULL || tm->cond == NULL) {
        pal_mutex_destroy(tm->mutex);
        pal_cond_destroy(tm->cond);
        return 0;
    }
    tm->heap = NULL;
    tm->heap_count = 0;
    tm->heap_capacity = 0;
    tm->active = NULL;
    tm->active_count = 0;
    tm->active_capacity = 0;
    tm->in_flight = 0;
    tm->next_seq = 0;
    tm->manual = 0;
    tm->manual_now_ns = 0;
    tm->running = 0;
    tm->shut_down = 0;
    tm->thread = NULL;
    tm->names = NULL;
    tm->name_lens = NULL;
    tm->name_count = 0;
    tm->name_capacity = 0;
    return 1;
}

int kqvm_timer_manager_start(kqvm_timer_manager_t* tm) {
    pal_mutex_lock(tm->mutex);
    tm->running = 1;
    tm->shut_down = 0;
    pal_mutex_unlock(tm->mutex);
    if (kqvm_det_on()) {
        return 1; /* no thread: kqvm_det_step fires the timers, on the virtual clock */
    }
    tm->thread = pal_thread_create(kqvm_timer_manager_run, tm);
    if (tm->thread == NULL) {
        pal_mutex_lock(tm->mutex);
        tm->running = 0;
        pal_mutex_unlock(tm->mutex);
        return 0;
    }
    return 1;
}

int kqvm_timer_manager_schedule(kqvm_timer_manager_t* tm, uint64_t actor_id, const uint8_t* name,
                                uint32_t name_len, uint64_t interval_ms, int periodic) {
    return kqvm_timer_manager_schedule_delayed(tm, actor_id, name, name_len, interval_ms, periodic, interval_ms);
}

/* Arms the user timer `name` of `actor_id` (replacing one of that name) `delay_ms` from now -- or
 * `late_ms` before now, already due --, `periodic` every `interval_ms` after it; now is the user
 * timers' clock, the test bench's when it is manual. */
static int kqvm_timer_schedule_at(kqvm_timer_manager_t* tm, uint64_t actor_id, const uint8_t* name, uint32_t name_len,
                                 uint64_t interval_ms, int periodic, uint64_t delay_ms, uint64_t late_ms) {
    /* the arming instance's epoch, read before this manager's lock (the registry's is taken inside) */
    kqvm_actor_t* armer = tm->registry != NULL ? kqvm_actor_lookup(tm->registry, actor_id) : NULL;
    uint64_t epoch = armer != NULL ? kqvm_actor_epoch_of(armer) : 0;
    pal_mutex_lock(tm->mutex);
    if (tm->shut_down) {
        /* The end of the program (main.c): the timer thread is gone. A timer
         * armed now -- by an `onStop` -- would never fire and never be
         * cancelled, and the last drain would wait for it for good. */
        pal_mutex_unlock(tm->mutex);
        return 1;
    }
    uint32_t name_idx = kqvm_timer_intern_name(tm, name, name_len);
    if (name_idx == 0) {
        pal_mutex_unlock(tm->mutex);
        return 0;
    }

    kqvm_timer_entry_t* existing = kqvm_timer_active_find(tm, actor_id, name_idx);
    if (existing != NULL) {
        existing->cancelled = 1;
        kqvm_timer_active_remove(tm, existing);
    }

    uint64_t now = tm->manual ? tm->manual_now_ns : kqvm_clock_monotonic_ns();
    uint64_t deadline_ns;
    if (late_ms > 0) {
        uint64_t late_ns = late_ms > now / 1000000ULL ? now : late_ms * 1000000ULL;
        deadline_ns = now - late_ns;
    } else {
        deadline_ns = kqvm_timer_deadline_after(now, delay_ms);
    }
    kqvm_timer_entry_t* entry = (kqvm_timer_entry_t*)pal_alloc(sizeof(kqvm_timer_entry_t));
    if (entry == NULL) {
        pal_mutex_unlock(tm->mutex);
        return 0;
    }
    entry->kind = KQVM_TIMER_KIND_USER;
    entry->actor_id = actor_id;
    entry->name_idx = name_idx;
    entry->epoch = epoch;
    entry->correlation_id = 0;
    entry->interval_ms = interval_ms;
    entry->periodic = periodic;
    tm->next_seq++;
    entry->seq = tm->next_seq;
    entry->manual_deadline_ns = deadline_ns;
    entry->deadline_ns = tm->manual ? kqvm_timer_real_deadline(tm, deadline_ns) : deadline_ns;
    entry->cancelled = 0;
    entry->payload = NULL;

    if (!kqvm_timer_active_add(tm, entry) || !kqvm_timer_heap_push(tm, entry)) {
        pal_free(entry);
        pal_mutex_unlock(tm->mutex);
        return 0;
    }
    pal_cond_broadcast(tm->cond); /* this might be the new soonest deadline -- wake the run loop to re-check */
    pal_mutex_unlock(tm->mutex);
    return 1;
}

int kqvm_timer_manager_schedule_delayed(kqvm_timer_manager_t* tm, uint64_t actor_id, const uint8_t* name,
                                        uint32_t name_len, uint64_t interval_ms, int periodic, uint64_t first_ms) {
    return kqvm_timer_schedule_at(tm, actor_id, name, name_len, interval_ms, periodic, first_ms, 0);
}

int kqvm_timer_manager_schedule_late(kqvm_timer_manager_t* tm, uint64_t actor_id, const uint8_t* name,
                                     uint32_t name_len, uint64_t interval_ms, int periodic, uint64_t late_ms) {
    return kqvm_timer_schedule_at(tm, actor_id, name, name_len, interval_ms, periodic, 0, late_ms);
}

int kqvm_timer_manager_fire_due(kqvm_timer_manager_t* tm, uint64_t actor_id, const uint8_t* name, uint32_t name_len,
                                uint64_t late_ms) {
    if (kqvm_det_on()) {
        /* the deterministic mode fires on its virtual clock, between messages */
        return kqvm_timer_manager_schedule_late(tm, actor_id, name, name_len, 0, 0, late_ms);
    }
    kqvm_actor_t* armer = tm->registry != NULL ? kqvm_actor_lookup(tm->registry, actor_id) : NULL;
    uint64_t epoch = armer != NULL ? kqvm_actor_epoch_of(armer) : 0;
    pal_mutex_lock(tm->mutex);
    if (tm->manual) {
        /* the test bench's clock decides when it is due */
        pal_mutex_unlock(tm->mutex);
        return kqvm_timer_manager_schedule_late(tm, actor_id, name, name_len, 0, 0, late_ms);
    }
    if (tm->shut_down) {
        pal_mutex_unlock(tm->mutex);
        return 1;
    }
    uint32_t name_idx = kqvm_timer_intern_name(tm, name, name_len);
    if (name_idx == 0) {
        pal_mutex_unlock(tm->mutex);
        return 0;
    }
    kqvm_timer_entry_t* existing = kqvm_timer_active_find(tm, actor_id, name_idx);
    if (existing != NULL) {
        existing->cancelled = 1;      /* replaced, as an arming replaces it */
        kqvm_timer_active_remove(tm, existing);
    }
    uint64_t now = kqvm_clock_monotonic_ns();
    uint64_t late_ns = late_ms > now / 1000000ULL ? now : late_ms * 1000000ULL;
    pal_mutex_unlock(tm->mutex);
    kqvm_timer_deliver_fire(tm, actor_id, name_idx, epoch, now - late_ns, 0);
    if (existing != NULL) {
        kqvm_timer_manager_notify_change(tm);
    }
    return 1;
}

/* The user timers' deadlines again from the test bench's clock, the heap made again and its thread
 * woken. tm->mutex held. */
static void kqvm_timer_manual_refresh(kqvm_timer_manager_t* tm) {
    for (size_t i = 0; i < tm->active_count; i++) {
        kqvm_timer_entry_t* e = tm->active[i];
        if (e->kind == KQVM_TIMER_KIND_USER) {
            e->deadline_ns = kqvm_timer_real_deadline(tm, e->manual_deadline_ns);
        }
    }
    kqvm_timer_heap_rebuild(tm);
    pal_cond_broadcast(tm->cond);
}

void kqvm_timer_manager_set_manual(kqvm_timer_manager_t* tm) {
    pal_mutex_lock(tm->mutex);
    if (!tm->manual) {
        tm->manual = 1;
        tm->manual_now_ns = kqvm_clock_monotonic_ns();
        for (size_t i = 0; i < tm->active_count; i++) {
            tm->active[i]->manual_deadline_ns = tm->active[i]->deadline_ns;
        }
        kqvm_timer_manual_refresh(tm);
    }
    pal_mutex_unlock(tm->mutex);
}

void kqvm_timer_manager_advance(kqvm_timer_manager_t* tm, uint64_t ms) {
    pal_mutex_lock(tm->mutex);
    if (tm->manual) {
        uint64_t step = ms > (UINT64_MAX - tm->manual_now_ns) / 1000000ULL ? UINT64_MAX - tm->manual_now_ns : ms * 1000000ULL;
        tm->manual_now_ns += step;
        kqvm_timer_manual_refresh(tm);
    }
    pal_mutex_unlock(tm->mutex);
}


int kqvm_timer_manager_arm_internal_wait(kqvm_timer_manager_t* tm, uint64_t actor_id, uint64_t correlation_id,
                                         uint64_t deadline_ns) {
    pal_mutex_lock(tm->mutex);
    kqvm_timer_entry_t* entry = (kqvm_timer_entry_t*)pal_alloc(sizeof(kqvm_timer_entry_t));
    if (entry == NULL) {
        pal_mutex_unlock(tm->mutex);
        return 0;
    }
    entry->kind = KQVM_TIMER_KIND_INTERNAL_WAIT;
    entry->actor_id = actor_id;
    entry->name_idx = 0;
    entry->correlation_id = correlation_id;
    entry->interval_ms = 0;
    entry->periodic = 0;
    entry->deadline_ns = deadline_ns;
    tm->next_seq++;
    entry->seq = tm->next_seq;
    entry->cancelled = 0;
    entry->payload = NULL;
    /* Deliberately NOT kqvm_timer_active_add -- see KQVM_TIMER_KIND_
     * INTERNAL_WAIT's own kind doc comment (actor.h): it's never tracked
     * in active[], never counted by has_armed, and never lazily
     * cancelled -- kqvm_actor_registry_timeout_waiter's own atomic claim
     * against `correlation_id` is what decides whether this fire does
     * anything at all, not this manager's own bookkeeping.
     */
    if (!kqvm_timer_heap_push(tm, entry)) {
        pal_free(entry);
        pal_mutex_unlock(tm->mutex);
        return 0;
    }
    pal_cond_broadcast(tm->cond);
    pal_mutex_unlock(tm->mutex);
    return 1;
}

static int kqvm_timer_manager_arm_correlation(kqvm_timer_manager_t* tm, kqvm_timer_entry_kind_t kind,
                                             uint64_t correlation_id, uint64_t deadline_ns);

int kqvm_timer_manager_arm_reply_deadline(kqvm_timer_manager_t* tm, uint64_t correlation_id, uint64_t deadline_ns) {
    return kqvm_timer_manager_arm_correlation(tm, KQVM_TIMER_KIND_REPLY_DEADLINE, correlation_id, deadline_ns);
}

int kqvm_timer_manager_arm_native_done(kqvm_timer_manager_t* tm, uint64_t correlation_id, uint64_t deadline_ns) {
    return kqvm_timer_manager_arm_correlation(tm, KQVM_TIMER_KIND_NATIVE_DONE, correlation_id, deadline_ns);
}

int kqvm_timer_manager_arm_delivery(kqvm_timer_manager_t* tm, void* delivery, uint64_t deadline_ns) {
    pal_mutex_lock(tm->mutex);
    if (tm->shut_down) {
        pal_mutex_unlock(tm->mutex);
        return 0;
    }
    kqvm_timer_entry_t* entry = (kqvm_timer_entry_t*)pal_alloc(sizeof(kqvm_timer_entry_t));
    if (entry == NULL) {
        pal_mutex_unlock(tm->mutex);
        return 0;
    }
    memset(entry, 0, sizeof *entry);
    entry->kind = KQVM_TIMER_KIND_DELIVER;
    entry->deadline_ns = deadline_ns;
    tm->next_seq++;
    entry->seq = tm->next_seq;
    entry->payload = delivery;
    if (!kqvm_timer_heap_push(tm, entry)) {
        pal_free(entry);
        pal_mutex_unlock(tm->mutex);
        return 0;
    }
    tm->in_flight++;                     /* held: the program's end waits for it (kqvm_timer_manager_has_armed) */
    pal_cond_broadcast(tm->cond);
    pal_mutex_unlock(tm->mutex);
    return 1;
}

/* An unnamed one-shot entry of `kind` on `correlation_id`, never in active[]. */
static int kqvm_timer_manager_arm_correlation(kqvm_timer_manager_t* tm, kqvm_timer_entry_kind_t kind,
                                             uint64_t correlation_id, uint64_t deadline_ns) {
    pal_mutex_lock(tm->mutex);
    if (tm->shut_down) {
        pal_mutex_unlock(tm->mutex);
        return 1;
    }
    kqvm_timer_entry_t* entry = (kqvm_timer_entry_t*)pal_alloc(sizeof(kqvm_timer_entry_t));
    if (entry == NULL) {
        pal_mutex_unlock(tm->mutex);
        return 0;
    }
    entry->kind = kind;
    entry->actor_id = 0;
    entry->name_idx = 0;
    entry->correlation_id = correlation_id;
    entry->interval_ms = 0;
    entry->periodic = 0;
    entry->deadline_ns = deadline_ns;
    tm->next_seq++;
    entry->seq = tm->next_seq;
    entry->cancelled = 0;
    entry->payload = NULL;
    if (!kqvm_timer_heap_push(tm, entry)) {
        pal_free(entry);
        pal_mutex_unlock(tm->mutex);
        return 0;
    }
    pal_cond_broadcast(tm->cond);
    pal_mutex_unlock(tm->mutex);
    return 1;
}

int kqvm_timer_manager_cancel(kqvm_timer_manager_t* tm, uint64_t actor_id, const uint8_t* name, uint32_t name_len) {
    pal_mutex_lock(tm->mutex);
    int name_idx = kqvm_timer_find_name_idx(tm, name, name_len);
    kqvm_timer_entry_t* entry = (name_idx < 0) ? NULL : kqvm_timer_active_find(tm, actor_id, (uint32_t)name_idx);
    if (entry == NULL) {
        pal_mutex_unlock(tm->mutex);
        return 0;
    }
    entry->cancelled = 1;
    kqvm_timer_active_remove(tm, entry);
    pal_cond_broadcast(tm->cond);
    pal_mutex_unlock(tm->mutex);
    kqvm_timer_manager_notify_change(tm);
    return 1;
}

uint32_t kqvm_timer_manager_cancel_all(kqvm_timer_manager_t* tm, uint64_t actor_id) {
    pal_mutex_lock(tm->mutex);
    uint32_t count = 0;
    for (size_t i = 0; i < tm->active_count;) {
        if (tm->active[i]->actor_id == actor_id) {
            tm->active[i]->cancelled = 1;
            tm->active[i] = tm->active[tm->active_count - 1];
            tm->active_count--;
            count++;
        } else {
            i++;
        }
    }
    if (count > 0) {
        pal_cond_broadcast(tm->cond);
    }
    pal_mutex_unlock(tm->mutex);
    if (count > 0) {
        kqvm_timer_manager_notify_change(tm);
    }
    return count;
}

uint32_t kqvm_timer_manager_count(kqvm_timer_manager_t* tm, uint64_t actor_id) {
    pal_mutex_lock(tm->mutex);
    uint32_t count = 0;
    for (size_t i = 0; i < tm->active_count; i++) {
        if (tm->active[i]->actor_id == actor_id) {
            count++;
        }
    }
    pal_mutex_unlock(tm->mutex);
    return count;
}

int kqvm_timer_manager_has(kqvm_timer_manager_t* tm, uint64_t actor_id, const uint8_t* name, uint32_t name_len) {
    pal_mutex_lock(tm->mutex);
    int name_idx = kqvm_timer_find_name_idx(tm, name, name_len);
    int found = (name_idx >= 0) && (kqvm_timer_active_find(tm, actor_id, (uint32_t)name_idx) != NULL);
    pal_mutex_unlock(tm->mutex);
    return found;
}

int kqvm_timer_manager_has_armed(kqvm_timer_manager_t* tm) {
    if (tm == NULL) {
        return 0;
    }
    pal_mutex_lock(tm->mutex);
    int armed = (tm->active_count > 0) || (tm->in_flight > 0);
    pal_mutex_unlock(tm->mutex);
    return armed;
}

int kqvm_timer_manager_get_name(kqvm_timer_manager_t* tm, uint32_t name_idx, const uint8_t** out_name,
                                uint32_t* out_name_len) {
    pal_mutex_lock(tm->mutex);
    if (name_idx == 0 || name_idx >= tm->name_count) {
        pal_mutex_unlock(tm->mutex);
        return 0;
    }
    *out_name = (const uint8_t*)tm->names[name_idx];
    *out_name_len = tm->name_lens[name_idx];
    pal_mutex_unlock(tm->mutex);
    return 1;
}

void kqvm_timer_manager_shutdown(kqvm_timer_manager_t* tm) {
    pal_mutex_lock(tm->mutex);
    tm->running = 0;
    tm->shut_down = 1;
    for (size_t i = 0; i < tm->heap_count; i++) {
        if (tm->heap[i]->kind == KQVM_TIMER_KIND_DELIVER && tm->heap[i]->payload != NULL) {
            kqvm_actor_deliver_delayed(tm->registry, tm->heap[i]->payload, 0);   /* a message still held */
        }
        pal_free(tm->heap[i]);
    }
    tm->heap_count = 0;
    tm->active_count = 0; /* every live entry was already freed above via heap[] -- active[] holds the SAME pointers */
    pal_cond_broadcast(tm->cond);
    pal_mutex_unlock(tm->mutex);

    if (tm->thread != NULL) {
        pal_thread_join(tm->thread);
    }
    tm->thread = NULL;
}

void kqvm_timer_manager_destroy(kqvm_timer_manager_t* tm) {
    if (tm->heap != NULL) {
        pal_free(tm->heap);
        tm->heap = NULL;
    }
    tm->heap_count = 0;
    tm->heap_capacity = 0;
    if (tm->active != NULL) {
        pal_free(tm->active);
        tm->active = NULL;
    }
    tm->active_count = 0;
    tm->active_capacity = 0;
    if (tm->names != NULL) {
        for (uint32_t i = 0; i < tm->name_count; i++) {
            if (tm->names[i] != NULL) {
                pal_free(tm->names[i]);
            }
        }
        pal_free(tm->names);
        tm->names = NULL;
    }
    if (tm->name_lens != NULL) {
        pal_free(tm->name_lens);
        tm->name_lens = NULL;
    }
    tm->name_count = 0;
    tm->name_capacity = 0;
    pal_mutex_destroy(tm->mutex);
    pal_cond_destroy(tm->cond);
    tm->mutex = NULL;
    tm->cond = NULL;
    if (tm->registry != NULL && tm->registry->timers == tm) {
        tm->registry->timers = NULL;
    }
}

/* ---- The deterministic mode's engine ---------------------------------------
 *
 * Under `kqvm --deterministic` no worker, timer or restart thread runs: the thread that waits --
 * root for a reply, or for the end of the program -- runs the program itself, one step at a
 * time, and the steps are the same on every run of the same seed. */

/* Fires what is due at `now`: a timer, else a deferred restart. 1 when one was; else 0, with the
 * earliest deadline of each in `*next_timer` and `*next_restart` (UINT64_MAX: none). */
static int kqvm_det_fire_due(kqvm_actor_registry_t* reg, uint64_t now, uint64_t* next_timer, uint64_t* next_restart) {
    *next_timer = UINT64_MAX;
    *next_restart = UINT64_MAX;
    kqvm_timer_manager_t* tm = reg->timers;
    if (tm != NULL) {
        pal_mutex_lock(tm->mutex);
        if (kqvm_timer_manager_step_locked(tm, now, next_timer)) {
            if (g_kqvm_det_logging) kqvm_det_log("timer");
            return 1;
        }
        if (*next_timer >= KQVM_TIMER_PARKED) {
            *next_timer = UINT64_MAX;     /* a timer the test bench's clock holds: nothing to wait for */
        }
        pal_mutex_unlock(tm->mutex);
    }
    kqvm_restart_scheduler_t* rs = reg->restarts;
    if (rs != NULL && rs->mutex != NULL) {
        pal_mutex_lock(rs->mutex);
        if (kqvm_restart_scheduler_step_locked(rs, now, next_restart)) {
            if (g_kqvm_det_logging) kqvm_det_log("restart");
            return 1;
        }
        pal_mutex_unlock(rs->mutex);
    }
    return 0;
}

/* The schedulers of the run: the default one, then each named pool, in the order they were made. */
static size_t kqvm_det_schedulers(kqvm_actor_registry_t* reg, kqvm_scheduler_t** out, size_t cap) {
    size_t n = 0;
    if (reg->scheduler != NULL && n < cap) {
        out[n++] = reg->scheduler;
    }
    pal_mutex_lock(reg->mutex);
    for (size_t i = 0; i < reg->named_pool_count && n < cap; i++) {
        if (reg->named_pools[i].owns_sched && reg->named_pools[i].sched != NULL) {
            out[n++] = (kqvm_scheduler_t*)reg->named_pools[i].sched;
        }
    }
    pal_mutex_unlock(reg->mutex);
    return n;
}

/* Runs one step of an actor that is ready, drawn from the seed among every pool's ready actors:
 * 1 when one ran, 0 when none is ready. */
static int kqvm_det_run_ready(kqvm_actor_registry_t* reg) {
    kqvm_scheduler_t* scheds[64];
    size_t sched_count = kqvm_det_schedulers(reg, scheds, sizeof scheds / sizeof scheds[0]);
    size_t total = 0;
    for (size_t i = 0; i < sched_count; i++) {
        pal_mutex_lock(scheds[i]->mutex);
        for (kqvm_actor_t* a = scheds[i]->run_queue_head; a != NULL; a = a->sched_next) {
            total++;
        }
        pal_mutex_unlock(scheds[i]->mutex);
    }
    if (total == 0) {
        return 0;
    }
    uint64_t k = kqvm_det_next(KQVM_DET_STREAM_SCHEDULE) % total;
    for (size_t i = 0; i < sched_count; i++) {
        kqvm_scheduler_t* sched = scheds[i];
        pal_mutex_lock(sched->mutex);
        kqvm_actor_t* prev = NULL;
        for (kqvm_actor_t* a = sched->run_queue_head; a != NULL; prev = a, a = a->sched_next) {
            if (k-- != 0) {
                continue;
            }
            int resume, stopped;
            kqvm_scheduler_take_locked(sched, prev, a, &resume, &stopped);
            pal_mutex_unlock(sched->mutex);
            if (g_kqvm_det_logging) kqvm_det_log("%s actor %llu of %zu ready", resume ? "resume" : "run",
                                               (unsigned long long)a->id, total);
            kqvm_scheduler_run_taken(sched, a, resume, stopped);
            return 1;
        }
        pal_mutex_unlock(sched->mutex);
    }
    return 0;
}

/* The deadline kqvm_det_step saw when it answered 2: how far the clock may follow the machine's. */
static uint64_t g_kqvm_det_next_deadline = UINT64_MAX;

int kqvm_det_step(kqvm_actor_registry_t* reg, uint64_t limit_ns) {
    uint64_t next_timer, next_restart;
    if (kqvm_det_fire_due(reg, kqvm_clock_monotonic_ns(), &next_timer, &next_restart)) {
        return 1;
    }
    if (kqvm_det_run_ready(reg)) {
        return 1;
    }
    /* every actor waits: the clock moves to what comes first, the next deadline or the waiter's */
    uint64_t next = next_timer < next_restart ? next_timer : next_restart;
    if (next > limit_ns) {
        next = limit_ns;
    }
    if (kqvm_det_external_pending()) {
        g_kqvm_det_next_deadline = next;
        return 2; /* an actor waits for the outside: the clock follows the machine's until `next` */
    }
    if (next == UINT64_MAX) {
        return 0;
    }
    kqvm_det_clock_advance_to(next);
    if (g_kqvm_det_logging) kqvm_det_log("clock");
    return 1;
}

static void kqvm_det_wait_with(kqvm_actor_registry_t* reg, uint64_t deadline_ns, int has_seen, uint64_t seen) {
    int stepped = kqvm_det_step(reg, deadline_ns == 0 ? UINT64_MAX : deadline_ns);
    if (stepped == 2) {
        /* A blocking call's thread ends it and wakes the replies' waiters: a short real wait, the
         * virtual clock moved by the time it took -- while the outside is waited for, the run's time
         * is the machine's (a timeout around a call that never answers still expires), never past
         * the next deadline, which the next step fires. */
        uint64_t now = kqvm_clock_monotonic_ns();
        uint64_t gap = g_kqvm_det_next_deadline > now ? g_kqvm_det_next_deadline - now : 0;
        uint64_t slice = gap < 5000000ULL ? gap : 5000000ULL;
        uint64_t t0 = pal_time_monotonic_ns();
        if (slice > 0) {
            pal_mutex_lock(reg->mutex);
            /* a change announced since the waiter looked: no wait, the waiter looks again */
            if (!has_seen || reg->reply_generation == seen) {
                pal_cond_timedwait(reg->reply_cond, reg->mutex, t0 + slice);
            }
            pal_mutex_unlock(reg->mutex);
        }
        uint64_t spent = pal_time_monotonic_ns() - t0;
        kqvm_det_clock_advance_by(spent < gap ? spent : gap);
        return;
    }
    if (stepped) {
        return;
    }
    /* Nothing can run and nothing is due: without the mode the program would wait forever. */
    fprintf(stderr, "kqvm: deterministic run (seed %llu): every actor waits and nothing is due\n",
            (unsigned long long)kqvm_det_seed());
    fflush(stderr);
    exit(1);
}

void kqvm_det_wait(kqvm_actor_registry_t* reg, uint64_t deadline_ns) {
    kqvm_det_wait_with(reg, deadline_ns, 0, 0);
}

void kqvm_det_wait_since(kqvm_actor_registry_t* reg, uint64_t deadline_ns, uint64_t seen) {
    kqvm_det_wait_with(reg, deadline_ns, 1, seen);
}
