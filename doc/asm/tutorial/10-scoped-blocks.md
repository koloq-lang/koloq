# Lesson 10: Scoped Blocks

A long function often has phases: compute something, report it, compute something
else. Each phase needs a few working variables that the others do not. A **block** gives
those variables a name only where they are used, and gives their slots back when the
phase ends.

## What you will learn

- How to declare a block with `.block name`, its own `.local` and `.text`, and `.end`.
- Which names are visible where.
- How a block's slots are reused once it ends.
- That a block costs nothing at run time, and that jumping out of it is just a jump.

## The idea

A function's frame is laid out by the assembler: parameters first, then locals in the
order they are declared, then temporaries. A block adds locals **for a part of the
function only**:

```
 slot    0      1        2        3
 main    n      found
 block smallest          d        rem       (while smallest runs)
 block power             p                  (while power runs)
```

- A block's locals come right after the locals of the enclosing scopes (the function's,
  and the outer blocks' when blocks nest).
- Inside a block, the names of the enclosing scopes stay visible.
- When the block ends, its names disappear and its slots are free: the next block, or a
  temporary, can use them. `p` above gets slot 2, the slot `d` had.

A block is purely a matter of naming. It produces no instruction: entering it, leaving
it, or jumping out of it from the middle costs nothing and cleans nothing. Labels belong
to the whole function, so a `jmp` inside a block can target a label after the block,
which is how a search exits early.

## Instructions of the day

| Form | Meaning |
|---|---|
| `.block name` | open a block (the name documents it; it must be an identifier) |
| `.local` | (optional) the block's locals, one `name : type` per line |
| `.text` | the block's instructions start here |
| `.end` | close the block |

Blocks nest: a block's `.text` may contain another `.block`.

## The program

`divisor.kqa` runs two searches, each in its own block. The first looks for the
smallest divisor of 91 and leaves its loop as soon as it finds one; the second looks for
the first power of two above 1000.

```kqa
; divisor.kqa -- searches with an early exit, each in its own block
.export main
.extern native io_println fn

.text
    .fn show(n : int64)
    .text
        mov r2, n
        cast r2, string
        calln r1, io_println, 1
        ret
    .end

    .fn main()
    .local
        n : int64               ; slot 0
        found : int64           ; slot 1
    .text
        ; search 1: the smallest divisor of 91 above 1 (0 when n is prime)
        mov n, 91
        mov found, 0
        .block smallest
        .local
            d : int64           ; slot 2, only inside this block
            rem : int64         ; slot 3
        .text
            mov d, 2
        try_next:
            jge d, n, report            ; no divisor below n
            mod rem, n, d
            jne rem, 0, next
            mov found, d                ; found is declared outside: visible here
            jmp report                  ; the early exit: straight out of the block
        next:
            add d, d, 1
            jmp try_next
        .end
    report:
        mov r3, found
        callk r2, show, 1               ; 7

        ; search 2: the first power of two above 1000, in a block of its own
        .block power
        .local
            p : int64           ; slot 2 again: smallest's slots are free
        .text
            mov p, 1
        double:
            jgt p, 1000, done
            mul p, p, 2
            jmp double
        done:
            mov found, p
        .end
        mov r3, found
        callk r2, show, 1               ; 1024
        mov r2, 0
        halt r2
    .end
```

Walkthrough:

- `n` and `found` are the function's locals: visible everywhere in `main`.
- In `smallest`, `d` and `rem` take slots 2 and 3. When the remainder is 0, the code
  stores the divisor in `found` (an outer name) and jumps to `report`, a label after the
  block. Nothing needs undoing on the way out.
- After the block, `r2` and `r3` are free again: the call to `show` uses them.
- In `power`, `p` takes slot 2, the slot of the dead `d`.

## Build and run

```bash
kqa -s -o divisor.kqo divisor.kqa && kql divisor.kqo -o divisor.kqx -L $KOLOQ_STD_LIB --libs base --libs actor && kqvm divisor.kqx
```

```text
7
1024
```

## Look inside with `kqdis`

The instructions of `main`, from `kqdis divisor.kqo`:

