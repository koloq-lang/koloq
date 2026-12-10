# `kql`: command line, what it checks, exit statuses and diagnostic codes

**Status: written (beta).**

`kql` links object files (`.kqo`, written by `kqc` or by `kqa`) and static libraries
(`.kqs`) into an executable (`.kqx`), a static library (`.kqs`) or a dynamic library
(`.kqd`). This document defines its command line, how it finds its inputs, what it writes,
what it checks and refuses, its exit statuses and its diagnostic codes. The formats it
reads and writes are specified in [`doc/format`](../../format/) (`kqo.md`, `kql.md`,
`kqx.md`, `kqd.md`, `rtti.md`).

The implementation is `toolchain/tools/kql/main.kq` and the library `kqtc.linker`
(`link/`, `rtti/`, `session/`). `kqc` links with the same library in its own process: its
link diagnostics are the ones below. Tests: the native suite
(`toolchain/tests/run_tests.sh`: stage `kqa`, the programs of `tests/vm/kqa/programs` and
their expected refusals; stage `unit`, `toolchain/tests/linker`; stage `apis`).

## 1. Command line

```
kql [options] inputs… -o OUTPUT
```

| Option | Meaning |
|---|---|
| `inputs` | object files: files, glob patterns, directories (searched recursively), or names without their `.kqo` extension |
| `-o`, `--output FILE` | the file written (required) |
| `--library` | write a static library (`.kqs`) |
| `-D`, `--dynamic` | write a dynamic library (`.kqd`) |
| `-e`, `--entry NAME` | the entry point of an executable (default `main`) |
| `-l`, `--lib-dir DIR` | a directory where libraries are searched (repeatable; default: the current directory) |
| `--libs NAME` | a library to link against (repeatable) |
| `--lazy`, `--bind-now` | how a dynamic library binds its symbols (lazy by default) |
| `--init NAME`, `--fini NAME` | the function a dynamic library runs when loaded, unloaded |
| `--package-name`, `--package-version`, `--package-checksum` | the package identity written into a library |
| `--heap-size SIZE`, `--stack-size SIZE` | what the program needs, written into the `.kqx` |
| `-v`, `--verbose` | report the outcome of the link |
| `-q`, `--quiet` | write nothing |
| `-h`, `--help`, `--version` | the usage, the version |

Without `--library` or `-D`, `kql` writes an executable. The extension of `-o` does not choose the
kind of output.

## 2. Inputs

1. **Objects.** Each input is an KQOF file of the major version this linker reads
   ([`kqo.md`](../../format/kqo.md) §3). An earlier version is refused, with the advice to
   rebuild it.
2. **Libraries.** `--libs NAME` looks for `NAME.kqs` on the `-l` paths, then in the current
   directory, and links it in as one unit ([`kql.md`](../../format/kqs.md)); without a
   `.kqs`, it takes `NAME.kqd`, which the program imports: its functions are called
   through the imports table, and the library is loaded with the program
   ([`kqd.md`](../../format/kqd.md)).

## 3. What it writes

An executable keeps the functions and types its entry point reaches, the required ones
(`.export required`) and what the dynamic libraries it imports bring
([`kqx.md`](../../format/kqx.md) §12). A static library keeps everything, with its
unresolved externals and its sites, for a later link. A dynamic library keeps its exports
and what they reach. **Nothing is written when the link fails.**

## 4. What it checks and refuses

The linker refuses a link, and names what to rebuild, when:

- an input is not an object of its version (`KQL-E005`, `KQL-E023`), a file cannot be read
  (`KQL-E006`, `KQL-E007`), a library has another ABI identity (`KQL-E008`) or is not found
  (`KQL-E020`);
- a symbol is exported twice (`KQL-E011`), or is used and defined nowhere (`KQL-E013`,
  `KQL-E014`); the entry point (`KQL-E009`), `--init` or `--fini` (`KQL-E010`) names no
  exported function;
