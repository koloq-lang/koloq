# 22. Foreign Function Interface (FFI)

The FFI loads the operating system's shared libraries (`.so`, `.dylib`, `.dll`) and calls
their C functions. In KQA it is a family of natives; the standard module `lang.ffi` wraps
them for Koloq programs with typed signatures and conversions.

## 22.1 The natives

| Native | Arguments | Result |
|---|---|---|
| `ffi_load` | a library name or path (`string`) | a library handle (`int64`), −1 when it cannot be opened |
| `ffi_is_available` | a library name | `bool` |
| `ffi_has` | a handle, a symbol name | `bool` |
| `ffi_symbol` | a handle, a symbol name | the symbol's address (`int64`), 0 when absent |
| `ffi_call` | a handle, a function address, the result's C type, an array of the parameters' C types, an array of argument values, a struct type id (0 for anything else) | the result, as a boxed C value |
| `ffi_close` | a handle | `bool` |
| `ffi_marshal_struct`, `ffi_unmarshal_struct` | a struct value / a buffer | a C struct built from a struct of the program, and back |
| `ffi_marshal_array`, `ffi_unmarshal_array` | an array / a buffer | the same for arrays |
| `ffi_callback` | a function value, its C types | a C function pointer that calls it |
| `ffi_read_bytes` | an address, a length | an array of bytes |
| `ffi_to_address`, `ffi_from_address` | an address | the same address, as a `NativeAddress` or as a `uint64` |

The library name follows the system's rules for loading shared libraries
(`libc.so.6` on Linux, `libc.dylib` on macOS). `ffi_call` takes its C types and argument
values as arrays of the `lang.ffi` module's types (`CType`, `CValue`); a program that calls C
functions is most simply written in Koloq with that module, and KQA code calls it.

## 22.2 An example

```kqa
; ffi.kqa: opens the C library and looks two symbols up
.export main
.extern native io_println fn
.extern native ffi_load fn
.extern native ffi_has fn
.extern native ffi_close fn

.text
    .fn report(lib : int64, name : string)
    .text
        mov   r3, lib
        mov   r4, name
        calln r2, ffi_has, 2
        mov   r6, " missing"
        jz    (bool) r2, print
        mov   r6, " found"
    print:
        str_cat r6, name, r6
        calln r5, io_println, 1
        ret
    .end

    .fn main()
    .local
        lib : int64
    .text
        mov   r2, "libc.dylib"              ; "libc.so.6" on Linux
        calln r1, ffi_load, 1
        mov   lib, (int64) r1
        jle   lib, 0, failed
        mov   r4, lib
        mov   r5, "strlen"
        callk r3, report, 2
        mov   r4, lib
        mov   r5, "no_such_function"
        callk r3, report, 2
        mov   (int64) r2, lib
        calln r1, ffi_close, 1
        mov   (int64) r6, 0
        halt  r6
    failed:
        mov   (string) r2, "cannot open the C library"
        calln r1, io_println, 1
        mov   (int64) r6, 1
        halt  r6
    .end
```

```text
strlen found
no_such_function missing
```
