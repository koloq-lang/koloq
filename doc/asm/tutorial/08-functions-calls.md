# Lesson 08: Functions and Calls

Until now every program fitted in `main`. In this lesson you split work into functions
that take parameters and return results, and you call them with `callk`. You also build
the small `show` helper that later lessons reuse to print numbers.

## What you will learn

- How to declare a function with parameters and a result: `.fn name(p : T, ...) -> T`.
- Where parameters live: in the first slots of the function's frame.
- How `callk d, f, n` passes arguments and receives a result.
- `ret x` and `ret`.
- The one rule of calls you must never forget: **the slots above `d` belong to the
  callee**.

## The idea

Every function call gets its own frame of slots. A function's parameters are its first
slots, in order: in `.fn area(w : int64, h : int64)`, `w` is slot 0 and `h` is slot 1.
Its locals (lesson 03) come next, and the temporaries `r<k>` after them.

A call does not copy arguments anywhere special. The caller picks a slot `d` in its own
frame, writes the arguments in the slots just above it, `d+1`, `d+2`, … and executes
`callk d, f, n`. The callee's frame **starts at `d+1`**: the caller's `d+1` *is* the
callee's slot 0. When the callee executes `ret x`, the value of its slot `x` lands in the
caller's slot `d`.

```
 main's frame                         area's frame
 ┌──────┐
 │ r0   │ a
 │ r1   │ p
 │ r2   │ d: the result lands here
 │ r3   │ 6  ─────────────── slot 0 ─  w
 │ r4   │ 4  ─────────────── slot 1 ─  h
 │ r5   │    ─────────────── slot 2 ─  r2 (area's temporary)
 └──────┘
          callk r2, area, 2   →   ret r2  →  main's r2 = 24
```

So the callee's window overlaps the caller's frame from `d+1` upwards. Anything the
caller keeps there may be overwritten by the callee. Live values (locals, results you
still need) must sit **below** `d`. The usual way to guarantee that is to declare the
values you keep as locals (they take the lowest slots) and to call with a `d` above them.

## Instructions of the day

| Form | Meaning |
|---|---|
| `.fn name(a : T, b : U) -> R` | a function with parameters `a` (slot 0) and `b` (slot 1) returning an `R` |
| `.fn name(a : T)` | a function that returns nothing |
| `callk d, f, n` | call the function `f` with the `n` arguments in `d+1 … d+n`; the result lands in `d` |
| `ret x` | return the value of slot `x` |
| `ret` | return without a value |

The assembler checks that `f` exists and, for a function of the same file, that the call
gives as many arguments as it has parameters. After the call, `d` takes the declared
result type of `f`.

## The program

`calls.kqa` computes the area and the perimeter of a 6 × 4 rectangle:

```kqa
; calls.kqa -- functions with parameters and results
.export main
.extern native io_println fn

.text
    ; show(n): prints an int64 on its own line
    .fn show(n : int64)
    .text
        mov r2, n               ; the argument of io_println goes in r1+1
        cast r2, string         ; the number as text
        calln r1, io_println, 1
        ret                     ; no result
    .end

    ; area(w, h) = w * h
    .fn area(w : int64, h : int64) -> int64
    .text
        mul r2, w, h            ; w is slot 0, h is slot 1, r2 the first free slot
        ret r2                  ; the result goes back to the caller's d
    .end

    ; perimeter(w, h) = 2 * (w + h)
    .fn perimeter(w : int64, h : int64) -> int64
    .text
        add r2, w, h
        mul r2, r2, 2
        ret r2
    .end

    .fn main()
    .local
        a : int64
        p : int64
    .text
        mov (int64) r3, 6       ; area(6, 4): arguments in r3, r4; result in r2
        mov (int64) r4, 4
        callk r2, area, 2
        mov a, r2               ; keep it in a local
        mov r3, a               ; show(a): argument in r3, result slot r2
        callk r2, show, 1
        mov (int64) r3, 6
        mov (int64) r4, 4
        callk r2, perimeter, 2
        mov p, r2
        mov r3, p
        callk r2, show, 1
        add r3, a, p            ; an argument can be computed in place
        callk r2, show, 1
        mov r5, 0
        halt r5
    .end
```

Walkthrough:

- `show` is the same trick as `io_println` itself: a native is called exactly like a
  function, with `calln d, native, n` and its argument in `d+1`. Inside `show`, `n` is
  slot 0, so `r1` is the native's result slot and `r2` its argument.
- In `area`, the parameters are named. `r2` is the first slot after them: writing `r0`
  or `r1` would be refused (they are `w` and `h`; see lesson 03).
- `main` keeps its values in the locals `a` (slot 0) and `p` (slot 1). Every call uses
  `d = r2`, so the windows start at `r3`, above both locals.
- `mov (int64) r3, 6`: the parameters are `int64`, and a bare `6` would type `r3` as an
  `int32`. The modifier sets the type of the slot (lesson 03).
- `callk r2, area, 2` → `r2` holds `area`'s result, typed `int64` because `area` is
  declared `-> int64`.
- `add r3, a, p` computes the argument directly in the argument slot.

## Build and run

