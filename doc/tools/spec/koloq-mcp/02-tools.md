# 2. Tools

**Status: draft.**

## 2.1 The tools

| Tool | Needs a project | Runs code | Writes | What it does |
|---|---|---|---|---|
| `koloq_check_snippet` | no | no | no | compiles a snippet without running it and returns its diagnostics (2.3) |
| `koloq_run_snippet` | no | yes | no | compiles a program snippet and runs it (2.4) |
| `koloq_doc` | no | no | no | the documentation of a module or a symbol (2.5) |
| `koloq_search_stdlib` | no | no | no | finds modules and symbols of the standard library from words (2.6) |
| `koloq_search_guide` | no | no | no | finds sections of the user guide and the language specification from words (2.21) |
| `koloq_check_project` | yes | no | `target/` | builds the project and returns its diagnostics, or checks one file of it in seconds (2.7) |
| `koloq_test` | yes | yes | `target/` | runs the project's tests (2.8) |
| `koloq_add` | yes | no | `koloq.toml`, `koloq.lock` | adds a dependency to the project (2.9) |
| `koloq_search` | no | no | the store | lists the packages of the package index (2.10) |
| `koloq_info` | no | no | the store | describes a package of the index, before adding it (2.11) |
| `kqapp_info` | no | no | the home's `kqp/` | describes an application, before running it (2.12) |
| `kqapp_verify` | no | no | no | checks a built package (`.kqp`) (2.13) |
| `kqapp_run` | no | yes | the home's `kqp/` | runs a program of an application once (2.14) |
| `koloq_build` | yes | no | `target/` | builds the project and says what it produced (2.15) |
| `koloq_run` | yes | yes | `target/` | builds a program of the project and runs it (2.16) |
| `koloq_debug` | no | yes | `target/` with a project | runs a program under the debugger and returns what it saw at each stop (2.17) |
| `koloq_repl` | no | yes | no | runs entries in a session that keeps its state from one call to the next, as a REPL (2.22) |
| `koloq_symbols` | yes | no | no | the declarations of a file of the project, or of the project matching words (2.18) |
| `koloq_symbol_at` | yes | no | no | what the name at a position of the project is: its kind, type, documentation and declaration (2.19) |
| `koloq_references` | yes | no | no | where a declaration of the project is used (2.20) |

**What a client is told** (each tool's MCP `annotations`): the tools that only read -- `koloq_check_snippet`,
`koloq_doc`, `koloq_search_stdlib`, `koloq_search_guide`, `koloq_check_project`, `koloq_search`,
`koloq_info`, `kqapp_info`, `kqapp_verify`, `koloq_symbols`, `koloq_symbol_at`, `koloq_references` --
are `readOnlyHint: true` (their writes are caches and `target/`); `koloq_build`, `koloq_test` and
`koloq_add` write the project's files and are `destructiveHint: false`; the tools that run code
(`koloq_run_snippet`, `koloq_repl`, `koloq_debug`, `koloq_run`, `kqapp_run`) keep the default,
`readOnlyHint: false` and `destructiveHint: true`: a client asks before running them.

Beside the tools, `koloq-mcp` offers the guide's and the specification's pages as resources (2.23) and
the kit's skills as prompts (2.24).

The tools fall in six groups:
- **snippets and the language**: `koloq_check_snippet`, `koloq_run_snippet`, `koloq_repl`, `koloq_doc`,
  `koloq_search_stdlib`, `koloq_search_guide`;
- **the project**: `koloq_check_project`, `koloq_build`, `koloq_run`, `koloq_test`, `koloq_add`;
- **the project's code**, read as the editor reads it (the language server's library,
  `kqtc.lsp`): `koloq_symbols`, `koloq_symbol_at`, `koloq_references`;
- **debugging**: `koloq_debug`, on a snippet or a program of the project;
- **packages**, to choose what to add: `koloq_search`, `koloq_info`;
- **applications**, built packages as `kqapp` handles them (`kqapp` specification):
  `kqapp_info`, `kqapp_verify`, `kqapp_run`.

**Not offered**: `kqapp install`, `update`, `uninstall` — they change the commands of the
person's machine, which is that person's act, not an assistant's; `koloq publish`,
`release`, `index check` and the commands that write outside the project or the caches.

1. The names are stable: a tool keeps its name and its meaning; a tool removed is not
   given to another one.
2. An argument added later is optional, so that a client written for an earlier version
   keeps working.
3. Every result is a JSON object, described for each tool below; chapter 3 defines how it
   is carried and how errors are told.

## 2.2 Snippets

`koloq_check_snippet` and `koloq_run_snippet` take the code to check as a **snippet**: either `source` or
`files`, not both, not neither.

| Argument | Type | Meaning |
|---|---|---|
| `source` | string | one file, named `main.kq` |
| `files` | object, from path to string | several files: each key is a relative path ending in `.kq`, with `/`, without `..` nor a leading `/` |

1. A snippet holds at most 1 MiB of text, counted in UTF-8 bytes, all files together, and at most 64 files.
2. The files are written into a fresh directory (4.1) and compiled as `kqc` compiles a
   program from a directory (kqc specification, 2.1), or a library (2.3, `kind`).
