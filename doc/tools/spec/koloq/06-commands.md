# 6. Commands

**Status: written.**

Each command is given with its syntax, what it requires, its steps in order, what it
prints and writes, and its errors. Every command also accepts the global options (1.4);
errors print `koloq: error: <message>` and give status 1 unless said otherwise (1.5).

Tests named `T/…` are the programs of `tests/pkg/programs/` (`T/cli` is
`tests/pkg/programs/cli.kq`); tests named `NT/…` in `toolchain/tests/pkg/`.

| Section | Command | Purpose |
|---|---|---|
| 6.1 | `new` | create a package in a new directory |
| 6.2 | `init` | create a package in an existing directory |
| 6.3 | `add` | add a dependency |
| 6.3.1 | `add bus-actor` | publish an actor class on the bus |
| 6.4 | `remove` | remove a dependency |
| 6.5 | `lock` | write the lock |
| 6.6 | `update` | move dependencies to newer versions |
| 6.7 | `fetch` | download the dependencies |
| 6.8 | `tree` | print the dependency tree |
| 6.9 | `why` | print what depends on a package |
| 6.10 | — | the build options |
| 6.11 | `build` | build |
| 6.12 | `run` | build and run the program |
| 6.13 | `test` | build and run the tests |
| 6.14 | `doc` | generate the documentation |
| 6.15 | `release` | make a version |
| 6.16 | `publish` | add a version to a package index |
| 6.17 | `vendor` | copy the dependencies into the project |
| 6.18 | `gc` | clean the store |
| 6.19 | `env`, `env doctor` | describe and check the environment |
| 6.20 | `clean` | remove what koloq generated: the target directory, `.koloq/` |
| 6.21 | `metadata` | describe the project, for editors and scripts |
| 6.22 | `search` | find packages in the index |
| 6.23 | `info` | the versions of a package in the index |
| 6.24 | `exec` | run a tool of the package |
| 6.25 | `pack` | make the built package, a `.kqp` (chapter 9) |
| 6.26 | `verify-build` | check that a `.kqp` comes from its sources: rebuild it and compare |
| 6.27 | `key` | make a signing key |
| 6.28–6.30 | — | installing, uninstalling, updating: `kqapp` (its spec 2.3 to 2.6) |
| 6.31 | `index check` | check an index, or a pull request to one (5.10) |
| 6.32 | `profile` | build and run the program under the profiler |
| 6.33 | `skills` | the toolchain's skills, linked into the directories coding agents read |
| 6.34 | `contract check` | the messages and signals of the package's actor interfaces, compared with a published version |
| 6.35 | `openrpc` | the OpenRPC document of the package's actor interfaces |
| 6.36 | `policy check` | the lock judged by the policies' `[packages]` (2.18) |

## 6.1 `koloq new`

```
koloq new <name> [--language kq|kqa] [--lib] [-C <parent>]
```

Creates the package `<name>` in a new directory `<parent>/<name>` (default parent: the
current directory). It needs no project.

1. The directory must not exist.
2. The name must be a valid package name (2.2). For a `kq` package it names the library's module too (`src/lib.kq`,
   `import <name>`): a lowercase letter or `_` first, then letters, digits and `_`; otherwise
   `koloq: error: 'my-app' names no module, and the library of a kq package is the module of its
   name: use a lowercase letter or _ first, then letters, digits and _ (my_app)`, before anything
   is created. A `kqa` package has no module: its name is checked as a package name only.
3. Writes `koloq.toml`: `name`, `version = "0.1.0"`, `language`, `edition` and
   `[resolution]` with their defaults, and `targets`: `["kqs"]` with `--lib`, `["kqx"]`
   for `kqa`, otherwise `["kqx", "kqs"]` — a program with its library.
4. Writes the sources, each only if absent: for a `kq` application, `src/lib.kq` (the
   module `<name>`), `src/main.kq` (the program, which imports it) and `tests/<name>.kq`
   (a test program); for `--lib`, `src/lib.kq`; for `kqa`, `src/main.kqa` or
   `src/lib.kqa`.
5. Writes `.gitignore` if absent, ignoring `/target/` and `/.koloq/`.
6. Prints `Created application|library '<name>' (<language>) at <dir>`.

**Tested by** `T/cli` (`test_new_*`), `T/layout`, `T/package_shape`, `T/command_fixes` (`test_new_and_init_refuse_a_name_that_names_no_module`).

## 6.2 `koloq init`

```
koloq init [<name>] [--language kq|kqa] [--lib] [-C <dir>]
```

As `new`, in the existing directory `-C` (default: the current one). The name defaults to
the directory's name. Only an existing `koloq.toml` stops it; sources and `.gitignore`
already there are kept. It does not look for an enclosing project: inside one, it
creates a nested package. Prints `Initialized application|library '<name>' (<language>)
in <dir>`.

**Tested by** `T/cli` (`test_init_defaults_name_to_directory_name`),
`T/package_shape` (`test_init_keeps_the_sources_already_there`).

## 6.3 `koloq add`

```
koloq add <name>[@<requirement>] [--version <requirement>]
          [--git <url> (--tag <t> | --rev <c> | --branch <b>) [--subdir <dir>]]
          [--path <dir>] [--kqp <url | file> [--checksum sha256:<hex>] [--mirror <url>]…]
          [--optional] [--test | --tool] [--features <a,b>] [--json]
```

Adds a dependency, or a tool, to the package — in a workspace, to the member chosen as in 1.3 — and
re-locks.

1. The name must not be declared yet, in `[dependencies]` or `[test-dependencies]`; with
   `--tool`, in `[tool-dependencies]` (2.14), and `--optional` is refused. At a virtual
   workspace root without `-p`, only `--tool` is accepted (2.11).
2. Exactly one source: `--git`, `--path`, `--kqp`, or a version (`--version`, else `@`;
   `--version` wins). With `--git`, exactly one of `--tag`, `--rev`, `--branch`; `--subdir`
   only with `--git`; `--checksum` only with `--kqp`; `--mirror` (repeatable) only with an
   `--kqp` URL: written as `mirrors`, in the order given (2.4) *(`T/source_mirror`)*.
   **With `--kqp`** (9.5 rule 1), the archive is downloaded (or read) and checked (9.2
   rule 4) before anything is written; its `kqp.toml` must name the package `<name>`. With
   `--checksum`, the archive's SHA-256 must equal it; without, the one computed is
   written, and printed (`  checksum sha256:<hex> (computed: compare it with the
   publisher's)`). A `@<requirement>` is refused: the archive is its version.
3. Edits `koloq.toml` as text: the entry is added at the end of the table `[dependencies]`
   (`[test-dependencies]` with `--test`, `[tool-dependencies]` with `--tool`), which is created if absent; the rest of the file
   — comments, order, layout, line ends — is kept. The entry is `name = "<req>"` for a
   plain version, otherwise an inline table (`version`, `git`, `tag`, `rev`, `branch`,
   `path`, `kqp`, `checksum`, `mirrors`, `subdir`, then `optional`, then `features`); a file given to
   `--kqp` is written relative to the package, with `/`. A table written inline
   (`dependencies = { … }`) is refused: edit it by hand.
4. Validates the edited manifest, then resolves against the lock (3.3) — fetching the new
   dependency if needed.
5. **Only if resolution succeeds**, writes `koloq.toml` and then `koloq.lock` (4.3).
   Otherwise neither file changes (the store may have received what was fetched).
6. Prints `Added dependency '<name>'` (or `test dependency`, `tool`) and
   `Locked <n> package(s) -> koloq.lock` — or, with `--json`, what changed (6.5,
   *What changed*), `manifest` naming the `koloq.toml` edited.

With the test dependencies always in the lock (4.3), `add --test` resolves and locks the new
one like any other.

**Tested by** `T/cli` (`test_add_*`), `T/manifest_edit`,
`T/reproducibility`, `T/workspace_completion`.

### 6.3.1 `koloq add bus-actor`

```
koloq add bus-actor <Class> --name <name> --kind <kind> [--factory <function>] [--dry-run] [--json]
```

Publishes an actor class of the package on the bus, without an editor: writes its
`[[bus.actor]]` element (2.19, Actor Mesh A.1 §3.2) and, for an anchored "on-demand" or
"actor-pool", its factory. In a workspace, it acts on the member chosen as in 1.3. The form is
told by its second argument: `koloq add bus-actor` alone stays the dependency of that name
(6.3), and `--name`, `--kind`, `--factory` and `--dry-run` are refused there. With a class,
a dependency's options (`--version`, `--git`, `--tag`, `--rev`, `--branch`, `--subdir`,
`--path`, `--kqp`, `--checksum`, `--mirror`, `--features`, `--optional`, `--test`,
`--tool`) are refused: `--<option> is for a dependency, not for `koloq add bus-actor <Class>``.

1. `<Class>` is written as given in `class`, relative to the package's module (`Cart`,
   `store.Basket`); `--name` in `name`; `--kind` in `kind` -- `single`, `group`,
   `on-demand`, `private` or `actor-pool`, judged by the schema, not by the command line. Both
   `--name` and `--kind` are required.
2. A package that declares no `[mesh]` and imports neither the module `kam` nor `mesh` is
   refused: the element would have no effect (`[[bus.actor]] would have no effect: the package
   declares none of [mesh]`). A `[[bus.actor]]` written inline (`bus = { … }`, `[bus] actor = [ … ]`) is
   refused: `[[bus.actor]] is written inline in koloq.toml: edit it there`.
3. The package's code is read from its sources as they are now, without a build, as
   `koloq-lsp` reads it for `koloq/actorClasses` (`koloq-lsp` 1.4), then the libraries it links;
   a source whose imports are not found yet gives nothing (build the dependencies first: the
   refusal then adds `hint: no class of <package> could be read from its sources …`).
4. **The factory**, for "on-demand" and "actor-pool" in a package without `[mesh]`:
   `--factory`, else `make_<name>` (each `.` and `-` of the name a `_`), in the module of the
   class (`store.make_basket` for `store.Basket`). A function of the package of that name is
   taken as it is (one it does not export is refused, as the build refuses it, and not written
   again); otherwise it is written at the end of the file that declares the class,
   and must then be named in the module of the class: `--factory make` for `store.Basket` is
   refused (`the factory make would be written in the module of store.Basket: name it
   store.make, or write it by hand first`). A class is found in a file by its declaration,
   its modifiers before `class` (`export partial actor class Basket`), between any blanks:

   ```
   /# Creates the actor published as `cart` (koloq add bus-actor). @param key Its key. @returns The actor. #/
   export fn make_cart(key : string) -> Cart {
       return spawn<Cart>()
   }
   ```

   `fn () -> <Class>` for "actor-pool". In a package with `[mesh]`, a factory given is written
   and refused by the schema (`factory is not allowed with [mesh]`).
5. The manifest with the element is checked **as `koloq build` checks it** (2.19 rules 4, 5
   and 8), against the code read and the factory to be written: an error the current manifest
   does not have refuses the command, with the build's message and code, and nothing is
   written. An error already there does not stop it, whatever line it is now told at; but errors are
   counted: one more of the same code and message (a third `[[bus.actor]]` named `a` when two already
   are) is a new error, and refuses the command.
6. The factory is written first, then `koloq.toml`, edited as text; when `koloq.toml` cannot be
   written, the factory's file is given back its text, and the command fails. The element goes
   after the last `[[bus.actor]]` and its sub-tables (`[bus.actor.expose]`,
   `[[bus.actor.expose.http]]` …), before the table that follows them and the comment lines
   just above it, a blank line before it and one after it; else at the end of the file, a
   blank line before it. The keys of those sub-tables are the element's, not a
   `[[bus.actor]]` written inline. The rest of the file stays as it was.

   ```toml
   [[bus.actor]]
   name = "cart"
   class = "Cart"
   kind = "on-demand"
   factory = "make_cart"
   ```

   Nothing is locked, nothing is compiled.
7. Prints `Published '<Class>' as '<name>' (<kind>)`, then `  factory <function> written in
   <file>` or `  factory <function> (already in the package)`. With `--json`: `manifest`,
   `dry_run`, `element` (its keys) and, with a factory, `factory` (`name`, `file`, `written`:
   whether it is written, or would be). With `--dry-run`: `would add to koloq.toml:` and the
   element as it is written, `would add to <file>:` and the factory, and nothing is written;
   `--dry-run --json` prints the JSON above, `"dry_run": true`, and writes nothing.

**Errors** (status 1, nothing written), the build's:

| Case | Message |
|---|---|
| a class the package does not have | `error[KAM-E102]: koloq.toml:12: [[bus.actor]] name = "cart": class: Cartt is not a class of the package` |
| a class that is not an actor's | `… class: Plain is not an actor class` (KAM-E102) |
| a name already published | `error[KAM-E121]: koloq.toml:12: the name `cart` is already declared at line 7` |
| a class already published | `… class: the class Cart is already named by another [[bus.actor]]` (KAM-E102) |
| a name of another form | `… name must match '…', not "Cart"` (KAM-E102) |
| a kind not known | `… "lonely" is not allowed for kind ("single", "group", …)`, the schema's message on `values` (KAM-E102) |
| `private` without `[mesh]` | `… kind = "private" is not allowed in a package without [mesh]: only a nomad is private` (KAM-E101) |
| a factory of another signature | `… factory: open of the package app is fn (string) -> Holder, not fn () -> app.Worker` (KAM-E102) |
| a factory the package does not export | `… factory: keep is a function the package app does not export, expected export fn (string) -> app.Holder` (KAM-E102) |
| a factory with `[mesh]` | `… factory is not allowed with [mesh]` (KAM-E102) |

```
$ koloq add bus-actor Cart --name cart --kind on-demand
Published 'Cart' as 'cart' (on-demand)
  factory make_cart written in src/shop.kq
$ koloq add bus-actor Cart --name carts --kind single
error[KAM-E102]: koloq.toml:13: [[bus.actor]] name = "carts": class: the class Cart is already named by another [[bus.actor]]
```

**Tested by** `T/bus_actor`.

## 6.4 `koloq remove`

```
koloq remove <name> [--json]
```

Removes the dependency `<name>` from `[dependencies]`, `[test-dependencies]` and
`[tool-dependencies]` — its line, or its `[dependencies.<name>]` table — keeping the rest
of the file, then re-locks as `add` does (steps 4–5). A name not declared is an error
(`'<name>' is not a dependency`); so is a tool a build step of the package still uses
(`'kqgen' is used by a build step ([[build.before]]): remove the step first`). Prints
`Removed dependency '<name>'` (or `tool`) and `Locked <n> package(s) -> koloq.lock`, or with
`--json` what changed (6.5, *What changed*).

**Tested by** `T/cli` (`test_remove_updates_manifest_and_lock`), `T/manifest_edit`.

