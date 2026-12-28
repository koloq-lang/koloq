#!/usr/bin/env bash
# Copyright (c) 2026 Koloq contributors
# SPDX-License-Identifier: MIT OR Apache-2.0
#########################################################################################
# `shell.LineReader` at a terminal: tty/editor.kq run in a pseudo-terminal, its keys typed by
# `expect`. The sweeps give their programs no terminal, so the keys of the editor (Ctrl-D,
# Ctrl-R and what they share the line with) are checked here. What the editor draws is checked
# on a screen the script keeps itself: the rows and the cursor a terminal would show.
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
set CTRL_A \001
set CTRL_D \004
set CTRL_E \005
set CTRL_K \013
set CTRL_U \025
set CTRL_W \027
set CTRL_G \007
set CTRL_R \022
set ENTER \r
set BACKSPACE \177
set ESC \033
set UP \033\[A
set LEFT \033\[D
set HOME \033\[H
set END \033\[F
set RIGHT \033\[C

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

returns "Ctrl-A goes to the start of the line" "ab${CTRL_A}X" "Xab"
returns "Ctrl-E goes to the end of the line" "ab$HOME${CTRL_E}X" "abX"
returns "Ctrl-K erases to the end of the line" "abcd$LEFT$LEFT${CTRL_K}X" "abX"
returns "Ctrl-U erases from the start of the line" "abcd$LEFT$LEFT${CTRL_U}X" "Xcd"
returns "Ctrl-W erases the word before the cursor" "echo one two  ${CTRL_W}X" "echo one X"
# every other control key, Alt+b and Ctrl-Right
returns "a key without an effect adds nothing" "a\000\002\006\014\016\017\020\021\023\024\026\030\031\032\034\035\036\037\033b\033\[1\;5Cb" "ab"

set name "Ctrl-A, Ctrl-E and Ctrl-U keep to their line"
wait_for "> "
send -- "f($ENTER"
wait_for "... "
send -- "ab${CTRL_A}X${CTRL_E}c${CTRL_U}d)$ENTER"
wait_for "line=\[f(/d)\]"
incr count

set name "lines sent at once are read one by one"
wait_for "> "
send -- "one${ENTER}two${ENTER}three$ENTER"
wait_for "line=\[one\]"
wait_for "line=\[two\]"
wait_for "line=\[three\]"
incr count

set name "what is typed while the program is busy is kept"
wait_for "> "
send -- "wait$ENTER"
wait_for "busy"
send -- "later$ENTER"
wait_for "line=\[later\]"
incr count

set name "what follows Enter is left to standard input"
wait_for "> "
send -- "cooked${ENTER}for stdin$ENTER"
wait_for "cooked=\[for stdin"
incr count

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

# The screen of a terminal of $cols by $rows: what the editor writes, as it would show.
proc screen_reset {} {
    global lines row col pending pendingseq rows
    set lines {}
    for {set i 0} {$i < $rows} {incr i} { lappend lines {} }
    set row 0
    set col 0
    set pending ""
}
proc line_feed {} {
    global lines row rows
    if {$row + 1 < $rows} { incr row; return }
    set lines [linsert [lrange $lines 1 end] end {}]
}
# A line is a list of cells; the second cell of a double-width character is empty.
proc put {c} {
    global lines row col cols
    set width [expr {[scan $c %c] >= 0x2E80 ? 2 : 1}]
    if {$col + $width > $cols} { set col 0; line_feed }
    set line [lindex $lines $row]
    while {[llength $line] < $col + $width} { lappend line " " }
    lset line $col $c
    if {$width == 2} { lset line [expr {$col + 1}] "" }
    lset lines $row $line
    incr col $width
}
proc feed {data} {
    global lines row col rows cols pending
    set data $pending$data
    set pending ""
    while {$data ne ""} {
        if {[regexp {^\033\[([0-9;?]*)([@-~])(.*)$} $data -> arg op rest]} {
            set n [expr {[string is integer -strict $arg] && $arg > 0 ? $arg : 1}]
            if {$col >= $cols && $op ne "m"} { set col [expr {$cols - 1}] }
            switch -- $op {
                A { set row [expr {max($row - $n, 0)}] }
                C { set col [expr {min($col + $n, $cols - 1)}] }
                D { set col [expr {max($col - $n, 0)}] }
                J - K {
                    lset lines $row [lrange [lindex $lines $row] 0 [expr {$col - 1}]]
                    if {$op eq "J"} {
                        for {set i [expr {$row + 1}]} {$i < $rows} {incr i} { lset lines $i {} }
                    }
                }
            }
            set data $rest
        } elseif {[string index $data 0] eq "\033"} {
            set pending $data
            return
        } else {
            set c [string index $data 0]
            if {$c eq "\r"} {
                set col 0
            } elseif {$c eq "\n"} {
                line_feed
            } else {
                put $c
            }
            set data [string range $data 1 end]
        }
    }
}
proc screen_text {} {
    global lines
    set out {}
    foreach line $lines { lappend out [string trimright [join $line ""]] }
    while {[llength $out] > 0 && [lindex $out end] eq ""} { set out [lrange $out 0 end-1] }
    return $out
}
# Waits until the screen holds `expected`, a list of rows, with the cursor at `at` {row col}.
proc shows {expected at} {
    global name row col
    set expected [lrange $expected 0 end]
    set deadline [expr {[clock milliseconds] + 10000}]
    while {[screen_text] ne $expected || [list $row $col] ne $at} {
        set timeout 1
        expect {
            -re {.+} { feed $expect_out(0,string) }
            timeout {}
            eof { puts "\nFAIL $name: the program ended"; exit 1 }
        }
        if {[clock milliseconds] > $deadline} {
            puts "\nFAIL $name: the screen is [screen_text], cursor $row $col, not $expected, cursor $at"
            exit 1
        }
    }
    set timeout 10
}
proc editor_screen {width height args} {
    global kqvm program cols rows spawn_id env
    set cols $width
    set rows $height
    set env(COLUMNS) $width
    set env(LINES) $height
    spawn $kqvm $program {*}$args
    fconfigure $spawn_id -encoding utf-8
    screen_reset
}

editor_screen 20 8
set name "a line wider than the terminal"
shows {>} {0 2}
send -- "abcdefghijklmnopqrstuvwxy"
shows {{> abcdefghijklmnopqr} stuvwxy} {1 7}
send -- "$LEFT$LEFT$LEFT$LEFT$LEFT$LEFT$LEFT$LEFT$LEFT$LEFT"
shows {{> abcdefghijklmnopqr} stuvwxy} {0 17}
send -- "X"
shows {{> abcdefghijklmnoXpq} rstuvwxy} {0 18}
send -- $END
shows {{> abcdefghijklmnoXpq} rstuvwxy} {1 8}
incr count

set name "Enter in the middle of a wide line leaves it whole"
send -- "$HOME$ENTER"
shows {{> abcdefghijklmnoXpq} rstuvwxy {line=[abcdefghijklmn} oXpqrstuvwxy\] >} {4 2}
incr count

editor_screen 20 8
set name "a line that ends on the last column"
shows {>} {0 2}
send -- "abcdefghijklmnopqr"
shows {{> abcdefghijklmnopqr}} {1 0}
send -- $HOME
shows {{> abcdefghijklmnopqr}} {0 2}
send -- $END
shows {{> abcdefghijklmnopqr}} {1 0}
send -- $ENTER
shows {{> abcdefghijklmnopqr} {line=[abcdefghijklmn} opqr\] >} {3 2}
incr count

editor_screen 20 8
set name "editing an input of several lines"
shows {>} {0 2}
send -- "f(${ENTER}ab${ENTER}cd"
shows {{> f(} {... ab} {... cd}} {2 6}
send -- "$LEFT$LEFT$LEFT$LEFT"
shows {{> f(} {... ab} {... cd}} {1 5}
send -- "X"
shows {{> f(} {... aXb} {... cd}} {1 6}
send -- "$LEFT$LEFT$LEFT$LEFT"
shows {{> f(} {... aXb} {... cd}} {0 3}
send -- "$RIGHT$RIGHT$RIGHT$BACKSPACE"
shows {{> f(} {... Xb} {... cd}} {1 4}
send -- $BACKSPACE
shows {{> f(Xb} {... cd}} {0 4}
send -- "$END$ENTER"
shows {{> f(Xb} {... cd} {...}} {2 4}
incr count

editor_screen 20 5
set name "an input taller than the terminal"
shows {>} {0 2}
send -- "(${ENTER}1${ENTER}2${ENTER}3${ENTER}4${ENTER}5"
shows {{... 1} {... 2} {... 3} {... 4} {... 5}} {4 5}
send -- $BACKSPACE
shows {{... 1} {... 2} {... 3} {... 4} {...}} {4 4}
send -- "6)$ENTER"
shows {{... 3} {... 4} {... 6)} {line=[(/1/2/3/4/6)]} >} {4 2}
incr count

editor_screen 20 8 wide
set name "double-width characters"
shows {>} {0 2}
send -- $UP
shows {{> 漢字漢字漢字漢字漢} 字} {1 2}
send -- "$LEFT$LEFT"
shows {{> 漢字漢字漢字漢字漢} 字} {0 18}
send -- "x"
shows {{> 漢字漢字漢字漢字x} 漢字} {1 0}
incr count

editor_screen 20 8
set name "a letter beyond ASCII is one character"
shows {>} {0 2}
send -- "né€"
shows {{> né€}} {0 5}
send -- "$LEFT${LEFT}a$BACKSPACE$BACKSPACE"
shows {{> é€}} {0 2}
send -- "$ENTER"
shows {{> é€} {line=[é€]} >} {2 2}
incr count

puts "run_tty: $count case(s) passed"
TCL

# a fixed size and a plain terminal, whatever the caller's; and the script read as the UTF-8 it
# is: with no locale (a CI container), expect reads it in Latin-1 and its non-ASCII text differs
COLUMNS=80 LINES=24 TERM=xterm expect -c 'encoding system utf-8; fconfigure stdout -encoding utf-8' \
    -f "$WORK/keys.exp" "$KOLOQ_STD_BIN/kqvm" "$WORK/editor.kqx"
