/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* actor_glue.h -- what the actor engine and the frame-register VM share. Not a
 * public API.
 *
 * The engine (src/actor/actor.c: registry, mailboxes, scheduler, timers,
 * futures) does not know the shape of a frame. The glue that does lives in
 * src/core/actor_glue.c: rt_admin.c's kqvm_actor_setup_message_frame / drive /
 * resume branch to the functions below when `actor->vm` is set, and
 * actor_glue.c calls back into runtime.c's engine-side helpers declared here.
 */
#ifndef KQVM_ACTOR_GLUE_H
#define KQVM_ACTOR_GLUE_H

#include "kqvm/actor.h"
#include "kqvm/cpu.h"

struct kqvm_vm;
struct kqvm_slot;

/* The most arguments a message carries. */
#ifndef KQVM_MAX_ACTOR_MSG_ARGS
#define KQVM_MAX_ACTOR_MSG_ARGS 32
#endif

/* The scheduler that dispatches `actor`: its pool's, else the registry's. */
struct kqvm_scheduler* kqvm_actor_dispatch_scheduler(const kqvm_actor_registry_t* reg, const kqvm_actor_t* actor);

/* The message of a reply call: the method `method_id` of the actor `actor_id`, its one
 * argument the future `correlation_id`, resolved; outside the mailbox's bound, never dropped.
 * Nothing when the actor is gone (rt_reply.c). */
void kqvm_actor_post_reply(kqvm_actor_registry_t* reg, uint64_t actor_id, uint64_t method_id, uint64_t correlation_id);

/* ---- runtime.c helpers the frame-register VM reuses ------------------------- */

/* Waits for the reply of `correlation_id`: the root (or a nested call) drains the
 * scheduler or blocks, and `cpu->r[dest]` receives the opened reply; an actor on
 * a worker records the pending wait and asks the loop to yield. 0 on a fault. */
int kqvm_actor_wait_for_correlation(kqvm_cpu_t* cpu, uint64_t correlation_id, uint8_t dest, uint8_t opcode,
                                   uint32_t timeout_ms);
kqvm_val_t kqvm_actor_open_reply_reg(kqvm_cpu_t* cpu, kqvm_val_t reply);
int kqvm_actor_raise_callee_failure(kqvm_cpu_t* cpu, kqvm_val_t failure, uint8_t opcode);
/* The vtable slot of the lifecycle hook `hook` ("init", "onStart", ...) of
 * `class_id`, by the hook-name rule of mangled method names; -1 if none. */
int kqvm_actor_lifecycle_slot(const kqvm_rtti_table_t* rtti, kqvm_type_id_t class_id, const char* hook);
/* Wraps `args` for the trip to `target`'s heap (kqvm_value_transfer_wrap). */
/* 0 when a value may not cross (a future reached on the way): src_cpu->crossing_refused says why. */
int kqvm_actor_relocate_args(kqvm_cpu_t* src_cpu, kqvm_actor_t* target, kqvm_val_t* args, uint32_t count);

/* ---- the frame-register VM's side (src/core/actor_glue.c) ---------------------
 * Reached through function pointers that actor_glue.c installs on its first spawn
 * (kqvm_actor_vm_hooks, defined in runtime.c), so that bin/kqvm links without
 * src/core while the two VMs live side by side. */
