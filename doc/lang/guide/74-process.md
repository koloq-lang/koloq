# 74. `process`

`process` launches and communicates with subprocesses: a chainable `Command` builder,
a `Child` handle, captured `Output`, `ExitStatus`, and `Stdio` redirection — the shape of
Rust's `std::process::Command` — and a `Pty` for a program that needs a terminal.

```koloq
import process
import time
```

This module is not for actors (Koloq's own concurrency primitive, see
[Part X](38-actors-overview.md)) — it launches real OS-level subprocesses.

## 74.1 Building and Running a Command

```koloq
import fs.temp

var cmd : process.Command = process.Command.create("ls")
cmd.arg("-la")
cmd.current_dir(fs.temp.create_dir_path("ls_"))     // a directory of its own, empty
var status : process.ExitStatus = cmd.run()      // inherits stdin/stdout/stderr, waits
io.println("exit_code={status.code()} ok={status.success()}")
```

Or run a shell line directly: `process.Command.shell("ls -la | wc -l")`.

Builder methods (all mutate `self` and return it, so they chain):

| Method | Description |
|---|---|
| `arg(value)` / `args(values)` | Append one or more arguments |
| `env(key, value)` | Set/override one variable for the child |
| `env_clear()` | Don't inherit the parent's environment at all |
| `env_remove(key)` | Remove one inherited variable |
| `current_dir(path)` | Working directory for the child |
| `stdin(mode)` / `stdout(mode)` / `stderr(mode)` | `Stdio.INHERIT` (default) / `Stdio.PIPE` / `Stdio.NULL` |
| `input(text)` | The child's whole standard input, written by `output()` / `output_timeout()`, then closed (sets stdin to `PIPE`) |
| `new_group()` | Start the child in a process group of its own even when its stdin is a terminal (POSIX; see [Process groups](#process-groups)) |

## 74.2 Running and Capturing Output

```koloq no-check
fn run() var -> ExitStatus        // waits; inherited stdio by default
fn output() var -> Output         // waits; forces stdout+stderr to PIPE and captures them
fn output_timeout(timeout: time.Duration) var -> Output   // the same, killed past the delay
fn start() var -> Child           // returns immediately (named `start`, not `spawn` — `spawn` is reserved for actors)
fn start_pty(cols: int32, rows: int32) var -> Pty   // returns immediately; the child is on a pseudo-terminal (74.5)
```

```koloq
var out : process.Output = process.Command.create("git").arg("status").output()
io.println("code={out.code}")
io.println(process.stdout_string(out))
```

`Output.code`, `.stdout`/`.stderr` (`array<uint8, 0>`); `process.stdout_string(o)` and
`process.stderr_string(o)` decode them to `string`: as UTF-8 when the bytes are well-formed
UTF-8, one character per byte (Latin-1) otherwise.

`output_timeout` bounds the wait, as `subprocess.run(timeout=)` does: a process still
running after `timeout` is killed and reaped, and `ProcessOutputTimeoutException` is
thrown: a `ProcessTimeoutException` (itself a `ProcessException`), its `message` saying the
delay, its `stdout` and `stderr` (`array<uint8>`) the end of what the child had written
until then: the last 64 KiB of each stream, and what was still in its pipes. Bytes the
child held in a buffer of its own are not there. While it waits,
`output_timeout` keeps at most 64 MiB of each stream: a child that writes more is no
longer read, waits on its full pipe, and the delay runs out (a command that writes
without a pause, such as `yes`, does not fill the memory). `output()`, with no delay,
keeps everything:

```koloq
try {
    var out : process.Output = process.Command.create("sleep").arg("5").output_timeout(time.Duration.from_seconds(1))
} catch (e : process.ProcessTimeoutException) {
    io.println(e.message)      // timed out after 1000 ms
}
```

`input(text)` feeds the child, as `subprocess.run(input=)` does: `output()` and
`output_timeout()` write the text to its standard input and close it, so a program that
reads to the end of its input ends:

```koloq
var out : process.Output = process.Command.create("sort").input("b\na\n").output()
io.print(process.stdout_string(out))     // a, b
```

The text is written before the output is read: keep it within a pipe's buffer (64 KiB on
Linux and macOS) when the child may write before it has read all of it. For more, use
`start()` and `Child.stdin()`.

## 74.3 `Child` — a Running Process

```koloq
var child : process.Child = process.Command.create("cat").stdin(process.Stdio.PIPE).stdout(process.Stdio.PIPE).start()
```

```koloq no-check
fn wait() -> ExitStatus
fn wait_timeout(timeout: time.Duration) -> bool    // true: it ended in time; wait() then gives its status
fn kill()                                          // ends the child and its process group at once (SIGKILL)
fn terminate(grace: time.Duration) -> ExitStatus   // SIGTERM, then SIGKILL past `grace`, then waits
fn signal(sig: enum os.signal.Signal)
fn stdin() -> io.stream.Writer / stdout() -> io.stream.Reader / stderr() -> io.stream.Reader
fn stdout_ready(timeout: time.Duration) -> bool / stderr_ready(timeout: time.Duration) -> bool
fn pid() -> int32
```

```koloq
var w : io.stream.Writer = child.stdin()
_ = w.write("hello\n")
w.close()
io.print(child.stdout().read_all())       // hello
io.println("exit_code={child.wait().code()}")
```

`stdin()`/`stdout()`/`stderr()` only work for a stream opened with `Stdio.PIPE` — the
default `INHERIT` connects the child directly to the parent's own streams. A `Child` is an
exclusive class ([31.11](31-classes.md#3111-objects-never-copied-exclusive-class)): never copied,
given to an actor by `mov`, which leaves the original holding no process.

### Polling without blocking

`read` on a child's stream waits until the child writes something or closes it, so an
empty string always means the end of the stream. A program that must not block — an
event loop talking to a child — asks first with `stdout_ready(timeout)` /
`stderr_ready(timeout)`: `true` when a read returns at once (data is waiting, or the
stream has ended), after waiting up to `timeout`; a zero timeout only looks.

```koloq
var ticker : process.Child = process.Command.create("echo").arg("tick").stdout(process.Stdio.PIPE).start()
var out : io.stream.Reader = ticker.stdout()
var running : bool = true
while running {
    if ticker.stdout_ready(time.Duration.from_millis(0)) {
        var chunk : string = out.read(8192)
        if chunk.len() == 0 {
            running = false            // end of stream: the child closed it
        } else {
            io.print(chunk)            // handle the data
        }
    }
    // ... the loop's other work: draw the screen, read events
}
_ = ticker.wait()
```

Like `stdout()`, both throw `ProcessException` when the stream is not in `PIPE` mode.

Under Windows, `signal` sends two signals: `SIGTERM` ends the child and what it started (as
`kill`), and `SIGINT` reaches the child alone, as a Ctrl+Break through the console the two share
(the child is started in its own process group, as under POSIX, so the console's Ctrl+C does not
reach it); a child started by another Koloq program takes it as `SIGINT`. Any other signal, or a
parent without a console, throws `ProcessException`.

### Process groups

On POSIX a child leads a **process group of its own** whenever its standard input is not a
terminal: `kill()` and `terminate()` then reach the whole group — what the child started
too, the commands of a shell line. `signal()` reaches the child alone.

A process that leads a group of its own is not in the child's, and goes on when the child is
killed. That is the case of what a Koloq program starts with `process`, a terminal as standard
input aside: a server started by a child that is a Koloq program outlives a `kill()` of that
child, on every system. The program that started it is the one that stops it.

`terminate(grace)` stops in two steps: `SIGTERM` to the group, which lets every process
of it clean up; if a process of the group still runs after `grace`, `SIGKILL` to the group;
then it waits for the child and gives its status (`signal()` 15 when `SIGTERM` ended it, 9
when `SIGKILL` did). A child that had already ended gives its status.

```koloq
var server : process.Child = process.Command.create("sh").arg("-c").arg("sleep 30 & wait").start()
var st : process.ExitStatus = server.terminate(time.Duration.from_seconds(cast<int64>(5)))
io.println("stopped by a signal: {st.terminated_by_signal()}")   // true under POSIX (signal() 15: the shell and its `sleep` both ended); false under Windows
```

A child whose standard input **is the terminal** keeps the terminal's group by default,
for a child in another group is stopped (`SIGTTIN`) as soon as it reads the terminal: an
interactive tool would freeze. Such a child receives the terminal's Ctrl-C with this
program, and `kill()` / `terminate()` reach it alone. `Command.new_group()` gives it a
group of its own all the same — for a child that does not read the terminal, a server
started from an interactive program:

```koloq
var daemon : process.Child = process.Command.create("sleep").arg("30").new_group().start()
_ = daemon.terminate(time.Duration.from_seconds(cast<int64>(2)))   // the whole group, terminal or not
```

Under Windows the child always has a group of its own, a job; `new_group()` changes nothing.
`terminate` gives its `SIGTERM` to a child that is a Koloq program, and ends any other child
and its job at once.

## 74.4 `ExitStatus`

```koloq no-check
fn code() -> int32
fn success() -> bool                    // code() == 0 and not terminated by a signal
fn terminated_by_signal() -> bool
fn signal() -> int32                    // throws ProcessException unless terminated_by_signal()
```

Under Windows, which has no signals, `terminated_by_signal()` is always `false` and
`code()` is the process's 32-bit exit code read as signed: `exit -1` gives `-1`, and a
crash gives its NTSTATUS (`0xC0000005`, an access violation, gives `-1073741819`).

## 74.5 `Pty` — a Program on a Pseudo-Terminal

A full-screen program — an editor, a pager, a shell with its line editing — asks its
terminal for its size, switches it to raw mode and draws with escape sequences. Given
pipes it does none of that. `start_pty` gives the child a **pseudo-terminal**: a terminal
whose other side is this program, which then plays the screen and the keyboard.

```koloq no-check
fn start_pty(cols: int32, rows: int32) var -> Pty      // on Command
fn pty_available() -> bool                             // false under Windows before 10 1809

// Pty — exclusive
fn output() var -> PtyReader                 // the reading side, given once
fn write(data: array<uint8>) -> int32        // typed to the program; all of it, or throws
fn write_text(value: string) -> int32        // the same, as UTF-8
fn resize(cols: int32, rows: int32) var      // the program is told
fn cols() -> int32 / rows() -> int32
fn pid() -> int32
fn wait() -> ExitStatus
fn wait_timeout(timeout: time.Duration) -> bool
fn terminate(grace: time.Duration) -> ExitStatus
fn kill()
fn signal(sig: enum os.signal.Signal)
fn close() var                               // hangs the terminal up

// PtyReader — exclusive
fn read(max: int32) -> array<uint8>          // waits; an empty array is the end
fn ready(timeout: time.Duration) -> bool     // true when read returns at once
fn close() var
```

```koloq
var pty : process.Pty = process.Command.create("sh").arg("-c").arg("stty size; read line; echo \"got $line\"")
    .env("TERM", "xterm-256color").start_pty(100, 30)
var screen : process.PtyReader = pty.output()
_ = pty.write_text("hello\r")                    // typed: Enter is a carriage return
var chunk : array<uint8> = screen.read(4096)
while chunk.len() > 0 {                          // an empty read: the program ended
    io.print(chunk.from_utf8())                  // 30 100, hello, got hello
    chunk = screen.read(4096)
}
io.println("exit_code={pty.wait().code()}")
```

`arg`, `env`, `env_clear`, `env_remove` and `current_dir` apply as for `start()`. The three
standard streams are the terminal: `stdin`, `stdout`, `stderr`, `input` and `new_group`
are not read. `TERM` is not set — it names what *this* program can display, which only
it knows: give it with `env`. Sizes go from 1 to 32767.

**Bytes, not text.** What a terminal carries is the program's bytes as they are: escape
sequences, and under a Windows pseudo-console the sequences that draw its screen. A chunk
may end inside a sequence or inside a UTF-8 character, and the next read gives the rest;
the example above decodes each chunk because its child writes plain ASCII. A terminal
emulator feeds the bytes to its parser instead. What is typed goes the other way:
`write_text("ls\r")`, an arrow key as its sequence (`\x1b[A`), **Ctrl-C as byte 3**, which
interrupts the program as the key would, on every system.

**The end of the output** is an empty read: the program has ended and everything it wrote
has been read — or the terminal was closed. It is the same on every system; a process the
program left running is cut off from the terminal then.

**A wait reads, and keeps.** A program whose output nobody reads stops: past what the
terminal holds it waits for room, on every system, and under macOS its very exit waits
until its terminal is emptied. So `wait`, `wait_timeout` and `terminate` read the output
while they wait and keep it: they always end, and the `PtyReader` gives what they kept
first, in order, then the rest and the end, as if it had been read all along. Nothing is
lost and nothing is thrown away; what is kept is held in memory until it is read, so a
program that writes a great deal while it is waited for, and is never read, costs that
much memory. `close()` drops what was kept with the rest.

### Who reads: an actor

`read` waits for the program to write, without holding a thread of the VM: the other
actors run meanwhile. But an actor that waits in `read` answers no message, so reading
and writing belong to two owners. `output()` gives the reading side as an object of its
own, a `PtyReader`; both it and the `Pty` are exclusive classes
([31.11](31-classes.md#3111-objects-never-copied-exclusive-class)), given to an actor by `mov`:

```koloq
actor class Screen {
    // reads the terminal to its end; here it only counts what a real one would draw
    fn show(out : process.PtyReader) -> int32 {
        var total : int32 = 0
        var chunk : array<uint8> = out.read(4096)
        while chunk.len() > 0 {
            total = total + chunk.len()
            chunk = out.read(4096)
        }
        return total
    }
}

fn run_on_a_screen() {
    var term : process.Pty = process.Command.create("sh").arg("-c").arg("read line; echo \"got $line\"").start_pty(80, 24)
    var out : process.PtyReader = term.output()
    var screen = spawn<Screen>()
    var drawn = async screen.show(mov out)       // the actor waits in read()
    term.resize(120, 40)                         // this one keeps the window
    _ = term.write_text("typed meanwhile\r")     // and the keyboard
    var bytes : int32 = await drawn              // the program ended
    io.println("drawn={bytes > 0} exit_code={term.wait().code()}")
}

run_on_a_screen()                                // drawn=true exit_code=0
```

A loop that must not wait and has no actor — one that also draws its own screen — asks
`ready(timeout)` first, as with `stdout_ready`: `true` when a read returns at once, bytes
or the end.

### Stopping it

The program leads a process group of its own — under POSIX a session of its own, whose
controlling terminal is the pseudo-terminal — so `kill()` and `terminate(grace)` reach
what it started, with the two steps of [`Child.terminate`](#process-groups). `close()`
hangs the terminal up, as closing a window does: under POSIX the session gets `SIGHUP`,
under Windows the programs attached to the pseudo-console are ended; a read under way
gives the end, `write` and `resize` then throw, and `wait` still answers. A `Pty` and its
reader that are no longer held hang up the same way, and so does the end of this program:
unlike a `Child` on pipes, a program on a terminal does not outlive the one that holds it.

```koloq
var shell : process.Pty = process.Command.create("sh").arg("-c").arg("sleep 30 & wait").start_pty(80, 24)
var st : process.ExitStatus = shell.terminate(time.Duration.from_seconds(cast<int64>(5)))
io.println("stopped by a signal: {st.terminated_by_signal()}")   // true: the shell and its `sleep` both ended
```

Under Windows the pseudo-console is ConPTY: `SIGINT` cannot be sent to a program on it
(write byte 3), `terminate` ends its job at once unless it is a Koloq VM, and what the
reader gets is the console's screen redrawn as escape sequences, not the program's bytes
one for one. Every refusal is a `ProcessException`: a size out of range, a system without
pseudo-terminals, a program not found, `output()` asked twice, a write to a closed
terminal or to a program that ended without reading it, an object given away by `mov`.

## 74.6 Limitations

- **Bytes that are not well-formed UTF-8** are decoded one character per byte
  (Latin-1) by `stdout_string`/`stderr_string`, never replaced nor refused; decode
  `Output.stdout` yourself (see [`text`](58-text.md)) for another policy.

Every launch/wait/communicate failure throws `ProcessException` (extends `Exception`,
see [`root`](48-root.md)) — e.g. the program is not found:
`cannot start 'nope': no such file or directory (ENOENT)`, [the system's cause](48-root.md#the-systems-cause).


---

## Example Demonstrator

A complete, runnable demonstrator program is available in [`doc/lang/demo/process/`](../demo/process/):
- [`main.kq`](../demo/process/src/main.kq)
- [`README.md`](../demo/process/README.md)

---

Continue to [`os.signal`](75-os.signal.md).
