# Building Koloq from scratch

Verified end to end on 2026-09-25 (macOS), and from a fresh clone on 2026-12-13 (Debian 13
on a 4-core cloud machine).

**The first `build/build.sh all`** on a fresh clone builds everything: the VM, then the
standard library, the compiler and the tools with the seed, then again with the new compiler.
It uses about two cores whatever the machine has, so its time depends mostly on the speed of
one core. As an order of magnitude, at commit `82a04ad`:

| machine | time | CPU | memory at peak |
|---|---|---|---|
| Mac mini M4 (10 cores) | 2 min 34 s | 272 s | 1.66 GiB |
| Scaleway DEV1-L (4 cores, 8 GB, Debian 13) | 17 min 43 s | 1 823 s | 1.7 GB |

After that, a build rebuilds only what changed: about 30 s when little did.

**Windows** has its own sub-section in each step below. The same
`build/build.sh` drives it from Git Bash; its `kqvm` step builds the C VM with MSVC
and CMake rather than the Makefile. **x64** was verified end to end on 2026-11-09, on the
frame-register VM: Windows 11 x64, MSVC 19.51, a full N3
(section 4). MSVC has no computed goto: the interpreter dispatches there by a `switch`, from
the one list of opcodes the GCC/Clang table is made of (`src/core/cpu.c`). **ARM64** uses the same scripts,
which pick the machine's architecture (`vm/build/msvc_windows.sh`), but it has not
been verified end to end on this VM.

## 1. System libraries

The C99 VM links four external libraries. BLAKE3 and Argon2 are vendored under
`vm/third_party/`, so there is nothing to install for those.

```bash
# macOS (Homebrew): bash too -- the build scripts need bash 4 or later, macOS ships 3.2
brew install pcre2 openssl@3 libffi pkg-config bash

# Debian / Ubuntu
sudo apt-get install -y pkg-config libpcre2-dev libssl-dev libffi-dev zlib1g-dev rsync

# Fedora / RHEL
sudo dnf install -y pkgconf-pkg-config pcre2-devel openssl-devel libffi-devel zlib-devel rsync
```

`rsync` is not a library of the VM: the checks (section 4) copy the tree with it. macOS has
it; a minimal Linux image often does not.

**OpenSSL 3.2 or later, 4.x included.** `crypto` uses `OSSL_set_max_threads`
(`openssl/thread.h`, new in 3.2). Check with `openssl version`. Debian 12 and Ubuntu 24.04,
with OpenSSL 3.0, do not build it; Debian 13 and Ubuntu 26.04, with 3.5, do. Homebrew's default `openssl` is now 4.x: the VM builds with it under
`-Werror` (4.1.0, 2026-11-10), as with `openssl@3`. The build takes the OpenSSL that
`pkg-config` finds first; to choose one, point it there:
`export PKG_CONFIG_PATH="$(brew --prefix openssl@3)/lib/pkgconfig"`, or give the Makefile
`KQVM_OPENSSL_PREFIX=$(brew --prefix openssl@4)`. The macOS CI keeps `openssl@3`, the
series Linux distributions ship.

**On macOS, OpenSSL is linked statically when it can be.** When the OpenSSL prefix holds
`libssl.a` and `libcrypto.a` (Homebrew's does), the Makefile links them into `kqvm`, as the
published builds do: loading OpenSSL's shared libraries costs about 1.3 ms at every start of
`kqvm`. Without them it links the shared libraries. Linux links the shared libraries: a
distribution's static `libcrypto.a` needs the libraries it was built with, which differ from
one distribution to another. `KQVM_OPENSSL_LDFLAGS` chooses by hand on both.

**Without a usable OpenSSL on the system, build it with `build/deps_openssl.sh`.** It
builds the release's OpenSSL version as static libraries into `$KOLOQ_DEVENV/deps` (or the
folder given), then `PKG_CONFIG_PATH=<deps>/lib/pkgconfig` or `KQVM_OPENSSL_PREFIX=<deps>`
points the VM's build at it. Do not configure OpenSSL with that folder as its prefix by hand.
OpenSSL writes its `OPENSSLDIR`, `ENGINESDIR` and `MODULESDIR` into `libcrypto.a`, so the
folder, and with it your home, ends up in `kqvm`. `build/dist.sh` then refuses the kit
("files that hold the path"). The script configures them as `/etc/ssl` and `/usr/local/lib/...`,
as the release builds do, so the VM reads the system's trust store (`/etc/ssl/cert.pem`,
`/etc/ssl/certs`). On a Linux that also has its own OpenSSL headers in `/usr/include`, other
libraries' `-isystem /usr/include` comes first, so name the headers and the archives:
`KQVM_OPENSSL_CFLAGS="-I<deps>/include" KQVM_OPENSSL_LDFLAGS="<deps>/lib/libssl.a <deps>/lib/libcrypto.a -ldl -pthread"`.

The VM binaries depend on the `.a` archives that `KQVM_OPENSSL_LDFLAGS` names (the prefix's `libssl.a` and
`libcrypto.a` on macOS, or the ones you name by hand on Linux): after `deps_openssl.sh` rebuilds them,
`make` relinks `bin/kqvm` by itself, with no `make clean`.

`pkg-config` is not strictly required — the Makefile falls back to `brew
--prefix`, which answers correctly on both Intel and Apple Silicon Macs — but
installing it lets the build *ask* where the libraries are instead of guessing,
which is what makes a non-standard prefix work.

Check at any time, without building anything:

```bash
make -C vm check-deps
```

