# 6. Statements

**Status: audited (2026-10-31).** Rules marked *untested* have no test program yet.

This chapter defines the statements: blocks, assignments, conditionals, loops, `match`,
and the statements that leave a loop or a function. Declarations are in chapter 4,
exceptions (`throw`, `try`) in chapter 9, the messages of actors (`await`, `async`) in
chapter 11.

Error tests named `core/…` are in `tests/lang/core/programs/`; run-time tests named
`vmlang/…` are in `tests/vm/lang/programs/`.

## 6.1 Blocks and statements

1. A block `{ … }` holds statements, run in order; its declarations are local to it
   (4.4). Statements are separated by line ends, or by `;` between two statements on the
   same line. A `;` at the end of a line, before `}`, or alone is a compile-time error.
   *(tested by `core/statement_basic`, `core/semicolon_invalid`)*
2. **Assignment.** `x = e` stores the value of `e` into a variable, an element (`a[i]`,
   `m[k]`), a field (`s.f`) or through a pointer (3.9). The value must convert implicitly
   to the target's type (3.14). **A compound assignment** `x op= e`, for the ten operators
   `+ - * / % & | ^ << >>`, is `x = x op (e)`, with the operator's rules (chapter 5, and
   an operator a class declares, 8); `x++` and `x--` add and subtract one. They are
   statements, not expressions (5.2). The place of a compound assignment is read and
   written: a call in it (`t[f()] *= 2`) would run twice and is a compile-time error.
   *(tested by `small_syntax__compound_assignments`, `small_syntax__a_compound_place_with_a_call`)*
3. The target must be changeable: assigning a `val`, a `const`, something reached
   through a `val` (4.1), a slice or the result of a call is a compile-time error.
   *(tested by `native_fixes__a_call_is_no_target`)*
   A character of a string is no target either: a string cannot be changed in place
   (3.3), and `s[i] = c` is a compile-time error (`A string cannot be changed in place`);
   a new string is built (`+`, `substring`, a `text.StringBuilder`). *(as in Kotlin, C# and Go; tested by
   `native_fixes__string_not_changed_in_place`)*

4. **A call as a statement.** A call whose function returns a value must use it, or
   discard it with `_ = f()`; a call standing alone is a compile-time error
   (`Function return value must be used or explicitly discarded with '_ ='`). A message to
   an actor is not concerned (11.3). *(tested by `vmlang/231_discard_extension_call`)*
5. `(a, b) = t` destructures a tuple (3.6).

## 6.2 `if`

1. `if c s1 else s2`: `c` is a `bool` (decision L4); `s1` and `s2` are a block or a
   single statement. The parentheses around `c` are optional. `else if` chains.
   *(tested by `core/statement_if_while`)*

## 6.3 `while`

1. `while c body` evaluates `c` before each pass and runs `body` while it is `true`.
   `c` is a `bool`; the parentheses around it are optional; `body` is a block or a single
   statement. *(tested by `core/statement_if_while`)*

## 6.4 `for … in`

1. `for x in e body` runs `body` once for each value of `e`, which is a **range**
   `a..b`, an **array**, or an **iterator**. `for var x in e` declares `x` in the loop;
   `for x in e` uses an existing variable, of a type each value converts to implicitly
   (3.14), and each value is converted; for a range it is an integer that takes both
   bounds. *(tested by `core/statement_for`, `vmlang/214_for_var_over_array`,
   `vmlang/60_generator_for_loop`, `native_fixes__for_converts_its_elements`,
   `native_fixes__for_variable_must_take_the_values`)*
2. **Range.** `a..b` gives the integers from `a` included to `b` excluded, in increasing
   order; **`a..=b`** includes `b` (it is `a..b + 1`): `1..=3` gives 1, 2, 3, `0..=0` gives
   0, `0..0` nothing. *(tested by `small_syntax__inclusive_ranges`)* `a` and `b` are evaluated once, before the first pass. A range whose `a` is
   greater than `b` gives no value; written with two constants, it is a compile-time
   error (`Range min must not be greater than max`). The variable that `for var` declares
   is an `int32`, or wider when a bound does not fit one: a `uint64` for a `uint64` bound,
   an `int64` for an `int64` or a `uint32`. *(tested by `vmlang/308_spec_statements`,
   `native_fixes__for_over_a_wide_range`)*
3. **Array.** The expression is evaluated once. The values are the elements the array has
   when the loop begins, in order; elements appended during the loop are not visited, and
   an element removed makes the loop raise `OutOfBoundException` when it reaches its
   place. A **string** gives its characters the same way; a map gives its entries (rule 9).
   *(tested by
   `vmlang/308_spec_statements`)*
4. **Iterator.** The values are those the iterator yields, until it ends (7.6). A loop in a
   generator follows the same rules, and keeps its place and all its variables across a
   `yield`. *(tested by `native_fixes__generator_keeps_its_loops`)*
