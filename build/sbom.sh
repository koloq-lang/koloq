#!/usr/bin/env bash
# Copyright (c) 2026 Koloq contributors
# SPDX-License-Identifier: MIT OR Apache-2.0
#########################################################################################
# The software bill of materials of a release: SPDX 2.3, JSON.
#
#   build/sbom.sh <toolchain-dir> <out.spdx.json>
#
# Koloq and what a distribution includes or links, each with its version, its license
# (THIRD_PARTY_LICENSES has their texts) and how it is there:
#   - linked into the VM: OpenSSL, PCRE2, zlib, libffi (their versions: the vcpkg ports
#     the release builds them from, $KOLOQ_VCPKG_ROOT; OpenSSL's, vm/vcpkg-overlays);
#   - beside the VM in a Windows toolchain, loaded by lang.ffi: SQLite (its vcpkg port);
#   - included: BLAKE3's sources (vm/third_party/blake3), the Unicode Character
#     Database's tables, CLDR's locale data, the tz database (its release: tzdata.dat's
#     header, in the toolchain).
# The document is the same bytes for the same commit: its date is the commit's.
#########################################################################################
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$HERE/.." && pwd)"
KIT="${1:?usage: build/sbom.sh <toolchain-dir> <out.spdx.json>}"
OUT="${2:?usage: build/sbom.sh <toolchain-dir> <out.spdx.json>}"
VCPKG="${KOLOQ_VCPKG_ROOT:-$(cd "$REPO/.." && pwd)/vcpkg}"
[ -d "$VCPKG/ports" ] || VCPKG="$HOME/Dev/vcpkg"
[ -d "$VCPKG/ports" ] || { echo "sbom: no vcpkg ports in $VCPKG (KOLOQ_VCPKG_ROOT)" >&2; exit 1; }
[ -f "$KIT/lib/resources/datetime/tzdata.dat" ] || { echo "sbom: $KIT is not a kit (lib/resources/datetime/tzdata.dat)" >&2; exit 1; }

