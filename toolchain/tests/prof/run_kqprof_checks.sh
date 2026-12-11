#!/usr/bin/env bash
# The profiler (doc/tools/spec/koloq-prof/): `koloq-prof run` on a program of known shape, then
# report, export (folded, speedscope, pprof, chrome) and diff on its profile (a profile is read by koloq-prof itself, a
# speedscope file by check_speedscope.kq). What is checked is counted, never timed: the calls
# of a recursion, the callers of a function, the stacks, the file's format.
# Usage: run_kqprof_checks.sh <lib dir> <bin dir>   (the native suite's; kqvm-prof on PATH)
set -uo pipefail
LIB="${1:?usage: run_kqprof_checks.sh <lib dir> <bin dir>}"
BIN="${2:?usage: run_kqprof_checks.sh <lib dir> <bin dir>}"
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"          # toolchain/tests/prof
REPO="$(cd "$HERE/../../.." && pwd)"
WORK="$(cd "$(mktemp -d "${TMPDIR:-/tmp}/kqprof.XXXXXX")" && pwd -P)"
trap 'rm -rf "$WORK"' EXIT

# The profiling VM: the tree's, built when missing (build.sh kqvm builds and installs it) --
# by the Makefile into vm/bin, by CMake into vm/build/win under Windows.
case "$(uname -s)" in
    MINGW*|MSYS*|CYGWIN*)
        PROF_DIR="$REPO/vm/build/win"
        if [ ! -x "$PROF_DIR/kqvm-prof.exe" ]; then
            bash "$REPO/vm/build/cmake_windows.sh" "$REPO/vm" "$PROF_DIR" -- kqvm-prof >/dev/null \
                || { echo "koloq-prof checks: FAILED -- kqvm-prof.exe does not build"; exit 1; }
        fi
        ;;
    *)
        PROF_DIR="$REPO/vm/bin"
        if [ ! -x "$PROF_DIR/kqvm-prof" ]; then
            make -s -C "$REPO/vm" bin/kqvm-prof >/dev/null || { echo "koloq-prof checks: FAILED -- bin/kqvm-prof does not build"; exit 1; }
        fi
        ;;
esac
export PATH="$PROF_DIR:$BIN:$PATH"

ok=0
ko=0
check() {   # check <what> <command...>: the command's success is the check's
    local what="$1"
    shift
    if "$@" >/dev/null 2>&1; then
        ok=$((ok + 1))
    else
        ko=$((ko + 1))
        echo "FAIL $what"
    fi
}

for prog in shapes check_speedscope waits awaits freezes windows buffers; do
    cp "$HERE/$prog.kq" "$WORK/$prog.kq"
    if ! (cd "$WORK" && kqc "$prog.kq" -s "$WORK/b_$prog" -f -d "$WORK" -l "$LIB" --kqx "$prog.kqx" --quiet); then
        echo "koloq-prof checks: FAILED -- $prog.kq does not build"
        exit 1
    fi
done
cd "$WORK" || exit 1

# run --instrument: every call followed (the counts below are exact); the program's output on
# its stdout, the report on stderr, the profile written
koloq-prof run --instrument --top 0 -o p1.kqprof shapes.kqx >run.out 2>run.err
check "run: exit status 0" test $? -eq 0
check "run: the program's own output" grep -q '^fib 17711$' run.out
check "run: the report on stderr" grep -q '^=== koloq-prof: shapes.kqx ===$' run.err
check "run: the profile written" test -s p1.kqprof
koloq-prof run --instrument --quiet -o p2.kqprof shapes.kqx >/dev/null 2>quiet.err
check "run --quiet: no report" test ! -s quiet.err

# the file: koloq-prof's own reader checks it (format 1, every node's function and parent in range)
check "the file: read back" koloq-prof report --top 1 p1.kqprof

