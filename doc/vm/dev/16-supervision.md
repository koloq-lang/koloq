# 16. Actors: supervision

> **In short.** When a message that nobody awaits ends in a fault, the actor has
> crashed. If it is supervised (an `.actor` file exists for its class), the VM restarts
> it: a new instance, its lifecycle replayed, its mailbox kept. Depending on the
> strategy, only the crashed actor restarts, or its whole class. A budget limits the
> number of restarts within a time window; beyond it, or without supervision, the crash
> becomes a fatal error of the program. Administration syscalls expose names, pools
> and statistics. This chapter also describes the states of an actor and all its
> hooks.

| | |
|---|---|
| **Code** | `include/kqvm/actor.h` (`kqvm_supervision_config_t`, `kqvm_restart_scheduler_t`), `src/core/runtime.c` (`kqvm_actor_drive_message`, `kqvm_actor_supervise_crash*`, `kqvm_actor_restart*`, `kqvm_actor_invoke_on_error`, `kqvm_actor_run_hook_sync`, `kqvm_actor_terminate`, `kqvm_exec_syscall_admin`, restart scheduler), `src/core/actor_glue.c` (reading the `.actor` at spawn, vtable word of a new instance), `src/actor/actor.c` (reading the `.actor` files, names, fatal error), `src/main.c` (exit code) |
| **Prerequisites** | [15 Actors: model and messages](15-actors.md), [09 Exceptions](09-exceptions.md) |

---

## 16.1 Lifecycle and states

