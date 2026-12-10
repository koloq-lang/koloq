---
name: koloq-build
description: Build and run a Koloq package with koloq, and read the compiler's diagnostics. Use when asked to build, compile or run Koloq code, when koloq build fails, when an error code KQC-Exxx needs explaining, or when a build seems to ignore a change. Prefer koloq over calling kqc directly whenever there is a koloq.toml.
---

# Building and running

## 1. Commands

```bash
koloq build                    # debug profile, into target/debug/
koloq build --release          # release profile
koloq run -- --name Ada        # build, then run the executable; arguments after `--`
koloq run --user-data -- ...   # use the user's real data directories (see below)
koloq build -v                 # the compiler's full output, even when it succeeds
                               # (its warnings, KQC-W..., are shown without -v)
koloq clean                    # remove target/ and .koloq/
```

In a workspace (a `koloq.toml` with `[workspace]`), commands act on the member you are in,
else on all; `-p <member>` picks one, and `koloq test` in the root asks for it.

`koloq run` gives the program its own data directory, `target/debug/data`
(`KOLOQ_DATA_HOME`), so a run never touches the user's files; `--user-data` is the
exception, use it only when the user asks for it. A run that created accounts, keys or a
database there leaves them for the next run: delete `target/debug/data` to start clean.

`kqc` alone compiles single files (`kqc prog.kq --kqx prog.kqx`). It writes its output into
`./output/`, not the current directory, and it knows nothing of `koloq.toml`: no
dependencies, no resources. Use it for a scratch experiment only.

## 2. Reading a diagnostic

```text
src/lib.kq:4:9: error[KQC-E240]: Invalid assignment: a value of type 'string' does not go in a place of type 'int32'
   4 |     var n : int32 = "x"
     |         ^
Compilation failure (1 error)
```

- **Fix the first error first.** Later errors often follow from it (a module that failed
  to compile gives `KQC-E304 ... has no object file` in every file that imports it: that one
  is never the cause).
- **The message usually says what to write.** `KQC-E299: use await / async ... for actor
  methods, not =`, `KQC-E241: A string cannot be changed in place: build a new one`. Do what
  it says before looking elsewhere.
- **Every code is explained** in `doc/lang/guide/appendix-i-error-codes.html`, with an example
  and its fix.
- An error located in `src/_<module>.kq`, a file that does not exist, is about the module as
  a whole (the compiler's view of all its files), e.g. a module that defines `main`.
- `--message-format json` gives build events as JSON lines, but the diagnostic itself is
  still the compiler's text, inside the `message` of the failing event.

## 3. Build failures that are not in your code

| symptom | cause, fix |
|---|---|
| `KQC-E301 Unable to import implicit module 'root'` | `KOLOQ_STD_LIB` points somewhere else than the toolchain's `lib/`: unset it (the kit sets it) or fix it |
| `koloq: command not found`, or an old version in `koloq --version` | `PATH` misses `<kqprefix>/bin`, or finds another installation first; a toolchain built from an older tree rejects newer syntax (e.g. `Identifier 'await' is not defined`) |
| `--locked` fails, "resolution would change koloq.lock" | a path dependency's sources changed its checksum, or the manifest changed: run `koloq lock` (without `--locked`) and commit the new lock |
| `koloq test: no test program under tests/` | add a test, or `--allow-no-tests` when the package truly has none |
| tests cannot `import myapp` | the package lacks the `kqs` target in `targets` |
| `KQC-E204: A module has no 'main' function` | a `module` file defines `fn main`: move it to the `program` file |

## 4. Before you say "it builds"

- `koloq build` exits 0, and you read its output (a warning can matter: `--warn-doc`).
- The program runs: `koloq run -- ...` with the arguments the user will use.
- `koloq test` passes (`koloq-test`).
