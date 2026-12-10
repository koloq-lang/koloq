#!/usr/bin/env bash
#########################################################################################
# The toolchain, end to end: every program of tests/vm/kqa/programs
# (NXA sources, the NXA guide, doc/asm/guide/) is assembled by the tree's kqa, linked by
# the tree's kql into an executable, and run on the tree's `kqvm`; its standard
# output, then its standard error (each whole: how the two interleave depends on the libc's
# buffers), must match the program's `.ref`, and its exit code the `.exit` beside it (0
# when there is none).
#
# A program may come with companions: `<name>.lib*.kqa` are assembled and linked with it
# as objects (in name order, the program's own last); `<name>.kqs.kqa` is assembled and
# linked into the library `<name>.kqs` (`kql --library`) that the program links against
# (`--libs`); `<name>.kqd.kqa` the same into the dynamic library `<name>.kqd` (`kql -D`),
# which the program loads when it runs (`kqvm -l`). A `<name>.link` holds the message the
# link must be refused with: the program is assembled, the link must fail and say it.
#
# `reasm` (the NXA guide, doc/asm/guide/; N4): every object the stage assembled is disassembled
# by the tree's kqdis and assembled again; the two objects must be the same bytes.
# `roundtrip` (LC7): the objects kqc makes of a sample of programs (asm/roundtrip/corpus.txt),
# listed by kqdis and assembled again by kqa, compared section by section.
# UPDATE=1 rewrites the `.ref` files from the output (review the diff).
# Requires KOLOQ_STD_LIB (a built standard library).
#########################################################################################

set -uo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"          # toolchain/tests/asm
REPO_ROOT="${KQ_REPO_ROOT:-$(cd "$HERE/../../.." && pwd)}"
TOOLCHAIN_DIR="$REPO_ROOT/toolchain"
CORPUS="${KQA_CORPUS:-$REPO_ROOT/tests/vm/kqa/programs}"

if [ -z "${KOLOQ_STD_LIB:-}" ]; then
    echo "Error: KOLOQ_STD_LIB is not set (activate the development environment first: build/devenv.sh, doc/BUILDING.md section 2)" >&2
    exit 1
fi

KQVM="${KOLOQ_C_VM:-$REPO_ROOT/vm/bin/kqvm}"
if [ ! -x "$KQVM" ]; then
    echo "error: the C VM is not built: $KQVM (make -C vm)" >&2
    exit 1
fi

WORK="$(mktemp -d)"
# The work directory as a native program prints it: under Windows its C:/ form (Git Bash's
# /tmp/... is another spelling of the same place).
WORK_NATIVE="$WORK"
case "$(uname -s)" in
    MINGW*|MSYS*|CYGWIN*) WORK_NATIVE="$(cygpath -m "$WORK")" ;;
esac
trap 'rm -rf "$WORK"' EXIT
mkdir -p "$WORK/lib" "$WORK/bin" "$WORK/out" "$WORK/re"

echo "== building kqtc.kqs + the tools =="
source "$TOOLCHAIN_DIR/tests/lib/common.sh"
{ kq_prepare_lib "$WORK/lib" && kq_prepare_tools "$WORK/lib" "$WORK/bin"; } >"$WORK/build.log" 2>&1 \
    || { cat "$WORK/build.log"; exit 1; }
ln -sf "$KQVM" "$WORK/bin/kqvm"
NXA="$WORK/bin/kqa"
NXL="$WORK/bin/kql"
DNX="$WORK/bin/kqdis"

