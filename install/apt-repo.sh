#!/usr/bin/env bash
# Copyright (c) 2026 Koloq contributors
# SPDX-License-Identifier: MIT OR Apache-2.0
#########################################################################################
# The signed apt repository of Koloq: the .deb packages of install/deb.sh added to
# a repository directory (a clone of koloq-lang/apt, served by GitHub Pages), its indexes
# written again and signed.
#
#   install/apt-repo.sh <repo-dir> <deb>...
#
# The repository has one suite, `stable`, one component, `main`, and the architectures
# amd64 and arm64:
#   pool/main/k/<package>/<file>.deb     the packages
#   dists/stable/main/binary-<arch>/     Packages and Packages.gz
#   dists/stable/Release                 the SHA-256 of the indexes; InRelease (clear-signed)
#                                        and Release.gpg (detached) sign it
#   koloq.gpg, koloq.asc               the public key, binary (for /usr/share/keyrings) and
#                                        armored
#   README.md                            how to add the repository
#   .nojekyll, CNAME                     GitHub Pages serves the files as they are; CNAME
#                                        names the host of KOLOQ_APT_URL when it is not a
#                                        github.io one (a publication replaces the whole
#                                        repository, and Pages forgets a custom domain whose
#                                        CNAME is gone)
#
# GitHub Pages limits a site to 1 GB: the pool keeps the packages of the last
# KOLOQ_APT_KEEP toolchain versions (3 by default) and drops the older ones; a release adds
# about 60 MB.
#
# Environment:
#   KOLOQ_APT_KEY         the fingerprint of the signing key, in the gpg keyring (required)
#   KOLOQ_APT_PASSPHRASE  its passphrase, when it has one
#   KOLOQ_APT_URL         the repository's address in the README, and its custom domain
#                          (https://koloq-lang.github.io/apt by default)
#   KOLOQ_APT_KEEP        the toolchain versions kept (3)
#   SOURCE_DATE_EPOCH      the Release's date, when it is set
#
# Needs dpkg-deb, dpkg (to compare versions) and gpg. A package already in the pool with the
# same name is replaced only when its bytes differ (the release that made it was rebuilt).
#########################################################################################
set -euo pipefail
usage="usage: install/apt-repo.sh <repo-dir> <deb>..."
REPO="${1:?$usage}"
shift
[ "$#" -gt 0 ] || { echo "$usage" >&2; exit 1; }
KEY="${KOLOQ_APT_KEY:?apt-repo: KOLOQ_APT_KEY, the fingerprint of the signing key, is not set}"
URL="${KOLOQ_APT_URL:-https://koloq-lang.github.io/apt}"
KEEP="${KOLOQ_APT_KEEP:-3}"
SUITE=stable
COMPONENT=main
ARCHS="amd64 arm64"
for c in dpkg-deb dpkg gpg gzip; do
    command -v "$c" >/dev/null || { echo "apt-repo: $c is needed" >&2; exit 1; }
done
mkdir -p "$REPO"
REPO="$(cd "$REPO" && pwd)"

sha256() { if command -v sha256sum >/dev/null; then sha256sum "$1" | cut -d' ' -f1; else shasum -a 256 "$1" | cut -d' ' -f1; fi; }
md5() { if command -v md5sum >/dev/null; then md5sum "$1" | cut -d' ' -f1; else md5 -q "$1"; fi; }
size() { wc -c <"$1" | tr -d ' '; }

# The packages given: into the pool, at pool/main/<letter>/<package>/.
for deb in "$@"; do
    [ -f "$deb" ] || { echo "apt-repo: $deb: no such file" >&2; exit 1; }
    pkg="$(dpkg-deb -f "$deb" Package)"
    arch="$(dpkg-deb -f "$deb" Architecture)"
    case " $ARCHS " in *" $arch "*) ;; *) echo "apt-repo: $deb: architecture $arch is not one of $ARCHS" >&2; exit 1 ;; esac
    dir="$REPO/pool/$COMPONENT/${pkg:0:1}/$pkg"
    mkdir -p "$dir"
    dest="$dir/$(basename "$deb")"
    if [ -f "$dest" ] && cmp -s "$deb" "$dest"; then
        continue
    fi
    cp "$deb" "$dest"
    echo "apt-repo: added pool/$COMPONENT/${pkg:0:1}/$pkg/$(basename "$deb")"
done

# The toolchain versions in the pool, newest first; the packages of the others are dropped.
versions=()
while IFS= read -r v; do
    placed=0
    for i in "${!versions[@]}"; do
        if dpkg --compare-versions "$v" gt "${versions[$i]}"; then
            versions=("${versions[@]:0:$i}" "$v" "${versions[@]:$i}")
            placed=1
            break
        fi
    done
    [ "$placed" = 1 ] || versions+=("$v")
done < <(find "$REPO/pool" -name '*.deb' -exec dpkg-deb -f {} Version \; | LC_ALL=C sort -u)
kept=" ${versions[*]:0:$KEEP} "
while IFS= read -r deb; do
    v="$(dpkg-deb -f "$deb" Version)"
    case "$kept" in *" $v "*) continue ;; esac
    rm -f "$deb"
    echo "apt-repo: dropped ${deb#"$REPO"/} (version $v, older than the last $KEEP)"
