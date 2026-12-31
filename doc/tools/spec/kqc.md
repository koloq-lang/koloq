# `kqc`: command line, exit statuses and diagnostics

**Status: written.**

`kqc` compiles Koloq sources into an executable (`.kqx`), a static library (`.kqs`) or a
dynamic library (`.kqd`). This document defines its command line, how it finds its
inputs, what it writes, its exit statuses and the form of its diagnostics. What the
compiled program means is the language specification's subject.

The implementation is the native compiler: `toolchain/tools/kqc/main.kq` and the
library `kqtc.driver` (`command.kq`, `build.kq`). `koloq` runs the same driver in its own
process (koloq specification, 7.1): `run_command` gives what `kqc` writes, and the
diagnostics themselves (`CommandResult.diagnostics`, as `kqtc.diag.diagnostic` holds them,
in the order of §6, `--quiet` or not). Tests: the native suite (`toolchain/tests/run_tests.sh`:
stage `unit`, which runs the `*_test.kq` programs of `toolchain/tests/driver` and of
`toolchain/tests/frontend`; stage `corediag`, the diagnostics of `tests/lang/core`) and
`tests/lang/`.

## 1. Command line

```
kqc [options] [sources…] (--kqx NAME | --kqs NAME | --kqd NAME)
```

1. Options and sources may come in any order. A long option takes its value as the next
   argument or attached (`--opt-level=2`); `-O` also as `-O2`. `--` ends the options.
   An option that takes a value may not be followed by the end of the command line.
2. **Exactly one target** is required: `--kqx`, `--kqs` or `--kqd`, followed by a **name**,
   not a path (`.kqx`, `.kqs`, `.kqd` at its end is dropped); the output directory is
   `-d`.

