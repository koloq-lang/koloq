# Lesson 24: Calling C (FFI)

The Koloq VM can call functions of ordinary native libraries: the C library, the math
library, or any `.so`/`.dylib`/`.dll` you have. This is the **foreign function interface**
(FFI). In this lesson you call `strlen` and `abs` from the C library and `pow` from the math
library, from NXA, and you learn how values are converted on their way to C and back.

## What you will learn

- The FFI natives: `ffi_load`, `ffi_symbol`, `ffi_call`, `ffi_close` (and `ffi_has`,
  `ffi_is_available`).
- How a C signature is described: a C type number for the result and an array of them for
  the parameters.
- How arguments and results travel: objects of the class `lang_ffi_CValue`.
- How failures show up, and the allowlist `KOLOQ_FFI_ALLOWLIST`.

## The idea

A C function knows nothing about slots, tags or the garbage collector. The VM stands in
between: you tell it the C signature of the function, you give it Koloq values, and it
converts them to the C calling convention of the machine, makes the call, and converts the
result back.

```
 NXA                               the VM (FFI natives)                 C
 ─────────────────────────────     ──────────────────────────────       ───────────────
 ffi_load("c")              ──►    opens libc (libc.so, libc.dylib…) ─► handle 1
 ffi_symbol(1, "strlen")    ──►    looks the symbol up               ─► its address
 ffi_call(1, addr, U64,     ──►    "hello, world" → const char*      ─► strlen(...)
          [STRING], [arg])  ◄──    size_t 12      → CValue(U64, 12) ◄─ 12
```

**Library names.** `ffi_load("c")` tries the platform's usual file names for a short name
(`libc.so`, `libc.dylib`, `c.dll`…); a name containing a path separator is taken as a file
name, as given. The result is a handle (1 or more), or `-1` when nothing could be opened.

**C types** are small integers:

| C type | number | C type | number | C type | number |
|---|---|---|---|---|---|
| `VOID` | 0 | `U8` | 5 | `BOOL` | 11 |
| `I8` | 1 | `U16` | 6 | `STRING` | 12 |
| `I16` | 2 | `U32` | 7 | `PTR` | 13 |
| `I32` | 3 | `U64` | 8 | `STRUCT` | 14 |
| `I64` | 4 | `F32` | 9 | `ARRAY` | 15 |
| | | `F64` | 10 | `OUT` | 16 |

**Values** cross the border as objects of the class `lang_ffi_CValue`. The natives find
this class by its name and use its fields by position, so a program declares it with
exactly these fields:

```kqa
lang_ffi_CValue : class {
    public _ctype : int32,          ; the C type number; -1 marks a failed call
    public _int_val : int64,        ; integers and BOOL
    public _float_val : float64,    ; F32, F64
    public _str_val : string,       ; STRING
    public _ptr_val : uint64        ; PTR
}
```

An argument's `_ctype` must be exactly the C type its position declares: an `I32`
parameter takes a value of C type `I32`, not `I64`. When something is wrong (a type that
does not match, a value that cannot be converted), `ffi_call` returns a `CValue` whose
`_ctype` is `-1`.

## Instructions of the day

| Native | Arguments → result |
|---|---|
| `ffi_is_available` | `name : string` → `bool` |
| `ffi_load` | `name : string` → `int64` handle, or `-1` |
| `ffi_has` | `lib : int64, symbol : string` → `bool` |
| `ffi_symbol` | `lib : int64, symbol : string` → `int64` address, or `0` |
| `ffi_call` | `lib : int64, address : int64, ret : int32, params : array<int32>, args : array<lang_ffi_CValue>, struct_type : uint64` → `lang_ffi_CValue` |
| `ffi_close` | `lib : int64` → `bool` |

All of them are called with `calln d, native, n` (lesson 22): the arguments in
`d+1..d+n`, the untyped result in `d`.

## The program

`cinterop.kqa` has small helpers that build `CValue`s (`cint`, `cdouble`, `cstring`), one
helper that looks a function up and calls it (`ccall`), and a `main` that makes three calls:

