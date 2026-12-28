#!/usr/bin/env bash
# The C VM's leaks: every case of tests/vm/cases run under `leaks --atExit` (macOS), or under
# the ASan VM with LeakSanitizer (Linux), and each process's report read.
#
#   tests/vm/cases/leaks/run.sh <work-dir> [<kqvm>]
#
# A case leaks when a report counts a leaked block that allowed.txt does not accept; each
# is named, with the functions that allocated what leaked. A process with no report (it
# did not end, or leaks could not read it) fails too, with what was still running then
# (kqvm.sh's `hang:` lines: the processes, their stacks and descriptors). The counts end the output:
#
#   leaks: 147 runs of 126 cases, 0 exceptions used, 0 leaks
#
# A case's own `timeout` is raised to the step's (--min-timeout): it bounds the program's run,
# and here would also count the time of the checker, which a slow or loaded machine takes past
# a few seconds; the process was then killed before it had a report. The sweeps of
# tests/vm/cases run without the checker and keep the case's limit.
#
# Run from the repository's root, with the development environment (koloq-sweep, kqc).
# Elsewhere, or on macOS without `leaks`, the step says it is skipped.
set -u
work="${1:?usage: run.sh <work-dir> [<kqvm>]}"
kqvm="${2:-vm/bin/kqvm}"
here="$(cd "$(dirname "$0")" && pwd)"
if [ "$(uname -s)" = Linux ]; then
    # LeakSanitizer, in the ASan VM: each process that leaks writes a report into the
    # directory; the reports are counted, never koloq-sweep's verdict -- a case that expects a
    # failing status would pass with LeakSanitizer's.
    asan="${KQ_LEAKS_ASAN_KQVM:-vm/bin/kqvm_asan}"
    case "$asan" in /*) ;; *) asan="$PWD/$asan" ;; esac
    if [ ! -x "$asan" ]; then
        echo "leaks: FAILED: no $asan (make -C vm bin/kqvm_asan)"
        exit 1
    fi
    reports="$work/lsan"
    rm -rf "$reports"
    mkdir -p "$reports"
    "${KOLOQ_STD_BIN:-}/koloq-sweep" --suite tests/vm/cases --vm "$asan" --run-timeout 300 --min-timeout 300 \
        --env "ASAN_OPTIONS=detect_leaks=1" --env "LSAN_OPTIONS=log_path=$reports/report" \
        --build-dir "$work/swb" -o "$work/leaks.json" > "$work/kqsweep.out" 2>&1
    cases="$(grep -c '^id = ' tests/vm/cases/programs/cases.toml)"
    leaked=0
    for r in "$reports"/report.*; do
        [ -f "$r" ] || continue
        grep -q 'ERROR: LeakSanitizer' "$r" || continue
        leaked=$((leaked + 1))
        echo "leaks: FAILED: $(grep -m1 -E 'SUMMARY: ' "$r")"
        grep -m3 -E '^ +#[0-9]+ ' "$r" | sed 's/^/    /'
    done
    echo "leaks: $cases cases under LeakSanitizer, $leaked process(es) that leaked"
    [ "$leaked" -eq 0 ]
    exit
fi
if [ "$(uname -s)" != Darwin ] || ! command -v leaks >/dev/null 2>&1; then
    echo "leaks: skipped (macOS and Linux only)"
    exit 0
fi
case "$kqvm" in /*) ;; *) kqvm="$PWD/$kqvm" ;; esac
reports="$work/reports"
rm -rf "$reports"
mkdir -p "$reports"
KQ_LEAKS_KQVM="$kqvm" KQ_LEAKS_DIR="$reports" "${KOLOQ_STD_BIN:-}/koloq-sweep" --suite tests/vm/cases \
    --vm "$here/kqvm.sh" --run-timeout 300 --min-timeout 300 --build-dir "$work/swb" -o "$work/leaks.json" \
    > "$work/kqsweep.out" 2>&1
cases="$(grep -c '^id = ' tests/vm/cases/programs/cases.toml)"

awk -v allowed="$here/allowed.txt" -v cases="$cases" '
    BEGIN {
        while ((getline line < allowed) > 0) {
            if (line ~ /^[ \t]*(#|$)/) continue
            split(line, f, /[ \t]+/)
            key = f[1] SUBSEP f[2]
            ok[key] = 1; text[key] = line; nok++
        }
    }
    # the case a report is of: the build directory names it (cases__<id>), or the
    # temporary directory of a programmed test (<id>_XXXXXX)
    function case_of(s,    m) {
        if (match(s, /cases__[A-Za-z0-9_]+/)) return substr(s, RSTART + 7, RLENGTH - 7)
        if (match(s, /\/T\/+[A-Za-z0-9_]+_[A-Za-z0-9]{6}\//)) {
            m = substr(s, RSTART, RLENGTH); sub(/^\/T\/+/, "", m); sub(/_[A-Za-z0-9]{6}\/$/, "", m)
            return m
        }
        return "?"
    }
    function finish() {
        if (file == "") return
        runs++
        if (!summary) {
            printf "leaks: FAILED: %s: no leaks report (the process did not end, or leaks could not read it): %s\n", c, argv
            # what kqvm.sh saw still running (its `hang:` lines), when it waited long enough
            printf "%s", hang
            bad++
        } else if (count > 0) {
            refused = ""
            for (fn in fns) {
                if ((c SUBSEP fn) in ok) used[c SUBSEP fn] = 1
                else if (("*" SUBSEP fn) in ok) used["*" SUBSEP fn] = 1
                else refused = refused (refused == "" ? "" : ", ") fn
            }
            if (refused != "") {
                printf "leaks: FAILED: %s: %d leak(s), %s bytes, allocated in %s\n", c, count, bytes, refused
                bad++; leaked += count
            }
        }
        delete fns; summary = 0; count = 0; hang = ""
    }
    FNR == 1 { finish(); file = FILENAME; argv = $0; c = case_of($0) }
    FNR == 2 && c == "?" { c = case_of($0) }
    /^hang: / && length(hang) < 20000 { hang = hang "    " $0 "\n" }
    /^Process [0-9]+: [0-9]+ leaks? for [0-9]+ total leaked bytes/ { summary = 1; count = $3; bytes = $6 }
    /ROOT LEAK: </ {
        fn = $0; sub(/.*ROOT LEAK: </, "", fn); sub(/>.*/, "", fn); sub(/^malloc in /, "", fn)
        sub(/ 0x[0-9a-f]+$/, "", fn)
        fns[fn] = 1
    }
    END {
        finish()
        n = 0
        for (k in ok) if (!(k in used)) { printf "leaks: an exception that accepted nothing (remove it): %s\n", text[k] } else n++
        printf "leaks: %d runs of %d cases, %d exception(s) used, %d leak(s)\n", runs, cases, n, leaked + 0
        exit bad > 0
    }
' "$reports"/run.*
