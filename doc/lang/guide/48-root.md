# 48. `root` — Root Exception Hierarchy

`root` is the **implicit prelude** of Koloq: it is imported automatically into
every compilation unit, and its symbols are **flattened into the root namespace** — you
use `Exception`, `Ordering`, `future<T>`, and friends without any `root.` prefix or
`import` statement.

It provides only the language-level root types every program depends on:

1. The **exception hierarchy** (`Exception` and its built-in subclasses).
2. `Ordering`, the three-way comparison result used by `sort`, `collections`, and any
   comparator you write yourself.
3. The **actor-model root primitives** — the `Actor` base class, `future<T>`,
   `all_responses`/`first_response`, and `ActorException`. The actor *syntax* (`actor class`,
   `spawn`, `await`, `async`, `mov`, `clone`) is part of the compiler and covered in
   [Part X](38-actors-overview.md); this chapter only covers the root types.
4. The kernel **interfaces** `Comparable<T>` (`operator <`), `Equatable<T>` (`operator ==`),
   `Hashable` (`fn hash() -> uint64`) and `Printable` (`operator string`), which a generic
   constrains with `isfrom`, and `Closeable` (`fn close() var`), the resource `using` closes
   ([§37.12](37-exceptions.md)), and `Iterable<T>` (`fn iter() -> iterator<T>`), what a `for`
   walks ([§24.7](24-loops.md)).

`root` deliberately contains **no application-level API** — no I/O, no collections, no
math. Everything else lives in an explicit module you `import`. Built-in type extensions
(`.len()`, `.append()`, ...) are in [`stdext`](49-stdext.md), covered next.

> **Koloq has no `Option`/`Result` type.** Absence is tested with a boolean method
> (`.contains(...)`, `.is_empty()`, ...) *before* access; errors are always signaled by
> throwing an exception. This is a deliberate, language-wide convention — see it again in
> every other standard library chapter.

## 48.1 The `Exception` Hierarchy

Every exception is a subclass of `Exception`, always manipulated **by reference** (a heap
address, like any class instance):

```koloq no-check
export class Exception {
    var type        : uint32             // runtime type tag
    var message     : string             // human-readable message
    var cause       : pointer<Exception> // underlying exception, for chaining
    var error_code  : uint32             // application-defined error code
    var stack_trace : stack_trace_type   // call stack captured when thrown

    fn what() -> string                  // returns `message`
    fn code() -> uint32                  // returns `error_code`
    fn root_cause() -> pointer<Exception> // walks `cause` to the origin
    fn to_string() -> string             // "TypeName: message"
}
```

`stack_trace_type` is `array<struct stack_trace_entry>`; an entry has `fn_offset`,
`call_offset`, `fp` (all `uint64`) and `fn_name : string`, the function's name when known.

Built-in subclasses, raised directly by the VM or the compiler-generated code:

| Exception | Raised when |
|---|---|
| `OutOfBoundException` | An indexed access falls outside `0 .. len()-1` (array, string, ...), or a shift by a negative count. |
| `DivisionByZeroException` | A division (`/`, `/:`) or remainder (`%`) by zero, integer or float. |
| `NullPointerException` | Reading or writing through a `nil` pointer or an instance never created, calling a method of one, or calling a function value that holds no function. |
| `KeyNotFoundException` | `m[key]` on a map where `key` is absent. Test `m.contains(key)` first to avoid it. |
| `TypeCastException` | An invalid runtime `cast<T>(...)`, e.g. `cast<int32>("abc")` on a non-numeric string. |
| `MovedValueException` | Reading a value after `mov x` moved it away, in a case the compiler's static check could not catch at compile time (across branches, loops, or aliases). |
| `FrozenException` | Freezing a value that holds what no actor can share (an actor, an actor reference, a function value, an object of an exclusive class), or that the frozen region has no room left for: its size is `kqvm --frozen-size`. A call to another node whose frozen value finds no room there -- in its region, or in the share of it for other nodes (`kqvm --frozen-remote-share`) -- raises it too, its message naming which, the node and the actor. |
| `CloneException` | `clone` of an object of an exclusive class (one that holds a file, a socket...). |
| `CapabilityException` | A limited actor -- created with a mask, or in a program run with `kqvm --limit` -- calls a native its mask refuses (a file, the network, `os.exit`...), or writes a global of a module that is not a constant. The message names what was refused. |

