/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* Native calls: awaitAll / awaitAny on futures, with and without a timeout.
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
#include "kqvm/opcode.h"
#include "kqvm/pal.h"
#include "runtime_internal.h"

/* Reads the `array<future<T>>` argument at `futures_addr`: loads its own
 * array view AND resolves T via its element type's own FUTURE descriptor
 * (`future<T>`'s `element_type_id`, the FUTURE payload of
 * doc/format/rtti.md section 5.2). Returns 0 (fault) if `futures_addr`
 * isn't a registered array, or its element type isn't a registered FUTURE
 * type -- both "shouldn't happen for a real compiled caller" conditions,
 * exactly like kqvm_find_dynamic_array_type's own fault-instead-of-
 * synthesize stance above.
 */
static uint64_t kqvm_native_future_at(kqvm_cpu_t* cpu, const kqvm_array_view_t* view, uint32_t index);

static int kqvm_native_read_futures_array(kqvm_cpu_t* cpu, uint64_t futures_addr, kqvm_array_view_t* out_view,
                                          kqvm_type_id_t* out_result_elem_type) {
    if (!kqvm_array_load(cpu, futures_addr, out_view)) {
        return 0;
    }
    const kqvm_type_desc_t* future_desc = kqvm_rtti_get(cpu->rtti, out_view->element_type);
    if (future_desc == NULL || future_desc->kind != KQVM_TDK_FUTURE) {
        return 0;
    }
    *out_result_elem_type = future_desc->element_type_id;
    /* A future is awaited once (spec 11.4 rule 2): one already consumed -- by an await, or by
     * an earlier collector -- or a number that was never one will never resolve, and waiting
     * on it would block for good. It is checked before any future is waited for, so none of
     * the array is consumed when the collector raises. */
    for (uint32_t i = 0; i < out_view->size; i++) {
        uint64_t corr = kqvm_native_future_at(cpu, out_view, i);
        if (cpu->actor_registry == NULL || !kqvm_actor_registry_has_correlation(cpu->actor_registry, corr)) {
            return -1;
        }
    }
    return 1;
}

/* A collector given a future already consumed raises the ActorException a second `await`
 * raises, which a `try` catches. */
static int kqvm_native_throw_consumed_future(kqvm_cpu_t* cpu) {
    static const char message[] = "invalid or already-consumed future handle";
    return kqvm_cpu_throw_exception_with_message(cpu, KQVM_OP_CALLN, "koloq_actor_exception", message,
                                                sizeof(message) - 1);
}

static uint64_t kqvm_native_future_at(kqvm_cpu_t* cpu, const kqvm_array_view_t* view, uint32_t index) {
    uint64_t addr = view->elements_off + (uint64_t)index * view->elem_size;
    return kqvm_val_decode(KQVM_TYPE_FUTURE, cpu->mem->buf + addr).as.u64;
}

/* Root's own per-correlation wait for a CALN native (awaitAll/awaitAny) --
 * the 2-way subset of kqvm_actor_wait_for_correlation's own 3-way dispatch
 * that applies when `cpu->self_actor == NULL` is already guaranteed by the
 * caller (kqvm_native_call's own root/worker split): no concurrent
 * scheduler active for this registry at all (kqvm_actor_registry_has_
 * concurrent_scheduler) -- the OLD synchronous drain, exactly like every
 * other root-side actor-family opcode falls back to; a scheduler IS active
 * -- a real OS blocking wait (kqvm_actor_registry_wait_reply_blocking),
 * safe specifically because root is never dispatched by a worker. Using
 * `wait_reply_blocking` UNCONDITIONALLY here would
 * hang: nothing runs a target's own mailbox message to ever resolve the
 * correlation when no scheduler exists at all to dispatch it.
 */
/* 1 = resolved, -1 = the callee failed (`*out_value` is its failure), 0 =
 * can never resolve -- kqvm_actor_scheduler_run_until's convention. */
static int kqvm_native_root_wait(kqvm_cpu_t* cpu, uint64_t correlation_id, kqvm_val_t* out_value) {
    if (!kqvm_actor_registry_has_concurrent_scheduler(cpu->actor_registry)) {
        return kqvm_actor_scheduler_run_until(cpu->actor_registry, correlation_id, out_value);
    }
    int faulted;
    if (!kqvm_actor_registry_wait_reply_blocking(cpu->actor_registry, correlation_id, out_value, &faulted)) {
        return 0;
    }
    return faulted ? -1 : 1;
}

/* Root's own BOUNDED, NON-CONSUMING mono-thread wait (for the _timeout
 * awaits): like kqvm_actor_scheduler_run_until above, drains
 * whatever mailbox work exists on THIS SAME call stack (no concurrent
 * scheduler to do it instead), but PEEKS (kqvm_actor_registry_peek_reply_
 * ready) rather than consumes, and gives up once `deadline_ns` passes --
 * the mono-thread counterpart to kqvm_actor_registry_peek_reply_blocking's
 * own real OS wait, used when a concurrent scheduler IS active. Returns 1
 * (ready, not yet taken) or 0 (timed out, or a full pass found no actor
 * with a pending message -- the same clean "this will never reply"
 * detection run_until already has, which a timeout budget doesn't change:
 * if nothing could ever make progress, waiting out the rest of the
 * budget wouldn't help either).
 */
static int kqvm_actor_scheduler_peek_until_timeout(kqvm_actor_registry_t* reg, uint64_t correlation_id,
                                                    uint64_t deadline_ns) {
    for (;;) {
        int faulted;
        if (kqvm_actor_registry_peek_reply_ready(reg, correlation_id, &faulted)) {
            return 1;
        }
        if (kqvm_clock_monotonic_ns() >= deadline_ns) {
            return 0;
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
            if (kqvm_actor_registry_peek_reply_ready(reg, correlation_id, &faulted)) {
                return 1;
            }
        }
        if (!made_progress) {
            return 0;
        }
    }
}

