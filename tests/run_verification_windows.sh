#!/usr/bin/env bash
#########################################################################################
# Full verification pass -- WINDOWS variant (Git Bash)
# ----------------------------------------------------
#
# The same gate as tests/run_verification.sh, step for step, for the Windows x64 and
# ARM64 builds (the tooling may have a Windows variant, as
# long as it produces the same columns). Read that script's header first: every
# step, and both staleness traps, exist here for the same reasons.
# tests/run_checks_windows.sh runs the native suite first, then this script.
#
# What differs, and why:
#   - The C VM is built with CMake + MSVC (vm/build/cmake_windows.sh) into
#     vm/build/win, not with the Makefile into vm/bin -- the tests
#     look there on Windows. Every binary a step runs is rebuilt first, as on
#     POSIX: a failed build stops the gate instead of grading the previous one.
#   - kqvm_asan is MSVC's AddressSanitizer: ASan only, MSVC has no UBSan.
#   - The sweeps compare against the WINDOWS baseline
#     (vm/bench/sweep_baseline_windows.json; koloq-sweep picks it), which the four
#     builds share, as on POSIX: the same programs as sweep_baseline.json, a status that
#     differs only where the platform explains it.
#   - The release-seams check builds with /Brepro (KQVM_REPRODUCIBLE), the only way
#     two MSVC builds of one tree are byte-identical.
#   - Steps 3b and 3c (the frozen references, the layouts, the implicit modules' rule; the
#     runtime schema) run as on POSIX, against the same references, at every run (there is
#     only N3 here).
#   - Only the full gate (N3): no --level, no --snapshot. The sign-off reads the
#     full gate; the quicker levels are a POSIX working convenience.
#
# READ THE COUNTS, NOT JUST THE VERDICTS: the expected counts are in the banner each
# step prints.
#
# Requires the environment sourced (doc/BUILDING.md, section 2). Usage:
#
#   tests/run_verification_windows.sh            # the full gate
#   tests/run_verification_windows.sh --quick    # debugger-only changes: builds kqvm
#                                                # + kqvm-dbg, runs the DAP conformance
#########################################################################################

set -o pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$HERE/.." && pwd)"
cd "$REPO" || exit 1

if [ -z "${KOLOQ_STD_LIB:-}" ]; then
    echo "Error: no development environment is active." >&2
    echo "  build/devenv.sh setup, then source <prefix>/koloq.source (doc/BUILDING.md, section 2)" >&2
    exit 1
fi

C99="vm"
BUILD="$C99/build/win"
CMAKE_WIN="$C99/build/cmake_windows.sh"
# The lang.ffi programs build their C library with cl.
source "$C99/build/msvc_windows.sh"
msvc_export || { echo "Error: vcvars gave no cl" >&2; exit 1; }
export PATH="/usr/bin:$PATH"   # ctest's process tests run Git's sh, cat, sleep
export KOLOQ_C_VM="$(cygpath -m "$REPO/$BUILD/kqvm.exe")"

