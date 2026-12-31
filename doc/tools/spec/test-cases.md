# Declarative test cases: `cases.toml`

**Status: implemented.** Every section describes what the engine does.

A **test case** is a program, how it is built and run, and what it must produce. Cases are
**data**, not code: the engine `kqtc.check` (in `kqtc.kqs`) finds them, builds and runs them
side by side, compares what they produce with what is expected, and classifies each one.
The toolchain's gate runs them through `koloq-sweep` (`toolchain/tools/kqsweep`); `koloq test`
runs the same cases in a package's `tests/` (§6).

The implementation is `toolchain/kqtc/check/`. Tests: the gate's sweeps
(`tests/run_verification.sh` and `tests/run_verification_windows.sh`, step 2), which run
every case of four directories (`tests/lang/modules/*/programs`, `tests/vm/lang/programs`,
`tests/vm/cases/programs`, `tests/lang/regression/programs`) on four builds of the virtual
machine and compare the statuses with `vm/bench/sweep_baseline.json`
(`sweep_baseline_windows.json` under Windows).

## 1. Where cases come from

A **programs directory** holds the programs, one `<name>.kq` each; its sibling
`references/` holds what they print; an optional `cases.toml` in the programs directory
describes how they are built, and declares further cases.

```text
<suite>/
  programs/
    cases.toml          optional
    hello.kq
    mylib/              a local library (imported as `import mylib`)
  references/
    hello.ref
    hello.windows.ref   optional, used under Windows
  fixtures/             optional: libraries and files the cases use
```

### 1.1 Implicit cases

