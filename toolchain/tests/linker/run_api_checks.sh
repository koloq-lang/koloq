#!/usr/bin/env bash
#########################################################################################
# The compatibility section (doc/format/compat.md) between libraries, end to end on the
# native tools: the linker and the VM's loader check it and nothing else.
#
# apis/zlog is compiled once against apis/v1/core; the program
# apis/app is then linked with that zlog.kqs and each version of core:
#   v2  adds declarations                  -> links and runs
#   v3  changes a field of a struct used   -> refused, the struct named
#   v4  changes a value of an enum used    -> refused, the enum named
#   v5  changes a function zlog does not use -> links and runs
#   v6  removes a function zlog uses       -> refused, the function named
#   v7  only moves the lines of its inline types -> links and runs
#   v8  changes a field of an inline struct -> refused, the typedef named
#   v9  adds a virtual method before another -> refused, the class named
#   v10 changes a default value            -> refused, the function named
#   v11 changes a constant                 -> refused, the constant named
#   v12 adds a method that is not virtual, an overload, a value at the end of an enum
#       -> links and runs: each member used is an entry of its own
#   v13 adds a field to a class used       -> refused, the class named (its shape)
# zlog linked as a .kqd without core is refused, naming the function: nothing would run
# in its place. A .kqd linked statically to apis/stale's basea, with a program that links
# a basea whose class the .kqd extends changed (a field, a virtual method in the middle or
# at the end, an interface's method first or last), is refused, the .kqd named; so is a
# static library compiled against another basea, by kql; and a library's class whose
# parent the basea on the path does not declare is named, with the library to rebuild.
# Each refusal is KQL-E004, naming the unit to rebuild, or, for a .kqd, the library both
# link in and its two versions. core.kqs still carries its API index (api_index_data) for
# the documentation tools.
# Then the same versions of core as core.kqd, under apis/dapp linked once against
# v1: the VM's loader checks the program's compatibility section against each library it
# loads, runs v2, v5 and v7, and refuses v3, v4, v6 and v8.
# What each step prints (paths masked) must match api_checks.expected.
#
# Usage: run_api_checks.sh <lib dir> <bin dir>   (kq_prepare_lib, kq_prepare_tools)
#        UPDATE=1 rewrites api_checks.expected (review the diff)
#########################################################################################
set -uo pipefail
LIB="${1:?usage: run_api_checks.sh <lib dir> <bin dir>}"
BIN="${2:?usage: run_api_checks.sh <lib dir> <bin dir>}"
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"          # toolchain/tests/linker
REPO="$(cd "$HERE/../../.." && pwd)"
SRC="$HERE/apis"
EXPECTED="$HERE/api_checks.expected"
WORK="$(mktemp -d "${TMPDIR:-/tmp}/nxifaces.XXXXXX")"
trap 'rm -rf "$WORK"' EXIT
KQVM="${KOLOQ_C_VM:-$REPO/vm/bin/kqvm}"
# The tools' launchers run on the kqvm beside them, else on PATH: the C VM first.
export PATH="$(dirname "$KQVM"):$PATH"
export KOLOQ_STD_LIB="$LIB"
source "$REPO/toolchain/tests/lib/common.sh"
DUMP="$(kq_build_program "$HERE/api_dump.kq" "$LIB" "$WORK")" || { echo "cannot build api_dump"; exit 1; }

# core <version>: core.kqs of that version, in $WORK/lib (zlog.kqs beside it).
core() {
    rm -rf "$WORK/lib/core.kqs" "$WORK/core_cache"
    (cd "$SRC/$1" && "$BIN/kqc" -f -d "$WORK/lib" -c "$WORK/core_cache" --kqs core core) >"$WORK/core.log" 2>&1 \
        || { echo "core $1 does not build"; cat "$WORK/core.log"; return 1; }
}

