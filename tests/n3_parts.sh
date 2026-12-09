#!/usr/bin/env bash
# Copyright (c) 2026 Koloq contributors
# SPDX-License-Identifier: MIT OR Apache-2.0
#########################################################################################
# The parts of an N3 split over several machines
# ----------------------------------------------
#
# A runner of 4 processors takes some 45 minutes over a whole N3 (tests/run_checks.sh); four
# runners side by side, each with a part, take the longest part's time. The parts, from the
# native suite's stages (toolchain/tests/run_tests.sh --list) and the gate's steps
# (tests/run_verification.sh --steps):
#
#   a  the native suite's two longest stages, selfhost and pkgcli
#   b  every other stage of the native suite
#   c  the gate's C tests and sweeps (1, 2)
#   d  every other step of the gate, the checks of form among them
#
# b and d are what a and c leave: a stage or a step added later falls in one of them, and no
# N3 leaves it out without saying so.
#
#   tests/n3_parts.sh <part>     the part's two lines: `suite='<stages>'` or `suite=none`,
#                                `gate='<steps>'` or `gate=none` (for eval)
#   tests/n3_parts.sh --command <part>
#                                the command that runs the part
#   tests/n3_parts.sh --check    every stage and every step in exactly one part, every name
#                                one the suite or the gate knows (status 1 otherwise)
#########################################################################################

set -uo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$HERE/.." && pwd)"
cd "$REPO" || exit 1

PART_A_STAGES="selfhost pkgcli"
PART_C_STEPS="1 2"

all_stages() {
    bash toolchain/tests/run_tests.sh --list | awk '{ print $1 }' | tr '\n' ' '
}

all_steps() {
    bash tests/run_verification.sh --steps
}

# minus <all> <taken>: the words of <all> that <taken> does not hold, in order.
minus() {
    local w out=""
    for w in $1; do
        case " $2 " in *" $w "*) ;; *) out="$out $w" ;; esac
    done
    echo "${out# }"
}

part_lines() {
    case "$1" in
        a) echo "suite='$PART_A_STAGES'"; echo "gate=none" ;;
        b) echo "suite='$(minus "$(all_stages)" "$PART_A_STAGES")'"; echo "gate=none" ;;
        c) echo "suite=none"; echo "gate='$PART_C_STEPS'" ;;
        d) echo "suite=none"; echo "gate='$(minus "$(all_steps)" "$PART_C_STEPS")'" ;;
        *) echo "n3_parts.sh: no part '$1' (a, b, c or d)" >&2; return 2 ;;
    esac
}

case "${1:-}" in
    --check)
        stages=" $(all_stages) "
        steps=" $(all_steps) "
        rc=0
        for w in $PART_A_STAGES; do
            case "$stages" in *" $w "*) ;; *) echo "n3 parts: FAILED: part a names '$w', no stage of the native suite"; rc=1 ;; esac
        done
        for w in $PART_C_STEPS; do
            case "$steps" in *" $w "*) ;; *) echo "n3 parts: FAILED: part c names '$w', no step of the gate"; rc=1 ;; esac
        done
        # The union of the parts, each name counted: once each, nothing missing.
        covered_stages=""
        covered_steps=""
        for p in a b c d; do
            eval "$(part_lines "$p")"
            # shellcheck disable=SC2154
            [ "$suite" != none ] && covered_stages="$covered_stages $suite"
            # shellcheck disable=SC2154
            [ "$gate" != none ] && covered_steps="$covered_steps $gate"
        done
        for w in $stages; do
            n="$(echo "$covered_stages" | tr ' ' '\n' | grep -cx -- "$w")"
            [ "$n" = 1 ] || { echo "n3 parts: FAILED: the stage '$w' is in $n part(s)"; rc=1; }
        done
        for w in $steps; do
            n="$(echo "$covered_steps" | tr ' ' '\n' | grep -cx -- "$w")"
            [ "$n" = 1 ] || { echo "n3 parts: FAILED: the gate's step '$w' is in $n part(s)"; rc=1; }
        done
        [ "$rc" = 0 ] && echo "n3 parts: $(echo $stages | wc -w | tr -d ' ') stages and $(echo $steps | wc -w | tr -d ' ') steps, each in one part of four"
        exit "$rc"
        ;;
    --command)
        eval "$(part_lines "${2:-}")" || exit 2
        if [ "$suite" = none ]; then
            echo "KQ_GATE_STEPS=\"$gate\" tests/run_checks.sh --gate-only"
        else
            echo "KQ_GATE_STEPS=none tests/run_checks.sh $suite"
        fi
        ;;
    "")
        echo "usage: tests/n3_parts.sh <part> | --command <part> | --check" >&2
        exit 2
        ;;
    *)
        part_lines "$1"
        ;;
esac
