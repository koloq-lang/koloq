#!/usr/bin/env bash
# Copyright (c) 2026 Koloq contributors
# SPDX-License-Identifier: MIT OR Apache-2.0
#########################################################################################
# Koloq Native Toolchain (kqtc.*)
# ------------------------------
#
# Build the native-toolchain support library `kqtc.kqs` from its Koloq sources under
# `toolchain/kqtc/`. This is the umbrella library backing every `kqtc.format.*`,
# `kqtc.frontend.*`, ... sub-module (see doc/tech/toolchain/).
#
# Requires an active development environment (build/devenv.sh), which sets
# KOLOQ_STD_LIB. The standard library must already be built there
# (`build/build_stdlib.sh`).
#
# Usage:
#   build/build_kqtc.sh [<output-lib-dir>]
#
# <output-lib-dir> defaults to $KOLOQ_STD_LIB so the toolchain library sits alongside
# the standard library and resolves without an extra -l flag.
#########################################################################################

set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
KQTC_SRC_ROOT="$(cd "$HERE/../toolchain" && pwd)"   # toolchain: kqtc/ is its source directory

if [ -z "${KOLOQ_STD_LIB:-}" ]; then
    echo "Error: KOLOQ_STD_LIB is not set (activate the development environment first: build/devenv.sh, doc/BUILDING.md section 2)" >&2
    exit 1
fi

OUT_LIB_DIR="${1:-$KOLOQ_STD_LIB}"
mkdir -p "$OUT_LIB_DIR"

# KQTC_NO_DOCS=1: without the embedded documentation -- several times quicker to build;
# for the targeted test levels (tests/run_checks.sh --targeted, --step), which do not
# read it. The installed library always has it. The version is the package's
# (toolchain/kqtc/koloq.toml, which build/version.sh writes: the toolchain's without its
# +build), as `koloq build -C toolchain` embeds it.
if ! KQTC_VERSION="$("$HERE/version.sh" semver)"; then
    echo "Error: version.sh semver failed" >&2
    exit 1
fi
KQTC_VERSION="${KQTC_VERSION%%+*}"
DOC_FLAGS=(--embed-docs --doc-package kqtc --doc-version "$KQTC_VERSION")
if [ "${KQTC_NO_DOCS:-0}" = 1 ]; then
    DOC_FLAGS=()
fi

# The native kqc by default, the published seed with KOLOQ_KQC=seed.
# shellcheck source=kqc_choice.sh
source "$HERE/kqc_choice.sh"
kqc_choose
# The names of its options (a published seed may know only the earlier ones).
kqc_option_names

echo "-> kqtc toolchain library (kqtc.kqs)"
cd "$KQTC_SRC_ROOT"
# --package-name: the identity koloq gives the package (toolchain/kqtc/koloq.toml),
# which the DEBUG section records -- `koloq build -C toolchain` and this script
# must make the same files (the native suite's selfhost stage).
kqtc_args=(kqtc -f -d "$OUT_LIB_DIR" -l "$KOLOQ_STD_LIB" "$KQC_KQS" kqtc.kqs --package-name kqtc
    ${DOC_FLAGS[@]+"${DOC_FLAGS[@]}"} --clean-objects)
# Quiet hides the errors too: on a failure, compile again without it to show them.
if ! "${KQC_CMD[@]}" "${kqtc_args[@]}" "$KQC_QUIET"; then
    "${KQC_CMD[@]}" "${kqtc_args[@]}" >&2 || true
    echo "build_kqtc.sh: kqtc did not build" >&2
    exit 1
fi

echo "-> done: $OUT_LIB_DIR/kqtc.kqs"
