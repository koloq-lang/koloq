#!/bin/sh
# Copyright (c) 2026 Koloq contributors
# SPDX-License-Identifier: MIT OR Apache-2.0
#########################################################################################
# Installs Koloq on macOS or Linux, for the current user, from a published build.
# What it does and its options: usage, below (--help).
#########################################################################################
set -eu

# The project's release key (minisign): SHA256SUMS of every release is signed with it.
PUBLIC_KEY="RWSHMc9rvj+LH5rGcdDZRQ53MsV97xxkrsXQzGW2TH+dWEMhiut5alYF"
RELEASES="${KOLOQ_RELEASES:-https://github.com/koloq-lang/koloq/releases}"
HOME_DIR="${KOLOQ_HOME:-$HOME/.koloq}"
TOOLCHAINS="$HOME_DIR/toolchains"
BIN="$HOME_DIR/bin"

usage() {
    cat <<'USAGE'
Installs Koloq on macOS or Linux, for the current user, from a published build.

  curl -fsSL https://koloq.org/install.sh | sh
  sh install.sh [--version <b<N>|latest> | --pre] [--runtime] [--no-use] [--from <dir>] [--force]
                 [--skills | --no-skills]
  sh install.sh --app <source> [--signer ed25519:<hex> | --checksum sha256:<hex>] [--version ...]
  sh install.sh --use <version> | --list | --uninstall <version>

What it does:
  1. finds this machine's target: macos-universal, linux-x86_64, linux-arm64, or under musl
     (Alpine) linux-x86_64-musl or linux-arm64-musl;
  2. downloads, from the release (the latest, or the build b<N> asked for, or with --pre the
     newest, a pre-release included), SHA256SUMS and
     the archive of the toolchain (or of Koloq Runtime with --runtime);
  3. checks SHA256SUMS's signature with the project's key when minisign is installed
     (--require-signature makes it mandatory), then the archive's SHA-256;
  4. unpacks it into ~/.koloq/toolchains/<version>+b<N>/, the name `--version` shows (one
     directory per build: several versions, and several builds of a version, live side by
     side; the same build again replaces itself), and makes it the version in use:
     ~/.koloq/bin holds a link to each of its commands (--no-use leaves the version in use
     as it is). A directory an earlier install.sh named by the version alone
     (~/.koloq/toolchains/<version>) is renamed for its build first. --force is accepted
     and changes nothing (two builds no longer replace each other);
  5. links the toolchain's skills for coding agents into ~/.claude/skills and ~/.agents/skills
     (koloq skills install --user) -- not when KOLOQ_HOME is set: then nothing is written
     outside it; --skills links them anyway, --no-skills never.
A toolchain needs no variable: its VM finds its files from its own path.

--app <source> installs an application on a machine without Koloq: Koloq Runtime as with
--runtime (steps 1 to 4), then its kqapp installs the application -- `kqapp install <source>`,
<source> anything kqapp takes: a .kqp file, an https:// or ssh:// URL, a delivery folder, a
GitHub release, a package of the index -- with --signer or --checksum given to it (a URL
needs one: an application runs code on this machine). The application's command goes into
~/.koloq/bin (or $KOLOQ_INSTALL_ROOT/bin), beside the runtime's kqapp, which then updates it
(kqapp update), takes it back to the version before (kqapp rollback) or removes it. An
application that names its own Koloq Runtime (koloq pack --runtime) gets that one, which
kqapp installs into ~/.koloq/runtimes.

--use <version> switches the commands of ~/.koloq/bin, and the skills linked into an
installed version, to an installed version; --list shows the installed builds;
--uninstall <version> removes one (and the links to it; the skills linked into it then
come from the version in use, or are removed; the last one gone, the script says to take
~/.koloq/bin off the PATH) -- never koloq's store (~/.koloq/store, ~/.koloq/refs).
<version> is a build's full name (1.0.0-rc.2+b36), or the version alone when one build of
it is installed (1.0.0-rc.2); runtime-<...> for Koloq Runtime.

KOLOQ_HOME (default ~/.koloq) moves everything the script writes, and keeps it there: the
skills are not linked outside it unless --skills says so. KOLOQ_RELEASES (default the project's
GitHub releases) and --from <dir> (a directory holding SHA256SUMS and the archives) take
the files elsewhere. GITHUB_TOKEN, when set, is given to the GitHub API alone (--pre asks it
for the newest release): a shared address the API limits is then not refused.
USAGE
}

