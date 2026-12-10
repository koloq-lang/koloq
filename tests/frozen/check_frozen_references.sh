#!/usr/bin/env bash
# Copyright (c) 2026 Koloq contributors
# SPDX-License-Identifier: MIT OR Apache-2.0
#########################################################################################
# The references a 1.x keeps (spec 12.7, 14.6 rule 5): what the toolchain and the standard
# library offer a binary built by an earlier 1.x.
#   natives.txt  the catalog of the natives (kqtc.format.natives): `0x<id> <name>`; a number
#                is never given another name, nor removed.
#   api/<lib>.txt the API index of each library of the standard library (`api_index_data`,
#                with its members): `<entry>#<fingerprint> <kind>`; an entry is never changed
#                nor removed.
# What the tree offers is compared with them: an entry of a reference that the tree does not
# offer the same fails the check, named; an entry the tree adds is counted, and allowed.
# Until the first release candidate the references follow the tree: UPDATE=1 rewrites them
# (review the diff); from the release candidate on they are frozen, and a failure is a
# change a 1.x may not make.
#
# Usage: tests/frozen/check_frozen_references.sh <lib dir> <bin dir>
#########################################################################################
set -uo pipefail
export LC_ALL=C   # one order for sort and comm
LIB="${1:?usage: check_frozen_references.sh <lib dir> <bin dir>}"
BIN="${2:?usage: check_frozen_references.sh <lib dir> <bin dir>}"
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$HERE/../.." && pwd)"
WORK="$(mktemp -d "${TMPDIR:-/tmp}/nxfrozen.XXXXXX")"
trap 'rm -rf "$WORK"' EXIT
KQVM="${KOLOQ_C_VM:-$REPO/vm/bin/kqvm}"
export PATH="$BIN:$(dirname "$KQVM"):$PATH"
export KOLOQ_STD_LIB="$LIB"
source "$REPO/toolchain/tests/lib/common.sh"

# The natives' catalog, from the source of native_name: one `0xID: return "name"` per native.
sed -nE '/^export fn native_name/,/^}/ s/^[[:space:]]*(0x[0-9A-Fa-f]+): return "([^"]+)".*$/\1 \2/p' \
    "$REPO/toolchain/kqtc/format/natives/natives.kq" >"$WORK/natives.txt"
DUMP="$(kq_build_program "$HERE/api_reference.kq" "$LIB" "$WORK")" || { echo "frozen references: FAILED -- cannot build api_reference"; exit 1; }
mkdir -p "$WORK/api"
for lib in "$LIB"/*.kqs; do
    name="$(basename "$lib" .kqs)"
    case "$name" in kqtc|base|actor) continue ;; esac   # the toolchain's library, the runtime's assembly
    "$KQVM" --heap-size 512M "$DUMP" "$lib" >"$WORK/api/$name.txt" 2>/dev/null || rm -f "$WORK/api/$name.txt"
done

if [ "${UPDATE:-0}" = 1 ]; then
    rm -rf "$HERE/api"
    mkdir -p "$HERE/api"
    cp "$WORK/natives.txt" "$HERE/natives.txt"
    cp "$WORK"/api/*.txt "$HERE/api/"
    echo "frozen references: rewritten ($(wc -l <"$HERE/natives.txt") natives, $(ls "$HERE/api" | wc -l) libraries)"
    exit 0
fi

failed=0
added=0
entries=0
# compare <reference> <current> <label>: each line of the reference must be in the current.
compare() {
    local missing new
    missing="$(comm -23 <(sort "$1") <(sort "$2"))"
    new="$(comm -13 <(sort "$1") <(sort "$2") | wc -l)"
    entries=$((entries + $(wc -l <"$1")))
    added=$((added + new))
    if [ -n "$missing" ]; then
        failed=$((failed + $(printf '%s\n' "$missing" | wc -l)))
        printf '%s\n' "$missing" | head -20 | sed "s|^|  $3: changed or removed: |"
    fi
}
compare "$HERE/natives.txt" "$WORK/natives.txt" "natives"
libraries=0
for ref in "$HERE"/api/*.txt; do
    name="$(basename "$ref" .txt)"
    libraries=$((libraries + 1))
    if [ ! -f "$WORK/api/$name.txt" ]; then
        echo "  api $name: the library is gone"
        failed=$((failed + 1))
        continue
    fi
    compare "$ref" "$WORK/api/$name.txt" "api $name"
done
for cur in "$WORK"/api/*.txt; do
    name="$(basename "$cur" .txt)"
    [ -f "$HERE/api/$name.txt" ] || { echo "  api $name: a new library, not frozen yet"; }
done
if [ "$failed" -eq 0 ]; then
    echo "frozen references: $entries entries in $libraries libraries and the natives, 0 changed or removed, $added added"
else
    echo "frozen references: FAILED -- $failed entries changed or removed (UPDATE=1 rewrites the references before the release candidate)"
    exit 1
fi
