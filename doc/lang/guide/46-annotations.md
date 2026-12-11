# 46. Annotations

Annotations (also called directives) are metadata that decorate a declaration. They begin
with `#` and are written on the line(s) immediately preceding the declaration they apply
to. Annotations connect Koloq code to the VM, to native functions, and to external
symbols.

## 46.1 `#native` — Bind to a Native VM Function

`#native` declares that a function is implemented by the VM, identified by a numeric `id`
from the native function catalog. The function has **no body**.

```koloq no-check
#native(function="sqrt", id=0x0001)
fn sqrt(a: float64) -> float64

#native(function="print", id=0x0201)
fn print(msg: string)

#native(function="println", id=0x0202)
fn println(msg: string)
```

Parameters:

| Key | Meaning |
|-----|---------|
| `function` | The native function name |
| `id` | The catalog ID of the native function |

## 46.2 `#extern` — Bind to an External Symbol

`#extern` declares that a function or type is provided externally (resolved at link time
by a symbol `key`). Like native functions, external functions have no body.

```koloq no-check
#extern(function="abs", key="__koloq_math_abs")
fn abs(a: float64) -> float64
```

`#extern` also applies to types — structs, typedefs, enums, and classes — binding a Koloq
type to an external runtime type:

```koloq no-check
#extern(type="person", key="__koloq_person")
struct person {
    name : string,
    age: int8
}

#extern(type="MyInt", key="__koloq_myint")
typedef MyInt int32

#extern(type="Days", key="__koloq_days")
enum Days { Monday, Tuesday, Wednesday, Thursday, Friday, Saturday, Sunday }

#extern(type="Base", key="__base")
class Base {
    var name : string
    fn init()
    fn signal(a:int32) -> float64
}
```

Parameters:

| Key | Meaning |
|-----|---------|
| `function` | External function name |
| `type` | External type name |
| `key` | Link-time symbol key used to resolve the entity |

## 46.3 `#kqc_def` — Compiler Definition Binding

`#kqc_def` ties a declaration to a compiler-recognized definition. It is used, for
example, to designate the root exception type so the compiler can wire up exception
handling.

```koloq no-check
#extern(type="Exception", key="koloq_exception")
#kqc_def(type="exception_root", key="Exception")
class Exception {
    var type : uint32
    var message : string
    // ...
    fn init()
}
```

Annotations stack: a declaration can carry several annotation lines, as shown above with
`#extern` and `#kqc_def` together.

## 46.4 `#require` — Declare a Library Dependency

`#require` declares that the current module depends on another library, ensuring it is
linked. The standard library uses it to require its runtime support library.

```koloq
module std

#require(library="base.kqs")
```

Parameter:

| Key | Meaning |
|-----|---------|
| `library` | The library that must be linked (e.g. a `.kqs` file) |

## 46.5 Annotations on Exported Declarations

Annotations combine freely with `export`. For example, the standard library exports
external-backed helper functions:

```koloq no-check
#extern(function="str_len", key="__koloq_string_len")
fn str_len(msg:string) -> int32

#native(function="println", id=0x0202)
export fn println(msg:string="")
```

The standard library modules ([Part XII onward](README.md)) are built on exactly this
mechanism: they wrap `#native`/`#extern` bindings in ordinary exported functions,
classes, and extensions.

`#flags`, written alone before an enum, makes its members bits that a value combines:
[16.9](16-enums.md#169-flags-flags).

An unknown annotation, a key it does not have, a key it needs left out, a `#native` or
`#extern` that binds no function, and a `#flags` that marks no enum are compile-time errors
(`KQC-E100` for an unknown name).
A library `#require` names must be on the library path, as one an `import` names
(`KQC-E301`).
