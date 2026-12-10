#!/usr/bin/env bash
#########################################################################################
# The fuzzing campaign of the standard library's parsers (parsers/fuzz_parsers.kq).
# Not a check level: a bounded campaign
# run by hand, whose findings become regression cases.
#
#   tests/fuzz/run_parser_fuzz.sh <out-dir> [iterations] [seed] [target...]
#
# Targets: json, toml, markdown (all three by default). The seeds are the repository's
# own .json, .toml and .md files below 8 KiB. Each target runs parsers/fuzz_parsers.kq
# under a time limit; a finding is <out-dir>/<target>/finding-<n>.txt, a VM fault or a
# hang leaves the input in <out-dir>/<target>/current.txt. Needs the environment
# (koloq.source) and the tree's kqvm (build/build.sh kqvm).
#########################################################################################
set -uo pipefail

if [ $# -lt 1 ]; then
    echo "usage: $0 <out-dir> [iterations] [seed] [target...]" >&2
    exit 2
fi
OUT="$(mkdir -p "$1" && cd "$1" && pwd)"
ITER="${2:-20000}"
SEED="${3:-1}"
shift $(( $# < 3 ? $# : 3 ))
TARGETS=("$@")
[ ${#TARGETS[@]} -eq 0 ] && TARGETS=(json toml markdown)

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
KQVM="$ROOT/vm/bin/kqvm"
: "${KOLOQ_STD_LIB:?run with the environment (koloq.source)}"

kqc "$HERE/parsers/fuzz_parsers.kq" -d "$OUT/build" -c "$OUT/build/cache" --kqx fuzz_parsers.kqx >"$OUT/build.log" 2>&1 ||
    { echo "the driver does not compile: $OUT/build.log" >&2; exit 1; }

status=0
for target in "${TARGETS[@]}"; do
    case "$target" in
        json) ext=json ;;
        toml) ext=toml ;;
        markdown) ext=md ;;
        *) echo "unknown target: $target" >&2; exit 2 ;;
    esac
    dir="$OUT/$target"
    rm -rf "$dir" && mkdir -p "$dir"
    git -C "$ROOT" ls-files "*.$ext" | while read -r f; do
        [ -f "$ROOT/$f" ] && [ "$(wc -c < "$ROOT/$f")" -lt 8192 ] && echo "$ROOT/$f"
    done > "$dir/seeds.txt"
    # a time limit without `timeout` (macOS has none): perl's alarm
    perl -e 'alarm shift; exec @ARGV' 3600 "$KQVM" --heap-size 512M -l "$KOLOQ_STD_LIB" \
        "$OUT/build/fuzz_parsers.kqx" "$target" "$dir/seeds.txt" "$dir" "$ITER" "$SEED" >"$dir/run.log" 2>&1
    rc=$?
    echo "$target: exit $rc, $(tail -1 "$dir/run.log")"
    [ $rc -ne 0 ] && status=1
    grep -q '^FINDING' "$dir/run.log" && status=1
done
exit $status