/* Root's own bounded, non-consuming readiness wait for the _timeout
 * natives (below) -- the SAME 2-way mono-thread/concurrent-scheduler
 * split kqvm_native_root_wait uses above, but peeking instead of
 * consuming: `correlation_id`'s own pending_replies entry is left alone
 * either way, so a caller checking a whole BATCH (awaitAll_timeout) can
 * peek every one of them in order without an earlier peek disturbing a
 * later one, and a caller that times out leaves every future it looked
 * at fully intact. Returns 1 (ready) or 0 (timed out).
 */
static int kqvm_native_root_wait_timeout(kqvm_cpu_t* cpu, uint64_t correlation_id, uint64_t deadline_ns) {
    kqvm_actor_registry_t* reg = cpu->actor_registry;
    if (!kqvm_actor_registry_has_concurrent_scheduler(reg)) {
        return kqvm_actor_scheduler_peek_until_timeout(reg, correlation_id, deadline_ns);
    }
    return kqvm_actor_registry_peek_reply_blocking(reg, correlation_id, deadline_ns);
}

/* awaitAll<T>(futures: array<future<T>>) -> array<T>, called from ROOT:
 * root never yields (vm/dev 15.9's own invariant), so this is a plain synchronous
 * loop over kqvm_native_root_wait -- no resumable state needed at all,
 * since root blocks its own thread instead of yielding.
 */
int kqvm_native_await_all_root(kqvm_cpu_t* cpu) {
    size_t arg0_size;
    kqvm_val_t futures_val = kqvm_native_read_stack(cpu, 0, &arg0_size);
    kqvm_array_view_t view;
    kqvm_type_id_t result_elem_type;
    kqvm_type_id_t result_array_type;
    int futures_read = kqvm_native_read_futures_array(cpu, futures_val.as.u64, &view, &result_elem_type);
    if (futures_read < 0) {
        return kqvm_native_throw_consumed_future(cpu);
    }
    if (futures_read == 0 ||
        !kqvm_find_dynamic_array_type(cpu->rtti, result_elem_type, &result_array_type)) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }

    uint32_t count = view.size;
    kqvm_val_t result_array;
    if (!kqvm_array_create(cpu, result_array_type, count, count, 1, &result_array)) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    kqvm_array_view_t result_view;
    kqvm_array_load(cpu, result_array.as.u64, &result_view);

    /* Every future is waited for, then the first failure in list order is
     * raised: none is left pending. */
    int failed = 0;
    kqvm_val_t first_failure = kqvm_val_none();
    for (uint32_t i = 0; i < count; i++) {
        uint64_t corr = kqvm_native_future_at(cpu, &view, i);
        kqvm_val_t value;
        int got = kqvm_native_root_wait(cpu, corr, &value);
        if (got == 0) {
            kqvm_value_transfer_free((kqvm_value_transfer_t*)(uintptr_t)first_failure.as.u64);
            cpu->fault_opcode = KQVM_OP_CALLN;
            cpu->status = KQVM_STATUS_FAULTED;
            return 0;
        }
        if (got < 0) {
            if (failed) {
                kqvm_value_transfer_free((kqvm_value_transfer_t*)(uintptr_t)value.as.u64);
            } else {
                failed = 1;
                first_failure = value;
            }
            continue;
        }
        size_t elem_addr = (size_t)result_view.elements_off + (size_t)i * result_view.elem_size;
        value = kqvm_actor_open_reply(cpu, value);
        kqvm_actor_store_reply_elem(cpu, elem_addr, value, result_view.elem_size);
    }
    if (failed) {
        return kqvm_actor_raise_callee_failure(cpu, first_failure, KQVM_OP_CALLN);
    }

    kqvm_native_write_stack(cpu, arg0_size, result_array);
    return 1;
}

/* awaitAll<T>(futures: array<future<T>>) -> array<T>, called from a
 * WORKER-dispatched actor: the real generalization (part CALN) of vm/dev 15.9's
 * single-correlation yield/resume mechanism to a SEQUENCE of futures.
 * kqvm_cpu_run resumes CALN_IMM by simply re-fetching it from scratch
 * (TARGET(CALN_IMM) rolls `cpu->pc` back to `cpu->cur_instr_pc` right
 * before yielding) -- this function tells "fresh call" from "resuming"
 * via `self->await_active`/`await_native_id` (kqvm_actor_t's own doc
 * comment), never by anything the generic yield/resume machinery tracks
 * (that machinery -- `has_pending_wait`/`pending_wait_*` -- is reused
 * per-element underneath, exactly like ACTOR_CALL_WAIT/FUTURE_WAIT, but
 * gets cleared by kqvm_actor_registry_complete_reply before a resume would
 * ever see it).
 *
 * Once every future has resolved (checked/waited on in order -- an
 * already-resolved one, common once earlier ones took a while, is
 * consumed synchronously via kqvm_actor_registry_register_native_waiter's
 * own "already resolved" fast path with no yield at all), builds and
 * returns the result array, freeing the resumable scratch state either
 * way (success or fault).
 */
/* Whether waiting for `correlation_id` from this actor would close a cycle of
 * waits, as FUTURE_WAIT asks (spec 11.3 rule 4): `cycle` then names it, and
 * nothing is recorded; otherwise the wait is recorded for the others' checks.
 * awaitAll and awaitAny wait for their futures one at a time, so one edge at a
 * time, as `=>` does: a cycle through any of them is found. */
