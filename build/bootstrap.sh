#!/usr/bin/env bash
# Copyright (c) 2026 Koloq contributors
# SPDX-License-Identifier: MIT OR Apache-2.0
#########################################################################################
# The bootstrap of the native compiler: the compiler builds itself in stages, each
# stage building kqtc.kqs then
# tools/kqc with the options of the production build (build_kqtc.sh, build_tools.sh):
#
#   stage 0  the installed kqc (PATH)            builds  stage0/lib/kqtc.kqs, stage0/kqc.kqx
#   stage 1  stage0/kqc.kqx, on the C VM         builds  stage1/lib/kqtc.kqs, stage1/kqc.kqx
#   stage 2  stage1/kqc.kqx, on the C VM         builds  stage2/lib/kqtc.kqs, stage2/kqc.kqx
#
# The fixed point (milestone F): stage 1 and stage 2 wrote the same bytes -- the native
# compiler built by itself builds itself again identically. Stage 0 against stage 1
# (the installed compiler and the tree's on the same sources) is reported too.
#
# Usage: bootstrap.sh [<work dir>]     (default: a new temporary directory, kept)
# Requires an active development environment (build/devenv.sh) with a built standard library
# and the C VM (vm/bin/kqvm). Exit code 0 = fixed point reached.
#########################################################################################
set -uo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"     # build
REPO="$(cd "$HERE/.." && pwd)"
TOOLCHAIN="$REPO/toolchain"
KQVM="${KOLOQ_C_VM:-$REPO/vm/bin/kqvm}"
WORK="${1:-$(mktemp -d "${TMPDIR:-/tmp}/nxbootstrap.XXXXXX")}"
mkdir -p "$WORK"
if [ -z "${KOLOQ_STD_LIB:-}" ]; then
    echo "Error: KOLOQ_STD_LIB is not set (activate the development environment first: build/devenv.sh, doc/BUILDING.md section 2)" >&2
    exit 1
fi
echo "=== bootstrap in $WORK ==="

# build_stage <n> <compiler command...>: kqtc.kqs then tools/kqc, into stage<n>/.
build_stage() {
    local n="$1" dir="$WORK/stage$1" start=$SECONDS
    shift
    rm -rf "$dir"
    mkdir -p "$dir/lib"
    if ! (cd "$TOOLCHAIN" && "$@" kqtc -f -d "$dir/lib" -c "$dir/cache-kqtc" -l "$KOLOQ_STD_LIB" \
            --kqs kqtc.kqs --embed-docs --doc-package kqtc --doc-version 1.0 --clean-objects --quiet) \
            >"$dir/kqtc.log" 2>&1; then
        echo "stage $n: kqtc.kqs FAILED"; tail -20 "$dir/kqtc.log"; return 1
    fi
    if ! (cd "$TOOLCHAIN" && "$@" tools/kqc/ -f -d "$dir" -c "$dir/cache-kqc" -l "$dir/lib" -l "$KOLOQ_STD_LIB" \
            --kqx kqc.kqx --clean-objects --quiet) >"$dir/kqc.log" 2>&1; then
        echo "stage $n: kqc.kqx FAILED"; tail -20 "$dir/kqc.log"; return 1
    fi
    echo "stage $n: kqtc.kqs and kqc.kqx built in $((SECONDS - start)) s"
}

build_stage 0 kqc || exit 1
build_stage 1 "$KQVM" --heap-size 3G "$WORK/stage0/kqc.kqx" || exit 1
build_stage 2 "$KQVM" --heap-size 3G "$WORK/stage1/kqc.kqx" || exit 1

# same <a> <b> <what>: whether two files are identical, reported.
same() {
    if cmp -s "$1" "$2"; then
        echo "  $3: identical"
        return 0
    fi
    echo "  $3: DIFFERENT ($(cmp "$1" "$2" | head -1))"
    return 1
}

echo "=== stage 1 against stage 2 (the fixed point) ==="
status=0
same "$WORK/stage1/lib/kqtc.kqs" "$WORK/stage2/lib/kqtc.kqs" "kqtc.kqs" || status=1
same "$WORK/stage1/kqc.kqx" "$WORK/stage2/kqc.kqx" "kqc.kqx" || status=1
echo "=== stage 0 (reference) against stage 1 (native), for information ==="
same "$WORK/stage0/lib/kqtc.kqs" "$WORK/stage1/lib/kqtc.kqs" "kqtc.kqs" || true
same "$WORK/stage0/kqc.kqx" "$WORK/stage1/kqc.kqx" "kqc.kqx" || true

if [ $status -eq 0 ]; then
    echo "=== FIXED POINT REACHED: stage 1 = stage 2 ==="
else
    echo "=== no fixed point: stage 1 and stage 2 differ ==="
fi
exit $status
