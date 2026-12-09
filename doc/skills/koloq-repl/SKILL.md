---
name: koloq-repl
description: Try Koloq code at once with koloq-repl, the Koloq REPL - evaluate an expression and see its value and type, check what a standard-library function returns, probe whether a syntax or a type rule is accepted (and with which KQC error code), read a symbol's documentation, without writing a file or building a package. Use it for a quick check before writing code in a Koloq project, and to script such checks without a terminal (stdin or --json). A whole program or a package is built with koloq (koloq-build).
---

# Probing Koloq with koloq-repl

`koloq-repl` compiles each entry into a small dynamic library and runs it on its own VM: **what
works in `koloq-repl` works in a file**, with the same types and rules. An entry takes a fraction
of a second, much less than building a package. Its reference is the guide's appendix M
(`<kqprefix>/doc/lang/guide/appendix-m-koloq-repl.html`).

## The environment

`koloq-repl` is in `<kqprefix>/bin` with `koloq` (`koloq-project`, section 1); the kit finds its
standard library itself (`KOLOQ_STD_LIB`, when set, must point at its `lib/`):

```bash
export PATH=<kqprefix>/bin:$PATH
printf '%s\n' '41 + 1' | koloq-repl          # 42 : int32
```

## Without a terminal (what an agent does)

Feed the entries on stdin, one per line; an entry goes on over several lines while its
brackets are open. No prompt and no colours are printed; results go to stdout, errors to
stderr; the exit status is 0 at the end. Add `2>&1` so that an error shows next to the results.

```bash
printf '%s\n' \
  'var xs = [3, 1, 2]' \
  'xs.len()' \
  'fn twice(n : int32) -> int32 {' \
  '    return n * 2' \
  '}' \
  'twice(21)' | koloq-repl 2>&1
```

```text
3 : int32
42 : int32
```

For a longer probe, write the entries to a scratch file and pipe it in (`koloq-repl < probe.txt
2>&1`), or `:load file.kq` from a session.

**`--json`** answers each request with one JSON object: the kind, the value, the type, the
diagnostics as `kqc --diagnostics=json` writes them, the exception, the output captured. Read
it when a program must read the answer:

```bash
printf '%s\n' '{"id": 1, "entry": "41 + 1"}' | koloq-repl --json
```

The first line is a greeting (`{"koloq-repl": "...", "protocol": 1}`); each response after it
carries the `id` of its request.

## What an entry can be

| entry | what happens |
|---|---|
| an expression | evaluated, printed as `<value> : <type>` |
| a statement (`io.println("x")`, a loop, an assignment) | run; only what it prints appears |
| a declaration (`fn`, `class`, `struct`, `enum`, `var`, `val`, `const`, `typedef`, `actor class`, `extension<...>`) | kept for the entries that follow; nothing printed |
| `import math` | imported for every later entry (`io` is imported from the start) |
| a `:` command | below |

```koloq
var csv : string = "a,b,c"
var words : array<string> = csv.split(",")
words.len()
```

- Declaring a name again replaces it for the entries that follow.
- A `fn main` is an ordinary function: call `main()` to run it.
- A literal followed by a member access is read only when it starts the entry
  (`"a,b".split(",")`). Anywhere else -- the value of a `var` (`var w = "a,b".split(",")`),
  inside an expression (`1 + "ab".len()`) -- it is refused (`KQC-E107`), as in a file: put
  the literal in a variable first.

## Reading the results

- **A compilation error** is printed against the entry: `error[KQC-Exxx]: <message>`. This is
  how to learn whether a construct is accepted, and which rule refuses it: the guide's
  appendix I explains every code. Try the documented form next to the refused one, so that
  the answer says what works.
- **An uncaught exception** prints `exception: <message>`; the session goes on.
- **What the display does not show**: numbers, `bool`, strings (quoted), chars, enum values (the name of their member), arrays (100
  elements at most), structs and classes (their public fields) are shown whole. A map shows
  only its size, a tuple or a variant only its kind: print them
  yourself (`io.println("{t}")`), or read their fields.

## Commands

| command | effect |
|---|---|
| `:type <expr>` (`:t`) | the type of an expression (it is evaluated): `words : array<string>` |
| `:doc <name>` | the documentation of a standard-library symbol, or the members of a module |
| `:imports` | the modules imported so far |
| `:load <file.kq>` | runs a file's declarations and statements as entries (`fn main` declared, not run) |
| `:reset` | forgets everything declared and imported |
| `:help`, `:quit` | |

`:doc` is the quickest check of a signature before using it (`:doc math.gcd`, `:doc text`):
it reads the documentation of the installed library, the one the build will use.

## Good practice

- **One question per probe**, the smallest entry that answers it; report the entries and the
  exact output (the value and its type, or the `KQC` code).
- A probe that needs several files, a module of its own, a dependency of the package, actors
  across processes or command-line arguments belongs in the package, built and tested with
  `koloq` (`koloq-build`, `koloq-test`).
- A result that contradicts the documentation: check the syntax first (`koloq-syntax`,
  `koloq-pitfalls`), then say so with the probe; do not work around it silently.
- Each entry is a compilation: a time measured in the REPL is not a measure of the program.
