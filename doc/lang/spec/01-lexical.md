# 1. Lexical structure

**Status: audited (2026-10-31).** Rules marked *untested* have no test program yet.

This chapter defines how the text of a source file is cut into tokens: characters, line
ends, comments, identifiers, keywords, literals, operators. The grammar that combines
the tokens is chapter 2.

Error tests named `core/…` are in `tests/lang/core/programs/`; run-time tests named
`vmlang/…` are in `tests/vm/lang/programs/`.

## 1.1 Source text

1. A source file is UTF-8 text, in a file whose name ends in `.kq`; anything else is a
   compile-time error at its line (`KQC-E901`). A byte order mark at the very start of the
   file is ignored; columns are counted without it. Elsewhere, it is an unexpected
   character. *(tested by `native_fixes__source_with_a_byte_order_mark`)*
2. A line ends at a line feed (LF), a carriage return and line feed (CR LF), or a carriage
   return alone. A line end is white space: a statement ends where its grammar ends, and two
   statements may share a line, `;` between them (2.5 rule 1, 6.1).
3. Spaces and tabs separate tokens and are otherwise ignored.
4. Positions are given as a line and a column, both counted from 1, the column in
   characters.

## 1.2 Comments

1. `//` begins a comment that runs to the end of the line.
2. `/*` begins a block comment that ends at the first `*/`; block comments do not nest. A
   `#/` inside one, with no `/#` opened in that comment, is a compile-time error (`KQC-E004`).
3. `/#` begins a documentation comment that ends at the first `#/`; it documents the
   declaration that follows (12.5).
4. A comment has no effect on the program. *(tested by `core/statement_basic`)*

## 1.3 Identifiers and keywords

1. An identifier is a sequence of letters, digits and `_` that does not begin with a
   digit; letters are those of any script (`café` is an identifier). A combining mark is
   no letter: a letter written with one (`e` then U+0301) is refused, its composed form
   is not. Identifiers are case-sensitive. *(tested by `vmlang/313_spec_lexical`)*
2. These words are **keywords** and cannot be identifiers:

   `and` `array` `async` `await` `bool` `break` `cast` `catch` `char` `class` `clone` `const`
   `continue` `else` `enum` `export` `extends` `extension` `false`
   `finally` `float` `float32` `float64` `fn` `for` `freeze` `from` `frozen` `future` `global` `if`
   `import` `in` `init` `int` `int8` `int16` `int32` `int64` `is` `isfrom` `iterator`
   `map` `match` `module` `mov` `new` `nil` `not` `numeric` `operator` `or` `override`
   `pointer` `private` `program` `protected` `replyto` `required` `rethrow` `return` `self`
   `signed` `spawn` `static` `string` `struct` `super` `throw` `true` `try` `tuple`
   `typealias` `typedef` `uint8` `uint16` `uint32` `uint64` `unsigned` `val` `var`
   `variant` `virtual` `while` `within` `yield` `_`

   `init` names constructors (8.2); `constructor` is an identifier like any other.
   *(tested by `vmlang/313_spec_lexical` and `lang/native_identifiers__constructor_is_an_identifier` (tests/lang/regression), `replyto` by `regression/lc12_replyto__a_reserved_word`, `freeze` and `frozen` by `regression/frozen__freeze_is_a_reserved_word` and `regression/frozen__frozen_is_a_reserved_word`)*
3. `actor` is a keyword only at the start of a declaration, before `class`; elsewhere it
   is an identifier. *(tested by `vmlang/125_actor_as_identifier`,
   `compiler_fixes__actor_is_a_name_but_before_class` (tests/lang/regression))*
4. `exclusive` is a keyword only at the start of a declaration, before `class` or
   `partial` (8.15); `transient` only in a class body, before `var` or `val` (8.14).
   Elsewhere both are identifiers. *(tested by
   `lc4__exclusive_and_transient_are_names` (tests/lang/regression))*
4 bis. `interface` is a keyword only before an interface's name at the top level, or after
   `actor` (15.1, 15.7); `implements` only after a class's name and its `extends` list, or
   after an extension's header (15.2, 15.11); `partial` only before `class` (2.1). Elsewhere
   the three are identifiers.
4 ter. `abstract` is a keyword only at the start of a class's declaration, before `class`,
   `actor`, `partial` or `exclusive`, and before `fn` in a class's body (8.16); elsewhere it is
   an identifier.
