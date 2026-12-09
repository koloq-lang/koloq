#!/bin/bash
# Runs the bench for one model on both task sets and the conditions given, one after the
# other, each in its own work directory work/<set>/<condition>/<model>/:
#     measure.sh <claude|agy> <model> <condition>... [-- runner options]
# A condition is `bare`, `skills` (the context of contexts/make_skills.sh, from the
# skills of doc/skills/) or `skills_mcp` (the same context, for the solver
# claude_mcp, which also gives the model koloq-mcp's tools). It calls the model: it is never
# run by the gate.
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../../.." && pwd)
SOLVER=$1; MODEL=$2; shift 2
CONDITIONS=()
while [ $# -gt 0 ] && [ "$1" != "--" ]; do CONDITIONS+=("$1"); shift; done
[ "${1:-}" = "--" ] && shift
mkdir -p "$HERE/work"
for cond in "${CONDITIONS[@]}"; do
    CONTEXT=()
    if [ "$cond" = skills ] || [ "$cond" = skills_mcp ]; then
        "$HERE/contexts/make_skills.sh" > "$HERE/work/skills.md"
        CONTEXT=(--context "$HERE/work/skills.md")
    fi
    for set in tasks tasks_hard; do
        W="$HERE/work/$set/$cond/$MODEL"
        rm -rf "$W"
        KQ_BENCH_MODEL=$MODEL kqvm "$HERE/out/run_ai_bench.kqx" --root "$ROOT" --tasks "$HERE/$set" \
            --solver "$HERE/solvers/$SOLVER.sh" --condition "$cond" --attempts 3 --work "$W" \
            "${CONTEXT[@]}" "$@" 2>&1 | tail -1 | sed "s|^|$set $MODEL: |"
    done
done