5. Assigning the loop variable in the body does not change the values that follow.
   After a range loop that ran to its end, an existing loop variable holds `b`.
   *(tested by `vmlang/308_spec_statements`)*
6. **Stream.** `for await x in s body` reads the stream `s` (11.15): each pass waits for its
   next value; `within ms` bounds each wait. A stream is read with `for await` only, and
   `for await` reads a stream only (`KQC-E358`). *(tested by
   `regression/streams__read_with_for_await`, `…__read_without_await`,
   `…__for_await_over_an_array`)*
7. **Destructuring.** `for val (k, n) in pairs` and `for var { name, age } in people`
   declare the names of a target (4.6) and give them each element in turn, destructured:
   each element is a tuple or a struct the target fits. *(tested by
   `lcg__a_declaration_destructures_a_tuple_or_a_struct`)*
8. **An object.** When the class of `e` holds `root.Iterable<T>`, `e.iter()` is called once,
   before the first pass, and the loop walks the iterator it gives; each value is a `T`. A
   class that does not hold it is refused, even with an `iter()`. *(tested by
   `lcg__a_for_walks_an_iterable_and_a_map`, `lcg__a_for_over_no_iterable`)*
9. **A map.** `for var e in m` walks the entries of the map, each a `tuple<K, V>`, in the order
   of `m.keys()`: `for val (k, v) in m` destructures them (rule 7). The keys walked are those
   the map has when the loop begins; a key removed before its turn is skipped, one added is
   not visited, and each value is read at its turn (`m.entries()`, `stdext`). *(tested by
   `lcg__a_for_walks_an_iterable_and_a_map`)*

## 6.5 `match`

1. `match (v) { p1: s1 … _: sn }` compares `v`, an integer, a `char`, a `string`, an
   enum, a variant, a class instance, a tuple or a struct, with the patterns of each branch in turn, and runs the statement or block of
   the first branch that matches. *(tested by `core/statement_match`, `vmlang/10_match`)*
2. A pattern is a constant of the type of `v`, a range `a..b` of constant integers or
   characters (`b` excluded, as in 6.4) or `a..=b` (`b` included: `'a'..='z'`), or several of these separated by commas; anything
   else is a compile-time error (`KQC-E290`). On an enum, the patterns are its values,
   without ranges. `_` matches anything, and comes last in a branch's list. A negative
   number is a constant (`-1: …`): on a line of its own, followed by `:` or `,`, it begins
   a branch, and ends the statement of the branch before it. *(decision L6;
   tested by `vmlang/296_match_enum_and_ranges`, `native_fixes__match_on_a_range_of_chars`,
   `native_fixes__a_pattern_is_a_constant`, `match__negative_patterns_and_values`)*
3. A pattern that the earlier patterns of the same `match` already match entirely is a
   compile-time error (`KQC-E291`, `Pattern already matched by an earlier one`): the same
   value, a value or a range inside earlier ranges, anything after a `_`. A range that
   only overlaps them is allowed: the first pattern wins on what they share.
   *(decision L6; tested by `core/match_pattern_errors`,
   `native_fixes__nothing_after_the_default`)*
4. **Exhaustiveness.** A `match` on an enum or a variant without `_` gives every member a branch;
   otherwise it is a compile-time error that names the members forgotten (`KQC-E359`).
   Such a `match` is complete: should its value be no member (a value a native made), it
   raises `TypeCastException`. On an integer, a `char` or a `string`, when no branch
   matches, nothing runs.
   *(tested by `vmlang/308_spec_statements`, `regression/lcg__a_complete_match_ends_a_path`,
   `regression/lcg__a_match_forgets_a_member`)*
5. **Guards.** A branch may end its patterns with `if` and a boolean, its guard:
   `1..10 if strict: …`. The branch is taken when one of its patterns matches and the guard
   holds; otherwise the next branches are tried. A guard that is not a boolean is
   `KQC-E212`. A guarded branch may not run: it makes no later pattern a repeat
   (rule 3), a guarded `_` is no default, and it does not count for rule 4.
   *(tested by `regression/lcg__a_match_branch_with_a_guard`,
   `regression/lcg__a_match_guard_is_a_boolean`)*

6. **Types.** On a variant or a class instance, a pattern is a type: a member of the
   variant, tested as `is` tests it; on an instance, a class of its hierarchy, which takes
   that class and every class deriving from it, as `isfrom`. Another type is `KQC-E290`; a
   member written twice, or a class after one it derives from, is `KQC-E291`. A variant
   without `_` gives every member a branch (rule 4, `KQC-E359`); an instance is covered by
   `_` only. In the branch of one type pattern, a subject that is a plain name -- a
   parameter, a `val`, a local the branch and its guard do not assign -- has that type, as
   after `is` (3.15 rule 5): its guard sees it so too.
   *(tested by `regression/lcg__a_match_on_types_narrows_its_subject`,
   `regression/lcg__a_type_pattern_is_a_member`, `regression/lcg__a_match_forgets_a_variant_member`,
   `regression/lcg__a_derived_class_after_its_base`, `regression/lcg__a_subject_assigned_in_its_branch`)*

