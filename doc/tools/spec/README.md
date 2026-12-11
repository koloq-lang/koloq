# Koloq tools: specifications

**Status: in writing.** These documents define the **contracts** of
the Koloq tools: what other tools, packages and users rely on — commands and their
effects, file formats, algorithms, exit statuses. How a tool is implemented is not
specified. The language itself is specified in [`doc/lang/spec`](../../lang/spec/README.md).

Like the language specification, these documents describe the tools as they are during
the **beta**, which lasts until the 1.0 release: they change with the tools when needed.

Conventions are those of the language specification: *must*, *must not*, *may* and
*should* as in RFC 2119; every normative rule names the test that checks it, or is
marked *untested*; where the implementation does not yet follow a rule, a *Deviation*
paragraph says so.

| Tool | Specification | Status |
|---|---|---|
| the options common to the tools: names, shared meanings, no prefix | [common-options.md](common-options.md) | written (beta) |
| `koloq`, the package manager | [koloq/](koloq/README.md) | written |
| `kqapp`, installing and running a Koloq application | [kqapp/](kqapp/README.md) | implemented |
| actor descriptors and `runtime.toml` | [runtime-config.md](runtime-config.md) | written |
| `kqc`, the compiler: command line, exit statuses, diagnostics | [kqc.md](kqc.md) | written |
| `kql`, the linker: command line, inputs, what it checks and refuses, exit statuses, diagnostic codes (`KQL-…`) | [kql.md](kql.md) | written (beta) |
| `kqvm`, the virtual machine: command line, environment, exit statuses, the debug adapter `kqvm-dbg`, the refusals to come under `KQVM-E…` codes | [kqvm.md](kqvm.md) | written |
| `kqvm-confine`, starting `kqvm` confined: command line, what it opens, its refusals (`KQVM-E4…`), per system | [kqvm-confine.md](kqvm-confine.md) | written (macOS) |
| documentation comments (`koloq-doc`, `kqc --warn-doc`, `--embed-docs`) | [doc-comments.md](doc-comments.md) | written |
| `koloq-lsp`, the language server: its own methods (`koloq/…`) | [koloq-lsp.md](koloq-lsp.md) | written in part (beta) |
| `koloq-mcp`, the toolchain's MCP server for assistants | [koloq-mcp/](koloq-mcp/README.md) | implemented (the specification is a draft) |
| `koloq-prof`, the profiler: command line, the profile file (format 1); `koloq profile` is in koloq 6.32 | [koloq-prof/](koloq-prof/README.md) | written (beta) |
| `koloq-repl`, the REPL: entries, values and errors, the line editor, colours, commands | [koloq-repl/](koloq-repl/README.md) | written (beta) |
| declarative test cases (`cases.toml`: `koloq-sweep`, `koloq test`) | [test-cases.md](test-cases.md) | implemented |

`kqa`, `kqdis` and `koloq-dbg` are development tools of the toolchain; they have user
documentation, not a specification. The binary formats (`.kqo`, `.kqs`, `.kqd`, `.kqx`)
are specified in [`doc/lang/spec/14-executable-format.md`](../../lang/spec/14-executable-format.md)
and [`doc/format`](../../format/).
