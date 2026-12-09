# Lesson 12: Structs, Fields and Addresses

A struct groups named fields into one value. In KQA a struct local is held **by value,
in the frame**: its bytes sit in the slots of the local itself, and copying it copies
the bytes. In this lesson you build points and rectangles, pass them to functions and
get them back, and copy raw bytes between a struct and a global.

## What you will learn

- How a struct is declared and how many slots a struct local takes.
- Reading and writing fields by name (`[p.x]`) and by offset (`(T) [p + d]`).
- Copying a whole struct, passing it as an argument and returning it.
- Globals in `.data` and `.bss`, read and written as `[g]`.
- Addresses: `lea` of a struct local or a global, and `memcpy`.

## The idea

### Layout

```kqa
.type
    Point : struct { x : int32, y : int32 }
    Rect : struct { origin : Point, w : int32, h : int32, label : string }
```

Fields are laid out in order; each starts at the next multiple of 4 bytes. A `string`
field takes 8 bytes, an `int64` 8, an `int32` 4:

```
 Point   x @0 (4)   y @4 (4)                                 8 bytes
 Rect    origin @0 (8)   w @8 (4)   h @12 (4)   label @16 (8) 24 bytes
```

A struct local takes a **tag slot** followed by **payload slots** of 16 bytes each:
`Point` takes 1 + 1 slots, `Rect` 1 + 2. The local's name refers to the tag slot; the
next local starts after the payload:

```
 main's frame   slot 0   1         2   3         4   5   6
                a (tag)  a's bytes b   b's bytes box ─ box's 24 bytes ─
```

Parameters work the same way: in `.fn moved(p : Point, dx : int32, dy : int32)`, `p`
takes slots 0 and 1, `dx` is slot 2, `dy` slot 3.

### Fields

- `[p.x]` names the field `x` of the struct in `p`. The assembler finds its offset and
  type in the `.type` declaration.
- `(T) [p + d]` names the bytes at offset `d`, read or written as a `T`. The modifier is
  required. Use it for a field the assembler cannot name (here the fields of the nested
  `origin`), or when `p` holds the **address** of a struct rather than the struct.

A field is an operand of `mov` only: `mov r4, [p.x]` reads it, `mov [p.x], r4` (or an
immediate) writes it. To compute with a field, read it into a slot first.

### Copies, arguments, results

`mov q, p` copies all the slots of `p` into `q`: after it, the two structs are
independent. An argument is copied the same way: `mov r13, box` fills `r13` to `r15`.
`ret q` returns all of `q`'s slots, and they land from the call's `d` upwards.

### Globals and addresses

A global is declared in `.data` with an initial value, or in `.bss` without one (it
starts as zeros). A global of a struct type has no literal value, so it goes in `.bss`.
`[g]` reads or writes a global: `mov r7, [moves]`, `mov [moves], r7`.

`lea d, p` gives the address of a struct local's bytes; `lea d, [g]` the address of a
global. `memcpy dst, src, n` copies `n` bytes from the address in `src` to the address in
`dst`. Through an address, fields are reached by offset: `(int32) [r22 + 4]`.

## Instructions of the day

| Form | Meaning |
|---|---|
| `Name : struct { f : T, ... }` | in `.type`: a struct |
| `mov d, [p.f]` / `mov [p.f], s` | read / write the field `f` of the struct in `p` |
| `mov d, (T) [p + k]` / `mov (T) [p + k], s` | read / write the `T` at byte offset `k` |
| `mov q, p` | copy a whole struct |
| `ret q` | return a whole struct |
| `mov d, [g]` / `mov [g], s` | read / write a global |
| `lea d, p` / `lea d, [g]` | the address of a struct local's bytes / of a global |
| `memcpy dst, src, n` | copy `n` bytes between two addresses |

## The program

