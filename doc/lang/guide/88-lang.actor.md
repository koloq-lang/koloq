# 88. `lang.actor`

`lang.actor` is the **library layer** of the actor model: a programmatic named
registry plus read-only system/pool introspection. The actor model itself —
`actor class`, `spawn<T>`, `await`, `async` — is part of the compiler/VM and covered starting
at [Part X](38-actors-overview.md); `lang.actor` does not redefine any of that, nor
`root`'s implicit `Actor`/`future<T>`/`all_responses`/`first_response`.

```koloq
import lang.actor
```

## 88.1 Named Registry

Register a spawned actor under a name so other code (elsewhere in the program) can find
it without holding a direct reference:

```koloq
import io

actor class MyActor extends Actor {
    private var done : int32 = 0
    fn work() var { done += 1 }
}

var worker : MyActor = spawn<MyActor>()
lang.actor.register("worker-1", worker)
```

```koloq
// ... elsewhere ...
var found : Actor = lang.actor.lookup("worker-1")
io.println("{lang.actor.is_registered(\"worker-1\")}")
_ = lang.actor.unregister("worker-1")
```

| Function | Description |
|---|---|
| `register(name: string, aref: Actor)` | Throws `ActorException` (from [`root`](48-root.md)) if `name` is already taken |
| `lookup(name: string) -> Actor` | Throws `ActorException` if `name` is not registered |
| `is_registered(name: string) -> bool` | |
| `unregister(name: string) -> bool` | Whether a registration was actually removed |

`lookup` gives an `Actor`. To send it the messages of its class, test it with `is`
(§21.1) and cast it: `cast<MyActor>(found)` gives the same reference typed as
`MyActor`, and throws `TypeCastException` when the actor is of another class.

```koloq
if found is MyActor {
    var worker : MyActor = cast<MyActor>(found)
    worker.work()
}
```

An actor can also be found under its contract instead of its class: `find<I>(name)` gives it
as the actor interface `I`, and `has(name)` says whether an actor alive has the name.

```koloq no-check
lang.actor.find<I is actor interface>(name: string) -> I  // ActorException: no such name, or stopped
                                                           // TypeCastException: its class does not implement I
lang.actor.has(name: string) -> bool
```

```koloq
import io
import lang.actor

actor interface Greeter {
    fn greet(who : string) -> string
}

actor class Polite extends Actor implements Greeter {
    fn greet(who : string) -> string {
        return "hello " + who
    }
}

fn main() {
    lang.actor.register("polite", spawn<Polite>())
    if lang.actor.has("polite") {
        var g : Greeter = lang.actor.find<Greeter>("polite")
        var s : string = await g.greet("you")
        io.println(s)                       // hello you
    }
}
```

## 88.2 Introspection

```koloq no-check
lang.actor.alive(aref: Actor) -> bool
lang.actor.info_of(aref: Actor) -> ActorInfo

export class ActorInfo {
    fn class_name() -> string
    fn registered_name() -> string   // "" if not registered
    fn is_alive() -> bool
    fn pool() -> string              // owning pool name ("actors": the default pool)
    fn mailbox_size() -> int32       // messages waiting, those waiting for room included
    fn dropped() -> int64            // messages dropped because the mailbox was full
    fn expired() -> int64            // calls dropped because their deadline passed before they began
    fn mailbox_limit() -> int32      // the mailbox's bound, 0 when it has none
    fn waiting_for_room() -> int32   // senders blocked by a full mailbox under "block"
    fn last_served() -> int64        // when it last began a message, ms since the epoch (0: never)
    fn heap_used() -> int64          // bytes of its live objects
    fn heap_size() -> int64          // its heap's size, its quota
    fn timer_count() -> int32        // its armed timers
}

lang.actor.heaps_held() -> int32    // actors whose heap is still held, `main` aside
lang.actor.set_mailbox_limit(class_name: string, limit: int32) -> bool
lang.actor.sent_waiting(aref: Actor) -> int32   // messages it sent, not run yet
```

