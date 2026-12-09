# Lesson 11: User Types: Aliases, Enums, Variants and Tuples

So far every slot had a built-in type: `int32`, `int64`, `float64`, `bool`, `string`. The
`.type` section lets you name your own. In this lesson you declare an alias, an enum, a
variant and a tuple, and you simulate a traffic light with them.

## What you will learn

- The `.type` section and its declarations.
- Aliases: a new name for an existing type.
- Enums: named members whose values are `int32` numbers; converting with `cast`.
- Variants: a slot that holds one of several types, tested with `istype`.
- Tuples: a fixed group of values held by value, reached by offset.
- Typed globals of a user type in `.data`.

## The idea

A `.type` section declares types, one per line, `Name : definition`:

```kqa
.type
    Seconds : int64                                     ; an alias
    Light : enum { Red = 0, Green = 1, Yellow = 2 }     ; an enum
    Reading : variant<1 : int32, 2 : string>            ; a variant
    Step : tuple<Light, Seconds>                        ; a tuple
    IntFn : fn(int64) -> int64                          ; a function type (lesson 09)
```

Structs, arrays and classes are declared in the same section; they have lessons of their
own (12, 13, 14).

- An **alias** gives a name to a type. A slot of type `Seconds` behaves as an `int64`:
  same arithmetic, same opcodes. The name documents what the number means.
- An **enum** lists its members with their values; every value is written explicitly.
  At run time an enum value is an `int32` number tagged with the enum's type. Code does
  not name the members: it writes their numbers (`jeq l, 0, red`), and `cast` converts
  between the enum and `int32`. The member names are metadata, visible to reflection and
  in `kqdis` listings.
- A **variant** slot holds one value of one of its member types, each numbered
  (`1 : int32`). `istype s, T` tells whether the active member is a `T`; reading the
  member is a `mov` with the modifier `(T)`.
- A **tuple** is a group of values stored by value in the slots of a local, like a struct
  without field names. Its elements are reached by byte offset with `(T) [t + d]`. The
  elements are laid out in order, each at the next multiple of 4 bytes: in
  `tuple<Light, Seconds>`, element 0 (an enum, 4 bytes) is at offset 0 and element 1 (an
  `int64`) at offset 4.

### Slot types are strict

A temporary takes the type of its first write and keeps it (lesson 03). User types are
types like the others: once `r5` holds a `string`, writing a `Seconds` into it needs a
modifier. The easy way out is to give values of different types different slots, which
is what the program below does.

## Instructions of the day

