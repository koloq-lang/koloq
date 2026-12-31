#!/usr/bin/env bash
#########################################################################################
# Everything a change must clear, on a copy of the tree
# -----------------------------------------------------
#
# The native test suite (toolchain/tests/run_tests.sh) then the gate
# (tests/run_verification.sh), both on ONE snapshot of the tree taken when
# this starts: launch it in the background and keep working, the result is
# the one of the tree as it was. The levels:
#
#   tests/run_checks.sh --docs       D: documents and comments only -- the marks of history
#                                    and the licenses (seconds); no build, no test
#   tests/run_checks.sh --n0         N0: the compiler's quick check, before pushing to the
#                                    session that integrates -- the compiler's own stages
#                                    (unit, kqa, compiled, corediag, coderef, tokref, apis;
#                                    repl for the linker, the driver or koloq-repl) and the
#                                    release sweep; in the tree (no snapshot: do not edit
#                                    meanwhile), no check of form, no record of a last check
#   tests/run_checks.sh --targeted   N1: after a few minutes of work, before a commit --
#                                    the native suite's stages and the gate's steps
#                                    the changes SINCE THE LAST GREEN CHECK concern
#                                    (refs/koloq/last-check), never selfhost (minutes)
#   tests/run_checks.sh --step       N2: before a push -- N1 for the changes since the last
#                                    green check (the earlier ones were checked green),
#                                    plus what N2 adds over everything not pushed yet: the
#                                    checks of form, selfhost when koloq or the build
#                                    changed, the skills, pkgcli's other compile mode
#   tests/run_checks.sh              N3: everything -- every stage of the native suite
#                                    (selfhost included) and the whole gate, at a
#                                    milestone and before publishing a build. After a
#                                    green N2 on the same tree, only what that N2 did
#                                    not run.
#
# A level that a green check of the same level or above already passed on the same tree
# has nothing to do and says so. KQ_CHECK_FULL=1 turns these shortcuts off: N2 counts every
# change not pushed yet, N3 runs everything.
#
# Every check runs the tree's native tools on the C VM and nothing else, and no
# step compares them with another implementation.
#
# The changes: at N1, since the state the last green check checked; at N2, the branch
# not yet pushed; plus the working tree (tests/lib/changes.sh; KQ_CHANGED_BASE=<commit>
# to count from elsewhere). A green N1, N2 or N3 records the state it checked
# (refs/koloq/last-check, and refs/koloq/last-check-<level>). N1 and N2 build
# kqtc.kqs without its embedded documentation, which they do not read. Other
# arguments go to the native suite (stage names).
#
#   tests/run_checks.sh --targeted > checks.log 2>&1 &
#
# One part of an N3 split over several machines (tests/n3_parts.sh, the musl-arm64 CI): stage
# names run those stages of the native suite alone; --gate-only runs no stage of it;
# KQ_GATE_STEPS="<step> ..." the gate's steps this part makes (`form` the checks of form), and
# KQ_GATE_STEPS=none no gate at all.
#
# It ends with one line per verdict; the full outputs are above it. The exit status
# is 0 when both passed, 1 for a failure of the native suite, 2 of the gate, 3 of both.
#########################################################################################
set -o pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$HERE/.." && pwd)"
cd "$REPO" || exit 1
# shellcheck source=lib/machine.sh
. "$HERE/lib/machine.sh"

LEVEL=n3
SUITE_ARGS=()
# Stages named on the command line: such a run checks them alone, and records nothing.
NAMED=0
GATE_ONLY=0
for arg in "$@"; do
    case "$arg" in
        --gate-only) GATE_ONLY=1; NAMED=1 ;;
        --docs) LEVEL=d ;;
        --n0) LEVEL=n0 ;;
        --targeted) LEVEL=n1 ;;
        --step) LEVEL=n2 ;;
        *) SUITE_ARGS+=("$arg"); NAMED=1 ;;
    esac
done
export KQ_LEVEL="$LEVEL"
# D: the checks of form alone. What a document or a comment can break is a mark of history or a
# file left unlicensed; the build and the tests read neither.
if [ "$LEVEL" = d ]; then
    rc=0
    bash "$HERE/license/check_licenses.sh" || rc=2
    bash "$HERE/marks/check_marks.sh" || rc=2
    [ "$rc" -eq 0 ] && echo "=== D: licenses and marks PASSED ===" || echo "=== D: FAILED ==="
    exit "$rc"
