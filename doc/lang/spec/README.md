# The Koloq Specification, v1.0

This directory holds the normative definition of Koloq v1.0; the
[Language Guide](../guide/README.md) teaches it.

## Versions

Until the 1.0 release, Koloq is in
**beta**: this specification describes the language as it is decided, and it may still
change — together with the tools, the libraries, the bytecode and the library ABI — when
the beta shows a change is needed. Compatibility guarantees begin with 1.0.

## What this specification is

The guide teaches the language through examples. This specification **defines** it: what
a program means, what a conforming implementation must do, and what it may choose. Where
the two disagree, this specification is right and the guide is fixed.

- **Normative words.** *must*, *must not*, *may* and *should* are used as in RFC 2119.
  Text marked *Note* or *Example* is not normative.
- **Observable behavior only.** The specification describes what a program can observe:
  its output, its exit status, the exceptions it raises, the diagnostics the compiler
  gives. It does not prescribe how an implementation reaches it (instruction set,
  register model, memory layout), except in the chapter on the executable format.
- **The implementation.** Koloq v1.0 has one implementation: the native compiler
  (`kqc`, written in Koloq) and the C virtual machine (`kqvm`).
- **Deviations.** Where the implementation does not yet follow a rule of this
  specification, the rule says so in a *Deviation* paragraph.
  A deviation is a defect of the implementation, never a second rule.
- **Every rule has a test.** A normative rule names the test program that checks it, in
  `tests/`. A rule without a test is marked *untested* until it has one.

## Chapters

| # | Chapter | Covers | Status | Sources today |
|---|---|---|---|---|
| 1 | Lexical structure | characters, tokens, comments, identifiers, keywords, literals | **audited** (2026-10-31) | guide 07, appendix B |
| 2 | Grammar | the complete grammar, checked against the native parser | **audited** (2026-10-31) | appendix A |
| 3 | Types | primitive types and families, arrays, tuples, maps, variants, pointers, structs, enums, `typedef`/`typealias`, generics, function types; conversions | **audited** (2026-10-31) | guide 05, 06, 08 to 18 |
| 4 | Declarations and scopes | `var`, `val`, `const`; scopes; use before declaration; immutability | **audited** (2026-10-31) | guide 04 |
| 5 | Expressions | evaluation order, operators and precedence, conditions, equality, membership, constants and overflow | **audited** (2026-10-31) | guide 19 to 22, appendix C |
| 6 | Statements | `if`, `while`, `for`, `match`, flow control, returning on every path | **audited** (2026-10-31) | guide 23 to 26 |
| 7 | Functions | parameters and overloading, default values, argument mutability, lambdas and captures, generators, extensions | **audited** (2026-10-31) | guide 14, 27 to 30 |
| 8 | Classes | members and access, constructors, inheritance (single and multiple), virtual methods and `override`, operators, extensions (interfaces: chapter 15), `transient` fields, `exclusive class` | **audited** (2026-10-31); 8.14, 8.15 **written** (2026-11-18) | guide 31 to 36 |
| 15 | [Interfaces](15-interfaces.md) | interfaces and actor interfaces: declaration, generic interfaces, `implements`, virtual by rule and the relay, a value of an interface type, extensions on an interface, across libraries, the formats | **written** (2026-11-17) | guide 138 |
| 16 | [Compilation policies](16-policies.md) | the policy file, which rule applies, what is checked (imports, the deduction, uses of declarations), the generic rules, naming the policies, the diagnostics | **written** (2026-12-03); 16.4 `impure-val-initializer` read, not yet checked | guide 142 |
| 9 | Exceptions | `throw`, `try`/`catch`/`finally`, nesting, the standard hierarchy | **audited** (2026-10-30) | guide 37, 48 |
| 10 | Memory | values and references, `clone` and `mov`, what the garbage collector guarantees, values written as bytes (`serialize`) | **audited** (2026-10-30); 10.5 **written** (2026-11-17); 10.2 rules 5 and 6, 10.3 rules 2 to 6, 10.4 rule 1, 10.5 rule 7 **written** (2026-11-18) | guide 42, 60, 91; `doc/format/serialize.md` |
| 11 | Actors | actor classes, `spawn`, isolation, messages and futures, module values read by actors, lifecycle and stopping from outside, supervision and restart policies, an actor's heap and stack, listing the actors, bounded mailboxes (actor interfaces: chapter 15) | **audited** (2026-10-31); 11.6 rule 6, 11.8 rule 3, 11.9 rules 4 and 5, 11.11 **written** (2026-11-17) | guide 38 to 44, 88 |
| 12 | Modules | modules and imports, exports, annotations, documentation comments, libraries loaded while the program runs | **audited** (2026-10-31); 12.6 **written** (2026-11-17); 12.7 **written** (2026-11-18) | guide 45 to 47, 89, 92; `doc/format/kqd.md` |
| 13 | Native interface | the boundary with C: FFI calls and callbacks | **audited** (2026-10-31) | guide 89, 90 |
| 14 | [Executable format](14-executable-format.md) | the four kinds of file, how a file identifies itself, what a VM and a linker accept or refuse, compatibility; the layouts in `doc/format/` | **written** (2026-11-05); 14.6 rules 4 to 6 **written** (2026-11-18) | `doc/format/` |

