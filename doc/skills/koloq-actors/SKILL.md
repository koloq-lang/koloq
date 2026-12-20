---
name: koloq-actors
description: Write concurrent Koloq code with actors - actor classes, spawn, the three call forms (fire-and-forget, await, async), futures and all_responses / first_response, what may cross the actor boundary (mov, clone, strings, literals), lifecycle hooks, supervision with runtime/*.actor, and the deadlock and ordering rules. Use whenever code defines an actor class, calls spawn, or uses await, async or future<T>.
---

# Actors

Koloq has no threads, locks or shared mutable state in user code: concurrency is actors.
An actor handles one message at a time, so its fields need no lock. Guide chapters 38 to
44 are the reference; read 40 (messages) and 42 (data passing) before writing one.

## 1. The shape

```koloq
actor class Counter extends Actor {
    private var n : int32 = 0

    fn add(k : int32) var {           // changes a field: the method is `var`
        n = n + k
    }

    fn total() -> int32 {
        return n
    }
}

fn main() {
    var c = spawn<Counter>()          // never `Counter()`: an actor is spawned
    c.add(2)                          // fire-and-forget: no reply, no wait
    var t : int32 = await c.total()   // send, then wait for the reply
    var f = async c.total()           // send, keep a future<int32>
    var t2 : int32 = await f          // wait for it later
}
```

- A method that changes a field is declared `var` (`fn add(k : int32) var`); otherwise
  `KQC-E241 Cannot modify 'self' in non-var method`.
- Messages from **one** sender to **one** actor are handled in the order sent, awaited or
  not: an `await` after fire-and-forget calls sees their effects.
- When `main` ends, the messages already sent are still handled before the actors stop.

## 2. `await` and `async`

| you write | meaning |
|---|---|
| `a.m(x)` | fire-and-forget; a result, if any, is dropped |
| `await a.m(x)` | wait for the end of `m` (statement) |
| `var r = await a.m(x)` | wait for the reply |
| `var f = async a.m(x)` | a `future<T>`; `var r = await f` waits for it |
| `var rs = await all_responses(fs)` | every future, results in input order; the first failure (in input order) is raised after all have finished |
| `var r = await first_response(fs)` | the result of the **first future of the array**, not the fastest |
| `self.m(x)`, `var r = self.m(x)` (inside the actor) | a **direct call**, now, in the current message: no `await`/`async` (`KQC-E297`) |
| `self().m(x)`, `async self().m(x)` | a message to itself, handled after the current one; `await self().m(x)` is a cycle (`ActorException`) |

Rules the compiler enforces:
- `var r = a.m(x)` is an error (`KQC-E299`): a reply needs `await` (or `async`).
- `await`/`async` start a statement, a `return` value, or the value of a declaration or
  assignment, **never part of an expression**: not `1 + await a.m()`, not
  `f(await a.m())`. Assign it to a variable first (`KQC-E100`).
- `all_responses` and `first_response` are always preceded by `await` (`KQC-E297`).
- There is no `=>` or `~>` call operator: code that uses one does not compile.

Fan-out:

```koloq
actor class Squarer extends Actor {
    fn square(x : int32) -> int32 {
        return x * x
    }
}

var futures : array<future<int32>> = []
for var i in 0..4 {
    var w = spawn<Squarer>()
    var f = async w.square(i)
    futures.append(f)
}
var rs = await all_responses(futures)   // [0, 1, 4, 9]
```

## 3. What crosses the boundary

A message argument, a `spawn` argument and a handler's return value cross from one actor
to another. Nobody may keep a reference the other side can change.

| value | how it crosses |
|---|---|
| numbers, `bool`, `char`, enums, structs and tuples of values | as is (copied) |
| a **string**, alone or in an aggregate of values | as is: it cannot change in place |
| an actor reference | as is |
| an array, map or class instance in a variable | `mov x` (hand it over; `x` is unusable afterwards, `KQC-E250`) or `clone x` (deep copy) |
| a literal written in place (`[1, 2]`, `{ ... }`, a tuple) or a slice `xs[a:b]` | as is: nobody else holds it |
| the result of a call (`mk()`, `obj.items()`) | `clone mk()`, or name it then `mov` it |
| a field (`self.items`) | `clone self.items`; a field cannot be `mov`d |
| a raw `pointer<T>` | never |

Otherwise: `KQC-E295 reference argument 'x' passed to an actor must be transferred with
mov or copied with clone`, and for a handler, `return mov local` or `return clone expr`.
`mov` is only for actor messages: an ordinary call borrows, `f(mov x)` is an error.

## 4. When things fail

- A handler that throws while a caller waits: the exception is raised at the caller's
  `await`, where `try`/`catch` takes it; the actor goes on.
- A handler that throws with nobody waiting (fire-and-forget, a timer): the actor has
  **crashed**. Supervised, it restarts (`onRestart`); unsupervised, it is stopped, later
  `await`s to it raise `ActorException`, and the program's exit code is 1 whatever `main`
  returns.
- **Deadlock**: `A` awaits `B` while `B` awaits `A`. The `await` that would close the cycle
  raises `ActorException` (`deadlock: B -> A -> B`) instead of hanging. Design so that
  replies flow one way, or use `async` and collect later.
- An `await` inside a handler suspends that actor (it takes no other message meanwhile)
  but never blocks a worker thread.

## 5. Lifecycle and supervision

- Hooks (override with `override fn`, exact signatures): `onStart()`, `onStop()`,
  `onError(error: pointer<Exception>)`, `onRestart(reason: string)`, `onTimer(name: string)`.
  `self.stop()` stops the actor after the current handler.
- `onBeforeMessage(method: string)` / `onAfterMessage(method: string, ok: bool)` wrap each
  application message (`ok` is false if the handler raised); not overridden, they cost nothing.
  `onFailure(method : string, sender : Actor, awaited : bool) var` is called for every failed
  message, after `onError`; `onBeforeAwait() var` before each wait of the actor;
  `onActivate() var` when the actor is made again from an image.
- Supervision is declared, not coded: a `runtime/<class>.actor` file next to the package
  gives the restart policy (`always`, `on-failure`, `never`) and strategy; `runtime.toml`
  sizes the worker pools and can bound how long an `await` waits
  (`call_wait_timeout`). Guide 44 and the `runtime` module.
- An actor falling behind shows in its mailbox: `lang.vm.metrics()` gives the messages waiting
  in every mailbox and in the longest, the actors alive, the heaps and the collections
  (guide 144); `lang.actor.info_of(a)` one actor's.

## 6. Do not

- Share state through globals between actors; send messages.
- Use `time.sleep` to wait for another actor; `await` its reply.
- Spawn an actor per tiny task in a hot loop without measuring: a message is far costlier
  than a call.
- Write a test that expects messages from **different** senders in a given order.
