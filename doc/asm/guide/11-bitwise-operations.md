# 11. Bitwise Operations

## 11.1 The instructions

| Instruction | Effect | 32-bit integers | 64-bit integers |
|---|---|---|---|
| `and d, a, b` | bitwise and | `ANDI`, `ANDIK` | `ANDL`, `ANDLK` |
| `or d, a, b` | bitwise or | `ORI`, `ORIK` | `ORL`, `ORLK` |
| `xor d, a, b` | exclusive or | `XORI` | `XORL` |
| `not d, s` | complement | `NOTI` | `NOTL` |
| `shl d, a, b` | shift left | `SHLI`, `SHLIK` | `SHLL`, `SHLLK` |
| `shr d, a, b` | arithmetic shift right (the sign is copied) | `SHRI`, `SHRIK` | `SHRL`, `SHRLK` |
| `shru d, a, b` | logical shift right (zeros enter) | `SHRUI` | `SHRUL` |

The operands are integers of one class (`KQA-E222`: "`and` takes integers" for anything
else). `b` is a slot or an immediate; an immediate from −128 to 127 uses the `K` form when
there is one, otherwise a scratch slot ([9.3](09-move-operations.md#93-immediates)).

## 11.2 Shift counts

- A count of the operand's width or more gives 0 (`shl`, `shru`) or the sign (`shr`: 0 or
  −1).
- A negative count in a slot throws `koloq_index_out_of_bounds_exception`.
- A narrow destination is wrapped to its width after the operation
  ([7.7](07-slot-types.md#77-narrow-types)).

## 11.3 An example

```kqa
; bits.kqa: masks and shifts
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
        a : int32
        b : int32
    .text
        mov   a, 12
        mov   b, 6
        and   r10, a, 10            ; 8
        mov   (int64) r21, (int32) r10
        callk r20, show, 1
        xor   r10, a, b             ; 10
        mov   (int64) r21, (int32) r10
        callk r20, show, 1
        not   r10, a                ; -13
        mov   (int64) r21, (int32) r10
        callk r20, show, 1
        mov   a, -7
        shr   r10, a, 1             ; -4
        mov   (int64) r21, (int32) r10
        callk r20, show, 1
        shru  r10, a, 28            ; 15
        mov   (int64) r21, (int32) r10
        callk r20, show, 1
        mov   (int64) r11, 1
        shl   r11, r11, 40          ; an int64 shift
        mov   r21, r11
        callk r20, show, 1
        mov   (int64) r22, 0
        halt  r22
    .end
```

```text
8
10
-13
-4
15
1099511627776
```
