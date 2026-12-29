# Releasing Koloq

How a build `b<N>` is published, from the commit that cuts it to the channels that carry it.
**A build is published with one script, [`build/release.sh`](#the-script-buildreleasesh)**,
run on the maintainer's machine. It runs `build/version.sh release`, pushes, starts the
workflow `release`, publishes the draft it makes and reopens `main`; the workflow `published`
(`.github/workflows/published.yml`) does what follows the publication on GitHub. The version
and the build number themselves are described in [BUILDING.md](BUILDING.md).

## The script: `build/release.sh`

```sh
build/release.sh [--dry-run] [--seed] <version>      # build/release.sh --seed 1.0.0-rc.3
```

It never waits for a run. Each call reads where the release is, does what can be done now,
and stops, saying what it waits for. **Run it again with the same arguments** when that has
ended, as many times as needed, until it says `DONE`.

| exit | meaning |
|---|---|
| `0` | the release is finished (with `--dry-run`: the step it would do was printed) |
| `3` | waiting: the message says for what; run it again after |
| `1` | failed or refused: the message says why and what to do by hand |
| `2` | usage |

| option | |
|---|---|
| `--dry-run` | prints the state read and the next step; changes nothing, here or on GitHub |
| `--seed` | once `published` has passed, moves `build/seed.txt` to this build (step 6) |

**What it prints**: `release.sh: state: ...` (`VERSION`, `main` against `origin/main`, the tag
here and on `origin`), then a line per step, and last `WAITING:`, `FAILED:` or `DONE:`.

**Where it runs**: a clone on `main`, the tree clean, level with `origin/main`, able to build
the toolchain -- the development environment activated (`KOLOQ_STD_BIN`, `KOLOQ_STD_LIB`,
`KOLOQ_STD_DOC`; [BUILDING.md](BUILDING.md), section 2), checked before anything is cut --,
with `gh` signed in with the right to push,
run workflows and edit releases. Its commits and its tag are authored by
`Koloq contributors <noreply@koloq.org>`. The first call runs `build/build.sh all`; the
others take about a minute at most.

**Where the state is**: in facts only, no file of its own -- `VERSION`, the commits and the
tag here and on `origin`, the runs of the workflows, the release. The notes are kept in
`target/release-b<N>/notes.md` (not tracked); edit them there before the publication if need
be.

**What it does by itself, once**: the `release` run is asked for only when none exists for the
tag, after a green N3 under musl on arm64 on the cut commit; a run that failed **only**
because macOS had no runner (a macOS job that ran no step) is rerun once
(`gh run rerun <id> --failed`). Every other failure stops it, naming the jobs.

**What it never does**: force, `reset --hard`, delete a tag or a release. A state it cannot
read (a tag not pushed while `main` moved, for one) stops it with what to look at.

The sections below are the steps it takes, and what to do by hand when it stops.

## Before the release

- `main` holds what the build is to bring, pushed, with its checks green.
- `CHANGELOG.md` holds the section of the build, written by hand: what was under
  `## Unreleased` moves under `## <version>+b<N>` (`## 1.0.0-rc.3+b38`), with a first
  paragraph that says what the build is and whether its ABI changed. `b<N>` is the build
  number `VERSION` gives (`build = 38`). That section becomes the release's notes.
- The secrets of the repository are set (see [The secrets](#the-secrets)).

## 1. Cut and build: `build/version.sh release`

The script's first step:

```sh
build/version.sh release 1.0.0-rc.3
```

It refuses to start unless:

- the current branch is `main`, level with `origin/main` (nothing to pull, nothing to push);
- the tree is clean (`git status` shows nothing);
- the version is SemVer, without build metadata (`1.0.0-rc.3`, `1.0.0`): the build number is
  `VERSION`'s, never part of the version;
- the build is still `dev`, and neither the local repository nor `origin` has the tag `b<N>`;
- `CHANGELOG.md` has the section `## <version>+b<N>`.

Then it runs `build/version.sh set-version <version>`, `build/version.sh cut` (a commit of
the version files alone, and the tag `b<N>`) and `build/build.sh all`, and writes the
release notes, from the build's section of `CHANGELOG.md`, into a file
(`target/release-b<N>/notes.md` from the script; by hand, `$TMPDIR/koloq-b<N>-notes.md` or the
path given as a second argument).

**It pushes nothing and starts nothing**: `build/release.sh` does the steps below. If its build
fails after the cut, fix it and run `build/release.sh` again: it builds again before it pushes.

## 2. Push the commit and the tag

```sh
git push origin main
git push origin b<N>
```

A plain `git push` does not push tags: the release workflow needs `b<N>` on GitHub.

## 3. Build the release

The release workflow publishes a build only when the N3 under musl on arm64 has passed on
its commit (its job `n3-verdict`): the push of step 2 starts `n3-musl-arm64.yml`. Once it is
green:

```sh
gh workflow run release --ref b<N> -f targets=all
```

Its job `publish` creates the release `b<N>` as a **draft**, with every archive and package,
`SHA256SUMS` signed with minisign (`koloq.pub`), and a provenance attestation per file.

## 4. Publish

When the release run has passed, give the draft its notes, then publish it:

```sh
gh release edit b<N> --notes-file <the notes file>
gh release edit b<N> --draft=false
```

A version with a pre-release suffix (`1.0.0-rc.3`) is published as a pre-release, which
GitHub keeps out of `releases/latest`.

## 5. What follows, by itself: the workflow `published`

Publishing the release starts `published`. In order:

| job | what it does |
|---|---|
| `plan` | reads `SHA256SUMS` of the release, checks its signature with `koloq.pub`, and takes the version from the archives' names. A release without `SHA256SUMS` (a bootstrap seed published by hand) stops here. |
| `channels` | calls `channels.yml` with the tag: the apt repository (`koloq-lang/apt`), the Homebrew formulas (`koloq-lang/homebrew-tap`), the scoop manifests (`koloq-lang/scoop-bucket`). winget stays by hand (`gh workflow run channels.yml -f tag=b<N> -f dry_run=false -f winget=true`). |
| `index` | writes the URL and the SHA-256 of the release's Linux x86_64 archive into `.github/toolchain.env` of `koloq-lang/index` and commits it to its `main` (the index checks packages with the latest published toolchain); then starts the index's `periodic`, which must pass and install the new version. |
| `site` | starts `site.yml` of `koloq-lang/website` with the tag: the site is checked with the release and deployed. |
| `verify` | checks that apt (`binary-amd64` and `binary-arm64`), the Homebrew formula and the scoop manifest carry the version (`1.0.0~rc.3+b38` for apt, `1.0.0-rc.3+b38` for the others). One that does not fails the run and says which. |

`index` and `site` run side by side once the channels are done; `verify` runs last.

**Again, by hand.** Each step can run again: a file already up to date is not committed again.
After fixing what made a run fail:

```sh
gh workflow run published -f tag=b<N> -f dry_run=false
```

**A dry run** (`-f dry_run=true`, the default by hand) shows what would change -- the
channels' files, the index's `toolchain.env` and its diff, the runs it would start -- and
pushes and starts nothing; the checks of the channels then only warn.

## 6. The seed, when it moves

When the bootstrap seed moves to this build, `build/seed.txt` names the release's `kqc`,
`kqa` and `kql` packages and their SHA-256, as the release's `SHA256SUMS` gives them, in a
commit of its own; `build/seed.sh fetch` downloads them into an empty cache and checks them.
See the seed in [BUILDING.md](BUILDING.md).

## 7. Back to dev

```sh
build/version.sh reopen
git push origin main
```

`reopen` makes the commit that sets the build to `b<N+1>`, status `dev`.

## The secrets

Set in the settings of `koloq-lang/koloq`, by its administrators only.

| secret | used by | what it needs |
|---|---|---|
| `MINISIGN_SECRET_KEY`, `MINISIGN_PASSWORD` | `release` | the project's minisign key; `koloq.pub` is its public half |
| `APK_SECRET_KEY` | `release` | the key that signs the Alpine packages |
| `KOLOQ_CHANNELS_TOKEN` | `channels` | a fine-grained token: Contents, read and write, on `koloq-lang/homebrew-tap`, `koloq-lang/scoop-bucket` and `koloq-lang/apt` |
| `APT_GPG_PRIVATE_KEY`, `APT_GPG_PASSPHRASE` | `channels` | the key that signs the apt repository |
| `WINGET_TOKEN` | `channels`, with `winget` | a classic token, scope `public_repo`, of the account whose fork of `microsoft/winget-pkgs` opens the pull requests |
| `KOLOQ_PUBLISH_TOKEN` | `published` | a fine-grained token: Contents and Actions, read and write, on `koloq-lang/index`; Actions, read and write, on `koloq-lang/website` |

A fine-grained token expires: renew it before its date, or the next publication fails at
the step that uses it.
