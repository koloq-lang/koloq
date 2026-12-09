# Lesson 20: Asynchronous Messages and Futures

In lesson 19, `actor_call_wait` sent a message and blocked until the reply came back. In
this lesson you send several requests at once and collect their replies later, through
**futures**. Then you make two actors talk to each other, and an actor find out who
sent it the message it is handling.

## What you will learn

- `actor_call_async`: send a message and get a **future**, a handle on the reply to come.
- `future_wait`: block until a future's reply is there, and take it.
- Why futures must live in slots that the next calls do not overwrite.
- How an actor sends a message to another actor and waits for its reply.
- `actor_self` and `actor_sender`: the actor running now, and the one that sent the
  current message.

## The idea

`actor_call_wait` is simple but slow when you have several independent requests: each
waits for the previous one. `actor_call_async` sends the message and returns at once with
a future. You can send many requests, do other work, then wait on each future in whatever
order suits you:

```
   main                                   Squarer actor
   ────                                   ─────────────
   actor_call_async square(2) ─► f2       mailbox: square(2), square(3), square(4)
   actor_call_async square(3) ─► f3            │
   actor_call_async square(4) ─► f4            ▼  handles them in order
   future_wait v, f4   ◄─────────────── 16
   future_wait v, f2   ◄─────────────── 4
   future_wait v, f3   ◄─────────────── 9
```

A future is a value like any other: keep it in a slot, copy it, wait on it later. You can
wait on a future **once**: `future_wait` takes the reply out of it.

You can declare a future type in `.type` to give the slots that hold futures a type:

```kqa
.type
    IntFuture : future<int32>
```

## Instructions of the day

| Form | Meaning |
|---|---|
| `actor_call_async d, Type.m, n` | send `m` to the actor in slot `d` (arguments in `d+1 … d+n`); the future replaces the reference in `d` |
| `future_wait d, f` | wait until the future in `f` has its reply; put the reply in `d` |
| `actor_self d` | `d` = a reference to the actor running this code (`main` has one too) |
| `actor_sender d` | `d` = a reference to the actor that sent the message being handled |

## The program

`futures.kqa` has a `Squarer` actor. `main` sends it three requests without waiting,
keeps the three futures in locals, then collects the replies in another order:

```kqa
; futures.kqa -- three requests in flight, collected through futures
.export main
.extern native io_println fn
.extern koloq_actor type

.type
    IntFuture : future<int32>
    Squarer : actor class extends koloq_actor {
        private served : int32,
        public virtual @square : fn(ptr, int32) -> int32,
        public virtual @served : fn(ptr) -> int32
    }

.text
    ; show(n): print an int32
    .fn show(n : int32)
    .text
        mov r2, n
        cast r2, string
        calln r1, io_println, 1
        ret
    .end

    .fn Squarer@square(self : Squarer, n : int32) -> int32
    .text
        mov r2, [self.served]
        add r2, r2, 1
        mov [self.served], r2
        mul r3, n, n
        ret r3
    .end

    .fn Squarer@served(self : Squarer) -> int32
    .text
        mov r1, [self.served]
        ret r1
    .end

    .fn main()
    .local
        sq : Squarer
        f2 : IntFuture
        f3 : IntFuture
        f4 : IntFuture
        v : int32
    .text
        actor_spawn sq, Squarer, 0
        ; three requests, sent without waiting: each gives a future
        mov r5, sq
        mov r6, 2
        actor_call_async r5, Squarer.square, 1
        mov f2, r5
        mov r5, sq
        mov r6, 3
        actor_call_async r5, Squarer.square, 1
        mov f3, r5
        mov r5, sq
        mov r6, 4
        actor_call_async r5, Squarer.square, 1
        mov f4, r5
        ; collect the replies, in any order
        future_wait v, f4
        mov r6, v
        callk r5, show, 1                   ; 16
        future_wait v, f2
        mov r6, v
        callk r5, show, 1                   ; 4
        future_wait v, f3
        mov r6, v
        callk r5, show, 1                   ; 9
        mov r5, sq
        actor_call_wait r5, Squarer.served, 0
        mov r7, r5
        callk r6, show, 1                   ; 3
        mov r8, 0
        halt r8
    .end
```

The walk-through:

- **The frame of `main`.** The locals take slots 0 to 4: `sq`, the three futures, and `v`.
  Every temporary is above them, from `r5`.
- **Sending.** `actor_call_async r5, Squarer.square, 1` sends `square(r6)` to the actor in
  `r5` and puts the future in `r5`. `mov f2, r5` keeps it in a local.
- **Reusing `r5`.** `actor_call_async` only *reads* `r5` for the assembler: the slot
  keeps the type of its first write, `Squarer`, and `mov r5, sq` can put the actor back
  in it for the next request.
- **Waiting.** `future_wait v, f4` blocks until the reply to `square(4)` is there and puts
  it in `v`. The order of the waits is yours: here 4, then 2, then 3.
- **Checking.** `served` counts the requests the actor handled: three.

## Build and run

```bash
kqa -s -o futures.kqo futures.kqa && kql futures.kqo -o futures.kqx -L $KOLOQ_STD_LIB --libs base --libs actor && kqvm futures.kqx
```

