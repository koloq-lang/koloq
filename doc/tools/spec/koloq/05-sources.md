# 5. Sources, store and checksums

**Status: written.**

This chapter defines where packages come from, how their content is identified, where
`koloq` keeps them, and what `--offline` allows.

Tests named `T/…` are the programs of `tests/pkg/programs/` (`T/cli` is
`tests/pkg/programs/cli.kq`); tests named `NT/…` in `toolchain/tests/pkg/`.

## 5.1 The content checksum, `kqsum2`

1. The checksum of a package is the SHA-256 of its files, written `kqsum2:` followed by 64
   lowercase hexadecimal digits.
2. **Which files.** Every regular file under the package root, recursively, dotfiles
   included, except:
   - at any depth, the directories `.git`, `.hg`, `.svn`, `.koloq`, `.koloq-cache`, and a
     subdirectory holding its own `koloq.toml` (another package);
   - at the root, the directories `target`, `vendor` and the first component of
     `[build].target-dir`, and the file `koloq.lock`.
   A symbolic link to a file counts as that file's content; a symbolic link to a
   directory is not followed. Directories, modes and times count for nothing.
3. **What is hashed.** For each file, in the order of their relative paths (code-point
   order, `/`-separated): the UTF-8 path, a zero byte, the length of the content as an
   unsigned 64-bit big-endian integer, then the content as it is (line ends are not
   normalized).
4. `nxsum1`, the checksum of older versions, is still accepted when checking an
   index entry; `koloq` never writes it.

*(tested by `T/checksum_and_lock`, `NT/checksum_and_lock_test.kq`, `NT/store_test.kq`)*

## 5.2 The store

