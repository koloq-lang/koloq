#!/usr/bin/env bash
# Copyright (c) 2026 Koloq contributors
# SPDX-License-Identifier: MIT OR Apache-2.0
#########################################################################################
# Koloq Lang
# ----------
#
# The native seed of the bootstrap: a published kqc (with kqa and kql) that
# builds the first native kqc of a fresh checkout.
# It is the assets of a published build (doc/BUILDING.md), GitHub release b<N>: the tools
# kqc, kqa and kql as packages, <tool>-<version>-debug.kqp, the same packages the release
# carries for every tool (build/dist.sh). build/seed.txt names them and their
# SHA-256: the binaries are not in the repository.
#
#   build/seed.sh pack <dir>   the release's packages: every installed tool packed by
#                                   koloq in the installed toolchain's profile, into <dir> --
#                                   the seed (kqc, kqa, kql) and the others beside it; each
#                                   package must hold the installed program, and the packed kqc must
#                                   be the same compiler -- the tree's kqtc, kqc, kqa and
#                                   kql built by the installed kqc (stage 2), then by the
#                                   packed kqc on kqvm (stage 3), give the same bytes. Prints
#                                   the lines of seed.txt, whose `repo` is
#                                   $KOLOQ_SEED_REPO, else koloq-lang/koloq (the repository
#                                   the release is published in).
#   build/seed.sh fetch        the seed that seed.txt names: from the cache, else
#                                   downloaded, checked against its SHA-256; prints its
#                                   directory (kqc.kqx, kqa.kqx, kql.kqx)
#
# seed.txt has one of two forms: `format = kqp` with `asset.<tool>` and `sha256.<tool>`
# for kqc, kqa and kql (the packages); or, for the builds published before them, one
# `asset` and its `sha256`, koloq-seed-b<N>.tar.gz holding the three programs.
#
# The cache: $KOLOQ_SEED_CACHE, else ~/.cache/koloq/seed. KOLOQ_SEED_FILE takes a local
# seed instead of the release (offline, or before it is published): the directory of the
# packages, or the archive of the earlier form; the SHA-256 are checked all the same. The
# download uses `gh release download` when gh is there (a private repository needs it),
# else the release's public URL.
#
# The seed's programs run without any library (the stdlib's base and actor libraries
# are assembly): build.sh seed builds the standard library from its sources with them
# first. A seed runs on the kqvm whose format it carries: kqvm reads the format's version
# in the header and refuses another.
#########################################################################################
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$HERE/.." && pwd)"
SEED_TXT="$HERE/seed.txt"

sha256_of() {
    if command -v sha256sum >/dev/null 2>&1; then
        sha256sum "$1" | cut -d' ' -f1
    else
        shasum -a 256 "$1" | cut -d' ' -f1
    fi
}

field() {
    sed -n "s/^$1 = \\(.*\\)$/\\1/p" "$SEED_TXT"
}

