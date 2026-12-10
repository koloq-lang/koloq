---
name: koloq-app
description: Install, run, list, update, uninstall and verify a Koloq application (a built package, .kqp, that has a program) with kqapp — from a file, an https or ssh URL, a delivery folder over SSH, a GitHub release or a package index — on a machine that has only the Koloq runtime (kqvm, kqapp). Use this whenever asked to run or install someone's .kqp, try a published Koloq program, set up its environment variables, configure a private index or credentials for installing, check who signed an archive, or debug why an installed Koloq command does not start. Not for building or publishing packages (that is koloq-pkg).
---

# Installing and running Koloq applications with kqapp

`kqapp` installs and runs **applications**: `.kqp` archives whose package has a program
(`targets` with `kqx`). It compiles nothing, needs no project, no `kqc`, no `koloq`. A
library `.kqp` is refused (it is a dependency, for `koloq`: see **koloq-pkg**).

Full reference: the guide's appendix J, `doc/lang/guide/appendix-j-kqapp.html` in the toolchain's
documentation (`$KOLOQ_STD_DOC`). `kqapp` is in the toolchain's `bin/` beside `kqvm`; the
environment: see **koloq-project**.

## Naming an application

| Form | Trust |
|---|---|
| `./zlog-1.4.0.kqp` (a file) | its SHA-256 is printed |
| `https://h/zlog-1.4.0.kqp` | `--checksum sha256:…` or `--signer ed25519:…` required |
| `ssh://[user@]host[:port]/path/zlog-1.4.0.kqp` (`/~/` the remote home) | the same; copied with the system's `sftp`, pinned |
| `ssh://host/path/zlog/` (ends with `/`: a delivery folder) | **`--signer` required, `--checksum` refused**; floating: `update` follows it (below) |
| `oci://<registry>/<repository>:<version>` (`@sha256:…` too) | `--checksum` or `--signer` required; pinned; the build of the runtime and `--profile` is taken; logged in by `docker login` or `[auth."<registry>"]` with `username` |
| `oci-layout:<dir>:<name>-<version>` (an OCI layout on disk) | as a file; read offline |
| `github:<owner>/<repo>[@<tag>]` | `--checksum` or `--signer` required; the latest release without a tag |
| `zlog`, `zlog@1.4`, `zlog@=1.4.0` | the index's checksum; `--index <name \| url>`, else `KOLOQ_INDEX_URL`, else the official index |

From an index: the highest non-yanked version satisfying the requirement whose `.kqp`
has the runtime's ABI identity (`kqvm --abi`) and the profile (`--profile`, default
`release`).

From a delivery folder (guide J.4): the folder is listed with `sftp`; its
archives named as `koloq pack` names them (`zlog-1.5.0.kqp`, `zlog-1.5.0-debug.kqp`) of
the package and profile, highest version first, are downloaded one by one until one is built
for the runtime (the archive says it, not its name); it must be signed by `--signer`.
Several packages in the folder: `--package <name>` (refused otherwise, and with any other
form). `install.toml` keeps the folder as `origin`, `profile` and `signer`; `update`
takes only a higher version, signed by the same key (a new key: `install <folder> --signer
<new> --force`). No yanked, no requirement, no `search`, and `list` does not read the
folder; to go back, install a file of it, pinned, with `--force`. Publishing to it:
`koloq pack --sign <key> -d /srv/dist/zlog/`.

## Commands

Global options (before or after the command): `--home <dir>` (downloads, default
`KOLOQ_HOME`, `~/.koloq`), `--index <name | url>`, `--offline`, `-v`.

| Command | Does | Watch out for |
|---|---|---|
| `kqapp run <app> [-- <args>]` | Run a program once from the home's copy of the archive | `--program` when several; `--env N=V`, `--env-file F`, `--secret N=<ref>`, `--data D` / `--temp-data`, `--heap-size`, `--stack-size`, `--workers`; `--print [--json]` shows the launch (editors, debuggers) with secrets as `<secret>` |
| `kqapp install <app>` | Copy its `bin/` to `<root>/installs/<name>/<version>-<h>/` and write launchers `<root>/bin/<program>` | `<root>`: `--root`, `KOLOQ_INSTALL_ROOT`, `~/.koloq` (not `KOLOQ_HOME`); `--env` values are written into the launcher — **never a secret**: `--secret N=<ref>` writes a reference the launcher resolves; `--force` to reinstall, take a program from another package, or trust a new signer |
| `kqapp list [--json]` | Installed applications, newer versions, a runtime that changed | `(pinned)` for a file / URL / tag origin; a folder or a `github:` origin without a tag shows neither `(pinned)` nor a newer version |
| `kqapp update [<name>…]` | Highest version of the same origin for this runtime | keeps settings and programs; same signer unless `--force`; switches only once the new one is checked; no rollback: `install name@=X.Y.Z --force` |
| `kqapp uninstall <name>…` | Remove launchers and installation | data (`appdata`) are kept |
| `kqapp verify <file.kqp> [--signer K] [--json]` | Files, signature and bill of materials (`SBOM: …`, checked against the graph) checked; says whether it is an application and which runtime it is for; `kqapp info <app> --sbom` prints the bill (CycloneDX) whole; `--json`: one object (`ok`, `signer`, `programs`, `runs_here`, `problems`…), filled even when a check fails | rebuilding from sources is `koloq verify-build` |
| `kqapp search [<pattern>] [--all] [--json]` | The applications of the index for this runtime: `name  version  description` | reads `names` then each match's file (at most 50: else a longer pattern); libraries and other runtimes counted, `--all` shows them; matches names only |
| `kqapp info <app> [--json]` | Before installing: the versions (for this runtime, another ABI, yanked), the description, programs, declared variables and C libraries | from an index, reads `<name>.toml` and downloads the selected archive |

