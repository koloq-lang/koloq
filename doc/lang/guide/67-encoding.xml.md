# 67. `encoding.xml`

`encoding.xml` reads and writes XML 1.0 as a tree of `XmlNode` nodes, with a small XPath
subset for querying. Modeled on [`encoding.json`](65-encoding.json.md)/
[`encoding.toml`](66-encoding.toml.md)'s tree shape, adapted for XML's
element/text/comment distinction, attributes, and namespaces.

```koloq
import encoding.xml
```

## 67.1 Parsing and Serializing

```koloq
var src : string = "<library><book id=\"1\"><title>Koloq</title></book></library>"
var doc : encoding.xml.XmlDocument = encoding.xml.parse(src)
var lib : encoding.xml.XmlNode = doc.root()

var compact : string = encoding.xml.stringify(lib)
var pretty  : string = encoding.xml.stringify_pretty(lib, 2)
```

Malformed documents throw `XmlException` (extends `Exception`, see
[`root`](48-root.md)); its message says what is wrong and, for a parse error, the
offset in the text where it was found.

A `XmlNode` is `Printable`: `"{x}"` and `cast<string>(x)` write its markup, as `to_string()`
does, and a generic `<T isfrom Printable>` takes it
([138.12](138-interfaces.md#13812-the-interfaces-of-the-kernel)).

## 67.2 `XmlNode`

```koloq no-check
export enum XmlNodeKind { ELEMENT, TEXT, COMMENT, CDATA }

fn kind() -> enum XmlNodeKind
fn is_element() -> bool
fn is_text() -> bool

fn name() -> string           // qualified name, as written (e.g. "ns:item")
fn local_name() -> string     // name without a namespace prefix
fn namespace_uri() -> string

fn has_attribute(name: string) -> bool
fn attribute(name: string) -> string
fn attribute_names() -> array<string>
fn set_attribute(name: string, value: string) var

fn children() -> array<XmlNode>
fn find(name: string) -> XmlNode          // first child element with that name
fn find_all(name: string) -> array<XmlNode>   // every child element with that name
fn append(child: XmlNode) var
fn text() -> string                       // concatenated text content

fn select(xpath: string) -> XmlNode       // first match of a small XPath subset (§67.3)
fn select_all(xpath: string) -> array<XmlNode>
```

An incoherent access throws `XmlException`: an attribute or `append` on a node that is not
an element, `attribute` of an absent name, `find` or `select` with no match, an invalid
XPath expression, `root()` of an empty document. Test with `has_attribute`, `find_all` or
`select_all` first. `children()` of a node that is not an element is empty.
`XmlDocument.to_string()` writes the root as `stringify` does.

Building a tree from scratch:

```koloq
var book : encoding.xml.XmlNode = encoding.xml.element("book")
book.set_attribute("id", "42")
book.append(encoding.xml.element("title"))
book.find("title").append(encoding.xml.text_node("Koloq Lang"))
io.println(encoding.xml.stringify(book))   // <book id="42"><title>Koloq Lang</title></book>
```

`encoding.xml.text_node(content)` and `encoding.xml.comment(content)` create the other
node kinds.

## 67.3 A Small XPath Subset

`select`/`select_all` accept `step(/step)*`, a leading or embedded `//step` ("any
descendant"), and predicates `[i]` (1-based index) and `[@attr]`/`[@attr='v']`
(attribute existence/equality):

```koloq
var toc : encoding.xml.XmlNode = encoding.xml.parse(
    "<book><chapter status=\"done\"><title>One</title></chapter>" +
    "<chapter><title>Two</title></chapter></book>").root()
var titles : array<encoding.xml.XmlNode> = toc.select_all("//chapter[@status='done']/title")
var second : encoding.xml.XmlNode = toc.select("chapter[2]")
io.println(second.text())    // Two
```

Every expression is relative to the node `select`/`select_all` is called on — a leading
`/` is treated the same as no leading `/`; there is no way to jump to the document root
from an arbitrary node.

## 67.4 Limitations

- **XPath is a small, fixed subset.** Only `step`, `//step`, `[i]`, and
  `[@attr]`/`[@attr='v']`/`[@attr="v"]` — no `..`, `*`, `text()`, or boolean predicate
  operators, and no absolute paths from the document root.
- **No external DTD/entity fetching.** Only the internal DTD subset's
  `<!ENTITY name "value">` declarations are read; an external entity declaration
  (`<!ENTITY e SYSTEM …>`) throws `XmlException`, and an external identifier on
  `<!DOCTYPE>` is ignored, never fetched. This is a deliberate XXE-safety choice, not just an
  unimplemented feature.
- **Names in `find`/`find_all`/XPath steps match the qualified name exactly as
  written** (e.g. `"ns:item"`), not the local name — a step `item` will not match an
  element actually named `ns:item`. Attribute names are likewise never
  namespace-resolved.
- **`stringify_pretty` only indents an element whose children are *all* elements
  themselves.** An element with any mixed content (text/comment alongside element
  children) falls back to compact rendering for that element, so pretty-printing
  never inserts whitespace that would change what `text()` returns.
- **Numeric character references (`&#NNN;`/`&#xHHHH;`) are decoded to their code
  point.** One that is not a number, or that names a character XML does not allow
  (`&#0;`, a surrogate, beyond U+10FFFF), throws `XmlException`.


---

## Example Demonstrator

A complete, runnable demonstrator program is available in [`doc/lang/demo/encoding_xml/`](../demo/encoding_xml/):
- [`main.kq`](../demo/encoding_xml/src/main.kq)
- [`README.md`](../demo/encoding_xml/README.md)

---

This closes Part XV. Continue to Part XVI, [`io`](68-io.md).
