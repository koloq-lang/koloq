#!/usr/bin/env bash
# Copyright (c) 2026 Koloq contributors
# SPDX-License-Identifier: MIT OR Apache-2.0
#########################################################################################
# The table of the native ids this VM has: src/core/native_ids.c, which the load-time
# verifier reads to refuse a call to a native it does not have (rule V-N1).
#
# The ids are those the natives' dispatchers name in a `case` (src/native/*_natives.c and
# src/core/rt_natives.c):
# a hex literal, or an KQVM_NATIVE_ID_* defined with a hex value in the VM's sources or
# headers (the _MIN and _MAX bounds of a family are not natives).
#
# Usage: vm/tools/gen_native_ids.sh           write src/core/native_ids.c
#        vm/tools/gen_native_ids.sh --check   exit 1 when the file is not what the
#                                                    sources give (`make test` runs it)
#########################################################################################
set -euo pipefail

here="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
out="$here/src/core/native_ids.c"

ids() {
    local defines cases
    defines="$(cat "$here"/src/native/*.c "$here"/src/core/*.c "$here"/src/core/*.h "$here"/include/kqvm/*.h |
        sed -nE 's/^[[:space:]]*#[[:space:]]*define[[:space:]]+(KQVM_NATIVE_ID_[A-Za-z0-9_]+)[[:space:]]+\(?[[:space:]]*(0x[0-9A-Fa-f]+)[uU]?.*$/\1 \2/p' |
        grep -vE '_(MIN|MAX) ')"
    cases="$(cat "$here"/src/native/*_natives.c "$here"/src/core/rt_natives.c |
        grep -oE 'case[[:space:]]+([A-Za-z_][A-Za-z0-9_]*|0x[0-9A-Fa-f]+[uU]?)[[:space:]]*:' |
        sed -E 's/^case[[:space:]]+//; s/[[:space:]]*:$//; s/[uU]$//')"
    awk '
        NR == FNR { value[$1] = $2; next }
        /^0x/ { print; next }
        ($1 in value) { print value[$1] }' <(printf '%s\n' "$defines") <(printf '%s\n' "$cases") |
        while read -r hex; do printf '%d\n' "$hex"; done | sort -n -u
}

# The ids a module's dispatcher (src/native/*_natives.c) has that rt_natives.c never routes
# to it: rt_natives.c sends a module the ids between its KQVM_NATIVE_ID_<module>_MIN and _MAX,
# so an id past the bound is in the table -- the loader accepts the call -- and refused when it
# is called. One `<hex>` per line, nothing when every id is routed.
unrouted() {
    local defines lo hi v ok r
    local -a ranges=()
    defines="$(cat "$here"/src/native/*.c "$here"/src/core/*.c "$here"/src/core/*.h "$here"/include/kqvm/*.h |
        sed -nE 's/^[[:space:]]*#[[:space:]]*define[[:space:]]+(KQVM_NATIVE_ID_[A-Za-z0-9_]+)[[:space:]]+\(?[[:space:]]*(0x[0-9A-Fa-f]+)[uU]?.*$/\1 \2/p')"
    while read -r lo hi; do
        ranges+=("$(printf '%d %d' "$lo" "$hi")")
    done < <(grep -oE 'native_id >= KQVM_NATIVE_ID_[A-Z0-9_]+_MIN && native_id <= KQVM_NATIVE_ID_[A-Z0-9_]+_MAX' "$here"/src/core/rt_natives.c |
        sed -E 's/native_id >= ([A-Z0-9_]+) && native_id <= ([A-Z0-9_]+)/\1 \2/' |
        awk 'NR == FNR { value[$1] = $2; next } ($1 in value) && ($2 in value) { print value[$1], value[$2] }' \
            <(printf '%s\n' "$defines") -)
    cat "$here"/src/native/*_natives.c |
        grep -oE 'case[[:space:]]+([A-Za-z_][A-Za-z0-9_]*|0x[0-9A-Fa-f]+[uU]?)[[:space:]]*:' |
        sed -E 's/^case[[:space:]]+//; s/[[:space:]]*:$//; s/[uU]$//' |
        awk 'NR == FNR { value[$1] = $2; next } /^0x/ { print; next } ($1 in value) { print value[$1] }' \
            <(printf '%s\n' "$defines") - | sort -u |
        while read -r hex; do
            v=$(printf '%d' "$hex"); ok=0
            for r in "${ranges[@]}"; do
                read -r lo hi <<<"$r"
                if [ "$v" -ge "$lo" ] && [ "$v" -le "$hi" ]; then ok=1; break; fi
            done
            [ "$ok" = 1 ] || printf '0x%04X\n' "$v"
        done | sort -u
}

render() {
    local list
    list="$(ids)"
    cat <<'EOF'
/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* native_ids.c -- the native ids this VM has, in order. Written by
 * vm/tools/gen_native_ids.sh from the natives' dispatchers: do not edit by hand
 * (`make test` checks it against the sources). */
#include "kqvm/cpu.h"

static const uint16_t kqvm_native_ids[] = {
EOF
    printf '%s\n' "$list" | awk '{ printf("%s0x%04X,", (NR % 8 == 1) ? "    " : " ", $1); if (NR % 8 == 0) printf("\n") } END { if (NR % 8 != 0) printf("\n") }'
    cat <<'EOF'
};

int kqvm_native_known(uint32_t id) {
    size_t lo = 0, hi = sizeof(kqvm_native_ids) / sizeof(kqvm_native_ids[0]);
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (kqvm_native_ids[mid] < id) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    return lo < sizeof(kqvm_native_ids) / sizeof(kqvm_native_ids[0]) && kqvm_native_ids[lo] == id;
}
EOF
}

if [ "${1:-}" = "--check" ]; then
    if ! diff -q <(render) "$out" >/dev/null 2>&1; then
        echo "native ids: $out is not what the natives' sources give: run vm/tools/gen_native_ids.sh" >&2
        exit 1
    fi
    missed="$(unrouted)"
    if [ -n "$missed" ]; then
        echo "native ids: rt_natives.c routes no module to $(printf '%s' "$missed" | tr '\n' ' ') -- move its KQVM_NATIVE_ID_<module>_MAX" >&2
        exit 1
    fi
    echo "native ids: $(ids | wc -l | tr -d ' ') natives, table up to date, each routed to its module"
    exit 0
fi
render > "$out"
echo "native ids: wrote $(ids | wc -l | tr -d ' ') natives to $out"
