#!/usr/bin/env bash
#########################################################################################
# The signing bench: the measurements a platform's signature records, without Python
# in the chain measured.
#
#   M1  footprint: the code and read-only data of kqvm, in all; per module with --modules
#   M2  memory: the floor (an empty main), --heap-size, per program, per actor
#   M3  against other languages: the 7 cmp_* programs on kqvm, CPython, Lua 5.4, Java
#   M4  the tools: the same work by this toolchain and a baseline (--baseline-root)
#   M5  actors and the collector: round-trip latency, collection, compaction, fragmentation
#   M6  a sampled profile of kqc compiling `encoding` (koloq-prof), timed against the same
#       work unprofiled, with M4's workers
#
# Usage (the development environment active, the toolchain to measure installed in it):
#   vm/bench/signature/signature.sh [--out DIR] [--only M1,M3,...] [--scale 1|10]
#        [--rounds N] [--modules] [--baseline-root DIR] [--workload-rev REV] [--allow-loaded]
#
#   --out DIR            results (default: ./signature-<date>): results.jsonl, report.md,
#                        machine.txt, and the work files
#   --only M1,M3         the measures to take (default: all; M4 needs --baseline-root)
#   --scale 1|10         M3's sizes: 1 the quick set, 10 the full set (default 10)
#   --rounds N           interleaved rounds of M3 and M4, the best kept (default 3)
#   --modules            M1 per module too: kqvm rebuilt with each module off (POSIX, long)
#   --baseline-root DIR  M4: another installed toolchain (a devenv prefix: bin/, lib/),
#                        built from a revision of the Koloq tree by install_baseline.sh
#   --workload-rev REV   M4: the sources both toolchains compile (toolchain/kqtc and
#                        std/encoding), taken from this repository at that revision;
#                        default: the baseline's own, from the worktree <DIR>.src that
#                        install_baseline.sh leaves beside it
#   --allow-loaded       measure even on a busy machine (said in the report)
#
# The competitors of M3 are found on PATH or named by PYTHON, LUA54, JAVA, JAVAC; a missing
# one is skipped and said. The toolchain measured is the active one: $KOLOQ_STD_BIN.
#
# Rules (each one paid once by an earlier signature): refuse a busy machine; check that a
# run completed (status, output) before reading its time or memory; rebuild every .kqx
# measured; record the commit, the machine and the load with the numbers.
#########################################################################################
set -uo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$HERE/../../.." && pwd)"
C99="$REPO/vm"

OUT="$PWD/signature-$(date +%Y%m%d-%H%M%S)"
ONLY="M1,M2,M3,M4,M5,M6"
SCALE=10
ROUNDS=3
MODULES=0
BASE=""
WORKLOAD_REV=""
ALLOW_LOADED=0
while [ $# -gt 0 ]; do
    case "$1" in
        --out) OUT="$2"; shift 2 ;;
        --only) ONLY="$2"; shift 2 ;;
        --scale) SCALE="$2"; shift 2 ;;
        --rounds) ROUNDS="$2"; shift 2 ;;
        --modules) MODULES=1; shift ;;
        --baseline-root) BASE="$2"; shift 2 ;;
        --workload-rev) WORKLOAD_REV="$2"; shift 2 ;;
        --allow-loaded) ALLOW_LOADED=1; shift ;;
        -h|--help) sed -n '2,37p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'; exit 0 ;;
        *) echo "signature.sh: unknown option $1" >&2; exit 2 ;;
    esac
done
case "$SCALE" in 1|10) ;; *) echo "signature.sh: --scale is 1 or 10" >&2; exit 2 ;; esac
[ -n "${KOLOQ_STD_BIN:-}" ] || { echo "signature.sh: activate the development environment first (koloq.source)" >&2; exit 2; }
wants() { case ",$ONLY," in *",$1,"*) return 0 ;; *) return 1 ;; esac; }

mkdir -p "$OUT/work" || exit 1
OUT="$(cd "$OUT" && pwd)"
WORK="$OUT/work"
JSONL="$OUT/results.jsonl"
REPORT="$OUT/report.md"
: >"$JSONL"
: >"$REPORT"

# ---- The platform -----------------------------------------------------------------------
case "$(uname -s)" in
    Darwin) PLATFORM=macos; EXE="" ;;
    Linux) PLATFORM=linux; EXE="" ;;
    MINGW*|MSYS*|CYGWIN*) PLATFORM=windows; EXE=".exe" ;;
    *) echo "signature.sh: unknown platform $(uname -s)" >&2; exit 2 ;;
