# 7. Slot Types and Typed Instructions

The instructions of KQA are generic: one `add` for every numeric type, one `jlt` for every
comparable type. The assembler knows the type of every slot and chooses the typed
operation from it. This chapter gives the rules.

## 7.1 The type of a slot

| Slot | Its type |
|---|---|
| a parameter, a local | the declared type, for the whole function |
| a temporary `r<k>` | the type of **the first instruction that writes it**, in text order |

The text order is the order of the lines, not the order in which the program runs: a
temporary written as an `int32` on line 10 is an `int32` on line 50, even when a jump
reaches line 50 without passing line 10.

```kqa
        mov   r3, 5                 ; r3 : int32 from here on
        mov   r4, "five"            ; r4 : string
        add   r5, r3, 1             ; r5 : int32, the type of the left operand
        len   r6, r4                ; r6 : int64, the type len produces
```

A later write of another type is an error (`KQA-E221`):

```text
example.kqa:7:13: error[KQA-E221]: `r0` is int32 since line 5, written here as float64
   7 |         mov r0, r1
     |             ^^
   help: retype it with a modifier: `(float64) r0`
```

## 7.2 Compatible types

A slot accepts a value of its own type or of a type of the same **class**:

| Class | Types |
|---|---|
| 32-bit integers | `int32`, `uint32`, `int8`, `int16`, `uint8`, `uint16`, `bool`, `char`, `wchar`, enums |
| 64-bit integers | `int64`, `uint64` |
| floats | `float64`, `float32` |
| strings | `string`, `string<N>` |
| references | classes, actor classes, arrays, pointers, futures, function types, `ptr` |
| composites | each struct or tuple type is its own class |

Two references are always compatible: a `Dog` may be written into an `Animal` slot (or
into a `ptr` slot); the assembler does not check the class hierarchy, and the slot's tag
carries the object's own class at run time.

## 7.3 Type modifiers

`(T)` before a slot operand states the type of that slot **from this instruction on**:

```kqa
        mov   (int64) r7, 0         ; r7 : int64 (an untyped temporary, typed here)
        mov   (float64) r3, r9      ; r3 was an int32: it becomes a float64 here
        mov   r5, (string) r1       ; r1 read as a string
```

