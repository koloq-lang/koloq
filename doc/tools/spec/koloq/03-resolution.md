# 3. Versions and resolution

**Status: written.**

Resolution turns the dependencies a project declares into a **graph**: one version of
each package, with its source, its content and its own dependencies. On the first
resolution, an index dependency gets **the highest published, non-yanked version that
satisfies every requirement** on it (3.3 rule 3.4, 3.4, 5.4); from then on the lock pins
that version as long as it satisfies the requirements, and `update` moves it (4.2, 6.6).

Tests named `T/…` are the programs of `tests/pkg/programs/` (`T/cli` is
`tests/pkg/programs/cli.kq`); tests named `NT/…` in `toolchain/tests/pkg/`.

## 3.1 Versions and ranges

1. **A version** is a SemVer 2.0.0 version: `MAJOR.MINOR.PATCH`, without leading zeros,
   each number at most 2^64 − 1; then optionally `-` and dot-separated pre-release
   identifiers; then optionally `+` and build metadata. No `v` prefix, no partial
   version.
2. **Precedence** is that of SemVer: the three numbers in turn; a version without
   pre-release above one with; pre-release identifiers one by one, numeric ones
   numerically and below alphanumeric ones, a shorter list lower. **Build metadata is
   ignored** by every comparison, equality included.
3. **A range** (`[toolchain].required`, `[native]`) is a list of comparators separated by
   `,`, all of which must hold; a comparator is `>=`, `<=`, `>`, `<` or `=` (the default)
   followed by a version, partial versions padded with zeros. There is no `^`, `~` or
   `||`. **A pre-release satisfies a range by its precedence alone** — unlike npm, a
   range need not name a pre-release to accept one: the toolchain `1.0.0-alpha.1`
   satisfies `>=0.1.0`, not `>=1.0.0` (an alpha comes before its release), and also
   `<1.0.0`, for the same reason.
4. **The toolchain's identity** — in the store's build paths (5.2), a build's
   fingerprint (6.11) and the environment id (6.19) — is its version **without build
   metadata** (`1.0.0-alpha.1` for `1.0.0-alpha.1+b7.dev`): a new build of the same
   version neither rebuilds nor changes the id. Messages show the full version.

*(tested by `NT/versions_test.kq`)*

## 3.2 Requirements

1. A dependency on the package index states a **requirement**: a bare version of one to
   three numbers (`"1"`, `"1.2"`, `"1.2.3"`), without operator, pre-release or build part.
2. A version satisfies the requirement `M.m.p` when its major number is `M` and it is not
   lower than `M.m.p`: `"1.2"` accepts `1.2.0` up to, not including, `2.0.0`; `"0.2"`
   accepts `0.2.0` up to `1.0.0`. A pre-release that is not lower satisfies it too.
3. **A pseudo-version** names a commit that no tag names: `0.0.0-<UTC time of the commit,
   %Y%m%d%H%M%S>-<12 first hex digits of the commit>`. It is lower than any released
   version.

*(tested by `NT/versions_test.kq`)*

## 3.3 The algorithm

Inputs: the root manifest, the existing lock if any (4.2), the features requested, the
index, whether the run is offline, and whether the root's test dependencies are included
(always, when a command resolves the project: 4.3.3).

1. With `--offline` and a lock, the store is first seeded from `vendor/` (6.17).
2. The root's features are activated (3.5).
3. The dependencies of the root (and its test dependencies, if included) are visited
   breadth-first, in the order of the manifests. For each dependency:
   1. an optional one that no feature enabled is skipped;
   2. the features it asks for are added to that package's set;
   3. a `[patch]` of the root replaces its source (3.6);
   4. its source is chosen: an index dependency that the lock pins to a version still
      satisfying the requirement keeps the locked source, without reading the index;
      otherwise a git or path source as declared; otherwise the index chooses the
      highest published version that satisfies the requirement (5.4);
   5. the source is materialized (5.2): checked against the lock's checksum when the lock
      names the same source, or the index's;
   6. if the package is already selected, the two must be compatible (3.4); the higher
      version wins; if the version is not higher but the features grew, the package's
      dependencies are visited again with them;
   7. a newly selected package must have a `koloq.toml` declaring the expected name, and
      a version equal to its git tag's; its dependencies (not its test dependencies) are
      then visited.
4. A `[patch]` that names no package of the graph is a warning, not an error.

The result is a graph of one version per name, each with its source, its commit (git),
its checksum and its direct dependencies. The tools are resolved apart, one graph each
(3.8). **It holds only the packages reachable from
the root through the versions chosen**: when a higher version replaces a package, what
only the replaced version needed is dropped.

*(tested by `T/reproducibility` --
`test_the_dependencies_of_a_replaced_version_are_dropped` for the dropping --,
`NT/mvs_test.kq`)*

## 3.4 Conflicts

1. **Two sources.** A package reached through two different sources is an error:
   `<name>: required from two different sources: '<a>' and '<b>'`. Two git sources are
   the same when their URL (as written) and subdirectory are; two path sources when they
   name the same directory. The tag, commit or branch does not matter: the higher
   version wins. A `path` of a git package (5.3 rule 5) is a git source: a package of the
   same repository and directory reached by a tag is the same package.
2. **Two major versions.** Two versions of different majors are an error: one major of a
   package per graph.

## 3.5 Features

1. The features of a package are those requested (`--features` for the root, `features =
   […]` of each dependent for a dependency), plus `default` when declared, then expanded:
   a feature enables the entries it lists, `dep:<name>` enables the optional dependency
   `<name>`. An unknown feature is an error.
2. The features asked of a package by several dependents add up.

*(tested by `NT/features_test.kq`)*

## 3.6 Patches

A `[patch]` entry of the root replaces the source of a package everywhere in the graph; a
relative path is taken from the root. When a dependent requires a version from the
index, the patched package's version must satisfy that requirement.

*(tested by `T/patch`)*

## 3.7 Workspaces

The members of a workspace are resolved together: as dependencies, by path, of a root
that has the workspace root's own dependencies. With `-p`, the features requested go to
that member. One lock records the whole workspace (4.1).

*(tested by `NT/workspace_test.kq`)*

## 3.8 Tools

The tools of the project (2.14) — those of the root package, of each member and of a
virtual root — are resolved by every command that resolves the project, as the test
dependencies are (4.3), each in **a graph of its own**.

1. **One tool per name in the project.** The entries of one name, in the packages that
   declare it, make one tool: their sources must be the same (3.4 rule 1), the higher
   version wins, their features add up. An error of a tool's resolution is prefixed with
   it: `tool kqgen: kqgen: required from two different sources: '<a>' and '<b>'`; a tool
   whose package builds no program is refused (2.14 rule 1).
2. **Its graph.** The tool's package is the root of its graph, resolved by 3.3 from its
   own `[dependencies]` (not its test dependencies, nor its tools), with the features
   asked of it and its `default`. The conflicts of 3.4 apply inside that graph only.
   The project's `[patch]` does not apply to it, nor does the tool's own.
3. **Isolation.** The graphs do not constrain one another: a package may be at one
   version in the project's graph and at another in a tool's, or in two tools'. A tool
   is a program, which embeds its static libraries; its versions never move the
   project's.
4. Against a lock, a tool keeps its locked version and its graph its locked packages, as
   3.3 rule 3.4 keeps a dependency's; `update` moves them (6.6).

*(tested by `T/tools`)*
