#!/usr/bin/env bash
# Copyright (c) 2026 Koloq contributors
# SPDX-License-Identifier: MIT OR Apache-2.0
#########################################################################################
# Koloq Native Tools Builder (tools/*)
# ------------------------------------
#
# Builds the standalone native Koloq tools:
#   - kqdis   : The native disassembler (toolchain/tools/kqdis/)
#   - kqa   : The native NXA assembler (toolchain/tools/kqa/)
#   - kql   : The native linker (toolchain/tools/kql/)
#   - koloq-dbg : The native interactive debugger (toolchain/tools/kqdbg/)
#   - koloq-doc : The native documentation tool (toolchain/tools/kqdoc/)
#   - koloq-lsp : The native language server (toolchain/tools/kqlsp/)
#   - koloq-mcp : The MCP server for assistants (toolchain/tools/kqmcp/)
#
# Each tool is a Koloq PROGRAM, not a native binary, so it installs as two
# pieces:
#
#   <out>/kqx/<tool>.kqx   the program itself
#   <out>/<tool>           the launcher (vm/src/launcher/), copied under the tool's
#                          name, with <out>/<tool>.launch: it runs the program on the VM
#
# so that typing `kqdis file.kqx` works like any other command instead of
# `kqvm --heap-size 512M .../kqdis.kqx file.kqx`. The .kqx files live in their own
# subdirectory rather than beside the launchers because they are not commands:
# nothing should be tempted to run one directly, and `ls <out>` should show
# what you can actually type.
#
# Adding a tool is one entry in KOLOQ_TOOLS below -- the .kqx build and the
# launcher are both derived from it.
#
# Requires an active development environment (build/devenv.sh), which sets
# KOLOQ_STD_LIB and KOLOQ_STD_BIN.
#
# Built with the native kqc by default, the published seed with KOLOQ_KQC=seed
# (build/kqc_choice.sh); KOLOQ_TOOLS_ONLY="<tool> ..." builds only those (the
# seed stage, `build/build.sh seed`, builds kqc with the seed compiler).
# KOLOQ_BUILD_JOBS bounds the tools compiled at a time (default: one per 2 GB of
# memory, at most the CPUs).
#
# Usage:
#   build/build_tools.sh [<output-bin-dir>]
#
# <output-bin-dir> defaults to KOLOQ_STD_BIN (pass an explicit directory to override,
# e.g. for a scratch/CI build that shouldn't touch the installed toolchain).
#########################################################################################

set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
TOOLCHAIN="$(cd "$HERE/../toolchain" && pwd)"

if [ -z "${KOLOQ_STD_LIB:-}" ]; then
    echo "Error: KOLOQ_STD_LIB is not set (activate the development environment first: build/devenv.sh, doc/BUILDING.md section 2)" >&2
    exit 1
fi

OUT_BIN_DIR="${1:-}"
if [ -z "$OUT_BIN_DIR" ]; then
    if [ -z "${KOLOQ_STD_BIN:-}" ]; then
        echo "Error: KOLOQ_STD_BIN is not set, and no output directory was given." >&2
        echo "  Activate the development environment (build/devenv.sh, doc/BUILDING.md" >&2
        echo "  section 2), or give the directory to install into." >&2
        exit 1
    fi
    OUT_BIN_DIR="$KOLOQ_STD_BIN"
fi

mkdir -p "$OUT_BIN_DIR"

echo "=========================================="
echo " Building Koloq Native Tools"
echo " Output directory: $OUT_BIN_DIR"
echo "=========================================="

