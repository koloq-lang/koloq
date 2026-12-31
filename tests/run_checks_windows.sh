#!/usr/bin/env bash
#########################################################################################
# Everything a change must clear -- WINDOWS variant (Git Bash)
# ------------------------------------------------------------
#
# tests/run_checks.sh at level N3, for the Windows x64 and ARM64 builds (a Windows
# variant of the tooling): the native test suite (toolchain/tests/run_tests.sh, every stage,
# selfhost included), then the Windows gate (tests/run_verification_windows.sh). It
# runs on the tree itself, not on a snapshot: leave the tree alone while it runs.
#
#   tests/run_checks_windows.sh > checks.log 2>&1 &
#
# One part of an N3 split over several machines (tests/n3_ci.sh, the CI), as run_checks.sh:
# stage names run those stages of the native suite alone; --gate-only runs no stage of it;
# KQ_GATE_STEPS=none runs no gate. The Windows gate is not split: a part runs all of it or
# none. The checks of form (version, devenv, licenses, marks, sweep lines, stdlib modules) run with the gate.
#
# It ends with one line per verdict; the full outputs are above it. The exit status
# is 0 when both passed, 1 for a failure of the native suite, 2 of the gate, 3 of both.
#########################################################################################
set -o pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$HERE/.." && pwd)"
cd "$REPO" || exit 1

START=$SECONDS
WORK="$(mktemp -d "${TMPDIR:-/tmp}/nxchecks.XXXXXX")"
trap 'rm -rf "$WORK"' EXIT

SUITE_HERE=1
SUITE_ARGS=()
for arg in "$@"; do
    case "$arg" in
        --gate-only) SUITE_HERE=0 ;;
        *) SUITE_ARGS+=("$arg") ;;
    esac
done
GATE_HERE=1
case "${KQ_GATE_STEPS:-}" in
    ""|all) ;;
    none) GATE_HERE=0 ;;
    *) echo "Error: the Windows gate is not split: KQ_GATE_STEPS is none or unset" >&2; exit 2 ;;
esac

export KQ_LEVEL=n3 KQ_SELFHOST=1
# The lang.ffi cases of the native suite build their C library with cl.
source vm/build/msvc_windows.sh
msvc_export || { echo "Error: vcvars gave no cl" >&2; exit 1; }
if ! (source build/kqc_choice.sh && KOLOQ_KQC=native kqc_choose); then
    echo "=== the installed tools are older than their sources: run build/build.sh all first ==="
    exit 1
fi
echo "=== version: $(bash build/version.sh show) ==="
# The native suite runs the tree's VM, vm/bin/kqvm, which vm/build/build_windows.sh copies there:
# without it almost every stage fails, behind the grep below.
VMBIN_OK=1
[ -f vm/bin/kqvm.exe ] || VMBIN_OK=0
VERSION_OK=1
DEVENV_OK=1
LICENSES_OK=1
MARKS_OK=1
SWEEPLINES_OK=1
STDMODULES_OK=1
if [ "$GATE_HERE" -eq 1 ]; then
    bash build/version.sh check || VERSION_OK=0
    bash tests/devenv/check_devenv.sh || DEVENV_OK=0
    # Every file licensed: its header or REUSE.toml (tests/license), as run_checks.sh.
    bash tests/license/check_licenses.sh || LICENSES_OK=0
    # No file gains a mark of its history (an issue number, a phase, an internal document):
    # tests/marks/check_marks.sh, a ratchet on tests/marks/baseline.txt.
    bash tests/marks/check_marks.sh || MARKS_OK=0
    # How the gate reads a sweep's output: tests/gate/check_sweep_lines.sh, as run_checks.sh.
    bash tests/gate/check_sweep_lines.sh || SWEEPLINES_OK=0
    # The order of the standard library's modules: tests/build/check_stdlib_modules.sh, as run_checks.sh.
    bash tests/build/check_stdlib_modules.sh || STDMODULES_OK=0
