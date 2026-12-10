#!/usr/bin/env bash
#########################################################################################
# Time and memory of a compiler on the libraries and the tools.
#
# Builds, one after the other and with nothing read from a cache, every library of
# the standard library (but `actorlib` and `base`, which are assembly), `kqtc`, and the
# tools `kqdis`, `kqa`, `kqc`, `koloq-dbg`, `kql`, and prints for each its wall time and its peak
# resident memory (/usr/bin/time -l), then the totals. The compiler is the one named
# by KQC (default: `kqc` on PATH); the same loads measure a kqc.kqx on the
# C VM: KQC="vm/bin/kqvm --heap-size 3G <kqc.kqx>" (its words split).
#
# Run it alone: a machine doing something else changes the times.
#
# With --programs, the targets are the programs of tests/vm/lang with a reference
# output instead (but those loading a dynamic library), each built alone into an
# executable against the libraries of the tests, as the generator harness's `run`
# stage builds them.
#
# Requires an active development environment (build/devenv.sh).
# Usage: measure_kqc.sh [--programs] [-O <level>] [<output.tsv>]     (default level: 1)
#        KQC_MEASURE_LIBS names the targets (default: all of them).
# Output, tab-separated: target, source lines, seconds, megabytes, exit status.
#########################################################################################

set -uo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"          # toolchain/tests/generator
TESTS="$(cd "$HERE/.." && pwd)"
REPO_ROOT="$(cd "$TESTS/../.." && pwd)"
source "$TESTS/lib/common.sh"

PROGRAMS=0
if [ "${1:-}" = "--programs" ]; then PROGRAMS=1; shift; fi
LEVEL=1
if [ "${1:-}" = "-O" ]; then LEVEL="$2"; shift 2; fi
OUT="${1:-/dev/stdout}"
KQC="${KQC:-kqc}"

WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT

# measure <target> <lines> <dir> <command...>: one line of measures.tsv.
measure() {
    local target="$1" lines="$2" dir="$3" status
    shift 3
    (cd "$dir" && /usr/bin/time -l "$@") >"$WORK/log" 2>"$WORK/time"
    status=$?
    awk -v t="$target" -v l="$lines" -v s="$status" \
        '/ real /{sec=$1} /maximum resident set size/{mb=$1/1048576} END{printf "%s\t%d\t%.2f\t%.0f\t%d\n", t, l, sec, mb, s}' \
        "$WORK/time" >>"$WORK/measures.tsv"
}

: >"$WORK/measures.tsv"
if [ "$PROGRAMS" = 1 ]; then
    PROGRAMS_DIR="$REPO_ROOT/tests/vm/lang/programs"
    VMLIBS="$(kq_vm_libs "$WORK")"
    for ref in "$REPO_ROOT"/tests/vm/lang/references/*.ref; do
        name="$(basename "$ref" .ref)"
        [ -f "$PROGRAMS_DIR/$name.kq" ] || continue
        grep -q "dynlib" "$PROGRAMS_DIR/$name.kq" && continue
        # shellcheck disable=SC2086
        measure "$name" "$(wc -l <"$PROGRAMS_DIR/$name.kq" | tr -d ' ')" "$PROGRAMS_DIR" \
            $KQC "$name.kq" -f -O "$LEVEL" -d "$WORK/out/$name" -l "$VMLIBS" -l "$KOLOQ_STD_LIB" --kqx "$name.kqx"
    done
    cat "$WORK/measures.tsv" >"$OUT"
    awk -F'\t' '{n++; l+=$2; s+=$3; if ($4>m) m=$4; if ($5!=0) f++}
         END{printf "TOTAL programs level=%s targets=%d lines=%d seconds=%.2f peak=%dMB failed=%d\n", L, n, l, s, m, f+0}' L="$LEVEL" "$WORK/measures.tsv" >&2
    exit 0
fi

TARGETS="${KQC_MEASURE_LIBS:-$(kq_corpus_libs)}"

# The tools are compiled against a fresh kqtc.kqs.
kq_prepare_lib "$WORK/nxtclib" >"$WORK/kqtc.log" 2>&1 || { cat "$WORK/kqtc.log" >&2; exit 1; }

for target in $TARGETS; do
    src="$(kq_lib_src "$target")"
    if kq_is_tool "$target"; then kind="--kqx $target.kqx"; else kind="--kqs $target.kqs"; fi
    lines=$(find "$src/$target" -name '*.kq' -exec cat {} + | wc -l | tr -d ' ')
    # shellcheck disable=SC2086
    measure "$target" "$lines" "$src" $KQC "$target" -f -O "$LEVEL" -d "$WORK/out/$target" \
        -l "$WORK/nxtclib" -l "$KOLOQ_STD_LIB" $kind $(kq_lib_flags "$target")
done
cat "$WORK/measures.tsv" >"$OUT"
awk -F'\t' '{n++; l+=$2; s+=$3; if ($4>m) m=$4; if ($5!=0) f++}
     END{printf "TOTAL level=%s targets=%d lines=%d seconds=%.2f peak=%dMB failed=%d\n", L, n, l, s, m, f+0}' L="$LEVEL" "$WORK/measures.tsv" >&2
