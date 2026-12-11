#!/usr/bin/env bash
#########################################################################################
# tests/lang/code on the native toolchain: kqc and kqdis against the frozen references.
#
# The bytecode the compiler generates, frozen as disassembly: each case of
# tests/lang/code and tests/lang/core (the CASES below) compiled by the native kqc
# (no implicit libraries, -O 0, with debug information), disassembled by the native kqdis
# with its source lines (-s; and -m for a library, or a program that imports one), and
# compared with tests/lang/code/references/<case>.ref byte for byte. The references are
# bytes: regenerated only on purpose, by a commit that says so.
#
#   P <case> <dir> <program>            a program: its .kqo
#   L <case> <dir> <module>             a module built as a .kqs
#   D <case> <dir> <module>             a module built as a .kqd
#   I <case> <dir> <program> <module>...  a program importing modules built as .kqs
#   J <case> <dir> <program> <module>...  the same with the modules built as .kqd
#   B <case> <dir> <program|-> <module>...  build only, no reference
#
# The native kqc always links: a program that needs what --no-implicit-libs leaves out
# fails at the link, after writing its object, which is what is compared.
#
# Usage: run_code_references.sh <bin dir>    (kqc and kqdis, as kq_prepare_tools makes them)
#        UPDATE=1 rewrites the references from the native output (review the diff)
#########################################################################################
set -uo pipefail
BIN="${1:?usage: run_code_references.sh <bin dir>}"
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"          # toolchain/tests/code
REPO="$(cd "$HERE/../../.." && pwd)"
CODE="$REPO/tests/lang/code"
CORE="$REPO/tests/lang/core/programs"
# The tools' launchers run their program on the kqvm beside them, else on PATH: the
# C VM first (PATH may name another kqvm before it; Windows: common.sh).
export PATH="$REPO/vm/bin:$PATH"
WORK="$(mktemp -d "${TMPDIR:-/tmp}/nxcoderef.XXXXXX")"
trap 'rm -rf "$WORK"' EXIT

CASES="
P 01_kqc_expressions code expressions
P 02_kqc_mixed_types code mixed_types
P 03_kqc_iterator code iterator
P 04_kqc_others code others
P 05_kqc_is_isfrom code is_isfrom
P 06_kqc_external code external
P 07_kqc_native code native
L 08_kq_test_module code test_module
I 09_kq_test_import code test_import test_module
I 10_kq_test_sub_import code test_sub_import test_module
I 11_kq_test_multi_imports code test_multi_imports test_module common
I 12_kq_test_module_chain code test_module_chain common middle
D 13_kq_test_kqd_module code test_module
J 14_kq_test_kqd_import code test_import test_module
B 15_kq_sibling_selfbuild_import code sibling_import sibling_selfbuild
B 16_kq_extension_private_helper code ext_priv_consumer ext_priv_helper
B 17_kq_umbrella_cross_family_imports code - shadow umbrella_families
P 18_kqc_const_join code const_join
P 19_kqc_dead_jumps code dead_jumps
P 24_kqc_variant_read_in_place code variant_read_in_place
L 20_kq_interface_module code itf_lib
I 21_kq_interface_import code itf_user itf_lib
J 22_kq_interface_kqd_import code itf_user itf_lib
I 23_kq_iterators_of_two_units code iter_two_units itermod
P 01_kq_basic_expressions core basic_expressions
P 02_kq_enum core enum
P 03_kq_struct core struct
P 04_kq_tuple core tuple
P 05_kq_variant core variant
P 06_kq_pointer core pointer
P 07_kq_statement_basic core statement_basic
P 08_kq_statement_if_while core statement_if_while
P 09_kq_statement_match core statement_match
P 10_kq_statement_for core statement_for
P 11_kq_function_type core function_type
P 12_kq_basic_class core basic_class
P 13_kq_class_inheritance core class_inheritance
P 14_kq_class_operator core class_operator
P 15_kq_class_super core class_super
P 16_kq_class_modifiers core class_modifiers
P 17_kq_struct_generic core struct_generic
P 18_kq_class_generic core class_generic
P 19_kq_extensions core extensions
P 20_kq_function_generic core function_generic
P 21_kq_lambda_function core lambda_function
P 22_kq_formatted_string core formatted_string
P 23_kq_basic_exceptions core basic_exceptions
P 24_kq_actor_basic core actor_basic
P 25_kq_actor_inheritance core actor_inheritance
P 26_kq_actor_spawn core actor_spawn
P 27_kq_actor_sequencing core actor_sequencing
P 28_kq_actor_future core actor_future
P 29_kq_actor_move core actor_move
P clone_codegen core clone_codegen
P 30_kq_actor_timers core actor_timers
P 31_kq_actor_builtins core actor_builtins
P 32_kq_actor_supervision core actor_supervision
P 33_kq_actor_interface_forms core actor_interface_forms
"

# Cases the native kqc does not build yet, each with the compiler limitation that says
# why: reported, not failed; their references are kept unchanged meanwhile. Once
# the limitation is lifted, take the case out of here.
PENDING="
"

