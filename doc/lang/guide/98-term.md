# 98. `term`

`term` gives the tools of a text terminal: TTY
introspection, ANSI SGR color styling and inline markup (`term.format`), cursor and
screen control, interactive raw keyboard input (`read_key`, `read_password`), box
and panel drawing (`term.box`), and Unicode-aware display width measurement (`wcwidth`).

```koloq
import term
import io
```

## 98.1 Introspection & Color Support

`term` queries the terminal's capabilities and current window dimensions:

| Function | Returns | Description |
|---|---|---|
| `term.is_atty(stream)` | `bool` | Whether the given stream (`Stream.STDIN`, `STDOUT`, `STDERR`) is a TTY |
| `term.is_stdout_atty()` | `bool` | `is_atty(Stream.STDOUT)` |
| `term.is_color_enabled()` | `bool` | Whether color output is supported and not disabled by `NO_COLOR` |
| `term.color_depth()` | `enum ColorDepth` | `NONE` (color disabled), `TRUECOLOR` (`COLORTERM` is `truecolor`/`24bit`), `ANSI256` (`TERM` holds `256`), else `ANSI16` |
| `term.size()` | `TermSize` | Current dimensions (`cols`, `rows`); fallback `(80, 24)` if not a TTY |
| `term.width()` | `int32` | Current number of columns (width) |
| `term.height()` | `int32` | Current number of rows (height) |
| `term.is_dark_background()` | `bool` | Whether terminal background is detected as dark (via `COLORFGBG`, `ITERM_PROFILE`, etc.) |
| `term.is_light_background()` | `bool` | Whether terminal background is detected as light (`not is_dark_background()`) |

```koloq
if term.is_atty(term.Stream.STDOUT) {
    var sz : term.TermSize = term.size()
    io.println("Terminal: {sz.cols}x{sz.rows}")   // cols / rows are fields
}

if term.is_light_background() {
    io.println("Terminal has a light background")
}
```

> **Background appearance detection** (`is_dark_background` / `is_light_background`):
> 1. Checks `COLORFGBG` (e.g. `"15;0"` where background `0..6, 8` is dark; `7, 9..15` is light).
> 2. Checks `ITERM_PROFILE` (case-insensitive substring check for `"light"` or `"dark"`).
> 3. Checks `TERM_BACKGROUND` (`"light"`, `"white"`, `"dark"`, `"black"`).
> 4. On macOS (`darwin`), automatically queries the macOS system appearance (`defaults read -g AppleInterfaceStyle`), recognizing Light mode vs. Dark mode.
> 5. Defaults to `true` (dark background) when indeterminate.

