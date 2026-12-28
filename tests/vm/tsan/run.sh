#!/usr/bin/env bash
# The C VM under ThreadSanitizer: the cases of the VM, its language programs and the suites
# of the modules that start threads (signal, lang.actor, lang.dynlib, fs.watch, net.link --
# both nodes, the second started by KOLOQ_CHECK_VM --), run on bin/kqvm_tsan, and the DAP
# sessions against bin/kqvm-dbg_tsan; the gate's step 6, at N3 only.
#
#   tests/vm/tsan/run.sh <work-dir>
#
# A data race fails the step, named with its case and the place TSan gives; so does a case
# whose result differs under kqvm_tsan (followed by what it wrote), and a crash TSan caught:
# with exitcode=0 it leaves the exit status 0, and only its report says it (`ERROR:`). A program skip.txt names runs on the release VM. The counts end the output:
#
#   tsan: 1275 runs in 8 suites (2 on the release VM, skip.txt), 0 race(s), 0 case(s) that differ
#
# Run from the repository's root, with the development environment (koloq-sweep, kqc). Where
# the compiler has no ThreadSanitizer (Windows, MSVC) the step says it is skipped.
set -u
work="${1:?usage: run.sh <work-dir>}"
here="$(cd "$(dirname "$0")" && pwd)"
case "$(uname -s)" in
    Darwin|Linux) ;;
    *) echo "tsan: skipped (ThreadSanitizer: macOS and Linux only)"; exit 0 ;;
esac
# ThreadSanitizer supports glibc only: under musl its runtime stops at the first thread.
case "$(ldd --version 2>&1)" in
    *musl*) echo "tsan: skipped (ThreadSanitizer does not support musl)"; exit 0 ;;
esac
rm -rf "$work"
mkdir -p "$work/reports"
if ! make -C vm bin/kqvm_tsan > "$work/build.out" 2>&1; then
    echo "tsan: FAILED: bin/kqvm_tsan does not build (see $work/build.out)"
    exit 1
fi
kqvm="$PWD/vm/bin/kqvm_tsan"
suites="tests/vm/cases tests/vm/lang tests/lang/modules/os.signal tests/lang/modules/lang.actor
        tests/lang/modules/lang.dynlib tests/lang/modules/fs.watch tests/lang/modules/net.link"
differ=0
n=0
for suite in $suites; do
    n=$((n + 1))
    KQ_TSAN_KQVM="$kqvm" KQ_TSAN_PLAIN_KQVM="$PWD/vm/bin/kqvm" KQ_TSAN_DIR="$work/reports" "${KOLOQ_STD_BIN:-}/koloq-sweep" --suite "$suite" \
        --vm "$here/kqvm.sh" --run-timeout 300 --build-dir "$work/build$n" -o "$work/suite$n.json" \
        > "$work/suite$n.out" 2>&1
    while IFS= read -r line; do
        echo "tsan: FAILED: ${line#*FAILED }" | cut -c1-300
        differ=$((differ + 1))
    done < <(grep '^  FAILED ' "$work/suite$n.out" | sort -u)
    # what those cases wrote (stderr, the lines that differ): the run keeps nothing else of it
    awk '/^  FAILED /{p = 1} p' "$work/suite$n.out" | head -200 | cut -c1-300 | sed 's/^/    | /'
done

# The debug adapter's threads (the request thread, a client of --dap-listen, the relay): the DAP
# sessions against kqvm-dbg built under ThreadSanitizer, each one a run. A session that fails
# differs; a race is named by its report (one per kqvm-dbg process).
dap_races=0
dap_runs=0
if make -C vm bin/kqvm-dbg_tsan >> "$work/build.out" 2>&1; then
    n=$((n + 1))
    mkdir -p "$work/dap"
    TSAN_OPTIONS="exitcode=0 halt_on_error=0 abort_on_error=0 log_path=$work/dap/report" \
        KQ_DAP_KQVMDBG="$PWD/vm/bin/kqvm-dbg_tsan" bash tests/dap/run_dap_sessions.sh > "$work/dap.out" 2>&1
    dap_runs="$(sed -n 's/^dap sessions: ok=\([0-9]*\) ko=\([0-9]*\)$/\1 \2/p' "$work/dap.out" | awk '{print $1 + $2}')"
    while IFS= read -r line; do
        echo "tsan: FAILED: dap: ${line#FAIL }" | cut -c1-300
        differ=$((differ + 1))
    done < <(grep '^FAIL ' "$work/dap.out")
    for log in "$work/dap"/report.*; do
        [ -f "$log" ] || continue
        while IFS= read -r summary; do
            echo "tsan: FAILED: dap: ${summary#SUMMARY: ThreadSanitizer: } (report: $log)"
            dap_races=$((dap_races + 1))
        done < <(grep '^SUMMARY: ThreadSanitizer' "$log")
        if grep -q 'ERROR: ThreadSanitizer' "$log" && ! grep -q '^SUMMARY: ThreadSanitizer' "$log"; then
            echo "tsan: FAILED: dap: $(grep -m1 'ERROR: ThreadSanitizer' "$log" | sed 's/.*ERROR: ThreadSanitizer: //') (report: $log)"
            differ=$((differ + 1))
        fi
    done
else
    echo "tsan: FAILED: bin/kqvm-dbg_tsan does not build (see $work/build.out)"
    differ=$((differ + 1))
fi

races=$dap_races
runs=$dap_runs
for header in "$work/reports"/run.*; do
    case "$header" in *.log.*) continue ;; esac
    [ -f "$header" ] || continue
    runs=$((runs + 1))
    for log in "$header".log.*; do
        [ -f "$log" ] || continue
        grep -qE '(WARNING|ERROR): ThreadSanitizer' "$log" || continue
        # the case: its build directory, <suite>__<id> with `__` for `/`; else the program run
        what="$(sed -n 's#^argv: .*/build[0-9]*/\([^/ ]*\)/.*#\1#p' "$header" | head -1 | sed 's#__#/#g')"
        [ -n "$what" ] || what="$(sed -n 's/^argv: //p' "$header" | tr ' ' '\n' | grep '\.kqx$' | head -1)"
        while IFS= read -r summary; do
            echo "tsan: FAILED: ${what:-?}: ${summary#SUMMARY: ThreadSanitizer: } (report: $log)"
            races=$((races + 1))
        done < <(grep '^SUMMARY: ThreadSanitizer' "$log")
        # a crash whose handler died too leaves no SUMMARY line
        if grep -q 'ERROR: ThreadSanitizer' "$log" && ! grep -q '^SUMMARY: ThreadSanitizer' "$log"; then
            echo "tsan: FAILED: ${what:-?}: $(grep -m1 'ERROR: ThreadSanitizer' "$log" | sed 's/.*ERROR: ThreadSanitizer: //') (report: $log)"
            differ=$((differ + 1))
        fi
    done
done
skipped="$(cat "$work/reports"/run.* 2>/dev/null | grep -c '^skipped: ')"
echo "tsan: $runs runs in $n suites ($skipped on the release VM, skip.txt), $races race(s), $differ case(s) that differ"
[ "$races" -eq 0 ] && [ "$differ" -eq 0 ]