say() { printf '%s\n' "$*"; }
fail() { printf 'koloq install: error: %s\n' "$*" >&2; exit 1; }

VERSION=latest
PRE=0
RUNTIME=0
USE=1
FROM=""
REQUIRE_SIG=0
# The skills for coding agents live outside the home (~/.claude, ~/.agents): linked unless a
# KOLOQ_HOME of its own keeps the install inside it, or --no-skills; --skills links them anyway.
SKILLS=1
[ -n "${KOLOQ_HOME:-}" ] && SKILLS=home
ACTION=install
ARG=""
APP=""
APP_ARGS=""
BIN_APP=""
while [ $# -gt 0 ]; do
    case "$1" in
        --version) VERSION="${2:?--version needs a value}"; shift ;;
        --pre) PRE=1 ;;
        --runtime) RUNTIME=1 ;;
        --app) APP="${2:?--app needs a source}"; RUNTIME=1; shift ;;
        --signer) APP_ARGS="$APP_ARGS --signer ${2:?--signer needs a key}"; shift ;;
        --checksum) APP_ARGS="$APP_ARGS --checksum ${2:?--checksum needs sha256:<hex>}"; shift ;;
        --no-use) USE=0 ;;
        --from) FROM="${2:?--from needs a directory}"; shift ;;
        --require-signature) REQUIRE_SIG=1 ;;
        --force) ;;   # accepted: two builds no longer replace each other
        --skills) SKILLS=1 ;;
        --no-skills) SKILLS=0 ;;
        --use) ACTION=use; ARG="${2:?--use needs a version}"; shift ;;
        --uninstall) ACTION=uninstall; ARG="${2:?--uninstall needs a version}"; shift ;;
        --list) ACTION=list ;;
        -h|--help) usage; exit 0 ;;
        *) fail "unknown option $1 (--help)" ;;
    esac
    shift
done
[ -n "$APP_ARGS" ] && [ -z "$APP" ] && fail "--signer and --checksum go with --app"
case "$APP_ARGS" in *" --signer "*" --checksum "*|*" --checksum "*" --signer "*) fail "--signer or --checksum, not both" ;; esac

# use <version>: ~/.koloq/bin links to that version's commands; a file there (a command
# kqapp installed) is left as it is.
use_version() {
    v="$1"
    [ -d "$TOOLCHAINS/$v/bin" ] || fail "version $v is not installed (--list)"
    mkdir -p "$BIN"
    for link in "$BIN"/*; do
        [ -L "$link" ] && rm -f "$link"
    done
    for cmd in "$TOOLCHAINS/$v/bin"/*; do
        name="$(basename "$cmd")"
        case "$name" in *.launch|koloq-launcher) continue ;; esac
        [ -f "$cmd" ] && [ -x "$cmd" ] || continue
        if [ -e "$BIN/$name" ]; then
            say "koloq: $BIN/$name is not a link of this script: kept, the $name of $v is not linked"
        else
            ln -s "$cmd" "$BIN/$name"
        fi
    done
    printf '%s\n' "$v" > "$HOME_DIR/current"
    say "koloq: $v is the version in use ($BIN)"
}

current_version() {
    [ -f "$HOME_DIR/current" ] && cat "$HOME_DIR/current" || true
}

# build_name <toolchain dir>: the build's full name, the second word of its VERSION's first
# line (`koloq 1.0.0-rc.2+b36 (build 36)`); empty when it has none.
build_name() {
    [ -f "$1/VERSION" ] || return 0
    head -1 "$1/VERSION" | awk '{print $2}' | grep -E '\+b[0-9]' || true
}

# installed <version>: the directory name of an installed build: <version> itself, or the one
# build of the version <version> when one alone is installed. Fails otherwise.
installed() {
    if [ -d "$TOOLCHAINS/$1" ]; then
        printf '%s\n' "$1"
        return 0
    fi
    found=""
    names=""
    for d in "$TOOLCHAINS/$1"+b*/; do
        [ -d "$d" ] || continue
        found="$(basename "$d")"
        names="$names $found"
    done
    case "$names" in
        "") fail "version $1 is not installed (--list)" ;;
        " $found") printf '%s\n' "$found" ;;
        *) fail "$1 has several builds installed:$names -- name one" ;;
    esac
}

