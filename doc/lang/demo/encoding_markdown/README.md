# Koloq Standard Library Demo: `encoding.markdown`

This demonstration shows the **`encoding.markdown`** standard library module: rendering
CommonMark 0.30 Markdown, optionally with GitHub's tables and strikethrough, as HTML (the output of markdown-it), its options, and the
document tree.

---

## Features Covered

1. **Rendering (`encoding.markdown.to_html`, `encoding.markdown.inline_to_html`)**:
   - A whole document: headings, emphasis, links, lists, fenced code, block quotes.
   - Inline text alone, without a paragraph around it.
2. **Options (`MarkdownOptions`)**:
   - `html = false`: raw HTML is escaped (for untrusted text).
   - `xhtml_out = false`, `breaks = true`: HTML4 void elements, line breaks kept.
   - `tables = true`, `strikethrough = true`: GitHub's tables (with column alignments)
     and `~~strikethrough~~`, off by default.
3. **The document tree (`encoding.markdown.parse`, `MdNode`, `render_html`)**:
   - A table of contents from the headings (`heading_level`, `plain_text`, `line`).
   - The column alignments of a table (`TABLE`, `TABLE_HEADER_CELL`, `align`).
   - Every link rewritten in the tree, then the tree rendered.

---

## Building and Running

This demo is a package of the demos workspace (see [the demos README](../README.md#running-the-demos)).
With the Koloq environment initialized, from this directory:

```bash
koloq run
```

or from `doc/lang/demo/`: `koloq run -p encoding_markdown_demo`. koloq builds the demo (and what it depends on)
into `doc/lang/demo/target/debug/`, then runs it.
