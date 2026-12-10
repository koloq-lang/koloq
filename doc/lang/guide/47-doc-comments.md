# 47. Documentation Comments

Koloq has a dedicated **documentation comment** form, `/# ... #/`, used to describe
the public API of a program or module — types, classes, functions, methods, fields,
enums, variants, operators, extensions, modules, and actors. Its content is
**Markdown**, so documentation reads well both in source and when rendered by tooling
(`koloq-doc`).

Documentation comments are distinct from ordinary comments:

| Form | Purpose |
|------|---------|
| `// ...` | Single-line comment — explains *implementation* |
| `/* ... */` | Block comment — explains *implementation* |
| `/# ... #/` | **Doc-comment** — documents the *API* (the symbol that follows) |

Use `//` and `/* */` to explain *how* code works inside a body; use `/# #/` to document
*what* a declaration is and *how to use it*.

## 47.1 Placement

A doc-comment documents the declaration that **immediately follows** it. When a
declaration also carries [annotations](46-annotations.md) (`#native`, `#extern`, ...),
the annotations come **first**, then the doc-comment, then the declaration:

```koloq no-check
#native(function="sqrt", id=0x0001)
/#
Square root of a floating-point value.

@param a   The value whose root is computed; must be `>= 0`.
@returns   The square root of `a`.
#/
export fn sqrt(a: float64) -> float64
```

A doc-comment placed **just before** the `program` or `module` header documents the
compilation unit itself (module-level documentation); placed after it, the comment
documents the declaration that follows.

## 47.2 Anatomy of a Doc-Comment

A doc-comment has three optional parts, in order:

1. **Summary** — a single sentence on the first line, ending with a period. Tooling
   extracts it on its own (in indexes, hovers, summaries).
2. **Description** — free Markdown after a blank line: paragraphs, lists, `inline code`,
   fenced ` ```koloq ` blocks, and links to other symbols `[OtherType]`.
3. **Structured tags** — a canonical set of `@` tags carrying machine-extractable
   metadata (parameters, return value, exceptions, ...).

```koloq
/#
Divide two integers.

Performs an integer division and returns the quotient. The remainder is
discarded; use `modulo` if you need it.

@param a   The dividend.
@param b   The divisor.
@returns   The integer quotient of `a / b`.
@throws DivisionByZeroException  When `b == 0`.
@example
    var r = divide(10, 2)   // 5
@see modulo
@since 1.2
#/
fn divide(a: int32, b: int32) -> int32 {
    if b == 0 {
        throw DivisionByZeroException()
    }
    return a /: b
}
```

> **Why `@` tags instead of Markdown headings?** In Koloq, `#` already introduces
> [annotations](46-annotations.md) (`#native`, `#extern`). Reserving `#` for headings
> *inside* a doc-comment would clash visually with the annotations on the same
> declaration. The `@` tags are unambiguous: inside a doc-comment everything is text, so
> `@` is never the address-of operator.

## 47.3 Canonical Tags

All tags are optional. When present, the recommended order is: description, then
`@param*`, `@typeparam*`, `@returns`, `@throws*`, `@example`, `@see`, `@since`,
`@deprecated`, `@effect`.

| Tag | Applies to | Meaning |
|-----|------------|---------|
| `@param <name>` | functions, methods, lambdas, operators | One per parameter; `<name>` must match the signature (verifiable by tooling) |
| `@typeparam <T>` | generics (`fn<T>`, `class<T>`, `struct<T>`, `extension`) | Documents a type parameter |
| `@returns` | anything with `-> T` | Describes the return value |
| `@throws <Type>` | anything that may `throw` | Documents one thrown exception (ties to [Exceptions](37-exceptions.md)) |
| `@field <name>` | structs, classes | Documents a field inline (alternative to a per-field doc-comment) |
| `@example` | anything | An example: indented lines or a ` ```koloq ` block, run by `koloq test` (47.7.5) |
| `@see <ref>` | anything | Cross-reference to another symbol |
| `@since <version>` | anything | Version in which the symbol was introduced |
| `@deprecated [message]` | anything | Marks the symbol obsolete; tooling/compiler may emit a warning |
| `@inheritdoc` | overriding methods/members | Inherit the base symbol's documentation in place, then extend it (see [§47.7.6](#4776-documentation-inheritance)) |
| `@effect <word>...` | messages of an `actor interface` | What a call does: `read-only` (it changes nothing), `destructive` (it may change or delete what it reaches), `may-repeat` (doing it again is safe: a replayed call has the effect of one, so a caller may retry it); without it, a message is destructive, and not safe to repeat. A tool made of the message (MCP, `ai.tool_specs`) carries it; `koloq-doc` refuses another word and shows it as **Effect**, and so does the editor's hover, its completion beside the signature (`(read-only)`) |

A `@param`/`@typeparam`/`@throws`/`@field` tag can span multiple lines; continuation
lines are simply indented under the tag.

## 47.4 Examples by Construct

### Module

```koloq
/#
Standard extensions for strings, arrays, and maps.

