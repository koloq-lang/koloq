# 42. Data Passing, `mov` & `clone`

Koloq has **no implicit deep copy** anywhere. A value is passed in exactly one of
two ways: **by value** (value types) or **by reference** (reference types). When a
value crosses into an **actor**, it must be a *uniquely owned* value — either
**transferred** with `mov` or **deep-copied** with `clone`. This keeps actors
isolated (no two actors ever share a mutable reference) without any hidden copy.

## 42.1 Value Types vs Reference Types

| Category | Types | Passing |
|----------|-------|---------|
| **Value** | primitives (`int*`, `uint*`, `float*`, `bool`, `char`), `enum`, and `struct`/`tuple` whose fields are *all* value types | by value (the block is copied) |
| **Reference** | `class`, `string`, `array<T>`, `map<K,V>` | by reference |
| **Reference (contaminated)** | a `struct`/`tuple`/`variant` that *contains* (recursively) at least one reference | by reference |

A `struct` is a value type, but its copy shares the references it holds: a struct
that holds a map, a class instance or a string shares it. Arrays are the exception:
copying a struct or a tuple copies every array it holds, at any depth (spec 3.1
rule 3) -- but for a parameter, which shares them with the caller, as it shares an array
it is given (§30.2). That is why such an aggregate counts as a **reference** at an actor
boundary -- but for a string, which no one can change: an aggregate whose only references
are strings crosses as it is (42.4).

```koloq
struct Pair { var a: int32, var b: int32 }  // value
struct Holder { var name: string }          // shares its string, which crosses as it is
struct Bag { var items: map<string, int32> }  // reference at an actor boundary
```

## 42.2 `mov` — Transfer Ownership

The examples of this chapter use these declarations:

```koloq
class Buffer {
    var size : int32 = 0
    fn init() {}
}

class Image {
    var width : int32 = 0
    fn init() {}
}

class Box {
    var v : int32 = 0
    fn init() {}
}

actor class Worker extends Actor {
    fn process(b: Buffer) {}
    fn take(p: string) {}
}

actor class Processor extends Actor {
    fn process(img: Image) {}
}

fn loadBuffer() -> Buffer { return Buffer() }
fn loadImage() -> Image { return Image() }
fn inspect(b: Buffer) {}

var worker = spawn<Worker>()
var processor = spawn<Processor>()
```

`mov x` transfers ownership of `x`'s value: the sender loses it. To another actor, it is
not free. Sent without a wait (fire-and-forget, `async`), the value is copied into a
transfer heap on the sender's thread, then into the receiver's heap -- two copies. Given to
an `await`, whose caller runs nothing while it waits, it is copied once, from the sender's
heap straight into the receiver's. Only the frozen heap shares a value without a copy
([chapter 139](139-frozen-values.md)). Between two local variables (`var b = mov a`) there
is no copy. After a `mov`, `x` is **moved-from** and must not be used again.

```koloq no-check
var buf = loadBuffer()
worker.process(mov buf)       // ownership transferred: `buf` is the worker's now
io.println("{buf.size}")      // ERROR KQC-E250: 'buf' has been moved
```

**`mov` is valid when passing an argument to an actor, in a `return`, and when giving a
local variable to another, declared there or before (`var b = mov a`, `b = mov a`: `a` is
emptied and cannot be read again until it is assigned).**
Ownership transfer only makes sense across the actor boundary; an ordinary
(non-actor) call **borrows** its argument — the caller keeps ownership — so `mov`
there is meaningless and is a compile error. Use `clone` if you want to pass a copy
to an ordinary function.

```koloq no-check
worker.process(mov buf)       // OK — worker is an actor
inspect(mov buf)              // ERROR: ordinary call borrows; use `clone` or pass it directly
inspect(clone buf)            // OK
inspect(buf)                  // OK — borrow
```

`mov` may only be applied to a **named local variable** (a local or a parameter) —
the thing the current scope owns and is giving up:

```koloq no-check
worker.process(mov local)          // OK
worker.process(mov self.field)     // ERROR: a field cannot be moved
worker.process(mov global.config)  // ERROR: a global cannot be moved
worker.process(mov makeBuffer())   // ERROR: a temporary cannot be moved
```

To hand off a field, move a local copy and restore the invariant explicitly:

```koloq no-check
fn take() var -> Buffer {
    var out = self.data
    self.data = makeBuffer()       // re-establish the field
    return mov out                 // mov a local: OK
}
```

`mov` on a **value type** is a no-op and is reported as such, by the warning `KQC-W001` — there is
no ownership to transfer.

## 42.3 `clone` — Deep Copy

`clone x` passes a **fresh, independent deep copy** of `x`; the source is left
untouched. It is the language's only deep copy, and it is always explicit.

```koloq
var img = loadImage()
processor.process(clone img)  // processor gets its own copy
io.println("{img.width}")     // OK — img is untouched
```

Unlike `mov`, `clone` has **no restriction** on its source — a local, a field, a
global, or a temporary may all be cloned (cloning takes nothing away from anyone):