fi
# N0: in the tree, without the snapshot (its copy and its stress binaries cost more than N0
# runs) and without recording a last check: N1 and N2 count from the last one they made.
if [ "$LEVEL" = n0 ]; then
    export KOLOQ_CHECKS_IN_SNAPSHOT=1
    if [ -z "${KQ_CHANGED_LIST:-}" ]; then
        . "$HERE/lib/changes.sh"
        export KQ_CHANGED_FROM=last-check
        changed_list="$(mktemp "${TMPDIR:-/tmp}/nxchanged.XXXXXX")"
        kq_changed_files "$REPO" >"$changed_list"
        export KQ_CHANGED_LIST="$changed_list"
        echo "=== level n0: $(grep -c "" "$KQ_CHANGED_LIST") file(s) changed since $(kq_change_base "$REPO" | cut -c1-12) ==="
    fi
fi
if [ "${KOLOQ_CHECKS_IN_SNAPSHOT:-}" != 1 ]; then
    # The state checked, recorded at the end when green (every level): a commit of the working
    # tree's tracked files, or HEAD when it is clean. Read here: the snapshot has no .git.
    KQ_CHECK_STATE="$(git -C "$REPO" stash create "koloq check" 2>/dev/null)"
    [ -n "$KQ_CHECK_STATE" ] || KQ_CHECK_STATE="$(git -C "$REPO" rev-parse HEAD)"
    export KQ_CHECK_STATE KQ_CHECK_REPO="$REPO"
    # A level that a green check of the same level or above passed on this very tree.
    tree="$(git -C "$REPO" rev-parse "$KQ_CHECK_STATE^{tree}")"
    passed_here() {
        local l
        for l in "$@"; do
            [ "$(git -C "$REPO" rev-parse -q --verify "refs/koloq/last-check-$l^{tree}" 2>/dev/null)" = "$tree" ] && return 0
        done
        return 1
    }
    if [ "${KQ_CHECK_FULL:-0}" != 1 ]; then
        if { [ "$LEVEL" = n2 ] && passed_here n2 n3; } || { [ "$LEVEL" = n3 ] && passed_here n3; }; then
            echo "=== level $LEVEL: a green check passed it on this very tree -- nothing to do (KQ_CHECK_FULL=1 runs it again) ==="
            exit 0
        fi
    fi
    [ "$LEVEL" = n1 ] && export KQ_CHANGED_FROM=last-check
    # The changes, read here: the snapshot has no .git.
    if [ "$LEVEL" != n3 ] && [ -z "${KQ_CHANGED_LIST:-}" ]; then
        . "$HERE/lib/changes.sh"
        changed_list="$(mktemp "${TMPDIR:-/tmp}/nxchanged.XXXXXX")"
        kq_changed_files "$REPO" >"$changed_list"
        echo "=== level $LEVEL: $(grep -c "" "$changed_list") file(s) changed since $(kq_change_base "$REPO" | cut -c1-12) ==="
        if [ "$LEVEL" = n2 ] && [ "${KQ_CHECK_FULL:-0}" != 1 ]; then
            # N2 after a green check: N1's part on the changes since it, N2's own on all.
            full_base="$(kq_change_base "$REPO")"
            last_base="$(KQ_CHANGED_FROM=last-check kq_change_base "$REPO")"
            if [ "$last_base" != "$full_base" ]; then
                delta_list="$(mktemp "${TMPDIR:-/tmp}/nxchanged.XXXXXX")"
                KQ_CHANGED_FROM=last-check kq_changed_files "$REPO" >"$delta_list"
                export KQ_N2_FULL_LIST="$changed_list"
                changed_list="$delta_list"
                echo "=== level n2: $(grep -c "" "$changed_list") of them since the last green check $(echo "$last_base" | cut -c1-12) ==="
            fi
        fi
        export KQ_CHANGED_LIST="$changed_list"
    fi
    # N3 after a green N2 on this tree: what that N2 did not run, given the changes it counted.
    if [ "$LEVEL" = n3 ] && [ "${KQ_CHECK_FULL:-0}" != 1 ] && passed_here n2; then
        . "$HERE/lib/changes.sh"
        done_list="$(mktemp "${TMPDIR:-/tmp}/nxchanged.XXXXXX")"
        kq_changed_files "$REPO" >"$done_list"
        export KQ_DONE_LIST="$done_list"
        echo "=== level n3 after a green N2 on this tree: what it did not run ($(grep -c "" "$done_list") file(s) changed since $(kq_change_base "$REPO" | cut -c1-12)) ==="
    fi
    # One check of this checkout at a time, and none while a build runs: its copy of the
    # tree is shared (build/env_lock.sh). Taken before the copy is resynchronised.
    . "$REPO/build/env_lock.sh"
    kq_check_lock "$REPO"
    # Removed if the snapshot fails; `exec` keeps it for the check that goes on.
    trap 'rm -rf "$KQ_CHECK_MARK"' EXIT
    . "$HERE/lib/snapshot.sh"
    export KOLOQ_CHECKS_IN_SNAPSHOT=1
    kq_snapshot_exec "$REPO" tests/run_checks.sh "$@"
