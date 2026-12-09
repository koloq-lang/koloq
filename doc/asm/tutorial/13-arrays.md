# Lesson 13: Arrays

An array holds any number of values of one type. In this lesson you create arrays, grow
and shrink them, read and write elements, take slices, make copies, and store structs in
them.

## What you will learn

- Declaring an array type: `array<T, 0>` (dynamic) and `array<T, N>` (fixed length).
- Creating an array with `newarr`, and `len` / `cap`.
- Reading and writing elements with `geti` / `seti`.
- Growing and shrinking: `push`, `pop`, `insert`, `remove`.
- Ranges and copies: `getrange`, `setrange`, `aclone`, `acopy`.
- Arrays of structs, and `itemaddr` to change an element in place.
- What happens with an index out of range.

## The idea

An array lives on the heap, managed by the machine (it is freed by the garbage collector
when nothing refers to it). A slot of an array type holds a **reference** to it. So:

- `mov b, a` makes `b` refer to the **same** array as `a`: a change through `b` is
  visible through `a`.
- Passing an array to a function passes the reference: the callee can change the
  caller's array.
- `aclone` makes an independent copy.

Array types are declared in `.type`. The second parameter is a fixed length, `0` for a
dynamic array:

```kqa
.type
    Ints : array<int64, 0>      ; dynamic: grows with push and insert
    Five : array<int32, 5>      ; fixed: five elements
```

`newarr d, Type, s` creates an array of the type `Type` with the length in slot `s` (an
`int64`); its elements start at zero (empty strings, zero numbers). The length must be in
a slot: an immediate is refused. A dynamic array created with length 0 starts empty, with
room for a few elements (`cap`); `push` grows it as needed.

Indexes start at 0. Lengths are `int64` (what `len` returns), and this tutorial keeps
indexes in `int64` slots too. `geti d, a, i` types `d` by the element type of
`a`, so the result is ready to use.

## Instructions of the day

| Form | Meaning |
|---|---|
| `newarr d, Type, s` | `d` = a new array of `Type` with `s` elements |
| `len d, a` / `cap d, a` | the length / the capacity of `a` (`int64`) |
| `geti d, a, i` | `d = a[i]` |
| `seti a, i, v` | `a[i] = v` |
| `push a, v` | append `v` |
| `pop d, a` | `d` = the last element, removed |
| `insert a, i, v` | insert `v` at index `i`, shifting the rest up |
| `remove a, i` | remove the element at `i`, shifting the rest down |
| `getrange d, a, from, to` | `d` = a new array with `a[from]` … `a[to - 1]` |
| `setrange a, from, to, s` | overwrite `a[from]` … `a[to - 1]` with the elements of `s` |
| `aclone d, a` | `d` = a copy of `a` |
| `acopy d, s` | copy the elements of `s` into the existing array `d` |
| `clone d, s` | a deep copy of any value (arrays inside it are copied too) |
| `itemaddr d, a, i` | `d` = the address of `a[i]` (for arrays of structs) |

`index out of range` is an exception, `OutOfBoundException`; lesson 18 shows how to
catch it.

## The program: a list of scores

