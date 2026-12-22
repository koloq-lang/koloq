# Contributing to Koloq

Thank you for helping. This file says how to build and check Koloq and what a
contribution must carry; the [Code of Conduct](CODE_OF_CONDUCT.md) says how we work
together.

## Where to start

- **A question, an idea, a design to discuss**: the repository's
  [Discussions](https://github.com/koloq-lang/koloq/discussions). Open an issue for a
  defect, with a program that shows it.
- **A library**: most of what Koloq lacks is libraries, and they live outside this
  repository. [koloq.org/contribute](https://koloq.org/contribute) takes you from an idea
  to a package in the official index.
- **A change to the language** -- its syntax, its rules, its standard library's shape --
  starts as a proposal in the [evolution](https://github.com/koloq-lang/evolution)
  repository, discussed before any code is written.
- **A fix or an improvement of the compiler, the VM, the standard library or the tools**:
  a pull request to this repository, checked as below. For a large change, say what you
  plan in Discussions first.

## Build

[`doc/BUILDING.md`](doc/BUILDING.md) lists the system libraries each platform needs. Then,
from the repository:

```sh
build/devenv.sh setup --prefix ~/koloq-dev   # an environment: bin/, lib/, doc/
source ~/koloq-dev/koloq.source              # every shell that builds or checks
build/build.sh all                           # the VM, the compiler, the library, the tools
```

`build/build.sh kqvm` rebuilds the VM alone when only `vm/` changed.

## Sign off your commits (DCO)

Every commit is signed off under the [Developer Certificate of Origin](https://developercertificate.org)
(DCO): by adding the line

```
Signed-off-by: Your Name <your.address@example.org>
```

you certify that you wrote the change, or have the right to submit it, under the
project's license. `git commit -s` adds the line for you. There is no other agreement
to sign: you keep the copyright of your work, and it is received under the license of
Koloq, the MIT license or the Apache License, Version 2.0, at the user's option.
Add your name to [`AUTHORS`](AUTHORS) with your first contribution.

## License every new file

Each file of the repository is licensed, one of two ways:

- **a source** -- the VM in C, the compiler, the standard library and the tools in
  Koloq, the build and the scripts, the VS Code extension -- starts with these two
  lines, in the file's comment syntax (after a `#!` line):

  ```
  // Copyright (c) 2026 Koloq contributors
  // SPDX-License-Identifier: MIT OR Apache-2.0
  ```

  The year stays 2026 and no person is named there (names go in `AUTHORS`).
- **everything else** -- test programs and their references, documentation, data,
  generated tables, third-party code -- is covered by a path of
  [`REUSE.toml`](REUSE.toml). A new kind of file gets its path there.

Code from another project is never given our header: it keeps its own license, gets its
own entry in `REUSE.toml`, and its license text in full in
[`THIRD_PARTY_LICENSES`](THIRD_PARTY_LICENSES).

## Comments describe the code

A comment, a doc comment, an error message or a test's name says what the code does,
why, its invariant or its trap -- never how it got there: no issue or bug number, no
"fix for", "workaround until" or "since version", no commit hash, no internal plan or
milestone. That history belongs in the commit message, which names the issue it fixes;
the test it adds is named after the behaviour it checks. A public, stable reference (a
standard, an RFC, a format specification of this repository) may be cited.
The checks enforce it: `marks: ... 0 over the baseline` (`tests/marks/check_marks.sh`;
`--list` shows each mark left).

## Check your change

Build first (`build/build.sh all`, or `build.sh kqvm` when only the VM changed),
then run the checks:

| Level | Command | When |
|---|---|---|
| D | `tests/run_checks.sh --docs` | a change of documents or comments only: the licenses and the marks |
| N0 | `tests/run_checks.sh --n0` | a check of a compiler change: the compiler's own stages |
| N1 | `tests/run_checks.sh --targeted` | before each commit: what changed since the last check |
| N2 | `KQ_CHANGED_BASE=origin/main tests/run_checks.sh --step` | before a pull request: everything not merged yet |
| N3 | `tests/run_checks.sh` | before a release: everything |

A pull request carries a green N1 at least, and says which check ran, with its counts.

**The nightly build.** Every night main's last commit is built for every target and checked
in CI, then published as the GitHub pre-release `nightly` when everything passed: a quick way
to try main without building it. What it checks, and how a nightly becomes a build `b<N>`:
[`doc/BUILDING.md`](doc/BUILDING.md) (the nightly build).

**What N0 and N1 count from.** They check the files changed since the last green check on
this clone; without one, the files the branch changes from `origin/main`. On a fresh clone
of `main`, with nothing changed yet, that is no file at all: the level prints
`0 file(s) changed` and checks nothing. Name the starting point yourself, a commit or a
tag:

```sh
KQ_CHANGED_BASE=b36 tests/run_checks.sh --n0         # every file changed since the build b36
KQ_CHANGED_BASE=origin/main tests/run_checks.sh --targeted
```

**How long they take** depends on how much changed and on the speed of one core, as for
the build. An N0 over the 31 files changed from `b36` to `82a04ad` took 38 min 48 s on a
4-core cloud machine (Scaleway DEV1-L, Debian 13, 1 GB at peak), and 4 min 55 s on a Mac mini M4.

**Run the checks in the foreground**, or from your tool's own background task: never with
the shell's `&`. A command a script starts with `&` ignores the interrupt signal (SIGINT),
and so do the processes it starts. The `test.fixture` program interrupts a process it
started and waits for it to end: under `&` the process goes on, the wait gives `-1`, and
the case fails in every sweep.

**A case can time out on a loaded machine.** The sweeps give each program 30 seconds; on a
busy machine `deterministic_blocking_root` (`tests/vm/cases`) can reach that limit and show
as a change. Run it alone before concluding that it fails:

```sh
kqc tests/vm/cases/programs/deterministic_blocking_root.kq -d /tmp/dbr --kqx dbr
kqvm --deterministic --seed 1 /tmp/dbr/dbr.kqx </dev/null   # reads at the end of the input: 50000
```

Read each count against the expected one printed beside it. Among them,
`licenses: ... 0 unlicensed` checks the rule above, `marks: ... 0 over the baseline` the
one of the comments. A new test is a program and its
reference (`.ref`) in the test trees, or a function of a test program; a frozen reference
changes on purpose only, and the commit message says so.

## Write the commit message

Say what changed and why, the figures when it is a measure, and which check ran with
its counts. Commit messages, code and comments are written in English.
