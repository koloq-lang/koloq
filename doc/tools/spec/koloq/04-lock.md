# 4. The lock, `koloq.lock`

**Status: written.**

`koloq.lock` records the graph a resolution chose (chapter 3): for each package, its
version, its source, its commit and its checksum. Committed with the project, it makes
every build, on every machine, use exactly those packages.

Tests named `T/…` are the programs of `tests/pkg/programs/` (`T/cli` is
`tests/pkg/programs/cli.kq`); tests named `NT/…` in `toolchain/tests/pkg/`.

## 4.1 Format

```toml
# AUTO-GENERATED — do not edit by hand.
version = 2

[[package]]
name = "zlog"
version = "1.4.0"
source = "git+https://h/o/zlog?tag=v1.4.0&subdir=libs/zlog"
resolved = "0123456789abcdef0123456789abcdef01234567"
checksum = "kqsum2:ab…"
dependencies = [
    "core 0.3.1",
]

[[package]]
name = "json"
version = "1.1.0"
tool = "kqgen"
source = "git+https://h/o/json?tag=v1.1.0"
resolved = "89abcdef0123456789abcdef0123456789abcdef"
checksum = "kqsum2:5e…"
dependencies = []

[[tool]]
name = "kqgen"
version = "1.2.0"
source = "git+https://h/o/kqgen?tag=v1.2.0"
resolved = "fedcba9876543210fedcba9876543210fedcba98"
checksum = "kqsum2:c4…"
dependencies = [
    "json 1.1.0",
]
used_by = ["app"]

[[global]]
name = "geometry"
location = "KOLOQ_LIB_DIR"
checksum = "sha256:9c…"
used_by = ["app"]
```

1. The file begins with the line `# AUTO-GENERATED — do not edit by hand.`, then
   `version = 2` (the schema), then one `[[package]]` table per package of the graph,
   the root excepted; workspace members are included. A graph without packages is written
   `package = []`.
2. Packages are sorted by name, then by version text. Each table has, in this order:
   - `name`;
   - `version`: the version chosen (a tag's, a pseudo-version, or a path package's own);
   - `source`: `path+<dir>` (relative to the project root, with `/`),
     `git+<url>?tag|rev|branch=<value>[&subdir=<dir>]`, or `kqp+<url or file>` for a
     dependency named by `kqp` (2.4). A package from the index is recorded with the git
     source of its index entry, even when a build takes a `.kqp` of it (9.5 rule 2):
     which one depends on the toolchain, not on the graph. A `path` of a git package (5.3
     rule 5) is recorded as a git source, `git+<url>?rev=<commit>[&subdir=<dir>]&by=path`,
     with its manifest's version, its dependent's commit as `resolved` and the checksum of
     its own directory: it is held to it as any git package (4.5 rule 1);
   - `resolved`: the full commit, for a path the same directory as `source`, for an
     `kqp` the same as `checksum`;
   - `checksum`: `kqsum2:<64 hex>` (5.1), for a `kqp` `sha256:<64 hex>` of the archive;
   - `dependencies`: its direct dependencies, `"<name> <version>"`, sorted by name;
   - `signer`, only for a package whose built package is signed (9.7 rule 4): the key the
     lock trusts for it, `ed25519:<hex>`;
   - `index`, only for a package from an index (5.4): the URL of that index. A package
     whose index URL is no longer the one the manifest gives (2.16) is resolved again; a
     lock without it stands for the default index.
3. **The tools** (2.14, 3.8). After the project's packages, the packages of each tool's
   graph, the tool itself excepted: `[[package]]` tables with, after `version`, the key
   `tool`, the tool's name; grouped by tool, in name order, each group sorted as rule 2.
   A package in several graphs has one table in each. A tool named by `kqp` has no graph
   (9.5 rule 4): no `[[package]]` table, and `dependencies = []`. Then one `[[tool]]` table per
   tool, sorted by name, with `name`, `version`, `source`, `resolved`, `checksum`,
   `dependencies` (its direct dependencies, as rule 2) and `used_by`: the packages that
   declare it, sorted, a virtual workspace root written `(workspace)`. None when there
   is none (no `tool = []`).