An exception raised by the VM carries a `message` saying what happened — the same text
on both VMs:

| Exception | `message` |
|---|---|
| `DivisionByZeroException` | `division by zero` |
| `OutOfBoundException` (array) | `index 7 out of bounds for length 3`, `range 1..9 out of bounds for length 3` |
| `OutOfBoundException` (string) | `index 3 out of bounds for length 3`, `range 1..9 out of bounds for length 3` (a slice) |
| `OutOfBoundException` (shift) | `negative shift count` |
| `NullPointerException` | `null reference`, `call of a nil function value` |
| `KeyNotFoundException` | `key not found` |
| `TypeCastException` | `cannot cast '12x' to an integer type`, `cannot cast '300' to int8: out of range`, `… to a float type`, `cannot cast an empty string to a char type` |
| `ActorException` | `the called actor ended without replying`, `call timed out after 2000 ms` |
| `MailboxFullException` (an `ActorException`) | `` `Cart`: the mailbox is full (1000) ``, `the mailbox is full: no room within 200 ms` |

```koloq
var arr : array<int32> = [1, 2, 3]
try {
    var x : int32 = arr[7]
} catch (e: OutOfBoundException) {
    io.println(e.message)      // index 7 out of bounds for length 3
}
```

An uncaught one is reported as `<Type>: <message>` before its stack trace.

Any internal VM condition that does *not* correspond to one of these types is a **fatal
error** (the VM stops, exit code 1) rather than a catchable exception.

### The System's Cause

When a file, a socket, a TLS session or a process fails in the operating system, the
exception's `message` ends with the system's cause: its POSIX name, after a text of its
own.

```koloq no-check
try {
    var f : io.file.File = io.file.open("no_such_dir/x.txt", enum io.file.FileMode.READ)
} catch (e : io.IOException) {
    io.println(e.message)   // cannot open 'no_such_dir/x.txt': no such file or directory (ENOENT)
}
```

The text and the name are the same on macOS, Linux and Windows: they come from the virtual
machine's own table, not from the system's (its texts change with the system and its
language), and Windows's errors are given the POSIX name of the same cause
(`ERROR_FILE_NOT_FOUND` is `ENOENT`, `WSAECONNREFUSED` is `ECONNREFUSED`). The names it
knows: `ENOENT`, `EACCES`, `EPERM`, `EEXIST`, `ENOTDIR`, `EISDIR`, `ENOTEMPTY`, `ENOSPC`, `EDQUOT`, `EROFS`, `EMFILE`, `ENFILE`, `ENAMETOOLONG`, `ELOOP`, `EXDEV`, `EBUSY`, `ETXTBSY`, `EFBIG`, `EINVAL`, `EBADF`, `EIO`, `ENOMEM`, `ENODEV`, `ENXIO`, `EPIPE`, `EAGAIN`, `EINTR`, `ECONNREFUSED`, `ECONNRESET`, `ECONNABORTED`, `ETIMEDOUT`, `EHOSTUNREACH`, `ENETUNREACH`, `ENETDOWN`, `EADDRINUSE`, `EADDRNOTAVAIL`, `ENOTCONN`, `EISCONN`, `EAFNOSUPPORT`, `EPROTONOSUPPORT`, `EOPNOTSUPP`, `EMSGSIZE`, `ENOTSOCK`, `EINPROGRESS`, `EALREADY`, `ENOEXEC`, `E2BIG`, `ESRCH`, `ECHILD`. Another one is written `system error <n>`, the system's own number. An
exception with no cause from the system (a closed socket, a protocol failure of TLS) has
none. The cause is part of the message only: no field carries it.