typedef struct kqvm_vm_actor_hooks {
    void (*setup_message)(kqvm_actor_registry_t* reg, kqvm_actor_t* actor, const kqvm_actor_message_t* msg);
    void (*run)(kqvm_actor_t* actor);
    kqvm_val_t (*reply)(kqvm_actor_t* actor);
    void (*deliver)(kqvm_actor_t* actor, uint8_t dest);
    void (*release)(kqvm_actor_t* actor);        /* frees actor->vm (kqvm_actor_destroy) */
    /* the function index of the lifecycle hook `hook` of the actor's class, for the
     * engine (kqvm_actor_hook_target); 0 when the class has none */
    int (*lifecycle_target)(kqvm_actor_t* actor, const char* hook, uint64_t* out_target);
    /* the first word of a fresh instance of the actor's class (a restart
     * re-instantiates it): kqvm's vtable index */
    uint64_t (*instance_vtable)(kqvm_actor_t* actor);
    /* a restart: the frames the crashed message left, which still hold its objects, dropped --
     * the actor runs nothing until its next message sets a frame up */
    void (*discard_frames)(kqvm_actor_t* actor);
} kqvm_vm_actor_hooks_t;
extern kqvm_vm_actor_hooks_t kqvm_actor_vm_hooks;

/* Lays `msg` out as the actor's current frame: self and the arguments in the
 * slots, a callinfo entry whose return is the message sentinel. `msg->method_id`
 * is a function index, or a vtable slot with bit 63 set. */
void kqvm_vm_actor_setup_message(kqvm_actor_registry_t* reg, kqvm_actor_t* actor, const kqvm_actor_message_t* msg);
/* Runs the actor's VM until the message returns to the sentinel, yields or faults. */
void kqvm_vm_actor_run(kqvm_actor_t* actor);
/* Lays hook `target` out above the handler's frame the message set up, `args` (values of
 * this heap) after `self`: a callinfo entry whose return is the message sentinel, so the
 * hook returns as a message does and leaves the handler's frame as it found it. 0 when the
 * hook is not found or its frame does not fit. */
int kqvm_vm_actor_push_hook(kqvm_actor_t* actor, uint64_t target, const kqvm_val_t* args, uint32_t n);
/* Whether the message already ended as it was laid out (an argument refused): no handler runs. */
int kqvm_vm_actor_handler_done(const kqvm_actor_t* actor);
/* After a hook pushed above it returned: the handler runs from its first word, unless `done`. */
void kqvm_vm_actor_enter_handler(kqvm_actor_t* actor, int done);
/* The reply of the message that just returned (kqvm_val_none when it has none). */
kqvm_val_t kqvm_vm_actor_reply(kqvm_actor_t* actor);
/* After a wait completed: copies the opened reply in `actor->cpu.r[dest]` into
 * slot `dest` of the suspended frame. */
void kqvm_vm_actor_deliver(kqvm_actor_t* actor, uint8_t dest);

/* For cpu.c's handlers: spawn an actor of `class_id` with `argc` init arguments in
 * slots, its messages dispatched on `pool` (a named pool from
 * kqvm_actor_registry_get_or_create_pool; NULL = the registry's default scheduler)
 * -- 0 on failure: the spawner faults, or throws ActorException when
 * `spawner->spawn_error` was set (the class's `.actor` descriptor refused); post
 * `method` to `target_id` with the arguments in slots, minting the correlation a
 * reply-expecting kind waits on; `out_callee_timeout_ms` (may be NULL) receives
 * the target class's `[actor].call_wait_timeout` (0 = the runtime's). */
/* Where and why an actor's message stopped on a fault of the VM (not an exception): the opcode,
 * the function and its word, as main.c says it of the root's: "fault at opcode 0x2A in
 * Worker@run at word 12". */
void kqvm_vm_actor_fault_text(const kqvm_actor_t* actor, char* out, size_t cap);

uint64_t kqvm_vm_actor_spawn(struct kqvm_vm* spawner, kqvm_type_id_t class_id, const struct kqvm_slot* args, uint32_t argc,
                             struct kqvm_scheduler* pool, const char* name, size_t name_len);
/* An actor of `class_id` made, its instance allocated, nothing posted: no field initialiser,
 * no `init`, no `onStart` runs. Its state is filled by the caller before any message is
 * posted to it (an image's restore). Its id, 0 when it could not be made. */
