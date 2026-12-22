#!/usr/bin/env bash
# Copyright (c) 2026 Koloq contributors
# SPDX-License-Identifier: MIT OR Apache-2.0
#########################################################################################
# The tutorial (doc/lang/tutorial) is true: what its pages show is what the toolchain does.
#
# 1. Each state of the shop, shop/<NN>/ (a package: the shop at the end of step NN), is
#    copied to a work directory, built, tested (koloq test) and run (koloq run, with the
#    arguments of run.args and the input of run.stdin when it has them): its output must be
#    shop/<NN>/run.out, when it has one (UPDATE=1 writes it). The library shop/receipts is
#    tested, and step 12's publication is played: receipts released in git, shop packed,
#    installed by kqapp, its command run.
#    Step 14's own project, tally/, is built, tested and run the same way.
# 2. Each block of a page that quotes a file of a state (```koloq from=shop/04/src/main.kq#till,
#    ```text from=shop/04/run.out) is that file, or that region of it (blocks.sh).
# 3. The ```koloq blocks of a page that do not quote a file (nor say `koloq no-check`) are given to
#    one koloq-repl session per page, as the guide's examples are (check_skills.kq): a page passes
#    when no entry fails.
#
# Usage: run_tutorial_checks.sh <lib dir> <bin dir> [<step>...]
#        a step is its number (04): its page and its state; none: every page and state.
#########################################################################################
set -uo pipefail
LIB="${1:?usage: run_tutorial_checks.sh <lib dir> <bin dir> [<step>...]}"
BIN="${2:?usage: run_tutorial_checks.sh <lib dir> <bin dir> [<step>...]}"
shift 2
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"          # toolchain/tests/tutorial
TUTORIAL="$(cd "$HERE/../../../doc/lang/tutorial" && pwd)"
CHECKER="$HERE/../skills/check_skills.kq"
WORK="$(cd "$(mktemp -d "${TMPDIR:-/tmp}/nxtutorial.XXXXXX")" && pwd -P)"
trap 'rm -rf "$WORK"' EXIT

# run_installed <command path without extension> <args...>: a command kqapp installed. Under
# Windows it is <command>.exe, the launcher beside its <command>.launch.
run_installed() {
    local cmd="$1"; shift
    case "$(uname -s)" in
        MINGW*|MSYS*|CYGWIN*) "$cmd.exe" "$@" ;;
        *) "$cmd" "$@" ;;
    esac
}
export KOLOQ_STD_LIB="$LIB"
export PATH="$BIN:$PATH"
# koloq's own state (its store, its caches) for this run only
export KOLOQ_HOME="$WORK/home"

