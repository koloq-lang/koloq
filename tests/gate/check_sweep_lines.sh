#!/usr/bin/env bash
# Copyright (c) 2026 Koloq contributors
# SPDX-License-Identifier: MIT OR Apache-2.0
#########################################################################################
# How the gate reads a sweep's output (tests/lib/sweep.sh), on made-up outputs
# ---------------------------------------------------------------------------
#
#   tests/gate/check_sweep_lines.sh
#
# Each case is the output of a koloq-sweep run and what the gate must make of it: the lines
# it shows, and a FAILED line -- which the verdict of run_checks.sh and run_checks_windows.sh
# reads -- for each line a sweep must give and did not. Among them the Windows case: a NUL in
# the detail of a change, after which grep took the stream for a binary file and the gate
# showed neither the line vs baseline nor the change. Status 1 at the first case that differs.
#########################################################################################
set -uo pipefail

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
source "$REPO/tests/lib/sweep.sh"
WORK="$(mktemp -d "${TMPDIR:-/tmp}/kqsweeplines.XXXXXX")"
trap 'rm -rf "${WORK:?}"' EXIT

FAILS=0
CASES=0
# expect <case> <file> <yes|no> <text...>: the gate's lines of <file> hold (yes) or lack (no)
# each <text>, as a fixed string.
expect() {
    local name="$1" file="$2" want="$3"
    shift 3
    local got t
    got="$(kq_sweep_lines "rel:" "$file")"
    CASES=$((CASES + 1))
    for t in "$@"; do
        if grep -a -q -F -- "$t" <<<"$got"; then
            [ "$want" = yes ] && continue
            echo "sweep lines: FAILED: $name: holds '$t'"
        else
            [ "$want" = no ] && continue
            echo "sweep lines: FAILED: $name: lacks '$t'"
        fi
        printf '%s\n' "$got" | sed 's/^/    | /'
        FAILS=$((FAILS + 1))
        return
    done
}

summary() {   # summary <changes>: the lines koloq-sweep prints at its end
    printf 'Discovered 3 conformance programs\n=== SUMMARY ===\nTotal: 3\n  PASS: %s\n' "$((3 - $1))"
    [ "$1" -gt 0 ] && printf '  FAULT: %s\n' "$1"
    printf '=== vs baseline vm/bench/sweep_baseline.json: %s change(s) ===\n' "$1"
}

# A sweep with no change: its three lines, no failure.
summary 0 > "$WORK/clean.out"
echo "results: $WORK/rel.json" >> "$WORK/clean.out"
expect "no change" "$WORK/clean.out" yes "rel: Total: 3" "rel:   PASS: 3" "rel: === vs baseline vm/bench/sweep_baseline.json: 0 change(s) ==="
expect "no change" "$WORK/clean.out" no "FAILED" "note:"

# The same with CRLF line ends: the same lines.
sed "s/\$/$(printf '\r')/" "$WORK/clean.out" > "$WORK/crlf.out"
expect "CRLF" "$WORK/crlf.out" yes "rel: === vs baseline vm/bench/sweep_baseline.json: 0 change(s) ==="
expect "CRLF" "$WORK/crlf.out" no "FAILED"

# A change whose detail holds NUL bytes (a program's UTF-16 output): the line vs baseline and
# the change shown, the NUL as \0, and the note.
{ summary 1; printf "  modules/sys/user_name: PASS -> FAULT  'rc=1\\\\nstdout(tail):\\\\nr\0u\0n\0'\n"; } > "$WORK/nul.out"
expect "NUL in a change" "$WORK/nul.out" yes "rel: === vs baseline vm/bench/sweep_baseline.json: 1 change(s) ===" \
    "rel:   modules/sys/user_name: PASS -> FAULT" 'r\0u\0n\0' "note: 3 NUL byte(s)"
# ... which plain grep, as the gate read it before, does not show: the case is a real one.
if [ -n "$(grep -E "vs baseline" "$WORK/nul.out" 2>/dev/null)" ]; then
    echo "sweep lines: note: this grep shows the lines of a stream holding a NUL (not GNU grep?)"
fi

# The counts there, no line vs baseline: FAILED.
summary 0 | grep -v "vs baseline" > "$WORK/nobase.out"
expect "no line vs baseline" "$WORK/nobase.out" yes "rel: Total: 3" "rel: FAILED: no line 'vs baseline'"

# No PASS count (every case failed, or the summary cut): FAILED.
summary 0 | grep -v "PASS:" > "$WORK/nopass.out"
expect "no PASS count" "$WORK/nopass.out" yes "rel: FAILED: no line 'PASS: <n>'"

# A sweep that stopped before its summary: FAILED, and the end of what it printed.
printf 'Discovered 3 conformance programs\nkoloq-sweep: out of memory\n' > "$WORK/stopped.out"
expect "stopped" "$WORK/stopped.out" yes "rel: FAILED: the sweep gave no result" "rel:   | koloq-sweep: out of memory"

# An empty output, and a missing one: FAILED.
: > "$WORK/empty.out"
expect "empty" "$WORK/empty.out" yes "rel: FAILED: the sweep gave no result"
expect "missing" "$WORK/none.out" yes "rel: FAILED: the sweep gave no result"

# The verdict of run_checks.sh finds the failure in every case that must fail (its pattern,
# KQ_GATE_FAILURES of tests/lib/sweep.sh).
FAILURES="$KQ_GATE_FAILURES"
for f in nul nobase nopass stopped empty none; do
    CASES=$((CASES + 1))
    if ! grep -a -E -q "$FAILURES" <<<"$(kq_sweep_lines "rel:" "$WORK/$f.out")"; then
        echo "sweep lines: FAILED: $f: the verdict's pattern finds no failure"
        FAILS=$((FAILS + 1))
    fi
done
CASES=$((CASES + 1))
if grep -a -E -q "$FAILURES" <<<"$(kq_sweep_lines "rel:" "$WORK/clean.out")"; then
    echo "sweep lines: FAILED: no change: the verdict's pattern finds a failure"
    FAILS=$((FAILS + 1))
fi

echo "sweep lines: $((CASES - FAILS)) of $CASES cases as expected"
[ "$FAILS" -eq 0 ]
