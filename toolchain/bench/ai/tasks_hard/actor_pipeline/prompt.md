Write a Koloq program that processes numbers through a pipeline of three actors (`actor class`), each knowing the next one:

1. the first stage receives each number and forwards its square;
2. the second stage forwards only the values that are multiples of 3 (the others are dropped, and it counts them);
3. the last stage collects the values it receives, in the order they arrive.

The program reads integers from standard input, one per line, until the end of the input (no line is empty), and sends each one to the first stage as a message, without waiting. When the input ends, it asks the first stage for the result; that request must travel down the pipeline behind the numbers already sent, so that the answer counts all of them. Then print:
- `dropped: D` (the number of values the second stage dropped);
- `kept: K` (the number of values the last stage received);
- `values: V1 V2 …` (the values it received, in order, separated by single spaces; `values:` alone when none);
- `sum: S` (their sum).
