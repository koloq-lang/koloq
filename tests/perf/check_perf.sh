#!/usr/bin/env bash
# Copyright (c) 2026 Koloq contributors
# SPDX-License-Identifier: MIT OR Apache-2.0
#########################################################################################
# The cost of the toolchain's work, counted in bytecode instructions: a fixed corpus run by
# the tools of <bin dir> under `koloq-prof run --instrument`, each count compared with
# tests/perf/reference.txt. A count does not depend on the machine nor on its load (the same
# run gives the same count), so the step needs no machine at rest; what it misses is the VM's
# own speed, which only a wall-time bench sees.
#   nxc_<module>    kqc on a module of the tree's standard library (one unit, no cache)
#   nxrepl_session  koloq-repl on repl_session.txt (20 entries: its cost per entry)
#   nxdoc_tui       koloq-doc, the HTML reference of std/tui
#   nxpkg_build     koloq build of pkg/ (an actor and its descriptor), from a clean target
# A count more than 5 % over its reference fails the step, named
# (`perf: FAILED: nxc_regex: 15956258 -> 16900000 (+5.9 %)`); one more than 5 % under it is
# reported, for the reference to follow it. Each run is made in an empty directory: a
# workspace found in the current directory changes what koloq-doc and koloq do.
#
# Usage: tests/perf/check_perf.sh <lib dir> <bin dir>
#        UPDATE=1 tests/perf/check_perf.sh <lib dir> <bin dir>   # write the reference
#########################################################################################
set -uo pipefail
export LC_ALL=C
LIB="${1:?usage: check_perf.sh <lib dir> <bin dir>}"
BIN="${2:?usage: check_perf.sh <lib dir> <bin dir>}"
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$HERE/../.." && pwd)"
STD="$REPO/std"
REF="$HERE/reference.txt"
LIMIT=5
WORK="$(mktemp -d "${TMPDIR:-/tmp}/nxperf.XXXXXX")"
trap 'rm -rf "$WORK"' EXIT
export PATH="$BIN:$PATH"
export KOLOQ_STD_LIB="$LIB" KOLOQ_STD_BIN="$BIN"
# A HOME of its own: koloq's store and the tools' caches start empty at every run, or a run
# would count less than the one before it.
export HOME="$WORK/home"
mkdir -p "$HOME"

# count <name> <stdin file or -> <nxe> [arguments...]: the instructions of one run, in
# $WORK/counts.txt; a run that fails is named and counts nothing.
: >"$WORK/counts.txt"
status=0
count() {
    local name="$1" input="$2" nxe="$3" dir="$WORK/run/$1"
    shift 3
    mkdir -p "$dir"
    [ "$input" = - ] && input=/dev/null
    if ! (cd "$dir" && koloq-prof run --instrument --vm-arg --heap-size --vm-arg 2G --out "$dir.kqprof" \
            "$BIN/kqx/$nxe.kqx" -- "$@" <"$input" >"$dir.log" 2>&1); then
        echo "perf: FAILED: $name: the run failed ($(tail -1 "$dir.log" | cut -c1-200))"
        status=1
        return
    fi
    local n
    n="$(koloq-prof report --top 1 "$dir.kqprof" 2>/dev/null | sed -n 's/.* \([0-9][0-9]*\) instructions.*/\1/p' | head -1)"
    if [ -z "$n" ]; then
        echo "perf: FAILED: $name: no count in its profile"
        status=1
        return
    fi
    echo "$name $n" >>"$WORK/counts.txt"
}

for m in collections regex datetime; do
    out="$WORK/run/nxc_$m.out"
    count "nxc_$m" - kqc -s "$STD" -f -d "$out" -c "$out/cache" -l "$LIB" --kqs "$m.kqs" "$STD/$m"
done
count nxrepl_session "$HERE/repl_session.txt" kqrepl
count nxdoc_tui - kqdoc build --format html --out "$WORK/run/nxdoc_tui.out" "$STD/tui"
cp -R "$HERE/pkg" "$WORK/pkg"
count nxpkg_build - koloq build --manifest-path "$WORK/pkg/koloq.toml"

if [ "${UPDATE:-0}" = 1 ]; then
    {
        echo "# Instructions counted by tests/perf/check_perf.sh (koloq-prof run --instrument):"
        echo "# <measure> <instructions>. Written by UPDATE=1; a change says why in its commit."
        cat "$WORK/counts.txt"
    } >"$REF"
    echo "perf: reference written ($(wc -l <"$WORK/counts.txt" | tr -d ' ') measures, $REF)"
    exit "$status"
fi

[ -f "$REF" ] || { echo "perf: FAILED: no reference ($REF): UPDATE=1 writes it"; exit 1; }
over=0; under=0; measured=0
while read -r name n; do
    measured=$((measured + 1))
    ref="$(awk -v k="$name" '$1 == k { print $2 }' "$REF")"
    if [ -z "$ref" ]; then
        echo "perf: FAILED: $name: not in the reference (UPDATE=1 adds it)"
        status=1
        continue
    fi
    pct="$(awk -v a="$ref" -v b="$n" 'BEGIN { printf "%+.1f", (b / a - 1) * 100 }')"
    if awk -v p="$pct" -v l="$LIMIT" 'BEGIN { exit !(p > l) }'; then
        echo "perf: FAILED: $name: $ref -> $n ($pct %)"
        over=$((over + 1)); status=1
    elif awk -v p="$pct" -v l="$LIMIT" 'BEGIN { exit !(p < -l) }'; then
        echo "perf: $name: $ref -> $n ($pct %): lower, the reference may follow (UPDATE=1)"
        under=$((under + 1))
    fi
done <"$WORK/counts.txt"
expected="$(grep -vc '^#' "$REF")"
[ "$measured" = "$expected" ] || { echo "perf: FAILED: $measured measures, the reference has $expected"; status=1; }
echo "perf: $measured measures, $over over +$LIMIT %, $under under -$LIMIT %"
exit "$status"
