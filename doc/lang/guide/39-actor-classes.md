# 39. Actor Classes & Spawning

An actor type is declared with the `actor class` keyword. It is an ordinary Koloq
class whose instances are managed as actors by the runtime (isolated heap, mailbox,
spawn lifecycle). This chapter covers declaring actor classes, the built-in `Actor`
root, spawning, inheritance, and the compile-time rules that keep actor usage safe.

## 39.1 Declaring an Actor Class

```koloq
actor class Calculator extends Actor {
    private var memory: int32 = 0

    fn add(a: int32, b: int32) var -> int32 {
        var result = a + b
        memory = result
        return result
    }

    fn reset() var {
        memory = 0
    }
}
```

- Use the `actor` modifier before `class`. It is only valid on a class — `actor
  struct`, `actor enum`, or `actor fn` are compile errors (`KQC-E104`).
- Fields hold the actor's private state, isolated on its own heap.
- Methods become **message endpoints** (RPC). A call without an operator is
  fire-and-forget; a call bound with `await` waits for the result
  (see [Messaging & Sequencing](40-messaging-sequencing.md)).
- A handler that changes a field carries the `var` suffix, like any mutating method
  ([Mutating Methods](35-mutating-methods.md)): `fn reset() var`.
- An actor class does **not** require a user constructor; if present, `init(...)`
  arguments are supplied at `spawn` time.
- `Actor` has no constructor: an actor class's `init` does not call `super.init()` (it is
  refused, `KQC-E271`), unless its base is an actor class that declares one.

## 39.2 The `Actor` Root Class

Every actor extends the built-in **`Actor`** base class — exactly as every exception
derives from `Exception`. A top-level actor writes `extends Actor` explicitly; an
actor deriving from another actor class reaches `Actor` transitively.

`Actor` provides:

- **Lifecycle hooks** as virtual methods with empty defaults — `onStart`, `onStop`,
  `onError`, `onRestart`, `onTimer`, `onBeforeMessage`, `onAfterMessage`, `onFailure`,
  `onBeforeAwait`, `onActivate`, `onPassivate`. Actors
  override only the hooks they need (see [Lifecycle & Timers](43-lifecycle-timers.md)).
- **Built-in operations** as inherited methods — `self()`, `sender()`,
  `scheduleTimer()`, `scheduleOnce()`, `scheduleAt()`, `cancelTimer()`, `cancelAllTimers()`,
  `hasTimer()`, `stop()` — called on `self` only.
- A **polymorphic root type**: a variable typed `Actor` can hold any actor reference.

The root is provided by the standard library (the `koloq` module), so user code only
writes `extends Actor`.

## 39.3 Spawning Actors

`spawn<T>()` is the **only** way to create an actor. It returns an opaque actor
reference.

```koloq
actor class Calculator extends Actor {}

actor class OrderService extends Actor {
    private var workers : int32 = 0
    fn init(stock : string, n : int32) var { workers = n }
}

// No constructor arguments
var calc = spawn<Calculator>()

// With constructor arguments (passed to init)
var orders = spawn<OrderService>("inventory", 3)
```

`spawn<T>` requires `T` to be an actor class; `spawn<Plain>()` on a non-actor class is
a compile error (`KQC-E296`).

The arguments are checked against the actor's constructors exactly as a call `T(...)`
is: overloads, conversions, number. `spawn<Counter>("not a number", 3.5)` for an
`init(start : int32)` is refused (`No matching function for call:
init(string, float64)`), and so are arguments given to an actor that declares no
`init` (`Constructor not found`).

After its arguments, a spawn takes **options**, `word: value`, in any order: `pool:` places
the actor in a worker pool ([chapter 44](44-supervision-pools.md)), and `name:` names it at
its creation, so that other code finds it by the name (`lang.actor.find`, `lookup`,
[chapter 88](88-lang.actor.md)). A name is unique in the program: a name already taken
raises `ActorException` and creates no actor. Another option, one written twice, or a value
that is not a string is refused by the compiler (`KQC-E333`).

