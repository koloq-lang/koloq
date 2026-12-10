# 4. Loading a program

> **In short.** The loader reads a `.kqx` file within checked bounds: the 112-byte
> header and its **ABI identity**, TEXT as an array of **32-bit words**, then the RTTI
> section: strings, types, globals, the **function table** (parameter and local slots,
> live ranges, `K[]` constants, `try` table), the **field table** and the **imports
> block**. It computes what depends on the types (parameter slots, slots of a composite
> result, function references), finds the entry function, reserves the arena and copies
> DATA and POOL into it. The result, an `kqvm_program_t`, contains module 0
> (`kqvm_prog_t`), which the VM executes as is, word by word. Before `main`, `kqvm_run`
> loads the libraries the program imports functions from and binds its imports.

| | |
|---|---|
| **Code** | `include/kqvm/program.h`, `src/core/program.c` (`kqvm_load_kqx_bytes`, function and field tables, imports, libraries), `include/kqvm/loader_internal.h`, `src/core/loader.c` (bounded reader, header, strings, types, globals, `kqvm_abi_identity`, `kqvm_mem_arena_init`), `include/kqvm/loader.h` (`kqvm_load_status_t`), `src/core/dynlib.c`, `src/core/dynlib_load.c` (library registry), `src/main.c` (`kqvm_run`, `kqvm_bind_libraries`) |
| **Prerequisites** | [02 Memory](02-memory.md) (the arena, the globals), [03 Types and RTTI](03-types-and-rtti.md) |

---

## 4.1 What the loader produces: `kqvm_program_t`

| Field | Content |
|---|---|
| `mem` | The arena: DATA, POOL, BSS, `.kqd` region, heap, stack region ([02](02-memory.md)). |
| `rtti` | Strings, types, globals ([03](03-types-and-rtti.md)). |
| `debug` | File and line tables of the DEBUG section, in word indexes. Empty if the program was compiled without debug information. |
| `text`, `text_words` | The words of TEXT, in a **separate** array, outside the arena (4.4). |
| `entry_point` | The index of the first word of `main`, as the header gives it. |
| `prog` | Module 0, which the VM executes (`kqvm_prog_t`, 4.11): its functions, its fields, its RTTI table, its imports. |
| `fns`, `fields` | The arrays that `prog.fns` and `prog.fields` point to. |
| `abi` | The ABI identity read from the header, kept for the refusal message. |
| `dynlibs` | The registry of the `.kqd` files of the DYNLIB region ([17](17-libraries.md)); `NULL` when the region has size 0. |
| `dep_names`, `import_names`, `krelocs`, `imports` | The imports block and its binding (4.8). |

`kqvm_program_destroy` frees everything. On failure, `prog` is left zeroed, except
`abi`: there is nothing to destroy, and the caller can name both identities.

## 4.2 Bounded reading and the header

Every read goes through an `kqvm_reader_t` (`loader_internal.h`): each integer is
assembled little-endian byte by byte, never through a `memcpy` in host order, and the
`error` flag **stays set** from the first out-of-bounds read on. A record is read in
one go and checked once at the end. Before allocating a table, the loader compares its
number of entries with the remaining bytes (at least 24 bytes
per function, a lower bound: the record of 4.6 takes 32; a field 16, a `try` entry 20): an absurd count is refused without allocating.

`kqvm_parse_header` reads the header of the `.kqx`:

| Offset | Field | Role |
|---|---|---|
| `0x00` | `"KQEX"` | otherwise `KQVM_LOAD_ERR_BAD_MAGIC` |
| `0x04` | `version_major`, `version_minor`, `endianness`, reserved | major 2 only; `endianness` 0 (little-endian) |
| `0x08` | `entry_point` (u32) | word index of the start of `main` |
| `0x0C` | `data_offset`, `data_size`, `bss_size`, `pool_offset`, `pool_size`, `text_offset`, `text_size`, `rtti_offset`, `rtti_size`, `debug_offset`, `debug_size` (u32) | the sections |
| `0x38` | `heap_size`, `stack_size` (u64) | what the program declares itself (`kqc --heap-size`): a minimum |
| `0x48` | `metadata_offset`, `metadata_size` (u32) | the metadata section |
| `0x50` | `abi` (32 ASCII bytes, padded with NUL) | the ABI identity (4.3) |

