# KQS — Koloq Static Library File Format

This document describes the **Koloq Static Library** format (`.kqs`). A `.kqs` file is produced by the **Koloq linker** (`kql -l` / `--library`, or `kqc -kqs`, which drives it) from one or more `.kqo` object files. It is consumed by the linker, which takes it as one more unit when it links an executable, a dynamic library or another static library, and by the compiler, which reads the declarations of the modules it holds.

## 1. Overview

A static library **is an object file**: an KQOF file ([`kqo.md`](kqo.md)) whose single module is the merge of the units it was linked from. It has no header of its own and no section an object does not have: what a later link needs — the merged sections, the merged relocation block with every site, the exports and the unresolved externals — is what an object already carries.

All primitive values are encoded in **little-endian** byte order.

## 2. File layout

```text
+----------------------------------+
| Object File Header               |   magic KQOF, version 0x02, the library's name
+----------------------------------+
| Metadata block (0x01)            |   the merged metadata of the modules
+----------------------------------+
| Data block (0x02)                |
+----------------------------------+
| BSS block (0x03)                 |
+----------------------------------+
| Text block (0x05)                |
+----------------------------------+
| Constant Pool block (0x04)       |
+----------------------------------+
| Relocation Table block (0x06)    |   the merged relocation block
+----------------------------------+
| Debug block (0x07, optional)     |
+----------------------------------+
```

The header and the block headers are those of [`kqo.md`](kqo.md) §3 and §4; `name` is the library's name (the output file's name without `.kqs`). The writer emits the blocks in this order.

## 3. What the merge gives

The linker (`kqtc.linker.link.Linker.link_library`, `toolchain/kqtc/linker/link/link.kq`) lays the units end to end, as it does for an executable, and keeps the result relocatable:

- **Data**: each unit's data, each block padded to 8 bytes. There is **no null guard**: an executable adds it when it links the library.
- **BSS**: the units' sizes added up, each padded to 8.
- **Constant pool**: every distinct string of the units, once ([`kqo.md`](kqo.md) §8). The pool's layout gives each string its merged offset.
- **Text**: the units' words concatenated. Each operand a site names already holds the value of this link (a function's index in the library, a global's index, a type's merged id); the jumps, slots, constant indexes and field indexes are those of the units.
- **Relocation block** ([`kqo.md`](kqo.md) §10):
  - the merged string pool and type table (the units' types merged by name; an external type stays external unless a unit of the library defines it);
  - the merged globals table, each global at its offset in the merged data or BSS;
  - every reference list, each site at its **merged place**: a TEXT site at its word in the merged text, a `K[]` site under the function's merged index, a DATA site at its offset in the merged data. The references the library resolved keep their sites, so that a later link writes them again with its own indexes; the references it could not resolve stay in the external lists;
  - the method references to a class the library does not have, kept for the final link;
  - the exported functions (by their merged index), labels (by their merged word index) and types of every unit; the required types and functions; the externals still unresolved;
  - the functions table: every function of every unit, in unit order, with its range, live ranges and `try` clauses moved to the merged text, its type ids merged, and its `field_base` moved by its unit's place in the merged fields table;
  - the merged fields table.
- **Debug**: the units' files, lines, scopes, variables and inline entries, moved to the merged text.
- **Metadata**: the units' metadata blocks merged into one section (`sequence_id` `0xFF`, [`kqo.md`](kqo.md) §5), prefixed with a `package_data` record when the library is built under `koloq` (`kql --package-name`, `--package-version`, `--package-checksum`: a library assembled from `.kqa` sources has no module metadata and still carries its identity), and ended by a block of its own holding the `api_index_data` record of the API the library offers.

A static library keeps **every function** of its units: dead code is removed when an executable is linked ([`kqx.md`](kqx.md) §12), or a dynamic library ([`kqd.md`](kqd.md) §15).

A static library carries no ABI identity: it is checked through the executable or the dynamic library it ends in, which carries the identity of the toolchain that linked it ([`kqx.md`](kqx.md) §3).

## 4. Consumption

- **By the linker.** `kql --libs <name>` finds `<name>.kqs` on the library paths (`-L` / `--libpath`, the current directory by default), then in the current directory; `kqc` passes the libraries its modules import. The linker refuses a file that is not an KQOF of major version `0x03` (an earlier one is named, with the advice to rebuild it: kqo.md §3), decodes it as an object (`kqtc.format.object_file.ObjectFile.decode`) and adds it as one unit: its sites are patched again with the indexes of the new link, its exports resolve the other units' externals, its externals are resolved in turn.
- **By the compiler.** `kqc` reads the metadata section of the libraries a module imports (`-l` directories, `KOLOQ_STD_LIB` for the standard library): the declarations, the generic sources, the dependencies and package identities, the API index.
- **By `koloq`**, which reads a library's package identity from its `package_data` record.

## 5. Disassembly

`kqdis mylib.kqs` prints it as it prints an object ([`kqo.md`](kqo.md) §13).

## 6. Relationships with other Koloq formats

| Format | Role | Producer | Consumer |
|--------|------|----------|----------|
| `.kq` | Source file | Editor / user | `kqc` compiler |
| `.kqo` | Object file | `kqc` / `kqa` | Linker |
| `.kqs` | Static library | Linker | Linker, compiler, disassembler |
| `.kqd` | Dynamic library | Linker | VM, linker, compiler |
| `.kqx` | Executable | Linker | Koloq VM |

A `.kqs` is an object file of several units, relocatable as one. It is not executable on its own; it is a building block for `.kqx` and `.kqd` outputs.

## 7. References

- [`kqo.md`](kqo.md) — the object file format a static library has
- `toolchain/kqtc/linker/link/link.kq` — `link_library`, and a library added to a link
- `toolchain/tools/kql/main.kq` — `kql`: the library search, the merged metadata
- `toolchain/kqtc/linker/session/session.kq` — `library_metadata`, the API index
- `toolchain/kqtc/format/object_file/object_file.kq` — the file, written and read
- `toolchain/tools/kqdis/` — its disassembly