# port_version <vcpkg.json>: its version, whichever field holds it.
port_version() {
    sed -n 's/.*"version[a-z-]*" *: *"\([^"]*\)".*/\1/p' "$1" | head -1
}
OPENSSL="$(port_version "$REPO/vm/vcpkg-overlays/openssl/vcpkg.json")"
PCRE2="$(port_version "$VCPKG/ports/pcre2/vcpkg.json")"
ZLIB="$(port_version "$VCPKG/ports/zlib/vcpkg.json")"
LIBFFI="$(port_version "$VCPKG/ports/libffi/vcpkg.json")"
SQLITE="$(port_version "$VCPKG/ports/sqlite3/vcpkg.json")"
BLAKE3="$(sed -n 's/^Version: \*\*\([0-9.]*\)\*\*.*/\1/p' "$REPO/vm/third_party/blake3/README.koloq.md" | head -1)"
UNICODE="$(grep -o 'Unicode [0-9][0-9.]*' "$REPO/vm/tools/gen_unicode_tables.py" | head -1 | cut -d' ' -f2)"
CLDR="$(sed -n 's/^CLDR_VERSION = "\([^"]*\)".*/\1/p' "$REPO/toolchain/tools/kqcldr/fetch_cldr.py")"
# tzdata.dat: magic (8), format (4), then the IANA release, 16 bytes NUL-padded.
TZ="$(dd if="$KIT/lib/resources/datetime/tzdata.dat" bs=1 skip=12 count=16 2>/dev/null | tr -d '\000')"
for v in OPENSSL PCRE2 ZLIB LIBFFI SQLITE BLAKE3 UNICODE CLDR TZ; do
    [ -n "${!v}" ] || { echo "sbom: no version found for $v" >&2; exit 1; }
done

SHOW="$(bash "$REPO/build/version.sh" show)"
VERSION="${SHOW%% *}"
COMMIT="$(git -C "$REPO" rev-parse HEAD)"
CREATED="$(TZ=UTC git -C "$REPO" log -1 --date=format-local:%Y-%m-%dT%H:%M:%SZ --format=%cd)"

# package <id> <name> <version> <license> <url> <comment>: one SPDX package.
package() {
    printf '    {\n      "SPDXID": "SPDXRef-%s",\n      "name": "%s",\n      "versionInfo": "%s",\n' "$1" "$2" "$3"
    printf '      "downloadLocation": "%s",\n      "filesAnalyzed": false,\n' "$5"
    printf '      "licenseConcluded": "%s",\n      "licenseDeclared": "%s",\n' "$4" "$4"
    printf '      "copyrightText": "NOASSERTION",\n      "comment": "%s"\n    }' "$6"
}
# relation <type> <id>: Koloq to one of its parts.
relation() {
    printf '    { "spdxElementId": "SPDXRef-koloq", "relationshipType": "%s", "relatedSpdxElement": "SPDXRef-%s" }' "$1" "$2"
}

{
    printf '{\n  "spdxVersion": "SPDX-2.3",\n  "dataLicense": "CC0-1.0",\n  "SPDXID": "SPDXRef-DOCUMENT",\n'
    printf '  "name": "koloq-%s",\n' "$VERSION"
    printf '  "documentNamespace": "https://koloq.org/spdx/koloq-%s-%s",\n' "$VERSION" "$COMMIT"
    printf '  "creationInfo": {\n    "created": "%s",\n' "$CREATED"
    printf '    "creators": ["Organization: Koloq contributors", "Tool: build/sbom.sh"]\n  },\n'
    printf '  "documentDescribes": ["SPDXRef-koloq"],\n'
    printf '  "hasExtractedLicensingInfos": [\n    {\n      "licenseId": "LicenseRef-Public-Domain",\n'
    printf '      "name": "Public domain",\n      "extractedText": "The authors place this work in the public domain."\n    }\n  ],\n'
    printf '  "packages": [\n'
    printf '    {\n      "SPDXID": "SPDXRef-koloq",\n      "name": "koloq",\n      "versionInfo": "%s",\n' "$VERSION"
    printf '      "supplier": "Organization: Koloq contributors",\n'
    printf '      "downloadLocation": "git+https://github.com/koloq-lang/koloq@%s",\n      "filesAnalyzed": false,\n' "$COMMIT"
    printf '      "licenseConcluded": "MIT OR Apache-2.0",\n      "licenseDeclared": "MIT OR Apache-2.0",\n'
    printf '      "copyrightText": "2026 Koloq contributors"\n    },\n'
    package openssl OpenSSL "$OPENSSL" "Apache-2.0" "https://www.openssl.org/" "linked into the VM (crypto, net.tls, crypto.kdf)"; printf ',\n'
    package pcre2 PCRE2 "$PCRE2" "BSD-3-Clause WITH PCRE2-exception" "https://github.com/PCRE2Project/pcre2" "linked into the VM (regex)"; printf ',\n'
    package zlib zlib "$ZLIB" "Zlib" "https://zlib.net/" "linked into the VM (compress); the system's under macOS"; printf ',\n'
    package libffi libffi "$LIBFFI" "MIT" "https://github.com/libffi/libffi" "linked into the VM (lang.ffi); the system's under macOS"; printf ',\n'
    package sqlite SQLite "$SQLITE" "blessing" "https://sqlite.org/" "sqlite3.dll beside the VM in a Windows toolchain, loaded by lang.ffi (db); the system's elsewhere"; printf ',\n'
    package blake3 BLAKE3 "$BLAKE3" "Apache-2.0 OR CC0-1.0" "https://github.com/BLAKE3-team/BLAKE3" "its portable C sources compiled into the VM (crypto)"; printf ',\n'
    package unicode "Unicode Character Database" "$UNICODE" "Unicode-3.0" "https://www.unicode.org/ucd/" "tables generated from it, in the VM and lib/unicode_names.dat"; printf ',\n'
    package cldr "Unicode CLDR" "$CLDR" "Unicode-3.0" "https://cldr.unicode.org/" "lib/resources/locale/cldr.ncdat, reduced from it (locale)"; printf ',\n'
    package tzdata "Time Zone Database" "$TZ" "LicenseRef-Public-Domain" "https://www.iana.org/time-zones" "lib/resources/datetime/tzdata.dat, compiled from it (datetime under Windows)"
    printf '\n  ],\n  "relationships": [\n'
    printf '    { "spdxElementId": "SPDXRef-DOCUMENT", "relationshipType": "DESCRIBES", "relatedSpdxElement": "SPDXRef-koloq" },\n'
    relation STATIC_LINK openssl; printf ',\n'
    relation STATIC_LINK pcre2; printf ',\n'
    relation STATIC_LINK zlib; printf ',\n'
    relation STATIC_LINK libffi; printf ',\n'
    relation DYNAMIC_LINK sqlite; printf ',\n'
    relation CONTAINS blake3; printf ',\n'
    relation CONTAINS unicode; printf ',\n'
    relation CONTAINS cldr; printf ',\n'
    relation CONTAINS tzdata
    printf '\n  ]\n}\n'
} >"$OUT"
echo "sbom: $OUT (koloq $VERSION; OpenSSL $OPENSSL, PCRE2 $PCRE2, zlib $ZLIB, libffi $LIBFFI, SQLite $SQLITE, BLAKE3 $BLAKE3, Unicode $UNICODE, CLDR $CLDR, tz $TZ)"
