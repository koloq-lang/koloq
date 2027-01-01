# 2. The manifest, `koloq.toml`

**Status: written.**

Every package has a `koloq.toml` at its root, written in TOML and encoded in UTF-8. It
describes the package and what it depends on. `koloq` rewrites it only for `add`,
`remove` (6.3, 6.4) and `release` (6.15).

Tests named `T/…` are the programs of `tests/pkg/programs/` (`T/cli` is
`tests/pkg/programs/cli.kq`); tests named `NT/…` in `toolchain/tests/pkg/`.

## 2.1 Kinds of manifest

1. A manifest with a `[package]` table describes a **package**. One without `[package]`
   but with a `[workspace]` table describes a **virtual workspace** (2.11). Any other
   file is an error (`missing [package] table`).
2. The tables are checked in this order, and the first error is reported: `[package]`,
   `[dependencies]`, `[test-dependencies]`, `[tool-dependencies]`, `[toolchain]`,
   `[resolution]`, `[features]`, `[profile]`, `[build]` (then its steps, `before` and
   `after`), `[compile]`, `[link]`, `[patch]`, `[native]`, `[assets]`, `[resources]`,
   `[runtime]`, `[env]`, `[indexes]`, `[policy]`, `[workspace]`, `[application]`. An unknown top-level table is
   ignored, except `[assets]`, which is refused (`[resources]` holds a package's non-code
   files).
3. An unknown key is refused in `[build]` (its steps included), `[compile]`, `[link]`,
   `[resources]`, `[runtime]`, `[native]` (in an entry's table), an `[env.<NAME>]` table
   and a dependency or tool table; it is ignored in `[package]`, `[toolchain]`,
   `[resolution]` and `[profile.<name>]` (where `assets` alone is refused).

*(tested by `NT/manifest_test.kq`)*

## 2.2 `[package]`

| Key | Type | Default | Rule |
|---|---|---|---|
| `name` | string | required | `[a-z0-9][a-z0-9_-]*`, ASCII |
| `version` | string | required | a SemVer version (3.1) |
| `edition` | integer, or a string of ASCII digits | `1` | reserved: no effect in v1 |
| `language` | `"kq"` or `"kqa"` | `"kq"` | the language of the sources; the earlier names `"nx"` and `"nxa"` are refused with the one to write (`[package].language = "nxa" is no longer accepted: write "kqa"`) |
| `targets` | list of `"kqx"`, `"kqs"`, `"kqd"` | `["kqx"]` | what the package builds: a program, a static library, a dynamic library |
| `description`, `license` | string | — | |
| `authors` | list of strings | `[]` | |
| `embed_docs` | boolean | `true` | embeds the documentation in the libraries built |
| `schemas` | boolean | `false` | `build` and `pack` write the schema files of the package's actor interfaces (9.13); it embeds the documentation whatever `embed_docs` says. |
| `heap-size`, `stack-size` | size such as `"64M"` | — | the memory of the program; only with `"kqx"` in `targets` |

A package that builds both a library and a program (`targets = ["kqs", "kqx"]`) keeps
the program in `src/main.kq` and the library in the rest of `src/` (6.11).

## 2.3 `[build]`

| Key | Default | Rule |
|---|---|---|
| `source-dir` | `"src"` | a relative path inside the package |
| `tests-dir` | `"tests"` | a relative path inside the package |
| `target-dir` | `"target"` | any path, relative to the package root (7.2) |
| `asm-dir` | `"asm"` | a relative path inside the package: its `.kqa` files are assembled and linked into the package (a *mixed* package, 6.11); without the directory, nothing |
| `before`, `after` | none | the **build steps**, arrays of tables `[[build.before]]`, `[[build.after]]`: tools run before and after the package is compiled (2.14) |

A value of the first four is a non-empty string; another key is an error. A declared `source-dir` that does
not exist is an error at build time; an undeclared `src/` that does not exist too, with a
hint to declare `source-dir = "."`.

## 2.4 `[dependencies]` and `[test-dependencies]`

1. Each entry names a package and gives **exactly one source**:
   - `name = "1.2"` or `{ version = "1.2" }`: a version from the package index (5.4), with
     the requirement of 3.2; `{ version = "1.2", index = "<name>" }` takes it from the
     index of that name (2.16, 5.6), and from it only;
   - `{ git = "<url>", tag | rev | branch = "<value>" [, subdir = "<dir>"] }`: a git
     repository, at a tag, a commit or a branch — exactly one of the three; `subdir`
     names the package's directory in a repository holding several (5.3);
   - `{ path = "<dir>" }`: a directory, relative to the package that declares it; in a
     package taken by git, a directory of its repository at its commit (5.3 rule 5);
   - `{ kqp = "<url> | <file>", checksum = "sha256:<hex>" }`: a built package (9.5
     rule 1), by an `https://` or `ssh://` URL (5.7 rule 10) or a file relative to the package
     that declares it;
     `checksum` is required with a URL; `signer = "ed25519:<hex>"` requires its signature
     (9.7 rule 4). Its version is the archive's. `mirrors = ["<url>", …]` lists other
     `https://` or `ssh://` URLs of the same archive, tried in order after `kqp` (5.7 rule 7) *(`T/source_mirror`)*:
     `kqp` stays the source's identity (the lock, the messages, `tree`); adding or
     removing a mirror changes no resolution.
2. Also: `optional = true` (the dependency is used only when a feature enables it, 3.5),
   `features = ["a", …]` (features of the dependency to enable), and
   `link = "static" | "dynamic"`: how it is linked — `static` its `.kqs`, `dynamic` its
   `.kqd`, deployed beside the program (6.11). Without `link`, its `.kqs` when it builds
   one, else its `.kqd` (as before). A dependency that does not build the kind asked is
   an error at build time.
3. `tag`, `rev`, `branch` and `subdir` are refused with a `path`, a `version` or a `kqp`;
   `checksum` is refused without a `kqp`; `mirrors` is refused without a `kqp` that is
   a URL, and must be a list of strings; `index` is refused without a `version`; a `git`
   dependency without exactly one of `tag`, `rev`, `branch` is refused. Both when the
   manifest is read, before any resolution.

4. **`[test-dependencies]`** are the dependencies only the test programs import (`tests/`,
   6.13): the package's own code (`src/`) never sees them, and a package depending on it
   does not inherit them. They are resolved and locked by every command, those of the
   root and of every workspace member (4.3.3), and compiled only by `koloq test`, only
   those of the package being tested (3.3). `koloq add --test` declares one. When a build
   fails because kqc finds no library for an `import` of the package's own code, and that
   library is a test dependency of a package of the project (and not one of its
   `[dependencies]`), koloq adds, after the error, `hint: '<name>' is a test dependency of
   <package>: only its tests can import it — move it to [dependencies] to import it from
   src/`.
5. **`[dev-dependencies]`**, their former name, is refused with the new one:
   `<file>:<line>:<column>: [dev-dependencies] is now [test-dependencies] (the dependencies
   only the tests import): rename the table`.

```toml
[dependencies]
hash = "1.2"
log  = { git = "https://github.com/x/log", tag = "v1.4.0" }
foo  = { git = "git@github.com:x/mono.git", subdir = "libs/foo", tag = "libs/foo/v1.0.0" }
core = { path = "../core", features = ["fast"] }
```

## 2.5 `[features]`

`name = ["entry", …]`. An entry is another feature of the package, or `dep:<name>`, which
enables the optional dependency `<name>`. The feature `default`, if declared, is always
enabled: no option turns it off (3.5). Features select optional dependencies only; they do not compile
code conditionally.

## 2.6 `[profile.<name>]`

Each declared profile gives both `optimization_level` (0 to 3) and `debug_data`
(boolean). Undeclared, `debug` is `(0, true)` and `release` is `(3, false)`; any other
undeclared profile is an error. A level outside 0 to 3 is refused when the manifest is
read.

```toml
[profile.release]          # overrides the built-in release
optimization_level = 2
debug_data = true

[profile.fast]             # selected by --profile fast
optimization_level = 3
debug_data = false
```

The keys belong to a profile only: written in `[package]`, `optimization_level` is an
unknown key there, ignored (2.1). In a workspace the root's profiles apply to every
member (2.11); a member's own `[profile]` is not used, and a build warns
`workspace member '<name>' declares [profile]/[toolchain]: ignored — the workspace root's
apply to every member`.

## 2.7 `[toolchain]`

`required`: a version range (3.1) the toolchain must satisfy (the second word of `kqc
--version`, the full SemVer: `kqc 1.0.0-alpha.1+b1.dev (build 1, dev) (native)`); a
pre-release toolchain is compared by precedence (3.1, rule 3); `build`,
`run`, `test` fail otherwise, with an error that names `[toolchain].required`, the range
and the toolchain found; `env` reports `MISMATCH`. `channel`: reserved, no effect.

## 2.8 `[resolution]`

`allow_global_libs` (boolean, default `false`): whether the package may import a **global
library**, one that is neither its own, nor a declared dependency's, nor the standard
library's.

1. **What an import names.** `import a.b` (and `#require(library="a.kqs")`) names the
   library `a`, as `kqc` finds it: the file `a.kqs` or `a.kqd` of a library directory
   (guide 3.5). For a package, the library `a` is, in this order:
   - **its own**: a directory `a/` of its sources (compiled from source), or its own
     library part (`a` is the package's name, 6.11);
   - **a dependency's**: `a` is a declared dependency, or a package of their closure
     (6.11), test dependencies included for its test programs;
   - **standard**: `KOLOQ_STD_LIB` holds `a` with the package identity of the standard
     library, or of a toolchain library (rule 2);
   - **global**: a directory of `KOLOQ_LIB_DIR` (`:`-separated) holds `a`, or
     `KOLOQ_STD_LIB` holds it without the standard library's identity (a library put
     there by hand);
   - otherwise nothing: `kqc` reports the missing library.
2. **The standard library** is what the toolchain installs in `KOLOQ_STD_LIB`
   (`build/build_stdlib.sh`): each of its libraries carries the package identity
   name `std` and, as version, the toolchain's (`kqc --version`'s second word, its build
   metadata ignored). A library named `std` with another version is an error:
   `io.kqs in <KOLOQ_STD_LIB> is the standard library <v>, the toolchain is <w>: rebuild
   it (build/build.sh all)`; so is a `root.kqs` without that identity (a standard
   library built before the marking): `the standard library in <KOLOQ_STD_LIB> is not
   marked: rebuild it (build/build.sh all)`. These two errors are the build's and
   `env doctor`'s (6.11, 6.19); the commands that only describe the project (`lock`,
   `tree`, `metadata`...) take every library of an unmarked `KOLOQ_STD_LIB` as standard.
   The **toolchain libraries** count as standard too: the toolchain's own packages that
   it installs in `KOLOQ_STD_LIB` with their package identity -- today `kqtc` (the
   compiler as a library, `build/build_kqtc.sh`, identity `kqtc`). Their
   identity carries no version: only their name is checked.