It probes each library by compiling and linking against it, and if one is
missing it names the package and prints the install line for this machine's own
package manager. `build/build.sh kqvm` runs it before compiling, so a first
build on a bare machine stops with that list rather than with `pcre2.h: No such
file or directory` forty lines into a compile.

Each library is optional if its module is not needed — see the `KQVM_ENABLE_REGEX=0`
/ `_CRYPTO=0` / `_FFI=0` opt-outs documented in `vm/Makefile`.

### Windows

Install these tools, from a PowerShell (`winget`; the installers ask for elevation):

```powershell
winget install --id Git.Git --exact
winget install --id Microsoft.VisualStudio.BuildTools --exact --override "--passive --wait --add Microsoft.VisualStudio.Workload.VCTools --includeRecommended --add Microsoft.VisualStudio.Component.VC.Tools.x86.x64 --add Microsoft.VisualStudio.Component.VC.ASAN"
winget install --id Kitware.CMake --exact
winget install --id Ninja-build.Ninja --exact
winget install --id GitHub.cli --exact
```

- **Git for Windows** provides Git Bash, from which every script here runs.
- **VS Build Tools 18** (MSVC 19.51) with the C++ tools of the machine: the
  `VC.Tools.x86.x64` component above, or `VC.Tools.ARM64` on an ARM64 machine. The
  `VC.ASAN` component is what the gate's ASan sweep links.
- **GitHub CLI**, then `gh auth login`: the seed is a release asset of a private
  repository, whose public URL answers 404 (section 3).
- **vcpkg** at `<Dev>/vcpkg`, beside `Koloq` (or `$KOLOQ_VCPKG_ROOT`), at the commit
  the CI uses:

```bash
git clone https://github.com/microsoft/vcpkg ~/Dev/vcpkg
git -C ~/Dev/vcpkg checkout 4cb050be2cfa7a947cdd2dd1a70e24b17774c979
cmd //c "$(cygpath -w ~/Dev/vcpkg/bootstrap-vcpkg.bat)" -disableMetrics
```

The libraries come from vcpkg, triplet `x64-windows` or `arm64-windows`. **OpenSSL is
built with the overlay in this repository** (11 minutes for all of them on x64):

```bash
# Git Bash, NOT a vcvars shell (its own vcpkg would shadow this one)
~/Dev/vcpkg/vcpkg.exe install zlib pcre2 libffi openssl sqlite3 --triplet x64-windows \
    --overlay-ports="$(cygpath -m ~/Dev/Koloq/vm/vcpkg-overlays)"
```

