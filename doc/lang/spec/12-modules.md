# 12. Modules

**Status: audited (2026-10-31); 12.6 written (2026-11-17); 12.7 written (2026-11-18).** Rules marked *untested* have no test program yet.

This chapter defines programs and modules, imports and exports, the order in which the
globals of several modules are initialized, annotations and documentation comments. How
a module is found and built (library paths, `.kqs` and `.kqd` files, packages) belongs
to the tools, `kqc` and `koloq`, not to the language.

Error tests named `core/…` are in `tests/lang/core/programs/`; run-time tests named
`vmlang/…` are in `tests/vm/lang/programs/`, `vm/…` in `tests/vm/cases/programs/`.

## 12.1 Programs and modules

1. A source file begins with `program name` or `module name`; a file without either is a
   program named after its file (2.1 rule 1). A program has a function
   `fn main()`, where it starts; a module has none: a `main` in a module is a compile-time
   error. A program or a module may span several files that declare the same name.
   `main` takes no parameter (`KQC-E317`): nothing calls it, and the arguments of the
   program are read with `os.args()`.
   *(tested by `core/module_import`, `core/program_imports_own_name`,
   `compiler_fixes__the_entry_of_a_program_takes_no_parameter`, stage `apis`)*
2. The module `root` is imported implicitly by every file: its symbols (`Exception` and
   the standard exceptions, `Actor`, `future<T>`, `all_responses`, `first_response`, `Ordering`)
   are named without a prefix. The extensions of `stdext` (`len()`, `append()`…) are
   available implicitly too.

## 12.2 Exports and imports

1. In a module, `export` makes a declaration visible to the modules that import it:
   constants, variables, functions, classes, structs, enums, typedefs, typealiases and
   extensions. A declaration without `export` is private to its module. An exported
   declaration names only types its importers can name: a struct, an enum, a class or a
   typedef of the module that it names (in the signature of a function, the fields of a
   struct, the type of a variable, a constant or a typedef) must be exported too, or it
   is a compile-time error (`KQC-E312`). The members of an exported class are the
   exception: a private type they name is exported with the class. The body of an
   exported generic is compiled again by its importer: the private functions and
   constants it names travel with it, but a private type or variable it names is
   `KQC-E312` too. *(tested by `core/module_error`, stage `apis`)*
2. `import m` makes the exported symbols of the module `m` available as `m.symbol`, a
   type as `m.Type` (`struct m.S`, `enum m.E`), and its exported extensions on the types
   they extend. A module name may have several parts (`import net.url`, then
   `net.url.parse(…)`). Naming a symbol `m` does not export is a compile-time error. An
   exported `var` may be read and assigned through the module (`m.count = 4`). An import
   names a module, never one of its symbols: `import m.T`, where `T` is a type or a function
   of `m`, is a compile-time error (`KQC-E302`) -- import `m` and write `m.T`.
   *(tested by `core/module_import`, `vmlang/111_typedef_typealias_cross_module`,
   `vmlang/94_generic_free_function_cross_module`, `vmlang/312_spec_modules`,
   `reported_errors__an_import_names_a_type_not_a_module`)*

3. A program cannot import itself. *(tested by `core/program_imports_own_name`)*
4. `export required` exports a function or a class that the linker must keep even when
   nothing in the program refers to it (a type the virtual machine raises by name, a
   target of reflection). `required` without `export` is a compile-time error.
5. **An alias.** `import m as a` imports `m` and names it `a` in the file: its symbols are
   `a.symbol`, its types `a.Type` (`struct a.S`, `enum a.E`, `cast<a.T>`, `is a.C`,
   `a.Box<int32>`); `m` may be dotted, `a` is one identifier. The module has that name only
   in the file: its own name there is a compile-time error (`KQC-E316`). Its extensions
   apply as for an import without alias. An alias is a name of the file alone: it is not
   exported and no metadata holds it; a documentation link names the module by its own
   name. An alias may not be the name of another import, of a declaration of the file's
   top level, of the program, or of the module the file is in (`import log as log` in
   `foo.log`); a module given an alias is imported once in the file; `root` and
   `stdext`, imported implicitly, take none -- each a compile-time error (`KQC-E315`).
   It is how a module named like a module of the standard library (`foo.log`, where `log`
   is the module itself) reaches that one: `import log as std_log`. *(tested by
   `compiler_fixes__a_module_imported_under_an_alias`,
   `__a_module_named_like_the_stdlib_reaches_it_by_an_alias`,
   `__an_aliased_module_named_by_its_own_name`, `__an_alias_that_names_another_import`,
   `__a_module_imported_twice_with_an_alias`, `__an_implicit_module_takes_no_alias`)*

## 12.3 Initialization

1. Before `main` runs, the globals of every module the program uses are initialized:
   those of a module before those of the modules that import it, and within a module in
   the order of 4.5. Each module is initialized once. *(tested by
   `vmlang/312_spec_modules`)*

## 12.4 Annotations

