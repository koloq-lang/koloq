# Appendix A — Opcode Reference

The VM has 180 operations. The assembler writes them from generic mnemonics and the types
of the slots ([Chapter 7](07-slot-types.md)); `kqdis` prints the operation's name at the end
of each line of a listing. The source of this table is the opcode table of the toolchain,
[`opcodes.md`](../../format/opcodes.md); the instruction forms are in
[24.3](24-file-formats.md#243-instruction-words).

Operand letters: `s` a slot, `k` a signed 8-bit constant, `K` an index into the function's
constants, `f` a function, `m` a slot of a table of virtual methods, `N` a native, `g` a
global, `F` a field of the function's block of the fields table, `t` a type (an index into
`K[]`), `J` a jump offset (8 bits in `C`, 16 bits in `sBx`), `n` a count, `T` a try region,
`i` an import. "+ iAx" marks an instruction followed by an extension word.

In the KQA column, `d` is the destination slot, `a`, `b`, `s` source slots, `k` a constant
from −128 to 127, `T` a type, `C.m` a method, `[g]` a global, `[p.x]` a field by name or by
offset. A dash marks an operation the assembler does not write: the Koloq compiler emits
it (`I2F`, `F2I`), or the linker does (`CALLX`, for the functions a program imports
from a dynamic library).

The ranges leave room between families; an opcode outside them is invalid.

## Moves and loads (`0x00`–`0x09`)

| Opcode | Operation | Form | Operands | KQA | Effect |
|---|---|---|---|---|---|
| `0x00` | `MOVE` | iABC | `s s` | `mov d, s` | R[A] = R[B]; a composite copies all its slots |
| `0x01` | `LOADI` | iAsBx | `s sBx` | `mov d, imm` | R[A] = sBx (an integer in -32767..32768; typed by the destination) |
| `0x02` | `LOADK` | iABx | `s K` | `mov d, imm` | R[A] = K[Bx] (an integer, a float, a string of the pool, a typed null) |
| `0x03` | `LOADG` | iABx | `s g` | `mov d, [g]` | R[A] = global Bx (the merged globals table) |
| `0x04` | `STOREG` | iABx | `s g` | `mov [g], s` | global Bx = R[A] |
| `0x05` | `LOADFN` | iABx | `s f` | `mov d, f` | R[A] = a reference to function Bx |
| `0x06` | `LEA` | iABC | `s s` | `lea d, s` | R[A] = the address of slot B's payload (a composite's fields) |
| `0x07` | `LEAG` | iABx | `s g` | `lea d, [g]` | R[A] = the address of global Bx |
| `0x08` | `EXC` | iABC | `s` | `exc d` | R[A] = the exception being handled |
| `0x09` | `NARROW` | iABC | `s s t` | `narrow d, s, T` | R[A] = R[B] wrapped into the narrow type t (int8, int16, uint8, uint16, uint32, float32) |

## Wide constant forms (`0x10`–`0x1B`)

Each is the instruction of the same mnemonic whose constant index is above 255: the index is
in the extension word that follows, and `B` holds what the short form holds in `C`. The
assembler and the compiler choose the wide form; KQA writes it as the short one.

| Opcode | Operation | Form | Operands | KQA | Effect |
|---|---|---|---|---|---|
| `0x10` | `NEWARRX` | iABC | `s s` | as the short form | + iAx: as `NEWARR`, the array type's `K` index; B the length slot (0: the fixed size) |
| `0x11` | `ASPAWNX` | iABC | `s n` | as the short form | + iAx: as `ASPAWN` |
| `0x12` | `ASPAWNPX` | iABC | `s n` | as the short form | + iAx: as `ASPAWNP` |
| `0x13` | `ASPAWNWX` | iABC | `s n` | as the short form | + iAx: as `ASPAWNW` |
| `0x14` | `ACALLX` | iABC | `s n` | as the short form | + iAx: as `ACALL` |
| `0x15` | `ACALLWX` | iABC | `s n` | as the short form | + iAx: as `ACALLW` |
| `0x16` | `ACALLAX` | iABC | `s n` | as the short form | + iAx: as `ACALLA` |
| `0x17` | `ACALLWWX` | iABC | `s n` | as the short form | + iAx: as `ACALLWW` |
| `0x18` | `AEMITX` | iABC | `s n` | as the short form | + iAx: as `AEMIT` |
| `0x19` | `ASUBX` | iABC | `s` | as the short form | + iAx: as `ASUB` |
| `0x1A` | `ASUBFROMX` | iABC | `s` | as the short form | + iAx: as `ASUBFROM` |
| `0x1B` | `AUNSUBX` | iABC | `s` | as the short form | + iAx: as `AUNSUB` |