```kqa
; rect.kqa -- structs held by value: fields, copies, calls, addresses, globals
.export main
.extern native io_println fn

.type
    Point : struct { x : int32, y : int32 }
    Rect : struct { origin : Point, w : int32, h : int32, label : string }

.data
    moves : int64 0             ; a global with an initial value
.bss
    home : Point                ; a global struct: .bss, all zeros

.text
    .fn show(n : int64)
    .text
        mov r2, n
        cast r2, string
        calln r1, io_println, 1
        ret
    .end

    .fn say(s : string)
    .text
        mov r2, s
        calln r1, io_println, 1
        ret
    .end

    ; area(r) = r.w * r.h: a struct parameter occupies the slots of its value
    .fn area(r : Rect) -> int64
    .text
        mov r4, [r.w]
        mov r5, [r.h]
        mul r4, r4, r5
        mov r6, r4
        cast r6, int64
        ret r6
    .end

    ; moved(p, dx, dy): a new Point, returned by value
    .fn moved(p : Point, dx : int32, dy : int32) -> Point
    .local
        q : Point
    .text
        mov r6, [p.x]
        add r6, r6, dx
        mov [q.x], r6
        mov r6, [p.y]
        add r6, r6, dy
        mov [q.y], r6
        mov r7, [moves]         ; count the calls in a global
        add r7, r7, 1
        mov [moves], r7
        ret q                   ; all the slots of q
    .end

    .fn main()
    .local
        a : Point               ; slots 0-1: tag + payload
        b : Point               ; slots 2-3
        box : Rect              ; slots 4-6: tag + two payload slots (24 bytes)
    .text
        ; fields by name
        mov [a.x], 3
        mov [a.y], 4
        ; a copy of the whole value; changing the copy leaves a alone
        mov b, a
        mov [b.x], 10
        mov (int32) r8, [a.x]
        cast r8, int64                  ; show takes an int64
        mov r10, r8
        callk r9, show, 1               ; 3

        ; a struct inside a struct: origin is a Point at offset 0 of Rect
        mov [box.w], 6
        mov [box.h], 7
        mov [box.label], "box"
        mov (int32) [box + 0], 1        ; origin.x, by offset
        mov (int32) [box + 4], 2        ; origin.y
        mov r11, [box.label]
        callk r10, say, 1               ; box
        mov (int32) r8, (int32) [box + 4]
        cast r8, int64
        mov r10, r8
        callk r9, show, 1               ; 2

        ; pass by value: the struct's slots are copied into the window
        mov r13, box                    ; area(box): box takes r13-r15
        callk r12, area, 1
        mov r10, r12
        callk r9, show, 1               ; 42

        ; return by value: the result is a whole Point, in r16-r17
        mov r17, a                      ; moved(a, 1, 1): a takes r17-r18
        mov r19, 1
        mov r20, 1
        callk r16, moved, 3
        mov b, r16
        mov r17, b                      ; moved(b, 1, 1)
        mov r19, 1
        mov r20, 1
        callk r16, moved, 3
        mov b, r16
        mov (int32) r8, [b.x]
        cast r8, int64
        mov r10, r8
        callk r9, show, 1               ; 5
        mov r10, [moves]
        callk r9, show, 1               ; 2

        ; addresses: copy b's payload into the global home with memcpy
        lea r21, b                      ; the address of b's payload
        lea r22, [home]                 ; the address of the global
        mov (int64) r23, 8              ; the size of a Point
        memcpy r22, r21, r23
        mov (int32) r8, (int32) [r22 + 4]   ; home.y, through its address
        cast r8, int64
        mov r10, r8
        callk r9, show, 1               ; 6
        mov r24, 0
        halt r24
    .end
```

Walkthrough:

- `mov (int32) r8, [a.x]` reads a field into `r8`. `r8` is reused several times, first
  as an `int32`, then (after `cast`) as an `int64`; the modifier `(int32)` on each new
  read says "this slot is an `int32` again from here".
- The arguments of `area` start at `r13`: `box` fills `r13` to `r15`. For `moved`, `a`
  fills `r17` and `r18`, then `dx` and `dy` are `r19` and `r20`, as the parameter slots
  of `moved` say.
- `callk r16, moved, 3` returns a `Point`: it lands in `r16` and `r17`, and
  `mov b, r16` copies both slots.
- Each call kind has its own `d` (`r9` for `show`, `r12` for `area`, `r16` for `moved`):
  `d` takes the type of the function's result, and a slot keeps one type.
- `memcpy r22, r21, r23` copies the 8 bytes of `b` into `home`; reading through the
  address `r22` uses an offset.

## Build and run

```bash
kqa -s -o rect.kqo rect.kqa && kql rect.kqo -o rect.kqx -L $KOLOQ_STD_LIB --libs base --libs actor && kqvm rect.kqx
```

