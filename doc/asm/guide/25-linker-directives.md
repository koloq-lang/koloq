# 25. Linking and Linker Directives

## 25.1 What the linker does

`kql` takes objects (`.kqo`) and static libraries (`.kqs`, named with `--libs` and found in
the `-L` directories) and:

1. merges their sections, their type tables, their globals and their fields tables;
2. resolves every external symbol against the exports of the other units: a function, a
   global, a type; `Undefined symbol 'helper' referenced by le` when none defines it;
3. resolves each method reference `Class.method` (`callm`, the actor calls) to the method's
   slot in the class's table of virtual methods: the parents' virtual methods first, then
   the class's own; a method that is not virtual fails the link
   (`` le: `A.f` is not a virtual method of a class of the link ``);
4. for an executable, finds the entry function (`main`, or `-e`), which must be exported:
   `Entry point 'main' not found: no unit exports that function`;
5. writes the output.

## 25.2 What an executable keeps

An executable keeps only the functions its entry reaches: those called, loaded as a
reference (`mov d, f`), held by a constant or a global, required (`.export required`), and
every method `Class@method` of every class of the link, since the VM builds the tables of
virtual methods by name. The other functions are left out, and an `.extern` that only they
use is no error. The constant pool keeps the strings the remaining code names.

A static library keeps every function of its units.

## 25.3 `.export required`

```kqa
.export required koloq_division_by_zero_exception
```

`.export required` exports a symbol and makes the linker keep it in every program the unit
is linked into, referenced or not. A required type keeps the types it depends on: its
parents, the types of its fields, the element types of its arrays and pointers.

