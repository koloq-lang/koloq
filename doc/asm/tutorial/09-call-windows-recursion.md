# Lesson 09: Call Windows, Recursion and Multi-File Programs

Lesson 08 showed that a call's frame starts just above the caller's `d`. In this lesson
you put that rule to work: recursive functions, functions passed around as values, and
programs split across several files and a static library.

## What you will learn

- How frames stack up during a recursive call.
- How to place two calls so that the second does not destroy the first one's result.
- Function references: `mov r, fname`, a `fn(...)` type in `.type`, and `callr`.
- Calling into another unit: `.extern name fn`, `.extern name data`, and linking several
  objects.
- Building a static library with `kql --library` and linking against it with `--libs`.

## The idea

### Frames on top of frames

The machine keeps one long array of slots. A call with `callk d, f, n` places the
callee's frame at the caller's slot `d+1`: frames are stacked inside each other's
upper slots. Here is `main` calling `fib(3)` with `callk r1, fib, 1`, and `fib(3)`
calling `fib(2)` with `callk r1, fib, 1` (the numbers on top are positions in the
machine's slot array):

```
 position:   0    1    2    3    4    5    6    7
 main        r0   r1   r2   ...
                  d    │
 fib(3)                n    r1   r2   r3   r4
                            d    │
 fib(2)                          n    r1   r2   ...
```

`fib(3)`'s slot 0 (`n`) is `main`'s `r2`; `fib(2)`'s slot 0 is `fib(3)`'s `r2`.
Each level only sees its own slots. When `fib(2)` returns, its frame disappears and the
result sits in the slot `d` its caller chose.

### Two calls in a row

`fib(n)` needs `fib(n-1)` *and* `fib(n-2)`. The first result must survive the second
call, so the second call goes **above** it:

```kqa
        sub r2, n, 1
        callk r1, fib, 1        ; r1 = fib(n - 1)
        sub r4, n, 2
        callk r3, fib, 1        ; r3 = fib(n - 2): its window starts at r4, above r1
        add r1, r1, r3
```

Had the second call used `callk r1, ...` again, `r1` would be overwritten; had it used
`callk r0, ...`, its window would start at `r1` and could overwrite it.

### Function references

A function's name used as a source operand, `mov r4, fact`, loads a **reference** to the
function (the opcode `LOADFN`). `callr d, s, n` calls the function whose reference is in
slot `s`, with the same argument convention as `callk`. A reference can be stored in a
parameter, a local or a global like any other value. Its type is written `fn(T, ...) -> R`
and is usually given a name in the `.type` section.

The assembler does not know which function a reference will point to, so the result of
`callr` is **untyped**: read it with a modifier, `(int64) r3`.

### Several units

A unit (an `.kqa` file) can use what another unit exports:

- `.export name` publishes a function or a global of this unit.
- `.extern name fn` declares a function defined elsewhere; `.extern name data` a global.

The assembler does not see the other unit, so the result of a call to an `.extern`
function is untyped too. The linker joins the units and checks that every external name
is defined exactly once.

## Instructions of the day

| Form | Meaning |
|---|---|
| `mov d, fname` | `d` = a reference to the function `fname` (`LOADFN`) |
| `callr d, s, n` | call the function referenced by slot `s`; arguments in `d+1 … d+n`; untyped result in `d` |
| `Name : fn(T, U) -> R` | in `.type`: the type of a function reference |
| `.extern name fn` / `.extern name data` | a function / a global defined in another unit |
| `kql --library a.kqo b.kqo -o lib.kqs` | build a static library |
| `kql ... -l dir --libs lib` | link against `dir/lib.kqs` |

## The program: recursion and references

`recur.kqa`:

```kqa
; recur.kqa -- recursion and function references
.export main
.extern native io_println fn

.type
    IntFn : fn(int64) -> int64      ; the type of a function reference

.text
    .fn show(n : int64)
    .text
        mov r2, n
        cast r2, string
        calln r1, io_println, 1
        ret
    .end

    ; fact(n) = n <= 1 ? 1 : n * fact(n - 1)
    .fn fact(n : int64) -> int64
    .text
        jgt n, 1, recurse
        mov (int64) r1, 1
        ret r1
    recurse:
        sub r2, n, 1            ; the argument of the inner call
        callk r1, fact, 1       ; r1 = fact(n - 1): a new frame, from r2 up
        mul r1, r1, n
        ret r1
    .end

    ; fib(n) = n < 2 ? n : fib(n - 1) + fib(n - 2)
    .fn fib(n : int64) -> int64
    .text
        jgt n, 1, recurse
        ret n
    recurse:
        sub r2, n, 1
        callk r1, fib, 1        ; r1 = fib(n - 1)
        sub r4, n, 2
        callk r3, fib, 1        ; r3 = fib(n - 2): its window starts at r4, above r1
        add r1, r1, r3
        ret r1
    .end

    ; apply(f, x) = f(x): f is a function reference
    .fn apply(f : IntFn, x : int64) -> int64
    .text
        mov r4, x
        callr r3, f, 1          ; call the function whose reference is in f
        mov r2, (int64) r3      ; callr's result is untyped: say what it is
        ret r2
    .end

    .fn main()
    .text
        mov (int64) r2, 20
        callk r1, fact, 1
        mov r2, r1
        callk r1, show, 1       ; 2432902008176640000
        mov (int64) r2, 20
        callk r1, fib, 1
        mov r2, r1
        callk r1, show, 1       ; 6765
        mov (IntFn) r4, fact    ; apply(fact, 5): a reference to fact in r4
        mov (int64) r5, 5
        callk r3, apply, 2
        mov r2, r3
        callk r1, show, 1       ; 120
        mov r4, fib             ; apply(fib, 10)
        mov r5, 10
        callk r3, apply, 2
        mov r2, r3
        callk r1, show, 1       ; 55
        mov r0, 0
        halt r0
    .end
```

Notes:

- Labels are local to their function: `fact` and `fib` both have a `recurse:` label.
- In `apply`, `f` is slot 0 and `x` slot 1; the call uses `d = r3` so that its argument
  slot `r4` does not touch `r2`.
- In `main`, `mov (IntFn) r4, fact` gives `r4` the reference type. Without the modifier
  the slot would be a plain `ptr`; with it, the code says what the slot holds. The
  second time, `mov r4, fib` needs no modifier: the slot is already an `IntFn`.

### Build and run

```bash
kqa -q -o recur.kqo recur.kqa && kql recur.kqo -o recur.kqx -l $KOLOQ_STD_LIB --libs base --libs actor && kqvm recur.kqx
```

```text
2432902008176640000
6765
120
55
```

### Look inside with `kqdis`

```kqa
    .fn fib(n : int64) -> int64
    .frame 5
    .text
        jgt n, 1, L14                                ; 12: JGTIK
        ret n                                        ; 13: RET
    L14:
        sub r2, n, 1                                 ; 14: SUBLK
        callk r1, fib, 1                             ; 15: CALLK
        sub r4, n, 2                                 ; 16: SUBLK
        callk r3, fib, 1                             ; 17: CALLK
        add r1, r1, r3                               ; 18: ADDL
        ret r1                                       ; 19: RET
    .end
```

and in `main`:

```kqa
        mov r4, fact                                 ; 32: LOADFN
```

`kqdis` names labels after the word they point to (`L14`). Its listing of `apply` shows
`callr r3, f, 0`: the `CALLR` instruction does not record the argument count, so `kqdis`
cannot print it back. Both spellings assemble to the same instruction.

## The program: two units and a library

`mathlib.kqa` exports a function and a global:

```kqa
; mathlib.kqa -- a unit other files link against
.export power
.export calls

.data
    calls : int64 0             ; how many times power ran

.text
    ; power(base, exp) = base ** exp, for exp >= 0
    .fn power(base : int64, exp : int64) -> int64
    .text
        mov r2, [calls]         ; calls += 1
        add r2, r2, 1
        mov [calls], r2
        mov (int64) r3, 1       ; the running product
    loop:
        jle exp, 0, done
        mul r3, r3, base
        sub exp, exp, 1         ; a parameter is a slot like any other
        jmp loop
    done:
        ret r3
    .end
```

`[calls]` names the global `calls` of the `.data` section (lesson 12 covers globals).

`app.kqa` uses them:

```kqa
; app.kqa -- uses power and calls from mathlib
.export main
.extern native io_println fn
.extern power fn                ; defined in another unit
.extern calls data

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
        mov (int64) r2, 2
        mov (int64) r3, 10
        callk r1, power, 2      ; an external function: its result is untyped
        mov r5, (int64) r1      ; read it as an int64
        callk r4, show, 1       ; 1024
        mov (int64) r2, 3
        mov (int64) r3, 4
        callk r1, power, 2
        mov r5, (int64) r1
        callk r4, show, 1       ; 81
        mov r5, [calls]         ; a global of the other unit
        callk r4, show, 1       ; 2
        mov r0, 0
        halt r0
    .end
```

### Build and run: two objects

Assemble each unit, then give both objects to the linker:

```bash
kqa -q -o mathlib.kqo mathlib.kqa
kqa -q -o app.kqo app.kqa
kql app.kqo mathlib.kqo -o app.kqx -l $KOLOQ_STD_LIB --libs base --libs actor
kqvm app.kqx
```

```text
1024
81
2
```

Without `mathlib.kqo`, the link fails and says what is missing:

```bash
kql app.kqo -o app.kqx -l $KOLOQ_STD_LIB --libs base --libs actor
```

```text
Linking status: Failure (2 errors)
  Error: Undefined symbol 'power' referenced by app
  Error: Undefined symbol 'calls' referenced by app
```

### Build and run: a static library

A static library (`.kqs`) bundles objects so that programs can link against them by
name. `-l` (`--library`) asks the linker for one:

```bash
kql --library mathlib.kqo -o mathlib.kqs
kql app.kqo -o app.kqx -l . --libs mathlib -l $KOLOQ_STD_LIB --libs base --libs actor
kqvm app.kqx
```

```text
1024
81
2
```

`-l` adds a directory to search and `--libs mathlib` looks for `mathlib.kqs` there. This
is exactly how every program of this tutorial links the standard `base` and `actor`
libraries.

## Exercises

1. Write a recursive `sum_to(n : int64) -> int64` (`sum_to(0) = 0`,
   `sum_to(n) = n + sum_to(n - 1)`) and print `sum_to(100)`.
2. In `app.kqa`, forget the modifier: write `mov r5, r1` after the first call. What does
   the assembler say?

<details>
<summary>Solutions</summary>

1.

```kqa
    .fn sum_to(n : int64) -> int64
    .text
        jgt n, 0, recurse
        ret n
    recurse:
        sub r2, n, 1
        callk r1, sum_to, 1
        add r1, r1, n
        ret r1
    .end
```

called from `main` with `mov (int64) r2, 100` / `callk r1, sum_to, 1`, it prints `5050`.

2.

```text
untyped.kqa:21:17: error[KQA-E221]: `r1` is read before any write typed it
   21 |         mov r5, r1
      |                 ^^
   help: a native's, an external function's or `callr`'s result is untyped: read it as `(T) r1`
```

</details>

## Pitfalls

- **Two calls with overlapping windows**: the second call's window starts at its `d+1`;
  put it above every result you still need.
- **Reading an untyped result**: the results of `callr`, of an `.extern` function and of
  a native need a modifier, `(T) r<k>`.
- **A slot holding two kinds of values**: once `r2` is an `int64`, writing a function
  reference into it needs a modifier, and writing an `int64` back needs another. Give
  values of different types different slots.
- **Forgetting an object or a library at link time**: the linker lists the undefined
  symbols.

## Summary

- Frames stack from each call's `d+1`; recursion needs nothing more.
- `mov d, fname` makes a function reference; `callr` calls it; its result is untyped.
- `.export` / `.extern ... fn` / `.extern ... data` connect units; the linker resolves them.
- `kql --library` builds a static library; `-l dir --libs name` links against it.

Next, [lesson 10](10-scoped-blocks.md) gives a function's locals a narrower scope with
`.block`.
