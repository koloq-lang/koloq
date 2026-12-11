# 5. Expressions

**Status: audited (2026-10-31).** Rules marked *untested* have no test program yet.

This chapter defines how an expression is evaluated: the order of its operands, what each
operator computes, and when an expression is refused. Types and conversions are defined in
chapter 3; operators declared by a class in chapter 8.

## 5.1 Order of evaluation

1. The operands of a binary operator are evaluated from left to right, except where 5.6
   says the right one is not evaluated at all.
2. The arguments of a call, of a constructor, of `spawn<T>(...)` and of a message are
   evaluated **from left to right**, then the call is made; named arguments in the order
   they are written. A struct argument is its value when it was evaluated.
   *(tested by `tests/vm/lang/programs/336_argument_order.kq`)*
3. In an assignment, what names the place is evaluated before the value: in
   `a[i()] = f()`, `i()` then `f()`. *(tested by `native_fixes__assignment_left_to_right`
   (tests/lang/regression))*

## 5.2 Operators and precedence

From the tightest to the loosest. Operators of one level associate from left to right,
except levels 2, 3, 11, 14 and 15 (right to left).

| Level | Operators |
|---|---|
| 1 | grouping `( )`, call `f(...)`, index and slice `a[i]`, `a[i:j]`, member `x.m`, `x?.m` |
| 2 | unary `&` (address-of), `@` (the address a pointer holds) |
| 3 | unary `+`, `-`, `~`; `cast<T>(...)` |
| 4 | `*`, `/`, `/:`, `%` |
| 5 | `+`, `-` |
| 6 | `<<`, `>>` |
| 7 | `&` (bitwise and) |
| 8 | `^` |
| 9 | `\|` |
| 10 | `<`, `>`, `<=`, `>=`, `==`, `!=`, `is`, `isfrom`, `in` (one level) |
| 11 | `not` |
| 12 | `and`, `&&` |
| 13 | `or`, `\|\|` |
| 14 | `??` |
| 15 | `? :` (conditional) |

1. The bitwise operators bind tighter than the comparisons: `a & 1 == 0` is
   `(a & 1) == 0`.
2. The comparisons, the equalities and the type and membership tests share one level,
   read from left to right: `a < b == c` is `(a < b) == c`.
3. `not` applies to a whole comparison: `not a == b` is `not (a == b)`.
4. Assignment (`=`, `+=`, `-=`), `++` and `--` are statements (chapter 6), not
   operators of an expression.
