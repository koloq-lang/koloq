/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
#ifndef KQVM_ACTOR_H
#define KQVM_ACTOR_H

/* Per-actor heap isolation, mailbox, scheduler, supervision and timers
 * live here. The semantics they implement are those of chapter 11 of
 * the language specification (doc/lang/spec/11-actors.md); this header
 * describes the mechanism, the specification what a program may rely
 * on.
 *
 * The actor struct itself has its own private heap+CPU (no single
 * heap shared between actors; each collects its own),
 * reached through a shared kqvm_globals_t for DATA/POOL/BSS
 * (kqvm_mem_ptr, memory.h) so every actor still sees the same globals.
 * `ACTOR_SPAWN`/`ACTOR_CALL`/`ACTOR_CALL_WAIT`/`ACTOR_CALL_ASYNC`/
 * `FUTURE_WAIT` are all real, wired opcodes (cpu.c). A single-threaded
 * scheduler (kqvm_actor_scheduler_run/run_until, below) actually runs
 * posted messages; a genuinely concurrent, real-worker-thread one
 * (kqvm_scheduler_t, further below) exists too, proven correct under
 * ThreadSanitizer, and is what `main.c` runs programs on.
 * Mailboxes and the actor registry are mutex-guarded (not lock-free)
 * for exactly the same "prove correctness with the simple mechanism
 * first" reason every other concurrency-facing piece of this VM
 * has taken.
 */

#include <stddef.h>
#include <stdio.h>
#include <stdint.h>

#include "kqvm/cpu.h"
#include "kqvm/memory.h"
#include "kqvm/pal.h"
#include "kqvm/rtti.h"

/* `nil`, the actor reference that designates no actor: 0, the value of every actor place
 * nothing was assigned to (a local, a field, an array element, a struct member), and the
 * sender of a message no actor sent (a timer, a lifecycle message, a signal). No actor ever
 * has it: a call to it raises ActorException. */
#define KQVM_ACTOR_NIL ((uint64_t)0)
#define KQVM_ACTOR_NO_SENDER KQVM_ACTOR_NIL
/* Reserved, with no meaning: no actor is ever given it (the registry counts up from the
 * root's id), and nothing reads it as an actor. */
#define KQVM_ACTOR_RESERVED_ID ((uint64_t)0xFFFFFFFFFFFFFFFFULL)
/* kqvm_actor_t.hook_before/hook_after when the class does not override the hook. */
#define KQVM_ACTOR_NO_HOOK ((uint64_t)0xFFFFFFFFFFFFFFFFULL)

/* Root actor's reserved id: 1, 0 being `nil`. The root actor is NOT a registry entry:
 * it is main.c's own standalone kqvm_program_t/kqvm_cpu_t, and the
 * registry's actors are spawned beside it. The root's CPU carries this
 * id (its `actor_id`), and the registry numbers spawned actors from
 * the next one, so no registry entry ever has it: a lookup of the root
 * id finds nothing.
 */
#define KQVM_ACTOR_ROOT_ID ((uint64_t)1)
/* Bit 63 of an actor reference is reserved for a reference to an actor of another node: the
 * ids of this process's actors stop below it (language specification 11.1). */
#define KQVM_ACTOR_REMOTE_BIT ((uint64_t)1 << 63)

typedef enum {
    KQVM_ACTOR_MSG_CALL,  /* fire-and-forget (ACTOR_CALL) */
    KQVM_ACTOR_MSG_WAIT,  /* blocking `=>` (ACTOR_CALL_WAIT) */
    KQVM_ACTOR_MSG_ASYNC  /* `~>`, resolves a future (ACTOR_CALL_ASYNC) */
} kqvm_actor_msg_kind_t;

/* One mailbox message: who sent it, what to run, how to answer.
 * `args` is a caller-owned array of
 * captured primitive (value, type) pairs -- exactly kqvm_val_t, which
 * already IS a (type tag, value) pair -- copied by kqvm_actor_mailbox_post
 * (the message owns its own copy; the caller's array can be freed/
 * reused right after posting).
 */
typedef struct kqvm_actor_message {
    uint64_t method_id;
    kqvm_val_t* args;
    uint32_t arg_count;
    uint64_t sender_id; /* KQVM_ACTOR_NO_SENDER for synthetic messages */
    kqvm_actor_msg_kind_t kind;
    uint64_t correlation_id; /* ties a WAIT/ASYNC message to a pending future/blocking call */
    uint32_t timer_name_idx; /* string-pool index naming the timer that fired this (0 = not a timer message) */
    /* a timer's firing: its deadline on the monotonic clock, which orders it among the firings
     * waiting at the end of the mailbox (kqvm_actor_mailbox_post_timer); 0 for any other message */
    uint64_t timer_due_ns;
    int is_lifecycle; /* synthetic __init_fields__/init/onStart/onStop/onRestart: onBeforeMessage/onAfterMessage skip it */
    /* counted against the mailbox's bound (`[mailbox] limit`): a message of a method that
     * entered the mailbox; a lifecycle message never is */
    int counted;
    /* `when_full = "wait"`: the correlation its sender waits on until the message is
     * admitted from the overflow queue into the mailbox; 0 when the sender waits for nothing
     * (an `await` waits for the reply instead) */
    uint64_t admit_token;
    /* a `Watcher.gone` message (lang.actor.watch): its mark, the actor gone and why
     * (KQVM_GONE_*); `gone_mark` 0 for every other message. The `Gone` it carries is built on
     * the watcher's heap when it runs, as a timer's name is. */
    uint64_t gone_mark;
    uint64_t gone_actor;
    uint8_t gone_reason;
    char* gone_detail;   /* its `detail` (malloc'd; NULL: empty) */
    /* a signal (`emit`): the type that declares it and its rank among that type's signals;
     * is_signal 0 for every other message */
    int is_signal;
    kqvm_type_id_t signal_type;
    uint32_t signal_rank;
    /* When it first entered a mailbox, in ms since the epoch on the program's clock: its creation,
     * or what the image it was posted again from held (0 there: not noted). And, for a message an
     * image posted again, the fields of its record from its caller to its trace, as the image held
     * them; a later capture writes both back unchanged. NULL for every other message, which a
     * capture writes empty. */
    uint64_t first_arrival_ms;
    uint8_t* image_fields;
    uint32_t image_fields_len;
    /* Its call context (call_context.h): the values its sender gave it, and its cancellation
     * token -- its own for a call a future waits for, its sender's otherwise --; a reference held
     * on each, NULL for none. */
    struct kqvm_call_context* ctx;
    struct kqvm_cancel_token* token;
    /* a timer's firing or a signal: the epoch of the instance that armed or subscribed, a
     * message an instance made again under another epoch does not run (0: any message else) */
    uint64_t bound_epoch;
    /* a call from another node (remote.h): the link it came by and the correlation its caller
     * waits on there, which its reply names; 0 for a message of this process */
    uint64_t remote_link;
    uint64_t remote_correlation;
    /* when the time its chain of callers gave it ends (monotonic ns; 0 for none): the deadline of a
     * call from another node, or the one its sender ran under; the awaits of its handling end by it
     * at the latest, and a call from another node past it does not run */
    uint64_t deadline_ns;
    /* when it is past running (monotonic ns; 0 for never): dropped, counted, if it has not begun by then
     * -- the deadline of a call from another node, or the one its chain of callers runs under. An
     * `await ... within` of this process shortens `deadline_ns` alone: its message, already sent,
     * still runs once its caller gave up (the language's 11.8 r. 4, 5). */
    uint64_t expire_ns;
    /* the wait chain a call from another node came with (3.5 r. 20): its keys, each ended by '\n'
     * (malloc'd; NULL for none) */
    char* chain;
    /* the caller a call from another node came with (lang.actor.call_origin): its kind, a digit, then
     * the ten strings of the caller, each after a U+001F (malloc'd; NULL for a message of this
     * process, whose caller is its sender) */
    char* caller;
    /* a message a hook (onBeforeMessage, onAfterMessage) runs in: the caller stays its message's */
    uint8_t is_hook;
    /* `caller` given to the actor that runs it (kqvm_actor_t.msg_caller) */
    uint8_t caller_given;
    /* its call id (frames.md, "The delay, the call id and CANCEL"): the one a call from another node came with (`has_call_id`); a
     * message of this process has none until its handling reads it, which draws it then -- nobody
     * else sees it, and it is never sent again */
    uint8_t call_id[16];
    uint8_t has_call_id;
    /* its trace (call_context.h): `traceparent` '\n' `tracestate` (malloc'd; NULL for none), its
     * sender's under a span of its own */
    char* trace;
    /* its call id and its trace given to the CPU that runs it (kqvm_cpu_t.msg_call_id, msg_trace) */
    uint8_t context_given;

    struct kqvm_actor_message* next; /* intrusive singly-linked FIFO */
} kqvm_actor_message_t;

/* Why an actor is gone, as lang.actor.GoneReason numbers it: stopped (`stop()`,
 * lang.actor.stop, a supervised actor no longer restarted after a clean stop) or failed (an
 * unsupervised failure, a restart budget exhausted). */
#define KQVM_GONE_STOPPED 1u
#define KQVM_GONE_FAILED 2u
#define KQVM_GONE_LOST 5u      /* the node of a watched actor of another node was declared lost */

/* A watcher of an actor (lang.actor.watch), in the watched actor's list: who watches, under
 * which mark, and the function of its class's `gone`. */
typedef struct kqvm_watch_entry {
    uint64_t mark;
    uint64_t watcher_id;
    uint64_t gone_target;
    struct kqvm_watch_entry* next;
} kqvm_watch_entry_t;

/* A subscription to a signal (`subscribe`): the signal, by the type that declares it and its
 * rank there; the emitter, by its reference (`emitter`, `name` NULL) or by a name of the
 * program (`name`, the actor that holds it now or later). */
typedef struct kqvm_subscription {
    uint64_t subscriber;
    uint64_t subscriber_epoch;   /* the subscriber's epoch then: a later instance is not told */
    kqvm_type_id_t signal_type;
    uint32_t signal_rank;
    uint64_t emitter;
    char* name;
    uint32_t name_len;
} kqvm_subscription_t;

/* The registry's table of the marks not delivered yet: mark -> (watcher, watched). */
typedef struct kqvm_watch_mark {
    uint64_t mark;
    uint64_t watcher_id;
    uint64_t target_id;
    uint64_t gone_target;                /* a watch of an actor of another node (a proxy): the
                                          * watcher's `gone`, told from here; 0 otherwise */
} kqvm_watch_mark_t;

typedef enum {
    KQVM_ACTOR_RUNNABLE,
    KQVM_ACTOR_RESTARTING,
    KQVM_ACTOR_STOPPED
} kqvm_actor_state_t;

/* Forward declaration only -- kqvm_actor_registry_t (below) needs a
 * back-pointer to the concurrent scheduler dispatching it (vm/dev 15.9),
 * but kqvm_scheduler_t itself (further below in this same file) embeds a
 * pointer back to its registry, so neither struct can come fully first;
 * a plain pointer is all the registry side needs.
 */
struct kqvm_scheduler;

/* Same reasoning as struct kqvm_scheduler above -- kqvm_actor_registry_t
 * needs a back-pointer to its own timer manager (vm/dev 15.15), which
 * itself embeds a pointer back to the registry it fires into.
 */
struct kqvm_timer_manager;

/* How a parked actor's wait ended (kqvm_actor_t.wait_outcome, kqvm_actor_end_wait). */
typedef enum {
    KQVM_WAIT_NONE = 0,
    KQVM_WAIT_REPLY,          /* `value` goes to the register `dest_reg` */
    KQVM_WAIT_NATIVE_REPLY,   /* `value` and the OS error, for the native that waits */
    KQVM_WAIT_FAILED,         /* `value`: the callee's exception (cpu.pending_wait_failure) */
    KQVM_WAIT_TIMED_OUT
} kqvm_wait_outcome_kind_t;

typedef struct {
    kqvm_wait_outcome_kind_t kind;
    uint8_t dest_reg;
    int32_t os_error_kind;
    int32_t os_error_code;
    kqvm_val_t value;
} kqvm_wait_outcome_t;

