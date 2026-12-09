# 7. Literals

This chapter describes the literal forms recognized by the Koloq lexer.

## 7.1 Integer Literals

Integer literals may be written in decimal, binary (`0b`), octal (`0o`), or hexadecimal (`0x`).

```koloq
var dec : int32 = 1234567
var bin : int8 = 0b1100  // 12
var hex : uint8 = 0xFF   // 255
```

A literal's value must fit the type it is given: `var n : int8 = 300` and
`var m : int64 = 18446744073709551615` are refused at compile time.

A `_` between two digits groups them and counts for nothing, in any base and in a float:

```koloq
val million : int64 = 1_000_000
val mask : uint32 = 0xFF_FF_00_00
val bits : uint8 = 0b1010_0101
```

Anywhere else -- at the start or the end of the digits, doubled, beside the point or a prefix
(`1__0`, `0x_FF`, `1_.5`) -- it is refused (`KQC-E009`).

Bitwise examples:

```koloq
const b1 : int8 = 0b1100 & 0b1010  // 0b1000 = 8
const b2 : int8 = 0b1100 | 0b1010  // 0b1110 = 14
const b3 : int8 = 0b1100 ^ 0b1010  // 0b0110 = 6
```

## 7.2 Floating-Point Literals

Floating-point literals contain a decimal point, an exponent, or both. The exponent is `e`
or `E`, an optional sign and digits; a literal with an exponent is a float even without a
point (`1e9` is a `float64`).

```koloq
const pi : float32 = 3.14
var radius : float32 = 5.0
const f : float64 = 10.67
val small : float64 = 1.5e-3      // 0.0015
val avogadro : float64 = 6.02E23
val billion : float64 = 1e9       // 1000000000.0
```

## 7.3 Boolean Literals

```koloq
const t : bool = true
const f : bool = false
```

## 7.4 Character Literals

Character literals use single quotes. They support escape sequences, Unicode escapes
and direct Unicode characters. After `\u`, the code point is written as an integer
literal: decimal by default, or hexadecimal with `0x`.

```koloq
const ch1 : char = 'a'
var special_ch2 : char = '\u0x2603'  // ☃ (snowman), U+2603
var special_ch4 : char = '\u9731'    // ☃ too: 9731 is 0x2603
var special_ch3 : char = '€'
var nul : char = '\0'               // the null character
```

`'\u2603'` is the character of code point 2603 in **decimal**, U+0A2B (ਫ), not the
snowman.

The escapes, the same in a character and in a string:

| Escape | Character |
|---|---|
| `\n` `\r` `\t` | line feed, carriage return, tab |
| `\\` `\'` `\"` | backslash, single quote, double quote |
| `\0` | the null character (code 0) |
| `\a` `\b` `\f` `\v` | bell (7), backspace (8), form feed (12), vertical tab (11) |
| `\e` | escape (27), the start of a terminal sequence: `"\e[1m"` |
| `\xHH` | the character of code `HH`, two hexadecimal digits, from `\x00` to `\x7f` |
| `\u<number>` | the character of a code point, decimal or `0x` hexadecimal |

`\xHH` stops at `\x7f`: a string holds text, not bytes, so `\x80` is refused
(`KQC-E006`); write the character, or `\u0x80` for its code point. The number after
`\u` takes every digit that follows it: `"\u0x41BC"` is U+41BC, not `A` then `BC`.

A character literal holds exactly one character: `''` is refused (`KQC-E007`).

## 7.5 String Literals

String literals use double quotes. A string may span lines, raw or not: the line break and
the spaces at the start of the next line are part of it.

```koloq
const s1 : string = "hello"
const s2 : string = "Hello" + " " + "World"
var bold : string = "\e[1m" + s1 + "\e[0m"   // the escapes of 7.4
```

### Raw Strings

A string prefixed with `r` is a **raw string**: its characters are taken as written.
Interpolation placeholders are not evaluated and backslashes are ordinary characters —
handy for Windows paths and regular expressions.

