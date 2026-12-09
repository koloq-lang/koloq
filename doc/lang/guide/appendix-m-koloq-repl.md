# Appendix M — koloq-repl (The Interactive Session)

> **Status (2026-11-11):** beta — expressions, statements, declarations and imports kept from
> one entry to the next, values printed with their type, a line editor (multi-line entries,
> pasting, history, search, completion, colours), the `:` commands, Ctrl-C to interrupt an
> entry; tested by `toolchain/tests/repl/`. The specification is
> [`doc/tools/spec/koloq-repl/`](../../tools/spec/koloq-repl/README.md).

**koloq-repl** is the Koloq REPL: you type a line of Koloq and see its result at once, the
declarations and variables of earlier lines still there. It is the quickest way to try an
expression, check what a standard library function returns, or explore a type before writing
the program. It is installed with the other tools in `$KOLOQ_STD_BIN`.

## M.1 Starting a session

```sh
koloq-repl
```

On a terminal it prints a banner and the prompt `koloq> `. `io` is imported from the start.
The session ends with Ctrl-D on an empty line, or `:quit`.

```
koloq> 41 + 1
42 : int32
koloq> var name = "koloq"
koloq> name.upper()
"KOLOQ" : string
koloq> name.len() > 3
true : bool
```

`koloq-repl` needs `KOLOQ_STD_LIB`, like every tool of the development environment (the
standard library its entries are compiled against); the `koloq-repl` of an installed kit sets
it itself.

## M.2 What you can type

Each entry is one of:

| entry | example | what happens |
|---|---|---|
| an expression | `41 + 1` | evaluated; its value and its type are printed |
| a statement | `io.println("hello")`, a `for` loop, `x = x + 1` | run; only what it prints appears |
| a declaration | `fn`, `class`, `struct`, `enum`, `var`, `val`, `const`, `typedef`, `actor`, `partial class`, `extension<...>`, `export` | declared for the later entries; nothing is printed |
| an import | `import math` | the module is imported by every later entry |
| a command | `:help` | see M.6 |

An entry goes on over several lines while its brackets (`{`, `[`, `(`) are open:

```
koloq> fn twice(n : int32) -> int32 {
  ...>     return n * 2
  ...> }
koloq> twice(21)
42 : int32
```

**Names.** An entry uses what earlier entries declared without any prefix — functions,
variables, structs, classes. Declaring a name again **replaces** it for the entries that
follow; a function declared before keeps the one it saw:

```
koloq> var x = 41
koloq> var x = 7
koloq> x
7 : int32
```

A `fn main` typed in a session is an ordinary function: call `main()` to run it. An expression
may start with a literal and go on with a member access — `"a,b,c".split(",")`, `[1, 2].len()` —
but a literal so followed later in an expression (`1 + "ab".len()`) is refused (E107), as at the
top level of a module: put it in a variable first.

## M.3 How values are shown

| value | shown as |
|---|---|
| a number, a `bool` | as a formatted string writes it: `42 : int32`, `7.0 : float64`, `true : bool` |
| a `string` | between quotes: `"KOLOQ" : string` |
| a `char` | the character: `x : char` |
| an array | its elements: `[1, 2, 3] : array<int32>` (100 elements at most, then `, ...`) |
| a struct or a class | its public fields: `Point { x: 1, y: 2 } : Point`, `Counter { n: 1 } : Counter` |
| a map | its size: `map of 2 entries : map` (the run-time types do not give its key and value types) |
| an enum value | the name of its member: `Green : Color` |
| a tuple, a variant | their kind: `<tuple> : tuple` |

Nested values are shown three levels deep, `...` below.

## M.4 Errors and interruptions

A compilation error is shown against the entry, as the compiler shows it against a file,
with the line number when the entry has several lines; the session goes on:

```
koloq> undefined_name + 1
error[KQC-E204]: Identifier 'undefined_name' is not defined
   | undefined_name + 1
   | ^
```

An exception the entry throws and does not catch is printed as `exception: <message>`:

```
koloq> var xs = [1, 2, 3]
koloq> xs[7]
exception: index 7 out of bounds for length 3
```

**Ctrl-C** while an entry runs interrupts it (an `InterruptedException`, raised at its next
call or backward jump, so any loop stops) and prints `interrupted`; the session goes on. A
blocking call (reading a line, `time.sleep`) is interrupted when it returns. Pressed while the
entry is still compiled, it stops it before it runs. While you type, Ctrl-C clears the entry.

## M.5 The line editor

The entry is edited in place in the terminal (its scrollback stays), highlighted as you
type, and wrapped at the terminal's width (wide characters — CJK, emoji — count as two
columns).

