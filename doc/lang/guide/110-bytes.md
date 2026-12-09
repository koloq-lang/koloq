# 110. `bytes`

`array<uint8, 0>` is Koloq's byte type, and [`stdext`](49-stdext.md) already
covers the generic array operations. `bytes` adds what real binary work needs: a
mutable **`Buffer`** (FIFO), sub-sequence operations (`index_of` of a slice,
`split`, `join`, `replace`, `trim`), and the **bytes ↔ `string`** bridge in
*latin-1*. UTF-8 stays in [`text`](58-text.md).

```koloq
import bytes
```

## 110.1 Comparison & Search

```koloq no-check
bytes.equal(a: array<uint8,0>, b: array<uint8,0>) -> bool
bytes.compare(a, b) -> enum root.Ordering          // lexicographic, unsigned bytes

bytes.index_of(haystack, needle) -> int32            // -1 if absent, 0 if needle is empty
bytes.last_index_of(haystack, needle) -> int32
bytes.contains(haystack, needle) -> bool
bytes.count(haystack, needle) -> int32               // non-overlapping
bytes.starts_with(data, prefix) -> bool
bytes.ends_with(data, suffix) -> bool
```

## 110.2 Transformation

```koloq no-check
bytes.split(data, sep) -> Splitter                   // forward iterator (see below)
bytes.join(parts: array<array<uint8,0>,0>, sep) -> array<uint8, 0>
bytes.replace(data, old_bytes, new_bytes) -> array<uint8, 0>   // all occurrences
bytes.repeat(data, n) -> array<uint8, 0>
bytes.concat(a, b) -> array<uint8, 0>
bytes.trim(data, cutset) -> array<uint8, 0>          // strips leading AND trailing bytes in cutset
bytes.trim_start(data, cutset) -> array<uint8, 0>
bytes.trim_end(data, cutset) -> array<uint8, 0>
```

`split` returns an **iterator**, not a list of slices:

```koloq
var header : array<uint8, 0> = bytes.from_latin1("Host: example.org\r\nAccept: */*")
var sp : bytes.Splitter = bytes.split(header, bytes.from_latin1("\r\n"))
while sp.has_next() {
    var line : array<uint8, 0> = sp.next()
    io.println(bytes.to_latin1(line))      // Host: example.org, then Accept: */*
}
```

## 110.3 String Bridge (latin-1)

```koloq no-check
bytes.to_latin1(data: array<uint8,0>) -> string      // each byte -> one code point 0..255
bytes.from_latin1(s: string) -> array<uint8, 0>      // each code point -> one byte (above 255: 255)
```

For UTF-8, use `text`'s `array<uint8>.from_utf8()` / `string.encode_utf8()` instead.

## 110.4 `Buffer`

A growable byte buffer with FIFO semantics — writes append at the tail, reads
consume from the head. It **is** an `io.stream.Writer`, so `io.stream.copy` can
drain a reader straight into it. Not repositionable (`clear()` is the only way
back — mirrors Go `bytes.Buffer`, not a seekable `io.BytesIO`).

```koloq no-check
bytes.Buffer()  /  bytes.Buffer.with_capacity(hint: int32)
bytes.Buffer.from_bytes(initial: array<uint8,0>)  /  bytes.Buffer.from_latin1(s: string)

// write
fn write_byte(b: uint8) var / write_bytes(chunk: array<uint8,0>) var / write_latin1(s: string) var
override fn write(data: string) var -> int32   // io.stream.Writer entry point (latin-1)

// read (FIFO cursor)
fn read(max: int32) var -> array<uint8,0> / read_byte() var -> int32   // -1 at end
fn read_all() var -> array<uint8,0>
fn peek(max: int32) -> array<uint8,0>          // does not consume
fn skip(n: int32) var -> int32

// state
fn len() -> int32                              // unread bytes
fn is_empty() -> bool / bytes() -> array<uint8,0> / to_latin1() -> string
fn clear() var

fn reader() -> io.stream.Reader                // snapshot Reader over the current unread bytes
```

```koloq
import io.stream

var path_bytes : array<uint8, 0> = bytes.from_latin1("/index.html")
var rest : io.stream.Reader = bytes.Buffer.from_latin1(" HTTP/1.1").reader()

var buf : bytes.Buffer = bytes.Buffer()
buf.write_latin1("GET ")
buf.write_bytes(path_bytes)
io.stream.copy(rest, buf)                      // Buffer is a Writer
io.println(bytes.to_latin1(buf.read_all()))    // GET /index.html HTTP/1.1
```

## 110.5 Errors

None. Out-of-range access returns a neutral value (`read` → empty, `read_byte` →
`-1`); latin-1 conversion silently turns a code point above 255 into the byte 255
(consistent with `stdext`'s `string.bytes()`).

## 110.6 Limitations

- `Buffer` is FIFO-only, not seekable; `Buffer.reader()` is a **snapshot** —
  later writes to the buffer are not seen by an already-created reader.
- latin-1 only for the string bridge — this is the raw byte layer, not a codec.


---

## Example Demonstrator

A complete, runnable demonstrator program is available in [`doc/lang/demo/bytes/`](../demo/bytes/):
- [`main.kq`](../demo/bytes/src/main.kq)
- [`README.md`](../demo/bytes/README.md)

---

Continue to [`func`](111-func.md).
