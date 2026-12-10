# 1. Concepts and conventions

**Status: written.**

## 1.1 Packages and workspaces

1. A **package** is a directory with a `koloq.toml` (chapter 2): a library, a program, or
   both. Its sources are in `src/`, its tests in `tests/`.
2. A **workspace** is a directory whose `koloq.toml` has a `[workspace]` table naming
   member packages. It may be a package itself, or **virtual** (no `[package]`). A
   workspace has one lock, one target directory and one resolution for all its members.
3. The **project** is the package or the workspace a command works on.

## 1.2 Finding the project

1. With `--manifest-path <file>`, the project is the directory of that file, which must
   exist and be named `koloq.toml`.
2. Otherwise `koloq` looks for a `koloq.toml` in the directory given by `-C` (default: the
   current directory), then in each parent, and stops at the first.
3. If that package is a member of a workspace, the **workspace root** becomes the
   project, and the member is remembered as the **current member**.
4. Without any, the command fails:
   `no koloq.toml in <dir> or any parent directory — run `koloq init` first`.
   `new`, `init`, `gc`, `search`, `info`, `key`, `verify-build`, `index` (`check`,
   `layout`, `mirror-archive`) and `skills` without `--project` do not need a project.

*(tested by `tests/pkg/programs/layout.kq`, `cli.kq` (`test_commands_require_a_manifest`))*

## 1.3 Choosing a member

In a workspace, the commands that work on one member (`build`, `run`, `profile`, `test`,
`doc`, `add`, `remove`, `tree`, `release`, `clean`, `exec`, `pack`) take the member given by `-p <name>`, else the current
member, else — for `build`, `doc`, `tree` — the whole workspace; `run`, `profile`,
`test`, `release` and `pack` then need one (6.12, 6.32, 6.13, 6.15, 6.25); `exec` takes the root's tools (6.24). `-p` with the name of a non-virtual root
selects the root package. An unknown name is an error, which lists the members. In a
single package, `-p` must name that package. Every other command acts on the whole
project and refuses `-p` (`-p does not apply to \`<command>\`: it acts on the whole
project (-p is for <the commands above>)`).

## 1.4 Global options

Every command accepts these options, before or after the command's name; written in both
places, the one after wins.

| Option | Meaning |
|---|---|
| `-C <dir>`, `--dir <dir>` | look for the project from `<dir>` |
| `--manifest-path <file>` | the project's `koloq.toml` |
| `-p <name>`, `--package <name>` | the workspace member (1.3) |
| `-v`, `--verbose` | show the compiler's whole output (its warnings are shown without it, a dependency's aside) |
| `--offline` | do not use the network for resolution (5.5) |
| `--home <dir>` | the store's home (5.2) |
| `--index <url \| name>` | the default package index (5.4, 5.6): a URL, a path, or the name of an index of `~/.koloq/config.toml` (7.4), for every command; an unknown name is an error (`--index <name>: no such index in <file> (give its URL, or [index.<name>] url = …)`) |

Before the command's name only: `--compile-mode in-process|subprocess` (7.1),
`--help`, `--version`.

*(tested by `tests/pkg/programs/cli_polish.kq`)*

## 1.5 Output and exit status

1. A command prints its results on standard output and its progress (`Compiling`,
   `Finished`, warnings, notes) on standard error; `koloq run` keeps standard output for
   the program alone.
2. An error prints `koloq: error: <message>` on standard error — `koloq: error: <file>: <detail>` when a
   file is at fault, `koloq: error: <file>:<line>:<column>: <detail>` when the place in it is
   known — and ends the command. A manifest's error is placed at the key it is about (the
   longest part of that key path that is written: a missing key, at its table's header),
   a TOML syntax error where the reader stopped (`<file>:4:11: invalid TOML: <what>`);
   lines and columns start at 1, columns count characters. Without `[package]` nor
   `[workspace]` there is no position.

| Status | Meaning |
|---|---|
| 0 | success (and `--help`, `--version`, `--dry-run`, `env` even on a toolchain mismatch) |
| 1 | an error; a failed test (6.13); a problem found by `env doctor` (6.19); no command given |
| 2 | a command line that does not parse (unknown option, missing argument) |
| 130 | interrupted (Ctrl-C) |
| other | `koloq run`: the program's own status |

3. An error that is not a package error — an input/output failure, a tool that cannot be
   started — is reported the same way: `koloq: error: <message>`, status 1.
4. Ctrl-C prints `koloq: interrupted` on standard error and ends `koloq` with status 130.
   During `run` and `test`, Ctrl-C reaches the program, which `koloq` waits for: 130 when
   the program ends by the signal.

*(tested by `tests/pkg/programs/cli_polish.kq`, `interrupt.kq`, `manifest_positions.kq`)*

## 1.6 Files `koloq` writes in a project

| File | Written by | Commit it? |
|---|---|---|
| `koloq.toml` | `new`, `init`, `add`, `remove`, `release` | yes |
| `koloq.lock` | 4.3 | yes (programs and libraries alike) |
| `target/` | build commands, `doc` | no |
| `vendor/` | `vendor` | when building offline from the repository |
| `.koloq/` | build commands (`context.toml`), `publish` | no |
| `.gitignore` | `new`, `init` (once) | yes |
