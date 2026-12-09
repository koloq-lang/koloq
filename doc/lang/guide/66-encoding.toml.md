# 66. `encoding.toml`

`encoding.toml` reads and writes TOML v1.0.0 as a tree of `TomlValue` nodes — modeled
directly on [`encoding.json`](65-encoding.json.md)'s `JsonValue`. [`encoding.ini`](64-encoding.ini.md)
reuses this same tree type for its own, simpler format.

```koloq
import encoding.toml
```

## 66.1 `TomlValue`

Same shape as `JsonValue`, with a TOML-specific kind set:

```koloq no-check
export enum TomlKind { STRING, INTEGER, FLOAT, BOOL, DATETIME, ARRAY, TABLE }

fn kind() -> enum TomlKind
fn is_string() / is_int() / is_float() / is_number() / is_bool() / is_datetime()
   / is_array() / is_table() -> bool

fn as_string() -> string / as_int() -> int64 / as_float() -> float64
   / as_bool() -> bool / as_datetime() -> datetime.DateTime

fn len() -> int32 / at(index: int32) -> TomlValue        // array
fn has(key: string) -> bool / get(key: string) -> TomlValue / keys() -> array<string>  // table
fn push(value: TomlValue) var / set(key: string, value: TomlValue) var
fn remove(key: string) var -> bool                       // the other keys keep their order
fn remove_at(index: int32) var -> TomlValue              // the node removed; OutOfBoundException out of range
operator [] (key: string) / [] (index: int32) -> TomlValue          // as get, as at
operator []= (key: string, value: TomlValue) var                    // as set
operator []= (index: int32, value: TomlValue) var                   // replaces an array element

fn datetime_form() -> enum TomlDateTimeForm              // a DATETIME's form, see 66.3
fn line() -> int32 / column() -> int32                    // where the value is, see 66.4
fn key_line(key: string) -> int32 / key_column(key: string) -> int32
```

A node is built by `toml_string(value: string)`, `toml_int(value: int64)`,
`toml_float(value: float64)`, `toml_bool(value: bool)`, `toml_array()` and `toml_table()`
(empty, then `push` or `set`), and the four date-time builders of 66.3.

As with `JsonValue`, test the kind before reading — a mismatched access throws
`TomlException` (extends `Exception`, see [`root`](48-root.md)).