do_pack() {
    local out="${1:?usage: seed.sh pack <dir>}" build tool work vm std kqp version
    [ -f "${KOLOQ_STD_BIN:?KOLOQ_STD_BIN is not set}/kqc" ] || { echo "seed.sh: no installed kqc: build/build.sh all" >&2; exit 1; }
    "$HERE/version.sh" check
    build="$(sed -n 's/^build = //p' "$REPO/VERSION")"
    version="$(sed -n 's/^version = //p' "$REPO/VERSION")"
    vm="$REPO/vm/bin/kqvm"
    [ -x "$vm" ] || { echo "seed.sh: no $vm: build/build.sh kqvm" >&2; exit 1; }
    std="${KOLOQ_STD_LIB:?KOLOQ_STD_LIB is not set}"
    [ -f "$std/base.kqs" ] || { echo "seed.sh: no standard library in $std: build/build.sh stdlib" >&2; exit 1; }
    mkdir -p "$out"
    out="$(cd "$out" && pwd)"
    work="$(mktemp -d "${TMPDIR:-/tmp}/nxseed.XXXXXX")"
    # The packages, in the profile the toolchain is installed in: each holds the installed program.
    # The seed is kqc, kqa and kql; every other installed tool is packed beside them, so that
    # the release carries all of them.
    local tools="kqc kqa kql" installed
    for installed in "$KOLOQ_STD_BIN"/kqx/*.kqx; do
        tool="$(basename "$installed" .kqx)"
        case " $tools " in *" $tool "*) ;; *) tools="$tools $tool" ;; esac
    done
    for tool in $tools; do
        "$KOLOQ_STD_BIN/koloq" pack -C "$REPO/toolchain" -p "$tool" --profile debug --out "$out" >"$work/pack-$tool.log" 2>&1 ||
            { cat "$work/pack-$tool.log" >&2; echo "seed.sh: koloq pack $tool failed" >&2; exit 1; }
        kqp="$out/$tool-$version-debug.kqp"
        mkdir -p "$work/packed"
        tar -xzOf "$kqp" "bin/$tool.kqx" >"$work/packed/$tool.kqx" ||
            { echo "seed.sh: $(basename "$kqp") holds no bin/$tool.kqx" >&2; exit 1; }
        cmp -s "$work/packed/$tool.kqx" "$KOLOQ_STD_BIN/kqx/$tool.kqx" ||
            { echo "seed.sh: $(basename "$kqp") does not hold the installed $tool.kqx" >&2; exit 1; }
    done
    # stage 2 with the installed kqc, stage 3 with the packed kqc on the tree's kqvm
    seed_stage "$work/stage2" "$KOLOQ_STD_BIN/kqc"
    seed_stage "$work/stage3" "$vm" --heap-size 2G "$work/packed/kqc.kqx" --
    for tool in kqtc.kqs kqc.kqx kqa.kqx kql.kqx; do
        cmp -s "$work/stage2/$tool" "$work/stage3/$tool" || {
            echo "seed.sh: stage 3 differs from stage 2 on $tool: the packed kqc is not the installed compiler (kept in $work)" >&2
            exit 1
        }
    done
    echo "seed.sh: stage 3 = stage 2 (kqtc.kqs, kqc, kqa, kql): the packed kqc compiles as the installed one" >&2
    rm -rf "${work:?}"
    echo "repo = ${KOLOQ_SEED_REPO:-koloq-lang/koloq}"
    echo "tag = b$build"
    echo "format = kqp"
    for tool in kqc kqa kql; do
        echo "asset.$tool = $tool-$version-debug.kqp"
        echo "sha256.$tool = $(sha256_of "$out/$tool-$version-debug.kqp")"
    done
}

# seed_stage <dir> <kqc command...>: the tree's kqtc (a library), then kqc, kqa and kql,
# compiled into <dir> by the given compiler, against the standard library.
seed_stage() {
    local dir="$1" tool log
    shift
    mkdir -p "$dir"
    log="$dir/build.log"
    echo "seed.sh: $(basename "$dir"): kqtc" >&2
    (cd "$REPO/toolchain" && "$@" kqtc -f -d "$dir" -c "$dir/cache_nxtc" \
        -l "$std" --std-dir "$std" --kqs kqtc.kqs --package-name kqtc) >>"$log" 2>&1 \
        || { cat "$log" >&2; echo "seed.sh: kqtc did not build in $(basename "$dir")" >&2; exit 1; }
    for tool in kqc kqa kql; do
        echo "seed.sh: $(basename "$dir"): $tool" >&2
        (cd "$REPO/toolchain/tools/$tool" && "$@" . -f -d "$dir" -c "$dir/cache_$tool" \
            -l "$dir" -l "$std" --std-dir "$std" --kqx "$tool.kqx" --package-name "$tool") >>"$log" 2>&1 \
            || { cat "$log" >&2; echo "seed.sh: $tool did not build in $(basename "$dir")" >&2; exit 1; }
    done
}

# download <asset> <file>: a release asset, or the local seed (KOLOQ_SEED_FILE).
download() {
    local asset="$1" file="$2"
    if [ -n "${KOLOQ_SEED_FILE:-}" ]; then
        if [ -d "$KOLOQ_SEED_FILE" ]; then
            cp "$KOLOQ_SEED_FILE/$asset" "$file"
        else
            cp "$KOLOQ_SEED_FILE" "$file"
        fi
    elif command -v gh >/dev/null 2>&1; then
        rm -f "$file"
        gh release download "$tag" -R "$repo" -p "$asset" -O "$file" >&2
    else
        curl -fsSL -o "$file" "https://github.com/$repo/releases/download/$tag/$asset"
    fi
}

# checked <asset> <sha256>: the asset in the cache, downloaded if it is not there with that
# SHA-256; refused when the download does not have it.
checked() {
    local asset="$1" sha="$2" file="$cache/$1"
    if [ -f "$file" ] && [ "$(sha256_of "$file")" = "$sha" ]; then
        return 0
    fi
    download "$asset" "$file.part"
    if [ "$(sha256_of "$file.part")" != "$sha" ]; then
        rm -f "$file.part"
        echo "seed.sh: $asset does not have the SHA-256 that seed.txt states: refused" >&2
        exit 1
    fi
    mv "$file.part" "$file"
}

do_fetch() {
    [ -f "$SEED_TXT" ] || { echo "seed.sh: no $SEED_TXT: no seed is published yet" >&2; exit 1; }
    local dir tool asset sha
    repo="$(field repo)"; tag="$(field tag)"
    [ -n "$repo" ] && [ -n "$tag" ] || { echo "seed.sh: $SEED_TXT lacks repo or tag" >&2; exit 1; }
    cache="${KOLOQ_SEED_CACHE:-${XDG_CACHE_HOME:-$HOME/.cache}/koloq/seed}"
    dir="$cache/$tag"
    mkdir -p "$cache"
    if [ "$(field format)" = kqp ]; then
        mkdir -p "$dir"
        for tool in kqc kqa kql; do
            asset="$(field "asset.$tool")"; sha="$(field "sha256.$tool")"
            [ -n "$asset" ] && [ -n "$sha" ] || { echo "seed.sh: $SEED_TXT lacks asset.$tool or sha256.$tool" >&2; exit 1; }
            checked "$asset" "$sha"
            tar -xzOf "$cache/$asset" "bin/$tool.kqx" >"$dir/$tool.kqx.part" 2>/dev/null &&
                [ -s "$dir/$tool.kqx.part" ] || { echo "seed.sh: $asset holds no bin/$tool.kqx" >&2; exit 1; }
            mv "$dir/$tool.kqx.part" "$dir/$tool.kqx"
        done
        echo "$dir"
        return 0
    fi
    asset="$(field asset)"; sha="$(field sha256)"
    [ -n "$asset" ] && [ -n "$sha" ] || { echo "seed.sh: $SEED_TXT lacks asset or sha256" >&2; exit 1; }
    if [ -f "$dir/kql.kqx" ] && [ -f "$cache/$asset" ] && [ "$(sha256_of "$cache/$asset")" = "$sha" ]; then
        echo "$dir"
        return 0
    fi
    checked "$asset" "$sha"
    rm -rf "${dir:?}"
    mkdir -p "$dir"
    tar -C "$dir" --strip-components 1 -xzf "$cache/$asset"
    for tool in kqc kqa kql; do
        [ -f "$dir/$tool.kqx" ] || { echo "seed.sh: $asset holds no $tool.kqx" >&2; exit 1; }
    done
    echo "$dir"
}

case "${1:-}" in
    pack) do_pack "${2:-}" ;;
    fetch) do_fetch ;;
    *) echo "usage: seed.sh pack <dir> | fetch" >&2; exit 2 ;;
esac
