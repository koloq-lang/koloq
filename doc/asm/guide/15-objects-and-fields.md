# 15. Objects and Fields

## 15.1 Creating an object

`newobj d, T` allocates an instance of the class `T` on the heap, sets its fields to zero
and its table of virtual methods, and writes a reference to it into `d` (`NEWOBJ`). `d`
takes the type `T`.

```kqa
        newobj b, Box
```

A struct held by value needs no `newobj`: a local or a parameter of a struct type is its
storage ([3.2](03-frames-and-slots.md#32-composites-by-value)). `newobj` on a struct type
allocates a heap block for it.

## 15.2 Fields by name

`[p.x]` names the field `x` of the value in slot `p`:

```kqa
        mov   [b.count], r3         ; write
        mov   r4, [b.count]         ; read: r4 takes the field's type
        mov   [p.x], 3              ; an immediate goes through a scratch slot
```

- When `p` holds a reference to an object (a class, or a pointer to a struct), the
  operation is `GETF` / `SETF`.
- When `p` is a struct held by value in the frame, it is `SGETF` / `SSETF`: the field is
  read from or written to the payload slots of `p`.

`p` is a parameter, a local or a typed temporary (`[r8.v]`) whose type declares the field,
a parent's field included (`KQA-E204`: "Point has no field `z`"). A field by name takes no
displacement (`KQA-E106`). The base of a field is a slot: a field of a field is reached in
two steps.

A tuple's elements are named by their rank, as `kqdis` writes them:

```kqa
        mov   [t.0], r2             ; the first element of the tuple t
        mov   (int64) r3, [t.1]
```

**Through a pointer.** A slot of a type `ptr<T>`, where `T` is a class, a struct or a tuple,
reaches the fields of `T`: `[p.x]` names the field `x` of `T`, and `(U) [p + d]` the bytes at
offset `d` of `T` (any `T`). The pointer type is one of `.type` (`ptr#1 : ptr<Node>`), so that
the slot keeps the type it points to: `mov (ptr#1) r5, [e.cause]`, then `mov r6, [r5.message]`.
The table records the field as `T`'s, the access goes through the address (`getf`, `setf`).

**A class of another unit.** The unit does not know the layout of an external type
(`.extern koloq_exception type`), nor where the fields of a class that extends one start.
Its fields are still named, and the **linker** places them, by their name, in the type
it links with:

```kqa
        mov   [e.message], r4               ; the value's type is the field's: string
        mov   (string) r5, [e.message]      ; a read says the type on its destination
        mov   [e.code], 7                   ; a field of the class itself, placed after its parent's
```

- A field the class has from the external type takes its type from the access: the
  destination's `(T)` or type for a read, the value's for a write (`KQA-E109` when neither
  says it).
- The link fails when the type has no such field ("Oops has no field `nosuch`") or when it
  has another type ("the field `message` of Oops is string, the unit names it as int32").

**What an external type is.** `.extern T type` may end with what `T` is in the unit that
defines it: a kind (`struct`, `enum`, `flags enum`, `class`, `actor class`, `interface`,
`actor interface`), or, when `T` is an alias of any other type, the type it names -- a base type
(`.extern UserId type int32`), a composite type written in place as in `.type`
(`array<T, n>`, `tuple<…>`, `fn(…) -> T`, `future<T>`, `ptr<T>`), or the type of an earlier
`.extern` line. A type written in place names only base types and types of earlier
`.extern` lines, so that every type is declared before it is used
([Chapter 5](05-user-defined-types.md)); it stands for the unit's type of that shape.
Without either, `T` is taken for a class. A `struct` or an enum said so is used by
value; an alias is read as the type it names by every instruction. The object keeps what
the line says (the kind, or the alias and the id of the type it names), and the link fails
when the definition differs: another kind (`KQL-E001`), or an alias of a type of another
shape (`KQL-E002`), the linker's codes ([`kql`](../../tools/spec/kql.md)).

```kqa
.extern UserId type int32
.extern Point type struct
.extern Logger type actor interface
.extern stack_trace_entry type struct
.extern stack_trace type array<stack_trace_entry, 0>
```

## 15.3 Fields by offset

`(T) [p + d]` names the bytes at offset `d` of the object or struct `p`, read or written as
the type `T`:

```kqa
        mov   (int64) [s + 8], r4           ; the first field of a class without parents
        mov   r13, (int64) [r18 + 0]        ; through an address (itemaddr, lea)
```

- The modifier is required (`KQA-E109`: "a field by offset needs its type").
- The operand is one slot and one non-negative integer (`KQA-E106`, `KQA-E209`).
- This is the way to reach the bytes behind an address from `lea` or `itemaddr`. On a
  class of another unit, prefer the name (15.2): an offset written by hand is not checked
  against the type the program is linked with.

Offsets follow the layouts of [Chapter 5](05-user-defined-types.md): a class's first own
field is at 8, a struct's at 0, each field at the next multiple of 4.

## 15.4 The fields table

A field operand does not hold an offset. Each function has a block in the module's
**fields table**, one entry per distinct field it names (owner type, name, offset, type),
in order of first use; the instruction holds the entry's index in that block. `GETF d, p, F`
reads the entry `F` of the running function's block; an index above 255 uses `GETFX` /
`SETFX` (`SGETFX` / `SSETFX` by value) and an extension word holding the index. The
assembler chooses the form; the linker merges the tables of the units and moves each
function's block, without touching the instructions. A field by offset gets an entry too,
with no name.

## 15.5 Methods

```kqa
        mov   r3, d                         ; self in d+1
        callm r2, Animal.speak, 1           ; virtual
        callk r4, Animal@who, 1             ; direct
```

See [Chapter 14](14-calls.md) for `callm`, `callb` and the direct call by `Class@method`.

## 15.6 Type tests and casts

| Instruction | Effect |
|---|---|
| `istype s, T` | in place: `s` becomes `true` when its object is exactly of class `T` |
| `isfrom s, T` | in place: `s` becomes `true` when its object is of class `T` or derives from it |
| `isa d, s, t` | `d = true` when the object in `s` is of the type whose id is in slot `t` |
| `cast s, T` | in place: `s` converted to `T`; a class cast checks the object's class ([10.6](10-arithmetic-operations.md#106-conversions)) |

`istype` and `isfrom` overwrite their operand with the `bool`: test a copy of the
reference when it is still needed. `T` is a type of `.type` or an `.extern … type`
(`KQA-E216`).

## 15.7 `clone`

`clone d, s` writes into `d` a deep copy of the object in `s`: a new object, whose fields
are copies of the original's.

## 15.8 `memcpy`

`memcpy d, s, n` copies `n` bytes (the value of slot `n`) from the address in `s` to the
address in `d`. With `lea`, it copies the bytes of one struct into another:

```kqa
        lea    r20, v
        lea    r21, w
        mov    (int64) r22, 12
        memcpy r21, r20, r22                ; w = v (12 bytes)
```

## 15.9 An example

```kqa
; objects.kqa: fields by name and by offset, type tests, clone
.export main
.extern native io_println fn
.extern native convert_to_radix fn

.type
    Animal : class { private legs : int32, private name : string }
    Dog    : class extends Animal { private good : bool }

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
        d : Dog
        e : Dog
    .text
        newobj d, Dog
        mov   [d.legs], 4                   ; a parent's field, by name
        mov   [d.name], "rex"
        mov   r10, (int32) [d + 8]          ; legs, by offset
        mov   (int64) r21, (int32) r10
        callk r20, show, 1
        clone e, d                          ; a copy
        mov   [e.legs], 3
        mov   r10, [d.legs]                 ; the original is unchanged
        mov   (int64) r21, (int32) r10
        callk r20, show, 1
        mov   r11, d
        isfrom r11, Animal                  ; a Dog derives from Animal
        mov   (int64) r21, (bool) r11
        callk r20, show, 1
        mov   r12, d
        istype r12, Animal                  ; but is not exactly an Animal
        mov   (int64) r21, (bool) r12
        callk r20, show, 1
        mov   r15, [e.name]                 ; the copy has its own name field
        calln r14, io_println, 1
        mov   (int64) r22, 0
        halt  r22
    .end
```

```text
4
4
1
0
rex
```
