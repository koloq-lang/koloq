/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* actor_glue.c -- actors on the frame-register VM (design 3.7).
 *
 * The engine (src/actor/actor.c) keeps the registry, the mailboxes, the
 * scheduler and its workers, the timers and the futures. This file is the
 * frame-shaped glue for kqvm (actor_glue.h): a message is laid out as a frame -- self and the arguments in
 * the slots of a window called from a synthetic root frame whose code is the
 * sentinel word, so that the message's return ends it and its reply is in the
 * root's slot 0; an `await` suspends the whole VM (its stack and call stack stay
 * as they are) and the resume writes the reply into the destination slot. The
 * spawn and call handlers of cpu.c build their messages here.
 */
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

#include "kqvm/call_context.h"
#include "kqvm/determinism.h"
#include "kqvm/link.h"
#include "kqvm/native_mask.h"
#include "kqvm/remote.h"
#include "kqvm/vm.h"
#include "kqvm/actor_glue.h"
#include "kqvm/program.h"
#include "runtime_internal.h"
#include "kqvm/pal.h"
#include "kqvm/profile.h"

/* ---- method ids ---------------------------------------------------------------
 * On kqvm a method id is the function's index in the program's table, a virtual slot with
 * bit 63 set (what `actor_call` with a slot operand posts), or, with bit 59 too, a rank in a
 * named type -- an actor interface, or a class that may be a later base -- translated here,
 * in the receiver's real class (KQVM_METHOD_VIA, vm.h). */

/* The function `method_id` names for `actor` (a vtable slot with bit 63, a rank in a named
 * type with bits 63 and 59, or a function reference, KQVM_FNREF), NULL if none. */
static const kqvm_fn_t* kqvm_vm_actor_method_fn(kqvm_actor_t* actor, uint64_t method_id) {
    kqvm_vm_t* vm = actor->vm;
    if ((method_id & KQVM_METHOD_SLOT_BIT) && (method_id & KQVM_METHOD_VIA_BIT)) {
        if (actor->instance_addr == 0 || actor->heap_released) return NULL;
        return kqvm_vm_method_through(vm, actor->instance_addr, KQVM_METHOD_VIA_TYPE(method_id),
                                     KQVM_METHOD_VIA_RANK(method_id));
    }
    if (method_id & KQVM_METHOD_SLOT_BIT) {
        uint64_t slot = method_id & ~KQVM_METHOD_SLOT_BIT;
        uint64_t vt = 0;
        if (actor->instance_addr != 0 && !actor->heap_released) {
            vt = KQVM_VTABLE_INDEX1(kqvm_vm_object_vtable_word(vm, actor->instance_addr));
        }
        if (vt == 0 || vt > vm->vtable_count || slot >= vm->vtables[vt - 1].count) return NULL;
        return vm->vtables[vt - 1].fns[slot];
    }
    if ((method_id & KQVM_FNREF_BIT) == 0) method_id = KQVM_FNREF(0, (uint32_t)method_id);   /* a function index the linker bound */
    return kqvm_vm_resolve_fnref(vm, method_id);
}

/* The arguments of a message or of a spawn, from the slots `args[0..argc)`: a struct or a
 * tuple by value takes its tag slot and its payload slots, and travels by the address of its
 * bytes (the transfer copies them from wherever they sit, the stack included); anything else
 * is its slot's value. The count of values. */
static uint32_t kqvm_vm_args_to_vals(kqvm_cpu_t* cpu, const kqvm_slot_t* args, uint32_t argc, kqvm_val_t* vals) {
    uint32_t n = 0;
    for (uint32_t k = 0; k < argc && n < KQVM_MAX_ACTOR_MSG_ARGS;) {
        const kqvm_slot_t* a = &args[k];
        vals[n].tag = (kqvm_type_id_t)a->tag;
        vals[n].as.u64 = 0;
        if (a->tag >= KQVM_USER_TYPE_ID_START && kqvm_rtti_is_value_composite(cpu->rtti, (kqvm_type_id_t)a->tag)) {
            vals[n].as.u64 = (uint64_t)((const uint8_t*)(a + 1) - cpu->mem->buf);
            k += 1u + (kqvm_rtti_type_size(cpu->rtti, (kqvm_type_id_t)a->tag) + 15u) / 16u;
        } else {
            if (a->tag == KQVM_TYPE_FLOAT64) vals[n].as.f64 = a->v.f;
            else if (a->tag == KQVM_TYPE_FLOAT32) vals[n].as.f32 = (float)a->v.f;
            else vals[n].as.u64 = a->v.u;
            k++;
        }
        n++;
    }
    return n;
}

/* ---- the message frame ------------------------------------------------------- */

/* The message's arguments `args` opened into the handler's frame `base` (their transfers kept:
 * the message frees them); the copies with `transient` fields added to *rebuilt. 0 when one
 * found no room on this heap (it arrives empty otherwise); -1 when the copy of a lent one was
 * refused (`cpu->crossing_refused` says why: a future crosses no actor). */
static int kqvm_vm_open_args(kqvm_vm_t* vm, const kqvm_fn_t* fn, kqvm_slot_t* base, const kqvm_val_t* args, uint32_t n,
                            int plain, uint64_t** rebuilt, uint32_t* rebuilt_count) {
    kqvm_cpu_t* cpu = vm->cpu;
    for (uint32_t i = 0, k = 0; i < n; i++) {
        if (1u + k >= fn->param_count) break;
        uint64_t* more = NULL;
        uint32_t more_count = 0;
        kqvm_val_t v = plain ? args[i] : kqvm_value_transfer_open_arg(cpu, args[i], &more, &more_count);
        if (more_count > 0) {
            uint64_t* grown = (uint64_t*)realloc(*rebuilt, sizeof(uint64_t) * (*rebuilt_count + more_count));
            if (grown != NULL) {
                memcpy(grown + *rebuilt_count, more, sizeof(uint64_t) * more_count);
                *rebuilt = grown;
                *rebuilt_count += more_count;
            }
        }
        free(more);
        if (!plain && args[i].tag == KQVM_TYPE_TRANSFER && args[i].as.u64 != 0 && v.tag == KQVM_TYPE_NONE) {
            return cpu->crossing_refused[0] != '\0' ? -1 : 0;   /* refused, or no room on this heap */
        }
        kqvm_slot_t* s = &base[1 + k];
        if (v.tag >= KQVM_USER_TYPE_ID_START && kqvm_rtti_is_value_composite(cpu->rtti, v.tag)) {
            uint32_t slots = (kqvm_rtti_type_size(cpu->rtti, v.tag) + 15u) / 16u;
            if (1u + k + 1u + slots > fn->param_count || v.as.u64 == 0) break;
            if (!kqvm_vm_composite_to_slots(vm, s, v.tag, kqvm_obj_at(cpu->mem, v.as.u64))) break;
            k += 1u + slots;
            continue;
        }
        s->tag = v.tag; s->aux = 0;
        if (v.tag == KQVM_TYPE_FLOAT64) s->v.f = v.as.f64;
        else if (v.tag == KQVM_TYPE_FLOAT32) s->v.f = (double)v.as.f32;
        else s->v.u = v.as.u64;
        k++;
    }
    return 1;
}

/* A message whose lent argument the copy refused: the caller that waits raises ActorException with
 * why (`cpu->crossing_refused`), and the actor runs nothing of the message -- done at once, no reply
 * of its own. */
static void kqvm_vm_actor_refuse_message(kqvm_actor_t* actor) {
    kqvm_cpu_t* cpu = &actor->cpu;
    kqvm_actor_registry_t* reg = cpu->actor_registry;
    if (actor->msg_expects_reply && reg != NULL) {
        uint64_t exc = kqvm_cpu_new_exception(cpu, "koloq_actor_exception", cpu->crossing_refused,
                                             strlen(cpu->crossing_refused));
        kqvm_value_transfer_t* t = exc != 0 ? kqvm_value_transfer_capture(cpu, exc) : NULL;
        if (t != NULL) {
            kqvm_actor_registry_fail_reply_with(reg, actor->msg_correlation_id,
                                               kqvm_val_u64(KQVM_TYPE_UINT64, (uint64_t)(uintptr_t)t));
        } else {
            kqvm_actor_registry_fail_reply(reg, actor->msg_correlation_id);
        }
        actor->msg_expects_reply = 0;
    }
    cpu->crossing_refused[0] = '\0';
    actor->vm->message_done = 1;
}

/* The state a message starts with, its frames aside: a previous message's leave nothing. */
static void kqvm_vm_actor_fresh_message(kqvm_actor_t* actor) {
    kqvm_vm_t* vm = actor->vm;
    kqvm_cpu_t* cpu = &actor->cpu;
    actor->msg_reply_slot_addr = 0;
    actor->msg_return_type = KQVM_TYPE_NONE;
    cpu->last_uncaught_exc_addr = 0;
    cpu->status = KQVM_STATUS_RUNNING;
    /* a previous message that ran out of heap left these: this one starts afresh */
    cpu->heap_exhausted = 0;
    cpu->has_pending_yield = 0;
    vm->message_done = 0;
    vm->uncaught = 0;
    vm->parked_count = 0;
    vm->finally_count = 0;
    for (uint32_t k = 0; k < KQVM_REG_SLOTS; k++) {          /* EXC and the parked: none from a previous message */
        vm->regs[k].tag = KQVM_SLOT_EMPTY; vm->regs[k].v.u = 0;
    }
}

/* The `transient` fields of an actor made from an image, given again by their initialisers once
 * its first frame is there (cpu.h). */
static void kqvm_vm_actor_rebuild_transients(kqvm_cpu_t* cpu) {
    if (cpu->resume_rebuilt != NULL) {
        uint64_t* state = cpu->resume_rebuilt;
        uint32_t state_count = cpu->resume_rebuilt_count;
        cpu->resume_rebuilt = NULL;
        cpu->resume_rebuilt_count = 0;
        (void)kqvm_vm_init_transients_on(cpu, state, state_count);
        free(state);
    }
}

/* The caller of the message the actor runs now (lang.actor.call_origin): its sender, and the text a
 * call from another node came with, which the message gives to the actor -- its handling outlives
 * the message, freed once the scheduler ran it the first time. Its frame laid out again (after
 * onBeforeMessage) finds the text given already and keeps it. NULL `msg`: none (a resume). */
static void kqvm_vm_actor_set_caller(kqvm_actor_t* actor, uint64_t sender, kqvm_actor_message_t* msg) {
    actor->msg_caller_sender = sender;
    if (msg != NULL && msg->caller != NULL) {
        free(actor->msg_caller);
        actor->msg_caller = msg->caller;
        msg->caller = NULL;
        msg->caller_given = 1;
    } else if ((msg == NULL || !msg->caller_given) && actor->msg_caller != NULL) {
        free(actor->msg_caller);
        actor->msg_caller = NULL;
    }
}

/* The call id and the trace of the message the actor runs now (lang.actor.message_id, trace_id):
 * the message gives them to its CPU once, as its caller; its frame laid out again (after
 * onBeforeMessage) keeps what was given, and an id drawn meanwhile. A signal and a lifecycle message
 * have no call id (kqvm.md 11), and no message of the runtime has a trace. */
static void kqvm_vm_actor_set_context(kqvm_cpu_t* cpu, kqvm_actor_message_t* msg) {
    if (msg->context_given) return;
    msg->context_given = 1;
    free(cpu->msg_trace);
    cpu->msg_trace = msg->trace;
    msg->trace = NULL;
    if (msg->has_call_id) {
        memcpy(cpu->msg_call_id, msg->call_id, sizeof cpu->msg_call_id);
        cpu->msg_call_id_state = 2;
    } else {
        cpu->msg_call_id_state = msg->is_signal || msg->is_lifecycle ? 0 : 1;
    }
}

/* The resume of an actor made from an image in progress: its frames are laid already
 * (kqvm_vm_lay_frames); the message they run is the one the image held, owing its caller the
 * reply the image says. Its call wait runs again, without onBeforeAwait, and no hook runs around
 * it (no onBeforeMessage, onAfterMessage, onActivate). */
