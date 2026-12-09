# Lesson 03: Slots, Types and `mov`

Every value an NXA function handles lives in a **slot** of its frame. This lesson shows
where the slots come from (parameters, locals, temporaries), how the assembler gives each
one a type, and how `mov` copies values between them.

## What you will learn

- The frame of a function: parameters first, then locals, then temporaries.
- How to declare locals with `.local`, and name slots by name or by index (`r<k>`).
- The primitive types.
- The **first-write rule**: a temporary takes the type of the first instruction that
  writes it.
- Type modifiers, `(T) r<k>`, to read an untyped slot or to retype a temporary.
- Which machine instruction a `mov` becomes: `MOVE`, `LOADI` or `LOADK`.
- The errors `KQA-E220`, `KQA-E221`, `KQA-E210`, and the `.frame` directive.

## The idea

Each call of a function gets a fresh **frame**: a numbered row of slots. The assembler
lays it out from the function's declaration:

```kqa
.fn area(w : int32, h : int32) -> int32
.local
    result : int32
.text
    ...
.end
```

```
 slot:     0       1        2          3, 4, 5 ...
        ┌───────┬───────┬──────────┬─────────────────┐
        │   w   │   h   │  result  │  temporaries    │
        └───────┴───────┴──────────┴─────────────────┘
         parameters      locals      r3, r4, r5 ...
```

1. **Parameters** take slots `0 … p-1`, in order. The caller fills them.
2. **Locals**, declared under `.local` as `name : type`, follow in declaration order.
3. Every other slot is a **temporary**, written `r<k>` where `k` is the absolute slot
   index. In `area`, `r3` is the first free temporary.

A parameter or a local is named by its name, and has its declared type. You cannot use
`r0`, `r1` or `r2` in `area`: those indexes belong to `w`, `h` and `result`, and the
assembler tells you to use the name.

A temporary has no declaration. The assembler gives it **the type of the first
instruction that writes it** (in text order), and keeps that type. `mov r3, 42` makes
`r3` an `int32`; `mov r4, "hi"` makes `r4` a `string`. To store a value of another type
in the same temporary later, say so with a modifier: `mov (float64) r3, 0.5`.

Why so strict? Because the assembler uses the slot types to choose the machine
instruction: an `add` of two `int32` slots is not the same opcode as an `add` of two
`float64` slots (lesson 04). Types are what lets you write one generic mnemonic.

You never declare how many slots a function uses: the assembler counts them (the
highest slot touched, plus one) and records it as the frame size.

### The primitive types

| Type | Values |
|---|---|
| `int8`, `int16`, `int32`, `int64` | signed integers |
| `uint8`, `uint16`, `uint32`, `uint64` | unsigned integers |
| `float32`, `float64` | floating point |
| `bool` | `true`, `false` |
| `char` | a Unicode code point: `'x'` |
| `string` | an immutable text: `"text"` |
| `ptr` | a reference; `null` is the empty reference |

`int32` is the default: an integer literal written into an untyped temporary makes it an
`int32`, a float literal a `float64`, a string a `string`, `true`/`false` a `bool`.

## Instructions of the day

