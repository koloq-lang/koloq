#!/usr/bin/env bash
#########################################################################################
# Full verification pass
# ----------------------
#
# The gate every change to this repository is expected to clear before it is
# committed. It is ONE script on purpose: each of the steps below exists because
# something real slipped past the others.
#
#   1. C unit tests        -- rebuilt first (see the staleness note below)
#   2. Conformance sweep   -- release, GC-stress, sanitizer and compaction-stress
#                             runs, diffed against the baseline they share: every
#                             program of the language, the VM and the modules
#   3. DAP conformance     -- kqvm-dbg against its frozen sessions
#   3b. frozen references  -- the natives' catalog, the standard library's API indexes and
#                             its exported types' layouts, the rule the implicit modules
#                             evolve by (tests/frozen; also at N0)
#   3c. runtime schema     -- the base configuration schema against the VM's readers
#                             (tests/runtime_schema)
#   3d. perf               -- the toolchain's cost in instructions against tests/perf/reference.txt,
#                             +5 % at most per measure; N2 and N3
#   4. Release seams       -- the release kqvm unchanged by the debugger's hooks
#   5. Leaks               -- the VM's cases under leaks --atExit (macOS) or LeakSanitizer (Linux); N2 and N3
#   5b. WebAssembly        -- the VM built by Emscripten runs kqc.kqx under Node: what it compiles
#                             and runs matches the native VM (tests/wasm); N2 and N3, where emcc is
#   5c. playground         -- the playground's page in a headless Chrome: its examples print what
#                             the native VM prints (playground/check.sh); N2 and N3, where Chrome
#                             and emcc are
#   5d. terminal           -- shell.LineReader's keys typed in a pseudo-terminal with expect
#                             (tests/lang/modules/shell/run_tty.sh); N2 and N3, macOS and Linux,
#                             where expect is
#   6. ThreadSanitizer     -- the VM's cases, its language programs and the threaded
#                             modules on bin/kqvm_tsan (macOS and Linux; N3 only)
#   7. Modules off         -- the VM built with each module of kqvm_config.h off (N3 only)
#
# TWO STALENESS TRAPS, both hit for real, both now handled here rather than
# left to whoever runs this next:
#
#   - `vm/bin/test_*` are binaries. Running them as-is reports on
#     whatever was compiled last time -- on 2026-09-24 `bin/test_gc` was a day
#     older than `src/gc/gc.c`, so a green "ok=56 ko=0" was measuring a binary
#     that predated the change under test. `make test` has the dependencies;
#     this script always runs it first.
#
#   - `bin/kqvm_gcstress` and `bin/kqvm_asan` are ON-DEMAND Make targets: neither
#     `make` nor `make test` builds them, and the sweep only RUNS the path
#     it is handed. On 2026-09-25 the gcstress and asan sweeps therefore graded
#     binaries an hour older than the change under test and reported them
#     green. Caught only because a NEW conformance program came back FAULT
#     under both while passing release -- had a change regressed an EXISTING
#     program instead, nothing would have said so. This script builds all of
#     them (bin/kqvm_compactstress too) -- and `bin/kqvm` itself,
#     which the release sweep (step 2) runs: `make test` does not build it either, so a green gate
#     could grade a release binary older than the change under test.
#
# READ THE COUNTS, NOT JUST THE VERDICTS. Several steps report a pass/fail
# verdict alongside a count, and a silently SHRINKING count is the failure mode
# that has bitten this project more than once (a harness silent on success read
# two artifacts disappearing from its input as "0 mismatched").
# The expected counts at the time of writing are in the banner each step prints.
#
# Requires KOLOQ_STD_BIN and KOLOQ_STD_LIB (the koloq-env skill). Usage:
#
#   tests/run_verification.sh            # the full gate, level N3 (about 20 min idle)
#   tests/run_verification.sh --level n0 # N0, the compiler's quick check: the release sweep
#                                        # alone, when the compiler or the library changed
#   tests/run_verification.sh --level n1 # N1, targeted: the steps the changes concern
#   tests/run_verification.sh --level n2 # N2, a step: as N1 (run_checks.sh hands it the
#                                        # changes since the last green check)
#                                        # (the changes: tests/lib/changes.sh)
#   KQ_DONE_LIST=<file> ... (level n3)   # N3 after a green N2 on the same tree: the
#                                        # steps that N2 did not run for those changes
#   KQ_GATE_STEPS="1 2" ...              # these steps only (one part of an N3 split over
#                                        # several machines, tests/n3_parts.sh); --steps
#                                        # lists them
#   tests/run_verification.sh --quick    # debugger-only changes (about 1 min):
#                                        # builds kqvm + kqvm-dbg, runs the DAP
#                                        # conformance only. The full gate is
#                                        # still due whenever the VM itself
#                                        # changes, and at the end of a phase.
#########################################################################################

