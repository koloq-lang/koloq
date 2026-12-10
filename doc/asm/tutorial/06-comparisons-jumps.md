# Lesson 06: Comparisons and Jumps

Until now every program ran straight from the first instruction to `halt`. In this lesson
programs make decisions: they compare values and **jump** to a label. You build a program
that reads a number and tells whether it is negative, zero or positive, even or odd, and
clamps it into a range.

## What you will learn

- Labels, and the unconditional jump `jmp`.
- The **fused jumps** `jeq`, `jne`, `jlt`, `jle`, `jgt`, `jge`: compare two values and
  jump in one instruction.
- Comparisons that produce a `bool` (`eq`, `ne`, `lt`, `le`, `gt`, `ge`), and the jumps on
  a bool, `jz` and `jnz`.
- Unsigned, float, string and reference comparisons.
- The patterns if/else, a three-way branch, min and max.

## The idea

A **label** is a name followed by a colon, `negative:`, written on its own line inside a
function. It marks a position in the code; a jump continues the execution there. Labels
belong to their function: two functions may each have a `done:` label.

There are two ways to decide:

1. **Compare and jump at once**. `jlt n, 0, negative` jumps to `negative` when `n < 0`,
   and otherwise goes on with the next instruction. This is the usual way: one
   instruction per decision.
2. **Compare into a bool, then test it**. `eq r8, r7, 0` writes `true` or `false` into
   `r8`; `jz r8, odd` jumps when `r8` is false ("zero"), `jnz` when it is true. Use this
   form when you need to keep the result, or for comparisons that have no fused jump
   (the ordering of strings).

An if/else in assembly is a jump around the "then" part:

```
        jge a, b, else         ; the condition, inverted: skip "then" when it is false
        ...then...
        jmp end
    else:
        ...else...
    end:
```

As with arithmetic, the operands have one type, and the assembler picks the instruction
from it: `JLTI` for integers, `JLTF` for floats, `JLTU` for unsigned integers, `JEQR` for
strings and references. `jgt a, b` and `jge a, b` are written as `jlt b, a` and
`jle b, a` (the operands swapped), except against a constant, which has its own forms.

## Instructions of the day

| Form | Meaning |
|---|---|
| `name:` | a label |
| `jmp label` | jump |
| `jeq a, b, label` · `jne` · `jlt` · `jle` · `jgt` · `jge` | jump when `a == b`, `!=`, `<`, `<=`, `>`, `>=`; `b` is a slot or a small constant |
| `jltu`, `jleu` | the unsigned forms (chosen for you on unsigned slots) |
| `jz s, label` · `jnz s, label` | jump when the bool `s` is false / true |
| `jnil s, label` · `jnnil s, label` | jump when the reference `s` is / is not nil |
| `eq d, a, b` · `ne` · `lt` · `le` · `gt` · `ge` | `d` = the comparison, a `bool` |
| `ltu`, `leu` | the unsigned forms |
| `isnil d, s` | `d` = (`s` is nil) |

Strings compare **by content**: `eq` and `jeq` on two strings test whether they hold the
same text, and `lt`/`le` order them by code points.

## The program

`classify.kqa` reads a line, checks that it is a number, and describes it. It uses two
natives of the `convert` family: `convert_can_parse_int(text, radix)` returns a `bool`,
and `convert_parse_int(text, radix)` an `int64`.

```kqa
; classify.kqa -- reads a number and describes it
.export main
.extern native io_println fn
.extern native io_read_line fn
.extern native convert_can_parse_int fn
.extern native convert_parse_int fn

.text
    .fn main()
    .local
        line : string
        n    : int64
        ok   : bool
    .text
        calln r3, io_read_line, 0
        mov line, (string) r3

        ; is it a number? convert_can_parse_int(line, 10) -> bool
        mov r4, line
        mov (int64) r5, 10
        calln r3, convert_can_parse_int, 2
        mov ok, (bool) r3
        jnz ok, parse                 ; a bool: jump when true
        mov r4, "not a number"
        calln r3, io_println, 1
        mov r6, 1
        halt r6

    parse:
        mov r4, line
        mov (int64) r5, 10
        calln r3, convert_parse_int, 2
        mov n, (int64) r3

        ; sign: a three-way branch
        jlt n, 0, negative            ; fused compare-and-jump, small constant
        jeq n, 0, zero
        mov r4, "positive"
        jmp sign_done
    negative:
        mov r4, "negative"
        jmp sign_done
    zero:
        mov r4, "zero"
    sign_done:
        calln r3, io_println, 1

        ; parity: a comparison into a bool, then jz / jnz
        mod (int64) r7, n, 2
        eq r8, r7, 0                  ; r8 = (n mod 2 == 0), a bool
        jz r8, odd
        mov r4, "even"
        jmp parity_done
    odd:
        mov r4, "odd"
    parity_done:
        calln r3, io_println, 1

        ; clamp n into 0..100: max(0, min(n, 100))
        mov (int64) r9, n
        jle r9, 100, below_max
        mov (int64) r9, 100
    below_max:
        jge r9, 0, clamped
        mov (int64) r9, 0
    clamped:
        mov (int64) r4, r9
        cast r4, string
        calln r3, io_println, 1

        mov r6, 0
        halt r6
    .end
```