fi

START=$SECONDS
WORK="$(mktemp -d "${TMPDIR:-/tmp}/nxchecks.XXXXXX")"
# This check's mark (taken before the snapshot, same process) goes with it.
trap 'rm -rf "$WORK" ${KQ_CHECK_MARK:+"$KQ_CHECK_MARK"}' EXIT
trap 'exit 130' INT
trap 'exit 143' TERM

if [ "$LEVEL" != n3 ]; then
    # N1 and N2 build kqtc.kqs without the documentation they do not read, and run the
    # stages the changes concern.
    export KQ_KQTC_DOCS=0
    SUITE_ARGS=(--changed ${SUITE_ARGS[@]+"${SUITE_ARGS[@]}"})
fi
# N3: every stage of the native suite, selfhost included.
[ "$LEVEL" = n3 ] && export KQ_SELFHOST=1
# The version every tool prints agrees with VERSION (build/version.sh is its only
# writer): a constant edited by hand fails the gate.
# The installed native tools must not be older than their sources: the stages that
# run them refuse them, after many minutes of the rest (build/kqc_choice.sh).
# Said at once, before anything runs.
if ! (source build/kqc_choice.sh && KOLOQ_KQC=native kqc_choose); then
    echo "=== the installed tools are older than their sources: run build/build.sh all first ==="
    exit 1
fi
echo "=== version: $(bash build/version.sh show) ==="
VERSION_OK=1
DEVENV_OK=1
LICENSES_OK=1
MARKS_OK=1
RELEASE_OK=1
SWEEPLINES_OK=1
SNAPSHOT_OK=1
STDMODULES_OK=1
# The checks of form -- the version constants, the development environment's script, every
# file licensed, no new mark of history, the release script on a stand-in origin and gh, how the
# gate reads a sweep's output, the order of the standard library's modules -- at N2 and N3 (and
# D): a commit cannot push past them,
# and N0 and N1 test what the code does.
# A part of a split N3 makes them when its KQ_GATE_STEPS names `form`.
FORM_HERE=1
if [ -n "${KQ_GATE_STEPS:-}" ]; then
    case " $KQ_GATE_STEPS " in *" form "*) ;; *) FORM_HERE=0 ;; esac
fi
if [ "$FORM_HERE" = 1 ] && { [ "$LEVEL" = n2 ] || { [ "$LEVEL" = n3 ] && [ -z "${KQ_DONE_LIST:-}" ]; }; }; then
    bash build/version.sh check || VERSION_OK=0
    bash tests/devenv/check_devenv.sh || DEVENV_OK=0
    bash tests/license/check_licenses.sh || LICENSES_OK=0
    bash tests/marks/check_marks.sh || MARKS_OK=0
    bash tests/release/check_release.sh || RELEASE_OK=0
    bash tests/gate/check_sweep_lines.sh || SWEEPLINES_OK=0
    bash tests/lib/check_snapshot.sh || SNAPSHOT_OK=0
    bash tests/build/check_stdlib_modules.sh || STDMODULES_OK=0
