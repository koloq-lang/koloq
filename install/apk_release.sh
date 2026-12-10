#!/usr/bin/env bash
# Copyright (c) 2026 Koloq contributors
# SPDX-License-Identifier: MIT OR Apache-2.0
#########################################################################################
# The release's Alpine packages of one architecture, made and checked (release.yml, its musl
# jobs): run as root under Alpine, on the toolchains a musl job assembled.
#
#   install/apk_release.sh <toolchains-dir> <out-dir>
#
# <toolchains-dir> holds the toolchain and the runtime of the target (koloq-<version>-linux-<arch>-musl/,
# koloq-runtime-.../); install/apk.sh makes a package of each into <out-dir>. They are
# signed with the project's apk key when APK_SECRET_KEY holds it (its public half,
# koloq-packages.rsa.pub, written into <out-dir> to ship with the release, and installed in
# /etc/apk/keys so that apk checks the signature); else with a key made for the run, and the
# packages are removed once checked: they are never published. APK_PUBKEY_SHA256, when set, is
# the SHA-256 the public half must have (the project's key): another key fails the run.
#
# The check: the toolchain installed by apk, a program built and run; the runtime in its place, no
# kqc; then nothing left once it is removed.
#########################################################################################
set -euo pipefail
KITS="${1:?usage: install/apk_release.sh <toolchains-dir> <out-dir>}"
OUT="${2:?usage: install/apk_release.sh <toolchains-dir> <out-dir>}"
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
mkdir -p "$OUT"
WORK="$(mktemp -d "${TMPDIR:-/tmp}/koloq-apk-release.XXXXXX")"
trap 'rm -rf "$WORK"' EXIT

if [ -n "${APK_SECRET_KEY:-}" ]; then
    export KOLOQ_APK_KEY="$WORK/koloq-packages.rsa"
    (umask 077 && printf '%s\n' "$APK_SECRET_KEY" >"$KOLOQ_APK_KEY")
    openssl rsa -in "$KOLOQ_APK_KEY" -pubout -out "$KOLOQ_APK_KEY.pub" 2>/dev/null
    if [ -n "${APK_PUBKEY_SHA256:-}" ]; then
        got="$(sha256sum "$KOLOQ_APK_KEY.pub" | cut -d' ' -f1)"
        [ "$got" = "$APK_PUBKEY_SHA256" ] || {
            echo "apk: APK_SECRET_KEY is not the project's key: its public half's SHA-256 is $got, not $APK_PUBKEY_SHA256" >&2
            exit 1
        }
        echo "apk: the project's key (koloq-packages.rsa.pub, SHA-256 $got)"
    fi
    cp "$KOLOQ_APK_KEY.pub" /etc/apk/keys/
    cp "$KOLOQ_APK_KEY.pub" "$OUT/"
    trust=""
else
    trust="--allow-untrusted"
fi
unset APK_SECRET_KEY

for k in "$KITS"/koloq-*-musl; do
    if [ -d "$k" ]; then bash "$HERE/apk.sh" "$k" "$OUT"; fi
done
rm -f "$WORK/koloq-packages.rsa"

kit_apk="$(ls "$OUT"/koloq-[0-9]*.apk)"
runtime_apk="$(ls "$OUT"/koloq-runtime-*.apk)"
apk add $trust "$kit_apk"
kqvm --version && kqc --version && koloq --version
mkdir -p "$WORK/hello"
printf 'program hello\n\nimport io\n\nfn main() {\n    io.println("hello")\n}\n' >"$WORK/hello/hello.kq"
(cd "$WORK/hello" && kqc hello.kq -d . --kqx hello.kqx >/dev/null && [ "$(kqvm hello.kqx)" = hello ])
apk del koloq
apk add $trust "$runtime_apk"
kqapp --version
[ ! -e /usr/bin/kqc ] || { echo "apk: kqc is installed with the runtime" >&2; exit 1; }
apk del koloq-runtime
[ ! -e /usr/lib/koloq ] && [ ! -e /usr/bin/kqvm ] || { echo "apk: files left after removal" >&2; exit 1; }

if [ -n "$trust" ]; then
    # Signed with a key of the run: not to be published.
    rm -f "$OUT"/*.apk
    echo "apk: no APK_SECRET_KEY: the packages were checked, not kept"
else
    echo "apk: $(basename "$kit_apk"), $(basename "$runtime_apk"), signed"
fi