```kqa
; scores.kqa -- dynamic arrays: build, edit, slice, copy, sum
.export main
.extern native io_println fn

.type
    Ints : array<int64, 0>      ; a dynamic array of int64 (0: no fixed size)

.text
    .fn show(n : int64)
    .text
        mov r2, n
        cast r2, string
        calln r1, io_println, 1
        ret
    .end

    ; print_all(a): the elements on one line, separated by spaces
    .fn print_all(a : Ints)
    .local
        i : int64
        n : int64
        line : string
    .text
        len n, a
        mov i, 0
        mov line, ""
    loop:
        jge i, n, done
        jeq i, 0, first
        mov (string) r5, " "    ; a space before every element but the first
        str_cat line, line, r5
    first:
        geti r4, a, i           ; r4 = a[i], typed int64 by the array type
        cast r4, string
        str_cat line, line, r4
        add i, i, 1
        jmp loop
    done:
        mov r7, line
        calln r6, io_println, 1
        ret
    .end

    ; sum(a): the total of the elements
    .fn sum(a : Ints) -> int64
    .local
        i : int64
        n : int64
        total : int64
    .text
        len n, a
        mov i, 0
        mov total, 0
    loop:
        jge i, n, done
        geti r4, a, i
        add total, total, r4
        add i, i, 1
        jmp loop
    done:
        ret total
    .end

    .fn main()
    .local
        a : Ints
        b : Ints
        c : Ints
        k : int64
    .text
        ; a = [10, 20, 30, 40]
        mov (int64) r4, 0
        newarr a, Ints, r4              ; an empty array
        mov k, 10
    fill:
        jgt k, 40, filled
        push a, k                       ; append
        add k, k, 10
        jmp fill
    filled:
        mov r6, a
        callk r5, print_all, 1          ; 10 20 30 40

        ; edit in place: a[1] = 25; insert 5 at the front; remove index 4
        mov (int64) r7, 1
        mov (int64) r8, 25
        seti a, r7, r8
        mov (int64) r7, 0
        mov (int64) r8, 5
        insert a, r7, r8
        mov (int64) r7, 4
        remove a, r7
        mov r6, a
        callk r5, print_all, 1          ; 5 10 25 30
        pop r9, a                       ; take the last one off
        mov r11, r9
        callk r10, show, 1              ; 30
        len r11, a
        callk r10, show, 1              ; 3

        ; a slice: b = a[1 : 3]
        mov (int64) r7, 1
        mov (int64) r8, 3
        getrange b, a, r7, r8
        mov r6, b
        callk r5, print_all, 1          ; 10 25

        ; a copy is independent: change c, a stays the same
        aclone c, a
        mov (int64) r7, 0
        mov (int64) r8, 99
        seti c, r7, r8
        mov r6, c
        callk r5, print_all, 1          ; 99 10 25
        mov r6, a
        callk r5, print_all, 1          ; 5 10 25

        ; overwrite a range: a[0 : 2] = b
        mov (int64) r7, 0
        mov (int64) r8, 2
        setrange a, r7, r8, b
        mov r6, a
        callk r5, print_all, 1          ; 10 25 25

        mov r13, a
        callk r12, sum, 1
        mov r11, r12
        callk r10, show, 1              ; 60
        mov r14, 0
        halt r14
    .end
```

Walkthrough:

- `newarr a, Ints, r4` with `r4 = 0`: an empty array. `push a, k` appends a copy of `k`.
- `seti`, `insert` and `remove` take their index (and value) in slots: `mov (int64) r7, 1`
  makes an `int64` index. The `seti` value must have the element type, hence
  `mov (int64) r8, 25`.
- `pop r9, a` both returns the last element and removes it: the length drops to 3.
- `getrange b, a, 1, 3` takes the elements at indexes 1 and 2: the end is excluded.
- `aclone c, a` gives `c` its own array; writing `c[0]` leaves `a` alone.
- `setrange a, 0, 2, b` replaces `a[0]` and `a[1]` with the two elements of `b`.
- `print_all` builds its line with `str_cat` (lesson 07) and `cast r4, string` (lesson
  02).

## Build and run

```bash
kqa -s -o scores.kqo scores.kqa && kql scores.kqo -o scores.kqx -L $KOLOQ_STD_LIB --libs base --libs actor && kqvm scores.kqx
```

```text
10 20 30 40
5 10 25 30
30
3
10 25
99 10 25
5 10 25
10 25 25
60
```

## The program: an array of structs

Elements can be structs (lesson 12). They are stored by value inside the array: `push`
copies the struct in, `geti` copies it out. To change one field of an element without
copying it out and back, take the element's address with `itemaddr` and write through it.

```kqa
; points.kqa -- an array of structs, and an element changed in place
.export main
.extern native io_println fn

.type
    Point : struct { x : int32, y : int32 }
    Points : array<Point, 0>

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
        path : Points           ; slot 0
        p : Point               ; slots 1-2
        k : int32               ; slot 3
    .text
        mov (int64) r4, 0
        newarr path, Points, r4
        mov k, 0
    fill:                               ; path = [(0,0), (1,2), (2,4)]
        jge k, 3, filled
        mov [p.x], k
        mul r5, k, 2
        mov [p.y], r5
        push path, p                    ; the struct is copied into the array
        add k, k, 1
        jmp fill
    filled:
        ; read an element: a copy of the struct
        mov (int64) r6, 2
        geti p, path, r6                ; p = path[2]
        mov r7, [p.y]
        cast r7, int64
        mov r9, r7
        callk r8, show, 1               ; 4

        ; change an element in place, through its address
        mov (int64) r6, 1
        itemaddr r10, path, r6          ; r10 = the address of path[1]
        mov (int32) [r10 + 4], 100      ; path[1].y = 100
        geti p, path, r6
        mov (int32) r7, [p.y]
        cast r7, int64
        mov r9, r7
        callk r8, show, 1               ; 100

        ; changing the copy p does not change the array
        mov [p.y], 7
        geti p, path, r6
        mov (int32) r7, [p.y]
        cast r7, int64
        mov r9, r7
        callk r8, show, 1               ; 100
        mov r11, 0
        halt r11
    .end
```

