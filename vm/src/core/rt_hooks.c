/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* Running an actor's message: its hooks (onBeforeMessage / onAfterMessage, spec 11.6), onError,
 * the replies, waiting on a correlation, and the single-threaded scheduler's loop.
 * Part of the runtime (runtime.c and the rt_*.c beside it); what the parts share is in
 * runtime_internal.h. */
#include "kqvm/call_context.h"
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
#include "kqvm/opcode.h"
#include "kqvm/pal.h"
#include "kqvm/remote.h"
#include "runtime_internal.h"

/* ---- onBeforeMessage / onAfterMessage (spec 11.6 rule 1, guide 43) ----------
 * The two hooks wrap every APPLICATION message handler, never a lifecycle
 * message (init, onStart, onTimer, onError...), with the handler's compiled
 * name ("Class@method") and, after, whether it
 * completed. root's Actor declares both with an empty body: an actor whose
 * class does not override a hook never calls it -- the targets are resolved
 * once per actor, at its first application message, and the common case costs
 * one comparison per message afterwards. */

/* The class that implements `hook` for an instance of `class_id` (its own
 * methods first, then its parents in order), 0 if none. */
static kqvm_type_id_t kqvm_actor_hook_impl_class(const kqvm_rtti_table_t* rtti, kqvm_type_id_t class_id, const char* hook) {
    const kqvm_type_desc_t* desc = kqvm_rtti_get(rtti, class_id);
    if (desc == NULL || desc->kind != KQVM_TDK_CLASS) {
        return 0;
    }
    for (uint32_t i = 0; i < desc->method_count; i++) {
        const char* name = kqvm_rtti_string(rtti, desc->methods[i].name_idx);
        if ((desc->methods[i].modifiers & KQVM_MODIFIER_VIRTUAL) && name != NULL && kqvm_name_matches_hook(name, hook)) {
            return class_id;
        }
    }
    for (uint32_t i = 0; i < desc->parent_count; i++) {
        kqvm_type_id_t impl = kqvm_actor_hook_impl_class(rtti, desc->parent_type_ids[i], hook);
        if (impl != 0) {
            return impl;
        }
    }
    return 0;
}

/* The topmost class of `class_id`'s ancestry that declares `hook` (root's
 * Actor for a real program, with its empty body), 0 if none declares it. */
static kqvm_type_id_t kqvm_actor_hook_root_declarer(const kqvm_rtti_table_t* rtti, kqvm_type_id_t class_id, const char* hook) {
    const kqvm_type_desc_t* desc = kqvm_rtti_get(rtti, class_id);
    if (desc == NULL || desc->kind != KQVM_TDK_CLASS) {
        return 0;
    }
    for (uint32_t i = 0; i < desc->parent_count; i++) {
        kqvm_type_id_t root = kqvm_actor_hook_root_declarer(rtti, desc->parent_type_ids[i], hook);
        if (root != 0) {
            return root;
        }
    }
    return kqvm_actor_hook_impl_class(rtti, class_id, hook) == class_id ? class_id : 0;
}

/* Resolves the hooks' targets for `actor` once: a hook the class overrides below its root
 * declarer, else KQVM_ACTOR_NO_HOOK. */
static void kqvm_actor_resolve_message_hooks(kqvm_actor_t* actor) {
    static const char* const names[4] = { "onBeforeMessage", "onAfterMessage", "onBeforeAwait", "onFailure" };
    uint64_t* targets[4] = { &actor->hook_before, &actor->hook_after, &actor->hook_before_await, &actor->hook_failure };
    const kqvm_rtti_table_t* rtti = actor->cpu.rtti;
    uint64_t vtable_addr = kqvm_actor_hook_vtable(actor);
    for (int h = 0; h < 4; h++) {
        *targets[h] = KQVM_ACTOR_NO_HOOK;
        kqvm_type_id_t impl = kqvm_actor_hook_impl_class(rtti, actor->class_type_id, names[h]);
        kqvm_type_id_t root = kqvm_actor_hook_root_declarer(rtti, actor->class_type_id, names[h]);
        /* not overridden: the root declarer's empty body is never called */
        if (impl == 0 || impl == root) {
            continue;
        }
        uint64_t target;
        if (kqvm_actor_hook_target(actor, vtable_addr, names[h], &target)) {
            *targets[h] = target;
        }
    }
    actor->hooks_resolved = 1;
}

uint64_t kqvm_actor_before_await_target(kqvm_actor_t* actor) {
    if (!actor->hooks_resolved) {
        kqvm_actor_resolve_message_hooks(actor);
    }
    return actor->hook_before_await;
}

/* Saves into actor->hook_wait the in-flight message's state a hook's frame stands in for. */
static void kqvm_actor_hook_save(kqvm_actor_t* actor) {
    kqvm_cpu_t* cpu = &actor->cpu;
    actor->hook_wait.status = cpu->status;
    actor->hook_wait.fault_opcode = cpu->fault_opcode;
    actor->hook_wait.sender = cpu->current_sender;
    actor->hook_wait.exc = cpu->last_uncaught_exc_addr;
    actor->hook_wait.expects_reply = actor->msg_expects_reply;
    actor->hook_wait.is_signal = actor->msg_is_signal;
    actor->hook_wait.signal_type = actor->msg_signal_type;
    actor->hook_wait.signal_rank = actor->msg_signal_rank;
    actor->hook_wait.return_type = actor->msg_return_type;
    actor->hook_wait.reply_slot_addr = actor->msg_reply_slot_addr;
    actor->hook_wait.correlation_id = actor->msg_correlation_id;
    actor->hook_wait.remote_link = actor->msg_remote_link;
    actor->hook_wait.remote_correlation = actor->msg_remote_correlation;
    actor->hook_wait.is_lifecycle = actor->msg_is_lifecycle;
    actor->hook_wait.fn_name_idx = actor->msg_fn_name_idx;
    actor->hook_wait.fn_names = actor->msg_fn_names;
}

/* Ends the hook that ran or waited (kqvm_actor_run_hook_sync): the message's state given back,
 * the hook's roots let go (its `method` argument's, `name_slot`, then the message's exception's).
 * Returns 1 when the hook completed, 0 when it raised or faulted, with its uncaught exception
 * (0 if none) in *out_exc. */
int kqvm_actor_hook_end(kqvm_actor_t* actor, uint64_t* out_exc) {
    kqvm_cpu_t* cpu = &actor->cpu;
    int ok = cpu->status == KQVM_STATUS_RUNNING;
    /* lang.actor.stop reached the hook: its message ends where it stood, whatever state it had */
    int terminated = cpu->status == KQVM_STATUS_TERMINATED;
    *out_exc = ok ? 0 : cpu->last_uncaught_exc_addr;
    uint64_t exc = actor->hook_wait.exc;
    if (actor->hook_wait.exc_slot >= 0) {
        exc = kqvm_cpu_root_get(cpu, actor->hook_wait.exc_slot);   /* where a compaction moved it */
        kqvm_cpu_root_pop(cpu, 1);
    }
    if (actor->hook_wait.name_slot >= 0) {
        kqvm_cpu_root_pop(cpu, 1);
    }
    actor->hook_wait.step = 0;
    cpu->status = actor->hook_wait.status;
    cpu->fault_opcode = actor->hook_wait.fault_opcode;
    cpu->current_sender = actor->hook_wait.sender;
    cpu->last_uncaught_exc_addr = exc;
    actor->msg_expects_reply = actor->hook_wait.expects_reply;
    actor->msg_is_signal = actor->hook_wait.is_signal;
    actor->msg_signal_type = actor->hook_wait.signal_type;
    actor->msg_signal_rank = actor->hook_wait.signal_rank;
    actor->msg_return_type = actor->hook_wait.return_type;
    actor->msg_reply_slot_addr = actor->hook_wait.reply_slot_addr;
    actor->msg_correlation_id = actor->hook_wait.correlation_id;
    actor->msg_remote_link = actor->hook_wait.remote_link;
    actor->msg_remote_correlation = actor->hook_wait.remote_correlation;
    actor->msg_is_lifecycle = actor->hook_wait.is_lifecycle;
    actor->msg_fn_name_idx = actor->hook_wait.fn_name_idx;
    actor->msg_fn_names = actor->hook_wait.fn_names;
    if (terminated) {
        cpu->status = KQVM_STATUS_TERMINATED;
    }
    return ok;
}

