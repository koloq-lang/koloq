# `koloq-repl` specification

**Status: written (beta).** `koloq-repl` is the Koloq REPL: you type a
declaration, a statement or an expression and see its result at once, the state kept from one
entry to the next. The user's guide is [Appendix M](../../../lang/guide/appendix-m-koloq-repl.md). The
implementation is `toolchain/tools/kqrepl`; its tests are `toolchain/tests/repl` (the `repl`
stage of the native suite).

## 1. Running it

```
koloq-repl [--help] [--version] [--json]
```

`koloq-repl` needs `KOLOQ_STD_LIB` (the standard library its entries are compiled against), as
every tool of the development environment. Its exit status is 0 at the end of the session
(Ctrl-D, `:quit`, the end of the input), 1 when the environment is missing, 2 for an unknown
argument.

**On a terminal** (standard input and output both terminals) it prints a banner, then edits
each entry with its line editor (chapter 3), in colour (chapter 4). **Otherwise** (a file, a
pipe: scripts and tests) it reads its standard input line by line, an entry on several lines
while its brackets are open, prints no prompt and no colour, so that its output is the results
alone.

| Variable | Effect |
|---|---|
| `KOLOQ_STD_LIB` | the standard library (required) |
| `NO_COLOR` | no colour (`FORCE_COLOR` forces it); see `term.is_color_enabled` |
| `KOLOQ_REPL_HISTORY` | the history file (default `~/.koloq/repl_history`) |
| `KOLOQ_REPL_KEYS` | a file of keys typed into the line editor instead of the terminal, one a line, drawing nothing (the tests; the names are in `editor.kq`, `KeySource.read`) |
| `KOLOQ_REPL_DEBUG` | print why a value's display did not build |

## 2. Entries

An entry is a line, or several while the brackets it opens (`{`, `[`, `(`, outside strings,
characters and `//` comments) are not closed. Each entry is one of:

| entry | starts with | what happens |
|---|---|---|
| a command | `:` | chapter 5 |
| an import | `import` | tried first: when the module does not import, its error is printed and the session does not keep it; else it is imported by every later entry and nothing is printed |
| a declaration | `fn`, `class`, `struct`, `enum`, `var`, `val`, `const`, `typedef`, `actor`, `partial class`, `extension<`, `export` | declared, exported to the later entries; nothing is printed |
| an expression | anything else that is an expression with a value | evaluated; its value and its type are printed: `84 : int32` |
| a statement | `if`, `while`, `for`, `match`, `try`, `throw`, `return`, `break`, `continue`, or anything else | run (`x = x + 1`, a loop, `io.println(...)`) |

An entry that starts with a statement's keyword is run as a statement. Any other that is not a declaration is first tried as an expression; when it is not one (it
does not parse as one, or it has no value, as a call of a function that returns nothing), it is
run as a statement. `io` is imported from the start.

**Modules.** Each entry is a module of the session (chapter 6), but a `fn main` is an ordinary
function there: declared, then run when an entry calls `main()`. An expression that starts with a
literal followed by a member access or an index (`"a,b".split(",")`, `[1, 2].len()`,
`(1 + 2).to_string()`) gives its value: the literal is held in a variable of the entry first, as a
global's initializer requires (E107). A literal so followed further in the expression
(`1 + "ab".len()`) is refused there with E107, as in a module's initializer.

**Names.** An entry names what earlier entries declared without a prefix, their types
included: a struct or a class an entry declares is used by the later ones. A declaration of a
name an earlier entry declared **masks** it: `var x = 7` after `var x = 41`, a function or a
struct written again. The new one serves the later entries; a function written before keeps
the old one.

**Length.** A session holds about 500 entries: each loaded entry takes some of the VM's region for libraries (1 MB, `kqvm --dynlib-size`), and an entry imports every earlier one, so that compiling one takes longer as the session grows (a second or so after 500).

**Values.** A value is printed with its type: a number, a `bool` and a `char` as a formatted
string writes them, a string between quotes (`"abc" : string`), an array as
`[1, 2, 3] : array<int32>`, a struct or a class as `Point { x: 1, y: 2 }` (its public fields), a
an enum value by the name of its member (`Green : Color`), a map by its size (`map of 2 entries : map`: RTTI does not give its key and value types), a
tuple or a variant by its kind (`<tuple>`); at most three levels deep (`...` below) and 100
elements of an array (`, ...` after).

**Errors.** A compilation error is printed against the entry, on the standard error:

```
error[KQC-E204]: Identifier 'undefined_name' is not defined
   | undefined_name + 1
   | ^
```

the line number before `|` when the entry has several lines. An exception the entry throws is
printed as `exception: <message>`. In each case the session goes on.