# The tools to build: "<name> <source-dir-relative-to-toolchain>".
# Each tool's heap is the `heap-size` of its koloq.toml ([package]): what the launcher
# passes to `kqvm`, and the default the program declares (kqc --heap-size), so that a tool
# installed from its .kqp has the same heap. The VM's own default is 1 MB, far too small
# for a tool that reads a whole module into an object graph. It costs nothing to be
# generous -- the arena is lazily zeroed (pal_alloc_zeroed), so an untouched 512 MB heap
# has the same resident size as an untouched 1 MB one, measured.
KOLOQ_TOOLS=(
    "kqdis   tools/kqdis"
    "kqa   tools/kqa"
    "kql   tools/kql"
    "kqdbg tools/kqdbg"
    "kqdoc tools/kqdoc"
    "kqcldr tools/kqcldr"
    # The compiler. Like kqdis/kqa/kql, it runs from its launcher, here
    # $KOLOQ_STD_BIN/kqc, and the build
    # scripts build with it (build/kqc_choice.sh).
    "kqc   tools/kqc"
    # The package manager (doc/tools/spec/koloq), installed beside the others. It
    # compiles in its process, the
    # native compiler's heap with it.
    "koloq tools/koloq"
    # Installs and runs Koloq applications (doc/tools/spec/kqapp): the runtime's tool,
    # without the compiler.
    "kqapp tools/kqapp"
    # The language server: an editor starts it (VS Code: koloq.languageServer).
    "kqlsp tools/kqlsp"
    # The toolchain's test runner: the gate's sweeps.
    "kqsweep tools/kqsweep"
    # The MCP server for assistants (doc/tools/spec/koloq-mcp/): it compiles in process, as kqc.
    "kqmcp tools/kqmcp"
    # The profiler (doc/tools/spec/koloq-prof/): runs a program on kqvm-prof, reads its profile.
    "kqprof tools/kqprof"
    # The REPL (doc/tools/spec/koloq-repl/): it compiles each entry in process, as kqc.
    "kqrepl tools/kqrepl"
)
# The heap of the tool whose sources are toolchain/<srcdir>: its koloq.toml's heap-size.
# koloq_names <tool>: the tool's names in the Koloq set (koloq <command> runs koloq-<command>,
# koloq's dispatcher; the low-level tools have a short name too: kqc, kqa, kql, kqdis); "" for none.
koloq_names() {
    case "$1" in
        koloq) echo koloq ;; kqapp) echo kqapp ;; kqc) echo koloq-compile kqc ;; kqa) echo koloq-asm kqa ;;
        kql) echo koloq-link kql ;; kqdis) echo koloq-dis kqdis ;; kqrepl) echo koloq-repl ;; kqlsp) echo koloq-lsp ;;
        kqdbg) echo koloq-dbg ;; kqprof) echo koloq-prof ;; kqdoc) echo koloq-doc ;; kqmcp) echo koloq-mcp ;;
        kqsweep) echo koloq-sweep ;; kqcldr) echo koloq-cldr ;; *) echo "" ;;
    esac
}

heap_of() {
    local h
    h="$(sed -n 's/^heap-size *= *"\([0-9]*[KMG]\)".*/\1/p' "$TOOLCHAIN/$1/koloq.toml" | head -1)"
    if [ -z "$h" ]; then
        echo "Error: $TOOLCHAIN/$1/koloq.toml has no heap-size in [package]" >&2
        exit 1
    fi
    printf '%s\n' "$h"
}
if [ -n "${KOLOQ_TOOLS_ONLY:-}" ]; then
    only=()
    for entry in "${KOLOQ_TOOLS[@]}"; do
        read -r tool srcdir <<< "$entry"
        case " $KOLOQ_TOOLS_ONLY " in *" $tool "*) only+=("$entry") ;; esac
    done
    KOLOQ_TOOLS=("${only[@]}")
fi

# shellcheck source=kqc_choice.sh
source "$HERE/kqc_choice.sh"
# shellcheck source=../vm/build/win_install.sh
source "$HERE/../vm/build/win_install.sh"
kqc_choose || exit 1
# The names of its options (a published seed may know only the earlier ones).
kqc_option_names
# The sum of the sources kqc is built from, taken before the build: written beside it when it is
# installed (kqc_choose compares it), never ahead of a source edited meanwhile.
KQC_SRCSUM="$(kqc_sources_sum)"

KQX_DIR="$OUT_BIN_DIR/kqx"
mkdir -p "$KQX_DIR"

ON_WINDOWS=0
case "$(uname -s)" in
    MINGW*|MSYS*|CYGWIN*) ON_WINDOWS=1 ;;
esac
# The launcher (vm/src/launcher/: koloq_launcher_posix.c, koloq_launcher_win32.c),
# installed by `build.sh kqvm`, copied under each tool's name.
LAUNCHER_EXE=""
[ "$ON_WINDOWS" = 1 ] && LAUNCHER_EXE=".exe"
TRAMPOLINE="$OUT_BIN_DIR/koloq-launcher$LAUNCHER_EXE"
# Another output directory than KOLOQ_STD_BIN (the native suite's tool cache) takes
# the launcher `build.sh kqvm` installed there.
if [ ! -f "$TRAMPOLINE" ] && [ -f "${KOLOQ_STD_BIN:-}/koloq-launcher$LAUNCHER_EXE" ]; then
    cp "$KOLOQ_STD_BIN/koloq-launcher$LAUNCHER_EXE" "$TRAMPOLINE"
