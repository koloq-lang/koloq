#!/usr/bin/env bash
# Copyright (c) 2026 Koloq contributors
# SPDX-License-Identifier: MIT OR Apache-2.0
#########################################################################################
# The Windows Installer package (.msi) of a Windows toolchain, or of Koloq Runtime.
#
#   install/msi.sh <toolchain-dir> <out-dir>          (Windows, Git Bash; WiX 5 on PATH)
#
# Writes <out-dir>/<toolchain-name>.msi from install/msi/koloq.wxs: the toolchain whole under
# %ProgramFiles%\koloq\<version>\ (runtime-<version> for the runtime), its bin at the end of
# the system's PATH. Installed for the machine (administrator), silently with
# `msiexec /i <file> /qn`, deployable by GPO or Intune; a later build replaces an earlier one
# (the toolchain and the runtime are two products, each with its UpgradeCode, never changed).
# The MSI version is <major>.<minor>.<build>: Windows Installer compares three numbers, and
# the build number only grows. The toolchain holds the runtime's commands too: one refuses to
# install while the other is (each marks itself under HKLM\Software\koloq\products).
#########################################################################################
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$HERE/.." && pwd)"
KIT="${1:?usage: install/msi.sh <toolchain-dir> <out-dir>}"
OUT="${2:?usage: install/msi.sh <toolchain-dir> <out-dir>}"
KIT="$(cd "$KIT" && pwd)"
command -v wix >/dev/null || { echo "msi: wix (WiX 5: dotnet tool install --global wix --version 5.0.2) is needed" >&2; exit 1; }

# The two products' upgrade codes: what makes a later build replace an earlier one.
KIT_UPGRADE_CODE=9AF5367E-43DC-447A-9B73-982C76B913B5
RUNTIME_UPGRADE_CODE=AD2AF42B-A778-4967-829F-11A3293FD6AD

name="$(basename "$KIT")"
case "$name" in
    koloq-runtime-*) rest="${name#koloq-runtime-}"; product="Koloq Runtime"; code=$RUNTIME_UPGRADE_CODE; prefix=runtime-
        role=runtime; other=kit; other_name="Koloq Development Kit" ;;
    koloq-*) rest="${name#koloq-}"; product="Koloq Development Kit"; code=$KIT_UPGRADE_CODE; prefix=
        role=kit; other=runtime; other_name="Koloq Runtime" ;;
    *) echo "msi: $KIT is not a kit (koloq-<version>-<target>)" >&2; exit 1 ;;
esac
case "$rest" in
    *-windows-x86_64) arch=x64; version="${rest%-windows-x86_64}" ;;
    *-windows-arm64) arch=arm64; version="${rest%-windows-arm64}" ;;
    *) echo "msi: $name is not a Windows toolchain" >&2; exit 1 ;;
esac
[ -f "$KIT/bin/kqvm.exe" ] || { echo "msi: $KIT/bin/kqvm.exe is missing" >&2; exit 1; }
build="$(sed -n 's/^build = //p' "$REPO/VERSION")"
IFS=. read -r major minor _ <<<"${version%%-*}"
msiver="$major.$minor.$build"

mkdir -p "$OUT"
OUT="$(cd "$OUT" && pwd)"
winpath() { if command -v cygpath >/dev/null; then cygpath -w "$1"; else printf '%s' "$1"; fi; }
wix build -arch "$arch" \
    -d "ProductName=$product $version" -d "Version=$msiver" -d "DirName=$prefix$version" \
    -d "KitDir=$(winpath "$KIT")" -d "UpgradeCode=$code" \
    -d "Role=$role" -d "Other=$other" -d "OtherName=$other_name" \
    -o "$(winpath "$OUT/$name.msi")" "$(winpath "$HERE/msi/koloq.wxs")"
rm -f "$OUT/$name.wixpdb"
echo "msi: $OUT/$name.msi ($product $version, MSI version $msiver, $arch)"