### 48.1.1 Catching and Chaining

```koloq
import io

fn main() {
    try {
        try {
            throw DivisionByZeroException()
        } catch (inner: Exception) {
            throw KeyNotFoundException() from inner
        }
    } catch (e: Exception) {
        io.println("code={e.code()}")
        io.println("what=[{e.what()}]")
        io.println("to_string={e.to_string()}")

        var root : pointer<Exception> = e.root_cause()
        io.println("root_to_string={root.to_string()}")   // pointers auto-dereference
    }
}
```

`throw X from cause` links `cause` into the new exception's `cause` field; `root_cause()`
walks that chain back to the originating exception. See [Exceptions](37-exceptions.md)
for the full `try`/`catch`/`throw` syntax.

### 48.1.2 Defining Your Own Exceptions

Extend `Exception` (or one of its subclasses) like any other class; its constructor
must call `super.init()`, as every constructor of a derived class does:

```koloq
class ConfigException extends Exception {
    fn init(msg: string) {
        super.init()
        self.message = msg
        self.error_code = 1
    }
}
```

## 48.2 `Ordering` — Three-Way Comparison

```koloq
export enum Ordering {
    LESS    = -1,
    EQUAL   =  0,
    GREATER =  1
}
```

The explicit `-1 / 0 / 1` values let you read a comparator's result as a sign, matching
the convention used by [`sort`](57-sort.md) and [`collections`](55-collections.md). Write
your own comparators the same way:

```koloq
fn cmp_int(a: int32, b: int32) -> enum Ordering {
    if a < b { return Ordering.LESS }
    if a > b { return Ordering.GREATER }
    return Ordering.EQUAL
}
```

A comparator is a first-class function value of type `fn(T, T) -> enum Ordering` (an enum
type is written `enum Name`) — see [Functions](27-functions.md) and
[Lambdas](29-lambdas.md); a generic may instead constrain its type with
`T isfrom Comparable<T>` and use `<`.

## 48.3 Actor Root Primitives

These are provided implicitly, without importing anything, because the actor model is
built into the language:

- **`Actor`** — the root class of every `actor class`. Declares the lifecycle hooks
  (`onStart`, `onStop`, `onError`, `onRestart`, `onTimer`, `onBeforeMessage`,
  `onAfterMessage`, `onFailure`, `onBeforeAwait`, `onActivate`, `onPassivate`) as virtual methods with empty default bodies; an actor overrides only
  the ones it needs. Also declares the built-in operations called through `self`:
  `self()`, `sender()`, `scheduleTimer()`, `scheduleOnce()`, `scheduleAt()`, `cancelTimer()`,
  `cancelAllTimers()`, `hasTimer()` and `stop()`. Full coverage: [Actor Classes & Spawning](39-actor-classes.md) and
  [Lifecycle & Timers](43-lifecycle-timers.md).
- **`future<T>`** — the handle for a result launched with `async`. See
  [Futures & Fan-out](41-futures.md).
- **`all_responses`/`first_response`** — block until every future of an array (or the
  first future of the array, in input order, not the first to finish) resolves; each has a
  `timeoutMs: int32` overload that throws `ActorTimeoutException` if the deadline passes
  before completion.
- **`ActorException`** — raised by the actor runtime itself (an `all_responses`/`first_response`
  timeout, a dead target actor, a registry conflict). Errors *inside* a message handler
  go through supervision (`onError`/`onRestart`), not this exception.