## Integer arithmetic, int32 (`0x20`–`0x2D`)

| Opcode | Operation | Form | Operands | KQA | Effect |
|---|---|---|---|---|---|
| `0x20` | `ADDI` | iABC | `s s s` | `add d, a, b` | R[A] = R[B] + R[C] |
| `0x21` | `ADDIK` | iABk | `s s k` | `add d, a, k` | R[A] = R[B] + k |
| `0x22` | `SUBI` | iABC | `s s s` | `sub d, a, b` |  |
| `0x23` | `SUBIK` | iABk | `s s k` | `sub d, a, k` |  |
| `0x24` | `MULI` | iABC | `s s s` | `mul d, a, b` |  |
| `0x25` | `MULIK` | iABk | `s s k` | `mul d, a, k` |  |
| `0x26` | `DIVI` | iABC | `s s s` | `div d, a, b` | truncating; a zero divisor throws DivisionByZeroException |
| `0x27` | `DIVIK` | iABk | `s s k` | `div d, a, k` |  |
| `0x28` | `MODI` | iABC | `s s s` | `mod d, a, b` |  |
| `0x29` | `MODIK` | iABk | `s s k` | `mod d, a, k` |  |
| `0x2A` | `FDIVI` | iABC | `s s s` | `floordiv d, a, b` | floor division |
| `0x2B` | `NEGI` | iABC | `s s` | `neg d, s` | R[A] = -R[B] |
| `0x2C` | `DIVU32` | iABC | `s s s` | `divu d, a, b` | unsigned 32-bit |
| `0x2D` | `MODU32` | iABC | `s s s` | `modu d, a, b` |  |

## Integer arithmetic, int64 (`0x30`–`0x3D`)

| Opcode | Operation | Form | Operands | KQA | Effect |
|---|---|---|---|---|---|
| `0x30` | `ADDL` | iABC | `s s s` | `add d, a, b` |  |
| `0x31` | `ADDLK` | iABk | `s s k` | `add d, a, k` |  |
| `0x32` | `SUBL` | iABC | `s s s` | `sub d, a, b` |  |
| `0x33` | `SUBLK` | iABk | `s s k` | `sub d, a, k` |  |
| `0x34` | `MULL` | iABC | `s s s` | `mul d, a, b` |  |
| `0x35` | `MULLK` | iABk | `s s k` | `mul d, a, k` |  |
| `0x36` | `DIVL` | iABC | `s s s` | `div d, a, b` |  |
| `0x37` | `DIVLK` | iABk | `s s k` | `div d, a, k` |  |
| `0x38` | `MODL` | iABC | `s s s` | `mod d, a, b` |  |
| `0x39` | `MODLK` | iABk | `s s k` | `mod d, a, k` |  |
| `0x3A` | `FDIVL` | iABC | `s s s` | `floordiv d, a, b` |  |
| `0x3B` | `NEGL` | iABC | `s s` | `neg d, s` |  |
| `0x3C` | `DIVU64` | iABC | `s s s` | `divu d, a, b` |  |
| `0x3D` | `MODU64` | iABC | `s s s` | `modu d, a, b` |  |

## Float arithmetic (`0x40`–`0x48`)

