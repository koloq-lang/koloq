# 2. Program Structure

A Koloq source file is either a **program** (an executable unit) or a **module**
(a reusable library). A file begins with one of the two declarations; a file without
one is a program named after its file.

## 2.1 Programs vs Modules

### Programs

A program declares its name with `program` and must provide a `main` function. The
`main` function is the entry point invoked by the VM.

```koloq
program myapp

fn main() {
    // entry point
}
```

`main` takes no parameters: the command-line arguments are read with `os.args()`, the
program's path first ([`os`](72-os.md)):

```koloq
import io
import os

fn main() {
    for var arg in os.args() {
        io.println(arg)
    }
}
```

`main` may also declare a return type of `int32`; the value it returns becomes the
process exit code (`0` conventionally means success, matching Unix convention):

```koloq
program myapp

import os

fn main() -> int32 {
    if os.args().len() < 2 {
        return 1  // no argument: kqvm exits with status 1
    }
    return 0      // success
}
```

A `main` with no return type — the common case — always exits with code `0`. An
uncaught exception always exits with code `1`, regardless of what `main` declares.
Only a plain integer return type (`int8`/`16`/`32`/`64`, signed or unsigned) becomes
the exit code this way — any other return type (`bool`, `string`, a class, ...) exits
with the conventional `0` instead, exactly like a `main` with no return type at all.
For an explicit, immediate exit from anywhere in a program, see `os.exit()`
([`os`](72-os.md)).

### Modules

A module declares its name with `module` and exposes symbols to importers with the
`export` keyword. Modules do not define `main`.

```koloq
module test_module

export fn add(a: int8, b: int8) -> int8 {
    return a + b
}

export const VERSION : string = "1.0"
```

Only symbols marked `export` are visible to code that imports the module. Everything
else is private to the module.

## 2.2 The `export` Keyword

`export` can be applied to functions, variables, constants, classes, structs, enums,
typedefs, typealiases, interfaces, and extensions (an actor class is a class).

```koloq
module shapes

export struct Point {
    x : int32,
    y : int32
}

export typedef Distance float64

export class Circle {
    fn init() {}
}
```

### export required

`export required` marks an exported symbol as **required**: the linker is forbidden from
eliminating it during Dead Code Elimination (DCE) or Dead Type Elimination (DTE), even
if no imported module references it at link time.

```koloq
module plugins

// Always present in the final binary: the host creates it by name at run time
export required class PluginError extends Exception {
    fn init() {
        super.init()
    }
}
```

See [§45.10 export required](45-modules-imports.md#4510-export-required) for details.

## 2.3 Imports

A program or module brings another module into scope with `import`. Imported symbols
are accessed with a qualified name `module_name.symbol`.

```koloq no-check
program test

import test_module

var sum = test_module.add(5, 8)
var v = test_module.VERSION
```

An import may give the module another name (`import encoding.json as json`). Imports,
qualified access, and module resolution are covered in detail in
[Modules & Imports](45-modules-imports.md).

## 2.4 Top-Level Declarations

At the top level (outside any function), a file may contain:

- Variable and constant declarations (`var`, `val`, `const`)
- Type declarations (`struct`, `enum`, `typedef`, `typealias`, `class`, `actor class`, `interface`)
- Function declarations (`fn`)
- Extensions (`extension`)
- `import` statements
- Annotation-decorated declarations (`#extern`, `#native`, ...)

Top-level variables are global. They can be initialized with expressions, including
calls to functions declared elsewhere in the file.

```koloq
program test

const PI : float32 = 3.14
var radius : float32 = 5.0
var area : float32 = PI * radius * radius

fn main() {}
```

## 2.5 Comments

Koloq supports three comment forms:

```koloq no-check
// Single-line comment

/*
   Multi-line block comment
*/

/#
   Documentation comment (doc-comment).
   Used to document functions, types, and extensions.
#/
```

The `/# ... #/` form is a documentation comment, used by tooling to describe the symbol
that follows it:

```koloq
/#
Return the length of a string.
#/
fn length(s : string) -> int32 {
    return s.len()
}
```

Doc-comments support Markdown and a small set of structured `@` tags (`@param`,
`@returns`, `@throws`, ...). The full convention is described in
[Documentation Comments](47-doc-comments.md).

## 2.6 Whitespace and Statement Termination

Koloq does not require semicolons, nor line breaks: a statement ends where its grammar
ends, so an expression may go on over several lines, and `;` may separate two statements
written on one line. Blocks
are delimited by braces `{ }`. Indentation is not significant but is recommended for
readability.

```koloq
fn main() {
    var x : int8 = 1
    var y : int8 = 2
    var z : int8 = x + y
}
```

### Statement Chaining with Semicolons

Koloq allows the semicolon `;` strictly as a statement separator to chain multiple statements
on the **same line**:

```koloq
fn main() {
    var x : int8 = 1; var y : int8 = 2; var z : int8 = x + y
}
```

The semicolon is strictly an inline statement separator:
- A statement behind `;` on the same line is required: trailing semicolons at the end of a line (e.g. `var x = 1;`) or before `}` are rejected with a compile error.
- Consecutive semicolons (`x = 1;; y = 2`) and semicolons alone on a line are not permitted (no empty statements).
- The last statement of the line is terminated by the line break as usual.
