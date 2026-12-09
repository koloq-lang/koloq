Write a Koloq program that takes two command-line arguments N and K (positive integers, K ≤ N) and computes the sum 1 + 2 + … + N with K worker actors.

Split 1..N into K contiguous ranges of near-equal size, spawn one `actor class Worker` per range, send each its range with `async` (each worker returns the sum of its range), wait for all the results with `await all_responses(...)`, and print:
- one line per worker, in range order: `worker I: A..B = S` (I from 1);
- then `total: T`.
The first ranges take the extra numbers when N is not a multiple of K.