# report: the counts, the callers, the names without their module suffix
koloq-prof report --top 0 --focus work p1.kqprof >report.out 2>&1
check "report: exit status 0" test $? -eq 0
check "report: fib counted 57313 calls" grep -Eq ' 57313 +[0-9]+ +[0-9]+  fib$' report.out
check "report: work called twice" grep -Eq ' 4000008 +2 +[0-9]+ +[0-9]+  work$' report.out
check "report: the callers of work" sh -c "sed -n '/^=== callers of work/,/^$/p' report.out | grep -q ' from_a$' && sed -n '/^=== callers of work/,/^$/p' report.out | grep -q ' from_b$'"
check "report: a collection as a frame" grep -q '  \[gc young\]$' report.out
check "report: a native as a frame, named from the catalog" grep -q '  \[native io_println\]$' report.out
koloq-prof report --sort instructions --top 1 p1.kqprof >instr.out 2>&1
check "report --sort instructions: work first" sh -c "sed -n '/^=== functions by instructions/,/^$/p' instr.out | sed -n 3p | grep -q ' work$'"

# export: the folded stacks and speedscope's format
koloq-prof export --format folded -o folded.txt p1.kqprof
check "export folded: the recursion's stacks (fib under fib, a depth with self time)" grep -Eq '^main;fib(;fib)+ [0-9]+$' folded.txt
check "export folded: a stack through two callers" sh -c "grep -q '^main;from_a;work ' folded.txt && grep -q '^main;from_b;work ' folded.txt"
koloq-prof export --format speedscope -o speed.json p1.kqprof
check "export speedscope: a valid sampled profile" sh -c "kqvm --heap-size 512M check_speedscope.kqx speed.json | grep -q '^valid$'"

# pprof: gzipped profile.proto, its first field sample_type (field 1, length-delimited: 0x0a)
koloq-prof export --format pprof -o p1.pb.gz p1.kqprof
check "export pprof: a gzip file" gzip -t p1.pb.gz
check "export pprof: profile.proto's first field, sample_type" sh -c "test \"\$(gzip -dc p1.pb.gz | od -An -tx1 -N1 | tr -d ' ')\" = 0a"
check "export pprof: refused without -o (status 2)" sh -c "koloq-prof export --format pprof p1.kqprof >/dev/null 2>&1; test \$? -eq 2"

# the timeline: fib's calls that lasted 10 us, nested, exported for Chrome/Perfetto
koloq-prof run --quiet --timeline 10 -o tl.kqprof shapes.kqx >/dev/null 2>&1
check "run --timeline: the timeline in the file" grep -q '"timeline":\[' tl.kqprof
koloq-prof export --format chrome -o tl.json tl.kqprof
check "export chrome: a valid trace" sh -c "kqvm --heap-size 512M check_speedscope.kqx --chrome tl.json | grep -q '^valid$'"
perl -0pe 's/,\n"heap":\{"collections":\[.*?\]\](,\n"peak":.*?\]\})?\}//s' p1.kqprof >noheap.kqprof
check "export chrome: a profile without a timeline nor a heap refused (status 2)" sh -c "koloq-prof export --format chrome noheap.kqprof >/dev/null 2>&1; test \$? -eq 2"

# diff: the same program twice, the instructions equal
koloq-prof diff p1.kqprof p2.kqprof >diff.out 2>&1
check "diff: exit status 0" test $? -eq 0
check "diff: the instructions equal" grep -Eq 'instructions ([0-9]+) -> \1$' diff.out

