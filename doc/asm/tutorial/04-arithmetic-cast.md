# Lesson 04: Arithmetic and Conversions

Time to compute. KQA has one generic mnemonic per operation (`add`, `mul`, `div`…), and
the assembler picks the machine instruction from the **types of the slots**: 32-bit
integers, 64-bit integers and floats each have their own family of opcodes. In this lesson
you convert seconds into hours, multiply beyond 32 bits, convert Celsius into Fahrenheit,
and meet the rules of conversion.

## What you will learn

- The arithmetic instructions: `add`, `sub`, `mul`, `div`, `mod`, `floordiv`, `neg`.
- How the slot types select `ADDI`, `ADDL` or `ADDF`, and when the constant form
  (`ADDIK`) is used.
- Why `int32` and `int64` do not mix, and how `cast` converts between numbers.
- Signed and unsigned division, wrapping, and the narrow types (`int8`, `uint32`…).

## The idea

Every arithmetic instruction has three operands, the destination first:

```kqa
add d, a, b        ; d = a + b
```

`a` and `b` must have **one type**. The assembler then emits:

| Operand type | Family | Example |
|---|---|---|
| `int32`, `uint32` and the narrow integers | 32-bit integers, wrap at 32 bits | `ADDI`, `MULI`, `DIVI` |
| `int64`, `uint64` | 64-bit integers | `ADDL`, `MULL`, `DIVL` |
| `float64`, `float32` | floating point | `ADDF`, `MULF`, `DIVF` |

There is **no implicit conversion**: adding an `int32` to an `int64` is an error, and
you write the conversion yourself with `cast`.

When `b` is a constant, two things can happen:

- An integer constant in -128 … 127 is encoded *inside* the instruction: the **k form**
  (`ADDIK`, `MULIK`, `DIVIK`…). One instruction, no extra slot.
- Any other constant (a larger integer, a float, or the operand of an instruction without
  a k form, such as `floordiv`) is first loaded into a **scratch slot** that the assembler
  reserves above every slot the function uses. You write `add f, f, 32.0`; the assembler
  writes a `LOADK` into the scratch slot, then the `ADDF`.

`cast d, T` converts the value in `d` to the type `T`, in place, and `d` has the type
`T` from there on. A float cast to an integer **truncates toward zero**; a value too
large for the target **saturates** at the target's limit.

## Instructions of the day

| Form | Meaning |
|---|---|
| `add d, a, b` · `sub` · `mul` | sum, difference, product |
| `div d, a, b` | quotient; between integers it truncates toward zero (`-7 / 2 = -3`); a zero divisor throws `DivisionByZeroException` |
| `mod d, a, b` | remainder of `div`, with the dividend's sign (`-7 mod 2 = -1`) |
| `floordiv d, a, b` | quotient rounded toward minus infinity (`-7 floordiv 2 = -4`) |
| `neg d, s` | `d = -s` |
| `divu d, a, b` · `modu d, a, b` | unsigned division and remainder (`div`/`mod` on an unsigned type pick them for you) |
| `cast d, T` | convert `d` to the type `T` in place (numbers, bool, char, string) |
| `narrow d, s, T` | wrap `s` into the narrow type `T` (the assembler inserts it for you) |

## The program

`calc.kqa`:

```kqa
; calc.kqa -- integer, int64 and float arithmetic, and conversions
.export main
.extern native io_print fn
.extern native io_println fn

.text
    .fn main()
    .local
        seconds : int32
        h       : int32
        m       : int32
        s       : int32
        big     : int64
        celsius : int32
        fahr    : float64
    .text
        ; 100000 seconds as hours, minutes, seconds
        mov seconds, 100000
        div h, seconds, 3600         ; 27
        mod m, seconds, 3600         ; 2800 left
        div m, m, 60                 ; 46
        mod s, seconds, 60           ; 40
        mov r12, h
        cast r12, string
        calln r11, io_print, 1       ; 27
        mov r12, ":"
        calln r11, io_print, 1
        mov (int32) r12, m           ; r12 holds a string now: retype it
        cast r12, string
        calln r11, io_print, 1       ; 46
        mov r12, ":"
        calln r11, io_print, 1
        mov (int32) r12, s
        cast r12, string
        calln r11, io_println, 1     ; 40, and a newline

        ; int64: 100000 * 100000 does not fit in 32 bits
        mov big, 100000
        mul big, big, big
        mov (int64) r12, big
        cast r12, string
        calln r11, io_println, 1     ; 10000000000

        ; float64: 37 degrees Celsius in Fahrenheit
        mov celsius, 37
        mov r13, celsius
        cast r13, float64            ; 37.0: the conversion is explicit
        mul r13, r13, 9.0
        div r13, r13, 5.0
        add fahr, r13, 32.0
        mov (float64) r12, fahr
        cast r12, string
        calln r11, io_println, 1     ; 98.6

        ; back to an integer: the cast truncates toward zero
        mov (float64) r12, fahr
        cast r12, int32
        cast r12, string
        calln r11, io_println, 1     ; 98

        mov r14, 0
        halt r14
    .end
```

