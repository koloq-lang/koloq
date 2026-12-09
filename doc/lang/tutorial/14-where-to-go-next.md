# 14. Where to go next

`shop` reads its catalog, answers on the command line and over HTTP, shares its stock
between actors, is tested and documented, and installs on a machine with only the
runtime. Here is where to go for what the tutorial left out.

## The documentation

- **The [language guide](../guide/README.md)**: every form of the language, then a chapter
  per module of the standard library, each with its examples.
- **The [language specification](../spec/README.md)**: what a program means, rule by rule.
- **The demonstrators** ([`doc/lang/demo`](../demo/README.md)): a small program for each
  module of the standard library, the way an application uses it.
- **The tools**: the appendices of the guide, one per tool:
  [`koloq`](../guide/appendix-g-koloq.md), [`koloq-doc`](../guide/appendix-f-koloq-doc.md),
  [`kqapp`](../guide/appendix-j-kqapp.md), [`koloq-repl`](../guide/appendix-m-koloq-repl.md),
  [`koloq-prof`](../guide/appendix-l-koloq-prof.md), [`koloq-mcp`](../guide/appendix-k-koloq-mcp.md), the
  language server [`koloq-lsp`](../guide/appendix-h-koloq-lsp.md), the kernel for Jupyter
  [`jupyter-koloq`](../guide/appendix-n-jupyter.md). The VS Code extension's page, in the
  editor's *Extensions* view, lists its commands and settings.

## What the tutorial did not show

- **Interfaces** of your own, and default methods: [Interfaces](../guide/138-interfaces.md).
- **C libraries**, called through `lang.ffi`: [`lang.ffi`](../guide/90-lang.ffi.md).
- **Reflection**, to look at a value's type at run time: [`lang.reflect`](../guide/92-lang.reflect.md).
- **Signals** of the operating system: [`os.signal`](../guide/75-os.signal.md).
- **Timers** and the lifecycle of actors, and their **supervision**:
  [Lifecycle and timers](../guide/43-lifecycle-timers.md),
  [Supervision and pools](../guide/44-supervision-pools.md).
- **Actors on several machines**, with `net.link`: [`net.link`](../guide/141-net.link.md).
- **Annotations**: [Annotations](../guide/46-annotations.md).
- **The assembly language** of the virtual machine, KQA, and its own tutorial:
  [the KQA guide](../../asm/guide/README.md), [the KQA tutorial](../../asm/tutorial/README.md).

## The state of `shop`

Every state of the package is in [`shop/`](shop/): `shop/01` to `shop/12`, one per step that
changed the code, and `shop/receipts`, the library of step 12. Each builds and passes its
tests, as the toolchain's own checks make sure of at each change.