## 6.5 `koloq lock`

```
koloq lock [--check] [--json]
```

Resolves the project against its lock and writes the lock (4.3): what the lock records
stays as it is while the manifest allows it — the same source for a git or path
dependency, a version still satisfying the requirement for an index dependency; the rest
is resolved afresh. A path dependency's checksum follows its current content. A lock of
schema 1 is re-resolved from the manifest, with a note; any other unreadable lock is an
error. Prints `Locked <n> package(s) -> koloq.lock`.

**`--check`.** Writes nothing in the project and fetches nothing from the network:
resolves against the lock as above, as with `--offline` — a locked package missing from
the store is extracted into it from its local clone (`<home>/git`, 5.3), as any offline
resolution does; without one the lock cannot be checked — and compares the canonical text of the result with the lock's (as
`--locked` does, 4.4). Status 0 when they are the same, 1 otherwise. Prints
`koloq.lock is up to date`, or one of `koloq.lock is out of date`, `koloq.lock is
missing`, `koloq.lock cannot be checked: <reason>` followed by ` — run \`koloq lock\``,
then one line per difference: `  + <name> <version>` (added), `  - <name> <version>`
(removed), `  ~ <name>` (changed: version, source, commit, checksum or dependencies),
each group sorted by name; a global library (2.8, 4.1) appears as `global <name>`, after
the packages of its group: `  + global geometry` (now imported), `  - global geometry`
(no longer imported, or not found), `  ~ global geometry` (another checksum, location or
`used_by`); a tool (2.14, 4.1) as `tool <name>`, after the packages and before the global
libraries (`  + tool kqgen 1.2.0`, `  ~ tool kqgen`), and a package of its graph with
the tool after it (`  + json 1.1.0 (tool kqgen)`, `  ~ json (tool kqgen)`). The JSON
lists below carry the same texts. A lock of schema 1 is out of date; a dependency missing from
the store, or any other resolution failure, makes the lock `unknown`. A manifest error
is an error (status 1). `--json` with `--check` prints instead:

```json
{
  "schema_version": 1,
  "lock": "<path of koloq.lock>",
  "status": "in-sync | out-of-date | missing | unknown",
  "message": "<reason, or empty>",
  "added": ["<name> <version>", …],
  "removed": ["<name> <version>", …],
  "changed": ["<name>", …]
}
```

**What changed** (`--json` without `--check`; also `add`, `remove`, `update`). Instead of
its lines, the command prints, once the files are written:

```json
{
  "schema_version": 1,
  "command": "lock | add | remove | update",
  "manifest": "<the koloq.toml edited, or \"\">",
  "lock": "<path of koloq.lock>",
  "added": ["<name> <version>", …],
  "removed": ["<name> <version>", …],
  "changed": ["<name>", …]
}
```

`added`, `removed` and `changed` compare the lock written with the one before (none, or
one of an older koloq, counts as empty), as `--check` does.

**Tested by** `T/checksum_and_lock`, `T/reproducibility`,
`T/lock_check`, `T/json_changes`, `NT/lock_test.kq`, `NT/mvs_test.kq`, `NT/lock_integrity_test.kq`.

## 6.6 `koloq update`

```
koloq update [<name>…] [--json]
```

1. Without names: resolves the project **without** its lock — every git source is
   fetched, every index dependency takes the highest version allowed, every branch its
   current head — and writes the lock, whatever the old one held.
2. With names: there must be a lock (`update <name>: there is no koloq.lock … — run
   \`koloq lock\` first`), and each name must be in it (`update: not in koloq.lock: …`);
   those packages are resolved afresh, every other stays as locked, the dependencies of
   the named ones included. A name is looked for in every graph (3.8): a tool's name
   resolves the tool and its graph afresh; a package of a tool's graph is resolved
   afresh in each graph it is in.
   A dependency named by `kqp` (2.4) has the version of its archive: `update` reads the
   archive its entry names again (a local file rebuilt since the lock), and moving it to
   another version is editing its entry. Its dependencies are resolved as the others.
3. Prints `Locked <n> package(s) -> koloq.lock`, or with `--json` what changed (6.5,
   *What changed*): `changed` names the packages that moved.

**Tested by** `T/cli` (`test_update_keeps_an_unchanged_tag_dependency`),
`T/reproducibility` (`test_update_*`).

## 6.7 `koloq fetch`

```
koloq fetch [--locked]
```

Resolves the project against its lock, which puts every git and index package in the
store, those of the tools' graphs included (path packages stay where they are), so that a later build can run offline. It
never writes the lock. With `--locked`, it then fails if the lock would change. A lock of
schema 1 is an error. Prints `Fetched <n> package(s):` and one `<name> <version>` line per
package.

**Tested by** `T/cli` (`test_fetch_materializes_without_writing_a_lock`),
`T/reproducibility`.

## 6.8 `koloq tree`

```
koloq tree
```

Resolves the project (which may fetch) without writing the lock, and prints its
dependency graph as a tree: the root (`<name> <version>`, or `(workspace)` for a virtual
one) — in a workspace with a member chosen (1.3), that member — then its dependencies,
sorted by name:

```
app 0.1.0
├── mid 1.0.0
│   └── util 1.1.0
└── util 1.1.0 (*)
```

A package already printed is marked `(*)` and not expanded again. A package named by
`kqp` (2.4) is marked `(kqp)`: `zlog 1.4.0 (kqp)`. Test dependencies are not
shown.

The tools (2.14) follow the tree, for each package of the project that declares some
(the one chosen with `-p`, or all), after an empty line: `tools of <package>:` (a virtual
root: `tools of (workspace):`), then each tool, sorted by name, as the root of its own
graph (3.8):

```
app 0.1.0
└── util 1.1.0

tools of app:
kqgen 1.2.0
└── json 1.1.0
```

The global libraries (2.8) a package of the project imports are shown under it, after
its dependencies, as `<name> (global, <location>)`, and `[changed]` or `[missing]` when
the file differs from the lock's record, or is gone (4.1):

```
app 0.1.0
├── util 1.1.0
└── geometry (global, KOLOQ_LIB_DIR)
```

**Tested by** `T/cli` (`test_tree_and_why`), `T/reproducibility`.

## 6.9 `koloq why`

```
koloq why <name>
```

Resolves the project like `tree` and prints the packages that depend on `<name>`
directly:

```
'util' is a dependency of:
  app (root)
  mid 1.0.0
```

The root is written `<name> (root)`, a virtual workspace root `(workspace)`. A package
nothing depends on prints `'<name>' has no dependents in the resolved graph.`; a name not
in the graph is an error.

A package of a tool's graph (3.8) is listed with its graph: `  kqgen 1.2.0 (tool kqgen)`.
For a tool, prints the packages that declare it:

```
'kqgen' is a tool of:
  app (root)
```

A name that is both a dependency and a tool prints both lists.

For a global library (2.8), prints the packages that import it, and where it is:

```
'geometry' is a global library (KOLOQ_LIB_DIR: /home/u/koloq-libs/geometry.kqs), imported by:
  app (root)
```

**Tested by** `T/cli` (`test_tree_and_why`), `T/reproducibility`.

## 6.10 Build options

`build`, `run`, `profile`, `test`, `pack` and `release` accept:

| Option | Effect |
|---|---|
| `--release` | the `release` profile |
| `--profile <name>` | that profile (2.6); default `debug` |
| `--features <a,b>` | activates these features of the package (3.5); pieces are trimmed, empty ones dropped |
| `--locked` | fails if resolution would change `koloq.lock`, or if there is none; nothing is written |
| `--target-dir <dir>` | the target directory, relative to the current directory (7.2) |
| `--no-implicit-libs` | compiles without the implicit libraries of the standard library |
| `--from-source` | compiles every package from its sources, never from a `.kqp` of the index (9.5 rule 2) |
| `--json` | reports the build as JSON events (below) instead of lines |