1. An annotation is a line `#name(key = value, …)` written just before a declaration;
   several may be stacked; one that takes no key may be written `#name`, without its
   parentheses. `#require` binds no declaration but its source file: it may
   stand alone, anywhere at the top level of the file (the standard library writes it
   after `module`). An unknown annotation, a key it does not have, a key it needs
   left out, and a `#native` or `#extern` that binds no function are compile-time errors.
   *(tested by `native_fixes__annotation_stray_key`,
   `native_fixes__annotation_missing_key`, `native_fixes__annotation_binds_nothing`)*
2. `#native`, `#extern`, `#kqc_def` and `#require` bind a declaration to the virtual
   machine, to an external symbol, to a definition the compiler needs, or to a library.
   They are how the standard library is built; their keys, identifiers and library names
   belong to the implementation, not to the language. A function declared with `#native`
   or `#extern` has no body. A library `#require` names must be on the library path, as
   one an `import` names (`KQC-E301`). *(tested by
   `vmlang/245_native_function_values`, `native_fixes__require_absent_library`)*

3. `#flags`, written just before an enum, makes its members bits (3.11 rule 6). It takes
   no key; one that marks no enum is a compile-time error (`KQC-E100`). *(tested by
   `enums__flags_marks_no_enum`, `enums__flags_takes_no_key`)*

## 12.5 Documentation comments

1. A comment `/# … #/` written just before a declaration is its documentation comment.
   Like any comment (chapter 1), it has no effect on what the program computes. Its
   content, tags and Markdown dialect are defined by the documentation tool, `koloq-doc`
   (guide, appendix F). *(tested by `tests/lang/doc`)*

## 12.6 Libraries loaded while the program runs

A program may load a dynamic library (a `.kqd`) from a path known only when it runs, with
the module `lang.dynlib` (guide, chapter 89), and reach its functions and types with
`lang.reflect` and `lang.rtti`. How the file is built and laid out belongs to the tools and
to its format (`doc/format/kqd.md`); this section defines what the program observes.

1. `lang.dynlib.load(path)` loads the library and gives a `Module`; a library that cannot
   be found or loaded raises `DynLibException` (14.3 rule 3). A module of the standard
   library that the program and the library both use has one state: the library sees
   the globals the program sees. A library made from another version of a generic class
   that the program or an earlier library also instantiates is refused when it is loaded,
   both versions named. *(tested by `vm/generic_instances_dynlib`)*
2. **Each load has its own names.** The types and functions of the library's own modules
   belong to that load: two versions of one module, loaded together from two files, are
   two sets of types and functions, and each version's code reads its own types. Two
   classes of one name from two loads are two types: `isfrom` between them is false, a
   `cast` from one to the other is refused, and an object of one passed where the other
   is expected is refused. A type the program already has (one the library exports and
   the program was compiled against, a type of the standard library) is the program's.
   *(tested by `vm/dynlib_two_versions`)*
3. `Module.type_by_name(name)` gives the type of that load; `Module.call(name, args)` and
   `Module.call_void(name, args)` (from `lang.reflect`) run the function of that load.
   Without a module, `lang.reflect.call` runs the function of the first load that exports
   it, in the order of the loads, and `lang.rtti.type_by_name` finds the program's own type
   first, then the first load's. *(tested by `vm/dynlib_two_versions`)*
4. Loading a file already loaded gives the same load back. After `Module.unload()`, every
   method of that `Module` raises `DynLibException`; loading and unloading again keeps each
   version apart. *(tested by `vm/dynlib_two_versions`)*
5. A program, with every library it loads, holds at most 1,048,576 types (a type id is 32
   bits; `kqvm --type-table` sets a smaller table). A library whose types do not fit is
   refused when it is loaded (`no room left in the program's type table`). An unloaded
   library's types keep their place while a value of one of them lives; once none does, their
   place is freed for the libraries loaded later, and a `TypeInfo` kept of one of them then
   names no type. A library loaded later takes up again the types it shares -- the standard
   library's, the function types, the arrays, tuples and variants -- rather than new entries:
   only a library's own types take new ones. *(tested by `vm/dynlib_type_table_full`,
   `vm/dynlib_types_taken_up_after_unload`, `vm/dynlib_type_ranges_freed`)*

## 12.7 The standard library across 1.x

1. The standard library follows the rule of 14.6 rule 5: a 1.x release adds to it, and
   does not change or remove what a binary built against an earlier 1.x uses.
2. The reference of what it offers is frozen at the first release candidate and checked
   by the gate: the catalog of its natives (a number never reused) and the API index of
   each of its libraries (`api_index_data`, `koloq` 9.9), with its members; the layouts of
   its classes, which the virtual machine checks. A change of a frozen reference is a
   release note. Until the release candidate the references follow the tree (`UPDATE=1`
   rewrites them); from it on, an entry changed or removed fails the gate.
   *(tested by the gate's step `frozen references`, `tests/frozen/check_frozen_references.sh`,
   at N0 too)*
