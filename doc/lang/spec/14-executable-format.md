# 14. Executable format

**Status: written (2026-11-05); 14.6 rules 4 to 6 written (2026-11-18).** Rules marked *untested* have no test program yet.

This chapter defines the binary files a Koloq toolchain produces and a Koloq virtual
machine consumes: what each kind is for, how a file says what it is, which files a
conforming implementation must accept or refuse, and what stays stable across versions.
The byte layouts are not repeated here: they are the **format documents** of
`doc/format/`, which are normative for this chapter — `kqo.md` (objects), `kqx.md`
(executables), `kqs.md` (static libraries), `kqd.md` (dynamic libraries), `rtti.md` (the
type registry and the functions and fields tables) and `opcodes.md` (the instruction set).
Where a format document and this chapter disagree, this chapter is right and the document
is fixed.

Tests named `loader/…` are the C tests of the loader, `vm/tests/test_vm_loader.c`;
`coderef/…` are the cases of `tests/lang/code` (the native suite's `coderef` stage);
`kqa/…` are the programs of `tests/vm/kqa/programs` (the `kqa` stage).

## 14.1 The four kinds of file

1. **An object** (`.kqo`) is the output of compiling one unit (`kqc`) or assembling one
   KQA source (`kqa`): its code, data, types and the symbols it defines and references,
   not yet resolved. It is input to the linker only; it cannot be run. *(tested by
   `coderef/…`, `kqa/…`)*
2. **An executable** (`.kqx`) is a linked program: one entry function (`main`), every
   reference resolved within the file or to a dynamic library it names. It is the only
   kind a virtual machine runs. *(tested by every program of the test suites)*
3. **A static library** (`.kqs`) is a set of objects linked together but not closed: it
   keeps its exports and its unresolved references, and a later link takes it as one
   unit. Its layout is an object's (`kqs.md`). *(tested by `coderef/…` modules, the
   standard library build)*
4. **A dynamic library** (`.kqd`) is a linked library a running program loads, beside its
   executable, through its imports or `lang.dynlib` (guide chapter 89). It is
   self-contained: the static libraries its units import are linked into it. An executable
   imports each dynamic library whose code or types it names -- a function it calls, a
   class it creates, extends, or only spawns as an actor -- and the library is loaded
   before the program needs it. *(tested by `coderef/13_kq_test_kqd_module`,
   `coderef/14_kq_test_kqd_import`, the `lang.dynlib` module suite,
   `regression/compiler_fixes__a_class_of_a_dynamic_library_only_spawned`,
   `regression/compiler_fixes__a_class_of_a_dynamic_library_only_constructed`)*

## 14.2 What a file says about itself

1. Every file starts with a four-byte **magic** naming its kind (`KQOF` for an object and
   a static library, `KQEX` for an executable, `KQDL` for a dynamic library) and a
   **major version** of the format. The layouts of this chapter are those of major version
   **2** for an executable and a dynamic library, **5** for an object and a static library. All multi-byte values are little-endian.
2. An executable and a dynamic library carry the **ABI identity** of the toolchain that
   linked them (`kqx.md` §3, `kqd.md` §3). During the beta it is whole, the toolchain's
   version and the format revision (`1.0.0-beta.5+f7`), accepted only equal; from the
   first release candidate it is reduced, with the version that built the file
   (`1+f7;1.0.0-rc.1`, 14.3 rule 4; `koloq` specification 9.4). An object and a static library carry none: they are always
   relinked by the toolchain that consumes them.
3. A file's sections are found through its header (an executable, a dynamic library) or
   its block list (an object); a reader must not assume an order beyond the one the
   format document states.
