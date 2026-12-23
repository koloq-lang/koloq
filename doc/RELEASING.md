# Releasing Koloq

How a build `b<N>` is published, from the commit that cuts it to the channels that carry it.
Two tools do the work: `build/version.sh release` starts a release on the maintainer's
machine, and the workflow `published` (`.github/workflows/published.yml`) does what follows
the publication on GitHub. The version and the build number themselves are described in
[BUILDING.md](BUILDING.md).

## Before the release

- `main` holds what the build is to bring, pushed, with its checks green.
- `CHANGELOG.md` holds the section of the build, written by hand: what was under
  `## Unreleased` moves under `## <version>+b<N>` (`## 1.0.0-rc.3+b38`), with a first
  paragraph that says what the build is and whether its ABI changed. `b<N>` is the build
  number `VERSION` gives (`build = 38`). That section becomes the release's notes.
- The secrets of the repository are set (see [The secrets](#the-secrets)).

## 1. Cut and build: `build/version.sh release`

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
(`$TMPDIR/koloq-b<N>-notes.md`, or the path given as a second argument).

**It pushes nothing and starts nothing.** It ends by printing the steps below with their
exact commands.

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
