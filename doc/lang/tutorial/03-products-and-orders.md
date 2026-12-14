# 3. Products and orders

A product on sale has a price that changes; an order adds lines and gets paid. Those are
objects with behavior: you write them as classes, in the package's library, and you test
them.

## The library and the program

`koloq new` split the package in two. `src/lib.kq` is the **library**, a `module` named
like the package: it holds the logic. `src/main.kq` is the **program**: it imports the
library and stays short. Tests import the library too, so what lives there can be tested.

Replace `src/lib.kq` with the shop's types. Its first lines declare the module, then what
step 2 had in `main.kq`, each with `export` so that other files can use it:

```koloq no-check
module shop

export const VAT_PERCENT : int64 = 20
export typedef Cents int64
export enum Status { OPEN, PAID, SHIPPED }
export fn money(amount : Cents) -> string { … }
```

A comment between `/#` and `#/` before a declaration is its **documentation**: the editor
shows it on hover, and step 5 publishes it. The whole file is
[`shop/03/src/lib.kq`](shop/03/src/lib.kq).

## A class

A class has fields, a constructor named `init`, and methods:

```koloq from=shop/03/src/lib.kq#product
/# A product of the catalog. #/
export class Product implements Printable {
    val name : string
    val price : Cents

    fn init(name : string, price : Cents) {
        self.name = name
        self.price = price
    }
    /# The price of one unit today. #/
    virtual fn unit_price() -> Cents { return self.price }

    operator string () -> string { return "{self.name} at {money(self.unit_price())}" }
}
```

- `val` fields are set once, in `init`; `self` is the object.
- `virtual` lets a subclass replace the method.
- `implements Printable` promises an `operator string`: how the object turns into text.
  `cast<string>(product)` calls it.

A product on sale **extends** `Product`. Its constructor calls its parent's with
`super.init`, and it **overrides** the price:

```koloq from=shop/03/src/lib.kq#sale
/# A product sold at a reduced price. #/
export class SaleProduct extends Product {
    private val percent_off : int64

    fn init(name : string, price : Cents, percent_off : int64) {
        super.init(name, price)
        self.percent_off = percent_off
    }
    override fn unit_price() -> Cents {
        return self.price - self.price * self.percent_off / 100
    }
}
```

`private` keeps `percent_off` inside the class: no other code reads it.

## An order

```koloq from=shop/03/src/lib.kq#order
/# An order: its lines and its status. #/
export class Order implements Printable {
    val id : int64
    private var lines : array<struct Line> = []
    private var status : enum Status = Status.OPEN

    fn init(id : int64) { self.id = id }

    /# Adds `quantity` units of `product`. #/
    fn add(product : Product, quantity : int64) var {
        self.lines.append({ product: product, quantity: quantity })
    }
    /# The total, tax included. #/
    fn total() -> Cents {
        var sum : Cents = 0
        for var line in self.lines {
            sum += line.product.unit_price() * line.quantity
        }
        return sum + sum * VAT_PERCENT / 100
    }
    /# Marks the order paid. #/
    fn pay() var { self.status = Status.PAID }

    operator string () -> string {
        return "order {self.id}: {self.lines.len()} lines, {money(self.total())}, {self.status}"
    }
}
```

A method that changes the object says so with `var` after its parameters: `add` and `pay`
do, `total` does not. The compiler refuses a change of a field in a method without `var`,
and a call of a `var` method on an object declared with `val`. `Line` is now a struct
whose product is a `Product` object: `line.product.unit_price()` calls the method of the
product's own class, on sale or not.

The program uses the library through its module's name:

```koloq from=shop/03/src/main.kq#main
fn main() {
    val lamp = shop.Product("Desk lamp", 4500)
    val bulb = shop.SaleProduct("LED bulb", 625, 20)
    io.println(cast<string>(bulb))

    var order = shop.Order(1)
    order.add(lamp, 1)
    order.add(bulb, 2)
    io.println(cast<string>(order))
    order.pay()
    io.println(cast<string>(order))
}
```

A class is instantiated by calling its name, `shop.Order(1)`, which runs its `init`.

```sh
koloq run
```

```text from=shop/03/run.out
LED bulb at 5.00
order 1: 2 lines, 66.00, OPEN
order 1: 2 lines, 66.00, PAID
```

## Test it

Every `.kq` file under `tests/` is a test: a small program that imports the library and
exits with 0 when everything holds. Replace `tests/shop.kq`:

```koloq from=shop/03/tests/shop.kq#money
fn test_money() {
    test.assert_eq<string>(shop.money(8400), "84.00")
    test.assert_eq<string>(shop.money(5), "0.05")
}
```

```koloq from=shop/03/tests/shop.kq#total
fn test_total() {
    var order = shop.Order(1)
    order.add(shop.Product("Desk lamp", 4500), 1)
    order.add(shop.SaleProduct("LED bulb", 625, 20), 2)
    test.assert_eq<int64>(order.total(), 6600)
}
```

```koloq from=shop/03/tests/shop.kq#main
fn main() -> int32 {
    var runner : test.TestRunner = test.TestRunner()
    runner.add("money", test_money)
    runner.add("total", test_total)
    return runner.run_and_report()
}
```

The `test` module's runner runs each case and returns 0 when they all pass: `main` must
return it, or a failed assertion would still exit with 0. The whole file is
[`shop/03/tests/shop.kq`](shop/03/tests/shop.kq).

```sh
koloq test
```

```text
   Compiling shop 0.1.0
test shop ... ok
koloq test: 1 passed, 0 failed (test programs and doc examples)
```

Change `6600` to `6500` and run it again: `koloq test` shows the failed assertion and what
the test printed. Put it back.

## What you learned

- The logic goes in the library (`src/lib.kq`, a `module`); `export` makes a name visible
  outside it.
- A class has fields, `init`, methods; a method that changes the object is `var`.
- `extends`, `virtual` and `override` for a subclass; `private` hides a member.
- `implements Printable` and `operator string` turn an object into text.
- `koloq test` runs the programs of `tests/`.

**Read next**: [Classes](../guide/31-classes.md), [Access modifiers](../guide/32-access-modifiers.md),
[Inheritance](../guide/33-inheritance.md), [Mutating methods](../guide/35-mutating-methods.md),
[the `test` module](../guide/95-test.md).
Next step: [4. When things go wrong](04-when-things-go-wrong.md).
