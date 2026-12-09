Write a Koloq program that simulates a bank account. Define a class `Account` holding a balance in cents (starting at 0), and an exception class `InsufficientFunds` that `withdraw` throws when the amount is larger than the balance (the balance is then unchanged).

Read commands from standard input, one per line, until the end of input (no blank line):
- `deposit N` adds N cents and prints `ok`;
- `withdraw N` removes N cents and prints `ok`, or prints `refused: balance B` when the account throws `InsufficientFunds` (B the current balance);
- `balance` prints the balance as `B.CC` (euros and cents, two digits for the cents).