1. **Home.** `--home`, else `KOLOQ_HOME`, else `~/.koloq`. It holds:

   | Path | Content |
   |---|---|
   | `store/<name>/<version>-<h>/` | the sources of a package; `<h>` is the first 16 hex digits of its checksum |
   | `build/<name>/<version>-<h>/<profile>-<toolchain>-std<s>[-d<d>]/` (`<toolchain>`: its version without build metadata, 3.1; `<s>`: 12 hex digits of the installed standard library's content, then `c` and 12 of the compiler's -- the `kqc.kqx` of the toolchain on `PATH`, whichever program reads the store --, so that what another build of the compiler made, at one version and ABI, is not taken again; `<d>`, for a package with dependencies: 16 hex digits of the SHA-256 of its dependencies, direct or not, `<name> <version> <checksum>` each, sorted, one per line -- the key follows the source checksums of its dependency closure, not their API: a path dependency's checksum covers its sources, so a package compiled against one API of it is never taken for another, which the linker would refuse, and any change to a dependency's sources compiles its dependents again; a ref (`refs/`) names each package's `<d>`, for `koloq gc`, 6.18) | what was compiled from it (`KOLOQ_BUILD_CACHE` moves `build/`) |
   | `kqp/<name>/<version>-<h>.kqp`, `kqp/<name>/<version>-<h>/` | a built package, and its content unpacked; `<h>` is the first 16 hex digits of its SHA-256 (9.5 rule 5) |
   | `git/<host>/<path>.git` | bare clones of git repositories |
   | `index/<host>/<path>/` | clones of package indexes |
   | `refs/<h>.refs` | the projects whose locks use the store (6.18) |
   | `tmp/` | work space |

2. **Materializing** a package puts its sources in the store: the tree is checksummed;
   if a checksum is expected (the lock's, or the index's), a mismatch is an error and
   nothing is written —
   `<name> <version>: checksum mismatch: locked <expected>, computed <actual>`; the tree
   is copied into `tmp/` and renamed into place. An entry already present is used as it
   is, never rewritten: entries are immutable.
3. Two `koloq` processes may materialize the same entry at once: the store is keyed by
   content, and the second rename is accepted.

*(tested by `NT/store_test.kq`)*

## 5.3 Git sources

1. A git dependency names a URL and one of `tag`, `rev` or `branch`. A tag has the form
   `v<version>`, or `<subdir>/v<version>` for a package in the subdirectory `<subdir>` of
   a repository holding several; the prefix must equal the dependency's `subdir`.
2. **Fetching.** The repository is cloned bare into the store the first time
   (`git clone --bare --tags`), then updated (`git fetch --force` of every branch and
   tag); the tag, branch or commit is resolved to a commit; the commit's tree is exported
   (`git archive`), `subdir` is taken from it, and the result is materialized (5.2).
3. **Version.** The tag's version; for a branch or a commit, a pseudo-version (3.2).
4. Git runs without a terminal prompt, with a time limit: 120 s for network operations,
   30 s for the others. `git` must be on the `PATH` for any git dependency.
5. **A `path` in a git package.** A `path` dependency declared by a package materialized
   from git (a `git` dependency, or an index's package, whose source is git even when
   a `.kqp` of it is built in, 9.5 rule 2) is resolved in the
   repository's tree, **at the same commit**: its directory is `<subdir>/<path>`,
   normalized (`.` and `..` resolved by text, `/`-separated), relative to the
   repository's root. It is a git source, not a path source: the same URL,
   `rev = <the commit>`, `subdir = <that directory>` (none for the root), recorded with
   `&by=path` (4.1 rule 2).
   - **Version**: its own manifest's, as a path package's.
   - **Fetched once**: the clone is the dependent's, already synced by this resolution;
     the commit is not fetched again. Each package is materialized by itself (5.2), at
     `store/<name>/<version>-<h>/`.
   - **Refused**, status 1: an absolute `path` (`/…`, or a drive: a letter, `:`, then
     `/` or nothing), a `path` whose directory leaves the
     repository (its normalized form begins with `..`), or a directory reached through a
     symbolic link: `<dependent> <version>: path dependency '<name>' = "<path>" leaves the
     repository <url>: a path in a git package names a directory of its repository`. Read
     back from a lock or an index, its dependent unknown, the link is named by its
     directory: `<name>: its directory "<dir>" of <url>@<commit> is reached through a
     symbolic link: a path in a git package names a directory of its repository`.
   - A package taken from its source mirror (5.4 rule 7) has only its own files: when
     the repository cannot be fetched, its `path` is
     `<dependent> <version>: <url> cannot be fetched, and its source mirror holds no
     '<path>'`, whether the package came from its mirror in this run or an earlier one.
   - **Two commits, one version**: packages of one repository at two commits may reach
     the same `path` package at the same version but with other sources (another
     checksum). As for any version, the one reached first is kept (3.4), with a warning:
     `warning: <name> <version>: reached by path at two commits of <url>, with other
     sources: <commit> is kept, <commit> left -- give one of them a higher version`
     (12 digits of each commit). A higher version wins as usual.

*(tested by `NT/git_source_test.kq`, `T/git_path_dependencies`)*

## 5.4 The package index

1. **Format.** A package index is a git repository holding, at its root, an `index.toml`
   (rule 6) and a `names` file (rule 9), and one file `<name>.toml` per package, at the
   path rule 8 gives it: an optional `[package]` table, then an array of tables

   ```toml
   [package]
   description = "Greetings in several languages"   # for a search (below)
   owners  = ["github:jdoe"]          # who may publish (the official index, 5.10)
   signers = ["ed25519:3f9c…"]        # the keys of their built packages (5.9)

   [[versions]]
   version  = "0.1.0"
   source   = "git+https://github.com/you/greetings?tag=v0.1.0"
   resolved = "<commit>"
   checksum = "kqsum2:<hex>"
   ```

   whose four fields are required strings. A package without a file has no published
   version. *(`T/kqp_index`)* A version may also have:
   - `mirror`: the URL of an archive of its sources, taken when its git source cannot be
     fetched (rule 7). The archive is a gzip-compressed ustar tar of exactly the files
     `kqsum2` counts (5.1), at their paths relative to the package's directory (no
     leading directory), regular files only, as `koloq index mirror-archive` writes it
     (6.31). Its checksum is the version's `checksum`: no other is recorded.
   - `yanked = true`: the version is withdrawn (rule 3).

   A version may list built packages (chapter 9), one `[[versions.kqp]]` table each, with
   four required strings:

   ```toml
   [[versions.kqp]]
   urls     = ["https://h/releases/zlog-1.4.0.kqp", "https://mirror/zlog-1.4.0.kqp"]
   checksum = "sha256:<hex>"
   profile  = "release"
   abi      = "koloq-1.0.0-beta.1"
   ```

   `urls` lists where the archive is, the original first and then its mirrors (5.7 rule 7),
   all with the same bytes; a single string `url` is read as a list of one (`publish`
   writes `urls`). An optional
   fifth string, `signer = "ed25519:<hex>"`, names the key that signed it (9.7 rule 4). A
   build takes one in place of the sources (9.5 rule 2).

   **What a search reads** *(`kqapp search`, `T/kqp_index`, `T/app_index`)*: `[package] description` is the `description` of
   the manifest of the version last published (`publish` writes it, 6.16; absent when
   the manifest has none); `[[versions.kqp]] programs` is the array of the archive's
   programs (its `kqp.toml` `[package].programs`, 9.3; empty: a library), written by
   `publish --kqp`. Both are what the sources and the archive say, checked by `index
   check` (6.31 rule 1), so that `kqapp search` describes a package and tells an
   application from a library without downloading anything but the index's files.
   A table without `programs` (published before) is read as unknown: `kqapp search`
   shows it with `--all` only.

   **The ABI is a dependency**: every `[[versions.kqp]]` of a
   version has the same `abi`, one table per profile. A built package for another ABI
   identity is a new version of the package (6.16, 9.5 rule 2).
2. **Which index.** A dependency names its index (2.4, 2.16), else it is the default index
   (5.6). The default index is `--index`, else `KOLOQ_INDEX_URL`, else the official index
   (5.10). The official index is built in with its two addresses:
   `url = "https://github.com/koloq-lang/index.git"` (cloned, and written to by `publish`)
   and `http = "https://index.koloq.org/"` (read over HTTPS by `kqapp`); a
   `[index.koloq]` table of `~/.koloq/config.toml` (7.4) replaces them.
