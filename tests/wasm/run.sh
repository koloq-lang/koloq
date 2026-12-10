#!/usr/bin/env bash
# Copyright (c) 2026 Koloq contributors
# SPDX-License-Identifier: MIT OR Apache-2.0
# The VM built for WebAssembly (`make -C vm wasm`), run by Node: the compiler kqc.kqx
# compiles each program of tests/wasm/programs on it, and the .kqx it writes must be the one
# the native kqc writes, byte for byte; then each program runs on it, and must print and end as
# it does on the native VM -- except crypto_absent, whose native is not in that VM: it must
# fault at the call (KQVM-E303), not at load.
#
#   tests/wasm/run.sh <work-dir>
#
# Its count ends the output:
#
#   wasm: 4 programs compiled and run, 0 that differ
#
# Run from the repository's root, with the development environment. Emscripten's emcc is taken
# from PATH, else from the emsdk KQ_EMSDK names; without it or without Node, the check prints
# `wasm: SKIP (no emcc)` or `wasm: SKIP (no node)`.
set -u
work="${1:?usage: run.sh <work-dir>}"
here="$(cd "$(dirname "$0")" && pwd)"
if ! command -v emcc > /dev/null 2>&1 && [ -n "${KQ_EMSDK:-}" ] && [ -f "$KQ_EMSDK/emsdk_env.sh" ]; then
    # shellcheck disable=SC1091
    source "$KQ_EMSDK/emsdk_env.sh" > /dev/null 2>&1
fi
# A skip is never a pass: it says so, and never prints the count of a run.
if ! command -v emcc > /dev/null 2>&1; then
    echo "wasm: SKIP (no emcc)"
    exit 0
fi
if ! command -v node > /dev/null 2>&1; then
    echo "wasm: SKIP (no node)"
    exit 0
fi
lib="${KOLOQ_STD_LIB:?KOLOQ_STD_LIB is not set}"
bin="${KOLOQ_STD_BIN:?KOLOQ_STD_BIN is not set}"
rm -rf "$work"
mkdir -p "$work/native" "$work/wasm"
if ! make -C vm wasm > "$work/build.out" 2>&1; then
    echo "wasm: FAILED: the WebAssembly VM does not build (see $work/build.out)"
    exit 1
fi
vm="$PWD/vm/bin/wasm/node/kqvm.js"

# kqc's launcher asks for a heap of 2G, more than a 32-bit WebAssembly memory gives: 128M is
# ample for these programs.
# A run that hangs fails instead of holding the check: at most `limit` seconds.
limit=120
bounded() { perl -e 'alarm shift; exec @ARGV or die' "$limit" "$@"; }

differ=0
n=0
fail() { echo "wasm: FAILED: $1"; differ=$((differ + 1)); }
for src in "$here"/programs/*.kq; do
    name="$(basename "$src" .kq)"
    n=$((n + 1))
    if ! "$bin/kqc" "$src" -d "$work/native" --kqx "$name" > "$work/native/$name.compile" 2>&1; then
        fail "$name: the native kqc does not compile it (see $work/native/$name.compile)"
        continue
    fi
    if ! bounded node "$vm" --heap-size 128M "$bin/kqx/kqc.kqx" "$src" --std-dir "$lib" -d "$work/wasm" --kqx "$name" \
            > "$work/wasm/$name.compile" 2>&1; then
        fail "$name: kqc on the WebAssembly VM does not compile it (see $work/wasm/$name.compile)"
        continue
    fi
    if ! cmp -s "$work/native/$name.kqx" "$work/wasm/$name.kqx"; then
        fail "$name: the .kqx written on the WebAssembly VM differs from the native one"
        continue
    fi
    "$bin/kqvm" "$work/native/$name.kqx" > "$work/native/$name.out" 2>&1
    native_rc=$?
    bounded node "$vm" -l "$lib" "$work/wasm/$name.kqx" > "$work/wasm/$name.out" 2>&1
    wasm_rc=$?
    if [ "$name" = crypto_absent ]; then
        if [ "$wasm_rc" -eq 0 ] || ! grep -q 'KQVM-E303' "$work/wasm/$name.out" \
                || ! grep -q '^loaded$' "$work/wasm/$name.out"; then
            fail "$name: expected a fault at the call (KQVM-E303) after 'loaded', got exit $wasm_rc (see $work/wasm/$name.out)"
        fi
        continue
    fi
    if [ "$wasm_rc" -ne "$native_rc" ] || ! cmp -s "$work/native/$name.out" "$work/wasm/$name.out"; then
        fail "$name: exit $wasm_rc and its output differ from the native VM's (exit $native_rc): diff $work/native/$name.out $work/wasm/$name.out"
    fi
done
echo "wasm: $n programs compiled and run, $differ that differ"
[ "$differ" -eq 0 ]