The standard library is specified module by module in the guide (chapters 48 onwards);
the guide's index marks the modules that are experimental.

## Decisions of the v1.0 freeze

The language decisions taken for v1.0 (2026-10-23 and 24) are rules of this
specification. Each goes into the chapter that defines its subject.

| Decision | Rule | Chapter | Implemented |
|---|---|---|---|
| L1 | the arguments of a call are evaluated from left to right | 5 | yes |
| L2 | an actor may read a module `val` of plain data; it reads a copy | 11 | yes |
| L3 | restart policies `on-failure`, `always`, `never` | 11 | yes |
| L4 | a condition is a `bool`, the ternary's included; tuple indexing, widening `==` and `is tuple<…>` | 5, 3 | yes |
| L5 | `in` on a string looks for any `char` expression | 5 | yes |
| L6 | `match` on an enum; a pattern matched again is an error | 6 | yes |
| L7 | the arguments of `spawn<T>` are checked as those of `T(...)` | 11 | yes |
| L8 | every constructor calls a constructor of each base explicitly; `override` needs a parent method | 8 | yes |
| L9 | an integer constant must fit an operator's parameter; operators are inherited; `!=` is derived from `==` | 8 | yes |
| L10 | an enum value cannot name another value of its enum | 3 | yes |
| L11 | a typedef of a number keeps its operators, unary ones included | 3 | yes |
| L12 | — (a defect, not a rule) | — | — |
| L13 | an untyped integer constant is `int32` if it fits, else `int64` | 3, 4 | yes |
| L14 | `enum \| enum` is an integer of the enum's base type | 3 | yes |
| L15 | equality of tuples and structs is structural, a variant by its tag then its payload | 5, 3 | yes |
| L16 | mixed signs need a `cast`, safe widenings stay implicit; comparisons are mathematical | 3 | yes |
| L18 | a capturing lambda cannot be an FFI callback | 13 | yes |
| L19 | a shift by the width or more gives 0 (or -1); a negative count raises | 5 | yes |
| L20 | redefining a virtual method requires `override` | 8 | yes |
| L21 | every constructor assigns every `val` attribute without initializer | 8 | yes |
| L22 | a member found through two bases is ambiguous unless qualified or redefined | 8 | yes |
| L23 | multiple inheritance keeps the diamond: a common base is copied once per path | 8 | yes |
| L24 | an `await` that would close a cycle of waiting actors raises `ActorException` | 11 | yes |
| L25 | an array is copied by an assignment, a map is shared | 3 | yes |
| L26 | a string cast to an integer it does not fit raises `TypeCastException` | 3 | yes |
| L27 | a cast of a variant to a member it does not hold raises `TypeCastException` | 3 | yes |
| L28 | `string<N>` holds at most `N` characters | 3 | yes |
| — | an actor held as `Actor` is tested and cast by the class it was spawned as | 3, 11 | yes |
| — | `''` is not a character literal | 1 | yes |

## How a chapter is written

1. Start from the guide and from what the implementation does, rule by rule.
2. For each rule, check the native compiler and the C VM against it with a test program;
   a rule the implementation breaks is either a defect (a *Deviation*) or
   a question for the language owner.
3. Name the test that checks the rule. Programs that only exist as specification today
   (`tests/lang/core/programs`) become tests here.
4. Mark the chapter *written* in the table above.
