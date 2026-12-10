# KQD — Koloq Dynamic Library File Format

This document describes the **Koloq Dynamic Library** format (`.kqd`). A `.kqd` file is produced by the **Koloq linker** (`kql -D`, or `kqc --kqd`, which drives it) from `.kqo` objects and the `.kqs` static libraries they use. The VM loads it beside a running program: implicitly, before `main`, for the libraries a program or a library was linked against (`kqc --link-dynamic`), or explicitly at run time (`lang.dynlib.load`).

## 1. Overview

An KQD file is a self-contained module with the tables a loader needs:

- a **header** with the section offsets, the flags, the init and fini functions and the toolchain's **ABI identity**;
- an **export table**: the functions, globals and types the library offers;
- an **import table**: the functions it needs from other dynamic libraries;
- a **dynamic relocation table**: the values the loader patches once the library is placed;
- a **dependencies table**: the dynamic libraries to load before it;
- a **Global Offset Table (GOT)** and an empty **Procedure Linkage Table (PLT)**;
- the **data**, **constant pool**, **text** and **RTTI** sections, as in an executable;
- a **string pool** for the names of the tables above;
- optional **debug** and **metadata** sections;
- from the revision `f6`, a **compatibility section**: what the library offers and what it depends on ([`compat.md`](compat.md)).

All primitive values are encoded in **little-endian** byte order. The header is 144 bytes from the revision `f6` (136 before it), a multiple of 8.

## 2. File layout

```text
+----------------------------------+
| Dynamic Library Header (144)     |
+----------------------------------+
| Export Table                     |
+----------------------------------+
| Import Table                     |
+----------------------------------+
| Dynamic Relocation Table         |
+----------------------------------+
| Dependencies Table               |
+----------------------------------+
| Global Offset Table (GOT)        |
+----------------------------------+
| Procedure Linkage Table (empty)  |
+----------------------------------+
| Data Section                     |
+----------------------------------+
| Constant Pool Section            |
+----------------------------------+
| Text Section                     |
+----------------------------------+
| RTTI Section                     |
+----------------------------------+
| String Pool                      |
+----------------------------------+
| Debug Section (optional)         |
+----------------------------------+
| Metadata Section (optional)      |
+----------------------------------+
| Compatibility Section (optional) |
+----------------------------------+
```

The linker (`kqtc.linker.dynamic.DynamicWriter`) lays the tables and sections out in this order, each right after the previous one; a reader goes by the header's offsets.

## 3. Dynamic Library Header

The header is `kqtc.format.headers.DynamicLibraryHeader` (`toolchain/kqtc/format/headers/headers.kq`); the C VM reads it in `dl_parse_header` (`vm/src/core/dynlib_load.c`).

