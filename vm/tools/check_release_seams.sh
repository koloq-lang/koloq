#!/usr/bin/env bash
# Copyright (c) 2026 Koloq contributors
# SPDX-License-Identifier: MIT OR Apache-2.0
# The release `kqvm` pays nothing for the debugger.
# Builds `kqvm` twice from copies of this tree -- as it is, and with every
# debug hook call site (KQVM_DEBUG_HOOK, KQVM_MEM_ACCESS_HOOK,
# KQVM_DEBUG_EXCEPTION_HOOK, KQVM_DEBUG_ACTOR_SPAWN_HOOK) deleted from the
# sources -- and requires the two binaries to be byte-identical. Proves the
# seams expand to nothing instead of assuming it (the build is
# deterministic: two builds of one tree are identical too).
set -euo pipefail
here="$(cd "$(dirname "$0")/.." && pwd)"
work="$(mktemp -d "${TMPDIR:-/tmp}/kqvm_seams.XXXXXX")"
trap 'rm -rf "$work"' EXIT
# Same path length for both copies: nothing path-dependent may differ.
rsync -a --exclude bin --exclude bench "$here/" "$work/with/"
rsync -a --exclude bin --exclude bench "$here/" "$work/none/"
bash "$here/tools/strip_debug_seams.sh" "$work/none"
(cd "$work/with" && make bin/kqvm >/dev/null)
(cd "$work/none" && make bin/kqvm >/dev/null)
if cmp -s "$work/with/bin/kqvm" "$work/none/bin/kqvm"; then
    echo "release kqvm: identical with and without the debug seams"
else
    echo "release kqvm: DIFFERS without the debug seams" >&2
    exit 1
fi