static void kqvm_vm_actor_setup_resume(kqvm_actor_t* actor) {
    kqvm_vm_t* vm = actor->vm;
    kqvm_cpu_t* cpu = &actor->cpu;
    kqvm_vm_actor_fresh_message(actor);
    if (vm->fn == NULL || vm->depth == 0) {
        cpu->fault_opcode = KQVM_OP_CALLM;
        cpu->status = KQVM_STATUS_FAULTED;
        return;
    }
    const kqvm_fn_t* handler = vm->depth > 1 ? vm->calls[1].fn : vm->fn;
    actor->msg_expects_reply = cpu->resume_expects_reply;
    actor->msg_is_signal = 0;
    actor->msg_signal_type = 0;
    actor->msg_signal_rank = 0;
    actor->msg_correlation_id = cpu->resume_correlation;
    actor->msg_remote_link = 0;
    actor->msg_remote_correlation = 0;
    kqvm_remote_set_chain(actor, NULL);
    cpu->current_sender = cpu->resume_sender;
    kqvm_vm_actor_set_caller(actor, cpu->resume_sender, NULL);
    free(cpu->msg_trace);            /* an image holds no call id or trace of its message yet */
    cpu->msg_trace = NULL;
    cpu->msg_call_id_state = 1;
    actor->msg_fn_name_idx = handler->name_idx;
    actor->msg_fn_names = handler->module != NULL ? handler->module->rtti : NULL;
    actor->msg_return_type = actor->msg_expects_reply ? handler->return_type : KQVM_TYPE_NONE;
    vm->message_return_type = actor->msg_return_type;
    vm->resume_no_hook = 1;
    kqvm_vm_actor_rebuild_transients(cpu);
}

void kqvm_vm_actor_setup_message(kqvm_actor_registry_t* reg, kqvm_actor_t* actor, const kqvm_actor_message_t* msg) {
    kqvm_vm_t* vm = actor->vm;
    kqvm_cpu_t* cpu = &actor->cpu;
    (void)reg;
    if (msg->is_lifecycle && msg->method_id == KQVM_ACTOR_RESUME_MARKER) {
        kqvm_vm_actor_setup_resume(actor);
        return;
    }
    const kqvm_fn_t* fn = kqvm_vm_actor_method_fn(actor, msg->method_id);
    actor->msg_expects_reply = (msg->kind != KQVM_ACTOR_MSG_CALL);
    actor->msg_is_signal = msg->is_signal;
    actor->msg_signal_type = msg->signal_type;
    actor->msg_signal_rank = msg->signal_rank;
    actor->msg_correlation_id = msg->correlation_id;
    actor->msg_remote_link = msg->remote_link;
    actor->msg_remote_correlation = msg->remote_correlation;
    kqvm_remote_set_chain(actor, msg->chain);
    /* the message gives its caller to the actor: it is the actor's own (not const), the scheduler's */
    if (!msg->is_hook) {
        kqvm_vm_actor_set_caller(actor, msg->sender_id, (kqvm_actor_message_t*)msg);
        kqvm_vm_actor_set_context(cpu, (kqvm_actor_message_t*)msg);
    }
    actor->msg_reply_slot_addr = 0;
    actor->msg_return_type = KQVM_TYPE_NONE;
    cpu->last_uncaught_exc_addr = 0;
    cpu->current_sender = msg->sender_id;
    cpu->status = KQVM_STATUS_RUNNING;
    /* a previous message that ran out of heap left these: this one starts afresh */
    cpu->heap_exhausted = 0;
    cpu->has_pending_yield = 0;
    vm->message_done = 0;
    vm->uncaught = 0;
    vm->parked_count = 0;
    vm->finally_count = 0;
    for (uint32_t k = 0; k < KQVM_REG_SLOTS; k++) {          /* EXC and the parked: none from a previous message */
        vm->regs[k].tag = KQVM_SLOT_EMPTY; vm->regs[k].v.u = 0;
    }
    if (fn == NULL) {
        cpu->fault_opcode = KQVM_OP_CALLM;
        cpu->status = KQVM_STATUS_FAULTED;
        return;
    }
    actor->msg_fn_name_idx = fn->name_idx;      /* the `method` of onBeforeMessage/onAfterMessage */
    actor->msg_fn_names = fn->module != NULL ? fn->module->rtti : NULL;   /* a library's handler: its own strings */
    if (actor->msg_expects_reply) {
        actor->msg_return_type = fn->return_type;
        vm->message_return_type = fn->return_type;
    } else {
        vm->message_return_type = KQVM_TYPE_NONE;
    }
    /* the root frame: slot 0 is the result; the message's window starts at slot 1 */
    vm->depth = 0;
    kqvm_ci_t* ci = &vm->calls[vm->depth++];
    ci->ret_pc = &vm->sentinel_word;
    ci->base = vm->stack;
    ci->fn = &vm->root_fn;
    ci->ret_slot = 0;
    vm->stack[0].tag = KQVM_SLOT_EMPTY; vm->stack[0].v.u = 0;
    kqvm_slot_t* base = vm->stack + 1;
    if ((size_t)fn->frame_size + 1u > vm->stack_slots) {
        cpu->fault_opcode = KQVM_OP_CALLM;
        cpu->status = KQVM_STATUS_FAULTED;
        return;
    }
    memset(base, 0, (size_t)fn->frame_size * sizeof(kqvm_slot_t));
    /* self, then the arguments opened into this actor's heap; a timer's firing
     * carries no argument but names the timer: the handler gets it as a string */
    /* `self`: the instance's address, tagged `address` -- not with the actor's class: a value of
     * an actor class is an actor's id to the collector and the compactor (never a heap address),
     * and the instance moved under a `self` they left alone (the stress sweep:
     * a restarted actor, whose fresh instance sits above the garbage of the crashed one) */
    base[0].tag = KQVM_TYPE_ADDRESS; base[0].v.u = actor->instance_addr;
    if (fn->params > 0 && fn->locals != NULL) {
        /* a method of a base off the actor class's first chain (`svc.checksDone()` declared by its second parent):
         * its `self` is that base's part (model B), as a call inside the actor casts it */
        base[0].v.u = kqvm_vm_self_view(vm, actor->instance_addr, kqvm_rtti_true_type_id(cpu->rtti, fn->locals[0].type_id));
    }
    {
        int trace_setup = kqvm_trace_actors;           /* KQVM_TRACE_ACTORS: the message and its instance */
        if (trace_setup) {
            const char* mname = kqvm_rtti_string(cpu->rtti, fn->name_idx);
            fprintf(stderr, "[kqvm actor %llu] message %s, instance %llu (heap %zu)\n", (unsigned long long)cpu->actor_id,
                    mname != NULL ? mname : "?", (unsigned long long)actor->instance_addr, cpu->mem->heap_used);
        }
    }
    const kqvm_val_t* args = msg->args;
    uint32_t n = msg->arg_count;
    if (msg->gone_mark != 0) {
        /* `Watcher.gone(event)`: the `Gone` built on this heap, laid into its slots */
        uint8_t event[256];
        kqvm_type_id_t event_type = 0;
        if (fn->param_count >= 2 && kqvm_actor_gone_event(cpu, msg, event, sizeof event, &event_type)) {
            (void)kqvm_vm_composite_to_slots(vm, &base[1], event_type, event);
        }
        vm->base = base;
        vm->fn = fn;
        vm->pc = fn->code;
        return;
    }
    kqvm_val_t timer_name;
    if (msg->timer_name_idx != 0 && n == 0 && reg->timers != NULL) {
        const uint8_t* name_bytes;
        uint32_t name_len;
        if (kqvm_timer_manager_get_name(reg->timers, msg->timer_name_idx, &name_bytes, &name_len)) {
            uint64_t str = kqvm_cpu_alloc_string_result(cpu, (const char*)name_bytes, name_len);
            timer_name = kqvm_val_address(KQVM_TYPE_STRING, str);
            args = &timer_name;
            n = 1;
        }
    }
    /* the message keeps its transfers and frees them once run (kqvm_actor_message_destroy):
     * opened here without consuming them; a struct or a tuple (its copy on
     * this heap, by its address) into its tag slot and payload slots, as the handler declares
     * its parameter (`param_count` counts the slots, `self` included). An argument that finds no
     * room on this heap: a full collection, the arguments opened again; still none, the message
     * faults out of heap, as an allocation would. */
    uint64_t* rebuilt = NULL;                /* the arguments' copies with `transient` fields */
    uint32_t rebuilt_count = 0;
    cpu->crossing_refused[0] = '\0';
    cpu->gc_suspended++;
    int opened = kqvm_vm_open_args(vm, fn, base, args, n, args == &timer_name, &rebuilt, &rebuilt_count);
    cpu->gc_suspended--;
    if (!opened) {
        free(rebuilt);
        rebuilt = NULL;
        rebuilt_count = 0;
        memset(&base[1], 0, (size_t)(fn->param_count > 1 ? fn->param_count - 1 : 0) * sizeof(kqvm_slot_t));
        (void)kqvm_gc_collect_all(cpu);   /* every generation: the earlier messages' copies are young */
        cpu->gc_suspended++;
        opened = kqvm_vm_open_args(vm, fn, base, args, n, args == &timer_name, &rebuilt, &rebuilt_count);
        cpu->gc_suspended--;
        if (!opened) {
            cpu->heap_exhausted = 1;
            cpu->status = KQVM_STATUS_FAULTED;
        }
    }
    if (opened < 0) {
        /* an argument lent by a caller that waits holds a future, which crosses no actor (spec 11.5
         * rule 6): the actor runs nothing of the message, and the caller raises ActorException */
        free(rebuilt);
        memset(&base[1], 0, (size_t)(fn->param_count > 1 ? fn->param_count - 1 : 0) * sizeof(kqvm_slot_t));
        kqvm_vm_actor_refuse_message(actor);
        vm->base = base;
        vm->fn = fn;
        vm->pc = fn->code;
        return;
    }
    vm->base = base;
    vm->fn = fn;
    vm->pc = fn->code;
    /* the frame is there: an actor made from an image first gets the `transient` fields of its
     * state again (cpu.h), then the arguments' theirs, before the handler runs */
    kqvm_vm_actor_rebuild_transients(cpu);
    if (rebuilt_count > 0) {
        (void)kqvm_vm_init_transients_on(cpu, rebuilt, rebuilt_count);
    }
    free(rebuilt);
}

void kqvm_vm_actor_run(kqvm_actor_t* actor) {
    kqvm_vm_t* vm = actor->vm;
    kqvm_cpu_t* cpu = &actor->cpu;
    /* a message resumed with the failure of what it waited for (or a timeout): the engine
     * raised it on the CPU before resuming (kqvm_actor_resume_message); through the
     * suspended frame's tries here, else the crash it is */
    (void)kqvm_vm_reraise_uncaught(vm);
    while (!vm->message_done && cpu->status == KQVM_STATUS_RUNNING) {
        kqvm_vm_run(vm, 0);
    }
    KQVM_PROFILE_YIELD(vm->message_done);              /* the worker waits for its next message: nobody's time */
    if (cpu->status == KQVM_STATUS_FAULTED && vm->uncaught != 0) {
        cpu->last_uncaught_exc_addr = vm->uncaught;   /* the engine supervises the crash, replies the failure */
    }
    if (cpu->status == KQVM_STATUS_FAULTED) {
        int trace = kqvm_trace_actors;                 /* KQVM_TRACE_ACTORS: a debugging aid */
        if (trace) {
            const char* name = vm->fn != NULL ? kqvm_rtti_string(cpu->rtti, vm->fn->name_idx) : NULL;
            fprintf(stderr, "[kqvm actor %llu] fault on opcode 0x%02X in %s at word %ld, exception %llu"
                            " (heap %zu/%zu, exhausted %d, suspended %d, nested %d, retries %d)\n",
                    (unsigned long long)cpu->actor_id, vm->fault_opcode, name != NULL ? name : "?",
                    vm->fn != NULL && vm->pc != NULL ? (long)(vm->pc - vm->fn->code - 1) : -1L,
                    (unsigned long long)vm->uncaught, cpu->mem->heap_used, cpu->mem->heap_size,
                    (int)cpu->heap_exhausted, cpu->gc_suspended, cpu->nested_call_depth, vm->compact_retry_count);
            if (vm->fn != NULL && vm->pc != NULL && vm->pc > vm->fn->code && vm->base != NULL) {
                uint32_t fw = vm->pc[-1];
                const kqvm_slot_t* ra = &vm->base[KQVM_A(fw)];
                const kqvm_slot_t* rb = &vm->base[KQVM_B(fw)];
                fprintf(stderr, "[kqvm actor %llu]   R[A=%u] tag %u = %llu, R[B=%u] tag %u = %llu, self tag %u = %llu (instance %llu)\n",
                        (unsigned long long)cpu->actor_id, KQVM_A(fw), ra->tag, (unsigned long long)ra->v.u,
                        KQVM_B(fw), rb->tag, (unsigned long long)rb->v.u, vm->base[0].tag, (unsigned long long)vm->base[0].v.u,
                        (unsigned long long)actor->instance_addr);
            }
        }
    }
}

