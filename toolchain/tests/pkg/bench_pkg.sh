#!/usr/bin/env bash
#########################################################################################
# The fixed loads of koloq: the installed native koloq on the C VM,
# on the demos' workspace (doc/lang/demo, 83 packages).
#
#   1. build-cold   `koloq build`, empty store, build cache and target
#   2. build-warm   the same again: nothing to rebuild, fingerprints only
#   3. lock         `koloq lock` (resolution only)
#   4. tree         `koloq tree`
#
# Each load runs RUNS times (default 3); each run's exit status is checked and its output
# compared with the first run's before its time counts (a failed run measures nothing).
# Prints, per load, the times (s) and the peak resident memory (MB) of each run, then the
# best time. Wants an idle machine: a busy one makes the times wrong, not slow.
#
# The objective for build-cold: 17.6 s at most.
#
# Usage: toolchain/tests/pkg/bench_pkg.sh [load...]     RUNS=n   KEEP_WORK=1
# Needs koloq (the installed toolchain) on PATH and KOLOQ_STD_LIB.
#########################################################################################

set -uo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$HERE/../../.." && pwd)"
cd "$REPO" || exit 1

RUNS="${RUNS:-3}"
LOADS=("$@")
[ ${#LOADS[@]} -eq 0 ] && LOADS=(build-cold build-warm lock tree)
command -v koloq >/dev/null || { echo "error: koloq is not on PATH" >&2; exit 1; }
[ -n "${KOLOQ_STD_LIB:-}" ] || { echo "error: KOLOQ_STD_LIB is not set" >&2; exit 1; }

WORK="$(mktemp -d "${TMPDIR:-/tmp}/koloq-bench.XXXXXX")"
[ "${KEEP_WORK:-0}" = 1 ] && echo "work dir: $WORK" || trap 'rm -rf "$WORK"' EXIT

# The corpus, copied without what a build leaves; its warm state (target, store) survives
# from one load to the next.
rsync -a --exclude target --exclude .koloq --exclude .koloq-cache doc/lang/demo/ "$WORK/demo/"

# prepare <load>: the state a run starts from -- cold for the cold build (target, store and
# build cache removed), warm for the others (a first untimed build when there is none).
prepare() {
    case "$1" in
        build-cold) rm -rf "$WORK/demo/target" "$WORK/demo/.koloq" "$WORK/home" ;;
        build-warm|lock|tree)
            [ -d "$WORK/demo/target" ] || koloq build -C "$WORK/demo" --home "$WORK/home" >/dev/null 2>&1 ;;
    esac
}

command_of() {
    case "$1" in
        build-cold|build-warm) echo "build" ;;
        lock) echo "lock" ;;
        tree) echo "tree" ;;
    esac
}

# The time and the peak memory of a command: `/usr/bin/time -l` (macOS) or `-v` (Linux).
case "$(uname -s)" in
    Darwin) TIME_FLAG=-l ;;
    *) TIME_FLAG=-v ;;
esac

peak_mb() {
    case "$TIME_FLAG" in
        -l) grep 'maximum resident set size' "$1" | awk '{printf "%.0f", $1 / 1048576}' ;;
        -v) grep 'Maximum resident set size' "$1" | awk '{printf "%.0f", $NF / 1024}' ;;
    esac
}

# one <load> <run>: one timed run, its time and peak memory appended to the results.
one() {
    local load="$1" run="$2" out="$WORK/out-$1-$2" status secs mb
    prepare "$load"
    /usr/bin/time $TIME_FLAG koloq "$(command_of "$load")" -C "$WORK/demo" --home "$WORK/home" \
        >"$out" 2>"$out.time"
    status=$?
    secs="$(grep -E '^ *[0-9.]+ real|Elapsed \(wall clock\)' "$out.time" | awk '{print $1}' | head -1)"
    case "$secs" in *:*) secs="$(echo "$secs" | awk -F: '{print $1 * 60 + $2}')" ;; esac
    mb="$(peak_mb "$out.time")"
    echo "$load $run $status $secs $mb" >>"$WORK/results"
}

for load in "${LOADS[@]}"; do
    for ((r = 1; r <= RUNS; r++)); do
        one "$load" "$r"
    done
done

# normalized <file prefix>: a run's standard output, then its error output without the
# lines of /usr/bin/time.
normalized() {
    { cat "$1"; grep -v -E '^ +[0-9.]+ |^\s+[A-Z][a-z].*: ' "$1.time"; }
}

echo "== koloq $(koloq --version | awk '{print $2}'): $RUNS run(s) per load (s, MB peak) =="
for load in "${LOADS[@]}"; do
    for ((r = 2; r <= RUNS; r++)); do
        cmp -s <(normalized "$WORK/out-$load-1") <(normalized "$WORK/out-$load-$r") \
            || echo "MISMATCH $load run $r: $(diff <(normalized "$WORK/out-$load-1") <(normalized "$WORK/out-$load-$r") | head -3 | tr '\n' ' ')"
    done
    line="$(awk -v l="$load" '$1 == l' "$WORK/results")"
    bad="$(echo "$line" | awk '$3 != 0' | wc -l | tr -d ' ')"
    times="$(echo "$line" | awk '{printf "%s ", $4}')"
    mbs="$(echo "$line" | awk '{printf "%s ", $5}')"
    best="$(echo "$line" | awk 'NR == 1 || $4 < b { b = $4 } END { print b }')"
    printf '%-11s times: %-24s best: %6ss  peak MB: %s%s\n' "$load" "$times" "$best" "$mbs" \
        "$([ "$bad" != 0 ] && echo "  FAILED x$bad (see $WORK/out-$load-*)")"
done