| Form | Meaning |
|---|---|
| `Name : T` | in `.type`: an alias of `T` |
| `Name : enum { A = 0, B = 1 }` | an enum; values are `int32` |
| `Name : variant<1 : T, 2 : U>` | a variant of `T` and `U` |
| `Name : tuple<T, U>` | a tuple, held by value |
| `cast d, int32` / `cast d, Enum` | an enum to its number / a number to the enum (in place) |
| `istype d, T` | in place: `d` becomes `true` when the value in `d` is a `T` |
| `mov d, (T) s` | read slot `s` as a `T` (a variant's member, an untyped result) |
| `mov (T) [t + d], s` / `mov d, (T) [t + d]` | write / read the element at byte offset `d` of a by-value composite |
| `name : Type value` | in `.data`: a global of a user type |

## The program

`traffic.kqa` cycles a light four times, adds up how long each light stays on, then
prints two readings of different kinds:

```kqa
; traffic.kqa -- aliases, an enum, a variant and a tuple
.export main
.extern native io_println fn

.type
    Seconds : int64                                     ; an alias
    Light : enum { Red = 0, Green = 1, Yellow = 2 }     ; values are int32 numbers
    Reading : variant<1 : int32, 2 : string>            ; one of two kinds of value
    Step : tuple<Light, Seconds>                        ; a light and how long it lasts

.data
    start : Light 0                                     ; a global of an enum type

.text
    .fn say(s : string)
    .text
        mov r2, s
        calln r1, io_println, 1
        ret
    .end

    ; name(l): the name of a light
    .fn name(l : Light) -> string
    .text
        jeq l, 0, red                   ; compare with the members' numbers
        jeq l, 1, green
        mov r1, "yellow"
        ret r1
    red:
        mov r1, "red"
        ret r1
    green:
        mov r1, "green"
        ret r1
    .end

    ; next(l): Red -> Green -> Yellow -> Red
    .fn next(l : Light) -> Light
    .text
        mov r1, l
        cast r1, int32                  ; the enum as a plain number
        add r1, r1, 1
        mod r1, r1, 3
        cast r1, Light                  ; and back
        ret r1
    .end

    ; duration(l): how long a light stays on
    .fn duration(l : Light) -> Seconds
    .text
        mov (Seconds) r1, 30            ; r1 holds Seconds from here on
        jne l, 2, done
        mov r1, 5                       ; yellow is short
    done:
        ret r1
    .end

    ; describe(r): prints a Reading, whichever kind it holds
    .fn describe(r : Reading)
    .text
        mov r1, r
        istype r1, int32                ; is the active member an int32?
        jz r1, text
        mov (int32) r3, r               ; read the member as an int32
        cast r3, string
        callk r2, say, 1
        ret
    text:
        mov (string) r3, r              ; read the member as a string
        callk r2, say, 1
        ret
    .end

    .fn main()
    .local
        l : Light               ; slot 0
        i : int32               ; slot 1
        step : Step             ; slots 2-3: a tag slot and one payload slot
        total : Seconds         ; slot 4
    .text
        mov l, [start]
        mov i, 0
        mov total, 0
    loop:
        jge i, 4, report
        mov r6, l                       ; r5 = name(l)
        callk r5, name, 1
        mov r8, r5                      ; say(r5)
        callk r7, say, 1
        mov r10, l                      ; r9 = duration(l)
        callk r9, duration, 1
        mov (Light) [step + 0], l       ; step = (l, r9): element 0 at offset 0
        mov (Seconds) [step + 4], r9    ; element 1 at offset 4
        mov r13, (Seconds) [step + 4]
        add total, total, r13
        mov r12, l                      ; l = next(l)
        callk r11, next, 1
        mov l, r11
        add i, i, 1
        jmp loop
    report:
        mov (int32) r16, 65             ; a Reading holding an int32
        mov r15, (Reading) r16
        callk r14, describe, 1
        mov (string) r16, "done"        ; a Reading holding a string
        mov r15, (Reading) r16
        callk r14, describe, 1
        mov r17, total                  ; the total, as the exit status
        cast r17, int32
        halt r17
    .end
```

Walkthrough:

- `mov (Seconds) r1, 30` in `duration`: a bare integer literal would make `r1` an
  `int32`. The modifier makes it a `Seconds`, the type the function returns; the next
  `mov r1, 5` then loads a `Seconds` too.
- `jeq l, 0, red` compares the enum with a member's number. `cast r1, int32` turns the
  enum into a number for arithmetic; `cast r1, Light` turns it back.
- `describe` copies its parameter to `r1` before `istype`, because `istype` works in
  place: it replaces the slot's value with the answer.
- `mov r15, (Reading) r16` stores an `int32` (then a `string`) into a variant slot: the
  modifier says the value travels as a `Reading`. A bare immediate cannot be written
  into a variant (`mov v, 42` is refused, `KQA-E210`): go through a typed slot.
- `step` is a local tuple. Its value lives in the frame: slot 2 is its tag slot and slot
  3 holds its 12 bytes (a payload slot holds up to 16 bytes; lesson 12 explains the
  layout).
- `halt r17` exits with the total: 30 + 30 + 5 + 30.

## Build and run

```bash
kqa -s -o traffic.kqo traffic.kqa && kql traffic.kqo -o traffic.kqx -L $KOLOQ_STD_LIB --libs base --libs actor && kqvm traffic.kqx
echo $?
```

```text
red
green
yellow
red
65
done
95
```

## Look inside with `kqdis`

The listing starts with your types, exactly as declared:

```kqa
; traffic: an object disassembled by kqdis
.export main
.extern native io_println fn
.type
    Seconds : int64
    Light : enum { Red = 0, Green = 1, Yellow = 2 }
    Reading : variant<1 : int32, 2 : string>
    Step : tuple<Light, Seconds>
.data
    start : Light 0
```

and `next` shows the conversions:

```kqa
    .fn next(l : Light) -> Light
    .frame 2
    .text
        mov r1, l                                    ; 12: MOVE
        cast r1, int32                               ; 13: CAST
        add r1, r1, 1                                ; 14: ADDIK
        mod r1, r1, 3                                ; 15: MODIK
        cast r1, Light                               ; 16: CAST
        ret r1                                       ; 17: RET
    .end
```

`cast` is a single `CAST` instruction naming the target type; the arithmetic on the
`int32` is `ADDIK` and `MODIK`, the forms with a small constant.

## Exercises

1. Write `is_stop(l : Light) -> bool` that returns `true` for every light but Green,
   with one compare instruction.
2. Extend `Reading` with a third member, `3 : bool`, and make `describe` print it.

<details>
<summary>Solutions</summary>

1.

```kqa
    .fn is_stop(l : Light) -> bool
    .text
        ne r1, l, 1                     ; anything but Green means stop
        ret r1
    .end
```

`mov (Light) r1, 2` / `callk r0, is_stop, 1` gives `true`; with `1`, `false`.

2. Declare `Reading : variant<1 : int32, 2 : string, 3 : bool>` and test for `bool`
   before falling back to the string:

```kqa
    not_int:
        mov (Reading) r1, r
        istype r1, bool
        jz r1, text
        mov (bool) r3, r
        cast r3, string
        callk r2, say, 1
        ret
    text:
        mov (string) r3, r
        callk r2, say, 1
        ret
```

(with `jz r1, not_int` after the `int32` test). `mov (bool) r6, true` /
`mov r5, (Reading) r6` / `callk r4, describe, 1` prints `true`.

</details>

## Pitfalls

- **`cast` to an enum does not check the value**: `mov r4, 7` / `cast r4, Light` gives a
  `Light` whose number is 7, which no member has. Check the range yourself before the
  cast when the number comes from outside.
- **`cast` to `string` of an enum gives its number** (`"1"`), not the member's name: write
  a function like `name` when you need the name.
- **`istype` and `cast` work in place**: copy the value first if you still need it.
- **Reusing a slot for another type**: the assembler refuses it without a modifier
  (`KQA-E221`). Use a fresh slot.
- **Tuple offsets**: every element starts at a multiple of 4 bytes, whatever the size of
  the previous one.

## Summary

- `.type` names your types: aliases, enums, variants, tuples, function types (and
  structs, arrays and classes, coming next).
- An enum is an `int32` with a type; `cast` converts both ways without checking.
- A variant holds one member; `istype` tests it, `mov d, (T) s` reads it.
- A tuple is a by-value group of elements at 4-byte-aligned offsets.

Next, [lesson 12](12-structs-fields.md) builds structs, reaches their fields by name and
by offset, and works with addresses and globals.
