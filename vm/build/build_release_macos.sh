#!/usr/bin/env bash
# Copyright (c) 2026 Koloq contributors
# SPDX-License-Identifier: MIT OR Apache-2.0
#########################################################################################
# The native binaries a macOS release distributes: kqvm, kqvm-dbg, kqvm-prof, the tools'
# launcher and kqvm-confine, each one universal (arm64 and x86_64), for macOS 12 or later,
# with OpenSSL and PCRE2 linked in -- the VM then needs nothing but the system.
#
#   vm/build/build_release_macos.sh <out-dir>
#
# The libraries come from vcpkg (<Dev>/vcpkg beside the repository, or $KOLOQ_VCPKG_ROOT),
# triplets vm/vcpkg-triplets/{arm64,x64}-osx-koloq (static, macOS 12), the OpenSSL
# port of vm/vcpkg-overlays; they are installed when missing, under the fixed root
# /tmp/koloq-deps ($KOLOQ_RELEASE_DEPS), never from vcpkg's binary cache (a package built
# under another root keeps that root in its code). Each architecture is
# built in a copy of vm (the tree's bin/ is untouched), with the Makefile's own
# variables, then the two are joined by lipo. Checked: every binary holds both
# architectures, targets macOS 12, and loads no library outside /usr/lib and /System.
#
# A development build does not change: it links Homebrew's and the system's libraries.
#########################################################################################
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
C99="$(cd "$HERE/.." && pwd)"
REPO="$(cd "$C99/.." && pwd)"
OUT="${1:?usage: vm/build/build_release_macos.sh <out-dir>}"
[ "$(uname -s)" = Darwin ] || { echo "build_release_macos: macOS only" >&2; exit 1; }
VCPKG="${KOLOQ_VCPKG_ROOT:-$(cd "$REPO/.." && pwd)/vcpkg}"
[ -x "$VCPKG/vcpkg" ] || VCPKG="$HOME/Dev/vcpkg"
[ -x "$VCPKG/vcpkg" ] || { echo "build_release_macos: no vcpkg (KOLOQ_VCPKG_ROOT, or <Dev>/vcpkg; doc/BUILDING.md)" >&2; exit 1; }
BINARIES="kqvm kqvm-dbg kqvm-prof koloq-launcher kqvm-confine"
# vcpkg installs the libraries under this root, the same on every machine: OpenSSL writes
# its engines' and modules' directories, under its install prefix, into the code (unused by
# this static build, which loads neither), and a prefix under a user's home would put that
# home into the distributed binary and make it differ from one machine to another.
DEPS="${KOLOQ_RELEASE_DEPS:-/tmp/koloq-deps}"
MIN_MACOS=12.0

mkdir -p "$OUT"
OUT="$(cd "$OUT" && pwd)"
WORK="$(mktemp -d "${TMPDIR:-/tmp}/kqvm-release.XXXXXX")"
trap 'rm -rf "$WORK"' EXIT

for pair in arm64:arm64-osx-koloq x86_64:x64-osx-koloq; do
    arch="${pair%%:*}"
    triplet="${pair##*:}"
    prefix="$DEPS/$triplet"
    if [ ! -f "$prefix/lib/libcrypto.a" ] || [ ! -f "$prefix/lib/libpcre2-8.a" ]; then
        echo "== vcpkg: openssl pcre2 for $triplet"
        "$VCPKG/vcpkg" install openssl pcre2 --triplet "$triplet" --overlay-ports="$C99/vcpkg-overlays" \
            --overlay-triplets="$C99/vcpkg-triplets" --x-install-root="$DEPS" --binarysource=clear --disable-metrics >"$WORK/vcpkg-$arch.log" 2>&1 ||
            { tail -20 "$WORK/vcpkg-$arch.log" >&2; echo "build_release_macos: vcpkg failed for $triplet" >&2; exit 1; }
    fi
    echo "== $arch"
    src="$WORK/$arch"
    mkdir -p "$src"
    cp -R "$C99/Makefile" "$C99/src" "$C99/include" "$C99/third_party" "$src/"
    # The static libraries alone are in the vcpkg prefix: -lcrypto and -lpcre2-8 link them in.
    make -s -C "$src" $(for b in $BINARIES; do printf 'bin/%s ' "$b"; done) \
        CC="clang -arch $arch -mmacosx-version-min=$MIN_MACOS" \
        KQVM_OPENSSL_PREFIX="$prefix" KQVM_PCRE2_PREFIX="$prefix" >"$WORK/make-$arch.log" 2>&1 ||
        { tail -30 "$WORK/make-$arch.log" >&2; echo "build_release_macos: the $arch build failed" >&2; exit 1; }
done

for b in $BINARIES; do
    lipo -create -output "$OUT/$b" "$WORK/arm64/bin/$b" "$WORK/x86_64/bin/$b"
    archs="$(lipo -archs "$OUT/$b")"
    [ "$archs" = "x86_64 arm64" ] || [ "$archs" = "arm64 x86_64" ] ||
        { echo "build_release_macos: FAILED: $b holds '$archs'" >&2; exit 1; }
    # No path of this machine (OpenSSL keeps its install prefix in the code).
    if LC_ALL=C grep -a -q -F "$HOME" "$OUT/$b"; then
        echo "build_release_macos: FAILED: $b holds the path $HOME" >&2; exit 1
    fi
    # No library beyond the system's.
    # (otool prints one header line per architecture; the libraries are the indented lines.)
    others="$(otool -L "$OUT/$b" | grep -E '^[[:space:]]' | awk '{print $1}' | sort -u | grep -v -E '^(/usr/lib/|/System/)' || true)"
    [ -z "$others" ] || { echo "build_release_macos: FAILED: $b loads $others" >&2; exit 1; }
    # Every slice targets macOS 12.
    for arch in arm64 x86_64; do
        minos="$(otool -arch "$arch" -l "$OUT/$b" | awk '/LC_BUILD_VERSION/{f=1} f&&/minos/{print $2; exit}')"
        [ "$minos" = "$MIN_MACOS" ] || { echo "build_release_macos: FAILED: $b ($arch) targets macOS $minos" >&2; exit 1; }
    done
    echo "   $b: $archs, macOS $MIN_MACOS, system libraries only"
done
