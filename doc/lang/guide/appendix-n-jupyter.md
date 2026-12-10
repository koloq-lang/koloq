# Appendix N — Jupyter (The Koloq Kernel)

**jupyter-koloq** is the Koloq kernel for Jupyter: a notebook whose cells are Koloq. A
notebook is one [`koloq-repl`](appendix-m-koloq-repl.md) session -- what a cell declares
serves the cells after it -- and what a cell shows with the [`display`](143-display.md)
module, a table in HTML or an image, appears in the notebook. The kernel is a Python package,
published on PyPI; it lives apart from the toolchain, in the repository
[`koloq-lang/jupyter-koloq`](https://github.com/koloq-lang/jupyter-koloq), because it depends
on the protocol of `koloq-repl --json`, not on the toolchain's sources.

## N.1 Installing it

The kernel needs a Koloq toolchain -- the toolchain, not Koloq Runtime alone, since it runs `koloq-repl`
-- of build 32 or later, on macOS or Linux, and Python 3.10 or later with Jupyter. Install the
toolchain first ([koloq.org/install](https://koloq.org/install)), so that `koloq-repl` is on the
`PATH`; then, in the Python environment that runs Jupyter:

```sh
pip install jupyter-koloq
jupyter-koloq-install
```

`jupyter-koloq-install` writes the kernel spec `koloq` into that environment;
`jupyter-koloq-install --user` writes it for the user instead, and `--prefix <dir>` under
another prefix. `jupyter kernelspec list` then shows `koloq`. The kernel finds `koloq-repl`
on the `PATH`, or at the path held by the environment variable `KOLOQ_REPL`.

Start Jupyter and pick the kernel **Koloq** for a new notebook, or try it in a terminal:

```sh
jupyter console --kernel koloq
```

When it starts, the kernel reads what `koloq-repl --json` says first -- its version, its build
and its protocol -- and refuses, saying what to install, a protocol other than 1 or a build
older than 32. A newer toolchain still serves the kernel.

## N.2 What a cell does

A cell goes to `koloq-repl` whole. `koloq-repl` cuts it into its entries as `:load` cuts a
file, and runs them one after the other; the value of the cell's last entry is the cell's
result, as `koloq-repl` shows it (`42 : int32`), and the values of the entries before it are
not shown. A cell:

```koloq
import math

typedef Vec2 struct {
    x : float64,
    y : float64
}

fn dist(a : Vec2, b : Vec2) -> float64 {
    return math.sqrt((a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y))
}
```

and a later one, which uses what the first declared:

```koloq
var p : Vec2 = { x: 0.0, y: 0.0 }
var q : Vec2 = { x: 3.0, y: 4.0 }
io.println("distance {dist(p, q)}")
dist(p, q)
```

prints `distance 5.0` and gives the result `5.0 : float64`. What the entries write reaches
the cell's output as it comes, not when the entry ends.

A compilation error stops the cell: it is the cell's error, each diagnostic with the cell's
line and a caret under its column. An uncaught exception stops it too, with its stack. The
cells before keep what they declared: fix the cell and run it again.

The notebook's stop button interrupts the entry running; the session goes on. Restarting the
kernel starts a new session: what earlier cells declared is gone until they run again.

## N.3 Rich output

What a cell shows with the [`display`](143-display.md) module is rendered in the notebook:
HTML as HTML, Markdown as formatted text, an SVG or PNG as a picture. The same code in a
terminal or a program writes the plain text it was given:

```koloq
import display

display.markdown("## Results")
display.html("<table><tr><th>n</th><th>n * n</th></tr><tr><td>12</td><td>144</td></tr></table>",
             "n = 12, n * n = 144")
```

A cell can show several outputs; they come after what the cell wrote, in the order of the
calls. `display.is_rich()` tells a cell whether a host renders them.

## N.4 Completion, documentation and commands

- **Tab** completes the word before the cursor, as `koloq-repl`'s editor does.
- **Shift-Tab** (inspection) shows the documentation of the name under the cursor, as `:doc`
  gives it.
- The `:` commands of `koloq-repl` run as a cell's entries: `:type <expression>`, `:imports`,
  `:reset` to forget the session's declarations, `:doc <name>`
  ([M.6](appendix-m-koloq-repl.md)).

The notebook knows when a cell is complete -- its brackets, comments and strings closed -- so
`jupyter console` waits for the rest of an unfinished cell instead of running it.

## N.5 When it does not start

| what you see | why, and what to do |
|---|---|
| `koloq-repl is not found` | no toolchain on the `PATH` Jupyter was started with: install one, or set `KOLOQ_REPL` to the path of `koloq-repl` |
| `koloq-repl ... is too old for this kernel` | a toolchain older than build 32: install a newer one |
| `koloq-repl ... speaks the protocol N of koloq-repl --json` | the toolchain and the kernel do not speak the same protocol: update the kernel (`pip install -U jupyter-koloq`), or install a toolchain it supports |
| **Koloq** missing from the kernels | the kernel spec is in another environment: run `jupyter-koloq-install` in the one that runs Jupyter, or `--user` |

The kernel's source, its tests -- the Jupyter conformance suite, a notebook run whole -- and
its issues are in [`koloq-lang/jupyter-koloq`](https://github.com/koloq-lang/jupyter-koloq).
