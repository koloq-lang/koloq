# Appendix C — Operator Precedence

Operators are listed from **highest** precedence (binds tightest) to **lowest**. Within
the same level, evaluation is left-to-right unless noted. Use parentheses to override
precedence.

| Level | Operators | Description | Associativity |
|-------|-----------|-------------|---------------|
| 1 | `()` `[]` `.` `?.` | Grouping, indexing/slicing, member access (`?.`: only when not `nil`), call | left |
| 2 | `&` `@` (unary) | Address-of, the address a pointer holds | right |
| 3 | `+` `-` `~` (unary), `cast<T>()` | Unary operators, conversion | right |
| 4 | `*` `/` `/:` `%` | Multiplication, division, floor division, modulo | left |
| 5 | `+` `-` | Addition, subtraction (also string/array `+`) | left |
| 6 | `<<` `>>` | Bit shifts | left |
| 7 | `&` | Bitwise AND | left |
| 8 | `^` | Bitwise XOR | left |
| 9 | `\|` | Bitwise OR | left |
| 10 | `<` `>` `<=` `>=` `==` `!=` `is` `isfrom` `in` | Comparison, equality, type and membership tests | left |
| 11 | `not` | Logical NOT, of a whole comparison | right |
| 12 | `and` `&&` | Logical AND (short-circuit) | left |
| 13 | `or` `\|\|` | Logical OR (short-circuit) | left |
| 14 | `??` | The left operand, or the right one when the left is `nil` | right |
| 15 | `? :` | Conditional (ternary) expression | right |

## Notes

- The bitwise operators bind tighter than the comparisons: `a & 1 == 0` is
  `(a & 1) == 0`, and `1 | 2 & 3` is `1 | (2 & 3)`. `and` binds tighter than `or`:
  `x or y and z` is `x or (y and z)`.
- `not` applies to a whole comparison: `not a == b` is `not (a == b)`.
- A range `a..b` binds looser than the shifts and tighter than `&`: `0..1 << 2` is
  `0..(1 << 2)`.
- `new` and `spawn` are no operators of a level: they begin an expression and take all of
  it, so `new Box(3).get()` is refused -- name the value first.
- The comparisons, equalities and `is`/`isfrom`/`in` share one level, read from left to
  right: `a < b == c` is `(a < b) == c`.
- The unary address-of `&` and `@` (the address a pointer holds) operate on pointers; see
  [Pointers](13-pointers.md). The binary `&` is bitwise AND.
- `/` between two integers is an integer division truncated toward zero (as in C), and
  a float division as soon as one operand is a float; `/:` is floor division (as
  Python's `//`); `%` is the remainder of `/`. All share level 4 with `*`. See
  [Arithmetic & Bitwise Operators §19.1](19-arithmetic-bitwise-operators.md).
- The ternary expression is written `condition ? value : alternative` — see
  [Logical & Comparison Operators §20.3](20-logical-comparison-operators.md).
- `?.` and `??`, for a value that may be `nil`, are described in
  [Logical & Comparison Operators §20.4](20-logical-comparison-operators.md#204--and--references-that-may-be-nil).
- `is` distinguishes exact type identity; `isfrom` follows typedef chains and class
  hierarchies — see [Type Operators](21-type-operators.md).
- Assignment, the ten compound assignments (`+=` … `>>=`), `++` and `--` are statements, not
  sub-expressions.

> This table is that of the specification,
> [5.2](../spec/05-expressions.md#52-operators-and-precedence). Unlike C, the bitwise
> operators bind tighter than the comparisons. When in doubt, parenthesize.