- a type of a unit is not what the link defines: an external type of another kind
  (`KQL-E001`), an external alias of a type of another shape (`KQL-E002`), a field a class
  does not have (`KQL-E016`) or has with another type (`KQL-E017`), two versions of a generic
  (`KQL-E012`), a method that is no virtual method of a class of the link (`KQL-E015`);
- a signal the code emits, subscribes to or receives is not declared by its type (`KQL-E003`);
- a unit uses a declaration that the unit of that name in the link, or a dynamic library it
  links against, no longer offers, or offers changed; or a dynamic library it links against was
  built against another API of a library linked in, or links in another version of it (the
  compatibility sections, [`compat.md`](../../format/compat.md) §4: `KQL-E004`);
- an index does not fit its operand (a function, a constant, a field, a method's slot:
  `KQL-E018`), or the code takes a dynamic library's symbol in a way the link does not
  support yet (`KQL-E019`);
- the command line names no input (`KQL-E021`), both kinds of library (`KQL-E022`), or an
  output it cannot write (`KQL-E024`).

Each refusal is a message of its own, its code first (§6). `KQL-E900` is an error of the
linker itself.

## 5. Exit statuses

| Status | Meaning |
|---|---|
| 0 | the link succeeded, its output is written |
| 1 | the link failed (every refusal is reported), nothing is written |
| 2 | a bad command line |

## 6. Diagnostic codes

A refusal carries a code `KQL-E…` at the start of its message:

```text
Linking status: Failure (1 errors)
  Error: KQL-E002: 'UserId' of main stands for an alias of int64, the link defines an alias of int32: rebuild main
```

A code never changes meaning. The assembler's codes (`KQA-…`) are in
[the KQA guide, appendix D](../../asm/guide/appendix-d-error-codes.md), the compiler's
(`KQC-…`) in [the language guide, appendix I](../../lang/guide/appendix-i-error-codes.md).

