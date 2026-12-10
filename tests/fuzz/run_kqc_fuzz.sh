#!/usr/bin/env bash
#########################################################################################
# The fuzzing campaign of kqc's front end: mutated sources must get a diagnostic or
# compile, never crash or hang the compiler. Not a check level: run by hand.
#
#   tests/fuzz/run_kqc_fuzz.sh <out-dir> [inputs] [seed]
#
# parsers/fuzz_parsers.kq (target `kq`) writes <inputs> mutated sources from the test
# programs below 8 KiB; kqc compiles each under a time limit. A finding is an internal
# error (KQC-E999), an exception that escapes the compiler, a VM fault or a time-out:
# the source is kept as <out-dir>/finding-<n>.kq with kqc's output beside it. Any other
# diagnostic is the compiler doing its job. Needs the environment (koloq.source).
#########################################################################################
set -uo pipefail

if [ $# -lt 1 ]; then
    echo "usage: $0 <out-dir> [inputs] [seed]" >&2
    exit 2
fi
OUT="$(mkdir -p "$1" && cd "$1" && pwd)"
COUNT="${2:-2000}"
SEED="${3:-1}"
LIMIT="${KQC_FUZZ_LIMIT:-60}"            # seconds for one compilation
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
: "${KOLOQ_STD_LIB:?run with the environment (koloq.source)}"

kqc "$HERE/parsers/fuzz_parsers.kq" -d "$OUT/build" -c "$OUT/build/cache" --kqx fuzz_parsers.kqx >"$OUT/build.log" 2>&1 ||
    { echo "the driver does not compile: $OUT/build.log" >&2; exit 1; }
git -C "$ROOT" ls-files "tests/lang/*.kq" "tests/vm/*.kq" | while read -r f; do
    [ -f "$ROOT/$f" ] && [ "$(wc -c < "$ROOT/$f")" -lt 8192 ] && echo "$ROOT/$f"
done > "$OUT/seeds.txt"
rm -rf "$OUT/inputs" && mkdir -p "$OUT/inputs"
kqvm --heap-size 512M -l "$KOLOQ_STD_LIB" "$OUT/build/fuzz_parsers.kqx" kq "$OUT/seeds.txt" "$OUT/inputs" "$COUNT" "$SEED" \
    >"$OUT/inputs.log" 2>&1 || { echo "the driver failed: $OUT/inputs.log" >&2; exit 1; }

findings=0
diagnosed=0
compiled=0
for (( i = 0; i < COUNT; i++ )); do
    src="$OUT/inputs/input-$i.kq"
    [ -f "$src" ] || continue
    work="$OUT/work"
    rm -rf "$work" && mkdir -p "$work"
    cp "$src" "$work/fuzz.kq"
    ( cd "$work" && perl -e 'alarm shift; exec @ARGV' "$LIMIT" kqc fuzz.kq -d "$work/o" -c "$work/c" --kqx fuzz.kqx ) >"$work/out.txt" 2>&1
    rc=$?
    kind=""
    if [ $rc -eq 142 ]; then kind="time-out after ${LIMIT} s"
    elif grep -q "KQC-E999" "$work/out.txt"; then kind="internal error KQC-E999"
    elif grep -q "Uncaught exception" "$work/out.txt"; then kind="an exception escapes the compiler"
    elif grep -qE "^kqvm: (fault|out of heap|stack overflow)" "$work/out.txt"; then kind="the VM stops: $(grep -m1 -E '^kqvm:' "$work/out.txt")"
    fi
    if [ -n "$kind" ]; then
        findings=$((findings + 1))
        cp "$src" "$OUT/finding-$findings.kq"
        cp "$work/out.txt" "$OUT/finding-$findings.txt"
        echo "FINDING $findings (input $i): $kind"
    elif [ $rc -eq 0 ]; then
        compiled=$((compiled + 1))
    else
        diagnosed=$((diagnosed + 1))
    fi
done
rm -rf "$OUT/work"
echo "kqc fuzzing: $COUNT inputs, $compiled compiled, $diagnosed diagnosed, $findings finding(s)"
[ $findings -eq 0 ]
