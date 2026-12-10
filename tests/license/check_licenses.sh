#!/usr/bin/env bash
# Copyright (c) 2026 Koloq contributors
# SPDX-License-Identifier: MIT OR Apache-2.0
#########################################################################################
# Every file of the repository is licensed: its header, or REUSE.toml.
# check_licenses.kq, compiled into a temporary directory, reads `git ls-files` and
# REUSE.toml. A few seconds; run by tests/run_checks.sh at every level.
#
# Usage: tests/license/check_licenses.sh   Prints `licenses: N files, ... 0 unlicensed`
#        or each file that is not; exit 0/1.
#########################################################################################
set -uo pipefail
REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
WORK="$(mktemp -d "${TMPDIR:-/tmp}/kqlicenses.XXXXXX")"
trap 'rm -rf "$WORK"' EXIT
if ! (cd "$WORK" && kqc "$REPO/tests/license/check_licenses.kq" --kqx check_licenses.kqx -d "$WORK" -c "$WORK/cache" >"$WORK/kqc.out" 2>&1); then
    echo "licenses: FAILED -- check_licenses.kq did not compile"
    cat "$WORK/kqc.out"
    exit 1
fi
# The repository itself: under tests/run_checks.sh the check runs in a snapshot of the tree,
# which has no .git (KQ_CHECK_REPO names the checkout it was taken from).
ROOT="${KQ_CHECK_REPO:-$REPO}"
cd "$ROOT" && git -c core.quotepath=off ls-files | kqvm --heap-size 256M "$WORK/check_licenses.kqx" REUSE.toml
