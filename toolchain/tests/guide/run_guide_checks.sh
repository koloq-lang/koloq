#!/usr/bin/env bash
# Copyright (c) 2026 Koloq contributors
# SPDX-License-Identifier: MIT OR Apache-2.0
#########################################################################################
# Every example of the language guide (doc/lang/guide/*.md) runs as written.
#
# check_skills.kq, in its document mode, gives each chapter's ```koloq blocks (not those
# fenced ```koloq no-check: API listings, errors shown on purpose, examples of several files)
# to one `koloq-repl --json` session. A chapter passes when none of its entries fails: no
# compile error, no exception. The transcripts are not frozen -- the examples print clocks,
# random numbers and identifiers -- only the absence of failures is checked.
#
# Usage: run_guide_checks.sh <lib dir> <bin dir> [<chapter>...]
#        (kq_prepare_lib, kq_prepare_tools; a chapter is a file name without .md)
#        KQ_GUIDE_JOBS=<n> sessions side by side (default 8)
#        KQ_GUIDE_TIMEOUT=<s> how long one chapter's session may take (default 1200: a chapter
#        of a large module, compiled entry by entry, takes over 500 s on a slow machine)
#########################################################################################
set -uo pipefail
LIB="${1:?usage: run_guide_checks.sh <lib dir> <bin dir> [<chapter>...]}"
BIN="${2:?usage: run_guide_checks.sh <lib dir> <bin dir> [<chapter>...]}"
shift 2
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"          # toolchain/tests/guide
GUIDE="$(cd "$HERE/../../../doc/lang/guide" && pwd)"
CHECKER="$HERE/../skills/check_skills.kq"
JOBS="${KQ_GUIDE_JOBS:-8}"
TIMEOUT="${KQ_GUIDE_TIMEOUT:-1200}"
WORK="$(cd "$(mktemp -d "${TMPDIR:-/tmp}/nxguide.XXXXXX")" && pwd -P)"
trap 'rm -rf "$WORK"' EXIT
export KOLOQ_STD_LIB="$LIB"
if ! kqc "$CHECKER" -s "$WORK/build" -f -d "$WORK" -l "$LIB" --kqx check_skills.kqx --heap-size 256M --quiet >"$WORK/build.log" 2>&1; then
    echo "FAILED to build check_skills.kq"
    cat "$WORK/build.log"
    exit 1
fi
mkdir -p "$WORK/out"
if [ $# -gt 0 ]; then
    for c in "$@"; do echo "$GUIDE/$c.md"; done > "$WORK/chapters"
else
    ls "$GUIDE"/*.md > "$WORK/chapters"
fi
# One session per chapter, JOBS at a time; each bounded to TIMEOUT seconds.
cat > "$WORK/one.sh" <<'EOF'
n="$(basename "$1" .md)"
perl -e 'alarm shift; exec @ARGV' "$TIMEOUT" kqvm "$WORK/check_skills.kqx" /nonexistent "$BIN/koloq-repl" "$WORK/out" "$1" >"$WORK/$n.log" 2>&1
# 142: ended by the alarm (SIGALRM), which the report names
[ $? -eq 142 ] && echo "$TIMEOUT" > "$WORK/$n.timedout"
EOF
export WORK BIN TIMEOUT
xargs -P "$JOBS" -n 1 bash "$WORK/one.sh" < "$WORK/chapters"

ok=0; ko=0
while IFS= read -r md; do
    n="$(basename "$md" .md)"
    out="$WORK/out/$n.txt"
    if [ -f "$WORK/$n.timedout" ]; then
        ko=$((ko + 1))
        echo "FAILED $n: not over after $(cat "$WORK/$n.timedout") s (KQ_GUIDE_TIMEOUT)"
        continue
    fi
    if [ ! -f "$out" ]; then
        ko=$((ko + 1))
        echo "FAILED $n: no transcript"
        tail -5 "$WORK/$n.log"
        continue
    fi
    if grep -q '^! ' "$out"; then
        ko=$((ko + 1))
        echo "FAILED $n: $(grep -c '^! ' "$out") failing line(s)"
        grep -B6 '^! ' "$out" | head -24
    else
        ok=$((ok + 1))
    fi
done < "$WORK/chapters"
echo "guide: ok=$ok ko=$ko"
[ "$ko" -eq 0 ]
