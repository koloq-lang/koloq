#!/usr/bin/env bash
#########################################################################################
# corediag: the diagnostics of tests/lang/core, frozen on the native compiler.
# For every program of the suite, the native frontend's check
# (dump_symbols.kq --no-symbols --codes: the analysis alone, without implicit libraries
# or linking) must print exactly its frozen
# reference, tests/lang/core/diagnostics/<name>.diag: the status and, for each warning
# and error, its position, its code and its message. The symbol table is internal and
# is not frozen: only the diagnostics are.
#
# The programs: those with a reference in tests/lang/core/references, and those frozen
# here only (their diagnostics are frozen on the native compiler alone): a .diag without a .ref.
#
# UPDATE=1 rewrites the references from the native output: only on purpose, in a
# commit that says so (review the diff). CORE_ADD="<name> ..." freezes new programs
# of tests/lang/core/programs.
# Requires an active development environment (build/devenv.sh) with a built standard library.
#########################################################################################
set -uo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"          # toolchain/tests/frontend/check
TESTS="$(cd "$HERE/../.." && pwd)"                             # toolchain/tests
REPO_ROOT="$(cd "$TESTS/../.." && pwd)"
source "$TESTS/lib/common.sh"

CORE="$REPO_ROOT/tests/lang/core"
FROZEN="$CORE/diagnostics"
KQVM="${KOLOQ_C_VM:-$REPO_ROOT/vm/bin/kqvm}"
if [ ! -x "$KQVM" ]; then
    echo "error: the C VM is not built: $KQVM (make -C vm)" >&2
    exit 1
fi

WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT

# The native compiler builds kqtc.kqs and the dumper.
source "$REPO_ROOT/build/kqc_choice.sh"
KOLOQ_KQC=native kqc_choose || exit 1
KEEP="$KQ_CACHE/corediag"
mkdir -p "$KEEP/lib" "$KEEP/bin"
(cd "$KQ_TOOLCHAIN_DIR" && "${KQC_CMD[@]}" kqtc -c "$KEEP/cache-kqtc" -d "$KEEP/lib" -l "$KOLOQ_STD_LIB" \
    --kqs kqtc.kqs --quiet) >"$WORK/lib.log" 2>&1 || {
    echo "error: kqtc.kqs does not build:" >&2; tail -20 "$WORK/lib.log" >&2; exit 1; }
"${KQC_CMD[@]}" "$HERE/dump_symbols.kq" -c "$KEEP/cache-dump" -d "$KEEP/bin" -l "$KEEP/lib" \
    -l "$KOLOQ_STD_LIB" --kqx dump_symbols.kqx --quiet >"$WORK/dump.log" 2>&1 || {
    echo "error: dump_symbols does not build:" >&2; tail -20 "$WORK/dump.log" >&2; exit 1; }
DUMP="$KEEP/bin/dump_symbols.kqx"

# program <name>: the source of the program the reference <name> is for.
program() {
    case "$1" in
        staement_basic) echo "$CORE/programs/statement_basic.kq" ;;
        module_error) echo "$CORE/programs/module_error/errors.kq" ;;
        *) echo "$CORE/programs/$1.kq" ;;
    esac
}

# options <name>: the options that program is checked with.
options() {
    case "$1" in
        unused_symbols) echo "--unused-symbols" ;;
        generic_extension_error_position|program_imports_own_name) echo "--lib-dir $KOLOQ_STD_LIB" ;;
    esac
}

# The jobs: one per reference of the suite, run side by side; each writes its output.
names=()
for ref in "$CORE"/references/*.ref "$FROZEN"/*.diag; do
    [ -f "$ref" ] || continue
    name="$(basename "$ref")"; name="${name%.*}"
    case " ${names[*]-} " in *" $name "*) continue ;; esac
    names+=("$name")
done
for name in ${CORE_ADD:-}; do
    case " ${names[*]-} " in *" $name "*) ;; *) names+=("$name") ;; esac
done
mkdir -p "$WORK/out" "$WORK/jobs"
for name in "${names[@]}"; do
    printf '"%s" --heap-size 512M "%s" --no-symbols --codes %s "%s" >"%s" 2>&1\n' \
        "$KQVM" "$DUMP" "$(options "$name")" "$(program "$name")" "$WORK/out/$name.diag" >"$WORK/jobs/$name.sh"
done
printf '%s\n' "${names[@]}" | xargs -P "$(kq_jobs)" -I{} sh "$WORK/jobs/{}.sh"
ok=0; ko=0; new=0
for name in "${names[@]}"; do
    src="$(program "$name")"
    if [ ! -f "$src" ]; then
        echo "MISSING program for $name: $src"
        ko=$((ko + 1))
    elif [ "${UPDATE:-0}" = 1 ]; then
        mkdir -p "$FROZEN"
        if ! cmp -s "$WORK/out/$name.diag" "$FROZEN/$name.diag"; then
            cp "$WORK/out/$name.diag" "$FROZEN/$name.diag"
            new=$((new + 1))
        fi
        ok=$((ok + 1))
    elif cmp -s "$WORK/out/$name.diag" "$FROZEN/$name.diag"; then
        ok=$((ok + 1))
    else
        echo "MISMATCH corediag $name"
        diff "$FROZEN/$name.diag" "$WORK/out/$name.diag" 2>&1 | head -8 | sed 's/^/   /'
        ko=$((ko + 1))
    fi
done
[ "${UPDATE:-0}" = 1 ] && echo "   references rewritten: $new"
echo "corediag ok=$ok ko=$ko"
[ "$ko" -eq 0 ]