```koloq
var s4 : string = r"This is a raw string {pi}"  // {pi} kept literally
var path : string = r"C:\Users\me"              // the backslashes as written
var digits : string = r"\d+"                    // the regex \d+
```

A backslash still keeps the quote after it from ending the string, and both are kept:
`r"say \"hi\""` is `say \"hi\"`. A raw string cannot end with a single backslash.

### Formatted (Interpolated) Strings

A regular string may contain `{expression}` placeholders that are evaluated and
formatted. To include literal braces, double them (`{{`, `}}`).

```koloq
var msg : string = "pi = {pi}"
var s5 : string = "{{a}} == {{b}}"     // -> "{a} == {b}"
```

Format specifiers (e.g. `{value:.2f}`) are described in [Formatted
Strings](22-formatted-strings.md) and [Appendix D](appendix-d-format-specifiers.md).

## 7.6 Array, Tuple, Map Literals

Composite literals use brackets, parentheses, and braces respectively:

```koloq
var arr : array<int8, 5> = [1, 2, 3, 4, 5]
var tpl : tuple<int8, int8> = (1, 2)
var m : map<string, int8> = { "a": 1, "b": 2 }
```

These are covered in [Arrays](09-arrays.md), [Tuples](10-tuples.md), and
[Maps](11-maps.md).

## 7.7 The `nil` Literal

`nil` is the null value for pointer and function-pointer types, and the null reference of a
class, an interface or an actor ([§31.12](31-classes.md#3112-no-object-nil-and-comparing-objects),
[§39.9](39-actor-classes.md#399-actor-references-nil-and-)); `?.` and `??` read through a
value that may be `nil` ([§20.4](20-logical-comparison-operators.md#204--and--references-that-may-be-nil)).

```koloq
var p : pointer<int8> = nil
var fp : fn(int32) -> int32 = nil
```

## 7.8 Ranges and Slices

Ranges use `a..b` (`b` excluded) or `a..=b` (`b` included) and appear in `for` loops,
`match` patterns and `in` ([20](20-logical-comparison-operators.md)). Slices use `[a:b]`,
`[:b]`, `[a:]`, or `[:]` for indexable values (arrays, strings).

```koloq
for var i in 0..10 { }           // range 0 to 9
var sub : string = "Hello"[1:3]  // slice
var copy = arr[:]                // full slice (copy)
```

See [Loops](24-loops.md), [Arrays](09-arrays.md), and
[Match](25-match.md) for details.

## 7.9 Methods on Literals

A method, a field, an index or a slice can follow a literal as it follows a variable,
anywhere an expression is written: a condition, a branch of `?:`, an operand of
`and`/`or`, a lambda's body, a formatted string's tag, an argument.

```koloq
import io

extension<myself: T is int32> {
    fn double() -> T { return myself * 2 }
}

extension<myself: T is string> {
    fn log() { io.println(myself) }
}

fn literals() {
    var n = "abc".len()                 // 3
    var up = "{"abc".upper()}!"         // ABC!
    var second = [10, 20, 30][1]        // 20
    var count = {"a": 1, "b": 2}.len()  // 2
    var name = (1, "two")[1]            // two
    var twice = 5.double()              // 10 (`double`: an extension of int32, 36)
    var i = 0
    while i < "abc".len() { i = i + 1 }
    "done".log()                              // a statement can start with one (`log`: an extension)
}
```

The literal is evaluated where the chain is, each time it runs. Two exceptions:
- a value known when the program is compiled -- a `const`, a default argument, a `match`
  pattern -- cannot call a method (`KQC-E107`), and neither can a literal in the first value
  of a variable of the module (`var n = "abc".len()` is written in a function);
- a statement cannot start with a list: `[` at the start of a line indexes what the line
  before ends with. Write `_ = [1, 2].len()`, or put the list in a variable.

