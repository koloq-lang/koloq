# Koloq Tutorial

This tutorial builds one application, step by step: **`shop`**, a small order book. It
starts as a program of one function that adds up an order. It ends as a package of several
modules that reads its catalog from a file, answers on the command line, shares its stock
between actors, serves its orders over HTTP, and is installed on a machine that has only
the runtime.

You already know how to program; you have never used Koloq. Each step teaches a few
forms of the language and one tool of the toolchain, and ends on a package that builds and
passes its tests. The state of `shop` at the end of each step is in [`shop/`](shop/), so
you can start at any step. Step 14 leaves `shop` for a small project of its own, in
[`tally/`](tally/).

## How to read it

Type the code yourself: it is short, and the text says which file each block goes in.
When a block shows part of a file, the whole file is in `shop/<step>/`. In those
files, comments such as `//[ total` and `//]` mark the parts the pages show: leave them out
when you type the code. A state also
holds `run.out`, what its program prints, and, when the run needs them, `run.args` (its
arguments, one a line) and `run.stdin` (its input). Every command
shows what it prints; a command whose output depends on your machine (a path, a time)
says so.

**The short path**, steps 0 to 5, takes about two hours: enough to write, test, debug
and document a program. The steps after it start from the state the one before left:
read them in order, or pick one. The whole tutorial takes about five hours and forty
minutes.

The [language guide](../guide/README.md) goes further on everything the tutorial shows:
each step ends with the chapters to read next.

## Steps

### Part 1: The short path

0. [Install and say hello](00-install-and-say-hello.md) — values, `val` and `var`, types; the installer, `koloq repl` (10 min)
1. [A first program](01-a-first-program.md) — `program`, `fn`, `const`, `for`; `koloq new`, `koloq run`, the compiler's messages (15 min)
2. [Shape the data](02-shape-the-data.md) — `struct`, `enum`, arrays, maps, `typedef`; the editor (20 min)
3. [Products and orders](03-products-and-orders.md) — classes, methods, `private`, inheritance, `Printable`; `koloq test` (25 min)
4. [When things go wrong](04-when-things-go-wrong.md) — exceptions, `try`, `nil`, `?.` and `??`, `using`; stack traces, the debugger (30 min)
5. [Split into modules](05-split-into-modules.md) — `module`, `import`, `export`, doc comments; `koloq doc` (25 min)

### Part 2: The rest of the way

6. [Read the catalog](06-read-the-catalog.md) — files, JSON, text; the standard library reference (20 min)
7. [Reports](07-reports.md) — generics, extensions, lambdas, streams, sum types, `match`; `koloq repl` to try a form (35 min)
8. [A command-line tool](08-a-command-line-tool.md) — arguments, standard input and output, exit status; `tests/cases.toml` (20 min)
9. [A shared stock](09-a-shared-stock.md) — actors, `spawn`, `await`, `async`, futures; the debugger on actors (35 min)
10. [Serve the orders](10-serve-the-orders.md) — an HTTP server and its client; a test with a server (25 min)
11. [Where does the time go](11-where-does-the-time-go.md) — reading your own program; `koloq profile`, `koloq prof` (20 min)
12. [Share it](12-share-it.md) — dependencies, the manifest; `koloq add`, `koloq pack`, `kqapp` (25 min)
13. [With a coding agent](13-with-a-coding-agent.md) — the skills for coding agents, `koloq-mcp` (10 min)
14. [Working in VS Code](14-working-in-vs-code.md) — a small project of its own, `tally`, created, built, run, tested, debugged and profiled in the editor (20 min)
15. [Where to go next](15-where-to-go-next.md) — the guide, the specification, the demonstrators (5 min)