1. Every `programs/<name>.kq` that has a reference is a case, identified as
   `<prefix><name>` (the prefix is the caller's). `koloq-sweep` runs, in this order,
   `tests/lang/modules/<m>/programs` (prefix `modules/<m>/`, the modules in the order of
   their names), `tests/vm/lang/programs` (`vmlang/`), `tests/vm/cases/programs` (`vm/`)
   and `tests/lang/regression/programs` (`lang/`).
2. The reference is `references/<name>.windows.ref` under Windows when that file exists,
   `references/<name>.ref` otherwise. A program without a reference is not a case.
3. Cases are listed in the order of their names (byte order).

### 1.2 Explicit cases

`[[case]]` tables in `cases.toml` declare further cases (§3): a program run in another
way, a program that must fail to compile, a program built from assembly. An explicit case
whose `program` also has a reference keeps the implicit case as well. Explicit cases come
after the implicit ones, in the order of the file; `programs = [...]` makes one case per
program, identified `<id>/<program>` (`vmlang/O2/04_array`).

## 2. How a case is built and run

1. **Local libraries.** The `import` lines of the program (and, transitively, of the
   libraries they find) name local libraries: an `import a` or `import a.b.c` whose `a` is
   a directory of the programs directory. Each is built before the program, deepest
   first, with `kqc a -s <programs> -f -d <work> -l <work> -l <stdlib> --kqs a.kqs`.
2. **Dynamic libraries.** A library named in `[build] dynamic` is built as `<name>.kqd`
   instead; a program also links one it names as a string `"<name>.kqd"` in its source
   (it loads it by path). A name in `[build] fixtures` is `fixtures/<name>/`, built as
   `<name>.kqd` before every program of the directory.
3. **The program** is built with `kqc <name>.kq -s <programs> -f -d <work> -l <work> -l
   <stdlib> --kqx <name>.kqx`, in the case's work directory.
4. **The run**: the virtual machine, its options, `-l <work>` when a `.kqd` was built, then
   the program; from the programs directory (a stack trace finds its source there),
   standard input empty, within the run timeout.
5. A case already built in its work directory is not built again (`koloq-sweep --build-dir`):
   the caller drops the directory when the compiler or the standard library changes. An
   explicit case keeps a refused build too (`build.refused`, the compiler's output), and what
   its builds wrote (`build.stdout`, `build.stderr`), so the gate's four sweeps compile each
   case once.

```toml
[build]
dynamic = ["dynlib", "dynlib_types"]
fixtures = ["plugin"]
```

## 3. Explicit cases

```toml
[[case]]
id = "os_exit_from_actor"          # unique in the file; prefixed like the implicit cases
program = "os_exit_from_actor"     # programs/<program>.kq (or .kqa, §3.2)
build = [{ lib = "workers", kind = "kqs", flags = ["--no-implicit-libs"] }]
kqc_flags = ["-O", "2"]
files = { "bin/runtime/worker.actor" = "fixtures/worker_wrong.actor" }
vm_args = ["--heap-size", "8M"]
args = ["a", "--", "b"]
env = { KOLOQ_VM_HEAP_SIZE = "8M" }
env_unset = ["KOLOQ_RUNTIME_DIR"]
cwd = "."
timeout = 20

[case.expect]
code = 7
stdout = "references/os_exit_from_actor.ref"
stderr_contains = ["{bin}/runtime/worker.actor"]
```

### 3.1 Building

| key | meaning |
|---|---|
| `program` | the program's source, in the programs directory (default: the `id`) |
| `programs` | several programs, one case each, with the same settings; `"*"`: every program of the directory that has a reference |
| `build` | libraries built first, in order: `lib` (a directory of the programs directory, or `fixtures/<dir>`), `kind` (`kqs` or `kqd`), `flags` (added to that build) |
| `build` (C) | a C library for the native interface: `{ c = "fixtures/x.c", name = "libx", flags = ["-lpthread"] }`, built by the system's C compiler (`cc -shared -fPIC`; `cl /LD` under Windows) as `<name>.dylib` (`.dll`) in the work directory, `{work}` (§3.7) |
| `kqc_flags` | added to the program's build (`-O 2`, `--heap-size 8M`, `-e start`) |

### 3.2 Assembly programs

A `program` ending in `.kqa` is assembled with `kqa -q` and linked with `kql -q` instead of
compiled (the native tools of `KOLOQ_STD_BIN`).

### 3.3 Running

| key | meaning |
|---|---|
| `vm_args` | options before the program |
| `args` | the program's arguments |
| `env`, `env_unset` | variables set, and removed, for the run (removed first: a case may remove a variable and set it) |
| `files` | files placed in the case's run directory (`<work>/run`, emptied before each run): `{ "<destination>" = "<source>" }`, the source relative to the suite; a destination under `bin/` puts the program in `bin/` too, as an installed program whose `runtime/` sits beside it |
| `stdin` | the run's standard input, written then closed (default: none, closed at once) |
| `stdin_open` | `true`, without `stdin`: a standard input nothing is written to and that stays open while the program runs -- a program that reads it waits (with `stdin`, it has no effect) |
| `cwd` | the run's directory, relative to the run directory (default: the programs directory) |
| `timeout` | seconds; a run over it is `TIMEOUT`. Default: the runner's run timeout (`koloq-sweep --run-timeout`, 30 seconds), which implicit cases get too. `koloq-sweep --min-timeout <s>` raises a shorter `timeout` to `<s>`, for a `--vm` that does more than run the program (the gate's leaks step, whose limit would otherwise count the time of `leaks`) |

Besides its `env`, an explicit case's run, its steps before the program (§3.4) and its
server (§3.5) get `KOLOQ_CHECK_VM` and `KOLOQ_CHECK_LIB`: the absolute paths of the virtual
machine the runner was given and of the standard library it builds against, for a program
that drives the toolchain itself.

### 3.4 Steps before the program

| key | meaning |
|---|---|
| `dirs` | directories created in the run directory before the run |
| `before` | tools of `KOLOQ_STD_BIN` run in the run directory before the program, in order: `[{ tool = "koloq-cldr", args = ["compile", "-i", "{run}/src", "-o", "{run}/out.ncdat"] }]`; one that fails (or times out) makes the case a `FAULT` with its output |

### 3.5 A server for the case

```toml
[[case]]
id = "roundtrip_client"            # named as the program's implicit case: replaces it
env = { KOLOQ_TLS_TEST_PORT = "{port}", KOLOQ_TLS_TEST_CERT = "{suite}/fixtures/server.pem" }
server = { program = "roundtrip_server", ready = "listening", timeout = 15 }
retry = { times = 5, on = ["connect", "handshake"] }
```

| key | meaning |
|---|---|
| `server.program` | a program of the programs directory, built beside the case's, started before it (its standard output read) and killed after it |
| `server.ready` | the line it prints once ready -- once bound, so that a client never comes before it; it is given `server.timeout` seconds (15) to print it, or the case is a `FAULT` with what it printed. A server of a case that names `{port}` announces its port on that line: `listening port=54321` |
| `server.env`, `server.args` | its own, with the case's `env` |
| `server.stdout_contains` | what it must have printed once the program is done: it is given its timeout to end on its own (a sink that ends when its client quits), then read |
| `retry.times`, `retry.on` | the program run again, up to `times` runs, waiting 200 ms more before each (200, 400, 600 ms...), when it exits with a non-zero status and its output (either stream, any case) has one of `on` -- a connection the server was not ready for. A run that exits with 0 is never run again. With `on` given, a server that does not get ready is also started again, up to `times` starts |
| `{port}` | with a server: `0` for the server, which binds it (the system picks a free port) and announces the port it got after its ready text (`port=<n>`); then that port for the case's `env` and `args`. A server that announces none makes the case a `FAULT`. No port is drawn, so cases run side by side cannot take each other's. Without a server: a TCP port of 127.0.0.1 nothing is bound to, at random in 20000-59999 |

An explicit case whose `id` is the name of an implicit one **replaces** it: a client run
with its server keeps the name, and the baseline line, of the program run alone.

A case runs on the virtual machine the runner is given: the toolchain's gate runs every
case on its four builds (release, gcstress, asan, compactstress), against the platform's
one baseline, so a case names no build. A check that needs two runs is two cases, each
with its files.

A fifth build, **`kqvm_capstress`** (`make -C vm bin/kqvm_capstress`, never by `all`), is
the capture stress: after each message, each actor at
rest is captured, its state dropped and made again from its image, in place -- its id, mailbox
and timers kept. Every program of actors gives the same result on it, save what the image means
to differ: a `transient` field takes its initialiser again at each reconstruction, and a frozen
value is frozen again, in a block of its own. An actor whose state the image cannot hold (an
actor reference or a future in a field, a native address, an object of an exclusive class)
runs on as it is; `KQVM_CAPSTRESS_REPORT=1` writes on standard error, at the end, how many
actors were made again and how many refused, with the first reason. It is a variant of
its own, **not part of the gate** (no fifth sweep, no baseline of its own): while this
phase lasts, the VM sessions run it themselves on the whole suite at each change that touches
the capture, the image, actors or the copy, and give its counts and the differences it is meant
to have in their answer.

### 3.6 What is expected

| key | meaning |
|---|---|
| `compile` | `"fail"`: the build must fail (then `stderr_contains` applies to the compiler's output); `"only"`: the build must succeed, and the program is not run |
| `code` | the exit status: a number, or `"nonzero"`; not checked when not given (as for an implicit case). A run that ends with another status than the one stated is a `MISMATCH`, except when the case states `0`: then it is a `FAULT`; `"nonzero"` and a run that exits with 0 is a `MISMATCH` |
| `stdout` | a reference file (relative to the suite); `stdout_text`: the text itself; neither: the program's reference when it has one |
| `stdout_contains`, `stdout_lacks` | fragments that must, or must not, appear in the whole output |
| `stdout_prefix` | only the lines starting with one of these are compared with `stdout` / `stdout_text` |
| `line_count` | lines of the output that must be exactly a text, counted: `[{ line = "onStart A", count = 2 }, { line = "onRestart A", at_least = 1 }]` |
| `files` | files the run must leave, byte for byte: `{ "<produced>" = "<fixture>" }`, relative to the run directory and to the suite |
| `stderr_text` | the error output, exactly (both trimmed) |
| `stderr_contains`, `stderr_lacks` | fragments that must, or must not, appear in the error output |
| `build_stdout_contains`, `build_stdout_lacks`, `build_stderr_contains`, `build_stderr_lacks` | fragments that what the builds of the case (every step, libraries included) wrote on their standard output or error must, or must not, have -- a warning, which stream a message goes to |
| `build_stderr_text` | what the builds wrote on their standard error, exactly (both trimmed): `""` for a build that writes nothing there |

A case that does not state `code`, exits with a non-zero status and prints the wrong output
is a `FAULT`, as an implicit case is.

### 3.7 Placeholders

In `env`, `args`, `vm_args` and expected text, `{bin}`, `{run}`, `{suite}` and `{work}`
stand for the absolute paths of the run's `bin/` directory, of the run directory, of the
suite (the directory holding `programs/`, `references/` and `fixtures/`) and of the case's
work directory (where its build steps put their libraries); `{port}` for a free TCP port
(§3.5). In `kqc_flags`, `{suite}` only: a file the build reads, as `--policy {suite}/fixtures/<name>.policy.toml`.

## 4. Statuses

| status | when |
|---|---|
| `PASS` | everything expected holds, and no sanitizer report |
| `FAULT` | a non-zero exit status not expected, a VM fault, a crash, a sanitizer report |
| `MISMATCH` | it ran, and produced something else |
| `COMPILE_FAIL` | the program or one of its libraries did not build (and was expected to) |
| `TIMEOUT` | a build over 120 s, or a run over its timeout |
| `ERROR` | a problem of the runner itself (a tool that cannot be started) |

## 5. Reports

`koloq-sweep -o <file>` writes the results as JSON, an array of `{"id", "status",
"detail"}` sorted by id; `--update-baseline` writes the baseline, the same array without
`detail`. The text output gives the count of each status and the changes against the
baseline: `=== vs baseline <file>: <n> change(s) ===`, then one line per changed case,
`  <id>: <before> -> <now>  '<detail>'`.

`koloq-sweep --suite <dir>` runs the cases of `<dir>/programs` alone instead of the sweep's
directories (`tests/pkg`, say): ids `<dir's name>/<case>`, no baseline
unless `--baseline` is given, one `  FAILED <id>: <status>  <detail>` line per case that
did not pass, and exit status 1 when there is one.

## 6. In a package: `koloq test`

`koloq test` (koloq specification, 6.13) runs a package's tests on this engine; the
koloq specification's chapter 8 gives the format as a package uses it. The
format is the one above, with these differences: the package graph builds what the
toolchain's suites build by hand, and a test program keeps the meaning it has always had
in a package (it passes when it exits with 0).

1. **The suite is the tests directory** (`tests/`, `[package].tests-dir`): it is at once
   the programs directory and the suite (`{suite}`). It holds:
   ```text
   tests/
     cases.toml            optional
     parse.kq              a test program
     net/client.kq         a test program (`net/client`)
     references/
       parse.ref           optional: what parse.kq must print
       net/client.ref
     fixtures/             optional: files the cases place and compare
   ```
   `references/` and `fixtures/` hold no test program.
2. **A test program is a case** named by its path without `.kq` (`net/client`): it must
   exit with 0, and, when it has a reference (`references/<name>.ref`, or
   `<name>.windows.ref` under Windows, as in 1.1), print exactly it. A program that a
   `[[case]]` names is a case of its own only when it has a reference (as in 1.2).
3. **Explicit cases** (`[[case]]`, §3) name a test program by that name (`program =
   "net/client"`) and are named by their `id` (`<id>/<program>` with `programs`). They
   take the keys of §3.1 to §3.7 but these, which the package graph replaces: the table
   `[build]`, `build`, `kqc_flags` (the profile chooses the compiler's options), and a
   program in assembly. **A case expects the status 0 unless it states `code`**, and its
   `stdout`, `files` and `expect.files` are relative to `tests/`.
4. **Building** is koloq's (koloq specification, 6.13 rule 7): each test program once,
   against the package's library, its dependencies and its test dependencies, in the
   build's profile; `compile = "fail"` is checked against what kqc reported.
5. **Running**: `kqvm -l <target> <vm_args…> <program>.kqx <args…>`, from the package's
   directory unless the case gives `cwd`, with the environment of koloq's `run` (6.12) and
   a fresh `KOLOQ_DATA_HOME` of its own; `-j` cases at a time; the timeout is the case's,
   else `--timeout`, else 60 seconds.
6. **Reports** are koloq's: lines `test <name> ... ok` or `... FAILED (<why>)`, or its JSON
   events, which carry the status of §4.

The engine's interface for this: a case may carry the program its caller built
(`Case.kqx`) or the caller's compiler message (`Case.build_failure`); then the engine
builds nothing. A `Result` carries the exit status, the standard output, the error output
and, for a `MISMATCH` of the standard output, the expected text.