static int kqvm_native_await_closes_cycle(kqvm_cpu_t* cpu, uint64_t correlation_id, kqvm_wait_cycle_t* cycle) {
    cycle->len = (cpu->actor_registry == NULL)
                     ? 0
                     : kqvm_actor_registry_begin_wait(cpu->actor_registry, correlation_id, cpu->actor_id, cycle->path,
                                                     sizeof(cycle->path) / sizeof(cycle->path[0]));
    return cycle->len != 0;
}

int kqvm_native_await_all_worker(kqvm_cpu_t* cpu) {
    kqvm_actor_t* self = cpu->self_actor;

    if (self->await_active && self->await_native_id == KQVM_NATIVE_ID_ACTOR_AWAIT_ALL) {
        /* Resuming: the future at await_next_index just resolved, or failed
         * (kqvm_actor_resume_message leaves a failure here for this native). */
        if (cpu->pending_wait_faulted) {
            cpu->pending_wait_faulted = 0;
            kqvm_actor_await_record_failure(self, cpu->pending_wait_failure);
            cpu->pending_wait_failure = kqvm_val_none();
            self->await_results[self->await_next_index] = kqvm_val_none();
        } else {
            self->await_results[self->await_next_index] = cpu->pending_wait_native_value;
        }
        self->await_next_index++;
    } else {
        size_t arg0_size;
        kqvm_val_t futures_val = kqvm_native_read_stack(cpu, 0, &arg0_size);
        kqvm_array_view_t view;
        kqvm_type_id_t result_elem_type;
        kqvm_type_id_t result_array_type;
        int futures_read = kqvm_native_read_futures_array(cpu, futures_val.as.u64, &view, &result_elem_type);
        if (futures_read < 0) {
            return kqvm_native_throw_consumed_future(cpu);
        }
        if (futures_read == 0 ||
            !kqvm_find_dynamic_array_type(cpu->rtti, result_elem_type, &result_array_type)) {
            cpu->fault_opcode = KQVM_OP_CALLN;
            cpu->status = KQVM_STATUS_FAULTED;
            return 0;
        }

        uint32_t count = view.size;
        uint64_t* corr_ids = NULL;
        kqvm_val_t* results = NULL;
        if (count > 0) {
            corr_ids = (uint64_t*)pal_alloc(sizeof(uint64_t) * count);
            results = (kqvm_val_t*)pal_alloc(sizeof(kqvm_val_t) * count);
            if (corr_ids == NULL || results == NULL) {
                pal_free(corr_ids);
                pal_free(results);
                cpu->fault_opcode = KQVM_OP_CALLN;
                cpu->status = KQVM_STATUS_FAULTED;
                return 0;
            }
            for (uint32_t i = 0; i < count; i++) {
                corr_ids[i] = kqvm_native_future_at(cpu, &view, i);
                results[i] = kqvm_val_none(); /* dropped on cleanup: never garbage */
            }
        }

        self->await_active = 1;
        self->await_native_id = KQVM_NATIVE_ID_ACTOR_AWAIT_ALL;
        self->await_failed = 0;
        self->await_failure = kqvm_val_none();
        self->await_correlation_ids = corr_ids;
        self->await_count = count;
        self->await_next_index = 0;
        self->await_results = results;
        self->await_result_array_type = result_array_type;
        self->await_reply_delta = arg0_size;
    }

    for (; self->await_next_index < self->await_count; self->await_next_index++) {
        uint64_t corr = self->await_correlation_ids[self->await_next_index];
        kqvm_wait_cycle_t cycle;
        if (kqvm_native_await_closes_cycle(cpu, corr, &cycle)) {
            /* Stopped here, as `=>` on this future would be. */
            if (self->await_failed) {
                kqvm_value_transfer_free((kqvm_value_transfer_t*)(uintptr_t)self->await_failure.as.u64);
            }
            pal_free(self->await_correlation_ids);
            kqvm_actor_drop_await_results(self);
            self->await_active = 0;
            self->await_failed = 0;
            self->await_failure = kqvm_val_none();
            self->await_correlation_ids = NULL;
            self->await_results = NULL;
            return kqvm_actor_throw_deadlock(cpu, &cycle, KQVM_OP_CALLN);
        }
        kqvm_val_t value;
        int faulted;
        /* the wait is noted before the waiter is registered: from then on, the thread that
         * resolves it writes these fields, ordered after these writes by the registry's lock */
        cpu->pending_wait_correlation_id = corr;
        cpu->pending_wait_opcode = KQVM_OP_CALLN;
        cpu->has_pending_wait = 1;
        if (kqvm_actor_registry_register_native_waiter(cpu->actor_registry, corr, self, &value, &faulted)) {
            cpu->has_pending_wait = 0;           /* resolved already: nobody else saw the wait */
            if (faulted) {
                kqvm_actor_await_record_failure(self, value);
                self->await_results[self->await_next_index] = kqvm_val_none();
                continue;
            }
            self->await_results[self->await_next_index] = value;
            continue;
        }
        /* Not yet resolved -- yield; TARGET(CALN_IMM) rolls PC back so
         * this whole function re-runs from the top next time. */
        kqvm_cpu_request_yield(cpu, corr);
        return 1;
    }

    if (self->await_failed) {
        /* Every future has been waited for: raise the first failure. */
        kqvm_val_t failure = self->await_failure;
        pal_free(self->await_correlation_ids);
        kqvm_actor_drop_await_results(self);
        self->await_active = 0;
        self->await_failed = 0;
        self->await_failure = kqvm_val_none();
        self->await_correlation_ids = NULL;
        self->await_results = NULL;
        return kqvm_actor_raise_callee_failure(cpu, failure, KQVM_OP_CALLN);
    }

    kqvm_val_t result_array;
    int ok = kqvm_array_create(cpu, self->await_result_array_type, self->await_count, self->await_count, 1,
                               &result_array);
    if (ok) {
        kqvm_array_view_t result_view;
        kqvm_array_load(cpu, result_array.as.u64, &result_view);
        for (uint32_t i = 0; i < self->await_count; i++) {
            size_t elem_addr = (size_t)result_view.elements_off + (size_t)i * result_view.elem_size;
            kqvm_val_t v = kqvm_actor_open_reply(cpu, self->await_results[i]);
            self->await_results[i] = kqvm_val_none();
            kqvm_actor_store_reply_elem(cpu, elem_addr, v, result_view.elem_size);
        }
    }

    size_t reply_delta = self->await_reply_delta;
    pal_free(self->await_correlation_ids);
    kqvm_actor_drop_await_results(self);
    self->await_active = 0;
    self->await_correlation_ids = NULL;
    self->await_results = NULL;

    if (!ok) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    kqvm_native_write_stack(cpu, reply_delta, result_array);
    return 1;
}

