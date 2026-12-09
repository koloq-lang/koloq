Write a Koloq program that reads text from standard input until the end of input (no blank line) and prints every distinct e-mail address it contains, one per line, in alphabetical order.

An e-mail address here is: one or more of `A-Z a-z 0-9 . _ % + -`, then `@`, then one or more labels of `A-Z a-z 0-9 -` separated by dots, ending with a dot and two or more letters. Addresses are compared as written (case-sensitive). Use the `regex` module.
