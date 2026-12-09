# 22. Formatted Strings

Koloq strings support **interpolation**: a string literal may contain
`{expression}` placeholders that are evaluated and formatted into the result. Optional
**format specifiers** control how each value is rendered.

## 22.1 Basic Interpolation

Any in-scope expression can be embedded in braces.

```koloq
const pi : float32 = 3.14
const message : string = "pi = {pi}"

var i1 : int8 = 15
var s2 : string = "Formatted with {i1} and {pi}"
```

Interpolation works with variables, constants, arithmetic, and function calls:

```koloq
fn add(a : int32, b : int32) -> int32 {
    return a + b
}

var s6 : string = "2 + 2 = {2+2}"
var s7 : string = "2 + 2 = {add(2,2)}"
```

What is written is a value with a text of its own: a number, a string, a character, a
boolean, an enum (its name; `cast<int32>(c)` gives its number), what a pointer points to, the value a variant holds. A
`float32` is written by the shortest text that reads back as the same value (`0.1`). An
object writes what its class's `operator string` returns
([section 34.9](34-operator-overloading.md#349-the-text-of-an-object-operator-string)). A
struct, a tuple, an array and a map write their parts, strings quoted inside them:

```koloq
struct Spot { x : int32, label : string }

val spot : struct Spot = { x: 3, label: "top" }
io.println("{spot}")                 // Spot { x: 3, label: "top" }
val pair : tuple<int32, bool> = (1, true)
val list : array<int32> = [1, 2]
io.println("{pair} {list}")          // (1, true) [1, 2]
```

A function value, and a composite holding one or an object without `operator string`,
have no text: it is a compile-time error, which names the part (spec
5.11).

Inside functions:

```koloq
fn do_text(s : string) -> string {
    var local_s : string = "{s} is a string"
    return local_s
}
```

## 22.2 Raw Strings

A string prefixed with `r` is taken as written: no interpolation (braces are kept
literally) and no escape sequence (a backslash is an ordinary character).

```koloq
var s4 : string = r"This is a raw string {pi}"   // {pi} stays literal
var re : string = r"\d+\.\d+"                    // the regex \d+\.\d+
```

A backslash still keeps a quote after it from ending the string, and both are kept, as in
Python: `r"a\"b"` is `a\"b`.

## 22.3 Escaping Braces

To include literal braces in a non-raw string, double them. This holds for every
string, with or without a placeholder:

```koloq
var s5 : string = "{{a}} == {{b}}"   // -> "{a} == {b}"
var s6 : string = "{{"               // -> "{"   (one character)
var s7 : string = "x }} y"           // -> "x } y"
var s8 : string = "{{{pi}}}"         // -> "{3.14}"
```

An opening brace written alone opens a placeholder: `"{"` is an unterminated string.
A closing brace alone, `"}"`, is that character.

## 22.4 Format Specifiers

A placeholder may include a format specifier after a colon: `{value:spec}`. The
specifier grammar mirrors common formatting conventions (alignment, sign, width,
precision, and a type/presentation code).

The specifier starts at the first colon outside parentheses -- except the colon
of the floor division operator `/:`, which belongs to the expression:
`"{a /: b}"` prints `a /: b`, and `"{a /: b:>4}"` formats it on four columns.

### Integer presentations

```koloq
var i2 : int32 = 255
var fmt_decimal : string = "decimal {i2:d}"          // decimal 255
var fmt_binary : string = "binary {i2:b}"             // binary 0b11111111
var fmt_octal : string = "octal {i2:o}"               // octal 377
var fmt_hex_lower : string = "hex lower {i2:x}"       // hex lower ff
var fmt_hex_upper : string = "hex upper {i2:X}"       // hex upper FF
var fmt_hex_alt : string = "hex alternate {i2:#x}"    // hex alternate 0xff
var fmt_zero_pad : string = "zero padded {i2:08d}"    // zero padded 00000255
```

### Alignment and fill

```koloq
var name : string = "Koloq"
var fmt_left : string = "left aligned '{name:<10s}'"
var fmt_right : string = "right aligned '{name:>10s}'"
var fmt_center : string = "center aligned '{name:^10s}'"
var fmt_fill : string = "fill aligned '{name:.^10s}'"
```

### Sign control

```koloq
var fmt_sign_plus : string = "signed plus {i1:+d}"
var fmt_sign_space : string = "signed space {i1: d}"
```

### Float presentations

```koloq
var ratio : float32 = 0.1234
var fmt_float_fixed : string = "float fixed {pi:.2f}"
var fmt_float_exp : string = "float exponent {pi:.2e}"
var fmt_float_general : string = "float general {pi:.3g}"
var fmt_percentage : string = "percentage {ratio:.2%}"     // percentage 12.34%
```

### Grouping and precision

```koloq
var i3 : int32 = 1234567
var fmt_group_comma : string = "comma grouping {i3:,d}"           // 1,234,567
var fmt_group_underscore : string = "underscore grouping {i3:_d}" // 1_234_567
var fmt_precision_string : string = "string precision {name:.3s}"
```

### Special presentation codes

```koloq
var code : int32 = 65
var ptr : int64 = 4660
var size_bin : int64 = 2048
var size_dec : int64 = 2000
var fmt_char : string = "char {code:c}"                       // char A
var fmt_repr : string = "repr {name:r}"                       // repr Koloq (as written)
var fmt_type : string = "type {i1:t}"                         // type 15 (as written)
var fmt_pointer : string = "pointer {ptr:p}"                  // pointer 0x0000000000001234
var fmt_size_binary : string = "binary size {size_bin:z}"     // binary size 2 KiB
var fmt_size_decimal : string = "decimal size {size_dec:Z}"   // decimal size 2 KB
```

A slice may be written inside a tag: its `:` is not the one that starts the format.

```koloq
var values : array<int32> = [1, 2, 3]
var head : string = "first two: {values[0:2].len()} of {values.len()}"
```

## 22.5 Slicing a Formatted String

A formatted string literal can be sliced like any string:

```koloq
var s3 : string = "Sliced formatted {pi}"[0:10]
```

## 22.6 Interpolation in Function Arguments

Formatted strings can be passed directly to functions:

```koloq
import io

fn show(s : string) {
    io.println(s)
}

fn main() {
    show("2 + 2 = {2+2}")
    show("2 + 2 = {add(2,2)}")
}
```

See [Appendix D](appendix-d-format-specifiers.md) for the full specifier reference table.
