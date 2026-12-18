#!/usr/bin/env bash
# Copyright (c) 2026 Koloq contributors
# SPDX-License-Identifier: MIT OR Apache-2.0
#########################################################################################
# The net.link cases between two machines, node-a and node-b linked over TLS (the test
# certificate of net.tls/fixtures, whose own name each handshake gives).
#
#   run_remote.sh <peer> <address> [rounds]     node-a here, node-b on <peer> through ssh
#   run_remote.sh --listen [rounds]             node-a here; the other machine runs --connect
#   run_remote.sh --connect <address> [rounds]  node-b here, to the --listen at <address>
#
# <peer>     where node-b runs: an ssh destination (a Host of ~/.ssh/config, user@host) whose
#            kqvm is on PATH (KOLOQ_REMOTE_VM names another), or `local` for this machine.
# <address>  node-a's machine as the other reaches it: its address on the local network, or
#            its Tailscale address.
# [rounds]   how many times each case runs (default 5); both sides of --listen and --connect
#            give the same.
#
# The cases: tls_nodes (a link opened, then closed by node-a) and remote_actor (actors called
# from one node to the other, references passed, delays and deadlines inherited, a cycle of
# waits, epochs). Run n (from 0) listens on port KOLOQ_LINK_PORT + n (default 47390) on every
# address of node-a's machine; node-b connects to <address>. A run passes when node-a's output
# is its reference (without the line saying how node-b ended, which only a local node-a sees)
# and node-b ends with 0. With --listen and --connect, each side checks its own node: node-a's
# output and status on one, node-b's status on the other; the two sides start in any order
# (node-b tries again while node-a does not answer yet), and each prints its runs. For each run
# it prints the time node-b took, and for remote_actor the time of one call from node-a to
# node-b (200 calls). Needs an active development environment (kqc, kqvm); the programs are
# built on each machine (with ssh, here, and copied to the peer). Exit code: 0 when every run
# passed.
#########################################################################################
set -uo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SUITE="$(cd "$HERE/.." && pwd)"
REPO="$(cd "$SUITE/../../../.." && pwd)"
usage() { sed -n '8,17p' "$0" | sed 's/^# \{0,1\}//'; exit 2; }
case "${1:-}" in
    --listen) MODE=listen; PEER=""; ADDRESS=""; ROUNDS="${2:-5}" ;;
    --connect) [ $# -ge 2 ] || usage; MODE=connect; PEER=""; ADDRESS="$2"; ROUNDS="${3:-5}" ;;
    "" | -*) usage ;;
    *) [ $# -ge 2 ] || usage; MODE=ssh; PEER="$1"; ADDRESS="$2"; ROUNDS="${3:-5}" ;;
esac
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
millis() { perl -e 'printf "%.0f", ($ARGV[1] - $ARGV[0]) * 1000' "$1" "$2"; }

for case in tls_nodes remote_actor; do
    kqc "$SUITE/programs/$case.kq" -d "$WORK" -c "$WORK/cache" --kqx "$case.kqx" >"$WORK/$case.build" 2>&1 ||
        { echo "error: $case does not build:"; tail -5 "$WORK/$case.build"; exit 1; }
done
here_version="$("$KQVM" --version | head -1)"
case "$MODE" in
    ssh)
        if [ "$PEER" != local ]; then
            ssh -o BatchMode=yes "$PEER" "mkdir -p $REMOTE_DIR" || { echo "error: cannot reach $PEER over ssh" >&2; exit 1; }
            scp -q "$WORK/tls_nodes.kqx" "$WORK/remote_actor.kqx" "$CERT" "$KEY" "$PEER:$REMOTE_DIR/" || exit 1
            peer_version="$(ssh -o BatchMode=yes "$PEER" "$REMOTE_VM --version" 2>&1 | head -1)"
        else
            peer_version="$here_version"
        fi
        echo "node-a: $here_version, here; node-b: $peer_version, on $PEER; node-a at $ADDRESS" ;;
    listen) echo "node-a: $here_version, here, on ports $PORT and up; waiting for --connect from the other machine" ;;
    connect) echo "node-b: $here_version, here; node-a at $ADDRESS, ports $PORT and up" ;;
esac