**`--json`.** For editors: instead of its `Compiling` / `Finished` lines
and its `error:` line, the command writes on standard error one JSON object per line
(compact JSON: no space after `,` and `:`; non-ASCII characters written as they are;
`"`, `\`, and the control characters escaped), each with a `reason`:

| `reason` | Fields | When |
|---|---|---|
| `compiling` | `package`, `version` | a package is compiled |
| `diagnostic` | `file`, `line`, `column` (1-based; `0` when unknown), `end_line`, `end_column` (where its span ends: `line`, and `column` plus the span's length; `line` and `column` when the length is unknown), `severity` (`error`, `warning`, `info`), `code` (`KQC-E240`, or `""`), `message`, `notes` (an array of `{"file", "line", "column", "message"}`, empty when none), `suggestion` (`""` when none) | each diagnostic of kqc, warnings included (a dependency's too, which a human build shows with `-v` only), and an error of a manifest that has a position (1.5) |
| `artifact` | `package`, `version`, `kind`, `path`, `member` (a boolean: `false` for the root, `true` for a member of a workspace) | each artifact of the root or of a member, as the `Finished` lines |
| `finished` | `success`, `message` (the first line of the error, or `""`) | the end of the build — for `run`, before the program runs; for `test`, once the package is built (its test programs are built and run after) — or the error that ended the command |

**Test events.** `test` also reports its tests this way, instead of its `test … ok` and
summary lines, after the build's `finished`:

| `reason` | Fields | When |
|---|---|---|
| `test` | `name`, `kind` (`program`, `case`, `doc`), `file` (absolute: the test program, `cases.toml` for a case), `line` (`1` for a test program; the `[[case]]` header's for a case; the documented declaration's for a doc test), `symbol` (`<module>.<symbol>`, `""` for a test program or a case) | each test found, before any is built |
| `test-started` | `name` | a test is waited for, in the order of 6.13 rule 11 (the tests run side by side: it may have started earlier) |
| `test-result` | `name`, `outcome` (`ok`, `failed`, `build-failed`, `built` with `--no-run`), `exit` (its status; `0` when not run), `output`, `status`, `detail`, `expected` | each test: for `ok`/`failed`, what the program wrote on its standard output then on its standard error; for `build-failed`, kqc's message (and, for a doc test, the `example of …` line). `status` is the engine's (test cases specification, §4: `PASS`, `MISMATCH`, `FAULT`, `COMPILE_FAIL`, `TIMEOUT`, `ERROR`; `""` with `--no-run`), `detail` what it reports (6.13 rule 11), `expected` the standard output expected when it is a `MISMATCH` of it, else `""`; with `--prof` (6.13 rule 14), `profile`, the test's profile (`""` when it left none) |
| `test-summary` | `passed`, `failed` | the end (with `--no-run`: `passed` counts the tests built) |

A program's output then goes into its `test-result`, not on the terminal. No test at
all is the error that ends the command (`finished`), or, with `--allow-no-tests`, a
`test-summary` of `0` and `0`.

Standard output keeps what it holds otherwise (a program's output for `run`). The
diagnostics are kqc's, the files named as in 1.5.

`end_line`, `end_column`, `notes` and `suggestion` are optional for a client: one that
does not read them reads the rest unchanged.

In the process (`KOLOQ_COMPILE_MODE=in-process`), the events are made from the
diagnostics kqc gives (`CommandResult.diagnostics`); as a process, from
the JSON lines of `kqc --json` (kqc 6.4 rule 4), which koloq passes
when the build reports as JSON — a failure's message still shows them as text. The
text is read back only from a kqc without `--json`, without those fields.

## 6.11 `koloq build`

```
koloq build [build options] [global options]
```

Builds the package, or the workspace, with its dependencies.

**Steps.**
1. **Toolchain.** `kqc`, `kqa`, `kql` and `kqvm` must be on the `PATH`; the version of
   `kqc --version` must satisfy `[toolchain].required` (2.7). This is checked before any
   resolution.
2. **Resolution** (3.3) against the existing lock, without the test dependencies, with the
   requested features; with `--offline` and a lock, missing packages are first taken
   from `vendor/` (6.17). Packages are fetched as needed (5.3).
3. **Lock.** With `--locked`, the command fails if the lock would change. Otherwise
   `koloq.lock` is written, and the project is recorded in the store's refs (6.18).
   **The lock is written before anything is compiled**: a failed build keeps it.
4. **Order.** The packages are built in dependency order; among those ready, by name.
   A cycle is an error (`circular dependency: a -> b -> a`). The tools that the build
   steps of the packages to build use (2.14) are built before them (*Tools*, below).
5. **Each dependency** must build a library (`kqs` or `kqd`). It is built once per
   version, checksum, profile, toolchain version and standard library, into the store's
   build cache (5.2); an entry already there is reused. `kqc` (or `kqa` then `kql`)
   receives the package's identity: name, version, checksum. **A dependency runs no
   build step** and its tools are not resolved (2.14 rule 2): when its manifest declares
   `[[build.before]]` steps and one of their `outputs` is missing from its sources, its
   build fails before `kqc` runs, `dependency 'geoapi' generates src/api by a build step,
   missing at v1.0.0: dependencies run no step -- its author must commit it` (for a path
   dependency, `missing in <dir>`).
6. **The package** is built into `<target>/<profile>/` (7.2), libraries first, then the
   program. It is not rebuilt when its **fingerprint** is unchanged and every artifact
   exists. The fingerprint covers: the package's files (all but the excluded ones, 5.1,
   and the resources), the closure of its dependencies (name, version, checksum), the
   profile, the toolchain version, the standard library, the compiler (its program's bytes, 5.2), the global libraries it imports
   (name and checksum, 2.8), the tools of its build steps (name, version, checksum,
   2.14), the targets, the language and the build switches. A package that builds a library and a program compiles the
   program from `src/main.kq` alone, against the library; its library part has a
   fingerprint of its own, the same inputs but `src/main.kq` (`.fingerprint/<name>.library`):
   when only the program changed, the library is not compiled again (the package
   checksum it records may then lag behind, it is only read for its version).
   **A mixed package** — `language = "kq"` with `.kqa` files in its `asm-dir` (2.3) — is
   built in three steps: `kqa <asm-dir>/*.kqa -d <out>/<name>/asm` (`-g` with
   `debug_data`), and `kql` links them into `<out>/<name>/asm/<name>-asm.kqs`; `kqc`
   compiles the `.kq` sources with that library (`-l … --link-static <name>-asm`), the `.kq` code
   reaching each assembled function by its label (`#extern(function="f", key="<label>")`);
   a library (`kqs`, `kqd`) is then linked again by `kql` from `kqc`'s objects and the
   assembled ones — `kqc`'s own leaves the assembly out — an `.kqd` keeping `kqc`'s
   initializer (`--init __init__<module>`), so that the packages using it get the
   assembled code. The `.kqa` files are part of the package's checksum and fingerprint.
   *A mixed library carries no package identity: `kql` writing it over `kqc`'s objects
   would give a library `kqc` cannot read.*

   **What `kqc` is given.** Each package — a dependency, a member, the root — is compiled
   against the libraries of **its own declared dependencies and of their closure** (what
   they need to compile), then the standard library, never the rest of the graph nor the
   whole target directory: in a workspace, a member imports another member, or a
   dependency another member declares, only when it declares it, whatever was built
   before. Each library is given **by its file** (`kqc --lib`): a package built into the
   target directory is given its own `<name>.kqs` there, never the directory, so that its
   dependents and its own program receive it alone; a dependency `link = "dynamic"` is
   given its `.kqd`, which `kqc` links dynamically; the standard library and the global
   libraries are directories (`-l`). A dependency of a dependency stays importable (kqc
   needs it to compile what uses it, and does not tell "available" from "importable").

   **Where `kqc` compiles.** The sources are compiled where they are, nothing is copied
   nor linked: a library from its source directory, compiled as the module of the
   package's name (`kqc <source-dir> --kqs <name>`), without `src/main.kq` for a package
   that also builds a program (`-x main.kq`); that program from `src/main.kq` alone
   (`kqc src/main.kq --no-source-modules --lib <target>/<profile>/<name>.kqs … --kqx
   <name>`), under the package's name. `kqc`'s messages and the `DEBUG` paths name the
   package's files.

   **What a package may import** (2.8). Before `kqc` compiles a package, its imports
   are read (`import a.b`, `#require(library="a.kqs")`, in its sources, and in its tests
   for its test programs) and each library they name is placed: its own, a dependency's,
   standard or global. A global library is an error unless the package is the root or
   a member and declares `allow_global_libs = true`; it is then given to `kqc` after
   the standard library, with `KOLOQ_LIB_DIR`'s directories (2.8 rule 4). A standard
   library of another toolchain, or a standard library not marked, is an error. Each of
   these errors is reported at its `import`, as a diagnostic with `--json`.
   **Build steps** (2.14), for the root and the members only:
   - **Which tools will run, said first.** A tool run by a build executes code on the
     machine of whoever builds (release plan C8.1 point 8). Before the first step of the
     command runs, when the tools the steps of the packages to build use — their name,
     version and source, from the lock — differ from those this target directory last
     ran (`<target>/.fingerprint/tools`, absent on a fresh clone), the build warns, once,
     listing them sorted by name:
     `warning: this build runs tools: kqgen 1.2.0 (git+https://h/o/kqgen?tag=v1.2.0), kqpack 0.3.1 (git+…)`;
     with `--json`, as a `diagnostic` of severity `warning` without a
     file. The record is written once the steps have run. `exec` (6.24), which the user
     asks for by name, does not warn.
   - **`before`**: before the package's imports are read and before its fingerprint is
     computed, each `[[build.before]]` step in order. A step runs when its **key** differs
     from the one recorded by its last run, or when one of its `outputs` is missing; the
     key is the SHA-256 of the tool's name, version and checksum, of the step's `args`,
     and of each `input` (its path, then its content; a directory as the files 5.1 lists
     under it), in order. The keys are kept in `<target>/.fingerprint/<package>.before`,
     **whatever the profile**: what a `before` step writes is in the package, and committed
     (2.14 rule 6), so it cannot depend on the profile; a step already run is not run again
     by a build of another profile, nor by `doc` (6.14), while its key and its `outputs`
     stay — except for `release`, which reruns them all (6.15).
     After the step, each of its `outputs` must exist: `build step 'kqgen' of app did not
     write src/api`. What the steps wrote is then part of the package's files, and of
     its fingerprint.
   - **`after`**: once the package's artifacts are built, each `[[build.after]]` step in
     order, when its key — the same, plus the SHA-256 of each artifact of the package —
     differs from the recorded one (`<target>/<profile>/.fingerprint/<package>.after`, one
     per profile), or one of its
     `outputs` is missing. Its `outputs` are inside `<target>/<profile>/`; `clean -p`
     finds them through the manifest (6.20).
   - **How a step runs**: `kqvm -l <entry> <entry>/<tool>.kqx <args…>` (*Tools*, below),
     in the package's directory, with the environment of `koloq` and `KOLOQ_ROOT`,
     `KOLOQ_PACKAGE`, `KOLOQ_PACKAGE_DIR` and, for `after` only, `KOLOQ_OUT_DIR`
     (`<target>/<profile>/`), `KOLOQ_PROFILE`, `KOLOQ_ARTIFACT_KQX`, `KOLOQ_ARTIFACT_KQS`,
     `KOLOQ_ARTIFACT_KQD` for the kinds built (7.1): a `before` step is given no profile. Its standard output and error go to
     `koloq`'s standard error, after the line `     Running <tool> (before <package>)`, or
     `(after <package>)`; with `--json`, an event `{"reason":"step","package",
     "tool","when","status"}` follows it, its output kept on standard error.
   - A step that ends with another status than 0 fails the build:
     `build step 'kqgen' of app failed (exit 3)`; nothing of the package is compiled
     after a failed `before`. This error, and a missing output's, is placed at the step's
     `[[build.before]]` / `[[build.after]]` header in the package's `koloq.toml` (1.5:
     `koloq: error: <dir>/koloq.toml:9:9: build step …`; with `--json`, a
     `diagnostic` naming that file), so that an editor shows it there. The record of a failed step is not written: it runs again.
   - With `-p`, only the steps of the package built. `run`, `test` and `release` build
     through these rules (6.12, 6.13, 6.15); `doc` runs the `before` steps (6.14).
7. **Native libraries** declared in `[native]` are looked for; a missing one, or one in
   the wrong version, is a warning, not an error (`koloq env doctor` fails on it).
8. **Deployment** into the target directory: the dependencies' `.kqd` files; the
   resources of every package this command builds, under `resources/<package>/`
   (2.10); the actor descriptors of every package it builds, under
   `runtime/<package>/` (7.3) -- with `-p`, those of the other members are not
   deployed, nor are their native libraries looked for (7); and
   `artifacts.toml`, the list of what was built with the SHA-256 of each file. With
   `-p`, the directory keeps the files of the packages not built, and `artifacts.toml`
   keeps their entries (from the previous one, same schema and profile, when their files
   are still there), after this build's: it lists the whole directory. A build without
   `-p` rebuilds `resources/` and `runtime/` and rewrites the list.
   `artifacts.toml` and the fingerprints are written atomically, as the lock is (4.3): a
   build interrupted while writing them leaves the previous ones whole.
9. Writes `.koloq/context.toml`, which records the environment id (6.19) -- last, once every
   artifact is in place, and atomically: an editor that watches it knows a build has ended
   (the files a build writes in a target directory it has just created may not be reported
   one by one).
10. Prints, on stderr, `   Compiling <name> <version>` for each package compiled and
    `    Finished <name> <version> [<kind>] -> <path>` for each artifact. Status 0.

**In a workspace**, one resolution, one lock and one target directory serve every member;
the root's profiles and toolchain requirement apply to all (a member's are ignored, with
a warning). With `-p`, or inside a member, only that member and what it needs are built.

**Tools** (2.14, 3.8). A tool is built from its own graph, as a dependency is (rule 5),
**always with the `release` profile**, whatever the build's: once per version, checksum,
toolchain version, standard library and dependencies, in its build entry of the store,
`build/<name>/<version>-<h>/release-<toolchain>-std<s>[-d<d>]/` (5.2), which then holds its
program `<name>.kqx`, the `.kqd` of its dynamic dependencies, and its resources under
`resources/<package>/` (2.10). A tool given by `path` is built there too, its checksum
recomputed, as a path dependency. `Compiling` names it `<name> <version> (tool)`. When
it runs, `KOLOQ_RESOURCE_PATH` begins with `<entry>/resources`.

The compiler's output is shown with `-v`, or when it fails (in the error message). Its
**warnings** (`warning[KQC-W…]`, each with the source lines shown under it) are shown
always, for the package and the members of its workspace, by every command that compiles
(`build`, `run`, `test`...): each once in the run, followed by a line that names the
package that gave them (`warning: app 0.1.0: 1 warning from the compiler`). A dependency's
warnings are its author's: shown with `-v` only. A build that compiles nothing (nothing
changed) shows none.

**Tested by** `T/cli`, `T/output_and_freshness`,
`T/target_dir`, `T/runtime`, `T/resources`, `T/native`,
`T/package_shape`, `T/memory_needs`, `T/stdlib_rebuild`,
`T/workspace_completion`, `NT/orchestrator_test.kq`.

## 6.12 `koloq run`

```
koloq run [build options] [--user-data] [--print [--json]] [global options] [--] [program arguments…]
```

Builds the package (6.11) — its build steps included (2.14) — then runs its program — or,
with `--print`, writes how it would run it.

1. The first argument that is not an option of `koloq` begins the program's arguments;
   everything after it, options included, goes to the program. `--` ends the options of
   `koloq` explicitly.
2. The program is the package's `kqx` target; in a workspace, the selected member's, or
   the only member that has one. Without one, the command fails.
3. The program runs as `kqvm -l <target> <program>.kqx <arguments…>`, with the `kqvm` of the
   `PATH`, in the current directory, with the environment of `koloq` and:
   - `KOLOQ_RESOURCE_PATH` = `<target>/resources`, before any value already set (7.1);
   - `KOLOQ_DATA_HOME` = `<target>/data`, unless it is already set or `--user-data` is
     given.
4. The program's standard output is the command's only standard output (the build
   writes on stderr). The status is the program's; 130 when it is stopped by an
   interruption, which `koloq` lets the program handle.
5. **`--print`** builds as above, then writes on standard output what rule 3 would run,
   and does not run it; the status is 0 (or the build's failure). It is for a tool that
   starts the program itself, a debugger or an editor. The program, its arguments, the
   directory and the variables are those of rule 3:
   - alone, one line: a POSIX shell command, the variables `koloq` sets as `NAME=value`
     assignments sorted by name, then the command line, each value and word quoted for a
     POSIX shell: an empty word as `''`; a word made only of ASCII letters, digits and
     `_@%+=:,./-` as is; any other in single quotes, a quote inside written `'"'"'`;
   - with `--json`, an object, one key a line, indented by two spaces (the entries of
     `env` and `source_roots` by four), `": "` after each key, characters outside
     printable ASCII written as `\uXXXX` (a surrogate pair above U+FFFF):

     | Key | Value |
     |---|---|
     | `schema_version` | `1` |
     | `vm` | the `kqvm` that runs the program |
     | `vm_args` | the VM's options, before the program: `["-l", "<target>"]` |
     | `program` | the program's `.kqx` |
     | `args` | the program's arguments |
     | `cwd` | the directory the program runs in |
     | `env` | the variables `koloq` sets for the program (`KOLOQ_RESOURCE_PATH`, and `KOLOQ_DATA_HOME` when rule 3 sets it), sorted by name; the program inherits the rest of `koloq`'s environment |
     | `source_roots` | the directory of each package's sources on this machine, by package name, sorted: the package run (or the member) and every dependency, the store for a git or registry one. The program's debug information names each file by its package and its path from that directory: a debugger passes this object as `sourceRoots` to the DAP `launch` request to find the files |

   `--json` keeps its meaning of 6.10: the build reports as JSON events on standard error,
   then, with `--print`, the object above on standard output; without `--print` the
   program runs once the build's `finished` event is written.

**Tested by** `T/cli`, `T/output_and_freshness`, `T/interrupt`,
`T/data`, `T/target_dir`, `T/resources`, `T/runtime`,
`T/memory_needs`, `T/workspace_completion`, `T/run_print`, `T/debug_sources`.

### 6.12.1 The declared environment, in a project

*(`T/env_decl`)* `run` applies the declarations of the
program's graph (2.15) as an application's run does (`kqapp` 3.4, steps 5 and 6): the
defaults of the variables still unset, then an error naming every `required` one
missing. Development sees what the user will.

### 6.12.2 A built package: `kqapp run`

Running a program of a built package — with no project and
nothing compiled — is `kqapp run <application>` (`kqapp` spec 2.2), which runs
applications only. `koloq run` runs the project's program.

## 6.13 `koloq test`

```
koloq test [build options] [<filter>] [--doc] [--no-run] [--allow-no-tests]
           [-j <n>] [--timeout <seconds>] [--bless]
           [--seed <n> | --seeds <first>..<last>]
           [--prof [--instrument] [--period <us>] [--alloc-bytes <n>] [--heap]
                     [--timeline <us>] [--native-cpu]] [global options]
```

Builds and runs the package's tests: its test programs and the cases of its
`tests/cases.toml`, then the examples of its documentation comments (the *doc tests*);
with `--doc`, the doc tests only. The runs go through the toolchain's test engine
(`kqtc.check`); the references and the cases are chapter 8.

1. **Which package.** The package; in a workspace, the member selected with `-p` or the
   one the command runs in (required).
2. **Test programs.** Every `.kq` file under the tests directory (`tests/`, 2.3),
   recursively, is a test program, except in hidden directories, in directories that
   hold a `koloq.toml` (helper packages), and in `tests/references/` and
   `tests/fixtures/`. Its name is its path without `.kq` (`net/client`). Each file must
   declare `program <name>`; otherwise the command fails before building anything. Not
   with `--doc`.
   - **Its reference.** `tests/references/<name>.ref` (`<name>.windows.ref` under Windows
     when it exists): the standard output the program must print (8.2).
   - A test program is a test of the same name: it passes when it exits with 0 and, with
     a reference, prints exactly it. A program named by a case (rule 3) is a test of its
     own only when it has a reference.
3. **Cases.** The `[[case]]` tables of `tests/cases.toml` (chapter 8): a test program
   run with arguments, variables, files, a directory, a timeout, options of the virtual
   machine, and what it must produce, or that it must not compile. A case is named by its
   `id`, or `<id>/<program>` for each program of `programs`; it expects the status 0
   unless it states `code`.
   - The file is read before anything is built; its first error fails the command,
     placed as in 1.5 (8.7).
   - Not with `--doc`.
4. **Doc tests.** In a package that builds a library (`kqs`, `kqd`), every `.kq` file of
   its sources (2.3; hidden directories and helper packages skipped, as the build does)
   that declares a `module`, in path order: each `@example` of each documentation
   comment (documentation comments specification, 3) — the module's and every
   declaration's, exported or not — in the order of the file, that holds code: indented
   lines, or a fenced block whose language is `koloq` or none and that is not marked
   `no_test`. A file without
   `module` (a program) has nothing a test can import and is skipped.
   - Its name is `doc/<module>.<symbol>` (`doc/geometry.Box.area`; the module's own
     comment: `doc/<module>`), the symbol's members joined by `.`; the second example
     of the same symbol is `….2`, and so on. A character other than a letter, a digit,
     `_`, `.` or `-` becomes `_`.
   - It is compiled as the program
     `<target>/<profile>/doctests/<name>/main.kq`:
     ```koloq
     program doctest

     import <module>
     import test
     import io
     <the import lines of the example>

     fn main() {
         <the other lines of the example, indented>
     }
     ```
     `import test` and `import io` are left out when the module is one of them, or the
     example imports it. An example that declares `program` is compiled as written.
   - **`// =>`.** A line `<expression>  // => <value>` is compiled as
     `test.assert_eq(<expression>, <value>)`; a line `var|val <name> … = …  // => <value>`
     as itself, then `test.assert_eq(<name>, <value>)`. The text after `// =>` is the
     value, the text before the last `// =>` the code.
   - An example therefore calls its module by its name (`geometry.Box(2, 3).area()`):
     the language imports qualified names only. One of a symbol that is not exported
     cannot call it, and fails unless marked `no_test`.
   - A doc test passes when it exits with 0.
5. **Filter.** With `<filter>`, only the tests whose name begins with it (`doc/` selects
   the doc tests).
6. **No test.** With `--allow-no-tests`, status 0; otherwise an error.
7. The package must build a library: the tests import it.
8. **Build** as 6.11 (its build steps included), **with the test dependencies**; then each
   test program (once, whatever number of cases runs it) and each doc test is compiled
   into `<target>/<profile>/tests/<name>/`, with the package's actor descriptors, against
   the package's library, its dependencies and its test dependencies (6.11, *What kqc is
   given*). A test that does not compile counts as failed, and so does every case of its
   program, but a case that expects `compile = "fail"`: that one passes when kqc's
   message holds its `stderr_contains`. The others go on. For a doc test, the line
   `  example of <symbol> at <file>:<line>` (the documented declaration) follows kqc's
   message.
9. With `--no-run`: stops after building; status 1 if a test did not compile.
10. **Run**: the tests side by side, `-j <n>` at a time (default: the processors of the
    machine), each as 6.12 runs a program — `kqvm -l <target> <vm_args…> <program>.kqx
    <args…>`, the `kqvm` of the `PATH`, `KOLOQ_RESOURCE_PATH` as in 6.12 — but:
    - from the package's directory, or the case's `cwd`;
    - with a fresh `KOLOQ_DATA_HOME` of its own, removed afterwards;
    - its standard input the case's `stdin` (8.3), else empty; its outputs captured;
    - within its timeout: the case's `timeout`, else `--timeout <seconds>`, else 60.
11. **Report**, the test programs and cases in name order, then the doc tests in name
    order, each line once the test has ended, on stderr:
    - `test <name> ... ok`;
    - `test <name> ... FAILED (<why>)`, `<why>` being `exit <n>` (an exit status the test
      does not expect), `output differs` (it printed something else), `timeout <s> s`,
      `fault` (the virtual machine reported a fault, with the status it expects),
      `did not compile`, or `error` (the program could not be started); then what the
      engine reports, each line indented by four spaces: the first differing lines, or
      the end of the program's outputs. A test past its timeout is killed: the engine
      reports the ends of what it had written until then, when it wrote anything, then
      `kqvm run exceeded <s>s`. Only the last 64 KiB of each of its outputs are kept: its
      red cases, below, and its event's `output` are taken from them.
    - for a test that ran, before what the engine reports: `    cases:`, then each line of
      its **whole** standard output that starts with `[FAIL] ` or `[ERROR] `, with the lines
      of its message that follow it up to the next `[PASS] `, `[FAIL] `, `[ERROR] ` or
      `[SKIP] ` line or the summary -- the first 20 such cases, then one line
      `… and <n> more` for the others --, and the summary
      `<n> cases: <p> PASS, <f> FAIL, <e> ERROR, <s> SKIP` of the `test` module's runner,
      in their order, each indented by four spaces -- however long the output, the
      red cases are named; a line the end of the outputs also holds is shown twice. Nothing
      when there is none of them.

      ```
      test calc ... FAILED (exit 1)
          cases:
          [FAIL] case_10 : assert_eq failed: got 7, expected 6 (int32)
          20 cases: 19 PASS, 1 FAIL, 0 ERROR, 0 SKIP
          rc=1
          stderr(tail):
          stdout(tail):
          [PASS] case_15 (0 ms)
          …
      ```

    A passing test's output is not shown. An interruption stops the run with status 130.
12. Prints `koloq test: <p> passed, <f> failed (test programs and doc examples)` and the
    names of the failed tests, on stderr. Status 1 if any failed, else 0.
13. **`--bless`** writes the references instead of comparing with them: each selected
    test that compares its standard output with a file — a test program's reference,
    a case's `stdout` or the reference it takes from its program — runs without that
    comparison and, when everything else it expects holds, its output replaces the file;
    `blessed <file>` is printed for each file that changed. A file is never created:
    `--bless` updates the references that exist (create an empty one to start). Not with
    `--doc` or `--no-run`.
14. **`--prof`** runs each selected test under the profiler, as `koloq profile` runs a
    program (6.32): `koloq-prof run` (the one beside the toolchain's `kqvm`, else on the `PATH`;
    without one, the command fails) with the test's VM options as `--vm-arg`, each
    package's source root as `--source-root <package>=<dir>` (6.32 rule 5), the profiler's
    options given (`--instrument`, `--period`, `--alloc-bytes`, `--heap`, `--timeline`,
    `--native-cpu`: `koloq-prof run`'s, koloq-prof 2.1), and `--quiet`.
    - The tests run **one at a time** (`-j` is ignored): the timings of tests run side by
      side would mix.
    - Each test's profile is `<target>/<profile>/test-profiles/<name>.kqprof` (a `/` of the
      name is `__`), written again at each run; a test that leaves none (it did not
      compile, or did not start) has none. Its path is printed after the test's line,
      `    profile: <file>`, and is the `profile` of its `test-result` event (6.10).
    - The test passes or fails as without the profiler: its outputs and status are its own.
    - The profiler's options without `--prof`, and `--prof` with `--no-run` or
      `--bless`, are errors (1.5).
15. **Seeds: the deterministic mode.** A test run under a seed runs as rule 10 says, with
    `--deterministic --seed <seed>` before its `vm_args` (`kqvm` 8: one thread, a virtual
    clock, what the run draws drawn from the seed), so that a failure replays.
    - **`--seed <n>`** runs every selected test under the seed `<n>`, a decimal number
      from 0 to 2^64 − 1; **`--seeds <first>..<last>`** under each seed of the range, both
      included, each bound below 10^18, at most 10000 seeds. The cases' own seeds are then
      not used.
    - **A case's `deterministic = { seeds = [...] }`** (8.3) runs it under each of its
      seeds, in their order, when neither option is given; the other tests run as without
      the mode.
    - A test under a seed is named `<name> [seed <seed>]` (`test rolls [seed 7] ... ok`),
      in the report, the events (6.10) and its work directory (8.4); the filter (rule 5)
      matches `<name>`. Each failed one is listed by rule 12 with how to replay it:
      `  failed: rolls [seed 7] (replay: koloq test rolls --seed 7)` (and `-p <member>` in a
      workspace).
    - The mode writes a line on the error output as the run starts (`kqvm` 8 rule 3): a
      case's `expect.stderr_text` is compared after it; `stderr_contains` and `stderr_lacks`
      are unchanged. A test that needs `--workers` above 1 cannot run under a seed (`kqvm`
      refuses it, status 1).
    - `--seed` and `--seeds` together, either with `--no-run`, and `--seeds` with
      `--bless` (several outputs for one reference) are errors (1.5); with `--bless`, a
      case is blessed under its first seed.
    - Faults (`kqvm --faults`, `--schedule-log`) are options of the virtual machine: a case
      gives them in `vm_args`, where `kqvm` reads them only with the mode.


**Tested by** `T/test_runner`, `T/test_cases` (`test_seeds_run_under_the_deterministic_mode`,
rule 15), `T/doc_tests`, `T/test_events`, `T/data`, `T/package_shape`,
`T/workspace_completion`, `T/test_lock`.

## 6.14 `koloq doc`

```
koloq doc [--format html|md] [--deps] [--private] [--target-dir <dir>] [global options]
```

Generates the documentation of the package with `koloq-doc` (`$KOLOQ_STD_BIN/koloq-doc`, else
the `PATH`).

1. **What.** The package; in a workspace, every member (and the root when it builds
   something), or the selected member. With `--deps`, also every package of the
   dependency graph: the project is resolved (which may fetch, 5.3), the lock is not
   written.
2. The `before` build steps (2.14) of each package of the project documented run first, as
   a build runs them (6.11: their tools resolved against the lock and built; a step whose
   key and `outputs` are unchanged since its last run, by a build or by `doc`, does not
   run again), so that the generated sources are documented too; the `after` steps do
   not.
3. Each package is documented into `<target>/doc/<name>/`, with its `doc/` directory as
   extra pages; `--private` includes non-exported declarations. In HTML, the packages
   link to one another. Each symbol's source is written relative to its package's
   directory (`src/lib.kq:7`, koloq-doc `--source-root`): the documentation names no
   directory of the machine that built it, and the same sources give the same bytes
   wherever they are.
4. Writes an index, `<target>/doc/index.html` or `index.md`, listing the packages,
   members and dependencies; a package without documented symbols is listed without a
   link. Under a package whose actor descriptors need services or external dependencies
   (7.3 rule 5), a line says so: `Needs: services kam:shop.cache, kam:shop.database;
   external ext:pgsql` (each list sorted, a part absent when empty).
5. Prints one line per package on stderr, and the index's path on stdout. Status 0.

**Tested by** `T/doc` (`test_the_index_shows_what_a_package_needs`, its needs; `test_the_documentation_names_no_build_directory`, rule 3's paths).

## 6.15 `koloq release`

```
koloq release <version> [--push [--publish [--repo <url>]]] [--pack]
              [--upload <target>] [--dry-run]
              [--no-test] [--allow-no-tests] [build options] [global options]
```

Makes a version of the package: sets `[package].version`, re-locks, commits, and tags
the commit `v<version>`; optionally pushes the tag and adds the version to a package
index.

**Arguments.**
- `<version>`: `patch`, `minor`, `major`, or an explicit version (3.1). `patch`, `minor`
  and `major` raise the current version by that part; a pre-release becomes the version
  it prepares (`1.3.0-beta.2` → `1.3.0` for `patch` and `minor`; `2.0.0-rc.1` → `2.0.0`
  for all three).
- `--push`: pushes the commit and the tag to the `origin` remote.
- `--publish`: adds the version to the package index (6.16); requires `--push`. The
  contract (6.34 rule 4) is checked first, before anything is written.
- `--against <version>`: with `--publish`, the published version the contract is compared
  with (6.34 rule 2); without `--publish`, an error.
- `--repo <url>`: the repository named in the index entry; default: the URL of `origin`.
- `--pack`: also makes the version's built package, as `pack` (6.25) with the `release`
  profile, from the release commit; with `--publish`, sends it where it is hosted and adds
  it to the index entry (9.8).
- `--upload <target>`: where to send it (9.8 rule 1); default: 9.8 rule 2. It needs
  `--pack` and `--publish` (`release --upload needs --pack and --publish: it says where the
  .kqp goes`).
- `--dry-run`: checks and prints the plan, writes nothing.
- `--no-test`: does not run the tests; `--allow-no-tests`: a package without tests may
  be released.
- The build options (6.10) apply to the test run.

**Which package.** The member selected by `-p`, or the member the command runs in; at a
non-virtual workspace root, the root package. At a virtual workspace root without `-p`,
the command fails.

**Steps.**
1. `--publish` without `--push` fails: an index entry must name a tag others can fetch.
2. If `koloq.lock` exists, the graph is resolved against it (`--offline` and `--index`
   apply); the command fails if the lock would change (4.4).
3. The new version is computed. It must not be lower than the current one; **an equal
   version is allowed** (the first release of a package already at its version).
4. The package must be in a git repository; its working tree must be clean, untracked
   files included; the tag must not exist. The tag is `v<version>`, or
   `<subdir>/v<version>` when the package is in a subdirectory `<subdir>` of the
   repository.
5. Prints `Releasing <name> <current> -> <new> (tag <tag>)`.
6. With `--dry-run`: prints `  dry run: nothing written, nothing tagged`, and stops with
   status 0. The tests are not run.
7. Unless `--no-test`, runs `koloq test` (6.13) with the same options: every test
   program, with the test dependencies. A failure, or no test program without
   `--allow-no-tests`, stops the release: nothing has been written. **The generated
   sources are checked**: for a package that has `before` steps (2.14), the tests' build
   runs them **all, whatever their records** (6.11: a release reruns each `before` step
   even when its key and its `outputs` are unchanged, and records it as a build does),
   so that a generated file edited by hand is caught too; if the working tree is no
   longer clean afterwards, the generated sources committed were out of date, and the
   release stops, naming the files: `the build steps changed src/api/types.kq: commit
   the generated sources, then release`. With `--no-test`, the package is built for
   that check alone.
8. Writes `koloq.toml` with the new version — only the `version` line of `[package]`
   changes, every other byte is kept — then re-resolves and writes `koloq.lock`. If this
   or the commit (9) fails, for any reason, an interruption (Ctrl-C) included, both
   files are restored as they were and unstaged.
9. Stages `koloq.toml` and, when it lies in the same repository, `koloq.lock`; commits
   them with the message `release <name> <new>` if anything changed.
10. With `--pack`: packs the committed tree (6.25) and prints its lines (6.25 step 4). A
    package that cannot be packed (6.25 step 2) stops the release here, before the tag
    and before anything leaves the machine: the commit stays, no tag is made.
11. Creates the annotated tag `<tag>` with the message `<name> <new>` on that commit (or
    on `HEAD` if nothing changed); with `--push`, pushes the commit and the tag:
    `git push origin HEAD refs/tags/<tag>`. Prints `  tagged <tag>` (with
    ` on commit "release <name> <new>"` when the version changed), then `  pushed`.
    Without `--push`, prints the command that would push: `  not pushed: git -C <repo>
    push origin HEAD <tag>  (or re-run with --push)`.
12. With `--publish`: publishes as 6.16 does, with the repository of `--repo` or
    `origin`, the tag and the subdirectory; prints `  published <name> <new> to <url>`.
    With `--pack` too, then uploads the archive (9.8: the tag is pushed, so its GitHub
    release can be made) and publishes it as `publish --kqp` does; prints
    `  uploaded <file> to <url>` and `  published <name> <new> kqp <profile> <abi>`.
    With `--pack` but not `--publish` (pushed or not), prints, after the line of step 11,
    how to publish it later: `  publish it: koloq publish --kqp <file>`.

A failure after the commit (pack, tag, push, publish, upload) does not undo the commit.

**Tested by** `T/release`, `NT/release_test.kq`.

## 6.16 `koloq publish`

```
koloq publish --repo <git-url> --tag <tag> [--push] [--subdir <dir>] [-d <dir>]
              [--against <version>] [global options]
koloq publish --kqp <file> [--upload <target> | --url <url>] [--repo <git-url>]
              [--tag <tag>] [--push] [-d <dir>] [global options]
```

Adds a released version to a package index: a git repository holding one file
`<name>.toml` per package, at its path (5.4 rules 1 and 8).

**Steps.**
1. The package name is that of the project's root manifest. The index is `--index`, else
   `KOLOQ_INDEX_URL`, else the official index (5.4 rule 2).
2. Fetches `<repo>` at `<tag>` (5.3), whatever `--offline` says. The tag must be
   `v<version>` or `<subdir>/v<version>`, its prefix equal to `--subdir`. The fetched tree
   must have a `koloq.toml` whose `name` is the package's and whose `version` is the
   tag's.
3. Builds the entry: `version`, `source` (`git+<repo>?tag=<tag>[&subdir=<dir>]`),
   `resolved` (the commit) and `checksum` (`kqsum2:…` of the tree, 5.1).
4. Clones the index into a work directory: a temporary one with `--push`; otherwise
   `-d/--out-dir`, or `.koloq/publish/<name>-<tag>` in the project, which must not exist.
5. On the index's default branch (`origin/HEAD`, else `main`, else `master`), the version
   must not be in `<name>.toml` already. Appends the entry, commits it as
   `publish <name> <version>`. *(`T/kqp_index`)* The file is at its path (5.4 rule 8:
   `zl/og/zlog.toml`); a new package's name is added to `names` (5.4 rule 9) in the same
   commit. *(`kqapp search`, `T/kqp_index`, `T/app_index`)* `[package] description` is set to the manifest's `description` (5.4
   rule 1), or removed when it has none.
6. With `--push`: pushes to the default branch, removes the clone, prints
   `Published <name> <version> to <index> (pushed)`. Without: keeps the clone and prints
   how to review and push it.

**The contract** (6.34 rule 4) is checked after step 2, before the index is cloned: a
package whose actor interfaces lost or changed a message or a signal since the version
published before it needs a major version, one that gained one a minor version.
`--against <version>` names the version compared with instead, when the one before no
longer builds with this toolchain: the comparison always takes place, only its reference
changes. With `--kqp`, it is an error: a built package is added to a version published
already, whose contract was compared then.

A package whose sources, at the tag, import a global library (2.8) is refused at step 2:
as a dependency it would be built in the store, where global libraries are not seen
(2.8 rule 5): `<name> <version> imports global libraries (geometry): a published
package cannot -- make them packages and declare them`. So is, at step 2 too, a package
whose `[[build.before]]` steps (2.14) declare an `output` missing from that tree: a
dependency runs no step (6.11 rule 5), so its generated sources must be committed:
`<name> <version> generates src/api by a build step, not committed at <tag>: a
dependency runs no step -- commit it`. Whether the committed outputs are those the
steps would write now is not checked (`release` checks it, 6.15).

**A built package** (`--kqp`, chapter 9). Adds to the version the archive names a
`[[versions.kqp]]` table (5.4): `urls`, `checksum`, and the `profile` and `abi` of its
`kqp.toml`.
`--tag` names the release of the upload (default `v<version>`); `--repo` the repository
whose default target is taken (default `origin`).
1. The archive is read and checked (9.2 rule 4). Its version must be in the index, with
   the `kqsum2` of its `[package].checksum`: `zlog 1.4.0: the index records other
   sources (kqsum2:…) than this .kqp was built from (kqsum2:…)`.
2. **Checked first**: rules 1 and 3 hold before anything is uploaded.
   **Where it is hosted.** With `--url`, the archive is already there. Otherwise it is
   uploaded (9.8) to `--upload`, or to the default target of the repository (`--repo`,
   else `origin`; 9.8 rule 2), and `<url>` is the URL the upload gives. `<url>` is then
   downloaded, whatever `--offline` says, and must give the same bytes: an entry never
   names an archive others cannot fetch.
3. The version must not list a `.kqp` of the same profile and ABI identity already.
4. Steps 4 to 6 above, with the commit message `publish <name> <version> kqp
   <profile> <abi>`.

**Several indexes, pull requests, signatures** *(`T/kqp_index`)*:
- `--index <name>` names an index of `[indexes]` (2.16) or of `~/.koloq/config.toml`
  (7.4); an URL as before.
- **`--pull-request`**, instead of `--push`, for an index one may not push to: with the
  GitHub credentials (5.8), `koloq` makes a fork of the index if the account has none,
  commits the entry on a branch `publish/<name>-<version>` of it, opens the pull request,
  and prints its URL: `Opened <url> (publish <name> <version>)`. The index's checks
  decide (6.31). `--push` and `--pull-request` together are an error.
- **To the official index** (5.10): a dependency `index = "…"` of the version is refused
  (`<name> <version> depends on 'auth' from index 'acme': a package of the official index
  depends on it only`); so is a built package not signed by a key of the package's
  `signers`, or whose rebuild the checks would not find identical (`verify-build` is
  run first, locally); and *(`T/kqp_index`)* a version whose manifest has no `license` (`zlog
  1.4.0: no license: a package of the official index declares one`, 5.10 rule 2).
- **`require-signature`** of the index's `index.toml` (5.4 rule 6): a built package without
  a valid `kqp.sig` is refused: `zlog 1.4.0: index acme requires a signed .kqp (pack
  --sign)`.
- **The ABI is a dependency** (5.4 rule 1): a built package whose ABI identity differs
  from the version's other built packages is refused: `zlog 1.4.0: built for
  koloq-1.0.0-beta.1; this .kqp is for koloq-1.0.0-beta.2: publish it as a new version`.
  This replaces step 3's "another ABI identity".
- **`urls`**: `--url` and the upload give the entry's first URL (5.4 rule 1).

**Tested by** `T/cli` (`test_publish_*`), `T/reproducibility`
(`test_publish_and_consume_a_monorepo_package`), `NT/index_test.kq`.

## 6.17 `koloq vendor`

```
koloq vendor [--locked] [global options]
```

Copies the locked packages into `vendor/`, so that a machine without network can build
the project.

**Steps.**
1. `koloq.lock` is required. With `--locked`, the command fails if resolution would change
   it.
2. For each locked package, in name order, that does not come from a path — the
   packages of the tools' graphs and the tools included (4.1): the package
   must be in the store (`koloq fetch`, 6.7) — the command never fetches — and
   `vendor/<name>/<version>/` is replaced by a copy of its store entry. Other directories
   of `vendor/` are left alone.
3. A package named by `kqp` (2.4) is vendored as its archive,
   `vendor/<name>/<version>.kqp`. A package from the index is vendored as its sources,
   even when builds take a `.kqp` of it: offline, it is compiled.
4. Writes `vendor/vendor.toml`, one `[[package]]` table (`name`, `version`, `checksum`)
   per vendored package.
5. Prints `Vendored <n> package(s) -> <dir>` and one line per package copied (the path
   packages, which are not, are neither counted nor listed).
6. The global libraries the lock records (4.1) are not copied: they belong to the
   machine, which an offline build does not need the network to read. A note lists
   them: `note: global libraries are not vendored: geometry`.

**How it is used.** An **offline** build with a lock takes a locked package missing from
the store from `vendor/<name>/<version>/`, after checking its checksum against the lock
(5.5). A build that is not offline never reads `vendor/`. `vendor/` is not part of the
package's own checksum.

**Tested by** `T/cli` (`test_vendor_*`), `T/layout`,
`T/reproducibility`, `NT/vendor_test.kq`.

## 6.18 `koloq gc`

```
koloq gc [--dry-run] [--home <dir>]
```

Removes from the store (5.2) what no project on this machine uses. It needs no project.
With `--dry-run`, it only lists what it would remove.

**What is kept.** Every lock write records, in `<home>/refs/`, which store entries the
lock names (5.2). An entry of `store/` or of the build cache stays while a ref names it
and the lock the ref records still exists; so does a built package of `kqp/`, its archive
and its unpacked content (9.5 rule 5), for a package a lock names by `kqp`. A built
package a build took from the index (9.5 rule 2) is in no lock: it is collected, its
libraries staying in the build entry they seeded. A ref whose lock no longer exists is stale:
it keeps nothing. In a build entry kept, a flavour (`<profile>-<toolchain>-std<s>[-d<d>]/`,
5.2) stays while a ref names its package with that `<d>` (none for a package without
dependency) and a toolchain in use built it, whatever its profile: every profile already
built stays. A build adds to its project's ref the toolchain that built it, or moves its
day: `@toolchain <toolchain>-std<s>@<yyyy-mm-dd>`, the toolchain as its flavours name it
and the day (UTC) it last built the project, one line per toolchain, never replaced by
another's -- a CI matrix, or a stable and a dev toolchain on one project, keep each its
own. The toolchains in use are those the live refs name, and the one on `PATH` when one is
found. The store is shared by every project and by koloq-lsp, so `gc` run under one
toolchain keeps what another one in use built. A ref forgets a toolchain that built nothing
for 30 days, but the one on `PATH`: `gc` removes its line (`  would forget toolchain
<toolchain> in <ref>` with `--dry-run`, `  forgot …` else). A flavour compiled against
dependencies no lock has any more, or by a toolchain or standard library no live ref names
(nor the one on `PATH`), is collected. A git
or index clone stays while a ref names its URL; a ref of the older format keeps every clone,
a ref written before refs named flavours keeps every state of the dependencies, and while a
live ref names no toolchain, every toolchain's flavours stay.

**Steps.** Removes (with `--dry-run`, only lists): the source and build entries and the
flavours no ref keeps, the built packages no ref keeps (`  would remove kqp     <dir>`:
the archive beside it goes with it), the clones no ref keeps, the API views of koloq-lsp (`tmp/kqlsp-api/<h>/`,
`  would remove view    <dir>`: a cache koloq-lsp writes again when needed, H.2), the stale
refs, and the toolchains the refs forget. Prints one line per item, then `Would remove <n>
store entries, <k> project(s) still referenced (dry run: nothing removed)` with `--dry-run`, else `Removed …`; `<n>` counts the source, build
(flavours included) and built-package entries. The rest of `tmp/` is not collected. Status 0.

**Tested by** `T/gc_clones`, `NT/gc_test.kq`, `T/output_and_freshness`, `T/store_paths`.

## 6.19 `koloq env` and `koloq env doctor`

```
koloq env [--json] [--profile <name>] [--features <a,b>] [--target-dir <dir>]
koloq env doctor
```

**`env`** describes the build environment of the project without changing anything:
1. `koloq.lock` is required. The toolchain (`kqc`, `kqa`, `kql`, `kqvm`) must be on the
   `PATH`; its version is that of `kqc --version`.
2. Computes the **environment id**: the SHA-256 of six parts, each followed by a NUL
   byte — the SHA-256 of the canonical manifest, that of the canonical lock, the
   toolchain version, the profile (default `debug`), the features (sorted, joined with
   `,`) and the targets (2.2). Two machines with the same id build the same thing.
3. Prints, one per line: the environment id, the required and the resolved toolchain and
   whether they match (`OK` or `MISMATCH`), the profile, the features, the target, and
   the paths: project root, sources, tests, target directory (with where it comes from),
   home, store, build cache; then, when a package of the project allows them (2.8), the
   global library directories (`KOLOQ_LIB_DIR`) and the global libraries the lock
   records, with their location and whether they are still there unchanged
   (`geometry  KOLOQ_LIB_DIR  ok`, `changed`, `missing`); then the tools the lock records
   (4.1), `tool               : kqgen 1.2.0  built` or `not built` (its program in the
   store, 6.11). With
   `--json`, the same as a JSON object (`global_lib_dirs`, `global_libs`: `[{"name",
   "location", "checksum", "status"}]`, `tools`: `[{"name", "version", "program",
   "built"}]`). Status 0, even on a mismatch.

**`env doctor`** checks the environment, in this order, and lists every problem:
1. the toolchain: found, and satisfying `[toolchain].required`;
2. the lock: present and readable;
3. every declared dependency is in the lock; every locked package is still reached from
   a declared dependency (otherwise it is *stale*);
4. every locked path package has its `koloq.toml`; every other locked package is in the
   store, with the checksum the lock records — the tools and their graphs' packages too;
5. every native library a package declares (`[native]`, 2.10) is installed, in the
   declared version range;
6. the standard library: `root.kqs` carries the identity `std`, at the toolchain's
   version (2.8 rule 2);
7. every global library the lock records (4.1) is found, at its location, with its
   checksum.
8. the toolchain's skills, where `koloq skills install` put them, the user's and the project's
   (6.33 `check`; nothing when it put none).

Prints `koloq env doctor: no problems found` with status 0, or
`koloq env doctor: <n> problem(s) found` and one line per problem, `  - <kind>: <message>`,
with status 1; `<kind>` is `toolchain`, `lockfile`, `path`, `store`, `native`, `stdlib`, `global` or `skills`. With
`--json`, prints `{"schema_version": 1, "problems": [{"kind": …, "message": …}, …]}`
instead, with the same status. `env doctor` does not resolve: it checks names, not
versions. `--profile`, `--features` and `--target-dir`, which the checks do not depend on,
are refused.

**Tested by** `T/cli` (`test_env_*`), `T/layout`
(`test_env_reports_the_paths`), `T/reproducibility`, `T/native`,
`NT/environment_test.kq`, `NT/toolchain_test.kq`.

## 6.20 `koloq clean`

```
koloq clean [--profile <name> | --release] [--doc] [--meta] [-p <member>]
            [--dry-run] [--data] [--target-dir <dir>] [global options]
```

Removes what koloq generated in the project. Everything there can be built again (7.2.3);
`clean` never touches the sources, `koloq.lock`, `vendor/` or the store (`gc`, 6.18).

**What.** Without a selection, the target directory (7.2) and `.koloq/` (the context file
and the publication clones prepared for review, 6.16). A selection takes, together:
- `--profile <name>` / `--release`: `<target>/<profile>/`;
- `--doc`: `<target>/doc/`;
- `--meta`: `.koloq/`;
- `-p <member>` (1.3: a member, or a non-virtual root): that package's files in each
  profile directory — only the selected profile's with `--profile`/`--release`:
  `<name>.kqx`, `<name>.kqs`, `<name>.kqd`, `<name>/` (its objects), `.kqc-cache/<name>/`, `resources/<name>/`, `runtime/<name>/`, `tests/<name>/`,
  `data/<name>/`, `.fingerprint/<name>`, `.fingerprint/<name>.library`,
  `.fingerprint/<name>.after`, the `outputs` of its
  `[[build.after]]` steps — and its entries in `artifacts.toml` (`artifact`, `resources`,
  `runtime`); without `--profile`/`--release`, also
  `<target>/.fingerprint/<name>.before`. `clean` never removes the `outputs` of a `before` step:
  they are in the package, and committed (2.14 rule 6). The `.kqd` of its
  dependencies stay: other packages may link them. `-p` with `--doc` or `--meta` is an
  error. Only an explicit `-p` selects a member: run from a member's directory, `clean`
  still takes the whole project (1.3's current member would make the same command clean
  more or less depending on where it is run).

**Safety.** The target directory may be redirected (`--target-dir`, `KOLOQ_TARGET_DIR`,
`[build].target-dir`, 7.2.1). `clean` refuses a target directory that is the project
root, contains it, or is the user's home directory; a redirected one must hold the
`CACHEDIR.TAG` every build writes there (7.2.4) — the default `<root>/target` need not.

**Run-time data.** `data/` holds what `koloq run` programs wrote (6.12). When the
selection includes a `data/<name>/` that holds files, `clean` warns and lists them
(`warning: run-time data will be removed:`, then `  <path> (<size>)`), then: with `--data`
goes on; on a terminal asks `Remove it too? [y/N] ` and stops, removing nothing, unless
the answer is `y` or `yes`; otherwise fails (`clean would remove run-time data — pass
--data`), removing nothing.

**Output.** One line per entry removed, `Removed <path> (<size>)`; `Nothing to clean`
when nothing of the selection exists. With `--dry-run`, `Would remove <path> (<size>)`,
` [run-time data]` after a data directory, nothing removed and nothing asked. A size is
`<n> B` under 1024 bytes, else in KiB, MiB or GiB with one decimal, rounded down
(`12.3 KiB`). Status 0.

**Tested by** `T/clean`, `T/cli` (`test_clean_*`).

## 6.21 `koloq metadata`

```
koloq metadata [--profile <name> | --release] [--target-dir <dir>] [global options]
```

Describes the project as JSON, for editors and scripts: its packages, where they build,
what they depend on, and the state of the lock. It writes nothing in the project and
fetches nothing from the network: it reads the manifests and `koloq.lock`, and checks
the lock as `lock --check` does (6.5) — which may fill the store from the local clones.

1. The project is found as for every command (1.3); `-p` is refused: the description
   covers every member.
2. The **packages of the project** are the root package (if the root manifest has
   `[package]`), then the workspace members in the order `[workspace].members` lists them
   (the directories a pattern matches, sorted).
3. The artifacts are the paths a build with the selected profile (`--profile`,
   `--release`, default `debug`) gives: `<target>/<profile>/<name>.<kind>` for each of
   the package's `targets` (7.2), whether or not they exist yet.
4. Prints, with status 0 (a lock that is missing or out of date is reported, not an
   error), this object — indented by two spaces a level, `": "` after each key, an empty
   array or object written `[]` or `{}`, non-ASCII characters written as they are:

```json
{
  "schema_version": 1,
  "root": "<project root>",
  "virtual": false,
  "target_dir": "<target directory, 7.2>",
  "profile": "debug",
  "profiles": ["debug", "release", "<declared>", …],
  "packages": [
    {
      "name": "app",
      "version": "0.1.0",
      "dir": "<package directory>",
      "manifest": "<its koloq.toml>",
      "language": "kq",
      "targets": ["kqx"],
      "source_dir": "<its sources>",
      "tests_dir": "<its tests>",
      "artifacts": {"kqx": "<target>/debug/app.kqx"},
      "dependencies": [
        {"name": "log", "kind": "normal", "source": "git", "version": "",
         "git": "<url>", "ref": "tag:v1.0.0", "subdir": "", "path": "", "optional": false, "link": ""}
      ],
      "features": {"default": ["dep:log"]},
      "lib_dirs": ["<KOLOQ_STD_LIB>"],
      "allow_global_libs": false,
      "global_libs": [],
      "test_lib_dirs": ["<KOLOQ_STD_LIB>"],
      "libs": ["<store>/build/log/1.0.0-<hash>/debug-<toolchain>/log.kqs"],
      "test_libs": ["<store>/build/log/…/log.kqs"],
      "tools": [
        {"name": "kqgen", "source": "git", "version": "", "git": "<url>", "ref": "tag:v1.2.0",
         "subdir": "", "path": "", "features": [], "locked_version": "1.2.0",
         "program": "<store>/build/kqgen/1.2.0-<hash>/release-<toolchain>/kqgen.kqx"}
      ],
      "build_steps": {
        "before": [{"tool": "kqgen", "args": ["-o", "src/api"], "inputs": ["api.json"], "outputs": ["src/api"]}],
        "after": []
      }
    }
  ],
  "root_tools": [],
  "lock": {"path": "<koloq.lock>", "status": "in-sync", "message": "",
           "added": [], "removed": [], "changed": []},
  "global_lib_dirs": ["<a directory of KOLOQ_LIB_DIR>", …],
  "globals": [
    {"name": "geometry", "location": "KOLOQ_LIB_DIR", "path": "<its file, or \"\">",
     "checksum": "sha256:…", "used_by": ["app"], "status": "ok | changed | missing"}
  ],
  "locked": [
    {"name": "log", "version": "1.0.0", "source": "<lock source>", "resolved": "<commit>",
     "checksum": "kqsum2:…", "dependencies": ["fmt 0.2.0"], "source_dir": "<store>/store/log/…/src",
     "tool": ""}
  ],
  "locked_tools": [
    {"name": "kqgen", "version": "1.2.0", "source": "<lock source>", "resolved": "<commit>",
     "checksum": "kqsum2:…", "dependencies": ["json 1.1.0"], "used_by": ["app"]}
  ]
}
```

   - `virtual`: the root manifest has `[workspace]` and no `[package]`.
   - `profiles`: `debug`, `release` and the declared profiles, sorted, without repeats.
   - A dependency's `kind` is `normal` or `test`; its `source` is `index`, `git`, `path`
     or `kqp`. `version` is the requirement of an index dependency, `ref` is
     `tag:<tag>`, `rev:<commit>` or `branch:<branch>` for a git one, `path` is as
     written, `kqp`, `checksum` and `signer` are those of a `kqp` one (9.5 rule 1, 9.7),
     `link` is `static`, `dynamic` or `""` (not written, 2.4); what does not apply is
     `""`. *(`kqp`, `checksum`, `signer`: for the editor)* Dependencies are sorted by kind (`normal`
     first) then name; `features` by name.
   - `lock` is 6.5's `--check` object without its `schema_version`; `locked` lists the
     entries of `koloq.lock` as written (empty without a lock).
   - `libs` are the library files `kqc` is given (`--lib`) to compile the package's sources
     with the selected profile (6.11), in that order: the package's own
     `<target>/<profile>/<name>.kqs` (its `.kqd` when it builds no `.kqs`) when it builds a
     `kqx` and a library (the program imports the library part); then, for its dependencies
     (not its test dependencies) and what they need, taken from `locked`, by name,
     `<name>.kqd` when it is declared `link = "dynamic"` or builds only that, else
     `<name>.kqs`, in `<target>/<profile>/` for a package of the project (the root, a
     member), else in its build in the store (7.1, for the toolchain on `PATH`).
     `test_libs` are those of its test programs: its own library when it builds one, then
     its dependencies and test dependencies the same way. They are the files a build uses,
     whether it has run or not -- a file may not be built yet: an editor imports from them
     what was built (`koloq-lsp`, H.2). A dependency missing from `locked` (no lock, or one out
     of date) gives no file; without a toolchain on `PATH`, no file of the store.
   - `lib_dirs` and `test_lib_dirs` are the directories `kqc` is given besides (`-l`):
     `KOLOQ_STD_LIB` when set; then, for the root or a member that declares
     `allow_global_libs = true` (2.8), the directories of `KOLOQ_LIB_DIR`. *(`T/metadata`)*
   - `allow_global_libs` is the package's (2.8; `false` for a dependency, whatever it
     declares); `global_libs` names the global libraries it imports, as its sources say
     now. `global_lib_dirs` are `KOLOQ_LIB_DIR`'s directories; `globals` lists the
     global libraries `koloq.lock` records (4.1), with the file found now and its
     status: `ok`, `changed` (another checksum) or `missing`.
   - A locked entry's `source_dir` is its sources in the store (7.1: its directory there
     and its manifest's `[build].source-dir`) when it is there, else `""` (a `path`
     dependency's sources are its package's `source_dir`; a built package has none).
     Each locked entry also has `signer`, the key the lock trusts (4.1, `""` for none);
     for a package named by `kqp`, `archive` (its `.kqp` in the store, `""` when it is not
     there), `profile` and `abi` (its `kqp.toml`'s, `""` when not there); for a package
     of the index, `prebuilt`, the `sha256:` of the `.kqp` a build with the selected
     profile took instead of compiling it (9.5 rule 2), `""` when it was compiled or not
     built yet. What does not apply is `""`.
   - `tools` lists the package's `[tool-dependencies]` (2.14), sorted by name, with the
     fields of a dependency that apply (`source`, `version`, `git`, `ref`, `subdir`,
     `path`, `kqp`, `checksum`, `signer`, `features`), `locked_version` (the lock's, `""` when not locked) and
     `program`: the `.kqx` a build gives (6.11 *Tools*), whether or not it exists yet,
     `""` when not locked or without a toolchain on `PATH`. `build_steps` gives its
     `[[build.before]]` and `[[build.after]]` steps as written (`args`, `inputs`,
     `outputs` default to `[]`). `root_tools` are a virtual root's tools, the same way
     (`[]` otherwise). A dependency's tools are never listed (2.14 rule 2).
   - A locked entry's `tool` is the tool whose graph it belongs to, `""` for the
     project's; `locked_tools` lists the `[[tool]]` tables of the lock (4.1).
   - Paths are absolute.

**Tested by** `T/metadata`.

## 6.22 `koloq search`

```
koloq search [<pattern>] [--json] [global options]
```

Lists the packages of the package index (5.4): `--index`, else `KOLOQ_INDEX_URL`, else
the official index (5.4 rule 2). It needs no project. For whoever looks for an application to
run, `kqapp search` (`kqapp` spec 2.9) reads the index over HTTPS instead.

1. Syncs the index as a lookup does (5.4.3; with `--offline`, its clone in the store).
2. The packages are those whose file is at its path (5.4 rule 8), in name order; with a
   pattern, those whose name contains it, ignoring case.
3. Prints one line per package, `<name> <latest>` and, when the index has one, its
   description (5.4 rule 1) *(`T/search_info`)* (`<latest>`: its highest version), or
   `no package matches '<pattern>'`; status 0 either way. With `--json`:

```json
{
  "schema_version": 1,
  "index": "<url>",
  "packages": [{"name": "greet", "latest": "1.1.0", "versions": 2, "description": "…"}]
}
```

(`description`: `""` when the index has none.)

**Tested by** `T/search_info`.

## 6.23 `koloq info`

```
koloq info <name>[@<requirement>] [--json] [global options]
```

Describes a package of the index; it needs no project.

1. Syncs the index as `search` does. A package without a file in it is an error
   (`no package '<name>' in the index <url>`).
2. Lists its published versions, highest first, each with its `source`.
3. With a requirement (3.2), selects the highest version satisfying it — none is an
   error, as for a dependency (5.4.3) — fetches it into the store, its checksum checked
   against the index's, and reads its manifest: its description, targets, features and
   dependencies (`--offline`: from the store only).
4. Prints `<name>` then one line per version, `  <version>  <source>`; with a selected
   version, then `Selected <version>:` and its manifest's description, targets, features
   and dependencies. Status 0. With `--json`:

```json
{
  "schema_version": 1,
  "index": "<url>",
  "name": "greet",
  "versions": [{"version": "1.1.0", "source": "git+…?tag=v1.1.0", "resolved": "<commit>",
                "checksum": "kqsum2:…"}],
  "selected": null
}
```

   `selected`, with a requirement: `{"version", "description", "license", "targets",
   "features", "dependencies"}`, the dependencies described as `metadata` does (6.21).

**Tested by** `T/search_info`.

## 6.24 `koloq exec`

```
koloq exec [<tool>] [--locked] [--print [--json]] [global options] [--] [tool arguments…]
```

Runs a tool of the package (2.14) — the developer's uses that are not a build step: a
generator run now and then, a scaffolder, a migration, a linter, a mock server.

1. **Which package.** The member selected with `-p`, or the one the command runs in;
   otherwise the root package, or at a virtual root the root's own tools (2.11): the
   members' are not inherited.
2. **Without `<tool>`,** prints the tools of that package, one per line, sorted:
   `kqgen 1.2.0  git+https://h/o/kqgen?tag=v1.2.0` (the locked version and source;
   `(not locked)` without a lock entry), or `<package> declares no tools`. Status 0.
3. `<tool>` must be one of that package's tools: otherwise
   `'kqgen' is not a tool of app: declare it in [tool-dependencies] (koloq add kqgen
   --tool …)`, and, when another package of the project declares it, on the next line
   `hint: it is a tool of <member>: koloq exec -p <member> kqgen`. There is no one-off
   run of an undeclared tool.
4. **Arguments** as `run`'s (6.12 rule 1): the first argument that is not an option of
   `koloq` begins the tool's; `--` ends `koloq`'s options explicitly.
5. **Resolution** against the lock, as a build (6.11 steps 1 to 3): the lock is written
   unless `--locked`, which fails if it would change. The tool is then built if its
   build entry lacks its program (6.11 *Tools*); nothing of the package is built, and no
   build step runs.
6. **Run**: `kqvm -l <entry> <entry>/<tool>.kqx <arguments…>`, with the `kqvm` of the
   `PATH`, **in the current directory**, with the environment of `koloq` and
   `KOLOQ_ROOT`, `KOLOQ_PACKAGE`, `KOLOQ_PACKAGE_DIR` (the package of rule 1; the root
   at a virtual root) and `KOLOQ_RESOURCE_PATH` beginning with `<entry>/resources`
   (7.1). The tool's standard output is the command's only standard output (the build
   writes on stderr); the status is the tool's, 130 when an interruption stops it, which
   `koloq` lets the tool handle (1.5).
7. **`--print`** as `run --print` (6.12 rule 5), the same line or, with `--json`, the same
   object without `source_roots`; `--json` without `--print` is an error.

**Tested by** `T/tools`.

## 6.25 `koloq pack`

```
koloq pack [--with-sources] [--sign <key>] [-d <dir>] [--oci-layout <dir>]
           [--runtime <SHA256SUMS> [--runtime-source <source>]]
           [--release | --profile <name> | --debug]
           [--features <a,b>] [--locked] [--target-dir <dir>] [--no-implicit-libs]
           [--from-source] [--json] [global options]
```

Makes the built package of the package, a `.kqp` (chapter 9).

**Which package.** As `release` (6.15): the member selected by `-p`, or the member the
command runs in; at a non-virtual workspace root, the root package. At a virtual
workspace root without `-p`, the command fails.

**Options.**
- The profile is `release` unless `--profile <name>` or `--debug` names another (9.6);
  the other build options (`--features`, `--locked`, `--target-dir`, `--no-implicit-libs`,
  `--from-source`) as for `build` (6.10).
- `--with-sources`: adds `src/`, the package's sources (9.2).
- `--sign <key>`: signs the archive with the private key in the file `<key>` (`key new`,
  6.27): adds `kqp.sig` (9.7 rule 3) and prints `  signed by ed25519:<hex>`.
- `-d <dir>`, `--out-dir <dir>`: the directory the archive goes to; default `<target>/pack/` (7.2).
- `--oci-layout <dir>`: also adds the archive to the OCI layout `<dir>` (5.11 rule 5),
  created when the directory does not exist or is empty (a directory that is something
  else is refused: `oci-layout:<dir>: a directory that is not an OCI layout: refused`): its
  layer, its manifest, and the version's index tagged `<name>-<version>` (another build
  of the same version is added to that index, 5.11 rule 3); prints `             added to
  oci-layout:<dir>:<tag>`. A layout so written is a source without a network, for
  `koloq` and `kqapp` alike.
- `--runtime <SHA256SUMS>`: names the Koloq Runtime the program runs on, `runtime-ref.toml`
  (9.15), from the `SHA256SUMS` file of the release that publishes it: its Runtime archives
  of this toolchain's version, `koloq-runtime-<version>-<target>.tar.gz` or `.zip`. A file
  that names none is refused (`SHA256SUMS names no Runtime archive of <version> (…)`), and so
  is a package without a program (`<name>: --runtime names the Runtime a program runs on,
  and the package builds no program`); a workspace's members without one are packed
  without it.
- `--runtime-source <source>`: with `--runtime`, where the archives are:
  `github:<owner>/<repo>@<tag>`, or an `https://` or `file://` URL the file names are appended to; by
  default the release `b<N>` of `koloq-lang/koloq` (`github:koloq-lang/koloq@b<N>`), which
  a toolchain between two builds (`+b<N>.dev`) does not have: it must name one.
- `--json`: as for `build` (6.10), and the archive is one more `artifact`
  event, with `kind = "kqp"`, its `path` and a field `sha256` (64 hex digits), before
  `finished`; the two `Packed` lines are then not written.

**Steps.**
1. Resolves and builds the package as `build` does (6.11), with its build steps.
2. **What a dependent could not resolve is refused**, for a package that builds a
   library: a `path` dependency (`zlog: depends on 'core' by path: a .kqp's dependencies
   must come from the index, git, or a .kqp named by its URL`), a `.kqp` dependency named by
   a file rather than a URL (`zlog: depends on 'core' by a .kqp file: …`), and a global library
   (`zlog 1.4.0 imports global libraries (geometry): a packed package cannot -- make them
   packages and declare them`), as `publish` refuses them (6.16). A package that builds programs only may have both: its programs embed
   their graph (9.1 rule 2).
3. Assembles the archive (9.2) from the target directory: the library part from the
   package's artifacts, its `resources/` and `runtime/`; the program part from each
   program and the `.kqd`, resources and descriptors its graph deployed (6.11); the
   documentation is embedded in the libraries. Writes `kqp.toml` (9.3).
4. Writes `<out>/<name>-<version>.kqp` (`-<profile>` before `.kqp` for a profile other
   than `release`) through a temporary file renamed into place, and prints on standard
   error, after the build's `Compiling` lines:

   ```
         Packed <name> <version> (<profile>) -> <path>
                sha256:<hex>
   ```

   (`Packed` indented by six spaces, `sha256:` by thirteen); then `  signed by
   ed25519:<hex>` with `--sign`. When the profile keeps debug data (`debug`, or a profile
   with `debug_data = true`, 2.6), it adds `note: the <profile> profile keeps debug data:
   the .kqp carries the line of each instruction and the source files' names` (9.11 rule
   4).

`pack` writes nothing into the package's sources. Two `pack` of the same tree with the
same toolchain give the same bytes (9.2 rule 2).

**Tested by** `T/pack` (`--runtime`, `--runtime-source`), `T/kqp_trust` (`--sign`), `NT/oci_test.kq` (`--oci-layout`).

## 6.26 `koloq verify-build`

```
koloq verify-build <file.kqp> [--signer ed25519:<hex>] [--source <dir>] [--run-steps]
                   [--timeout <seconds>] [--heap-size <size>] [global options]
```

Checks that a built package comes from its sources: the reproducibility check (9.7).
Checking an archive without rebuilding it is `kqapp
verify` (`kqapp` spec 2.7).

1. Reads and checks the archive (9.2 rule 4): prints `<name> <version> (<profile>, <abi>):
   <n> files, their SHA-256 verified`.
2. Its signature, when it has `kqp.sig`: prints `  signed by ed25519:<hex>`, or the error of
   9.7 rule 4; `--signer` requires that key, and a signature (`not signed` otherwise).
3. Then always (9.7 rule 2): the sources (`src/`, else the index's version of that `kqsum2`,
   else `--source`; none is an error naming the three), packed again with the archive's
   profile in a work directory, then each file of `lib/`, `bin/` and `mesh/` compared. Prints
   `  rebuilt: <n> files identical`, or each file that differs and status 1. When the
   toolchain is another build than `[toolchain].build`: `note: rebuilt with <build>, the
   .kqp was built with <build>: a difference may come from the toolchain`.
4. **No tool runs** *(`T/kqp_index`, `T/kqp_trust`)*: the rebuild runs no build step (2.14), as a dependency's
   build. A package that declares steps is refused before anything is built — its steps
   may make part of `bin/`, and running them runs its tools: `zlog 1.4.0 has build steps:
   rebuilding it runs its tools: --run-steps to accept that, on a machine you trust`.
   `--run-steps` rebuilds it as `pack` does, steps included. `index check
   --verify-build` never passes it: there such a package is a problem, `zlog.toml: 1.4.0:
   its .kqp cannot be rebuilt without running its tools`.
5. **Limits**: `--timeout <seconds>` (`600`) and `--heap-size <size>` (`2G`), as
   `index check` (6.31 rule 4); the compiler runs as a process.
6. **The policies** *(`T/policies`)*: the rebuild applies those `kqp.toml` records (9.3 rule 4
   ter), each found on this machine -- `std:` in its standard library, `config:` in its
   configuration, `package:` in the sources -- and none other. One that is not there is a
   refusal (`verify-build: the policy acme (config:~/.koloq/acme.policy.toml) is not on this
   machine`), and so is one that differs (`verify-build: the policy mesh differs
   (sha256:9b01… recorded, sha256:aa10… here)`).

A verdict: it writes nothing in the project, and the work directory is removed.

**Tested by** `T/kqp_trust`, `T/kqp_index` (`index check --verify-build`).

## 6.27 `koloq key`

```
koloq key new <file> [global options]
koloq key info <file> [global options]
```

A signing key (9.7 rule 3).

- `key new <file>`: makes an Ed25519 key pair and writes the private key to `<file>` in
  PEM, PKCS#8 (9.7 rule 3), readable by its owner only (mode 0600; on Windows, the file's
  default rights), refusing a file that exists. Prints the public key, `ed25519:<hex>`,
  the text a manifest's or an index's `signer` gives.
- `key info <file> [--pem]`: prints the public key of the private key in `<file>` (a key
  OpenSSL made is read as well); with `--pem`, as a `PUBLIC KEY` PEM block.

The private key never leaves the file: `koloq` neither prints it nor copies it.

**Tested by** `T/kqp_trust` (`test_keys_in_pem`).

## 6.28 Installing, 6.29 uninstalling, 6.30 updating: `kqapp`

Installing the programs of a built package as the user's own
commands, listing, updating and uninstalling them are `kqapp install`, `kqapp list`,
`kqapp update` and `kqapp uninstall` (`kqapp` spec 2.3 to 2.6). The section numbers stay,
so that what refers to them still finds this note.

## 6.29 Uninstalling

See 6.28.

## 6.30 Updating

See 6.28.

## 6.31 `koloq index check`

```
koloq index check [<dir>] [--base <commit>] [--remote] [--verify-build]
                  [--fetch-only | --offline] [--work <dir>]
                  [--timeout <seconds>] [--heap-size <size>] [global options]
koloq index mirror-archive <name> <version> -o <file> [--index <url | name>] [global options]
koloq index layout [<dir>] [global options]
```

Checks a package index (5.4) — the official index's continuous integration runs it on
every pull request (5.10), and anyone may run it on any index. *(`T/kqp_index`; one deviation, below)*

1. **`<dir>`** (default `.`) is a clone of the index. **`--base <commit>`** checks only
   what changed since that commit — a pull request's base:
   - only `<name>.toml` files are added or changed, each at its path (5.4 rule 8), and
     `names`, which must list exactly the index's packages (5.4 rule 9) *(`T/kqp_index`)*; in a
     changed one only by
     additions (5.4 rule 4): a new version, a `[[versions.kqp]]` of another profile, a
     mirror in `urls` or `mirror`, `yanked = true`;
   - the format of every file changed, `index.toml` included;
   - the version's tag exists and points at `resolved`, the tree's `kqsum2` is
     `checksum`, and the package builds with this toolchain (rule 4); a `[package]
     description` that the change sets is that of the manifest of a version it adds, or
     of the package's highest version
     *(`kqapp search`, `T/kqp_index`, `T/app_index`)*;
   - each built package: downloaded (5.7), checksummed, its `programs` (when given, and
     when added to a table published before) those of its `kqp.toml` *(`kqapp search`, `T/kqp_index`, `T/app_index`)*, of one ABI per version (5.4 rule
     1), signed as the index requires (`require-signature`; for the official index a key
     of `signers`, 5.10 rule 2), and with `--verify-build` rebuilt identically (6.26);
   - for the official index (`name = "koloq"`): dependencies on it only (5.6 rule 3), the
     name rules of 5.10 rule 4, and *(`T/kqp_index`)* a `license` in the manifest of each version
     checked (5.10 rule 2).
   Each failure names the file, the version and the rule; the status is 1 when there is
   one; else `index check: <n> package(s) checked, no problem`.
   **Ownership is not checked here**: who opened a pull request is the host's
   knowledge, which the index's automation compares with `owners` (5.10 rule 3).
2. **`--remote`**: the periodic check of 5.10 rule 6 instead — every URL of every built
   package and source mirror, and every git source's tag — as a report on standard output
   (`ok`, `changed`, `missing` per URL), status 1 when one is not `ok`. A source mirror
   is unpacked and its `kqsum2` compared with the version's `checksum` (`changed`
   otherwise).
3. **`mirror-archive`** *(`T/source_mirror`)* writes the source mirror of a version (5.4 rule 7):
   `<name>` at exactly `<version>`, from the index of `--index` (a name of
   `~/.koloq/config.toml`, 7.4, or a URL; else the default index, 5.6), is fetched from
   its git source and checked against the version's `checksum`; then its files are
   written to `-o/--output` as the archive 5.4 rule 1 describes, deterministic as a `.kqp`
   (9.2 rule 2: sorted, time 0, owner 0, mode 0644, gzip level 9). It prints the
   archive's `sha256:<hex>` and the sources' `kqsum2:<hex>`. The index is not changed:
   adding `mirror` to the version is the index's automation's (5.10 rule 5), or a commit
   by hand. A version the index does not have, or whose sources do not have its
   `checksum`, is an error.
4. **Builds with this toolchain** *(`T/kqp_index`, `T/kqp_trust`)*: each version rule 1 checks is built as a
   dependency is built — **no build step runs** (6.11 rule 5: a dependency runs no step,
   its generated sources are committed), so that checking a package never runs its tools.
   It is built in a temporary home, `release`, its dependencies resolved from the index
   checked (for the official index, from it only: 5.6 rule 3), with this toolchain — the
   one running `index check`; the official index's checks use the latest published one.
   The compiler runs as a process (`kqc`, as `KOLOQ_COMPILE_MODE=subprocess`), limited:
   - **`--timeout <seconds>`**: the time one version may take to build, `600` by default;
     past it, `zlog.toml: 1.4.0: did not build within 600 s` *(untested: no build is
     slow enough on purpose)*;
   - **`--heap-size <size>`**: the compiler's heap (`KOLOQ_KQC_HEAP_SIZE`), `2G` by
     default.
   A failure is a problem of rule 1: `zlog.toml: 1.4.0: does not build with
   koloq-1.0.0-beta.2: <its first error>`. `--verify-build` takes the same limits. Only
   the versions rule 1 checks are built (with `--base`, those of the pull request), never
   the whole index. Isolating the build further — a disposable machine, no secret, no
   network once the dependencies are fetched — is the automation's (5.10 rule 8); rule 6
   splits the check so that it can.
5. **`layout`** *(`T/kqp_index`)* rewrites a clone of an index (`<dir>`, default `.`) to the
   paths of 5.4 rule 8: each `<name>.toml` found at another path is moved to its own,
   `names` is written (5.4 rule 9), and the result is committed as `index layout`; the
   files' contents are unchanged. An index already laid out is left as it is (status 0,
   `index layout: nothing to move`). Two files for one name is an error naming both.
   Pushing is the caller's.
6. **Fetch, then build without the network** *(`T/kqp_index`)*: so that the
   automation can build with no network (5.10 rule 8), rule 1 runs in two passes over
   one **`--work <dir>`**, the temporary home of rule 4 kept there instead of removed:
   - **`--fetch-only`** fetches everything rule 1 needs the network for — each version's
     sources, its built packages, the dependencies of each build and rebuild — and
     checks all that needs no build; it builds nothing, and says
     `index check: <n> package(s) fetched into <dir>`. Its problems are rule 1's, status 1;
   - **`--offline`** then checks everything, building from what `<dir>` holds, and never
     reaches the network: a source, an archive or a dependency missing from `<dir>` is a
     problem (`zlog.toml: 1.4.0: its sources cannot be fetched: …`), not a download; a
     dependency whose built package is missing is compiled from its sources, as any
     offline build does.
   The same `<dir>`, `--base` and `--verify-build` are given to both. `--work` without
   either keeps the home and does both at once; `--fetch-only` and `--offline` without
   `--work` are an error. The network is cut by the caller (on Linux, `unshare --net`,
   as the official index does), not by `koloq`, on every system.

## 6.32 `koloq profile`

```
koloq profile [build options] [--user-data] [-o <file>] [--instrument] [--period <us>]
              [--alloc-bytes <n>] [--heap] [--timeline <us>] [--native-cpu] [-q]
              [global options] [--] [program arguments…]
```

Builds the package as `run` does (6.12), then runs its program under the profiler,
`koloq-prof run` (the [`koloq-prof` specification](../koloq-prof/README.md), 2.1), and writes its profile.

1. The program, its arguments, its VM options (`-l <target>`), its environment and its
   current directory are those of `run` (6.12 rules 1 to 3); its standard output is its own,
   and the command's exit status is the program's.
2. The profiler is the `koloq-prof` beside the toolchain's `kqvm`, else the one of the `PATH`;
   without one, the command fails.
3. The profile goes to `-o <file>`, else to `<target>/<profile>/<package>.kqprof` (7.2: the build profile's directory). `koloq-prof`'s report
   is written on the standard error unless `--quiet`.
4. `--instrument`, `--period`, `--alloc-bytes`, `--heap`, `--timeline` and `--native-cpu` are
   `koloq-prof run`'s options: the program is sampled unless one of them asks for every call.
5. Each package's source root -- the package run, its members, its dependencies, as `run
   --print --json` gives them in `source_roots` -- is passed as `--source-root
   <package>=<dir>`: the profile keeps them, and `koloq-prof report --lines`, `koloq-prof annotate`
   and the editors find each sampled line's file in its own package (two files of one name
   in two packages are not confused).
6. A build in the `release` profile (`--release`) measures what is shipped; the default
   `debug` profile is compiled without optimization.

**Tested by** `T/profile`: the profile in the target directory with the source roots, the
program's output and arguments its own; a sampled line found in its own package's file;
`--instrument`, `--quiet` and `-o` passed on.

## 6.33 `koloq skills`

```
koloq skills install [--user | --project] [--target claude|agents|all] [--copy] [global options]
koloq skills check   [--user | --project] [--target …]
koloq skills list    [--user | --project] [--target …]
koloq skills uninstall [--user | --project] [--target …]
```

The toolchain ships the skills of an agent that writes Koloq (the repository's `doc/skills/`,
installed by `build_doc.sh`) in `$KOLOQ_STD_DOC/skills/`, a directory per skill holding its
`SKILL.md`. Coding agents read skills only in their own directories: `skills` makes the toolchain's
visible there. The command calls no model.

1. **Where.** `--user` (the default): `<home>/.claude/skills/` and `<home>/.agents/skills/`,
   `<home>` being the user's home directory (`sys.home_dir`: `HOME`, `USERPROFILE` under
   Windows); a toolchain's installer runs `koloq skills install --user`. `--project`: the
   project's `.claude/skills/` and `.agents/skills/` (the project of 1.3, `-C`,
   `--manifest-path`); refused outside a project. Not both. `--target`: `claude` is
   `.claude/skills/` (Claude Code), `agents` is `.agents/skills/` (the Agent Skills format:
   Antigravity, Codex and the others), `all` both (the default).
2. **The toolchain.** `$KOLOQ_STD_DOC/skills/`; without `KOLOQ_STD_DOC`, or without that directory,
   `install` and `list` fail.
3. **`install`** makes, for each skill of the toolchain, `<dir>/<skill>` a symbolic link to
   `$KOLOQ_STD_DOC/skills/<skill>`: a toolchain updated in place updates the skills with it.
   Where a link cannot be made (Windows without the right to make one), or with `--copy`,
   it copies the skill's directory and writes in it the file `.koloq-skill` (the source
   and the checksum of its tree). An entry of the same name is replaced only when `install` made
   it (rule 6); any other one is left as it is, and said (`skipped <path>: not made by
   koloq skills`). `install` again makes the links anew (a toolchain moved, a skill added).
4. **`install --project`** also writes, each only when it does not exist: `.gitignore` in
   each skills directory (the links name this machine's paths: `koloq-*`), `CLAUDE.md`
   (`claude`) and `AGENTS.md` (`agents`), a page telling the agent to load `koloq-project`
   first, and `.mcp.json` (`claude`), declaring the server `koloq-mcp` (`"command": "koloq-mcp"`,
   which works on the project of its directory). A file that exists is not changed: when
   it does not say what it should, the line to add is printed. Without `koloq.lock`, a
   note says to run `koloq lock` (`koloq-mcp` never writes it).
5. **`check`** looks at the user's directories and, inside a project, the project's (or
   those `--user`, `--project` name), and at those only where `install` made something:
   the skills are optional. A problem is: a skill no longer in the toolchain; a link to another
   directory than the toolchain's; a copy whose source's checksum changed; a skill of the toolchain
   not installed. Prints `koloq skills check: no problems found` with status 0, or the
   count and one line per problem with status 1. `env doctor` reports the same, kind
   `skills` (6.19).
6. **What `install` made** is recognised without a record (so that `clean`, 6.20, cannot
   lose it): a `koloq-*` link to a directory `skills/<the same name>`, or a directory holding
   `.koloq-skill`; and a file `install --project` wrote, by its content, unchanged.
7. **`list`** prints the toolchain's skills with the first sentence of their description, then
   the directories where they are installed and how many.
8. **`uninstall`** removes the links and copies `install` made (a link alone, never what it
   points to), then the skills directory and its parent when they are left empty; with
   `--project`, the files of rule 4 whose content is still what `install` wrote. Nothing
   else.

**Tested by** `T/skills`: links for the user in both targets, `check`, `list`, `install` again,
`uninstall` with the empty directories; one target, an entry of the user's under a toolchain's name
skipped and kept; `--copy` and its mark, then a toolchain changed (a skill edited, one gone, one
new) reported by `check`; a link to another toolchain; `--project` with its files, a user's
`AGENTS.md` and an edited `CLAUDE.md` kept; `env doctor`'s `skills` problems; the errors.

## 6.34 `koloq contract check`

```
koloq contract check [--against <version>] [build options] [global options]
```

The **contract** of a package is what an actor that calls it by message relies on: each
message and each signal of each `actor interface` its libraries export. `contract check` compares it with a published version, as `publish` does
before it adds a version (rule 4).

1. **The keys.** The package is built (its own target, as `build`); for each exported actor
   interface of its libraries' metadata, each method that is neither private nor static --
   its messages and its signals -- is a key, named as the source names it, the module
   included (`shop_api.Cart.total`). Its value is its declarations in the libraries'
   `COMPAT` section (`doc/format/compat.md` 2): its name with its signature key and its
   ABI fingerprint, which change with its parameters, its result or its modifiers. This is
   the toolchain's only check of an API (the schema of 9.13 is written on request only).
   A package whose sources (`src/`) hold no `actor interface` has no contract: `<name>: no
   actor interface: no contract to compare`, status 0, nothing built.
2. **The version compared with** is `--against <version>` (of `contract check`, `publish`
   and `release --publish`), which must be in the index (`--against 1.4.0: shop_api 1.4.0
   is not in the index`); without it, the
   highest version of the index at or below the manifest's that is no pre-release. The
   index is `--index`, else `KOLOQ_INDEX_URL`, else the official index. None: `<name>:
   no version published before <version>: nothing to compare`, status 0.
3. **Its keys** come from its built package when the index lists one this toolchain runs
   (`release` profile, 9.6 rule 2), else from its sources at its entry, built in a
   temporary directory as a dependency is (no build step, 6.11 rule 5). Only the libraries
   whose `COMPAT` section names the package count: those a `.kqp` carries for its
   dependencies do not.
4. **The verdict.** A key gone, or whose declarations differ, requires a **major** version;
   a key added, a **minor** one; otherwise the contract is the same. The first key in order
   of the kind that decides is named. The lowest version allowed after `P` is, for a major
   change, `<P.major + 1>.0.0`, and for a minor one `<P.major>.<P.minor + 1>.0`; under `1.0.0`,
   where the minor counts as the major, `0.<P.minor + 1>.0` and `0.<P.minor>.<P.patch + 1>`. A
   pre-release of that version (`2.0.0-rc.1`) is allowed. `publish` and `release --publish`
   refuse a version below it, before anything is written or pushed:
   `<name> <version>: the contract changed since <P> (shop_api.Cart.total is gone): publish
   2.0.0 or later`, or `the contract grew since <P> (shop_api.Cart.clear is new): publish
   1.1.0 or later`; a key whose signature changed `is changed`.
5. **What it prints.** The contract unchanged: `<name>: the contract is that of <P> (<n>
   messages and signals)`, status 0. Changed: `<name>: the contract changed (or grew)
   since <P> (<key> is gone|changed|new): the next version is <V> or later`, then status 0
   when the manifest's version is allowed after `P`, else 1 with the refusal of rule 4; a
   manifest whose version is `P` itself (published already) is refused with `release <V> or
   later`.
6. **The new fields** (Actor Mesh specification 6.7 rule 8 bis). A package whose sources hold
   an `actor class` saves states that a later version takes up: a field the new version
   adds must get a value there. Against the same version `P` and its libraries (rules 2
   and 3), each class both versions export (by its module and name) is compared: a field
   that `P` does not have, neither `static` nor `transient`, whose declaration gives no
   value (the metadata's `initialized`) and that the class's `onUpgrade` does not assign
   (its `upgrade_data`, `doc/format/kqo.md`) is refused, a line each:
   `<name> <version>: shop.Cart.note is new since <P> and has no initializer: give it one,
   or assign it in onUpgrade`. `publish` and `release --publish` refuse the version before
   anything is written, after the contract (rule 4); `contract check` prints each line as an
   error, status 1, else `<name>: every field new since <P> has a value`. A package with an
   actor class but no actor interface is compared for its fields only.
   **Limit:** only the classes the package exports are seen -- the metadata of a library
   holds no other class (their private fields are seen). A field added to a class that is
   not exported is not checked: the class's own tests of an upgrade cover it (Actor Mesh 6.7
   rule 9). `onUpgrade` is reserved on an actor class in this version (`KQC-E350`): there, an
   initializer is the way out.

**Tested by** `T/contract`: a message added (refused at `1.0.1`, `1.1.0` published), a
signature changed and a message removed (refused at `1.2.0` and `1.3.0`, `2.0.0` published),
`contract check` with and without `--against`, `publish --against` (a version not in the
index refused, `2.1.0` published against `2.0.0`); a package without actor interface; a new
field of an actor class without initializer (refused by `publish` and `contract check`),
with one or `transient` (published), and one a class's `onUpgrade` assigns (published).

## 6.35 `koloq openrpc`

```
koloq openrpc [-o <file>] [build options] [global options]
```

Writes the **OpenRPC document** of the package's actor interfaces:
what a client outside Koloq, or a tool that generates one, reads to call them.

1. **The package needs `schemas = true`** in its `[package]` (2.2): the document is made from
   its schema files (9.13). Without the key: `openrpc: <name> writes no schema files: add
   schemas = true to [package] of its koloq.toml`.
2. **It builds the package** (as `build`, `--profile` choosing the profile), then reads the
   schema files of its own library (`target/<profile>/schema/`), not those of its
   dependencies. A package that exports no actor interface gets `warning: <name>: it
   exports no actor interface: no OpenRPC document`, status 0, and no file. In a
   workspace, `-p <member>` names the package.
3. **It writes** `target/<profile>/openrpc.json`, or the file `-o/--output` names, and prints
   `Wrote <file>`.
4. **The document** follows OpenRPC **1.3.2**, one per package, indented by two spaces:
   - `info`: `title` the package's name, `version` its version, `description` its
     `description` followed by a paragraph saying how a method is called: *Each method is
     named <interface>#<message>: a caller replaces the interface by the URL of an actor
     that implements it, known when the application is deployed (<URL>#<message>). A
     method without result is a message sent without waiting for an answer.*
   - `methods`: one per message of each interface, in the order of the schema files and of
     their messages; a signal is not a method (it arrives by `bus.signal`).
5. **A method**:
   - `name`: `<interface>#<message>` (`media.Player#play`), the interface qualified by its
     module; the bridge expects `<URL>#<message>`, the URL of an
     actor being known only at deployment;
   - `summary`: the first paragraph of the message's description; `description`, the whole
     description, when it has more than one paragraph;
   - `paramStructure`: `"by-name"`;
   - `params`: one content descriptor per parameter, in order: `name`, `required` (as the
     schema file says), `schema` (its JSON schema, 9.13 rule 4);
   - `result`: `{"name": "result", "schema": …}`; absent for a message that returns
     nothing, which OpenRPC calls a notification;
   - `x-koloq-read-only`, `x-koloq-destructive`, `x-koloq-may-repeat`: the marks of its
     `@effect` tag (`may-repeat`: doing it again is safe, a caller may retry it).

**Tested by** `T/pack` (`test_openrpc_document`: the file, `-o`, a package without
`schemas`), `NT/sbom_openrpc_test.kq` (the methods, a notification, the marks).


## 6.36 `koloq policy check`

```
koloq policy check [--policy <file>]... [--deny-warnings] [--json] [global options]
```

The lock judged by the `[packages]` of the policies (2.18), for a CI.

1. **What it checks**: the policies of the package and of the machine (2.17) and those of
   `--policy` (repeatable), read and valid; the lock up to date with the first ones (2.17
   rule 5); then every package of the lock against their `[packages]`, `when` changing
   nothing. It resolves against the lock only, compiles nothing and writes nothing. A missing
   lock is an error: `no koloq.lock: run koloq lock`.
2. **The code** (`[code]`) is not checked here: `kqc` checks it at each build. A CI that wants
   both runs `koloq build` and `koloq policy check`.
3. **Without a policy**: `policy check: no policy applies`, status 0.
4. **What it writes**: each refusal and warning (2.18 rule 4) on the standard error, then the
   count on the standard output: `policy check: 42 package(s) checked, no problem`, or
   `policy check: 42 package(s) checked, 2 refused, 1 warning`.
5. **`--json`** writes one object on the standard output instead: `{"checked": 42, "refused":
   [...], "warnings": [...]}`, each entry with `policy`, `family` (`licenses`, `bans`,
   `sources`, `signers`, `duplicates`, `yanked`), `package`, `version`, `reason`, `path` (the
   path in the graph) and `help`.
6. **`--deny-warnings`** counts a warning as a refusal.
7. **Status** (1.5): 0 without a refusal (warnings without `--deny-warnings`, or no policy); 1
   with a refusal, or when the check cannot be made (a policy that does not read, a missing or
   stale lock, a download that fails); 2 for a command line that does not read.

**Tested by** `T/packages_policy`.