- `r12` is the slot we print from. After `cast r12, string` it is a string, so each new
  number written into it carries a modifier: `mov (int32) r12, m`.
- `cast r13, float64` turns the `int32` 37 into the float 37.0; from then on `r13` is a
  `float64`, and `mul r13, r13, 9.0` is a float multiplication.
- `cast r12, int32` then `cast r12, string`: two conversions in a row, 98.6 → 98 → "98".

## Build and run

```bash
kqa -s -o calc.kqo calc.kqa && kql calc.kqo -o calc.kqx -L $KOLOQ_STD_LIB --libs base --libs actor && kqvm calc.kqx
```

```text
27:46:40
10000000000
98.6
98
```

## Look inside with `kqdis`

```bash
kqdis calc.kqo -o calc.kqa
```

The interesting part of the listing:

```kqa
    .frame 16
    .text
        mov seconds, 100000                          ; 0: LOADK
        mov r15, 3600                                ; 1: LOADI
        div h, seconds, r15                          ; 2: DIVI
        mov r15, 3600                                ; 3: LOADI
        mod m, seconds, r15                          ; 4: MODI
        div m, m, 60                                 ; 5: DIVIK
        mod s, seconds, 60                           ; 6: MODIK
...
        mov big, 100000                              ; 25: LOADK
        mul big, big, big                            ; 26: MULL
...
        mov celsius, 37                              ; 31: LOADI
        mov r13, celsius                             ; 32: MOVE
        cast r13, float64                            ; 33: CAST
        mov (float64) r15, 9.0                       ; 34: LOADK
        mul r13, r13, r15                            ; 35: MULF
        mov r15, 5.0                                 ; 36: LOADK
        div r13, r13, r15                            ; 37: DIVF
        mov r15, 32.0                                ; 38: LOADK
        add fahr, r13, r15                           ; 39: ADDF
```

- `div m, m, 60`: 60 fits in a signed byte, so the constant is inside the instruction,
  `DIVIK`. `3600` does not: the assembler loaded it into `r15` first.
- `r15` is the **scratch slot**: `main` itself uses `r0` to `r14`, so the assembler took
  the next one, and counted it in `.frame 16`. Never write to a scratch slot yourself;
  it is rewritten before each use.
- `mul big, big, big` is a `MULL` (64-bit), `mul r13, r13, r15` a `MULF` (float). You
  wrote `mul` both times.
- Float constants always go through the scratch slot: there is no k form for floats.

## Signs, wrapping and narrow types

`neg.kqa` shows the behaviour at the edges:

```kqa
; neg.kqa -- signs, wrapping, narrow types
.export main
.extern native io_println fn

.text
    .fn main()
    .local
        a     : int32
        small : int8
        u     : uint32
    .text
        mov a, -7
        div r5, a, 2                 ; -3: truncates toward zero
        cast r5, string
        calln r4, io_println, 1
        mod (int32) r5, a, 2         ; -1: the sign of the dividend
        cast r5, string
        calln r4, io_println, 1
        floordiv (int32) r5, a, 2    ; -4: rounds toward minus infinity
        cast r5, string
        calln r4, io_println, 1
        neg (int32) r5, a            ; 7
        cast r5, string
        calln r4, io_println, 1

        mov a, 2147483647            ; the largest int32
        add (int32) r5, a, 1         ; wraps to the smallest
        cast r5, string
        calln r4, io_println, 1

        mov small, 100
        add small, small, 100        ; an int8: 200 wraps to -56
        mov (int8) r5, small
        cast r5, string
        calln r4, io_println, 1

        mov u, 4294967295            ; the largest uint32
        div u, u, 2                  ; unsigned division
        mov (uint32) r5, u
        cast r5, string
        calln r4, io_println, 1

        mov r6, 0
        halt r6
    .end
```

A modifier also works on the destination of an arithmetic instruction:
`mod (int32) r5, a, 2` retypes `r5` (a string after the previous `cast`) back to `int32`.

```bash
kqa -s -o neg.kqo neg.kqa && kql neg.kqo -o neg.kqx -L $KOLOQ_STD_LIB --libs base --libs actor && kqvm neg.kqx
```

```text
-3
-1
-4
7
-2147483648
-56
2147483647
```

The listing shows what the assembler added for the narrow types:

```kqa
        mov small, 100                               ; 23: LOADK
        add small, small, 100                        ; 24: ADDIK
        ; narrow small (automatic)                   ; 25: NARROW
        mov (int8) r5, small                         ; 26: MOVE
        cast r5, string                              ; 27: CAST
        calln r4, io_println, 1                      ; 28: CALLN
        mov u, 4294967295                            ; 30: LOADK
        mov (uint32) r7, 2                           ; 31: LOADK
        divu u, u, r7                                ; 32: DIVU32
        ; narrow u (automatic)                       ; 33: NARROW
```

The narrow types (`int8`, `int16`, `uint8`, `uint16`, `uint32`, `float32`) are computed
with the 32-bit (or float64) instructions, then wrapped back into their range by a
`NARROW` the assembler inserts after each arithmetic instruction whose destination is
narrow. `kqdis` prints it as a comment, since you did not write it. And `div` on a `uint32`
became `DIVU32`, the unsigned division.

## Conversions with `cast`

A few conversions and their results (each value printed after `cast … string`):

| Instructions | Result |
|---|---|
| `mov r1, 3.99` then `cast r1, int32` | `3` (truncated) |
| `mov (float64) r1, -3.99` then `cast r1, int64` | `-3` (toward zero) |
| `mov r4, 300` then `cast r4, int8` | `127` (saturated) |
| `mov r5, -1000` then `cast r5, uint8` | `0` (saturated) |
| `mov r6, 7`, `cast r6, float64`, `div r6, r6, 2.0` | `3.5` |
| `mov (float64) r6, 3000000000.0` then `cast r6, int32` | `2147483647` (saturated) |

Contrast `cast`, which saturates, with arithmetic, which wraps: `add small, small, 100`
gave -56, while `cast` of 300 to `int8` gives 127.

## Exercises

1. Print the average of 7, 8 and 10 as a float.
2. A square has a side of 70000 (an `int32`). Print its area: it does not fit in 32 bits.
3. Convert 212 °F into Celsius: (F - 32) × 5 / 9.

<details>
<summary>Solutions</summary>

1.
```kqa
.export main
.extern native io_println fn
.text
    .fn main()
    .local
        a : int32
        b : int32
        c : int32
    .text
        mov a, 7
        mov b, 8
        mov c, 10
        add r4, a, b
        add r4, r4, c                ; 25, an int32
        cast r4, float64             ; 25.0
        div r4, r4, 3.0
        cast r4, string
        mov r6, r4
        calln r5, io_println, 1
        mov r7, 0
        halt r7
    .end
```
```text
8.333333333333334
```

2. Convert first, then multiply in 64 bits:
```kqa
.export main
.extern native io_println fn
.text
    .fn main()
    .local
        side : int32
        area : int64
    .text
        mov side, 70000
        mov r3, side
        cast r3, int64                   ; r3 is an int64 from here on
        mul area, r3, r3
        mov (int64) r5, area
        cast r5, string
        calln r4, io_println, 1
        mov r6, 0
        halt r6
    .end
```
```text
4900000000
```
Multiplying the two `int32` directly wraps at 32 bits and prints `605032704`.

3.
```kqa
.export main
.extern native io_println fn
.text
    .fn main()
    .local
        f : float64
    .text
        mov f, 212.0
        sub f, f, 32.0
        mul f, f, 5.0
        div f, f, 9.0
        mov (float64) r3, f
        cast r3, string
        calln r2, io_println, 1
        mov r4, 0
        halt r4
    .end
```
```text
100.0
```

</details>

## Pitfalls

- **Mixing types**: the operands of one instruction have one type.

  ```text
  w.kqa:11:9: error[KQA-E222]: `add`: int64 and int32 do not mix (write the conversion)
     11 |         add b, b, a
        |         ^^^
  w.kqa:13:9: error[KQA-E222]: `mul`: float64 and int32 do not mix (write the conversion)
     13 |         mul f, f, a
        |         ^^^
  ```

- **Overflow is silent**: `int32` arithmetic wraps at 32 bits. Use `int64` when values
  can grow.
- **Dividing by zero** throws an exception; uncaught, it stops the program:

  ```text
  kqvm: z.kqx: uncaught DivisionByZeroException: division by zero
  kqvm: fault at opcode 0x26 in main at word 2 (z.kqx)
  ```

  Lesson 17 shows how to catch it.
- **Float literals need a dot**: write `2.0`, not `2`, for a float. The exponent notation
  (`1.0e30`) is not accepted (`KQA-E005: malformed number`).

## Summary

- One mnemonic, several opcodes: the slot types choose `…I` (32-bit), `…L` (64-bit) or
  `…F` (float), and a small constant gives the `…K` form.
- Other constants go through a scratch slot the assembler reserves.
- No implicit widening: `cast d, T` converts, truncating toward zero and saturating.
- Narrow types wrap after each operation (`NARROW`, inserted for you).

Next, [lesson 05](05-bitwise-shifts.md) works on the bits.
