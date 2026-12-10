#!/usr/bin/env bash
# The programs of tests/lang/compiled/programs compiled by `kqc` (kqtc.codegen), linked with the
# runtime's libraries (base and actor, from std/base and actorlib) and
# the standard library, all built here from the tree, and run on kqvm; stdout compared
# with the program's .ref, the exit code with its .exit (0 without one). Every module of
# the standard library must build: one that stops is a failure.
#
# Requires KOLOQ_STD_LIB (a built standard library, for --std-dir). Builds kqtc.kqs and the
# tools from the tree (the installed kqc may predate it).
set -u

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"          # toolchain/tests/compiled
TOOLCHAIN_DIR="$(cd "$HERE/../.." && pwd)"                        # toolchain
REPO_ROOT="$(cd "$TOOLCHAIN_DIR/.." && pwd)"
if [ -z "${KOLOQ_STD_LIB:-}" ]; then
    echo "Error: KOLOQ_STD_LIB is not set (activate the development environment first: build/devenv.sh, doc/BUILDING.md section 2)" >&2
    exit 1
fi
CORPUS="${COMPILED_CORPUS:-$REPO_ROOT/tests/lang/compiled/programs}"
KQVM="${KOLOQ_C_VM:-$REPO_ROOT/vm/bin/kqvm}"
if [ ! -x "$KQVM" ]; then
    echo "Error: $KQVM is not built (make -C vm)" >&2
    exit 1
fi

WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
mkdir -p "$WORK/lib" "$WORK/bin" "$WORK/out" "$WORK/base"

echo "== building kqtc.kqs + the tools =="
source "$TOOLCHAIN_DIR/tests/lib/common.sh"
{ kq_prepare_lib "$WORK/lib" && kq_prepare_tools "$WORK/lib" "$WORK/bin"; } >"$WORK/build.log" 2>&1 \
    || { cat "$WORK/build.log"; exit 1; }
ln -sf "$KQVM" "$WORK/bin/kqvm"
KQC="$WORK/bin/kqc"
NXA="$WORK/bin/kqa"
NXL="$WORK/bin/kql"

echo "== the runtime's libraries: base and actor (std/base, actorlib) =="
for pair in base:base actorlib:actor; do
    dir="${pair%%:*}"
    lib="${pair##*:}"
    objs=()
    for src in "$REPO_ROOT/std/$dir"/*.kqa; do
        obj="$WORK/base/$lib.$(basename "$src" .kqa).kqo"
        "$NXA" -o "$obj" "$src" >"$WORK/base/$lib.asm.log" 2>&1 || { echo "  KO $lib: kqa failed on $(basename "$src")"; grep -A3 'error' "$WORK/base/$lib.asm.log" | head -12 | sed 's/^/      /'; exit 1; }
        objs+=("$obj")
    done
    "$NXL" --library "${objs[@]}" -o "$WORK/base/$lib.kqs" >"$WORK/base/$lib.link.log" 2>&1 || { echo "  KO $lib: kql --library failed"; sed 's/^/      /' "$WORK/base/$lib.link.log" | head -10; exit 1; }
done

echo "== the standard library (std, every module) =="
mkdir -p "$WORK/lib2"
lib_ko=0
# every module, in the build's order (build/stdlib_modules.sh), each against the ones before it
if ! MODULES="$("$REPO_ROOT/build/stdlib_modules.sh" "$REPO_ROOT/std")" || [ -z "$MODULES" ]; then
    echo "  KO stdlib_modules.sh found no module" >&2
    exit 1
fi
for module in $MODULES; do
    # the modules that use root/stdext without importing them take the implicit libraries (build/build_stdlib.sh's IMPLICIT_LIBS)
    implicit="--no-implicit-libs"
    case "$module" in os|convert|cli|path|fs) implicit="" ;; esac
    # shellcheck disable=SC2086
    if (cd "$REPO_ROOT/std" && "$KQC" "$module" $implicit -f -d "$WORK/lib2" -c "$WORK/lib2/cache_$module" -l "$WORK/lib2" -l "$WORK/base" --std-dir "$WORK/lib2" --kqs "$module.kqs") >"$WORK/lib2/$module.log" 2>&1 && [ -f "$WORK/lib2/$module.kqs" ]; then
        echo "  ok $module"
    else
        echo "  KO $module: kqc --kqs failed"
        grep -E 'error|not supported' "$WORK/lib2/$module.log" | head -4 | sed 's/^/      /'
        lib_ko=$((lib_ko + 1))
    fi
done

echo "== compile with kqc, run on kqvm =="
ok=0; ko=0
cd "$CORPUS" || exit 1
for src in *.kq; do
    stem="${src%.kq}"
    out="$WORK/out/$stem"
    mkdir -p "$out"
    if ! "$KQC" "$src" -f -d "$out" -c "$out/cache" -l "$WORK/lib2" -l "$WORK/base" --std-dir "$WORK/lib2" --kqx "$stem.kqx" >"$out/compile.log" 2>&1; then
        echo "  KO $stem: kqc failed"
        grep -E 'error|not supported' "$out/compile.log" | head -4 | sed 's/^/      /'
        ko=$((ko + 1))
        continue
    fi
    expected=0
    [ -f "$stem.exit" ] && expected="$(tr -d '[:space:]' <"$stem.exit")"
    "$KQVM" "$out/$stem.kqx" >"$out/stdout" 2>"$out/stderr"
    code=$?
    failed=""
    if [ "$code" != "$expected" ]; then
        failed="exit $code, expected $expected"
    elif [ -f "$stem.ref" ] && ! diff -q "$out/stdout" "$stem.ref" >/dev/null; then
        failed="stdout differs from $stem.ref"
    fi
    if [ -n "$failed" ]; then
        echo "  KO $stem: $failed"
        head -3 "$out/stderr" | sed 's/^/      /'
        diff "$out/stdout" "$stem.ref" 2>/dev/null | head -6 | sed 's/^/      /'
        ko=$((ko + 1))
    else
        ok=$((ok + 1))
    fi
done
echo "compiled programs: ok=$ok ko=$ko (standard library modules ko=$lib_ko)"
[ "$ko" -eq 0 ] && [ "$lib_ko" -eq 0 ]
