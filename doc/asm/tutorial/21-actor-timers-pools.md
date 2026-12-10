# Lesson 21: Timers, Pools and Supervision

Actors so far only reacted to messages someone sent them. In this lesson an actor wakes
itself up with **timers**, runs in a **named pool** of worker threads, and survives a
crash because a **descriptor** file tells the runtime to restart it.

## What you will learn

- Periodic and one-shot timers: `actor_schedule_timer`, `actor_schedule_once`, and the
  hook `onTimer(self, name)` where they fire.
- Inspecting and stopping timers: `actor_has_timer`, `actor_cancel_timer`,
  `actor_cancel_all_timers`.
- How `main` waits for an actor that works on its own clock.
- `actor_spawn_pool`: spawning an actor in a named pool, sized by a `runtime.toml`.
- `.actor` descriptors in a `runtime/` directory: supervision, restart, and the hook
  `onRestart`.

## The idea

### Timers

A timer belongs to the actor that arms it and has a **name** (a string). When it fires,
the runtime posts the message `onTimer(name)` to that actor's mailbox. It is handled like
any other message: one at a time, in order. A single `onTimer` handler serves all the
actor's timers and tells them apart by their name.

```
   Clock actor
   ───────────
   onStart:  arm "tick" every 20 ms
                 │
   mailbox ◄─────┤ onTimer("tick")   tick 1
           ◄─────┤ onTimer("tick")   tick 2
           ◄─────┘ onTimer("tick")   tick 3 → cancel "tick", arm "alarm" once in 50 ms
           ◄────── onTimer("alarm")  alarm!
```

The timer instructions act on the **running actor's** own timers, so they are used inside
its handlers (`onStart`, `onTimer`, any message handler).

### Pools

The runtime runs actors on worker threads. By default there is one pool, `actors`, with
one thread per core (`kqvm --workers N` changes its size). A program may put some actors in
a pool of their own, to keep a kind of work (heavy computation, blocking I/O) from
starving the others. The pool is chosen at spawn time; its size comes from the program's
`runtime.toml`.

### Supervision

An actor **crashes** when a handler lets an exception escape (or faults) while nobody
waits for its reply. Without supervision, the crashed actor is stopped for good. A
**descriptor**, a small TOML file named `<something>.actor` in the directory `runtime/`
next to the executable, can ask the runtime to restart an actor of a given class with a
fresh instance instead. The program's code does not change.

## Instructions of the day

| Form | Meaning |
|---|---|
| `actor_schedule_timer name, every, first` | arm a periodic timer: the string `name`, a period of `every` milliseconds, the first firing after `first` milliseconds; it fires until cancelled |
| `actor_schedule_once name, delay` | arm a timer that fires once, after `delay` milliseconds |
| `actor_cancel_timer name` | disarm the timer `name` |
| `actor_cancel_all_timers` | disarm every timer of the running actor |
| `actor_has_timer d, name` | `d` = whether the timer `name` is armed (a `bool`) |
| `actor_spawn_pool d, Type, n` | as `actor_spawn`, in the pool whose name (a string) is in `d+1+n`, just after the `n` init arguments |

All the operands of the timer instructions are slots: put the name, the period and the
delay in slots first. The `times` operand of `actor_schedule_timer` is a slot too (an
integer); the timer repeats until it is cancelled, so this lesson always passes 0 and
cancels the timer when it has fired enough.

## The program

`clock.kqa` arms a periodic timer, counts three ticks, cancels it, arms a one-shot alarm,
and tells `main` when the alarm has rung:

