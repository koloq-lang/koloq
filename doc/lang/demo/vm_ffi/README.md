# Koloq Foreign Function Interface (FFI) Demonstrator

This demonstrator shows how to interface directly with native C shared libraries (`libm`, `libc`) using typed C signatures, primitive/composite ABI marshalling, and error handling through `lang.ffi`.

---

## Key Concepts Demonstrated

1. **Native Library Lifecycle**:
   - Probing library availability with `lang.ffi.is_available(name)`.
   - Loading native libraries dynamically via `lang.ffi.load("m")` and `lang.ffi.load("c")`.
   - Releasing shared library handles safely using `library.close()`.

2. **Typed C Signature Invocation**:
   - Resolving function symbols with `library.symbol(name, ret_ctype, param_ctypes)`.
   - Calling native math functions from `libm`: `sqrt`, `pow`, `cos`.
   - Calling POSIX/C standard functions from `libc`: `strlen`, `getpid`, `puts`.
   - On Windows both libraries are the C runtime, `ucrtbase`, where `getpid` is spelled
     `_getpid`: the demo picks the names with `os.platform()`.

3. **C Value Box/Unbox Marshalling**:
   - Wrapping primitives: `cint`, `cfloat`, `cstring`, `cptr`.
   - Unwrapping return values with type enforcement: `.as_int()`, `.as_float()`, `.as_string()`.

4. **Composite C Struct & Array Marshalling**:
   - Bi-directional struct marshalling via `lang.ffi.cstruct(s)` and `.as_struct<T>()`.
   - Bi-directional array marshalling via `lang.ffi.carray(arr)` and `.as_array<T>()`.
   - Support for flat structs and structs containing strings.

5. **Pointer Safety & Exception Handling**:
   - Creating null pointers via `lang.ffi.null_ptr()` and checking `.is_null()`.
   - Graceful error recovery via `FfiException` for non-existent libraries, missing symbols, and incompatible type unboxing.

---

## Building and Running

This demo is a package of the demos workspace (see [the demos README](../README.md#running-the-demos)).
With the Koloq environment initialized, from this directory:

```bash
koloq run
```

or from `doc/lang/demo/`: `koloq run -p vm_ffi_demo`. koloq builds the demo (and what it depends on)
into `doc/lang/demo/target/debug/`, then runs it.