3. **Lookup.** The index is cloned into the store, then on each later use (unless
   offline) fetched and reset to its default branch (`origin/HEAD`, else `main`, else
   `master`). Among the versions that satisfy the requirement (3.2) and are not yanked,
   the highest is taken; its `source` gives the git source, and its `checksum` is checked
   when the package is materialized. A yanked version is still taken when the lock records
   it, with ``warning: zlog 1.4.0 is yanked: `koloq update zlog` moves off it``.
4. **Publishing** adds an entry (6.16): a version is never published twice, and an entry
   is never changed — except that `[[versions.kqp]]` tables may be added to it, for
   another profile of the same ABI identity (rule 1); that `urls` may gain a mirror, or
   lose an original that no longer gives the archive (5.10); and that `yanked` may be set.
   A table is never removed: a version is withdrawn by `yanked`, not by deleting it. In
   the official index, only a person removes one, for a legal reason or malicious code
   (5.10 rule 9).
5. **Who may write.** An index is a git repository: who may push to it is the host's
   affair. `publish` pushes (`--push`) or opens a pull request (`--pull-request`, 6.16)
   that the index's checks accept (6.31).
6. **`index.toml`**, at the root of the index:

   ```toml
   format = 1
   name   = "acme"
   require-signature = true
   ```

   - `format`: `1`, any other value is an error (`index.toml: format = 1 expected`);
   - `name`: how the index calls itself, a package name (2.2), a string;
   - `require-signature` (default `false`): `publish` and `index check` refuse a built
     package without a valid signature. **It binds the publisher, not the consumer**: what
     a consumer requires is in its own configuration (5.9).

   Any other key is an error (`index.toml: unknown key '<key>' (expected format, name,
   require-signature)`), as a text that is not TOML. An index without `index.toml` is
   read as one with `name` taken from its URL and no requirement.

7. **The source mirror** *(`T/source_mirror`)*. When the git source of a version from an index cannot
   be fetched (the repository, the tag or the network is gone) and the version has a
   `mirror`, `koloq` downloads it instead (5.7), unpacks it into an empty directory of the
   store's `tmp/` (an entry with an absolute or `..` path, or not a regular file, is
   refused), and stores it as the version's sources only if its `kqsum2` is the
   `checksum` the index or the lock records: a different archive is an error, and nothing
   else is tried. It says so: `warning: zlog 1.4.0: https://github.com/jdoe/zlog cannot
   be fetched: taken from its mirror`. The lock is unchanged: same `source`, `resolved`
   and `checksum`. With a lock, the mirror is the one the index's clone in the store
   names; a machine that has neither the package nor that clone fetches the index once,
   and a failure to do so is not an error (a locked build needs no index, 5.5). Never
   with `--offline` (5.5); never for a tag that resolves to another
   commit (a moved tag is an error, 5.10 rule 6); never for a `git` dependency of a
   manifest, which has no mirror. The archive is downloaded to a file and unpacked by
   pieces, as a built package (5.7 rules 3 and 6).

8. **Paths** *(`T/kqp_index`, `NT/index_test.kq`)*. A package's file is at a path
   given by its name, in lower case, as crates.io lays out its index, so that no
   directory holds thousands of files:

   | Name | Its file |
   |---|---|
   | one character, `a` | `1/a.toml` |
   | two, `ab` | `2/ab.toml` |
   | three, `abc` | `3/a/abc.toml` |
   | four or more, `zlog` | `zl/og/zlog.toml` (the first two characters, then the next two) |

   `index.toml` and `names` stay at the root. A `<name>.toml` elsewhere is not read, and
   `index check` refuses it. Indexes written before are rewritten (no format
   compatibility before 1.0): `koloq index layout <dir>` moves each file to its path, in
   one commit.
9. **`names`** *(`T/kqp_index`)*: every package of the index, one name a line, sorted (byte
   order), ending with a line ending. `publish` adds a new name to it in the commit that
   adds the package; `index check` refuses an index whose `names` is not exactly its
   packages. It is the listing an index has, which `kqapp search` reads; nothing else reads
   it.

*(tested by `NT/index_test.kq`)*

## 5.5 Offline mode

With `--offline`:
1. no git repository and no index is fetched; a git source needs its clone already in the
   store, an index dependency the index clone;
2. a package the lock records and the store holds needs neither;
3. with a lock, a package missing from the store is taken from `vendor/` (6.17);
4. path dependencies are unaffected.

`--offline` concerns resolution only: `release --push`, `release --publish` and `publish`
use the network whatever it says.

*(tested by `NT/git_source_test.kq` (`test_offline_*`), `NT/vendor_test.kq`, `T/layout`)*

## 5.6 Several indexes

*(`T/multi_index`, `T/kqp_index`)*

1. **Each dependency comes from one index, the one it names**, and nowhere else: a name
   is never looked up in several indexes. Otherwise a version published under the same
   name in another index — a public `acme-auth 99.0` beside a private `acme-auth` — could
   replace the expected package (*dependency confusion*).
2. **The default index** is called `koloq`: `--index`, else `KOLOQ_INDEX_URL`, else the
   official index (5.4 rule 2). The other indexes are those of the root's `[indexes]`
   (2.16). `--index <name>`, for every command, is looked up in `~/.koloq/config.toml`
   (7.4) — in a project as outside one (`search`, `info`, and `kqapp`).
