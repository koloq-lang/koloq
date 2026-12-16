# 8. A command-line tool

`shop` becomes a command: `shop list` prints the catalog, `shop order lamp=1 bulb=3`
prices an order, `shop report` reads the day's events from its standard input. It says
what went wrong on its error stream, and ends with an exit status a script can test. You
check all of it with test cases.

## The commands, in the library

The program stays short; the commands go in a module of the library, `shop.cli`, so that
tests can run them. Its usage line is a constant:

```koloq from=shop/08/src/cli/cli.kq#usage
/# What the program says when its command line is wrong. #/
export const USAGE : string = "usage: shop list | shop order <code>=<quantity>... | shop report < events"
```

`run` takes the catalog and the arguments, chooses the command, and returns the exit
status: 0 when the command did its work, 1 when it failed, 2 when the command line is
wrong.

```koloq from=shop/08/src/cli/cli.kq#run
/#
Runs a command line.
@param catalog  The products.
@param args     The arguments, without the program's name.
@returns        The exit status: 0 when the command did its work, 1 when it failed, 2 when
                the command line is wrong.
#/
export fn run(catalog : cat.Catalog, args : array<string>) -> int32 {
    if args.len() == 0 {
        io.eprintln(USAGE)
        return 2
    }
    val command = args[0]
    val rest = args.slice(1, args.len())
    if command == "list" and rest.len() == 0 {
        for var code in catalog.codes() {
            io.println("{code} {cast<string>(catalog.find(code))}")
        }
        return 0
    }
    if command == "order" and rest.len() > 0 {
        return order(catalog, rest)
    }
    if command == "report" and rest.len() == 0 {
        return report(catalog)
    }
    io.eprintln(USAGE)
    return 2
}
```

`io.eprintln` writes on the error stream; `slice(1, len)` is the array without its first
element. `order` reads `code=quantity` pairs; each mistake gets a message of its own and
the status 1:

```koloq from=shop/08/src/cli/cli.kq#order
// `order lamp=1 bulb=2`: the order's total, or why it was refused.
fn order(catalog : cat.Catalog, items : array<string>) -> int32 {
    var order = shop.orders.Order(1)
    for var item in items {
        val parts = item.split("=")
        val product = catalog.find(parts[0])
        if parts.len() != 2 or product == nil {
            io.eprintln("shop: no product '{parts[0]}'")
            return 1
        }
        try {
            order.add(product, cast<int64>(parts[1]))
        } catch (e : TypeCastException) {
            io.eprintln("shop: '{parts[1]}' is not a quantity")
            return 1
        } catch (e : shop.ShopException) {
            io.eprintln("shop: {e.message}")
            return 1
        }
    }
    io.println(cast<string>(order))
    return 0
}
```

`report` reads its standard input. `io.stdin()` is a reader; `read(4096)` gives the next
line, at most 4096 characters, and `""` at the end of the input:

```koloq from=shop/08/src/cli/cli.kq#report
// `report`: the day's report, from the events on standard input, one a line:
// `sold <code> <quantity>` or `refused <code> <reason>`.
fn report(catalog : cat.Catalog) -> int32 {
    var events : array<shop.reports.Event> = []
    var input = io.stdin()
    var line = input.read(4096)
    while line != "" {
        val words = line.trim().split(" ")
        if words.len() >= 3 and words[0] == "sold" {
            events.append(shop.reports.Event.Sold { code: words[1], quantity: cast<int64>(words[2]) })
        } else if words.len() >= 3 and words[0] == "refused" {
            events.append(shop.reports.Event.Refused { code: words[1], reason: words.slice(2, words.len()).join(" ") })
        }
        line = input.read(4096)
    }
    for var text in shop.reports.summary(catalog, shop.reports.day_of(events)) {
        io.println(text)
    }
    return 0
}
```

The whole module is [`shop/08/src/cli/cli.kq`](shop/08/src/cli/cli.kq).

## The program

`os.args()` gives the program's arguments, its own path first. `main` returns an
`int32`: it becomes the exit status of the process.

```koloq from=shop/08/src/main.kq#main
program main

import os
import resources
import shop.catalog as cat
import shop.cli

fn main() -> int32 {
    val catalog = cat.load(resources.read_text("shop", "catalog.json"))
    val args = os.args()
    return shop.cli.run(catalog, args.slice(1, args.len()))
}
```

With `koloq run`, the program's arguments come after `--`:

```sh
koloq run -- order lamp=1 bulb=3
```

```text
order 1: 2 lines, 72.00, OPEN
```

```sh
printf 'sold lamp 2\nsold bulb 6\nrefused sofa not sold here\n' | koloq run -- report
```

```text from=shop/08/run.out
lamp     2    108.00
bulb     6     36.00
1 refused
```

A tool given a file's name often reads it whole, with `io.file.read_file`. The file is then
in memory, and a program's heap is 1 MB unless it asks for more: a file of a megabyte or
more stops it with `kqvm: error[KQVM-E302]: out of heap`. `koloq run` has no option for it.
The package says what it needs in `koloq.toml`, and `koloq run`, `koloq test` and the built
program all get it:

```toml
[package]
heap-size = "64M"
```

```sh
koloq run -- order lamp=x; echo "status $?"
```

```text
shop: 'x' is not a quantity
status 1
```

## Test the command line

A test program can't be given arguments by hand; a **case** can. Copy `src/main.kq` to
`tests/cli.kq` (a test program is named after its file: change its first line to
`program cli`), then describe the cases in `tests/cases.toml`. Each case runs a program of
`tests/` with arguments and an input, and says what it must print and how it must end:

```toml from=shop/08/tests/cases.toml#report
[[case]]
id = "report"
program = "cli"
args = ["report"]
stdin = "sold lamp 2\nsold bulb 6\nrefused sofa not sold here\n"
[case.expect]
stdout_text = "lamp     2    108.00\nbulb     6     36.00\n1 refused\n"
```

```toml from=shop/08/tests/cases.toml#errors
[[case]]
id = "usage"
program = "cli"
[case.expect]
code = 2
stderr_contains = ["usage: shop"]

[[case]]
id = "bad-quantity"
program = "cli"
args = ["order", "lamp=x"]
[case.expect]
code = 1
stderr_text = "shop: 'x' is not a quantity\n"
```

A case expects the status 0 unless it says `code`. `stdout_text` is the whole output;
`stdout_contains` and `stderr_contains` only fragments of it. The whole file, with the
cases of `list` and `order`, is [`shop/08/tests/cases.toml`](shop/08/tests/cases.toml).

```sh
koloq test
```

```text
test bad-quantity ... ok
test list ... ok
test order ... ok
test report ... ok
test shop ... ok
test usage ... ok
test doc/shop.money ... ok
koloq test: 7 passed, 0 failed (test programs and doc examples)
```

VS Code's **Testing** view lists the same cases, and runs one with a click.

## What you learned

- `os.args()` gives the arguments; `main` returns the exit status.
- `io.eprintln` writes on the error stream; `io.stdin()` reads the standard input.
- The commands live in the library; the program only passes its arguments on.
- `tests/cases.toml` runs a program with arguments and an input, and checks its output
  and its status.
- `heap-size` in `koloq.toml` gives the program more memory than the 1 MB it starts with.

**Read next**: [`os`](../guide/72-os.md), [`io`](../guide/68-io.md),
[the cases file](../guide/appendix-g-koloq.md#the-test-cases-file-testscasestoml).
Next step: [9. A shared stock](09-a-shared-stock.md).
