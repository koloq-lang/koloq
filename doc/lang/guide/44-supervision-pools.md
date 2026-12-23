# 44. Supervision & Pools

Koloq follows the "let it crash" philosophy: actors fail independently and a
**supervisor** decides whether to restart them. Both supervision and worker pools are
configured **declaratively**, outside the application code — spawning an actor stays a
plain `spawn<T>()`.

## 44.1 Configuration-Based Supervision

Supervision is described in declarative configuration files (TOML), inspired by
systemd, and loaded **automatically** by the VM when an actor is spawned. Application
code contains **no supervision API calls**.

```koloq
actor class InventoryService extends Actor {
    fn checkStock(item: string, qty: int32) -> int32 {
        return 10
    }
}

fn main() {
    // The matching .actor config is loaded automatically — just spawn.
    var inventory = spawn<InventoryService>()
    inventory.checkStock("laptop", 1)
}
```

When `spawn<InventoryService>()` runs, the VM looks for the `.actor` file whose
`[actor].class` is `InventoryService` and applies it (pool, restart policy, mailbox, heap and stack). If none is found, the actor is spawned normally without supervision.

### Where `.actor` files are found

The VM searches two directories, in this order, and uses the first descriptor of the
class it finds:

1. `KOLOQ_RUNTIME_DIR`, if set: the replacements a deployment provides;
2. `runtime/`, next to the program's `.kqx`: the descriptors shipped with it.

In each directory it reads the `.actor` files and those of its sub-directories, one
level down (`runtime/<package>/`, as `koloq` lays them out). The file name is only a
convention: a descriptor is identified by its `[actor].class`, written as in the code.
A class from a module is qualified by the module, `class = "workers.Listener"` for
`Listener` in module `workers`. A replacement replaces the whole file, not single keys.

A descriptor the VM cannot use makes `spawn` throw an `ActorException` whose message
names the file, rather than starting the actor unsupervised:

- the file cannot be read, or a line is not blank, a `#` comment, a `[section]` or
  `key = value` (a comment may also end a line, as in TOML: `max_restarts = 3  # a
  minute`; a `#` inside a quoted string is text);
- `[actor].class` is missing;
- a key the VM reads has a value of the wrong kind or out of its range — a `strategy`,
  `policy` or `backoff` not among those listed below, a number written as a string
  (`max_restarts = "3"`) or negative, a `pool` that is not a pool name — the message
  says what the key must be: `worker.actor: line 9: [restart].backoff must be "none",
  "linear" or "exponential": backoff = "quadratic"`;
- two files of the same directory declare the same class.

Other sections and keys are ignored, so that a descriptor written for a later version
still loads. `koloq build` checks a package's descriptors the same way.

### Example `.actor` configuration

```toml
[actor]
name  = "inventory"          # register in the global actor registry
class = "InventoryService"   # must match the spawned class
pool  = "actors"             # optional: the pool when spawn<T>(pool: ...) names none
call_wait_timeout = "2s"  # optional: an `await` on this class waits at most this long (44.2)
heap_size  = "64M"           # optional: each actor's heap, as `kqvm --heap-size` takes it
stack_size = "256K"          # optional: each actor's stack, as `kqvm --stack-size`

[supervision]
strategy        = "one-for-one"   # one-for-one; one-for-all: every live instance of the class; rest-for-one
max_restarts    = 3
within          = "1min"

[restart]
policy           = "on-failure"    # on-failure (default), always, never — see below
backoff          = "exponential"   # none, linear, exponential
initial_delay    = "1s"
max_delay        = "30s"

[mailbox]
limit     = 1000                   # optional: no bound when absent — see below
when_full = "reject"               # reject (default), wait, drop-oldest
expired   = "run"                  # run (default), drop -- see below
```

### Restart policy

`[restart].policy` says when a supervised actor comes back with a fresh instance — the
`Restart=` of a systemd unit, transposed to actors. A **failure** is a message handler that
throws, or faults, while nobody waits for its reply (next section); a caller that waits
gets the exception instead, and that is not a failure.

