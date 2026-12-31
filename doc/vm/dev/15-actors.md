# 15. Actors: model and messages

> **In short.** An actor is an object that has its own heap, its own stack, its own
> `kqvm_cpu_t` and its own VM (`kqvm_vm_t`). It shares only the globals and the loaded
> program with the others. It is spoken to only through
> messages, stored in its mailbox and run one at a time. Pools
> of OS threads run the actors in parallel. A value that passes from one actor to
> another (argument, reply, exception) is copied, never shared. An actor stops
> by itself (`self.stop()`) or at the end of the program. Supervision (restart after
> a crash) is the subject of [chapter 16](16-supervision.md).

| | |
|---|---|
| **Code** | `include/kqvm/actor.h` (structures), `src/actor/actor.c` (registry, mailbox, replies, pools, `.actor` config, wait-cycle detection), `include/kqvm/actor_glue.h` + `src/core/actor_glue.c` (the message laid out as a frame, the spawn, the send), `src/core/cpu.c` (the instructions `aspawn`…`fwait`, timers), `src/core/runtime.c` (engine: running and resuming a message, schedulers, timers, stop, transfers, natives `all_responses`/`first_response`/`actor_stop`), `src/core/deepcopy.c` (copy between heaps), `include/kqvm/memory.h` + `src/core/memory.c` (shared globals), `src/main.c` (wiring) |
| **Prerequisites** | [02 Memory](02-memory.md), [05 Execution](05-execution.md), [06 Calls](06-calls.md), [09 Exceptions](09-exceptions.md), [11 Collection](11-garbage-collector.md), [13 Natives](13-natives.md) |

---

## 15.1 The memory of several actors

Each actor owns a complete `kqvm_mem_t` (heap and stack), a `kqvm_cpu_t` (state shared
with the runtime: status, waits, caches, C roots) and a `kqvm_vm_t` (its frame
slots, its `callinfo` call stack, `EXC` and the parked exceptions,
[05](05-execution.md)). The globals (DATA, POOL, BSS, and the `.kqd` area)
exist only once, in the buffer of the root program.

```
                          shared globals: kqvm_globals_t (view on prog.mem.buf[0, heap_base))
                          ┌──────┬──────┬──────┬──────────┐
                          │ DATA │ POOL │ BSS  │ .kqd     │   lock: kqvm_globals_t.mutex
                          └──────┴──────┴──────┴──────────┘
                               ▲ kqvm_mem_ptr(mem, addr) redirects here if addr < heap_base

 address          0                     heap_base                         stack_top
                  │                         │                                 │
 root             ├─ globals (real) ────────┼──── root heap ───────┬─ stack ──┤  prog.mem, globals = &root_globals (its own view)
 actor 1          ├─ reserved, never read ──┼──── actor 1 heap ────┬─ stack ──┤  private mem, globals = &root_globals
 actor 2          ├─ reserved, never read ──┼──── actor 2 heap ────┬─ stack ──┤  private mem, globals = &root_globals
```

Three consequences to keep in mind:

- **All heaps start at the same `heap_base`.** The same heap address designates
  different bytes in each actor. A reference can therefore never pass as is
  from one actor to another (15.12).
- **An address below `heap_base` is always a global**, in any
  actor. `kqvm_mem_ptr` needs only the numeric value to choose the right buffer.
