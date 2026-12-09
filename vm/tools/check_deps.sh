#!/usr/bin/env bash
# Copyright (c) 2026 Koloq contributors
# SPDX-License-Identifier: MIT OR Apache-2.0
#########################################################################################
# External dependency check for the C99 VM
# ----------------------------------------
#
# Run by `make check-deps`, and by build/build.sh before it builds the VM,
# so a first build on a new machine fails with a list of what to install rather
# than with "pcre2.h: No such file or directory" forty lines into a compile.
#
# Each probe COMPILES AND LINKS a real three-line program with the exact flags
# the build will use. That is deliberate: `test -f /some/prefix/pcre2.h` cannot
# tell a header that exists from one the compiler will actually find, and the
# two differ constantly -- Homebrew keeps openssl@3 keg-only, an Intel Mac uses
# /usr/local where an ARM one uses /opt/homebrew, and on Linux the headers are
# on the default path with no -I at all.
#########################################################################################

CC="${CC:-cc}"
TMP="$(mktemp -d "${TMPDIR:-/tmp}/nvmdeps.XXXXXX")"
trap 'rm -rf "$TMP"' EXIT

missing=()
ok=0

probe() {
    local name="$1" header="$2" cflags="$3" ldflags="$4" body="$5"
    printf '  %-10s ' "$name"
    cat > "$TMP/probe.c" <<PROBE
#include <$header>
int main(void) { $body return 0; }
PROBE
    if $CC $cflags -o "$TMP/probe" "$TMP/probe.c" $ldflags >"$TMP/err.txt" 2>&1; then
        echo "ok"
        ok=$((ok + 1))
    else
        echo "MISSING"
        missing+=("$name")
    fi
}

echo "Checking the C VM's external dependencies ($CC):"
probe "pcre2"   "pcre2.h"        "-DPCRE2_CODE_UNIT_WIDTH=8 ${KQVM_PCRE2_CFLAGS:-}" \
                                 "${KQVM_PCRE2_LDFLAGS:--lpcre2-8}" \
                                 "(void)pcre2_config_8(0, 0);"
probe "openssl" "openssl/evp.h"  "${KQVM_OPENSSL_CFLAGS:-}" \
                                 "${KQVM_OPENSSL_LDFLAGS:--lcrypto -lssl}" \
                                 "(void)EVP_sha256();"
probe "libffi"  "ffi.h"          "${KQVM_LIBFFI_CFLAGS:-}" \
                                 "${KQVM_LIBFFI_LDFLAGS:--lffi}" \
                                 "ffi_cif c; (void)c;"
probe "zlib"    "zlib.h"         "" "-lz" "(void)zlibVersion();"

if [ ${#missing[@]} -eq 0 ]; then
    echo "All $ok dependencies found."
    exit 0
fi

echo
echo "Missing: ${missing[*]}"
echo

# The install line for whichever package manager this machine actually has.
#
# Plain `case` rather than an associative array: macOS still ships bash 3.2,
# which has no `declare -A`, and the first version of this script silently
# produced "brew install zlib zlib" there instead of naming the two packages
# that were actually missing.
pkgname() { # <manager> <dependency>
    case "$1:$2" in
        brew:pcre2)   echo pcre2 ;;
        brew:openssl) echo openssl@3 ;;
        brew:libffi)  echo libffi ;;
        brew:zlib)    echo zlib ;;
        apt:pcre2)    echo libpcre2-dev ;;
        apt:openssl)  echo libssl-dev ;;
        apt:libffi)   echo libffi-dev ;;
        apt:zlib)     echo zlib1g-dev ;;
        dnf:pcre2)    echo pcre2-devel ;;
        dnf:openssl)  echo openssl-devel ;;
        dnf:libffi)   echo libffi-devel ;;
        dnf:zlib)     echo zlib-devel ;;
    esac
}

install_line() { # <manager>
    local out=""
    for m in "${missing[@]}"; do out="$out $(pkgname "$1" "$m")"; done
    echo "$out"
}

if command -v brew >/dev/null 2>&1; then
    echo "Install them with:"
    echo "    brew install$(install_line brew)"
    echo
    echo "If a package IS installed and this still fails, the build cannot find it."
    echo "Homebrew keeps openssl@3 keg-only, and the prefix differs between an Intel"
    echo "Mac (/usr/local) and an Apple Silicon one (/opt/homebrew). Installing"
    echo "pkg-config lets the Makefile ask instead of guessing:"
    echo "    brew install pkg-config"
elif command -v apt-get >/dev/null 2>&1; then
    echo "Install them with:"
    echo "    sudo apt-get install -y pkg-config$(install_line apt)"
elif command -v dnf >/dev/null 2>&1; then
    echo "Install them with:"
    echo "    sudo dnf install -y pkgconf-pkg-config$(install_line dnf)"
else
    echo "No known package manager found. The four dependencies are:"
    echo "    PCRE2 (libpcre2-8), OpenSSL 3.x (libcrypto + libssl), libffi, zlib"
fi

echo
echo "Each is optional if you do not need its module -- see vm/Makefile:"
echo "    regex  -> KQVM_PCRE2_CFLAGS= KQVM_PCRE2_LDFLAGS=   CFLAGS=\"... -DKQVM_ENABLE_REGEX=0\""
echo "    crypto -> KQVM_OPENSSL_CFLAGS= KQVM_OPENSSL_LDFLAGS= CFLAGS=\"... -DKQVM_ENABLE_CRYPTO=0\""
echo "    ffi    -> KQVM_LIBFFI_CFLAGS= KQVM_LIBFFI_LDFLAGS=  CFLAGS=\"... -DKQVM_ENABLE_FFI=0\""
exit 1