| Offset | Size | Field | Description |
|--------|------|-------|-------------|
| 0x00   | 4 bytes | `magic` | ASCII `KQDL` (`0x4B51444C`) |
| 0x04   | 1 byte  | `version_major` | `0x02` |
| 0x05   | 1 byte  | `version_minor` | `0x00` |
| 0x06   | 1 byte  | `endianness` | `0x00` = little-endian (the only one supported) |
| 0x07   | 1 byte  | `flags` | Combination of `DynamicFlags` |
| 0x08   | 4 bytes | `num_exports` | Number of export entries |
| 0x0C   | 4 bytes | `export_table_offset` | Offset of the export table |
| 0x10   | 4 bytes | `export_table_size` | Size of the export table |
| 0x14   | 4 bytes | `num_imports` | Number of import entries |
| 0x18   | 4 bytes | `import_table_offset` | Offset of the import table |
| 0x1C   | 4 bytes | `import_table_size` | Size of the import table |
| 0x20   | 4 bytes | `reloc_table_offset` | Offset of the dynamic relocation table |
| 0x24   | 4 bytes | `reloc_table_size` | Size of the dynamic relocation table |
| 0x28   | 4 bytes | `deps_table_offset` | Offset of the dependencies table |
| 0x2C   | 4 bytes | `deps_table_size` | Size of the dependencies table |
| 0x30   | 4 bytes | `got_offset` | Offset of the GOT |
| 0x34   | 4 bytes | `got_size` | Size of the GOT |
| 0x38   | 4 bytes | `plt_offset` | Offset of the PLT |
| 0x3C   | 4 bytes | `plt_size` | Size of the PLT (`0`) |
| 0x40   | 4 bytes | `data_offset` | Offset of the data section |
| 0x44   | 4 bytes | `data_size` | Size of the data section |
| 0x48   | 4 bytes | `bss_size` | Total BSS size |
| 0x4C   | 4 bytes | `pool_offset` | Offset of the constant pool |
| 0x50   | 4 bytes | `pool_size` | Size of the constant pool |
| 0x54   | 4 bytes | `text_offset` | Offset of the text section |
| 0x58   | 4 bytes | `text_size` | Size of the text section, in bytes (a multiple of 4) |
| 0x5C   | 4 bytes | `rtti_offset` | Offset of the RTTI section |
| 0x60   | 4 bytes | `rtti_size` | Size of the RTTI section |
| 0x64   | 4 bytes | `string_pool_offset` | Offset of the string pool |
| 0x68   | 4 bytes | `string_pool_size` | Size of the string pool |
| 0x6C   | 4 bytes | `debug_offset` | Offset of the debug section |
| 0x70   | 4 bytes | `debug_size` | Size of the debug section; `0` = none |
| 0x74   | 4 bytes | `metadata_offset` | Offset of the metadata section |
| 0x78   | 4 bytes | `metadata_size` | Size of the metadata section; `0` = none |
| 0x7C   | 4 bytes | `init_offset` | Index + 1 of the library's init function in its functions table; `0` = none |
| 0x80   | 4 bytes | `fini_offset` | Index + 1 of its fini function; `0` = none |
| 0x84   | 4 bytes | `abi_idx` | String pool index of the ABI identity |
| 0x88   | 4 bytes | `compat_offset` | Offset of the compatibility section ([`compat.md`](compat.md)); from the revision `f6` |
| 0x8C   | 4 bytes | `compat_size` | Size of the compatibility section; `0` = none; from the revision `f6` |

**`compat_offset`, `compat_size`.** From the revision `f6`, the header ends at `0x90` with the place of the compatibility section: what the library offers, and what it uses of the libraries it was linked against without including them, each declaration with its ABI fingerprint ([`compat.md`](compat.md) §2). The linker writes it, merged from its units'; the VM reads it when it loads the library (`compat.md` §4). A header of an earlier revision ends at `0x88` and has none. The export table follows the header: a reader knows the header has the two fields by an `export_table_offset` of `0x90` or more, as a reader of an executable knows its own by its `data_offset` ([`kqx.md`](kqx.md) §3).

**`abi_idx`.** The ABI identity is the one an executable carries ([`kqx.md`](kqx.md) §3): the toolchain's version without its build metadata and the format revision (`1.0.0-beta.5+f4`), written by `kql`, stored in the library's string pool. The VM refuses a library whose identity it does not accept (the rule of [`kqx.md`](kqx.md) §3: its own identity, or from the first release candidate a reduced one of the same major and revision that is not newer): `mylib.kqd: built for ABI 1.0.0-beta.5+f3, this VM is 1.0.0-beta.5+f4`. So does a link that imports from it (`kql`, `kqc --link-dynamic`): `mylib.kqd: ABI mismatch: the library was built for 1.0.0-beta.5+f3, this toolchain writes 1.0.0-beta.5+f4 -- rebuild it`.

**`init_offset`, `fini_offset`.** The linker names the module's `__init__<module>` function (its globals' initialisation; `.` replaced by `_`) and, with `--fini f`, the generated `__fini__<module>`. The VM runs the init function once, after the library and its dependencies are loaded, the dependencies' first; it does not run the fini function.

