# 9. Move Operations

## 9.1 `mov`

`mov dst, src` copies a value. The forms of its operands choose the operation:

| Form | Operation | Effect |
|---|---|---|
| `mov d, s` | `MOVE` | slot to slot; a composite copies its tag and payload slots |
| `mov d, 42` | `LOADI` or `LOADK` | an immediate ([9.3](#93-immediates)) |
| `mov d, "text"` | `LOADK` | a string of the constant pool |
| `mov d, null` | `LOADI` or `LOADK` | the null reference; in a `__nx_funcobj` slot, a function value's `nil` |
| `mov d, f` | `LOADFN` | a reference to the function `f` (a `ptr`), for `callr` |
| `mov d, [g]` | `LOADG` | reads the global `g` |
| `mov [g], s` | `STOREG` | writes the global `g` |
| `mov d, [p.x]` | `GETF` / `SGETF` | reads a field by name |
| `mov d, (T) [p + 8]` | `GETF` / `SGETF` | reads a field by offset |
| `mov [p.x], s` | `SETF` / `SSETF` | writes a field (the source may be an immediate) |
| `mov (T) [p + 8], s` | `SETF` / `SSETF` | writes a field by offset |

The field forms are those of [Chapter 15](15-objects-and-fields.md): `GETF`/`SETF` when
`p` holds a reference to an object, `SGETF`/`SSETF` when `p` is a struct held by value in
the frame. A global is written from a slot only; a field accepts an immediate.

```kqa
        mov   count, 0
        mov   r4, count             ; r4 takes count's type
        mov   q, p                  ; a struct: both slots copied
        mov   r6, fib               ; a function reference
        mov   r7, [limit]
        mov   [b.label], "a box"
```

## 9.2 Typing a move

The destination takes the source's type when it is a temporary not yet typed; a typed
destination must be of the same class as the source (`KQA-E221`). See
[Chapter 7](07-slot-types.md).

## 9.3 Immediates

An immediate is written into a slot by one of two operations:

- `LOADI` when the destination is an `int32` (or an untyped temporary taking `int32`) and
  the value is in −32 767 … 32 768: the value is in the instruction word;
- `LOADK` otherwise: the value becomes an entry of the function's constant table `K[]`,
  typed by the destination (an `int64`, a float, a `bool`, a `char`, a string, a typed
  null). A by-value struct or tuple takes no `null`, except the VM's function value,
  `__nx_funcobj`, whose `nil` is the zero value of a function type in Koloq (spec 4.2);
  anything else is `KQA-E210`.

Where an instruction needs a slot but the program writes an immediate, the assembler loads
the immediate into a **scratch slot**: a slot above every named slot and every `r<k>` of the
function, which the frame size counts. This happens for:

- the right operand of an arithmetic or bitwise instruction that has no constant form for
  it (a float, a value outside −128 … 127, `xor`, `shru`, `floordiv`, the unsigned
  divisions);
- the operands of a comparison that produces a `bool` (`eq`, `lt`, …): two scratch slots,
  one per operand;
- the right operand of a fused jump outside −128 … 127, or of a float or string compare;
- the value stored into a field: `mov [p.x], 1`.

```kqa
        mul   f, f, 2.5             ; LOADK 2.5 into the scratch slot, then MULF
        lt    r12, f, 6.0           ; LOADK 6.0 into a scratch slot, then LTF
```

The scratch slots of a function are above its highest `r<k>`; a function whose `r<k>`
reach `r255` has none left (`KQA-E209`: "no slot left above the frame for this immediate").

## 9.4 `lea`

```kqa
        lea   r20, v                ; the address of the payload of the struct v
        lea   r24, [g_counter]      ; the address of a global
```

`lea d, s` writes into `d` (a `ptr`) the address of the first payload slot of the composite
in slot `s` (`LEA`); `lea d, [g]` the address of the global `g` (`LEAG`). With these
addresses, `(T) [d + offset]` reads and writes the bytes, and `memcpy` copies them
([15.8](15-objects-and-fields.md#158-memcpy)).

## 9.5 `exc`

`exc d` writes the exception being handled into `d`, as a `ptr` ([Chapter 18](18-exception-handling.md)).

## 9.6 `narrow`

`narrow d, s, T` writes into `d` the value of `s` wrapped to the narrow type `T`:
`int8`, `int16`, `uint8`, `uint16`, `uint32` (a two's complement wrap), or `float32`
(rounded to single precision). The assembler writes it after each arithmetic instruction
whose destination is one of these types ([7.7](07-slot-types.md#77-narrow-types)).

## 9.7 `nop`

`nop` does nothing.

## 9.8 An example

```kqa
; moves.kqa: immediates, a function reference, a struct copy
.export main
.extern native io_println fn
.extern native convert_to_radix fn

.type
    Point : struct { x : int32, y : int32 }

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

    .fn square(n : int64) -> int64
    .text
        mul   r1, n, n
        ret   r1
    .end

    .fn main()
    .local
        p : Point
        q : Point
        big : int64
    .text
        mov   big, 5000000000       ; LOADK: an int64
        mov   r11, big
        callk r10, show, 1
        mov   [p.x], 3
        mov   [p.y], 4
        mov   q, p                  ; both slots of the struct
        mov   [p.x], 30             ; q keeps its own copy
        mov   r12, [q.x]
        mov   (int64) r11, (int32) r12
        callk r10, show, 1
        mov   r13, square           ; a function reference
        mov   (int64) r15, 12
        callr r14, r13, 1
        mov   r11, (int64) r14
        callk r10, show, 1
        mov   (int64) r16, 0
        halt  r16
    .end
```

```text
5000000000
3
144
```
