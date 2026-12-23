#!/usr/bin/env bash
# Copyright (c) 2026 Koloq contributors
# SPDX-License-Identifier: MIT OR Apache-2.0
#########################################################################################
# Koloq
# ----------
#
# The toolchain version, as `<tool> --version` prints it. VERSION, at the root
# of the repository, is the one source of truth; the constants the tools print are
# derived from it, and only this script writes them.
#
#   build/version.sh show            what the tools print: 1.0.0-alpha.1+b7 (build 7)
#   build/version.sh semver          the SemVer string alone: 1.0.0-alpha.1+b7
#   build/version.sh abi             the ABI identity a binary carries: the version
#                                         and the format revision, <version>+f<format>, for
#                                         an alpha or a beta; from the first release
#                                         candidate <major>+f<format>;<version>
#   build/version.sh abi-of V F      the ABI identity of version V and format F
#   build/version.sh check           every derived constant agrees with VERSION (the
#                                         gate runs it); 1 and the files that differ if not
#   build/version.sh sync            writes the derived constants from VERSION
#   build/version.sh bump-format     the format revision + 1 (what the VM reads -- .kqx,
#                                         .kqd, the RTTI, the layouts -- or what koloq takes
#                                         built -- a .kqs, the standard library -- changed
#                                         incompatibly: the binaries built before are refused;
#                                         a .kqo is outside it, its header's version_minor or
#                                         version_major says), then sync; no commit
#   build/version.sh set-version V   VERSION's version becomes V (1.0.0-alpha.2, a
#                                         milestone the user decides), then sync; no commit
#                                         -- and, with each new version, the SPDX License
#                                         List brought up to date (gen_spdx_ids.py)
#   build/version.sh cut             a published build: status release, a commit of
#                                         the version files alone, the tag b<build>
#   build/version.sh reopen          after a cut: build + 1, status dev, a commit
#   build/version.sh release V [F]   the start of a release (doc/RELEASING.md): on main,
#                                         clean and level with origin, CHANGELOG.md holding
#                                         the section of the build (## V+b<build>):
#                                         set-version V, cut, build.sh all, the release notes
#                                         from that section into F (by default
#                                         $TMPDIR/koloq-b<build>-notes.md); then prints what
#                                         is left to do, and runs none of it
#
# Between two published builds the tree is "dev": 1.0.0-alpha.1+b8.dev (build 8, dev)
# is the tree on its way to build 8. No commit hash goes into the binaries: the
# bootstrap and the self-hosting checks compare them byte for byte.
#########################################################################################
set -euo pipefail

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
VERSION_FILE="$REPO/VERSION"

field() {
    sed -n "s/^$1 = \\(.*\\)$/\\1/p" "$VERSION_FILE"
}

VERSION="$(field version)"
BUILD="$(field build)"
STATUS="$(field status)"
FORMAT="$(field format)"
[ -n "$VERSION" ] && [ -n "$BUILD" ] && [ -n "$STATUS" ] && [ -n "$FORMAT" ] \
    || { echo "version.sh: $VERSION_FILE lacks version, build, status or format" >&2; exit 1; }
case "$FORMAT" in ''|*[!0-9]*) echo "version.sh: format is a number, not '$FORMAT'" >&2; exit 1 ;; esac
case "$STATUS" in dev|release) ;; *) echo "version.sh: status is dev or release, not '$STATUS'" >&2; exit 1 ;; esac
case "$BUILD" in ''|*[!0-9]*) echo "version.sh: build is a number, not '$BUILD'" >&2; exit 1 ;; esac

semver() {
    if [ "$STATUS" = dev ]; then echo "$VERSION+b$BUILD.dev"; else echo "$VERSION+b$BUILD"; fi
}
# The ABI identity (doc/format/kqx.md, 1.3): it fits the 32 bytes of an executable's header.
# An alpha or a beta carries its whole version, <version>+f<format>, and the VM accepts only
# the same. From the first release candidate it is reduced, <major>+f<format>;<version>: the
# VM accepts a binary whose part before `;` is its own and whose version is not newer than
# its own (SemVer order, a pre-release before its version).
abi_of() {
    case "$1" in
        *-alpha*|*-beta*) echo "$1+f$2" ;;
        *) echo "${1%%.*}+f$2;$1" ;;
    esac
}
abi() {
    abi_of "$VERSION" "$FORMAT"
}
# Both forms, checked at every level of the gate (`check`).
abi_forms_ok() {
    local bad=0 got want v
    while IFS='|' read -r v want; do
        got="$(abi_of "$v" 4)"
        if [ "$got" != "$want" ]; then
            echo "version.sh: the ABI identity of $v is $got, not $want" >&2
            bad=1
        fi
    done <<'FORMS'
1.0.0-alpha.3|1.0.0-alpha.3+f4
1.0.0-beta.5|1.0.0-beta.5+f4
1.0.0-rc.1|1+f4;1.0.0-rc.1
1.0.0|1+f4;1.0.0
1.1.0|1+f4;1.1.0
2.0.0-rc.2|2+f4;2.0.0-rc.2
FORMS
    return "$bad"
}
build_label() {
    if [ "$STATUS" = dev ]; then echo "build $BUILD, dev"; else echo "build $BUILD"; fi
}
display() {
    echo "$(semver) ($(build_label))"
}