```text
16
4
9
3
```

All the printing happens in `main`, after each wait, so the output is always the same.

## Look inside with `kqdis`

```bash
kqdis futures.kqo -o futures.kqa
```

The sending part of `main`:

```kqa
        actor_spawn sq, Squarer, 0                   ; 12: ASPAWN
        mov r5, sq                                   ; 13: MOVE
        mov r6, 2                                    ; 14: LOADI
        actor_call_async r5, Squarer.square, 1       ; 15: ACALLA
        mov f2, r5                                   ; 16: MOVE
```

and the first wait:

```kqa
        future_wait v, f4                            ; 25: FWAIT
```

## Keep futures out of the next call's window

A call (`callk`, `calln`, `actor_call*`) uses the slots from `d+1` upward as the callee's
window: the arguments go there, and the callee's frame lies over them. A value you keep
in one of those slots does not survive the call. This variant keeps a future in `r5`,
then calls `show` at `r2`:

```kqa
    .fn main()
    .local
        sq : Squarer
        v : int32
    .text
        actor_spawn sq, Squarer, 0
        mov r2, sq
        mov r3, 2
        actor_call_async r2, Squarer.square, 1
        mov r5, r2                          ; a future kept in r5...
        mov r2, sq
        mov r3, 3
        actor_call_async r2, Squarer.square, 1
        mov r8, r2                          ; ...and one in r8
        future_wait v, r8
        mov r3, v
        callk r2, show, 1                   ; this call's window starts at r3: r5 belongs to show now
        future_wait v, r5
        mov r3, v
        callk r2, show, 1
        mov r4, 0
        halt r4
    .end
```

`show`'s frame lies over `r3`, `r4` and `r5`, and its call to `io_println` writes its own
slot 2, which is `main`'s `r5`. The future is gone:

```text
9
kqvm: clobber2.kqx: uncaught ActorException: invalid or already-consumed future handle
kqvm: error[KQVM-E304]: fault at opcode 0xE4 in main at word 12 (clobber2.kqx)
```

The safe habit: keep futures (and every value that must outlive a call) in **locals**, or
in temporaries *below* the slot `d` of the calls you make meanwhile.

## Two actors talking

An actor's handler can send messages too, with the same instructions as `main`. In
`pingpong.kqa`, a `Ping` actor receives a reference to a `Pong` actor at spawn time and
rallies a ball with it. Two more handlers show `actor_self` and `actor_sender`:

```kqa
; pingpong.kqa -- an actor that asks another actor, self and sender
.export main
.extern native io_println fn
.extern koloq_actor type

.type
    Pong : actor class extends koloq_actor {
        private hits : int32,
        public virtual @ping : fn(ptr, int32) -> int32,
        public virtual @who : fn(ptr) -> koloq_actor
    }
    Ping : actor class extends koloq_actor {
        private partner : Pong,
        public virtual @init : fn(ptr, Pong),
        public virtual @rally : fn(ptr, int32) -> int32,
        public virtual @check : fn(ptr) -> bool
    }

.text
    .fn say(text : string)
    .text
        mov r2, text
        calln r1, io_println, 1
        ret
    .end

    ; ping(n): count the hit and send the ball back, one higher
    .fn Pong@ping(self : Pong, n : int32) -> int32
    .text
        mov r2, [self.hits]
        add r2, r2, 1
        mov [self.hits], r2
        add r3, n, 1
        ret r3
    .end

    ; who(): the actor that sent the current message
    .fn Pong@who(self : Pong) -> koloq_actor
    .text
        actor_sender r1
        ret r1
    .end

    .fn Ping@init(self : Ping, partner : Pong)
    .text
        mov [self.partner], partner
        ret
    .end

    ; rally(n): send the ball to Pong until it reaches n; returns the number of exchanges
    .fn Ping@rally(self : Ping, n : int32) -> int32
    .local
        ball : int32
        count : int32
    .text
        mov ball, 0
        mov count, 0
    loop:
        jge ball, n, done
        mov r5, [self.partner]
        mov r6, ball
        actor_call_wait r5, Pong.ping, 1    ; an actor waits for another one
        add ball, (int32) r5, 1             ; Ping hits it back, one higher
        add count, count, 1
        jmp loop
    done:
        ret count
    .end

    ; check(): does Pong see this actor as the sender?
    .fn Ping@check(self : Ping) -> bool
    .text
        mov r1, [self.partner]
        actor_call_wait r1, Pong.who, 0
        actor_self r2
        eq r3, (koloq_actor) r1, r2
        ret r3
    .end

    .fn main()
    .local
        pong : Pong
        ping : Ping
        me : koloq_actor
    .text
        actor_spawn pong, Pong, 0
        mov r4, pong
        actor_spawn r3, Ping, 1             ; Ping's init receives the Pong reference
        mov ping, r3
        ; a rally up to 10
        mov r3, ping
        mov (int32) r4, 10
        actor_call_wait r3, Ping.rally, 1
        mov r6, (int32) r3
        cast r6, string
        mov r5, "exchanges: "
        str_cat r5, r5, r6
        callk r4, say, 1
        ; who does Pong see as the sender?
        mov (Ping) r3, ping
        actor_call_wait r3, Ping.check, 0
        mov r7, (bool) r3
        cast r7, string
        mov r5, "Pong saw Ping as sender: "
        str_cat r5, r5, r7
        callk r4, say, 1
        actor_self me                       ; main has an actor reference too
        mov (Pong) r3, pong
        actor_call_wait r3, Pong.who, 0
        eq r8, (koloq_actor) r3, me
        cast r8, string
        mov r5, "Pong saw main as sender: "
        str_cat r5, r5, r8
        callk r4, say, 1
        mov r9, 0
        halt r9
    .end
```

