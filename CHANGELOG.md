# Changelog

Each published build has a number `b<N>` and a GitHub release of the same name, which
carries its files and its full notes. The version follows SemVer: release candidates
`1.0.0-rc.N`, then `1.0.0`. **A new version is a new ABI**: files built for an earlier
version are refused and must be rebuilt; builds of the same version share their ABI.

## Unreleased

What the next published build brings, gathered here until it is cut.

## 1.0.0-rc.1

The first public release candidate of Koloq: the language, its toolchain and its standard
library, on macOS, Linux and Windows.

- **The language**: classes, generics, interfaces, closures, pattern matching, exceptions,
  and actors -- messages, futures, supervision, timers, frozen values shared without a copy,
  actors across nodes.
- **The toolchain**: `kqc` compiles `.kq` sources to `.kqx` programs and `.kqs` libraries,
  `kqvm` runs them; `koloq` builds, tests, documents and publishes packages (`koloq.toml`),
  `kqapp` installs and runs packaged programs; `kqdoc`, `kqlsp`, `kqdbg` (with a DAP adapter),
  `kqrepl`, `kqprof`, `kqmcp`, and the assembler, linker and disassembler `kqa`, `kql`,
  `kqdis`.
- **The standard library**: text and Unicode, collections, I/O and files, processes and
  signals, time and dates, encodings (JSON, TOML, YAML, XML, CSV, Markdown...), networking
  (TCP/UDP, HTTP, TLS, WebSocket, DNS, mail), cryptography, compression, databases, a
  terminal UI, and a client and server for language models and MCP.
- **Documentation**: the language guide, the reference of every module, and the formats of
  the files the toolchain writes.