`sqlite3` is not linked into the VM: the `db` module loads it at run time through
`lang.ffi`. The build copies `sqlite3.dll` beside `kqvm.exe`, and the install step puts it
into `$KOLOQ_STD_BIN`, where Windows finds it (the program's own directory first).
Without it the build only says so, and `db.open` fails at run time.

**Do not skip the overlay on ARM64.** Without it MSVC 18 miscompiles OpenSSL, and every
TLS handshake crashes the VM with `0xC0000005`, with nothing pointing at the cause.
[`vm/vcpkg-overlays/openssl/README.md`](../vm/vcpkg-overlays/openssl/README.md)
explains the bug, how to check the overlay was applied, and when it can go. On x64 the
overlay changes nothing; the same command serves both.

**Line endings.** The repositories' `.gitattributes` checks every text file out with LF,
whatever `core.autocrlf` says (Git for Windows sets it to `true`): the bash scripts run, and
the tests compare their outputs with references byte for byte. A plain `git clone` is enough.

A repository checked out before that rule may still hold CRLF files. Check it out again once
(`git status` must be clean, this rewrites the tree):

```bash
git read-tree --empty && git reset -q --hard HEAD
```

`git ls-files --eol | grep w/crlf` then names one file, on purpose:
`toolchain/tests/doc/samples/comment_crlf.kq`.

**The machine.** Three settings matter for the tests, not for the toolchain:

- **Developer mode** (Settings > System > Advanced; older builds: For developers). The
  `fs` suite creates symbolic links, which Windows allows only to an administrator or in
  that mode. `koloq` copies instead of linking, whatever the mode.
- **Smart App Control off** (Windows Security > App & browser control), on a machine that
  has it. It stops a freshly compiled, unsigned executable now and then, at random: a C
  test reads `BAD_COMMAND`, and passes when run again. The Code Integrity log says which
  (`Get-WinEvent -LogName Microsoft-Windows-CodeIntegrity/Operational`, event 3077).
  Turning it off may not be reversible without reinstalling Windows.
- **No sleep during a check.** A check takes about 40 minutes, and a machine that goes to
  sleep shows as timeouts.

`make check-deps` is Makefile-only; on Windows a missing library shows up at the
CMake configure step instead.

## 2. The development environment

A development environment is a directory of your choice that the builds install into, and
the files that activate it in a shell. `build/devenv.sh` manages it -- from macOS,
Linux or Git Bash; `build\devenv.ps1` from PowerShell, which runs the same script
through Git Bash:

```bash
build/devenv.sh setup            # asks where (default: ./koloq); creates bin/, lib/, doc/
source <prefix>/koloq.source          # every shell: activates it (bash, zsh, Git Bash)
build/devenv.sh update           # builds everything into it (build/build.sh all)
build/devenv.sh status           # where it is, what it is built from, if the sources moved on
build/devenv.sh clean [--all]    # empties it, or removes it
koloq_deactivate                      # gives the shell back as it was
```

`setup --build` builds right away; `--prefix DIR` and `--yes` answer the questions (for a
script). `update`, `clean` and `status` work on the active environment, or on the one
`--prefix` names: activate it with `source` first (as above), or pass `--prefix`, or
`update` asks where the environment is. The prefix holds:

```
<prefix>/bin, lib, doc       what the build installs (KOLOQ_STD_BIN, KOLOQ_STD_LIB, KOLOQ_STD_DOC)
<prefix>/koloq.source        activation for bash, zsh and Git Bash
<prefix>/koloq.ps1           activation for PowerShell:  . <prefix>\koloq.ps1
<prefix>/koloq.cmd           activation for cmd.exe (koloq_deactivate.cmd undoes it)
<prefix>/devenv.toml         the repository it is built from, and from which commit
```

Activating sets `KOLOQ_STD_BIN`, `KOLOQ_STD_LIB` and `KOLOQ_STD_DOC` (which every build
script and tool reads), `KOLOQ_DEVENV` (the prefix) and `KOLOQ_REPO` (the repository),
and puts `<prefix>/bin` first on `PATH`: the tools (`kqc`, `koloq`, `kqvm`...) are
commands. It overrides what the machine sets, and `koloq_deactivate` restores it.

An **installed** toolchain needs no activation: its `kqvm` finds the directory it is in and
sets the three variables itself when they are not set. The activation is for a
development environment, whose variables then win over any installed toolchain.

**No Python is needed** to build, test or use Koloq. Python 3.11+, without a third-party
package, only runs a few standalone developer tools until they are rewritten in Koloq:
the table generators (`vm/tools/gen_unicode_tables.py`, `gen_tzdata.py`,
`toolchain/tools/gen_html_entities.py`, `gen_markdown_tables.py`,
`toolchain/tools/kqcldr/fetch_cldr.py`) and the measurements (`vm/bench/*.py`,
`vm/tools/footprint*.py`, `rss*.py`, `coverage.py`).

### Windows

Run `devenv.sh` from Git Bash, or `devenv.ps1` from PowerShell (it needs Git for
Windows). `--prefix` takes either form (`/c/Dev/devenv` or `C:/Dev/devenv`). The
activation files use the forms Windows programs read (`C:/...` in `koloq.source`, `C:\...`
in `koloq.ps1` and `koloq.cmd`), and also set `KOLOQ_C_VM` to the VM of the tree,
`vm/build/win/kqvm.exe`, which the tests run. `koloq.source` is the form verified
(2026-11-01); `tests/devenv/check_devenv.sh` only reads the other two.

Path lists in the environment (`KOLOQ_LIB_DIR`, `KOLOQ_LIB_SRC`) are separated by `;`, as
`PATH` is for Windows programs: a `C:/...` holds a `:`.

## 3. Build

```bash
cd Koloq
build/devenv.sh update   # with the environment of section 2 active (or with --prefix), or:
build/build.sh all       # kqvm, the seed if needed, the stdlib, the tools, the docs
```

Or one piece at a time: `build.sh kqvm` / `seed` / `stdlib` / `tools` / `doc` / `clean`.
`build.sh stdlib` builds the toolchain's library `kqtc.kqs` again after the standard
library, since it is linked against it: the library directory then holds everything the
checks read.

The standard library and the tools are compiled by the native `kqc`
(`$KOLOQ_STD_BIN/kqc`), itself compiled by a compiler: on a fresh checkout there is none,
and the first native `kqc` is built by the **seed**, the `kqc`, `kqa` and `kql` of a
published build: the packages `kqc-<version>-debug.kqp`, `kqa-...` and `kql-...` of its
GitHub release (`build/seed.txt` names them and their checksums, or, for builds before
them, one archive `koloq-seed-b<N>.tar.gz`; `build/seed.sh` fetches and checks them). `build.sh seed` builds with it the standard
library, `kqtc.kqs`, then the native `kqc`, `kqa` and `kql`; `build.sh all` runs it first
when the native `kqc` is missing or older than its sources, and `build.sh stdlib` /
`tools` stop and ask for it then. `KOLOQ_SEED_FILE=<dir>` takes a local seed: the
directory of the packages (or the archive of the earlier form).

The docs
come last because the API reference is written by the native `koloq-doc`, one of the tools:
`build.sh doc` (`build/build_doc.sh`) documents every module the `stdlib` step
compiles, then builds the guides and portals; `build.sh doc api` and `build.sh doc guide`
build one half.
What lands where:

```
$KOLOQ_STD_BIN/kqvm            the native VM
$KOLOQ_STD_BIN/kqdis, kqa, kql, koloq-dbg, koloq-doc, koloq-cldr, kqc
                              generated launchers (each runs its .kqx on the VM)
$KOLOQ_STD_BIN/kqx/*.kqx      the tools themselves
$KOLOQ_STD_LIB/*.kqs          the standard library
$KOLOQ_STD_LIB/resources/<module>/
                              the modules' resources (`resources/` of each module):
                              datetime/tzdata.dat, the time zones for platforms without
                              zoneinfo; locale/cldr.ncdat, the CLDR dataset (the committed
                              copy from the `stdlib` step, recompiled from
                              locale/cldr/*.json by `tools`)
$KOLOQ_STD_DOC/               its HTML docs
```

Each tool's heap is the `heap-size` of its `koloq.toml` (`[package]`, koloq specification
2.2): 2G for the tools that compile in their process (`kqc`, `kql`, `koloq`, `koloq-lsp`,
`koloq-mcp`, `koloq-prof`, `koloq-repl`), 1G for `koloq-doc`, `kqapp` and `koloq-sweep`, 512M for the others.
`build/build_tools.sh` reads it: the launcher passes it to the VM, and the
program declares it as its default, so that a tool installed from its `.kqp` has the same
heap. An explicit size wins over the declared one (`kqvm.md` §1): `KOLOQ_<TOOL>_HEAP_SIZE`
(`KOLOQ_KQC_HEAP_SIZE`) for a launcher, `--heap-size` of `koloq index check` for the
compiler it runs, larger or smaller.

