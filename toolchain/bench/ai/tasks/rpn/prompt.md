Write a Koloq program that evaluates reverse-Polish integer expressions read from standard input, one per line, until the end of input (the input contains no blank line). Tokens are separated by spaces: integers (possibly negative) and the operators `+`, `-`, `*`, `/` (integer division truncated toward zero).

For each line print the result, or:
- `error: stack underflow` when an operator lacks operands,
- `error: division by zero`,
- `error: bad expression` when the line leaves more or fewer than one value, or has an unknown token.

An error on one line does not stop the program.
