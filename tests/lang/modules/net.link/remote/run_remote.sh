#!/usr/bin/env bash
# Copyright (c) 2026 Koloq contributors
# SPDX-License-Identifier: MIT OR Apache-2.0
#########################################################################################
# The net.link cases between two machines: node-a runs here, node-b on the peer, linked over
# TLS (the test certificate of net.tls/fixtures, whose own name each handshake gives).
#
#   tests/lang/modules/net.link/remote/run_remote.sh <peer> <address> [rounds]
#
# <peer>     where node-b runs: an ssh destination (a Host of ~/.ssh/config, user@host) whose
#            kqvm is on PATH (KOLOQ_REMOTE_VM names another), or `local` for this machine.
# <address>  this machine's address as the peer reaches it: its address on the local network,
#            or its Tailscale address.
# [rounds]   how many times each case runs (default 5).
#
# The cases: tls_nodes (a link opened, then closed by node-a) and remote_actor (actors called
# from one node to the other, references passed, delays and deadlines inherited, a cycle of
# waits, epochs). node-a listens on KOLOQ_LINK_PORT (default 47390, one more each run) on every
# address of this machine; node-b connects to <address>. A run passes when node-a's output is
# its reference (without the line saying how node-b ended, which only a local node-a sees) and
# node-b ends with 0. For each run it prints the time node-b took, and for remote_actor the
# time of one call from node-a to node-b (200 calls). Needs an active development environment
# (kqc, kqvm); the programs are built here and copied to the peer. Exit code: 0 when every run
# passed.
#########################################################################################
set -uo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SUITE="$(cd "$HERE/.." && pwd)"
REPO="$(cd "$SUITE/../../../.." && pwd)"
[ $# -ge 2 ] || { sed -n '5,14p' "$0" | sed 's/^# \{0,1\}//'; exit 2; }
PEER="$1"
ADDRESS="$2"
ROUNDS="${3:-5}"
PORT="${KOLOQ_LINK_PORT:-47390}"
KQVM="${KOLOQ_C_VM:-$REPO/vm/bin/kqvm}"
REMOTE_VM="${KOLOQ_REMOTE_VM:-kqvm}"
CERT="$SUITE/../net.tls/fixtures/ctx.pem"
KEY="$SUITE/../net.tls/fixtures/ctx.key"
command -v kqc >/dev/null || { echo "error: no kqc on PATH (an active development environment)" >&2; exit 1; }
[ -x "$KQVM" ] || { echo "error: the C VM is not built: $KQVM" >&2; exit 1; }

WORK="$(mktemp -d "${TMPDIR:-/tmp}/kq-link-remote.XXXXXX")"
trap 'rm -rf "$WORK"' EXIT
REMOTE_DIR="/tmp/kq-link-remote-$$"

now() { perl -MTime::HiRes=time -e 'printf "%.3f\n", time'; }
# bounded <seconds> <command...>: the command, killed past its time (macOS has no `timeout`).
bounded() { perl -e '$s = shift; alarm $s; exec @ARGV' "$@"; }

for case in tls_nodes remote_actor; do
    kqc "$SUITE/programs/$case.kq" -d "$WORK" -c "$WORK/cache" --kqx "$case.kqx" >"$WORK/$case.build" 2>&1 ||
        { echo "error: $case does not build:"; tail -5 "$WORK/$case.build"; exit 1; }
done
if [ "$PEER" != local ]; then
    ssh -o BatchMode=yes "$PEER" "mkdir -p $REMOTE_DIR" || { echo "error: cannot reach $PEER over ssh" >&2; exit 1; }
    scp -q "$WORK/tls_nodes.kqx" "$WORK/remote_actor.kqx" "$CERT" "$KEY" "$PEER:$REMOTE_DIR/" || exit 1
    peer_version="$(ssh -o BatchMode=yes "$PEER" "$REMOTE_VM --version" 2>&1 | head -1)"
else
    peer_version="$("$KQVM" --version | head -1)"
fi
echo "node-a: $("$KQVM" --version | head -1), here; node-b: $peer_version, on $PEER; node-a at $ADDRESS"

# node_b <case> <port>: node-b of the case, on the peer.
node_b() {
    local args
    if [ "$1" = tls_nodes ]; then args="peer $2 $ADDRESS"; else args="peer-tls $2 $ADDRESS"; fi
    if [ "$PEER" = local ]; then
        KOLOQ_LINK_TEST_CERT="$CERT" KOLOQ_LINK_TEST_KEY="$KEY" bounded 120 "$KQVM" --host --node node-b "$WORK/$1.kqx" $args
    else
        bounded 120 ssh -o BatchMode=yes "$PEER" "cd $REMOTE_DIR && KOLOQ_LINK_TEST_CERT=ctx.pem KOLOQ_LINK_TEST_KEY=ctx.key $REMOTE_VM --host --node node-b $1.kqx $args"
    fi
}

# listening <port>: whether node-a listens there yet.
listening() {
    if command -v lsof >/dev/null; then
        lsof -nP -iTCP:"$1" -sTCP:LISTEN >/dev/null 2>&1
    else
        ss -ltn 2>/dev/null | grep -q ":$1 "
    fi
}

passed=0
failed=0
run=0
for case in tls_nodes remote_actor; do
    grep -v '^node-b ended:' "$SUITE/references/$case.ref" >"$WORK/$case.want"
    r=1
    while [ "$r" -le "$ROUNDS" ]; do
        port=$((PORT + run))
        run=$((run + 1))
        KOLOQ_LINK_LISTEN="0.0.0.0:$port" KOLOQ_LINK_TEST_CERT="$CERT" KOLOQ_LINK_TEST_KEY="$KEY" \
            bounded 120 "$KQVM" --host --node node-a "$WORK/$case.kqx" >"$WORK/a.out" 2>"$WORK/a.err" &
        a=$!
        k=0
        while ! listening "$port" && [ "$k" -lt 100 ]; do sleep 0.1; k=$((k + 1)); done
        began="$(now)"
        node_b "$case" "$port" >"$WORK/b.out" 2>&1
        b=$?
        ended="$(now)"
        wait "$a"
        a_status=$?
        took="$(perl -e 'printf "%.0f", ($ARGV[1] - $ARGV[0]) * 1000' "$began" "$ended")"
        call="$(sed -n 's/^node-a: 200 calls to node-b, \([0-9]*\) us each$/\1 us a call/p' "$WORK/a.err")"
        if [ "$b" = 0 ] && [ "$a_status" = 0 ] && diff -q "$WORK/$case.want" "$WORK/a.out" >/dev/null; then
            passed=$((passed + 1))
            echo "PASS $case round $r: node-b ${took} ms${call:+, $call}"
        else
            failed=$((failed + 1))
            echo "FAIL $case round $r: node-a status $a_status, node-b status $b, node-b ${took} ms"
            diff "$WORK/$case.want" "$WORK/a.out" | head -10 | sed 's/^/    node-a: /'
            tail -5 "$WORK/a.err" | sed 's/^/    node-a stderr: /'
            tail -5 "$WORK/b.out" | sed 's/^/    node-b: /'
        fi
        r=$((r + 1))
    done
done
[ "$PEER" != local ] && ssh -o BatchMode=yes "$PEER" "rm -rf $REMOTE_DIR"
echo "net.link between this machine and $PEER ($ADDRESS): $passed passed, $failed failed"
[ "$failed" = 0 ]