pages=(); states=()
if [ $# -gt 0 ]; then
    for step in "$@"; do
        for p in "$TUTORIAL/$step"-*.md; do [ -f "$p" ] && pages+=("$p"); done
        [ -d "$TUTORIAL/shop/$step" ] && states+=("$step")
    done
else
    for p in "$TUTORIAL"/[0-9][0-9]-*.md; do pages+=("$p"); done
    for d in "$TUTORIAL"/shop/[0-9][0-9]; do states+=("$(basename "$d")"); done
fi
failed=0

# copy <name>: shop/<name> into the work directory, without what a build left there.
copy() {
    mkdir -p "$WORK/state/$1"
    (cd "$TUTORIAL/shop/$1" && tar --exclude ./target --exclude ./.koloq -cf - .) | (cd "$WORK/state/$1" && tar -xf -)
}

# 1. the states. The library of step 12, shop/receipts, sits beside them, where their path
# dependency finds it.
copy receipts
if ! (cd "$WORK/state/receipts" && koloq test >"$WORK/receipts.test" 2>&1); then
    echo "FAILED shop/receipts: koloq test"; tail -15 "$WORK/receipts.test" | sed 's/^/    /'; failed=$((failed + 1))
fi
for n in ${states[@]+"${states[@]}"}; do
    copy "$n"
    dir="$WORK/state/$n"
    if ! (cd "$dir" && koloq build >"$WORK/$n.build" 2>&1); then
        echo "FAILED shop/$n: koloq build"; tail -15 "$WORK/$n.build" | sed 's/^/    /'; failed=$((failed + 1)); continue
    fi
    if [ -d "$dir/tests" ] && ! (cd "$dir" && koloq test --timeout 120 >"$WORK/$n.test" 2>&1); then
        echo "FAILED shop/$n: koloq test"; tail -15 "$WORK/$n.test" | sed 's/^/    /'; failed=$((failed + 1))
    fi
    # the run the page shows: its arguments in run.args (one a line), its input in run.stdin
    if [ -f "$dir/run.out" ]; then
        args=()
        if [ -f "$dir/run.args" ]; then
            while IFS= read -r a || [ -n "$a" ]; do args+=("$a"); done <"$dir/run.args"
        fi
        stdin=/dev/null
        [ -f "$dir/run.stdin" ] && stdin="$dir/run.stdin"
        if ! (cd "$dir" && koloq run -- ${args[@]+"${args[@]}"} <"$stdin" >"$WORK/$n.out" 2>"$WORK/$n.err"); then
            echo "FAILED shop/$n: koloq run"; tail -15 "$WORK/$n.err" | sed 's/^/    /'; failed=$((failed + 1))
        elif [ "${UPDATE:-0}" = 1 ]; then
            cmp -s "$WORK/$n.out" "$TUTORIAL/shop/$n/run.out" || { cp "$WORK/$n.out" "$TUTORIAL/shop/$n/run.out"; echo "updated shop/$n/run.out"; }
        elif ! diff -u "$dir/run.out" "$WORK/$n.out" >"$WORK/$n.diff"; then
            echo "FAILED shop/$n: koloq run differs from run.out"; head -20 "$WORK/$n.diff" | sed 's/^/    /'; failed=$((failed + 1))
        fi
    fi
done

# 1b. step 12's way to share: receipts released in git, shop depending on its tag, packed,
# installed by kqapp, its command run.
if [ -d "$WORK/state/12" ]; then
    pub="$WORK/publish"
    mkdir -p "$pub"
    (cd "$TUTORIAL/shop/receipts" && tar --exclude ./target --exclude ./.koloq -cf - .) | (mkdir -p "$pub/receipts" && cd "$pub/receipts" && tar -xf -)
    (cd "$TUTORIAL/shop/12" && tar --exclude ./target --exclude ./.koloq -cf - .) | (mkdir -p "$pub/shop" && cd "$pub/shop" && tar -xf -)
    # A git identity of the test: the commit and the tag koloq release makes need one, and a
    # container's git guesses none.
    if ! (export GIT_AUTHOR_NAME=tutorial GIT_AUTHOR_EMAIL=tutorial@localhost \
                 GIT_COMMITTER_NAME=tutorial GIT_COMMITTER_EMAIL=tutorial@localhost \
            && cd "$pub/receipts" && git init -q -b main && git add . \
            && git commit -q -m "receipts 0.1.0" \
            && koloq release 0.1.0 \
            && cd "$pub/shop" && koloq remove receipts \
            && koloq add receipts --git "file://$pub/receipts" --tag v0.1.0 \
            && koloq pack \
            && kqapp install --root "$pub/apps" "$pub/shop/target/pack/shop-0.1.0.kqp" \
            && run_installed "$pub/apps/bin/shop" list >"$pub/list.out") >"$WORK/publish.log" 2>&1; then
        echo "FAILED step 12: release, pack, install"; tail -15 "$WORK/publish.log" | sed 's/^/    /'; failed=$((failed + 1))
    elif ! grep -q '^lamp Desk lamp at 45.00$' "$pub/list.out"; then
        echo "FAILED step 12: the installed shop does not list its catalog"; head -5 "$pub/list.out" | sed 's/^/    /'; failed=$((failed + 1))
    fi
fi

# 1c. step 14's own project, tally/: built, tested, and its run is tally/run.out.
if [ $# -eq 0 ] || [[ " $* " == *" 14 "* ]]; then
    mkdir -p "$WORK/tally"
    (cd "$TUTORIAL/tally" && tar --exclude ./target --exclude ./.koloq -cf - .) | (cd "$WORK/tally" && tar -xf -)
    if ! (cd "$WORK/tally" && koloq build >"$WORK/tally.build" 2>&1 && koloq test --timeout 120 >"$WORK/tally.test" 2>&1); then
        echo "FAILED tally: koloq build or test"; tail -15 "$WORK/tally.build" "$WORK/tally.test" 2>/dev/null | sed 's/^/    /'; failed=$((failed + 1))
    elif ! (cd "$WORK/tally" && koloq run >"$WORK/tally.out" 2>"$WORK/tally.err"); then
        echo "FAILED tally: koloq run"; tail -15 "$WORK/tally.err" | sed 's/^/    /'; failed=$((failed + 1))
    elif [ "${UPDATE:-0}" = 1 ]; then
        cmp -s "$WORK/tally.out" "$TUTORIAL/tally/run.out" || { cp "$WORK/tally.out" "$TUTORIAL/tally/run.out"; echo "updated tally/run.out"; }
    elif ! diff -u "$TUTORIAL/tally/run.out" "$WORK/tally.out" >"$WORK/tally.diff"; then
        echo "FAILED tally: koloq run differs from run.out"; head -20 "$WORK/tally.diff" | sed 's/^/    /'; failed=$((failed + 1))
    fi
fi

# 2. the blocks that quote a file
if [ ${#pages[@]} -gt 0 ] && ! bash "$HERE/blocks.sh" "$TUTORIAL" "${pages[@]}"; then
    failed=$((failed + 1))
fi

# 3. the blocks played in koloq-repl
repl=0
if [ ${#pages[@]} -gt 0 ]; then
    if ! kqc "$CHECKER" -s "$WORK/build" -f -d "$WORK" -l "$LIB" --kqx check_skills.kqx --heap-size 256M --quiet >"$WORK/checker.log" 2>&1; then
        echo "FAILED to build check_skills.kq"; cat "$WORK/checker.log"; exit 1
    fi
    mkdir -p "$WORK/repl"
    for p in "${pages[@]}"; do
        n="$(basename "$p" .md)"
        kqvm "$WORK/check_skills.kqx" /nonexistent "$BIN/koloq-repl" "$WORK/repl" "$p" >"$WORK/$n.repl.log" 2>&1
        out="$WORK/repl/$n.txt"
        [ -f "$out" ] || continue
        repl=$((repl + 1))
        if grep -q '^! ' "$out"; then
            echo "FAILED $n: $(grep -c '^! ' "$out") failing koloq-repl line(s)"
            grep -B6 '^! ' "$out" | head -24 | sed 's/^/    /'
            failed=$((failed + 1))
        fi
    done
fi

echo "tutorial: ${#states[@]} state(s), ${#pages[@]} page(s), $repl koloq-repl session(s), $failed failure(s)"
[ "$failed" -eq 0 ]
