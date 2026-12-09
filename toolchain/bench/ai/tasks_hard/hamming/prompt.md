Write a Koloq program about the numbers whose only prime factors are 2, 3 and 5 (1, 2, 3, 4, 5, 6, 8, 9, 10, 12, …). It takes two command-line arguments N and L (positive integers, N ≤ 1500, L ≤ 10^12).

Produce these numbers with a generator function returning `iterator<int64>` (using `yield`) that never ends: it yields them in increasing order, each once. Write a second generator that takes an `iterator<int64>` and yields only its values that are below a limit, stopping at the first one that is not. Use them to print:
- `first: A, B, C, …`: the first N numbers, separated by `, `;
- `last: X`: the N-th one;
- `below L: C`: how many of them are smaller than L, counted with the second generator.
