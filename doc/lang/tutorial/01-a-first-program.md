# 1. A first program

You create the `shop` package and write its first program: it adds up the prices of an
order and its tax. You build and run it with `koloq`, then read what the compiler says
about a mistake.

## Create the package

```sh
koloq new shop
cd shop
```

`koloq` is the package manager: it creates, builds, runs and tests packages. `koloq new`
wrote a package that already runs:

```text
shop/
├── koloq.toml      the manifest: the package's name, version and what it builds
├── .gitignore      keeps out of git what koloq builds (target/)
├── src/
│   ├── lib.kq      the library: the application's logic
│   └── main.kq     the program: where it starts
└── tests/
    └── shop.kq     a test of the library
```

```sh
koloq run
```

```text
   Compiling shop 0.1.0
Hello, world!
```

`koloq run` compiled the package, then ran its program. The `Compiling` line is
`koloq`'s, on the error stream; the program's own output is the rest.

## The program

A source file is either a `program`, which has a `main` function where it starts, or a
`module`, which other files import. Replace `src/main.kq` with this program. It starts with
its kind, then the modules it uses:

```koloq from=shop/01/src/main.kq#head
program main

import io
```

`program main` says the file is a program; `import io` brings in the standard library's input
and output module, which prints. Then the tax rate, a constant:

```koloq from=shop/01/src/main.kq#vat
// The rate of the value-added tax, in percent.
const VAT_PERCENT : int64 = 20
```

`const` declares a value known when the program is compiled; its type, `int64`, is a 64-bit
integer. Money is counted in **cents**, as whole numbers: an integer never rounds a price.

A function takes typed parameters and says what it returns after `->`:

```koloq from=shop/01/src/main.kq#total
// The total of an order, tax included, in cents.
fn total(prices : array<int64>) -> int64 {
    var sum : int64 = 0
    for var price in prices {
        sum += price
    }
    return sum + sum * VAT_PERCENT / 100
}
```

`array<int64>` is an array of `int64`. `for var price in prices` runs its body once for
each element, in order.

`main` builds an order and prints its total:

```koloq from=shop/01/src/main.kq#main
fn main() {
    val order : array<int64> = [4500, 1250, 1250]
    val cents = total(order)
    io.println("{order.len()} items, {cents / 100}.{cents % 100:02} with tax")
}
```

`val cents` has no type written: the compiler takes the type of `total`'s result. In a
string, `{cents % 100:02}` formats the value on two digits, with a leading zero.
`io.println` comes from the `io` the file imported. The whole file is
[`shop/01/src/main.kq`](shop/01/src/main.kq).

```sh
koloq run
```

```text from=shop/01/run.out
3 items, 84.00 with tax
```

## When the compiler says no

Make a mistake on purpose: declare `cents` as an `int32`, a 32-bit integer.

```koloq no-check
    val cents : int32 = total(order)
```

```sh
koloq run
```

```text
   Compiling shop 0.1.0
koloq: error: kqc failed (exit 1): …
Compiling program: shop
…/shop/src/main.kq:27:25: error[KQC-E240]: Invalid assignment: a value of type 'int64' does not go in a place of type 'int32'
   27 |     val cents : int32 = total(order)
      |                         ^
Compilation failure (1 error)
```

`koloq` first says that the compiler, `kqc`, failed, with the command it ran (cut short
here). Then comes the compiler's message: the file, the line and the column, the error's
code and what is wrong.
An `int64` does not fit an `int32` without saying so, so the compiler refuses to narrow it.
Put the line back as it was.

## What you learned

- A package has a manifest, `koloq.toml`, its sources in `src/` and its tests in `tests/`.
- A `program` starts at `main`; `import` brings in a module.
- `const` for a value known at compile time, `fn` for a function, `for … in` to go
  through an array.
- `koloq run` builds and runs; the compiler's errors give a place and a code.

**Read next**: [Program structure](../guide/02-program-structure.md),
[Functions](../guide/27-functions.md), [Loops](../guide/24-loops.md), [Arrays](../guide/09-arrays.md),
[Format specifiers](../guide/appendix-d-format-specifiers.md).
Next step: [2. Shape the data](02-shape-the-data.md).