### Windows

`build/build.sh all` works from Git Bash, in an active development environment
(section 2): about 7 minutes for the seed on a first build, then 10 for the rest. Its
`kqvm` step runs `vm/build/build_windows.sh` instead of the Makefile:

- **It builds `vm/build/win` with CMake and MSVC.** It finds Visual Studio
  with `vswhere`, for the machine's architecture read from the registry
  (`vm/build/msvc_windows.sh`), and configures the tree on first use. vcpkg is
  `$KOLOQ_VCPKG_ROOT`, or else the `vcpkg` directory next to `Koloq`.
- **It installs** `kqvm.exe`, `kqvm-dbg.exe`, their DLLs and `koloq-launcher.exe`
  into `$KOLOQ_STD_BIN`.

**An update can run with an editor open.** Windows refuses to overwrite a program that
runs, and the editor's `koloq-lsp` runs on the installed `kqvm.exe`: the build renames it aside
(`vm/build/win_install.sh`), and removes the old one at the next install that finds
it free.

**Paths stop at 260 characters** unless the machine enables long paths
(`LongPathsEnabled`), and the compiler writes `<dir>/<name>/<name>.kqo`. Past the limit
`kqc` stops with `kqc: internal error:` and nothing after it, and `koloq` with
`file-system operation failed`. Keep the build directory short. The tests do: the gate and
the relocation check build beside the repository rather than under the temporary directory,
and `koloq-sweep` shortens the directory of a case with a long name.

What lands where differs from POSIX only by `.exe`, which Windows needs to run a program:

```
$KOLOQ_STD_BIN/kqvm.exe, kqvm-dbg.exe, *.dll     the native VM and its libraries
$KOLOQ_STD_BIN/kqdis.exe, kqa.exe, kql.exe,     the launcher (koloq-launcher.exe) copied
              koloq-dbg.exe + <tool>.launch       under each tool's name, and what it runs
$KOLOQ_STD_BIN/koloq-vm-c99-dap.exe           the same, running `kqvm-dbg --dap-server`
```

The launcher reads `<tool>.launch` next to it and runs the VM on `kqx\<tool>.kqx`, as it
does on POSIX: the same default heap, the same `KOLOQ_<TOOL>_HEAP_SIZE` override,
arguments passed untouched, and the VM's exit code. Source:
`vm/src/launcher/koloq_launcher_win32.c` (`koloq_launcher_posix.c` on macOS and
Linux, which replaces itself with the VM).

To build the VM alone from a `vcvars64` shell (`vcvarsarm64` and `arm64-windows` on ARM64),
the configure command is:

```bat
cmake -S . -B build\win -G Ninja -DCMAKE_BUILD_TYPE=Release ^
      -DCMAKE_TOOLCHAIN_FILE=C:/Users/<you>/Dev/vcpkg/scripts/buildsystems/vcpkg.cmake ^
      -DVCPKG_TARGET_TRIPLET=x64-windows
```

The activation (section 2) puts `$KOLOQ_STD_BIN` first on `PATH`: the tools are commands.

### The toolchain of a target

```bash
build/build.sh dist <dir>      # after build.sh all
```

assembles the installed toolchain as one directory, `<dir>/koloq-<version>-<target>/`
(`bin/`, `lib/`, `doc/`, the licenses, `VERSION`), and its archive (`.tar.gz`, `.zip`
under Windows). It runs wherever it is unpacked, with no variable: its `kqvm` finds it. The
target is `macos-arm64`, `linux-x86_64`, `windows-x86_64` and so on; between two published
builds the name carries the build (`koloq-1.0.0-beta.5-b18.dev-macos-arm64`). Before the
archive, the toolchain is checked: nothing outside that layout, no path of the machine in a
file, and the native suite's `kit` stage on it. Beside it,
`koloq-<version>-<target>.common.sha256` lists the digests of the part every target
shares (`bin/kqx/`, `lib/`, `doc/`): two targets' lists must be identical. In
`<dir>/kqp/`, each tool as a package, `<tool>-<version>-debug.kqp`, holding the toolchain's
program byte for byte (`--no-kqp` skips them): the release carries them, and the seed is
those of `kqc`, `kqa` and `kql`.

**The native binaries of a release** are not the development ones: those link Homebrew's or
the system's libraries, which a user's machine may not have. Under macOS,

```bash
vm/build/build_release_macos.sh <bin-dir>
build/build.sh dist --native <bin-dir> <dir>      # koloq-<version>-macos-universal
```

builds `kqvm`, `kqvm-dbg`, `kqvm-prof` and the launcher for arm64 and x86_64, for macOS 12 or
later, with OpenSSL and PCRE2 linked in, joins them with `lipo`, and checks that each loads
nothing beyond `/usr/lib` and `/System` and holds no path of the machine. The libraries come
from vcpkg (`<Dev>/vcpkg`, the commit Windows uses; `pkg-config` installed), triplets
`vm/vcpkg-triplets/{arm64,x64}-osx-koloq`, installed under `/tmp/koloq-deps`: OpenSSL
keeps its install prefix in its code, so the prefix is the same on every machine.