**Ctrl-C.** While an entry runs, Ctrl-C interrupts it (`os.signal.interrupt`: an
`InterruptedException` raised at its next call or backward jump) and prints `interrupted`; the
session goes on. A blocking native call (reading a line, `time.sleep`) is interrupted when it
returns. Ctrl-C while the entry is compiled stops it there: it is not run, and `interrupted`
is printed the same way, also when a step of the compiler reported the interruption as its
own failure. A step of the compiler that takes every exception without reporting it may take
the interruption: the entry then runs, and Ctrl-C again interrupts it. While an entry is typed, Ctrl-C clears it.

## 3. The line editor

On a terminal the entry is edited in raw mode, inline (the terminal's scrollback stays), and
drawn again after each key: highlighted, wrapped at the terminal's width (wide characters, emoji
and CJK, counted as two columns), with the prompt `koloq> ` and `  ...> ` on its next lines.

| Key | Effect |
|---|---|
| Enter | submit the entry when its brackets are closed; otherwise a new line, indented as the current one, one level (4 spaces) more after an opening bracket |
| Alt-Enter | a new line, always |
| `}` `]` `)` after an indentation alone | the line goes one level back |
| Left, Right, Ctrl-B, Ctrl-F | a character back, forward (across the lines of the entry) |
| Ctrl-Left, Ctrl-Right, Alt-B, Alt-F | a word back, forward |
| Home, End, Ctrl-A, Ctrl-E | the start, the end of the line |
| Up, Down | the line above, below in the entry; from its first (last) line, the previous (next) entry of the history |
| Ctrl-P, Ctrl-N | the previous, the next entry of the history |
| Ctrl-R | search the history: type a part of an entry, Ctrl-R again for an older one, Enter to take it, Escape or Ctrl-G to give up |
| Backspace | the character before the cursor, a whole level of indentation at the start of a line, or the line break before |
| Delete | the character under the cursor, or the line break after |
| Alt-Backspace, Ctrl-W | cut the word before the cursor |
| Ctrl-K, Ctrl-U | cut to the end, to the start of the line |
| Ctrl-Y | paste what was cut |
| Tab | at the start of a line, indent; else complete (below) |
| Ctrl-L | clear the screen |
| Ctrl-C | clear the entry |
| Ctrl-D | on an empty entry, end the session; else delete the character under the cursor |

**Pasting.** The editor turns the terminal's bracketed paste on: a pasted block arrives whole,
its line breaks kept, and is not submitted line by line.

**Completion.** Tab completes the word before the cursor with: the keywords and the primitive
types; the names the session declared; its imports; the modules of the standard library; after
`module.`, what the module exports (from the documentation embedded in its library, as `koloq-lsp`
reads it) and its sub-modules; at the start of an entry, the commands. One candidate is taken;
several are completed to their common part, and a second Tab lists them in columns.

**History.** Each submitted entry is kept, its lines with it, in the history file (the last
1,000), one JSON string a line; the next session reads it back.

## 4. Colours

On a terminal with colours, the entry is highlighted as it is typed -- keywords, primitive
types, strings and characters, numbers, comments --, a result's type is dimmed and coloured,
an error's head is red, a warning's yellow, a help line cyan, `interrupted` yellow. There are
two palettes, one for a dark background and one for a light one (`term.is_light_background`:
`COLORFGBG`, the terminal profile, macOS' appearance).

## 5. Commands

| Command | Effect |
|---|---|
| `:help` (`:h`, `:?`) | the entries, the commands and the keys |
| `:doc <name>` | the documentation of a standard library symbol (`:doc encoding.json.parse`: its signature and comment), or a module's members with their summary |
| `:type <expr>` (`:t`) | the expression's type (it is evaluated) |
| `:imports` | the modules the entries import |
| `:history [n]` | the last n entries (20), numbered |
| `:load <file.kq>` | the file's top level run as entries, one declaration or statement at a time (its `program` or `module` line, comments and blank lines between entries skipped; a line that starts with `else`, `catch` or `finally` goes on with the entry before it; a `fn main` is declared, not run) |
| `:reset` | a new session: what was declared and imported is forgotten (the history stays) |
| `:clear` | clear the screen |
| `:quit` (`:q`, `:exit`) | end the session |

## 6. How it works

Each entry is a module `repl_N`, compiled in `koloq-repl`'s process (it is linked with `kqtc`, as
`kqc`) into `repl_N.kqd` in a temporary directory, loaded into `koloq-repl`'s VM
(`lang.dynlib.load`), then read or run by reflection (`lang.reflect.get_global`,
`call_void`). The previous declarations are imported implicitly and flattened into the entry's
root table, as `root` is: oldest first, a library after those whose types it names, the
newest of a name winning (`BuildOptions.repl_libs`; a name the entry declares masks theirs,
`ImportOptions.masked_root_libs`). An expression is compiled as
`export var __r = <expression>`, whose type the compiler infers; its value is shown by a second
module, `repl_N_show`, whose function builds the text in compiled Koloq from the value's type
(`lang.rtti`). The temporary directory is removed at the end of the session. The line editor
is `term`'s raw mode and keys (`read_key`), with its own drawing: a session stays inline in the
terminal, where `tui`'s widgets take the whole screen.

