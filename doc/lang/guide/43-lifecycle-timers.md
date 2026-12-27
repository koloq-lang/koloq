# 43. Lifecycle & Timers

Every actor inherits a set of **lifecycle hooks** and **timer operations** from the
`Actor` root. Hooks let an actor react to its own creation, shutdown, errors, and
restarts; timers let an actor do work autonomously.

## 43.1 Lifecycle Hooks

The hooks are virtual methods on `Actor` with empty default bodies. An actor overrides
only the ones it needs.

| Hook | Called |
|------|--------|
| `onStart()` | after spawn, before the first message |
| `onStop()` | when the actor stops: `self.stop()`, `lang.actor.stop`, or the end of the program — not after a crash ([44.1](44-supervision-pools.md#when-a-message-handler-fails)) |
| `onError(error: pointer<Exception>)` | when a message handler raises |
| `onRestart(reason: string)` | after a restart by a supervisor |
| `onTimer(name: string)` | when a scheduled timer fires |
| `onBeforeMessage(method: string)` | before each message handler runs |
| `onAfterMessage(method: string, ok: bool)` | after each handler (`ok = false` if it raised) |
| `onFailure(method: string, sender: Actor, awaited: bool)` | for each message that fails, after `onError`, before the supervision decides |
| `onBeforeAwait()` | before each `await` of the actor waits |
| `onActivate()` | when the actor is made again from an image, before the messages that waited |
| `onPassivate()` | before the actor sleeps or moves -- not called in this version, which has neither |

```koloq
actor class MyActor extends Actor {
    override fn onStart() {
        io.println("starting")     // setup: open connections, start timers
    }

    override fn onStop() {
        io.println("stopping")     // cleanup
    }

    override fn onError(error: pointer<Exception>) {
        io.println("crashed")
    }
}
```

An override must match the inherited signature exactly (`KQC-E272`) — for example
`onTimer(name: string)`, not `onTimer(id: int32)`.

`onActivate` and `onPassivate` are for an actor that leaves its place and comes back: it is
made again from an image of its state, it wakes up, it moves to another node. `onActivate`
rebuilds what the image does not keep (its `transient` fields, given their initial values
again), `onPassivate` lets go of it. An actor made again from an image (`serialize`'s actor
image) runs `onActivate` before the messages that waited for it; an actor that starts runs
`onStart`, not `onActivate`. This version has no sleep nor move, so `onPassivate` is not
called yet; an actor may already redefine it. Two more names are kept for hooks of a
later version, `onUpgrade` and `onSignal`: an actor class or an actor interface does not
name a method after them (`KQC-E350`).

### Execution order

```
1. spawn<MyActor>()
2. -> constructor (init), if any
3. -> onStart()
4. -> ready to receive messages
5. loop:  onBeforeMessage() -> handler -> onAfterMessage()   (a handler that raises: onError(), then onFailure())
6. -> onStop() when it stops
7. -> if restarted: onRestart() then back to step 4
```

`onBeforeMessage` and `onAfterMessage` wrap every message the mailbox delivers (step 5): an
ordinary message, the reply of a reply call, a timer's `onTimer`, the `gone` of a watched
actor and the method that receives a system signal. They never wrap `onStart`, `onStop`,
`onRestart` or `onError`. `method` is the handler's compiled name,
`Counter@increment` for `increment` of `Counter`. An `onBeforeMessage` that raises fails
the message as the handler would have: the handler does not run, `onError` and
`onAfterMessage(method, false)` do, and the caller of an `await` gets the exception.

These hooks are part of the message they serve, as `onError` and `onFailure` are: one of
them may `await`, and the actor then waits with that message as it would in its handler.
The next message starts only once `onAfterMessage` ended, and the caller of an `await` gets
its reply after it.

In each of these hooks, `self.sender()` is the sender of the message it serves, the one its
handler sees: a hook can log who called, or refuse a caller before the handler runs. It is
`nil` for a message no actor sent; for a message from another node, a reference to the actor
that sent it when that actor is bound to an identity, `nil` otherwise; either way,
`lang.actor.call_origin()` names the node it came from
([88.8](88-lang.actor.md#888-who-a-message-comes-from)).

`onFailure` runs for every message that fails -- an exception its handler does not catch,
or a fault of the VM -- after `onError` and before the supervisor decides
([44.1](44-supervision-pools.md#when-a-message-handler-fails)). `method` names the message
as `onBeforeMessage` does (`Counter@increment`), `sender` is the actor that sent it (`nil`
for a timer or a lifecycle message), `awaited` says whether a caller waits for its reply.
What it raises is ignored. It is the place to count failures or log them with their sender:

```koloq
import io

class Negative extends Exception {
    fn init() {
        super.init()
        self.message = "negative"
    }
}

actor class Fragile extends Actor {
    fn init() { }

    override fn onFailure(method : string, sender : Actor, awaited : bool) var {
        io.println("failed: {method} awaited={awaited}")
    }

    fn work(n : int32) -> int32 {
        if n < 0 {
            throw Negative()
        }
        return n
    }
}

fn main() {
    val f = spawn<Fragile>()
    try {
        _ = await f.work(-1)
    } catch (e : Exception) {
        io.println("caller: {e.message}")
    }
}
```

`onBeforeAwait` runs on the actor before each of its waits: an `await` on a call (with
`within` or not), on a future, on `all_responses` or `first_response` -- once for a
collector. It does not run before an `async`, nor before a call without a reply. An `await`
inside the hook waits as any other and does not call the hook again. What the hook raises
comes out of the `await` in its place: the call is not made, and a `try` around the `await`
catches it -- a way to refuse to wait, for instance once the actor is shutting down.

## 43.2 Built-in Operations

`Actor` exposes concrete operations, called via `self`:

```koloq no-check
self()         -> Worker   // this actor's own reference, of its own class
self.self()    -> Worker   // the same, written through `self`
self.sender()  -> Actor    // the sender of the current message: nil when no actor sent it (a timer)
self.stop()                // graceful self-stop
```

These return values synchronously (they are VM operations, not messages), so they are
used with a plain `=`. `self()` is typed with the class of the actor (here `Worker`):
the reference can be kept in a field of that class and messages sent through it; it is
also an `Actor`:

```koloq
actor class Worker extends Actor {
    var me : Worker
    fn remember() var {
        self.me = self()          // Worker
        var any : Actor = self()  // an Actor too
    }
}
```

They act on the actor that runs the handler, and are therefore called on `self` only:

```koloq no-check
other.stop() // error: 'stop' is a built-in operation of an actor: it is called on `self`
```

To stop another actor, call `lang.actor.stop(other)` ([chapter 88](88-lang.actor.md)), or
send it a message whose handler calls `self.stop()`.

### Stopping

`self.stop()` asks the actor to stop; the handler that calls it runs to its end, and its
reply, if any, is delivered. Then:

1. the timers of the actor are cancelled;
2. the messages still waiting in its mailbox are dropped — a caller waiting for the
   reply of one receives an `ActorStoppedException` (an `ActorException`);
3. `onStop()` runs, as the last code of the actor;
4. the actor is stopped: every message sent to it from then on is dropped the same way.

`lang.actor.stop(a)`, from another actor or from `main`, does not wait for the handler:
the message `a` is running ends at its next call or loop iteration, with no `catch` and no
`finally` running, and a message waiting (an `await`, a long native such as `time.sleep`)
is woken and ended the same way; its caller receives `ActorStoppedException`. Steps 1 to 4
follow, `onStop` running on a clean stack. An actor stopped this way is never restarted,
whatever its `[restart].policy`.

```koloq
actor class Job extends Actor {
    private var done : int32 = 0

    fn step() var -> int32 {
        done += 1
        if done == 3 {
            self.stop()            // after this handler: onStop, then stopped
        }
        return done
    }

    override fn onStop() {
        io.println("job finished")
    }
}
```

When an actor stops, its heap is given back at once: a connection, a TLS session, a file
or a child process that its objects still hold without having closed it is closed then,
while the program goes on. The same holds for an actor that fails and is not restarted
([44](44-supervision-pools.md)). An actor that goes on and simply forgets such an object
closes it only at the next collection of its heap, which comes late for an actor that
allocates little. Close what you open at a known point, with `close()` or `using` (a method
of an actor class, shown alone):

```koloq no-check
fn log(line : string) {
    // closed when the block ends, even on an exception
    using (f = io.file.open(self.path, enum io.file.FileMode.APPEND)) {
        _ = f.write(line)
    }
}
```

An actor with a periodic timer keeps the program alive: stopping it (or cancelling the
timer) is what lets the program end. At the end of the program, every actor still alive
runs `onStop()`.

The end of the program is not the return of `main`: it is the moment when, `main` having
returned, no message is waiting or running, no timer is armed and no delayed restart is
pending. The timers are then stopped for good, and `onStop()` runs.

`onStop()` is the last code of an actor. A timer scheduled there (`scheduleTimer`,
`scheduleOnce`) is **ignored**: nothing is left to serve it. This holds for both ways an
actor stops, `self.stop()` and the end of the program.

```koloq
actor class Late extends Actor {
    override fn onStop() {
        self.scheduleOnce("late", 50) // ignored: onTimer("late") never runs
    }
}
```

## 43.3 Timer API

Timer operations are methods inherited from `Actor`, called via `self`:

```koloq no-check
// Periodic timer (repeats every intervalMs)
self.scheduleTimer(name: string, intervalMs: int64)
// ... the first call after initialDelay, the next ones every intervalMs
self.scheduleTimer(name: string, intervalMs: int64, initialDelay: int64)

// One-shot timer (fires once after delayMs)
self.scheduleOnce(name: string, delayMs: int64)

// One-shot timer at an instant, in milliseconds since 1970 (UTC)
self.scheduleAt(name: string, atMs: int64)

// Cancel
self.cancelTimer(name: string)
self.cancelAllTimers()

// Query
self.hasTimer(name: string) -> bool
```

When a timer fires, the runtime calls `onTimer(name)` with the timer's name.

A cancel stops the deadlines to come, not a firing already sent: a firing due before
`cancelTimer` runs (waiting in the mailbox behind the message that cancels) still runs, once
for a periodic timer. A handler that must ignore it keeps its own flag, set where it cancels.

A restart by a supervisor cancels the timers the crashed instance armed: none of their firings
reaches the fresh instance, which arms its own again, in `onStart` or `onRestart`.

A periodic timer keeps the grid it was armed on: when a firing comes late (a busy actor, an
actor made again from its image), the next one is due at the first deadline of the grid after
it, and the periods it missed fire once. A periodic timer has at most one firing waiting in the
mailbox: an `onTimer` that takes longer than the period does not pile firings up, and the
other messages of the actor wait behind one firing at most, not behind every period missed.

A timer never fires before its delay, and fires a little after it: the timer thread wakes when
the system wakes it, some 2 ms late on macOS for a timer of 10 ms, as any thread that sleeps
does. A test of a timer moves the bench's clock with `test.clock` rather than measuring that
delay ([95](95-test.md)).

A timer is named by a string literal: the name is part of the operation, not a value
computed when the program runs.

```koloq no-check
self.scheduleOnce("retry", 500) // OK
self.scheduleOnce(label, 500) // error: A timer name is a string literal
```

A delay is an `int64` of milliseconds: a timer of a month (`2592000000`) is as good as one
of a second. A delay of 0 or less fires at once.

**Writing a time.** `time.span` reads a duration as systemd.time(7) writes one, in
milliseconds: `time.span("5day 20s")`, `time.span("1h 30min")` ([76](76-time.md)).
`scheduleAt` takes an instant: `datetime.instant` reads one (`"2026-12-01 09:00
Europe/Paris"`, `"tomorrow 09:00"`, `"+3h"`), and a `datetime.CalendarEvent` gives the next
instant of an event (`"Mon..Fri 08:00"`, `"*-*-01 00:00:00"`, `"daily"`) after another
([77](77-datetime.md)). The instant becomes a delay when the timer is armed: a later change
of the wall clock does not move it, and an instant already past fires at once. Instants
already past fire in their own order, the oldest first, whatever order they were armed in,
even when the actor works for a while between the two `scheduleAt` calls. An instant already
past has fired when `scheduleAt` returns: `cancelTimer` does not stop it, and `hasTimer` is
false.

A recurring event is armed again in `onTimer`, one line; the VM keeps no calendar. This
actor reports every working day at 08:00 (it waits for the clock, so it is not run here):

```koloq no-check
import datetime
import time

actor class Reporter extends Actor {
    private var event : datetime.CalendarEvent = datetime.CalendarEvent.parse("Mon..Fri 08:00 Europe/Paris")

    override fn onStart() var {
        self.scheduleAt("report", event.next_after(time.now().since_epoch().as_millis()))
    }

    override fn onTimer(name : string) var {
        // ... the report ...
        self.scheduleAt("report", event.next_after(time.now().since_epoch().as_millis()))
    }
}
```

## 43.4 Active Actor Example

A reactive actor only responds to calls; an **active** actor does work on its own using
timers — useful for monitoring, polling, and batch processing.

```koloq
actor class Monitor extends Actor {
    private var check_count: int32 = 0

    override fn onStart() {
        self.scheduleTimer("check", 5000)   // every 5 seconds
    }

    override fn onTimer(name: string) var {     // `var`: the hook changes the actor
        if name == "check" {
            check_count += 1
            io.println("health check #{check_count}")
        }
    }

    override fn onStop() {
        self.cancelTimer("check")
    }

    fn getCheckCount() -> int32 {
        return check_count
    }
}
```

Multiple timers are distinguished by name, typically dispatched with a `match`:

```koloq
actor class Ticker extends Actor {
    override fn onTimer(name: string) {
        match (name) {
            "fast": handleFastTick()
            "slow": handleSlowTick()
            _: {}
        }
    }

    fn handleFastTick() {}
    fn handleSlowTick() {}
}
```
