#!/usr/bin/env bash
# Copyright (c) 2026 Koloq contributors
# SPDX-License-Identifier: MIT OR Apache-2.0
#########################################################################################
# The native binaries a Linux release distributes: kqvm, kqvm-dbg, kqvm-prof, the tools'
# launcher and kqvm-confine, for the machine's architecture (x86_64 or arm64), with OpenSSL,
# PCRE2, zlib and libffi linked in -- the VM then needs nothing but the C library.
#
#   vm/build/build_release_linux.sh <out-dir>
#
# Built where it runs, so a release builds it in the image of the oldest glibc the toolchain
# supports, Ubuntu 20.04 (glibc 2.31): a binary linked against a glibc runs on that one and
# the later ones. Under musl (an Alpine image) it builds the musl binaries. The libraries come
# from vcpkg (<Dev>/vcpkg beside the repository, or $KOLOQ_VCPKG_ROOT), triplets
# vm/vcpkg-triplets/{x64,arm64}-linux-koloq, or {x64,arm64}-linux-musl-koloq (static), the
# OpenSSL port of vm/vcpkg-overlays, installed when missing under the fixed root
# /tmp/koloq-deps ($KOLOQ_RELEASE_DEPS) and never from vcpkg's binary cache: OpenSSL keeps
# its install prefix in its code, which must be the same on every machine. The build runs
# in a copy of vm (the tree's bin/ is untouched), with the Makefile's own variables.
# Checked: no shared library but the C library's, no glibc symbol newer than 2.31
# ($KOLOQ_MAX_GLIBC, for a trial on a later system; none under musl), no path of the machine.
#
# A development build does not change: it links the system's libraries.
#########################################################################################
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
C99="$(cd "$HERE/.." && pwd)"
REPO="$(cd "$C99/.." && pwd)"
OUT="${1:?usage: vm/build/build_release_linux.sh <out-dir>}"
[ "$(uname -s)" = Linux ] || { echo "build_release_linux: Linux only" >&2; exit 1; }
VCPKG="${KOLOQ_VCPKG_ROOT:-$(cd "$REPO/.." && pwd)/vcpkg}"
[ -x "$VCPKG/vcpkg" ] || VCPKG="$HOME/Dev/vcpkg"
[ -x "$VCPKG/vcpkg" ] || { echo "build_release_linux: no vcpkg (KOLOQ_VCPKG_ROOT, or <Dev>/vcpkg; doc/BUILDING.md)" >&2; exit 1; }
BINARIES="kqvm kqvm-dbg kqvm-prof koloq-launcher kqvm-confine"
DEPS="${KOLOQ_RELEASE_DEPS:-/tmp/koloq-deps}"
# The newest glibc symbol allowed; a trial on a later system sets KOLOQ_MAX_GLIBC to its own.
MAX_GLIBC="${KOLOQ_MAX_GLIBC:-2.31}"
# The C library: glibc, or musl (whose ldd says so on --version, and exits 1).
libc_line="$(ldd --version 2>&1 || true)"
libc_line="${libc_line%%$'\n'*}"
case "$libc_line" in *musl*) libc=musl ;; *) libc=glibc ;; esac
case "$(uname -m)" in
    x86_64|amd64) triplet=x64-linux-koloq ;;
    aarch64|arm64) triplet=arm64-linux-koloq ;;
    *) echo "build_release_linux: unknown architecture $(uname -m)" >&2; exit 1 ;;
esac
if [ "$libc" = musl ]; then
    triplet="${triplet%-koloq}-musl-koloq"
    # vcpkg's own cmake and ninja are glibc programs: under musl, the image's.
    export VCPKG_FORCE_SYSTEM_BINARIES=1
fi

mkdir -p "$OUT"
OUT="$(cd "$OUT" && pwd)"
WORK="$(mktemp -d "${TMPDIR:-/tmp}/kqvm-release.XXXXXX")"
trap 'rm -rf "$WORK"' EXIT

