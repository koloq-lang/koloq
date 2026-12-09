# Koloq Standard Library Demo: `encoding.xml`

This demonstration highlights the **`encoding.xml`** standard library module in Koloq, implementing XML 1.0 parsing, DOM tree navigation, XPath subset querying, programmatic XML construction, and serialization.

---

## Features Covered

1. **XML 1.0 Parsing (`encoding.xml.parse`)**:
   - Parsing declarations (`<?xml ...?>`), comments (`<!-- ... -->`), nested elements, and attribute maps into an `XmlDocument`.
2. **DOM Tree Traversal (`XmlNode`)**:
   - Element inspection: `.name()`, `.local_name()`, `.attribute(name)`, `.has_attribute(name)`.
   - Child lookups: `.find(tag)` and `.find_all(tag)`.
   - Text extraction: `.text()` concatenating inner character data.
3. **XPath Querying**:
   - Descendant search (`//step`).
   - Attribute predicates (`//item[@category='release']`).
   - Single and multi-match selectors: `.select(xpath)` and `.select_all(xpath)`.
4. **Programmatic DOM Assembly**:
   - Constructing nodes via factory functions: `element(name)`, `text_node(content)`.
   - Setting attributes with `.set_attribute()` and assembling trees with `.append()`.
5. **Serialization**:
   - Formatted output with `encoding.xml.stringify_pretty(node, indent)` (an element with a text or comment child is written compact).
6. **Validation & Error Handling**:
   - Raising and catching `XmlException` on mismatched closing tags or syntax corruptions.

---

## Building and Running

This demo is a package of the demos workspace (see [the demos README](../README.md#running-the-demos)).
With the Koloq environment initialized, from this directory:

```bash
koloq run
```

or from `doc/lang/demo/`: `koloq run -p encoding_xml_demo`. koloq builds the demo (and what it depends on)
into `doc/lang/demo/target/debug/`, then runs it.

