#!/usr/bin/env bash
# Copyright (c) 2026 Koloq contributors
# SPDX-License-Identifier: MIT OR Apache-2.0
#########################################################################################
# The `db` suite against a real PostgreSQL, made for the run and dropped after it.
#
# It creates a server in a temporary directory (SCRAM-SHA-256, TLS with a certificate made for
# `localhost`, on a free port), then runs the cases of tests/lang/modules/db three times, one per
# `sslmode` (disable, require, verify-full), with KOLOQ_DB_PG_DSN and KOLOQ_DB_PG_PASSWORD naming
# it. `pg_real`, `pg_bytea` and `conformance` say `skipped` when they have no server: here, that is a
# failure. The CI's job db-postgres runs it; it runs as well on a machine that has PostgreSQL.
#
# Usage: tests/lang/modules/db/run_postgres.sh [--pg-bin <dir>] [--port <n>]
#   --pg-bin   where initdb and pg_ctl are (default: found on PATH, then pg_config --bindir)
#   --port     the server's port (default 54330)
# Run as root (a CI container), the server runs as the user `postgres`, which must exist.
# Requires KOLOQ_STD_BIN and KOLOQ_STD_LIB (a built toolchain), and openssl on PATH.
#########################################################################################

set -u -o pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$HERE/../../../.." && pwd)"
PG_BIN=""
PORT=54330
while [ $# -gt 0 ]; do
    case "$1" in
        --pg-bin) PG_BIN="$2"; shift 2 ;;
        --port) PORT="$2"; shift 2 ;;
        *) echo "usage: $0 [--pg-bin <dir>] [--port <n>]" >&2; exit 2 ;;
    esac
done
if [ -z "$PG_BIN" ]; then
    if command -v initdb >/dev/null 2>&1; then
        PG_BIN="$(dirname "$(command -v initdb)")"
    elif command -v pg_config >/dev/null 2>&1; then
        PG_BIN="$(pg_config --bindir)"
    fi
fi
if [ ! -x "$PG_BIN/initdb" ] || [ ! -x "$PG_BIN/pg_ctl" ]; then
    echo "run_postgres: no initdb/pg_ctl (give --pg-bin)" >&2
    exit 2
fi
: "${KOLOQ_STD_BIN:?KOLOQ_STD_BIN is not set (the koloq-env skill)}"
: "${KOLOQ_STD_LIB:?KOLOQ_STD_LIB is not set (the koloq-env skill)}"

WORK="$(mktemp -d "${TMPDIR:-/tmp}/koloq_pg.XXXXXX")"
PASSWORD="koloq-$(od -An -N8 -tx1 /dev/urandom | tr -d ' \n')"
# The server's commands: as `postgres` when run as root, which initdb refuses.
as_server() {
    if [ "$(id -u)" = 0 ]; then
        su postgres -s /bin/sh -c "$*"
    else
        sh -c "$*"
    fi
}
stop() {
    as_server "'$PG_BIN/pg_ctl' -D '$WORK/data' -m fast stop" >/dev/null 2>&1
    rm -rf "$WORK"
}
trap stop EXIT

printf '%s\n' "$PASSWORD" >"$WORK/pw"
# A configuration of its own: openssl may have none where it is installed.
printf '[req]\ndistinguished_name = dn\n[dn]\n' >"$WORK/openssl.cnf"
[ "$(id -u)" = 0 ] && chown -R postgres "$WORK"
if ! as_server "'$PG_BIN/initdb' -D '$WORK/data' -U koloq --auth=scram-sha-256 --pwfile='$WORK/pw' -E UTF8 --no-locale" >"$WORK/initdb.log" 2>&1; then
    echo "run_postgres: initdb failed:" >&2
    cat "$WORK/initdb.log" >&2
    exit 1
