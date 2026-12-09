Write a Koloq program that reads a JSON document from standard input (on one line): an array of objects `{"name": string, "price": number, "qty": integer}`.

Print two lines:
- `total: T` where T is the sum of price × qty, with exactly two decimals;
- `top: NAME` where NAME is the name of the line with the largest price × qty (the first one on a tie).

If the array is empty, print `total: 0.00` and `top: -`.