3. A snippet imports the **standard library** only. It does not see the project, nor any
   package: a snippet that needs one is checked with `koloq_check_project` instead.
4. The paths in the diagnostics of a snippet are the snippet's own (`main.kq`,
   `geo/shape.kq`), never the directory it was written to.

## 2.3 `koloq_check_snippet`

Compiles a snippet without running it.

| Argument | Type | Default | Meaning |
|---|---|---|---|
| `source` / `files` | 2.2 | — | the snippet |
| `kind` | `"program"` or `"module"` | `"program"` | a program (`--kqx`), or a library: its files form the module named by their `module` declaration (`--kqs`) |
| `warn_doc` | `"off"`, `"basic"` or `"strict"` | `"off"` | as `kqc --warn-doc` (documentation comments specification, 6.2) |

**Result:**

```json
{ "ok": false,
  "diagnostics": [ { "file": "main.kq", "line": 3, "column": 9, "end_line": 3, "end_column": 10,
                     "severity": "error", "code": "KQC-E204",
                     "message": "Identifier 'x' is not defined",
                     "notes": [], "suggestion": "",
                     "guide": "lang/guide/appendix-i-error-codes.md#kqc-e204--name-is-not-defined" } ] }
```

1. `ok` is true when the snippet compiles: no diagnostic of severity `error`. Warnings do
   not change it.
2. `diagnostics` holds every diagnostic, warnings and notes included, in the order `kqc`
   prints them; each is the diagnostic object (3.2).
3. A snippet that compiles has an empty `diagnostics`, or its warnings.
4. Nothing is run, and nothing of the compilation is kept (4.1).

## 2.4 `koloq_run_snippet`

Compiles a program snippet and runs it.

| Argument | Type | Default | Meaning |
|---|---|---|---|
| `source` / `files` | 2.2 | — | the snippet, a program |
| `args` | array of strings | `[]` | the program's arguments (`os.args()` after the program's name) |
| `stdin` | string | `""` | the program's standard input; it ends after this text |
| `timeout_ms` | integer | `10000`, or `--run-timeout` when smaller | the longest run, at most `--run-timeout` (4.3) |

**Result:**

```json
{ "compiled": true, "diagnostics": [],
  "exit_code": 0, "stdout": "hello\n", "stderr": "",
  "timed_out": false, "truncated": false, "duration_ms": 12 }
```

1. When the snippet does not compile, `compiled` is false, `diagnostics` is as for
   `koloq_check_snippet`, and nothing is run: `exit_code` is `null`, the outputs are empty.
2. Otherwise the program runs under the limits of chapter 4. `exit_code` is the program's
   status; a program ended by its limit has `timed_out` true and `exit_code` `null`.
3. `stdout` and `stderr` are the program's outputs, as UTF-8 text (an invalid byte becomes
   U+FFFD), each cut after 64 KiB; `truncated` is true when either was cut.
4. A fault of the virtual machine (an uncaught exception, a heap exhausted) is a run like
   another: its status and its message on `stderr`. It is not an error of the call (3.3).
5. `duration_ms` is the run's time, compilation excluded.

## 2.5 `koloq_doc`

The documentation of a module or a symbol, as its documentation comments give it.

| Argument | Type | Meaning |
|---|---|---|
| `symbol` | string | a qualified name: a module (`encoding.json`), a declaration of a module (`encoding.json.parse`, `io.lines.LineReader`), a member of a type (`encoding.json.JsonValue.get`) |

**Result:**

```json
{ "symbol": "encoding.json.parse", "kind": "function", "module": "encoding.json",
  "signature": "fn parse(text : string) -> JsonValue",
  "summary": "Parses JSON text into a `JsonValue` tree.",
  "doc": "<the comment, in Markdown>",
  "members": [],
  "guide": "65-encoding.json.md" }
```

*Implementation: the project's modules are those of the source directories of its packages (`[build].source-dir`), each file named by its `module` declaration; a program's declarations are not found. Its dependencies are found once built, in the libraries the editor imports (`kqtc.lsp.workspace.package_lib_dirs`).*

1. **Where it looks.** With a project, first in the project's own modules: their
   documentation comments, read from the sources as `koloq-doc` reads them (`kqtc.doc`), the
   sources as they are at the call, without a build. Then in the documentation embedded
   in the libraries (documentation comments specification, 6.3): the standard library's,
   then those of the project's dependencies once built (`target/`). A name of the project
   that is also a name of a library is the project's.
2. **The name.** The longest prefix of `symbol` that is a module is the module; the rest
   names a declaration of it, then a member of that declaration. In a library, only
   exported declarations are found, and the members a user of the type can reach (no
   `private`). In the project's own modules, every declaration is found, exported or not:
   the assistant works inside them.
3. `kind` is one of `module`, `function`, `class`, `struct`, `enum`, `actor`, `const`,
   `variable`, `typedef`, `typealias`, `method`, `field`, `variant`, `message`.
   `signature` is the declaration as written, without `export` nor its body; for a
   module, empty.
4. `members`: for a module, its exported declarations; for a type, its reachable members;
   each `{ "name", "kind", "summary" }`, in source order. Otherwise empty.
