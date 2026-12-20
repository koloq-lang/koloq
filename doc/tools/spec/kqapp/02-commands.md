# 2. Commands

**Status: implemented, `--secret` (2.2, 2.3, 3.5) included (`T/kqp_run`,
`T/kqp_install`), and a delivery folder over SSH (2.1 rule 6, `T/app_ssh`).** `run`, `install`, `list`, `update`, `uninstall` and `verify` are
the commands that the `koloq` sections on running and installing a built package refer to
(`koloq` 6.12.2, 6.28 to 6.30, 6.26 rules 1 and 2); `info` and `search` describe an
application. `kqapp` without a command prints its help on standard output, with status 1.

## 2.1 What names an application

Every command that takes an application takes it in one of these forms:

| Form | Example | Trust |
|---|---|---|
| a file | `../dist/zlog-1.4.0.kqp` | its `sha256` is printed |
| an `https://` URL | `https://h/zlog-1.4.0.kqp` | `--checksum` or `--signer` required |
| an `ssh://` URL | `ssh://build-01/srv/dist/zlog-1.4.0.kqp` | `--checksum` or `--signer` required |
| a delivery folder, `ssh://…/` | `ssh://build-01/srv/dist/zlog/` | `--signer` required (rule 6) |
| an `oci://` address | `oci://ghcr.io/acme/zlog:1.4.0` | `--checksum` or `--signer` required |
| an OCI layout on disk | `oci-layout:/srv/offline/koloq:zlog-1.4.0` | its `sha256` is printed |
| `github:<owner>/<repo>[@<tag>]` | `github:acme/zlog@v1.4.0` | `--checksum` or `--signer` required |
| `<name>[@<requirement>]` of an index | `zlog`, `zlog@1.4`, with `--index acme` | the index's (`koloq` 5.4, 5.9) |

1. An URL of a file (`https://`, `ssh://`, `oci://`) or a `github:` form without `--checksum` nor
   `--signer` is refused: `https://…: give its --checksum or its --signer: an application
   runs code on this machine`. A folder takes its `--signer` only (rule 6).
2. **`github:`**: the release of `<tag>`, else the latest that is neither a draft nor a
   pre-release (as the API's `releases/latest` gives it); its asset ending in
   `-<version>.kqp` (`-<version>-<profile>.kqp` with `--profile`), `<version>` being the
   tag's without its `v`; none or several is an error listing the release's `.kqp` assets.
   Downloaded through the API with the GitHub credentials (`koloq` 5.8 rule 2).
3. **An index** (chapter 4): the requirement is that of `koloq` 3.2 (`1.4`: the same major,
   at least 1.4.0), or `=<version>` for that version only; none, any version. Among the
   versions that satisfy it, are not yanked, and have a built package of the runtime's
   ABI identity and of the profile (`release` unless `--profile`), the highest. None is an
   error naming why: `zlog@1.4: no version with a .kqp for koloq-1.0.0-beta.2 (1.4.0 is
   for koloq-1.0.0-beta.1)`. The archive taken must be an application (1.1 rule 2),
   checked once downloaded.
4. **Fetching**: into the home's `kqp/` (1.3), downloaded as `koloq` 5.7 says (HTTPS, or SSH
   for an `ssh://` URL by `koloq` 5.7 rule 10, time and size limits, retries, the `urls` of
   an index in order, proxy), checked (`koloq`
   9.2 rule 4, 9.7) and held to the signer the machine requires for its index (`koloq`
   5.9). Offline, only what the home holds.
5. **The program**: `--program`, else the only one of `[package].programs`; several
   without `--program` is an error naming them.