7. **Tuples and structs.** On a tuple, a pattern `(p1, p2, …)` compares it item by item,
   with as many items as the tuple has; on a struct, `{ f: p, … }` compares the fields
   named, a field left out taking any value. Each item is a constant, a range, `_`, or a
   pattern of the same kind, and patterns nest; a pattern in parentheses alone is that
   pattern. A pattern of another shape, a field the struct does not have, or a constant of
   another type is `KQC-E290`. Only `_` makes such a `match` complete.
   *(tested by `regression/lcg__a_match_on_a_tuple_and_a_struct`,
   `regression/lcg__a_tuple_pattern_of_another_size`, `regression/lcg__a_struct_pattern_names_no_field`)*

8. **As a value.** `match (v) { p: e … }` gives a value on the right of a declaration, of a
   `return` and of an assignment, and nowhere else. Each branch is one expression or a
   `throw`, never a block (a syntax error); `return` keeps its meaning. Such a `match` is
   complete whatever its subject -- `_`, or every member (rule 4) -- otherwise `KQC-E359`.
   Its branches have one type, which is its own: a literal goes into the type of the
   others (a negative one, `-3`, as well), and literals of several widths give the widest; other types differing are
   `KQC-E361`. The value then goes where the statement puts any value, converted as an
   assignment converts it; a match whose branches are all literals goes there as each
   literal would, and is computed in that type (`-> uint64` above the range of `int64`). There is no `if` used as a value: `c ? a : b` is one (5.7).
   *(tested by `regression/lcg__a_match_used_as_a_value`, `regression/lcg__a_match_value_is_complete`,
   `regression/lcg__a_match_value_of_two_types`, `regression/lcg__a_match_value_branch_is_no_block`,
   `regression/match__negative_patterns_and_values`, `regression/match__literals_take_their_destination`)*

## 6.6 Leaving a loop or a function

1. `break` leaves the innermost loop; `continue` goes to its next pass (for a `while`,
   to the test of its condition). Either outside a loop is a compile-time error
   (`Invalid usage of break`).
1 bis. **Labels.** A name and `:` just before a `for` or a `while` label the loop
   (`outer: for …`). `break name` and `continue name` act on the loop of that label, which
   encloses them, leaving the loops inside it and running the `finally` blocks on the way,
   as an unlabelled `break` does. A name no loop around has, or a loop labelled like one around it,
   is a compile-time error (`KQC-E355`). A label does not reach through a lambda. In the
   body of a `match`, `name: for` reads as a branch whose pattern is `name`: a labelled
   loop goes after the branch's colon (`1: outer: for …`) or in a block.
   *(tested by `small_syntax__labelled_break_and_continue`, `small_syntax__a_label_no_loop_has`,
   `small_syntax__a_label_used_twice`)*
2. `return e` leaves the function with the value of `e`, which converts implicitly to the
   function's result type; `return` alone leaves a function without a result type. In a
   generator, `return` ends the iterator (7.6). *(tested by `core/function_return`)*
3. **Every path returns.** A function with a result type must end every path by a
   `return` or a `throw`; otherwise it is a compile-time error (`A return statement is
   missing`). An `if` ends a path only with an `else` whose branches both end it; a
   `match` only when it is complete -- a `_` branch without a guard, or every member of its
   enum or variant (6.5 rule 4) -- every branch ending it; a `while true` only without a
   `break` of its own; a `try` when its block and every `catch` end it.
   *(tested by `core/function_return`)*

## 6.7 `using`

1. `using (f = e) block` evaluates `e`, whose type is a class that holds `root.Closeable`
   (`KQC-E367` otherwise), gives it to `f`, and runs `block`. When the block is left,
   whatever leaves it -- its end, `return`, `break`, `continue`, an exception -- `f.close()`
   is called, unless the value is `nil`. `f` is visible in the block only and is not given
   another value (`KQC-E241`); a `var` method is called on it. *(tested by
   `lcg__using_closes_what_it_holds`, `lcg__using_holds_no_closeable`)*
2. `using (a = e1, b = e2) block` is two nested `using`: `b` is closed before `a`, and when
   `e2` throws, `a` is closed already.
3. `using` is the `try … finally` it stands for (9.x): an exception `close()` throws replaces
   the one the block threw, as an exception of a `finally` does.
4. `root.Closeable` declares `fn close() var`; a class whose `close()` is not `var` holds it
   too. A class holds it by `implements Closeable`.