3. **`false`**: importing a global library is an error, at the `import` (1.5), before
   `kqc` runs:
   `koloq: error: <dir>/src/main.kq:4:8: 'geometry' is a global library (<dir>/geometry.kqs, not
   part of the standard library): declare it in [dependencies], or set
   [resolution] allow_global_libs = true`.
4. **`true`**: the global libraries are given to `kqc` after the standard library, so
   that neither a dependency nor the standard library can be replaced by one: the `-l`
   directories are the package's own and its dependencies' (6.11), then
   `KOLOQ_STD_LIB`, then those of `KOLOQ_LIB_DIR`. A global library named like a
   dependency or a standard library is then never used: a warning says so
   (`warning: global library <dir>/io.kqs is hidden by the standard library`). One named
   like a directory of the package's sources is an error, since `kqc` would take it
   instead of the sources (`'util' is both a module of the package (src/util) and a
   global library (<dir>/util.kqs)`). Each build that uses one warns:
   `warning: <package> uses global libraries (geometry): its build depends on this
   machine`.
5. **Only the root package and the workspace members** may use global libraries: they
   build in the target directory. A dependency is built in the store (5.2), which must
   not depend on the machine: its own `allow_global_libs` is ignored, with a warning
   (`dependency '<name>' declares [resolution] allow_global_libs: ignored -- only the
   root package and the workspace members may use global libraries`), and importing a
   global library is an error for it, whatever the root declares.
6. **What records them.** The global libraries the packages of the project import are
   recorded in `koloq.lock` with their checksum (4.1), and in the fingerprint of the
   package that imports them (6.11): a global library that changes rebuilds it, and fails
   `--locked`. `tree` and `why` show them (6.8, 6.9), `env` and `env doctor` check them
   (6.19), `metadata` describes them (6.21); `publish` refuses a package that imports one
   (6.16), `vendor` does not copy them (6.17).

## 2.9 `[patch]`

