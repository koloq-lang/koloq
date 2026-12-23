# KQX — Koloq Executable File Format

This document describes the **Koloq Executable** format (`.kqx`). A `.kqx` file is produced by the **Koloq linker** (`kql`, or `kqc --kqx`, which drives it) from `.kqo` object files and `.kqs` static libraries. It is the program the Koloq Virtual Machine (`kqvm`) runs.

## 1. Overview

An KQX file is a single binary module containing everything needed to start a program:

- an executable **header** with the entry point, the section offsets, the heap and stack sizes the program declares it needs, and the toolchain's **ABI identity**;
- a **data section**: the initialized global variables;
- a **constant pool section**: the string constants;
- a **text section**: the code, as 32-bit instruction words;
- a **BSS size** (the section itself is zero-initialized at run time);
- the **RTTI section**: types, globals, functions, fields, and the functions the program imports from dynamic libraries ([`rtti.md`](rtti.md));
- an optional **debug section** (source lines, scopes, variables);
- an optional **metadata section** (the program's package identity and the APIs it was compiled against).

All primitive values are encoded in **little-endian** byte order. The header is 112 bytes, a multiple of 8: no padding follows it.

## 2. File layout

```text
+----------------------------------+
| Executable Header (112 bytes)    |
+----------------------------------+
| Data Section                     |
+----------------------------------+
| Constant Pool Section            |
+----------------------------------+
| Text Section                     |
+----------------------------------+
| RTTI Section                     |
+----------------------------------+
| Debug Section (optional)         |
+----------------------------------+
| Metadata Section (optional)      |
+----------------------------------+
```

The linker lays the sections out in this order, each right after the previous one; a reader goes by the header's offsets.

## 3. Executable Header

The header is `kqtc.format.headers.ExecutableHeader` (`toolchain/kqtc/format/headers/headers.kq`); the C VM reads it in `kqvm_parse_header` (`vm/src/core/loader.c`).

| Offset | Size | Field | Description |
|--------|------|-------|-------------|
| 0x00   | 4 bytes | `magic` | ASCII `KQEX` (`0x4B514558`) |
| 0x04   | 1 byte  | `version_major` | `0x02` |
| 0x05   | 1 byte  | `version_minor` | `0x00` |
| 0x06   | 1 byte  | `endianness` | `0x00` = little-endian (the only one supported) |
| 0x07   | 1 byte  | `reserved` | `0x00` |
| 0x08   | 4 bytes | `entry_point` | Word index, in the text section, of the entry function's first word |
| 0x0C   | 4 bytes | `data_offset` | Offset of the data section (`0x78`: it follows the header) |
| 0x10   | 4 bytes | `data_size` | Size of the data section |
| 0x14   | 4 bytes | `bss_size` | Total BSS size |
| 0x18   | 4 bytes | `pool_offset` | Offset of the constant pool |
| 0x1C   | 4 bytes | `pool_size` | Size of the constant pool |
| 0x20   | 4 bytes | `text_offset` | Offset of the text section |
| 0x24   | 4 bytes | `text_size` | Size of the text section, in bytes (a multiple of 4) |
| 0x28   | 4 bytes | `rtti_offset` | Offset of the RTTI section |
| 0x2C   | 4 bytes | `rtti_size` | Size of the RTTI section |
| 0x30   | 4 bytes | `debug_offset` | Offset of the debug section |
| 0x34   | 4 bytes | `debug_size` | Size of the debug section; `0` = none |
| 0x38   | 8 bytes | `heap_size` | Heap the program needs, in bytes; `0` = not declared |
| 0x40   | 8 bytes | `stack_size` | Stack the program needs, in bytes; `0` = not declared |
| 0x48   | 4 bytes | `metadata_offset` | Offset of the metadata section |
| 0x4C   | 4 bytes | `metadata_size` | Size of the metadata section; `0` = none |
| 0x50   | 32 bytes | `abi` | The ABI identity, ASCII, padded with zero bytes |
| 0x70   | 4 bytes | `compat_offset` | Offset of the compatibility section |
| 0x74   | 4 bytes | `compat_size` | Size of the compatibility section; `0` = none |

The data section always follows the header, so `data_offset` is the header's size: a reader refuses a `data_offset` below `0x70`, and reads `compat_offset` and `compat_size` only when it is at least `0x78` (a header of `0x70` bytes has no compatibility section).

**`abi`, the ABI identity** (`koloq` specification 9.4 rule 5). The toolchain's version without its build metadata, and the **format revision** — `1.0.0-beta.5+f4` for a toolchain `1.0.0-beta.5+b18.dev` whose binary formats and VM layouts are at revision 4. `VERSION` holds both (`format = 4`), `build/version.sh abi` prints the identity, and the revision is raised (`version.sh bump-format`) whenever a format, or a layout of the VM that binaries carry, changes incompatibly: the files built before are then refused, never read wrongly. **What the identity covers**: what the VM reads -- an executable, a dynamic library, the RTTI, the layouts -- and what `koloq` takes already built -- a `.kqs`, through the `.kqp` that carries it, and the standard library. An object file (`.kqo`) is outside it: an intermediate file, whose header version the linker checks ([`kqo.md`](kqo.md)); a compatible revision of the KQOF format raises `version_minor` alone, an incompatible one raises `version_major` **and** the format revision. `kqc` and `kql` write it into every executable and dynamic library they produce (`KQC_ABI`, `KQL_ABI`); the VM holds its own (`KQVM_ABI`, `kqvm --abi`) and refuses a file it does not accept, naming both: `kqvm: app.kqx: ABI mismatch: the file was built for 1.0.0-beta.5+f3, this VM is 1.0.0-beta.5+f4`. The field is 32 fixed bytes so that the header is self-contained for a reader that stops there.

The identity has **two forms**. An alpha or a beta carries its whole version, `<version>+f<revision>` (`1.0.0-beta.5+f4`), and a VM accepts only its own identity. From the first release candidate it is **reduced**, `<major>+f<revision>;<version>` (`1+f4;1.0.0-rc.1`, `1+f4;1.1.0`), and a VM of a reduced identity also accepts a file whose identity is reduced with the **same part before `;`** and a version after it that is **not newer** than its own, in SemVer 2.0 order (a pre-release comes before its version: `1.0.0-rc.1` before `1.0.0`). A VM `1+f4;1.1.0` runs the files of `1+f4;1.0.0`, not those of `1+f4;1.2.0`, `1+f5;1.0.0` or `1.0.0-beta.5+f4`. A version after `;` that is not a SemVer version without build metadata (three numbers without leading zeros, an optional pre-release of non-empty identifiers) is refused. `kqvm --accepts-abi <identity>` exits 0 when the VM accepts it (`build/build.sh` asks it before using the seed or the installed tools); `build/version.sh abi-of <version> <revision>` writes a version's form, and `version.sh check`, which the gate runs, checks both forms. A dynamic library ([`kqd.md`](kqd.md)) is accepted by the same rule.

**`heap_size`, `stack_size`.** What the program declares it needs: `kqc --heap-size` / `--stack-size` (or `kql`), which `koloq build` passes from the manifest's `[package]` `heap-size` / `stack-size`. The **heap** asked for at run time — `--heap-size`, else `KOLOQ_VM_HEAP_SIZE` — is the heap, smaller than this field too, so that a deployment can fit a program to a small machine; without one, the heap is this field, else the default (1 MiB). The **stack** is a minimum: the larger of this field and `--stack-size`, else `KOLOQ_VM_STACK_SIZE`, else 1 MiB. Each actor's heap and stack take the same sizes, unless its descriptor gives others.

## 4. Data Section

The data section holds the merged, initialized global variables of every unit linked, fully relocated: it is copied as is to address `0` of the program's memory (§11).

It opens with a **null guard** of 16 zero bytes (`NULL_GUARD` in `kqtc.linker.link`), so that no global and no pool constant ever sits at address 0: address 0 is the null reference of every type — a string never assigned (read as the empty string), a `nil` pointer, a class or struct field left at zero, an array never created. Each unit's data follows, at the offsets its globals table gives, the block of each unit padded to 8 bytes.

What the linker wrote into the data:

- a `string` global initialized with a constant holds the constant's **absolute address**: `data_size` plus its offset in the pool;
- a global holding the address of another global holds that global's address;
- a global holding a function holds the function's index in the functions table.

## 5. Constant Pool Section

The constant pool holds the string constants, raw: each entry is a `uint32` byte length followed by the UTF-8 bytes, the next entry at the next multiple of 4 (zero bytes in between), each distinct string once. A constant is named by its byte offset in the pool. At run time the pool is loaded right after the data section, at address `data_size`.

An executable carries only the constants its live code names (§12). The RTTI section's pool constants table lists them ([`rtti.md`](rtti.md) §7).

## 6. Text Section

The text section is an array of little-endian **32-bit words**, one instruction per word, except the instructions that take a second word. Every offset into the text — function starts and ends, `entry_point`, jump targets, live ranges, `try` clauses, debug lines — is a **word index**, not a byte offset. The functions follow each other in the order of the functions table; each function's words are `[start, end)` of its record ([`rtti.md`](rtti.md) §8).

### 6.1 Instruction words

```text
 iABC    bits 0..7 op   8..15 A   16..23 B   24..31 C
 iABk    as iABC, C read as a signed 8-bit constant
 iABx    bits 0..7 op   8..15 A   16..31 Bx            (unsigned 16 bits)
 iAsBx   bits 0..7 op   8..15 A   16..31 sBx           (Bx - 32767)
 iAx     bits 0..7 op   8..31 Ax                       (unsigned 24 bits)
```

The opcode is the low byte: a disassembler reads it and knows the form from the opcode table ([`opcodes.md`](opcodes.md)). `A`, `B`, `C` are **slot indexes** of the current frame (0..255; [`rtti.md`](rtti.md) §8.1), or a small signed constant where the opcode says so (`k` in the table). `Bx` indexes one of the module's tables (a function, a global, an import, a native id, a vtable slot) or the function's constants (`K[]`, [`rtti.md`](rtti.md) §8.3).

A jump offset counts in words from the word after the jump: `sBx` for `jmp`, `jz`, `jnz`, `jnil`, `jnnil`; `C` read as a signed 8-bit offset for the compare-and-jump forms.

An **iAx extension word** follows the instructions that need a wider or an extra operand; its opcode byte repeats the instruction's, its `Ax` is the value:

| Instruction | `Ax` of the extension word |
|-------------|----------------------------|
| `calln d, N` | the argument count `n` (the arguments are in `d+1 .. d+n`): the VM has no catalog of the natives' arities |
| `getfx`, `setfx`, `sgetfx`, `ssetfx` | the field index, above 255 |
| `getrange`, `setrange`, `str_slice` | the slot holding the end of the range |
| `newarr`, `actor_spawn`, `actor_spawn_pool`, `actor_spawn_with`, the actor calls, `actor_emit`, `actor_subscribe`, `actor_subscribe_from`, `actor_unsubscribe`, in their wide forms (`NEWARRX` .. `AUNSUBX`) | the `K[]` index their short form holds in `B`, when it is above 255; `B` then holds what the short form holds in `C` (the count, or `newarr`'s length slot) |

The VM executes the words as loaded; there is no decoding pass.

### 6.2 Operands that name a table

| Operand | Instructions | Value |
|---------|--------------|-------|
| a function (`f`) | `callk`, `callb`, `loadfn` (`Bx`) | its index in the module's functions table |
| an import (`i`) | `callx` (`Bx`) | its index in the module's imports table (§8.1, [`kqd.md`](kqd.md) §5) |
| a global (`g`) | `loadg`, `storeg`, `leag` (`Bx`) | its index in the module's globals table |
| a field (`F`) | `getf`, `sgetf` (`C`); `setf`, `ssetf` (`B`); the `x` forms (`Ax`) | its index in the function's block of the fields table ([`rtti.md`](rtti.md) §9) |
| a method (`m`) | `callm` (`Bx`) | a slot of the class's virtual method table ([`rtti.md`](rtti.md) §8.6) |
| a constant (`K`) | `loadk` (`Bx`) | an entry of the function's `K[]` |
| a type (`t`) | `newobj`, `cast`, `istype`, `isfrom` (`Bx`); `newarr`, `actor_spawn`, `actor_spawn_pool` (`B`) | an entry of `K[]` holding the type id |
| a native (`N`) | `calln` (`Bx`) | the native's id (`kqtc.format.natives`, the VM's natives) |
| a try (`T`) | `try`, `finally` (`Bx`) | an index in the function's try table |

Every one of these is final in an executable: the linker has written them ([`kqo.md`](kqo.md) §10).

A `K[]` index in `B` has 8 bits: the constants that `newarr`, `actor_spawn` and its pool and `with` forms, an actor call, `actor_emit` and the subscriptions name there (an actor call and a signal read a pair, `K[m]` and `K[m + 1]`) are below 256 in their short form. Above, the instruction takes its wide form, the index in its extension word (24 bits); the compiler and the assembler choose it, and KQA writes both the same way. The compiler still gives these constants the slots below 256 while some are left, moving the integer, float and string constants that only `loadk` reads to the end of the table: most functions keep the short form.

## 7. BSS Section

The BSS section is not stored in the file. `bss_size` tells the VM how many zero-initialized bytes to reserve after the data and the pool. Each unit's BSS block is padded to 8 bytes.

## 8. RTTI Section

The RTTI section holds the merged type registry, the globals table, the pool constants table, the functions table and the fields table ([`rtti.md`](rtti.md)). An executable always has one: the VM finds the entry function there, the function whose `start` is `entry_point`.

### 8.1 The imports block

When the program calls functions of dynamic libraries (`kqc --link-dynamic lib`, [`kqd.md`](kqd.md) §17), the RTTI section has an **imports block**: the tagged block `IMPT`, the first of the blocks after the fields table ([`rtti.md`](rtti.md) §9 bis); a section without it has no import.

```text
tag (4 bytes): "IMPT"
length (uint32)           ; the bytes of what follows
dependency_count (uint32)
for each dependency:
    name_idx (uint32)         ; RTTI string pool: the library's name, as lang.dynlib.load takes it ("mylib")
import_count (uint32)
for each imported function:
    name_idx (uint32)         ; RTTI string pool: the symbol ("mylib_add_s7ba648f548", "Class@method", "__get_x")
kreloc_count (uint32)
for each K[] reference to an import:
    function (uint32)         ; index in the functions table
    entry (uint32)            ; index in that function's K[]
    import (uint32)           ; index in the imported functions above
```

`callx A, Bx` calls entry `Bx` of the imports table. Before the program runs, the VM loads the dependencies, in order (each library's own dependencies before it, and each `__init__` run once, after its dependencies'), binds every imported symbol to the function a loaded library exports under that name, and writes each `K[]` reference as that function's reference; a symbol no library exports fails the load, naming it.

## 9. Debug Section

The optional debug section has the format of the `.kqo` debug section ([`kqo.md`](kqo.md) §11): the files, the line table (word indexes), the scopes and the variables of every function kept, the units' entries merged and moved to their place in the merged text. The VM reads the files and lines for its stack traces; the debugger reads all of it. `debug_size` `0` means none (`kqc --disable-debug`).

## 10. Metadata Section

The optional metadata section is a metadata block of the `.kqo` format, block header included ([`kqo.md`](kqo.md) §4, §5), with **four kinds of records**:

- `package_data` (`name`, `version`, `checksum`), when the program was built by `koloq`;
- `bus_data` (tag 23), when the program was built by `koloq` from a manifest whose schema publishes names (`published-as`, `koloq` specification 2.19): the names the package declares, their kind and their contracts, after the first `package_data`. The VM reads it with `package_data` for `lang.vm` (`package_name`, `package_version`, `bus_names`): a name is published only if it is declared. A malformed `bus_data` (bytes past its names, a name, kind or contract holding a tab, a line feed, a comma or a NUL), or two, fails the load (KQVM-E008);
- one `dependency_data` per library the program was compiled against that carries a package identity;
- one `api_data` (tag 20) per library whose declarations the program used: the API fingerprint the tools compare (`koloq` specification 9.9); the VM checks a dynamic library by the compatibility section (§10 bis).

A program carries none of the declarations, documentation or generic sources of the `.kqo` and `.kqs` metadata: it exports nothing. The section is what names the package a `.kqx` comes from (a tool's `.kqp`, specification 9.10). With `metadata_size` `0`, nothing is checked.

## 10 bis. Compatibility Section

The optional compatibility section ([`compat.md`](compat.md)) says what the program uses of each
library it was linked against without including it, each declaration with its ABI fingerprint;
the linker writes it, merged from its units' (§12), after the metadata section. The VM reads
it when it loads a dynamic library (`compat.md` §4). `compat_size` `0` means none.

## 11. Memory layout at run time

The VM reserves one block for the program's memory:

```text
+----------------------------------+
| Data Section                     | <- address 0
+----------------------------------+
| Constant Pool Section            | <- data_size
+----------------------------------+
| BSS Section (zero-initialized)   | <- data_size + pool_size
+----------------------------------+
| Dynamic library region           | <- the globals of the loaded .kqd (kqvm --dynlib-size)
+----------------------------------+
| Heap                             |
+----------------------------------+
| Stack                            |
+----------------------------------+
```

The text is not in this memory: the VM keeps each module's words apart and addresses them by function and word index. The stack holds the frames' slots; the call stack (return words, windows) lives outside the program's memory.

## 12. Production by the linker

The executable is produced by `kqtc.linker.link.Linker.link` (`toolchain/kqtc/linker/link/link.kq`), from objects and static libraries ([`kqo.md`](kqo.md), [`kqs.md`](kqs.md)):

1. **Symbols.** Every exported function, global and label of every unit; a reference to a function no unit defines but a dynamic library given with `--link-dynamic` exports becomes an import (§8.1); any other unresolved symbol the kept code refers to is an error (`Undefined symbol`), and an external nothing live refers to is none.
2. **Dead code elimination.** The entry function, the required functions (`.export required`), the functions held by a data slot and the holders of exported labels are live; a live function makes live the functions it calls or loads (`callk`, `loadfn`, a `K[]` entry), the functions of other units it names, and the types it names (an instruction's type operand, a parameter, a local, the result). A live type makes live the types it is made of (parents, fields, elements, arms, base type) and **its methods** (`Class@method`). The types of the globals are live. The methods of a type no unit defines (an extension of a primitive) and of the `koloq_*` runtime types are always live; every method is live when `lang.reflect.create` is reached (it makes an instance of any type by name). The other functions leave their unit's text with every site inside them, their block of the fields table, their debug lines, scopes and variables; the records and sites that follow move up. (A unit whose words do not all belong to exactly one function is kept whole.)
3. **Sections.** The data section opens with the null guard and takes each unit's data, padded to 8; the BSS sizes add up, padded to 8; the pool takes the constants a live site names, each string once; the texts are concatenated; each unit's functions, globals and fields get their merged indexes.
4. **Types.** The units' type tables are merged; an external type no unit defines is an error. Only the types the kept code reaches stay in the registry, with what they are made of: the types of the live type sites, of the function records (results, parameters, locals, constants), of the fields table, of the globals and of the debug variables, the required types, and the types of the dynamic libraries the program imports from.
5. **Relocation.** Every site of every unit is patched ([`kqo.md`](kqo.md) §10.3): a function by its merged index, a global by its merged index (an operand) or its address (a data slot), a type by its merged id, a method by its slot in the class's virtual method table, a pool string by its merged offset (a `K[]` entry) or its absolute address (a data slot). The function records' ranges, live ranges and `try` clauses are moved to their place in the merged text, their type ids merged.
6. **Output.** The RTTI section (with the imports block), the debug section, the metadata section the compiler gives (§10), then the header with `entry_point` and the ABI identity.

`kqc --kqx` compiles the sources and links their objects this way with the static libraries their modules import.

## 13. Consumption by the VM

The C VM loads an `.kqx` in `kqvm_load_kqx_bytes` (`vm/src/core/program.c`):

1. The header: the magic, endianness `0`, `version_major` `2`, a `data_offset` of at least `0x70`; the ABI identity, compared with the VM's.
2. Every section within the file; `text_size` a multiple of 4.
3. The text, read as words.
4. The RTTI section: the string pool, the types (every class parent a class), the globals at their addresses, the pool constants table, the functions table (each `K[]` entry loaded as a slot: a pool string as its address, a function index as a function reference), the fields table, the imports block.
5. The slot count of each function's parameters and composite result, from the types.
6. The entry function: the one whose `start` is `entry_point`; then the load-time verifier (§13.1): a function with a violation in code that can run refuses the file.
7. The debug section, when there is one (a malformed one is ignored).
8. The memory (§11): data and pool copied, BSS zeroed, the dynamic library region, the heap and the stack, each the larger of what the header declares and what was asked for at run time.
9. The metadata section, when there is one: a malformed section is refused; a record the VM does not use, its tag known or not, is skipped by its length (`.kqo` §5, record frame).
10. The imports (§8.1), then the entry function runs.

When the program, or a `.kqd` it has loaded, loads a dynamic library, the loader compares their compatibility sections, both ways ([`compat.md`](compat.md) §4): what each was built against of the other must be what the other offers, else the load fails (`KQVM-E201` to `KQVM-E203`). The metadata's `api_data` and `api_index_data` are not read for this: they are the tools' (`koloq` specification 9.9).

### 13.1 The load-time verifier

The VM is not a sandbox: a Koloq program has `ffi`, `process` and `fs`, the rights of a native program, and trust comes from where the code comes from (signed packages, `kqapp`). What the VM guarantees is that a malformed file is **refused when it is loaded, never run wrongly**. Before any code of a module runs — the executable, and each `.kqd`, at start-up or loaded later through `lang.dynlib`, once its imports are bound — the verifier (`vm/src/core/verify.c`) makes one pass over each function. It reads the operand shapes from the opcode table ([`opcodes.md`](opcodes.md)) and holds **the code that can run** to these rules:

| rule | what is checked |
|---|---|
| V-O1 | every opcode exists; an instruction of two words has its second word inside the function |
| V-O2 | the pc never runs past the function's last word |
| V-S1 | every slot operand (`s`) is a slot of the frame (`< frame_size`), the slot of an extension word too |
| V-S2 | a window of slots (the arguments of a call, of a native or of a message; a result of `1 + ret_slots` slots) lies inside the frame |
| V-J1 | every jump lands inside the function, on the first word of an instruction -- in code nothing reaches too |
| V-K1 | every `K` (and every type `t` but `narrow`'s, an actor call's `m`, `mget`'s type) is an index of the function's `K[]` |
| V-K2 | every type operand (`t`, `narrow`'s held in `C`, `mget`'s) names a type a file may name: a primitive, `string`, `address`, `wchar`, an actor reference, a `future`, or a user type below `0xFFFF` -- never a tag of the VM's own (a string block, a pool string, an interior address, a held object, `none`, an id nothing defines, a message's transfer) |
| V-I1 | every function, global, field (with `field_base`), import and `try` index is inside its table |
| V-T1 | a `try` entry: `start <= end`, its range, handler and `finally` on instructions of the function; its `finally` starts with `finally T` naming the first entry of that range |
| V-F1 | the record: each local's slot and the parameter slots inside the frame |
| V-N1 | every native a `calln` names (`N`) is one this VM has: a file built by a later toolchain, whose code calls a native added since, is refused at load (`native 0x0F70, which this VM does not have: update the runtime`) rather than faulting at the call. The VM's list is `vm/src/core/native_ids.c`, written from the natives' dispatchers by `vm/tools/gen_native_ids.sh` and checked by the gate |
| V-G1 | a `storeg` to a global the file marks `CONSTANT` (a module's `val`, `rtti.md` section 6) is in a function whose name starts with `__init__`: only its module's `__init__` gives a `val` its value, before any actor reads it without the globals' lock |

**What can run.** The verifier follows the code from the function's first word and from the `try` table's entries, along the fall-throughs and the jumps; code that nothing reaches is not held to the rules, except V-J1: its jumps, too, land on an instruction of the function (a `jmp` to the function's end is refused even after a `ret`). A `try` entry whose `exception_type_id` is `none` (255) accepts no exception: its handler is not an entry. A `finally` the VM enters from the table holds a parked exception, which its `finally_end` raises again: on that path, `finally_end` does not fall through.

**Refusal.** An executable is refused with *code refused by the load-time verifier*, after the first violation, for instance `kqvm: the program: function 0 (main), word 0: V-J1 jump to word 101 of a function of 2 words`. A refused `.kqd` is not registered; the reason is the registry's detail, and `lang.dynlib` raises `DynLibException` in the running program.

**Constants.** The loader refuses a `K[]` entry whose type is a tag of the VM's own (as V-K2 says) or does not fit in 16 bits: such a constant would carry that tag into a slot.

**What the verifier does not check**: the type of what a slot holds. The VM keeps its run-time checks of tags. A by-value composite spans `1 + n` slots, `n` from its type at run time; each copy of one between slots and memory is bounded by the VM's slot region, and faults past it.

## 14. Disassembly

`kqdis prog.kqx` prints the types, the data and BSS globals, and every function with its parameters, locals and frame size, each instruction with its word index (`toolchain/tools/kqdis/`, `kqtc.asm.render`).

## 15. Relationships with other Koloq formats

| Format | Role | Producer | Consumer |
|--------|------|----------|----------|
| `.kq` | Source file | Editor / user | `kqc` compiler |
| `.kqa` | Assembly source | Editor / `kqc` | `kqa` assembler |
| `.kqo` | Object file | `kqc` / `kqa` | Linker |
| `.kqs` | Static library | Linker | Linker, compiler |
| `.kqd` | Dynamic library | Linker | VM, linker, compiler |
| `.kqx` | Executable | Linker | Koloq VM |

An `.kqx` is fully linked: no relocation table, no export table. It is the only Koloq format the VM starts.

## 16. References

- `toolchain/kqtc/format/headers/headers.kq` — the executable header
- `toolchain/kqtc/linker/link/link.kq` — `kql` linking an executable, dead code elimination
- `toolchain/kqtc/format/opcode/opcode.kq` — the instruction words (generated by `vm/tools/gen_opcodes.py`, with [`opcodes.md`](opcodes.md) and `vm/include/kqvm/opcode.h`)
- `toolchain/tools/kqdis/` — its disassembly
- `vm/src/core/loader.c` — `kqvm_parse_header`, the RTTI tables shared with `.kqd`, the memory
- `vm/src/core/program.c` — the C VM loading it
- [`rtti.md`](rtti.md) — the RTTI section