```kqa
; clock.kqa -- a periodic timer, a one-shot timer, and cancelling
.export main
.extern native io_println fn
.extern koloq_actor type

.type
    Clock : actor class extends koloq_actor {
        private ticks : int32,
        private done : bool,
        public virtual @onStart : fn(ptr),
        public virtual @onTimer : fn(ptr, string),
        public virtual @isDone : fn(ptr) -> bool
    }

.text
    .fn say(text : string)
    .text
        mov r2, text
        calln r1, io_println, 1
        ret
    .end

    ; armed(name): print whether the timer `name` is armed
    .fn armed(name : string)
    .text
        actor_has_timer r1, name
        cast r1, string
        mov r3, " armed: "
        str_cat r3, name, r3
        str_cat r3, r3, r1
        callk r2, say, 1
        ret
    .end

    .fn Clock@onStart(self : Clock)
    .text
        mov r1, 0
        mov [self.ticks], r1
        mov r2, false
        mov [self.done], r2
        mov r3, "tick"
        mov r4, 20                          ; every 20 ms
        mov r5, 20                          ; the first time after 20 ms too
        actor_schedule_timer r3, r4, r5     ; repeats until cancelled
        mov r7, r3
        callk r6, armed, 1                  ; tick armed: true
        ret
    .end

    ; onTimer(name): every firing of every timer of this actor lands here
    .fn Clock@onTimer(self : Clock, name : string)
    .text
        jeq name, "alarm", alarm
        mov r2, [self.ticks]
        add r2, r2, 1
        mov [self.ticks], r2
        mov r4, (int32) r2
        cast r4, string
        mov r5, "tick "
        str_cat r4, r5, r4
        callk r3, say, 1
        jlt r2, 3, out
        actor_cancel_timer name             ; three ticks are enough
        mov r4, name
        callk r3, armed, 1                  ; tick armed: false
        mov r5, "alarm"
        mov r6, 50
        actor_schedule_once r5, r6          ; one firing, in 50 ms
        ret
    alarm:
        mov r4, "alarm!"
        callk r3, say, 1
        mov r7, true
        mov [self.done], r7
    out:
        ret
    .end

    .fn Clock@isDone(self : Clock) -> bool
    .text
        mov r1, [self.done]
        ret r1
    .end

    .fn main()
    .local
        c : Clock
    .text
        actor_spawn c, Clock, 0
    wait:                                   ; ask until the alarm has rung
        mov r1, c
        actor_call_wait r1, Clock.isDone, 0
        jz (bool) r1, wait
        mov r2, 0
        halt r2
    .end
```

The walk-through:

- **`armed` is a plain function.** It is called with `callk` from the actor's handlers,
  so it runs as part of the actor: `actor_has_timer` there looks at `Clock`'s timers.
- **Arming.** In `onStart`, the name, the period and the first delay are put in `r3`,
  `r4` and `r5`, then `actor_schedule_timer r3, r4, r5` arms "tick".
- **Firing.** Each firing runs `Clock@onTimer` with the timer's name in `name`.
  `jeq name, "alarm", alarm` compares strings by content (lesson 06) and routes the
  alarm to its own branch.
- **Cancelling in the handler.** After the third tick, `actor_cancel_timer name` disarms
  "tick" from inside its own firing. The decision depends only on the count, never on the
  clock, so the output is the same on every run.
- **One shot.** `actor_schedule_once r5, r6` arms "alarm" to fire once, 50 ms later; it
  disarms itself when it fires.
- **Waiting in `main`.** `main` has nothing to do but wait, so it asks `isDone` again and
  again; each `actor_call_wait` is a full round trip through the actor's mailbox. When the
  answer is `true`, `main` halts. `jz (bool) r1, wait` reads the reply as a `bool`.

## Build and run

```bash
kqa -q -o clock.kqo clock.kqa && kql clock.kqo -o clock.kqx -l $KOLOQ_STD_LIB --libs base --libs actor && kqvm clock.kqx
```

```text
tick armed: true
tick 1
tick 2
tick 3
tick armed: false
alarm!
```

## Look inside with `kqdis`

The timer instructions in the listing (`kqdis clock.kqo -o clock.kqa`):

```kqa
        actor_schedule_timer r3, r4, r5              ; 18: ATIMER
```

```kqa
        actor_cancel_timer name                      ; 33: ACANCEL
```

The others are `AONCE`, `ACANCELALL` and `AHASTIMER`.

## A pool, and a supervised actor

`workers.kqa` spawns a `Worker` in the pool `compute`. The worker counts, then is sent a
message that divides by zero. Nobody waits for that message: the worker crashes.

