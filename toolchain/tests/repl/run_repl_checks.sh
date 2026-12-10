#!/usr/bin/env bash
#########################################################################################
# koloq-repl (tools/kqrepl, doc/tools/spec/koloq-repl) against its frozen sessions.
#
# Each session of sessions/ is given to koloq-repl on its standard input, as a person typing it
# would (one entry a line, an entry on several lines until its brackets close; @HERE@ is this
# directory); each script of keys/ is typed into its line editor (KOLOQ_REPL_KEYS); what koloq-repl
# writes on its standard output and its standard error, and its exit status, must be
# references/<session>.txt. The command line is checked too: --help, --version, a bad option.
# Each session of json/ is given to `koloq-repl --json`: a request a line, a response a
# line; the durations and the greeting's version are normalised.
#
# Usage: run_repl_checks.sh <lib dir> <bin dir>   (kq_prepare_lib, kq_prepare_tools)
#        UPDATE=1 rewrites references/ (review the diff, say why in the commit)
#########################################################################################
set -uo pipefail
LIB="${1:?usage: run_repl_checks.sh <lib dir> <bin dir>}"
BIN="${2:?usage: run_repl_checks.sh <lib dir> <bin dir>}"
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"          # toolchain/tests/repl
REFS="$HERE/references"
# What a session types (@HERE@) is read by koloq-repl, a native program: under Windows, the
# directory in its C:/ form (Git Bash's /c/... names nothing there).
HERE_NATIVE="$HERE"
WINDOWS=0
case "$(uname -s)" in
    MINGW*|MSYS*|CYGWIN*) HERE_NATIVE="$(cygpath -m "$HERE")"; WINDOWS=1 ;;
esac
WORK="$(cd "$(mktemp -d "${TMPDIR:-/tmp}/nxreplref.XXXXXX")" && pwd -P)"
trap 'rm -rf "$WORK"' EXIT

normalise() {
    sed -e 's/^koloq-repl [^ ]* (build [0-9]*[^)]*)$/koloq-repl <VERSION>/' -e 's/"duration_ms":[0-9]*/"duration_ms":0/g' -e 's/^{"koloq-repl":"[^"]*"/{"koloq-repl":"<VERSION>"/' -e "s|$HERE_NATIVE|<HERE>|g" -e "s|$HERE|<HERE>|g"
}

ok=0; ko=0
check() {   # check <name> <command...>: its output (stdout then stderr) and status vs references/<name>.txt
    local name="$1"; shift
    local out="$WORK/$name.out"
    { "$@" >"$WORK/$name.stdout" 2>"$WORK/$name.stderr"; echo "exit: $?" >"$WORK/$name.status"; }
    { cat "$WORK/$name.stdout"; echo "--- stderr"; cat "$WORK/$name.stderr"; cat "$WORK/$name.status"; } | normalise >"$out"
    # Under Windows, references/<name>.windows.txt when the session's answer is the system's
    # (path.Path's `win`); the POSIX one otherwise. UPDATE=1 under Windows writes that file only
    # when the output differs from the POSIX reference, and removes it when it no longer does.
    local ref="$REFS/$name.txt"
    if [ "$WINDOWS" = 1 ] && [ -f "$REFS/$name.windows.txt" ]; then
        ref="$REFS/$name.windows.txt"
    fi
    if [ "${UPDATE:-0}" = 1 ]; then
        if [ "$WINDOWS" = 0 ]; then
            cp "$out" "$REFS/$name.txt"
        elif cmp -s "$out" "$REFS/$name.txt"; then
            rm -f "$REFS/$name.windows.txt"; ref="$REFS/$name.txt"
        else
            cp "$out" "$REFS/$name.windows.txt"; ref="$REFS/$name.windows.txt"
        fi
    fi
    if cmp -s "$out" "$ref"; then
        ok=$((ok + 1))
    else
        ko=$((ko + 1))
        echo "FAILED $name"
        diff "$ref" "$out" | head -20
    fi
}

export KOLOQ_STD_LIB="$LIB"
for s in "$HERE"/sessions/*.in; do
    name="$(basename "$s" .in)"
    sed "s|@HERE@|$HERE_NATIVE|g" "$s" >"$WORK/$name.in"
    # many_types types about 160 entries, each compiled and loaded as a .kqd: 50 s on an
    # arm64 Mac at rest, about 230 s on a Windows x86_64 at rest, and twice that under the
    # load of a whole check. Every other session ends well within 300 s.
    limit=300
    [ "$name" = many_types ] && limit=900
    check "$name" perl -e "alarm $limit; exec @ARGV" "$BIN/koloq-repl" <"$WORK/$name.in"
done
# --json: one JSON request a line, one JSON response a line (durations set to 0).
for j in "$HERE"/json/*.jsonl; do
    name="json_$(basename "$j" .jsonl)"
    check "$name" perl -e 'alarm 300; exec @ARGV' "$BIN/koloq-repl" --json <"$j"
done
# The line editor, its keys from a script (KOLOQ_REPL_KEYS: one key a line, see
# tools/kqrepl/editor.kq), with a history of its own (KOLOQ_REPL_HISTORY).
for k in "$HERE"/keys/*.keys; do
    name="keys_$(basename "$k" .keys)"
    check "$name" env KOLOQ_REPL_KEYS="$k" KOLOQ_REPL_HISTORY="$WORK/$name.history" perl -e 'alarm 300; exec @ARGV' "$BIN/koloq-repl" </dev/null
done
check cli_help "$BIN/koloq-repl" --help
check cli_version "$BIN/koloq-repl" --version
check cli_bad "$BIN/koloq-repl" --bogus
echo "repl sessions: ok=$ok ko=$ko"
[ "$ko" -eq 0 ]