- **`MailboxFullException`**, an `ActorException` — a message could not enter a bounded
  mailbox (`[mailbox]` in the class's descriptor, [chapter 44](44-supervision-pools.md#a-bounded-mailbox)).
  Its `retry_after_ms` is the delay the actor's node advises before calling again, when the
  call came from another node; 0 otherwise.
- **`ActorStoppedException`**, an `ActorException` — the actor a call waited on stopped
  before it replied.
- **`CancelledException`**, an `ActorException` — the call a future waited for was cancelled
  (`lang.actor.cancel`, [88.6](88-lang.actor.md#886-the-call-context-and-cancelling-a-call)).
- **`ArrivalRefusedException`**, an `ActorException` — the node refused the call on its
  arrival (`lang.actor.refuse_arrivals`, [88.7](88-lang.actor.md#887-the-nodes-arrival-policy)).
- **`ActorTimeoutException`**, an `ActorException` — a wait passed its time limit: an
  `all_responses`/`first_response` timeout, or a call past `call_wait_timeout`
  ([chapter 44](44-supervision-pools.md)). Its `limit_ms()` is the limit, `inherited()` says
  whether the deadline its handling inherited from its chain of callers set it rather than the
  call's own delay, `origin()` names the actor that set it, and `chain()` lists the waits that led
  to the call, the first caller first, then the actor called -- each by its URL, or its class for
  an actor without identity. Its message says the same: `call timed out after 500 ms (its own
  limit); chain: the program -> Worker`.
- **`ActorDeadlockException`**, an `ActorException` — a wait would close a cycle of waits
  (`deadlock: B -> A -> B`, [chapter 40](40-messaging-sequencing.md)).
- **`RemoteActorException`**, an `ActorException` — a call on an actor reached through a
  remote path (another node, a bus) failed on that path. `target` names the actor called,
  `detail` is what the system adds. A program that runs in one process never sees it; a
  system that manages actors outside the process raises it, through one of its classes:
  `ActorUnreachableException` (the node or the link is gone), `StaleReferenceException` (the
  actor no longer exists), `DetachedReferenceException` (the reference no longer reaches it),
  `MessageTooLargeException` (`size` over `limit`, not sent), `LinkSaturatedException` (the
  link's queue is full, not sent), `NoIdentityException` (a reference to an actor without an
  identity cannot leave its node, not sent), `UnknownMessageException` (`method` unknown there, nothing
  handled), `RemoteFailureException` (the handler raised a class unknown here: `class_name`,
  `remote_message`).

A `catch (e : ActorException)` takes all of them; a narrower `catch` takes one:

```koloq
import io
import time

actor class Slow extends Actor {
    fn nap() -> int32 {
        time.sleep(time.Duration.from_millis(300))
        return 1
    }
}

fn main() {
    var s = spawn<Slow>()
    var f = async s.nap()
    try {
        var r : int32 = await first_response([f], 10)
        io.println("in time: {r}")
    } catch (e : ActorTimeoutException) {
        io.println("too slow: " + e.message)
    }
}
```

A remote error is caught by its class, by `RemoteActorException`, or by `ActorException`; its
fields say which actor and what the system added:

```koloq
import io

fn send_order(size : int64) {
    // what a system raising the error on a remote path does
    throw MessageTooLargeException("the order is too large", "bus://shop/orders", "node n2", size, 1048576)
}

fn main() {
    try {
        send_order(2000000)
    } catch (e : MessageTooLargeException) {
        io.println("{e.target}: {e.size} bytes over {e.limit}")
    } catch (e : RemoteActorException) {
        io.println("remote: " + e.message)
    }
}
```

```koloq
actor class Squarer extends Actor {
    fn square(n: int32) -> int32 { return n * n }
}

var w = spawn<Squarer>()
var f2 = async w.square(2)
var f3 = async w.square(3)
var results : array<int32> = await all_responses([f2, f3])   // [4, 9]
var f4 = async w.square(4)
var timed : array<int32> = await all_responses([f4], 5000)   // 5 s timeout
```

The library layer around actors (named registry, introspection, pools) lives in the
explicit [`lang.actor`](88-lang.actor.md) module, which does not redefine any of these
root types.

---

Continue to [`stdext` — Standard Extensions](49-stdext.md).