4. **A method's signature has a fingerprint**, by which two programs compiled apart name the
   same method between two nodes: the first 16 bytes of the
   BLAKE3 of the name `fnobj(T,...)->R` that its method entry's parameter and result types
   give (`rtti.md` §5.2, `CLASS`), written as `fsig` names a function value's signature (`rtti.md`,
   `fsig`) -- the types' names separated by `,`, no `->R` for a method that returns nothing.
   `self` is part of it: a method that is not `static` (a constructor too) has it as its first
   parameter, a `ptr` (`fnobj(ptr,int64)->int64` for `fn sum(x : int64) -> int64`); a
   `static` method and a signal have none. `var` and `mov` on a parameter are not part of it: two methods that
   differ only by them have the same fingerprint.
   A type is named there the same way in every program: a primitive by its name; a class, a
   struct or an enum by its canonical name; a type without a name of its own by what it is made
   of -- `array<string>`, `array<int32,4>`, `tuple<string,bool>`, `variant<int16,bool>` (a case
   whose tag is not its rank written `tag:T`), `ptr<T>`, `future<T>`, `stream<T>`,
   `fnobj(T,...)->R` --, an alias by what it stands for, a map `__koloq_map_ptr` whatever its
   key and value types (the method's own name holds the key of its written signature). The
   name a binary's registry gives a type without one (`array#2`, `rtti.md` §5) is its rank in
   that binary and is never part of the fingerprint. *(tested by `net.link/`
   "signature_names")*

## 14.3 What a virtual machine accepts

1. A virtual machine **must** refuse, before running any code, an executable whose magic
   is not `KQEX`, whose major version is not the one it implements, or whose ABI identity
   differs from its own. The refusal names the file and, for an identity, both
   identities: `kqvm: app.kqx: error[KQVM-E009]: ABI mismatch: the file was built for 1.0.0-beta.1, this VM
   is 1.0.0-beta.2`. The exit status is non-zero. *(tested by `loader/` "other abi" and
   "another major version")*
2. It **must** refuse a file shorter than its header or than a section its header
   declares, and a section whose contents contradict the format (a function range outside
   the text, a type id outside the registry, an unknown import, a call to a native it does
   not have), without reading outside the file. *(tested by `loader/` "truncated", and the native by `test_vm_loader` "V-N1"; the other contradictions *untested*)*
3. The same rules apply to a dynamic library when it is loaded; a refused library raises
   the exception `lang.dynlib` defines for a failed load, and an executable that imports
   it is refused before it runs. *(tested by `loader/` "other abi" for `.kqd`; the refusal of the
   importing executable *untested*)*
4. A class or struct a dynamic library shares by its name with a type already in the
   program -- one of the program, of a static library both link, of a library loaded
   before -- **must** be laid out alike in both: the same fields (names and types, in
   order), the same virtual methods in the same order, and parents alike up the whole
   chain. Otherwise the load is refused, naming the library and the type, and the parent
   that differs: `plug2.kqd: the type basea_Base has another layout than the one already
   loaded`. An interface (an actor interface too) is compared the same way, all its methods
   in order: a message added at its end is refused. *(tested by
   `vm/dynlib_class_versions_layout`, `vm/dynlib_contract_versions`)*
5. **A module a library links statically has one state in the program**: its globals are
   those of the unit loaded before that has the module (the program, then the libraries in
   their order). A global of that module the other unit has under the same name with
   another type refuses the load, naming it: `plug2.kqd: the global cfg_level of the module
   cfg has another type than in plug1.kqd: another version of the module`. *(tested by
   `vm/dynlib_module_global_versions`)*
6. **Within one program, a module that two parts link in is one**: a dynamic library that
   links in a module the program, or a library already loaded, links in is attached to it
   when both link the same package version with the same offers (the fingerprint of what
   the module offers, `compat.md` §4 rule 3); otherwise it is refused at its load
   (`KQVM-E218`), even when its version only adds to the other. One program carries one
   version of each contract its parts share: a contract that evolves is deployed by rebuilding the parts that share it. *(tested by `vm/dynlib_class_versions_layout`,
   `vm/dynlib_contract_versions`, `vm/dynlib_module_global_versions`)*
7. Nothing in a file is executed before the checks above have passed: the entry
   function, then the module initialisers it calls, run on a fully loaded program.

## 14.4 What a linker accepts

1. A linker **must** refuse an input that is not an object or a static library of the
   major version it implements, naming the file. *(untested)* It refuses a dynamic library
   it links against whose ABI identity is not the one it writes, both identities said
   (`KQL-E008: dl.kqd: ABI mismatch: the library was built for 1.0.0-beta.5+f3, this toolchain writes
   1.0.0-beta.5+f4 -- rebuild it`). *(tested by `toolchain/tests/linker/abi_refusal_test.kq`)*
2. A link that leaves a reference unresolved — a function, a global, a type or a method
   that no input defines and no dynamic library provides — fails, naming each one.
   *(tested by the `coderef` and `pkgcli` error cases)*
3. An executable keeps the code its entry can reach and what that code needs (types,
   constants, fields, debug information); what the program cannot reach may be left out.
   A library keeps all its exports. Removing unreachable code must not change what a
   program observes. *(tested by every program of the sweeps)*

## 14.5 What a disassembler guarantees

1. `kqdis` renders any of the four kinds as KQA text (the KQA guide, `doc/asm/guide/`).
2. The listing of an object assembles back, with `kqa`, to an object with the same bytes.
   *(tested by `kqa/…`, the `reasm` step of the `kqa` stage)* *Deviation*: some
   listings do not assemble back yet: those of compiled code (the names of operator
   methods, block locals, variant writes, the argument count of some calls, non-ASCII
   characters); on 2026-11-06, 7 of the 51 standard libraries.

## 14.6 Compatibility

1. **Before 1.0** (the beta) no compatibility is promised: a new build may change any
   layout, and its virtual machine refuses the files of another ABI identity (14.3).
   Programs and libraries are rebuilt with the toolchain that runs them.
2. **From 1.0 on**, a virtual machine of major version 1 runs every executable and loads
   every dynamic library linked by a 1.x toolchain not newer than itself; a format change
   that breaks this is a new major version. The format documents of a release are its
   reference, and a change to them is listed in the release notes.
3. The **instruction set** belongs to the format (`opcodes.md`): an opcode's number, form
   and meaning do not change within a major version; a new opcode takes a free number.
4. **The identity that carries it** is reduced from the first release candidate: the major
   version and the format revision, then after `;` the version that built the file
   (`1+f5;1.0.0-rc.1`). A virtual machine, a linker, `koloq` and `kqapp` accept a file of
   their own identity, or of the same part before `;` built by a version that is not newer
   than theirs, in SemVer 2.0 order (a pre-release comes before its version); a version
   that is not SemVer 2.0 is refused. One rule, the virtual machine's (`kqvm
   --accepts-abi`), written once for the tools (`kqtc.abi`). Before the first release
   candidate the identity is whole (`1.0.0-beta.5+f5`), and accepted only equal.
   *(tested by the C test `test_abi_accepts` and `abi/abi_accepts_test`, on the same
   versions)*
5. **What a 1.x library may add**, without refusing a binary compiled against an older
   one: the binary records each declaration and each member it uses, with every value of
   an enum it names, each with its ABI fingerprint, in its compatibility section
   (`compat.md`), and only those are compared. A library may add declarations, methods
   that are not virtual, constructors, overloads of a function, `static` members, values
   of an enum as long as no existing value changes its number, and natives (a native's
   number is never reused, `natives.md`). It may not change or remove what a binary uses:
   a function's or a method's signature, a field's type, an enum value's number, the type
   a typedef names; nor add a field, a virtual method or a parent to a class a binary uses
   (its shape), which the binary's code depends on whatever members it calls, nor add,
   remove or change a method of an interface a binary uses (every method of an interface
   is part of its shape). **Who compares**: the linker, for each library it links in or
   against (`KQL-E004`), and the virtual machine, when it loads a dynamic library, before
   any of its code runs (`KQVM-E201` a declaration gone, `KQVM-E202` one changed, `KQVM-E203`
   a section it cannot read); each refusal names the declaration as the source does
   (`core.make is gone`). A generic is shared by its shape (`kqd.md`, the template markers): a change to a
   method's body does not stop two units from sharing its instances. *(tested by the
   `apis` stage: core v12 adds a method that is not virtual, an overload and an enum
   value, and links; v13 adds a field, and is refused with the class named)*
6. **Two versions of one static library in one program are refused**: two dynamic
   libraries that carry two different versions of the same static library (each linked
   with its own copy) -- another package version, or other offers -- are refused at the
   second load (`KQVM-E218`, 14.3 rule 6), even when the second version only added to the
   first (a message at the end of an actor interface, a field); the linker refuses the same
   at a link (`KQL-E004`). A static
   library is one copy per program; there is no promise to accept two later.

