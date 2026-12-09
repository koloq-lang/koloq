# 40. Messaging & Sequencing (`await` / `async`)

Koloq expresses concurrency with **two operators**, `await` and `async`, and one rule. The intent — wait, launch-later, or fire-and-forget — is
always **explicit and visible** in the source.

## 40.1 The Three Call Forms

| Form | Meaning |
|------|---------|
| `a.call()` | **fire-and-forget**: launch, do not wait, result discarded |
| `var f = async a.call()` | **launch now, arrives later**: capture a `future<T>`, never blocks |
| `var x = await a.call()` | **wait now**: launch and wait for the result |
| `var x = await f` | wait for an existing `future<T>` |
| `await a.call()` | wait for completion, **discard** the result |
| `async a.call() replyto self.k` | **reply as a message**: launch, go on, and receive the result later in the method `k` of this actor (a handler that returns a value) ([41.6](41-futures.md#416-replies-as-messages-replyto)) |
| `= a.call()` | **forbidden** — compile error (`KQC-E299`) |

**Mnemonic:** `await` *wait now* · `async` *later* · none =
*fire-and-forget*.

There is no implicit "result-used ⇒ blocking" detection: the operator
makes the choice, never the compiler.

> **Argument ownership.** A **reference** argument sent to an actor (in any of the
> three call forms) must be transferred with `mov` or copied with `clone` — a bare
> reference is a compile error, and there is no implicit deep copy. Value-typed
> arguments, strings, literals, slices and frozen values need no wrapper. The examples below pass primitives for brevity; see
> [Data Passing, `mov` & `clone`](42-data-passing-move.md) for the full rule.

The examples of this chapter call these actors:

```koloq
actor class Counter extends Actor {
    private var total : int32 = 0
    fn increment(n : int32) var { total = total + n }
}

actor class Logger extends Actor {
    fn log(msg : string) { }
    fn flush() { }
}

actor class Stage extends Actor {
    fn getValue() -> int32 { return 20 }
    fn process(v : int32) { }
    fn transform(v : int32) -> int32 { return v * 2 }
    fn notify(v : int32) { }
}

actor class Account extends Actor {
    private var balance : int32 = 100
    fn getBalance() -> int32 { return balance }
    fn withdraw(amount : int32) var { balance = balance - amount }
}

actor class Ledger extends Actor {
    fn record(amount : int32) -> string { return "withdrew {amount}" }
}

actor class Worker extends Actor {
    fn process(tile : int32) -> string { return "tile {tile}" }
}

var counter = spawn<Counter>()
var logger = spawn<Logger>()
var a = spawn<Stage>()
var b = spawn<Stage>()
var c = spawn<Stage>()
var d = spawn<Stage>()
var account = spawn<Account>()
var ledger = spawn<Ledger>()
var worker = spawn<Worker>()
```

## 40.2 Fire-and-Forget

A call with no operator returns immediately; the result, if any, is discarded.

```koloq
counter.increment(5)      // launched, not awaited
logger.log("started")     // launched, not awaited
```

Use it for notifications, commands, and events.

## 40.3 Blocking Steps with `await`

`await` follows the `=` of a declaration or an assignment (or starts a statement or a
`return` value) whenever the call waits, so a suspension point is never mistaken for a plain
local assignment. It is never part of an expression: `io.println(await a.m())` is refused
(`KQC-E100`). The left side is one
of:

| Target | Meaning |
|--------|---------|
| `var v` / `var v: T` | declare and bind the result (type inferred if no annotation) |
| `v` | bind into an existing variable |
| `_` | wait for completion but discard the result |

```koloq
var v = await a.getValue()      // wait, declare v (type inferred)
await b.process(v)              // wait for completion, discard result
var r = await c.transform(v)    // wait, bind r
d.notify(r)                     // no operator -> fire-and-forget
```

The bound target's type must match the awaited result type; a mismatch is a compile
error (`KQC-E240`). `await` only applies to an actor call or a future — using it on a plain
value is a compile error (`KQC-E297`).

A handler declared without a return type replies nothing: there is no value to bind.
Send it as a statement, or wait for its completion with `await`.

```koloq
await logger.flush()              // wait for completion
```

Binding its result is refused:

```koloq no-check
var done = await logger.flush()   // error: A message that replies nothing gives no value
```

## 40.4 Chains

Consecutive `await` statements form a **single logical sequence**: each step completes
before the next begins, and variables bound by earlier steps are visible later.

```koloq
var balance = await account.getBalance()
await account.withdraw(balance)
var receipt = await ledger.record(balance)
```

- **Result of a chain** is the value bound by its last `await` step.
- **Errors short-circuit**: if a step raises, later steps do not run and the exception
  propagates to the enclosing handler. The exception the called actor raised is the one
  delivered, with its type and fields, so a `catch` can select it by type. The failure
  belongs to the caller: the called actor is not restarted and keeps serving its other
  messages (supervision handles crashes of messages nobody waits on, see
  [Supervision & Pools](44-supervision-pools.md)).
- **One step per statement**: there is no multi-`await` single-line form — bind (`v`) or
  discard (`_`) each step explicitly.

## 40.5 Launching with `async`

`async` launches a call and hands back a `future<T>` **without waiting**. Its right-hand
side must be an actor call — `async` on a plain expression is a compile error (`KQC-E297`).

```koloq
var tile : int32 = 7
var f = async worker.process(tile)   // launched, NOT awaited; f : future<string>
// ... do other work ...
var img = await f                    // await the result now
```

`var x = await a.call()` is exactly **sugar** for `var f = async a.call(); var x = await f`. See
[Futures & Fan-out](41-futures.md) for awaiting many futures at once.

## 40.6 Execution Model

`await` reads like blocking code but **never blocks a worker thread**:

- **Inside an actor handler**, an `await` step *suspends the actor* as a continuation and
  releases the worker to run other actors; when the reply arrives, the actor resumes
  from exactly that point.
- **In the root context** (`main()`), `await` may genuinely block to await results.

While suspended at an `await` step, the actor is **busy** with that task and does not start
another message — incoming messages queue in its mailbox. This preserves the strict
one-task-at-a-time guarantee: an actor's fields are never mutated concurrently and no
locks are ever needed.

**Order.** Messages sent by one sender to one actor are handled in the order they were
sent, fire-and-forget or awaited alike: an `await` after three fire-and-forget calls sees
their effects. Messages from different senders have no defined order between them.

**Cycles.** Because a waiting actor is busy, two actors that wait for each other — `A`
waits (`await`) for `B`, whose handler waits for `A` — cannot both go on. The `await` that
would close such a cycle raises an `ActorDeadlockException` (an `ActorException`) naming
it by the classes of its actors, `deadlock: B -> A -> B`, and the call is not sent. A wait on a future counts
too, and so does an actor that waits for itself.

```koloq no-check
actor class B extends Actor {
    fn ask(any : Actor) -> int32 {
        var a = cast<A>(any)
        var v = await a.value()     // A is busy in start(), waiting for B: ActorDeadlockException
        return v + 1
    }
}

actor class A extends Actor {
    fn value() -> int32 { return 41 }
    fn start(b : B) -> int32 {
        var r = await b.ask(self())  // receives B's exception, as any failure of ask
        return r
    }
}
```

The waits of `all_responses` and `first_response` take part in the check as `await` on each future
does, and so does a wait made inside a reflected call or a callback of the native
interface. With a timeout, the wait of `all_responses` or `first_response` is checked, but the
other actors do not see it: a cycle that another actor closes through it ends when the
timeout expires.

Handlers are not reentrant: an actor that must be called back while its request runs waits
for nothing, and receives the result as a message -- a reply call, `async b.m() replyto
self.k` ([41.6](41-futures.md#calling-back-the-caller)).

## 40.7 Calling a Handler on `self`

Inside an actor, a handler called on `self` is **not a message**: `self.m()`, or `m()`
named alone, runs the handler at once, inside the message being handled, as a method of
any class. Its result is given with `=`:

```koloq
actor class Tally extends Actor {
    var log : string = ""
    fn add(n : int32) var -> int32 {
        self.log = self.log + "{n} "
        return n * 2
    }
    fn direct() var -> string {
        self.add(1)                        // runs now
        var x : int32 = self.add(2)        // runs now, its result given with `=`
        var y : int32 = add(3)             // a handler named alone: the same
        return "direct {x} {y}"
    }
    fn later() var -> string {
        var f : future<int32> = async self().add(8)   // a message: handled after this one
        self().add(9)                                   // sent: handled after this one too
        self.log = self.log + "end "
        return "later"
    }
    fn waited() var -> string {
        try {
            var x : int32 = await self().add(4)          // waits for itself
            return "waited {x}"
        } catch (e : ActorException) {
            return e.message
        }
    }
    fn shown() -> string { return self.log }
}

var tally : Tally = spawn<Tally>()
var d : string = await tally.direct()
io.println(d)                              // direct 4 6
var l : string = await tally.later()
io.println(l)                              // later
var w : string = await tally.waited()
io.println(w)                              // deadlock: Tally -> Tally
var s : string = await tally.shown()
io.println(s)                              // 1 2 3 end 8 9
```

`self()` is the actor's **reference**: `self().m()` is a message, in the three forms of
[40.1](#401-the-three-call-forms). Sent or kept with `async`, it waits in the mailbox until the
current message ends; `await self().m()` would wait for the actor itself, a cycle of one,
and raises `ActorException`. `await self.m()` and `async self.m()` are refused (`KQC-E297`):
`self.m()` is a direct call; to send a message to the actor, use a reference
(`var me = self()`, then `async me.m()`).

## 40.8 Signals: `emit`, `subscribe` and `handles`

A call goes to one actor, that the caller names. A **signal** goes to whoever listens: an
actor **emits** it, and every actor **subscribed** to it receives it, in a method marked
`handles`. The emitter does not know its subscribers and waits for none of them.

A signal is declared in an actor interface (or an actor class), as a signature:

```koloq
actor interface PlayerApi {
    fn play(track : string)
    signal trackChanged(track : string)
    signal stopped()
}

actor class Player extends Actor implements PlayerApi {
    fn play(track : string) var {
        emit trackChanged(track)        // to every subscriber, at once
    }

    fn stop() var {
        emit PlayerApi.stopped()        // the type may be named: required when two types of the class declare the name
    }
}
```

An actor receives a signal in a method that names it after `handles`; it subscribes with
`subscribe`, to an actor it holds a reference to, or to the actor the program names so,
now or later, with `from "name:<name>"`:

```koloq
actor class Display extends Actor {
    var seen : array<string> = []

    fn watch(p : PlayerApi) var {
        subscribe p.trackChanged
        subscribe p.stopped
    }

    fn watch_named() var {
        subscribe PlayerApi.trackChanged from "name:player"
    }

    fn forget(p : PlayerApi) var {
        unsubscribe p.trackChanged
    }

    fn show(track : string) handles PlayerApi.trackChanged var {
        self.seen.append(track)
    }

    fn clear() handles PlayerApi.stopped var {
        self.seen.append("stopped")
    }

    fn report() -> string {
        return self.seen.join(",")
    }
}

val p : PlayerApi = spawn<Player>(name: "player")
val d : Display = spawn<Display>()
val e : Display = spawn<Display>()
await d.watch(p)
await e.watch_named()
await p.play("a")
await p.play("b")
await d.forget(p)
await p.play("c")
var rd : string = await d.report()
var re : string = await e.report()
io.println(rd)                          // prints a,b
io.println(re)                          // prints a,b,c
```

What a program is guaranteed (spec 11.13):

- when `subscribe` returns, the subscription is in place; subscribing twice, or by a
  reference and by a name, still delivers each signal once;
- `emit` posts at once and never waits nor raises; a signal is a message like any other in
  the subscriber's mailbox, and the signals of one emitter arrive in the order they were
  emitted;
- **a signal never waits**: a full bounded mailbox under `"reject"` or `"wait"` does not
  receive it and counts it in `dropped()`; under `"drop-oldest"` it receives it and drops the
  oldest message ([chapter 44](44-supervision-pools.md));
- in the receiving method, `self.sender()` is the emitter; it may be `nil` for a signal that
  comes from outside the program;
- a subscription by reference ends when the emitter stops, one by name stays for the next
  actor that takes the name; an actor's own subscriptions end when it stops or restarts.

The arguments of a signal go to every subscriber, each its own copy: a reference argument
is written `clone` (or is a literal), never `mov`. The compiler refuses what does not fit:
`KQC-E336` (a declaration), `KQC-E337` (a `handles`), `KQC-E339` (an `emit`), `KQC-E340` (a
`subscribe`), each with what to write instead ([appendix I](appendix-i-error-codes.md)).

`signal`, `handles`, `emit`, `subscribe` and `unsubscribe` are words of these constructs
only: elsewhere they stay names ([appendix B](appendix-b-keywords.md)). The system's signals
(`SIGINT`, `SIGTERM`) are another thing, the module `os.signal`
([chapter 75](75-os.signal.md)).

In the debugger, a step into an `emit` stops in the first method that receives it, and the
current message and the mailbox of an actor name a signal it handles or that waits there.

A generic actor interface may declare a signal on its type parameter. Each instance has its
own signal, and `handles` names the instance with its arguments:

```koloq
actor interface Gauge<T> {
    signal moved(value : T)
    fn set(value : T)
}

actor class IntGauge extends Actor implements Gauge<int32> {
    fn set(value : int32) {
        emit moved(value)
    }
}

actor class Meter extends Actor {
    var total : int32 = 0
    fn watch(g : Gauge<int32>) {
        subscribe g.moved
    }
    fn on_moved(value : int32) handles Gauge<int32>.moved var {
        self.total = self.total + value
    }
    fn sum() -> int32 {
        return self.total
    }
}

val gauge : Gauge<int32> = spawn<IntGauge>()
val meter : Meter = spawn<Meter>()
await meter.watch(gauge)
await gauge.set(5)
await gauge.set(7)
var sum : int32 = await meter.sum()
io.println("{sum}")                     // prints 12
```

`Gauge<string>.moved` would be another signal: a `Meter` subscribed to a `Gauge<int32>`
receives nothing from a `Gauge<string>`. An instance made by a library, a `.kqd` included,
and by the program is one type, with one signal (spec 11.13 rule 11).
