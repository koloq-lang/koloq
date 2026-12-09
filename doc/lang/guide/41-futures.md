# 41. Futures & Fan-out

A **`future<T>`** is the eventual result of a call launched with `async`. Futures let you
run several calls concurrently and collect their results, without function
coloring.

## 41.1 The `future<T>` Type

`async` on an actor method returning `T` yields a `future<T>`:

```koloq
actor class Worker extends Actor {
    fn process(tile : int32) -> int32 { return tile * 2 }
    fn compute(n : int32) -> int32 { return n * n }
}

var worker = spawn<Worker>()
var tile : int32 = 7
var f = async worker.process(tile)   // f : future<int32>
```

- `async` **never blocks and never suspends** the caller — it only *starts* the call.
- A `future<T>` is awaited **exactly once** with `await`, which yields the underlying `T`:

```koloq
var img = await f                    // img : int32
```

- A second `await` on the same future is an error: its reply was already taken. It
  raises an `ActorException` (`invalid or already-consumed future handle`), which a `try`
  catches.

```koloq no-check
var f = async worker.compute(3)
var a = await f                      // the reply
try {
    var b = await f                  // ActorException: f was already awaited
} catch (e : ActorException) {
    io.println(e.message)            // invalid or already-consumed future handle
}
```

- `var x = await a.call()` is sugar for `var f = async a.call(); var x = await f`.
- A future that is **never awaited** drops its result. If its handler fails, the actor goes on with its next message (no
  supervision), the future keeps the failure, and at the end of the program it is reported
  on the error output (`a future never awaited failed: <Type>: <message>`) with exit status 1.

The binding type must match the awaited result: awaiting a `future<int32>` into a
`string` is a compile error (`KQC-E240`).

## 41.2 Fan-out: Launch Many, Collect Once

To overlap several calls, launch them all with `async`, collect the futures, then await
them together.

```koloq
var f0 = async worker.process(0)
var f1 = async worker.process(1)
var f2 = async worker.process(2)

var futures: array<future<int32>> = [f0, f1, f2]

var results = await all_responses(futures)   // suspend until every future resolves
```

## 41.3 `all_responses` and `first_response`

The standard library provides two collectors, both awaited with `await`:

| Helper | Result |
|--------|--------|
| `await all_responses(futures: array<future<T>>) -> array<T>` | resolves when **every** future completes, returning the results **in input order**. If futures raise, every future is still waited for, then the exception of the **first failing future in input order** propagates to the caller. |
| `await first_response(futures: array<future<T>>) -> T` | resolves with the result of the **first future in the array** (input order); the remaining futures keep running (their results are dropped). |

```koloq
var g0 = async worker.process(3)
var g1 = async worker.process(4)
var first = await first_response([g0, g1])   // int32, the first future in the array: 6
```

A future is awaited once, by `await` or by a collector: `futures` above, collected by
`all_responses`, cannot be given to `first_response` afterwards. A collector given an array
holding a future already consumed raises an `ActorException` (`invalid or already-consumed
future handle`) before it waits for any, so the other futures of the array can still be
awaited:

```koloq no-check
var used = async worker.process(1)
var done = await used
var fresh = async worker.process(2)
try {
    var both = await all_responses([fresh, used])   // ActorException: used was awaited
} catch (e : ActorException) {
    var late = await fresh                           // fresh was not consumed
}
```

Both are generic over the future's element type and are declared in the `koloq`
standard module, so they are available without an explicit import.

> **Note.** `first_response` gives the result of the *first future in the array*, not of the first
> to complete.

Each collector has a variant with a timeout in milliseconds, `await all_responses(futures,
timeoutMs)` and `await first_response(futures, timeoutMs)`: when the futures do not
complete in time, it raises `ActorTimeoutException` (an `ActorException`).

## 41.4 Degree of Parallelism

