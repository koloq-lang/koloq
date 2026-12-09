# Koloq Standard Library Demo: `encoding.html`

This demonstration shows the **`encoding.html`** standard library module: escaping
untrusted text before inserting it into HTML, replacing the character references of
an HTML text by their characters, and looking up the 2,231 named references of HTML5.

---

## Features Covered

1. **Escaping (`encoding.html.escape`)**:
   - Between tags: `escape(s, false)` escapes `&`, `<` and `>`.
   - In an attribute value: `escape(s)` escapes the quotation marks too.
2. **Unescaping (`encoding.html.unescape`)**:
   - Named references (`&eacute;`), with or without `;` for the historical ones (`&copy 2026`).
   - Decimal and hexadecimal references (`&#169;`, `&#xA9;`), the Windows-1252 remapping of HTML5 (`&#128;` is `€`).
   - What is not a reference (`&bogus;`, a lone `&`) stays as it is.
3. **The entity table (`encoding.html.has_entity`, `encoding.html.entity`)**:
   - Looking a name up, and the `HtmlException` an unknown name raises.

---

## Building and Running

This demo is a package of the demos workspace (see [the demos README](../README.md#running-the-demos)).
With the Koloq environment initialized, from this directory:

```bash
koloq run
```

or from `doc/lang/demo/`: `koloq run -p encoding_html_demo`. koloq builds the demo (and what it depends on)
into `doc/lang/demo/target/debug/`, then runs it.
