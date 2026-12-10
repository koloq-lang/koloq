# Lesson 05: Bits, Masks and Shifts

Some data is best seen as a row of bits: colors, flags, packed fields, hashes. In this
lesson you pack four 8-bit color channels into one 32-bit integer, take them apart again,
and learn the difference between the two right shifts.

## What you will learn

- The bitwise instructions `and`, `or`, `xor`, `not`.
- The shifts `shl`, `shr` (arithmetic) and `shru` (logical).
- How to write integer literals in hexadecimal (`0xFF`) and binary (`0b1010`).
- Masks: extracting, setting, clearing and toggling bits.
- The 32-bit and 64-bit families (`ANDI` / `ANDL`), and which instructions have a
  constant form.

## The idea

The bitwise instructions follow the three-operand shape of lesson 04, `op d, a, b`, and
the same typing rule: `a` and `b` have one integer type, which selects the 32-bit family
(`ANDI`, `SHLI`… for `int32`, `uint32` and the narrow integers) or the 64-bit one
(`ANDL`, `SHLL`… for `int64`, `uint64`).

A 32-bit color `0xC83456FF` holds four bytes:

```
 bit:  31      24 23      16 15       8 7        0
      ┌──────────┬──────────┬──────────┬──────────┐
      │  red C8  │ green 34 │ blue 56  │ alpha FF │
      └──────────┴──────────┴──────────┴──────────┘
```

- **Packing**: shift each channel to its place with `shl`, and combine with `or`.
- **Unpacking**: shift the field down to bit 0 with `shr`, then keep the low 8 bits with
  `and …, 0xFF` (a **mask**).

The two right shifts differ in what enters on the left:

- `shr` is **arithmetic**: it copies the sign bit. `0xC8…` is a negative `int32`, so
  `shr color, 24` gives `0xFFFFFFC8` = -56.
- `shru` is **logical**: it shifts zeros in. `shru color, 24` gives `0xC8` = 200.

## Instructions of the day

| Form | Meaning | Constant form |
|---|---|---|
| `and d, a, b` | bitwise AND (keep the bits set in both) | yes (`ANDIK`) |
| `or d, a, b` | bitwise OR (set the bits of either) | yes (`ORIK`) |
| `xor d, a, b` | exclusive OR (toggle the bits of `b`) | no |
| `not d, s` | flip every bit (`s` is a slot) | |
| `shl d, a, b` | shift left by `b` | yes (`SHLIK`) |
| `shr d, a, b` | arithmetic shift right | yes (`SHRIK`) |
| `shru d, a, b` | logical shift right | no |

"Constant form" means a constant `b` in -128 … 127 is encoded in the instruction; other
constants go through the scratch slot (lesson 04).

## The program

`rgba.kqa`:

```kqa
; rgba.kqa -- pack four 8-bit channels into one int32, then unpack them
.export main
.extern native io_println fn

.text
    .fn main()
    .local
        r     : int32
        g     : int32
        b     : int32
        a     : int32
        color : int32
    .text
        mov r, 0xC8                    ; 200
        mov g, 0x34                    ; 52
        mov b, 0x56                    ; 86
        mov a, 0xFF                    ; 255

        ; color = r << 24 | g << 16 | b << 8 | a
        shl color, r, 24
        shl r5, g, 16
        or color, color, r5
        shl r5, b, 8
        or color, color, r5
        or color, color, a
        mov r7, color
        cast r7, string
        calln r6, io_println, 1        ; 0xC83456FF as a signed int32

        ; green: (color >> 16) & 0xFF
        shr r8, color, 16
        and r8, r8, 0xFF
        cast r8, string
        mov r7, r8
        calln r6, io_println, 1        ; 52

        ; red: the top byte
        shr r9, color, 24              ; arithmetic: copies the sign bit
        cast r9, string
        mov r7, r9
        calln r6, io_println, 1        ; -56
        shru r10, color, 24            ; logical: shifts zeros in
        cast r10, string
        mov r7, r10
        calln r6, io_println, 1        ; 200

        ; clear the alpha byte, then toggle the lowest bit
        mov r11, 0xFF
        not r11, r11                   ; every bit but the lowest 8
        and r11, color, r11
        xor r11, r11, 1
        and r11, r11, 0xFF
        cast r11, string
        mov r7, r11
        calln r6, io_println, 1        ; 1

        mov r12, 0
        halt r12
    .end
```

- `shl color, r, 24` puts red in the top byte; each `or` adds one more channel.
- The packed value, printed as a signed `int32`, is negative: its top bit (from `0xC8`)
  is set.
- `not` takes a slot, not a constant: load the mask first, then flip it.
- `color & ~0xFF` clears the alpha byte; `xor …, 1` toggles bit 0, which was now 0.

