#!/usr/bin/env bash
# Copyright (c) 2026 Koloq contributors
# SPDX-License-Identifier: MIT OR Apache-2.0
#########################################################################################
# The rule the implicit modules evolve by (spec 7.7): a method enters `stdext` or `root`
# only if no other module of the standard library already gives it to the same type, and an
# implicit module extends only the language's own types. implicit_extensions.kq reads every
# exported extension of the standard library's sources; a method both give a type fails the
# step, named with its two places, unless implicit_extensions_known.txt lists it -- and a
# line of that list that no longer occurs fails it too.
#
# Usage: tests/frozen/check_implicit_extensions.sh <lib dir> <bin dir>
#########################################################################################
set -uo pipefail
export LC_ALL=C
LIB="${1:?usage: check_implicit_extensions.sh <lib dir> <bin dir>}"
BIN="${2:?usage: check_implicit_extensions.sh <lib dir> <bin dir>}"
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$HERE/../.." && pwd)"
WORK="$(mktemp -d "${TMPDIR:-/tmp}/nximplicit.XXXXXX")"
trap 'rm -rf "$WORK"' EXIT
KQVM="${KOLOQ_C_VM:-$REPO/vm/bin/kqvm}"
export PATH="$BIN:$(dirname "$KQVM"):$PATH"
export KOLOQ_STD_LIB="$LIB"
source "$REPO/toolchain/tests/lib/common.sh"

CHECK="$(kq_build_program "$HERE/implicit_extensions.kq" "$LIB" "$WORK")" || { echo "implicit extensions: FAILED -- cannot build implicit_extensions"; exit 1; }
(cd "$REPO" && find std -name '*.kq' | sort | xargs "$KQVM" --heap-size 1G "$CHECK") >"$WORK/out.txt" 2>&1
grep -v '^implicit extensions:' "$WORK/out.txt" | sed -E 's/ \([^)]*:[0-9]+\)//g' | sort -u >"$WORK/found.txt"
grep -v '^#' "$HERE/implicit_extensions_known.txt" | grep -v '^$' | sort -u >"$WORK/known.txt"
new="$(comm -23 "$WORK/found.txt" "$WORK/known.txt")"
gone="$(comm -13 "$WORK/found.txt" "$WORK/known.txt")"
known="$(comm -12 "$WORK/found.txt" "$WORK/known.txt" | grep -c . || true)"
summary="$(grep '^implicit extensions:' "$WORK/out.txt" | tail -1)"
if [ -z "$summary" ]; then
    cat "$WORK/out.txt"
    echo "implicit extensions: FAILED -- the check gave no result"
    exit 1
fi
status=0
if [ -n "$new" ]; then
    printf '%s\n' "$new" | sed 's/^/  /'
    echo "implicit extensions: FAILED -- $(printf '%s\n' "$new" | grep -c .) method(s) the rule refuses (above)"
    status=1
fi
if [ -n "$gone" ]; then
    printf '%s\n' "$gone" | sed 's/^/  no longer: /'
    echo "implicit extensions: FAILED -- implicit_extensions_known.txt lists what no longer occurs: remove it"
    status=1
fi
echo "$summary; $known known (implicit_extensions_known.txt)"
exit "$status"
