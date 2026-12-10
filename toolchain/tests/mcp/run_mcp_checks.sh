#!/usr/bin/env bash
#########################################################################################
# koloq-mcp (tools/kqmcp, doc/tools/spec/koloq-mcp/) against its frozen sessions.
#
# Each session of sessions/ (JSON Lines: one MCP message a line) is sent to koloq-mcp on its
# standard input, as a client sends it; what koloq-mcp writes on standard output, and its
# exit status, must be references/<session>.txt. The jobs below give each session its
# options and its documentation:
#   fixture  KOLOQ_STD_DOC holds the Markdown archive of tests/doc/archive (`koloq-doc
#            markdown`), so that the guide's results do not depend on the real guide
#   none     KOLOQ_STD_DOC has no archive (2.21 rule 2)
# and, for the project tools (2.7 to 2.9, 2.15, 2.16, 2.5 rule 1), the project of
# projects/ koloq-mcp is started on (--project): a copy of projects/ for each session,
# which its calls may change (koloq_add, target/), with a KOLOQ_HOME of its own;
# `nolock` is projects/app without its koloq.lock (2.7 rule 1).
# The standard library is the one prepared for the suite (<lib dir>): koloq_doc and
# koloq_search_stdlib read its documentation, so a change of a documentation comment the
# sessions look at changes a reference (rebuild with UPDATE=1, read the diff).
# The command line (1.1, 1.5) is checked too: --help, --version, a bad option, a
# --project without a project.
#
# Times and paths are normalised: `"duration_ms":<n>` is `0`, the session's directory
# is <DIR>. koloq-mcp runs in an empty directory (no project) with KOLOQ_MCP_TEST_SECRET set,
# which koloq_run_snippet must not pass on (4.2).
#
# Usage: run_mcp_checks.sh <lib dir> <bin dir>   (nx_prepare_lib, nx_prepare_tools)
#        UPDATE=1 rewrites references/ (review the diff, say why in the commit)
#########################################################################################
set -uo pipefail
LIB="${1:?usage: run_mcp_checks.sh <lib dir> <bin dir>}"
BIN="${2:?usage: run_mcp_checks.sh <lib dir> <bin dir>}"
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"          # toolchain/tests/mcp
REPO="$(cd "$HERE/../../.." && pwd)"
REFS="$HERE/references"
WORK="$(cd "$(mktemp -d "${TMPDIR:-/tmp}/nxmcpref.XXXXXX")" && pwd -P)"
trap 'rm -rf "$WORK"' EXIT
# The form koloq-mcp writes it in: C:/... under Windows, where Git Bash's /tmp/... is not.
WORK_NATIVE="$WORK"
case "$(uname -s)" in MINGW*|MSYS*|CYGWIN*) WORK_NATIVE="$(cygpath -m "$WORK")" ;; esac
NOW="$WORK/now"
mkdir -p "$NOW" "$WORK/doc-fixture" "$WORK/doc-none" "$WORK/cwd"
# A skill of the toolchain, for the prompts (2.24): the fixture's doc has one, `none` none.
mkdir -p "$WORK/doc-fixture/skills/koloq-demo"
printf -- '---\nname: koloq-demo\ndescription: A demo skill. It says hello.\n---\n\n# Demo\n\nSay hello.\n' >"$WORK/doc-fixture/skills/koloq-demo/SKILL.md"

if ! "$BIN/koloq-doc" markdown --repo "$HERE/../doc/archive" -o "$WORK/doc-fixture/koloq-doc-md.zip" >/dev/null; then
    echo "cannot build the fixture archive"; exit 1
fi

# Git for Windows names a POSIX path that is not there under its own installation
# ('C:/Program Files/Git/nonexistent/...'): its message as git gives it elsewhere.
normalise() {
    sed -e 's/\\"duration_ms\\":[0-9]*/\\"duration_ms\\":0/g' \
        -e 's/"duration_ms":[0-9]*/"duration_ms":0/g' \
        -e "s|'[A-Za-z]:/Program Files/Git/nonexistent/|'/nonexistent/|g" \
        -e "s|$WORK|<DIR>|g" -e "s|$WORK_NATIVE|<DIR>|g" \
        -e 's/"version":"[^"]*"/"version":"<VERSION>"/' \
        -e 's/\(abi\\":\\"koloq-\)[^\\]*\\"/\1<VERSION>\\"/g' \
        -e 's/\(abi":"koloq-\)[^"]*"/\1<VERSION>"/g' \
        -e 's/([0-9]* ms)/(0 ms)/g' \
        -e 's/ (0x[0-9A-Fa-f]*)/ (0x0)/g'
}