fi
# A fresh environment's seed step comes before `build.sh kqvm` installs it: on POSIX the
# launcher (libc only) is built here.
if [ ! -f "$TRAMPOLINE" ] && [ "$ON_WINDOWS" = 0 ]; then
    make -s -C "$HERE/../vm" bin/koloq-launcher >/dev/null &&
        cp "$HERE/../vm/bin/koloq-launcher" "$TRAMPOLINE"
fi
if [ ! -f "$TRAMPOLINE" ]; then
    echo "Error: $TRAMPOLINE is missing -- build and install the VM first: build/build.sh kqvm" >&2
    exit 1
fi

# How the toolchain is built: by koloq, from the workspace
# toolchain/koloq.toml -- it rebuilds only what changed (a build with nothing changed
# takes no time) -- when a native koloq is installed in the output directory and every
# tool is asked for. Directly otherwise, kqc on each tool (the step below): the seed
# of a fresh checkout (KOLOQ_TOOLS_ONLY, build/build.sh seed), a tool directory
# without its koloq yet (the native suite's cache), KOLOQ_BUILD_DIRECT=1. The selfhost
# stage checks that both give the same tools.
KQ_KOLOQ_LAUNCHER="$OUT_BIN_DIR/koloq"
[ "$ON_WINDOWS" = 1 ] && KQ_KOLOQ_LAUNCHER="$OUT_BIN_DIR/koloq.exe"
BUILD_WITH=direct
if [ -z "${KOLOQ_TOOLS_ONLY:-}" ] && [ "${KOLOQ_BUILD_DIRECT:-0}" != 1 ] \
        && [ "${KOLOQ_KQC:-native}" = native ] && [ -x "$KQ_KOLOQ_LAUNCHER" ]; then
    BUILD_WITH=koloq
fi
BUILD_TMP="$(mktemp -d)"
trap 'rm -rf "$BUILD_TMP"' EXIT
mkdir -p "$BUILD_TMP/out"

if [ "$BUILD_WITH" = koloq ]; then
    # koloq runs the installed kqc (subprocess mode): the compiler kqc_choice.sh just
    # checked against its sources -- its own compiler, in process, may be older.
    TARGET_DIR="${KOLOQ_TOOLS_TARGET_DIR:-$TOOLCHAIN/target}"
    echo "==> Building kqtc and ${#KOLOQ_TOOLS[@]} native tool(s) with koloq (target: $TARGET_DIR)"
    # koloq reads the configuration schemas the standard library just installed: one written
    # in a grammar newer than the installed koloq stops it before anything is compiled. The
    # tools are then built directly, once, as the seed builds them; the next build uses the
    # koloq that reads them.
    if ! PATH="$OUT_BIN_DIR:$PATH" KOLOQ_COMPILE_MODE=subprocess \
            "$KQ_KOLOQ_LAUNCHER" build -C "$TOOLCHAIN" --target-dir "$TARGET_DIR" 2>"$BUILD_TMP/koloq.err"; then
        cat "$BUILD_TMP/koloq.err" >&2
        if grep -q "^error: .*/policy/[^/:]*\.schema\.toml:[0-9]*: " "$BUILD_TMP/koloq.err"; then
            echo "==> The installed koloq does not read the standard library's configuration schemas: the tools are built directly"
            rm -rf "$BUILD_TMP"
            KOLOQ_BUILD_DIRECT=1 exec bash "$0"
        fi
        # toolchain/koloq.lock is not tracked: one an earlier koloq wrote is rewritten, once.
        if [ "${KQ_TOOLCHAIN_RELOCKED:-0}" != 1 ] && grep -q 'run `koloq lock`' "$BUILD_TMP/koloq.err"; then
            echo "==> toolchain/koloq.lock was written by an earlier koloq: rewritten"
            PATH="$OUT_BIN_DIR:$PATH" "$KQ_KOLOQ_LAUNCHER" lock -C "$TOOLCHAIN" || exit 1
            rm -rf "$BUILD_TMP"
            KQ_TOOLCHAIN_RELOCKED=1 exec bash "$0"
        fi
        exit 1
    fi
    cat "$BUILD_TMP/koloq.err" >&2
    if [ "${KQTC_PREBUILT:-0}" != 1 ]; then
        cp "$TARGET_DIR/debug/kqtc.kqs" "$KOLOQ_STD_LIB/kqtc.kqs"
    fi
    for entry in "${KOLOQ_TOOLS[@]}"; do
        read -r tool srcdir <<< "$entry"
        cp "$TARGET_DIR/debug/$tool.kqx" "$BUILD_TMP/out/$tool.kqx"
    done