/* Runs hook `target` on the actor's own CPU with `args`, inside the in-flight message: the
 * message's state is saved and given back once the hook ends, whatever the hook did. Its frame
 * is a fresh one, the message's being done with -- or, with `above`, laid above the handler's
 * frame the message set up, which the hook leaves as it found it (onBeforeMessage, before the
 * handler runs). `name_slot` is the root holding the hook's `method` argument (-1 for none),
 * let go when the hook ends.
 *
 * A hook is part of its message: an `await` in it suspends the message, not the hook alone.
 * With a `step` (KQVM_HOOK_STEP_*), a hook that waits returns KQVM_HOOK_WAITS, the message's
 * state kept in actor->hook_wait, and the actor runs nothing else until the hook ends: the
 * message's resumption (kqvm_actor_drive_message) ends the hook, then goes on at `step`.
 * Otherwise returns 1 when the hook completed, 0 when it raised or faulted, with its uncaught
 * exception (0 if none) in *out_exc.
 *
 * With `of_message`, the hook is one of its message's (onBeforeMessage, onAfterMessage, onError,
 * onFailure): `sender()` in it gives the message's sender, as in the handler. Otherwise (onPassivate,
 * between messages) it has none. */
#define KQVM_HOOK_WAITS (-1)
static int kqvm_actor_run_hook_sync(kqvm_actor_registry_t* reg, kqvm_actor_t* actor, uint64_t target,
                                   kqvm_val_t* args, uint32_t arg_count, uint64_t* out_exc, uint8_t step,
                                   int above, int name_slot, int of_message) {
    kqvm_cpu_t* cpu = &actor->cpu;
    uint64_t sender = of_message ? cpu->current_sender : KQVM_ACTOR_NO_SENDER;
    *out_exc = 0;
    kqvm_actor_hook_save(actor);
    actor->hook_wait.name_slot = name_slot;
    /* The message's own exception, if any, outlives the hook: rooted meanwhile. */
    actor->hook_wait.exc_slot = actor->hook_wait.exc != 0 ? kqvm_cpu_root_push(cpu, actor->hook_wait.exc) : -1;

    if (above) {
        /* the hook's message state, as a lifecycle message's frame setup gives it */
        actor->msg_expects_reply = 0;
        actor->msg_is_signal = 0;
        actor->msg_signal_type = 0;
        actor->msg_signal_rank = 0;
        actor->msg_return_type = KQVM_TYPE_NONE;
        actor->msg_reply_slot_addr = 0;
        actor->msg_correlation_id = 0;
        actor->msg_remote_link = 0;
        actor->msg_remote_correlation = 0;
        actor->msg_is_lifecycle = 1;
        cpu->current_sender = sender;
        cpu->last_uncaught_exc_addr = 0;
        cpu->status = kqvm_vm_actor_push_hook(actor, target, args, arg_count) ? KQVM_STATUS_RUNNING
                                                                             : KQVM_STATUS_FAULTED;
    } else {
        kqvm_actor_message_t msg;
        memset(&msg, 0, sizeof msg);   /* every field the hook's message does not use: zero */
        msg.method_id = target;
        msg.chain = actor->msg_chain;   /* its message's wait chain, which the hook runs within (copied, not taken) */
        msg.deadline_ns = actor->cpu.call_deadline_ns;
        msg.args = args;
        msg.arg_count = arg_count;
        msg.sender_id = sender;
        msg.kind = KQVM_ACTOR_MSG_CALL;
        msg.is_lifecycle = 1;
        msg.is_hook = 1;   /* its caller, call id and trace stay the ones of the message it runs within */
        cpu->status = KQVM_STATUS_RUNNING;
        kqvm_actor_setup_message_frame(reg, actor, &msg);
    }
    if (cpu->status == KQVM_STATUS_RUNNING) {
        kqvm_actor_vm_hooks.run(actor);
    }
    if (cpu->status == KQVM_STATUS_YIELDED && step != 0) {
        actor->hook_wait.step = step;
        return KQVM_HOOK_WAITS;
    }
    return kqvm_actor_hook_end(actor, out_exc);
}

/* The length of `name` without its compiler-appended mangling suffix, if it
 * has one: `_s<10 lowercase hex>` (a signature key) or `_<digits>` -- the one
 * rule kqvm_name_matches_hook applies, so that `Counter@increment_s7d64c5272e`
 * reaches the hooks as `Counter@increment`, the name the program wrote. */
static size_t kqvm_demangled_name_len(const char* name) {
    size_t len = strlen(name);
    const char* last_us = strrchr(name, '_');
    if (last_us == NULL || last_us == name) {
        return len;
    }
    const char* suffix = last_us + 1;
    size_t suffix_len = strlen(suffix);
    int all_digits = suffix_len > 0;
    for (size_t i = 0; i < suffix_len; i++) {
        if (suffix[i] < '0' || suffix[i] > '9') {
            all_digits = 0;
            break;
        }
    }
    int sig_key = suffix_len == 11 && suffix[0] == 's';
    for (size_t i = 1; sig_key && i < suffix_len; i++) {
        if (!((suffix[i] >= '0' && suffix[i] <= '9') || (suffix[i] >= 'a' && suffix[i] <= 'f'))) {
            sig_key = 0;
        }
    }
    return (all_digits || sig_key) ? (size_t)(last_us - name) : len;
}

/* The `method` argument of the hooks: the in-flight handler's compiled name
 * (`Class@method`, demangled) as a string on the actor's heap, rooted in
 * *out_slot (the caller pops it). */
static kqvm_val_t kqvm_actor_hook_method_name(kqvm_actor_t* actor, int* out_slot) {
    kqvm_cpu_t* cpu = &actor->cpu;
    const kqvm_rtti_table_t* names = actor->msg_fn_names != NULL ? actor->msg_fn_names : cpu->rtti;
    const char* name = actor->msg_fn_name_idx != UINT32_MAX ? kqvm_rtti_string(names, actor->msg_fn_name_idx) : NULL;
    uint64_t str = kqvm_cpu_alloc_string_result(cpu, name != NULL ? name : "", name != NULL ? kqvm_demangled_name_len(name) : 0);
    *out_slot = str != 0 ? kqvm_cpu_root_push(cpu, str) : -1;
    return kqvm_val_address(KQVM_TYPE_STRING, str);
}

/* onAfterMessage(method, ok) for the message that just ended, when the class
 * overrides it; a hook that raises is swallowed (the message's outcome stands).
 * Returns 1 when the hook waits (KQVM_HOOK_STEP_END: the message's end goes on
 * once it ends), 0 otherwise. */
int kqvm_actor_run_after_message(kqvm_actor_registry_t* reg, kqvm_actor_t* actor, int ok) {
    if (actor->msg_is_lifecycle) {
        return 0;
    }
    if (!actor->hooks_resolved) {
        kqvm_actor_resolve_message_hooks(actor);
    }
    if (actor->hook_after == KQVM_ACTOR_NO_HOOK) {
        return 0;
    }
    int name_slot;
    kqvm_val_t args[2];
    args[0] = kqvm_actor_hook_method_name(actor, &name_slot);
    args[1] = kqvm_val_bool(ok);
    uint64_t exc;
    return kqvm_actor_run_hook_sync(reg, actor, actor->hook_after, args, 2, &exc, KQVM_HOOK_STEP_END, 0, name_slot, 1) ==
           KQVM_HOOK_WAITS;
}

void kqvm_actor_det_fault_kill(kqvm_actor_t* actor) {
    if (kqvm_det_faults_any() && actor->cpu.status == KQVM_STATUS_RUNNING && kqvm_det_fault(KQVM_DET_FAULT_KILL)) {
        static const char why[] = "killed by an injected fault";
        uint64_t exc = kqvm_cpu_new_exception(&actor->cpu, "koloq_actor_exception", why, sizeof why - 1);
        if (exc != 0) {
            if (g_kqvm_det_logging) kqvm_det_log("fault kill actor %llu", (unsigned long long)actor->id);
            actor->cpu.status = KQVM_STATUS_FAULTED;
            actor->cpu.last_uncaught_exc_addr = exc;
        }
    }
}

