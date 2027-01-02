# 4. Running code

**Status: draft.**

`koloq_check_snippet`, `koloq_run_snippet` and `koloq_debug` on a snippet work on code an assistant wrote, which
nobody has read yet. `koloq_check_project`, `koloq_build`, `koloq_run`, `koloq_test` and
`koloq_debug` with `project` work on the project. This chapter defines where that code is
compiled and run, and the limits on it.

## 4.1 The snippet's directory

1. Each call of `koloq_check_snippet`, `koloq_run_snippet` or `koloq_debug` on a snippet creates a fresh directory under the system's
   temporary directory (`fs.temp`), writes the snippet's files there, compiles there —
   its cache included — and runs there.
2. The directory is removed when the call ends, whether it succeeded or not. Nothing of a
   call is seen by the next one: no cache, no file the program wrote.
3. The directory is private to the person who started `koloq-mcp` (mode `0700` where the
   platform has modes).

## 4.2 The environment of a run

A program run by `koloq_run_snippet`, or by `koloq_debug` on a snippet:

1. runs in the snippet's directory, which is its current directory and its `HOME`;
2. receives only these environment variables: `PATH`, `HOME` (the snippet's directory),
   `TMPDIR` (the same), `LANG`, and the `KOLOQ_*` variables the virtual machine needs to
   find the standard library and its resources (5.2). Nothing else of `koloq-mcp`'s
   environment is passed: no key, no token;
3. reads its standard input from the call's `stdin`, which then ends.

## 4.3 Limits

| Limit | Value | Enforced by |
|---|---|---|
| time | the call's `timeout_ms` (milliseconds), at most `--run-timeout` (seconds); without it, the tool's default, lowered to `--run-timeout` when that is smaller; a `timeout_ms` above `--run-timeout`, or not positive, is an error of the call | `koloq-mcp` ends the program (process kill) when it runs out; `timed_out` |
| heap | `--run-heap`, `64M` by default | `kqvm --heap-size`: the heap does not grow past it; exhausting it is a fault of the program (2.4 rule 4) |
| outputs | 64 KiB each, `stdout` and `stderr` | `koloq-mcp` keeps reading, so that the program never blocks on a full pipe, and drops the rest; `truncated` |
| *deviation* | the outputs are cut after 65,536 characters, not bytes; a run ended by its time limit has empty outputs (`koloq-mcp` does not read what `process.ProcessOutputTimeoutException` carries); the whole output is read before it is cut | `koloq-mcp` |
| snippet | 1 MiB, 64 files | refused before anything is written (2.2) |

1. The time counts from the start of the program, the compilation excluded. The compiler
   itself runs inside `koloq-mcp`, with no limit beyond its own (kqc specification, 6.3).
2. A program and the processes it starts (module `process`) are ended together.
   Under POSIX, the program leads its own process group and a timeout or `kill()` ends the
   group. *Deviation: under Windows, `process.Child.kill` ends one process only.*

## 4.4 The project's code

`koloq_check_project` and `koloq_build` compile the project; `koloq_run`, `koloq_test` and
`koloq_debug` with `project` run its code. That code is the project's own: it runs in the
project, with the rights and the environment of the person who started `koloq-mcp`, as
`koloq run` and `koloq test` would. `koloq-mcp` applies to it the time and output limits of
4.3 (per test for `koloq_test`, 2.8) and the heap of `--run-heap`, unless the program
declares its own. Build steps of the project (`before`/`after` tools, koloq specification 2.14)
run as `koloq build` runs them.

**Resources: which run tells the truth.** A program finds its package's resources
(`resources.package_dir`) through `KOLOQ_RESOURCE_PATH`, which only a run as `koloq`
starts it sets. A program that works under one tool may fail when started another way.

| Tool | The package's resources | Data directory |
|---|---|---|
| `koloq_run_snippet`, `koloq_debug` on a snippet | none: a snippet has no package | the snippet's directory (4.2) |
| `koloq_run`, `koloq_debug` with `project` | `<target>/resources`, as `koloq run` (koloq specification, 6.12 rule 3) | `<target>/data` |
| `koloq_test` | as `koloq test` gives them | as `koloq test` |
| `kqapp_run` | the application's own, as `kqapp` installs them | a temporary directory (4.6) |

A built program started by `kqvm` directly — not offered by `koloq-mcp` — has none of them
unless its environment says where they are (koloq specification, 7.1). A test that passes
under `koloq_test` and fails when its program is started alone is that.

## 4.5 What this is not

These limits keep an assistant's mistakes small — a loop that never ends, a program that
fills the memory or the screen, a file written in the wrong place. **They are not a
sandbox against hostile code**: a snippet runs with the rights of the person who started
`koloq-mcp`, may read the files that person may read and, unless the platform forbids it, use
the network.

1. **Network.** Where the platform lets an unprivileged process start without network
   (a new network namespace under Linux), `koloq_run_snippet` runs the program that way; elsewhere it
   has the network. Under Linux, through `unshare -rn` when an unprivileged user namespace is
   allowed; under macOS, through `sandbox-exec` with a profile that denies the
   network; each probed at start, the first that works taken. `koloq_run_snippet`, `koloq_debug` on a
   snippet and `koloq_repl` run that way. *Deviation: none under Windows, which has no such
   mechanism for an unprivileged process; there, and when the probe fails, the program has
   the network.*
2. A person who does not want an assistant to run code at all starts `koloq-mcp --no-run`.
3. Isolating the code an agent runs, beyond the limits above, is not
   `koloq-mcp`'s.
4. **What the tools cannot see: the compiler's own mistakes.** Every tool checks the code as
   the compiler sees it. A wrong translation of correct code — a miscompilation, such as
   `(a.len() > 0) == (e.lower() == "asks")` computed false when both sides are false — passes `koloq_check_snippet`, and passes `koloq_test` as long as no test covers the case.
   When a result contradicts what the code says, the next step is a minimal snippet that
   shows it, run with `koloq_run_snippet`, then an issue — not a rewrite of correct code.

## 4.6 An application

`kqapp_run` (2.14) runs code that is neither the assistant's nor the project's: a built
package, checked by `kqapp` against the trust the person configured.

1. It runs in a fresh directory, as a snippet (4.1), which is its current directory.
2. Its environment is that of 4.2, then `kqapp`'s rules (kqapp specification, 3.4), then
   the call's `env`. Nothing else of `koloq-mcp`'s environment is passed.
3. The time and output limits are those of 4.3. **The heap** is the one the program
   declares, which `kqapp` never lowers (kqapp specification, 3.6): `--run-heap` does not
   apply.
4. What 4.5 says holds here too: a trusted application still runs with the person's
   rights.

## 4.7 Under the debugger

`koloq_debug` (2.17) runs the program as `koloq_run_snippet` or `koloq_run` would, with the virtual
machine's debug adapter between `koloq-mcp` and the program.

1. `koloq-mcp` starts `koloq-vm-c99-dap` from `$KOLOQ_STD_BIN` (5.2) and speaks the Debug
   Adapter Protocol to it on its standard input and output: `launch`, `setBreakpoints`,
   `setFunctionBreakpoints`, `setExceptionBreakpoints`, `configurationDone`, then at each
   stop `stackTrace`, `scopes`, `variables`, `evaluate` and `continue`. No other client
   talks to that adapter.
2. The program's environment, directory and limits are those of the run it stands for
   (4.1 to 4.4). The time limit covers the whole debugged run, stops included; the adapter
   and the program end together when it runs out.
3. The adapter's own messages are not part of the result. A failure of the adapter itself
   (it does not start, it breaks the protocol) is an error of the call (3.3), not a run of
   the program.
4. *Deviation: a `watch` expression is evaluated by the adapter's `evaluate`,
   which reads variables and their fields; what more it evaluates is the adapter's
   (`koloq-dbg`'s watch expressions).*

## 4.8 In a session

`koloq_repl` (2.22) runs its entries in a `koloq-repl --json` process (`koloq-repl`'s specification,
7) that lives as long as its session.

1. The process is started as `koloq_run_snippet` starts a program (4.2): in a directory of its own,
   removed when the session ends, without the server's environment (`PATH`, `LANG` and the
   toolchain's variables only; `HOME` and `TMPDIR` that directory), without network where
   4.5 rule 1 allows it. `koloq-mcp` speaks to it alone, one request and one answer a line.
2. An entry that runs longer than the call's `timeout_ms` is sent `SIGINT`, which `koloq-repl`
   turns into an exception in the entry's code at its next call or backward jump; the
   session goes on. While no answer comes, `SIGINT` is sent again every 250 ms: `koloq-repl`
   ignores one that arrives before it has started the entry, and code that takes every
   exception may take the interruption and go on. When no answer has come 2 seconds after
   the first one, the process is killed and the session lost (2.22 rule 3). A blocking native call (a read, a sleep) is interrupted only
   when it returns.
3. What an entry writes is captured by `koloq-repl` and given in its result; an actor that goes
   on writing after its entry's answer is not captured.