| Option | Default | Meaning |
|---|---|---|
| `--kqx NAME` / `--kqs NAME` / `--kqd NAME` | — | the target: a program, a static or a dynamic library |
| `-s`, `--source-dir DIR` | `KOLOQ_SRC_DIR`, else `.` | the source directory |
| `-d`, `--out-dir DIR` | `./output` | where the target is written |
| `-c`, `--cache-dir DIR` | `KOLOQ_CACHE_DIR`, else `.koloq-cache` | the compilation cache (§4) |
| `-l`, `--lib-dir DIR` (repeatable) | `KOLOQ_LIB_DIR` (`:`-separated), else `./lib` | where imported libraries are searched |
| `--lib FILE` (repeatable) | — | a library given by its file, `.kqs` or `.kqd` (linked dynamically), importable under its file's name, before the `-l` directories (§2.3); another file is a usage error, a missing one an error |
| `--no-source-modules` | off | an import is looked for in the libraries only (`--lib`, `-l`, the standard library), not in `./modules` (§2.3) |
| `-x`, `--exclude FILE` (repeatable) | — | a file of a library's module directory left out, relative to that directory (`--kqs`, `--kqd`); a file that is not there is an error |
| `--std-dir DIR` | `KOLOQ_STD_LIB`, else `./std` | the standard library, searched after the `-l` directories |
| `--link LIB` (repeatable) | — | link a library, `.kqs` preferred over `.kqd` |
| `--link-static LIB` / `--link-dynamic LIB` | — | link a static, or a dynamic, library |
| `-f`, `--force` | — | compile everything, ignoring the cache |
| `-O`, `--opt-level 0..3` | `1` | the optimization level of the bytecode |
| `--disable-debug` | — | no debug information (lines, locals) in the output |
| `--strip-generic-comments` | — | the source of the exported generics (`generic_data`) without its comments, each written as spaces, line ends kept, as a build without debug information writes it; the debug information stays (the standard library is built with it) |
| `--no-implicit-libs` | — | do not import `root` and `stdext` implicitly (to build them) |
| `--heap-size SIZE`, `--stack-size SIZE` | — | the memory the program needs (`64M`), written into the `.kqx`: the virtual machine takes it as a minimum; only with `--kqx` |
| `-e`, `--entry FN` | `main` | the function the program starts with: the entry the compiler writes initialises the modules, then calls it; only with `--kqx` |
| `--lazy` / `--bind-now` | `--lazy` | symbols of the dynamic library resolved on first use, or all at load time; only with `--kqd`, not both |
| `--init FN`, `--fini FN` | `__init__<module>` when the module has one; no `fini` | the functions the dynamic library runs when it is loaded, and unloaded: a symbol, or a function of the module as the source names it (`on_load`); a function given must exist; only with `--kqd` |
| `--clean-cache` | — | remove the target's cache entry first |
| `--clean-objects` | — | remove the object files after linking |
| `-j`, `--jobs N` | all units, for a module of 12 units or more | how many units of a module are compiled side by side |
| `--embed-docs`, `--doc-package NAME`, `--doc-version V` | — | embed the documentation comments in the library, for the language server |
| `--warn-doc off\|basic\|strict` | `off` | warnings about missing documentation |
| `--warn-unused` | off | a warning (`KQC-W003`) for each declaration of a unit it compiles that nothing names (the rule: guide, Appendix I) |
| `--package-name N`, `--package-version V`, `--package-checksum C` | — | the package identity recorded in a library (`koloq` gives it) |
| `--bus-actor NAME:KIND:CLASS` | — | with `--kqx`, repeated: a name the program declares on the bus, its kind and its actor class (relative to the package's module, `web.Gateway`, or qualified); kqc writes them into the program's `bus_data` record, each with the actor interfaces its class implements (`doc/format/kqo.md` §5). A value of another form, a name or a kind that holds a tab, a line feed, a comma or a NUL, a name given twice, a class the program does not have, or that is no actor class, is an error, `KQC-E379` (`koloq` gives them, from the manifest's `published-as` table) |
| `-v`, `--verbose` | — | print the build's log (units compiled, skipped, linked) |
| `-q`, `--quiet` | — | print nothing, errors included; only the status tells |
| `--json` | — | the diagnostics written on standard error as JSON, one object a line (§6.4), instead of text (§6) |
| `-h`, `--help`, `--version` | — | print the help, or `kqc <version> (native)`, and exit 0 |

## 2. Inputs

1. **A program** (`--kqx`): the sources given, each of which is, the first form that
   applies:
   - a directory, as given: every `.kq` file of its tree, sorted by path; hidden
     directories, directories holding a `koloq.toml` and symbolic links to directories
     are left out;
   - a file, looked for in the source directory first, then as given;
   - a pattern with `*` or `?`, as given: the `.kq` files it matches, sorted;
   - a name without an extension: `<name>.kq`, as given;
   - otherwise, a directory of the source directory (`<source dir>/<source>`): the `.kq`
     files directly in it, by name, not those of its subdirectories.
   A source that matches nothing is a warning; no file at all is an error. All the files
   form one program (language specification, 12.1).
2. **A library** (`--kqs`, `--kqd`): the module `NAME`, from its directory -- the one source
   given, as a directory of the source directory, else as given (`kqc src --kqs app`); without
   a source, `<source dir>/<NAME>`; two sources or more are an error. Each subdirectory with
   `.kq` files is a submodule, except hidden ones and those holding a `koloq.toml` (another
   package). `-x FILE` leaves a file of it out (`kqc src -x main.kq --kqs app`: the library of
   a package whose program lives beside it); a directory left with no `.kq` file is no
   submodule. The units are compiled in the order their imports require. The objects are
   named, and the `DEBUG` paths written, as for `<source dir>/<NAME>`: relative to the
   module's directory, which its place and its name on the disk do not change -- the
   library is the same bytes.
3. **Imports** are looked for in the libraries given by their file (`--lib`, `.kqs` before
   `.kqd`), then in `./modules` (not with `--no-source-modules`), then in the `-l`
   directories, in order, then in the standard library: the library `<module>.kqs` or
   `<module>.kqd`, `.kqs` preferred. A library is never compiled from sources on import:
   a program importing `app` needs `app.kqs` or `app.kqd`. A program may have the name of
   a library it links (`kqc src/main.kq --lib target/app.kqs --kqx app`). *(tested by
   `toolchain/tests/driver/explicit_inputs_test.kq`)*

## 3. Outputs

1. The target is written to `<destination>/<NAME>.kqx`, `.kqs` or `.kqd`. A library
   records the libraries it was compiled against (their package identity and version),
   which the linker checks.
2. The object files go to the target's entry in the cache (§4); with `-f`, to
   `<destination>/<NAME>/`.

## 4. The cache

Unless `-f`, each target has an entry in the cache directory, keyed by the target's name:
`<NAME>` for a library, `<NAME>.kqx` for a program, so that a program and a library of one
name keep both entries.
An entry is reused — `-v` reports `Skip <name> (up to date)` — when the source text of
every unit, the options that change the code (among them the libraries given by their file,
`--no-source-modules` and the files left out with `-x`) and **the compiler** are the same; otherwise
the units are compiled again and the entry rewritten. The compiler is its ABI identity,
its version with its build (`--version`), and 12 hex digits of the SHA-256 of the program
it runs in (`kqc.kqx`, or a tool that holds the compiler, as `koloq.kqx`): two builds of
one version, or two commits of a tree in development, whose build number is the same,
differ by their bytes. The target is always linked again. *(tested by
`toolchain/tests/driver/cache_abi_test.kq`)*

## 5. What `kqc` prints

On standard output, in this order: `Compiling program: <name>` or
`Compiling module: <name>`; with `-v`, the build's log; then `Compilation successful`.
On standard error: the diagnostics (§6), warnings included, the error lines
(`Error: …`, `Warning: No matching files found for …`) and `Compilation failure (<n>
error[s])`, as the usage errors (§7). *(tested by the `kqc_streams__*` cases of `tests/lang/regression/programs/cases.toml`)*

`--clean-cache` first prints, on standard output and unless `--quiet`, `Cache cleaned
for target: <name>` when the target had an entry in the cache, else `Target not found
into the cache`. A program
(`--kqx`) with `--clean-cache` and no source file then ends there, with status 0, without
compiling.

## 6. Diagnostics

1. Each diagnostic is written:

   ```
   <file>:<line>:<column>: error[KQC-E204]: Identifier 'x' is not defined
      12 |     var y = x + 1
         |             ^
      note: <file>:<line>:<column>: <message>
      help: <suggestion>
   ```

   `<line>` and `<column>` count from 1; the source line and a caret under the span
   follow when the source is known; `note:` and `help:` lines are optional. The severity
   is `error`, `warning` or `note`. No colour is used, so that outputs can be compared as
   text.
2. **The code** (`KQC-E204`) identifies the kind of error. Codes are stable: a code keeps
   its meaning, and a code no longer used is not given to another error. The catalog,
   with an example and a fix for each code, is the guide's appendix I. Ranges:
   `KQC-E0xx` lexical, `E1xx` syntax, `E2xx` meaning (types, names, rules of the
   language), `E3xx` modules and imports, `E9xx` a construct the compiler does not
   support yet. Warnings are `KQC-Wxxx`. `KQC-E900` marks a limit of the implementation,
   not a rule of the language: a valid program it refuses is a deviation of the compiler,
   tracked as such.
3. A unit stops reporting after a limit of diagnostics, with a line
   `(<n> more not shown)`.
4. **As JSON** (`--json`). Each diagnostic is one line of
   standard error, a compact JSON object with these keys, in this order:

   | Key | Type | Meaning |
   |---|---|---|
   | `file` | string | the file, as the text form names it; `""` when the diagnostic has no place |
   | `line`, `column` | integers | where the span starts, from 1; columns count characters; `0` without a place |
   | `end_line`, `end_column` | integers | the position just after the span's last character; `0` without a place |
   | `severity` | string | `error`, `warning` or `note` |
   | `code` | string | the code (`KQC-E204`); `""` for a message of the build that has none |
   | `message` | string | the message, as the text form prints it after the code |
   | `notes` | array | each `{ "file", "line", "column", "message" }`: the `note:` lines |
   | `suggestion` | string | the `help:` line, without `help: `; `""` when there is none |

   The objects are the diagnostics of the text form: the same ones, in the same order,
   with the same messages. A unit's `(<n> more not shown)` is a last object of severity
   `note`, code `""`; an `Error: …` or `Warning: …` line of §5 is an object of that
   severity, code `""`, without a place. Standard error then holds JSON lines only:
   `Compilation failure (<n> errors)` is not written, the status tells (§7). Standard
   output is unchanged. A command line that cannot be parsed still prints its usage as
   text (§7, status 2). *(tested by `regression/compiler_fixes__diagnostics_as_json`)*

## 7. Exit status

| Status | When |
|---|---|
| 0 | the target was built (warnings do not change it); `--help`; `--version` |
| 1 | a compilation error; no input file (except with `--clean-cache`, §5); a library directory missing; a size option without `--kqx` or not a size; `-e` without `--kqx`; `--lazy`, `--bind-now`, `--init` or `--fini` without `--kqd`; `--lazy` with `--bind-now`; a library to link not found |
| 2 | a command line that cannot be parsed: no target, two targets, a target given as a path, an unknown option, a missing value, an invalid `-O` or `--warn-doc` value. The usage and `kqc: error: <message>` are written on standard error |

An internal error of the compiler prints `kqc: internal error: <message>` on standard
error, with status 1.

