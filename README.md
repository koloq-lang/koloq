# Koloq

Koloq is a statically typed programming language with actors, a native
compiler written in Koloq itself, and a virtual machine in portable C.
Site: <https://koloq.org>. The name, from the Latin *colloquium* (speaking
together), is said as one word: koloq, /ko.lɔk/.

**Status: release candidate** (`1.0.0-rc.2`). Nothing is frozen before 1.0: the language, the
tools, the libraries, the bytecode and the ABI may still change, and files built for
an earlier build must be rebuilt.

## What is in this repository

| Directory | What |
|---|---|
| `vm` | the virtual machine in C99 (`kqvm`), its debugger (`kqvm-dbg`), the native modules of the standard library |
| `std` | the standard library, in Koloq |
| `toolchain` | the compiler library (`kqtc`), the tools and their tests, in Koloq |
| `build` | the build scripts and the development environment (`devenv.sh`) |
| `install` | the installers and the packages of each platform |
| `doc/lang` | the language: the guide, the specification, the standard library's modules |
| `doc/asm`, `doc/format`, `doc/tools` | the assembly language (KQA), the binary formats, the tools' specifications |
| `tests` | the test programs and their references, the verification scripts |

The tools, all built by the toolchain itself. The core keeps a short name (`kq` and a
letter or two); every other command is `koloq-<name>`, and its sources are under
`toolchain/tools/` by a short name of their own:

| Command | Sources (`toolchain/tools/`) | What it does |
|---|---|---|
| `kqc` | `kqc` | the compiler: `.kq` sources to an executable (`.kqx`) or a library (`.kqs`, `.kqd`) |
| `kqvm` | `vm/` | the virtual machine that runs them |
| `koloq` | `koloq` | the package manager: build, run, test, dependencies, packages (`.kqp`) |
| `kqapp` | `kqapp` | installs and runs a packaged application |
| `kqa`, `kql`, `kqdis` | `kqa`, `kql`, `kqdis` | the assembler, the linker, the disassembler |
| `koloq-dbg`, `kqvm-dbg` | `kqdbg`, `vm/` | the debugger, and the VM's debug adapter (DAP) |
| `koloq-lsp` | `kqlsp` | the language server |
| `koloq-repl` | `kqrepl` | the interactive shell |
| `koloq-doc` | `kqdoc` | the documentation generator |
| `koloq-prof` | `kqprof` | the profiler |
| `koloq-mcp` | `kqmcp` | the MCP server for coding assistants |
| `koloq-cldr` | `kqcldr` | the compiler of the locale data the `locale` module reads |
| `koloq-sweep` | `kqsweep` | the test runner of the toolchain's own suites |

## Building

[`doc/BUILDING.md`](doc/BUILDING.md) builds everything from scratch on macOS, Linux
and Windows: the system libraries, the development environment, the build itself
(the bootstrap fetches a published seed and checks it), and the verification.
Supported platforms: macOS (Apple silicon and x86_64), Linux (x86_64 and arm64),
Windows (x86_64 and arm64).

## Learning the language

Start with the guide, [`doc/lang/guide`](doc/lang/guide): one chapter per feature,
then one per module of the standard library. The specification is in
[`doc/lang/spec`](doc/lang/spec).

## Contributing

See [`CONTRIBUTING.md`](CONTRIBUTING.md): every commit is signed off under the
Developer Certificate of Origin, and every change passes the repository's checks.
Participation follows the [Code of Conduct](CODE_OF_CONDUCT.md). Security issues:
[`SECURITY.md`](SECURITY.md). What changed in each build: [`CHANGELOG.md`](CHANGELOG.md).

## License

Koloq is licensed under either of the [MIT license](LICENSE-MIT) or the
[Apache License, Version 2.0](LICENSE-APACHE), at your option. Copyright (c) 2026
Koloq contributors ([`AUTHORS`](AUTHORS)). The third-party software it includes
or links, and their licenses: [`THIRD_PARTY_LICENSES`](THIRD_PARTY_LICENSES).
Which license each file is under: its header, or [`REUSE.toml`](REUSE.toml).
