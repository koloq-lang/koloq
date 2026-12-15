# 5. Split into modules

`src/lib.kq` now holds money, products, the catalog, orders and the till. You split it
into modules, each with one subject, and you document them: `koloq doc` turns the
documentation comments into a site, and `koloq test` runs their examples.

## One module per subject

A package's library is the module named like the package, `shop`, in `src/`. Each
sub-directory of `src/` is a **sub-module**: `src/catalog/` holds `shop.catalog`,
`src/orders/` holds `shop.orders`.

```text
src/
├── lib.kq              module shop: money, Cents, ShopException
├── catalog/
│   └── catalog.kq      module shop.catalog: Product, SaleProduct, Catalog
├── orders/
│   └── orders.kq       module shop.orders: Status, Line, Order, Till
└── main.kq             the program
```

Each file starts with its `module` line, then the modules it uses:

```koloq from=shop/05/src/lib.kq#module
/#
The library of `shop`: money, and what goes wrong. Its products are in `shop.catalog`,
its orders in `shop.orders`.
#/
module shop
```

```koloq from=shop/05/src/catalog/catalog.kq#module
/# The products of the shop, and the catalog that finds them by code. #/
module shop.catalog

import shop
```

```koloq from=shop/05/src/orders/orders.kq#module
/# The orders of the shop, and the till that takes their payment. #/
module shop.orders

import io
import shop
import shop.catalog as cat
```

Move each class into its module, unchanged; the whole files are in
[`shop/05/src/`](shop/05/src/). A name from another module is written with that module's
name: `shop.Cents`, `shop.money(…)`. `import shop.catalog as cat` gives the module a
shorter name, so `orders.kq` writes `cat.Product`. Only what a module marks `export` is
visible from the others: the fields `private` hides stay inside their class.

A module and its sub-modules are compiled into the one library of the package,
`shop.kqs`. The program imports what it uses:

```koloq from=shop/05/src/main.kq#imports
program main

import io
import shop
import shop.catalog as cat
import shop.orders
```

and writes `cat.Catalog()`, `shop.orders.Till()`. `koloq run` prints what it printed in
step 4.

## Document as you go

A documentation comment, `/# … #/`, goes right before what it documents. Its first
sentence is a summary; tags give the rest:

```koloq from=shop/05/src/lib.kq#money
/#
An amount written with its two decimals.
@param amount  The amount, in cents.
@returns       The amount in units, a dot, then its two decimals.
@example
    shop.money(8400)   // => "84.00"
    shop.money(5)      // => "0.05"
#/
export fn money(amount : Cents) -> string {
    return "{amount / 100}.{amount % 100:02}"
}
```

- `@param` describes a parameter by its name, `@returns` the result, `@throws` an
  exception the function may raise.
- `@example` shows how to call it. A line that ends with `// => <value>` says what the
  call gives, and `koloq test` checks it.

```sh
koloq test
```

```text
   Compiling shop 0.1.0
test shop ... ok
test doc/shop.money ... ok
koloq test: 2 passed, 0 failed (test programs and doc examples)
```

The example of `shop.money` ran as a test of its own, `doc/shop.money`: the documentation
cannot drift from the code without a test failing.

## Publish the documentation

```sh
koloq doc
```

```text
  shop 0.1.0 -> …/shop/target/doc/shop
…/shop/target/doc/index.html
```

Open `target/doc/index.html` in a browser. The package's page lists `shop`, its
sub-modules `shop.catalog` and `shop.orders`, and every exported name with its summary;
each one has its page with its parameters, its result, its exceptions and its examples.
It is the same tool, `koloq-doc`, that writes the reference of the standard library.

## What you learned

- A package's library is a module and its sub-modules, one directory each under `src/`.
- `import` brings a module in, `as` gives it a short name, `export` decides what others see.
- Documentation comments (`/# … #/`) with `@param`, `@returns`, `@throws`, `@example`.
- `koloq doc` writes the package's documentation; `koloq test` runs its examples.

This is the end of the short path: you can write, test, debug and document a program.
The next steps add the standard library, generics and lambdas, the command line, actors,
a server, profiling and distribution.

**Read next**: [Modules and imports](../guide/45-modules-imports.md),
[Documentation comments](../guide/47-doc-comments.md),
[`koloq-doc`](../guide/appendix-f-koloq-doc.md), [`koloq`](../guide/appendix-g-koloq.md).
Next step: [6. Read the catalog](06-read-the-catalog.md).