# sampled, the default: the stacks sampled every 50 us, counted in samples (no instruction)
koloq-prof run --period 50 --top 0 -o s1.kqprof shapes.kqx >s1.out 2>s1.err
check "run sampled: exit status 0" test $? -eq 0
check "run sampled: the program's own output" grep -q '^fib 17711$' s1.out
check "run sampled: the mode and the period in the file" sh -c "grep -q '\"mode\":\"sampled\"' s1.kqprof && grep -q '\"sample_period_ns\":50000' s1.kqprof"
check "run sampled: the report says so" grep -q 'sampled every 50 us$' s1.err
check "run sampled: samples, not calls" grep -q '    samples   alloc_kb  function$' s1.err
koloq-prof export --format folded -o s1.txt s1.kqprof
check "run sampled: work sampled under from_b (three quarters of its time)" grep -Eq '^main;from_b;work [0-9]+$' s1.txt
check "run sampled: the default is sampled" sh -c "koloq-prof run --quiet -o s2.kqprof shapes.kqx >/dev/null 2>&1 && grep -q '\"mode\":\"sampled\"' s2.kqprof"
koloq-prof report --sort instructions s1.kqprof >s1i.out 2>&1
check "report --sort instructions: a sampled profile counts none" grep -q 'counts no instruction' s1i.out
koloq-prof diff p1.kqprof s1.kqprof >ds.out 2>&1
check "diff: a sampled and an instrumented profile told apart" grep -q 'one profile is sampled, the other instrumented' ds.out
# the source lines of a sampled profile: work's loop the hottest, from_b's call 3 times from_a's
check "lines: the files and lines in the file" sh -c "grep -q '\"path\":\"shapes.kq\"' s1.kqprof && grep -q '\"lines\":\[' s1.kqprof"
# work's loop is three lines sharing its time, garbage's array literal one line near each of them:
# a line of the loop among the first three. A pause of the system in a short line can push it
# below once on a loaded machine: it is wrong only when five profiles in a row say so
loop_on_top() {
    koloq-prof report --lines --top 3 "$1" >l1.out 2>&1
    grep -Eq '  shapes.kq:(20|21|22)  ' l1.out
}
loop_on_top_once() {
    loop_on_top s1.kqprof && return 0
    for again in 2 3 4 5; do
        koloq-prof run --quiet --period 50 -o "s1-top-$again.kqprof" shapes.kqx >/dev/null 2>&1
        loop_on_top "s1-top-$again.kqprof" && return 0
    done
    return 1
}
check "report --lines: work's loop among the first three" loop_on_top_once
# from_a's call lasts less than a millisecond: on a loaded machine one pause of the system in it
# outweighs from_b's three, so the order is wrong only when five profiles in a row say so
in_order() {
    koloq-prof report --lines --sort incl --top 0 "$1" >l2.out 2>&1
    above=$(grep -n 'shapes.kq:32 ' l2.out | cut -d: -f1)
    below=$(grep -n 'shapes.kq:28 ' l2.out | cut -d: -f1)
    [ -n "$above" ] && [ -n "$below" ] && [ "$above" -lt "$below" ]
}
in_order_once() {
    in_order s1.kqprof && return 0
    for again in 2 3 4 5; do
        koloq-prof run --quiet --period 50 -o "s1-$again.kqprof" shapes.kqx >/dev/null 2>&1
        in_order "s1-$again.kqprof" && return 0
    done
    return 1
}
check "report --lines --sort incl: from_b's call above from_a's" in_order_once
check "report --lines: the source text shown" grep -q 'shapes.kq:32  return work(600000)$' l2.out
koloq-prof annotate s1.kqprof >a1.out 2>&1
check "annotate: the source with its costs" sh -c "grep -q '^=== shapes.kq ===$' a1.out && grep -Eq '^ +[0-9.]+ +[0-9.]+ +[0-9.]+ +21 +s = s \+ i % 7$' a1.out"
koloq-prof report --lines p1.kqprof >l3.out 2>&1
check "report --lines: an instrumented profile has none, said so" grep -q 'an instrumented profile has no source lines' l3.out
koloq-prof annotate s1.kqprof other.kq >/dev/null 2>&1
check "annotate: a file the profile has not refused (status 1)" test $? -eq 1
# the heap: its curve after every collection; with --heap, the live objects by type at the peak
check "heap: the collections in the file" grep -q '"heap":{"collections":\[' s1.kqprof
koloq-prof run --heap --quiet -o h1.kqprof shapes.kqx >/dev/null 2>&1
koloq-prof report --heap h1.kqprof >h1.out 2>&1
check "run --heap: the peak's types, the kept boxes and their array's buffer first" sh -c "grep -q '^=== live objects at the peak' h1.out && sed -n '/^=== live objects/,\$p' h1.out | sed -n 3,4p | grep -q '  Box$' && sed -n '/^=== live objects/,\$p' h1.out | sed -n 3,4p | grep -q '  \\[Box buffer\\]$'"
check "report: the heap section in the full report" sh -c "koloq-prof report h1.kqprof | grep -q '^=== heap ===$'"
# an array of structs at the peak: the buffer of its elements is named the struct's buffer, and
# no row of the census calls it one Point
koloq-prof run --heap --quiet -o hb.kqprof buffers.kqx >/dev/null 2>&1
koloq-prof report --heap hb.kqprof >hb.out 2>&1
check "run --heap: an array's element buffer named the struct's buffer" sh -c "sed -n '/^=== live objects/,/^$/p' hb.out | grep -Eq '^ +[0-9.]+ +[0-9.]+% +1  \\[Point buffer\\]$'"
check "run --heap: no row of the census names the buffer a Point" sh -c "! sed -n '/^=== live objects/,/^$/p' hb.out | grep -Eq '  Point$'"
koloq-prof export --format chrome -o h1.json h1.kqprof
check "export chrome: the heap as counters, without a timeline" sh -c "kqvm --heap-size 512M check_speedscope.kqx --chrome h1.json | grep -Eq '^0 spans, [1-9][0-9]* counters$'"
# sampled allocations: every 4096 bytes, the stack and the line charged -- retained and garbage
# make nearly all of them, garbage's array literal its own line
koloq-prof run --alloc-bytes 4096 --quiet -o a1.kqprof shapes.kqx >/dev/null 2>&1
check "run --alloc-bytes: the interval in the file" grep -q '"alloc_sample_bytes":4096' a1.kqprof
koloq-prof report --sort alloc --top 2 a1.kqprof >a1.out 2>&1
check "report --sort alloc: retained and garbage the first two" sh -c "sed -n '/^=== functions by allocated bytes/,/^\$/p' a1.out | sed -n '3,4p' | grep -c -E '  (retained|garbage)\$' | grep -q '^2\$'"
koloq-prof report --lines --sort alloc --top 3 a1.kqprof >a2.out 2>&1
check "report --lines --sort alloc: garbage's array literal among the first three" grep -q 'shapes.kq:59  var a : array<int32> = \[i, i + 1, i + 2\]$' a2.out
# where the live objects at the peak were born: the kept boxes, at retained's append
koloq-prof run --heap --alloc-bytes 4096 --quiet -o b1.kqprof shapes.kqx >/dev/null 2>&1
koloq-prof report --heap b1.kqprof >b1.out 2>&1
check "run --heap sampled: the boxes born at retained's append first" sh -c "sed -n '/^=== where the live objects/,\$p' b1.out | sed -n 3p | grep -Eq '  retained  shapes.kq:48$'"
check "run --heap --instrument: no birthplace, said so" sh -c "koloq-prof run --heap --instrument --quiet -o b2.kqprof shapes.kqx >/dev/null 2>&1; koloq-prof report --heap b2.kqprof | grep -q 'where they were born: profile sampled'"
# pprof with the allocations, and the lines as a flat pprof profile (go tool pprof -lines)
koloq-prof export --format pprof -o a1.pb.gz a1.kqprof
check "export pprof: the allocation values (alloc_space)" sh -c "gzip -dc a1.pb.gz | grep -aq alloc_space"
koloq-prof export --format pprof --lines -o a1l.pb.gz a1.kqprof
check "export pprof --lines: a gzip file naming the lines' file" sh -c "gzip -t a1l.pb.gz && gzip -dc a1l.pb.gz | grep -aq 'shapes.kq'"
check "export pprof --lines: an instrumented profile refused (status 2)" sh -c "koloq-prof export --format pprof --lines -o x.pb.gz p1.kqprof >/dev/null 2>&1; test \$? -eq 2"
koloq-prof run --alloc-bytes 100 shapes.kqx >/dev/null 2>&1
check "run --alloc-bytes under 1024 refused (status 2)" test $? -eq 2
koloq-prof run --period 5 shapes.kqx >/dev/null 2>&1
check "run --period under 10 us refused (status 2)" test $? -eq 2
koloq-prof run --period 50 --instrument shapes.kqx >/dev/null 2>&1
check "run --period with --instrument refused (status 2)" test $? -eq 2