prefix="$DEPS/$triplet"
if [ ! -f "$prefix/lib/libcrypto.a" ] || [ ! -f "$prefix/lib/libpcre2-8.a" ] ||
   [ ! -f "$prefix/lib/libz.a" ] || [ ! -f "$prefix/lib/libffi.a" ]; then
    echo "== vcpkg: openssl pcre2 zlib libffi for $triplet"
    "$VCPKG/vcpkg" install openssl pcre2 zlib libffi --triplet "$triplet" --overlay-ports="$C99/vcpkg-overlays" \
        --overlay-triplets="$C99/vcpkg-triplets" --x-install-root="$DEPS" --binarysource=clear --disable-metrics \
        >"$WORK/vcpkg.log" 2>&1 ||
        { tail -30 "$WORK/vcpkg.log" >&2; echo "build_release_linux: vcpkg failed for $triplet" >&2; exit 1; }
fi

echo "== $(uname -m), $libc_line"
src="$WORK/src"
mkdir -p "$src"
cp -R "$C99/Makefile" "$C99/src" "$C99/include" "$C99/third_party" "$src/"
# The static libraries alone are in the vcpkg prefix, searched first (-L): -lz, -lffi, -lpcre2-8,
# -lssl and -lcrypto link them in. A static libssl comes before libcrypto, which needs libdl.
make -s -C "$src" $(for b in $BINARIES; do printf 'bin/%s ' "$b"; done) \
    KQVM_OPENSSL_PREFIX="$prefix" KQVM_PCRE2_PREFIX="$prefix" \
    KQVM_OPENSSL_LDFLAGS="-L$prefix/lib -lssl -lcrypto -ldl -lpthread" \
    KQVM_LIBFFI_CFLAGS="-isystem $prefix/include" KQVM_LIBFFI_LDFLAGS="-L$prefix/lib -lffi" \
    >"$WORK/make.log" 2>&1 ||
    { tail -30 "$WORK/make.log" >&2; echo "build_release_linux: the build failed" >&2; exit 1; }

for b in $BINARIES; do
    cp "$src/bin/$b" "$OUT/$b"
    # Only the C library's shared objects (musl's: its dynamic linker, which is its libc).
    others="$(ldd "$OUT/$b" | awk '{print $1}' | grep -v -E '^(linux-vdso|linux-gate|/lib.*/ld-linux|ld-linux|/lib.*/ld-musl|ld-musl|libc\.musl|libc\.so|libm\.so|libpthread\.so|libdl\.so|librt\.so)' || true)"
    [ -z "$others" ] || { echo "build_release_linux: FAILED: $b needs $others" >&2; exit 1; }
    if [ "$libc" = glibc ]; then
        # No glibc symbol newer than the oldest glibc supported.
        newest="$(objdump -T "$OUT/$b" | grep -o 'GLIBC_[0-9][0-9.]*' | sed 's/GLIBC_//' | sort -t. -k1,1n -k2,2n -k3,3n | tail -1)"
        [ "$(printf '%s\n%s\n' "$newest" "$MAX_GLIBC" | sort -t. -k1,1n -k2,2n -k3,3n | tail -1)" = "$MAX_GLIBC" ] ||
            { echo "build_release_linux: FAILED: $b needs glibc $newest (at most $MAX_GLIBC)" >&2; exit 1; }
        libc_note="glibc $newest at most"
    else
        libc_note="musl"
    fi
    # No path of this machine: a file under the home, the home whole and followed by `/` (a
    # short home, /root, is inside lib/root.kqs and is an XML tag's end, </root>).
    home_re="$(printf '%s' "$HOME" | sed 's/[][\\.*^$+?(){}|]/\\&/g')"
    if LC_ALL=C grep -a -q -E "(^|[^A-Za-z0-9._-])$home_re/" "$OUT/$b"; then
        echo "build_release_linux: FAILED: $b holds the path $HOME" >&2; exit 1
    fi
    echo "   $b: $(uname -m), $libc_note, C library only"
done
