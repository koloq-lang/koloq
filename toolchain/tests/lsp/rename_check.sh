#!/usr/bin/env bash
#########################################################################################
# The renaming property on one program (run_lsp_checks.sh --properties): the program
# and each renamed copy of it (<dir>/<k>.kq, written by properties.kq) are compiled by
# the native kqc and run on the C VM, from the program's directory; each copy must
# compile and print what the program prints, with the same exit code -- the new name
# read as the old one, where the program prints its own source. A program whose
# two runs differ (time, randomness, scheduling) is not compared; nor are the outputs
# of a program using reflection (`lang.reflect`, `lang.rtti`), which looks its
# members up by name -- its copies must still compile.
#
# Usage: rename_check.sh <program.kq> <dir>
# Environment: RENAME_KQC (the kqc launcher), RENAME_KQVM (the C VM), KOLOQ_STD_LIB.
# Prints one line: `ok <program> <n>`, `skip <program> <why>` or `MISMATCH <program> ...`.
#########################################################################################

set -uo pipefail

program="$1"
dir="$2"
cd "$(dirname "$program")" || exit 1

# build <source> <name>: the .kqx in $dir, 1 when it does not compile -- from the
# source's directory: compilations side by side do not share one.
build() {
    (cd "$(dirname "$1")" && "$RENAME_KQC" "$1" -d "$dir/bin-$2" -l "$KOLOQ_STD_LIB" --kqx "$2.kqx" --clean-objects >"$dir/$2.build" 2>&1)
}

# run <name>: its output and exit code, in $dir/<name>.run, with a time limit.
run() {
    perl -e 'alarm shift; exec @ARGV' 60 "$RENAME_KQVM" "$dir/bin-$1/$1.kqx" >"$dir/$1.run" 2>&1 </dev/null
    echo "exit=$?" >>"$dir/$1.run"
}

mkdir -p "$dir/original"
cp "$program" "$dir/original/$(basename "$program")"
if ! build "$dir/original/$(basename "$program")" original; then
    echo "skip $program the original does not compile"
    exit 0
fi
run original
cp "$dir/original.run" "$dir/first.run"
run original
if ! cmp -s "$dir/first.run" "$dir/original.run"; then
    echo "skip $program two runs differ"
    exit 0
fi
n=0
bad=""
# A program using reflection looks its members up by name at run time (`lang.reflect`,
# `lang.rtti`): a renamed member is no longer found by its old name, so a copy may
# print otherwise and still be a correct renaming. Its copies must still compile.
reflective=0
grep -qE '^import koloq\.(reflect|rtti)' "$program" && reflective=1
differs=""
for copy in "$dir"/[0-9]*.kq; do
    [ -f "$copy" ] || continue
    k="$(basename "$copy" .kq)"
    n=$((n + 1))
    # Under the program's own name, in its own directory: a stack trace names the file.
    mkdir -p "$dir/$k"
    cp "$copy" "$dir/$k/$(basename "$program")"
    if ! build "$dir/$k/$(basename "$program")" "copy$k"; then
        bad="$bad copy $k does not compile: $(grep -v "^\." "$dir/copy$k.build" | grep -m2 -i -A1 "error\|failure" | tr "\n" " " | cut -c1-300);"
        continue
    fi
    run "copy$k"
    # The new name back to the old one, where the program prints its own source.
    read -r old new <"$dir/$k.names"
    perl -pi -e "s/\\b\Q$new\E\\b/$old/g" "$dir/copy$k.run"
    if ! cmp -s "$dir/original.run" "$dir/copy$k.run"; then
        if [ "$reflective" = 1 ]; then
            differs="$differs $k"
        else
            bad="$bad copy $k prints otherwise;"
        fi
    fi
done
if [ -n "$bad" ]; then
    echo "MISMATCH $program$bad"
elif [ -n "$differs" ]; then
    echo "skip $program uses reflection: copies$differs compile but print otherwise (members looked up by name)"
else
    echo "ok $program $n"
fi