WORK="$(mktemp -d "${TMPDIR:-/tmp}/nxverify.XXXXXX")"
# A case builds under a path of its own, and Windows stops a path at 260 characters:
# beside the repository, not under the temporary directory (toolchain/kqtc/check/run.kq).
SWEEP_BUILD="$(mktemp -d "$(dirname "$REPO")/.nb.XXXXXX")"
# KOLOQ_SWEEP_RESULTS=<absolute dir>: keep each sweep's koloq-sweep results there (rel.json,
# gc.json, asan.json, compact.json) and its whole output (sweep-*.out): the raw results a
# signing dossier attaches beside the counts of the run.
keep_sweeps() {
    [ -n "${KOLOQ_SWEEP_RESULTS:-}" ] || return 0
    mkdir -p "$KOLOQ_SWEEP_RESULTS" && cp "$WORK"/*.json "$WORK"/sweep-*.out "$KOLOQ_SWEEP_RESULTS"/ 2>/dev/null || true
}
trap 'keep_sweeps; rm -rf "$WORK" "$SWEEP_BUILD"' EXIT

STEP_START=$SECONDS
step_time() {
    echo "   [time] $1: $((SECONDS - STEP_START)) s"
    STEP_START=$SECONDS
}

build() {   # build <targets...> -- 1 on failure, with the log kept
    if ! "$CMAKE_WIN" "$C99" "$BUILD" -- "$@" >"$WORK/build.log" 2>&1; then
        echo "  BUILD FAILED ($*): the binaries below would be the PREVIOUS ones -- stopping."
        tail -20 "$WORK/build.log" | sed 's/^/    /'
        return 1
    fi
}

if [ "${1:-}" = "--quick" ]; then
    echo "=== quick: build kqvm + kqvm-dbg, DAP conformance ==="
    build kqvm kqvm-dbg || exit 1
    tests/dap/run_dap_sessions.sh 2>&1 | tail -20
    echo "                                 (expected: dap sessions: ok=83 ko=0)"
    echo "=== END (quick) ==="
    exit 0
fi

echo "=== 1. C tests ==="
# Everything (the C tests are part of the default build) plus the on-demand
# stress binaries step 2 runs -- see the POSIX header.
build all kqvm_gcstress kqvm_compactstress kqvm_asan || exit 1
ctest --test-dir "$BUILD" -j4 --timeout 300 >"$WORK/ctest.log" 2>&1
total=$(grep -oE "out of [0-9]+" "$WORK/ctest.log" | grep -oE "[0-9]+" | tail -1)
failed=$(grep -oE "[0-9]+ tests failed" "$WORK/ctest.log" | grep -oE "^[0-9]+" | tail -1)
failed=${failed:-0}
grep -E "^\s+[0-9]+ - " "$WORK/ctest.log" | sed 's/^/  KO: /'
# the table of the natives the verifier knows (V-N1) is what the natives' sources give
if ! vm/tools/gen_native_ids.sh --check >/dev/null 2>&1; then
    failed=$((failed+1)); echo "  KO: the native ids table: run vm/tools/gen_native_ids.sh"
fi
echo "C tests ok=$(( ${total:-0} - failed )) ko=$failed            (expected: ok=41 ko=0 -- the 39 of make test CMake builds + the trampoline test + kqvm-confine's)"
step_time "C tests"

GATE_START=$SECONDS
echo "=== 2. sweeps x4 (release / gcstress / asan / compactstress) ==="
KQSWEEP="$KOLOQ_STD_BIN/koloq-sweep"
if [ ! -x "$KQSWEEP.exe" ]; then
    echo "   FAILED: no koloq-sweep in KOLOQ_STD_BIN ($KQSWEEP): build/build.sh all"
fi
# Each sweep gives its counts and a line against its baseline (tests/lib/sweep.sh): one
# missing is a sweep that stopped or an output the gate could not read -- it compared nothing,
# which must not read as "no failure reported" (a silent pass). The whole output is kept in
# $WORK/sweep-<name>.out, read as bytes.
source "$HERE/lib/sweep.sh"
# The reading itself, checked on this machine's sed, tr and grep before it reads the sweeps:
# BSD sed (macOS) read an expression of GNU sed as nothing, and every sweep "gave no result".
bash "$HERE/gate/check_sweep_lines.sh"
run_sweep() {
    local label="$1"
    shift
    local raw="$WORK/sweep-$(echo "$label" | tr -dc 'a-z').out"
    "$@" > "$raw" 2>&1
    local shown
    shown="$(kq_sweep_lines "$label" "$raw")"
    echo "$shown"
    # A sweep the gate could not read whole: its output kept where the CI takes the artifact of a
    # failed part from (run_checks-*.log under TMPDIR).
    if grep -a -q -E "FAILED|note: " <<<"$shown"; then
        local kept="${TMPDIR:-/tmp}/run_checks-$(basename "$raw" .out)-$(date +%Y%m%d-%H%M%S).log"
        cp "$raw" "$kept" && echo "$label   whole output kept: $kept"
    fi
}
run_sweep "release: " "$KQSWEEP" --build-dir "$SWEEP_BUILD" --vm "$BUILD/kqvm.exe" -o "$WORK/rel.json"
step_time "sweep release"
# The instrumented VMs run several times slower: 120 s each (30 s timed out under load).
run_sweep "gcstress:" "$KQSWEEP" --build-dir "$SWEEP_BUILD" --vm "$BUILD/kqvm_gcstress.exe" --run-timeout 120 \
    -o "$WORK/gc.json"
step_time "sweep gcstress"
run_sweep "asan:    " "$KQSWEEP" --build-dir "$SWEEP_BUILD" --vm "$BUILD/kqvm_asan.exe" --run-timeout 120 \
    -o "$WORK/asan.json"
step_time "sweep asan"
run_sweep "compact: " "$KQSWEEP" --build-dir "$SWEEP_BUILD" --vm "$BUILD/kqvm_compactstress.exe" --run-timeout 120 \
    -o "$WORK/compact.json"
step_time "sweep compactstress"
echo "                                 (expected: 0 change(s) on all four)"
# A measure, not a check: how long each pty_unread case runs alone on the release VM once the
# sweeps are over. In the sweeps a PASS says only that it ended within the limit (30 s in the
# release sweep, the one that also builds every case; 120 s in the others).
# Each case by its name, wherever the sweep built it: a pattern on the build's directories
# found the first one alone under Windows.
for name in pty_unread pty_unread_timeout pty_unread_unasked pty_unread_terminate; do
    kqx="$(find "$SWEEP_BUILD" -name "$name.kqx" -print 2>/dev/null | head -1)"
    if [ -z "$kqx" ]; then
        echo "   pty_unread alone: $name not found in the sweep's build"
        continue
    fi
    # The uptime (centiseconds), not the clock, which may be set back meanwhile.
    read -r t0 _ </proc/uptime
    timeout 120 "$BUILD/kqvm.exe" "$kqx" </dev/null >/dev/null 2>&1
    rc=$?
    read -r t1 _ </proc/uptime
    echo "   pty_unread alone: $name $(( (10#${t1/./} - 10#${t0/./}) * 10 )) ms (exit $rc)"
done

# The release-seams check (it builds in directories of its own) runs in the background from
# here, and is reported in its place. Not beside the sweeps: a build on every core made the
# cases with time limits of their own fail on a 4-core runner.
bash vm/tools/check_release_seams_windows.sh > "$WORK/seams.out" 2>&1 &
SEAMS_PID=$!

echo "=== 3. DAP conformance (kqvm-dbg against its frozen sessions) ==="
# kqvm-dbg was built in step 1, and a failed build stopped the gate there.
tests/dap/run_dap_sessions.sh 2>&1 | tail -20
echo "                                 (expected: dap sessions: ok=83 ko=0)"
step_time "DAP conformance"

echo "=== 3b. the frozen references (the natives' catalog, the standard library's API indexes and layouts) ==="
# As on POSIX: the API indexes and the natives' table against tests/frozen, the exported
# types' layouts read by this tree's VM (KOLOQ_C_VM, above), and the rule the implicit
# modules evolve by. The references are the same on every platform.
tests/frozen/check_frozen_references.sh "$KOLOQ_STD_LIB" "$KOLOQ_STD_BIN" 2>&1 | cut -c1-300 | tail -25
echo "                                 (expected: 0 changed or removed)"
tests/frozen/check_layouts.sh "$KOLOQ_STD_LIB" "$KOLOQ_STD_BIN" 2>&1 | cut -c1-300 | tail -25
echo "                                 (expected: the same layouts)"
tests/frozen/check_implicit_extensions.sh "$KOLOQ_STD_LIB" "$KOLOQ_STD_BIN" 2>&1 | cut -c1-300 | tail -25
echo "                                 (expected: 0 given twice, 0 outside the language's types, but the known ones)"
step_time "frozen references"

echo "=== 3c. the base configuration schema against the VM (runtime.schema.toml, kqvm --descriptor-keys) ==="
# As on POSIX: the VM's readers (this tree's, KOLOQ_C_VM), the module runtime and the schema.
tests/runtime_schema/check_runtime_schema.sh "$KOLOQ_STD_LIB" "$KOLOQ_STD_BIN" 2>&1 | cut -c1-300 | tail -25
echo "                                 (expected: 0 difference(s))"
step_time "runtime schema"

echo "=== 4. release kqvm unchanged by the debug seams ==="
wait "$SEAMS_PID"
tail -1 "$WORK/seams.out"
echo "                                 (expected: identical with and without the debug seams)"
step_time "waiting for the release seams"

# The POSIX gate's steps 5 (leaks --atExit) and 6 (ThreadSanitizer) have no counterpart
# here: MSVC has neither tool. Their cases run under the four sweeps above.
echo "=== 5-6. leaks and tsan: not on Windows (no leaks, no ThreadSanitizer under MSVC) ==="

echo "   [time] total: $((SECONDS - GATE_START)) s after the C tests"
echo "=== END ==="