- **Each actor reserves `heap_base` unused bytes** at the head of its buffer. They
  are reserved, never committed and never written: they cost only address
  space. An actor's heap is `--heap-size` large, but is committed only as
  it is used ([2.1](02-memory.md#21-the-arena)): under Windows, 200 actors at
  `--heap-size 256M` cost about 21 KB each, not 256 MB.

## 15.2 Isolation: heap, VM and globals

`kqvm_mem_init_shared(mem, globals, heap_size, stack_size)` builds the memory of an
actor: it places `heap_base` at `globals->total_size` and keeps the `globals` pointer.
The root is built by the loader on its own buffer, then `main.c` gives it
the same view as the actors (`prog.mem.globals = &root_globals`, see
[2.7](02-memory.md#27-globals-shared-between-actors)).

**Heap and stack size of an actor.** `kqvm_vm_actor_spawn` (`actor_glue.c`) gives it
the `heap_size` and the stack size (`stack_top - stack_base`) **of the actor that
creates it**. With `main.c`, this is therefore the root's size for everyone: the
larger of what the `.kqx` declares and `--heap-size` / `--stack-size` (otherwise
`KOLOQ_VM_*_SIZE`). The actor's frame slots occupy the stack region of its
own `kqvm_mem_t` ([2.4](02-memory.md#24-the-stack-region)).

**What an actor's VM shares with its creator**: the loaded program
(`vm->prog`, a `kqvm_prog_t`: functions, TEXT words, `K[]`, field and
import tables, modules), immutable after loading; the RTTI; the debug
information (`cpu->debug`) and the loaded libraries (`cpu->dynlibs`), copied by
`kqvm_vm_actor_spawn`. Its **vtables** are its own: `vm->vtables` is built on
demand, in C memory, by each VM (`kqvm_vm_vtable_index`), and the first word of an
object has meaning only for the VM that wrote it ([08](08-classes.md)).

**Who goes through `kqvm_mem_ptr`.** Every site that resolves an address that can be a
global, the heap or the stack uses it: `loadg`/`storeg` (`kqvm_vm_load_typed`,
`kqvm_vm_store_typed`), `memcpy`, `kqvm_string_bytes`, the deep copy, the GC tracer
and the natives that read a field by its address (serialization, reflection, RTTI, FFI).
An access to an address that comes from an allocation (array header, actor instance)
or from a frame slot stays `mem->buf + offset`.

**An object of the root's heap read through a global** is copied into the
actor's heap on each `loadg` (`kqvm_actor_import_global`, called by the `loadg`
handler when the CPU is not `globals->root_cpu`; see
[2.7](02-memory.md#27-globals-shared-between-actors)).

**The globals lock.** `kqvm_mem_global_lock(mem, addr)`/`_unlock` do nothing if
`addr` is not a global, if `mem->globals` is `NULL` or if the mutex is `NULL`. They
surround the runtime's accesses to the globals: `kqvm_actor_import_global`, the
serialization, reflection, RTTI and FFI natives, the compaction of the root. The
instructions `loadg`, `storeg` and `memcpy` of the loop (`cpu.c`) do not take it:
they read or write the global directly through `kqvm_mem_ptr`.

The root goes through the same view as the actors. The mutex exists only from the first
`spawn`: `kqvm_vm_actor_spawn` creates it if it is missing. A program without actors therefore
pays no lock on its globals ([2.7](02-memory.md#27-globals-shared-between-actors)).

> **Trap.** Nothing makes a sequence of instructions atomic: `x = x + 1` on a
> global is a `loadg`, an addition then a `storeg`, and two actors can lose
> an update.

The code of an actor class never touches a mutable global: `kqc` refuses it
(language guide, chapter 39.7). An actor reaches a global only through an
ordinary function it calls, and the lock exists for those accesses.

## 15.3 The actor registry

`kqvm_actor_registry_t` owns all the actors. `main.c` creates a single one.

| Field | Role |
|---|---|
| `mutex` | guards all the fields below, except those of group supervision (16) |
| `actors[]`, `count`, `next_id` | array of **pointers** to the actors; increasing ids starting from 1 |
| `pending_replies[]`, `next_correlation_id` | expected replies, indexed by correlation id (15.7); ids from 1, 0 = "no correlation" |
| `reply_cond` | condition variable on which the root waits for a reply |
| `scheduler` | the default pool (not owned: it is the one of `main.c`) |
| `named_pools[]` | the named pools; the default pool also appears there under the name `"actors"` |
| `timers`, `restarts` | timer manager (15.15), scheduler of delayed restarts (16); not owned |
| `peek_waiters[]` | actors to wake on each resolution (waits with a timeout, 15.14) |
| `registered_names[]`, `fatal_*`, `supervision_config_cache[]` | names, fatal error, `.actor` configs (16) |

**Why an array of pointers.** `kqvm_cpu_t` and `kqvm_mem_t` keep pointers
to themselves and to their buffers. If the array held the structures by value,
growing it would move them and break those pointers, as well as any `kqvm_actor_t*`
already returned.

**The root is not in the registry.** Its id is `KQVM_ACTOR_ROOT_ID` (1), and
`aself` reads it directly in `cpu->actor_id`. Created actors start from 2. An id
is never reused. **0 is `nil`** (`KQVM_ACTOR_NIL`): no actor carries it; it is the
zero value of an actor place (zeroed memory gives it by itself) and
the sender of a message that no actor sent. `0xFFFFFFFFFFFFFFFF`
(`KQVM_ACTOR_RESERVED_ID`) is reserved, with no meaning.
`kqvm_actor_lookup` walks the array under `mutex`.

**An actor lives until the registry is destroyed.** A stopped actor (15.19) stays
in the array, with its heap: `kqvm_actor_registry_destroy` frees all the actors at
the end of the program. An `ACTOR_REF` to a stopped actor therefore stays valid; the
messages sent to it fail (15.4). `kqvm_actor_destroy` removes an actor before
that and leaves a hole (`NULL`) in the array; only the C tests call it.

## 15.4 The actor and its mailbox

| Fields of `kqvm_actor_t` | Role |
|---|---|
| `id`, `class_type_id`, `state` | identity; `state` is `RUNNABLE`, `RESTARTING` or `STOPPED` (16.1) |
| `mem`, `cpu` | private heap, stack and CPU, **by value** |
| `vm` | the actor's VM (`kqvm_vm_t`, allocated by `kqvm_vm_actor_spawn`, freed by `kqvm_actor_vm_hooks.release` when the actor is destroyed) |
| `instance_addr` | the actor's state object (the `self` of the messages), in its heap |
| `mailbox_mutex`, `mailbox_head/tail/count` | the mailbox, a singly linked FIFO |
| `sched_queued/running/blocked/resume_pending`, `sched_next` | state with respect to the scheduler (15.10) |
| `stop_requested`, `stop_target` | stop requested by `self.stop()` (15.19) |
| `msg_expects_reply`, `msg_return_type`, `msg_reply_slot_addr`, `msg_correlation_id` | obligations of the current message (15.8) |
| `pool` | named pool, or `NULL` for the default pool; set at spawn |
| `await_*` | resumption state of the natives `all_responses`/`first_response` and of the blocking natives (15.14, 15.16) |
| `supervision`, `restart_times[]`, `init_args[]` | supervision (16) |

**The message.** `kqvm_actor_message_t` carries:

| Field | Content |
|---|---|
| `method_id` | the method to run, **unresolved**: a function reference (`KQVM_FNREF`), or a vtable slot with bit 63 (`KQVM_METHOD_SLOT_BIT`) (15.7) |
| `args`, `arg_count` | copy of the arguments; a heap argument is a transfer (15.12) |
| `sender_id` | id of the sender, or `KQVM_ACTOR_NO_SENDER` for a synthetic message |
| `kind` | `KQVM_ACTOR_MSG_CALL`, `KQVM_ACTOR_MSG_WAIT` or `KQVM_ACTOR_MSG_ASYNC` |
| `correlation_id` | the expected reply (0 for a `MSG_CALL`) |
| `timer_name_idx` | index of the timer's name for an `onTimer` (0 otherwise) |
| `is_lifecycle` | 1 for a message posted by the runtime (`__init_fields__`, `init`, `onStart`, `onRestart`, `onStop`, `onTimer`, `on_signal`) |
| `next` | FIFO link |

```
 mailbox_head ──► ┌─────────┐   ┌─────────┐   ┌─────────┐ ◄── mailbox_tail
                  │ msg     │──►│ msg     │──►│ msg     │──► NULL       mailbox_count = 3
                  └─────────┘   └─────────┘   └─────────┘
   pop (the worker that owns the actor)          post (any thread)
```

`kqvm_actor_mailbox_post` allocates the message, copies the argument array, then links
it at the tail under `mailbox_mutex`. `kqvm_actor_mailbox_pop` detaches the head and returns the
message to the caller, which frees it with `kqvm_actor_message_destroy`; this function
also frees the transfers the message carries. Any thread can post
while the owning worker pops: the actor's `mailbox_mutex` protects both.
The mailbox has no bound.

**What becomes of the mail.** A posted message is never silently lost: it is
run, or its correlation fails (`kqvm_actor_fail_skipped_message`), which raises an
`ActorException` in whoever waits for it (15.13).

| State of the actor when the message is popped | Fate of the message |
|---|---|
| in service | run, in order of arrival |
| blocked on a wait (`sched_blocked`) | stays queued; the actor is not enqueued while its wait lasts (15.9) |
| faulted (`cpu.status == FAULTED`), not restarted | destroyed without being run; its correlation fails |
| stop requested (`stop_requested >= 2`) | same, except `onStop` (15.19) |
| stopped (`state == STOPPED`) | same |
| restarting | **kept**: the mailbox is rebuilt behind the restart hooks ([16.4](16-supervision.md#164-restarting-an-actor-one-for-one)) |
| registry destroyed | the remaining messages are destroyed with their transfers |

## 15.5 Identity: `aself` and `asender`

| Instruction | Reads | Result in `R[A]` |
|---|---|---|
| `actor_self d` (`ASELF`, 0xDD) | `cpu->actor_id` (1 for the root) | tag `ACTOR_REF` |
| `actor_sender d` (`ASENDER`, 0xDE) | `cpu->current_sender` | tag `ACTOR_REF`, value `KQVM_CPU_NO_SENDER` outside a message |

Neither consults the registry. `current_sender` is set to `msg->sender_id` at the
start of each message. `KQVM_CPU_NO_SENDER` is 0, `nil`. A synthetic message (lifecycle, timer, signal) has
`KQVM_ACTOR_NO_SENDER`, the same value, defined in `actor.h`. **A call to `nil`**
(`acall`, `acallw`, `acalla`) raises `ActorException` before anything is sent
("no actor: the actor reference is nil …"); an unknown id other than 0, which only a
program that fabricates an id can produce, stays a fault.

An `ACTOR_REF` is always an **opaque id**, never an address: an actor is
reached only through `kqvm_actor_lookup`.

**Two values are reserved**, and are never those of a created actor: 0, `nil`
(`KQVM_ACTOR_NIL`, also "no sender"), and `0xFFFFFFFFFFFFFFFF` (`KQVM_ACTOR_RESERVED_ID`,
with no meaning at all). The root has id 1 (`KQVM_ACTOR_ROOT_ID`). **A reference has neither order nor density**: it is a registry counter, and it
may become something else, such as an index and a random draw. Nothing may rely on its
value: neither Koloq code (the language lets it be neither read, nor compared, nor fabricated), nor
the tools. The DAP and `lang.actor.list` walk the registry's places, in order of
creation, not the identifiers. A field, an element or a root of an actor class
holds an identifier: the collector, the compactor, the deep copy and the
`serialize` codec read it as such (`kqvm_rtti_holds_id`), and `cast` accepts it as an
`ACTOR_REF`.

## 15.6 Creating an actor: `aspawn` and the pools

`actor_spawn d, T, n` (`ASPAWN`, 0xD8, iABC) creates an actor of the class named by
the function's `K[B]` entry, its `n` `init` arguments (`C`) in
`R[A+1..A+n]`. `actor_spawn_pool d, T, n` (`ASPAWNP`, 0xD9) also reads the pool's name,
a string, in `R[A+1+n]`, and resolves it with `kqvm_actor_registry_get_or_create_pool`.
Both call `kqvm_vm_actor_spawn` (`actor_glue.c`); only the pool differs. The returned
id goes to `R[A]`, tagged `ACTOR_REF`.

```mermaid
flowchart TB
    A[".actor config of the class (ch. 16);<br/>refusal: spawn_error"] --> B["[actor].pool if no pool is named;<br/>globals mutex created if missing"]
    B --> C["kqvm_actor_spawn (actor.c):<br/>private mem + cpu, id assigned,<br/>cpu.self_actor, actor_registry, globals"]
    C --> D["kqvm_vm_init_actor: a VM on the creator's<br/>program; actor->vm, pool, supervision,<br/>registration of [actor].name"]
    D --> E["instance on the actor's heap<br/>(kqvm_cpu_new_class_instance), first word =<br/>KQVM_VTABLE_WORD(kqvm_vm_vtable_index)"]
    E --> F["post __init_fields__"]
    F --> G["post init(args)<br/>args read from the slots, wrapped,<br/>kept in init_args"]
    G --> H["post onStart"]
    H --> I(["R[A] = ACTOR_REF(id)"])
```

The spawn only allocates and posts: a worker runs `__init_fields__`,
`init` and `onStart`, in this order, like any other message. A message sent
to the actor just after the spawn arrives behind them in the FIFO.

**On the first spawn**, `kqvm_vm_actor_spawn` fills `kqvm_actor_vm_hooks` (prepare a
message, run it, read its reply, deliver an expected reply, free the VM,
find a lifecycle hook, first word of a new instance): it is through these
pointers that the engine of `runtime.c`, which does not know the shape of a frame,
reaches the actor's VM (`actor_glue.h`).

**The lifecycle hooks** are found by name in the class's virtual method
slots (`kqvm_actor_lifecycle_slot`, which keeps the **last** slot
carrying that name: the one of the most derived override), then read in the vtable of
the actor's VM (`kqvm_vm_lifecycle_fn`: `vm->vtables[…].fns[slot]`). The message carries
the reference of the function found (`kqvm_vm_fnref_of`). A slot's name matches
if it is equal to the hook, or if it is after removing a final mangling suffix (`_`
followed by digits, or `_s` followed by 10 lowercase hexadecimal digits:
`kqvm_name_matches_hook`). A missing hook is simply not posted.

**A vtable without allocation.** The class's table lives in C memory
(`vm->vtables`): building it allocates nothing in the actor's heap, and the instance
is held by no C variable during a collection. `kqvm_cpu_new_class_instance`
writes the hidden words of a class with several parents ([08](08-classes.md)).

**Spawn refused.** An unusable `.actor` descriptor fills `vm->spawn_error`:
the instruction then raises `ActorException` with that message, in the creator
(`SPAWN_FAILED` in `cpu.c`). Any other failure (unknown class, memory) faults
the creator.

**Actor heap exhausted at spawn.** `instance_addr` is then 0, the spawn succeeds
anyway, and the actor faults on its first message; supervision takes over.

**The pools.** `kqvm_actor_registry_get_or_create_pool` creates a `kqvm_scheduler_t` on
the first name seen (`[runtime.pools.<name>].threads` workers, otherwise
`pal_hardware_concurrency()`), which the registry owns; a name already seen returns the same pool
(comparison by content, under `reg->mutex`). All of an actor's messages, including
its hooks, go through `kqvm_actor_dispatch_scheduler`: `actor->pool` if it is set,
otherwise `reg->scheduler`. `main.c` publishes the default pool under the name `"actors"`
(`kqvm_actor_registry_publish_default_pool`), without the registry becoming its
owner (`owns_sched = 0`).

## 15.7 Sending a message

| Instruction | Syntax | Effect | Result |
|---|---|---|---|
| `actor_call a, T.m, n` (`ACALL`, 0xDA) | plain call | posts a `MSG_CALL` and continues | nothing |
| `actor_call_wait d, T.m, n` (`ACALLW`, 0xDB) | `await` | posts a `MSG_WAIT`, then waits for the reply | the reply in `R[A]` |
| `actor_call_async d, T.m, n` (`ACALLA`, 0xDC) | `async` | posts a `MSG_ASYNC` and continues | a `FUTURE` (the correlation id) in `R[A]` |
| `future_wait d, f` (`FWAIT`, 0xE4) | waiting on a future | waits for the correlation of `R[B]` | the reply in `R[A]` |

The three sends are iABC words: `R[A]` holds the target (then, for `actor_call_wait`
and `actor_call_async`, the result), `B` is the index of the `K[]` entry that carries
the method identifier (the vtable slot with bit 63, which the linker writes), `C` the
number of argument **slots**, placed in `R[A+1..A+C]` as for a call
([06](06-calls.md)):

```
    mov   r2, 30
    actor_call_wait r1, Account.withdraw, 1   ; r1: the target, then the reply; the argument in r2
```

`kqvm_vm_actor_post` (`actor_glue.c`) follows the same steps for all three:

1. **Find the target** with `kqvm_actor_lookup`. An unknown id faults the caller.
   The `[actor].call_wait_timeout_ms` of its class is read at this moment, the target being
   then certainly alive.
2. **Read the arguments** from the slots (`kqvm_vm_args_to_vals`): one value per slot,
   except a struct or a tuple by value, which takes its tag slot and its payload
   slots and travels by the address of its bytes in the stack. At most
   `KQVM_MAX_ACTOR_MSG_ARGS` (32).
3. **Wrap** each argument that references the caller's heap in a transfer
   (`kqvm_actor_relocate_args`, 15.12).
4. **Create the correlation** of a `MSG_WAIT` or a `MSG_ASYNC`
   (`kqvm_actor_registry_new_correlation_id`, then `set_reply_target`: the entry records
   the actor that will reply).
5. **For a wait, look for a cycle** (`kqvm_actor_registry_begin_wait`, 15.9) before
   posting.
6. **Post and schedule** in a single operation (`kqvm_actor_mailbox_post_and_schedule`),
   on the target's scheduler.

The message keeps the **raw** `method_id`: it is resolved in the recipient's VM at
the moment the message runs (`kqvm_vm_actor_method_fn`). A slot (bit 63) is read in
the vtable of the actor's instance, so a virtual call resolves according to the class of the
receiver; a function reference is resolved by `kqvm_vm_resolve_fnref` (a bare
index, without the `KQVM_FNREF_BIT` bit, is taken as a function of module 0).

```mermaid
sequenceDiagram
    participant A as Caller
    participant R as Registry
    participant S as B's scheduler
    participant W as Worker
    participant B as Actor B
    Note over A: actor_call r1, T.m, n
    A->>R: kqvm_actor_lookup(ref)
    R-->>A: actor B
    A->>A: reads the arguments in R[A+1..A+n]
    A->>A: wraps those in its heap (transfers)
    A->>S: post_and_schedule, under sched.mutex
    Note over S: message at the tail of B's mailbox,<br/>pending + 1, B enqueued if it is free
    A->>A: continues at once
    S->>W: a worker takes B (sched_running = 1)
    W->>B: kqvm_actor_mailbox_pop
    W->>B: setup_message: new frame, opens the transfers
    W->>B: kqvm_vm_actor_run until the return to the sentinel
    W->>W: kqvm_actor_message_destroy
    W->>S: end of turn: pending - 1, re-enqueues B if mail remains
```

For `await` and `async`, the correlation is created before the post: an unresolved
entry of `pending_replies[]` therefore exists even before the message is posted. The reply thus
always has somewhere to go, however fast the target replies.

```mermaid
sequenceDiagram
    participant A as Caller
    participant R as Registry
    participant B as Target (other thread)
    Note over A: actor_call_async
    A->>R: new_correlation_id returns c
    A->>B: posts MSG_ASYNC(c), arguments wrapped
    A->>A: R[A] = FUTURE(c), continues
    B->>B: runs the message
    B->>B: wraps the reply in a transfer
    B->>R: resolve_reply(c, transfer)
    Note over R: no waiter: the entry stays, resolved
    Note over A: later, future_wait d, f
    A->>R: register_waiter(c): already resolved
    R-->>A: transfer, entry removed
    A->>A: opens the transfer in its heap, writes R[A]
```

A correlation is consumed only once: a second `future_wait` on the same
future does not find it (15.9 says what happens then). `FUTURE` and `ACTOR_REF` are
integers: they cross actors without a transfer.

### A bounded mailbox

The class's descriptor bounds the method messages (`[mailbox] limit`, `when_full`).
`kqvm_vm_actor_post` goes through `kqvm_actor_mailbox_offer`, which counts these messages
(`mailbox_counted`; a lifecycle message is never counted) and applies the
policy:
- `reject` refuses (`KQVM_POST_REFUSED`: `MailboxFullException` for an `await` or an
  `async`, and a send without a reply discarded and counted in `mailbox_dropped`);
- `drop-oldest` removes the oldest counted message, whose caller receives the exception
  (a transfer made by `kqvm_cpu_new_exception`);
- `wait` puts the message in the overflow queue (`overflow_head`) with the sender's
  admission token. The sender waits for this token like a reply (an actor yields its
  thread); the token takes part in the wait graph, hence the deadlock `A -> B -> A`.
  `kqvm_actor_mailbox_pop` admits the waiting messages as room frees up, and
  resolves their tokens. Past the call timeout, the message is taken back from the queue
  (`kqvm_actor_withdraw_queued`). An `await` has no admission token: it waits for its reply
  only, under the same limit (its `within`, else the call timeout); when that passes while its
  message is still in the overflow queue, the message is taken back by its reply's correlation
  (`kqvm_actor_withdraw_queued_call`) and the `await` raises `MailboxFullException`, not
  `ActorTimeoutException`.

The scheduler's `pending` count follows an overflowing message from its entry, and a
`drop-oldest` replacement in place of the one it removes.

## 15.8 Running a message

A worker pops a message and calls `kqvm_actor_run_one_message` (`runtime.c`). This
function first sets aside the message of a stopped or stopping actor (15.19), then
calls `kqvm_actor_begin_message`, which prepares the frame (`kqvm_actor_setup_message_frame`,
which hands over to `kqvm_actor_vm_hooks.setup_message`, that is
`kqvm_vm_actor_setup_message`) and calls `kqvm_actor_drive`.

**The frame starts again from the bottom of the stack.** An actor keeps nothing in its slots from one
message to the next; only its state object persists. The preparation resets the call
stack (`vm->depth = 0`), clears `EXC` (`vm->regs[0]`), `parked_count`,
`finally_count`, `vm->uncaught`, `message_done` and `cpu->last_uncaught_exc_addr`:
parked exceptions or a `finally` in progress from a message ended on an exception
would designate frames that are gone.

```
 vm->stack
 ┌──────────────────────────┐  slot 0: the synthetic root frame (vm->root_fn,
 │ message result           │          frame_size 1, its code is the sentinel word);
 ├──────────────────────────┤          the reply arrives there through `ret`
 │ self                     │  slot 1 = base of the message's window, slot 0 of the method:
 │                          │          instance_addr tagged ADDRESS (or its view, see below)
 ├──────────────────────────┤
 │ argument 0               │  opened from their transfers; a struct or a tuple
 │ …                        │  takes its tag slot and its payload slots
 ├──────────────────────────┤
 │ rest of the window       │  zeroed up to frame_size
 └──────────────────────────┘
 vm->calls[0] = { ret_pc = &vm->sentinel_word, base = vm->stack, fn = &vm->root_fn, ret_slot = 0 }
 vm->base = vm->stack + 1, vm->fn = the method, vm->pc = its first word
```

- **The method.** `kqvm_vm_actor_method_fn` resolves `method_id` (15.7). Not found: the
  actor's CPU faults at once (`fault_opcode = CALLM`). A window larger than the
  stack region does the same.
- **`self`** is the address of the instance, tagged `ADDRESS` and not with the actor's
  class: a value of an actor class is an actor id for the collector and the
  compactor, never a heap address. It is `instance_addr`, a C root of the CPU, that
  holds the instance (15.18). A method of a parent that is not on the first
  chain of the class receives the view of that parent (`kqvm_vm_self_view` at the type of its
  first parameter, [08](08-classes.md)).
- **Opening the arguments.** Each transfer is copied into the recipient's heap
  (`kqvm_value_transfer_open`, without consuming it: the message keeps it and frees it on its
  destruction), with collections suspended until all the arguments are in the
  slots: before that, only C variables hold them. An opened struct or tuple
  (its copy on this heap, by its address) is copied into the slots
  (`kqvm_vm_composite_to_slots`). The arguments stop at `param_count` slots.
- **Name of a timer.** An `onTimer` message carries `timer_name_idx` instead of arguments:
  the string is created here, on the recipient's heap (15.15), and passed as the only
  argument.

`kqvm_actor_drive` calls `kqvm_actor_vm_hooks.run` (`kqvm_vm_actor_run`), which runs
`kqvm_vm_run(vm, 0)` as long as `vm->message_done` is zero and the status is
`RUNNING`. The method's `ret` pops `calls[0]`, stores the result in slot 0 and
lands on the sentinel word: the loop sets `message_done` and returns
([06](06-calls.md)). Then `kqvm_actor_drive_message` handles the end of the message and
`kqvm_actor_drive` completes a requested stop (`kqvm_actor_finish_stop`, 15.19):

| Status at the stop | What follows |
|---|---|
| `RUNNING`, `message_done` | if a reply is expected: `kqvm_vm_actor_reply` reads it in slot 0, `kqvm_value_transfer_wrap` wraps it, `kqvm_actor_registry_resolve_reply` delivers it |
| `YIELDED` | nothing: the message is suspended (15.9) |
| `FAULTED` | `onError`, then failure delivered to the caller or supervision (15.13, [16](16-supervision.md)) |
| `TERMINATED` | the message is abandoned (actor stopped by the debugger, 16.1) |

A reply is read only if the method declares one (`vm->message_return_type`). A
composite reply by value is returned as the address of its bytes in the slots
that follow slot 0: the transfer copies them at once.

An exception that nothing catches in the message stops at the root frame:
`kqvm_vm_raise` does not go up beyond a call whose return is the sentinel. It
stays in `vm->uncaught`, which `kqvm_vm_actor_run` copies into
`cpu->last_uncaught_exc_addr` ([09](09-exceptions.md)).

## 15.9 Suspension and resumption

An actor that waits for a reply must not block its thread: the worker serves
other actors meanwhile. The VM can stop in the middle of a message: an
instruction that waits (`actor_call_wait`, `future_wait`, a `calln` of a native that
waits) requests suspension (`kqvm_cpu_request_yield`, which sets `has_pending_yield`),
then `YIELD_IF_ASKED` stores the current state (`SYNC`: `base`, `fn`, `pc`) in `kqvm_vm_t`
and returns `KQVM_STATUS_YIELDED`. The actor's VM (its slots, its call stack, its
parked exceptions) is by itself the continuation: resuming is only a new
call to `kqvm_vm_actor_run` ([05](05-execution.md)).

`kqvm_actor_wait_for_correlation` (`runtime.c`) chooses the wait mechanism according to the
caller:

| Situation | Mechanism |
|---|---|
| No concurrent scheduler in the registry (neither default nor named pool: `kqvm_actor_registry_has_concurrent_scheduler`) | synchronous draining: `kqvm_actor_scheduler_run_until` runs the mailboxes on this thread until the reply; a pass without progress = the reply will never come, the caller faults |
| Root (`self_actor == NULL`), or nested call (`nested_call_depth > 0`) | real OS wait: `kqvm_actor_registry_wait_reply_blocking` on `reg->reply_cond` |
| Actor run by a worker | `register_waiter` then yield |

The "nested call" case (`kqvm_cpu_waits_in_place`) covers an `await` made from
`reflect.invoke` or an FFI callback: `kqvm_vm_nested_call` has incremented
`nested_call_depth`, native C frames are on the thread's stack, and a yield cannot
cross them ([06](06-calls.md)).

**The reply's register.** `kqvm_actor_wait_for_correlation` receives as its
destination `KQVM_WAIT_REG` (1): the opened reply arrives in `cpu->r[1]`, a register
of the `kqvm_cpu_t` that the frames do not use. The instruction records in `vm->wait_slot`
the slot `A` that must receive it. When the wait resolves in place (draining, root,
nested call, reply already there), the handler copies `cpu->r[1]` into
`R[A]` at once.

**A cycle of waits.** Before posting a `MSG_WAIT`, `kqvm_vm_actor_post` registers
the wait (`kqvm_actor_registry_begin_wait`): the correlation's entry records
the actor that waits, and the registry follows the chain "A waits for B, which waits for C…". If
the wait would close a cycle, the message is not posted (the correlation is removed) and
the instruction raises `ActorException` with the path (`deadlock: A -> B -> A`,
`kqvm_actor_throw_deadlock`). `future_wait` makes the same check on the correlation
of the future.

```mermaid
sequenceDiagram
    participant W1 as Worker 1
    participant A as Actor A
    participant R as Registry
    participant W2 as Worker 2
    participant B as Actor B
    W1->>A: runs a message
    A->>R: new_correlation_id returns c
    A->>B: actor_call_wait: posts MSG_WAIT(c)
    A->>A: vm->wait_slot = A; sets pending_wait_* and has_pending_wait
    A->>R: register_waiter(c, A, KQVM_WAIT_REG)
    A-->>W1: yield (KQVM_STATUS_YIELDED)
    W1->>W1: sched_blocked = 1, serves other actors
    W2->>B: runs MSG_WAIT(c)
    B->>R: resolve_reply(c, transfer)
    R->>A: kqvm_actor_end_wait: wait_outcome = transfer (still closed),<br/>sched_resume_pending = 1
    Note over A: a worker takes A and writes cpu.r[1]
    A->>A: kqvm_actor_resume_message: opens r[1],<br/>kqvm_vm_actor_deliver stores it in R[wait_slot],<br/>then kqvm_actor_drive
```

`register_waiter` closes the race with a reply that has already arrived: if the correlation is
resolved at the moment of registration, it returns the value at once and the actor does not
yield.

Two details of ordering matter:

- The waiter sets `pending_wait_*` and `has_pending_wait` **before**
  `register_waiter`: from the registration on, another thread can claim the wait.
- A thread that ends a wait (a reply, a failure, a time limit) writes nothing in the waiter's
  CPU. It posts the outcome with `kqvm_actor_end_wait` (`kqvm_actor_t.wait_outcome`, under the
  scheduler's mutex), and the worker that takes the waiter writes it into the CPU. A parked actor
  can be held meanwhile (`kqvm_scheduler_hold_waiting`: an image in progress, a reply copied
  straight into its heap), its frames read by another thread. `complete_reply` removes the entry
  and releases `reg->mutex` **before** posting, so that no thread holds both mutexes.

If the wake-up arrives while the worker has not finished giving control back (`sched_running`
still 1), the enqueue is refused but `sched_resume_pending` is set; the worker's end of
turn sees this flag and enqueues the actor instead of parking it.

**Where the reply is deposited.** The worker that takes the waiter writes its CPU according to the
outcome posted; `kqvm_actor_resume_message` then finishes the work, on the same thread.

| Wait | Written before the resumption | On resumption |
|---|---|---|
| `actor_call_wait`, `future_wait` | `cpu.r[KQVM_WAIT_REG]` (closed transfer) | open the transfer in `r[1]` (`kqvm_actor_open_reply_reg`), then store it in the slot `vm->wait_slot` of the suspended frame (`kqvm_actor_vm_hooks.deliver` = `kqvm_vm_actor_deliver`); `pc` is already after the instruction |
| native (`all_responses`, `first_response`, blocking native) | `cpu.pending_wait_native_value` | the `calln` is run again, the native reads the value (15.14, 15.16) |
| failure, all kinds | `pending_wait_faulted = 1`, `pending_wait_failure` | raise the target's exception (15.13); for a blocking native, fault of the CPU |

`kqvm_actor_open_reply_reg` tags a composite reply as `alloc` would
(`kqvm_cpu_alloc_tag`, the address of its copy on the heap); `kqvm_vm_reply_to_slot` then
copies its bytes into the payload slots that the caller has reserved
behind `R[A]`: a frame slot holds the composite itself ([02](02-memory.md)).

**Unknown correlation.** A `future_wait` on an already consumed future finds no
entry: nothing will ever resolve that wait. The `future_wait` handler
checks this before any wait (`kqvm_actor_registry_has_correlation`), writes
`kqvm: invalid or already-consumed future handle` and faults;
`kqvm_actor_wait_for_correlation` repeats the test on the paths with a concurrent
scheduler.

**Timeout of an `await`.** Without a configured timeout, a wait has no limit. The timeout comes
from `[actor].call_wait_timeout_ms` of the called class (read at the moment of posting, the target
is then alive), otherwise from `[runtime].call_wait_timeout_ms` of `runtime.toml`
(`kqvm_runtime_config_call_wait_timeout_ms`); a `future_wait` has only the second, since a
future does not say which actor it waits for. Under the debugger, never a timeout. Past the
timeout, `ActorException` (`call timed out after <n> ms`, `kqvm_actor_throw_call_timeout`),
catchable:

| Path | With a timeout |
|---|---|
| synchronous draining | none: it exists only in the C tests, without a scheduler |
| wait in place | `kqvm_actor_registry_wait_reply_until`: at the deadline, the entry is removed under `reg->mutex` |
| yield | after `register_waiter`, an internal timer (`kqvm_timer_manager_arm_internal_wait`) on **the call's correlation**; at the deadline, `kqvm_timer_deliver_timeout` claims the waiter with `kqvm_actor_registry_timeout_waiter` and posts the outcome (`pending_wait_timed_out` on resumption); `kqvm_actor_resume_message` raises the exception |

The reply and the deadline compete for the same entry: the first removes it, the other
finds nothing. A reply that arrives after the deadline therefore finds no entry:
`complete_reply` frees it (`kqvm_value_transfer_drop`, or `free` of a failure). A timer
whose reply won stays armed until its deadline and then does nothing: a
bounded `await` costs one timer entry per call, for the duration of the timeout.

## 15.10 Schedulers and threads

```mermaid
flowchart LR
    subgraph MAIN ["Main thread"]
        ROOT["Root VM<br/>kqvm_vm_run, then drain"]
    end
    subgraph DEF ["Default pool “actors”<br/>--workers N (default: number of cores)"]
        W1[worker]
        W2[worker]
    end
    subgraph NAMED ["Named pools<br/>(actor_spawn_pool, createPool)"]
        P1[worker]
    end
    T["Timer thread"]
    RS["Delayed-restart thread"]
    SIG["Signal thread"]
    BL["Detached threads<br/>one per blocking native call"]
    IO["I/O reactor thread<br/>every socket call that waits"]
    ROOT -->|posts| DEF
    ROOT -->|posts| NAMED
    T -->|"posts onTimer"| DEF
    SIG -->|"posts on_signal"| DEF
    RS -->|"re-instantiates"| DEF
    BL -->|"resolve_reply"| DEF
    IO -->|"resolve_reply"| DEF
```

(The arrows to the default pool also hold for a named pool: each post
goes through the scheduler of the target actor.)

`kqvm_scheduler_t` is a queue of ready actors (`run_queue_head/tail`, linked by
`sched_next`), a `pending` counter, a `shutdown` flag, a mutex and a condvar.

**A worker** (`kqvm_scheduler_worker_main`) takes an actor from the queue, under
`sched->mutex`, sets `sched_running` and reads `state` (a `STOPPED` actor runs
nothing). Outside the lock, it resumes the suspended message (`sched_resume_pending`)
or pops a new one: it runs it, or makes it fail if the actor is stopped or
faulted. Then, under the lock again:

| End of turn | Action |
|---|---|
| `state == RESTARTING` (delayed restart in progress) | keep `sched_running`, decrement `pending` (16.6) |
| status `YIELDED` | release; enqueue if `sched_resume_pending`, otherwise `sched_blocked = 1`; `pending` unchanged |
| otherwise | release, decrement `pending`, re-enqueue if mail remains |

```mermaid
stateDiagram-v2
    state "Idle" as Idle
    state "Queued (sched_queued)" as Queued
    state "Running (sched_running)" as Running
    state "Blocked (sched_blocked)" as Blocked
    [*] --> Idle
    Idle --> Queued: post_and_schedule
    Queued --> Running: a worker takes it
    Running --> Idle: message done, mailbox empty
    Running --> Queued: message done, mail waiting
    Running --> Blocked: yield
    Blocked --> Queued: kqvm_scheduler_wake
```

An actor is never enqueued if it is already `sched_queued`, `sched_running` or
`sched_blocked` (`kqvm_scheduler_enqueue_locked`). This is what guarantees that **only one
thread at a time** touches an actor's VM, CPU and heap. `kqvm_scheduler_schedule`
counts new work (`pending++`); `kqvm_scheduler_wake` resumes work already
counted.

**Posting and scheduling are a single operation.** `kqvm_actor_mailbox_post_and_schedule`
holds `sched->mutex` during the post and the `pending++`. Separated, a worker could see
the message, process it and decrement `pending` before the increment: `pending` would stay
above the real count, and `drain` would never return. Without a scheduler
(`sched == NULL`), the function reduces to `kqvm_actor_mailbox_post`.

**`kqvm_scheduler_drain`** waits until `pending` is 0, no user timer is
armed (`kqvm_timer_manager_has_armed`) and no delayed restart is in
progress (`kqvm_restart_scheduler_has_pending`). A periodic timer that is never cancelled
therefore keeps the program alive.

**`kqvm_scheduler_shutdown`** sets `shutdown` and joins the workers. A worker exits
only when the queue is empty: work already enqueued is finished.

**The single-threaded scheduler** (`kqvm_actor_scheduler_run`) serves when no concurrent
scheduler exists, that is in the C tests that build their own
registry. It sweeps the actors and runs one message at a time, until a pass without
work. It ignores a `RESTARTING` actor, and empties without running them the messages of a
`FAULTED` actor (failing their correlations).

## 15.11 What is shared, and the locks

| Lock | Protects |
|---|---|
| `kqvm_actor_registry_t.mutex` | actor array, ids, `pending_replies`, named pools, `peek_waiters`, names, fatal error, config cache |
| `kqvm_actor_registry_t.group_supervision_mutex` | group restart decisions (16) |
| `kqvm_actor_t.mailbox_mutex` | an actor's mailbox |
| `kqvm_scheduler_t.mutex` | run queue, `pending`, `shutdown`, the `sched_*` fields of the actors it serves, and the write of `state` by `kqvm_actor_terminate` |
| `kqvm_globals_t.mutex` | the bytes of the globals (15.2) |
| `kqvm_timer_manager_t.mutex`, `kqvm_restart_scheduler_t.mutex` | the timer heap, the restart heap |

The other fields of an actor (`cpu`, `vm`, `mem`, `instance_addr`, `msg_*`, `await_*`,
`stop_requested`) have no lock: only the thread that owns the actor
(`sched_running`) touches them. An outside thread (timers, signals) never reads
`cpu.status` or `state` before posting; it is the worker that decides, when popping, to
skip the message of a faulted or stopped actor.

**Lock order** (to respect in any new code):

- `sched->mutex` **then** `mailbox_mutex` (post, worker's end of turn, end of
  restart).
- `group_supervision_mutex` **then** `reg->mutex` (selection of a group's siblings).
- `sched->mutex` **then** the timers' or the restarts' mutex (`drain`).
- `reg->mutex` is **never** held at the same time as a `sched->mutex`.
- The timer thread and the restart thread release their own mutex before
  posting or re-instantiating: holding it would invert the order of `drain`.
- The globals lock surrounds a single access and is never held with another.

## 15.12 The transfer heap: arguments, replies, exceptions

A value that references the sender's heap can neither be read as is by the
recipient (15.1), nor be copied directly into the recipient's heap: the recipient
may be running at the same moment on another thread, and the pending copy would be
held by no GC root. The VM therefore goes through a **transfer heap**, which
belongs to no one.

```
 sender (its thread)                 in transit                     recipient (its thread)
 ┌───────────────────┐   wrap    ┌────────────────────────────┐   open   ┌───────────────────┐
 │ heap A: "abc", [1,2]──copy───►│ kqvm_value_transfer_t       │──copy───►│ heap B: "abc", [1,2]
 └───────────────────┘           │ mem: private heap (64 KiB→)│          └───────────────────┘
                                 │ cpu: runs nothing,         │
                                 │      gc_suspended = 1      │
                                 │ val: the copy, with the    │
                                 │      value's tag           │
                                 └────────────────────────────┘
  value sent: tag = KQVM_TYPE_TRANSFER (0xFFFF), as.u64 = C pointer
```

| Function | Role |
|---|---|
| `kqvm_value_transfer_wrap(src_cpu, v)` | copies `v` into a new transfer; returns `v` unchanged if it does not reference the heap of `src_cpu`; returns `NONE` if host memory runs out |
| `kqvm_value_transfer_open(dst_cpu, v, consume)` | copies the content into the heap of `dst_cpu`, collections suspended; frees the transfer if `consume`; returns `v` unchanged if it is not a transfer |
| `kqvm_value_transfer_dup(v)` | copy of a transfer (replayed `init` arguments) |
| `kqvm_value_transfer_drop(v)` / `_free(t)` | frees a transfer that was never opened |
| `kqvm_value_transfer_capture` / `_release` | variant for an address (the target's exception) |

**What is never wrapped** (`kqvm_value_needs_transfer`): 0, an `ACTOR_REF`, a
value already in transit, a primitive, an address outside the heap (pool literal,
global). A composite by value is always copied, wherever its bytes are, the stack
included.

**Size.** A transfer starts with 64 KiB of heap (4 KiB stack) and, if the copy does not
fit, starts again with 8 times more, up to 256 MiB. Its memory is reserved, then
committed as it is used ([2.1](02-memory.md#21-the-arena)): only the written pages
cost.

**The copy** is that of `clone` (`kqvm_deep_copy_value_ex`, `deepcopy.c`): strings,
arrays, classes, structs, tuples, variants and maps; sharing and cycles are
preserved. An actor instance is never duplicated. The first word of a copied class
instance (its vtable word, which has meaning only for the source VM) is reset to
zero: the owning VM rewrites it from the object's header on the first method
call (`kqvm_vm_object_vtable_word`, [08](08-classes.md)).

**`exclusive` classes and `transient` fields.** The copy has three modes
(`kqvm_deep_copy_value_mode`):
- `KQVM_COPY_CLONE` (`clone`) refuses an object of an `exclusive` class: the copy is
  abandoned and `L_CLONE` raises `CloneException`, naming the class, and the field that makes it
  `exclusive` when it is so by the rule (`kqvm_rtti_exclusive_reason`);
- `KQVM_COPY_MOVE` (the capture of a transfer, `kqvm_value_transfer_capture_val`) copies the object,
  then empties the original once the copy has succeeded: its fields zeroed, the vtable word kept.
  An alias left in the sender reads a null handle, which the natives refuse;
- `KQVM_COPY_PLAIN` copies everything (the exit of a transfer toward the recipient).

A `transient` field is left at zero by every copy. The copy lists the rebuilt objects
whose class has such fields (`kqvm_rtti_class_has_transient`). `Class@__init_transient__` is then
called on each, parents first (`kqvm_vm_init_transients_on`, collection suspended), at a
place where a frame exists:
- after `clone`, in `L_CLONE`;
- at the end of the preparation of a message, before its handler;
- when a reply is opened (`kqvm_actor_open_reply`);
- after `deserialize`, once the other fields are read.

The `exclusive` mark comes from the `XCLS` block ([03](03-types-and-rtti.md)). A reflection
box (`lang.reflect.Any`) is followed by the copy as by the collector
(`reflect_any_class`).

**Who opens what:**

| Value | Wrapped by | Opened by |
|---|---|---|
| Argument of a message | the sender (`kqvm_actor_relocate_args`) | the recipient, in `kqvm_vm_actor_setup_message`; the message keeps the transfer and frees it on its destruction |
| Arguments of `init` | the spawn; `init_args` keeps the originals, each message receives a copy | the recipient |
| Reply | the target, in `kqvm_actor_drive_message` | the caller (`kqvm_actor_open_reply`), which consumes it |
| Exception of the target | the target (`kqvm_value_transfer_capture`, before `onError`) | the caller (`kqvm_actor_raise_callee_failure`) |
| Reason of `onRestart` | the restarting actor | itself, at the `onRestart` message |

The registry frees on its destruction the replies and failures never consumed (an
`async` never awaited, the other futures of a `first_response`).

## 15.13 A target that crashes

When a message that expects a reply ends in a fault, the caller receives **the target's
exception**, raised at the instruction that waits, where its `try` can catch it.

```mermaid
sequenceDiagram
    participant A as Caller
    participant R as Registry
    participant B as Target
    A->>B: MSG_WAIT(c)
    B->>B: throw, not caught: FAULTED
    B->>B: captures the exception in a transfer
    B->>B: onError(exc), if it exists
    B->>R: fail_reply_with(c, transfer)
    B->>B: status reset to RUNNING: the actor keeps serving
    R-->>A: failure
    A->>A: kqvm_actor_raise_callee_failure: copies the exception<br/>into its heap, kqvm_raise_or_propagate
    A->>A: kqvm_vm_reraise_uncaught: raised through the VM's<br/>try table, at the instruction that waits
```

- **Target side.** An exception that the method does not catch goes up to the
  message's root frame; `kqvm_vm_actor_run` copies it from `vm->uncaught` into
  `cpu->last_uncaught_exc_addr` (15.8). A faulted message that expects a reply
  **never** goes through supervision: the failure belongs to the caller.
- **Caller side.** The exception is copied into its heap
  (`kqvm_value_transfer_release`), then `kqvm_raise_or_propagate` chains it to the current
  exception (`cause`), sets it in `cpu->last_uncaught_exc_addr`, a root of the CPU, and the
  CPU becomes `FAULTED`. The VM raises it again at once through its own `try` table
  (`kqvm_vm_reraise_uncaught`, [09](09-exceptions.md)): in the instruction's
  handler (`RERAISE_UNCAUGHT_OR_END`) when the wait resolved in place, at the
  start of `kqvm_vm_actor_run` when a worker resumes the message. If the target faulted
  without an exception object (raw VM fault), the caller receives an `ActorException`
  (`koloq_actor_exception`). Not caught, it faults the caller like a
  `throw`.
- **A message that an actor will never process** (faulted, stopped or stopping
  actor) fails its correlation (`kqvm_actor_fail_skipped_message`): the caller
  receives an `ActorException` instead of waiting forever.

All the consumption paths go through `kqvm_actor_raise_callee_failure`: the
three of `actor_call_wait`/`future_wait` (draining, OS wait, resumption by a worker) and the variants
of `all_responses`/`first_response`.

## 15.14 `all_responses` and `first_response`

These are natives called by `calln`; `kqvm_native_call` chooses the root
or worker version with `kqvm_cpu_waits_in_place`.

| Native | Id | Behaviour |
|---|---|---|
| `await all_responses(futures)` | `0x0501` | waits for each future in order; returns an `array<T>` |
| `await first_response(futures)` | `0x0502` | waits for **the first future of the list** (not the first resolved) |
| `await all_responses(futures, timeoutMs)` | `0x0504` | like `all_responses`, without consuming until everything is ready; `ActorException` if the timeout expires |
| `await first_response(futures, timeoutMs)` | `0x0505` | like `first_response`, bounded; `ActorException` if the timeout expires |

**The type of the result.** The type of the element `T` is read in the
`KQVM_TDK_FUTURE` descriptor of the array received. The type `array<T>` must already exist in the
program's RTTI (`kqvm_find_dynamic_array_type`); the VM does not create one at run time.

**Resuming a native.** When a native requests a yield and the actor has an active native
wait (`self_actor->await_active`), the `calln` handler (`cpu.c`) moves
`pc` back two words, the iABx word and its iAx extension word: the resumption **runs again**
the `calln`, arguments copied from the same slots. The native tells the first call
from a resumption by `await_active`/`await_native_id`, and keeps its state in the
`await_*` fields of the actor. It waits for each future with
`kqvm_actor_registry_register_native_waiter`: the reply arrives in
`cpu->pending_wait_native_value`, not in a register, because a native reads and
writes only its argument stack ([6.6](06-calls.md#66-natives-the-adapter)).

**A failure in an `all_responses` batch.** All the futures are waited for anyway; the
first exception **in the order of the list** is raised (`await_failure`), the others
are freed.

**The variants with a timeout** consume nothing until the batch is ready: a batch
that expires leaves all its futures intact. The root probes
(`kqvm_actor_registry_peek_reply_ready`, then `_peek_reply_blocking` on `reply_cond`),
then consumes everything with `kqvm_actor_registry_take_reply_any`. A worker needs two more
pieces:

1. **A broadcast wake-up list** (`reg->peek_waiters`): the actor registers in it
   before yielding, with the correlation it yields on (its gate), and each resolution,
   whatever it is, wakes and empties the list. Once woken, the actor checks its batch
   again. An await that its deadline ends leaves the list.
2. **A private gate**: a new correlation (`await_gate_correlation_id`), which nothing
   resolves, and an internal timer (`KQVM_TIMER_KIND_INTERNAL_WAIT`) armed once at
   the deadline (`await_timer_armed`). At the deadline, the timer tries to remove the gate
   (`kqvm_actor_registry_timeout_waiter`, "remove if still unresolved"); if it
   wins, it wakes the actor on its deadline.

> **Two wakers, so each wake names its wait.** A reply of any actor and the deadline both
> wake this actor, and neither knows where the other left it: woken by a reply, it may be
> looking at its batch, be past the await, or already wait for the reply of a call. The
> reply goes through `kqvm_scheduler_wake_wait(sched, actor, wake_id)` and the deadline
> through `kqvm_actor_end_wait_timed_out(sched, actor, wake_id)`, which end the wait of that
> correlation (`wait_wake_id`) and no other: parked on it, the actor is queued; running,
> the wake is noted (`sched_wake_asked_id`, `sched_timeout_asked_id`) and its worker
> compares it with the wait it parks on (`kqvm_scheduler_file_waiting_locked`); queued for
> its resume from that wait already, a deadline makes it resume timed out; anything else
> is dropped. The deadline is posted as any end of a wait is (`wait_outcome`, 15.9), and
> written in the CPU by the worker that takes the actor. `kqvm_scheduler_wake` and
> `kqvm_actor_end_wait`, which name no wait, stay for the wakers that hold the one claim
> on a wait (a reply to its registered waiter, `lang.actor.stop`). As it arms its gate the native also sets `pending_wait_opcode`
> to `CALLN`: the opcode of an earlier wait of the actor would have the resume raise a
> call's timeout in place of the await's.

> **Why a gate, and why disarm it.** The timer cannot target the
> correlation of a real future: the one that blocks changes as the batch advances, and
> removing it would consume a future. The gate is disarmed on **every** exit (success,
> fault, timeout): a forgotten gate would fire later, during another
> wait of the actor, and would wake it wrongly.

## 15.15 Timers

| Instruction | Operands | Effect |
|---|---|---|
| `actor_schedule_timer` (`ATIMER`, 0xDF) | `R[A]` the name (a string), `R[B]` the interval (ms); `C` is not read | periodic timer for the current actor; first deadline after the interval |
| `actor_schedule_once` (`AONCE`, 0xE0) | `R[A]` the name, `R[B]` the delay (ms) | one-shot timer |
| `calln` of `actor_schedule_timer_delayed` (native `0x0507`) | arguments: `name`, `intervalMs`, `initialDelay` | **delayed** periodic timer: first deadline after `initialDelay`, then every `intervalMs` |
| `actor_cancel_timer` (`ACANCEL`, 0xE1) | `R[A]` the name | cancels; unknown name = no effect |
| `actor_cancel_all_timers` (`ACANCELALL`, 0xE2) | | cancels all the timers of the current actor |
| `actor_has_timer` (`AHASTIMER`, 0xE3) | `R[A]` the destination, `R[B]` the name | `BOOL` |

The name is read with `kqvm_string_bytes` in its slot; a slot that does not hold a string
faults the instruction. The delayed timer is the three-argument form of
`self.scheduleTimer(name, intervalMs, initialDelay)`. It has no instruction: the
instructions carry only one duration operand. A negative duration counts as 0. The three arming forms end in
`kqvm_timer_manager_schedule_delayed(tm, actor_id, name, len, interval_ms, periodic,
first_ms)`; `kqvm_timer_manager_schedule` calls it with `first_ms = interval_ms`.

Timers always target the current actor (`cpu->actor_id`). Arming a timer **replaces**
the timer of the same name of the same actor. Without a registry or without a manager
(`reg->timers == NULL`), these instructions fault the CPU (`TIMERS_OR_FAULT`).

```
 kqvm_timer_manager_t
   heap[]    binary min-heap on (deadline_ns, seq)           ──► the thread sleeps until heap[0]
   active[]  armed user timers (same pointers)               ──► schedule / cancel / has, by (actor_id, name_idx)
   names[]   interned names, index 0 reserved                ──► timer_name_idx of a message
   in_flight one-shot deadlines whose message is yet to be posted
```

A single thread (`kqvm_timer_manager_run`) serves all the actors, on the monotonic clock.
An entry (`kqvm_timer_entry_t`) is of kind `KQVM_TIMER_KIND_USER` (a named timer) or
`KQVM_TIMER_KIND_INTERNAL_WAIT` (the gate of a bounded wait, 15.14; never in
`active[]`).

```mermaid
sequenceDiagram
    participant A as Actor
    participant T as Timer thread
    participant S as A's scheduler
    A->>T: schedule_delayed(name, interval, first)
    Note over T: entry in heap[] and active[],<br/>deadline = now + first
    T->>T: sleeps until the deadline (pal_cond_timedwait)
    Note over T: periodic: new deadline = now + interval,<br/>same entry pushed back into heap[]
    T->>T: releases its mutex
    T->>S: post_and_schedule onTimer, timer_name_idx
    S->>A: ordinary message, in FIFO order
    A->>A: creates the name string on its heap, runs onTimer(name)
```

- **A deadline posts an ordinary message** `onTimer(name)` (`is_lifecycle = 1`), which
  goes through the mailbox in FIFO order. An unknown actor or one without `onTimer`: nothing.
- **The name** is interned (deduplicated) in the manager; the message carries its index
  (`timer_name_idx`). The string is created only when the message runs, on the
  recipient's heap, never on the timer thread.
- **Cancellation is lazy**: the entry is marked `cancelled` and removed from
  `active[]`; the thread discards it when it reaches the top of the heap.
- **A periodic timer keeps the same entry**: its deadline and its sequence number
  are updated in place, and `active[]` still points to it.
- **`in_flight`** counts a one-shot timer already removed from `active[]` but whose
  message is yet to be posted. `kqvm_timer_manager_has_armed` counts it as armed:
  without it, `drain` could conclude "nothing left" between the two. The thread wakes
  `drain` itself after decrementing `in_flight`.
- **Stopping the manager** (`kqvm_timer_manager_shutdown`) discards all the entries and
  joins the thread: no deadline fires afterwards.

`pal_cond_timedwait` takes a deadline on the monotonic clock. The POSIX implementation
waits on the wall clock (macOS offers no monotonic condvar): it converts
the deadline just before the call.

## 15.16 Blocking natives in an actor

A native that blocks (reading `stdin`, `sleep`, network, processes, file lock…)
would block its worker and all the actors it serves. `kqvm_cpu_blocking_start` (details
in [chapter 13](13-natives.md)) reuses the suspension of 15.9:

- **Root, nested call, or no concurrent scheduler**: the work runs
  directly, on the current thread.
- **Actor run by a worker**: a correlation is created, a **detached** thread
  (`pal_thread_create_detached`, one per call) runs the work then resolves or
  fails the correlation; the actor registers as a native waiter and yields. On
  resumption, the `calln` is run again (15.14) and `kqvm_cpu_blocking_resume` writes the
  result into the natives' reply slot, which the adapter copies into `R[A]`
  ([6.6](06-calls.md#66-natives-the-adapter)).

The background thread can allocate in the actor's heap: the actor is guaranteed
to be dormant as long as its correlation is not resolved. The failure of the work is not the crash
of a target: on resumption, `kqvm_actor_resume_message` faults the actor's CPU
(`fault_opcode = CALLN`), without raising an exception.

A call on a socket (`net.socket`, `net.tls`) takes no thread of its own where the system has
a poller (epoll, kqueue): `kqvm_cpu_io_start` makes its attempt on the worker, and when it
would wait the actor yields the same way while the **I/O reactor**, one thread for the
process, waits for the socket and runs the attempt again ([13.6](13-natives.md#socket-calls-the-io-reactor)).
The reactor starts with the first socket the program creates and lives as long as the process; only
the other blocking calls (stdin, `sleep`, processes, file locks, DNS) still take a detached
thread each, and a link of `net.link` keeps its own reader and writer threads.

## 15.17 The default wiring: `src/main.c`

```mermaid
flowchart TB
    L["load the .kqx"] --> G["root_globals: view on prog.mem.buf[0, heap_base),<br/>also set on prog.mem (mutex at the 1st spawn)"]
    G --> R["registry + signal handler"]
    R --> RT["runtime.toml (kqvm_runtime_config_load)"]
    RT --> S["default pool: init, start(--workers),<br/>reg.scheduler = &sched, published as “actors”"]
    S --> T["timers: init, start, reg.timers"]
    T --> RS["delayed restarts: init, start, reg.restarts"]
    RS --> RUN["root CPU (actor_registry, globals), kqvm_vm_init,<br/>linked libraries; kqvm_vm_run(&vm, 0)"]
    RUN --> D{"root HALTED?"}
    D -->|yes| DR["kqvm_scheduler_drain"]
    D -->|no| SH
    DR --> ST["stop of the timers and delayed restarts,<br/>kqvm_actor_registry_broadcast_stop (onStop),<br/>second kqvm_scheduler_drain"]
    ST --> SH["shutdown: timers, restarts, then default pool;<br/>signals; kqvm_actor_registry_destroy (named pools, actors)"]
    SH --> X{"exit code"}
```

- **`runtime.toml`** is read after loading the `.kqx` and creating the registry,
  before any pool (`kqvm_runtime_config_load`, actor.c): `KOLOQ_RUNTIME_CONFIG`, otherwise
  `runtime/<program>/runtime.toml` next to the `.kqx`, `<program>` being its name without
  the extension (`kqvm_actor_set_program_path`): where `koloq build` puts the package's one,
  next to its `.actor` files — several programs of a workspace share a directory. An unusable file stops the VM (`kqvm: <file>: line <n>: ...`,
  code 1). Accepted keys:
  `[runtime].call_wait_timeout_ms`, `[runtime.pools.<name>]` `threads` and `type`.
- **`--workers N`** sets the size of the default pool; without it,
  `[runtime.pools.actors].threads`, otherwise `pal_hardware_concurrency()`. A named pool has
  `[runtime.pools.<name>].threads` workers, otherwise `pal_hardware_concurrency()`.
  `lang.actor.pool_size("actors")` returns the size of the default pool, which is not a
  named pool here.
- **`reg.scheduler` is set by the caller**, never by `kqvm_scheduler_init`: a named
  pool is initialized by the same function and must not replace the default pool.
  Same contract for `timers` and `restarts`.
- **End of the program.** When the root has finished with `HALT`, `main.c` waits for the work
  in progress (`drain`), stops the timers and the delayed restarts, posts `onStop` to
  each living actor (15.19), then waits again. A faulted root skips this
  step: no `onStop`. Once stopped (`shut_down`), the timer manager and
  the restart scheduler **ignore** any new request: a timer armed
  by this last `onStop` would never be served, and the second wait would not end.
- **Shutdown order.** Timers and restarts before the default pool: their threads
  use the scheduler's mutex, which must not be destroyed under them.
  `kqvm_actor_registry_destroy` stops the named pools (their workers finish the queue
  before exiting) before freeing any actor.
- **Exit code.** Fault of the root: 1 and `kqvm: fault at opcode 0x… in <function>
  at word <n>` (or `out of heap…`, `stack overflow…`, preceded by `kqvm: <file>:
  uncaught …` for an uncaught exception). Otherwise, a recorded fatal actor error: 1 and
  `kqvm: fatal actor error (actor <id>): <reason>` ([16.3](16-supervision.md#163-fatal-escalation)). Otherwise, the
  `HALT` code of the root.

`drain` counts only the `pending` of the default pool. The queued work of a named
pool, `onStop` included, is finished when that pool stops, in
`kqvm_actor_registry_destroy`.

## 15.18 Actors and the garbage collector

- **One heap, one collector.** Each actor collects and compacts its own heap, on its
  own thread, when it allocates. No other actor is stopped: there is no global
  pause ([11](11-garbage-collector.md), [12](12-compaction.md)).
- **Roots specific to an actor.** The slots of its frames, `EXC` and the parked
  exceptions are walked by the actor's VM (`kqvm_vm_stack_walk`, plugged into
  `cpu->stack_walk`). Its instance (`self_actor->instance_addr`) is marked by the
  collection (`kqvm_gc_scan_registers`), along with `last_uncaught_exc_addr` and
  `pending_wait_native_value`: `self`, tagged `ADDRESS` in the frame, does not hold it.
  Between the allocation of a new instance and the messages that
  initialize it, this field alone holds it. The compaction **rewrites** these C fields
  (`kqvm_root_c_address`): an actor's instance moves like any other object. It
  also handles `pending_wait_native_value` (rewritten if its tag is precise, pinned
  otherwise).
- **No reference from one heap to another.** Everything that crosses goes through a
  transfer (15.12). `ACTOR_REF` and `FUTURE` are identifiers: an `ACTOR_REF` keeps
  nothing alive in the other actor's heap; it is the registry that keeps the
  actors.
- **The globals belong to the root heap.** All heaps start at the same
  `heap_base`: a heap offset stored in a global has meaning only for the root.
  Each actor's collection reads the globals as roots (`kqvm_gc_scan_globals`).
  Only the root's compaction rewrites them; an actor's compaction ignores them
  (`kqvm_root_globals`, [12](12-compaction.md)).
- **Transfers never collect** (`gc_suspended = 1`), and opening a
  transfer suspends the recipient's collections for the duration of the copy.
- **What waits in a mailbox is not a root.** A queued argument is a
  transfer or a value without a heap address, never an address of the recipient's heap.

## 15.19 Stopping an actor

An actor reaches `KQVM_ACTOR_STOPPED` in two ways: it requests it itself with
`self.stop()`, or the debugger stops it ([16.1](16-supervision.md#161-lifecycle-and-states)).
At the end of the program, the actors still alive only receive `onStop`.

### `self.stop()`

`self.stop()` compiles into a `calln` of the native `actor_stop` (`0x0506`). The native only
records the request: `stop_requested = 1` on `cpu->self_actor`. On the root, it does
nothing. **The handler continues until it returns**; the stop then happens in
`kqvm_actor_finish_stop`, which `kqvm_actor_drive` calls after each message as long as
`stop_requested` is non-zero.

| `stop_requested` | Meaning |
|---|---|
| 0 | no stop requested |
| 1 | requested; the handler that requested it has not finished |
| 2 | stopping: timers cancelled, `onStop` queued at the address `stop_target`; any other message fails |
| 3 | `onStop` is running; the actor becomes `STOPPED` when it returns |

```mermaid
sequenceDiagram
    participant W as Worker
    participant A as Actor
    participant T as Timers
    participant M as A's mailbox
    W->>A: runs quit(), which calls self.stop()
    A->>A: actor_stop: stop_requested = 1
    A->>A: quit() continues until it returns, replies if needed
    Note over A: kqvm_actor_finish_stop, step 1
    A->>T: kqvm_timer_manager_cancel_all
    A->>M: posts onStop at the tail, stop_target, stop_requested = 2
    W->>M: pops the messages that arrived before onStop
    M-->>W: each one fails, ActorException for whoever waits for it
    W->>A: pops onStop: stop_requested = 3, runs onStop
    Note over A: kqvm_actor_finish_stop, step 3
    A->>T: kqvm_timer_manager_cancel_all
    A->>A: kqvm_actor_terminate: state = STOPPED
    Note over M: any later message fails
```

Special cases, all in `kqvm_actor_finish_stop`:

- **The handler waits** (status `YIELDED`): nothing happens; the stop is resumed when
  the suspended message ends.
- **The class has no `onStop`**, or **the handler crashed** without being restarted
  (status other than `RUNNING`): the actor goes directly to `STOPPED`.
- **The handler crashed and the actor is restarted**: the request is forgotten
  (`kqvm_actor_restart_complete` resets `stop_requested` to 0). The new instance lives.
- **The timers are cancelled twice**: at the request, so that nothing is added
  to the mailbox, and after `onStop`, which may have armed some. A periodic timer left armed
  would hold `drain` forever.

The expected `onStop` message is recognized by `is_lifecycle` and by `method_id ==
stop_target`. The messages placed ahead of it in the mailbox are not run: they
fail, in order, when their turn comes.

### End of the program

`kqvm_actor_registry_broadcast_stop` copies under `reg->mutex` the list of the actors that are not
`STOPPED`, then, outside the lock, posts `onStop` to each one on its own scheduler. It skips
a faulted actor, an actor whose stop is already requested, and a class without
`onStop`. This `onStop` is an ordinary message: the actor stays `RUNNABLE` and its mailbox
keeps being served until the registry is destroyed.

### `lang.actor.stop`, from outside

The system call `0x227` puts a **stop marker** (`KQVM_ACTOR_STOP_MARKER`, a lifecycle
message) at the head of the target's mailbox. Its worker does with it what `stop()` does:
`kqvm_actor_run_one_message` raises `stop_requested`, then `kqvm_actor_finish_stop` cancels the
timers and posts `onStop` behind what is waiting, which fails with `ActorStoppedException`
(`kqvm_actor_registry_fail_reply_stopped`: a failure value `ACTOR_REF` 0, which all the
paths free as nothing, and which the caller turns into an exception). A message **in
progress** ends at its next call or backward jump: `interrupt_pending` is
`KQVM_INTERRUPT_STOP`, the interpreter returns `KQVM_STATUS_TERMINATED` without running any
handler, and `kqvm_actor_drive_message` abandons it. A **waiting** message (an
`await`, a blocking native) is woken: its correlation (`pending_wait_correlation_id`,
or `blocking_correlation_id` of a blocking native) fails, and `kqvm_actor_resume_message`,
seeing `stop_interrupted`, abandons it instead of resuming it. `stop_marked` prevents a
second stop and any restart, whatever the policy.

### Debugger

`kqvm_actor_terminate` sets `STOPPED` under the mutex of the actor's scheduler, without
`onStop` ([16.1](16-supervision.md#161-lifecycle-and-states)). It is also the last
step of `self.stop()`.

## 15.20 Invariants to preserve

- **Only one thread at a time per actor.** Any code that touches an actor's CPU, heap or
  `msg_*`/`await_*`/`stop_requested` fields must own it
  (`sched_running`). To take it outside a worker, do as
  `kqvm_actor_restart_claim` does: under the mutex of its scheduler, check that it is neither
  `queued`, nor `running`, nor `blocked`.
- **Never write into another actor's heap from one's own thread.** Wrap
  (`wrap`) at home, let the recipient open (`open`) at its own.
- **Never send a heap address without a transfer**: a new path that passes
  a value between actors must call `kqvm_value_transfer_wrap` and
  `kqvm_value_transfer_open`.
- **Never leave a heap address in a mailbox.** A value allocated for a
  message that will run later is wrapped before being posted: nothing keeps it alive while
  the previous messages allocate.
- **Posting goes through `kqvm_actor_mailbox_post_and_schedule`** with the scheduler returned by
  `kqvm_actor_dispatch_scheduler`, never through `mailbox_post` then `schedule` separately, and
  never to a hard-coded `reg->scheduler` (an actor of a named pool would never be served).
  Same rule for waking a waiter.
- **A popped message is run or failed, never abandoned**: every path that sets aside
  a message calls `kqvm_actor_fail_skipped_message`, otherwise its caller waits
  forever. Then `kqvm_actor_message_destroy`, which frees its transfers.
- **Never read an actor's `cpu.status`, `state` or `stop_requested` from a
  thread that does not own it** to decide whether to post: always post, and let the
  worker decide when popping.
- **Never yield with native C frames on the stack**: go through
  `kqvm_cpu_waits_in_place`, which waits in place in that case.
- **Respect the lock order** of 15.11, and never post while holding the mutex of the
  timers or of the restarts.
- **Start from a new frame on each message**: `vm->depth`, `EXC`,
  `parked_count`, `finally_count`, `vm->uncaught` and `last_uncaught_exc_addr` reset to
  zero by `kqvm_vm_actor_setup_message`.
- **An instruction that waits for a reply records its slot in `vm->wait_slot`** before
  waiting: a worker's resumption stores the reply there (`kqvm_vm_actor_deliver`), and the
  CPU's `KQVM_WAIT_REG` register is only a waypoint.
- **The engine reaches an actor's VM only through `kqvm_actor_vm_hooks`**: `runtime.c`
  knows neither the shape of a frame nor the function tables.
- **A stop cancels the actor's timers**, before and after `onStop`: a timer armed
  on a stopped actor prevents `drain` from finishing.
- **Any new heap address kept in `kqvm_actor_t` or `kqvm_cpu_t`** is marked
  by `kqvm_gc_collect_roots` and visited by `kqvm_compact_visit_roots` (pinned or
  rewritten).

## 15.21 Testing

| Test | Covers |
|---|---|
| `tests/test_actor.c` | registry, mailbox, shared globals |
| `tests/test_vm_actors.c` | spawn with `init` arguments, plain send, `actor_call_wait` whose reply arrives in the caller's slot, `self` and `sender`, `async` then waiting for the future; draining without a scheduler |
| `tests/test_vm_actors_sched.c` | concurrent scheduler: an actor that waits gives up its VM in the middle of a message and resumes with the reply in its slot |
| `tests/test_vm_actors_pool.c` | `actor_spawn_pool`, messages served by the named pool |
| `tests/test_vm_actors_timers.c` | one-shot timer, `onTimer`, `has_timer`, periodic timer cancelled |
| `tests/test_vm_actors_hooks.c` | `onBeforeMessage`/`onAfterMessage` |
| `tests/test_vm_actors_supervision.c` | `onError`, restart, budget, `.actor` descriptor (16) |
| `tests/test_mem_shared.c` | shared view of the globals |
| `tests/vm/lang/` (`.kq` programs) | end-to-end behaviour, including a crash of the target, transfers under load, `self.stop()`, `onStop` at the end of the program, delayed timer |

A concurrency defect appears only with a precise interleaving: rerun an
actor program several dozen times, and under the stress binaries
(`kqvm_gcstress`, `kqvm_asan_gcstress`, [19](19-tests.md)), which trigger collections
at the moments where a missing root shows.
