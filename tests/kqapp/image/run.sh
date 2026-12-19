#!/usr/bin/env bash
# Copyright (c) 2026 Koloq contributors
# SPDX-License-Identifier: MIT OR Apache-2.0
#
# kqapp image end to end: an application packed with a released Koloq Runtime, made an image
# on the default base twice -- the same bytes --, then loaded and run by Docker and by Podman,
# its configuration given by the container's environment.
#
#   tests/kqapp/image/run.sh <dir>
#
# <dir> holds the Koloq Runtime koloq-runtime-<version>-linux-x86_64.tar.gz built for release
# (glibc 2.31, its libraries linked in: release.yml, job linux); koloq and kqapp come from the
# PATH. Docker and Podman must run here, and the network reach Docker Hub. Each check prints
# `image: ok: <what>`; the first failure prints `image: FAILED: <what>` and the status is 1.
set -u

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
DIST="$(cd "${1:?usage: $0 <dir of the Runtime archive>}" && pwd)"
W="$(mktemp -d)"
NAME=greeter:0.1.0

ok() { echo "image: ok: $1"; }
fail() {
    echo "image: FAILED: $1" >&2
    for e in docker podman; do "$e" rmi -f "$NAME" >/dev/null 2>&1 || true; done
    exit 1
}

RT="$(ls "$DIST"/koloq-runtime-*-linux-x86_64.tar.gz 2>/dev/null | head -1)"
[ -n "$RT" ] || fail "no koloq-runtime-*-linux-x86_64.tar.gz in $DIST"
(cd "$DIST" && sha256sum "$(basename "$RT")") > "$W/SHA256SUMS"
cp -R "$HERE/greeter" "$W/greeter"
export KOLOQ_HOME="$W/home"
koloq pack -C "$W/greeter" --runtime "$W/SHA256SUMS" --runtime-source "file://$DIST" || fail "koloq pack --runtime"
KQP="$W/greeter/target/pack/greeter-0.1.0.kqp"

kqapp image "$KQP" --target linux-x86_64 --env GREETING=hello -o "$W/one.tar" || fail "kqapp image"
kqapp image "$KQP" --target linux-x86_64 --env GREETING=hello -o "$W/two.tar" || fail "kqapp image, again"
cmp -s "$W/one.tar" "$W/two.tar" || fail "two builds differ"
ok "built twice, the same bytes ($(sha256sum "$W/one.tar" | cut -c1-16)…)"
kqapp image "$KQP" --target linux-x86_64 --tag greeter:bare -o "$W/bare.tar" || fail "kqapp image without --env"

for e in docker podman; do
    "$e" load -i "$W/one.tar" || fail "$e load"
    out="$("$e" run --rm "$NAME" 2>&1)" || fail "$e run: $out"
    [ "$out" = hello ] || fail "$e run: '$out', not 'hello'"
    ok "$e: runs, its environment from --env"
    out="$("$e" run --rm -e GREETING=bonjour -e LEVEL=loud "$NAME" a b 2>&1)" || fail "$e run -e: $out"
    [ "$out" = "BONJOUR a b" ] || fail "$e run -e: '$out', not 'BONJOUR a b'"
    ok "$e: docker run -e replaces it, the arguments reach the program"
    label="$("$e" image inspect --format '{{ index .Config.Labels "org.koloq.env.GREETING" }}' "$NAME")"
    [ "$label" = "string, required: What it says" ] || fail "$e inspect: the label of GREETING is '$label'"
    ok "$e: the declared variables are labels"
    "$e" load -i "$W/bare.tar" || fail "$e load (bare)"
    out="$("$e" run --rm greeter:bare 2>&1)" && fail "$e run without GREETING: it ran ('$out')"
    case "$out" in *"needs GREETING"*) ;; *) fail "$e run without GREETING: '$out'" ;; esac
    ok "$e: a required variable missing stops it"
    "$e" rmi -f "$NAME" greeter:bare >/dev/null 2>&1 || true
done
rm -rf "$W"
echo "image: all passed"