`name = { git = … }` or `{ path = … }` replaces the source of the package `name`
everywhere in the graph (3.6). `version`, `features` and `optional` are refused. Only the
root's `[patch]` (in a workspace, the workspace root's) applies.

## 2.10 `[native]`, `[resources]` and `[runtime]`

1. `[native]`: the C libraries the package uses through `lang.ffi` (language
   specification, chapter 13). `lib = ">=1.2"` or `lib = { version = ">=1.2" }` requires a
   version range; `lib = {}` requires presence only. `system` names, for each package
   manager, the system package that brings the library: `sqlite3 = { version = ">=3.40",
   system = { apt = "libsqlite3-0", dnf = "sqlite-libs", brew = "sqlite", winget = "…" } }`;
   the managers are `apt`, `dnf`, `brew` and `winget`, each name one word (another manager:
   `[native].z.system: unknown manager pacman (one of apt, brew, dnf, winget)`). `kqapp`
   gives, or runs, the command that installs a missing library with them (`kqapp` 3.8).
   Another key in the table is an error. `build` warns, `env doctor` fails, when one is
   missing (6.11, 6.19).
2. `[resources]`: the files the program reads at run time. `dir` (default `"resources"`,
   inside the package; `""` for none), `include` (default `["**"]`) and `exclude`
   (default `[]`), with gitignore-style patterns. Without the table, a `resources/`
   directory is taken whole if it exists. They are deployed under
   `<target>/resources/<package>/` (6.11).
3. `[runtime]`: the actor runtime's files of the package -- its `.actor` descriptors and, for a
   program, its `runtime.toml` (runtime-config). `dir` (default `"runtime"`, inside the
   package; `""` for none) is their directory, flat. A declared `dir` that does not exist is an
   error at build time. They are deployed under `<target>/runtime/<package>/`, where the VM
   reads them (6.11).
4. `resources/` and `runtime/` are the **default** names of these two directories, as `src/`,
   `tests/`, `asm/` and `target/` are of `[build]`'s: a package whose own directory of that name
   is something else names another one, or `""`.

## 2.11 `[workspace]`

1. `members`: a list of glob patterns naming directories, each holding a package. A
   pattern that matches no directory, a member without `koloq.toml`, and two members (or
   a member and the root) with one name are errors.
2. A **virtual workspace** may declare only `[workspace]`, `[toolchain]`, `[profile]`,
   `[resolution]`, `[patch]`, `[build].target-dir`, `[indexes]` (2.16), `[policy]` (2.17), `[application]` (rule 4) and `[tool-dependencies]` — tools
   for `koloq exec` run at the root (6.24), which the members do not inherit; not
   `[[build.before]]` nor `[[build.after]]`: a virtual root builds nothing (2.14).
. `[application]`, at the root of a workspace only: the application its members make
   (Actor Mesh annex A.1 § 3.11). `name`, required: one segment of a published name, a
   lowercase ASCII letter then lowercase letters, digits, `_` and `-`
   (`[application].name is one segment of a published name: …, got "Forge.x"`); another
   key is refused (`unknown key `title` in [application]; allowed: name`). The table in a
   package that is not the root of a workspace is an error: in an Actor Mesh package (one
   that declares `[mesh]`), the schema of the mesh refuses it before the build, with its
   code (`error[KAM-E101]: koloq.toml:12: [application] is not allowed in a package that is
   not the root of a workspace`, a `diagnostic` event whose `code` is `KAM-E101` with
   `--json`); elsewhere koloq does, when it reads the manifest: `[application] is not allowed
   in a package that is not the root of a workspace`.

*(tested by `T/workspace_completion`, `NT/workspace_test.kq`)*

## 2.12 How `koloq` writes a manifest

`add`, `remove` and `release` edit the file in place and keep everything else as it was
(6.3, 6.4, 6.15).

## 2.13 `[compile]` and `[link]`

What the package asks of the compiler and of the linker — the same on every machine.
Paths, the package's identity and the machine's options (`-j`, `-v`, caches) stay
`koloq`'s (2.1).

| Table | Key | Values | Effect |
|---|---|---|---|
| `[compile]` | `warn-doc` | `"off"` (default), `"basic"`, `"strict"` | `kqc --warn-doc`: the documentation comments checked against the code (documentation comments specification 6.2) |
| `[link]` | `entry` | a function name, default `"main"` | the program's entry (`-e`); with a `kqx` target |
| `[link]` | `binding` | `"lazy"` (default), `"now"` | an `.kqd`'s symbols resolved when used, or all at load (`--lazy`, `--bind-now`); with a `kqd` target |
| `[link]` | `init`, `fini` | a function name | what an `.kqd` runs when loaded, when unloaded (`--init`, `--fini`); with a `kqd` target |

1. A key of `[link]` without the target it concerns is an error.
2. `[profile.<name>]` may give `warn-doc` too: it overrides `[compile]`'s for that
   profile (`[profile.release] warn-doc = "strict"`).
3. In a workspace, each member's `[compile]` and `[link]` are its own; the root's
   profiles apply to every member (2.11), their `warn-doc` included.
4. `[link]` reaches what links the package, with the same options: `kqc` for a
   `language = "kq"` package (its program, `--kqx`, takes `-e`; its `.kqd`, `--kqd`, the
   others), `kql` for a `language = "kqa"` one. `kqc` takes a function as the source
   names it (`on_load`); without `init`, an `.kqd` keeps the module's initializer.
5. A mixed package (`asm-dir`, 6.11) building a `kqd` cannot give `init` or `fini` yet:
   its `.kqd` is linked again by `kql`, which takes the linked symbol, not the source's
   name. That is an error of the build, `[link] init / fini of a mixed kq + kqa
   package's kqd are not supported yet`; `binding` and `entry` are.
6. Another key, or a value outside these, is an error.

```toml
[compile]
warn-doc = "basic"

[link]                     # a package building an .kqd
binding = "now"
init = "on_load"

[profile.release]
optimization_level = 3
debug_data = false
warn-doc = "strict"
```

## 2.14 `[tool-dependencies]` and the build steps

A **tool** is a program published as a package — a generator, a linter, a packer — that
the package runs while it is developed or built, without linking it.

```toml
[tool-dependencies]
kqgen  = { git = "https://github.com/acme/kqgen", tag = "v1.2.0" }
kqpack = "0.3"
lint   = { path = "../tools/lint", features = ["strict"] }

[[build.before]]
tool = "kqgen"
args = ["--schema", "api.json", "-o", "src/api"]
inputs = ["api.json"]
outputs = ["src/api"]

[[build.after]]
tool = "kqpack"
args = ["--in", "assets", "-o", "resources/assets.pak"]
inputs = ["assets"]
outputs = ["resources/assets.pak"]
```