echo "== the base libraries (std/base, actorlib) =="
# Every program links against them; the linker keeps the functions the program reaches.
for lib in base actorlib; do
    objs=()
    for src in "$REPO_ROOT/std/$lib"/*.kqa; do
        obj="$WORK/out/$lib.$(basename "$src" .kqa).kqo"
        "$NXA" -o "$obj" "$src" >"$WORK/out/$lib.asm.log" 2>&1 || { echo "  KO $lib: kqa failed on $(basename "$src")"; grep -A3 'error' "$WORK/out/$lib.asm.log" | head -12 | sed 's/^/      /'; exit 1; }
        objs+=("$obj")
    done
    "$NXL" --library "${objs[@]}" -o "$WORK/out/$lib.kqs" >"$WORK/out/$lib.link.log" 2>&1 || { echo "  KO $lib: kql --library failed"; sed 's/^/      /' "$WORK/out/$lib.link.log" | head -10; exit 1; }
done
BASE_LIBS=(-l "$WORK/out" --libs base --libs actorlib)
# the corpus's `.actor` descriptors: kqvm reads them from runtime/ next to the executable
if [ -d "$CORPUS/runtime" ]; then
    mkdir -p "$WORK/out/runtime"
    cp "$CORPUS"/runtime/*.actor "$WORK/out/runtime/"
fi

echo "== assemble, link, run on kqvm =="
ok=0; ko=0
cd "$CORPUS" || exit 1
for src in [0-9]*.kqa; do
    stem="${src%.kqa}"
    case "$stem" in *.lib*|*.kqs|*.kqd) continue ;; esac      # a companion, not a program
    objects=()
    failed=""
    libs=()
    runlibs=()
    if [ -f "$stem.kqd.kqa" ]; then
        if "$NXA" -o "$WORK/out/$stem.kqd.kqo" "$stem.kqd.kqa" >"$WORK/out/$stem.asm.log" 2>&1 \
           && "$NXL" -D "$WORK/out/$stem.kqd.kqo" -o "$WORK/out/$stem.kqd" >"$WORK/out/$stem.link.log" 2>&1; then
            libs=(-l "$WORK/out" --libs "$stem")
            runlibs=(-l "$WORK/out")
        else
            failed="the dynamic library $stem.kqd.kqa failed"
        fi
    fi
    if [ -f "$stem.kqs.kqa" ]; then
        if "$NXA" -o "$WORK/out/$stem.kqs.kqo" "$stem.kqs.kqa" >"$WORK/out/$stem.asm.log" 2>&1 \
           && "$NXL" --library "$WORK/out/$stem.kqs.kqo" -o "$WORK/out/$stem.kqs" >"$WORK/out/$stem.link.log" 2>&1; then
            libs=(-l "$WORK/out" --libs "$stem")
        else
            failed="the library $stem.kqs.kqa failed"
        fi
    fi
    for part in "$stem".lib*.kqa "$src"; do
        [ -n "$failed" ] && break
        [ -f "$part" ] || continue
        obj="$WORK/out/${part%.kqa}.kqo"
        if ! "$NXA" -o "$obj" "$part" >"$WORK/out/$stem.asm.log" 2>&1; then
            failed="kqa failed on $part"
            break
        fi
        objects+=("$obj")
    done
    refused=0
    if [ -z "$failed" ] && [ -f "$stem.link" ]; then
        # a link that must be refused, with the message of `<name>.link`
        refused=1
        if "$NXL" "${objects[@]}" ${libs[@]+"${libs[@]}"} "${BASE_LIBS[@]}" -o "$WORK/out/$stem.kqx" >"$WORK/out/$stem.link.log" 2>&1; then
            failed="kql linked it, expected a refusal"
        elif ! grep -qF "$(head -1 "$stem.link")" "$WORK/out/$stem.link.log"; then
            failed="kql refused it without the message of $stem.link"
        fi
    elif [ -z "$failed" ]; then
        # bash 3.2 (macOS): an empty array is "unbound" under set -u, hence the guarded expansion
        if ! "$NXL" "${objects[@]}" ${libs[@]+"${libs[@]}"} "${BASE_LIBS[@]}" -o "$WORK/out/$stem.kqx" >"$WORK/out/$stem.link.log" 2>&1; then
            failed="kql failed"
        fi
    fi
    if [ -z "$failed" ] && [ "$refused" = 0 ]; then
        "$KQVM" ${runlibs[@]+"${runlibs[@]}"} "$WORK/out/$stem.kqx" >"$WORK/out/$stem.raw" 2>"$WORK/out/$stem.err"
        code=$?
        cat "$WORK/out/$stem.err" >>"$WORK/out/$stem.raw"
        # a fault or a refusal names the executable: its name alone, not the run's temporary directory
        sed -E -e "s#\\([^()]*[/\\\\]$stem\\.kqx\\)#($stem.kqx)#g" -e "s#$WORK_NATIVE/out/$stem\\.kqx#$stem.kqx#g" -e "s#$WORK/out/$stem\\.kqx#$stem.kqx#g" \
            "$WORK/out/$stem.raw" >"$WORK/out/$stem.out"
        expected=0
        [ -f "$stem.exit" ] && expected="$(tr -d '[:space:]' <"$stem.exit")"
        if [ "${UPDATE:-0}" = 1 ]; then
            cp "$WORK/out/$stem.out" "$stem.ref"
        fi
        if [ "$code" != "$expected" ]; then
            failed="exit $code, expected $expected"
        elif [ ! -f "$stem.ref" ]; then
            failed="no $stem.ref"
        elif ! cmp -s "$WORK/out/$stem.out" "$stem.ref"; then
            failed="output differs from $stem.ref"
        fi
    fi
    if [ -z "$failed" ]; then
        ok=$((ok + 1))
    else
        ko=$((ko + 1))
        echo "  KO $stem: $failed"
        for log in "$WORK/out/$stem.asm.log" "$WORK/out/$stem.link.log" "$WORK/out/$stem.out"; do
            [ -s "$log" ] && sed 's/^/      /' "$log" | head -20
        done
        if [ -f "$stem.ref" ] && [ -f "$WORK/out/$stem.out" ]; then
            diff "$stem.ref" "$WORK/out/$stem.out" | head -10 | sed 's/^/      /'
        fi
    fi
done
echo "kqa programs: ok=$ok ko=$ko"

echo "== reasm: kqdis on every object, kqa again, the same bytes =="
rok=0; rko=0
for obj in "$WORK"/out/*.kqo; do
    [ -f "$obj" ] || continue
    stem="$(basename "$obj" .kqo)"
    if ! "$DNX" "$obj" -o "$WORK/out/$stem.kqa" >"$WORK/out/$stem.kqa.log" 2>&1; then
        rko=$((rko + 1)); echo "  KO $stem: kqdis failed"; sed 's/^/      /' "$WORK/out/$stem.kqa.log" | head -10; continue
    fi
    # kqa reads .kqa files only, and names the object after its output: the same stem, another directory
    cp "$WORK/out/$stem.kqa" "$WORK/re/$stem.kqa"
    if ! "$NXA" -o "$WORK/re/$stem.kqo" "$WORK/re/$stem.kqa" >"$WORK/out/$stem.re.log" 2>&1; then
        rko=$((rko + 1)); echo "  KO $stem: the listing does not assemble"; grep -A3 'error' "$WORK/out/$stem.re.log" | head -12 | sed 's/^/      /'; continue
    fi
    if cmp -s "$obj" "$WORK/re/$stem.kqo"; then
        rok=$((rok + 1))
    else
        rko=$((rko + 1)); echo "  KO $stem: the reassembled object differs ($(wc -c <"$obj") vs $(wc -c <"$WORK/re/$stem.kqo") bytes)"
    fi
done
echo "reasm: ok=$rok ko=$rko"

echo "== roundtrip: a sample of kqc's objects, kqdis then kqa, section by section =="
# LC7's criterion (asm/roundtrip/corpus.txt): text, data, bss, type table, symbols,
# relocations and the compatibility section the same; a difference fails the stage, naming the object, the section and
# its first differing byte.
RT="$WORK/rt"
mkdir -p "$RT"
COMPARE="$(kq_build_program "$HERE/roundtrip/roundtrip_compare.kq" "$WORK/lib" "$RT")" || { echo "  KO: roundtrip_compare does not build"; exit 1; }
grep -v '^#' "$HERE/roundtrip/corpus.txt" | grep -v '^$' >"$RT/list"
for lane in 0 1 2 3; do
    (
        awk -v k="$lane" '(NR - 1) % 4 == k' "$RT/list" | while read -r rel; do
            name="$(basename "$rel" .kq)"
            dir="$RT/$name"
            mkdir -p "$dir"
            if ! "$WORK/bin/kqc" "$REPO_ROOT/$rel" -c "$dir/cache" -d "$dir" --kqx "$name.kqx" -f >"$dir/kqc.log" 2>&1; then
                echo "KO $rel: kqc failed" >"$dir/result"; continue
            fi
            obj="$(find "$dir" -name "$name.kqo" 2>/dev/null | head -1)"
            if [ -z "$obj" ] || ! "$DNX" "$obj" -o "$dir/$name.kqa" >"$dir/kqdis.log" 2>&1; then
                echo "KO $rel: kqdis failed" >"$dir/result"; continue
            fi
            cp "$dir/$name.kqa" "$dir/$name.kqa"
            if ! "$NXA" -o "$dir/$name.re.kqo" "$dir/$name.kqa" >"$dir/kqa.log" 2>&1; then
                echo "KO $rel: kqa refuses the listing: $(grep -m1 'error' "$dir/kqa.log")" >"$dir/result"; continue
            fi
            r="$("$KQVM" --heap-size 1G "$COMPARE" "$obj" "$dir/$name.re.kqo" 2>&1)"
            if [ "$r" = SAME ]; then echo "OK" >"$dir/result"; else echo "KO $rel: $r" >"$dir/result"; fi
        done
    ) &
done
wait
tok=0; tko=0
while read -r rel; do
    res="$(cat "$RT/$(basename "$rel" .kq)/result" 2>/dev/null || echo "KO $rel: no result")"
    if [ "$res" = OK ]; then tok=$((tok + 1)); else tko=$((tko + 1)); echo "  $res"; fi
done <"$RT/list"
echo "roundtrip: $tok the same of $((tok + tko))"
[ "$ko" = 0 ] && [ "$rko" = 0 ] && [ "$tko" = 0 ]
