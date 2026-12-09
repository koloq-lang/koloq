# 7. Environment

**Status: written.**

This chapter defines the environment variables `koloq` reads and sets, the target
directory, and the `runtime/` directory of a package.

## 7.1 Environment variables

| Variable | Read by | Meaning |
|---|---|---|
| `KOLOQ_HOME` | every command | the home of the store (5.2); `--home` takes priority |
| `KOLOQ_BUILD_CACHE` | build commands, `gc` | moves the store's `build/` |
| `KOLOQ_INDEX_URL` | resolution, `publish`, `release --publish` | the package index (else the official one, 5.4 rule 2); `--index` takes priority |
| `KOLOQ_TARGET_DIR` | build commands, `doc`, `env` | the target directory (7.2) |
| `KOLOQ_STD_LIB` | build commands | the standard library: the library directory given to the compiler after the dependencies', and part of the build identity (6.11); a library there without the standard library's identity is a global library (2.8) |
| `KOLOQ_LIB_DIR` | build commands, `lock`, `env`, `metadata` | the global library directories (`:`-separated), seen only by a root or a member that declares `allow_global_libs = true` (2.8); never by a dependency |
| `KOLOQ_STD_BIN` | `doc` | where `koloq-doc` is looked for first |
| `KOLOQ_STD_DOC` | `skills`, `env doctor` | the kit's documentation: its `skills/` directory holds the skills `skills` installs and checks (6.33); unset, `skills install` and `skills list` fail |
| `KOLOQ_KQC_HEAP_SIZE` | `kqc`, when it runs as a process | the compiler's heap; `index check` and `verify-build` set it from `--heap-size` (`2G` by default, 6.26, 6.31 rule 4); otherwise `kqc` receives the value of `koloq`'s environment, if any |
| `GH_TOKEN`, `GITHUB_TOKEN` | `publish --kqp`, `release --pack --publish`, downloading a GitHub release asset | the GitHub token, in that order, else `gh auth token` (9.8 rule 3) |
| `KOLOQ_GITHUB_API` | the same | replaces `https://api.github.com`: for the tests, a local stand-in of the API |
| `KOLOQ_COMPILE_MODE` | build commands | `in-process` (default) or `subprocess`: whether the compiler runs inside `koloq` or as `kqc` |
| `PATH` | build commands, `env` | where `kqc`, `kqa`, `kql`, `kqvm`, `git` and `koloq-doc` are found |
| `KOLOQ_RESOURCE_PATH`, `KOLOQ_DATA_HOME` | `run`, `test` | read, and set for the program (6.12) |
| `KOLOQ_HTTP_TIMEOUT`, `KOLOQ_MAX_DOWNLOAD`, `KOLOQ_MAX_UNPACKED` | every download | the time limits, the size limit and the unpacked size limit of 5.7, read by `koloq` and `kqapp` alike |
| `KOLOQ_SSH_TIMEOUT` | every `ssh://` download | the time limit to connect, in seconds (5.7 rule 10) |
| `KOLOQ_SFTP` | the same | the SFTP client to run instead of `sftp`: for the tests, a stand-in |
| `HTTPS_PROXY`, `NO_PROXY` (and lowercase) | every download | the proxy of 5.7 rule 9 *(`http://` proxies only)* |
| the variables an `[auth]` table names (`token-env`, 5.8) | downloads from that host | the token, read when it is needed, never printed |

**Set for a tool** (2.14), when a build step (6.11) or `koloq exec` (6.24) runs it:

