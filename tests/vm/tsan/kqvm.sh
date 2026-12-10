#!/usr/bin/env bash
# The VM under ThreadSanitizer, for run.sh: koloq-sweep runs it in place of nvm.
#
# TSan writes its reports to files of KQ_TSAN_DIR (log_path, one per process), beside a
# header with the command line and the working directory that name the case. exitcode=0:
# the program's output and exit status are its own, so koloq-sweep's verdict still compares
# them; the step reads the reports for the races.
real="${KQ_TSAN_NVM:?KQ_TSAN_NVM: the VM to run}"
dir="${KQ_TSAN_DIR:?KQ_TSAN_DIR: where the reports go}"
report="$(mktemp "$dir/run.XXXXXX")"
{ echo "argv: $*"; echo "cwd: $PWD"; } > "$report"
# a program skip.txt names runs on the release VM (KQ_TSAN_PLAIN_NVM)
for a in "$@"; do
    case "$a" in *.kqx)
        name="$(basename "$a" .kqx)"
        if grep -qx "$name" "$(dirname "$0")/skip.txt"; then
            echo "skipped: $name" >> "$report"
            exec "${KQ_TSAN_PLAIN_NVM:?KQ_TSAN_PLAIN_NVM: the release VM}" "$@"
        fi
        break ;;
    esac
done
TSAN_OPTIONS="exitcode=0 halt_on_error=0 abort_on_error=0 log_path=$report.log" exec "$real" "$@"