Under Linux, `vm/build/build_release_linux.sh <bin-dir>` does the same for the
machine's architecture, with zlib and libffi linked in too, and checks that the binaries
need no shared library but the C library's and no glibc symbol newer than 2.31: a release
builds it in an Ubuntu 20.04 container. Under musl, in an Alpine container, the same script
builds the binaries of the targets `linux-x86_64-musl` and `linux-arm64-musl` (triplets
`{x64,arm64}-linux-musl-koloq`, vcpkg run with the image's own cmake and ninja), checked to
need nothing but musl's C library; `dist.sh` names the target from the C library it runs on,
and `install.sh` picks the musl archive there. `dist.sh --from-kit <toolchain> --native <bin-dir>` puts
a target's binaries around a toolchain already assembled: a release builds the common part once.
The workflow `.github/workflows/release.yml` does all of it, on a tag `b<N>` or by hand:
the common part (Linux), each target's toolchain and runtime, checked, then on a tag the
archives, the packages, the SBOM and `SHA256SUMS` into the release, each with a provenance
attestation (`actions/attest-build-provenance`: the workflow, the run and the commit that
built it, signed by Sigstore's public instance and kept by GitHub), a draft until it is
published, titled `Koloq <version> (b<N>)`: a pre-release when the version has a suffix
(`1.0.0-beta.6`, `1.0.0-rc.1`), which GitHub keeps out of `releases/latest`, else the
latest. The SBOM, `koloq-<version>.spdx.json` (SPDX 2.3), lists what a distribution links or
includes with its version and license: `build/sbom.sh <toolchain> <out>` writes it from the
vcpkg ports the release builds, the sources and the toolchain's data, the same bytes for the same
commit.

**The nightly build**: `.github/workflows/nightly.yml` runs every night at 03:17 UTC (or by
hand: `gh workflow run nightly`) on main's last commit, unless the pre-release `nightly` was
already built from it. It calls `release.yml` with every target, `n3.yml` with every target
(the full N3, section 4), `kqvm-c99.yml` (all platforms) and `wasm.yml` (no deploy); when all of them pass, the
archives, the packages and their `SHA256SUMS` replace the GitHub pre-release `nightly` (tag
`nightly`, never marked latest), whose notes start with `main: <sha>`. It is not a build
`b<N>`: `SHA256SUMS` is not signed and the files carry no attestation. A red run publishes nothing and keeps its logs in the run; the
previous `nightly` stays. It runs on main only. The tag `nightly` moves with each publication: a
clone keeps the old one until it fetches it by force (`git fetch --tags --force`). **Promoting a
nightly** to a build is done by a maintainer, from main at the commit of the notes' `main:`
line: [RELEASING.md](RELEASING.md) gives the procedure, `build/version.sh release <version>`
to start it.

**Installing a published build**: `install/install.sh` (served as
`https://koloq.org/install.sh`) installs the toolchain, or Koloq Runtime with `--runtime`, for
the current user: it downloads the target's archive and `SHA256SUMS`, checks the signature
of `SHA256SUMS` with the project's key (`koloq.pub`; when `minisign` is installed, or always
with `--require-signature`) and the archive's SHA-256, unpacks it into
`~/.koloq/toolchains/<version>+b<N>/`, the name `--version` shows (`1.0.0-rc.2+b36`), and
links its commands into `~/.koloq/bin`. Versions, and builds of one version, live side by
side: `--list` shows them, `--use` and `--uninstall` take a build's full name, or the version
alone when one build of it is installed; the same build installed again replaces itself. A
directory an earlier `install.sh` named by the version alone is renamed for its build at the
next install, the links to it with it; `--force` is still accepted and changes nothing. Without `--version` it takes
the latest release, a stable one; `--pre` takes the newest, a pre-release included (until
1.0.0, the only ones). `--from <dir>` takes the files from a directory instead of the release.
`--app <source> [--signer ed25519:<hex> | --checksum sha256:<hex>]` installs an application on a
machine without Koloq: Koloq Runtime as `--runtime` does, then its `kqapp install <source>` (any
source `kqapp` takes, with the `--signer` or `--checksum` given), its command in `~/.koloq/bin`
(or `$KOLOQ_INSTALL_ROOT/bin`). Under Windows, `install/install.ps1`
(`irm https://koloq.org/install.ps1 | iex`; Windows PowerShell 5.1 or PowerShell 7) does
the same with the `.zip`: `~\.koloq\toolchain` is a junction to the version in use (no
administrator right); its `bin`, then `~\.koloq\bin`, where `kqapp` installs the user's
commands, are put on the user's `PATH` unless `-NoModifyPath`; its options are
`-Version`, `-Pre`, `-Runtime`, `-App` (with `-Signer` or `-Checksum`), `-NoUse`, `-From`, `-Force`,
`-RequireSignature`, `-List`, `-Use`, `-Uninstall`. The release workflow runs both on each target's archives. Each Windows
executable carries a version resource (`vm/src/version.rc.in`: the product Koloq and the
version of `vm/include/kqvm/version.h`), as Windows shows it in a file's properties.

**Checking where a file comes from**: beside the signature of `SHA256SUMS`, each file of a
release has its provenance attestation, which `gh attestation verify <file> -R koloq-lang/koloq`
checks (the GitHub CLI): it says the file was built by this repository's release workflow,
from which commit and in which run; a file changed since, or built elsewhere, has none.

**Homebrew** (macOS and Linux): `install/homebrew.sh <tag> <SHA256SUMS>` writes the
formula `koloq.rb` of a published build for the tap `koloq-lang/homebrew-tap`
(`brew install koloq-lang/tap/koloq`): the toolchain whole under the keg's `libexec`, its commands
linked into Homebrew's `bin`; `brew test` compiles and runs a program. The skills are
linked by the user (`koloq skills install --user`, in the caveats): a formula cannot write
outside Homebrew's prefix. With `--runtime`, it writes `koloq-runtime.rb`, Koloq Runtime's
(`brew test` runs `kqvm` and `kqapp`); each formula conflicts with the other, since the toolchain holds
the runtime's commands too.

**Debian packages**: `install/deb.sh <toolchain> <out>` (dpkg-deb 1.19 or later) writes two
packages per Linux toolchain: `koloq-<version>`, the toolchain under `/usr/lib/koloq/<version>/`
(versions, and builds of one version, install side by side), and `koloq`, its commands linked
into `/usr/bin`; the same for Koloq Runtime (`koloq-runtime-<version>`, `koloq-runtime`, which
conflicts with `koloq`). `<version>` is the build's full name, read from the toolchain's
`VERSION` (`1.0.0-rc.2+b36`). A pre-release takes a tilde in the Debian version
(`1.0.0~rc.2+b36`), so that `1.0.0` sorts after it, but not in the file's name, where a `+` is a
`.` too (`koloq-1.0.0-rc.2.b36_amd64.deb`, `koloq_1.0.0-rc.2.b36_amd64.deb`): a GitHub release
renames a `~` or a `+` in an asset's name to `.`.

**The apt repository**: `install/apt-repo.sh <repo-dir> <deb>...` adds packages to a
repository directory and writes its indexes again -- one suite, `stable`, one component,
`main`, amd64 and arm64: `pool/main/k/<package>/`, `dists/stable/main/binary-<arch>/Packages`
(and `.gz`), `dists/stable/Release` with the SHA-256 of each index, signed clear
(`InRelease`) and detached (`Release.gpg`) by the gpg key whose fingerprint is
`KOLOQ_APT_KEY` (`KOLOQ_APT_PASSPHRASE` its passphrase), the public key exported beside
them (`koloq.gpg` for `/etc/apt/keyrings`, `koloq.asc`), a `README.md` that says how to
add the repository, `.nojekyll`, and a `CNAME` naming the host of `KOLOQ_APT_URL` when it is
not a `github.io` one (each publication replaces the repository: GitHub Pages keeps its custom
domain only through that file). The pool keeps the packages of the last `KOLOQ_APT_KEEP` toolchain
versions (3), so that the repository stays under the 1 GB GitHub Pages allows a site.

**Alpine packages**: `install/apk.sh <toolchain> <out>` (under Alpine, abuild) writes the
`.apk` of a musl toolchain or runtime, made from the toolchain as it is: `koloq` (the toolchain under
`/usr/lib/koloq/<version>/`) or `koloq-runtime` (under `/usr/lib/koloq/runtime-<version>/`),
their commands linked into `/usr/bin`, each conflicting with the other; `<version>` is the
build's full name (`1.0.0-rc.2+b36`). The apk version takes an underscore and the build
(`1.0.0_rc2_p36`, `1.0.0_rc2_git37` for a build between two): b36 sorts before b37, every rc
before 1.0.0. The file's name gives its architecture (`koloq-1.0.0_rc2_p36-r0.aarch64.apk`). The package is signed with the private key
`KOLOQ_APK_KEY` names, its public half beside it (`<key>.pub`), else with a key made for the
run, good for a check only. `install/apk_release.sh <toolchains-dir> <out>` is the release's
step: the project's key from `APK_SECRET_KEY` (its public half, `koloq-packages.rsa.pub`,
ships with the release, for `/etc/apk/keys`; its SHA-256 is
`b51d8113f1f95a19cb2aeea515e29c0758bb4a5245b5bfc0625771be89724166`, which the release checks
through `APK_PUBKEY_SHA256`), both packages installed without `--allow-untrusted`, swapped and
removed; without the key they are checked, then removed.