# Cases left out, and why: a `.kqd` links base into itself (its maps' helpers,
# `__koloq_map_create`), so its listing would follow base's code rather than the module's.
LEFT_OUT="
13_kq_test_kqd_module base_linked_in
14_kq_test_kqd_import base_linked_in
"

FLAGS=(--no-implicit-libs -O 0 -f)
REFS="$CODE/references"

# build_module <work> <module> <kqs|kqd>: the module from <work>/src into <work>/src
# (the debug information names its sources relative to there, where kqdis reads them).
build_module() {
    (cd "$1/src" && "$BIN/kqc" "$2" "${FLAGS[@]}" -c "$1/cache/$2" -d "$1/src" -l "$1/src" \
        "--$3" "$2.$3" >>"$1/build.log" 2>&1)
    [ -f "$1/src/$2.$3" ]
}

# build_program <work> <program>: its object, copied beside its source; the link may fail.
build_program() {
    (cd "$1/src" && "$BIN/kqc" "$2.kq" "${FLAGS[@]}" -c "$1/cache/$2" -d "$1/out" -l "$1/src" \
        --kqx "$2.kqx" >>"$1/build.log" 2>&1)
    local kqo
    kqo="$(find "$1/out" -name "$2.kqo" 2>/dev/null | head -1)"
    [ -n "$kqo" ] && cp "$kqo" "$1/src/$2.kqo"
}

same=0 fail=0 built=0 pending=0 skipped=0 total=0
while read -r kind case dir prog modules; do
    [ -n "${kind:-}" ] || continue
    total=$((total + 1))
    why="$(echo "$LEFT_OUT" | awk -v c="$case" '$1 == c { print $2 }')"
    if [ -n "$why" ]; then
        skipped=$((skipped + 1))
        echo "  left out $case: $why"
        continue
    fi
    src="$CODE/programs"
    [ "$dir" = core ] && src="$CORE"
    w="$WORK/$case"
    mkdir -p "$w/src"
    if [ "$prog" != - ] && [ -f "$src/$prog.kq" ]; then cp "$src/$prog.kq" "$w/src/"; fi
    for m in $modules $([ "$kind" = L ] || [ "$kind" = D ] && echo "$prog"); do
        [ -d "$src/$m" ] && cp -R "$src/$m" "$w/src/"
    done
    artefact="" dnxargs=(--source) ok=1
    case "$kind" in
        P) build_program "$w" "$prog" && artefact="$w/src/$prog.kqo" || ok=0 ;;
        L) build_module "$w" "$prog" kqs && artefact="$w/src/$prog.kqs" || ok=0; dnxargs=(--source) ;;
        D) build_module "$w" "$prog" kqd && artefact="$w/src/$prog.kqd" || ok=0; dnxargs=(--source) ;;
        I|J|B)
            ext=kqs; [ "$kind" = J ] && ext=kqd
            for m in $modules; do build_module "$w" "$m" "$ext" || ok=0; done
            if [ "$prog" != - ] && [ "$ok" = 1 ]; then
                build_program "$w" "$prog" && artefact="$w/src/$prog.kqo" || ok=0
            fi
            dnxargs=(--source) ;;
    esac
    issue="$(echo "$PENDING" | awk -v c="$case" '$1 == c { print $2 }')"
    if [ "$ok" != 1 ] && [ -n "$issue" ]; then
        pending=$((pending + 1))
        echo "  pending $case: compiler $issue"
        continue
    fi
    if [ "$ok" != 1 ]; then
        fail=$((fail + 1))
        echo "  BUILD FAILED $case: $(grep -m1 -E 'error' "$w/build.log" | cut -c1-160)"
        continue
    fi
    if [ "$kind" = B ]; then
        built=$((built + 1))
        continue
    fi
    "$BIN/kqdis" "$artefact" "${dnxargs[@]}" -o "$w/out.kqa" >/dev/null 2>&1
    # the toolchain's version a symbol of the standard library is bound to (`.extern f from io std
    # 1.0.0-beta.6 = ...`) is masked: a reference stays true from one version to the next
    [ -f "$w/out.kqa" ] && perl -pi -e 's/^(\.extern .* from \S+ std )\S+( = )/$1<version>$2/' "$w/out.kqa"
    ref="$REFS/$case.ref"
    if [ "${UPDATE:-0}" = 1 ] && [ -f "$w/out.kqa" ]; then
        cp "$w/out.kqa" "$ref"
    fi
    if [ -f "$w/out.kqa" ] && cmp -s "$w/out.kqa" "$ref"; then
        same=$((same + 1))
    else
        fail=$((fail + 1))
        echo "  DIFFERS $case ($( { diff "$w/out.kqa" "$ref" 2>&1 || true; } | grep -c '^[<>]') line(s))"
    fi
done <<<"$CASES"
echo "== tests/lang/code on the native kqc and kqdis: $same identical, $built built (no reference), $pending pending, $skipped left out, $fail different or failed, of $total cases =="
[ "$fail" -eq 0 ]
