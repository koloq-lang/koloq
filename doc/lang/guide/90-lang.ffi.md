# 90. `lang.ffi`

`lang.ffi` makes dynamic calls into native shared libraries (`.so`/`.dylib`/`.dll`) at
runtime: load a library, resolve a symbol with a typed signature, and call it,
marshalling values between Koloq and C.

```koloq
import lang.ffi
```

By default, **no raw memory is exposed**: native pointers are opaque `NativePtr`
handles, received from one call and passed to another, never directly dereferenceable
from Koloq source. (`read_bytes` is the one deliberate, narrow exception — §90.6.)

## 90.1 Loading a Library and Calling a Function

```koloq
import os

// The C math library: libm.so, libm.dylib -- under Windows, the C runtime (ucrtbase.dll).
var math_lib : string = "m"
if os.platform() == "windows" {
    math_lib = "ucrtbase"
}
var lib : lang.ffi.Library = lang.ffi.load(math_lib)
var sym : lang.ffi.Symbol = lib.symbol("sqrt", lang.ffi.CType.F64, [lang.ffi.CType.F64])
var result : lang.ffi.CValue = sym.call([lang.ffi.cfloat(16.0, lang.ffi.CType.F64)])
io.println("{result.as_float()}")   // 4.0
```

`Symbol.call(args) -> CValue` returns a value; `call_void(args)` is for a `CType.VOID`
return. `Library.has(name) -> bool` checks a symbol exists without resolving it,
`Library.name()` gives the name it was loaded by, and `close()` unloads it;
`lang.ffi.is_available(name) -> bool` checks whether a library can be loaded at all.
Everything throws `FfiException` (extends `Exception`, see [`root`](48-root.md)) on
failure — library not found, symbol not found, a type mismatch between the declared
signature and the `CValue`s passed, a library used after `close()` (`the library is
closed`).

