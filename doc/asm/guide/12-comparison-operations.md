# 12. Comparison Operations

A comparison writes a `bool` into its destination. To branch on a comparison, the fused
jumps of [Chapter 13](13-control-flow.md) compare and jump in one instruction; the
instructions of this chapter are for keeping the result.

## 12.1 The instructions

| Instruction | `d` is `true` when |
|---|---|
| `eq d, a, b` | `a == b` |
| `ne d, a, b` | `a != b` |
| `lt d, a, b` | `a < b` |
| `le d, a, b` | `a <= b` |
| `gt d, a, b` | `a > b` (assembled as `lt d, b, a`) |
| `ge d, a, b` | `a >= b` (assembled as `le d, b, a`) |
| `ltu d, a, b` | `a < b`, unsigned |
| `leu d, a, b` | `a <= b`, unsigned |
| `isnil d, s` | `s` is the null reference |

`a` and `b` are slots or immediates, at least one of them a slot (`KQA-E222`); two slots
belong to one class. An immediate operand is loaded into a scratch slot.

## 12.2 Typed operations

| Operands | `eq` `ne` | `lt` `le` |
|---|---|---|
| 32- and 64-bit integers | `EQI` `NEI` | `LTI` `LEI`; `LTU` `LEU` for unsigned types |
| floats | `EQF` `NEF` | `LTF` `LEF` |
| strings | `EQR` `NER`: equal contents | `LTS` `LES`: by code points |
| references | `EQR` `NER`: the same object | — |

Integers compare as 64-bit values, so the 32-bit and 64-bit forms are one operation. An
enum compares by its number.

## 12.3 An example

```kqa
; compare.kqa: comparisons kept as bools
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
        s : string
        t : string
        u : uint32
    .text
        mov   s, "abc"
        mov   t, "abd"
        lt    r10, s, t                 ; strings by code points: true
        mov   (int64) r21, (bool) r10
        callk r20, show, 1
        mov   t, "abc"
        eq    r10, s, t                 ; by content: true
        mov   (int64) r21, (bool) r10
        callk r20, show, 1
        mov   u, 4294967295
        mov   (uint32) r11, 1
        ltu   r10, r11, u               ; unsigned: 1 < 4294967295
        mov   (int64) r21, (bool) r10
        callk r20, show, 1
        mov   r12, null
        isnil r10, r12
        mov   (int64) r21, (bool) r10
        callk r20, show, 1
        mov   r13, 2.5
        ge    r10, r13, 3.0             ; false
        mov   (int64) r21, (bool) r10
        callk r20, show, 1
        mov   (int64) r22, 0
        halt  r22
    .end
```

```text
1
1
1
1
0
```
