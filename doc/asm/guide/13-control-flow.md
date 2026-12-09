# 13. Control Flow

Every jump targets a label of the same function. The offset is counted in words from the
instruction after the jump.

## 13.1 Unconditional jump

| Instruction | Operation | Reach |
|---|---|---|
| `jmp label` | `JMP` | −32 767 … +32 768 words |

## 13.2 Jumps on one slot

| Instruction | Jumps when | Operation |
|---|---|---|
| `jz s, label` | `s` is false (zero) | `JZ` |
| `jnz s, label` | `s` is true (not zero) | `JNZ` |
| `jnil s, label` | `s` is the null reference | `JNIL` |
| `jnnil s, label` | `s` is not the null reference | `JNNIL` |

These reach −32 767 … +32 768 words. `jz` and `jnz` test a `bool`, typically the result of
a comparison; `jz (bool) r4, label` reads an untyped result as one.

## 13.3 Fused compare-and-jump

| Instruction | Jumps when |
|---|---|
| `jeq a, b, label` | `a == b` |
| `jne a, b, label` | `a != b` |
| `jlt a, b, label` | `a < b` |
| `jle a, b, label` | `a <= b` |
| `jgt a, b, label` | `a > b` |
| `jge a, b, label` | `a >= b` |
| `jltu a, b, label` | `a < b`, unsigned |
| `jleu a, b, label` | `a <= b`, unsigned |

`a` is a slot (`KQA-E222`); `b` is a slot of the same class or an immediate.

| Operands | Operations |
|---|---|
| integers, two slots | `JEQI` `JNEI` `JLTI` `JLEI`; `JLTU` `JLEU` for unsigned types |
| an integer slot and a constant from −128 to 127 | `JEQIK` `JNEIK` `JLTIK` `JLEIK` `JGTIK` `JGEIK` |
| floats | `JEQF` `JNEF` `JLTF` `JLEF` |
| strings | `JEQR` `JNER` (by content) |
| references | `JEQR` `JNER` (the same object) |

`jgt` and `jge` between two slots are `jlt` and `jle` with the operands swapped. An
immediate that is not a small integer (a large integer, a float, a string) goes through a
scratch slot ([9.3](09-move-operations.md#93-immediates)). Strings have no ordered jumps:
compare them with `lt` or `str_cmp` and jump on the result.

A fused jump holds its offset in 8 bits: it reaches **−128 … +127 words**. A farther target
is refused (`KQA-E226`, "the jump to … is n words away"); invert the condition and jump
over a `jmp`:

```kqa
        jle   i, 10, near           ; instead of: jgt i, 10, far_away
        jmp   far_away
    near:
```

## 13.4 Stopping the program

`halt s` ends the program at once with the integer in `s` as the exit code. Returning from
the entry function ends it too ([6.3](06-functions.md#63-the-entry-function)).

## 13.5 Loops and conditions

A counted loop:

```kqa
        mov   i, 0
    loop:
        jge   i, 10, done           ; JGEIK
        add   sum, sum, i
        add   i, i, 1
        jmp   loop
    done:
```

An if / else:

```kqa
        jle   x, y, else_part       ; if x > y
        mov   max, x
        jmp   end_if
    else_part:
        mov   max, y
    end_if:
```

## 13.6 An example

```kqa
; collatz.kqa: the steps of the Collatz sequence from 27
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
        n : int64
        steps : int64
    .text
        mov   n, 27
        mov   steps, 0
    loop:
        jeq   n, 1, done
        and   r10, n, 1
        jnz   r10, odd              ; r10 is an int64: jnz tests it against zero
        div   n, n, 2
        jmp   next
    odd:
        mul   n, n, 3
        add   n, n, 1
    next:
        add   steps, steps, 1
        jmp   loop
    done:
        mov   r21, steps
        callk r20, show, 1
        mov   (int64) r22, 0
        halt  r22
    .end
```

```text
111
```