out="$WORK/actual"
{
    core v1 || exit 1
    (cd "$SRC" && "$BIN/kqc" -f -d "$WORK/lib" -c "$WORK/zlog_cache" -l "$WORK/lib" --kqs zlog zlog) >"$WORK/zlog.log" 2>&1 \
        || { echo "zlog does not build"; cat "$WORK/zlog.log"; exit 1; }
    for v in v2 v3 v4 v5 v6 v7 v8 v9 v10 v11 v12 v13; do
        echo "== $v"
        core "$v" || continue
        rm -rf "$WORK/app"
        if "$BIN/kqc" -f -d "$WORK/app" -c "$WORK/app/c" -l "$WORK/lib" --kqx app "$SRC/app/app.kq" >"$WORK/app.log" 2>&1; then
            "$KQVM" -l "$WORK/lib" "$WORK/app/app.kqx" 2>&1
        else
            grep '^error' "$WORK/app.log" | sed -e "s#$WORK#<work>#g"
        fi
    done
    echo "== an interface's method changes (v2), an actor interface's (v3)"
    rm -rf "$WORK/ilib" "$WORK/icache"
    (cd "$SRC/iface/v1" && "$BIN/kqc" -f -d "$WORK/ilib" -c "$WORK/icache/core1" --kqs core core) >"$WORK/icore.log" 2>&1 \
        || { echo "the interface's core v1 does not build"; cat "$WORK/icore.log"; }
    (cd "$SRC/iface" && "$BIN/kqc" -f -d "$WORK/ilib" -c "$WORK/icache/ilog" -l "$WORK/ilib" --kqs ilog ilog) >"$WORK/ilog.log" 2>&1 \
        || { echo "ilog does not build"; cat "$WORK/ilog.log"; }
    for v in v1 v2 v3; do
        echo "== interface $v"
        rm -rf "$WORK/ilib/core.kqs" "$WORK/icache/core"
        (cd "$SRC/iface/$v" && "$BIN/kqc" -f -d "$WORK/ilib" -c "$WORK/icache/core" --kqs core core) >"$WORK/icore.log" 2>&1 \
            || { echo "the interface's core $v does not build"; cat "$WORK/icore.log"; continue; }
        rm -rf "$WORK/iapp"
        if "$BIN/kqc" -f -d "$WORK/iapp" -c "$WORK/iapp/c" -l "$WORK/ilib" --kqx iapp "$SRC/iface/iapp/iapp.kq" >"$WORK/iapp.log" 2>&1; then
            "$KQVM" -l "$WORK/ilib" "$WORK/iapp/iapp.kqx" 2>&1
        else
            grep '^error' "$WORK/iapp.log" | sed -e "s#$WORK#<work>#g"
        fi
    done
    # A .kqd linked statically to basea, then a basea that changed what the .kqd's class
    # extends: the program that links the new basea and loads that .kqd is refused, the
    # .kqd named, to be rebuilt -- by kqc, and by kql for a static library as well.
    stale="$SRC/stale"
    rm -rf "$WORK/st"
    (cd "$stale/a0" && "$BIN/kqc" -f -d "$WORK/st/lib" -c "$WORK/st/c_a" -l "$WORK/st/lib" --kqs basea basea) >"$WORK/st.log" 2>&1 \
        && (cd "$stale" && "$BIN/kqc" -f -d "$WORK/st/lib" -c "$WORK/st/c_b" -l "$WORK/st/lib" --link-static basea --kqd extb extb) >>"$WORK/st.log" 2>&1 \
        && (cd "$stale" && "$BIN/kqc" -f -d "$WORK/st/s" -c "$WORK/st/c_bs" -l "$WORK/st/lib" --kqs extb extb) >>"$WORK/st.log" 2>&1 \
        && (cd "$stale/prog" && "$BIN/kqc" -f -d "$WORK/st/lib" -c "$WORK/st/c_p" -l "$WORK/st/lib" --link-static basea --link-dynamic extb --kqx prog prog.kq) >>"$WORK/st.log" 2>&1 \
        || { echo "the stale-library scenario does not build"; cat "$WORK/st.log"; }
    echo "== stale .kqd, before"
    "$KQVM" -l "$WORK/st/lib" "$WORK/st/lib/prog.kqx" 2>&1
    for v in field vmid vend ihead iend; do
        echo "== stale .kqd, basea $v"
        mkdir -p "$WORK/st/$v"
        cp "$WORK/st/lib/extb.kqd" "$WORK/st/$v/"
        (cd "$stale/$v" && "$BIN/kqc" -f -d "$WORK/st/$v" -c "$WORK/st/$v/c_a" -l "$WORK/st/$v" --kqs basea basea) >"$WORK/st.log" 2>&1 \
            || { echo "basea $v does not build"; cat "$WORK/st.log"; continue; }
        (cd "$stale/prog" && "$BIN/kqc" -f -d "$WORK/st/$v" -c "$WORK/st/$v/c_p" -l "$WORK/st/$v" --link-static basea --link-dynamic extb --kqx prog prog.kq 2>&1) | grep '^error'
        [ -f "$WORK/st/$v/prog.kqx" ] && "$KQVM" -l "$WORK/st/$v" "$WORK/st/$v/prog.kqx" 2>&1 | sed -e "s#$WORK#<work>#g"
    done
    echo "== stale static library, by kql"
    mkdir -p "$WORK/st/vmid/s"
    cp "$WORK/st/s/extb.kqs" "$WORK/st/vmid/s/"
    "$BIN/kql" "$WORK/st/lib/prog/prog.kqo" -l "$WORK/st/vmid/s" -l "$WORK/st/vmid" -l "$LIB" --libs basea --libs extb --libs base \
        --libs actor --libs root --libs stdext --libs io -o "$WORK/st/vmid/p.kqx" 2>&1 | grep 'Error:' | sed -e "s#$WORK#<work>#g"
    echo "== a library's parent its basea does not declare"
    mkdir -p "$WORK/st/other"
    cp "$WORK/st/s/extb.kqs" "$WORK/st/other/"
    (cd "$stale/other" && "$BIN/kqc" -f -d "$WORK/st/other" -c "$WORK/st/other/c_a" -l "$WORK/st/other" --kqs basea basea) >"$WORK/st.log" 2>&1 \
        || { echo "the other basea does not build"; cat "$WORK/st.log"; }
    (cd "$stale/q" && "$BIN/kqc" -f -d "$WORK/st/other" -c "$WORK/st/other/c_q" -l "$WORK/st/other" --kqx q q.kq 2>&1) | grep 'KQC-E203' | sed -e 's#^.*error#error#'
    echo "== the comments of a generic travel with debug information, not without it or when stripped"
    grep -c 'a comment that stays home' "$WORK/lib/core.kqs"
    for flag in --disable-debug --strip-generic-comments; do
        rm -rf "$WORK/stripped"
        (cd "$SRC/v1" && "$BIN/kqc" -f -d "$WORK/stripped" -c "$WORK/stripped/c" --kqs core core $flag) >"$WORK/core.log" 2>&1 \
            || { echo "core v1 $flag does not build"; cat "$WORK/core.log"; }
        grep -c 'a comment that stays home' "$WORK/stripped/core.kqs"
    done
    echo "== a .kqd without the library it calls"
    "$BIN/kql" "$WORK/lib/zlog/_zlog.kqo" -D -o "$WORK/zlog_alone.kqd" 2>&1 | sed -e "s#$WORK#<work>#g"
    echo "== what a library cannot be (spec 12.1, 12.2)"
    mkdir -p "$WORK/refused"
    for m in main_in_a_module generic_names_private helper_names_private; do
        (cd "$SRC/refused" && "$BIN/kqc" -f -d "$WORK/refused" -c "$WORK/refused/c" --kqs "$m" "$m" 2>&1) | grep 'error\[' | sed -e 's#^.*error#error#'
    done
    # A generic of another library that the exported generic calls, its name a word of the
    # text: it is not a function of the unit, and its lines are not the unit's lines.
    echo "== a generic of another library, named in an exported generic"
    (cd "$SRC/named" && "$BIN/kqc" -f -d "$WORK/named" -c "$WORK/named/c_pick" --kqs pick pick 2>&1 \
        && "$BIN/kqc" -f -d "$WORK/named" -c "$WORK/named/c_user" -l "$WORK/named" --kqs user user 2>&1) \
        | grep -E 'error\[|^Compilation' | sed -e 's#^.*error#error#'
    echo "== core.kqs"
    core v1 || exit 1
    "$KQVM" --heap-size 512M "$DUMP" "$WORK/lib/core.kqs" --index 2>&1
    echo "== app.kqx"
    rm -rf "$WORK/app"
    "$BIN/kqc" -f -d "$WORK/app" -c "$WORK/app/c" -l "$WORK/lib" --kqx app "$SRC/app/app.kq" >"$WORK/app.log" 2>&1 \
        && "$KQVM" --heap-size 512M "$DUMP" "$WORK/app/app.kqx" zlog.kqs 2>&1
    # core <version> as core.kqd, in $WORK/dlib.
    dcore() {
        rm -rf "$WORK/dlib/core.kqd" "$WORK/dcore_cache"
        (cd "$SRC/$1" && "$BIN/kqc" -f -d "$WORK/dlib" -c "$WORK/dcore_cache" --kqd core core) >"$WORK/core.log" 2>&1 \
            || { echo "core $1 does not build as a .kqd"; cat "$WORK/core.log"; return 1; }
    }
    dcore v1 || exit 1
    "$BIN/kqc" -f -d "$WORK/dapp" -c "$WORK/dapp/c" -l "$WORK/dlib" --link-dynamic core --kqx dapp "$SRC/dapp/dapp.kq" >"$WORK/dapp.log" 2>&1 \
        || { echo "dapp does not build"; cat "$WORK/dapp.log"; exit 1; }
    for v in v1 v2 v3 v4 v5 v6 v7 v8; do
        echo "== dynamic $v"
        dcore "$v" || continue
        # The refused dl_open stops the program: its fault line names a text offset.
        "$KQVM" -l "$WORK/dlib" "$WORK/dapp/dapp.kqx" 2>&1 | grep -v '^kqvm: fault at opcode'
    done
    # kql links the program's object against a core.kqd that no longer offers core.make: the
    # dynamic library's section refuses the link, as a unit's does.
    echo "== kql against a dynamic library (v6)"
    dcore v1 || exit 1
    mkdir -p "$WORK/dapp2/src" && cp "$SRC/dapp/dapp.kq" "$WORK/dapp2/src/"
    "$BIN/kqc" -f -d "$WORK/dapp2" -c "$WORK/dapp2/c" -l "$WORK/dlib" --link-dynamic core --kqx dapp "$WORK/dapp2/src" >"$WORK/dapp2.log" 2>&1 \
        || { echo "dapp does not build"; cat "$WORK/dapp2.log"; exit 1; }
    dapp_obj=$(find "$WORK/dapp2" -name '*.kqo' | head -n 1)
    dcore v6 || exit 1
    "$BIN/kql" "$dapp_obj" -o "$WORK/dapp/relinked.kqx" -l "$WORK/dlib" -l "$LIB" --libs core 2>&1 \
        | grep -o 'KQL-E004.*' | head -n 1
} >"$out" 2>&1

if [ "${UPDATE:-0}" = "1" ]; then
    cp "$out" "$EXPECTED"
    echo "== API checks: rewrote $EXPECTED"
    exit 0
fi
if diff -u "$EXPECTED" "$out"; then
    echo "== API checks: 13 links, 8 stale libraries refused or named, the program's metadata 8 dynamic loads and a link against a dynamic library as expected =="
    exit 0
fi
echo "== API checks: DIFFERENT (see above) =="
exit 1
