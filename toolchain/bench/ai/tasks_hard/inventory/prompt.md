Write a Koloq program that keeps a stock, driven by commands read from standard input until the end of the input (no line is empty). Report the errors with your own exception classes: a base class for stock errors, and one subclass per kind of error below, each carrying what its message needs.

Commands (words separated by single spaces; SKU is a word, QTY a positive integer, PRICE a non-negative integer in cents):
- `add SKU QTY PRICE`: adds QTY units; a new SKU takes PRICE as its price; an existing SKU must have that price, else the error `price mismatch for SKU: is P, given PRICE`;
- `sell SKU QTY`: removes QTY units; errors `unknown sku SKU` and `insufficient stock for SKU: have H, want QTY`; a SKU sold down to 0 units stays known;
- `report`: one line per SKU in byte order, `SKU QTY VALUE` (VALUE = QTY × price, in cents), then `stock value: V`.

A line that is not one of these commands (wrong word, wrong number of words, a QTY that is not a positive integer, a PRICE that is not a non-negative integer) is the error `bad command: LINE`.

A command in error changes nothing and prints `error: MESSAGE`. At the end of the input, print `errors: E`; the program exits with status 0 when E is 0, and 1 otherwise.
