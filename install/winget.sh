#!/usr/bin/env bash
# Copyright (c) 2026 Koloq contributors
# SPDX-License-Identifier: MIT OR Apache-2.0
#########################################################################################
# The winget manifests of a published build, for a pull request to microsoft/winget-pkgs.
#
#   install/winget.sh [--runtime] <tag> <SHA256SUMS> <out-dir>
#
# Writes <out-dir>/manifests/k/koloq/koloq/<version>/ (koloq/Runtime/ with --runtime) --
# the version, installer and default-locale manifests (schema 1.6.0) -- naming the toolchain's
# MSI (or Koloq Runtime's) of the release <tag> (b<N>) for x64 and arm64, with the
# SHA-256 SHA256SUMS lists. The MSI installs for the machine; winget upgrade replaces the
# version installed. The toolchain holds the runtime's commands too: each MSI refuses to install
# while the other is (install/msi/koloq.wxs).
#
#   winget install koloq.koloq            (or koloq.Runtime)
#########################################################################################
set -euo pipefail
RUNTIME=0
if [ "${1:-}" = --runtime ]; then RUNTIME=1; shift; fi
TAG="${1:?usage: install/winget.sh [--runtime] <tag> <SHA256SUMS> <out-dir>}"
SUMS="${2:?usage: install/winget.sh [--runtime] <tag> <SHA256SUMS> <out-dir>}"
OUT="${3:?usage: install/winget.sh [--runtime] <tag> <SHA256SUMS> <out-dir>}"
RELEASES="${KOLOQ_RELEASES:-https://github.com/koloq-lang/koloq/releases}"
if [ "$RUNTIME" = 1 ]; then
    ID=koloq.Runtime; PRODUCT=koloq-runtime; NAME="Koloq Runtime"; MONIKER=koloq-runtime
    SHORT="Koloq Runtime: runs Koloq programs and applications"
else
    ID=koloq.koloq; PRODUCT=koloq; NAME="Koloq Development Kit"; MONIKER=koloq
    SHORT="Koloq compiler, virtual machine, package manager and tools"
fi
SCHEMA=1.6.0

# msi <target>: "<SHA256> <file>" of the product's MSI for that target.
msi() {
    local line
    line="$(sed 's/ \*/  /' "$SUMS" | awk -v t="$1" -v p="$PRODUCT" '$2 ~ "^" p "-[0-9].*-" t "\\.msi$" {print toupper($1), $2; exit}')"
    [ -n "$line" ] || { echo "winget: no MSI for $1 in $SUMS" >&2; exit 1; }
    printf '%s\n' "$line"
}
read -r X64_SHA X64_FILE <<<"$(msi windows-x86_64)"
read -r ARM_SHA ARM_FILE <<<"$(msi windows-arm64)"
VERSION="${X64_FILE#"$PRODUCT"-}"
VERSION="${VERSION%-windows-x86_64.msi}"
# The build in the version, as `--version` shows it (1.0.0-rc.2+b36): two builds of a version are
# two versions to winget, each an upgrade of the one before.
case "$TAG" in b[0-9]*) case "$VERSION" in *+b*|*-b*) ;; *) VERSION="$VERSION+$TAG" ;; esac ;; esac
URL="$RELEASES/download/$TAG"
DIR="$OUT/manifests/$(printf %s "${ID:0:1}" | tr "[:upper:]" "[:lower:]")/${ID%%.*}/${ID#*.}/$VERSION"
mkdir -p "$DIR"

header() {
    printf '# yaml-language-server: $schema=https://aka.ms/winget-manifest.%s.%s.schema.json\n\n' "$1" "$SCHEMA"
    printf 'PackageIdentifier: %s\nPackageVersion: %s\n' "$ID" "$VERSION"
}

{
    header version
    printf 'DefaultLocale: en-US\nManifestType: version\nManifestVersion: %s\n' "$SCHEMA"
} >"$DIR/$ID.yaml"

{
    header installer
    cat <<EOF
InstallerType: msi
Scope: machine
UpgradeBehavior: install
Installers:
- Architecture: x64
  InstallerUrl: $URL/$X64_FILE
  InstallerSha256: $X64_SHA
- Architecture: arm64
  InstallerUrl: $URL/$ARM_FILE
  InstallerSha256: $ARM_SHA
ManifestType: installer
ManifestVersion: $SCHEMA
EOF
} >"$DIR/$ID.installer.yaml"

{
    header defaultLocale
    cat <<EOF
PackageLocale: en-US
Publisher: Koloq contributors
PublisherUrl: https://koloq.org
PackageName: $NAME
PackageUrl: https://koloq.org
License: MIT OR Apache-2.0
LicenseUrl: https://github.com/koloq-lang/koloq/blob/main/LICENSE-MIT
ShortDescription: $SHORT
Moniker: $MONIKER
Tags:
- compiler
- programming-language
- koloq
ReleaseNotesUrl: $RELEASES/tag/$TAG
ManifestType: defaultLocale
ManifestVersion: $SCHEMA
EOF
} >"$DIR/$ID.locale.en-US.yaml"

echo "winget: $DIR ($ID $VERSION)"
