#!/usr/bin/env bash
# Copyright (c) 2026 Koloq contributors
# SPDX-License-Identifier: MIT OR Apache-2.0
#########################################################################################
# `shell.LineReader` at a terminal: tty/editor.kq run in a pseudo-terminal, its keys typed by
# `expect`. The sweeps give their programs no terminal, so the keys of the editor (Ctrl-D,
# Ctrl-R and what they share the line with) are checked here.
#
# Usage: tests/lang/modules/shell/run_tty.sh   (the gate runs it at N2 and N3: tests/run_verification.sh, step 5d)
# Requires KOLOQ_STD_BIN and KOLOQ_STD_LIB (a built toolchain), and `expect` on PATH.
#########################################################################################

set -u -o pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
: "${KOLOQ_STD_BIN:?KOLOQ_STD_BIN is not set (the koloq-env skill)}"
: "${KOLOQ_STD_LIB:?KOLOQ_STD_LIB is not set (the koloq-env skill)}"
command -v expect >/dev/null 2>&1 || { echo "run_tty: no expect on PATH" >&2; exit 2; }

WORK="$(mktemp -d "${TMPDIR:-/tmp}/koloq_tty.XXXXXX")"
trap 'rm -rf "$WORK"' EXIT

"$KOLOQ_STD_BIN/kqc" "$HERE/tty/editor.kq" -d "$WORK" --kqx editor >"$WORK/build.log" 2>&1 \
    || { cat "$WORK/build.log" >&2; echo "run_tty: editor.kq did not compile" >&2; exit 1; }

cat >"$WORK/keys.exp" <<'TCL'
set timeout 10
set kqvm [lindex $argv 0]
set program [lindex $argv 1]
set count 0

# The keys, by the bytes a terminal sends.
set CTRL_D \004
set CTRL_G \007
set CTRL_R \022
set ENTER \r
set BACKSPACE \177
set ESC \033
set UP \033\[A
set LEFT \033\[D
set HOME \033\[H

proc wait_for {text} {
    global name
    expect {
        -ex $text {}
        timeout { puts "\nFAIL $name: no '$text'"; exit 1 }
        eof { puts "\nFAIL $name: the program ended before '$text'"; exit 1 }
    }
}
# Types `keys` at a new prompt, then Enter: the reader returns `line`.
proc returns {case keys line} {
    global name count ENTER
    set name $case
    wait_for "> "
    send -- $keys
    send -- $ENTER
    wait_for "line=\[$line\]"
    incr count
}

log_user 0
spawn $kqvm $program

returns "Ctrl-D deletes under the cursor" "abc$LEFT$LEFT$CTRL_D" "ac"
returns "Ctrl-D does nothing at the end of a line" "ab$CTRL_D" "ab"
returns "Ctrl-D at the start of a line that is not empty" "ab$HOME$CTRL_D" "b"

returns "Ctrl-R finds the newest match" "${CTRL_R}git" "git log"
returns "Ctrl-R again goes to an older one" "${CTRL_R}git$CTRL_R" "git status"
returns "Ctrl-R looks anywhere in a command" "${CTRL_R}build" "make build"
returns "Backspace shortens the text searched" "${CTRL_R}makx${BACKSPACE}e t" "make test"
returns "Ctrl-R past the oldest match keeps it" "${CTRL_R}build$CTRL_R" "make build"
returns "an arrow keeps the line found, to be edited" "${CTRL_R}status${LEFT}X" "git statuXs"
returns "Up goes on from the entry found" "${CTRL_R}status$UP" "make build"
returns "Ctrl-G gives the line and the cursor back" "xy$LEFT${CTRL_R}git${CTRL_G}z" "xzy"
returns "a search that finds nothing leaves the line" "q${CTRL_R}zzz" "q"
returns "Ctrl-D keeps the line found and deletes in it" "${CTRL_R}log$LEFT$CTRL_D" "git lo"

# A lone Escape is one only when nothing follows it at once.
set name "Escape gives the line back"
wait_for "> "
send -- "xy${CTRL_R}git"
wait_for "`git': git log"
send -- $ESC
sleep 0.5
send -- "z$ENTER"
wait_for "line=\[xyz\]"
incr count

set name "a search that fails says so"
wait_for "> "
send -- "${CTRL_R}gitz"
wait_for "(failed reverse-i-search)`gitz': git log"
send -- "$CTRL_G$ENTER"
wait_for "line=\[\]"
incr count

set name "Ctrl-D on an empty continuation line"
wait_for "> "
send -- "say ($ENTER"
wait_for "... "
send -- $CTRL_D
wait_for "line=\[say (\]"
incr count

set name "Ctrl-D in a continuation line"
wait_for "> "
send -- "f($ENTER"
wait_for "... "
send -- "ab$LEFT$CTRL_D)$ENTER"
wait_for "line=\[f(/a)\]"
incr count

set name "Ctrl-D on an empty line ends the input"
wait_for "> "
send -- $CTRL_D
wait_for "ended 0"
expect eof
incr count

# Shell.run ends at Ctrl-D with the status of its last command.
spawn $kqvm $program shell
set name "Ctrl-D leaves the shell"
wait_for "$ "
send -- "no_such_command_xyz$ENTER"
wait_for "command not found"
wait_for "$ "
send -- $CTRL_D
wait_for "ended 127"
expect eof
incr count

puts "run_tty: $count case(s) passed"
TCL

# a fixed size and a plain terminal, whatever the caller's
COLUMNS=80 LINES=24 TERM=xterm expect -f "$WORK/keys.exp" "$KOLOQ_STD_BIN/kqvm" "$WORK/editor.kqx"
