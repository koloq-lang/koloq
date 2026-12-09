# 122. `encoding.html`

`encoding.html` escapes text for HTML and replaces the character references of an
HTML text by their characters, by the rules of HTML5 — exactly as Python's
`html.escape` and `html.unescape` do. It knows the 2,231 named references of HTML5
(`&eacute;`, `&NotEqualTilde;`, and the historical ones accepted without `;`, such as
`&copy`). It is not an HTML parser: it reads neither tags nor attributes.

```koloq
import encoding.html
```

## 122.1 Escaping

```koloq no-check
encoding.html.escape(s: string, quote: bool = true) -> string
```

`&`, `<` and `>` become `&amp;`, `&lt;` and `&gt;`; with `quote` (the default), `"`
and `'` become `&quot;` and `&#x27;` too, so the result is safe inside an attribute
value as well as between tags.

```koloq
io.println(encoding.html.escape("<a href=\"x\">Tom & Jerry's</a>"))
// &lt;a href=&quot;x&quot;&gt;Tom &amp; Jerry&#x27;s&lt;/a&gt;
io.println(encoding.html.escape("1 < 2 \"ok\"", false))
// 1 &lt; 2 "ok"
```

## 122.2 Unescaping

```koloq no-check
encoding.html.unescape(s: string) -> string
```

Every reference is replaced; what is not a reference stays as it is:

```koloq
io.println(encoding.html.unescape("caf&eacute; &#233; &#xE9; &copy 2026 &#128; &bogus;"))
// café é é © 2026 € &bogus;
```

- **Numeric** references, decimal `&#233;` or hexadecimal `&#xE9;` (`;` optional).
  As in HTML5, `&#0;` gives U+FFFD, `&#128;`–`&#159;` the characters of Windows-1252
  (`&#128;` → `€`), a surrogate or a code point beyond U+10FFFF gives U+FFFD, and a
  control character or a non-character (`&#1;`, `&#xFFFE;`) gives nothing.
- **Named** references, with their `;` or, for the historical names, without. When a
  name is unknown, its longest prefix that is a historical name is used, followed by
  the rest: `&notit;` reads `¬it;`.

## 122.3 The Entity Table

```koloq no-check
encoding.html.has_entity(name: string) -> bool    // name without & and ; ("eacute")
encoding.html.entity(name: string) -> string      // its characters
```

`entity` throws `HtmlException` (extends `Exception`, see [`root`](48-root.md)) for
a name that is not an HTML5 entity; test with `has_entity` first. An entity is one or
two code points: `entity("NotEqualTilde")` is `≂` followed by a combining long solidus.

## 122.4 Limitations

- No HTML parsing (tags, attributes, comments) and no sanitizing: `escape` makes text
  safe to insert, it does not make received HTML safe.
- The table is the one of HTML5, frozen by the WHATWG, as Python 3.13 ships it.

---

## Example Demonstrator

A complete, runnable demonstrator program is available in [`doc/lang/demo/encoding_html/`](../demo/encoding_html/):
- [`main.kq`](../demo/encoding_html/src/main.kq)
- [`README.md`](../demo/encoding_html/README.md)

---

Continue to [`encoding.markdown`](123-encoding.markdown.md).