| Variable | Value |
|---|---|
| `KOLOQ_ROOT` | the project root |
| `KOLOQ_PACKAGE`, `KOLOQ_PACKAGE_DIR` | the name and the directory of the package whose tool it is (a virtual root: `(workspace)` and the root) |
| `KOLOQ_OUT_DIR`, `KOLOQ_PROFILE` | `after` steps only: `<target>/<profile>/` and the profile (a `before` step's work does not depend on the profile) |
| `KOLOQ_ARTIFACT_KQX`, `KOLOQ_ARTIFACT_KQS`, `KOLOQ_ARTIFACT_KQD` | `after` steps only: the package's artifacts of each kind it builds |
| `KOLOQ_RESOURCE_PATH` | the tool's resources (`<entry>/resources`, 6.11 *Tools*), before any value already set |

`koloq` sets for git `GIT_TERMINAL_PROMPT=0`. It sets neither `KOLOQ_RUNTIME_DIR` nor
`KOLOQ_RUNTIME_CONFIG`: a program finds its descriptors next to its `.kqx` (7.3).

## 7.2 The target directory

1. The target directory is, in this order: `--target-dir` (relative to the current
   directory), `KOLOQ_TARGET_DIR` (relative to the project root), `[build].target-dir`
   (relative to the project root), else `target/` in the project root. In a workspace,
   that of the workspace root.
2. Each profile builds into `<target>/<profile>/`:

   | Path | Content |
   |---|---|
   | `<name>.kqx`, `<name>.kqs`, `<name>.kqd` | the package's, or the members', artifacts |
   | `<name>/` | the object files of a package compiled into it (the root, a member); `<name>/asm/` those of a mixed package's `.kqa` (6.11) |
   | `<dep>.kqd` | the dynamic libraries of the dependencies |
   | `resources/<package>/` | the resources of every package built (2.10) |
   | `runtime/<package>/` | the actor descriptors of every package built (7.3) |
   | `tests/<name>/` | the test programs (6.13) |
   | `data/<name>/` | the run-time data of `koloq run` for the program `<name>` (6.12) |
   | `artifacts.toml` | what the directory holds, with the SHA-256 of each file (6.11) |
   | `.fingerprint/<package>` | the fingerprint of the last build (6.11) |
   | `.fingerprint/<package>.after` | the keys of the `after` steps last run with this profile (6.11) |
   | `.fingerprint/<package>.library` | the fingerprint of the library part of a package that builds a library and a program, last built (6.11) |
   | `test-runs/<id>/` | the work directory of each test case, its run directory `run/` in it (8.4) |
   | `doctests/` | the examples of the documentation comments, as programs, for `koloq test` (6.13); removed and written again by each run |
   | `test-profiles/` | `koloq test --prof`: a profile per test, `<name>.kqprof` (a `/` of the name `__`) |

   `koloq doc` writes into `<target>/doc/`, and `koloq pack` into `<target>/pack/` (unless
   `--out`, 6.25), without a profile level; the keys of the
   `before` build steps, which do not depend on the profile, are in
   `<target>/.fingerprint/<package>.before` (6.11), and the tools the build steps last
   ran in `<target>/.fingerprint/tools` (6.11). `.kqc-cache/` is the compilation cache;
   the sources are compiled where they are, and the target directory holds no copy nor
   view of them. *(`T/package_shape`)*
3. Everything in the target directory can be rebuilt: it is safe to delete, and must not
   be committed.
4. Every build writes `<target>/CACHEDIR.TAG` (the Cache Directory Tagging standard:
   backup tools skip the directory), which `clean` checks before removing a redirected
   target directory (6.20).

## 7.3 `runtime/`: the actors' descriptors

1. A package may hold, at its root, a flat directory `runtime/` of actor descriptors
   (`.actor` files, language specification 11.7) and, for a package that builds a program
   (the root, or a workspace member), one `runtime.toml` (11.8). Hidden files are
   ignored; a subdirectory, a symbolic link or any other file is an error.
2. Each file is read with the rules the virtual machine applies; an error names the file and,
   when the VM's message gives one, its line: `<file>:<line>:1: <package>: <detail>` (1.5,
   the file's path absolute), a `diagnostic` event with `--message-format json` (6.10).
   A class described twice in the graph is an error.
3. At each build, `<target>/<profile>/runtime/` is rebuilt: `runtime/<package>/` holds
   each package's descriptors and, for the program, its `runtime.toml`; `artifacts.toml`
   lists them with their class and SHA-256.
4. `runtime/` is part of the package's checksum (5.1).
5. **The relations of a descriptor** (`[relations]`) are checked
   at each build, with `[lifecycle].start` (`"on-demand"`, the default, or `"boot"`;
   the other keys of `[lifecycle]` are not checked here):
   - the keys are `requires`, `wants`, `after`, `binds_to` and `part_of` (lists of targets),
     `ready` (`"start"`, the default, or `"explicit"`) and `ready_timeout` (a duration in a
     string, as `time.span` reads it, over 0: `"8s"`); another key, or another value, is an
     error naming the file;
   - a target is an actor class of the application (`shop.LocalCache`), a service (`cnx:…`) or
     an external dependency (`ext:…`);
   - once the graph is built, each descriptor's `[actor].class` and each target without a
     prefix must be an actor class of what was built -- a library's classes as it offers them,
     a program's as it keeps them (a class it never uses is not kept) --:
     `app: runtime/a.actor: requires Missing: no actor class of this name in the application`;
   - a cycle through the relations but `wants` is an error naming it:
     `a cycle of relations: A requires B, B after A`.
   The services and external dependencies a package's descriptors name go to its `.kqp`, in
   `[needs]` (9.3).

*(tested by `tests/pkg/programs/runtime.kq`)*

## 7.4 `~/.koloq/config.toml`: the machine's configuration

*(`T/multi_index`; `[auth]` is read, checked and used)*

The user's configuration of `koloq`, in the home (5.2: `--home`, else `KOLOQ_HOME`, else
`~/.koloq`). It says what belongs to the machine and must not be committed with a
project: how to reach an index or a host, and whom to trust. It holds no secret.

