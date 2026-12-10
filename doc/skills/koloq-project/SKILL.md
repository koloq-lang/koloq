---
name: koloq-project
description: Start here in any Koloq project (a directory with a koloq.toml, or .kq sources). The toolchain environment, the package layout, the work loop (edit, koloq build, koloq test), where the language guide and the standard library reference are, and the rules that keep an agent from guessing. Load before writing or changing Koloq code, and when a Koloq command is not found or cannot find the standard library.
---

# Working in a Koloq project

Koloq is its own language with its own standard library and toolchain. It is **not** a
dialect of Rust, Kotlin, Swift or TypeScript: syntax and API names that look plausible by
analogy are often wrong. The rule that matters most: **look it up, then let the compiler
check it.** Never present code as working until `koloq build` and `koloq test` have passed.

## 1. The environment

The toolchain is installed under a directory, written `<kqprefix>` in these skills, with
three subdirectories: `bin/` (`koloq`, `kqc`, `kqvm`, `koloq-doc`, `koloq-dbg`...), `lib/` (the
standard library) and `doc/` (the documentation). It differs from one machine to another.
When `koloq` is already on `PATH`, `<kqprefix>` is the parent of its directory:

```bash
KQPREFIX=$(dirname "$(dirname "$(command -v koloq)")")   # e.g. /home/ada/koloq
ls "$KQPREFIX"                                          # bin  doc  lib
```

Otherwise ask the user where Koloq is installed; do not search the disk for another copy
(an older toolchain elsewhere compiles a different language).

```bash
export PATH=<kqprefix>/bin:$PATH
export KOLOQ_STD_LIB=<kqprefix>/lib     # optional: the toolchain sets it; a wrong one gives KQC-E301
koloq --version                        # koloq 1.0.0-rc.1+b32 (build 32)
koloq env doctor                       # "no problems found"
```

Each shell command may start a fresh shell: set the two variables in the same command as
the tool, or check `command -v koloq` first. `koloq env` prints what the project resolves
(toolchain, profile, source, tests and target directories).

## 2. A package

```text
myapp/
  koloq.toml          the manifest: name, version, targets, dependencies
  koloq.lock          the resolved dependencies (commit it; koloq writes it)
  src/
    main.kq           `program main` with `fn main()`: the executable
    lib.kq            `module myapp`: the logic, used by the program and by the tests
  tests/
    myapp.kq          a test program: `program myapp_test`, exit 0 = pass
  target/             build output (never edit, never commit)
```

`koloq new myapp` creates this (`koloq.lock` and `target/` come with the first build),
with `targets = ["kqx", "kqs"]`. Keep the split:
the logic goes in the module, the program only parses arguments and calls it. Tests
import the module, so a package with tests needs the `kqs` target.

A file starts with `program <name>` (an executable, one `fn main()`) or `module <name>` (a
library). **A module never defines `main`** (KQC-E204, "A module has no 'main' function").

## 3. The work loop

1. Read before writing: `koloq-syntax` for the language at a glance, then the guide chapter
   of the construct and the reference page of each standard-library function you call
   (section 4).
2. Write a small piece.
3. `koloq build`: fix every error, read the first one first (`koloq-build`).
4. `koloq test`: add a test for what you wrote (`koloq-test`).
5. `koloq run -- <args>` to see it work.

Do not write a large program in one go and compile it at the end: an early wrong guess
(a method name, a mutability rule) repeats everywhere.

## 4. Where the documentation is

| what | where (installed) |
|---|---|
| the language guide: the language, the standard library's chapters, the appendices | `<kqprefix>/doc/lang/guide/NN-*.html` |
| the standard library, one page per function and type | `<kqprefix>/doc/stdlib/<module>/` (e.g. `doc/stdlib/io/println.html`) |
| the standard library's user chapters (48 onwards) | `<kqprefix>/doc/stdlib/guide/` |
| every compiler error code | `doc/lang/guide/appendix-i-error-codes.html` |
| `koloq`, the manifest, the lock | `doc/lang/guide/appendix-g-koloq.html` |
| format specifiers of `"{x:...}"` | `doc/lang/guide/appendix-d-format-specifiers.html` |

The chapters to read first for a given construct: declarations and immutability (04),
strings and literals (07, 22), arrays and maps (09, 11), structs and classes (15, 31),
functions and lambdas (27, 29), exceptions (37), actors (38 to 44), modules (45).
A dependency's API is in its own doc comments: `koloq doc --deps --format md` generates
it into `target/doc/`.

**When the MCP server `koloq-mcp` is available** (its tools are named `nx_*`, `nxpkg_*`):
`koloq_search_stdlib` and `koloq_doc` before using an API, `koloq_check_snippet` before giving code,
`koloq_check_project` with `file` after editing a file. To try an API or a function step by
step, `koloq_repl` keeps a session across calls: declare, call, look at the value and its type,
correct, call again (pass back the `session` it returned). `koloq_run_snippet` runs a whole program
once; `koloq_debug` when a run goes wrong.

## 5. Rules

- **Never invent an API.** If the reference has no page for a function, it does not exist;
  find the one that does, or write it.
- **Read the compiler's message and code.** They say what to write instead (section 3 of
  `koloq-build`).
- **Keep the user's files.** `koloq.lock` is written by `koloq`, never by hand; `target/` and
  `.koloq/` are generated.
- **Before you finish**: `koloq build` and `koloq test` pass, and you ran what you changed.
- The errors agents make most often in Koloq are in `koloq-pitfalls`: read it once per session.
- **A doubt about a construct or an API**: probe it in `koloq-repl` before writing it (`koloq-repl`):
  an entry gives the value and its type, or the `KQC` code that refuses it, in a fraction of a
  second; `:doc <name>` gives a symbol's documentation.
