# 97. `cli`

`cli` parses command-line arguments: flags, typed options (single-value, defaulted,
repeatable, or restricted to a fixed set of choices), positional arguments,
subcommands (a subcommand's parser may declare its own), and auto-generated usage/help text. [`os.args()`](72-os.md) only gives
you the raw `argv` array — `cli` is what turns that into something structured.

```koloq
import cli
```

## 97.1 Building a Parser

```koloq
var parser : cli.Parser = cli.Parser.create("mytool", "Example CLI tool")
_ = parser.add_flag("verbose", "v", "Enable verbose output")
_ = parser.add_option("output", "o", cli.ArgKind.STRING, "Output file", false)
_ = parser.add_option_default("port", "p", cli.ArgKind.INT, cli.int_val(8080), "Port")
_ = parser.add_multi("include", "I", cli.ArgKind.STRING, "Include path (repeatable)")
_ = parser.add_positional("input", cli.ArgKind.STRING, "Input file", true)
```

`add_*` methods return `Parser` (`self`) to chain — but since a chained call's return
value must be used or explicitly discarded, either chain them fluently
(`p.add_flag(...).add_option(...)`) or discard each with `_ =`, as above, whichever
reads better for the number of arguments you're declaring.

| Method | Declares |
|---|---|
| `add_flag(long, short, help)` | A boolean flag — presence/absence, or an explicit `--flag=true`/`--flag=false` (long form only, see §97.3) |
| `add_option(long, short, kind, help, required=false)` | A single-value option (`STRING`/`INT`/`FLOAT` — not `BOOL`, that's what `add_flag` is for) |
| `add_option_default(long, short, kind, default_value, help)` | Like `add_option`, with a fallback value when absent (never `required`) |
| `add_multi(long, short, kind, help)` | A repeatable option — every occurrence accumulates |
| `add_choice(long, short, choices, help, required=false)` | A `STRING` option restricted to a fixed set of values |
| `add_positional(name, kind, help, required=true)` | A positional argument, in declaration order — an optional one must come last |
| `add_subcommand(name, help)` | Returns the **subcommand's own** `Parser` to configure — see §97.5 |
| `subcommand_parser(name)` | The parser of a subcommand already declared (throws `CliException` for an unknown name) — see §97.5 |
| `set_theme(theme)` | Applies a `HelpTheme` for color/style formatting, cascading to subcommands (see §97.7) |
| `enable_color(enable)` | Enables or disables ANSI color styling across the parser and subcommands (see §97.7) |

Pass `""` for `long` or `short` to omit that form (but not both). A short name is one
character: `-abc` reads as `-a -b -c`, so a longer one is refused (`CliException`). Every `add_*` call
validates immediately — a duplicate name, an empty `choices` list, `ArgKind.BOOL` on
`add_option`, or a `required` positional after an optional one all throw `CliException`
right away, not later at `parse()` time.

`add_option_default`'s `default_value` is built with one of:

```koloq no-check
cli.string_val(v: string) -> ArgValue
cli.int_val(v: int64) -> ArgValue
cli.float_val(v: float64) -> ArgValue
```

An `ArgValue` gives `kind() -> enum ArgKind` and `as_string()`, `as_int()`, `as_float()`,
`as_bool()`.

## 97.2 Parsing

```koloq
import io
import os

// a program passes os.args(); argv[0] (the program) is ignored
var argv : array<string> = ["mytool", "-v", "-I", "lib", "-I", "vendor", "in.txt"]
var args : cli.ParsedArgs = parser.parse(argv)
```

| Accessor | Description |
|---|---|
| `has(name) -> bool` | Whether `name` (long or short form) was given (or has a default) |
| `get(name) -> ArgValue` | The boxed value |
| `get_string`/`get_int`/`get_float(name)` | Typed shortcuts for `get(name).as_*()` |
| `get_bool(name) -> bool` | A flag's value; never throws — absent means `false` |
| `get_multi(name) -> array<ArgValue, 0>` | Every value of a repeatable option, in order |
| `positional(name) -> ArgValue` | A declared positional's value |
| `subcommand() -> string` | The invoked subcommand's name, or `""` |
| `subcommand_args() -> ParsedArgs` | The subcommand's own result — throws if none was invoked |

```koloq
if args.get_bool("verbose") {
    io.println("verbose mode on")
}
io.println("input={args.positional(\"input\").as_string()}")
for var v in args.get_multi("include") {
    io.println("include={v.as_string()}")
}
```

`parse` throws `CliException` (extends `Exception`, see [`root`](48-root.md)) on any
parsing failure — unknown flag, missing value, invalid type, missing required
argument, an unexpected extra positional, a value outside `choices`. An invalid type
(`--port abc` when `port` is `INT`) chains the underlying `convert.ConvertException` as
`cause`.

## 97.3 Flags: Presence, and Explicit Assignment

A flag is `true` when present, `false` when absent — but the long form also accepts an
explicit value, matching Go's `flag.Bool` (one of this module's two inspirations,
alongside Python's `argparse`):

```koloq no-check
// all of these work for a flag declared add_flag("verbose", "v", ...):
"--verbose"          // -> true
"--verbose=true"     // -> true
"--verbose=false"    // -> false
"-v"                 // -> true
```

There is **no** space-separated form (`--verbose false` leaves `false` as a separate
token — a positional, or an error — exactly like Go, to avoid ambiguity with what comes
next), and the **short** form never takes a value, combined or not (`-v`, or the `v` in
`-vx`, is always `true`).

## 97.4 Short-Flag Combining and Value Forms

Short flags combine getopt-style: `-abc` means `-a -b -c` when all three are flags. If
one of them takes a value, it must be last in the group — the rest of that token (if
any) becomes its value, otherwise the next argument does:

```koloq no-check
// -v (flag) and -o (option) declared:
"-vo", "out.txt"     // v=true, o="out.txt"  (next-token form)
"-voout.txt"         // v=true, o="out.txt"  (attached form)
```

Long options accept both `--name value` and `--name=value`. `--` stops option parsing
entirely — everything after it is positional, even something that looks like a flag:

```koloq
var dashed : cli.ParsedArgs = parser.parse(["mytool", "--", "-v"])
io.println(dashed.positional("input").as_string())   // -v: the positional value, not the flag
```

## 97.5 Subcommands

`git commit -m ...`-style. `add_subcommand` returns the **subcommand's
own** `Parser`; configure it separately from the parent:

```koloq
var app : cli.Parser = cli.Parser.create("git", "A git-like tool")
_ = app.add_flag("verbose", "v", "Verbose output")

var commit : cli.Parser = app.add_subcommand("commit", "Record changes")
_ = commit.add_option("message", "m", cli.ArgKind.STRING, "Commit message", true)
```

```koloq
var git_args : cli.ParsedArgs = app.parse(["git", "commit", "-m", "first"])
if git_args.subcommand() == "commit" {
    io.println(git_args.subcommand_args().get_string("message"))
}
```

A parser can't declare both subcommands and its own positionals — `add_positional`
after `add_subcommand` (or vice versa) throws `CliException`. Parent flags/options must
come *before* the subcommand name on the command line; everything from the subcommand
name onward belongs to it.

`subcommand_parser(name)` reaches a subcommand's parser from the root, to configure it later
or print its help; an unknown name throws `CliException` (`unknown subcommand: push`):

```koloq
io.println(app.subcommand_parser("commit").usage())   // Usage: git commit [OPTIONS]
```

## 97.6 `--help` and `parse_or_exit`

`-h`/`--help` is always recognized, even without declaring it, and throws
`CliHelpRequested` (extends `CliException`) — distinguishable from a real error, but
still catchable generically:

```koloq
try {
    var args : cli.ParsedArgs = parser.parse(argv)
} catch (e : cli.CliHelpRequested) {
    io.println(parser.help_text())
    os.exit(0)
} catch (e : cli.CliException) {
    io.eprintln(e.what())
    os.exit(2)
}
```

`parse_or_exit` does exactly this for you — the common case needs nothing more:

```koloq no-check
var args : cli.ParsedArgs = parser.parse_or_exit(os.args())
```

It prints `help_text()` and exits `0` on `-h`/`--help`, or prints the error plus
`usage()` to stderr and exits `2` on any other `CliException`. It never returns in
either case — only on a successful parse. The help and the usage are those of the command
the arguments reached: `git commit --help` prints the options of `commit`, not the list of
`git`'s subcommands.

A program that calls `parse` itself finds that command in the exception: `command` names it
as its usage does, `"git"` or `"git commit"` (`""` for an error of a parser's construction):

```koloq
try {
    _ = app.parse(["git", "commit", "--help"])
} catch (e : cli.CliHelpRequested) {
    io.println(e.command)                                  // git commit
    io.println(app.subcommand_parser("commit").usage())   // Usage: git commit [OPTIONS]
}
```

`usage()`/`help_text()` are generated with a dynamically computed column width (the
longest displayed name across every section), so labels stay aligned regardless of how
long your option names are. In an interactive terminal, labels, headers, and commands
are automatically highlighted with ANSI colors according to the parser's active
[`HelpTheme`](#977-help-styling-and-color-themes-helptheme) (falling back to plain text when
redirected):

```
Example CLI tool

Usage: mytool [OPTIONS] input

Positional arguments:
  input                Input file

Options:
  -v, --verbose        Enable verbose output
  -o, --output STRING  Output file
```

## 97.7 Help Styling and Color Themes (`HelpTheme`)

Generated usage and help texts support ANSI styling and configurable color themes
powered by the [`term`](98-term.md) module (`term.format`). By default, `cli.Parser`
applies a color palette in an interactive terminal and plain text when redirected.

### Color Detection and Environment

Color output is active if and only if:
1. The theme is enabled (`theme.enabled == true`), and
2. `term.is_color_enabled()` returns `true`: `NO_COLOR` is unset or empty, and either `FORCE_COLOR` is set to a value other than `"0"`, or standard output is an interactive TTY and `TERM != "dumb"` ([98.1](98-term.md#981-introspection--color-support)).

If output is redirected to a file or piped to another process (without `FORCE_COLOR`), or if
`NO_COLOR` is set to a non-empty value, ANSI codes are left out: the text is plain, with the same column alignment.

### Theme Configuration

Styling is configured through `cli.HelpTheme`. Each property accepts a
[`term.format`](98-term.md#983-inline-markup-termformat) tag string (such as
`"[bold cyan]"`, `"[bold yellow]"`, `"[dim magenta]"`), or `""` for no styling:

| Field | Type | Default Value | Description |
|---|---|---|---|
| `enabled` | `bool` | `true` | Master switch for styling in this theme |
| `usage_header` | `string` | `"[bold cyan]"` | Style for the `"Usage:"` label |
| `program_name` | `string` | `"[bold green]"` | Style for the program executable name |
| `section_header` | `string` | `"[bold yellow]"` | Style for section titles (`"Positional arguments:"`, `"Options:"`, `"Commands:"`) |
| `command` | `string` | `"[bold green]"` | Style for subcommand names in command list |
| `option` | `string` | `"[cyan]"` | Style for option flags and names (e.g. `"-v, --verbose"`) |
| `option_type` | `string` | `"[dim magenta]"` | Style for argument type labels (e.g. `"STRING"`, `"INT"`) |
| `positional` | `string` | `"[bold white]"` | Style for positional argument names |
| `description` | `string` | `""` | Style for the program description text |
| `error` | `string` | `"[bold red]"` | Style for error messages |

### Built-in Presets

Presets are available via static factory methods on `HelpTheme`:

```koloq
// Adaptive theme (default on Parser.create): automatically selects
// light_theme() when term.is_light_background(), else default_theme()
var adapt : cli.HelpTheme = cli.HelpTheme.adaptive()

// Vibrant ANSI theme optimized for dark terminal backgrounds
var dark : cli.HelpTheme = cli.HelpTheme.default_theme()

// High-contrast theme optimized for light terminal backgrounds
var light : cli.HelpTheme = cli.HelpTheme.light_theme()

// Monochrome text styling only (bold / underline), without color codes
var mono : cli.HelpTheme = cli.HelpTheme.monochrome()

// Completely disabled styling (plain text)
var plain : cli.HelpTheme = cli.HelpTheme.no_color()
```

By default, `Parser.create()` initializes its theme with `HelpTheme.adaptive()`, automatically adapting to the user's terminal background (dark vs. light).

### Applying Themes to a Parser

You can set a custom theme or toggle colors fluently on `Parser`:

```koloq
var parser : cli.Parser = cli.Parser.create("mytool", "Example CLI tool")

// Customize specific elements
var theme : cli.HelpTheme = cli.HelpTheme.default_theme()
theme.usage_header = "[bold magenta]"
theme.option = "[green]"
theme.option_type = "[dim cyan]"

_ = parser.set_theme(theme)

// Or toggle color directly
_ = parser.enable_color(false)
```

Themes can also be duplicated with `theme.copy()`:

```koloq
var custom : cli.HelpTheme = parser.theme.copy()
custom.section_header = "[bold blue]"
_ = parser.set_theme(custom)
```

### Subcommand Theme Inheritance

Subcommands automatically inherit the parent parser's theme:
- Calling `app.add_subcommand(...)` initializes the subcommand's parser with an independent copy of the parent's current theme (`theme.copy()`).
- Calling `app.set_theme(...)` or `app.enable_color(...)` automatically cascades the theme change down to all already-registered subcommands.

---

## Example Demonstrator

A complete, runnable demonstrator program is available in [`doc/lang/demo/cli/`](../demo/cli/):
- [`main.kq`](../demo/cli/src/main.kq)
- [`README.md`](../demo/cli/README.md)

---

Continue to [`term`](98-term.md).
