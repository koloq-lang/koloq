# 63. `encoding.csv`

`encoding.csv` reads and writes CSV per RFC 4180, with a configurable `Dialect`.

```koloq
import encoding.csv
```

## 63.1 Quick Path: `parse`/`format` on Plain Strings

```koloq
fn header_dialect() -> struct encoding.csv.Dialect {
    var dialect : struct encoding.csv.Dialect = encoding.csv.default_dialect()
    dialect.has_header = true
    return dialect
}

var csv_text : string = "name,age\nada,36\nalan,41\n"
var d : struct encoding.csv.Dialect = header_dialect()

var rows : array<encoding.csv.Record> = encoding.csv.parse(csv_text, d)
for var rec in rows {
    io.println(rec.get("name"))    // name, ada, alan
}

var out : string = encoding.csv.format(rows, d)   // the same three lines
```

`parse` keeps the header row as `rows[0]` (its `get("name")` is `"name"`), so `format`
writes it back first; the data rows start at index 1.

`default_dialect()` returns comma-delimited, double-quoted, no header, no trimming.
`Dialect` fields: `delimiter`, `quote` (both `string`, one character — see §63.4), plus
`has_header: bool` and `trim: bool`.

## 63.2 `Record`

A parsed row, with column-name access when the dialect has a header:

| Method | Description |
|---|---|
| `get(column: string) -> string` | Value at `column`; throws `CsvException` if `has_header` is `false` or the column doesn't exist |
| `has_column(column: string) -> bool` | |
| `fields() -> array<string>` | The raw row, positionally |

## 63.3 Streaming: `Reader`/`Writer`

`Reader`/`Writer` work over `io.stream.Reader`/`Writer` (see
[`io`](68-io.md#682-streaming-io-iostream)): the `Reader` reads its whole input at `open`, then
gives the rows one at a time; the `Writer` writes each row as it comes:

```koloq
import io.stream
import bytes

var source : io.stream.Reader = bytes.Buffer.from_latin1("name,age\nada,36\n").reader()
var r : encoding.csv.Reader = encoding.csv.Reader.open(source, d)
for var rec in r.records() {
    io.println(rec.get("name"))    // ada: records() consumes the header
}
// or, without headers: for var row in r.rows() { ... }  // array<string>
```

| Method | Description |
|---|---|
| `Reader.open(input: io.stream.Reader, dialect) -> Reader` | |
| `read() -> array<string>` | One raw row; throws `OutOfBoundException` at the end of the input |
| `rows() -> iterator<array<string>>` | Lazy, all rows |
| `records() -> iterator<Record>` | Lazy, all rows as `Record`; throws `CsvException` if the dialect has no header |
| `columns() -> array<string>` | The header row; throws `CsvException` if the dialect has no header or the input is empty |
| `Writer.open(output: io.stream.Writer, dialect) -> Writer` | |
| `write(fields: array<string>)` | Write one row, quoting as needed |
| `flush()` | |

An unterminated quoted field raises `CsvException` with its line number; an unknown
column in `Record.get` raises `CsvException` too (line 0). Text after a closing quote is
dropped, not refused (`"1"x` reads as `1`).

## 63.4 Limitations

- **`Dialect.delimiter`/`Dialect.quote` are `string` (one character), not `char`.**
- **`parse` returns `array<Record>` and `format` takes `array<Record>`**, not a raw
  array of rows. Use `Record.fields()` for positional access to a row's raw values.


---

## Example Demonstrator

A complete, runnable demonstrator program is available in [`doc/lang/demo/encoding_csv/`](../demo/encoding_csv/):
- [`main.kq`](../demo/encoding_csv/src/main.kq)
- [`README.md`](../demo/encoding_csv/README.md)

---

Continue to [`encoding.ini`](64-encoding.ini.md).
