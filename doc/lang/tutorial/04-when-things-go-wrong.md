# 4. When things go wrong

A customer asks for a product the shop does not sell, types "two" for a quantity, or adds
a line to an order already paid. You make `shop` say what went wrong, and you follow a
run in the debugger.

## An exception of the shop's own

An error is an **exception**: an object thrown where the problem is found, and caught
where something can be done about it. The shop's is a class that extends `Exception`; its
`message` says what happened. Add it to `src/lib.kq`:

```koloq from=shop/04/src/lib.kq#exception
/# What goes wrong in the shop: the message says what. #/
export class ShopException extends Exception {
    fn init(message : string) {
        super.init()
        self.message = message
    }
}
```

`Order.add` now refuses what it cannot do. `throw` stops the method and goes back up the
calls until a `catch` takes the exception:

```koloq from=shop/04/src/lib.kq#order
/# An order: its lines and its status. #/
export class Order implements Printable {
    val id : int64
    private var lines : array<struct Line> = []
    private var status : enum Status = Status.OPEN

    fn init(id : int64) { self.id = id }

    /#
    Adds `quantity` units of `product`.
    @throws ShopException  When the order is paid, or the quantity is not positive.
    #/
    fn add(product : Product, quantity : int64) var {
        if self.status != Status.OPEN {
            throw ShopException("order {self.id} is {self.status}: no more lines")
        }
        if quantity <= 0 {
            throw ShopException("a quantity of {quantity} for {product.name}")
        }
        self.lines.append({ product: product, quantity: quantity })
    }
```

The rest of the class is as in step 3 ([`shop/04/src/lib.kq`](shop/04/src/lib.kq)).

## Nothing there: `nil`

The shop's products go into a `Catalog`, a class around a map. `find` returns the product,
or **`nil`** when there is none: a variable of a class type holds an object or `nil`.

```koloq from=shop/04/src/lib.kq#catalog
/# The products the shop sells, by code. #/
export class Catalog {
    private var products : map<string, Product> = {}

    fn init() {}

    /# Adds `product` under `code`. #/
    fn put(code : string, product : Product) var { self.products[code] = product }

    /# The product of `code`, or nil when the shop does not sell it. #/
    fn find(code : string) -> Product {
        return self.products.contains(code) ? self.products[code] : nil
    }
}
```

`a ? b : c` is `b` when `a` holds, `c` otherwise. In `main.kq`, `?.` reads a member only
when the object is there, and `??` gives a value for when it is not:

```koloq from=shop/04/src/main.kq#catalog
var catalog = shop.Catalog()
catalog.put("lamp", shop.Product("Desk lamp", 4500))
catalog.put("bulb", shop.SaleProduct("LED bulb", 625, 20))
io.println(catalog.find("sofa")?.name ?? "no sofa")
```

`catalog.find("sofa")` is `nil`, so `?.name` is `nil` too, and `??` gives `"no sofa"`.

## `try` as a value

The quantities of an order now come as text, as a customer types them. `cast<int64>(text)`
reads a number from a string, and throws a `TypeCastException` when the text is not one.
`try … catch` can be an expression: its value is the cast's, or the one after `catch`:

```koloq from=shop/04/src/main.kq#order
// An order of the codes and quantities given; nil when a code is not sold.
fn order_of(catalog : shop.Catalog, id : int64, items : array<tuple<string, string>>) -> shop.Order {
    var order = shop.Order(id)
    for val (code, text) in items {
        val product = catalog.find(code)
        if product == nil { return nil }
        val quantity = try cast<int64>(text) catch (e : TypeCastException) 1
        order.add(product, quantity)
    }
    return order
}
```

A `tuple<string, string>` is a pair of values; `for val (code, text) in items` takes each
pair apart.

## Catch it, and close what you opened

A `Till` takes the orders' payments and, when it is closed, says what it took. It
implements `Closeable`: its `close` method is what `using` calls.

```koloq from=shop/04/src/lib.kq#till
/# A till: it counts the orders it takes, and closes its day when it is closed. #/
export class Till implements Closeable {
    private var taken : int64 = 0

    fn init() {}

    /# Takes `order`'s payment. #/
    fn take(var order : Order) var {
        order.pay()
        self.taken += order.total()
    }
    fn close() var { io.println("till closed: {money(self.taken)} taken") }
}
```

