# KQO — Koloq Object File Format

This document describes the **Koloq Object File** format (`.kqo`). An KQO file is the binary the Koloq compiler (`kqc`) produces from the `.kq` sources of a module, or the Koloq assembler (`kqa`) from a `.kqa` file. It is consumed by the **linker** (`kql`) to produce `.kqx` executables, `.kqs` static libraries and `.kqd` dynamic libraries. A static library is itself a file of this format ([`kqs.md`](kqs.md)).

## 1. Overview

An KQO file is composed of:

- a short **object file header**: the module's name and the number of sections;
- a sequence of **section blocks**, each a **block header** followed by its payload.

All primitive values are encoded in **little-endian** byte order. The header is padded to 8 bytes; the blocks follow each other with no alignment.

## 2. File layout

```text
+----------------------------------+
| Object File Header               |
+----------------------------------+
| Block Header 1                   |
| Section Data 1                   |
+----------------------------------+
| Block Header 2                   |
| Section Data 2                   |
+----------------------------------+
| ...                              |
+----------------------------------+
| Block Header N                   |
| Section Data N                   |
+----------------------------------+
```

The number of blocks is declared in the header. A reader takes the blocks in any order; the writer (`kqtc.format.object_file.ObjectFile.encode`) emits the ones it has in this order:

1. Metadata (`0x01`)
2. Data (`0x02`)
3. BSS (`0x03`)
4. Text (`0x05`)
5. Constant Pool (`0x04`)
6. Relocation Table (`0x06`)
7. Debug (`0x07`)
8. Compatibility (`0x08`)

## 3. Object File Header

The header is `kqtc.format.headers.ObjectFileHeader` (`toolchain/kqtc/format/headers/headers.kq`).