# the frozen region: its blocks, their types, each freeze's site -- the table frozen once by
# build_table first, freeze_small's 50 small ones next, each a block of whole pages
koloq-prof run --quiet -o f1.kqprof freezes.kqx >/dev/null 2>&1
check "frozen: the region in the file, 51 blocks" grep -q '"frozen":{"reserved_bytes":[0-9]*,"used_bytes":[0-9]*,"blocks":51,' f1.kqprof
koloq-prof report --heap f1.kqprof >f1.out 2>&1
check "report --heap: the frozen region's types, the boxes first" sh -c "sed -n '/^=== frozen region/,\$p' f1.out | sed -n 6p | grep -Eq ' 2001  Box$'"
check "report --heap sampled: build_table's freeze first, at its line" sh -c "sed -n '/^=== where the values were frozen/,\$p' f1.out | sed -n 3p | grep -Eq ' 1  build_table  freezes.kq:28$'"
check "report --heap: freeze_small's 50 freezes" grep -Eq ' 50  freeze_small  freezes.kq:33$' f1.out
check "report: the frozen region in the full report, instrumented" sh -c "koloq-prof run --instrument --quiet -o f2.kqprof freezes.kqx >/dev/null 2>&1; koloq-prof report f2.kqprof | grep -q '^=== frozen region ===$'"
check "frozen: no region without a freeze" sh -c "! grep -q '\"frozen\":' p1.kqprof"