```kqa
; cinterop.kqa -- calls strlen and abs from the C library, pow from libm
.export main
.extern native io_println fn
.extern native ffi_load fn
.extern native ffi_symbol fn
.extern native ffi_call fn
.extern native ffi_close fn

.type
    ; a value crossing the border, as the VM's FFI natives read and write it
    lang_ffi_CValue : class {
        public _ctype : int32,
        public _int_val : int64,
        public _float_val : float64,
        public _str_val : string,
        public _ptr_val : uint64
    }
    CTypes : array<int32, 0>
    CValues : array<lang_ffi_CValue, 0>

.text
    ; prints a label followed by a string
    .fn say(label : string, s : string)
    .text
        str_cat r2, label, s
        mov r4, r2
        calln r3, io_println, 1
        ret
    .end

    ; a C integer argument of C type t (I32 = 3, I64 = 4, U64 = 8...)
    .fn cint(v : int64, t : int32) -> lang_ffi_CValue
    .local
        c : lang_ffi_CValue
    .text
        newobj c, lang_ffi_CValue
        mov [c._ctype], t
        mov [c._int_val], v
        ret c
    .end

    ; a C double argument (F64 = 10)
    .fn cdouble(f : float64) -> lang_ffi_CValue
    .local
        c : lang_ffi_CValue
    .text
        newobj c, lang_ffi_CValue
        mov r2, 10
        mov [c._ctype], r2
        mov [c._float_val], f
        ret c
    .end

    ; a C string argument (STRING = 12): the VM passes a NUL-terminated copy
    .fn cstring(s : string) -> lang_ffi_CValue
    .local
        c : lang_ffi_CValue
    .text
        newobj c, lang_ffi_CValue
        mov r2, 12
        mov [c._ctype], r2
        mov [c._str_val], s
        ret c
    .end

    ; calls the C function `name` of the library `lib`: `ret` and `params` give
    ; its C signature, `args` its arguments; a result of C type -1 is a failure
    .fn ccall(lib : int64, name : string, ret : int32, params : CTypes, args : CValues) -> lang_ffi_CValue
    .local
        sym : int64
        failed : lang_ffi_CValue
    .text
        mov r8, lib
        mov r9, name
        calln r7, ffi_symbol, 2             ; the function's address, or 0
        mov sym, (int64) r7
        jne sym, 0, found
        newobj failed, lang_ffi_CValue
        mov r10, -1
        mov [failed._ctype], r10
        ret failed
    found:
        mov (int64) r8, lib
        mov (int64) r9, sym
        mov (int32) r10, ret
        mov (CTypes) r11, params
        mov (CValues) r12, args
        mov (uint64) r13, 0                 ; the struct type of a STRUCT result: none
        calln r7, ffi_call, 6
        ret (lang_ffi_CValue) r7
    .end

    .fn main()
    .local
        libc : int64
        libm : int64
        params : CTypes
        args : CValues
        result : lang_ffi_CValue
    .text
        ; open the libraries by their short names
        mov r6, "c"
        calln r5, ffi_load, 1               ; a handle, or -1
        mov libc, (int64) r5
        jlt libc, 0, no_lib
        mov (string) r6, "m"
        calln r5, ffi_load, 1
        mov libm, (int64) r5
        jlt libm, 0, no_lib

        ; size_t strlen(const char *s) : (STRING) -> U64
        mov (int64) r7, 0
        newarr params, CTypes, r7
        mov r8, 12
        push params, r8
        newarr args, CValues, r7
        mov (string) r10, "hello, world"
        callk r9, cstring, 1
        push args, (lang_ffi_CValue) r9
        mov (int64) r12, libc
        mov (string) r13, "strlen"
        mov (int32) r14, 8
        mov (CTypes) r15, params
        mov (CValues) r16, args
        callk r11, ccall, 5
        mov result, (lang_ffi_CValue) r11
        mov r17, [result._ctype]
        jeq r17, -1, failed
        mov r18, [result._int_val]
        cast r18, string
        mov (string) r20, "strlen: "
        mov (string) r21, r18
        callk r19, say, 2

        ; int abs(int n) : (I32) -> I32
        mov (int64) r7, 0
        newarr params, CTypes, r7
        mov (int32) r8, 3
        push params, r8
        newarr args, CValues, r7
        mov (int64) r25, -42
        mov (int32) r26, 3
        callk r24, cint, 2                  ; a window of its own: r11 is the ccall result below
        push args, (lang_ffi_CValue) r24
        mov (int64) r12, libc
        mov (string) r13, "abs"
        mov (int32) r14, 3
        mov (CTypes) r15, params
        mov (CValues) r16, args
        callk r11, ccall, 5
        mov result, (lang_ffi_CValue) r11
        mov r17, [result._ctype]
        jeq r17, -1, failed
        mov (int64) r18, [result._int_val]
        cast r18, string
        mov (string) r20, "abs: "
        mov (string) r21, r18
        callk r19, say, 2

        ; double pow(double x, double y) : (F64, F64) -> F64
        mov (int64) r7, 0
        newarr params, CTypes, r7
        mov (int32) r8, 10
        push params, r8
        push params, r8
        newarr args, CValues, r7
        mov (float64) r10, 2.0
        callk r9, cdouble, 1
        push args, (lang_ffi_CValue) r9
        mov (float64) r10, 10.0
        callk r9, cdouble, 1
        push args, (lang_ffi_CValue) r9
        mov (int64) r12, libm
        mov (string) r13, "pow"
        mov (int32) r14, 10
        mov (CTypes) r15, params
        mov (CValues) r16, args
        callk r11, ccall, 5
        mov result, (lang_ffi_CValue) r11
        mov r17, [result._ctype]
        jeq r17, -1, failed
        mov r22, [result._float_val]
        cast r22, string
        mov (string) r20, "pow: "
        mov (string) r21, r22
        callk r19, say, 2

        mov (int64) r6, libm
        calln r5, ffi_close, 1
        mov (int64) r6, libc
        calln r5, ffi_close, 1
        mov (int32) r23, 0
        halt r23
    no_lib:
        mov (string) r6, "cannot open a C library"
        calln r5, io_println, 1
        mov (int32) r23, 1
        halt r23
    failed:
        mov (string) r6, "the call failed"
        calln r5, io_println, 1
        mov (int32) r23, 2
        halt r23
    .end
```