typedef struct kqvm_actor {
    uint64_t id;
    kqvm_type_id_t class_type_id;
    kqvm_actor_state_t state;

    /* Private heap + stack (no heap is shared between actors, see the
     * top of this file). DATA/POOL/BSS stay empty on THIS kqvm_mem_t; process-wide
     * shared globals, when spawned with one, are reached through
     * kqvm_mem_ptr (memory.h's kqvm_globals_t), not stored here.
     */
    kqvm_mem_t mem;
    kqvm_cpu_t cpu;
    /* The frame-register VM running this actor's messages (src/core, vm.h).
     * The frame-shaped glue of
     * cpu.c (message frame, drive, resume, reply) branches to actor_glue.c on it. */
    struct kqvm_vm* vm;

    /* This actor's own state-object address on its own private heap
     * (mem, above) -- 0 until ACTOR_SPAWN's handler (cpu.c) allocates
     * it and installs its vtable; kqvm_actor_spawn itself doesn't touch
     * this (see actor.c's own comment: instance allocation is cpu.c's
     * job: the spawn opcode, not the registry, allocates the
     * instance). Needed later so
     * ACTOR_CALL/ACTOR_CALL_WAIT can resolve a virtual method through
     * this actor's own vtable pointer, the way method dispatch resolves
     * any `self`.
     */
    uint64_t instance_addr;

    /* Guards mailbox_head/tail/count ONLY -- a message can be posted
     * from any thread (whichever actor/root sent it) while it's popped
     * by whichever worker is currently running THIS actor (vm/dev 15.10's
     * concurrent scheduler). Deliberately a SEPARATE lock from the
     * scheduler's own run-queue mutex below (different concern, no
     * reason to serialize unrelated actors' mailbox traffic against
     * each other's scheduling decisions) -- never acquired while
     * holding a kqvm_scheduler_t's own mutex except in the one place
     * that must (the worker's post-message re-queue check, cpu.c),
     * which always acquires the scheduler's mutex FIRST -- see that
     * function's own comment for why this order is the one fixed rule
     * that keeps the two locks deadlock-free.
     *
     * Also guards `heap_released` below, and with it the heap's existence
     * for the threads that read another actor's heap (a caller resolving a
     * virtual method, the timer and signal threads): they hold it across
     * the read, and kqvm_actor_release_heap frees the heap under it.
     */
    pal_mutex_t* mailbox_mutex;
    kqvm_actor_message_t* mailbox_head;
    kqvm_actor_message_t* mailbox_tail;
    size_t mailbox_count;
    /* The bound of the class's descriptor (`[mailbox] limit`, 0: none), under mailbox_mutex:
     * `mailbox_counted` the messages of methods in the mailbox; `mailbox_dropped` those dropped
     * because it was full (refused calls without a reply, the oldest under "drop-oldest",
     * timers); the overflow queue holds the messages of senders waiting for room ("wait"),
     * admitted in order as the mailbox empties. */
    size_t mailbox_counted;
    uint64_t mailbox_dropped;
    /* The messages dropped because their deadline passed before they began (lang.actor's
     * `expired()`), under mailbox_mutex. */
    uint64_t mailbox_expired;
    kqvm_actor_message_t* overflow_head;
    kqvm_actor_message_t* overflow_tail;
    size_t overflow_count;
    /* The node's arrival policy (kqvm_actor_arrival_hold): while `arrival_held`, a message offered to
     * it is kept here, in order, out of its mailbox and of its bound, until released into it
     * (kqvm_actor_arrival_release). Under mailbox_mutex. */
    int arrival_held;
    kqvm_actor_message_t* held_head;
    kqvm_actor_message_t* held_tail;
    size_t held_count;

    /* Run-queue bookkeeping for the concurrent scheduler (vm/dev 15.10) --
     * protected by the OWNING kqvm_scheduler_t's own mutex, not
     * anything on this struct itself (an actor doesn't know which
     * scheduler dispatches it; nothing here needs to). `sched_queued`/
     * `sched_running` together enforce the scheduler's core invariant
     * (an actor runs on at most one worker at a time): both are false
     * for an idle actor, `sched_queued` while sitting in the run-queue
     * awaiting a worker, `sched_running` while a worker is inside
     * kqvm_actor_run_one_message for it -- never both, never neither
     * while there's outstanding work. `sched_next` is the run-queue's
     * own intrusive singly-linked-list pointer, the same FIFO shape
     * the mailbox itself already uses.
     */
    int sched_queued;
    int sched_running;
    struct kqvm_actor* sched_next;

    /* `self.stop()` (the ACTOR_STOP native). 0: not asked. 1: asked, the
     * handler that asked is still running. 2: stopping -- its timers are
     * cancelled, `onStop` is queued (at `stop_target`) and every other
     * message is failed instead of run. 3: `onStop` is running; the actor
     * is KQVM_ACTOR_STOPPED once it returns. Written by the actor's own
     * thread only. */
    int stop_requested;
    uint64_t stop_target;
    /* lang.actor.stop from another actor: 1 from the request until the message it interrupted
     * (running, or waiting) is abandoned -- under the dispatch scheduler's lock */
    int stop_interrupted;
    /* lang.actor.stop asked (once): such an actor is never restarted, whatever its policy */
    int stop_marked;

    /* Set true instead of being re-queued (kqvm_scheduler_worker_main,
     * cpu.c) when this actor's own message handler yields on its own
     * ACTOR_CALL_WAIT/FUTURE_WAIT (vm/dev 15.9) -- parked, not idle:
     * kqvm_scheduler_schedule/kqvm_scheduler_enqueue_locked must refuse to
     * enqueue a blocked actor even if unrelated fresh mail arrives for
     * it meanwhile (that mail just waits in its mailbox; the normal
     * post-message "more mail?" requeue check already handles it once
     * this actor is actually running again). Cleared only by
     * kqvm_scheduler_wake, called from whichever thread resolves (or
     * fails) the correlation this actor is blocked on -- see
     * kqvm_actor_registry_complete_reply (actor.c).
     */
    int sched_blocked;

    /* Set true by kqvm_scheduler_wake (paired with clearing sched_blocked
     * above) to tell the worker that eventually dequeues this actor to
     * call kqvm_actor_resume_message (continue the SAME in-flight message
     * from exactly where it yielded) instead of kqvm_actor_mailbox_pop +
     * kqvm_actor_run_one_message (start a fresh one) -- cleared by that
     * worker the moment it dequeues this actor, before running anything,
     * so it reflects "what to do next", never "what just happened".
     */
    int sched_resume_pending;

    /* The wait a wake that names its wait (kqvm_scheduler_wake_wait) asked to end while the
     * actor ran: 0 for none, else that wait's correlation (of several asked, the one the actor
     * may still be in). Its worker compares it with `wait_wake_id` as it files the actor: the
     * same wait, and the actor is queued for its resume in place of parked; another -- a wait
     * that ended since --, and the wake is dropped. `sched_timeout_asked_id` is the same for
     * the end of a wait by its deadline (kqvm_actor_end_wait_timed_out), which the worker then
     * posts in `wait_outcome`. Under the dispatch scheduler's lock.
     */
    uint64_t sched_wake_asked_id;
    uint64_t sched_timeout_asked_id;

    /* How the wait of this parked actor ended, posted by the thread that ended it (a reply, a
     * failure, a time limit: kqvm_actor_end_wait) under the dispatching scheduler's mutex, and
     * written into its CPU by the worker that takes it for its resume. No other thread writes the
     * CPU of an actor for a wait: its holder (kqvm_scheduler_hold_waiting) reads it meanwhile. */
    kqvm_wait_outcome_t wait_outcome;

    /* A group restart (one-for-all, rest-for-one) that found this actor busy
     * -- running, queued or waiting at a `=>` -- and could not claim it: its
     * worker restarts it once the message in hand is done, so no member of
     * the group is left unrestarted. Under the dispatching scheduler's mutex, as the
     * fields above. Cleared by any restart. */
    int restart_pending;
    char restart_pending_reason[128];
    uint32_t restart_pending_reason_len;

    /* A deferred restart of the actor whose message crashed: set while that
     * message's worker has not yet left the actor; the restart scheduler
     * waits for it before rebuilding the instance, or both threads would
     * touch the actor's CPU and heap at once. Under the scheduler's mutex. */
    int restart_waits_worker;

    /* The CURRENTLY in-flight message's own reply obligations (part
     * vm/dev 15.9) -- mirrors kqvm_actor_run_one_message's old purely-local
     * `expects_reply`/`return_type`/`reply_slot_addr`/`msg->correlation_id`,
     * moved onto the actor itself because a yield/resume round-trip
     * returns all the way out to the scheduler's own worker loop between
     * kqvm_actor_begin_message and whatever later kqvm_actor_resume_message
     * call finally reaches the sentinel return -- plain C locals in a
     * function that already returned don't survive that gap, but this
     * actor (parked, untouched by anyone else while sched_blocked) does.
     * Meaningless whenever this actor has no in-flight message (idle, or
     * mid-message but not yet at a point that matters) -- always
     * (re)written by kqvm_actor_begin_message before being read.
     */
    int msg_expects_reply;
    kqvm_type_id_t msg_return_type;
    size_t msg_reply_slot_addr;
    uint64_t msg_correlation_id;
    /* the in-flight message came from another node: its link and its caller's correlation there,
     * where its reply goes (remote.h); 0 for a message of this process */
    uint64_t msg_remote_link;
    uint64_t msg_remote_correlation;
    /* the wait chain of the in-flight message from another node, as it came (malloc'd; NULL for
     * none): set and read under the lock of rt_remote.c (kqvm_remote_set_chain) */
    char* msg_chain;
    /* the caller of the in-flight message (lang.actor.call_origin): its sender (KQVM_ACTOR_NO_SENDER
     * for the runtime), and the text a call from another node came with, which its message gave
     * (malloc'd, owned here; NULL for a message of this process); a hook's message keeps those of the
     * message it runs within */
    uint64_t msg_caller_sender;
    char* msg_caller;
    /* the in-flight message is a signal): the type that declares it and its rank (what the
     * debugger names); written with msg_expects_reply */
    int msg_is_signal;
    kqvm_type_id_t msg_signal_type;
    uint32_t msg_signal_rank;
    /* The in-flight message, for onBeforeMessage/onAfterMessage (spec 11.6 rule 1):
     * whether it is a lifecycle message (the hooks wrap application
     * traffic only) and its handler's compiled name, the `method` the hooks
     * receive: an RTTI string index (UINT32_MAX when unknown) in `msg_fn_names`,
     * the strings of the module the handler belongs to (NULL: the program's). Set
     * by the frame setup, read when the message ends, which may be after a yield. */
    int msg_is_lifecycle;
    uint32_t msg_fn_name_idx;
    const struct kqvm_rtti_table* msg_fn_names;
    /* `onTimer` and `on_os_signal`, for an actor the frame-register VM runs: found once, when it
     * is made and before any other thread sees it (kqvm_vm_actor_spawn_with). The timer and signal
     * threads read these, never the actor's VM, whose method tables its own thread grows and
     * reallocates. KQVM_ACTOR_NO_HOOK when the class has none. */
    uint64_t timer_target;
    uint64_t os_signal_target;
    /* The last image the runtime gave it (`serialize.image_checkpoint`): a restart in place makes
     * its state again from it rather than from its constructor; NULL: none. Owned, under
     * mailbox_mutex. */
    uint8_t* checkpoint;
    size_t checkpoint_len;
    /* The epoch of its instance: 1 at its birth, the next at each restart in place (or the one
     * kqvm_actor_epoch_hook gives), before the fresh instance's first message. What the abandoned
     * instance armed or subscribed to does not reach the fresh one. */
    uint64_t epoch;
    /* When it last began a message, on kqvm_clock_monotonic_ns (0: never): the least recently
     * served is the first a node puts to sleep. Written by the worker that runs it, read by the
     * administration, both relaxed. */
    uint64_t last_served_ns;
    /* The time its worker spent running its messages, and how many it ended: their mean is the
     * time of a handling, which a refusal for a full mailbox advises to wait times the queue
     * (kqvm_actor_advised_delay_ms). Written by the worker that runs it, read by a link's reader,
     * both relaxed. */
    uint64_t busy_ns;
    uint64_t busy_messages;
    /* The start of the message the watchdog already flagged (cpu.message_started_ns), so that one
     * message is flagged once; the watchdog's alone. */
    uint64_t deadline_flagged_ns;
    /* The message hooks' targets, resolved once at the actor's first use of one
     * (KQVM_ACTOR_NO_HOOK when the class does not override the hook: the
     * empty body of root's Actor is never called, so an actor that overrides
     * nothing pays one resolution and nothing per message). A kqvm function
     * index, or a code offset on the runtime's vtable path. */
    int hooks_resolved;
    uint64_t hook_before;
    uint64_t hook_after;
    /* onBeforeAwait's target; `in_before_await` while it runs, so that an `await` of its own
     * does not call it again. */
    uint64_t hook_before_await;
    int in_before_await;
    /* onFailure's target, resolved with the others: a failed message of a class that does not
     * override it costs no lookup and no string. */
    uint64_t hook_failure;
    /* A hook of the in-flight message (onBeforeMessage, onError, onFailure, onAfterMessage) that
     * waits on an `await`: the message waits with it, and nothing of the mailbox runs meanwhile.
     * `step` is what the message does once the hook ends (KQVM_HOOK_STEP_*, 0: no hook waits);
     * the rest is the message's own state the hook's frame stands in for, given back then, and
     * the roots the hook's run holds (-1: none). */
    struct {
        uint8_t step;
        uint8_t handler_done;   /* onBeforeMessage: the message ended before its handler (refused) */
        int name_slot;
        int exc_slot;
        kqvm_status_t status;
        uint8_t fault_opcode;
        uint64_t sender;
        uint64_t exc;
        int expects_reply;
        int is_signal;
        kqvm_type_id_t signal_type;
        uint32_t signal_rank;
        kqvm_type_id_t return_type;
        size_t reply_slot_addr;
        uint64_t correlation_id;
        uint64_t remote_link;
        uint64_t remote_correlation;
        int is_lifecycle;
        uint32_t fn_name_idx;
        const kqvm_rtti_table_t* fn_names;
    } hook_wait;
    /* What the end of the in-flight message prepared before its hooks run, kept here so that a
     * hook that waits finds it again: the failure a caller gets, the reply (a transfer), the
     * frame of a reply to another node and its link, the caller held for its reply, and the
     * step the end goes on from (KQVM_END_*, rt_admin.c). */
    struct {
        uint8_t step;
        uint8_t remote;
        kqvm_value_transfer_t* failure;
        kqvm_val_t reply;
        uint8_t* remote_frame;
        size_t remote_len;
        uint64_t remote_link;
        struct kqvm_actor* held;              /* a caller held while its reply is copied into its heap */
        struct kqvm_scheduler* held_sched;
    } msg_end;

    /* NULL (the common case): this actor's messages dispatch on the
     * registry's own DEFAULT scheduler (`reg->scheduler`) -- ordinary
     * ACTOR_SPAWN. Non-NULL: set once, right after spawn, by
     * ACTOR_SPAWN_POOL's handler (cpu.c, vm/dev 15.6) to a named pool
     * obtained from kqvm_actor_registry_get_or_create_pool -- every
     * mailbox post/schedule/wake for THIS actor targets that pool's own
     * run-queue and workers instead, isolating it from the default
     * pool's traffic (pools are looked up by name). Fixed for
     * this actor's whole lifetime -- the pool name is part of the
     * spawn -- nothing ever reassigns it after spawn.
     */
    struct kqvm_scheduler* pool;

    /* Resumable state for a WORKER-dispatched actor's own actor_await_all/
     * any native call (CALN_IMM, part CALN) to survive a yield: kqvm_cpu_run
     * resumes CALN_IMM by simply re-fetching it from scratch (`cpu->pc`
     * rolled back to `cpu->cur_instr_pc` at yield time -- TARGET(CALN_IMM)'s
     * own comment, cpu.c), so the native handler needs its OWN way to tell
     * "fresh call" from "resuming, don't re-read my stack arguments" --
     * `await_active` is exactly that, checked/cleared by the native itself,
     * never by the generic yield/resume machinery (unlike `has_pending_wait`
     * above, cleared by kqvm_actor_registry_complete_reply BEFORE the resume
     * that would need to see it). Meaningless (and untouched) whenever no
     * actor_await_* native has ever yielded on this actor; always freed the
     * moment the whole native call finishes, one way or another (result or
     * fault).
     */
    int await_active;
    /* The correlation of the wait the actor last yielded on, by which lang.actor.stop ends it: the reply's, the
     * blocking job's, or the deadline gate's of a `_timeout` await. Written by the actor's own
     * thread as it yields (kqvm_cpu_request_yield), with no lock: any other thread reads it only
     * once it has seen `sched_blocked` under the dispatch scheduler's lock, which the worker sets
     * after it (kqvm_scheduler_park_locked). The other fields that describe a wait
     * (`cpu.has_pending_wait`, `cpu.pending_wait_correlation_id`, `await_active`) are never read
     * by another thread while the actor runs. */
    uint64_t wait_wake_id;
    uint32_t await_native_id; /* sanity check: which native owns this state */
    /* awaitAll: a future of the batch failed. The batch still waits for every
     * future, then raises the FIRST failure in list order (`await_failure`,
     * a kqvm_value_transfer_t* in `.as.u64`, possibly 0), whatever order
     * the failures happened in. */
    int await_failed;
    kqvm_val_t await_failure;

    /* awaitAll only (awaitAny waits on a single correlation, delivered
     * straight through `cpu.pending_wait_native_value` with no array/index
     * bookkeeping needed) -- `await_correlation_ids`/`await_results` are
     * OWNED (malloc'd once at call start, freed on completion), parallel
     * arrays; `await_next_index` is the first NOT-yet-resolved one.
     */
    uint64_t* await_correlation_ids;
    uint32_t await_count;
    uint32_t await_next_index;
    kqvm_val_t* await_results;
    kqvm_type_id_t await_result_array_type; /* the concrete array<T> type id to build (awaitAll) */
    size_t await_reply_delta;              /* where on the stack the final result belongs (both natives) */

    /* _timeout variants only (awaitAll/awaitAny with a timeout): a SHARED
     * deadline computed once, at first entry, and never recomputed across
     * a re-yield -- `await_deadline_ns` is meaningless unless `await_active`
     * is set for one of the _timeout native ids. Racing the deadline
     * against the REAL future correlation(s) being awaited doesn't work
     * for awaitAll (a single armed-once timer would need to target
     * WHICHEVER correlation is currently blocking, but that shifts as
     * earlier futures resolve, and a stale timer aimed at an already-
     * consumed correlation would silently never fire for a later one) --
     * so `await_gate_correlation_id` is instead a PRIVATE, dedicated
     * correlation, freshly minted (kqvm_actor_registry_new_correlation_id)
     * the first time this await actually has to block, registered
     * (kqvm_actor_registry_register_native_waiter) purely so
     * `kqvm_actor_registry_timeout_waiter` has a `reg->mutex`-guarded
     * entry to atomically race against -- nothing ever resolves it
     * normally. `await_timer_armed` guards against mining/arming a
     * SECOND one on a spurious re-yield (woken because some OTHER,
     * unrelated correlation resolved and this actor was on the
     * registry's own peek-waiter broadcast list): the same gate stays
     * armed across every such re-yield until the whole await ends one
     * way or another. It is NOT left to fire into the void on success --
     * the native explicitly calls `kqvm_actor_registry_timeout_waiter`
     * one last time (ignoring the result) before clearing `await_active`,
     * removing the gate from `pending_replies` right then. Skipping that
     * cleanup would let a long-delay gate fire an arbitrary amount of
     * time later, once this actor is doing something completely
     * unrelated (possibly genuinely blocked on a DIFFERENT wait) --
     * `kqvm_scheduler_wake`'s own `sched_resume_pending` flag has no way
     * to tell "stray" from "real" apart, so a late, un-cleaned-up gate
     * firing could wake the wrong wait. Explicit cleanup on every exit
     * path (success, fault, or the timeout itself) closes that instead.
     */
    uint64_t await_deadline_ns;
    uint64_t await_gate_correlation_id;
    int await_timer_armed;

    /* Supervision (vm/dev 16.2): the strategy (one-for-one, or the
     * group strategies `one-for-all`/`rest-for-one` with a SHARED
     * per-class budget) and its limits, read from the class's `.actor`
     * file; set at spawn before any crash can occur (actor_glue.c),
     * NOT owned by this actor (same "caller-owned,
     * NULL by default" contract as `pool`, above) -- the registry
     * shares one instance across every actor of the
     * same class, so an actor freeing its own would be wrong. NULL
     * (no configuration) means no supervision:
     * a FAULTED fire-and-forget crash just stays FAULTED forever.
     */
    struct kqvm_supervision_config* supervision;

    /* Sliding-window restart-attempt timestamps (`pal_time_monotonic_ns()`),
     * pruned to `supervision->within_ns` on every crash before deciding
     * whether the budget still allows another restart -- the
     * ONE_FOR_ONE strategy's PER-ACTOR budget
     * (kqvm_actor_supervise_crash; group strategies use the class-wide
     * `group_restart_times` instead). Owned (freed by kqvm_actor_destroy); meaningless
     * (and untouched) whenever `supervision` is NULL.
     */
    uint64_t* restart_times;
    size_t restart_time_count;
    size_t restart_time_capacity;

    /* This actor's own spawn-time `init(...)` arguments, retained for
     * its WHOLE lifetime (unlike every other kqvm_actor_capture_args
     * caller, which captures-and-discards) so a restart can replay the
     * exact same call with the exact same arguments.
     * Owned (freed by kqvm_actor_destroy); NULL/0 for a class whose
     * `init` takes no explicit arguments, same array either way
     * regardless of whether this actor ever ends up supervised.
     */
    kqvm_val_t* init_args;
    uint32_t init_arg_count;

    /* 1 once kqvm_actor_release_heap gave back this stopped actor's heap and
     * stack, so a stopped actor's touched pages do not stay resident to the
     * end of the program. The actor itself stays in the
     * registry -- its id, state and mailbox still answer every message with a
     * failure -- so no pointer to it ever dangles; only `mem` is gone (zeroed,
     * so a stray access faults at once instead of reading a freed heap).
     * Guarded by mailbox_mutex. */
    int heap_released;
    /* What this actor's arena counts in the process's address budget (actor.c, T566: Linux
     * with a small address space only, else 0), given back with its heap. */
    size_t arena_bytes;
    /* Its heap's statistics as kqvm_actor_release_heap found them, before `mem` was zeroed:
     * the program's metrics still count its collections. Guarded by mailbox_mutex. */
    kqvm_gc_stats_t released_stats;

    /* Watching (lang.actor.watch), all under mailbox_mutex, never with another actor's lock:
     * - `watchers`: who watches this actor, detached and told once it is gone;
     * - `watch_marks`: the marks this actor watches with and was not told of yet -- a `gone`
     *   whose mark is no longer here (unwatch took it) is dropped when it would run;
     * - `gone_reason`: KQVM_GONE_* once this actor is gone, 0 before. */
    kqvm_watch_entry_t* watchers;
    uint64_t* watch_marks;
    uint32_t watch_mark_count;
    uint32_t watch_mark_capacity;
    uint8_t gone_reason;
} kqvm_actor_t;

/* Restart fans out to the WHOLE class, not just the crashed actor
 * (vm/dev 16.5) -- `kqvm_supervision_config_t.strategy`, below:
 *  - ONE_FOR_ONE: only the actor that crashed restarts. Its own
 *    PER-ACTOR budget (`kqvm_actor_t.restart_times`) applies.
 *  - ONE_FOR_ALL: every LIVE (non-`KQVM_ACTOR_STOPPED`) actor sharing
 *    the crashed one's `class_type_id` restarts, itself included.
 *  - REST_FOR_ONE: same as ONE_FOR_ALL, but only actors spawned AT OR
 *    AFTER the crashed one (`id >= the crashed actor's own id` --
 *    ids are minted in strictly increasing spawn order, standing in
 *    for "started after it": no separate start order is kept, the
 *    id comparison is the whole filter).
 * Both group strategies share ONE budget across the WHOLE class
 * (`group_restart_times`, below), never each sibling's own.
 */
typedef enum kqvm_supervision_strategy {
    KQVM_SUPERVISION_ONE_FOR_ONE,
    KQVM_SUPERVISION_ONE_FOR_ALL,
    KQVM_SUPERVISION_REST_FOR_ONE
} kqvm_supervision_strategy_t;

/* One actor CLASS's supervision policy -- the C99 form of a parsed
 * `.actor` TOML file's own `[supervision]`/`[restart]` sections, filled
 * by the loader (actor_config.c) or directly by a test; whoever fills it
 * points every actor of one class's own `kqvm_actor_t.supervision` at
 * the SAME instance. Deliberately NOT owned by any one actor (see that
 * field's own doc comment) -- exactly this sharing is what makes a
 * GROUP strategy's own budget (`group_restart_times`, below) naturally
 * per-CLASS just by living here instead of on any one actor: config
 * is resolved per CLASS (not per instance), so no separate
 * per-`type_id`-keyed budget table is needed
 * -- one config instance already IS one class's own key.
 *
 * Backoff fields (`backoff`/`initial_delay`/`max_delay`, read from
 * the `.actor` file) are its `[restart]` TOML fields one for one --
 * `backoff = NONE` (the default, the TOML value "none")
 * always completes inline with zero delay, the restart running in the
 * crash path itself; `LINEAR`/`EXPONENTIAL` need `reg->restarts` wired (NULL is
 * treated exactly like `NONE` -- no configured dependency, no delay,
 * same "fall back to the existing behavior" convention `timers`/
 * `scheduler` above already use elsewhere on this struct's own owning
 * registry).
 */
typedef enum kqvm_supervision_backoff {
    KQVM_SUPERVISION_BACKOFF_NONE,
    KQVM_SUPERVISION_BACKOFF_LINEAR,
    KQVM_SUPERVISION_BACKOFF_EXPONENTIAL
} kqvm_supervision_backoff_t;

/* `[restart].policy`, systemd's `Restart=` transposed (guide 44.1). A failure
 * is a message that throws or faults while nobody waits for its reply; a
 * caller that waits gets the exception instead, and the actor goes on.
 * ON_FAILURE (the default: what a supervised actor always did) restarts
 * after a failure; ALWAYS after `self.stop()` too; NEVER after neither --
 * a failure ends the actor as if unsupervised. An admin stop or the end of
 * the program never restarts. */
typedef enum kqvm_restart_policy {
    KQVM_RESTART_ON_FAILURE = 0,
    KQVM_RESTART_ALWAYS,
    KQVM_RESTART_NEVER
} kqvm_restart_policy_t;

/* `[mailbox] when_full`: what a message that finds the mailbox full meets. */
typedef enum {
    KQVM_MAILBOX_REJECT = 0,   /* refused when it is sent (the default) */
    KQVM_MAILBOX_WAIT,         /* its sender waits for room, within its call time limit */
    KQVM_MAILBOX_DROP_OLDEST   /* the oldest waiting message of a method gives it its place */
} kqvm_mailbox_full_t;

typedef struct kqvm_supervision_config {
    kqvm_supervision_strategy_t strategy;
    int max_restarts;      /* default 3; <= 0 treated as 1, i.e. max(1, max_restarts) */
    uint64_t within_ns;     /* sliding-window width; default 60s */

    /* [restart] backoff (vm/dev 16.6) -- `initial_delay_ms` is the base
     * delay ("none": unused), `max_delay_ms` caps LINEAR/EXPONENTIAL
     * growth (0 = uncapped: unconfigured
     * means no cap, not cap-at-zero; see kqvm_supervision_backoff_delay_ms,
     * rt_actors.c).
     */
    kqvm_supervision_backoff_t backoff;
    kqvm_restart_policy_t restart_policy;
    uint32_t initial_delay_ms;
    uint32_t max_delay_ms;

    /* `[actor].call_wait_timeout`: how long a `=>` to this class waits for
     * its reply before throwing ActorException; 0 = runtime.toml's
     * `[runtime].call_wait_timeout`, itself 0 = no limit. */
    uint32_t call_wait_timeout_ms;

    /* `[actor].pool`: the worker pool of the actors of this class when the
     * spawn names none (`spawn<T>(pool: ...)` wins); "" = the default pool. */
    char pool[65];

    /* `[mailbox] limit` (0: no bound) and `when_full`. */
    uint32_t mailbox_limit;
    kqvm_mailbox_full_t when_full;
    /* `[mailbox] expired = "drop"`: a message of this process whose deadline passed before it began
     * does not run (kqvm_actor_message_t.expire_ns takes its deadline); "run", 0, the default: it runs
     * with no time left, past the `within` of a caller that gave up. */
    uint8_t expired_drop;

    /* `[stream] credits` (0: KQVM_STREAM_CREDITS_DEFAULT) and `when_full` ("wait", the producer
     * waits for room; "drop-oldest"): the streams its methods give (`yield`). */
    uint32_t stream_credits;
    int stream_drop_oldest;

    /* `[actor] heap_size` and `stack_size`, in bytes: the heap and the stack of each actor of the
     * class; 0, the creator's. */
    size_t heap_size;
    size_t stack_size;

    /* GROUP strategies only (ONE_FOR_ALL/REST_FOR_ONE) -- meaningless,
     * untouched for ONE_FOR_ONE, which uses each actor's OWN
     * `kqvm_actor_t.restart_times` instead. Guarded by the registry's
     * own `group_supervision_mutex` (actor.h), NOT any lock on this
     * struct itself -- a config instance carries no lock of its own,
     * matching its own "just data, caller decides sharing/lifetime"
     * contract. Owned by whoever owns this config (freed alongside it,
     * if ever) -- an actor never touches it directly.
     */
    uint64_t* group_restart_times;
    size_t group_restart_time_count;
    size_t group_restart_time_capacity;
} kqvm_supervision_config_t;

/* Growable registry of spawned actors, indexed by id. Backed by an
 * array of POINTERS (never an array of kqvm_actor_t by value) so a
 * previously-returned kqvm_actor_t* stays valid across a later spawn
 * that grows the registry -- kqvm_cpu_t/kqvm_mem_t hold raw pointers into
 * their own buffers, which a realloc-driven struct move would silently
 * invalidate.
 */