### Flags

The `flags` byte is a bitmask of `DynamicFlags`:

| Bit | Value | Name | Description |
|-----|-------|------|-------------|
| `0` | `0x01` | `LAZY_BINDING` | Resolve symbols on first use |
| `1` | `0x02` | `PIC` | Position Independent Code |
| `2` | `0x04` | `BIND_NOW` | Resolve all symbols at load time |
| `3` | `0x08` | `NO_DELETE` | Library cannot be unloaded |
| `4` | `0x10` | `INIT_FIRST` | Initialize before dependents |
| `5` | `0x20` | `FROM_KQA` | Some of the library's code was not compiled by `kqc` (since `f7`) |

The linker writes `LAZY_BINDING` (`--lazy`, the default) or `BIND_NOW` (`--bind-now`). The VM resolves every import when it loads the library, whatever the flags.

The linker writes `FROM_KQA` when a unit it links, its own or one of a static library it links in, has no `module_data` record in its metadata: only `kqc` writes one, so the unit was assembled by `kqa` or written by another producer. The units of the toolchain's standard library (package `std`, whose `base` and `actor` are assembled) do not count. A host that grants a library less trust when its code was not compiled from Koloq reads it; the VM itself does not. The bit is what the toolchain says, not a proof: the library's signature is what a host trusts. A reader older than `f7` ignores it, as it ignores every bit it does not know.

## 4. Export Table