The state of an actor is spread over four fields: `kqvm_actor_t.state`
(`RUNNABLE`, `RESTARTING`, `STOPPED`), the status of its CPU (`RUNNING`, `YIELDED`,
`FAULTED`, `TERMINATED`), its scheduler flags (`sched_*`, [15.10](15-actors.md#1510-schedulers-and-threads))
and `stop_requested` ([15.19](15-actors.md#1519-stopping-an-actor)).

```mermaid
stateDiagram-v2
    state "Idle" as Idle
    state "Queued" as Queued
    state "Running" as Running
    state "Blocked" as Blocked
    state "Restarting" as Restarting
    state "Stopping" as Stopping
    state "Stopped" as Stopped
    [*] --> Idle: actor_spawn
    Idle --> Queued: message posted
    Queued --> Running: a worker takes it
    Running --> Idle: message done, mailbox empty
    Running --> Queued: message done, mail pending
    Running --> Blocked: waiting for a reply (yield)
    Blocked --> Queued: reply or timeout (wake)
    Running --> Idle: fault with a waiter, failure delivered
    Running --> Restarting: fault without a waiter, supervised, budget left
    Restarting --> Queued: new instance, hooks posted
    Running --> Stopped: fault without a waiter, unsupervised or budget exhausted (no onStop, heap given back)
    Running --> Stopping: the handler called self.stop()
    Stopping --> Stopped: onStop run
    Running --> Stopped: self.stop() without onStop
    Idle --> Stopped: kqvm_actor_terminate (debugger)
    Running --> Stopped: kqvm_actor_terminate (debugger)
    Stopped --> Stopped: each message fails its correlation
```

| State | Representation |
|---|---|
| Idle | `state = RUNNABLE`, no `sched_*` flag |
| Queued / running | `sched_queued` / `sched_running` |
| Blocked | status `YIELDED`, `sched_blocked` |
| (faulted) | status `FAULTED` only while the failure of its message is handled (`onError`, then supervision): the actor then restarts or stops, never stays faulted |
| Restarting | `state = RESTARTING`, `sched_running` held by the restart (16.4) |
| Stopping | `stop_requested >= 2`; only `onStop` still runs |
| Stopped | `state = STOPPED` |

**`STOPPED`** is set by `kqvm_actor_terminate`, under the mutex of the actor's
scheduler. Two callers:

- **the end of `self.stop()`** (`kqvm_actor_finish_stop`), after `onStop`: the full
  sequence is in [15.19](15-actors.md#1519-stopping-an-actor);
- **the debugger** (`terminateThreads` request, [18](18-debugger.md)), without
  `onStop`.

A stopped actor fails every message it receives. `kqvm_actor_terminate` returns:

| Value | Situation | Next |
|---|---|---|
| 0 | the actor is restarting | nothing is changed; try again |
| 1 | idle, queued or blocked | stopped; a blocked actor abandons its message when it wakes |
| 2 | it is running a message (`sched_running`) | stopped; only its own thread can abandon the message |

In case 2, the debugger sets the status `KQVM_STATUS_TERMINATED` on the CPU between two
instructions (`kqvm_dap_on_instruction`, through `KQVM_DEBUG_HOOK`, which `NEXT` calls
before reading each word in `bin/kqvm-dbg`, [05](05-execution.md)): the loop of
`kqvm_vm_actor_run` stops, since the status has left `RUNNING`. The current message is
then abandoned without `onError` or supervision, and its correlation fails
(`kqvm_actor_abandon_message`).

## 16.2 What happens when a message ends in a fault

Nothing triggers a crash separately: the end of `kqvm_actor_drive_message` examines the
`FAULTED` status.

```mermaid
flowchart TB
    F(["message finished: FAULTED"]) --> C{"reply awaited<br/>and uncaught exception?"}
    C -->|yes| CAP["capture the exception<br/>in a transfer"]
    C -->|no| OE
    CAP --> OE["onError(exc)<br/>if the class has it and an exception object exists"]
    OE --> W{"does the message<br/>await a reply?"}
    W -->|yes| FR["fail_reply_with: the caller throws the exception;<br/>status set back to RUNNING"]
    W -->|no| SUP["kqvm_actor_supervise_crash"]
    SUP --> S{"supervised, policy ≠ never<br/>and budget left?"}
    S -->|yes| RS["restart<br/>(immediate or delayed)"]
    S -->|no| FAT["fatal error recorded (outside a host);<br/>the actor stopped, its heap given back"]
```

Two rules follow:

- **A crash that someone awaits never reaches supervision.** The caller receives the
  exception ([15.13](15-actors.md#1513-a-target-that-crashes)) and the actor keeps serving.
- **`onError` runs for every crash**, awaited or not, before anything else (16.7).

A message that had called `self.stop()` before crashing takes the same path. If the
actor is restarted, the stop request is forgotten; otherwise the actor is stopped
without `onStop` ([15.19](15-actors.md#1519-stopping-an-actor)).

**`[restart].policy`** (`kqvm_restart_policy_t`, guide 44.1):

| Policy | Unawaited crash (`kqvm_actor_supervise_crash`) | End of `self.stop()` (`kqvm_actor_finish_stop`, `stop_requested == 3`) |
|---|---|---|
| `on-failure` (default) | restart | `kqvm_actor_terminate` |
| `always` | restart | restart through the same strategy, the same budget and the same backoff, reason `"actor stopped"`; budget exhausted: `kqvm_actor_terminate`, no fatal error |
| `never` | as if unsupervised: fatal error `(restart policy never)` | `kqvm_actor_terminate` |

A stop by administration and the end of the program
(`kqvm_actor_registry_broadcast_stop`) do not go through `stop_requested`: they never
restart.

**The reason passed to `onRestart`**: after a crash, what the exception says,
`<Type>: <message>` (`kqvm_exception_headline`, the line of the report of an uncaught
exception), or `opcode 0xNN fault` without an exception object; `"actor stopped"` after
`self.stop()`; `"admin restart"` for `Supervision.restart`. `kqvm_actor_run_hook_sync`,
which runs `onError`, keeps the exception on the native root stack during the hook, then
puts it back into `last_uncaught_exc_addr`, which the preparation of the `onError`
message had reset to zero.

## 16.3 Fatal escalation

A crash that no restart absorbs (unsupervised actor, policy `never`, budget exhausted)
records a fatal error: `kqvm_actor_registry_record_fatal` writes `fatal_error`,
`fatal_actor_id` and `fatal_reason` (255 bytes at most) under `reg->mutex`. **The first
crash wins**; the following ones change nothing. The reason has the form
`opcode 0xNN fault (unsupervised)`, `opcode 0xNN fault (restart policy never)` or
`opcode 0xNN fault (restart budget exhausted)`.

The actor is then stopped as under `--host` (§1 of the `kqvm` specification), the fatal
error aside: `kqvm_actor_gone(FAILED)` tells its watchers once, `stop_marked` keeps
`[restart] policy = "always"` and a group restart from bringing it back, `stop_requested = 3`
stops it without `onStop` (`kqvm_actor_finish_stop`, then `kqvm_actor_terminate`, which
fails what waits in its mailbox with `ActorStoppedException`), and its heap is given back
(`kqvm_actor_release_if_stopped`, or the worker that owns it under a concurrent scheduler).
`kqvm_mem_destroy` runs the heap's native finalizers (`kqvm_gc_final_all`): the sockets,
files, TLS sessions and child processes its objects still owned are released while the
program goes on. Left `FAULTED`, a long-running program kept the whole heap of every actor
that crashed, its descriptors included, until it ended.

`main.c` reads this flag once all threads have stopped (including those of the named
pools, stopped by `kqvm_actor_registry_destroy`). If the root ended with `HALT`, the exit
code becomes 1 with `kqvm: fatal actor error (actor <id>): <reason>`. A fault of the root
itself keeps priority.

> **Trap.** The flag is read only after the root ends. Nothing interrupts a blocked root
> (a wait that will never return, a network `accept`): the program then stays blocked
> despite the fatal error.

## 16.4 Restarting an actor (`one-for-one`)

`kqvm_actor_supervise_crash_one_for_one` prunes `restart_times[]` (monotonic instants of
the restarts of **this** actor) to the window `within_ns`, refuses if the remaining
count reaches `max_restarts` (`max_restarts <= 0` counts as 1), otherwise appends the
current instant and starts the restart with the reason it receives (16.2).

```
 max_restarts = 3, within_seconds = 60
                    restart_times[]
                    after pruning   decision                         after append
 crash at t = 0 s   []            → 0 < 3: restarts, appends 0       [0]
 crash at t = 10 s  [0]           → 1 < 3: restarts                  [0, 10]
 crash at t = 20 s  [0, 10]       → 2 < 3: restarts                  [0, 10, 20]
 crash at t = 30 s  [0, 10, 20]   → 3 >= 3: refused, fatal error (16.3)
 crash at t = 65 s  [10, 20]      → instant 0 has left the window: restarts
```

The full sequence of an immediate restart (without `backoff`):

```mermaid
sequenceDiagram
    participant W as Worker
    participant A as Actor A (supervised)
    participant M as Mailbox of A
    participant X as Other threads
    W->>A: runs work(), message without a waiter
    A->>A: uncaught throw: FAULTED
    A->>A: onError(exc), synchronous call
    Note over A: kqvm_actor_supervise_crash: budget left
    A->>A: new instance (vtable word of its VM), instance_addr updated
    A->>M: takes out all pending mail (set aside)
    A->>A: status RUNNING, state RUNNABLE
    A->>M: posts __init_fields__, init(init_args), onRestart(reason), onStart
    X->>M: posts ping() meanwhile
    Note over M: A is not queued: sched_running is 1
    A->>M: rebuilds in one go: hooks, mail set aside, ping()
    A-->>W: return from kqvm_actor_drive
    W->>W: end of turn: releases A, queues it again (mail pending)
    W->>A: __init_fields__, init, onRestart, onStart, then the mail
```

The restart is split in two:

| Step | Function | What it does |
|---|---|---|
| Claim | `kqvm_actor_restart_claim` | under the mutex of the actor's scheduler: if it is neither `queued`, nor `running`, nor `blocked`, set `sched_running = 1` and `state = RESTARTING`; otherwise refuse |
| Complete | `kqvm_actor_restart_complete` | re-instantiate, post the lifecycle, rebuild the mailbox, release the claim |

**The crashed actor already owns itself.** The restart runs in its own
`kqvm_actor_drive` chain, on its worker: `sched_running` is already 1. It therefore does
not go through the claim (`already_owned`), and it is the worker's ordinary end of turn
that releases ownership and queues the actor again.

**Completion:**

1. Sets `state = RESTARTING`, forgets a stop request (`stop_requested = 0`), allocates a
   **new** instance (`kqvm_cpu_heap_alloc`), writes into its first word the vtable word
   given by the actor's VM (`kqvm_actor_vm_hooks.instance_vtable`,
   `KQVM_VTABLE_WORD(kqvm_vm_vtable_index)`) and updates `instance_addr`. The hidden words
   of a class with several parents are not written by this path. The old instance
   becomes garbage, which the GC will reclaim.
2. Takes out the whole mailbox (mail that arrived before and during the crash), sets the
   CPU status back to `RUNNING` and `state` to `RUNNABLE`.
3. Posts `__init_fields__`, `init` (with a copy of the original `init_args`),
   `onRestart(reason)`, `onStart`. The reason is a string created on the actor's heap
   then wrapped in a transfer, with collections suspended. If the heap is exhausted,
   `onRestart` is not posted; the rest still proceeds.
4. Rebuilds the mailbox **in one go**, under its lock: first the lifecycle messages of
   this restart (recognised by `is_lifecycle` and the method, in the order posted),
   then the mail taken out at step 2, then what other threads have posted meanwhile.
5. If the "claim" step took place: releases `sched_running` and queues the actor if it
   has mail, exactly like a worker's end of turn.

```
 mailbox after a restart
 ┌───────────────────────────────────┬─────────────────────────┬────────────────────────┐
 │ __init_fields__ · init · onRestart │ mail from before the    │ mail that arrived       │
 │ · onStart   (this restart)         │ crash, in its order     │ during the restart      │
 └───────────────────────────────────┴─────────────────────────┴────────────────────────┘
```

> **Why `sched_running`, and not `state`, protects the restart.** During completion,
> the actor's VM, CPU and heap are in use. As long as `sched_running` is 1, no post can
> queue the actor (`kqvm_scheduler_enqueue_locked`), so no other worker can run it.
> Setting `state` back to `RUNNABLE` is not enough: the first posted hook would be
> queued and run by another worker on the same heap. `state` is purely informative.

> **Why rebuild the mailbox in one go.** Posted one by one into the live mailbox, a
> hook can be overtaken by a message another thread posts in between: that message
> would run on the new instance before `init`. Nothing runs the actor while the claim
> holds, so only the order at the moment of release counts.

An `onTimer` message is also a lifecycle message, but not one of those the restart
posts: it keeps its arrival order.

**What a restart does not touch**: the heap (only the instance is replaced; the rest of
the old state is reclaimed by the GC), the actor's armed timers, its id, its registered
name, its pool and the `ACTOR_REF`s others hold. If the heap is exhausted when the
instance is allocated, `instance_addr` is 0 and the actor faults on its next message.

## 16.5 Group strategies: `one-for-all` and `rest-for-one`

| Strategy | Restarts | Budget |
|---|---|---|
| `one-for-one` (default) | the crashed actor | `kqvm_actor_t.restart_times[]`, per actor |
| `one-for-all` | all living actors (`state != STOPPED`) of the same class | `group_restart_times[]` of the config, shared by the class |
| `rest-for-one` | those of the same class whose id is ≥ the crashed actor's | same |

Ids are assigned in creation order: "id ≥" means "created at the same time or after".

`kqvm_actor_supervise_crash_group`, under `reg->group_supervision_mutex`:

1. prunes and checks the shared budget, then appends the current instant to it;
2. takes `reg->mutex` and copies the list of candidates;
3. releases both locks, then restarts each candidate outside any lock.

The crashed actor is restarted as in 16.4 (it already owns itself). **Every other
candidate goes through the claim**: a busy sibling (queued, running, blocked) is
**skipped**, never waited for.

The budget is shared because the config is: a single instance of
`kqvm_supervision_config_t` per class, which all its actors point to (16.9).

## 16.6 Delayed restart (`[restart].backoff`)

With `backoff = "linear"` or `"exponential"`, re-instantiation waits for a delay,
without blocking a worker. `kqvm_supervision_backoff_delay_ms(cfg, attempt)`, where
`attempt` is the number of restarts in the window, the one just appended included (1 the
first time):

```
linear       delay = initial_delay_ms × attempt
exponential  delay = initial_delay_ms × 2^(attempt − 1)
then         delay = min(delay, max_delay_ms)      if max_delay_ms > 0 (0 = no cap)

example: exponential, initial_delay_ms = 100, max_delay_ms = 500
attempt      1      2      3      4      5
delay (ms)   100    200    400    500    500
```

For a group strategy, `attempt` is the count of the shared budget, and all candidates
get the same delay.

`kqvm_actor_restart_schedule` decides:

| Case | Action |
|---|---|
| zero delay, or `reg->restarts == NULL` | immediate restart (16.4) |
| crashed actor (already owns itself) | `state = RESTARTING`, then arm the restart |
| other candidate | claim (or skip it if busy), then arm |

`kqvm_restart_scheduler_t` has the shape of the timer manager: a thread, a heap sorted by
(deadline, sequence number), a mutex and a condvar. An entry (`kqvm_restart_entry_t`)
carries the actor, the deadline and a copy of the reason (128 bytes at most). It is not
a timer: a timer posts a message to a living instance, and there is none during the
delay. At the deadline, it calls `kqvm_actor_restart_complete(..., release_claim = 1)`
**outside its mutex**.

```mermaid
sequenceDiagram
    participant W as Worker
    participant A as Actor A
    participant RS as Restart thread
    participant S as Scheduler of A
    W->>A: message without a waiter: FAULTED, onError
    A->>A: budget left, delay = 200 ms
    A->>A: state = RESTARTING (sched_running already 1)
    A->>RS: kqvm_restart_scheduler_schedule(200 ms), pending + 1
    A-->>W: return from kqvm_actor_drive
    W->>S: end of turn: state RESTARTING, keeps sched_running, pending - 1
    Note over A: no worker can take A,<br/>its mail accumulates
    RS->>RS: deadline reached, releases its mutex
    RS->>A: kqvm_actor_restart_complete(release_claim = 1)
    RS->>S: sched_running = 0, queues A if it has mail
    RS->>RS: pending - 1, wakes drain
```

**The claim must hold for the whole delay.** The worker that ran the crashed message
comes back to its end of turn. If it sees `state == RESTARTING` there, it leaves
`sched_running` as it is and only decrements `pending`: the restart thread will release
ownership.

**`drain` waits for the restarts.** The restart scheduler's `pending` stays non-zero
from arming until the end of completion; `kqvm_scheduler_drain` tests
`kqvm_restart_scheduler_has_pending`.

The single-threaded scheduler of the tests ignores a `RESTARTING` actor. A delayed
restart assumes the concurrent scheduler: without it, nothing synchronises the restart
thread with the single-threaded loop.

## 16.7 The hooks

A hook is a virtual method found by its name in the vtable that the actor's VM builds
for its class ([15.6](15-actors.md#156-creating-an-actor-aspawn-and-the-pools)); the engine asks for it through
`kqvm_actor_hook_target`, which goes through `kqvm_actor_vm_hooks.lifecycle_target` and
returns a function reference. A class that does not define it receives nothing. All
posted hooks are `MSG_CALL` messages without a sender (`KQVM_ACTOR_NO_SENDER`), marked
`is_lifecycle`.

| Hook | When | How |
|---|---|---|
| `__init_fields__` | at spawn and at each restart | lifecycle message |
| `init(args…)` | same, with the original arguments | message; arguments kept in `init_args` |
| `onStart()` | same, after `init` (and after `onRestart`) | message |
| `onRestart(reason)` | at each restart | message; `reason`: `<Type>: <message>` or `opcode 0xNN fault` after a crash, `"actor stopped"` (policy `always`), `"admin restart"` (16.8); see 16.2 |
| `onStop()` | after `self.stop()`, or at the end of the program for a living actor | message ([15.19](15-actors.md#1519-stopping-an-actor)) |
| `onError(exc)` | on every crash that has an exception object | **call inside the message**, outside the mailbox, a step of its end |
| `onBeforeMessage(method)` | before each message that is not a lifecycle one, if the class overrides it | **call inside the message** (`kqvm_actor_begin_message`), its frame above the handler's (`kqvm_vm_actor_push_hook`), then the handler from its first word; a hook that throws fails the message as its handler would have |
| `onAfterMessage(method, ok)` | after each such message (`ok` false if it crashed, before any restart) | **call inside the message** (`kqvm_actor_run_after_message`), a step of its end |
| `onTimer(name)` | when a timer expires | message ([15.15](15-actors.md#1515-timers)) |
| `on_signal(sig)` | on an OS signal, for the actor registered by the `signal` module | message posted by the signal thread |

**`onError`** (`kqvm_actor_invoke_on_error`):

- runs only if `cpu->last_uncaught_exc_addr != 0`, that is for an uncaught Koloq
  exception (`throw`, `rethrow`, end of `finally`, exception thrown by a native or by an
  instruction). A raw VM fault has no exception object: no `onError`;
- receives the address of the exception, on the actor's heap, tagged with its class
  (`ADDRESS` if the header does not give a class);
- goes through `kqvm_actor_run_hook_sync`: the frame is prepared like a message's
  (`kqvm_actor_setup_message_frame`, hence `kqvm_vm_actor_setup_message`, call stack
  restarted from the bottom) and run by `kqvm_actor_vm_hooks.run`, **without** calling
  `kqvm_actor_drive` again: a crash in `onError` stops the loop and is not taken up,
  instead of calling `onError` endlessly;
- saves then restores `cpu->status`, `fault_opcode`, `current_sender`,
  `last_uncaught_exc_addr` and the `msg_*` fields: the rest of
  `kqvm_actor_drive_message` must see the state of the message that crashed.
  `onBeforeMessage`, `onFailure` and `onAfterMessage` go through the same runner.

**A hook that waits.** A hook is part of its message: an `await` in it suspends the
message, not the hook alone, and nothing of the mailbox runs meanwhile. The runner then
keeps the message's state in `actor->hook_wait` (`step`: what the message does once the
hook ends, `KQVM_HOOK_STEP_HANDLER` or `KQVM_HOOK_STEP_END`) and returns; the message's
resumption, in `kqvm_actor_drive_message`, ends the hook (`kqvm_actor_hook_end`, the state
given back) and goes on at that step. The end of a message is a sequence of resumable steps
(`actor->msg_end.step`, `KQVM_END_*` in `rt_admin.c`): `onError`, `onFailure`,
`onAfterMessage(false)` then the failure, or `onAfterMessage(true)` then the reply, local
or to another node; what the end prepared (the failure, the reply, the remote frame) waits
in `actor->msg_end`, and `kqvm_actor_abandon_message` lets it go when the actor stops while
a hook waits. Waiting in place instead -- the hook run as a nested call whose `await`
blocks the thread -- would keep the order but deadlock with one worker, which nobody else
would serve.

## 16.8 Administration: `SYSCALL 0x200`–`0x224`

`kqvm_exec_syscall` delegates this range to `kqvm_exec_syscall_admin`. Convention, on the
runtime side: `kqvm_cpu_syscall(cpu, function, arg1, arg2)`, where `arg1` is a name
(string address), an actor id or an index, and `arg2` the **number of the CPU
register** that receives the result. The instruction `syscall d, a, b` passes `R[d]` as
the function, `R[a]` and `R[b]` as the arguments; `kqvm_vm_syscall` (`cpu.c`) zeroes
`r[0]` and `r[arg2]`, calls the syscall, then copies into `R[d]` whichever of the two
registers changed ([6.7](06-calls.md#67-syscalls)). The program therefore receives the result
in the function's slot.

| No. | Operation | `arg1` | Result |
|---|---|---|---|
| `0x200` | `Actor.get` | name | `ACTOR_REF`, or `0xFFFFFFFFFFFFFFFF` if unknown |
| `0x201` | `Actor.list` | | `INT32`: number of **named** actors |
| `0x202` | `Actor.exists` | name | `BOOL` |
| `0x203` | `Actor.register` | name | `BOOL` **in `r[0]`** (which `kqvm_vm_syscall` copies into `R[d]`); here `arg2` is the actor's id. Refuses a name already taken or empty |
| `0x204` | `Actor.unregister` | name | `BOOL`: the name existed |
| `0x205` | `Actor.className` | id | `STRING`, empty if unknown |
| `0x206` | `Actor.registeredName` | id | `STRING`, empty if never named |
| `0x207` | `Actor.isAlive` | id | `BOOL`: known and not `STOPPED` |
| `0x208` | `Actor.poolOf` | id | `STRING`: pool name (`"actors"` for the default pool), empty if unknown |
| `0x210` | `Supervision.getStats` | name | `INT32`: restarts in the window (per-actor or group budget), 0 if unsupervised, −1 if the name is unknown |
| `0x211` | `Supervision.restart` | name | `BOOL`: immediate restart, reason `"admin restart"` |
| `0x220` | `Runtime.getPoolStats` | pool name | `INT32`: number of workers, −1 if unknown |
| `0x222` | `Runtime.createPool` | pool name | `BOOL`; creates or finds the pool; refuses an empty name |
| `0x223` | `Runtime.getPoolCount` | | `INT32`, default pool included |
| `0x224` | `Runtime.getPoolNameAt` | index | `STRING`, empty out of bounds |

A number of the range missing from this table (`0x209`, `0x20A`…`0x20F`, `0x212`…,
`0x221`) faults the CPU, like an unknown syscall.

- **Names** live in `reg->registered_names[]`, under `reg->mutex`. `Actor.register`
  refuses a taken name (`kqvm_actor_registry_register_name_exclusive`); registration
  through the `[actor].name` of an `.actor` file overwrites the old one instead (the
  last spawn wins).
- **Every returned string is created on the caller's heap** (`kqvm_syscall_write_string`),
  from bytes copied under `reg->mutex`. Returning a pointer into the registry's storage
  would let another thread free it (`unregister`) under the caller's feet.
- **`Supervision.restart`** uses the same `kqvm_actor_restart` as a crash: new instance,
  hooks replayed, mailbox kept. It does not touch the budget, and returns `false` if the
  actor is busy on another worker (queued, running, blocked, or in a delayed restart).
  Called by the actor on itself, it already owns itself (`target == cpu->self_actor`).
  It does not look at `state`: applied to a stopped actor, it gives it a new instance
  and sets it back to `RUNNABLE`.

## 16.9 The `.actor` configuration

At spawn, before the actor exists, `kqvm_actor_registry_resolve_supervision_config`
looks for the class's descriptor in two directories, in this order:

1. `KOLOQ_RUNTIME_DIR` (environment variable): the deployment's overrides;
2. `<program directory>/runtime`, the directory of the `.kqx` passed to `kqvm`
   (`kqvm_actor_set_program_path`, called by `main.c`): the shipped descriptors.

Each directory is indexed once per process (`kqvm_runtime_dir_index`): its `.actor`
files, then those of its subdirectories, one level, names sorted by bytes. The key of a
file is its `[actor].class`, with `.` replaced by `_`: this is the name the RTTI carries
(`workers.Listener` → `workers_Listener`). The file's name does not matter. The first
directory that has the class wins; the other is not read for it.

An unusable descriptor makes the spawn throw `ActorException`, with a message that names
the file:

| Case | Message |
|-----|---------|
| unreadable file | `{path}: cannot be read` |
| line that is neither empty, nor a comment, nor `[section]`, nor `key = value` | `{path}: line {n} is not 'key = value' nor a [section]: {line}` |
| value of a key read by the VM, of the wrong type or out of bounds (the first one met) | `{path}: line {n}: [{section}].{key} must be {expected}: {line}` |
| `[actor].class` missing or not a string | `{path}: [actor].class is missing` |
| same class in two files of one directory | `class '{class}' is declared twice: {a} and {b}` |

An invalid file fails every spawn that consults its directory; a duplicate, only the
spawn of that class. The message, returned by
`kqvm_actor_registry_resolve_supervision_config`, waits in the creator's
`vm->spawn_error`; the handler of `actor_spawn` throws `ActorException` with it
(`kqvm_vm_throw_named`) then frees it. The string is allocated while the exception is
held only by the native root stack (`kqvm_cpu_root_push`,
[11.4](11-garbage-collector.md#114-marking)): without it, allocating the string would sweep
the exception.

**No file = unsupervised actor** (`supervision == NULL`). A file found, reduced to its
`[actor].class`, makes the actor supervised with these default values:

```toml
[actor]
class = "Logger"             # required: the class, qualified as in the code
name = "logger"              # string: registers the instance under this name (overwrites the previous one)
pool = "io"                  # 1 to 64 letters, digits, '_' or '-': the pool, if the spawn names none
call_wait_timeout_ms = 5000  # integer >= 1: bounds an await to this class (none without the key)

[supervision]
strategy = "one-for-one"     # or "one-for-all", "rest-for-one"
max_restarts = 3             # integer >= 0; 0 counts as 1
within_seconds = 60          # integer >= 1, in seconds

[restart]
policy = "on-failure"        # or "always", "never"
backoff = "none"             # or "linear", "exponential"
initial_delay_ms = 0         # integer >= 0
max_delay_ms = 0             # integer >= 0; 0 = no cap
```

These are the **only** keys read (`g_desc_keys`, `actor.c`), and each one is checked
strictly when the index is read (`kqvm_runtime_dir_read`): a value of the wrong type, out
of bounds or outside the choices makes the file unusable, with the message of the table
above. The parser (`kqvm_supervision_toml_parse`) knows only `[section]` headers,
`key = value` lines (a string in double quotes or a decimal integer), `#` comments — on
their own line or at the end of a line, outside a double-quoted string
(`kqvm_toml_strip_comment`) — and empty lines. Any other key or section is ignored
without error, so that a descriptor written for a later version still loads.
`[actor].class` serves only the index; `[restart].policy` (`restart_policy`,
`kqvm_restart_policy_t`) says when the actor comes back — `on-failure` (default),
`always`, `never`, systemd's `Restart=` carried over; `[actor].pool` applies when the
spawn names no pool ([15.6](15-actors.md#156-creating-an-actor-aspawn-and-the-pools));
`[actor].call_wait_timeout_ms` bounds an `await` to this class
([15.9](15-actors.md#159-suspension-and-resumption)).

**Cache per class.** The result, `NULL` included, is stored in
`reg->supervision_config_cache[]` by `class_type_id`, under `reg->mutex` (reading the
file included). All the actors of a class thus point to **the same** config, which makes
the group budget truly shared, and the file system is read only once per class. The
registry owns these configs and frees them when it is destroyed.

`[actor].name` is returned as a new copy at each spawn: each instance registers under
this name, and the last one created keeps it.

## 16.10 Limitations

| Limitation | Consequence |
|---|---|
| `onError` requires an exception object | a raw VM fault does not trigger `onError` |
| End-of-program `onStop`: only if the root ends with `HALT` | a faulted root ends without `onStop`; a faulted actor gets none |
| `.actor`: limited keys (16.9) | `[health]`… has no effect |
| Fatal error read after the root ends | a root blocked forever is not interrupted (16.3) |
| A busy sibling is not restarted | a group strategy may leave a sibling on its old instance |
| The root is not supervised | a fault of the root ends the program (code 1) |
| Wait cycle | detected for `actor_call_wait` and `future_wait` (`ActorException` `deadlock: …`, [15.9](15-actors.md#159-suspension-and-resumption)); a wait done by a native (`all_responses`, `first_response`) does not enter the detection |
| Globals | nothing makes `x = x + 1` atomic: two actors that modify a global through an ordinary function may lose an update ([15.2](15-actors.md#152-isolation-heap-vm-and-globals)) |

## 16.11 Invariants to preserve

- **Only a message that nobody awaits goes to supervision.** An awaited crash is
  delivered to the caller, and the actor goes back to `RUNNING`.
- **A restart gives a new instance and nothing else**: it forgets a pending stop
  request, and touches neither the timers nor the actor's name.
- **A restart owns the actor from start to end** through `sched_running`, never through
  `state`. Any new restart path goes through `kqvm_actor_restart_claim` (or runs in the
  actor's own `kqvm_actor_drive` chain) and releases like a worker's end of turn (queue
  the actor if mail remains).
- **The worker's end of turn does not release a `RESTARTING` actor.** Changing this
  check reopens the race during a delayed restart.
- **The mailbox is rebuilt in one go, under its lock**, the restart's hooks first.
- **A value allocated during the restart** (the reason) is wrapped in a transfer, with
  collections suspended: otherwise it would wait in the mailbox without a root while
  `__init_fields__` and `init` allocate.
- **One config per class**, shared through the cache: never create a copy per actor, or
  the group budget would stop being shared.
- **`onError` must never call `kqvm_actor_drive` again**, and must restore the state of
  the message that crashed.
- **The fatal error is a "first wins" latch**: do not overwrite it.
- Lock order: `group_supervision_mutex` then `reg->mutex`; the claim takes only the
  scheduler's mutex ([15.11](15-actors.md#1511-what-is-shared-and-the-locks)).

## 16.12 Testing

| Test | Covers |
|---|---|
| `tests/test_vm_actors_supervision.c` | `onError` on the crashed instance, restart of a supervised actor (state back to the `init` arguments, `init` → `onRestart` → `onStart`), budget, unsupervised actor stopped and its heap given back; `.actor` descriptor read at spawn (`KOLOQ_RUNTIME_DIR`): supervision, `[actor].name`, `[actor].pool` |
| `tests/test_vm_actors_hooks.c` | `onBeforeMessage`/`onAfterMessage` |
| `tests/vm/lang/programs/*actor*.kq` | end to end: crash of a target, wait cycles, `self.stop()`, timers, message hooks, pools |

An end-to-end supervision test needs an `.actor` directory: set `KOLOQ_RUNTIME_DIR` to a
test folder, or put `runtime/` next to the `.kqx` (`kqvm` reads the `runtime/` of the
program's directory). The C test (`test_vm_actors_supervision.c`) calls
`kqvm_actor_runtime_dir_reset` after writing a file: the index is built once.