5. `doc` is the whole comment, its tags included, as Markdown; `summary` its first
   sentence (documentation comments specification, 2).
6. `guide` is the file of the user guide's chapter about the module
   (`doc/lang/guide/<file>`), when the module has one, else empty. For a declaration of the
   project, the result also has `file` and `line`, where it is declared (relative to the
   project root).
7. **Not found.** A name found nowhere is an error of the call (3.3) whose message lists up
   to five close names (`did you mean encoding.json.parse?`): names of the same module
   first, then of all modules, by edit distance.

## 2.6 `koloq_search_stdlib`

Finds modules and symbols of the standard library from words.

| Argument | Type | Default | Meaning |
|---|---|---|---|
| `query` | string | — | words, in English (`read a file line by line`, `sha256`, `json parse`) |
| `limit` | integer | `10` | the most results, from 1 to 50 |

**Result:**

```json
{ "results": [ { "symbol": "io.lines.LineReader", "kind": "class",
                 "summary": "Reads a stream line by line." } ] }
```

1. The search covers the exported declarations of every module of the standard library,
   the modules themselves, and their members: their names, split at `.` and `_`, and
   their summaries.
2. A word matches a name part exactly or by its start, or a word of the summary; case is
   ignored, and so are the words `a`, `an`, `the`, `of`, `to`, `in`.
3. Results are ranked by the number of words matched, then a match in the name before a
   match in the summary, then a module before its declarations, then by name. Equal
   results keep that order from one call to the next.
4. No result is not an error: `results` is empty.
5. The search is the same with or without a project: the dependencies' libraries are not
   searched (their documentation is reached through `koloq_doc`).

## 2.7 `koloq_check_project`

Builds the project and returns its diagnostics, as `koloq build` does (koloq
specification, 6.11) — or, with `file`, checks one file of it against the project as it
is, without building.

| Argument | Type | Default | Meaning |
|---|---|---|---|
| `member` | string | the workspace as `koloq build` takes it | a workspace member (1.2 rule 5) |
| `tests` | boolean | `false` | also compile the test programs, without running them (`koloq test --no-run`) |
| `file` | string | — | check this source file only, relative to the project root (rules 6 to 9) |

**Result:**

```json
{ "ok": true, "diagnostics": [], "errors": [] }
```

1. The build goes through the dependencies as `koloq build` does: resolution, the lock,
   fetching — but never writing `koloq.lock` when it would change it, or when there is
   none: that is an error, `koloq`'s message for `--locked` (``resolution would change
   koloq.lock, but --locked was given — run `koloq lock` (or `koloq update`) and commit
   the result``), so that a check does not change the project's files outside
   `target/`.
2. `diagnostics` are those of the compiler, for every unit compiled, each a diagnostic
   object whose `file` is relative to the project root.
3. `errors` are the package errors that stop a build before the compiler (a manifest, a
   resolution, a fetch), each `{ "file", "line", "column", "message" }`, placed as `koloq`
   places them (koloq specification, 1.5); `file` and the position are empty when unknown.
4. `ok` is true when the build succeeds.
5. The build's outputs stay in the project's target directory, as after `koloq build`.

**One file.** What an assistant asks after each edit of a large package is "does this file
still compile, against the project as it is?", in seconds rather than the minutes of a
build.

6. With `file`, the file is analysed as the editor analyses it (`kqtc.lsp.workspace`,
   `kqtc.lsp.analysis`): its package found from its directory, the other files of its
   module read from their sources as they are at the call, the package's other modules
   and the dependencies from their libraries as last built (the target directory, the
   store as the lock gives them), nothing downloaded and nothing written.
7. `diagnostics` are those of that file only, up to type checking; `ok` is true when it
   has no error. `tests` does not apply.
8. A dependency missing from the store (never fetched) is an `errors` entry
   (`<name> is not in the store: build the project once`), not a fetch.
9. A file that passes this check can still fail a build — at link time, or through
   another file that uses it: the build (no `file`) remains the proof.

*Implementation: the build is `koloq build --message-format json --locked`, its events read on standard error; a diagnostic of a build is the object koloq gives (koloq specification 6.10: its span, `notes` and `suggestion`), the close names of 3.2 rule 4 added when its `suggestion` is empty. With `file`, the package's other modules and the dependencies are read from their libraries as last built (`target/`, the store), as the editor reads them, not from their sources: an import of one never built is `KQC-E301`, with an `errors` entry that says to build the project once (rules 6 and 8). A project without `koloq.lock` (a package just created) builds only after `koloq lock` (rule 1).*

## 2.8 `koloq_test`

Runs the project's tests, as `koloq test` does (koloq specification, 6.13).

| Argument | Type | Default | Meaning |
|---|---|---|---|
| `member` | string | the current member | the member whose tests run |
| `filter` | string | — | as the `<filter>` of `koloq test` |
| `doc` | boolean | `false` | the doc tests only (`--doc`) |
| `timeout_ms` | integer | `60000`, or `--run-timeout` when smaller | the longest run of one test, at most `--run-timeout` |

**Result:**

```json
{ "ok": false, "built": true, "diagnostics": [], "errors": [],
  "passed": 11, "failed": 1,
  "tests": [ { "name": "net/client", "status": "fail",
               "detail": "line 3 differs: expected 'ok', got 'error'" } ],
  "truncated": false }
```