## What a run does

From the caller's environment: removes `KOLOQ_RESOURCE_PATH`, `KOLOQ_RUNTIME_DIR`,
`KOLOQ_RUNTIME_CONFIG`, `KOLOQ_LIB_DIR`; leaves `KOLOQ_STD_LIB` (the VM finds its data) and
`KOLOQ_DATA_HOME`; adds `--env-file` then `--env`; applies the defaults the archive
declares (`[[env]]`), then stops on a missing required variable:
`notes 1.0.0: needs DATABASE_URL (…): set it, or --env DATABASE_URL=…`. The VM gets `-l
<bin>` and `--dynlib-allow` for its `.kqd`. C libraries are checked, never installed.
A launcher is a `sh` script (`.cmd` on Windows) that execs `kqvm` itself: `kqapp` is not
involved at each start. It takes the `kqvm` of the `PATH` at each start (`kqvm.exe` for the
`.cmd`); none: `<program>: no kqvm on PATH: install the Koloq runtime`, status 127 (the
terminal has no Koloq environment: put the runtime's `bin` on the `PATH`).

## Secrets by reference

A variable declared `secret` is never shown nor written. `--secret NAME=<reference>`
(`run`, `install`; repeatable) says where it is found; only the reference is kept
(`install.toml` `[secrets]`, the launcher), resolved at each start **unless the caller's
environment already has the variable**:

| Reference | Value |
|---|---|
| `env:OTHER` | another variable |
| `file:~/.secrets/db` | the file, one final line ending dropped; refused unless mode 0600-like (no group/other bits) |
| `command:op read op://v/i/f` | the command's stdout (`sh -c`, stdin closed), one final line ending dropped; non-zero status or empty output fails |

A failure stops the run (status 1) naming the variable and the form only:
`notes 1.0.0: DATABASE_URL (secret) not found: not in the environment, and the command of
its reference failed (status 2)`. A malformed reference is never quoted (`--secret X: not
a reference: …`); a name not declared `secret` is refused (`give it with --env`).
`--print` shows `<secret: command>` without resolving. `update` keeps references;
`install --force` replaces them. Windows `.cmd`: first line only, no permission check.
The VS Code extension still asks for secrets at each run.

## Indexes and credentials

`~/.koloq/config.toml` (shared with koloq; never a token in it):

```toml
[index.acme]
url  = "https://git.acme.com/platform/koloq-index.git"      # koloq publishes there, with git
http = "https://git.acme.com/platform/koloq-index/-/raw/main/"  # kqapp reads from there
require-signature = true
signers = ["ed25519:3f9c…"]

[auth."git.acme.com"]
token-env = "ACME_TOKEN"        # or token-command = [...], or netrc = true
```

GitHub's token: `GH_TOKEN`, `GITHUB_TOKEN`, else `gh auth token`. Downloads: HTTPS, or SSH for
an `ssh://` URL (`sftp -b -`, `BatchMode=yes`: a key or the agent, a host key already known;
`KOLOQ_SSH_TIMEOUT`, `KOLOQ_SFTP` names a stand-in client; size asked before the copy),
`KOLOQ_HTTP_TIMEOUT`, `KOLOQ_MAX_DOWNLOAD` (default `1G`), `KOLOQ_MAX_UNPACKED` (what an archive may unpack to, default `4G`), `HTTPS_PROXY` (`http://`
proxies only).

## The index without git (guide J.6)

kqapp reads `<name>.toml` under the index's **base**, never clones it:
- `--index https://github.com/<owner>/<repo>`: GitHub's raw files, or with a token the
  API (`/repos/<o>/<r>/contents/<file>`, a private index);
- `[index.<name>] http = "https://…/"` in config.toml (GitLab `…/-/raw/<branch>/`, Gitea
  `…/raw/branch/<branch>/`, a static site), `--index <name>`; `--index https://…/` direct;
- a directory of the index's files (a checkout), for an air-gapped machine and the tests;
- `[index.<name>] ssh = "ssh://…/"` (a checkout on a machine reached over SSH, kept at the
  branch's head by a `post-receive` hook), or `--index ssh://…/`: the files read with `sftp`,
  cached under `<home>/app-index/ssh/<host>/…`, no ETag; a table has `http` or `ssh`, not
  both; an `ssh://…/x.git` is refused (a repository, not its files); install.toml records
  the base as `ssh`;
- a `.git` URL without `http` is refused with how to give its address.
Files are kept in `<home>/app-index/<host>/<path>/` with their `ETag` (`If-None-Match`
next time); `--offline` reads them only. Policy (`require-signature`, `signers`): the
config.toml table named, or whose `url`/`http`/`ssh` is the URL given.

## Known gaps

- `search` matches names, not descriptions; at most 50 files read.
- The Windows `.cmd` launcher checks required variables only (no ABI, no types).
- An installation made by an older toolchain's `koloq install` is not converted: install it
  again with `kqapp`.