fi
if ! OPENSSL_CONF="$WORK/openssl.cnf" openssl req -new -x509 -days 2 -nodes -subj /CN=localhost \
        -addext subjectAltName=DNS:localhost -keyout "$WORK/data/server.key" \
        -out "$WORK/data/server.crt" >/dev/null 2>&1; then
    echo "run_postgres: openssl could not make the server's certificate" >&2
    exit 1
fi
cp "$WORK/data/server.crt" "$WORK/root.crt"
chmod 600 "$WORK/data/server.key"
[ "$(id -u)" = 0 ] && chown -R postgres "$WORK"
cat >>"$WORK/data/postgresql.conf" <<EOF
port = $PORT
listen_addresses = 'localhost'
unix_socket_directories = '$WORK'
ssl = on
max_connections = 100
EOF
if ! as_server "'$PG_BIN/pg_ctl' -D '$WORK/data' -l '$WORK/server.log' -w start" >/dev/null 2>&1; then
    echo "run_postgres: the server did not start:" >&2
    cat "$WORK/server.log" >&2
    exit 1
fi
echo "run_postgres: PostgreSQL $("$PG_BIN/postgres" --version | awk '{print $NF}') on port $PORT"

cd "$REPO" || exit 1
SWEEP="$KOLOQ_STD_BIN/koloq-sweep"
KQC="$KOLOQ_STD_BIN/kqc"
KQVM="${KOLOQ_KQVM:-$REPO/vm/bin/kqvm}"
[ -x "$KQVM" ] || KQVM="$(command -v kqvm)"
status=0

# pg_real, pg_bytea and conformance, built once, then run directly: their output says whether they
# reached the server, which the suite's verdict does not.
mkdir -p "$WORK/build"
for p in pg_real pg_bytea conformance; do
    if ! "$KQC" -q -d "$WORK/build" -c "$WORK/build/cache" --kqx "$p" "$HERE/programs/$p.kq" >"$WORK/$p.build.log" 2>&1; then
        echo "run_postgres: $p does not build:" >&2
        cat "$WORK/$p.build.log" >&2
        exit 1
    fi
done

for mode in disable require verify-full; do
    dsn="postgres://koloq@localhost:$PORT/postgres?sslmode=$mode&sslrootcert=$WORK/root.crt"
    export KOLOQ_DB_PG_DSN="$dsn" KOLOQ_DB_PG_PASSWORD="$PASSWORD"
    for p in pg_real pg_bytea conformance; do
        "$KQVM" --heap-size 256M "$WORK/build/$p.kqx" >"$WORK/$p.$mode.out" 2>&1
        code=$?
        oks=$(grep -c '^ok ' "$WORK/$p.$mode.out")
        if [ $code -ne 0 ] || grep -q 'skipped' "$WORK/$p.$mode.out" || [ "$oks" -eq 0 ]; then
            echo "$mode: $p FAILED (exit $code, $oks ok):"
            grep -v '^ok ' "$WORK/$p.$mode.out" | head -40
            status=1
        else
            echo "$mode: $p $oks ok"
        fi
    done
    # The whole suite, the cases against pg_sink with them.
    if "$SWEEP" --suite tests/lang/modules/db --build-dir "$WORK/suite" -o "$WORK/suite.$mode.json" \
            --env "KOLOQ_DB_PG_DSN=$dsn" --env "KOLOQ_DB_PG_PASSWORD=$PASSWORD" >"$WORK/suite.$mode.log" 2>&1; then
        echo "$mode: suite $(grep -E '^Total: ' "$WORK/suite.$mode.log" | head -1), $(grep -E '^  PASS: ' "$WORK/suite.$mode.log" | head -1 | sed 's/^ *//')"
    else
        echo "$mode: suite FAILED:"
        tail -30 "$WORK/suite.$mode.log"
        status=1
    fi
done

if [ $status -ne 0 ]; then
    echo "run_postgres: the server's log:"
    tail -40 "$WORK/server.log"
fi
exit $status