/* awaitAny<T>(futures: array<future<T>>) -> T, called from ROOT: waits on
 * the FIRST future in list order only, not whichever resolves earliest.
 */
/* awaitAny awaits the first future of its array; the others keep running
 * and their results are dropped (spec 11.4 rule 4): a failure of theirs is
 * not one of a future never awaited. */
static void kqvm_await_any_abandon_rest(kqvm_cpu_t* cpu, const kqvm_array_view_t* view) {
    if (cpu->actor_registry == NULL) {
        return;
    }
    for (uint32_t i = 1; i < view->size; i++) {
        kqvm_actor_registry_abandon_reply(cpu->actor_registry, kqvm_native_future_at(cpu, view, i));
    }
}

int kqvm_native_await_any_root(kqvm_cpu_t* cpu) {
    size_t arg0_size;
    kqvm_val_t futures_val = kqvm_native_read_stack(cpu, 0, &arg0_size);
    kqvm_array_view_t view;
    kqvm_type_id_t result_elem_type;
    int futures_read = kqvm_native_read_futures_array(cpu, futures_val.as.u64, &view, &result_elem_type);
    if (futures_read < 0) {
        return kqvm_native_throw_consumed_future(cpu);
    }
    if (futures_read == 0 || view.size == 0) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    uint64_t corr = kqvm_native_future_at(cpu, &view, 0);
    kqvm_await_any_abandon_rest(cpu, &view);
    kqvm_val_t value;
    int got = kqvm_native_root_wait(cpu, corr, &value);
    if (got < 0) {
        return kqvm_actor_raise_callee_failure(cpu, value, KQVM_OP_CALLN);
    }
    if (got == 0) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    kqvm_native_write_stack(cpu, arg0_size, kqvm_actor_open_reply(cpu, value));
    return 1;
}

/* awaitAny<T>(futures: array<future<T>>) -> T, called from a WORKER-
 * dispatched actor: a SINGLE correlation, so this reuses the yield
 * mechanism directly with no index/results-array bookkeeping at all --
 * unlike awaitAll, `await_active` alone is enough to tell resume from a
 * fresh call.
 */
int kqvm_native_await_any_worker(kqvm_cpu_t* cpu) {
    kqvm_actor_t* self = cpu->self_actor;

    if (self->await_active && self->await_native_id == KQVM_NATIVE_ID_ACTOR_AWAIT_ANY) {
        self->await_active = 0;
        if (cpu->pending_wait_faulted) {
            kqvm_val_t failure = cpu->pending_wait_failure;
            cpu->pending_wait_faulted = 0;
            cpu->pending_wait_failure = kqvm_val_none();
            return kqvm_actor_raise_callee_failure(cpu, failure, KQVM_OP_CALLN);
        }
        kqvm_native_write_stack(cpu, self->await_reply_delta, kqvm_actor_open_reply(cpu, cpu->pending_wait_native_value));
        return 1;
    }

    size_t arg0_size;
    kqvm_val_t futures_val = kqvm_native_read_stack(cpu, 0, &arg0_size);
    kqvm_array_view_t view;
    kqvm_type_id_t result_elem_type;
    int futures_read = kqvm_native_read_futures_array(cpu, futures_val.as.u64, &view, &result_elem_type);
    if (futures_read < 0) {
        return kqvm_native_throw_consumed_future(cpu);
    }
    if (futures_read == 0 || view.size == 0) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    uint64_t corr = kqvm_native_future_at(cpu, &view, 0);
    kqvm_await_any_abandon_rest(cpu, &view);

    kqvm_wait_cycle_t cycle;
    if (kqvm_native_await_closes_cycle(cpu, corr, &cycle)) {
        return kqvm_actor_throw_deadlock(cpu, &cycle, KQVM_OP_CALLN); /* a wait cycle: deadlock */
    }
    kqvm_val_t value;
    int faulted;
    /* noted before the waiter is registered, as for awaitAll */
    self->await_active = 1;
    self->await_native_id = KQVM_NATIVE_ID_ACTOR_AWAIT_ANY;
    self->await_reply_delta = arg0_size;
    cpu->pending_wait_correlation_id = corr;
    cpu->pending_wait_opcode = KQVM_OP_CALLN;
    cpu->has_pending_wait = 1;
    if (kqvm_actor_registry_register_native_waiter(cpu->actor_registry, corr, self, &value, &faulted)) {
        cpu->has_pending_wait = 0;               /* resolved already: nobody else saw the wait */
        self->await_active = 0;
        if (faulted) {
            return kqvm_actor_raise_callee_failure(cpu, value, KQVM_OP_CALLN);
        }
        kqvm_native_write_stack(cpu, arg0_size, kqvm_actor_open_reply(cpu, value));
        return 1;
    }

    kqvm_cpu_request_yield(cpu, corr);
    return 1;
}

