# 2. Program Structure

An NXA source file is a sequence of lines. One line holds one statement: a directive, a
declaration, a label or an instruction. Anything left on a line after its statement is an
error (`KQA-E108`).

## 2.1 The parts of a file

```kqa
.export main                        ; symbols other units may use
.extern native io_println fn        ; symbols this unit uses but does not define
.extern koloq_exception type

.type                               ; user types
    Point : struct { x : int32, y : int32 }

.data                               ; global variables with an initial value
    greeting : string "Hello"
    scale    : int32 42

.bss                                ; global variables set to zero
    counter  : int64

.text                               ; functions
    .fn main()
    .text
        mov   r1, [greeting]
        calln r0, io_println, 1
        mov   r2, 0
        halt  r2
    .end
```

| Part | Holds |
|---|---|
| `.export` | one exported symbol per line: a function, a global, or a type (whose methods are exported with it), an `.extern` type included (re-exported) |
| `.export required` | an exported symbol the linker must keep even when nothing refers to it ([Chapter 25](25-linker-directives.md)) |
| `.extern` | one external symbol per line ([2.3](#23-external-symbols)) |
| `.type` | type declarations ([Chapter 5](05-user-defined-types.md)) |
| `.data` | global variables with their initial value ([Chapter 4](04-data-types.md)) |
| `.bss` | global variables without one: they start as zero |
| `.text` | functions, and only functions ([Chapter 6](06-functions.md)) |

## 2.2 Order of the parts

- The `.export` and `.extern` lines come first, then the `.type` section, if there is one.
- After them, `.data`, `.bss` and `.text` follow in any order. Each section runs until the
  next of these three directives, and each may appear several times: a second `.data`
  adds more globals.
- A `.type` section ends at `.data`, `.bss` or `.text`, and cannot be reopened after them;
  `.export` and `.extern` cannot appear inside a section (`KQA-E104`).
- A type must be declared before it is used, by `.type` or by `.extern … type`; a struct or
  a class can be declared `forward` first ([5.4](05-user-defined-types.md#54-forward-declarations)).
- A global or a function may be used before its declaration.

## 2.3 External symbols

```
.extern [native] <name> ( fn | data | type | label )
```

| Form | Declares |
|---|---|
| `.extern helper fn` | a function another unit defines, called with `callk` |
| `.extern Class@method fn` | a method another unit defines, called directly with `callk` |
| `.extern native io_println fn` | a native function of the VM, called with `calln` ([Chapter 20](20-native-functions-and-system-calls.md)) |
| `.extern counter data` | a global variable of another unit, read and written as `[counter]` |
| `.extern koloq_exception type` | a type of another unit: usable wherever a type is expected |
| `.extern start label` | a label of another unit; accepted, but no instruction can use it, since a jump never leaves its function |

Only a function can be `native` (`KQA-E207`); the name of a native must be one the VM
knows (`KQA-E208`). A symbol declared `.extern` cannot be exported (`KQA-E206`).

An external type has no layout in this unit: its fields are still named, and the linker
places them in the type it links with; `.extern T type` may say what the type is, a kind or
the type an alias names ([15.2](15-objects-and-fields.md#152-fields-by-name)).

## 2.4 Exports

```kqa
.export main
.export counter
.export Shape                       ; the type and its methods Shape@...
.export required koloq_division_by_zero_exception
```

An exported symbol must be defined in the file (`KQA-E206`). The executable's entry point,
`main` unless `kql -e` names another, must be an exported function.

## 2.5 Comments, identifiers and labels

A comment starts with `;` and runs to the end of the line.

An **identifier** starts with a letter, `_` or `$` and continues with letters, digits, `_`,
`$` and `#`: `kqdis` writes `o#53` for one of two locals both named `o`, `ptr#1` for an
unnamed type and `$c1` for a compiler temporary, and the listing assembles back.
A dot followed by a letter or a digit continues it: `p.x`, `Shape.area` and `t.0` are
single identifiers, which the instructions read as a field, a method or a tuple's element. `@` joins two identifiers into a method
name: `Shape@area`.

A name that is not an identifier is written **between backquotes**: anything up to the next
backquote on the line, not empty. `kqdis` writes this way the functions of an operator
(`` A@`operator_+_s89bbfc8b0b` ``) and the instances of a generic type (`` `A<int32>` ``), so
that their listing assembles back; the backquotes are not part of the name. A missing
closing backquote is `KQA-E008`. A member of such a type, `Type.member` (a method an actor
call or `callm` names, a signal), is written whole between backquotes,
`` `Box<a.B>.get` ``, and divides at its first `.` outside the angle brackets: the type
`Box<a.B>`, the member `get`.

```kqa
.export `odd name!`
.text
    .fn `odd name!`() -> int32
    .text
        mov r0, 7
        ret r0
    .end
```

The reserved words cannot name anything:

```
int8 uint8 int16 uint16 int32 uint32 int64 uint64 float float32 float64 bool
char wchar string ptr block extern export required native true false null
struct tuple enum variant array fn iter class extends virtual static public
private protected forward actor future interface implements transient signal
exclusive
```

The last five came with the interfaces (`interface`, `implements`), the class modifiers
(`exclusive`) and the member modifiers (`transient`, `signal`): a name spelled like one of
them, as in a listing written before, is written between backquotes.

`r0` … `r255` (a lowercase `r`, then a decimal number without a leading zero) name slots
([Chapter 3](03-frames-and-slots.md)); they cannot name a parameter, a local or a label.

A **label** is an identifier followed by `:`, alone on its line. It marks the next
instruction of its function as a jump target. Labels belong to functions: a label at the
top level of `.text` is an error (`KQA-E112`), and a label name is unique within its
function.

```kqa
    .fn count_down(n : int32)
    .text
    again:
        jle  n, 0, done
        sub  n, n, 1
        jmp  again
    done:
        ret
    .end
```

## 2.6 Directives

| Directive | Where | Meaning |
|---|---|---|
| `.export`, `.extern` | top of the file | symbols across units |
| `.package` | top of the file | the package of the compatibility section ([25.6](25-linker-directives.md#256-the-compatibility-section)) |
| `.type`, `.data`, `.bss`, `.text` | top level | sections |
| `.fn name(params) [-> type]` | `.text` | starts a function |
| `.local` | after `.fn` or `.block` | the locals of the function or block |
| `.frame N` | after `.local`, before `.text` of a `.fn` | the frame size, when larger than the one computed |
| `.text` | after `.fn` / `.block` header | starts the body |
| `.block name` | in a body | a scope with its own locals ([Chapter 8](08-blocks.md)) |
| `.end` | closes `.fn` and `.block` | |

Any other directive is unknown (`KQA-E006`).
