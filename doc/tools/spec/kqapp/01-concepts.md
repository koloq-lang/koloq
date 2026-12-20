# 1. Concepts and conventions

**Status: implemented.**

## 1.1 An application

1. An **application** is a built package (`koloq` 9.1) that has a program: the
   `[package].programs` of its `kqp.toml` (`koloq` 9.3) is not empty — a package whose
   `targets` hold `kqx`, its `.kqx` in `bin/`, autonomous (`koloq` 9.1 rule 2).
2. **Only an application**. A built package without a program — a
   library, `targets` of `kqs` or `kqd` only — is refused before anything is installed or
   run: `zlog 1.4.0: a library, not an application: kqapp installs and runs programs (a
   package whose targets hold "kqx"); a library is a dependency, for koloq`. An index does
   not say whether a built package has a program (`[[versions.kqp]]`, `koloq` 5.4): the
   archive chosen (2.1 rule 3) is checked once it is downloaded, before anything is
   installed or run.
3. **A mixed package** (`targets = ["kqs", "kqx"]`) is an application:
   `kqapp` takes its programs (`bin/`) and ignores its library part (`lib/`).
4. An application **runs as it was built**: `kqapp` compiles nothing, resolves no
   dependency, reads no `koloq.toml` of a project. A built package's ABI identity must be
   the runtime's (3.1 rule 2).

## 1.2 The runtime

1. `kqapp` needs the **Koloq runtime**: `kqvm`, `kqapp` and the standard library's run-time
   data (`unicode_names.dat`, `resources/datetime/tzdata.dat`,
   `resources/locale/cldr.ncdat`, in its `lib/`). None of `kqc`, `kqa`, `kql`,
   `kqdis`, `koloq-doc`, `koloq-lsp`, `koloq` is used, nor `git` (chapter 4). The whole toolchain
   contains the runtime.
2. The runtime's **ABI identity** is its `kqvm`'s (`kqvm --abi`: the version and the format revision, `koloq` 9.4): the one a
   built package must have.
3. A published build ships the runtime as an archive per platform. Its installer
   (`install.sh --runtime`, `install.ps1 -Runtime`) puts it in use; with `--app <source>`
   (`-App`) it then runs `kqapp install <source> --root <root>` (2.3), `<root>`
   `KOLOQ_INSTALL_ROOT`, else the installer's home: one command installs an application on a
   machine without Koloq.
4. `koloq` and the other tools ship with the toolchain; publishing them as built
   packages, which `kqapp install koloq` would install, is planned (`koloq` 9.10).

## 1.3 The home and the installation root

1. **The home** is `--home`, else `KOLOQ_HOME`, else `~/.koloq` (on Windows
   `%USERPROFILE%\.koloq`): the same as `koloq`'s (`koloq` 5.2). `kqapp` uses in it:

   | Path | Content |
   |---|---|
   | `config.toml` | the machine's configuration (5.3), shared with `koloq` |
   | `kqp/<name>/<version>-<h>.kqp`, `kqp/<name>/<version>-<h>/` | the built packages downloaded, and unpacked (`koloq` 5.2) — the same entries `koloq` makes, which either tool reuses |
   | `app-index/<host>/<path>` | the files of indexes read over HTTPS, with their `ETag` (4.4) |
   | `tmp/` | work space |

   `koloq gc` may empty the entries of `kqp/` no lock refers to: an installation never
   needs them (2.2 rule 2); a later `run` downloads again.
2. **The installation root** is `--root`, else `KOLOQ_INSTALL_ROOT`, else `~/.koloq`; it
   does not follow `KOLOQ_HOME`. It holds `installs/<name>/<version>-<h>/` (2.2) and the
   launchers `bin/<program>` (3.10).

## 1.4 Global options

Every command accepts these options, before or after the command's name; written in both
places, the one after wins.

| Option | Meaning |
|---|---|
| `--home <dir>` | the home (1.3) |
| `--index <name \| url>` | the index: a name of `config.toml` (5.3), or an URL (4.2) |
| `--offline` | no network: only what the home holds (4.5) |
| `-v`, `--verbose` | more detail on what is downloaded and checked |

Before the command's name only: `--help`, `--version` (`kqapp <version>`, the toolchain's,
as every tool of the chain prints it).

`kqapp` has no project: neither `-C`, `--manifest-path`, `-p`, nor the build options of
`koloq` (`--release`, `--features`, `--locked`, `--target-dir`).

## 1.5 Output and exit status

1. A command prints its results on standard output and its progress (downloads, checks,
   warnings, notes) on standard error; `run` keeps standard output for the program alone.
2. An error prints `kqapp: error: <message>` on standard error and ends the command.
   With `--json`, a command's result is one JSON document on standard output, indented by
   two spaces, as `koloq` writes its documents; only a stream of events is one compact
   object a line.
| Status | Meaning |
|---|---|
| 0 | success (and `--help`, `--version`) |
| 1 | an error; `verify` finding a problem; no command (the help is printed) |
| 2 | a command line that does not parse (unknown option, missing argument) |
| 130 | interrupted (Ctrl-C) |
| other | `run`: the program's own status |

3. Ctrl-C prints `kqapp: interrupted` on standard error and ends `kqapp` with status 130.
   During `run`, Ctrl-C reaches the program, which `kqapp` waits for: 130 when the program
   ends by the signal.