int kqvm_vm_actor_push_hook(kqvm_actor_t* actor, uint64_t target, const kqvm_val_t* args, uint32_t n) {
    kqvm_vm_t* vm = actor->vm;
    kqvm_cpu_t* cpu = &actor->cpu;
    if (vm == NULL || vm->fn == NULL || vm->base == NULL) return 0;
    const kqvm_fn_t* fn = kqvm_vm_actor_method_fn(actor, target);
    if (fn == NULL) return 0;
    kqvm_slot_t* top = vm->base + vm->fn->frame_size;
    if (top + 1 + fn->frame_size > vm->stack + vm->stack_slots || vm->depth >= vm->call_cap) return 0;
    /* a callinfo entry whose return lands on the sentinel, the handler's frame below it as the caller's */
    kqvm_ci_t* ci = &vm->calls[vm->depth++];
    ci->ret_pc = &vm->sentinel_word;
    ci->base = vm->base;
    ci->fn = vm->fn;
    ci->ret_slot = (uint16_t)(top - vm->base);
    top[0].tag = KQVM_SLOT_EMPTY; top[0].aux = 0; top[0].v.u = 0;
    kqvm_slot_t* base = top + 1;
    memset(base, 0, (size_t)fn->frame_size * sizeof(kqvm_slot_t));
    base[0].tag = KQVM_TYPE_ADDRESS;
    base[0].v.u = actor->instance_addr;
    if (fn->params > 0 && fn->locals != NULL) {
        base[0].v.u = kqvm_vm_self_view(vm, actor->instance_addr, kqvm_rtti_true_type_id(cpu->rtti, fn->locals[0].type_id));
    }
    (void)kqvm_vm_open_args(vm, fn, base, args, n, 1, NULL, NULL);   /* values of this heap: nothing to open */
    vm->base = base;
    vm->fn = fn;
    vm->pc = fn->code;
    vm->message_done = 0;
    return 1;
}

int kqvm_vm_actor_handler_done(const kqvm_actor_t* actor) {
    return actor->vm != NULL && actor->vm->message_done;
}

void kqvm_vm_actor_enter_handler(kqvm_actor_t* actor, int done) {
    kqvm_vm_t* vm = actor->vm;
    if (vm == NULL || vm->fn == NULL) return;
    vm->message_done = done;
    if (done) return;                    /* refused as it was laid out: still nothing of it runs */
    vm->pc = vm->fn->code;
    vm->uncaught = 0;
    vm->parked_count = 0;
    vm->finally_count = 0;
    for (uint32_t k = 0; k < KQVM_REG_SLOTS; k++) {          /* EXC and the parked: none of the hook's */
        vm->regs[k].tag = KQVM_SLOT_EMPTY; vm->regs[k].v.u = 0;
    }
}

kqvm_val_t kqvm_vm_actor_reply(kqvm_actor_t* actor) {
    kqvm_vm_t* vm = actor->vm;
    kqvm_cpu_t* cpu = &actor->cpu;
    if (vm->message_return_type == KQVM_TYPE_NONE) return kqvm_val_none();
    const kqvm_slot_t* s = &vm->stack[0];
    if (s->tag >= KQVM_USER_TYPE_ID_START && kqvm_rtti_is_value_composite(cpu->rtti, (kqvm_type_id_t)s->tag)) {
        /* a by-value composite: its payload's address, as cpu.c hands a reply slot */
        return kqvm_val_address((kqvm_type_id_t)s->tag, (uint64_t)((const uint8_t*)(s + 1) - cpu->mem->buf));
    }
    kqvm_val_t v;
    v.tag = (kqvm_type_id_t)s->tag;
    v.as.u64 = 0;
    if (s->tag == KQVM_TYPE_FLOAT64) v.as.f64 = s->v.f;
    else if (s->tag == KQVM_TYPE_FLOAT32) v.as.f32 = (float)s->v.f;
    else v.as.u64 = s->v.u;
    return v;
}

void kqvm_vm_actor_deliver(kqvm_actor_t* actor, uint8_t dest) {
    kqvm_vm_t* vm = actor->vm;
    kqvm_val_t v = actor->cpu.r[dest];               /* KQVM_WAIT_REG: the slot is the wait's own */
    kqvm_slot_t* s = &vm->base[vm->wait_slot];
    s->tag = v.tag; s->aux = 0;
    if (v.tag == KQVM_TYPE_FLOAT64) s->v.f = v.as.f64;
    else if (v.tag == KQVM_TYPE_FLOAT32) s->v.f = (double)v.as.f32;
    else s->v.u = v.as.u64;
    kqvm_vm_reply_to_slot(vm, s);                      /* a struct or a tuple: into the slots the caller reserved */
    uint8_t op = actor->cpu.pending_wait_opcode;
    if ((op == KQVM_OP_SNEXT || op == KQVM_OP_SNEXTW) && vm->wait_slot > 0) {
        /* a stream's next: the slot before the value says whether one came, none being the end */
        kqvm_slot_t* got = s - 1;
        got->tag = KQVM_TYPE_BOOL; got->aux = 0; got->v.u = v.tag != KQVM_TYPE_NONE ? 1u : 0u;
    }
}

static const kqvm_fn_t* kqvm_vm_lifecycle_fn(kqvm_vm_t* vm, kqvm_type_id_t class_id, const char* hook);

static void kqvm_vm_actor_discard_frames(kqvm_actor_t* actor) {
    kqvm_vm_t* vm = actor->vm;
    if (vm == NULL || vm->stack == NULL) return;
    /* the slots emptied, the frames left as they are: a restart made in the crashed message's
     * own call chain returns through them (a zeroed slot holds no object) */
    memset(vm->stack, 0, vm->stack_slots * sizeof(kqvm_slot_t));
    for (uint32_t k = 0; k < KQVM_REG_SLOTS; k++) {
        vm->regs[k].tag = KQVM_SLOT_EMPTY; vm->regs[k].v.u = 0;
    }
}

static int kqvm_vm_actor_lifecycle_target(kqvm_actor_t* actor, const char* hook, uint64_t* out_target) {
    const kqvm_fn_t* fn = kqvm_vm_lifecycle_fn(actor->vm, actor->class_type_id, hook);
    if (fn == NULL) return 0;
    *out_target = kqvm_vm_fnref_of(actor->vm, fn);
    return 1;
}

/* The first word of a fresh instance (a restart's): kqvm's vtable index of the
 * actor's class, as the spawn wrote it. */
static uint64_t kqvm_vm_actor_instance_vtable(kqvm_actor_t* actor) {
    return KQVM_VTABLE_WORD(kqvm_vm_vtable_index(actor->vm, actor->class_type_id));
}

static void kqvm_vm_actor_release(kqvm_actor_t* actor) {
    kqvm_vm_t* vm = actor->vm;
    if (vm != NULL) {
        kqvm_vm_free(vm);
        pal_free(vm);
        actor->vm = NULL;
    }
}

/* ---- spawn and calls, for cpu.c's handlers ---------------------------------- */

/* The function of the lifecycle hook `hook` of `class_id`, NULL if none. */
static const kqvm_fn_t* kqvm_vm_lifecycle_fn(kqvm_vm_t* vm, kqvm_type_id_t class_id, const char* hook) {
    int slot = kqvm_actor_lifecycle_slot(vm->cpu->rtti, class_id, hook);
    if (slot < 0) return NULL;
    uint64_t vt = kqvm_vm_vtable_index(vm, class_id);
    if (vt == 0 || (uint32_t)slot >= vm->vtables[vt - 1].count) return NULL;
    return vm->vtables[vt - 1].fns[slot];
}

/* Spawns an actor of `class_id` from `spawner`'s VM, its init arguments in
 * `args`: the actor gets its own VM over the shared program, its instance on its
 * heap with kqvm's vtable, and its lifecycle messages (__init_fields__, init,
 * onStart) posted -- on `pool` when the spawn named one (the engine's
 * kqvm_actor_dispatch_scheduler reads actor->pool), else on the registry's
 * default scheduler; registered under `name` when the spawn gave one (a name taken refuses
 * the spawn, nothing created). 0 on failure (the spawner then faults, or raises
 * spawner->spawn_error). */
/* A spawn; `bare`: the actor is made and its instance allocated, but no message is posted --
 * neither its field initialisers nor `init` nor `onStart` run: its state comes from elsewhere
 * (an image), filled before anything runs it. */