- The sign test is a three-way branch: two fused jumps, and the "positive" case falls
  through. Each branch ends with `jmp sign_done`, except the last one, which is already
  there.
- The parity test computes a `bool` in `r8`, then `jz` jumps when it is false.
- The clamp is min then max: start from `n`, and replace it when it is out of range.
  Note the pattern "set a default, jump over the correction".
- The three messages all go to `r4`, the argument slot of the `io_println` call, so the
  branches meet at a single call.

## Build and run

```bash
kqa -q -o classify.kqo classify.kqa && kql classify.kqo -o classify.kqx -l $KOLOQ_STD_LIB --libs base --libs actor
for v in 42 -7 0 250 abc; do echo "== $v"; echo $v | kqvm classify.kqx; echo "rc=$?"; done
```

```text
== 42
positive
even
42
rc=0
== -7
negative
odd
0
rc=0
== 0
zero
even
0
rc=0
== 250
positive
even
100
rc=0
== abc
not a number
rc=1
```

## Look inside with `kqdis`

```kqa
        mov ok, (bool) r3                            ; 7: MOVE
        jnz ok, L14                                  ; 8: JNZ
...
    L14:
...
        jlt n, 0, L23                                ; 19: JLTIK
        jeq n, 0, L25                                ; 20: JEQIK
        mov r4, "positive"                           ; 21: LOADK
        jmp L26                                      ; 22: JMP
    L23:
        mov r4, "negative"                           ; 23: LOADK
        jmp L26                                      ; 24: JMP
    L25:
        mov r4, "zero"                               ; 25: LOADK
    L26:
        calln r3, io_println, 1                      ; 26: CALLN
        mod r7, n, 2                                 ; 28: MODLK
        mov (int64) r11, 0                           ; 29: LOADK
        eq r8, r7, r11                               ; 30: EQI
        jz r8, L34                                   ; 31: JZ
...
        jle r9, 100, L40                             ; 38: JLEIK
...
    L40:
        jge r9, 0, L42                               ; 40: JGEIK
```

- The labels' names are not stored in the binary: `kqdis` names each target `L<word>`,
  after the position it points to.
- A fused jump against a small constant has its own opcode (`JLTIK`, `JEQIK`, `JLEIK`,
  `JGEIK`), for `int32` and `int64` slots alike.
- `eq` has no constant form: the 0 went through the scratch slot `r11`.

## Comparing other kinds of values

`compare.kqa` compares integers, unsigned integers, strings, floats and references:

```kqa
; compare.kqa -- comparisons on each kind of value
.export main
.extern native io_println fn

.text
    .fn main()
    .local
        a : int32
        b : int32
        u : uint32
        s : string
        t : string
        f : float64
        p : ptr
    .text
        mov a, 7
        mov b, 5
        gt r8, a, b                   ; true: 7 > 5
        cast r8, string
        mov r10, r8
        calln r9, io_println, 1

        ; unsigned: 4294967295 is the largest uint32, not -1
        mov u, 4294967295
        mov (uint32) r11, 1
        ltu r12, r11, u               ; true: 1 < 4294967295
        cast r12, string
        mov r10, r12
        calln r9, io_println, 1

        ; strings compare by content, and order by code points
        mov s, "apple"
        mov t, "apple"
        eq r13, s, t                  ; true: same text
        cast r13, string
        mov r10, r13
        calln r9, io_println, 1
        mov t, "banana"
        lt (bool) r13, s, t           ; true: "apple" < "banana"
        cast r13, string
        mov r10, r13
        calln r9, io_println, 1

        ; floats
        mov f, 0.1
        add f, f, 0.2
        jeq f, 0.3, exact
        mov r10, "0.1 + 0.2 is not 0.3"
        jmp shown
    exact:
        mov r10, "0.1 + 0.2 is 0.3"
    shown:
        calln r9, io_println, 1

        ; references: nil
        mov p, null
        jnnil p, has_value
        mov r10, "p is nil"
        calln r9, io_println, 1
    has_value:
        mov r14, 0
        halt r14
    .end
```