1. When the build fails, `built` is false, `diagnostics` and `errors` are as for
   `koloq_check_project`, and no test runs.
2. `tests` lists every test, in the order `koloq test` runs them; `status` is `pass`,
   `fail` or `timeout`; `detail` is empty for a test that passes, else what `koloq test`
   reports of it, cut after 4 KiB.
3. `ok` is true when every test passes. No test at all is `ok` with empty `tests`.
   *Implementation: `koloq test` without a test to run builds nothing; `built` is then true.*
4. The tests run with the rights of the person who started `koloq-mcp`, in the project: they
   are the project's own code (4.4).
5. `--no-run` removes this tool.

## 2.9 `koloq_add`

Adds a dependency to the project, as `koloq add` does (koloq specification, 6.3).

| Argument | Type | Meaning |
|---|---|---|
| `name` | string | the package |
| `version` | string | a requirement, a bare version as `koloq` takes it (`1.2`: the same major, at least 1.2.0) |
| `git`, `tag`, `rev`, `branch`, `subdir` | strings | a git source |
| `path` | string | a path source, relative to the package |
| `test` | boolean | a test dependency (`--test`) |
| `features` | array of strings | the features to enable |
| `member` | string | the workspace member |

**Result:** what changed, as `koloq add --json` writes it (koloq specification, 6.5,
*What changed*).

1. The arguments follow the rules of `koloq add`: one source, one of `tag`, `rev`,
   `branch` with `git`, `subdir` only with `git`. A rule broken is an error of the call,
   with `koloq`'s own message.
2. As with `koloq add`, `koloq.toml` and `koloq.lock` are written only when resolution
   succeeds; otherwise neither changes.
   *Implementation: the result is the JSON of `koloq add --json` as it is, its paths absolute; a call that koloq refuses is an error of the call with koloq's message.*
3. `kqp` archives and tools (`--kqp`, `--tool`) are not offered: an assistant adds a
   source dependency; the rest is done with `koloq` by hand.
4. `--read-only` removes this tool.

## 2.10 `koloq_search`

Lists the packages of the package index, as `koloq search` does (koloq specification,
6.22).

| Argument | Type | Meaning |
|---|---|---|
| `pattern` | string | keep the packages whose name contains it, ignoring case; none: all |
| `index` | string | the index: a name of `config.toml` or an URL, as `koloq --index` takes it; none: the project's, else `KOLOQ_INDEX_URL`, else the official index |

**Result:** the object of `koloq search --json`.

1. No index configured is an error of the call, with `koloq`'s message.
2. No package matching is not an error: `packages` is empty.

*Implementation: `koloq search --json`, run in the project root (its index configuration), else in `koloq-mcp`'s current directory; `--offline` of `koloq-mcp` is given to `koloq`.*

## 2.11 `koloq_info`

Describes a package of the index, as `koloq info` does (koloq specification, 6.23).

| Argument | Type | Meaning |
|---|---|---|
| `name` | string | the package |
| `requirement` | string | a requirement, a bare version (`1.2`): its version is selected and described |
| `index` | string | as for `koloq_search` |

**Result:** the object of `koloq info --json`.

1. With a requirement, the version selected is fetched into the store, as `koloq info`
   fetches it; nothing is written in the project.
2. The assistant adds the package with `koloq_add` (2.9), which re-reads the index.

*Implementation: a requirement is a bare version, as `koloq` takes it (`1.2`, the highest version from 1.2 of the same major, MVS); `^1.2` is refused with `koloq`'s message. The same holds for `version` of `koloq_add`.*

## 2.12 `kqapp_info`

Describes an application before it runs, as `kqapp info` does (kqapp specification, 2.8).

| Argument | Type | Meaning |
|---|---|---|
| `application` | string | an application in a form of `kqapp` (kqapp specification, 2.1): a file, an `https://` URL, `github:<owner>/<repo>[@<tag>]`, or `<name>[@<requirement>]` of an index |
| `checksum`, `signer` | strings | the trust of an URL or a `github:` form (`sha256:<hex>`, `ed25519:<hex>`) |
| `index` | string | the index of a `<name>` form |

**Result:** the object of `kqapp info --json`: its versions, and for the one selected its
description, its programs, the variables it declares and the C libraries it needs.

1. The trust rules are `kqapp`'s: an URL or a `github:` form without `checksum` nor
   `signer` is an error of the call (kqapp specification, 2.1 rule 1).
2. The archive selected is downloaded into the home's `kqp/` and checked, as `kqapp info`
   does; nothing is installed nor run.
3. A file is read where the person's rights allow; its path is relative to the project
   root, else to `koloq-mcp`'s current directory.

## 2.13 `kqapp_verify`

Checks a built package without installing nor running it, as `kqapp verify` does (kqapp
specification, 2.7) — typically the one `koloq pack` just made.

| Argument | Type | Meaning |
|---|---|---|
| `file` | string | the `.kqp`, as in 2.12 rule 3 |
| `signer` | string | require this key's signature |

**Result:** the object of `kqapp verify --json` (kqapp specification, 2.7 rule 6):