| Form | Meaning | Machine instruction |
|---|---|---|
| `mov d, s` | copy slot `s` into slot `d` (same type) | `MOVE` |
| `mov d, 42` | a small integer into an `int32` slot (-32767 … 32768) | `LOADI` |
| `mov d, constant` | any other constant: a large integer, an `int64`, a narrow integer, a float, a string, a char, a bool | `LOADK` (from the constant pool) |
| `mov (T) d, src` | write `src` into `d`, which holds a `T` from here on | |
| `mov d, (T) s` | read `s` as a `T` (an untyped slot, such as a native's result) | |
| `.frame N` | ask for a frame of `N` slots (at least what the function uses) | |

## The program

`slots.kqa` has two functions. `area` multiplies its two parameters (`mul` is the subject
of the next lesson); `main` calls it and prints the result.

```kqa
; slots.kqa -- parameters, locals and temporaries
.export main
.extern native io_print fn
.extern native io_println fn

.text
    ; area(w, h): w is slot 0, h is slot 1, result is slot 2
    .fn area(w : int32, h : int32) -> int32
    .local
        result : int32
    .text
        mul result, w, h
        ret result
    .end

    ; main: width is slot 0, height slot 1, label slot 2; r3 and up are temporaries
    .fn main()
    .local
        width  : int32
        height : int32
        label  : string
    .text
        mov width, 6                 ; a small integer constant
        mov height, 7
        mov label, "area: "          ; a string constant

        mov r4, width                ; the arguments of the call, in r4 and r5
        mov r5, height
        callk r3, area, 2            ; r3 = area(width, height): an int32

        mov r7, label
        calln r6, io_print, 1
        cast r3, string              ; r3 becomes a string
        mov r7, r3
        calln r6, io_println, 1

        mov (float64) r3, 0.5        ; reuse r3 for a float: say so
        cast r3, string
        mov r7, r3
        calln r6, io_println, 1

        mov r8, 0
        halt r8
    .end
```

- `ret result` returns the slot `result` to the caller. A function declared `-> int32`
  must return a value on every path.
- `callk r3, area, 2` calls a function of the file with the same convention as `calln`:
  arguments in `r4` and `r5`, result in `r3`. Since `area` is declared `-> int32`, the
  assembler knows `r3` is an `int32`. Lesson 08 is all about calls.
- `cast r3, string` converts in place, and `r3` is a `string` from there on.
- `mov (float64) r3, 0.5` stores a float into `r3`: the modifier announces the new type.

## Build and run

```bash
kqa -s -o slots.kqo slots.kqa && kql slots.kqo -o slots.kqx -L $KOLOQ_STD_LIB --libs base --libs actor && kqvm slots.kqx
```

```text
area: 42
0.5
```

## Look inside with `kqdis`

```bash
kqdis slots.kqo -o slots.kqa
```

```kqa
; slots: an object disassembled by kqdis
.export main
.extern native io_print fn
.extern native io_println fn
.text

    .fn area(w : int32, h : int32) -> int32
    .local
        result : int32
    .frame 3
    .text
        mul result, w, h                             ; 0: MULI
        ret result                                   ; 1: RET
    .end

    .fn main()
    .local
        width : int32
        height : int32
        label : string
    .frame 9
    .text
        mov width, 6                                 ; 2: LOADI
        mov height, 7                                ; 3: LOADI
        mov label, "area: "                          ; 4: LOADK
        mov r4, width                                ; 5: MOVE
        mov r5, height                               ; 6: MOVE
        callk r3, area, 2                            ; 7: CALLK
        mov r7, label                                ; 8: MOVE
        calln r6, io_print, 1                        ; 9: CALLN
        cast r3, string                              ; 11: CAST
        mov r7, r3                                   ; 12: MOVE
        calln r6, io_println, 1                      ; 13: CALLN
        mov (float64) r3, 0.5                        ; 15: LOADK
        cast r3, string                              ; 16: CAST
        mov r7, r3                                   ; 17: MOVE
        calln r6, io_println, 1                      ; 18: CALLN
        mov r8, 0                                    ; 20: LOADI
        halt r8                                      ; 21: HALT
    .end
```

`area` uses 3 slots (`w`, `h`, `result`); `main` uses 9 (`r0` to `r8`). Each `mov`
became the instruction its operands call for. Here is how constants are loaded,
depending on the destination's type. A small test function declares the locals
`a : int32`, `b : int64`, `c : uint8`, `d : int16` and `n : ptr`, then loads constants
(`n` with `mov n, null`, `r5` with `2.0`, `r6` with `'q'`, `r7` with `false`); its listing:

```kqa
        mov a, 32767                                 ; 0: LOADI
        mov a, 32768                                 ; 1: LOADI
        mov a, -32767                                ; 2: LOADI
        mov a, -32768                                ; 3: LOADK
        mov b, 5                                     ; 4: LOADK
        mov c, 200                                   ; 5: LOADK
        mov d, -3                                    ; 6: LOADK
        mov r5, 2.0                                  ; 7: LOADK
        mov r6, 'q'                                  ; 8: LOADK
        mov r7, false                                ; 9: LOADK
        mov n, 0                                     ; 10: LOADI
        mov (int64) r8, 3000000000                   ; 11: LOADK
```

Only an `int32` destination with a value in -32767 … 32768 gets the one-word `LOADI`;
everything else is a `LOADK`, which reads the constant pool. You write `mov` either way.

## When the types do not agree

**Naming a parameter's or a local's slot by its index.** In a function with one
parameter `n` and one local `t`, `r1` is `t`:

```text
e.kqa:8:13: error[KQA-E220]: `r1` is the slot of `t`
   8 |         mov r1, 5
     |             ^^
   help: name it `t`, or use a slot from r2
```

**Writing another type into a typed slot.** A local keeps its declared type; a
temporary keeps the type of its first write:

```text
h.kqa:9:13: error[KQA-E221]: `b` is int64, written here as int32
   9 |         mov b, a
     |             ^
```

```text
g.kqa:17:13: error[KQA-E221]: `r5` is string since line 12, written here as int64
   17 |         mov r5, b
      |             ^^
   help: retype it with a modifier: `(int64) r5`
```

**A constant that does not fit its destination**:

```text
e.kqa:14:17: error[KQA-E210]: number `2.5` cannot be written into int32
   14 |         mov r3, 2.5
      |                 ^^^
k.kqa:22:17: error[KQA-E209]: 3000000000 does not fit in int32
   22 |         mov r8, 3000000000
      |                 ^^^^^^^^^^
```

The second one is an untyped temporary: an integer literal makes it an `int32`, and
3000000000 is too large. Write `mov (int64) r8, 3000000000`.

**Reading an untyped slot**: a native's result has no type until you give it one, as
lesson 02 showed (`KQA-E221: r3 is read before any write typed it`); read it as
`(string) r3`.

**A `.frame` too small** for what the function touches:

```text
f.kqa:3:9: error[KQA-E209]: `.frame 1`: the function touches 4 slots
   3 |     .fn main()
     |         ^^^^
```

`.frame` goes between the `.local` declarations and `.text`. You rarely need it; `kqdis`
writes it in every listing.

## Exercises

1. In a function with the locals `a : int32` and `s : string`, which index has the
   first temporary?
2. Store `-5` in an `int32` local and halt with it. What does `echo $?` show?
3. Copy an `int32` local into an `int64` one. Plain `mov big, small` is refused
   (`KQA-E221`); write it through a temporary with modifiers.

<details>
<summary>Solutions</summary>

1. `r2`: `a` is slot 0, `s` is slot 1.
2. The exit status is a byte: `-5` shows as `251`.
3. A `MOVE` copies the value as it is; the modifiers tell the assembler what you mean:

```kqa
.export main
.extern native io_println fn
.text
    .fn main()
    .local
        a : int32
        b : int64
    .text
        mov a, -5
        mov r3, a
        mov (string) r3, "text"
        mov r5, r3
        calln r4, io_println, 1
        mov (int64) r6, (int32) a
        mov b, r6
        mov (int64) r5, b
        cast r5, string
        calln r4, io_println, 1
        halt a
    .end
```

```text
text
-5
```
and `echo $?` shows `251`. A widening copy like this one is safe for a signed value;
for any other conversion, use `cast` (lesson 04).

</details>

## Pitfalls

- **Counting slots wrong**: temporaries start after the parameters *and* the locals.
  The assembler catches a clash (`KQA-E220`) and tells you the first free index.
- **Reusing a temporary for another type without a modifier**: `KQA-E221`. Either pick
  another temporary or retype it with `(T)`.
- **Casting a local in place to another type**: a local keeps its declared type; cast a
  temporary copy instead.
- **Trusting a source modifier blindly**: `(string) r3` tells the assembler what `r3`
  holds; it does not convert anything. Use it on untyped slots, where you know the type.

## Summary

- A frame is parameters, then locals, then temporaries `r<k>`, all numbered from 0.
- Parameters and locals have their declared types; a temporary takes the type of its
  first write, and a modifier `(T)` retypes it.
- `mov` becomes `MOVE`, `LOADI` or `LOADK`, chosen from the operands.
- The assembler computes the frame size; `.frame N` can only make it larger.

Next, [lesson 04](04-arithmetic-cast.md) computes with these slots.
