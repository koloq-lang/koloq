# Appendix K — koloq-mcp (The MCP Server for Assistants)

> **Status (2026-11-11):** works — the twenty tools, `koloq_repl` among them, tested by
> `toolchain/tests/mcp/`. The specification is
> [`doc/tools/spec/koloq-mcp`](../../tools/spec/koloq-mcp/README.md).

**koloq-mcp** is the toolchain's **Model Context Protocol server**. An assistant — Claude Code,
Antigravity, Gemini CLI, any MCP client — starts it and calls its tools instead of guessing
Koloq from other languages. With koloq-mcp, an assistant can:

- **check** a piece of code and get the compiler's diagnostics, each with the section of
  this guide that explains its code;
- **run** it, with a time and memory limit, and read what it printed;
- **look up** the standard library and this guide, instead of inventing an API;
- **work on a project**: build it, run it, test it, check one file in seconds, add a
  dependency, read its code as an editor reads it;
- **debug** a program in one call: where it stopped, its stack, its variables;
- **choose** a package of an index, and check or run an application.

koloq-mcp is a program of the toolchain, installed with the others in `$KOLOQ_STD_BIN`. It
speaks MCP on its standard input and output; nobody runs it by hand except to try it.

Contents:

- [K.1 Tutorial: give Claude Code the Koloq tools](#k1-tutorial-give-claude-code-the-koloq-tools)
- [K.2 Concepts](#k2-concepts)
- [K.3 Declaring koloq-mcp in a client](#k3-declaring-koloq-mcp-in-a-client)
- [K.4 The tools](#k4-the-tools)
- [K.5 What a result looks like](#k5-what-a-result-looks-like)
- [K.6 Limits: what koloq-mcp lets code do](#k6-limits-what-koloq-mcp-lets-code-do)
- [K.7 Command line](#k7-command-line)
- [K.8 Environment variables](#k8-environment-variables)
- [K.9 Troubleshooting](#k9-troubleshooting)
- [K.10 Limitations](#k10-limitations)

---

## K.1 Tutorial: give Claude Code the Koloq tools

`geo` is a package made with `koloq new` ([Appendix G](appendix-g-koloq.md)); its root is
`~/work/geo`.

**1. Activate the toolchain environment**, so that `koloq-mcp` is on the `PATH`, like `kqc`
(see [§3 Compilation](03-compilation.md)). Check it:

```bash
koloq-mcp --version          # koloq-mcp <version> (native)
```

**2. Lock the project once.** koloq-mcp never rewrites `koloq.lock` (K.6), so a project
just created needs its lock before an assistant can build it:

```bash
cd ~/work/geo
koloq lock
```

**3. Declare koloq-mcp for the project**, in `.mcp.json` at its root:

```json
{ "mcpServers": { "koloq-mcp": { "command": "koloq-mcp", "args": [] } } }
```

or with one command: `claude mcp add koloq-mcp -- koloq-mcp`.

**4. Start Claude Code in the project** and ask it something:

```
> Add a function that returns the perimeter of a rectangle, with a test.
```

The assistant now reads before it writes: `koloq_search_stdlib` and `koloq_doc` for the library,
`koloq_search_guide` for the language, then `koloq_check_project` with `file` after each edit,
and `koloq_test` at the end. You see each call in the conversation; koloq-mcp also writes one
line per call on its standard error (`koloq_check_project 180 ms ok`).

**5. Optional: the guide.** `koloq_search_guide` reads this guide from
`$KOLOQ_STD_DOC/koloq-doc-md.zip`, which `build/build_doc.sh` writes. Without the
archive, everything else works, and `koloq_search_guide` answers that the guide is not
installed.

---

## K.2 Concepts

**Three kinds of code.** koloq-mcp runs code that comes from three places, and treats each
its own way:

| Code | Tools | Runs |
|---|---|---|
| a **snippet**, sent by the assistant | `koloq_check_snippet`, `koloq_run_snippet`, `koloq_debug` | in a fresh temporary directory, with an empty environment, without network where the platform allows it |
| the **project**'s own code | `koloq_check_project`, `koloq_build`, `koloq_run`, `koloq_test`, `koloq_debug` with `project` | in the project, as `koloq run` and `koloq test` run it, with your rights and environment |
| an **application**, a built `.kqp` | `kqapp_run` | in a fresh directory, checked by kqapp against the trust you configured ([Appendix J](appendix-j-kqapp.md)) |

**The project.** koloq-mcp finds the project from the directory the client starts it in, as
`koloq` finds it: the nearest `koloq.toml` at or above it. `--project <dir>` names it;
`--no-project` runs without one. Without a project, the project tools are not offered.
The project is read again at each call: what the assistant just edited is seen.

**A snippet** is one file (`source`, named `main.kq`) or several (`files`, a map from
relative path to text). A directory of a snippet is a module, as in a package: `geo/geo.kq`
declares `module geo`, and `main.kq` imports it. A snippet sees the standard library only.

**No state between calls**, except in `koloq_repl`. Each call stands alone. `koloq_debug` in particular records every
stop of one run and returns them together, rather than keeping a debugging session open.
`koloq_repl` is the exception: its session keeps what its entries declared from one call to the
next, until it is reset, idle for 15 minutes, or koloq-mcp ends.

**What koloq-mcp cannot see.** Every tool checks code as the compiler sees it. A wrong
translation of correct code — a compiler bug — passes `koloq_check_snippet`. When a result
contradicts what the code says, isolate it in a minimal snippet, run it with `koloq_run_snippet`, and
report it, rather than rewrite correct code.

---

## K.3 Declaring koloq-mcp in a client

koloq-mcp is started by the client, with the project as current directory. The client must
find `koloq-mcp`: either the activated environment is on its `PATH`, or the declaration gives
the full path, `$KOLOQ_STD_BIN/koloq-mcp`. The launcher sets the toolchain's variables, so a
full path needs nothing else.

**Claude Code**, for one project — `.mcp.json` at its root:

```json
{ "mcpServers": { "koloq-mcp": { "command": "koloq-mcp", "args": [] } } }
```

**Antigravity**: `agy mcp add koloq-mcp koloq-mcp`; with options after `--`:
`agy mcp add koloq-mcp -- koloq-mcp --no-run`. One declaration serves every conversation.

**One server per conversation.** A hub that drives several assistants starts one koloq-mcp
per conversation, in that conversation's folder or git worktree:

- Claude Code: `claude --mcp-config <file>`, a file of the `.mcp.json` form with
  `"args": ["--project", "<dir>"]`;
- Gemini CLI, in its ACP mode (`gemini --acp`): the `mcpServers` of `session/new`, with
  the same command and arguments.

Several koloq-mcp may run at once on one machine. They must not share a target directory: do
not give them a common `KOLOQ_TARGET_DIR`.

**Read-only or no code at all.** `--read-only` removes `koloq_add` (nothing is written in
the sources nor the manifest; builds still write `target/`). `--no-run` removes every tool
that runs code. A reviewer that only reads is `"args": ["--read-only", "--no-run"]`.

---

## K.4 The tools

### Snippets and the language

| Tool | Does |
|---|---|
| `koloq_check_snippet` | compiles a snippet without running it; its diagnostics |
| `koloq_run_snippet` | compiles a program snippet and runs it: exit code, standard output and error |
| `koloq_repl` | runs `entries` -- declarations, statements, expressions, `:type` -- in a session that keeps its state across calls, as `koloq-repl` (appendix M) does: each entry's value and type, output, diagnostics or exception. Pass back the `session` id the first call returned; an entry running past `timeout_ms` is interrupted and the session goes on |
| `koloq_doc` | the documentation of a module or a symbol: `encoding.json`, `encoding.json.parse`, `encoding.json.JsonValue.get` — with a project, its own modules first |
| `koloq_search_stdlib` | modules and symbols of the standard library from English words (`read a file line by line`) |
| `koloq_search_guide` | sections of this guide and of the language specification from words (`format braces`, `KQC-E204`) |

### The project

| Tool | Does |
|---|---|
| `koloq_check_project` | builds the project as `koloq build` does and returns its diagnostics and package errors; with `file`, checks that file only, against the project as it is, in about a second |
| `koloq_build` | builds, with a `profile`, and lists the artifacts |
| `koloq_run` | builds a program of the project and runs it as `koloq run` does |
| `koloq_test` | runs the tests as `koloq test` does: each test's status, and what a failure reported |
| `koloq_add` | adds a dependency (`version`, `git`, `path`), as `koloq add` does |

### The project's code, as an editor reads it

| Tool | Does |
|---|---|
| `koloq_symbols` | the declarations of a file, or of the project's modules matching words |
| `koloq_symbol_at` | what the name at a line and column is: kind, type, signature, documentation, declaration |
| `koloq_references` | where a declaration is used, in the sources, the tests and the examples |

### Debugging

| Tool | Does |
|---|---|
| `koloq_debug` | runs a snippet, or the project's program, under the debugger; stops at `breakpoints` (`main.kq:16`, `src/lib.kq:11`, or a function: `geo.area`, `geo.Point.manhattan`) and where an exception is thrown; returns at each stop the place, the stack, the local variables and the `watch` expressions |

### Resources and prompts

Beside the tools, koloq-mcp offers the pages of this guide and of the language specification as
**resources** (`koloq-doc:lang/guide/24-loops.md`, read from `koloq-doc-md.zip`), and the toolchain's
skills (`$KOLOQ_STD_DOC/skills`, appendix G, `koloq skills`) as **prompts**: a client that shows
them offers `/koloq-project`, `/koloq-syntax`... as commands. Without the archive, or without the
skills, there are none. Every tool's result is also sent as `structuredContent`.

### Packages and applications

| Tool | Does |
|---|---|
| `koloq_search` | the packages of the index whose name contains a pattern |
| `koloq_info` | a package's published versions; with a `requirement`, the one it selects |
| `kqapp_info` | what an application is before running it: programs, the variables it declares, the C libraries it needs |
| `kqapp_verify` | checks a `.kqp` (files, signature, programs, whether it runs on this runtime) |
| `kqapp_run` | runs a program of an application once, its data in a temporary directory |

Not offered: `kqapp install`, `update` and `uninstall` — they change the commands of your
machine, which is your act, not an assistant's — nor `koloq publish`, `release` or anything
that writes outside the project and the caches.

---

## K.5 What a result looks like

Every result is a JSON object. A call that cannot be made — a missing argument, a file
outside the project, an untrusted URL — is an **error of the call**: its text says why, and
the assistant corrects the call. A program that fails is **not** an error of the call: it is
a result, with its exit code.

**A diagnostic** (`koloq_check_snippet`, `koloq_check_project`, the builds):

```json
{ "file": "src/main.kq", "line": 8, "column": 21, "end_line": 8, "end_column": 22,
  "severity": "error", "code": "KQC-E204",
  "message": "Module 'demo' has no member 'gret'",
  "notes": [], "suggestion": "",
  "guide": "lang/guide/appendix-i-error-codes.md#kqc-e204--name-is-not-defined" }
```

`guide` is the section of [Appendix I](appendix-i-error-codes.md) for the code;
`suggestion` names close names when the compiler gives none (`fs.create_dir_all` →
`fs.mkdir_all`).

**A run** (`koloq_run_snippet`, `koloq_run`, `kqapp_run`):

```json
{ "built": true, "diagnostics": [], "errors": [],
  "exit_code": 0, "stdout": "area 12\n", "stderr": "",
  "timed_out": false, "truncated": false, "duration_ms": 5 }
```

`koloq_run_snippet` says `compiled` where `koloq_run` says `built`. A run stopped by its time limit
has `timed_out` true and a null `exit_code`.

**A stop of `koloq_debug`:**

```json
{ "reason": "breakpoint", "file": "src/lib.kq", "line": 11, "function": "geo_area",
  "stack": [ { "function": "geo_area", "file": "src/lib.kq", "line": 11 },
             { "function": "main", "file": "src/main.kq", "line": 15 } ],
  "locals": [ { "name": "w", "type": "int32", "value": "3" },
              { "name": "h", "type": "int32", "value": "4" } ],
  "watch": [ { "expression": "w * h", "value": "12", "error": "" } ],
  "exception": null }
```

A structured value has its `fields` (or `elements`) down to `depth`. A breakpoint that
matches nothing is listed in `unmatched`; the program runs all the same.

---

## K.6 Limits: what koloq-mcp lets code do

| | Snippet | Project | Application |
|---|---|---|---|
| directory | a fresh temporary one, removed after the call | the project | a fresh temporary one |
| environment | emptied: `PATH`, `HOME` and `TMPDIR` (the temporary directory), `LANG`, the toolchain's | yours, as `koloq run` | emptied, then the variables kqapp sets and the call's `env` |
| network | none, where the platform allows it (Linux: a user namespace) | yours | yours |
| time | `timeout_ms`, 10 s by default, at most `--run-timeout` (60 s by default) | the same; per test for `koloq_test` | the same |
| heap | `--run-heap` (64 MB by default) | the same, unless the program declares its own | the program's own |
| output | each stream cut after 65,536 characters (`truncated`) | the same | the same |

1. **Your variables do not leak into a snippet.** A secret in the environment that started
   koloq-mcp is not passed to code the assistant sent.
2. **koloq.lock is never rewritten.** A build that would change the lock fails with
   `koloq`'s message; run `koloq lock` (or `koloq update`) yourself. `koloq_add` is the only
   tool that writes the manifest and the lock, and only when resolution succeeds.
3. **Secrets stay out of the conversation.** `kqapp_run` refuses a variable the
   application declares `secret` in `env`: set it in the environment that starts koloq-mcp, and
   run the application with `kqapp` yourself.
4. **This is not a sandbox.** These limits keep an assistant's mistakes small — a loop that
   never ends, a program that fills the memory or the screen. Code still runs with your
   rights and may read your files. If an assistant should run no code at all, start koloq-mcp
   with `--no-run`.

---

## K.7 Command line

```
koloq-mcp [--project <dir>] [--no-project] [--read-only] [--no-run]
      [--offline] [--run-timeout <s>] [--run-heap <size>] [--log <file>]
koloq-mcp --help | --version
```

| Option | Default | Meaning |
|---|---|---|
| `--project <dir>` | found from the current directory | the package or workspace the project tools work on |
| `--no-project` | — | no project: the project tools are not offered |
| `--read-only` | — | `koloq_add` is not offered |
| `--no-run` | — | `koloq_run_snippet`, `koloq_repl`, `koloq_run`, `koloq_test`, `koloq_debug` and `kqapp_run` are not offered |
| `--offline` | — | the index tools use the store and the home only |
| `--run-timeout <s>` | `60` | the longest run a call may ask for, in seconds |
| `--run-heap <size>` | `64M` | the heap of a snippet's run, as `kqvm --heap-size` takes it |
| `--log <file>` | — | also append the log to `<file>` |

Standard output carries the protocol only. Standard error carries the log: the start
(`koloq-mcp <version>, project <dir>|none, guide <archive>|not installed`), then one line per
call (`<tool> <ms> ms ok|error`). The log never holds the value of a variable.

Exit status: `0` when the client closes the connection, `1` for an error at start (a
`--project` without a `koloq.toml`, no standard library), `2` for a command line that
cannot be parsed.

---

## K.8 Environment variables

| Variable | Read for |
|---|---|
| `KOLOQ_STD_LIB` | the standard library: compiled against, and read by `koloq_doc` and `koloq_search_stdlib` |
| `KOLOQ_STD_BIN` | `kqvm`, `koloq`, `kqapp` and the debug adapter `koloq-vm-c99-dap` |
| `KOLOQ_STD_DOC` | the archive of this guide, `koloq-doc-md.zip` (optional) |
| `KOLOQ_HOME`, `KOLOQ_INDEX_URL`, `KOLOQ_TARGET_DIR` | the project and index tools, as `koloq` and `kqapp` read them |

The VM of an installed toolchain sets the first three when they are not set, so the toolchain's koloq-mcp
needs nothing more; an activated development environment sets them too. Without
`KOLOQ_STD_LIB` or `KOLOQ_STD_BIN`, koloq-mcp stops at start and says which; without
`KOLOQ_STD_DOC`, the guide is not installed and the rest works.

---

## K.9 Troubleshooting

| You see | Why | Do |
|---|---|---|
| `resolution would change koloq.lock, but --locked was given` | the project has no lock yet, or a dependency changed | `koloq lock` in the project, once |
| `KQC-E301 Unable to import module '<name>'` from `koloq_check_project` with `file` | one file is checked against the libraries the project built; this one was never built | build once (`koloq_build`, or `koloq build`), then check the file again |
| `koloq_doc` does not find a dependency's symbol | dependencies are read once built | build the project once |
| `the language guide is not installed` | no `koloq-doc-md.zip` in `$KOLOQ_STD_DOC` | `build/build_doc.sh`, or leave it: the other tools work without it |
| `timeout_ms is at most 60000 (koloq-mcp --run-timeout 60)` | the call asked for more than the server allows | start koloq-mcp with a larger `--run-timeout` |
| `<NAME> is a secret: set it in the environment that starts koloq-mcp` | `kqapp_run` never takes a secret from the conversation | run the application with `kqapp` yourself |
| the project tools are missing from the client | koloq-mcp found no `koloq.toml` from where the client started it | start the client in the project, or give `--project <dir>` |

To see what koloq-mcp does, give it `--log <file>`: one line per call, with its duration.

---

## K.10 Limitations

- **The project's own library, seen from a program or a test**, is read as last built:
  `koloq_check_project` with `file`, `koloq_symbol_at` and `koloq_references` need one build before
  they resolve its names there.
- **`koloq_repl`**: the entries see the standard library, not the project's modules; the
  session's heap is `koloq-repl`'s (2G), not `--run-heap`.
- **Requirements** are bare versions, as `koloq` takes them: `1.2`, not `^1.2`.
- **Network isolation** of a snippet is done under Linux (unprivileged user namespaces) and
  macOS (`sandbox-exec`); under Windows a snippet has the network.