set -o pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$HERE/.." && pwd)"
cd "$REPO" || exit 1

# The steps of the gate, by the names KQ_GATE_STEPS takes: `form` (the checks of form that
# run_checks.sh runs at N2 and N3), then the numbered steps below. `--steps` prints them: the
# parts of an N3 split over several machines (tests/n3_parts.sh) are checked against them.
GATE_STEPS_ALL="form 1 2 3 3b 3c 3d 4 5 5b 5c 5d 6 7"
if [ "${1:-}" = "--steps" ]; then
    echo "$GATE_STEPS_ALL"
    exit 0
fi
# KQ_GATE_STEPS="<step> ...": the steps this run makes, the others left to another part of the
# same N3; unset, all of them. A name that is no step stops the gate: a step mistyped would
# leave the N3 without anyone seeing it.
if [ -n "${KQ_GATE_STEPS:-}" ]; then
    for wanted_step in $KQ_GATE_STEPS; do
        case " $GATE_STEPS_ALL " in
            *" $wanted_step "*) ;;
            *) echo "KQ_GATE_STEPS: FAILED: '$wanted_step' is no step of the gate ($GATE_STEPS_ALL)"; exit 2 ;;
        esac
    done
fi
# wanted <step>: this run makes the step (KQ_GATE_STEPS).
wanted() {
    [ -z "${KQ_GATE_STEPS:-}" ] && return 0
    case " $KQ_GATE_STEPS " in *" $1 "*) return 0 ;; esac
    return 1
}
# The line a step another part makes prints in its place.
elsewhere() {
    echo "   (this part: skipped -- another part of the N3 runs it; KQ_GATE_STEPS=$KQ_GATE_STEPS)"
}

if [ -z "${KOLOQ_STD_LIB:-}" ]; then
    echo "Error: the Koloq environment is not sourced." >&2
    echo "  KOLOQ_STD_BIN and KOLOQ_STD_LIB are needed (the koloq-env skill)" >&2
    exit 1
fi

# --snapshot: run the gate on a copy of the tree, so that the tree itself can
# keep changing while it runs (tests/lib/snapshot.sh).
if [ "${1:-}" = "--snapshot" ]; then
    shift
    # The changes, read here: the snapshot has no .git (tests/lib/changes.sh).
    if [ -z "${KQ_CHANGED_LIST:-}" ]; then
        . "$HERE/lib/changes.sh"
        changed_list="$(mktemp "${TMPDIR:-/tmp}/nxchanged.XXXXXX")"
        kq_changed_files "$REPO" >"$changed_list"
        export KQ_CHANGED_LIST="$changed_list"
    fi
    . "$HERE/lib/snapshot.sh"
    kq_snapshot_exec "$REPO" tests/run_verification.sh "$@"
fi

WORK="$(mktemp -d "${TMPDIR:-/tmp}/nxverify.XXXXXX")"
# A full disk fails a build or a sweep with messages that do not say so: say it first.
for room_dir in "$WORK" "$REPO"; do
    room_kb="$(df -Pk "$room_dir" 2>/dev/null | awk 'NR == 2 { print $4 }')"
    if [ -n "$room_kb" ] && [ "$room_kb" -lt 4194304 ]; then
        echo "  WARNING: $((room_kb / 1024)) MB free on the disk of $room_dir (4 GB wanted): a build or a sweep may fail for want of room (TMPDIR=<dir> moves the work)"
    fi
