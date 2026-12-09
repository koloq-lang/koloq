# 4. Data Types and Global Variables

## 4.1 Primitive types

| Type | Size | Values | Type id |
|---|---|---|---|
| `int8` | 1 byte | −128 … 127 | 0 |
| `int16` | 2 bytes | −32 768 … 32 767 | 1 |
| `int32` | 4 bytes | −2 147 483 648 … 2 147 483 647 | 2 |
| `int64` | 8 bytes | −2⁶³ … 2⁶³ − 1 | 3 |
| `uint8` | 1 byte | 0 … 255 | 4 |
| `uint16` | 2 bytes | 0 … 65 535 | 5 |
| `uint32` | 4 bytes | 0 … 4 294 967 295 | 6 |
| `uint64` | 8 bytes | 0 … 2⁶⁴ − 1 | 7 |
| `float32` | 4 bytes | IEEE 754 single precision | 8 |
| `float64` | 8 bytes | IEEE 754 double precision | 9 |
| `bool` | 1 byte | `true`, `false` | 10 |
| `char` | 1 byte | a code point up to U+00FF | 11 |
| `string` | 8 bytes (a reference) | an immutable UTF-8 string | 12 |
| `ptr` | 8 bytes | an untyped reference or address; `null` | 15 |
| `wchar` | 4 bytes | any Unicode code point | 16 |
| `actor` | 8 bytes | a reference to an actor of any class (`root.Actor` in Koloq) | 17 |
| `future` | 8 bytes | a future of any result ([5.11](05-user-defined-types.md#511-futures)) | 18 |

The sizes are those of a field, an array element or a global. In a slot every value takes
its 8-byte value part ([3.1](03-frames-and-slots.md#31-a-slot)).

The machine computes in three classes of types, which decide the typed operation an
instruction performs ([Chapter 7](07-slot-types.md)):

| Class | Types | Arithmetic |
|---|---|---|
| 32-bit integers | `int32`, `uint32`, `int8`, `int16`, `uint8`, `uint16`, `bool`, `char`, `wchar`, enums | wraps at 32 bits; a narrower type is wrapped to its width after each operation |
| 64-bit integers | `int64`, `uint64` | wraps at 64 bits |
| floats | `float64`, `float32` | double precision; a `float32` result is rounded to single precision |

## 4.2 Literals

### Integers

```kqa
        mov   r1, 42            ; decimal
        mov   r2, 0x2A          ; hexadecimal
        mov   r3, 0b101010      ; binary
        mov   r4, 0o52          ; octal
        mov   r5, -15           ; a sign is written before the number
        mov   r6, 7u            ; the suffix u: an unsigned literal (uint32)
```

A literal runs into no letter or digit it cannot hold: `12abc`, `0x`, `0b12` are malformed
(`KQA-E005`), and so is a literal that does not fit in 64 bits. The `u` suffix applies to
decimal literals only.

### Floats

```kqa
        mov   f, 2.5            ; digits, a dot, digits
        mov   f, 2.5f           ; the suffix f: a double-precision literal
        mov   f, 2f             ; an integer with the suffix f is a float too
        mov   f, -0.001
```

A float literal needs digits on both sides of the dot (`.5` and `5.` are not literals).

### Characters

A character literal holds one character or one escape between single quotes:

| Literal | Value |
|---|---|
| `'A'`, `'é'` | the character; up to U+00FF it is a `char` |
| `'€'` | above U+00FF: a `wchar` |
| `'\n'` `'\r'` `'\t'` | line feed, carriage return, tab |
| `'\\'` `'\''` `'\"'` | backslash, single quote, double quote |
| `'\0'`, `''` | the null character |
| `'\uNUMBER'` | the code point NUMBER, written like an integer literal (`'\u8364'`, `'\u0x20AC'`): always a `wchar` |

### Strings

```kqa
        mov   s, "Hello, NXA!\n"
```

A string literal ends on its line (`KQA-E002`). Its escapes are `\n`, `\r`, `\t`, `\\`,
`\'` and `\"` (`KQA-E003` for any other). The assembler places the string in the
program's constant pool; the slot receives a reference to it.

### Booleans and null

`true` and `false` are the two `bool` values; `null` is the null reference, for a slot of
a reference type (a class, an array, a string, `ptr`).

## 4.3 The type of an immediate

An immediate takes **the type of the slot it is written into**:

| Destination | Accepted literals |
|---|---|
| an integer slot | integers, characters, `true`/`false`; the value must fit (`KQA-E209`: "300 does not fit in int8") |
| a float slot | floats and integers |
| a string slot | strings, `null` |
| a reference slot | `null` |

When the destination is a temporary not yet typed, the literal gives it its type:

| Literal | Type of the temporary |
|---|---|
| `42`, `0x2A`, `-1` | `int32` |
| `7u` | `uint32` |
| `2.5`, `2.5f`, `2f` | `float64` |
| `'A'` | `char` |
| `'€'`, `'\uNUMBER'` | `wchar` |
| `"text"` | `string` |
| `true`, `false` | `bool` |
| `null` | `ptr` |

A **type modifier** states another type: `mov (int64) r7, 0` makes `r7` an `int64`, and
`mov r1, (int64) 5` does the same from the literal's side. [Chapter 7](07-slot-types.md)
gives the rules of modifiers.

## 4.4 Global variables

A global variable is declared in `.data` with its initial value, or in `.bss` without one:

```kqa
.data
    greeting : string "hi"
    limit    : int64 10
    ratio    : float64 0.5
    flag     : bool true
    letter   : char 'z'
    nothing  : ptr null

.bss
    total    : int64
    origin   : Point
```

A `.data` value suits the declared type: an integer for an integer or float type, a float
for a float type, `true` or `false` for `bool`, a character for `char` and `wchar` (a `char`
holds one byte: `KQA-E209` for a character above U+00FF), a string for `string`, `null` for
`ptr`. A type with no literal form (a struct, a class, an array, an external type) is
declared in `.bss` (`KQA-E218`). A `.bss` global starts as zero: 0, `false`, `null`.

### Reading and writing a global

`[name]` names a global as an operand of `mov`:

```kqa
        mov   r1, [limit]       ; read: r1 takes the global's type (int64)
        add   r1, r1, 5
        mov   [total], r1       ; write: the source is a slot
```

The source of a write is a slot: an immediate is first moved into one (`KQA-E219`).
A global of a struct or a tuple type is read and written whole the same way (`mov p, [g]`,
`mov [g], p` copy its bytes; `p` a slot of that type). `lea d, [name]` gives the address of a
global's bytes, as a `ptr`, to reach one field:

```kqa
        lea   r11, [origin]
        mov   (int32) [r11 + 4], 7          ; origin.y = 7
        mov   r12, (int32) [r11 + 4]
```

### An example

```kqa
; globals.kqa: a counter in .bss, a limit in .data
.export main
.extern native io_println fn
.extern native convert_to_radix fn

.type
    Point : struct { x : int32, y : int32 }

.data
    greeting : string "counting"
    limit    : int64 4

.bss
    total    : int64
    origin   : Point

.text
    .fn show(n : int64)
    .text
        mov   r2, n
        mov   r3, 10
        calln r1, convert_to_radix, 2
        mov   r5, (string) r1
        calln r4, io_println, 1
        ret
    .end

    .fn bump(by : int64)
    .text
        mov   r1, [total]
        add   r1, r1, by
        mov   [total], r1
        ret
    .end

    .fn main()
    .local
        i : int64
    .text
        mov   r2, [greeting]
        calln r1, io_println, 1
        mov   i, 1
    loop:
        mov   r3, [limit]
        jgt   i, r3, done
        mov   r5, i
        callk r4, bump, 1
        add   i, i, 1
        jmp   loop
    done:
        mov   r7, [total]
        callk r6, show, 1               ; 1 + 2 + 3 + 4
        lea   r8, [origin]
        mov   (int32) [r8 + 4], 7
        mov   r9, (int32) [r8 + 4]
        mov   (int64) r7, (int32) r9
        callk r6, show, 1
        mov   (int64) r10, 0
        halt  r10
    .end
```

```text
counting
10
7
```

A global is shared by every function of the program, and with the units that declare it
`.extern … data`.