/* One in-flight reply-expecting call (ACTOR_CALL_WAIT/ACTOR_CALL_ASYNC):
 * pre-registered UNRESOLVED the moment its correlation_id is
 * minted (before the request message is even posted), then filled in
 * by the scheduler once the target's handler finishes running and
 * removed once its owner (ACTOR_CALL_WAIT's own handler, or later a
 * FUTURE_WAIT once that's wired) takes it. `value` is meaningless while
 * `resolved` is 0.
 */
typedef struct kqvm_actor_pending_reply {
    uint64_t correlation_id;
    int resolved;
    kqvm_val_t value;
    /* The cause a blocking native's work left (pal.h's PAL_OSERR_*, the system's code),
     * handed to the waiting CPU with `value` (cpu->os_error_kind, os_error_code). */
    int32_t os_error_kind;
    int32_t os_error_code;

    /* `resolved` reached 1 because the target FAULTED before ever
     * writing a real reply (vm/dev 15.9's kqvm_actor_registry_fail_reply)
     * -- `value` is meaningless when this is set. take_reply (the old
     * poll-based consumer, still used by kqvm_actor_scheduler_run_until)
     * deliberately treats a faulted entry as still-unresolved (see that
     * function's own comment) so its existing "no progress anywhere ->
     * fault" detection keeps working completely unchanged; only the
     * worker-waiter and root-blocking-wait consumers ever
     * look at this flag.
     */
    int faulted;

    /* Set by awaitAny on the futures of its array it does not await (spec
     * 11.4 rule 4: their results are dropped): a failure one of them keeps is
     * not reported at the end of the program as an unobserved failure. */
    int abandoned;

    /* Set by the future's `cancel()` before the reply came (kqvm_actor_registry_cancel_reply): its
     * `await` raises CancelledException rather than waiting for a reply. */
    int cancelled;

    /* Non-NULL: a worker-dispatched actor yielded on ACTOR_CALL_WAIT/
     * FUTURE_WAIT waiting for THIS correlation (kqvm_actor_registry_
     * register_waiter) -- the entry belongs to it now, and whichever
     * thread resolves or fails this correlation next
     * (kqvm_actor_registry_complete_reply) delivers straight to
     * `waiter`'s own `pending_wait_dest_reg` and wakes it, instead of
     * leaving the entry sitting here for a poller (take_reply) to find
     * -- a registered waiter and a poller never observe the same entry,
     * see register_waiter's own doc comment for why.
     */
    struct kqvm_actor* waiter;
    uint8_t waiter_dest_reg;

    /* Set by kqvm_actor_registry_register_native_waiter (part CALN) instead
     * of kqvm_actor_registry_register_waiter: `waiter` is a NATIVE call
     * (actor_await_all/any, cpu.c), not an ACTOR_CALL_WAIT/FUTURE_WAIT
     * opcode -- kqvm_actor_registry_complete_reply delivers to `waiter->cpu.
     * pending_wait_native_value` instead of `waiter->cpu.r[waiter_dest_reg]`
     * (`waiter_dest_reg` is meaningless when this is set), since a native
     * reads/writes only via the stack, never a bytecode register that some
     * OTHER live computation across the call might still need.
     */
    int waiter_is_native;

    /* The actor that answers this correlation (ACTOR_CALL_WAIT/_ASYNC's
     * target), 0 when none does (an await gate); and the actor that waits
     * for it, recorded by kqvm_actor_registry_begin_wait BEFORE the request
     * is posted, so that the callee's own `=>` already sees the edge. Read
     * to follow a chain of waits. */
    uint64_t target_actor_id;
    uint64_t wait_actor_id;
    int has_wait_actor;

    /* A reply call (`async a.m(x) replyto self.k`, kqvm_actor_registry_set_reply_to): when the
     * reply comes, it stays here, resolved, and a message to `reply_method_id` of
     * `reply_actor_id` carries this correlation as a future, which the method awaits at
     * once. 0 when nothing is routed. */
    int has_reply_to;
    uint64_t reply_actor_id;
    uint64_t reply_method_id;
    /* With `within`: the ActorTimeoutException the method receives if no reply comes in time,
     * captured when the call was made (a transfer, 0 for none); freed once the reply comes. */
    uint64_t reply_timeout;
    /* The call opened a stream (`stream<T>`, kqvm_actor_stream_next / _yield): its end goes to
     * the stream, not to a reply someone takes. */
    int is_stream;
    /* The CPU that waits for the reply in place (the root's blocking wait), noted as it begins
     * waiting (kqvm_actor_registry_note_wait_cpu), NULL otherwise; and whether the callee is
     * copying the reply into that CPU's heap right now (kqvm_actor_registry_begin_fill): the wait
     * does not end at its time limit meanwhile -- the reply follows at once. */
    struct kqvm_cpu* wait_cpu;
    int filling;
} kqvm_actor_pending_reply_t;

/* One of those any reply wakes (kqvm_actor_registry_t.peek_waiters): the actor, and the
 * correlation of the wait it yielded on -- the wake ends that wait and no other. */
typedef struct kqvm_peek_waiter {
    struct kqvm_actor* actor;
    uint64_t wake_id;
} kqvm_peek_waiter_t;

/* A stream (`stream<T>`): the values an actor method gives with `yield` (SYIELD) to the reader
 * of the call's correlation, which takes them in order (SNEXT). At most `credits` wait here; past
 * them the producer waits for room, or the oldest is dropped (`drop_oldest`). Every wait of
 * either side is a correlation of its own, so that it waits as a future does. Under the
 * registry's `stream_mutex`, taken before its `mutex`, never inside it. */
#define KQVM_STREAM_CREDITS_DEFAULT 16u
/* A stream's call, made but not sent: a stream is cold, its method runs from its first read. Its
 * arguments in transit (taken when the call was made), its call context and cancel token. */
struct kqvm_call_context;
struct kqvm_cancel_token;
typedef struct kqvm_actor_held_call {
    uint64_t target_id;
    uint64_t method;
    kqvm_val_t* vals;
    uint32_t n;
    struct kqvm_call_context* ctx;
    struct kqvm_cancel_token* token;
} kqvm_actor_held_call_t;
typedef struct kqvm_actor_stream {
    uint64_t correlation;                /* the call's: the reader's handle */
    kqvm_val_t* values;                   /* a ring of `cap` values in transit, `count` from `head` */
    size_t head;
    size_t count;
    size_t cap;
    uint32_t credits;
    int drop_oldest;
    uint64_t reader_wait;                /* the reader's wait for a value, 0 for none */
    int reader_wait_filled;              /* a value or the end went to it already */
    uint64_t producer_wait;              /* the producer's wait for room, 0 for none */
    int done;                            /* the method returned (1) or failed (2) */
    kqvm_val_t failure;                   /* when it failed: the exception in transit, for the reader */
    int cancelled;                       /* the reader cancelled it: the producer's next yield raises */
    kqvm_actor_held_call_t held;          /* the call, held until the first read (`held.target_id` 0: sent) */
    struct kqvm_actor_stream* next;
} kqvm_actor_stream_t;

/* A reference to an actor of another process (Actor Mesh 3.4): what the program holds is an id
 * with KQVM_ACTOR_REMOTE_BIT, which no local actor has, naming one of these. Looked up only when
 * no local actor has the id, so that a call between actors of one process pays nothing for them
 * (3.4 r. 4). One per identity and epoch. Under the registry's `proxy_mutex`. */
typedef struct kqvm_actor_proxy {
    uint64_t id;                         /* with KQVM_ACTOR_REMOTE_BIT */
    char* url;                           /* the actor's identity, its absolute URL (3.1 r. 8) */
    uint64_t epoch;                      /* the epoch of the identity it designates (3.1 r. 15 ter) */
    char* contract;                      /* the canonical name of the class or actor interface it is held by */
    uint64_t link;                       /* the link to the actor's node (link.h); 0 while there is none */
    uint64_t dropped;                    /* calls without a reply that could not leave, counted */
    char* lost_detail;                   /* its node declared lost: the `detail` a watch of it is told
                                          * (malloc'd); NULL while it is not */
    char* unreachable_class;             /* the class a call raises when the actor cannot be reached, by
                                          * its mangled name (malloc'd): the first one a library gave
                                          * (net.link.remote_raising); NULL, ActorUnreachableException */
    uint64_t holder;                     /* the actor told when a call through it is held instead of
                                          * refused (net.link's Holder.hold); 0: its calls are not held */
    struct kqvm_actor_proxy* next;
} kqvm_actor_proxy_t;

/* One lazily-created named worker pool (vm/dev 15.6) -- an isolated
 * kqvm_scheduler_t, own run-queue and own workers, distinct from the
 * registry's default scheduler. `name` is a heap copy (NOT NUL-
 * terminated assumed; `name_len` is authoritative, matching every
 * other string-from-the-program-pool value in this codebase) so
 * lookups never depend on the pool-name string's own address/lifetime
 * in the program's constant pool.
 */
typedef struct kqvm_actor_named_pool {
    char* name;
    size_t name_len;
    struct kqvm_scheduler* sched;
    /* 0 for the DEFAULT pool, whose scheduler is main()'s own stack object
     * rather than one this table allocated -- registry destroy must shut it
     * down but must not free it. Every pool created on demand owns its
     * scheduler and sets this. */
    int owns_sched;
} kqvm_actor_named_pool_t;

typedef struct kqvm_actor_registry {
    /* Guards EVERY field below -- spawning, lookup, destroy, and the
     * pending-reply table are all reachable concurrently once actors
     * run on real worker threads (vm/dev 15.10): one actor's handler can
     * ACTOR_SPAWN while another's does ACTOR_CALL_WAIT, both touching
     * this same registry from different threads. A single coarse lock
     * for the whole registry, not fine-grained per-field locking --
     * correctness first, the same call this file's mailbox_mutex
     * above already makes (a per-actor lock, not per-field), and the
     * same call the shared-globals mutex (vm/dev 15.9;
     * `kqvm_globals_t.mutex`, memory.h) makes for its whole region.
     * NULL-safe to lock/unlock even when nothing else in the program
     * ever contends for it (a single-threaded caller pays an
     * uncontended lock/unlock, not a correctness or ordering change).
     */
    pal_mutex_t* mutex;

    kqvm_actor_t** actors;
    size_t count;
    size_t capacity;
    uint64_t next_id; /* starts at KQVM_ACTOR_ROOT_ID + 1: id 0 is reserved for root */

    /* The root's waits for a reply (the only waits that block a thread) run this when they wake,
     * the registry's lock released, while `wait_collect_wanted` says so: a release cycle of the
     * frozen region waits for the root's full collection (rt_frozen.c). NULL: nothing. */
    int (*wait_collect_wanted)(void* arg);
    void (*wait_collect)(void* arg);
    void* wait_collect_arg;

    kqvm_actor_pending_reply_t* pending_replies;
    size_t pending_reply_count;
    size_t pending_reply_capacity;
    uint64_t next_correlation_id; /* starts at 1: 0 stays free as an "unused/no correlation" sentinel, matching correlation_id's 0 default on a fire-and-forget message */

    /* NULL unless kqvm_scheduler_init was called on a kqvm_scheduler_t
     * dispatching THIS registry (set there, cleared back by
     * kqvm_scheduler_destroy) -- the single switch every ACTOR_CALL_WAIT/
     * FUTURE_WAIT/ACTOR_SPAWN/ACTOR_CALL handler (cpu.c) checks to
     * decide "is a real concurrent scheduler active for this program at
     * all". NULL is the ordinary, unconfigured state every existing
     * test and the still-single-threaded kqvm_actor_scheduler_run path
     * are in -- completely unaffected by vm/dev 15.9's new worker-yield/
     * root-blocking-wait mechanism, which only ever activates once this
     * is non-NULL.
     */
    struct kqvm_scheduler* scheduler;

    /* Broadcast by kqvm_actor_registry_complete_reply every time ANY
     * correlation resolves or fails -- root's own new blocking-wait path
     * (kqvm_actor_registry_wait_reply_blocking, vm/dev 15.9) is the only
     * consumer, spuriously woken for every OTHER correlation's own
     * resolution too (cheap, harmless: it just re-checks its own
     * correlation_id and goes back to waiting) rather than needing a
     * condvar per in-flight correlation.
     */
    pal_cond_t* reply_cond;
    /* Counts the changes reply_cond announces, under `mutex`: incremented with each change, before
     * its broadcast. A waiter that checked its condition and let the lock go reads it first, so
     * that a broadcast in between is seen (kqvm_det_wait_since) rather than waited out. */
    uint64_t reply_generation;

    /* Named worker pools (vm/dev 15.6), lazily created on first use by
     * kqvm_actor_registry_get_or_create_pool -- ACTOR_SPAWN_POOL's own
     * mechanism for routing a spawned actor's messages to an isolated
     * scheduler instead of the registry's default one (`scheduler`
     * above). OWNED by the registry (each `sched` is heap-allocated,
     * started, and torn down by this registry, unlike `scheduler`
     * itself which is never owned here) -- see
     * kqvm_actor_registry_get_or_create_pool's and
     * kqvm_actor_registry_destroy's own comments. Guarded by `mutex`
     * above like every other field on this struct; linear-scanned by
     * name (matches `actors` above -- pool counts are expected to stay
     * small, a handful of named isolation domains, not hundreds).
     */
    kqvm_actor_named_pool_t* named_pools;
    size_t named_pool_count;
    size_t named_pool_capacity;

    /* NULL unless kqvm_timer_manager_init was called on a kqvm_timer_manager_t
     * targeting THIS registry (vm/dev 15.15) -- ACTOR_SCHEDULE_TIMER and
     * friends fault cleanly (matches every other "unconfigured dependency"
     * opcode) when this is NULL, exactly the same NULL-by-default,
     * explicitly-wired-by-the-caller convention `scheduler` above already
     * uses. Never owned here (main.c, or a test, owns the
     * kqvm_timer_manager_t itself) -- this is purely a reachability pointer
     * so opcode handlers and kqvm_actor_begin_message (to materialise a
     * fired timer's own name argument) can reach it from `cpu->
     * actor_registry` alone.
     */
    struct kqvm_timer_manager* timers;

    /* NULL unless kqvm_restart_scheduler_init was called on a
     * kqvm_restart_scheduler_t targeting THIS registry (vm/dev 16.6,
     * deferred/backoff restarts) -- a supervised crash whose config's
     * `backoff != NONE` needs a non-zero delay computed, but with this
     * NULL (no restart scheduler wired -- every existing test, and any
     * config that never sets `backoff`) simply completes inline with no
     * delay instead, matching this registry's every other "unconfigured
     * dependency -> fall back to the pre-existing behavior" convention
     * rather than faulting. Never owned here, same reachability-pointer
     * contract as `timers` right above.
     */
    struct kqvm_restart_scheduler* restarts;

    /* Broadcast-wake list for a WORKER-dispatched actor's own true,
     * non-consuming "peek" wait (`actor_await_all_timeout`/`_any_timeout`'s
     * own worker path): unlike
     * `kqvm_actor_registry_register_native_waiter` (targets exactly ONE
     * correlation, consumes it on delivery), a peek must survive being
     * checked and may need to re-check the SAME correlation after some
     * UNRELATED one resolves (nothing else woke it) -- so instead of
     * registering against one entry, an actor adds itself here right
     * before yielding, and `kqvm_actor_registry_complete_reply` (actor.c)
     * wakes and clears EVERY entry on ANY resolution/failure, letting each
     * one re-check its own condition itself once resumed (a cheap,
     * harmless spurious wake if the one IT cares about isn't the one that
     * just changed). Guarded by `mutex` above; expected to stay small
     * (a handful of actors mid-timeout-wait at once, not hundreds).
     */
    struct kqvm_peek_waiter* peek_waiters;
    size_t peek_waiter_count;
    size_t peek_waiter_capacity;

    /* Guards `one-for-all`/`rest-for-one` GROUP supervision decisions
     * ONLY (vm/dev 16.5) -- one-for-one (vm/dev 16.4) never touches this at
     * all, it only ever needs each actor's own fields. A SEPARATE,
     * more-OUTER lock than `mutex` above (never acquired anywhere else
     * in this codebase, so there is only one acquisition order to keep
     * straight: this, then `mutex` -- to snapshot candidate siblings --
     * then, nested inside that snapshot, whichever scheduler mutex a
     * given candidate's own `kqvm_actor_dispatch_scheduler` resolves to,
     * to safely read its `sched_running`/`sched_queued`/`sched_blocked`
     * -- exactly the SAME "registry mutex outer, scheduler mutex inner"
     * order `kqvm_actor_registry_get_or_create_pool` already established,
     * just with this one more, even-more-outer layer on top for this
     * one operation). A single lock
     * -- ONE lock for every class's group decisions, not
     * one per class: the simple mechanism over a clever one.
     */
    pal_mutex_t* group_supervision_mutex;

    /* Name -> actor id registry (vm/dev 16.8, admin SYSCALLs `Actor.
     * register`/`_unregister`/`_get`/`_exists`/`_list`/`_registeredName`,
     * `0x200`-`0x206`) -- name -> id and id -> name lookups
     * both served by ONE flat array
     * here (linear-scanned by name OR by id, matching this codebase's
     * own established "small expected count" convention -- `actors`/
     * `named_pools`/`pending_replies` above all do the same). Populated
     * either by a real `.actor` file's own `[actor].name` at spawn time
     * (resolved once per class, actor_config.c) or directly via
     * `Actor.register` -- an actor need not be named at all; only a
     * registered one is reachable by `Actor.get`/counted by `Actor.list`.
     * Guarded by `mutex` above like every other field on this struct.
     */
    struct kqvm_actor_registered_name* registered_names;
    size_t registered_name_count;
    size_t registered_name_capacity;

    /* Whole-program fatal escalation (vm/dev 16.3): set AT MOST ONCE
     * (first crash wins: a later one never overwrites the recorded
     * error) by kqvm_actor_registry_record_fatal when a
     * FIRE-AND-FORGET crash is NOT absorbed by a restart -- unsupervised,
     * or the relevant restart budget exhausted (kqvm_actor_supervise_crash,
     * cpu.c). Guarded by `mutex` above on the WRITE side (a real race:
     * two different workers' crashes racing to be "first"); `main.c` reads
     * these fields UNLOCKED, but only after every worker thread (default
     * scheduler AND every named pool) has already been joined by
     * kqvm_scheduler_shutdown/kqvm_actor_registry_destroy, so nothing is
     * still writing by then. Deliberately a plain flag `main.c` checks
     * once execution is fully done, NOT an interrupt-based mechanism
     * (e.g. a signal-driven fault watcher) that would
     * unstick a root actor parked indefinitely inside a long-blocking
     * native call (e.g. `TcpListener.accept()`) that would otherwise never
     * reach the point where the error gets noticed -- this VM forcibly
     * interrupts no native call: the flag is read once the program's
     * execution is done.
     */
    int fatal_error;
    uint64_t fatal_actor_id;
    char fatal_reason[256];
    size_t fatal_reason_len;
    /* `kqvm --host`: the program runs in a host, whose agent watches its actors. An actor that
     * nobody supervises, or whose restart budget is spent, then stops alone -- its watchers told
     * it failed -- instead of ending the program. Set before the first spawn. */
    int fatal_stops_actor;

    /* Per-CLASS `.actor` TOML config cache (vm/dev 16.9): resolved and
     * parsed AT MOST ONCE per `class_type_id` (kqvm_actor_registry_
     * resolve_supervision_config, actor.c), so every actor of the same
     * class shares the SAME `kqvm_supervision_config_t` instance -- the
     * same "one config per class, not per instance" contract the
     * supervision code relies on (vm/dev 16.4's own doc
     * comment), sourced from the class's `.actor` file, or set by a
     * test pointing `kqvm_actor_t.supervision` there directly. Guarded by
     * `mutex` above like every other field on this struct; linear-
     * scanned (small expected class count, matching `named_pools`/
     * `registered_names` above).
     */
    struct kqvm_supervision_config_cache_entry* supervision_config_cache;
    size_t supervision_config_cache_count;
    size_t supervision_config_cache_capacity;
    /* The mailbox bounds set at load, by class name, under `mutex`: applied when a class's
     * descriptor is first resolved. */
    struct kqvm_mailbox_limit_override* mailbox_limit_overrides;
    size_t mailbox_limit_override_count;
    size_t mailbox_limit_override_capacity;
    /* The node's arrival policy: the refusals (sender, target, until), under `arrival_mutex`, which
     * is taken inside a scheduler's and an actor's mailbox lock, never around them; and their count,
     * read relaxed by every offer, which looks no further while it is 0. */
    pal_mutex_t* arrival_mutex;
    struct kqvm_arrival_refusal* refusals;
    size_t refusal_count;
    size_t refusal_capacity;
    uint32_t refusal_rules;
    /* The longest a message may run, by class name, under `mutex` (kqvm_actor_registry_set_max_message);
     * the watchdog that ends a message past it, started with the first, stopped at the destroy. */
    struct kqvm_max_message_entry* max_messages;
    size_t max_message_count;
    size_t max_message_capacity;
    struct pal_thread* watchdog;
    int watchdog_stop;

    /* lang.actor.watch: the next mark (from 1, never reused) and the marks not delivered
     * yet, under `mutex`; taken before an actor's mailbox_mutex, never inside it. */
    uint64_t next_watch_mark;
    kqvm_watch_mark_t* watch_marks;
    size_t watch_mark_count;
    size_t watch_mark_capacity;

    /* Signals (`subscribe`, `emit`): the subscriptions in place, under `mutex`. */
    struct kqvm_subscription* subscriptions;
    size_t subscription_count;
    size_t subscription_capacity;

    /* The streams open (kqvm_actor_stream_t), under `stream_mutex`. */
    pal_mutex_t* stream_mutex;
    kqvm_actor_stream_t* streams;

    /* The references to actors of other processes (kqvm_actor_proxy_t), under `proxy_mutex`;
     * looked up only for an id no local actor has. `next_proxy` numbers them. */
    pal_mutex_t* proxy_mutex;
    struct kqvm_actor_proxy* proxies;
    uint64_t next_proxy;
} kqvm_actor_registry_t;