/* ---- CALN_IMM: actor_await_all_timeout/actor_await_any_timeout -----------
 * awaitAll(futures, timeoutMs)/awaitAny(futures, timeoutMs)
 * (they rest on vm/dev 15.15's timers: a
 * WORKER-dispatched actor needs a guaranteed wake at the deadline even if
 * every future it's waiting on never resolves at all). Both make
 * a NON-CONSUMING readiness check against every future in order
 * (so a caller that times out leaves every future it looked at fully
 * intact: a peek, never a take), throwing a
 * real, catchable `koloq_actor_exception` (root.ActorException) rather
 * than faulting the CPU if the shared deadline passes first.
 */

/* Frees this actor's own resumable awaitAll_timeout scratch state and
 * clears `await_active` -- the shared tail every exit path (success,
 * fault, or a thrown timeout) of kqvm_native_await_all_timeout_worker
 * needs. `await_correlation_ids`/`await_results` are NULL-safe to free
 * (pal_free) even for a 0-count await that never allocated them.
 */
static void kqvm_native_await_all_timeout_worker_cleanup(kqvm_actor_t* self) {
    pal_free(self->await_correlation_ids);
    kqvm_actor_drop_await_results(self);
    self->await_active = 0;
    self->await_correlation_ids = NULL;
    self->await_results = NULL;
}

/* Arms (if not already armed for this whole await -- `await_timer_armed`'s
 * own doc comment, actor.h) this actor's own private deadline gate: mints
 * a fresh correlation nothing ever resolves normally, registers as its own
 * native waiter (giving kqvm_actor_registry_timeout_waiter a reg->mutex-
 * guarded entry to atomically race against), and arms an
 * KQVM_TIMER_KIND_INTERNAL_WAIT entry for it. Returns 0 (cpu faulted, no
 * timers subsystem configured -- can't guarantee a wake at the deadline at
 * all) or 1.
 */
static int kqvm_native_await_timeout_worker_arm_gate(kqvm_cpu_t* cpu, kqvm_actor_t* self) {
    if (self->await_timer_armed) {
        return 1;
    }
    kqvm_actor_registry_t* reg = cpu->actor_registry;
    if (reg->timers == NULL) {
        return 0;
    }
    uint64_t gate = kqvm_actor_registry_new_correlation_id(reg);
    self->await_gate_correlation_id = gate;
    /* The wait is a native's, said before the gate is registered: from then on the deadline's
     * thread reads the opcode, under the registry's lock (kqvm_actor_registry_timeout_waiter).
     * The opcode left by an earlier wait of this actor -- a call, a future -- would have its
     * resume take the deadline for that wait's own (kqvm_actor_resume_message), raise a call's
     * timeout in place of this await's, and leave the await's state active for the next one. */
    cpu->pending_wait_opcode = KQVM_OP_CALLN;
    kqvm_val_t dummy_value;
    int dummy_faulted;
    kqvm_actor_registry_register_native_waiter(reg, gate, self, &dummy_value, &dummy_faulted);
    if (!kqvm_timer_manager_arm_internal_wait(reg->timers, cpu->actor_id, gate, self->await_deadline_ns)) {
        return 0;
    }
    self->await_timer_armed = 1;
    return 1;
}

/* Explicit cleanup of this actor's own deadline gate (if armed) -- called
 * on EVERY exit from the whole await (success, fault, or the timeout
 * itself): see `await_gate_correlation_id`'s own doc comment (actor.h) for
 * why leaving an armed gate to fire into the void on success is unsafe,
 * not merely wasteful. The return value is deliberately ignored here (the
 * caller already knows why it's cleaning up -- winning or losing this
 * particular race isn't news to it).
 */
static void kqvm_native_await_timeout_worker_disarm_gate(kqvm_cpu_t* cpu, kqvm_actor_t* self) {
    if (!self->await_timer_armed) {
        return;
    }
    kqvm_actor_registry_timeout_waiter(cpu->actor_registry, self->await_gate_correlation_id, self, 0);
    self->await_timer_armed = 0;
}

/* Its deadline ended the wait: no reply woke the actor, so it is still among those the next
 * reply of any actor wakes (kqvm_actor_registry_add_peek_waiter), and it leaves that list here:
 * the await is over, and the list holds only actors that wait. A wake by a reply cleared the
 * list already, and a stop takes it out itself (kqvm_actor_resume_message). What keeps a late
 * wake from resuming the actor's next wait -- a call, a future -- as if answered is the wake
 * itself, which names this await's gate (kqvm_scheduler_wake_wait): a reply may have taken its
 * copy of the list before this, and wake from it after.
 */
static void kqvm_native_await_timeout_worker_leave_peek(kqvm_cpu_t* cpu, kqvm_actor_t* self) {
    kqvm_actor_registry_remove_peek_waiter(cpu->actor_registry, self);
}

/* Yields on the wait, its gate armed: woken by the next reply of any actor, to look at its
 * futures again, or by its deadline.
 */
static void kqvm_native_await_timeout_worker_yield(kqvm_cpu_t* cpu, kqvm_actor_t* self) {
    kqvm_actor_registry_add_peek_waiter(cpu->actor_registry, self, self->await_gate_correlation_id);
    kqvm_cpu_request_yield(cpu, self->await_gate_correlation_id);
}

