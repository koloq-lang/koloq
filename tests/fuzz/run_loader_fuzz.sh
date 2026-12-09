#!/usr/bin/env bash
#########################################################################################
# The fuzzing campaign of the loader and the load-time verifier: mutated binaries must
# be refused or run without a sanitizer report. Not a check level: run by hand.
#
#   tests/fuzz/run_loader_fuzz.sh <out-dir> <seed-list> [rounds] [iterations] [first-seed]
#
# <seed-list> names `.kqx` and `.kqd` files (the build directory of a sweep has hundreds).
# Each round runs vm/bin/fuzz_loader (ASan + UBSan, make bin/fuzz_loader) for
# <iterations> inputs from its own seed; a round that stops on a sanitizer report keeps
# its input as <out-dir>/finding-<seed>.bin and its report as finding-<seed>.txt, and the
# campaign goes on with the next seed. Replay a finding: a list naming it, 0 iterations.
#########################################################################################
set -uo pipefail

if [ $# -lt 2 ]; then
    echo "usage: $0 <out-dir> <seed-list> [rounds] [iterations] [first-seed]" >&2
    exit 2
fi
OUT="$(mkdir -p "$1" && cd "$1" && pwd)"
LIST="$2"
ROUNDS="${3:-10}"
ITER="${4:-20000}"
FIRST="${5:-1}"
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
BIN="$HERE/../../vm/bin/fuzz_loader"
[ -x "$BIN" ] || { echo "no $BIN: make -C vm bin/fuzz_loader" >&2; exit 1; }

# first, the findings kept (loader/findings: each made the harness stop once): loaded as they are
ls "$HERE"/loader/findings/*.kq[xd] 2>/dev/null > "$OUT/kept.txt"
if [ -s "$OUT/kept.txt" ]; then
    if ! ASAN_OPTIONS=detect_leaks=0 "$BIN" "$OUT/kept.txt" "$OUT" 0 1 >"$OUT/kept.out" 2>"$OUT/kept.err"; then
        echo "a kept finding fails again: $OUT/kept.err" >&2
        grep -m3 -E "SUMMARY|runtime error" "$OUT/kept.err" >&2
        exit 1
    fi
    echo "kept findings: $(cat "$OUT/kept.out")"
fi

findings=0
inputs=0
for (( s = FIRST; s < FIRST + ROUNDS; s++ )); do
    ASAN_OPTIONS=detect_leaks=0 perl -e 'alarm shift; exec @ARGV' 3600 \
        "$BIN" "$LIST" "$OUT" "$ITER" "$s" >"$OUT/round.out" 2>"$OUT/round.err"
    rc=$?
    if [ $rc -ne 0 ]; then
        findings=$((findings + 1))
        cp "$OUT/current.bin" "$OUT/finding-$s.bin"
        grep -E "ERROR: AddressSanitizer|runtime error|SUMMARY|took more than|^    #[0-9]" "$OUT/round.err" | head -20 >"$OUT/finding-$s.txt"
        echo "seed $s: exit $rc -- $(grep -m1 -E 'SUMMARY|runtime error|took more than' "$OUT/round.err")"
    else
        inputs=$((inputs + ITER))
    fi
done
echo "fuzz_loader campaign: $ROUNDS rounds of $ITER inputs, $inputs inputs through, $findings finding(s)"
[ $findings -eq 0 ]