/* One cached class's own resolved `.actor` config (`kqvm_actor_registry_t.
 * supervision_config_cache`, above). `config` is `NULL` for a class with
 * no `.actor` file found (or one that failed to parse) -- "unsupervised,"
 * exactly like `kqvm_actor_t.supervision == NULL` already means elsewhere;
 * OWNED by this cache entry (freed alongside the registry). `actor_name`/
 * `actor_name_len` -- an owned copy of that file's own `[actor].name`, or
 * `NULL`/`0` if absent -- is NOT the actor's OWN name (that's per-
 * INSTANCE, `kqvm_actor_registry_t.registered_names`); it is what the
 * SPAWNER auto-registers a freshly spawned instance of this class under,
 * resolved once here and handed back fresh on every resolve call (cache
 * hit or miss alike) so the caller always owns its own copy.
 */
typedef struct kqvm_supervision_config_cache_entry {
    kqvm_type_id_t class_type_id;
    kqvm_supervision_config_t* config;
    char* actor_name;
    size_t actor_name_len;
    /* the class's name, as its descriptor is looked up: a bound overridden later is refused */
    char* class_name;
    size_t class_name_len;
} kqvm_supervision_config_cache_entry_t;

/* A class's mailbox bound set at load (kqvm_actor_registry_override_mailbox_limit): it replaces
 * the `[mailbox] limit` of the class's descriptor. `class_name` owned, not NUL-terminated. */
/* A class's longest message (kqvm_actor_registry_set_max_message). `class_name` owned, not
 * NUL-terminated. */
typedef struct kqvm_max_message_entry {
    char* class_name;
    size_t class_name_len;
    uint64_t max_ns;
} kqvm_max_message_entry_t;

/* A refusal of the node's arrival policy (kqvm_actor_arrival_refuse): the messages of `sender` to
 * `target` (0: any, on either side) refused until `until_ms` (ms since the epoch on the program's
 * clock, 0: for good). */
typedef struct kqvm_arrival_refusal {
    uint64_t sender;
    uint64_t target;
    uint64_t until_ms;
} kqvm_arrival_refusal_t;

typedef struct kqvm_mailbox_limit_override {
    char* class_name;
    size_t class_name_len;
    uint32_t limit;
} kqvm_mailbox_limit_override_t;

/* One name->id registration (`kqvm_actor_registry_t.registered_names`,
 * above) -- `name` is an OWNED copy (NOT NUL-terminated by convention,
 * paired with `name_len`, matching every other interned/copied name in
 * this codebase, e.g. `kqvm_actor_named_pool_t.name`).
 */
typedef struct kqvm_actor_registered_name {
    char* name;
    size_t name_len;
    uint64_t actor_id;
} kqvm_actor_registered_name_t;

void kqvm_actor_registry_init(kqvm_actor_registry_t* reg);

/* Mints a fresh correlation id and pre-registers it as an unresolved
 * pending reply -- called by ACTOR_CALL_WAIT/ACTOR_CALL_ASYNC's own
 * handler BEFORE posting the request message, so the scheduler always
 * has somewhere to record the reply once the target's handler
 * finishes, no matter how quickly (nested scheduler_run_until calls
 * mean the reply can resolve before the poster's own call returns).
 * Returns 0 (id 0 is never allocated) on allocation failure.
 */
uint64_t kqvm_actor_registry_new_correlation_id(kqvm_actor_registry_t* reg);

/* Records which actor answers `correlation_id` (kqvm_actor_pending_reply_t's
 * target_actor_id); a no-op if it is not pending. */
void kqvm_actor_registry_set_reply_target(kqvm_actor_registry_t* reg, uint64_t correlation_id, uint64_t target_id);

/* The future of `correlation_id` is cancelled (its `cancel()`): its entry marked, so that its `await`
 * raises CancelledException. The actor that answers it (0 for none or unknown), whose message
 * the caller then cancels; 0 too when the reply already came, or the entry is not pending. */
uint64_t kqvm_actor_registry_cancel_reply(kqvm_actor_registry_t* reg, uint64_t correlation_id);

/* 1 when the future of `correlation_id` was cancelled before its reply came. */
int kqvm_actor_registry_reply_cancelled(kqvm_actor_registry_t* reg, uint64_t correlation_id);

/* The reader's next value of the stream of `correlation`: 1 with the correlation to wait for
 * in *out_wait -- a value, the failure of the method, or none at the end, given to it now or
 * later --; 0 when the stream ended, its values all taken; -1 when `correlation` is no stream
 * (never one, or read to its end already). */
int kqvm_actor_stream_next(kqvm_actor_registry_t* reg, uint64_t correlation, uint64_t* out_wait);

/* The producer gives `value` (in transit) to the stream of `correlation`, the call its message
 * answers, under its class's `credits` and `drop_oldest`: 0 given (to the reader, the queue, or
 * dropped when no reader can come); 1 the producer waits for room on *out_wait (only when
 * `may_wait`); -1 the reader cancelled the stream, the value dropped. */
int kqvm_actor_stream_yield(kqvm_actor_registry_t* reg, uint64_t correlation, kqvm_val_t value, uint32_t credits,
                           int drop_oldest, int may_wait, uint64_t* out_wait);

/* The call of the stream `correlation`, made by the caller and held until the stream's first
 * read: its stream made, the call's pending entry marked; `call` moved in (its values, context
 * and token now the stream's). 0 when the stream cannot be made: `call` left to the caller. */
int kqvm_actor_stream_hold_call(kqvm_actor_registry_t* reg, uint64_t correlation, kqvm_actor_held_call_t* call);

/* The held call of the stream `correlation`, moved out into *out to be sent now (its first
 * read); 0 when it was sent already or there is none. */
int kqvm_actor_stream_take_call(kqvm_actor_registry_t* reg, uint64_t correlation, kqvm_actor_held_call_t* out);

/* The stream of `correlation` forgotten, with its call's pending entry: its call could not be sent. */
void kqvm_actor_stream_forget(kqvm_actor_registry_t* reg, uint64_t correlation);

/* The reader cancels the stream of `correlation` (its `break`): what waits in it is dropped, a
 * producer waiting for room is woken, and its next yield raises CancelledException. */
void kqvm_actor_stream_cancel(kqvm_actor_registry_t* reg, uint64_t correlation);

/* The proxy of the actor `url` at `epoch`, held by `contract`: the one already made for them, or
 * a new one. Its id (with KQVM_ACTOR_REMOTE_BIT); 0 when it cannot be made. */
uint64_t kqvm_actor_proxy_open(kqvm_actor_registry_t* reg, const char* url, uint64_t epoch, const char* contract);

/* Whether `id` names a proxy; its identity copied into `url` (`cap` bytes, cut if longer) and its
 * epoch into `epoch` when they are not NULL. */
int kqvm_actor_proxy_describe(kqvm_actor_registry_t* reg, uint64_t id, char* url, size_t cap, uint64_t* epoch);

/* A call without a reply through the proxy `id` that could not leave: counted. Its count after. */
uint64_t kqvm_actor_proxy_count_dropped(kqvm_actor_registry_t* reg, uint64_t id);

/* The proxy `id` forgotten: a call through it after is refused as stale. */
void kqvm_actor_proxy_close(kqvm_actor_registry_t* reg, uint64_t id);

/* The link to the node of the proxy `id`'s actor (link.h; 0: none): a call through it goes by it. 0
 * when `id` names no proxy. */
int kqvm_actor_proxy_set_link(kqvm_actor_registry_t* reg, uint64_t id, uint64_t link);
/* The class a call through the proxy `id` raises when its actor cannot be reached, by its mangled
 * name: kept when the proxy has none yet, ignored when it has one (the first class given stays).
 * 0 when `id` names no proxy or out of memory. */
int kqvm_actor_proxy_set_unreachable_class(kqvm_actor_registry_t* reg, uint64_t id, const char* name);
/* Whether the proxy `id` has a class of its own for an unreachable actor; then its mangled name
 * copied into `name` (`cap` bytes). */
int kqvm_actor_proxy_unreachable_class(kqvm_actor_registry_t* reg, uint64_t id, char* name, size_t cap);
/* The actor told when a call through the proxy `id` is held (remote.h): kept when the proxy has
 * none yet, or when the one it has is `stopped` (a holder that tells nobody any more); ignored
 * otherwise (the first holder given stays while it lives). 0 when `id` names no proxy. */
int kqvm_actor_proxy_set_holder(kqvm_actor_registry_t* reg, uint64_t id, uint64_t holder, uint64_t stopped);
/* The actor told when a call through the proxy `id` is held; 0 when its calls are not held. */
uint64_t kqvm_actor_proxy_holder(kqvm_actor_registry_t* reg, uint64_t id);
/* The proxy `id` goes by `link` and names its actor at `epoch` from now on: where its held calls
 * were delivered (net.link.deliver). 0 when `id` names no proxy. */
int kqvm_actor_proxy_repoint(kqvm_actor_registry_t* reg, uint64_t id, uint64_t link, uint64_t epoch);
/* Where the proxy `id` goes now: its link and the epoch it names its actor at. 0 when `id` names no
 * proxy. */
int kqvm_actor_proxy_place(kqvm_actor_registry_t* reg, uint64_t id, uint64_t* link, uint64_t* epoch);
/* Whether the node of the proxy `id`'s actor was declared lost; then the `detail` of its `gone`
 * copied into `detail` (`cap` bytes) when it is not NULL. */
int kqvm_actor_proxy_lost_detail(kqvm_actor_registry_t* reg, uint64_t id, char* detail, size_t cap);

/* The node `node` declared lost (Actor Mesh 4.7): every proxy whose link goes to it is marked so,
 * and every watch of one told `gone` (KQVM_GONE_LOST) with `detail`. A proxy marked already is
 * told nothing again. The number of proxies marked. */
size_t kqvm_actor_node_lost(kqvm_actor_registry_t* reg, const char* node, const char* detail);

/* What a call through the proxy `id` needs: its link, its actor's identity and epoch, its contract
 * (copied into `url` and `contract`, `cap` bytes each). 0 when `id` names no proxy. */
int kqvm_actor_proxy_route(kqvm_actor_registry_t* reg, uint64_t id, uint64_t* link, char* url, char* contract, size_t cap,
                          uint64_t* epoch);

/* `waiter_id` is about to wait for `correlation_id`'s reply (spec 11.3
 * rule 4, cycles of waits). Follows "actor -> the actor whose reply it waits for" from
 * the correlation's target, through the waits recorded on pending replies:
 * when the chain comes back to `waiter_id`, the wait would close a cycle --
 * the length of the cycle is returned and `path` holds it (waiter, target,
 * ..., waiter; at most `cap` ids); nothing is recorded. Otherwise records
 * `waiter_id` as the correlation's waiter and returns 0. Check and record
 * are one step under the registry's mutex: two actors closing the same
 * cycle at once cannot both miss it. */
size_t kqvm_actor_registry_begin_wait(kqvm_actor_registry_t* reg, uint64_t correlation_id, uint64_t waiter_id,
                                     uint64_t* path, size_t cap);

/* The same check, recording nothing: a wait bounded by a timeout (awaitAll
 * and awaitAny with `timeoutMs`), whose futures stay pending when it times out
 * -- a recorded edge would outlive it (spec 11.3 rule 4: seen by no other actor). */
size_t kqvm_actor_registry_check_wait(kqvm_actor_registry_t* reg, uint64_t correlation_id, uint64_t waiter_id,
                                     uint64_t* path, size_t cap);

/* `actor_id`, then the actors that wait on it, directly or through others (the waits recorded by
 * kqvm_actor_registry_begin_wait), each once: at most `cap` in `out`; how many. */
size_t kqvm_actor_registry_waiters_of(kqvm_actor_registry_t* reg, uint64_t actor_id, uint64_t* out, size_t cap);

/* The actor the call `correlation_id` was made to (an actor or a proxy), while it is pending; 0
 * otherwise. */
uint64_t kqvm_actor_registry_reply_target(kqvm_actor_registry_t* reg, uint64_t correlation_id);

/* Removes `correlation_id`'s pending entry: a request never posted. */
void kqvm_actor_registry_discard_reply(kqvm_actor_registry_t* reg, uint64_t correlation_id);

/* Records `value` as `correlation_id`'s resolved reply -- called by the
 * scheduler once a WAIT/ASYNC message's handler finishes running. A
 * no-op if `correlation_id` isn't a pending entry (shouldn't happen --
 * every correlation id in circulation was minted by
 * kqvm_actor_registry_new_correlation_id first).
 */
void kqvm_actor_registry_resolve_reply(kqvm_actor_registry_t* reg, uint64_t correlation_id, kqvm_val_t value);
/* The blocking work still on a thread of its own or on the I/O reactor, in this process: +1
 * before it is handed over, -1 once it has delivered its reply and touches nothing of the
 * program any more. A lang.actor.stop abandons such work, which goes on by itself and later uses
 * the registry, the schedulers and its actor's memory: while any is left, the end of the
 * program frees none of them (main.c). */
void kqvm_background_work_add(int delta);
int kqvm_background_work_pending(void);
/* The same, for a blocking native's work, with the cause its system call left: the waiting
 * CPU's os_error_kind and os_error_code get it with the value. */
void kqvm_actor_registry_resolve_native_reply(kqvm_actor_registry_t* reg, uint64_t correlation_id, kqvm_val_t value,
                                             int32_t os_error_kind, int32_t os_error_code);

/* 1 if `correlation_id` names a reply still to be taken (pending or already
 * resolved), 0 if it was never minted or its reply was already consumed. */
int kqvm_actor_registry_has_correlation(kqvm_actor_registry_t* reg, uint64_t correlation_id);

/* Marks the future `correlation_id` as dropped (awaitAny's other futures):
 * no-op when it is gone already. */
void kqvm_actor_registry_abandon_reply(kqvm_actor_registry_t* reg, uint64_t correlation_id);

/* Like kqvm_actor_registry_resolve_reply, but for a target that FAULTED
 * before ever writing a real reply (vm/dev 15.9) -- marks the entry
 * resolved+faulted instead of resolved-with-a-value, so a registered
 * waiter (register_waiter, below) or root's own blocking wait
 * (wait_reply_blocking, below) wakes up and faults itself too instead of
 * hanging forever with nothing left to ever wake it (the old drain
 * path's own "no progress anywhere" detection has no equivalent once a
 * real concurrent scheduler, not a single synchronous loop, is what's
 * making progress -- see kqvm_scheduler_worker_main's own comment, rt_scheduler.c).
 * A no-op if `correlation_id` isn't pending, exactly like resolve_reply.
 */
void kqvm_actor_registry_fail_reply(kqvm_actor_registry_t* reg, uint64_t correlation_id);
/* The callee stopped before it replied: the waiter raises ActorStoppedException. */
void kqvm_actor_registry_fail_reply_stopped(kqvm_actor_registry_t* reg, uint64_t correlation_id);
/* lang.actor.stop of `actor`, parked on `correlation_id`: the wait is taken from the registry and
 * the actor woken, to abandon its message (kqvm_actor_resume_message). Nothing is written in its
 * CPU. Nothing is done when it no longer waits on it (answered, or its time limit passed: whoever
 * did that wakes it). The caller holds no scheduler lock. */
void kqvm_actor_wake_stopped(kqvm_actor_registry_t* reg, struct kqvm_actor* actor, uint64_t correlation_id);
/* The waiter of `correlation_id` waits in place on `cpu` (the root's blocking wait): the callee may
 * copy the reply straight into its heap (kqvm_actor_registry_begin_fill). */
void kqvm_actor_registry_note_wait_cpu(kqvm_actor_registry_t* reg, uint64_t correlation_id, struct kqvm_cpu* cpu);
/* Where the callee may copy the reply of `correlation_id`, one copy instead of two: an actor parked
 * on the call (`*out_waiter`, its CPU returned; the callee holds it first, kqvm_scheduler_hold_waiting),
 * or a CPU that waits in place -- marked as being filled then, its time limit kept off until the
 * reply is completed. NULL when the reply goes as a transfer (no one waits yet, a reply call, a
 * stream, a native wait). */
struct kqvm_cpu* kqvm_actor_registry_begin_fill(kqvm_actor_registry_t* reg, uint64_t correlation_id,
                                              kqvm_actor_t** out_waiter);

/* Stops `actor` for good (the debugger's `terminateThreads`, and the end
 * of `self.stop()` once `onStop` has run): its state becomes
 * KQVM_ACTOR_STOPPED, and from then
 * on every message it receives fails, so a caller waiting on one gets an
 * ActorException instead of waiting forever. An idle or queued actor is
 * done at once, a blocked one abandons its message when woken. Returns 1
 * then; 2 when it is running a message right now, which only its own
 * thread can abandon (the caller arranges that: status
 * KQVM_STATUS_TERMINATED, set before its next instruction); 0 when it is
 * being restarted (try again later). */
int kqvm_actor_terminate(kqvm_actor_registry_t* reg, kqvm_actor_t* actor);
/* `actor` is not stopped, read from any thread: its state changes under its
 * dispatching scheduler's lock (kqvm_actor_terminate), so it is read under that
 * lock too. The caller holds no scheduler lock. */
int kqvm_actor_is_alive(kqvm_actor_registry_t* reg, kqvm_actor_t* actor);
/* Reads and clears the flag `lang.actor.stop` sets on a busy actor (1 if it was
 * set), under the same lock it was set (rt_admin.c, Actor.stop): the actor's
 * worker does so while the stopping thread may still be writing it. The caller
 * holds no scheduler lock. */
int kqvm_actor_take_stop_interrupted(kqvm_actor_registry_t* reg, kqvm_actor_t* actor);
/* Same, carrying the callee's exception: `failure.as.u64` is a
 * kqvm_value_transfer_t* (cpu.h), or 0. It lands in the entry's `value`, or in
 * a registered waiter's `pending_wait_failure`, for the requester to raise in
 * its own code (kqvm_actor_raise_callee_failure, rt_hooks.c). */
void kqvm_actor_registry_fail_reply_with(kqvm_actor_registry_t* reg, uint64_t correlation_id, kqvm_val_t failure);

/* The reply of `correlation_id` goes, when it comes, to the method `method_id` of the actor
 * `actor_id`, as a message whose one argument is the future, resolved (a reply call). A
 * reply already there is sent at once. `timeout` (a transfer of an ActorTimeoutException, 0 for
 * none) is what the method receives instead if no reply comes before `deadline_ns` (monotonic):
 * the entry keeps it and a timer is armed; a later reply is dropped. 0 when no entry has that
 * correlation (`timeout` then stays the caller's). */
int kqvm_actor_registry_set_reply_to(kqvm_actor_registry_t* reg, uint64_t correlation_id, uint64_t actor_id,
                                    uint64_t method_id, uint64_t timeout, uint64_t deadline_ns);

/* The deadline of a reply call's `within` passed (the timer thread): an entry still waiting
 * for its reply is failed with the ActorTimeoutException it keeps, and its method told. */
void kqvm_actor_registry_expire_reply(kqvm_actor_registry_t* reg, uint64_t correlation_id);

/* Whether the reply of `correlation_id` goes to no one waiting for it: a reply call's, routed to a
 * method, or one an `async` call left for a later `await` (or for a reply call's routing, made
 * just after the call) -- not a call's an actor waits on. The debugger's step out of a handler. */
int kqvm_actor_registry_reply_unclaimed(kqvm_actor_registry_t* reg, uint64_t correlation_id);

/* Registers that `waiter` (a worker-dispatched actor, never root --
 * root uses wait_reply_blocking below instead) wants to be woken once
 * `correlation_id` resolves or fails, instead of synchronously draining
 * for it (unsafe once a real concurrent scheduler is dispatching other
 * actors against the SAME mailboxes -- see kqvm_scheduler_t's own doc
 * comment, actor.h, for the exact hazard this closes). Called by
 * ACTOR_CALL_WAIT/FUTURE_WAIT's worker-thread path (cpu.c) right after
 * minting/locating `correlation_id`.
 *
 * Closes the unavoidable race against a reply that resolves
 * concurrently, on another worker, between minting the correlation and
 * this call: if it had ALREADY resolved (or failed) by the time this
 * acquires the registry lock, returns 1 with `*out_value`/`*out_faulted`
 * set -- the caller should NOT yield, just write `dest_reg` (or fault,
 * if `*out_faulted`) and continue normally. Returns 0 once `waiter` is
 * durably registered under that SAME lock acquisition -- no window
 * where a resolution can happen without anyone noticing it -- in which
 * case the caller must yield (kqvm_cpu_request_yield); kqvm_actor_
 * registry_complete_reply (whichever thread that turns out to be) is
 * guaranteed to find and wake it later.
 */
