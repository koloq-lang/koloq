Write a Koloq program around a generic bounded buffer. Define a generic class `Ring<T>` with a capacity fixed at creation, that keeps the last values pushed: pushing into a full ring drops its oldest value. It offers `push(value)`, `pop()` (removes and returns the oldest value), `len()`, and a way to list its values from the oldest to the newest.

The program reads commands from standard input until the end of the input (no line is empty) and keeps two rings: one of 64-bit integers and one of strings, both of capacity C, given as the only command-line argument (a positive integer). The commands are:

- `int V`: push the integer V into the integer ring;
- `str S`: push the rest of the line after `str ` (one space) into the string ring;
- `pop int` / `pop str`: remove the oldest value of that ring and print it; print `empty` when the ring is empty;
- `show`: print `ints: [A, B, C] sum=S` (the values from oldest to newest, separated by `, `; S their sum, 0 when empty) and then `strs: ["x", "y"]` (each string between double quotes);
- anything else: print `unknown: LINE`.