## 7. `--json`: a session driven by a program

`koloq-repl --json` is for a program -- `koloq-mcp`'s `koloq_repl` tool, a test --, not a
person: no line editor, no colour, no history file. It writes a greeting line, then reads one
JSON request a line on its standard input and writes one JSON response a line on its standard
output, until the end of its input or `:quit`. Each line is one JSON value, without a line
break inside.

**Greeting:** `{"koloq-repl": "<version>", "protocol": 1}`.

**Request:** `{"id": <any JSON value>, "entry": "<text>"}`. `entry` is what one would type,
an entry over several lines in one string (`"fn f() {\n    return 1\n}"`), or a `:` command.
`id` is given back as it came.

**Response:** an object, its keys in this order:

| key | value |
|---|---|
| `id` | the request's, `null` when it had none or could not be read |
| `kind` | `value`, `type` (`:type`), `declaration`, `statement`, `import`, `command` (another `:` command), `empty`, `error` (the entry does not build, or the request is not one), `exception`, `interrupted` |
| `value` | the value as the text mode shows it (`value` only) |
| `type` | its type (`value` and `type`) |
| `diagnostics` | an array, each as `kqc --diagnostics=json` writes one (`file`, `line`, `column`, `end_line`, `end_column`, `severity`, `code`, `message`, `notes`, `suggestion`), its place against the entry: `file` is `"<entry>"`, `line` 1 its first line; `[]` when it builds |
| `exception` | `exception` only: `{"message": ..., "stack": [...]}`, the stack reduced to the entries' functions, innermost first (`"inner (entry 1)"`) |
| `interrupted` | `true` when Ctrl-C (`SIGINT`) interrupted the entry |
| `stdout`, `stderr` | what the entry wrote, captured (`io.redirect_output`): the standard output carries the responses alone. What is written between two entries -- by an actor an earlier entry started, still running -- is captured too, and comes first in the next response |
| `displays` | only when the entry showed something with the `display` module: an array, one object for each call in order, a Jupyter `display_data` (`{"data": {"<mime>": ..., "text/plain": ...}, "metadata": {}}`). The session names the file the module appends to in `KOLOQ_DISPLAY`, for its whole length |
| `duration_ms` | the entry's time, compiling included |

**A cell:** `{"id": <any JSON value>, "cell": "<text>"}`, several entries in one request -- a
notebook's cell. The text is cut into its entries as `:load` cuts a file: an entry ends on a
line where its brackets are closed, unless the next line starts with `else`, `catch` or
`finally`, which goes on with it, or it holds a `try` used as a value still waiting for its
`catch`; between two entries, blank lines, comments and a `program` or `module` line are skipped.
The entries run one after the other, until one does not build (`error`), throws
(`exception`), is interrupted, or ends the session (`:quit`): the entries after it do not run.
The response:

| key | value |
|---|---|
| `id` | the request's |
| `kind` | `cell` |
| `entries` | an array, one object for each entry that ran, in order: the keys of an entry's response but `id`, then `line`, the cell's line the entry starts on (1 the first), and `text`, the entry as it was cut; its diagnostics are placed against the entry, as an entry's are |
| `stdout`, `stderr` | what was written before the cell when it has no entry (otherwise it comes first in its first entry's) |
| `duration_ms` | the cell's time |

**Streaming:** an `entry` or `cell` request with `"stream": true` has what its entries write
sent as it comes, before the response, in stream lines `{"id": <the request's>, "stream":
"stdout" | "stderr", "text": "<what came>"}`: a few each second while an entry writes, each
holding whole characters, each stream in order (the order between `stdout` and `stderr` is
not kept). The response follows the last of them, its `stdout` and `stderr` (an entry's, a
cell's entries') empty but for what was written before the request. A `stream` that is absent
or not `true` changes nothing.

**A completion:** `{"id": <any JSON value>, "complete": "<text>", "cursor": <integer>}`, what
the word before the cursor may become -- as Tab completes it in the line editor (§3): keywords,
primitive types, what the session declared and imported, the modules of the standard library
and, after `module.`, what a module exports; a `:` command when the word starts the text.
`cursor` is a character offset into `text` (Unicode characters, not bytes), its end when absent
or out of range; the word is what precedes it on its line, letters, digits, `_`, `.` and `:`.
Nothing runs, and what was written since the last entry waits for the next entry's response.
The response:

| key | value |
|---|---|
| `id` | the request's |
| `kind` | `completion` |
| `matches` | an array of strings, sorted, without duplicates; `[]` when nothing completes (or no word precedes the cursor) |
| `start`, `end` | the part of `text` the matches replace: the word, `end` the cursor |

A line that is not JSON, or not an object with a string `entry`, `cell` or `complete`, gets a response of
kind `error` with one diagnostic (`"bad request: ..."`), `id` `null` or the one it had. The output
of an actor that goes on writing after its entry's response is not captured.
