# The compatibility section (`COMPAT`)

**Status: agreed (2026-11-19) by the compiler and the virtual machine, for the format revision
`f6`.** The producers of the toolchain and the virtual machine are written against this text;
it changes, before `f6` is cut, only with both of them.

A binary says in this section **what it offers** -- its package's identity and its
declarations -- and **what it depends on**: for each library it was built against, the
declarations it uses. Each declaration carries an **ABI fingerprint**, computed from what the
binary declares (§3), so that any producer computes the same one -- `kqc`, `kqa`, another
language. The linker compares them when it links, the virtual machine when it loads a dynamic
library: a library that no longer offers a declaration a binary uses, or offers it changed, is
refused before any of its code runs.

A default value, a parameter's `var`, a global's `val` or `var` and an exported constant are in
the section (§3): a change of one changes what a caller runs. What belongs to a language only --
an alias, a generic, the interfaces an extension adds -- is not: it is the compiler's business,
which checks it in the metadata when it compiles again. Neither the linker nor the virtual machine
reads the metadata for this section (`doc/format`: the metadata are data of a language's
tools).

## 1. Where it is

| File | Place |
|------|-------|
| executable (`.kqx`) | a section, named by two fields of the header: `compat_offset` at `0x70` and `compat_size` at `0x74`, the header then ending at `0x78`, where `data_offset` points ([`kqx.md`](kqx.md) §3); a reader already refuses a `data_offset` under `0x70` |
| dynamic library (`.kqd`) | a section, named by two fields added at the end of the header: `compat_offset` at `0x88` and `compat_size` at `0x8C`, the header then 144 bytes instead of 136 ([`kqd.md`](kqd.md)); `0x70` and `0x74` are its `debug_size` and `metadata_offset` |
| object (`.kqo`), static library (`.kqs`) | a block of type `COMPAT`, `0x08`, of the KQOF file (version 3; [`kqo.md`](kqo.md), [`kqs.md`](kqs.md)) |

A file without the section promises nothing and is checked against nothing: a file written by
hand, or by a producer that does not write it.

