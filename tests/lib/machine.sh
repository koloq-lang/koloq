# Copyright (c) 2026 Koloq contributors
# SPDX-License-Identifier: MIT OR Apache-2.0
# Sourced by tests/run_checks.sh and toolchain/tests/run_tests.sh: what the machine gives the
# checks to run side by side.

# nx_cores: the machine's logical processors (macOS, Linux, Git Bash under Windows); 4 when
# none of the ways to ask answers.
nx_cores() {
    local n
    n="$(sysctl -n hw.ncpu 2>/dev/null || nproc 2>/dev/null || echo "${NUMBER_OF_PROCESSORS:-}")"
    case "$n" in
        ''|*[!0-9]*|0) echo 4 ;;
        *) echo "$n" ;;
    esac
}

# Up to this many processors, a machine runs the checks with less side by side: the gate after
# the native suite at N3, and the suite's stages in fewer lanes. Together they made the stages
# that drive koloq-repl miss their time limits on an 8-processor Mac and a 4-processor runner, each
# passing when replayed alone.
KQ_SMALL_MACHINE_CORES=8