# node_b <case> <port>: node-b of the case, on the peer (ssh) or here.
node_b() {
    local args
    if [ "$1" = tls_nodes ]; then args="peer $2 $ADDRESS"; else args="peer-tls $2 $ADDRESS"; fi
    if [ "$MODE" = ssh ] && [ "$PEER" != local ]; then
        bounded 120 ssh -o BatchMode=yes "$PEER" "cd $REMOTE_DIR && KOLOQ_LINK_TEST_CERT=ctx.pem KOLOQ_LINK_TEST_KEY=ctx.key $REMOTE_VM --host --node node-b $1.kqx $args"
    else
        KOLOQ_LINK_TEST_CERT="$CERT" KOLOQ_LINK_TEST_KEY="$KEY" bounded 120 "$KQVM" --host --node node-b "$WORK/$1.kqx" $args
    fi
}

# connected_node_b <case> <port>: node-b, tried again while it fails within two seconds (node-a
# not listening yet: the other machine is still building, or ending its previous run), for
# KOLOQ_LINK_WAIT seconds at most (default 600).
connected_node_b() {
    local deadline=$(( $(date +%s) + ${KOLOQ_LINK_WAIT:-600} )) began status
    while :; do
        began="$(now)"
        node_b "$1" "$2" >"$WORK/b.out" 2>&1
        status=$?
        [ "$status" = 0 ] && return 0
        [ "$(millis "$began" "$(now)")" -ge 2000 ] && return "$status"
        [ "$(date +%s)" -ge "$deadline" ] && return "$status"
        sleep 1
    done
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
        if [ "$MODE" = connect ]; then
            began="$(now)"
            connected_node_b "$case" "$port"
            b=$?
            took="$(millis "$began" "$(now)")"
            if [ "$b" = 0 ]; then
                passed=$((passed + 1))
                echo "PASS $case round $r: node-b ${took} ms"
            else
                failed=$((failed + 1))
                echo "FAIL $case round $r: node-b status $b, ${took} ms"
                tail -5 "$WORK/b.out" | sed 's/^/    node-b: /'
            fi
            r=$((r + 1))
            continue
        fi
        # node-a waits for its node-b: the first run as long as the other machine may take to
        # start, the next ones as long as a run.
        wait_a=120
        [ "$MODE" = listen ] && [ "$run" = 1 ] && wait_a="${KOLOQ_LINK_WAIT:-600}"
        KOLOQ_LINK_LISTEN="0.0.0.0:$port" KOLOQ_LINK_TEST_CERT="$CERT" KOLOQ_LINK_TEST_KEY="$KEY" \
            bounded "$wait_a" "$KQVM" --host --node node-a "$WORK/$case.kqx" >"$WORK/a.out" 2>"$WORK/a.err" &
        a=$!
        k=0
        while ! listening "$port" && [ "$k" -lt 100 ]; do sleep 0.1; k=$((k + 1)); done
        began="$(now)"
        b=0
        if [ "$MODE" = ssh ]; then
            node_b "$case" "$port" >"$WORK/b.out" 2>&1
            b=$?
        fi
        wait "$a"
        a_status=$?
        took="$(millis "$began" "$(now)")"
        call="$(sed -n 's/^node-a: 200 calls to node-b, \([0-9]*\) us each$/\1 us a call/p' "$WORK/a.err")"
        if [ "$b" = 0 ] && [ "$a_status" = 0 ] && diff -q "$WORK/$case.want" "$WORK/a.out" >/dev/null; then
            passed=$((passed + 1))
            if [ "$MODE" = ssh ]; then who=node-b; else who=node-a; fi
            echo "PASS $case round $r: $who ${took} ms${call:+, $call}"
        else
            failed=$((failed + 1))
            echo "FAIL $case round $r: node-a status $a_status, node-b status $b, node-b ${took} ms"
            diff "$WORK/$case.want" "$WORK/a.out" | head -10 | sed 's/^/    node-a: /'
            tail -5 "$WORK/a.err" | sed 's/^/    node-a stderr: /'
            [ "$MODE" = ssh ] && tail -5 "$WORK/b.out" | sed 's/^/    node-b: /'
        fi
        r=$((r + 1))
    done
done
[ "$MODE" = ssh ] && [ "$PEER" != local ] && ssh -o BatchMode=yes "$PEER" "rm -rf $REMOTE_DIR"
case "$MODE" in
    ssh) echo "net.link between this machine and $PEER ($ADDRESS): $passed passed, $failed failed" ;;
    listen) echo "net.link, node-a here: $passed passed, $failed failed" ;;
    connect) echo "net.link, node-b here to $ADDRESS: $passed passed, $failed failed" ;;
esac
[ "$failed" = 0 ]