| Opcode | Operation | Form | Operands | KQA | Effect |
|---|---|---|---|---|---|
| `0x40` | `ADDF` | iABC | `s s s` | `add d, a, b` |  |
| `0x41` | `SUBF` | iABC | `s s s` | `sub d, a, b` |  |
| `0x42` | `MULF` | iABC | `s s s` | `mul d, a, b` |  |
| `0x43` | `DIVF` | iABC | `s s s` | `div d, a, b` |  |
| `0x44` | `MODF` | iABC | `s s s` | `mod d, a, b` | fmod |
| `0x45` | `FDIVF` | iABC | `s s s` | `floordiv d, a, b` |  |
| `0x46` | `NEGF` | iABC | `s s` | `neg d, s` |  |
| `0x47` | `I2F` | iABC | `s s` | — | R[A] = (float64) R[B], an int64 |
| `0x48` | `F2I` | iABC | `s s` | — | R[A] = (int64) R[B], truncating |

## Bits, int32 (`0x50`–`0x5A`)

| Opcode | Operation | Form | Operands | KQA | Effect |
|---|---|---|---|---|---|
| `0x50` | `ANDI` | iABC | `s s s` | `and d, a, b` |  |
| `0x51` | `ANDIK` | iABk | `s s k` | `and d, a, k` |  |
| `0x52` | `ORI` | iABC | `s s s` | `or d, a, b` |  |
| `0x53` | `ORIK` | iABk | `s s k` | `or d, a, k` |  |
| `0x54` | `XORI` | iABC | `s s s` | `xor d, a, b` |  |
| `0x55` | `NOTI` | iABC | `s s` | `not d, s` | bitwise |
| `0x56` | `SHLI` | iABC | `s s s` | `shl d, a, b` |  |
| `0x57` | `SHLIK` | iABk | `s s k` | `shl d, a, k` |  |
| `0x58` | `SHRI` | iABC | `s s s` | `shr d, a, b` | arithmetic |
| `0x59` | `SHRIK` | iABk | `s s k` | `shr d, a, k` |  |
| `0x5A` | `SHRUI` | iABC | `s s s` | `shru d, a, b` | logical (unsigned) |

## Bits, int64 (`0x60`–`0x6A`)

| Opcode | Operation | Form | Operands | KQA | Effect |
|---|---|---|---|---|---|
| `0x60` | `ANDL` | iABC | `s s s` | `and d, a, b` |  |
| `0x61` | `ANDLK` | iABk | `s s k` | `and d, a, k` |  |
| `0x62` | `ORL` | iABC | `s s s` | `or d, a, b` |  |
| `0x63` | `ORLK` | iABk | `s s k` | `or d, a, k` |  |
| `0x64` | `XORL` | iABC | `s s s` | `xor d, a, b` |  |
| `0x65` | `NOTL` | iABC | `s s` | `not d, s` |  |
| `0x66` | `SHLL` | iABC | `s s s` | `shl d, a, b` |  |
| `0x67` | `SHLLK` | iABk | `s s k` | `shl d, a, k` |  |
| `0x68` | `SHRL` | iABC | `s s s` | `shr d, a, b` |  |
| `0x69` | `SHRLK` | iABk | `s s k` | `shr d, a, k` |  |
| `0x6A` | `SHRUL` | iABC | `s s s` | `shru d, a, b` |  |

## Comparisons producing a bool (`0x70`–`0x7E`)

| Opcode | Operation | Form | Operands | KQA | Effect |
|---|---|---|---|---|---|
| `0x70` | `EQI` | iABC | `s s s` | `eq d, a, b` | int32 and int64 alike: a 64-bit compare of sign-extended values |
| `0x71` | `NEI` | iABC | `s s s` | `ne d, a, b` |  |
| `0x72` | `LTI` | iABC | `s s s` | `lt d, a, b` | signed |
| `0x73` | `LEI` | iABC | `s s s` | `le d, a, b` |  |
| `0x74` | `LTU` | iABC | `s s s` | `ltu d, a, b` | unsigned |
| `0x75` | `LEU` | iABC | `s s s` | `leu d, a, b` |  |
| `0x76` | `EQF` | iABC | `s s s` | `eq d, a, b` | float |
| `0x77` | `NEF` | iABC | `s s s` | `ne d, a, b` |  |
| `0x78` | `LTF` | iABC | `s s s` | `lt d, a, b` |  |
| `0x79` | `LEF` | iABC | `s s s` | `le d, a, b` |  |
| `0x7A` | `EQR` | iABC | `s s s` | `eq d, a, b` | references (the same object), strings by content, enums by number |
| `0x7B` | `NER` | iABC | `s s s` | `ne d, a, b` |  |
| `0x7C` | `LTS` | iABC | `s s s` | `lt d, a, b` | strings, by code points |
| `0x7D` | `LES` | iABC | `s s s` | `le d, a, b` |  |
| `0x7E` | `ISNIL` | iABC | `s s` | `isnil d, s` | R[A] = (R[B] is nil) |