```bash
kqa -s -o points.kqo points.kqa && kql points.kqo -o points.kqx -L $KOLOQ_STD_LIB --libs base --libs actor && kqvm points.kqx
```

```text
4
100
100
```

`y` is at offset 4 of a `Point` (lesson 12), so `(int32) [r10 + 4]` is `path[1].y`.

## Look inside with `kqdis`

Every array operation is one instruction:

```kqa
        newarr a, Ints, r4                           ; 31: NEWARR
        push a, k                                    ; 34: APUSH
        seti a, r7, r8                               ; 41: SETI
        insert a, r7, r8                             ; 44: AINSERT
        remove a, r7                                 ; 46: AREMOVE
        pop (int64) r9, a                            ; 49: APOP
        getrange b, a, r7, r8                        ; 56: AGETRANGE
        aclone c, a                                  ; 60: ACLONE
        setrange a, r7, r8, b                        ; 70: ASETRANGE
```

`getrange` and `setrange` have four operands; an instruction word holds three, so the
assembler adds an extension word after them (`AGETRANGE` at 56, the next instruction at
58). In `points`, `itemaddr` is `AITEMADDR`, and the write through the address is a
`SETF`.

## Index out of range

```kqa
.export main
.type
    Ints : array<int64, 0>
.text
    .fn main()
    .local
        a : Ints
    .text
        mov (int64) r1, 3
        newarr a, Ints, r1              ; three elements, all 0
        mov (int64) r2, 3
        geti r3, a, r2                  ; a[3]: one past the end
        mov r4, 0
        halt r4
    .end
```

```text
kqvm: oob.kqx: uncaught OutOfBoundException: index 3 out of bounds for length 3
kqvm: fault at opcode 0xBB in main at word 3 (oob.kqx)
```

The exit status is 1. The machine checks every index; an exception nobody catches stops
the program with this report.

## Exercises

1. Write `largest(a : Ints) -> int64` returning the largest element of a non-empty
   array, and try it on `[8, 42, 15]`.
2. Make `c` a copy of `a` with `acopy` instead of `aclone`. What must `c` be first?

<details>
<summary>Solutions</summary>

1.

```kqa
    .fn largest(a : Ints) -> int64
    .local
        i : int64
        n : int64
        best : int64
    .text
        len n, a
        mov (int64) r4, 0
        geti best, a, r4
        mov i, 1
    loop:
        jge i, n, done
        geti r5, a, i
        jle r5, best, next
        mov best, r5
    next:
        add i, i, 1
        jmp loop
    done:
        ret best
    .end
```

It returns `42`.

2. `acopy` copies into an existing array, so `c` must exist with enough elements:

```kqa
        len r8, a
        newarr c, Ints, r8              ; as many elements as a
        acopy c, a                      ; copy a's elements into c
```

</details>

## Pitfalls

- **`mov b, a` does not copy the array**: both slots refer to the same array. Use
  `aclone` (or `clone`) for a copy.
- **A constant length in `newarr`**: `newarr a, Ints, 0` is refused (`KQA-E219`); put the
  length in an `int64` slot.
- **The end of a range is excluded**: `getrange b, a, 1, 3` gives two elements.
- **`geti` on a struct array copies**: change the copy and the array is unchanged; use
  `itemaddr` to write in place.

## Summary

- `array<T, 0>` is a dynamic array, `array<T, N>` a fixed one; `newarr` creates both.
- A slot holds a reference: `mov` shares, `aclone`/`clone` copy.
- `geti`/`seti` read and write; `push`/`pop`/`insert`/`remove` resize; `getrange`/
  `setrange` work on ranges; `itemaddr` addresses an element.
- Indexes are checked: a bad one throws `OutOfBoundException`.

Next, [lesson 14](14-classes-instances.md) moves from structs held by value to objects
on the heap: classes.
