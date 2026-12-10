# 45. Modules & Imports

Code is organized into **modules** (reusable libraries) and **programs** (executables). A
module declares its name with `module` and exposes symbols with `export`. A program or
module brings another module into scope with `import` and accesses its symbols through a
qualified name.

## 45.1 Declaring a Module

```koloq
module test_module

export const VERSION : string = "1.0"

export fn add(a: int8, b: int8) -> int8 {
    return a + b
}
```

Only `export`ed symbols are visible to importers; everything else is module-private.

## 45.2 Exporting Symbols

`export` applies to constants, variables, functions, classes, structs, enums, typedefs,
typealiases, and extensions.

```koloq
module test_module

export const const_a : int8 = 0
export var a_array : array<int8> = [1, 2, 3]
export struct Person { name : string, age : int8 }
export enum Days { Monday, Tuesday, Wednesday, Thursday, Friday, Saturday, Sunday }
export typedef MyInt int8
export typealias field string<20>
export class BaseClass { fn init() {} }
export extension<str : S isfrom string> { fn is_blank() -> bool { return str.trim().len() == 0 } }
```

What an exported declaration names must be visible to the importer too: an exported
function cannot return, or take, a struct, an enum, a class or a typedef the module keeps
private, nor can an exported struct have a field of such a type (`KQC-E312`, appendix I).
Export the type as well. The members of an exported class are the exception: a private
type they name travels with the class.

## 45.3 Importing a Module

The examples that import `test_module` assume it was built as a library from the
declarations of 45.1 and 45.2 (and, from 45.5 on, a few more classes and generics);
they are not run on their own.

```koloq no-check
program test

import test_module
```

After importing, symbols are accessed with `module_name.symbol`:

```koloq no-check
var var_a = test_module.const_a
var addition = test_module.add(5, 8)
```

An import names a module, never one of its symbols: `import test_module.Person` is refused
(`KQC-E302`) -- import the module and write `test_module.Person`. An exported `var` may be
assigned through the module (`test_module.a_array = [4]`). A program cannot import itself.
Before `main` runs, the globals of each module are initialized once, those of a module
before those of the modules that import it.

An import may give the module another name in the file, with `as`:

```koloq
import encoding.json as json

var v : json.JsonValue = json.parse("[1, 2]")
```

The module then has that name only, in this file: `encoding.json.parse(...)` is an error
there (`KQC-E316`). Its extensions apply as without an alias. An alias may not repeat a
name the file has already -- another import, a declaration, the program, the module itself
-- and a module given one is imported once in the file; the implicit `root` and `stdext`
take none (`KQC-E315`).

A module named like a module of the standard library reaches that one this way: in a
module `foo.log`, the name `log` is the module itself, and the standard library's is
imported as another name.

```koloq
module foo.log

import log as std_log

export fn quiet() {
    std_log.set_level(std_log.Level.ERROR)
}
```

## 45.4 Qualified Access to Types

User-defined types from a module use the module name in the type position:

```koloq no-check
// struct
var a_person : struct test_module.Person = { name: "John", age: 30 }

// enum
var a_weekday : enum test_module.Days = test_module.Days.Wednesday

// typedef / typealias
var a_field : test_module.field = "test"
var a_super : test_module.MyInt = 10
```

## 45.5 Using Imported Classes

Imported classes are instantiated and used through the module name, including static
methods, operators, and inheritance.

```koloq no-check
var base_class = test_module.BaseClass()

var other_class  : test_module.OtherClass = test_module.OtherClass()
var other_class2 : test_module.OtherClass = test_module.OtherClass.create()  // static
var other_class3 : test_module.OtherClass = other_class + other_class2       // operator

class Anothersub extends test_module.SubClass {
    fn init() {
        super.init()
    }
}
```

## 45.6 Imported Generics

Generic functions and classes from a module are instantiated with the qualified name:

```koloq no-check
var my_struct : struct test_module.GenericStruct<int8>

fn main() {
    var my_var : int32 = test_module.GenericFunc<int32>(1)
    var a_class : test_module.GenericClass<float64> = test_module.GenericClass<float64>()
}
```

## 45.7 Imported Extensions

Extensions exported by a module become available on the relevant types after import,
adding methods callable with the usual dot syntax:

```koloq
import math

var val64 : float64 = -15.5
var abs_val64 : float64 = val64.abs()    // 15.5, from the extension math exports
```

## 45.8 Module Resolution and Linking

When you `import a_module`, the compiler resolves the module either from a pre-built
library (`.kqs` / `.kqd`) in the library directory or from sources in the source
directories, compiling them on demand. Static libraries are preferred over dynamic ones
unless `--link-dynamic` forces dynamic linking. See [Compilation §3.5](03-compilation.md).

## 45.9 Multiple Files in One Module/Program

A module or program can span multiple `.kq` files, as long as every file declares the
same `module`/`program` name. When compiling, pass all files (or a directory) to `kqc`
(see [Compilation](03-compilation.md)).

## 45.10 export required

### Purpose

`export required` combines a regular `export` with a **linker preservation guarantee**.
The linker's Dead Code Elimination (DCE) and Dead Type Elimination (DTE) passes are
unconditionally forbidden from removing a `required` symbol, even if no user code
references it at link time.

### Syntax

```koloq no-check
export required fn   <function_decl>
export required class <class_decl>
```

`required` is only meaningful in combination with `export`. Using it on a non-exported
declaration is a compile-time error.

### Behaviour vs plain `export`

| | `export` | `export required` |
|---|---|---|
| Symbol visible to importers | ✓ | ✓ |
| Survives DCE/DTE unconditionally | ✗ | ✓ |
| Transitive type dependencies kept | ✗ (unless referenced) | ✓ |

### When to use

Use `export required` for symbols consumed **outside the static call graph** known at
link time:

- **VM-thrown exception types** — the VM allocates and throws these by name at runtime
  (e.g. division by zero). User code never instantiates them directly, so the linker
  would otherwise eliminate them.
- **Runtime bootstrap functions** — entry points invoked before any user module is
  loaded.
- **Reflection / dynamic-dispatch targets** — symbols resolved by name at runtime.

### Example

The standard library keeps the exceptions the VM throws (`DivisionByZeroException`,
`OutOfBoundException`, `NullPointerException`) this way. A module of your own does the
same for what is only reached by name at run time:

```koloq
module plugins

// Thrown by the host by name; no code of the module creates it.
export required class PluginError extends Exception {
    fn init() {
        super.init()
    }
}

// Looked up by name when the plugin is loaded.
export required fn plugin_entry() -> int32 {
    return 0
}
```

### Transitive preservation

When a required **class** is preserved, the linker's reachability closure automatically
keeps all its dependencies:

- Parent classes (full inheritance chain)
- Field types of every member
- Element types of arrays, pointers, variants, and tuples used as field types

Marking only `PluginError` as required is therefore sufficient to also keep
its base class `Exception` and all types referenced from `Exception`'s fields
(`stack_trace`, `stack_trace_entry`, …).

### Interaction with DCE (functions)

When `export required` targets a **function**, the function is added to the linker's
initial "needed" set before the DCE pass, making it always reachable regardless of
call-graph analysis.