int kqvm_actor_registry_register_waiter(kqvm_actor_registry_t* reg, uint64_t correlation_id,
                                        struct kqvm_actor* waiter, uint8_t dest_reg,
                                        kqvm_val_t* out_value, int* out_faulted);

/* Identical to kqvm_actor_registry_register_waiter (same race closed, same
 * return-value contract) except for a NATIVE call's own wait (CALN_IMM's
 * actor_await_all/any, part CALN) instead of ACTOR_CALL_WAIT/FUTURE_WAIT:
 * delivers to `waiter->cpu.pending_wait_native_value` on resolution instead
 * of a bytecode register -- see that field's own doc comment (cpu.h) for
 * why a native never delivers through `r[dest_reg]`.
 */
int kqvm_actor_registry_register_native_waiter(kqvm_actor_registry_t* reg, uint64_t correlation_id,
                                               struct kqvm_actor* waiter, kqvm_val_t* out_value, int* out_faulted);

/* Root's own blocking-wait path (vm/dev 15.9): blocks the CALLING OS
 * thread (a real pal_cond_wait, not a synchronous drain) until
 * `correlation_id` resolves or fails, then returns 1 with
 * `*out_value`/`*out_faulted` set (faulted's value is meaningless).
 * Safe specifically because root's own CPU is never dispatched by a
 * worker (kqvm_cpu_t.self_actor stays NULL for it, cpu.h) -- nothing else
 * is multiplexed onto root's OS thread the way an actor's own CPU is
 * multiplexed across a worker pool, so blocking it outright, exactly
 * under the "only the root actor blocks" rule
 * (see the concurrent scheduler below), carries none of kqvm_scheduler_t's own
 * documented worker-blocking hazard. Assumes `correlation_id` was
 * already minted (kqvm_actor_registry_new_correlation_id) before this is
 * called -- an unknown correlation id waits forever, matching every
 * other "shouldn't happen" tolerance already documented on this same
 * correlation-id family of functions.
 */
int kqvm_actor_registry_wait_reply_blocking(kqvm_actor_registry_t* reg, uint64_t correlation_id,
                                            kqvm_val_t* out_value, int* out_faulted);

/* The same, with a deadline (absolute, pal_time_monotonic_ns()): 0 when it
 * passes first, and then the correlation is forgotten -- its reply, if it
 * ever comes, is freed on arrival (a `=>` that timed out) -- unless `keep`
 * (a future awaited `within` a time limit): it stays, its reply kept for a
 * later wait. */
int kqvm_actor_registry_wait_reply_until(kqvm_actor_registry_t* reg, uint64_t correlation_id, uint64_t deadline_ns,
                                         kqvm_val_t* out_value, int* out_faulted, int keep);

/* Immediate, non-blocking, NON-CONSUMING readiness check: `correlation_id`
 * resolved (value OR fault -- either counts as "ready", a future is
 * set either way), without removing the
 * entry -- a real peek, unlike every OTHER consuming reply function in
 * this file. Returns 1 (with `*out_faulted` set) or 0 immediately either
 * way (unresolved, or the correlation isn't known at all). The shared
 * primitive both `kqvm_actor_registry_peek_reply_blocking` (below, root's
 * own bounded wait) and the mono-thread drain-with-deadline loop
 * (`kqvm_actor_scheduler_peek_until_timeout`, rt_await.c) and a WORKER's own
 * per-index peek loop (the _timeout awaits) all poll on.
 */
int kqvm_actor_registry_peek_reply_ready(kqvm_actor_registry_t* reg, uint64_t correlation_id, int* out_faulted);

/* Root's own BOUNDED, NON-CONSUMING check (for
 * `actor_await_all_timeout`): blocks the calling OS thread
 * (`pal_cond_timedwait` on `reply_cond`, re-checked in a loop against
 * `kqvm_actor_registry_peek_reply_ready` above -- the SAME condvar
 * `wait_reply_blocking` already broadcasts on) until `correlation_id`
 * becomes resolved or `deadline_ns` (absolute, pal_time_monotonic_ns()'s
 * own clock) passes, whichever first. Returns 1 if it became resolved in
 * time, 0 on timeout -- the entry is NEVER removed either way, so a
 * caller checking a whole BATCH of futures can peek every one of them,
 * in order, without any earlier peek disturbing a later one -- and a
 * caller that times out leaves every future it looked at fully intact,
 * consumable normally later.
 */
int kqvm_actor_registry_peek_reply_blocking(kqvm_actor_registry_t* reg, uint64_t correlation_id, uint64_t deadline_ns);

/* Like kqvm_actor_registry_take_reply, but does NOT treat a faulted entry
 * as still-unresolved -- returns 1 or 0 REGARDLESS of `faulted`,
 * `*out_faulted` telling the caller which. Used by the _timeout natives'
 * own "consume" phase (part CALN), which run only after a peek has
 * already confirmed every future in the batch is ready (value or fault,
 * either way) -- unlike the OLD poll-based drain consumer take_reply
 * itself still serves, there is no "keep looping until something makes
 * progress" detection here to preserve.
 */
int kqvm_actor_registry_take_reply_any(kqvm_actor_registry_t* reg, uint64_t correlation_id, kqvm_val_t* out_value,
                                       int* out_faulted);

/* Adds `waiter` to the registry's own broadcast-wake list (this struct's
 * own `peek_waiters` doc comment) right before it yields on its own
 * non-consuming peek wait (the _timeout awaits). Idempotent
 * is NOT guaranteed (the caller is responsible for adding itself at most
 * once per yield, matching how it is actually used -- one add, then one
 * wake-and-clear consumes it). `wake_id` is the correlation it yields on (its deadline gate,
 * the actor's `wait_wake_id`): the wake names it, and ends that wait only
 * (kqvm_scheduler_wake_wait).
 */
void kqvm_actor_registry_add_peek_waiter(kqvm_actor_registry_t* reg, struct kqvm_actor* waiter, uint64_t wake_id);
/* `waiter` out of that list: it no longer waits, and no later resolution is to wake it. */
void kqvm_actor_registry_remove_peek_waiter(kqvm_actor_registry_t* reg, const struct kqvm_actor* waiter);

/* For the _timeout awaits: called two ways against the SAME
 * `correlation_id` -- (1) an internal deadline-wake (vm/dev 15.15's
 * `KQVM_TIMER_KIND_INTERNAL_WAIT`) firing for `expected_waiter`'s own
 * wait, racing a normal resolution possibly happening at the very same
 * moment, and (2) `expected_waiter`'s OWN explicit cleanup once its
 * whole await ends (success, fault, or the timeout itself) -- see
 * `kqvm_actor_t.await_gate_correlation_id`'s own doc comment for why an
 * un-cleaned-up gate can't just be left to fire into the void. Atomically
 * claims (removes) the entry ONLY if it is still there AND still
 * unresolved -- returns 1 (this call is the one that gets to act on it:
 * for (1), a genuine timeout, deliver a timed-out signal; for (2), the
 * gate simply never fired, nothing further to do) or 0 (already removed
 * by the OTHER caller -- for (1), lost the race, do nothing further; for
 * (2), the internal timer already claimed it first, nothing left to
 * clean up). This mutual exclusion via a single reg->mutex-guarded
 * removal, shared with kqvm_actor_registry_complete_reply's own removal,
 * is what makes "whichever of these happens first wins, exactly once"
 * correct without any separate cancellation protocol between them.
 */
/* `keep`: 1 keeps the correlation (a future awaited `within` a time limit stays valid), 0
 * forgets it, -1 asks the waiter's own wait (its opcode, read under the registry's lock). */
int kqvm_actor_registry_timeout_waiter(kqvm_actor_registry_t* reg, uint64_t correlation_id,
                                       struct kqvm_actor* expected_waiter, int keep);

/* Whether ANY real concurrent scheduler is active for this registry --
 * the default one (`reg->scheduler`) OR at least one named pool (part
 * vm/dev 15.6). This, not a bare `reg->scheduler == NULL` check, is the
 * correct test for "is it safe to synchronously drain instead of
 * yield/block" (kqvm_actor_wait_for_correlation, rt_hooks.c): a worker-
 * dispatched actor can be running on a NAMED pool's own worker thread
 * while `reg->scheduler` itself stays NULL (a program that only ever
 * uses ACTOR_SPAWN_POOL, never plain ACTOR_SPAWN, needs no default
 * scheduler at all) -- the old synchronous drain is just as unsafe
 * under a named pool's real worker threads as it is under the default
 * one. `reg->scheduler` is read unguarded (set once before any
 * concurrency begins, per its own doc comment above, and never
 * reassigned after) but `named_pool_count` is read under `reg->mutex`
 * (pools are created lazily, concurrently, by any actor's own
 * ACTOR_SPAWN_POOL handler, so unlike `scheduler` it can change for as
 * long as the program runs).
 */
int kqvm_actor_registry_has_concurrent_scheduler(kqvm_actor_registry_t* reg);

/* Destroys every actor still in the registry (kqvm_actor_destroy on
 * each), then the registry's own backing array.
 */
void kqvm_actor_registry_destroy(kqvm_actor_registry_t* reg);

/* Spawns a new actor: assigns the next monotonic id, gives it its own
 * private heap+stack (kqvm_mem_init_shared(globals, heap_size,
 * stack_size) -- see memory.h's own kqvm_globals_t/kqvm_mem_ptr doc
 * comments for the shared-globals-vs-private-heap addressing scheme
 * this uses) and its own CPU (kqvm_cpu_init, sharing `rtti`/`text_base`
 * with every other actor -- RTTI and compiled code are process-wide,
 * read-only, never per-actor), and registers it. The actor runs
 * nothing until the scheduler hands it a mailbox message: each
 * message sets up its own frame (kqvm_actor_setup_message_frame,
 * rt_admin.c), so no start address is stored here. The
 * spawned actor's own `cpu.actor_id` is set to its freshly assigned
 * id, so ACTOR_SELF reads correctly once this actor's CPU runs.
 *
 * `globals` may be NULL (this actor gets its own empty, private
 * DATA/POOL/BSS, as kqvm_mem_init gives a lone program)
 * or point at a shared kqvm_globals_t every co-spawned actor
 * (and the root, if the caller built one from its own kqvm_mem_t) reads
 * and writes globals through identically. The caller owns `globals`'s
 * lifetime -- it must outlive every actor spawned with it.
 *
 * Returns NULL on allocation failure (heap/stack allocation or
 * registry growth) -- the caller must not assume a spawn always
 * succeeds.
 */
kqvm_actor_t* kqvm_actor_spawn(kqvm_actor_registry_t* reg, const kqvm_rtti_table_t* rtti,
                              kqvm_type_id_t class_type_id, const kqvm_globals_t* globals, size_t heap_size, size_t stack_size);

/* The smallest heap a spawn falls back to when the heap asked for cannot be reserved (T566). */
#define KQVM_ACTOR_MIN_HEAP ((size_t)16 << 20)
/* The smallest heap the address budget of a small address space gives (T566): kqtc's compile
 * actors need up to 164 MiB. */
#define KQVM_ACTOR_BUDGET_MIN_HEAP ((size_t)256 << 20)

/* kqvm_actor_spawn, telling why it failed: `*no_room` (when not NULL) is 1 when not even a heap
 * of KQVM_ACTOR_MIN_HEAP (or of `heap_size`, if smaller) and `stack_size` could be reserved --
 * the address space is exhausted (a ulimit -v, too many actors alive) --, 0 otherwise.
 *
 * The heap reserved may be smaller than `heap_size`, never smaller than KQVM_ACTOR_MIN_HEAP:
 * where the address space is small (Linux below 47 bits), the arenas share half of it, an actor
 * getting at most a sixteenth of what is left of it, never under KQVM_ACTOR_BUDGET_MIN_HEAP; and
 * a reservation that fails is tried again with half the heap. `actor->mem.heap_size` says what
 * the actor got. */
/* The address budget the actors' arenas share (Linux only; a no-op elsewhere): `bytes`, or
 * (size_t)-1 for none, or 0 to measure it again from the address space (the default: half of
 * it below 47 bits, else none). For the tests, which simulate a small address space with it. */
void kqvm_actor_set_address_budget(size_t bytes);

kqvm_actor_t* kqvm_actor_spawn_sized(kqvm_actor_registry_t* reg, const kqvm_rtti_table_t* rtti,
                                    kqvm_type_id_t class_type_id, const kqvm_globals_t* globals, size_t heap_size,
                                    size_t stack_size, int* no_room);

/* Returns the named pool's own scheduler, creating and starting it
 * (kqvm_scheduler_init + kqvm_scheduler_start with `worker_count` workers,
 * `pal_hardware_concurrency()` if 0 -- one worker per hardware
 * thread) the first time `name`/`name_len` is seen for this registry
 * (vm/dev 15.6); a later call with the same name returns the SAME pool,
 * never creating a second one. Guarded by `reg->mutex` end to end, so
 * two actors' ACTOR_SPAWN_POOL handlers racing to create the same new
 * pool name can never both win. The returned scheduler is owned by
 * `reg` (torn down by kqvm_actor_registry_destroy) -- callers must not
 * shut it down or destroy it themselves. Returns NULL on allocation
 * failure (the pool-array growth, the scheduler struct itself,
 * kqvm_scheduler_init, or kqvm_scheduler_start) -- the caller (ACTOR_SPAWN_
 * POOL) should fault exactly like any other spawn failure.
 */
struct kqvm_scheduler* kqvm_actor_registry_get_or_create_pool(kqvm_actor_registry_t* reg, const char* name,
                                                              size_t name_len, size_t worker_count);

/* Publishes the registry's DEFAULT scheduler under `name` so it appears in
 * pool introspection like any other pool.
 *
 * The reference always has one (RuntimeConfig.DEFAULT_POOL, "actors"): a fresh
 * program reports pool count 1, `poolOf()` answers "actors" for an unpooled
 * actor, and `createPool("actors")` finds it rather than starting a second.
 * This VM's default scheduler was simply absent from the table, so all of
 * those answered empty/0/-1 and modules/lang.actor/basics died on the -1.
 * The scheduler is NOT owned by the table -- see kqvm_actor_named_pool_t. */
int kqvm_actor_registry_publish_default_pool(kqvm_actor_registry_t* reg, const char* name,
                                             size_t name_len);

/* Registers `name`/`name_len` -> `actor_id` (vm/dev 16.8, `Actor.register`,
 * `0x203`) -- a plain overwrite if `name` was already registered to a
 * DIFFERENT id: plain assignment semantics, the last registration
 * wins -- no
 * uniqueness enforced. Returns 0 (no-op) for an empty name or on
 * allocation failure; 1 on success.
 */
int kqvm_actor_registry_register_name(kqvm_actor_registry_t* reg, const char* name, size_t name_len,
                                      uint64_t actor_id);

/* Same, but REFUSES a name already taken (returns 0) rather than rebinding it
 * -- what `lang.actor.register()` needs: registering a taken name
 * fails. The plain form keeps last-spawn-wins, which the
 * `.actor` TOML `[actor].name` path relies on. */
int kqvm_actor_registry_register_name_exclusive(kqvm_actor_registry_t* reg, const char* name,
                                                size_t name_len, uint64_t actor_id);

/* Removes `name`/`name_len`'s own registration if present (`Actor.
 * unregister`, `0x204`). Returns 1 if it existed, 0 if not (a no-op).
 */
int kqvm_actor_registry_unregister_name(kqvm_actor_registry_t* reg, const char* name, size_t name_len);

/* Looks up `name`/`name_len`'s own registered actor id (`Actor.get`/
 * `Actor.exists`, `0x200`/`0x202`). Returns 1 with `*out_actor_id` set,
 * or 0 (unknown name, `*out_actor_id` untouched).
 */
int kqvm_actor_registry_lookup_name(const kqvm_actor_registry_t* reg, const char* name, size_t name_len,
                                    uint64_t* out_actor_id);

/* Reverse lookup: `actor_id`'s own registered name, if any (`Actor.
 * registeredName`, `0x206`). Copies into `out_buf` (up to `out_buf_cap`
 * bytes, truncating if the real name is longer -- names are short
 * identifiers in practice) WHILE STILL HOLDING `reg->mutex`, rather than
 * handing back a raw pointer into the registry's own owned copy: that
 * copy can be `pal_free`d by a concurrent `kqvm_actor_registry_
 * unregister_name` the moment this function's own lock releases, a real
 * dangling-pointer hazard a caller copying it out "shortly after"
 * wouldn't actually close. Returns the ACTUAL name length (0 if `id`
 * isn't registered under any name at all) -- compare against
 * `out_buf_cap` to detect truncation, matching a `snprintf`-style
 * contract.
 */
size_t kqvm_actor_registry_registered_name_of(const kqvm_actor_registry_t* reg, uint64_t actor_id, char* out_buf,
                                              size_t out_buf_cap);

/* Count of currently-registered (named) actors (`Actor.list`, `0x201`)
 * -- NOT a count of every spawned actor, only named ones: the number
 * of entries in the name registry.
 */
size_t kqvm_actor_registry_registered_count(const kqvm_actor_registry_t* reg);

/* Records a whole-program fatal actor error (vm/dev 16.3) -- see the
 * `fatal_error`/`fatal_reason`/`fatal_actor_id` fields' own doc comment
 * above for the full contract. A no-op if a fatal error is already
 * recorded (first one wins); `reason_len` beyond the fixed `fatal_reason`
 * buffer's capacity is silently truncated (a diagnostic message, not
 * program state anything depends on being complete).
 */
void kqvm_actor_registry_record_fatal(kqvm_actor_registry_t* reg, uint64_t actor_id, const char* reason,
                                      size_t reason_len);

/* Resolves (and caches, per `class_type_id` -- see `supervision_config_
 * cache`'s own doc comment above) `class_name`'s own `.actor` TOML file
 * (vm/dev 16.9), in this resolution order: `{dir}/
 * {classname_lower}.actor`, then `{dir}/{ClassName}.actor` (a
 * THIRD rule, one level of sub-directories, is not
 * implemented here -- no directory-listing PAL primitive exists yet;
 * documented as a narrower scope, not silently dropped). `dir` is
 * searched in KOLOQ_RUNTIME_DIR, then <the program's directory>/runtime,
 * by its [actor].class (actor.c's runtime section). `*out_error` is set (a
 * caller-owned message, pal_free) when a searched descriptor cannot be used:
 * the spawn then throws ActorException with it.
 *
 * Returns NULL if no file was found for this class (or its own [restart]
 * `policy` explicitly declines -- see `kqvm_supervision_toml_parse`'s own
 * doc comment, actor.c, for what's actually parsed) -- `kqvm_actor_t.
 * supervision == NULL` already means "unsupervised" everywhere else, so
 * no separate boolean is needed here either. `*out_actor_name` is set to
 * a FRESH, caller-owned `pal_alloc`'d copy (pal_free when done) of that
 * class's own `[actor].name`, or NULL if it never set one -- filled on
 * EVERY call, cache hit or miss alike, so every spawned instance's own
 * caller gets its own copy to register the fresh actor under (an
 * `[actor].name` is resolved once per class but
 * usable to (re-)register any instance spawned from it).
 */
kqvm_supervision_config_t* kqvm_actor_registry_resolve_supervision_config(kqvm_actor_registry_t* reg,
                                                                          kqvm_type_id_t class_type_id,
                                                                          const char* class_name,
                                                                          size_t class_name_len,
                                                                          char** out_actor_name,
                                                                          size_t* out_actor_name_len,
                                                                          char** out_error);

/* Sets the mailbox bound of class `class_name` (`limit` >= 1) in place of its descriptor's
 * `[mailbox] limit`, for every instance spawned from then on; its policy (`when_full`) stays the
 * descriptor's. A class with no descriptor has no mailbox settings, and keeps no bound. Set at
 * load: 0 once the class's descriptor was resolved (an instance was spawned), and when out of
 * memory; a second call for a class replaces the first. */
int kqvm_actor_registry_override_mailbox_limit(kqvm_actor_registry_t* reg, const char* class_name,
                                              size_t class_name_len, uint32_t limit);

/* The node's arrival policy: tables the runtime keeps, which every offer consults
 * and applies itself, no code of the program on the sender's thread. Holds: the messages to
 * `actor` are kept out of its mailbox, in order, until released into it -- counted in its bound
 * then, never refused for it; 1 done, 0 for no actor. */
int kqvm_actor_arrival_hold(kqvm_actor_t* actor);
/* The messages held for `actor` enter its mailbox in order, its holding ended; their count. The
 * caller schedules the actor when it is more than 0 (kqvm_actor_arrival_release_and_schedule). */
size_t kqvm_actor_arrival_release(kqvm_actor_t* actor);
/* Refuses the messages of `sender` to `target` (0: any) until `until_ms` (0: for good); replaces
 * a refusal of the same pair. 0 when out of memory. */
int kqvm_actor_arrival_refuse(kqvm_actor_registry_t* reg, uint64_t sender, uint64_t target, uint64_t until_ms);
/* Removes the refusal of that pair; 1 when there was one. */
int kqvm_actor_arrival_allow(kqvm_actor_registry_t* reg, uint64_t sender, uint64_t target);
/* 1 when a refusal covers a message of `sender` to `target` now; an expired one is removed. */
int kqvm_actor_arrival_refused(kqvm_actor_registry_t* reg, uint64_t sender, uint64_t target);

