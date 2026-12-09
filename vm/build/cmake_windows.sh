#!/usr/bin/env bash
# Copyright (c) 2026 Koloq contributors
# SPDX-License-Identifier: MIT OR Apache-2.0
#########################################################################################
# Configure (once) and build a CMake tree of the C VM with MSVC, from Git Bash.
#
#   vm/build/cmake_windows.sh <source-dir> <build-dir> [-D...]... [-- target...]
#
# <source-dir> is vm or a copy of it (check_release_seams_windows.sh builds
# two). -D arguments are passed to the configure step, which only runs when
# <build-dir> has never been configured; targets default to the default build.
#
# Shared by build_windows.sh (build.sh kqvm on Windows), the Windows verification
# gate and the release-seams check, so the MSVC plumbing lives in one place:
#   - the machine's architecture and its Visual Studio come from msvc_windows.sh;
#   - the build runs inside its vcvars, through cmd;
#   - VCPKG_ROOT is cleared, because vcvars points it at Visual Studio's own
#     bundled vcpkg; ours is $KOLOQ_VCPKG_ROOT, or `vcpkg` beside Koloq;
#   - KOLOQ_BUILD_KEEP_GOING=1 builds every file it can after a failure (ninja -k 0),
#     so that one run reports every error, not the first file's (the CI sets it).
#########################################################################################

set -euo pipefail

if [ $# -lt 2 ]; then
    echo "usage: $0 <source-dir> <build-dir> [-D...]... [-- target...]" >&2
    exit 2
fi
SRC="$(cd "$1" && pwd)"
BUILD="$2"
shift 2
DEFS=()
TARGETS=()
while [ $# -gt 0 ]; do
    if [ "$1" = "--" ]; then
        shift
        TARGETS=("$@")
        break
    fi
    DEFS+=("$1")
    shift
done

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$HERE/../.." && pwd)"
VCPKG_ROOT_DIR="${KOLOQ_VCPKG_ROOT:-$(cd "$REPO/.." && pwd)/vcpkg}"
if [ ! -f "$VCPKG_ROOT_DIR/scripts/buildsystems/vcpkg.cmake" ]; then
    echo "Error: no vcpkg at $VCPKG_ROOT_DIR (set KOLOQ_VCPKG_ROOT) -- see doc/BUILDING.md §1" >&2
    exit 1
fi

# shellcheck source=msvc_windows.sh
source "$HERE/msvc_windows.sh"

mkdir -p "$BUILD"
BUILD_W="$(cygpath -w "$(cd "$BUILD" && pwd)")"
TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT
{
    echo "@echo off"
    echo "call \"$VS_DIR\\VC\\Auxiliary\\Build\\$VCVARS\" >nul 2>nul || exit /b 1"
    echo "set VCPKG_ROOT="
    echo "if not exist \"$BUILD_W\\build.ninja\" ("
    echo "  cmake -S \"$(cygpath -w "$SRC")\" -B \"$BUILD_W\" -G Ninja -DCMAKE_BUILD_TYPE=Release ^"
    echo "    -DCMAKE_TOOLCHAIN_FILE=$(cygpath -m "$VCPKG_ROOT_DIR")/scripts/buildsystems/vcpkg.cmake ^"
    echo "    -DVCPKG_TARGET_TRIPLET=$TRIPLET ${DEFS[*]:-} || exit /b 1"
    echo ")"
    KEEP=""
    if [ "${KOLOQ_BUILD_KEEP_GOING:-0}" = 1 ]; then KEEP=" -- -k 0"; fi
    if [ ${#TARGETS[@]} -gt 0 ]; then
        echo "cmake --build \"$BUILD_W\" --target ${TARGETS[*]}$KEEP || exit /b 1"
    else
        echo "cmake --build \"$BUILD_W\"$KEEP || exit /b 1"
    fi
} > "$TMP/build.bat"
cmd //c "$(cygpath -w "$TMP/build.bat")"