```koloq no-check
processor.process(clone self.cache)    // OK
processor.process(clone global.config) // OK
processor.process(clone makeImage())   // OK
```

`clone` on a value type is a no-op (it is already copied by value) and is reported
as such, by the warning `KQC-W001`.

`clone` is refused for an object of an **exclusive class** -- one that holds a file, a
socket, a process ([31.11](31-classes.md#3111-objects-never-copied-exclusive-class)):
by the compiler when it sees the class (`KQC-E328`), by `CloneException` when it does
not. Such an object crosses to an actor by `mov` only. A value whose types nest more than
32 levels deep -- a struct inside a struct, 33 times, or a class with 33 parents above it --
is refused the same way, by `CloneException`; a message that would carry it is refused by
`ActorException`. The copy never stops halfway. Arrays inside arrays have no such bound: a
tree held by a recursive type is copied however deep it goes. A `transient` attribute
([31.10](31-classes.md#3110-attributes-left-out-of-a-copy-transient)) is not copied: the
copy gives it again by its initializer.

## 42.4 The Actor Boundary

For a **function call** (non-actor), a reference argument is passed by reference, as
usual in sequential code. You may `clone` it to pass a copy, but `mov` is **not**
allowed (the call borrows; ownership transfer only makes sense at the actor boundary
— see §42.2).

For a **message to an actor** (a call on an actor reference — fire-and-forget, `await`,
or `async`), a reference argument **must** be `mov`d or `clone`d. Passing a bare
reference is a compile error, because a shared mutable reference across actors would
be a data race:

```koloq no-check
var b = Box()
actor.use(b)          // ERROR: pass it with `mov` or `clone`
actor.use(mov b)      // OK — transfer
actor.use(clone b)    // OK — copy
```

This rule is **uniform**: it applies to `await` (synchronous) and `async` (asynchronous)
alike. Value-typed arguments need no wrapper.

A **string** needs no wrapper at all, alone or in an aggregate of values: it cannot be
changed in place, so no two actors can see each other's changes through it, and the
receiver gets its own copy (spec 11). `actor.label(s)`,
`actor.label(s.upper())` and `actor.label("a" + s)` are all fine.

A **value made where it is written** needs no wrapper either -- it is a fresh value
nobody else holds, so passing it moves it by construction:
- a literal: `[1, 2, 3]`, a `{ ... }` initialiser, a tuple `(7, "seven")`;
- a slice, `items[1:]`: a copy of its own.

The same holds for such a value returned from a handler (`return [x, y]`). A frozen value
([139](139-frozen-values.md)) crosses as itself, shared, not copied; a function value
crosses copied with what it captures.

```koloq no-check
var xs = [1, 2, 3]
actor.sum([1, 2, 3])          // OK — a literal is a fresh value
actor.sum(xs[0:2])            // OK — a slice is a copy
actor.sum(xs)                 // ERROR: `xs` is a variable — use `mov xs` or `clone xs`
actor.sum(mk_list())          // ERROR: a call's result may be held elsewhere
actor.label(name)             // OK — a string crosses as it is
```

A call's result is not one of them: a method may return an object something else still
holds (`cache.view()` returning a field). Name it and move it (`var t = mk()`, then
`mov t`), or `clone` it.

The same rule governs a handler's **return** value, in the same words and for the
same reason: the result crosses the boundary too, so a reference result is
returned with `return mov ...` or `return clone ...`. There is no implicit copy.

```koloq no-check
actor class Store extends Actor {
    var log: array<string> = []

    fn stale() -> array<string> {
        return self.log            // ERROR: use `return mov ...` or `return clone ...`
    }

    fn read() -> array<string> {
        return clone self.log      // OK — the field outlives the call, so copy it
    }

    fn drain() var -> array<string> {
        var out = self.log
        self.log = []              // re-establish the field
        return mov out             // OK — `out`'s lifetime ends here
    }
}
```

Which one to use follows from §42.2: `mov` for something whose lifetime ends with
the call (a local, a temporary you named), `clone` for anything the actor keeps —
a field cannot be `mov`d, exactly as on the argument side. A value-typed result
needs no wrapper, and so does a string.

This rule applies to the methods of an **actor class**. An ordinary function's
return is unrestricted: nothing crosses an isolation boundary there.

### Raw pointers may not cross

A raw `pointer<T>` (bare, or buried inside an aggregate passed to an actor) is a
compile error: an address cannot be safely deep-copied or uniquely transferred
across the isolation boundary.

```koloq no-check
actor.handle(ptr)     // ERROR: a raw pointer cannot cross an actor boundary
```

### Futures and iterators may not cross

A `future` is waited for by the actor that made it, and an iterator walks the heap it was
made in: neither crosses an actor boundary, alone or inside an array, a map, a tuple, a
variant, a struct or an attribute of an object (not a `transient` one) -- as an argument, a
handler's result, or an argument of `spawn` (`KQC-E334`); a `stream` neither. What the
compiler cannot see, a future held by a subclass reached through its base class, is refused
when the value is copied: the call raises `ActorException` naming the field (`` a future
crosses no actor: `PendingJob.result` holds one ``), and the actor called runs nothing. Send the value the future gives, once awaited, or the values the iterator
yields, collected in an array.

```koloq no-check
var f = async worker.compute(1)
other.take(f)                       // ERROR: a future cannot be given to an actor
var v : int32 = await f
other.take_value(v)                 // the value crosses
```

### `clone` at the boundary copies once

A value that crosses is always copied into the receiver's heap. So when `clone e` is given
to a message, to `spawn` or to `emit`, or returned by a handler, and `e` holds only plain
data -- numbers, `bool`, `char`, strings, enums, and arrays, maps, structs, tuples and
variants of these --, the compiler makes that one copy and no other: `a.send(clone xs)` costs
what `a.send(mov xs)` costs, and `xs` is untouched. Write `clone` all the same; it says that
the sender keeps its value.

A frozen value, and a value that may hold an object of a class, keep the copy `clone` makes:
`clone` gives a frozen value's copy that may change, and refuses an object of an exclusive
class, even one the declared type does not show.

## 42.5 `mov` / `clone` Are Orthogonal to `var` / `val`

`mov` and `clone` answer *who owns / who pays for the copy*; `var`/`val` answer *who
may mutate*. They are independent. A handler that mutates a reference argument marks
it `var` (see [Argument Mutability](30-argument-mutability.md)); whether the caller
transferred or cloned that argument is a separate, caller-side decision.

```koloq
actor class Counter extends Actor {
    fn bump(var b: Box) -> int32 {   // `var`: the handler may mutate its copy
        b.v += 1
        return b.v
    }
}

var counter = spawn<Counter>()
var b = Box()
var r = await counter.bump(clone b)        // caller clones; b stays valid
```

## 42.6 Move Checking

`mov` is checked by the compiler: a variable is not read after it is moved, until it is
assigned again (`KQC-E250`, spec 11.5 rule 5).

- **Every read that may follow the `mov`** is a compile error -- in straight-line code,
  after a `mov` made in one branch of an `if`, and in the next pass of a loop:

  ```koloq no-check
  processor.process(mov img)
  var w: int32 = img.width      // ERROR KQC-E250: use after mov
  ```

  Assigning the variable again gives it a fresh value, after which it can be
  used (and moved) again. A variable declared inside a loop body is a fresh
  variable on every iteration, so `mov`-ing it inside the loop is fine:

  ```koloq
  var i = 0
  val n = 3
  while i < n {
      var p = "p{i}"
      worker.take(mov p)           // OK on every iteration
      i = i + 1
  }
  ```

  A **double move** in straight-line code is likewise reported:

  ```koloq no-check
  processor.process(mov other)
  processor.process(mov other)  // ERROR KQC-E250: 'other' already moved
  ```

- **At run time**, `MovedValueException` is the virtual machine's guard for a read no
  compiled program makes.

  An alias taken **before** the `mov` (`var keep = buf`) is not a moved-from value: it
  still reaches the original object, which the receiving actor does not share — the
  actor has its own.

  **An exclusive class is the exception.** `mov` of one of its objects empties the
  original (its fields set to zero, so a file it held reads as closed), and the compiler
  follows the copies the function makes: a local alias taken before is given with it and
  cannot be read afterwards (`KQC-E250`, with a note at the `mov`); a copy stored in a
  field, an element or a global refuses the `mov` itself (`KQC-E329`). The rule follows
  the text, not the path a run takes: a copy stored in one branch of an `if`, or made in
  a loop, counts.

  ```koloq no-check
  var f : Handle = Handle(1)
  var alias : Handle = f
  keeper.keep(mov f)
  io.println("{alias.fd}")          // ERROR (KQC-E250): 'alias' is the same Handle as 'f'
  ```

## 42.7 Summary

```
Argument of reference type passed to a function:

  non-actor call:
    f(x)         -> borrow by reference (sequential default)
    f(mov x)     -> COMPILE ERROR (mov is actor-only; use clone)
    f(clone x)   -> fresh deep copy; x preserved

  actor message (fire-and-forget, await, async):
    a.m(x)       -> COMPILE ERROR (a bare reference cannot cross)
    a.m([..])    -> OK (a fresh value: [..], {..}, (..), xs[i:j])
    a.m(s)       -> OK for a string, any string (it cannot change in place)
    a.m(mov x)   -> transfer of ownership: two copies, one under await   (x must be a named local)
    a.m(clone x) -> fresh deep copy, isolated

  return (from an ACTOR handler; an ordinary function is unrestricted):
    return x           -> COMPILE ERROR (a bare reference cannot cross)
    return [..]        -> OK (a fresh value, as for an argument; any string too)
    return mov local   -> transfer the result
    return clone expr  -> return a fresh copy

  raw pointer<T> to an actor -> COMPILE ERROR (always)
  future<T> or iterator<T> to or from an actor -> COMPILE ERROR (always, KQC-E334)

Argument of value type (primitive / all-value struct·tuple·enum):
    f(x)         -> by value, everywhere (no wrapper needed)
```