@since 1.0
#/
module std
```

### Function

```koloq
/#
Return a greeting for the given name.

@param name  The person to greet; defaults to `"World"`.
@returns     A greeting string.
#/
fn greet(name: string = "World") -> string {
    return "Hello {name}!"
}
```

### Class, inheritance, method, field

```koloq
/# A shape in the 2D plane. #/
class Figure {
    fn init() { return }

    /# Area of the shape. #/
    virtual fn area() -> float64 { return 0.0 }
}

/#
A circle in the 2D plane.

@typeparam T  Numeric type of the coordinates and radius.
@see Figure
#/
export class Circle<T> extends Figure {
    /# Radius of the circle, in world units. #/
    var radius : T

    fn init(r : T) var {
        super.init()
        self.radius = r
    }

    /#
    Area of the circle.

    @returns `pi * radius^2`.
    #/
    override fn area() -> float64 {
        val r : float64 = cast<float64>(radius)
        return 3.14159 * r * r
    }
}
```

### Struct (with `@field`)

```koloq
/#
A 2D point.

@field x  Horizontal coordinate.
@field y  Vertical coordinate.
#/
export struct Point {
    x : int32,
    y : int32
}
```

### Enum

```koloq
/#
The primary colors.
#/
export enum Color { RED, GREEN, BLUE }
```

### Exceptions

```koloq
/#
Read an element from the array.

@typeparam T  The element type.
@param items  The array to read.
@param index  Zero-based position.
@returns      The element at `index`.
@throws OutOfBoundException  When `index` is outside `0 .. items.len()-1`.
#/
fn at<T>(items: array<T>, index: int32) -> T {
    return items[index]
}
```

### Operator overloading

```koloq
class Vec2 {
    var x : float64
    var y : float64

    fn init(px : float64, py : float64) var {
        self.x = px
        self.y = py
    }

    /#
    Vector addition.

    @param other  The right-hand operand.
    @returns      A new vector equal to `self + other`.
    #/
    operator +(other: Vec2) -> Vec2 {
        return Vec2(x + other.x, y + other.y)
    }
}
```

### Extension (the dominant pattern in the standard library)

```koloq
/#
Standard methods for all strings.

@typeparam S  Any type derived from `string`.
#/
export extension<str : S isfrom string> {
    /#
    Number of characters of the string.

    @returns  The number of characters.
    #/
    fn char_count() -> int32 { return str.len() }
}
```

### Actors

Actor declarations follow the same convention; document message-handling methods like
any other method.

```koloq
/#
A thread-safe counter actor.

@since 2.0
#/
actor class Counter {
    /#
    Increment the counter (fire-and-forget).

    @param by  The increment; defaults to `1`.
    #/
    fn increment(by: int32 = 1) { /* ... */ }
}
```

## 47.5 Style Guidelines

- Write the **summary** in the imperative or descriptive present (e.g. "Return the
  length", "A circle in the 2D plane"), as a single sentence.
- Keep the summary self-contained; put details in the description body.
- Document **every public parameter and return value** for non-trivial functions; omit
  tags only when the signature is fully self-explanatory.
- Document **every exception** a function may surface with `@throws`.
- Prefer linking symbols with `[Name]` and `@see` over repeating prose.
- Reserve `//` and `/* */` for implementation notes; do not use `/# #/` inside function
  bodies.

## 47.6 A Summary Alone

Every tag is optional: a doc-comment of one summary line is complete, and tags can be
added to it later.

```koloq
/#
Return the length of a string.
#/
fn length(s : string) -> int32 { return s.len() }
```

## 47.7 Tooling and Markdown Dialect

Doc-comments are consumed by three tools that all read the **same** `/# #/` source: the
documentation generator `koloq-doc`, the editor (through the language server), and the doc-test
runner. The tools' side is specified in
[`doc/tools/spec/doc-comments.md`](../../tools/spec/doc-comments.md); this section defines the
parts that affect what you *write*.

### 47.7.1 Markdown Dialect

Doc-comment bodies are **CommonMark**, with a small, fixed set of extensions:

| Feature | Allowed | Notes |
|---------|---------|-------|
| Paragraphs, lists, emphasis, `inline code` | ✅ | Standard CommonMark |
| Fenced code blocks | ✅ | A language tag is required; ` ```koloq ` enables highlighting and doc tests |
| Tables | ✅ | GitHub-flavored subset |
| Autolinks `<https://...>` and `[text](url)` | ✅ | For **external** links |
| Symbol links `[Name]`, `[Name::path]` | ✅ | **Koloq extension** — resolved against the symbol table, not a URL |
| Raw HTML | ❌ | Rejected, to keep IDE hover rendering safe and portable |

Pin to this dialect so a doc-comment renders identically in source, on the generated site,
and in editor hover.

### 47.7.2 `koloq-doc` — Generated Site

`koloq-doc build` turns a package's public API into a versioned, searchable site
(`--format html`) or a tree of Markdown files (`--format md`) for an existing wiki. Only
`export`ed symbols appear unless `--private` is passed. The **summary** (§47.2) is used in
indexes and search results, so keep it self-contained.

### 47.7.3 At Compile Time: Checks and Embedded Documentation

`kqc` reads the doc-comments too, when asked:

- `--warn-doc basic` checks them against the code: a `@param` that names no parameter, a
  `@returns` on a function that returns nothing, an `@inheritdoc` with no base to inherit
  from. `--warn-doc strict` also reports what is missing or loose: a summary, an
  undocumented parameter, a missing `@returns`, a summary that is not one sentence. Each
  finding is a warning on the declaration's line; it never stops the build.
- `--embed-docs` stores the documentation of what the library exports inside the
  compiled `.kqs` or `.kqd`, so the editor and `koloq-doc` can document a dependency shipped
  without its sources. `--doc-package` and `--doc-version` name the package and version
  recorded with it. `koloq` passes these options for you (`[package] embed_docs`, on by
  default).

```bash
kqc mylib/ --kqs mylib.kqs --warn-doc strict --embed-docs --doc-package mylib --doc-version 1.2.0
```

### 47.7.4 Editor Integration

The language server renders doc-comments inline:

- **Hover** shows summary, description, and the `@param`/`@returns`/`@throws` tags formatted.
- **Signature help** highlights the active parameter and shows its `@param` text while you type.
- **Completion** shows the summary; `@deprecated` symbols are struck through.

This is why documenting parameters and writing a crisp one-sentence summary pays off
immediately, not only on the website.

### 47.7.5 Doc Tests

`koloq test` runs your examples: after the programs of `tests/`, every `@example` of the
package's modules — as indented lines or in a ` ```koloq ` block — is compiled and run as a
test of its own, named after what it documents (`doc/geometry.divide`). `koloq test
--doc` runs them alone. A drifting example fails the test run.

An example is the body of a small program that imports the documented module, `test`
and `io`. So it calls the module by its name, as a user of the module does, and it
asserts with the [`test`](95-test.md) module — or ends a line with `// =>` and the
expected value:

```koloq
module geometry

/#
Integer division.

@example
    var r = geometry.divide(10, 2)   // => 5
@example
    test.assert_eq(geometry.divide(9, 3), 3)
#/
export fn divide(a : int32, b : int32) -> int32 {
    return a / b
}
```

`// => 5` after `var r = …` checks `r`; after an expression, the expression. An example
passes when its program ends normally: a failed assertion throws, and the test fails.

Use ` ```koloq,no_test ` for illustrative snippets that should render but not run — and for
the examples of what the module does not export: a program cannot call it.

### 47.7.6 Documentation Inheritance

An overriding method or member **without** a doc-comment automatically inherits the base
symbol's documentation — no copy-paste needed:

```koloq
class Shape {
    fn init() { return }

    /# Area of the shape. @returns The area in world units squared. #/
    virtual fn area() -> float64 { return 0.0 }
}

class Triangle extends Shape {
    fn init() {
        super.init()
    }

    // No doc-comment → inherits Shape.area() documentation.
    override fn area() -> float64 { return 3.0 }
}
```

To inherit **and** add detail, use `@inheritdoc`; the base docs are inserted where the tag
appears and your prose extends them:

```koloq
class Square extends Shape {
    var side : float64 = 2.0

    fn init() {
        super.init()
    }

    /#
    @inheritdoc

    For a square this is `side * side`.
    #/
    override fn area() -> float64 { return side * side }
}
```

Writing a doc-comment **without** `@inheritdoc` fully replaces the inherited documentation.

---

See also [§2.5 Comments](02-program-structure.md#25-comments),
[Annotations](46-annotations.md), [Appendix A — Grammar](appendix-a-grammar.md),
and [Appendix F — koloq-doc Tooling](appendix-f-koloq-doc.md).
