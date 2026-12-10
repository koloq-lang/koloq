#!/usr/bin/env bash
# Copyright (c) 2026 Koloq contributors
# SPDX-License-Identifier: MIT OR Apache-2.0
#########################################################################################
# The repository's files cite no defect, issue, phase, plan, decision id, internal
# document or personal account (check_marks.kq says which patterns). A ratchet:
# baseline.txt holds the marks each file still has; a file with more fails.
# check_marks.kq, compiled into a temporary directory, reads `git ls-files`.
# Run by tests/run_checks.sh at every level.
#
# Usage: tests/marks/check_marks.sh            the check: `marks: ... 0 over the baseline`
#        tests/marks/check_marks.sh --update   rewrites baseline.txt from the tree
#        tests/marks/check_marks.sh --list     prints every mark left, file:line
#########################################################################################
set -uo pipefail
REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
WORK="$(mktemp -d "${TMPDIR:-/tmp}/nxmarks.XXXXXX")"
trap 'rm -rf "$WORK"' EXIT
if ! (cd "$WORK" && kqc "$REPO/tests/marks/check_marks.kq" --kqx check_marks.kqx -d "$WORK" -c "$WORK/cache" >"$WORK/nxc.out" 2>&1); then
    echo "marks: FAILED -- check_marks.kq did not compile"
    cat "$WORK/nxc.out"
    exit 1
fi
# Under tests/run_checks.sh the check runs in a snapshot of the tree, which has no .git
# (KQ_CHECK_REPO names the checkout it was taken from).
ROOT="${KQ_CHECK_REPO:-$REPO}"
BASELINE="$REPO/tests/marks/baseline.txt"
cd "$ROOT" || exit 1
case "${1:-}" in
    --update)
        git -c core.quotepath=off ls-files | kqvm --heap-size 512M "$WORK/check_marks.kqx" --update "$BASELINE" > "$WORK/baseline.txt" \
            && sort -k2 "$WORK/baseline.txt" > "$REPO/tests/marks/baseline.txt" \
            && echo "marks: baseline rewritten, $(wc -l < "$REPO/tests/marks/baseline.txt" | tr -d ' ') files" ;;
    --list)
        git -c core.quotepath=off ls-files | kqvm --heap-size 512M "$WORK/check_marks.kqx" --list "$BASELINE" ;;
    *)
        git -c core.quotepath=off ls-files | kqvm --heap-size 512M "$WORK/check_marks.kqx" "$BASELINE" ;;
esac