else
# 1. Build kqtc.kqs (always rebuilt, not just when missing -- a stale kqtc.kqs left over
#    from a previous stdlib build silently mismatches on symbol names once the stdlib is
#    rebuilt, e.g. after a mangling-scheme change; rebuilding it here every time is cheap
#    and avoids that whole class of bug)
#    KQTC_PREBUILT=1 skips it: the test scripts give a library directory whose
#    kqtc.kqs they have just built from these sources (tests/lib/common.sh).
if [ "${KQTC_PREBUILT:-0}" = 1 ]; then
    echo "==> [1/2] kqtc.kqs: prebuilt in $KOLOQ_STD_LIB"
else
    echo "==> [1/2] Building prerequisite: kqtc.kqs"
    "$HERE/build_kqtc.sh" "$KOLOQ_STD_LIB"
fi

# 2. Build each tool's .kqx into <out>/kqx/, then generate its launcher.
echo "==> [2/2] Building ${#KOLOQ_TOOLS[@]} native tool(s)"
# The tools do not depend on one another: they are compiled side by side, each
# with a cache directory of its own, then installed in turn -- written aside
# first: the native kqc compiling them runs from $KQX_DIR/kqc.kqx.
# At most KOLOQ_BUILD_JOBS at a time: a native kqc takes 0.2 to 1.8 GB (measured),
# so the default is one compilation per 2 GB of memory, no more than the CPUs.
build_jobs() {
    if [ -n "${KOLOQ_BUILD_JOBS:-}" ]; then
        echo "$KOLOQ_BUILD_JOBS"
        return
    fi
    local mem_kb cpus jobs
    mem_kb="$(sysctl -n hw.memsize 2>/dev/null | awk '{print int($1 / 1024)}')"
    [ -n "$mem_kb" ] || mem_kb="$(awk '/^MemTotal:/ {print $2}' /proc/meminfo 2>/dev/null)"
    cpus="$(sysctl -n hw.ncpu 2>/dev/null || nproc 2>/dev/null || echo 4)"
    jobs=$(( ${mem_kb:-8388608} / 2097152 ))
    [ "$jobs" -ge 1 ] || jobs=1
    [ "$jobs" -le "$cpus" ] || jobs=$cpus
    echo "$jobs"
}
JOBS="$(build_jobs)"
pids=()
status=0
waited=0
# Wait for the oldest compilation still running; on a failure, its log and its name
# (the log is empty when quiet: rebuild that tool by hand to see why).
wait_oldest() {
    local done_tool
    read -r done_tool _ _ <<< "${KOLOQ_TOOLS[$waited]}"
    if ! wait "${pids[$waited]}"; then
        cat "$BUILD_TMP/$done_tool.log" >&2
        echo "Error: $done_tool did not build" >&2
        status=1
    fi
    waited=$((waited + 1))
}
for entry in "${KOLOQ_TOOLS[@]}"; do
    read -r tool srcdir <<< "$entry"
    # A free slot first: the oldest compilation still running is waited for.
    while [ $(( ${#pids[@]} - waited )) -ge "$JOBS" ]; do
        wait_oldest
    done
    # --package-name: each tool's package (its koloq.toml names it as the tool), which
    # the DEBUG section records as koloq's build does (the selfhost stage compares them).
    "${KQC_CMD[@]}" "$TOOLCHAIN/$srcdir/" -f \
        -l "$KOLOQ_STD_LIB" \
        -c "$BUILD_TMP/$tool" \
        -d "$BUILD_TMP/out" \
        "$KQC_KQX" "$tool.kqx" --package-name "$tool" --heap-size "$(heap_of "$srcdir")" \
        --clean-objects "$KQC_QUIET" >"$BUILD_TMP/$tool.log" 2>&1 &
    pids+=($!)
done
while [ "$waited" -lt "${#pids[@]}" ]; do
    wait_oldest
done
[ $status -eq 0 ] || exit 1

fi

for entry in "${KOLOQ_TOOLS[@]}"; do
    read -r tool srcdir <<< "$entry"

    echo "    - $tool.kqx ($srcdir)"
    mv "$BUILD_TMP/out/$tool.kqx" "$KQX_DIR/$tool.kqx"
    if [ "$tool" = kqc ]; then
        printf '%s\n' "$KQC_SRCSUM" >"$KQX_DIR/kqc.srcsum"
    fi

    # A copy left directly in the bin directory by a build that predates the
    # kqx/ subdirectory would otherwise sit there forever, and it is exactly
    # the kind of stale artifact the parity harness once compared by mistake.
    rm -f "$OUT_BIN_DIR/$tool.kqx"

    heap="$(heap_of "$srcdir")" || exit 1
    names="$(koloq_names "$tool")"
    first="${names%% *}"
    launcher="$OUT_BIN_DIR/$first"

    # The launcher copied under each of the tool's commands (koloq_names: koloq-compile and
    # kqc for the compiler...), driven by <command>.launch: the VM, the default heap
    # (KOLOQ_<COMMAND>_HEAP_SIZE overrides it) and the program, which keeps the tool's name
    # (kqx/kqc.kqx). A launcher left under the tool's own name by an earlier build is removed:
    # only the commands are installed. Windows installs each as <command>.exe (CreateProcess
    # runs only a .exe).
    if [ "$ON_WINDOWS" = 1 ]; then
        # Remove a bash launcher from an earlier build FIRST: Git Bash's rm
        # silently adds ".exe" to a name that does not exist, so `rm -f kqdis`
        # run after the copy deletes the kqdis.exe just installed. It fails on a tool
        # that runs (an editor's koloq-lsp), and win_install deals with that one.
        rm -f "$OUT_BIN_DIR/$tool" "$OUT_BIN_DIR/$tool.exe" "$OUT_BIN_DIR/$tool.launch" 2>/dev/null || true
        for koloq in $names; do
            rm -f "$OUT_BIN_DIR/$koloq" 2>/dev/null || true
            win_install "$TRAMPOLINE" "$OUT_BIN_DIR/$koloq.exe"
            printf '# GENERATED by build/build_tools.sh -- do not edit.\nvm=kqvm\nheap=%s\nkqx=kqx\\%s.kqx\n' \
                "$heap" "$tool" > "$OUT_BIN_DIR/$koloq.launch"
        done
        echo "      -> $KQX_DIR/$tool.kqx  +  $names"
        continue
    fi

    rm -f "$OUT_BIN_DIR/$tool" "$OUT_BIN_DIR/$tool.launch"
    # A tool that runs (an editor's language server) cannot be overwritten in place: the
    # copy is renamed over it, the running process keeps the old file.
    for koloq in $names; do
        cp "$TRAMPOLINE" "$OUT_BIN_DIR/$koloq.new.$$" && chmod +x "$OUT_BIN_DIR/$koloq.new.$$" &&
            mv -f "$OUT_BIN_DIR/$koloq.new.$$" "$OUT_BIN_DIR/$koloq"
        printf '# GENERATED by build/build_tools.sh -- do not edit.\nvm=kqvm\nheap=%s\nkqx=kqx/%s.kqx\n' \
            "$heap" "$tool" > "$OUT_BIN_DIR/$koloq.launch"
    done
    echo "      -> $KQX_DIR/$tool.kqx  +  $names"
done

# 3. Compile standard CLDR dataset into cldr.ncdat if source exists
# Not when koloq-cldr was not among the tools just built: the seed of a fresh
# environment builds kqc alone (KOLOQ_TOOLS_ONLY=kqc), and the dataset is
# compiled by the full tools step that follows it.
CLDR_SRC_DIR="$HERE/../std/locale/cldr"
# An koloq-cldr installed by an earlier build is not one just built: with KOLOQ_TOOLS_ONLY,
# the dataset waits for a step that builds nxcldr.
cldr_built=1
if [ -n "${KOLOQ_TOOLS_ONLY:-}" ]; then
    case " $KOLOQ_TOOLS_ONLY " in *" kqcldr "*) ;; *) cldr_built=0 ;; esac
fi
if [ -d "$CLDR_SRC_DIR" ] && [ -x "$OUT_BIN_DIR/koloq-cldr" ] && [ "$cldr_built" = 1 ]; then
    # locale's resource (build/build_stdlib.sh installed the committed copy).
    mkdir -p "$KOLOQ_STD_LIB/resources/locale"
    echo "==> Compiling standard CLDR dataset to $KOLOQ_STD_LIB/resources/locale/cldr.ncdat"
    "$OUT_BIN_DIR/koloq-cldr" compile -i "$CLDR_SRC_DIR" -o "$KOLOQ_STD_LIB/resources/locale/cldr.ncdat"
fi

echo "=========================================="
echo " All native tools built successfully!"
echo "=========================================="
