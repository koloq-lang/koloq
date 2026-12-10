# 8. The test cases, `tests/cases.toml`

**Status: written.**

This chapter defines the files of a package's tests directory that `koloq test` (6.13)
reads besides the test programs: the references, `tests/references/<name>.ref`, and the
cases, `tests/cases.toml`. The format is the toolchain's own (test cases specification,
`doc/tools/spec/test-cases.md`); this chapter gives it as a package uses it, §6 of that
specification lists the differences. The tests directory is `tests/` unless
`[build].tests-dir` names another (2.3); "the tests directory" below.

**Tested by** `tests/pkg/programs/test_cases.kq`.

## 8.1 The tests directory

```text
tests/
  cases.toml            the cases (optional)
  parse.kq              a test program: the test `parse`
  net/client.kq         a test program: the test `net/client`
  cli.kq                a test program the cases run
  references/
    parse.ref           what parse.kq must print
    net/client.ref
  fixtures/
    config.toml         a file the cases place, or compare with
  support/              a helper package (it has a koloq.toml): not tests
    koloq.toml
```

1. Every `.kq` file is a test program (6.13 rule 2), except in hidden directories, in a
   directory holding a `koloq.toml`, and under `references/` and `fixtures/` at the top
   of the tests directory.
2. `references/` and `fixtures/` hold data; koloq reads them, never writes them, except
   `--bless` (8.6).
3. File names in `cases.toml` (`stdout`, `files`) are relative to the tests directory.

## 8.2 References

1. `references/<name>.ref` is the standard output the test program `<name>` must print,
   byte for byte once line ends are read as `\n` (a `\r\n` or a `\r` is a `\n`, in the
   file and in the output).
2. Under Windows, `references/<name>.windows.ref` is used instead when it exists.
3. A test program with a reference passes when it exits with 0 **and** prints exactly its
   reference; without one, when it exits with 0.
4. A program a case names (8.3) is a test of its own only when it has a reference: a
   program written to be run with arguments is not run without them.

## 8.3 `cases.toml`

A TOML file of `[[case]]` tables, one per case; nothing else at its top. Each case runs a
test program in a way of its own and says what it must produce:

```toml
[[case]]
id = "greet-fr"                 # the case's name: `koloq test greet-fr`
program = "cli"                 # tests/cli.kq
args = ["--name", "Ada"]
env = { GREETINGS_LANG = "fr" }
timeout = 10

[case.expect]
stdout_text = "Bonjour, Ada\n"

[[case]]
id = "no-name"
program = "cli"

[case.expect]
code = 2
stderr_contains = ["--name is required"]
```

### Keys of `[[case]]`

| Key | Type | Meaning |
|---|---|---|
| `id` | string, **required** | the case's name, unique in the file; what `koloq test <filter>` matches and the report names. It may be a test program's name only when the case runs that program and the program has no reference (8.2 rule 4: no test of that name otherwise) |
| `program` | string | the test program run, by its name (`net/client`); default: the `id` |
| `programs` | array of strings | several programs with the same settings: one case per program, named `<id>/<program>`; instead of `program` |
| `args` | array of strings | the program's arguments |
| `env` | table of strings | variables set for the run |
| `env_unset` | array of strings | variables removed for the run, before `env` is applied (a case may remove a variable and set it) |
| `stdin` | string | the program's standard input, written then closed; default: none (closed at once) |
| `vm_args` | array of strings | options of the virtual machine, before the program (`["--heap-size", "8M"]`) |
| `files` | table of strings | files placed in the run directory before the run: `{ "<destination>" = "<source>" }`, the destination relative to the run directory, the source to the tests directory |
| `cwd` | string | the directory the program runs in, relative to the run directory; default: the package's directory |
| `timeout` | integer | seconds the run may take; default: `--timeout`, else 60 |
| `deterministic` | table | `{ seeds = [1, 2, 3] }`: the case runs once under each seed, in the deterministic mode of the virtual machine (6.13 rule 15), named `<id> [seed <n>]`; `seeds` non-empty, whole numbers from 0, each once. Not with `compile = "fail"`. `--seed` and `--seeds` replace them |
| `expect` | table | what the case expects (below) |

### Keys of `[case.expect]`

| Key | Type | Meaning |
|---|---|---|
| `code` | integer, or `"nonzero"` | the exit status; **default `0`** |
| `stdout` | string | a file (relative to the tests directory) the standard output must equal |
| `stdout_text` | string | the text the standard output must equal |
| `stdout_contains` | array of strings | fragments the standard output must hold |
| `stdout_lacks` | array of strings | fragments it must not hold |
| `stdout_prefix` | array of strings | only the lines starting with one of these are compared with `stdout` or `stdout_text` |
| `line_count` | array of tables | lines of the output that must be exactly a text, counted: `[{ line = "ready", count = 2 }, { line = "retry", at_least = 1 }]` |
| `stderr_text` | string | the error output, exactly (both trimmed) |
| `stderr_contains` | array of strings | fragments the error output must hold |
| `stderr_lacks` | array of strings | fragments it must not hold |
| `files` | table of strings | files the run must leave, byte for byte: `{ "<produced>" = "<expected>" }`, relative to the run directory and to the tests directory |
| `compile` | `"fail"` | the program must **not** compile; `stderr_contains` then applies to the compiler's message, and nothing runs |