The base library declares the standard exception classes `required`: the VM creates them by
name when an instruction fails ([18.4](18-exception-handling.md#184-exception-classes)), so
they must be in the program even when its code never names them.

## 25.4 Exported types

Exporting a type exports the type and every function `Type@method` of the unit: a
library exports a class with its methods by one line.

## 25.4 bis `.constant` and `.frozen`

```kqa
.constant geo_LIMIT
.constant geo_NAMES
.frozen geo_NAMES
.data
    geo_LIMIT : int32 64
.bss
    geo_NAMES : array#3
```

Each line gives a global of the file one of its flags ([`rtti.md`](../../format/rtti.md) §6):
`.constant`, a `val` of a module, which only the module's `__init__` writes; `.frozen`, a global
whose value `__init__` freezes, which every actor then reads in place. `kqc` writes both for a
`val` of plain data held by reference, `.constant` alone for another `val`. The virtual machine
reads a `.constant` global without the globals' lock, and a `.frozen` one without copying it into
the reading actor's heap. A file whose code writes a `.constant` global outside its module's
`__init__` is refused at load (`KQVM-E112`, rule V-G1); one that marks `.frozen` a global whose
value is not frozen is wrong, and what its readers see is undefined. A name that is not a
global of the file is refused (`KQA-E231`). `kqdis` writes them after the `.export` lines.

## 25.6 The compatibility section

A unit says what it offers to the units that link it, and what it uses of each library it
was built against, in its **compatibility section** ([`compat.md`](../../format/compat.md)):
each declaration by its binary name and its ABI fingerprint. `kqc` writes it for every unit;
`kqa` writes it from what the file already declares:

- **what it offers** is what it exports (`.export`): a function, a global, a type with its
  members. `kqa` computes each fingerprint from what the file declares -- or takes the one an
  `.export` writes (below);
- **what it uses** is what its `.extern` lines name, with the members of an external type it
  uses (a field `[p.x]`, a method `callm`) and every value of an external enum, each by its
  library;
- **its package** is the one directive of its own:

```kqa
.package geo 1.2.0                       ; the unit's package: its name, its version
```

**A fingerprint written on an `.export`** is the offer's own, taken as written. It says what
the file cannot: a parameter declared `var`, a default value, a global `val` or `var`
(compatibility section, `compat.md` 3.2). `kqdis` writes one on every function and global a
section offers, and on every constant -- an export no symbol of the file has, whose value its
users compiled in:

```kqa
.export geo_area_s52d952cfd9 = 0xbc83503375204aea     ; its parameters' `var` and defaults in it
.export geo_ORIGIN = 0xbe3776a281ed9dce               ; a `val`
.export geo_LIMIT = 0xbf94714097c6bb97                ; a constant: no symbol of the file
```

A method of a class exported whole takes its own line, `.export geo_Shape@area_s0123456789 =
0x…`. A fingerprint that is not 16 hexadecimal digits is refused (`KQA-E101`).

An `.extern` line may end with a complement that names the library its symbol comes from:

```kqa
; written by hand: kqa finds core on the library path (-L) and takes the fingerprint
.extern core_make fn from core
; as kqdis prints it: the library, its package and version, the fingerprint
.extern core_make fn from core std 1.0.0 = 0x04d340c35793b941
; a type, then each member the file uses
.extern core_Point type struct from core std 1.0.0 = 0x0899a0ee641f690a, x = 0x4f71c5036550159a
; a dynamic library is named the same way; one the program runs without is optional
.extern zlib_crc fn from zlib optional = 0x0123456789abcdef
```

| Part | Says |
|---|---|
| `from <library>` | the library: its module's name (`core`, `net.http`) |
| `<package> <version>` | its package's name and version (a standard library's package is `std`) |
| `optional` | the unit runs without it |
| `= 0x…` | the symbol's fingerprint, 16 hexadecimal digits |
| `, <member> = 0x…` | the fingerprint of a member the file uses (the symbol's may be left out) |

After `from`, each part runs to the next blank, `,`, `=` or `;`, as written (`1.0.0-beta.5`).
**A complement that writes fingerprints is whole**, as `kqdis` prints it: what it leaves out is
not listed, and each one it writes is. **One that writes none** takes them from the library's
section: `<library>.kqs` or `<library>.kqd` in a directory of `kqa -L` (`KQA-E228` when it is
not there, `KQA-E229` when it does not offer the symbol), with every value of an enum; a member
it does not offer -- one it offers under a parent's name, a field inherited -- is not listed,
as `kqc` does.
**An `.extern` without `from`** is looked for among the libraries of the library path; when
none offers it, or with no `-L`, it is not listed. A fingerprint needs its library: one
written without `from` is refused (`KQA-E230`). `kqdis` prints the complement of every `.extern`
the section lists, so that its listing assembles again into the same bytes, even when the
library has changed since.

**What the linker checks.** For each library a unit depends on that is a unit of the link, or
a dynamic library it links against, each declaration it uses must be among that library's
offers with the same fingerprint: otherwise the link is refused, the declaration named as the
source names it (`KQL-E004`,
[`kql.md`](../../tools/spec/kql.md) §6). The linker writes the merged section into what it
writes: the offers of its units, and their dependencies on the libraries it does not link
in. An optional library, or one the link does not include, is not checked there.

## 25.5 Linking with the standard libraries

```bash
kql app.kqo -o app.kqx -L $KOLOQ_STD_LIB --libs base --libs actor
```

| Library | Provides |
|---|---|
| `base` | `koloq_exception` and the standard exception classes, `koloq_actor`, strings (`__koloq_string_*`), arrays (`__koloq_array_*`), maps (`__koloq_map_*`), `__koloq_system_gc_collect` |
| `actor` | functions over the actor registry (`koloq_actor_lookup`, `koloq_actor_register`, `koloq_actor_is_alive`, `koloq_actor_pool_count`, …), built on the administration system calls ([20.6](20-native-functions-and-system-calls.md#206-actor-administration)) |

A program that uses none of their symbols links without them, but the VM then has no
exception class to raise for a failing instruction: a division by zero ends the program
with a fault instead of an exception.