`data_offset` gives the size of the header, since DATA follows it: a major-2 file has a
`data_offset` of at least `0x70` (112), otherwise `KQVM_LOAD_ERR_BAD_METADATA`.
`kqvm_load_kqx_bytes` then refuses any major other than 2 (`KQVM_LOAD_ERR_BAD_VERSION`),
checks that each section fits in the file (`KQVM_LOAD_ERR_TRUNCATED`) and that
`text_size` is a multiple of 4 (`KQVM_LOAD_ERR_BAD_TEXT`). The heap and stack sizes
retained are the larger of those of the header and those of the command line.

## 4.3 The ABI identity

A file carries the identity of the toolchain that produced it; the VM executes only its
own. The identity is **the version and the format revision**: `1.0.0-beta.5+f2`.
`kqvm_abi_identity()` (`loader.c`) returns `KQVM_ABI` (`version.h`), which
`build/version.sh` writes from `VERSION` (`version`, `format`); `kqvm --abi` prints
it. The format revision is raised (`version.sh bump-format`) as soon as a format, or a
VM layout that the binaries carry, changes.

```
kqvm: prog.kqx: ABI mismatch: the file was built for 1.0.0-beta.5+f1, this VM is 1.0.0-beta.5+f2
```

The comparison is a string equality (`strcmp`): two builds of the same version and the
same format accept each other, another version or another revision are refused. The
same check applies to each `.kqd` the program loads ([17](17-libraries.md)).

## 4.3 bis The loading order (`kqvm_load_kqx_bytes`)

```mermaid
flowchart TB
    H["header: magic, major 2,<br/>ABI identity, section bounds"] --> T["TEXT: little-endian words<br/>→ prog->text"]
    T --> R["RTTI section (4.5): strings, types,<br/>globals, functions, fields, imports"]
    R --> F["RTTI table frozen (kqvm_rtti_freeze)"]
    F --> S["kqvm_program_slot_counts:<br/>parameter and composite result slots"]
    S --> FR["kqvm_program_function_refs:<br/>function-typed K[] → KQVM_FNREF(0, index)"]
    FR --> E["entry function:<br/>the one that starts at entry_point"]
    E --> V["load-time verifier (4.12 bis):<br/>refusal KQVM_LOAD_ERR_BAD_CODE"]
    V --> D["DEBUG section (kqvm_debug_parse)"]
    D --> A["arena (kqvm_mem_arena_init),<br/>.kqd registry"]
    A --> M["metadata (kqvm_meta_read):<br/>kept to check each .kqd"]
    M --> OK(["KQVM_LOAD_OK"])
```

`kqvm_load_kqx_file` reads the whole file (`pal_read_file`), calls
`kqvm_load_kqx_bytes`, then gives the registry the program's base name, which interface
messages quote. `kqvm_load_kqx_bytes` also installs
`kqvm_dynlib_load_hook = kqvm_dynlib_load_program`: a `.kqd` is loaded by the same code
as the executable (4.11).

**What follows, in `kqvm_run` (`main.c`)**: `kqvm_cpu_init` on the arena and the RTTI
table, `kqvm_vm_init` (the window of `main`, [05](05-execution.md)), then
`kqvm_bind_libraries` (4.8). Only then does `kqvm_vm_run` execute the first word.

## 4.4 TEXT: words

TEXT is read word by word, each word assembled little-endian into host order, into
`prog->text` (`pal_alloc`). A function points into this array
(`fn->code = text + start`); a word index in TEXT (`fn->start + (pc - fn->code)`) is
what the `try` table, the live ranges of locals, the DEBUG section, the debugger and
the traces share.