A `Library` is `Closeable`: `using (lib = …) { … }` unloads it when its block is left, however
it is left ([37.12](37-exceptions.md#3712-closing-a-resource-with-using)).

## 90.2 `CType` and `CValue`

```koloq
export enum CType { VOID, I8, I16, I32, I64, U8, U16, U32, U64, F32, F64, BOOL, STRING, PTR, STRUCT, ARRAY, OUT }
```

Building an argument (a `CValue`'s `ctype()` must exactly match the position's declared
type in `Library.symbol(...)`):

```koloq no-check
lang.ffi.cint(value: int64, ctype: enum CType) -> CValue     // I8..I64, U8..U64
lang.ffi.cfloat(value: float64, ctype: enum CType) -> CValue // F32, F64
lang.ffi.cbool(value: bool) -> CValue
lang.ffi.cstring(value: string) -> CValue
lang.ffi.cptr(ptr: NativePtr) -> CValue
lang.ffi.out_param(inner: enum CType) -> CValue              // an out-parameter, §90.4
```

Reading a returned `CValue`:

```koloq no-check
fn ctype() -> enum CType
fn as_int() -> int64 / as_float() -> float64 / as_bool() -> bool
fn as_string() -> string / as_ptr() -> NativePtr
fn as_struct<T>() -> T / as_array<T>() -> array<T>   // see §90.3
```

`NativePtr.is_null() -> bool`; `lang.ffi.null_ptr() -> NativePtr` builds a null one.

A `NativePtr` holds a `lang.ffi.NativeAddress`, a `pointer` to a type no program
instantiates: an address in the native library's memory, which the VM never reads. The
collector does not follow it and the compaction does not move it; a copy of an object that
holds one -- `clone`, a message to an actor and its reply -- keeps the same address, so a
handle built by one actor can be given to another. `serialize` refuses it, naming the field
and its class (`` `_addr` of `lang_ffi_NativePtr` is a native address: it is not
serialized ``): an address means something in this process only.

```koloq
import io
import lang.ffi

class Connection {
    var handle : lang.ffi.NativePtr

    fn init(handle : lang.ffi.NativePtr) {
        self.handle = handle
    }
}

fn main() {
    val c : Connection = Connection(lang.ffi.null_ptr())
    val copy : Connection = clone c
    io.println("the copy's handle is null: {copy.handle.is_null()}")
}
```

## 90.3 Passing Structs and Arrays

A Koloq `struct`/`array` can be marshaled to the real C ABI layout (per-platform padding
and alignment, computed from RTTI):

```koloq no-check
lang.ffi.cstruct<T>(value: T) -> CValue      // T must be a struct
lang.ffi.carray<T>(value: array<T>) -> CValue
```

As a return value, `CType.STRUCT` only, through a dedicated factory naming the type —
here the C library's `div`, which returns a `div_t { int quot; int rem; }`:

```koloq
struct DivResult { quot : int32, rem : int32 }

var c_lib : string = "c"                 // the C library; under Windows, ucrtbase.dll
if os.platform() == "windows" {
    c_lib = "ucrtbase"
}
var libc : lang.ffi.Library = lang.ffi.load(c_lib)
var div_sym : lang.ffi.Symbol = libc.symbol_struct_ret<struct DivResult>("div",
                                     [lang.ffi.CType.I32, lang.ffi.CType.I32])
var q : struct DivResult = div_sym.call([lang.ffi.cint(17, lang.ffi.CType.I32),
                                         lang.ffi.cint(5, lang.ffi.CType.I32)]).as_struct<struct DivResult>()
io.println("{q.quot} {q.rem}")   // 3 2
```

As a call argument, declare the position `CType.STRUCT` (or `CType.ARRAY`) — for a C
function `int area(struct rect r)` of your own library:

```koloq no-check
var area : lang.ffi.Symbol = mylib.symbol("area", lang.ffi.CType.I32, [lang.ffi.CType.STRUCT])
var r : struct Rect = { w: 3, h: 4 }
var a : lang.ffi.CValue = area.call([lang.ffi.cstruct<struct Rect>(r)])
```

Only flat, fixed-shape values are supported: every field/element must be a primitive,
`string`, or itself a struct (nested to any depth) — an array/map/class/pointer/
variant/tuple/enum field makes the whole marshal fail with `FfiException`.
`CType.ARRAY` as a **return** type is not supported at all — C has no array-by-value
return at the ABI level (an array parameter or return always decays to a pointer), so
there is no well-defined shape for the marshaller to attach to.

## 90.4 Out-Parameters

For a native function that **writes** into an argument (e.g. `sqlite3_open`'s
`sqlite3 **ppDb`, or the `char **endptr` of the C library's `strtol`):

```koloq
var strtol : lang.ffi.Symbol = libc.symbol("strtol", lang.ffi.CType.I64,
                                    [lang.ffi.CType.STRING, lang.ffi.CType.OUT, lang.ffi.CType.I32])
var out_end : lang.ffi.CValue = lang.ffi.out_param(lang.ffi.CType.PTR)
var n : lang.ffi.CValue = strtol.call([lang.ffi.cstring("42abc"), out_end,
                                        lang.ffi.cint(10, lang.ffi.CType.I32)])
var end_ptr : lang.ffi.NativePtr = out_end.as_ptr()   // points at "abc"
io.println("{n.as_int()}")                             // 42
```

Declare that call position as `CType.OUT` itself in `Library.symbol(...)`. The runtime
allocates a scratch buffer sized for `inner`, passes its address, then **mutates the
same `CValue` object in place** after the call — its `ctype()` becomes `inner`, readable
via the ordinary `as_int`/`as_float`/`as_ptr`/etc. accessors.

> **The `CValue` from `out_param` must be kept in a variable and passed as that same
> variable** — not as a throwaway inline expression — since the mutation happens in
> place and there would be no way to read the written value back otherwise. `inner` is
> limited to a scalar type (`I8`..`PTR`), never `VOID`/`STRUCT`/`ARRAY`/`OUT` itself.

## 90.5 Callbacks

Wrap a Koloq function as a C-callable function pointer. The function takes
`array<lang.ffi.CValue>` and returns a `lang.ffi.CValue`; a named function or a
[lambda](29-lambdas.md) both work:

```koloq
fn incr(args : array<lang.ffi.CValue>) -> lang.ffi.CValue {
    return lang.ffi.cint(args[0].as_int() + 1, lang.ffi.CType.I32)
}

var incr_ptr : lang.ffi.NativePtr = lang.ffi.callback(incr, lang.ffi.CType.I32, [lang.ffi.CType.I32])

var cmp = | args : array<lang.ffi.CValue> | -> lang.ffi.CValue {
    lang.ffi.cint(0, lang.ffi.CType.I32)    // compare args[0]/args[1]
}
var cmp_ptr : lang.ffi.NativePtr = lang.ffi.callback(cmp, lang.ffi.CType.I32,
                                                       [lang.ffi.CType.PTR, lang.ffi.CType.PTR])
```

`ret`/`params` cannot be `CType.STRUCT`/`CType.ARRAY`. A lambda that **captures** a local
variable cannot be a callback: the C side has no way to pass its environment. The compiler
refuses it when the lambda is written as the argument or held by a local variable
([KQC-E310](appendix-i-error-codes.md#kqc-e310--capturing-lambda-as-a-native-callback));
a function value whose origin the compiler cannot follow is refused when the program runs,
with `FfiException`. Read what the callback needs from a module variable instead.

## 90.6 Reading Raw Bytes

```koloq no-check
lang.ffi.read_bytes(ptr: NativePtr, length: int32) -> array<uint8, 0>
```

The one deliberate exception to "no raw memory exposed": a bounded copy-out for
BLOB-shaped C APIs (e.g. `sqlite3_column_blob`'s pointer paired with
`sqlite3_column_bytes`'s length). A null `ptr` or non-positive `length` yields an empty
array. The reverse direction (Koloq bytes → native) needs no equivalent: `carray<T>`
for `T = uint8`, passed as `CType.ARRAY`, already covers it.

## 90.7 Limitations

- **A callback pointer is only valid for the duration of the native call that receives
  it.** Storing it and invoking it after that call returns is undefined behavior — this
  is **not** checked at runtime (it would need real closures with a GC-tracked
  environment). Invoking a callback from a **different thread** than the one that
  called `callback(...)`, however, **is** checked at runtime: it's refused with a clear
  diagnostic and a zeroed return value instead of corrupting VM state — still
  unsupported, but fails loud rather than silently.
- **Struct/array marshalling is flat only.** No array/map/class/pointer/variant/tuple/
  enum field, at any nesting depth — `FfiException` on encounter.
- **`CType.ARRAY` is never a valid return type.** Use `symbol_struct_ret<T>` (struct
  only) for a typed return value; an array-returning C function must be modeled as
  returning a pointer instead.


---

## Example Demonstrator

A complete, runnable demonstrator program is available in [`doc/lang/demo/vm_ffi/`](../demo/vm_ffi/):
- [`main.kq`](../demo/vm_ffi/src/main.kq)
- [`README.md`](../demo/vm_ffi/README.md)

---

Continue to [`lang.gc`](91-lang.gc.md).