5. The words of signals (11.13) are keywords only where they begin their construct:
   `signal` in the body of a class or an interface, before the signal's name; `handles` after
   the parameters of a method; `emit`, `subscribe` and `unsubscribe` at the start of a
   statement, before a name (`subscribe` and `unsubscribe` before `self` too). Elsewhere they
   are identifiers. *(tested by `regression/signals__declared_and_received`,
   `regression/signals__emitted_and_subscribed`)*

## 1.4 Literals

1. **Integers.** Decimal digits (`1234`), or a prefix and digits of its base: `0x` (hex),
   `0o` (octal), `0b` (binary). There is no sign in a literal (`-1` is the operator `-`
   applied to `1`). The type of an integer literal is given by 3.2 rule 3. *(tested by
   `vmlang/313_spec_lexical`, `vmlang/152_bitwise_wide_literal_mask`)*
1 bis. **Digit separators.** A `_` between two digits of a number counts for nothing:
   `1_000_000`, `0xFF_FF`, `0b1010_0101`, `1_000.000_5`. Anywhere else -- at the start or the
   end of the digits, doubled, beside the point, the exponent's `e` or a base's prefix
   (`1__0`, `0x_FF`, `1_.5`) -- it is a compile-time error (`KQC-E009`), once a number.
   *(tested by `small_syntax__digit_separators_and_exponents`,
   `small_syntax__a_misplaced_digit_separator`)*
2. **Floats.** Decimal digits, a point, decimal digits (`3.14`, `5.0`), then an optional
   **exponent**: `e` or `E`, an optional sign, decimal digits (`1.5e-3`, `6.02E23`). A literal
   with an exponent is a float without a point too: `1e9` is the `float64` 1000000000.0. An
   `e` and its sign without a digit (`1e+`, `1.5e-`) is a compile-time error (`KQC-E009`).
   *(tested by `vmlang/313_spec_lexical`, `small_syntax__digit_separators_and_exponents`,
   `small_syntax__an_exponent_without_digits`)*
3. **Booleans.** `true`, `false`.
4. **Characters.** One character between single quotes: `'a'`, `'€'`, or an escape
   (rule 6). `''` is a compile-time error (`KQC-E007`). *(tested by
   `vmlang/176_char_literal_escape_sequences`)*
5. **Strings.** Characters between double quotes, with the escapes of rule 6. A string
   may hold formatted placeholders `{expression}` and `{expression:spec}` (5.9 and the
   guide, chapter 22); `{{` and `}}` stand for the braces themselves. **A raw string**
   `r"…"` takes its characters as written: no escape, no placeholder; a backslash still
   keeps a following `"` from ending it, and both are kept. **A string may span lines**, raw
   or not: a line break written between its quotes is one of its characters, as the source
   file has it (a line feed, or a carriage return then a line feed), and the spaces at the
   start of the next line are kept too.
   *(tested by `core/formatted_string`, `core/formatted_string_errors`,
   `literals__a_string_spans_lines`)*
6. **Escapes.** `\n` (line feed), `\r` (carriage return), `\t` (tab), `\\`, `\'`, `\"`,
   `\0` (null), `\a` (bell, 7), `\b` (backspace, 8), `\e` (escape, 27), `\f` (form feed,
   12), `\v` (vertical tab, 11), `\x` followed by exactly two hexadecimal digits up to
   `\x7f` (`'\x01'`; above it, a compile-time error),
   and `\u` followed by the code point of a character, written as an integer literal:
   decimal by default (`'\u8364'` is €, `'\u9731'` is ☃), or with its prefix
   (`'\u0x2603'` is ☃). A code point above `0x10FFFF` or in the surrogate range
   `0xD800`–`0xDFFF` is a compile-time error, as is any other escape.
   *(tested by `vmlang/176_char_literal_escape_sequences`, `vmlang/313_spec_lexical`)*
7. **`nil`** is the null pointer or function value (3.9, 7.5).

## 1.5 Operators and punctuation

1. The operators and punctuation are:

   `+` `-` `*` `/` `/:` `%` `&` `|` `^` `~` `<<` `>>` `==` `!=` `<` `>` `<=` `>=`
   `&&` `||` `=` `+=` `-=` `++` `--` `->` `..` `..=` `.` `?.` `??` `,` `:` `;` `?` `@` `#`
   `(` `)` `[` `]` `{` `}` `<` `>` `|` (lambda parameters)

2. A token is the longest sequence of characters that forms one: `->` is one token, not
   `-` and `>`; `/:` is floor division, not `/` and `:`. There is no `!` operator
   (`not`); `!=` is one token.