**The loader decodes nothing.** The VM executes the words as they are
([5.2](05-execution.md#52-the-instruction-word)), and the checks are made at run time, where they cost
nothing more:

| Faulty word | Effect |
|---|---|
| opcode without a block in the loop | fault when it executes (`L_UNIMPLEMENTED`) |
| index of `K[]`, of a function, of an import, of a field outside its table | fault of the instruction |
| slot beyond `frame_size` in an actor call, a `calln`, a composite `clone` | fault of the instruction |
| jump out of the function | not checked: the compiler and the assembler do not emit it |

TEXT is not in the arena: a program can neither read it nor write it. A value that
designates code is a **function reference** (module, index:
[6.9](06-calls.md#69-function-references-and-modules)), never a word address. A return address exists only in the
VM's call stack, in C memory.

The words are **shared**: the root CPU and all actors execute the same `prog->text`,
read-only. Nothing writes into TEXT after loading.

## 4.5 The RTTI section

`kqvm_parse_rtti` (`program.c`) reads, in this order:

| Part | Reader | What it gives |
|---|---|---|
| `"RTTI"`, number of globals, of functions, of pool constants (u32) | `kqvm_parse_rtti` | the counts |
| string pool | `kqvm_parse_string_pool` (`loader.c`) | the names (types, functions, fields, locals, imports), u32 length then bytes |
| type registry | `kqvm_parse_type_registry` | the type table ([03](03-types-and-rtti.md)) |
| globals table | `kqvm_parse_globals_table` | each global at its address: DATA from 0, BSS from `data_size + pool_size`; the globals typed `POOL` retagged `STRING` (`kqvm_retype_pool_globals`) |
| pool constants | `kqvm_read_pool_constants_table` | read and ignored: the `K[]` constants already carry their address |
| function table | `kqvm_parse_functions` | 4.6 |
| field table | `kqvm_parse_fields` | 4.7 |
| class parents | `kqvm_rtti_class_parents_ok` | refusal of a class whose parent is neither a class nor an external type, naming it |
| tagged blocks | `kqvm_parse_blocks` | up to the end of the section, each a 4-byte ASCII tag, a u32 length and its content: `IMPT` the imports (`kqvm_parse_imports`, 4.8), `RCVR` the receivers, `XCLS` the `exclusive` classes (`kqvm_parse_exclusives`, [3.2](03-types-and-rtti.md#32-the-rtti-table)), `OWNT`, `fsig`, `tnam`; a known block twice refuses the section; an unknown block is skipped when its tag starts with a lowercase letter (optional), and refuses the section otherwise; no block if the section ends with the field table |

Any inconsistency returns `KQVM_LOAD_ERR_BAD_RTTI`. The RTTI table is then **frozen**
(`kqvm_rtti_freeze`): the facts that instructions consult constantly (width of a type,
composite or reference, fields to trace) are precomputed once.

## 4.6 The function table

Each function is a record:

```text
start (u32), end (u32)          ; word indexes in TEXT, [start, end)
name_idx (u32)                  ; in the string pool
return_type (u32)
params (u8)                     ; the declared parameters
frame_size (u8)                 ; slots touched, callee windows excluded
flags (u16)                     ; bit 0: the result is a by-value composite
field_base (u32)                ; the start of the function's block in the field table
params × { name_idx u32, type_id u32, slot u8 }
local_count (u32)
local_count × { name_idx u32, type_id u32, slot u8, start u32, end u32 }
k_count (u16)
k_count × { type_id u32, value }
try_count (u16)
try_count × { start u32, end u32, handler u32, finally u32, exc_type u32 }
```

`kqvm_parse_functions` makes one `kqvm_fn_t` per function (`vm.h`):

| Field of `kqvm_fn_t` | Value |
|---|---|
| `code`, `start`, `count` | `text + start`, `start`, `end - start`; refused if `start > end` or `end > text_words` |
| `name_idx`, `return_type` | as is |
| `params` | the number of declared parameters |
| `param_count` | the number of **slots** of the parameters, computed after the types are read (below) |
| `frame_size` | refused if smaller than `params` |
| `ret_slots` | 0, or the number of payload slots of the composite result (below) |
| `locals`, `local_count` | the parameters first, live throughout the function (`start` 0, `end` `UINT32_MAX`), then the locals with their slot and their range `[start, end)` in word indexes |
| `k`, `k_count` | the constants, already in slot form (`kqvm_read_k`) |
| `tries`, `try_count` | the `try` table ([09](09-exceptions.md)); `finally` is `UINT32_MAX` when there is none, `exc_type` 0 for a "catch all" |
| `module`, `field_base` | the module (`&prog->prog`) and the field block |

**The `K[]` constants.** The `type_id` of an entry gives its width (`kqvm_k_width`) and
what the slot becomes:

| Type of the entry | Bytes | Slot |
|---|---|---|
| `int8` … `uint64`, `bool`, `char` | its width | the integer, sign- or zero-extended to 64 bits |
| `float32`, `float64` | 4, 8 | widened to `double` |
| `POOL` (14) | 4: an offset in POOL | tag `STRING`, value `pool_base + offset`: a string usable as is |
| a user type | 4 | the raw value: the index of a function for a function type, the null value of a reference type, a type identifier, a method identifier |
| any other type | — | the file is refused |

**What depends on the types**, once the table is frozen:

- `kqvm_program_slot_counts` computes `ret_slots = ⌈width / 16⌉` when bit 0 of `flags`
  is set, and `param_count`: the slot of the last parameter plus its slots, a by-value
  struct or tuple taking its tag slot and its payload slots, a variant a single slot.
  An unknown width, or parameters that go beyond `frame_size`, return
  `KQVM_LOAD_ERR_BAD_RTTI` (with `KQVM_TRACE_DYNLIB`, the message names the function).
- `kqvm_program_function_refs` turns a constant of a type of kind FUNCTION into a
  **function reference** `KQVM_FNREF(module, index)`. A null constant of a reference
  type is not of this kind and stays 0.

**The entry function** is the one whose `start` equals `entry_point`; if there is none:
`KQVM_LOAD_ERR_BAD_TEXT`. `prog.entry` keeps its index.

## 4.7 The field table

```text
field_count (u32)
field_count × { owner_type u32, name_idx u32, offset u32, type_id u32 }
```

An entry (`kqvm_field_t`) gives the offset of a field from the first byte of the object
(a class: after its first word), and its storage type. `getf a, b, F` reads entry
`fn->field_base + F`: each function has its block, which starts at `field_base`, so a
field index fits in one byte whatever the size of the module's table. The loader checks
that each `field_base` is inside the table; the index itself is checked at each access
(`FIELD_OR_FAULT`). The VM reads the offset and the type in the table, never in the
object ([2.6](02-memory.md#26-reading-and-writing-typed-memory)).

## 4.8 Imports and binding

A program calls a function of a dynamic library with `callx A, Bx`: entry `Bx` of its
module's **import table**, bound before `main` starts. The imports block, at the end of
the RTTI section:

```text
"IMPT"
dep_count (u32),    dep_count × pool_idx (u32)        ; the libraries, by name
import_count (u32), import_count × pool_idx (u32)     ; the imported functions, by symbol
reloc_count (u32),  reloc_count × { fn u32, k u32, import u32 }   ; K[] constants to bind
```

Binding is done in `kqvm_run`, once the VM is set up, by `kqvm_bind_libraries`:

1. each dependency is opened in order (`kqvm_cpu_dynlib_open`): loaded into the DYNLIB
   region, its own dependencies first, its `__init__` run once through a nested call
   ([17](17-libraries.md));
2. `kqvm_program_bind_imports` resolves each symbol among the loaded libraries
   (`kqvm_dynlib_resolve_symbol`): it must be an exported **function**, and designate a
   function of its library's table;
3. the `imports` table receives the `kqvm_fn_t*`; each relocation writes the function
   reference into its `K[]` constant (tag `ADDRESS`), for a `loadk` that takes an
   imported function as a value.

| Failure | Message |
|---|---|
| library not found, or interface that differs | `kqvm: dl_open '<name>.kqd': <reason>` |
| its `__init__` faulted | `kqvm: <prog>: the initialisation of the library '<name>' failed` |
| symbol missing | `kqvm: <prog>: the function '<symbol>' is exported by no library loaded` |

The program does not start, and `kqvm` exits with code 1.

## 4.9 The arena

`kqvm_mem_arena_init(mem, data, data_size, pool, pool_size, bss_size, dynlib_size,
heap_size, stack_size)` (`loader.c`):

1. reserves `data + pool + bss + dynlib + heap + stack` bytes at once
   (`pal_mem_reserve`);
2. commits the globals and the DYNLIB region, then the stack region; the heap will
   commit itself ([2.1.1](02-memory.md#211-reserve-then-commit));
3. copies DATA at 0, POOL right after it; BSS stays zero, like everything just
   reserved;
4. places DYNLIB, then the heap (free lists and GC state initialised), then the stack
   region.

The `.kqd` registry is created when `dynlib_size` is not zero
(`kqvm_dynlib_registry_init` on the region, `kqvm_dynlib_registry_attach_program` on the
program's RTTI table) and stored in `prog->dynlibs` and `prog->prog.dynlibs`.

**The arena is zeroed.** A BSS global, a field never written, a padding byte are 0
without any write: that is the null reference and the empty string of every type
([2.1.2](02-memory.md#212-offsets-and-address-0)).

## 4.10 DEBUG and metadata

- **DEBUG** (`kqvm_debug_parse`, `debuginfo.c`): files, lines, inline entries, in word
  indexes. An absent or unreadable section leaves `debug` empty; traces then give the
  function names without lines. `kqvm_run` gives it to the CPU (`cpu.debug`), for traces
  and for the debugger.
- **Metadata** (`kqvm_meta_read`, `metadata.c`): the interfaces the program was
  compiled against, and its package identity. A malformed section is refused
  (`KQVM_LOAD_ERR_BAD_METADATA`, the reason printed first). With a registry, they are
  kept (`program_meta`): each loaded `.kqd` is compared with them
  ([17](17-libraries.md)).

## 4.11 Modules

A running program is a set of **modules**. The executable is module 0; each loaded
dynamic library receives an identifier from the registry (from 1, never reused). Each
module is an `kqvm_prog_t`:

| Field | Module 0 (`kqvm_program_t.prog`) | Library (`lib->prog->prog`) |
|---|---|---|
| `fns`, `fn_count`, `fields`, `field_count` | its tables | its tables |
| `entry` | the index of `main` | — |
| `rtti` | the program's table | the library's table, for its names and its globals; its types are imported into the program's |
| `id` | 0 | the registry identifier |
| `dynlibs` | the registry | the registry |
| `imports`, `import_count` | bound by `kqvm_program_bind_imports` | bound when the library is loaded |
| `modules`, `module_count` | `NULL`: modules are found through the registry | — |

Operands that index a table (`callk`, `callb`, `callx`, `loadfn`, a field index, a
global index) **count in the tables of the current function's module**
([5.4](05-execution.md#54-slots-and-the-constants-k)). `kqvm_vm_module_by_id` finds a module by its identifier:
in `prog->modules` when the list exists (a program written in C for the tests),
otherwise in the registry (`kqvm_dynlib_by_id`). A function without a module
(`fn->module == NULL`, programs written in C) belongs to the VM's program.

**A library is loaded by the same code** (`kqvm_dynlib_load_program`, called by the
registry in two passes):

| Pass | Work |
|---|---|
| 0 | its words and its RTTI section read like those of an executable (`kqvm_parse_rtti`), its globals at their addresses in the DYNLIB region; the registry then reads its types |
| 1 | once its types are imported: the types of its functions, locals, `try` entries and fields remapped to the program's (`kqvm_dynlib_map_type`); its imports bound; its `K[]` relocations applied (`TYPE_ID`: a remapped type identifier; `TEXT_BASE_OFFSET`: a function reference, of the library or imported); `kqvm_program_slot_counts` against the program's RTTI table |

The details of the registry, the region and symbol resolution are in
[chapter 17](17-libraries.md).

## 4.12 Refusals

| Status | `kqvm` message (`kqvm_load_error`) |
|---|---|
| `KQVM_LOAD_ERR_FILE` | `cannot read the file` |
| `KQVM_LOAD_ERR_BAD_MAGIC` | `not a .kqx file` |
| `KQVM_LOAD_ERR_BAD_VERSION` | `not a file of this format (version 2)` |
| `KQVM_LOAD_ERR_BAD_ENDIAN` | `not little-endian` |
| `KQVM_LOAD_ERR_TRUNCATED` | `truncated` |
| `KQVM_LOAD_ERR_OUT_OF_MEMORY` | `out of memory` |
| `KQVM_LOAD_ERR_BAD_RTTI` | `malformed RTTI section` |
| `KQVM_LOAD_ERR_BAD_TEXT` | `malformed TEXT section` |
| `KQVM_LOAD_ERR_BAD_METADATA` | `malformed header or metadata section` |
| `KQVM_LOAD_ERR_BAD_ABI` | `ABI mismatch: the file was built for …, this VM is …` (4.3) |
| `KQVM_LOAD_ERR_BAD_CODE` | `code refused by the load-time verifier`, preceded by the first violation (4.12 bis) |

Each message is prefixed with `kqvm: <file>: ` and `kqvm` exits with code 1. Under the
debugger, the `launch` request fails with the same text, except for the ABI identity,
which `kqvm_run` reports before it has answered the client.

## 4.12 bis The load-time verifier (`verify.c`)

The VM is not a sandbox, but a malformed file is **refused at load time, never executed
wrongly**. Dispatch already checks most indexes at run time (`K`, fields, globals,
functions, imports, `try`, number of arguments); the verifier checks what dispatch does
not: slots, jumps, a pc that leaves its function, the second word of an extended
instruction and the `try` table. `kqvm_verify_load` makes one pass per function, for the
executable (after the entry function) and for each `.kqd` (at the end of pass 1 of
`kqvm_dynlib_load_program`, before the library is added to the registry and before its
`__init__`). The rules (V-O1 to V-F1) are in the specification, `koloq/doc/format/kqx.md`
§13.1.

What you need to know to change it:

- **Driven by the opcode table** (`kqvm_op_sig`, generated from `opcodes.md`): the
  operand letters (`s`, `K`, `J`, `f`, `g`, `F`, `t`, `m`, `n`, `i`, `T`) are decoded
  once per module. A new opcode needs nothing written here, except for a new letter or a
  second word (`kqvm_op_extended`, in `verify.h`, which the debugger also reads).
- **Only reachable code is checked**: from the first word and from the entries of the
  `try` table, in two states (normal flow; `finally` entered through the table, where
  `finally_end` re-raises the exception and does not continue). The compiler leaves dead
  code; a clause of type `none` (255) is not an entry point.
- **The `finally` of a clause starts with `finally T`** of the first clause of the same
  scope: it is under that clause that the VM sets the exception aside (`kqvm_vm_raise`).
- **The content of slots is not typed** by the verifier; the width of a composite value
  (`1 + n` slots, `n` from the type at run time) is bounded at each copy by the VM's
  slot region (`kqvm_vm_slots_room`, `cpu.c`).
- **Variables**: `KQVM_VERIFY_REPORT=1` (or a path) writes each violation and the cost
  of each module, without changing anything else; `KQVM_NO_VERIFY` turns verification
  off, for VM development only (not documented for users).
- **The reference survey** is the whole native suite under
  `KQVM_VERIFY_REPORT=<file>`: the sweep alone does not contain everything
  (13_exceptions).

## 4.13 Invariants to preserve

- **Every read of the file goes through the bounded reader**, and an entry count is
  compared with the remaining bytes before anything is allocated.
- **A word index is the only code address**: the function table, live ranges, `try`,
  DEBUG, the debugger and traces all speak in TEXT words.
- **TEXT is read-only after loading**, because all actors execute the same array
  without a lock.
- **What depends on a type width is computed after the registry is read** and, for a
  library, against the program's table once its types are imported: `param_count` and
  `ret_slots` decide which slots the VM copies and zeroes.
- **A constant of a function type is an `KQVM_FNREF` reference** once loaded, never a
  bare index: 0 stays the null value.
- **Imports are bound before the first word of `main`**, and a missing symbol stops the
  program: `callx` only checks that the entry is present.
- **On failure, the `kqvm_program_t` is reset to zero** (except `abi`): the caller
  destroys nothing.

## 4.14 Testing the loader

| Test | Covers |
|---|---|
| `tests/test_vm_loader.c` | `.kqx` files written in memory, loaded by `kqvm_load_kqx_bytes` and executed; refusal of another major, of another ABI identity, of a truncated file; the verifier: one refused program per rule, a refused `.kqd`, three valid programs that must pass (dead code, `finally` entered through the table, `finally` shared by two clauses). `test_vm_loader --write <path>` writes the `fib` program for `bin/kqvm` |
| `tests/test_vm_modules.c` | a program and a library loaded beside it, each with its own tables |
| native suite and sweeps | everything the toolchain produces ([19](19-tests.md)) |
