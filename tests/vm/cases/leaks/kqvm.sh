#!/usr/bin/env bash
# The VM under `leaks --atExit`, for run.sh: koloq-sweep runs it in place of kqvm.
#
# The program's output passes through; leaks' report, which follows it on the same
# output, goes to a file of KQ_LEAKS_DIR with the command line and the working directory
# that name the case. The exit status is leaks' (0, or 1 when the process leaked), not the
# program's: the step reads the reports, never koloq-sweep's verdict.
real="${KQ_LEAKS_KQVM:?KQ_LEAKS_KQVM: the VM to run}"
dir="${KQ_LEAKS_DIR:?KQ_LEAKS_DIR: where the reports go}"
report="$(mktemp "$dir/run.XXXXXX")"
# not a run.* name: run.sh reads those as reports, and a killed run leaves this file
out="$dir/out.${report##*.}"
{ echo "argv: $*"; echo "cwd: $PWD"; } > "$report"
# MallocStackLogging, which leaks turns on, says so on the error output: not the program's
leaks --atExit -- "$real" "$@" > "$out" 2> >(grep -v "MallocStackLogging" >&2)
status=$?
# the report starts at leaks' "Process:" header, after the program's own output
awk -v r="$report" 'found || /^Process: +kqvm \[/ { found = 1; print >> r; next } { print }' "$out"
rm -f "$out"
exit $status
