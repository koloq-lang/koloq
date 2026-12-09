# 13. Native interface

**Status: audited (2026-10-31).** Rules marked *untested* have no test program yet.

This chapter defines the boundary between a Koloq program and native code written in C:
what crosses it, in which form, and what a callback may be. The interface is the
standard module `lang.ffi`; its functions are listed in the guide (chapter 90).
Loading Koloq libraries at run time (`lang.dynlib`) is not part of this boundary: it
loads `.kqd` libraries, which are Koloq code.

Tests named `ffi/…` are in `tests/lang/modules/lang.ffi/programs/`.

## 13.1 Libraries and symbols

1. A program loads a native shared library by name (`lang.ffi.load("m")`) and resolves a
   function in it with an explicit signature: a result type and the parameter types,
   given as `CType` values. Nothing is inferred from the C side. *(tested by `ffi/basics`)*
2. A library that cannot be loaded, a symbol that cannot be found, and a call whose
   arguments do not have the declared types raise `FfiException`.
3. A deployment may restrict which libraries a program can load; a library outside the
   allowed set cannot be loaded. How the set is given is defined by the virtual machine.
   *(tested by `ffi/library_policy`)*

## 13.2 What crosses

1. An argument or a result is a `CValue` built from a Koloq value, of one of these kinds:
   the integer types of C (`I8`…`U64`), `F32`, `F64`, `BOOL`, `STRING`, an opaque pointer
   (`PTR`), and a struct or an array marshalled to the C layout of the platform. An integer
   that does not fit its C type raises `FfiException`. *(tested by
   `ffi/cint_range`)*
2. **A string** is passed as a copy, NUL-terminated, in UTF-8; a returned C string is
   copied into a new Koloq string.
3. **A struct or an array** is marshalled by value, field by field, in the C layout of the
   platform, its padding and alignment included. Every field or element must be a
   number, a `bool`, a `string` or a struct of those, to any depth; any other field (an
   array, a map, a class, a pointer, a variant, a tuple, an enum) raises `FfiException`.
   An array is never a result. *(tested by `ffi/structs`, `ffi/struct_call`)*
4. **A native pointer** is an opaque `NativePtr`: it can be received, compared with null
   and passed back, never read or written from Koloq. The one exception is
   `read_bytes(ptr, length)`, which copies `length` bytes into a new array.
   *(tested by `ffi/bytes`)*
5. **An out-parameter** is a `CValue` created by `out_param(type)`, of a scalar type; the
   call writes into it, and the same `CValue` then holds the value written.
   *(tested by `ffi/out_param`)*
6. No Koloq object is ever given to C by address: native code cannot reach the Koloq
   heap.

## 13.3 Callbacks

1. `lang.ffi.callback(f, ret, params)` gives a `NativePtr` that C can call as a function
   pointer. `f` takes an `array<CValue>` and returns a `CValue`; it is a named function or
   a lambda that captures nothing. `ret` and `params` cannot be a struct or an array.
   *(tested by `ffi/callback`)*
2. A lambda that captures is refused at compile time; a function value whose origin the
   compiler cannot see is refused when the program runs, with `FfiException`.
   *(decision L18)*

3. A callback pointer is valid only during the native call that receives it. Calling it
   later is undefined: the implementation does not check it. *(untested)*
4. A callback called from another thread than the one that created it is refused: the
   call returns a zeroed value and the virtual machine reports the error.
   *(tested by `ffi/thread_callback`)*
5. A callback runs as ordinary Koloq code, on the actor that made the native call. An
   exception that leaves it does not cross C: the callback returns a zeroed value to C,
   and the program goes on after the native call. *(tested by
   `ffi/callback_exception`)*