1. **`[tool-dependencies]`.** Each entry names a tool package with exactly one source, in
   the forms of `[dependencies]` (2.4 rules 1 and 3): a version from the index, `git`
   with `tag`, `rev` or `branch` (and `subdir`), `path`, or `kqp` — a built package,
   whose program runs as it is, with no graph to resolve (9.5 rule 4). `features` selects features
   of the tool; `optional` and `link` are refused (a tool is neither optional nor
   linked). The package the entry names must declare that name and build a program
   (`"kqx"` in its `targets`): `tool 'kqgen' (<source>) builds no program: its targets
   must include "kqx"`. A name may be both a dependency and a tool of a package: the two
   are resolved apart (3.8).
2. **Who declares them.** The root package and the workspace members, for their own
   steps and for `koloq exec` (6.24); a virtual workspace root, for `koloq exec` run at
   the root only (2.11). **A dependency's tools and steps are ignored**: a package built
   in the store compiles the sources of its repository and runs nothing (rule 6).
3. **The steps.** `[[build.before]]` and `[[build.after]]` are arrays of tables, run in
   the order written. Each step has:

   | Key | Type | Rule |
   |---|---|---|
   | `tool` | string | required: a tool of the same package's `[tool-dependencies]` |
   | `args` | list of strings | the tool's arguments; default `[]` |
   | `inputs` | list of strings | the files and directories the step reads, relative to the package, inside it; default `[]` |
   | `outputs` | list of strings | what the step writes: for `before`, relative to the package and inside it, **required** (at least one); for `after`, relative to the profile's directory of the target (`<target>/<profile>/`, 7.2) and inside it, default `[]` |

   A path is written with `/`, is not absolute, and has no `..` component. Another key,
   an unknown tool, or a `before` step without `outputs` is an error when the manifest
   is read.
4. **`before`** runs before the package's imports are read and before it is compiled
   (6.11): what it writes may be sources (`src/api`), which the build then compiles as
   any other. **`after`** runs once the package's artifacts are built: it makes what the
   program needs at run time, in the target (`resources/assets.pak` lands in
   `<target>/<profile>/resources/`, the directory `run` gives the program, 6.12).
5. **Only declared tools run**, never a shell command: what a build runs is named in the
   manifest and fixed by the lock (4.1).
6. **Generated sources are committed.** Since a dependency runs no step, a package whose
   `before` steps write sources must commit them for its dependents: `publish` refuses a
   package whose `outputs` are missing at its tag (6.16), and building a dependency fails
   when one is missing from its sources (6.11).

## 2.15 `[env.<NAME>]`: the environment a package reads

*(implemented for `koloq run` and `pack`: `T/env_decl`)*

A package declares the environment variables its code reads. The declarations of a
program's whole graph go into its built package (9.3), and the launching point — `koloq`,
not `kqvm` — applies their defaults and checks them before the program runs (6.12.1;
`kqapp` 3.4).

```toml
[env.DATABASE_URL]
description = "The database to connect to, as a URL"
required    = true
secret      = true

[env.ZLOG_LEVEL]
description = "The log level: debug, info, warn, error"
type        = "string"
default     = "info"
```

1. **The name** is that of a portable variable, `[A-Z_][A-Z0-9_]*`. Names beginning with
   `KOLOQ_` are the VM's, the runtime's and `koloq`'s, and are refused:
   `[env.KOLOQ_HOME]: KOLOQ_ variables are the toolchain's`.
2. **The keys:**

   | Key | Type | Default | Rule |
   |---|---|---|---|
   | `description` | string | required | what the variable is for, one sentence |
   | `type` | `"string"`, `"int"`, `"bool"`, `"float"`, `"path"`, `"url"` | `"string"` | how a value is checked (`kqapp` 3.4) |
   | `required` | boolean | `false` | the program cannot run without it |
   | `secret` | boolean | `false` | its value is never shown nor written (`kqapp` 3.5) |
   | `default` | string | — | the value given when the variable is not set; refused with `required = true` or `secret = true`; checked against `type` |

   Another key is an error. A default is a string, as every value of the environment is:
   `default = "8080"`, not `8080`.
3. **A library declares what it reads**; every program that depends on it inherits the
   declaration. The code reads the variable without repeating its default
   (`env.require`, `env.get`): the declaration is the default's only source.
4. A package that declares no variable has none to check; a variable it reads without
   declaring it is still readable (`kqapp` 3.9).

## 2.16 `[indexes]`: the package indexes a project uses

*(`T/multi_index`)*

```toml
[indexes]
acme = "https://git.acme.com/platform/koloq-index.git"

[dependencies]
json    = "1.1"                                 # the default index
acme-db = { version = "2.0", index = "acme" }   # this index, and it only
```

1. Each key names an index; its value is the URL of the index's git repository (5.4).
   The name follows the rule of a package name (2.2). `koloq` is the default index's name
   (5.6) and is refused here.
2. `[indexes]` is read from the project's root manifest (a workspace's root); a member's
   is an error (`workspace member '<member's directory>': [indexes] belongs to the workspace
   root`). A dependency's `[indexes]` is
   ignored: its dependencies on an index name it in their own entries, which the
   resolution reads through the dependency's manifest, and an index a dependency names
   must be declared by the root as well (`acme-db depends on 'auth' from index 'acme',
   which the project does not declare in [indexes]`).
3. An `index = "<name>"` that `[indexes]` does not declare is an error: `app depends on
   'auth' from index 'acme', which the project does not declare in [indexes]`.
4. How to reach an index and whom to trust there — credentials, required signatures, the
   accepted keys — belong to the machine, not to the project: `~/.koloq/config.toml`
   (7.4).

## 2.17 `[policy]`: the compilation policies a package is built under

*(`T/policies`)*

```toml
[policy]
files    = ["policies/team.policy.toml"]   # relative to the package
profiles = ["playground"]                  # policies shipped with the standard library
```

A policy is a `<name>.policy.toml` file (the language guide's appendix I); `kqc` reads it and
refuses what it refuses (`KQC-E376`). `koloq` names the policies of each build:

1. **The layers.** A package's build applies, all together, the profiles (`[policy].profiles`,
   `$KOLOQ_STD_LIB/policy/<name>.policy.toml`; the profile `mesh` when the manifest has a
   `[mesh]` table, which `koloq` reads only for its presence), the machine's
   (`~/.koloq/config.toml`, `[policy].files`, 7.4 rule 4) and the package's
   (`[policy].files`). Every compilation of the build -- the package's and each of its
   dependencies' -- is checked against them; a dependency's own `[policy]` is ignored, as its
   `[profile]` is.
