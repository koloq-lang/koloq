# Common options of the tools

**Status: written (beta).**

This document defines what the command lines of the Koloq tools share: how an option is
named, what the common options mean, and how an option is recognized. Which options a tool
has is defined by its own specification or, for a development tool, by its `--help`.

## 1. Names

1. A long option is written `--` and a name in kebab-case: `--no-implicit-libs`.
   *(untested)*
2. A short letter has one meaning in all the tools that have it. *(untested)*
3. An option has no alias under an earlier name: a renamed option's old name is refused as
   any unknown option is. *(untested)*

## 2. Shared meanings

A tool that offers one of these things must name it as below, and must not give the name or
the letter another meaning. A tool need not have all of them.

| Option | Meaning |
|---|---|
| `-o`, `--output <file>` | the **file** the command writes |
| `-d`, `--out-dir <dir>` | the **directory** the command writes into |
| `-l`, `--lib-dir <dir>` | a directory where libraries are searched; repeatable |
| `-q`, `--quiet` | the command does not write its reports |
| `--json` | the command's output, as JSON |
| `--dry-run` | the command says what it would do, and does not do it |

1. **A file and a directory.** `-o` names a file, `-d` a directory. A tool that has both
   (`kqa`, `kqdis`) must refuse them together. *(untested)*
   *Deviation:* `kqdis` takes both, writes the file of `-o` and ignores `-d`.
2. **Libraries.** `-l` is the same option in `kqc`, `kqa`, `kql` and `kqvm`. The linker's
   static library is `--library`, without a short letter ([kql.md](kql.md), §1).
   *(tested by the native suite, `toolchain/tests/linker/run_api_checks.sh`)*
3. **Quiet.** What is left out is the tool's: `kqc -q`, `kqa -q` and `kql -q` write
   nothing, errors included, and say the result by their exit status alone;
   `koloq profile -q` and `koloq-prof run -q` leave out the report. *(untested)*
4. **JSON.** `--json` has one meaning, the command's output as JSON. The shape of what is written, and on which stream, belongs to each
   command: the build events of `koloq build`, `run` and `test`
   ([koloq 6.10](koloq/06-commands.md#610-build-options)), the diagnostics of `kqc`, the
   changes of `koloq add`, `remove` and `update`, the requests and responses of
   `koloq-repl`. With `--print`, `koloq exec` and `kqapp run` write as JSON the command
   they would run. *(tested by `tests/pkg/programs/json_changes.kq`,
   `tests/pkg/programs/run_print.kq`)*
5. **Dry run.** `koloq clean --dry-run` and `koloq gc --dry-run` list what would be
   removed; `koloq release --dry-run` runs the checks and shows what would be done.
   *(tested by `tests/pkg/programs/clean.kq`, `tests/pkg/programs/release.kq`)*

## 3. An option is taken by its full name

1. A long option is recognized by its **full name only**. A prefix of it is refused, even
   when a single option begins with it: `--lock` is not `--locked`. The command does
   nothing and ends with a non-zero status. *(tested by
   `tests/pkg/programs/run_print.kq`)*
2. The message must name the option or options the prefix begins.
   *(tested by `tests/pkg/programs/run_print.kq`)*

```text
koloq build: error: unknown option --lock: did you mean --locked?
```

*Deviation.* Only `koloq`, `kqapp` and `koloq-doc` name the options. `kqc`, `kqa`, `kql`,
`kqvm`, `kqvm-confine`, `koloq-cldr`, `koloq-dbg`, `koloq-lsp`, `koloq-mcp`, `koloq-prof`,
`koloq-repl` and `koloq-sweep` refuse the prefix as an unknown option, without naming any.

*Deviation.* `kqdis` takes an argument it does not know, `--sour` for instance, as the name
of a file to disassemble: it fails because there is no such file.
