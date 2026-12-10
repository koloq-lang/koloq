# Lesson 19: Actors and `actor_spawn`

Up to now one thread of control ran your program from `main` to `halt`. In this lesson
you meet **actors**: objects that run on their own, each with its own private state and a
mailbox of messages. You declare an actor class, spawn an actor with constructor
arguments, send it messages without waiting, and send it a message whose reply you wait
for.

## What you will learn

- The actor model: isolated state, a mailbox, one message at a time.
- How to declare an actor class: `actor class … extends koloq_actor`.
- The lifecycle hooks `init`, `onStart` and `onStop`.
- `actor_spawn`, `actor_call` (fire-and-forget) and `actor_call_wait` (send and wait for
  the reply).
- What happens to queued messages when `main` halts, and why output from different actors
  can interleave.

## The idea

An actor is an instance of an **actor class**. The runtime gives it a mailbox and runs it
on one of its worker threads. Nobody calls an actor's methods directly: you *send* it a
message naming a method, the message waits in the mailbox, and the actor handles its
messages **one at a time, in the order they arrived**. Since only the actor touches its
own fields, its state needs no locks.

```
   main                          Counter actor
   ────                          ─────────────
   actor_spawn c, Counter ──►    init(100), then onStart
   actor_call  add(5)     ──►    ┌─────────────┐
   actor_call  add(7)     ──►    │  mailbox    │  add(5), add(7), get()
   actor_call_wait get()  ──►    └──────┬──────┘
        │  (main waits)                 ▼
        │                         handles them in order:
        ◄───────── reply 112 ───── total = 100 + 5 + 7
```

What you hold after a spawn is an **actor reference**: a value you can copy into slots and
pass around, and to which you send messages.

### The root class `koloq_actor`

Every actor class extends `koloq_actor`, the root class the base library defines. Declare
it as an external type:

```kqa
.extern koloq_actor type
```

`koloq_actor` defines the lifecycle hooks as virtual methods that do nothing:
`onStart`, `onStop`, `onError`, `onRestart`, `onTimer`, `onBeforeMessage` and
`onAfterMessage`. Your class overrides the ones it needs by declaring them again and
writing a `Class@method` function, exactly like an overridden method in lesson 16.

Three hooks matter for this lesson:

| Hook | When it runs |
|---|---|
| `init(self, args…)` | at spawn time, with the spawn's arguments (optional) |
| `onStart(self)` | the first message the actor handles |
| `onStop(self)` | the last message the actor handles, when the program ends |

### Messages are virtual methods

A message names a method of the actor's class (`Counter.add`). The linker turns the name
into the method's slot in the class's virtual table, so every method you send as a
message must be declared `virtual`.

## Instructions of the day

| Form | Meaning |
|---|---|
| `actor_spawn d, Type, n` | spawn an actor of class `Type`; its `n` init arguments are in `d+1 … d+n`; the reference lands in `d` |
| `actor_call a, Type.m, n` | send the message `m` to the actor in slot `a`, with `n` arguments in `a+1 … a+n`; do not wait |
| `actor_call_wait d, Type.m, n` | send `m` to the actor in slot `d` (arguments in `d+1 …`), wait, and put the reply in `d` |

Look at the shape: the three instructions follow the call convention of `callk` (lesson
08). The arguments sit just above the destination slot, so the slots from `d+1` upward
must be free for them.

## The program

`counter.kqa` declares a `Counter` actor that starts from a value given at spawn time,
adds what it is sent, and answers with its total:

```kqa
; counter.kqa -- an actor that keeps a running total
.export main
.extern native io_println fn
.extern koloq_actor type

.type
    Counter : actor class extends koloq_actor {
        private total : int32,
        public virtual @init : fn(ptr, int32),
        public virtual @onStart : fn(ptr),
        public virtual @add : fn(ptr, int32),
        public virtual @get : fn(ptr) -> int32
    }

.text
    ; say(text): print one line
    .fn say(text : string)
    .text
        mov r2, text
        calln r1, io_println, 1
        ret
    .end

    ; init(start): runs at spawn time, with the spawn's arguments
    .fn Counter@init(self : Counter, start : int32)
    .text
        mov [self.total], start
        ret
    .end

    ; onStart: the first message the actor handles
    .fn Counter@onStart(self : Counter)
    .text
        mov r2, "counter started"
        callk r1, say, 1
        ret
    .end

    .fn Counter@add(self : Counter, n : int32)
    .text
        mov r2, [self.total]
        add r2, r2, n
        mov [self.total], r2
        ret
    .end

    .fn Counter@get(self : Counter) -> int32
    .text
        mov r1, [self.total]
        ret r1
    .end

    .fn main()
    .local
        c : Counter
    .text
        mov r1, 100                         ; the init argument, in c+1 (c is slot 0)
        actor_spawn c, Counter, 1           ; c = a new Counter actor
        mov r2, c
        mov r3, 5
        actor_call r2, Counter.add, 1       ; send add(5), do not wait
        mov r2, c
        mov r3, 7
        actor_call r2, Counter.add, 1       ; send add(7)
        mov r2, c
        actor_call_wait r2, Counter.get, 0  ; send get() and wait: the reply replaces the reference
        mov r4, (int32) r2                  ; read the reply as an int32
        cast r4, string
        callk r3, say, 1                    ; 112
        mov r5, 0
        halt r5
    .end
```