| Key | Effect |
|---|---|
| Enter | submit the entry when its brackets are closed; otherwise a new line, indented one level after an opening bracket |
| Alt-Enter | a new line, always |
| `}` `]` `)` at the start of a line | the line goes one level back |
| Left, Right, Ctrl-B, Ctrl-F | a character back, forward (across the lines of the entry) |
| Home, End, Ctrl-A, Ctrl-E | the start, the end of the line |
| Ctrl-Left, Ctrl-Right, Alt-B, Alt-F | a word back, forward |
| Up, Down | the line above or below in the entry; from its first (last) line, the previous (next) entry of the history |
| Ctrl-P, Ctrl-N | the previous, the next entry of the history |
| Ctrl-R | search the history: type part of an entry, Ctrl-R again for an older one, Enter to take it, Escape or Ctrl-G to give up |
| Tab | indent at the start of a line; complete elsewhere |
| Backspace, Delete | a character, a whole level of indentation, or the line break |
| Ctrl-W, Alt-Backspace, Ctrl-K, Ctrl-U | cut the word before, to the end, to the start of the line |
| Ctrl-Y | paste what was cut |
| Ctrl-L | clear the screen |
| Ctrl-C | clear the entry |
| Ctrl-D | end the session on an empty entry; else delete the character under the cursor |

**Completion.** Tab completes the word before the cursor: keywords and primitive types, the
names the session declared and imported, the modules of the standard library and, after
`module.`, what the module exports. With several candidates, Tab completes their common part
and a second Tab lists them.

**Pasting.** A block pasted into the terminal arrives whole, line breaks kept, and is not
submitted line by line.

**History.** Every submitted entry is kept in `~/.koloq/repl_history` (on Windows,
`%USERPROFILE%\.koloq\repl_history`; the last 1,000) and read back by the next session.

**Colours.** Keywords, types, strings, numbers and comments are highlighted, with a palette
for a dark terminal background and one for a light one; errors have a red head, warnings a
yellow one. `NO_COLOR` turns the colours off.

## M.6 Commands

| Command | Effect |
|---|---|
| `:help` (`:h`, `:?`) | the entries, the commands and the keys |
| `:doc <name>` | the documentation of a standard library symbol, or the members of a module |
| `:type <expr>` (`:t`) | the type of an expression (it is evaluated) |
| `:imports` | the modules imported so far |
| `:history [n]` | the last n entries, numbered (20 by default) |
| `:load <file.kq>` | run a file's declarations and statements as entries |
| `:reset` | a new session: what was declared and imported is forgotten (the history stays) |
| `:clear` | clear the screen |
| `:quit` (`:q`, `:exit`) | end the session |

```
koloq> import math
koloq> math.gcd(12, 18)
6 : int64
koloq> :doc math.gcd
fn gcd(a : int64, b : int64) -> int64
Greatest common divisor of two integers (always non-negative; `gcd(0, 0) == 0`).
```

`:load` reads a file's top level one declaration or statement at a time: its `program` or
`module` line, its comments and blank lines are skipped, and a `fn main` is declared, not
run — call `main()` yourself to run it.

## M.7 Without a terminal

When its input or its output is not a terminal — a file, a pipe — `koloq-repl` reads its input
line by line (an entry over several lines while its brackets are open), prints no prompt and
no colours, and its output is the results alone. Scripts and tests use it this way:

```sh
printf '%s\n' 'var x = 20' 'x * 2 + 2' | koloq-repl
```

```
42 : int32
```

Errors go to the standard error, results to the standard output. The exit status is 0 at
the end of the session, 1 when the environment is missing, 2 for an unknown argument.

| Variable | Effect |
|---|---|
| `KOLOQ_STD_LIB` | the standard library (required) |
| `NO_COLOR`, `FORCE_COLOR` | colours off, or forced |
| `KOLOQ_REPL_HISTORY` | the history file |

## M.7 bis For a program: `--json`

`koloq-repl --json` drives a session from another program -- an assistant's tool, a test: a
greeting line, then one JSON request a line and one JSON response a line, the entry's output
captured in the response instead of being mixed with it:

```sh
printf '%s\n' '{"id": 1, "entry": "41 + 1"}' | koloq-repl --json
```

```
{"koloq-repl":"1.0.0-beta.6+b28 (build 28)","protocol":1}
{"id":1,"kind":"value","value":"42","type":"int32","diagnostics":[],"interrupted":false,"stdout":"","stderr":"","duration_ms":47}
```

A request `{"id": 1, "cell": "..."}` holds several entries -- a notebook's cell --: `koloq-repl`
cuts it into its entries as `:load` cuts a file, runs them until one fails, and answers once,
with the response of each entry in an array. A request `{"id": 2, "complete": "math.gc",
"cursor": 7}` runs nothing: it gives what the word before the cursor may become, as Tab does.
With `"stream": true`, an `entry` or `cell` request gets what its entries write as it comes, in
lines `{"id": 1, "stream": "stdout", "text": "..."}` before its response.
What an entry shows with the [`display`](143-display.md) module -- HTML, Markdown, an image --
comes in its response's `displays`, each a Jupyter `display_data`.

The responses' keys -- the kind of entry, the value and its type, the diagnostics as
`kqc --diagnostics=json` gives them, an exception and its stack, the captured output, the
time -- are in the [specification](../../tools/spec/koloq-repl/README.md), chapter 7.

## M.8 How it works, and what it costs

Each entry is compiled, in `koloq-repl`'s own process, into a small dynamic library that imports
the earlier entries, then loaded into its virtual machine and run; an expression's value is
shown by a second, generated function that reads the value's type. An entry therefore takes
the time of a small compilation — a fraction of a second — and the session's state is real
compiled code, with the same types and the same rules as a program: what works in `koloq-repl`
works in a file. The libraries live in a temporary directory, removed at the end of the
session.
