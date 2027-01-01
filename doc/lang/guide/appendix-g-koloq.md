# Appendix G — koloq (Package Manager)

**koloq** builds Koloq projects reproducibly. You describe a project in a
`koloq.toml` file: what it is, what it depends on, how to build it. koloq then:

- **resolves** the dependencies, picking exactly one version of each package;
- **locks** that choice in `koloq.lock`, so every machine builds the same thing;
- **fetches** what is missing, and **verifies** that what it fetched is what was locked;
- **compiles** everything in dependency order, through `kqc` (or `kqa` + `kql`);
- **tests** the project, by building and running its test programs.

It is the tool your CI runs: given the same `koloq.toml` and `koloq.lock`, two
machines produce the same build, or koloq tells you why not.

What koloq deliberately does **not** do is manage how a program *runs*: which VM
and with which options, environment variables, secrets, deployment stages. Those vary
per machine and per deployment, not per version of the code, and belong to
`kqdeploy`. The application's actor runtime configuration (`runtime.toml`) travels
with the code only as a default, which a deployment replaces. koloq's job ends
with a directory, `target/<profile>/`, that holds everything needed to run what was
built. `koloq run` is a convenience on top of that, for the edit–run loop. Installing and
running someone else's application is **kqapp**'s ([Appendix J](appendix-j-kqapp.md)).


Contents:

- [G.1 Tutorial: a library, its tests, and an application that uses it](#g1-tutorial-a-library-its-tests-and-an-application-that-uses-it)
- [G.2 Tutorial: a workspace](#g2-tutorial-a-workspace)
- [G.3 Concepts](#g3-concepts)
- [G.4 Project layout: what is where, what to commit](#g4-project-layout-what-is-where-what-to-commit)
- [G.5 Manifest reference (`koloq.toml`)](#g5-manifest-reference-koloqtoml)
- [G.6 Command reference](#g6-command-reference)
- [G.7 Environment variables](#g7-environment-variables)
- [G.8 CI recipes](#g8-ci-recipes)
- [G.9 Publishing to a package index](#g9-publishing-to-a-package-index)
- [G.10 Troubleshooting](#g10-troubleshooting)
- [G.11 Limitations](#g11-limitations)

`koloq` is on `PATH` once the toolchain environment is activated, like `kqc` (see
[§3 Compilation](03-compilation.md)). `koloq --version` prints its version. The other
commands it runs keep their own names: the core keeps a short one (`kqc`, `kqa`, `kql`,
`kqvm`, `kqapp`), every other tool is `koloq-<name>` (`koloq-doc` for `koloq doc`,
`koloq-prof` for `koloq profile`, `koloq-lsp`, `koloq-mcp`, `koloq-repl`).

> The two tutorials below are executed by the test suite
> (`tests/pkg/programs/guide_examples.kq`): every command and file in them is exactly
> what runs. If you change them, run that test.

---

## G.1 Tutorial: a library, its tests, and an application that uses it

You will write a small library, test it, publish a version of it in git, and use
it from an application. Each step shows the command, what it creates, and what to
look at. Start in an empty directory:

<!-- tested-session: library-and-app -->

```bash
mkdir koloq-tour && cd koloq-tour
export TOUR="$PWD"
```

### Step 1 — create a library

```bash
koloq new greetings --lib
```

`koloq new` creates a directory with the standard layout:

```text
greetings/
├── koloq.toml      the manifest: what this package is
├── .gitignore      ignores target/ and .koloq/, which koloq generates
└── src/
    └── lib.kq      the sources (always under src/ by default)
```

The manifest is short:

```toml
[package]
name = "greetings"
version = "0.1.0"
edition = 1
language = "kq"
targets = [
    "kqs",
]

[resolution]
allow_global_libs = false
```

`targets = ["kqs"]` says this package builds a static library, something other
packages `import`. An application has `targets = ["kqx", "kqs"]`: a program and
the library that holds its logic (step 4, and [G.3](#a-package-a-library-a-program-or-both)).

Write the library. Each file below starts with a comment naming where it goes,
from the directory you started in:

```koloq
// file: koloq-tour/greetings/src/lib.kq
module greetings

/#
Builds the greeting for `name`.
#/
export fn greet(name: string) -> string {
    return "Hello, {name}!"
}
```

### Step 2 — test it

Everything under `tests/` is a test: each `.kq` file there is a small program,
compiled against your package and run by `koloq test`. It passes when it exits
with 0, which is what the standard `test` module's runner returns when every case
passes (see [§95 `test`](95-test.md)):

```koloq no-check
// file: koloq-tour/greetings/tests/greet.kq
program greet_test

import test
import greetings

fn test_greet() {
    test.assert_eq<string>(greetings.greet("Ada"), "Hello, Ada!")
}

fn main() -> int32 {
    var runner : test.TestRunner = test.TestRunner()
    runner.add("greet", test_greet)
    return runner.run_and_report()
}
```

```bash
cd greetings
koloq test
```

```text
   Compiling greetings 0.1.0
test greet ... ok
koloq test: 1 passed, 0 failed (test programs and doc examples)
```

The tests run side by side, and what a test prints is shown only when it fails.

`tests/` may hold sub-directories (`tests/net/client.kq` is the test
`net/client`); `koloq test net` runs only the tests whose name starts with `net`.
A project with **no** test makes `koloq test` fail, so a CI step that ran nothing
never looks green; pass `--allow-no-tests` if that is really what you want.

A test can also say **what it must print**: put the expected output in
`tests/references/<name>.ref` and the test passes only when it exits with 0 *and* prints
exactly that. `koloq test --bless` rewrites the references that exist from what the tests
print now (create an empty one first, then bless it, then read the diff before you
commit it):

```text
tests/
  greet.kq
  references/
    greet.ref        what greet.kq must print
```

When a program needs arguments, variables, files, or must end with another status, or
must *not* compile, describe it as a **case** in `tests/cases.toml`, next to the
programs — the same format as the toolchain's own tests:

```toml
# tests/cases.toml (tests/cli.kq reads --name and GREETINGS_LANG)
[[case]]
id = "greet-cli"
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

A case expects the status 0 unless it says `code`. Every test has a time limit — 60
seconds, `--timeout` changes it, a case's `timeout` too — and `-j <n>` sets how many run
at once (default: the processors).

`koloq test` also runs the **examples of your documentation comments**: each `@example`
of a module of the package becomes a test named after what it documents
(`doc/mylib.greet`), run after the programs of `tests/`; `koloq test --doc` runs them
alone, `koloq test doc/mylib.greet` one of them. An example calls the module by its
name and asserts with the `test` module, or ends a line with `// => <value>`:

```koloq
/#
The greeting for `name`.
@example
    mylib.greet("Ada")   // => "Hello, Ada"
#/
export fn greet(name : string) -> string {
    return "Hello, " + name
}
```

Mark an example ` ```koloq,no_test ` to show it without running it (the guide's chapter 47
says more).

### Step 3 — release a version

A dependency is usually a git repository, and a version is a git tag named
`v<version>` on a commit whose `koloq.toml` declares that same version. Put the
package under git, then let koloq cut the release:

```bash
git init --quiet -b main
git add .
git commit --quiet -m "greetings 0.1.0"
koloq release 0.1.0
cd ..
```

`.gitignore` kept `target/` (what the test built) out of the commit.
`koloq release` checked that the working tree was clean and the tag free, ran the
tests again, and tagged `v0.1.0`. The next time, `koloq release patch` (or `minor`,
`major`) also bumps `[package].version`, re-locks and commits before tagging, so the
tag and the manifest can't disagree. Nothing is pushed unless you add `--push`.

### Step 4 — use it from an application

```bash
koloq new hello
cd hello
koloq add greetings --git "file://$TOUR/greetings" --tag v0.1.0
```

Here the repository is a local directory; for a hosted one you would write
`--git https://github.com/you/greetings`. `koloq add` added one line to
`koloq.toml`, leaving the rest of the file as it was:

```toml
[dependencies]
greetings = {git = "file:///…/koloq-tour/greetings", tag = "v0.1.0"}
```

and created `koloq.lock` (step 5 explains it).

An application is made of two parts, and `koloq new` created both, with a test:

```text
hello/
├── koloq.toml      targets = ["kqx", "kqs"]: a program and its library
├── src/
│   ├── lib.kq      the library: the application's logic, what its tests import
│   └── main.kq     the program: it reads its arguments and calls the library
└── tests/
    └── hello.kq    a test of the library
```

The program can't be tested by another program, but its library can: put the
logic in `src/lib.kq`, and keep `src/main.kq` thin. Write the library — the
module carries the package's name:

```koloq no-check
// file: koloq-tour/hello/src/lib.kq
module hello

import greetings

/#
The welcome message of the application for `who`.
#/
export fn welcome(who: string) -> string {
    return greetings.greet(who) + " Welcome to koloq."
}
```

then the program, which imports it like any client does (a program can't take the
name of a module it imports: `koloq new` calls it `main`):

```koloq no-check
// file: koloq-tour/hello/src/main.kq
program main

import io
import hello

fn main() {
    io.println(hello.welcome("world"))
}
```

and its test:

```koloq no-check
// file: koloq-tour/hello/tests/hello.kq
program hello_test

import test
import hello

fn test_welcome() {
    test.assert_eq<string>(hello.welcome("Ada"), "Hello, Ada! Welcome to koloq.")
}

fn main() -> int32 {
    var runner : test.TestRunner = test.TestRunner()
    runner.add("welcome", test_welcome)
    return runner.run_and_report()
}
```

```bash
koloq run
koloq test
```

```text
   Compiling greetings 0.1.0
   Compiling hello 0.1.0
Hello, world! Welcome to koloq.
```

koloq builds the library first — `src/` without `main.kq`, into `hello.kqs` — then
`src/main.kq` alone against it, into `hello.kqx`; the test program is compiled
against the same library. The `Compiling` lines are koloq's progress, on stderr; the
program's output alone is on stdout, so `koloq run > out.txt` captures just
`Hello, world! Welcome to koloq.`. Run it again: nothing is recompiled, since
nothing changed.

### Step 5 — what koloq wrote, and what to commit

```bash
koloq tree
cat koloq.lock
```

```text
hello 0.1.0
└── greetings 0.1.0
```

`koloq.lock` records, for every package in the graph, the exact version, source,
commit and content checksum that were resolved:

```toml
version = 2

[[package]]
name = "greetings"
version = "0.1.0"
source = "git+file:///…/greetings?tag=v0.1.0"
resolved = "e6dae83f3508ead312805452e7fabfc33630cd94"
checksum = "kqsum2:15beed3d…"
dependencies = []
```

From now on, a build uses exactly that, on any machine. If someone moves the
`v0.1.0` tag to other content, the checksum no longer matches and the build fails
instead of silently compiling something else.

**Commit** `koloq.toml`, `koloq.lock`, `src/`, `tests/` and `.gitignore`.
**Don't commit** `target/` (build output) or `.koloq/` (diagnostic state); both are
regenerated. [G.4](#g4-project-layout-what-is-where-what-to-commit) lists every path.

### Step 6 — the CI gate

```bash
koloq build --locked
```

`--locked` makes the build fail, rather than update `koloq.lock`, if the manifest
asks for something the lock doesn't say. In CI, that turns "someone forgot to
commit the lock" into a red build instead of an untested change.

The program built is in `target/debug/`, together with everything it needs to run
(its dynamic-library dependencies, if any): koloq is not needed to run it.

```bash
ls target/debug
```

```text
artifacts.toml  hello  hello.kqx  hello.kqs  test-runs  tests
```

`artifacts.toml` lists what the directory holds, for scripts and for `kqdeploy`
(and, under `[[native]]`, the native libraries the program needs). `hello.kqs` is
the application's library, `tests/` the test programs `koloq test` built.

### Step 7 — documentation

The `/# ... #/` comment on `greet` is its documentation ([§47](47-doc-comments.md)).
`koloq doc` renders the project's documentation with koloq-doc; `--deps` adds the
packages it depends on, at the versions locked:

```bash
koloq doc --deps
```

```text
  hello 0.1.0 -> …/hello/target/doc/hello
  greetings 0.1.0 -> …/hello/target/doc/greetings
…/hello/target/doc/index.html
```

Open `target/doc/index.html`: one entry per package, with its version.

<!-- end-tested-session -->

---

## G.2 Tutorial: a workspace

When several packages live in one repository and are developed together, make the
repository a **workspace**: one lock and one `target/` for all of them, one version
of each shared dependency across all of them.

<!-- tested-session: workspace -->

```bash
mkdir shop && cd shop
koloq new core --lib
koloq new app
```

The root manifest only lists the members. Without a `[package]` table, it is a
*virtual* workspace: it groups, it builds nothing of its own.

```toml
# file: shop/koloq.toml
[workspace]
members = ["core", "app"]
```

```koloq
// file: shop/core/src/lib.kq
module core

export fn answer() -> int32 {
    return 42
}
```

A member depends on another member by path:

`app` is an application, a program and its library as `koloq new` made it
([G.3](#a-package-a-library-a-program-or-both)); its program uses `core`:

```toml
# file: shop/app/koloq.toml
[package]
name = "app"
version = "0.1.0"
targets = ["kqx", "kqs"]

[dependencies]
core = { path = "../core" }
```

```koloq no-check
// file: shop/app/src/main.kq
program main

import io
import core

fn main() {
    io.println("answer = {core.answer()}")
}
```

```bash
koloq build
koloq run -p app
```

```text
   Compiling core 0.1.0
   Compiling app 0.1.0
    Finished app 0.1.0 [kql] -> …/shop/target/debug/app.kqs (member)
    Finished app 0.1.0 [kqx] -> …/shop/target/debug/app.kqx (member)
    Finished core 0.1.0 [kql] -> …/shop/target/debug/core.kqs (member)
answer = 42
```

`koloq build` at the root builds every member into the shared `shop/target/debug/`
and writes one `shop/koloq.lock`. `-p <member>` picks a member; inside a member's
directory, it is picked for you, and the command still uses the workspace's lock
and `target/`, never a second one:

```bash
cd app
koloq run
```

<!-- end-tested-session -->

A larger, real example: [`doc/lang/demo/`](../demo/README.md) is a workspace of 91
packages, one per standard-library demo. `koloq build` there compiles every demo, and
`koloq run -p regex_demo` runs one.

---

## G.3 Concepts

### A package: a library, a program, or both

A source file is either a `module` — it exports, other code imports it — or a
`program` — it has `main` and can't export. A package is therefore a library, a
program, or both, as its `targets` say:

| `targets` | What `src/` holds | What is built |
|---|---|---|
| `["kqs"]` (or `"kqd"`) | the library: the module named like the package, its files and sub-modules | `<name>.kqs` from all of `src/` |
| `["kqx"]` | a program | `<name>.kqx` from all of `src/` |
| `["kqx", "kqs"]` | both: the library, and the program in `src/main.kq` | `<name>.kqs` from `src/` without `main.kq` first, then `<name>.kqx` from `src/main.kq` alone, against that library |

The last row is what `koloq new` creates for an application, and what makes it
testable: tests are programs that `import` the package, so they can only reach its
library. Hence the guideline: **the logic goes in the library, `main.kq` stays
thin** — it reads the arguments, calls the library, returns a status.

- `src/main.kq` imports the library like any client (`import <name>`). A program
  can't take the name of a module it imports: call it `main` (as `koloq new` does).
- With both targets, `src/main.kq` is required; without it, the build stops and
  says so.
- A package that depends on such a package gets its library; its program is never
  linked into another package.
- Several applications, or several libraries developed together, are several
  packages: a [workspace](#workspaces).

### The manifest and the lock

They answer two different questions.

- `koloq.toml` says **what you want**: "greetings, from this repository, at tag
  v0.1.0", or "any 1.x of `hash` from the index, at least 1.2". You write it.
- `koloq.lock` says **what you got**: the exact version, commit and content
  checksum of every package in the graph, transitive ones included. koloq writes
  it; you commit it.

A build reads both. As long as the lock still satisfies the manifest, the lock
wins: nothing moves on its own. Two commands rewrite it: `koloq lock` (after you
edited the manifest; it keeps everything that still fits) and `koloq update` (it
re-resolves from scratch, and is the only way a version goes *up*).

### Choosing versions: Minimal Version Selection

When several packages depend on the same one, koloq must pick one version for
all of them. It uses **Minimal Version Selection** (MVS, as in Go): each dependent
states the *minimum* it needs, and koloq picks the **highest of those minimums**,
never anything newer.

```text
app ──> http  (needs log >= 1.2)
   └──> audit (needs log >= 1.4)
```

`log 1.4` is selected: it satisfies both, and it is the oldest version that does.
A `log 1.9` published yesterday changes nothing until someone asks for it
(`koloq update`, or a manifest requiring `>= 1.9`). Builds don't drift because of
what other people publish.

Two limits apply:

- **One major version per package.** `log 1.x` and `log 2.x` can't both be in the
  graph. That is the toolchain's rule too: a name designates one library per program,
  the first found on the library search path (as with a C linker or a Java
  classpath). Two dependents needing different majors is a resolution error naming
  both requirements; align them. The libraries koloq builds record the version of
  each library they were compiled against, so even outside koloq, linking one against
  another major of its dependency is refused ("mid.kqs was built against log 1.0.0,
  log 2.0.0 found first").
- **One source per package.** Two dependents naming different repositories (or a
  repository and a local path) for the same package name is an error too; there is
  no "maximum" of two different repositories.

### Where dependencies come from

| Source | Manifest form | Version it resolves to |
|---|---|---|
| A git tag | `{ git = "<url>", tag = "v1.2.0" }` | `1.2.0`, the tag. The package's own `koloq.toml` must say the same. |
| A git tag, monorepo | `{ git = "<url>", subdir = "libs/foo", tag = "libs/foo/v1.2.0" }` | `1.2.0`. A tag prefixed by the package's directory, so each package of a repository has its own versions. |
| A git commit | `{ git = "<url>", rev = "<sha>" }` | A pseudo-version from the commit date and SHA (`0.0.0-20261014063000-9f1c2ab4e5d6`). |
| A git branch | `{ git = "<url>", branch = "main" }` | The branch head **when locked**, then fixed like a commit. Only `koloq update` follows the branch again. |
| A local directory | `{ path = "../shared" }` | The version in that directory's `koloq.toml`. Not copied anywhere; used in place. |
| A package index | `"1.2"` or `{ version = "1.2" }` | The highest published `1.x` that is `>= 1.2.0` ([G.9](#g9-publishing-to-a-package-index)). |
| A built package | `{ kqp = "<url>", checksum = "sha256:…" [, signer = "ed25519:…"] [, mirrors = ["<url>", …]] }` or `{ kqp = "../dist/x-1.0.0.kqp" }` | The version in the archive's `kqp.toml`; the lock pins that archive until [`koloq update`](#managing-dependencies) ([Built packages](#built-packages-kqp)). |

A git source takes exactly one of `tag`, `rev`, `branch`; `tag`, `rev`, `branch` and
`subdir` belong to a git source only, `checksum` to a `kqp` one (required with a URL). Anything else is refused as soon as the manifest is
read.

A package that lives in a sub-directory of its repository (a monorepo) adds
`subdir = "libs/foo"` to its git source. Its versions are tagged
`libs/foo/v1.2.0` (as Go does), which is what `koloq release` creates there; a plain
`v1.2.0` is accepted too.

Such a package may depend on another package of its repository by `path`
(`metrics = { path = "../compat/metrics" }`): koloq takes it from the same repository, at
the same commit, and records it in `koloq.lock` by that commit
(`git+<url>?rev=<commit>&subdir=compat/metrics&by=path`), with the version of its own
`koloq.toml`. A path that leaves the repository is refused: depend on that package by git
or from an index.

### The global store

Everything fetched or compiled for dependencies lives in one store per machine,
`~/.koloq` by default (`KOLOQ_HOME`), shared by every project:

```text
~/.koloq/
├── store/<name>/<version>-<hash>/                   dependency sources, read-only
├── build/<name>/<version>-<hash>/<profile>-<tc>/     their compiled libraries, one per set of dependencies
├── git/<host>/<path>.git                             git clones (fetch cache)
├── index/<host>/<path>/                              package index clones
├── kqp/<name>/<version>-<h>.kqp, <version>-<h>/      built packages, and their content unpacked
├── refs/                                             which projects use what (for gc)
└── tmp/
```

Entries are **content-addressed**: `<hash>` comes from the package's content
checksum. Two projects using the same version of a package share one copy and one
compiled library, and a compiled library is reused only for the same content,
profile, toolchain version and installed standard library. Nothing in `store/` or `build/` is ever modified in
place, which is what makes sharing safe. `KOLOQ_BUILD_CACHE` can put `build/`
elsewhere ([G.7](#g7-environment-variables)).

### The content checksum (`kqsum2`)

A package's checksum is a SHA-256 over its files: paths and bytes, in sorted
order, independent of file dates or the order the filesystem lists them in. It
covers the package's content, and leaves out what tools generate next to it:
version-control directories, `.koloq/`, any sub-directory holding its own
`koloq.toml` (another package, such as a workspace member), and, at the package root,
`target/` (or the declared `target-dir`), `vendor/` and the package's own `koloq.lock`. Building a
local dependency on its own, which writes its `target/` and its `koloq.lock`, is
therefore not a change of that dependency.

### What `--locked` and `--offline` guarantee

- `--locked` (on `build`, `run`, `test`, `fetch`, `vendor`): resolution must
  produce exactly the committed `koloq.lock`, byte for byte, or the command fails.
  No lock at all counts as a difference.
- `--offline`: koloq never touches the network. Everything must already be in the
  store, or in the project's `vendor/` directory ([G.8](#g8-ci-recipes)).
  A dependency pinned by the lock needs nothing else: not even the package index.

### Profiles

A profile is a set of compiler settings. Two exist without being declared:

| Profile | `optimization_level` | `debug_data` | Selected by |
|---|---|---|---|
| `debug` | 0 | true | default |
| `release` | 3 | false | `--release` |

A profile is declared in its own table, `[profile.<name>]`, with **both** keys —
`optimization_level` (0 to 3) and `debug_data`:

```toml
[profile.release]          # overrides the built-in release
optimization_level = 2
debug_data = true

[profile.fast]             # a new profile: koloq build --profile fast
optimization_level = 3
debug_data = false
```

Declaring `[profile.release]` overrides the built-in one; any other name defines a
new profile (`--profile <name>`). Each profile builds into its own
`target/<profile>/` and its own store entries, so switching never overwrites
anything. In a workspace, the root's profiles apply to every member: declare them in
the workspace's `koloq.toml`; a member's own `[profile]` is ignored, with a warning.

These keys belong to a profile only: `optimization_level` written in `[package]` is an
unknown key there, which koloq ignores (G.5) — the build uses the profile's level.

### The three meanings of *release*

The word names three different things, which this guide keeps apart:

- **the `release` profile** (above): how a build compiles, optimized and without debug
  data; `--release` selects it, and `koloq pack` uses it unless `--profile` or `--debug`
  says otherwise;
- **`koloq release`** ([G.6](#g6-command-reference)): a new version of a package, its
  version raised in `koloq.toml`, the lock updated, committed and tagged, after its checks
  and tests;
- **a release of the toolchain**: a published build of Koloq itself (`b<N>`), the
  archives and packages that install it.

### Features

Features switch **optional dependencies** on:

```toml
[features]
default = ["logging"]
logging = ["dep:log_backend"]
tracing = ["logging", "dep:trace_backend"]

[dependencies]
log_backend   = { git = "…", tag = "v1.0.0", optional = true }
trace_backend = { git = "…", tag = "v1.0.0", optional = true }
```

A feature lists other features and `dep:<name>` entries; an optional dependency is
pulled in only when a `dep:` entry activates it. `default`, when declared, is
always active; `--features tracing` adds `tracing` (and with it, `logging`). A package can request features of its dependency with
`features = [...]` in the dependency's entry; a package reached from several places
gets the union of what was requested.

Features select dependencies only: there is no conditional compilation inside a
package yet ([G.11](#g11-limitations)).

### Workspaces

A workspace is a set of packages built together: one `koloq.lock`, one `target/`,
one resolution, one build policy (the root's profiles, toolchain requirement and
target directory). To the resolver, each member is simply a `path` dependency of
the root. Members depend on each other with `path` dependencies, and a dependency
shared by several members gets one version for all of them.

The root is either *virtual* (`[workspace]` only) or a package of its own, built
like a member when it has sources. Commands run at the root act on the whole
workspace; `-p <member>`, or running inside a member's directory, narrows `build`,
`run`, `test`, `tree` and `add`/`remove` to that member.

A workspace is a build-time grouping only. Grouping packages into services that
run together is `kqdeploy`'s job, whose manifest typically sits at the same root.

### The target directory

`koloq build` puts its output in `target/<profile>/`: the project's executables
and libraries, a copy of every dynamic library (`.kqd`) they depend on, the
packages' resources (`resources/<package>/`) and actor descriptors
(`runtime/<package>/`), and `artifacts.toml`. The directory is self-sufficient:

```bash
kqvm -l target/debug target/debug/hello.kqx
```

runs the program without koloq. Static libraries
(`.kqs`) are linked into what uses them and don't need to be there; the standard
library comes with the toolchain.

A package built into `target/` is recompiled only when one of its inputs changed:
its sources, the exact packages it depends on, the profile, the toolchain or the
installed standard library. Each package's fingerprint is kept in
`target/<profile>/.fingerprint/`.

### Resources and user data: what a program reads, what it writes

Besides its code, a program uses two kinds of files, which never mix:

| | **Resources** | **User data** |
|---|---|---|
| What | the files a package **ships**: translation catalogs, data tables, templates, a default document | the files a program **writes**: a user's documents, settings, history, cache |
| Who owns them | the package: the same for every user of a version | the user: each one has their own |
| Where they live in the project | `resources/` beside `src/` (`[resources]`), committed | nowhere: never in the sources, never committed |
| Where they are at run time | `target/<profile>/resources/<package>/`, beside the program | the user's directories, or the one `KOLOQ_DATA_HOME` names |
| Module | [`resources`](126-resources.md): read-only | [`appdata`](127-appdata.md): read and write |

**Resources.** `koloq build` deploys the resources of every package of the graph (the
root, the members, the dependencies) into `target/<profile>/resources/<package>/`
([`[resources]`](#resources-the-packages-non-code-files)). A program reads them by package
name and relative path, never from the current directory:

```koloq no-check
var banner : string = resources.read_text("notes", "banner.txt")
var catalog : array<uint8> = resources.read_bytes("locale", "cldr.ncdat")   // a dependency's
```

`resources` looks in `KOLOQ_RESOURCE_PATH` first (`koloq run` and `koloq test` put
`target/<profile>/resources` there), then in `resources/` beside the running `.kqx`, then
in the standard library's. A program deployed elsewhere takes its `resources/` directory
with it. A program never writes into its resources: they are replaced at every build.

**User data.** What the program writes goes through `appdata`, which gives four
directories per application, by the conventions of each platform, private to the user:

| Function | For | Linux |
|---|---|---|
| `appdata.data_dir(app)` | what the user would lose (a wallet, a vault, documents) | `~/.local/share/<app>` |
| `appdata.config_dir(app)` | the user's settings | `~/.config/<app>` |
| `appdata.state_dir(app)` | kept between runs, not worth a backup (history, logs) | `~/.local/state/<app>` |
| `appdata.cache_dir(app)` | deletable at any time | `~/.cache/<app>` |

`<app>` is the name the program gives, by convention its package's. A data file that
starts from a default the package ships is made once from a resource with
`appdata.seed`, then belongs to the user, and is written atomically:

```koloq
program notes

import io
import io.file
import fs
import appdata
import resources

fn main() {
    io.println(resources.read_text("notes", "banner.txt"))
    // The first run copies resources/default_notes.txt; later runs keep the user's file.
    var path : string = appdata.seed("notes", "notes.txt", "notes", "default_notes.txt")
    fs.write_text_atomic(path, io.file.read_file(path) + "One more note.\n")
}
```

**Where the data go, by the way the program is started.** When `KOLOQ_DATA_HOME` is set,
`appdata` puts all four directories under `$KOLOQ_DATA_HOME/<app>/{data,config,state,cache}`,
and koloq uses that to keep development away from the user's real files:

| Started by | `KOLOQ_DATA_HOME` | The data of `notes` |
|---|---|---|
| `koloq run` | `target/<profile>/data`, unless already set | `target/debug/data/notes/data/notes.txt` |
| `koloq run --user-data` | left as it is (not set) | `~/.local/share/notes/notes.txt` |
| `koloq test` | a new temporary directory per test program, removed after it | starts empty for every test |
| Run and Debug in VS Code | as `koloq run` (the extension starts the program from `koloq run --print --json`) | `target/debug/data/notes/…` |
| the user, `kqvm` on the installed program | not set | the platform's directories |
| a service, a container | set by the deployment (`/var/lib/notes`, a volume) | `$KOLOQ_DATA_HOME/notes/data/…` |

So a development run starts from the shipped defaults and never touches what the program
wrote for the user, a test always starts from nothing (it writes or seeds what it needs),
and the data written while developing sit in `target/<profile>/data/`, which `koloq clean`
removes only after a confirmation that lists them (`--data` outside a terminal).

### Global libraries: what a project takes from the machine

A package imports its own modules, its dependencies and the standard library. Any other
library is a **global library**: one in a directory of `KOLOQ_LIB_DIR`, or one put by
hand in the standard library's directory. The standard library is recognised by its
identity: every library the toolchain installs in `KOLOQ_STD_LIB` carries the package
name `std` and the toolchain's version (and `kqtc`, the compiler as a library, its own).

By default koloq refuses a global library, at the `import` that names it, before
compiling anything — what the project builds must not depend on what lies around on one
machine:

```bash
$ export KOLOQ_LIB_DIR=~/koloq-libs          # holds geometry.kqs, built by hand with kqc
$ koloq build
koloq: error: /home/u/probe/src/main.kq:4:8: 'geometry' is a global library
  (/home/u/koloq-libs/geometry.kqs, not part of the standard library): declare it in
  [dependencies], or set [resolution] allow_global_libs = true
```

The usual fix is to make `geometry` a package and declare it. When a library really
belongs to the machine (a vendor's SDK installed there, a tool's library), the project
says so:

```toml
[resolution]
allow_global_libs = true
```

```bash
$ koloq build
warning: probe uses global libraries (geometry): its build depends on this machine
   Compiling probe 0.1.0
$ koloq tree
probe 0.1.0
└── geometry (global, KOLOQ_LIB_DIR)
```

What it allows, and what it does not:

- **The root and the workspace members only.** A dependency is built in the store,
  shared by every project of the machine: it never sees a global library, whatever its
  own manifest says (koloq warns that its `allow_global_libs` is ignored), and a package
  that imports one cannot be published.
- **After the standard library.** `KOLOQ_LIB_DIR` comes after the dependencies and the
  standard library in the search order: a global `io.kqs` can never replace the standard
  `io` (a warning says it is hidden). One named like a directory of the package's sources
  is an error, since `kqc` would take the library instead of the sources.
- **Recorded.** `koloq.lock` lists each global library the project imports, where it was
  found and the sha256 of its file (a `[[global]]` table); the fingerprint of the package
  takes it too. A global library that changes rebuilds the package, warns
  (`global library geometry changed since koloq.lock`) and fails `--locked`. On another
  machine where it is missing, or different, `koloq env doctor` says so, and
  `koloq tree` marks it `[missing]` or `[changed]`.
- **Not vendored.** `koloq vendor` copies packages, not the machine's libraries.

A standard library built before the identity existed cannot be told apart from global
libraries: the build stops with `the standard library in … is not marked: rebuild it
(build/build.sh all)`.

### Tools: programs a project runs

A **tool** is a program published as a package — a code generator, a linter, an asset
packer — that a project runs while it is developed or built, without linking it. The
project declares it in `[tool-dependencies]`, like a dependency, and koloq fixes its
version in `koloq.lock`, so that every developer and the CI run the same one, with
nothing to install by hand.

Say `api` generates its client code from a schema with `kqgen`, and packs its assets
with `kqpack` for the program to read at run time:

```toml
[package]
name = "api"
version = "0.3.0"
targets = ["kqx", "kqs"]

[tool-dependencies]
kqgen  = { git = "https://github.com/acme/kqgen", tag = "v1.2.0" }
kqpack = "0.3"

[[build.before]]                 # before compiling: may write sources
tool = "kqgen"
args = ["--schema", "api.json", "-o", "src/client"]
inputs = ["api.json"]
outputs = ["src/client"]

[[build.after]]                  # after the artifacts: what the program reads at run time
tool = "kqpack"
args = ["--in", "assets", "-o", "resources/assets.pak"]
inputs = ["assets"]
outputs = ["resources/assets.pak"]
```

```bash
$ koloq build
warning: this build runs tools: kqgen 1.2.0 (git+https://github.com/acme/kqgen?tag=v1.2.0), kqpack 0.3.1 (git+…)
   Compiling kqgen 1.2.0 (tool)
   Compiling kqpack 0.3.1 (tool)
     Running kqgen (before api)
   Compiling api 0.3.0
     Running kqpack (after api)
    Finished api 0.3.0 [kqx] -> /home/u/api/target/debug/api.kqx
$ koloq build                    # nothing changed: no step runs again
    Finished api 0.3.0 [kqx] -> /home/u/api/target/debug/api.kqx
```

How it behaves:

- **Each tool has a graph of its own.** Its dependencies are resolved apart from the
  project's: a tool built on `json` 1.1 never holds the project back on `json` 1.1. The
  lock records each tool (`[[tool]]`) and its packages (marked `tool = "kqgen"`);
  `koloq tree` shows them under `tools of api:`.
- **Built once, in release.** A tool is compiled in the store with the `release`
  profile, whatever the profile of the build, and reused by every project at that
  version.
- **Only declared tools run**, never a shell command, and the build says which before it
  runs them: the warning above appears on a fresh clone, or when a tool is added or
  moves to another version.
- **Incremental.** A step runs again only when its tool, its `args` or one of its
  `inputs` changed, or one of its `outputs` is missing. A `before` step does not depend
  on the profile: a release build after a debug one, or `koloq doc`, does not run it
  again. An `after` step runs again when the package's artifacts change, once per
  profile; its `outputs` land in `target/<profile>/`, where `koloq run` gives the program
  its resources.
- **Commit what `before` generates.** A dependency is built in the store from its
  repository and runs no step: what its steps generate must be in that repository.
  `koloq publish` refuses a package whose generated sources are missing at its tag, a
  dependency missing them fails with a message naming its author's mistake, and
  `koloq release` reruns every `before` step and stops if that changes a committed
  file (`the build steps changed src/client/types.kq: commit the generated sources,
  then release`).
- **Per package.** In a workspace, each member declares its own tools and steps; a
  virtual root may declare tools for `koloq exec` run at the root (a linter for the
  whole workspace), which the members do not inherit.

**Running a tool by hand.** Some tools are not build steps: a generator run now and
then, a scaffolder, a database migration, a mock server, a linter in CI. `koloq exec`
runs a declared tool, at its locked version, in the current directory:

```bash
$ koloq exec kqlint -- src/
$ koloq exec                     # the package's tools
kqgen 1.2.0  git+https://github.com/acme/kqgen?tag=v1.2.0
kqlint 0.4.0  git+https://github.com/acme/kqlint?tag=v0.4.0
```

There is no running an undeclared tool: declare it first (`koloq add kqlint --git … --tag
v0.4.0 --tool`). A tool that is a member of the workspace needs no `exec`:
`koloq run -p <member>` runs it. Installing a program on a machine is not koloq's job,
but `kqdeploy`'s.

### Built packages: `.kqp`

A **built package** is a package as koloq builds it, in one file ready to hand to others:
`<name>-<version>.kqp`. `koloq pack` makes it; another project can depend on it instead of
the sources, and a tool can be fetched already built. Bytecode is portable, so one `.kqp`
serves every platform.

```bash
$ koloq pack
   Compiling zlog 1.4.0
      Packed zlog 1.4.0 (release) -> /home/u/zlog/target/pack/zlog-1.4.0.kqp
             sha256:3f9c…
```

**What is in it.** The package alone, but all of it:

```
kqp.toml               what the archive is: name, version, profile, the toolchain
                       that built it, the SHA-256 of every file
koloq.toml             the package's manifest: its dependencies are resolved from it
lib/zlog.kqs           its libraries, with their documentation embedded
resources/, runtime/ its resources and actor descriptors
bin/zlogcat.kqx        a program it builds, with everything needed to run it: the .kqd,
bin/resources/…        resources and descriptors of its whole graph
runtime-ref.toml       only with `pack --runtime`: the Koloq Runtime the program runs on
src/                   only with `pack --with-sources`
```

A library's dependencies are **not** in it: the project that uses it resolves them, as it
would for the sources, so two packages that share `core` still share one `core`. A
**program** is the opposite: `bin/` is autonomous, so a tool fetched as a `.kqp` needs
no resolution and never constrains the project's versions. It embeds its static
libraries, the standard library's included: only the standard library's data files (time
zones, locale data) come from the toolchain.

**Using one.** Name it as a dependency (or a tool) instead of its sources:

```toml
[dependencies]
zlog = { kqp = "https://github.com/acme/zlog/releases/download/v1.4.0/zlog-1.4.0.kqp",
         checksum = "sha256:3f9c…" }
```

When the archive is also kept elsewhere, list the copies: they are tried in order when
the original does not answer, and must hold the same bytes (the checksum says so).
`kqp` stays the dependency's identity — adding or removing a mirror changes nothing in
the lock:

```toml
zlog = { kqp = "https://github.com/acme/zlog/releases/download/v1.4.0/zlog-1.4.0.kqp",
         mirrors = ["https://artifacts.acme.com/zlog/zlog-1.4.0.kqp"],
         checksum = "sha256:3f9c…" }
```

`koloq add zlog --kqp <url> --mirror <url>` writes it.

**An archive on a machine you reach over SSH**: an `ssh://[user@]host[:port]/path` URL, as
`kqp` or as a mirror (`/~/` for your home there). koloq copies it with the system's
`sftp`, your keys and your agent; it asks nothing and keeps nothing (`~/.ssh/config` says
the user, the port, the key). Accept the host's key once with `ssh <host>`.

```toml
zlog = { kqp = "ssh://build-01/srv/dist/zlog-1.4.0.kqp", checksum = "sha256:3f9c…" }
```

**An archive in an OCI registry** (Docker's, GitHub's, GitLab's, ECR, ACR, Harbor…, beside
your container images): an `oci://<registry>/<repository>:<version>` address, as `kqp`
or as a mirror. The registry keeps the `.kqp` as it is, as the one layer of an OCI
artifact, so its digest is the archive's checksum; the checksum chooses the build when the
version has several. koloq logs in with your `docker login` (or an `[auth]` entry of
`~/.koloq/config.toml` with a `username`), and pulls without an account from a public
registry. Without a network, an OCI layout on disk does the same: `oci-layout:<dir>:<tag>`.

```toml
zlog = { kqp = "oci://ghcr.io/acme/zlog:1.4.0", checksum = "sha256:3f9c…" }
```

Or let the index offer it: a version published with a `.kqp` beside its sources
(`zlog = "1.4"`) is taken already built when one fits your toolchain, compiled from
its sources otherwise; `--from-source` always compiles. Nothing of a `.kqp` is compiled:
its `lib/` takes the place of what compiling would have produced.

**What makes a `.kqp` fit:**

- **The same ABI identity.** Until 1.0, a `.kqp` serves only a toolchain of the same
  version and revision of the formats (`koloq-1.0.0-beta.5+f4`); after the ABI freeze, every
  compatible 1.x. Every
  `.kqx`, `.kqs` and `.kqd` carries that identity in its header, and the VM checks it too.
  **The ABI is a dependency** of a version (the index refuses a second ABI): all
  the `.kqp` of `zlog 1.4.0` are built for one ABI. When the toolchain moves to a new one, its author publishes `zlog 1.4.1`; a
  dependency on `zlog 1.4.0` meanwhile compiles its sources.
- **The same API of its dependencies.** A compatible version of `core` is enough
  to resolve, but a compiled library also relies on what it took from `core`: a struct's
  fields, an enum's values, a constant, a generic's body. The compiler records a
  fingerprint of what each library uses, and a `.kqp` whose fingerprint no longer
  matches is replaced by its sources (or refused, when it has none). koloq also notes
  each dependency resolved at another version than the one the `.kqp` was built with.
- **The same sources.** A `.kqp` from the index must name, by their `kqsum2`, the
  sources of that version: it is a build of them, nothing else.

**Profiles.** `pack` builds `release` unless told otherwise (`--profile`, `--debug`:
`zlog-1.4.0-debug.kqp`). Both are deterministic: packing the same tree twice, in any
directory, gives the same bytes, so anyone with the sources can rebuild a `.kqp` and
compare.

**Trust.** Each `.kqp` is checked against the SHA-256 that the lock, the index or your
manifest give, and each of its files against `kqp.toml`. Beyond that, two ways to know
where it comes from:

- **Rebuild it.** `koloq verify-build zlog-1.4.0.kqp` takes its sources (its `src/`
  when it was packed `--with-sources`, else the index's version of those sources, else
  `--source <dir>`), packs them again with the same profile and compares every file of
  `lib/` and `bin/`: `rebuilt: 3 files identical`. The same toolchain build is needed
  (`kqp.toml` records it); with another, `verify-build` says a difference may come from it.
- **Check its signature**, for a package whose sources are not public. The publisher makes
  a key once, and signs what they pack:

  ```bash
  $ koloq key new ~/.koloq/zlog.key          # PEM, readable by you only; OpenSSL reads it
  ed25519:3f9c…
  $ koloq pack --sign ~/.koloq/zlog.key
        Packed zlog 1.4.0 (release) -> /home/u/zlog/target/pack/zlog-1.4.0.kqp
    signed by ed25519:3f9c…
  ```

  A signature proves something only against a key you expect: write it in the dependency
  (`signer = "ed25519:3f9c…"`), or let the index name it (`publish --kqp` records the
  signer of a signed archive). Either way **the lock keeps the first key it sees** for a
  package, as SSH's `known_hosts` does: an archive of that package signed by another key
  is refused until `koloq update zlog`, which says it now trusts the new one. An index
  that was tampered with cannot then swap an archive, its checksum and its key at once.
  `kqapp verify <file> [--signer <key>]` prints who signed an archive.

**Its bill of materials.** Every `.kqp` carries `sbom.cdx.json`, a CycloneDX 1.6 document
made from the lock: the package with the SHA-256 of its libraries and programs, each package
it was built with (its version, license, source and `kqsum2`), the standard library, and who
depends on whom. Two packs of the same sources give the same bytes. `kqapp verify` shows one
line of it (`SBOM: 3 components, licenses: MIT, MIT OR Apache-2.0`) and refuses a bill that
names another graph than the archive's; `kqapp info --sbom <file>` prints it whole, for a
scanner or an audit.

A tool still runs code on your machine: the build names the tools it runs before running
them, built or not.

**What a `.kqp` gives away.** Without `--with-sources` it holds no source text, except
that of the generics it exports (an importer compiles their bodies again), comments
included. But it is not a closed distribution: the names of every function (private ones
too), parameter and local variable, the strings and the control flow are all readable with
`kqdis`, as in a Java `.class`. The `debug` profile adds line numbers; `embed_docs = false`
leaves out the documentation of the exported API, and with it the editor's hovers.

**`koloq` and `kqdeploy`.** A `.kqp` is what developers exchange: a dependency, a tool, a
program. `kqapp` runs one, in a narrow frame: **one program, on a machine that has
the Koloq runtime, under your account** ([Running and installing a built
package](#running-and-installing-a-built-package)). Whatever needs to know the target
machine — the VM of a platform, a stage, a secret, a system service, several services
together — is `kqdeploy`'s, which takes `.kqp` as its input.

### Running and installing a built package

Running someone's application, or installing it as one of your commands, is **kqapp**'s:
`kqapp run zlog@1.4`, `kqapp install zlog@1.4`, `kqapp list`, `kqapp update`
([Appendix J](appendix-j-kqapp.md)). It needs only the Koloq runtime — `kqvm`, `kqapp`
and the standard library's data files — not this toolchain. koloq builds, packs and
publishes the archives kqapp takes.

### The environment a program reads

A package declares the variables its code reads, so that whoever runs it knows what to
set, before it fails:

```toml
[env.DATABASE_URL]
description = "The database to connect to, as a URL"
required    = true
secret      = true

[env.ZLOG_LEVEL]
description = "The log level: debug, info, warn, error"
default     = "info"
```

A library declares what it reads, and every program that uses it inherits it: `pack`
gathers the declarations of a program's whole graph into its `.kqp`. The launching point —
`koloq run`, `kqapp run`, an installed launcher, `kqdeploy` — applies the defaults and
checks what is required:

```
koloq: error: notes 1.0.0: needs DATABASE_URL (sqlite: The database to connect to, as a URL): set it, or --env DATABASE_URL=…
```

So the default lives in the declaration only: read the variable without repeating it
(`env.require("ZLOG_LEVEL")`, [chapter 73](73-env.md)). `kqvm` alone does not apply defaults — it runs a program,
it does not launch one. A **secret** is never shown (`--print` writes `<secret>`) and
never written to an installation: `kqapp install --env DATABASE_URL=…` is refused; give its reference (`--secret DATABASE_URL=env:…`), or set it in the
environment that runs the program. A variable you do not declare is still readable.


---

## G.4 Project layout: what is where, what to commit

| Path | Written by | Commit it? | Safe to delete? |
|---|---|---|---|
| `koloq.toml` | you (`new`, `add`, `remove` edit it) | yes | no |
| `koloq.lock` | koloq (`build`, `lock`, `update`, `add`, `remove`) | **yes** | yes, but the next build may resolve differently |
| `src/` | you | yes | no |
| `tests/` | you (`tests/references/` too: `--bless` rewrites them, review the diff) | yes | no |
| `resources/` | you ([`[resources]`](#resources-the-packages-non-code-files)) | yes | no |
| `runtime/` | you ([actor descriptors](#runtime-the-actors-descriptors)) | yes | no |
| what `[[build.before]]` steps generate (`src/client/`) | the [tools](#tools-programs-a-project-runs) | **yes**: a dependency runs no step | yes: the next build generates it again |
| `target/` | `build`, `run`, `test` (`run` keeps the program's data in `target/<profile>/data/<name>/`) | no | yes (`koloq clean`) |
| `vendor/` | `koloq vendor` | yes, if you build offline from it | yes |
| `.koloq/` | `build` (`context.toml`), `publish` | no | yes (`koloq clean`) |
| `.gitignore` | `new`/`init` (once) | yes | — |

`src/`, `tests/` and `target/` are defaults; `[build]` in the manifest changes them
([G.5](#g5-manifest-reference-koloqtoml)). Inside `src/`, every sub-directory with
`.kq` files is a sub-module of the package, except hidden directories and
directories holding their own `koloq.toml` (another package); `kqc` applies the same
rule when used directly. In a package of two parts, `src/main.kq` is the program and
the rest of `src/` the library ([G.3](#a-package-a-library-a-program-or-both)).

---

## G.5 Manifest reference (`koloq.toml`)

A key koloq does not know is **refused** in `[build]` (its steps too), `[compile]`,
`[link]`, `[resources]`, `[native]`, `[runtime]`, `[env.<NAME>]`, a dependency and a tool,
but **ignored** in `[package]`, `[toolchain]`, `[resolution]` and `[profile.<name>]` — so a key
written in the wrong table there (`optimization_level` in `[package]`) has no effect.
Editors with the Koloq extension underline it.

### `[package]`

| Key | Default | Role |
|---|---|---|
| `name` | required | The package name: lowercase letters, digits, `_`, `-`, starting with a letter or digit. It's also the module name others `import`. |
| `version` | required | A SemVer version (`1.2.0`, `0.1.0-beta.1`). A git tag releasing it must be `v<version>`. |
| `edition` | `1` | The language edition (reserved: no effect). |
| `language` | `"kq"` | `"kq"`: Koloq sources, compiled by `kqc`. `"kqa"`: hand-written assembly, assembled by `kqa` and linked by `kql`. A manifest that still says `"nx"` or `"nxa"` is refused with the name to write. |
| `targets` | `["kqx"]` | What to build: `"kqx"` (executable), `"kqs"` (static library), `"kqd"` (dynamic library), or several. An executable and a library together make a package of two parts: its program is `src/main.kq`, its library the rest of `src/` ([G.3](#a-package-a-library-a-program-or-both)). Tests import the library. `koloq new` gives `["kqx", "kqs"]`, `koloq new --lib` gives `["kqs"]`. |
| `description`, `license`, `authors` | none | Free text; `license` is conventionally an SPDX identifier. |
| `embed_docs` | `true` | Embed the package's doc-comments in what it builds, so editors show its documentation even without its sources ([Appendix F](appendix-f-koloq-doc.md)). `false` opts out. |
| `schemas` | `false` | (`koloq openrpc` makes them one OpenRPC document, [G.6](#g6-command-reference).) Write the **schema files** of the package's actor interfaces: `schema/<module>.json` beside the library (`target/<profile>/schema/`) and in the `.kqp` (listed in `kqp.toml`'s `[contents]`), each message with its description, the JSON schemas of its arguments and result, and its `@effect` marks -- what MCP and JSON-RPC expose, and `ai.tool_specs` reads ([133.6](133-ai.md)). Read from the metadata, nothing runs. It embeds the documentation whatever `embed_docs` says. A package that sets it and exports no actor interface gets a warning. |
| `heap-size`, `stack-size` | none | The memory the program needs (`"64M"`, `"512k"`, `"1G"`), for a package that builds an executable. Written into the `.kqx`, which the VM keeps as a **minimum**: `koloq run`, `koloq test` and `kqvm target/<profile>/app.kqx` run with it, and a deployment can give more, never less ([chapter 72](72-os.md)). It is what the program needs everywhere, not a setting of one machine. |

### `[build]`: layout

| Key | Default | Role |
|---|---|---|
| `source-dir` | `"src"` | The directory compiled. `"."` keeps the sources at the package root. Defines the package, so no command-line override. |
| `tests-dir` | `"tests"` | Where `koloq test` looks for test programs. |
| `target-dir` | `"target"` | Where build output goes. Overridden by `KOLOQ_TARGET_DIR`, itself overridden by `--target-dir`: where to build is a machine choice. |
| `asm-dir` | `"asm"` | Where the package's `.kqa` sources are, assembled and linked into it (a mixed package). |
| `before`, `after` | none | The build steps, `[[build.before]]` and `[[build.after]]`: see [`[tool-dependencies]` and the build steps](#tool-dependencies-and-the-build-steps). |

### Mixed packages: Koloq and assembly

A package written in Koloq can carry functions written in Koloq assembly: put the `.kqa`
files in `asm/` (or `[build] asm-dir`), and declare each function in the `.kq` code with
`#extern`, naming the assembly label:

```text
mylib/
  koloq.toml
  src/mylib.kq
  asm/fast.kqa
```

```koloq no-check
module mylib

#extern(function="twice", key="__mylib_twice")
export fn twice(n : int32) -> int32
```

```kqa
.export __mylib_twice
.text
    .fn __mylib_twice(n: int32) -> int32
    .text
        fn_start
        mov R0, [n]
        add R0, R0, R0
        fn_ret R0
    .end
```

`koloq build` assembles `asm/`, compiles the module against it, and links the result
into the package's `.kqs` (or `.kqd`): a package that depends on `mylib` calls
`mylib.twice(21)` like any other function, with nothing to know about the assembly. A
changed `.kqa` rebuilds the package. (Such a library carries no package identity.)

### `[compile]` and `[link]`: what the compiler and the linker are asked

```toml
[compile]
warn-doc = "basic"          # off (default) | basic | strict: check the doc comments

[profile.release]
optimization_level = 3
debug_data = false
warn-doc = "strict"         # stricter for a release build

[link]
entry = "start"             # with a kqx target: the entry function, instead of main
binding = "now"             # with a kqd target: resolve every symbol at load (lazy by default)
init = "on_load"            # with a kqd target: run when loaded…
fini = "on_unload"          # …and when unloaded
```

`warn-doc` is `kqc --warn-doc` for the package: `basic` reports a `@param` that names
no parameter, a `@returns` without result; `strict` also a missing summary or an
undocumented parameter or result. The warnings show with `-v` (or as `diagnostic`
events with `--json`); they never fail a build. A profile's `warn-doc`
wins over `[compile]`'s.

`[link]` goes to what links the package: `kqc` for Koloq sources, `kql` for a package
written in assembly. A function is named as the source names it (`on_load`); without
`init`, a dynamic library keeps its module's initializer. A mixed package (Koloq and
assembly) building a `kqd` cannot give `init` or `fini` yet: its library is linked again
by `kql`, which takes the linked symbol, not the source's name.

### `[dependencies]` and `[test-dependencies]`

One entry per package, `name = <source>`, with the forms of
[Where dependencies come from](#where-dependencies-come-from). Every entry also
accepts:

| Key | Role |
|---|---|
| `optional = true` | Not pulled in unless a feature activates it (`dep:<name>`). |
| `features = [...]` | Features to enable in that dependency. |
| `link = "static" \| "dynamic"` | Link it from its `.kqs` (into your program) or its `.kqd` (loaded when the program runs, deployed beside it). Without `link`: its `.kqs` when it builds one. The dependency must build the kind asked; one named like a standard library module cannot be linked dynamically. |

`[test-dependencies]` are only for your tests: the programs of `tests/` can import them,
your own code (`src/`) cannot — `koloq test` compiles them, `build` and `run` don't — and
they never reach the packages that depend on yours. What `src/` imports, even only while
you develop, belongs in `[dependencies]` (optional, behind a feature, if it should not
always be built). Test dependencies are locked all the same, by every command — so
`koloq.lock` does not change with the last command, and `koloq add --test` checks that
the package exists.

**A package imports what it declares.** Besides the standard library and its own
modules, `import foo` compiles only when `foo` is in `[dependencies]` (or, for the tests,
`[test-dependencies]`) — or a dependency of one of those. In a workspace, a member that
imports another member, or a package only another member declares, fails even when that
package was built before: what builds on your machine builds on a clean one.

If `src/` imports one anyway, the build stops on kqc's `Unable to import module` and
koloq says why: `hint: 'greet' is a test dependency of app: only its tests can import it —
move it to [dependencies] to import it from src/`.

> `[dev-dependencies]` is refused, with a message naming `[test-dependencies]`:
> rename the table.

### `[patch]`: replacing a package everywhere

To try a fix in a package you depend on indirectly, without forking every package on
the way to it, replace its source for the whole graph:

```toml
[patch]
log = { path = "../log-fix" }                       # a local checkout with the fix
# log = { git = "https://github.com/you/log", branch = "fix-utf8" }
```

Every package of the graph that depends on `log` now gets it from there; the lock
records the patched source, so the build stays reproducible. A patch takes a `git` or
`path` source only, paths relative to the root. Rules:

- only the root manifest's `[patch]` (a workspace root's, in a workspace) applies; one
  in a dependency's manifest is ignored, so a package can't redirect its consumers;
- a patched version must still satisfy the registry requirements on that package
  (`log = "1"` can't be patched with a `2.0.0`);
- a patch nothing uses is reported as a warning (it may target an optional
  dependency the current features don't activate).

Remove the patch, re-lock, and the original source is back.

### `[native]`: native libraries used through `lang.ffi`

A package that calls a native library with `lang.ffi.load("sqlite3")`
([§90](90-lang.ffi.md)) declares it, so that a missing library is reported before
the first call fails:

```toml
[native]
sqlite3 = ">=3.35"     # a version range
m = {}                 # presence only
```

For whoever installs the application, name the system package that brings the library,
for each package manager you know it for (`apt`, `dnf`, `brew`, `winget`): `kqapp` then
gives the exact command that installs it, and runs it with `--system-libraries`:

```toml
[native]
sqlite3 = { version = ">=3.35", system = { apt = "libsqlite3-0", dnf = "sqlite-libs", brew = "sqlite" } }
```

koloq checks each requirement, of the project and of every package it depends on,
with the VM's own library search; the version comes from `pkg-config` when it knows
the library (otherwise only presence is checked, and a note says so). `build` reports
a problem as a warning (a program may never reach the call), `koloq env doctor` as a
problem, and `artifacts.toml` lists every requirement with what was found, for a
deployment to install or embed. koloq never downloads or compiles native code.

### `[env.<NAME>]`: the variables the code reads

| Key | Role |
|---|---|
| `description` | Required: what the variable is for. |
| `type` | `string` (default), `int`, `bool`, `float`, `path`, `url`: how a value is checked. |
| `required` | `true`: the program does not start without it. |
| `secret` | `true`: never shown, never written to an installation. |
| `default` | The value given when it is unset (a string); not with `required` or `secret`. |

Names are `[A-Z_][A-Z0-9_]*`; `KOLOQ_*` are the toolchain's. See [The
environment a program reads](#the-environment-a-program-reads).

### `[features]`

`name = [entries]`, an entry being another feature or `"dep:<optional dependency>"`.
`default` is special: active unless overridden. See [Features](#features).

### `[profile.<name>]`

A declared profile gives both keys, and may give `warn-doc`; a level outside 0 to 3 is
refused, another key is ignored. See
[Profiles](#profiles) for `debug` and `release`, which exist without being declared.

| Key | Role |
|---|---|
| `optimization_level` | Required. 0 to 3, passed to `kqc -O`. Not used for `language = "kqa"`, which has no optimizer. |
| `debug_data` | Required. `true` keeps debug information; `false` passes `--disable-debug` (and drops `kqa -g`). |

### `[resources]`: the package's non-code files

A package's **resources** are the files it needs that are not code — translation
catalogs, data tables, templates, a default document. They live in `resources/`
beside `src/`, are versioned and checksummed with the package, and follow it into
every package that depends on it.

```toml
[resources]
dir = "resources"                  # the default: resources/, when it exists
include = ["**/*.json", "*.money"]   # the default: everything
exclude = ["drafts/"]              # the default: nothing
```

| Key | Default | Role |
|---|---|---|
| `dir` | `"resources"` | The directory, relative to the package. A declared one must exist; `""` means the package has none. |
| `include` | `["**"]` | Patterns of the files to deploy. |
| `exclude` | `[]` | Patterns of the files to leave out. |

Without a `[resources]` section, a `resources/` directory, when there is one, is
taken whole. The patterns are gitignore's: `*` and `?` stop at `/`, `**` crosses
directories, a trailing `/` takes what is under a directory, and a pattern without
another `/` matches at any depth (`*.json`, `drafts/`); a leading `/` anchors it at
the root. Hidden files (`.DS_Store`, `.git/`) are never resources, and a symbolic
link stops the build.

**Where they go.** Every `koloq build` rebuilds
`target/<profile>/resources/<package>/` for each package of the graph that has
resources — the root, each workspace member, each dependency — and lists every file
with its checksum under `[[resources]]` in `artifacts.toml`. A file removed from
`resources/` disappears from `target/`; a resource changed is redeployed without
recompiling anything.

**Reading them.** A program finds its resources, and its dependencies', next to
its executable: `<directory of the .kqx>/resources/<package>/<path>`. The
[`resources`](126-resources.md) module resolves them for it (with
`KOLOQ_RESOURCE_PATH` set by `koloq run` and `koloq test`); never look them up from
the current directory, which is wherever the program was started. See also
[Resources and user data](#resources-and-user-data-what-a-program-reads-what-it-writes).

Resources are read-only, the same for every user of a version. A file the program
writes — a user's document, a cache — is not a resource: it is the program's
**data**, which the [`appdata`](127-appdata.md) module places in the user's data,
configuration, state or cache directory (and `appdata.seed` makes one from a resource,
once).

`[assets]` is refused, with a message pointing
here.

### `runtime/`: the actors' descriptors

A package that defines actors ships their supervision with it: one `.actor` file per
supervised class ([chapter 44](44-supervision-pools.md)) in `runtime/`, at the root
of the package, next to `src/`. `runtime/` is the default: `[runtime] dir = "…"` names
another directory, `""` none. A descriptor names its class as the code does, `class = "Worker"` for a
class of the program, `class = "workers.Listener"` for one of module `workers`; the file
name is only for the reader.

```text
inventory/
├── koloq.toml
├── src/
└── runtime/
    ├── inventoryservice.actor     # [actor] class = "InventoryService", [supervision]…
    └── runtime.toml               # this program's: pools, `await` timeout
```

**A program's `runtime.toml`.** Pool sizes and the `await` timeout
([chapter 44](44-supervision-pools.md#runtimetoml)) concern a whole program, so only a
package that builds one gives them: `runtime/runtime.toml` is accepted in the root
package and in each workspace member that has an executable — each its own, even when
the members share `target/<profile>/`. In a library or a dependency it stops the build:
a library does not size the pools of the program that uses it. A virtual workspace root
is no package: a `runtime/` there stops the build too. It is the default the program
runs with; a deployment replaces it whole with `KOLOQ_RUNTIME_CONFIG`.

**What `koloq build` checks.** `runtime/` is flat and holds only `.actor` files — the
only descriptor type the runtime knows — that are files of the package (no
symbolic link; hidden files are left out). Each one must be a descriptor the VM can
use: valid TOML, every line `key = value`, a `[section]`, a comment or blank (a comment
may also end a line), an `[actor].class`, and a `[restart].policy`, if any, that is
`"on-failure"`, `"always"` or `"never"`. A class declared twice in the graph — two
packages, or two files — is refused, naming both: the VM would refuse to spawn it. A
program's `runtime.toml` is checked as the VM checks it at start. Any of these stops the build,
rather than leaving an actor unsupervised, or the VM refusing to start, at run time.

**Relations.** A descriptor may say how its actor starts and what it
depends on (koloq specification 7.3 rule 5); the VM ignores these tables, the build checks them:

```toml
[actor]
class = "shop.Gateway"

[lifecycle]
start = "boot"                       # or "on-demand", the default

[relations]
requires = ["shop.LocalCache", "kam:shop.database", "ext:pgsql"]
wants = ["kam:shop.cache"]
ready = "explicit"                   # or "start", the default
ready_timeout = "8s"
```

A target without a prefix (`shop.LocalCache`) must be an actor class of what was built, as
must `[actor].class`; a cycle through the relations other than `wants` is refused, naming
it. The services (`kam:`) and external dependencies (`ext:`) go to the `.kqp`'s `[needs]`.

**Where they go.** Every `koloq build` rebuilds `target/<profile>/runtime/<package>/`
for each package of the graph that has descriptors — the root, each workspace member,
each dependency — and lists every file, with its class and checksum, under
`[[runtime]]` in `artifacts.toml`. A program's `runtime.toml` goes beside its
package's descriptors, `target/<profile>/runtime/<package>/runtime.toml`, listed as the
`runtime` of that entry: the VM running `<package>.kqx` looks there. The VM looks for
descriptors in `runtime/` next to the program (and one level down), so `koloq run`,
`koloq test` (which copies `runtime/` next to each test program, with the package's
`runtime.toml` under the test program's name) and `kqvm target/<profile>/app.kqx` all find
them, wherever they are started from. A deployment replaces a descriptor with its own
through `KOLOQ_RUNTIME_DIR`, and the `runtime.toml` through `KOLOQ_RUNTIME_CONFIG`;
koloq sets neither.

### `[tool-dependencies]` and the build steps

`[tool-dependencies]` takes the source forms of `[dependencies]` — a registry
requirement, `git` with `tag`/`rev`/`branch` (and `subdir`), `path` — and `features`;
not `optional` nor `link`. The package named must build a program (`"kqx"` in its
`targets`). See [Tools](#tools-programs-a-project-runs).

Each `[[build.before]]` and `[[build.after]]` step, run in the order written:

| Key | Default | Role |
|---|---|---|
| `tool` | required | A tool of the package's `[tool-dependencies]`. |
| `args` | `[]` | Its arguments. It runs in the package's directory. |
| `inputs` | `[]` | Files and directories of the package it reads: a change runs the step again. |
| `outputs` | `before`: required; `after`: `[]` | What it writes: for `before`, in the package (sources, committed); for `after`, in `target/<profile>/`. A missing one runs the step again. |

Paths use `/`, stay inside the package (or the target directory for `after`), and have
no `..`. A dependency's tools and steps are ignored.

### `[indexes]`: the package indexes the project uses

```toml
[indexes]
acme = "https://git.acme.com/platform/koloq-index.git"

[dependencies]
acme-db = { version = "2.0", index = "acme" }
```

A dependency without `index` comes from the default index. Written at the project's root
only; how to reach the index and whom to trust there belong to your machine
(`~/.koloq/config.toml`, [G.9](#g9-publishing-to-a-package-index)).

### `[toolchain]`

| Key | Role |
|---|---|
| `required` | A version range the toolchain on `PATH` must satisfy (`">=0.2.0,<0.3.0"`). Checked before every build, so a wrong toolchain is a clear error, not an odd compile failure. |
| `channel` | Reserved; not enforced. |

The toolchain's version is the second word of `kqc --version` — a full SemVer, such as
`1.0.0-alpha.1+b7.dev` for a pre-release. It is compared **by precedence**, the
order of SemVer: a pre-release is accepted by any range it falls into, even one that
names no pre-release. So `1.0.0-alpha.1` satisfies `">=0.1.0"` and `"<1.0.0"` (an alpha
comes before its release), but not `">=1.0.0"`. The build metadata (`+b7.dev`) is
ignored: two builds of the same version satisfy the same ranges, and switching from one
to the other rebuilds nothing.

| `required` | 1.0.0-alpha.1 | 1.0.0 |
|---|---|---|
| `">=0.1.0"` | yes | yes |
| `">=1.0.0-alpha.1"` | yes | yes |
| `">=1.0.0"` | no | yes |
| `">=0.1.0, <1.0.0"` | yes | no |

### `[resolution]`

| Key | Default | Role |
|---|---|---|
| `allow_global_libs` | `false` | Whether the package may import a **global library**: one of `KOLOQ_LIB_DIR`, or one put in `KOLOQ_STD_LIB` by hand (without the standard library's identity `std`). `false`: such an import is an error. `true`: allowed for the root and the workspace members (never for a dependency), searched after the standard library, recorded in `koloq.lock`. See [Global libraries](#global-libraries-what-a-project-takes-from-the-machine). |

### `[workspace]`

| Key | Role |
|---|---|
| `members` | Directories of the member packages, glob patterns allowed (`["core", "libs/*"]`), relative to the root. Each must have its own `koloq.toml`. |

A virtual workspace root has `[workspace]` and no `[package]`; it may also declare
`[profile.*]`, `[toolchain]`, `[resolution]`, `[build] target-dir`, and
`[tool-dependencies]` for `koloq exec` run at the root (not inherited by the members;
no build steps).

---

## G.6 Command reference

### Options every command accepts

They can be written before or after the command (`koloq --home /tmp/h build` or
`koloq build --home /tmp/h`).

| Option | Role |
|---|---|
| `-C <dir>`, `--dir <dir>` | Act as if run from `<dir>`. |
| `--manifest-path <file>` | Use this `koloq.toml` instead of searching. By default koloq looks in the current directory and then in each parent, so commands work from `src/` or any sub-directory. |
| `-p <member>`, `--package <member>` | In a workspace, the member to act on. Default: the member whose directory you are in, else the whole workspace. |
| `-v`, `--verbose` | Show the compiler's full output. By default it is shown only when compilation fails; its warnings are always shown, for the package and its workspace members (a dependency's with `-v` only). |
| `--offline` | Never use the network ([guarantees](#what---locked-and---offline-guarantee)). |
| `--home <dir>` | The store to use, instead of `KOLOQ_HOME` or `~/.koloq`. |
| `--index <url \| name>` | The package index for registry dependencies, instead of `KOLOQ_INDEX_URL` and the official index: a URL, a path, or the name of an index of `~/.koloq/config.toml` ([G.9](#several-indexes-and-a-private-one)). |

Written before the command's name only: `--compile-mode in-process|subprocess` (whether
the compiler runs inside koloq, the default, or as a `kqc` process; default
`KOLOQ_COMPILE_MODE`), `--help` and `--version`.

### Options of `build`, `run` and `test`

| Option | Default | Role |
|---|---|---|
| `--release` | | Shorthand for `--profile release`. |
| `--profile <name>` | `debug` | The profile to build with. |
| `--features <a,b>` | | Features to activate, on top of `default`. With `-p`, features of that member. |
| `--locked` | | Fail instead of writing a different `koloq.lock`: the CI gate. |
| `--target-dir <dir>` | `target/` | Where output goes ([`[build]`](#build-layout)). |
| `--no-implicit-libs` | | Don't link the standard library implicitly: for building the standard library itself, or with no standard library installed. |
| `--from-source` | | Compile every package from its sources, never from a `.kqp` of the index ([Built packages](#built-packages-kqp)). |
| `--json` | | Report the build as JSON events (see [Maintenance and diagnostics](#maintenance-and-diagnostics)). |

`release`, `pack`, `profile`, `openrpc` and `contract` take these options too.

### Creating packages

**`koloq new <name> [--lib] [--language kq|kqa]`** creates `<name>/` with
`koloq.toml`, `.gitignore` and the sources: `src/lib.kq`, `src/main.kq` and
`tests/<name>.kq` for an application, `src/lib.kq` with `--lib`, `src/main.kqa` (or
`src/lib.kqa`) with `--language kqa`.
**`koloq init [<name>]`** does the same in the current directory; the name defaults
to the directory's. For a `kq` package the name is also its library's module (`import <name>`):
a name with a `-` or a leading digit names no module, and `new` and `init` refuse it,
suggesting the name with `_` (`my_app` for `my-app`).

### Managing dependencies

**`koloq add <name> <source> [--test | --tool] [--optional] [--features <a,b>]`** adds a
dependency (a [tool](#tools-programs-a-project-runs) with `--tool`) and re-locks. The source is `--git <url>` with one of `--tag`, `--rev`,
`--branch` (and `--subdir <dir>` for a monorepo), `--path <dir>`, `--kqp <url | file>` (a
[built package](#built-packages-kqp), checked before anything is written; without
`--checksum sha256:…` the one computed is written, and printed for you to compare with
the publisher's), or a registry
requirement: `koloq add log@1.2` (or `--version 1.2`), resolved through the index.
Only the dependency's line is added: comments and layout of `koloq.toml` stay as
they were (same for `remove`). If resolution
fails (a branch that doesn't exist, a tag whose version doesn't match), neither
`koloq.toml` nor `koloq.lock` is touched. Inside a workspace member, it edits that
member's manifest and re-locks the workspace.

**`koloq remove <name>`** removes a dependency or a tool and re-locks, with the same
all-or-nothing behavior. A tool a build step still uses is refused: remove the step
first.

**`koloq lock`** resolves and writes `koloq.lock` without building. Use it after
editing `koloq.toml` by hand. Everything still satisfied by the current lock stays
as it was.

**`koloq lock --check`** only says whether `koloq.lock` is what `koloq lock` would write:
it never goes to the network and never writes in the project (a locked package missing
from the store is extracted from its local clone, as any offline command does). Status 0
when it is; otherwise status 1, with what the lock misses (`+` added, `-` removed, `~`
changed). `--json` writes the same as an object, `status` being `in-sync`,
`out-of-date`, `missing`, or `unknown` (something is neither in the store nor in a local
clone, so it cannot be checked offline: `koloq fetch`). Editors run it on each save of
`koloq.toml`.

**`--json`** on `add`, `remove`, `update` and `lock` prints, instead of their lines, what
the command changed: the `koloq.toml` it edited and the packages the lock gained
(`added`), lost (`removed`) or changed (`changed`).

**`koloq update [<name>...]`** re-resolves ignoring the lock: the only command that
moves a version up, a branch to its new head, or a registry dependency to a newer
published version. With names, only those packages are released from the lock; the
others stay put. A dependency named by `kqp` stays on the archive the lock recorded, even
if its file was rebuilt since: `update` takes the new one; another version is another
entry.

**`koloq fetch [--locked]`** downloads every dependency into the store without
building; with `--locked`, fails if the lock is out of date. Useful as a separate
CI step before an `--offline` build.

**`koloq tree`** prints the resolved dependency tree (of the member, with `-p`), then the
tools of each package and their own graphs. **`koloq why <name>`** prints what depends on
`<name>`, and for a tool which packages declare it.

### Building, running, testing

**`koloq build`** resolves, locks, fetches, verifies and compiles everything into
`target/<profile>/`, recompiling only what changed. At a workspace root, it builds
every member (or the one given with `-p`).

**`koloq run [-- <args>]`** builds, then runs the executable with the toolchain's
`kqvm`, passing `<args>` to the program; its exit code is the program's. In a
workspace, it runs the member given with `-p`, the member you are in, or the only
executable member. Options of koloq go before the program's arguments; `--`
separates them unambiguously. To run with other VM options, or on another VM, run
`kqvm` yourself on the built program.

The program's data (the [`appdata`](127-appdata.md) module) go to
`target/<profile>/data`, not to the user's own directories: `koloq run` sets
`KOLOQ_DATA_HOME` there, unless it is set already. `koloq run --user-data` lets the
program use the user's real data directories.

**`koloq run --print [--json]`** builds, then writes how it would run the program
instead of running it — for a tool that starts the program itself, such as a debugger
or an editor. Alone, it writes one shell command line, the variables first:

```sh
$ koloq run --print -- input.txt
KOLOQ_DATA_HOME=/home/you/app/target/debug/data KOLOQ_RESOURCE_PATH=/home/you/app/target/debug/resources /usr/local/koloq/bin/kqvm -l /home/you/app/target/debug /home/you/app/target/debug/app.kqx input.txt
```

With `--json`, the same as an object: `vm`, `vm_args` (the VM's options, `-l` and the
target directory), `program`, `args`, `cwd`, and `env` — only the variables koloq sets;
the program inherits the rest of the environment —, plus `source_roots`: the directory of
each package's sources, by package name. A debugger passes it as `sourceRoots` when it
launches the program, to show the source of every frame, the dependencies' included.

**`koloq profile [--instrument] [--heap] [-o <file>] [-- <args>]`** builds, then runs the
program as `koloq run` would, under the profiler `koloq-prof` ([Appendix L](appendix-l-koloq-prof.md)),
and writes its profile to `target/<profile>/<package>.kqprof`. The profile keeps each
package's source directory, so `koloq-prof report --lines` and `koloq-prof annotate` show the source of
every file, the dependencies' too. Profile a `--release` build: the default `debug` profile is
not optimized. The options are `koloq-prof run`'s (`--period`, `--alloc-bytes`, `--timeline`,
`--native-cpu`, `--quiet` too).

**`koloq test [<filter>] [--no-run] [--allow-no-tests] [-j <n>] [--timeout <s>] [--bless] [--seed <n> | --seeds <a>..<b>] [--prof]`**
builds the package with its test dependencies, then builds and runs every test program
under `tests/`, the cases of `tests/cases.toml`, and the examples of the documentation
comments.

| Option | Role |
|---|---|
| `<filter>` | Only tests whose name starts with it: `koloq test net` runs `net/client` and `net/server`. |
| `--no-run` | Build the test programs without running them (to split building and running in CI). |
| `--allow-no-tests` | Succeed when there is no test. By default, no test at all is a failure. |
| `--doc` | Only the examples of the documentation comments. |
| `-j <n>` | How many tests run at once (default: the processors). |
| `--timeout <s>` | The time limit of a test that gives none (default: 60 seconds). |
| `--bless` | Rewrite the existing references from what the tests print, instead of comparing. |
| `--seed <n>` | Run every test under `kqvm --deterministic --seed <n>` (one thread, a virtual clock, every draw from the seed): to replay a failure. |
| `--seeds <a>..<b>` | Run every test once under each seed from `<a>` to `<b>` (at most 10000): to look for an order of the actors that breaks. |
| `--prof` | Run each test under the profiler ([Appendix L](appendix-l-koloq-prof.md)), one at a time: its profile in `target/<profile>/test-profiles/<name>.kqprof` (a `/` of the name becomes `__`), its path printed after the test's line. `koloq-prof run`'s options follow it: `--instrument`, `--period`, `--alloc-bytes`, `--heap`, `--timeline`, `--native-cpu`. |

A test passes when its program exits with 0, prints its reference
(`tests/references/<name>.ref`) when it has one, and ends in time; a case of
`tests/cases.toml` passes when it produces what it expects. A failure says why:
`FAILED (exit 1)`, `FAILED (output differs)` with the first differing lines,
`FAILED (timeout 60 s)`. A test that doesn't compile counts as failed, and the other tests
still run. Each test program runs with data directories of
its own (`KOLOQ_DATA_HOME` on a new temporary directory, removed after it): a test never
sees another test's data, nor the user's. Two rules shape a test directory:

- a sub-directory with its own `koloq.toml` is a helper package, not tests: declare
  it in `[test-dependencies]` (`support = { path = "tests/support" }`) and import it
  from tests;
- tests import the package, so they reach its library only: an application with
  tests declares `targets = ["kqx", "kqs"]`, puts its logic in `src/lib.kq` and its
  program in `src/main.kq` ([G.3](#a-package-a-library-a-program-or-both)). A package
  without a library target refuses to run its tests, and says how to fix it.

In a workspace, `koloq test -p <member>` (or `koloq test` inside the member) tests
that member.

#### The test cases file, `tests/cases.toml`

`tests/cases.toml` describes **cases**: a test program run in a way of its own, and what
it must produce. Each `[[case]]` table is one case; its `[case.expect]` table, what it
expects. (The full definition, with every error message, is the koloq specification's
chapter 8, `doc/tools/spec/koloq/08-test-cases.md`.)

```text
tests/
  cases.toml          the cases
  cli.kq              a test program
  references/         what test programs must print (<name>.ref)
  fixtures/           files the cases place, or compare with
```

| `[[case]]` key | What it gives |
|---|---|
| `id` | **required**: the case's name, in the report and for `koloq test <filter>` |
| `program` | the test program to run (`net/client` for `tests/net/client.kq`); default: the `id` |
| `programs` | several programs with the same settings, one case each (`<id>/<program>`) |
| `args` | the program's arguments |
| `env`, `env_unset` | variables set, and removed, for the run |
| `stdin` | the program's standard input, written then closed |
| `vm_args` | options of the virtual machine (`["--heap-size", "8M"]`) |
| `deterministic` | `{ seeds = [1, 2, 3] }`: run the case once under each seed, in the deterministic mode of the virtual machine; `--seed` and `--seeds` replace them |
| `files` | files copied into the run directory first: `{ "config.toml" = "fixtures/config.toml" }` |
| `cwd` | where it runs, relative to the run directory; default: the package's directory |
| `timeout` | seconds (default: `--timeout`, else 60) |

| `[case.expect]` key | What must hold |
|---|---|
| `code` | the exit status, or `"nonzero"`; **default 0** |
| `stdout` / `stdout_text` | the whole output: a file of `tests/`, or the text itself; neither: the program's reference, if any |
| `stdout_contains`, `stdout_lacks` | fragments the output holds, or must not |
| `stdout_prefix` | compare only the lines starting with these |
| `line_count` | `[{ line = "ready", count = 2 }, { line = "retry", at_least = 1 }]` |
| `stderr_text`, `stderr_contains`, `stderr_lacks` | the same for the error output |
| `files` | files the run must leave: `{ "out.json" = "fixtures/expected.json" }` |
| `compile = "fail"` | the program must not compile (`stderr_contains` then checks the compiler's message) |

`{run}`, `{bin}` and `{suite}` in `args`, `env`, `vm_args` and expected text are the
run directory, its `bin/`, and the tests directory. A case runs in
`target/<profile>/test-runs/<id>/run`, emptied first: what it writes there stays
until the next run, to look at. A program a case names is not a test of its own
unless it has a reference, so a program that needs arguments only runs through its
cases.

```toml
# A program that must exit with 3 and say why
[[case]]
id = "bad-config"
program = "cli"
args = ["--config", "{run}/config.toml"]
files = { "config.toml" = "fixtures/bad.toml" }
[case.expect]
code = 3
stderr_contains = ["config.toml:2:1"]

# Two programs on the same input, each output compared with the same file
[[case]]
id = "samples"
programs = ["parse", "parse_fast"]          # cases samples/parse and samples/parse_fast
args = ["{suite}/fixtures/sample.txt"]
[case.expect]
stdout = "fixtures/sample.out"

# A program that must be refused by the compiler
[[case]]
id = "no-null"
program = "null_assign"
[case.expect]
compile = "fail"
stderr_contains = ["KQC-E"]
```

The file is checked before anything is built: an unknown key, a program that is not in
`tests/`, a missing file, two cases of the same name stop `koloq test` with the place
in the file. What the toolchain's own suites use and a package does not —
`[build]`, `build`, `kqc_flags` (the profile chooses the compiler's options), programs
in assembly — is refused. VS Code completes and checks the file as you type
([G.10](#g10-troubleshooting) explains the usual messages).

`build`, `run`, `test` and `release` run the package's build steps; `doc` runs its
`before` steps only.

**`koloq exec [<tool>] [--locked] [--print [--json]] [-- <args>]`** runs a tool the
package declares ([Tools](#tools-programs-a-project-runs)), built if needed, at its
locked version, in the current directory; the status is the tool's. Without a tool, lists
the package's tools. It builds nothing of the package and runs no build step. The tool
gets `KOLOQ_ROOT`, `KOLOQ_PACKAGE` and `KOLOQ_PACKAGE_DIR`. `--print` writes how it
would run it, as `run --print` does.

### Offline and vendoring

**`koloq vendor [--locked]`** copies every locked dependency from the store into
`vendor/<name>/<version>/`, with a `vendor/vendor.toml` index. Commit `vendor/` and
a machine with no network and an empty store can still build `--offline`: koloq
fills its store from `vendor/`, verifying each package against the lock's checksum.
`vendor` never downloads anything itself (run `koloq fetch` first); local `path`
dependencies are already in your repository and are not copied.

### Documentation

**`koloq doc [--deps] [--format html|md] [--private] [--target-dir <dir>]`** runs koloq-doc
([Appendix F](appendix-f-koloq-doc.md)) on each package's source directory and writes
the result to `<target-dir>/doc/<package>/`, with an index page listing every package
and its version -- and what its actors' descriptors need, `Needs: services kam:…; external
ext:…` ([`runtime/`](#runtime-the-actors-descriptors)). In a workspace, every member is documented (or the one given with
`-p`). `--deps` documents the packages of the resolved graph too, from their sources
in the store, so the documentation matches the lock. `--format` is `html` by default. `--private` includes symbols
that aren't exported. The path of the index is printed on stdout.

The packages documented together are linked: a type a signature names
(`fn draw(c: shapes.Circle)`) links to its page in that package's site, and so does
`@see greetings.greet` in a doc-comment.

### Maintenance and diagnostics

**`koloq env [--json] [--profile <name>] [--features <a,b>] [--target-dir <dir>]`** shows the project environment: its identifier (a hash of
the manifest, lock, toolchain version, profile, features and targets: the same
inputs give the same identifier on any machine), the toolchain found and whether it
satisfies `[toolchain].required`, and the paths in use (project root, source,
tests and target directories, store, build cache).

**`koloq env doctor`** checks the toolchain, that the lock matches the manifest,
that every locked package in the store still has its locked checksum, that the standard
library carries its identity at the toolchain's version (`stdlib`), and that every global
library the lock records is still there, unchanged (`global`), and that the skills
`koloq skills install` put match the installed toolchain (`skills`); it lists
every problem found and exits with 1 if there is any. `--json` lists them as objects
(`kind`, `message`), for editors and scripts.

**`--json`** on `build`, `run`, `test` and the other commands that build turns the
progress lines and the errors into one JSON event per line on stderr — `compiling`, `diagnostic` (each of kqc's,
warnings included, and a manifest error with its position), `artifact`, `finished` —
for editors; a program's output stays on stdout.

**`koloq search [<pattern>]`** lists the packages of the package index (`--index`, else
`KOLOQ_INDEX_URL`, else the official index) whose name contains the pattern, with their latest version.
**`koloq info <name>[@<requirement>]`** lists a package's published versions; with a
requirement, it also fetches the highest version satisfying it and shows what it
declares — description, targets, features, dependencies. Neither needs a project; both
take `--json`.

**`koloq metadata [--profile <name> | --release] [--target-dir <dir>]`** describes the project as JSON, for editors and scripts: its
packages (directories, sources, targets, the artifact paths of the selected profile,
dependencies, features, and the library directories `kqc` is given for its sources and
for its test programs), the profiles, the target directory, the state of the lock (as
`lock --check` says it) and the locked packages (with their sources in the store). The
language server reads its imports from the same directories (appendix H.2). It writes nothing in the project and
fetches nothing from the network (like `lock --check`, it may fill the store from the
local clones of `~/.koloq/git`).

**`koloq gc [--dry-run]`** removes from the store what no known project's lock uses any
more: sources, compiled dependencies (and a dependency's builds against dependencies no lock
has any more, or by a toolchain or standard library no project uses any more), built
packages (`.kqp`), and the git and index clones they came from, plus the API views
koloq-lsp keeps as a cache. "Known" means a project in which koloq wrote a lock on this
machine. With `--dry-run`, it only reports what it would remove.

**`koloq clean`** deletes what koloq generated: the target directory and `.koloq/`
(never the sources, `koloq.lock`, `vendor/` or the store). `--profile <name>` /
`--release`, `--doc` and `--meta` narrow it to `target/<profile>/`, `target/doc/`,
`.koloq/`; `-p <member>` to one member's files in the shared target (its artifacts,
objects, resources, descriptors, tests, data, fingerprint, and its `artifacts.toml`
entries). `--dry-run` lists what would go, with sizes. It refuses the project itself and
a redirected target directory a build did not tag (`CACHEDIR.TAG`). The programs' data
(`data/`) goes only after a confirmation — asked on a terminal, `--data` otherwise.

**`koloq skills install|check|list|uninstall`** makes the skills the toolchain ships for coding
agents (`$KOLOQ_STD_DOC/skills/`: `koloq-project`, `koloq-syntax`, `koloq-pitfalls`...) visible to
them: a link per skill in `~/.claude/skills/` (Claude Code) and `~/.agents/skills/` (the
Agent Skills format), or with `--project` in the project's, with a `CLAUDE.md`, an
`AGENTS.md` and a `.mcp.json` declaring `koloq-mcp` when they do not exist (appendix K).
`--target claude|agents` narrows it to one; where a link cannot be made (Windows without the
right to), or with `--copy`, the skills are copied. `check` says what no longer matches the
toolchain (`env doctor` too); `uninstall` takes away only what `install` made. The command calls no
model: it places files.

### Releasing

**`koloq release <patch|minor|major|X.Y.Z>`** cuts a version in git. It refuses
unless the working tree is clean (the tag must name exactly what was tested), the
tag is free, the version doesn't go down and `koloq.lock` is up to date; then it runs
the tests, sets `[package].version` (only that line of `koloq.toml` changes), re-locks,
commits `release <name> <version>` and creates an annotated tag. If a step fails
before the commit, the files are restored. Releasing the version the manifest
already declares (a first release) only tags.

| Option | Role |
|---|---|
| `--push` | Push the commit and the tag to `origin`. Without it, nothing leaves your machine. |
| `--publish` | With `--push`: also publish the tag to the index ([G.9](#g9-publishing-to-a-package-index)), from `origin`'s URL or `--repo <url>`. |
| `--pack` | Also make the version's `.kqp`; with `--publish`, upload it and add it to the index entry. |
| `--against <version>` | With `--publish`: the published version the contract of an actor interface is compared with ([G.9](#g9-publishing-to-a-package-index)). |
| `--upload <target>` | Where `--pack --publish` sends the archive: `github:<owner>/<repo>` (the default when `origin` is on GitHub), `github:<owner>/<repo>@<tag>` for another release, or `oci://<registry>/<repository>` ([G.9](#publishing-to-an-oci-registry)). |
| `--repo <url>` | With `--publish`: the repository URL written in the index (default: `origin`'s). |
| `--dry-run` | Run the checks and show the version and tag, without changing anything. |
| `--no-test` / `--allow-no-tests` | Skip the tests / release a package that has none. |

The tag is `v<version>` at the repository's root and `<dir>/v<version>` for a package
in a sub-directory. In a workspace, release one member at a time: `-p <member>`, or
run it inside the member (`core/v0.2.0`); the workspace's lock is updated and
committed with it.

**`koloq pack`** makes the [built package](#built-packages-kqp) of the package,
`target/pack/<name>-<version>.kqp` (`-d <dir>` elsewhere), in `release` unless
`--profile` or `--debug` says otherwise; `--with-sources` adds the sources. A package that
builds a library cannot be packed with a `path` dependency, a `.kqp` dependency named by
a file, or a global library: whoever uses it could not resolve them. `--json` reports the archive as an `artifact` event.

`--runtime <SHA256SUMS>` names, in a program's archive, the Koloq Runtime it runs on: the
`SHA256SUMS` file of the release that publishes the Runtime gives the archive of each
target and its SHA-256, which the `.kqp` records in `runtime-ref.toml`, under its
signature. They are fetched from the release `b<N>` of `koloq-lang/koloq` unless
`--runtime-source` names another place (`github:<owner>/<repo>@<tag>`, an `https://`
URL, or a `file://` mirror); a toolchain between two published builds has no release and
must name one. `kqapp install` then installs that Runtime beside the program, shared by
every application built for it; `kqapp rollback` goes back to the version an update
replaced, and `kqapp gc` removes the Runtimes no application uses.

```bash
$ koloq pack --sign ~/.koloq/zlog.key --runtime SHA256SUMS
```

`--sign <key>` signs it (`koloq key new <file>` makes a key, `koloq key info <file>`
prints its public key, `--pem` as a PEM block; [Built packages](#built-packages-kqp), *Trust*). **`koloq
verify-build <file.kqp> [--signer <key>] [--source <dir>]`** checks an archive: its files,
its signature, and that its sources give the same `lib/` and `bin/`; `kqapp verify`
checks it without rebuilding.

`release --pack` packs the tagged version too; with `--publish`, koloq uploads the
archive and adds it to the index entry ([G.9](#g9-publishing-to-a-package-index)).
`--upload <target>` says where; a repository on GitHub needs nothing.

**`koloq openrpc [-o <file>]`** writes the OpenRPC 1.3.2 document of the package's actor
interfaces, from its schema files (`schemas = true`): one method per message, named
`<interface>#<message>` -- a caller puts the URL of an actor in place of the interface --,
with its parameters, its result (none for a message sent without waiting), and its
`@effect` marks as `x-koloq-read-only`, `x-koloq-destructive` and `x-koloq-may-repeat`.
It goes to `target/<profile>/openrpc.json` by default; signals are not in it.

**`koloq publish`**: see [G.9](#g9-publishing-to-a-package-index).
There is no `koloq audit` in v1.0 ([G.11](#g11-limitations)).

### Running and installing built packages

Those commands are kqapp's ([J.7](appendix-j-kqapp.md#j7-command-reference)). koloq keeps:

| Command | Role |
|---|---|
| `koloq verify-build <file.kqp> [--source <dir>]` | Rebuild a `.kqp` from its sources and compare `lib/` and `bin/` byte for byte, without running its build steps (a package with steps needs `--run-steps`, on a machine you trust); `--timeout`, `--heap-size` limit the rebuild. |
| `koloq index check [<dir>] [--base <commit>] [--remote] [--verify-build]` | Check an index, a pull request to it (each new version built, without its build steps, within `--timeout` and `--heap-size`), or every URL it names. `--work <dir> --fetch-only`, then `--work <dir> --offline`, split the check in two: fetch what it needs, then build with the network cut. |

---

## G.7 Environment variables

| Variable | Role |
|---|---|
| `KOLOQ_HOME` | The store (default `~/.koloq`). `--home` overrides it. |
| `KOLOQ_BUILD_CACHE` | Where compiled dependencies go (default `$KOLOQ_HOME/build`). Lets a CI cache downloaded sources and drop compiled ones, or the reverse. |
| `KOLOQ_TARGET_DIR` | The target directory, over `[build].target-dir`, under `--target-dir`. A relative value is taken from the project root. |
| `KOLOQ_INDEX_URL` | The package index, instead of the official one. `--index` overrides it. |
| `KOLOQ_STD_LIB` | The installed standard library, set by the toolchain environment. koloq adds it to every compilation, and its content is part of what a compiled package is keyed on: reinstalling a different standard library recompiles what was built against the old one. A library put there by hand, without the standard library's identity, is a global library. |
| `GH_TOKEN`, `GITHUB_TOKEN` | The GitHub token for uploading a `.kqp` (and downloading one from a private repository); without them, `gh auth token`. Never printed. |
| `KOLOQ_LIB_DIR` | The global library directories (`:`-separated). koloq gives them to the compiler only for a root or a member that declares `[resolution] allow_global_libs = true`, after the standard library; never for a dependency. |
| `KOLOQ_HTTP_TIMEOUT`, `KOLOQ_MAX_DOWNLOAD` | The download time limits (30 s to connect and 60 s without a byte by default; the variable, in seconds, sets both) and size limit (default `1G`). Downloads use HTTPS only, try an index's mirrors in turn, and retry a network error twice. Shared with kqapp. |
| `KOLOQ_MAX_UNPACKED` | The most a `.kqp` or a source mirror may unpack to (default `4G`): an archive is unpacked by pieces and stops, with an error naming it, past this size. |
| `HTTPS_PROXY`, `HTTP_PROXY`, `NO_PROXY` | The proxy for downloads and GitHub's API (an `http://` proxy); the loopback is reached directly. `git` reads them too, for its clones. |
| `KOLOQ_SSH_TIMEOUT` | The time limit to connect for an `ssh://` download, in seconds. |
| `KOLOQ_COMPILE_MODE` | `in-process` (default) or `subprocess`: whether the compiler runs inside koloq or as `kqc`. `--compile-mode` overrides it. |
| `KOLOQ_KQC_HEAP_SIZE` | The compiler's heap when it runs as a process; `index check` and `verify-build` set it from `--heap-size` (default `2G`). |
| `KOLOQ_STD_BIN` | Where `koloq doc` looks for `koloq-doc` first (then `PATH`, where `kqc`, `kqa`, `kql`, `kqvm` and `git` are found). |
| `KOLOQ_STD_DOC` | The toolchain's documentation: its `skills/` directory is what `koloq skills` installs and checks. |

Set for the program by `koloq run` and `koloq test`:

| Variable | Role |
|---|---|
| `KOLOQ_RESOURCE_PATH` | `target/<profile>/resources` first: where the `resources` module finds the packages' resources. |
| `KOLOQ_DATA_HOME` | Where the `appdata` module puts the program's data, configuration, state and cache: `target/<profile>/data` for `run` (unless set already, or `--user-data`), a new temporary directory per test program for `test`. |

Set for a [tool](#tools-programs-a-project-runs), by a build step or `koloq exec`:
`KOLOQ_ROOT` (the project root), `KOLOQ_PACKAGE` and `KOLOQ_PACKAGE_DIR` (the package
whose tool it is), `KOLOQ_RESOURCE_PATH` (the tool's own resources first); for an
`after` step, also `KOLOQ_OUT_DIR` (`target/<profile>/`), `KOLOQ_PROFILE` and
`KOLOQ_ARTIFACT_KQX`, `KOLOQ_ARTIFACT_KQS`, `KOLOQ_ARTIFACT_KQD` (the artifacts built).

Read by the VM, never set by koloq — they belong to the deployment (`kqdeploy`):
`KOLOQ_RUNTIME_DIR`, the descriptors that replace the packaged ones in
`runtime/`, and `KOLOQ_RUNTIME_CONFIG`, the `runtime.toml` to use instead of the
application's, in `runtime/` ([chapter 44](44-supervision-pools.md#runtimetoml)).

`KOLOQ_CACHE_DIR` is `kqc`'s own object cache; koloq does not use it.

---

## G.8 CI recipes

### The standard pipeline

```bash
koloq fetch --locked          # network allowed: download, verify against the lock
koloq build --locked --offline
koloq test --locked --offline
```

Each step fails if `koloq.lock` is not committed and up to date. Building and testing
offline proves the build depends on nothing but what the lock names. To cache between
runs, keep `$KOLOQ_HOME/store` and `$KOLOQ_HOME/git`; `build/` (or
`$KOLOQ_BUILD_CACHE`) only saves compile time.

### Air-gapped builds

On a machine with network access, after a build:

```bash
koloq vendor --locked
git add vendor koloq.lock
```

On the machine without network, with an empty store:

```bash
koloq build --locked --offline
```

### Running what CI built

`target/<profile>/` holds everything needed to run; archive it as is. Its
`artifacts.toml` lists each artifact with its role and SHA-256.

---

## G.9 Publishing to a package index

A registry dependency (`greetings = "0.1"`) is resolved through a **package
index**: a git repository holding one `<name>.toml` file per package, each listing the
published versions (each file at a path made
from its name, as crates.io does — `zl/og/zlog.toml`, `3/a/abc.toml` — and a `names`
file listing every package: [How an index is laid out](#how-an-index-is-laid-out)):

```toml
[[versions]]
version  = "0.1.0"
source   = "git+https://github.com/you/greetings?tag=v0.1.0"
resolved = "e6dae83f…"
checksum = "kqsum2:15beed3d…"
```

The index records where each version is, its commit and its content checksum; the
first download of a version is verified against the index, every later one against
your lock.

`koloq release minor --push --publish --index <url>` releases and publishes in one
step. To publish a version you have already tagged, from the package's directory:

```bash
koloq publish --repo https://github.com/you/greetings --tag v0.1.0 \
              --index https://github.com/your-org/koloq-index
```

`publish` downloads the tag the way a consumer would, checks the package name and
that the tag matches the manifest's version, refuses a version already published
(an entry never changes once published), and prepares a commit adding the entry,
in a clone of the index left in `.koloq/publish/` (or `-d <dir>`), **without
pushing**. Review it, then push it, or run `publish` again with `--push`. Nothing
is visible to anyone, you included, before the push. For a package in a monorepo,
add `--subdir libs/greetings`.

The index commit is by `--author "Name <address>"` when given (`publish` and `release`),
else by `GIT_AUTHOR_NAME` and `GIT_AUTHOR_EMAIL` when set; otherwise git's configured
identity applies, and `publish` names it in a warning.

**The contract of an actor interface.** A package that exports an `actor interface` is
called by message, often by code built against an older version. Before it adds a version,
`publish` (and `release --publish`) compares the messages and signals of its interfaces,
with their signatures, with those of the version published before: one gone or changed
needs a major version, one added a minor version, and the refusal names it
(`shop_api 1.3.0: the contract changed since 1.2.0 (shop_api.Cart.total is gone): publish
2.0.0 or later`). When the version published before no longer builds with your toolchain,
`--against <version>` (on `publish` and `release --publish`) names another published version
to compare with; the comparison still takes place. `koloq contract check [--against
<version>]` runs the same comparison
without publishing, for a CI gate: it says the lowest next version, and fails when the
manifest's version does not reach it.

**The new fields of an actor class.** A package with an `actor class` saves states that its
next version takes up. Against the same published version, `publish` and `contract check`
refuse a field added to an exported class that nothing gives a value -- no initializer, not
`static` nor `transient`, not assigned by the class's `onUpgrade`: `shop 1.1.0:
shop.Cart.note is new since 1.0.0 and has no initializer: give it one, or assign it in
onUpgrade`. Only the classes the package exports are compared; a field added to a class it
keeps to itself is for its own upgrade tests to cover.

A consumer reads the official index by default, or points at another with `--index` or
`KOLOQ_INDEX_URL`, and writes the
requirement as a bare version: `"0.1"` means "at least 0.1.0, below 1.0.0" (see
[MVS](#choosing-versions-minimal-version-selection)).

### How an index is laid out

An index is partitioned by the packages' names: each package's file is at a path
**computed from its name alone**, so any tool finds `hello` without a listing — `kqapp`
asks for `<base>he/ll/hello.toml` directly over HTTPS, nothing is searched. The rule is
crates.io's, applied to the name in lower case:

| Name | Its file | |
|---|---|---|
| one character, `a` | `1/a.toml` | the length, then the name |
| two, `ab` | `2/ab.toml` | |
| three, `abc` | `3/a/abc.toml` | the length, the first character |
| four or more, `hello` | `he/ll/hello.toml` | characters 1–2, then 3–4 |

Why: an index of thousands of packages in one directory is slow to browse on GitHub and
heavy for git and file systems; two levels of two letters keep every directory small
while staying readable (from the name, you know where its file is — a hash would spread
the files as well, but nobody could find one by hand). The short names have their own
directories because they have no four letters to split. Other ecosystems chose
otherwise (Homebrew and Debian by the first letter alone, git by a hash's first two
characters); what matters is that the rule is fixed, part of the format (koloq spec 5.4
rule 8), and applied identically by every tool.

At the root stay `index.toml` (the index's name and rules) and **`names`**: every
package, one a line, sorted — the listing a partitioned index otherwise lacks.
`koloq publish` writes the file at its path and adds the name; `koloq index check`
refuses a file elsewhere, or a `names` that does not list exactly the packages. An index
whose files are not at these paths is rewritten once:

```bash
koloq index layout ./my-index     # moves each file to its path, writes names, commits
git -C ./my-index push
```

### Publishing a built package

A version may list built packages beside its sources:

```toml
[[versions.kqp]]
urls     = ["https://github.com/you/greetings/releases/download/v0.1.0/greetings-0.1.0.kqp"]
checksum = "sha256:…"
profile  = "release"
abi      = "koloq-1.0.0-beta.1"
```

(`urls` lists the original, then its mirrors; an entry with a single `url` is read
as well.)

`koloq release minor --push --publish --pack` does it all: tag, pack, push, publish the
sources, then **upload the archive itself** and add it to the entry. On GitHub the archive
becomes an asset of the tag's release, created if needed; koloq takes the token from
`GH_TOKEN`, `GITHUB_TOKEN` or `gh auth token` (log in once with `gh auth login`), and never
prints it. It never replaces an asset with other bytes. For an archive made earlier:

```bash
koloq publish --kqp target/pack/greetings-0.1.0.kqp          # uploads to origin's GitHub
koloq publish --kqp greetings-0.1.0.kqp --url https://dl.example.com/greetings-0.1.0.kqp
```

Either way koloq downloads the URL and compares the bytes before writing the entry, and
refuses an archive built from other sources than the version's. A version may gain a
`.kqp` later for another profile; one already listed is never changed. For a newer
toolchain's ABI, publish a new version: the ABI is a dependency of a version.
A consumer needs nothing more: a fitting `.kqp` is taken, otherwise the sources are
compiled. Fetching from a private repository uses the same token.

### Publishing to an OCI registry

A team that already runs a registry for its images may keep its `.kqp` there: the index
still lists the versions, and their `urls` name the registry.

```bash
# A registry on this machine, to try it (Docker's reference registry):
docker run -d -p 5000:5000 --name registry registry:2

koloq pack --release
koloq publish --kqp target/pack/greetings-0.1.0.kqp --upload oci://localhost:5000/you/greetings --push
#   pushed greetings-0.1.0.kqp to oci://localhost:5000/you/greetings:0.1.0
```

The tag is the version (`+` written `_`); under it, an OCI index lists one manifest per
build, annotated with its ABI identity and profile, so a debug build pushed later joins
the same tag. A build already there with other bytes is refused, never replaced. The
entry's `urls` names `oci://localhost:5000/you/greetings:0.1.0`, and the index's checksum
picks the build. For a real registry, log in once (`docker login ghcr.io`, or an
`[auth."ghcr.io"]` entry with `username` and `token-env`): koloq reads Docker's
credentials and its helpers, and never prints them. The signature stays in the `.kqp`:
the registry is only where it is kept.

**Without a network**, `koloq pack --oci-layout dist/oci` also adds the archive to an OCI
layout on disk, tagged `greetings-0.1.0`; copy the directory, then
`oci-layout:dist/oci:greetings-0.1.0` names it, for koloq and kqapp alike.

### Several indexes, and a private one

A project may use the official index and its company's at once. **Each dependency comes
from one index, the one it names**, never from whichever has the highest version: a
public `acme-auth 99.0` must not replace your private `acme-auth` (*dependency
confusion*).

**A private index, step by step:**

1. Make a git repository anywhere, with an `index.toml` at its root:

   ```toml
   format = 1
   name   = "acme"
   require-signature = true      # publish refuses an unsigned .kqp
   ```

2. Name it in the project, and take packages from it by name:

   ```toml
   [indexes]
   acme = "https://git.acme.com/platform/koloq-index.git"

   [dependencies]
   acme-db = { version = "2.0", index = "acme" }
   ```

3. Tell your machine whom to trust there, and how to download its archives, in
   `~/.koloq/config.toml` — never with the token itself:

   ```toml
   [index.acme]
   require-signature = true
   signers = ["ed25519:3f9c…"]          # your company's keys

   [auth."artifacts.acme.com"]
   token-env = "ACME_TOKEN"             # or token-command = [...], or netrc = true
   ```

   **Your machine enforces the signature**, from this file: an index cannot loosen it.
   The index itself is cloned by git, with git's own credentials (an SSH key). Its
   archives may be `ssh://` URLs too: they are copied with `sftp`, with your SSH keys.
4. Publish: `koloq publish --repo <url> --tag v2.0.0 --index acme --push` (or
   `koloq release patch --push --publish --index acme`).

For kqapp, which reads an index's files without git, keep a checkout of it on a machine
you reach over SSH and give it as `[index.acme] ssh = "ssh://…/"` (appendix J, J.6).

A package of the official index may depend on the official index only.

### The official index: publishing by pull request

> The official index is `https://index.koloq.org/` (`koloq-lang/index`). A **staging index**,
> `https://index-staging.koloq.org/` (`koloq-lang/index-staging`), works the same way
> and may be reset at any time.

The official index is a git repository of the `koloq` organisation, with no server
behind it. You cannot push to it: `koloq publish --pull-request` forks it with your GitHub
account, commits your entry on a branch and opens the pull request. Its checks
(`koloq index check`) then verify that only your package's file changed, by additions;
that the tag points at the recorded commit with the recorded `kqsum2`, and builds; that
every `.kqp` rebuilds identically from those public sources and is signed by one of your
package's keys; and that your dependencies are on the official index. When they pass and
you own the package, it is merged; a new name, or a change of owners or keys, is read by
a person first.

Only public sources are accepted there; a package without them belongs to a private
index. Once merged, the index's automation copies your archive and your sources to its
mirror, and checks every week that the originals are still there: a version stays
available even if its repository disappears. A broken version is never removed —
`yanked = true` hides it from new resolutions, and a lock that names it still builds,
with a warning. Only a person of the organisation removes a version, for a legal reason
or malicious code; report one privately (the repository's *Security* tab), never in a
public issue.

Every version published there declares its licence (`license = "MIT"` in `[package]`, an
SPDX expression): `publish` and `index check` refuse one without.

The tools know the official index by its two addresses: `https://github.com/koloq-lang/index.git`
to publish, `https://index.koloq.org/` to read (kqapp reads it over HTTPS). The second
is a domain of the project's in front of GitHub Pages, so the index can move to another
host without changing the tools. To try your package on the staging index:

```toml
# ~/.koloq/config.toml
[index.staging]
url  = "https://github.com/koloq-lang/index-staging.git"
http = "https://index-staging.koloq.org/"
require-signature = true
```

```bash
koloq publish --pull-request --index https://github.com/koloq-lang/index-staging.git --repo https://github.com/you/zlog --tag v1.4.0
kqapp install zlog --index staging
```

### Source mirrors

A version of an index may name a copy of its sources, `mirror = "<url>"`. When its git
repository cannot be reached — deleted, the tag removed, the host down — koloq takes the
mirror instead, checks that its files have the version's `kqsum2` (the same checksum the
lock records), and says so:

```
warning: zlog 1.4.0: https://github.com/jdoe/zlog cannot be fetched: taken from its mirror
```

Nothing else changes: same lock, same build. A mirror with other files is refused; a tag
moved to another commit is still an error (it is reported, never followed); `--offline`
never downloads. A `git` dependency written in your `koloq.toml` has no mirror: only a
version from an index does.

The official index fills `mirror` itself. For a private index, make the archive and add
it by hand:

```bash
koloq index mirror-archive zlog 1.4.0 --index acme -o zlog-1.4.0-src.tar.gz
#   sha256:9b1e…  (the archive)
#   kqsum2:51c0…  (its files: the version's checksum)
```

then host the file and add `mirror = "https://…/zlog-1.4.0-src.tar.gz"` to that
version in `zlog.toml`. `koloq index check --remote` downloads every mirror and compares
its files with the version's checksum.

---

## G.10 Troubleshooting

**`koloq: error: koloq.toml:6:24: dependency 'log': 'tag' is only valid with a git source`**
An error in a manifest gives the line and the column of the key it is about (here the
`tag` of `log`); a missing key, the header of its table; a TOML syntax error, the place
the reader stopped at (`koloq.toml:4:11: invalid TOML: …`). Editors and terminals open
the file there.

**`'geometry' is a global library (…): declare it in [dependencies], or set [resolution] allow_global_libs = true`**
The program imports a library that is neither a dependency nor part of the standard
library: one of `KOLOQ_LIB_DIR`, or one put in the standard library's directory. Make it
a package and declare it, or allow global libraries
([Global libraries](#global-libraries-what-a-project-takes-from-the-machine)).

**`the standard library in … is not marked: rebuild it (build/build.sh all)`**
The standard library was built by a toolchain older than its identity `std`. Rebuild
the toolchain; a standard library of another version than the toolchain says the same.

**`resolution would change koloq.lock, but --locked was given`**
The manifest asks for something the lock doesn't say (a dependency added, a tag
changed), or there is no lock. Run `koloq lock` and commit `koloq.lock`.

**`checksum mismatch: locked kqsum2:…, computed kqsum2:…`**
The content of a package is not what was locked: its tag was moved, or the store
entry was altered. If the new content is legitimate, `koloq update <name>` re-locks
it; otherwise, find out who moved the tag.

**`tag 'v1.1.0' declares version 1.1.0, but its koloq.toml declares version = "1.0.0"`**
The package was tagged without bumping `[package].version`. Fix the package: bump
the version, commit, and tag again, or let `koloq release` do all three.

**`release: the working tree has uncommitted changes`**
Commit or stash them: a release tags exactly what was tested.

**`release: tag v1.2.0 already exists`**
That version is released. Release the next one (`koloq release patch`).

**`conflicting major versions required: 1.4.0 and 2.0.0`**
Two packages of your graph need different major versions of the same package. Align
them: update the one on the old major, or pin an older version of the one that
moved.

**`required from two different sources`**
Two dependents name different repositories (or a repository and a path) for the
same package. Make them agree.

**`no src/ directory in …`**
The package keeps its sources at its root. Move them into `src/`, or add `[build]` with `source-dir = "."`.

**`lockfile schema version 1 was written by an older koloq`**
Run `koloq lock` once and commit the rewritten `koloq.lock` (new checksum format).

**`registry dependency … needs an index to resolve against`**
Pass `--index <url>` or set `KOLOQ_INDEX_URL`. A registry dependency already in the
lock doesn't need the index.

**`no test program under …/tests`**
`koloq test` found nothing to run. Add tests, or pass `--allow-no-tests`.

**`tests/cases.toml:3:1: [[case]] #1: no test program 'ghost' (tests/ghost.kq)`**
A case names a program that is not under `tests/` (or is under `references/`,
`fixtures/`, a helper package). `'<name>' is the name of a test program`: two tests
would have that name — give the case another `id`. `'kqc_flags' does not apply in a
package`: the profile chooses the compiler's options; use `[profile.<name>]`.

**`test parse ... FAILED (output differs)`**
The output is not the reference's: the lines that differ follow (`line 0: expected=…
got=…`, the first line being 0). When the new output is the right one, `koloq test
--bless parse` rewrites `tests/references/parse.ref`; read the diff before committing
it. `FAILED (timeout 60 s)`: the program did not end in time — a `timeout` in its case,
or `--timeout`, when it is slow by design.

**`has tests but builds no library for them to import`**
Add `"kqs"` to `[package].targets`.

**`[patch] provides version 2.0.0, which doesn't satisfy … requirement '1'`**
The patched package's major version differs from what a dependent requires. Patch
with a compatible version.

**`native library 'x' (required by y) is not installed or not on the library path`**
A package declares in `[native]` a library the system's library search doesn't find.
Install it (with its development package if `pkg-config` should see its version).

**`unknown feature 'x'`**
`--features` (or a dependency's `features = [...]`) names a feature the package's
`[features]` table doesn't declare.

**`the toolchain on PATH does not satisfy this project's requirement`**
The `kqc`/`kqvm` on `PATH` is outside `[toolchain].required`; the message shows both
versions. `koloq env` shows which binaries were found.

**Something else?** `koloq env doctor` lists what it finds wrong; `-v` shows the
compiler's own output.

**`notes 1.0.0: needs DATABASE_URL (sqlite: …): set it, or --env DATABASE_URL=…`**
A package of the program's graph declares a variable it
requires. Set it in your environment, or pass `--env` (not for a secret with `install`).

**`zlog@1.4: no version with a .kqp for koloq-1.0.0-beta.2 (1.4.0 is for koloq-1.0.0-beta.1)`**
Your runtime has a newer ABI than every built version.
Wait for the author's next version, or build it from its sources and run it with
`koloq run` in that project.

**`acme-db 2.0.0: signed by ed25519:77aa…, which index acme does not trust`**
Your `~/.koloq/config.toml` lists other keys for that
index. If your company changed its key, add the new one there.

**`…: 401 (no credentials for artifacts.acme.com: see [auth] in ~/.koloq/config.toml)`**
The host wants a token; say where yours is
(`token-env`, `token-command` or `netrc`).

---

## G.11 Limitations

- **Features select optional dependencies only.** There is no conditional
  compilation keyed on a feature inside a package.
- **One major version per package** in a dependency graph, by design (see
  [MVS](#choosing-versions-minimal-version-selection)).
- **No `koloq audit`** (checking the lock against security advisories): there is no
  advisory database to check against.
- **One executable per package** (`<name>.kqx`).
- **No one-off tool run in a project**: `koloq exec` runs declared tools only, by design:
  what a project runs is in its lock. To run a built program once, outside any lock,
  `kqapp run` ([Appendix J](appendix-j-kqapp.md)).

---

## See also

- [§3 Compilation](03-compilation.md): `kqc` itself.
- [§45 Modules & Imports](45-modules-imports.md): `import`, module structure.
- [§95 `test`](95-test.md): assertions, suites and the test runner used by test programs.
- [Appendix F — koloq-doc](appendix-f-koloq-doc.md): doc-comments, embedded by koloq in what it builds.