esac
KQVM="$KOLOQ_STD_BIN/kqvm$EXE"
KQC="$KOLOQ_STD_BIN/kqc$EXE"
[ -x "$KQVM" ] || { echo "signature.sh: no $KQVM: build/build.sh all" >&2; exit 2; }

cores() {
    case "$PLATFORM" in
        macos) sysctl -n hw.ncpu ;;
        linux) nproc ;;
        windows) echo "${NUMBER_OF_PROCESSORS:-1}" ;;
    esac
}

# The load per core (POSIX: the one-minute load average; Windows: the processor's use, in
# percent, divided by 100 -- there is no load average there), and whether it is too high.
load_now() {
    case "$PLATFORM" in
        macos) sysctl -n vm.loadavg | awk -v c="$(cores)" '{printf "%.2f", $2 / c}' ;;
        linux) awk -v c="$(cores)" '{printf "%.2f", $1 / c}' /proc/loadavg ;;
        windows) powershell.exe -NoProfile -Command \
            "(Get-CimInstance Win32_Processor | Measure-Object -Property LoadPercentage -Average).Average" 2>/dev/null |
            tr -d '\r' | awk '{printf "%.2f", $1 / 100}' ;;
    esac
}
LIMIT=0.40
[ "$PLATFORM" = windows ] && LIMIT=0.15
check_load() {   # check_load <when>: refuse a busy machine unless --allow-loaded
    local l
    l="$(load_now)"
    echo "load $1: $l per core (limit $LIMIT)" | tee -a "$OUT/load.txt"
    if awk -v l="$l" -v m="$LIMIT" 'BEGIN { exit !(l > m) }'; then
        if [ "$ALLOW_LOADED" = 1 ]; then
            LOADED_STEPS="${LOADED_STEPS:+$LOADED_STEPS, }$1 ($l)"
            echo "  (busy machine, measured anyway: --allow-loaded)" | tee -a "$OUT/load.txt"
        else
            echo "signature.sh: the machine is busy ($l per core > $LIMIT): wait, or --allow-loaded" >&2
            exit 3
        fi
    fi
}

# ---- The measuring helper (vm/tools/kqmeasure.c) -----------------------------------
MEASURE="$WORK/kqmeasure$EXE"
if [ "$PLATFORM" = windows ]; then
    # shellcheck disable=SC1091
    source "$C99/build/msvc_windows.sh" && msvc_export || { echo "signature.sh: no MSVC (cl) for kqmeasure" >&2; exit 2; }
    (cd "$WORK" && cl -nologo -O2 -W4 -WX "$(cygpath -w "$C99/tools/kqmeasure.c")" -Fe:kqmeasure.exe >/dev/null) ||
        { echo "signature.sh: kqmeasure does not build" >&2; exit 2; }
else
    "${CC:-cc}" -std=c99 -O2 -Wall -Wextra -Wpedantic -o "$MEASURE" "$C99/tools/kqmeasure.c" ||
        { echo "signature.sh: kqmeasure does not build" >&2; exit 2; }
fi

# measure <name> <stdout file> -- command...: one run; sets M_NS M_RSS M_STATUS M_PRIV.
measure() {
    local res="$WORK/$1.res" out="$2"
    shift 3
    "$MEASURE" -r "$res" -o "$out" -e "$out.err" -- "$@" || { M_STATUS=255; M_NS=0; M_RSS=0; M_PRIV=0; return 1; }
    read -r M_NS M_RSS M_STATUS M_PRIV <"$res"
    return 0
}

# json <key> <value> ...: one line of results.jsonl (numbers bare, the rest quoted).
json() {
    local first=1 line="{"
    while [ $# -gt 1 ]; do
        local v="$2"
        if ! [[ "$v" =~ ^-?[0-9]+(\.[0-9]+)?$ ]]; then v="\"${v//\"/\\\"}\""; fi
        [ $first = 1 ] || line="$line, "
        line="$line\"$1\": $v"
        first=0
        shift 2
    done
    echo "$line}" >>"$JSONL"
}
secs() { awk -v n="$1" 'BEGIN { printf "%.3f", n / 1e9 }'; }
mb() { awk -v n="$1" 'BEGIN { printf "%.1f", n / 1048576 }'; }
md() { echo "$*" >>"$REPORT"; }

# ---- The machine ------------------------------------------------------------------------
{
    echo "date      $(date '+%Y-%m-%d %H:%M:%S %z')"
    echo "commit    $(git -C "$REPO" rev-parse HEAD) ($(git -C "$REPO" describe --tags --always 2>/dev/null))"
    echo "version   $(bash "$REPO/build/version.sh" show 2>/dev/null)"
    echo "toolchain $KOLOQ_STD_BIN"
    echo "platform  $PLATFORM, $(uname -srm), $(cores) cores"
    case "$PLATFORM" in
        macos) echo "machine   $(sysctl -n machdep.cpu.brand_string), $(( $(sysctl -n hw.memsize) / 1073741824 )) GB, macOS $(sw_vers -productVersion)" ;;
        linux) echo "machine   $(grep -m1 'model name' /proc/cpuinfo | cut -d: -f2 | sed 's/^ //'), $(awk '/MemTotal/ {printf "%d", $2 / 1048576}' /proc/meminfo) GB, $(. /etc/os-release && echo "$PRETTY_NAME")" ;;
        windows) echo "machine   $(powershell.exe -NoProfile -Command '(Get-CimInstance Win32_Processor).Name; (Get-CimInstance Win32_OperatingSystem).Caption' 2>/dev/null | tr -d '\r' | paste -sd, -)" ;;
    esac
    echo "cc        $("${CC:-cc}" --version 2>/dev/null | head -1)"
} >"$OUT/machine.txt"
cat "$OUT/machine.txt"
md "# Signing bench -- $PLATFORM"
md ""
md '```'
cat "$OUT/machine.txt" >>"$REPORT"
md '```'
check_load "before"