`var order` lets `take` change the caller's order: a parameter is read only unless it says
`var`.

`main` opens the till with `using`, which closes it at the end of its block, however the
block ends: normally, by a `return`, or by an exception. Inside, `try` runs a block,
`catch` takes the exceptions of the class it names, and `finally` runs in every case:

```koloq from=shop/04/src/main.kq#till
using (till = shop.Till()) {
    var first = order_of(catalog, 1, [("lamp", "1"), ("bulb", "two")])
    io.println(cast<string>(first))
    till.take(first)
    try {
        first.add(catalog.find("bulb"), 1)
    } catch (e : shop.ShopException) {
        io.println("refused: {e.message}")
    } finally {
        io.println(cast<string>(first))
    }
    val second = order_of(catalog, 2, [("sofa", "1")])
    io.println(second == nil ? "order 2: nothing sold" : cast<string>(second))
}
```

```sh
koloq run
```

```text from=shop/04/run.out
no sofa
order 1: 2 lines, 60.00, OPEN
refused: order 1 is PAID: no more lines
order 1: 2 lines, 60.00, PAID
order 2: nothing sold
till closed: 60.00 taken
```

"two" was read as 1, the paid order refused the bulb, and the till closed last. The test
`test.assert_throws_t<shop.ShopException>(f)` checks the refusal
([`shop/04/tests/shop.kq`](shop/04/tests/shop.kq)).

## Find where it went wrong

### The stack trace

An exception nobody catches ends the program. Copy the line `first.add(…)` out of the
`try`, just after `till.take(first)`, and run it:

```text
no sofa
order 1: 2 lines, 60.00, OPEN
till closed: 60.00 taken
Koloq VM: Uncaught exception
shop_ShopException: order 1 is PAID: no more lines
Stack Trace (3 of 3 frames):
shop_Order@add
    lib.kq:80:13
main
    main.kq:34:9
Koloq VM boot
```

The trace reads from where the exception was thrown, `Order.add` at line 80 of `lib.kq`,
back to the call in `main`. `using` still closed the till. Put the line back in the `try`.

### The debugger

The debugger stops a program on a line and shows its calls and its variables.

**In Visual Studio Code**: click left of the line number of `if self.status !=
Status.OPEN` in `src/lib.kq` to set a **breakpoint** (a red dot), then run **Koloq:
Debug Project (koloq)** from the command palette. The
program stops there, the first time `add` is called:

- the **Variables** view shows `self`, `product` and `quantity`; unfold `self` to see the
  order's lines;
- the **Call Stack** shows `add`, called from `order_of`, called from `main`, under their
  compiled names (`shop_Order@add_…`);
- **Step Over** (F10) runs one line, **Step Into** (F11) goes into a call, **Continue**
  (F5) runs to the next breakpoint.

**In a terminal**, `koloq-dbg` is the same debugger, full screen. Build first, then start it
on the program, with a breakpoint on `main`:

```sh
koloq build
koloq-dbg -b main target/debug/shop.kqx
```

The bar at the bottom names the keys. F5 starts the program and runs it to the breakpoint;
then F8 runs one line, F7 steps into a call, and F5 runs on. `b` puts a breakpoint on the
line of the source panel, `?` lists every key, `q` quits. It helps where there is no editor:
on a server, over SSH.

## What you learned

- An exception is a class that extends `Exception`; `throw` raises it, `try`/`catch`
  takes it, `finally` runs in every case.
- `try … catch` is also an expression, with a value for the failure.
- An object may be `nil`; `?.` and `??` read through it.
- `using` closes a `Closeable` at the end of its block, whatever happens.
- A stack trace reads from the throw back to `main`; the debugger stops on a line and
  shows calls and variables.

**Read next**: [Exceptions](../guide/37-exceptions.md),
[Argument mutability](../guide/30-argument-mutability.md),
[Tuples](../guide/10-tuples.md), [`koloq-dbg`, the debugger](../../asm/guide/23-tools.md).
Next step: [5. Split into modules](05-split-into-modules.md).
