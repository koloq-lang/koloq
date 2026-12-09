# `koloq` specification

**Status: written.** This specification defines what `koloq`
does: its commands and the order of their steps, the files it reads and writes, how it
chooses versions, and what it guarantees. The user guide, appendix G, teaches the same
tool by example; where the two disagree, this specification is right.

The implementation is the native `koloq` (`toolchain/tools/koloq`, library
`kqtc.pkg`).

| # | Chapter | Status |
|---|---|---|
| 1 | [Concepts and conventions](01-concepts.md): packages, workspaces, the project root, global options, output and exit statuses | written |
| 2 | [The manifest, `koloq.toml`](02-manifest.md) | written; `[env.<NAME>]` (2.15) and `[indexes]` (2.16) implemented |
| 3 | [Versions and resolution](03-resolution.md): requirements, choosing a version, patches, features | written |
| 4 | [The lock, `koloq.lock`](04-lock.md) | written |
| 5 | [Sources, store and checksums](05-sources.md): path, git and index sources, the global store, `kqsum2`, offline mode; several indexes, downloading, credentials, signatures required, the official index | written; 5.4 to 5.10 implemented, of 5.10 `koloq`'s part (the official index's automation is the organisation's), publishing without a token (5.10 rule 10) described, not implemented |
| 6 | [Commands](06-commands.md): each command, its options, its steps, its outputs and errors | written; running and installing are `kqapp`'s |
| 7 | [Environment](07-environment.md): environment variables, the target directory, `runtime/`, `~/.koloq/config.toml` | written |
| 8 | [The test cases, `tests/cases.toml`](08-test-cases.md): references, cases, their keys, how they run, statuses, errors | written |
| 9 | [Built packages, `.kqp`](09-kqp.md): what `koloq pack` makes, its format, the ABI identity, how a dependency or a tool uses one, how a program of one runs | draft; implemented |

**The official index** (5.10) is `https://index.koloq.org/`, with a staging index first
(`https://index-staging.koloq.org/`, in service): the paths of crates.io and `names`,
`license` required, never deleted. `koloq` takes it as the default behind a switch until it
opens.

**Applications are `kqapp`'s** ([its specification](../kqapp/README.md)): running and
installing a built package — `run --kqp` (6.12.2), `install`, `uninstall`, `upgrade` (6.28
to 6.30), `verify` of an archive and the rules of a run (9.12) — each of these sections a
note pointing at `kqapp`. `koloq` is the development tool: checking a built package against
its sources is `verify-build` (6.26) and `index check --verify-build` (6.31).

Each section says what is implemented, with its tests and the deviations left.
