# 1. Concepts

**Status: draft.**

## 1.1 Command line

```
koloq-mcp [--project <dir>] [--no-project] [--read-only] [--no-run]
      [--offline] [--run-timeout <s>] [--run-heap <size>] [--log <file>]
koloq-mcp --help | --version
```

| Option | Default | Meaning |
|---|---|---|
| `--project <dir>` | the project found from the current directory (1.2) | the package or workspace the project tools work on |
| `--no-project` | — | no project: the project tools are not offered (1.2) |
| `--read-only` | — | `koloq_add` is not offered: `koloq-mcp` writes nothing in the project's sources nor its manifest (builds still write its target directory, 2.15 rule 3) |
| `--no-run` | — | `koloq_run_snippet`, `koloq_run`, `koloq_test`, `koloq_debug`, `koloq_repl` and `kqapp_run` are not offered: `koloq-mcp` runs no code |
| `--offline` | — | no network: the index tools read the store and the home only, as `koloq --offline` and `kqapp --offline` do |
| `--run-timeout <s>` | `60` | the longest run a call may ask for, in seconds (4.3) |
| `--run-heap <size>` | `64M` | the heap of a program run by `koloq_run_snippet` (4.3); a size as `kqvm --heap-size` takes it |
| `--log <file>` | — | also append the log (1.4) to `<file>` |
| `--help`, `--version` | — | print the help, or `koloq-mcp <version> (native)`, and exit 0 |

1. `koloq-mcp` takes no other argument. An unknown option, a missing value or an invalid size
   or duration is a usage error (1.5). `--project` and `--no-project` together are a usage
   error.
2. A tool that an option removes is absent from `tools/list`; calling it is an unknown
   tool (3.3).

## 1.2 The project

1. With `--project <dir>`, the project is the package or workspace of `<dir>`, found as
   `koloq` finds it (koloq specification, 1.2). A `<dir>` without a `koloq.toml` in it or
   above it is an error at start (1.5).
2. Without `--project` nor `--no-project`, `koloq-mcp` looks for a project the same way from
   its current directory — the directory the client starts it in. Finding none is not an
   error: `koloq-mcp` then runs **without a project**.
3. Without a project, the **project tools** (the column "Needs a project" of 2.1:
   `koloq_check_project`, `koloq_build`, `koloq_run`, `koloq_test`, `koloq_add`, `koloq_symbols`,
   `koloq_symbol_at`, `koloq_references`) are not offered, and `koloq_debug` refuses `project`
   (an error of the call, 3.3). The other tools never depend on the project: a snippet
   sent to `koloq_check_snippet`, `koloq_run_snippet` or `koloq_debug` sees the standard library only (2.2).
4. The project is chosen once, at start. `koloq-mcp` re-reads the project's `koloq.toml` and
   sources at each call: a change made by the assistant between two calls is seen.
5. In a workspace, a project tool takes a member as `koloq` does (`member` argument,
   koloq specification 1.3).
6. **A git worktree** of a project is a project like another: its `koloq.toml` makes it
   one, and its target directory is its own (`<dir>/target` unless the manifest or
   `KOLOQ_TARGET_DIR` says otherwise).
7. **Several `koloq-mcp` at once.** One machine may run many, each for its own project — one
   per conversation of a hub driving several assistants. They share nothing but the
   store and the home's `kqp/`, which `koloq` and `kqapp` write by copying then renaming,
   so that two processes never wait for each other nor clash (koloq specification, 5.2).
   They must not share a target directory: a `KOLOQ_TARGET_DIR` common to all of them
   makes their builds overwrite each other.

## 1.3 The protocol

1. `koloq-mcp` is an MCP server over **stdio**: one JSON-RPC message per line on standard
   input, one per line on standard output. It speaks the revisions of the `mcp` module:
   `2026-07-28`, stateless, and `2025-11-25` through `initialize` (guide, chapter 134).
2. Its server information is the name `koloq-mcp` and the toolchain version. Its
   `instructions` are one paragraph that says, in this order:
   - that these are the tools of the Koloq toolchain, and that Koloq is its own language
     whose syntax and library are not to be guessed from other languages;
   - to search and read the documentation first: `koloq_search_stdlib` and `koloq_doc` for the
     standard library, and, when the guide is installed (2.21 rule 2), `koloq_search_guide`
     for the language (keywords, the braces of a formatted string, `var` parameters,
     error codes); then to check with `koloq_check_snippet`, then run with `koloq_run_snippet`;
   - that `koloq_repl` (2.22) keeps a session from one call to the next, to try an API or a
     function step by step: declare, call, look at the value and its type;
   - with a project only: that `koloq_check_project` with `file` checks an edited file in
     seconds, and that `koloq_check_project`, `koloq_build`, `koloq_run` and `koloq_test`
     build, run and test it as `koloq` does;
   - that a diagnostic's `guide` names the guide's section that explains its code (3.2);
   - that the tools check code as the compiler sees it: when a result contradicts what
     the code says, isolate it in a minimal snippet run with `koloq_run_snippet`, and report it
     rather than rewrite correct code (4.5 rule 4).

   With `--no-run` they name no tool that runs code: they say to check with `koloq_check_snippet`,
   leave out `koloq_repl`, name `koloq_check_project` and `koloq_build` alone for a project, and
   say to isolate a contradicting result in a snippet checked with `koloq_check_snippet`.
   `--read-only` does not change them.
3. It offers tools, resources and prompts. Every tool is described with a JSON Schema of
   its arguments (`inputSchema`, chapter 2). The resources are the pages of the guide and
   of the specification (2.23), the prompts the toolchain's skills (2.24); a server without the
   archive, or without the skills, offers none and does not declare the capability.
4. Arguments that do not match the schema are refused before the tool runs, as the `mcp`
   module refuses them (3.3).
5. Calls are answered in the order they arrive; a call runs to its end before the next
   one starts. A run's own limit (4.3) bounds how long a call can hold the server.
6. `koloq-mcp` ends when its standard input ends.
7. `koloq-mcp` keeps no state from one call to the next, except the sessions of `koloq_repl`
   (2.22), which end with it.

## 1.4 What `koloq-mcp` prints

1. Standard output carries the protocol only.
2. Standard error carries the log: one line per call (`<tool> <ms> ms ok|error`), the
   start (`koloq-mcp <version>, project <dir>|none, guide <archive>|not installed`) and the problems that do not belong to a
   call. With `--log`, the same lines are appended to the file.
3. Neither the log nor a result ever holds the content of an environment variable (4.2).

## 1.5 Exit status

| Status | When |
|---|---|
| 0 | standard input ended; `--help`; `--version` |
| 1 | an error at start: a `--project` without a project, a standard library not found (5.2) |
| 2 | a command line that cannot be parsed; the usage and `koloq-mcp: error: <message>` are written on standard error |

An error inside a call never ends `koloq-mcp`: it is the call's result (3.3).
