/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* rt_reply.c -- the reply call (`async a.m(x) replyto self.k`, spec 11.3).
 *
 * The call is an ordinary `async` message (ACALLA), whose future the native actor_reply_to
 * routes: the registry keeps the reply, resolved, under its correlation, and posts to the
 * caller a message to its method `k`, whose one argument is that future. `await` on it in the
 * method returns at once -- the value, or the callee's exception -- by the path of any future
 * (FWAIT). Nothing waits meanwhile: the caller goes on with its other messages.
 *
 * The message is an application message: onBeforeMessage/onAfterMessage wrap it as any other
 * (spec 11.6 rule 1). It is posted outside the mailbox's bound and never dropped for room (it is
 * the caller's own answer, which no one could ask for again), as a watcher's `gone` is. */
#include "kqvm/actor.h"
#include "kqvm/actor_glue.h"
#include "kqvm/pal.h"
#include "runtime_internal.h"

void kqvm_actor_post_reply(kqvm_actor_registry_t* reg, uint64_t actor_id, uint64_t method_id, uint64_t correlation_id) {
    if (reg == NULL) {
        return;
    }
    kqvm_actor_t* caller = kqvm_actor_lookup(reg, actor_id);
    if (caller == NULL) {
        /* the caller is gone: its future stays in the registry, a failure it holds reported at
         * the end of the program as any future never awaited */
        return;
    }
    kqvm_val_t future;
    future.tag = KQVM_TYPE_FUTURE;
    future.as.u64 = correlation_id;
    kqvm_scheduler_t* sched = kqvm_actor_dispatch_scheduler(reg, caller);
    if (sched == NULL) {
        (void)kqvm_actor_mailbox_post(caller, method_id, &future, 1, KQVM_ACTOR_NO_SENDER, KQVM_ACTOR_MSG_CALL, 0, 0, 0);
        return;
    }
    pal_mutex_lock(sched->mutex);
    if (kqvm_actor_mailbox_post(caller, method_id, &future, 1, KQVM_ACTOR_NO_SENDER, KQVM_ACTOR_MSG_CALL, 0, 0, 0)) {
        sched->pending++;
        kqvm_scheduler_enqueue_locked(sched, caller);
    }
    pal_mutex_unlock(sched->mutex);
}