| Offset | Size | Field | Description |
|--------|------|-------|-------------|
| 0x00   | 4 bytes | `magic` | ASCII `KQOF` (`0x4B514F46`) |
| 0x04   | 1 byte  | `version_major` | `0x06` |
| 0x05   | 1 byte  | `version_minor` | `0x00` |
| 0x06   | 1 byte  | `endianness` | `0x00` = little-endian (the only one supported) |
| 0x07   | 4 bytes | `name_length` | Length of the module name, in bytes |
| 0x0B   | `name_length` | `name` | UTF-8 module name (a library's name for a `.kqs`) |
| after name | 1 byte | `nb_sections` | Number of section blocks following the header |
| after | 0-7 bytes | `padding` | Zero bytes up to the next multiple of 8 |

The linker refuses an object or a library whose `version_major` is not `0x06`, naming the file and saying to rebuild it (`kqtc.format.object_file.OBJECT_VERSION`, `Linker.add`).

**Versions and the ABI identity.** An object (`.kqo`) is an intermediate file, outside the ABI identity: the linker checks the version of its header. A static library (`.kqs`) is covered by the identity through the `.kqp` that ships it and through the toolchain's standard library. A **compatible** revision of this format raises `version_minor` and leaves the identity alone; an **incompatible** one raises `version_major` **and** the format revision `f` of the identity, and the linker then reads no file of the earlier major version. Version 6: an enum marked `#flags` has the kind `FLAGS_ENUM` in the type table ([`rtti.md`](rtti.md) §5.1) and the bit `flags` in its metadata record (§5); version 5, minor 1: the relocation block may hold the block `tnam` (§10.4), which a reader of minor 0 skips. Version 5: a class record of the metadata carries `abstract` after `interface`, and a member's access byte its bit `abstract` 128 (§5); version 4: each global carries its flags (`CONSTANT`, `FROZEN`, [`rtti.md`](rtti.md) §6), which the linker copies into the RTTI; version 3: each class of the type table carries its class modifiers (§10.1), which the linker reads for the RTTI block `XCLS`, an `EXTERNAL` entry that stands for an alias carries the type it names (§10.1), which the linker compares with the definition; the receivers name their signal and the constants that name a signal have their block `SGNL` (§10.4), whose ranks the linker writes; version 2 carried the exclusive classes in the metadata, and no named type.

## 4. Block Header

Each section block begins with a block header (`kqtc.format.sections.BlockHeader`).

| Offset | Size | Field | Description |
|--------|------|-------|-------------|
| 0x00   | 2 bytes | `block_type` | Section type identifier (see below) |
| 0x02   | 1 byte  | `version` | Block header version, `0x01` |
| 0x03   | 1 byte  | `sequence_id` | `0x01` normally; `0xFF` for a merged metadata block |
| 0x04   | 4 bytes | `size` | Size in bytes of the block payload |
| 0x08   | 4 bytes | `optional` | Present only when `sequence_id == 0xFF` |

When `sequence_id` is `0xFF`, the header is 12 bytes long and `optional` is the number of metadata blocks merged in the payload (used only by the metadata section, §5).

### Section type identifiers

| Value | Section |
|-------|---------|
| `0x01` | Metadata |
| `0x02` | Data |
| `0x03` | BSS |
| `0x04` | Constant Pool |
| `0x05` | Text |
| `0x06` | Relocation Table |
| `0x07` | Debug |
| `0x08` | Compatibility |

A reader refuses any other block type.

## 5. Metadata Section (`0x01`)

The metadata section stores the module's **declarations**: what a compiler importing the module reads, what the linker checks APIs with, what `koloq-doc` documents. It is written and read record by record by `kqtc.format.metadata` (`toolchain/kqtc/format/metadata/`); reading then writing a section gives back the same bytes. Everything is little-endian. Notation:

- `u8`, `u16`, `u32`, `i32` — integers; `bool` — one byte, 0 or 1;
- `str` — `u32` byte length followed by the UTF-8 bytes;
- `type` and `value` — see below.

#### Blocks

A payload is one or more **blocks**. The block header (§4) says how many: `optional` when `sequence_id` is `0xFF` (the linker merged the blocks of several modules), one otherwise. A block is a stream of records, ended by the terminator tag (`15`, a bare `u16`) and by zero bytes up to the next multiple of 8, counted from the start of the payload.

The compiler writes a block in this order: the optional `package_data` record (so that a reader finds the package identity without walking the section), in a program's first block the optional `bus_data` record, one `import_data` record per library the module uses, one `dependency_data` record per library it was compiled against that carries a package identity, one `api_data` record per library whose declarations it used, the exported declarations (a `module_data` record opens each module and the declarations after it belong to it; a `kqc_def_data` record follows the class it applies to, then its `upgrade_data` record when it defines `onUpgrade`; a class the module does not export has its `upgrade_data` record alone, where the class is declared), the `docs_data` record, then one `generic_data` record when the module has generic declarations. A library built from assembly only gets a section holding the `package_data` record alone.

#### Record tags

| Tag | Record | Tag | Record |
|-----|--------|-----|--------|
| 1 | `var_data` | 10 | `operator_data` |
| 2 | `const_data` | 11 | `generic_data` |
| `generic_data` |
| 3 | `struct_data` | 12 | `extension_data` |
| 4 | `enum_data` | 13 | `module_data` |
| 5 | `function_data` | 14 | `import_data` |
| 6 | `typedef_data` | 15 | terminator |
| 7 | `alias_data` | 16 | `kqc_def_data` |
| 8 | `class_data` | 17 | `docs_data` |
| 9 | `constructor_data` | 18 | `package_data` |
| | | 19 | `dependency_data` |
| | | 20 | `api_data` |
| | | 21 | `api_index_data` |
| | | 22 | `upgrade_data` |
| | | 23 | `bus_data` |

#### Record frame

Every record has the same frame:

```text
tag     u16
length  u32      the bytes of the content, after this field
content          the record's layout (below)
```

A reader **skips** a record whose tag it does not know, by its `length`; it reads a known record within its length and skips what the content holds past what it knows: **a record may grow at its end** (a field added to `class_data` does not break an older reader). A content that runs past its `length` is malformed. The members of a `class_data` and the functions of an `extension_data` are records with this frame, inside the content of their record. The terminator has no frame: it is the tag alone.

#### Record layouts

After the frame (the tag and the length) comes the content; `head` is `name:str id:u16 external:bool external_key:str` (an empty key when none). The `id` of a struct, enum, typedef or class is its **declaration id**: `1001` upward, unique within the library, and the way the other records of the same library refer to it.

| Record | Content |
|--------|----------------------|
| `var_data` | `name:str type mutable:bool initialized:bool`: `initialized` is true when the declaration gives a value (`var items : array<Item> = []`), false otherwise (`var note : string`). A record written before `f7` ends after `mutable`: its reader takes `initialized` as false. An API fingerprint does not read it |
| `const_data` | `name:str type value` |
| `alias_data` | `name:str type` |
| `struct_data` | `head count:u16`, then `count ×` (`name:str type`) |
| `enum_data` | `head count:u16`, then `count ×` (`name:str value:i32`). The `external` byte of its `head` is a byte of flags: bit 0 `external`, bit 1 `flags` -- the enum is marked `#flags` (language specification 12.4 rule 3), its members bits a value combines --, the other bits 0 |
| `typedef_data` | `head type`. A typedef of an inline `struct { ... }` or `enum { ... }` is preceded by the `struct_data` / `enum_data` record of that inline type (named `struct#<line>` / `enum#<line>`) |
| `function_data` | `name:str id:u16 native:u16 external:bool external_key:str extension:bool` [`type` of the extended type when `extension`] `return:type count:u16`, then `count ×` (`name:str type default:value flags:u8`), then `mut_self:bool`, then `deterministic:bool` -- the function's result depends on its arguments and receiver alone, deduced by the compiler (language specification 16.4 r. 6); a record written without it reads as not deterministic, and the API fingerprint does not take it. `flags` holds bit 0 (`ITEM_VAR`), set for a parameter declared `var`, the other bits 0 (since `f4`); the API fingerprint takes a set flag, the signature key does not (§12.1). A `function_data` among the members of a `class_data` with `extension` set is an **explicit method** (`fn I.m()`, language specification 15.3 rule 6): the extended type is the interface `I` it implements, and `name` is the method's own (`total`) |
| `constructor_data` | as `function_data`, without the `extension` flag |
| `operator_data` | as `constructor_data`, with `symbol:u16` before the return type: a fixed code of the operator, `+` 131, `-` 132, `*` 134, `/` 135, `/:` 136, `%` 137, `==` 138, `!=` 139, `<` 140, `>` 141, `<=` 142, `>=` 143 (`kqtc.frontend.sema.operator_code`); reserved for the operators to come: the conversion to a string 144, `[]` 145, `[]=` 146, the unary `-` 147, `~` 148, `&` 149, `|` 150, `^` 151, `<<` 152, `>>` 153 |
| `extension_data` | `name:str var_name:str type isfrom:bool count:u16`, then `count` records, each with its frame: a `function_data` for a method, an `operator_data` (`function_data` and its symbol) for an operator the extension declares; then `implements:u16` and that many class references, the interfaces the extension says its type implements, resolved for that type (`Comparable<struct Point>`; spec 15.11). Methods with their own type parameters are not listed: they travel as generic snippets, and so does a generic extension, its `implements` with it |
| `class_data` | `head actor:bool interface:bool abstract:bool parents:u16` (`interface`: the class is an interface, its members are methods without a body; `abstract`: the class is declared `abstract`, never created), then `parents ×` a class reference (the classes it extends first, then the interfaces it implements) (`id:u16`, `0xFFFF module:str name:str` for a class of another module, or `0xFFFE …` for an instance of a generic class, as in a type), then `members:u16` and `members ×` (`flags:u8` + a record with its frame: var, const, alias, typedef, struct, enum, function, constructor or operator). `flags`: private 1, protected 2, static 4, virtual 8, override 16, transient 32 (a field), signal 64 (a signature an actor emits), abstract 128 (a method without a body). A typedef of an inline struct/enum counts as two members, each with its flags byte. Generic methods are not listed |
| `module_data` | `name:str` |
| `import_data` | `library_path:str` (`.kqs`, or `.kqd` for a dynamic library) |
| `kqc_def_data` | `definition:str class_name:str` |
| `docs_data` | `json:str`, the module's documentation (built with `--embed-docs`) |
| `package_data` | `name:str version:str checksum:str` |
| `dependency_data` | `library:str name:str version:str`: the file name of a library the module was compiled against (`greet.kqs`) and the package identity it had. An importer whose library path resolves that file name to the same package of another major version refuses it. It carries no checksum of the library: what the module needs of it is its `api_data` record, and a library rebuilt from other sources, or patched, with the same API stays the one it was compiled against -- a checksum would change the module's bytes with every change of a library it imports, and nothing would read it. Nor a path: a library is the same bytes wherever it was built |
| `api_data` | `library:str fingerprint:str count:u16`, then `count ×` `declaration:str`: the API the module used of the library `library` (its file name), `koloq` specification 9.9. Each declaration is `module.path.Name#` followed by the first 16 hexadecimal digits of its own fingerprint, or a **member** used or redefined, an entry of its own (`module.Class.method_s<key>#`, `module.Class.field#`, `module.function_s<key>#`, `module.Enum.VALUE#`; `koloq` 9.9 rules 1 and 2), whose class or enum is then covered by its shape only; `fingerprint` is the SHA-256, in 64 hexadecimal digits, of the declarations joined by line feeds. The fingerprint of a declaration is the SHA-256 of a canonical text of the records that carry it in the library (its overloads, the generic snippets that declare that name): tags, names, modifiers, types -- a declaration of the same library by its qualified name, never by its id --, values, items and members; ids, native numbers, external keys and source positions are left out, so that a declaration added to the library changes no fingerprint (`kqtc.format.metadata.api_index`, `declaration_fingerprint`). `koloq` recomputes them over the library it uses; the linker and the virtual machine check the compatibility section instead ([`compat.md`](compat.md) §4) |
| `api_index_data` | `count:u16`, then `count ×` (`kind:str declaration:str`): the API a **library** offers, written by the linker into the metadata of every `.kqs` and `.kqd` it produces (never by the compiler into an object, nor into a `.kqx`), one entry per declaration and per member its importers could use, sorted by `declaration`. `declaration` has the form of an `api_data` declaration (`module.path.Name#` and the first 16 hexadecimal digits of its fingerprint), computed by the same code (`kqtc.format.metadata.api_index`); `kind` is the word the messages use (`struct`, `class`, `function`, `enum`, ...; for a member `method`, `constructor`, `operator`, `field`, `function` -- an overload --, `enum value`; for a generic, `generic`, what it declares and the number of its type parameters: `generic class 2`, `generic struct 1`, `generic typealias 1`, `generic function 1`, `generic interface 1`, `generic extension 1`). It lets a reader check an importer's `api_data` against the library **without recomputing a fingerprint**: each declaration of the importer must be in the index with the same fingerprint, else the declaration was removed, or changed. The documentation tools and the API index read it; the virtual machine does not |
| `upgrade_data` | `class:str count:u16`, then `count ×` `field:str`: a class of the module that defines `onUpgrade` (exported or not), by its name as its `class_data` gives it, and the fields the body of `onUpgrade` assigns whole (`self.note = ...`, `self.total += ...`; an element, `self.items[0] = ...`, is not the field), sorted. `koloq` reads it with the `initialized` of each field to refuse a new field that nothing gives a value. An actor class does not name a method `onUpgrade` in this version (a reserved hook, language specification 11.6 rule 1 bis): the compiler writes the record for the classes that do. Since `f7` |
| `bus_data` | `count:u16`, then `count ×` (`name:str kind:str contracts:u16`, then `contracts ×` `interface:str`), sorted by `name`, each contract list sorted: the names a **program** declares in the table its manifest's schema publishes (`published-as`, `koloq` specification 2.19), written by `kqc --bus-actor` after the `package_data` record into a `.kqx` only (never into an object nor a library). `kind` is the kind as written; each contract is an actor interface the class implements, qualified by its module. Unlike the other records it does not grow at its end: a `bus_data` whose length holds bytes past its names is malformed. A `count` of 0 is well-formed: the program declares no name. A name, a kind or a contract that holds a tab, a line feed, a comma or a NUL is malformed. The VM reads it ([`kqx.md`](kqx.md) §10); the API fingerprint does not |
| `generic_data` | `count:u16`, then `count ×` (`line:u32 column:u32 offset:u32 file:str source:str`): the source of each generic declaration, from its first character to its last token (nothing that follows it), compiled again by the importer for each instantiation: as written when the module is built with debug information, each comment written as spaces (its line ends kept, the length unchanged) when it is built without (`kqc --disable-debug`); `offset` is its position in the module's sources put end to end, which passes 64 KiB in a large module |

#### Types

A type starts with a `u16` code:

| Code | Type | Followed by |
|------|------|-------------|
| `0` | none (no return type) | — |
| `40`–`47` | `int8` `int16` `int32` `int64` `uint8` `uint16` `uint32` `uint64` | — |
| `48`, `49` | `float32`, `float64` | — |
| `50`, `52` | `char`, `bool` | — |
| `51` | `string` | `size:u32` (0: unsized) |
| `53` | `array` | `size:u32` (0: dynamic) `element:type` |
| `57` | function type | `count:u16 return:type`, then `count ×` `type` |
| `58` | `pointer` | `target:type` |
| `59`, `61` | `tuple`, `variant` | `count:u16`, then `count ×` `type` |
| `60` | `map` | `key:type value:type` |
| `65` | `iterator` | `element:type` |
| `73` | `future` | `element:type` |
| `203` | `stream` (reserved: written with `stream<T>`) | `element:type` |
| `196` | `frozen` | `element:type` |
| `66` | typedef | `typedef:type` (its declaration id) `underlying:type` |
| `72`, `113` | class instance, class instance operand | the class, as a `type` (its declaration id or an external reference) |
| `110` | typedef operand | a typedef `type` |
| `1001`… | the struct, enum, typedef or class of that declaration id | — |
| `0xFFFF` | a declaration of another module | `module:str name:str` |
| `0xFFFE` | an instance of a generic class or struct: the generic declaration by its module and its name, then the types the instance is made for. The unit that reads it makes the instance from the generic declaration (`generic_data`) | `module:str name:str count:u16`, then `count ×` a type |

The codes below 1000 are the syntax codes of the language (`toolchain/kqtc/format/metadata/codes.kq`).

#### Values

The default value of an argument and the value of a constant start with a `u8` code: `0` none; `40`–`47` an integer of that type (1, 2, 4 or 8 bytes); `48` / `49` a float (4 / 8 bytes, IEEE-754); `50` a char (one byte); `51` a string (`str`); `52` a bool (one byte); `62` nil (followed by `u16` 0); `123` a tuple and `96` a list (`count:u16`, then `count` values). A map is written as a list of its pairs, each a tuple `(key, value)`, in the order they are written: the importer, for a parameter of a map type, builds the map from them. An enum value is written as an `int32`. A number is written with the declared type of the constant or argument (`const C : uint8 = 200` stores a `uint8`), the items of a tuple or a list with the declared item types.

## 6. Data Section (`0x02`)

The data section holds the initialized global variables of the module, raw: each global at the offset the relocation block's globals table gives it (§10.1). A string, an address or a function held by a global is an 8-byte slot the linker patches through a **data site** (§10.2):

- a `string` global initialized with a constant holds the offset of the constant in the object's pool layout (§8), and has a pool reference site;
- a global holding the address of a global (`p : ptr other_global`) has a global reference site (or an external data reference site for a global of another module);
- a global holding a function has a function reference site.

## 7. BSS Section (`0x03`)

The payload is exactly **4 bytes**: the total size of the module's zero-initialized globals, an `int32`. Each BSS global's offset is in the globals table.

## 8. Constant Pool Section (`0x04`)

The constant pool holds the module's string constants (`kqtc.format.sections.ConstantPool`):

```text
nb_entries (int32)
for each entry:
    type_id (uint32)          ; 13 (str_value)
    length (uint32)
    utf8 bytes
```

A constant is named by its offset in the **pool layout** the linker builds from these entries (`kqtc.linker.loader.pool_raw`): the entries deduplicated by type and value, in order, each written as a `uint32` length and its bytes at the next multiple of 4 from the previous one. This is the layout of an executable's or a library's pool ([`kqx.md`](kqx.md) §5). A `K[]` string constant and a pool data site hold an offset in it.

## 9. Text Section (`0x05`)

The text section holds the module's code: its functions' 32-bit instruction words, little-endian, encoded as [`kqx.md`](kqx.md) §6 describes, the functions following each other in the order of the functions table (§10.1). Every offset into it is a word index. The size of the section is a multiple of 4.

In an object, the operands that name a slot, a constant of `K[]`, a field (in the function's block of the fields table), a native, a try or a jump target are final. An operand that names a function, a global, a label or a virtual method slot is written by the linker: the relocation block lists it as a **site** (§10.2), and the value the producer left there is ignored. The words are never read to decode the relocation block.

## 10. Relocation Table Section (`0x06`)

The relocation block declares what the module defines and what it references: its string pool, its types, its globals, every place (**site**) a reference must be patched by the linker, its exports, its requirements, its external symbols, and the module's functions and fields tables. It is written and read by `kqtc.format.object_relocation.ObjectRelocation` (`toolchain/kqtc/format/object_relocation/sites.kq`); the producer side (`ReferenceTable`) is `object_relocation.kq`. The block is decoded alone, without the text section.

### 10.1 Layout

Every count is a `uint32` and is followed by that many records; there is no alignment. Names are indexes into the block's own string pool.

```text
string pool                 ; rtti.md §4
type table                  ; rtti.md §5: type_count, then the types, ids of this module; in an object each
                            ; class-like type ends with its class modifiers: c u32, c × modifier u32
                            ; (1: exclusive, spec 8.15), which the linker lists in the RTTI block XCLS;
                            ; an EXTERNAL entry whose expected_kind is TYPEDEF (1, an alias) is followed
                            ; by base_type_id u32, the type it names (a base type, or a type of this
                            ; table: an array, a pointer, a tuple, a function...): the linker refuses
                            ; a definition that names a type of another shape (KQL-E002)
globals                     : n × (name_idx u32, offset u32, type_id u32, in_data u8, exported u8, flags u8)   ; flags: rtti.md §6
global refs                 : n × (name_idx u32, sites)
function refs               : n × (name_idx u32, sites)
exported functions          : n × (name_idx u32, function u32)
exported labels             : n × (name_idx u32, word u32)
exported types              : n × name_idx u32
required types              : n × name_idx u32
required functions          : n × name_idx u32
externals                   : n × (name_idx u32, kind u8)    ; 0 data, 1 function, 2 type, 3 label
external function refs      : n × (name_idx u32, sites)
external data refs          : n × (name_idx u32, sites)
external label refs         : n × (name_idx u32, sites)
external type refs          : n × (type_id u32, name_idx u32, sites)
type refs                   : n × (type_id u32, sites)
field refs                  : n × (field_index u32, sites)
method refs                 : n × (name_idx u32, sites)       ; `Class.method`
pool refs                   : sites
functions                   : n × a function record (rtti.md §8)
fields                      : the fields table (rtti.md §9: field_count, then the fields)
tagged blocks, to the end   : n × (tag 4 bytes, length u32, content)   ; §10.4

sites                       : site_count u32, then site_count × site
site (7 bytes)              : where u8, index u32, k u16
```

A **global** has its offset in its segment (`in_data` 1: `.data`, 0: `.bss`), its type id, and whether the module exports it. An **exported function** is named with its index in the block's functions table, an **exported label** with its word index in the text. The **function records** and the **fields table** have the layout of the RTTI section's ([`rtti.md`](rtti.md) §8, §9), with the module's own type ids, word indexes and function indexes; their names index the block's string pool. After the fields table come the block's **tagged blocks** (§10.4), up to its end.

### 10.2 Sites

A site says where a value to patch lives:

| `where` | `index` | `k` | The value patched |
|---------|---------|-----|-------------------|
| `0` (TEXT) | a word index in the text | 0 | an operand of the word: `Bx`, or for a field reference `C` (`getf`, `sgetf`), `B` (`setf`, `ssetf`) or the `Ax` of an extension word |
| `1` (DATA) | a byte offset in `.data` | 0 | the 64-bit slot at that offset |
| `2` (K) | a function's index in the functions table | the `K[]` index | the value of that constant ([`rtti.md`](rtti.md) §8.3) |

The field a TEXT site patches is given by the list it belongs to and the opcode's form, never stored. A reader refuses a `where` above 2.

### 10.3 What each list means

| List | Key | Sites | What the linker writes |
|------|-----|-------|------------------------|
| global refs | a global of this module, by name | `loadg`, `storeg`, `leag` words; data slots | the global's index in the merged globals table (`Bx`); its address (a data slot) |
| function refs | a function of this module, by name | `callk`, `callb`, `loadfn` words; `K[]` entries; data slots | the function's index in the merged functions table |
| external function refs | a function of another module | as function refs | the function's merged index; a function a dynamic library exports becomes an import: its `callk` becomes `callx` of the import's index, a `K[]` entry an imported reference ([`kqx.md`](kqx.md) §8.1) |
| external data refs | a global of another module | as global refs | as global refs |
| external label refs | a label another module exports | words | the label's word index in the merged text |
| external type refs | a placeholder type id of this module and the type's name | `K[]` entries, data slots | the merged id of the type of that name |
| type refs | a type id of this module | `K[]` entries, data slots | the type's merged id |
| field refs | an index in this module's fields table | words | the merged index (the producers write none: a field index counts in the function's own block, which the link does not change) |
| method refs | `Class.method` | `callm` words; actor call `K[]` entries | the method's slot in the class's virtual method table ([`rtti.md`](rtti.md) §8.6): `Bx` of `callm`; the slot with **bit 63** set in an actor call's `uint64` entry. A method that is not virtual in the class fails the link of an executable |
| pool refs | — | `K[]` entries of type `pool`; data slots | the string's offset in the merged pool (a `K[]` entry, and a data slot of a library); its absolute address, `data_size` plus the offset (a data slot of an executable). The value at the site before the link is the string's offset in the object's pool layout (§8) |

The other lists declare: the **exports** are what other units may name; the **required types and functions** stay in an executable whatever reaches them (`.export required`); the **externals** are the symbols the module expects another unit to define. An index written into a `Bx` must fit 16 bits, a field index in `B` or `C` 8 bits: the linker refuses a larger one.

Besides the sites, the linker merges the type ids carried by the function records (results, parameters, locals, `try` clause types, constants of a user type), the fields table (owner and field types) and the globals table, and moves every word index of the records by the place of the module's text in the merged text.

### 10.4 Tagged blocks

After the fields table, the relocation block ends with a run of tagged blocks, as the RTTI section does ([`rtti.md`](rtti.md) §9 bis): a tag of 4 ASCII bytes, the length of the content (`uint32`), the content. A reader skips by its length a block whose tag it does not know when the tag starts with a lowercase letter (optional), and refuses the block for an uppercase one (required); a known block is read within its length. A block absent says its table is empty: a producer writes a block only when it has something to put there, so an object with none ends with the fields table.

| Tag | Required | Content | Written |
|-----|----------|---------|---------|
| `RCVR` | yes | the methods of the object that receive a signal | in an object or a static library that has a method marked `handles` |
| `SGNL` | yes | the constants that name a signal, by its type and its name | in an object or a static library whose code emits, subscribes or unsubscribes |
| `fsig` | no | the signatures of the function values the types hold | in an object or a static library whose types hold a function value |
| `tnam` | no | the names the source writes for the object's types, by type id ([`rtti.md`](rtti.md) §9 bis) | in an object or a static library that defines a type of a module |

**The signatures block** (`fsig`) has the form of the RTTI's ([`rtti.md`](rtti.md) §9 bis), its
type ids those of the object's type table. The linker relocates the owner and the `FUNCTION`
type into the merged registry (the `FUNCTION` type kept with it), leaves out an entry whose owner
the link dropped, keeps one entry for an owner several units define, and writes the block into
the RTTI of the executable or the dynamic library; a static library keeps it, merged.

**The receivers block** (`RCVR`) has the form of the RTTI's receivers table ([`rtti.md`](rtti.md) §9 bis), in the object's own terms:

```text
count (uint32)
for each entry:
    class_type_id (uint32)      ; the class that receives: a type id of this object's type table
    function (uint32)           ; the function that receives: its name, an index of the block's string pool
    signal_type_id (uint32)     ; the type that declares the signal, of this object's type table
                                ;   (an EXTERNAL placeholder for a type of another unit)
    signal (uint32)             ; the signal's name, an index of the block's string pool
```

The function is named, not numbered: the link prunes and moves the functions. The signal is
named too: its rank among the signal entries of its type (`rtti.md` §5.2), which the RTTI's
table holds, is the linker's, which finds it in the type the link defines (a type of another
unit is not known to the producer). The linker relocates each entry as it does the rest of the block -- the two type ids into the merged registry, the function by its name into the functions table it writes -- and gathers the units' entries, sorted by class, into the receivers table of the executable's or the dynamic library's RTTI section. An entry whose function the link dropped (its class is never used) is left out; a kept entry keeps the type that declares its signal in the registry, whether or not anything else names that type. A static library keeps its units' entries in its own block `RCVR`, with the merged type ids and the functions' names.