```kqa
    .frame 5
    .text
        mov n, 91                                    ; 5: LOADK
        mov found, 0                                 ; 6: LOADK
        mov d, 2                                     ; 7: LOADK
    L8:
        jle n, d, L15                                ; 8: JLEI
        mod rem, n, d                                ; 9: MODL
        jne rem, 0, L13                              ; 10: JNEIK
        mov found, d                                 ; 11: MOVE
        jmp L15                                      ; 12: JMP
    L13:
        add d, d, 1                                  ; 13: ADDLK
        jmp L8                                       ; 14: JMP
    L15:
        mov r3, found                                ; 15: MOVE
        callk r2, show, 1                            ; 16: CALLK
        mov p, 1                                     ; 17: LOADK
    L18:
        mov (int64) r4, 1000                         ; 18: LOADK
        jlt r4, p, L22                               ; 19: JLTI
        mul p, p, 2                                  ; 20: MULLK
        jmp L18                                      ; 21: JMP
    L22:
        mov found, p                                 ; 22: MOVE
        mov r3, found                                ; 23: MOVE
        callk r2, show, 1                            ; 24: CALLK
        mov r2, 0                                    ; 25: LOADI
        halt r2                                      ; 26: HALT
    .end
```

- The blocks left no trace: the code is the same as if every variable had been a
  function local. `kqdis` names each slot after the local that lives there at that point.
- `jge d, n, report` became `jle n, d, L15`: the machine has "less than" and "less or
  equal" jumps between two slots, so the assembler swaps the operands (lesson 06).
- `jgt p, 1000, done`: 1000 does not fit the 8-bit constant of a compare-and-jump, so the
  assembler loaded it into a **scratch slot**, `r4`, above every named slot. That is why
  the frame is 5 and not 4.

## When a name is out of scope

Using a block's local after the block is an error. Moving `mov found, p` after the
`.end` of `power`:

```text
divisor.kqa:53:20: error[KQA-E219]: `p` is not a slot (a parameter, a local or `r<k>`)
   53 |         mov found, p                    ; refused: p is out of scope here
      |                    ^
```

## Exercises

1. Add a third block, `count`, that counts the divisors of 36 (between 1 and 36) into
   `found` and prints it. Which slots do its locals get?
2. Why can the call `callk r2, show, 1` after `smallest` use `r2` and `r3`, but a call
   inside `smallest` could not?

<details>
<summary>Solutions</summary>

1. Add before the final `mov r2, 0`:

```kqa
        .block count
        .local
            k : int64
            rest : int64
        .text
            mov n, 36
            mov found, 0
            mov k, 1
        step:
            jgt k, n, counted
            mod rest, n, k
            jne rest, 0, skip
            add found, found, 1
        skip:
            add k, k, 1
            jmp step
        counted:
        .end
        mov r3, found
        callk r2, show, 1               ; 9
```

The program prints `7`, `1024`, `9`. `k` and `rest` take slots 2 and 3, as `d` and `rem`
did.

2. Inside `smallest`, slots 2 and 3 are `d` and `rem`: a call with `d = r2` would put
its result over `d` and its window over `rem` (and the assembler refuses `r2` and `r3`
by name there, `KQA-E220`). After the block, those slots are free. A call inside the
block would use `d = r4` or above.

</details>

## Pitfalls

- **Reading a block's local after `.end`**: the name is gone (`KQA-E219`). Copy the
  value to an outer local first, as `mov found, d` does.
- **Expecting a value to survive in a reused slot**: once a block ends, the next block
  may overwrite its slots.
- **Jumping into the middle of a block**: the assembler lets a `jmp` target any label of
  the function, but the block's locals then hold whatever their slots last held. Enter a
  block from its top.

## Summary

- `.block name` / `.local` / `.text` / `.end` scopes locals to part of a function.
- Block locals follow the enclosing scope's slots and are freed at `.end`.
- Blocks produce no code; leaving one early is a plain `jmp`.

Next, [lesson 11](11-types-enums.md) introduces the `.type` section: aliases, enums and
function types.