**Who writes it.** The producer of an object writes its `offers` and its `depends`. The linker
**merges** those of the objects it links, without reading a metadata nor computing a
fingerprint: the union of the `offers` of the units of a library; the union of the `depends`,
less the libraries it links statically (their declarations are then the binary's own).

## 2. Its content

Little-endian, as the rest of the format. The section holds its own strings: it is read alone.

```text
version (uint16)                  ; 1. A reader refuses a version greater than its own
flags (uint16)                    ; 0 in this version
string_count (uint32)
for each string:
    length (uint32), then length bytes of UTF-8, not terminated
offers:
    package_name (uint32)         ; a string index; 0xFFFFFFFF: none (a program of no package)
    package_version (uint32)      ; a string index (SemVer, without build metadata); 0xFFFFFFFF: none
    count (uint32)
    for each declaration, sorted by its string, byte by byte (UTF-8):
        kind (uint32)             ; §2.1
        declaration (uint32)      ; a string index: `<binary name>#<fingerprint>`
depends:
    count (uint32)
    for each library, sorted by its module, byte by byte:
        library (uint32)          ; a string index: its module's name (`core`, `net.http`)
        package_name (uint32), package_version (uint32)   ; as in offers; 0xFFFFFFFF when unknown
        flags (uint32)            ; bit 0: optional (the binary runs without it)
        count (uint32)
        for each declaration it uses, sorted:
            declaration (uint32)  ; a string index: `<binary name>#<fingerprint>`
linked:                           ; from the revision `f7`; absent from a section written before
    count (uint32)
    for each library linked in, sorted by its module, byte by byte:
        library (uint32)          ; a string index: its module's name
        package_name (uint32), package_version (uint32)   ; as in offers; 0xFFFFFFFF when unknown
        offers (uint32)           ; a string index: the fingerprint of its offers (below)
        content (32 bytes)        ; the SHA-256 of its file, as it was linked
```

**`linked`** lists the static libraries (`.kqs`) the binary links in, those they linked in
themselves with them. The **fingerprint of a library's offers** is the fingerprint (§3) of its
section's offers, their declarations sorted and joined by a line feed: two libraries with the
same fingerprint offer the same declarations, signatures, layouts and values. The content is
there for the messages: two builds of one source by two toolchains of one ABI may differ in
their bytes and offer the same.

A declaration is written `<binary name>#<fingerprint>`: the name the binary gives it -- that
of its type entry or of its function's symbol, which every producer writes and the linker
already merges (`geo_area_s0123456789`, `geo_Point`, `Box<int32>`); a member is its type's
name, a dot and the member's (`geo_Point.x`, `geo_Shape.area_s0123456789`) -- then `#`, then
the 16 lowercase hexadecimal digits of its fingerprint (§3).

A method's code is also a function of the binary, whose symbol joins the type's name and the
method's with `@` (`geo_Shape@area_s0123456789`): an exported class offers each of its methods
twice, as its member (kind 8, by a dot) and as that function (kind 1, by `@`). A call that
names the method directly depends on the function; a virtual call, on the member.

A message names a declaration as the source does: the library's module, its dots back, then
the type and the member after a dot, without a signature key (`geo_Shape@area_s0123456789` and
`geo_Shape.area_s0123456789` of `geo`: `geo.Shape.area`; `geo_Point.x`: `geo.Point.x`). A name
that does not start with the module's prefix (`__init__geo`, an instance `Box<int32>`) is shown
as it is.

**What `offers` lists**: the functions, the global variables and the types the binary
exports, and the members of those types (their fields, methods, constructors, operators,
values). What it does not export is not offered: no other binary can depend on it. A typedef
of an enum offers the enum's values under its own name (`geo_Mode.FAST`): an enum written inline
(`typedef Mode enum { FAST, SLOW }`) has no entry of its own.

**What `depends` lists**: each declaration of another binary it names -- a function, a global,
a type, a field it reads, a method it calls -- and **every value of an enum it names**, those it
writes or not: a value the library hands back may be any of them.

### 2.1 The kinds

| `kind` | Declaration |
|--------|-------------|
| 1 | a function: its symbol, the name and the signature key (`area_s0123456789`) |
| 2 | a struct |
| 3 | an enum |
| 4 | a class: a class, an actor class, an interface, an actor interface |
| 5 | a typedef |
| 6 | a global variable the binary exports |
| 7 | a field of a struct or a class (`geo_Point.x`) |
| 8 | a method, a constructor or an operator of a class (`geo_Shape.area_s0123456789`) |
| 9 | a value of an enum (`geo_Color.RED`) |
| 10 | a constant the binary exports (`geo_LIMIT`): no symbol of the binary, its value is compiled into its users |

A member (kinds 7 to 9) is an entry of its own besides its type's: a refusal then names what
changed (`geo_Point.x is gone`), where the type's entry would only say that the type changed.

## 3. The ABI fingerprint

The fingerprint of a declaration is the **first 8 bytes of the SHA-256** of its **canonical
text**, written as 16 lowercase hexadecimal digits. The canonical text is a sequence of lines
of UTF-8, joined by a line feed (`\n`), without a final one, built from what the binary
declares: the entries of its functions table, of its type table, and of its globals.

### 3.1 A type named in a text

A type a declaration names is written:

| Type | Written |
|------|---------|
| a primitive | its keyword: `int8` … `uint64`, `float32`, `float64`, `bool`, `char`, `string` (id 12), `str_value` (id 13), `address` (id 15, the bare pointer a method takes as `self`), `actor`, `none` |
| a type of the table | its binary name, the name of its entry: `geo_Point`, `Box<int32>` |
| an array | `array<T>`, `array<T,N>` for a fixed size |
| a pointer, a future, an iterator | `pointer<T>`, `future<T>`, `iterator<T>` |
| a function type | `fn(T1,T2)->R` (`->none` when it returns nothing) |
| a tuple, a variant | `tuple<T1,T2>`, `variant<T1,T2>` |

Never a type id: an id is the file's own, and changes when nothing else does.

### 3.2 The canonical texts

| Kind | Text |
|------|------|
| function | `function <symbol> (<parameter>, ...) -> <result>`: each parameter its type, `var` before it when it is declared `var`, ` = <value>` after it when it has a default value; a method's `self` is its first parameter, written `address` |
| struct | `struct <name>`, then for each field in order `field <name> <type>` |
| enum | `enum <name>` alone: its values (`int32`) are entries of their own (kind 9) |
| class | its shape: `class <name> <modifiers>`, then for each parent in order `parent <type>`, for each field that is not `static`, in order, `field <name> <type> <modifiers>`, for each virtual method entry in order (each method of an interface) `method <name> <modifiers> <signature type>` |
| typedef | `typedef <name> <base type>`, then the text of the type it names when that is a struct, an enum or a class (that of an inline `struct { … }` gives its fields) |
| global | `global <name> <type> <val or var>` |
| constant | `const <name> <type> = <value>` |
| field | `field <class or struct>.<name> <type> <modifiers>` |
| method | `method <class>.<name> <modifiers> <signature type>` |
| value of an enum | `value <enum>.<name> <integer>` |

The **modifiers** are the words of the binary's modifier bits that are set, in this order,
separated by a space, and `-` when none: for a class `exclusive actor interface`; for a field
`private protected static transient`; for a method `private protected static virtual signal`.
A method's name is its entry's name, signature key included; its signature type is its
function type as the binary declares it, `self` its first parameter
(`fn(address,int32)->string`).

What changes the text changes the ABI: a field that is not `static` added, removed, renamed,
retyped or moved; a virtual method added (it moves the slots of those after it), removed,
reordered, or made static or not virtual; a parent added or reordered; a member or a value
changed. What does not enter a type's text does not refuse its users: a value added to an enum,
a method that is not virtual or a `static` field added to a class. A user that relies on one of
these members lists its own entry (kind 7 to 9), so it is refused when that member is gone or
changed. Nor does what enters no text: the body of a function, the names of its parameters, a
documentation comment. A default value, a parameter that becomes `var` or stops being one, a
global that becomes `val` or `var`, and a constant's value change the text: their users are
compiled against them.

**A value** -- a default value, a constant's -- is written as the metadata writes it
([`kqo.md`](kqo.md) §5, "default value"): the bytes of its value record, its code first, in
lowercase hexadecimal. `const LIMIT : int32 = 64` is `const geo_LIMIT int32 = 2a40000000`
(code 42, an `int32`, then 64 in little-endian); `scale : float64 = 1.5` is
`float64 = 31000000000000f83f`.

A unit assembled by `kqa` knows the types of its functions, not their defaults nor which
parameters are `var`: its functions' texts carry the types alone, and its globals' no `val` or
`var`.

## 4. What is checked

1. **At link time.** For each library the linker links in (an `.kqs`) or against (an `.kqd`,
   `kqc --link-dynamic`, `kql --libs`), each declaration of the `depends` of the units it links that names
   it is in the library's `offers` with the same fingerprint; otherwise the link fails with
   `KQL-E004`, naming the unit, the library and the first declaration that differs, gone or
   changed (`zlog was compiled against another API of core (core.make is gone): rebuild zlog`).
   Each dynamic library linked against is checked as the virtual machine will load it (2 and 3
   below), against what the link puts in the binary: its `depends` in a library linked in, and
   its `linked` against the libraries linked in, of the same module (`KQL-E004: extb.kqd links
   \`basea\` 1.2.0, the link links \`basea\` 1.3.0: two versions: rebuild one against the
   other`). The linker reads no other record: the `api_data` of the metadata are data of the
   documentation tools.
2. **At load time.** When the virtual machine loads a dynamic library, each declaration that
   the program, and each library already loaded, depends on in that library is in its `offers`
   with the same fingerprint; and each declaration the library depends on in a library already
   loaded likewise. Otherwise the library is refused, before any of its code runs, with the
   first declaration that differs: `compiled against another API of geo (geo.Point.x is gone)`,
   or `… (class geo.Shape changed)`. An optional dependency (flags bit 0) that is not loaded is not
   checked. The codes of these refusals are those of [`kqvm.md`](../tools/spec/kqvm.md) §6.5: a
   declaration gone is `KQVM-E201`, one changed `KQVM-E202`; the refusal names the module that
   depends on it -- `the program`, or a library by its file's name (`plugin.kqd`) -- and the
   library by its module, as the `depends` of the section name it: the library's file name
   without `.kqd`. A refusal stops the load: at the program's start, `kqvm: dl_open 'geo.kqd':
   error[KQVM-E201]: the program: compiled against another API of geo (geo.Point.x is gone)`;
   through `lang.dynlib.load`, its `DynLibException`. The section is the only check: every
   binary of this format has one, and a file written before it is refused by its ABI identity.
3. **At load time, the libraries linked in.** When a dynamic library and the program, or a
   library already loaded, link in the same module (`linked`), they must link in the same one:
   the same package version and the same fingerprint of its offers. The library's types of that
   module are then the host's. Otherwise the library is refused, before any of its code runs,
   naming the module, both versions and both contents (`KQVM-E218`): `error[KQVM-E218]: cart.kqd links \`billing\` 1.3.0, the
   program links \`billing\` 1.2.0: two versions (contents 103b9f7fb49da56d and
   b5bf26c169e5bb05): rebuild one against the other`.
4. A section of a later `version` is refused as a malformed file (`KQVM-E203`), the
   program's before it runs, a library's before any of its code runs; a section absent checks
   nothing.

## 5. In KQA

`kqa` writes the section from what the file already declares, and one directive
([the KQA guide](../asm/guide/25-linker-directives.md#256-the-compatibility-section) 25.6):

- `.package <name> <version>`: `offers.package_*`;
- **`offers`** from `.export`: a function, a global, a type with its members, each with the
  fingerprint `kqa` computes from what the file declares (§3);
- **`depends`** from `.extern`: each symbol of another unit, and each member of an external
  type the file uses, by the library the line names after `from`, or else the library of the
  library path (`kqa -l`) whose section offers it.

The complement at the end of an `.extern` line says what `kqa` cannot find by itself, and is
what `kqdis` prints, so that a listing assembles again into the same bytes even when the library
has changed:

```text
.package geo 1.2.0
.export geo_area_s0123456789                 ; offered, its fingerprint computed
.extern core_make fn from core               ; its fingerprint from core's section (-l)
.extern core_make fn from core std 1.0.0 = 0x04d340c35793b941
.extern core_Point type struct from core std 1.0.0 = 0x0899a0ee641f690a, x = 0x4f71c5036550159a
.extern zlib_crc fn from zlib optional = 0x0123456789abcdef
```

`from <library> [<package> <version>] [optional]` names the library, its package and whether
it is optional; `= 0x…` is the symbol's fingerprint (16 hexadecimal digits), `, <member> = 0x…`
that of each member the file uses (a field, a method). A complement that writes fingerprints
is whole: a name it leaves out is not listed. One that writes none takes them from the
library's section on the library path; a member the library offers under a parent's name is
not listed, as `kqc` lists only what the library offers.
