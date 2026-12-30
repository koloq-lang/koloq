#!/usr/bin/env bash
# Copyright (c) 2026 Koloq contributors
# SPDX-License-Identifier: MIT OR Apache-2.0
#########################################################################################
# kq_snapshot_exec when the directory of the copy is inside the tree (T538)
#
#   tests/lib/check_snapshot.sh
#
# On a made-up repo: the copy in <repo>/.tmp (a TeamHub bot's TMPDIR) and in <repo>/other
# must succeed and not copy itself; the copy in a directory outside the tree is unchanged.
#########################################################################################
set -uo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
source "$HERE/snapshot.sh"
WORK="$(mktemp -d "${TMPDIR:-/tmp}/kqsnapcheck.XXXXXX")"
trap 'rm -rf "${WORK:?}"' EXIT
FAILS=0
export KOLOQ_STD_LIB="$WORK/std"
mkdir -p "$KOLOQ_STD_LIB" "$WORK/repo/tests" "$WORK/repo/.tmp"
echo 'echo ran-in-copy' > "$WORK/repo/tests/run.sh"
echo junk > "$WORK/repo/.tmp/junk"

# run <case> <snapshot dir> <TMPDIR> <must-not-exist relative path in the copy>
run() {
    local name="$1" snap="$2" tmp="$3" absent="$4" out
    out="$(TMPDIR="$tmp" KOLOQ_GATE_SNAPSHOT="$snap" bash -c \
        "source '$HERE/snapshot.sh'; kq_snapshot_exec '$WORK/repo' tests/run.sh" 2>&1)"
    if ! printf '%s' "$out" | grep -q ran-in-copy; then
        echo "FAIL $name: $out"; FAILS=$((FAILS + 1)); return
    fi
    if [ -e "$snap/tree/$absent" ]; then
        echo "FAIL $name: $absent was copied"; FAILS=$((FAILS + 1)); return
    fi
    echo "ok $name"
}
run "snapshot in .tmp" "$WORK/repo/.tmp/snap" "$WORK/repo/.tmp" .tmp
run "snapshot in .tmp, second run" "$WORK/repo/.tmp/snap" "$WORK/repo/.tmp" .tmp
mkdir -p "$WORK/repo/other"
run "snapshot in another dir of the tree" "$WORK/repo/other/snap" "$WORK/repo/other" other/snap
run "snapshot outside the tree" "$WORK/out/snap" "$WORK/out" .tmp
[ "$FAILS" -eq 0 ]
