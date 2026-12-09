# 7. Reports

At the end of a day, the shop wants to know what it sold. You write a module of reports,
and on the way meet the forms that make code short: sum types and `match`, generics,
extensions, lambdas and iterators.

## Try a form first

When you are not sure of a form, try it in `koloq-repl` before you write it in a file. The
next sections use a lambda to filter an array; this is what it does:

```koloq
val prices = [4500, 625, 12900, 990]
prices.filter(| p : int32 | -> bool { p > 1000 })        // [4500, 12900]
prices.reduce(0, | sum : int32, p : int32 | -> int32 { sum + p })     // 19015
```

A **lambda** is a function written where it is used: its parameters between `|`, its
result type, and one expression between braces. Where the types are known, as here
from the array, you can leave them out:

```koloq
prices.filter(| p | { p > 1000 })                        // [4500, 12900]
```

`filter` keeps the elements for which the lambda gives `true`; `reduce` folds them into one
value.

## What happened at the till: a sum type

The day is a list of events: a sale, or a refusal with its reason. A **sum type** says that
a value is one of several shapes. Create `src/reports/reports.kq`, the module
`shop.reports`:

```koloq from=shop/07/src/reports/reports.kq#module
/# What the shop sold: the events of a day at the till, and the reports made of them. #/
module shop.reports

import shop
import shop.catalog as cat
```

```koloq from=shop/07/src/reports/reports.kq#event
/# What happened at the till: a sale, or a refusal and its reason. #/
export typedef Event variant<
    struct Sold { code : string, quantity : int64 },
    struct Refused { code : string, reason : string }>
```

An `Event` is either a `Sold` or a `Refused`, each a struct with its own fields:
`shop.reports.Event.Sold { code: "lamp", quantity: 2 }` builds one.

## A count for any key: a generic class

The report counts units per product code. A **generic** class takes the type it works on
as a parameter, `K` here: the same `Tally` counts by string, by number, by any type a map
can use as a key.

```koloq from=shop/07/src/reports/reports.kq#tally
/# A count for each key, in the order the keys came. #/
export class Tally<K> {
    private var counts : map<K, int64> = {}
    private var order : array<K> = []

    fn init() {}

    /# Adds `n` to the count of `key`. #/
    fn add(key : K, n : int64) var {
        if not self.counts.contains(key) {
            self.order.append(key)
            self.counts[key] = 0
        }
        self.counts[key] += n
    }
    /# The count of `key`, 0 when it never came. #/
    fn get(key : K) -> int64 { return self.counts.get_or(key, 0) }

    /# The keys, in the order they came. #/
    fn keys() -> array<K> { return self.order }
}
```

`Tally<string>()` makes one for string keys. `get_or` reads a map with a value for an
absent key.

## Take a value apart: `match`

`day_of` goes through the events. `match` chooses a branch by the shape of the event, and
in each branch the event has that shape's fields: `event.quantity` exists only for a
`Sold`.

```koloq from=shop/07/src/reports/reports.kq#day
/# What a day at the till comes to: the units sold of each product, and the refusals. #/
export class Day {
    /# The units sold, by product code. #/
    var sold : Tally<string> = Tally<string>()
    /# How many sales were refused. #/
    var refused : int64 = 0

    fn init() {}
}

/# The day the events make. #/
export fn day_of(events : array<Event>) -> Day {
    var day = Day()
    for var event in events {
        match (event) {
            Event.Sold: day.sold.add(event.code, event.quantity)
            Event.Refused: day.refused += 1
        }
    }
    return day
}
```

A `match` over a sum type must cover every shape: forget `Event.Refused` and the
compiler says so.

## A method for a type you did not write: an extension

An amount of `shop.Cents` should know its price with the tax. `Cents` is a `typedef` of
`int64`, declared in another module, and has no methods of its own. An **extension** gives
it some, wherever the module that declares the extension is imported:

```koloq from=shop/07/src/reports/reports.kq#with_tax
/# The amounts of money get their price with the tax. #/
export extension<amount : C is shop.Cents> {
    /# The amount with the value-added tax. #/
    fn with_tax() -> shop.Cents { return amount + amount * shop.VAT_PERCENT / 100 }
}
```

`amount.with_tax()` now works on any `shop.Cents`.

## One line at a time: an iterator

The report is a series of lines. A function that returns `iterator<string>` gives its
values one at a time with `yield`; a `for` loop takes them as they come.

```koloq from=shop/07/src/reports/reports.kq#summary
/#
The report of a day: a line for each product sold, the best seller first, then the
number of refusals.
@param catalog  The products, for their prices.
@param day      What the day came to.
@returns        The report's lines, one at a time.
#/
export fn summary(catalog : cat.Catalog, day : Day) -> iterator<string> {
    var revenue = Tally<string>()
    for var code in day.sold.keys() {
        revenue.add(code, catalog.find(code).unit_price() * day.sold.get(code))
    }
    var codes = day.sold.keys()
    codes.sort_by(| a : string, b : string | -> enum Ordering {
        revenue.get(a) > revenue.get(b) ? Ordering.LESS : revenue.get(a) < revenue.get(b) ? Ordering.GREATER : Ordering.EQUAL })
    for var code in codes {
        val amount : shop.Cents = revenue.get(code)
        yield "{code:<6} {day.sold.get(code):>3}  {shop.money(amount.with_tax()):>8}"
    }
    yield "{day.refused} refused"
}
```

`sort_by` sorts with a comparison given as a lambda, which answers an `Ordering`: `LESS`
puts `a` first. The lambda reads `revenue`, a variable of the function around it: a lambda
**captures** what it uses.

The program builds a day and prints its report:

```koloq from=shop/07/src/main.kq#events
val events : array<shop.reports.Event> = [
    shop.reports.Event.Sold { code: "lamp", quantity: 2 },
    shop.reports.Event.Sold { code: "bulb", quantity: 6 },
    shop.reports.Event.Refused { code: "sofa", reason: "not sold here" },
    shop.reports.Event.Sold { code: "chair", quantity: 1 },
    shop.reports.Event.Sold { code: "bulb", quantity: 4 }
]
for var line in shop.reports.summary(catalog, shop.reports.day_of(events)) {
    io.println(line)
}
```

```sh
koloq run
```

```text from=shop/07/run.out
chair    1    154.80
lamp     2    108.00
bulb    10     60.00
1 refused
```

The chair brought in the most, so it comes first.

## What you learned

- `koloq-repl` is where you try a form before you write it.
- A sum type (`variant<…>`) says a value has one of several shapes; `match` takes it
  apart, and must cover every shape.
- A generic class or function takes types as parameters (`Tally<K>`).
- An extension adds methods to a type you did not write.
- A lambda is a function written in place, and captures the variables it reads.
- A function returning `iterator<T>` gives its values one at a time with `yield`.

**Read next**: [Variants](../guide/12-variants.md), [`match`](../guide/25-match.md),
[Generics](../guide/18-generics.md), [Extensions](../guide/36-extensions.md),
[Lambdas](../guide/29-lambdas.md), [Iterators](../guide/14-iterators.md).
Next step: [8. A command-line tool](08-a-command-line-tool.md).