fi

SUITE=0
if [ "$SUITE_HERE" -eq 1 ]; then
    echo "=== native suite ==="
    bash toolchain/tests/run_tests.sh "${SUITE_ARGS[@]}" > "$WORK/suite.out" 2>&1
    SUITE=$?
    grep -a -E "MISMATCH|FAILED|PASSED|ko=[1-9]|pending|passed \(tests/pkg|\\[time\\] total" "$WORK/suite.out"
    # KOLOQ_SUITE_LOG=<absolute file>: keep the native suite's whole output there, green or not: a
    # signing dossier reads every count of it, so a signed build cites the run that passed.
    [ -n "${KOLOQ_SUITE_LOG:-}" ] && cp "$WORK/suite.out" "$KOLOQ_SUITE_LOG"
    if [ "$SUITE" -ne 0 ]; then
        kept="${TMPDIR:-/tmp}/run_checks-native-suite-$(date +%Y%m%d-%H%M%S).log"
        cp "$WORK/suite.out" "$kept" && echo "   native suite output kept: $kept"
    fi
    echo "   [time] native suite: $((SECONDS - START)) s"
else
    echo "   (this part: no stage of the native suite -- --gate-only)"
fi

: > "$WORK/gate.out"
if [ "$GATE_HERE" -eq 1 ]; then
    GATE_START=$SECONDS
    bash tests/run_verification_windows.sh 2>&1 | tee "$WORK/gate.out"
    echo "   [time] gate: $((SECONDS - GATE_START)) s"
else
    echo "   (this part: no step of the gate -- KQ_GATE_STEPS=none)"
fi

echo "=== verdict ($((SECONDS - START)) s) ==="
if [ "$SUITE_HERE" -eq 0 ]; then echo "native suite: not in this part"
elif [ "$SUITE" -eq 0 ]; then echo "native suite: PASSED"; else echo "native suite: FAILED"; fi
source "$HERE/lib/sweep.sh"
FAILURES="$KQ_GATE_FAILURES"
GATE=0
if grep -a -E -q "$FAILURES" "$WORK/gate.out"; then
    echo "gate: FAILED"
    grep -a -E "$FAILURES" "$WORK/gate.out"
    GATE=1
elif [ "$GATE_HERE" -eq 0 ]; then
    echo "gate: not in this part"
else
    echo "gate: no failure reported -- check the counts above against the expected ones"
fi
if [ "$VMBIN_OK" -eq 0 ]; then
    echo "vm/bin: FAILED -- vm/bin/kqvm.exe is missing: build/build.sh kqvm copies the tree's VM there"
    GATE=1
fi
if [ "$VERSION_OK" -eq 0 ]; then
    echo "version: FAILED -- a derived constant disagrees with VERSION (build/version.sh sync)"
    GATE=1
fi
if [ "$DEVENV_OK" -eq 0 ]; then
    echo "devenv: FAILED -- tests/devenv/check_devenv.sh names the check"
    GATE=1
fi
if [ "$LICENSES_OK" -eq 0 ]; then
    echo "licenses: FAILED -- a file has neither the header nor a REUSE.toml path (tests/license/check_licenses.sh names it)"
    GATE=1
fi
if [ "$MARKS_OK" -eq 0 ]; then
    echo "marks: FAILED -- a file has more marks than its baseline (tests/marks/check_marks.sh --list shows them)"
    GATE=1
fi
if [ "$STDMODULES_OK" -eq 0 ]; then
    echo "stdlib modules: FAILED -- tests/build/check_stdlib_modules.sh names the case"
    GATE=1
fi
if [ "$SWEEPLINES_OK" -eq 0 ]; then
    echo "sweep lines: FAILED -- tests/gate/check_sweep_lines.sh names the case"
    GATE=1
fi
RC=0
[ "$SUITE" -ne 0 ] && RC=1
[ "$GATE" -ne 0 ] && RC=$((RC + 2))
exit "$RC"