```toml
format = 1

[index.acme]
url               = "https://git.acme.com/platform/koloq-index.git"
require-signature = true
signers           = ["ed25519:3f9c…", "ed25519:a1b2…"]

[auth."artifacts.acme.com"]
token-env = "ACME_TOKEN"
```

1. **`[index.<name>]`** (5.6, 5.9):
   - `url`: the index's URL, used where no project names it (`koloq search --index acme`,
     `kqapp install --index acme`). In a project, `[indexes]` (2.16) gives the URL; the table
     applies to the index of that name when both URLs are the same, else it is an error
     (`index acme: koloq.toml names <url>, ~/.koloq/config.toml <url>`);
   - `require-signature` (default `false`) and `signers` (keys `ed25519:<hex>`): every built
     package from that index must be signed by one of them (5.9 rule 1). `signers` without
     `require-signature = true`, and `require-signature = true` without `signers`, are
     errors.
   - `[index.koloq]` applies to the default index.
   - `http`: the index's HTTPS view, an `https://` URL ending in `/`
     or a directory,
     read by `kqapp` (`kqapp` 4.2, 5.3); `koloq` accepts the key and ignores it.
   - `ssh`: the index's files over SSH, an `ssh://` URL ending in `/` (a checkout of the
     index on a machine reached over SSH), read by `kqapp` (`kqapp` 4.2, 5.3); `koloq`
     accepts the key and ignores it. A table has `http` or `ssh`, not both.
2. **`[auth."<host>"]`**: the credentials of a host (5.8); `username`, the account of a
   registry (5.8 rule 7).
3. **`[oci]`** (5.11): `docker-config` (default `true`): whether Docker's configuration
   gives a registry's account when `[auth]` has none (5.8 rule 7).
4. **`[policy]`**: `files`, the machine's policy files (2.17), applied to every build: `~` is
   the home directory, a relative path is taken from the configuration's directory. An unknown
   key is an error with its line: `~/.koloq/config.toml:2: unknown key 'file' in [policy]
   (files)`. Another table or key is an error, naming the file and the line. A missing file is
   an empty configuration.
5. **No secret.** A value that looks like a token (a key `token`, `password` or `secret`)
   is refused: `~/.koloq/config.toml:7: a token is never written here: give token-env or
   token-command (5.8)`.