```text
3
box
2
42
5
2
6
```

## Look inside with `kqdis`

`moved` and the start of `main`:

```kqa
    .fn moved(p : Point, dx : int32, dy : int32) -> Point
    .local
        q : Point
    .frame 8
    .text
        mov r6, [p.x]                                ; 15: SGETF
        add r6, r6, dx                               ; 16: ADDI
        mov [q.x], r6                                ; 17: SSETF
        mov r6, [p.y]                                ; 18: SGETF
        add r6, r6, dy                               ; 19: ADDI
        mov [q.y], r6                                ; 20: SSETF
        mov r7, [moves]                              ; 21: LOADG
        add r7, r7, 1                                ; 22: ADDLK
        mov [moves], r7                              ; 23: STOREG
        ret q                                        ; 24: RET
    .end

    .fn main()
    .local
        a : Point
        b : Point
        box : Rect
    .frame 26
    .text
        mov r25, 3                                   ; 25: LOADI
        mov [a.x], r25                               ; 26: SSETF
        mov r25, 4                                   ; 27: LOADI
        mov [a.y], r25                               ; 28: SSETF
        mov b, a                                     ; 29: MOVE
```

and the address part:

```kqa
        lea r21, b                                   ; 72: LEA
        lea r22, [home]                              ; 73: LEAG
        mov (int64) r23, 8                           ; 74: LOADK
        memcpy r22, r21, r23                         ; 75: MEMCPY
        mov (int32) r8, (int32) [r22 + 4]            ; 76: GETF
```

- A field of a struct held in a slot is `SGETF`/`SSETF` ("struct get/set field"). A
  field reached through an address (`[r22 + 4]`) is `GETF`.
- `mov [a.x], 3` has no "store an immediate" form: the assembler loads the 3 into a
  scratch slot (`r25`, above every slot the function names) and stores that.
- Globals are `LOADG`/`STOREG`; their addresses `LEAG`.
- `mov b, a` is a single `MOVE`: it copies both slots of the struct.

## Exercises

1. Write `dist2(p : Point, q : Point) -> int32`, the squared distance
   `(q.x - p.x)² + (q.y - p.y)²`, and print `dist2((1, 2), (4, 6))`.
2. In `rect.kqa`, which slots does `moved` use for `q`, and why is its frame 8?

<details>
<summary>Solutions</summary>

1.

```kqa
    .fn dist2(p : Point, q : Point) -> int32
    .text
        mov r4, [q.x]
        mov r5, [p.x]
        sub r4, r4, r5
        mul r4, r4, r4
        mov r6, [q.y]
        mov r7, [p.y]
        sub r6, r6, r7
        mul r6, r6, r6
        add r4, r4, r6
        ret r4
    .end
```

`p` is slots 0-1 and `q` slots 2-3, so the first temporary is `r4`. In `main`, with
`a` and `b` set by fields: `mov r6, a` / `mov r8, b` / `callk r5, dist2, 2`, then
convert `r5` and print it: `25`.

2. `p` takes 0-1, `dx` 2, `dy` 3, so `q` takes 4-5; the temporaries `r6` and `r7` make
eight slots.

</details>

## Pitfalls

- **Fields in arithmetic**: `mul r4, [a.x], [b.x]` is refused (`KQA-E219`); read each
  field into a slot first. The same goes for `mov [q.x], [p.x]`.
- **A struct global in `.data`**: refused (`KQA-E218`, "has no literal value: declare it
  in `.bss`").
- **Forgetting that a struct takes several slots**: the next local or argument starts
  after its payload. `r13` to `r15` for a `Rect` argument, not just `r13`.
- **Offsets**: every field starts at a multiple of 4 bytes. A `string` takes 8.
- **Missing modifier on an offset field**: `[p + 4]` alone is refused (`KQA-E109`).

## Summary

- A struct local is a tag slot plus 16-byte payload slots, in the frame.
- `[p.f]` names a field; `(T) [p + d]` reaches bytes by offset; both are `mov`
  operands.
- `mov q, p`, a struct argument and `ret q` copy whole values.
- `.data` / `.bss` hold globals, used as `[g]`; `lea` and `memcpy` work with addresses.

Next, [lesson 13](13-arrays.md) stores many values in arrays.
