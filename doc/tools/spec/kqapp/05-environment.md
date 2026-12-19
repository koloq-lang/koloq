# 5. Environment and files

**Status: implemented.**

## 5.1 Environment variables

| Variable | Read by | Meaning |
|---|---|---|
| `KOLOQ_HOME` | every command | the home (1.3); `--home` takes priority |
| `KOLOQ_INSTALL_ROOT` | `install`, `list`, `update`, `uninstall`, `rollback`, `gc` | the installation root (1.3); `--root` takes priority; default `~/.koloq`, not `KOLOQ_HOME` |
| `KOLOQ_INDEX_URL` | every command that reads an index | the index (4.2); `--index` takes priority |
| `KOLOQ_HTTP_TIMEOUT`, `KOLOQ_MAX_DOWNLOAD`, `KOLOQ_MAX_UNPACKED` | every download, every archive opened | the time limits, the size limit and the unpacked size limit of `koloq` 5.7 rules 5 and 6 |
| `KOLOQ_KEEP_PREVIOUS` | `install`, `update`, `rollback`, `gc` | the versions of an application set aside for a rollback (2.5 rule 8): a number, 1 by default, 0 for none |
| `KOLOQ_SSH_TIMEOUT` | every `ssh://` download | the time limit to connect, in seconds (`koloq` 5.7 rule 10) |
| `KOLOQ_SFTP` | the same | the SFTP client to run instead of `sftp`: for the tests, a stand-in |
| `HTTPS_PROXY`, `HTTP_PROXY`, `NO_PROXY` (and lowercase) | every download | the proxy (`koloq` 5.7 rule 9) |
| `GH_TOKEN`, `GITHUB_TOKEN` | GitHub releases and indexes | the GitHub token, in that order, else `gh auth token` (`koloq` 5.8 rule 2) |
| `KOLOQ_GITHUB_API` | the same | replaces `https://api.github.com`: for the tests, a local stand-in |
| the variables an `[auth]` table names (`token-env`) | downloads from that host | the token, read when it is needed, never printed |
| `PATH` | `run`, `install`, `list` | where `kqvm` is found |
| `KOLOQ_STD_LIB` | `run` | left to the VM (3.4 step 2) |
| `KOLOQ_DATA_HOME` | `run` | left to the program; `--data`, `--temp-data` set it (3.4 step 3) |

`KOLOQ_HTTP_TIMEOUT`, `KOLOQ_MAX_DOWNLOAD` and `KOLOQ_GITHUB_API` are read by `koloq`
and `kqapp` alike (the download code is shared).

`kqapp` sets, for a program, only what chapter 3 says.

## 5.2 What `kqapp` writes

| Where | What |
|---|---|
| `<home>/kqp/` | the built packages downloaded and unpacked (1.3) |
| `<home>/app-index/` | the cache of indexes (4.4) |
| `<home>/tmp/` | work space, emptied |
| `<root>/installs/`, `<root>/bin/` | installations and launchers (2.3) |
| `<root>/previous/` | the versions set aside for a rollback (2.5 rule 8) |
| `<root>/runtimes/` | the Koloq Runtimes the applications brought, shared (2.3 rule 10) |
| `<root>/logs/` | the output of the services (2.10 rule 7) |
| the service manager's definitions | with `--service` only: the `.plist` or the unit file of 2.10 rule 3, a Windows service |

Nothing else: no file of a project, of the shell, nor the `PATH`.

## 5.3 `~/.koloq/config.toml`

The machine's configuration, shared with `koloq` (`koloq` 7.4), read from the home. Two
keys more in `[index.<name>]`, one or the other:

```toml
format = 1

[index.acme]
url               = "https://git.acme.com/platform/koloq-index.git"
http              = "https://koloq-index.acme.com/"
require-signature = true
signers           = ["ed25519:3f9c…"]

[auth."koloq-index.acme.com"]
token-env = "ACME_TOKEN"

[index.build]
ssh               = "ssh://deploy@dist.acme.com/srv/koloq-index/"
require-signature = true
signers           = ["ed25519:3f9c…"]
```

1. **`http`**: the index's HTTPS view (4.2), an `https://` URL ending in `/` (a path or a
   `file://` URL for an air-gapped machine). `koloq` reads the key and ignores it.
2. **`ssh`**: the index's files over SSH (4.2), an `ssh://` URL ending in `/`, the directory
   of a checkout of the index (on the server, a `post-receive` hook keeps it at the
   branch's head). `koloq` reads the key and ignores it. A table has `http` or `ssh`, not
   both: `[index.acme]: http and ssh: give the index's files one way`.
3. A table with `http` or `ssh` and no `url` is valid: an index that only `kqapp` reads on
   this machine.
4. The other rules are `koloq` 7.4's: unknown keys refused, no secret, `require-signature`
   and `signers` together.

## 5.4 `install.toml`

Written by `kqapp` only, in each installation (2.3 rule 2):

```toml
format = 1

[package]
name     = "zlog"
version  = "1.4.0"
sha256   = "<hex>"               # the archive installed
signer   = "ed25519:<hex>"       # when it is signed
programs = ["zlogcat"]
origin   = "zlog@1.4"            # the application as it was given
index    = "acme"                # for an origin of an index: its name, else its URL
http     = "https://koloq-index.acme.com/"   # the base it was read from over HTTPS (4.2)
# ssh    = "ssh://deploy@dist.acme.com/srv/koloq-index/"   # or over SSH
# profile = "release"            # for an origin of a delivery folder (2.1 rule 6)

[toolchain]
abi = "koloq-1.0.0-beta.1"
# runtime = "/home/u/.koloq/runtimes/<build>-<target>"   # the Runtime installed with it (3.1)

[run]
heap-size = "256M"
env       = { ZLOG_LEVEL = "debug" }

[secrets]                        # references only, never a value (3.5)
ZLOG_TOKEN = "command:secret-tool lookup app zlog"

[service]                        # with --service only (2.10)
program = "zlogd"
system  = false                  # --system
# account = "zlog"               # --account
restart = "on-failure"
```

1. `index` and `http` (or `ssh`) record where a floating origin is read again (2.5): by its
   name when it was given one (the configuration may move its base), else by its base.
2. **A delivery folder**: `origin` is the folder (`ssh://…/`), `profile` the profile it
   is read in, `signer` the key every new version must have (2.5 rule 2); the package is
   `name`, which `update` gives as `--package`, the folder may hold others.
3. `[secrets]`: for each secret given by `--secret`, its
   reference as it was given (3.5 rule 2); never a value.
4. `[toolchain].runtime`: the directory of the Koloq Runtime installed with the application
   (3.1 rule 1), whose `bin/` holds its `kqvm`; absent, the program runs on the `PATH`'s.
5. `[service]`: the program registered as a service, and how (2.10); `update`,
   `rollback` and `uninstall` read it.
6. Installations made by `koloq install` before `kqapp` are not converted (before 1.0,
   formats change in place, without compatibility): install them again with `kqapp
   install`.