| Code | Meaning |
|---|---|
| [KQL-E001](#kql-e001--an-external-type-of-another-kind) | An external type of another kind |
| [KQL-E002](#kql-e002--an-external-alias-of-another-type) | An external alias of another type |
| [KQL-E003](#kql-e003--a-signal-its-type-does-not-declare) | A signal its type does not declare |
| [KQL-E004](#kql-e004--a-declaration-used-gone-or-changed) | A declaration used, gone or changed |
| [KQL-E005](#kql-e005--an-object-file-of-another-version) | An object file of another version |
| [KQL-E006](#kql-e006--a-file-that-cannot-be-read) | A file that cannot be read |
| [KQL-E007](#kql-e007--a-library-whose-rtti-is-malformed) | A library whose RTTI is malformed |
| [KQL-E008](#kql-e008--a-library-of-another-abi-identity) | A library of another ABI identity |
| [KQL-E009](#kql-e009--an-entry-point-that-is-not-there) | An entry point that is not there |
| [KQL-E010](#kql-e010----init-or---fini-that-names-no-function) | `--init` or `--fini` that names no function |
| [KQL-E011](#kql-e011--a-symbol-exported-twice) | A symbol exported twice |
| [KQL-E012](#kql-e012--a-generic-made-from-two-versions-of-its-declaration) | A generic made from two versions of its declaration |
| [KQL-E013](#kql-e013--a-symbol-used-and-defined-nowhere) | A symbol used and defined nowhere |
| [KQL-E014](#kql-e014--an-external-type-defined-nowhere) | An external type defined nowhere |
| [KQL-E015](#kql-e015--a-method-that-is-no-virtual-method-of-the-link) | A method that is no virtual method of the link |
| [KQL-E016](#kql-e016--a-field-the-class-does-not-have) | A field the class does not have |
| [KQL-E017](#kql-e017--a-field-of-another-type) | A field of another type |
| [KQL-E018](#kql-e018--an-index-that-does-not-fit-its-operand) | An index that does not fit its operand |
| [KQL-E019](#kql-e019--a-use-of-a-dynamic-librarys-symbol-not-supported-yet) | A use of a dynamic library's symbol not supported yet |
| [KQL-E020](#kql-e020--a-library-not-found) | A library not found |
| [KQL-E021](#kql-e021--no-input) | No input |
| [KQL-E022](#kql-e022--both-kinds-of-library) | Both kinds of library |
| [KQL-E023](#kql-e023--an-input-that-is-not-an-object-file) | An input that is not an object file |
| [KQL-E024](#kql-e024--an-output-that-cannot-be-written) | An output that cannot be written |
| [KQL-E900](#kql-e900--an-error-of-the-linker-itself) | An error of the linker itself |

### KQL-E001 — An external type of another kind

```text
KQL-E001: '<T>' of <unit> stands for <kind>, the link defines <kind>: rebuild <unit>
```

The unit declared `T` of one kind (`.extern T type struct`, or the compiler's record of
what it was compiled against: the KQA guide, 15.2), and the unit of the link that defines
`T` makes it another kind. A struct is held by value, a class by reference, an interface is
placed as a parent: code built for one reads the other wrong, so the link stops.

```kqa
; main.kqa                                    ; shapes.kqa
.extern Shape type struct                     .type
                                                  Shape : class { area : int32 }
```

```text
KQL-E001: 'Shape' of main stands for a struct, the link defines a class: rebuild main
```

**Fix:** rebuild the unit named against the definition the link has, or say the kind the
definition has. *(tested by `toolchain/tests/linker/link_test.kq`, stage `unit`)*

### KQL-E002 — An external alias of another type

```text
KQL-E002: '<T>' of <unit> stands for an alias of <type>, the link defines <what>: rebuild <unit>
```

The unit declared `T` as an alias of a type (`.extern UserId type int32`,
`.extern Ids type array<int32, 3>`), and the definition the link has names a type of
another shape: another base type, an array of other elements or another size, a pointer to
another type, a tuple or a function of other members. The two units would read one value
two ways.

```kqa
; main.kqa                                    ; ids.kqa
.extern UserId type int64                     .type
                                                  UserId : int32
```

```text
KQL-E002: 'UserId' of main stands for an alias of int64, the link defines an alias of int32: rebuild main
```

**Fix:** rebuild the unit named against the definition the link has, or write the type the
definition names. *(tested by `tests/vm/kqa/programs/30_extern_alias_base_differs` and
`32_extern_alias_array_differs`)*

### KQL-E003 — A signal its type does not declare

```text
KQL-E003: <unit> names the signal `<s>` of <T>, which declares no signal of that name: rebuild <unit>
```

A signal is named by its type and its name (`actor_emit a, Api.pong, 0`, a method
`handles Api.pong`, or the compiler's `emit`, `subscribe`, `unsubscribe` and `handles`), and
the linker gives it its rank among the signals of that type ([`kqo.md`](../../format/kqo.md)
§10.4). The type the link defines has no signal of that name: the unit was built against
another version of it.

```kqa
; main.kqa                                    ; api.kqa
.extern Api type actor interface              .type
    ...                                           Api : actor interface { signal @ping : fn() }
    actor_emit r1, Api.pong, 0
```

```text
KQL-E003: main names the signal `pong` of Api, which declares no signal of that name: rebuild main
```

**Fix:** rebuild the unit named against the definition the link has. *(tested by
`tests/vm/kqa/programs/33_signal_unknown`)*

### KQL-E004 — A declaration used, gone or changed

```text
KQL-E004: <unit> was compiled against another API of <library> (<declaration> is gone|<kind> <declaration> changed): rebuild <unit>
```

Each unit's compatibility section ([`compat.md`](../../format/compat.md)) lists, for each
library it was compiled against, the declarations it uses, each with its ABI fingerprint. When
the link includes a unit of that library's name, or links against a dynamic library of that
name (`--libs`, `kqc --link-dynamic`) that has the section, each of them must be among its offers with the
same fingerprint. A declaration it no longer offers is `gone`; one whose fingerprint differs is
`changed`, with its kind -- its canonical text (`compat.md` §3.2) is not the one the unit was
built against. The first one is named as the source names it (`compat.md` §2): `core.make`
for `core_make_s6c34881ebf`.

```text
KQL-E004: zlog was compiled against another API of core (class core.Shape changed): rebuild zlog
KQL-E004: zlog was compiled against another API of core (core.make is gone): rebuild zlog
```

A dynamic library linked against is checked as the virtual machine loads it: what it depends
on in a library linked in, as above (`extb.kqd was compiled against another API of basea`),
and each library both link in (the `linked` of its section), which must be the same package
version with the same offers:

```text
KQL-E004: <library>.kqd links `<module>` <version>, the link links `<module>` <version>: the same version, other offers|two versions: rebuild one against the other
```

**Fix:** rebuild the unit named against the library the link has. *(tested by
`toolchain/tests/linker/link_test.kq`, `compat`)*

### KQL-E005 — An object file of another version

```text
KQL-E005: <file>: an object file of version <n>, this linker reads version <m>: rebuild it with this toolchain
```

An object file written by another version of the toolchain: the object format changed between them.

**Fix:** Rebuild the object with the toolchain of the linker.

### KQL-E006 — A file that cannot be read

```text
KQL-E006: Failed to load <file>: <why>
```

A dynamic library linked against (`--libs`) cannot be read: missing, truncated, or not a `.kqd`.

**Fix:** Name a `.kqd` the toolchain built, or rebuild it.

### KQL-E007 — A library whose RTTI is malformed

```text
KQL-E007: <file>: its RTTI section is malformed: <why>
```

A dynamic library whose type section cannot be decoded.

**Fix:** Rebuild the library.

### KQL-E008 — A library of another ABI identity

```text
KQL-E008: <library>: ABI mismatch: the library was built for <identity>, this toolchain writes <identity> -- rebuild it
```

A library built by a toolchain of another ABI identity (`kqvm --abi`): its code would not run on the virtual machine of this one.

**Fix:** Rebuild the library with this toolchain.

### KQL-E009 — An entry point that is not there

```text
KQL-E009: Entry point '<name>' not found: no unit exports that function
```

An executable is linked without the function it starts with: `main`, or the one `-e` names.

**Fix:** Link the unit that defines `main`, name the right one with `-e`, or write a library (`-l`, `-D`).

### KQL-E010 — `--init` or `--fini` that names no function

```text
KQL-E010: --init <name>: no exported function of that name (or --fini)
```

A dynamic library's `--init` or `--fini` names a function no unit exports.

```text
Linking status: Failure (1 errors)
  Error: KQL-E010: --init setup: no exported function of that name
```

**Fix:** Export the function, or name one that is.

### KQL-E011 — A symbol exported twice

```text
KQL-E011: Duplicate symbol '<symbol>': exported by <unit> and <unit>
```

Two units of the link export one symbol: two modules of one name, or one unit given twice.

```text
Linking status: Failure (3 errors)
  Error: KQL-E011: Duplicate symbol '__init__calc': exported by calc_a and calc_b
  Error: KQL-E011: Duplicate symbol 'calc_add_s7ba648f548': exported by calc_a and calc_b
```

**Fix:** Link one of them.

### KQL-E012 — A generic made from two versions of its declaration

```text
KQL-E012: Two versions of a generic: '<generic>' is made by <unit> and by <unit> from two versions of its generic declaration (or: Two definitions of '<type>': …)
```

Two units made one instance of a generic -- a function, a class, a struct -- from two versions of its declaration: they were compiled against two versions of the library that declares it.

**Fix:** Rebuild the units against one version of the library.

### KQL-E013 — A symbol used and defined nowhere

```text
KQL-E013: Undefined symbol '<symbol>' referenced by <unit>; <unit>: function '<name>' referenced but not in the unit; <unit>: global '<name>' referenced but not defined
```

A unit uses a function or a global that no unit of the link, and no library linked against, defines.

```text
  Error: KQL-E013: Undefined symbol '__init__core' referenced by _zlog
```

**Fix:** Link the unit or the library that defines it (`--libs`).

### KQL-E014 — An external type defined nowhere

```text
KQL-E014: Unresolved external type: <type>
```

A unit names a type another unit defines (`.extern`), and the link has none of that name: the library that defines it is missing.

```text
Linking status: Failure (1 errors)
  Error: KQL-E014: Unresolved external type: __koloq_map_ptr
```

**Fix:** Link the library that defines the type -- for an executable, the standard library's (`--libs`).

### KQL-E015 — A method that is no virtual method of the link

```text
KQL-E015: <unit>: `<method>` is not a virtual method of a class of the link
```

A unit calls a method through a class's virtual table, and no class of the link has that virtual method: the class changed since the unit was compiled.

**Fix:** Rebuild the unit against the class the link has.

### KQL-E016 — A field the class does not have

```text
KQL-E016: <unit>: <type> has no field `<name>`
```

A unit reaches a field the link's definition of the type does not have.

**Fix:** Rebuild the unit against the type the link has.

### KQL-E017 — A field of another type

```text
KQL-E017: <unit>: the field `<name>` of <type> is <type>, the unit names it as <type>
```

A unit reaches a field of a type another unit defines, with another type than the definition's.

**Fix:** Rebuild the unit against the type the link has.

### KQL-E018 — An index that does not fit its operand

```text
KQL-E018: <unit>: an index of <n> does not fit an operand (word <w>) -- and the forms for an import index, a field index, a method slot
```

A link gathers more functions, constants, imports, fields or virtual methods than an instruction's operand can name: 65535 for an index, 255 for a field or a slot of an actor call.

**Fix:** Split the program into libraries, or the class into smaller ones.

### KQL-E019 — A use of a dynamic library's symbol not supported yet

```text
KQL-E019: <unit>: a reference to '<name>' of a dynamic library other than a call is not supported yet (word <w>); a data slot holds a reference to '<name>' of a dynamic library (not supported yet)
```

Code that takes a dynamic library's function as a value from data, or other than by calling it.

**Fix:** Call the function, or link the library statically (`.kqs`).

### KQL-E020 — A library not found

```text
KQL-E020: Library not found: <name> (.kqs or .kqd)
```

A library named by `--libs` (or by the compiler's `--link`, `--link-static`, `--link-dynamic`) is in no directory of `-l`.

**Fix:** Give its directory with `-l`, or build the library.

### KQL-E021 — No input

```text
KQL-E021: No matching files found
```

No input file matches the command line's inputs.

**Fix:** Name object files that exist.

### KQL-E022 — Both kinds of library

```text
KQL-E022: Cannot specify both --library and --dynamic
```

The command line asks for a static and a dynamic library at once.

**Fix:** Keep one of `-l` and `-D`.

### KQL-E023 — An input that is not an object file

```text
KQL-E023: an input is not an object file of this format
```

An input is not an object file (`.kqo`) the toolchain wrote.

**Fix:** Name the object files the compiler or the assembler wrote.

### KQL-E024 — An output that cannot be written

```text
KQL-E024: cannot write <file>: <why>
```

The output cannot be written: its directory is missing or read-only.

**Fix:** Choose a writable output.

### KQL-E900 — An error of the linker itself

```text
KQL-E900: internal: <what>
```

A state the linker should never reach: a relocation or a constant that names nothing of the unit. It is a defect of the toolchain, not of the program.

**Fix:** Report it with the objects that cause it.
