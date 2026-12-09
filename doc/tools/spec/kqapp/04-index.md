# 4. The index over HTTPS or SSH

**Status: implemented (`T/app_index`), the files' paths (4.1 rule 1) and the official
index's base (4.2 rule 6) included; the official base is behind a switch until the index
opens.** `kqapp` reads an index (`koloq` 5.4) without `git`: over HTTPS, or over SSH
(`T/app_ssh`), file by file, never cloned.

## 4.1 What is read

1. One file per package: `<name>.toml`, at its path in the index (`koloq` 5.4 rule 8:
   `zl/og/zlog.toml`) (its versions, their `[[versions.kqp]]`, `yanked`:
   `koloq` 5.4 rule 1). `run`, `install`, `upgrade`, `list` and `info` need nothing else;
   `search` reads `names` too (2.9). `index.toml` (`koloq` 5.4 rule 6) binds the index's
   publishers, not its readers: it is not read, the machine's policy being
   `config.toml`'s (rule 4 of 4.2).
2. Their format is `koloq`'s; a file that does not parse is an error naming the file as
   it is kept (4.4 rule 1; the file itself for an index read from a directory):
   `<home>/app-index/<host>/<path>/zl/og/zlog.toml: zlog: malformed index entry: the
   text is not TOML`.
3. A missing `<name>.toml` (404) is `zlog: not in the index <name> (<base>)`. Through
   GitHub's API, a private repository the token cannot read answers 404 too.

## 4.2 Which index, and its base

The **HTTPS view** of an index is a base URL `https://…/` under which `<base>index.toml`
and `<base><path of name>.toml` (`<base>zl/og/zlog.toml`) are the files of the index's
default branch. Any static host
serves one (GitHub Pages, a bucket, a web server over a checkout).

1. **Which index**: `--index`, else `KOLOQ_INDEX_URL`, else the official index (`koloq`
   5.6 rule 2).
2. **A name** (`--index acme`): the table `[index.acme]` of `config.toml` (5.3). Its
   `ssh` or its `http` is the base; without either, its `url` is taken as rule 3 says. A name with no
   such table is an error: `--index acme: no such index in <file> (give its URL, or
   [index.acme] http = …)`; a table with neither `http` nor `url` too: `[index.acme] in
   <file>: neither http nor url`. A value of `--index` or `KOLOQ_INDEX_URL` is a name
   when it holds no `/`, `\` nor `://` and is not an existing path.
3. **An URL**:
   - a GitHub repository, `https://github.com/<owner>/<repo>[.git]`: the base is derived,
     `https://raw.githubusercontent.com/<owner>/<repo>/HEAD/`; with GitHub credentials
     (`koloq` 5.8 rule 2) — a private index — the files are read through the API
     instead, `<api>/repos/<owner>/<repo>/contents/<file>` with
     `Accept: application/vnd.github.raw` (`<api>` is `https://api.github.com`, or
     `KOLOQ_GITHUB_API`, 5.1);
   - an `ssh://…/` URL: the directory of a checkout of the index on a machine reached over
     SSH, its files read with `sftp` (`koloq` 5.7 rule 10); an URL ending in `.git` (a
     repository, not its files) is an error, `ssh://…/index.git: a git repository: kqapp
     reads an index's files: give the path of a checkout ([index.<name>] ssh = "ssh://…/")`;
   - the `url` of a table of `config.toml`: that table's `ssh` or `http`, else rule 3's first
     case;
   - another URL ending in `.git`, that no table names with an `http`: an error, `<url>: a
     git index: kqapp reads it over HTTPS: give its address in ~/.koloq/config.toml
     ([index.<name>] http = "https://…/"; on GitLab <host>/<path>/-/raw/<branch>/, on
     Gitea or Forgejo <host>/<path>/raw/branch/<branch>/)`;
   - any other `https://` URL: the base itself (the command line overrides the
     configuration);
   - a path, or a `file://` URL: a directory holding the index's files (a checkout of
     it), for an air-gapped machine and the tests; read as it is, without the cache.
