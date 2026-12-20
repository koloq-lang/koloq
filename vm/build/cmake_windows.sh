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
# <build-dir> has never been configured under this script's code page (below);
# targets default to the default build.
#
# Shared by build_windows.sh (build.sh kqvm on Windows), the Windows verification
# gate and the release-seams check, so the MSVC plumbing lives in one place:
#   - the machine's architecture and its Visual Studio come from msvc_windows.sh;
#   - the build runs inside its vcvars, through cmd;
#   - VCPKG_ROOT is cleared, because vcvars points it at Visual Studio's own
#     bundled vcpkg; ours is $KOLOQ_VCPKG_ROOT, or `vcpkg` beside Koloq;
#   - KOLOQ_BUILD_KEEP_GOING=1 builds every file it can after a failure (ninja -k 0),
#     so that one run reports every error, not the first file's (the CI sets it);
#   - the console runs in UTF-8 (code page 65001) for the configure step and every
#     build, then gets back the code page chcp reported before (see below).
#
# Why the code page is fixed: ninja learns which headers an object includes from cl's
# /showIncludes notes, which it recognizes by the prefix CMake detected at configure
# time ("Note: including file:", or the translation of the installed language). cl writes
# that prefix in the console's output code page: in French, its non-breaking space is the
# byte FF under 850 and C2 A0 under 65001. The code page belongs to the console, not to
# the build, and kqvm itself switches it to UTF-8 while it writes to a console, so a kqvm
# that crashes or is killed there leaves 65001 behind. A build then run under another code page than its configure
# step records no header for any object it compiles. A later change to a header then
# rebuilds none of them, and the binary links objects built against the old structures.
# A tree configured before this rule has no marker file: it is configured again, fresh,
# and rebuilt from clean.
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
# Written once the tree is configured under code page 65001.
CP_MARKER="koloq-configured-utf8"
TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT
{
    echo "@echo off"
    echo "call \"$VS_DIR\\VC\\Auxiliary\\Build\\$VCVARS\" >nul 2>nul || exit /b 1"
    echo "set VCPKG_ROOT="
    # "Active code page: 437", "Aktive Codepage: 850.": the number is the second field.
    echo "set KQ_CP=65001"
    echo "for /f \"tokens=2 delims=:.\" %%c in ('chcp') do set /a KQ_CP=%%c"
    echo "chcp 65001 >nul"
    echo "if not exist \"$BUILD_W\\$CP_MARKER\" ("
    echo "  cmake --fresh -S \"$(cygpath -w "$SRC")\" -B \"$BUILD_W\" -G Ninja -DCMAKE_BUILD_TYPE=Release ^"
    echo "    -DCMAKE_TOOLCHAIN_FILE=$(cygpath -m "$VCPKG_ROOT_DIR")/scripts/buildsystems/vcpkg.cmake ^"
    echo "    -DVCPKG_TARGET_TRIPLET=$TRIPLET ${DEFS[*]:-} || goto end"
    echo "  type nul > \"$BUILD_W\\$CP_MARKER\""
    echo ")"
    KEEP=""
    if [ "${KOLOQ_BUILD_KEEP_GOING:-0}" = 1 ]; then KEEP=" -- -k 0"; fi
    # A tree built before the marker may hold objects that recorded no header: rebuilt.
    CLEAN=""
    if [ -f "$BUILD/build.ninja" ] && [ ! -f "$BUILD/$CP_MARKER" ]; then CLEAN=" --clean-first"; fi
    if [ ${#TARGETS[@]} -gt 0 ]; then
        echo "cmake --build \"$BUILD_W\"$CLEAN --target ${TARGETS[*]}$KEEP"
    else
        echo "cmake --build \"$BUILD_W\"$CLEAN$KEEP"
    fi
    echo ":end"
    echo "set KQ_RC=%ERRORLEVEL%"
    echo "chcp %KQ_CP% >nul"
    echo "exit /b %KQ_RC%"
} > "$TMP/build.bat"
cmd //c "$(cygpath -w "$TMP/build.bat")"
