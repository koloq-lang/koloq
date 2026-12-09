# 89. `lang.dynlib`

`lang.dynlib` loads `.kqd` dynamic libraries **explicitly, at runtime**, from a path
only known at execution time (an optional plugin, a reload) — distinct from the
language's own **implicit** `.kqd` dependency resolution, which runs before `main` and
cannot express a runtime-computed path.

```koloq
import lang.dynlib
```

`Module` only *loads and inspects* a library. Actually resolving a symbol by name —
calling a function, instantiating a type, reading a global — is
[`lang.reflect`](92-lang.reflect.md)'s job, which consumes the `TypeInfo` this module
hands out.

## 89.1 Loading

```koloq no-check
lang.dynlib.load(path: string) -> Module
lang.dynlib.is_loaded(path: string) -> bool
```

Throws `DynLibException` (extends `Exception`, see [`root`](48-root.md)) if the
library cannot be found or loaded. A library is loaded only when the program and the libraries already loaded
were built against the API it offers, and it against theirs: a declaration one of them uses
that it no longer offers, or offers changed, refuses it before any of its code runs, the
declaration named (`compiled against another API (error[KQVM-E201]: …)`, [`kqvm`](../../tools/spec/kqvm.md) §6.5).

A library has one state per module with the program: a module of the standard library that
the program and the library both import is shared, so a locale set through `i18n` by one is
the locale the other reads ([KQD format, §16](../../format/kqd.md)). The load fails when
the library and the program were built from two versions of one generic class.

## 89.2 Inspecting

```koloq no-check
fn name() -> string
fn path() -> string
fn exports() -> array<Export>
fn has(symbol: string) -> bool
fn type_by_name(type_name: string) -> lang.rtti.TypeInfo   // hand off to lang.reflect
fn unload() var
```

```koloq no-check
export enum ExportKind { FUNCTION = 0, TYPE = 1, DATA = 2 }
export class Export {
    fn name() -> string
    fn kind() -> enum ExportKind
}
```

```koloq no-check
var m : lang.dynlib.Module = lang.dynlib.load("plugins/extra.kqd")
for var e in m.exports() {
    io.println("{e.name()} ({e.kind()})")
}

if m.has("compute") {
    var t : lang.rtti.TypeInfo = m.type_by_name("Plugin")
    // pass t to lang.reflect to actually instantiate/call it
}
```

Every method throws `DynLibException` (`the module is unloaded`) once the module has been `unload()`ed. The last example
needs a `plugins/extra.kqd` to load; the demonstrator below builds one.

## 89.3 Two Versions of One Module

Each load has its own types and functions: two versions of one module can be loaded together,
from two files, and each is reached through its `Module`. `lang.reflect` gives a module two
methods, `call` and `call_void`, that run a function **of that load**:

```koloq no-check
import lang.reflect

var v1 : lang.dynlib.Module = lang.dynlib.load("v1/greet.kqd")
var v2 : lang.dynlib.Module = lang.dynlib.load("v2/greet.kqd")
var a : lang.reflect.Any = v1.call("greet_version_sc938c42c37", [])    // 1
var b : lang.reflect.Any = v2.call("greet_version_sc938c42c37", [])    // 2
var info : lang.reflect.Any = lang.reflect.create(v2.type_by_name("greet_Info"), [])
```

- The names `call` takes are the decorated symbols the library exports, its signature key
  last ([KQO format, §12.1](../../format/kqo.md#121-the-names-of-functions-and-types-and-the-signature-key)): list them with `Module.exports()` or `kqdis greet.kqd`
  rather than writing them by hand -- a key changes with the types of the function's
  parameters and result, a class among them named with its module.
- `Module.type_by_name` gives the type of that load; the two versions' `greet_Info` are two
  types (`equals` and `is_derived_from` are false), and an object of one passed where the other
  is expected is refused.
- Without a module, `lang.reflect.call` finds the function of the **first** load that exports
  it, in the order of the loads; `lang.rtti.type_by_name` finds the program's own type first,
  then the first load's.
- Loading the same file again gives the same load back.
- A load's own modules are its own, but the types of a **static** library both loads link
  (the standard library's, or a package's) are shared by name. If the two were built against
  two versions in which such a class gained a field or a virtual method, the second load is
  refused with `DynLibException`: `the type basea_Base has another layout than the one already
  loaded`. Rebuild both against one version.


---

## Example Demonstrator

A complete, runnable demonstrator program is available in [`doc/lang/demo/vm_dynlib/`](../demo/vm_dynlib/):
- [`main.kq`](../demo/vm_dynlib/src/main.kq)
- Dynamic Plugin Source: [`plugin/plugin.kq`](../demo/vm_dynlib/plugin/src/plugin.kq)
- [`README.md`](../demo/vm_dynlib/README.md)

---

Continue to [`lang.ffi`](90-lang.ffi.md).