static uint64_t kqvm_vm_actor_spawn_with(kqvm_vm_t* spawner, kqvm_type_id_t class_id, const kqvm_slot_t* args,
                                        uint32_t argc, kqvm_scheduler_t* pool, const char* name, size_t name_len,
                                        int bare) {
    kqvm_cpu_t* cpu = spawner->cpu;
    /* the mask the new actor gets: the one given for this spawn, else the creator's own */
    const struct kqvm_native_mask* mask = cpu->next_spawn_mask != NULL ? cpu->next_spawn_mask : cpu->native_mask;
    cpu->next_spawn_mask = NULL;
    kqvm_actor_registry_t* reg = cpu->actor_registry;
    if (reg == NULL) return 0;
    const kqvm_type_desc_t* desc = kqvm_rtti_get(cpu->rtti, class_id);
    if (desc == NULL || desc->kind != KQVM_TDK_CLASS) return 0;
    if (cpu->globals != NULL && cpu->globals->mutex == NULL) {
        ((kqvm_globals_t*)cpu->globals)->mutex = pal_mutex_create();
    }
    /* The class's `.actor` descriptor (vm/dev 16.9), resolved once per class and
     * shared by its instances: a descriptor that cannot be used refuses the spawn
     * with its message (ActorException in the spawner), never a silent
     * unsupervised actor. `[actor].pool` applies when the spawn
     * names no pool; `[actor].name` registers the instance once it exists. */
    kqvm_supervision_config_t* supervision = NULL;
    char* actor_name = NULL;
    size_t actor_name_len = 0;
    const char* class_name = kqvm_rtti_string(cpu->rtti, desc->name_idx);
    if (class_name != NULL) {
        char* lookup_error = NULL;
        supervision = kqvm_actor_registry_resolve_supervision_config(reg, class_id, class_name, strlen(class_name),
                                                                    &actor_name, &actor_name_len, &lookup_error);
        if (lookup_error != NULL) {
            pal_free(spawner->spawn_error);
            spawner->spawn_error = lookup_error;
            pal_free(actor_name);
            return 0;
        }
    }
    if (name != NULL) {
        /* the spawn's own name: it comes before the descriptor's, and must be free */
        uint64_t holder;
        if (kqvm_actor_registry_lookup_name(reg, name, name_len, &holder)) {
            char msg[160];
            snprintf(msg, sizeof msg, "spawn: the name '%.*s' is taken", (int)(name_len < 96 ? name_len : 96), name);
            pal_free(spawner->spawn_error);
            spawner->spawn_error = (char*)pal_alloc(strlen(msg) + 1);
            if (spawner->spawn_error != NULL) memcpy(spawner->spawn_error, msg, strlen(msg) + 1);
            pal_free(actor_name);
            return 0;
        }
        pal_free(actor_name);
        actor_name = (char*)pal_alloc(name_len + 1);
        if (actor_name == NULL) return 0;
        memcpy(actor_name, name, name_len);
        actor_name[name_len] = '\0';
        actor_name_len = name_len;
    }
    if (pool == NULL && supervision != NULL && supervision->pool[0] != '\0') {
        pool = kqvm_actor_registry_get_or_create_pool(reg, supervision->pool, strlen(supervision->pool), 0);
        if (pool == NULL) {
            pal_free(actor_name);
            return 0;
        }
    }
    size_t stack_size = cpu->mem->stack_top - cpu->mem->stack_base;
    if (kqvm_actor_vm_hooks.setup_message == NULL) {     /* first spawn: the engine's glue is ours */
        kqvm_actor_vm_hooks.setup_message = kqvm_vm_actor_setup_message;
        kqvm_actor_vm_hooks.run = kqvm_vm_actor_run;
        kqvm_actor_vm_hooks.reply = kqvm_vm_actor_reply;
        kqvm_actor_vm_hooks.deliver = kqvm_vm_actor_deliver;
        kqvm_actor_vm_hooks.release = kqvm_vm_actor_release;
        kqvm_actor_vm_hooks.lifecycle_target = kqvm_vm_actor_lifecycle_target;
        kqvm_actor_vm_hooks.instance_vtable = kqvm_vm_actor_instance_vtable;
        kqvm_actor_vm_hooks.discard_frames = kqvm_vm_actor_discard_frames;
    }
    /* the class's [actor] heap_size and stack_size, else the creator's */
    size_t heap_size = cpu->mem->heap_size;
    if (supervision != NULL && supervision->heap_size != 0) heap_size = supervision->heap_size;
    if (supervision != NULL && supervision->stack_size != 0) stack_size = supervision->stack_size;
    int no_room = 0;
    kqvm_actor_t* actor = kqvm_actor_spawn_sized(reg, cpu->rtti, class_id, cpu->globals, heap_size, stack_size, &no_room);
    if (actor == NULL) {
        pal_free(actor_name);
        if (no_room) {
            /* the address space is exhausted: ActorException in the spawner, never a fault */
            size_t least = heap_size < KQVM_ACTOR_MIN_HEAP ? heap_size : KQVM_ACTOR_MIN_HEAP;
            char msg[320];
            snprintf(msg, sizeof msg,
                     "spawn: no address space left for an actor of %s: its heap of %zu bytes and its stack of %zu "
                     "could not be reserved, nor a heap of %zu (too many actors alive, or a ulimit -v)",
                     class_name != NULL ? class_name : "?", heap_size, stack_size, least);
            pal_free(spawner->spawn_error);
            spawner->spawn_error = (char*)pal_alloc(strlen(msg) + 1);
            if (spawner->spawn_error != NULL) memcpy(spawner->spawn_error, msg, strlen(msg) + 1);
        }
        return 0;
    }
    kqvm_vm_t* vm = (kqvm_vm_t*)pal_alloc_zeroed(sizeof(kqvm_vm_t));
    if (vm == NULL || !kqvm_vm_init_actor(vm, &actor->cpu, spawner->prog)) {
        pal_free(vm);
        pal_free(actor_name);
        return 0;
    }
    actor->vm = vm;
    actor->pool = pool;
    actor->supervision = supervision;
    if (class_name != NULL) {
        pal_mutex_lock(reg->mutex);
        actor->cpu.max_message_ns = kqvm_actor_registry_max_message_locked(reg, class_name, strlen(class_name));
        pal_mutex_unlock(reg->mutex);
    }
    if (actor_name != NULL) {
        kqvm_actor_registry_register_name(reg, actor_name, actor_name_len, actor->id);
        pal_free(actor_name);
    }
    actor->cpu.debug = cpu->debug;
    actor->cpu.dynlibs = cpu->dynlibs;
    actor->cpu.native_mask = mask;
    /* the instance, with kqvm's vtable in its first word */
    uint64_t addr = kqvm_cpu_new_class_instance(&actor->cpu, class_id);
    if (addr != 0) {
        uint64_t vt = KQVM_VTABLE_WORD(kqvm_vm_vtable_index(vm, class_id));
        memcpy(actor->mem.buf + addr, &vt, 8);
    }
    actor->instance_addr = addr;
    /* the hooks other threads post (the timer and signal threads): found here, while the actor's VM
     * is this thread's alone */
    const kqvm_fn_t* timer_fn = kqvm_vm_lifecycle_fn(vm, class_id, "onTimer");
    const kqvm_fn_t* signal_fn = kqvm_vm_lifecycle_fn(vm, class_id, "on_os_signal");
    actor->timer_target = timer_fn != NULL ? kqvm_vm_fnref_of(vm, timer_fn) : KQVM_ACTOR_NO_HOOK;
    actor->os_signal_target = signal_fn != NULL ? kqvm_vm_fnref_of(vm, signal_fn) : KQVM_ACTOR_NO_HOOK;
    if (bare) {
        return addr != 0 ? actor->id : 0;
    }
    kqvm_scheduler_t* dispatch = kqvm_actor_dispatch_scheduler(cpu->actor_registry, actor);
    /* The three lifecycle functions are found BEFORE the first message is posted: a worker
     * runs the actor's VM from that post on, and finding one fills that VM's vtable cache
     * (kqvm_vm_vtable_index), which the worker reads: found later, the two would race. */
    const kqvm_fn_t* fields_fn = kqvm_vm_lifecycle_fn(vm, class_id, "__init_fields__");
    const kqvm_fn_t* init_fn = kqvm_vm_lifecycle_fn(vm, class_id, "init");
    const kqvm_fn_t* start_fn = kqvm_vm_lifecycle_fn(vm, class_id, "onStart");
    const kqvm_fn_t* tfn;
    uint64_t target;
    if ((tfn = fields_fn) != NULL) {
        target = kqvm_vm_fnref_of(vm, tfn);
        kqvm_actor_mailbox_post_and_schedule(dispatch, actor, target, NULL, 0, KQVM_ACTOR_NO_SENDER, KQVM_ACTOR_MSG_CALL, 0, 0, 1);
    }
    if ((tfn = init_fn) != NULL) {
        target = kqvm_vm_fnref_of(vm, tfn);
        kqvm_val_t vals[KQVM_MAX_ACTOR_MSG_ARGS];
        uint32_t n = kqvm_vm_args_to_vals(cpu, args, argc, vals);
        if (!kqvm_actor_relocate_args(cpu, actor, vals, n)) {
            /* an argument holds a future: ActorException at the spawn (SPAWN_FAILED) */
            size_t len = strlen(cpu->crossing_refused);
            char* why = (char*)pal_alloc(len + 1);
            if (why != NULL) {
                memcpy(why, cpu->crossing_refused, len + 1);
                pal_free(spawner->spawn_error);
                spawner->spawn_error = why;
            }
            return 0;
        }
        /* Kept for the actor's whole life: a crash-restart replays this exact
         * call (kqvm_actor_restart_complete); the message gets its own copies. */
        if (n > 0) {
            actor->init_args = (kqvm_val_t*)pal_alloc(sizeof(kqvm_val_t) * n);
            if (actor->init_args == NULL) return 0;
            memcpy(actor->init_args, vals, sizeof(kqvm_val_t) * n);
            actor->init_arg_count = n;
            for (uint32_t i = 0; i < n; i++) vals[i] = kqvm_value_transfer_dup(vals[i]);
        }
        kqvm_actor_mailbox_post_and_schedule(dispatch, actor, target, n > 0 ? vals : NULL, n, KQVM_ACTOR_NO_SENDER, KQVM_ACTOR_MSG_CALL, 0, 0, 1);
    }
    if ((tfn = start_fn) != NULL) {
        target = kqvm_vm_fnref_of(vm, tfn);
        kqvm_actor_mailbox_post_and_schedule(dispatch, actor, target, NULL, 0, KQVM_ACTOR_NO_SENDER, KQVM_ACTOR_MSG_CALL, 0, 0, 1);
    }
    return actor->id;
}

uint64_t kqvm_vm_actor_spawn(kqvm_vm_t* spawner, kqvm_type_id_t class_id, const kqvm_slot_t* args, uint32_t argc,
                             kqvm_scheduler_t* pool, const char* name, size_t name_len) {
    return kqvm_vm_actor_spawn_with(spawner, class_id, args, argc, pool, name, name_len, 0);
}

uint64_t kqvm_vm_actor_spawn_bare(kqvm_cpu_t* spawner, kqvm_type_id_t class_id) {
    kqvm_vm_t* vm = (kqvm_vm_t*)spawner->vm;
    return vm != NULL ? kqvm_vm_actor_spawn_with(vm, class_id, NULL, 0, NULL, NULL, 0, 1) : 0;
}

char* kqvm_vm_take_spawn_error(kqvm_vm_t* spawner) {
    char* why = spawner->spawn_error;
    spawner->spawn_error = NULL;
    return why;
}

int kqvm_vm_actor_method_name(kqvm_actor_t* actor, uint64_t method_id, char* out, size_t cap) {
    const kqvm_fn_t* fn = actor->vm != NULL ? kqvm_vm_actor_method_fn(actor, method_id) : NULL;
    if (fn == NULL || cap == 0) {
        return 0;
    }
    const kqvm_prog_t* module = fn->module != NULL ? fn->module : actor->vm->prog;
    const kqvm_rtti_table_t* names = module != NULL && module->rtti != NULL ? module->rtti : actor->cpu.rtti;
    const char* name = kqvm_rtti_string(names, fn->name_idx);
    if (name == NULL) {
        return 0;
    }
    snprintf(out, cap, "%s", name);
    return 1;
}

int kqvm_vm_function_name(kqvm_cpu_t* cpu, uint64_t code, char* out, size_t cap) {
    const kqvm_vm_t* vm = (const kqvm_vm_t*)cpu->vm;
    if (vm == NULL || cap == 0 || code == 0) {
        return 0;
    }
    if ((code & KQVM_FNREF_BIT) == 0) {
        code = KQVM_FNREF(0, (uint32_t)code);     /* a function index the linker bound */
    }
    const kqvm_fn_t* fn = kqvm_vm_resolve_fnref(vm, code);
    if (fn == NULL) {
        return 0;
    }
    const kqvm_prog_t* module = fn->module != NULL ? fn->module : vm->prog;
    const kqvm_rtti_table_t* names = module != NULL && module->rtti != NULL ? module->rtti : cpu->rtti;
    const char* name = kqvm_rtti_string(names, fn->name_idx);
    if (name == NULL) {
        return 0;
    }
    snprintf(out, cap, "%s", name);
    return 1;
}

/* Posts `method` (a function index or a slot with bit 63) to actor `target_id`
 * with `argc` arguments from slots; for a reply-expecting kind mints the
 * correlation the caller waits on. 0 when the target is unknown. */
/* "`Cart`: the mailbox is full (1000)" -- into `buf`; its length. */
static struct kqvm_call_context* kqvm_actor_context_for_send(kqvm_cpu_t* cpu, kqvm_actor_msg_kind_t kind,
                                                           uint64_t correlation, struct kqvm_cancel_token** out_token);

static size_t kqvm_actor_mailbox_full_message(kqvm_cpu_t* cpu, const kqvm_actor_t* target, const char* tail,
                                             char* buf, size_t cap) {
    const kqvm_type_desc_t* desc = kqvm_rtti_get(cpu->rtti, target->class_type_id);
    const char* name = desc != NULL ? kqvm_rtti_string(cpu->rtti, desc->name_idx) : NULL;
    uint32_t limit = target->supervision != NULL ? target->supervision->mailbox_limit : 0;
    int n = snprintf(buf, cap, "`%s`: the mailbox is full (%u)%s", name != NULL ? name : "?", (unsigned)limit,
                     tail != NULL ? tail : "");
    return n < 0 ? 0 : ((size_t)n < cap ? (size_t)n : cap - 1);
}

/* The string field `field` of the exception at the native root `slot`, set to `text`. */
static void kqvm_actor_set_exception_text(kqvm_cpu_t* cpu, int slot, kqvm_type_id_t type, const char* field,
                                         const char* text) {
    int64_t off = -1;
    if (text == NULL || text[0] == '\0' || !kqvm_rtti_field_offset_by_name(cpu->rtti, type, field, &off)) {
        return;
    }
    uint64_t str = kqvm_cpu_alloc_string_result(cpu, text, strlen(text));
    uint64_t addr = kqvm_cpu_root_get(cpu, slot);   /* read back: the string's allocation may have moved it */
    if (str != 0 && addr != 0) {
        kqvm_mem_global_lock(cpu->mem, addr);
        memcpy(kqvm_mem_ptr(cpu->mem, addr + (uint64_t)off), &str, sizeof(str));
        kqvm_mem_global_unlock(cpu->mem, addr);
    }
}

