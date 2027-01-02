#!/usr/bin/env bash
# Copyright (c) 2026 Koloq contributors
# SPDX-License-Identifier: MIT OR Apache-2.0
#
# Compiles every example of the quick card proposals with kqc and checks it:
#   examples/<name>.kq       a whole program (the card shows the part between the
#                            `// card:begin` and `// card:end` lines, or all of it)
#   examples/<name>.expect   first line `ok` then the expected output, or
#                            `error KQC-Exxx`, the code kqc must report
# The card is built from these very files, so what it shows is what was checked.
#
# Usage: check-examples.sh      (needs kqc and kqvm on PATH: an active development
#                                environment or an installed toolchain)
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
command -v kqc >/dev/null || { echo "kqc not found on PATH" >&2; exit 2; }
command -v kqvm >/dev/null || { echo "kqvm not found on PATH" >&2; exit 2; }
WORK="$(mktemp -d)"
trap 'rm -r "$WORK"' EXIT
echo "kqc: $(kqc --version | head -1)"
fail=0
for src in "$HERE"/examples/*.kq; do
    name="$(basename "$src" .kq)"
    expect="$HERE/examples/$name.expect"
    want="$(head -1 "$expect")"
    mkdir -p "$WORK/$name"
    if [ "$want" = ok ]; then
        if ! kqc --kqx "$name" -d "$WORK/$name/out" "$src" >"$WORK/$name/log" 2>&1; then
            echo "FAILED $name: does not compile"; cat "$WORK/$name/log"; fail=1; continue
        fi
        kqvm "$WORK/$name/out/$name.kqx" >"$WORK/$name/stdout" 2>&1 || true
        if tail -n +2 "$expect" | diff -u - "$WORK/$name/stdout" >"$WORK/$name/diff"; then
            echo "ok     $name"
        else
            echo "FAILED $name: output differs"; cat "$WORK/$name/diff"; fail=1
        fi
    else
        code="${want#error }"
        if kqc --kqx "$name" -d "$WORK/$name/out" "$src" >"$WORK/$name/log" 2>&1; then
            echo "FAILED $name: compiles, expected $code"; fail=1
        elif grep -q "$code" "$WORK/$name/log"; then
            echo "ok     $name ($code)"
        else
            echo "FAILED $name: expected $code"; cat "$WORK/$name/log"; fail=1
        fi
    fi
done
exit $fail
