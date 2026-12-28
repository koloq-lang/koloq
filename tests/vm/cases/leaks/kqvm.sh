#!/usr/bin/env bash
# The VM under `leaks --atExit`, for run.sh: koloq-sweep runs it in place of kqvm.
#
# The program's output passes through; leaks' report, which follows it on the same
# output, goes to a file of KQ_LEAKS_DIR with the command line and the working directory
# that name the case. The exit status is leaks' (0, or 1 when the process leaked), not the
# program's: the step reads the reports, never koloq-sweep's verdict.
#
# A run that has not ended after KQ_LEAKS_HANG_AFTER seconds (150 by default; the step gives a
# case 300) writes into its report, as `hang:` lines, what is still running under leaks: each
# process (state, age, command), its stack (`sample`) and its open descriptors (`lsof`). run.sh
# prints them under the case's FAILED line: whether the program, leaks, or a process of
# theirs did not end, and where it waits.
real="${KQ_LEAKS_KQVM:?KQ_LEAKS_KQVM: the VM to run}"
dir="${KQ_LEAKS_DIR:?KQ_LEAKS_DIR: where the reports go}"
report="$(mktemp "$dir/run.XXXXXX")"
# not a run.* name: run.sh reads those as reports, and a killed run leaves this file
out="$dir/out.${report##*.}"
{ echo "argv: $*"; echo "cwd: $PWD"; } > "$report"

# hang <pid>: the processes under <pid> (itself included), each with its stack and descriptors
hang() {
    local top="$1" p
    echo "hang: after ${KQ_LEAKS_HANG_AFTER:-150} s, leaks (pid $top) has not ended; under it:"
    local tree
    tree="$(ps -A -o pid=,ppid= | awk -v top="$top" '
        { parent[$1] = $2; order[NR] = $1 }
        END {
            keep[top] = 1; print top
            for (changed = 1; changed; ) {
                changed = 0
                for (i = 1; i <= NR; i++) {
                    p = order[i]
                    if (!(p in keep) && (parent[p] in keep)) { keep[p] = 1; print p; changed = 1 }
                }
            }
        }')"
    for p in $tree; do
        ps -o pid=,ppid=,stat=,etime=,command= -p "$p" | sed 's/^/hang: ps: /'
    done
    for p in $tree; do
        echo "hang: sample of $p:"
        sample "$p" 1 2>&1 | awk '/^Call graph:/ { on = 1 } /^Total number in stack/ { on = 0 } on' \
            | head -60 | sed 's/^/hang:   /'
        echo "hang: descriptors of $p:"
        lsof -p "$p" 2>/dev/null | awk '$4 ~ /^[0-9]/' | head -20 | sed 's/^/hang:   /'
    done
}

# MallocStackLogging, which leaks turns on, says so on the error output: not the program's.
# Its standard input given explicitly: a command put in the background gets /dev/null.
leaks --atExit -- "$real" "$@" <&0 > "$out" 2> >(grep -v "MallocStackLogging" >&2) &
pid=$!
# the watch holds none of the outputs, which koloq-sweep reads to their end
(
    trap 'kill "$nap" 2>/dev/null; exit 0' TERM
    sleep "${KQ_LEAKS_HANG_AFTER:-150}" &
    nap=$!
    wait "$nap"
    kill -0 "$pid" 2>/dev/null && hang "$pid" >> "$report"
) < /dev/null > /dev/null 2>&1 &
watch=$!
wait "$pid"
status=$?
kill "$watch" 2>/dev/null
# The report starts at leaks' "Process:" header, after the program's own output -- on the
# same line when the program's last line has no end (os.exit after io.print("exiting")): the
# line is cut there, its start the program's, written as it was.
awk -v r="$report" '
    found { print >> r; next }
    match($0, /Process: +kqvm \[/) {
        found = 1
        printf "%s", substr($0, 1, RSTART - 1)
        print substr($0, RSTART) >> r
        next
    }
    { print }' "$out"
rm -f "$out"
exit $status