# waits: a native's sample split into its work and its wait, the thread's CPU time telling
# them apart; the wait under its native, out of the self time table and of self+nat
koloq-prof run -o w1.kqprof waits.kqx >/dev/null 2>w1.err
koloq-prof export --format folded -o w1.txt w1.kqprof >/dev/null 2>&1
check "wait: the sleep under its native, named" grep -Eq '^main;time_sleep;\[native sys_sleep\];\[wait sys_sleep\] [0-9]+$' w1.txt
check "wait: its share in the head" grep -Eq '^\(of which waiting: 0\.[0-9]+ s, [0-9.]+ %' w1.err
check "wait: work first by self time, no wait row" sh -c "sed -n '/^=== functions by self time/,/^$/p' w1.err | sed -n 3p | grep -q '  work$' && ! sed -n '/^=== functions by self time/,/^$/p' w1.err | grep -q 'wait sys_sleep'"
check "wait: out of time_sleep's self+nat (under 100 ms of a 300 ms sleep)" sh -c "sed -n '/^=== functions by inclusive time/,/^$/p' w1.err | awk '\$NF == \"time_sleep\" { found = 1; if (\$4 >= 100) bad = 1 } END { exit !(found && !bad) }'"

# the VM's own wait for a reply, outside any native: main awaits a worker's long work; sampled, the
# wait is [wait reply] under main, out of main's self time; the work is the worker's
koloq-prof run -o a1.kqprof awaits.kqx >/dev/null 2>a1.err
check "wait reply: exit status 0" test $? -eq 0
koloq-prof export --format folded -o a1.txt a1.kqprof >/dev/null 2>&1
check "wait reply: under main, named" grep -Eq '^main;\[wait reply\] [0-9]+$' a1.txt
check "wait reply: the worker's work first by self time, no wait row" sh -c "sed -n '/^=== functions by self time/,/^$/p' a1.err | sed -n 3p | grep -q '  Worker@work$' && ! sed -n '/^=== functions by self time/,/^$/p' a1.err | grep -q 'wait reply'"
check "wait reply: out of main's self (under 50 ms of the wait)" sh -c "awk '\$1 == \"main\" { self = \$NF } /^main;\\[wait reply\\] / { wait = \$NF } END { exit !(wait > 100000000 && self < 50000000) }' a1.txt"
koloq-prof run --instrument -o a2.kqprof awaits.kqx >/dev/null 2>&1
koloq-prof export --format folded -o a2.txt a2.kqprof >/dev/null 2>&1
check "wait reply: a frame when instrumented" grep -Eq '^main;\[wait reply\] [0-9]+$' a2.txt