4. **The policy** of the index (`require-signature`, `signers`, `koloq` 5.9) is that of
   the table of `config.toml` the index came from: by its name, or the table whose `url`
   or `http` is the URL given. An index chosen without `--index` — the official index, or
   `KOLOQ_INDEX_URL` — is named `koloq` and takes the policy of `[index.koloq]` when the
   configuration has that table, unless `KOLOQ_INDEX_URL` names another table or is the
   `url` or `http` of one, whose policy it then takes. An index given by `--index` as an
   URL no table names requires nothing of the machine; its `index.toml` still binds its
   publishers (`koloq` 5.4 rule 6).
5. **A private git index on another forge** needs no `git`: forges serve a repository's
   files over HTTPS with a token. Its table gives that address
   as `http`, and an `[auth."<host>"]` table how to authenticate (`koloq` 5.8):

   | Forge | `http` | `[auth]` |
   |---|---|---|
   | GitLab, hosted or not | `https://<host>/<group>/<repo>/-/raw/<branch>/` | `header = "PRIVATE-TOKEN"`, `scheme = ""` |
   | Gitea, Forgejo | `https://<host>/<owner>/<repo>/raw/branch/<branch>/` | `scheme = "token"` |
   | Bitbucket Cloud | `https://bitbucket.org/<workspace>/<repo>/raw/<branch>/` | the default (`Bearer`) |

   No forge but GitHub is recognised from its URL: a self-hosted one cannot be told from
   another by its address.
6. The official index has a fixed base, built into `kqapp`:
   **`https://index.koloq.org/`** (`koloq` 5.10 rule 1), its name `koloq`, its policy
   that of a `[index.koloq]` table when there is one, whose `http` also replaces the
   base. Until it opens (the switch `kqtc.pkg.index.OFFICIAL_INDEX_OPEN` is false), a
   command that needs an index when neither `--index` nor `KOLOQ_INDEX_URL` gives one is
   `error: no package index: pass --index <name | url> or set KOLOQ_INDEX_URL`. The
   staging index is named like any other: `--index https://index-staging.koloq.org/`,
   or a table `[index.staging]`.

## 4.3 Downloading

The files are downloaded as `koloq` 5.7 says (HTTPS only, the loopback for the tests,
redirections, time limits, size limit, retries, proxy), with the credentials of `koloq`
5.8 for their host (an `[auth."<host>"]` table, else GitHub's for GitHub's hosts). A
refusal names where the token came from, or where to give one (`koloq` 5.8 rule 5).
Over SSH, the files are fetched as `koloq` 5.7 rule 10 says; a file the index lacks is
missing, as a 404 is.

## 4.4 The cache

1. Each file read is kept as `<home>/app-index/<host>/<path>` with the `ETag` the server
   gave (`<path>.etag`): `<host>` is the base's host, `<host>_<port>` when the base names
   a port; `<path>` the base's path followed by the file's. An index on GitHub is kept
   under `github.com/<owner>/<repo>/`, whether read raw or through the API. An index over SSH
   is kept under `ssh/<host>[_<port>]/<path>`, and, without an `ETag`, read again each
   time it is needed.
2. A later read sends `If-None-Match`; a `304` keeps the cached file. A server that gives
   no `ETag` is read again each time.
3. A command reads each file once: `list` of ten installations of one package reads its
   `<name>.toml` once.
4. The cache is never a source of trust: an archive is held to the checksum the index
   gives, and to the signature the machine requires (4.6).

## 4.5 Offline

With `--offline`, only the cache is read; a file it lacks is an error: `zlog: --offline,
and the index acme has not been read on this machine`. A built package not in the home's
`kqp/` is an error too (2.1 rule 4).

## 4.6 Trust

Reading over HTTPS changes nothing to it. A clone gave no more than TLS does; what protects
is the archive's checksum the index gives (`[[versions.kqp]] checksum`) and the signature
the machine requires (`koloq` 5.9). A file served late by a cache (GitHub's keeps a few
minutes) can only delay a new version.

## 4.7 What stays `git`'s

Writing to an index (`koloq publish`, `publish --pull-request`) and checking one
(`koloq index check`) stay `koloq`'s, with `git`.