The export table lists the symbols the library offers. Each entry is 20 bytes; there is no count (the header's `num_exports`).

```text
for each export:
    name_idx (uint32)         ; string pool index
    symbol_type (uint8)       ; DynamicSymbolType
    visibility (uint8)        ; DynamicVisibility
    reserved (uint16)
    offset (uint32)           ; by symbol type, below
    size (uint32)             ; in bytes
    type_id (uint32)          ; RTTI type id of the library's registry
```

### Symbol types

| Value | Type | `offset` | Description |
|-------|------|----------|-------------|
| `1` | `FUNCTION` | the function's index in the functions table | Exported function |
| `2` | `DATA` | the global's offset in the library's `DATA \| POOL \| BSS` block (§10) | Exported global variable; `size` and `type_id` are its own |
| `3` | `TYPE` | `0` | Exported type; `size` is its size, `type_id` its id |
| `4` | `LABEL` | the function's index | Resolved as a function |

### Visibility

| Value | Visibility | Description |
|-------|------------|-------------|
| `1` | `PUBLIC` | Visible to all consumers |
| `2` | `PRIVATE` | Visible only within the library |
| `3` | `PROTECTED` | Visible to the library and its descendants |

Only a `PUBLIC` export resolves a symbol; the linker writes every export `PUBLIC`. The exports are, sorted by name within each kind: every function of the library's own units (not of the static libraries linked in), its `__init__` and the accessors `__get_<name>` / `__set_<name>` of its globals among them; the globals of its own units; every exported type of the link.

## 5. Import Table

The import table lists the functions the library calls in other dynamic libraries. Each entry is 20 bytes; there is no count (the header's `num_imports`).

```text
for each import:
    name_idx (uint32)         ; string pool index of the symbol
    lib_name_idx (uint32)     ; string pool index of the library to take it from, 0xFFFFFFFF for any
    symbol_type (uint8)       ; DynamicSymbolType: 1 (FUNCTION)
    binding (uint8)           ; DynamicBinding
    reserved (uint16)
    type_id (uint32)          ; 0
    got_offset (uint32)       ; offset of its entry in the GOT
```

The position of an entry is the **import index** `callx A, Bx` names: the import table is the library's imports table ([`kqx.md`](kqx.md) §6.2). The VM refuses an import of another symbol type.

### Binding

| Value | Binding | Description |
|-------|---------|-------------|
| `1` | `WEAK` | Optional symbol: a miss leaves the import unbound (calling it faults) |
| `2` | `STRONG` | Required symbol: a miss fails the load |

The linker writes every import `STRONG`, from any library. The loader resolves an import with the library's own export of that name first, then with the named library's, then with the first loaded library, in load order, that exports it `PUBLIC`.

## 6. Dynamic Relocation Table

The relocation table says what the loader patches once the library is placed and its types are imported. It begins with a `uint32` count; each entry is 16 bytes.

```text
num_relocations (uint32)
for each relocation:
    reloc_type (uint8)        ; DynamicRelocationType
    section (uint8)           ; 0 TEXT, 1 DATA, 2 GOT, 3 PLT, 4 K
    reserved (uint16)
    offset (uint32)           ; in DATA: a byte offset; in K: a function's index
    symbol_idx (uint32)       ; < import count: an import; 0xFFFFFFFF: the library itself
    addend (int32)            ; in K: the index of the entry in the function's K[]
```

### Relocation types

| Value | Type |
|-------|------|
| `1` | `ABSOLUTE` |
| `2` | `RELATIVE` |
| `3` | `GOT` |
| `4` | `PLT` |
| `5` | `COPY` |
| `6` | `TEXT_BASE_OFFSET` |
| `7` | `TYPE_ID` |
| `8` | `DATA_BASE_OFFSET` |

The text holds indexes, never addresses: no relocation patches it. The linker writes four relocations, and the loader refuses any other combination of type and section:

| Type | Section | What the loader does |
|------|---------|----------------------|
| `TYPE_ID` | `4` (K) | Entry `addend` of function `offset`'s `K[]` holds a type id of the library's registry (a type operand); the loader rewrites it with the id the type received in the program's registry (§12). `symbol_idx` is `0xFFFFFFFF` |
| `TEXT_BASE_OFFSET` | `4` (K) | Entry `addend` of function `offset`'s `K[]` holds a function reference: with `symbol_idx` `0xFFFFFFFF`, the entry's value is the index of a function of the library, made the reference of that function in the library's module (§11); with `symbol_idx` below the import count, the entry becomes the reference of that import's function |
| `TEXT_BASE_OFFSET` | `1` (DATA) | The 8 bytes at `offset` in DATA hold a function: with `symbol_idx` `0xFFFFFFFF`, its index in the library, made the reference of that function in the library's module (§11); with `symbol_idx` below the import count, the reference of that import's function. A global initialized with a function (`pfn : ptr say`) |
| `DATA_BASE_OFFSET` | `1` (DATA) | The 8 bytes at `offset` in DATA hold an offset into the library's `DATA \| POOL \| BSS` block — the value of a `string` global initialized with a constant: `data_size` plus the constant's offset in the pool; the loader adds the address the block was placed at (and `addend`). `symbol_idx` and `addend` are `0` |

## 7. Dependencies Table

The dependencies table lists the dynamic libraries to load before this one. It begins with a `uint32` count; each entry is 16 bytes.

```text
num_dependencies (uint32)
for each dependency:
    name_idx (uint32)         ; string pool index: the library's file name ("core.kqd")
    min_version (uint32)      ; 0x00MMmmpp (major, minor, patch); the linker writes 0
    flags (uint32)            ; DependencyFlags
    reserved (uint32)
```

| Value | Name | Description |
|-------|------|-------------|
| `0x01` | `REQUIRED` | Library must be loaded: a missing one fails the load |
| `0x02` | `OPTIONAL` | Library may be absent |

The linker writes one `REQUIRED` entry per dynamic library the library imports a function from. The loader loads them first, in order, so that the imports resolve and the dependencies' types are in the program's registry when the library's own are imported. The VM does not check `min_version`.

## 8. Global Offset Table (GOT)

The GOT has one 8-byte entry per import, zero in the file, at the import's `got_offset`. The loader places it after the library's BSS (§10) and writes each import's resolved value there: for a function, its reference (§11). The code does not read it: `callx` calls through the imports table the loader binds.

## 9. Procedure Linkage Table (PLT)

The PLT is empty: `plt_size` is `0` and `plt_offset` the end of the GOT.

## 10. Data, Pool, Text and BSS Sections

- **Data section**: the library's initialized globals, as in an executable ([`kqx.md`](kqx.md) §4) but with no null guard, and with every value that needs the library's address left as an offset into its block, patched by a `DATA_BASE_OFFSET` relocation (§6).
- **Constant pool section**: the strings the library's code names, raw ([`kqx.md`](kqx.md) §5). A `K[]` string constant holds an offset in this pool; the loader makes it the constant's address.
- **Text section**: the library's instruction words ([`kqx.md`](kqx.md) §6). The operands that index a table count in the library's own tables.
- **BSS**: not stored; `bss_size` is its size.

The loader allocates one block for the library in the program's dynamic library region ([`kqx.md`](kqx.md) §11) and lays it out `DATA | POOL | BSS | GOT`: DATA copied, POOL copied, BSS zeroed, the GOT after it. The library's globals are at that block's addresses: every actor shares them, as they share the program's. The text is kept apart, as words. A full region fails the load (`kqvm --dynlib-size` makes it larger).

## 11. Modules and function references

The loaded library is a **module** of the running program ([`rtti.md`](rtti.md) §8.5): the executable is module 0, each loaded library gets the next id, never reused, even after an unload. The instructions of a library's functions index the library's own functions table, fields table, globals table and import table. A **function reference** to a library function packs bit 60, the library's module id (bits 32–59) and the function's index (bits 0–31): `callr` runs it in its own module wherever it is called from, and a program function handed to a library is called back the same way. A virtual method table holds functions of any module: a library class's methods are reached through `callm` like any other.

An exported function is resolved to its reference (`FUNCTION`, `LABEL`), an exported global to its address in the library's block (`DATA`).

## 12. RTTI Section

The RTTI section is the one an executable carries ([`rtti.md`](rtti.md)): the library's type registry, globals (offsets in their segment), pool constants, functions table with the `K[]` constants, and fields table, then its tagged blocks ([`rtti.md`](rtti.md) §9 bis). It has no imports block: a library's imports are its import table (§5). It has a receivers block (`RCVR`), empty when no method of the library receives a signal.

Its type ids are the library's own, numbered from `0x100` like any registry, so they overlap the program's. When the library is loaded, every one of its types is imported into the program's registry:

- **the library's own types** -- those its RTTI section's block `OWNT` lists ([`rtti.md`](rtti.md) §9 bis): the types of its own modules and the instances of generics with one of them among their arguments; for a library without the block, those of the modules its metadata lists (`module_data`), else of the module its file is named after -- get entries of their own at each load: they are never joined by name with another load's, so two versions of one module loaded together are two sets of types (two classes of one name are two types: `isfrom` false, `cast` refused), each version's code reading its own fields; the methods of such a class are searched first in the load that defines it. The program's own copy of a type (one it saw when it was compiled against the library) is the exception: the library's type maps onto it;
- a named type the program already has (a type the library exports, which the program saw when it was compiled against the library, and every standard library type the library links in) and an `EXTERNAL` placeholder map onto the program's type of the same name; so does a class, struct or enum that is not of the library's own modules and that a library loaded before brought. A class or struct taken by its name must have the same fields (names and types, in order; an array, pointer, tuple or variant compared by its shape) as the type it is taken for, the same virtual methods in the same order (by name, the signature key included), and parents alike in the same way up the whole chain, or the load is refused (*the type T has another layout than the one already loaded*, followed by *(its parent P)* when a parent differs): an object of it is allocated at one size and read at the other's offsets otherwise, and a virtual call, whose slot each unit fixes when it is linked, reaches another method. Two libraries that each link their own copy of one static library, built from two versions of it, meet this check: a field or a virtual method added to a class, even at the end, is refused;
- any other type — including every synthetic name such as `array#3` or `ptr#1`, which are numbered per registry — is copied under a fresh id, with every type id inside it (fields, parents, elements, variant arms, method signatures) translated.

The loader then rewrites the library's type ids with the program's: the function records (results, parameters, locals, `try` clause types), the fields table (owner and field types), the receivers table (the class and the type that declares the signal), and the `K[]` type operands the `TYPE_ID` relocations name (§6), the interface of an actor call through an interface among them ([`rtti.md`](rtti.md) §8.3). What the library allocates, casts and tests carries the program's ids. The imported types stay described after the library is unloaded (an object of one of them may outlive it); loading the same file again takes the same ids back.

**The program's type table** holds them all, and is not reallocated once the program runs (actors read it without a lock): its capacity is fixed when the executable is loaded, 1048576 entries (the most: a type id is 32 bits) or `kqvm --type-table N` (at least 4096), more when the program itself has more types. The table costs only the entries its types write. A library whose fresh types do not fit is refused (*no room left in the program's type table*). Each library links in the standard library it uses, and its function types count (one per signature). An unloaded library's entries stay described (an object of one of its types may outlive it): a library loaded later maps the types it shares -- by name a class, a struct, an enum or a function type it imports, by shape an array, a tuple, a variant -- onto a live entry first, else onto such a retired one, which it takes up again, its layout checked as a live one's; only its own types take new entries. Unloading a library retires the entries it used but those another loaded library still maps.

## 13. Debug, Metadata and Compatibility Sections

- **Debug section**: optional, the format of the `.kqo` debug section ([`kqo.md`](kqo.md) §11), word indexes in the library's text.
- **Metadata section**: optional, a metadata block of the `.kqo` format, block header included ([`kqo.md`](kqo.md) §5): the merged metadata of the library's modules, prefixed with a `package_data` record when built under `koloq`, with the `api_data` records of the APIs the library was compiled against and the `api_index_data` record of the API it offers: what the documentation and the API index read. The VM does not check them: the compatibility section (below) is its only check. A malformed metadata section fails the load.
- **Compatibility section** (from the revision `f6`): optional, after the metadata section, at `compat_offset` (§3): the section of [`compat.md`](compat.md), the union of the library's units' `offers`, and of their `depends` less the static libraries linked into it. When it loads the library, the VM checks against it, before any of the library's code runs, what the program and each library already loaded depend on in it, and what it depends on in the libraries already loaded, and that a module both it and the host link in is the same one -- the same version and offers ([`compat.md`](compat.md) §4; the refusals `KQVM-E201`, `KQVM-E202`, [`kqvm.md`](../tools/spec/kqvm.md) §6.5). A library is named in a section by its module, its file's name without `.kqd`. A malformed section, or one of a later version, fails the load as a malformed file (`KQVM-E203`).

## 14. String Pool

```text
nb_strings (uint32)
for each string:
    length (uint32)
    utf8 bytes
```

It holds the names of the export, import and dependency tables, then the ABI identity. An index past its end reads as the empty string.

## 15. Production by the linker

The `.kqd` is produced by `kqtc.linker.link.Linker.link_dynamic` (`toolchain/kqtc/linker/link/link.kq`) and written by `kqtc.linker.dynamic.DynamicWriter` (`toolchain/kqtc/linker/dynamic/dynamic.kq`).

A library is linked **self-contained** but for the dynamic libraries it names: `kqc --kqd` loads the static libraries its modules import, and `kql -D` adds the runtime's (`base`, `actor`, `root`, `stdext`, found on the library paths then in `KOLOQ_STD_LIB`); the linker resolves the library's calls into them, and their functions are not exported. So a `.kqd` carries the standard library code it uses, and a standard library module's global state is the library's own.

1. **Dead code elimination**, as for an executable ([`kqx.md`](kqx.md) §12), from every function the library's own units export (its `__init__` among them) instead of an entry point.
2. **Sections, types and relocation**, as for an executable, with no null guard; a pool string held by a global becomes a `DATA_BASE_OFFSET` relocation.
3. **The imports**: a call to a function another dynamic library exports (`--link-dynamic`) becomes `callx` of an import index; a `K[]` reference to one a `TEXT_BASE_OFFSET` relocation naming the import; the library that exports it a `REQUIRED` dependency.
4. **The `K[]` relocations**: a `TYPE_ID` for each type operand, a `TEXT_BASE_OFFSET` for each function reference held in `K[]`.
5. **The exports** (§4), the init and fini functions, the RTTI section with its block `OWNT` ([`rtti.md`](rtti.md) §9 bis), the debug section, the metadata section the compiler gives, the compatibility section merged from the units' ([`compat.md`](compat.md) §1), and the header with the ABI identity.

## 16. Consumption by the loader

The C VM loads a library in `dl_load_new` (`vm/src/core/dynlib_load.c`), with its type import, from a name the program gives (`lang.dynlib.load`, an executable's or a library's dependency):

1. **Finding it.** A name without `.kqd` gets it; an absolute name is used as is; otherwise the directories are tried in order: those given with `kqvm -l` (else `KOLOQ_LIB_DIR`, else `./lib`), then the directory of the program's `.kqx` (a package installed by `koloq` keeps its `.kqx` and its `.kqd` in one `bin/`), then `.`, `./lib`, `/usr/lib/koloq`, `/usr/local/lib/koloq`. `KOLOQ_DYNLIB_ALLOWLIST` (or `--dynlib-allow`), when set, lists the names a program may load. A name already loaded is shared (its reference count bumped).
2. **The header**: the magic, `version_major` `2`, endianness `0`; every table and section within the file.
3. **The tables**: string pool, exports, imports, relocations, dependencies; the **ABI identity**, compared with the VM's; the metadata section; the compatibility section.
4. **The dependencies**, loaded first.
5. **The API check** (§13).
6. **The block** `DATA | POOL | BSS | GOT` in the dynamic library region (§10).
7. **The text and the RTTI section**: the words, the types, the globals at the block's addresses, the functions table, the fields table; the debug section.
8. **The types**, imported into the program's registry (§12). An instance of a generic class or struct (a name holding `<`) that the program or a library loaded before has is that type, once their layouts agree (parents, fields, methods); the template markers the library exports (`<instance>@__template_s<key>`) must carry the key the program's and the loaded libraries' do. The key hashes the generic's **shape**: its type parameters and constraints, its parents, its members in order with their modifiers, the types of its fields, the parameters and results of its methods, written with the names of the parser's kinds, roles and attributes -- not the bodies of its methods nor the values its fields are given, so that two versions of a generic that differ there make instances one program shares. Either difference fails the load (`compiled against another API`), the instance named. Then each of the library's copies of a module's globals is pointed at the unit that has that module already (below).
9. **The imports**, resolved (§5); the `DATA_BASE_OFFSET` relocations applied.
10. **The library's type ids** rewritten (§12), the `K[]` relocations applied, the imports table bound, the parameter slot counts computed; **the load-time verifier** run on its functions ([`kqx.md`](kqx.md) §13.1), before the library is registered or any of its code runs; the GOT written.
11. **The init function**, run once (dependencies first).

Any failure leaves nothing behind but the dependencies already loaded, and the program gets the reason (`malformed .kqd file`, `built for another ABI identity`, `compiled against another API`, `required symbol not found`, `code refused by the load-time verifier`, ...).

**One state per module.** A module linked statically into several units -- a module of the standard library that the program and its libraries all import, or each entry of `koloq-repl` -- has a copy of its globals in each, but its state is the process's. A library being loaded uses the globals of the first unit (the program, then the libraries in load order) that has the module, its `__initialized__<module>` flag included, so the module is not initialized again: what one unit sets, the others read. The module is shared whole, when that unit has each of the library's globals of the module with the same name and type. A global of the module that unit has under the same name with another type is another version of the module: the load is refused (*the global cfg_level of the module cfg has another type than in plug1.kqd: another version of the module*), rather than given a state of its own. A global the other unit lacks (one the linker left out of the program) leaves the library its own copy. A static variable of an instance of a generic class (`<instance>_<name>`, in every unit that makes the instance) is shared the same way, with the guard that has it given its value once (`<instance>_<name>@given`). When the library holding a shared state is unloaded while another still shares it, that one adopts its block -- the state and the pool constants the state's objects may name stay where they are -- and frees it when it is unloaded in turn.

## 17. Using a dynamic library

**Implicitly.** `kqc -l <dir> --link-dynamic mylib` links a program, or a library, against `mylib.kqd`: the compiler imports the module as if it were static, and the linker turns each call into `callx` of an import. A program lists its imports and dependencies in the imports block of its RTTI section ([`kqx.md`](kqx.md) §8.1), a library in its import and dependencies tables; the VM loads them before `main` and binds the calls.

```koloq
import mylib

fn main() {
    var sum = mylib.add(10, 5)
    var calls = mylib.hits
}
```

A program never names a library's global itself: it calls the accessors the library exports, `__get_<name>`, `__set_<name>` and `__addr_<name>`, which returns the address of the global's bytes (`&name`) (`__get_mylib_hits` above). A static variable of an exported class is a global like the others, with the same accessors (`__get_mylib_Counter_made`). An external function no library gives is a link error, naming it.

**Explicitly.** `lang.dynlib.load("plugins/extra.kqd")` loads a library at run time and inspects its exports; `lang.reflect` calls its functions and instantiates its types by name ([`doc/lang/guide/89-lang.dynlib.md`](../lang/guide/89-lang.dynlib.md), [`92-lang.reflect.md`](../lang/guide/92-lang.reflect.md)).

`tests/vm/lang/programs/22_dynamic.kq` exercises implicit dynamic linking.

## 18. Relationships with other Koloq formats

| Format | Role | Producer | Consumer |
|--------|------|----------|----------|
| `.kq` | Source file | Editor / user | `kqc` compiler |
| `.kqo` | Object file | `kqc` / `kqa` | Linker |
| `.kqs` | Static library | Linker | Linker, compiler |
| `.kqd` | Dynamic library | Linker | VM, linker, compiler, disassembler |
| `.kqx` | Executable | Linker | Koloq VM |

A `.kqd` has the sections of an `.kqx` and the tables a loader needs: exports, imports, relocations, dependencies and the GOT. The linker reads a `.kqd` it links against for its exported functions and its types; the compiler reads its metadata.

## 19. References

- `toolchain/kqtc/format/headers/headers.kq` — the dynamic library header
- `toolchain/kqtc/linker/link/link.kq` — `link_dynamic`, and `add_dynamic` (a `.kqd` linked against)
- `toolchain/kqtc/linker/dynamic/dynamic.kq` — the writer: tables and layout
- `toolchain/kqtc/linker/loader/loader.kq` — the linker reading one
- `toolchain/tools/kqdis/` — its disassembly
- `vm/src/core/dynlib_load.c`, `vm/src/core/dynlib.c`, `vm/include/kqvm/dynlib.h` — the C VM's loader, search path and registry
- `vm/src/core/program.c` — `kqvm_dynlib_load_program`: the text, the RTTI section, the `K[]` relocations
- `doc/lang/guide/89-lang.dynlib.md` — the runtime loading module
- `doc/lang/guide/93-lang.rtti.md` — the runtime type information module
- `tests/vm/lang/programs/22_dynamic.kq` — an implicit dynamic linking test