## Build and run

```bash
kqa -q -o rgba.kqo rgba.kqa && kql rgba.kqo -o rgba.kqx -l $KOLOQ_STD_LIB --libs base --libs actor && kqvm rgba.kqx
```

```text
-936093953
52
-56
200
1
```

`-936093953` is `0xC83456FF` read as a signed 32-bit number.

## Look inside with `kqdis`

```kqa
        mov r, 200                                   ; 0: LOADI
        mov g, 52                                    ; 1: LOADI
        mov b, 86                                    ; 2: LOADI
        mov a, 255                                   ; 3: LOADI
        shl color, r, 24                             ; 4: SHLIK
        shl r5, g, 16                                ; 5: SHLIK
        or color, color, r5                          ; 6: ORI
...
        shr r8, color, 16                            ; 14: SHRIK
        mov r13, 255                                 ; 15: LOADI
        and r8, r8, r13                              ; 16: ANDI
...
        mov r13, 24                                  ; 26: LOADI
        shru r10, color, r13                         ; 27: SHRUI
...
        mov r13, 1                                   ; 35: LOADI
        xor r11, r11, r13                            ; 36: XORI
```

- The literals come back in decimal: `0xC8` is just another way to write 200.
- `0xFF` is 255, out of the constant range -128 … 127, so `and r8, r8, 0xFF` goes
  through the scratch slot `r13`.
- `shru` and `xor` have no constant form: even `1` and `24` go through `r13`.

## Exercises

1. Print 1 if bit 5 of `0b101101` is set, 0 otherwise.
2. In an `int64`, set bit 40 and bits 0 and 1, and print the value.
3. Swap two `int32` locals with three `xor`, without a third slot.

<details>
<summary>Solutions</summary>

1.
```kqa
.export main
.extern native io_println fn
.text
    .fn main()
    .local
        x : int32
    .text
        mov x, 0b101101              ; 45: bits 0, 2, 3 and 5
        shr r2, x, 5
        and r2, r2, 1                ; 1 when bit 5 is set
        cast r2, string
        mov r4, r2
        calln r3, io_println, 1
        mov r5, 0
        halt r5
    .end
```
```text
1
```

2. A shift by 40 needs a 64-bit slot:
```kqa
.export main
.extern native io_println fn
.text
    .fn main()
    .local
        flags : int64
    .text
        mov flags, 1
        shl flags, flags, 40         ; SHLLK: a 64-bit shift
        or flags, flags, 3           ; bits 0 and 1 too
        mov (int64) r2, flags
        cast r2, string
        calln r1, io_println, 1
        mov r3, 0
        halt r3
    .end
```
```text
1099511627779
```

3.
```kqa
.export main
.extern native io_print fn
.extern native io_println fn
.text
    .fn main()
    .local
        x : int32
        y : int32
    .text
        mov x, 12
        mov y, 34
        xor x, x, y
        xor y, x, y                  ; y = the first x
        xor x, x, y                  ; x = the first y
        mov r3, x
        cast r3, string
        mov r5, r3
        calln r4, io_print, 1
        mov r5, " "
        calln r4, io_print, 1
        mov r6, y
        cast r6, string
        mov r5, r6
        calln r4, io_println, 1
        mov r7, 0
        halt r7
    .end
```
```text
34 12
```

</details>

## Pitfalls

- **A literal too large for `int32`**: `0xFF000000` is 4278190080, which does not fit a
  signed 32-bit slot (`KQA-E209: 4278190080 does not fit in int32`). Build it with a
  shift (load 255 into a slot, then `shl` it by 24), or use an `int64` slot.
- **`shr` on a negative value**: the sign bit is copied. Use `shru`, or mask after the
  shift, to get the raw bits.
- **Mixing widths**: `and` of an `int64` and an `int32` is refused like any arithmetic:

  ```text
  mix.kqa:10:9: error[KQA-E222]: `and`: int64 and int32 do not mix (write the conversion)
  ```

- **`not` with a constant**: its operand is a slot.

  ```text
  rgba.kqa:48:18: error[KQA-E219]: number `255` is not a slot (a parameter, a local or `r<k>`)
     48 |         not r11, 0xFF                  ; ...11111100000000
        |                  ^^^^
  ```

## Summary

- `and`, `or`, `xor`, `not`, `shl`, `shr`, `shru` work on `int32` and `int64` slots, with
  the opcode family chosen by the slot types.
- Pack with `shl` + `or`; unpack with `shr` + `and mask`.
- `shr` keeps the sign, `shru` does not.
- `and`, `or`, `shl`, `shr` take a small constant directly; `xor` and `shru` load it into
  the scratch slot.

Next, [lesson 06](06-comparisons-jumps.md) makes decisions.