6. **A delivery folder**: an `ssh://[<user>@]<host>[:<port>]/<path>/` URL, ending with `/`
   (`ssh://h/~/dist/` is a folder of the remote home), names a folder of archives named as
   `koloq pack` names them (`<name>-<version>.kqp`, `<name>-<version>-<profile>.kqp`,
   `koloq` 9.6 rule 1), of one package or several; its other files are ignored. It is read
   over SSH as an `ssh://` file is (`koloq` 5.7 rule 10: the system's `sftp` in batch
   mode, a key or the SSH agent, `KOLOQ_SSH_TIMEOUT`, the size limit before any copy, no
   retry); `--offline` refuses it.
   - **The package**: a folder of one package needs no name. A folder of several needs
     `--package <name>`, else `ssh://build-01/srv/dist/: a folder of several packages
     (zlog, zlog-tools): name one with --package`; a name it does not hold: `…: no nope
     .kqp (the folder holds zlog, zlog-tools)`. `--package` with another form is refused
     (`--package: for a folder, ssh://<host>/<path>/`); the URL takes no `#` fragment.
   - **The version**: the folder is listed (`ls`); among the archives of the package and
     of the profile (`release` unless `--profile`), from the highest version down, each
     is downloaded and checked until one is built for the runtime's ABI identity: the
     archive says it, its name does not. One whose `kqp.toml` names another profile is
     passed over (a release's prerelease, `zlog-1.5.0-rc.1.kqp`, reads like a profile);
     one that is not the package and version its name says is an error. None: `ssh://build-01/srv/dist/zlog/: no zlog
     .kqp for koloq-1.0.0-beta.5 (1.5.0 is for koloq-1.0.0-beta.4)`. A folder with no
     archive: `…: no .kqp in this folder` (`no debug .kqp in this folder` for the
     profile); a folder that does not exist: `…: no such folder`.
   - **The trust**: `--signer` is required (`ssh://…/: give its --signer: a folder brings
     new versions, and a signer holds for them all (a --checksum, for one archive only)`)
     and `--checksum` is refused (`…: --checksum names one archive, not a folder: give its
     --signer alone`), as for `github:` without a tag (2.5 rule 2). The archive chosen,
     not signed or signed by another key, is refused: `zlog 1.5.0
     (ssh://…/zlog-1.5.0.kqp): signed by ed25519:…, but ed25519:… is expected: if the
     publisher changed their key, kqapp install ssh://…/ --signer <their key> --force
     trusts the new one`. SSH authenticates the machine, not the archive's author: the
     host is not trusted.
   - **The limits**: without an index, no `yanked`, no requirement (`zlog@1.4`), no
     `search`. The folder chooses the version: its newest for the runtime. To go back,
     install a file of the folder, pinned: `kqapp install
     ssh://build-01/srv/dist/zlog/zlog-1.4.0.kqp --signer ed25519:… --force`.

## 2.2 `kqapp run`

```
kqapp run <application> [--program <p>] [--profile <p>] [--package <name>]
          [--checksum sha256:<hex>] [--signer ed25519:<hex>]
          [--env NAME=VALUE]… [--env-file <file>] [--secret NAME=<reference>]…
          [--data <dir> | --temp-data] [--heap-size <size>] [--stack-size <size>] [--workers <n>]
          [--print [--json]] [global options] [--] [program arguments…]
```

Runs a program of an application once, with nothing installed and nothing compiled.

1. The first argument after `<application>` that is not an option of `kqapp` begins the
   program's arguments; everything after it, options included, goes to the program. `--`
   ends the options explicitly.
2. `<application>`, fetching, trust and the program: 2.1.
3. **The run**: chapter 3, `<dir>` being the home's unpacked entry's `bin/`. `--env`,
   `--env-file`, `--secret` (3.5), `--data`, `--temp-data` (3.4), `--heap-size`, `--stack-size`,
   `--workers` (3.6). `--data` and `--temp-data` given together: `--data` is taken,
   `--temp-data` ignored.
4. **`--print`** fetches and checks as above, then writes on standard output how it would
   run the program, and does not run it; the status is 0. It is for an editor or a
   debugger that starts the program itself.
   - alone, one line: a POSIX shell command; when the caller has variables 3.4 step 1
     removes, it begins with `env -u <NAME>…`; then the variables `kqapp` sets as
     `NAME=value` assignments sorted by name (a secret written `<secret>`; a secret that
     only a reference gives is not resolved and written `<secret: env>`, `<secret: file>`
     or `<secret: command>`), then the
     command line. Each value and each word is quoted for a POSIX shell: written as it
     is when it is made only of ASCII letters, digits and `_@%+=:,./-`, `''` when it is
     empty, else between single quotes, each `'` in it written `'"'"'`;
   - with `--json`, an object in JSON indented by two spaces, one key or item a line, an
     empty array written `[]`, the characters outside printable ASCII escaped as
     `\uXXXX`:

     | Key | Value |
     |---|---|
     | `schema_version` | `1` |
     | `vm` | the `kqvm` that runs the program |
     | `vm_args` | the VM's options, before the program (3.6) |
     | `program` | the program's `.kqx` |
     | `args` | the program's arguments |
     | `cwd` | the directory the program runs in |
     | `env` | the variables `kqapp` sets, sorted by name; a secret's value is `<secret>`, or `<secret: env>`, `<secret: file>`, `<secret: command>` when only its reference gives it (not resolved) |
     | `env_remove` | the variables 3.4 step 1 removes that the caller has; the key is written only when there is one |
     | `source_roots` | `{ "<name>": "<the unpacked entry's src/>" }` when the archive has its sources (`pack --with-sources`), else `{}` |

   `--json` without `--print` is an error, reported before anything is fetched.

## 2.3 `kqapp install`

```
kqapp install <application> [--program <p>]… [--profile <p>] [--package <name>]
              [--checksum sha256:<hex>] [--signer ed25519:<hex>]
              [--env NAME=VALUE]… [--env-file <file>] [--secret NAME=<reference>]…
              [--heap-size <size>] [--stack-size <size>] [--workers <n>]
              [--target <target>] [--no-runtime] [--system-libraries]
              [--service [--system] [--account <name>] [--restart on-failure|always]]
              [--force] [--root <dir>] [global options]
```

Installs programs of an application as the user's own commands.

1. **`<application>`**, its fetching and its trust: 2.1.
2. **Where.** `<root>` (1.3 rule 2). An installation is
   `<root>/installs/<name>/<version>-<h>/` (`<h>`: the first 16 hex digits of the
   archive's SHA-256): a **copy** of the archive's `bin/`, as it is, and `install.toml`
   (5.4). It needs nothing of the home afterwards.
3. **The programs**: those of `--program` (repeatable), else all of the application's.
   Each has a launcher `<root>/bin/<program>` (`<program>.exe` and `<program>.launch` on Windows), 3.10.
4. **Conflicts.** A launcher of another package is refused: `zlogcat: already installed by
   zlog-tools 0.3.0: uninstall it, or --force`. Another version of the same package is
   replaced, the former set aside once the new one is in place (2.5 rule 5); the same
   version with the same checksum is not installed again (`zlog 1.4.0 is already
   installed (--force installs it again)` on standard error, status 0) unless `--force`,
   which also changes an installation's configuration. With `--force`, a program another package installed changes hands.
   A file that is not a launcher of `kqapp` (a link, as a toolchain's commands are, or any
   other file) is never replaced, `--force` or not: `kqc: <root>/bin/kqc exists and kqapp
   did not install it: remove it, or install elsewhere (--root)`.
5. **The trust kept.** `install.toml` keeps the archive's signer; a later installation of
   the package must have it, unless `--force`, which prints `note: zlog: now trusting
   ed25519:… (was ed25519:…)`.
6. **The configuration**: `--env`, `--env-file` (read now, not followed later),
   `--heap-size`, `--stack-size`, `--workers` are kept in `install.toml` and written into
   the launchers. A variable declared `secret` is refused there: `--env DATABASE_URL: a
   secret is never written to an installation: give its reference (--secret
   DATABASE_URL=env:…|file:…|command:…), or set it in the environment that runs zlogcat`.
   **`--secret NAME=<reference>`** (3.5) is kept in `install.toml` (`[secrets]`, 5.4)
   and written into the launchers as the reference, never as a value: the launcher
   resolves it at each run. `--secret` names a variable the archive declares `secret`;
   another is refused (`--secret ZLOG_LEVEL: not a secret of zlog 1.4.0: give it with
   --env`), as is a malformed reference (3.5 rule 2). `install` resolves nothing: a
   reference is checked when the program runs.
7. **The checks of chapter 3** (ABI identity, C libraries) are made at installation, and
   the ABI identity again by the launcher at each run. A missing C library is followed by
   the command that installs it, which `--system-libraries` runs (3.8).
8. `install` writes nothing outside `<root>` and the home, and touches neither the `PATH`
   nor the shell's files. When `<root>/bin` is not on the `PATH`: `note: add <root>/bin
   to your PATH`.
9. An origin is **floating** — an index's name and requirement, `github:<owner>/<repo>`
   without a tag, a delivery folder `ssh://…/` (2.1 rule 6) — or **pinned**: an URL of a
   file, a file, a tag. `install.toml` records it (5.4), with a folder's profile.
10. **The Runtime the application brings.** An archive that names its Koloq Runtime
    (`runtime-ref.toml`, `koloq` 9.15) has it installed beside it, unless `--no-runtime`:
    the archive of the first of this machine's targets the reference has
    (`macos-universal` then `macos-<arch>`; `linux-<arch>`, `-musl` under musl;
    `windows-<arch>`; `--target <target>` names another) is downloaded from its source,
    checked against the SHA-256 the signed `.kqp` gives (another is refused: `zlog 1.4.0:
    the Koloq Runtime archive <file> has the SHA-256 <hex>, not the <hex> its .kqp gives:
    refused`), and unpacked into `<root>/runtimes/<build>/` (`<build>` its full version,
    `1.0.0-rc.2+b37`), with `runtime-installed.toml` saying what it came from; `install`
    prints `     Runtime <build> -> <dir>`. A Runtime already there, from an archive of
    that SHA-256, is shared: every application built for it runs on it. One installed
    there from another archive is refused, until `kqapp gc` removes it. The ABI checks of
    chapter 3 are then made against that Runtime's `kqvm`, not the `PATH`'s;
    `install.toml` records its directory (`[toolchain].runtime`, 5.4) and the launchers
    run its `kqvm` (3.1 rule 1). No archive for the targets: `zlog 1.4.0: its Koloq
    Runtime <build> has no archive for <targets> (it has <targets>): --target names
    another`.
11. **`--service`** also registers one of the programs as a service of the system, started
    now and at each start of the session or the machine (2.10). `--system`, `--account`
    and `--restart` go with it: `--system, --account and --restart go with --service`
    otherwise, status 1.

## 2.4 `kqapp list`

```
kqapp list [--json] [--root <dir>] [global options]
```

1. One line per installed package, sorted by name then by installation directory:
   `zlog 1.4.0  zlogcat  (sha256:<first 16 hex digits>…)`, followed by `-> 1.4.3
   available` when an origin of an index has a newer version for the runtime (its index
   read, with `--offline` from the cache only, 4.5; only when a `kqvm` is found),
   `(pinned)` for a pinned origin, and `(toolchain changed: built for koloq-…, this runtime is koloq-…)` when the ABI
   identity no longer matches; then, for a package with a service (2.10), `  service
   <program>: <state> (<manager>, user|system)`, `<state>` one of `running`, `starting`,
   `stopped`, `failed`, `not registered`. A `github:` origin without a tag or a delivery folder,
   floating, gets neither `-> … available` nor `(pinned)`: `list` reads neither the
   releases nor the folder.
2. With `--json`, on standard output, a JSON array indented by two spaces with one object
   per installed package, its keys in this order:

   | Key | Value |
   |---|---|
   | `name`, `version` | the package and the version installed |
   | `sha256` | the archive's SHA-256, in hexadecimal |
   | `signer` | `ed25519:<hex>` when the archive was signed, else `""` |
   | `programs` | the programs installed (their launchers) |
   | `origin` | the application as it was given (5.4) |
   | `index` | for an origin of an index, the index as it was named (5.4 rule 1), else `""` |
   | `abi` | the ABI identity the archive was built for |
   | `dir` | the installation's directory |
   | `available` | the newer version rule 1 shows, `""` when there is none |
   | `abi_ok` | `false` when `abi` is not the runtime's; `true` when it is, or when no `kqvm` is found |
   | `service` | `null`, or for a package with a service (2.10) `{"program", "manager", "level", "restart", "state", "pid"}`: `manager` `launchd`, `systemd` or `windows`, `level` `user` or `system`, `state` as rule 1 shows it, `pid` its process (the launcher's) when it runs, else 0 |
3. Nothing installed: no line (`[]` with `--json`), status 0.
4. An index that cannot be read -- `--offline` and never read on this machine, or
   unreachable -- does not stop the list: its applications are listed without
   `-> … available`, and one line on standard error names it, once:
   `warning: index <name>: <why>: its applications are listed without the updates it has`;
   status 0.

## 2.5 `kqapp update`

```
kqapp update [<name>…] [--force] [--target <target>] [--no-runtime] [--system-libraries]
             [--root <dir>] [global options]
```

Moves installed applications to newer versions.

1. Without a name, every installed package; with names, those. A name not installed is an
   error.
2. For each: its origin read again (2.1, 5.4), with its requirement, keeping the versions
   that are applications built for the runtime's ABI identity. A pinned origin is left as
   it is (`zlog: pinned, not updated (installed from <origin>)`); no newer version:
   `zlog 1.4.3 is up to date`. A `github:` origin without a tag is read again with the
   recorded signer standing for the new archive's checksum; installed without a signer,
   it is skipped: `zlog: installed from github:acme/zlog without a signer: update it with
   kqapp install github:acme/zlog --checksum sha256:… --force`. A delivery folder (2.1
   rule 6) is read again for the package installed, in the profile and with the signer
   recorded (5.4): only the versions above the one installed, built for the runtime; one
   signed by another key stops there, until `kqapp install ssh://…/ --signer <new key>
   --force` trusts it. These messages go to
   standard error, the other packages are updated, and the status stays 0.
3. The configuration (`[run]`, `[secrets]`, `[service]`) and the programs chosen are kept; the data are never
   touched. A service (2.10) is registered again and restarted on the new version.
4. The new archive must have the recorded signer, unless `--force` (2.3 rule 5).
5. **The switch**: the new version is installed beside the old one and checked (with the
   Runtime it brings, 2.3 rule 10), then the launchers are rewritten, then the old one is
   set aside (rule 8). A failure leaves the old one in place, working.
6. **A runtime of a new ABI identity**: the highest version built for it, within the
   origin's requirement; without one, `zlog@1.4: no version with a .kqp for
   koloq-1.0.0-beta.2 yet`, and the installation stays (it does not run with this
   runtime).
7. Nothing is automatic: no check in the background, no silent update.
8. **The versions set aside.** The version an `update` or an `install` replaces moves to
   `<root>/previous/<name>/<n>-<version>-<h>/` with its `install.toml` and the `kqp.toml`
   of its archive, and keeps the Runtime it names: `kqapp rollback` (2.11) takes it back.
   `KOLOQ_KEEP_PREVIOUS` (5.1) versions are kept, 1 by default; past that number the
   oldest are removed; 0 keeps none. `kqapp install zlog@=1.4.0 --force` still installs
   any version again (of a folder, a file of it: 2.1 rule 6).

## 2.6 `kqapp uninstall`

```
kqapp uninstall <name>… [--root <dir>] [global options]
```

Removes the launchers, the installation and the versions set aside (2.5 rule 8) of each
package named; its service (2.10), when it has one, is stopped and removed from the system
first. The Runtime it used stays until `kqapp gc` (2.12). The program's data
(`appdata`, 3.4 step 3) are the user's and are never removed. A name not installed is an
error (`zlog is not installed (kqapp list)`); no name at all is too: `uninstall: which
application? (kqapp list)`, status 1.

## 2.7 `kqapp verify`

```
kqapp verify <file.kqp> [--signer ed25519:<hex>] [--json] [global options]
kqapp verify <export.tar.gz | export.zip> [--signer ed25519:<hex>] [global options]
```

Checks a built package without installing nor running it.

1. Reads and checks the archive (`koloq` 9.2 rule 4): prints `<name> <version> (<profile>,
   <abi>): <n> files, their SHA-256 verified`.
2. Its signature, when it has `kqp.sig`: prints `  signed by ed25519:<hex>`, or the error of
   `koloq` 9.7 rule 4; `--signer` requires that key, and a signature (`not signed`
   otherwise).
3. Whether it is an application (1.1): `  programs: zlogcat` or `  a library, not an
   application`; a library is not an error for `verify`.
4. Whether it runs on this runtime: `  built for koloq-…` and, when it differs from the
   runtime's, `(this runtime is koloq-…)`; not an error either.
4 bis. Its bill of materials (`koloq` 9.14), when `[contents].sbom` names one, after rule 2:
   `  SBOM: <n> components, licenses: MIT, MIT OR Apache-2.0` (the licenses it names, each
   once, sorted; `none declared` when it names none). A bill whose graph differs from
   `[built-with]` is an error naming the first difference: `<name> <version>: its SBOM
   describes another graph than [built-with]: zlog 1.4.0 is not in [built-with]` (or `… is
   not in the SBOM`).
5. Rebuilding it from its sources and comparing is `koloq verify-build`,
   which compiles: not `kqapp`'s.
6. **`--json`**: one object on standard output, in JSON indented by two spaces, instead
   of the lines:

   | Field | Content |
   |---|---|
   | `schema_version` | `1` |
   | `ok` | `true` when the archive, its signature and `--signer` are verified |
   | `name`, `version`, `profile`, `abi` | those of rule 1's line |
   | `files` | the number of files its `kqp.toml` lists |
   | `signer` | `ed25519:<hex>` when its signature is verified, else `""` |
   | `programs` | its programs (rule 3), `[]` for a library |
   | `sbom` | `{components, licenses}` of rule 4 bis; absent when the archive has no bill |
   | `runs_here` | `true` when `abi` is the runtime's (rule 4) |
   | `runtime_abi` | the runtime's ABI, `""` when no `kqvm` is found |
   | `problems` | the error messages of rules 1, 2, 4 bis and `--signer`, `[]` when `ok` |

   What its `kqp.toml` says is given even when a check fails: a refused signature, or
   another `--signer`, still fills `programs` and `runs_here`. Only an archive that cannot
   be read leaves `name`, `version`, `profile`, `abi`, `files` and `programs` empty
   (`""`, `0`, `[]`). The status is that of the text form: `0` when `ok`, else `1`, the
   first problem also on standard error (`kqapp: error: …`). Without `--json`, nothing changes.
7. **An archive of `kqapp export`** (2.13), a file whose name ends with `.tar.gz` or
   `.zip`: every file `export.toml` lists has its SHA-256 and no other file is there
   (`zlog 1.4.0: bin/zlogcat does not have the SHA-256 export.toml gives: the archive was
   changed`, `… is not listed in export.toml`, `… is missing`); it prints `<name>
   <version> for <target> (Koloq Runtime <build>, root <dir>): <n> files, their SHA-256
   verified`, then `  signed by ed25519:<hex>` when `export.sig` verifies (its error
   otherwise) or `  not signed`; `--signer` requires that key. `--json` is for a `.kqp`
   only.

## 2.8 `kqapp info`

```
kqapp info <name>[@<requirement>] [--profile <p>] [--json | --sbom] [global options]
kqapp info <file.kqp | https-url | github:…> [--profile <p>] [--checksum … | --signer …] [--json]
kqapp info <ssh://…/> [--package <name>] [--profile <p>] --signer … [--json]
```

What an application is, before installing it *(`T/app_index`)*.

1. **Of an index**: the package's versions, newest first, each with what it has for this
   runtime: `1.4.3  release  koloq-1.0.0-beta.2  signed ed25519:…`, `1.4.0  (for
   koloq-1.0.0-beta.1)`, `1.3.0  (yanked)`. Read from `<name>.toml`
   (chapter 4); nothing is downloaded for this list.
2. **The version the requirement selects** (2.1 rule 3), described from its `kqp.toml`
   (the archive downloaded into the home, checked): its description (the `[package]
   description` of the archive's `koloq.toml`, `koloq` 9.2, when it has one), its
   programs, the variables its graph declares (`koloq` 9.3 `[[env]]`: name, required,
   secret, type, default, description) and the C libraries it needs (`[native]`, each
   found on this machine or not, with the command that installs a missing one, 3.8 rule
   2: `C library sqlite3 >=3.40: not found on this machine (to install: sudo apt-get
   install -y libsqlite3-0)`; in JSON, its `system` names and `install`, that command or
   `""`).
3. **A file, an URL, `github:`**: rule 2 for that archive (2.1 rules 1 and 2 for its
   trust). **A delivery folder**: the package's versions, newest first, by its archives'
   names (nothing is downloaded for this list), then rule 2 for the one 2.1 rule 6 chooses.
4. With `--json`, a JSON object indented by two spaces, `name`, `versions` (rule 1, each with
   `version`, `yanked`, `profile`, `abi`, `signer`; `[]` for a file, an URL, `github:`;
   of a folder, `abi` and `signer` are `""`, the archives not read),
   and for the selected version `selected` (its version), `description`, `programs`
   (empty: a library), `env` (each `{name, package, description, type, required,
   secret}`, and `default` when it has one; `package` is the package of the graph that
   declares it) and `native` (each `{name, version, found}`, `found` telling whether this
   machine has it). When no version is selected for this runtime, only `name` and
   `versions`.
5. **`--sbom`**: the bill of materials of the version rule 2 selects (`koloq` 9.14), whole,
   alone on standard output (rules 1 and 2's lines are not printed); an archive without one:
   `<name> <version>: its .kqp has no SBOM`.
6. Finding an application by name is `search` (2.9).

## 2.9 `kqapp search`

```
kqapp search [<pattern>] [--all] [--profile <p>] [--json] [global options]
```

*(`T/app_index`)* Finds the applications of an index that run on this runtime, reading
only the index's files (chapter 4).

1. **The names**: `<base>names` (`koloq` 5.4 rule 9), kept as the other files are (4.4);
   with a pattern, those that contain it, ignoring case; without one, all. An index
   without `names` is `search: index <name> has no list of names (koloq index layout
   writes it)`.
2. **At most 50** package files are read: more matching names is `search: 312 names
   match 'a' in index <name>: give a longer pattern`, status 1, nothing else read.
3. **Each package's file** (4.1) gives what is shown: its `[package] description`, and
   among its versions not yanked, the highest that has a `[[versions.kqp]]` of the
   runtime's ABI identity (1.2) and of the profile (`release` unless `--profile`) whose
   `programs` is not empty — an application for this runtime (`koloq` 5.4 rule 1).
4. **The output**: one line per application, in the order of `names`, `<name>  <version>
   <description>`, the columns aligned; then, when some are left out, one line saying
   how many and why: `(2 not built for koloq-1.0.0-beta.2, 1 built for another profile, 3
   libraries: --all shows them)`, where the first count holds every matching package that
   is not an application, a library nor built for this runtime in another profile: built
   for another runtime, sources only, or published without `programs`; the second counts
   the packages built for this runtime only in another profile than the one asked for. No application among the matches: `no application
   matches 'zlg' in index <name>` (followed by that line when some were left out).
   Status 0 either way.
5. **`--all`** shows every matching package, each line ending with what it is: `(library)`,
   `(built for profile <profile>: --profile <profile>)` for one built for this runtime only in
   another profile, `(not built for this runtime: <latest> is for <abi>)`, `(sources only)`, `(programs
   unknown)` for a built package published without `programs`.
6. **`--json`**, in JSON indented by two spaces: `{"schema_version": 1, "index":
   "<name>", "base": "<base>", "matches": <n>, "packages": [{"name", "description",
   "version", "programs", "kind", "profile"}]}`, `kind`
   one of `application`, `library`, `other-profile`, `other-runtime`, `sources`,
   `unknown`, `profile` the profile of an `other-profile` package (`""` otherwise); every
   matching package, as `--all`.
7. `--offline` reads the cache only (4.5).

## 2.10 Services

`kqapp install <application> --service` makes one of its programs a service of the system:
started now, again at each start of the session (or of the machine, `--system`), and again
when it ends.

1. **The service manager** is the system's: launchd on macOS, systemd on Linux (when
   `/run/systemd/system` exists), the service manager on Windows. Another system, or a Linux
   without systemd: `--service: no service manager on this machine (launchd, systemd or the
   Windows service manager)`, status 1, nothing installed.
2. **The program**: the one `--program` names, else the application's only one; an
   application of several programs without `--program` is refused: `--service: zlog 1.4.0
   has the programs zlogcat, zlogd: name the one to run as a service with --program`. The
   service runs its launcher (3.10), with no argument: the installation's configuration
   (`--env`, `--secret`, the VM's options) is the program's, as when it is run by hand.
3. **Whose service.** By default, the user's: a launchd agent of the user's session
   (`~/Library/LaunchAgents/org.koloq.app.<program>.plist`, domain `gui/<uid>`), a systemd
   user unit (`$XDG_CONFIG_HOME/systemd/user/koloq-<program>.service`, `systemctl --user`;
   it runs while the user is logged in, or always after `loginctl enable-linger`).
   **`--system`** makes it the machine's: a launchd daemon
   (`/Library/LaunchDaemons/org.koloq.app.<program>.plist`), a systemd system unit
   (`/etc/systemd/system/koloq-<program>.service`, after `network-online.target`), a Windows
   service `koloq-<program>`, started with the machine. It is registered by root (`--system:
   a service of the machine is registered by root: run it with sudo`) or, on Windows, from an
   administrator's prompt. Windows has services of the machine only: `--service` without
   `--system` is refused there (`--service: a Windows service is the machine's: add --system,
   from an administrator's prompt`).
4. **`--account <name>`**: the account a service of the machine runs as (launchd `UserName`,
   systemd `User=`, the Windows service's account, which must need no password: a virtual
   account `NT SERVICE\koloq-<program>`, `NT AUTHORITY\LocalService`); without it, root's
   or the system's. Only with `--system`: `--account: only with --system (a user's service
   runs as that user)`.
5. **`--restart`**: `on-failure` (the default) starts the program again when it ends with a
   status other than 0 or is killed; `always` whenever it ends. Another value: `--restart
   <value>: on-failure or always`. Either waits 2 seconds before starting it again. A stop
   asked of the service manager (`launchctl bootout`, `systemctl stop`, `sc.exe stop`) is
   never followed by a start.
6. **Its environment** is the service manager's, not the shell's: the `PATH` is the
   directory of the `kqvm` found at installation, then the system's directories (`System32`
   on Windows); the variables the program needs are given with `--env` and `--secret`. A
   secret's reference is resolved by the launcher at each start, in the service's account:
   a `file:` or `command:` reference must be readable there.
7. **Its output**: the program's standard output and error go to `<root>/logs/<program>.log`
   (appended to, line by line), under systemd to the journal (`journalctl [--user] -u
   koloq-<program>`). Its standard input is empty. `kqapp` neither rotates nor removes the
   log.
8. **Under Windows** the service's command is the launcher in service mode,
   `"<root>\bin\<program>.exe" --service koloq-<program> "<log>" <restart>`: the launcher
   runs the program as its child and tells the service manager how it ended; its recovery
   actions (restart after 2 seconds, the count reset after a day) start it again. A stop ends
   the program at once: a process without a console receives no Ctrl-C.
9. **Its definition** (the `.plist`, the unit) is written by `kqapp` and says so on its first
   lines; `kqapp` replaces it at each `install`, `update` and `rollback`, and removes it
   with the service. `install.toml` records the service (`[service]`, 5.4).
10. **Its life with the installation**: `install --force` and `update` register it again
    and restart it on the new launcher, `rollback` (2.11) on the version back; an
    installation of the same package without `--service`, or of another program, removes
    the former one; `uninstall` stops and removes it; `list` shows its state (2.4).
11. **Success** prints on standard error, after the installation's lines: `     Service
    zlogd (systemd, user), restarted on-failure; output: journalctl --user -u koloq-zlogd`.
    A failure of the service manager is `<its command> failed (status <n>): <what it
    said>`, status 1: the installation stays, without a running service; `kqapp install
    --force` tries again.

## 2.11 `kqapp rollback`

```
kqapp rollback <name> [--root <dir>] [global options]
```

Goes back to the version the last `update` or `install` of the application replaced
(2.5 rule 8), with its Runtime: that version takes the installed one's place, its
launchers are written again from its `install.toml` and `kqp.toml`, and the installed one
is set aside in its turn, so that a second `rollback` comes forward again. It prints
` Rolled back zlog 1.4.3 -> 1.4.2`. Its configuration is the one it had: its `--env`, its
secrets' references, the signer it trusts. A service (2.10) stays the installed one's: the
version back is registered as it, and restarted on it (`     Service zlogd restarted on
1.4.2`); a version back without that program is refused, before anything moves: `zlog
1.4.2 has no program 'zlogd', which runs as a service: install zlog again without
--service first`. Nothing set aside: `zlog: no previous version is kept (KOLOQ_KEEP_PREVIOUS, kqapp update)`, status 1;
a version set aside by a `kqapp` that did not keep its `kqp.toml`, or whose Runtime is
gone, is refused with the `kqapp install <origin> --force` that installs it again.
Nothing is downloaded.

**Tested by** `T/kqp_install` (`test_an_application_brings_its_runtime`); with a service,
`tests/kqapp/service/run.sh` (2.10).

## 2.12 `kqapp gc`

```
kqapp gc [--root <dir>] [global options]
```

Removes under `<root>` what no installation needs: the versions set aside past
`KOLOQ_KEEP_PREVIOUS` (2.5 rule 8), those of an application no longer installed, and each
Runtime of `<root>/runtimes/` that neither an installation nor a version set aside names
(`[toolchain].runtime`, 5.4), printing `     Removed <dir>` for each Runtime; `Nothing to
remove` when there is none. It removes nothing of the home and no data of a program.

**Tested by** `T/kqp_install` (`test_an_application_brings_its_runtime`).

## 2.13 `kqapp export`

```
kqapp export <application> --target <target> --root <dir> [-o <file>] [--sign <key file>]
             [--program <p>]… [--profile <p>] [--package <name>]
             [--checksum sha256:<hex>] [--signer ed25519:<hex>]
             [--env NAME=VALUE]… [--env-file <file>] [--secret NAME=<reference>]…
             [--heap-size <size>] [--stack-size <size>] [--workers <n>] [global options]
```

Writes an application installed with its Koloq Runtime into one archive, for a machine
that has neither Koloq nor the network, or for the layer of a container image.

1. **`<application>`**, its fetching and its trust: 2.1, as `install`. It must name its
   Koloq Runtime (`runtime-ref.toml`, 2.3 rule 10): `zlog 1.4.0 names no Koloq Runtime
   (koloq pack --runtime): kqapp export writes an application with its Runtime`.
2. **`--target`** (required): the machine it is for, a target the Runtime has an archive
   for (`linux-x86_64`, `macos-universal`, `windows-x86_64`, …); none: the error of 2.3
   rule 10.
3. **`--root`** (required): where the archive is unpacked on that machine, an absolute
   path of it (`/opt/koloq`; `C:/Koloq` or `C:\Koloq` for Windows, written with `/`); a
   relative one: `export: --root koloq: an absolute path of the target machine
   (/opt/koloq): its launchers carry it`. The root is fixed by the export: for another,
   export again, or install with `kqapp install` there.
4. **What it holds**: what `kqapp install --root <dir> --target <target>` would install on
   that machine, built on this one, with no conflict and nothing set aside --
   `runtimes/<build>/` (the Runtime archive downloaded and checked against the SHA-256 the
   `.kqp` gives, 2.3 rule 10), `installs/<name>/<version>-<h>/` with its `install.toml`
   (5.4; `[toolchain].runtime` the Runtime's directory under `<dir>`), and the launchers of
   `bin/` for the target (3.10: a `sh` script; for Windows `<program>.exe`, a copy of the
   Runtime's `bin/kqapp.exe`, and its `<program>.launch`), naming the paths under `<dir>`.
   The configuration (`--program`, `--env`, `--secret`, the VM's options) is that of 2.3
   rules 3 and 6. The origin is recorded as `install` records it (rule 9 of 2.3, 5.4): a
   file, a URL of a file or a tag is pinned there too -- `kqapp list` says `(pinned)` and
   `update` leaves it, the file being this machine's --, a new version coming as a new
   export; an index or a delivery folder stays floating, for an `update` on that machine
   that reaches it. Then, at the archive's root, `export.toml`: `format = 1`, `[export]`
   (`name`, `version`, `target`, `root`, `runtime` the Runtime's build, `abi`, `programs`)
   and `[files]`, the SHA-256 of each other file by its path.
5. **The Runtime's ABI identity**, which the application must fit (3.1), is read from the
   `abi` line of the Runtime's `VERSION` (what its `kqvm --abi` prints): its VM is never
   run, and may be another system's. A Runtime without that line (built before it) is run
   only when its target is this machine's; otherwise: `zlog 1.4.0: its Koloq Runtime
   <build> does not give its ABI identity (no abi line in its VERSION, as before b38): pack
   it naming a Runtime b38 or later (koloq pack --runtime), or export it on a <target>
   machine`. Every Runtime published before b38 lacks that line.
6. **The archive**: a `.tar.gz` (the launchers and the Runtime's `bin/` 0755, the rest
   0644), a `.zip` for a Windows target; `-o` names it, else
   `<name>-<version>-<target>.tar.gz` (`.zip`) in the current directory. With **`--sign
   <key file>`** (an Ed25519 key in PEM, `koloq key new`), `export.sig` signs
   `export.toml`, as `kqp.sig` signs `kqp.toml` (`koloq` 9.7 rule 3): the SHA-256 of
   every file is signed, the Runtime's included. Unpacked at `<dir>` (`tar -xzf <file> -C
   <dir>`), it is an installation like another: `kqapp list`, `update`, `rollback`,
   `uninstall` and `gc` with `--root <dir>` work on it.
7. It prints `    Exported <name> <version> with its Koloq Runtime <build> for <target> ->
   <file>`, then `<n> files, to unpack into <dir>` and, when signed, `signed by
   ed25519:<hex>`. It writes nothing outside a temporary directory and the archive.

**Tested by** `T/kqp_install` (`test_an_application_is_exported_with_its_runtime`): a
signed export unpacked at its root runs on its Runtime with no `kqvm` on the `PATH`, and
`kqapp list` sees it; an export for Windows from macOS or Linux, its launchers naming the
root; a Runtime that does not give its ABI identity, a relative root.

## 2.14 `kqapp image`

```
kqapp image <application> --target <target> [--base <image>] [--root <dir>] [--tag <name>:<tag>]
            [-o <file>] [--sign <key file>] [--program <p>] [--profile <p>] [--package <name>]
            [--checksum sha256:<hex>] [--signer ed25519:<hex>]
            [--env NAME=VALUE]… [--env-file <file>] [--secret NAME=<reference>]…
            [--heap-size <size>] [--stack-size <size>] [--workers <n>] [global options]
```

Writes an application installed with its Koloq Runtime as a container image: what `export`
installs (2.13) is the image's last layer, on a base image. No daemon runs, and no
Dockerfile is written: the archive is loaded by `docker load -i <file>` or `podman load -i
<file>`. The image is not a second form of the application to maintain: it is the same
built package, in another envelope.

1. **`<application>`**, its fetching, its trust, its Runtime: 2.13 rules 1 and 5. A
   `--env` of a secret is refused, as by `install` (2.3 rule 6): a secret is never written
   into an image.
2. **`--target`** (required): `linux-x86_64` or `linux-arm64`, with `-musl` for a musl
   Runtime -- the image's platform is `linux/amd64` or `linux/arm64`; another: `image:
   --target macos-universal: a container image runs Linux: linux-x86_64 or linux-arm64
   (-musl for a musl Runtime)`.
3. **`--base`**: the image the layer is put on, `oci://<registry>/<repository>:<tag>`,
   `@sha256:<digest>` to pin it (the digest wins over the tag), or
   `oci-layout:<dir>:<tag>`, read with no network. An index takes its entry for the
   platform; none: `<base>: no image for linux/arm64 (it has linux/amd64, …)`. Its
   layers are pulled as the archives of a registry are (`koloq` 5.11: the credentials of
   `docker login` or of `[auth]`, `KOLOQ_MAX_DOWNLOAD`), each checked against its digest,
   and kept byte for byte. Without `--base`: `debian:trixie-slim` for a glibc target,
   `alpine:3.25` for `-musl`, both from Docker Hub and pinned by their digest in kqapp --
   the Runtime of a glibc target needs a C library and a `sh` for its launchers (3.10),
   which an empty base has not.
4. **`--root`**: where the application is installed in the image, an absolute path
   (2.13 rule 3); `/opt/koloq` by default.
5. **The layer** holds what `kqapp export --target <target> --root <dir>` writes, its
   `export.toml` and, with `--sign`, its `export.sig` (2.13 rules 4 and 6), under `<dir>`,
   with the directories that lead to it; but the `--env` values are not written into the
   launchers: they are the image's environment.
6. **The configuration of the image** (OCI image configuration):
   - `Entrypoint`: the launcher of its program, `<dir>/bin/<program>`; an application that
     installs several programs needs `--program <p>`: `image: zlog 1.4.0 installs 2
     programs (zlog, zlogcat): an image runs one (--program <p>)`. The arguments of
     `docker run <image> …` are the program's.
   - `Env`: the base's, `PATH` beginning with `<dir>/bin`, then the `--env` values (and
     `--env-file`'s): `docker run -e NAME=…` replaces them. The launcher applies the
     declared defaults and checks the declared variables when the container starts
     (3.4): a required variable missing stops it with `needs <NAME>`.
   - `Labels`: `org.opencontainers.image.title` and `.version` (the application),
     `org.opencontainers.image.base.name` and `.base.digest` (the base, its digest that
     of its manifest for the platform; no name for a layout), `org.koloq.program`,
     `org.koloq.runtime` (the Runtime's build), and for each variable the application
     declares, `org.koloq.env.<NAME>`: its type, `required` or `optional`, its default
     (never a secret's), what it is for -- `docker inspect` shows how to configure it.
   - `WorkingDir` `/`; the base's history, then the entry `kqapp image`.
   - No date: `created` is not written.
7. **The archive**: an OCI image layout (Image 1.1: `oci-layout`, `index.json`,
   `blobs/sha256/`) in a tar, with Docker's `manifest.json` beside it; the index's entry is
   annotated with the name (`io.containerd.image.name`, the full name Docker gives it) and
   the tag (`org.opencontainers.image.ref.name`). **`--tag`**: the name it is loaded as,
   `<name>:<tag>` (a repository in lowercase); `<application's name>:<version>` by
   default, a `+` of the version written `_`. `-o` names the archive, else
   `<name>-<version>-<target>.image.tar` in the current directory.
8. **Reproducible**: the same application, base, target, root and options give the same
   bytes -- the layer's entries in code-point order, at time 0, owned by 0, its gzip fixed
   (level 9, no time, system byte 255), the JSON written in one order. The image's id is
   the same on every machine that builds it.
9. It prints `    Built the image <name>:<tag> of <name> <version> with its Koloq Runtime
   <build> for linux/<arch> -> <file>`, then `on <base>, id sha256:<hex>` and the command
   that loads it; with `--sign`, `export.toml signed by ed25519:<hex>`. It writes nothing
   outside a temporary directory and the archive.

**Tested by** `T/kqp_install` (`test_an_application_becomes_an_image`): an image on a base
read from an OCI layout, built twice to the same bytes; its entry point, its environment,
its labels; the launcher reading the declared variables from the container's
environment; a target that is not Linux, a name without a tag. Loaded and run by Docker
and Podman, its configuration given by `docker run -e`, by the workflow `kqapp-image`
(`tests/kqapp/image/run.sh`), on the default base.
