# 64. `encoding.ini`

`encoding.ini` reads and writes INI files (`[section]` headers, `key = value` pairs).
INI has no type system — every value is a string, and there is at most one level of
section nesting — so this module represents a parsed document as an
[`encoding.toml.TomlValue`](66-encoding.toml.md#661-tomlvalue) tree (a section becomes a
sub-table; a key becomes a `STRING` leaf) rather than its own tree type. A program reads
TOML and INI sources through one tree type.

```koloq
import encoding.ini
import encoding.toml    // for the TomlValue type of a parsed document
```

## 64.1 Parsing

```koloq
var src : string = (
    "name = MyApp\n" +
    "debug = true\n" +
    "\n" +
    "[database]\n" +
    "host = localhost\n" +
    "port = 5432\n")

var doc : encoding.toml.TomlValue = encoding.ini.parse(src)
io.println(doc.get("name").as_string())                        // "MyApp"
io.println(doc.get("debug").as_string())                       // "true" (a string, not a bool!)
io.println(doc.get("database").get("host").as_string())        // "localhost"
```

Every leaf value — even something that looks like a boolean or a number — comes back as
a `TomlValue` of kind `STRING`; INI itself has no other type. Convert it yourself
(e.g. via [`convert`](50-convert.md)'s `.parse_bool()`/`.parse_int32()`) if you need a
typed value.

`parse_with(text, dialect)` accepts a custom `Dialect`; `default_dialect()` returns the
defaults below, which `parse` uses:

```koloq no-check
export struct Dialect {
    comment_hash : bool,   // '#' starts a comment (default true)
    comment_semi : bool,   // ';' starts a comment (default true)
    trim : bool,           // strip whitespace around keys/values (default true)
    unquote : bool         // strip one matching pair of '/" around a value (default true)
}
```

A malformed line -- a `[` without `]`, a line without `=`, an empty key -- throws
`IniException` (extends `Exception`, see [`root`](48-root.md)). `[a.b]` is a section
named `a.b`, not a nesting.

## 64.2 Writing

```koloq
var text : string = encoding.ini.stringify(doc)
```

`stringify` throws `IniException` if the tree doesn't fit INI's shape — nesting beyond
one level, or a non-scalar leaf (e.g. an array, which INI cannot represent).


---

## Example Demonstrator

A complete, runnable demonstrator program is available in [`doc/lang/demo/encoding_ini/`](../demo/encoding_ini/):
- [`main.kq`](../demo/encoding_ini/src/main.kq)
- [`README.md`](../demo/encoding_ini/README.md)

---

Continue to [`encoding.json`](65-encoding.json.md).
