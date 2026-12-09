Write a Koloq program that totals a ledger read as CSV from standard input (RFC 4180: fields separated by commas, a field may be quoted with `"`, and a quote inside a quoted field is written `""`; no field holds a line break; no line is empty). The first line is the header `date,customer,amount,note`.

Each amount is a decimal number with at most two digits after the point (`12`, `-3.5`, `1234.07`), possibly very large: the totals must be exact to the cent, whatever their size.

Print one line per customer, `CUSTOMER: TOTAL (N)` with TOTAL written with exactly two decimals (and a `-` when negative) and N its number of rows, by decreasing total, then by customer name in byte order for equal totals; then a last line `total: T`, the sum of all amounts. A ledger with only its header prints `total: 0.00`.