```json
{ "schema_version": 1, "ok": true, "name": "zlog", "version": "1.4.0", "profile": "release",
  "abi": "koloq-1.0.0-beta.2", "files": 12, "signer": "ed25519:…",
  "programs": ["zlogcat"], "runs_here": true, "runtime_abi": "koloq-1.0.0-beta.2",
  "problems": [] }
```

1. `ok` is false when the archive does not check, or its signature does not, or `signer`
   is given and does not match; each reason is a line of `problems`, `kqapp`'s message.
2. `programs` is empty for a library, which is not a problem (kqapp specification, 2.7
   rule 3).
3. What the archive says is given even when a check fails: a refused signature or another
   `signer` leaves `programs` and `runs_here` filled; only an archive that cannot be read
   leaves them empty.

## 2.14 `kqapp_run`

Runs a program of an application once, as `kqapp run` does (kqapp specification, 2.2),
under the limits of chapter 4 (4.6).

| Argument | Type | Default | Meaning |
|---|---|---|---|
| `application`, `checksum`, `signer`, `index` | 2.12 | — | the application and its trust |
| `program` | string | the only one | as `--program` |
| `args` | array of strings | `[]` | the program's arguments |
| `stdin` | string | `""` | its standard input |
| `env` | object, from name to string | `{}` | as `--env NAME=VALUE`, for the variables the application declares |
| `timeout_ms` | integer | `10000`, or `--run-timeout` when smaller | the longest run, at most `--run-timeout` |

**Result:** as `koloq_run_snippet`'s (2.4), without `compiled` and `diagnostics`.

1. Fetching, trust and the choice of the program are `kqapp`'s (kqapp specification, 2.1);
   a failure of them — an untrusted URL, a library, an ABI identity that is not the
   runtime's, a required variable missing (kqapp specification, 3.4 rule 6) — is an error
   of the call, with `kqapp`'s message. Nothing runs then.
2. The run is `kqapp`'s (kqapp specification, chapter 3), with `--temp-data`: the program
   writes its data in a temporary directory removed at the end, never in the person's
   application data.
3. A variable declared `secret` (kqapp specification, 3.5) may not be given in `env`: an
   assistant would have it in its context. It is an error of the call: `DATABASE_URL is a
   secret: set it in the environment that starts koloq-mcp`; the secrets of `koloq-mcp`'s own
   environment are not passed either (4.6 rule 2), so an application that requires one
   does not run through `kqapp_run`.
4. `--no-run` removes this tool.

*Implementation: `kqapp info --json` first (the trust, and the variables declared `secret` for rule 3), then `kqapp run --print --json --data <dir>`, whose command `koloq-mcp` runs: the data directory is in the call's directory, removed with it (rule 2, as `--temp-data`). A variable that `kqapp` would give only as a secret is an error of the call.*

## 2.15 `koloq_build`

Builds the project, as `koloq build` does (koloq specification, 6.11), and says what it
produced.

| Argument | Type | Default | Meaning |
|---|---|---|---|
| `member` | string | the workspace as `koloq build` takes it | a workspace member (1.2 rule 5) |
| `profile` | string | `"debug"` | the profile (`debug`, `release`, or one of the manifest, koloq specification 2.6) |

**Result:**

```json
{ "ok": true, "diagnostics": [], "errors": [],
  "artifacts": [ { "package": "zlog", "version": "1.4.0", "kind": "kqx",
                   "path": "target/debug/zlogcat.kqx", "member": false } ] }
```

1. The build is the one of `koloq_check_project` (2.7): its rules 1 to 5 hold, the lock
   included. `koloq_check_project` answers "does it compile"; `koloq_build` also builds with
   the profile asked and gives the artifacts.
2. `artifacts` are the `artifact` events of `koloq build --message-format json` (koloq
   specification, 6.10), in their order, each `path` relative to the project root. A
   build that fails has the artifacts built before the failure.
3. Under `--read-only` the tool stays: a build writes in the target directory only, never
   in the sources nor the manifest.

## 2.16 `koloq_run`

Builds a program of the project and runs it, as `koloq run` does (koloq specification,
6.12), under the limits of chapter 4 (4.4).

| Argument | Type | Default | Meaning |
|---|---|---|---|
| `member` | string | as `koloq run` selects it | the member whose program runs |
| `profile` | string | `"debug"` | as for `koloq_build` |
| `args` | array of strings | `[]` | the program's arguments |
| `stdin` | string | `""` | its standard input; it ends after this text |
| `timeout_ms` | integer | `10000`, or `--run-timeout` when smaller | the longest run, at most `--run-timeout` |

**Result:** as `koloq_run_snippet`'s (2.4), with `built` in place of `compiled`, and `errors` as for
`koloq_check_project`.

1. When the build fails, `built` is false, `diagnostics` and `errors` say why, and nothing
   runs.
2. The program runs as `koloq run` runs it (rule 3 there): `KOLOQ_RESOURCE_PATH` and
   `KOLOQ_DATA_HOME` in the target directory, the project root as current directory.
3. `--no-run` removes this tool.

