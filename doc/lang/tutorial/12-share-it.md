# 12. Share it

The shop prints receipts, and so will the café next door: the code that lays out a receipt
becomes a package of its own, `receipts`, that `shop` depends on. Then you pack `shop` into
one file, and install it on a machine that has only the Koloq runtime.

## A library of its own

Next to `shop`, create a library:

```sh
cd ..
koloq new receipts --lib
```

Its whole code is in `src/lib.kq`:

```koloq from=shop/receipts/src/lib.kq
/# Receipts: lines of text laid out for a narrow printer. #/
module receipts

import text

/# How many characters a line of a receipt holds. #/
export const WIDTH : int32 = 32

/#
A line of a receipt: a label on the left, an amount on the right.
@param label   What is paid for.
@param amount  The amount, as it is written.
@returns       The line, `WIDTH` characters long; a label too long is cut.
@example
    receipts.line("Desk lamp", "45.00")   // => "Desk lamp                  45.00"
#/
export fn line(label : string, amount : string) -> string {
    val room = WIDTH - amount.len() - 1
    val left = label.len() > room ? label.substring(0, room) : label
    return left + " ".repeat(WIDTH - left.len() - amount.len()) + amount
}

/# A line of `-` across the receipt. #/
export fn rule() -> string {
    return "-".repeat(WIDTH)
}
```

Its `@example` is its test: `koloq test` in `receipts` runs it.

## Depend on it

Back in `shop`, add the dependency. While both packages change together, a **path**
dependency uses the library where it is:

```sh
cd shop
koloq add receipts --path ../receipts
```

`koloq add` wrote a line in `koloq.toml`:

```toml from=shop/12/koloq.toml
[package]
name = "shop"
version = "0.1.0"
edition = 1
language = "kq"
targets = [
    "kqx",
    "kqs",
]

[resolution]
allow_global_libs = false

[dependencies]
receipts = {path = "../receipts"}
```

and `koloq.lock`, which records the exact source and checksum of every dependency: a
build uses exactly that, on any machine. Commit both. `koloq tree` shows the graph.

`shop order` now prints a receipt. `Order` gives its lines with a new method, `items()`, and
`order` lays them out:

```koloq from=shop/12/src/cli/cli.kq#receipt
for var line in order.items() {
    val amount : shop.Cents = line.product.unit_price() * line.quantity
    io.println(receipts.line("{line.quantity} x {line.product.name}", shop.money(amount)))
}
io.println(receipts.rule())
io.println(receipts.line("Total with tax", shop.money(order.total())))
```

```sh
koloq run -- order lamp=1 bulb=3
```

```text from=shop/12/run.out
1 x Desk lamp              45.00
3 x LED bulb               15.00
--------------------------------
Total with tax             72.00
```

## Release the library

A path exists only on your machine. To share `receipts`, give it a version in git:
`koloq release` checks that the tree is clean, runs the tests, and tags `v0.1.0`.

```sh
cd ../receipts
git init -b main && git add . && git commit -m "receipts 0.1.0"
koloq release 0.1.0
```

Pushed to a hosting service, the repository is what others depend on. Make `shop` depend on
that version instead of the path (here the repository is a local directory; a hosted one
is an `https://` URL):

```sh
cd ../shop
koloq remove receipts
koloq add receipts --git "file://$(cd ../receipts && pwd)" --tag v0.1.0
```

## Pack the application

```sh
koloq pack
```

```text
      Packed shop 0.1.0 (release) -> …/shop/target/pack/shop-0.1.0.kqp
             sha256:…
```

A **`.kqp`** is a built package: the compiled program, its libraries, its resources (the
catalog), and a manifest of what it needs. Nothing is compiled when it runs. `koloq pack`
refuses a path dependency: what a `.kqp` is built from must be found again by anyone.

## Install it where there is only the runtime

The **Koloq Runtime** runs programs and applications, without the compiler or the
tools (the installer of step 0 installs it with `--runtime`). Its `kqapp` command installs
a `.kqp` and makes its program a command. Copy `target/pack/shop-0.1.0.kqp` to that
machine, then:

```sh
kqapp install shop-0.1.0.kqp
```

```text
   Installed shop 0.1.0 -> ~/.koloq/installs/shop/0.1.0-…
   shop  ~/.koloq/bin/shop
note: add ~/.koloq/bin to your PATH
```

```sh
shop list
```

```text
bulb LED bulb at 5.00
cable Extension cable at 9.90
…
```

The program found its catalog: resources travel in the `.kqp`. `kqapp list` shows what is
installed (`pinned`: installed from a file, it stays at that version until you install
another), `kqapp uninstall shop` removes it. A
`.kqp` can also be installed from a URL, a GitHub release or a package index.

On a machine with nothing installed yet, the installer of step 0 does both at once: it
installs the Runtime, then the application.

```sh
curl -fsSL https://koloq.org/install.sh | sh -s -- --pre --app shop-0.1.0.kqp
```

In VS Code, *Koloq: Pack Package (.kqp)…* and *Koloq: Install Application…* do the
same from the editor.

## What you learned

- `koloq add` records a dependency in `koloq.toml` and locks it in `koloq.lock`.
- A path dependency is for development; a shared one comes from git (a tag), an index or
  a `.kqp`.
- `koloq release` tags a version; `koloq pack` builds a `.kqp`.
- `kqapp install` makes an application's programs commands, on a machine with the runtime
  only.

**Read next**: [the `koloq` appendix](../guide/appendix-g-koloq.md),
[the `kqapp` appendix](../guide/appendix-j-kqapp.md).
Next step: [13. With a coding agent](13-with-a-coding-agent.md).