uint64_t kqvm_vm_actor_spawn_bare(kqvm_cpu_t* spawner, kqvm_type_id_t class_id);
/* The message a refused spawn left in `spawner` (its class's `.actor` descriptor), taken: the
 * caller frees it with pal_free; NULL when there is none. */
char* kqvm_vm_take_spawn_error(struct kqvm_vm* spawner);
/* The compiled name of the function a message's `method_id` runs on `actor`
 * (`Class@method_s<key>`), into `out`; 0 when it names none. The actor is held or not yet
 * started: resolving fills its VM's caches. */
int kqvm_vm_actor_method_name(kqvm_actor_t* actor, uint64_t method_id, char* out, size_t cap);

/* The compiled name of the function a function value calls (`code`, the word of its value that
 * a call jumps to), into `out`; 0 when `cpu` runs no frame-register VM or `code` names no
 * function of it. */
int kqvm_vm_function_name(struct kqvm_cpu* cpu, uint64_t code, char* out, size_t cap);
/* What kqvm_vm_actor_post did. */
enum {
    KQVM_POST_FAILED = 0,   /* no such actor, or an allocation failed: the caller faults */
    KQVM_POST_DONE = 1,     /* posted; with a token in `out_admit_token`, the sender waits on it for room */
    KQVM_POST_CYCLE = 2,    /* the wait would close a cycle of waits: `cycle` names it */
    KQVM_POST_REFUSED = 3,  /* the target's mailbox is full: a call with a reply throws MailboxFullException */
    KQVM_POST_UNCROSSABLE = 4 /* refused before anything left: cpu->post_refusal says why, kqvm_actor_throw_uncrossable
                              * raises it -- an argument that holds a future, a proxy with no link or forgotten */
};
/* What a send refused (kqvm_cpu_t.post_refusal), when it gave KQVM_POST_UNCROSSABLE. */
enum {
    KQVM_REFUSAL_CROSSING = 0,    /* the copy of an argument: ActorException, cpu->crossing_refused says why */
    KQVM_REFUSAL_UNREACHABLE = 1, /* a proxy with no link to its node: ActorUnreachableException */
    KQVM_REFUSAL_STALE = 2,       /* a proxy forgotten: StaleReferenceException */
    KQVM_REFUSAL_SATURATED = 3,   /* a proxy's link with its queue full: LinkSaturatedException */
    KQVM_REFUSAL_TOO_LARGE = 4,   /* a message larger than a link carries: MessageTooLargeException */
    KQVM_REFUSAL_NO_IDENTITY = 5, /* an argument holds a reference to an actor without identity: NoIdentityException */
    KQVM_REFUSAL_DEADLOCK = 6,    /* an await would close a cycle of waits across nodes: ActorDeadlockException */
    KQVM_REFUSAL_ISOLATED = 7,    /* `nvmdbg --isolated`: a message to another process intercepted, CapabilityException */
    KQVM_REFUSAL_HELD_FULL = 8    /* a proxy whose calls are held, those of its node at their bound: LinkSaturatedException */
};
/* A RemoteActorException of `type_name` (root) on `cpu`'s heap, with its message, `target` and
 * `detail`; an ActorException with the message for a program whose base library has no such
 * class. Its address, 0 when the heap is full. */
uint64_t kqvm_actor_new_remote_exception(struct kqvm_cpu* cpu, const char* type_name, const char* message,
                                        const char* target, const char* detail);
/* What an unreachable actor's exception says of the call (its field `handled`, when its class has
 * one, an enum): nothing of it left, or it may have left and been handled. */
enum {
    KQVM_UNREACHABLE_NOT_SENT = 1,
    KQVM_UNREACHABLE_MAY_HAVE_LEFT = 2
};
/* The exception of a call through the proxy `proxy` whose actor cannot be reached, on `cpu`'s heap:
 * of the class a library gave the proxy (kqvm_actor_proxy_set_unreachable_class) when this program
 * has it and it derives from ActorUnreachableException, else ActorUnreachableException; with its
 * message, `target` and `detail`, and its field `handled` set to `handled` (KQVM_UNREACHABLE_*) when
 * the class has one of an enum type. Its address, 0 when the heap is full. */
