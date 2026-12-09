#!/usr/bin/env bash
# Copyright (c) 2026 Koloq contributors
# SPDX-License-Identifier: MIT OR Apache-2.0
#########################################################################################
# The runtime image (install/docker/Dockerfile.runtime), for amd64 and arm64, from the
# release's musl archives of Koloq Runtime.
#
#   install/docker.sh <archives-dir> <image>:<tag> [--push]
#
# <archives-dir> holds koloq-runtime-<version>-linux-x86_64-musl.tar.gz and
# koloq-runtime-<version>-linux-arm64-musl.tar.gz (one of them builds that platform alone).
# <image> is the image's name with its registry (the release's: ghcr.io/koloq-lang/runtime).
# Without --push the image is built and loaded for this machine's platform only (a check);
# with --push both platforms are built and pushed. Needs docker with buildx (and QEMU's
# binfmt for the other platform).
#########################################################################################
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
DIR="${1:?usage: install/docker.sh <archives-dir> <image>:<tag> [--push]}"
IMAGE="${2:?usage: install/docker.sh <archives-dir> <image>:<tag> [--push]}"
PUSH="${3:-}"
command -v docker >/dev/null || { echo "docker: docker is needed" >&2; exit 1; }
DIR="$(cd "$DIR" && pwd)"

platforms=""
ls "$DIR"/koloq-runtime-*-linux-x86_64-musl.tar.gz >/dev/null 2>&1 && platforms="$platforms,linux/amd64"
ls "$DIR"/koloq-runtime-*-linux-arm64-musl.tar.gz >/dev/null 2>&1 && platforms="$platforms,linux/arm64"
platforms="${platforms#,}"
[ -n "$platforms" ] || { echo "docker: no koloq-runtime-*-linux-<arch>-musl.tar.gz in $DIR" >&2; exit 1; }

WORK="$(mktemp -d "${TMPDIR:-/tmp}/koloq-docker.XXXXXX")"
trap 'rm -rf "$WORK"' EXIT
cp "$HERE/docker/Dockerfile.runtime" "$WORK/Dockerfile"
cp "$DIR"/koloq-runtime-*-musl.tar.gz "$WORK/"

if [ "$PUSH" = --push ]; then
    docker buildx build --platform "$platforms" -t "$IMAGE" --push "$WORK"
else
    docker buildx build --load -t "$IMAGE" "$WORK"
    docker run --rm "$IMAGE" kqvm --version
    docker run --rm "$IMAGE" kqapp --version
    # Not root.
    [ "$(docker run --rm "$IMAGE" id -un)" = app ] || { echo "docker: the image runs as root" >&2; exit 1; }
fi
echo "docker: $IMAGE ($platforms)"