# compile <source.kq> <name>: a fresh .kqx by the active toolchain, its path in KQX.
compile() {
    local dir="$WORK/build/$2"
    rm -rf "$dir" && mkdir -p "$dir" && cp "$1" "$dir/$2.kq"
    (cd "$dir" && "$KQC" "$2.kq" -f --kqx "$2.kqx" >"$dir/compile.log" 2>&1) || { echo "compile $2 failed: $dir/compile.log" >&2; return 1; }
    KQX="$dir/output/$2.kqx"
    [ -f "$KQX" ] || KQX="$dir/$2.kqx"
}
sized() {   # sized <src> <n> <dst>: the source with __N__ replaced
    sed "s/__N__/$2/g" "$1" >"$3"
}

# ---- M1 Footprint ----------------------------------------------------------------------
m1() {
    md ""
    md "## M1 Footprint"
    md ""
    local s code ro file
    s="$("$MEASURE" --sections "$KQVM")" || { md "(kqmeasure cannot read $KQVM)"; return; }
    read -r code ro file <<<"$s"
    json measure M1 item total code "$code" rodata "$ro" file "$file"
    md "| | code | read-only data | code + data | on disk |"
    md "|---|---:|---:|---:|---:|"
    md "| \`kqvm\` | $code | $ro | $((code + ro)) | $file |"
    if [ "$MODULES" = 1 ]; then
        if [ "$PLATFORM" = windows ]; then
            md ""
            md "(per module: POSIX only; on Windows the total)"
            return
        fi
        md ""
        md "Per module: \`kqvm\` rebuilt with the module off, the difference with the whole."
        md ""
        md "| module | code | read-only data | together |"
        md "|---|---:|---:|---:|"
        local base_code base_ro mod extra
        cp "$C99/bin/kqvm" "$WORK/kqvm.whole"
        make -s -C "$C99" -B bin/kqvm >/dev/null 2>&1
        read -r base_code base_ro _ <<<"$("$MEASURE" --sections "$C99/bin/kqvm")"
        for mod in $(sed -n 's/^#ifndef KQVM_ENABLE_\([A-Z0-9_]*\).*/\1/p' "$C99/include/kqvm/kqvm_config.h" | sort -u); do
            case "$mod" in DEBUG|OPCODE_PROFILE|PROFILE|UNICODE_NAMES|FS) continue ;; esac
            extra="-DKQVM_ENABLE_$mod=0"
            [ "$mod" = IO ] && extra="$extra -DKQVM_ENABLE_FS=0"
            [ "$mod" = UNICODE ] && extra="$extra -DKQVM_ENABLE_UNICODE_NAMES=0"
            rm -f "$C99/bin/kqvm"
            if make -s -C "$C99" -B bin/kqvm KQVM_EXTRA_CFLAGS="$extra" >"$WORK/m1_$mod.log" 2>&1 && [ -f "$C99/bin/kqvm" ]; then
                read -r code ro _ <<<"$("$MEASURE" --sections "$C99/bin/kqvm")"
                json measure M1 item "$mod" code $((base_code - code)) rodata $((base_ro - ro))
                md "| $mod | $((base_code - code)) | $((base_ro - ro)) | $((base_code - code + base_ro - ro)) |"
            else
                json measure M1 item "$mod" error "does not build off"
                md "| $mod | (does not build with the module off: $(head -1 "$WORK/m1_$mod.log")) | | |"
            fi
        done
        make -s -C "$C99" -B bin/kqvm >/dev/null 2>&1   # the whole VM back in place
    fi
}

