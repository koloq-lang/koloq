# 123. `encoding.markdown`

`encoding.markdown` renders Markdown as HTML. It follows **CommonMark 0.30** in full —
paragraphs, ATX and Setext headings, thematic breaks, indented and fenced code,
HTML blocks, block quotes, lists, link reference definitions; emphasis, code
spans, inline and reference links and images, autolinks, raw HTML, backslash
escapes, entities and line breaks — and writes exactly the HTML of markdown-it
(markdown-it-py 3.0, preset `commonmark`). It is the engine `koloq-doc` renders
doc-comments with.

```koloq
import encoding.markdown
```

## 123.1 Rendering

```koloq no-check
encoding.markdown.to_html(src: string) -> string
encoding.markdown.to_html(src: string, options: MarkdownOptions) -> string
encoding.markdown.inline_to_html(src: string) -> string
encoding.markdown.inline_to_html(src: string, options: MarkdownOptions) -> string
```

```koloq
io.print(encoding.markdown.to_html("# Title\n\nSome *text* and `code`.\n"))
// <h1>Title</h1>
// <p>Some <em>text</em> and <code>code</code>.</p>
io.println(encoding.markdown.inline_to_html("**bold** [link](/u)"))
// <strong>bold</strong> <a href="/u">link</a>
```

`to_html` renders a document, each block followed by a line break. `inline_to_html`
renders the inline elements of a text alone, without a paragraph around them (a
table cell, a summary line); reference definitions are not read there.

Markdown has no syntax error: every text is a document, and neither function
throws, whatever the input.

```koloq no-check
encoding.markdown.escape_html(s: string) -> string
```

`escape_html` escapes a text as the renderer escapes the text of a document: `&`, `<`,
`>` and `"` (`&amp;`, `&lt;`, `&gt;`, `&quot;`), the apostrophe left as it is — for a
fragment of HTML written beside rendered Markdown. `encoding.html.escape` also escapes
the apostrophe (`&#x27;`), as Python's `html.escape` does.

```koloq
io.println(encoding.markdown.escape_html("a < b & \"c\" 'd'"))   // a &lt; b &amp; &quot;c&quot; 'd'
```

## 123.2 Options