int kqvm_native_await_all_timeout_root(kqvm_cpu_t* cpu) {
    size_t arg0_size, arg1_size;
    kqvm_val_t futures_val = kqvm_native_read_stack(cpu, 0, &arg0_size);
    kqvm_val_t timeout_val = kqvm_native_read_stack(cpu, arg0_size, &arg1_size);
    size_t delta = arg0_size + arg1_size;
    int64_t timeout_ms = timeout_val.as.i64;
    if (timeout_ms > 0) {   /* the deadline of its chain of callers, at the latest */
        timeout_ms = kqvm_cpu_call_limit_ms(cpu, timeout_ms > (int64_t)UINT32_MAX ? UINT32_MAX : (uint32_t)timeout_ms);
    }
    uint64_t deadline_ns =
        kqvm_clock_monotonic_ns() + (uint64_t)(timeout_ms > 0 ? timeout_ms : 0) * 1000000ULL;

    kqvm_array_view_t view;
    kqvm_type_id_t result_elem_type;
    kqvm_type_id_t result_array_type;
    int futures_read = kqvm_native_read_futures_array(cpu, futures_val.as.u64, &view, &result_elem_type);
    if (futures_read < 0) {
        return kqvm_native_throw_consumed_future(cpu);
    }
    if (futures_read == 0 ||
        !kqvm_find_dynamic_array_type(cpu->rtti, result_elem_type, &result_array_type)) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }

    uint32_t count = view.size;
    uint64_t* corr_ids = NULL;
    if (count > 0) {
        corr_ids = (uint64_t*)pal_alloc(sizeof(uint64_t) * count);
        if (corr_ids == NULL) {
            cpu->fault_opcode = KQVM_OP_CALLN;
            cpu->status = KQVM_STATUS_FAULTED;
            return 0;
        }
        for (uint32_t i = 0; i < count; i++) {
            corr_ids[i] = kqvm_native_future_at(cpu, &view, i);
        }
    }

    for (uint32_t i = 0; i < count; i++) {
        if (!kqvm_native_root_wait_timeout(cpu, corr_ids[i], deadline_ns)) {
            pal_free(corr_ids);
            return kqvm_native_throw_await_timeout(cpu, "all_responses: timed out waiting for futures");
        }
    }

    kqvm_val_t result_array;
    int ok = kqvm_array_create(cpu, result_array_type, count, count, 1, &result_array);
    int failed = 0;
    kqvm_val_t first_failure = kqvm_val_none();
    if (ok) {
        kqvm_array_view_t result_view;
        kqvm_array_load(cpu, result_array.as.u64, &result_view);
        for (uint32_t i = 0; i < count; i++) {
            kqvm_val_t value;
            int faulted;
            if (!kqvm_actor_registry_take_reply_any(cpu->actor_registry, corr_ids[i], &value, &faulted)) {
                ok = 0;
                break;
            }
            if (faulted) {
                /* Every future is consumed; the first failure is raised. */
                if (failed) {
                    kqvm_value_transfer_free((kqvm_value_transfer_t*)(uintptr_t)value.as.u64);
                } else {
                    failed = 1;
                    first_failure = value;
                }
                continue;
            }
            size_t elem_addr = (size_t)result_view.elements_off + (size_t)i * result_view.elem_size;
            value = kqvm_actor_open_reply(cpu, value);
            kqvm_actor_store_reply_elem(cpu, elem_addr, value, result_view.elem_size);
        }
    }
    pal_free(corr_ids);
    if (ok && failed) {
        return kqvm_actor_raise_callee_failure(cpu, first_failure, KQVM_OP_CALLN);
    }
    kqvm_value_transfer_free((kqvm_value_transfer_t*)(uintptr_t)first_failure.as.u64);
    if (!ok) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    kqvm_native_write_stack(cpu, delta, result_array);
    return 1;
}

/* awaitAll(futures, timeoutMs), called from a WORKER-dispatched actor:
 * generalizes kqvm_native_await_all_worker's own sequential per-index
 * resume, but PEEKS (never consumes while waiting -- unlike the plain,
 * un-timed awaitAll, which consumes each future the moment its own
 * per-index register_native_waiter resolves) so a timeout leaves every
 * future in the batch fully intact. Blocking on an unready index adds
 * this actor to the registry's broadcast peek-waiter list (woken on ANY
 * resolution anywhere, not just this batch's own) and arms (once, for the
 * whole await) a private deadline gate -- see
 * kqvm_native_await_timeout_worker_arm_gate's own doc comment.
 */