```kqa
; workers.kqa -- an actor in a named pool, supervised by a descriptor
.export main
.extern native io_println fn
.extern koloq_actor type

.type
    Worker : actor class extends koloq_actor {
        private n : int32,
        public virtual @onStart : fn(ptr),
        public virtual @onRestart : fn(ptr, string),
        public virtual @bump : fn(ptr),
        public virtual @boom : fn(ptr),
        public virtual @get : fn(ptr) -> int32
    }

.text
    .fn say(text : string)
    .text
        mov r2, text
        calln r1, io_println, 1
        ret
    .end

    .fn Worker@onStart(self : Worker)
    .text
        mov r1, 0
        mov [self.n], r1
        mov r3, "worker started"
        callk r2, say, 1
        ret
    .end

    ; onRestart(reason): the crash that caused the restart
    .fn Worker@onRestart(self : Worker, reason : string)
    .text
        mov r3, "restarted after: "
        str_cat r3, r3, reason
        callk r2, say, 1
        ret
    .end

    .fn Worker@bump(self : Worker)
    .text
        mov r1, [self.n]
        add r1, r1, 1
        mov [self.n], r1
        ret
    .end

    ; boom(): divides by zero, and nobody waits for it
    .fn Worker@boom(self : Worker)
    .text
        mov r1, [self.n]
        mov r2, 0
        div r1, r1, r2
        ret
    .end

    .fn Worker@get(self : Worker) -> int32
    .text
        mov r1, [self.n]
        ret r1
    .end

    .fn main()
    .local
        w : Worker
    .text
        mov r1, "compute"                   ; the pool's name, after the 0 init arguments
        actor_spawn_pool w, Worker, 0
        mov r2, w
        actor_call r2, Worker.bump, 0
        mov r2, w
        actor_call r2, Worker.bump, 0
        mov r2, w
        actor_call_wait r2, Worker.get, 0
        mov r4, (int32) r2
        cast r4, string
        mov r5, "n = "
        str_cat r4, r5, r4
        callk r3, say, 1                    ; n = 2
        mov (Worker) r2, w
        actor_call r2, Worker.boom, 0       ; the worker crashes
        mov r2, w
        actor_call_wait r2, Worker.get, 0   ; a fresh instance answers
        mov (int32) r4, (int32) r2
        cast r4, string
        mov r5, "n = "
        str_cat r4, r5, r4
        callk r3, say, 1                    ; n = 0
        mov r6, 0
        halt r6
    .end
```

`actor_spawn_pool w, Worker, 0` has no init arguments, so the pool name sits right after
`w`, in `r1`. With one init argument it would be in `w+2`, and so on.

### The files next to the executable

The runtime reads two kinds of files from a directory `runtime/` beside the `.kqx`:

```text
workers.kqx
runtime/
    worker.actor              the descriptor of the class Worker
    workers/
        runtime.toml          the runtime configuration of workers.kqx
```

`runtime/worker.actor` asks for a restart after a crash:

```toml
# Worker: restart it with a fresh instance when a handler crashes
[actor]
class = "Worker"

[supervision]
strategy       = "one-for-one"
max_restarts   = 3
within = "1min"

[restart]
policy  = "on-failure"
backoff = "none"
```

The runtime finds a descriptor by its `[actor].class`, not by its file name (naming the
file after the class is a convention). `policy = "on-failure"` restarts the actor after a
crash, at most `max_restarts` times within `within`; `"always"` also restarts an
actor that stopped itself, `"never"` does not restart it.

`runtime/workers/runtime.toml` (the directory is named after the program, `workers`
for `workers.kqx`) declares the pool and its size:

```toml
[runtime.pools.compute]
threads = 2
type    = "compute"
```

The runtime checks this file strictly: an unknown key stops the program before it runs.
With `color = "red"` added to the pool, and the file given through the variable
`KOLOQ_RUNTIME_CONFIG` (which takes priority over `runtime/<program>/runtime.toml`):

```text
kqvm: bad.toml: line 3: unknown key 'color' in [runtime.pools.compute]
```

### Run it

```bash
kqa -q -o workers.kqo workers.kqa && kql workers.kqo -o workers.kqx -l $KOLOQ_STD_LIB --libs base --libs actor && kqvm workers.kqx
```

```text
worker started
n = 2
restarted after: DivisionByZeroException: division by zero
worker started
n = 0
```

