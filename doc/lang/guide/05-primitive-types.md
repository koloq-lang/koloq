# 5. Primitive Types

Koloq provides a set of built-in primitive types for integers, floating-point
numbers, booleans, characters, and strings.

## 5.1 Integer Types

| Type | Size | Signed | Range (approx.) |
|------|------|--------|------------------|
| `int8` | 8-bit | yes | -128 .. 127 |
| `int16` | 16-bit | yes | -32,768 .. 32,767 |
| `int32` | 32-bit | yes | ~ ±2.1×10⁹ |
| `int64` | 64-bit | yes | ~ ±9.2×10¹⁸ |
| `uint8` | 8-bit | no | 0 .. 255 |
| `uint16` | 16-bit | no | 0 .. 65,535 |
| `uint32` | 32-bit | no | 0 .. ~4.3×10⁹ |
| `uint64` | 64-bit | no | 0 .. ~1.8×10¹⁹ |

```koloq
var x1 : int8 = 0
var x4 : int64 = 6
var x5 : uint8 = 1
var x8 : uint64 = 7
```

## 5.2 Floating-Point Types

| Type | Size | Description |
|------|------|-------------|
| `float32` | 32-bit | Single precision |
| `float64` | 64-bit | Double precision |

```koloq
var e : float32 = 2.9
var f : float64 = 10.67
```

Dividing two integers with `/` gives an integer, truncated toward zero as in C
(`7 / 2` is `3`, `-7 / 2` is `-3`); with a float on either side, `/` divides as floats
(`7.0 / 2` is `3.5`). The floor division `/:` rounds toward negative infinity instead.
See [Arithmetic & Bitwise Operators](19-arithmetic-bitwise-operators.md) for the full
rules, including `%`.

## 5.3 Boolean Type

`bool` holds `true` or `false`.

```koloq
const t_true : bool = true
const t_false : bool = false
```

## 5.4 Character Type

`char` holds a single Unicode character. Character literals use single quotes and support
escape sequences and Unicode code points.

```koloq
const ch1 : char = 'a'
const ch2 : char = cast<char>(65)    // 'A'
var special_ch2 : char = '\u0x2603'  // ☃ (U+2603; '\u2603' would be decimal)
var special_ch3 : char = '€'
```

## 5.5 String Type

`string` holds a UTF-8 text value. String literals use double quotes.

```koloq
const s1 : string = "hello"
const s2 : string = "world"
const s3 : string = s1 + " " + s2     // "hello world"
```

### Sized Strings

`string<N>` declares a string with a fixed capacity `N`.

```koloq
const const_l : string<20> = "Hello World !"
const s21 : string<50> = "Hello"
```

`N` counts characters. A constant longer than `N` is refused at compile time; a longer
value given at run time raises `OutOfBoundException`
([KQC-E236](appendix-i-error-codes.md#kqc-e236--string-constant-too-long) for the
constant).

### String Operations

Strings support concatenation (`+`), repetition (`*`), indexing, and slicing:

```koloq
var welcome : string = "Hello" * 3   // repetition
var welcome2 : string = 4 * "Hello"  // repetition (commutative)
const first : string = "Hello"[0:2]  // slice -> "He"
const tail : string = "Hello"[2:]    // slice -> "llo"
```

Strings also support interpolation (formatted strings) — see [Formatted
Strings](22-formatted-strings.md).

## 5.6 Default (Zero) Values

A `var` declared without an initializer is zero-initialized: numeric types to `0`/`0.0`,
`bool` to `false`, `string` to the empty string, and `char` to the null character.