# the window: started paused, only what runs between __profile_resume and __profile_pause is
# counted; started as usual, what runs before it too; stopped by SIGTERM, the profile written
KQVM_PROFILE_START=paused koloq-prof run --instrument --top 0 --quiet -o win1.kqprof windows.kqx >/dev/null 2>&1
koloq-prof report --top 0 win1.kqprof >win1.out 2>&1
check "window: inside counted" grep -Eq '  inside$' win1.out
check "window: before and after not counted" sh -c "! grep -Eq '  (before|after)$' win1.out"
koloq-prof run --instrument --top 0 --quiet -o win2.kqprof windows.kqx >/dev/null 2>&1
koloq-prof report --top 0 win2.kqprof >win2.out 2>&1
check "window: started as usual, before counted, after not" sh -c "grep -Eq '  before$' win2.out && ! grep -Eq '  after$' win2.out"
case "$(uname -s)" in
    MINGW*|MSYS*|CYGWIN*) ;;   # CTRL_BREAK: the Windows pass
    *)
        KQVM_PROFILE_START=paused KQVM_PROFILE_JSON=term.kqprof KQVM_PROFILE_OUT=/dev/null kqvm-prof windows.kqx forever >/dev/null 2>&1 &
        pid=$!
        sleep 1
        kill -TERM "$pid"
        wait "$pid"
        check "SIGTERM: the status 143" test $? -eq 143
        check "SIGTERM: the profile written, inside counted" sh -c "koloq-prof report --top 0 term.kqprof | grep -Eq '  inside$'"
        ;;
esac

# refusals: another version, not a profile, a bad command line
sed 's/"version":1/"version":2/' p1.kqprof >v2.kqprof
koloq-prof report v2.kqprof >v2.out 2>&1
check "report: a version 2 file refused (status 1)" test $? -eq 1
check "report: the version named" grep -q 'profile format version 2' v2.out
echo '{"format":"other"}' >other.kqprof
koloq-prof report other.kqprof >/dev/null 2>&1
check "report: not a profile (status 1)" test $? -eq 1
koloq-prof frob >/dev/null 2>&1
check "an unknown command (status 2)" test $? -eq 2
koloq-prof run --help >help.out 2>&1
check "run --help: the command's usage (status 0)" sh -c "test $? -eq 0 && grep -q '^usage: koloq-prof run ' help.out"
koloq-prof report -o r.txt p1.kqprof >/dev/null 2>refused.err
check "report -o: refused, not ignored (status 2)" sh -c "test $? -eq 2 && grep -q -e '--output does not apply to report' refused.err"
koloq-prof diff --heap p1.kqprof p1.kqprof >/dev/null 2>refused.err
check "diff --heap: refused (status 2)" sh -c "test $? -eq 2 && grep -q -e '--heap does not apply to diff' refused.err"
koloq-prof export --format folded --lines -o x.folded p1.kqprof >/dev/null 2>refused.err
check "export --lines outside pprof: refused (status 2)" sh -c "test $? -eq 2 && grep -q -e '--lines applies to the pprof export only' refused.err"
koloq-prof run --instrument --alloc-bytes 4096 --quiet -o x.kqprof shapes.kqx >/dev/null 2>refused.err
check "run --alloc-bytes with --instrument: refused (status 2)" sh -c "test $? -eq 2 && grep -q 'does not go with --instrument' refused.err"
koloq-prof run --source-root src --quiet -o x.kqprof shapes.kqx >/dev/null 2>refused.err
check "run --source-root without a package: refused (status 2)" sh -c "test $? -eq 2 && grep -q 'needs <package>=<dir>' refused.err"
koloq-prof >noarg.out 2>noarg.err
check "no argument: the usage on the standard error (status 2)" sh -c "test $? -eq 2 && test ! -s noarg.out && grep -q '^usage' noarg.err"
check "--version: the toolchain's" sh -c "koloq-prof --version | grep -q '^koloq-prof $(sed -n 's/^version = \"\(.*\)\"/\1/p' "$REPO/VERSION" | head -1)'"

echo "koloq-prof checks: ok=$ok ko=$ko"
[ "$ko" -eq 0 ]