**The signals block** (`SGNL`) lists the constants of `emit`, `subscribe`, `subscribe_from`
and `unsubscribe` (`AEMIT`, `ASUB`, `ASUBFROM`, `AUNSUB`, [`kqx.md`](kqx.md) §6): each holds
a signal's rank with bits 63 and 59 set, followed by a constant holding the id of the type
that declares it (a type site). The producer writes the bits and leaves the rank 0; the
linker writes it, by the signal's name, as it writes a virtual method's slot by the method's
name:

```text
count (uint32)
for each entry:
    type_id (uint32)            ; the type that declares the signal, of this object's type table
    signal (uint32)             ; the signal's name, an index of the block's string pool
    sites                       ; the K[] sites of its constant (§10.2)
```

A signal the type does not declare is refused (`KQL-E003`, [the linker's specification](../tools/spec/kql.md));
a static library keeps the entries of a type it does not define, with their merged sites,
for the link that does. Both blocks are in version 3 of the format (§1).

## 11. Debug Section (`0x07`)

The debug section is optional (`kqc --disable-debug` leaves it out). It holds the source-level information the VM's stack traces, the debugger and the DAP adapter read. It is written and read by `kqtc.format.debug` (`toolchain/kqtc/format/debug/debug.kq`); the same section, merged, is in a `.kqx` and a `.kqd`.

```text
magic (4 bytes): "DBUG"
version (uint16): 0x0100
flags (uint16): DebugFlags
language_id (uint32): SourceLanguage of the module
line_entry_count (uint32): the number of entries of the line table

string pool                 ; rtti.md §4: the section's own

file_table:
    file_count (uint32)
    for each file:
        path_index (uint32)
        language_id (uint8)
        checksum (16 bytes, if HAS_CHECKSUMS)
        package_index (uint32, if HAS_PACKAGES)

line_table:
    entry_count (uint32)
    for each entry:
        word (uint32)           ; word index of the first instruction of the line
        file_index (uint16)
        line (uint32)
        column (uint16, if HAS_COLUMNS)

scope_table (if HAS_SCOPES):
    scope_count (uint32)
    for each scope:
        start (uint32)          ; word index
        end (uint32)            ; word index, exclusive
        parent_index (int32)    ; -1 for none
        scope_type (uint8)      ; 0: a function
        name_index (uint32)     ; 0 when the scope has no name

variable_table (if HAS_VARIABLES):
    var_count (uint32)
    for each variable:
        name_index (uint32)
        type_id (uint32)
        scope_index (uint32)
        location_type (uint8)   ; 1: a frame slot
        location_data (int32)   ; the slot
        valid_start (uint32)    ; word index
        valid_end (uint32)      ; word index, exclusive

inline_table (if HAS_INLINE):
    inline_count (uint32)
    for each inline:
        call_site (uint32)      ; word index
        func_name_index (uint32)
        orig_file_index (uint32)
        orig_line (uint32)
```

Flags: `HAS_COLUMNS` (1), `HAS_SCOPES` (2), `HAS_VARIABLES` (4), `HAS_INLINE` (8), `HAS_CHECKSUMS` (16), `HAS_PACKAGES` (32). `SourceLanguage`: `0` unknown, `1` KQA, `2` Koloq.

A line entry covers the words from its own up to the next entry's. The compiler writes one scope per function (type `0`, named after the function) and one variable per parameter (valid in the whole function) and per local (valid in its live range, [`rtti.md`](rtti.md) §8.2), located by its first slot.

**A file's path.** `path_index` names the file by its path from the root of its sources, `/`-separated (`main.kq`, `net/client.kq`), never an absolute path of the machine that built it: for a program, from the source directory (`-s`), else from the directory of its first source file; for a library, from the module's directory. A file outside that root is named by its file name alone.

**A file's package.** With `HAS_PACKAGES`, `package_index` names the package of the file's unit, given to `kqc` by `--package-name` (`koloq` gives it for every package it builds); the empty string when none was given. A debugger finds the file under the directory of that package's sources (`sourceRoots` of the DAP `launch` request, which `koloq run --print --json` gives as `source_roots`), else in the program's directory. The linker copies both fields, file by file -- a library's lines included, into what links it. The lines of an instance of a library's generic, compiled with the unit that uses it, name the library's file and package, at the lines of that file (the file by its name: the library's metadata does not keep its path). Without the flag, no file names a package.

## 11 bis. Compatibility Section (`0x08`)

The optional compatibility section is the bytes of [`compat.md`](compat.md) §2: what the
object offers (its exported functions, globals and types, and their members) and what it uses
of each library it was compiled against, each declaration with its ABI fingerprint. `kqc`
writes it for every unit; `kqa` from `.package`, its `.export` lines and its `.extern` lines
(`compat.md` §5). It is written and read by `kqtc.format.compat`
(`toolchain/kqtc/format/compat/compat.kq`). Neither the VM nor the linker reads the
metadata section for what this one says.

The linker merges the sections of its units into the one of what it writes: the union of the
offers, and of the depends less the libraries the link includes (their declarations are then
its own). Before it links, it checks each use of a unit against the offers of the unit of that
name in the link, and refuses a declaration gone or changed (`KQL-E004`,
[`kqs.md`](../tools/spec/kql.md) §6). A `.kqs` keeps the merged section in its block `0x08`; a
`.kqx` and a `.kqd` in a section the header names (`compat.md` §1).

## 12. Linker usage

The linker (`kqtc.linker.link.Linker`, `toolchain/kqtc/linker/link/link.kq`) decodes each object with `kqtc.format.object_file.ObjectFile.decode` and takes it as one **unit**:

1. It collects the exported functions, globals and labels of every unit, and checks the externals.
2. For an executable, it removes the functions the entry does not reach ([`kqx.md`](kqx.md) §12).
3. It lays the units' data, BSS, pool and text end to end and gives every function, global and field its merged index.
4. It merges the type tables.
5. It patches every site (§10.3) and merges the function records, the fields and the debug sections.
6. It writes an executable ([`kqx.md`](kqx.md)), a static library ([`kqs.md`](kqs.md)) or a dynamic library ([`kqd.md`](kqd.md)).

The compiler reads the metadata section of the libraries a module imports (`kqtc.format.metadata`) to know their declarations and their dependencies without decoding the rest.

### 12.1 The names of functions and types, and the signature key

The linker matches symbols by their whole text, and a method may be named, between two
binaries built apart, by its type's name, its own name and its signature key: **two
binaries compute these names the same way.** They are frozen with the ABI (revision `f4`
gave them their present form); this section writes how they are made.

**One name for a type.** Wherever a type's name goes into a binary -- a symbol, a
signature key, the name of an unnamed type made of it (`array<T>`, `iterator<T>`) --, a
class, an interface, an actor class, a struct, an enum and a typedef are named by their
**full name**: the modules they are declared in, then their own name, joined by `_`
(`geo_shapes_Shape`). An instance of a generic class is the full name of the generic
with, between `<` and `>`, the full names of its types (`geo_Box<geo_Point>`, `Box<int32>`
for a type that has no module). No declaration is named by its bare name any more; what
keeps a short name is what has no module to tell apart: a primitive type (`i32`, `s`), a
type parameter (`None`), a local variable, a member of a class after its class
(`geo_Shape@area`).

**The symbol of a function.** The modules it is declared in, then its name, then the
signature key, joined by `_` (`geo_area_s…`); a method by its class and `@`
(`geo_Shape@area_s…`), a constructor `@init_s…`, an operator `@<symbol>_s…`. An explicit
method (`fn cart_api.v2.CartApi.total()`) has its interface's type name, then `.`, before its
own: `cart_Cart@cart_api_v2_CartApi.total_s…`, `` geo_Box@`geo_Ordered<geo_Weight>.rank_s…` ``;
the method of the class's type is named the same without the class (`rtti.md` §8.6).

**A method an extension gives** has the extended type's name before its own: the type's
full name, **without the modules the extension is declared in** when the type is of them:

| the extension is in | it extends | before `f4` | from `f4` |
|---|---|---|---|
| `geo` | `geo.Shape` (a class) | `geo_Shape_describe_s…` | `geo_Shape_describe_s…` |
| `geo` | `geo.Color` (an enum, a struct) | `geo_geo_Color_describe_s…` | `geo_Color_describe_s…` |
| `geo` | `other.Shape` (another library's) | `geo_other_Shape_describe_s…` | `geo_other_Shape_describe_s…` |
| `geo` | `geo.shapes.Shape` (a sub-module of the unit) | `geo_Shape_describe_s…` (the sub-module lost) | `geo_shapes_Shape_describe_s…` |
| `geo` | `geo.Box<int32>` (an instance) | `geo_Box<int32>_describe_s…` | `geo_Box<int32>_describe_s…` |
| `geo` | `string`, `int32` (a base type) | `geo_s_describe_s…`, `geo_i32_describe_s…` | unchanged |

**The signature key.** `s` and ten lowercase hex digits ending a function's symbol
(`sigs_a_s919f93d5b7`). It hashes a text made of, in order and joined by `|`:
0. for a method of an extension made for a type from a generic extension (`sort()` of
   `array<T>`, made for `array<string>`), `@` followed by the extended type's name: two
   instances of one method that has no parameter of the element type would otherwise have
   one name, and a library made with both would link one in place of the other;
1. for an instance of a generic function or method, each type it is made for, `<`
   followed by the type's name;
2. each parameter's type, in the order of the parameters;
3. `->` followed by the result's type, when the function has one; a constructor gives
   `->` and its class's full name.

A function without parameter or result has the empty text. Not in it: the names of the
parameters, their default values, whether a parameter is `var`, the function's own name
and module (they are in the symbol), `export`, `virtual`. (`mov` is no part of a
parameter: it is written at a call.)

**The name of a type** in the text:

| type | name |
|---|---|
| `int8` ... `int64`, `uint8` ... `uint64` | `i8` ... `i64`, `u8` ... `u64` |
| `float32`, `float64` | `f32`, `f64` |
| `char`, `string` (bounded or not), `bool` | `c`, `s`, `b` |
| `array<T, N>` | `array(T,N)`, `N` `0` when the array has no size |
| `map<K, V>` | `map(K,V)` |
| a tuple, a variant | `tuple(A,B,...)`, `variant(A,B,...)` |
| `fn(A, B) -> R` | `fn(A,B->R)`; without a result `fn(A,B)` |
| `pointer<T>`, `future<T>`, `iterator<T>` | `ptr(T)` (`ptr(null)` for `nil`), `future(T)`, `iterator(T)` |
| a typedef | the type it is made from (`Meters`, a typedef of `int32`: `i32`) |
| a class, an interface, an actor class, a struct, an enum | its full name (`sigs_Shape`, `sigs_Named`, `sigs_Point`) |
| an instance of a generic class or interface | its full name (`sigs_Box<int32>`) |
| a type parameter | `None` |

**The hash.** BLAKE2b (RFC 7693), unkeyed, with a digest of **5 bytes** (the digest
length is a parameter of BLAKE2b, not a truncation of a longer digest), of the text in
UTF-8, written as ten lowercase hex digits after `s`. Examples: `int32 -> int32` hashes
`i32|->i32`, `s70bcb78fcd`; `-> string` hashes `->s`, `s8f28b40dff`; the empty text gives
`s7d64c5272e`.

**A generic function** keeps its type parameters in the library (it travels as source):
its key is not a hash but the number the unit gives it (`_None` before it has one);
each of its instances is keyed by the hash above, its types first.

**Collisions.** Two symbols collide only when everything before the key is the same --
one module, one name -- and the two keys are equal. For `k` overloads of one name the
chance is about `k²/2⁴¹` (ten overloads: about 4·10⁻¹¹). The linker refuses a collision:
`Duplicate symbol '<name>': exported by <unit> and <unit>`, never a wrong call. Two
classes of one name from two modules give two texts: `fn f(s : pa.Shape)` and
`fn f(s : pb.Shape)` in one module are two symbols.

**What the key does not carry.** Whether a parameter is `var`: two functions do not
overload on it. The metadata carries it (§5, `ITEM_VAR`), and so does the API fingerprint
of a module (`api_index_data`): a library whose parameter becomes `var`, or stops being
one, offers another API.

*(tested by `toolchain/tests/codegen/signature_key_test.kq`, which computes the key of
seventeen signatures from this text and finds each symbol in the library compiled from
them; `regression/names__*`)*

## 13. Disassembly

`kqdis file.kqo` (`toolchain/tools/kqdis/`, rendering by `kqtc.asm.render`) prints the module as assembly: its exports and externals (`.export`, `.extern`), its types, its data and BSS globals, and every function with its parameters, locals, frame size and instructions, each with its word index; a site's operand is printed as the symbol it names.

## 14. Producing and consuming KQO files

- **`kqc`** compiles a module's `.kq` sources (`kqtc.codegen`) into one object, kept in its cache (`.koloq-cache`), then links it.
- **`kqa`** assembles a `.kqa` file (`kqtc.asm`) into an object of the same format.
- **`kql`** links objects and static libraries into an executable, a static library or a dynamic library.

## 15. References

- `toolchain/kqtc/format/object_file/object_file.kq` — the object file, written and read
- `toolchain/kqtc/format/headers/headers.kq` — the file header
- `toolchain/kqtc/format/sections/sections.kq` — the block headers and the constant pool
- `toolchain/kqtc/format/object_relocation/` — the relocation block and its sites
- `toolchain/kqtc/format/rtti/`, `types/`, `strings/`, `metadata/`, `debug/` — the tables and sections
- `toolchain/kqtc/codegen/` and `toolchain/kqtc/asm/` — what writes it (`kqc`, `kqa`)
- `toolchain/kqtc/linker/link/link.kq` — what the linker does with it
- `toolchain/tools/kqdis/` — its disassembly