4. Then one `[[global]]` table per **global library** a package of the project imports
   (2.8), sorted by name; none when there is none (no `global = []`). Each has, in this
   order: `name` (the library's, without extension); `location`, where it was found,
   `KOLOQ_LIB_DIR` or `KOLOQ_STD_LIB` (never a path: it differs between machines);
   `checksum`, `sha256:<64 hex>` of the file; `used_by`, the packages of the project
   that import it, sorted.
5. The text is canonical: the same graph always gives the same bytes.

*(tested by `NT/lock_test.kq`)*

## 4.2 Reading

1. The file must be TOML with an integer `version`. Version 2 is read; a higher one is an
   error asking for a newer toolchain. Version 1 (an older `koloq`) is re-resolved from
   the manifest by `lock`, `update`, `add` and `remove`, which print a note; every other
   command that reads the lock refuses it (`build`, `run`, `profile`, `test`, `pack`,
   `exec`, `release`, `fetch`, `tree`, `why`, `doc`, `vendor`, `env`), except `env doctor`,
   which reports it as a problem, and `metadata`, which reads it as no lock.
2. Each `[[package]]` must have the string fields `name`, `version`, `source`, `resolved`,
   `checksum`, a valid version, and `dependencies` as a list of strings (absent means
   `[]`). Other keys are ignored.
3. A `[[package]]` may have `tool`, a string naming a `[[tool]]` of the file. Each
   `[[tool]]` must have the fields of a `[[package]]` (rule 2) and `used_by` as a list of
   strings. The schema stays 2: an older `koloq` would read
   the packages marked `tool` as the project's, but the tools appear with this version
   of `koloq`, so no older lock holds them.
4. Each `[[global]]` must have the string fields `name`, `location` (`KOLOQ_LIB_DIR` or
   `KOLOQ_STD_LIB`) and `checksum`, and `used_by` as a list of strings. The schema stays
   2: an older `koloq` ignores these tables.
5. **`[[policy]]`**: the policies the build applies (2.17), after the `[[package]]` and
   `[[tool]]` tables, sorted by name, each with the strings `name`, `source` and `checksum`:
   `source` is `std:<name>` (shipped with the standard library), `config:<path>` (the
   machine's, as `config.toml` writes it) or `package:<path>` (the package's, relative to
   the lock's directory); `checksum` is the `sha256:` of the file as read. `build` refuses a
   lock whose policies differ (2.17 rule 5); `lock` and `update` write them as they are;
   `--locked` compares them too; a command that does not gather them (`add`...) keeps them.
   Without a policy there is no `[[policy]]`. The schema stays 2.

## 4.3 Writing

| Command | Lock |
|---|---|
| `build`, `run`, `profile`, `test`, `pack`, `exec`, `release` | written after resolving against it, unless `--locked` |
| `lock` | resolved against the existing lock and written |
| `update [names…]` | resolved without the lock (or without the entries named) and written |
| `add`, `remove` | written with the edited manifest, only if resolution succeeds |
| `fetch`, `tree`, `why`, `vendor`, `doc`, `env` | read, never written |

1. The lock is written atomically: a temporary file in its directory, then renamed over
   it. Each write records the project in the store's refs (6.18).
2. Resolving **against** the lock keeps what it records whenever the manifest still
   allows it: a locked version stays chosen while it satisfies the requirement. Only
   `update` moves a dependency to a newer version on its own.
3. **The lock always includes the test dependencies** of the project (of the root and of
   every workspace member), whichever command writes it: every command resolves with
   them, so that `koloq test` is as reproducible as `koloq build`. They are fetched and
   locked, not compiled, by `build` and `run`. **The tools
   too** (3.8), with their graphs: they are compiled only when a build step or `exec`
   runs them (6.11, 6.24).
4. **The global libraries** (2.8) are found when the lock is resolved, not when the
   packages are compiled: the imports of the root's and the members' sources are read,
   and each global library they name is recorded with its current checksum. A command
   that writes the lock and finds a global library changed, or gone, since the lock
   says so: `warning: global library geometry changed since koloq.lock`.

## 4.4 `--locked`

With `--locked`, the command resolves against the lock and fails, writing nothing, if the
canonical text of the result differs from the lock's — or if there is no lock:

```
resolution would change koloq.lock, but --locked was given — run `koloq lock` (or `koloq update`) and commit the result
```

The lock differs when a dependency or a tool was added, removed or given another source, when a
locked version no longer satisfies a requirement, when the content of a path
dependency changed (its checksum is recomputed on every resolution), or when a global
library (2.8) is imported, no longer imported, changed or missing. Comments and
formatting are not compared.

*(tested by `T/reproducibility`, `NT/lock_integrity_test.kq`)*

## 4.5 What the lock guarantees

1. A package the lock records is fetched from its recorded source and checked against its
   recorded checksum (5.2): a moved tag, or a modified index entry, is an error, not a
   silent change.
2. A path package is not held to its checksum: it is code under development; `--locked`
   reports its changes.
3. A package recorded at a `branch` is fetched **at the commit `resolved` records**, not at
   the branch's current head: a locked branch is fixed like a commit. Only `koloq update`
   moves it. *(tested by `T/reproducibility`,
   `test_a_locked_branch_is_fetched_at_its_locked_commit_on_a_new_machine`)*
4. A global library (2.8) is **not** fetched: it is the machine's. The lock only records
   which one the project used, so that another machine where it differs, or is missing,
   is told (4.3 rule 4), and `--locked` fails there.