fi
# At N3 the gate runs side by side with the native suite: its steps read the C VM, the installed
# tools and their own builds, never what the suite makes, and a whole N3 took the sum of the
# two. The VM binaries both run are built first, once: the gate's make finds them up to date
# and never rewrites a file the suite is running. A machine of KQ_SMALL_MACHINE_CORES processors
# or fewer runs them one after the other, as N1 and N2 do: side by side, the stages that drive
# koloq-repl missed their time limits there. KQ_SERIAL_CHECKS=1 runs them one after the other
# anywhere, KQ_SERIAL_CHECKS=0 side by side anywhere.
GATE_PID=""
SERIAL_CHECKS="${KQ_SERIAL_CHECKS:-}"
if [ -z "$SERIAL_CHECKS" ]; then
    SERIAL_CHECKS=0
    [ "$(kq_cores)" -le "$KQ_SMALL_MACHINE_CORES" ] && SERIAL_CHECKS=1
fi
if [ "$LEVEL" = n3 ] && [ "$SERIAL_CHECKS" = 1 ]; then
    echo "=== the gate runs after the native suite ($(kq_cores) processors${KQ_SERIAL_CHECKS:+, KQ_SERIAL_CHECKS=$KQ_SERIAL_CHECKS}) ==="
fi
# A part with no gate, or with no native suite, has nothing to run side by side.
GATE_HERE=1
[ "${KQ_GATE_STEPS:-}" = none ] && GATE_HERE=0
[ "$GATE_ONLY" = 1 ] && SERIAL_CHECKS=1
[ "$GATE_HERE" = 0 ] && SERIAL_CHECKS=1
if [ "$LEVEL" = n3 ] && [ "$SERIAL_CHECKS" != 1 ]; then
    make -s -j8 -C vm bin/kqvm bin/kqvm-dbg >"$WORK/make-shared.log" 2>&1 ||
        echo "   (make -C vm bin/kqvm bin/kqvm-dbg: FAILED; the gate says why)"
    # Job control on while the gate starts: it gets a process group of its own, which an
    # interrupt kills whole, and its processes keep SIGINT (without job control a background
    # job's children ignore it, and the tests that interrupt a child fail).
    set -m
    (
        GATE_START=$SECONDS
        bash tests/run_verification.sh --level "$LEVEL" >"$WORK/gate.out" 2>&1
        echo "$((SECONDS - GATE_START))" >"$WORK/gate.seconds"
    ) &
    GATE_PID=$!
    set +m
    trap 'kill -- -"$GATE_PID" 2>/dev/null; exit 130' INT
    trap 'kill -- -"$GATE_PID" 2>/dev/null; exit 143' TERM
    echo "=== the gate runs side by side with the native suite; its output follows the suite's ==="
fi
echo "=== native suite ==="
# N3 runs every stage of the suite, N1 and N2 the changed ones.
if [ "$GATE_ONLY" = 1 ]; then
    echo "   (this part: no stage of the native suite -- --gate-only)"
    : >"$WORK/suite.out"
    SUITE=0
else
    bash toolchain/tests/run_tests.sh ${SUITE_ARGS[@]+"${SUITE_ARGS[@]}"} > "$WORK/suite.out" 2>&1
    SUITE=$?
fi
grep -a -E "MISMATCH|FAILED|PASSED|ko=[1-9]|pending|passed \\(tests/pkg|== changed|nothing the native|\\[time\\] total" "$WORK/suite.out"
# KOLOQ_SUITE_LOG=<absolute file>: keep the native suite's whole output there, green or not: a
# signing dossier reads every count of it, so a signed build cites the run that passed.
# Without it, the output is kept after every N3 (its stages' counts and durations are what a
# signature and an audit of the suite's duration read) and after a failure at any level (the
# lines above name what failed, not why; $WORK goes at exit, and a test that fails once under
# load cannot be diagnosed after the fact otherwise).
if [ -n "${KOLOQ_SUITE_LOG:-}" ]; then
    cp "$WORK/suite.out" "$KOLOQ_SUITE_LOG"
