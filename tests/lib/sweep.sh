# Copyright (c) 2026 Koloq contributors
# SPDX-License-Identifier: MIT OR Apache-2.0
# Sourced by tests/run_verification.sh and tests/run_verification_windows.sh: how the gate
# reads the output of a koloq-sweep run; and by tests/run_checks.sh and
# tests/run_checks_windows.sh: the pattern their verdict finds a failure of the gate by.
# tests/gate/check_sweep_lines.sh is their check.

# KQ_GATE_FAILURES: a line of the gate's output that matches it is a failure (the verdict
# "gate: FAILED"). In one place, read by both verdicts and by the check.
KQ_GATE_FAILURES='KO|FAILED|ko=[1-9]|[1-9][0-9]* change\(s\)|DIFFERS|: [A-Z_]+ -> [A-Z_]+'

# kq_sweep_lines <label> <file>: the lines the gate shows of a sweep's whole output (<file>,
# its standard output and error), each after <label>, and a FAILED line for each line the
# sweep must give and did not:
#   Total: <n>                                      the cases run
#   PASS: <n>                                       those that passed
#   === vs baseline <file>: <n> change(s) ===       the comparison with the baseline
# A sweep that stopped, or an output the gate could not read, gives no such line: it compared
# nothing, which must not read as "no failure reported".
#
# The output is read as bytes (LC_ALL=C, grep -a), never as text. A sweep reports what the
# programs it runs print (the detail of a change), and one such byte is enough for grep to take
# the whole stream for a binary file: under Windows, a NUL in it made grep print "binary file
# matches" in place of the lines vs baseline and of the changes, and the gate concluded "no
# failure reported". Normalizing the sweep's output to UTF-8 would not cover it: a NUL is valid
# UTF-8, and the gate must read whatever a sweep prints, a koloq-sweep of today or a broken one.
# A NUL is shown as \0 and a CR at the end of a line dropped; a NUL anywhere is told, with the
# lines that hold it, as the start of a diagnosis.
# Only what every sed and tr read (macOS's BSD sed, busybox, Git Bash's GNU sed): BSD sed knows
# neither \x00 nor \r: under macOS, sed 's/\x00/' left the gate nothing to read. tr turns a NUL
# into SOH, then sed replaces that byte and the CR, both given as themselves.
kq_sweep_lines() {
    local label="$1" file="$2" text shown nuls soh cr
    soh="$(printf '\001')"
    cr="$(printf '\r')"
    text="$(LC_ALL=C tr '\000' '\001' 2>/dev/null < "$file" | LC_ALL=C sed -e "s/$soh/\\\\0/g" -e "s/$cr\$//")"
    shown="$(printf '%s\n' "$text" | LC_ALL=C grep -a -E "^Total: |^  PASS: [0-9]+$|vs baseline|^  [^ ]+: [A-Z_a-z]+ -> " | LC_ALL=C cut -c1-240)"
    if [ -z "$shown" ]; then
        echo "$label FAILED: the sweep gave no result (koloq-sweep stopped, or its output is unreadable)"
        printf '%s\n' "$text" | tail -5 | LC_ALL=C cut -c1-200 | sed "s/^/$label   | /"
        return 0
    fi
    printf '%s\n' "$shown" | sed "s/^/$label /"
    LC_ALL=C grep -a -q -E "^Total: [0-9]+$" <<<"$shown" ||
        echo "$label FAILED: no line 'Total: <n>' in the sweep's output"
    LC_ALL=C grep -a -q -E "^  PASS: [0-9]+$" <<<"$shown" ||
        echo "$label FAILED: no line 'PASS: <n>' in the sweep's output"
    LC_ALL=C grep -a -q -E "^=== vs baseline .*: [0-9]+ change\(s\) ===$" <<<"$shown" ||
        echo "$label FAILED: no line 'vs baseline' in the sweep's output: it compared nothing"
    nuls="$(LC_ALL=C tr -cd '\000' < "$file" | wc -c | tr -d ' ')"
    if [ "${nuls:-0}" -gt 0 ]; then
        echo "$label   note: $nuls NUL byte(s) in the sweep's output, shown as \\0; in:"
        printf '%s\n' "$text" | LC_ALL=C grep -a -F '\0' | head -5 | LC_ALL=C cut -c1-200 | sed "s/^/$label   | /"
    fi
    return 0
}