*Implementation: the command is the one `koloq run --print --json` gives (its VM, its arguments, its directory and the variables it adds), run with the environment of the person who started `koloq-mcp` under them, without the network namespace of `koloq_run_snippet` (4.4).*

## 2.17 `koloq_debug`

Runs a program under the debugger, stops where it is asked to, and returns what it saw at
each stop: one call, no session to keep (rationale below).

| Argument | Type | Default | Meaning |
|---|---|---|---|
| `source` / `files` | 2.2 | — | a program snippet; or, instead of a snippet: |
| `project` | boolean | `false` | the program of the project, built as `koloq_run` builds it (`member`, `profile` as there) |
| `breakpoints` | array of strings | `[]` | where to stop: `<file>:<line>` (the snippet's or the project's paths, as in the diagnostics) or a function's qualified name (`main`, `geo.area`) |
| `stop_on_exception` | `"none"`, `"uncaught"` or `"all"` | `"uncaught"` | also stop where an exception is thrown |
| `watch` | array of strings | `[]` | expressions evaluated at each stop, as the debugger evaluates them |
| `max_stops` | integer | `10` | the most stops recorded, from 1 to 100 |
| `depth` | integer | `2` | how deep a structured value is expanded (fields, elements), from 0 to 5 |
| `args`, `stdin`, `timeout_ms` | 2.4 | — | as for `koloq_run_snippet` |

**Result:**

```json
{ "compiled": true, "diagnostics": [],
  "stops": [ { "reason": "breakpoint", "file": "main.kq", "line": 12, "function": "area",
               "stack": [ { "function": "area", "file": "main.kq", "line": 12 },
                          { "function": "main", "file": "main.kq", "line": 20 } ],
               "locals": [ { "name": "w", "type": "int32", "value": "3" },
                           { "name": "shape", "type": "Rect", "value": "Rect",
                             "fields": [ { "name": "h", "type": "int32", "value": "4" } ] } ],
               "watch": [ { "expression": "w * 2", "value": "6", "error": "" } ],
               "exception": null } ],
  "unmatched": [],
  "exit_code": 0, "stdout": "12\n", "stderr": "",
  "timed_out": false, "truncated": false, "stops_truncated": false, "duration_ms": 40 }
```

1. A snippet is compiled as for `koloq_run_snippet`, with the debug information; one that does not
   compile is answered as `koloq_run_snippet` answers it (2.4 rule 1), with an empty `stops`.
2. The program runs under the debug adapter of the virtual machine (`koloq-vm-c99-dap`,
   the one `koloq-dbg` uses), with the limits of 4.3, in the directory of 4.1 — or, with
   `project`, as `koloq_run` runs it (4.4).
3. At each stop, `koloq-mcp` records the place, the stack (innermost first), the locals of
   the innermost frame and the `watch` values, then continues. After `max_stops` stops it
   no longer stops, and `stops_truncated` is true; the program runs to its end.
4. `reason` is `breakpoint`, `function` or `exception`; for an exception, `exception` is
   `{ "type", "message" }`, else `null`.
5. A value is the debugger's text of it; a structured value has its `fields` (or
   `elements`) down to `depth`, each list cut after 50 entries. A `watch` expression that
   does not evaluate has its `error`, and an empty `value`.
6. A breakpoint that matches no line or function is not an error of the call: it is
   listed in `unmatched` (`[]` when every breakpoint matched), and the program runs.
7. The keys come in the order of the example, whether the program compiled or not; with
   `project`, `errors` (as for `koloq_check_project`, 2.7 rule 3) follows `diagnostics`.
8. `--no-run` removes this tool.

*Implementation: the adapter is `koloq-vm-c99-dap` of `$KOLOQ_STD_BIN`, started with `--heap-size` of `--run-heap` (and, with `project`, the VM arguments of `koloq run --print`). `stdin` is given to the adapter (`launch`, its `stdin`), which feeds it to the program through a pipe. A function is named in the stack as Koloq writes it (`geo.area`, `geo.Point.manhattan`; from the VM's `geo_area`, `geo_Point@manhattan` and the module the frame's file declares), and a breakpoint on a qualified name is set under the VM's forms too. Deviation: a `watch` that the adapter cannot evaluate has the adapter's message as its `error`.*

**Why no session.** An assistant reasons better on a whole record than step by step, one
call replaces ten exchanges, and `koloq-mcp` keeps no state between calls (1.3 rule 7). A
debugging session (start, step, inspect, stop) may come later, if the AI bench shows it is
needed.

## 2.18 `koloq_symbols`

The declarations of a file of the project, or of the whole project matching words — the
editor's outline and symbol search (`kqtc.lsp.features.symbols`).

| Argument | Type | Default | Meaning |
|---|---|---|---|
| `file` | string | — | a source file, relative to the project root |
| `query` | string | — | words matched against the names of every declaration of the project |
| `limit` | integer | `50` | the most results, from 1 to 200 |

One of `file` and `query` is given, not both.

**Result:**

```json
{ "symbols": [ { "name": "Shape.area", "kind": "method", "file": "src/geo/shape.kq",
                 "line": 14, "signature": "fn area() -> float64",
                 "summary": "The area of the shape." } ],
  "truncated": false }
```