# ---- M2 Memory --------------------------------------------------------------------------
# The exit status a bench program must end with: a checksum of its work for two of them,
# computed from their sources (bench_gc: the sum of i + i % 7 for i < 400 000, mod 256;
# bench_actor_ping: the sum of i + 1 for i < 3 000, mod 256), 0 for the others.
expected_status() {
    case "$1" in
        bench_gc) echo 61 ;;
        bench_actor_ping) echo 252 ;;
        *) echo 0 ;;
    esac
}
EXPECT=0
peak3() {   # peak3 <name> -- command...: the largest peak RSS of 3 runs; PEAK, PEAK_PRIV
    local name="$1" r best=0 bestp=0
    shift 2
    for r in 1 2 3; do
        measure "$name.$r" "$WORK/$name.out" -- "$@"
        if [ "$M_STATUS" != "$EXPECT" ]; then PEAK=-1; return 1; fi
        [ "$M_RSS" -gt "$best" ] && best="$M_RSS"
        [ "$M_PRIV" -gt "$bestp" ] && bestp="$M_PRIV"
    done
    PEAK="$best"
    PEAK_PRIV="$bestp"
}
m2() {
    md ""
    md "## M2 Memory (peak RSS, the largest of 3 runs)"
    md ""
    compile "$HERE/programs/rss_floor.kq" rss_floor || return
    local floor_kqx="$KQX" floor
    peak3 floor -- "$KQVM" "$floor_kqx" || { md "(the floor did not run)"; return; }
    floor="$PEAK"
    json measure M2 item floor rss "$floor" private "$PEAK_PRIV"
    md "| what | peak RSS | MB | over the floor |"
    md "|---|---:|---:|---:|"
    md "| floor (an empty \`main\`) | $floor | $(mb "$floor") | |"
    local hs
    for hs in 16M 256M 1G; do
        peak3 "heap$hs" -- "$KQVM" --heap-size "$hs" "$floor_kqx" || continue
        json measure M2 item "heap-size $hs" rss "$PEAK"
        md "| floor, \`--heap-size $hs\` | $PEAK | $(mb "$PEAK") | $(mb $((PEAK - floor))) |"
    done
    local el n src
    for el in fib loop class array string map struct; do
        n="$(m3_size "$el" 1)"
        sized "$C99/bench/programs/compare/cmp_$el.kq" "$n" "$WORK/cmp_${el}_1.kq"
        compile "$WORK/cmp_${el}_1.kq" "cmp_${el}_1" || continue
        peak3 "m2_$el" -- "$KQVM" --heap-size 512M "$KQX" || { md "| cmp_$el | failed | | |"; continue; }
        json measure M2 item "cmp_$el" n "$n" rss "$PEAK"
        md "| \`cmp_$el\` (n=$n) | $PEAK | $(mb "$PEAK") | $(mb $((PEAK - floor))) |"
    done
    for src in bench_gc bench_actor_ping bench_frag_actor; do
        compile "$C99/bench/programs/$src.kq" "$src" || continue
        EXPECT="$(expected_status "$src")"
        peak3 "m2_$src" -- "$KQVM" "$KQX" || { md "| $src | failed | | |"; continue; }
        json measure M2 item "$src" rss "$PEAK"
        md "| \`$src\` | $PEAK | $(mb "$PEAK") | $(mb $((PEAK - floor))) |"
    done
    EXPECT=0
    md ""
    md "| actors | peak RSS | MB | per actor (over 1 actor) |"
    md "|---:|---:|---:|---:|"
    local one=0 a
    for a in 1 10 50 200; do
        sized "$HERE/programs/rss_actors.kq" "$a" "$WORK/rss_actors_$a.kq"
        compile "$WORK/rss_actors_$a.kq" "rss_actors_$a" || continue
        peak3 "m2_actors_$a" -- "$KQVM" --heap-size 256M "$KQX" || { md "| $a | failed | | |"; continue; }
        [ "$a" = 1 ] && one="$PEAK"
        local per=""
        [ "$a" != 1 ] && per=$(( (PEAK - one) / (a - 1) ))
        json measure M2 item "actors" n "$a" rss "$PEAK" per_actor "${per:-0}"
        md "| $a | $PEAK | $(mb "$PEAK") | ${per:+$per B} |"
    done
}

