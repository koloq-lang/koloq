# 2. Shape the data

An order is more than a list of prices: it has products, quantities and a status. You give
`shop` types of its own, and you let the editor help you write them.

## Open the package in the editor

Open the `shop` folder in Visual Studio Code. The extension starts `koloq-lsp`, the language
server of the toolchain, on the package. Open `src/main.kq` and try what it gives you as
you type the code of this step:

- **diagnostics**: a mistake is underlined as soon as you type it, with the compiler's
  message and code;
- **completion**: after `catalog.` or `Status.`, the members you can write;
- **hover**: the mouse on a name shows its type, and its documentation once it has a
  documentation comment (step 5);
- **go to definition**: F12 on a name opens its declaration, in your package or in the
  standard library.

## Types of your own

Add these declarations to `src/main.kq`, after the constant:

```koloq from=shop/02/src/main.kq#types
// An amount of money, in cents.
typedef Cents int64

// Where an order is in its life.
enum Status { OPEN, PAID, SHIPPED }

// A product of the catalog.
struct Product { name : string, price : Cents }

// A line of an order: which product, how many.
struct Line { product : string, quantity : int64 }
```

- `typedef Cents int64` makes `Cents` a type of its own, stored as an `int64`. A
  signature that says `Cents` says what the number means.
- `enum Status` names the states of an order. `Status.OPEN` is a value of it; printed, it
  shows its name.
- A `struct` groups named fields. It is a **value**: assigning a struct copies it, and two
  structs with the same fields are equal.

A small function writes an amount of cents the way a customer reads it:

```koloq from=shop/02/src/main.kq#money
// An amount written with its two decimals: 8400 is "84.00".
fn money(amount : Cents) -> string {
    return "{amount / 100}.{amount % 100:02}"
}
```

## Arrays and maps

The catalog is a `map`: it finds a product by its code. Its type, `map<string, struct
Product>`, says the keys are strings and the values products. A literal map is written
between braces, a literal struct too:

```koloq from=shop/02/src/main.kq#catalog
val catalog : map<string, struct Product> = {
    "lamp": { name: "Desk lamp", price: 4500 },
    "bulb": { name: "LED bulb", price: 625 }
}
```

The total now goes through the lines of an order, and finds each product in the catalog:

```koloq from=shop/02/src/main.kq#total
// The total of the lines, tax included.
fn total(catalog : map<string, struct Product>, lines : array<struct Line>) -> Cents {
    var sum : Cents = 0
    for var line in lines {
        sum += catalog[line.product].price * line.quantity
    }
    return sum + sum * VAT_PERCENT / 100
}
```

`catalog[line.product]` reads the map; a key it does not hold throws an exception (step 4
is about them). `main` builds an order and moves its status on:

```koloq from=shop/02/src/main.kq#order
val lines : array<struct Line> = [
    { product: "lamp", quantity: 1 },
    { product: "bulb", quantity: 2 }
]
var status = Status.OPEN
io.println("{lines.len()} lines, {money(total(catalog, lines))}, {status}")
status = Status.PAID
io.println("now {status}")
```

The whole file is [`shop/02/src/main.kq`](shop/02/src/main.kq).

```sh
koloq run
```

```text from=shop/02/run.out
2 lines, 69.00, OPEN
now PAID
```

## What you learned

- `struct` groups fields into a value, copied when it is assigned.
- `enum` names a set of states; `typedef` gives a type a name of its own.
- `array<T>` and `map<K, V>` are the everyday collections, written as literals with `[…]`
  and `{…}`.
- The editor shows errors, types and documentation as you type.

**Read next**: [Structs](../guide/15-structs.md), [Enums](../guide/16-enums.md),
[typedef and typealias](../guide/17-typedef-typealias.md), [Maps](../guide/11-maps.md),
[the language server](../guide/appendix-h-koloq-lsp.md).
Next step: [3. Products and orders](03-products-and-orders.md).
