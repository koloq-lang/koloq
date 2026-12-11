#!/usr/bin/env bash
# Copyright (c) 2026 Koloq contributors
# SPDX-License-Identifier: MIT OR Apache-2.0
#########################################################################################
# The Debian packages of a Linux toolchain, or of Koloq Runtime.
#
#   install/deb.sh <toolchain-dir> <out-dir>
#
# Two packages for each, so that versions live side by side and one is the default:
#   koloq-<version>_<arch>.deb          the toolchain whole under /usr/lib/koloq/<version>/;
#                                        several versions install together
#   koloq_<version>_<arch>.deb           the commands: links in /usr/bin to that version's
#                                        programs; depends on koloq-<version>
# and for Koloq Runtime (a toolchain dir named koloq-runtime-*): koloq-runtime-<version> under
# /usr/lib/koloq/runtime-<version>/ and koloq-runtime, its kqvm and kqapp in /usr/bin,
# which conflicts with koloq (the toolchain has both commands too).
#
# <version> is the build's full name, as `--version` shows it (1.0.0-rc.2+b36), read from the
# toolchain's VERSION: two builds of a version install side by side, as two versions do. The
# packages' Debian version writes a pre-release with a tilde (1.0.0~rc.2+b36) so that 1.0.0
# sorts after it; the files' names do not, and write `+` as `.`: a GitHub release renames a `~`
# or a `+` in an asset's name to `.`, and SHA256SUMS would no longer name the file. The VM finds the toolchain
# from its own path, links resolved: no variable, no maintainer script. Needs dpkg-deb
# (1.19 or later); the files' dates are SOURCE_DATE_EPOCH's when it is set.
#########################################################################################
set -euo pipefail
KIT="${1:?usage: install/deb.sh <toolchain-dir> <out-dir>}"
OUT="${2:?usage: install/deb.sh <toolchain-dir> <out-dir>}"
KIT="$(cd "$KIT" && pwd)"
command -v dpkg-deb >/dev/null || { echo "deb: dpkg-deb is needed" >&2; exit 1; }
MAINTAINER="${KOLOQ_DEB_MAINTAINER:-Koloq contributors <packages@koloq.org>}"

name="$(basename "$KIT")"
case "$name" in
    koloq-runtime-*) product=runtime; rest="${name#koloq-runtime-}" ;;
    koloq-*) product=kit; rest="${name#koloq-}" ;;
    *) echo "deb: $KIT is not a kit (koloq-<version>-<target>)" >&2; exit 1 ;;
esac
case "$rest" in
    *-linux-x86_64) arch=amd64; version="${rest%-linux-x86_64}" ;;
    *-linux-arm64) arch=arm64; version="${rest%-linux-arm64}" ;;
    *) echo "deb: $name is not a Linux toolchain" >&2; exit 1 ;;
esac
[ -x "$KIT/bin/kqvm" ] || { echo "deb: $KIT/bin/kqvm is missing" >&2; exit 1; }
# The build's full name, as `--version` shows it (the second word of VERSION's first line,
# 1.0.0-rc.2+b36): two builds of a version are two packages, side by side.
full="$(head -1 "$KIT/VERSION" 2>/dev/null | awk '{print $2}')"
case "$full" in *+b[0-9]*) version="$full" ;; esac
# In a file's name, `+` is `.`: a GitHub release renames it in an asset's name, as `~`.
fver="$(printf '%s' "$version" | tr '+' '.')"
# 1.0.0-beta.5 -> 1.0.0~beta.5; 1.0.0-rc.2+b36 -> 1.0.0~rc.2+b36; 1.0.0-beta.5-b18.dev -> 1.0.0~beta.5~b18.dev
debver="$(printf '%s' "$version" | tr '-' '~')"

if [ "$product" = kit ]; then
    pkg="koloq-$version"; meta=koloq; dir="$version"; other=koloq-runtime
    summary="Koloq Development Kit: compiler, virtual machine, package manager and tools"
else
    pkg="koloq-runtime-$version"; meta=koloq-runtime; dir="runtime-$version"; other=koloq
    summary="Koloq Runtime: runs Koloq programs and applications"
fi
pkg="$(printf '%s' "$pkg" | tr 'A-Z+_' 'a-z..')"
mkdir -p "$OUT"
WORK="$(mktemp -d "${TMPDIR:-/tmp}/koloq-deb.XXXXXX")"
trap 'rm -rf "$WORK"' EXIT

# control <dir> <package> <depends-line or ""> <description> <extra lines>
control() {
    mkdir -p "$1/DEBIAN"
    {
        printf 'Package: %s\nVersion: %s\nArchitecture: %s\n' "$2" "$debver" "$arch"
        printf 'Maintainer: %s\nSection: devel\nPriority: optional\n' "$MAINTAINER"
        printf 'Homepage: https://koloq.org\n'
        [ -z "$3" ] || printf '%s\n' "$3"
        [ -z "$5" ] || printf '%s\n' "$5"
        printf 'Description: %s\n %s\n' "$summary" "$4"
    } >"$1/DEBIAN/control"
}

# The versioned package: the toolchain whole.
root="$WORK/$pkg"
mkdir -p "$root/usr/lib/koloq"
cp -a "$KIT" "$root/usr/lib/koloq/$dir"
size="$(du -sk "$root/usr" | cut -f1)"
control "$root" "$pkg" "Depends: libc6 (>= 2.31)" \
    "This version installed under /usr/lib/koloq/$dir, beside the others; the $meta package links its commands into /usr/bin." \
    "Installed-Size: $size"
dpkg-deb --root-owner-group -Zxz --build "$root" "$OUT/${pkg}_${arch}.deb" >/dev/null

# The commands: links in /usr/bin.
root="$WORK/$meta"
mkdir -p "$root/usr/bin"
for f in "$KIT"/bin/*; do
    b="$(basename "$f")"
    case "$b" in *.launch|koloq-launcher) continue ;; esac
    [ -f "$f" ] && [ -x "$f" ] || continue
    ln -s "../lib/koloq/$dir/bin/$b" "$root/usr/bin/$b"
done
control "$root" "$meta" "Depends: $pkg (= $debver)" \
    "The commands of the version $version, in /usr/bin." \
    "Conflicts: $other"
dpkg-deb --root-owner-group -Zxz --build "$root" "$OUT/${meta}_${fver}_${arch}.deb" >/dev/null

echo "deb: $OUT/${pkg}_${arch}.deb, $OUT/${meta}_${fver}_${arch}.deb"
