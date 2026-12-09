Write a Koloq program that reads one JSON document from standard input, on one line, and writes a JSON summary of it on standard output, on one line.

The input is an object `{"orders": [...]}`. Each order is an object with `"id"` (a string), `"customer"` (a string), `"status"` (`"paid"`, `"cancelled"` or `"pending"`) and `"items"`, an array of objects `{"sku": string, "qty": integer, "price": integer}` (prices in cents). Orders may hold other keys, to be ignored.

Only the orders whose status is `"paid"` count. The output is the object:

`{"customers":[{"name":N,"orders":K,"total":T},...],"skus":{SKU:Q,...},"skipped":[ID,...]}`

- `customers`: one object per customer with at least one paid order, sorted by name in byte order; K is its number of paid orders and T the sum of qty × price over their items;
- `skus`: for each SKU sold in a paid order, its total quantity; the keys sorted in byte order;
- `skipped`: the ids of the orders that are not paid, in input order.

Write it compact: no space or line break anywhere outside strings, keys in the order shown above. Strings are written as JSON strings (with `\"` and `\\` escaped).