2. **The keys.** Both are lists, empty by default. A file is a relative path inside the package
   ending in `.policy.toml`; a profile follows the rule of a package name (2.2). An unknown
   key is an error: `koloq.toml:12: unknown key 'file' in [policy] (files, profiles)`.
3. **One name, one policy.** Two policies of one `name` are an error naming both sources:
   `two policies are named acme: config:~/.koloq/acme.policy.toml and package:p/acme.policy.toml`.
4. **`KOLOQ_POLICY` is not passed on**: `warning: KOLOQ_POLICY is ignored by koloq: name the
   policy in [policy] of koloq.toml or of ~/.koloq/config.toml`. The lock could not name it.
5. **What is applied is locked** (4.2 rule 5): the build refuses a lock whose policies differ,
   as a stale lock: `the policy acme changed since koloq.lock (sha256:… locked, sha256:… now):
   run koloq lock`; so does a policy no longer applied, or a new one. The policies enter each
   build's fingerprint, and the store keeps a dependency built under a set of policies apart
   (`<profile>+policy-<12 hex digits>`): it is built once per set.
6. **Dependencies without sources.** Under a policy with rules on the
   code (its `[code]`), every dependency is compiled from its sources -- a built package of
   the index is not taken -- and one without sources, a `.kqp` named by `kqp =` (9.5 rule 1)
   or a global library (2.8), is refused:
   `zlog 1.4.0 has no sources (kqp = "…"), and the policy acme has rules on the code: depend
   on its sources, or trust it in [[packages.binary]] of acme`. Each policy with rules on the
   code must trust it in its `[[packages.binary]]`: `name`, and optionally `version` (a
   requirement, 2.4), `checksum` (the `sha256:` of the `.kqp` or of the global library) and
   `about`. A version or a checksum that does not match is refused (`zlog 2.0.0 is not a
   version acme trusts (1.4)`, `zlog 1.4.0: sha256:… is not the binary acme trusts
   (sha256:…)`); so is another key (`acme.policy.toml:14: unknown key 'sum' in
   [[packages.binary]] (name, version, checksum, about)`). On a trusted binary, `kqc` still
   checks the imports and what its compatibility section says it uses.
7. **A workspace.** Each member is built under the machine's policies, the workspace root's
   `[policy]` and its own; a dependency the members share is built once per set of policies
   of the members that need it. The workspace's lock records them all, one of each name; a
   `package:` source is relative to the workspace root.
8. **Without a policy** -- no `[policy]` in the manifest or the configuration, no
   `[mesh]` -- nothing changes: nothing is passed to `kqc`, and the lock, `kqp.toml`
   and the store are those of a build without policies, byte for byte.

## 2.18 `[packages]` of a policy: what the graph may hold

*(`T/packages_policy`)*

A policy (2.17) may say, beside the code, which packages the graph of dependencies may hold:

```toml
[packages]
when = "lock"                          # "lock" (default): at each resolution and by policy check
                                       # "check": by policy check only

[packages.licenses]
allow      = ["MIT", "Apache-2.0", "BSD-3-Clause", "ISC", "MPL-2.0"]
unlicensed = "deny"                    # "deny" (default), "warn" or "allow"

[[packages.licenses.exceptions]]
package = "report"
allow   = ["LGPL-2.1-only"]
reason  = "dynamically linked, reviewed by legal"

[packages.sources]
indexes = ["acme"]                     # the only indexes allowed (koloq: the official one)
git     = ["https://git.acme.com/"]    # the only prefixes of a git dependency; []: none
path    = "workspace"                  # "any" (default), "workspace" or "none"

[packages.signers]
acme = ["ed25519:3f9c…"]               # one of these keys signed each built package of acme

[[packages.ban]]
name     = "leftpad"
versions = "<1.4.2"                    # a range (3.2); without it, every version
reason   = "abandoned, flaw SEC-77"
use      = "text"                      # the replacement, shown as help

[packages.duplicates]
effect = "warn"                        # "deny", "warn" (default) or "allow": two versions of one package

[packages.yanked]
effect = "warn"                        # "deny" or "warn" (default)
```

1. **The licenses.** A package's license is its manifest's `license` (2.2), an SPDX
   expression evaluated whole: `OR` is a choice, `AND` requires each part, `WITH` makes a
   license of its own. It must be allowed by `allow`, or by an exception for that package
   (`reason` required). `unlicensed` judges a package without one. An entry of `allow` that
   is not an SPDX expression, or names an identifier the SPDX License List (3.29.0) does not
   have, is an error of the policy: `acme.policy.toml:5: 'Apache2.0' is not on the SPDX
   License List 3.29.0 (a license of your own is LicenseRef-<name>)`. `LicenseRef-…` is
   permitted.
2. **The sources.** An index dependency must come from one of `indexes`; a `git` one start
   with one of `git`; a `path` one be under the project's directory (`workspace`), or not be
   (`none`). A table not written allows everything.
3. **The signers.** A built package (`.kqp`) taken from an index named in `[packages.signers]`
   must be signed by one of its keys; a package compiled from its sources is not concerned.
4. **When.** With `when = "lock"`, every resolution (`lock`, `update`, `add`, a build that
   resolves) judges the graph before writing the lock, and a refusal stops it; `policy check`
   (6.36) judges the lock whatever `when` says. A refusal shows its path in the graph:
   ```
   koloq: error: the policy `acme` refuses gplthing 0.3.0 (license GPL-3.0-only: not allowed)
     app → report 2.1.0 → gplthing 0.3.0
     help: the policy allows MIT, Apache-2.0, BSD-3-Clause, ISC, MPL-2.0
   ```
   The other reasons: `(no license)`, `(banned: <reason>)` with `help: use <use>`, `(index
   community: not allowed; allowed: acme)`, `(git <url>: not allowed)`, `(path ../zlog: not
   allowed)` or `(path ../zlog: outside the workspace)`, `(its .kqp from index acme is not
   signed by a key of the policy)`, `(yanked)`, and `refuses two versions of zlog (1.3.0,
   1.4.2)`. Under `warn` the line starts with `warning:`, and the resolution goes on.
