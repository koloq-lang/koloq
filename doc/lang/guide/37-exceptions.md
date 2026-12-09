# 37. Exceptions

Koloq supports structured exception handling with `try` / `catch` / `else` /
`finally` blocks and the `throw` statement; `try` also gives a value
([37.11 bis](#3711-bis-try-used-as-a-value)). Exceptions are class instances, typically
derived from a root `Exception` type.

## 37.1 The `try` Block

A `try` block guards a region of code. It can be followed by one or more `catch` blocks,
an optional `else` block (runs when no exception occurred), and an optional `finally`
block (always runs).

```koloq
fn f() {
    try {
        // guarded code
    } catch (e: Exception) {
        // handle the exception
    } else {
        // runs only if no exception was thrown
    } finally {
        // always runs (cleanup)
    }
}
```

## 37.2 Throwing Exceptions

`throw` raises an exception instance.

```koloq
fn g() {
    throw Exception()
}
```

## 37.3 The Exception Class

Exceptions are ordinary classes. The root `Exception` type comes from the standard module
`root`, imported implicitly into every program. It carries fields such as a type tag, message,
cause, error code, and a stack trace:

```koloq no-check
class Exception {
    var type : uint32
    var message : string
    var cause : pointer<Exception>
    var error_code : uint32
    var stack_trace : stack_trace_type

    fn init()
}
```

The `cause` field links an exception to the one that triggered it — see
[§37.10 Exception Chaining](#3710-exception-chaining). Like any class instance, an
exception is always manipulated **by reference**: a value of exception type holds the
heap address of the object, not a copy.

> The declaration in `root` also has the methods `what()`, `code()`, `root_cause()` and
> `to_string()`, and uses annotations (`#extern`, `#kqc_def`), left out above, to bind the
> class to the runtime's exception machinery. See [Annotations](46-annotations.md). The
> exceptions the language itself raises (`OutOfBoundException`, `DivisionByZeroException`,
> `KeyNotFoundException`, `TypeCastException`, …) are listed in
> [section 48.1](48-root.md#481-the-exception-hierarchy).

## 37.4 Custom Exceptions

Define a custom exception by extending the base `Exception` and chaining to its
constructor.

```koloq
class NewException extends Exception {
    fn init() {
        super.init()
        // additional initialization
    }
}

fn h() {
    throw NewException()
}
```

## 37.5 Multiple `catch` Blocks

A `try` can have several `catch` blocks for different exception types. They are tested in
order; the first matching type handles the exception.

```koloq
fn i() {
    try {
        throw Exception()
    } catch (e: NewException) {
        // handle the specific subtype first
    } catch (e: Exception) {
        // handle the base type
    }
}
```

> Order matters: place more specific exception types before their base types. A clause whose
> class an earlier clause already catches (its base, or an untyped `catch` before it), or a
> second untyped `catch`, is refused (`KQC-E285`).

One clause can take several classes, separated by `|`. The variable has the type of their
nearest common base -- `Exception` at worst -- and `is` tells the class apart:

```koloq
fn parse_ratio(text : string, by : int32) -> int32 {
    try {
        return cast<int32>(text) / by
    } catch (e : TypeCastException | DivisionByZeroException) {
        return -1
    }
}
var r : int32 = parse_ratio("12", 0)    // -1
```

Naming a class twice, or a class with its base (`Exception | TypeCastException`), is
refused: the first already catches the second (`KQC-E285`).

## 37.6 Default `catch`

A `catch` without a type parameter catches any exception.

```koloq
fn j() {
    try {
        throw Exception()
    } catch {
        // handle anything
    }
}
```

## 37.7 Accessing the Caught Exception

When a `catch` clause names a variable, that variable is bound to the exception being
handled and is usable inside the handler — its fields can be read, and it can be passed
on or re-thrown. The variable is scoped to its `catch` block.

```koloq
fn k() {
    try {
        throw NewException()
    } catch (e: NewException) {
        io.println("error_code = {e.error_code}")
        io.println("message = {e.message}")
    }
}
```

Because exceptions are handled by reference, the caught variable refers to the live
exception object (no copy is made).

## 37.8 `else` and `finally` Semantics

- `else` runs only if the `try` block completed without throwing.
- `finally` runs unconditionally, whether or not an exception was thrown or caught — it is
  the place for cleanup.
- An exception raised in `else` is not caught by the clauses of the same `try`; one raised in
  `finally` replaces the exception in flight.
- A `return`, `break` or `continue` that would leave a `finally` block is refused (`KQC-E285`):
  it would drop the exception in flight or the value being returned.

```koloq
try {
    // ...
} catch (e: Exception) {
    // ...
} else {
    // no exception path
} finally {
    // always executed
}
```

## 37.9 Re-throwing with `rethrow`

Inside a `catch` block, `rethrow` re-raises the exception currently being handled,
propagating it to the enclosing handler (in the same function or up the call stack). This
lets a handler react to an exception — log it, run partial cleanup — and still let an
outer scope deal with it.

```koloq
fn inner() {
    try {
        h()
    } catch {
        io.println("Exception has been caught")
        rethrow                     // propagate to the caller
    }
}

fn outer() {
    try {
        inner()
    } catch {
        io.println("Recaught")      // handles the re-thrown exception
    }
}
```

`rethrow` takes no operand — it always re-raises the active exception, so it is only valid
inside a `catch` block. Using it anywhere else is a compile-time error.

## 37.10 Exception Chaining

When one exception is raised in response to another, the original can be recorded as the
new exception's **cause** (its `cause` field). This preserves the root failure for
diagnostics instead of hiding it behind the higher-level exception.

### Explicit chaining with `throw ... from`

`throw <exception> from <cause>` raises an exception and records `<cause>` as its cause.
The cause must itself be an exception (a class derived from the exception root); otherwise
it is a compile-time error.

```koloq
class StorageError extends Exception {
    fn init() { super.init() }
}
class ServiceError extends Exception {
    fn init() { super.init() }
}

fn read_storage() {
    throw StorageError()
}

fn run_service() {
    try {
        read_storage()
    } catch (e: StorageError) {
        // The high-level error keeps the low-level one as its cause.
        throw ServiceError() from e
    }
}
```

### Automatic chaining

When a new exception is thrown while another is still being handled (inside a `catch`),
the in-flight exception is recorded as the cause **automatically**, unless an explicit
`from` cause was provided. The example above behaves the same with a plain
`throw ServiceError()` in the handler.

### Cause in the stack trace

For an uncaught exception, the stack trace prints the cause chain: each linked cause is
shown under a `Caused by:` section (see [§37.11](#3711-uncaught-exceptions)).

## 37.11 Uncaught Exceptions

An exception that is never caught propagates out of `main` and terminates the program with
exit status 1. The runtime prints a default message followed by a stack trace, on the
**standard error**: what the program wrote on the standard output stays its own (a pipe, a
test comparing the output). When the executable was
compiled with debug information, each frame shows the function name, the source location
(`file:line:column`), and the corresponding source line:

```
Koloq VM: Uncaught exception
Exception
Stack Trace (3 of 3 frames):
fail_or_succeed
    program.kq:16:9 > throw Exception()
main
    program.kq:28:5 > fail_or_succeed(-1)
Koloq VM boot
```

The line after the first is the exception's type, then `: ` and its message when it has
one (`KeyNotFoundException: key 'x' not found`). The outermost `Koloq VM boot` frame is
the runtime entry point. Without debug information,
the trace falls back to a compact table of function names and bytecode offsets.

If the exception has a cause (see [§37.10](#3710-exception-chaining)), each linked cause is
printed under its own `Caused by:` section:

```
Koloq VM: Uncaught exception
ServiceError
Stack Trace (3 of 3 frames):
run_service
    program.kq:31:9 > throw ServiceError()
main
    program.kq:40:5 > run_service()
Koloq VM boot
Caused by:
StorageError
Stack Trace (4 of 4 frames):
read_storage
    program.kq:22:5 > throw StorageError()
run_service
    program.kq:29:9 > read_storage()
main
    program.kq:40:5 > run_service()
Koloq VM boot
```

## 37.11 bis `try` Used as a Value

On the right of a declaration, a `return` or an assignment, `try` takes an expression
instead of a block, and each `catch` clause gives the value instead of running a block:

```koloq
import io

fn port_of(text : string) -> int32 {
    return try cast<int32>(text) catch (e : TypeCastException) 8080
}

val settings : map<string, string> = { "host": "example.org", "port": "x9" }
val host : string = try settings["host"] catch (e : KeyNotFoundException) "localhost"
val user : string = try settings["user"] catch (e : KeyNotFoundException) "guest"
val port : int32 = try cast<int32>(settings["port"])
    catch (e : KeyNotFoundException) 8080
    catch (e : TypeCastException) -1
val line = "{host} {user} {port} {port_of("9000")} {port_of("nine")}"   // "example.org guest -1 9000 8080"
```

- A clause is written as in the statement -- a class, several (`A | B`), or none -- and
  may begin a new line. It gives one expression, or a `throw`
  (`catch (e : TypeCastException) throw ConfigException(...)`).
- The values have one type, as the branches of a `match` used as a value: a literal goes
  into the type of the others; two other types are refused
  ([KQC-E374](appendix-i-error-codes.md)).
- An exception no clause takes goes on; one raised in a clause is not taken by the same
  `try`.
- There is no `else` and no `finally`: they give no value. Write the statement form for
  them ([KQC-E108](appendix-i-error-codes.md)).

## 37.12 Closing a Resource with `using`

`using` holds a resource -- an object whose class implements `root.Closeable` -- for a
block, and closes it when the block is left, however it is left: its end, a `return`, a
`break`, an exception. Several resources are closed in the reverse order.

```koloq
import io

class Door implements Closeable {
    val name : string
    fn init(name : string) {
        self.name = name
    }
    fn close() {
        io.println("closed {self.name}")
    }
}

fn walk_through() -> string {
    using (front = Door("front"), back = Door("back")) {
        return "walked through {front.name} and {back.name}"
    }                              // prints "closed back", then "closed front"
}

walk_through()
```

`using` is the `try ... finally` it stands for: an exception `close()` throws replaces the one
the block threw. The name is the block's own and is not given another value; a `nil` value
is not closed. A value whose class does not implement `Closeable` is refused (`KQC-E367`).

The standard library's resources are `Closeable`: every `io.stream.Reader` and `Writer` (an
open file, a file reader, a process's pipes), `io.lines.LineReader`, `log.Sink`, the
sockets, listeners and streams of `net`, `net.socket`, `net.tls` and `net.websocket`,
`net.http.StreamingResponse`, `db.Connection`, `Statement` and `Rows`, the archive readers
and writers of `compress`, `fs.temp.TempDir`, `fs.watch.Watcher`, `lang.ffi.Library`,
`encoding.jsonrpc.Transport`, `mcp.Client`, `ai.Stream` and `ai.acp.Client`.