```bash
kqa -q -o compare.kqo compare.kqa && kql compare.kqo -o compare.kqx -l $KOLOQ_STD_LIB --libs base --libs actor && kqvm compare.kqx
```

```text
true
true
true
true
0.1 + 0.2 is not 0.3
p is nil
```

The listing shows how each comparison was encoded:

```kqa
        lt r8, b, a                                  ; 2: LTI
...
        ltu r12, r11, u                              ; 9: LTU
...
        eq r13, s, t                                 ; 16: EQR
...
        lt (bool) r13, s, t                          ; 22: LTS
...
        mov r15, 0.3                                 ; 30: LOADK
        jeq f, r15, L34                              ; 31: JEQF
...
        mov p, 0                                     ; 37: LOADI
        jnnil p, L42                                 ; 38: JNNIL
```

- `gt r8, a, b` became `lt r8, b, a`: the machine has no "greater than"; the assembler
  swaps the operands.
- On `uint32` slots the assembler picks the unsigned forms by itself: writing `lt` or
  `jlt` there gives `LTU` / `JLTU` too. `ltu` and `jltu` say it explicitly.
- Strings: `EQR` compares by content; `LTS` orders by code points.
- Floats: `JEQF` compares exactly, and 0.1 + 0.2 is not exactly 0.3 in binary floating
  point. Compare floats against a tolerance instead.

## Exercises

1. Print the larger of two `int32` locals, 17 and 42.
2. Print `teen` when `age` (16) is between 13 and 19 inclusive, `not a teen` otherwise.
3. Print whichever of `"pear"` and `"peach"` comes first in order.

<details>
<summary>Solutions</summary>

1. Assume one, correct it if needed:
```kqa
.export main
.extern native io_println fn
.text
    .fn main()
    .local
        a : int32
        b : int32
    .text
        mov a, 17
        mov b, 42
        mov r3, a                    ; assume a is the larger
        jge a, b, done
        mov r3, b
    done:
        cast r3, string
        mov r5, r3
        calln r4, io_println, 1
        mov r6, 0
        halt r6
    .end
```
```text
42
```

2.
```kqa
.export main
.extern native io_println fn
.text
    .fn main()
    .local
        age : int32
    .text
        mov age, 16
        jlt age, 13, no
        jgt age, 19, no
        mov r3, "teen"
        jmp print
    no:
        mov r3, "not a teen"
    print:
        calln r2, io_println, 1
        mov r4, 0
        halt r4
    .end
```
```text
teen
```

3. The fused jumps on strings are `jeq` and `jne` only; to order strings, compare into a
   bool:
```kqa
.export main
.extern native io_println fn
.text
    .fn main()
    .local
        s : string
        t : string
    .text
        mov s, "pear"
        mov t, "peach"
        mov r3, s
        le r4, s, t                  ; a bool: s comes first (or they are equal)
        jnz r4, print
        mov r3, t
    print:
        calln r2, io_println, 1
        mov r5, 0
        halt r5
    .end
```
```text
peach
```

</details>

## Pitfalls

- **Ordering strings with a jump**: `jlt`/`jle`/`jgt`/`jge` have no string form.

  ```text
  ex3.kqa:12:9: error[KQA-E222]: `jle` has no form for string
     12 |         jle s, t, print              ; s comes first (or they are equal)
        |         ^^^
  ```

  Use `lt`/`le` into a bool, then `jnz`.
- **A fused jump too far away**: a compare-and-jump holds its offset in 8 bits, so its
  target must be within about 127 instructions. Farther, the assembler stops:

  ```text
  far.kqa:15:9: error[KQA-E226]: the jump to `done` is 300 words away: a compare-and-jump reaches 127 words forward and 128 back; compare to a nearer label that does `jmp done`
     15 |         jgt a, b, done
        |         ^^^
  ```

  Invert the condition and use `jmp`, which reaches much farther:

  ```kqa
        jle a, b, near               ; instead of: jgt a, b, done
        jmp done
    near:
  ```

- **A jump to a label that does not exist** is reported where the jump is:
  ``error[KQA-E204]: unknown label `nowhere` in `main` ``. Check the spelling.
- **Forgetting the `jmp` at the end of a branch**: the execution falls through into the
  next branch.
- **Testing floats for equality**: rounding makes exact equality rare.

## Summary

- A label marks a position in its function; `jmp` goes there.
- `jeq`…`jge a, b, label` compare and jump in one instruction; `b` may be a small constant.
- `eq`…`ge` produce a `bool`; `jz`/`jnz` test it.
- The slot types choose the signed, unsigned, float, string or reference form.

Next, [lesson 07](07-loops-strings.md) jumps backward: loops, and strings to loop over.