The indexers read and write as `get`, `at` and `set` do, as `JsonValue`'s
([65.1](65-encoding.json.md#651-jsonvalue)): a read gives the node itself, so a write into it
changes the tree.

```koloq
var conf : encoding.toml.TomlValue = encoding.toml.parse("[server]\nport = 80\n")
conf["server"]["port"] = encoding.toml.toml_int(8080)
val port : int64 = conf["server"]["port"].as_int()
io.println("{port}")   // 8080
```

A `TomlValue` is `Printable`: `"{x}"` and `cast<string>(x)` write its text, as `to_string()`
does, and a generic `<T isfrom Printable>` takes it
([138.12](138-interfaces.md#13812-the-interfaces-of-the-kernel)).

A `TomlValue` is also [`Iterable`](24-loops.md#247-walking-an-object-iterable): `for var item in
node` walks the elements of an array, from the first; on a node of another kind the walk
raises `TomlException` when it starts.

## 66.2 Parsing and Writing

```koloq
var config_text : string = "name = \"app\"\n\n[database]\nport = 5432\n"

var doc : encoding.toml.TomlValue = encoding.toml.parse(config_text)
io.println(doc.get("name").as_string())                 // app
io.println("{doc.get("database").get("port").as_int()}")    // 5432

var out : string = encoding.toml.stringify(doc)
```

`stringify`, `stringify_with` and `stringify_pretty` take the root table: another kind of
node throws `TomlException`.

For control over the output, use `stringify_with(value, options)`:

```koloq no-check
export struct StringifyOptions {
    indent : int32,          // spaces before nested inline structures (0: none)
    string_style : int32,    // 0: basic strings ("..."), 1: literal ('...') when safe
    sort_keys : bool,        // sort the keys (otherwise insertion order)
    group_tables : bool      // [section] headers for the root's tables (66.5)
}
```

`default_stringify_options()` gives `0`, `0`, `false`, `true`: the options of `stringify`.

```koloq
fn sorted_options() -> struct encoding.toml.StringifyOptions {
    var opts : struct encoding.toml.StringifyOptions = encoding.toml.default_stringify_options()
    opts.sort_keys = true
    return opts
}

var sorted : string = encoding.toml.stringify_with(doc, sorted_options())
```

To write a whole document laid out as a person writes one, use `stringify_pretty`:

```koloq no-check
encoding.toml.stringify_pretty(value: TomlValue, indent: int32 = 4) -> string
```

```toml
version = 2

[[package]]
name = "app"
dependencies = [
    "log 1.4.0",
]

[package.features]
default = []
```

A sub-table gets its own `[a.b]` header (a table that holds only sub-tables gets
none), an array of tables is written inline when each of its tables fits a 100-column
line and under `[[a]]` headers otherwise, sections are separated by an empty line,
every nonempty array is written on several lines with a trailing comma, keys are bare
when they can be, and strings are basic (`"`, `\` and control characters escaped, a
tab kept). This is the layout of the tomli-w TOML writer, byte for byte: `koloq`'s
`koloq.lock` and `artifacts.toml` are written this way.

## 66.3 Dates and times

TOML has four date-time forms, `datetime.DateTime` one. A DATETIME node holds a
`DateTime` — the missing parts filled in: no date → `1970-01-01`, no time → midnight, no
offset → UTC — and the form it was written in, which `stringify` and `stringify_pretty`
write it back in:

```koloq no-check
export enum TomlDateTimeForm { OFFSET_DATETIME, LOCAL_DATETIME, LOCAL_DATE, LOCAL_TIME }
```

```koloq
var dates : encoding.toml.TomlValue = encoding.toml.parse("day = 1979-05-27\nat = 07:32:00\n")
dates.get("day").datetime_form()            // LOCAL_DATE
encoding.toml.stringify(dates)              // day = 1979-05-27 / at = 07:32:00, as read
```

| Form | Written as | Built by |
|---|---|---|
| `OFFSET_DATETIME` | `1979-05-27T07:32:00+00:00` (`Z` is read as `+00:00`) | `toml_datetime(value: datetime.DateTime)` |
| `LOCAL_DATETIME` | `1979-05-27T07:32:00` | `toml_local_datetime(value: datetime.DateTime)` |
| `LOCAL_DATE` | `1979-05-27` | `toml_local_date(value: datetime.Date)` |
| `LOCAL_TIME` | `07:32:00` | `toml_local_time(value: datetime.Time)` |

Fractions of a second are kept to the microsecond and written with six digits
(`07:32:00.500000`), as Python's `isoformat` writes them.

## 66.4 Positions and errors

Every value `parse` reads knows where it starts, and every key of a table where it is
written — 1-based lines and columns, counted in characters; `0` for what is built in
code:

```koloq
var manifest : encoding.toml.TomlValue = encoding.toml.parse("[dependencies]\nlog = \"1.4\"\n")
var deps : encoding.toml.TomlValue = manifest.get("dependencies")
io.println("log at {deps.key_line("log")}:{deps.key_column("log")}")      // log at 2:1
io.println("its value at {deps.get("log").line()}:{deps.get("log").column()}")   // its value at 2:7
```

A table defined by a header (`[a.b]`) starts at its header; one made by a key (the `a`
of `a.b = 1` or of `[a.b]`), at that key; an element of an array of tables at its `[[…]]`.
`set` keeps the position of a key it overwrites.

A parse error is a `TomlException` whose `line` and `column` say where, and whose
message ends with it: `'a' is defined twice (at line 2, column 1)`, `invalid value 'abc'
(a string needs quotes) (at line 2, column 5)`. A number or a date the text gives wrongly (`0xus`,
`2023-02-30`) is a `TomlException` as well (`not a valid number`, `not a valid date or time`),
never an exception of `convert` or `datetime`. Any other error (an access to a value of
another kind) has `line` and `column` 0.

## 66.5 Limitations

`parse` refuses what TOML 1.0 forbids: among others a table declared twice (`[a]` …
`[a]`; a new `[[x]]` element may have its own `[x.y]` again), a carriage return that is
not part of a CRLF line end, an escape TOML does not define (`\x41`), and a `\u`/`\U`
that is not a Unicode scalar value. A literal that is not a number (`threads = abc`) is a
`TomlException`.

- **`group_tables` only affects the root's direct children.** With the default
  `group_tables = true`, a root-level `TABLE` value gets a bracketed `[section]` header
  on output; every deeper table, every array, and every inline table is written inline
  (`{ ... }`/`[ ... ]`) regardless, and an array of tables as an inline array of inline
  tables. Both forms are valid, re-parseable TOML. `stringify_pretty` writes the full
  document layout, `[[array-of-tables]]` included.


---

## Example Demonstrator

A complete, runnable demonstrator program is available in [`doc/lang/demo/encoding_toml/`](../demo/encoding_toml/):
- [`main.kq`](../demo/encoding_toml/src/main.kq)
- [`README.md`](../demo/encoding_toml/README.md)

---

Continue to [`encoding.xml`](67-encoding.xml.md).
