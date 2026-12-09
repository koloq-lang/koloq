# 50. `convert` — Type Conversion Utilities

`convert` complements the language's built-in `cast<T>` operator (see
[Conversions](08-conversions.md)) with **text ↔ value** conversions that `cast` does not
cover: parsing with an explicit radix (hex/binary/octal), boolean parsing, and radix
formatting. Any input that cannot be converted raises `ConvertException`, never a silent
default or a language-level cast failure.

```koloq
import convert
```

## 50.1 Parsing: String → Value

All methods below are extensions on `string` (see [Extensions](36-extensions.md)):

| Method | Returns | Notes |
|---|---|---|
| `parse_int8`/`16`/`32`/`64` | signed integer | Base 10; throws on overflow of the target width |
| `parse_uint8`/`16`/`32`/`64` | unsigned integer | Base 10; throws on overflow of the target width |
| `parse_float32`/`64` | float | |
| `parse_bool` | `bool` | Accepts `"true"`/`"false"`, case-insensitive |
| `parse_int_radix(radix: int32)` | `int64` | Any radix 2–36; accepts the `0x`/`0b`/`0o` prefix that matches the radix (never detected from it) |

```koloq
var s : string = "42"
io.println("i32={s.parse_int32()}")

var neg : string = "-9000000000"
io.println("i64={neg.parse_int64()}")

var hex : string = "0xFF"
io.println("radix_hex={hex.parse_int_radix(16)}")   // 255

var flag : string = "TRUE"
io.println("bool={flag.parse_bool()}")               // true
```

Every parse method throws `ConvertException` — a plain `Exception` subclass — on
malformed input, an out-of-range value for the target width, or (for
`parse_int_radix`) a radix outside `[2, 36]`:

```koloq
try {
    var n : int32 = "abc".parse_int32()
} catch (e: convert.ConvertException) {
    io.println("invalid input")
}

try {
    var n : int8 = "999".parse_int8()   // parses fine as an int, but overflows int8
} catch (e: convert.ConvertException) {
    io.println("out of range")
}
```

## 50.2 Formatting: Value → String

Extensions on every integer type (`isfrom int`, so this one generic extension covers
`int8` through `uint64`):

| Method | Description |
|---|---|
| `to_hex() -> string` | Hexadecimal, no `0x` prefix |
| `to_bin() -> string` | Binary, no `0b` prefix |
| `to_oct() -> string` | Octal, no `0o` prefix |
| `to_radix(radix: int32) -> string` | Arbitrary radix 2–36; throws `ConvertException` outside that range |

```koloq
var n : int32 = 255
io.println("hex={n.to_hex()}")        // "ff"
io.println("radix36={n.to_radix(36)}") // "73"

var neg : int64 = -255
io.println("neg_hex={neg.to_hex()}")   // "-ff": a negative value is written with a minus sign
```

## 50.3 Limitations

- **`to_hex`/`to_bin`/`to_oct` never include a prefix.** There is no `prefix: bool`
  parameter: you always get the bare digits and must prepend `"0x"`/`"0b"`/`"0o"`
  yourself if you want it.

---

## Example Demonstrator

A complete, runnable demonstrator program is available in [`doc/lang/demo/convert/`](../demo/convert/):
- [`main.kq`](../demo/convert/src/main.kq)
- [`README.md`](../demo/convert/README.md)

---

This closes Part XII. Continue to Part XIII, [`math`](51-math.md).