done < <(find "$REPO/pool" -name '*.deb' | LC_ALL=C sort)
find "$REPO/pool" -type d -empty -delete

# The indexes: one Packages per architecture, its entries in the order of their paths.
DIST="$REPO/dists/$SUITE"
rm -rf "$DIST"
for arch in $ARCHS; do
    out="$DIST/$COMPONENT/binary-$arch"
    mkdir -p "$out"
    : >"$out/Packages"
    while IFS= read -r deb; do
        [ "$(dpkg-deb -f "$deb" Architecture)" = "$arch" ] || continue
        {
            dpkg-deb -f "$deb"
            printf 'Filename: %s\nSize: %s\nMD5sum: %s\nSHA256: %s\n\n' \
                "${deb#"$REPO"/}" "$(size "$deb")" "$(md5 "$deb")" "$(sha256 "$deb")"
        } >>"$out/Packages"
    done < <(find "$REPO/pool" -name '*.deb' | LC_ALL=C sort)
    gzip -9nc "$out/Packages" >"$out/Packages.gz"
done

# The Release: what the suite holds and the SHA-256 of each index, then signed.
if [ -n "${SOURCE_DATE_EPOCH:-}" ]; then
    date="$(LC_ALL=C date -u -d "@$SOURCE_DATE_EPOCH" '+%a, %d %b %Y %H:%M:%S UTC' 2>/dev/null ||
        LC_ALL=C date -u -r "$SOURCE_DATE_EPOCH" '+%a, %d %b %Y %H:%M:%S UTC')"
else
    date="$(LC_ALL=C date -u '+%a, %d %b %Y %H:%M:%S UTC')"
fi
{
    printf 'Origin: koloq\nLabel: Koloq\nSuite: %s\nCodename: %s\n' "$SUITE" "$SUITE"
    printf 'Date: %s\nArchitectures: %s\nComponents: %s\n' "$date" "$ARCHS" "$COMPONENT"
    printf 'Description: Koloq Development Kit and Koloq Runtime\n'
    printf 'SHA256:\n'
    (cd "$DIST" && find . -type f -name 'Packages*' | sed 's|^\./||' | LC_ALL=C sort) | while IFS= read -r f; do
        printf ' %s %16s %s\n' "$(sha256 "$DIST/$f")" "$(size "$DIST/$f")" "$f"
    done
} >"$DIST/Release"

sign=(gpg --batch --yes --local-user "$KEY" --digest-algo SHA512)
if [ -n "${KOLOQ_APT_PASSPHRASE:-}" ]; then
    passfile="$(mktemp "${TMPDIR:-/tmp}/koloq-apt.XXXXXX")"
    trap 'rm -f "$passfile"' EXIT
    chmod 600 "$passfile"
    printf '%s' "$KOLOQ_APT_PASSPHRASE" >"$passfile"
    sign+=(--pinentry-mode loopback --passphrase-file "$passfile")
fi
"${sign[@]}" --clearsign --output "$DIST/InRelease" "$DIST/Release"
"${sign[@]}" --armor --detach-sign --output "$DIST/Release.gpg" "$DIST/Release"

# The public key, and how to use the repository.
gpg --batch --yes --export "$KEY" >"$REPO/koloq.gpg"
gpg --batch --yes --armor --export "$KEY" >"$REPO/koloq.asc"
[ -s "$REPO/koloq.gpg" ] || { echo "apt-repo: no public key for $KEY in the keyring" >&2; exit 1; }
# GitHub Pages: no Jekyll, and the custom domain kept.
: >"$REPO/.nojekyll"
host="${URL#https://}"
host="${host%%/*}"
case "$host" in
    *.github.io) rm -f "$REPO/CNAME" ;;
    *) printf '%s\n' "$host" >"$REPO/CNAME" ;;
esac
cat >"$REPO/README.md" <<EOF
# Koloq apt repository

The Debian and Ubuntu packages of [Koloq](https://koloq.org), for amd64 and arm64,
signed by the key \`$KEY\`.

\`\`\`sh
sudo install -d /etc/apt/keyrings
curl -fsSL $URL/koloq.gpg | sudo tee /etc/apt/keyrings/koloq.gpg >/dev/null
echo "deb [signed-by=/etc/apt/keyrings/koloq.gpg] $URL $SUITE $COMPONENT" | sudo tee /etc/apt/sources.list.d/koloq.list
sudo apt update
sudo apt install koloq            # the development kit; or koloq-runtime, to run programs
\`\`\`

\`koloq\` gives the commands of the current version in \`/usr/bin\`. Each version is also a
package of its own, \`koloq-<version>\`, installed under \`/usr/lib/koloq/<version>/\`
beside the others. The repository keeps the last $KEEP versions.
EOF
echo "apt-repo: $REPO -- ${#versions[@]} version(s) seen, ${versions[*]:0:$KEEP} kept; dists/$SUITE signed by $KEY"
