#!/usr/bin/env bash
#########################################################################################
# The language server against its sessions: every session of tests/lsp/sessions/ (JSON
# Lines, see lsp_session.kq) is played against the server, started as an editor starts
# it, and each answer and notification must be the expected one.
#
# The server is the native one (tools/kqlsp), built from this tree by the native kqc
# (build/kqc_choice.sh: the one installed, not older than its sources) and run on
# the C VM of this tree, with --sync so that a session does not depend on when an
# analysis ends -- and, for the sessions that do not depend on it, without --sync
# (the analyses run in an actor); the sources of the libraries it goes to (definition) are this tree's
# standard library (KOLOQ_LIB_SRC). kqtc.kqs and the programs are built with a cache kept from one run to
# the next ($KOLOQ_TEST_CACHE/lsp): an unchanged kqtc is not compiled again.
# KOLOQ_LSP_SERVER="<command>" plays the sessions against another server.
#
# --robustness: instead of the sessions, the analysis on code being written
# (robustness.kq): every source of the corpus (the standard library, kqtc, the
# tools, the programs of tests/vm/lang) cut and altered, one process per file
# with a time limit; a file whose analysis throws, crashes or does not end fails.
#
# --diagnostics: the diagnostics of the server against the compiler's
# (diagnostics_check.kq) on every program of tests/lang/core, tests/lang/code and
# tests/vm/lang, valid or refused: the same without a syntax error, the compiler's
# among the server's with one (the server goes on past it).
#
# --formatting: the formatting of the server (formatting_check.kq) on every source of
# the standard library, kqtc and the tools: the same tokens after it, the same text
# formatted again; the lines it changes printed.
#
# --audit: the fixed loads of the performance audit: the start of the
# process, the loads audit.kq measures inside the server on a small, a middle and the
# largest document of kqtc (or the files given), and a long session -- 1,000 edits of
# one document, --sync -- with the resident memory of the server.
#
# --bench: the latencies an editor feels (bench/lsp_bench.kq):
# the server started as an editor starts it, first hover, opening, hover, switching
# files, a hover during an analysis, an edit's diagnostics and the resident memory, on
# a unit of Vault and one of Money (Koloq-Samples, KOLOQ_SAMPLES, by default beside
# this repository), with and without --sync, the median of KQ_BENCH_RUNS runs (3). Times
# depend on the machine: run by hand, by no level of the checks.
#
# --properties: the properties of milestone D (properties.kq) on the corpus of
# --robustness -- definition, references and symbols on every file analysed without
# an error; renaming on the programs of tests/vm/lang: a few declarations of each
# renamed as the server renames them, each copy compiled by the native kqc and run on
# the C VM (rename_check.sh), its output the program's.
#
# Usage: run_lsp_checks.sh [<session>...]     (default: every session)
#        run_lsp_checks.sh --robustness [<file.kq>...]
#        run_lsp_checks.sh --diagnostics [<file.kq>...]
#        run_lsp_checks.sh --formatting [<file.kq>...]
#        run_lsp_checks.sh --properties [<file.kq>...]
#        run_lsp_checks.sh --audit [<file.kq>...]
#        run_lsp_checks.sh --bench
# Requires an active development environment (build/devenv.sh) with a built standard library.
# Exit code 0 = every session as expected.
#########################################################################################

set -uo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"          # toolchain/tests/lsp
TESTS="$(cd "$HERE/.." && pwd)"
REPO_ROOT="$(cd "$TESTS/../.." && pwd)"
source "$TESTS/lib/common.sh"

KQVM="${KOLOQ_C_VM:-$REPO_ROOT/vm/bin/kqvm}"
if [ ! -x "$KQVM" ]; then
    echo "error: the C VM is not built: $KQVM (make -C vm)" >&2
    exit 1
fi

WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT

# The native compiler builds the phase's code.
source "$REPO_ROOT/build/kqc_choice.sh"
KOLOQ_KQC=native kqc_choose || exit 1
KEEP="$KQ_CACHE/lsp"
mkdir -p "$KEEP/lib" "$KEEP/bin"
(cd "$KQ_TOOLCHAIN_DIR" && "${KQC_CMD[@]}" kqtc -c "$KEEP/cache-kqtc" -d "$KEEP/lib" -l "$KOLOQ_STD_LIB" \
    --kqs kqtc.kqs --quiet) >"$WORK/lib.log" 2>&1 || {
    echo "error: kqtc.kqs does not build:" >&2; tail -20 "$WORK/lib.log" >&2; exit 1; }

# prepared <session>: the session as it is played -- `@FIXTURES@` replaced by the
# directory of the files a session opens from disk (tests/lsp/fixtures), `@SCRATCH@` by
# a fresh copy of it, for a session that writes files (`write`); prints its path.
prepared() {
    mkdir -p "$WORK/played"
    # The paths as the server reads them (`C:/...` under Windows), and in a `file:`
    # URI with the `/` before a drive (`file:///C:/...`); unchanged elsewhere.
    local fx repo fxu repou sc scu
    fx="$(kq_native_path "$HERE/fixtures")"; repo="$(kq_native_path "$REPO_ROOT")"
    fxu="$fx"; case "$fxu" in /*) ;; *) fxu="/$fxu" ;; esac
    repou="$repo"; case "$repou" in /*) ;; *) repou="/$repou" ;; esac
    sc=""
    if grep -q "@SCRATCH@" "$1"; then
        sc="$(mktemp -d "$WORK/scratch.XXXXXX")"
        cp -R "$HERE/fixtures/." "$sc"
        sc="$(kq_native_path "$sc")"
    fi
    scu="$sc"; case "$scu" in /*) ;; *) scu="/$scu" ;; esac
    sed -e "s|file://@FIXTURES@|file://$fxu|g" -e "s|file://@REPO@|file://$repou|g" \
        -e "s|file://@SCRATCH@|file://$scu|g" -e "s|@SCRATCH@|$sc|g" \
        -e "s|@FIXTURES@|$fx|g" -e "s|@REPO@|$repo|g" "$1" >"$WORK/played/$(basename "$1")"
    echo "$WORK/played/$(basename "$1")"
}

# build_native <source> <name>: the program, built against kqtc.kqs; prints its .kqx.
build_native() {
    if ! "${KQC_CMD[@]}" "$1" -c "$KEEP/cache-$2" -d "$KEEP/bin" -l "$KEEP/lib" -l "$KOLOQ_STD_LIB" \
            --kqx "$2.kqx" --quiet >"$WORK/$2.log" 2>&1; then
        echo "error: $2 does not build:" >&2
        tail -20 "$WORK/$2.log" >&2
        return 1
    fi
    echo "$KEEP/bin/$2.kqx"
}

if [ "${1:-}" = "--robustness" ]; then
    shift
    ROBUST="$(build_native "$HERE/robustness.kq" robustness)" || exit 1
    if [ $# -gt 0 ]; then
        printf '%s\n' "$@" >"$WORK/files"
    else
        { find "$KQ_TOOLCHAIN_DIR/kqtc" "$KQ_TOOLCHAIN_DIR/../std" "$KQ_TOOLCHAIN_DIR/tools" -name '*.kq'
          find "$REPO_ROOT/tests/vm/lang/programs" -maxdepth 1 -name '*.kq'; } | sort >"$WORK/files"
    fi
    awk '{printf "%d\t%s\n", NR, $0}' "$WORK/files" >"$WORK/jobs"
    # A time limit without `timeout` (absent on macOS): an alarm, then the program.
    kq_run_jobs "$WORK/jobs" "$WORK/out" perl -e 'alarm shift; exec @ARGV' 900 "$KQVM" --heap-size 2G "$ROBUST"
    ok=0
    ko=0
    texts=0
    while IFS=$'\t' read -r n file; do
        line="$(head -1 "$WORK/out/$n.out" 2>/dev/null)"
        if [ -z "$line" ]; then
            ko=$((ko + 1))
            echo "CRASH or TIMEOUT $file"
        elif grep -q "^FAILURE" "$WORK/out/$n.out"; then
            ko=$((ko + 1))
            grep "^FAILURE" "$WORK/out/$n.out" | head -3
        else
            ok=$((ok + 1))
        fi
        texts=$((texts + $(echo "$line" | awk '{print $2+0}')))
    done <"$WORK/jobs"
    slowest="$(cat "$WORK"/out/*.out 2>/dev/null | grep -v "^FAILURE" | sort -k4 -n | tail -1)"
    echo "lsp robustness ok=$ok ko=$ko texts=$texts slowest: $slowest"
    [ "$ko" = 0 ]
    exit
fi
if [ "${1:-}" = "--properties" ]; then
    shift
    PROPS="$(build_native "$HERE/properties.kq" properties)" || exit 1
    # The kqtc.kqs of this tree before the installed one: the files of kqtc import its other modules.
    export KOLOQ_LIB_DIR="$KEEP/lib${KOLOQ_LIB_DIR:+:$KOLOQ_LIB_DIR}"
    if [ $# -gt 0 ]; then
        printf '%s\n' "$@" >"$WORK/files"
    else
        { find "$KQ_TOOLCHAIN_DIR/kqtc" "$KQ_TOOLCHAIN_DIR/../std" "$KQ_TOOLCHAIN_DIR/tools" -name '*.kq'
          find "$REPO_ROOT/tests/vm/lang/programs" -maxdepth 1 -name '*.kq'; } | sort >"$WORK/files"
    fi
    # Renaming on the programs only: each its own directory of renamed copies.
    : >"$WORK/jobs"
    n=0
    while IFS= read -r file; do
        n=$((n + 1))
        case "$file" in
            "$REPO_ROOT"/tests/vm/lang/programs/*)
                mkdir -p "$WORK/ren/$n"
                printf '%d\t--rename %s %s\n' "$n" "$WORK/ren/$n" "$file" >>"$WORK/jobs" ;;
            *) printf '%d\t%s\n' "$n" "$file" >>"$WORK/jobs" ;;
        esac
    done <"$WORK/files"
    kq_run_jobs "$WORK/jobs" "$WORK/out" perl -e 'alarm shift; exec @ARGV' 900 "$KQVM" --heap-size 2G "$PROPS"
    ok=0
    ko=0
    skipped=0
    : >"$WORK/renames"
    while IFS=$'\t' read -r n args; do
        file="${args##* }"
        if grep -q "^FAILURE" "$WORK/out/$n.out" 2>/dev/null; then
            ko=$((ko + 1))
            grep "^FAILURE" "$WORK/out/$n.out" | head -5
        elif grep -q "^ok " "$WORK/out/$n.out" 2>/dev/null; then
            ok=$((ok + 1))
            if [ -d "$WORK/ren/$n" ] && ls "$WORK/ren/$n"/[0-9]*.kq >/dev/null 2>&1; then
                printf '%d\t%s %s\n' "$n" "$file" "$WORK/ren/$n" >>"$WORK/renames"
            fi
        elif grep -q "^skip " "$WORK/out/$n.out" 2>/dev/null; then
            skipped=$((skipped + 1))
            head -1 "$WORK/out/$n.out"
        else
            ko=$((ko + 1))
            echo "CRASH or TIMEOUT $file"
        fi
    done <"$WORK/jobs"
    echo "lsp properties ok=$ok ko=$ko skipped=$skipped (definition, references, symbols)"
    # The renamed copies, compiled and run.
    export RENAME_KQC="${KQC_CMD[0]}" RENAME_KQVM="$KQVM"
    kq_run_jobs "$WORK/renames" "$WORK/rout" "$HERE/rename_check.sh"
    rok=0
    rko=0
    rskip=0
    copies=0
    while IFS=$'\t' read -r n args; do
        line="$(head -1 "$WORK/rout/$n.out" 2>/dev/null)"
        case "$line" in
            "ok "*) rok=$((rok + 1)); copies=$((copies + ${line##* })) ;;
            "skip "*) rskip=$((rskip + 1)) ;;
            *) rko=$((rko + 1)); echo "${line:-CRASH ${args%% *}}"
               grep -h "^renamed" "$WORK/out/$n.out" | sed 's/^/    /' ;;
        esac
    done <"$WORK/renames"
    echo "lsp rename ok=$rok ko=$rko skipped=$rskip copies=$copies"
    [ "$ko" = 0 ] && [ "$rko" = 0 ]
    exit
fi
if [ "${1:-}" = "--formatting" ]; then
    shift
    CHECK="$(build_native "$HERE/formatting_check.kq" formatting_check)" || exit 1
    if [ $# -gt 0 ]; then
        printf '%s\n' "$@" >"$WORK/files"
    else
        find "$KQ_TOOLCHAIN_DIR/kqtc" "$KQ_TOOLCHAIN_DIR/../std" "$KQ_TOOLCHAIN_DIR/tools" -name '*.kq' | sort >"$WORK/files"
    fi
    awk '{printf "%d\t%s\n", NR, $0}' "$WORK/files" >"$WORK/jobs"
    kq_run_jobs "$WORK/jobs" "$WORK/out" perl -e 'alarm shift; exec @ARGV' 300 "$KQVM" --heap-size 2G "$CHECK"
    ok=0
    ko=0
    lines=0
    while IFS=$'\t' read -r n file; do
        if grep -q "^ok \|^syntax " "$WORK/out/$n.out" 2>/dev/null; then
            ok=$((ok + 1))
            changed="$(awk '/^ok /{print $3}' "$WORK/out/$n.out")"
            lines=$((lines + ${changed:-0}))
            [ "${changed:-0}" != 0 ] && grep -v "^formatting ok=" "$WORK/out/$n.out"
        else
            ko=$((ko + 1))
            if [ -s "$WORK/out/$n.out" ]; then
                grep -v "^formatting ok=" "$WORK/out/$n.out" | head -6
            else
                echo "CRASH or TIMEOUT $file"
            fi
        fi
    done <"$WORK/jobs"
    echo "lsp formatting ok=$ok ko=$ko lines changed=$lines"
    [ "$ko" = 0 ]
    exit
fi
if [ "${1:-}" = "--diagnostics" ]; then
    shift
    CHECK="$(build_native "$HERE/diagnostics_check.kq" diagnostics_check)" || exit 1
    if [ $# -gt 0 ]; then
        printf '%s\n' "$@" >"$WORK/files"
    else
        find "$REPO_ROOT/tests/lang/core/programs" "$REPO_ROOT/tests/lang/code/programs" \
             "$REPO_ROOT/tests/vm/lang/programs" -maxdepth 1 -name '*.kq' | sort >"$WORK/files"
    fi
    awk '{printf "%d\t%s\n", NR, $0}' "$WORK/files" >"$WORK/jobs"
    kq_run_jobs "$WORK/jobs" "$WORK/out" perl -e 'alarm shift; exec @ARGV' 300 "$KQVM" --heap-size 2G "$CHECK"
    ok=0
    ko=0
    while IFS=$'\t' read -r n file; do
        if grep -q "^ok " "$WORK/out/$n.out" 2>/dev/null; then
            ok=$((ok + 1))
        else
            ko=$((ko + 1))
            if [ -s "$WORK/out/$n.out" ]; then
                grep -v "^diagnostics ok=" "$WORK/out/$n.out" | head -6
            else
                echo "CRASH or TIMEOUT $file"
            fi
        fi
    done <"$WORK/jobs"
    echo "lsp diagnostics ok=$ok ko=$ko"
    [ "$ko" = 0 ]
    exit
fi
RUNNER="$(build_native "$HERE/lsp_session.kq" lsp_session)" || exit 1
export KOLOQ_LIB_SRC="$KQ_TOOLCHAIN_DIR/../std"
if [ -n "${KOLOQ_LSP_SERVER:-}" ]; then
    # shellcheck disable=SC2206
    SERVER=($KOLOQ_LSP_SERVER)
else
    NXLSP="$(build_native "$KQ_TOOLCHAIN_DIR/tools/kqlsp/" koloq-lsp)" || exit 1
    SERVER=("$KQVM" --heap-size 2G "$NXLSP" --sync)
fi

if [ "${1:-}" = "--bench" ]; then
    BENCH="$(build_native "$HERE/bench/lsp_bench.kq" lsp_bench)" || exit 1
    NXLSP="$(build_native "$KQ_TOOLCHAIN_DIR/tools/kqlsp/" koloq-lsp)" || exit 1
    export KOLOQ_LIB_DIR="$KEEP/lib${KOLOQ_LIB_DIR:+:$KOLOQ_LIB_DIR}"
    SAMPLES="${KOLOQ_SAMPLES:-$(cd "$REPO_ROOT/.." && pwd)/Koloq-Samples}"
    if [ ! -d "$SAMPLES" ]; then
        echo "error: no Koloq-Samples at $SAMPLES (set KOLOQ_SAMPLES)" >&2
        exit 1
    fi
    status=0
    # <project> <a> <b>: two files of one unit.
    for unit in "Vault src/commands.kq src/storage.kq" "Money src/ui_desktop.kq src/win_accounts.kq"; do
        set -- $unit
        for mode in "" --sync; do
            echo "== $1 ($2, $3)${mode:+ $mode}"
            "$KQVM" --heap-size 512M "$BENCH" --runs "${KQ_BENCH_RUNS:-3}" "$SAMPLES/$1" "$SAMPLES/$1/$2" "$SAMPLES/$1/$3" \
                -- "$KQVM" --heap-size 2G "$NXLSP" $mode || status=1
        done
    done
    exit $status
fi

if [ "${1:-}" = "--audit" ]; then
    shift
    AUDIT="$(build_native "$HERE/audit.kq" audit)" || exit 1
    NXLSP="$(build_native "$KQ_TOOLCHAIN_DIR/tools/kqlsp/" koloq-lsp)" || exit 1
    export KOLOQ_LIB_DIR="$KEEP/lib${KOLOQ_LIB_DIR:+:$KOLOQ_LIB_DIR}"
    start=$(perl -MTime::HiRes=time -e 'print time')
    "$KQVM" --heap-size 2G "$NXLSP" --version >/dev/null
    end=$(perl -MTime::HiRes=time -e 'print time')
    echo "start of the process (--version): $(perl -e "printf '%.0f', ($end - $start) * 1000") ms"
    if [ $# -eq 0 ]; then
        set -- "$REPO_ROOT/tests/vm/lang/programs/01_hello_world.kq" \
               "$KQ_TOOLCHAIN_DIR/kqtc/lsp/features/hover.kq" \
               "$KQ_TOOLCHAIN_DIR/kqtc/codegen/expr/expr.kq" \
               "$KQ_TOOLCHAIN_DIR/tools/koloq/main.kq"
    fi
    "$KQVM" --heap-size 2G "$AUDIT" "$@"
    # The long session: 1,000 one-character edits of a document, each analysed.
    python3 - "$REPO_ROOT/tests/vm/lang/programs/13_inheritance.kq" >"$WORK/long.jsonl" <<'PYEOF'
import json, sys
path = sys.argv[1]
text = open(path, encoding="utf-8").read()
uri = "file://" + path
line = len(text.split("\n")) - 1
steps = [{"send": {"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {"capabilities": {}}}, "expect": {"jsonrpc": "2.0", "id": 1, "result": "<any>"}},
         {"send": {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": uri, "languageId": "koloq", "version": 1, "text": text}}}},
         {"expect_notification": {"jsonrpc": "2.0", "method": "textDocument/publishDiagnostics", "params": "<any>"}}]
for i in range(1000):
    steps.append({"send": {"jsonrpc": "2.0", "method": "textDocument/didChange", "params": {"textDocument": {"uri": uri, "version": i + 2}, "contentChanges": [{"range": {"start": {"line": line, "character": 0}, "end": {"line": line, "character": 0}}, "text": "/"}]}}})
    # Its diagnostics read: what the server writes does not pile up in the pipe.
    steps.append({"expect_notification": {"jsonrpc": "2.0", "method": "textDocument/publishDiagnostics", "params": "<any>"}})
steps.append({"send": {"jsonrpc": "2.0", "id": 2, "method": "shutdown"}, "expect": {"jsonrpc": "2.0", "id": 2, "result": None}})
steps.append({"send": {"jsonrpc": "2.0", "method": "exit"}})
for s in steps:
    print(json.dumps(s))
PYEOF
    start=$(perl -MTime::HiRes=time -e 'print time')
    "$KQVM" --heap-size 512M "$RUNNER" --timeout 3600000 "$WORK/long.jsonl" -- /usr/bin/time -l "$KQVM" --heap-size 2G "$NXLSP" --sync 2>"$WORK/long.time" | tail -1
    end=$(perl -MTime::HiRes=time -e 'print time')
    echo "long session: 1000 edits in $(perl -e "printf '%.1f', ($end - $start)") s, $(perl -e "printf '%.1f', ($end - $start)") ms per edit; resident memory: $(grep 'maximum resident' "$WORK/long.time" | awk '{printf "%.0f MB", $1/1048576}')"
    exit
fi

if [ $# -gt 0 ]; then
    # Absolute: the sessions are played from tests/lsp.
    SESSIONS=()
    for f in "$@"; do
        SESSIONS+=("$(cd "$(dirname "$f")" && pwd)/$(basename "$f")")
    done
else
    SESSIONS=("$HERE"/sessions/*.jsonl)
fi

ok=0
ko=0
for session in "${SESSIONS[@]}"; do
    session="$(prepared "$session")"
    if line="$(cd "$HERE" && "$KQVM" --heap-size 512M "$RUNNER" "$session" -- "${SERVER[@]}" 2>&1)"; then
        ok=$((ok + 1))
        # What a session asked to see ("<print>").
        echo "$line" | grep "^line " || true
    else
        ko=$((ko + 1))
        echo "$line"
    fi
done
echo "lsp sessions ok=$ok ko=$ko"
# The same server without --sync (the analyses in an actor) on the sessions whose
# answers do not depend on when an analysis ends: what crosses the actors.
if [ $# -eq 0 ] && [ -z "${KOLOQ_LSP_SERVER:-}" ]; then
    aok=0
    for name in lifecycle documents_utf16 documents_utf8 diagnostics early_requests stale_requests watched_files units_bound handover cancel references workspace fresh_references open_without_request actor_classes actor_classes_cache; do
        session="$(prepared "$HERE/sessions/$name.jsonl")"
        if line="$(cd "$HERE" && "$KQVM" --heap-size 512M "$RUNNER" --timeout 30000 "$session" -- "$KQVM" --heap-size 2G "$NXLSP" 2>&1)"; then
            aok=$((aok + 1))
        else
            ko=$((ko + 1))
            echo "async: $line"
        fi
    done
    # The sessions that hold only without --sync (sessions/async): a request cancelled while
    # an actor reads its answer.
    for session in "$HERE"/sessions/async/*.jsonl; do
        session="$(prepared "$session")"
        if line="$(cd "$HERE" && "$KQVM" --heap-size 512M "$RUNNER" --timeout 30000 "$session" -- "$KQVM" --heap-size 2G "$NXLSP" 2>&1)"; then
            aok=$((aok + 1))
        else
            ko=$((ko + 1))
            echo "async: $line"
        fi
    done
    echo "lsp sessions without --sync ok=$aok"
fi
[ "$ko" = 0 ]
