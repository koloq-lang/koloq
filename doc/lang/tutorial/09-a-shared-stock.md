# 9. A shared stock

On a busy day, several tills sell at once from the same stock. Two tills must never sell
the last lamp twice. You make the stock an **actor**: an object that runs on its own and
handles its messages one at a time, so that no two sales touch it at the same moment.

## The stock, an actor

An `actor class` extends `Actor`. Its fields belong to it alone: other code reaches them
only by sending it messages, which it handles in order, one after the other. Create
`src/stock/stock.kq`:

```koloq from=shop/09/src/stock/stock.kq#stock
/# How many units of each product are left. #/
export actor class Stock extends Actor {
    private var left : map<string, int64> = {}

    /#
    Puts units in the stock.
    @param counts  The units of each product code.
    #/
    fn fill(counts : map<string, int64>) var {
        for val (code, n) in counts {
            self.left[code] = self.left.get_or(code, 0) + n
        }
    }

    /#
    Takes units out, when there are enough.
    @param code      The product.
    @param quantity  How many.
    @returns         Whether they were taken.
    #/
    fn take(code : string, quantity : int64) var -> bool {
        val have = self.left.get_or(code, 0)
        if have < quantity { return false }
        self.left[code] = have - quantity
        return true
    }
```

`fill` and `take` change the stock, so they are `var`, as in a class. Between the test
`have < quantity` and the subtraction, no other message runs: that is what makes `take`
safe.

## The tills, actors too

A till asks the stock for each sale and waits for its answer:

```koloq from=shop/09/src/stock/stock.kq#till
/# A till: it sells to its customers, asking the stock for each sale. #/
export actor class Till extends Actor {
    /#
    Sells `quantity` units of `code`.
    @param stock     The shop's stock.
    @param code      The product.
    @param quantity  How many.
    @returns         Whether the sale was made.
    #/
    fn sell(stock : Stock, code : string, quantity : int64) -> bool {
        val taken = await stock.take(code, quantity)
        return taken
    }
}
```

A call on an actor is a **message**. `await stock.take(…)` sends it and waits for the
answer. Without `await`, a call that has no answer is sent and forgotten.

## Start them, and sell

`spawn<T>()` starts an actor and gives a reference to it. A new command, `shop rush
<tills>`, fills a stock, then starts that many tills that each sell a lamp, all at once:

```koloq from=shop/09/src/cli/cli.kq#fill
val stock = spawn<shop.stock.Stock>()
var counts : map<string, int64> = { "lamp": 3, "bulb": 10 }
stock.fill(mov counts)
```

A map, an array or an object crosses to an actor only if you say how: `mov counts` gives
it away (`counts` can no longer be used here), `clone counts` would send a copy. Strings
and numbers cross as they are.

```koloq from=shop/09/src/cli/cli.kq#sell
var sales : array<future<bool>> = []
for var i in 0..tills {
    val till = spawn<shop.stock.Till>()
    val sale = async till.sell(stock, "lamp", 1)
    sales.append(sale)
}
val answers = await all_responses(sales)
var sold = 0
for var ok in answers {
    if ok { sold += 1 }
}
io.println("{sold} lamps sold, {answers.len() - sold} refused")
```

`async` sends a message without waiting, and gives a `future<bool>`: the answer to come.
`await all_responses(sales)` waits for all of them, and gives the answers in the order of
the futures.

## A stream of answers

`levels` answers with a **stream**: a method that returns `stream<T>` gives its values with
`yield`, and its caller takes them as they arrive with `for await`. `within 1000` gives up
after 1000 milliseconds without a value.

```koloq from=shop/09/src/stock/stock.kq#levels
    /#
    The stock's levels, one product at a time, in the order of the codes.
    @returns  A line for each product.
    #/
    fn levels() -> stream<string> {
        var codes = self.left.keys()
        codes.sort()
        for var code in codes {
            yield "{code}: {self.left[code]} left"
        }
    }
}
```

```koloq from=shop/09/src/cli/cli.kq#levels
for await var line in stock.levels() within 1000 {
    io.println(line)
}
```

```sh
koloq run -- rush 5
```

```text from=shop/09/run.out
3 lamps sold, 2 refused
bulb: 10 left
lamp: 0 left
```

Five tills, three lamps: three sales are made, two are refused, whatever the order in
which the tills reached the stock. Run it again: the order changes, the count never does.

## Debug actors

Set a breakpoint in `Stock.take`. Run **Koloq: Run Project with Arguments…** once with
`rush 5`: it keeps them, and **Koloq: Debug Project (koloq)** then debugs with them. The **Call Stack** shows
a thread per actor: the stock, each till, and `main` waiting in `all_responses`. Pick a
thread to see its own calls and variables. `koloq-dbg` shows the same threads in its call stack
panel; `a` picks an actor.

## What you learned

- An `actor class` owns its fields and handles its messages one at a time.
- `spawn<T>()` starts an actor; `await` sends a message and waits for its answer, `async`
  gives a `future`, `all_responses` waits for several.
- Arrays, maps and objects cross with `mov` or `clone`.
- A method returning `stream<T>` yields values that `for await` takes as they come.
- The debugger shows a thread per actor.

**Read next**: [Actors](../guide/38-actors-overview.md), [Actor classes](../guide/39-actor-classes.md),
[Futures](../guide/41-futures.md), [Passing data](../guide/42-data-passing-move.md).
Next step: [10. Serve the orders](10-serve-the-orders.md).
