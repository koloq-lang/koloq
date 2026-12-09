# 58. `text`

`text` adds efficient string construction (`StringBuilder`), a few advanced,
Unicode-aware `string` extensions, and paragraph layout (`wrap` / `fill` /
`dedent` / `indent` / `shorten`) on top of [`stdext`](49-stdext.md)'s basics
(`.len()`, `.trim()`, `.upper()`, ...).

```koloq
import text
```

## 58.1 `StringBuilder`

Concatenating strings with `+` in a loop reallocates the whole buffer at every step
(quadratic cost). `StringBuilder` hands each part to the runtime as it arrives and
joins them in a single pass on `to_string()` — the same idea as Go's `strings.Builder`,
Rust's `String::push_str`, or Java's `StringBuilder`. `append*` is O(1); building an
N-character string this way is O(N) overall instead of O(N²). `to_string()` is
non-destructive: the builder can keep growing and be materialized again.

```koloq
var sb : text.StringBuilder = text.StringBuilder()
sb.append("Hello")
sb.append_char(',')
sb.append_line(" World")   // appends the string, then "\n"
sb.append_line()           // appends just "\n"
io.println("len={sb.len()}")
io.println(sb.to_string())
```

| Method | Description |
|---|---|
| `append(s: string)` | Append `s` |
| `append_char(c: char)` | Append a single character |
| `append_line(s: string)` | Append `s` then a newline |
| `append_line()` | Append just a newline |
| `len() -> int32` | Accumulated length, in Unicode characters |
| `clear()` | Empty the buffer |
| `to_string() -> string` | Materialize the accumulated content |

A `StringBuilder` is `Printable`: `"{x}"` and `cast<string>(x)` write the text built so far, as
`to_string()` does, and a generic `<T isfrom Printable>` takes it
([138.12](138-interfaces.md#13812-the-interfaces-of-the-kernel)).

## 58.2 String Extensions

| Method | Description |
|---|---|
| `byte_len() -> int32` | Length in **bytes** of the UTF-8 encoding |
| `rune_len() -> int32` | Length in **Unicode code points** (equivalent to `stdext`'s `len()`, offered here under byte/rune terminology) |
| `title_case() -> string` | Capitalizes the first letter of each word |
| `capitalize() -> string` | Capitalizes only the first letter of the whole string |
| `swap_case() -> string` | Swaps upper ↔ lower case of every letter |
| `encode_utf8() -> array<uint8>` | The string's UTF-8 byte sequence (a real codec, unlike `stdext`'s ASCII-only `bytes()`) |

```koloq
var s : string = "héllo world"
io.println("bytes={s.byte_len()} runes={s.rune_len()}")   // bytes differ from runes on non-ASCII text
io.println(s.title_case())      // "Héllo World"
io.println(s.capitalize())      // "Héllo world"
var m : string = "MiXeD"
io.println(m.swap_case())       // "mIxEd"
```

## 58.3 Paragraph Layout

`string` extensions in the spirit of Python's `textwrap` — greedy word wrapping
and block re-indentation. Wrapping and `shorten` collapse every run of
whitespace (newlines included) to a single space before measuring.

| Method | Description |
|---|---|
| `wrap(width: int32) -> array<string>` | Greedily break the text into lines of at most `width` code points, splitting only at whitespace. A word longer than `width` gets its own over-length line. |
| `fill(width: int32) -> string` | Like `wrap`, but returns the lines joined by `'\n'`. |
| `dedent() -> string` | Remove the longest run of leading whitespace common to every non-blank line. Blank lines are ignored for the common prefix and normalized to empty. |
| `indent(prefix: string) -> string` | Prepend `prefix` to every non-blank line. |
| `shorten(width: int32, placeholder: string = "...") -> string` | Collapse whitespace; if the result exceeds `width`, truncate at a word boundary and append `placeholder` so the whole fits in `width` when possible. |

```koloq
var para : string = "The quick brown fox jumps over the lazy dog"
for var line in para.wrap(20) {
    io.println(line)
}
// The quick brown fox
// jumps over the lazy
// dog

io.println(para.shorten(25))        // "The quick brown fox ..."

var block : string = "    a\n      b\n    c"
io.println(block.dedent())          // "a\n  b\nc"
var two : string = "x\ny"
io.println(two.indent("> "))        // "> x\n> y"
```

## 58.4 Byte → String Extensions (`array<uint8>`)

| Method | Description |
|---|---|
| `from_utf8() -> string` | Decode a UTF-8 byte sequence into a string; throws `TextException` if the bytes are not well-formed UTF-8 |
| `is_valid_utf8() -> bool` | Whether `from_utf8()` would succeed |

```koloq
var s : string = "café €"
var b : array<uint8, 0> = s.encode_utf8()   // 9 bytes (é = 2, € = 3)
var back : string = b.from_utf8()           // "café €"
var bad : array<uint8, 0> = [195, 40]
io.println("{bad.is_valid_utf8()}")         // false
```

`TextException` (extends `Exception`, see [`root`](48-root.md)) signals text
processing errors such as an invalid UTF-8 byte sequence — it is what `from_utf8()`
raises.


---

## Example Demonstrator

A complete, runnable demonstrator program is available in [`doc/lang/demo/text/`](../demo/text/):
- [`main.kq`](../demo/text/src/main.kq)
- [`README.md`](../demo/text/README.md)

---

Continue to [`regex`](59-regex.md).