`async` overlaps the **caller's** wait, not the **callee's** execution. N futures sent to
a *single* actor instance still run one at a time, because that actor processes one
message at a time. Real parallelism requires the work to land on **distinct
instances** — spawn as many actors as the workload needs (see
[Actor Groups](44-supervision-pools.md#443-actor-groups-explicit-fan-out) for
spreading calls across an array of them).

```koloq
actor class Service extends Actor {
    fn step() -> int32 { return 1 }
}

// Sent to one actor: concurrency of the waits, but the actor runs them serially.
var svc = spawn<Service>()
var a = async svc.step()
var b = async svc.step()

// Sent to two actors: the two steps can truly overlap.
var s1 = spawn<Service>()
var s2 = spawn<Service>()
var c = async s1.step()
var d = async s2.step()
```

## 41.5 Bounding a Wait: `within`

An `await` may end with `within <ms>`: it waits that many milliseconds at most, for an actor
call or for a future. Past it, the `await` raises `ActorTimeoutException`. A call's late
reply is dropped; a future stays valid, and a later `await` of it gives its value. The limit
is an integer expression of milliseconds -- a constant, a variable, a computation.

Without `within`, an `await` of a call keeps the time limit its class's `.actor`
descriptor or `runtime.toml` gives (`call_wait_timeout`, [chapter 44](44-supervision-pools.md)),
an `await` of a future the one `runtime.toml` gives, and each waits without limit only when
none is given; `within` replaces it for one wait.

```koloq
import io
import time

actor class Slow extends Actor {
    fn nap(ms : int32) -> int32 {
        time.sleep(time.Duration.from_millis(cast<int64>(ms)))
        return ms
    }
}

fn main() {
    val s = spawn<Slow>()
    var f = async s.nap(200)
    try {
        var early : int32 = await f within 20
        io.println("in time: {early}")
    } catch (e : ActorTimeoutException) {
        io.println(e.message)                // call timed out after 20 ms (its own limit); chain: the program -> Slow
    }
    var later : int32 = await f              // the same future, still valid
    io.println("later: {later}")             // later: 200
}
```

`within` follows an `await`, or an `async` call with `replyto` (41.6): another `async` call is
bounded where its future is awaited, and
`all_responses` and `first_response` take their own `timeoutMs` (41.3). A negative constant,
or a limit that is not an integer, is refused by the compiler (`KQC-E335`).


## 41.6 Replies as Messages: `replyto`

An actor that sends a message and waits for its reply stays busy meanwhile ([chapter
40](40-messaging-sequencing.md)); one that keeps a future must await it somewhere. A **reply
call** does neither: `async a.m(x) replyto self.k` sends the message and goes on, and the
reply comes back later as a message to the method `k` of the same actor. `k` takes one
parameter, the future of the call, already resolved: `await f` there never waits, and gives
the value or raises the exception of the called handler.

```koloq
import io

class LoadError extends Exception {
    var key : string
    fn init(msg : string, key : string) {
        super.init()
        self.message = msg
        self.key = key
    }
}

actor class Store extends Actor {
    fn load(key : string) -> int32 {
        if key == "" {
            throw LoadError("an empty key", key)
        }
        return key.len()
    }
}

actor class Client extends Actor {
    fn start(s : Store) {
        async s.load("hello") replyto self.loaded
        async s.load("") replyto self.loaded
        io.println("sent")                    // printed first: nothing waits
    }

    fn loaded(f : future<int32>) {
        try {
            var n : int32 = await f           // never waits: the reply is there
            io.println("loaded {n}")          // loaded 5
        } catch (e : LoadError) {
            io.println("failed: {e.message}") // failed: an empty key
        }
    }
}

fn main() {
    val s = spawn<Store>()
    val c = spawn<Client>()
    await c.start(s)
}
```

The reply enters the caller's mailbox when the called handler ends, after the messages that
handler sent the caller. Since nothing waits, two actors may send each other reply calls
without any risk of a deadlock, and a full bounded mailbox never drops a reply. The reply is
an ordinary message of the caller: `onBeforeMessage` and `onAfterMessage` run around it, with
the name of the method `k`.

A handler that returns nothing has no reply to send: a reply call to it is refused
(`KQC-E342`). To learn that the work is done, or that it failed, have the handler return a
value -- its result, or a `bool` -- and `await f` gives it or raises its exception. `within <ms>` bounds the time until the reply: past
it, `k` receives the future failed with `ActorTimeoutException`, and the late reply is dropped.

```koloq
import io
import time

actor class Disk extends Actor {
    fn flush(ms : int32) -> bool {
        time.sleep(time.Duration.from_millis(cast<int64>(ms)))
        return true
    }
}

actor class Writer extends Actor {
    fn start(d : Disk) {
        async d.flush(1) within 1000 replyto self.flushed
        async d.flush(300) within 50 replyto self.flushed
    }

    fn flushed(f : future<bool>) {
        try {
            _ = await f
            io.println("flushed")
        } catch (e : ActorTimeoutException) {
            io.println(e.message)             // call timed out after 50 ms
        }
    }
}

fn main() {
    val d = spawn<Disk>()
    val w = spawn<Writer>()
    await w.start(d)
}
```

A reply call is a statement written in a method of an actor class. Used as a value, it is
refused (`KQC-E342`), as is a method `k` whose parameter does not match what the handler
returns, or a handler that returns nothing:

```koloq no-check
actor class Client extends Actor {
    fn start(s : Store) {
        var f = async s.load("k") replyto self.loaded   // KQC-E342: a statement, it gives no value
    }

    fn save(s : Store) {
        async s.forget("k") replyto self.loaded         // KQC-E342: `forget` returns nothing
    }

    fn loaded(f : future<string>) {                      // KQC-E342 for `load`, which returns int32
    }
}
```

`replyto` is a reserved word. See the spec, 11.3 rule 7 and 11.4 rule 6, for the rules.

### Calling back the caller

An actor whose handler waits (`await`) is busy until the reply comes: if the called actor
needs to ask it something back, the cycle `A -> B -> A` is refused with
`ActorDeadlockException` ([40.6](40-messaging-sequencing.md#406-execution-model)). Koloq has
no reentrant handlers: the way to let the called actor call back is to wait for nothing. The
caller sends a reply call and ends its message, so it is free to answer, and the result
comes back as a message:

```koloq
import io

actor interface PriceList {
    fn price_of(item : string) -> int32
}

actor class Pricing extends Actor {
    fn total(prices : PriceList, items : array<string>) -> int32 {
        var sum : int32 = 0
        for var item in items {
            var price : int32 = await prices.price_of(item)   // Shop waits for nothing: it answers
            sum += price
        }
        return sum
    }
}

actor class Shop extends Actor implements PriceList {
    fn price_of(item : string) -> int32 {
        return item.len() * 10
    }

    fn checkout(p : Pricing) {
        var me : PriceList = self()
        async p.total(me, ["tea", "milk"]) replyto self.totalled
        io.println("asked")                   // printed first
    }

    fn totalled(f : future<int32>) {
        var t : int32 = await f
        io.println("total {t}")               // total 70
    }
}

fn main() {
    val p = spawn<Pricing>()
    val s = spawn<Shop>()
    await s.checkout(p)
}
```

Between `checkout` and `totalled`, `Shop` handles other messages, `price_of` among them: its
fields may change in between, as between any two of its messages. What `totalled` needs from
the request is passed in the call and given back in the result, or kept in a field.

### A gatekeeper

A handler's reply is the value it returns: an actor cannot keep an `await` it received and
answer it later. An actor that hands the work to another and must not wait for it -- to
limit how many calls run at once, say -- answers at once whether it took the request, and
gives the result later by a message to the caller: the sender of the request, cast to the
actor interface it implements to be called back. Such a **gatekeeper** counts the calls in progress, forwards each by a reply call without
waiting, and refuses past its limit:

```koloq
import io
import time

typedef Done struct {
    id : int32,
    value : int32
}

actor class Squarer extends Actor {
    fn run(id : int32, n : int32) -> Done {
        time.sleep(time.Duration.from_millis(50))
        var d : Done = { id: id, value: n * n }
        return d
    }
}

actor interface Requester {
    fn result(value : int32)
}

actor class Gate extends Actor {
    var worker : Squarer = nil
    var running : int32 = 0
    var next_id : int32 = 0
    var callers : map<int32, Requester> = {}

    fn open(w : Squarer) var {
        self.worker = w
    }

    fn submit(n : int32) var -> bool {
        if self.running == 2 {
            return false
        }
        self.running += 1
        self.next_id += 1
        self.callers[self.next_id] = cast<Requester>(self.sender())
        async self.worker.run(self.next_id, n) replyto self.finished
        return true
    }

    fn finished(f : future<Done>) var {
        self.running -= 1
        var d : Done = await f
        var caller : Requester = self.callers[d.id]
        _ = self.callers.remove(d.id)
        caller.result(d.value)
    }
}

actor class Asker extends Actor implements Requester {
    fn ask(g : Gate) {
        for var n in 1..=3 {
            async g.submit(n) replyto self.accepted
        }
    }

    fn accepted(f : future<bool>) {
        var taken : bool = await f
        if not taken {
            io.println("refused: busy")       // the third request
        }
    }

    fn result(value : int32) {
        io.println("result {value}")          // result 1, then result 4
    }
}

fn main() {
    val g = spawn<Gate>()
    g.open(spawn<Squarer>())
    val a = spawn<Asker>()
    await a.ask(g)
}
```

The count is the gate's own field, changed only by its messages: no lock and no shared
counter are needed. The gate's handlers are short, so it stays free for the next request
while the work runs. The caller knows at once that a request was refused and may try later.
A **bounded mailbox** on the gate (`[mailbox] limit` in its `.actor` file,
[44.1](44-supervision-pools.md#a-bounded-mailbox)) is the second guard: when requests come
faster than the gate takes them, a caller gets `MailboxFullException` instead of a mailbox
that grows. A sender that does not implement `Requester` makes the cast raise
`TypeCastException` ([39.8](39-actor-classes.md#398-actor-interfaces)), which its `accepted`
receives: its request is not taken. Here the worker returns the request's number with its
result. A worker that may fail would also need it in its exception, to tell which caller to
warn.

## 41.7 Streams

A future carries one reply. A **stream** carries several: an actor method that returns
`stream<T>` gives its values one by one with `yield`, and the caller reads them with
`for await` as they come.

```koloq
import io

actor class Feed extends Actor {
    fn items(n : int32) -> stream<int32> {
        var i : int32 = 0
        while i < n {
            yield i
            i = i + 1
        }
    }
}

fn main() {
    val f = spawn<Feed>()
    var sum : int32 = 0
    for await var v in f.items(5) within 1000 {
        sum = sum + v
    }
    io.println("sum {sum}")        // sum 10
}
```

- **Calling the method** gives the stream at once, without waiting. Its arguments are
  evaluated and passed then, as for any message, but the method only starts at the first
  read: a stream that is never read costs nothing. A stream that is neither read nor
  discarded is refused (`KQC-E263`); `_ = f.items(5)` opens it and cancels it.
- **`for await var v in s`** waits for each value in turn. `within <ms>` bounds each wait:
  past it, `ActorTimeoutException`, and the stream can still be read. A stream is kept in a
  variable like any value (`val s : stream<int32> = f.items(5)`) and read once.
- **The end.** The method's end, or a `return` without a value, ends the stream once its
  values are read. An exception of the method reaches the reader at the read that follows
  the values given before it.
- **Leaving early** -- `break`, `return`, an exception in the loop -- cancels the stream: the
  values waiting are dropped, and the method's next `yield` raises `CancelledException`.
- **Credits.** At most `credits` values wait for the reader (16 by default); past them, the
  method waits at its `yield`, or the oldest value is dropped. Both are set in the producer's
  descriptor: `[stream] credits = 64`, `when_full = "wait"` or `"drop-oldest"`.
- **While it reads**, an actor handles no other message, as during an `await`; its
  `onBeforeAwait()` runs before each value is waited for.
- A `yield` of a stream may sit in a `try`: the method waits for room in place.

What a stream refuses:

| what | code |
|---|---|
| `stream<T>` as the result of a function, a method of an ordinary class or a lambda | `KQC-E357` |
| `for await` over a value that is no stream; a stream read with `for` alone | `KQC-E358` |
| a stream neither read nor discarded with `_ =` | `KQC-E263` |
| `await` or `async` of a stream's method; a stream of the same actor opened on `self` | `KQC-E297` |
| a stream given to an actor, or returned by a handler | `KQC-E334` |
| `return` with a value in a stream's method | `KQC-E242` |