uint64_t kqvm_actor_new_unreachable_exception(struct kqvm_cpu* cpu, struct kqvm_actor_registry* reg, uint64_t proxy,
                                             const char* message, const char* target, const char* detail,
                                             int handled);
/* `emit`: the signal (`signal_type`, `signal_rank`) of the running actor, with its arguments,
 * posted at once to each subscriber in place, each its own copy; it never waits and never
 * raises: a subscriber whose mailbox is full and does not drop its oldest misses it, counted
 * in its dropped(). */
/* kqvm_vm_handled_hook: the signals the method `method` of `class_type` receives, from the receivers
 * tables of the program and its libraries. */
uint32_t kqvm_vm_handled_signals(struct kqvm_cpu* cpu, kqvm_type_id_t class_type, const char* method,
                                kqvm_type_id_t* types, uint32_t* ranks, uint32_t cap);
void kqvm_vm_actor_emit(struct kqvm_vm* vm, kqvm_type_id_t signal_type, uint32_t signal_rank, const struct kqvm_slot* args,
                       uint32_t argc);
int kqvm_vm_actor_post(struct kqvm_vm* vm, uint64_t target_id, uint64_t method, const struct kqvm_slot* args, uint32_t argc,
                       kqvm_actor_msg_kind_t kind, uint64_t* out_correlation, uint32_t* out_callee_timeout_ms,
                       struct kqvm_wait_cycle* cycle, uint64_t* out_admit_token);
/* SNEXT: the reader's next value of the stream `stream` (a correlation), as
 * kqvm_actor_stream_next: 1 to wait for *out_wait, 0 the end, -1 no stream; -2 when its held
 * call, sent at this first read, was refused: the exception raised (the CPU faulted with it). */
int kqvm_vm_stream_next(struct kqvm_vm* vm, uint64_t stream, uint64_t* out_wait);
/* SYIELD: the value of `slot` given to the stream the running message answers. 0 given; 1 the
 * producer waits for room on *out_wait; -1 an exception was raised (the stream cancelled, or a
 * value that crosses no actor): the CPU faulted with it as uncaught, or a handler took it. */
int kqvm_vm_stream_yield(struct kqvm_vm* vm, const struct kqvm_slot* slot, uint64_t* out_wait);
/* onBeforeAwait() of the actor running on `vm`, before one of its awaits waits -- when its class
 * overrides it, outside the hook itself. 0 when the hook raised: the CPU faulted with the
 * exception as uncaught, for the instruction to raise in place of the await; 1 otherwise. */
int kqvm_vm_before_await(struct kqvm_vm* vm);
/* MailboxFullException naming the class and the bound of `target_id`; returns as THROW_REG does. */
int kqvm_actor_throw_mailbox_full(struct kqvm_cpu* cpu, uint64_t target_id, uint8_t opcode);
/* ActorException with cpu->crossing_refused: a value given to an actor holds a future. */
int kqvm_actor_throw_uncrossable(struct kqvm_cpu* cpu, uint8_t opcode);
/* "wait": the message of `token` taken back out of the target's overflow queue, its sender no
 * longer waiting -- 1, or 0 when it already entered the mailbox. */
int kqvm_actor_withdraw_queued(struct kqvm_actor_registry* reg, uint64_t target_id, uint64_t token);
/* "wait": the message of an `await` whose reply is `correlation`, still waiting for room in
 * `target_id`'s mailbox, taken back -- 1, or 0 when it entered the mailbox (or no such actor). */
int kqvm_actor_withdraw_queued_call(struct kqvm_actor_registry* reg, uint64_t target_id, uint64_t correlation);

#endif /* KQVM_ACTOR_GLUE_H */
