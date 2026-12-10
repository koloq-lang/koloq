#!/usr/bin/env bash
#########################################################################################
# kqvm-dbg against its frozen DAP sessions (C2 harness port, H4), without Python.
#
# tests/dap/sessions/*.jsonl are kqvm-dbg's sessions of the tests of tests/dap, recorded
# while those tests passed (dap_client.py, KQ_DAP_NATIVE_RECORD) and generalised where
# two runs differ: a value that varies is `<any>`, a thread, frame or variables
# reference a later request reuses is captured (`<capture:cN>` ... `$cN`). The runner,
# toolchain/tests/dap/dap_session.kq, plays each one against `kqvm-dbg --dap-server` and
# compares by content (dap_session.kq's header has the format).
#
# The programs of tests/dap/programs are compiled into a work directory as conftest.py
# does; the sessions write it <NXDAP_WORK>.
#
# Usage: tests/dap/run_dap_sessions.sh [<session.jsonl>...]   (default: every session)
# Prints one line per failed session, then `dap sessions: ok=N ko=M`; exit 0 or 1.
# Requires KOLOQ_STD_BIN (the native kqc) and KOLOQ_STD_LIB; bin/kqvm and bin/kqvm-dbg built.
#########################################################################################
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$HERE/../.." && pwd)"
KQVM="$REPO/vm/bin/kqvm"
KQVMDBG="$REPO/vm/bin/kqvm-dbg"
# KQ_DAP_KQVMDBG: another adapter (tests/vm/tsan/run.sh gives kqvm-dbg built under ThreadSanitizer)
[ -n "${KQ_DAP_KQVMDBG:-}" ] && KQVMDBG="$KQ_DAP_KQVMDBG"
SESSIONS="$HERE/sessions"
# Windows: the tree's VM is KOLOQ_C_VM, vm/build/win/kqvm.exe.
case "${KOLOQ_C_VM:-}" in
    */kqvm.exe) KQVM="$KOLOQ_C_VM"; KQVMDBG="${KOLOQ_C_VM%kqvm.exe}kqvm-dbg.exe" ;;
esac
work="$(cd "$(mktemp -d "${TMPDIR:-/tmp}/nxdap.XXXXXX")" && pwd -P)"
trap 'rm -rf "$work"' EXIT

if ! "$KOLOQ_STD_BIN/kqc" "$REPO/toolchain/tests/dap/dap_session.kq" -s "$REPO/toolchain/tests/dap" -f \
        -d "$work/runner" -l "$KOLOQ_STD_LIB" --kqx dap_session.kqx --quiet; then
    echo "dap sessions: FAILED -- the runner does not build"
    exit 1
fi
for data in "$HERE"/programs/*.txt; do                  # a session's input files (stdinFile)
    [ -e "$data" ] && cp "$data" "$work/"
done
# a module of tests/dap/programs (a directory) is built as a dynamic library, which the programs
# that import it link: a session sees types the VM imports when it loads the library
for dir in "$HERE"/programs/*/; do
    [ -d "$dir" ] || continue
    lib="$(basename "$dir")"
    mkdir -p "$work/src/$lib"
    cp "$dir"*.kq "$work/src/$lib/"
    if ! "$KOLOQ_STD_BIN/kqc" -s "$work/src" -f -d "$work" -l "$KOLOQ_STD_LIB" --kqd "$lib" --quiet; then
        echo "dap sessions: FAILED -- tests/dap/programs/$lib/ does not build"
        exit 1
    fi
done
for src in "$HERE"/programs/*.kq; do
    name="$(basename "$src" .kq)"
    cp "$src" "$work/$name.kq"
    if ! (cd "$work" && "$KOLOQ_STD_BIN/kqc" "$name.kq" -s "$work/b_$name" -f -d "$work" \
            -l "$work" -l "$KOLOQ_STD_LIB" --kqx "$name.kqx" --quiet); then
        echo "dap sessions: FAILED -- tests/dap/programs/$name.kq does not build"
        exit 1
    fi
done

# hello.kq built again away from its source, as `kqc hello.kq --kqx hello` puts it in output/: a
# program of no package, whose source the debugger finds through the root "" of sourceRoots
if ! (cd "$work" && "$KOLOQ_STD_BIN/kqc" hello.kq -s "$work/b_output" -f -d "$work/output" \
        -l "$work" -l "$KOLOQ_STD_LIB" --kqx hello.kqx --quiet); then
    echo "dap sessions: FAILED -- tests/dap/programs/hello.kq does not build into output/"
    exit 1
fi

ok=0; ko=0
sessions=("$@")
if [ ${#sessions[@]} -eq 0 ]; then
    sessions=("$SESSIONS"/*.jsonl)
fi
for s in "${sessions[@]}"; do
    if [ "${UPDATE:-0}" = 1 ]; then
        # a regeneration that stops halfway writes a truncated session, which would then pass: said, and counted
        if ! up="$("$KQVM" "$work/runner/dap_session.kqx" --update "$SESSIONS/$(basename "$s")" "$s" "$work" -- "$KQVMDBG" --dap-server 2>&1)"; then
            ko=$((ko + 1)); echo "UPDATE $up" | head -3 | cut -c1-400
            continue
        fi
    fi
    target="$s"
    [ "${UPDATE:-0}" = 1 ] && target="$SESSIONS/$(basename "$s")"
    out="$("$KQVM" "$work/runner/dap_session.kqx" "$target" "$work" -- "$KQVMDBG" --dap-server 2>&1)"
    case "$out" in
        ok*) ok=$((ok + 1)) ;;
        *) ko=$((ko + 1)); echo "$out" | head -3 | cut -c1-400 ;;
    esac
done
echo "dap sessions: ok=$ok ko=$ko"
[ "$ko" -eq 0 ]