# <session> <doc: fixture|none> <project of projects/, or -> <koloq-mcp options...>
cat >"$WORK/jobs" <<EOF
basics fixture -
run fixture - --run-timeout 60
shortrun fixture - --run-timeout 5
docs fixture -
noguide none -
norun fixture - --no-run
project fixture app
broken fixture broken
nolock fixture app
projlimited fixture app --read-only --no-run
code fixture app
debug fixture -
projdebug fixture app
apps fixture app
repl fixture -
resources fixture -
large fixture -
EOF

# The session `large` (2.2 rule 1: a snippet holds at most 1 MiB of text, in UTF-8 bytes)
# is written here, its sources being too long to keep: a program whose comment is 500000
# `é` (1000000 bytes, accepted), then 600000 (1200000 bytes, refused, although it has
# fewer than 1048576 characters).
mkdir -p "$WORK/sessions"
perl -CS -e '
    print "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"initialize\",\"params\":{\"protocolVersion\":\"2025-11-25\",\"capabilities\":{},\"clientInfo\":{\"name\":\"test\",\"version\":\"1\"}}}\n";
    print "{\"jsonrpc\":\"2.0\",\"method\":\"notifications/initialized\"}\n";
    my $id = 2;
    for my $n (500000, 600000) {
        print "{\"jsonrpc\":\"2.0\",\"id\":$id,\"method\":\"tools/call\",\"params\":{\"name\":\"koloq_check_snippet\",\"arguments\":{\"source\":\"program main\\n// " . ("\x{e9}" x $n) . "\\nfn main() {}\\n\"}}}\n";
        $id++;
    }
' >"$WORK/sessions/large.jsonl"

# The session `apps` (2.10 to 2.14): a package index of its own, a git repository whose
# first package is projects/util (published from a git tag of it, at fixed dates so that
# its commit is the same each time), and the .kqp of projects/app (`koloq pack`), with a
# file that is not one beside it.
prepare_apps() {
    local p="$1" home="$2" ix="$WORK/index-apps"
    (
        export KOLOQ_HOME="$home" KOLOQ_STD_LIB="$LIB" PATH="$BIN:$PATH"
        export GIT_AUTHOR_NAME=koloq-mcp GIT_AUTHOR_EMAIL=koloq-mcp@example.com
        export GIT_COMMITTER_NAME=koloq-mcp GIT_COMMITTER_EMAIL=koloq-mcp@example.com
        export GIT_AUTHOR_DATE="2026-01-01T00:00:00Z" GIT_COMMITTER_DATE="2026-01-01T00:00:00Z"
        git init -q -b main "$ix-seed" && printf '# The index of the session apps.\n' >"$ix-seed/README.md" &&
            git -C "$ix-seed" add -A && git -C "$ix-seed" commit -qm index &&
            git clone -q --bare "$ix-seed" "$ix.git" &&
            git -C "$p/util" init -q -b main && git -C "$p/util" add -A && git -C "$p/util" commit -qm util &&
            git -C "$p/util" tag v0.1.0 &&
            (cd "$p/util" && "$BIN/koloq" publish --index "file://$ix.git" --repo "file://$p/util" --tag v0.1.0 --push) &&
            (cd "$p/app" && "$BIN/koloq" pack) && printf 'not an archive' >"$p/app/target/pack/bad.kqp"
    ) >"$WORK/prepare-apps.log" 2>&1
}