The crash in `boom` ends that instance. The runtime creates a fresh one, calls its
`onRestart` with the reason (`"<Exception>: <message>"`), then its `onStart`; the fresh
instance handles the next message, `get`, and its count starts again from 0.

Remove `runtime/worker.actor` and run again: the worker is not supervised any more,
it stays stopped after the crash, and the `get` that `main` waits for never gets a reply:

```text
worker started
n = 2
kqvm: workers.kqx: uncaught ActorException: the called actor ended without replying
kqvm: fault at opcode 0xDB in main at word 16 (workers.kqx)
```

The exit status is 1.

## Exercises

1. Change `clock.kqa` so that "tick" fires every 10 ms and is cancelled after five ticks.
2. Write a `Clock` whose `onStart` arms two periodic timers, "a" every 20 ms and "b"
   every 30 ms, and prints whether each is armed; at the first firing of either, cancel
   both with one instruction and print their state again.

<details>
<summary>Solutions</summary>

1. Two lines change: `mov r4, 10` in `onStart`, and `jlt r2, 5, out` in `onTimer`.

   ```text
   tick armed: true
   tick 1
   tick 2
   tick 3
   tick 4
   tick 5
   tick armed: false
   alarm!
   ```

2. Keep `say`, `armed`, `isDone` and `main` of `clock.kqa`; drop the `ticks` field; the
   two handlers become:

   ```kqa
       .fn Clock@onStart(self : Clock)
       .text
           mov r1, false
           mov [self.done], r1
           mov r3, "a"
           mov r4, 20
           actor_schedule_timer r3, r4, r4
           mov r3, "b"
           mov r4, 30
           actor_schedule_timer r3, r4, r4
           mov r6, "a"
           callk r5, armed, 1                  ; a armed: true
           mov r6, "b"
           callk r5, armed, 1                  ; b armed: true
           ret
       .end

       .fn Clock@onTimer(self : Clock, name : string)
       .text
           mov r2, [self.done]
           jnz r2, out                         ; a firing already queued: ignore it
           actor_cancel_all_timers             ; every timer of this actor
           mov r4, "a"
           callk r3, armed, 1                  ; a armed: false
           mov r4, "b"
           callk r3, armed, 1                  ; b armed: false
           mov r5, true
           mov [self.done], r5
       out:
           ret
       .end
   ```

   ```text
   a armed: true
   b armed: true
   a armed: false
   b armed: false
   ```

   The `done` test matters: a firing can already sit in the mailbox when the timers are
   cancelled, and it is still handled.

</details>

## Pitfalls

- **Depending on the clock.** Timers are not exact. A first draft of `clock.kqa` armed
  the 20 ms "tick" and a 100 ms "alarm" together and cancelled "tick" when the alarm
  rang: out of 20 runs, 14 printed four ticks, 6 printed three. Decide on counts and
  states (as `clock.kqa` does), not on how many firings fit in a delay.
- **Immediates in timer instructions.** Every operand is a slot. Writing
  `actor_schedule_timer "tick", r4, r5` gives:

  ```text
  imm.kqa:44:30: error[KQA-E219]: string literal is not a slot (a parameter, a local or `r<k>`)
     44 |         actor_schedule_timer "tick", r4, r5
        |                              ^^^^^^
  ```
- **Forgetting to cancel a periodic timer.** It fires until it is cancelled or the actor
  stops.
- **The pool name in the wrong slot.** It goes after the init arguments: `d+1+n`.
- **A descriptor in the wrong place.** The runtime looks in `runtime/` next to the
  `.kqx` (and in `KOLOQ_RUNTIME_DIR` when it is set), not in the current directory.

## Summary

- Timers post `onTimer(name)` to the actor that armed them; `actor_schedule_timer`
  repeats, `actor_schedule_once` fires once; `actor_cancel_timer`,
  `actor_cancel_all_timers` and `actor_has_timer` manage them.
- `actor_spawn_pool` puts an actor in a named pool, sized in
  `runtime/<program>/runtime.toml`.
- An `.actor` descriptor in `runtime/` supervises a class: a crashed actor restarts with
  a fresh instance, `onRestart` then `onStart`.

Next, [lesson 22](22-natives-syscalls.md) calls the VM's native functions and system
calls.
