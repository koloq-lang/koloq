#!/usr/bin/env bash
# Copyright (c) 2026 Koloq contributors
# SPDX-License-Identifier: MIT OR Apache-2.0
#########################################################################################
# What idle WebSocket connections over TLS cost the VM: threads and memory of a server and a
# client holding <count> connections that wait, and the time of one round trip beside them.
#
#   vm/bench/net_idle/run.sh <count> [count...]
#
# Each count runs alone: a server (net_idle.kq server) on a free port, a client that opens the
# connections, and once the client says `ready`, the threads and resident memory of both
# processes are read, then both are stopped. One line per count:
#
#   count 1000: server 1012 threads 210 MiB; client 1013 threads 230 MiB; rtt 95 us; open 1000
#
# Needs an active development environment (kqc, kqvm). Raises the limit of open files to what
# the count needs when the system allows it. KOLOQ_C_VM names another kqvm.
#########################################################################################
set -uo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$HERE/../../.." && pwd)"
[ $# -ge 1 ] || { sed -n '5,13p' "$0" | sed 's/^# \{0,1\}//'; exit 2; }
KQVM="${KOLOQ_C_VM:-$REPO/vm/bin/kqvm}"
CERT="$REPO/tests/lang/modules/net.tls/fixtures/server.pem"
KEY="$REPO/tests/lang/modules/net.tls/fixtures/server.key"
command -v kqc >/dev/null || { echo "error: no kqc on PATH (an active development environment)" >&2; exit 1; }
[ -x "$KQVM" ] || { echo "error: the C VM is not built: $KQVM" >&2; exit 1; }

WORK="$(mktemp -d "${TMPDIR:-/tmp}/kq-net-idle.XXXXXX")"
SERVER=""
CLIENT=""
cleanup() {
    [ -n "$CLIENT" ] && kill "$CLIENT" 2>/dev/null
    [ -n "$SERVER" ] && kill "$SERVER" 2>/dev/null
    rm -rf "$WORK"
}
trap cleanup EXIT
kqc "$HERE/net_idle.kq" -d "$WORK" -c "$WORK/cache" --kqx net_idle.kqx >"$WORK/build.log" 2>&1 ||
    { echo "error: net_idle does not build:"; tail -5 "$WORK/build.log"; exit 1; }

threads() {
    if [ -r "/proc/$1/status" ]; then
        sed -n 's/^Threads:[[:space:]]*//p' "/proc/$1/status"
    else
        ps -M -p "$1" | tail -n +2 | wc -l | tr -d ' '
    fi
}
rss_mib() { ps -o rss= -p "$1" | awk '{ printf "%d", $1 / 1024 }'; }
free_port() { perl -MIO::Socket::INET -e 'my $s = IO::Socket::INET->new(Listen => 1, LocalAddr => "127.0.0.1", LocalPort => 0) or die; print $s->sockport'; }

status=0
for count in "$@"; do
    want=$((count * 2 + 256))
    [ "$(ulimit -n)" != unlimited ] && [ "$(ulimit -n)" -lt "$want" ] && ulimit -n "$want" 2>/dev/null
    port="$(free_port)"
    "$KQVM" "$WORK/net_idle.kqx" server "$port" "$CERT" "$KEY" >"$WORK/server.out" 2>&1 &
    SERVER=$!
    sleep 1
    "$KQVM" "$WORK/net_idle.kqx" client "$port" "$count" >"$WORK/client.out" 2>&1 &
    CLIENT=$!
    waited=0
    while ! grep -q '^ready' "$WORK/client.out" && kill -0 "$CLIENT" 2>/dev/null && [ "$waited" -lt 600 ]; do
        sleep 1
        waited=$((waited + 1))
    done
    if grep -q '^ready' "$WORK/client.out"; then
        sleep 2
        echo "count $count: server $(threads "$SERVER") threads $(rss_mib "$SERVER") MiB;" \
            "client $(threads "$CLIENT") threads $(rss_mib "$CLIENT") MiB;" \
            "$(sed -n 's/^rtt //p' "$WORK/client.out");" \
            "$(sed -n 's/^open /open /p' "$WORK/client.out")"
    else
        echo "count $count: FAILED after ${waited} s (limit of open files $(ulimit -n))"
        tail -5 "$WORK/client.out" | sed 's/^/    client: /'
        tail -5 "$WORK/server.out" | sed 's/^/    server: /'
        status=1
    fi
    kill "$CLIENT" "$SERVER" 2>/dev/null
    wait "$CLIENT" "$SERVER" 2>/dev/null
    CLIENT=""
    SERVER=""
done
exit "$status"
