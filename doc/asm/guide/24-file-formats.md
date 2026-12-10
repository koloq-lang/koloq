# 24. File Formats

This chapter is an overview of the binaries the toolchain produces, from the point of view
of a KQA author. The complete specifications are:
[`kqo.md`](../../format/kqo.md) (objects), [`kqx.md`](../../format/kqx.md) (executables),
[`kqs.md`](../../format/kqs.md) (static libraries), [`kqd.md`](../../format/kqd.md)
(dynamic libraries), [`rtti.md`](../../format/rtti.md) (the RTTI section) and
[`opcodes.md`](../../format/opcodes.md) (the opcode table).

All values are little-endian.

## 24.1 The files

| File | Magic | Produced by | Holds |
|---|---|---|---|
| `.kqo` | `KQOF` | `kqa`, `kqc` | one unit: its sections and the relocations the linker resolves |
| `.kqs` | `KQOF` | `kql --library` | an object file merging several units, linked as one |
| `.kqx` | `KQEX` | `kql` | a program, every reference resolved |
| `.kqd` | `KQDL` | `kql -D` | a dynamic library, loaded by the VM at run time |

The header of each file carries a major version (2) and, for `.kqx` and `.kqd`, the
toolchain's **ABI identity** (`1.0.0-beta.5+f4`: the version and the format revision): the VM refuses a file built for another
identity, naming both.

## 24.2 The sections

| Section | Contents |
|---|---|
| data | the initialized globals (`.data`) |
| bss | the size of the zeroed globals (`.bss`) |
| constant pool | the string constants: a `uint32` length, then the UTF-8 bytes |
| text | the code: 32-bit instruction words |
| RTTI | the type registry, the globals table, the functions table, the fields table, the imports |
| debug | the source lines of the words (`kqa -g`), the scopes, the variables |
| metadata | the package identity and the APIs a program was compiled against |
| relocations (objects only) | the references the linker resolves |

## 24.3 Instruction words

Each instruction is one 32-bit word; a few take a second one.

```text
 iABC    bits 0..7 op   8..15 A   16..23 B   24..31 C
 iABk    as iABC, C read as a signed 8-bit constant
 iABx    bits 0..7 op   8..15 A   16..31 Bx            (unsigned 16 bits)
 iAsBx   bits 0..7 op   8..15 A   16..31 sBx           (Bx - 32767)
 iAx     bits 0..7 op   8..31 Ax                       (unsigned 24 bits)
```

`A`, `B`, `C` are slot indexes, or a small constant in the `k` forms. `Bx` indexes a table
(a function, a global, a native, a constant of `K[]`, a slot of a table of virtual methods)
or holds a jump offset.

The **extension word** (`iAx`) follows the instruction that needs a fourth or a wider
operand; it repeats the instruction's opcode:

| Instruction | The extension word holds |
|---|---|
| `calln` | the argument count |
| `getfx`, `setfx`, `sgetfx`, `ssetfx` | a field index above 255 |
| `getrange`, `setrange`, `str_slice` | the slot of the fourth operand |
| the wide forms of `newarr`, `actor_spawn` (and its pool and `with` forms), the actor calls, `actor_emit` and the subscriptions | a constant index above 255 |

Every offset into the text (function bounds, jump targets, the entry point, the try
regions, the debug lines) counts words. [Appendix A](appendix-a-opcode-reference.md)
lists the operations.

## 24.4 What the RTTI section says about a function

| Entry | Contents |
|---|---|
| bounds | its first word and the word after its last |
| name, result type | |
| `param_count` | the number of parameters, not of slots |
| `frame_size` | the number of slots of its frame |
| `field_base` | where its block of the fields table starts |
| parameters | name, type, first slot |
| locals | name, type, first slot, live range (the words of its block) |
| `K[]` | its constants: integers beyond `LOADI`'s range, floats, strings (pool offsets), function references, type ids, method slots |
| tries | start, end, handler, finally, accepted class (0: any) |

The **fields table** holds one entry per field an instruction names: owner type, name,
offset, type. Each function has a block of it; a field operand is an index into that block.

The **type registry** describes each type: its kind, size, fields, parents and methods. A
class member carries modifier flags:

| Flag | Value |
|---|---|
| `virtual` | 1 |
| `static` | 2 |
| `private` | 4 |
| `public` | 8 |
| `protected` | 16 |

## 24.5 Relocations

An object's references to symbols are lists of **sites** (word indexes in the text, offsets
in the data, entries of a function's `K[]`): calls and function references, globals, types,
methods (`Class.method`, resolved to a slot of the class's table of virtual methods), pool
strings, external symbols. The linker merges the units' tables, writes each site, and
moves each function's block of the fields table; the field operands of the instructions
need no change.

## 24.6 Executables and memory

The VM copies the data section to address 0 of the program's memory (it opens with 16 zero
bytes, so that no global sits at address 0, the null reference), the constant pool after it, then reserves
the bss, the heap and the stack. The frames of the functions are on the VM's stack; the
return addresses are in the VM's own call stack, outside the program's memory.