How it works:

- **`cint`, `cdouble`, `cstring`** create a `CValue` with `newobj` and fill the two fields
  that matter. A string argument is handed to C as a NUL-terminated copy (`const char*`).
- **`ccall`** asks `ffi_symbol` for the function's address; `0` means "no such symbol", and
  `ccall` then returns a `CValue` of C type `-1` itself. Otherwise it passes the six
  arguments of `ffi_call`. The last one is only used for a function returning a struct
  (C type `STRUCT`); here it is `0`.
- **Each call in `main`** follows the same four steps: build `params` (the C types of the
  parameters, in order), build `args` (one `CValue` per parameter), call `ccall` with the
  result's C type, then test `_ctype` before reading `_int_val` or `_float_val`.
- **`strlen`** returns a `size_t`, declared `U64` (8); **`abs`** takes and returns an `int`,
  declared `I32` (3); **`pow`** takes two `double`s and returns one, all `F64` (10).
- **Call windows.** `cint` needs two argument slots. Called at `r9`, it would use `r10` and
  `r11`, and `r11` is where `ccall` puts its result a few lines later, a `CValue`: the
  assembler would refuse a slot that is an `int32` in one place and a `CValue` in another.
  So `cint` gets a window of its own, at `r24`. The frame grows to fit; you never declare
  its size.

## Build and run

```bash
kqa -s -o cinterop.kqo cinterop.kqa
kql cinterop.kqo -o cinterop.kqx -L $KOLOQ_STD_LIB --libs base --libs actor
kqvm cinterop.kqx; echo rc=$?
```

```text
strlen: 12
abs: 42
pow: 1024.0
rc=0
```

**The allowlist.** A deployment can restrict which native libraries a program may open:
when the environment variable `KOLOQ_FFI_ALLOWLIST` is set, only the names it lists
(comma-separated) can be loaded, and the VM says so on the standard error stream:

```bash
KOLOQ_FFI_ALLOWLIST=m kqvm cinterop.kqx; echo rc=$?
```

```text
FFI: Library 'c' is not in the configured allowlist (KOLOQ_FFI_ALLOWLIST)
cannot open a C library
rc=1
```

## Look inside with `kqdis`

```bash
kqdis cinterop.kqo -o cinterop.kqa
```

The helper `ccall`, as the assembler encoded it:

