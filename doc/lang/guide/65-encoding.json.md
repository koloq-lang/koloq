# 65. `encoding.json`

`encoding.json` parses and produces JSON (RFC 8259) as a tree of `JsonValue` nodes — the
Koloq equivalent of Rust's `serde_json::Value` or Go's `interface{}` tree, since Koloq
has no ergonomic recursive `variant` for this shape.

```koloq
import encoding.json
```

## 65.1 `JsonValue`

Every node has a `JsonKind` (`NULL`, `BOOL`, `INTEGER`, `FLOAT`, `STRING`, `ARRAY`,
`OBJECT`) and a matching set of `is_*`/`as_*` accessors:

```koloq no-check
fn kind() -> enum JsonKind
fn is_null() / is_bool() / is_int() / is_float() / is_number() / is_string()
   / is_array() / is_object() -> bool

fn as_bool() -> bool / as_int() -> int64 / as_float() -> float64 / as_string() -> string

fn len() -> int32                    // array/object element count
fn at(index: int32) -> JsonValue     // array element
fn has(key: string) -> bool          // object
fn get(key: string) -> JsonValue     // object
fn keys() -> array<string>           // object, insertion order

fn push(value: JsonValue) var        // append to an array
fn set(key: string, value: JsonValue) var  // set on an object
fn remove(key: string) var -> bool   // remove from an object: whether the key was there
fn remove_at(index: int32) var -> JsonValue  // remove from an array: the node removed

operator [] (key: string) -> JsonValue           // as get
operator [] (index: int32) -> JsonValue          // as at
operator []= (key: string, value: JsonValue) var // as set
operator []= (index: int32, value: JsonValue) var  // replaces an array element
```

**Test the kind before reading.** Per the language-wide error model (see
[`root`](48-root.md)), an incoherent access — reading `as_int()` on a string node, a
missing key — throws `JsonException` rather than returning a default.

Numbers distinguish `INTEGER` from `FLOAT` at parse time (no `.`/`e` in the literal →
`INTEGER`). `as_int()` requires `INTEGER`; `as_float()` accepts either (an `INTEGER` is
promoted); `is_number()` covers both.

**Indexers.** `doc["server"]["port"]` reads as `get` and `at` chained, and
`doc["server"]["port"] = v` writes as `set`; an index replaces an array element. A read
gives the node itself, not a copy, so writing into it changes the tree. The errors are the
methods': `JsonException` for a node of another kind or an absent key,
`OutOfBoundException` for an index out of range.

```koloq
var cfg : encoding.json.JsonValue = encoding.json.parse("{{\"server\": {{\"port\": 80, \"tags\": [\"a\", \"b\"]}}}}")
cfg["server"]["port"] = encoding.json.json_int(8080)
cfg["server"]["tags"][1] = encoding.json.json_string("c")
io.println(encoding.json.stringify(cfg))   // {"server":{"port":8080,"tags":["a","c"]}}
```

A `JsonValue` is `Printable`: `"{x}"` and `cast<string>(x)` write its compact text, as
`stringify` does, and a generic `<T isfrom Printable>` takes it
([138.12](138-interfaces.md#13812-the-interfaces-of-the-kernel)).

A `JsonValue` is also [`Iterable`](24-loops.md#247-walking-an-object-iterable): `for var item in
node` walks the elements of an array, from the first; on a node of another kind the walk
raises `JsonException` when it starts.

## 65.2 Building a Value

```koloq no-check
encoding.json.json_null() -> JsonValue
encoding.json.json_bool(value: bool) -> JsonValue
encoding.json.json_int(value: int64) -> JsonValue
encoding.json.json_float(value: float64) -> JsonValue
encoding.json.json_string(value: string) -> JsonValue
encoding.json.json_array() -> JsonValue     // empty array, then push(...)
encoding.json.json_object() -> JsonValue    // empty object, then set(...)
```

```koloq
var obj : encoding.json.JsonValue = encoding.json.json_object()
obj.set("name", encoding.json.json_string("Koloq"))
obj.set("version", encoding.json.json_int(1))

var tags : encoding.json.JsonValue = encoding.json.json_array()
tags.push(encoding.json.json_string("lang"))
obj.set("tags", tags)
```

A key and an element are removed in place: `remove(key)` takes a key and its value out of an
object, the other keys keeping their order, and says whether it was there; `remove_at(index)`
takes an element out of an array and returns it, the later ones moving down by one.

```koloq
var config : encoding.json.JsonValue = encoding.json.parse("{{\"name\": \"Koloq\", \"secret\": \"x\"}}")
io.println("{config.remove(\"secret\")}")    // true
io.println("{config.remove(\"secret\")}")    // false: no longer there
io.println(encoding.json.stringify(config))  // {"name":"Koloq"}

var queue : encoding.json.JsonValue = encoding.json.parse("[1, 2, 3]")
io.println("{queue.remove_at(0).as_int()}")  // 1
io.println(encoding.json.stringify(queue))   // [2,3]
```

`remove` on a node that is not an object, and `remove_at` on one that is not an array, throw
`JsonException`; `remove_at` out of range throws `OutOfBoundException`, as `at` does.

## 65.3 Parsing and Serializing

```koloq
var input : string = "{{\"name\": \"Koloq\", \"version\": 1}}"   // {{ }} write a brace
var doc : encoding.json.JsonValue = encoding.json.parse(input)
if doc.is_object() and doc.has("name") {
    io.println(doc.get("name").as_string())   // Koloq
}

var compact : string = encoding.json.stringify(doc)
var pretty  : string = encoding.json.stringify_pretty(doc, 2)   // indent width
io.println(compact)   // {"name":"Koloq","version":1}
```

`parse` throws `JsonException` on malformed input; its `message` gives the cause and the
position (`':' expected at line 2, column 6`), as for an access of the wrong kind or a missing
key (`not an integer (a string)`, `no key 'b'`). A number JSON cannot read (`--1`, `1e`) or that is out of range
(`1e999`: JSON has no infinity) is a `JsonException` too, and `stringify` throws one for a float
that is not finite rather than write a text no parser reads. Object key order is preserved
(insertion order), both when parsing and when serializing.

Strings follow RFC 8259 §7 both ways. `parse` decodes every escape — `\"`, `\\`,
`\/`, `\b`, `\f`, `\n`, `\r`, `\t` and `\uXXXX`, a character outside the BMP
written as its UTF-16 surrogate pair:

```koloq
var v : encoding.json.JsonValue = encoding.json.parse("\"10\\u6708 \\ud83d\\ude00\"")
io.println(v.as_string())                     // 10月 😀
```

Another escape (`\x41`, `\a`…) and a surrogate without its other half throw
`JsonException`: a Koloq string holds characters, not UTF-16 code units.
`stringify` writes `\"` and `\\`, the short escapes for the control characters
that have one, `\u00XX` for the other control characters (U+0000–U+001F), and
every other character as it is, non-ASCII included — the output of Python's
`json.dumps(…, ensure_ascii=False)`.


---

## Example Demonstrator

A complete, runnable demonstrator program is available in [`doc/lang/demo/encoding_json/`](../demo/encoding_json/):
- [`main.kq`](../demo/encoding_json/src/main.kq)
- [`README.md`](../demo/encoding_json/README.md)

---

Continue to [`encoding.toml`](66-encoding.toml.md).
