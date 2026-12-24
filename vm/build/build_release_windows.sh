#!/usr/bin/env bash
# Copyright (c) 2026 Koloq contributors
# SPDX-License-Identifier: MIT OR Apache-2.0
#########################################################################################
# The native binaries a Windows release distributes: kqvm.exe, kqvm-dbg.exe, kqvm-prof.exe and
# the tools' launcher, for the machine's architecture (x64 or ARM64), with OpenSSL, PCRE2,
# zlib and libffi linked in and the static C runtime (/MT) -- the VM then needs nothing but
# the system's DLLs -- and sqlite3.dll, which the db module loads at run time (lang.ffi),
# beside them.
#
#   vm/build/build_release_windows.sh <out-dir>        (Git Bash)
#
# The libraries come from vcpkg (<Dev>/vcpkg beside the repository, or $KOLOQ_VCPKG_ROOT),
# triplets vm/vcpkg-triplets/{x64,arm64}-windows-koloq (static, /MT; SQLite a DLL), the
# OpenSSL port of vm/vcpkg-overlays, installed when missing under the fixed root
# C:/koloq-deps ($KOLOQ_RELEASE_DEPS) and never from vcpkg's binary cache: OpenSSL keeps its
# install prefix in its code, which must be the same on every machine. The build runs in a
# copy of vm (the tree's build directories are untouched), by CMake and Ninja under
# MSVC (cmake_windows.sh), byte-reproducible and without the source path (KQVM_REPRODUCIBLE).
# Checked: every DLL a binary loads is one of the system's (System32), none of the C
# runtime's; no path of the machine (the user's home, the checkout, the work directory).
#
# A development build does not change: it links vcpkg's x64-windows DLLs.
#########################################################################################
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
C99="$(cd "$HERE/.." && pwd)"
REPO="$(cd "$C99/.." && pwd)"
OUT="${1:?usage: vm/build/build_release_windows.sh <out-dir>}"
case "$(uname -s)" in
    MINGW*|MSYS*|CYGWIN*) ;;
    *) echo "build_release_windows: Windows (Git Bash) only" >&2; exit 1 ;;
esac
VCPKG="${KOLOQ_VCPKG_ROOT:-$(cd "$REPO/.." && pwd)/vcpkg}"
[ -x "$VCPKG/vcpkg.exe" ] || { echo "build_release_windows: no vcpkg (KOLOQ_VCPKG_ROOT, or <Dev>/vcpkg; doc/BUILDING.md)" >&2; exit 1; }
BINARIES="kqvm kqvm-dbg kqvm-prof koloq-launcher kqvm-confine"
DEPS="${KOLOQ_RELEASE_DEPS:-C:/koloq-deps}"
# shellcheck source=msvc_windows.sh
source "$HERE/msvc_windows.sh"          # ARCH (AMD64 or ARM64), VS_DIR, msvc_export
case "$ARCH" in
    AMD64) triplet=x64-windows-koloq ;;
    ARM64) triplet=arm64-windows-koloq ;;
esac
msvc_export || { echo "build_release_windows: vcvars gave no cl" >&2; exit 1; }

mkdir -p "$OUT"
OUT="$(cd "$OUT" && pwd)"
WORK="$(mktemp -d "${TMPDIR:-/tmp}/kqvm-release.XXXXXX")"
trap 'rm -rf "$WORK"' EXIT

prefix="$DEPS/$triplet"
if [ ! -f "$prefix/lib/libcrypto.lib" ] || [ ! -f "$prefix/lib/pcre2-8.lib" ] ||
   [ ! -f "$prefix/lib/ffi.lib" ] || [ ! -f "$prefix/bin/sqlite3.dll" ] ||
   ! ls "$prefix"/lib/z*.lib >/dev/null 2>&1; then
    echo "== vcpkg: openssl pcre2 zlib libffi sqlite3 for $triplet"
    "$VCPKG/vcpkg.exe" install openssl pcre2 zlib libffi sqlite3 --triplet "$triplet" \
        --overlay-ports="$(cygpath -m "$C99/vcpkg-overlays")" --overlay-triplets="$(cygpath -m "$C99/vcpkg-triplets")" \
        --x-install-root="$DEPS" --binarysource=clear --disable-metrics >"$WORK/vcpkg.log" 2>&1 ||
        { tail -30 "$WORK/vcpkg.log" >&2; echo "build_release_windows: vcpkg failed for $triplet" >&2; exit 1; }
