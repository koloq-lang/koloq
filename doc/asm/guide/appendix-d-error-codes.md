# Appendix D — Assembler Diagnostic Codes

Every error `kqa` reports carries a code. A diagnostic gives the file, the line and the
column, the code and the message, then the source line with the offending part marked,
and sometimes a note or a help line:

```text
example.kqa:8:13: error[KQA-E220]: `r1` is the slot of `b`
   8 |         mov r1, 5
     |             ^^
   help: name it `b`, or use a slot from r2
```

Codes are grouped by hundreds: `E0xx` the characters of the source, `E1xx` its structure,
`E2xx` its meaning (instructions, operands, names, types, values), `E9xx` files and
internal errors. A code never changes meaning. Each entry gives the meaning, the
messages (`<…>` stands for a part that varies), an example and its output, and the fix.
The Koloq compiler's codes (`KQC-…`) are in
[Appendix I of the language guide](../../lang/guide/appendix-i-error-codes.md).

`kqa -q` prints nothing: run `kqa` without `-q` to see the diagnostics.

Contents:

- [D.1 Lexical errors (KQA-E001–E008)](#d1-lexical-errors-kqa-e001e008)
- [D.2 Syntax errors (KQA-E100–E112)](#d2-syntax-errors-kqa-e100e112)
- [D.3 Semantic errors (KQA-E200–E234)](#d3-semantic-errors-kqa-e200e234)
- [D.4 Input/output and internal errors (KQA-E900–E999)](#d4-inputoutput-and-internal-errors-kqa-e900e999)

---

## D.1 Lexical errors (KQA-E001–E008)

| Code | Meaning |
|---|---|
| [KQA-E001](#kqa-e001--invalid-character) | Invalid character |
| [KQA-E002](#kqa-e002--unterminated-string-literal) | Unterminated string literal |
| [KQA-E003](#kqa-e003--unknown-escape-sequence) | Unknown escape sequence |
| [KQA-E004](#kqa-e004--bad-character-literal) | Bad character literal |
| [KQA-E005](#kqa-e005--malformed-number) | Malformed number |
| [KQA-E006](#kqa-e006--unknown-directive) | Unknown directive |
| [KQA-E007](#kqa-e007--bad-unicode-escape) | Bad unicode escape |
| [KQA-E008](#kqa-e008--unterminated-name) | Unterminated name between backquotes |

### KQA-E001 — Invalid character

The source holds a character that starts no token.

**Messages**
- invalid character `<c>`

**Example**
```kqa
.export main
.text
    .fn main()
    .text
        mov r0, 0 ?
        halt r0
    .end
```
```text
example.kqa:5:19: error[KQA-E001]: invalid character `?`
   5 |         mov r0, 0 ?
     |                   ^
```

**Fix.** Remove it, or put it inside a string or character literal.

### KQA-E002 — Unterminated string literal

A string literal has no closing `"` on its line. The diagnostic points at the opening quote.

**Messages**
- unterminated string literal

**Example**
```kqa
.export main
.extern native io_println fn
.text
    .fn main()
    .text
        mov r1, "hello
        calln r0, io_println, 1
    .end
```
```text
example.kqa:6:17: error[KQA-E002]: unterminated string literal
   6 |         mov r1, "hello
     |                 ^
```

**Fix.** Close the string on its line; write a line break as `\n`.

### KQA-E003 — Unknown escape sequence

A backslash in a string or character literal is followed by a character that is no escape. The escapes are `\n`, `\r`, `\t`, `\\`, `\'` and `\"`; a character literal also accepts `\0` and `\u` followed by a number.

**Messages**
- unknown escape sequence `\<c>`

**Example**
```kqa
.export main
.extern native io_println fn
.text
    .fn main()
    .text
        mov r1, "a\q"
        calln r0, io_println, 1
        ret
    .end
```
```text
example.kqa:6:19: error[KQA-E003]: unknown escape sequence `\q`
   6 |         mov r1, "a\q"
     |                   ^^
```

**Fix.** Use a known escape, or `\\` for a backslash.

### KQA-E004 — Bad character literal

A character literal holds more than one character, or is not closed on its line. `''` is valid: the null character.

**Messages**
- a character literal holds one character
- unterminated character literal

**Example**
```kqa
.export main
.text
    .fn main()
    .text
        mov r0, 'ab'
        ret
    .end
```
```text
example.kqa:5:17: error[KQA-E004]: a character literal holds one character
   5 |         mov r0, 'ab'
     |                 ^^^^
```

**Fix.** Write one character, or use a string.

### KQA-E005 — Malformed number

A numeric literal runs into letters or digits it cannot hold (`12abc`, `0x`, `0b12`, `1.5u`), or does not fit in 64 bits.

**Messages**
- malformed number `<text>`
- number `<text>` does not fit in 64 bits

**Example**
```kqa
.export main
.text
    .fn main()
    .text
        mov r0, 12abc
        ret
    .end
```
```text
example.kqa:5:17: error[KQA-E005]: malformed number `12abc`
   5 |         mov r0, 12abc
     |                 ^^^^^
```

**Fix.** Separate the number from what follows it, or fix its digits.

### KQA-E006 — Unknown directive

A dot starts a word that is no directive. The directives are `.text`, `.data`, `.bss`, `.type`, `.export`, `.extern`, `.fn`, `.local`, `.frame`, `.block` and `.end`.

**Messages**
- unknown directive `.<name>`
- expected a directive name after `.`

**Example**
```kqa
.globl main
.export main
.text
    .fn main()
    .text
        ret
    .end
```
```text
example.kqa:1:1: error[KQA-E006]: unknown directive `.globl`
   1 | .globl main
     | ^^^^^^
```

**Fix.** Remove the line, or correct the directive's name.

### KQA-E007 — Bad unicode escape

The number after `\u` in a character literal is missing, is not a whole number, or is above U+10FFFF.

**Messages**
- `\u` must be followed by a number
- a unicode escape takes a whole number
- `\u<n>` is not a code point

**Example**
```kqa
.export main
.text
    .fn main()
    .text
        mov r0, '\u1114112'
        ret
    .end
```
```text
example.kqa:5:18: error[KQA-E007]: `\u1114112` is not a code point
   5 |         mov r0, '\u1114112'
     |                  ^^^^^^^^^
```

**Fix.** Write the code point as an integer from 0 to 1114111 (`0x10FFFF`).

### KQA-E008 — Unterminated name

A name between backquotes ([2.5](02-program-structure.md#25-comments-identifiers-and-labels))
has no closing backquote on its line, or is empty.

**Messages**
- a name between backquotes ends with a backquote on its line, and is not empty

**Example**
```kqa
.export main
.text
    .fn main()
    .text
        callk r0, `operator_+_s1, 0
        ret
    .end
```
```text
example.kqa:5:19: error[KQA-E008]: a name between backquotes ends with a backquote on its line, and is not empty
   5 |         callk r0, `operator_+_s1, 0
     |                   ^^^^^^^^^^^^^^^^^
```

**Fix.** Close the name with a backquote on the same line: `` `operator_+_s1` ``.

## D.2 Syntax errors (KQA-E100–E112)

| Code | Meaning |
|---|---|
| [KQA-E100](#kqa-e100--unexpected-token) | Unexpected token |
| [KQA-E101](#kqa-e101--expected-token) | Expected token |
| [KQA-E102](#kqa-e102--missing-end) | Missing `.end` |
| [KQA-E103](#kqa-e103--end-without-an-open-body) | `.end` without an open body |
| [KQA-E104](#kqa-e104--misplaced-directive) | Misplaced directive |
| [KQA-E105](#kqa-e105--bad-type-specification) | Bad type specification |
| [KQA-E106](#kqa-e106--bad-memory-operand) | Bad memory operand |
| [KQA-E107](#kqa-e107--bad-operand) | Bad operand |
| [KQA-E108](#kqa-e108--trailing-tokens) | Trailing tokens |
| [KQA-E109](#kqa-e109--bad-operand-modifier) | Bad operand modifier |
| [KQA-E110](#kqa-e110--missing-text-in-a-body) | Missing `.text` in a body |
| [KQA-E112](#kqa-e112--code-outside-a-function) | Code outside a function |

### KQA-E100 — Unexpected token

A line starts with something that is not expected there: outside a section, a section directive; in a body, a label or an instruction.

**Messages**
- unexpected <token>: expected a section directive (`.text`, `.data`, `.bss`, `.type`, `.export`, `.extern`)
- expected a label or an instruction, found <token>

**Example**
```kqa
.export main
main
.text
    .fn main()
    .text
        ret
    .end
```
```text
example.kqa:2:1: error[KQA-E100]: unexpected identifier `main`: expected a section directive (`.text`, `.data`, `.bss`, `.type`, `.export`, `.extern`)
   2 | main
     | ^^^^
```

**Fix.** Put the line inside the right section, or remove it.

### KQA-E101 — Expected token

A statement misses a part: a name, a `:`, a parenthesis, a bracket, the size of an array type, the kind of an external symbol. A keyword cannot stand for a name.

**Messages**
- expected <what>, found <token>
- expected <what>, found keyword `<word>` (a reserved word cannot name anything)
- expected the kind of the external symbol (`fn`, `data`, `type` or `label`), found <token>
- expected `(` and the parameters, found <token>

**Example**
```kqa
.export main
.extern helper thing
.text
    .fn main()
    .text
        ret
    .end
```
```text
example.kqa:2:16: error[KQA-E101]: expected the kind of the external symbol (`fn`, `data`, `type` or `label`), found identifier `thing`
   2 | .extern helper thing
     |                ^^^^^
```

**Fix.** Complete the statement as the message says.

### KQA-E102 — Missing `.end`

A `.fn` or a `.block` is not closed before the end of the file, a `.data` or `.bss` section, or the next `.fn`.

**Messages**
- `.fn` without a matching `.end`
- `.block` without a matching `.end`

**Example**
```kqa
.export main
.text
    .fn main()
    .text
        ret
```
```text
example.kqa:3:5: error[KQA-E102]: `.fn` without a matching `.end`
   3 |     .fn main()
     |     ^^^
```

**Fix.** Add `.end` after the body.

### KQA-E103 — `.end` without an open body

An `.end` closes nothing.

**Messages**
- `.end` without a `.fn` or `.block` to close

**Example**
```kqa
.export main
.end
.text
    .fn main()
    .text
        ret
    .end
```
```text
example.kqa:2:1: error[KQA-E103]: `.end` without a `.fn` or `.block` to close
   2 | .end
     | ^^^^
```

**Fix.** Remove it, or open the `.fn` or `.block` it was meant to close.

### KQA-E104 — Misplaced directive

A directive appears where it cannot: `.fn` outside `.text`, `.block` or `.local` outside a function, `.local` after the `.text` of a body, `.frame` in a block, `.export` or `.type` inside a section.

**Messages**
- `.fn` can only appear inside a `.text` section
- `.<d>` cannot appear here: it belongs inside a `.fn`
- `.<d>` cannot appear inside a `.type` section
- `.<d>` cannot appear inside a `.data` section (it ends at `.text` or `.bss`)
- `.<d>` cannot appear inside a `.bss` section (it ends at `.text` or `.data`)
- `.<d>` cannot appear inside a `.text` section (it ends at `.data` or `.bss`)
- `.local` can only appear inside a `.fn`, before its `.text`
- `.local` must come before the `.text` of the `.fn`
- `.block` can only appear inside a `.fn`
- `.<d>` cannot appear inside the body of a `.fn`
- `.frame` belongs to a `.fn`

**Example**
```kqa
.export main
.text
    .fn main()
    .text
        ret
    .local
        x : int32
    .end
```
```text
example.kqa:6:5: error[KQA-E104]: `.local` must come before the `.text` of the `.fn`
   6 |     .local
     |     ^^^^^^
```

**Fix.** Move the directive to its place ([Chapter 2](02-program-structure.md)).

### KQA-E105 — Bad type specification

A type declaration is malformed, or uses a form KQA does not have.

**Messages**
- expected a type specification, found <token>
- expected a type, found <token>
- only `string` takes a maximum size (`string<N>`)
- only a `struct` or a `class` can be declared `forward`, found <token>
- expected `<` and the pointed type after `ptr`, found <token>
- expected `class` after `actor`, found <token>
- expected `fn(...)`, found <token>
- a class member starts with `public`, `private` or `protected`, found <token>
- `iter` types are not supported in KQA
- expected `<` and the element type after `stream`, found <token>
- a `ptr<T>` written in place cannot type <a local, a global, a return type…>

**Example**
```kqa
.export main
.type
    Bad : iter<int32>
.text
    .fn main()
    .text
        ret
    .end
```
```text
example.kqa:3:11: error[KQA-E105]: `iter` types are not supported in KQA
   3 |     Bad : iter<int32>
     |           ^^^^
```

**Fix.** Follow the forms of [Chapter 5](05-user-defined-types.md).

### KQA-E106 — Bad memory operand

A bracketed operand is malformed, or names a field of a slot that holds no object or struct.

**Messages**
- expected `+`, `-` or `]` in the memory operand, found <token>
- only an integer displacement can be subtracted in a memory operand
- expected a register, a data name or an integer in the memory operand, found <token>
- `<p>` is <type>: a field needs an object or a by-value struct
- `[p.x]` takes no displacement
- a field by offset is `[p + d]`: one slot and one integer

**Example**
```kqa
.export main
.text
    .fn main()
    .local
        n : int64
    .text
        mov n, 0
        mov r1, [n.x]
        ret
    .end
```
```text
example.kqa:8:18: error[KQA-E106]: `n` is int64: a field needs an object or a by-value struct
   8 |         mov r1, [n.x]
     |                  ^^^
```

**Fix.** Write `[p.x]`, `(T) [p + d]` or `[g]` ([Chapter 15](15-objects-and-fields.md)).

### KQA-E107 — Bad operand

An operand is not of the kind the instruction takes: a label, a count, a function, a method, or a literal.

**Messages**
- expected a label, found <operand>
- expected a count (0..255), found <token>
- `<m>` names a function, found <token>
- expected `Class.method`, found <operand>
- a sign applies to a number only, found <token>
- expected an operand (a register, a name, a type, `[...]` or a literal), found <token>

**Example**
```kqa
.export main
.text
    .fn main()
    .local
        n : int32
    .text
        mov n, 0
        jmp n
    .end
```
```text
example.kqa:8:13: error[KQA-E107]: expected a label, found `n`
   8 |         jmp n
     |             ^
```

**Fix.** Give the operand the instruction expects ([Appendix B](appendix-b-quick-reference.md)).

### KQA-E108 — Trailing tokens

Something follows a complete statement on its line.

**Messages**
- unexpected <token> after the end of the statement
- unexpected <token> after a section directive

**Example**
```kqa
.export main
.text
    .fn main()
    .text
        ret r0 r1
    .end
```
```text
example.kqa:5:16: error[KQA-E108]: unexpected identifier `r1` after the end of the statement
   5 |         ret r0 r1
     |                ^^
```

**Fix.** One statement per line; separate operands with commas.

### KQA-E109 — Bad operand modifier

A modifier `(T)` names no type, modifies an immediate with a type of `.type`, or is missing from a field by offset.

**Messages**
- expected a primitive type or a type declared in `.type` in the operand modifier, found <token>
- a type declared in `.type` can only modify a memory operand
- a field by offset needs its type: `(T) [p + d]`

**Example**
```kqa
.export main
.type
    Box : class { public n : int64 }
.text
    .fn main()
    .local
        b : Box
    .text
        newobj b, Box
        mov r2, [b + 8]
        ret
    .end
```
```text
example.kqa:10:17: error[KQA-E109]: a field by offset needs its type: `(T) [p + d]`
   10 |         mov r2, [b + 8]
      |                 ^
```

**Fix.** Write the modifier with a declared type: `(int64) [b + 8]`.

### KQA-E110 — Missing `.text` in a body

A `.fn` or a `.block` header is not followed by `.text` (after its `.local` and `.frame`).

**Messages**
- expected `.text` to start the body of the `.fn`, found <token>

**Example**
```kqa
.export main
.text
    .fn main()
        mov r0, 0
        halt r0
    .end
```
```text
example.kqa:4:9: error[KQA-E110]: expected `.text` to start the body of the `.fn`, found identifier `mov`
   4 |         mov r0, 0
     |         ^^^
   note: example.kqa:3:5: `.fn` opened here
```

**Fix.** Add `.text` before the first instruction.

### KQA-E112 — Code outside a function

A label or an instruction appears at the top level of `.text`, which holds only functions.

**Messages**
- a label or an instruction outside a `.fn`: `.text` holds only functions

**Example**
```kqa
.export main
.text
main:
    .fn helper()
    .text
        ret
    .end
```
```text
example.kqa:3:1: error[KQA-E112]: a label or an instruction outside a `.fn`: `.text` holds only functions
   3 | main:
     | ^^^^
```

**Fix.** Put the code inside a `.fn` … `.end`.

## D.3 Semantic errors (KQA-E200–E234)

| Code | Meaning |
|---|---|
| [KQA-E200](#kqa-e200--unknown-instruction) | Unknown instruction |
| [KQA-E201](#kqa-e201--wrong-number-of-operands) | Wrong number of operands |
| [KQA-E202](#kqa-e202--not-reported) | Not reported |
| [KQA-E203](#kqa-e203--unknown-register) | Unknown register |
| [KQA-E204](#kqa-e204--unknown-name) | Unknown name |
| [KQA-E205](#kqa-e205--already-defined) | Already defined |
| [KQA-E206](#kqa-e206--bad-export) | Bad export |
| [KQA-E207](#kqa-e207--native-on-a-non-function) | `native` on a non-function |
| [KQA-E208](#kqa-e208--unknown-native-function) | Unknown native function |
| [KQA-E209](#kqa-e209--value-out-of-range) | Value out of range |
| [KQA-E210](#kqa-e210--value-of-the-wrong-kind) | Value of the wrong kind |
| [KQA-E211](#kqa-e211--jump-into-a-block-retired) | Jump into a block (retired) |
| [KQA-E212](#kqa-e212--try-region-error) | Try region error |
| [KQA-E213](#kqa-e213--duplicate-member) | Duplicate member |
| [KQA-E214](#kqa-e214--bad-inheritance) | Bad inheritance |
| [KQA-E215](#kqa-e215--actor-class-required) | Actor class required |
| [KQA-E216](#kqa-e216--unknown-or-undefined-type) | Unknown or undefined type |
| [KQA-E217](#kqa-e217--wrong-ret-form) | Wrong `ret` form |
| [KQA-E218](#kqa-e218--bad-data-declaration) | Bad data declaration |
| [KQA-E219](#kqa-e219--not-a-slot) | Not a slot |
| [KQA-E220](#kqa-e220--slot-taken) | Slot taken |
| [KQA-E221](#kqa-e221--slot-type) | Slot type |
| [KQA-E222](#kqa-e222--operand-types) | Operand types |
| [KQA-E223](#kqa-e223--argument-count) | Argument count |
| [KQA-E224](#kqa-e224--immediate-too-large) | Immediate too large |
| [KQA-E225](#kqa-e225--unsupported) | Unsupported |
| [KQA-E226](#kqa-e226--jump-out-of-reach) | Jump out of reach |
| [KQA-E227](#kqa-e227--result-function-runs-past-its-end) | Result function runs past its end |
| [KQA-E228](#kqa-e228--library-not-on-the-library-path) | Library not on the library path |
| [KQA-E229](#kqa-e229--symbol-the-library-does-not-offer) | Symbol the library does not offer |
| [KQA-E230](#kqa-e230--fingerprint-without-from) | Fingerprint without `from` |
| [KQA-E231](#kqa-e231--global-mark-of-no-global) | Global mark of no global |
| [KQA-E232](#kqa-e232--written-name-of-no-type-of-its-own) | Written name of no type of its own |
| [KQA-E233](#kqa-e233--type-written-twice) | Type written twice |
| [KQA-E234](#kqa-e234--bad-written-name) | Bad written name |

### KQA-E200 — Unknown instruction

The mnemonic is not an instruction of KQA.

**Messages**
- unknown instruction `<m>`

**Example**
```kqa
.export main
.text
    .fn main()
    .text
        inc r0
        ret
    .end
```
```text
example.kqa:5:9: error[KQA-E200]: unknown instruction `inc`
   5 |         inc r0
     |         ^^^
```

**Fix.** See [Appendix B](appendix-b-quick-reference.md) for the instructions.

### KQA-E201 — Wrong number of operands

The instruction has more or fewer operands than it takes.

**Messages**
- `<m>` takes <n> operand(s), found <k>
- `try` takes a handler label, optionally a finally label, optionally the exception class

**Example**
```kqa
.export main
.text
    .fn main()
    .text
        mov r0, 1, 2
        ret
    .end
```
```text
example.kqa:5:9: error[KQA-E201]: `mov` takes 2 operands, found 3
   5 |         mov r0, 1, 2
     |         ^^^
```

**Fix.** Give it the operands of [Appendix B](appendix-b-quick-reference.md).

### KQA-E202 — Not reported

This code is reserved; the assembler does not report it.

### KQA-E203 — Unknown register

The initial value of a `ptr` global is a name shaped like a slot (`r` and digits) that names nothing.

**Messages**
- there is no register `<name>`: …

**Fix.** Initialise the global with `null`.

### KQA-E204 — Unknown name

A call names a function that is neither in the file nor declared `.extern`; a field name is not one of the type's; the initial value of a `ptr` global names nothing; a jump names a label its function does not place.

**Messages**
- `<name>` is neither a function of this file nor an `.extern` one
- <Type> has no field `<x>`
- unknown name `<name>`
- unknown label `<label>` in `<function>`

**Example**
```kqa
.export main
.type
    Point : struct { x : int32, y : int32 }
.text
    .fn main()
    .local
        p : Point
    .text
        mov r3, [p.z]
        ret
    .end
```
```text
example.kqa:9:18: error[KQA-E204]: Point has no field `z`
   9 |         mov r3, [p.z]
     |                  ^^^
```

**Fix.** Declare the symbol, or correct the name.

### KQA-E205 — Already defined

A name is defined twice: a global, a function, a type, an external symbol, a label in its function, or a parameter or local of a function.

**Messages**
- `<name>` is already defined
- `<name>` is already a slot of this function
- label `<l>` is already placed in `<f>`

**Example**
```kqa
.export main
.text
    .fn main()
    .local
        count : int32
        count : int64
    .text
        ret
    .end
```
```text
example.kqa:6:9: error[KQA-E205]: `count` is already defined
   6 |         count : int64
     |         ^^^^^
   note: example.kqa:5:9: first defined here
```

**Fix.** Rename one of them.

### KQA-E206 — Bad export

An export names a symbol not defined in the file, an external symbol other than a type, or a
symbol exported twice. An `.extern … type` may be exported again: a library re-exports the
types of `base` its classes are bound to.

**Messages**
- cannot export `<n>`: no global, function, root label or type has that name
- `<n>` is declared `.extern`: only a symbol defined in this file, or an `.extern` type, can be exported
- `<n>` is already exported

**Example**
```kqa
.export main
.export helper
.text
    .fn main()
    .text
        ret
    .end
```
```text
example.kqa:2:9: error[KQA-E206]: cannot export `helper`: no global, function, root label or type has that name
   2 | .export helper
     |         ^^^^^^
```

**Fix.** Export a function, a global or a type of the file, once.

### KQA-E207 — `native` on a non-function

`.extern native` declares a datum, a type or a label.

**Messages**
- only a function can be `native`

**Example**
```kqa
.export main
.extern native counter data
.text
    .fn main()
    .text
        ret
    .end
```
```text
example.kqa:2:9: error[KQA-E207]: only a function can be `native`
   2 | .extern native counter data
     |         ^^^^^^
```

**Fix.** Only a function can be native.

### KQA-E208 — Unknown native function

An `.extern native` names a native the VM does not have, or `calln` names one not declared `.extern native`.

**Messages**
- no native function is named `<n>`
- `<n>` is not declared `.extern native <n> fn`

**Example**
```kqa
.export main
.extern native io_printline fn
.text
    .fn main()
    .text
        ret
    .end
```
```text
example.kqa:2:16: error[KQA-E208]: no native function is named `io_printline`
   2 | .extern native io_printline fn
     |                ^^^^^^^^^^^^
```

**Fix.** Use a name of the catalog ([20.3](20-native-functions-and-system-calls.md#203-the-catalog)) and declare it.

### KQA-E209 — Value out of range

A value does not fit where it goes: an immediate in its slot's type, a `.data` value in its type, an enum value in `int32`, a variant tag in `uint32`, a frame size, a field offset, a slot index.

**Messages**
- <v> does not fit in <type>
- value <v> does not fit in <type> (<range>)
- the integer does not fit in 64 bits
- `<text>` is too large
- character U+<XX> does not fit in a `char` (one byte): declare `<name>` as `wchar`
- enum value <v> does not fit in int32
- variant tag <v> does not fit in uint32
- `.frame` takes 1 to 256 slots
- `.frame <N>`: the function touches <M> slots
- `<name>` would take slot <k>: a frame has 256 slots
- no slot left above the frame for this immediate
- a field offset is 0 or more

**Example**
```kqa
.export main
.text
    .fn main()
    .local
        b : int8
    .text
        mov b, 300
        ret
    .end
```
```text
example.kqa:7:16: error[KQA-E209]: 300 does not fit in int8
   7 |         mov b, 300
     |                ^^^
```

**Fix.** Use a value of the type's range, or a wider type.

### KQA-E210 — Value of the wrong kind

An immediate or a `.data` value cannot be of the type it is written into.

**Messages**
- a string literal cannot be written into <type>
- `null` is a reference: the slot is <type>
- <literal> cannot be written into <type>
- <literal> cannot initialise `<name>`, which is <type>

**Example**
```kqa
.export main
.text
    .fn main()
    .local
        n : int32
    .text
        mov n, "seven"
        ret
    .end
```
```text
example.kqa:7:16: error[KQA-E210]: a string literal cannot be written into int32
   7 |         mov n, "seven"
     |                ^^^^^^^
```

**Fix.** Write a value of the slot's type, or convert with `cast`.

### KQA-E211 — Jump into a block (retired)

Not reported any more: a jump may enter a `.block`, as it may leave one, since a block has
no run-time effect ([8.3](08-blocks.md#83-labels-and-jumps)). The compiler's code jumps into
the live ranges of its locals, its loops first, and a listing of it writes them as blocks.
The code is kept, not given to another error.

### KQA-E212 — Try region error

A `try` region is not closed in its function, a `try_end` closes nothing, a `finally` does not follow the label a `try` names as its finally, or a finally label names no `try`.

**Messages**
- `<f>` ends inside a `try` without its `try_end`
- `try_end` without an open `try`
- `finally` must follow the label a `try` names as its finally
- no `try` names `<label>` as its finally label

**Example**
```kqa
.export main
.text
    .fn main()
    .text
        try handler, cleanup
        mov r0, 1
        try_end
        jmp out
    handler:
        jmp out
    cleanup:
        mov r0, 2
        finally
        finally_end
    out:
        ret
    .end
```
```text
example.kqa:13:9: error[KQA-E212]: `finally` must follow the label a `try` names as its finally
   13 |         finally
      |         ^^^^^^^
```

**Fix.** Write the region as [18.3](18-exception-handling.md#183-how-an-exception-is-handled) shows.

### KQA-E213 — Duplicate member

A struct or class has two fields or methods of one name; an enum two values of one name or number; a variant two alternatives of one tag.

**Messages**
- duplicate field `<x>` in struct `<T>`
- duplicate method `<m>` in class `<T>`
- duplicate value name `<v>` in enum `<T>`
- duplicate value <n> in enum `<T>`
- duplicate tag <n> in variant `<T>`

**Example**
```kqa
.export main
.type
    P : struct { x : int32, x : int64 }
.text
    .fn main()
    .text
        ret
    .end
```
```text
example.kqa:3:29: error[KQA-E213]: duplicate field `x` in struct `P`
   3 |     P : struct { x : int32, x : int64 }
     |                             ^
```

**Fix.** Rename or renumber one of them.

### KQA-E214 — Bad inheritance

A class extends an unknown name, a type that is not a class, or itself.

**Messages**
- unknown parent class `<p>`
- `<p>` is not a class: a class can only extend classes
- class `<c>` cannot extend itself

**Example**
```kqa
.export main
.type
    S : struct { x : int32 }
    C : class extends S { public y : int32 }
.text
    .fn main()
    .text
        ret
    .end
```
```text
example.kqa:4:23: error[KQA-E214]: `S` is not a class: a class can only extend classes
   4 |     C : class extends S { public y : int32 }
     |                       ^
```

**Fix.** Extend classes only.

### KQA-E215 — Actor class required

An actor class extends a plain class, or a plain class extends an actor class.

**Messages**
- actor class `<c>` may only extend another actor class; `<p>` is not declared `actor class`
- class `<c>` cannot extend actor class `<p>`

**Example**
```kqa
.export main
.type
    Base : class { public x : int32 }
    Worker : actor class extends Base { public y : int32 }
.text
    .fn main()
    .text
        ret
    .end
```
```text
example.kqa:4:34: error[KQA-E215]: actor class `Worker` may only extend another actor class; `Base` is not declared `actor class`
   4 |     Worker : actor class extends Base { public y : int32 }
     |                                  ^^^^
```

**Fix.** Keep actor classes and plain classes in separate hierarchies.

### KQA-E216 — Unknown or undefined type

A type operand or a method's class names no type, or a `forward` type is never defined.

**Messages**
- unknown type `<n>`
- expected a type, found <operand>
- `<cls>` is not a type of this file nor an `.extern <cls> type`
- `<n>` is declared `forward` but never defined

**Example**
```kqa
.export main
.type
    forward Node : struct
.text
    .fn main()
    .text
        ret
    .end
```
```text
example.kqa:3:13: error[KQA-E216]: `Node` is declared `forward` but never defined
   3 |     forward Node : struct
     |             ^^^^
```

**Fix.** Declare the type in `.type` or with `.extern … type`.

### KQA-E217 — Wrong `ret` form

`ret` without a slot in a function that declares a result, or with one in a function that declares none.

**Messages**
- `<f>` returns <type>: `ret` needs a slot
- `<f>` declares no result: `ret` takes no slot

**Example**
```kqa
.export main
.text
    .fn answer() -> int32
    .text
        ret
    .end
    .fn main()
    .text
        ret
    .end
```
```text
example.kqa:5:9: error[KQA-E217]: `answer` returns int32: `ret` needs a slot
   5 |         ret
     |         ^^^
```

**Fix.** Match `ret` to the function's `-> type`.

### KQA-E218 — Bad data declaration

A `.data` global has no initial value, has a type without literal values, or a `ptr` global is initialised with something that is not `null` or a global.

**Messages**
- `<n>` needs an initial value (use `.bss` for data without one)
- `<n>` is <type>, which has no literal value: declare it in `.bss`
- `<t>` is an external type: a `.data` global cannot be initialised with it (declare it in `.bss`)
- only a `ptr` global can be initialised with a name, and `<n>` is <type>
- `<v>` is a type: a `ptr` global is initialised with `null` or the name of a global, a label or a function
- `<v>` is declared after `<n>` in `.data`: a `.data` global can only point to one declared before it (or to a `.bss` global)

**Example**
```kqa
.export main
.data
    count : int32
.text
    .fn main()
    .text
        ret
    .end
```
```text
example.kqa:3:18: error[KQA-E218]: `count` needs an initial value (use `.bss` for data without one)
   3 |     count : int32
     |                  ^
```

**Fix.** Give a value, or declare the global in `.bss`.

### KQA-E219 — Not a slot

An operand that must be a slot is an immediate, a global, a function or another name.

**Messages**
- <operand> is not a slot (a parameter, a local or `r<k>`)

**Example**
```kqa
.export main
.text
    .fn main()
    .text
        add r0, 1, 2
        ret
    .end
```
```text
example.kqa:5:17: error[KQA-E219]: number `1` is not a slot (a parameter, a local or `r<k>`)
   5 |         add r0, 1, 2
     |                 ^
```

**Fix.** Move the value into a slot first.

### KQA-E220 — Slot taken

`r<k>` names the slot of a parameter or of a live local; or a local declared `at r<k>`
(guide 8.2) overlaps one.

**Messages**
- `r<k>` is the slot of `<name>`
- `<local>` at r<k> overlaps `<name>`, which holds r<k>[ to r<k>]
- the value of a stream goes to `r<k>`, the slot of `<name>` (`stream_next`: the slot after the flag is a named one)

**Example**
```kqa
.export main
.text
    .fn main()
    .local
        a : int32
        b : int64
    .text
        mov r1, 5
        ret
    .end
```
```text
example.kqa:8:13: error[KQA-E220]: `r1` is the slot of `b`
   8 |         mov r1, 5
     |             ^^
   help: name it `b`, or use a slot from r2
```

**Fix.** Use the name, or a slot above the named ones (the message suggests the first free
one); for `at`, a slot no live local holds.

### KQA-E221 — Slot type

A temporary is written with a type of another class than its first write, or read before any write typed it; a parameter or a local is written with a value of another class.

**Messages**
- `r<k>` is <T> since line <n>, written here as <U>
- `r<k>` is read before any write typed it
- `<name>` is <T>, written here as <U>

**Example**
```kqa
.export main
.text
    .fn main()
    .text
        mov r0, 1
        mov r1, 2.5
        mov r0, r1
        ret
    .end
```
```text
example.kqa:7:13: error[KQA-E221]: `r0` is int32 since line 5, written here as float64
   7 |         mov r0, r1
     |             ^^
   help: retype it with a modifier: `(float64) r0`
```

**Fix.** Retype the temporary with a modifier, use another slot, or convert with `cast` ([Chapter 7](07-slot-types.md)).

### KQA-E222 — Operand types

The operands of an arithmetic, bitwise or comparison instruction are of different classes, or of a class the operation does not have; or an argument of a `callk` to a function of the file, held in a parameter or a local, is of a type its parameter does not take (an integer of another width is taken; a temporary is not checked, nor anything after a by-value struct parameter).

**Messages**
- `<m>`: <T> and <U> do not mix (write the conversion)
- `<m>`: <T> and <U> do not mix
- `<m>` takes integers or floats
- `<m>` takes integers
- `<m>` is for integers
- `not` takes integers
- `<m>` has no form for <T>
- `<m>` compares at least one slot
- `<m>`: the first operand is a slot
- argument <i> of `<f>` (r<k>) is <T>, the parameter is <U>
- `stream_next` reads a stream or a `future`, not <T> (also `stream_next_within`)
- `<f>` gives a stream of <T>, not <U> (`stream_yield` in a function whose result is a `stream<T>`)
- `<f>` gives a stream: it returns without a value
- the time limit of `stream_next_within` is an int64 of milliseconds, not <T>

**Example**
```kqa
.export main
.text
    .fn main()
    .local
        a : int32
        b : int64
    .text
        mov a, 1
        mov b, 2
        add r2, a, b
        ret
    .end
```
```text
example.kqa:10:9: error[KQA-E222]: `add`: int32 and int64 do not mix (write the conversion)
   10 |         add r2, a, b
      |         ^^^
```

**Fix.** Convert one operand with `cast` first.

### KQA-E223 — Argument count

A `callk` or `callb` of a function of the file gives another number of arguments than its parameters.

**Messages**
- `<f>` takes <n> argument(s), the call says <m>

**Example**
```kqa
.export main
.text
    .fn twice(n : int32) -> int32
    .text
        add r1, n, n
        ret r1
    .end
    .fn main()
    .text
        mov r1, 4
        callk r0, twice, 2
        ret
    .end
```
```text
example.kqa:11:9: error[KQA-E223]: `twice` takes 1 argument, the call says 2
   11 |         callk r0, twice, 2
      |         ^^^^^
```

**Fix.** Pass one argument per parameter.

### KQA-E224 — Immediate too large

The function of a `syscall` is a constant of 256 or more.

**Messages**
- `syscall` takes a slot or a constant below 256 as its function

**Example**
```kqa
.export main
.text
    .fn main()
    .text
        mov r0, 0
        syscall r0, 512, r0
        ret
    .end
```
```text
example.kqa:6:9: error[KQA-E224]: `syscall` takes a slot or a constant below 256 as its function
   6 |         syscall r0, 512, r0
     |         ^^^^^^^
```

**Fix.** Write the function number into a slot: `syscall d, a, b`.

### KQA-E225 — Unsupported

A `ptr` global of `.data` is initialised with a label: labels live inside functions.

**Messages**
- a datum cannot hold a label …

**Fix.** Initialise the global with `null`.

### KQA-E226 — Jump out of reach

A compare-and-jump (`jeq`, `jne`, `jlt`, `jle`, `jgt`, `jge`, `jltu`, `jleu`) holds its offset in
8 bits: it reaches 127 words forward and 128 back. `jmp`, `jz`, `jnz`, `jnil` and `jnnil` hold
16 bits.

**Messages**
- the jump to `<label>` is <n> words away: a compare-and-jump reaches 127 words forward and 128 back; compare to a nearer label that does `jmp <label>`
- the jump to `<label>` is <n> words away: beyond the 16-bit reach of the instruction

**Example**: `jlt a, 0, away` followed by 200 instructions before `away:`
```text
example.kqa:8:9: error[KQA-E226]: the jump to `away` is 200 words away: a compare-and-jump reaches 127 words forward and 128 back; compare to a nearer label that does `jmp away`
   8 |         jlt a, 0, away
     |         ^^^
```

**Fix.** Jump to a nearer label whose instruction is `jmp away`, or test the opposite
condition and jump over a `jmp away`.

### KQA-E227 — Result function runs past its end

A function declared with a result (`-> T`) must not run past its last word: it ends on `ret`,
`halt`, `jmp`, `throw` or `rethrow`.

**Messages**
- `<function>` has a result but can run past its last instruction: end it with `ret`

**Example**
```kqa
.export main
.text
    .fn twice(a : int32) -> int32
    .text
        add r1, a, a
    .end

    .fn main()
    .text
        mov r1, 2
        callk r0, twice, 1
        halt r0
    .end
```
```text
example.kqa:3:9: error[KQA-E227]: `twice` has a result but can run past its last instruction: end it with `ret`
   3 |     .fn twice(a : int32) -> int32
     |         ^^^^^
```

**Fix.** End the function with `ret` and the result.

### KQA-E228 — Library not on the library path

An `.extern … from <library>` without a fingerprint takes it from the library's compatibility
section ([25.6](25-linker-directives.md#256-the-compatibility-section)): `<library>.kqs` or
`<library>.kqd` in a directory of `kqa -l`, which is not there or has no section.

**Messages**
- `` no library `<library>` with a compatibility section is on the library path (`-l`): write the fingerprint of `<name>`, or give the library's directory ``

**Example**
```kqa
.extern core_make fn from core
.export main
.text
    .fn main()
    .text
        callk r1, core_make, 0
        mov r2, (int64) r1
        halt r2
    .end
```
```text
example.kqa:1:22: error[KQA-E228]: no library `core` with a compatibility section is on the library path (`-l`): write the fingerprint of `core_make`, or give the library's directory
```

**Fix.** Give `kqa -l` the directory of the library the file is written against; or write the
fingerprint (`= 0x04d340c35793b941`).

### KQA-E229 — Symbol the library does not offer

The library an `.extern` names after `from` is on the library path, but its section does not
offer the symbol, or a member of it the file uses: the file was written against another
version of it.

**Messages**
- `` `<library>` does not offer `<name>`: the file was written against another version of it ``

**Fix.** Assemble against the library the file was written for, or correct the name.

### KQA-E230 — Fingerprint without `from`

A fingerprint names a declaration of a library: an `.extern` that writes one names its library
with `from` first.

**Messages**
- `` a fingerprint names a declaration of a library: write `from <library>` before it ``

**Example**
```kqa
.extern core_make fn = 0x04d340c35793b941
```

**Fix.** Write `from <library>` before the fingerprint
(`.extern core_make fn from core = 0x04d340c35793b941`).

### KQA-E231 — Global mark of no global

`.constant` and `.frozen` mark a global the file defines, in `.data` or `.bss`
([25.4 bis](25-linker-directives.md#254-bis-constant-and-frozen)).

**Messages**
- `` `<name>` is not a global of this file: `.constant` and `.frozen` mark a global of `.data` or `.bss` ``

**Example**
```kqa
.constant missing
.data
    present : int32 1
```

**Fix.** Name a global of the file, or remove the line.

### KQA-E232 — Written name of no type of its own

`T written "…"` names a type the same `.type` section declares: a struct, a class, an interface,
an enum or a variant, defined there ([5.15](05-user-defined-types.md#515-written-names)). An alias,
a primitive, a `forward` declaration alone or an external type has none.

**Messages**
- `` `<name>` has no declaration of its own in this `.type` ``

**Example**
```kqa
.type
    Id : int64
    Id written "m.Id"
```

**Fix.** Write the name of the type the alias names, or remove the line.

### KQA-E233 — Type written twice

A type has one written name.

**Messages**
- `` `<name>` already has the written name "<text>" ``

**Example**
```kqa
.type
    P : struct { x : int32 }
    P written "m.P"
    P written "n.P"
```

**Fix.** Keep one line.

### KQA-E234 — Bad written name

A written name is 1 to 1024 bytes of text, without a control character.

**Messages**
- `` the written name of `<name>` is empty, longer than 1024 bytes or holds a control character ``

**Example**
```kqa
.type
    P : struct { x : int32 }
    P written ""
```

**Fix.** Write the name as the source writes it (`geo.Point`).

## D.4 Input/output and internal errors (KQA-E900–E999)

| Code | Meaning |
|---|---|
| [KQA-E900](#kqa-e900--io-error) | I/O error |
| [KQA-E999](#kqa-e999--internal-assembler-error) | Internal assembler error |

### KQA-E900 — I/O error

`kqa` cannot read the source file or write the object file.

**Messages**
- cannot read the file: <reason>
- cannot write the object file: <reason>

**Example**: `kqa -o build/prog.kqo prog.kqa` when `build/` cannot be written:
```text
build/prog.kqo: error[KQA-E900]: cannot write the object file: 
```

**Fix.** Check the paths and the permissions.

### KQA-E999 — Internal assembler error

The assembler met a case it does not handle: an error of the assembler itself, never of the
source. A jump to a label that is not placed in its function is KQA-E204 (a label is local to
its function: an `.extern … label` cannot be a jump's target), a jump out of reach KQA-E226.

**Messages**
- internal assembler error: <detail>

**Fix.** Report it, with the source that gives it.