The points to look at:

- **An actor reference as an init argument.** `actor_spawn r3, Ping, 1` takes `r4` (the
  `Pong`) as the argument of `Ping@init`, which stores it in the field `partner`.
- **An actor waiting for another one.** In `Ping@rally`, `actor_call_wait r5, Pong.ping, 1`
  blocks `Ping` (and only `Ping`) until `Pong` answers. `add ball, (int32) r5, 1` reads
  the reply as an `int32`, as in lesson 19.
- **`actor_sender`.** Inside `Pong@who`, `actor_sender r1` is the actor whose message is
  being handled. When `Ping` asks, it is `Ping`; when `main` asks, it is `main`.
- **`actor_self`.** `actor_self r2` gives the running actor's own reference. `main` runs
  as an actor of its own (the root), so `actor_self me` works there too.
- **Comparing references.** `eq` on two references compares identities (`EQR`); the
  modifier `(koloq_actor) r1` says what the reply is: a reference to an actor.
- **Retyping again.** Reading `(int32) r3` made `r3` an `int32`; before putting an actor
  reference back into it, `mov (Ping) r3, ping` says so.

```bash
kqa -s -o pingpong.kqo pingpong.kqa && kql pingpong.kqo -o pingpong.kqx -L $KOLOQ_STD_LIB --libs base --libs actor && kqvm pingpong.kqx
```

```text
exchanges: 5
Pong saw Ping as sender: true
Pong saw main as sender: true
```

The ball goes 0 → 1 (Pong) → 2 (Ping), and so on up to 10: five exchanges.

## Exercises

1. Add a `hits` message to `Pong` that returns how many times it was hit, and print it at
   the end of `main`.
2. In `futures.kqa`, wait a second time on `f3` after printing `9`. What happens?

<details>
<summary>Solutions</summary>

1. Declare `public virtual @hits : fn(ptr) -> int32` in `Pong` (a comma after the `who`
   line), write the handler:

   ```kqa
       .fn Pong@hits(self : Pong) -> int32
       .text
           mov r1, [self.hits]
           ret r1
       .end
   ```

   and replace the last two lines of `main` with:

   ```kqa
           mov (Pong) r3, pong
           actor_call_wait r3, Pong.hits, 0
           mov r9, (int32) r3
           cast r9, string
           mov r5, "hits: "
           str_cat r5, r5, r9
           callk r4, say, 1
           mov r10, 0
           halt r10
   ```

   The output ends with `hits: 5`.

2. The second `future_wait v, f3` raises an `ActorException` that nothing catches: a
   future gives its reply once.

   ```text
   16
   4
   9
   kqvm: twice.kqx: uncaught ActorException: invalid or already-consumed future handle
   kqvm: error[KQVM-E304]: fault at opcode 0xE4 in main at word 22 (twice.kqx)
   ```

   The exit status is 1. Copy the reply into a slot if you need it twice.

</details>

## Pitfalls

- **A future in a call's window.** The slots from `d+1` of a call belong to the callee.
  Keep futures in locals.
- **Waiting twice.** `future_wait` consumes the future.
- **Reading a reply without a modifier.** After `actor_call_wait` or `future_wait` into a
  temporary, the assembler does not know the reply's type; read it as `(int32) r5`,
  `(bool) r3`, `(koloq_actor) r1`… Waiting into a typed local (`future_wait v, f4`)
  avoids the question.
- **Two actors waiting on each other.** If, while handling a message, `A` waits for
  `B` and `B`'s handler waits for `A`, neither can go on. The runtime detects the cycle
  and throws an `ActorException`; uncaught, it ends the program (here with an actor `A`
  whose handler asks `B`, whose handler asks `A` back):

  ```text
  kqvm: dead.kqx: uncaught ActorException: deadlock: B -> A -> B
  kqvm: fault at opcode 0xDB in main at word 6 (dead.kqx)
  ```

  Keep the waits going one way, as `Ping` → `Pong`.

## Summary

- `actor_call_async d, Type.m, n` sends and returns a future in `d`; `future_wait d, f`
  takes the reply.
- Several requests can be in flight; wait for them in any order, once each.
- Values that must survive a call live below the call's `d`, best in locals.
- Handlers can send messages to other actors; `actor_self` and `actor_sender` name the
  running actor and the sender of the current message.

Next, [lesson 21](21-actor-timers-pools.md) adds timers, pools of actors, and actor
descriptors.