5. **Several policies** all apply: a package must satisfy each policy's `allow`; the bans add
   up; the sources allowed are those every policy allows; each list of signers is required;
   `when = "check"` in one does not remove the judgment another asks at each resolution.
6. **The keys.** Another key of `[packages]` is an error: `acme.policy.toml:14: unknown key
   'licences' in [packages] (when, licenses, sources, signers, ban, duplicates, yanked,
   binary, advisories)`. `[[packages.binary]]` is 2.17 rule 6's; `[packages.advisories]` is
   reserved (OSV advisories, after 1.0): accepted, not read.
7. **Without `[packages]`** in a policy applied, the resolution is today's, a yanked version
   included (a warning, 5.4 rule 3).

## 2.19 Configuration schemas: tables `koloq` checks without knowing them

*(`NT/extschema_test.kq`)*

A **configuration schema** describes tables `koloq` does not know, in a package's manifest, its
actor descriptors and files it names; `koloq` checks them at each build without knowing what
they mean, and the VS Code extension reads the same file to complete and document them.

1. **The file and its place.** `<name>.schema.toml`, in the standard library's `policy/`
   directory, beside the policy that goes with it (`mesh.schema.toml` beside
   `mesh.policy.toml`): shipped, versioned and checked with the standard library. Only
   the standard library ships schemas. Two kinds:
   - a **base schema** has no `[applies]`: `runtime.schema.toml` describes the tables of
     Koloq's actor runtime, those of a descriptor (`[actor]`, `[supervision]`, `[restart]`,
     `[mailbox]`, `[stream]`, which the VM reads; `[lifecycle]`, `[relations]`, which `koloq`
     checks) and those of a program's `runtime.toml`. It applies to every package that has a
     runtime directory (7.3), and to no other. Its version is the toolchain's: the gate
     checks that the VM, the module `runtime` and the schema read the same keys;
   - a schema that **extends** a base (`extends = "runtime"`: `mesh.schema.toml`) adds
     tables to the base's files, keys to the base's tables, and may tighten a key of the base,
     never relax it (rule 2). It applies by its `[applies]`. One level only: a base extends
     nothing, an extension is extended by none.