```bash
kqa -q -o calls.kqo calls.kqa && kql calls.kqo -o calls.kqx -l $KOLOQ_STD_LIB --libs base --libs actor && kqvm calls.kqx
```

```text
24
20
44
```

## Look inside with `kqdis`

```bash
kqdis calls.kqo -o calls.kqa
```

```kqa
    .fn area(w : int64, h : int64) -> int64
    .frame 3
    .text
        mul r2, w, h                                 ; 5: MULL
        ret r2                                       ; 6: RET
    .end

    .fn perimeter(w : int64, h : int64) -> int64
    .frame 3
    .text
        add r2, w, h                                 ; 7: ADDL
        mul r2, r2, 2                                ; 8: MULLK
        ret r2                                       ; 9: RET
    .end

    .fn main()
    .local
        a : int64
        p : int64
    .frame 6
    .text
        mov (int64) r3, 6                            ; 10: LOADK
        mov (int64) r4, 4                            ; 11: LOADK
        callk r2, area, 2                            ; 12: CALLK
        mov a, r2                                    ; 13: MOVE
...
```

- Each function has its own `.frame`: `area` uses three slots (`w`, `h`, `r2`).
- `main`'s frame is 6: slots `r0` to `r5`. The callee's slots are not counted in the
  caller's frame; the machine stacks the callee's frame from `d+1`.
- `ret r2` is `RET`; `ret` alone (in `show`) is `RET0`.
- `mul` on `int64` slots became `MULL`, and with the small constant `2` the `k` form
  `MULLK` (lesson 04).

## The window rule, the hard way

What happens if a value you still need sits above `d`? Here `r3` holds 100, and we call
`show` with `d = r1`:

```kqa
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
    .text
        mov (int64) r3, 100     ; a value we want to keep...
        mov (int64) r2, 7
        callk r1, show, 1       ; ...but show's frame starts at r2
        mov r2, r3
        callk r1, show, 1
        mov r0, 0
        halt r0
    .end
```

```text
7
0
```

The second line should be `100`. `show`'s frame starts at `main`'s `r2`, so `show`'s
`r1` is `main`'s `r3`: the result of `io_println` overwrote it. The assembler does not
warn you: keep live values below `d`.

## What the assembler checks, and what it does not

It checks the argument count of a function of the same file:

```kqa
        callk r1, twice, 2      ; twice(n : int64) takes one argument
```

```text
bad3.kqa:12:9: error[KQA-E223]: `twice` takes 1 argument, the call says 2
   12 |         callk r1, twice, 2
      |         ^^^^^
```

It does **not** check the types of the argument slots against the parameters: the
machine copies slots, whatever they hold. Passing an `int32` slot to an `int64` parameter
happens to work for a small positive number, but a string passed where an `int64` is
expected assembles, runs, and computes garbage. Give each argument slot its parameter's
type, with a modifier when needed.

It does not check either that every path of a function ends with `ret`. A function that
runs past its last instruction runs into whatever follows in the code:

```kqa
    .fn f(n : int64) -> int64
    .text
        jgt n, 0, pos
        ret n
    pos:
        mov r1, 1               ; forgot `ret r1`
    .end
```

```text
kqvm: fault at opcode 0x02 in f at word 3 (noret.kqx)
```

## Exercises

1. Write `max(a : int64, b : int64) -> int64` and print `max(17, 42)` with `show`.
2. Write `cube(n : int64) -> int64` by calling a function `square` from `cube`, and print
   `cube(5)`.

<details>
<summary>Solutions</summary>

1.

```kqa
    .fn max(a : int64, b : int64) -> int64
    .text
        jge a, b, first
        ret b
    first:
        ret a
    .end
```

and in `main`:

```kqa
        mov (int64) r1, 17
        mov (int64) r2, 42
        callk r0, max, 2
        mov r2, r0
        callk r1, show, 1          ; 42
```

2.

```kqa
    .fn square(n : int64) -> int64
    .text
        mul r1, n, n
        ret r1
    .end

    .fn cube(n : int64) -> int64
    .text
        mov r2, n
        callk r1, square, 1        ; r1 = n * n (cube's own slots: n is 0)
        mul r1, r1, n
        ret r1
    .end
```

`main` calls `cube` with `5` in its argument slot and prints `125`.

</details>

## Pitfalls

- **A live value above `d`**: the callee may overwrite it. Keep what you need in locals
  or below `d`.
- **Mistyped arguments**: the assembler checks how many, not which types.
- **A path without `ret`**: execution falls into the next function's code.
- **Reusing a parameter's slot as a temporary**: `r0` in `area` is `w`; the assembler
  refuses `r0` there (`KQA-E220`). Use the first slot after the parameters and locals.

## Summary

- Parameters are slots `0 … p-1`; locals follow; temporaries after them.
- `callk d, f, n`: arguments in `d+1 … d+n`, result in `d`, typed by the declaration.
- The callee's frame starts at `d+1`: everything above `d` is the callee's.
- `ret x` returns a slot; `ret` returns nothing.

Next, [lesson 09](09-call-windows-recursion.md) looks closer at call windows, writes
recursive functions, calls functions through references, and splits a program across
several files.
