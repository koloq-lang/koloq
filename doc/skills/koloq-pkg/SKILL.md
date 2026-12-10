---
name: koloq-pkg
description: Manage a Koloq package's manifest and dependencies with koloq - koloq.toml, adding or removing git, path, registry and test dependencies, koloq.lock and --locked, update, workspaces, the dependency tree, generated documentation, packing and releasing. Use when a dependency is added or fails to resolve, when koloq.toml or koloq.lock changes, or when working in a workspace.
---

# Packages and dependencies

## 1. The manifest

```toml
[package]
name = "myapp"
version = "0.1.0"           # the package's own version, not the toolchain's
edition = 1
language = "kq"
targets = ["kqx", "kqs"]    # executable and library; tests need "kqs"

[resolution]
allow_global_libs = false

[dependencies]
# added by `koloq add`, see below

[compile]
warn-doc = "strict"         # optional: doc comments checked as warnings
```

Every key is in `doc/lang/guide/appendix-g-koloq.html`. Edit `koloq.toml` by hand only for
what `koloq add` and `remove` do not cover, and run `koloq lock` afterwards.

## 2. Dependencies

```bash
koloq add semver@1.2                      # from the package index
koloq add mylib --path ../mylib           # a local package
koloq add mylib --git https://... --tag v1.0.0
koloq add zlog --kqp ssh://build-01/srv/dist/zlog-1.4.0.kqp --checksum sha256:...   # a built package, over SSH (your keys, sftp)
koloq add zlog --kqp oci://ghcr.io/acme/zlog:1.4.0 --checksum sha256:...         # from an OCI registry (docker login, or [auth] with username)
koloq add fixture --path ../fixture --test   # for the tests only
koloq remove mylib
koloq tree                                # what resolved, and from where
koloq why mylib                           # who needs it
```

`add` and `remove` re-lock. `koloq update` is the **only** command that raises versions; a
build never does. The standard library is not a dependency: it comes with the toolchain.

Before using a dependency, read its API instead of guessing it: `koloq doc` writes the
documentation into `target/doc/`; `koloq doc --deps --format md` documents every
package of the resolved graph, in Markdown an agent reads easily.

## 3. The lock

- `koloq.lock` records exactly what resolved, with checksums. Commit it; never edit it.
- `koloq build --locked` fails instead of changing the lock: the CI gate. A path
  dependency's checksum covers its sources, so changing them changes the lock: run
  `koloq lock` and commit the result with the change.
- A conflict in `koloq.lock` after a merge: take either side, then `koloq lock`; do not merge
  it by hand.

## 4. Workspaces

```toml
[workspace]
members = ["core", "cli", "server"]
```

One lock at the root for all members. A command in a member's directory acts on it; at the
root it acts on all, except `koloq test`, which asks `-p <member>`. Members depend on each
other by path.

## 5. Data, resources, tools

- A program's files belong in the user's data directories, through the `appdata` module,
  never next to the executable or in the current directory. `koloq run` and `koloq test`
  point them at `target/.../data` (`KOLOQ_DATA_HOME`).
- Files the program ships (templates, translations) are resources (`resources` module,
  guide 126).
- `[tool-dependencies]` declares tools a package runs; `koloq exec <tool>` runs them.

## 6. Publishing

`koloq release` bumps the version, re-locks, commits and tags, after the checks and tests;
`koloq pack` builds the `.kqp`; `koloq publish` sends a tag to the index. These change
history or publish: **only when the user asks**, after showing what will be published.
A package exporting an `actor interface`: `publish` refuses a version whose messages and
signals changed without the version that says so (gone or changed: major; added: minor);
`koloq contract check` says beforehand which version the change needs; `--against <version>`
(also on `publish`) compares with another published version when the one before no longer
builds.
`koloq openrpc` writes the OpenRPC document of the actor interfaces (needs `schemas = true`);
every `.kqp` carries its bill of materials, `sbom.cdx.json` (CycloneDX).
For a delivery folder that `kqapp` follows over SSH, without an index: `koloq pack --sign
<key> -d <folder>`, each version signed by the same key (`koloq key new <file>` once),
whose public key is given once to `kqapp install ssh://host/<folder>/ --signer ed25519:…`
(**koloq-app**).
To an OCI registry (beside container images): `koloq publish --kqp <file> --upload
oci://<registry>/<repository>` (no tag: the tag is the version; the index records
`oci://…:<version>`); without a network, `koloq pack --oci-layout <dir>` writes an OCI
layout that `oci-layout:<dir>:<name>-<version>` names.

## 7. These skills, for other agents

`koloq skills install --project` links the toolchain's skills into the project's `.claude/skills/`
and `.agents/skills/`, and writes `CLAUDE.md`, `AGENTS.md` and `.mcp.json` (the server
`koloq-mcp`) when they do not exist; `koloq skills check` says when they no longer match the
installed toolchain (`koloq env doctor` too). It writes in the project: **only when the user asks**.
