#!/usr/bin/env bash
# Copyright (c) 2026 Koloq contributors
# SPDX-License-Identifier: MIT OR Apache-2.0
# Deletes every debug hook call site (KQVM_DEBUG_HOOK, KQVM_MEM_ACCESS_HOOK,
# KQVM_DEBUG_EXCEPTION_HOOK, KQVM_DEBUG_ACTOR_SPAWN_HOOK) from a COPY of vm,
# for the release-seams check: the release `kqvm` built from that copy must be
# byte-identical to one built from the tree as it is.
#
#     tools/strip_debug_seams.sh <copy-of-vm>
#
# A call site is a line made of the call alone, its statement ended on that line (what
# follows the `;`, a comment, goes with it). Fails when nothing was removed, or when a
# call site is left. Shared by check_release_seams.sh (POSIX, Makefile) and
# check_release_seams_windows.sh (MSVC), so the two checks remove exactly the same
# thing. Was strip_debug_seams.py (C2 harness port H6: no Python in the checks).
set -euo pipefail
root="$1"
hooks='KQVM_(DEBUG_HOOK|MEM_ACCESS_HOOK|DEBUG_EXCEPTION_HOOK2?|DEBUG_ACTOR_SPAWN_HOOK)'
site="^[[:blank:]]*${hooks}\\([^;]*\\);"
removed=0
left=0
# kqvm's hook sits inside its NEXT() macro, on the line of its definition: taken out of the line
while IFS= read -r f; do
    n=$(grep -c 'KQVM_DEBUG_HOOK(cpu); ' "$f" || true)
    if [ "$n" -gt 0 ]; then
        sed 's/KQVM_DEBUG_HOOK(cpu); //' "$f" >"$f.stripped"
        mv "$f.stripped" "$f"
        removed=$((removed + n))
    fi
done < <(find "$root/src" -name '*.c')
while IFS= read -r f; do
    n=$(grep -cE "$site" "$f" || true)
    if [ "$n" -gt 0 ]; then
        grep -vE "$site" "$f" >"$f.stripped" || true
        mv "$f.stripped" "$f"
        removed=$((removed + n))
    fi
done < <(find "$root/src" -name '*.c'; find "$root/include" -name '*.h')
while IFS= read -r f; do
    # a call left anywhere, a macro's body included (NEXT's); only the hooks' own definitions aside
    n=$(grep -E "${hooks}2?\\(" "$f" | grep -cvE "#define[[:blank:]]+${hooks}2?\\(" || true)
    left=$((left + n))
done < <(find "$root/src" -name '*.c'; find "$root/include" -name '*.h')
echo "seams removed: $removed"
if [ "$removed" -eq 0 ] || [ "$left" -ne 0 ]; then
    echo "could not remove every seam ($left left)" >&2
    exit 1
fi