# ---- M3 Against other languages ----------------------------------------------------------
m3_size() {   # m3_size <element> <scale>: the full sizes (run_compare_langs.py)
    local base
    case "$1" in
        fib) [ "$2" = 10 ] && echo 32 || echo 27; return ;;
        loop) base=5000000 ;; class) base=500000 ;; array) base=1000000 ;;
        string) base=1000000 ;; map) base=300000 ;; struct) base=300000 ;;
    esac
    echo $((base * $2))
}
find_tool() {   # find_tool <env var value> <names...>: the first one that runs
    local v="$1"
    shift
    if [ -n "$v" ]; then command -v "$v" 2>/dev/null; return; fi
    local n p
    for n in "$@"; do
        p="$(command -v "$n" 2>/dev/null)" || continue
        # Windows' app execution aliases (python3 there) only offer the Store: not a tool.
        case "$p" in */Microsoft/WindowsApps/*) continue ;; esac
        echo "$p"
        return
    done
}
m3() {
    md ""
    md "## M3 Against other languages (best of $ROUNDS interleaved rounds, scale x$SCALE)"
    md ""
    local py lua java javac jcls="$WORK/java"
    py="$(find_tool "${PYTHON:-}" python3 python)"
    lua="$(find_tool "${LUA54:-}" lua5.4 lua54)"
    if [ -z "$lua" ] && command -v lua >/dev/null 2>&1 && lua -v 2>&1 | grep -q "Lua 5.4"; then lua="$(command -v lua)"; fi
    java="$(find_tool "${JAVA:-}" java)"
    javac="$(find_tool "${JAVAC:-}" javac)"
    if [ -n "$java" ] && [ -n "$javac" ]; then
        mkdir -p "$jcls"
        "$javac" -d "$jcls" "$C99"/bench/programs/compare/Cmp*.java 2>"$WORK/javac.log" || { java=""; echo "javac failed: $WORK/javac.log"; }
    else
        java=""
    fi
    local names="kqvm"
    [ -n "$py" ] && names="$names cpython"
    [ -n "$lua" ] && names="$names lua5.4"
    [ -n "$java" ] && names="$names java-Xint java-jit"
    local missing="$( [ -z "$py" ] && printf 'CPython ')$( [ -z "$lua" ] && printf 'Lua 5.4 ')$( [ -z "$java" ] && printf 'Java')"
    md "Runtimes: $names. Missing: ${missing:-none}."
    md ""
    md "| element | n | $(echo "$names" | sed 's/ / s | /g') s | kqvm / CPython | kqvm / Lua 5.4 | RSS kqvm (MB) |"
    md "|---|---:|$(for _ in $names; do printf -- '---:|'; done)---:|---:|---:|"
    local el n jname
    for el in fib loop class array string map struct; do
        n="$(m3_size "$el" "$SCALE")"
        jname="Cmp$(echo "${el:0:1}" | tr '[:lower:]' '[:upper:]')${el:1}"
        sized "$C99/bench/programs/compare/cmp_$el.kq" "$n" "$WORK/cmp_${el}_$n.kq"
        compile "$WORK/cmp_${el}_$n.kq" "cmp_${el}_$n" || { md "| $el | $n | compile failed |"; continue; }
        local kqx="$KQX"
        local -a best=() rss=() out=()
        local r name ok=1 i
        for r in $(seq 1 "$ROUNDS"); do
            i=0
            for name in $names; do
                local cmd=()
                case "$name" in
                    kqvm) cmd=("$KQVM" --heap-size 512M "$kqx") ;;
                    cpython) cmd=("$py" "$C99/bench/programs/compare/cmp_$el.py" "$n") ;;
                    lua5.4) cmd=("$lua" "$C99/bench/programs/compare/cmp_$el.lua" "$n") ;;
                    java-Xint) cmd=("$java" -Xint -cp "$jcls" "$jname" "$n") ;;
                    java-jit) cmd=("$java" -cp "$jcls" "$jname" "$n") ;;
                esac
                measure "m3_${el}_$name" "$WORK/m3_${el}_$name.out" -- "${cmd[@]}"
                if [ "$M_STATUS" != 0 ]; then ok=0; echo "M3 $el: $name failed (status $M_STATUS): $WORK/m3_${el}_$name.out.err"; i=$((i + 1)); continue; fi
                out[$i]="$(tr -d '\r' <"$WORK/m3_${el}_$name.out" | sed 's/[[:space:]]*$//')"
                if [ -z "${best[$i]:-}" ] || [ "$M_NS" -lt "${best[$i]}" ]; then best[$i]="$M_NS"; rss[$i]="$M_RSS"; fi
                i=$((i + 1))
            done
        done
        local same=1
        i=0
        for name in $names; do
            [ "${out[$i]:-}" = "${out[0]:-}" ] || same=0
            i=$((i + 1))
        done
        if [ $ok = 0 ] || [ $same = 0 ]; then
            json measure M3 item "$el" n "$n" error "a run failed or the outputs differ"
            md "| $el | $n | **a run failed or the outputs differ** ($WORK/m3_${el}_*.out) |"
            unset best rss out
            continue
        fi
        local row="| $el | $n |" ratio_py="" ratio_lua="" t_py="" t_lua=""
        i=0
        for name in $names; do
            row="$row $(secs "${best[$i]}") |"
            json measure M3 item "$el" n "$n" runtime "$name" seconds "$(secs "${best[$i]}")" rss "${rss[$i]}"
            [ "$name" = cpython ] && t_py="${best[$i]}"
            [ "$name" = lua5.4 ] && t_lua="${best[$i]}"
            i=$((i + 1))
        done
        [ -n "$t_py" ] && ratio_py="$(awk -v a="${best[0]}" -v b="$t_py" 'BEGIN { printf "%.2f", a / b }')"
        [ -n "$t_lua" ] && ratio_lua="$(awk -v a="${best[0]}" -v b="$t_lua" 'BEGIN { printf "%.2f", a / b }')"
        md "$row ${ratio_py:--} | ${ratio_lua:--} | $(mb "${rss[0]}") |"
        unset best rss out
    done
}

# ---- M4 The tools ------------------------------------------------------------------------
# A toolchain's command by its name: the Koloq name, or the earlier one a toolchain built
# before the tools were renamed still installs (kqc / nxc, kqdis / dnx, kqvm / nvm).
# fallback for revisions before the tool rename; remove after 1.0
m4_tool() { # <toolchain root> <name> <earlier name>
    if [ -x "$1/bin/$2$EXE" ]; then echo "$1/bin/$2$EXE"
    elif [ -x "$1/bin/$3$EXE" ]; then echo "$1/bin/$3$EXE"
    fi
}

m4() {
    md ""
    md "## M4 The tools: this toolchain against $BASE (best of $ROUNDS interleaved rounds)"
    md ""
    if [ -z "$BASE" ]; then
        md "(not measured: no --baseline-root; install_baseline.sh makes one)"
        return
    fi
    [ -n "$(m4_tool "$BASE" kqvm nvm)" ] || { md "(no kqvm in $BASE/bin)"; return; }
    # The work: by default the revision the baseline was built from, which install_baseline.sh
    # checks out beside it -- the newest sources it is sure to compile.
    local rev="$WORKLOAD_REV"
    if [ -z "$rev" ] && [ -e "$BASE.src/.git" ]; then
        rev="$(git -C "$BASE.src" rev-parse HEAD 2>/dev/null)"
    fi
    [ -n "$rev" ] || { md "(not measured: no --workload-rev, and no $BASE.src to take the baseline's revision from)"; return; }
    local src="$WORK/m4_src"
    rm -rf "$src" && mkdir -p "$src"
    git -C "$REPO" archive "$rev" toolchain/kqtc std/encoding | tar -x -C "$src" ||
        { md "(cannot take toolchain/kqtc and std/encoding at $rev: a revision of the Koloq tree is needed)"; return; }
    md "The work: \`kqc\` on \`kqtc\` and on \`encoding\` as they are at \`$(git -C "$REPO" rev-parse --short "$rev")\`, then \`kqdis\` on the \`kqtc.kqs\` each toolchain made; each toolchain with its own standard library."
    md ""
    local -a sides=("this:$(cd "$KOLOQ_STD_BIN/.." && pwd)" "base:$(cd "$BASE" && pwd)")
    md "| work | this | baseline | gain | RSS this / baseline (MB) |"
    md "|---|---:|---:|---:|---:|"
    local task
    for task in kqtc encoding kqdis; do
        local -a best=() rss=()
        local r side failed=0 k
        for r in $(seq 1 "$ROUNDS"); do
            for k in 0 1; do
                side="${sides[$k]}"
                local key="${side%%:*}" root="${side#*:}"
                local d="$WORK/m4_${key}" cmd=() kqc kqdis
                kqc="$(m4_tool "$root" kqc nxc)"
                kqdis="$(m4_tool "$root" kqdis dnx)"
                mkdir -p "$d"
                local -a env_of=(env KOLOQ_STD_LIB="$root/lib" KOLOQ_STD_BIN="$root/bin" PATH="$root/bin:$PATH")
                case "$task" in
                    kqtc) cmd=("${env_of[@]}" "$kqc" -s "$src/toolchain" -f -d "$d" -c "$d/cache" -l "$root/lib" --kqs kqtc.kqs "$src/toolchain/kqtc") ;;
                    encoding) cmd=("${env_of[@]}" "$kqc" -s "$src/std" -f -d "$d/enc" -c "$d/enc_cache" -l "$root/lib" --kqs encoding.kqs "$src/std/encoding") ;;
                    kqdis) cmd=("${env_of[@]}" "$kqdis" "$d/kqtc.kqs" -o "$d/kqtc.kqa") ;;
                esac
                measure "m4_${task}_$key" "$WORK/m4_${task}_$key.out" -- "${cmd[@]}"
                if [ "$M_STATUS" != 0 ]; then failed=1; echo "M4 $task ($key) failed: $WORK/m4_${task}_$key.out(.err)"; continue; fi
                local m="$M_RSS"
                [ "$PLATFORM" = windows ] && m="$M_PRIV"
                if [ -z "${best[$k]:-}" ] || [ "$M_NS" -lt "${best[$k]}" ]; then best[$k]="$M_NS"; rss[$k]="$m"; fi
            done
        done
        if [ $failed = 1 ] || [ -z "${best[0]:-}" ] || [ -z "${best[1]:-}" ]; then
            json measure M4 item "$task" error "a run failed"
            md "| $task | **a run failed** | | | |"
        else
            json measure M4 item "$task" this "$(secs "${best[0]}")" base "$(secs "${best[1]}")" rss_this "${rss[0]}" rss_base "${rss[1]}"
            md "| \`$task\` | $(secs "${best[0]}") s | $(secs "${best[1]}") s | $(awk -v a="${best[1]}" -v b="${best[0]}" 'BEGIN { printf "%.1fx", a / b }') | $(mb "${rss[0]}") / $(mb "${rss[1]}") |"
        fi
        unset best rss
    done
    [ "$PLATFORM" = windows ] && md "" && md "(Windows: the memory is the job's peak private commit: the tools run through their launcher)"
}

# ---- M5 Actors and the collector ---------------------------------------------------------
m5() {
    md ""
    md "## M5 Actors and the collector"
    md ""
    compile "$HERE/programs/rss_floor.kq" rss_floor || return
    local floor_kqx="$KQX" ping_kqx t_floor=0 t_ping=0 r
    compile "$C99/bench/programs/bench_actor_ping.kq" bench_actor_ping || return
    ping_kqx="$KQX"
    for r in 1 2 3; do
        measure m5_floor "$WORK/m5_floor.out" -- "$KQVM" "$floor_kqx"
        { [ "$t_floor" = 0 ] || [ "$M_NS" -lt "$t_floor" ]; } && t_floor="$M_NS"
        measure m5_ping "$WORK/m5_ping.out" -- "$KQVM" "$ping_kqx"
        [ "$M_STATUS" = "$(expected_status bench_actor_ping)" ] || { md "(bench_actor_ping ended with $M_STATUS, not $(expected_status bench_actor_ping): $WORK/m5_ping.out.err)"; return; }
        { [ "$t_ping" = 0 ] || [ "$M_NS" -lt "$t_ping" ]; } && t_ping="$M_NS"
    done
    local lat
    lat="$(awk -v p="$t_ping" -v f="$t_floor" 'BEGIN { printf "%.1f", (p - f) / 3000 / 1000 }')"
    json measure M5 item "actor round trip" microseconds "$lat"
    md "| what | value |"
    md "|---|---:|"
    md "| actor round trip (3 000 \`await\`, the floor's time taken off) | $lat µs |"
    compile "$C99/bench/programs/bench_gc.kq" bench_gc || return
    measure m5_gc "$WORK/m5_gc.out" -- "$KQVM" "$KQX"
    if [ "$M_STATUS" = "$(expected_status bench_gc)" ]; then
        local gt yc mc
        gt="$(sed -n 's/^gc_time_total=//p' "$WORK/m5_gc.out" | tr -d '\r' | awk '{ printf "%.4f", $1 }')"
        yc="$(sed -n 's/^gc_young_count=//p' "$WORK/m5_gc.out" | tr -d '\r')"
        mc="$(sed -n 's/^gc_mature_count=//p' "$WORK/m5_gc.out" | tr -d '\r')"
        json measure M5 item "bench_gc" gc_time_total "$gt" young "$yc" mature "$mc" seconds "$(secs "$M_NS")"
        md "| \`bench_gc\`: 400 000 allocations | $(secs "$M_NS") s, collector $gt s ($yc young, $mc mature) |"
    else
        md "| \`bench_gc\` | **ended with $M_STATUS, not $(expected_status bench_gc)** |"
    fi
    sized "$C99/bench/programs/bench_compact_pause.kq" 20000 "$WORK/bench_compact_pause_20000.kq"
    compile "$WORK/bench_compact_pause_20000.kq" bench_compact_pause || return
    measure m5_cp "$WORK/m5_cp.out" -- "$KQVM" --heap-size 512M "$KQX"
    if [ "$M_STATUS" = 0 ]; then
        local line col com
        line="$(grep '^items' "$WORK/m5_cp.out" | tr -d '\r')"
        col="$(echo "$line" | awk '{print $4}')"
        com="$(echo "$line" | awk '{print $6}')"
        json measure M5 item "compaction" collect_us "$col" compact_us "$com"
        md "| a full collection / a compaction of 80 000 live items | $col µs / $com µs |"
    fi
    compile "$C99/bench/programs/bench_frag_actor.kq" bench_frag_actor || return
    measure m5_frag "$WORK/m5_frag.out" -- "$KQVM" "$KQX"
    if [ "$M_STATUS" = 0 ]; then
        local fr
        fr="$(grep '^window' "$WORK/m5_frag.out" | tr -d '\r')"
        json measure M5 item "fragmentation" line "$fr"
        md "| fragmentation (1 MiB heap, an actor's rolling window) | \`$fr\` |"
    else
        md "| fragmentation | **failed** ($WORK/m5_frag.out.err) |"
    fi
}

# ---- M6 A profile of kqc ---------------------------------------------------------------
m6() {
    md ""
    md "## M6 A sampled profile of \`kqc\` compiling \`encoding\`"
    md ""
    local kqprof="$KOLOQ_STD_BIN/koloq-prof$EXE" kqx="$KOLOQ_STD_BIN/kqx/kqc.kqx" d="$WORK/m6"
    [ -x "$kqprof" ] || { md "(no $kqprof)"; return; }
    rm -rf "$d" && mkdir -p "$d/plain" "$d/prof"
    # The profiler's cost is read against the same work, unprofiled: the same kqc, the same
    # sources and VM options, and M4's workers (the VM's default, one per core). A run with
    # other workers is not comparable: M4 against a one-worker profile read as a 6x slowdown.
    local -a args=(-s "$REPO/std" -f -l "$KOLOQ_STD_LIB" --kqs encoding.kqs)
    measure m6_plain "$d/plain/run.out" -- "$KQVM" --heap-size 2G "$kqx" \
        "${args[@]}" -d "$d/plain" -c "$d/plain/cache" "$REPO/std/encoding"
    [ "$M_STATUS" = 0 ] || { md "(the unprofiled run failed: $d/plain/run.out)"; return; }
    local plain="$M_NS"
    measure m6_prof "$d/prof/run.out" -- "$kqprof" run --quiet -o "$OUT/kqc_encoding.kqprof" \
        --vm-arg --heap-size --vm-arg 2G "$kqx" -- \
        "${args[@]}" -d "$d/prof" -c "$d/prof/cache" "$REPO/std/encoding"
    [ "$M_STATUS" = 0 ] || { md "(the profiled run failed: $d/prof/run.out)"; return; }
    local prof="$M_NS"
    "$kqprof" report --top 15 --sort self "$OUT/kqc_encoding.kqprof" >"$OUT/kqc_encoding.txt" 2>&1
    json measure M6 item "kqc encoding" plain "$(secs "$plain")" profiled "$(secs "$prof")" profile "kqc_encoding.kqprof"
    md "The same work unprofiled then profiled, with M4's workers: $(secs "$plain") s, then $(secs "$prof") s ($(awk -v a="$prof" -v b="$plain" 'BEGIN { printf "%.2fx", a / b }'))."
    md ""
    md "The profile: \`kqc_encoding.kqprof\` (beside this report); its 15 functions of most self time:"
    md ""
    md '```'
    sed -n '1,4p;/=== functions by self time/,/^$/p' "$OUT/kqc_encoding.txt" >>"$REPORT"
    md '```'
}

wants M1 && { echo "== M1 footprint"; m1; }
wants M2 && { echo "== M2 memory"; m2; }
wants M3 && { echo "== M3 against other languages"; check_load "M3"; m3; }
wants M4 && { echo "== M4 the tools"; check_load "M4"; m4; }
wants M5 && { echo "== M5 actors and the collector"; m5; }
wants M6 && { echo "== M6 profile"; m6; }
check_load "after"
md ""
md "## Load"
md ""
md '```'
cat "$OUT/load.txt" >>"$REPORT"
md '```'
# A run measured over the load limit says so under the report's title, not only in the
# Load section: its times are not those of a quiet machine.
if [ -n "${LOADED_STEPS:-}" ]; then
    awk -v note="**Busy machine, measured anyway (--allow-loaded)**: over the limit of $LIMIT per core at $LOADED_STEPS. The times are not those of a quiet machine." \
        'NR == 1 { print; print ""; print note; next } { print }' "$REPORT" >"$REPORT.tmp" && mv "$REPORT.tmp" "$REPORT"
fi
echo "report:  $REPORT"
echo "results: $JSONL"
