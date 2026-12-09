# 10. Arithmetic Operations

## 10.1 The instructions

| Instruction | Effect |
|---|---|
| `add d, a, b` | `d = a + b` |
| `sub d, a, b` | `d = a - b` |
| `mul d, a, b` | `d = a * b` |
| `div d, a, b` | `d = a / b`: integers truncate toward zero |
| `mod d, a, b` | the remainder of `div`: its sign is the sign of `a`; for floats, `fmod` |
| `floordiv d, a, b` | `a / b` rounded toward −∞ |
| `divu d, a, b` | unsigned division of integers |
| `modu d, a, b` | unsigned remainder |
| `neg d, s` | `d = -s` |

`a` and `s` are slots; `b` is a slot or an immediate. `a` and `b` belong to one class
([7.2](07-slot-types.md#72-compatible-types)); `d` takes the type of `a`.

## 10.2 Typed operations

| Mnemonic | 32-bit integers | 64-bit integers | floats |
|---|---|---|---|
| `add` | `ADDI`, `ADDIK` | `ADDL`, `ADDLK` | `ADDF` |
| `sub` | `SUBI`, `SUBIK` | `SUBL`, `SUBLK` | `SUBF` |
| `mul` | `MULI`, `MULIK` | `MULL`, `MULLK` | `MULF` |
| `div` | `DIVI`, `DIVIK` | `DIVL`, `DIVLK` | `DIVF` |
| `mod` | `MODI`, `MODIK` | `MODL`, `MODLK` | `MODF` |
| `floordiv` | `FDIVI` | `FDIVL` | `FDIVF` |
| `neg` | `NEGI` | `NEGL` | `NEGF` |
| `div`, `mod` on an unsigned type; `divu`, `modu` | `DIVU32`, `MODU32` | `DIVU64`, `MODU64` | — |

The `K` forms take a constant from −128 to 127 in the instruction word: `add i, i, 1` is
`ADDLK` when `i` is an `int64`. A larger or a float immediate goes through a scratch slot
([9.3](09-move-operations.md#93-immediates)).

## 10.3 Integers

- 32-bit operations wrap at 32 bits (`2147483647 + 1` is `-2147483648`), 64-bit operations
  at 64 bits.
- A destination of a narrow type is wrapped to its width after the operation
  ([7.7](07-slot-types.md#77-narrow-types)).
- A signed `div`, `mod` or `floordiv` by zero throws `koloq_division_by_zero_exception`
  ([Chapter 18](18-exception-handling.md)). An unsigned division by zero (`divu`, `modu`,
  or `div` and `mod` on an unsigned type) is a fault: `kqvm` stops the program and reports
  the instruction. The smallest integer divided by −1 gives the smallest integer.
- `div` and `mod` on an unsigned type are unsigned: `div u, u, 2` with `u : uint32` is
  `DIVU32`. `divu` and `modu` force the unsigned operation on any integer.

## 10.4 Floats

Floats compute in double precision; a `float32` destination is rounded to single precision
after the operation. `div` and `mod` by zero throw `koloq_division_by_zero_exception` as
for integers; `floordiv` by zero gives an infinity. `mod` is the C `fmod`.

## 10.5 Examples of results

| Instruction (`i = -7 : int32`) | Result |
|---|---|
| `div r, i, 2` | −3 |
| `mod r, i, 2` | −1 |
| `floordiv r, i, 2` | −4 |
| `neg r, i` | 7 |
| `divu r, u, 2` with `u = 4294967295 : uint32` | 2147483647 |

## 10.6 Conversions

`cast d, T` converts the value in slot `d` to the type `T`, in place, and `d` takes the type
`T`:

| From → to | Result |
|---|---|
| integer → wider integer | the same value |
| integer → narrower integer | saturated to the range of `T` (`300` → `int8` is 127, `-300` → `uint8` is 0) |
| integer → float | the nearest float |
| float → integer | truncated toward zero, saturated to the range of `T` |
| any value → `bool` | `true` when not zero |
| a class → a parent or a child class | the same object; a cast to a class the object is not of throws `koloq_type_cast_exception` |
| `ptr` → a class, a pointer, a string | the same reference, now typed |

`cast` takes the value of a slot; to convert a value to the type of a narrower slot by
wrapping rather than saturating, use `narrow` ([9.6](09-move-operations.md#96-narrow)).

## 10.7 An example

```kqa
; arith.kqa: integer and float arithmetic, conversions
.export main
.extern native io_println fn
.extern native convert_to_radix fn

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

    .fn main()
    .local
        i : int32
        x : int64
        f : float64
    .text
        mov   i, -7
        floordiv r10, i, 2
        mov   (int64) r21, (int32) r10
        callk r20, show, 1                  ; -4
        mod   r10, i, 2
        mov   (int64) r21, (int32) r10
        callk r20, show, 1                  ; -1
        mov   x, 100000
        mul   x, x, x
        add   x, x, 42
        mov   r21, x
        callk r20, show, 1                  ; 10000000042
        mov   r11, 7
        cast  r11, float64                  ; 7.0
        div   f, r11, 2.0                   ; 3.5
        mul   f, f, 100.0
        mov   r12, f
        cast  r12, int64                    ; 350
        mov   r21, (int64) r12
        callk r20, show, 1
        mov   (int64) r13, 3000000000
        cast  r13, int32                    ; saturated
        mov   (int64) r21, (int32) r13
        callk r20, show, 1
        mov   (int64) r22, 0
        halt  r22
    .end
```

```text
-4
-1
10000000042
350
2147483647
```
