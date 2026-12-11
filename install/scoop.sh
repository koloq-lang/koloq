#!/usr/bin/env bash
# Copyright (c) 2026 Koloq contributors
# SPDX-License-Identifier: MIT OR Apache-2.0
#########################################################################################
# The scoop manifest of a published build, for the bucket koloq-lang/scoop-bucket.
#
#   install/scoop.sh <tag> <SHA256SUMS> > bucket/koloq.json
#   install/scoop.sh --runtime <tag> <SHA256SUMS> > bucket/koloq-runtime.json
#
# The toolchain's .zip (or Koloq Runtime's) of the release <tag> (b<N>), x64 or arm64,
# unpacked whole by scoop, its bin put on the user's PATH (env_add_path: no shim, the
# launchers find the VM beside them); no administrator right. The archives' SHA-256 are
# those SHA256SUMS lists. The toolchain holds the runtime's commands too: each manifest refuses to
# install while the other app is installed.
#
#   scoop bucket add koloq https://github.com/koloq-lang/scoop-bucket
#   scoop install koloq            (or koloq-runtime)
#########################################################################################
set -euo pipefail
RUNTIME=0
if [ "${1:-}" = --runtime ]; then RUNTIME=1; shift; fi
TAG="${1:?usage: install/scoop.sh [--runtime] <tag> <SHA256SUMS>}"
SUMS="${2:?usage: install/scoop.sh [--runtime] <tag> <SHA256SUMS>}"
RELEASES="${KOLOQ_RELEASES:-https://github.com/koloq-lang/koloq/releases}"
if [ "$RUNTIME" = 1 ]; then
    PRODUCT=koloq-runtime; OTHER=koloq
    DESC="Koloq Runtime: runs Koloq programs and applications"
    NOTES=""
else
    PRODUCT=koloq; OTHER=koloq-runtime
    DESC="Koloq Development Kit: compiler, virtual machine, package manager and tools"
    NOTES='    "notes": "The skills for coding agents are linked with: koloq skills install --user",
'
fi

# archive <target>: "<sha256> <file>" of the product's archive for that target.
archive() {
    local line
    line="$(sed 's/ \*/  /' "$SUMS" | awk -v t="$1" -v p="$PRODUCT" '$2 ~ "^" p "-[0-9].*-" t "\\.zip$" {print $1, $2; exit}')"
    [ -n "$line" ] || { echo "scoop: no $PRODUCT for $1 in $SUMS" >&2; exit 1; }
    printf '%s\n' "$line"
}
read -r X64_SHA X64_FILE <<<"$(archive windows-x86_64)"
read -r ARM_SHA ARM_FILE <<<"$(archive windows-arm64)"
VERSION="${X64_FILE#"$PRODUCT"-}"
VERSION="${VERSION%-windows-x86_64.zip}"
# The build in the version, as `--version` shows it (1.0.0-rc.2+b36): two builds of a version are
# two versions to the package manager, each an upgrade of the one before.
case "$TAG" in b[0-9]*) case "$VERSION" in *+b*|*-b*) ;; *) VERSION="$VERSION+$TAG" ;; esac ;; esac
URL="$RELEASES/download/$TAG"

cat <<EOF
{
    "version": "$VERSION",
    "description": "$DESC",
    "homepage": "https://koloq.org",
    "license": "MIT|Apache-2.0",
    "architecture": {
        "64bit": {
            "url": "$URL/$X64_FILE",
            "hash": "$X64_SHA",
            "extract_dir": "${X64_FILE%.zip}"
        },
        "arm64": {
            "url": "$URL/$ARM_FILE",
            "hash": "$ARM_SHA",
            "extract_dir": "${ARM_FILE%.zip}"
        }
    },
    "pre_install": "if (Test-Path \"\$scoopdir\\\\apps\\\\$OTHER\\\\current\") { throw '$PRODUCT cannot be installed beside $OTHER, which has the same commands: scoop uninstall $OTHER first' }",
$NOTES    "env_add_path": "bin"
}
EOF
