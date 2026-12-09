# `koloq-mcp` specification

**Status: draft; the twenty tools are implemented, and tested by `toolchain/tests/mcp/` (stage `mcp`, its projects in `projects/`, a package index of
its own for `apps`).** This specification defines what `koloq-mcp` does: how it
is started, the protocol it speaks, the twenty tools it offers an assistant, the form of their
results, and the limits it puts on the code it runs.

`koloq-mcp` is the toolchain's **Model Context Protocol server**. An assistant — Claude Code,
Antigravity, any MCP client — starts it and calls its tools to check Koloq code, run it,
read the documentation of the language, of the standard library and of the project, navigate the project's
code, build, run and debug it, and work on its dependencies, instead of guessing.
It is written in Koloq on the standard module `mcp` (guide, chapter 134), and installed
with the other tools in `$KOLOQ_STD_BIN`.

The implementation is `toolchain/tools/kqmcp`. It reuses the toolchain's libraries
rather than parsing the output of other tools: the compiler driver (`kqtc.driver`) and its
diagnostics (`kqtc.diag`), the package manager (`kqtc.pkg`), `kqapp`'s library
(`kqtc.pkg.app`, `kqtc.pkg.appindex`), the language server's features (`kqtc.lsp.features`:
symbols, hover, definition, references), `koloq-doc`'s reader of documentation comments
(`kqtc.doc`), the virtual machine's debug adapter (`koloq-vm-c99-dap`), and the documentation
embedded in the libraries (documentation comments specification, 6.3) and the Markdown archive
of the user guide and the language specification (`koloq-doc-md.zip`), an optional part of the
development kit (5.2).

| # | Chapter | Status |
|---|---|---|
| 1 | [Concepts](01-concepts.md): command line, the project, the protocol, what `koloq-mcp` prints, exit status | draft |
| 2 | [Tools](02-tools.md): each tool, its arguments, its result and its errors | draft |
| 3 | [Results and diagnostics](03-results.md): the form of every result, the diagnostic object | draft |
| 4 | [Running code](04-execution.md): where and how the tools that run code (`koloq_run_snippet`, `koloq_run`, `koloq_test`, `koloq_debug`, `koloq_repl`, `kqapp_run`) run it, and their limits | draft |
| 5 | [Clients](05-clients.md): declaring `koloq-mcp` to Claude Code and Antigravity, environment variables | draft |

**What is not here.** `koloq-mcp` does not call any model, and it is not a sandbox for
untrusted code (4.5). Beside its tools, it offers the guide's pages as MCP resources and the
kit's skills as prompts (the guide's appendix K); it speaks over standard input and output
only, not the Streamable HTTP transport.