1. With `file`, every declaration of the file, members included, in source order; with
   `query`, the declarations of the project's modules whose name matches, ranked as
   `koloq_search_stdlib` ranks (2.6 rules 2 and 3).
2. The sources are read as they are at the call, without a build; a file that does not
   parse gives the declarations that were read, and its diagnostics in `diagnostics`.
3. `kind` is a kind of `koloq_doc` (2.5 rule 3); `summary` is the first sentence of the
   declaration's documentation comment, or empty.

*Implementation: each declaration also has `symbol`, its qualified name (`geo.Point.manhattan`; empty in a program); with `file` the result also has `diagnostics`, the parser's. A file is read by `kqtc.doc` (its documentation comments); `query` looks through the modules of the project as `koloq_doc` reads them (2.5).*

## 2.19 `koloq_symbol_at`

What the name at a position of the project is: the editor's hover and go-to-definition
(`kqtc.lsp.features.hover`, `definition`).

| Argument | Type | Meaning |
|---|---|---|
| `file` | string | a source file, relative to the project root |
| `line`, `column` | integers | the position, 1-based, the column in characters (code points) |

**Result:**

```json
{ "name": "parse", "kind": "function", "symbol": "encoding.json.parse",
  "type": "fn(text : string) -> JsonValue",
  "signature": "fn parse(text : string) -> JsonValue",
  "doc": "<the comment, in Markdown>",
  "declaration": { "file": "", "line": 0, "module": "encoding.json" } }
```

1. `type` is the type of the name at that place, as the hover shows it: for a variable,
   its type; for a function or a method, its signature type.
2. `declaration` is where the name is declared: in the project, `file` and `line`; in a
   library, `module`, with `file` empty — the assistant reads its documentation with
   `koloq_doc(symbol)`.
3. No name at the position is not an error: the result is `{ "name": "" }`.

*Implementation: the file is analysed as `koloq_check_project` with `file` analyses it (2.7 rule 6): a name of the project's own library used from a program or a test is resolved once the project was built, and its `declaration` is then read from the project's sources (`file`, `line`). A name the analysis does not resolve has an empty `kind` and a null `declaration`. `type` is the compiler's text of the type (`array<string, None>`). A position outside the file is an error of the call.*

## 2.20 `koloq_references`

Where a declaration of the project is used: the editor's find-references
(`kqtc.lsp.features.references`, `workspace_refs`).

| Argument | Type | Default | Meaning |
|---|---|---|---|
| `file`, `line`, `column` | 2.19 | — | a name: its declaration, or a use of it |
| `include_declaration` | boolean | `true` | also list the declaration itself |
| `limit` | integer | `200` | the most references, from 1 to 1000 |

**Result:**

```json
{ "symbol": "geo.Shape.area",
  "references": [ { "file": "src/main.kq", "line": 20, "column": 11, "text": "    io.println(s.area())" } ],
  "truncated": false }
```

1. The references are searched in every source of the project (all members of a
   workspace), in file order then position order; `text` is the line, cut after 200
   characters.
2. A name declared in a library has its uses in the project listed the same way.

*Implementation: the sources searched are those the editor searches (`kqtc.lsp.workspace.workspace_roots`: the packages of the workspace and their path dependencies), and the `tests/` and `examples/` directories of the project's packages; `column` is the first character of the name.*

## 2.21 `koloq_search_guide`

Finds sections of the user guide and of the language specification from words: what the
language does, which `koloq_doc` and `koloq_search_stdlib`, made for the library, do not answer
(reserved words, the braces of a formatted string, default values, `var` parameters…).

| Argument | Type | Default | Meaning |
|---|---|---|---|
| `query` | string | — | words, in English (`reserved words`, `string interpolation braces`, `default parameter value`, `var parameter string`), or a diagnostic code (`KQC-E264`) |
| `source` | `"guide"`, `"spec"` or `"all"` | `"all"` | where to search |
| `limit` | integer | `5` | the most sections, from 1 to 20 |

**Result:**

```json
{ "results": [ { "file": "lang/guide/22-formatted-strings.md", "heading": "22.3 Escaping Braces",
                 "anchor": "223-escaping-braces",
                 "text": "<the section, in Markdown, cut after 8 KiB>",
                 "truncated": false } ] }
```

1. **What it reads.** The **Markdown archive** of the development kit,
   `$KOLOQ_STD_DOC/koloq-doc-md.zip` (5.2): one zip file that holds the Markdown sources
   of the user guide (`lang/guide/`, its appendices included) and of the language
   specification (`lang/spec/`), at those paths. `koloq-mcp` reads it with the standard
   module `compress` (`ZipReader`), one entry at a time; nothing is extracted to disk.
2. **Without it.** The archive is an optional part of the development kit, recommended
   with `koloq-mcp`; `koloq-mcp` works without it:
   - the tool is still offered, so that an assistant learns why it cannot answer and can
     tell the person; each call is then an error of the call (3.3): `the language guide
     is not installed: install the development kit's Markdown documentation
     ($KOLOQ_STD_DOC/koloq-doc-md.zip); meanwhile, koloq_doc and koloq_search_stdlib cover the
     standard library`;
   - an archive that cannot be read (not a zip, truncated) is treated as absent, and the
     log says why (1.4);
   - the diagnostics' `guide` is empty (3.2 rule 5); every other tool works unchanged;
   - the start line says it (1.4), and so do the server's `instructions` (1.3 rule 2),
     which then leave `koloq_search_guide` out of the advised order.
