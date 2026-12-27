#!/usr/bin/env bash
# Copyright (c) 2026 Koloq contributors
# SPDX-License-Identifier: MIT OR Apache-2.0
#########################################################################################
# OpenSSL, built from its sources as static libraries into a development environment's
# dependencies, for a machine whose system has none the VM can use (a Mac without Homebrew,
# a Linux with an OpenSSL older than 3.2).
#
#   build/deps_openssl.sh [<deps-dir>]       default: $KOLOQ_DEVENV/deps
#
# Installs <deps-dir>/include/openssl, lib/libcrypto.a, lib/libssl.a, lib/pkgconfig and
# bin/openssl. The VM takes it with PKG_CONFIG_PATH=<deps-dir>/lib/pkgconfig, or
# KQVM_OPENSSL_PREFIX=<deps-dir> (on macOS the Makefile then links the .a files).
#
# The paths OpenSSL writes into its code are neutral, the same on every machine: OPENSSLDIR
# is /etc/ssl and the install prefix /usr/local (ENGINESDIR /usr/local/lib/engines-3,
# MODULESDIR /usr/local/lib/ossl-modules). Configured with <deps-dir> instead, they put the
# user's home into kqvm, and `build/dist.sh` refuses the kit ("files that hold the path").
# /etc/ssl is the OPENSSLDIR of the release builds (the vcpkg port of vm/vcpkg-overlays), so
# a VM built here reads the same trust store (cert.pem, certs/) and openssl.cnf as the
# published one. The files are installed with DESTDIR, then moved into <deps-dir>; the
# pkg-config files get <deps-dir> as their prefix, which only the build reads.
#
# The version is the vcpkg port's (vm/vcpkg-overlays/openssl/vcpkg.json): the script stops
# when the two differ. The tarball is checked against its published SHA-256.
#########################################################################################
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$HERE/.." && pwd)"

VERSION=3.6.4
SHA256=9bffaa1ad1e07b354c21bd3324ec02fa15579f45a7d0494b3e74bc449b7333ef
URL="https://github.com/openssl/openssl/releases/download/openssl-$VERSION/openssl-$VERSION.tar.gz"
PREFIX=/usr/local
OPENSSLDIR=/etc/ssl

die() { echo "deps_openssl: $*" >&2; exit 1; }

[ $# -le 1 ] || die "usage: build/deps_openssl.sh [<deps-dir>]"
DEPS="${1:-${KOLOQ_DEVENV:+$KOLOQ_DEVENV/deps}}"
[ -n "$DEPS" ] || die "no <deps-dir> given and no KOLOQ_DEVENV (usage: build/deps_openssl.sh [<deps-dir>])"
mkdir -p "$DEPS"
DEPS="$(cd "$DEPS" && pwd -P)"

port="$(sed -n 's/^ *"version": *"\([^"]*\)".*/\1/p' "$REPO/vm/vcpkg-overlays/openssl/vcpkg.json" | head -1)"
[ "$port" = "$VERSION" ] ||
    die "this script builds OpenSSL $VERSION, the vcpkg port $port: update VERSION and SHA256 together"

sha256() { if command -v sha256sum >/dev/null 2>&1; then sha256sum "$1"; else shasum -a 256 "$1"; fi | awk '{print $1}'; }
jobs() { getconf _NPROCESSORS_ONLN 2>/dev/null || sysctl -n hw.ncpu 2>/dev/null || echo 4; }

WORK="$(mktemp -d "${TMPDIR:-/tmp}/kqdeps-openssl.XXXXXX")"
trap 'rm -rf "$WORK"' EXIT

echo "== OpenSSL $VERSION: download"
curl -sSfL -o "$WORK/openssl.tar.gz" "$URL" || die "cannot download $URL"
got="$(sha256 "$WORK/openssl.tar.gz")"
[ "$got" = "$SHA256" ] || die "openssl-$VERSION.tar.gz: SHA-256 $got, expected $SHA256"
tar -xzf "$WORK/openssl.tar.gz" -C "$WORK"
SRC="$WORK/openssl-$VERSION"

echo "== OpenSSL $VERSION: configure (prefix $PREFIX, openssldir $OPENSSLDIR, static)"
# no-shared: libcrypto.a and libssl.a only, and the providers (legacy included) inside
# libcrypto, so nothing is loaded from MODULESDIR. no-tests: the test programs are not built.
(cd "$SRC" && ./Configure --prefix="$PREFIX" --openssldir="$OPENSSLDIR" --libdir=lib \
    no-shared no-tests >"$WORK/configure.log" 2>&1) ||
    { tail -20 "$WORK/configure.log" >&2; die "Configure failed"; }

echo "== OpenSSL $VERSION: build"
make -C "$SRC" -j"$(jobs)" >"$WORK/make.log" 2>&1 || { tail -30 "$WORK/make.log" >&2; die "make failed"; }
make -C "$SRC" install_sw DESTDIR="$WORK/stage" >"$WORK/install.log" 2>&1 ||
    { tail -20 "$WORK/install.log" >&2; die "make install_sw failed"; }

# No path of this machine in what goes into the VM.
for lib in libcrypto.a libssl.a; do
    for p in "$HOME" "$WORK" "$DEPS"; do
        if LC_ALL=C grep -a -q -F "$p/" "$WORK/stage$PREFIX/lib/$lib"; then
            die "lib/$lib holds the path $p"
        fi
    done
done

echo "== OpenSSL $VERSION: install into $DEPS"
rm -rf "$DEPS/include/openssl" "$DEPS/lib/libcrypto.a" "$DEPS/lib/libssl.a" \
    "$DEPS/lib/pkgconfig/libcrypto.pc" "$DEPS/lib/pkgconfig/libssl.pc" "$DEPS/lib/pkgconfig/openssl.pc" \
    "$DEPS/lib/cmake/OpenSSL" "$DEPS/bin/openssl" "$DEPS/bin/c_rehash"
mkdir -p "$DEPS/bin" "$DEPS/include" "$DEPS/lib/pkgconfig" "$DEPS/lib/cmake"
cp -R "$WORK/stage$PREFIX/include/openssl" "$DEPS/include/"
cp "$WORK/stage$PREFIX/lib/libcrypto.a" "$WORK/stage$PREFIX/lib/libssl.a" "$DEPS/lib/"
cp "$WORK/stage$PREFIX/bin/openssl" "$WORK/stage$PREFIX/bin/c_rehash" "$DEPS/bin/"
[ ! -d "$WORK/stage$PREFIX/lib/cmake/OpenSSL" ] || cp -R "$WORK/stage$PREFIX/lib/cmake/OpenSSL" "$DEPS/lib/cmake/"
for pc in libcrypto.pc libssl.pc openssl.pc; do
    sed -e "s|^prefix=.*|prefix=$DEPS|" -e "s|^exec_prefix=.*|exec_prefix=\${prefix}|" \
        -e "s|^libdir=.*|libdir=\${exec_prefix}/lib|" -e "s|^includedir=.*|includedir=\${prefix}/include|" \
        "$WORK/stage$PREFIX/lib/pkgconfig/$pc" >"$DEPS/lib/pkgconfig/$pc"
done

echo "deps_openssl: OpenSSL $VERSION in $DEPS (OPENSSLDIR $OPENSSLDIR)"
echo "  build the VM with: PKG_CONFIG_PATH=$DEPS/lib/pkgconfig  (or KQVM_OPENSSL_PREFIX=$DEPS)"