elif [ "$LEVEL" = n3 ] || [ "$SUITE" -ne 0 ]; then
    kept="${TMPDIR:-/tmp}/run_checks-native-suite-$LEVEL-$(date +%Y%m%d-%H%M%S).log"
    cp "$WORK/suite.out" "$kept" && echo "   native suite output kept: $kept"
fi
echo "   [time] native suite: $((SECONDS - START)) s"

if [ -n "$GATE_PID" ]; then
    wait "$GATE_PID"
    cat "$WORK/gate.out"
    echo "   [time] gate: $(cat "$WORK/gate.seconds" 2>/dev/null || echo '?') s (side by side with the native suite)"
elif [ "$GATE_HERE" = 0 ]; then
    echo "   (this part: no step of the gate -- KQ_GATE_STEPS=none)"
    : >"$WORK/gate.out"
else
    GATE_START=$SECONDS
    bash tests/run_verification.sh --level "$LEVEL" 2>&1 | tee "$WORK/gate.out"
    echo "   [time] gate: $((SECONDS - GATE_START)) s"
fi

echo "=== verdict ($((SECONDS - START)) s) ==="
if [ "$GATE_ONLY" = 1 ]; then echo "native suite: not in this part"
elif [ "$SUITE" -eq 0 ]; then echo "native suite: PASSED"; else echo "native suite: FAILED"; fi
# The gate prints counts next to what is expected: a line that does not hold
# its expected counts is what failed.
# A sweep's changed case ("  <id>: PASS -> FAULT") is a failure line too: it names what moved.
source "$HERE/lib/sweep.sh"
FAILURES="$KQ_GATE_FAILURES"
GATE=0
if grep -a -E -q "$FAILURES" "$WORK/gate.out"; then
    echo "gate: FAILED"
    grep -a -E "$FAILURES" "$WORK/gate.out"
    GATE=1
elif [ "$GATE_HERE" = 0 ]; then
    echo "gate: not in this part"
else
    echo "gate: no failure reported -- check the counts above against the expected ones"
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
if [ "$RELEASE_OK" -eq 0 ]; then
    echo "release: FAILED -- tests/release/check_release.sh names the case"
    GATE=1
fi
if [ "$SWEEPLINES_OK" -eq 0 ]; then
    echo "sweep lines: FAILED -- tests/gate/check_sweep_lines.sh names the case"
    GATE=1
fi
if [ "$SNAPSHOT_OK" -eq 0 ]; then
    echo "snapshot: FAILED -- tests/lib/check_snapshot.sh names the case"
    GATE=1
fi
if [ "$STDMODULES_OK" -eq 0 ]; then
    echo "stdlib modules: FAILED -- tests/build/check_stdlib_modules.sh names the case"
    GATE=1
fi
if [ "$MARKS_OK" -eq 0 ]; then
    echo "marks: FAILED -- a file has more marks than its baseline (tests/marks/check_marks.sh --list shows them)"
    GATE=1
fi
# The exit status says it too (CP-H8): it was always 0, and a check launched in the
# background, by a script or another session, read a failure as a success. 1 for a
# failure of the native suite, 2 of the gate, 3 of both. A count that differs from
# the expected one with no failure line is still for the reader to see.
RC=0
[ "$SUITE" -ne 0 ] && RC=1
[ "$GATE" -ne 0 ] && RC=$((RC + 2))
# Green: the next N1 and N2 count their changes from here, and the levels above know what
# this one ran on this tree (an N3 passes N2 too).
if [ "$RC" -eq 0 ] && [ "$NAMED" = 0 ] && [ -n "${KQ_CHECK_STATE:-}" ] && [ -n "${KQ_CHECK_REPO:-}" ]; then
    git -C "$KQ_CHECK_REPO" update-ref refs/koloq/last-check "$KQ_CHECK_STATE" &&
        git -C "$KQ_CHECK_REPO" update-ref "refs/koloq/last-check-$LEVEL" "$KQ_CHECK_STATE" &&
        { [ "$LEVEL" != n3 ] || git -C "$KQ_CHECK_REPO" update-ref refs/koloq/last-check-n2 "$KQ_CHECK_STATE"; } &&
        echo "=== recorded as the last check ($LEVEL): $(echo "$KQ_CHECK_STATE" | cut -c1-12) (the next N1 counts from it) ==="
fi
exit "$RC"