done
# make_kept <name> <make arguments...>: make, its output kept in the work directory, and its
# last lines shown when it fails: a failed build says why in the log of the gate.
make_kept() {
    local name="$1"
    shift
    if make "$@" >"$WORK/make-$name.log" 2>&1; then
        return 0
    fi
    echo "  (make $*: FAILED; its last lines:)"
    tail -n 25 "$WORK/make-$name.log" | sed 's/^/    | /'
    return 1
}
# KOLOQ_SWEEP_RESULTS=<absolute dir>: keep each sweep's koloq-sweep results there (rel.json,
# gc.json, asan.json, compact.json) and its whole output (sweep-*.out): the raw results a
# signing dossier attaches beside the counts of the run.
keep_sweeps() {
    [ -n "${KOLOQ_SWEEP_RESULTS:-}" ] || return 0
    mkdir -p "$KOLOQ_SWEEP_RESULTS" && cp "$WORK"/*.json "$WORK"/sweep-*.out "$KOLOQ_SWEEP_RESULTS"/ 2>/dev/null || true
}
trap 'keep_sweeps; rm -rf "$WORK"' EXIT

# --level n1|n2|n3: how much of the gate runs (see the header). n3, the default, is
# all of it; n1 and n2 run the steps the changed files concern (tests/lib/changes.sh).
LEVEL=n3
if [ "${1:-}" = "--level" ]; then
    LEVEL="${2:-n3}"
    shift 2
fi
case "$LEVEL" in n0|n1|n2|n3) ;; *) echo "Error: --level n0, n1, n2 or n3" >&2; exit 2 ;; esac
. "$HERE/lib/changes.sh"
AREAS=" all "
if [ "$LEVEL" != n3 ]; then
    AREAS=" $(kq_changed_files "$REPO" | kq_change_areas | tr '\n' ' ') "
    echo "=== level $LEVEL: changed areas:$AREAS==="
fi
# concerns <area>...: a change concerns one of the areas (always at n3, or for a
# change the mapping does not know).
concerns() {
    case "$AREAS" in *" all "*) return 0 ;; esac
    local a
    for a in "$@"; do
        case "$AREAS" in *" $a "*) return 0 ;; esac
        if [ "$a" = std ]; then
            case "$AREAS" in *" std:"*) return 0 ;; esac
        fi
    done
    return 1
}
# N3 after a green N2 on the same tree (KQ_DONE_LIST, the changes that N2 counted): the
# areas its gate covered. A step that N2 ran is not run again.
DONE_AREAS=""
if [ "$LEVEL" = n3 ] && [ -n "${KQ_DONE_LIST:-}" ]; then
    DONE_AREAS=" $(kq_change_areas <"$KQ_DONE_LIST" | tr '\n' ' ') "
    echo "=== N3 after a green N2 on this tree: the steps it did not run (its areas:$DONE_AREAS) ==="
fi
# due <area>...: the step these areas guard runs -- a change concerns it, and no green N2
# ran it on this tree.
due() {
    concerns "$@" || return 1
    [ -z "$DONE_AREAS" ] && return 0
    # concerns reads AREAS: the areas N2 counted (bash locals are seen by the callee).
    local AREAS="$DONE_AREAS"
    ! concerns "$@"
}
skipped() {
    if [ -n "$DONE_AREAS" ]; then
        echo "   (level $LEVEL: skipped -- run by the green N2 on this tree)"
    else
        echo "   (level $LEVEL: skipped -- $1)"
    fi
}

# The time each step takes, printed after it: where the gate's time goes is
# what decides which steps a quicker level may leave out.
STEP_START=$SECONDS
step_time() {
    echo "   [time] $1: $((SECONDS - STEP_START)) s"
    STEP_START=$SECONDS
}

if [ "${1:-}" = "--quick" ]; then
    echo "=== quick: build kqvm + kqvm-dbg, DAP conformance ==="
    make_kept quick -C vm bin/kqvm bin/kqvm-dbg || echo "  (kqvm/kqvm-dbg build: FAILED)"
    # kqvm-dbg against its frozen sessions (C2 harness port H4).
    dap_out="$(tests/dap/run_dap_sessions.sh 2>&1)"
    printf '%s\n' "$dap_out" | grep -v '^dap sessions:' | cut -c1-300 | head -80
    printf '%s\n' "$dap_out" | grep '^dap sessions:' | tail -1
    echo "                                 (expected: dap sessions: ok=83 ko=0)"
    echo "=== END (quick) ==="
    exit 0
fi

# The references a 1.x keeps (tests/frozen, spec 12.7): the natives' catalog and the API index
# of each library of the standard library, compared with what the tree offers.
frozen_references() {
    tests/frozen/check_frozen_references.sh "$KOLOQ_STD_LIB" "$KOLOQ_STD_BIN" 2>&1 | cut -c1-300 | tail -25
    echo "                                 (expected: 0 changed or removed)"
    # the layouts of the standard library's exported types, the VM's own offsets
    KOLOQ_C_VM="$PWD/vm/bin/kqvm" tests/frozen/check_layouts.sh "$KOLOQ_STD_LIB" "$KOLOQ_STD_BIN" 2>&1 | cut -c1-300 | tail -25
    echo "                                 (expected: the same layouts)"
    # the rule the implicit modules evolve by: no method another module gives the same type
    tests/frozen/check_implicit_extensions.sh "$KOLOQ_STD_LIB" "$KOLOQ_STD_BIN" 2>&1 | cut -c1-300 | tail -25
    echo "                                 (expected: 0 given twice, 0 outside the language's types, but the known ones)"
    step_time "frozen references"
}

# N0 (run_checks.sh --n0): the release sweep alone -- no C test, no stress sweep, no DAP, no
# seams. What the compiler changes shows in the programs it builds; the rest is N1's.
if [ "$LEVEL" = n0 ]; then
    echo "=== N0: the release sweep ==="
    if concerns c compiler stdcore std sweep; then
        make_kept kqvm -j8 -C vm bin/kqvm || { echo "  (bin/kqvm build: FAILED)"; exit 1; }
        lines="$("${KOLOQ_STD_BIN:-}/koloq-sweep" --build-dir "$WORK/swb" -o "$WORK/rel.json" 2>&1 | grep -E "^Total: |vs baseline|^  [^ ]+: [A-Z_a-z]+ -> " | cut -c1-240)"
        if [ -z "$lines" ]; then echo "release: FAILED: the sweep gave no result (koloq-sweep stopped)"; else echo "$lines" | sed "s/^/release: /"; fi
        step_time "sweep release"
        echo "                                 (expected: 0 change(s))"
    else
        skipped "neither the C VM, the compiler nor the standard library changed"
    fi
    echo "=== N0: the frozen references ==="
    if concerns compiler stdcore std frozen; then
        frozen_references
    else
        skipped "neither the compiler, the standard library nor the references changed"
    fi
    echo "=== END (N0) ==="
    exit 0
fi

echo "=== 1. C tests ==="
# The release binary the sweeps and the C-VM suites run, always (it is up to date in
# a second when nothing changed); the stress binaries when their sweeps run.
STRESS=0
wanted 2 && due c && STRESS=1
# Compaction stress: the heap compacted every 128 allocations at the next safepoint, so a
# pointer compaction fails to patch shows up as a changed program (its ASan variant,
# bin/kqvm_asan_compactstress, is on demand: too slow for every run). It also runs when
# the compiler or the standard library changed: a new form of emitted code meets the
# collector there first.
COMPACT=$STRESS
wanted 2 && due compiler stdcore std && COMPACT=1
# AddressSanitizer where the compiler can link it (the Makefile's probe): not on Alpine's
# aarch64, whose gcc has no libasan. There the ASan VM, its tests, its sweep and the leaks
# step (LeakSanitizer comes with ASan) are skipped, each saying so -- never counted as run.
HAVE_ASAN="$(make -s -C vm print-KQVM_HAVE_ASAN 2>/dev/null)"
ASAN_SKIP="SKIP (no libasan on this platform)"
# A VM that does not build stops the gate: every step below would run the binary
# left by an earlier build, and report its results as this tree's.
if [ "$STRESS" = 1 ] && [ "$HAVE_ASAN" != 1 ]; then
    VM_TARGETS="bin/kqvm bin/kqvm_gcstress bin/kqvm_compactstress"
elif [ "$STRESS" = 1 ]; then
    VM_TARGETS="bin/kqvm bin/kqvm_gcstress bin/kqvm_asan bin/kqvm_compactstress"
elif [ "$COMPACT" = 1 ]; then
    VM_TARGETS="bin/kqvm bin/kqvm_compactstress"
else
    VM_TARGETS="bin/kqvm"
fi
# shellcheck disable=SC2086
if ! make_kept vms -j8 -C vm $VM_TARGETS; then
    echo "  ($VM_TARGETS build: FAILED -- the gate stops here; make -C vm $VM_TARGETS shows why)"
    echo "=== END ==="
    exit 1
fi
if ! wanted 1; then
    elsewhere
elif due c; then
    make_kept ctests -j8 -C vm test || echo "  (C test build: FAILED)"
    ok=0; ko=0
    for b in vm/bin/test_*; do
        [ -x "$b" ] || continue
        if "$b" >/dev/null 2>&1; then ok=$((ok+1)); else ko=$((ko+1)); echo "  KO: $b"; fi
    done
    # the table of the natives the verifier knows (V-N1) is what the natives' sources give
    if ! vm/tools/gen_native_ids.sh --check >/dev/null 2>&1; then
        ko=$((ko+1)); echo "  KO: the native ids table: run vm/tools/gen_native_ids.sh"
    fi
    if [ "$HAVE_ASAN" = 1 ]; then
        echo "C tests ok=$ok ko=$ko            (expected: ok=41 ko=0)"
    else
        echo "asan: $ASAN_SKIP: test_vm_gc_asan, test_vm_objects_asan"
        echo "C tests ok=$ok ko=$ko            (expected: ok=38 ko=0, the two ASan tests skipped)"
    fi
else
    skipped "the C VM did not change"
fi
step_time "C tests"

# The release-seams check (it builds in directories of its own) runs in the background
# while the sweeps run here, and is reported in its place. Nothing below rebuilds a
# binary another step runs: `bin/kqvm` and its stress variants are built above, once.
GATE_START=$SECONDS
SEAMS_PID=""
if wanted 4 && due c; then
    bash vm/tools/check_release_seams.sh > "$WORK/seams.out" 2>&1 &
    SEAMS_PID=$!
fi

echo "=== 2. sweeps x4 (release / gcstress / asan / compactstress) ==="
if ! wanted 2; then
    elsewhere
elif due c compiler stdcore std sweep || [ "$STRESS" = 1 ]; then
# The sweeps run on koloq-sweep (its engine is kqtc.check), against
# vm/bench/sweep_baseline.json: the four builds agree on every program, so one
# baseline serves them all.
KQSWEEP="${KOLOQ_STD_BIN:-}/koloq-sweep"
if [ ! -x "$KQSWEEP" ]; then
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
if due c compiler stdcore std sweep; then
    run_sweep "release: " "$KQSWEEP" --build-dir "$WORK/swb" -o "$WORK/rel.json"
else
    skipped "release"
fi
step_time "sweep release"
# The instrumented VMs run several times slower than the release one, 8 at a
# time: 120 s each, not the release's 30 (a 30 s limit turned an 11 s ASan
# program into a TIMEOUT under load).
if [ "$STRESS" = 1 ]; then
run_sweep "gcstress:" "$KQSWEEP" --build-dir "$WORK/swb" --vm vm/bin/kqvm_gcstress --run-timeout 120 \
    -o "$WORK/gc.json"
step_time "sweep gcstress"
# LeakSanitizer is off here: the leaks step (5) runs the VM's cases with it. Over the whole
# sweep it would report what a test or a binding keeps on purpose (an FFI callback's record,
# which a C library may still hold; a test that leaves a database open).
if [ "$HAVE_ASAN" = 1 ]; then
    run_sweep "asan:    " "$KQSWEEP" --build-dir "$WORK/swb" --vm vm/bin/kqvm_asan --run-timeout 120 \
        --env ASAN_OPTIONS=detect_leaks=0 -o "$WORK/asan.json"
else
    echo "asan: $ASAN_SKIP"
fi
step_time "sweep asan"
# Compaction stress: the heap compacted every 128 allocations at the next safepoint, so
else
    skipped "gcstress, asan: the C VM did not change"
fi
if [ "$COMPACT" = 1 ]; then
run_sweep "compact: " "$KQSWEEP" --build-dir "$WORK/swb" --vm vm/bin/kqvm_compactstress --run-timeout 120 \
    -o "$WORK/compact.json"
step_time "sweep compactstress"
else
    skipped "compactstress: neither the C VM, the compiler nor the standard library changed"
fi
if [ "$STRESS" = 1 ] && [ "$HAVE_ASAN" != 1 ]; then
    echo "                                 (expected: 0 change(s) on the three run, asan skipped)"
else
    echo "                                 (expected: 0 change(s) on all four)"
fi
else
    skipped "neither the C VM, the compiler nor the standard library changed"
fi

echo "=== 3. DAP conformance (kqvm-dbg against its frozen sessions) ==="
# kqvm-dbg's DAP sessions, frozen and replayed by a Koloq runner
# (tests/dap/run_dap_sessions.sh, tests/dap/sessions), compared by content.
# Needs bin/kqvm-dbg, built by `make` (all).
# A FAILED build here used to print one line and carry on -- and the DAP tests
# then passed, against the previous kqvmdbg. That is this gate's own staleness
# trap (see the header): a green count measured on a binary that predates the
# change. Skip the tests instead of grading the wrong binary.
# The sessions check the compiler's debug information too.
if ! wanted 3; then
    elsewhere
elif ! due c dap compiler; then
    skipped "neither the C VM, the compiler nor the debugger sessions changed"
elif make_kept kqvm-dbg -C vm bin/kqvm-dbg; then
    # every failing session named (a `tail -20` hid the first of 12 failures: two lines
    # each), each line cut at 300 characters, then the count
    dap_out="$(tests/dap/run_dap_sessions.sh 2>&1)"
    printf '%s\n' "$dap_out" | grep -v '^dap sessions:' | cut -c1-300 | head -80
    printf '%s\n' "$dap_out" | grep '^dap sessions:' | tail -1
    echo "                                 (expected: dap sessions: ok=83 ko=0)"
else
    echo "  kqvm-dbg BUILD FAILED -- DAP conformance NOT RUN (it would have graded the"
    echo "  previous binary and reported it green). Rebuild it to see the error:"
    echo "      make -C vm bin/kqvm-dbg"
fi

step_time "DAP conformance"
echo "=== 3b. the frozen references (the natives' catalog, the standard library's API indexes and layouts) ==="
if ! wanted 3b; then
    elsewhere
elif due c compiler stdcore std frozen; then
    frozen_references
else
    skipped "neither the compiler, the standard library nor the references changed"
fi
echo "=== 3c. the base configuration schema against the VM (runtime.schema.toml, kqvm --descriptor-keys) ==="
if ! wanted 3c; then
    elsewhere
elif due runtimeschema; then
    KOLOQ_C_VM="$PWD/vm/bin/kqvm" tests/runtime_schema/check_runtime_schema.sh "$KOLOQ_STD_LIB" "$KOLOQ_STD_BIN" 2>&1 | cut -c1-300 | tail -25
    echo "                                 (expected: 0 difference(s))"
else
    skipped "neither the schema, its readers nor the step changed"
fi
step_time "runtime schema"
echo "=== 3d. perf (the toolchain's cost in instructions: kqc, koloq-repl, koloq-doc, koloq on tests/perf) ==="
# Each measure counted under koloq-prof run --instrument, compared with tests/perf/reference.txt: one
# more than 5 % over its reference fails the step, named. A count does not depend on the
# machine's load. N2 and N3 only (about 15 s); like the leaks step, at N2 it counts every
# change not pushed yet, for an N1 never runs it.
perf_due() {
    if [ "$LEVEL" = n2 ] && [ -n "${KQ_N2_FULL_LIST:-}" ] && [ -f "$KQ_N2_FULL_LIST" ]; then
        local AREAS=" $(kq_change_areas <"$KQ_N2_FULL_LIST" | tr '\n' ' ') "
        concerns compiler stdcore std native perf
        return
    fi
    due compiler stdcore std native perf
}
if ! wanted 3d; then
    elsewhere
elif [ "$LEVEL" = n0 ] || [ "$LEVEL" = n1 ]; then
    echo "   (level $LEVEL: skipped -- the perf step runs at N2 and N3)"
elif ! perf_due; then
    skipped "neither the compiler, the standard library, the tools nor the perf step changed"
else
    tests/perf/check_perf.sh "$KOLOQ_STD_LIB" "$KOLOQ_STD_BIN" 2>&1 | cut -c1-300 | tail -25
    echo "                                 (expected: 0 over +5 %)"
fi
step_time "perf"
echo "=== 4. release kqvm unchanged by the debug seams ==="
# The debug seams cost the release VM nothing, proved rather than assumed: kqvm rebuilt from a
# copy with every debug hook call site deleted must be byte-identical.
if ! wanted 4; then
    elsewhere
elif [ -n "$SEAMS_PID" ]; then
    wait "$SEAMS_PID"
    tail -1 "$WORK/seams.out"
    echo "                                 (expected: identical with and without the debug seams)"
else
    skipped "the C VM did not change"
fi
step_time "waiting for the release seams"

echo "=== 5. leaks (the cases of tests/vm/cases: leaks --atExit on macOS, LeakSanitizer on Linux) ==="
# Each process the cases start is read by leaks when it ends: a block nothing points to any
# more fails the step, named with its case and the function that allocated it, unless
# tests/vm/cases/leaks/allowed.txt accepts it. N2 and N3 only (about 35 s).
# It is N2's own step: no N1 runs it, so at N2 it counts every change not pushed yet
# (KQ_N2_FULL_LIST), not only those since the last green check -- an N1 that checked a change
# of the VM first would otherwise leave it never run under leaks.
leaks_due() {
    if [ "$LEVEL" = n2 ] && [ -n "${KQ_N2_FULL_LIST:-}" ] && [ -f "$KQ_N2_FULL_LIST" ]; then
        local AREAS=" $(kq_change_areas <"$KQ_N2_FULL_LIST" | tr '\n' ' ') "
        concerns c leaks
        return
    fi
    due c leaks
}
if ! wanted 5; then
    elsewhere
elif [ "$LEVEL" = n0 ] || [ "$LEVEL" = n1 ]; then
    echo "   (level $LEVEL: skipped -- the leaks step runs at N2 and N3)"
elif ! leaks_due; then
    skipped "neither the C VM, its cases nor the leaks step changed"
else
    if [ "$(uname -s)" = Linux ] && [ "$HAVE_ASAN" != 1 ]; then
        echo "leaks: $ASAN_SKIP: LeakSanitizer comes with it"
    else
        if [ "$(uname -s)" = Linux ]; then
            make_kept asan -j8 -C vm bin/kqvm_asan || echo "  (bin/kqvm_asan build: FAILED)"
        fi
        tests/vm/cases/leaks/run.sh "$WORK/leaks" | cut -c1-300
        echo "                                 (expected: 0 leak(s), 0 run(s) with no report, and no case named before it)"
    fi
fi
step_time "leaks"

echo "=== 5b. wasm (the VM built for WebAssembly: kqc.kqx on it under Node, against the native VM) ==="
# Each program of tests/wasm/programs compiled by kqc.kqx on the WebAssembly VM must give the
# .kqx the native kqc gives, byte for byte, then run as on the native VM (tests/wasm/run.sh).
# N2 and N3 only (a few seconds once built); where Emscripten is absent (emcc on PATH, or
# KQ_EMSDK) it says it is skipped. Like the leaks step, at N2 it counts every change not pushed.
wasm_due() {
    if [ "$LEVEL" = n2 ] && [ -n "${KQ_N2_FULL_LIST:-}" ] && [ -f "$KQ_N2_FULL_LIST" ]; then
        local AREAS=" $(kq_change_areas <"$KQ_N2_FULL_LIST" | tr '\n' ' ') "
        concerns c compiler stdcore std wasm
        return
    fi
    due c compiler stdcore std wasm
}
if ! wanted 5b; then
    elsewhere
elif [ "$LEVEL" = n0 ] || [ "$LEVEL" = n1 ]; then
    echo "   (level $LEVEL: skipped -- the wasm step runs at N2 and N3)"
elif ! wasm_due; then
    skipped "neither the C VM, the compiler, the standard library nor the wasm step changed"
else
    tests/wasm/run.sh "$WORK/wasm" 2>&1 | cut -c1-300 | tail -25
    echo "                                 (expected: 0 that differ)"
fi
step_time "wasm"

echo "=== 5c. playground (the page in a headless Chrome: its examples, a compile error, Stop) ==="
# The site assembled and served with its isolation headers, each example compiled and run in
# the page against the native VM's output (playground/check.sh). N2 and N3 only; where Chrome,
# Emscripten or Node is absent it says it is skipped. At N2 it counts every change not pushed.
playground_due() {
    if [ "$LEVEL" = n2 ] && [ -n "${KQ_N2_FULL_LIST:-}" ] && [ -f "$KQ_N2_FULL_LIST" ]; then
        local AREAS=" $(kq_change_areas <"$KQ_N2_FULL_LIST" | tr '\n' ' ') "
        concerns c compiler stdcore std wasm playground
        return
    fi
    due c compiler stdcore std wasm playground
}
if ! wanted 5c; then
    elsewhere
elif [ "$LEVEL" = n0 ] || [ "$LEVEL" = n1 ]; then
    echo "   (level $LEVEL: skipped -- the playground step runs at N2 and N3)"
elif ! playground_due; then
    skipped "neither the C VM, the compiler, the standard library nor the playground changed"
else
    playground/check.sh "$WORK/playground" 2>&1 | cut -c1-300 | tail -25
    echo "                                 (expected: 0 that differ)"
fi
step_time "playground"

echo "=== 5d. terminal (shell.LineReader's keys typed in a pseudo-terminal by expect) ==="
# The sweeps give their programs no terminal: tests/lang/modules/shell/run_tty.sh runs a program
# in one and types the keys. A case that fails fails the step, named by the script. N2 and N3
# only (a few seconds); macOS and Linux. Without expect it says it is skipped. At N2 it counts
# every change not pushed.
tty_due() {
    if [ "$LEVEL" = n2 ] && [ -n "${KQ_N2_FULL_LIST:-}" ] && [ -f "$KQ_N2_FULL_LIST" ]; then
        local AREAS=" $(kq_change_areas <"$KQ_N2_FULL_LIST" | tr '\n' ' ') "
        concerns c compiler std:shell std:term
        return
    fi
    due c compiler std:shell std:term
}
if ! wanted 5d; then
    elsewhere
elif [ "$LEVEL" = n0 ] || [ "$LEVEL" = n1 ]; then
    echo "   (level $LEVEL: skipped -- the terminal step runs at N2 and N3)"
elif ! tty_due; then
    skipped "neither the C VM, the compiler, std/shell, std/term nor the terminal cases changed"
elif ! command -v expect >/dev/null 2>&1; then
    echo "   tty: skipped: expect not installed"
else
    if tests/lang/modules/shell/run_tty.sh >"$WORK/tty.out" 2>&1; then
        tail -3 "$WORK/tty.out" | cut -c1-300
    else
        grep -a -E "FAIL|run_tty" "$WORK/tty.out" | cut -c1-300 | tail -10
        echo "   tty: FAILED -- the case above (tests/lang/modules/shell/run_tty.sh)"
    fi
    echo "                                 (expected: every case passed)"
fi
step_time "terminal"

echo "=== 6. tsan (the VM's cases, vm/lang, the threaded modules and the DAP sessions) ==="
# A data race fails the step, named with its case and the place TSan gives, and so does a case
# whose result differs under kqvm_tsan (tests/vm/tsan/run.sh). N3 only (about 45 s): neither N1
# nor N2 runs it, so every N3 does, after a green N2 too. macOS and Linux: the Windows gate
# has no ThreadSanitizer.
if ! wanted 6; then
    elsewhere
elif [ "$LEVEL" != n3 ]; then
    echo "   (level $LEVEL: skipped -- the tsan step runs at N3)"
else
    tests/vm/tsan/run.sh "$WORK/tsan" | cut -c1-300
    echo "                                 (expected: 0 race(s), 0 case(s) that differ)"
fi
step_time "tsan"

echo "=== 7. the VM with each module off (tests/vm/modules/run.sh) ==="
# Each module of kqvm_config.h off, one at a time, in a copy of vm: a module whose absence
# breaks the build of the rest fails the step. N3 only (about 2 minutes on 8 cores, the builds
# side by side); the measures of a signature build the same VMs.
if ! wanted 7; then
    elsewhere
elif [ "$LEVEL" != n3 ]; then
    echo "   (level $LEVEL: skipped -- the modules step runs at N3)"
else
    tests/vm/modules/run.sh "$WORK/modules" | cut -c1-300
    echo "                                 (expected: every module builds)"
fi
step_time "modules off"

echo "   [time] total: $((SECONDS - GATE_START + 0)) s after the C tests"
echo "=== END ==="
