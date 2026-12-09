---
name: koloq-test
description: Write and run the tests of a Koloq package - test programs with the test module, reference outputs, tests/cases.toml (arguments, environment, stdin, expected exit code and output, programs that must not compile), and the examples of doc comments. Use when adding or fixing a test, when koloq test fails, or before declaring any change done.
---

# Testing a Koloq package

`koloq test` builds the package, then runs, side by side: every test program under
`tests/`, every `[[case]]` of `tests/cases.toml`, and the `@example`s of the doc comments.
`koloq test net` runs only the tests whose name starts with `net`; `--doc` runs the
examples alone.

## 1. A test program

Every `.kq` file under `tests/` is a test program (except under `tests/references/`,
`tests/fixtures/`, hidden directories, and directories holding a `koloq.toml`). It passes
when it exits with 0, and, if it has a reference, prints exactly that reference.

```koloq no-check
/# Tests of the parser of `myapp`. #/
program parse_test

import test
import myapp

fn test_empty() {
    test.assert_eq<int32>(myapp.parse("").len(), 0)
}

fn parse_a_bracket() {
    _ = myapp.parse("[")                  // a result must be used or discarded with `_ =`
}

fn test_bad_input_throws() {
    test.assert_throws_t<myapp.ParseException>(parse_a_bracket)
}

fn main() -> int32 {
    var runner : test.TestRunner = test.TestRunner()
    runner.add("empty", test_empty)
    runner.add("bad input throws", test_bad_input_throws)
    return runner.run_and_report()
}
```

The assertions are in the `test` module (`doc/stdlib/test/`): `assert_eq<T>`, `assert_ne`,
`assert_true`, `assert_false`, `assert_near` (floats), `assert_throws`, `assert_throws_t`
(a given exception type), `fail`; `test.fixture` for a server or a process the test
needs; `test.clock` to fire actors' timers without waiting (`manual()`, then
`advance(ms)`); `test.TestSuite` (cases with a setup and a teardown, `runner.add_suite`);
`test.Fuzzer` (a target that takes a string). Check a name in the reference before using it.

`assert_throws` and `assert_throws_t<E>` take a `fn()` **value**: pass a named function, as
above. A lambda can be one call, `|| { f() }`, or a body of statements (guide 29);
a named function reads better for a long one.

A failing assertion prints `[FAIL] <case> : <why>` and the summary
`2 cases: 1 PASS, 1 FAIL, 0 ERROR, 0 SKIP`; `koloq test` then reports the program
`FAILED (exit 1)` with that output.

**The return value of `main` is the exit status.** `run_and_report()` returns non-zero when
a test failed: return it. A `fn main()` without a result exits 0, and the test is reported
`ok` even though its assertions failed (checked: a failing `assert_eq` then passes).

## 2. References: the exact output

`tests/references/<name>.ref` is the output `tests/<name>.kq` must print, byte for byte
(line ends normalized). `tests/references/<name>.windows.ref` replaces it under Windows.
`koloq test --bless` rewrites the **existing** references from the current output: run it
only after reading the new output and deciding it is right; never to make a red test green.

## 3. Cases: running a program in a way of its own

`tests/cases.toml` runs test programs with arguments, environment, input, files, and says
what each run must produce:

```toml
[[case]]
id = "greet-fr"
program = "cli"                       # tests/cli.kq
args = ["--name", "Ada"]
env = { GREETINGS_LANG = "fr" }

[case.expect]
stdout_text = "Bonjour, Ada\n"

[[case]]
id = "no-name"
program = "cli"

[case.expect]
code = 2
stderr_contains = ["--name is required"]

[[case]]
id = "rejects-mutation"
program = "bad_mutation"              # a program that must NOT compile

[case.expect]
compile = "fail"
stderr_contains = ["KQC-E241"]
```

Other keys: `stdin`, `files` (placed before the run, or expected after it), `cwd`,
`timeout` (seconds, default 60), `vm_args`, `env_unset`, `server` (a program started first,
`{port}` its port), `deterministic = { seeds = [1, 2] }`
(the case once under each seed, below); in `expect`: `stdout` (a file),
`stdout_contains`, `stdout_lacks`, `line_count`, `stderr_text`, `stderr_lacks`, `code = "nonzero"`.
Placeholders `{run}`, `{bin}`, `{suite}` give the run, bin and tests directories. Full
format: `doc/lang/guide/appendix-g-koloq.html`. A program a case runs is not a test of its
own unless it has a reference: a program that needs arguments is not run without them.

Each case runs in its own empty directory under `target/<profile>/test-runs/`, with its
own `KOLOQ_DATA_HOME`: tests do not share files unless a case places them.

**Actors, timers, randomness: run under seeds.** `koloq test --seeds 1..50` runs every
test under `kqvm --deterministic` once per seed: one thread, a virtual clock (a `sleep`
costs no time), the actors' order and `random` drawn from the seed. A test that fails under
one seed is listed with its replay, `failed: rolls [seed 7] (replay: koloq test rolls
--seed 7)`, and fails the same way each time it is replayed. Keep the seeds that found a
defect in the case, `deterministic = { seeds = [7] }`, so it stays tested. Faults
(`--faults drop=0.01`) go in `vm_args`. Not for a test that talks to the network or
another process (what comes from outside is not reproducible), and not one that needs
`--workers` above 1.

## 4. Examples in doc comments

An `@example` of an exported declaration is a test (`doc/<module>.<symbol>`). It calls the
module by its qualified name and checks with `test.assert_*`, or with a trailing
`// => <value>` comment on the expression. Keep examples true: they are the first thing a
reader copies.

## 5. Statuses and what to do

| report | meaning | first look |
|---|---|---|
| `ok` | passed | |
| `FAILED (output differs)` | ran, printed something else | the diff it prints; is the reference or the code wrong? |
| `FAILED (exit <n>)` | wrong exit status | the program's error output: an uncaught exception prints its trace |
| `FAILED (fault)` | the virtual machine faulted | `koloq-debug` |
| `FAILED (timeout <n> s)` | ran past its timeout | a hang (`koloq-debug`), or a `timeout` too short |
| `FAILED (did not compile)` | the test did not build | the compiler's message above it |

## 6. Rules

- A change is not done until `koloq test` passes; a new behaviour gets a new test.
- Never weaken an assertion, delete a test or `--bless` a reference to get green. If the
  test is wrong, say why in your answer.
- A test that depends on time (sleeps, timeouts of a few milliseconds) fails under load:
  wait for a condition (a message, a file, a line of output) instead of a delay.
- Tests that need the network use a local server (`test.fixture`), never the internet.
