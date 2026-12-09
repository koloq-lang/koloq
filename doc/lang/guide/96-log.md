# 96. `log`

`log` is a leveled logging framework: ordered severity levels, a filtering/formatting/
dispatching `Logger`, pluggable output `Sink`s (console, file), and structured
contextual fields via `with_field`.

```koloq
import log
```

## 96.1 The Shared Root Logger

`log`'s module-level functions share a single persistent `Logger`, built once (level
`INFO`, one `ConsoleSink`) and reused on every call — the common case needs no setup:

```koloq
var key : string = "user:42"
var err : string = "timeout"

log.info("server started")
log.warn("cache miss for {key}")
log.error("request failed: {err}")

log.set_level(log.Level.DEBUG)   // reconfigures the shared root logger
```

`log.add_sink(sink)` adds a sink to it, and `log.root() -> Logger` returns that same shared
instance, for direct configuration beyond the convenience functions.

A line is written `<milliseconds since the epoch> <LEVEL> <fields>message`
(`1795857967066 INFO server started`). A `ConsoleSink` writes `WARN` and above on standard
error, the others on standard output.

## 96.2 Levels

```koloq
export enum Level { TRACE = 0, DEBUG = 1, INFO = 2, WARN = 3, ERROR = 4, FATAL = 5 }
```

Ordered by increasing severity: an entry at level `l` is emitted only if
`l >= logger's threshold` (`set_level`).

> **`fatal()` does not terminate the process.** It only logs at the `FATAL` level —
> any actual shutdown is left to you, via `os.exit`, immediately after the call.

## 96.3 Your Own `Logger`

```koloq
import fs.temp

var log_path : string = fs.temp.create_dir_path("log_") + "/app.log"
var logger : log.Logger = log.Logger()
logger.set_level(log.Level.DEBUG)
logger.add_sink(log.ConsoleSink())
logger.add_sink(log.FileSink(log_path))   // throws LogException if the file can't be opened
```

```koloq no-check
logger.trace(msg) / debug(msg) / info(msg) / warn(msg) / error(msg) / fatal(msg)
logger.log(level: enum Level, msg: string)   // the general form the above all call
logger.is_enabled(level: enum Level) -> bool
```

Multiple sinks receive every emitted entry — a logger with both a `ConsoleSink` and a
`FileSink` writes to both on each call.

The line is formatted only for the sinks: a logger with none formats nothing, and an entry
below its level is not built at all.

A destination of your own is a class that `implements log.Sink` and gives its three methods,
`emit`, `flush` and `close`. `emit` is no `var` method: a logger held by a `val` writes
through its sinks, so a sink that keeps lines keeps them elsewhere, in a variable of the
module or in an actor:

```koloq
var lines : array<string> = []
```

```koloq
class MemorySink implements log.Sink {

    fn init() {
    }

    fn emit(level : enum log.Level, line : string) {
        lines.append(line)
    }

    fn flush() {
    }

    fn close() {
    }
}

var memory : MemorySink = MemorySink()
var kept : log.Logger = log.Logger()
kept.add_sink(memory)
kept.info("kept in memory")
io.println("{lines.len()}")          // 1
```

A `Sink` is `Closeable`: `using` closes a sink -- a `FileSink` flushes and closes its file --
when its block is left, however it is left
([37.12](37-exceptions.md#3712-closing-a-resource-with-using)).

## 96.4 Structured Fields

```koloq no-check
fn with_field(key: string, value: string) -> Logger
```

Returns a **new** `Logger` enriched with one contextual key/value pair, sharing the
original's sinks and level — the original logger is left unmodified (`slog.With`-style
enrichment, not mutation):

```koloq
var request_id : string = "r-17"
var request_log : log.Logger = log.root().with_field("request_id", request_id)
request_log.info("handling request")   // includes request_id=... in the output
```

The logger keeps its fields as key and value pairs, in the order they were added; a sink
receives them written as `key=value` before the message.

## 96.5 A Host of the Entries

A program can run under a host that takes its log entries: an embedder of the virtual
machine, which may keep a journal per actor. The host is attached from outside the
program (from C), never from Koloq. When one is:

- **each entry goes to the host first, before any formatting**: its level, its time, its
  fields as pairs, its message; the host adds the actor that wrote it. It does so for every
  logger, with or without a sink, once the entry passes the logger's level;
- **the root logger has no `ConsoleSink`**: `log.info(...)` writes nothing on the console,
  the host has it;
- **a sink the program adds still receives the formatted line**, as without a host.

Without a host, nothing changes: the root writes on the console. A program never needs to know
which case it is in. `KQVM_LOG_HOST=stderr` attaches the virtual machine's own host, which
writes each entry on standard error as a host would receive it (`log host: <level> <time>
actor <id> <key>=<value> ... | <message>`): a way to see what a host gets.

## 96.6 Limitations

- **Timestamps are milliseconds-since-epoch, not ISO-8601.** `log` deliberately avoids
  depending on [`datetime`](77-datetime.md) to stay at a low dependency level, so it has
  no calendar formatting of its own — every emitted entry's timestamp is a plain
  millisecond count, not a human-readable date string.


---

## Example Demonstrator

A complete, runnable demonstrator program is available in [`doc/lang/demo/log/`](../demo/log/):
- [`main.kq`](../demo/log/src/main.kq)
- [`README.md`](../demo/log/README.md)

---

Continue to [`cli`](97-cli.md).
