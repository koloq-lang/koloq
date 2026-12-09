# Appendix D — Format Specifiers

Formatted strings use `{expression:spec}` placeholders. This appendix documents the
specifier syntax and the available presentation codes, as exercised by the language's
formatted-string tests.

## D.1 Specifier Syntax

A format specifier follows the colon inside a placeholder:

```
{ value : [fill][align][sign][#][0][width][grouping][.precision][type] }
```

All components are optional. The general shape mirrors common formatting conventions.

| Component | Meaning |
|-----------|---------|
| `fill` | A fill character used with alignment (e.g. `.` in `.^10`) |
| `align` | `<` left, `>` right, `^` center |
| `sign` | `+` always show sign, ` ` (space) leading space for positives |
| `#` | Alternate form (e.g. `0x` prefix for hex) |
| `0` | Zero-padding |
| `width` | Minimum field width |
| `grouping` | `,` comma or `_` underscore digit grouping |
| `.precision` | Precision (decimals for floats, max length for strings) |
| `type` | Presentation type code (see below) |

## D.2 Presentation Type Codes

| Code | Applies to | Meaning |
|------|-----------|---------|
| `d` | integers, pointers | Decimal |
| `b` | integers, pointers | Binary, with the prefix `0b` |
| `B` | integers, pointers | Binary, with the prefix `0B` |
| `o` | integers, pointers | Octal |
| `x` | integers, pointers | Hexadecimal (lowercase) |
| `X` | integers, pointers | Hexadecimal (uppercase) |
| `f` | floats, integers | Fixed-point |
| `e` | floats, integers | Exponent (lowercase) |
| `E` | floats, integers | Exponent (uppercase) |
| `g` | floats, integers | General (lowercase) |
| `G` | floats, integers | General (uppercase) |
| `%` | floats, integers | Percentage |
| `s` | strings, characters, booleans | String |
| `c` | integers, characters | Character (from code point) |
| `r` | any | The value as it is written without a specifier |
| `t` | any | The value as it is written without a specifier |
| `p` | pointer/int | Pointer/address |
| `z` | integers | Binary size (`2 KiB`) |
| `Z` | integers | Decimal size (`2 KB`) |

A code that does not apply to the value is a compile-time error (`Format specifier 'x' does
not apply to a value of type 'float64'`): a float under an integer code is
refused, as in Python, Kotlin, C# and Go -- its whole part is `{cast<int64>(f):d}` --, and an
integer under a float code is converted (`{7:.2f}` is `7.00`). An enum takes the integer
codes; a value of a generic's type parameter is checked by its instances.

Without a code, a value is written as its type says: a number as a number, and a value
written as text -- a string, a character, an object through its `operator string` -- as a
string, even when its text looks like a number: `{"5.00":>8}` is `    5.00`, as `{"5.00":>8s}`
is.

A specifier that does not read this way is a compile-time error (`KQC-E210`). A negative
integer is written with its sign in every base: `{-1:x}` is `-1`.

## D.3 Examples

### Integers

```koloq
var i2 : int32 = 255

"decimal {i2:d}"          // 255
"binary {i2:b}"           // 0b11111111
"binary upper {i2:B}"     // 0B11111111
"octal {i2:o}"            // 377
"hex lower {i2:x}"        // ff
"hex upper {i2:X}"        // FF
"hex alternate {i2:#x}"   // 0xff
"zero padded {i2:08d}"    // 00000255
```

### Alignment and fill

```koloq
var name : string = "Koloq"

"left aligned '{name:<10s}'"     // 'Koloq     '
"right aligned '{name:>10s}'"    // '     Koloq'
"center aligned '{name:^10s}'"   // '  Koloq   '
"fill aligned '{name:.^10s}'"    // '..Koloq...'
```

### Sign

```koloq
var i1 : int8 = 15
"signed plus {i1:+d}"    // +15
"signed space {i1: d}"   //  15
```

### Floats

```koloq
var pi : float32 = 3.14
var ratio : float32 = 0.1234

"float fixed {pi:.2f}"       // 3.14
"float exponent {pi:.2e}"    // 3.14e+00
"float general {pi:.3g}"     // 3.14
"percentage {ratio:.2%}"     // 12.34%
```

### Grouping & precision

```koloq
var i3 : int32 = 1234567
"comma grouping {i3:,d}"        // 1,234,567
"underscore grouping {i3:_d}"   // 1_234_567
"string precision {name:.3s}"   // Nex (the first 3 characters)
```

### Special

```koloq
var code : int32 = 65
var ptr : int64 = 4660
var size_bin : int64 = 2048
var size_dec : int64 = 2000

"char {code:c}"              // A
"repr {name:r}"              // Koloq
"type {i1:t}"                // 15
"pointer {ptr:p}"            // 0x0000000000001234
"binary size {size_bin:z}"   // 2 KiB
"decimal size {size_dec:Z}"  // 2 KB
```

## D.4 Escaping Braces

To produce literal braces, double them: `{{` → `{`, `}}` → `}`.

```koloq
"{{a}} == {{b}}"     // -> "{a} == {b}"
```

## D.5 Raw Strings

A raw string (prefix `r`) disables interpolation and specifiers entirely:

```koloq
r"This is a raw string {pi}"   // {pi} kept literally
```

See [Formatted Strings](22-formatted-strings.md) for the full discussion.