The walk-through:

- **The class.** `actor class extends koloq_actor` makes `Counter` an actor class. Its
  field `total` is its private state. Methods are declared with `@`, take `ptr` (the actor
  itself) first, and are all `virtual` so that they can be sent as messages.
- **The handlers.** `Counter@add` and `Counter@get` are ordinary methods: `self` is
  parameter 0, the fields are read and written as `[self.total]`. A handler that returns a
  value (`get`) returns it with `ret`; that value becomes the reply.
- **`init`.** `actor_spawn c, Counter, 1` takes one init argument from `c+1`. Since `c` is
  slot 0, the argument goes in `r1`. The runtime calls `Counter@init(self, 100)` before
  the actor handles any message.
- **Sending.** For each message, `main` copies the reference into a free slot (`r2`), puts
  the arguments just above it (`r3`), and sends. `actor_call` returns at once: the message
  is queued, not handled yet.
- **Waiting.** `actor_call_wait r2, Counter.get, 0` sends `get()` and blocks `main` until
  the actor has handled it; the reply replaces the reference in `r2`. Since the mailbox is
  handled in order, `add(5)` and `add(7)` are done by then.
- **Reading the reply.** The assembler does not follow a reply's type: for it, `r2` still
  holds a `Counter`. Read the reply with a type modifier, `(int32) r2`, which says what the
  slot holds from here on. `cast r4, string` then turns the number into text for `say`.

## Build and run

```bash
kqa -q -o counter.kqo counter.kqa && kql counter.kqo -o counter.kqx -l $KOLOQ_STD_LIB --libs base --libs actor && kqvm counter.kqx
```

```text
counter started
112
```

`counter started` always comes first: `onStart` is the first message in the actor's
mailbox, and `main` prints only after the reply to `get()`, which comes later in the same
mailbox.

## Look inside with `kqdis`

```bash
kqdis counter.kqo -o counter.kqa
```

The `main` function of the listing:

```kqa
    .fn main()
    .local
        c : Counter
    .frame 6
    .text
        mov r1, 100                                  ; 15: LOADI
        actor_spawn c, Counter, 1                    ; 16: ASPAWN
        mov r2, c                                    ; 17: MOVE
        mov r3, 5                                    ; 18: LOADI
        actor_call r2, Counter.add, 1                ; 19: ACALL
        mov r2, c                                    ; 20: MOVE
        mov r3, 7                                    ; 21: LOADI
        actor_call r2, Counter.add, 1                ; 22: ACALL
        mov r2, c                                    ; 23: MOVE
        actor_call_wait r2, Counter.get, 0           ; 24: ACALLW
        mov r4, r2                                   ; 25: MOVE
        cast r4, string                              ; 26: CAST
        callk r3, say, 1                             ; 27: CALLK
        mov r5, 0                                    ; 28: LOADI
        halt r5                                      ; 29: HALT
    .end
```

The three actor instructions are the opcodes `ASPAWN`, `ACALL` and `ACALLW`. The type
modifier left no trace: it only informs the assembler, and a slot-to-slot `mov` is a
`MOVE` whatever the type.

## Fire-and-forget, and the end of the program

`actor_call` does not wait. What happens if `main` halts while messages are still in a
mailbox? The runtime does not drop them: when `main` halts, it lets every actor handle
the messages already queued, then sends each live actor `onStop`, its last message.

`logger.kqa` shows it. `main` sends two lines and halts at once:

```kqa
; logger.kqa -- fire-and-forget messages, and the end of the program
.export main
.extern native io_println fn
.extern koloq_actor type

.type
    Logger : actor class extends koloq_actor {
        private count : int32,
        public virtual @log : fn(ptr, string),
        public virtual @onStop : fn(ptr)
    }

.text
    .fn Logger@log(self : Logger, line : string)
    .text
        mov r3, line
        calln r2, io_println, 1
        mov r2, [self.count]
        add r2, r2, 1
        mov [self.count], r2
        ret
    .end

    ; onStop: the last message an actor handles
    .fn Logger@onStop(self : Logger)
    .text
        mov r1, [self.count]
        cast r1, string
        mov r3, "lines logged: "
        str_cat r3, r3, r1
        calln r2, io_println, 1
        ret
    .end

    .fn main()
    .local
        log : Logger
    .text
        actor_spawn log, Logger, 0
        mov r1, log
        mov r2, "first"
        actor_call r1, Logger.log, 1
        mov r1, log
        mov r2, "second"
        actor_call r1, Logger.log, 1
        mov r3, 0
        halt r3                             ; the queued messages still run, then onStop
    .end
```