/* Sets the longest a message of class `class_name` may run (`max_ns` > 0), from its start, for every
 * instance spawned from then on: past it, the watchdog ends the message where the VM tests an
 * interruption (a call, a backward jump, a long native's loop) -- a fault, which the actor's
 * supervision meets as any other. The watchdog starts with the first such class. 0 once an
 * instance of the class was spawned, and when out of memory; a second call replaces the first. */
int kqvm_actor_registry_set_max_message(kqvm_actor_registry_t* reg, const char* class_name, size_t class_name_len,
                                       uint64_t max_ns);

/* The bound of class `class_name`'s messages, 0 for none; under `mutex`. */
uint64_t kqvm_actor_registry_max_message_locked(const kqvm_actor_registry_t* reg, const char* class_name,
                                               size_t class_name_len);

/* The program being run: its directory holds the packages' runtime/ (main.c). */
void kqvm_actor_set_program_path(const char* path);

/* Forgets the runtime/ directories indexed so far (each is read once). */
void kqvm_actor_runtime_dir_reset(void);

/* runtime.toml (doc/tools/spec/runtime-config.md): the
 * worker pools' sizes and the default `=>` timeout. Read once, at start,
 * from KOLOQ_RUNTIME_CONFIG, else <the program's directory>/runtime/
 * <the program's name>/runtime.toml (`app.kqx` -> runtime/app/; after
 * kqvm_actor_set_program_path); neither = every default. Only
 * `[runtime].call_wait_timeout` and `[runtime.pools.<name>]`'s `threads`
 * and `type` are accepted: anything else, a value of the wrong kind, or a
 * KOLOQ_RUNTIME_CONFIG that cannot be read returns 0 with *out_error set (a
 * caller-owned message naming the file and the line),
 * and the VM does not start. */
int kqvm_runtime_config_load(char** out_error);

/* `kqvm --descriptor-keys`: the keys the VM reads in a descriptor and in runtime.toml, with
 * what each accepts, one line a key (`descriptor mailbox.limit int min=1 max=2147483647`). */
void kqvm_runtime_print_keys(FILE* out);

/* `kqvm --check-descriptor`: the descriptor at `path` read as a spawn reads it; NULL when the VM
 * accepts it, else its message (caller-owned). */
char* kqvm_runtime_check_descriptor(const char* path);

/* `kqvm --check-runtime-config`: the file at `path` read as KOLOQ_RUNTIME_CONFIG is at start;
 * NULL when the VM accepts it, else its message (caller-owned). Nothing read is kept. */
char* kqvm_runtime_check_config(const char* path);

/* `[runtime.pools.<name>].threads`, or 0 when not configured. */
size_t kqvm_runtime_config_pool_threads(const char* name, size_t name_len);

/* How long a `=>` waits, in ms (0 = no limit): the callee class's own
 * `[actor].call_wait_timeout` (`callee_ms`, 0 = none), else
 * `[runtime].call_wait_timeout`; always 0 once disabled (below). */
uint32_t kqvm_runtime_config_call_wait_timeout_ms(uint32_t callee_ms);

/* How long an `await` of an actor of another node waits when nothing else bounds it, in ms:
 * `kqvm --remote-timeout`, else `[runtime].remote_timeout`, else 30 s (Actor Mesh 2.4 r. 1); never
 * without a limit, but 0 once call timeouts are disabled (below). */
#define KQVM_REMOTE_TIMEOUT_DEFAULT_MS 30000u
uint32_t kqvm_runtime_config_remote_timeout_ms(void);

/* `kqvm --remote-timeout`: `ms` (at least 1), which runtime.toml does not replace. */
void kqvm_runtime_config_set_remote_timeout_ms(uint32_t ms);

/* `[membership] heartbeat` and `retired_after`, in ms: how often a quiet link carries a HEARTBEAT,
 * and how long a silent peer keeps its link, and a node whose link is lost and not opened again is
 * not yet declared lost (Actor Mesh 4.7). One written alone moves the default of the other: the
 * heartbeat is half of retired_after when that is shorter than 2 s, retired_after twice the
 * heartbeat when that is longer than 15 s. */
#define KQVM_MEMBERSHIP_HEARTBEAT_DEFAULT_MS 1000u
#define KQVM_MEMBERSHIP_RETIRED_AFTER_DEFAULT_MS 30000u
uint32_t kqvm_runtime_config_heartbeat_ms(void);
uint32_t kqvm_runtime_config_retired_after_ms(void);

/* No `=>` timeout at all, whatever is configured: under the debugger, where
 * a breakpoint in the callee must not make its caller fail (a paused
 * callee would otherwise time the call out). */
void kqvm_runtime_config_disable_call_timeouts(void);

/* Back to "not loaded", every default (tests). */
void kqvm_runtime_config_reset(void);

/* id -> actor lookup, under the registry lock: a simple linear scan
 * over the registry, fine for the expected actor counts; revisit
 * with a real index if a program ever spawns enough actors for this to
 * matter). Returns NULL if `id` was never spawned or already destroyed.
 */
kqvm_actor_t* kqvm_actor_lookup(const kqvm_actor_registry_t* reg, uint64_t id);

/* Signals (rt_signals.c): `subscriber` subscribes to the signal (`signal_type`, `signal_rank`) of
 * `emitter`, or of the actor that holds the program's name `name` (not NULL) now or later;
 * twice changes nothing. 0 when memory runs out. */
int kqvm_actor_subscribe(kqvm_actor_registry_t* reg, uint64_t subscriber, kqvm_type_id_t signal_type, uint32_t signal_rank,
                        uint64_t emitter, const char* name, uint32_t name_len);
/* The subscription the same arguments name ended: 1 when there was one. */
int kqvm_actor_unsubscribe(kqvm_actor_registry_t* reg, uint64_t subscriber, kqvm_type_id_t signal_type,
                          uint32_t signal_rank, uint64_t emitter, const char* name, uint32_t name_len);
/* `actor_id`'s own subscriptions ended; when it `stopped`, those to its reference too. */
void kqvm_actor_signals_forget(kqvm_actor_registry_t* reg, uint64_t actor_id, int stopped);
/* The subscribers to the signal of `emitter` in place now, each once, into `out` (at most `cap`);
 * with `epochs`, the epoch each subscribed under. */
size_t kqvm_actor_signal_subscribers(kqvm_actor_registry_t* reg, uint64_t emitter, kqvm_type_id_t signal_type,
                                    uint32_t signal_rank, uint64_t* out, uint64_t* epochs, size_t cap);

/* The class the actor `id` was spawned as, read under the registry lock: 1 and
 * `*out` set, or 0 when `id` names no live actor. What `is` / `isfrom` and a
 * cast test an actor reference against (the reference names the actor, the
 * class is the actor's own).
 */
int kqvm_actor_class_of(const kqvm_actor_registry_t* reg, uint64_t id, kqvm_type_id_t* out);

/* Tears down one actor's own heap+stack and removes it from the
 * registry (its id is never reused). Does NOT touch its mailbox
 * contents' own `args` allocations if any messages are still queued --
 * callers that destroy a non-empty mailbox are responsible for that.
 * Never called by supervision (vm/dev 16.2): a RESTARTED actor keeps its
 * id/heap/mailbox and simply gets a fresh instance object -- what
 * permanently stopping/tearing down a live, possibly-supervised actor
 * should even mean (an explicit `stop`, budget exhaustion escalating
 * fatally, ...) is still an open question, not decided by this function.
 */
void kqvm_actor_destroy(kqvm_actor_registry_t* reg, kqvm_actor_t* actor);

/* Gives back the heap and stack of `actor`, KQVM_ACTOR_STOPPED and not
 * waiting, and the `init` arguments a restart would replay: nothing runs in
 * it any more (every message it receives fails, kqvm_actor_run_one_message),
 * and it is never restarted. Called by the thread that ran its last message
 * (kqvm_actor_drive, rt_admin.c). Idempotent; the registry's own teardown frees
 * the rest. A stopped actor's pages are not kept to the end of the program. */
void kqvm_actor_release_heap(kqvm_actor_t* actor);

/* A size as `kqvm --heap-size` takes it: a number of bytes, or a number followed by k/K, m/M,
 * g/G and an optional b/B ("64M", "3G", "1.5g"); 0 when malformed or not positive. */
uint64_t kqvm_parse_size_text(const char* s, size_t len);

/* The method id of the lifecycle message lang.actor.stop puts first in the mailbox: the actor
 * stops when its worker reaches it (kqvm_actor_run_one_message), before any message queued. */
#define KQVM_ACTOR_STOP_MARKER ((uint64_t)0)
/* The method id of the lifecycle message the frozen region's release posts to an actor that a
 * cycle waits for: its worker runs a full collection of its heap (kqvm_actor_run_one_message). */
#define KQVM_ACTOR_COLLECT_MARKER (~(uint64_t)0)
/* The method id of the lifecycle message that resumes an actor made from an image in progress:
 * no handler runs, its frames (laid by `__image_spawn`) go on from their call wait. */
#define KQVM_ACTOR_RESUME_MARKER (~(uint64_t)1)

/* `msg` first in the mailbox (a lifecycle message: never counted, never refused). */
int kqvm_actor_mailbox_post_front(kqvm_actor_t* actor, uint64_t method_id, int is_lifecycle);

/* What became of a message of a method offered to a mailbox (kqvm_actor_mailbox_offer). */
typedef enum {
    KQVM_MAILBOX_OFFER_FAILED = 0,   /* an allocation failed */
    KQVM_MAILBOX_OFFER_ADMITTED,     /* in the mailbox */
    KQVM_MAILBOX_OFFER_QUEUED,       /* "wait": in the overflow queue, `admit_token` resolved when it enters */
    KQVM_MAILBOX_OFFER_REFUSED,      /* the mailbox is full: not posted, its arguments freed */
    KQVM_MAILBOX_OFFER_HELD,         /* held by the arrival policy: kept out of the mailbox until released */
    KQVM_MAILBOX_OFFER_ARRIVAL_REFUSED   /* refused by the arrival policy: not posted, its arguments freed */
} kqvm_mailbox_offer_t;

/* The signal a message carries (`emit`): the type that declares it, and its rank. */
typedef struct kqvm_actor_signal {
    kqvm_type_id_t type;
    uint32_t rank;
    uint64_t epoch;     /* the subscriber's epoch when it subscribed: its message runs under that one only */
} kqvm_actor_signal_t;

/* An actor's epoch (kqvm_actor_t.epoch), which a restart writes and other threads read: a relaxed
 * atomic access, a volatile one under MSVC (its 64-bit accesses are untorn on 64-bit targets). */
static inline uint64_t kqvm_actor_epoch_of(const kqvm_actor_t* actor) {
#if defined(_MSC_VER)
    return *(volatile const uint64_t*)&actor->epoch;
#else
    return __atomic_load_n(&actor->epoch, __ATOMIC_RELAXED);
#endif
}

static inline void kqvm_actor_epoch_set(kqvm_actor_t* actor, uint64_t epoch) {
#if defined(_MSC_VER)
    *(volatile uint64_t*)&actor->epoch = epoch;
#else
    __atomic_store_n(&actor->epoch, epoch, __ATOMIC_RELAXED);
#endif
}

/* When `actor` last began a message (kqvm_actor_t.last_served_ns), relaxed: the worker that runs
 * it writes, the administration reads. */
static inline uint64_t kqvm_actor_last_served_of(const kqvm_actor_t* actor) {
#if defined(_MSC_VER)
    return *(volatile const uint64_t*)&actor->last_served_ns;
#else
    return __atomic_load_n(&actor->last_served_ns, __ATOMIC_RELAXED);
#endif
}

static inline void kqvm_actor_last_served_set(kqvm_actor_t* actor, uint64_t ns) {
#if defined(_MSC_VER)
    *(volatile uint64_t*)&actor->last_served_ns = ns;
#else
    __atomic_store_n(&actor->last_served_ns, ns, __ATOMIC_RELAXED);
#endif
}

/* Adds `ns` of a worker's time on `actor`'s message, and one message ended when `ended`. */
static inline void kqvm_actor_busy_add(kqvm_actor_t* actor, uint64_t ns, int ended) {
#if defined(_MSC_VER)
    *(volatile uint64_t*)&actor->busy_ns = actor->busy_ns + ns;
    if (ended) *(volatile uint64_t*)&actor->busy_messages = actor->busy_messages + 1u;
#else
    __atomic_store_n(&actor->busy_ns, __atomic_load_n(&actor->busy_ns, __ATOMIC_RELAXED) + ns, __ATOMIC_RELAXED);
    if (ended) {
        __atomic_store_n(&actor->busy_messages, __atomic_load_n(&actor->busy_messages, __ATOMIC_RELAXED) + 1u,
                         __ATOMIC_RELAXED);
    }
#endif
}

/* How long a caller refused for `actor`'s full mailbox is advised to wait, in milliseconds: the mean
 * time of its handlings times the `queued` messages, from 100 ms to 30 s; 1 s before any handling
 * ended. */
#define KQVM_ADVISED_DELAY_MIN_MS 100u
#define KQVM_ADVISED_DELAY_MAX_MS 30000u
#define KQVM_ADVISED_DELAY_UNMEASURED_MS 1000u
uint32_t kqvm_actor_advised_delay_ms(const kqvm_actor_t* actor, size_t queued);

/* The epoch a restart in place gives `actor`'s fresh instance, before its first message: the
 * runtime's, when it sets this hook; otherwise the next after the abandoned instance's. */
extern uint64_t (*kqvm_actor_epoch_hook)(kqvm_actor_t* actor);

/* A message of a method (not a lifecycle one), under the bound and the policy of the actor's
 * class (`[mailbox]`). Under "drop-oldest", the message that gave its place is returned in
 * `out_dropped`, unlinked: the caller fails its sender's wait and destroys it. `signal`, when
 * the message is one, is kept in the message; a full mailbox under "wait" refuses a signal, as
 * under "reject", and counts it: a signal never waits. NULL for every other message. `deadline_ns`:
 * the deadline its handling runs under (kqvm_actor_message_t.deadline_ns; 0 for none), `expire_ns`
 * the one past which it does not run (kqvm_actor_message_t.expire_ns). `trace`: its
 * trace (kqvm_actor_message_t.trace; NULL for none), which the message takes, freed on a failure. */
kqvm_mailbox_offer_t kqvm_actor_mailbox_offer(kqvm_actor_t* actor, uint64_t method_id, const kqvm_val_t* args,
                                            uint32_t arg_count, uint64_t sender_id, kqvm_actor_msg_kind_t kind,
                                            uint64_t correlation_id, uint64_t admit_token,
                                            kqvm_actor_message_t** out_dropped, const kqvm_actor_signal_t* signal,
                                            struct kqvm_call_context* ctx, struct kqvm_cancel_token* token,
                                            uint64_t deadline_ns, uint64_t expire_ns, char* trace);

/* Posts a message to the back of `actor`'s mailbox. Copies `args`
 * (`arg_count` kqvm_val_t) into a freshly allocated array owned by the
 * message -- the caller's own `args` buffer is not retained. Returns 0
 * on allocation failure (message or args copy), 1 on success.
 */
int kqvm_actor_mailbox_post(kqvm_actor_t* actor, uint64_t method_id, const kqvm_val_t* args,
                            uint32_t arg_count, uint64_t sender_id, kqvm_actor_msg_kind_t kind,
                            uint64_t correlation_id, uint32_t timer_name_idx, int is_lifecycle);

/* Same as kqvm_actor_mailbox_post, but ALSO makes the posted message
 * visible to `sched` (vm/dev 15.10's flake fix) -- the two must happen as
 * ONE atomic unit, not the plain "post, then separately call
 * kqvm_scheduler_schedule" sequence every call site used before: a
 * worker's own `has_more_mail` check (cpu.c) and this function's own
 * `pending++` both need `sched->mutex`, so as long as THIS function
 * holds it across BOTH the post and the `pending++`/enqueue, no worker
 * can ever observe the freshly-posted message (and decide there's
 * "more mail", self-requeuing on the strength of an increment that
 * hasn't happened yet) before the corresponding `pending++` is already
 * visible. The separate two-call sequence could not guarantee that
 * ordering -- `kqvm_actor_mailbox_post`'s own `mailbox_mutex` and
 * `kqvm_scheduler_schedule`'s own `sched->mutex` are different locks,
 * so a worker's `has_more_mail` read (itself synchronized only by
 * `mailbox_mutex`) could interleave between them, self-requeue on a
 * message whose OWN `pending++` was still pending (no pun intended),
 * decrement `pending` for it once processed, and leave that message's
 * own LATE `pending++` as a permanent, unrecoverable surplus once it
 * finally ran -- exactly the "drain() never returns" bug this closes.
 *
 * `sched` may be NULL (no concurrent scheduler active for this
 * registry) -- behaves exactly like a plain `kqvm_actor_mailbox_post` in
 * that case, no locking beyond what `kqvm_actor_mailbox_post` already
 * does itself. Returns 0/1 exactly like `kqvm_actor_mailbox_post`.
 */
/* Posts `Watcher.gone` (`method_id`, the watcher class's function) to `actor`: a message
 * with no sender, outside the mailbox's bound, carrying `mark`, the actor gone and why
 * (KQVM_GONE_*), and its `detail` (copied; NULL: empty). 0 when an allocation fails. The caller
 * schedules it. */
int kqvm_actor_mailbox_post_gone(kqvm_actor_t* actor, uint64_t method_id, uint64_t mark, uint64_t gone_actor,
                                uint8_t reason, const char* detail);

/* The deterministic mode's fault `reorder` (determinism.h): the message last posted to `actor`
 * overtakes some of the program's messages waiting before it -- it goes before the
 * (pick mod n)-th of the n after the runtime's last own message. */
void kqvm_actor_mailbox_reorder_last(kqvm_actor_t* actor, uint64_t pick);

int kqvm_actor_mailbox_post_and_schedule(struct kqvm_scheduler* sched, kqvm_actor_t* actor, uint64_t method_id,
                                         const kqvm_val_t* args, uint32_t arg_count, uint64_t sender_id,
                                         kqvm_actor_msg_kind_t kind, uint64_t correlation_id,
                                         uint32_t timer_name_idx, int is_lifecycle);

/* A call from another node posted to `actor` and scheduled, as kqvm_actor_mailbox_post_and_schedule:
 * without a sender nor a correlation of this process, its reply going back by `link` under the
 * caller's `remote_correlation` (remote.h), not run past `deadline_ns` (monotonic; 0 for none) nor once
 * `token` is cancelled (a reference taken over; NULL for none), under the call context `ctx` its
 * caller sent (the values it inherits; a reference taken over, NULL for none), with the wait chain
 * `chain` it came with and its caller's text `caller` (kqvm_actor_message_t.caller), both taken over
 * (NULL for none), its call id `call_id` (16 bytes) and its trace `trace` (taken over; NULL for none).
 * Its sender is `sender_id`: the proxy of the actor that sent it, when that actor has an identity,
 * KQVM_ACTOR_NO_SENDER otherwise.
 * It counts under the bound of the actor's class (`[mailbox] limit`) as a call of this process does,
 * and never waits for room nor takes another's: a full mailbox refuses it before it enters.
 * 1 posted; 0 when an allocation fails; KQVM_REMOTE_POST_FULL refused for a full mailbox,
 * `*retry_ms` the delay advised (kqvm_actor_advised_delay_ms). Unless posted, `args` stay the
 * caller's, `token` and `ctx` are released, `chain`, `caller` and `trace` freed. */
#define KQVM_REMOTE_POST_FULL (-1)
int kqvm_actor_mailbox_post_remote(struct kqvm_scheduler* sched, kqvm_actor_t* actor, uint64_t method_id,
                                  const kqvm_val_t* args, uint32_t arg_count, kqvm_actor_msg_kind_t kind, uint64_t link,
                                  uint64_t remote_correlation, uint64_t deadline_ns, struct kqvm_cancel_token* token,
                                  struct kqvm_call_context* ctx, char* chain, char* caller, const uint8_t* call_id,
                                  char* trace, uint64_t sender_id, uint32_t* retry_ms);
/* The same, not scheduled: the caller holds the scheduler's lock, or there is none. */
int kqvm_actor_mailbox_post_remote_unscheduled(kqvm_actor_t* actor, uint64_t method_id, const kqvm_val_t* args,
                                              uint32_t arg_count, kqvm_actor_msg_kind_t kind, uint64_t link,
                                              uint64_t remote_correlation, uint64_t deadline_ns,
                                              struct kqvm_cancel_token* token, struct kqvm_call_context* ctx,
                                              char* chain, char* caller, const uint8_t* call_id, char* trace,
                                              uint64_t sender_id, uint32_t* retry_ms);

/* Posts a message as kqvm_actor_mailbox_post does, with what an image's record of it holds: its
 * first arrival (ms since the epoch, 0 when not noted) and the bytes of its record from its
 * caller to its trace (`fields`, copied; NULL for none, written empty by a capture).
 * With `bound_epoch` (0: none), the message runs only while the actor's epoch is that one.
 * Returns 0/1 like kqvm_actor_mailbox_post. */
