# 74. `process`

`process` launches and communicates with subprocesses: a chainable `Command` builder,
a `Child` handle, captured `Output`, `ExitStatus`, and `Stdio` redirection — the shape of
Rust's `std::process::Command`.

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
fn detached() var -> int32        // returns immediately; a process this program never waits for: its pid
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
running after `timeout` is killed and reaped, and `ProcessTimeoutException` (a
`ProcessException`) is thrown, its `message` saying the delay. While it waits,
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
fn kill()                                          // ends the child at once (SIGKILL on POSIX)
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

Under Windows the child always has its own process group and job; `new_group()` changes
nothing, and `terminate` ends the job at once (no gentle stop): code 1, as `kill`.

### Detached processes

`detached()` starts a process that outlives this program and that it neither waits for
nor reads — a daemon, a server another command will talk to — and gives its pid:

```koloq no-check
var pid : int32 = process.Command.create("kamd").arg("--serve").detached()
io.println("started as {pid}")
```

Under POSIX the process runs in a **session of its own** (`setsid`): out of this program's
process group, so the terminal's Ctrl-C and its hang-up do not reach it; and after a second
fork, so that it never leads its session (it cannot take a terminal back) and is handed to
`init` (or a subreaper) at once: it never lingers as this program's zombie. Under Windows
it has no console (`DETACHED_PROCESS`) and belongs to no job of the VM's: not the job the VM
gives each child, and not the VM's own when that job lets a process leave it (a VM's job
does; a CI runner's may not, and the process then stays in it).

Its standard input, output and error are the null device, whatever `stdin()`, `stdout()`,
`stderr()` or `input()` asked: no stream ties it to this program. The program, arguments,
environment, directory and `shell` are honoured as for `start()`. There is no `Child`:
nothing to wait for; stop it by other means (its own protocol, its pid).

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

## 74.5 Limitations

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