3. **A package of the official index depends on the official index only** (and on
   public git sources): `publish` to it refuses an `index = "…"` dependency (6.16). A
   public package must not require a private access. A private index's packages may
   depend on the official index.
4. The lock records each package's index URL (4.1).

### 5.6.1 Declaring a private index

1. **Make** a git repository, on any host, with an `index.toml` at its root (5.4 rule 6):
   `name = "acme"`, and `require-signature = true` for an index whose built packages must
   be signed.
2. **Name it in the project** (`[indexes]`, 2.16), and give the machine what it needs to
   reach it and whom to trust (`[index.acme]` and `[auth."<host>"]`, 7.4).
3. **Reach it.** `koloq` clones the index with `git`, which uses its own credentials (an
   SSH key, a credential helper); the built packages it names are downloaded with the
   credentials of 5.8.
4. **Publish to it**: `koloq publish --index acme --push` where one may push, else
   `--pull-request` (6.16).

## 5.7 Downloading

*(`T/kqp_download`)* How `koloq` and `kqapp` download a built package (a `kqp` source and its
`mirrors`, an index's `[[versions.kqp]]`, an application `kqapp` runs or installs) or an
index's source mirror (5.4 rule 7). An `ssh://` URL is fetched over SSH (rule 10); an
`oci://` or `oci-layout:` address from a registry or a layout (5.11); the
other rules are those of HTTPS.

1. **HTTPS only.** An `http://` URL is refused (`http://h/…: only https is used to
   download`), except to `localhost`, `127.0.0.1` and `::1` (the tests). A path or a
   `file://` URL names a local file, which may stand in a list of `urls` too.
2. **Redirections**: 5 at most; one from HTTPS to HTTP is refused; credentials (5.8) are
   not sent past a redirection to another host.
3. **Streamed and checked.** The body is written to a file of the store's `tmp/` as it
   arrives, its SHA-256 computed on the way, then the file is renamed into place (5.2).
   A file whose checksum is not the one expected is removed: the store keeps nothing of it.
   An archive is unpacked the same way,
   by pieces (rule 6).
4. **By content.** When the store already holds an archive of the SHA-256 expected,
   nothing is downloaded, whatever the URL.
5. **Time limits**: 30 s to connect, 60 s without a byte received, no limit on the whole.
   `KOLOQ_HTTP_TIMEOUT` (seconds) replaces both. *(net.http's two limits.)*
6. **Size**: 1 GiB at most, `KOLOQ_MAX_DOWNLOAD` (a size, `512M`, read as `--heap-size` reads one:
   `k`, `m`, `g` of 1024, case-insensitive, an optional `b`, a fraction) to change it. A
   `Content-Length` above the limit is refused before the body is read; a body that
   exceeds it is stopped. **What an archive unpacks to** — a `.kqp` (9.2), a source
   mirror (5.4 rule 7) — is limited too: 4 GiB at most, `KOLOQ_MAX_UNPACKED` (a size) to
   change it. An archive is decompressed and unpacked by pieces, each file written as it
   comes and its SHA-256 computed on the way, so that what is held in memory is a piece,
   never the archive; past the limit the unpacking stops, before the archive has been
   decompressed whole: `<file>: not a valid .kqp: unpacks to more than 4 GiB
   (KOLOQ_MAX_UNPACKED)` for a `.kqp`, `<what>: the source mirror <url>: unpacks to more
   than 4 GiB (KOLOQ_MAX_UNPACKED)` for a source mirror (the limit written in GiB, else
   MiB, else bytes). A small archive may decompress to far more than its size: decompressed
   whole, it would end the tool on the VM's `out of heap`.
7. **Retries and mirrors.** A network error or a 5xx response is tried again twice, after
   1 s then 4 s; a 4xx never is. The URLs of `urls` (5.4 rule 1), or a `kqp` source and
   its `mirrors` (2.4), are tried in order, the
   next one after the retries, after a 404, or after a wrong checksum; the last error
   names them all.
8. **Progress**: one line on standard error, on a terminal and above 1 MB only.
9. **Proxy**: `HTTPS_PROXY`, `HTTP_PROXY` and `NO_PROXY` (and their lowercase forms), for
   the archives and GitHub's API alike; the loopback is reached directly. An `http://`
   proxy only (net.http 7.1). A variable that is not a proxy's URL is
   an error: `the environment's proxy: proxy https://…: an http:// URL is expected`.
   `git` reads the same variables itself for the clones.
10. **SSH** *(`T/app_ssh`)*. An URL `ssh://[<user>@]<host>[:<port>]/<path>` names a file of
    a machine reached over SSH, wherever a download URL is taken: a `kqp` source and its
    `mirrors` (2.4), the `urls` of an index's `[[versions.kqp]]` (5.4 rule 1), an
    application `kqapp` runs or installs, an index's files for `kqapp` (`kqapp` 4.2).
    - **The path**: absolute, or under the remote home when it starts with `/~/`
      (`ssh://build-01/~/dist/zlog-1.4.0.kqp`); taken as written, not percent-decoded. A
      URL without a path, a port that is not a number, a path with a line break: refused
      (`ssh://build-01: an ssh:// URL names a file: ssh://[user@]host[:port]/path`). There is
      no short form `user@host:path`.
    - **The client** is the system's OpenSSH `sftp`, in batch mode (`sftp -b -`), its
      commands on its standard input: no command goes to a remote shell, and an account
      restricted to SFTP, or a Windows OpenSSH server, serves it. `koloq` and `kqapp` have
      no SSH of their own and keep no secret: the user, the port when the URL names none,
      the key, the agent and the known hosts are SSH's (`~/.ssh/config`). Batch mode asks
      nothing (`BatchMode=yes`): a key or an agent authenticates, and a host whose key is
      not yet known is refused — accept it once with `ssh <host>`. The host's key is always
      checked. `KOLOQ_SFTP` names another client (the tests' stand-in); none on the
      `PATH`: `no sftp client on the PATH (OpenSSH)`.
    - **Size first** (rule 6): the file's size is asked (`ls -ln`) and one above the limit
      is refused before anything is copied; then the file is copied (`get`) into the
      store's `tmp/`, its SHA-256 computed, and checked as rule 3 says.
    - **Time**: 30 s to connect, `KOLOQ_SSH_TIMEOUT` (seconds) to change it; a connection
      that answers no keep-alive for a minute is closed (`ServerAliveInterval=15`,
      `ServerAliveCountMax=4`). Nothing is tried again (rule 7): a refusal of SSH does not
      pass; the next URL of a list is tried.
    - **The messages** are SSH's own last line: `ssh://build-01/…: Permission denied
      (publickey)`, `ssh: connect to host build-01 port 22: Connection refused`; a file the
      machine lacks: `ssh://build-01/…: no such file`.
    - Credentials (5.8) and proxies (rule 9) are not SSH's: `~/.ssh/config` says them
      (`ProxyJump`).

## 5.8 Credentials

*(`T/kqp_auth`, with the deviation of rule 4)*

1. **Per host**, in `~/.koloq/config.toml` (7.4), an `[auth."<host>"]` table says how to
   authenticate, **never with the token itself**:

   | Key | Rule |
   |---|---|
   | `header` | the header sent; default `Authorization` |
   | `scheme` | what precedes the token in the header; default `Bearer` for `Authorization`, none for another header |
   | `token-env` | the variable that holds the token |
   | `token-command` | a command, a list of strings, that prints the token |
   | `netrc` | `true`: the login and password of `~/.netrc` for that host, sent as Basic |

   Exactly one of `token-env`, `token-command`, `netrc`. The host is compared exactly,
   without wildcards.
2. **`github.com` and `api.github.com`** have a default entry: `GH_TOKEN`, else
   `GITHUB_TOKEN`, else `gh auth token` (9.8 rule 3). An explicit entry replaces it.
3. **`token-command`** runs without a shell, with `koloq`'s environment; its standard
   output, without its final newline, is the token. A failure or an empty output is an
   error that never quotes the output: `artifacts.acme.com: token-command failed
   (status 1)`.
4. **The token is protected**: sent over HTTPS only (or to the loopback, the tests), to
   that host only, never past a redirection to another host (5.7 rule 2); never printed,
   written to a file, nor passed on a command line. A `config.toml` that has `[auth]`
   entries and that others than its owner may read (POSIX: a read permission for its
   group or for others) is warned about once, when `koloq` or `kqapp` starts, even though
   it holds no secret: it says where the tokens come from. `warning: <file> may be read
   by others than its owner, and it says where your tokens come from: chmod 600 <file>`
   (a `diagnostic` event with `--json`).
5. **A refusal** (401, 403, or a 404 from a host with credentials) says where the token
   came from, without showing it: `acme-db 2.0.0: https://artifacts.acme.com/…: 401 (token
   from ACME_TOKEN)`; without credentials: `…: 401 (no credentials for
   artifacts.acme.com: see [auth] in ~/.koloq/config.toml)`.
6. The clone of an index or of a git source does not use these: git has its own.
7. **A registry** (`oci://`, 5.11 rule 6) is logged in to with an account and its password
   or access token, taken in this order:
   - its `[auth."<registry>"]` table (the host with its port when the address has one),
     with **`username`**, the account (not a secret), the password being the token of
     `token-env` or `token-command`; `netrc = true` gives both. Without `username`, the
     token is a registry token, sent as `Bearer` without going through the realm. `header`
     and `scheme` are ignored for a registry, `username` for an `https://` download:

     ```toml
     [auth."ghcr.io"]
     username  = "jdoe"
     token-env = "GHCR_TOKEN"
     ```
   - else **Docker's configuration**, read only: `$DOCKER_CONFIG/config.json`, else
     `~/.docker/config.json`: `credHelpers."<registry>"`, else `auths."<registry>"`
     (`auth`, base64 of `user:password`, or `identitytoken`), else `credsStore`; a helper
     is run as `docker-credential-<helper> get`, without a shell, the registry on its
     standard input (Docker Hub is `https://index.docker.io/v1/` there). `[oci]
     docker-config = false` (7.4) turns this off. Under Kubernetes, the pod's pull secret
     is such a file, mounted, named by `DOCKER_CONFIG`;
   - else anonymously: a public registry is read without an account.

   Rule 4 holds for the password and for the token obtained.

## 5.9 Whom a built package must be signed by

*(rule 1 for the index's packages a build takes and for `kqapp`, rule 2 by `publish` and
`index check`)* Besides the rules of 9.7 (a `kqp` source's
`signer`, the first key the lock keeps):

1. **An index the machine requires signatures from**: `[index.<name>]` of
   `~/.koloq/config.toml` (7.4) with `require-signature = true` and `signers = [...]`.
   Every built package taken from that index must be signed by one of those keys:
   `acme-db 2.0.0: signed by ed25519:77aa…, which index acme does not trust`; unsigned:
   `acme-db 2.0.0: not signed, but index acme requires a signature`. **The consumer
   enforces it**, from its own configuration: an index cannot loosen it.
2. **The official index**: a built package is signed by a key of its package's `signers`
   (5.4 rule 1), which the index's checks enforce (6.31); `koloq` checks it too when it
   takes one.
3. An `https://` URL or a `github:` shorthand outside an index needs `--checksum` or
   `--signer` (6.12).

## 5.10 The official index

*(What `koloq` does is implemented (`T/kqp_index`): `publish` refuses a dependency on another index and an
unsigned or foreign-signed `.kqp`, records the first signer; `index check` checks a pull
request, the names, and with `--remote` every URL and tag. The repository, its review,
its merge, the mirror's copy and the weekly job belong to the `koloq` organisation's
automation, which runs `koloq index check`; it does not exist yet. `owners` is written by
that review, not by `koloq`. Publishing without a token (rule 10) is not implemented.)*

1. **Where.** A git repository of the GitHub organisation `koloq` (a static
   index, additions by pull request, no server to run), `koloq-lang/index`. Its `index.toml`
   has `name = "koloq"` and `require-signature = true`.
   - **Its addresses**: `https://github.com/koloq-lang/index.git` for git (publishing,
     `index check`), and **`https://index.koloq.org/`** for reading over HTTPS: the
     repository served by GitHub Pages under a domain of the project's (a `CNAME` of
     `index.koloq.org`), so that the index can move to another host without changing
     the tools that have its address built in (5.4 rule 2).
   - **A staging index first**: `koloq-lang/index-staging`, read at
     `https://index-staging.koloq.org/`, `name = "staging"`, with the same checks and
     automation, where they are tried end to end; it may be reset at any time and is
     nobody's default; its repository and its Pages are in service. The official index
     is the default index of `koloq` and `kqapp` (5.4 rule 2).
2. **Public sources only.** Every version has its public git source, `resolved` and
   `kqsum2`. A built package is accepted only if the index's checks rebuild it identically
   (`koloq verify-build`, 6.26), and only if it is signed by a key of its package's
   `signers`. Packages without public sources go to a private index (5.6.1). **Every
   version has a licence**: the manifest's `license` (2.2), an SPDX expression;
   `publish` and `index check` refuse a version without one (`zlog 1.4.0: no license: a
   package of the official index declares one`).
3. **Owners.** The first publisher of a name becomes its first owner (`owners`, GitHub
   accounts written `github:<login>`); a new name, and a change of `owners` or `signers`,
   is reviewed by a person. The first built package of a package adds its key to
   `signers` in the same pull request.
4. **Names.** Refused: the names of the standard library's modules, `std`, `koloq`, and a
   name at edit distance 1 from an existing one (`zlogg` beside `zlog`) unless a person
   accepts it.
5. **The mirror.** When a pull request is merged, the index's automation downloads
   each new built package and the version's sources, checks their checksums, copies them
   to the mirror (first the releases of `koloq/kqp-mirror`, one release per package),
   and adds the mirror's URL to `urls` and to `mirror`, in a second commit. An archive
   stays available even if its author removes it.
6. **The periodic check.**
   - **Every week**, each original URL is checked: present, same size and `ETag`, and
     fully downloaded and checksummed when either changed or the server gives neither;
     each git source's tag still points at `resolved`.
   - **Every month**, the whole mirror (SHA-256 and `kqsum2`).
   - **A difference** opens an issue addressed to the package's owners. After four weeks
     without a fix, the automation removes the original URL from `urls` (the mirror
     remains). A moved tag is reported, never followed: `resolved` stands.
   - A report of each run is published: what was checked, what is missing, what was
     removed.
   The same check runs anywhere as `koloq index check --remote` (6.31).
   > **Deviation.** `--remote` downloads and checksums every URL in full at
   > each run instead of comparing its size and `ETag` first: the weekly check is
   > therefore as thorough as the monthly one, which the staging index's automation
   > does not run separately (`koloq-lang/index-staging` `.github/workflows/periodic.yml`,
   > with `report.sh` for the issues and the removal after four weeks).
7. **A new ABI identity** (before 1.0, every toolchain version has one): dependencies fall
   back to their sources (9.5 rule 2); `kqapp` takes the highest version
   built for the runtime's ABI. The author publishes a new version; the index's
   automation checks, it never builds nor signs for an author.
8. **Where its checks run** *(`T/kqp_index`, `T/kqp_trust`)*: `index check` builds the packages of a pull
   request (6.31 rule 4) without running their tools, within its limits; the automation
   runs it on a disposable machine, with no secret, and with no network once the
   dependencies are fetched. A package's code is compiled there, never executed.
   `index check --fetch-only`, then `--offline` (6.31 rule 6) make the two
   passes; the official index runs the second in an empty network namespace on its Linux
   runners (`unshare --net`). Cutting the network is the automation's, on any system:
   the check is the same on each, a `.kqp` being the same bytes everywhere.
9. **Removal and reports**. A published version is never deleted, only yanked (5.4
   rule 4). A person of the organisation removes one for a legal reason or malicious
   code, yanks a malicious one at once, and the periodic report (rule 6) says what was
   removed and why. The repository has a `SECURITY.md`: a malicious package, a stolen or
   squatted name, a compromised key or a flaw of the automation is reported privately
   (GitHub's private vulnerability reporting), never in a public issue.
10. **Not implemented: publishing without a token** (described here, not carried
    out). PyPI's *Trusted Publishing* needs a server to check the publisher's
    CI identity; this index has none (rule 1), and an author's CI cannot open a pull
    request on `koloq`. Instead the index will fetch new versions:
    - **watching**: a package's file may declare `watch = true`; the index's automation
      looks, every hour, for new `v<version>` tags of its git source, takes the `.kqp` of
      the tag's GitHub release when there is one, runs `index check --verify-build` and
      opens the pull request itself;
    - **merging without a person** a new version of an existing package whose `owners`
      and `signers` do not change and whose checks pass; a person still reviews a new
      name, a change of owners or keys, a name close to another;
    - **signing** stays the author's, in the author's CI with the author's key (or no
      `.kqp`, sources only): the index never signs for an author (rule 7);
    - **a model workflow** for the author's repository (`koloq new --ci github`, or in the
      guide): on a tag, build, `pack --sign`, create the release.

## 5.11 OCI registries and layouts

*(`NT/oci_test.kq`, `NT/oci_registry_test.kq`, against the stand-in registry of
`tests/pkg/programs/oci_mock`)* A built package may be kept in an OCI registry (Docker's,
GitHub's, GitLab's, ECR, ACR, Harbor, Quay…), beside a team's container images, or in an
OCI layout on disk. **The registry is one more source, not a catalogue**: an `oci://`
address is taken wherever a download URL is (5.7), and the index still says which versions
exist, which are yanked, and their checksums. Neither the `.kqp`, nor the index, nor the
signature changes.

1. **The address.**

   ```
   oci://<registry>[:<port>]/<repository>:<tag>
   oci://<registry>[:<port>]/<repository>@sha256:<64 hex digits>
   oci://<registry>[:<port>]/<repository>:<tag>@sha256:<64 hex digits>
   ```

   - `<repository>` follows OCI's grammar: lowercase letters and digits, separated by
     `.`, `_`, `__` or dashes, components joined by `/`.
   - **A tag or a digest is required**: `oci://ghcr.io/acme/zlog: an oci:// address names
     a version: oci://<registry>/<repository>:<tag> or @sha256:<digest>`. There is no
     implicit `latest`, and the tags of a repository are never listed.
   - A digest names a manifest or an index (what the registry gives at a push); with a tag
     and a digest, the digest wins and the tag is not read.
   - HTTPS only; HTTP for `localhost`, `127.0.0.1` and `::1` (the tests).
   - `docker.io` is reached at `registry-1.docker.io`; no `library/` is added.
   - Wherever a download URL is taken: a `kqp` source and its `mirrors` (2.4), the `urls`
     of a `[[versions.kqp]]` (5.4 rule 1), an application of `kqapp`. The trust is that of
     an `https://` URL: a checksum or a signer (5.9 rule 3, `kqapp` 2.1 rule 1).
2. **What is stored.** A built package is an OCI image manifest (Image 1.1) whose
   `artifactType` is `application/vnd.koloq.kqp.v1`, whose configuration is OCI's empty
   descriptor (`application/vnd.oci.empty.v1+json`, `{}`), and whose **one layer is the
   `.kqp`, byte for byte**, of type `application/vnd.koloq.kqp.v1.tar+gzip`: **the layer's
   digest is the archive's SHA-256**, the checksum the index and the lock name. Its
   annotations: `org.kq-lang.kqp.name`, `.version`, `.abi`, `.profile`, and `.signer` for
   a signed archive; the layer's `org.opencontainers.image.title` is the archive's file
   name (9.6 rule 1). The manifest is compact JSON, its keys in a fixed order, without a
   date: the same archive gives the same manifest, hence the same digest, at every push.
   **The annotations never count**: once pulled, the archive is checked as any other (9.2
   rule 4, 9.7).
3. **A version's index.** Under the tag of a version — the version, `+` written `_`
   (`2.0.0+build.7` is tagged `2.0.0_build.7`) — is an OCI image index, of the same
   `artifactType`, annotated with the package's name and version, that lists one manifest
   per build, each annotated with its `abi` and its `profile`, in that order. Adding a
   build reads the index, adds the manifest and pushes the index: the same build (same
   ABI identity and profile) with the same manifest leaves it as it is; with another
   manifest it is an error, never a replacement: `oci://ghcr.io/acme/zlog:1.4.0 already
   has a release build for koloq-1.0.0-beta.5+f7, with other bytes`. A tag that gives a
   manifest alone is read as an index of one build.
4. **Which build is pulled.** With a checksum expected (the lock's, the index's, a `kqp`
   source's, `--checksum`): the build whose layer has that digest, and no other (`…: no
   build whose archive is sha256:… (the index has: debug for koloq-…, release for
   koloq-…)`). Otherwise, the build of the runtime's ABI identity (the toolchain's for
   `koloq`, the installed VM's for `kqapp`) and of the profile (`release`, or `kqapp
   --profile`): `oci://ghcr.io/acme/zlog:1.4.0: no release build for
   koloq-1.0.0-beta.5+f7 (the index has: …)`. The layer is then pulled by pieces, written
   as it arrives, its digest computed on the way (5.7 rules 3 and 6): `…: the registry gave
   other bytes (sha256:…)`.
5. **An OCI layout on disk** (Image 1.1: `oci-layout`, `index.json`, `blobs/sha256/`), a
   source without a network:

   ```
   oci-layout:<directory>:<tag>
   oci-layout:<directory>@sha256:<64 hex digits>
   ```

   The tag follows the last `:` after the last `/` or `\` (a Windows drive stays in the
   path). A relative directory is taken from the current directory, from the project for a
   dependency (as a `path` dependency), and is recorded relative to the project in the
   lock. A layout holds several packages: a tag is the
   `org.opencontainers.image.ref.name` of an entry of `index.json`, written
   `<name>-<version tag>` (`zlog-1.4.0`), and names a version's index as in rule 3.
   `--offline` reads it. Its trust is that of a local file (`kqapp` prints its `sha256`).
   `koloq pack --oci-layout <directory>` adds an archive to one (6.25). Errors:
   `oci-layout:/srv/x:zlog-1.4.0: not an OCI layout (no oci-layout file)`, `…: no such
   tag (the layout has: acme-db-2.0.0, zlog-1.3.0)`, `…: blob sha256:… is missing`.
6. **Authentication** (Distribution's token authentication). A request is first sent
   without a token; a `401` whose `WWW-Authenticate` is `Bearer realm=…,service=…,scope=…`
   is answered by asking the realm for a token of the repository's scope
   (`repository:<repository>:pull`, `pull,push` to push), anonymously or with the
   account of 5.8 rule 7 in Basic; a `401` with `Basic` is answered with the account. A
   token is kept for the command's time, per scope, never written. The realm may be
   another host (`ghcr.io/token`, `auth.docker.io`): it receives the account, which is
   the protocol; a realm in HTTP off the loopback is refused. **A blob stored elsewhere**:
   a registry may redirect a blob to a storage of another host (S3, a CDN): the token is
   sent to the registry only, never past a redirection to another host (5.7 rule 2).
7. **Pushing** (`publish --upload oci://…`, 9.8): the layer (skipped when a `HEAD` says
   the registry holds it) — one `PUT` up to 8 MiB, otherwise `PATCH` chunks of 8 MiB then
   the closing `PUT` —, the empty configuration, the manifest by its digest, then the
   version's index under the version's tag (rule 3).
8. **Attestations.** A builder's attestation is a manifest of
   `artifactType` `application/vnd.koloq.kqp.attestation.v1` whose `subject` is a
   build's manifest (not the version's index). It is found by the referrers API
   (`GET /v2/<repository>/referrers/<digest>?artifactType=…`, the filter applied again by
   the client), else, when that route answers 404, by the index under Distribution 1.1's
   **fallback tag** `sha256-<64 hex digits>` of the subject; pushed with its `subject`,
   and added to that fallback index when the registry's answer has no `OCI-Subject`
   header. No tag of Koloq's own: the standard one is read and written by ORAS, cosign and
   Notation alike. In a layout, the manifests of `index.json` whose `subject` matches.
   `koloq` and `kqapp` read none: the client serves the deployment tools.
   **The signed `.kqp` stays the only trust** (5.9, 9.7): cosign and Notation signatures
   are neither required nor read.
9. **A refusal** says where the account came from, without showing it (5.8 rule 5):
   `zlog 1.4.0: oci://ghcr.io/acme/zlog:1.4.0: 401 (user jdoe, token from GHCR_TOKEN)`,
   `…: 401 (credentials from ~/.docker/config.json, helper osxkeychain)`, `…: 401 (no
   credentials for ghcr.io: see [auth] in ~/.koloq/config.toml, or docker login)`. A
   refusal, a missing tag or build, a network failure or other bytes pass to the next URL
   of a list (5.7 rule 7); a network failure or a 5xx is tried again first.
10. **Limits**: those of 5.7 (time, size before the body is read when the manifest gives
    it); a manifest or an index is read whole, 4 MiB at most.
