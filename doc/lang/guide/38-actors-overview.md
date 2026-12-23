# 38. Actors — Overview

Koloq has a **built-in actor system** for safe concurrent programming. Actors
remove shared mutable memory, so there are no data races and no locks: every actor
owns its state and communicates with others only by **message passing**. The actor
surface is part of the language itself — there are no `async` functions and no function
coloring: `await` and `async` are operators on a call.

## 38.1 Why Actors

| Aspect | Threads | Actors |
|--------|---------|--------|
| **Memory** | Shared | Isolated (no sharing) |
| **Communication** | Shared variables | Message passing (RPC) |
| **Concurrency** | Locks, mutexes | No locks needed |
| **Failure** | One crash can take down all | Isolated, supervised failures |

An actor is an object whose methods are invoked as **messages**. The runtime
guarantees that an actor processes **one message at a time**, so its fields are never
mutated concurrently — a consistent state without any locking.

## 38.2 A First Actor

```koloq
// 1. Declare an actor class
actor class Counter extends Actor {
    private var value: int32 = 0

    fn increment(by: int32) var {   // `var`: the handler changes the actor
        value += by
    }

    fn getValue() -> int32 {
        return value
    }
}

// 2. Spawn and use it — no async/await
fn main() {
    var counter = spawn<Counter>()

    counter.increment(5)         // fire-and-forget (no operator)
    var v = await counter.getValue()  // blocking step ('await' waits for the result)

    io.println("Value: {v}")     // Value: 5
}
```

Three things make an actor program:

- **`actor class`** — declares an actor type whose methods are message endpoints
  (see [Actor Classes & Spawning](39-actor-classes.md)).
- **`spawn<T>()`** — the *only* way to create an actor; it returns an opaque actor
  reference, never a raw object.
- **`await` / `async`** — the sequencing operators that make "wait" versus "fire-and-forget"
  explicit and visible (see [Messaging & Sequencing](40-messaging-sequencing.md)).

## 38.3 Core Properties

- **Isolation** — each actor has its own heap; no actor can touch another's state,
  and actor code cannot touch a module global holding mutable state
  (see [Module Globals](39-actor-classes.md#397-module-globals)).
- **Message passing** — calling an actor method sends it a message; a **reference**
  argument must be **transferred** with `mov` or **deep-copied** with `clone` (there
  is no implicit copy; a string, a literal, a slice or a frozen value crosses as it is), so actors never share a mutable reference
  (see [Data Passing, `mov` & `clone`](42-data-passing-move.md)).
- **One task at a time** — an actor handles a single message (or `await` chain) to
  completion before the next, so handlers never interleave on the same instance.
- **Fault tolerance** — actors fail independently and can be restarted by a
  supervisor (see [Supervision](44-supervision-pools.md)).

## 38.4 Scope of This Guide

These chapters describe the **language surface** of the actor model — the syntax and
compile-time rules enforced by `kqc`:

- [39. Actor Classes & Spawning](39-actor-classes.md)
- [40. Messaging & Sequencing (`await` / `async`)](40-messaging-sequencing.md)
- [41. Futures & Fan-out](41-futures.md)
- [42. Data Passing, `mov` & `clone`](42-data-passing-move.md)
- [43. Lifecycle & Timers](43-lifecycle-timers.md)
- [44. Supervision & Pools](44-supervision-pools.md)
- [88. `lang.actor`](88-lang.actor.md): names, watching, limited actors, cancelling a call

> **Execution model.** Actors run in one process, on its worker threads. Actor references
> are *opaque handles*, never raw pointers, so the same syntax reaches an actor of another
> process: in a node started with `kqvm --host --node NAME`, or a program that called
> `net.link.participate`, `net.link` holds the links to
> the other nodes, and a reference typed by a contract (`remote<I>`) sends its messages
> there, with the three call forms unchanged
> ([chapter 141](141-net.link.md#1413-actors-by-their-identity)). The full runtime
> semantics (messages, isolation, lifecycle, supervision, pools) are defined in the
> [language specification, chapter 11](../spec/11-actors.md).