int kqvm_native_await_all_timeout_worker(kqvm_cpu_t* cpu) {
    kqvm_actor_t* self = cpu->self_actor;
    kqvm_actor_registry_t* reg = cpu->actor_registry;

    if (self->await_active && self->await_native_id == KQVM_NATIVE_ID_ACTOR_AWAIT_ALL_TIMEOUT) {
        int timed_out = cpu->pending_wait_timed_out;
        cpu->pending_wait_timed_out = 0;
        if (timed_out) {
            kqvm_native_await_timeout_worker_leave_peek(cpu, self);
            kqvm_native_await_timeout_worker_disarm_gate(cpu, self);
            kqvm_native_await_all_timeout_worker_cleanup(self);
            return kqvm_native_throw_await_timeout(cpu, "all_responses: timed out waiting for futures");
        }
        /* Woken because something (maybe unrelated) resolved -- fall
         * through and re-peek from `await_next_index` onward. */
    } else {
        size_t arg0_size, arg1_size;
        kqvm_val_t futures_val = kqvm_native_read_stack(cpu, 0, &arg0_size);
        kqvm_val_t timeout_val = kqvm_native_read_stack(cpu, arg0_size, &arg1_size);
        size_t delta = arg0_size + arg1_size;
        int64_t timeout_ms = timeout_val.as.i64;
        if (timeout_ms > 0) {   /* the deadline of its chain of callers, at the latest */
            timeout_ms = kqvm_cpu_call_limit_ms(cpu, timeout_ms > (int64_t)UINT32_MAX ? UINT32_MAX : (uint32_t)timeout_ms);
        }

        kqvm_array_view_t view;
        kqvm_type_id_t result_elem_type;
        kqvm_type_id_t result_array_type;
        int futures_read = kqvm_native_read_futures_array(cpu, futures_val.as.u64, &view, &result_elem_type);
        if (futures_read < 0) {
            return kqvm_native_throw_consumed_future(cpu);
        }
        if (futures_read == 0 ||
            !kqvm_find_dynamic_array_type(cpu->rtti, result_elem_type, &result_array_type)) {
            cpu->fault_opcode = KQVM_OP_CALLN;
            cpu->status = KQVM_STATUS_FAULTED;
            return 0;
        }

        uint32_t count = view.size;
        uint64_t* corr_ids = NULL;
        kqvm_val_t* results = NULL;
        if (count > 0) {
            corr_ids = (uint64_t*)pal_alloc(sizeof(uint64_t) * count);
            results = (kqvm_val_t*)pal_alloc(sizeof(kqvm_val_t) * count);
            if (corr_ids == NULL || results == NULL) {
                pal_free(corr_ids);
                pal_free(results);
                cpu->fault_opcode = KQVM_OP_CALLN;
                cpu->status = KQVM_STATUS_FAULTED;
                return 0;
            }
            for (uint32_t i = 0; i < count; i++) {
                corr_ids[i] = kqvm_native_future_at(cpu, &view, i);
                results[i] = kqvm_val_none(); /* dropped on cleanup: never garbage */
            }
        }

        self->await_active = 1;
        self->await_native_id = KQVM_NATIVE_ID_ACTOR_AWAIT_ALL_TIMEOUT;
        self->await_correlation_ids = corr_ids;
        self->await_count = count;
        self->await_next_index = 0;
        self->await_results = results;
        self->await_result_array_type = result_array_type;
        self->await_reply_delta = delta;
        self->await_deadline_ns = kqvm_clock_monotonic_ns() + (uint64_t)(timeout_ms > 0 ? timeout_ms : 0) * 1000000ULL;
        self->await_timer_armed = 0;
    }

    for (; self->await_next_index < self->await_count; self->await_next_index++) {
        uint64_t corr = self->await_correlation_ids[self->await_next_index];
        int faulted;
        if (kqvm_actor_registry_peek_reply_ready(reg, corr, &faulted)) {
            continue;
        }
        kqvm_wait_cycle_t cycle;
        cycle.len = kqvm_actor_registry_check_wait(reg, corr, cpu->actor_id, cycle.path,
                                                  sizeof(cycle.path) / sizeof(cycle.path[0]));
        if (cycle.len != 0) {
            /* a wait cycle; the futures stay pending, as after a timeout. */
            kqvm_native_await_timeout_worker_disarm_gate(cpu, self);
            kqvm_native_await_all_timeout_worker_cleanup(self);
            return kqvm_actor_throw_deadlock(cpu, &cycle, KQVM_OP_CALLN);
        }
        if (!kqvm_native_await_timeout_worker_arm_gate(cpu, self)) {
            kqvm_native_await_all_timeout_worker_cleanup(self);
            cpu->fault_opcode = KQVM_OP_CALLN;
            cpu->status = KQVM_STATUS_FAULTED;
            return 0;
        }
        kqvm_native_await_timeout_worker_yield(cpu, self);
        return 1;
    }

    kqvm_native_await_timeout_worker_disarm_gate(cpu, self);

    kqvm_val_t result_array = kqvm_val_none(); /* read only once created (`ok`); MSVC C4701 */
    int ok = 1;
    int failed = 0;
    kqvm_val_t first_failure = kqvm_val_none();
    for (uint32_t i = 0; i < self->await_count && ok; i++) {
        kqvm_val_t value;
        int faulted;
        if (!kqvm_actor_registry_take_reply_any(reg, self->await_correlation_ids[i], &value, &faulted)) {
            ok = 0;
            break;
        }
        if (faulted) {
            /* Every future is consumed; the first failure is raised. */
            if (failed) {
                kqvm_value_transfer_free((kqvm_value_transfer_t*)(uintptr_t)value.as.u64);
            } else {
                failed = 1;
                first_failure = value;
            }
            value = kqvm_val_none();
        }
        self->await_results[i] = value;
    }
    if (ok && failed) {
        kqvm_native_await_all_timeout_worker_cleanup(self);
        return kqvm_actor_raise_callee_failure(cpu, first_failure, KQVM_OP_CALLN);
    }
    kqvm_value_transfer_free((kqvm_value_transfer_t*)(uintptr_t)first_failure.as.u64);
    if (ok) {
        ok = kqvm_array_create(cpu, self->await_result_array_type, self->await_count, self->await_count, 1,
                               &result_array);
        if (ok) {
            kqvm_array_view_t result_view;
            kqvm_array_load(cpu, result_array.as.u64, &result_view);
            for (uint32_t i = 0; i < self->await_count; i++) {
                size_t elem_addr = (size_t)result_view.elements_off + (size_t)i * result_view.elem_size;
                kqvm_val_t v = kqvm_actor_open_reply(cpu, self->await_results[i]);
                self->await_results[i] = kqvm_val_none();
                kqvm_actor_store_reply_elem(cpu, elem_addr, v, result_view.elem_size);
            }
        }
    }

    size_t reply_delta = self->await_reply_delta;
    kqvm_native_await_all_timeout_worker_cleanup(self);

    if (!ok) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    kqvm_native_write_stack(cpu, reply_delta, result_array);
    return 1;
}