A modifier changes the assembler's view of the slot; it converts nothing. To change a
value's representation, an integer into a float for instance, use `cast`
([10.6](10-arithmetic-operations.md#106-conversions)). A modifier on a slot whose value
has another class reads wrong bits.

`T` is a primitive type or a type declared in `.type` (`(Vec) r31`, `(Counter) r3`).

## 7.4 Results the assembler cannot type

Some instructions write a value whose type the assembler does not know:

- `calln`: the result of a native function;
- `callk` of an external function (`.extern … fn`);
- `callr` and `callm`: a call through a value or a virtual method;
- `geti` and `pop` on an array whose type is not an array type of the file;
- `future_wait`;
- `stream_next` and `stream_next_within` on a `future` alone (on a stream type, the
  value takes its element type).

Their destination stays untyped when it is a temporary written there for the first time.
Reading it then needs a modifier (`KQA-E221`):

```kqa
        calln r1, convert_to_radix, 2
        mov   r5, (string) r1       ; without (string): "`r1` is read before any write typed it"
```

The result of a `callk` of a function of the same file takes the function's declared
result type.

## 7.5 What each instruction writes

| Instruction | Type of the destination |
|---|---|
| `mov d, s` | the type of `s` (a field: the field's type; a global: the global's type; a function name: `ptr`) |
| `mov d, literal` | the destination's type, or the literal's ([4.3](04-data-types.md#43-the-type-of-an-immediate)) |
| arithmetic, bits, `neg`, `not` | the type of the first source operand |
| `eq` … `ge`, `ltu`, `leu`, `isnil`, `isa` | `bool` |
| `istype`, `isfrom` (in place) | `bool` |
| `cast d, T` (in place) | `T` |
| `narrow d, s, T` | `T` |
| `newobj d, T`, `newarr d, T, n` | `T` |
| `len`, `cap`, `str_len`, `str_mem` | `int64` |
| `str_cmp` | `int32` |
| `str_get` | `wchar` |
| `newstr`, `str_cat`, `str_copy` | `string` |
| `str_slice`, `getrange`, `clone`, `aclone` | the type of the source |
| `geti`, `pop` | the element type of the array |
| `lea`, `itemaddr`, `exc` | `ptr` |
| `actor_self`, `actor_sender` | an actor reference |
| `actor_has_timer` | `bool` |
| `actor_spawn d, T, n` | `T` |
| `callk` of a function of the file | its result type |

## 7.6 Choosing the typed operation

The class of the operands chooses the operation:

| Mnemonic | 32-bit integers | 64-bit integers | floats | strings | references |
|---|---|---|---|---|---|
| `add` `sub` `mul` `div` `mod` | `ADDI` … | `ADDL` … | `ADDF` … | — | — |
| `div` `mod` on an unsigned type | `DIVU32` `MODU32` | `DIVU64` `MODU64` | — | — | — |
| `and` `or` `xor` `shl` `shr` `shru` `not` | `ANDI` … | `ANDL` … | — | — | — |
| `eq` `ne` | `EQI` `NEI` | `EQI` `NEI` | `EQF` `NEF` | `EQR` `NER` (by content) | `EQR` `NER` |
| `lt` `le` | `LTI` `LEI` (`LTU` `LEU` when unsigned) | the same | `LTF` `LEF` | `LTS` `LES` | — |
| `jeq` `jne` | `JEQI` `JNEI` | the same | `JEQF` `JNEF` | `JEQR` `JNER` | `JEQR` `JNER` |
| `jlt` `jle` | `JLTI` `JLEI` (`JLTU` `JLEU` when unsigned) | the same | `JLTF` `JLEF` | — | — |

- The two operands of an arithmetic, bitwise or comparison instruction belong to one
  class; there is no implicit widening (`KQA-E222`: "`add`: int32 and int64 do not mix
  (write the conversion)").
- An immediate right operand that fits in a signed byte (−128 … 127) selects the
  constant form of the operation (`ADDIK`, `JLTIK`), when the operation has one; otherwise
  the assembler loads the immediate into a scratch slot
  ([9.3](09-move-operations.md#93-immediates)).
- `gt` and `ge` are `lt` and `le` with the operands swapped; against a small constant the
  jumps have their own operations, `JGTIK` and `JGEIK`.
- An operation that has no form for the class is an error (`KQA-E222`: "`add` takes
  integers or floats").

## 7.7 Narrow types

The 32-bit integer operations compute on 32 bits, and the float operations in double
precision. When the destination of an arithmetic or bitwise instruction is `int8`,
`int16`, `uint8`, `uint16`, `uint32` or `float32`, the assembler follows the instruction
with `narrow d, d, T`, which wraps the value to the width of `T` (or rounds it to single
precision):

```kqa
        mov   c, 100                ; c : int8
        add   c, c, 100             ; ADDIK, then NARROW: c = -56
```

`narrow d, s, T` can also be written by hand.

## 7.8 An example

```kqa
; types.kqa: typing temporaries, reading an untyped result, retyping
.export main
.extern native io_println fn
.extern native convert_to_radix fn

.text
    .fn main()
    .local
        c : int8
    .text
        mov   r1, 6                 ; r1 : int32
        mul   r1, r1, 7             ; MULIK
        mov   (int64) r3, (int32) r1
        mov   r4, 10                ; the radix
        calln r2, convert_to_radix, 2
        mov   r6, (string) r2       ; the native's result, read as a string
        calln r5, io_println, 1
        mov   c, 100
        add   c, c, 100             ; wraps to int8
        mov   (int64) r3, (int8) c
        mov   r4, 10
        calln r2, convert_to_radix, 2
        mov   r6, (string) r2
        calln r5, io_println, 1
        mov   (int64) r7, 0
        halt  r7
    .end
```

```text
42
-56
```
