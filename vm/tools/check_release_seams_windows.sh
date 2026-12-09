#!/usr/bin/env bash
# Copyright (c) 2026 Koloq contributors
# SPDX-License-Identifier: MIT OR Apache-2.0
# The Windows variant of check_release_seams.sh: the release `kqvm.exe`
# pays nothing for the debugger. Builds it twice with MSVC, from two copies of
# this tree -- as it is, and with every debug hook call site deleted
# (tools/strip_debug_seams.sh, shared with the POSIX check) -- and requires the
# two executables to be byte-identical.
#
# MSVC stamps a time into objects and executables, so both builds use
# KQVM_REPRODUCIBLE=ON (/Brepro); without it, even two builds of one tree differ.
set -euo pipefail
here="$(cd "$(dirname "$0")/.." && pwd)"
work="$(mktemp -d "${TMPDIR:-/tmp}/kqvm_seams.XXXXXX")"
trap 'rm -rf "$work"' EXIT
# Same path length for both copies: nothing path-dependent may differ. The
# build trees, bin/ and bench/ stay behind.
for copy in with none; do
    mkdir -p "$work/$copy"
    tar -C "$here" --exclude=./bin --exclude=./bench --exclude=./build -cf - . | tar -C "$work/$copy" -xf -
done
bash "$here/tools/strip_debug_seams.sh" "$work/none"
for copy in with none; do
    "$here/build/cmake_windows.sh" "$work/$copy" "$work/$copy/build/win" -DKQVM_REPRODUCIBLE=ON -- kqvm >/dev/null
done
if cmp -s "$work/with/build/win/kqvm.exe" "$work/none/build/win/kqvm.exe"; then
    echo "release kqvm: identical with and without the debug seams"
else
    echo "release kqvm: DIFFERS without the debug seams" >&2
    exit 1
fi