/* A RemoteActorException of `type_name` (root), with its message, `target` and `detail`; an
 * ActorException with the message for a program whose base library has no such class. */
uint64_t kqvm_actor_new_remote_exception(kqvm_cpu_t* cpu, const char* type_name, const char* message,
                                        const char* target, const char* detail) {
    kqvm_type_id_t type = kqvm_rtti_find_type_by_name(cpu->rtti, type_name);
    if (type == 0) {
        return kqvm_cpu_new_exception(cpu, "koloq_actor_exception", message, strlen(message));
    }
    uint64_t exc = kqvm_cpu_new_exception(cpu, type_name, message, strlen(message));
    int slot = exc != 0 ? kqvm_cpu_root_push(cpu, exc) : -1;
    if (slot >= 0) {
        kqvm_actor_set_exception_text(cpu, slot, type, "target", target);
        kqvm_actor_set_exception_text(cpu, slot, type, "detail", detail);
        exc = kqvm_cpu_root_get(cpu, slot);
        kqvm_cpu_root_pop(cpu, 1);
    }
    return exc;
}

/* The type of the field `name` of the class `type`, its parents' first; 0 when it has none. */
static kqvm_type_id_t kqvm_actor_field_type_named(const kqvm_rtti_table_t* rtti, kqvm_type_id_t type, const char* name) {
    const kqvm_type_desc_t* d = kqvm_rtti_get(rtti, type);
    if (d == NULL) {
        return 0;
    }
    for (uint32_t i = 0; i < d->parent_count; i++) {
        kqvm_type_id_t t = kqvm_actor_field_type_named(rtti, d->parent_type_ids[i], name);
        if (t != 0) {
            return t;
        }
    }
    for (uint32_t i = 0; i < d->field_count; i++) {
        const char* f = kqvm_rtti_string(rtti, d->fields[i].name_idx);
        if (f != NULL && strcmp(f, name) == 0) {
            return d->fields[i].type_id;
        }
    }
    return 0;
}

uint64_t kqvm_actor_new_unreachable_exception(kqvm_cpu_t* cpu, kqvm_actor_registry_t* reg, uint64_t proxy,
                                             const char* message, const char* target, const char* detail,
                                             int handled) {
    static const char root_class[] = "root_ActorUnreachableException";
    char chosen[256];
    const char* type_name = root_class;
    if (kqvm_actor_proxy_unreachable_class(reg, proxy, chosen, sizeof chosen)) {
        /* checked when it was given; checked again here, for this program's own types */
        kqvm_type_id_t t = kqvm_rtti_find_type_by_name(cpu->rtti, chosen);
        kqvm_type_id_t base = kqvm_rtti_find_type_by_name(cpu->rtti, root_class);
        if (t != 0 && base != 0 && kqvm_rtti_is_from(cpu->rtti, t, base)) {
            type_name = chosen;
        }
    }
    uint64_t exc = kqvm_actor_new_remote_exception(cpu, type_name, message, target, detail);
    kqvm_type_id_t type = 0;
    int64_t off = -1;
    if (exc != 0 && kqvm_heap_object_type_at(cpu->mem, exc, &type)) {
        kqvm_type_id_t ft = kqvm_actor_field_type_named(cpu->rtti, type, "handled");
        if (ft != 0 && kqvm_rtti_is_enum(cpu->rtti, ft) && kqvm_rtti_field_offset_by_name(cpu->rtti, type, "handled", &off)) {
            int32_t v = (int32_t)handled;   /* an enum value is a plain int32 */
            kqvm_mem_global_lock(cpu->mem, exc);
            memcpy(kqvm_mem_ptr(cpu->mem, exc + (uint64_t)off), &v, sizeof v);
            kqvm_mem_global_unlock(cpu->mem, exc);
        }
    }
    return exc;
}