| `policy` | After a failure | After `self.stop()` |
|---|---|---|
| `"on-failure"` (default) | restarts | stays stopped |
| `"always"` | restarts | restarts too |
| `"never"` | stopped, as an unsupervised actor (the program's exit code is then 1) | stays stopped |

Stopping the actor from outside, or the end of the program, never restarts it, whatever
the policy. A restart counts against `[supervision].max_restarts` within `within`
and waits for the `[restart].backoff`; past that budget a failure ends the program, and
a stop just leaves the actor stopped. `onRestart` receives what the exception says,
`"<Type>: <message>"` (`"OutOfBoundException"` when it has no message), or
`"actor stopped"` after `self.stop()`. Any other value of `policy` stops the `spawn` with an
`ActorException` naming the file and the line, and `koloq build` refuses it.

### When a message handler fails

When a message handler lets an exception escape (an index out of bounds, a `throw` nobody
catches) or the VM faults while running it, the actor's `onError` hook runs, and what
follows depends on whether someone waits for that message's reply:

- **A caller waits** (`await`, or a future): the exception goes to the caller, raised by its
  `await`, where it can be caught. This is not a crash: the actor stays as it was and goes on
  with its next message — supervised or not.
- **Nobody waits** (a fire-and-forget call, a timer): the actor has **crashed**. A
  supervised actor restarts with a fresh instance (`onRestart`) and keeps receiving its
  messages, unless its [restart policy](#restart-policy) is `never`. An unsupervised one — no `.actor`
  descriptor for its class — is stopped:
  1. the messages still in its mailbox, and those sent to it later, are dropped (`onStop` is
     not called);
  2. an `await` to it throws an `ActorStoppedException`, an `ActorException`, which the
     caller can catch;
  3. what it held and did not close (a connection, a file) is closed at once, and a group
     restart of its siblings does not bring it back;
  4. the rest of the program goes on; the VM reports the crash on its error output
     (`kqvm: error[KQVM-E305]: fatal actor error (actor 1): … (unsupervised)`), and when the program ends its
     exit code is **1**, whatever `main` returned.

```koloq
import io

actor class Worker extends Actor {
    fn parse(s: string) -> int32 {
        return cast<int32>(s)          // throws TypeCastException for "x"
    }

    fn boom() {
        throw Exception()
    }

    fn ping() -> int32 {
        return 1
    }
}

var w = spawn<Worker>()          // no worker.actor in runtime/
try {
    var n = await w.parse("x")        // parse throws: caught here, w keeps running
} catch (e: Exception) { }
w.boom()                          // fire-and-forget, throws: w has crashed and is stopped
try {
    var n = await w.ping()             // raises ActorException: w is stopped
} catch (e: ActorException) {
    io.println("worker is gone")
}
```

The lifecycle hooks `onError` and `onRestart`
(see [Lifecycle & Timers](43-lifecycle-timers.md)) let an actor react when it crashes
and when it is restarted.

### An actor's heap and stack

Each actor has its own heap and its own stack. By default they have the sizes of its
creator's (the program's, `kqvm --heap-size` and `--stack-size`). `[actor].heap_size` and
`stack_size` size them for the actors of one class, in the same form: a number of bytes,
or a number followed by `K`, `M` or `G` (`"64M"`, `"3G"`). A heap is reserved, not
committed: a large one costs only the memory its actor uses. An actor whose heap runs out
fails its message as any failure does: a caller that waits receives the exception, and
otherwise its supervision restarts it on its heap with room again (the crashed instance
and what it held are collected first). A stack too small for a recursion fails the
message the same way.

### A bounded mailbox

By default an actor's mailbox has no bound: a slow actor keeps every message sent to it,
and its memory grows with them. `[mailbox].limit` bounds the messages of its methods that
wait in the mailbox; the lifecycle messages (`init`, `onStart`, `onRestart`, `onStop`) never
count and are never refused. `[mailbox].when_full` says what a message that finds the
mailbox full meets:

| `when_full` | An `await` or an `async` call | A call without a reply | For |
|---|---|---|---|
| `"reject"` (default) | throws `MailboxFullException` when it is made: the message was not handled | dropped and counted | the general case: the caller knows at once |
| `"wait"` | waits for room, then goes on; past its time limit (an `await`'s `within`, else `[actor].call_wait_timeout`, else `runtime.toml`'s), `MailboxFullException` and the message is taken back | the same | slowing a producer down to its consumer's pace |
| `"drop-oldest"` | accepted: the oldest waiting message of a method is dropped, and its own `await` or `async` caller receives `MailboxFullException` | accepted the same way; a dropped one is lost silently | measures, states that replace each other: only the latest counts |

A timer that fires into a full mailbox is dropped and counted. Under `"wait"`, an actor
never waits for room in its own mailbox — it would wait for good: its call is refused
as under `"reject"`; and two actors that would wait for room in each other's mailbox are
a deadlock, refused with `ActorDeadlockException`, as a cycle of `await` is
(`deadlock: A -> B -> A`). A waiting actor gives its thread back while it waits, as on an
`await`. `MailboxFullException` extends `ActorException`: a handler of the latter catches
it too. `lang.actor.info_of(a).mailbox_size()` and `.dropped()` give the messages waiting
and those dropped so far ([chapter 88](88-lang.actor.md)).

A call from another node ([chapter 141](141-net.link.md)) that finds the mailbox full is
refused as it arrives, whatever `when_full` says: the node does not hold the link to wait for
room, and `"drop-oldest"` never drops a message of another node (when only such messages wait,
a new local one is dropped and counted instead). Its caller's
`MailboxFullException` then says how long to wait before calling again, in `retry_after_ms`:
the mean time the actor took to handle a message times the messages waiting, from 100 ms to
30 s (1 s while it handled none). A `MailboxFullException` raised on the caller's own node has
`retry_after_ms` 0. The messages of another node count under the bound as the others do.

### A call past its deadline

An `await ... within` gives the call its deadline (`lang.actor.remaining_ms()` counts it down
in the callee), and so does the deadline of a chain of callers. When the call's message only
begins once its deadline has passed -- behind a slow message, in a busy mailbox -- its caller
has given up already: its `await` raised `ActorTimeoutException`. `[mailbox].expired` says what
becomes of the message:

| `expired` | The message | For |
|---|---|---|
| `"run"` (default) | runs, with no time left: `remaining_ms()` is `0`, and its own `await`s end at once | a handling whose effect must happen once it was asked for |
| `"drop"` | does not run, and is counted in `lang.actor.info_of(a).expired()` | a handling worth nothing late: a quote, a lookup, a refresh |

A call without a reply has no deadline: it always runs. A call whose deadline was given by its
chain of callers is dropped under either value, as a call from another node past its deadline
is, and a future that still waits for it -- the one a reply call (`replyto`) receives --
fails with `ActorTimeoutException` (`call expired before it began`). No `onError` runs and
supervision does not see it, as for a message a full mailbox drops.

```koloq no-check
// needs runtime/ingest.actor: [mailbox] limit = 100, when_full = "reject"
var ingest = spawn<Ingest>()
try {
    var accepted = await ingest.take(record)
} catch (e: MailboxFullException) {
    io.println(e.message)            // `Ingest`: the mailbox is full (100)
}
```

## 44.2 Worker Pools

By default all actors are multiplexed over a **single shared worker pool**. A worker is
busy only while processing a message, and `await` steps suspend as continuations rather
than blocking a worker — so the actor count is bounded by memory, not by OS threads. A
call on a socket that waits ([`net.socket`](81-net.socket.md#813-non-blocking-sockets),
[`net.tls`](104-net.tls.md)) suspends its actor the same way.

Naming a separate pool is an **advanced**, optional choice used for *isolation* of
workload types, not for correctness:

```koloq
actor class Coordinator extends Actor { }
actor class DatabaseRepo extends Actor { }

actor class ImageWorker extends Actor {
    fn process(tile: int32) -> int32 {
        return tile * 2
    }
}

var coordinator = spawn<Coordinator>()                 // default pool
var worker = spawn<ImageWorker>(pool: "compute")       // CPU-bound pool
var repo = spawn<DatabaseRepo>(pool: "blocking")       // blocking-I/O pool
```

The actor class is unchanged; only the spawn location differs. A class's descriptor can
also name its pool (`[actor].pool`): a `spawn` that names none then puts the actor
there, and `spawn<T>(pool: …)` keeps the priority. Pools are declared in
`runtime.toml`, a dedicated runtime-configuration file kept separate from the build
manifest `koloq.toml` — pool sizing is a deployment concern (it varies per machine and
environment) and is not read by `koloq` (its format:
[`runtime-config.md`](../../tools/spec/runtime-config.md)):

```toml
[runtime.pools.compute]
threads = 8
type    = "compute"

[runtime.pools.blocking]
threads = 16
type    = "blocking"
```

### `runtime.toml`

The VM reads `runtime.toml` once, at start, from the file named by
`KOLOQ_RUNTIME_CONFIG` if it is set (a deployment's), else from
`runtime/<program>/runtime.toml` next to the program's `.kqx`, `<program>` being its
file name without the extension (`app.kqx` reads `runtime/app/runtime.toml`) — the
program's own default, which `koloq build` puts there from its package's `runtime/`
([appendix G](appendix-g-koloq.md#runtime-the-actors-descriptors)). Each program of a
directory has its own.
The current directory is not searched. With neither, every pool has one thread per core
and calls have no time limit. Only these keys are accepted:

| Key | Meaning |
|-----|---------|
| `[runtime.pools.<name>]` `threads` | the pool's thread count (a positive integer); the default pool is named `actors`. On the C VM, `--workers` sets the default pool and takes priority |
| `[runtime.pools.<name>]` `type` | a string, descriptive only |
| `[runtime]` `call_wait_timeout` | how long an `await` waits for its reply, a duration (`"30s"`, chapter 76.6); no limit when absent |

A file the VM cannot use stops it before the program runs, with a message that names
the file and the line: an unknown section or key, a value of the wrong kind, a line
that is not `key = value` nor a `[section]`, or a `KOLOQ_RUNTIME_CONFIG` that names no
readable file. A typo in a deployment file is never silently replaced by the defaults.

### Bounding a blocking call

With a limit configured, an `await` whose reply does not come in time throws an
`ActorTimeoutException`, an `ActorException` (message `call timed out after <n> ms (its own limit); chain: ...`), that the caller can catch;
the reply, if it comes later, is dropped. A class's own `.actor` can set its limit,
`[actor].call_wait_timeout`, which takes priority over `runtime.toml`'s for calls
to that class. Waiting on a future (`var v = await f`) uses the `runtime.toml` limit only.
`all_responses`/`first_response` keep their own `timeoutMs` argument. Under the debugger there is
never a limit, so a breakpoint in the callee does not fail its caller.

```koloq
var inventory = spawn<InventoryService>()
try {
    var stock = await inventory.checkStock("laptop", 1)
} catch (e: ActorException) {
    io.println(e.message)            // call timed out after 2000 ms (its own limit); chain: ...
}
```

## 44.3 Actor Groups (Explicit Fan-out)

There is no separate "pooled actor" primitive that silently
stands for several instances. A single `spawn<T>()` always creates exactly **one**
actor, and a reference always identifies exactly that one actor — the same rule
everywhere else in the language, with no special case here. As
[Degree of Parallelism](41-futures.md#414-degree-of-parallelism) explains, real
parallelism needs the work spread across **distinct instances**, since one actor
still runs its messages one at a time. Getting several interchangeable workers is
therefore just spawning several actors and keeping them in an ordinary array —
nothing about the fan-out is hidden behind the reference you call through:

```koloq
fn main() {
    var workers: array<ImageWorker, 4>
    var i: int32 = 0
    while i < 4 {
        workers[i] = spawn<ImageWorker>()
        i += 1
    }

    // 8 tiles, 4 workers: an explicit modulo cursor spreads them round-robin.
    var futures: array<future<int32>> = []
    var tile: int32 = 0
    while tile < 8 {
        val f = async workers[tile % 4].process(tile)
        futures.append(f)
        tile += 1
    }

    var results = await all_responses(futures)    // collect all eight, in input order
}
```

Each `ImageWorker` in the array is an ordinary, independently supervised actor —
the same `.actor` file (matched by class name) applies to every one of them, and a
crash in one is handled by supervision (§44.1's `[supervision].strategy`) exactly
like any other actor of that class: `one-for-all` restarts every live `ImageWorker` --
the live instances of the class, wherever they are held -- on a restart budget the
class shares,
`one-for-one` restarts only the one that crashed, and so on (see
[Lifecycle & Timers](43-lifecycle-timers.md) for the `onRestart`/`onStart` hooks
each one sees). How the array is filled, sized, and indexed — a fixed
`array<T, N>`, a dynamically-sized collection, a modulo cursor, a dedicated
round-robin helper in application code — is ordinary code with no runtime
counterpart to reason about separately.

> Supervision and worker pools remain configured declaratively, outside application
> code (§44.1–44.2). Several interchangeable instances are the explicit array pattern
> above, never a hidden fan-out behind a single reference, which the language
> deliberately never has (`await`/`async`/fire-and-forget are always visible at
> the call site — see [Messaging & Sequencing](40-messaging-sequencing.md)).