## Jumps (`0x80`–`0x96`)

| Opcode | Operation | Form | Operands | KQA | Effect |
|---|---|---|---|---|---|
| `0x80` | `JMP` | iAsBx | `J` | `jmp label` | pc += sBx |
| `0x81` | `JZ` | iAsBx | `s J` | `jz s, label` | if not R[A] (a bool) |
| `0x82` | `JNZ` | iAsBx | `s J` | `jnz s, label` | if R[A] |
| `0x83` | `JEQI` | iABC | `s s J` | `jeq a, b, label` | integers |
| `0x84` | `JNEI` | iABC | `s s J` | `jne a, b, label` |  |
| `0x85` | `JLTI` | iABC | `s s J` | `jlt a, b, label` | signed |
| `0x86` | `JLEI` | iABC | `s s J` | `jle a, b, label` |  |
| `0x87` | `JLTU` | iABC | `s s J` | `jltu a, b, label` | unsigned |
| `0x88` | `JLEU` | iABC | `s s J` | `jleu a, b, label` |  |
| `0x89` | `JEQIK` | iABC | `s k J` | `jeq a, k, label` | with a small constant |
| `0x8A` | `JNEIK` | iABC | `s k J` | `jne a, k, label` |  |
| `0x8B` | `JLTIK` | iABC | `s k J` | `jlt a, k, label` |  |
| `0x8C` | `JLEIK` | iABC | `s k J` | `jle a, k, label` |  |
| `0x8D` | `JGTIK` | iABC | `s k J` | `jgt a, k, label` | the swap has no meaning against a constant: two more |
| `0x8E` | `JGEIK` | iABC | `s k J` | `jge a, k, label` |  |
| `0x8F` | `JEQF` | iABC | `s s J` | `jeq a, b, label` | floats |
| `0x90` | `JNEF` | iABC | `s s J` | `jne a, b, label` |  |
| `0x91` | `JLTF` | iABC | `s s J` | `jlt a, b, label` |  |
| `0x92` | `JLEF` | iABC | `s s J` | `jle a, b, label` |  |
| `0x93` | `JEQR` | iABC | `s s J` | `jeq a, b, label` | references and strings |
| `0x94` | `JNER` | iABC | `s s J` | `jne a, b, label` |  |
| `0x95` | `JNIL` | iAsBx | `s J` | `jnil s, label` | if R[A] is nil |
| `0x96` | `JNNIL` | iAsBx | `s J` | `jnnil s, label` |  |

## Calls (`0xA0`–`0xA7`)

| Opcode | Operation | Form | Operands | KQA | Effect |
|---|---|---|---|---|---|
| `0xA0` | `CALLK` | iABx | `s f` | `callk d, f, n` | a known function |
| `0xA1` | `CALLR` | iABC | `s s` | `callr d, s, n` | the function reference in R[B] |
| `0xA2` | `CALLM` | iABx | `s m` | `callm d, C.m, n` | a virtual method (self in R[A+1]); Bx: method index of the class table |
| `0xA3` | `CALLB` | iABx | `s f` | `callb d, C.m, n` | a base method (super<B>.m), no dispatch |
| `0xA4` | `CALLN` | iABx | `s N` | `calln d, native, n` | a native, by id; + iAx: the argument count n (the arguments are in R[A+1..A+n]) |
| `0xA5` | `RET` | iABC | `s` | `ret s` | return R[A] (a composite: all its slots) |
| `0xA6` | `RET0` | iABC | — | `ret` | return nothing |
| `0xA7` | `CALLX` | iABx | `s i` | — | an imported function: entry Bx of the module's imports table, bound when the module is loaded |

