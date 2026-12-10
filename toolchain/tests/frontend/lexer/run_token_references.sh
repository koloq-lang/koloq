#!/usr/bin/env bash
#########################################################################################
# The native lexer's tokens against their frozen hashes.
#
# dump_tokens.kq (kqtc.frontend.lexer: KIND|attribute|line|column|offset, then the
# errors) runs on every program of tests/lang/core, tests/lang/code and tests/vm/lang;
# the SHA-256 of each dump must match tests/lang/tokens.sha256. Hashes, not the dumps:
# those are 3.7 MB for 552 files. A difference names the file; to see it, dump the file
# at both commits (`kqvm dump_tokens.kqx <file>`). The toolchain's own sources are left
# out: they change with every commit. A lexer change that moves a token of a frozen
# file shows here first.
#
# Usage: run_token_references.sh <lib dir>   (kqtc.kqs and the stdlib, kq_prepare_lib)
#        UPDATE=1 rewrites tests/lang/tokens.sha256 (review: which files changed, why)
#########################################################################################
set -uo pipefail
LIB="${1:?usage: run_token_references.sh <lib dir>}"
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"          # toolchain/tests/frontend/lexer
REPO="$(cd "$HERE/../../../.." && pwd)"
REFS="$REPO/tests/lang/tokens.sha256"
WORK="$(mktemp -d "${TMPDIR:-/tmp}/nxtokref.XXXXXX")"
trap 'rm -rf "$WORK"' EXIT
source "$REPO/toolchain/tests/lib/common.sh"
KQVM="${KOLOQ_C_VM:-$REPO/vm/bin/kqvm}"

DUMP="$(kq_build_program "$HERE/dump_tokens.kq" "$LIB" "$WORK")" || { echo "cannot build dump_tokens"; exit 1; }

sha256_of() {
    if command -v sha256sum >/dev/null 2>&1; then sha256sum | cut -d' ' -f1; else shasum -a 256 | cut -d' ' -f1; fi
}

# From the repository root, so the paths in the dumps (an error names its file) and in
# the references are the same on every machine.
cd "$REPO" || exit 1
find tests/lang/core/programs tests/lang/code/programs tests/vm/lang/programs -name '*.kq' \
    | LC_ALL=C sort >"$WORK/files"
while IFS= read -r f; do
    # 64M: the tokens of the largest program (290, 55 KB) do not fit in the VM's default heap
    printf '%s  %s\n' "$("$KQVM" --heap-size 64M "$DUMP" "$f" 2>&1 | sha256_of)" "$f"
done <"$WORK/files" >"$WORK/now"

if [ "${UPDATE:-0}" = 1 ]; then
    cp "$WORK/now" "$REFS"
fi
# comm wants its inputs sorted as whole lines (they start with the hash).
LC_ALL=C sort "$WORK/now" >"$WORK/now.sorted"
LC_ALL=C sort "$REFS" >"$WORK/refs.sorted"
# A file whose hash differs, or that went away, fails; a new file (a test program just
# added) is reported, not failed -- its tokens are not frozen yet, nothing regressed.
total="$(grep -c '' "$WORK/now")"
same="$(LC_ALL=C comm -12 "$WORK/now.sorted" "$WORK/refs.sorted" | grep -c '')"
bad=0 new=0
while IFS= read -r line; do
    f="${line#*  }"
    if grep -q "  $f\$" "$REFS"; then
        echo "  DIFFERS: $f"; bad=$((bad + 1))
    else
        echo "  new, not frozen yet: $f"; new=$((new + 1))
    fi
done < <(LC_ALL=C comm -13 "$WORK/refs.sorted" "$WORK/now.sorted")
while IFS= read -r f; do
    grep -q "  $f\$" "$WORK/now" || { echo "  missing: $f"; bad=$((bad + 1)); }
done < <(LC_ALL=C comm -23 "$WORK/refs.sorted" "$WORK/now.sorted" | cut -d' ' -f3)
[ "$new" -gt 0 ] && echo "  (freeze them: UPDATE=1 toolchain/tests/run_tests.sh tokref, then commit tests/lang/tokens.sha256)"
echo "== the native lexer's tokens against tests/lang/tokens.sha256: $same identical of $total files, $new new, $bad different or missing =="
[ "$bad" -eq 0 ]