fi

echo "== $ARCH, $(cl 2>&1 | head -1 | tr -d '\r')"
src="$WORK/src"
mkdir -p "$src"
# vm/Makefile too: vm/tests/CMakeLists.txt checks its list of tests against `make test`.
cp -R "$C99/CMakeLists.txt" "$C99/Makefile" "$C99/src" "$C99/include" "$C99/third_party" "$C99/tests" "$src/"
# The static libraries want their headers' static forms (no __declspec(dllimport)); the
# static OpenSSL wants the system libraries it calls into.
KOLOQ_VCPKG_ROOT="$VCPKG" bash "$HERE/cmake_windows.sh" "$src" "$WORK/build" \
    -DVCPKG_TARGET_TRIPLET="$triplet" \
    -DVCPKG_INSTALLED_DIR="$DEPS" \
    -DVCPKG_OVERLAY_TRIPLETS="$(cygpath -m "$C99/vcpkg-triplets")" \
    -DVCPKG_MANIFEST_MODE=OFF \
    -DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded \
    -DKQVM_REPRODUCIBLE=ON \
    -DKQVM_EXTRA_DEFINITIONS=PCRE2_STATIC,FFI_STATIC_BUILD \
    '"-DCMAKE_EXE_LINKER_FLAGS=crypt32.lib ws2_32.lib advapi32.lib user32.lib bcrypt.lib"' \
    -- $BINARIES >"$WORK/build.log" 2>&1 ||
    { tail -30 "$WORK/build.log" >&2; echo "build_release_windows: the build failed" >&2; exit 1; }

# Every DLL in System32, and none of the C runtime's (the CRT is static, /MT).
check_dlls() {   # check_dlls <binary>: prints the DLLs it loads, fails on another one
    local b="$1" dll bad=""
    for dll in $(dumpbin -nologo -dependents "$(cygpath -w "$b")" | tr -d '\r' | sed -n 's/^ \{4\}\([^ ]*\.[dD][lL][lL]\)$/\1/p'); do
        case "$(printf '%s' "$dll" | tr 'A-Z' 'a-z')" in
            vcruntime*|msvcp*|ucrtbase*|api-ms-win-crt-*) bad="$bad $dll" ;;
            *) [ -f "$SYSTEMROOT/System32/$dll" ] || bad="$bad $dll" ;;
        esac
        printf '%s ' "$dll"
    done
    [ -z "$bad" ] || { echo; echo "build_release_windows: FAILED: $(basename "$b") needs$bad" >&2; return 1; }
}
# No path of this machine: the user's home, the checkout, the work directory, in either
# form of their separators.
check_paths() {
    local b="$1" p
    for p in "$USERPROFILE" "$(cygpath -w "$REPO")" "$(cygpath -w "$WORK")"; do
        [ -n "$p" ] || continue
        for form in "$p" "$(printf '%s' "$p" | tr '\\' '/')"; do
            if LC_ALL=C grep -a -q -i -F "$form" "$b"; then
                echo "build_release_windows: FAILED: $(basename "$b") holds the path $form" >&2; return 1
            fi
        done
    done
}

for b in $BINARIES; do
    cp "$WORK/build/$b.exe" "$OUT/$b.exe"
    dlls="$(check_dlls "$OUT/$b.exe")"
    check_paths "$OUT/$b.exe"
    echo "   $b.exe: $ARCH, /MT, system DLLs only ($dlls)"
done
cp "$WORK/build/sqlite3.dll" "$OUT/sqlite3.dll" ||
    { echo "build_release_windows: FAILED: no sqlite3.dll beside kqvm.exe" >&2; exit 1; }
dlls="$(check_dlls "$OUT/sqlite3.dll")"
check_paths "$OUT/sqlite3.dll"
echo "   sqlite3.dll: system DLLs only ($dlls)"