**The runtime image**: `install/docker.sh <archives-dir> <image>:<tag> [--push]` builds
`install/docker/Dockerfile.runtime` from the release's runtime musl archives: Alpine with
`kqvm` and `kqapp`, for amd64 and arm64, the user `app` (not root), `~/.koloq/bin` on its
`PATH` for the applications `kqapp` installs. Without `--push` it builds this machine's
platform and checks it; with it, both platforms are pushed. The release builds and checks
`ghcr.io/koloq-lang/runtime` on every run, and pushes it only when the run's input
`image_push` asks for it.

**MSI**: `install/msi.sh <toolchain> <out>` (Windows, WiX 5) writes `<toolchain-name>.msi`: the toolchain
under `%ProgramFiles%\koloq\<version>\`, its `bin` on the system's `PATH`, installed for the
machine (`msiexec /i <file> /qn` silently), a later build replacing an earlier one; the same
for Koloq Runtime. One refuses to install while the other is (the toolchain holds the
runtime's commands too). The release workflow builds both on each target, installs each,
checks that the other is refused beside it, and removes it.

**scoop and winget**: `install/scoop.sh <tag> <SHA256SUMS>` writes the manifest
`koloq.json` for the bucket `koloq-lang/scoop-bucket` (the toolchain's `.zip`, its `bin` on the
user's `PATH`, no administrator right); `install/winget.sh <tag> <SHA256SUMS> <dir>`
writes the three manifests of `koloq.koloq` for a pull request to `microsoft/winget-pkgs`
(the toolchain's MSI, x64 and arm64). With `--runtime`, both write Koloq Runtime's:
`koloq-runtime.json`, which refuses to install beside `koloq` (and the reverse), and
`koloq.Runtime`, its MSI. The formulas, the scoop manifests and the winget manifests give the
build in the version (`1.0.0-rc.2+b36`, from the tag): two builds of a version are two
versions to the package manager, the later an upgrade of the earlier. Once a release is published, the workflow
`.github/workflows/channels.yml`, which the workflow `published` calls ([RELEASING.md](RELEASING.md);
by hand: `gh workflow run channels.yml -f tag=b<N> -f dry_run=false`), commits the formulas and the scoop manifests to the tap and
the bucket (secret `KOLOQ_CHANNELS_TOKEN`); publishes the apt repository to `koloq-lang/apt`,
served by GitHub Pages, signed with the secrets `APT_GPG_PRIVATE_KEY` and
`APT_GPG_PASSPHRASE`, as a single commit (the packages' history is not kept); and writes the
winget manifests, kept as an artifact. Only when its input `winget` is true (false by
default) does it open a pull request to `microsoft/winget-pkgs` per package, from the fork
of the account of the secret `WINGET_TOKEN`. Without its secret, the apt or the winget step
only says so. By hand, `dry_run` writes everything without pushing.

`build/build.sh dist --runtime <dir>` assembles **Koloq Runtime** instead, for running
programs only: `koloq-runtime-<version>-<target>/` holds `kqvm`, `kqapp` and the data files
of the standard library (a program carries its standard library, linked in), about 1 MB
compressed. The `kit` stage checks it too: a program built beforehand, and an application
(`.kqp`) run and installed by `kqapp`, with no `kqc` on the machine.

### The VM for WebAssembly

`make -C vm wasm` builds the VM with Emscripten (`emcc` on `PATH`, after
`source <emsdk>/emsdk_env.sh`; the CI pins Emscripten 7.0.3), for a page that compiles and runs
programs in the browser. Two variants of the same sources:

- `vm/bin/wasm/node/kqvm.js` (and its `kqvm.wasm`), run by Node, the host's files seen as
  they are: `node kqvm.js --heap-size 128M $KOLOQ_STD_BIN/kqx/kqc.kqx hello.kq --std-dir
  $KOLOQ_STD_LIB -d out --kqx hello`, then `node kqvm.js -l $KOLOQ_STD_LIB out/hello.kqx`;
- `vm/bin/wasm/web/kqvm.js`, for a page: `createKqvm({arguments, preRun, print, onExit})`
  makes one VM per run, its files written into its in-memory file system first.

It leaves out the modules that need a third-party library or the host system (sockets,
processes, signals, the terminal, FFI, dynamic libraries, file watching, `regex`, OpenSSL);
`crypto.sha256` and `crypto.blake3` are there in portable C (`KQVM_ENABLE_CRYPTO_LITE`), every
other `crypto` function fails at its call with KQVM-E303. The VM keeps its threads, so a page
that loads it must be cross-origin isolated (the headers `Cross-Origin-Opener-Policy:
same-origin` and `Cross-Origin-Embedder-Policy: require-corp`). kqc's launcher asks for a heap
of 2G, more than a WebAssembly memory gives: pass `--heap-size`.

The gate's step 5b (`tests/wasm/run.sh`, N2 and N3) checks it where Emscripten is installed (on
`PATH`, or `KQ_EMSDK=<emsdk>`), and prints `wasm: SKIP (no emcc)` elsewhere; the workflow
`.github/workflows/wasm.yml` always runs it, and the release on a tag `b<N>`.

### The playground

The playground (`playground/`, its `README.md`) is a static site: a page that compiles and runs
Koloq programs on the WebAssembly VM, in the browser. `playground/build.sh <out-dir>` assembles
it from the development environment, with `emcc` on `PATH`:

- the page (`index.html`, `playground.js`, `playground.css`), the examples and `manifest.json`,
  which gives the toolchain's version, the libraries, the examples and where the assets are;
- the assets in `a/<hash>/`, a directory named by a hash of their content: the VM
  (`kqvm.js`, `kqvm.wasm`, built by `make -C vm wasm` when older than its sources), the
  worker that runs it, `kqc.kqx`, and the libraries of `playground/libraries.txt`;
- `_headers`, the headers Cloudflare Pages gives the site: the cross-origin isolation on every
  file, and a year of cache on `a/*`. A new build changes the hash and so the path; the page
  and `manifest.json` keep Pages' default and are revalidated at each visit.

`node playground/serve.mjs <out-dir>` serves it locally with the isolation headers
(`http://127.0.0.1:8765/`). `playground/check.sh <work-dir>` builds it, serves it and runs it in
each browser present (the gate's step 5c, N2 and N3).

It is published on Cloudflare Pages, at `play.koloq.org`, by the job `deploy` of
`.github/workflows/wasm.yml`. The job publishes the very site the job `wasm` checked, with
`wrangler pages deploy` (wrangler pinned in the workflow) to the Pages project
`koloq-playground`, which it creates on its first run (production branch `main`) when the
account does not have it. It runs only when asked: by hand, with the workflow's input `deploy`, and
from the release workflow on a tag `b<N>`; never on a push. It needs two repository secrets,
`CLOUDFLARE_API_TOKEN` (a token allowed to edit Pages) and `CLOUDFLARE_ACCOUNT_ID`; wrangler
reads them from its environment and they are never printed. Without them the job prints
`deploy: SKIP (...)` and publishes nothing.

## 4. Verify

```bash
tests/run_checks.sh             # N3: the native suite, then the gate
```

The native suite (`toolchain/tests/run_tests.sh`) runs the unit tests of `kqtc` and the
tools against their frozen references; the gate (`tests/run_verification.sh`) runs the
C unit tests, the four conformance sweeps (every program of the language, the VM and the
modules, on the release VM and its stress variants, against one baseline), the DAP sessions and the release
seams check. `--targeted` (N1) and `--step` (N2) run what the changes concern; the
`koloq-checks` skill says which to run when. Each step prints the count it is expected to
produce; **read the counts, not just the verdicts**, because a silently shrinking count
is the failure mode that has bitten this project more than once.

How much runs side by side follows the machine's processors (`tests/lib/machine.sh`). With
more than 8, the N3 runs the gate beside the native suite, and the suite in six lanes. With 8
or fewer, the gate runs after the suite (`the gate runs after the native suite`), and the
suite's lanes fold into four (5 to 8 processors) or three (4 or fewer), so that the stages
that drive `koloq-repl` do not reach their time limits. `KQ_SERIAL_CHECKS=1` or `0` forces the
gate after the suite or beside it; `KOLOQ_TEST_LANES=1`, `3`, `4` or `6` forces the lanes (`1`:
one stage at a time).

**The N3 in CI.** `.github/workflows/n3.yml` runs the N3 on GitHub's hosted runners, for the
targets it is given: `linux-x64` and `linux-arm64` (Ubuntu 26.04 in a container),
`linux-musl-x64` and `linux-musl-arm64` (Alpine in a container), `macos-arm64` and `macos-x64`
(the runner itself, Homebrew's libraries), `windows-x64` and `windows-arm64` (the runner itself,
MSVC and vcpkg). Each runner starts with nothing of Koloq: `tests/n3_ci.sh` installs the
system's packages, builds the toolchain from the published seed into a development environment,
then runs one part of the N3, the parts of a target side by side (`tests/n3_parts.sh`: `a` the
suite's `selfhost` and `pkgcli`, `b` its other stages, `c` the gate's C tests and sweeps, `d`
its other steps and the checks of form; `tests/n3_parts.sh --check` makes sure every stage and
every step is in one part). Under Windows the parts are `a`, `b` and `g`, the whole Windows gate.
`tests/run_checks.sh` runs a part through stage names, `--gate-only` and `KQ_GATE_STEPS`
(`none`, or steps from `tests/run_verification.sh --steps`); `tests/run_checks_windows.sh`
through stage names, `--gate-only` and `KQ_GATE_STEPS=none`. The nightly build runs it on every
target; `n3-musl-arm64.yml` on `linux-musl-arm64` at every push to `main`, and the release
workflow publishes a build only from a commit a run of that one passed on: its first job,
`n3-verdict`, says which run to start otherwise. By hand: `gh workflow run n3 -f
targets="macos-arm64 windows-x64"`.
Alpine's gcc has no
AddressSanitizer on aarch64: there the gate prints `asan: SKIP (no libasan on this platform)`
for the ASan VM's tests, its sweep and the leaks step, and runs the rest; ThreadSanitizer is
skipped under musl on every architecture.

### Windows

The Windows variant runs the same steps from Git Bash:

```bash
tests/run_checks_windows.sh                  # N3: the native suite, then the gate
tests/run_verification_windows.sh            # the gate alone
tests/run_verification_windows.sh --quick    # kqvm + kqvm-dbg, DAP conformance only
```

There are no N1 and N2 here: `--targeted`, `--step` and the snapshot are POSIX's. It runs
on the tree itself: leave the tree alone while it runs (about 40 minutes). It builds every
binary it runs with CMake + MSVC into `vm/build/win`, which is where the tests look
for the C VM on Windows; it takes `cl` from vcvars for the `lang.ffi` programs
(`msvc_export`). It compares the four sweeps against the Windows baseline
(`vm/bench/sweep_baseline_windows.json`, the same programs and statuses as POSIX's
on 2026-11-09), and it runs the release-seams check with `/Brepro`. `KOLOQ_SWEEP_RESULTS=<dir>`
keeps the sweeps' results. Its header lists what differs from `run_verification.sh`, and why.

Keep `TMPDIR` (the default one is fine) **outside any folder open in VS Code**. The editor's
file watcher and its git extension open every new repository of the workspace and hold
handles on it, and Windows then refuses to rename or delete those files: `pkgcli` fails
with "file-system operation failed", on a different test each time (signature of `b13`, S2).

Counts on 2026-11-09, Windows 11 x64:

| step | Windows x64 | POSIX |
|---|---|---|
| native suite | `PASSED` | `PASSED` |
| native `koloq` | `koloq-sweep: 66 passed`, in each mode | same |
| selfhost | every artifact as the build scripts make them | same |
| profiler (`koloq-prof`, on `kqvm-prof.exe`) | `ok=64 ko=0` | same |
| C tests (`ctest`) | `ok=33 ko=0` | `ok=33 ko=0` (`make test`; each counts its own system's launcher test) |
| sweeps ×4 | `0 change(s)`, `Total: 1691` | same |
| DAP sessions | `ok=65 ko=0` | same |
| release seams | identical | identical |

- **What the tests do not check under Windows.** The cases of
  `tests/pkg/programs/toolchain_prerelease.kq` that need another toolchain (`satisfies`,
  `test_build_metadata_is_not_the_identity`) return at once, and count as passed: their fake
  tools are `sh` scripts, and `koloq` wants a `kqc.exe`. `test_keys_in_pem` does not check
  the key's mode: Windows has none, a key keeps the ACL of its directory.
- **Programs whose output legitimately depends on the platform** have a
  `<program>.windows.ref`.
- **Known flake under the gate's load**: the
  `signal/delivery` module program can show as `1 change(s)` in one or more of the sweeps:
  its two workers' signals arrive out of order (10/10 alone).
