# 119. `encoding.yaml`

`encoding.yaml` reads and writes a **safe subset** of YAML as a tree of
`YamlValue` nodes — modeled directly on [`encoding.json`](65-encoding.json.md)'s
`JsonValue` and [`encoding.toml`](66-encoding.toml.md)'s `TomlValue`. Unlike
TOML, a YAML document's root can be any kind, not just a mapping.

```koloq
import encoding.yaml
```

## 119.1 `YamlValue`

Same shape as `JsonValue`/`TomlValue`:

```koloq no-check
export enum YamlKind { NULL, BOOL, INTEGER, FLOAT, STRING, ARRAY, TABLE }

fn kind() -> enum YamlKind
fn is_null() -> bool       // also is_bool, is_int, is_float, is_number, is_string,
                           // is_array, is_table
fn as_bool() -> bool
fn as_int() -> int64
fn as_float() -> float64
fn as_string() -> string

fn len() -> int32                                   // array
fn at(index: int32) -> YamlValue
fn has(key: string) -> bool                         // table
fn get(key: string) -> YamlValue
fn keys() -> array<string>
fn push(value: YamlValue) var
fn set(key: string, value: YamlValue) var
fn remove(key: string) var -> bool                 // whether the key was there; the others keep their order
fn remove_at(index: int32) var -> YamlValue        // the node removed; OutOfBoundException out of range
operator [] (key: string) -> YamlValue             // as get
operator [] (index: int32) -> YamlValue            // as at
operator []= (key: string, value: YamlValue) var   // as set
operator []= (index: int32, value: YamlValue) var  // replaces an array element
```

Test the kind before reading — a mismatched access throws `YamlException`
(extends `Exception`, see [`root`](48-root.md)).

The indexers read and write as `get`, `at` and `set` do, as `JsonValue`'s
([65.1](65-encoding.json.md#651-jsonvalue)): a read gives the node itself, so a write into it
changes the tree.

```koloq
var conf : encoding.yaml.YamlValue = encoding.yaml.parse("server:\n  tags: [1, 2]\n")
conf["server"]["tags"][0] = encoding.yaml.yaml_int(7)
val first : int64 = conf["server"]["tags"][0].as_int()
io.println("{first}")   // 7
```

A `YamlValue` is `Printable`: `"{x}"` and `cast<string>(x)` write its text, as `stringify`
does, and a generic `<T isfrom Printable>` takes it
([138.12](138-interfaces.md#13812-the-interfaces-of-the-kernel)).

A `YamlValue` is also [`Iterable`](24-loops.md#247-walking-an-object-iterable): `for var item in
node` walks the elements of an array, from the first; on a node of another kind the walk
raises `YamlException` when it starts.

The constructors build a tree to write:

```koloq no-check
encoding.yaml.yaml_null() / yaml_bool(value: bool) / yaml_int(value: int64) / yaml_float(value: float64)
encoding.yaml.yaml_string(value: string) / yaml_array() / yaml_table()   // an empty array, an empty table
```

```koloq
var tags : encoding.yaml.YamlValue = encoding.yaml.yaml_array()
tags.push(encoding.yaml.yaml_string("fast"))
tags.push(encoding.yaml.yaml_bool(true))
var app : encoding.yaml.YamlValue = encoding.yaml.yaml_table()
app["name"] = encoding.yaml.yaml_string("demo")
app["tags"] = tags
io.print(encoding.yaml.stringify(app))   // name: demo, then tags: and its two items, one per line
for var item in tags {
    io.println("{item}")                 // fast, then true
}
```

## 119.2 Parsing and Writing

```koloq
var src : string = "name: demo\ntags: [fast, small]\n"
var doc : encoding.yaml.YamlValue = encoding.yaml.parse(src)
io.println(doc.get("name").as_string())          // demo
io.println(doc.get("tags").at(0).as_string())    // fast

var out : string = encoding.yaml.stringify(doc)
```

`parse` requires the text to contain **exactly one** document (it throws
`YamlException` otherwise). For `---`-separated multi-document text, use
`parse_all`/`stringify_all`:

```koloq
var multi : string = "a: 1\n---\nb: 2\n"
var docs : array<encoding.yaml.YamlValue> = encoding.yaml.parse_all(multi)
var both : string = encoding.yaml.stringify_all(docs)
```

For control over the output, use `stringify_with(value, options)`:

```koloq no-check
export struct StringifyOptions {
    indent : int32,
    flow_arrays : bool,
    flow_tables : bool,
    sort_keys : bool
}
encoding.yaml.default_stringify_options() -> struct StringifyOptions   // indent 2, block style, insertion order
```

```koloq
fn sorted_yaml(value : encoding.yaml.YamlValue) -> string {
    var opts : struct encoding.yaml.StringifyOptions = encoding.yaml.default_stringify_options()
    opts.sort_keys = true
    return encoding.yaml.stringify_with(value, opts)
}
```

## 119.3 Safe Subset — What's Not Supported

This module covers mappings, sequences, scalars (including flow `[...]`/
`{...}` collections), comments, and multi-document `---` text — the
day-to-day shape of a YAML configuration file. It deliberately does **not**
implement the following parts of the full YAML 1.1/1.2 grammar:

- **Anchors & aliases** (`&name`, `*name`) and **custom tags** (`!!str`).
- **Block scalars** (`|`, `>`) — multi-line strings with folding/chomping.
  Use a quoted string instead (which must itself fit on one physical line —
  no multi-line quoted strings either).
- **`yes`/`no`/`on`/`off` as booleans** (YAML 1.1). This module follows the
  stricter **YAML 1.2 core schema**: only `true`/`false` (and case variants)
  resolve as booleans — this avoids the well-known "Norway problem" where a
  country code `NO` gets silently parsed as `false`.
- **Automatic timestamp resolution** — a date-shaped scalar stays a `STRING`.
- **Complex (non-scalar) mapping keys** (`? ... : ...`) and **merge keys**
  (`<<:`).

The header comment of the module (`std/encoding/yaml/yaml.kq`) gives
the same list.


---

## Example Demonstrator

A complete, runnable demonstrator program is available in [`doc/lang/demo/encoding_yaml/`](../demo/encoding_yaml/):
- [`main.kq`](../demo/encoding_yaml/src/main.kq)
- [`README.md`](../demo/encoding_yaml/README.md)

---

Continue to [`shell`](120-shell.md).