An actor's heap is held while it can still run: every actor that is not stopped, and a
stopped one until the message it was running ends. Then the heap goes back to the system,
not at the end of the program, so a program that starts and stops actors one after the
other -- one per request, per document, per version -- keeps a bounded memory.
`heaps_held()` shows it: it counts the heaps still held, and stays flat while the
program turns actors over. A message sent to a stopped actor still fails with an
`ActorException`; a stopped actor is never restarted.

`mailbox_size()` and `dropped()` read a bounded mailbox
([chapter 44](44-supervision-pools.md#a-bounded-mailbox)): the messages waiting when the
snapshot was taken, and those dropped since the actor was spawned — calls without a reply
refused, the oldest replaced under `"drop-oldest"`, timer firings. Both are 0 for an actor
whose mailbox has no bound. `expired()` counts the calls dropped because their deadline passed
before they began ([chapter 44](44-supervision-pools.md#a-call-past-its-deadline)).

`mailbox_limit()` is the bound itself, and `waiting_for_room()` the senders a full mailbox
holds back under `"block"`: a count that grows while the actor falls behind. `last_served()`
is when the actor began its last message (its start included), in milliseconds since the
Unix epoch on the program's clock (virtual under `kqvm --deterministic`): compared with the
time now, it tells an actor stuck in one message from one that is only slow.

`heap_used()` and `heap_size()` tell how full an actor's heap is: the bytes of the objects
it holds, allocated and not freed yet (`lang.gc`'s count, read while the actor runs: a
statistic), and the heap's size, the quota `--heap-size` or its descriptor gave it.
`timer_count()` counts the timers it has armed (`scheduleTimer`, `scheduleOnce`,
`scheduleAt`), not the deadlines of its `await`s. `sent_waiting(aref)` counts the messages
the actor sent that still wait in a mailbox, those waiting for room included: what it has in
flight. It walks every mailbox as it is read, so it is a call of its own rather than part of
the snapshot. All four read 0 for an actor that is gone.

```koloq no-check
var info : lang.actor.ActorInfo = lang.actor.info_of(w)
io.println("heap {info.heap_used()}/{info.heap_size()} B, {info.timer_count()} timers")
io.println("sent, not yet run: {lang.actor.sent_waiting(w)}")
```

`set_mailbox_limit(class_name, limit)` sets the bound of a class's mailbox in place of its
descriptor's `[mailbox] limit` ([chapter 44](44-supervision-pools.md#a-bounded-mailbox));
the descriptor's `when_full` stays. Every instance of a class has the same bound, so it is
set before the first one: it answers `false`, and changes nothing, once the class has an
instance, when the class has no descriptor (`runtime/<class>.actor`), or when `limit` is
less than 1.

### Listing the actors

```koloq no-check
lang.actor.list() -> array<Actor>   // the actors alive, `main` aside, in the order of their creation
```

A snapshot: an actor may stop, or another start, as soon as the array is returned. An
element is an `Actor`; `cast<C>(a)` gives back its class, and throws
`TypeCastException` when the actor is of another one. **Who may list the actors is not
restricted in this version.**

### Stopping an actor from outside

```koloq no-check
lang.actor.stop(aref: Actor) -> bool   // false: already stopped, or asked to
```

`stop` ends the message the actor is running at its next call or loop iteration — no
`catch` or `finally` of it runs — and wakes and ends a message waiting in an `await` or a
long native; that message's caller and the calls waiting in the mailbox receive
`ActorStoppedException`; then the actor's timers are cancelled and its `onStop` runs, as
for its own `stop()` ([chapter 43](43-lifecycle-timers.md#stopping)). It is never restarted.
An object the ended message held is released as any garbage is: a native resource (a file,
a socket) is closed by its finalizer at the next collection, at the latest when the stopped
actor's heap is given back. An actor that stops itself this way finishes its current message
first. **Who may stop an actor is not restricted in this version**: any code holding a
reference can.

## 88.3 Pool Introspection

Read-only visibility into actor pools created via
[Supervision & Pools](44-supervision-pools.md):

```koloq no-check
lang.actor.pool_names() -> array<string, 0>
lang.actor.pool_size(name: string) -> int32   // throws ActorException if the pool doesn't exist
```

## 88.4 Watching an Actor

An actor can be told when another is gone: stopped, or failed and not restarted by its
supervision. Its class implements the actor interface `lang.actor.Watcher`, and
`lang.actor.watch` makes it watch an actor:

```koloq no-check
enum GoneReason { STOPPED = 1, FAILED = 2, DESTROYED = 3, DETACHED = 4, LOST = 5 }
struct Gone { actor : Actor, mark : int64, reason : enum GoneReason, detail : string }
actor interface Watcher { fn gone(event : struct Gone) }

lang.actor.watch(watcher: Watcher, target: Actor) -> int64   // the mark of this watch
lang.actor.unwatch(mark: int64) -> bool                      // false: unknown, told, or ended
```

`gone` arrives **once** per watch, after every message the actor gone sent the watcher, and
it is never refused by a bounded mailbox. `sender()` is `nil` in it, and `detail` is empty.
An actor already gone is told at once. After `unwatch`, no `gone` of the mark runs, even one
already waiting in the mailbox. Any actor may make another watch, `main` included; any actor
holding the mark may end the watch.

```koloq
import io
import time
import lang.actor

actor class Supervisor extends Actor implements lang.actor.Watcher {
    var lost : int32 = 0

    fn gone(event : struct lang.actor.Gone) var {
        if event.reason == lang.actor.GoneReason.STOPPED {
            self.lost = self.lost + 1
        }
    }

    fn count() -> int32 {
        return self.lost
    }
}

actor class Worker extends Actor {
    fn run() -> int32 {
        return 1
    }
}

fn main() {
    val boss = spawn<Supervisor>()
    val w = spawn<Worker>()
    var mark : int64 = lang.actor.watch(boss, w)
    _ = lang.actor.stop(w)
    time.sleep(time.Duration.from_millis(100))
    var lost : int32 = await boss.count()
    io.println("mark {mark}: {lost} worker gone")
}
```

Koloq gives `STOPPED` and `FAILED`. A system that manages actors outside the process (another
node, a bus) gives the three others, and says more in `detail`: `DESTROYED`, the actor will
never exist again; `DETACHED`, it left the system that made it reachable; `LOST`, the place it
ran on disappeared, with no takeover. A watcher that reads the reason provides for them, or
keeps a default:

```koloq
import io
import lang.actor

fn why(reason : enum lang.actor.GoneReason) -> string {
    var text : string = "gone"
    match (reason) {
        lang.actor.GoneReason.STOPPED: text = "stopped"
        lang.actor.GoneReason.FAILED: text = "failed"
        lang.actor.GoneReason.LOST: text = "lost with its node"
        _: text = "no longer reachable"
    }
    return text
}

fn main() {
    io.println(why(lang.actor.GoneReason.FAILED))
    io.println(why(lang.actor.GoneReason.DETACHED))
}
```


## 88.5 Limited Actors

A **limited** actor is refused what touches the system or the whole process: it computes, sends
messages and creates actors, but a native of a class its mask refuses raises
`CapabilityException` ([`kqvm` §7](../../tools/spec/kqvm.md#7-limited-actors-and-programs)). A host runs the code it does not trust so. A mask refuses
**classes of natives**, and natives by their number:

```koloq no-check
enum NativeClass { SERVICE = 1, SYSTEM = 2, PROCESS = 3 }

lang.actor.Mask.refusing(classes: array<enum NativeClass>, refused: array<int32> = [], allowed: array<int32> = []) -> Mask
mask.refuses(c: enum NativeClass) -> bool
lang.actor.spawn_limited<T>(mask: Mask, spawner: fn() -> T) -> T
lang.actor.limits() -> array<enum NativeClass>   // the calling actor's
lang.actor.is_limited() -> bool
```

| class | its natives |
|---|---|
| `SERVICE` | the time, randomness, the log: what a host always grants |
| `SYSTEM` | the console and files, the environment, processes, the network |
| `PROCESS` | exiting, dynamic libraries, the FFI, the collector's control, the actors' administration; and the writing of a module's global that is not a constant |

The natives that touch nothing outside the process (text, collections, `math`, `crypto`,
`serialize`...) are of no class: no mask refuses them. `refused` adds natives by their number,
`allowed` takes some back from a class refused.

`spawn_limited` runs `spawner`, whose first `spawn` creates its actor under the mask. The mask is
**for life**: the actor never loses it, and every actor it creates has at least its mask. The
mask is withdrawn when `spawner` returns or raises, so no other `spawn` is limited by mistake. A
mask lives as long as the process: make one, and create the actors of one kind under it.

```koloq
import io
import fs
import lang.actor

actor class Plugin extends Actor {
    fn probe() -> string {
        try {
            _ = fs.is_file("/")
            return "files allowed"
        } catch (e : CapabilityException) {
            return "files refused"
        }
    }

    fn sum(a : int32, b : int32) -> int32 {
        return a + b
    }
}

fn main() {
    var sandbox : lang.actor.Mask = lang.actor.Mask.refusing([lang.actor.NativeClass.SYSTEM, lang.actor.NativeClass.PROCESS])
    var p = lang.actor.spawn_limited<Plugin>(sandbox, || -> Plugin { spawn<Plugin>() })
    var probe : string = await p.probe()
    var sum : int32 = await p.sum(2, 3)
    io.println("{probe}, sum {sum}")   // files refused, sum 5
}
```

**What it costs.** A limited actor cannot print when its mask refuses `SYSTEM` (the console is of
that class): it answers, and an actor that is not limited prints. Under `PROCESS`, it cannot write
a module's global that is not a constant, nor reach a `var` struct of a module, nor list, find or
stop the actors of the process. `limits()` and `is_limited()` see the classes; a mask that refuses
natives by number only is not seen there. A program can also be run limited entirely:
`kqvm --limit system,process`.

## 88.6 The Call Context and Cancelling a Call

```koloq no-check
lang.actor.context_set(key: string, value: string)      // for the messages sent from now on
lang.actor.context_get(key: string, default: string) -> string
lang.actor.context_has(key: string) -> bool
lang.actor.cancel<T>(f: future<T>) -> bool               // false: the reply had already come
lang.actor.cancelled() -> bool                           // the current call was cancelled
lang.actor.remaining_ms() -> int64                       // ms before its deadline; -1: none
class lang.actor.ContextException                        // a value context_set refuses
class CancelledException extends ActorException           // in root
```

A message carries a **call context**: a few values -- a request id, a user, a trace -- that
travel with the messages it sends, from actor to actor, without being passed as arguments.
`context_set` sets one for the messages the current one sends from then on; the actors they
reach read it with `context_get`, and carry it on to the messages they send in turn -- to an
actor of another node too ([chapter 141](141-net.link.md)), with its cancellation. The
context holds 8 values at most, each key and each value of 256 bytes at most, and takes no
empty key nor empty value: `""` is what `context_get` gets for a key it does not have, so
`context_has` and the default of `context_get` tell an absent key apart. A value refused
raises `ContextException`.

`cancel(f)` cancels the call `f` waits for: its `await` raises `CancelledException`. If the
call still waits in its callee's mailbox, it never runs. If it runs, it is not interrupted: it
sees the cancellation at its next `await` (which raises `CancelledException`) and through
`cancelled()`, and so do the calls it made. Once the reply came, `cancel` does nothing and
answers `false`.

`remaining_ms()` gives the milliseconds left before the **deadline** of the current call,
rounded down: `0` once it has passed, `-1` when the call has none. A call that comes from
another node brings one, the time limit of the `await` that sent it, and the calls its message
makes inherit it: no wait of theirs lasts past it ([spec 11.8](../spec/11-actors.md) rule 2).
A call of one node, a message sent without waiting for its reply and the program itself have
none. A long message reads it to do less, or to give up, before its caller stops waiting.

```koloq no-check
actor class Search extends Actor {
    fn run(query : string) -> string {
        io.println("request {lang.actor.context_get("request-id", "-")}")
        for var shard in self.shards {
            if lang.actor.cancelled() {
                return ""                 // nobody waits for the answer any more
            }
            // ... search the shard ...
        }
        return "found"
    }
}

lang.actor.context_set("request-id", "r-42")
var f : future<string> = async search.run("koloq")
if too_late {
    _ = lang.actor.cancel(f)
}
try {
    var r : string = await f
} catch (e : CancelledException) {
    io.println("cancelled")
}
```

## 88.7 The Node's Arrival Policy

```koloq no-check
lang.actor.hold_arrivals(aref: Actor)                  // its messages wait outside its mailbox
lang.actor.release_arrivals(aref: Actor) -> int32      // they enter, in order; how many
lang.actor.refuse_arrivals(sender: Actor, target: Actor)                 // for good
lang.actor.refuse_arrivals(sender: Actor, target: Actor, for_ms: int64)  // for that long
lang.actor.allow_arrivals(sender: Actor, target: Actor)
class ArrivalRefusedException extends ActorException    // in root
```

The runtime of a node decides which messages reach its actors, before their mailboxes; the
VM applies these rules itself, on the sender's side, without running any code of the program.

- **Holding an actor**: while it is held, the messages sent to it wait outside its mailbox,
  in order, without a time limit and outside its bound, and their callers wait for their
  replies as usual. `release_arrivals` lets them in, in order, and schedules the actor: they
  count in its bound from then on, but are never refused for it, since they were admitted when
  held. It is for an actor the node puts to sleep -- an upgrade, a move -- and wakes again.
- **Refusing a sender**: `refuse_arrivals(sender, target)` refuses the messages `sender` sends
  to `target`, for good or for `for_ms` milliseconds (on the program's clock); `nil` on either
  side means every actor. A call waited for raises `ArrivalRefusedException`; a call without a
  reply is dropped and counted in the target's `dropped()`. A new refusal of the same pair
  replaces the old one; `allow_arrivals` lifts it.

```koloq no-check
lang.actor.hold_arrivals(worker)            // during its upgrade
// ... replace its code ...
var n : int32 = lang.actor.release_arrivals(worker)
lang.actor.refuse_arrivals(nil, legacy)     // nothing reaches legacy any more
lang.actor.refuse_arrivals(noisy, db, 5000) // noisy may not call db for 5 s
```

The four functions are of the class `process` of a mask ([88.5](#885-limited-actors)): a
limited actor cannot change the node's policy (`CapabilityException`).

## 88.8 Who a Message Comes From

```koloq no-check
lang.actor.call_origin() -> struct lang.actor.CallOrigin
struct lang.actor.CallOrigin {
    kind : int32            // 1 actor, 2 program, 3 client, 4 operator, 5 runtime
    package : string        // the package of the code that sent it
    application : string    // its application, "<namespace>/<application>"
    signer : string         // the signer of that package
    level : string          // its level of trust
    namespace : string      // the namespace of the sender
    node : string           // the node it left from
    actor_url : string      // the URL of the actor that sent it, when bound to one
    principal : string      // the user a link proved
    user : string           // the end user it acts for
    user_namespace : string // that user's namespace
}
```

`call_origin()` says who the current message comes from, as the runtime established it: the code of
the program does not write it. A message the program sends from its main code comes from the program
(`2`); one an actor sends, from that actor (`1`), with its URL when it is bound to one
([`net.link.bind`](141-net.link.md#1413-actors-by-their-identity)); a timer's firing, the news of a
watch, `init` and `onStart` come from the runtime (`5`). In `onBeforeMessage` and
`onAfterMessage`, it is the caller of the message they run around; outside any message, the
program. Its `package` and `namespace` are what the program gave once with
[`net.link.identity`](141-net.link.md#1415-a-participant), empty before; its `node` is the node's
or the participant's identity.

A call from another node keeps the caller its node wrote. Two of its fields are **proven** by the
link: `node`, which must be the link's peer, and `principal`, the user the link proved, never what
the other node wrote -- on a link between two programs of one machine, the user of the system the
other runs as (its number on POSIX, its SID on Windows); under TLS, empty, since the certificate
proves the node and no user. The others -- `kind`, `package`, `application`, `namespace`,
`actor_url` -- are what the other node **declares**: its runtime writes them, but this node cannot
check them. A rule that trusts them trusts that node. `signer`, `level`, `application`, `user` and
`user_namespace` are empty in this version.

When the actor that sent it is bound, `self.sender()` is a reference to it, by its `actor_url` and
the epoch it was bound at, through which the receiver can answer it: `cast<Client>(self.sender())`
types it, and it is the reference `net.link.remote` gives for the same URL and epoch. Its URL is
declared too: the reference goes by the link of the node that sent it, and reaches only what that
node serves.

```koloq
val who : struct lang.actor.CallOrigin = lang.actor.call_origin()
io.println("{who.kind} '{who.actor_url}'")   // prints 2 ''
```

## 88.9 The Call Id and the Trace of a Message

```koloq no-check
lang.actor.message_id() -> string
lang.actor.trace_id() -> string
lang.actor.trace_begin(traceparent : string, tracestate : string) -> bool
```

`message_id()` is the **call id** of the current message: 128 bits written as 32 lowercase
hexadecimal digits, which no other call shares. Every call has one, a call without a reply too; a
call from another node keeps the one its sender drew, even when it was sent again after the actor
moved, and a call is never given the id of the message it was sent from. A handling that has an
effect outside the program -- a payment, a mail -- keys it on the call id and the caller together
(`call_origin()`), so that a call sent twice has its effect once: the call id alone is what the
caller says, and two callers may give the same. In `onBeforeMessage` and `onAfterMessage`, it is
the id of the message they run around. It is `""` outside a message, for a signal and for a
lifecycle message (`init`, `onStart`, `onStop`, `onRestart`).

`trace_id()` is the trace the current message belongs to, as W3C Trace Context names it: the 32
digits of its trace id, `""` outside any trace. The runtime never begins a trace. The program's main
code takes one with `trace_begin` -- the trace an entry receives from its client, for instance --
and every call it sends from then on carries it, under a span of its own, and so do the calls those
make, in the program and over links to other nodes. A timer's firing and a signal carry none.
`trace_begin` returns `false` in an actor -- a handling never sets the trace of what it sends --
and for a `traceparent` that is not of the form `00-<32 hex>-<16 hex>-<2 hex>`, in lower case and
with neither id all zeros; the trace held before stays then.

```koloq
io.println("'{lang.actor.message_id()}' '{lang.actor.trace_id()}'")   // prints '' ''
val taken : bool = lang.actor.trace_begin("00-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-01", "")
io.println("{taken} {lang.actor.trace_id()}")   // prints true 4bf92f3577b34da6a3ce929d0e0e4736
```

An `await ... within` also gives its callee a **deadline**: `remaining_ms()` there counts down from
the limit, or from what is left of the caller's own deadline when that ends sooner -- a nested call's
deadline only shortens. A plain `await` passes on the caller's deadline alone, and a call without a
reply none; `within 0` gives a deadline of 1 ms. A message whose caller stopped waiting
before it began still runs (41.5), with no time left: `remaining_ms()` is `0`, and its own `await`s
end at once.

An image in progress of an actor (the image format's section 7) does not hold the call id or the
trace of the message the actor was parked in: an actor made again from it finishes that message
under a new call id, drawn when first read, and outside any trace.

---

## Example Demonstrator

A complete, runnable demonstrator program is available in [`doc/lang/demo/vm_actor/`](../demo/vm_actor/):
- [`main.kq`](../demo/vm_actor/src/main.kq)
- [`README.md`](../demo/vm_actor/README.md)

---

Continue to [`lang.dynlib`](89-lang.dynlib.md).