When the case gives neither `stdout` nor `stdout_text`, the standard output is compared
with the program's reference, when it has one (8.2).

### Placeholders

In `args`, `env`, `vm_args` and in expected text, `{run}` is the absolute path of the run
directory, `{bin}` that of its `bin/` directory, `{suite}` that of the tests directory,
and `{work}` that of the case's work directory, `<target>/<profile>/test-runs/<id>` (the
run directory's parent, 8.4 rule 2). `{port}` is a free TCP port, chosen for the case
when its `args`, `env` or `vm_args` name it, the same everywhere in the case.

## 8.4 How a case runs

1. Its program is built once for every case that runs it, as the other test programs
   (6.13 rule 8), in the build's profile: the compiler's options are the profile's.
2. The run directory is `<target>/<profile>/test-runs/<id>/run` (a `/` of the `id` is
   `__`), emptied before each run; the `files` are placed there. A destination under
   `bin/` puts the program in `bin/` as well, as an installed program whose files sit
   beside it.
3. The program runs as `kqvm -l <target> <vm_args…> <program>.kqx <args…>`, in `cwd`,
   with the environment of 6.13 rule 10 (its own `KOLOQ_DATA_HOME`) and `env`, its
   standard input the case's `stdin`, else empty, within its timeout.
4. Then what it expects is checked, the exit status first; the first expectation that
   does not hold is the failure reported.

## 8.5 Statuses

Each test, a program or a case, ends with one status; `koloq test` reports it as 6.13
rule 11 says, and in its events (6.10).

| Status | When | Reported as |
|---|---|---|
| `PASS` | everything expected holds | `ok` |
| `MISMATCH` | it ran, and produced something else: another output, another status than the one stated, a missing file | `FAILED (output differs)`, `FAILED (exit <n>)` |
| `FAULT` | an exit status not expected while the case states none but 0, a fault of the virtual machine | `FAILED (exit <n>)`, `FAILED (fault)` |
| `COMPILE_FAIL` | the program did not compile, and the case does not expect it | `FAILED (did not compile)` (its own test: `BUILD FAILED`) |
| `TIMEOUT` | the run took longer than its timeout | `FAILED (timeout <s> s)` |
| `ERROR` | the program could not be started | `FAILED (error)` |

A case expecting `compile = "fail"` whose program compiles is a `MISMATCH`, reported as
`FAILED (compiled)`.

## 8.6 `--bless`

`koloq test --bless` writes the references instead of comparing with them (6.13
rule 13): each selected test whose standard output is compared with a file — its
reference, a case's `stdout`, the reference a case takes from its program — runs
without that comparison, and when everything else it expects holds, the file is replaced
by what it printed (with `stdout_prefix`, the lines kept). It never creates a file: to
start one, create it empty, bless it, and read the difference before committing it.

## 8.7 Errors

`cases.toml` is read before anything is built; its first error ends the command with
status 1, placed in the file (1.5: `koloq: error: <file>:<line>:<column>: <detail>`). The
detail names the case by its rank, `[[case]] #<n>: …`:

| Error | Detail |
|---|---|
| a table at the top other than `case` | `unknown key '<key>' (expected 'case')` |
| `[build]` | `[build] does not apply in a package: the package graph builds the libraries` |
| `build` in a case | `'build' does not apply in a package: the package graph builds the libraries` |
| `kqc_flags` in a case | `'kqc_flags' does not apply in a package: the profile chooses the compiler's options` |
| a key the format does not have | `unknown key '<key>' (expected …)`, `unknown key 'expect.<key>' (expected …)` |
| no `id` | `id is required: the case's name` |
| a name given twice | `the case '<name>' is given twice` |
| the name of another test (a test program run on its own) | `'<name>' is the name of a test program` |
| a program that is not a test program | `no test program '<p>' (tests/<p>.kq)` |
| a program in assembly (`.kqa`) | `'<p>': a program in assembly does not apply in a package` |
| a file that does not exist | `no file '<f>' in the tests directory` |
| `timeout` not a number | `timeout must be a number of seconds` |
| `stdin` not a string | `stdin must be a string: the program's standard input` |
| `deterministic` not a table | `deterministic must be a table: deterministic = { seeds = [1, 2, 3] }` |
| a key of `deterministic` other than `seeds` | `unknown key 'deterministic.<key>' (expected 'seeds')` |
| `seeds` missing, empty, or not whole numbers from 0 | `deterministic.seeds must be a non-empty array of seeds, whole numbers from 0` |
| a seed given twice | `the seed <n> is given twice in deterministic.seeds` |
| `deterministic` with `compile = "fail"` | `deterministic does not apply to a case that must not compile: nothing runs` |
| `compile` other than `"fail"` | `compile must be "fail"` |
| `code` neither a number nor `"nonzero"` | `code must be an exit status or "nonzero"` |

A TOML syntax error is reported as `<file>: <the reader's message>`.