static void kqvm_actor_begin_message(kqvm_actor_registry_t* reg, kqvm_actor_t* actor,
                                     const kqvm_actor_message_t* msg) {
    kqvm_actor_setup_message_frame(reg, actor, msg);
    if (!msg->is_lifecycle) {
        if (!actor->hooks_resolved) {
            kqvm_actor_resolve_message_hooks(actor);
        }
        if (actor->hook_before != KQVM_ACTOR_NO_HOOK) {
            /* onBeforeMessage(method), its frame above the handler's, then the handler. A hook
             * that raises fails the message as the handler would have: no handler, onError,
             * onAfterMessage(ok = false), the caller's exception or supervision. */
            int name_slot;
            kqvm_val_t arg = kqvm_actor_hook_method_name(actor, &name_slot);
            uint64_t exc = 0;
            actor->hook_wait.handler_done = (uint8_t)kqvm_vm_actor_handler_done(actor);
            int ok = kqvm_actor_run_hook_sync(reg, actor, actor->hook_before, &arg, 1, &exc, KQVM_HOOK_STEP_HANDLER, 1,
                                              name_slot, 1);
            if (ok == KQVM_HOOK_WAITS) {
                return;   /* the message waits with its hook: kqvm_actor_drive_message goes on */
            }
            if (ok) {
                kqvm_vm_actor_enter_handler(actor, actor->hook_wait.handler_done);
            } else if (actor->cpu.status != KQVM_STATUS_TERMINATED) {   /* stopped: abandoned as it runs */
                actor->cpu.status = KQVM_STATUS_FAULTED;
                actor->cpu.last_uncaught_exc_addr = exc;
            }
        }
        kqvm_actor_det_fault_kill(actor);
    }
    kqvm_actor_drive(reg, actor);
}

int kqvm_actor_passivate(kqvm_actor_registry_t* reg, kqvm_actor_t* actor) {
    uint64_t target;
    if (!kqvm_actor_hook_target(actor, kqvm_actor_hook_vtable(actor), "onPassivate", &target)) {
        return 1;
    }
    uint64_t exc = 0;
    return kqvm_actor_run_hook_sync(reg, actor, target, NULL, 0, &exc, 0, 0, -1, 0);
}

int kqvm_actor_post_activate(kqvm_actor_registry_t* reg, kqvm_actor_t* actor, int front) {
    uint64_t target;
    if (!kqvm_actor_hook_target(actor, kqvm_actor_hook_vtable(actor), "onActivate", &target)) {
        return 1;
    }
    if (front) {
        return kqvm_actor_mailbox_post_front(actor, target, 1);
    }
    return kqvm_actor_mailbox_post_and_schedule(kqvm_actor_dispatch_scheduler(reg, actor), actor, target, NULL, 0,
                                               KQVM_ACTOR_NO_SENDER, KQVM_ACTOR_MSG_CALL, 0, 0, 1);
}

int kqvm_actor_is_activate(kqvm_actor_t* actor, uint64_t method_id) {
    uint64_t target;
    return kqvm_actor_hook_target(actor, kqvm_actor_hook_vtable(actor), "onActivate", &target) && target == method_id;
}

void kqvm_actor_run_one_message(kqvm_actor_registry_t* reg, kqvm_actor_t* actor,
                                       const kqvm_actor_message_t* msg) {
    if (msg->is_lifecycle && msg->method_id == KQVM_ACTOR_COLLECT_MARKER) {
        /* a release cycle of the frozen region waits for this actor: a full collection, which
         * reports the frozen blocks it reaches -- no handler runs */
        if (actor->state != KQVM_ACTOR_STOPPED && actor->state != KQVM_ACTOR_RESTARTING && !actor->heap_released) {
            (void)kqvm_gc_collect_old(&actor->cpu);
        }
        return;
    }
    if (msg->is_lifecycle && msg->method_id == KQVM_ACTOR_STOP_MARKER) {
        /* lang.actor.stop reached the front of the mailbox: as `stop()` -- timers cancelled,
         * `onStop` queued after what waits, which fails with ActorStoppedException */
        if (actor->state == KQVM_ACTOR_STOPPED || actor->state == KQVM_ACTOR_RESTARTING) {
            return;
        }
        actor->cpu.status = KQVM_STATUS_RUNNING;      /* after an interrupted message: onStop runs on a clean stack */
        (void)kqvm_actor_take_stop_interrupted(reg, actor);   /* after the request: under its lock */
        KQVM_FLAG_STORE(&actor->cpu.interrupt_pending, 0);   /* asked of a message that ended first */
        if (actor->stop_requested == 0) {
            actor->stop_requested = 1;
        }
        kqvm_actor_finish_stop(reg, actor);
        kqvm_actor_release_if_stopped(reg, actor);
        return;
    }
    if (msg->token != NULL && msg->kind != KQVM_ACTOR_MSG_CALL && kqvm_cancel_token_cancelled(msg->token)) {
        /* its caller cancelled it before it ran (its future's `cancel()`): not run; the caller's
         * `await` raises CancelledException */
        return;
    }
    if (msg->bound_epoch != 0 && msg->bound_epoch != kqvm_actor_epoch_of(actor)) {
        /* a timer or a signal of an instance a restart abandoned: not the fresh one's (no reply
         * waits for it) */
        return;
    }
    if (actor->state == KQVM_ACTOR_STOPPED) {
        kqvm_actor_fail_skipped_message(reg, msg, 1);
        return;
    }
    if (actor->stop_requested >= 2) {
        /* Stopping: `onStop` is the one message it still runs. */
        if (actor->stop_requested == 2 && msg->is_lifecycle && msg->method_id == actor->stop_target) {
            actor->stop_requested = 3;
        } else {
            kqvm_actor_fail_skipped_message(reg, msg, 1);
            return;
        }
    }
    if (msg->expire_ns != 0 && kqvm_clock_monotonic_ns() > msg->expire_ns) {
        /* a call whose deadline passed before it began: not run, counted -- from another node
         * (frames.md), under its chain's deadline, or under its caller's own when its class says
         * `[mailbox] expired = "drop"`. A future that still waits for it here fails with
         * ActorTimeoutException; no onError, no supervision, as a message a full mailbox drops. */
        pal_mutex_lock(actor->mailbox_mutex);
        actor->mailbox_expired++;
        pal_mutex_unlock(actor->mailbox_mutex);
        if (msg->remote_link != 0) {
            kqvm_remote_note_expired();
        } else if (msg->kind != KQVM_ACTOR_MSG_CALL && msg->correlation_id != 0 && !actor->heap_released) {
            static const char text[] = "call expired before it began";
            uint64_t exc = kqvm_cpu_new_exception(&actor->cpu, "koloq_actor_timeout_exception", text, sizeof text - 1);
            kqvm_value_transfer_t* t = exc != 0 ? kqvm_value_transfer_capture(&actor->cpu, exc) : NULL;
            if (t != NULL) {
                kqvm_actor_registry_fail_reply_with(reg, msg->correlation_id,
                                                   kqvm_val_u64(KQVM_TYPE_UINT64, (uint64_t)(uintptr_t)t));
            } else {
                kqvm_actor_registry_fail_reply(reg, msg->correlation_id);
            }
        }
        return;
    }
    if (!kqvm_actor_gone_message_runs(reg, actor, msg)) {
        return;   /* a `gone` whose mark unwatch took: dropped */
    }
    uint64_t began = kqvm_clock_monotonic_ns();
    kqvm_actor_last_served_set(actor, began);
    if (actor->cpu.max_message_ns != 0) {
        actor->cpu.deadline_exceeded = 0;
#if defined(_MSC_VER)
        *(volatile uint64_t*)&actor->cpu.message_started_ns = began;
#else
        __atomic_store_n(&actor->cpu.message_started_ns, began, __ATOMIC_RELAXED);
#endif
    }
    kqvm_actor_begin_message(reg, actor, msg);
}