5. A range `a..b` binds looser than the shifts and tighter than `&`: `0..1 << 2` is
   `0..(1 << 2)`, `1 + 1..2 * 3` is `(1 + 1)..(2 * 3)` (the grammar's `range`, chapter 2).
6. `new` and `spawn` are no operators of a level: they begin an expression and take all of
   it (chapter 2), so `new Box(3).get()` is refused -- give the value a name first.

Parentheses override precedence. *Tested by:* `vmlang/272_operator_precedence`
(levels 7 to 13 and 15: bitwise, comparisons, `not`, `and`, `or`, the conditional),
`vmlang/303_spec_expressions` (levels 4 to 6). Levels 1 to 3 against one another: checked
by probe programs, and a shift keeps the type of its left operand
(`native_fixes__shift_keeps_its_type`, tests/lang/regression).

## 5.3 Integer arithmetic

1. **Result type.** An operation on two integers of the same signedness is computed in the
   wider of the two types. An operation between a signed and an unsigned integer is
   computed in the smallest signed type that holds every value of both; with `uint64` and
   any signed type, there is none, and the operation is a compile-time error (a `cast`
   says what is meant). An integer literal takes the type of the other operand when its
   value fits it. *(decision L16; tested by `vmlang/254_mixed_sign_integers`,
   `vmlang/294_sign_conversions`)*
2. **Overflow wraps.** Integer arithmetic is two's complement in the width of the result
   type: `127 + 1` in `int8` is `-128`, `255 + 1` in `uint8` is `0`, and the negation of
   the smallest value of a signed type is that value. No exception is raised.
   *(tested by `vmlang/34_int_wraparound`, `vmlang/303_spec_expressions`)*
3. **Division `/`** of two integers truncates toward zero: `-7 / 2` is `-3`, `7 / -2` is
   `-3`.
4. **Floor division `/:`** rounds toward negative infinity: `-7 /: 2` is `-4`, `7 /: -2`
   is `-4`.
5. **Remainder `%`** is the remainder of `/`: `a == (a / b) * b + a % b`, so it has the
   sign of the dividend: `-7 % 2` is `-1`, `7 % -2` is `1`.
6. **Division by zero**, with `/`, `/:` or `%`, raises `DivisionByZeroException`.
7. **Shifts.** `<<` and `>>` have the type of the value shifted, whatever the type of the
   count. `>>` of a signed value is arithmetic (`-8 >> 1` is `-4`). *(decision L19, as
   in Go; tested by `vmlang/303_spec_expressions`)*
   - A count greater than or equal to the width of the type shifts every bit out: `<<`
     gives `0`, and `>>` gives `0`, or `-1` for a negative signed value. `1 << 32` in
   `int32` is `0`; `-8 >> 64` in `int64` is `-1`.
   - A negative count raises `OutOfBoundException`.
   - When both operands are constants, the shift is computed at compile time (5.10): a
     negative count is a compile-time error (`Negative shift count`), and so is a `<<`
     whose result does not fit its type (`1 << 40` given to an `int32`).

   *Note.* C leaves both cases undefined and Java masks the count (`1 << 32` is `1` in a
   Java `int`); Koloq does neither.
8. **Bitwise** `&`, `|`, `^`, `~` operate on the two's complement representation. `~` and
   `|`, `&`, `^` also apply to enums (chapter 3); `enum | enum` is an `int32`, the
   base type of every enum (3.11). *(decision L14; tested by
   `native_fixes__enum_bitwise_integer`, `vmlang/117_enum_bitflags`)*

## 5.4 Floating-point arithmetic

1. `float32` and `float64` follow IEEE 754 binary32 and binary64. A `float32` result is
   rounded to single precision at every operation, not only when it is stored, and a
   `float32` constant holds the same value as a variable. *(tested by
   `vmlang/159_float_arith_nested_and_cast`, `native_fixes__float32_constant`
   (tests/lang/regression))*
2. When one operand is a float, the other is converted to it; the result is `float64` if
   either operand is `float64`, else `float32`. `/` then divides as floats
   (`7.5 / 2` is `3.75`), and `/:` gives the floored quotient as a float (`7.5 /: 2.0` is
   `3.0`). `%` gives the remainder of the truncated division, as C's `fmod`: of the
   dividend's sign, as for integers (`5.5 % 2.0` is `1.5`, `-5.5 % 2.0` is `-1.5`), and
   the same whether it is computed when the program runs or folded from constants.
   *(tested by `native_fixes__float_remainder`)*
3. **Division by zero raises `DivisionByZeroException`**, for floats as for integers, `%`
   included: it does not produce an infinity or a NaN. *(tested by
   `vmlang/303_spec_expressions`, `native_fixes__float_remainder`)*
4. A NaN obtained otherwise (`(-1.0).sqrt()`) compares as IEEE 754 says: `x == x` is
   false and `x != x` is true for a NaN, and every ordering with a NaN is false, `<=` and
   `>=` included, as an operation and as the condition of a jump. *(tested by
   `vmlang/303_spec_expressions`, `native_fixes__nan_ordering`)*

## 5.5 Comparison and equality

1. **Numbers** compare by value, whatever their types: `u > i` for `u : uint8 = 200` and
   `i : int8 = -3` is true. A comparison never converts a negative value into a large
   unsigned one. An integer compared with a float is first converted to that float, and
   so rounded above 2^53: `i > f` is false for `i : int64 = 9007199254740993` and
   `f = 9007199254740992.0`. *(decision L16)*
2. **Strings** are equal when their contents are equal, wherever they were built. They are
   ordered by the code points of their characters, one after the other: `"Z" < "abc"` is
   true. *(tested by `vmlang/105_string_content_equality`, `vmlang/30_string_compare`)*
3. **Characters** compare by code point. **Enum values** compare by their numbers.
   *(tested by `vmlang/168_char_operand_comparison`, `vmlang/31_enum_compare`)*
4. **Arrays, tuples and structs** are equal when they have the same elements, or fields,
   compared in turn by these same rules. A **variant** inside one is equal to another
   when both hold the same type and equal values. *(decision L15; tested by
   `vmlang/150_array_structural_equality`, `vmlang/251_tuple_structural_equality`,
   `vmlang/287_variant_structural_equality`)*
5. **Class instances** compare with the `==` and `!=` their class declares or inherits
   (chapter 8). A class that has none cannot be compared, except with `nil`; a function
   value compares with `nil` too. Two maps do not compare, and booleans have no order.
   *(tested by `native_fixes__compared_with_nil`, `native_fixes__maps_are_not_compared`,
   `native_fixes__bools_have_no_order` (tests/lang/regression))*
6. **Two structs** of the same type are equal when their fields are, compared in turn by
   these rules, variants included. *(decision L15; tested by `vmlang/298_struct_equality`)*
   A float field is compared by value: two structs, tuples or arrays holding a NaN are not
   equal, and `0.0` equals `-0.0`. *(tested by
   `native_fixes__nan_in_a_record`)*

## 5.6 Logical operators

1. `and` (`&&`), `or` (`||`) and `not` take `bool` operands and give a `bool`. Any other
   operand type is a compile-time error.
2. `and` and `or` are **short-circuit**: the right operand of `and` is not evaluated when
   the left one is `false`, nor that of `or` when the left one is `true`.
   *(tested by `vmlang/106_logical_short_circuit`)*
3. **An expression is evaluated where it is written**, when and as many times as its place
   runs, and never before. This holds for every place that may not run -- the right operand
   of `and`, of `or` and of `??` (5.7 bis), a branch of `?:` (5.7), a guard or the value of
   a case of a `match`, the condition of an `else if` -- and for every place that may run
   several times: the condition of a `while`, the body of a lambda. A chain (`.m()`, `[i]`)
   after a `cast<T>(...)` or a parenthesized expression is no exception: it is accepted in
   all these places, and what it computes is computed there. In
   `x != 0 and (10 / x).abs() > 1`, nothing is divided when `x` is `0`. Such a chain is
   refused only in a value known when the program is compiled -- a constant, a default
   argument value, a `match` pattern (`KQC-E107`). *(tested by `chain_head__and_right`,
   `chain_head__or_right`, `chain_head__coalesce_right`, `chain_head__ternary_branch`,
   `chain_head__match_guard`, `chain_head__match_case_value`,
   `chain_head__while_condition`, `chain_head__where_it_runs`,
   `native_literals__refused_const_chain` (tests/lang/regression))*

## 5.7 The conditional expression

1. In `c ? a : b`, `c` must be a `bool`; any other type is a compile-time error
   (`The condition of ?: must be a bool`). *(decision L4; tested by
   `tests/lang/core/programs/ternary_condition_errors.kq`)*
2. `c` is evaluated first, then **only** the chosen branch.
3. The value is that of the chosen branch.
4. When the branches are numbers of different types, the result has the type an
   arithmetic operation between them has (5.3, 5.4), and the chosen branch is converted
   to it: `n < 0 ? 1 : 7.75` is a `float64`, `7.75` for `n = 3`. When they have no
   common type (`uint64` and a signed integer), it is a compile-time error (`The
   branches of ?: have no common type`). *(tested by `vmlang/316_ternary_common_type`)*
5. A number, a string and a `bool` have no common type: `c ? 1 : "a"` is the same error.
   *(tested by `compiler_fixes__a_ternary_of_a_number_and_a_string`)*

## 5.7 bis `?.` and `??`

1. **`r?.m`**, where `.` may be written, reads the member `m` of `r` -- a field, a method
   called, and the members, calls and indexes that follow it in the same chain -- only when
   `r` is not `nil`. The receiver `r` is a reference that may be `nil`: an object of a class
   or of an interface, or a pointer (rule 7). Another value is never `nil`, and is refused,
   and so is an actor reference, a call on which is a message, and a native address (rule 7)
   (`KQC-E368`, "the receiver of `?.` is never nil").
   *(tested by `regression/safe_nav__a_receiver_never_nil`, `regression/safe_nav__an_actor_receiver`)*
2. **The receiver is evaluated once.** When it is `nil`, the rest of the chain is skipped --
   its arguments are not evaluated -- and the chain is `nil`; otherwise the chain goes on
   as with `.`. A `nil` met further in the chain after a `.` raises `NullPointerException`
   as it does without `?.`: `r?.b?.c()` tests each one. *(tested by
   `regression/safe_nav__a_chain_is_skipped_on_nil`, `regression/safe_nav__users_and_addresses`)*
3. **The type of the chain** is the type of its last member. When that type is never `nil`
   (`u?.visits`, an `int32`), the chain has no value when its receiver is `nil`: it is the
   left operand of `??`, which gives that value, or the whole value of `_ = …`
   (`KQC-E369` otherwise, "… which is never nil: give its value when the receiver is nil
   with `??`"). A call written as a statement, `log?.close()`, is made only when `log` is
   not `nil`; a value it returns is used or discarded as with `.` (`_ = log?.write(x)`,
   `KQC-E263`). *(tested by `regression/safe_nav__a_value_chain_without_default`)*
4. **A chain with `?.` is not a place**: `r?.f = v`, `r?.f += v` and `r?.a[i] = v` are
   refused (`KQC-E370`). A method declared `var` is called through `?.` where it is through
   `.`: not on a variable or a parameter declared without `var`. *(tested by
   `regression/safe_nav__a_chain_is_no_place`)*
5. **`a ?? b`** is `a`, or `b` when `a` is `nil`; `a` is evaluated once, `b` only when `a`
   is `nil`. `a` is a reference or a pointer that may be `nil`, or a chain with `?.` (rule 3);
   another value is never `nil` and is refused (`KQC-E371`). `b` goes where a value of the
   type of `a` goes (`KQC-E240`), and the result has the type of `a` (for a pointer, rule 7
   says which). `??` is read from the right:
   `a ?? b ?? c` is `a ?? (b ?? c)`. *(tested by `regression/safe_nav__a_left_operand_never_nil`,
   `regression/safe_nav__a_chain_is_skipped_on_nil`)*
6. Neither changes what is known of `r`: after `r?.m()`, `r` may still be `nil`. There is no
   `?[` and no `??=`.
7. **A pointer may be `nil`**, and both operators take one. `p?.m` reads the member `m` of
   what `p` points to, as `p.m` does, only when `p` is not `nil`: a field of a struct, a
   method of an extension of the pointed type (`pi?.abs()` on a `pointer<int32>`). In
   `p ?? b`, when `b` is an address -- `nil`, `&x`, a pointer --, the result is the address
   `p`, or `b`, and has the type of `p`; otherwise it is **the value `p` points to**, or `b`
   when `p` is `nil`, and has the pointed type, where `b` goes (`pi ?? 0` is an `int32`). A
   native address (`lang.ffi.NativeAddress`, 3.9 rule 9) is compared with `nil` and never
   gone through: it is refused as the receiver of `?.` (`KQC-E368`, "the receiver of `?.` is
   a native address"). *(tested by `regression/safe_nav__pointers`,
   `regression/safe_nav__a_native_address_receiver`)*

## 5.8 Membership: `in`

1. `x in a` is true when an element of the array or list `a` is equal to `x` (5.5): a
   number is converted as a comparison converts it, a tuple written takes the type of the
   elements, and a class needs an `==`. In an array of variants, `x` is a variant of that
   type, or a value of one of its member types exactly, never converted (a literal goes in
   as it goes into the variant): `x in a` is true when an element is equal to `x` as `==`
   compares two variants -- the same member, the same value. A value of another type is a
   compile-time error (`KQC-E210`). *(tested by
   `native_fixes__in_converts_what_is_looked_for`, `maps__an_array_of_variants_is_searched`,
   `maps__in_variants_is_not_converted` (tests/lang/regression))*
2. `x in s`, for a string `s`, is true when `s` holds the character `x`. `x` must be of
   type `char`: a literal, a constant or a variable. *(decision L5; tested by
   `tests/lang/core/programs/in_operator.kq`, `vmlang/295_char_constant_and_typedef_unary`)*

3. `k in m`, for a `map<K, V>` `m`, is true when `m` has the **key** `k` (not a value); `k`
   converts to `K` as for `m[k]`, a key of another type is refused (`KQC-E210`). A `frozen`
   map or array, and one a typedef names, is looked into as the map or the array itself.
   *(tested by `small_syntax__in_a_map_and_a_range`, `small_syntax__in_a_frozen_map_and_a_named_one`)*
4. `x in a..b` is `a <= x and x < b`, and `x in a..=b` is `a <= x and x <= b`, for an integer
   `x`: a test of the bounds, the range never made; `x`, `a` and `b` are evaluated once
   each. A value that is no integer is refused (`KQC-E210`, `a range holds integers`).
   There is no `not in`: `not (x in r)`. *(tested by `small_syntax__in_a_map_and_a_range`,
   `small_syntax__in_a_range_of_a_string`)*

## 5.9 String and array operators

1. `+` concatenates two strings, or two arrays of the same element type.
2. `*` repeats a string a number of times, in either order (`"ab" * 3`, `3 * "ab"`), for
   a value as for a constant. *(tested by `native_fixes__float_beside_an_integer`
   (tests/lang/regression))*

3. A placeholder's specifier must suit the type of its value (appendix D): `{s:d}` on a
   string, `{f:x}` on a float are compile-time errors (`Format specifier 'x' does not apply
   to a value of type 'float64'`). A width and a precision count characters, not bytes:
   `{s:>4}` pads `"é€"` with two spaces. *(tested by
   `native_fixes__format_letter_of_another_type`, `native_fixes__format_float_under_integer`,
   `native_fixes__format_letters_that_fit`, `native_fixes__format_width_utf8`)*

## 5.10 Constant expressions

1. An expression made only of literals, constants (`const`) and operators on them is
   evaluated at compile time. A list literal is not a constant expression: a `const` of an
   array type is a compile-time error (`KQC-E222`); a `val` of a module holds an array. A
   tuple constant may hold lists: `const PAIR = ([1, 2], "x")`.
   An array size is a constant expression, and may also name a `val` of a module
   (3.5.1, `KQC-E314`).
2. A constant that does not fit the type it is given is a compile-time error
   (`Constant value … does not fit in int8`), whether it is written or computed.
   *(tested by `tests/lang/core/programs/declaration_order_errors.kq`)*
3. An integer constant given to an operator declared by a class must fit the type of its
   parameter, as an argument of a function must. *(decision L9; tested by
   `tests/lang/core/programs/operator_literal_errors.kq`)*

## 5.11 The text of a value

1. A placeholder `"{x}"` and `cast<string>(x)` write the text of `x`; a format specifier then
   applies to that text as a whole (appendix D). A number, a `bool`, a char and a string
   write themselves; an enum writes the name of its member (3.11 rule 5); an object writes
   what its class's `operator string` returns (8.9 rule 6).
2. **A struct, a tuple, an array and a map write their parts**, each by these rules:
   `Point { x: 1, y: 2 }`, `(1, "x")`, `[1, 2, 3]`, `[]`, `{"a": 1, "b": 2}` (a map's keys
   in the order of `keys()`, which is not defined). Inside them, a string is written
   between double quotes with the escapes of a literal (1.4 rule 6: `"a\"b"`), a char
   between single quotes (`'z'`). A list, a tuple or a map written in the placeholder or
   the cast itself (`{[1, 2]}`, `{(1, true)}`) has no text: give it a type first (a
   variable).
3. **A value with a part that has no text** -- a function value, a future, an iterator, an
   object whose class declares no `operator string` -- has none: `"{x}"` and
   `cast<string>(x)` are compile-time errors (`KQC-E210`, `KQC-E230`), whose message names
   the part. *(tested by `display__composites_by_default`,
   `display__a_part_without_a_text`)*