int kqvm_actor_mailbox_post_recorded(kqvm_actor_t* actor, uint64_t method_id, const kqvm_val_t* args,
                                   uint32_t arg_count, uint64_t sender_id, kqvm_actor_msg_kind_t kind,
                                   uint64_t correlation_id, uint32_t timer_name_idx, uint64_t first_arrival_ms, const uint8_t* fields,
                                   uint32_t fields_len, uint64_t bound_epoch,
                                   struct kqvm_call_context* ctx, struct kqvm_cancel_token* token);

/* Posts the firing of the timer `timer_name_idx` (its hook `method_id`, under `bound_epoch`, due
 * at `due_ns` on the monotonic clock). It goes at the end of the mailbox, but before the firings
 * already waiting there that are due later: timers due together run in the order of their
 * deadlines, whatever order they were posted in; it never overtakes another message. With
 * `once_queued`, the firing of a periodic timer, nothing is posted while a firing of that timer
 * under that epoch still waits in the mailbox: it stands for the periods missed, so that a slow
 * actor holds at most one and the messages behind it wait no longer than one run of the hook.
 * Returns 1 when posted, 0 when not (out of memory, or a firing already waiting). */
int kqvm_actor_mailbox_post_timer(kqvm_actor_t* actor, uint64_t method_id, uint32_t timer_name_idx,
                                  uint64_t first_arrival_ms, uint64_t bound_epoch, uint64_t due_ns, int once_queued);

/* kqvm_actor_mailbox_post_recorded, then `actor` scheduled, as kqvm_actor_mailbox_post_and_schedule. */
int kqvm_actor_mailbox_post_recorded_and_schedule(struct kqvm_scheduler* sched, kqvm_actor_t* actor, uint64_t method_id,
                                                const kqvm_val_t* args, uint32_t arg_count, uint64_t sender_id,
                                                kqvm_actor_msg_kind_t kind, uint64_t correlation_id,
                                                uint32_t timer_name_idx, uint64_t first_arrival_ms, const uint8_t* fields,
                                                uint32_t fields_len, uint64_t bound_epoch,
                                   struct kqvm_call_context* ctx, struct kqvm_cancel_token* token);

/* Pops the message at the front of `actor`'s mailbox (FIFO -- oldest
 * posted first), transferring ownership to the caller. The caller must
 * free the returned message's `args` array (pal_free) and the message
 * itself (kqvm_actor_message_destroy) once done with it. Returns NULL if
 * the mailbox is empty.
 */
kqvm_actor_message_t* kqvm_actor_mailbox_pop(kqvm_actor_t* actor);

/* Frees a message returned by kqvm_actor_mailbox_pop (its args array,
 * then the message itself). Never call this on a message still linked
 * into a mailbox.
 */
void kqvm_actor_message_destroy(kqvm_actor_message_t* msg);

/* Drains every registered actor's mailbox to completion: repeatedly
 * scans `reg` for an actor with a pending message, pops and runs
 * exactly one (run-to-completion, on that actor's own CPU/heap --
 * never a worker thread; see this function's own implementation
 * comment in cpu.c for why single-threaded is its deliberate
 * scope), and loops again until a full pass finds nothing left to do
 * (a message handler can itself ACTOR_SPAWN/ACTOR_CALL, posting MORE
 * work a single pass would miss). It runs what ACTOR_SPAWN/ACTOR_CALL
 * POSTED on the calling thread, one message at a time; the real
 * (multi-threaded) concurrent scheduler is kqvm_scheduler_t, further
 * below.
 *
 * `main.c` calls this once, after the root program's own kqvm_cpu_run
 * returns, for a program with NO concurrent scheduler active (`reg->
 * scheduler == NULL`). ACTOR_CALL_WAIT/FUTURE_WAIT's own
 * synchronous-drain path (kqvm_actor_scheduler_run_until, rt_hooks.c) is what
 * root's own blocking calls use in that configuration, so nothing is
 * lost by draining whatever's left strictly after root finishes rather
 * than interleaving.
 *
 * Deliberately kept as its OWN single-threaded mechanism rather than
 * folded into kqvm_scheduler_t below -- the tests built against it run
 * it directly, and it is a genuinely simpler, still-correct choice for a caller
 * that doesn't need real concurrency (nothing about draining a mailbox
 * synchronously on the calling thread is WRONG, just not parallel).
 */
void kqvm_actor_scheduler_run(kqvm_actor_registry_t* reg);

/* ---- Concurrent scheduler ----------------------------------------------
 * A real, additive worker-pool mechanism proving actors' fire-and-
 * forget messages (ACTOR_SPAWN's lifecycle posts, ACTOR_CALL) actually
 * run CONCURRENTLY on separate OS threads -- true multi-core
 * parallelism, not just interleaved concurrency: no global lock
 * serializes the interpreter, and each actor
 * owns its heap, so two actors' messages really run at the same
 * time.
 *
 * main.c runs every program's actors on it. ACTOR_CALL_WAIT/FUTURE_WAIT
 * called from inside a message handler running on one of THIS
 * scheduler's own worker threads does not race another worker over the
 * SAME target mailbox: a worker-dispatched actor's own blocking call yields
 * (kqvm_cpu_request_yield) and registers as a waiter
 * (kqvm_actor_registry_register_waiter) instead of draining synchronously,
 * so the worker that was running it is freed to service OTHER actors in
 * the meantime; whichever thread eventually resolves (or fails) that
 * correlation (kqvm_actor_registry_complete_reply, actor.c) writes the
 * reply directly into the waiting CPU's own register and re-schedules it
 * (kqvm_scheduler_wake) to resume EXACTLY where it yielded
 * (kqvm_actor_resume_message, rt_hooks.c) -- kqvm_cpu_t already being a complete
 * continuation (KQVM_STATUS_YIELDED's own doc comment, cpu.h) is what
 * makes "resume" this simple. Root's own blocking call uses a THIRD,
 * genuinely different mechanism once a concurrent scheduler is active
 * (kqvm_actor_registry_wait_reply_blocking -- a real OS condvar wait, safe
 * specifically because root's own CPU, unlike an actor's, is never
 * multiplexed across a worker pool) rather than either the old drain or
 * the new yield path: "only the root actor blocks" holds, with a
 * real OS-level blocking
 * wait instead of a drain that would now race workers over the same
 * mailboxes.
 */
typedef struct kqvm_scheduler {
    kqvm_actor_registry_t* registry; /* not owned -- must outlive this scheduler */

    /* Guards run_queue_head/tail, `pending`, and `shutdown` below, plus
     * every actor's sched_queued/sched_running/sched_blocked/
     * sched_resume_pending (part of kqvm_actor_t, but conceptually owned
     * by whichever scheduler dispatches it).
     * A worker's own post-message step additionally acquires the
     * finished actor's OWN mailbox_mutex, nested INSIDE this one --
     * see kqvm_actor_t's own mailbox_mutex doc comment for why that
     * fixed order (this mutex first, a mailbox_mutex second, never the
     * reverse anywhere in the codebase) is what keeps the two lock
     * kinds deadlock-free.
     */
    pal_mutex_t* mutex;
    pal_cond_t* cond; /* run-queue non-empty, OR shutdown requested, OR drain's wait condition (pending reached 0) */
    /* The workers alone wait on this one: run-queue non-empty or shutdown. One worker is woken
     * per enqueue -- a broadcast on `cond` woke them all, each took the mutex and slept again:
     * an actor round trip cost 20 us under macOS, 3.5 with this. */
    pal_cond_t* work_cond;

    kqvm_actor_t* run_queue_head;
    kqvm_actor_t* run_queue_tail;

    size_t pending; /* posted-but-not-yet-fully-processed message count; drain waits for it to reach 0 */
    int shutdown;

    pal_thread_t** workers;
    size_t worker_count;
} kqvm_scheduler_t;

/* Initializes `sched` to dispatch actors registered in `reg` (not
 * owned -- must outlive `sched`). No worker threads exist yet; call
 * kqvm_scheduler_start to spawn them. Returns 0 on allocation failure
 * (mutex/cond creation).
 *
 * Deliberately does NOT set `reg->scheduler` itself (vm/dev 15.6, named
 * pools) -- `kqvm_scheduler_t` no longer means "the one scheduler for
 * this registry", a NAMED pool (`kqvm_actor_registry_get_or_create_pool`,
 * below) is exactly this same type, just not the DEFAULT one. The
 * caller that wants `sched` to BE the registry's default (main.c, and
 * every test that only ever needs one scheduler) must set
 * `reg->scheduler = sched` itself after a successful init -- the single
 * switch every actor-family opcode handler still checks to decide "is a
 * concurrent scheduler active for this registry AT ALL" (any pool
 * existing implies registry-wide concurrency, whether or not it's the
 * default one an individual actor happens to run on).
 */
int kqvm_scheduler_init(kqvm_scheduler_t* sched, kqvm_actor_registry_t* reg);

/* Spawns `worker_count` worker threads (>= 1), each looping: wait for a
 * runnable actor, either resume its already-in-flight message
 * (kqvm_actor_resume_message, if `sched_resume_pending`) or pop and run
 * one of its mailbox messages to completion (kqvm_actor_run_one_message)
 * -- either can itself yield instead of finishing (vm/dev 15.9), in
 * which case the actor is parked (`sched_blocked`) rather than released
 * -- then release it (re-queueing it if more mail arrived meanwhile),
 * repeat -- until kqvm_scheduler_shutdown is called and the run-queue is
 * empty. Returns 0 on failure (thread creation) -- some workers may have
 * started; kqvm_scheduler_shutdown still cleans them up correctly either
 * way.
 */
int kqvm_scheduler_start(kqvm_scheduler_t* sched, size_t worker_count);

/* Wakes a worker-dispatched actor blocked on its own ACTOR_CALL_WAIT/
 * FUTURE_WAIT (vm/dev 15.9) once the correlation it registered
 * (kqvm_actor_registry_register_waiter) resolves or fails -- called ONLY
 * by kqvm_actor_registry_complete_reply (actor.c), from whichever thread
 * that turns out to be, never directly by an opcode handler. Clears
 * `actor->sched_blocked`, sets `actor->sched_resume_pending` (so the
 * worker that dequeues it next calls kqvm_actor_resume_message instead of
 * popping a fresh mailbox message), then enqueues it exactly like
 * kqvm_scheduler_schedule -- MINUS that function's own `pending++`: this
 * is the SAME unit of work that was already counted when the message
 * that's now blocked was first scheduled, not a new one, so drain()
 * must not see it twice.
 */
void kqvm_scheduler_wake(kqvm_scheduler_t* sched, kqvm_actor_t* actor);

/* Wakes `actor` from the wait of correlation `wake_id` (its `wait_wake_id`), and from that
 * wait only, with no outcome: the wake of those any reply wakes
 * (kqvm_actor_registry_wake_peek_waiters), which nothing claims first in the registry and which
 * can come once that wait is over -- the actor may by then run on, or wait for something else.
 * Parked on that wait, it is queued for its resume; running, the wake is noted
 * (`sched_wake_asked_id`) and its worker decides as it files the actor; in any other case, or
 * parked on another wait, nothing is done.
 */
void kqvm_scheduler_wake_wait(kqvm_scheduler_t* sched, kqvm_actor_t* actor, uint64_t wake_id);

/* Ends the wait of `actor` with `outcome`, from the thread that claimed the waiter: posted and the
 * actor woken on `sched`, its CPU written by the worker that takes it. `sched` NULL (no worker
 * dispatches it): written at once. */
void kqvm_actor_end_wait(kqvm_scheduler_t* sched, kqvm_actor_t* actor, const kqvm_wait_outcome_t* outcome);

/* Ends by its deadline the wait of correlation `wake_id` (the actor's `wait_wake_id`), and that
 * wait only: kqvm_actor_end_wait for a claim that does not say where the actor is. The actor of
 * a `_timeout` await is also woken by the replies of any actor, so its deadline can find it
 * running -- on the way to park on that wait, or past the await -- or queued for its resume.
 * Parked on that wait, or queued for its resume from it, the outcome is posted; running, the
 * end is noted (`sched_timeout_asked_id`) and its worker posts it as it files the actor on
 * that wait, or drops it. The CPU is written by the worker that takes the actor, as for any
 * end of a wait. `sched` NULL: written at once.
 */
void kqvm_actor_end_wait_timed_out(kqvm_scheduler_t* sched, kqvm_actor_t* actor, uint64_t wake_id);

/* Blocks the calling thread until every posted message has been fully
 * processed (`pending` reaches 0) AND no external work is pending --
 * external work meaning armed timers
 * (vm/dev 15.15): `sched->registry->timers` (NULL-safe -- no
 * timer manager wired means no external work by definition) reports
 * whether ANY timer is armed anywhere in the registry, not just for
 * actors this particular scheduler happens to dispatch: there is ONE
 * timer manager per runtime, not one per pool (an un-
 * cancelled periodic timer keeps the whole program alive indefinitely
 * by design, not just the pool it happens to be armed on). Safe to
 * call from a thread that is NOT one of this scheduler's own workers
 * (root, typically); calling it from inside a worker's own message
 * handler would deadlock (that worker can never become idle while
 * blocked here) -- not a new restriction this scheduler invents, the
 * same "only root blocks" boundary kqvm_scheduler_t's own file comment
 * already states.
 */
void kqvm_scheduler_drain(kqvm_scheduler_t* sched);

/* The deterministic mode (determinism.h), where no worker, timer or restart thread runs. One step
 * of the program: what is due fired, else one actor's step among the ready ones drawn from the
 * seed, else the virtual clock moved to the next deadline, or to `limit_ns` when that comes first
 * (UINT64_MAX: no limit). 1 when the step did something; 2 when only the outside can end the
 * wait (a blocking call in flight: kqvm_det_external_pending), the clock left to kqvm_det_wait,
 * which moves it with the machine's; 0 when nothing can ever happen. */
int kqvm_det_step(kqvm_actor_registry_t* reg, uint64_t limit_ns);

/* A wait under the deterministic mode, until `deadline_ns` (0: none): one step; when none can be
 * made, the run ends with status 1 and a message naming the seed -- a program that would wait
 * forever. */
void kqvm_det_wait(kqvm_actor_registry_t* reg, uint64_t deadline_ns);

/* kqvm_det_wait for a waiter that checked its condition under `reg->mutex` and read
 * `reg->reply_generation` then (`seen`): its real wait for the outside does not begin when a change
 * was announced since, which would otherwise be missed and waited out to the end of the slice. */
void kqvm_det_wait_since(kqvm_actor_registry_t* reg, uint64_t deadline_ns, uint64_t seen);

/* Signals every worker to exit once its current message (if any) and
 * the run-queue are both finished, then joins all of them. Safe to
 * call even if kqvm_scheduler_start was never called (no-op) or only
 * partially succeeded.
 */
void kqvm_scheduler_shutdown(kqvm_scheduler_t* sched);

/* Frees `sched`'s own mutex/cond/worker-handle array. Call after
 * kqvm_scheduler_shutdown -- never while workers might still be
 * running.
 */
void kqvm_scheduler_destroy(kqvm_scheduler_t* sched);

/* ---- Actor timers (vm/dev 15.15, ACTOR_SCHEDULE_TIMER/_ONCE/_CANCEL_
 * TIMER/_CANCEL_ALL_TIMERS/_HAS_TIMER + the background firing thread) ---
 * Single background thread + min-heap keyed by absolute monotonic
 * deadline. Cancellation
 * is LAZY (an entry is flagged `cancelled`, removed from the linear
 * `active[]` index, and the run loop discards it whenever it's next
 * popped off the heap top rather than searched for and spliced out) --
 * an O(active count) linear scan for schedule/cancel/has, matching this
 * codebase's own established "linear scan over a small expected count,
 * revisit if it ever matters" convention (kqvm_actor_registry_t's own
 * `actors`/`named_pools`/`pending_replies`). A fired timer posts a
 * completely ordinary message (`kqvm_actor_mailbox_post_and_schedule`,
 * `is_lifecycle=1`) -- it NEVER bypasses the mailbox queue, runs in
 * normal FIFO order against whatever else that actor has pending, same
 * as every other message.
 */

/* USER: an ordinary named timer (`ACTOR_SCHEDULE_TIMER`/`_ONCE`) -- fires
 * by posting `onTimer(name)`, tracked in `active[]`/`has_armed`.
 * INTERNAL_WAIT: a private, unnamed, always-one-shot deadline used ONLY
 * to bound a `actor_await_all_timeout`/`_any_timeout` worker-side wait
 * -- fires by trying to claim a
 * SPECIFIC correlation's own waiter slot (`kqvm_actor_registry_
 * timeout_waiter`) instead of posting anything, and is NEVER tracked in
 * `active[]`/`has_armed` at all: it has nothing to do with the
 * program's own quiescence (an ordinary blocking-call timeout, not a
 * user-visible scheduled behavior) and must never collide with a
 * user's own same-named timer (a completely separate mechanism, not
 * sharing `active[]`'s own name-keyed lookup at all).
 */
typedef enum kqvm_timer_entry_kind {
    KQVM_TIMER_KIND_USER,
    KQVM_TIMER_KIND_INTERNAL_WAIT,
    /* the `within` of a reply call: kqvm_actor_registry_expire_reply, as INTERNAL_WAIT never
     * tracked in active[] nor cancelled (a reply that came first leaves it nothing to do) */
    KQVM_TIMER_KIND_REPLY_DEADLINE,
    /* the deterministic mode's `sleep` of an actor: kqvm_actor_registry_resolve_native_reply on the
     * blocking call's correlation, as its background thread would; as INTERNAL_WAIT, never tracked
     * in active[] */
    KQVM_TIMER_KIND_NATIVE_DONE,
    /* the deterministic mode's fault `delay`: a message held until its deadline, then posted
     * (kqvm_actor_deliver_delayed); counted in `in_flight` while held, so that the program's end
     * waits for it */
    KQVM_TIMER_KIND_DELIVER
} kqvm_timer_entry_kind_t;

/* One armed timer. Mutated IN PLACE for a periodic re-arm (deadline/seq
 * updated, heap position re-sifted) rather than replaced -- `active[]`
 * (below) holds the SAME pointer for as long as the timer stays armed,
 * so a concurrent cancel/has lookup by (actor_id, name) is never
 * mid-flight against a freed entry.
 */
typedef struct kqvm_timer_entry {
    kqvm_timer_entry_kind_t kind;
    uint64_t actor_id;
    uint32_t name_idx;        /* USER only -- index into the interned-name table; never 0 */
    uint64_t correlation_id;  /* INTERNAL_WAIT only -- which correlation this deadline bounds */
    uint64_t interval_ms;     /* USER only */
    int periodic;             /* USER only -- INTERNAL_WAIT is always one-shot */
    uint64_t deadline_ns; /* absolute, pal_time_monotonic_ns()'s own clock */
    uint64_t seq;         /* tie-breaker so heap comparisons never need to inspect the rest of the entry */
    int cancelled;        /* USER only -- INTERNAL_WAIT is never lazily cancelled, see its own kind doc comment */
    uint64_t epoch;       /* USER only -- the epoch of the instance that armed it (kqvm_actor_t.epoch) */
    uint64_t manual_deadline_ns; /* USER only, the manager's clock manual: its deadline on that clock */
    void* payload;        /* DELIVER only -- the message held (kqvm_actor_deliver_delayed); NULL otherwise */
} kqvm_timer_entry_t;

typedef struct kqvm_timer_manager {
    struct kqvm_actor_registry* registry; /* not owned -- must outlive this manager; used to look up/fire actors */

    pal_mutex_t* mutex;
    pal_cond_t* cond; /* heap non-empty-or-changed, OR shutdown requested, OR the soonest deadline arrived */

    kqvm_timer_entry_t** heap; /* binary min-heap by (deadline_ns, seq), array of OWNED entries */
    size_t heap_count;
    size_t heap_capacity;

    kqvm_timer_entry_t** active; /* linear index of every currently-armed (non-cancelled) entry, for schedule/cancel/has -- same pointers as `heap` holds, never separately owned */
    size_t active_count;
    size_t active_capacity;

    /* Count of one-shot fires currently BETWEEN "removed from `active`"
     * and "the message it posts has actually landed" -- closes the same
     * atomicity gap the scheduler closes by holding its mutex across a
     * post and its `pending++`, but WITHOUT holding `mutex` across the
     * actual post: holding it there deadlocks -- kqvm_scheduler_drain
     * acquires `sched->mutex` then this manager's `mutex` (via
     * has_armed), while a fire holding THIS `mutex` would then acquire
     * `sched->mutex` (via the post) -- a real lock-ordering cycle, hit
     * in about half the runs of the actor timer KQA test program; no
     * unit test in this directory races drain() against a fire this
     * tightly. `kqvm_timer_manager_has_armed`
     * (below) reports armed while EITHER `active_count > 0` (a periodic
     * timer, or a one-shot not yet due) OR `in_flight > 0` (a one-shot
     * already removed from `active` but whose message hasn't posted
     * yet) -- so drain() can never observe "nothing armed, nothing
     * pending" in the gap between the two. A periodic timer's own re-arm
     * never touches this counter: `active_count` never drops for it in
     * the first place.
     */
    size_t in_flight;

    uint64_t next_seq;
    int running;
    /* The test bench's clock of the user timers (Actor Mesh 9.6 rule 10): 0, the real monotonic
     * clock; 1, `manual_now_ns`, moved by kqvm_timer_manager_advance only. The other deadlines -- an
     * `await`'s, a reply's -- keep the real clock. */
    int manual;
    uint64_t manual_now_ns;
    /* Set for good by the shutdown at the end of the program: what is
     * scheduled after it is ignored (an `onStop` is the last code of an
     * actor, nothing can serve a timer or a restart it asks for). */
    int shut_down;
    pal_thread_t* thread;

    /* Interned timer-NAME pool (deduplicated by byte content): a fired
     * timer's own `kqvm_actor_message_t.timer_name_idx` indexes here, not
     * into a raw copy carried on the message itself -- keeps the message
     * struct a fixed, cheap-to-copy size and lets the SAME already-
     * resolved index be compared for schedule/cancel/has without ever
     * re-copying the name bytes. Index 0 is never assigned (reserved as
     * `kqvm_actor_message_t.timer_name_idx`'s own "not a timer message"
     * sentinel) -- interning starts at 1.
     */
    char** names;         /* owned copies, index-aligned with `name_lens` */
    uint32_t* name_lens;
    uint32_t name_count;
    uint32_t name_capacity;
} kqvm_timer_manager_t;

