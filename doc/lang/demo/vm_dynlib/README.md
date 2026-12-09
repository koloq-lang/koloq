# Koloq Dynamic Library (.kqd) Runtime Loader Demonstrator

This demonstrator illustrates late-binding dynamic library loading, export table inspection, and RTTI reflection over compiled `.kqd` libraries at runtime using `lang.dynlib`.

---

## Key Concepts Demonstrated

1. **Module Compilation (`.kqd`)**:
   - Compiling a reusable plugin module (`plugin/src/plugin.kq`) into an explicit dynamic library (`plugin.kqd`).

2. **Late Runtime Loading**:
   - Checking whether a library is currently loaded using `lang.dynlib.is_loaded(path)`.
   - Explicit runtime loading with `lang.dynlib.load(path)` returning a `Module` handle.

3. **Symbol & Export Table Introspection**:
   - Testing symbol presence with `module.has(symbol_name)`.
   - Iterating all exported symbols with `module.exports()`.
   - Symbol classification via `ExportKind` (`FUNCTION`, `TYPE`, `DATA`).

4. **RTTI Type Reflection on Loaded Libraries**:
   - Resolving exported struct/class types into global RTTI `TypeInfo` instances via `module.type_by_name(name)`.
   - Inspecting memory layouts, sizes, and field names dynamically.

5. **Lifecycle Management & Resource Safety**:
   - Explicit library unloading using `module.unload()`.
   - Automatic invalidation of unloaded handles, throwing `DynLibException` on use-after-unload.
   - Comprehensive error checking for missing libraries and unresolved types.

---

## Building and Running

This demo is a package of the demos workspace (see [the demos README](../README.md#running-the-demos)).
With the Koloq environment initialized, from this directory:

```bash
koloq run
```

or from `doc/lang/demo/`: `koloq run -p vm_dynlib_demo`. koloq builds the demo (and what it depends on)
into `doc/lang/demo/target/debug/`, then runs it.

