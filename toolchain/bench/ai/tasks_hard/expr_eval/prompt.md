Write a Koloq program that evaluates arithmetic expressions read from standard input, one per line, until the end of the input (no line is empty).

An expression has integers (decimal digits, no sign), the binary operators `+`, `-`, `*`, `/`, the unary minus `-`, parentheses, and spaces anywhere between tokens. `*` and `/` bind tighter than `+` and `-`; binary operators are left-associative; the unary minus binds tighter than every binary operator (`-2*3` is `(-2)*3`). The arithmetic is on 64-bit integers, and `/` truncates toward zero (`-7/2` is `-3`).

For each line print one line:
- the value, when the line is a valid expression whose evaluation divides by nothing that is zero;
- `error: syntax at column C` when the line is not a valid expression: C is the column (from 1) of the first token where the expression cannot continue, and the length of the line plus 1 when the line ends too early. A character that is not a digit, an operator, a parenthesis or a space is a token of its own;
- `error: division by zero` when it is valid but divides by zero.

A syntax error is reported even when a division by zero comes before it on the line.