2. **Its grammar.** TOML: `format = 1`; `name` (the file's name without `.schema.toml`);
   `extends` (the `name` of a base schema); `about`; `[applies]` (absent in a base schema);
   `[[file]]`; `[[table]]` with its `[[table.key]]`.
   - `extends = "<base>"`: a `[[table]]` whose `file` and `path` are a table of the base
     extends that table, and inherits its `about` and `rule`: its keys are added to the base's.
     A `[[table.key]]` named as a key of the base describes it again: it inherits all that it
     does not write, may add `family`, `stronger`, `with`, `without`, `message`, `malformed`, `rule`, and may
     tighten -- `type` and `items` to a subset, `values` to a subset, `min` and `above` higher,
     `max` lower, `required` from `false` to `true`, a `pattern` where the base has none. It
     may not change the key's `default`, `about` or `renamed`, nor relax it. Such a key, and a
     key added to a base's table, may leave out `type` and `about` that the base gives. A
     schema that does not extend the base may not describe a table of the base.
   - `[applies]`: the schema applies when the manifest has one of its `tables`, or the
     package's sources import one of its `modules` (a module or one under it): `mesh.schema.toml`
     applies to a package that declares `[mesh]` or imports the module `kam` (Actor Mesh A.1
     § 1.4, rule 10), a program of the tier 0 publishing its `[[bus.actor]]` included; a
     package with neither keeps its `[[bus.actor]]` a warning (`[bus] has no effect`). A manifest
     that writes only some of its `alone` tables gets those tables checked, and no other.
     `published-as = { table = "bus.actor", class = "class", kind = "kind" }` names
     the manifest's table that publishes a class under a kind, for `for` (rule 8); an array
     table is read element by element. A program built from such a manifest carries its names:
     `koloq build` gives kqc each element as `--bus-actor <name>:<kind>:<class>` (the name
     being the key the table keeps `unique`), and kqc writes them into the program's `bus_data`
     record, each with the actor interfaces its class implements (`doc/format/kqo.md` §5), which
     `lang.vm.bus_names()` reads back. A program and the packages its dependencies reach
     publish a name once: a name two of them publish is refused at the program's build, under
     the code `common` gives, naming both packages, each with its file and line (`` error[KAM-E121]:
     ../kitchen/koloq.toml:10: the name `shop.pool` is published by two packages of the program
     app: app (koloq.toml:17) and kitchen (../kitchen/koloq.toml:10) ``); twice in one manifest
     is the table's `unique`.
     `codes = { unknown-table = "KAM-E001", unknown-key = "KAM-E002", common = "KAM-E121" }`
     gives the codes of the errors no table names: an unknown table, an unknown key, a
     common rule (`unique`). Without `codes`, those errors have none. A schema that gives
     `common` also holds the tables it describes, in the manifest, the descriptors and its
     `[[file]]`s, to the forms of its common rules:
     a table its header declares has two levels at most (`[bus.actor.expose]` is refused), and
     an element of an array table has no sub-table under a header of its own -- what details
     it is written as dotted keys (`expose.jsonrpc = […]`) or an inline value:
     `[bus.actor.expose]: an element of [[bus.actor]] has no sub-table: write expose.<key> = …
     in the element, or an inline value`; an array table is never written as one table
     (`[call]`: `[[call]] is an array table: write each element under its own [[call]]
     header`). A header is told by its line, whatever spaces come before it or comment after
     it. These forms are read on the text, before the tables are judged: a header whose first
     table the schema describes is refused for its form even when no schema describes the
     table it makes, with what to write instead -- an element of the array table it names
     (`[bus.actors.cart]: a header has two levels at most: write it as an element of
     [[bus.actor]] with name = "cart"`), dotted keys of the table of its first two levels, or
     what those two levels are (`[mesh.trust.level]: a header has two levels at most, and
     [mesh.trust] is not a table: trust is a key of [mesh]`; `[log.sink.file]: …, and
     [log.sink] is not a table (neither koloq's nor mesh's)`); `[access.name."kam:cart"]: an
     element of [[access.name]] has no sub-table: …`. The table such a header made, in the
     element it details, and a table on the way to it that holds nothing else are not
     reported again as unknown; the other elements of its array are judged as they are. A
     header whose first table is koloq's own keeps TOML's forms. The findings of a file are
     given in the order of their lines.
     `files = ["<kind>"]`: the presence of that `[[file]]` applies the schema to that file
     alone (a `security.toml` in a package without `[mesh]`); a kind no `[[file]]`
     declares is an error.
   - `[[file]]` (`kind`, `path`, `about`): a file of the package the schema governs whole.
     `manifest` (`koloq.toml`), `descriptor` (each `<runtime dir>/<Class>.actor`) and
     `runtime-config` (the `<runtime dir>/runtime.toml` of a program) are always known.
   - `[[table]]`: `file` (`manifest`, `descriptor`, `runtime-config` or a `[[file]]`'s kind),
     `path` (its segments separated by `.`, a `<name>` segment a name the author chooses,
     typed by `names = { name = "<type>" }`, or `names = { name = { type = "<type>", pattern =
     "<regex>" } }` when the name must also match a pattern, whole), `array` (`[[…]]`),
     `about`, `rule`, `one-of` (groups of keys of which one at most is written), `for` and
     `reference` (rule 8); `with` (conditions, below: the table is allowed only where they
     hold) and `message` (what its error says then, instead of the condition: `[mesh] is not
     allowed in a package that has a program`); `unique = "<key>"` on an array table (two
     elements never share that key's value: `the name `cart` is already declared at line
     9`); `code` (rule 5). A table of `koloq`'s manifest (rule 2 of 2.1: `[env]`, `[native]`)
     may be described only to say where it is allowed: `with`, `message` and `code`, never a
     `[[table.key]]`, its keys staying `koloq`'s. `extends = true` on a table is no longer read: `mesh.schema.toml:537:
     extends = true is no longer read: write extends = "runtime" at the top of the file`.
   - `[[table.key]]`: `name`, (a `<…>` segment typed in the table's `names` stands for every key
     the author writes there: `name = "<attribute>"` checks each attribute's name by its type and
     its value by the key; a key the schema names is checked as itself), `type` (or a list of types), `items` (an array's), `values` (an
     enum's), `pattern` (a string's, whole), `min`, `max` (bounds included), `above` (a bound
     excluded) -- a number, `key:<name>` for another key of the table, or `package-version` for
     a `semver` --; on an array, `min` and `max` bound its length and `pattern` applies to
     each item, and `order = "increasing"` wants each item above the one before; `required`
     (`true`, or conditions: the key is required where they hold), `default` (shown, never applied by `koloq`, but a key not
     written takes it when a `with` condition reads it), `family` (`operation`,
     `guarantee`, `contract`, and in the manifest `identity`), `stronger` (for a guarantee:
     its values from the weakest to the strongest, or `longer`, `shorter`, `add-only`,
     `remove-only`), `with` (conditions: the key has
     no effect, and is refused, where they do not hold), `values-with` (a value allowed only
     where conditions hold: `[{ value = "private", with = { manifest = "mesh" }, code =
     "KAM-E101", message = "…" }]`), `without`, `typed-by`, `about` (required), `message`,
     `malformed` (what a string that does not match `pattern` is called: ``the capability
     `*` is malformed: <its message, else its about>`` instead of `must match '<pattern>'`),
     `rule`, `code` (rule 5; without it, the table's). `renamed = "<new name>"` marks an old name of a key, always refused: such a key
     writes only `name`, `renamed`, `about` and `example` (the value its message cites).
   - **A condition** (`with`, a conditional `required`, `values-with`, `keyed`) is a table or
     a list of tables, all of which must hold: `key = "<key>"`, a key of the table (`../<key>`
     for a key of the table that holds it, `../../<key>` one more up: an element's `expose`
     reads its `kind`), or `manifest = "<table>[.<key>]"`, a table or a key of the manifest
     (`package.targets` not written is `koloq`'s default, a program); then `is` (a value or a
     list of values, one of which it is), `is_not` (likewise, none of which), `has` and
     `has_not` (an array that holds the value, or not), or nothing (it is written); `written
     = false` alone holds where it is not written. A key not written that has a `default`
     reads as its default. The message says what failed: `factory has no effect without kind
     = "on-demand" or "actor-pool"`, `handover is not allowed with [mesh]`, `[mesh] has no
     effect without …`.
   An unknown key, an unknown type, a path that does not read, a table described twice, are
   errors naming the schema and its line: `mesh.schema.toml:41: unknown type
   "duraton"`. So are an extension that does not resolve: `extends names "runtim", which is no
   schema of the standard library (runtime)`; `extends names "x", which has [applies]: only a
   base schema is extended`; `extends names "mesh", which itself extends "runtime": one
   level only`; `limit in [mailbox] relaxes runtime: min 0 is below runtime's 1` (`type
   ["int", "enum"] is wider than "int"`, `"spill" is not among runtime's values ("reject",
   "wait", "drop-oldest")`, `it is required there`); `when_full in [mailbox] changes runtime's
   default ("reject"): an extension keeps the defaults of its base` (its `about`, its
   `renamed`, its `pattern`); `[mailbox] is runtime's: write extends = "runtime" at the top of
   the file to add to it`.
3. **The types**, a closed list: `bool`, `int`, `float`, `fraction` (]0, 1]), `string`,
   `enum`, `duration` (`"15min"`, `"1min 30s"`: the grammar of `time.span`, the one the VM
   reads), `size` (`"64M"`: the grammar of `kqvm --heap-size` -- digits, a decimal point
   allowed, an optional `K`, `M` or `G` in either case, always powers of 1024, an optional
   `B`, more than 0), `rate` (`"20/s"`), `semver`, `name` (a
   published name, `"media.player"`), `key` (`"retry_limit"`), `module`, `class`
   (`"<module>.<Class>"`, or relative to the package's module: `"Basket"`, `"store.Basket"`,
   rule 8), `interface` (`"<module>.<Interface>"`), `member` (`"<module>.<Interface>.<member>"`),
   `function` (`"<module>.<function>"`, relative like a class), `target` (`"kam:<name>"`, `"ext:<name>"`), `published` (`"kam:<name>"` or `"kam:<prefix>.*"`,
   never `ext:`), `array`, `value` (typed by
   `typed-by`).
4. **What a build does.** After the resolution, before compiling, each package of the
   project is checked: in a governed file, with a schema that applies, a table neither
   `koloq` (2.1 rule 2) nor a schema knows is an error, and each described table's keys are
   checked -- unknown, type, values, bounds, `order`, `required`, `with`, `values-with`,
   `without`, `one-of`, `unique`, the table's `with`, the routes (rule 8). A table
   only a schema that does not apply describes is a warning, the table not being read.
   - A package with a runtime directory gets its descriptors checked against the base schema
     and the extensions that apply. Without an extension that applies, a table or a key of a
     descriptor that no schema describes is a **warning** (the VM ignores it); under an
     extension that applies, it is an **error**.
   - The value of a key of the base is judged by the module `runtime`, with the VM's message
     (`[mailbox].limit must be an integer from 1 to 2147483647: limit = 0`), and an old name
     (`renamed`) the same way; `[lifecycle]` and `[relations]` by `koloq` (7.3 rule 5), with
     its messages. A key an extension tightens is also judged by the extension, on a value
     the base accepts: one fault, one message.
   - A package without a runtime directory applies no base schema.
   - A program's `runtime.toml` stays the module `runtime`'s alone, strict, with the VM's
     messages: the base describes it for the editor and for the gate.
5. **The messages** (`koloq: error: <file>:<line>: <detail>`, status 1; `warning:`;
   `error[<code>]:` when the schema gives the error a code: the key's, else its table's,
   else `[applies] codes`). Inside an element of an array table that has `unique`, the
   detail follows the element's name, `[[bus.actor]] name = "cart": <detail>`, and names
   the place from there (`factory`, `message and signal in expose.http`). Under a code, an
   unknown key reads `unknown key `kinds`; allowed: name, class, kind, …`. The messages:
   `unknown key 'delivry' in [messages] (mesh: delivery, dedup_window, …)`;
   `unknown key 'limt' in [mailbox] (runtime: limit, when_full, expired; mesh: monitor, …)` (a
   warning without Actor Mesh, then `(runtime: limit, when_full, expired)`);
   `unknown table [mailbx] (runtime: did you mean [mailbox]?)`, `(not runtime's)`;
   `unknown table [durabilty] (mesh: did you mean [durability]?)`, or `(neither koloq's
   nor mesh's)`; `interval in [durability] is a duration ("15min"), not 15`;
   `"exactly-once" is not allowed for delivery in [messages] ("at-most-once",
   "at-least-once")`; `caller_share in [mailbox] must be in ]0, 1], not 1.5`;
   `the key 'Customer' of [attributes] is not a key ("retry_limit")`; `[[access.interface]]
   target = "cart_api.CartApi.add": target is an interface ("<module>.<Interface>"), not
   "cart_api.CartApi.add"`;
   `unknown table [acess] (not a table of mesh's)` in a `[[file]]`;
   `error[KAM-E102]: koloq.toml:5: [[bus.actor]] name = "cart": needs class (<its about>)`;
   `interval in [durability] has no effect without checkpoint = "interval"`; `keep_images
   and keep_for in [durability] are not written together`; `name must match
   '[a-z][a-z0-9_]*', not "Limit"`; `the elements of buckets must be strictly increasing: 5
   follows 10`; `error[KAM-E121]: koloq.toml:14: the name `cart` is already declared at
   line 9`; `error[KAM-E104]: koloq.toml:14: route GET /one/{key}: {key} is refused: the URL
   of this name carries no actor's key`; `warning: koloq.toml:12: [bus] has no effect: the
   package declares none of [mesh]`; `[[config]] name = "x": default is not allowed with
   required = true` (a condition `is_not` that fails on the value written, or `has no effect
   without <key>` when that key is not written). A key's `message` is added after `: ` to the
   failure of its pattern, of its conditions, of the keys it goes with and to a required key
   that is missing, never to a value of the wrong type or out of range.
6. **What the built package keeps**: `[schemas]` of `kqp.toml` (9.3 rule 4 ter), one key per
   schema applied, its `sha256:`, and the base of an extension applied: `runtime` alone for a
   package with a runtime directory, `runtime` and `mesh` under Actor Mesh. `verify-build` refuses a schema of this toolchain that
   differs: `verify-build: the configuration schema mesh differs (sha256:… recorded,
   sha256:… here)`. The lock does not name schemas: they come with the toolchain.
7. **Without a schema that applies** nor a table one describes, nothing changes: `koloq`
   lists the directory once per build, and the files it writes are today's.
8. **What the code says** (`for`, `reference`): checked after the package is compiled,
   against the metadata of its libraries and of those it links, when a schema that applies
   asks it.
   - `for` (a descriptor's table): the descriptor's class must fit one of `"derives:<class>"`,
     `"not-derives:<class>"`, `"published-as:<kind>"` (by the manifest's `published-as`
     table) or `"any"`: `[placement] in runtime/Cart.actor is for a class deriving from
     mesh.Resident or published as "on-demand" or published as "actor-pool"; cart.Cart
     is published as "single"`.
   - The names of the manifest are relative to the package's module (`"web.Gateway"` is
     `<package>.web.Gateway`), a name the code knows as written staying as it is.
   - `reference = [{ check = "<name>", key = …, kind = …, of = …, signature = …, with = …,
     keyed = …, code = … }]`, made only where its `with` holds:
     `class-in-package` (the class `key` names is the package's, an actor's with `kind =
     "actor"`); `one-name-per-class` (no two tables of the path name one class);
     `member-of-implemented` (the member the key `key` names, or else the table's `<member>`,
     is a message of an interface the descriptor's class implements: `[[message]] name =
     "cart_api.CartApi.ad": cart_api.CartApi.ad is not a message of an interface cart.Cart
     implements`); `member-of-dependency` (of an interface a dependency exports); `function-of-package` (the function `key` names is one the package exports, of the
     `signature` given, `<class>` standing for the table's `class`; the message names the
     package and the signature expected: `[[bus.actor]] name = "pool": factory: make is not a
     function of the package app, expected fn () -> app.Pool`; `… factory: make is a function
     the package app does not export, expected export fn () -> app.Pool`, a function its
     sources declare at their top level without `export`; `… factory: make of the package app
     is fn (string) -> app.Pool, not fn () -> app.Pool`);
     `subset-of` (the array `key` holds only elements of the array `of`);
     `implemented-interface` (each element of the array `key` is an actor interface the
     package or a dependency exports, that the class the key `of` names implements, `../class`
     reading the table that holds this one; with `kind = "member"`, each element is
     `"<module>.<Interface>.<member>"` and the member one of the interface's: `jsonrpc in
     expose: cart.Basket does not implement cart_api.CartApi`); `route` (checked
     before compiling: the route `key` names, `"<METHOD> <path>"`, names no parameter twice;
     `{key}` is in its path where the conditions `keyed` hold and refused elsewhere; its
     `message` or `signal` is a member of an interface an array of the table that holds it
     names: `route GET /y: message other.Api.get is not of an interface the name exposes`).