## Objects, types and fields (`0xA8`–`0xB7`)

| Opcode | Operation | Form | Operands | KQA | Effect |
|---|---|---|---|---|---|
| `0xA8` | `NEWOBJ` | iABx | `s t` | `newobj d, T` | allocate and initialise an instance of the type K[Bx] names (vtable, defaults) |
| `0xA9` | `NEWSTR` | iABC | `s s` | `newstr d, n` | a string buffer of capacity R[B] |
| `0xAA` | `CLONE` | iABC | `s s` | `clone d, s` | deep copy |
| `0xAB` | `MEMCPY` | iABC | `s s s` | `memcpy d, s, n` | R[C] bytes from the address R[B] to the address R[A] |
| `0xAC` | `CAST` | iABx | `s t` | `cast s, T` | R[A] = R[A] converted to type Bx (numeric, class up/down, variant read); may throw |
| `0xAD` | `ISTYPE` | iABx | `s t` | `istype s, T` | R[A] = (R[A] is exactly type Bx) -- the assembler puts the operand in A first |
| `0xAE` | `ISFROM` | iABx | `s t` | `isfrom s, T` | R[A] = (R[A] is or derives from type Bx) |
| `0xAF` | `ISA` | iABC | `s s s` | `isa d, s, t` | R[A] = (R[B] is of the type id in R[C]) |
| `0xB0` | `GETF` | iABC | `s s F` | `mov d, [p.x]` | R[A] = field F of the object in R[B] (entry `field_base + F` of the fields table: offset, type) |
| `0xB1` | `SETF` | iABC | `s F s` | `mov [p.x], s` | field B of the object in R[A] = R[C] |
| `0xB2` | `SGETF` | iABC | `s s F` | `mov d, [p.x]` | R[A] = field F of the by-value struct in slot B |
| `0xB3` | `SSETF` | iABC | `s F s` | `mov [p.x], s` | field B of the by-value struct in slot A = R[C] |
| `0xB4` | `GETFX` | iABC | `s s` | `mov d, [p.x]` | + iAx: the field index above 255 |
| `0xB5` | `SETFX` | iABC | `s s` | `mov [p.x], s` | + iAx |
| `0xB6` | `SGETFX` | iABC | `s s` | `mov d, [p.x]` | + iAx: a field above 255 of the by-value struct in slot B |
| `0xB7` | `SSETFX` | iABC | `s s` | `mov [p.x], s` | + iAx: field above 255 of the by-value struct in slot A = R[B] |

## Arrays (`0xB8`–`0xC6`)

| Opcode | Operation | Form | Operands | KQA | Effect |
|---|---|---|---|---|---|
| `0xB8` | `NEWARR` | iABC | `s t s` | `newarr d, T, n` | an array of the array type t (K index in B) with R[C] elements; when C is 0, the type's own size |
| `0xB9` | `LEN` | iABC | `s s` | `len d, s` | R[A] = len of the array (or string, map) in R[B] |
| `0xBA` | `CAP` | iABC | `s s` | `cap d, s` |  |
| `0xBB` | `GETI` | iABC | `s s s` | `geti d, a, i` | R[A] = R[B][R[C]]; out of range throws OutOfBoundException |
| `0xBC` | `SETI` | iABC | `s s s` | `seti a, i, v` | R[A][R[B]] = R[C] |
| `0xBD` | `APUSH` | iABC | `s s` | `push a, v` | append R[B] to R[A] |
| `0xBE` | `APOP` | iABC | `s s` | `pop d, a` | R[A] = last of R[B], removed |
| `0xBF` | `AINSERT` | iABC | `s s s` | `insert a, i, v` | insert R[C] at R[B] in R[A] |
| `0xC0` | `AREMOVE` | iABC | `s s` | `remove a, i` | remove index R[B] of R[A] |
| `0xC1` | `ACLONE` | iABC | `s s` | `aclone d, s` | a copy of the array in R[B] (its elements as they are) |
| `0xC2` | `ACOPY` | iABC | `s s` | `acopy d, s` | copy the elements of R[B] into R[A] |
| `0xC3` | `AGETRANGE` | iABC | `s s s` | `getrange d, a, from, to` | + iAx: R[A] = R[B][R[C] : R[Ax]] |
| `0xC4` | `ASETRANGE` | iABC | `s s s` | `setrange a, from, to, s` | + iAx |
| `0xC5` | `AITEMADDR` | iABC | `s s s` | `itemaddr d, a, i` | R[A] = the address of element R[C] of R[B] (composites by value); a null array or an index outside it throws as `geti` |
| `0xC6` | `AOWN` | iABC | `s` | `aown s` | gives the value in R[A] its own copies of the arrays it holds (an array is a value wherever it is written) |