/* Invokes onError(exc) SYNCHRONOUSLY, directly on this actor's own cpu,
 * for a crash whose real Koloq-level exception object was captured
 * (`cpu->last_uncaught_exc_addr != 0` -- an uncaught THROW_REG/RETHROW/
 * FINALLY_END unwind, or the actor_await_*_timeout natives' own
 * ActorException -- see that field's own doc comment, cpu.h, for why a
 * raw VM-level fault with no real exception object is silently skipped
 * instead, a deliberately narrower scope than synthesizing a
 * generic fallback exception).
 *
 * Called from kqvm_actor_drive's own shared FAULTED handling, BEFORE
 * either the fire-and-forget/reply-expecting branch below it -- runs
 * `onError` synchronously,
 * in place: fires once, for EVERY crash (fire-and-forget
 * and reply-expecting alike), regardless of what happens next.
 *
 * Uses `kqvm_actor_setup_message_frame` directly (NOT `kqvm_actor_
 * begin_message`, which would recurse straight back into
 * kqvm_actor_drive -- and from there, right back into THIS function, for
 * a crash inside onError itself) plus the same bare stepping loop
 * kqvm_actor_drive's own top uses -- a crash inside onError is simply
 * swallowed (the loop stops the moment `cpu->status` stops being
 * RUNNING) and never re-enters this function. `cpu->status`/
 * `fault_opcode`, and every `actor->msg_*`/`cpu->current_sender` field
 * `kqvm_actor_setup_message_frame` overwrites, are unconditionally saved
 * before and restored after: the ORIGINAL crashing message's own state
 * is what `kqvm_actor_drive`'s remaining logic (fail_reply/resolve_reply,
 * supervision) still needs to see right after this call returns, and
 * nothing downstream may be able to tell whether onError succeeded,
 * crashed itself, or doesn't exist on this class at all.
 */
int kqvm_actor_invoke_on_error(kqvm_actor_registry_t* reg, kqvm_actor_t* actor) {
    kqvm_cpu_t* cpu = &actor->cpu;
    uint64_t exc_addr = cpu->last_uncaught_exc_addr;
    if (exc_addr == 0) {
        return 0;
    }
    uint64_t vtable_addr = kqvm_actor_hook_vtable(actor);
    uint64_t target;
    if (!kqvm_actor_hook_target(actor, vtable_addr, "onError",
                                     &target)) {
        return 0;
    }

    /* The exception handed to onError, tagged with its class. */
    kqvm_type_id_t exc_tag = KQVM_TYPE_ADDRESS;
    {
        kqvm_type_id_t t;
        if (kqvm_heap_object_type_at(cpu->mem, exc_addr, &t) && t >= KQVM_USER_TYPE_ID_START &&
            kqvm_rtti_is_reference_field(cpu->rtti, t)) {
            exc_tag = t;
        }
    }
    kqvm_val_t exc_arg = kqvm_val_address(exc_tag, exc_addr);
    /* The message frame setup forgets the uncaught exception (it is a new
     * message's), but the rest of kqvm_actor_drive still needs it once onError
     * returns -- supervision gives its headline to onRestart (KQVM known issue
     * 38). The runner keeps it on the native root stack meanwhile (onError may
     * allocate, and a compaction move it) and restores the message's state
     * after, a crash inside onError swallowed. */
    uint64_t hook_exc;
    return kqvm_actor_run_hook_sync(reg, actor, target, &exc_arg, 1, &hook_exc, KQVM_HOOK_STEP_END, 0, -1, 1) ==
           KQVM_HOOK_WAITS;
}


/* Invokes `onFailure(method, sender, awaited)` synchronously on this actor's own CPU, after
 * onError, for every message that failed -- an exception nobody caught or a fault of the VM --
 * before its supervision decides: the method as `Class@method` (as onBeforeMessage receives
 * it), its sender (the nil actor for none), and whether a caller waits for its reply. What the hook
 * raises is swallowed, as onError's. A class that does not override the hook pays nothing. */
int kqvm_actor_invoke_on_failure(kqvm_actor_registry_t* reg, kqvm_actor_t* actor) {
    kqvm_cpu_t* cpu = &actor->cpu;
    if (!actor->hooks_resolved) {
        kqvm_actor_resolve_message_hooks(actor);
    }
    uint64_t target = actor->hook_failure;
    if (target == KQVM_ACTOR_NO_HOOK) {
        return 0;   /* only Actor's empty body: nothing to call */
    }
    const char* compiled = actor->msg_fn_names != NULL ? kqvm_rtti_string(actor->msg_fn_names, actor->msg_fn_name_idx)
                                                       : NULL;
    char shown[160];
    kqvm_rtti_demangle_name(compiled != NULL ? compiled : "?", shown, sizeof shown);
    uint32_t name_len = (uint32_t)strlen(shown);
    /* the name, on this actor's own heap: the frame setup below allocates nothing for it */
    size_t str_addr = kqvm_cpu_heap_alloc(cpu, KQVM_TYPE_STR_VALUE, 4 + name_len);
    if (str_addr == 0) {
        return 0;   /* heap exhausted: the hook is skipped */
    }
    memcpy(actor->mem.buf + str_addr, &name_len, sizeof(name_len));
    memcpy(actor->mem.buf + str_addr + 4, shown, name_len);
    uint64_t sender = cpu->current_sender == KQVM_ACTOR_NO_SENDER ? KQVM_ACTOR_NIL : cpu->current_sender;
    kqvm_val_t args[3];
    args[0] = kqvm_val_address(KQVM_TYPE_STRING, (uint64_t)str_addr);
    args[1] = kqvm_val_address(KQVM_TYPE_ACTOR_REF, sender);
    args[2] = kqvm_val_i64(KQVM_TYPE_BOOL, actor->msg_expects_reply ? 1 : 0);
    uint64_t hook_exc;
    return kqvm_actor_run_hook_sync(reg, actor, target, args, 3, &hook_exc, KQVM_HOOK_STEP_END, 0, -1, 1) ==
           KQVM_HOOK_WAITS;
}
/* Resumes a WORKER-DISPATCHED actor's own already-in-flight message
 * (vm/dev 15.9) from exactly where it yielded (ACTOR_CALL_WAIT/
 * FUTURE_WAIT, rt_scheduler.c) -- called by kqvm_scheduler_worker_main when
 * `actor->sched_resume_pending` is set, instead of popping a fresh
 * mailbox message. Registers/stack/pc are already exactly where the
 * yield left them (KQVM_STATUS_YIELDED's own doc comment, cpu.h); the
 * only two things this needs to do before resuming are the two things
 * only kqvm_actor_registry_complete_reply's wake path (actor.c) could
 * have set since the yield: `cpu.r[pending_wait_dest_reg]` (the reply
 * value, already written directly by that wake path) and
 * `pending_wait_faulted` (whether to fault this CPU right now instead
 * of continuing, because the correlation it was waiting on failed
 * rather than resolved -- done HERE, on this actor's own worker thread,
 * rather than by the resolving thread, to keep "what a CPU's status
 * means and who's allowed to change it" a single-owner rule).
 */

/* Raises, in `cpu`'s own code, the failure of a correlation it waited on:
 * the callee's exception, copied out of its transfer into this CPU's heap
 * (on this CPU's thread), or a generic ActorException when the callee faulted
 * without one. The throw site is the waiting instruction, so the caller's own
 * `try` around a `=>`, a future wait or an awaitAll catches it, as if
 * the callee's exception had been thrown there. Returns 1 when a handler
 * took it (pc now points at it), 0 when nothing does (status FAULTED, exactly
 * like an uncaught THROW_REG). */
/* At the end of the program: each future never awaited whose handler failed
 * (spec 11.4 rule 3) -- its exception,
 * as the program names it, on the error output. Futures awaitAny dropped
 * are left out. Runs on the root's CPU once every actor is done, before the
 * registry is destroyed; the count decides the exit status. */
int kqvm_cpu_report_unawaited_failures(kqvm_cpu_t* cpu) {
    kqvm_actor_registry_t* reg = cpu->actor_registry;
    if (reg == NULL) {
        return 0;
    }
    kqvm_value_transfer_t* failures[64];
    size_t n = 0;
    size_t more = 0;
    pal_mutex_lock(reg->mutex);
    for (size_t i = 0; i < reg->pending_reply_count; i++) {
        kqvm_actor_pending_reply_t* e = &reg->pending_replies[i];
        if (!e->resolved || !e->faulted || e->abandoned || e->value.as.u64 == 0) {
            continue;
        }
        if (n < sizeof(failures) / sizeof(failures[0])) {
            failures[n++] = (kqvm_value_transfer_t*)(uintptr_t)e->value.as.u64;
            e->value = kqvm_val_none(); /* the transfer is released below, not by destroy */
        } else {
            more++;
        }
    }
    pal_mutex_unlock(reg->mutex);
    cpu->gc_suspended++;
    for (size_t i = 0; i < n; i++) {
        uint64_t exc = kqvm_value_transfer_release(failures[i], cpu);
        char headline[256];
        if (exc != 0) {
            (void)kqvm_exception_headline(cpu, exc, headline, sizeof(headline));
        } else {
            snprintf(headline, sizeof(headline), "an exception");
        }
        char msg[320];
        snprintf(msg, sizeof(msg), "kqvm: a future never awaited failed: %s\n", headline);
        pal_print_err(msg);
    }
    cpu->gc_suspended--;
    if (more > 0) {
        char msg[96];
        snprintf(msg, sizeof(msg), "kqvm: and %zu more futures never awaited failed\n", more);
        pal_print_err(msg);
    }
    return (int)(n + more);
}

