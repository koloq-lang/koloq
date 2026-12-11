#!/usr/bin/env bash
# Copyright (c) 2026 Koloq contributors
# SPDX-License-Identifier: MIT OR Apache-2.0
#########################################################################################
# The Alpine packages (.apk) of a musl toolchain, or of Koloq Runtime, made by abuild from the
# toolchain as it is: the binaries are the release's, nothing is rebuilt.
#
#   install/apk.sh <toolchain-dir> <out-dir>
#
# One package for each: koloq (the toolchain under /usr/lib/koloq/<version>/, its commands linked
# in /usr/bin) and koloq-runtime (under /usr/lib/koloq/runtime-<version>/, its kqvm and
# kqapp in /usr/bin); each conflicts with the other, which has the same commands. The
# toolchain's build becomes an apk version: 1.0.0-rc.2+b36 -> 1.0.0_rc2_p36, 1.0.0+b40 -> 1.0.0_p40,
# a build between two (1.0.0-rc.2+b37.dev) -> 1.0.0_rc2_git37, so that each sorts as it should
# (b36 before b37, every rc before 1.0.0); its directory is the build's full name
# (/usr/lib/koloq/1.0.0-rc.2+b36/). The file is named for its architecture too, <name>-<apkver>-r0.<arch>.apk (x86_64,
# aarch64): a release holds both. The APKBUILD is written beside it (<out-dir>/APKBUILD-<name>).
#
# Signing: abuild signs every package. KOLOQ_APK_KEY names the private key (its public half
# beside it, <key>.pub); without it a key is made for the run, and the package is good for a
# check only. Run under Alpine (abuild); as root, abuild needs -F, which this script gives.
#########################################################################################
set -euo pipefail
KIT="${1:?usage: install/apk.sh <toolchain-dir> <out-dir>}"
OUT="${2:?usage: install/apk.sh <toolchain-dir> <out-dir>}"
KIT="$(cd "$KIT" && pwd)"
command -v abuild >/dev/null || { echo "apk: abuild is needed (apk add abuild)" >&2; exit 1; }
MAINTAINER="${KOLOQ_APK_MAINTAINER:-Koloq contributors <packages@koloq.org>}"

name="$(basename "$KIT")"
case "$name" in
    koloq-runtime-*) product=runtime; rest="${name#koloq-runtime-}" ;;
    koloq-*) product=kit; rest="${name#koloq-}" ;;
    *) echo "apk: $KIT is not a kit (koloq-<version>-<target>)" >&2; exit 1 ;;
esac
case "$rest" in
    *-linux-x86_64-musl) arch=x86_64; version="${rest%-linux-x86_64-musl}" ;;
    *-linux-arm64-musl) arch=aarch64; version="${rest%-linux-arm64-musl}" ;;
    *) echo "apk: $name is not a musl toolchain (linux-<arch>-musl)" >&2; exit 1 ;;
esac
[ -x "$KIT/bin/kqvm" ] || { echo "apk: $KIT/bin/kqvm is missing" >&2; exit 1; }

# The build's full name, as `--version` shows it (the second word of VERSION's first line,
# 1.0.0-rc.2+b36): the directory of two builds of a version, side by side as two versions.
full="$(head -1 "$KIT/VERSION" 2>/dev/null | awk '{print $2}')"
case "$full" in *+b[0-9]*) version="$full" ;; esac

# 1.0.0-rc.2+b36 -> 1.0.0_rc2_p36; 1.0.0-rc.2+b36.dev, 1.0.0-rc.1-b30.dev -> 1.0.0_rc2_git36, 1.0.0_rc1_git30
apkver="$(printf '%s' "$version" | sed -E \
    -e 's/[-+]b([0-9]+)\.dev$/_git\1/' \
    -e 's/\+b([0-9]+)$/_p\1/' \
    -e 's/-(alpha|beta|rc)\.([0-9]+)/_\1\2/')"
case "$apkver" in
    *-*) echo "apk: no apk version for $version" >&2; exit 1 ;;
esac

if [ "$product" = kit ]; then
    pkg=koloq; other=koloq-runtime; dir="$version"
    summary="Koloq Development Kit: compiler, virtual machine, package manager and tools"
else
    pkg=koloq-runtime; other=koloq; dir="runtime-$version"
    summary="Koloq Runtime: runs Koloq programs and applications"
fi
mkdir -p "$OUT"
OUT="$(cd "$OUT" && pwd)"
WORK="$(mktemp -d "${TMPDIR:-/tmp}/koloq-apk.XXXXXX")"
trap 'rm -rf "$WORK"' EXIT

# The toolchain as abuild's source: one archive, its top directory the toolchain's name.
mkdir -p "$WORK/build"
tar -C "$(dirname "$KIT")" -czf "$WORK/build/$name.tar.gz" "$name"

# The commands linked in /usr/bin: every program of the toolchain's bin/ (not its directories).
commands="$(cd "$KIT/bin" && find . -maxdepth 1 \( -type f -o -type l \) -perm -u+x | sed 's#^\./##' | LC_ALL=C sort | tr '\n' ' ')"

cat >"$WORK/build/APKBUILD" <<EOF
# Maintainer: $MAINTAINER
pkgname=$pkg
pkgver=$apkver
pkgrel=0
pkgdesc="$summary"
url="https://koloq.org"
arch="$arch"
license="MIT OR Apache-2.0"
depends="!$other"
# The binaries are the release's, linked against musl alone: nothing to build, test, strip
# or trace.
options="!check !strip !tracedeps"
source="$name.tar.gz"
builddir="\$srcdir/$name"

package() {
	mkdir -p "\$pkgdir/usr/lib/koloq/$dir" "\$pkgdir/usr/bin"
	cp -a "\$builddir/." "\$pkgdir/usr/lib/koloq/$dir/"
	for c in $commands; do
		ln -s "../lib/koloq/$dir/bin/\$c" "\$pkgdir/usr/bin/\$c"
	done
}
EOF

# The key: KOLOQ_APK_KEY, or one made for the run.
if [ -n "${KOLOQ_APK_KEY:-}" ]; then
    key="$KOLOQ_APK_KEY"
    [ -f "$key" ] && [ -f "$key.pub" ] || { echo "apk: KOLOQ_APK_KEY: $key or $key.pub is missing" >&2; exit 1; }
else
    key="$WORK/koloq-sweep.rsa"
    openssl genrsa -out "$key" 2048 2>/dev/null
    openssl rsa -in "$key" -pubout -out "$key.pub" 2>/dev/null
    echo "apk: no KOLOQ_APK_KEY: signed with a key made for the run (a check only)"
fi

(
    cd "$WORK/build"
    export PACKAGER_PRIVKEY="$key" REPODEST="$WORK/repo" SRCDEST="$WORK/build"
    abuild -F checksum >"$WORK/abuild.log" 2>&1
    abuild -F -d -P "$WORK/repo" sanitycheck clean fetch verify unpack prepare build rootpkg >>"$WORK/abuild.log" 2>&1
) || { tail -30 "$WORK/abuild.log" >&2; echo "apk: abuild failed" >&2; exit 1; }

apk_file="$(find "$WORK/repo" -name "$pkg-$apkver-r0.apk" | head -1)"
[ -n "$apk_file" ] || { tail -30 "$WORK/abuild.log" >&2; echo "apk: no $pkg-$apkver-r0.apk made" >&2; exit 1; }
cp "$apk_file" "$OUT/$pkg-$apkver-r0.$arch.apk"
cp "$WORK/build/APKBUILD" "$OUT/APKBUILD-$pkg"
echo "apk: $OUT/$pkg-$apkver-r0.$arch.apk"