## Maps (`0xC8`–`0xCA`)

A map (`map<K, V>`, the base library's `__koloq_map_ptr`) keys by an integer or a string; a
null map throws NullPointerException. These three are the base library's `__koloq_map_put`,
`__koloq_map_get` and `__koloq_map_contains` (the natives `root_map_put`,
`root_map_get_require`, `root_map_contains`) as instructions: the Koloq compiler emits them
for `m[k] = v`, `m[k]` and `m.contains(k)`; the natives stay for the other operations and for
code that calls them.

| Opcode | Operation | Form | Operands | KQA | Effect |
|---|---|---|---|---|---|
| `0xC8` | `MPUT` | iABC | `s s s` | `map_put m, k, v` | R[A][R[B]] = R[C]: the value kept with its tag |
| `0xC9` | `MGET` | iABC | `s s s` | `map_get d, m, k [, T]` | + iAx: R[A] = R[B][R[C]], made of type T as `cast` does (no T: the tag it was put with); an absent key throws KeyNotFoundException |
| `0xCA` | `MHAS` | iABC | `s s s` | `map_has d, m, k` | R[A] = whether the map R[B] holds the key R[C] (a bool) |

## Strings (`0xD0`–`0xD7`)

| Opcode | Operation | Form | Operands | KQA | Effect |
|---|---|---|---|---|---|
| `0xD0` | `SLEN` | iABC | `s s` | `str_len d, s` | code points |
| `0xD1` | `SSLICE` | iABC | `s s s` | `str_slice d, s, from, to` | + iAx: R[A] = R[B][R[C] : R[Ax]] |
| `0xD2` | `SCAT` | iABC | `s s s` | `str_cat d, a, b` |  |
| `0xD3` | `SCMP` | iABC | `s s s` | `str_cmp d, a, b` | R[A] = -1, 0, 1 |
| `0xD4` | `SGET` | iABC | `s s s` | `str_get d, s, i` | the code point at R[C] |
| `0xD5` | `SSET` | iABC | `s s s` | `str_set s, i, c` | into a buffer |
| `0xD6` | `SCOPY` | iABC | `s s` | `str_copy d, s` |  |
| `0xD7` | `SMEM` | iABC | `s s` | `str_mem d, s` | footprint in bytes |

## Actors (`0xD8`–`0xEB`)

| Opcode | Operation | Form | Operands | KQA | Effect |
|---|---|---|---|---|---|
| `0xD8` | `ASPAWN` | iABC | `s t n` | `actor_spawn d, T, n` | spawn type t (K index in B) with R[A+1..A+n] as init arguments |
| `0xD9` | `ASPAWNP` | iABC | `s t n` | `actor_spawn_pool d, T, n` | as actor_spawn, in the named pool whose name string is in R[A+1+n] (after the init arguments) |
| `0xDA` | `ACALL` | iABC | `s m n` | `actor_call a, C.m, n` | fire-and-forget: method m on actor R[A], n arguments in R[A+1..] |
| `0xDB` | `ACALLW` | iABC | `s m n` | `actor_call_wait a, C.m, n` | await: the reply in R[A] |
| `0xDC` | `ACALLA` | iABC | `s m n` | `actor_call_async a, C.m, n` | async: the future in R[A] |
| `0xDD` | `ASELF` | iABC | `s` | `actor_self d` |  |
| `0xDE` | `ASENDER` | iABC | `s` | `actor_sender d` |  |
| `0xDF` | `ATIMER` | iABC | `s s s` | `actor_schedule_timer name, every, first` | name R[A], every R[B] ms until cancelled, the first after R[C] ms |
| `0xE0` | `AONCE` | iABC | `s s` | `actor_schedule_once name, delay` |  |
| `0xE1` | `ACANCEL` | iABC | `s` | `actor_cancel_timer name` |  |
| `0xE2` | `ACANCELALL` | iABC | — | `actor_cancel_all_timers` |  |
| `0xE3` | `AHASTIMER` | iABC | `s s` | `actor_has_timer d, name` |  |
| `0xE4` | `FWAIT` | iABC | `s s` | `future_wait d, s` | R[A] = await the future R[B] |
| `0xE5` | `FWAITW` | iABC | `s s s` | `future_wait_within d, f, ms` | R[A] = await the future R[B] at most R[C] ms; past it, the timeout exception, the future still valid |
| `0xE6` | `ACALLWW` | iABC | `s m n` | `actor_call_wait_within a, C.m, n` | as actor_call_wait, at most R[A+1+n] ms (after the arguments) |
| `0xE7` | `ASPAWNW` | iABC | `s t n` | `actor_spawn_with d, T, n` | as actor_spawn, configured by R[A+1+n] (after the init arguments): an array of strings, name and value by pairs |
| `0xE8` | `AEMIT` | iABC | `s m n` | `actor_emit a, I.s, n` | emit signal s of the current actor with R[A+1..A+n] (R[A] not read) |
| `0xE9` | `ASUB` | iABC | `s m` | `actor_subscribe a, I.s` | subscribe the current actor to signal s of the actor R[A] |
| `0xEA` | `ASUBFROM` | iABC | `s m` | `actor_subscribe_from a, I.s` | subscribe the current actor to signal s of the actor named R[A], there now or later |
| `0xEB` | `AUNSUB` | iABC | `s m` | `actor_unsubscribe a, I.s` | remove the subscription to signal s of R[A] (an actor reference or a name) |
| `0xEC` | `SNEXT` | iABC | `s s` | `stream_next f, s` | the next value of the stream R[B], waiting for it: R[A] = whether one came (a bool), R[A+1] = it (a struct or a tuple in the slots after it); at the end R[A] = false |
| `0xED` | `SNEXTW` | iABC | `s s s` | `stream_next_within f, s, ms` | as stream_next, waiting at most R[C] ms (an int64); past it, the timeout exception, the wait still valid |
| `0xEE` | `SYIELD` | iABC | `s` | `stream_yield v` | give R[A] to the reader of the stream the running actor method gives; past its credits the method waits for room |

## Exceptions (`0xF0`–`0xF5`)

| Opcode | Operation | Form | Operands | KQA | Effect |
|---|---|---|---|---|---|
| `0xF0` | `TRY` | iABx | `T` | `try h [, f] [, C] { \| … }` | marks the start of the try region Bx of the function's try table (one word for each handler of a `try … \| …` line) |
| `0xF1` | `TRYEND` | iABC | — | `try_end` |  |
| `0xF2` | `FINALLY` | iABx | `T` | `finally` |  |
| `0xF3` | `FINALLYEND` | iABC | — | `finally_end` |  |
| `0xF4` | `THROW` | iABC | `s` | `throw s`, `throw s, h` | throw R[A]; with C = 1 (`throw s, h`), R[B] is the exception the handler handles, recorded as R[A]'s cause when it has none |
| `0xF5` | `RETHROW` | iABC | — | `rethrow` |  |

## System (`0xF8`–`0xFB`)

| Opcode | Operation | Form | Operands | KQA | Effect |
|---|---|---|---|---|---|
| `0xF8` | `NOP` | iABC | — | `nop` |  |
| `0xF9` | `HALT` | iABC | `s` | `halt s` | exit with R[A] |
| `0xFA` | `SYSCALL` | iABC | `s s s` | `syscall d, a, b` | call R[A] with R[B], R[C] |
| `0xFB` | `SYSCALLK` | iABC | `s k s` | `syscall d, k, b` | call k |
