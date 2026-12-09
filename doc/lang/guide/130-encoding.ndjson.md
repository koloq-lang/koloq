# 130. `encoding.ndjson`

`encoding.ndjson` reads and writes **newline-delimited JSON**: one JSON value per line,
the form of a log, an export, or a stream of events (a model served by Ollama answers
this way). Extends `encoding`.

```koloq
import encoding.ndjson
```

Pure Koloq over [`encoding.json`](65-encoding.json.md) and
[`io.lines.LineReader`](68-io.md#lines-iolines) — no natives.

## 130.1 Reading

```koloq no-check
encoding.ndjson.values(reader: io.stream.Reader) -> iterator<encoding.json.JsonValue>
encoding.ndjson.parse(text: string) -> array<encoding.json.JsonValue>
encoding.ndjson.parse_line(line: string) -> encoding.json.JsonValue
```

`values` gives the values one by one **as the lines arrive**: the reader is read only as
far as the next line end, so a stream that is still being written (a process's output,
an HTTP body) yields each value as soon as its line is complete. Blank lines are
skipped. `parse` does the same for a whole text; `parse_line` reads one line (a blank one
throws `NdjsonException`).

```koloq
import io
import process
import encoding.ndjson

// a process writing NDJSON
var cmd : process.Command = process.Command.shell("printf '{{\"event\":\"start\"}}\\n{{\"event\":\"stop\"}}\\n'")
var child : process.Child = cmd.stdout(process.Stdio.PIPE).start()
for var v in encoding.ndjson.values(child.stdout()) {
    io.println(v.get("event").as_string())
}
_ = child.wait()
```

## 130.2 Writing

```koloq no-check
encoding.ndjson.stringify(value: encoding.json.JsonValue) -> string          // one line, ending with "\n"
encoding.ndjson.write(writer: io.stream.Writer, value: encoding.json.JsonValue)
```

The JSON of a value never holds a raw line end (line ends inside strings are escaped),
so one value is always one line. `write` does not flush the writer: flush it yourself
when a reader at the other end is waiting for the line.

## 130.3 Errors

A line that is not a JSON value throws `NdjsonException`, whose message names the line
(1-based, blank lines counted) and what [`encoding.json`](65-encoding.json.md) found
wrong: `line 3: ':' expected at line 1, column 9`. `values` gives the values before the
bad line, then throws at it.

```koloq
try {
    for var v in encoding.ndjson.parse("{{\"a\": 1}}\n{{\"a\" 2}}\n") {
        io.print(encoding.ndjson.stringify(v))
    }
} catch (e : encoding.ndjson.NdjsonException) {
    io.eprintln(e.to_string())   // line 2: ':' expected at line 1, column 6
}
```

---

Continue to [`encoding.jsonrpc`](131-encoding.jsonrpc.md).
