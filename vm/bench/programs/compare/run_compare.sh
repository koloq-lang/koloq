#!/bin/bash
# Paired Koloq-on-C99-VM vs native-CPython comparison of one element.
# ../../run_bench.py --compare-python runs the same comparison for every
# element, beside the rest of the benchmark.
#
# usage: run_compare.sh <element> <N>      e.g. run_compare.sh loop 5000000
#   element = fib | loop | class | array | string | map
# Runs cmp_<element>.kq (with __N__ substituted) on kqvm and cmp_<element>.py on
# python3, best of 3 each, and prints both times and the kqvm/python ratio.
HERE="$(cd "$(dirname "$0")" && pwd)"
KQVM="$HERE/../../../bin/kqvm"
WORK="${TMPDIR:-/tmp}/kqvm_compare_work"
mkdir -p "$WORK"
# kqc: the one of the active development environment (build/devenv.sh).
command -v kqc >/dev/null || { echo "kqc not on PATH: activate the development environment (build/devenv.sh)" >&2; exit 1; }

el="$1"; n="$2"
name="cmp_${el}"
sed "s/__N__/${n}/g" "$HERE/${name}.kq" > "$WORK/${name}_${n}.kq"
if ! (cd "$WORK" && kqc "${name}_${n}.kq" --kqx "${name}_${n}.kqx") > "$WORK/${name}_${n}.compile.log" 2>&1; then
    echo "$name N=$n COMPILE_FAIL (see $WORK/${name}_${n}.compile.log)"; exit 1
fi
kqx="$WORK/output/${name}_${n}.kqx"
[ -f "$kqx" ] || kqx="$WORK/${name}_${n}.kqx"

best_kq=999999
for r in 1 2 3; do
    s=$(date +%s.%N)
    "$KQVM" --heap-size 512M "$kqx" > "$WORK/${name}_${n}.out" 2> "$WORK/${name}_${n}.err" || { echo "$name N=$n KQVM_FAIL: $(tail -1 "$WORK/${name}_${n}.err")"; exit 1; }
    e=$(date +%s.%N)
    t=$(echo "$e - $s" | bc)
    best_kq=$(echo "if ($t < $best_kq) $t else $best_kq" | bc)
done
best_py=999999
for r in 1 2 3; do
    s=$(date +%s.%N)
    python3 "$HERE/${name}.py" "$n" > "$WORK/${name}_${n}.pyout" 2>&1
    e=$(date +%s.%N)
    t=$(echo "$e - $s" | bc)
    best_py=$(echo "if ($t < $best_py) $t else $best_py" | bc)
done
same="OK"
[ "$(cat "$WORK/${name}_${n}.out")" = "$(cat "$WORK/${name}_${n}.pyout")" ] || same="OUTPUT_DIFFERS"
ratio=$(echo "scale=1; $best_kq / $best_py" | bc)
printf "%-8s N=%-9d kqvm=%7.3fs  python=%7.3fs  ratio(kqvm/py)=%5sx  %s\n" "$el" "$n" "$best_kq" "$best_py" "$ratio" "$same"
