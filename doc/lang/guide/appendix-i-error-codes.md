# Appendix I — Compiler Diagnostic Codes

Every error and warning `kqc` reports carries a code. The code names the rule that was
broken; the message says what the compiler found in your source. A diagnostic reads:

```text
example.kq:4:21: error[KQC-E204]: Identifier 'y' is not defined
```

— the file, the line and column, the kind (`error` or `warning`), the code, the message.
A line `help:` may follow: the form to write instead, or the name nearest a misspelt one
(`` help: did you mean `count`? ``). An error stops the build; a warning does not. The same codes are shown by the language
server ([Appendix H](appendix-h-koloq-lsp.md)) in the editor.

Codes are grouped by hundreds: `E0xx` the characters of the source, `E1xx` its syntax,
`E2xx` the meaning of the program (names, types, calls, classes, actors), `E3xx` modules
and libraries, `E900` a construct the compiler does not support yet, `E901` a source that
is not UTF-8 text; `W` codes are warnings. `KQC-E112`, `KQC-E213`, `KQC-E278` and
`KQC-E279` are retired: they are never reported, and no other error will take them.

Each entry gives the meaning of the code, the messages it comes with (a quoted name
stands for the name in your source), an example that produces it and how to fix it.
The assembler's codes (`KQA-…`) are in the [assembler guide](../../asm/guide/appendix-d-error-codes.md).

Contents:

- [I.1 Lexical errors (KQC-E001–E009)](#i1-lexical-errors-kqc-e001e009)
- [I.2 Syntax errors (KQC-E100–E114)](#i2-syntax-errors-kqc-e100e114)
- [I.3 Names and definitions (KQC-E201–E206)](#i3-names-and-definitions-kqc-e201e206)
- [I.4 Constant expressions (KQC-E210–E216)](#i4-constant-expressions-kqc-e210e216)
- [I.5 Declarations, types and conversions (KQC-E220–E236)](#i5-declarations-types-and-conversions-kqc-e220e236)
- [I.6 Statements and moves (KQC-E240–E251)](#i6-statements-and-moves-kqc-e240e251)
- [I.7 Calls and pointers (KQC-E260–E269)](#i7-calls-and-pointers-kqc-e260e269)
- [I.8 Classes (KQC-E270–E277)](#i8-classes-kqc-e270e277)
- [I.9 Loops, exceptions and patterns (KQC-E280–E291)](#i9-loops-exceptions-and-patterns-kqc-e280e291)
- [I.10 Actors (KQC-E293–E299)](#i10-actors-kqc-e293e299)
- [I.11 Modules, libraries, interfaces and other rules (KQC-E301–E379)](#i11-modules-libraries-interfaces-and-other-rules-kqc-e301e379)
- [I.12 Unsupported constructs (KQC-E900)](#i12-unsupported-constructs-kqc-e900)
- [I.13 Warnings (KQC-W001–W100)](#i13-warnings-kqc-w001w100)

---

## I.1 Lexical errors (KQC-E001–E009)

The characters of the source: comments, strings, characters and numbers.

| Code | Meaning |
|---|---|
| [KQC-E001](#kqc-e001--unexpected-character) | Unexpected character |
| [KQC-E002](#kqc-e002--unterminated-comment) | Unterminated comment |
| [KQC-E003](#kqc-e003--unterminated-doc-comment) | Unterminated doc-comment |
| [KQC-E004](#kqc-e004--stray-doc-comment-end) | Stray doc-comment end |
| [KQC-E005](#kqc-e005--unterminated-string-literal) | Unterminated string literal |
| [KQC-E006](#kqc-e006--unknown-escape-sequence) | Unknown escape sequence |
| [KQC-E007](#kqc-e007--bad-character-literal) | Bad character literal |
| [KQC-E008](#kqc-e008--bad-unicode-escape) | Bad unicode escape |
| [KQC-E009](#kqc-e009--malformed-number) | Malformed number |

### KQC-E001 — Unexpected character

The source contains a character that cannot start any token of the language (for example `$` or a backquote outside a string or comment).

**Messages**
- `unexpected character 'c'`

**Example**
```koloq no-check
program example
import io
fn main() {
    var x : int32 = 1 $ 2
}
```
```text
example.kq:4:23: error[KQC-E001]: unexpected character `$`
```

**Fix.** Remove the character or replace it with the intended operator: `var x : int32 = 1 + 2`.

### KQC-E002 — Unterminated comment

A block comment opened with `/*` is never closed by `*/` before the end of the file.

**Messages**
- `unterminated comment: '*/' expected before the end of the file`

**Example**
```koloq no-check
program example
import io
/* comment
fn main() {
}
```
```text
example.kq:3:1: error[KQC-E002]: unterminated comment: `*/` expected before the end of the file
```

**Fix.** Close the comment: `/* comment */`.

### KQC-E003 — Unterminated doc-comment

A doc-comment opened with `/#` is never closed by `#/` before the end of the file.

**Messages**
- `unterminated doc-comment: '#/' expected before the end of the file`

**Example**
```koloq no-check
program example
import io
/# doc
fn main() {
}
```
```text
example.kq:3:1: error[KQC-E003]: unterminated doc-comment: `#/` expected before the end of the file
```

**Fix.** Close the doc-comment: `/# doc #/`.

### KQC-E004 — Stray doc-comment end

Inside a block comment, a `#/` appears with no matching `/#` opened in that comment.

**Messages**
- `'#/' without an opening '/#' inside this comment`

**Example**
```koloq no-check
program example
import io
/* note #/ here */
fn main() {
}
```
```text
example.kq:3:9: error[KQC-E004]: `#/` without an opening `/#` inside this comment
```

**Fix.** Remove the stray `#/`, or open the nested doc-comment it closes: `/* note /# inner #/ here */`.

### KQC-E005 — Unterminated string literal

A string literal (plain or raw `r"..."`) has no closing `"` before the end of the file.

**Messages**
- `unterminated string literal: '"' expected before the end of the file`

**Example**
```koloq no-check
program example
import io
fn main() {
    io.println("hello)
}
```
```text
example.kq:4:16: error[KQC-E005]: unterminated string literal: `"` expected before the end of the file
```

**Fix.** Add the closing quote: `io.println("hello")`. The error is reported at the opening quote of the string left open; other errors (such as a missing `)`) usually follow and disappear with the fix.

### KQC-E006 — Unknown escape sequence

A backslash in a string or character literal is followed by a character that is not a known escape.

**Messages**
- `unknown escape sequence '\c'`
- `` invalid escape `\x`: two hexadecimal digits must follow it (`\x1b`) ``
- `` escape `\x` above `\x7f`: write the character, or `\u0x...` for its code point `` -- a string holds text, not bytes
- `` escape `\x` above `\x7f`: write the character, or `\u0x...` for its code point `` — `\x` writes one ASCII character.
- `` invalid escape `\x`: two hexadecimal digits must follow it (`\x1b`) ``

**Example**
```koloq no-check
program example
import io
fn main() {
    io.println("a\q")
}
```
```text
example.kq:4:19: error[KQC-E006]: unknown escape sequence `\q`
```

**Fix.** Use a supported escape -- `\n`, `\r`, `\t`, `\\`, `\'`, `\"`, `\0`, `\a`, `\b`, `\e`, `\f`, `\v`, `\xHH`, `\u<number>` ([7.4](07-literals.md#74-character-literals)) --, or write `\\` for a literal backslash: `io.println("a\\q")`.

### KQC-E007 — Bad character literal

A character literal between single quotes holds no character, more than one, or its closing `'` is missing.

**Messages**
- `character literal not terminated: ''' expected`
- `empty character literal: a character literal holds one character` — `''`; the null character is `'\0'`.

**Example**
```koloq no-check
program example
import io
fn main() {
    var c : char = 'ab'
}
```
```text
example.kq:4:22: error[KQC-E007]: character literal not terminated: `'` expected
```

**Fix.** Put a single character between the quotes, or use a string for several: `var c : char = 'a'` or `var s : string = "ab"`.

### KQC-E008 — Bad unicode escape

A `\u` escape in a string or a character literal is not followed by a valid code point: the number is not an integer, is out of the Unicode range (above `0x10FFFF`), is a surrogate (`0xD800`–`0xDFFF`), or is missing.

**Messages**
- `invalid unicode escape: the code point must be an integer`
- `invalid unicode code 'n' in a character literal` (`in a string literal` for a string)

**Example**
```koloq no-check
program example
import io
fn main() {
    var c : char = '\u55296'
}
```
```text
example.kq:4:28: error[KQC-E008]: invalid unicode code `55296` in a character literal
```

**Fix.** Write a valid code point as a whole decimal number: `var c : char = '\u233'` (é).

### KQC-E009 — Malformed number

A number is written wrong: a prefix `0x`, `0o` or `0b` without any digit of that base, a `_`
that is not between two digits, or an exponent without digits (spec 1.4).

**Messages**
- `no digit after 'prefix'`
- `` a `_` in a number goes between two digits `` — `1__0`, `0x_FF`, `1_`, `1_.5`; reported once a number.
- `` no digit in the exponent of `1e+` `` — an `e` and its sign with no digit after them.

**Example**
```koloq no-check
program example
import io
fn main() {
    var x : int32 = 0x
}
```
```text
example.kq:4:23: error[KQC-E009]: no digit after `0x`
```

**Fix.** Add the digits: `var x : int32 = 0x1F`.

---

## I.2 Syntax errors (KQC-E100–E114)

The structure of the source: what the parser expected and did not find.

| Code | Meaning |
|---|---|
| [KQC-E100](#kqc-e100--unexpected-token) | Unexpected token |
| [KQC-E101](#kqc-e101--expected-token) | Expected token |
| [KQC-E102](#kqc-e102--reserved-keyword-used-as-a-name) | Reserved keyword used as a name |
| [KQC-E103](#kqc-e103--expected-a-type) | Expected a type |
| [KQC-E104](#kqc-e104--misplaced-actor-modifier) | Misplaced `actor` modifier |
| [KQC-E105](#kqc-e105--misplaced-semicolon) | Misplaced semicolon |
| [KQC-E106](#kqc-e106--unclosed-class-body) | Unclosed class body |
| [KQC-E107](#kqc-e107--member-access-on-a-literal-cast-or-parenthesized-expression-not-allowed-here) | Member access on a literal, cast or parenthesized expression not allowed here |
| [KQC-E108](#kqc-e108--try-without-a-clause) | `try` without a clause |
| [KQC-E109](#kqc-e109--operator-that-cannot-be-defined) | Operator that cannot be defined |
| [KQC-E110](#kqc-e110--directive-value-is-not-a-literal) | Directive value is not a literal |
| [KQC-E111](#kqc-e111--program-or-module-name-mismatch) | Program or module name mismatch |
| [KQC-E113](#kqc-e113--pieces-of-a-partial-class-that-do-not-make-one-class) | Pieces of a `partial class` that do not make one class |
| [KQC-E114](#kqc-e114--type-parameter-written-again) | Type parameter written again |

### KQC-E100 — Unexpected token

The parser found a token that cannot start what is expected at this place: a top-level declaration, a class member, or the end of the expression inside a format tag `{...}`.

**Messages**
- `unexpected 'token' at the top level of the file`
- `unexpected identifier 'x': a member starts with 'var', 'val', 'fn', 'operator', 'signal' or a type declaration` — an identifier at a member's start.
- `unexpected 'token': a member starts with 'var', 'val', 'fn', 'operator' or a type declaration` — also a statement or an expression written in a class body, outside any method (`return 5`, `1 + 2`).
- `unexpected 'token' after the expression of a format tag`
- `` `!` is no operator in Koloq `` — a negation is written `not` (`not done`); `!=` compares.
- `` `let` declares nothing in Koloq `` — a declaration is written with `var` or `val`.
- `` `=>` and `~>` are not Koloq syntax: write `var x = await a.m()`, `await a.m()`, `var f = async a.m()` `` — an actor call is written with `await` or `async` (chapter 40).
- `` `handles` names a signal with its type: `handles PlayerApi.trackChanged` `` — the signal after `handles` is written with the actor interface or actor class that declares it.
- `` a signal has no `var`: it is a signature, not a method ``
- `` a signal has no body: it is a signature, received by the methods marked `handles` ``
- `a signal returns nothing: it has no result type`
- `the annotation '#native' binds no function` — a `#native` or `#extern` followed by no function declaration (spec 12.4).
- `the annotation '#flags' marks an enum, not ...` and `the annotation '#flags' marks no enum` — a `#flags` before another declaration than an enum, or before none (spec 12.4).
- `` the annotation `#flags` takes no key `` — `#flags` is written alone.
- `` unknown annotation `#name`: `#flags`, `#native`, `#extern`, `#kqc_def` or `#require` ``

**Example**
```koloq no-check
program example
import io
class Point {
    x : int32
    fn init() { return }
}
fn main() {
}
```
```text
example.kq:4:5: error[KQC-E100]: unexpected identifier `x`: a member starts with `var`, `val`, `fn`, `operator`, `signal` or a type declaration
```

**Fix.** Declare the field with `var` or `val`: `var x : int32`. At the top level, only declarations (`fn`, `var`, `val`, `const`, `class`, `struct`, `enum`, `import`, ...) are allowed; in a format string, a tag holds one expression (`"value {x}"`). An `unexpected '}' at the top level` often follows another error and disappears with it.

### KQC-E101 — Expected token

A specific token was required here (a `)`, a `>`, an identifier, `is`/`isfrom`, ...) and something else was found.

**Messages**
- `expected 'token', found 'token'`
- `expected ')' to close the parenthesis, found 'token'`
- `expected '>', found 'token'`
- `expected an identifier, found 'token'`
- `expected 'is' or 'isfrom' before the extended type, found 'token'`
- `` expected `:` after a pattern, found `=>` `` — a case of `match` is written `pattern: statement`.
- `` a branch of a match used as a value is an expression or a `throw`, not a block `` — in `val s = match (n) { 1: { ... } }`.
- `a literal alone is not a statement: call a method on it, or assign it` — a line that is only `3` or `"abc"`.
- `` expected the name of the case, found `{` `` — a case of a sum type is named: `variant<struct Circle { r : float64 }>`, not `struct { ... }`.

A form common in other languages gets a `help:` line naming the Koloq one: a parameter
without its type (`fn compute(start, end)`: `start : int32`), `match x` without
parentheses (`match (x) { ... }`), `=>` after a pattern.

**Example**
```koloq no-check
program example
import io
fn main() {
    var a : array<int32, 3 = [1, 2, 3]
}
```
```text
example.kq:4:30: error[KQC-E101]: expected `>`, found `[`
```

**Fix.** Insert the missing token: `var a : array<int32, 3> = [1, 2, 3]`. Likewise `io.println("hi" "there")` gives ``expected `)`, found a string literal``, and `extension<s : T string>` needs `is` or `isfrom` (`extension<s : T is string>`). When the expected token is missing just before the end of the file, a second `expected an identifier, found end of file` may follow.

### KQC-E102 — Reserved keyword used as a name

A reserved keyword (`match`, `class`, `self`, `init`, ...) is used where a name is declared or referenced.

**Messages**
- `'keyword' is a reserved keyword and cannot name anything`

**Example**
```koloq no-check
program example
import io
fn main() {
    var match : int32 = 1
}
```
```text
example.kq:4:9: error[KQC-E102]: `match` is a reserved keyword and cannot name anything
```

**Fix.** Choose another name: `var matches : int32 = 1`.

### KQC-E103 — Expected a type

A type was expected (after `:`, `->`, inside `<...>`, ...) and the token found cannot start one.

**Messages**
- `expected a type, found 'token'`

**Example**
```koloq no-check
program example
import io
fn main() {
    var x : 5 = 1
}
```
```text
example.kq:4:13: error[KQC-E103]: expected a type, found number `5`
```

**Fix.** Write a type: `var x : int32 = 5`.

### KQC-E104 — Misplaced `actor` modifier

`actor` is placed before something other than a class declaration; `exclusive` before
an actor class, a struct or an interface; `transient` before a `static` attribute; or a
modifier of a member is written twice, or `private` with `protected`.

**Messages**
- `'actor' can only modify a class declaration`
- `` an actor class is not `exclusive`: an actor is named by its reference, never copied ``
- `` a struct is not `exclusive`: it is a value, copied by assignment ``
- `` an interface is not `exclusive`: a class that implements it is ``
- `` a `static` attribute is not `transient`: only a field of an instance is left out of a copy ``
- `` `<modifier>` is written twice ``
- `` a member is `private` or `protected`, not both ``

**Example**
```koloq no-check
program example
import io
actor fn worker() {
}
fn main() {
}
```
```text
example.kq:3:7: error[KQC-E104]: `actor` can only modify a class declaration
```

**Fix.** Use `actor` only on a class: `actor class Worker { fn init() { return } }`, or remove it. Declare `exclusive` the class that holds the resource, not the struct, the actor or the interface; drop `transient` from a `static` attribute.

### KQC-E105 — Misplaced semicolon

A `;` only separates two statements written on the same line. A `;` at the end of a line, right before `}`, or repeated is an error.

**Messages**
- `trailing ';': a ';' only separates statements on one line`
- `';' before '}': a ';' only separates statements on one line`
- `empty statement: ';' repeated`
- `';' at the end of the file`
- `` `;` before `}`: a `;` only separates statements on one line ``
- `` empty statement: `;` repeated ``
- `` `;` at the end of the file ``

**Example**
```koloq no-check
program example
import io
fn main() {
    var x : int32 = 1;
}
```
```text
example.kq:4:22: error[KQC-E105]: trailing `;`: a `;` only separates statements on one line
```

**Fix.** Remove the `;`; keep it only between two statements on one line: `var x : int32 = 1; var y : int32 = 2`. The error is reported at the `;` itself.

### KQC-E106 — Unclosed class body

The end of the file is reached inside a class body: its closing `}` is missing.

**Messages**
- `unexpected end of file: '}' expected to close the class`

**Example**
```koloq no-check
program example
import io
class Point {
    var x : int32
    fn init() { return }
fn main() {
}
```
```text
example.kq:3:13: error[KQC-E106]: unexpected end of file: `}` expected to close the class
```

**Fix.** Close the class with `}` before the next top-level declaration.

### KQC-E107 — Member access on a literal, cast or parenthesized expression not allowed here

A `.member`, a call or an index follows a literal, a `cast<T>(...)` or a parenthesized expression in a value known when the program is compiled: a constant, a default argument value, a `match` pattern. A call is not a constant. (Everywhere else -- a condition, a branch of `?:`, an operand of `and`/`or`, a lambda body, a formatted string's tag -- such a chain is accepted, and evaluated where it is written.)

**Messages**
- `a member access or call cannot follow a literal here; assign it to a variable first`
- `a member access or call cannot follow a 'cast<T>(...)' here; assign it to a variable first`
- `a member access or call cannot follow a parenthesized expression here; assign it to a variable first`

**Example**
```koloq no-check
program example
import io
const N : int32 = "abc".len()
fn main() {
}
```
```text
example.kq:3:24: error[KQC-E107]: a member access or call cannot follow a literal here; assign it to a variable first
```

**Fix.** Write the constant's value, or compute it in a variable: `const N : int32 = 3`, or `var n = "abc".len()` in a function.

### KQC-E108 — `try` without a clause

A `try` block is followed by no `catch`, `else` or `finally` clause, or a `try` used as a
value (spec 9.3 rule 8) has no `catch`, or has an `else` or a `finally`.

**Messages**
- `'try' needs at least one 'catch', 'else' or 'finally' clause`
- ``a `try` used as a value takes one `catch` clause at least``
- ``a `try` used as a value takes `catch` clauses only: write the statement form for `else` or `finally` ``

**Example**
```koloq no-check
program example
import io
fn main() {
    try {
        io.println("hi")
    }
}
```
```text
example.kq:4:5: error[KQC-E108]: `try` needs at least one `catch`, `else` or `finally` clause
```

**Fix.** Add a clause, or remove the `try`: `try { ... } finally { io.println("done") }`.

### KQC-E109 — Operator that cannot be defined

An `operator` declaration names a symbol that cannot be overloaded.

**Messages**
- `'token' is not an operator that can be defined: + - * / /: % == != < <= > >= & | ^ << >> ~ [] []= string`

**Example**
```koloq no-check
program example
import io
class A {
    fn init() { return }
    operator in (other: A) -> bool {
        return true
    }
}
fn main() {
}
```
```text
example.kq:5:14: error[KQC-E109]: `in` is not an operator that can be defined: + - * / /: % == != < <= > >= & | ^ << >> ~ [] []= string
```

**Fix.** Overload one of the listed operators (`operator + (other: A) -> A`), or use an ordinary method.

### KQC-E110 — Directive value is not a literal

The value given to an argument of an annotation (`#native(...)`, `#extern(...)`, ...) is not a literal.

**Messages**
- `a directive argument's value must be a literal, found 'token'`

**Example**
```koloq no-check
program example
import io
#extern(function=abs, key="__koloq_math_abs")
fn abs(a: float64) -> float64
fn main() {
}
```
```text
example.kq:3:18: error[KQC-E110]: a directive argument's value must be a literal, found identifier `abs`
```

**Fix.** Quote the value: `#extern(function="abs", key="__koloq_math_abs")`.

### KQC-E111 — Program or module name mismatch

The files compiled together as one unit (several files, or a directory) declare different program names, or different module names.

**Messages**
- `this file declares program 'name', another part declares 'name'`
- `this file declares module 'name', another part declares 'name'`

**Example**
```koloq no-check
// main.kq
program example
import io
fn main() {
    helper()
}

// helper.kq
program sample
import io
fn helper() {
    io.println("hi")
}
```
```text
helper.kq:1:1: error[KQC-E111]: this file declares program `sample`, another part declares `example`
```

**Fix.** Use the same `program` (or `module`) name in every file of the unit: `program example` in both files.

### KQC-E113 — Pieces of a `partial class` that do not make one class

A class written in pieces (`partial class`, guide 31.9) has pieces that do not fit together.

**Messages**
- ``class 'Name' is written in pieces (`partial class`): every piece is `partial` ``
- ``class 'Name' is already declared without `partial`: every piece is `partial` ``
- ``only one piece of class 'Name' carries `export` or `extends` ``
- ``class 'Name' is an actor class in one piece and a class in another: every piece of an actor class is `partial actor class` ``
- `the pieces of class 'Name' have the same type parameters: <T> here too`
- `` `export required` is written on the first piece of class 'Name' ``
- `an exported generic class is written in one piece: class 'Name'`

**Example**
```koloq no-check
program example

class Base {
    fn init() { return }
}

partial class Shape extends Base {
    fn init() { super.init() }
}

partial class Shape extends Base {
    var name : string = ""
}
```
```text
example.kq:11:9: error[KQC-E113]: only one piece of class 'Shape' carries `export` or `extends`
```

**Fix.** Write the header on one piece only: `partial class Shape { ... }` for the second.
An actor class is `partial actor class` on every piece.

### KQC-E114 — Type parameter written again

A type parameter written again in the list adds a constraint to it (`<T isfrom Hashable, T
isfrom Equatable<T>>`, spec 2.3 rule 3): its entries are written one after the other, and an
entry written again has a constraint.

**Messages**
- `the constraints of type parameter 'T' are written one after the other: 'T' is repeated after another parameter`
- `type parameter 'T' is repeated without a constraint`

**Example**
```koloq no-check
program example

interface A {
    fn a() -> int32
}

interface B {
    fn b() -> int32
}

fn f<T isfrom A, U, T isfrom B>(t : T, u : U) {
}
```
```text
example.kq:11:21: error[KQC-E114]: the constraints of type parameter 'T' are written one after the other: 'T' is repeated after another parameter
```

**Fix.** `fn f<T isfrom A, T isfrom B, U>(t : T, u : U)`.

---

## I.3 Names and definitions (KQC-E201–E206)

| Code | Meaning |
|---|---|
| [KQC-E201](#kqc-e201--already-defined) | Already defined |
| [KQC-E202](#kqc-e202--function-name-already-used) | Function name already used |
| [KQC-E203](#kqc-e203--parent-is-not-a-class) | Parent is not a class |
| [KQC-E204](#kqc-e204--name-is-not-defined) | Name is not defined |
| [KQC-E205](#kqc-e205--module-used-but-not-imported) | Module used but not imported |
| [KQC-E206](#kqc-e206--struct-or-enum-keyword-missing) | `struct` or `enum` keyword missing |

### KQC-E201 — Already defined

A name is declared twice in the same scope: two functions with the same signature, two parameters of one function, two declarations (variable, struct, class, ...) with the same name, or two enum members with the same value.

**Messages**
- `Identifier 'name' is already defined`
- `Duplicate function declaration for 'name'.`
- `Duplicate parameter name: name`
- `Enum value n already defined`
- `Enum value 1 already defined` — two names of an enum given the same value.

**Example**
```koloq no-check
program example
import io
fn main() {
    var count : int32 = 1
    var count : int32 = 2
}
```
```text
example.kq:5:9: error[KQC-E201]: Identifier 'count' is already defined
```

**Fix.** Rename one of the two, or assign instead of redeclaring: `count = 2`. Two functions may share a name only with different parameter types (`fn add(a : int32, b : int32)` and `fn add(a : int64, b : int64)`); enum members need distinct values (`enum Color { Red = 1, Green = 2, Blue = 3 }`).

### KQC-E202 — Function name already used

A function is declared with a name that already names something else in the same scope (a struct, a class, a variable, ...).

**Messages**
- `Identifier 'name' is already defined`

**Example**
```koloq no-check
program example
import io
struct total {
    x : int32
}
fn total() -> int32 {
    return 0
}
fn main() {
}
```
```text
example.kq:6:1: error[KQC-E202]: Identifier 'total' is already defined
```

**Fix.** Give the function or the other declaration a different name, e.g. `struct Total { x : int32 }`.

### KQC-E203 — Parent is not a class

A class names, after `extends`, something that exists but is not a class (a struct, an enum, a typedef, a variable...). Only a class can be extended. A name that does not exist at all is reported as KQC-E204.

A library's class whose parent the library on the path does not declare (the library was
compiled against another version of the parent's library) is reported with the same code,
the parent and the library named.

**Messages**
- `Parent 'name' is not a class`
- `Parent 'basea.Base' of 'extb.Derived' is not found: the library of 'basea' on the library path does not declare it -- give the 'basea' that 'extb' was compiled against (`-l`), or rebuild 'extb'`

**Example**
```koloq no-check
program example

struct Animal { x : int32 }

class Dog extends Animal {
    fn init() {}
}

fn main() {
}
```
```text
example.kq:5:19: error[KQC-E203]: Parent 'Animal' is not a class
```

**Fix.** Extend a class, and call its constructor from your own:
```koloq
class Animal {
    fn init() {}
}

class Dog extends Animal {
    fn init() {
        super.init()
    }
}
```

### KQC-E204 — Name is not defined

A name is used that nothing in scope declares: a variable, a function, a field, a method, an extension method, a type, or the `main` function of a program.

**Messages**
- `Identifier 'name' is not defined` — an unknown variable, type, parent class, or a field a struct, a class or a primitive value does not have (`p.z`).
- `Unknown identifier` / `Unknown identifier: name` — a call to a function or method that does not exist (`undefined_fn(3)`, `self.increment()`, `c.bump()`).
- `Module 'module' has no member 'name'` — the module is imported, the function or value is not one of its (`math.square_root(2.0)`: no function of that name -- `math.sqrt(x)` is the qualified form of the method `x.sqrt()`, spec 7.7; `fs.temp.nothing_here(...)` names the nested module, `fs.temp`).
  When a method of that name exists and the first argument is a name, the help gives its call: `sort.sort(a)` -> ``help: the method of the value: `a.sort()` `` (the module `sort` has `sort_in_place`, the array the method `sort`).
- `Class 'Class' has no method 'name'` — a call through the class, `Class.name(...)` or `module.Class.name(...)`, to a method neither the class nor its bases declare (`fs.temp.TempDir.create(...)`: the function is `fs.temp.create_dir`).
- `Undefined variable 'name'` — a target of a tuple assignment `(a, b) = ...` that is not declared.
- `Unknown field named name` — a struct literal gives a field the struct does not have.
- `Struct 'name' is not defined` / `Enum 'name' is not defined` — `struct X` or `enum X` names something that is not a struct or an enum.
- `Loop variable 'name' is not declared: declare it before the loop, or write `for var name in ...`` — `for i in ...` with no variable `i` in scope.
- `Program must contain a 'main' function` — a `program` without `fn main()`.
- `No extension 'name' found for 'type'` — a method is called on a value whose type has no method or extension of that name.
- `Extension does not apply to type 'type'` — the method comes from an extension written with `is T`, which matches `T` exactly; the value has a type made from `T` (a typedef, for instance).
- ``` `type.name(...)` names a method the language gives type: the value given first is of other ``` — a qualified call `string.upper(n)` (spec 7.7 rule 7) whose first argument is not of the type it names.
- `Module 'module' gives no extension method 'name' to type` / `The language gives no extension method 'name' to type` — a qualified call names a module, or a type, that gives the value's type no such method.
- ``` `type.name(...)` calls a method the language gives type: the value it is called on is given first, `type.name(x)` ``` — a qualified call without the value.
- ``the value `module.name(...)` is called on cannot be given a variable here: assign it to one first`` — the value of a qualified call is a literal or an operation, written where it could not be evaluated once before the statement (a `while` condition, a right operand of `and` or `or`, a branch of `?:`, a lambda).
- `The type of this extension is not defined` — the type after `is`/`isfrom` in an extension header does not resolve.
- `Unknown kqc_def type 'role': exception_root or actor_root` / `The class 'name' this directive names is not defined` — a `#kqc_def` annotation with an unknown `type`, or whose `key` does not name a class of the unit.
- `A module has no 'main' function` — a `module` declares the entry function; only a `program` has one.
- `The annotation '#native' has no key 'name'`
- `The annotation '#native' needs the key 'function'`

**Example**
```koloq no-check
program example
import io

fn main() {
    io.println(count)
}
```
```text
example.kq:5:16: error[KQC-E204]: Identifier 'count' is not defined
```

When a declared name is close to the one written -- a variable, a field, a member of a
module, a method of the value's type --, a `help:` line names it:
```text
example.kq:6:8: error[KQC-E204]: Unknown identifier: remove_at
   help: did you mean `remove`?
```

**Fix.** Declare the name before using it, or correct its spelling. For a loop, either declare the variable before the loop or let the loop declare it:
```koloq
fn main() {
    var count : int32 = 3
    io.println("{count}")
    for var i in 0..3 {
        io.println("{i}")
    }
}
```
For `Extension does not apply to type`, write the extension with `isfrom T`, which also matches typedefs and other types derived from `T`.

### KQC-E205 — Module used but not imported

A module is reachable because another imported module depends on it, but the unit itself does not import it. Every module a unit uses by name must be imported by that unit.

**Messages**
- `Module 'name' is used but not imported`

**Example**
```koloq no-check
program example
import fs

fn main() {
    io.println("hello")
}
```
```text
example.kq:5:8: error[KQC-E205]: Module 'io' is used but not imported
```

**Fix.** Add the missing import:
```koloq
import fs
import io
```

### KQC-E206 — `struct` or `enum` keyword missing

A struct or an enum type is named alone in a type position. In a type, a struct is written `struct Name` and an enum `enum Name` (a typedef can give it a plain name).

**Messages**
- `struct qualifier missing: a struct is named with its keyword in a type, write 'struct <Name>'`
- `enum qualifier missing: an enum is named with its keyword in a type, write 'enum <Name>'`

**Example**
```koloq no-check
program example

enum Color { RED, GREEN }

fn main() {
    var c : Color = Color.RED
}
```
```text
example.kq:6:13: error[KQC-E206]: enum qualifier missing: an enum is named with its keyword in a type, write 'enum Color'
```

**Fix.** Add the keyword: `var c : enum Color = Color.RED`, `var p : struct Point = {x: 1, y: 2}`.

---

## I.4 Constant expressions (KQC-E210–E216)

| Code | Meaning |
|---|---|
| [KQC-E210](#kqc-e210--invalid-operand-types) | Invalid operand types |
| [KQC-E211](#kqc-e211--division-by-zero) | Division by zero |
| [KQC-E212](#kqc-e212--invalid-expression) | Invalid expression |
| [KQC-E214](#kqc-e214--not-a-constant) | Not a constant |
| [KQC-E215](#kqc-e215--integer-constant-overflow) | Integer constant overflow |
| [KQC-E216](#kqc-e216--negative-shift-count) | Negative shift count |

### KQC-E210 — Invalid operand types

An operator is applied to values whose types it does not accept: arithmetic on a string, `and`/`or` on a number, `in` on a value that cannot hold the operand, and so on. Also raised when a formatted-string placeholder holds a value that has no text of its own.

**Messages**
- `Invalid types for arithmetic operation` (`+`, `-`, `*`, `/`), `Invalid types for floordiv operation` (`/:`), `Invalid types for modulo operation` (`%`)
- `Invalid types for bitwise operation`, `Invalid types for shift-left operation`, `Invalid types for shift-right operation`
- `Invalid types for comparison operation`
- `` 'Box' declares no operator `==` for this operand: two objects compare by an operator `==` their class declares, and a reference with `nil` `` -- two objects, or two references of an interface, without an `operator ==` (spec 8.9 rule 5)
- `` `T` is a type parameter: a value of it has the operators its constraints declare, and none of them declares `+` for this operand `` — a body checked on its template (spec 15.9 rule 4)
- `Invalid types for 'and' operation`, `Invalid types for 'or' operation`
- `Invalid operand type for '-'`, `Invalid operand type for 'not'` — unary operators
- `Invalid type for 'in' operation` — e.g. looking for an integer in a string, or a string in an `array<int32>`
- `Invalid type for 'in' operation: a range holds integers` — `x in a..b` with an `x` that is no integer.
- `Invalid type for 'in' operation: what is looked for in a map is one of its keys` — `k in m` with a `k` of another type than the keys.
- `Invalid type for 'is' operation` — e.g. a tuple literal as the left operand of `is`
- `A value of this type cannot be written in a formatted string: write its elements or its fields` — `"{a}"` where `a` is an array, a map, a tuple, a struct, an instance or a function
- `` A value of 'T' has the text its constraints give, and they give none: constrain it `<T isfrom root.Printable>` to write it `` — `"{x}"` or `cast<string>(x)` of a value of a type parameter that is neither `isfrom Printable` nor constrained by `is`, in any generic body, where the generic is written (spec 15.9 rule 8)
- `Invalid format specifier 'q' (appendix D)` — a specifier the format tags do not have ([Appendix D](appendix-d-format-specifiers.md)).
- `Format specifier 'x' does not apply to a value of type 'string' (appendix D)`
- `Invalid type for 'in' operation: in an array of variants, what is looked for is a variant of its type or a value of one of its member types, not converted` — `k in xs`, `k` an `int8` and `xs` an `array<variant<int32, string>>`: give `k` the member's type first (`cast<int32>(k) in xs`).
- `` The branches of `?:` have no common type: give them the same type `` — two numbers of types that have no common type, as `int32` and `uint64`.
- `The right of a type test is a type, not a value` — `n is m` where `m` is a variable.

**Example**
```koloq no-check
program example

fn main() {
    var n : int32 = 3 + "x"
}
```
```text
example.kq:4:25: error[KQC-E210]: Invalid types for arithmetic operation
```

**Fix.** Give the operator operands of compatible types, converting with `cast` when needed: `var n : int32 = 3 + cast<int32>("4")`. In a formatted string, write the elements or fields (`"{p.x}, {p.y}"`, `"{items.len()}"`).

### KQC-E211 — Division by zero

The divisor of `/`, `/:` or `%` is a constant zero, so the operation can never succeed.

**Messages**
- `Division by zero is not allowed`

**Example**
```koloq no-check
program example

fn main() {
    var n : int32 = 10 / 0
}
```
```text
example.kq:4:26: error[KQC-E211]: Division by zero is not allowed
```

**Fix.** Use a non-zero divisor, or test the divisor before dividing when it is computed.

### KQC-E212 — Invalid expression

An expression is used where it cannot stand: a condition that is not a boolean, a `throw` of a value that is not an exception, a `for` over a value that cannot be iterated, `break`/`continue` outside a loop, or an integer literal too large to be read.

**Messages**
- ``The condition of `?:` must be a bool`` — the condition of a ternary is an integer, a tuple or anything else that is not a `bool`.
- `Invalid expression` — the condition of `if`/`while` is not a `bool`; `throw` is given a value that is not an exception instance; `for ... in` is given a value that is not iterable (a number, for example); an index is missing (`a[]`).
- `Invalid integer value` — an integer literal larger than 18446744073709551615.
- `` `self` is only in a method of a class `` / `` `super` is only in a method of a class ``
- ``A for walks a range, an array, a string, a map or an iterator; this object's class does not hold Iterable<T>: declare it, with `fn iter() -> iterator<T>` ``
- `Invalid usage of break` / `Invalid usage of continue` — the statement is not inside a `while` or `for` loop of the current function.
- `` A name before `{ ... }` is a case of a typedef (`Shape.Circle { r: 1.0 }`) `` — a literal written after a name that is no case of a sum type.
- `` A value alone is no statement: assign it, or discard it with `_ =` `` — a line that is only an expression, as `a + 1`.
- `No member of an expression that is not a name here: give the value a name first` — `new Box(3).get()`: `new` takes the whole expression (spec 2.6).
- `The guard of a branch is a boolean` — the condition after `if` in a branch of a `match`.

**Example**
```koloq no-check
program example
import io

fn main() {
    var n : int32 = 3
    if (n) {
        io.println("yes")
    }
}
```
```text
example.kq:6:8: error[KQC-E212]: Invalid expression
```

**Fix.** Write an explicit boolean condition: `if (n != 0) { ... }`. Throw an instance of an exception class, iterate over a range, array, map, string or iterator, and keep `break`/`continue` inside a loop.

### KQC-E214 — Not a constant

A `const` (or another place that requires a compile-time value) is given an expression whose value is only known when the program runs: a function call, a variable, a parameter, a lambda, `new`, an address, `spawn`, a message send...

**Messages**
- `Expression is not a constant`
- `Formatted string expression must be constant` — a formatted string assigned to a `const` contains a placeholder with no compile-time value.

**Example**
```koloq no-check
program example

fn compute() -> int32 {
    return 4
}

const LIMIT : int32 = compute()

fn main() {
}
```
```text
example.kq:7:23: error[KQC-E214]: Expression is not a constant
```

**Fix.** Build the constant from literals and other constants only, or use `val` (an immutable value computed at run time):
```koloq
fn compute() -> int32 {
    return 4
}

val LIMIT : int32 = compute()
```

### KQC-E215 — Integer constant overflow

An operation between integer constants, computed at compile time, gives a result outside the 64-bit range.

**Messages**
- `Integer constant overflow: the value does not fit 64 bits`

**Example**
```koloq no-check
program example

const BIG : int64 = 9223372036854775807 * 4

fn main() {
}
```
```text
example.kq:3:43: error[KQC-E215]: Integer constant overflow: the value does not fit 64 bits
```

**Fix.** Keep the computed value within the 64-bit range (`int64` or `uint64`), for example `2305843009213693951 * 4`.

### KQC-E216 — Negative shift count

The right operand of `<<` or `>>` is a negative constant.

**Messages**
- `Negative shift count`

**Example**
```koloq no-check
program example

const BAD : int32 = 1 << -2

fn main() {
}
```
```text
example.kq:3:26: error[KQC-E216]: Negative shift count
```

**Fix.** Shift by a positive count, or use the other shift direction: `1 << 2`.

---

## I.5 Declarations, types and conversions (KQC-E220–E236)

| Code | Meaning |
|---|---|
| [KQC-E220](#kqc-e220--constant-value-missing) | Constant value missing |
| [KQC-E221](#kqc-e221--constant-value-does-not-match-its-type) | Constant value does not match its type |
| [KQC-E222](#kqc-e222--invalid-constant-type) | Invalid constant type |
| [KQC-E223](#kqc-e223--export-outside-a-module) | Export outside a module |
| [KQC-E224](#kqc-e224--constant-does-not-fit-the-type) | Constant does not fit the type |
| [KQC-E225](#kqc-e225--variable-type-cannot-be-determined) | Variable type cannot be determined |
| [KQC-E226](#kqc-e226--variable-value-does-not-match-its-type) | Variable value does not match its type |
| [KQC-E227](#kqc-e227--cycle-between-declarations) | Cycle between declarations |
| [KQC-E228](#kqc-e228--invalid-variant-type) | Invalid variant type |
| [KQC-E229](#kqc-e229--variable-used-before-its-declaration) | Variable used before its declaration |
| [KQC-E230](#kqc-e230--invalid-cast) | Invalid cast |
| [KQC-E231](#kqc-e231--invalid-index-or-slice) | Invalid index or slice |
| [KQC-E232](#kqc-e232--invalid-map-key-type) | Invalid map key type |
| [KQC-E233](#kqc-e233--whole-module-array-used-as-a-value) | Whole module array used as a value |
| [KQC-E234](#kqc-e234--val-without-a-value) | `val` without a value |
| [KQC-E235](#kqc-e235--val-attribute-not-given-a-value-by-a-constructor) | `val` attribute not given a value by a constructor |
| [KQC-E236](#kqc-e236--string-constant-too-long) | String constant too long |

### KQC-E220 — Constant value missing

A `const` is declared without a value. A constant must be given its value where it is declared.

**Messages**
- `Constant value is missing`

**Example**
```koloq no-check
program example

const LIMIT : int32

fn main() {
}
```
```text
example.kq:3:7: error[KQC-E220]: Constant value is missing
```

**Fix.** Give it a value: `const LIMIT : int32 = 10`. For a value set later, use `var`.

### KQC-E221 — Constant value does not match its type

The value given to a constant, an enum member or a sized array does not match the declared type.

**Messages**
- `Expression type does not match declared const type` — e.g. a string for an `int32` constant, or an integer that does not fit the constant's type.
- `Invalid enum value: an integer is expected` — an enum member is given a value that is not an integer constant.
- `Cannot assign empty list [] to fixed-size array` — `[]` given to an `array<T, N>` with `N > 0`.
- `List size does not match array size` — a list literal with more values than the array's size.
- `An enum value cannot name another value of its enum: 'A'` — `enum E { A = 1, B = A }`: each value is a constant number.

**Example**
```koloq no-check
program example

const LIMIT : int32 = "ten"

fn main() {
}
```
```text
example.kq:3:7: error[KQC-E221]: Expression type does not match declared const type
```

**Fix.** Give a value of the declared type: `const LIMIT : int32 = 10`, `enum Level { LOW = 1, HIGH }`, `var a : array<int32, 3> = [1, 2, 3]`.

### KQC-E222 — Invalid constant type

A constant can only hold a primitive value (a number, a `bool`, a `char`, a `string`) or a tuple of them, whose items may also be lists of them (`const PAIR = ([1, 2], "x")`, read as `PAIR[0][1]` or `PAIR[0][0:1]`). Arrays, maps, structs and instances cannot be constants; neither can `[]`, which has no element type to infer.

**Messages**
- `Invalid const type`

**Example**
```koloq no-check
program example

const NAMES : array<string, 2> = ["a", "b"]

fn main() {
}
```
```text
example.kq:3:7: error[KQC-E222]: Invalid const type
```

**Fix.** Use `val` for an immutable container:
```koloq
val NAMES : array<string, 2> = ["a", "b"]
```

### KQC-E223 — Export outside a module

`export` makes a declaration visible to the units that import a module. A `program` is not imported by anything, so its declarations cannot be exported.

**Messages**
- `A const cannot be exported outside a module`
- `A var cannot be exported outside a module`
- `A typedef cannot be exported outside a module`
- `An enum cannot be exported outside a module`

**Example**
```koloq no-check
program example

export const LIMIT : int32 = 10

fn main() {
}
```
```text
example.kq:3:14: error[KQC-E223]: A const cannot be exported outside a module
```

**Fix.** Remove `export` in a program (`const LIMIT : int32 = 10`), or move the declaration to a `module` unit.

### KQC-E224 — Constant does not fit the type

An integer value known at compile time — a literal, a folded expression, the value of a `const` — is stored in an integer type that does not hold it (`var n : int64 = 18446744073709551615`, `var s : int8 = 300`, `const S : uint8 = 256`). A hexadecimal, octal or binary literal is a value like a decimal one: `0xFF` is 255, which an `int8` does not hold (write `cast<int8>(0xFF)` for the bit pattern).

**Messages**
- `Constant value 'value' does not fit in 'type'`
- `Enum value 5000000000 does not fit an int32: an enum is stored on 32 bits`
- `No bit is left for 'X': the member before it holds bit 31, the last of a #flags enum's 32 bits` — a member of a `#flags` enum given no value after bit 31 or after a negative member

**Example**
```koloq no-check
program example

fn main() {
    var n : uint8 = 255 + 1
}
```
```text
example.kq:4:27: error[KQC-E224]: Constant value 256 does not fit in uint8
```

**Fix.** Use a wider type (`var n : uint16 = 255 + 1`) or a value within the range of the type.

### KQC-E225 — Variable type cannot be determined

The compiler cannot give the variable a usable type: it has neither a type nor a value, its value gives nothing to infer from, or its zero value would leave a nested container unallocated.

**Messages**
- `Variable type is not defined` — `var x` with no type and no value, or `var items = []` (an empty list has no element type).
- `A function with several definitions gives no type to infer: declare the type of the variable` — `var f = add` where `add` is overloaded (or generic).
- `'name' holds a nested array or map that its zero value does not allocate: initialise it explicitly` — a variable declared without a value whose type holds an array or a map inside a struct field, a tuple element or an array element.

**Example**
```koloq no-check
program example

struct Buffer {
    size : int32,
    data : array<uint8, 0>
}

fn main() {
    var b : struct Buffer
}
```
```text
example.kq:9:9: error[KQC-E225]: 'b' holds a nested array or map that its zero value does not allocate: initialise it explicitly
```

**Fix.** Initialise the variable explicitly, including its nested containers:
```koloq
struct Buffer {
    size : int32,
    data : array<uint8, 0>
}

var b : struct Buffer = {size: 0, data: []}
```
Otherwise declare the type (`var items : array<int32, 0> = []`, `var f : fn(int32, int32) -> int32 = add`).

### KQC-E226 — Variable value does not match its type

The value given to a module-level variable or a class field does not match its declared type. (Inside a function, the same mistake is reported as KQC-E240.)

**Messages**
- `Expression type does not match declared var type`
- `A pointer is first given an address (`&x`, `@p`, `new ...`) or `nil`` — a pointer variable is initialised with a plain value instead of an address.

**Example**
```koloq no-check
program example

var n : int32 = "five"

fn main() {
}
```
```text
example.kq:3:5: error[KQC-E226]: Expression type does not match declared var type
```

**Fix.** Give a value of the declared type (`var n : int32 = 5`). For a pointer, give it an address or `nil`: `var p : pointer<int8> = &x`.

### KQC-E227 — Cycle between declarations

Declarations depend on each other in a loop, so none of them can be computed first: a constant defined from another that is defined from the first, for example. Two classes whose fields or methods name each other in their types are no cycle.

**Messages**
- `Cycle between symbols: 'name', 'name', ...` — the names of the declarations in the cycle, ending with the first one again.
- ``The case 'NAME' holds the typedef 'NAME' itself, a value without end: hold it through an array, `array<NAME>` `` — a case of a sum type (spec 3.8 rule 9) holds its typedef in place; through an array or a map it may.

**Example**
```koloq no-check
program example

const A : int32 = B
const B : int32 = A

fn main() {
}
```
```text
example.kq:3:7: error[KQC-E227]: Cycle between symbols: A, B, A
```

**Fix.** Break the cycle: give one of the declarations a value that does not depend on the others.
```koloq
const A : int32 = 1
const B : int32 = A
```

### KQC-E228 — Invalid variant type

A `variant<...>` type — of a variable, a field, a typedef — lists the same type twice, or lists another variant among its types.

**Messages**
- `Variant contains duplicate type 'type'`
- `A variant cannot hold another variant`

**Example**
```koloq no-check
program example

var v : variant<int32, string, int32> = 1

fn main() {
}
```
```text
example.kq:3:9: error[KQC-E228]: Variant contains duplicate type int32
```

**Fix.** List each type once, and write the member types of a nested variant directly in the outer one: `var v : variant<int32, string> = 1`.

### KQC-E229 — Variable used before its declaration

A local variable is read before the statement that declares it, or within its own value (`var count : int32 = count + 1`). The rule holds even when a global of the same name exists: inside the block, the name is the local's from the start; write `global.name` to read the global.

**Messages**
- `Variable 'name' is used before its declaration`

**Example**
```koloq no-check
program example

fn main() {
    var n : int32 = later
    var later : int32 = 2
}
```
```text
example.kq:4:21: error[KQC-E229]: Variable 'later' is used before its declaration
```

**Fix.** Declare the variable before reading it:
```koloq
var later : int32 = 2
var n = later
```

### KQC-E230 — Invalid cast

`cast<T>(...)` cannot convert the value to `T`: the two types are not convertible, or a constant value cannot be converted.

**Messages**
- `Invalid type cast` — e.g. `bool` from an integer, a class to a class it does not derive from (an actor reference to the class it may be is the one downcast allowed, checked when the program runs), or a variant to a type it cannot hold.
- `Cannot cast 'text' to an integer type` / `Cannot cast 'text' to a float type` — a constant string that is not a number.
- `Cannot cast an empty string to a char type`
- `Integer value out of range for char` — a constant integer outside 0..255.
- `` Invalid type cast: an enum converts to and from an integer (`cast<int32>(e)`), not a string `` — `cast<E>(text)` of a string.
- `` Invalid type cast: a future is made by `async` and read by `await`, never converted ``
- `` Invalid type cast: a stream is made by calling an actor method and read by `for await`, never converted ``
- `` Invalid type cast: an enum is made from an integer (`cast<E>(n)`), not from a string ``
- `` Invalid type cast: the class declares no `operator string () -> string` (root.Printable) `` — `cast<string>(o)` of an object whose class gives no text (chapter 34.9).
- `Invalid type cast: a value without a text, a function value, which has no text` — the end of the message names the part that has no text: here an array of functions.

**Example**
```koloq no-check
program example

fn main() {
    var n : int32 = cast<int32>("12x")
}
```
```text
example.kq:4:21: error[KQC-E230]: Cannot cast '12x' to an integer type
```

**Fix.** Cast between convertible types and from valid values: `cast<int32>("12")`. To test a number for truth, compare it (`n != 0`) instead of casting it to `bool`.

### KQC-E231 — Invalid index or slice

An index or a slice cannot be applied to a value: the index has the wrong type, falls outside a tuple or a constant, the bounds of a slice are reversed, or the value cannot be indexed.

**Messages**
- `Index out of range` — a constant index outside a tuple, a string literal (`"abc"[9]`) or an array of a fixed size (`a[3]` on an `array<int32, 3>`).
- `An index must be an integer` — e.g. `a["1"]` or `a[1.5]` on an array.
- `A tuple index must be a constant` — a tuple indexed by a variable.
- `Invalid data access` — a slice of a tuple (`t[0:1]`), or an index on a value that cannot be indexed (a number).
- `Invalid range` — a constant slice whose bounds are negative, reversed (`"abcdef"[4:2]`) or, on an array of a fixed size, past its size (`a[1:4]` on an `array<int32, 3>`).
- `A formatted string cannot be indexed or sliced where it is written: assign it to a variable first`
- `Index must be a number` — an index expression without a value.
- `An index is one value: `a[i]`; several, `m[i, j]`, are the indices of a class's `operator []`` — several indices on an array, a map or a string.
- `'C' declares no operator `[]` …`, `'C' declares no operator `[]=` …` — an object read or written by an index its class has no indexer for (spec 8.9 rule 8).
- `the operator `[]` of 'C' takes 2 indices, not 1` (also `[]=`) — a count of indices the indexer does not take.
- `` An index goes through one pointer: read the pointer this one points to first (`var q = pp`) `` — `pp[0]` on a `pointer<pointer<array<T>>>`.
- `` 'C' declares no operator `[]`: an object is read by an index through its class's indexer `` — `c[1]` on an object whose class declares no indexer (chapter 34.10).
- `` no operator `[]` of 'C' takes these indices (2 given) ``
- `` 'C' declares no operator `[]=`: an index of an object is written through its class's `operator []= (i : K, v : V) var` ``
- `` no operator `[]=` of 'C' takes these indices and this value (2 indices given) ``

**Example**
```koloq no-check
program example

fn main() {
    var t : tuple<int32, string> = (1, "a")
    var x = t[5]
}
```
```text
example.kq:5:13: error[KQC-E231]: Index out of range
```

**Fix.** Use a constant integer index within the tuple (`t[1]`), integer indexes for arrays and strings, and slices with ordered bounds. Assign a formatted string to a variable before indexing it.

### KQC-E232 — Invalid map key type

A map is indexed with a key whose type does not match the map's key type.

**Messages**
- `Invalid map key type`
- `Invalid map key type: a key is a number, a bool, a char, a string or an enum` — the built-in `map`; a struct is a key of `collections.OrderedMap` (chapter 55).
- `The key "a" is given twice` — a map literal that names a key twice.

**Example**
```koloq no-check
program example

fn main() {
    var m : map<string, int32> = {"a": 1}
    var x : int32 = m[3]
}
```
```text
example.kq:5:23: error[KQC-E232]: Invalid map key type
```

**Fix.** Index the map with a key of its key type: `var x : int32 = m["a"]`.

### KQC-E233 — Whole module array used as a value

A module-level `val` array keeps the values it is declared with and cannot be handed over as a whole: you read an element or a range of it.

**Messages**
- `Invalid array assignment. An index or range is missing.`

**Example**
```koloq no-check
program example

val PRIMES : array<int32, 3> = [2, 3, 5]

fn main() {
    var copy : array<int32, 3> = PRIMES
}
```
```text
example.kq:6:34: error[KQC-E233]: Invalid array assignment. An index or range is missing.
```

**Fix.** Read an element or a slice, or declare the module array with `var`.
```koloq
val PRIMES : array<int32, 3> = [2, 3, 5]
var first : int32 = PRIMES[0]
var copy : array<int32, 0> = PRIMES[0:3]
```

---

### KQC-E234 — `val` without a value

A `val` cannot be assigned after its declaration, so it is given its value there, in a
function as in a module. (An attribute `val` is given its value by each constructor:
KQC-E235.)

**Messages**
- `A val must be given a value`

**Example**
```koloq no-check
program example

fn main() {
    val limit : int32
}
```
```text
example.kq:4:9: error[KQC-E234]: A val must be given a value
```

**Fix.** Give the value where it is declared (`val limit : int32 = 10`), or declare a
`var`.

---

### KQC-E235 — `val` attribute not given a value by a constructor

Each constructor of a class gives each `val` attribute declared without a value a value
somewhere in its body (`self.x = ...` or `x = ...`). No path analysis is made: one
assignment anywhere in the body is enough.

**Messages**
- ``The constructor does not give the val attribute 'NAME' a value``

**Example**
```koloq no-check
program example

class Point {
    val x : int32
    val y : int32

    fn init(x : int32) {
        self.x = x
    }
}

fn main() {
}
```
```text
example.kq:7:5: error[KQC-E235]: The constructor does not give the val attribute 'y' a value
```

**Fix.** Assign the attribute in every constructor, or give it an initializer in its
declaration (`val y : int32 = 0`).

---

### KQC-E236 — String constant too long

A `string<N>` holds at most `N` characters. A constant longer than `N` given to it is
refused when compiling; a longer value given when the program runs raises
`OutOfBoundException`.

**Messages**
- ``The string constant does not fit in string<N>: it has M characters``

**Example**
```koloq no-check
program example

fn main() {
    var code : string<3> = "ABCD"
}
```
```text
example.kq:4:28: error[KQC-E236]: The string constant does not fit in string<3>: it has 4 characters
```

**Fix.** Shorten the constant, or declare a larger `N` (or a plain `string`).

---

## I.6 Statements and moves (KQC-E240–E251)

| Code | Meaning |
|---|---|
| [KQC-E240](#kqc-e240--invalid-assignment) | Invalid assignment |
| [KQC-E241](#kqc-e241--modifying-something-immutable) | Modifying something immutable |
| [KQC-E242](#kqc-e242--invalid-return-or-yield) | Invalid return or yield |
| [KQC-E243](#kqc-e243--assignment-to-a-slice) | Assignment to a slice |
| [KQC-E250](#kqc-e250--use-after-move) | Use after move |
| [KQC-E251](#kqc-e251--invalid-mov) | Invalid `mov` |

### KQC-E240 — Invalid assignment

The value written does not fit the place it is written to, or the target cannot be assigned at all. The code covers plain assignments, `++`/`--`/`+=`/`-=`, multi-assignments from a tuple, loop variables declared before a `for`, the first value of a pointer and default parameter values.

**Messages**
- `Invalid assignment: <what is given> does not go in a place of type 'T'`, followed, for a value of a struct, an enum or a base type and a place of an interface type, by `: a struct, an enum or a base type holds an interface for a constraint only (...), its values do not become values of the interface` (spec 15.11 rule 3) — what is given is named: `a value of type 'U'`, `nil`, or for a list literal the type of its values (`a list of string`, `a list of integers`, `a list of values of different types`). Between integers of different signs, a value the type may not hold (signed into unsigned, unsigned into a signed type no wider) takes a `cast` (§8.2).
- `Invalid assignment: the target is not a variable` — the target is a `const`.
- `Invalid assignment: what a call returns is no place: give it a name first`
- `Invalid assignment: the place is read and written, and a call would run twice: give its value a name first` — a compound assignment (`t[f()] *= 2`, spec 6.1 rule 2).
- `` A pointer is first given an address (`&x`, `@p`, `new ...`) or `nil` ``
- `Multi-assignment source must be a tuple`
- `Multi-assignment target count (N) does not match tuple size (M)`
- `Multi-assignment must have at least one non-discarded target`
- `Type mismatch for target 'name'` — one tuple element does not fit its target.
- `'name' is not a variable` — a target of a multi-assignment names a function, a type, etc.
- `Loop variable 'name' cannot take the elements of the loop` — an existing variable used by `for name in ...` has the wrong type.
- `Invalid increment` / `Invalid decrement` — `+=`/`-=` given a value whose type does not fit the target (`+=` is reported as an increment, `-=` as a decrement).
- `Invalid increment: the target is not a variable` — a call, `f()++`.
- ``Invalid var type for increment: an array grows with `extend` or `append`, or `a = a + [x]` ``
- `Invalid var type for increment` / `Invalid var type for decrement` — the target does not hold a number.
- `Expression type does not match declared argument type` — a default parameter value does not fit the parameter's type.
- `` An array or a map has no `nil` value `` — `nil` given to a variable or a parameter of an array or map type (spec 7.2); for an argument, the message names it and its parameter.
- `` Cannot assign to `@`: give the pointer an address with `p = &x` `` — `@p = 3`: `@p` is read, never assigned; a value given to the pointer itself, `p = 3`, writes through it (chapter 13).
- `Invalid assignment: the lambda has more parameters than the function type its place has`
- `The field x is given twice` — a struct literal that names a field twice.
- `The field y is not given a value: a struct literal names every field`
- `The items of this list have no common type: int8 and string; declare the variable's type` — `var a = [1, "a"]`.
- `The literal does not give the fields of Shape.Circle` — a field of the case given a value of another type.
- `The literal goes into more than one member of the variant: give it the type of its member first` — `{ x: 1 }` for a `variant<struct A, struct B>` whose two structs both have `x`.

**Example**
```koloq no-check
program example

fn main() {
    var count : int32 = 0
    count = "ten"
}
```
```text
example.kq:5:13: error[KQC-E240]: Invalid assignment: a value of type 'string' does not go in a place of type 'int32'
```
```koloq no-check
program example

fn pair() -> tuple<int32, int32> {
    return (1, 2)
}

fn main() {
    var a : int32 = 0
    var b : int32 = 0
    var c : int32 = 0
    (a, b, c) = pair()
}
```
```text
example.kq:11:5: error[KQC-E240]: Multi-assignment target count (3) does not match tuple size (2)
```

**Fix.** Assign a value of the target's type; give a pointer `&x`, `@p`, `new ...` or `nil`; match the number and types of the tuple's elements (use `_` to skip one, but keep at least one real target); change an element with a plain assignment (`items[0] = items[0] + 1`) instead of `++`.
```koloq
fn pair() -> tuple<int32, int32> {
    return (1, 2)
}
var count : int32 = 0
var a : int32 = 0
var b : int32 = 0
count = 10
(a, b) = pair()
```

### KQC-E241 — Modifying something immutable

The statement changes a `val` variable, a parameter not declared `var`, something reached through one of them, a `static val`, or `self` inside a method not declared `var`.

**Messages**
- `Cannot reassign immutable variable 'name'`
- `Cannot modify 'val' variable 'name'` — `++`, `--`, `+=`, `-=` on a `val`.
- `Cannot modify a field of immutable variable 'name' (mark it 'var')`
- `Cannot modify 'self' in non-var method`
- `` A string cannot be changed in place: build a new one (`+`, `substring`, a `text.StringBuilder`) `` — `s[0] = c`.

**Example**
```koloq no-check
program example

fn main() {
    val limit : int32 = 10
    limit = 20
}
```
```text
example.kq:5:11: error[KQC-E241]: Cannot reassign immutable variable 'limit'
```
```koloq no-check
program example

class Counter {
    var count : int32

    fn init() var {
        self.count = 0
    }

    fn reset() {
        self.count = 0
    }
}

fn main() {
    var c : Counter = Counter()
    c.reset()
}
```
```text
example.kq:11:20: error[KQC-E241]: Cannot modify 'self' in non-var method
```

**Fix.** Declare the variable or parameter `var`, or mark the method as mutating with `var` after its parameter list: `fn reset() var { ... }`.

### KQC-E242 — Invalid return or yield

A function's `return` and `yield` statements do not agree with its declared return type.

**Messages**
- `A return statement is missing` — a function with a return type (a generator included) can reach the end of its body without a `return` or a `throw`: an `if` counts only with an `else` where both end, a `match` only with a default (`_`) where every branch ends, a `while true` only without a `break` of its own.
- `A yield statement is missing` — a function returning `iterator<T>` never yields.
- `A yield cannot be inside a try` — a generator's `yield` in a `try`, a `catch` or a `finally` (a stream's `yield` may sit there).
- `Returned value is missing` — `return` without a value in a function that returns one.
- `Returned value is not expected` — `return value` in a function without a return type.
- `Returned value type does not match expected return type` — also for a `yield` value, and for the body of a lambda.
- `Yield statement is only allowed in a function returning an iterator, or in an actor method returning a stream`
- `A stream gives its values with `yield`: its `return` ends it and takes no value` — `return value` in an actor method that returns `stream<T>` (spec 11.15).
- `Yield expression is missing` — not reached in practice: a bare `yield` is already refused by the parser (`KQC-E212`).
- `` A lambda without a return type returns nothing: its body is a call; one that gives a value declares its type (`| x : T | -> R { ... }`) `` — a lambda whose place, as `fn(int32)`, returns nothing, and whose body gives a value.
- `` The body of this lambda gives a value: declare its return type (`| x : T | -> R { ... }`) `` — the same, when the body is a call that gives a value.

**Example**
```koloq no-check
program example

fn answer() -> int32 {
    return "forty-two"
}

fn main() {
    _ = answer()
}
```
```text
example.kq:4:5: error[KQC-E242]: Returned value type does not match expected return type
```

**Fix.** Return a value of the declared type, or change the declared type. A generator yields its elements and ends with a `return`:
```koloq
fn numbers() -> iterator<int32> {
    yield 1
    yield 2
    return
}
```

### KQC-E243 — Assignment to a slice

A slice is a copy of part of an array: writing to it would change nothing, so it cannot be the target of an assignment.

**Messages**
- `Cannot assign to a slice`

**Example**
```koloq no-check
program example

fn main() {
    var items : array<int32, 0> = [1, 2, 3, 4]
    items[0:2] = [9, 9]
}
```
```text
example.kq:5:16: error[KQC-E243]: Cannot assign to a slice
```

**Fix.** Assign the elements one by one: `items[0] = 9` and `items[1] = 9`.

### KQC-E250 — Use after move

A variable is read after its value was transferred with `mov`; it no longer holds it. For
an object of an exclusive class, a local variable given the same object before the `mov`
(`var alias = h`) is given with it, and reading it is refused too, with a note at the
`mov` (spec 10.3).

**Messages**
- `'name' has been moved`
- `'alias' is the same CLASS as 'name', which was given by `mov`` (note: `given by `mov` here`)

**Example**
```koloq no-check
program example

import io

actor class Printer extends Actor {
    fn show(text : string) {
        io.println(text)
    }
}

fn main() {
    var printer = spawn<Printer>()
    var message : string = "hello"
    printer.show(mov message)
    io.println(message)
}
```
```text
example.kq:15:16: error[KQC-E250]: 'message' has been moved
```

**Fix.** Pass a copy with `clone` when the variable is still needed (`printer.show(clone message)`), or assign the variable a new value before reading it again. An object of an exclusive class has no copy: read what you need from it before the `mov`.

### KQC-E251 — Invalid `mov`

`mov` transfers ownership of a named local variable to an actor. It is refused anywhere else.

**Messages**
- `` 'mov' is only valid when passing an argument to an actor; an ordinary call borrows its argument — use `clone` to pass a copy ``
- `` 'mov' applies only to a local variable; a field cannot be moved (use `clone`, or move a local copy) ``
- `` 'mov' applies only to a local variable; a global cannot be moved (use `clone`) ``
- `` 'mov' applies only to a named local variable, not a temporary (assign it to a variable first, or use `clone`) ``

**Example**
```koloq no-check
program example

fn shout(text : string) -> string {
    return text + "!"
}

fn main() {
    var message : string = "hello"
    _ = shout(mov message)
}
```
```text
example.kq:9:15: error[KQC-E251]: 'mov' is only valid when passing an argument to an actor; an ordinary call borrows its argument — use `clone` to pass a copy
```

**Fix.** Pass the argument as is to an ordinary function (`shout(message)`). For an actor, `clone` a field, a global or a temporary, or copy it into a local and move that local:
```koloq
actor class Printer extends Actor {
    fn show(text : string) {
    }
}

val banner : string = "hello"

fn main() {
    var printer = spawn<Printer>()
    var local : string = banner
    printer.show(mov local)
}
```

---

## I.7 Calls and pointers (KQC-E260–E269)

| Code | Meaning |
|---|---|
| [KQC-E260](#kqc-e260--no-matching-function) | No matching function |
| [KQC-E261](#kqc-e261--ambiguous-call) | Ambiguous call |
| [KQC-E262](#kqc-e262--function-returns-no-value) | Function returns no value |
| [KQC-E263](#kqc-e263--return-value-ignored) | Return value ignored |
| [KQC-E264](#kqc-e264--mutating-method-on-an-immutable-receiver) | Mutating method on an immutable receiver |
| [KQC-E265](#kqc-e265--ambiguous-overload-declaration) | Ambiguous overload declaration |
| [KQC-E266](#kqc-e266--invalid-pointer-type) | Invalid pointer type |
| [KQC-E267](#kqc-e267--address-of-something-that-is-not-a-variable) | Address of something that is not a variable |
| [KQC-E268](#kqc-e268--fixed-size-array-passed-as-a-dynamic-array) | Fixed-size array passed as a dynamic array |
| [KQC-E269](#kqc-e269--new-value-of-the-wrong-type) | `new` value of the wrong type |

### KQC-E260 — No matching function

No function of that name accepts the arguments of the call, or the arguments are given incorrectly.

**Messages**
- `No matching function for call: name(types)` — no overload takes these argument types or this number of arguments. Given a struct, an enum or a base type for a parameter of an interface type, it adds that such a type holds an interface for a constraint only (spec 15.11 rule 3).
- `Type T does not satisfy constraint isfrom I` (or `... constraint actor interface`) — a generic function given a type outside a constraint of its type parameter (spec 15.9); said before the `No matching function` of the call.
- `'m' does not apply to array<E>: Type E does not satisfy constraint isfrom I of its extension` — a method of an extension that constrains the type its type holds (spec 7.7 rule 9), called on a type that does not meet it: `contains`, `index_of` and `remove_value` on an array whose element is not `Equatable` (an enum that does not implement `Equatable` by an extension, a `struct` with a field that is not `Equatable` and no such extension, a tuple, a variant), `sort()` on one whose element is not `Comparable`.
- `Missing required parameter 'name'`
- `'Box' is a generic class: its type parameter 'T' is given by no argument, name it: 'Box<T>(...)'` — a generic class created without its types, a type parameter that neither the place nor an argument gives (`Stack()`, spec 3.13 rule 5).
- `'Box' is a generic class: its types are given by no argument here, name them: 'Box<T>(...)'` — none of its types is given.
- `'Same' binds 'T' to int32 and to string: name its types, 'Same<T>(...)'` — two arguments give one type parameter two types.
- `'Box' is a generic class: name its types where it is used as a type, 'Box<T>' with a type for each` — a generic class named as a type without its types (`var b : Box`).
- `Parameter 'name' specified multiple times`
- `Positional argument at position N follows named argument`
- `Too many positional arguments: expected at most N, got M` — when the call also names arguments.
- `Unknown parameter 'name'. Available arguments: a, b`
- `Parameter count does not match` / `Parameter type does not match` — a call through a function value or a lambda.
- `'name' is a variable of type T, not a function` (or `an attribute`, `a parameter`) — a call of a name that holds a value of another type. When the name hides a function of the module or a method of the class, the message adds ``: it hides the function 'name' of the module, called as `global.name(...)` `` (or ``the method 'name', called as `self.name(...)` ``), spec 7.5 rule 1.
- `Wrong number of type arguments for generic function 'name'. Expected N, got M`
- `Type T does not satisfy constraint C` — a type argument outside the constraint of a type parameter (`<T is int>`).
- `` the lambda's types could be those of more than one 'ap': write them (`| x : T |`) `` — a lambda without parameter types given to an overloaded function (chapter 29).

The two generic messages are followed by a `No matching function for call` error for the same call.

**Example**
```koloq no-check
program example

fn greet(name : string, greeting : string = "Hello") -> string {
    return greeting + " " + name
}

fn main() {
    _ = greet("Ann", salutation="Hi")
}
```
```text
example.kq:8:14: error[KQC-E260]: Unknown parameter 'salutation'. Available arguments: name, greeting
```

**Fix.** Match the function's parameters: give every parameter without a default value, name only existing parameters, each once, and put positional arguments first.
```koloq
fn greet(name : string, greeting : string = "Hello") -> string {
    return greeting + " " + name
}

_ = greet("Ann", greeting="Hi")
```

### KQC-E261 — Ambiguous call

Several overloads fit the call equally well, and none is a better match than the others.

**Messages**
- `Ambiguous function call: name`
- ``Ambiguous operator call: several `SYMBOL` operators of `CLASS` take this operand and none exactly``

**Example**
```koloq no-check
program example

fn mix(a : int16, b : int32) -> int32 {
    return 1
}

fn mix(a : int32, b : int16) -> int32 {
    return 2
}

fn main() {
    _ = mix(1, 1)
}
```
```text
example.kq:12:12: error[KQC-E261]: Ambiguous function call: mix
```

**Fix.** Give the arguments the exact types of the overload you want: `mix(cast<int16>(1), cast<int32>(1))`.

The same holds for the operators of a class declared several times for one symbol: give
the right operand the exact type of the operator you want (`s * cast<int64>(mid)`).

### KQC-E262 — Function returns no value

The value of a call is used, but the function (or function value) declares no return type.

**Messages**
- `Function does not return a value`

**Example**
```koloq no-check
program example

fn log(text : string) {
}

fn main() {
    var x = log("hi")
}
```
```text
example.kq:7:13: error[KQC-E262]: Function does not return a value
```

**Fix.** Call it as a statement (`log("hi")`), or give the function a return type and return a value.

### KQC-E263 — Return value ignored

A call whose function returns a value is written as a statement: the value must be used or explicitly discarded.

**Messages**
- `Function return value must be used or explicitly discarded with '_ ='`
- `A stream must be read with `for await`, or explicitly discarded with '_ ='` — the call of an actor method that returns `stream<T>`, alone (spec 11.15).

**Example**
```koloq no-check
program example

fn answer() -> int32 {
    return 42
}

fn main() {
    answer()
}
```
```text
example.kq:8:5: error[KQC-E263]: Function return value must be used or explicitly discarded with '_ ='
```

**Fix.** Use the value (`var a : int32 = answer()`) or discard it: `_ = answer()`. A message sent to an actor without waiting for its reply is not concerned.

### KQC-E264 — Mutating method on an immutable receiver

A method declared `var` (mutating) is called on something that may not change: a `val` variable, a parameter not declared `var`, a constant, the value a call returns, or `self` inside a non-`var` method.

**Messages**
- `Cannot call mutating method 'm' on immutable variable 'name'`
- `Cannot call mutating method 'm' on immutable 'name' — declare it 'var'` — a mutating method of a built-in type or extension (`append` on a `val` array, for example).
- `Cannot call mutating method 'm' on constant 'name'`
- `Cannot call mutating method 'm' on the value a call returns: the change would be lost` — for a value such as an array or a number; a class instance returned by a call may be changed.
- ``Cannot call mutating method 'm' from non-var method 'f': it changes `self` -- declare 'f' `var` `` — `m` is called on `self`, or on what it holds (`self.items.append(x)`).

**Example**
```koloq no-check
program example

fn main() {
    val items : array<int32, 0> = [1, 2]
    items.append(3)
}
```
```text
example.kq:5:5: error[KQC-E264]: Cannot call mutating method 'append' on immutable 'items' — declare it 'var'
```

**Fix.** Declare the receiver `var` (variable or parameter), store a returned value in a `var` before changing it, or mark the calling method `var`.
```koloq
var items : array<int32, 0> = [1, 2]
items.append(3)
```

### KQC-E265 — Ambiguous overload declaration

Two declarations of the same function name could match the same calls, so the second is refused where it is declared.

**Messages**
- `Ambiguous function overload for 'name'.` — the parameter types are the same once default values are taken into account.
- `Generic function 'name' could be ambiguous with non-generic overload.`
- `Non-generic function 'name' could be ambiguous with generic overload.`

The generic messages appear when the generic function has as many type parameters as the other function has parameters.

**Example**
```koloq no-check
program example

fn area(width : int32, height : int32 = 1) -> int32 {
    return width * height
}

fn area(width : int32) -> int32 {
    return width
}

fn main() {
    _ = area(3)
}
```
```text
example.kq:7:1: error[KQC-E265]: Ambiguous function overload for 'area'.
```

**Fix.** Remove one of the overloads, or give them different names or parameter types.

### KQC-E266 — Invalid pointer type

What a `pointer<...>` points to must be a type; a variable or a constant name was given.

**Messages**
- `Invalid type for pointer`

**Example**
```koloq no-check
program example

var size : int32 = 4

fn main() {
    var p : pointer<size> = nil
}
```
```text
example.kq:6:13: error[KQC-E266]: Invalid type for pointer
```

**Fix.** Name the type: `var p : pointer<int32> = nil`.

### KQC-E267 — Address of something that is not a variable

`&` takes the address of a variable; a constant has none.

**Messages**
- `Cannot take the address of what is not a variable`

**Example**
```koloq no-check
program example

const LIMIT : int32 = 10

fn main() {
    var p : pointer<int32> = &LIMIT
}
```
```text
example.kq:6:31: error[KQC-E267]: Cannot take the address of what is not a variable
```

**Fix.** Copy the constant into a variable and take its address, or allocate a value with `new`:
```koloq
const LIMIT : int32 = 10

fn main() {
    var limit : int32 = LIMIT
    var p : pointer<int32> = &limit
}
```

### KQC-E268 — Fixed-size array passed as a dynamic array

A parameter written `array<T>`, without a size, takes a dynamic array only; a fixed-size array is refused, with or without `var`.

**Messages**
- `A fixed-size array array<T, N> cannot be passed to the parameter 'name' of type array<T>, a dynamic array`

**Example**
```koloq no-check
program example

fn total(values : array<int32>) -> int32 {
    var sum : int32 = 0
    for var v in values {
        sum += v
    }
    return sum
}

fn main() {
    var fixed : array<int32, 3> = [1, 2, 3]
    _ = total(fixed)
}
```
```text
example.kq:13:14: error[KQC-E268]: A fixed-size array array<int32, 3> cannot be passed to the parameter 'values' of type array<int32>, a dynamic array
```

**Fix.** Pass a dynamic array (`var values : array<int32> = [1, 2, 3]`), or declare the parameter with the array's size.

### KQC-E269 — `new` value of the wrong type

The value given to `new T(value)` does not fit the type `T`.

**Messages**
- `Expression type does not match declared new type`
- `` A class is made by a constructor: write its arguments, `new C()` `` — `new C` without parentheses.

**Example**
```koloq no-check
program example

fn main() {
    var p : pointer<int32> = new int32("seven")
}
```
```text
example.kq:4:30: error[KQC-E269]: Expression type does not match declared new type
```

**Fix.** Give a value of the allocated type: `new int32(7)`.

---

## I.8 Classes (KQC-E270–E277)

| Code | Meaning |
|---|---|
| [KQC-E270](#kqc-e270--member-not-accessible) | Member not accessible |
| [KQC-E271](#kqc-e271--constructor-missing-or-not-called) | Constructor missing or not called |
| [KQC-E272](#kqc-e272--invalid-override) | Invalid override |
| [KQC-E273](#kqc-e273--comparison-operator-not-returning-bool) | Comparison operator not returning `bool` |
| [KQC-E274](#kqc-e274--static-constructor) | Static constructor |
| [KQC-E275](#kqc-e275--struct-called-like-a-constructor) | Struct called like a constructor |
| [KQC-E276](#kqc-e276--virtual-method-redefined-without-override) | Virtual method redefined without `override` |
| [KQC-E277](#kqc-e277--member-inherited-from-two-bases) | Member inherited from two bases |

### KQC-E270 — Member not accessible

A class member is used where its access modifier forbids it, or a static member is reached through an instance.

**Messages**
- `Cannot access private member 'name' of class 'C'` — outside the class itself.
- `Cannot access protected member 'name' of class 'C'` — outside the class and the classes that extend it.
- `Cannot access static member 'name' via instance. Use 'C.name' instead`
- `'self' is not available in a static method` — a static method has no instance.

**Example**
```koloq no-check
program example

class Account {
    private var balance : int32

    fn init() var {
        self.balance = 0
    }
}

fn main() {
    var a : Account = Account()
    var b : int32 = a.balance
}
```
```text
example.kq:13:23: error[KQC-E270]: Cannot access private member 'balance' of class 'Account'
```

**Fix.** Go through a public method of the class (`fn get_balance() -> int32 { return self.balance }`), and name a static member by its class: `Account.opened`.

### KQC-E271 — Constructor missing or not called

Every class (except an actor class) needs an `init` constructor, and a derived class's constructor must call the constructor of each class it extends.

**Messages**
- `Class must have a constructor`
- `Constructor not found` — at a `C()` call of a class that declares no constructor; it accompanies the previous message.
- `Inherited constructor from B class must be called`
- `` `B` has no constructor: `super.init()` has nothing to call `` (with `, remove it` for an actor class) — `B` is `Actor`, or a class (an actor class among them) that declares no `init`
- `` Inherited constructor must be called: a constructor of a class that extends another calls `super.init(...)` ``

**Example**
```koloq no-check
program example

class Base {
    var x : int32 = 0

    fn init() {
    }
}

class Derived extends Base {
    fn init() {
    }
}

fn main() {
    var d : Derived = Derived()
}
```
```text
example.kq:11:5: error[KQC-E271]: Inherited constructor from Base class must be called
```

**Fix.** Declare `fn init()` in the class, and call the base constructor from the derived one: `super.init()` (or `super<Base>.init()` with several bases).

### KQC-E272 — Invalid override

An `override` method does not override a virtual method, or a class inherits the same virtual method from two of its bases.

**Messages**
- `Override function must override a virtual function` — the class extends nothing, or the inherited method is not `virtual`.
- `override of 'name' must match the inherited virtual signature` — the base has a method of that name, but with other parameter types.
- `Virtual function signature 'sig' conflicts between inherited classes: A, B. Rename the method in one of them.`

**Example**
```koloq no-check
program example

class Shape {
    fn init() {
    }

    fn area() -> int32 {
        return 0
    }
}

class Square extends Shape {
    fn init() {
        super.init()
    }

    override fn area() -> int32 {
        return 4
    }
}

fn main() {
    var s : Square = Square()
}
```
```text
example.kq:17:5: error[KQC-E272]: Override function must override a virtual function
```

**Fix.** Mark the base method `virtual` (`virtual fn area() -> int32`) and give the override the same parameters. For the conflict between two bases, the bases must not both declare the same virtual method (same name and parameters): rename one of them. Overriding it in the derived class does not remove the error.

### KQC-E273 — Comparison operator not returning `bool`

An overloaded comparison operator (`==`, `!=`, `<`, `<=`, `>`, `>=`) must return `bool`.

**Messages**
- `Comparison operator must return a bool`

**Example**
```koloq no-check
program example

class Money {
    var cents : int32

    fn init(c : int32) var {
        self.cents = c
    }

    operator < (other : Money) -> int32 {
        return self.cents - other.cents
    }
}

fn main() {
    var a : Money = Money(1)
}
```
```text
example.kq:10:5: error[KQC-E273]: Comparison operator must return a bool
```

**Fix.**
```koloq no-check
operator < (other : Money) -> bool {
    return self.cents < other.cents
}
```

### KQC-E274 — Static constructor

A constructor builds an instance, so `init` cannot be declared `static`.

**Messages**
- `Constructor cannot be static`

**Example**
```koloq no-check
program example

class Registry {
    var size : int32 = 0

    fn init() {
    }

    static fn init(size : int32) {
    }
}

fn main() {
}
```
```text
example.kq:9:12: error[KQC-E274]: Constructor cannot be static
```

**Fix.** Remove `static` from `init`. For a factory, use a static method with another name:
```koloq no-check
static fn create() -> Registry {
    return Registry()
}
```

---

### KQC-E275 — Struct called like a constructor

A struct has no constructor: its value is written as a literal that names each field.
Calling the struct's name like a class, for a named struct or a `typedef` of one, is
refused.

**Messages**
- ``struct `NAME` is not called: build it with a literal `{ field: value, ... }` ``

**Example**
```koloq no-check
program example

struct Point {
    x : int32,
    y : int32
}

fn main() {
    var p : struct Point = Point(1, 2)
}
```
```text
example.kq:9:33: error[KQC-E275]: struct `Point` is not called: build it with a literal `{ field: value, ... }`
```

**Fix.** Write the value as a literal:
```koloq
struct Point {
    x : int32,
    y : int32
}

var p : struct Point = { x: 1, y: 2 }
```

### KQC-E276 — Virtual method redefined without `override`

A method that redefines a virtual method of a base -- one declared `virtual` or
`override` there, with the same parameters -- is marked `override`. Without it, written
with no keyword or with `virtual` again, it is refused: it would hide the virtual method.

**Messages**
- ``The method 'NAME' redefines a virtual method: mark it `override` ``

**Example**
```koloq no-check
program example

class A {
    fn init() {}
    virtual fn f() {}
}

class B extends A {
    fn init() { super.init() }
    fn f() {}
}

fn main() {
}
```
```text
example.kq:10:5: error[KQC-E276]: The method 'f' redefines a virtual method: mark it `override`
```

**Fix.** Mark the redefinition `override` (`override fn f() {}`), or give the method
another name.

### KQC-E277 — Member inherited from two bases

A member the class does not declare, and that two of its bases provide -- each its own,
or a common base reached through both --, is named alone: which one is meant is not
known. The members of `Exception` and `Actor` are never ambiguous.

**Messages**
- `'NAME' is inherited from both 'BASE1' and 'BASE2': name it through one base`

**Example**
```koloq no-check
program example

class A {
    fn init() {}
    fn f() -> int32 { return 1 }
}

class B {
    fn init() {}
    fn f() -> int32 { return 2 }
}

class C extends A, B {
    fn init() {
        super<A>.init()
        super<B>.init()
    }
}

fn main() {
    var c : C = C()
    var n : int32 = c.f()
}
```
```text
example.kq:22:23: error[KQC-E277]: 'f' is inherited from both 'A' and 'B': name it through one base
```

**Fix.** Name the member through one base -- `super<A>.f()` inside the class,
`cast<A>(c).f()` outside -- or redefine it in the class.

---

## I.9 Loops, exceptions and patterns (KQC-E280–E291)

| Code | Meaning |
|---|---|
| [KQC-E280](#kqc-e280--invalid-range) | Invalid range |
| [KQC-E285](#kqc-e285--invalid-exception-handling) | Invalid exception handling |
| [KQC-E290](#kqc-e290--invalid-pattern-type) | Invalid pattern type |
| [KQC-E291](#kqc-e291--pattern-already-matched) | Pattern already matched |

### KQC-E280 — Invalid range

A range `min..max` needs integer bounds, and when both are known at compile time, `min` must not be above `max` (equal bounds are accepted). A range is written in a `for` loop, a slice or a pattern of `match`: it holds no values, and is no value itself.

**Messages**
- `A range must be defined with integer values`
- `Range min must not be greater than max`
- `` A range is not a value: write its values (`[1, 2, 3]`), or use it in a `for` loop or a slice `` — a range given to a variable (a local or one of the top level), an argument or a list element (`var r = 1..3`, `f(1..3)`, `[1..3]`).

**Example**
```koloq no-check
program example

fn main() {
    for var i in 10..1 {
    }
}
```
```text
example.kq:4:24: error[KQC-E280]: Range min must not be greater than max
```

**Fix.** Write the bounds in increasing order with integer values: `for var i in 1..10`.

### KQC-E285 — Invalid exception handling

A `throw`, `rethrow` or `try`/`catch` construct breaks an exception rule: what is caught or chained must be an exception class, each class is caught once, there is at most one default `catch`, and `rethrow` is only used inside a `catch`.

**Messages**
- `'rethrow' is only valid inside a catch block`
- `Exception already caught` — two `catch` clauses name the same class.
- `Exception already caught` — one clause names a class twice, or a class and its base (`catch (e : Exception | TypeCastException)`, spec 9.3 rule 2).
- `Exception must inherit from the exception root class` — a `catch` names a class that does not extend `Exception`.
- `Multiple default catch blocks`
- `The cause of a 'throw ... from' must be an exception`
- `Missing exception_root directive` — no exception root class is known. It is only seen when compiling with `--no-implicit-libs` (the standard library declares the root, `Exception`); it is not reached by ordinary programs.
- `Missing try block` — not reached in practice: the parser refuses a `try` without its block first.

**Example**
```koloq no-check
program example

fn main() {
    try {
        throw Exception()
    } catch (e : Exception) {
    } catch (e : Exception) {
    }
}
```
```text
example.kq:7:7: error[KQC-E285]: Exception already caught
```

**Fix.** Catch each exception class once, from the most specific to the most general, with at most one default `catch`; derive your own exceptions from `Exception`:
```koloq
class Problem extends Exception {
    fn init() {
        super.init()
    }
}

fn main() {
    try {
        throw Problem() from Exception()
    } catch (e : Problem) {
    } catch (e : Exception) {
    } catch {
    }
}
```

### KQC-E290 — Invalid pattern type

A `match` selects on an integer, a `char`, a `string`, an enum, a variant, a class instance, a tuple or a struct (spec 6.5 rule 1), and each pattern must fit that value: a constant or a range of its type, a member type of a variant, a class of the instance's hierarchy, a tuple or struct pattern of its shape. The error is raised on a subject that cannot be matched (a float, a bare literal), or on the pattern that does not fit (a string pattern on an integer, a range on a string, `T.C` that names no case).

**Messages**
- `Invalid pattern type`
- `A pattern is a constant`: a variable or a range with a bound known at run time, used as a pattern
- ``'C' is no case of 'T': a case is a struct declared in its typedef (`typedef T variant<struct C { ... }, ...>`); a struct declared apart is matched by its type, `struct C` ``: `T.C` written for a variant whose structs are declared apart (a pattern, the right of `is`)
- `A pattern on a variant or an instance is a type (B)` — a constant pattern, as `3`, on an object or a variant: its branches are types.
- `A struct pattern does not fit tuple<int32, int32>`
- `A tuple pattern of 3 items does not fit tuple<int32, int32>`

**Example**
```koloq no-check
program example
import io

fn main() {
    var x : int32 = 2
    match (x) {
        "two": io.println("two")
        _: io.println("other")
    }
}
```
```text
example.kq:7:9: error[KQC-E290]: Invalid pattern type
```

**Fix.** Write patterns of the subject's type (integer values or ranges for an integer, literals for a `string` or `char`), and match on a variable of an integer, `string` or `char` type rather than a float or a literal:
```koloq
    var x : int32 = 2
    match (x) {
        2: io.println("two")
        _: io.println("other")
    }
```

### KQC-E291 — Pattern already matched

A pattern that the earlier ones of the same `match` already match entirely: the same value twice, a value or a range inside earlier ranges, or anything after `_`.

**Messages**
- `Pattern already matched by an earlier one`

**Example**
```koloq no-check
program example
import io

fn main() {
    var x : int32 = 2
    match (x) {
        1..5: io.println("small")
        2: io.println("two")
        _: io.println("other")
    }
}
```
```text
example.kq:8:9: error[KQC-E291]: Pattern already matched by an earlier one
```

**Fix.** Remove the pattern, or move it before the one that covers it.

---

## I.10 Actors (KQC-E293–E299)

| Code | Meaning |
|---|---|
| [KQC-E293](#kqc-e293--invalid-actor-inheritance) | Invalid actor inheritance |
| [KQC-E294](#kqc-e294--actor-constructed-directly) | Actor constructed directly |
| [KQC-E295](#kqc-e295--value-cannot-cross-the-actor-boundary-as-written) | Value cannot cross the actor boundary as written |
| [KQC-E296](#kqc-e296--spawn-of-a-non-actor-type) | spawn of a non-actor type |
| [KQC-E297](#kqc-e297--invalid-await--async-step) | Invalid `await` / `async` step |
| [KQC-E298](#kqc-e298--actor-accessing-a-mutable-global) | Actor accessing a mutable global |
| [KQC-E299](#kqc-e299--invalid-use-of-an-actor-operation) | Invalid use of an actor operation |

### KQC-E293 — Invalid actor inheritance

Actor classes and ordinary classes form two separate hierarchies: an actor class extends `Actor` or another actor class, and an ordinary class cannot extend an actor class.

**Messages**
- `an actor class can only extend `Actor` or another actor class`
- `a non-actor class cannot extend actor `'Name'``

**Example**
```koloq no-check
program example
import io

class Base {
    fn init() {}
    fn hello() { io.println("hello") }
}

actor class Greeter extends Base {
    fn greet() { io.println("hi") }
}

fn main() {
    var g = spawn<Greeter>()
    g.greet()
}
```
```text
example.kq:9:7: error[KQC-E293]: an actor class can only extend `Actor` or another actor class
```

**Fix.** Make the parent an actor class (`actor class Base extends Actor { ... }`), or keep the shared code in an ordinary class held in a field. Likewise, a class that extends an actor must itself be declared `actor class`.

### KQC-E294 — Actor constructed directly

An actor is never created by calling its class like a constructor: `spawn<T>(...)` is the only way to create one.

**Messages**
- `actor `'Name'` must be created with `spawn<'Name'>()``

**Example**
```koloq no-check
program example
import io

actor class Counter extends Actor {
    fn increment() { io.println("+1") }
}

fn main() {
    var c = Counter()
}
```
```text
example.kq:9:20: error[KQC-E294]: actor `Counter` must be created with `spawn<Counter>()`
```

**Fix.** Spawn it; constructor arguments go between the parentheses of `spawn`:
```koloq no-check
    var c = spawn<Counter>()
    c.increment()
```

### KQC-E295 — Value cannot cross the actor boundary as written

Every value passed to an actor (a message argument, a `spawn` argument) or returned by an actor handler crosses the actor boundary. A reference value (an array, a map, a class instance, a struct holding one) held in a variable or field must be transferred with `mov` or copied with `clone`; a raw pointer can never cross. Literals, value types and strings need no wrapper (a string cannot change in place).

**Messages**
- `reference argument 'param' passed to an actor must be transferred with `mov` or copied with `clone``
- `reference argument #N of spawn<T>(...) must be transferred with `mov` or copied with `clone`` (N counts from 1)
- `a reference returned from an actor handler must be transferred with `return mov ...` or copied with `return clone ...``
- `a raw pointer cannot be passed to an actor (pointers cannot cross an actor boundary)`
- `a raw pointer cannot be passed to spawn<T>(...) (pointers cannot cross an actor boundary)`
- `a raw pointer cannot be returned from an actor handler (pointers cannot cross an actor boundary)`

**Example**
```koloq no-check
program example
import io

actor class Printer extends Actor {
    fn show(lines : array<string>) { io.println(lines[0]) }
}

fn main() {
    var p = spawn<Printer>()
    var s : array<string> = ["hello"]
    p.show(s)
}
```
```text
example.kq:11:5: error[KQC-E295]: reference argument 'lines' passed to an actor must be transferred with `mov` or copied with `clone`
```

**Fix.** Say who owns the value: `clone` gives the actor its own copy, `mov` hands the variable over (it must not be used afterwards). In a handler, return a field with `return clone self.field`, or `return mov` a local. Pass data, not pointers.
```koloq no-check
    p.show(clone s)     // s stays usable
    p.show(mov s)       // s is given away
```

### KQC-E296 — spawn of a non-actor type

`spawn<T>(...)` creates actors only: `T` must be an actor class.

**Messages**
- `'spawn<T>' requires an actor type; 'Name' is not an actor`

**Example**
```koloq no-check
program example
import io

class Plain {
    fn init() {}
    fn run() { io.println("run") }
}

fn main() {
    var p = spawn<Plain>()
}
```
```text
example.kq:10:13: error[KQC-E296]: 'spawn<T>' requires an actor type; 'Plain' is not an actor
```

**Fix.** Create an ordinary class with its constructor (`var p = Plain()`), or declare it `actor class Plain extends Actor` if it is meant to run as an actor.

### KQC-E297 — Invalid `await` / `async` step

`await` waits for the reply of an actor call or for a future, and `async` launches an actor call and gives its future. Neither applies to a plain value or an ordinary function call, and a handler declared without a return type replies nothing, so its reply cannot be bound to a variable.

**Messages**
- `'await' waits for an actor call or a future, not a plain value`
- `'async' expects an actor call`
- `A message that replies nothing gives no value: send it as a statement, or wait for its end with `await a.m()``
- `` `await self.m()`: `self.m()` is a direct call; to send a message to this actor, use a reference: `var me = self()`, then `async me.m()` `` (and the same for `async self.m()`): in an actor, a handler called on `self` runs at once (spec 11.1, rule 8)
- `` a stream is read with `for await`, not `await` or `async`: `for await var v in a.m(...) { ... }` `` — `await` or `async` of an actor method that returns `stream<T>` (spec 11.15)
- `` a stream of this actor is opened through a reference: `var me = self()`, then `for await var v in me.m(...)` `` — a stream's method called on `self`

**Example**
```koloq no-check
program example
import io

actor class Logger extends Actor {
    fn flush() { io.println("flushed") }
}

fn main() {
    var log = spawn<Logger>()
    var done = await log.flush()
}
```
```text
example.kq:10:16: error[KQC-E297]: A message that replies nothing gives no value: send it as a statement, or wait for its end with `await a.m()`
```
The other messages come from `var m = await n` (where `n` is an ordinary variable) and `var f = async compute()` (where `compute` is an ordinary function).

**Fix.** Use `=` for ordinary values and calls; for a message that replies nothing, send it as a statement (`log.flush()`) or wait for it with `await log.flush()`.

### KQC-E298 — Actor accessing a mutable global

Actors share no mutable state: the code of an actor class may not read or write a module-level `var`, nor a `val` that holds a class instance or a pointer. The compiler checks the code written in the actor class; a function that code calls is not checked here: when it stores an object of the actor's heap into a module global, the program raises `ActorException` at run time and stores nothing.

**Messages**
- `an actor cannot access the mutable global 'name' (actors share no mutable state: use a field, a `const`, or pass the value in a message)`
- `an actor class cannot declare a static member: actors share no state; use a field, a `const` or a module function` — a `static` member (`var`, `val` or `fn`) in an actor class or an actor interface (spec 11.1 rule 6 bis).

**Example**
```koloq no-check
program example
import io

var hits : int64 = 0

actor class Counter extends Actor {
    fn hit() {
        hits++
    }
}

fn main() {
    var c = spawn<Counter>()
    c.hit()
}
```
```text
example.kq:8:9: error[KQC-E298]: an actor cannot access the mutable global 'hits' (actors share no mutable state: use a field, a `const`, or pass the value in a message)
```

**Fix.** Keep the state in a field of the actor, use a `const`, or pass the value in a message:
```koloq
actor class Counter extends Actor {
    var hits : int64 = 0
    fn hit() var {
        self.hits++
    }
}
```

### KQC-E299 — Invalid use of an actor operation

Raised when an actor's operations are used the wrong way: a built-in operation (`self()`, `sender()`, `scheduleTimer()`, `scheduleOnce()`, `cancelTimer()`, `cancelAllTimers()`, `hasTimer()`, `stop()`) called on another actor instead of `self`; a timer named by anything other than a string literal; or the reply of an actor method taken with `=`.

**Messages**
- `'operation' is a built-in operation of an actor: it is called on `self``
- `A timer name is a string literal`
- `use `await` / `async` (or a bare call) for actor methods, not `=``

**Example**
```koloq no-check
program example
import io

actor class Calc extends Actor {
    fn add(a : int32, b : int32) -> int32 { return a + b }
}

fn main() {
    var c = spawn<Calc>()
    var r : int32 = c.add(1, 2)
    io.println(cast<string>(r))
}
```
```text
example.kq:10:9: error[KQC-E299]: use `await` / `async` (or a bare call) for actor methods, not `=`
```
The other messages come from `t.cancelAllTimers()` written outside the actor, and from `self.scheduleOnce(label, 500)` where `label` is a variable.

**Fix.** Wait for a reply with `var r = await c.add(1, 2)` (or launch it with `async`). Call built-in operations on `self` from inside a handler, exposing a message if other code must trigger them. Name timers with a literal: `self.scheduleOnce("retry", 500)`.

---

## I.11 Modules, libraries, interfaces and other rules (KQC-E301–E379)

| Code | Meaning |
|---|---|
| [KQC-E301](#kqc-e301--library-not-found) | Library not found |
| [KQC-E302](#kqc-e302--sub-module-not-found) | Sub-module not found |
| [KQC-E303](#kqc-e303--library-unreadable) | Library unreadable |
| [KQC-E304](#kqc-e304--sub-module-of-the-module-being-built-has-no-object-file) | Sub-module of the module being built has no object file |
| [KQC-E305](#kqc-e305--struct-naming-itself-in-its-fields) | Struct naming itself in its fields |
| [KQC-E306](#kqc-e306--constraint-not-satisfied) | Constraint not satisfied |
| [KQC-E307](#kqc-e307--program-named-like-an-imported-module) | Program named like an imported module |
| [KQC-E308](#kqc-e308--dependency-of-another-major-version) | Dependency of another major version |
| [KQC-E309](#kqc-e309--default-value-calls-a-function) | Default value calls a function |
| [KQC-E310](#kqc-e310--capturing-lambda-as-a-native-callback) | Capturing lambda as a native callback |
| [KQC-E311](#kqc-e311--too-many-parameters) | Too many parameters |
| [KQC-E312](#kqc-e312--exported-declaration-names-a-private-type) | Exported declaration names a private type |
| [KQC-E313](#kqc-e313--family-of-types-written-as-a-type) | Family of types written as a type |
| [KQC-E314](#kqc-e314--invalid-array-size) | Invalid array size |
| [KQC-E315](#kqc-e315--invalid-import-alias) | Invalid import alias |
| [KQC-E316](#kqc-e316--module-named-by-its-own-name-under-an-alias) | Module named by its own name under an alias |
| [KQC-E317](#kqc-e317--parameters-on-the-function-a-program-starts-at) | Parameters on the function a program starts at |
| [KQC-E318](#kqc-e318--invalid-member-of-an-interface) | Invalid member of an interface |
| [KQC-E319](#kqc-e319--interface-method-not-implemented) | Interface method not implemented |
| [KQC-E320](#kqc-e320--class-and-interface-parents-mixed-up) | Class and interface parents mixed up |
| [KQC-E321](#kqc-e321--is-on-an-interface) | `is` on an interface |
| [KQC-E322](#kqc-e322--interface-created) | Interface created |
| [KQC-E323](#kqc-e323--super-on-an-interface) | `super` on an interface |
| [KQC-E324](#kqc-e324--not-portable-across-an-actor-interface) | Not portable across an actor interface |
| [KQC-E325](#kqc-e325--an-extension-on-an-interface-redefined) | An extension on an interface redefined |
| [KQC-E326](#kqc-e326--a-place-that-may-not-change-given-to-a-var-parameter) | A place that may not change given to a `var` parameter |
| [KQC-E327](#kqc-e327--a-transient-attribute-in-a-constructor) | A `transient` attribute in a constructor |
| [KQC-E328](#kqc-e328--clone-of-an-exclusive-class) | `clone` of an exclusive class |
| [KQC-E329](#kqc-e329--mov-of-an-object-a-stored-copy-still-names) | `mov` of an object a stored copy still names |
| [KQC-E330](#kqc-e330--an-explicit-method-called-on-its-class) | An explicit method called on its class |
| [KQC-E331](#kqc-e331--an-explicit-method-that-implements-nothing) | An explicit method that implements nothing |
| [KQC-E332](#kqc-e332--self-given-as-a-reference-to-an-actor) | `self` given as a reference to an actor |
| [KQC-E333](#kqc-e333--an-option-of-spawn-refused) | An option of `spawn` refused |
| [KQC-E334](#kqc-e334--a-future-or-an-iterator-across-an-actor-boundary) | A future or an iterator across an actor boundary |
| [KQC-E335](#kqc-e335--within-written-wrong) | `within` written wrong |
| [KQC-E336](#kqc-e336--a-signal-declared-wrong) | A signal declared wrong |
| [KQC-E337](#kqc-e337--a-method-that-receives-a-signal-written-wrong) | A method that receives a signal written wrong |
| [KQC-E338](#kqc-e338--a-generic-gives-its-type-parameter-to-one-that-is-not-exclusive) | A generic gives its type parameter to one that is not exclusive |
| [KQC-E339](#kqc-e339--an-emit-written-wrong) | An `emit` written wrong |
| [KQC-E340](#kqc-e340--a-subscribe-or-an-unsubscribe-written-wrong) | A `subscribe` or an `unsubscribe` written wrong |
| [KQC-E341](#kqc-e341--a-var-method-in-place-of-one-that-is-not) | A `var` method in place of one that is not |
| [KQC-E342](#kqc-e342--a-reply-call-written-wrong) | A reply call written wrong |
| [KQC-E343](#kqc-e343--an-extension-method-two-modules-give) | An extension method two modules give |
| [KQC-E344](#kqc-e344--a-var-variable-changes-a-protected-reference) | A `var` variable changes a protected reference |
| [KQC-E345](#kqc-e345--a-write-through-a-frozen-value) | A write through a frozen value |
| [KQC-E346](#kqc-e346--a-frozen-value-where-one-that-may-change-is-expected) | A frozen value where one that may change is expected |
| [KQC-E347](#kqc-e347--freeze-of-what-no-frozen-value-holds) | `freeze` of what no frozen value holds |
| [KQC-E349](#kqc-e349--an-extension-constrains-a-name-its-type-does-not-introduce) | An extension constrains a name its type does not introduce |
| [KQC-E350](#kqc-e350--an-actors-method-named-after-a-reserved-hook) | An actor's method named after a reserved hook |
| [KQC-E351](#kqc-e351--an-abstract-class-created) | An abstract class created |
| [KQC-E352](#kqc-e352--an-abstract-method-written-wrong) | An abstract method written wrong |
| [KQC-E353](#kqc-e353--an-abstract-method-left-without-a-redefinition) | An abstract method left without a redefinition |
| [KQC-E354](#kqc-e354--a-lambda-assigned-to-a-variable-it-calls) | A lambda assigned to a variable it calls |
| [KQC-E355](#kqc-e355--a-loop-label-unknown-or-taken) | A loop label unknown or taken |
| [KQC-E356](#kqc-e356--an-operator-in-the-wrong-shape) | An operator in the wrong shape |
| [KQC-E357](#kqc-e357--a-stream-returned-by-what-is-no-actor-method) | A stream returned by what is no actor method |
| [KQC-E358](#kqc-e358--a-stream-read-without-for-await-or-for-await-over-what-is-no-stream) | A stream read without `for await`, or `for await` over what is no stream |
| [KQC-E359](#kqc-e359--a-match-does-not-cover-every-member) | A match does not cover every member |
| [KQC-E361](#kqc-e361--the-branches-of-a-match-used-as-a-value-have-different-types) | The branches of a match used as a value have different types |
| [KQC-E362](#kqc-e362--a-case-written-twice-in-a-typedef) | A case written twice in a typedef |
| [KQC-E363](#kqc-e363--a-destructuring-of-another-size) | A destructuring of another size |
| [KQC-E364](#kqc-e364--a-destructuring-of-no-tuple-and-no-struct) | A destructuring of no tuple and no struct |
| [KQC-E365](#kqc-e365--a-lambda-assigns-a-variable-it-captured) | A lambda assigns a variable it captured |
| [KQC-E366](#kqc-e366--a-local-function-is-generic) | A local function is generic |
| [KQC-E367](#kqc-e367--what-using-holds-is-not-closeable) | What `using` holds is not Closeable |
| [KQC-E368](#kqc-e368--the-receiver-of--is-never-nil) | The receiver of `?.` is never nil |
| [KQC-E369](#kqc-e369--a-chain-with--of-a-type-never-nil-without-) | A chain with `?.` of a type never nil, without `??` |
| [KQC-E370](#kqc-e370--a-chain-with--assigned) | A chain with `?.` assigned |
| [KQC-E371](#kqc-e371--the-left-operand-of--is-never-nil) | The left operand of `??` is never nil |
| [KQC-E372](#kqc-e372--a-generic-typedef-named-without-its-types) | A generic typedef named without its types |
| [KQC-E373](#kqc-e373--a-generic-typedef-that-names-itself-with-other-types) | A generic typedef that names itself with other types |
| [KQC-E374](#kqc-e374--the-branches-of-a-try-used-as-a-value-have-different-types) | The branches of a try used as a value have different types |
| [KQC-E375](#kqc-e375--the-type-of-a-lambdas-parameter-is-known-from-nowhere) | The type of a lambda's parameter is known from nowhere |
| [KQC-E376](#kqc-e376--a-use-a-compilation-policy-refuses) | A use a compilation policy refuses |
| [KQC-E377](#kqc-e377--a-compilation-policy-that-is-not-valid) | A compilation policy that is not valid |
| [KQC-E378](#kqc-e378--a-field-of-a-var-copy-assigned-and-never-read) | A field of a `var` copy assigned and never read |
| [KQC-E379](#kqc-e379--a---bus-actor-that-cannot-be-written) | A `--bus-actor` that cannot be written |

### KQC-E301 — Library not found

An imported module has no compiled library (`.kqs` or `.kqd`) in any directory of the library path. The implicit form is reported when one of the modules every program imports automatically (such as `root`) cannot be found, which means the standard library directory is missing or misconfigured.

**Messages**
- `Unable to import module 'name': no library 'name.kqs' or 'name.kqd' on the library path`
- `Unable to import implicit module 'name': its library is not on the library path`
- `Unable to find the library 'nolib.kqs' this annotation requires: not on the library path` — a `#require` (spec 12.4).

**Example**
```koloq no-check
program example
import io
import geometry

fn main() {
    io.println("hi")
}
```
```text
example.kq:3:1: error[KQC-E301]: Unable to import module 'geometry': no library 'geometry.kqs' or 'geometry.kqd' on the library path
```

**Fix.** Check the module name, build the library first (`kqc -s src --kqs geometry`), and add the directory that holds it with `-l <dir>` (or `KOLOQ_LIB_DIR`). For the implicit form, point `KOLOQ_STD_LIB` / `--std-dir` at the standard library.

### KQC-E302 — Sub-module not found

The library of the first part of a dotted import was found, but it contains no sub-module of that name -- or the name is one of its symbols (a type, a function), which an import does not take: an import names a module, whose symbols are then named through it.

**Messages**
- `Sub-module 'module.sub' not found in module 'module'`
- `'module.T' is not a module but a symbol of module 'module': import 'module' and name it 'module.T'`

**Example**
```koloq no-check
program example
import io
import io.terminal

fn main() {
    io.println("hi")
}
```
```text
example.kq:3:1: error[KQC-E302]: Sub-module 'io.terminal' not found in module 'io'
```

**Fix.** Check the spelling against the module's documentation (here, for example, `import io.file`), or rebuild the library if the sub-module was added recently.

### KQC-E303 — Library unreadable

A file with the expected library name was found on the library path, but it could not be read as a Koloq library (it is corrupt, truncated, or not a library at all). The reason follows the colon.

**Messages**
- `Unable to import module 'name': 'reason'`

**Example**
With a text file named `geometry.kqs` in a directory given with `-l`:
```koloq no-check
program example
import io
import geometry

fn main() {
    io.println("hi")
}
```
```text
example.kq:3:1: error[KQC-E303]: Unable to import module 'geometry': invalid magic number: expected 'KQOF|KQEX|KQLB|KQDL', found 'not '
```

**Fix.** Rebuild the library with `kqc`, or remove the stray file from the library path.

### KQC-E304 — Sub-module of the module being built has no object file

While a module is built (`kqc -s src --kqs name`), its parts import each other from the objects compiled earlier in the same build. This error means the sub-module imported was not compiled: usually because it failed with errors of its own, reported just above.

**Messages**
- `Module 'module.sub' of 'module' has no object file (it failed to compile, or is not built yet)`

**Example**
`src/geom/shapes/shapes.kq`:
```koloq no-check
module geom.shapes

export fn area(w : int32, h : int32) -> int32 {
    return w * h + "x"
}
```
`src/geom/geom.kq`:
```koloq no-check
module geom
import geom.shapes

export fn square(side : int32) -> int32 {
    return geom.shapes.area(side, side)
}
```
```text
src/geom/shapes/shapes.kq:4:20: error[KQC-E210]: Invalid types for arithmetic operation
src/geom/geom.kq:2:1: error[KQC-E304]: Module 'geom.shapes' of 'geom' has no object file (it failed to compile, or is not built yet)
```

**Fix.** Fix the errors reported for the sub-module (here, `return w * h`); this error then disappears.

### KQC-E305 — Struct naming itself in its fields

A `struct` declaration cannot refer to itself in the type of one of its fields, not even through a pointer. Self-referential data is declared through a `typedef`.

**Messages**
- `A struct cannot name itself in its fields: name it through a typedef`

**Example**
```koloq no-check
program example
import io

struct Person {
    name : string,
    mother : pointer<struct Person>
}

fn main() {
    var p : struct Person = { name: "Ada", mother: nil }
    io.println(p.name)
}
```
```text
example.kq:6:14: error[KQC-E305]: A struct cannot name itself in its fields: name it through a typedef
```

**Fix.**
```koloq
import io

typedef TPerson struct {
    name : string,
    mother : pointer<TPerson>
}

fn main() {
    var p : TPerson = { name: "Ada", mother: nil }
    io.println(p.name)
}
```

### KQC-E306 — Constraint not satisfied

A type parameter of a generic struct, class, interface or typedef declares a constraint (`T is int32`, `T is int`, `T isfrom Comparable<T>`, §18.3.1, spec 15.9), and the type it is given does not satisfy it: it is neither that type, nor a member of that type family, nor a type that holds that interface. The error points where the type is given: the instance written in a declaration, a parent or a construction, or the types inferred for a construction (`Box(true)`, spec 3.13 rule 5). (A generic function given such a type reports `KQC-E260` instead.)

**Messages**
- `'type' does not satisfy the constraint of 'T'`, followed by the constraint for an interface (`: isfrom Ordered<Plain>`)
- the same, followed for a struct by why it does not hold the interface: `('Bag' does not hold Hashable: its field 'items' (array<int32>) does not)` or `('Point' declares == by an extension: give hash() there too)`

**Example**
```koloq no-check
program example
import io

struct Box<T is int> {
    value : T
}

fn main() {
    var b : struct Box<float64> = { value: 1.5 }
    io.println(cast<string>(b.value))
}
```
```text
example.kq:9:13: error[KQC-E306]: 'float64' does not satisfy the constraint of 'T'
```

**Fix.** Give the struct a type that satisfies the constraint (`struct Box<int32>`), or widen the constraint (`T is numeric`) if other types should be accepted.

### KQC-E307 — Program named like an imported module

A program shares one namespace with the modules it imports, so it cannot have the same name as one of them.

**Messages**
- `program 'name' imports the module 'name': a program can't share its name with a module it imports — rename the program`

**Example**
```koloq no-check
program io
import io

fn main() {
    io.println("hi")
}
```
```text
example.kq:2:1: error[KQC-E307]: program 'io' imports the module 'io': a program can't share its name with a module it imports — rename the program
```

**Fix.** Rename the program: `program hello`.

### KQC-E308 — Dependency of another major version

A library records the version of each package it was built against. This error means that, for one of those packages, the library found first on the library path has a different major version, which is not compatible.

**Messages**
- `'lib.kqs' was built against 'package' 'version', 'package' 'version' found first on the library path ('path'): another major version`

**Example**
With `geom.kqs` built against package `shapes` 1.0.0, and a `shapes.kqs` of version 2.0.0 in a directory placed first on the library path (`-l v2 -l libs`):
```koloq no-check
program example
import io
import geom

fn main() {
    io.println(cast<string>(geom.square(3)))
}
```
```text
example.kq:3:1: error[KQC-E308]: geom.kqs was built against shapes 1.0.0, shapes 2.0.0 found first on the library path (v2/shapes.kqs): another major version
```

**Fix.** Put a library of the expected major version first on the library path, or rebuild the dependent library (`geom`) against the version you use. `koloq` keeps these versions consistent for you.

### KQC-E309 — Default value calls a function

A parameter's default value must be constant: a literal, a constant, or an expression made of them. It cannot call a function.

**Messages**
- `A default value must be constant: it cannot call a function`

**Example**
```koloq no-check
program example
import io

fn base() -> int32 { return 10 }

fn scale(x : int32, factor : int32 = base()) -> int32 {
    return x * factor
}

fn main() {
    io.println(cast<string>(scale(3)))
}
```
```text
example.kq:6:38: error[KQC-E309]: A default value must be constant: it cannot call a function
```

**Fix.** Use a constant, or an overload that computes the value:
```koloq
const BASE : int32 = 10

fn scale(x : int32, factor : int32 = BASE) -> int32 {
    return x * factor
}
```

### KQC-E310 — Capturing lambda as a native callback

A native callback (`lang.ffi.callback`) is called by C code as a bare code address,
with no environment: a lambda that captures variables cannot be one. The lambda is
checked when it is written as the argument, or held by a local variable.

**Messages**
- `A lambda that captures variables cannot be a native callback: pass a function or a lambda that captures nothing`

**Example**
```koloq no-check
program example

import lang.ffi

fn main() {
    var bias : int32 = 5
    var cb = | args : array<lang.ffi.CValue> | -> lang.ffi.CValue { lang.ffi.cint(cast<int64>(bias), lang.ffi.CType.I32) }
    var p : lang.ffi.NativePtr = lang.ffi.callback(cb, lang.ffi.CType.I32, [lang.ffi.CType.I32])
}
```
```text
example.kq:8:54: error[KQC-E310]: A lambda that captures variables cannot be a native callback: pass a function or a lambda that captures nothing
```

**Fix.** Read what the callback needs from a module variable, so that the lambda
captures nothing:
```koloq
import lang.ffi

var bias : int32 = 5

fn main() {
    var cb = | args : array<lang.ffi.CValue> | -> lang.ffi.CValue { lang.ffi.cint(cast<int64>(bias), lang.ffi.CType.I32) }
    var p : lang.ffi.NativePtr = lang.ffi.callback(cb, lang.ffi.CType.I32, [lang.ffi.CType.I32])
}
```

### KQC-E311 — Too many parameters

A function takes at most 255 parameters; for a method or a constructor, `self` counts as
one. The run-time type information counts them on one byte.

**Messages**
- `A function cannot have more than 255 parameters`

**Example**
```koloq no-check
program example

fn mix(p0 : int8, p1 : int8, /* ... */ p255 : int8) -> int32 {
    return 0
}

fn main() {
}
```
```text
example.kq:3:1: error[KQC-E311]: A function cannot have more than 255 parameters
```

**Fix.** Group the values in a struct, a tuple or an array, and pass that instead.

### KQC-E312 — Exported declaration names a private type

A module exports a declaration that names a struct, an enum, a class or a typedef of the
module that is not exported: in the signature of a function, the fields of a struct, the
type of a variable, a constant or a typedef. A module that imports it could not name that
type. Reported once per type, where the exported declaration first writes it. The members
of an exported class do not count: a private type they name is exported with the class.

**Messages**
- `` <Struct|Enum|Class|Typedef> <name> is not exported, but `<declaration>`, exported, names it ``

**Example**
`src/shapes/shapes.kq`, built with `kqc -s src --kqs shapes`:
```koloq no-check
module shapes

struct Point {
    x : int32,
    y : int32
}

export fn origin() -> struct Point {
    var p : struct Point = { x : 0, y : 0 }
    return p
}
```
```text
src/shapes/shapes.kq:8:23: error[KQC-E312]: Struct Point is not exported, but `origin`, exported, names it
```

**Fix.** Export the type (`export struct Point { ... }`), or keep the declaration that
names it private.

### KQC-E313 — Family of types written as a type

A variable, an attribute of a class, a parameter, a result or a typedef is written with a
family of numbers (`int`, `float`, `signed`, `unsigned`, `numeric`), alone or inside its type
(`array<int>`, `fn(int)`). A family is what a test, a constraint or an extension may name
(`x is int`, `fn f<T is numeric>(a : T)`); a value has one of its types.

**Messages**
- `` '<family>' is a family of types, not a type: write one of its types (<types>) ``

**Example**
```koloq no-check
fn main() {
    var r : array<int> = []
}
```
```text
example.kq:2:13: error[KQC-E313]: 'int' is a family of types, not a type: write one of its types (int8, int16, int32, int64, uint8, uint16, uint32, uint64)
```

**Fix.** Write one of the family's types: `array<int32>`.

### KQC-E314 — Invalid array size

The size written in `array<T, N>` or `string<N>` is not a constant integer from 0 to
2147483647: a variable, a call, a negative number, or a size `len()` (an `int32`) cannot give.
A size is a literal, a `const`, a `val` of a module, or an operation on them; 0, or no size,
is the array that grows, or the `string` without a bound.

**Messages**
- `` The size of an array is a constant integer expression (a literal, a const, a val of a module) ``
- `` The size of a string is a constant integer that is not negative (a literal, a const, a val of a module) ``
- `` The size of an array cannot be negative: <n> ``
- `` The size of an array is at most 2147483647, what len() gives (an int32) ``

**Example**
```koloq no-check
fn main() {
    var n : int32 = 5
    var a : array<int32, n> = [1, 2, 3]
}
```
```text
example.kq:3:26: error[KQC-E314]: The size of an array is a constant integer expression (a literal, a const, a val of a module)
```

**Fix.** Give the size as a constant (`const N : int32 = 5`), or declare the array without a
size (`array<int32>`) when it is known only when the program runs.

### KQC-E315 — Invalid import alias

An import gives its module a name (`import m as a`, spec 12.2 rule 5) that cannot be given:
a name the file has already, a module imported twice, or a module imported implicitly.

**Messages**
- `'NAME' already names an import in this file: give the module another name` — also `a declaration`, `the program`, `the module itself`.
- `The module 'MODULE' is imported twice in this file: give it one name` — the module is imported with an alias and again, with or without one.
- `'MODULE' is imported implicitly, its symbols named without a prefix: it takes no alias` — `root`, `stdext`.

**Example**
```koloq no-check
program example

import io
import encoding.json as io

fn main() {
}
```
```text
example.kq:4:25: error[KQC-E315]: 'io' already names an import in this file: give the module another name
```

**Fix.** Choose another alias (`import encoding.json as json`), or import the module once.

### KQC-E316 — Module named by its own name under an alias

A file imports a module under an alias, and names it by its own name: in that file, the
module has the alias only.

**Messages**
- `The module 'MODULE' is imported as 'ALIAS' in this file: name it 'ALIAS'`

**Example**
```koloq no-check
program example

import encoding.json as json

fn main() {
    var v = encoding.json.parse("1")
}
```
```text
example.kq:6:22: error[KQC-E316]: The module 'encoding.json' is imported as 'json' in this file: name it 'json'
```

**Fix.** Write the alias: `json.parse("1")`.

---

### KQC-E317 — Parameters on the function a program starts at

The function a program starts at — `main`, or the one `kqc -e` names — declares a
parameter. Nothing calls that function: it is given nothing.

**Messages**
- `The function 'NAME' a program starts at takes no parameter: the arguments of the program are read with `os.args()``

**Example**
```koloq
program example

fn main(args : array<string>) -> int32 {
    return 0
}
```
```text
example.kq:3:9: error[KQC-E317]: The function 'main' a program starts at takes no parameter: the arguments of the program are read with `os.args()`
```

**Fix.** Declare `fn main()` and read the arguments with `os.args()` (`import os`).

### KQC-E318 — Invalid member of an interface

An interface holds methods and operators without a body, and nothing else (spec 15.1).

**Messages**
- `an interface holds methods and operators only: no field, constant or type`
- `an interface has no constructor: it is never created`
- `the method 'NAME' of an interface has no body: the classes that implement it give one`
- `the method 'NAME' of an interface is not static`
- `the method 'NAME' of an interface is public and virtual by rule: write it without a modifier`
- `the method 'NAME' of an interface has no type parameter of its own: give them to the interface`
- `an interface holds methods, operators and signals only: no field, constant or type`

**Example**
```koloq no-check
program example

interface Shape {
    fn area() -> int32 {
        return 0
    }
}

fn main() -> int32 {
    return 0
}
```
```text
example.kq:4:5: error[KQC-E318]: the method 'area' of an interface has no body: the classes that implement it give one
```

**Fix.** Write the method's signature only; a default behaviour built on the interface is an extension on it.

### KQC-E319 — Interface method not implemented

A class names an interface after `implements` and lacks one of its methods — or of the interfaces
it extends — under the same name, parameter types and result. A method of a class it extends counts.

An extension that says its type implements an interface (spec 15.11) gives each of its
methods and operators the same way; on a base type, the operators the language has on it
are given already.

**Messages**
- `class 'NAME' does not implement 'INTERFACE.METHOD(...)'` (an operator: `INTERFACE.operator_<(...)`)
- `'CLASS.METHOD' is not public: the method of an interface is public`
- `'CLASS.METHOD' is static: the method of an interface is held by a method of the instance`
- `the extension does not give 'INTERFACE.METHOD(...)', which it says its type implements`

**Example**
```koloq no-check
program example

interface Shape {
    fn area() -> int32
}

class Square implements Shape {
    fn init() {
        return
    }
}

fn main() -> int32 {
    return 0
}
```
```text
example.kq:7:1: error[KQC-E319]: class 'Square' does not implement 'Shape.area() -> int32'
```

**Fix.** Declare the method in the class, with the interface's parameter types and result.

### KQC-E320 — Class and interface parents mixed up

A class names its classes after `extends` and its interfaces after `implements`; an interface
extends interfaces only; a class does not implement two instances of one generic interface.

**Messages**
- `'NAME' is an interface: name it after `implements``
- `'NAME' is a class, not an interface: name it after `extends``
- `an interface extends interfaces only: 'NAME' is a class`
- `a class does not implement two instances of the interface 'NAME'`
- `the interface 'NAME' is named twice`
- `an actor class implements actor interfaces only: 'NAME' is an interface of objects`
- `an actor interface is implemented by an actor class only: 'NAME' is an actor interface`
- `an actor interface extends actor interfaces only: 'NAME' is not one`
- `an interface of objects extends interfaces of objects only: 'NAME' is not one`
- `'NAME' is not an interface: an extension implements interfaces only`
- `'NAME' is not an interface of objects: an extension implements interfaces of objects only`

**Example**
```koloq no-check
program example

interface Shape {
    fn area() -> int32
}

class Square extends Shape {
    fn init() {
        return
    }

    fn area() -> int32 {
        return 4
    }
}

fn main() -> int32 {
    return 0
}
```
```text
example.kq:7:22: error[KQC-E320]: 'Shape' is an interface: name it after `implements`
```

**Fix.** `class Square implements Shape`.

### KQC-E321 — `is` on an interface

`x is T` tests the exact class of the object; no object's class is an interface (spec 5).

**Messages**
- `'NAME' is an interface, the exact class of no object: write `isfrom NAME``

**Example**
```koloq no-check
program example

interface Shape {
    fn area() -> int32
}

class Square implements Shape {
    fn init() {
        return
    }

    fn area() -> int32 {
        return 4
    }
}

fn main() -> int32 {
    var s : Shape = Square()
    if s is Shape {
        return 1
    }
    return 0
}
```
```text
example.kq:19:13: error[KQC-E321]: 'Shape' is an interface, the exact class of no object: write `isfrom Shape`
```

**Fix.** `s isfrom Shape` tests whether the object holds the interface.

### KQC-E322 — Interface created

An interface has no constructor: an instance is one of a class that implements it.

**Messages**
- ``NAME` is an interface: create an instance of a class that implements it`
- ``NAME` is an actor interface: spawn an actor class that implements it`
- ``T` is a type parameter constrained by interfaces: it is never created, a value of it is given` (a body checked on its template, spec 15.9 rule 4)
- ``I` is a type parameter of the family `actor interface`: an actor interface is never spawned, spawn an actor class that implements it`

**Example**
```koloq no-check
program example

interface Shape {
    fn area() -> int32
}

fn main() -> int32 {
    var s : Shape = Shape()
    return 0
}
```
```text
example.kq:8:26: error[KQC-E322]: `Shape` is an interface: create an instance of a class that implements it
```

**Fix.** Create an instance of a class that implements the interface.

### KQC-E323 — `super` on an interface

`super` names a class a method's class extends; an interface holds no code to call.

**Messages**
- ``super` names no class here: an interface holds no code to call`

**Example**
```koloq no-check
program example

interface Shape {
    fn area() -> int32
}

class Square implements Shape {
    fn init() {
        return
    }

    fn area() -> int32 {
        return super.area()
    }
}

fn main() -> int32 {
    return 0
}
```
```text
example.kq:13:16: error[KQC-E323]: `super` names no class here: an interface holds no code to call
```

**Fix.** Write the method's body in the class: the interface only declares it.

### KQC-E324 — Not portable across an actor interface

The messages of an actor interface may leave the program: the parameters and the result of
each of its methods are of portable types, checked where the interface is declared (spec
15.7). A function value, a pointer, a `future`, an iterator, a reference to an actor
class other than `Actor` itself, or an object of an exclusive class (spec 8.15: it holds a resource of this
process) is refused, alone or inside an array, a map, a tuple, a variant, a struct or an object
-- a field of a class or of its parents, but a `transient` one, which is not copied. The same
table judges `clone`, `freeze` and `serialize` (spec 10.7).

**Messages**
- `the parameter 'NAME' of the actor interface method 'METHOD' is WHAT: a message of an actor interface carries portable values only`
- `the result of the actor interface method 'METHOD' is WHAT: a message of an actor interface carries portable values only`

**Example**
```koloq no-check
program example

actor interface Worker {
    fn run(job : fn() -> int32) -> int32
}

fn main() -> int32 {
    return 0
}
```
```text
example.kq:4:12: error[KQC-E324]: the parameter 'job' of the actor interface method 'run' is a function value: a message of an actor interface carries portable values only
```

**Fix.** Send data the receiver can act on (a name, an enum, a struct of values) instead
of code; an actor reference by an actor interface's type, or as `Actor`.

### KQC-E325 — An extension on an interface redefined

A class declares a method with the name, parameters and result of an extension visible on
an interface it holds (itself, through a class it extends, or through an interface that
extends it). Through the class its method would run, through the interface the extension:
one object, two behaviours (spec 15.5).

**Messages**
- ``CLASS.METHOD` has the signature of an extension on `INTERFACE`: an extension is not redefined; declare `METHOD` in the interface if classes must give their own`

**Example**
```koloq no-check
program example

interface Reader {
    fn read() -> string
}

extension<r : R isfrom Reader> {
    fn read_all() -> string {
        return r.read()
    }
}

class Own implements Reader {
    fn init() {
    }
    fn read() -> string {
        return "own"
    }
    fn read_all() -> string {
        return "mine"
    }
}

fn main() -> int32 {
    return 0
}
```
```text
example.kq:19:5: error[KQC-E325]: `Own.read_all` has the signature of an extension on `Reader`: an extension is not redefined; declare `read_all` in the interface if classes must give their own
```

**Fix.** Give the method another name, or declare it in the interface (its default body
in a base class beside it) if each class must give its own.

---

### KQC-E326 — A place that may not change given to a `var` parameter

A parameter declared `var` lets the function change what it is given: an element of an array, an entry of a map, a field of an instance. The argument must then be a place the caller may change (spec 4.1, 7.2). Refused: a `val` variable, a constant, a parameter that is not `var`, what is reached through a `val` attribute or through an element of a `val` array, and `self` in a method that is not `var` -- when the parameter's type holds references (an array, a map, an instance, a struct holding one). A value type (a number, a `string`, a struct of values) is copied, and may be given from anywhere. The rule holds across libraries: the metadata says which parameters are `var`.

**Messages**
- `'name' cannot be changed, and the parameter 'p' of 'f' is `var`: the function may change it -- <what to write>, or give a `clone``, where what to write is: `declare 'name' with `var``, `declare the parameter 'name' of 'g' `var``, `declare the attribute 'name' with `var``, `declare the method 'm' `var``, or, for a constant, `a constant is never changed`

**Example**
```koloq no-check
program example

fn fill(var xs : array<int32>) {
    xs[0] = 1
}

fn main() {
    val a : array<int32> = [0]
    fill(a)
}
```
```text
example.kq:9:10: error[KQC-E326]: 'a' cannot be changed, and the parameter 'xs' of 'fill' is `var`: the function may change it -- declare 'a' with `var`, or give a `clone`
```

**Fix.** Declare the place `var` if the function is meant to change it; give `clone a` if the caller's value must stay as it is; or, if the function does not change its parameter, remove `var` from it.

### KQC-E327 — A `transient` attribute in a constructor

A `transient` attribute is given by its initializer once the constructor's body has run, and again on every copy (spec 8.14). The constructor neither assigns nor reads it.

**Messages**
- `` 'name' is `transient`: the constructor neither gives nor reads it -- its initializer gives it, once the constructor's body has run ``

**Example**
```koloq no-check
program example

class Cache {
    val name : string
    transient var label : string = "cache of " + self.name

    fn init(name : string) {
        self.name = name
        self.label = name
    }
}

fn main() {
}
```
```text
example.kq:9:14: error[KQC-E327]: 'label' is `transient`: the constructor neither gives nor reads it -- its initializer gives it, once the constructor's body has run
```

**Fix.** Write what the attribute should hold in its initializer, which reads the other attributes; or remove `transient` if the copies should keep the value.

### KQC-E328 — `clone` of an exclusive class

An object of an exclusive class is never copied (spec 8.15, 10.2 rule 5): `clone` of a value that is one, or that holds one (a field, an array, a map, a struct), is refused. In a generic function or class, the copy is refused where its instance is made: in the generic, with a note at the call or the type that makes the instance; when the generic comes from a library, at that call or type.

**Messages**
- `` `clone` of 'CLASS', an exclusive class: its objects are never copied -- give it by `mov` `` (note: `in the instance 'NAME<TYPES>' this call makes`, `in the instance 'NAME<TYPES>' named here`)
- `` `clone` of 'CLASS', an exclusive class, in the instance 'NAME<TYPES>' this call makes: its objects are never copied -- give it by `mov` ``
- `` `clone` of 'CLASS', an exclusive class, in the instance 'NAME<TYPES>' named here: its objects are never copied -- give it by `mov` ``
- `` `freeze` of 'F', an exclusive class: its objects are never copied `` — chapter 139.

**Example**
```koloq no-check
program example

exclusive class Handle {
    var fd : int32

    fn init(fd : int32) {
        self.fd = fd
    }
}

fn main() {
    var h : Handle = Handle(3)
    var copy : Handle = clone h
}
```
```text
example.kq:13:25: error[KQC-E328]: `clone` of 'Handle', an exclusive class: its objects are never copied -- give it by `mov`
```

**Fix.** Keep one object and give it where it is needed: by `mov` to an actor, or as a reference to a function. To share a resource between actors, keep it in one actor and send that actor messages. A copy reached where the compiler cannot see the class (an interface, `lang.reflect.Any`) raises `CloneException` when the program runs.

### KQC-E329 — `mov` of an object a stored copy still names

`mov` gives an object of an exclusive class to an actor and empties the original (spec 10.3). When a copy of it was stored before -- in a field, an element of an array or a map, a global -- that place would still name the object, which the compiler cannot follow: the `mov` is refused. The rule follows the text of the function, not the path a run takes: a copy stored in one branch of an `if` refuses the `mov` after it.

**Messages**
- `` 'name' cannot be given by `mov`: a copy of it is stored in a field, an element or a global, which would still name the object -- give that place another value first `` (note: `the copy is stored here`)

**Example**
```koloq no-check
program example

exclusive class Handle {
    var fd : int32

    fn init(fd : int32) {
        self.fd = fd
    }
}

class Shelf {
    var kept : Handle

    fn init(h : Handle) {
        self.kept = h
    }
}

actor class Keeper {
    fn keep(h : Handle) {
    }
}

fn main() {
    var h : Handle = Handle(3)
    var shelf : Shelf = Shelf(Handle(1))
    shelf.kept = h
    var k = spawn<Keeper>()
    k.keep(mov h)
}
```
```text
example.kq:29:12: error[KQC-E329]: 'h' cannot be given by `mov`: a copy of it is stored in a field, an element or a global, which would still name the object -- give that place another value first
   note: example.kq:27:18: the copy is stored here
```

**Fix.** Give the place that holds the copy another value before the `mov` (`shelf.kept = Handle(0)`), or give the object by `mov` from that place's owner instead of keeping two names for it.

### KQC-E330 — An explicit method called on its class

A method written `fn I.m()` implements the method `m` of the interface `I` explicitly (spec 15.3, rule 6): it is reached through a value of the interface's type only. Called on a value of the class -- a variable, `self.m()`, `m()` alone in a method -- when the class has no method `m` of its own, the call is refused.

**Messages**
- `` 'Class' implements 'I.m' explicitly: call it through the interface (`var v : I = ...`, or `cast<I>(...)`) ``

**Example**
```koloq no-check
program example

import io

interface Right {
    fn total() -> int64
}

class Only implements Right {
    fn init() {
    }

    fn Right.total() -> int64 {
        return 2
    }
}

fn main() {
    var o : Only = Only()
    io.println("{o.total()}")
}
```
```text
example.kq:20:20: error[KQC-E330]: 'Only' implements 'Right.total' explicitly: call it through the interface (`var v : Right = ...`, or `cast<Right>(...)`)
```

**Fix.** Call it through the interface: `var r : Right = o` then `r.total()`, or `cast<Right>(o).total()` -- from inside the class, `cast<Right>(self).total()`. When the class needs the method under its own name too, give it an ordinary `fn total()`, and put the body both share in a private method.

### KQC-E331 — An explicit method that implements nothing

An explicit method (`fn I.m()`, spec 15.3, rule 7) implements a method of an interface its class implements, of the same name, parameter types and result, and is written without `private`, `protected`, `static` or `virtual`. An interface the class does not implement, a method the interface does not declare, other parameters or another result, a modifier written, or an explicit method in an interface: refused at the method.

**Messages**
- `` class 'Class' does not implement 'I': name it after `implements` ``
- `` 'I' is not an interface: an explicit method implements the method of an interface ``
- `` 'I' declares no method 'm' ``
- `` 'I' declares no method 'm' of these parameters and result ``
- `` the explicit method 'I.m' is written without an access, `static` or `virtual`: it is public, of the instance and virtual ``
- `` an interface declares no explicit method: 'I.m' is written in a class that implements 'I' ``

**Example**
```koloq no-check
program example

interface Right {
    fn total() -> int64
}

class Only implements Right {
    fn init() {
    }

    fn Right.total() -> int64 {
        return 2
    }

    fn Right.size() -> int32 {
        return 1
    }
}

fn main() {
}
```
```text
example.kq:15:5: error[KQC-E331]: 'Right' declares no method 'size'
```

**Fix.** Name a method the interface declares, with its parameters and result, in a class that names the interface after `implements`; write it without a modifier. A method of the class's own is written without the interface's name.

### KQC-E332 — `self` given as a reference to an actor

In a method of an actor class, `self` is the actor's object; a reference to the actor, which an actor interface or an actor class types, is `self()` (spec 11.1, 15.7 rule 5). `self` given where such a reference is wanted -- a variable, an argument, `cast` -- would make the actor send messages to an object that is not an actor, and is refused.

**Messages**
- `` `self` is the object of the actor, not a reference to it: write `self()` for a reference to this actor (its class `extends Actor`) ``

**Example**
```koloq no-check
program example

actor interface Counter {
    fn total() -> int64
}

actor class Cart extends Actor implements Counter {
    fn init() {
    }

    fn total() -> int64 {
        return 7
    }

    fn send() {
        var v : Counter = self
        v.total()
    }
}

fn main() {
}
```
```text
example.kq:16:27: error[KQC-E332]: `self` is the object of the actor, not a reference to it: write `self()` for a reference to this actor (its class `extends Actor`)
```

**Fix.** Write `var v : Counter = self()`: the actor's class extends `Actor`, which gives `self()`. A message sent through it reaches the actor's queue; `await` on it waits for the actor itself and raises `ActorException`.

### KQC-E333 — An option of `spawn` refused

`spawn<T>(...)` takes, after its arguments, the options `pool:` and `name:` (spec 11.2 rule
3), each once, each a string. Another word, an option written twice, or a value that is not a
string is refused.

**Messages**
- `` `WORD:` is no option of spawn: its options are `pool:` and `name:` ``
- `` the option `WORD:` of spawn is given twice ``
- `` the value of the option `WORD:` of spawn must be a string ``

**Example**
```koloq no-check
program example

actor class Worker extends Actor {
    fn run() -> int32 {
        return 1
    }
}

fn main() {
    val w = spawn<Worker>(node: "edge-04")
}
```
```text
example.kq:10:27: error[KQC-E333]: `node:` is no option of spawn: its options are `pool:` and `name:`
```

**Fix.** Write the pool with `pool:` and the actor's name with `name:`; give each once, as a
string (`name: "worker-" + cast<string>(i)`).

### KQC-E334 — A future or an iterator across an actor boundary

A `future` is waited for by the actor that made it, and an iterator walks the heap it was
made in: neither crosses an actor boundary (spec 11.5 rule 6). Given to an actor, returned
by one of its handlers, or given to `spawn<T>(...)`, alone or inside an array, a map, a
tuple, a variant, a struct or an attribute of an object (its own or inherited, not a
`transient` one), it is refused.

**Messages**
- `WHAT cannot be given to an actor: a future, a stream or an iterator crosses no actor boundary`
- `WHAT cannot be returned from an actor handler: a future, a stream or an iterator crosses no actor boundary`
- `WHAT cannot be given to spawn<T>(...): a future, a stream or an iterator crosses no actor boundary`

`WHAT` names where it is: `a future`, `an array holding a future`, `an object holding a future`.

**Example**
```koloq no-check
program example

actor class Worker extends Actor {
    fn v() -> int32 {
        return 1
    }
    fn take(f : future<int32>) -> int32 {
        return 0
    }
}

fn main() {
    val w = spawn<Worker>()
    var f = async w.v()
    var r : int32 = await w.take(f)
}
```
```text
example.kq:15:27: error[KQC-E334]: a future cannot be given to an actor: a future, a stream or an iterator crosses no actor boundary
```

**Fix.** Await the future and send its value; collect what the iterator yields into an
array and send the array.

### KQC-E335 — `within` written wrong

`within <ms>` bounds one `await` of an actor call or of a future by a number of milliseconds
(spec 11.8 rule 4), or the reply of an `async … replyto` (rule 5). It is refused after an
`async` without `replyto` (the future is bounded where it is awaited), after `all_responses` or `first_response` (they take their own time limit), with a
limit that is not an integer, or with a negative constant.

**Messages**
- `` `within` bounds an `await`: an `async` call is bounded where its future is awaited (`await f within <ms>`) ``
- `` `within` bounds the wait of an actor call or of a future; `all_responses` and `first_response` take their own time limit ``
- `` the time limit of `within` is an integer of milliseconds ``
- `` the time limit of `within` is negative ``

The same limits apply to the `within` of a `for await` (spec 11.15), which bounds each wait for a value.

**Example**
```koloq no-check
program example

actor class Worker extends Actor {
    fn v() -> int32 {
        return 1
    }
}

fn main() {
    val w = spawn<Worker>()
    var f = async w.v() within 100
}
```
```text
example.kq:11:32: error[KQC-E335]: `within` bounds an `await`: an `async` call is bounded where its future is awaited (`await f within <ms>`)
```

**Fix.** Bound the wait where the future is awaited: `var r = await f within 100`.

### KQC-E336 — A signal declared wrong

A signal is a signature, declared by an actor class or an actor interface (spec 11.13 rule
1): one name in its type and the types it extends, no modifier, and parameters without a
default value. A parameter whose type does not cross between actors is `KQC-E324`.

**Messages**
- `the signal 'name' is declared in a class that is no actor: an actor class or an actor interface declares signals`
- `the signal 'name' is declared twice: a signal has one declaration, never overloaded`
- `the signal 'name' is declared by a type 'Class' extends: a subclass inherits a signal, it does not declare it again`
- ``the signal 'name' has the name of a member of 'Class': `subscribe` and `emit` would not know which``
- ``the parameter 'p' of the signal 'name' has no default value: every subscriber receives what `emit` gives``
- `the signal 'name' has no modifier: a signal is public, and a subclass inherits it without redefining it`
- `` the method 'changed' has the name of the signal 'changed' that 'PlayerApi' declares: `subscribe` and `emit` would not know which ``

**Example**
```koloq no-check
program example

class Source {
    signal changed()

    fn init() {
    }
}

fn main() {
}
```
```text
example.kq:4:5: error[KQC-E336]: the signal 'changed' is declared in a class that is no actor: an actor class or an actor interface declares signals
```

**Fix.** Declare the signal in an actor class (`actor class Source extends Actor`) or an
actor interface.

### KQC-E337 — A method that receives a signal written wrong

`handles Type.signal, ...` after the parameters of a method of an actor class makes it
receive those signals (spec 11.13 rule 2): it returns nothing, takes the parameters of the
signal, is not static, and a class has one method per signal.

**Messages**
- `the method 'm' receives signals in a class that is no actor class: only an actor receives a signal`
- `the method 'm' is static and receives a signal: a signal arrives to an actor, not to its class`
- `the method 'm' that receives a signal returns nothing: no one waits for it`
- `the method 'm' does not take the parameters of the signal 'name': a method receives the signals of its own parameters`
- `the signal 'name' is received by two methods of 'Class', 'a' and 'b': a class has one method per signal`
- `'Type' is no actor class or actor interface: a signal is declared by one`
- `'Type' declares no signal 'name'`

**Example**
```koloq no-check
program example

actor interface PlayerApi {
    signal trackChanged(track : string)
}

actor class Display extends Actor {
    fn show(track : string) handles PlayerApi.trackChanged -> int32 {
        return 0
    }
}

fn main() {
}
```
```text
example.kq:8:63: error[KQC-E337]: the method 'show' that receives a signal returns nothing: no one waits for it
```

**Fix.** Remove the result: a signal is told, no one waits for an answer.

### KQC-E338 — A generic gives its type parameter to one that is not exclusive

A type parameter constrained `<T is not exclusive>` takes no type that holds an exclusive
class (spec 3.13 rule 2). A generic function that gives one of its own type parameters to
such a parameter -- written (`keep<T>(x)`), inferred from an argument (`keep(x)`), or
naming a generic class (`Box<T>`) -- declares the constraint itself: otherwise an instance
made for an exclusive class would copy it. The compiler refuses the generic where it is
declared, before any call makes an instance.

**Message**
- `'T' of 'g' is given to 'f', whose type parameter is not exclusive: declare it so on 'g' -- `<T is not exclusive>``

**Example**
```koloq no-check
program example

fn keep<T is not exclusive>(x : T) -> T {
    return x
}

fn give<T>(x : T) -> T {
    return keep<T>(x)
}

fn main() {
}
```
```text
example.kq:8:16: error[KQC-E338]: 'T' of 'give' is given to 'keep', whose type parameter is not exclusive: declare it so on 'give' -- `<T is not exclusive>`
```

**Fix.** Declare the constraint on the generic that gives its parameter on:
`fn give<T is not exclusive>(x : T) -> T`.

### KQC-E339 — An `emit` written wrong

`emit name(args)` or `emit Type.name(args)`, in a method of an actor class, emits a signal
its class declares or inherits (spec 11.13 rule 3). Each subscriber receives its own copy
of the arguments: a reference argument is written `clone`, and `mov` is refused.

**Messages**
- ``` `emit Type.name` is written outside an actor: an actor class emits its signals in its methods ```
- ``two types of 'Class' declare a signal 'name': name it with its type, `emit Type.name(...)` ``
- `'Class' does not hold 'Type': an actor emits the signals of its own types`
- `'Class' has no signal 'name': an actor emits the signals its class declares or inherits`
- `the signal 'name' takes 1 argument(s), 2 given`
- ``` `mov` gives a value to one actor, and a signal goes to every subscriber: give `clone p`, or a literal ```
- ``the argument 'p' of the signal 'name' is a reference: write `clone` before it, or give a literal -- every subscriber receives its own copy``

**Example**
```koloq no-check
program example

actor interface ListApi {
    fn add(item : string)
    signal changed(items : array<string>)
}

actor class List extends Actor implements ListApi {
    var items : array<string> = []

    fn add(item : string) var {
        self.items.append(item)
        emit changed(self.items)
    }
}

fn main() {
}
```
```text
example.kq:13:22: error[KQC-E339]: the argument 'items' of the signal 'changed' is a reference: write `clone` before it, or give a literal -- every subscriber receives its own copy
```

**Fix.** `emit changed(clone self.items)`.

### KQC-E340 — A `subscribe` or an `unsubscribe` written wrong

In a method of an actor class, `subscribe r.name` listens to the actor `r`, and `subscribe
Type.name from "name:<name>"` to the actor the program names so (spec 11.13 rule 4); the
subscriber's class has a method that receives the signal. `unsubscribe` takes the same
forms. A string computed when the program runs with a prefix other than `name:` raises
`ActorException` there.

**Messages**
- ``` `subscribe` is written outside an actor: the actor whose method runs is the subscriber ```
- ``` `subscribe Type.name` names a signal by its type: say which actor emits it, `from "name:player"`, or listen to a reference, `p.name` ```
- ``` `from` takes a string: the name of an actor of the program, `"name:player"` ```
- ``` 'text' names no actor: the form is `"name:<name>"`, the name of an actor of the program ```
- ``` `subscribe` listens to an actor: the operand before `.name` is no actor reference; a type is followed by `from` ```
- `'Type' has no signal 'name'`
- ``'Class' has no method that receives 'Type.name': mark one `handles Type.name` ``
- `` before `from`, `subscribe` names a signal by its type: `subscribe PlayerApi.changed from "name:player"` `` — the same for `unsubscribe`.

**Example**
```koloq no-check
program example

actor interface PlayerApi {
    signal trackChanged(track : string)
    signal stopped()
}

actor class Display extends Actor {
    fn show(track : string) handles PlayerApi.trackChanged var {
    }

    fn watch(p : PlayerApi) var {
        subscribe p.stopped
    }
}

fn main() {
}
```
```text
example.kq:13:21: error[KQC-E340]: 'Display' has no method that receives 'PlayerApi.stopped': mark one `handles PlayerApi.stopped`
```

**Fix.** Add a method that receives it: `fn clear() handles PlayerApi.stopped var { ... }`.

### KQC-E341 — A `var` method in place of one that is not

A method declared `var` implements an interface method, or redefines a virtual method, that
is not `var` (spec 15.3 rule 11, 8.8 rule 3a). A call through the interface or the base, on a
value the caller may not change, would reach a method that changes it. The inverse is allowed:
a method that changes nothing implements or redefines a `var` one. The methods of an actor
are messages, and are not concerned.

**Messages**
- `'Class.m' is declared `var` and implements 'Interface.m', which is not: a call through the interface would change a value it may not change`
- `'Class.m' is declared `var` and redefines 'Base.m', which is not: a call through the base would change a value it may not change`

**Example**
```koloq no-check
program example

interface Counter {
    fn next() -> int32
}

class Steps implements Counter {
    private var n : int32 = 0

    fn init() {
    }

    fn next() var -> int32 {
        self.n += 1
        return self.n
    }
}

fn main() {
}
```
```text
example.kq:13:5: error[KQC-E341]: 'Steps.next' is declared `var` and implements 'Counter.next', which is not: a call through the interface would change a value it may not change
```

**Fix.** When the object changes, the interface says so: `fn next() var -> int32` in
`Counter`. When it need not change, the method drops its `var`.

### KQC-E342 — A reply call written wrong

A reply call, `async a.m(x) [within <ms>] replyto self.k`, sends a message whose reply comes
back to this actor as a message to its method `k` (spec 11.3 rule 7, 11.4 rule 6). It is a
statement written in a method of an actor class; the call after `async` is a message to
another actor; `k` is a method of the caller's class or of a parent, not static, returning
nothing, whose one parameter is `future<T>`, `T` what the handler returns. A handler that
returns nothing has no reply to send: Koloq has no `void`, and there is no `future<void>`.

**Messages**
- ``a reply call is written in a method of an actor class, to which its reply comes as a message: not in `main`, a function, a constructor, a static method or a method of an ordinary class``
- `` `async a.m(x) replyto self.k` is a statement: it gives no value, its future goes to the method `k` ``
- `` `replyto` follows an `async` call: `async a.m(x) replyto self.k` ``
- ``a reply call sends a message: the call after `async` is a method called on a reference to an actor``
- ``a reply call sends a message: `self.m()` is a direct call; send it to a reference: `var me = self()`, then `async me.m() replyto self.k` ``
- `` `replyto` names a method of this actor, which receives the reply: `replyto self.k` ``
- `'k' is not a method of the actor class 'C' or of its parents`
- `the method 'k' that receives the reply is not static: the reply comes to this actor`
- ``the method 'k' that receives the reply returns nothing and takes one parameter, `future<T>` ``
- ``the message replies nothing, so its reply call has nothing to send: have the handler return a value -- its result, or a `bool` for its end -- and `await f` in the reply method gives it, or raises the handler's exception``

**Example**
```koloq no-check
program example

actor class Store extends Actor {
    fn load(key : string) -> int32 {
        return key.len()
    }
}

actor class Client extends Actor {
    fn start(s : Store) {
        async s.load("k") replyto self.loaded
    }

    fn loaded(f : future<string>) {
    }
}

fn main() {
}
```
```text
example.kq:11:35: error[KQC-E342]: the method 'loaded' that receives the reply returns nothing and takes one parameter, `future<int32>`
```

**Fix.** Give `k` the parameter the message's result asks for: `fn loaded(f : future<int32>)`,
then `var n : int32 = await f` in its body. To keep a future and await it where the call is
made, use `var f = async s.load("k")` instead. For a handler that returns nothing, have it return a
value, a `bool` for its end: `fn save(v : int32) -> bool`, and `fn saved(f : future<bool>)`
receives its end, or raises its exception at `_ = await f`.

### KQC-E343 — An extension method two modules give

Two extensions give a type the same method -- the same name, the same parameter types --
and neither is the unit's own: two modules the unit imports, or a module and the language
itself (the methods every program has without an import: `hash()` of `string`, `abs()` of
the numbers...). Importing both is not an error; a call that names neither is: the
compiler does not choose (spec 7.7 rule 6). An imported module does not win over the
language either. The message names who gives the method and the qualified forms that
choose one (spec 7.7 rule 7): the module, or the name of the value's type for the
language's, then the method with the value first.

**Messages**
- `` `m(types)` on type is given by module a and by module b: write `a.m(x)` or `b.m(x)` ``
- `` `m(types)` on type is given by the language and by module a: write `type.m(x)` or `a.m(x)` ``

**Example**
Two libraries, `loud` and `shouty`, each declare
`export extension<s : S is string> { fn shout() -> string { ... } }`. A program imports both:
```koloq no-check
program example
import io
import loud
import shouty

fn main() {
    var s : string = "hi"
    io.println(s.shout())
}
```
```text
example.kq:8:18: error[KQC-E343]: `shout()` on string is given by module loud and by module shouty: write `loud.shout(x)` or `shouty.shout(x)`
```
A library `digest` declares `export extension<s : S is string> { fn hash() -> uint64 { ... } }`,
and the language gives every `string` a `hash()`:
```koloq no-check
program example
import io
import digest

fn main() {
    var s : string = "hi"
    io.println(s.hash().to_string())
}
```
```text
example.kq:7:18: error[KQC-E343]: `hash()` on string is given by the language and by module digest: write `string.hash(x)` or `digest.hash(x)`
```

**Fix.** Write the qualified form of the one meant: `loud.shout(s)`, `string.hash(s)`,
`digest.hash(s)`. A unit that declares the method itself calls its own (`KQC-W005`).

### KQC-E344 — A `var` variable changes a protected reference

`var x = p` gives the object `p` holds a second name; it does not copy it. When `p` is a
parameter that is not `var`, a `val`, a `val` attribute or `self` in a method that is not
`var`, and its type holds references (an instance of a class that is not an actor, a map, a
struct, a tuple or a variant holding one), the object is protected: changing it through `x`
-- a field assigned, a `var` method called, `x` given to a `var` parameter -- would change
what the caller was told would not change (spec 4.1 rule 2, 7.2 rule 6). The compiler
follows each function on its own, in the order its statements are written; a variable given
another value no longer holds the object, a `clone` is a fresh one. The message names the
variable, where its object came from, the change, and the two ways out.

**Messages**
- ``'x' holds what the caller gave to 'p', a parameter of 'f' that is not `var`, and changes it: <change>. Either declare the parameter `var p`, or take a copy -- `var x = clone p` ``
- ``'x' holds what the `val` 'p' holds, and changes it: <change>. Either declare 'p' with `var`, or take a copy -- `var x = clone p` ``
- ``'x' holds what the `val` attribute 'a' holds, and changes it: <change>. Either declare the attribute 'a' with `var`, or take a copy -- `var x = clone self.a` ``
- ``'x' holds `self` in 'm', a method that is not `var`, and changes it: <change>. Either declare the method 'm' `var`, or take a copy -- `var x = clone self` ``
- ``'x' holds an element of `self` in 'm', a method that is not `var`, and changes it: <change>. Either declare the method 'm' `var`, or take a copy with `clone` ``

where `<change>` is `its field 'f' is assigned`, `an element of it is assigned`, ``the `var` method 'm' is called on it`` or ``it is given to the `var` parameter 'q' of 'g'``.

**Example**
```koloq no-check
program example

class Box {
    var v : int32 = 0

    fn init() {}
}

fn reset(b : Box) {
    var x : Box = b
    x.v = 0
}

fn main() {
}
```
```text
example.kq:11:9: error[KQC-E344]: 'x' holds what the caller gave to 'b', a parameter of 'reset' that is not `var`, and changes it: its field 'v' is assigned. Either declare the parameter `var b`, or take a copy -- `var x = clone b`
```

**Fix.** When the function is meant to change the caller's object, declare it so: `fn
reset(var b : Box)` -- its callers then give a `var` (`KQC-E326`). When the caller's object
must stay as it is, change a copy: `var x : Box = clone b`.

### KQC-E345 — A write through a frozen value

A frozen value (spec 10.6) is read-only: it lives in a sealed region every actor of the process
reads. Through a value of type `frozen T` -- or what is read through one: a field, an element,
the variable of a loop over it, what a method of it returns -- a field or an element is not
assigned, a `var` method is not called, and the value is not given to a `var` parameter.

**Messages**
- ``A frozen value is read-only: this writes into one, reached through 'x' -- write into a `clone` of it``
- ``A frozen value is read-only: 'm' is a `var` method, which changes its receiver -- call it on a `clone` ``
- ``A frozen value is read-only: argument #n of 'f' is one, and its parameter 'p' is `var`: the function may change it -- give a `clone` ``

**Example**
```koloq no-check
program example

fn main() {
    var counts : frozen map<string, int64> = freeze {"a": 1}
    counts["b"] = 2
}
```
```text
example.kq:5:17: error[KQC-E345]: A frozen value is read-only: this writes into one, reached through 'counts' -- write into a `clone` of it
```

**Fix.** Change a copy: `var mine : map<string, int64> = clone counts`, then `mine["b"] = 2`;
freeze the result again when every actor should read it.

### KQC-E346 — A frozen value where one that may change is expected

A value of type `frozen T` goes only where `frozen` is written: given to a parameter of type
`T`, the function could change it (spec 10.6 rule 4). The compiler says so where the call
would otherwise match no function, and where a frozen value is assigned to a place of `T`.

**Messages**
- ``A frozen value goes only where `frozen` is written: argument #n of 'f' is one, and its parameter 'p' is `T` -- give a `clone`, or declare the parameter `frozen` ``
- ``A frozen value goes only where `frozen T` is written -- give a `clone` for a value that may change``

**Example**
```koloq no-check
program example

fn total(xs : array<int64>) -> int64 {
    var s : int64 = 0
    for var x in xs {
        s = s + x
    }
    return s
}

fn main() {
    var xs : frozen array<int64> = freeze [1, 2, 3]
    var n : int64 = total(xs)
}
```
```text
example.kq:13:26: error[KQC-E346]: A frozen value goes only where `frozen` is written: argument #1 of 'total' is one, and its parameter 'xs' is `array<int64>` -- give a `clone`, or declare the parameter `frozen`
```

**Fix.** A function that only reads declares its parameter `frozen`: `fn total(xs : frozen
array<int64>)`. A function that changes its argument takes a copy: `total(clone xs)`.

### KQC-E347 — `freeze` of what no frozen value holds

The actors of the process share a frozen value, which holds data only: an actor reference, a
function value, a `future`, a pointer or an iterator is refused, and `freeze` of a type that
holds one is refused (spec 10.6 rule 5). A `transient` field counts: `freeze` evaluates its
initializer again and freezes what it gives, so an object of an exclusive class there is
refused too. The message names the field that holds it. The virtual machine refuses what the
declared types do not show -- a subclass that holds one -- with `FrozenException`.

**Messages**
- ``` `freeze` of a value that holds an actor, held by `C.f`: the actors of the process share a frozen value, which holds data only ```
- ``` `freeze` of a value that holds a function value, held by `C.f`: ... ```

**Example**
```koloq no-check
program example

actor class Worker extends Actor {
    fn init() {
    }
}

class Team {
    var lead : Worker
    fn init(lead : Worker) {
        self.lead = lead
    }
}

fn main() {
    var team : frozen Team = freeze Team(spawn<Worker>())
}
```
```text
example.kq:16:30: error[KQC-E347]: `freeze` of a value that holds an actor, held by `Team.lead`: the actors of the process share a frozen value, which holds data only
```

**Fix.** Freeze the data alone, and keep the actor (or the function) beside it: a field
`transient` is given by its initializer when the value is frozen, so it holds nothing frozen.

### KQC-E349 — An extension constrains a name its type does not introduce

An extension constrains the type parameters its extended type introduces -- `T` of
`array<T>`, `K` and `V` of `map<K, V>` -- and no other name (spec 7.7 rule 9).

**Message**
- `'U' is not a type parameter of the extended type: an extension constrains only the ones its type introduces (...); this one introduces T`

**Example**
```koloq no-check
program example

extension<a : A isfrom array<T>, U isfrom Equatable<U>> {
    fn first_of() -> T {
        return a[0]
    }
}
```
```text
example.kq:3:34: error[KQC-E349]: 'U' is not a type parameter of the extended type: an extension constrains only the ones its type introduces (`T` of `array<T>`, `K` and `V` of `map<K, V>`); this one introduces T
```

**Fix.** Name the parameter of the extended type: `extension<a : A isfrom array<T>, T isfrom Equatable<T>>`.

### KQC-E350 — An actor's method named after a reserved hook

`onUpgrade` and `onSignal` are hooks of the actors that a later version declares, with
types this one does not have. An actor class or an actor interface does not name a method
after them, so that declaring the hooks breaks no program (spec 11.6 rule 1 bis).

**Message**
- `'onUpgrade' is reserved for a hook of the actors that a later version declares: name this method otherwise`

**Example**
```koloq no-check
program example

actor class Cart extends Actor {
    fn init() {
    }
    fn onUpgrade(from_version : string) var {
    }
}
```
```text
example.kq:6:5: error[KQC-E350]: 'onUpgrade' is reserved for a hook of the actors that a later version declares: name this method otherwise
```

**Fix.** Give the method another name.

### KQC-E351 — An abstract class created

An abstract class is never created (spec 8.16 rule 1): one of its subclasses is. `spawn<A>()`
of an abstract actor class is refused the same way.

**Messages**
- `'Shape' is abstract: create one of its subclasses`
- `'Worker' is abstract: spawn one of its subclasses`

**Example**
```koloq no-check
program example

abstract class Shape {
    abstract fn area() -> float64
}

fn main() {
    val s : Shape = Shape()
}
```
```text
example.kq:8:26: error[KQC-E351]: 'Shape' is abstract: create one of its subclasses
```

**Fix.** Create an instance of a subclass that redefines the abstract methods.

### KQC-E352 — An abstract method written wrong

An abstract method is a signature without a body, in an abstract class, that a subclass
redefines (spec 8.16 rule 2).

**Messages**
- `the abstract method 'area' has no body: a subclass gives it, with `override``
- `the abstract method 'area' is neither `static` nor `private`: a subclass redefines it`
- `the abstract method 'area' is in 'Shape', which is not abstract: write 'abstract class Shape'`
- `the method 'area' of an interface has no body already: write it without `abstract``

**Example**
```koloq no-check
program example

class Shape {
    fn init() {
    }
    abstract fn area() -> float64
}
```
```text
example.kq:6:14: error[KQC-E352]: the abstract method 'area' is in 'Shape', which is not abstract: write 'abstract class Shape'
```

**Fix.** Write the class `abstract`, or give the method its body and drop `abstract`.

### KQC-E353 — An abstract method left without a redefinition

A class that is not abstract redefines every abstract method it inherits (spec 8.16 rule 3).

**Message**
- `'Square' does not redefine the abstract method 'area' of 'Shape': redefine it, or write 'abstract class Square'`

**Example**
```koloq no-check
program example

abstract class Shape {
    abstract fn area() -> float64
}

class Square extends Shape {
    fn init() {
    }
}
```
```text
example.kq:7:1: error[KQC-E353]: 'Square' does not redefine the abstract method 'area' of 'Shape': redefine it, or write 'abstract class Square'
```

**Fix.** Redefine the method with `override`, or write the class `abstract`.

### KQC-E354 — A lambda assigned to a variable it calls

A lambda captures by value when it is evaluated, before the assignment (spec 7.5 rule 3 bis):
assigned to a variable it reads, it would hold that variable's previous value, not itself.

**Message**
- `the lambda reads 'fact', the variable it is assigned to: it captures the value 'fact' holds before this assignment, not itself; write a function to recurse`

**Example**
```koloq no-check
program example

fn main() {
    var fact : fn(int32) -> int32
    fact = | n : int32 | -> int32 { n <= 1 ? 1 : n * fact(n - 1) }
}
```
```text
example.kq:5:12: error[KQC-E354]: the lambda reads 'fact', the variable it is assigned to: it captures the value 'fact' holds before this assignment, not itself; write a function to recurse
```

**Fix.** Write a function, which can call itself, and give it where a function value is needed.

### KQC-E355 — A loop label unknown or taken

A `break name` or `continue name` names a label no loop around it has, or a loop is labelled
like a loop around it (spec 6.6 rule 1 bis).

**Messages**
- `no loop labelled 'name' encloses this break` (or `this continue`)
- `a loop around this one is labelled 'name' already`

**Example**
```koloq no-check
program example

fn main() {
    outer: for var i in 0..3 {
        for var j in 0..3 {
            break inner
        }
    }
}
```
```text
example.kq:6:13: error[KQC-E355]: no loop labelled 'inner' encloses this break
```

**Fix.** Name a loop that encloses the statement, or give the inner loop another label.

### KQC-E356 — An operator in the wrong shape

An operator is declared with parameters or a result its kind does not take (spec 8.9 rules 6 to 8).

**Messages**
- `operator string takes no parameter and returns a string: `operator string () -> string``
- `a unary operator takes no parameter and returns a value: `operator ~ () -> T`` (also `-`)
- `a bitwise or shift operator takes one parameter and returns a value: `operator & (o : T) -> R``
- `the indexer takes its indices and returns the value read: `operator [] (i : K) -> V``
- `the indexer that writes takes its indices then the value, returns nothing, and changes its object: `operator []= (i : K, v : V) var``

**Example**
```koloq no-check
program example

class Label {
    fn init() { }
    operator string (width : int32) -> string { return "label" }
}
```
```text
example.kq:5:5: error[KQC-E356]: operator string takes no parameter and returns a string: `operator string () -> string`
```

**Fix.** Write `operator string () -> string`, and give a width with a format specifier where
the text is used (`"{label:>10}"`).

### KQC-E357 — A stream returned by what is no actor method

`stream<T>` is the result of a method of an actor class only: the values of a stream come
from an actor's own run (spec 11.15). A function, a method of an ordinary class or a lambda
does not return one.

**Messages**
- `` `stream<T>` is the result of an actor class's method only ``

**Example**
```koloq no-check
program example

fn numbers() -> stream<int32> {
}
```
```text
example.kq:3:17: error[KQC-E357]: `stream<T>` is the result of an actor class's method only
```

**Fix.** Give the values from a method of an actor class (`actor class Feed extends Actor`),
or return an `iterator<T>` from a generator when no actor is needed.

### KQC-E358 — A stream read without `for await`, or `for await` over what is no stream

`for await` reads a stream, each value waited for; a stream is read with `for await` only
(spec 6.4 rule 6, 11.15).

**Messages**
- `` `for await` reads a stream; TYPE is no stream (an array or a list is read with `for var v in ...`) ``
- `` a stream is read with `for await var v in s`, each value waited for ``

**Example**
```koloq no-check
program example
import io

fn main() {
    val xs : array<int32> = [1, 2]
    for await var v in xs {
        io.println("{v}")
    }
}
```
```text
example.kq:6:24: error[KQC-E358]: `for await` reads a stream; array<int32> is no stream (an array or a list is read with `for var v in ...`)
```

**Fix.** Read an array, a list or an iterator with `for var v in ...`, a stream with
`for await var v in ...`.

### KQC-E359 — A match does not cover every member

A `match` on an enum or a variant (the cases of a sum type among them) without `_` gives
every member a branch: a member added later then shows each match that forgets it (spec 6.5
rules 4 and 6). A branch with a guard does not
count: it may not run.

**Messages**
- `` A match does not cover every member of ENUM: MEMBER, ... (give them a branch, or `_`) ``

**Example**
```koloq no-check
program example
import io

enum Level { LOW, MIDDLE, HIGH }

fn main() {
    var l : enum Level = Level.HIGH
    match (l) {
        Level.LOW: io.println("low")
        Level.HIGH: io.println("high")
    }
}
```
```text
example.kq:8:5: error[KQC-E359]: A match does not cover every member of Level: MIDDLE (give them a branch, or `_`)
```

**Fix.** Give the members named their branch, or add `_: {}` when the others are meant to do
nothing.

A `match` used as a value covers every value of its subject, whatever it is: on an integer,
a `char` or a `string`, it needs `_` (`` A match used as a value covers every value: give it `_` ``).

### KQC-E361 — The branches of a match used as a value have different types

A `match` used as a value has the type of its branches: they have one (spec 6.5 rule 8). A
literal takes the type of the others.

**Messages**
- `The branches of a match used as a value have different types: TYPE and TYPE`
- `A match used as a value gives a value in one branch at least`

**Example**
```koloq no-check
program example
import io

fn main() {
    var n : int32 = 3
    val name = match (n) {
        1: "one"
        _: 2
    }
    io.println("{name}")
}
```
```text
example.kq:8:12: error[KQC-E361]: The branches of a match used as a value have different types: string and int8
```

**Fix.** Give every branch a value of one type (`_: "two"`), or convert one (`cast<string>(2)`).

### KQC-E362 — A case written twice in a typedef

The structs a typedef writes in its variant are its cases, named by the typedef
(`Shape.Circle`, spec 3.8 rule 7): two of them have two names.

**Messages**
- `The case 'NAME' is written twice in the typedef 'NAME'`

**Example**
```koloq no-check
program example

typedef Shape variant<struct Circle { r : float64 }, struct Circle { d : float64 }>

fn main() {
}
```
```text
example.kq:3:54: error[KQC-E362]: The case 'Circle' is written twice in the typedef 'Shape'
```

**Fix.** Rename one case (`struct Disk { d : float64 }`), or keep one.

### KQC-E363 — A destructuring of another size

A tuple is destructured with one name (or `_`) per element (spec 4.6 rule 1).

**Messages**
- `The destructuring does not have the tuple's size: N names for N elements`

**Example**
```koloq no-check
program example

fn main() {
    val (a, b) = (1, 2, 3)
}
```
```text
example.kq:4:9: error[KQC-E363]: The destructuring does not have the tuple's size: 2 names for 3 elements
```

**Fix.** Name every element, `_` for those you do not need: `val (a, b, _) = (1, 2, 3)`.

### KQC-E364 — A destructuring of no tuple and no struct

Only a tuple (`( … )`) or a struct (`{ … }`) is destructured, and only in a function (spec 4.6
rule 4).

**Messages**
- `Only a tuple or a struct is destructured: ( … ) names the elements of a tuple, the value is TYPE`
- `Only a tuple or a struct is destructured: { … } names the fields of a struct, the value is TYPE`
- `A destructuring declares variables of a function: declare a module's variables one by one`

**Example**
```koloq no-check
program example

fn main() {
    for val (a, b) in [1, 2] {
    }
}
```
```text
example.kq:4:13: error[KQC-E364]: Only a tuple or a struct is destructured: `( … )` names the elements of a tuple, the value is int8
```

**Fix.** Destructure a tuple or a struct, or declare the name alone (`for val n in [1, 2]`).

### KQC-E365 — A lambda assigns a variable it captured

A lambda or a local function captures the variables it reads by value, when it is made (spec
7.5 rule 3, 7.9 rule 3): assigning one would change its copy, not the variable.

**Messages**
- `A lambda or a local function assigns a variable it captured: 'NAME' is a copy taken when it was made; return the new value, or keep it in an object`

**Example**
```koloq no-check
program example

fn main() {
    var total : int32 = 0
    val add = | x : int32 | {
        total = total + x
    }
}
```
```text
example.kq:6:15: error[KQC-E365]: A lambda or a local function assigns a variable it captured: 'total' is a copy taken when it was made; return the new value, or keep it in an object
```

**Fix.** Return the new value (`| t : int32, x : int32 | -> int32 { t + x }`), or keep the
count in an object both share.

### KQC-E366 — A local function is generic

A function declared in a body has no type parameters (spec 7.9 rule 4).

**Messages**
- `A local function cannot be generic: declare NAME in the module`

**Example**
```koloq no-check
program example

fn main() {
    fn same<T>(x : T) -> T {
        return x
    }
}
```
```text
example.kq:4:12: error[KQC-E366]: A local function cannot be generic: declare `same` in the module
```

**Fix.** Declare the function in the module, where it may be generic.

### KQC-E367 — What `using` holds is not Closeable

`using` closes what it holds when its block is left: a class that implements
`root.Closeable` (spec 6.7).

**Messages**
- `What using holds is not Closeable: TYPE does not implement root.Closeable, whose close() using calls when its block is left`

**Example**
```koloq no-check
program example

fn main() {
    using (s = "text") {
    }
}
```
```text
example.kq:4:12: error[KQC-E367]: What using holds is not Closeable: string does not implement root.Closeable, whose close() using calls when its block is left
```

**Fix.** Hold an object whose class declares `implements Closeable` and its `close()`.

### KQC-E368 — The receiver of `?.` is never nil

`r?.m` reads `m` only when `r` is not `nil` (spec 5.7 bis): its receiver is an object of a class or an interface, or a pointer. A number, a string, a struct, an enum, an array or a map is never `nil`; an actor reference is refused too, since a call on it is a message, and so is a native address (`lang.ffi.NativeAddress`), which is never gone through.

**Messages**
- ``the receiver of `?.` is never nil: it is TYPE -- write `.` ``
- ``the receiver of `?.` is an actor reference: a call on it is a message -- test it with `== nil` ``
- ``the receiver of `?.` is a native address, never gone through -- test it with `== nil` ``

**Example**
```koloq no-check
program example

fn main() {
    val n : int32 = 3
    val a = n?.abs()
}
```
```text
example.kq:5:14: error[KQC-E368]: the receiver of `?.` is never nil: it is int32 -- write `.`
```

**Fix.** Write `.`; for an actor or a native address, test it with `if a != nil`.

### KQC-E369 — A chain with `?.` of a type never nil, without `??`

When the receiver of `?.` is `nil`, the chain is `nil`; a chain whose last member is of a type that is never `nil` has then no value, and `??` gives it (spec 5.7 bis rule 3).

**Messages**
- ``the chain after `?.` is TYPE, which is never nil: give its value when the receiver is nil with `??` ``

**Example**
```koloq no-check
program example

class User {
    var visits : int32
    fn init() {
        self.visits = 0
    }
}

fn main() {
    val u : User = nil
    val v : int32 = u?.visits
}
```
```text
example.kq:12:22: error[KQC-E369]: the chain after `?.` is int32, which is never nil: give its value when the receiver is nil with `??`
```

**Fix.** Give the value with `??`: `u?.visits ?? 0`.

### KQC-E370 — A chain with `?.` assigned

A chain with `?.` is no place: when its receiver is `nil` there is nothing to assign (spec 5.7 bis rule 4).

**Messages**
- ``a chain with `?.` is not a place that can be assigned: test the receiver with `if r != nil` ``

**Example**
```koloq no-check
program example

class User {
    var visits : int32
    fn init() {
        self.visits = 0
    }
}

fn main() {
    var u : User = nil
    u?.visits = 1
}
```
```text
example.kq:12:15: error[KQC-E370]: a chain with `?.` is not a place that can be assigned: test the receiver with `if r != nil`
```

**Fix.** Test the receiver first: `if u != nil { u.visits = 1 }`.

### KQC-E371 — The left operand of `??` is never nil

`a ?? b` gives `b` when `a` is `nil` (spec 5.7 bis rule 5): `a` is a reference to an object, a pointer, or a chain with `?.`.

**Messages**
- ``the left operand of `??` is never nil: it is TYPE``

**Example**
```koloq no-check
program example

fn main() {
    val n : int32 = 3
    val k : int32 = n ?? 4
}
```
```text
example.kq:5:23: error[KQC-E371]: the left operand of `??` is never nil: it is int32
```

**Fix.** Remove `?? b`: the left operand always has a value.

### KQC-E372 — A generic typedef named without its types

A generic typedef or alias is a type once its types are written: `Result<int32>`
(spec 3.12 rule 4). A struct written as a generic typedef is named
`struct Page<string>` or `Page<string>`, never `struct Page` alone.

**Messages**
- `'NAME' is a generic typedef: name its types, 'NAME<T>'`
- `'NAME' is a generic typedef: name its types, 'struct NAME<T>'`

**Example**
```koloq no-check
program example

typedef Result<T> variant<struct Ok { value : T }, struct Err { message : string }>

fn f(r : Result) {
}

fn main() {
}
```
```text
example.kq:5:10: error[KQC-E372]: 'Result' is a generic typedef: name its types, 'Result<T>'
```

```koloq no-check
program example

typedef Page<T> struct { items : array<T>, total : int32 }

fn count(p : struct Page) -> int32 {
    return p.total
}

fn main() {
}
```
```text
example.kq:5:14: error[KQC-E372]: 'Page' is a generic typedef: name its types, 'struct Page<T>'
```

**Fix.** Write its types: `fn f(r : Result<int32>)`, `fn count(p : struct Page<string>)`.

### KQC-E373 — A generic typedef that names itself with other types

A generic typedef names itself in its type with its own parameters only: with other
types, each instance would ask for another, without end (spec 3.12 rule 4).

**Messages**
- `'NAME' names itself with other types than its parameters: it would make instances without end -- write 'NAME<T>'`

**Example**
```koloq no-check
program example

typedef Deep<T> variant<struct Leaf { v : T }, struct Node { kids : array<Deep<array<T>>> }>

fn main() {
    val d : Deep<int32> = Deep.Leaf { v: 1 }
}
```
```text
example.kq:3:75: error[KQC-E373]: 'Deep' names itself with other types than its parameters: it would make instances without end -- write 'Deep<T>'
```

**Fix.** Name it with its parameters: `array<Deep<T>>`.

### KQC-E374 — The branches of a try used as a value have different types

A `try` used as a value (spec 9.3 rule 8) has one type: the protected expression's and the
clauses' values have it, a literal going into the type of the others.

**Messages**
- `The branches of a try used as a value have different types: TYPE and TYPE`

**Example**
```koloq no-check
program example

fn read(text : string) -> int32 {
    return try cast<int32>(text) catch "none"
}

fn main() {
    _ = read("1")
}
```
```text
example.kq:4:40: error[KQC-E374]: The branches of a try used as a value have different types: int32 and string
```

**Fix.** Give a value of the same type in each clause (`catch 0`), or convert it.

### KQC-E375 — The type of a lambda's parameter is known from nowhere

A lambda's parameter written without its type takes the one its place gives: a parameter
of a function type, a declaration with its type, a `return` (spec 7.5 rule 2 ter). Without
such a place, nothing gives it.

**Messages**
- `the type of the lambda's parameter 'NAME' is known from nowhere: write it, '| NAME : T |'`

**Example**
```koloq no-check
program example

fn main() {
    val f = | x | { x + 1 }
}
```
```text
example.kq:4:13: error[KQC-E375]: the type of the lambda's parameter 'x' is known from nowhere: write it, '| x : T |'
```

**Fix.** Write the type (`| x : int32 |`), or give the variable a function type
(`val f : fn(int32) -> int32 = | x | { x + 1 }`).

### KQC-E376 — A use a compilation policy refuses

A policy given to the compiler (`--policy`, `KOLOQ_POLICY`, `--policy-profile`) refuses an
import, a type, a function or a method the source uses ([chapter 142](142-compilation-policies.md),
spec 16.3). The message is the policy's; `help:` gives what to use instead when the rule
says.

**Messages**
- `` `NAME` is refused by the policy `POLICY`: MESSAGE ``
- `` `NAME` is refused by the policy `POLICY`: A imports B, which imports C: MESSAGE `` (a module judged by its imports)

**Example**
```text
$ kqc app.kq --policy acme.policy.toml --kqx app.kqx
./app.kq:3:8: error[KQC-E376]: `log` is refused by the policy `acme`: the journal goes through acme.log
   help: use acme.log
```

**Fix.** Use what the policy names instead, or ask whoever owns the policy.

### KQC-E377 — A compilation policy that is not valid

A policy file that does not exist, is not TOML, or does not follow the format of spec 16.1:
an unknown key, effect, construction or requirement; a missing `format`, `name` or
`message`; `replace` without `use`. Nothing is compiled.

It is also what `kqc --check-policy` reports of a target that names nothing in the libraries
on the library path (spec 16.5 r. 4); the build of the standard library checks its own
policies so.

**Messages**
- `FILE:LINE: error[KQC-E377]: WHAT IS WRONG`
- `` error[KQC-E377]: the policy file 'FILE' does not exist ``
- ``FILE:LINE: error[KQC-E377]: `TARGET` names nothing in MODULE`` (`--check-policy`)

**Example**
```text
acme.policy.toml:6: error[KQC-E377]: unknown effect "forbid" (allow, deny, host, replace)
```

**Fix.** Correct the file at the line given.

### KQC-E378 — A field of a `var` copy assigned and never read

A `var` parameter of a struct or of a tuple is the function's own copy (spec 7.2 rules 2
and 7): a field assigned through it changes the copy, not what the caller holds. A
function that assigns a field of such a parameter and never reads the parameter loses what
it wrote. A field named in the value it is given (`total.ok = total.ok + 1`, as
`total.ok += 1`) is no reading of the parameter, nor is a local variable of an inner block
that bears its name.

**Messages**
- `A field of the var parameter 'NAME' is assigned, and 'NAME' is never read: a struct is copied, the caller's is not changed; return the struct and let the caller assign it, or make 'TYPE' a class`
- `An element of the var parameter 'NAME' is assigned, and 'NAME' is never read: a tuple is copied, the caller's is not changed; return the tuple and let the caller assign it`

**Example**
```koloq no-check
program example

struct Status { ok : int32, fail : int32 }

fn add_status(var total : struct Status, ok : bool) {
    if ok { total.ok += 1 } else { total.fail += 1 }
}
```
```text
example.kq:6:13: error[KQC-E378]: A field of the var parameter 'total' is assigned, and 'total' is never read: a struct is copied, the caller's is not changed; return the struct and let the caller assign it, or make 'Status' a class
```

**Fix.** Return the struct and let the caller assign it
(`fn add_status(total : struct Status, ok : bool) -> struct Status`, then
`total = add_status(total, true)`), or declare `Status` as a class: an instance is shared by
the function and its caller.

### KQC-E379 — A `--bus-actor` that cannot be written

A name `kqc --bus-actor NAME:KIND:CLASS` gives for the program's `bus_data` record
([`kqo.md`](../../format/kqo.md) §5), which `lang.vm.bus_names()` reads (chapter 144), and
which kqc cannot write: a value of another form, a name or a kind that holds a separator of
what the VM gives (tab, line feed, comma, NUL), a name given twice, a class the program and
its libraries do not have, a class that is no actor, or an actor interface given for a
class. A class of the program counts whether it is exported or not. `koloq build` passes the
`[[bus.actor]]` elements of the manifest so, before the configuration schemas read the code:
a class the program does not have is refused here, before its `KAM-E102`. Nothing is linked.

**Messages**
- `--bus-actor VALUE: expected NAME:KIND:CLASS`
- `--bus-actor VALUE: a name or a kind holds a tab, a line feed, a comma or a NUL`
- `--bus-actor VALUE: the name NAME is already declared`
- `--bus-actor VALUE: the program has no class CLASS`
- `--bus-actor VALUE: CLASS is not an actor class`
- `--bus-actor VALUE: CLASS is an interface, not an actor class`

**Example**
```text
error[KQC-E379]: --bus-actor shop.carts:group:Cart: app.Cart is an interface, not an actor class
```

**Fix.** Name the actor class that implements the interface (`shop.carts:group:Holder`),
relative to the package's module or qualified, once per name.

## I.12 Unsupported constructs (KQC-E900)

`KQC-E901` is about the file itself: a source that is not UTF-8 text, reported at the line of
the first byte that is not (`u.kq:2:1: error[KQC-E901]: the source is not UTF-8 text`).

| Code | Meaning |
|---|---|
| [KQC-E900](#kqc-e900--construct-not-supported-yet) | Construct not supported yet |

### KQC-E900 — Construct not supported yet

The compiler reached a construct it cannot translate yet, at the position the diagnostic gives. The program is valid as far as the checks go: this is a limitation of the compiler.

**Messages**
- `not supported yet: 'construct'`

**Fix.** Please report it, with the program that triggers it. Meanwhile, expressing the same thing another way at the position given may avoid it.

---

## I.13 Warnings (KQC-W001–W100)

| Code | Meaning |
|---|---|
| [KQC-W001](#kqc-w001--mov-or-clone-has-no-effect) | `mov` or `clone` has no effect |
| [KQC-W002](#kqc-w002--unreachable-code) | Unreachable code |
| [KQC-W003](#kqc-w003--unused-symbol) | Unused symbol |
| [KQC-W004](#kqc-w004--a-class-method-shadows-an-extension-on-its-interface) | A class method shadows an extension on its interface |
| [KQC-W005](#kqc-w005--an-extension-of-the-unit-that-a-module-gives-too) | An extension of the unit that a module gives too |
| [KQC-W006](#kqc-w006--a-target-of-a-policy-that-names-nothing) | A target of a policy that names nothing |
| [KQC-W100](#kqc-w100--documentation-comment-warning) | Documentation comment warning |

### KQC-W001 — `mov` or `clone` has no effect

`mov` and `clone` only matter for reference values. On a value type (a number, a `bool`, a `char`, a struct of value fields) the value is copied anyway, so the keyword does nothing.

**Messages**
- `'mov' has no effect on value types`
- `'clone' has no effect on value types`

**Example**
```koloq no-check
program example
import io

actor class Acc extends Actor {
    var total : int32 = 0
    fn add(n : int32) var { self.total += n }
}

fn main() {
    var a = spawn<Acc>()
    var n : int32 = 5
    a.add(mov n)
}
```
```text
example.kq:12:11: warning[KQC-W001]: 'mov' has no effect on value types
```

**Fix.** Drop the keyword: `a.add(n)`. The variable stays usable.

### KQC-W002 — Unreachable code

A statement follows one that always ends its block (`return`, `throw`, `break`, `continue`, ...), so it never runs. Each unreachable statement is reported.

**Messages**
- `Unreachable code detected`

**Example**
```koloq no-check
program example
import io

fn sign(x : int32) -> int32 {
    if x < 0 {
        return -1
    }
    return 1
    io.println("never printed")
}

fn main() {
    io.println(cast<string>(sign(4)))
}
```
```text
example.kq:9:5: warning[KQC-W002]: Unreachable code detected
```

**Fix.** Remove the dead statements, or move them before the statement that ends the block.

### KQC-W003 — Unused symbol

Reported only when `kqc` is given `--warn-unused`: a declaration of the unit being compiled that nothing names. A name read anywhere (an expression, the head of a path `p.x`, the receiver of a call `t.m()`, a type) uses the declaration; an assignment `x = …` alone does not.

- Reported: what the module does not export, a constant, a variable, a function, a struct, an enum, a class, a typedef or a type alias; in a function, a local and a parameter of a free function.
- Never reported: what the unit exports or imports, a name that starts with `_`, `main`, the exception of a `catch`, a member of a class, a field of a struct or a value of an enum, a parameter of a method, an operator, an extension, a lambda or a function without a body (its signature is given), and what the compiler makes (the instances of a generic, the struct a `typedef` names).

A unit taken from the build's cache is not analysed again, and gives no warning: build with `-f` to see them all.

**Messages**
- `Unused <kind>: '<name>'` (kind is `variable`, `parameter`, `constant`, `function`, `struct`, `enum`, `class`, `typedef` or `type alias`)

**Example**
Compiled with `--warn-unused`:
```koloq no-check
program example
import io

const LIMIT : int32 = 10

fn helper(a : int32, b : int32) -> int32 {
    var spare : int32 = 0
    return a
}

fn main() {
    io.println("{helper(1, 2)}")
}
```
```text
example.kq:4:7: warning[KQC-W003]: Unused constant: 'LIMIT'
example.kq:6:22: warning[KQC-W003]: Unused parameter: 'b'
example.kq:7:9: warning[KQC-W003]: Unused variable: 'spare'
```

**Fix.** Remove the declaration, use it, or start its name with `_` to mark it as intentionally unused.

### KQC-W004 — A class method shadows an extension on its interface

A call on a value whose type is a class selects a method of the class, and an extension visible at the call, on an interface the class holds (itself, through a class it extends, or through an interface that extends it), declares a method of the same name, parameters and result (spec 15.5). The call runs the class's method; through a value of the interface, the extension runs: one object, two behaviours. Where the class is declared with the extension in view, this is an error (`KQC-E325`); the warning covers a class of a library that does not import the extension's module, which the program's author may not be able to change. The program compiles and runs the class's method.

**Messages**
- `` `Class.m` has the signature of the extension `m` on `Interface` (module `name`): this call runs the method of `Class`; through `Interface`, the extension would run ``

**Example**
A library `shapes` declares `class Square implements Named` with a method `describe()`; another library, `labels`, declares `extension<n : N isfrom Named> { fn describe() -> string }`. A program imports both:
```koloq no-check
program example
import io
import shapes
import labels

fn main() {
    var sq : shapes.Square = shapes.Square()
    io.println(sq.describe())
}
```
```text
example.kq:8:27: warning[KQC-W004]: `Square.describe` has the signature of the extension `describe` on `Named` (module `labels`): this call runs the method of `Square`; through `Named`, the extension would run
```

**Fix.** Call through the interface if the extension is meant (`var n : Named = sq`), or rename one of the two; the author of the class declares `describe` in the interface if each class must give its own.

### KQC-W005 — An extension of the unit that a module gives too

An extension the unit (the program or the library being compiled) declares gives a type a
method -- a name and parameter types -- that a module it imports, or the language, gives
the same type too (spec 7.7 rule 6). A unit sees its own extensions first: its calls run
its own, and the warning, at the unit's extension, names the other. The program compiles. A
call reaches the other with its qualified form: `module.method(value)`, or for the
language's the name of the value's type, `string.hash(value)` (spec 7.7 rule 7).

**Messages**
- `` `m(types)` on type is also given by module a: this unit's extension is called here ``
- `` `m(types)` on type is also given by the language: this unit's extension is called here ``

**Example**
```koloq no-check
program example
import io

extension<s : S is string> {
    fn hash() -> uint64 { return 1 }
}

fn main() {
    var s : string = "hi"
    io.println(s.hash().to_string())
    io.println(string.hash(s).to_string())
}
```
```text
example.kq:5:5: warning[KQC-W005]: `hash()` on string is also given by the language: this unit's extension is called here
```
The first call prints `1`, the second the language's hash.

**Fix.** None is needed when the unit's own is meant; rename it otherwise, or call the other
with its qualified form.

### KQC-W006 — A target of a policy that names nothing

A rule of a policy names, under a library the unit imports, a declaration or a module the
library does not have (spec 16.5 r. 5): a misspelt target refuses nothing. The warning is at
the import of the library, once a rule; a library no rule names is not read, nor one the unit
does not import. The program compiles.

**Messages**
- ``the target `TARGET` of the policy `NAME` (FILE:LINE) names nothing in MODULE``

**Example**
```text
./app.kq:4:8: warning[KQC-W006]: the target `log.FileSnk` of the policy `misspelt` (misspelt.policy.toml:5) names nothing in log
```

**Fix.** Correct the target in the policy file; `kqc --check-policy --policy FILE` checks
every target at once.

### KQC-W100 — Documentation comment warning

Reported only when `kqc` is given `--warn-doc basic` or `--warn-doc strict`: a finding about the doc-comment (`/# ... #/`) of an exported declaration, on the declaration's line. It never stops the build. `basic` reports what is wrong; `strict` also reports what is missing.

**Messages**
- `doc: @param 'name' does not match any parameter of 'function'` (basic)
- `doc: @returns documented but 'function' returns nothing` (basic)
- `doc: @inheritdoc on 'name' but no base symbol was found` (basic)
- `doc: @effect 'word' on 'name' is not one of read-only, destructive, may-repeat` (basic)
- `doc: @effect on 'name' says both read-only and destructive` (basic)
- `doc: 'name' is missing a summary` (strict)
- `doc: parameter 'name' is undocumented` (strict)
- `doc: 'function' is missing @returns documentation` (strict)
- `doc: summary should end with '.', '!' or '?'` (strict)

**Example**
Compiled with `--warn-doc basic`:
```koloq no-check
program example
import io

/#
Prints a greeting.

@param who   The person to greet.
#/
export fn greet(name : string) {
    io.println("hello " + name)
}

fn main() {
    greet("Ada")
}
```
```text
example.kq:9:1: warning[KQC-W100]: doc: @param 'who' does not match any parameter of 'greet'
```

**Fix.** Make the doc-comment match the declaration (see [Doc Comments](47-doc-comments.md) and Appendix F):
```koloq
/#
Prints a greeting.

@param name   The person to greet.
#/
export fn greet(name : string) {
    io.println("hello " + name)
}
```