static int kqvm_actor_throw_remote(kqvm_cpu_t* cpu, uint8_t opcode, const char* type_name, const char* message,
                                  const char* target, const char* detail) {
    uint64_t exc = kqvm_actor_new_remote_exception(cpu, type_name, message, target, detail);
    if (exc == 0 || !kqvm_raise_or_propagate(cpu, exc)) {
        cpu->fault_opcode = opcode;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    return 1;
}

int kqvm_actor_throw_uncrossable(kqvm_cpu_t* cpu, uint8_t opcode) {
    uint8_t refusal = cpu->post_refusal;
    cpu->post_refusal = KQVM_REFUSAL_CROSSING;
    if (refusal == KQVM_REFUSAL_UNREACHABLE) {
        uint64_t exc = kqvm_actor_new_unreachable_exception(cpu, cpu->actor_registry, cpu->refused_proxy,
                                                            "the actor's node cannot be reached: no link to it",
                                                            cpu->crossing_refused, "", KQVM_UNREACHABLE_NOT_SENT);
        if (exc == 0 || !kqvm_raise_or_propagate(cpu, exc)) {
            cpu->fault_opcode = opcode;
            cpu->status = KQVM_STATUS_FAULTED;
            return 0;
        }
        return 1;
    }
    if (refusal == KQVM_REFUSAL_STALE) {
        return kqvm_actor_throw_remote(cpu, opcode, "root_StaleReferenceException",
                                      "the reference names no actor any more", cpu->crossing_refused, "");
    }
    if (refusal == KQVM_REFUSAL_SATURATED) {
        return kqvm_actor_throw_remote(cpu, opcode, "root_LinkSaturatedException",
                                      "the link to the actor's node is saturated: nothing was sent",
                                      cpu->crossing_refused, "");
    }
    if (refusal == KQVM_REFUSAL_HELD_FULL) {
        return kqvm_actor_throw_remote(cpu, opcode, "root_LinkSaturatedException",
                                      "the calls held for the actor's node are at their bound: nothing was sent",
                                      cpu->crossing_refused, "");
    }
    if (refusal == KQVM_REFUSAL_TOO_LARGE) {
        return kqvm_actor_throw_remote(cpu, opcode, "root_MessageTooLargeException",
                                      "the message is larger than a link carries: nothing was sent",
                                      cpu->crossing_refused, "");
    }
    if (refusal == KQVM_REFUSAL_DEADLOCK) {
        /* `crossing_refused` names the cycle: "deadlock: A -> B -> A" */
        return kqvm_cpu_throw_exception_with_message(cpu, opcode, kqvm_actor_exception_kind(cpu, "koloq_actor_deadlock_exception"),
                                                    cpu->crossing_refused, strlen(cpu->crossing_refused));
    }
    if (refusal == KQVM_REFUSAL_ISOLATED) {
        char why[700];
        snprintf(why, sizeof why, "the message to %s is intercepted: the copy is isolated", cpu->crossing_refused);
        return kqvm_cpu_throw_exception_with_message(cpu, opcode, "koloq_capability_exception", why, strlen(why));
    }
    if (refusal == KQVM_REFUSAL_NO_IDENTITY) {
        return kqvm_actor_throw_remote(cpu, opcode, "root_NoIdentityException",
                                      "an actor reference without an identity does not leave its node: nothing was sent",
                                      "", cpu->crossing_refused);
    }
    return kqvm_cpu_throw_exception_with_message(cpu, opcode, "koloq_actor_exception", cpu->crossing_refused,
                                                strlen(cpu->crossing_refused));
}

/* A send to `target_id`, which no local actor has. A proxy's (KQVM_ACTOR_REMOTE_BIT): by its link
 * when it has one (remote.h), or by the one open now to the same node when that link was lost; with
 * no link to its node nothing leaves -- a call without a reply is
 * dropped and counted (as one that finds a full mailbox), one that waits for its reply is
 * refused, ActorUnreachableException; unless its reference is marked as held, whose call is kept
 * instead --; a proxy forgotten is stale. Any other id: no such actor. */
static int kqvm_vm_proxy_post(kqvm_cpu_t* cpu, uint64_t target_id, uint64_t method, const kqvm_slot_t* args,
                             uint32_t argc, kqvm_actor_msg_kind_t kind, uint64_t* out_correlation) {
    if ((target_id & KQVM_ACTOR_REMOTE_BIT) == 0) {
        return KQVM_POST_FAILED;
    }
    uint64_t link = 0, epoch = 0;
    char url[512], contract[512];
    if (!kqvm_actor_proxy_route(cpu->actor_registry, target_id, &link, url, contract, sizeof url, &epoch)) {
        cpu->crossing_refused[0] = '\0';
        cpu->post_refusal = KQVM_REFUSAL_STALE;
        return KQVM_POST_UNCROSSABLE;
    }
    if (kqvm_isolated) {
        /* a copy that speaks to no one (native_mask.h): nothing leaves; the audit hears of it, a
         * call without a reply is dropped and counted, one that waits for its reply raises */
        kqvm_audit(cpu->actor_id, "message", url);
        snprintf(cpu->crossing_refused, sizeof cpu->crossing_refused, "%s", url);
        if (kind == KQVM_ACTOR_MSG_CALL) {
            (void)kqvm_actor_proxy_count_dropped(cpu->actor_registry, target_id);
            return KQVM_POST_REFUSED;
        }
        cpu->post_refusal = KQVM_REFUSAL_ISOLATED;
        return KQVM_POST_UNCROSSABLE;
    }
    if (link != 0 && !kqvm_remote_link_open(link)) {
        /* its link was lost: the proxy stays valid and goes by the link open now to the same
         * node, when there is one, for this call and the next (Actor Mesh 3.4 r. 19) */
        uint64_t to = kqvm_remote_link_after(link);
        if (to != 0) {
            (void)kqvm_actor_proxy_set_link(cpu->actor_registry, target_id, to);
            link = to;
        }
    }
    /* with no link to its node, a reference marked as held still writes its call: it is kept for
     * its holder (remote.h) */
    if ((link != 0 && kqvm_remote_link_open(link)) || kqvm_actor_proxy_holder(cpu->actor_registry, target_id) != 0) {
        kqvm_val_t vals[KQVM_MAX_ACTOR_MSG_ARGS];
        uint32_t n = kqvm_vm_args_to_vals(cpu, args, argc, vals);
        return kqvm_remote_post(cpu, target_id, link, url, epoch, contract, method, vals, n, kind, out_correlation);
    }
    snprintf(cpu->crossing_refused, sizeof cpu->crossing_refused, "%s", url);
    if (kind == KQVM_ACTOR_MSG_CALL) {
        (void)kqvm_actor_proxy_count_dropped(cpu->actor_registry, target_id);
        return KQVM_POST_REFUSED;
    }
    cpu->post_refusal = KQVM_REFUSAL_UNREACHABLE;
    cpu->refused_proxy = target_id;
    return KQVM_POST_UNCROSSABLE;
}

int kqvm_actor_throw_mailbox_full(kqvm_cpu_t* cpu, uint64_t target_id, uint8_t opcode) {
    if (cpu->arrival_refused) {
        cpu->arrival_refused = 0;
        static const char refused[] = "refused on arrival";
        return kqvm_cpu_throw_exception_with_message(
            cpu, opcode, kqvm_actor_exception_kind(cpu, "koloq_actor_arrival_refused_exception"), refused,
            sizeof refused - 1);
    }
    char msg[192];
    size_t len = 0;
    kqvm_actor_t* target = cpu->actor_registry != NULL ? kqvm_actor_lookup(cpu->actor_registry, target_id) : NULL;
    if (target != NULL) {
        len = kqvm_actor_mailbox_full_message(cpu, target, NULL, msg, sizeof(msg));
    } else {
        len = (size_t)snprintf(msg, sizeof(msg), "the mailbox is full");
    }
    return kqvm_cpu_throw_exception_with_message(cpu, opcode, "koloq_mailbox_full_exception", msg, len);
}

/* "drop-oldest": the caller waiting on the message that gave its place receives
 * MailboxFullException; the message goes. */
static void kqvm_actor_fail_dropped(kqvm_cpu_t* cpu, kqvm_actor_t* target, kqvm_actor_message_t* dropped) {
    if (dropped->kind != KQVM_ACTOR_MSG_CALL && dropped->correlation_id != 0) {
        char msg[192];
        size_t len = kqvm_actor_mailbox_full_message(cpu, target, ": the message was dropped for a newer one", msg,
                                                    sizeof(msg));
        uint64_t exc = kqvm_cpu_new_exception(cpu, "koloq_mailbox_full_exception", msg, len);
        kqvm_value_transfer_t* t = exc != 0 ? kqvm_value_transfer_capture(cpu, exc) : NULL;
        if (t != NULL) {
            kqvm_actor_registry_fail_reply_with(cpu->actor_registry, dropped->correlation_id,
                                               kqvm_val_u64(KQVM_TYPE_UINT64, (uint64_t)(uintptr_t)t));
        } else {
            kqvm_actor_registry_fail_reply(cpu->actor_registry, dropped->correlation_id);
        }
    }
    kqvm_actor_message_destroy(dropped);
}

/* The message waiting in `target_id`'s overflow queue that `token` names -- its admission token, or
 * with `by_reply` the correlation of the reply its sender awaits -- taken out of it. As
 * kqvm_actor_withdraw_queued. */
static int kqvm_actor_withdraw_overflow(kqvm_actor_registry_t* reg, uint64_t target_id, uint64_t token, int by_reply) {
    kqvm_actor_t* target = kqvm_actor_lookup(reg, target_id);
    if (target == NULL) {
        /* nothing waits any more: the message went with its actor -- no room was lacking for a reply */
        return by_reply ? 0 : 1;
    }
    kqvm_actor_message_t* found = NULL;
    pal_mutex_lock(target->mailbox_mutex);
    kqvm_actor_message_t* prev = NULL;
    for (kqvm_actor_message_t* m = target->overflow_head; m != NULL; prev = m, m = m->next) {
        if (by_reply ? m->kind == KQVM_ACTOR_MSG_WAIT && m->correlation_id == token : m->admit_token == token) {
            if (prev != NULL) prev->next = m->next; else target->overflow_head = m->next;
            if (target->overflow_tail == m) target->overflow_tail = prev;
            target->overflow_count--;
            m->next = NULL;
            found = m;
            break;
        }
    }
    pal_mutex_unlock(target->mailbox_mutex);
    if (found != NULL) {
        kqvm_scheduler_t* dispatch = kqvm_actor_dispatch_scheduler(reg, target);
        if (dispatch != NULL) {
            pal_mutex_lock(dispatch->mutex);
            if (dispatch->pending > 0) dispatch->pending--;   /* counted when it was queued */
            pal_cond_broadcast(dispatch->cond);
            pal_mutex_unlock(dispatch->mutex);
        }
        kqvm_actor_message_destroy(found);
    }
    return found != NULL;
}

int kqvm_actor_withdraw_queued(kqvm_actor_registry_t* reg, uint64_t target_id, uint64_t token) {
    return kqvm_actor_withdraw_overflow(reg, target_id, token, 0);
}

int kqvm_actor_withdraw_queued_call(kqvm_actor_registry_t* reg, uint64_t target_id, uint64_t correlation) {
    return target_id != 0 && kqvm_actor_withdraw_overflow(reg, target_id, correlation, 1);
}

/* The `k`-th module of the VM's program whose receivers tables are read: its module list, or --
 * without one -- the program, then each dynamic library loaded since (a version 2 library's
 * program, as kqvm_vm_find_fn searches them). NULL past the last. */
static uint32_t kqvm_vm_signal_module_count(const kqvm_vm_t* vm) {
    const kqvm_prog_t* prog = vm->prog;
    if (prog->modules != NULL) {
        return prog->module_count;
    }
    const kqvm_dynlib_view_t* v = kqvm_dynlib_loaded(prog->dynlibs);
    return 1u + (v != NULL ? (uint32_t)v->count : 0u);
}

/* Module `k` of those, NULL for a place that holds none. */
static const kqvm_prog_t* kqvm_vm_signal_module(const kqvm_vm_t* vm, uint32_t k) {
    const kqvm_prog_t* prog = vm->prog;
    if (prog->modules != NULL) {
        return k < prog->module_count ? prog->modules[k] : NULL;
    }
    if (k == 0) {
        return prog;
    }
    const kqvm_dynlib_view_t* v = kqvm_dynlib_loaded(prog->dynlibs);
    if (v == NULL || k - 1u >= v->count) {
        return NULL;
    }
    const kqvm_dynlib_t* lib = v->libs[k - 1u];
    return lib != NULL && lib->prog != NULL ? &lib->prog->prog : NULL;
}

/* The function of the class `class_id`, or of one of its parents, that receives the signal
 * (`signal_type`, `signal_rank`): the receivers tables of the program's modules (`RCVR`). NULL
 * when the class receives it nowhere. */
static const kqvm_fn_t* kqvm_vm_signal_receiver(const kqvm_vm_t* vm, kqvm_type_id_t class_id, kqvm_type_id_t signal_type,
                                              uint32_t signal_rank, int depth) {
    uint32_t mcount = kqvm_vm_signal_module_count(vm);
    for (uint32_t m = 0; m < mcount; m++) {
        const kqvm_prog_t* mod = kqvm_vm_signal_module(vm, m);
        if (mod == NULL) continue;
        for (uint32_t i = 0; i < mod->receiver_count; i++) {
            const kqvm_receiver_t* r = &mod->receivers[i];
            if (r->class_type == class_id && r->signal_type == signal_type && r->signal_rank == signal_rank &&
                r->function_index < mod->fn_count) {
                return &mod->fns[r->function_index];
            }
        }
    }
    const kqvm_type_desc_t* d = kqvm_rtti_get(vm->cpu->rtti, class_id);
    for (uint32_t p = 0; d != NULL && depth < 32 && p < d->parent_count; p++) {
        const kqvm_fn_t* fn = kqvm_vm_signal_receiver(vm, d->parent_type_ids[p], signal_type, signal_rank, depth + 1);
        if (fn != NULL) return fn;
    }
    return NULL;
}

uint32_t kqvm_vm_handled_signals(kqvm_cpu_t* cpu, kqvm_type_id_t class_type, const char* method,
                                kqvm_type_id_t* types, uint32_t* ranks, uint32_t cap) {
    const kqvm_vm_t* vm = (const kqvm_vm_t*)cpu->vm;
    if (vm == NULL || vm->prog == NULL || method == NULL) return 0;
    uint32_t n = 0;
    uint32_t mcount = kqvm_vm_signal_module_count(vm);
    for (uint32_t m = 0; m < mcount; m++) {
        const kqvm_prog_t* mod = kqvm_vm_signal_module(vm, m);
        if (mod == NULL) continue;
        const kqvm_rtti_table_t* names = mod->rtti != NULL ? mod->rtti : cpu->rtti;
        for (uint32_t i = 0; i < mod->receiver_count && n < cap; i++) {
            const kqvm_receiver_t* r = &mod->receivers[i];
            if (r->class_type != class_type || r->function_index >= mod->fn_count) continue;
            /* the function `Class@method_<key>` and the method entry `method_<key>`: one name,
             * its key telling an overload from another */
            const char* raw = kqvm_rtti_string(names, mod->fns[r->function_index].name_idx);
            if (raw == NULL) continue;
            const char* at = strrchr(raw, '@');
            if (strcmp(at != NULL ? at + 1 : raw, method) != 0) continue;
            types[n] = r->signal_type;
            ranks[n] = r->signal_rank;
            n++;
        }
    }
    return n;
}

void kqvm_vm_actor_emit(kqvm_vm_t* vm, kqvm_type_id_t signal_type, uint32_t signal_rank, const kqvm_slot_t* args,
                       uint32_t argc) {
    kqvm_cpu_t* cpu = vm->cpu;
    kqvm_actor_registry_t* reg = cpu->actor_registry;
    if (reg == NULL) return;
    uint64_t subscribers[256];
    uint64_t epochs[256];
    size_t count = kqvm_actor_signal_subscribers(reg, cpu->actor_id, signal_type, signal_rank, subscribers, epochs, 256);
    if (count == 0) return;   /* no subscriber: no copy */
    kqvm_actor_signal_t signal = {signal_type, signal_rank, 0};
    kqvm_val_t vals[KQVM_MAX_ACTOR_MSG_ARGS];
    uint32_t n = kqvm_vm_args_to_vals(cpu, args, argc, vals);
    for (size_t k = 0; k < count; k++) {
        kqvm_actor_t* target = kqvm_actor_lookup(reg, subscribers[k]);
        if (target == NULL) continue;
        signal.epoch = epochs[k];   /* told under the epoch it subscribed in only */
        const kqvm_fn_t* fn = kqvm_vm_signal_receiver(vm, target->class_type_id, signal_type, signal_rank, 0);
        if (fn == NULL) continue;   /* its class receives it nowhere: nothing to tell */
        uint64_t method = kqvm_vm_fnref_of(vm, fn);
        /* each subscriber its own copy, made on this thread as a message's arguments are */
        kqvm_val_t own[KQVM_MAX_ACTOR_MSG_ARGS];
        memcpy(own, vals, sizeof(kqvm_val_t) * n);
        if (!kqvm_actor_relocate_args(cpu, target, own, n)) {
            return;     /* an argument holds a future: the AEMIT that called raises it */
        }
        struct kqvm_cancel_token* inherited = NULL;
        struct kqvm_call_context* ctx = kqvm_actor_context_for_send(cpu, KQVM_ACTOR_MSG_CALL, 0, &inherited);
        kqvm_actor_message_t* dropped = NULL;
        kqvm_scheduler_t* dispatch = kqvm_actor_dispatch_scheduler(reg, target);
        kqvm_mailbox_offer_t outcome;
        if (dispatch != NULL) {
            pal_mutex_lock(dispatch->mutex);
            outcome = kqvm_actor_mailbox_offer(target, method, n > 0 ? own : NULL, n, cpu->actor_id, KQVM_ACTOR_MSG_CALL, 0, 0,
                                              &dropped, &signal, ctx, inherited, 0, 0, NULL);
            if (outcome == KQVM_MAILBOX_OFFER_ADMITTED && dropped == NULL) dispatch->pending++;
            if (outcome == KQVM_MAILBOX_OFFER_ADMITTED) kqvm_scheduler_enqueue_locked(dispatch, target);
            pal_mutex_unlock(dispatch->mutex);
        } else {
            outcome = kqvm_actor_mailbox_offer(target, method, n > 0 ? own : NULL, n, cpu->actor_id, KQVM_ACTOR_MSG_CALL, 0, 0,
                                              &dropped, &signal, ctx, inherited, 0, 0, NULL);
        }
        if (dropped != NULL) kqvm_actor_fail_dropped(cpu, target, dropped);
        /* refused (a full mailbox): counted in its dropped(), the copy freed with the message;
         * the emitter never sees it */
    }
}

/* A message the fault `delay` holds (kqvm_timer_manager_arm_delivery), its arguments in transit. */
typedef struct {
    uint64_t target_id;
    uint64_t method;
    uint64_t sender_id;
    uint64_t correlation;
    kqvm_actor_msg_kind_t kind;
    uint32_t n;
    kqvm_val_t vals[KQVM_MAX_ACTOR_MSG_ARGS];
} kqvm_delayed_message_t;

void kqvm_actor_deliver_delayed(kqvm_actor_registry_t* reg, void* delivery, int post) {
    kqvm_delayed_message_t* d = (kqvm_delayed_message_t*)delivery;
    kqvm_actor_t* target = post ? kqvm_actor_lookup(reg, d->target_id) : NULL;
    if (target != NULL &&
        kqvm_actor_mailbox_post_and_schedule(kqvm_actor_dispatch_scheduler(reg, target), target, d->method,
                                            d->n > 0 ? d->vals : NULL, d->n, d->sender_id, d->kind,
                                            d->correlation, 0, 0)) {
        pal_free(d);                       /* the arguments in transit are the message's now */
        return;
    }
    for (uint32_t i = 0; i < d->n; i++) {
        if (d->vals[i].tag == KQVM_TYPE_TRANSFER) kqvm_value_transfer_drop(d->vals[i]);
    }
    if (post && d->correlation != 0) {
        kqvm_actor_registry_fail_reply(reg, d->correlation);   /* its target is gone */
    }
    pal_free(d);
}

/* The call context a message `cpu` sends carries (call_context.h): the sender's values, and in
 * `*out_token` the sender's token for a call nobody waits for, or for one a future waits for
 * (`await`, `async`) a token of its own, a child of the sender's -- what the future cancels. A
 * reference for the message on each; NULL for none. */
static struct kqvm_call_context* kqvm_actor_context_for_send(kqvm_cpu_t* cpu, kqvm_actor_msg_kind_t kind,
                                                           uint64_t correlation, struct kqvm_cancel_token** out_token) {
    kqvm_cancel_token_t* own =
        kind != KQVM_ACTOR_MSG_CALL ? kqvm_cancel_token_new(cpu->call_token, correlation) : NULL;
    if (own == NULL) {
        own = cpu->call_token;
        kqvm_cancel_token_retain(own);
    }
    *out_token = own;
    kqvm_call_context_retain(cpu->call_ctx);
    return cpu->call_ctx;
}

static int kqvm_vm_actor_offer(kqvm_cpu_t* cpu, kqvm_actor_t* target, uint64_t target_id, uint64_t method, kqvm_val_t* vals,
                              uint32_t n, kqvm_actor_msg_kind_t kind, uint64_t correlation, kqvm_wait_cycle_t* cycle,
                              uint64_t* out_admit_token, uint64_t* out_correlation, struct kqvm_call_context* ctx,
                              struct kqvm_cancel_token* cancel);

int kqvm_vm_stream_next(kqvm_vm_t* vm, uint64_t stream, uint64_t* out_wait) {
    kqvm_cpu_t* cpu = vm->cpu;
    kqvm_actor_registry_t* reg = cpu->actor_registry;
    *out_wait = 0;
    if (reg == NULL || stream == 0) return -1;
    kqvm_actor_held_call_t call;
    if (!kqvm_actor_stream_take_call(reg, stream, &call)) {
        return kqvm_actor_stream_next(reg, stream, out_wait);
    }
    /* the first read: its wait is in place before the call is sent, so the method's first value
     * comes to it. Sent first, the method could run on another worker and fill the credits before
     * the wait exists, and "drop-oldest" would drop that value. What refuses the call comes out here. */
    int next = kqvm_actor_stream_next(reg, stream, out_wait);
    kqvm_actor_t* target = next == 1 ? kqvm_actor_lookup(reg, call.target_id) : NULL;
    int posted = KQVM_POST_FAILED;
    if (target != NULL) {
        posted = kqvm_vm_actor_offer(cpu, target, call.target_id, call.method, call.vals, call.n,
                                    KQVM_ACTOR_MSG_ASYNC, stream, NULL, NULL, NULL, call.ctx, call.token);
    } else {
        for (uint32_t i = 0; i < call.n; i++) kqvm_value_transfer_drop(call.vals[i]);
        kqvm_call_context_release(call.ctx);
        kqvm_cancel_token_release(call.token);
    }
    pal_free(call.vals);
    if (posted == KQVM_POST_DONE) {
        return next;
    }
    if (*out_wait != 0) {
        kqvm_actor_registry_discard_reply(reg, *out_wait);
        *out_wait = 0;
    }
    kqvm_actor_stream_forget(reg, stream);
    if (next != 1) {
        return -1;
    }
    if (posted == KQVM_POST_REFUSED) {
        (void)kqvm_actor_throw_mailbox_full(cpu, call.target_id, KQVM_OP_SNEXT);
        return -2;
    }
    (void)kqvm_throw_msg(cpu, KQVM_OP_SNEXT, kqvm_actor_exception_kind(cpu, "koloq_actor_stopped_exception"),
                        "the actor of the stream is gone");
    return -2;
}

int kqvm_vm_stream_yield(kqvm_vm_t* vm, const kqvm_slot_t* slot, uint64_t* out_wait) {
    kqvm_cpu_t* cpu = vm->cpu;
    kqvm_actor_t* actor = cpu->self_actor;
    kqvm_actor_registry_t* reg = cpu->actor_registry;
    *out_wait = 0;
    if (actor == NULL || reg == NULL) return 0;            /* no message answers a call: nobody reads */
    kqvm_val_t v;
    if (kqvm_vm_args_to_vals(cpu, slot, 1, &v) != 1) return 0;
    cpu->crossing_refused[0] = '\0';
    v = kqvm_value_transfer_wrap(cpu, v);
    if (cpu->crossing_refused[0] != '\0') {
        kqvm_value_transfer_drop(v);
        (void)kqvm_actor_throw_uncrossable(cpu, KQVM_OP_SYIELD);
        return -1;
    }
    const kqvm_supervision_config_t* cfg = actor->supervision;
    uint32_t credits = cfg != NULL ? cfg->stream_credits : 0;
    int drop_oldest = cfg != NULL && cfg->stream_drop_oldest;
    int given = kqvm_actor_stream_yield(reg, actor->msg_correlation_id, v, credits, drop_oldest,
                                       kqvm_actor_registry_has_concurrent_scheduler(reg), out_wait);
    if (given < 0) {
        (void)kqvm_throw_msg(cpu, KQVM_OP_SYIELD, kqvm_actor_exception_kind(cpu, "koloq_actor_cancelled_exception"),
                            "the stream was cancelled");
        return -1;
    }
    return given;
}

int kqvm_vm_before_await(kqvm_vm_t* vm) {
    kqvm_cpu_t* cpu = vm->cpu;
    kqvm_actor_t* actor = cpu->self_actor;
    if (vm->resume_no_hook) {
        vm->resume_no_hook = 0;               /* the wait an image in progress resumes: no hook */
        return 1;
    }
    if (actor == NULL || actor->in_before_await || kqvm_nested_call_hook == NULL) return 1;
    uint64_t target = kqvm_actor_before_await_target(actor);
    if (target == KQVM_ACTOR_NO_HOOK) return 1;
    const kqvm_fn_t* fn = kqvm_vm_resolve_fnref(vm, target);
    if (fn == NULL || fn->local_count == 0) return 1;
    /* `self` as the declaring class sees it: the hook may come from a second parent */
    uint64_t self = kqvm_vm_self_view(vm, actor->instance_addr, kqvm_rtti_true_type_id(cpu->rtti, fn->locals[0].type_id));
    actor->in_before_await = 1;
    int ok = kqvm_nested_call_hook(cpu, target, 1, self, NULL, 0, KQVM_TYPE_NONE, NULL);
    actor->in_before_await = 0;
    return ok || cpu->status != KQVM_STATUS_FAULTED ? 1 : 0;
}

/* The second half of a post: the message offered to `target`'s mailbox, under its bound and the
 * node's arrival policy, its call context and cancel token given (`ctx`, `cancel`, references
 * the message takes). A sender may wait for room only with `out_admit_token`. As
 * kqvm_vm_actor_post. */
static int kqvm_vm_actor_offer(kqvm_cpu_t* cpu, kqvm_actor_t* target, uint64_t target_id, uint64_t method, kqvm_val_t* vals,
                              uint32_t n, kqvm_actor_msg_kind_t kind, uint64_t correlation, kqvm_wait_cycle_t* cycle,
                              uint64_t* out_admit_token, uint64_t* out_correlation, struct kqvm_call_context* ctx,
                              struct kqvm_cancel_token* cancel) {
    /* "wait" for a call that does not wait for a reply: the token its sender waits on until the
     * message enters, made only for such a class */
    uint64_t token = 0;
    const kqvm_supervision_config_t* cfg = target->supervision;
    if (out_admit_token != NULL && kind != KQVM_ACTOR_MSG_WAIT && cfg != NULL && cfg->mailbox_limit != 0 &&
        cfg->when_full == KQVM_MAILBOX_WAIT && target_id != cpu->actor_id) {
        token = kqvm_actor_registry_new_correlation_id(cpu->actor_registry);
        if (token == 0) return KQVM_POST_FAILED;
        kqvm_actor_registry_set_reply_target(cpu->actor_registry, token, target_id);
    }
    /* the deadline its handling runs under: an `await` or an `async` passes on the one its sender runs
     * under, and an `await ... within` its own limit when that ends sooner -- a nested call's deadline
     * only shortens; a message without a reply gets none (kqvm.md 11) */
    uint64_t inherited_deadline = kind != KQVM_ACTOR_MSG_CALL ? cpu->call_deadline_ns : 0;
    uint64_t deadline = inherited_deadline;
    if (kind == KQVM_ACTOR_MSG_WAIT && cpu->post_within && cpu->post_delay_ms != 0) {
        uint64_t own = kqvm_clock_monotonic_ns() + (uint64_t)cpu->post_delay_ms * 1000000u;
        if (deadline == 0 || own < deadline) deadline = own;
    }
    /* past which it does not run: its chain's deadline; its own too when its class asks
     * (`[mailbox] expired = "drop"`) */
    uint64_t expire = target->supervision != NULL && target->supervision->expired_drop ? deadline : inherited_deadline;
    /* its trace: the sender's, under a span of its own (frames.md, "The trace") */
    char* trace = kqvm_trace_child(cpu->msg_trace);
    kqvm_actor_message_t* dropped = NULL;
    kqvm_scheduler_t* dispatch = kqvm_actor_dispatch_scheduler(cpu->actor_registry, target);
    kqvm_mailbox_offer_t outcome;
    if (dispatch != NULL) {
        pal_mutex_lock(dispatch->mutex);
        outcome = kqvm_actor_mailbox_offer(target, method, n > 0 ? vals : NULL, n, cpu->actor_id, kind, correlation,
                                          token, &dropped, NULL, ctx, cancel, deadline,
                                          expire, trace);
        /* `pending` counts each message until it is handled: a queued one from now (it enters
         * the mailbox later, uncounted again), a replacement under "drop-oldest" in the place of
         * the message it dropped */
        if ((outcome == KQVM_MAILBOX_OFFER_ADMITTED && dropped == NULL) || outcome == KQVM_MAILBOX_OFFER_QUEUED) {
            dispatch->pending++;
        }
        if (outcome == KQVM_MAILBOX_OFFER_ADMITTED) {
            kqvm_scheduler_enqueue_locked(dispatch, target);
        }
        pal_mutex_unlock(dispatch->mutex);
        if (outcome == KQVM_MAILBOX_OFFER_ADMITTED && dropped == NULL && kqvm_det_faults_any() &&
            kqvm_det_fault(KQVM_DET_FAULT_REORDER)) {
            if (g_kqvm_det_logging) kqvm_det_log("fault reorder to actor %llu", (unsigned long long)target_id);
            kqvm_actor_mailbox_reorder_last(target, kqvm_det_fault_pick(UINT32_MAX));   /* it overtakes others */
        }
    } else {
        outcome = kqvm_actor_mailbox_offer(target, method, n > 0 ? vals : NULL, n, cpu->actor_id, kind, correlation,
                                          token, &dropped, NULL, ctx, cancel, deadline,
                                          expire, trace);
    }
    if (dropped != NULL) {
        kqvm_actor_fail_dropped(cpu, target, dropped);
    }
    if (outcome != KQVM_MAILBOX_OFFER_QUEUED && token != 0) {
        kqvm_actor_registry_discard_reply(cpu->actor_registry, token);
        token = 0;
    }
    switch (outcome) {
        case KQVM_MAILBOX_OFFER_FAILED:
            if (correlation != 0) kqvm_actor_registry_discard_reply(cpu->actor_registry, correlation);
            return KQVM_POST_FAILED;
        case KQVM_MAILBOX_OFFER_REFUSED:
            if (correlation != 0) kqvm_actor_registry_discard_reply(cpu->actor_registry, correlation);
            return KQVM_POST_REFUSED;
        case KQVM_MAILBOX_OFFER_ARRIVAL_REFUSED:
            /* refused by the node's arrival policy: as a full mailbox, but the caller that waits is
             * told so (kqvm_actor_throw_mailbox_full reads the flag) */
            if (correlation != 0) kqvm_actor_registry_discard_reply(cpu->actor_registry, correlation);
            if (kind != KQVM_ACTOR_MSG_CALL) cpu->arrival_refused = 1;
            return KQVM_POST_REFUSED;
        case KQVM_MAILBOX_OFFER_QUEUED:
            if (token != 0 && cycle != NULL) {
                /* waiting for room takes part in the cycles of waits: a chain back to this actor
                 * would wait for good -- the message is withdrawn and the cycle named */
                cycle->len = kqvm_actor_registry_begin_wait(cpu->actor_registry, token, cpu->actor_id, cycle->path,
                                                           sizeof(cycle->path) / sizeof(cycle->path[0]));
                if (cycle->len != 0) {
                    int withdrawn = kqvm_actor_withdraw_queued(cpu->actor_registry, target_id, token);
                    kqvm_actor_registry_discard_reply(cpu->actor_registry, token);
                    if (withdrawn) {
                        if (correlation != 0) kqvm_actor_registry_discard_reply(cpu->actor_registry, correlation);
                        return KQVM_POST_CYCLE;
                    }
                    token = 0;   /* admitted meanwhile: nothing to wait for */
                }
            }
            if (out_admit_token != NULL) *out_admit_token = token;
            break;
        default:
            break;
    }
    if (out_correlation != NULL) *out_correlation = correlation;
    return KQVM_POST_DONE;
}

/* Whether `method` of `target` gives a stream: its result is a `stream<T>` (a STREAM descriptor).
 * Asked by the sender, on its own thread, while the target's worker may be running the target: the
 * method is found from the target's class in the SENDER's VM (kqvm_vm_class_method), never in the
 * target's -- its tables of virtual methods, its instance's first word and its heap's existence
 * (`heap_released`) are written by its worker as it runs, restarts and stops (TSan: two workers in
 * kqvm_vm_vtable_index and kqvm_vm_method_through, tables freed under the reader). The class of
 * an actor never changes (`class_type_id`, set by its spawn). */
static int kqvm_vm_call_gives_stream(kqvm_vm_t* vm, kqvm_actor_t* target, uint64_t method) {
    kqvm_cpu_t* cpu = vm->cpu;
    const kqvm_fn_t* fn = kqvm_vm_class_method(vm, target->class_type_id, method);
    if (fn == NULL || fn->return_type < KQVM_USER_TYPE_ID_START) return 0;
    const kqvm_type_desc_t* desc = kqvm_rtti_get(cpu->rtti, fn->return_type);
    return desc != NULL && desc->kind == KQVM_TDK_FUTURE && desc->is_stream;
}

int kqvm_vm_actor_post(kqvm_vm_t* vm, uint64_t target_id, uint64_t method, const kqvm_slot_t* args, uint32_t argc,
                       kqvm_actor_msg_kind_t kind, uint64_t* out_correlation, uint32_t* out_callee_timeout_ms,
                       kqvm_wait_cycle_t* cycle, uint64_t* out_admit_token) {
    kqvm_cpu_t* cpu = vm->cpu;
    if (out_admit_token != NULL) *out_admit_token = 0;
    if (cpu->actor_registry == NULL) return KQVM_POST_FAILED;
    kqvm_actor_t* target = kqvm_actor_lookup(cpu->actor_registry, target_id);
    if (target == NULL) {   /* no local actor has it */
        return kqvm_vm_proxy_post(cpu, target_id, method, args, argc, kind, out_correlation);
    }
    /* an await that would close a cycle of waits through another node: refused, nothing posted */
    if (kind == KQVM_ACTOR_MSG_WAIT && kqvm_remote_closes_chain(cpu, target_id)) return KQVM_POST_UNCROSSABLE;
    /* its class's [actor].call_wait_timeout, read before the post, while the target is certainly alive */
    if (out_callee_timeout_ms != NULL) {
        *out_callee_timeout_ms = (target->supervision != NULL) ? target->supervision->call_wait_timeout_ms : 0;
    }
    kqvm_val_t vals[KQVM_MAX_ACTOR_MSG_ARGS];
    uint32_t n = kqvm_vm_args_to_vals(cpu, args, argc, vals);   /* `argc` counts slots: a composite takes several */
    if (kind == KQVM_ACTOR_MSG_WAIT) {
        /* waited for: lent, copied once by the receiver from this heap, which the wait keeps as it
         * is; a future met on the way is the receiver's to refuse (kqvm_value_transfer_open_arg) */
        cpu->crossing_refused[0] = '\0';
        for (uint32_t i = 0; i < n; i++) vals[i] = kqvm_value_transfer_lend(cpu, vals[i]);
        if (cpu->crossing_refused[0] != '\0') {   /* refused by a transfer made in a loan's place */
            for (uint32_t i = 0; i < n; i++) kqvm_value_transfer_drop(vals[i]);
            return KQVM_POST_UNCROSSABLE;
        }
    } else if (!kqvm_actor_relocate_args(cpu, target, vals, n)) {
        return KQVM_POST_UNCROSSABLE;
    }
    uint64_t correlation = 0;
    if (kind != KQVM_ACTOR_MSG_CALL) {
        correlation = kqvm_actor_registry_new_correlation_id(cpu->actor_registry);
        if (correlation == 0) {
            for (uint32_t i = 0; i < n; i++) kqvm_value_transfer_drop(vals[i]);
            return KQVM_POST_FAILED;
        }
        kqvm_actor_registry_set_reply_target(cpu->actor_registry, correlation, target_id);
    }
    /* a call that opens a stream is cold: held in its stream, sent at the stream's first read */
    if (kind == KQVM_ACTOR_MSG_ASYNC && correlation != 0 && kqvm_vm_call_gives_stream(vm, target, method)) {
        struct kqvm_cancel_token* held_cancel = NULL;
        struct kqvm_call_context* held_ctx = kqvm_actor_context_for_send(cpu, kind, correlation, &held_cancel);
        kqvm_actor_held_call_t call;
        call.target_id = target_id;
        call.method = method;
        call.n = n;
        call.ctx = held_ctx;
        call.token = held_cancel;
        call.vals = n > 0 ? (kqvm_val_t*)pal_alloc(n * sizeof(kqvm_val_t)) : NULL;
        if (call.vals != NULL) memcpy(call.vals, vals, n * sizeof(kqvm_val_t));
        if ((n > 0 && call.vals == NULL) || !kqvm_actor_stream_hold_call(cpu->actor_registry, correlation, &call)) {
            for (uint32_t i = 0; i < n; i++) kqvm_value_transfer_drop(vals[i]);
            pal_free(call.vals);
            kqvm_call_context_release(held_ctx);
            kqvm_cancel_token_release(held_cancel);
            kqvm_actor_registry_discard_reply(cpu->actor_registry, correlation);
            return KQVM_POST_FAILED;
        }
        if (out_correlation != NULL) *out_correlation = correlation;
        return KQVM_POST_DONE;
    }
    /* a wait (`cycle` given): recorded before the post, so that the callee's own wait sees
     * it; a wait that would close a cycle is not posted at all */
    if (correlation != 0 && cycle != NULL && kind == KQVM_ACTOR_MSG_WAIT) {
        cycle->len = kqvm_actor_registry_begin_wait(cpu->actor_registry, correlation, cpu->actor_id, cycle->path,
                                                   sizeof(cycle->path) / sizeof(cycle->path[0]));
        if (cycle->len != 0) {
            kqvm_actor_registry_discard_reply(cpu->actor_registry, correlation);
            for (uint32_t i = 0; i < n; i++) kqvm_value_transfer_drop(vals[i]);   /* not sent */
            return KQVM_POST_CYCLE;
        }
    }
    /* the deterministic mode's faults (determinism.h): lost on its way, or a mailbox found full */
    if (kqvm_det_faults_any()) {
        if (kqvm_det_fault(KQVM_DET_FAULT_DROP)) {
            if (g_kqvm_det_logging) kqvm_det_log("fault drop to actor %llu", (unsigned long long)target_id);
            for (uint32_t i = 0; i < n; i++) {
                if (vals[i].tag == KQVM_TYPE_TRANSFER) kqvm_value_transfer_drop(vals[i]);
            }
            if (out_correlation != NULL) *out_correlation = correlation;   /* its caller waits for nothing */
            return KQVM_POST_DONE;
        }
        if (kqvm_det_fault(KQVM_DET_FAULT_DELAY) && cpu->actor_registry->timers != NULL) {
            kqvm_delayed_message_t* d = (kqvm_delayed_message_t*)pal_alloc(sizeof(kqvm_delayed_message_t));
            if (d != NULL) {
                d->target_id = target_id;
                d->method = method;
                d->sender_id = cpu->actor_id;
                d->correlation = correlation;
                d->kind = kind;
                d->n = n;
                memcpy(d->vals, vals, sizeof(kqvm_val_t) * n);
                if (kqvm_timer_manager_arm_delivery(cpu->actor_registry->timers, d,
                                                   kqvm_clock_monotonic_ns() + kqvm_det_fault_delay_ns())) {
                    if (g_kqvm_det_logging) kqvm_det_log("fault delay to actor %llu", (unsigned long long)target_id);
                    if (out_correlation != NULL) *out_correlation = correlation;
                    return KQVM_POST_DONE;
                }
                pal_free(d);               /* not armed: posted now */
            }
        }
        if (kqvm_det_fault(KQVM_DET_FAULT_FULL)) {
            if (g_kqvm_det_logging) kqvm_det_log("fault full to actor %llu", (unsigned long long)target_id);
            for (uint32_t i = 0; i < n; i++) {
                if (vals[i].tag == KQVM_TYPE_TRANSFER) kqvm_value_transfer_drop(vals[i]);
            }
            if (kind == KQVM_ACTOR_MSG_CALL) {
                pal_mutex_lock(target->mailbox_mutex);
                target->mailbox_dropped++;
                pal_mutex_unlock(target->mailbox_mutex);
            }
            if (correlation != 0) kqvm_actor_registry_discard_reply(cpu->actor_registry, correlation);
            return KQVM_POST_REFUSED;
        }
    }
    struct kqvm_cancel_token* cancel = NULL;
    struct kqvm_call_context* ctx = kqvm_actor_context_for_send(cpu, kind, correlation, &cancel);
    return kqvm_vm_actor_offer(cpu, target, target_id, method, vals, n, kind, correlation, cycle, out_admit_token,
                              out_correlation, ctx, cancel);
}

void kqvm_vm_actor_fault_text(const kqvm_actor_t* actor, char* out, size_t cap) {
    const kqvm_cpu_t* cpu = &actor->cpu;
    const struct kqvm_vm* vm = actor->vm;
    const char* fn_name = NULL;
    long word = -1L;
    if (vm != NULL && vm->fn != NULL) {
        fn_name = kqvm_rtti_string(cpu->rtti, vm->fn->name_idx);
        if (vm->pc != NULL) {
            word = (long)(vm->pc - vm->fn->code - 1);
        }
    }
    char shown[160];
    kqvm_rtti_demangle_name(fn_name != NULL ? fn_name : "?", shown, sizeof shown);
    fn_name = shown;
    if (cpu->deadline_exceeded) {
        snprintf(out, cap, "the message ran past its longest (%llu ms), in %s at word %ld",
                 (unsigned long long)(cpu->max_message_ns / 1000000u), fn_name, word);
    } else if (cpu->stack_exhausted) {
        snprintf(out, cap, "stack overflow at opcode 0x%02X in %s at word %ld", (unsigned)cpu->fault_opcode, fn_name, word);
    } else if (cpu->heap_exhausted && word < 0) {
        /* before its first instruction: the message's arguments found no room on this heap */
        snprintf(out, cap, "out of heap receiving the arguments of %s", fn_name);
    } else if (cpu->heap_exhausted) {
        snprintf(out, cap, "out of heap at opcode 0x%02X in %s at word %ld", (unsigned)cpu->fault_opcode, fn_name, word);
    } else if (cpu->unknown_native) {
        snprintf(out, cap, "unknown native function 0x%04X in %s at word %ld", (unsigned)cpu->fault_native_id, fn_name, word);
    } else {
        snprintf(out, cap, "fault at opcode 0x%02X in %s at word %ld", (unsigned)cpu->fault_opcode, fn_name, word);
    }
}