```kqa
    .fn ccall(lib : int64, name : string, ret : int32, params : CTypes, args : CValues) -> lang_ffi_CValue
    .local
        sym : int64
        failed : lang_ffi_CValue
    .frame 14
    .text
        mov r8, lib                                  ; 19: MOVE
        mov r9, name                                 ; 20: MOVE
        calln r7, ffi_symbol, 2                      ; 21: CALLN
        mov sym, (int64) r7                          ; 23: MOVE
        jne sym, 0, L29                              ; 24: JNEIK
        newobj failed, lang_ffi_CValue              ; 25: NEWOBJ
        mov r10, -1                                  ; 26: LOADI
        mov [failed._ctype], r10                     ; 27: SETF
        ret failed                                   ; 28: RET
    L29:
        mov r8, lib                                  ; 29: MOVE
        mov (int64) r9, sym                          ; 30: MOVE
        mov r10, ret                                 ; 31: MOVE
        mov r11, params                              ; 32: MOVE
        mov r12, args                                ; 33: MOVE
        mov (uint64) r13, 0                          ; 34: LOADK
        calln r7, ffi_call, 6                        ; 35: CALLN
        ret (lang_ffi_CValue) r7                    ; 37: RET
    .end
```

- `calln` takes **two words** (21 then 23, 35 then 37): the second holds the argument count.
- The label `found` became `L29`, the word it marks: `kqdis` names labels by position.
- `mov [failed._ctype], r10` is a `SETF`: a field write through the object in `failed`.

The Koloq module `lang.ffi` (`doc/lang/guide/90-lang.ffi.md`) is built on these same
natives: its `Library.symbol`, `Symbol.call` and `cint`/`cstring` are thin layers over
`ffi_symbol`, `ffi_call` and `CValue` objects, and they turn a `_ctype` of `-1` into an
`FfiException`.

## Exercises

1. Add a fourth call: `int toupper(int c)` from the C library, with the character `'a'`.
2. Pass a `double` where `strlen` expects a `STRING`. What does the program print?

<details>
<summary>Solutions</summary>

1. Insert this block before the two `ffi_close` calls. `mov (int64) r25, 'a'` writes the
   character's code, 97, into an `int64` slot:

   ```kqa
           ; int toupper(int c) : (I32) -> I32
           mov (int64) r7, 0
           newarr params, CTypes, r7
           mov (int32) r8, 3
           push params, r8
           newarr args, CValues, r7
           mov (int64) r25, 'a'
           mov (int32) r26, 3
           callk r24, cint, 2
           push args, (lang_ffi_CValue) r24
           mov (int64) r12, libc
           mov (string) r13, "toupper"
           mov (int32) r14, 3
           mov (CTypes) r15, params
           mov (CValues) r16, args
           callk r11, ccall, 5
           mov result, (lang_ffi_CValue) r11
           mov r17, [result._ctype]
           jeq r17, -1, failed
           mov (int64) r18, [result._int_val]
           cast r18, string
           mov (string) r20, "toupper: "
           mov (string) r21, r18
           callk r19, say, 2
   ```

   ```text
   strlen: 12
   abs: 42
   pow: 1024.0
   toupper: 65
   ```

2. Replace the two lines that build the `strlen` argument with
   `mov (float64) r10, 3.5` and `callk r9, cdouble, 1`. The argument's C type (`F64`) does
   not match the declared parameter (`STRING`), so `ffi_call` refuses the call and returns a
   `CValue` of C type `-1`:

   ```text
   the call failed
   ```

   and the exit status is 2.

</details>

## Pitfalls

- **Declaring the wrong C signature.** The VM trusts the types you give for the result and
  the parameters. A `size_t` declared `I32`, or a missing parameter, calls the C function
  with the wrong values; check the C prototype.
- **Reading the result without testing `_ctype`.** A failed call still returns an object;
  only its `_ctype` of `-1` tells you it failed.
- **Declaring `lang_ffi_CValue` differently.** The natives find the class by its name and
  its fields by their order.
- **Keeping C pointers around.** A `PTR` result is an address in native memory, opaque to
  the program: pass it to other C functions, never read it as Koloq memory.

## Summary

- `ffi_load` opens a native library, `ffi_symbol` finds a function, `ffi_call` calls it
  with a signature made of C type numbers, `ffi_close` releases the library.
- Arguments and results are `lang_ffi_CValue` objects; a result of C type `-1` is a failure.
- `KOLOQ_FFI_ALLOWLIST` limits which libraries a program may open.

Next, [lesson 25](25-capstone-project.md) puts the whole tutorial together in one project.