# migrate: a directory an earlier install.sh named by its version alone takes its build's
# name; the links to it (the version in use, the skills) are made again to the new name.
migrate() {
    [ -d "$TOOLCHAINS" ] || return 0
    cur="$(current_version)"
    for d in "$TOOLCHAINS"/*/; do
        [ -d "$d" ] || continue
        old="$(basename "$d")"
        case "$old" in *+b[0-9]*) continue ;; esac
        new="$(build_name "$TOOLCHAINS/$old")"
        [ -n "$new" ] || continue
        case "$old" in runtime-*) new="runtime-$new" ;; esac
        if [ -e "$TOOLCHAINS/$new" ]; then
            say "koloq: $TOOLCHAINS/$old holds $new, already installed as such: left as it is"
            continue
        fi
        skilled=0
        skills_into "$TOOLCHAINS/$old" && skilled=1
        mv "$TOOLCHAINS/$old" "$TOOLCHAINS/$new"
        say "koloq: $old renamed $new, for its build"
        if [ "$cur" = "$old" ]; then use_version "$new"; fi
        if [ "$skilled" = 1 ]; then relink_skills "$new"; fi
    done
}

# skills_into <dir>: whether one of the agents' skills (koloq skills install --user) is a
# link into <dir>. Skills linked from elsewhere (a development tree) are not this script's.
skills_into() {
    for link in "$HOME/.claude/skills"/koloq-* "$HOME/.agents/skills"/koloq-*; do
        [ -L "$link" ] || continue
        case "$(readlink "$link")" in "$1"/*) return 0 ;; esac
    done
    return 1
}

# relink_skills <version>: the skills linked into an installed version come from <version>
# instead; a link into another version that <version> does not replace (a skill it does
# not have) is removed. Nothing when no skill is linked into an installed version.
relink_skills() {
    skills_into "$TOOLCHAINS" || return 0
    koloq="$TOOLCHAINS/$1/bin/koloq"
    [ -x "$koloq" ] || return 0
    "$koloq" skills install --user >/dev/null 2>&1 &&
        say "koloq: the skills for coding agents now come from $1" || true
    for link in "$HOME/.claude/skills"/koloq-* "$HOME/.agents/skills"/koloq-*; do
        [ -L "$link" ] || continue
        case "$(readlink "$link")" in
            "$TOOLCHAINS/$1"/*) ;;
            "$TOOLCHAINS"/*) rm -f "$link" ;;
        esac
    done
}

case "$ACTION" in
    list)
        cur="$(current_version)"
        [ -d "$TOOLCHAINS" ] || { say "no version installed"; exit 0; }
        for d in "$TOOLCHAINS"/*/; do
            [ -d "$d" ] || continue
            v="$(basename "$d")"
            if [ "$v" = "$cur" ]; then say "* $v"; else say "  $v"; fi
        done
        exit 0 ;;
    use)
        ARG="$(installed "$ARG")" || exit 1
        use_version "$ARG"
        skills_into "$TOOLCHAINS/$ARG" || relink_skills "$ARG"
        exit 0 ;;
    uninstall)
        ARG="$(installed "$ARG")" || exit 1
        cur="$(current_version)"
        if [ "$cur" = "$ARG" ]; then
            # A version older than the rename of `remove` only knows the old name.
            "$TOOLCHAINS/$ARG/bin/koloq" skills uninstall --user >/dev/null 2>&1 ||
                "$TOOLCHAINS/$ARG/bin/koloq" skills remove --user >/dev/null 2>&1 || true
            for link in "$BIN"/*; do
                [ -L "$link" ] && rm -f "$link"
            done
            rm -f "$HOME_DIR/current"
        elif skills_into "$TOOLCHAINS/$ARG"; then
            # The skills come from the version removed: from the version in use now, or none.
            if [ -n "$cur" ] && [ -x "$TOOLCHAINS/$cur/bin/koloq" ]; then
                relink_skills "$cur"
            else
                for link in "$HOME/.claude/skills"/koloq-* "$HOME/.agents/skills"/koloq-*; do
                    [ -L "$link" ] || continue
                    case "$(readlink "$link")" in "$TOOLCHAINS/$ARG"/*) rm -f "$link" ;; esac
                done
            fi
        fi
        rm -rf "${TOOLCHAINS:?}/$ARG"
        # The last version gone, its empty directories go too (rmdir: never a non-empty one).
        rmdir "$BIN" "$TOOLCHAINS" 2>/dev/null || true
        say "koloq: $ARG removed (koloq's store and its refs, $HOME_DIR/store and $HOME_DIR/refs, are kept)"
        # This script never writes a profile: the line the user added for $BIN is theirs to remove.
        if [ ! -d "$BIN" ]; then
            case ":$PATH:" in
                *":$BIN:"*) say "koloq: $BIN is gone: remove it from your PATH (the line of your shell's profile)" ;;
            esac
        fi
        exit 0 ;;
esac

# The target.
case "$(uname -s)" in
    Darwin) TARGET=macos-universal ;;
    Linux)
        case "$(uname -m)" in
            x86_64|amd64) TARGET=linux-x86_64 ;;
            aarch64|arm64) TARGET=linux-arm64 ;;
            *) fail "no build for $(uname -m) under Linux" ;;
        esac
        # The C library: under musl (Alpine) the musl build. ldd names it; without ldd, musl's
        # dynamic linker alone (a glibc system may carry musl's beside its own).
        if command -v ldd >/dev/null 2>&1; then
            case "$(ldd --version 2>&1)" in *musl*) TARGET="$TARGET-musl" ;; esac
        elif ls /lib/ld-musl-*.so.1 >/dev/null 2>&1 && ! ls /lib*/ld-linux*.so* /lib/*/ld-linux*.so* >/dev/null 2>&1; then
            TARGET="$TARGET-musl"
        fi ;;
    *) fail "no build for $(uname -s): under Windows, install.ps1" ;;
esac
PRODUCT=koloq
[ "$RUNTIME" = 1 ] && PRODUCT=koloq-runtime

WORK="$(mktemp -d "${TMPDIR:-/tmp}/koloq-install.XXXXXX")"
trap 'rm -rf "$WORK"' EXIT INT TERM

# fetch <name>: a file of the release (or of --from) into $WORK.
fetch() {
    if [ -n "$FROM" ]; then
        [ -f "$FROM/$1" ] || return 1
        cp "$FROM/$1" "$WORK/$1"
    else
        if [ "$VERSION" = latest ]; then url="$RELEASES/latest/download/$1"; else url="$RELEASES/download/$VERSION/$1"; fi
        curl -fsSL -o "$WORK/$1" "$url" || return 1
    fi
}

# --pre: the newest release, a pre-release included, as the GitHub API lists it (releases
# lists pre-releases; releases/latest never does).
if [ "$PRE" = 1 ] && [ -z "$FROM" ]; then
    case "$RELEASES" in
        https://github.com/*/*/releases) repo="${RELEASES#https://github.com/}"; repo="${repo%/releases}" ;;
        *) fail "--pre needs GitHub releases (KOLOQ_RELEASES is $RELEASES)" ;;
    esac
    # GITHUB_TOKEN, when set, goes to the API alone -- never to the files' host -- and through
    # curl's standard input: neither the output nor the list of processes shows it. Without
    # it, a machine behind a shared address may be refused (403, the API's limit per address).
    api="https://api.github.com/repos/$repo/releases?per_page=1"
    if [ -n "${GITHUB_TOKEN:-}" ]; then
        listing="$(printf 'Authorization: Bearer %s\n' "$GITHUB_TOKEN" | curl -fsSL -H @- "$api")" || listing=""
    else
        listing="$(curl -fsSL "$api")" || listing=""
    fi
    VERSION="$(printf '%s\n' "$listing" | sed -n 's/.*"tag_name": *"\([^"]*\)".*/\1/p' | head -1)"
    [ -n "$VERSION" ] || fail "no release found in $RELEASES"
    say "koloq: the newest release is $VERSION"
fi
if ! fetch SHA256SUMS; then
    [ "$VERSION" = latest ] && [ -z "$FROM" ] &&
        fail "no stable release yet in $RELEASES: --pre installs the newest pre-release"
    fail "no SHA256SUMS for $VERSION (${FROM:-$RELEASES})"
fi
if fetch SHA256SUMS.minisig && command -v minisign >/dev/null 2>&1; then
    minisign -V -q -P "${KOLOQ_PUBLIC_KEY:-$PUBLIC_KEY}" -m "$WORK/SHA256SUMS" ||
        fail "SHA256SUMS's signature is not the project's: refused"
    say "koloq: SHA256SUMS signed by the project's key"
elif [ "$REQUIRE_SIG" = 1 ]; then
    fail "the signature could not be checked (minisign, and SHA256SUMS.minisig in the release, are needed)"
else
    say "koloq: SHA256SUMS's signature not checked (install minisign to check it)"
fi

# The archive of this target, as SHA256SUMS names it.
ARCHIVE="$(awk '{print $2}' "$WORK/SHA256SUMS" | sed 's/^\*//' | grep -E "^$PRODUCT-[0-9].*-$TARGET\.tar\.gz$" | head -1 || true)"
[ -n "$ARCHIVE" ] || fail "no $PRODUCT archive for $TARGET in this release"
fetch "$ARCHIVE" || fail "cannot download $ARCHIVE"
want="$(grep -E "[ *]$ARCHIVE\$" "$WORK/SHA256SUMS" | awk '{print $1}')"
if command -v sha256sum >/dev/null 2>&1; then got="$(sha256sum "$WORK/$ARCHIVE" | awk '{print $1}')"
else got="$(shasum -a 256 "$WORK/$ARCHIVE" | awk '{print $1}')"; fi
[ "$got" = "$want" ] || fail "$ARCHIVE does not have the SHA-256 SHA256SUMS gives: refused"

# Unpacked, then moved into place: an interrupted install leaves nothing half done.
tar -xzf "$WORK/$ARCHIVE" -C "$WORK"
DIR="$(basename "$ARCHIVE" .tar.gz)"
[ -d "$WORK/$DIR/bin" ] || fail "$ARCHIVE does not hold $DIR/bin"
# The directory: the build's full name (1.0.0-rc.2+b36), so that two builds of a version live
# side by side; the archive's version when its VERSION names no build.
V="$(build_name "$WORK/$DIR")"
if [ -z "$V" ]; then
    V="${DIR#"$PRODUCT"-}"
    V="${V%-"$TARGET"}"
fi
[ "$RUNTIME" = 1 ] && V="runtime-$V"
migrate
[ -d "$TOOLCHAINS/$V" ] && say "koloq: $V is installed already: replaced by the same build"
mkdir -p "$TOOLCHAINS"
rm -rf "${TOOLCHAINS:?}/$V"
mv "$WORK/$DIR" "$TOOLCHAINS/$V"
say "koloq: installed $V in $TOOLCHAINS/$V"

if [ "$USE" = 1 ]; then
    use_version "$V"
    if [ "$RUNTIME" = 0 ] && [ "$SKILLS" = 1 ]; then
        "$TOOLCHAINS/$V/bin/koloq" skills install --user >/dev/null 2>&1 &&
            say "koloq: the skills for coding agents are linked" || true
    elif [ "$RUNTIME" = 0 ] && [ "$SKILLS" = home ]; then
        say "koloq: KOLOQ_HOME is set: nothing written outside it, the skills for coding agents are not linked (--skills links them into ~/.claude/skills and ~/.agents/skills)"
    fi
fi

# --app: the runtime's kqapp installs the application; its command goes into the root's bin.
if [ -n "$APP" ]; then
    ROOT="${KOLOQ_INSTALL_ROOT:-$HOME_DIR}"
    # APP_ARGS holds options and values with no space in them (a key, a checksum): split on purpose.
    # shellcheck disable=SC2086
    # kqapp finds the runtime's kqvm on PATH: the one just installed, first.
    PATH="$TOOLCHAINS/$V/bin:$PATH" "$TOOLCHAINS/$V/bin/kqapp" install "$APP" --root "$ROOT" $APP_ARGS ||
        fail "kqapp could not install $APP (the runtime stays installed: $TOOLCHAINS/$V/bin/kqapp install retries it)"
    say "koloq: $APP installed: its command is in $ROOT/bin"
    [ "$ROOT/bin" = "$BIN" ] || BIN_APP="$ROOT/bin"
fi
if [ "$USE" = 1 ] || [ -n "$APP" ]; then
    for dir in "$BIN" ${BIN_APP:+"$BIN_APP"}; do
        case ":$PATH:" in
            *":$dir:"*) ;;
            *) say "koloq: add $dir to your PATH, e.g. in ~/.profile:  export PATH=\"$dir:\$PATH\"" ;;
        esac
    done
fi