int kqvm_native_await_any_timeout_root(kqvm_cpu_t* cpu) {
    size_t arg0_size, arg1_size;
    kqvm_val_t futures_val = kqvm_native_read_stack(cpu, 0, &arg0_size);
    kqvm_val_t timeout_val = kqvm_native_read_stack(cpu, arg0_size, &arg1_size);
    size_t delta = arg0_size + arg1_size;
    int64_t timeout_ms = timeout_val.as.i64;
    if (timeout_ms > 0) {   /* the deadline of its chain of callers, at the latest */
        timeout_ms = kqvm_cpu_call_limit_ms(cpu, timeout_ms > (int64_t)UINT32_MAX ? UINT32_MAX : (uint32_t)timeout_ms);
    }
    uint64_t deadline_ns =
        kqvm_clock_monotonic_ns() + (uint64_t)(timeout_ms > 0 ? timeout_ms : 0) * 1000000ULL;

    kqvm_array_view_t view;
    kqvm_type_id_t result_elem_type;
    int futures_read = kqvm_native_read_futures_array(cpu, futures_val.as.u64, &view, &result_elem_type);
    if (futures_read < 0) {
        return kqvm_native_throw_consumed_future(cpu);
    }
    if (futures_read == 0 || view.size == 0) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    uint64_t corr = kqvm_native_future_at(cpu, &view, 0);

    if (!kqvm_native_root_wait_timeout(cpu, corr, deadline_ns)) {
        return kqvm_native_throw_await_timeout(cpu, "first_response: timed out waiting for a future");
    }
    kqvm_val_t value;
    int faulted;
    if (!kqvm_actor_registry_take_reply_any(cpu->actor_registry, corr, &value, &faulted)) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    if (faulted) {
        return kqvm_actor_raise_callee_failure(cpu, value, KQVM_OP_CALLN);
    }
    kqvm_native_write_stack(cpu, delta, kqvm_actor_open_reply(cpu, value));
    return 1;
}

/* awaitAny(futures, timeoutMs), called from a WORKER-dispatched actor:
 * a single correlation (list order's own first element, matching awaitAny's
 * existing simplification), so no index/results bookkeeping -- re-derives
 * `futures_val`/`corr` fresh from the stack on every entry (fresh call OR
 * resume alike, cheap and side-effect-free) rather than persisting them,
 * unlike awaitAll_timeout above which genuinely needs to persist a whole
 * array across yields.
 */
int kqvm_native_await_any_timeout_worker(kqvm_cpu_t* cpu) {
    kqvm_actor_t* self = cpu->self_actor;
    kqvm_actor_registry_t* reg = cpu->actor_registry;

    if (self->await_active && self->await_native_id == KQVM_NATIVE_ID_ACTOR_AWAIT_ANY_TIMEOUT) {
        int timed_out = cpu->pending_wait_timed_out;
        cpu->pending_wait_timed_out = 0;
        if (timed_out) {
            kqvm_native_await_timeout_worker_leave_peek(cpu, self);
            kqvm_native_await_timeout_worker_disarm_gate(cpu, self);
            self->await_active = 0;
            return kqvm_native_throw_await_timeout(cpu, "first_response: timed out waiting for a future");
        }
    } else {
        size_t arg0_size, arg1_size;
        kqvm_native_read_stack(cpu, 0, &arg0_size);
        kqvm_val_t timeout_val = kqvm_native_read_stack(cpu, arg0_size, &arg1_size);
        int64_t timeout_ms = timeout_val.as.i64;
        if (timeout_ms > 0) {   /* the deadline of its chain of callers, at the latest */
            timeout_ms = kqvm_cpu_call_limit_ms(cpu, timeout_ms > (int64_t)UINT32_MAX ? UINT32_MAX : (uint32_t)timeout_ms);
        }
        self->await_active = 1;
        self->await_native_id = KQVM_NATIVE_ID_ACTOR_AWAIT_ANY_TIMEOUT;
        self->await_reply_delta = arg0_size + arg1_size;
        self->await_deadline_ns = kqvm_clock_monotonic_ns() + (uint64_t)(timeout_ms > 0 ? timeout_ms : 0) * 1000000ULL;
        self->await_timer_armed = 0;
    }

    size_t arg0_size;
    kqvm_val_t futures_val = kqvm_native_read_stack(cpu, 0, &arg0_size);
    kqvm_array_view_t view;
    kqvm_type_id_t result_elem_type;
    int futures_read = kqvm_native_read_futures_array(cpu, futures_val.as.u64, &view, &result_elem_type);
    if (futures_read < 0) {
        kqvm_native_await_timeout_worker_disarm_gate(cpu, self);
        self->await_active = 0;
        return kqvm_native_throw_consumed_future(cpu);
    }
    if (futures_read == 0 || view.size == 0) {
        self->await_active = 0;
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    uint64_t corr = kqvm_native_future_at(cpu, &view, 0);

    int faulted;
    if (kqvm_actor_registry_peek_reply_ready(reg, corr, &faulted)) {
        kqvm_native_await_timeout_worker_disarm_gate(cpu, self);
        self->await_active = 0;
        kqvm_val_t value;
        if (!kqvm_actor_registry_take_reply_any(reg, corr, &value, &faulted)) {
            cpu->fault_opcode = KQVM_OP_CALLN;
            cpu->status = KQVM_STATUS_FAULTED;
            return 0;
        }
        if (faulted) {
            return kqvm_actor_raise_callee_failure(cpu, value, KQVM_OP_CALLN);
        }
        kqvm_native_write_stack(cpu, self->await_reply_delta, kqvm_actor_open_reply(cpu, value));
        return 1;
    }
    {
        kqvm_wait_cycle_t cycle;
        cycle.len = kqvm_actor_registry_check_wait(reg, corr, cpu->actor_id, cycle.path,
                                                  sizeof(cycle.path) / sizeof(cycle.path[0]));
        if (cycle.len != 0) {
            /* a wait cycle; the future stays pending, as after a timeout. */
            kqvm_native_await_timeout_worker_disarm_gate(cpu, self);
            self->await_active = 0;
            return kqvm_actor_throw_deadlock(cpu, &cycle, KQVM_OP_CALLN);
        }
    }

    if (!kqvm_native_await_timeout_worker_arm_gate(cpu, self)) {
        self->await_active = 0;
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    kqvm_native_await_timeout_worker_yield(cpu, self);
    return 1;
}