# The derived constants: <file>|<the line up to its opening quote>|<value>. A line is
# rewritten from its first quote to the next one; the first matching line only.
derived() {
    local d
    d="$(display)"
    echo "toolchain/kqtc/driver/command.kq|export const KQC_VERSION : string = \"|$d"
    echo "toolchain/tools/kqa/args.kq|const KQA_VERSION : string = \"|$d"
    echo "toolchain/tools/kql/args.kq|const KQL_VERSION : string = \"|$d"
    echo "toolchain/tools/koloq/main.kq|const VERSION : string = \"|$d"
    echo "toolchain/tools/kqapp/main.kq|const VERSION : string = \"|$d"
    echo "toolchain/tools/kqdbg/main.kq|const KQDBG_VERSION : string = \"|$d"
    echo "toolchain/tools/kqdis/args.kq|const KQDIS_VERSION : string = \"|$d"
    echo "toolchain/tools/kqsweep/args.kq|const KQSWEEP_VERSION : string = \"|$d"
    echo "toolchain/tools/kqprof/main.kq|const KQPROF_VERSION : string = \"|$d"
    echo "toolchain/tools/kqrepl/main.kq|const VERSION : string = \"|$d"
    echo "vm/include/kqvm/version.h|#define KQVM_VERSION \"|$d"
    echo "vm/include/kqvm/version.h|#define KQVM_ABI \"|$(abi)"
    echo "toolchain/kqtc/driver/command.kq|export const KQC_ABI : string = \"|$(abi)"
    echo "toolchain/tools/kql/args.kq|const KQL_ABI : string = \"|$(abi)"
    local toml
    # The package manifests of kqtc and the tools koloq builds them from: the toolchain's version.
    for toml in "$REPO"/toolchain/kqtc/koloq.toml "$REPO"/toolchain/tools/*/koloq.toml; do
        echo "${toml#"$REPO"/}|version = \"|$VERSION"
    done
}

# rewrite <file> <prefix> <value>: the file with that line rewritten, on stdout.
rewrite() {
    PREFIX="$2" VALUE="$3" awk '
        !done && index($0, ENVIRON["PREFIX"]) == 1 {
            rest = substr($0, length(ENVIRON["PREFIX"]) + 1)
            close_at = index(rest, "\"")
            if (close_at > 0) {
                print ENVIRON["PREFIX"] ENVIRON["VALUE"] substr(rest, close_at)
                done = 1
                next
            }
        }
        { print }
        END { if (!done) exit 3 }
    ' "$1"
}

# apply <write|check>: 0 when every derived constant agrees (check), or after writing.
apply() {
    local mode="$1" bad=0 line file prefix value tmp
    tmp="$(mktemp "${TMPDIR:-/tmp}/nxversion.XXXXXX")"
    while IFS= read -r line; do
        file="${line%%|*}"
        line="${line#*|}"
        prefix="${line%%|*}"
        value="${line#*|}"
        if ! rewrite "$REPO/$file" "$prefix" "$value" >"$tmp"; then
            echo "version.sh: $file has no line starting with: $prefix" >&2
            bad=1
            continue
        fi
        if ! cmp -s "$tmp" "$REPO/$file"; then
            if [ "$mode" = write ]; then
                cat "$tmp" >"$REPO/$file"
            else
                echo "version.sh: $file does not say $value (build/version.sh sync)" >&2
                bad=1
            fi
        fi
    done < <(derived)
    rm -f "$tmp"
    return "$bad"
}

set_field() {
    local tmp
    tmp="$(mktemp "${TMPDIR:-/tmp}/nxversion.XXXXXX")"
    sed "s/^$1 = .*$/$1 = $2/" "$VERSION_FILE" >"$tmp"
    cat "$tmp" >"$VERSION_FILE"
    rm -f "$tmp"
}

# The files a cut or a reopen commits: VERSION and the derived ones, nothing else.
version_files() {
    echo VERSION
    derived | cut -d'|' -f1 | sort -u
}

commit_version() {
    cd "$REPO"
    version_files | xargs git add --
    git commit -q -m "$1" -- $(version_files | tr '\n' ' ')
}

case "${1:-show}" in
    show) display ;;
    semver) semver ;;
    abi) abi ;;
    abi-of)
        [ -n "${2:-}" ] && [ -n "${3:-}" ] || { echo "usage: version.sh abi-of VERSION FORMAT" >&2; exit 2; }
        abi_of "$2" "$3" ;;
    check) ok=0; apply check || ok=1; abi_forms_ok || ok=1; exit "$ok" ;;
    sync) apply write ;;
    bump-format)
        set_field format "$((FORMAT + 1))"
        exec "$0" sync
        ;;
    set-version)
        [ -n "${2:-}" ] || { echo "usage: version.sh set-version <SemVer without build>" >&2; exit 2; }
        case "$2" in *+*) echo "version.sh: the build number is not part of the version ($2)" >&2; exit 2 ;; esac
        set_field version "$2"
        exec "$0" sync
        ;;
    cut)
        [ "$STATUS" = dev ] || { echo "version.sh: build $BUILD is already cut; reopen first" >&2; exit 1; }
        if git -C "$REPO" rev-parse -q --verify "refs/tags/b$BUILD" >/dev/null; then
            echo "version.sh: the tag b$BUILD exists already" >&2
            exit 1
        fi
        set_field status release
        "$0" sync
        commit_version "Build b$BUILD: $("$0" show)"
        git -C "$REPO" tag -a "b$BUILD" -m "Koloq $("$0" show)"
        echo "cut: $("$0" show), tagged b$BUILD -- build and publish from this commit, then: build/version.sh reopen"
        ;;
    reopen)
        [ "$STATUS" = release ] || { echo "version.sh: build $BUILD is not cut" >&2; exit 1; }
        set_field build "$((BUILD + 1))"
        set_field status dev
        "$0" sync
        commit_version "Back to dev after build b$BUILD: $("$0" show)"
        echo "reopen: $("$0" show)"
        ;;
    release)
        V="${2:-}"
        [ -n "$V" ] || { echo "usage: version.sh release <SemVer without build> [notes file]" >&2; exit 2; }
        # SemVer 2.0.0, without build metadata: the build number is VERSION's.
        echo "$V" | grep -Eq '^(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)(-(0|[1-9][0-9]*|[0-9]*[A-Za-z-][0-9A-Za-z-]*)(\.(0|[1-9][0-9]*|[0-9]*[A-Za-z-][0-9A-Za-z-]*))*)?$' \
            || { echo "version.sh: '$V' is not a SemVer version without build metadata (1.0.0-rc.3, 1.0.0)" >&2; exit 2; }
        [ "$STATUS" = dev ] || { echo "version.sh: build $BUILD is already cut; reopen first" >&2; exit 1; }
        cd "$REPO"
        branch="$(git symbolic-ref -q --short HEAD || echo 'a detached HEAD')"
        [ "$branch" = main ] || { echo "version.sh: a release starts on main, not on $branch" >&2; exit 1; }
        [ -z "$(git status --porcelain)" ] \
            || { echo "version.sh: the tree is not clean (git status): commit or set aside first" >&2; exit 1; }
        git fetch -q origin main
        [ "$(git rev-parse HEAD)" = "$(git rev-parse origin/main)" ] \
            || { echo "version.sh: main is not level with origin/main ($(git rev-list --count HEAD..origin/main) behind, $(git rev-list --count origin/main..HEAD) ahead): pull or push first" >&2; exit 1; }
        if [ -n "$(git ls-remote --tags origin "refs/tags/b$BUILD")" ]; then
            echo "version.sh: origin has the tag b$BUILD already" >&2
            exit 1
        fi
        # The section of the build, written by hand before the release: what follows its
        # heading, up to the next section, without the blank lines before it.
        heading="## $V+b$BUILD"
        section="$(HEADING="$heading" awk '
            $0 == ENVIRON["HEADING"] { inside = 1; next }
            inside && /^## / { exit }
            inside { print }
        ' CHANGELOG.md | sed -e '/./,$!d')"
        [ -n "$section" ] \
            || { echo "version.sh: CHANGELOG.md has no section '$heading': write what the build brings under it first" >&2; exit 1; }
        notes="${3:-${TMPDIR:-/tmp}/koloq-b$BUILD-notes.md}"
        "$0" set-version "$V"
        "$0" cut
        printf '**%s, build %s.** %s\n' "$V" "$BUILD" "$section" >"$notes"
        if ! "$REPO/build/build.sh" all; then
            echo "version.sh: build.sh all failed after the cut; the commit and the tag b$BUILD are only here." >&2
            echo "  To start again once it is fixed: git tag -d b$BUILD && git reset --hard origin/main" >&2
            exit 1
        fi
        cat <<NEXT

release: $("$0" show) cut and built, tagged b$BUILD; the notes are in $notes.
What is left, in this order (none of it has run):
  1. Push the commit, then the tag (a plain push leaves the tag behind):
       git push origin main
       git push origin b$BUILD
  2. Once the n3 of that commit has passed (the release's n3-verdict asks for it), build
     the release, a draft:
       gh workflow run release --ref b$BUILD -f targets=all
  3. When that run has passed, give the draft its notes and publish it:
       gh release edit b$BUILD --notes-file $notes
       gh release edit b$BUILD --draft=false
     Publishing starts the workflow published: the channels, the package index and the
     site follow the release, then it checks them.
  4. If the seed moves to this build: build/seed.txt names its kqc, kqa and kql packages
     and their SHA-256, from the release's SHA256SUMS; build/seed.sh fetch checks them.
  5. Back to dev, and push:
       build/version.sh reopen
       git push origin main
NEXT
        ;;
    *) echo "usage: version.sh [show|semver|abi|abi-of V F|check|sync|bump-format|set-version V|cut|reopen|release V [F]]" >&2; exit 2 ;;
esac
