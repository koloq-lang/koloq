# Koloq Terminal (term) Module Demonstrator

This demonstrator highlights the terminal capabilities, typography, and box drawing features provided by `import term`. It showcases how to build terminal user interfaces (TUIs), status dashboards, and rich command-line interfaces.

---

## Key Features Covered

1. **Terminal Capabilities & Introspection**:
   - TTY detection: `term.is_stdout_atty()`.
   - Color capability negotiation: `term.is_color_enabled()` and `term.color_depth()`.
   - Window geometry queries: `term.size()`, `term.width()`, and `term.height()`.

2. **Text Metrics & Unicode Display**:
   - Column character width: `term.char_width(ch)` (handling 1-column ASCII, 2-column wide East Asian CJK characters, and 0-column combining marks).
   - ANSI-stripped visual measurement: `term.visible_len(s)` vs raw string `s.len()`.
   - Stripping ANSI escape sequences: `term.strip_ansi(s)`.

3. **Color & Typography Palette**:
   - Standard 16 ANSI colors: `term.red`, `term.green`, `term.blue`, etc.
   - Text attributes: `term.bold`, `term.dim`, `term.italic`, `term.underline`, `term.inverse`, `term.strikethrough`.
   - Extended 256-color palette: `term.color256(text, code)` and `term.bg_color256(text, code)`.
   - 24-bit TrueColor RGB: `term.rgb(text, r, g, b)` and `term.bg_rgb(text, r, g, b)`.

4. **Rich Markup & Symbols**:
   - High-level markup formatting: `term.format("[bold green]{{tick}} ...[/]")`.
   - Standard glyphs with UTF-8/ASCII fallback: `term.Symbols.tick()`, `cross()`, `warning()`, `info()`, `arrow()`, `bullet()`, `spinner_frames()`.

5. **Box & Panel Drawing**:
   - Rendering bordered panels with titles and padding: `term.box(content, title, BorderStyle.ROUNDED, padding)`.
   - Multiple border styles: `ROUNDED`, `SINGLE`, `DOUBLE`, `HEAVY`, and `ASCII`.

6. **Cursor & Screen Control**:
   - Cursor movement: `term.cursor_to(row, col)`, `term.cursor_up(n)`, `term.cursor_down(n)`.
   - Screen manipulation: `term.clear_screen()`, `term.clear_line()`.
   - Visibility: `term.cursor_hide()`, `term.cursor_show()`.

---

## Source Files

- [main.kq](src/main.kq): Complete demonstrator program.

---

## Building and Running

This demo is a package of the demos workspace (see [the demos README](../README.md#running-the-demos)).
With the Koloq environment initialized, from this directory:

```bash
FORCE_COLOR=1 koloq run
```

or from `doc/lang/demo/`: `FORCE_COLOR=1 koloq run -p term_demo`. koloq builds the demo (and what it depends on)
into `doc/lang/demo/target/debug/`, then runs it.