```bash
kqa -q -o logger.kqo logger.kqa && kql logger.kqo -o logger.kqx -l $KOLOQ_STD_LIB --libs base --libs actor && kqvm logger.kqx
```

```text
first
second
lines logged: 2
```

`Logger` declares no `onStart` and no `init`: the root class's empty hooks are used.

### Who prints first?

The actor runs on a worker thread, in parallel with `main`. If `main` also printed a line
(say `main is done`) right after sending the two messages, nothing would order that line
against the actor's lines. Running such a variant 20 times gave three different outputs:

```text
main is done        first               first
first               main is done        second
second              second              main is done
lines logged: 2     lines logged: 2     lines logged: 2
```

The order inside one actor never changes (`first`, `second`, then `onStop`); the order
*between* `main` and the actor does. When the order matters, **wait**: an
`actor_call_wait` is a point where you know the actor has handled everything you sent
before it. That is why `counter.kqa` reads the total with `actor_call_wait` instead of
printing from the actor.

`kqvm --workers N` sets the number of worker threads (by default, one per core):

```bash
kqvm --workers 1 logger.kqx
```

## Exercises

1. Add a `reset` message to `Counter` that sets the total to 0. In `main`, send
   `add(5)`, `reset()`, `add(7)`, then print the total.
2. Spawn two counters, `a` starting at 10 and `b` at 20, declared as two locals. Send
   `add(1)` to `a` and `add(2)` to `b`, then print both totals.

<details>
<summary>Solutions</summary>

1. Declare `public virtual @reset : fn(ptr)` in the class (add a comma after the `get`
   line), write the handler, and send it between the two `add` messages:

   ```kqa
       .fn Counter@reset(self : Counter)
       .text
           mov r1, 0
           mov [self.total], r1
           ret
       .end
   ```

   ```kqa
           mov r2, c
           actor_call r2, Counter.reset, 0     ; send reset()
   ```

   The program prints `counter started` then `7`.

2. With `a` in slot 0 and `b` in slot 1, `actor_spawn a, Counter, 1` would take its
   argument from slot 1, which is `b`. Spawn into a temporary instead, then copy:

   ```kqa
       .fn main()
       .local
           a : Counter
           b : Counter
       .text
           mov r3, 10
           actor_spawn r2, Counter, 1          ; spawn into a temporary: r3 is its argument
           mov a, r2
           mov r3, 20
           actor_spawn r2, Counter, 1
           mov b, r2
           mov r2, a
           mov r3, 1
           actor_call r2, Counter.add, 1       ; a.add(1)
           mov r2, b
           mov r3, 2
           actor_call r2, Counter.add, 1       ; b.add(2)
           mov r2, a
           actor_call_wait r2, Counter.get, 0
           mov r4, (int32) r2
           cast r4, string
           callk r3, say, 1                    ; 11
           mov (Counter) r2, b                 ; r2 and r4 were retyped above: say it again
           actor_call_wait r2, Counter.get, 0
           mov (int32) r4, (int32) r2
           cast r4, string
           callk r3, say, 1                    ; 22
           mov r5, 0
           halt r5
       .end
   ```

   The second reply needs more modifiers: reading `(int32) r2` retyped `r2` as an `int32`,
   and the `cast` made `r4` a string. A temporary keeps its type until a modifier retypes
   it, so writing a `Counter` into `r2` again, or an `int32` into `r4`, says so with
   `(Counter) r2` and `(int32) r4`. The output is `11` and `22`, with the two `counter started` lines before
   them, but not always in the same place: each actor runs on its own, and `b`'s
   `onStart` may come after `11` is printed. Two runs:

   ```text
   counter started        counter started
   counter started        11
   11                     counter started
   22                     22
   ```

</details>

## Pitfalls

- **A handler that is not `virtual`.** The file assembles, but the link fails (here
  with `add` declared `public @add`, in a file `nv.kqa`):

  ```text
  Linking status: Failure (1 errors)
    Error: nv: `Counter.add` is not a virtual method of a class of the link
  ```
- **Arguments in the wrong slots.** The init arguments of `actor_spawn d` go in `d+1 …`,
  the message arguments of `actor_call a` in `a+1 …`. A local declared right after `d`
  *is* slot `d+1`: spawn into a temporary when the following slot is taken.
- **Counting on the order between actors.** One actor handles its messages in order; two
  actors (and `main`) run in parallel. Wait for a reply before you rely on a result.

## Summary

- An actor class extends `koloq_actor`; its fields are its private state; its `virtual`
  methods are the messages it accepts.
- `actor_spawn d, Type, n` creates an actor (`init` receives the `n` arguments, then
  `onStart` runs first).
- `actor_call` sends and goes on; `actor_call_wait` sends, waits, and puts the reply in
  `d`.
- When `main` halts, queued messages still run, then every actor gets `onStop`.

Next, [lesson 20](20-actor-messaging-futures.md) sends several messages at once and
collects their replies through futures.