/* Initializes `tm` to fire timers for actors registered in `reg` (not
 * owned -- must outlive `tm`). No background thread exists yet; call
 * kqvm_timer_manager_start to spawn it. Does NOT set `reg->timers` itself
 * (same reasoning as kqvm_scheduler_init's own doc comment) -- the caller
 * that wants `tm` to be THE timer manager for `reg` (main.c, and every
 * test that cares about timers at all) must set `reg->timers = tm`
 * itself after a successful init. Returns 0 on allocation failure
 * (mutex/cond creation).
 */
int kqvm_timer_manager_init(kqvm_timer_manager_t* tm, struct kqvm_actor_registry* reg);

/* Spawns the single background firing thread. Returns 0 on failure
 * (thread creation).
 */
int kqvm_timer_manager_start(kqvm_timer_manager_t* tm);

/* Arms (or replaces, if `name` was already armed for `actor_id`) a
 * periodic (`scheduleTimer`, `periodic=1`) or one-shot (`scheduleOnce`,
 * `periodic=0`) timer. `interval_ms` is the period (periodic) or delay
 * (one-shot); the first fire is always after `interval_ms` (no separate
 * initial-delay parameter -- the VM opcodes carry only one interval
 * operand, as ACTOR_SCHEDULE_TIMER/
 * _ONCE's own handlers call this). `name`/`name_len` need not be
 * NUL-terminated (a raw STR_VALUE payload slice); interned (deduplicated
 * by content) into `tm`'s own name table -- see that field's own doc
 * comment above. Returns 0 on allocation failure; 1 on success.
 */
int kqvm_timer_manager_schedule(kqvm_timer_manager_t* tm, uint64_t actor_id, const uint8_t* name,
                                uint32_t name_len, uint64_t interval_ms, int periodic);

/* Same, the first fire coming after `first_ms` instead of `interval_ms`
 * (`scheduleTimer(name, intervalMs, initialDelay)`, the
 * actor_schedule_timer_delayed native). */
/* Holds `actor` at rest, between two messages, for another thread to read its heap: no worker
 * runs it and no post enqueues it until released (the mail that comes meanwhile waits in its
 * mailbox). 0 when it is not at rest -- running, in the middle of a message (an `await`),
 * restarting, stopping or gone: the caller tries again later. */
int kqvm_scheduler_hold(kqvm_scheduler_t* sched, kqvm_actor_t* actor);
/* Releases a held actor: queued again when mail waits. */
void kqvm_scheduler_release_hold(kqvm_scheduler_t* sched, kqvm_actor_t* actor);
/* Holds `actor` parked on a wait for one reply (`acallw`, `fwait`), its reply not come yet, for
 * another thread to read its heap and its frames: a reply that comes meanwhile is kept and
 * resumes it when released. 0 when it is not parked so. */
int kqvm_scheduler_hold_waiting(kqvm_scheduler_t* sched, kqvm_actor_t* actor);
/* Releases an actor held by kqvm_scheduler_hold_waiting: resumed when its reply came
 * meanwhile, parked again otherwise. */
void kqvm_scheduler_release_waiting(kqvm_scheduler_t* sched, kqvm_actor_t* actor);

int kqvm_timer_manager_schedule_delayed(kqvm_timer_manager_t* tm, uint64_t actor_id, const uint8_t* name,
                                        uint32_t name_len, uint64_t interval_ms, int periodic, uint64_t first_ms);
/* The one-shot user timer `name` of `actor_id`, its deadline `late_ms` milliseconds past already:
 * fired at once, posted by the calling thread -- the arming actor's -- to that actor's mailbox
 * before it returns, so that timers already due when armed are all in the mailbox, in the order
 * of their deadlines, before the actor's next message. It replaces a timer of that name. Under
 * the deterministic mode or the test bench's clock, armed as kqvm_timer_manager_schedule_late
 * does. Returns 0 when an allocation fails. */
int kqvm_timer_manager_fire_due(kqvm_timer_manager_t* tm, uint64_t actor_id, const uint8_t* name, uint32_t name_len,
                                uint64_t late_ms);
/* As kqvm_timer_manager_schedule_delayed, the deadline `late_ms` milliseconds past already: it fires at
 * once, and a periodic timer keeps the grid of that deadline (an image's timer whose deadline went
 * by while it slept, doc/format/image.md section 5). */
int kqvm_timer_manager_schedule_late(kqvm_timer_manager_t* tm, uint64_t actor_id, const uint8_t* name,
                                     uint32_t name_len, uint64_t interval_ms, int periodic, uint64_t late_ms);
/* The user timers on the test bench's clock from now on, stopped where the real one is: they fire
 * only as kqvm_timer_manager_advance moves it. */
void kqvm_timer_manager_set_manual(kqvm_timer_manager_t* tm);
/* Moves the test bench's clock `ms` milliseconds on: the user timers then due fire, in the order of
 * their deadlines. Nothing on the real clock. */
void kqvm_timer_manager_advance(kqvm_timer_manager_t* tm, uint64_t ms);

/* Posts `onStop` to every actor still alive, on its own scheduler: the end
 * of the program, so every actor sees its onStop. The caller
 * drains afterwards. */
void kqvm_actor_registry_broadcast_stop(kqvm_actor_registry_t* reg);

/* Cancels the named timer for `actor_id` if armed (lazy -- flags the
 * entry, removes it from `active[]`; the run loop discards it once
 * popped off the heap). Returns 1 if it existed, 0 if not (a no-op,
 * so `cancelTimer` on an unknown name is harmless).
 */
int kqvm_timer_manager_cancel(kqvm_timer_manager_t* tm, uint64_t actor_id, const uint8_t* name, uint32_t name_len);

/* Cancels every timer armed for `actor_id`. Returns the count cancelled. */
uint32_t kqvm_timer_manager_cancel_all(kqvm_timer_manager_t* tm, uint64_t actor_id);

/* Whether the named timer is currently armed for `actor_id`. */
int kqvm_timer_manager_has(kqvm_timer_manager_t* tm, uint64_t actor_id, const uint8_t* name, uint32_t name_len);

/* The timers armed for `actor_id` (its named timers, not the deadlines of its waits). */
uint32_t kqvm_timer_manager_count(kqvm_timer_manager_t* tm, uint64_t actor_id);

/* The messages `sender_id` sent that wait in a mailbox (those waiting for room included), not yet
 * run: every actor's mailbox walked under its own lock, the registry's only while it is listed. */
size_t kqvm_actor_registry_count_sent(kqvm_actor_registry_t* reg, uint64_t sender_id);

/* What a program reads of itself (lang.vm.metrics): the heaps held, the root's and each
 * actor's not given back yet; the stops for a collection of every heap since the start, the
 * actors stopped included; the actors alive, the root aside; the messages waiting in the
 * mailboxes, those waiting for room included. Counters other threads write, read relaxed: a
 * statistic, each actor read under its own lock, not one instant of the whole program. */
typedef struct kqvm_vm_metrics {
    uint64_t heap_size;
    uint64_t heap_used;
    uint64_t gc_count;
    uint64_t gc_time_ns;
    uint64_t gc_pause_max_ns;
    uint32_t actors;
    uint32_t heaps_held;
    uint64_t mailbox_total;
    uint32_t mailbox_max;
    /* The links of the process since it started (kqvm_link_counts, kqvm_remote_*_dropped): 0 in
     * an actor's own share. */
    uint64_t link_sent;
    uint64_t link_received;
    uint64_t link_refused[8];   /* by the REFUSAL's reason, 1 (the right) to 8 (a frozen value without room) */
    uint64_t link_expired_dropped;
    uint64_t link_late_dropped;
    uint64_t link_opened;
    uint64_t link_lost;
} kqvm_vm_metrics_t;

/* Fills `out` for the program `cpu` runs in; 0 when the list of actors could not be copied
 * (no memory), `out` then counting the root alone. */
int kqvm_vm_metrics_collect(kqvm_cpu_t* cpu, kqvm_vm_metrics_t* out);

/* Fills `out` for the calling actor alone (lang.vm.own), its share of the program's: its heap,
 * its collections, the messages waiting in its mailbox; `actors` and `heaps_held` 1, itself and
 * the heap it holds. The root is aside in the program's counts: 0 for both, and no mailbox. */
void kqvm_vm_metrics_own(kqvm_cpu_t* cpu, kqvm_vm_metrics_t* out);

/* Arms a private, unnamed, one-shot `KQVM_TIMER_KIND_INTERNAL_WAIT` entry
 * (the deadline of a _timeout await) that, once due, tries to claim
 * `correlation_id`'s own waiter slot for `actor_id`
 * (kqvm_actor_registry_timeout_waiter) instead of posting a message --
 * see that kind's own doc comment for why it is never tracked in
 * `active[]`/`has_armed` at all. Never lazily cancelled once armed (no
 * `kqvm_timer_manager_cancel` equivalent exists for this kind) -- see
 * `kqvm_actor_t.await_timer_armed`'s own doc comment (actor.h) for why
 * that is fine: whichever of "resolves normally" or "this deadline
 * fires" happens first wins the race, and the other is simply a safe,
 * harmless no-op once it gets there. Returns 0 on allocation failure; 1
 * on success.
 */
int kqvm_timer_manager_arm_internal_wait(kqvm_timer_manager_t* tm, uint64_t actor_id, uint64_t correlation_id,
                                         uint64_t deadline_ns);

/* Arms the deadline of a reply call's `within` (KQVM_TIMER_KIND_REPLY_DEADLINE) for
 * `correlation_id`. Returns 0 on allocation failure; 1 on success (nothing is armed once the
 * manager is shut down: the program ends). */
int kqvm_timer_manager_arm_reply_deadline(kqvm_timer_manager_t* tm, uint64_t correlation_id, uint64_t deadline_ns);

/* Arms the end of a blocking native call made under the deterministic mode
 * (KQVM_TIMER_KIND_NATIVE_DONE) for `correlation_id`, at `deadline_ns` on the virtual clock. Returns
 * 0 on allocation failure, 1 on success. */
int kqvm_timer_manager_arm_native_done(kqvm_timer_manager_t* tm, uint64_t correlation_id, uint64_t deadline_ns);

/* Arms the delivery of a message held by the fault `delay` (KQVM_TIMER_KIND_DELIVER), at
 * `deadline_ns` on the virtual clock; the manager owns `delivery` from then on. 0 on allocation
 * failure (the caller still owns it). */
int kqvm_timer_manager_arm_delivery(kqvm_timer_manager_t* tm, void* delivery, uint64_t deadline_ns);

/* A message held by the fault `delay`, posted now -- or, its target gone, its arguments dropped
 * and the reply its caller waits for failed (actor_glue.c). Frees `delivery`. With `post` 0, only
 * that: the program ends with it still held. */
void kqvm_actor_deliver_delayed(struct kqvm_actor_registry* reg, void* delivery, int post);

/* Whether ANY timer is armed anywhere in `tm` -- the external-work half
 * of kqvm_scheduler_drain's own quiescence predicate (vm/dev 15.15). NULL-
 * safe: a NULL `tm` (no timer manager configured for this registry at
 * all) reports 0, matching the NULL-by-default convention `reg->timers`
 * itself already establishes.
 */
int kqvm_timer_manager_has_armed(kqvm_timer_manager_t* tm);

/* Resolves `name_idx` (as carried on a fired kqvm_actor_message_t) back
 * to its interned bytes/length -- used by kqvm_actor_begin_message
 * (cpu.c) to materialise a fired timer's own `name` argument as a real
 * Koloq STRING, lazily, on the RECEIVING actor's own heap (never the
 * timer thread's -- see kqvm_timer_manager_t's own file comment). Returns
 * 0 if `name_idx` is out of range (0, the "not a timer message"
 * sentinel, or otherwise never interned by this manager) -- shouldn't
 * happen for a message this same manager posted itself.
 */
int kqvm_timer_manager_get_name(kqvm_timer_manager_t* tm, uint32_t name_idx, const uint8_t** out_name,
                                uint32_t* out_name_len);

/* Signals the background thread to exit (clearing every pending/armed
 * timer first -- matches kqvm_scheduler_shutdown's own "stop now, don't
 * drain first" semantics) and joins it. Safe to call even if
 * kqvm_timer_manager_start was never called.
 */
void kqvm_timer_manager_shutdown(kqvm_timer_manager_t* tm);

/* Frees `tm`'s own mutex/cond/heap/active-index/interned-name storage.
 * Call after kqvm_timer_manager_shutdown -- never while the background
 * thread might still be running.
 */
void kqvm_timer_manager_destroy(kqvm_timer_manager_t* tm);

/* ---- Deferred/backoff supervised restarts (vm/dev 16.6) --------------------
 * A single background thread firing one-shot deadlines, deliberately
 * mirroring `kqvm_timer_manager_t`'s own architecture (min-heap of
 * deadlines, same lock/condvar wake pattern) rather than inventing a
 * different shape for what is structurally the same problem. A
 * separate thread rather than the timer manager itself,
 * because: a
 * `[restart].backoff` delay must happen before a supervised actor's
 * fresh instance is created, but no worker thread may block waiting it
 * out (the scheduler's own core invariant), and the timer manager above
 * is mailbox-oriented (it always posts a message to a LIVE actor) --
 * there is no live instance to message yet while the crashed one is
 * mid-replacement.
 *
 * Deliberately NOT a generic callback scheduler (no arbitrary
 * closure per entry): C has no closures, and
 * there is exactly ONE use site (completing a specific actor's
 * restart), so each entry just carries the actor pointer plus the
 * already-materialized reason string directly -- simpler than a
 * generic callback while solving the identical problem.
 */
typedef struct kqvm_restart_entry {
    struct kqvm_actor* actor; /* not owned -- the registry owns every actor's own lifetime */
    char reason[128];
    uint32_t reason_len;
    uint64_t deadline_ns; /* absolute, pal_time_monotonic_ns()'s own clock */
    uint64_t seq;         /* tie-breaker so heap comparisons never need to inspect the rest of the entry */
} kqvm_restart_entry_t;

typedef struct kqvm_restart_scheduler {
    struct kqvm_actor_registry* registry; /* not owned -- must outlive this scheduler */

    pal_mutex_t* mutex;
    pal_cond_t* cond; /* heap non-empty-or-changed, OR shutdown requested, OR the soonest deadline arrived */

    kqvm_restart_entry_t** heap; /* binary min-heap by (deadline_ns, seq), array of OWNED entries */
    size_t heap_count;
    size_t heap_capacity;

    /* Count of scheduled-but-not-yet-FULLY-completed restarts (armed, OR
     * popped off the heap but still mid-kqvm_actor_restart_complete) --
     * stays >0 across the ENTIRE window a deferred restart is
     * outstanding, not just while it sits in `heap`, mirroring
     * `kqvm_timer_manager_t.in_flight`'s own reasoning (actor.h) for the
     * identical atomicity requirement: `kqvm_scheduler_drain` must never
     * observe "nothing pending" between a deadline firing and its
     * restart's own lifecycle messages actually landing.
     */
    size_t pending;

    uint64_t next_seq;
    int running;
    /* Set for good by the shutdown at the end of the program: what is
     * scheduled after it is ignored (an `onStop` is the last code of an
     * actor, nothing can serve a timer or a restart it asks for). */
    int shut_down;
    pal_thread_t* thread;
} kqvm_restart_scheduler_t;

/* Initializes `rs` to complete deferred restarts for actors registered
 * in `reg` (not owned -- must outlive `rs`). No background thread exists
 * yet; call kqvm_restart_scheduler_start to spawn it. Does NOT set
 * `reg->restarts` itself (same reasoning as kqvm_scheduler_init/
 * kqvm_timer_manager_init's own doc comments) -- the caller that wants
 * `rs` to be THE restart scheduler for `reg` (main.c, and any test that
 * cares about backoff at all) must set `reg->restarts = rs` itself after
 * a successful init. Returns 0 on allocation failure (mutex/cond
 * creation).
 */
int kqvm_restart_scheduler_init(kqvm_restart_scheduler_t* rs, struct kqvm_actor_registry* reg);

/* Spawns the single background firing thread. Returns 0 on failure
 * (thread creation).
 */
int kqvm_restart_scheduler_start(kqvm_restart_scheduler_t* rs);

/* Arms a one-shot deadline `delay_ms` from now that completes `actor`'s
 * already-CLAIMED restart (kqvm_actor_restart_claim already run, or
 * `actor` is the crashing actor's own still-live `kqvm_actor_drive`
 * chain -- either way, `sched_running` is already correctly held for
 * the actor's whole deferral window; this call never touches it).
 * `reason`/`reason_len` are copied (truncated silently past this entry's
 * own fixed 128-byte buffer -- a diagnostic string, not program state
 * anything depends on being complete). Callers with a zero (or
 * negative-as-unsigned-clamped) delay should complete the restart
 * directly instead of going through here -- this always hops to this
 * scheduler's own background thread, which `backoff = NONE` (the common
 * case, `kqvm_supervision_config_t`'s own default) has no reason to pay
 * for.
 */
void kqvm_restart_scheduler_schedule(kqvm_restart_scheduler_t* rs, uint32_t delay_ms, struct kqvm_actor* actor,
                                     const char* reason, uint32_t reason_len);

/* True while any deferred restart is still outstanding (the program is
 * not yet quiescent) -- NULL-safe (returns 0), the same "no restart
 * scheduler wired -> behaves as if nothing is ever pending" convention
 * `kqvm_timer_manager_has_armed` already follows for `tm == NULL`. Wired
 * into `kqvm_scheduler_drain`'s own quiescence check exactly like that
 * function already is.
 */
int kqvm_restart_scheduler_has_pending(kqvm_restart_scheduler_t* rs);

/* One step of the restart scheduler at `now`, `rs->mutex` held: the earliest restart completed
 * when it is due -- 1, the lock let go --, else 0 with the lock still held and `*next_deadline`
 * the earliest deadline (UINT64_MAX: none). Its thread's loop, and kqvm_det_step. */
int kqvm_restart_scheduler_step_locked(kqvm_restart_scheduler_t* rs, uint64_t now, uint64_t* next_deadline);

/* A fresh instance of `actor`'s class in its heap, nothing run in it -- its vtable word and hidden
 * words written, as NEWOBJ writes them -- in place of the old one, which is dropped with its frames
 * and collected first; `instance_addr` is 0 when the heap is exhausted. Returns the vtable address
 * the class's functions are looked up by. A restart, and the capture stress's resume. */
uint64_t kqvm_actor_fresh_instance(kqvm_actor_t* actor);

/* `Actor.onPassivate` (VC-1, Actor Mesh 5.1 r. 6), run at once on the actor's CPU before it leaves --
 * an actor at rest, its worker's; the class's own or `Actor`'s, which does nothing. 1 when it ran
 * to its end (or there is none), 0 when it raised: the actor leaves all the same. */
int kqvm_actor_passivate(struct kqvm_actor_registry* reg, kqvm_actor_t* actor);

/* `Actor.onActivate` (VC-1, Actor Mesh 5.1 r. 5, A.8 r. 58) posted as the actor's next lifecycle
 * message -- at the front of its mailbox when `front`, before the messages that wait there -- after
 * its state is made again: its first frame gives its `transient` fields again before it runs.
 * 0 when the message cannot be made. */
int kqvm_actor_post_activate(struct kqvm_actor_registry* reg, kqvm_actor_t* actor, int front);

/* 1 when `method_id` is the function of `actor`'s `onActivate`, which kqvm_actor_post_activate
 * posts; 0 otherwise. Under `actor`'s mailbox_mutex, its heap not given back. */
int kqvm_actor_is_activate(kqvm_actor_t* actor, uint64_t method_id);

/* Signals the background thread to exit (clearing every pending deadline
 * first -- matches kqvm_timer_manager_shutdown's own "stop now, don't
 * drain first" semantics) and joins it. Safe to call even if
 * kqvm_restart_scheduler_start was never called.
 */
void kqvm_restart_scheduler_shutdown(kqvm_restart_scheduler_t* rs);

/* Frees `rs`'s own mutex/cond/heap storage. Call after
 * kqvm_restart_scheduler_shutdown -- never while the background thread
 * might still be running.
 */
void kqvm_restart_scheduler_destroy(kqvm_restart_scheduler_t* rs);

#endif /* KQVM_ACTOR_H */