```koloq
import io
import lang.actor

actor class Worker extends Actor {
    fn run() -> string {
        return "running"
    }
}

fn main() {
    val w = spawn<Worker>(name: "worker-1", pool: "io")
    var found : Actor = lang.actor.lookup("worker-1")
    io.println("{found is Worker}")                    // true
    try {
        val again = spawn<Worker>(name: "worker-1")
    } catch (e : ActorException) {
        io.println(e.message)                          // spawn: the name 'worker-1' is taken
    }
}
```

A spawn needs addresses for the actor's heap: the whole heap is reserved at once, even if the
actor only ever fills a little of it. With `--heap-size 2G`, a few hundred actors alive at
once can take all the addresses of a small machine (a Raspberry Pi has 512 GiB of them).
The runtime then gives the later actors **smaller heaps** (256 MiB, or down to 16 MiB under a
`ulimit -v`), and an actor
that really needs more fails its message with `out of heap`. When not even that fits, `spawn`
raises `ActorException`, which you can catch like a name already taken:

```koloq no-check
try {
    val w = spawn<Worker>()
} catch (e : ActorException) {
    io.println(e.message)   // spawn: no address space left for an actor of Worker: ...
}
```

Fewer actors alive at once, or a smaller `--heap-size`, avoids it (J.4, "The heap of a
program, and small machines").

## 39.4 Type Safety

An actor class can **only** be created through `spawn`. Constructing it directly is a
compile error.

```koloq no-check
var counter = spawn<Counter>()   // OK — the only valid way

var counter = Counter()          // ERROR KQC-E294: actor must be created with spawn<Counter>()
```

Method calls are type-checked like any other call: wrong argument types or unknown
methods are reported at compile time.

## 39.5 Inheritance and Compile-Time Fusion

Actor inheritance works at the **code and state level**, just like ordinary classes:
the compiler merges all fields and methods from the base classes into the final
concrete actor. `spawn<T>()` always creates **one single actor instance**, regardless
of inheritance depth — there is no separate actor per base class and no implicit
message passing through the hierarchy.

```koloq
actor class Storage extends Actor {
    protected var cache: map<string, string> = {}

    virtual fn save(key: string, value: string) var {}
    virtual fn load(key: string) -> string { return "" }

    fn clearCache() var {
        cache.clear()
    }
}

actor class MemoryStorage extends Storage {
    override fn save(key: string, value: string) var {
        self.cache[key] = value
    }

    override fn load(key: string) -> string {
        return cache[key]          // a string leaves the actor as it is (42.4)
    }
}

fn main() {
    var storage: Storage = spawn<MemoryStorage>()

    storage.save("user:123", "Alice")
    var name = await storage.load("user:123")
    storage.clearCache()   // shared method from the base
}
```

A message sent through a reference typed with a base class (`storage : Storage` above)
runs the override of the class the actor was spawned as: `save` and `load` are those of
`MemoryStorage`.

### Multiple inheritance

An actor class may extend **several** actor parents. The compiler fuses the state and
methods of every parent into the single spawned instance; a method or field inherited
from **any** parent — not just the first — is reachable and correctly bound to the
merged object, whether accessed internally or through the actor's reference.

```koloq
actor class Storage extends Actor {
    private var count: int32 = 0
    fn store() var  { count += 1 }
    fn total() -> int32 { return count }
}

actor class Metrics extends Actor {
    private var checks: int32 = 0
    fn recordCheck() var  { checks += 1 }
    fn checksDone() -> int32 { return checks }
}

actor class Service extends Storage, Metrics {
    fn handle() var {
        store()         // inherited from the first parent
        recordCheck()   // inherited from the second parent — also works
    }
}

fn main() {
    var svc = spawn<Service>()
    svc.handle()
    var t = await svc.total()        // from Storage
    var c = await svc.checksDone()   // from Metrics
}
```

### Inheritance rules

- An actor class may only extend `Actor` or another actor class (`KQC-E293`).
- A non-actor class cannot extend an actor class (`KQC-E293`).
- Because every actor extends `Actor`, the root is merged **exactly once** even with
  multiple inheritance (the diamond `Service → {A, B} → Actor` has a single set of
  lifecycle hooks).

### Generic actor classes

An actor class may take type parameters, like any class. Each instance (`Cell<int32>`,
`Cell<string>`) is an actor class of its own, spawned with its type arguments:

```koloq
actor class Cell<T> extends Actor {
    var value: T
    fn init(value: T) { self.value = value }
    fn get() -> T { return self.value }
    fn set(value: T) var { self.value = value }
}

actor class Labelled<T isfrom Printable> extends Cell<T> {
    fn init(value: T) { super.init(value) }
    fn label() -> string { return "cell {self.value}" }
}

fn main() {
    var c = spawn<Cell<int32>>(4)
    c.set(5)
    var v = await c.get()              // 5
    var l = spawn<Labelled<string>>("a")
    var text = await l.label()         // "cell a"
}
```

Inside an actor, a handler called on `self` (`self.m()`) is a direct call, not a message;
`self()` is the actor's reference, and `self().m()` a message to itself: see
[40.7](40-messaging-sequencing.md#407-calling-a-handler-on-self).

## 39.6 Overriding Lifecycle Hooks

A hook override must match the inherited virtual signature (`KQC-E272`). For example,
`onTimer` is `onTimer(name: string)`; overriding it with a different signature is a
compile error.

```koloq
actor class Monitor extends Actor {
    override fn onTimer(name: string) {   // OK — matches the virtual signature
        // ...
    }
}
```

See [Lifecycle & Timers](43-lifecycle-timers.md) for the full set of hooks.

## 39.7 Module Globals

Actors share no mutable state, and that includes module globals. Code written in an
actor class may not read or write a global that holds mutable state. That covers its
methods, its constructor, the lambdas they contain and its field initializers. The
compiler rejects each such access:

```koloq no-check
var hits : int64 = 0                  // mutable global
val registry : Registry = Registry()  // `val`, but the object behind it is mutable
val LIMITS : array<int32> = [10, 20]  // `val` of plain data: read-only
const MAX : int32 = 100

actor class Worker extends Actor {
    private var seen : int64 = 0

    fn handle() var {
        hits++                         // ERROR: an actor cannot access the mutable global 'hits'
        registry.add("w")              // ERROR: same, through a method call
        seen = seen + LIMITS[0] + MAX  // OK: a field, a `val` of plain data, a `const`
    }
}
```

What counts as mutable state:

| Global | From an actor |
|---|---|
| `const` | allowed |
| `val` of plain data (numbers, strings, enums, and arrays, maps, tuples or structs of those) | allowed (read-only) |
| `val` of a `frozen T` (a map of class instances included, [139](139-frozen-values.md)) | allowed: read in place, never changed |
| another `val` whose value reaches a class instance or a `pointer` | rejected: the object stays mutable through the binding |
| `var` | rejected, for reading as well as writing |

This applies to globals of every module: `mod.counter` is rejected like `counter`. Keep
per-actor state in fields, and pass anything else in messages
(see [Data Passing, `mov` & `clone`](42-data-passing-move.md)).

The rule covers code written in the actor class. A function the actor calls is
ordinary code and is not checked. If it touches a global, each single read or write
is atomic, but a read followed by a write (`counter = counter + 1`) is not: two actors
can lose an update. Such a function that stores into a global an object of the actor's own heap (a string built
at run time, an array, a map, a class instance) raises `ActorException`, naming the global,
and nothing is stored; a number, a bool, an enum, a literal string or a frozen value is
stored. Don't share counters or caches between actors through such
functions. Use an actor that owns the state instead.

An actor class (and an actor interface) declares no `static` member: no `static var`,
`static val` or `static fn`. All the actors of the class would reach what the class holds
once, and actors share no state, so it is a compile-time error (`KQC-E298`). Use a field
for the actor's own state, a `const` for a value, and a function of the module for code
that needs no actor.

## 39.8 Actor Interfaces

An `actor interface` is the contract of an actor class: its handlers, written as
signatures. An actor class names the actor interfaces it holds after `implements`, and an
actor reference converts to each of them. A call through the interface is a message, in
the three forms of a call to an actor:

```koloq
actor interface Greeter {
    fn greet(who: string) -> string
    fn count() -> int32
}

actor class Polite extends Actor implements Greeter {
    var n: int32 = 0
    fn greet(who: string) var -> string {
        self.n = self.n + 1
        return "hello " + who
    }
    fn count() -> int32 { return self.n }
}

fn main() {
    var g: Greeter = spawn<Polite>()
    g.greet("all")                          // sent
    var s = await g.greet("you")            // awaited
    var later: future<string> = async g.greet("later")
}
```

A value of an actor interface also goes where `Actor` is expected -- `Actor` names any
actor, so `lang.actor.register("polite", g)` takes it. The reverse is a cast, checked when
the program runs: `cast<Greeter>(a)` gives the same actor typed `Greeter` when its class
implements `Greeter`, and raises `TypeCastException`, naming its class, otherwise -- an
assignment without the cast is refused (`KQC-E240`). `lang.actor.find<Greeter>(name)` does
the same for an actor registered under a name.

```koloq
actor class Rude extends Actor {
    fn shout() -> string { return "no" }
}

fn greet_if_polite(a : Actor) -> string {
    try {
        var g : Greeter = cast<Greeter>(a)
        return await g.greet("you")
    } catch (e : TypeCastException) {
        return e.message                     // cast: the actor's class, Rude, does not implement Greeter
    }
}

var first : string = greet_if_polite(spawn<Polite>())
var second : string = greet_if_polite(spawn<Rude>())
io.println("{first} / {second}")
```

The messages of an actor interface may leave the program, so its parameters and results
are **portable**: no function value, pointer, `future` or iterator, and an actor reference
only of an actor interface's type or `Actor` -- alone or inside an array, a map, a tuple, a
struct or an object (`KQC-E324`). Arrays, maps and class instances still cross with `mov` or `clone`. The
rules of interfaces apply otherwise (methods only, each held by the class, virtual by
rule); an actor interface extends actor interfaces only, is implemented by actor classes
only, and is never spawned. Interfaces of objects are the subject of
[chapter 138](138-interfaces.md); the rules of both are in the specification, chapter 15.

Two actor interfaces that ask for one handler name are held by two methods when one is
implemented **explicitly**, the interface's name before the method's
([section 138.13](138-interfaces.md#13813-implementing-a-method-explicitly)); a message sent
through each interface runs its own. Inside the actor, its reference is `self()`, not
`self`, which is the actor's object: `var me : Counter = self` is refused (`KQC-E332`).
Awaiting the actor itself through that reference would wait forever, so it raises
`ActorException`:

```koloq
actor interface Counter {
    fn total() -> int64
}

actor interface Pricer {
    fn total() -> int64
}

actor class Till extends Actor implements Counter, Pricer {
    fn Counter.total() -> int64 {
        return 7
    }
    fn Pricer.total() -> int64 {
        return 70
    }
    fn own() -> string {
        var me : Counter = self()
        try {
            var n : int64 = await me.total()
            return "got {n}"
        } catch (e : ActorException) {
            return e.message                // deadlock: Till -> Till
        }
    }
}

fn main() {
    var till : Till = spawn<Till>()
    var c : Counter = till
    var p : Pricer = till
    var a : int64 = await c.total()
    var b : int64 = await p.total()
    var o : string = await till.own()
    io.println("{a} {b} {o}")               // 7 70 deadlock: Till -> Till
}
```

## 39.9 Actor References: `nil` and `==`

An actor reference names one actor, or none: `nil`. A variable of an actor type that is
never assigned holds `nil` (never `main`), and `nil` is written, returned and given like any
reference. A call to `nil` raises `ActorException`; `cast` of `nil` gives `nil`, and `is` and
`isfrom` are `false` for it. Two actor references compare with `==` and `!=`: equal when they
name the same actor. They have no order and are no numbers.

```koloq
actor class Counter extends Actor {
    fn value() -> int32 {
        return 1
    }
}

var none : Counter
val c1 : Counter = spawn<Counter>()
val c2 : Counter = c1
val c3 : Counter = spawn<Counter>()
io.println("{none == nil} {c1 == c2} {c1 != c3}")   // true true true
try {
    var v : int32 = await none.value()
} catch (e : ActorException) {
    io.println("a call to nil")                     // a call to nil
}
```