while read -r name doc proj args; do
    index=""
    session="$HERE/sessions/$name.jsonl"
    [ -f "$WORK/sessions/$name.jsonl" ] && session="$WORK/sessions/$name.jsonl"
    if [ "$proj" != - ]; then
        cp -R "$HERE/projects" "$WORK/p-$name"
        if [ "$name" = nolock ]; then
            rm -f "$WORK/p-$name/$proj/koloq.lock"
        fi
        if [ "$name" = apps ]; then
            if ! prepare_apps "$WORK/p-$name" "$WORK/home-$name"; then
                echo "cannot prepare the session apps:"; cat "$WORK/prepare-apps.log"; exit 1
            fi
            index="file://$WORK/index-apps.git"
        fi
        args="--project $WORK/p-$name/$proj $args"
    fi
    # shellcheck disable=SC2086
    (cd "$WORK/cwd" && KOLOQ_MCP_TEST_SECRET=leaked KOLOQ_STD_LIB="$LIB" KOLOQ_STD_BIN="$BIN" \
        KOLOQ_INDEX_URL="$index" \
        KOLOQ_HOME="$WORK/home-$name" KOLOQ_STD_DOC="$WORK/doc-$doc" "$BIN/koloq-mcp" $args \
        <"$session" >"$WORK/$name.stdout" 2>"$WORK/$name.stderr")
    status=$?
    {
        echo "koloq-mcp ${args//$WORK/<DIR>} (doc: $doc)"
        echo "status $status"
        normalise <"$WORK/$name.stdout"
    } >"$NOW/$name.txt"
done <"$WORK/jobs"

# The command line.
{
    for args in "--help" "--version" "--frobnicate" "--run-heap 12X" "--project $WORK/cwd" "--project $WORK/cwd --no-project"; do
        # shellcheck disable=SC2086
        (cd "$WORK/cwd" && KOLOQ_STD_LIB="$LIB" KOLOQ_STD_BIN="$BIN" "$BIN/koloq-mcp" $args </dev/null >"$WORK/cli.out" 2>&1)
        status=$?
        echo "== koloq-mcp ${args//$WORK/<DIR>}"
        echo "status $status"
        sed -e "s|$WORK|<DIR>|g" -e "s|$WORK_NATIVE|<DIR>|g" -e 's/^koloq-mcp [0-9][^ ]* .*(native)$/koloq-mcp <VERSION> (native)/' "$WORK/cli.out"
    done
    # Without the toolchain's variables, run by a VM of no toolchain (the tree's, which sets none):
    # koloq-mcp does not guess them from its own path, it stops (spec 5.2).
    (cd "$WORK/cwd" && env -u KOLOQ_STD_LIB -u KOLOQ_STD_BIN -u KOLOQ_STD_DOC \
        "${KOLOQ_C_VM:-$REPO/vm/bin/kqvm}" "$BIN/kqx/kqmcp.kqx" </dev/null >"$WORK/cli.out" 2>&1)
    status=$?
    echo "== koloq-mcp, without KOLOQ_STD_LIB, KOLOQ_STD_BIN and KOLOQ_STD_DOC"
    echo "status $status"
    cat "$WORK/cli.out"
} >"$NOW/command-line.txt"

if [ "${UPDATE:-0}" = 1 ]; then
    rm -rf "$REFS"
    cp -R "$NOW" "$REFS"
fi
bad=0
total="$( (cd "$NOW" && find . -type f) | grep -c '')"
while IFS= read -r f; do
    if [ ! -f "$REFS/$f" ]; then
        echo "  new, not frozen yet: references/${f#./}"; bad=$((bad + 1))
    elif ! cmp -s "$NOW/$f" "$REFS/$f"; then
        echo "  DIFFERS: references/${f#./}"; diff "$REFS/$f" "$NOW/$f" | head -20; bad=$((bad + 1))
    fi
done < <(cd "$NOW" && find . -type f | LC_ALL=C sort)
while IFS= read -r f; do
    [ -f "$NOW/$f" ] || { echo "  missing: references/${f#./}"; bad=$((bad + 1)); }
done < <(cd "$REFS" 2>/dev/null && find . -type f | LC_ALL=C sort)
echo "== koloq-mcp against references/: $((total - bad)) identical of $total, $bad different, new or missing =="
[ "$bad" -eq 0 ]