int kqvm_actor_raise_callee_failure(kqvm_cpu_t* cpu, kqvm_val_t failure, uint8_t opcode) {
    if (failure.tag == KQVM_TYPE_ACTOR_REF && failure.as.u64 == 0) {
        /* the callee stopped before it replied (kqvm_actor_registry_fail_reply_stopped) */
        return kqvm_throw_msg(cpu, opcode, "koloq_actor_stopped_exception", "the actor stopped before it replied");
    }
    kqvm_value_transfer_t* t = (kqvm_value_transfer_t*)(uintptr_t)failure.as.u64;
    uint64_t exc = kqvm_value_transfer_release(t, cpu);
    if (exc == 0) {
        return kqvm_throw_msg(cpu, opcode, "koloq_actor_exception", "the called actor ended without replying");
    }
    if (!kqvm_raise_or_propagate(cpu, exc)) {
        cpu->fault_opcode = opcode;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    return 1;
}

/* A reply as the requester receives it: copied out of its transfer, if it
 * travelled in one, into this CPU's heap, on this CPU's thread. A reply that finds no room: a
 * full collection, copied again; still none, the CPU faults out of heap, as an allocation would
 * -- the reply never arrives empty. */
kqvm_val_t kqvm_actor_open_reply(kqvm_cpu_t* cpu, kqvm_val_t reply) {
    uint64_t* rebuilt = NULL;
    uint32_t rebuilt_count = 0;
    kqvm_val_t out = kqvm_value_transfer_open_rebuilt(cpu, reply, 0, &rebuilt, &rebuilt_count);
    if (reply.tag == KQVM_TYPE_TRANSFER && reply.as.u64 != 0 && out.tag == KQVM_TYPE_NONE) {
        free(rebuilt);
        rebuilt = NULL;
        rebuilt_count = 0;
        (void)kqvm_gc_collect_all(cpu);   /* every generation: the earlier replies' copies are young */
        out = kqvm_value_transfer_open_rebuilt(cpu, reply, 0, &rebuilt, &rebuilt_count);
        if (out.tag == KQVM_TYPE_NONE) {
            free(rebuilt);
            kqvm_value_transfer_drop(reply);
            cpu->heap_exhausted = 1;
            cpu->status = KQVM_STATUS_FAULTED;
            return out;
        }
    }
    kqvm_value_transfer_drop(reply);
    if (rebuilt_count > 0) {
        (void)kqvm_vm_init_transients_on(cpu, rebuilt, rebuilt_count);   /* its `transient` fields given again */
    }
    free(rebuilt);
    return out;
}

/* A reply opened into a REGISTER: a struct/tuple/variant is the fresh copy
 * the transfer just made on this heap, carried by its ADDRESS and tagged as
 * `alloc` tags one (`pointer<T>` when the program registered it) -- R3
 * step 6, a register does not hold a composite. */
kqvm_val_t kqvm_actor_open_reply_reg(kqvm_cpu_t* cpu, kqvm_val_t reply) {
    kqvm_val_t v = kqvm_actor_open_reply(cpu, reply);
    if (v.tag >= KQVM_USER_TYPE_ID_START && kqvm_rtti_is_value_composite(cpu->rtti, v.tag)) {
        v.tag = kqvm_cpu_alloc_tag(cpu, v.tag);
    }
    return v;
}

/* Stores an opened reply into an array element: a composite's bytes (at the
 * element's width, from the copy the transfer made), anything else the
 * value's own bytes. Copying `&value.as` for a composite element wider than
 * 8 bytes read past the value (awaitAll/awaitAny of struct results). */
void kqvm_actor_store_reply_elem(kqvm_cpu_t* cpu, size_t elem_addr, kqvm_val_t value, size_t elem_size) {
    if (value.tag >= KQVM_USER_TYPE_ID_START && kqvm_rtti_is_value_composite(cpu->rtti, value.tag)) {
        if (value.as.u64 != 0) {
            memcpy(cpu->mem->buf + elem_addr, kqvm_obj_at(cpu->mem, value.as.u64), elem_size);
        }
        return;
    }
    memcpy(cpu->mem->buf + elem_addr, &value.as, elem_size);
}

/* Frees an awaitAll batch's result slots, with any reply still in transit
 * in them (a batch abandoned on a failure, or not yet written out). */
void kqvm_actor_drop_await_results(kqvm_actor_t* self) {
    if (self->await_results != NULL) {
        for (uint32_t i = 0; i < self->await_count; i++) {
            kqvm_value_transfer_drop(self->await_results[i]);
        }
    }
    pal_free(self->await_results);
}

/* Keeps the first failure of an awaitAll batch; a later one is dropped. */
void kqvm_actor_await_record_failure(kqvm_actor_t* self, kqvm_val_t failure) {
    if (self->await_failed) {
        kqvm_value_transfer_free((kqvm_value_transfer_t*)(uintptr_t)failure.as.u64);
        return;
    }
    self->await_failed = 1;
    self->await_failure = failure;
}

/* A `=>` whose reply did not come within `timeout_ms`: ActorTimeoutException,
 * catchable, "call timed out after <N> ms". 1 = a handler took
 * it, 0 = uncaught (the CPU is FAULTED), as THROW_REG. */
/* `value` written into the field `field` of the object at the root `slot`, of type `type`; nothing
 * when it has no such field. */
static void kqvm_actor_set_field(kqvm_cpu_t* cpu, int slot, kqvm_type_id_t type, const char* field, kqvm_val_t value) {
    int64_t off = -1;
    if (!kqvm_rtti_field_offset_by_name(cpu->rtti, type, field, &off) || off < 0) return;
    uint64_t addr = kqvm_cpu_root_get(cpu, slot);
    if (addr == 0) return;
    kqvm_mem_global_lock(cpu->mem, addr);
    kqvm_val_encode(value, kqvm_mem_ptr(cpu->mem, addr + (uint64_t)off));
    kqvm_mem_global_unlock(cpu->mem, addr);
}

/* An ActorTimeoutException for `cpu`'s wait (on cpu->pending_wait_target), ended at `timeout_ms`:
 * its limit, whether the deadline inherited from the chain of callers set it, the actor that set
 * it and the chain of waits; 0 when the heap is full. */
static uint64_t kqvm_actor_new_timeout_exception(kqvm_cpu_t* cpu, uint32_t timeout_ms) {
    int inherited = cpu->pending_wait_inherited;   /* 1: the chain's deadline, 2: the remote default */
    char text[1024], origin[512];
    char* names = kqvm_remote_timeout_describe(cpu, cpu->pending_wait_target, timeout_ms, inherited, text, sizeof text, origin,
                                              sizeof origin);
    if (text[0] == '\0') snprintf(text, sizeof text, "call timed out after %u ms", (unsigned)timeout_ms);
    const char* kind = kqvm_actor_exception_kind(cpu, "koloq_actor_timeout_exception");
    kqvm_type_id_t type = kqvm_rtti_find_type_by_name(cpu->rtti, kind);
    uint64_t exc = kqvm_cpu_new_exception(cpu, kind, text, strlen(text));
    int slot = exc != 0 ? kqvm_cpu_root_push(cpu, exc) : -1;
    if (slot < 0) {
        free(names);
        return exc;
    }
    kqvm_actor_set_field(cpu, slot, type, "limit", kqvm_val_i64(KQVM_TYPE_INT64, (int64_t)timeout_ms));
    kqvm_actor_set_field(cpu, slot, type, "inherited_limit", kqvm_val_i64(KQVM_TYPE_BOOL, inherited == 1));
    uint64_t str = kqvm_cpu_alloc_string_result(cpu, origin, strlen(origin));
    if (str != 0) kqvm_actor_set_field(cpu, slot, type, "set_by", kqvm_val_address(KQVM_TYPE_STRING, str));
    /* chain(): the array held by the exception, rooted through it, before its strings are made */
    uint32_t count = 0;
    for (const char* s = names; s != NULL && *s != '\0'; s++) count += *s == '\n';
    kqvm_type_id_t array_type = 0;
    kqvm_val_t array;
    int64_t waits_off = -1;
    if (kqvm_rtti_field_offset_by_name(cpu->rtti, type, "waits", &waits_off) && waits_off >= 0 &&
        kqvm_find_dynamic_array_type(cpu->rtti, (kqvm_type_id_t)KQVM_TYPE_STRING, &array_type) &&
        kqvm_array_create(cpu, array_type, count, count, 1, &array)) {
        kqvm_array_view_t view;
        if (kqvm_array_load(cpu, array.as.u64, &view)) {
            if (count > 0) memset(kqvm_mem_ptr(cpu->mem, view.elements_off), 0, count * view.elem_size);
            kqvm_actor_set_field(cpu, slot, type, "waits", array);
            const char* s = names;
            for (uint32_t i = 0; i < count; i++) {
                const char* end = strchr(s, '\n');
                uint64_t name = kqvm_cpu_alloc_string_result(cpu, s, (size_t)(end - s));
                s = end + 1;
                uint64_t holder = kqvm_cpu_root_get(cpu, slot);
                uint64_t now_array = 0;
                memcpy(&now_array, kqvm_mem_ptr(cpu->mem, holder + (uint64_t)waits_off), sizeof now_array);
                if (name == 0 || now_array == 0 || !kqvm_array_load(cpu, now_array, &view)) break;
                kqvm_val_encode(kqvm_val_address(KQVM_TYPE_STRING, name),
                               kqvm_mem_ptr(cpu->mem, view.elements_off + (uint64_t)i * view.elem_size));
            }
        }
    }
    free(names);
    exc = kqvm_cpu_root_get(cpu, slot);
    kqvm_cpu_root_pop(cpu, 1);
    return exc;
}

static int kqvm_actor_throw_call_timeout(kqvm_cpu_t* cpu, uint32_t timeout_ms, uint8_t opcode,
                                       uint64_t correlation_id) {
    if (opcode == KQVM_OP_ACALL || opcode == KQVM_OP_ACALLA) {
        /* a sender waiting for room ("wait"): its message is taken back, and it learns why --
         * unless the message entered meanwhile, and the call goes on */
        uint64_t target = cpu->space_wait_target;
        cpu->space_wait_target = 0;
        if (cpu->actor_registry == NULL || !kqvm_actor_withdraw_queued(cpu->actor_registry, target, correlation_id)) {
            return 1;
        }
        char text[96];
        int n = snprintf(text, sizeof(text), "the mailbox is full: no room within %u ms", (unsigned)timeout_ms);
        return kqvm_cpu_throw_exception_with_message(cpu, opcode, "koloq_mailbox_full_exception", text, (size_t)n);
    }
    if ((opcode == KQVM_OP_ACALLW || opcode == KQVM_OP_ACALLWW) && cpu->actor_registry != NULL &&
        kqvm_actor_withdraw_queued_call(cpu->actor_registry, cpu->pending_wait_target, correlation_id)) {
        /* an `await` whose message still waits for room ("wait"): taken back, and the caller
         * learns the mailbox was full, as a call without a reply does (spec 11.11 rule 2) */
        kqvm_actor_registry_discard_reply(cpu->actor_registry, correlation_id);
        char text[96];
        int n = snprintf(text, sizeof(text), "the mailbox is full: no room within %u ms", (unsigned)timeout_ms);
        return kqvm_cpu_throw_exception_with_message(cpu, opcode, "koloq_mailbox_full_exception", text, (size_t)n);
    }
    kqvm_remote_abandon(correlation_id);   /* a call to another node: its CANCEL goes */
    uint64_t exc = kqvm_actor_new_timeout_exception(cpu, timeout_ms);
    if (exc == 0 || !kqvm_raise_or_propagate(cpu, exc)) {
        cpu->fault_opcode = opcode;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    return 1;
}

void kqvm_actor_resume_message(kqvm_actor_registry_t* reg, kqvm_actor_t* actor, int stopped) {
    kqvm_cpu_t* cpu = &actor->cpu;
    /* its wait is over, however it ended: the arguments it lent and the receiver did not copy are
     * taken back before anything of it runs again (kqvm_value_transfer_lend) */
    kqvm_cpu_settle_lent(cpu);
    if (kqvm_actor_take_stop_interrupted(reg, actor)) {
        /* lang.actor.stop woke it from its wait: the message goes no further, no handler runs;
         * the stop marker first in its mailbox does the rest */
        KQVM_FLAG_STORE(&cpu->interrupt_pending, 0);
        cpu->pending_wait_faulted = 0;
        cpu->pending_wait_timed_out = 0;
        cpu->pending_wait_failure = kqvm_val_none();
        cpu->has_pending_wait = 0;
        if (actor->await_active) {
            /* a blocking native or an await of futures, left mid-way: its state goes */
            if (actor->await_correlation_ids != NULL) {
                pal_free(actor->await_correlation_ids);
                actor->await_correlation_ids = NULL;
                kqvm_actor_drop_await_results(actor);
                actor->await_results = NULL;
            }
            actor->await_active = 0;
        }
        /* a `_timeout` await of futures: its deadline and its place among those woken by any
         * reply go too, or one of them would wake the actor again, with no message to resume */
        if (actor->await_timer_armed) {
            (void)kqvm_actor_registry_timeout_waiter(reg, actor->await_gate_correlation_id, actor, 0);
            actor->await_timer_armed = 0;
        }
        kqvm_actor_registry_remove_peek_waiter(reg, actor);
        kqvm_actor_abandon_message(reg, actor);
        return;
    }
    cpu->status = KQVM_STATUS_RUNNING;
    if (cpu->pending_wait_faulted) {
        int await_native = cpu->pending_wait_opcode == KQVM_OP_CALLN && actor->await_active &&
                           (actor->await_native_id == KQVM_NATIVE_ID_ACTOR_AWAIT_ALL ||
                            actor->await_native_id == KQVM_NATIVE_ID_ACTOR_AWAIT_ANY);
        if (await_native) {
            /* The CALN_IMM re-runs and its native consumes the failure. */
        } else if (cpu->pending_wait_opcode == KQVM_OP_CALLN) {
            /* A blocking native's own job failed: not a callee's crash. */
            cpu->pending_wait_faulted = 0;
            cpu->fault_opcode = cpu->pending_wait_opcode;
            cpu->status = KQVM_STATUS_FAULTED;
        } else {
            /* ACTOR_CALL_WAIT / FUTURE_WAIT: pc is already past the wait. */
            kqvm_val_t failure = cpu->pending_wait_failure;
            cpu->pending_wait_faulted = 0;
            cpu->pending_wait_failure = kqvm_val_none();
            kqvm_actor_raise_callee_failure(cpu, failure, cpu->pending_wait_opcode);
        }
    } else if (cpu->pending_wait_timed_out &&
               (cpu->pending_wait_opcode == KQVM_OP_ACALLW || cpu->pending_wait_opcode == KQVM_OP_FWAIT ||
                cpu->pending_wait_opcode == KQVM_OP_ACALLWW || cpu->pending_wait_opcode == KQVM_OP_FWAITW ||
                cpu->pending_wait_opcode == KQVM_OP_ACALL || cpu->pending_wait_opcode == KQVM_OP_ACALLA ||
                cpu->pending_wait_opcode == KQVM_OP_SNEXTW)) {
        /* Its time limit (`within`, else call_wait_timeout) passed first
         * (kqvm_timer_deliver_timeout): a call's correlation is forgotten, the reply freed if it
         * ever comes; a future's stays, for a later wait. */
        cpu->pending_wait_timed_out = 0;
        if (!stopped) {
            kqvm_actor_throw_call_timeout(cpu, cpu->pending_wait_timeout_ms, cpu->pending_wait_opcode,
                                         cpu->pending_wait_correlation_id);
        }
    } else if (cpu->pending_wait_opcode == KQVM_OP_ACALLW || cpu->pending_wait_opcode == KQVM_OP_FWAIT ||
               cpu->pending_wait_opcode == KQVM_OP_ACALLWW || cpu->pending_wait_opcode == KQVM_OP_FWAITW ||
               cpu->pending_wait_opcode == KQVM_OP_SNEXT || cpu->pending_wait_opcode == KQVM_OP_SNEXTW) {
        /* The waker stored the reply, still in transit, in the destination
         * register: open it here, on this actor's own thread. */
        uint8_t d = cpu->pending_wait_dest_reg;
        cpu->r[d] = kqvm_actor_open_reply_reg(cpu, cpu->r[d]);
        if (actor->vm != NULL) {
            kqvm_actor_vm_hooks.deliver(actor, d);  /* into the destination slot of the suspended frame */
        }
    }
    if (stopped) {
        /* Terminated while it waited: what it waited for is taken (above),
         * and the message goes no further. */
        kqvm_actor_abandon_message(reg, actor);
        kqvm_actor_release_if_stopped(reg, actor);
        return;
    }
    kqvm_actor_drive(reg, actor);
}

/* Drains messages (exactly like kqvm_actor_scheduler_run's own loop --
 * see that function's doc comment for the single-threaded rationale)
 * but stops the moment `correlation_id` resolves, returning its value
 * via `*out_value`. Used by ACTOR_CALL_WAIT/FUTURE_WAIT's OWN handler
 * (cpu.c) only when no concurrent scheduler -- default OR any named
 * pool (vm/dev 15.6) -- is active for this registry (kqvm_actor_registry_
 * has_concurrent_scheduler) -- with one active, those opcodes use a
 * genuinely different mechanism instead (vm/dev 15.9, see kqvm_scheduler_t's
 * own doc comment, actor.h) since draining like this would otherwise
 * race real worker threads over the SAME mailboxes. In THIS (no
 * scheduler) configuration, blocking IS synchronously draining whatever
 * work would eventually produce the reply -- a nested
 * kqvm_actor_scheduler_run_until from inside a message that itself calls
 * ACTOR_CALL_WAIT works correctly the same way (it just keeps
 * recursing/looping until ITS OWN correlation resolves too). Returns 0
 * if a full pass finds no actor with a pending message and
 * `correlation_id` still hasn't resolved -- a clean "this will never
 * reply" detection (e.g. the target crashed before replying) rather
 * than looping forever.
 */
/* Returns 1 (resolved, `*out_value` is the reply), -1 (the callee failed,
 * `*out_value` is its failure for kqvm_actor_raise_callee_failure) or 0 (can
 * never resolve). */
static int kqvm_actor_scheduler_take_or_fail(kqvm_actor_registry_t* reg, uint64_t correlation_id,
                                             kqvm_val_t* out_value) {
    int faulted = 0;
    if (!kqvm_actor_registry_take_reply_any(reg, correlation_id, out_value, &faulted)) {
        return 0;
    }
    return faulted ? -1 : 1;
}

int kqvm_actor_scheduler_run_until(kqvm_actor_registry_t* reg, uint64_t correlation_id,
                                          kqvm_val_t* out_value) {
    for (;;) {
        int taken = kqvm_actor_scheduler_take_or_fail(reg, correlation_id, out_value);
        if (taken != 0) {
            return taken;
        }
        int made_progress = 0;
        for (size_t i = 0; i < reg->count; i++) {
            kqvm_actor_t* actor = reg->actors[i];
            if (actor == NULL) {
                continue;
            }
            kqvm_actor_message_t* msg = kqvm_actor_mailbox_pop(actor);
            if (msg == NULL) {
                continue;
            }
            made_progress = 1;
            if (actor->cpu.status != KQVM_STATUS_FAULTED) {
                kqvm_actor_run_one_message(reg, actor, msg);
            } else {
                kqvm_actor_fail_skipped_message(reg, msg, 0);
            }
            kqvm_actor_message_destroy(msg);
            taken = kqvm_actor_scheduler_take_or_fail(reg, correlation_id, out_value);
            if (taken != 0) {
                return taken;
            }
        }
        if (!made_progress) {
            return 0;
        }
    }
}

/* The headline of an uncaught exception (its class and message), for a launcher. */
size_t kqvm_cpu_exception_headline(kqvm_cpu_t* cpu, uint64_t exc_addr, char* out, size_t cap) {
    return kqvm_exception_headline(cpu, exc_addr, out, cap);
}

/* Shared "consume a reply-expecting correlation" tail for ACTOR_CALL_WAIT
 * (which mints/posts its own correlation right before calling this) and
 * FUTURE_WAIT (which hands in a correlation minted earlier by
 * ACTOR_CALL_ASYNC) -- vm/dev 15.9. Picks the right mechanism for who's
 * asking, exactly matching kqvm_scheduler_t's own doc comment (actor.h):
 *  - No concurrent scheduler active at all for this registry --
 *    default OR any named pool (vm/dev 15.6),
 *    kqvm_actor_registry_has_concurrent_scheduler -- the OLD synchronous
 *    drain (kqvm_actor_scheduler_run_until), completely unchanged, still
 *    the only mechanism every existing test exercises. A bare
 *    `cpu->actor_registry->scheduler == NULL` check would wrongly take
 *    this branch for an actor genuinely running on a NAMED pool's own
 *    worker thread while the registry's default stays NULL (a program
 *    that only ever uses ACTOR_SPAWN_POOL) -- just as unsafe to drain
 *    as under the default scheduler, same race this whole mechanism
 *    exists to close.
 *  - Concurrent scheduler active, root's own CPU (`cpu->self_actor ==
 *    NULL` -- root is never dispatched by a worker) -- a real OS
 *    blocking wait (kqvm_actor_registry_wait_reply_blocking): safe to
 *    block outright since nothing else is multiplexed onto root's own
 *    OS thread.
 *  - Concurrent scheduler active, a worker-dispatched actor's own CPU
 *    (`cpu->self_actor != NULL`) -- registers as a waiter
 *    (kqvm_actor_registry_register_waiter) and yields
 *    (kqvm_cpu_request_yield) instead, freeing this worker to service
 *    OTHER actors in the meantime.
 *
 * On success, `cpu->r[dest]` is written and this returns 1 (call site
 * should `continue`) -- EXCEPT on the yield branch, where `dest` is
 * deliberately NOT written yet: kqvm_cpu_request_yield already arranged
 * for kqvm_cpu_run to suspend cleanly before fetching anything else, so
 * the call site's own `continue` does exactly the right thing either
 * way. kqvm_actor_registry_complete_reply's wake path (actor.c) is what
 * eventually writes `dest` for real, and kqvm_actor_resume_message (just
 * above) is what continues execution past this point once it does.
 * Returns 0 (call site should fault) if the correlation can be proven to
 * never resolve (drain path) or has already failed (worker/root path --
 * its target faulted first, vm/dev 15.9) or the registry isn't
 * configured at all.
 */
uint32_t kqvm_cpu_call_limit_ms(const kqvm_cpu_t* cpu, uint32_t own_ms) {
    if (cpu == NULL || cpu->call_deadline_ns == 0) return own_ms;
    uint64_t now = kqvm_clock_monotonic_ns();
    uint64_t left = cpu->call_deadline_ns > now ? (cpu->call_deadline_ns - now + 999999u) / 1000000u : 1u;
    if (left > UINT32_MAX) left = UINT32_MAX;
    if (left == 0) left = 1;
    return own_ms != 0 && own_ms < left ? own_ms : (uint32_t)left;
}

int kqvm_actor_wait_for_correlation(kqvm_cpu_t* cpu, uint64_t correlation_id, uint8_t dest, uint8_t opcode,
                                           uint32_t timeout_ms) {
    if (cpu->actor_registry == NULL) {
        return 0;
    }
    /* A wait for an actor of another node is never without a limit: what no `within`, no
     * call_wait_timeout and no deadline of its chain of callers bounds, the remote default does
     * (Actor Mesh 2.4 r. 1; spec 11.8 r. 6). A chain's deadline is the limit itself, longer
     * than the default or not. */
    int remote_default = 0;
    if (timeout_ms == 0 && cpu->call_deadline_ns == 0) {
        uint64_t target = kqvm_actor_registry_reply_target(cpu->actor_registry, correlation_id);
        uint32_t remote_ms = (target & KQVM_ACTOR_REMOTE_BIT) != 0 ? kqvm_runtime_config_remote_timeout_ms() : 0;
        if (remote_ms != 0) {
            timeout_ms = remote_ms;
            remote_default = 1;
        }
    }
    uint32_t own_ms = timeout_ms;
    timeout_ms = kqvm_cpu_call_limit_ms(cpu, timeout_ms);   /* the deadline of its chain of callers, at the latest */
    cpu->pending_wait_inherited = (uint8_t)(cpu->call_deadline_ns != 0 && timeout_ms != 0 && (own_ms == 0 || timeout_ms < own_ms));
    if (!cpu->pending_wait_inherited && remote_default) cpu->pending_wait_inherited = 2;   /* the remote default set it */
    cpu->pending_wait_target = timeout_ms != 0 ? kqvm_actor_registry_reply_target(cpu->actor_registry, correlation_id) : 0;
    /* A cancelled call (its future's `cancel()`), or a wait inside a message that was cancelled
     * (its own token or one of its callers'): CancelledException here, no wait -- the call's
     * reply, if it comes, is dropped. */
    if ((cpu->call_token != NULL && kqvm_cancel_token_cancelled(cpu->call_token)) ||
        kqvm_actor_registry_reply_cancelled(cpu->actor_registry, correlation_id)) {
        kqvm_actor_registry_discard_reply(cpu->actor_registry, correlation_id);
        return kqvm_throw_msg(cpu, opcode, kqvm_actor_exception_kind(cpu, "koloq_actor_cancelled_exception"),
                             "the call was cancelled");
    }
    /* A callee that failed has its exception raised here, in this CPU's own
     * code (kqvm_actor_raise_callee_failure): 1 = a handler took it and pc
     * points at it, 0 = uncaught, the CPU is FAULTED -- the same two
     * outcomes as THROW_REG. */
    /* a call waited for in place: its callee may copy the reply straight into this heap */
    int call_wait = opcode == KQVM_OP_ACALLW || opcode == KQVM_OP_ACALLWW;
    if (!kqvm_actor_registry_has_concurrent_scheduler(cpu->actor_registry)) {
        kqvm_val_t reply;
        if (call_wait) kqvm_actor_registry_note_wait_cpu(cpu->actor_registry, correlation_id, cpu);
        int taken = kqvm_actor_scheduler_run_until(cpu->actor_registry, correlation_id, &reply);
        if (taken < 0) {
            return kqvm_actor_raise_callee_failure(cpu, reply, opcode);
        }
        if (taken == 0) {
            return 0;
        }
        cpu->r[dest] = kqvm_actor_open_reply_reg(cpu, reply);
        return 1;
    }

    /* A future already consumed (a second `=>` on it), or a number that was
     * never one: nothing will ever resolve it. Waiting would block this
     * thread for good, or park the actor with no one to wake it: a fault, as
     * the scheduler-less path above reports it ("invalid or
     * already-consumed future handle"). */
    if (!kqvm_actor_registry_has_correlation(cpu->actor_registry, correlation_id)) {
        return 0;
    }
    kqvm_val_t reply;
    int faulted;
    if (kqvm_cpu_waits_in_place(cpu)) {
        if (call_wait) kqvm_actor_registry_note_wait_cpu(cpu->actor_registry, correlation_id, cpu);
        KQVM_DEBUG_WAIT_HOOK(cpu, 1);   /* its thread waits: the debugger may read where it is */
        int replied = 1, timed_out = 0;
        if (timeout_ms != 0) {
            uint64_t deadline_ns = kqvm_clock_monotonic_ns() + (uint64_t)timeout_ms * 1000000ULL;
            if (!kqvm_actor_registry_wait_reply_until(cpu->actor_registry, correlation_id, deadline_ns, &reply,
                                                     &faulted, opcode == KQVM_OP_FWAITW || opcode == KQVM_OP_SNEXTW)) {
                timed_out = 1;
            }
        } else if (!kqvm_actor_registry_wait_reply_blocking(cpu->actor_registry, correlation_id, &reply, &faulted)) {
            replied = 0;
        }
        KQVM_DEBUG_WAIT_HOOK(cpu, 0);
        if (timed_out) {
            return kqvm_actor_throw_call_timeout(cpu, timeout_ms, opcode, correlation_id);
        }
        if (!replied) {
            return 0;
        }
        if (faulted) {
            return kqvm_actor_raise_callee_failure(cpu, reply, opcode);
        }
        cpu->r[dest] = kqvm_actor_open_reply_reg(cpu, reply);
        return 1;
    }

    /* Set BEFORE calling register_waiter, not after -- register_waiter
     * makes this CPU visible to a concurrent resolver (kqvm_actor_
     * registry_complete_reply, actor.c) the MOMENT it durably registers
     * the waiter, on some OTHER thread that could start writing
     * `cpu->r[dest]`/`cpu->has_pending_wait` immediately. Setting these
     * fields first means that whenever such a write does happen, it's
     * safely ordered after this thread's own writes (via reg->mutex's
     * ordinary release/acquire pairing between register_waiter and
     * whichever thread resolves it), never racing them -- the exact
     * data race a TSan run of this mechanism caught before this
     * ordering fix (vm/dev 15.9).
     */
    cpu->pending_wait_correlation_id = correlation_id;
    cpu->pending_wait_dest_reg = dest;
    cpu->pending_wait_opcode = opcode;
    cpu->pending_wait_timed_out = 0;
    cpu->pending_wait_timeout_ms = timeout_ms;
    cpu->has_pending_wait = 1;
    if (kqvm_actor_registry_register_waiter(cpu->actor_registry, correlation_id, cpu->self_actor, dest,
                                            &reply, &faulted)) {
        /* Already resolved by the time this registered -- no one else
         * will ever look at this CPU's pending_wait_* fields (no waiter
         * was ever durably recorded), so undoing has_pending_wait here
         * is exactly as safe as never having set it.
         */
        cpu->has_pending_wait = 0;
        if (faulted) {
            return kqvm_actor_raise_callee_failure(cpu, reply, opcode);
        }
        cpu->r[dest] = kqvm_actor_open_reply_reg(cpu, reply);
        return 1;
    }
    /* A bounded `=>`: a deadline-wake on the call's own correlation. The
     * first of the reply and the deadline claims the waiter, once
     * (kqvm_actor_registry_timeout_waiter); the other finds nothing. A
     * timer that cannot be armed leaves the wait unbounded. */
    if (timeout_ms != 0 && cpu->actor_registry->timers != NULL) {
        uint64_t deadline_ns = kqvm_clock_monotonic_ns() + (uint64_t)timeout_ms * 1000000ULL;
        (void)kqvm_timer_manager_arm_internal_wait(cpu->actor_registry->timers, cpu->actor_id, correlation_id,
                                                  deadline_ns);
    }
    kqvm_cpu_request_yield(cpu, correlation_id);
    return 1;
}

void kqvm_actor_scheduler_run(kqvm_actor_registry_t* reg) {
    int made_progress = 1;
    while (made_progress) {
        made_progress = 0;
        for (size_t i = 0; i < reg->count; i++) {
            kqvm_actor_t* actor = reg->actors[i];
            if (actor == NULL) {
                continue;
            }
            /* A restart mid-flight (vm/dev 16.6) owns this actor
             * right now -- its mailbox must be left completely untouched
             * (not drained/destroyed the way a plain FAULTED actor's is,
             * just below) until the restart actually completes: popping
             * mail now would drop messages a real restart is supposed to
             * preserve. In practice this is ALWAYS already resolved by
             * the time this single-threaded loop gets back around to it
             * (`kqvm_actor_restart_schedule` falls back to a fully INLINE,
             * synchronous completion whenever `reg->restarts` is NULL --
             * every mono-thread caller in this codebase -- so `state` is
             * back to RUNNABLE well before this check ever runs); this
             * is a defensive, correct-either-way guard, not a live path.
             * A REAL background restart-scheduler thread genuinely
             * completing a deferred restart concurrently with THIS loop
             * is an unsupported combination (deferred/backoff restarts
             * are only safe to use with the real concurrent scheduler,
             * the same implicit requirement the timer manager's own
             * background thread already has -- this mono-thread path
             * doesn't integrate with ITS quiescence either, see
             * kqvm_scheduler_drain).
             */
            if (actor->state == KQVM_ACTOR_RESTARTING) {
                continue;
            }
            kqvm_actor_message_t* msg = kqvm_actor_mailbox_pop(actor);
            if (msg == NULL) {
                continue;
            }
            made_progress = 1;
            /* A previously-crashed actor's CPU stays FAULTED -- no
             * supervision/restart yet (vm/dev 15.10) -- so its remaining
             * queued messages are drained (freed) without running them,
             * rather than looping forever on a CPU that can't execute.
             */
            if (actor->cpu.status != KQVM_STATUS_FAULTED) {
                kqvm_actor_run_one_message(reg, actor, msg);
            } else {
                kqvm_actor_fail_skipped_message(reg, msg, 0);
            }
            kqvm_actor_message_destroy(msg);
        }
    }
}