```koloq
var src : string = "# Notes\n\n## Setup\n\nRun <b>it</b>.\n"
var o : encoding.markdown.MarkdownOptions = encoding.markdown.MarkdownOptions()
o.html = false            // escape raw HTML instead of passing it through
o.xhtml_out = false       // <br>, <hr>, <img …> instead of <br />, …
o.breaks = true           // a line break inside a paragraph becomes <br />
o.lang_prefix = "lang-"   // <code class="lang-koloq"> for a ```koloq block
o.max_nesting = 10        // past this depth, nested content is not parsed
o.tables = true           // GFM tables
o.strikethrough = true    // GFM ~~strikethrough~~
var html : string = encoding.markdown.to_html(src, o)
```

The defaults are markdown-it's `commonmark` preset: raw HTML passed through, XHTML
void elements, no line-break conversion, `language-`, a nesting limit of 20. Set
`html` to `false` for text from an untrusted source (`koloq-doc` does): `<script>`
becomes `&lt;script&gt;`. A link to `javascript:`, `vbscript:`, `file:` or `data:`
(except `data:image/gif|png|jpeg|webp`) is never made a link, whatever the options.

`tables` and `strikethrough`, off by default, add GitHub's tables and
strikethrough as markdown-it's `gfm-like` preset reads them (the Koloq guides are
written for it):

```koloq
var gfm : encoding.markdown.MarkdownOptions = encoding.markdown.MarkdownOptions()
gfm.tables = true
gfm.strikethrough = true
io.print(encoding.markdown.to_html("| Name | Default |\n|:-----|--------:|\n| `x` | 0 |\n", gfm))
// <table>
// <thead>
// <tr>
// <th style="text-align:left">Name</th>
// <th style="text-align:right">Default</th>
// </tr>
// </thead>
// <tbody>
// <tr>
// <td style="text-align:left"><code>x</code></td>
// <td style="text-align:right">0</td>
// </tr>
// </tbody>
// </table>
io.println(encoding.markdown.inline_to_html("~~gone~~ ~kept~", gfm))   // <s>gone</s> ~kept~
```

A table is a header row, then a row of delimiters (`---`, `:--` left, `:-:`
center, `--:` right) with as many cells; the rows that follow, up to a blank line
or a block that interrupts a paragraph, form its body. A short row gets empty
cells, a long one is cut, and `\|` is a pipe inside a cell. A table may interrupt
a paragraph. Strikethrough takes exactly two tildes, with the same flanking rules
as `*`: a single `~` is text.

## 123.3 The Document Tree

```koloq no-check
encoding.markdown.parse(src: string) -> MdNode                // a DOCUMENT node
encoding.markdown.parse(src: string, options: MarkdownOptions) -> MdNode
encoding.markdown.parse_inline(src: string) -> MdNode         // inline elements only
encoding.markdown.parse_inline(src: string, options: MarkdownOptions) -> MdNode
encoding.markdown.render_html(node: MdNode) -> string
encoding.markdown.render_html(node: MdNode, options: MarkdownOptions) -> string
```

A node has a `kind` (`MdKind`: `DOCUMENT`, `PARAGRAPH`, `HEADING`,
`THEMATIC_BREAK`, `BLOCK_QUOTE`, `LIST`, `ITEM`, `CODE_BLOCK`, `HTML_BLOCK`, the
table kinds `TABLE`, `TABLE_HEAD`, `TABLE_BODY`, `TABLE_ROW`, `TABLE_HEADER_CELL`,
`TABLE_CELL`, and inline `TEXT`, `SOFTBREAK`, `HARDBREAK`, `CODE`, `EMPH`, `STRONG`,
`LINK`, `IMAGE`, `HTML_INLINE`, `STRIKETHROUGH`), its `children`, and the fields of
its kind: `level` (heading), `ordered`, `start`, `tight`, `marker` (list), `info`
and `fenced` (code block), `destination` and `title` (link, image), `align` (table
cell: `left`, `center`, `right` or `""`), `literal` (text, code, raw HTML), and the
`line` a block starts on. `heading_level()` and `list_start()` check the kind (`list_start()`: an ordered list) and
throw `MarkdownException` on another; `plain_text()` gives the text without markup.

```koloq
var doc : encoding.markdown.MdNode = encoding.markdown.parse(src)
for var block in doc.children {
    if block.kind == encoding.markdown.MdKind.HEADING {
        io.println("{block.heading_level()} {block.plain_text()}")   // a table of contents
    }
}
io.print(encoding.markdown.render_html(doc))   // the same HTML as to_html(src)
```

A tree may be changed before it is rendered (a link's `destination`, a heading's
`level`, a node added or removed; `MdNode(kind)` makes an empty node); `render_html` writes
what it then holds.

`html` acts when the text is **read**: raw HTML becomes `HTML_BLOCK` and
`HTML_INLINE` nodes, which are written as they are. To escape it, parse with
`html = false` — rendering a tree read with `html` on does not escape it.

## 123.4 Limitations

- **CommonMark, plus GitHub's tables and strikethrough** as options: no task lists,
  no extended autolinks (`linkify`), no typographic replacements, no plugins.
- The output is markdown-it's, which departs from the spec's expected HTML on three
  of its 652 examples (218, 239, 240).
- The children of an `IMAGE` are what its `alt` text shows: an escaped character or
  an entity of its description is left out, as markdown-it renders it.

---

## Example Demonstrator

A complete, runnable demonstrator program is available in [`doc/lang/demo/encoding_markdown/`](../demo/encoding_markdown/):
- [`main.kq`](../demo/encoding_markdown/src/main.kq)
- [`README.md`](../demo/encoding_markdown/README.md)

---

Continue to [`locale`](124-locale.md).