> Following the [no-color.org](https://no-color.org/) convention, if the `NO_COLOR`
> environment variable is set to a non-empty value, `term.is_color_enabled()` returns
> `false` and all color helper functions return their input unchanged without ANSI
> sequences. `FORCE_COLOR` (any value other than `"0"`) forces the opposite.

## 98.2 ANSI Colors & Styles

Color functions take a `string` and wrap it in the corresponding ANSI escape codes,
returning a new `string`. If color is disabled, they return the original string untouched:

| Helper | Style |
|---|---|
| `term.bold(s)`, `term.dim(s)`, `term.italic(s)`, `term.underline(s)` | Text attributes |
| `term.red(s)`, `term.green(s)`, `term.yellow(s)`, `term.blue(s)` | Standard 16-color foregrounds |
| `term.magenta(s)`, `term.cyan(s)`, `term.white(s)`, `term.gray(s)` | Standard 16-color foregrounds |
| `term.bg_red(s)`, `term.bg_green(s)`, `term.bg_yellow(s)`, `term.bg_blue(s)` | Standard 16-color backgrounds |
| `term.bg_magenta(s)`, `term.bg_cyan(s)`, `term.bg_white(s)` | Standard 16-color backgrounds |
| `term.color256(s, code)` / `term.bg_color256(s, code)` | 256-color palette (0-255) |
| `term.rgb(s, r, g, b)` | 24-bit TrueColor foreground |
| `term.bg_rgb(s, r, g, b)` | 24-bit TrueColor background |

The styled text is always the **first** argument. `term.strikethrough(s)` and
`term.inverse(s)` (swapped foreground and background) are also available.

```koloq
io.println(term.bold(term.green("Build succeeded!")))
io.println(term.rgb("Custom orange message", 255, 128, 0))
```

## 98.3 Inline Markup: `term.format`

`term.format` styles a message with bracket tags instead of nested calls:

```koloq
var msg : string = term.format("[bold green]Success:[/] [yellow]Compiled in 12ms[/]")
io.println(msg)
```

- Tags can combine styles: `[bold red]`, `[underline blue]`, `[bg_blue white]`.
- Attributes: `bold` (`b`), `dim` (`d`), `italic` (`i`), `underline` (`u`), `inverse`
  (`rev`), `strike` (`s`).
- Colors: `red`, `green`, `yellow`, `blue`, `magenta`, `cyan`, `white`, `gray`
  (`bright_black`), their `bright_` forms, and the backgrounds `bg_black` to `bg_white`.
- Dark variants for light backgrounds: `dark_green`, `dark_blue`, `dark_cyan`, `dark_red`, `dark_magenta`.
- `[/]` — and any named form (`[/red]`, `[/bold]`) — resets **all** active attributes.
- `\\[` escapes a literal bracket without opening a tag.
- Unrecognized tags are left verbatim, brackets included, so `[INFO]`, `a[0]` and
  `[1, 2]` pass through `term.format` untouched.
- Built-in symbol aliases can be interpolated directly: `{{tick}}`, `{{cross}}`,
  `{{warn}}` (or `{{warning}}`), `{{info}}`, `{{arrow}}`, `{{bullet}}`, `{{ellipsis}}` (double braces because `{...}` is Koloq string
  interpolation — `term.format` receives single braces).

```koloq
var status : string = term.format("{{tick}} [bold]Tests passed[/] {{warn}} [dim]2 skipped[/]")
io.println(status)
```

## 98.4 Text Width & ANSI Stripping

ANSI escape codes contain non-printing characters that skew `string.len()` and break
column alignment. `term` provides measurement and cleaning functions:

| Function | Returns | Description |
|---|---|---|
| `term.strip_ansi(s)` | `string` | Strips all ANSI SGR and CSI escape sequences |
| `term.visible_len(s)` | `int32` | Visual display width in columns (Unicode-aware) |
| `term.char_width(c)` | `int32` | Display width of character `c` (0, 1, or 2) per POSIX `wcwidth` |

Emojis (`🚀`, `🎉`) and full-width Asian characters (CJK) count as 2 columns, so tables and
boxes stay aligned:

```koloq
var styled : string = term.bold("Hello")
io.println("Byte len: {styled.len()}")             // 13 with color (escape bytes included), 5 without
io.println("Visible len: {term.visible_len(styled)}") // 5 columns
```

`visible_len` measures grapheme cluster by grapheme cluster (Unicode
Standard Annex 29, via [`unicode.graphemes`](99-unicode.md#994-grapheme-clusters-unicode-standard-annex-29)),
not code point by code point: a multi-code-point emoji sequence — a family
joined by ZWJ, a two-letter flag, an emoji with a skin-tone modifier, or a
symbol forced to emoji presentation by `U+FE0F` — counts as 2 columns for
the whole sequence, never the sum of each of its code points' own width.
`char_width` stays a per-code-point primitive; it is `visible_len` that is
cluster-aware.

## 98.5 Screen & Cursor Control

These functions return escape sequence strings that can be output to position the
cursor or clear regions of the console:

```koloq
// Cursor positioning
io.print(term.cursor_to(1, 1))      // Move cursor to top-left (row 1, col 1)
io.print(term.cursor_up(2))         // Move cursor up 2 lines
io.print(term.cursor_down(1))       // Move cursor down 1 line

// Clearing
io.print(term.clear_line())         // Clear the current line
io.print(term.clear_screen())       // Clear the whole screen

// Cursor visibility
io.print(term.cursor_hide())
// ... perform visual redraw ...
io.print(term.cursor_show())
```

Also available: `term.clear_to_line_end()`, `term.cursor_forward(n)`,
`term.cursor_back(n)`.

## 98.6 Interactive Raw Mode & Passwords

Raw mode configures the terminal to deliver single keypresses immediately without
waiting for the user to press Enter, and disables automatic echo:

```koloq no-check
var guard : term.RawModeGuard = term.enable_raw_mode()
try {
    var event : term.KeyEvent = term.read_key()
    if event.key == term.Key.UP {
        // Handle Up Arrow
    }
} finally {
    guard.exit()    // Always restore normal terminal settings
}
```

`guard.is_active()` says whether raw mode is still on; `exit()` a second time does nothing.
Neither entering raw mode nor leaving it discards what was typed ahead: the next read gets
it. The one exception is a session that received mouse events, whose unread input is dropped
on `exit()`. Under Linux and macOS, raw mode keeps the terminal's translation of Enter's
carriage return into a newline, so that a line left unread ends for the standard input: the
`text` of `Enter` is then `"\n"`. Test its `key`, not its `text`.
`KeyEvent` exposes the fields `key` (a `Key`), `ch` (`char`), `text` (the raw bytes
of the keypress), `ctrl` and `alt`. Key combinations using the Alt modifier (e.g. `Alt+F`)
set `alt` to `true` with the corresponding character in `ch`. `read_key(timeout_ms)` returns
`Key.UNKNOWN` when the timeout elapses with no input.

Besides `CHAR`, `read_key` recognises `ENTER`, `TAB`, `BACKTAB` (Shift-Tab), `BACKSPACE`, `ESCAPE`, `CTRL_C`,
the arrows, `PAGE_UP`/`PAGE_DOWN`, `HOME`/`END`, `INSERT`/`DELETE`, the function
keys `F1`–`F12`, and `MOUSE` (when mouse tracking is enabled), in the escape sequences
xterm-compatible terminals and the Linux console send. Any other sequence arrives as
`CHAR`, with the whole sequence in `text`.

### Mouse Tracking Support

`term` provides ANSI SGR 1006 mouse tracking activation helpers:

```koloq no-check
io.print(term.enable_mouse())
try {
    var ev : term.KeyEvent = term.read_key()
    if ev.key == term.Key.MOUSE {
        // ev.text contains the raw SGR mouse sequence (e.g. "\x1b[<0;20;10M")
    }
} finally {
    io.print(term.disable_mouse())
}
```

- `term.enable_mouse()`: emits sequences enabling standard and SGR 1006 extended mouse tracking mode (`\x1b[?1000h\x1b[?1002h\x1b[?1006h`).
- `term.disable_mouse()`: disables mouse tracking and restores standard cursor selection (`\x1b[?1006l\x1b[?1003l\x1b[?1002l\x1b[?1000l`).

For higher-level decoding into events, buttons, and coordinates, use [`tui`](121-tui.md) (`tui.Event.parse_sgr_mouse`, or `read_event` of a `tui.Terminal`).

For password prompts, `term.read_password` manages the raw mode and backspace handling
automatically. It falls back to a plain line read when stdin is not a TTY, and raises
`term.TermException` if the user aborts with Ctrl-C:

```koloq no-check
var pwd : string = term.read_password("Enter secret: ")
```

## 98.7 Box Drawing

`term.box` frames multiline text with borders and an optional title in the top border:

```koloq
var card : string = term.box(
    "Koloq Lang v1.0\nHigh performance actor runtime",
    "Koloq System",
    term.BorderStyle.ROUNDED,
    1
)
io.println(card)
```

Output:
```
╭── Koloq System ────────────────╮
│ Koloq Lang v1.0                │
│ High performance actor runtime │
╰────────────────────────────────╯
```

Supported `BorderStyle` values are `ROUNDED`, `SINGLE`, `DOUBLE`, `HEAVY`, and
`ASCII`. On a terminal that does not support UTF-8, every style degrades to `ASCII`
so the frame never becomes mojibake.

For a fully custom frame, build a `term.BoxBorder(tl, tr, bl, br, h, v)` (six
one-character strings) and pass it to `term.box_custom`:

```koloq
var dashed : term.BoxBorder = term.BoxBorder("+", "+", "+", "+", "=", "|")
io.println(term.box_custom("content", dashed, "Title", 1))
```

## 98.8 Symbols & Spinners

`term.Symbols` gives Unicode icons that fall back to ASCII when the terminal is not UTF-8:
`tick()`, `cross()`, `warning()`, `info()`, `arrow()`, `bullet()`, `ellipsis()`:

```koloq
io.println(term.Symbols.tick() + " Job complete")
io.println(term.Symbols.cross() + " Job failed")
io.println(term.Symbols.warning() + " High memory usage")
```

Animated spinners can cycle through frames returned by `term.Symbols.spinner_frames()`.


---

## Example Demonstrator

A complete, runnable demonstrator program is available in [`doc/lang/demo/term/`](../demo/term/):
- [`main.kq`](../demo/term/src/main.kq)
- [`README.md`](../demo/term/README.md)

---

This closes Part XXI. Continue to Part XXII, [`unicode`](99-unicode.md).
