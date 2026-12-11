# 16. Arrays

An array is a heap object holding elements of one type. Its type is declared in `.type`
([5.9](05-user-defined-types.md#59-arrays)): `array<T, 0>` grows, `array<T, N>` has `N`
elements. A slot of an array type holds a reference to the array.

## 16.1 The instructions

| Instruction | Effect | Operation |
|---|---|---|
| `newarr d, T, n` | a new array of the array type `T` with `n` elements, set to zero | `NEWARR` |
| `len d, a` | the number of elements (`int64`) | `LEN` |
| `cap d, a` | the capacity (`int64`) | `CAP` |
| `geti d, a, i` | `d = a[i]` | `GETI` |
| `seti a, i, v` | `a[i] = v` | `SETI` |
| `push a, v` | appends `v` | `APUSH` |
| `pop d, a` | removes the last element into `d` | `APOP` |
| `insert a, i, v` | inserts `v` at index `i`, moving the following elements | `AINSERT` |
| `remove a, i` | removes the element at index `i` | `AREMOVE` |
| `aclone d, s` | a new array with the elements of `s` | `ACLONE` |
| `acopy d, s` | copies the elements of `s` into `d`; `d`'s length becomes `s`'s | `ACOPY` |
| `getrange d, a, from, to` | a new array with the elements `from` … `to - 1` of `a` | `AGETRANGE` + an extension word |
| `setrange a, from, to, s` | `a[from … to - 1]` = the first `to - from` elements of `s` | `ASETRANGE` + an extension word |
| `itemaddr d, a, i` | the address of element `i` (a `ptr`) | `AITEMADDR` |

Every operand is a slot: an index or a length is written into a slot first. Indexes and
lengths are integers (`int64` by convention). `geti` and `pop` type `d` by the element type
of the array type; `len` and `cap` give an `int64`.

`getrange` and `setrange` have four operands: the instruction word holds three slots and an
extension word holds the fourth.

## 16.2 Rules

- **The length operand of `newarr` must not be in slot 0.** The instruction reads its
  third slot number 0 as "the array type's own size": a dynamic array then gets 0
  elements, a fixed one its `N`. Keep the length in a slot above 0.
- A new dynamic array has a capacity of at least 4; `push` and `insert` grow it. A fixed
  array does not grow: `push` or `insert` on it is a fault.
- `geti`, `seti` and `itemaddr` outside the array, `pop` on an empty array, and a `getrange`
  outside the array throw `koloq_index_out_of_bounds_exception`; an operation on a null array reference throws
  `koloq_null_pointer_exception`.
- `insert`, `remove` and `setrange` outside the array, and an `acopy` between
  arrays of different element types or into too small a capacity, are faults: `kqvm` stops
  the program.
- An element of a struct or tuple type is stored by value in the array: `push a, s` copies
  the payload of `s`, `geti s, a, i` copies it back into the slots of `s`.
- `aclone` copies the elements as they are: references are shared. `clone`
  ([15.7](15-objects-and-fields.md#157-clone)) copies deeply.

## 16.3 An example

```kqa
; arrays.kqa: building, slicing and copying arrays
.export main
.extern native io_println fn
.extern native convert_to_radix fn

.type
    Ints : array<int64, 0>
    Vec  : struct { x : int32, y : int32 }
    Vecs : array<Vec, 0>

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
        a : Ints
        b : Ints
        vs : Vecs
        v : Vec
        i : int64
    .text
        mov   (int64) r10, 0
        newarr a, Ints, r10                 ; a = []
        mov   i, 1
    fill:
        jgt   i, 5, filled
        push  a, i                          ; a = [1, 2, 3, 4, 5]
        add   i, i, 1
        jmp   fill
    filled:
        mov   (int64) r11, 1
        mov   (int64) r12, 4
        getrange b, a, r11, r12             ; b = [2, 3, 4]
        len   r21, b
        callk r20, show, 1                  ; 3
        mov   (int64) r13, 2
        geti  r21, b, r13
        callk r20, show, 1                  ; 4
        mov   (int64) r14, 99
        insert a, r11, r14                  ; a = [1, 99, 2, 3, 4, 5]
        pop   r21, a                        ; 5
        callk r20, show, 1
        geti  r21, a, r11
        callk r20, show, 1                  ; 99
        itemaddr r15, a, r11
        mov   r21, (int64) [r15 + 0]        ; the element through its address
        callk r20, show, 1                  ; 99
        newarr vs, Vecs, r10
        mov   [v.x], 7
        mov   [v.y], 8
        push  vs, v                         ; the struct's bytes are copied
        mov   [v.x], 0
        mov   (int64) r16, 0
        geti  v, vs, r16
        mov   r17, [v.x]
        mov   (int64) r21, (int32) r17
        callk r20, show, 1                  ; 7
        mov   (int64) r22, 0
        halt  r22
    .end
```

```text
3
4
5
99
99
7
```