3. **Loading.** At the first call that needs it, `koloq-mcp` reads the archive and builds its
   index of sections in memory (about 1.4 MB of text for the guide and the specification),
   in `koloq-mcp`'s own heap, not a run's. Before each later call it compares the archive's
   modification time with the one it loaded: an archive installed, replaced or removed
   while `koloq-mcp` runs is seen from the next call.
4. **The unit** is a section: a heading and its text down to the next heading of the same
   or a higher level. `file` is the entry's path in the archive; `heading` is the
   heading's text.
5. The ranking is that of `koloq_search_stdlib` (2.6 rules 2 and 3), the heading in place of
   the name and the section's text in place of the summary; then a guide section before a
   specification one, and a shorter section first.
6. A diagnostic code as `query` returns its entry of the guide's appendix I (meaning,
   example, fix) first, then the sections that cite the code.
7. No result is not an error: `results` is empty.

## 2.22 `koloq_repl`

Runs Koloq entries -- declarations, statements, expressions -- in a session that keeps its
state from one call to the next, as `koloq-repl` does for a person (its specification). An
assistant tries an API or puts a function right step by step; `koloq_run_snippet` compiles and runs a
whole program each time.

| Argument | Type | Default | Meaning |
|---|---|---|---|
| `entries` | array of strings | — | the entries, in order, each as one would type it (several lines in one string for a function or a class); `:type <expr>` and `:doc <name>` too; 1 to 50 |
| `session` | string | — | a session an earlier call returned; absent, a new session |
| `reset` | boolean | `false` | with `session`: start it again, empty, under the same id |
| `timeout_ms` | integer | `10000`, or `--run-timeout` when smaller | the longest one entry may run, at most `--run-timeout` (4.3) |

**Result:**

```json
{ "session": "r1",
  "results": [ { "entry": "var x : int32 = 41", "kind": "declaration", "diagnostics": [],
                 "interrupted": false, "stdout": "", "stderr": "", "duration_ms": 46 },
               { "entry": "x + 1", "kind": "value", "value": "42", "type": "int32",
                 "diagnostics": [], "interrupted": false, "stdout": "", "stderr": "",
                 "duration_ms": 89 } ],
  "session_lost": false }
```

1. Each entry's result is the answer of `koloq-repl --json` to it (`koloq-repl`'s specification,
   7: `kind`, `value`, `type`, `diagnostics`, `exception`, `interrupted`, `stdout`,
   `stderr`, `duration_ms`), with `entry`, the entry itself, in place of its `id`. An entry
   that does not build, or throws, does not stop the next ones: their state is the
   session's, as in `koloq-repl`.
2. A new session's id is `r<n>`, `n` counting the sessions of this `koloq-mcp`. A `session`
   that is not one of the open sessions is an error of the call (3.3), which says to start a
   new one.
3. An entry that runs longer than `timeout_ms` is interrupted (4.8 rule 2): its result has
   `kind` `interrupted`, and the session goes on. When the session's process does not
   answer any more -- it did not stop, or it ended -- the last result has `kind` `lost` and a
   `message`, the next entries are not run, `session_lost` is true and the session is
   closed.
4. At most 4 sessions are open; one without a call for 15 minutes is closed, and a new
   session closes the one used longest ago when 4 are open. They all end with `koloq-mcp`.
5. `--no-run` removes this tool.

*Deviations: the heap of the session is `koloq-repl`'s
(its launcher's `KOLOQ_KOLOQ_REPL_HEAP_SIZE`, 2G), not `--run-heap`: the entries are compiled in
the same process; the entries see the standard library, not the project's modules.*

## 2.23 Resources: the guide and the specification

The pages of the user guide and of the language specification, as MCP resources: an
assistant (or the person, in a client that shows resources) reads a whole chapter instead
of the sections `koloq_search_guide` returns.

1. One resource per Markdown page of `koloq-doc-md.zip` under `lang/guide/` and
   `lang/spec/` (5.2, the archive of 2.21): URI `koloq-doc:<path>`
   (`koloq-doc:lang/guide/24-loops.md`), name the path, `mimeType` `text/markdown`, a
   description saying which document it belongs to.
2. They are listed at start; `resources/read` reads the page from the archive, nothing
   extracted. A URI that is not one of them is the error `-32002` (resource not found).
3. Without the archive there are no resources, and the `resources` capability is not
   declared. `resources/templates/list` answers an empty list.

## 2.24 Prompts: the kit's skills

The skills the kit ships for coding agents (`$KOLOQ_STD_DOC/skills/<name>/SKILL.md`, which
`koloq skills` links into the agents' directories), as MCP prompts: a client that does not
read skills directories offers them as commands (`/koloq-project`).

1. One prompt per skill: its name the skill's, its description the `description:` of the
   skill's header, no arguments. `prompts/get` returns one user message, the skill's text
   without its header.
2. They are listed at start, sorted by name. Without the skills there are no prompts, and
   the `prompts` capability is not declared.
