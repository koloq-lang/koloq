#!/usr/bin/env bash
# Copyright (c) 2026 Koloq contributors
# SPDX-License-Identifier: MIT OR Apache-2.0
#########################################################################################
# The base configuration schema, runtime.schema.toml, kept with the VM that reads the files
# it describes. The VM does not read the schema: this step compares them.
#   1. the structure: each key `kqvm --descriptor-keys` gives, described by the schema with
#      the same kind, bounds, values and old name; each key the schema describes on a table
#      the VM reads, read by the VM ([lifecycle] and [relations] are koloq's alone);
#   2. the behaviour: descriptors and runtime.toml files that try each key (the bounds and
#      one past them, each value and one outside, another type, each old name, the durations
#      of tests/lang/modules/time/data/spans.txt, sizes), read by the VM
#      (`kqvm --check-descriptor`, `--check-runtime-config`), by the module runtime and by the
#      schema: all three accept or all refuse, and the VM and the module give one message.
# Each difference is named (`runtime schema: FAILED: …`).
#
# Usage: tests/runtime_schema/check_runtime_schema.sh <lib dir> <bin dir>
#########################################################################################
set -uo pipefail
export LC_ALL=C
LIB="${1:?usage: check_runtime_schema.sh <lib dir> <bin dir>}"
BIN="${2:?usage: check_runtime_schema.sh <lib dir> <bin dir>}"
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$HERE/../.." && pwd)"
WORK="$(mktemp -d "${TMPDIR:-/tmp}/nxruntimeschema.XXXXXX")"
trap 'rm -rf "$WORK"' EXIT
KQVM="${KOLOQ_C_VM:-$REPO/vm/bin/kqvm}"
export PATH="$BIN:$(dirname "$KQVM"):$PATH"
export KOLOQ_STD_LIB="$LIB"
source "$REPO/toolchain/tests/lib/common.sh"

PROG="$(kq_build_program "$HERE/runtime_schema.kq" "$LIB" "$WORK")" || {
    echo "runtime schema: FAILED -- cannot build runtime_schema.kq"
    exit 1
}
mkdir -p "$WORK/cases"
"$KQVM" --descriptor-keys >"$WORK/keys.txt" || { echo "runtime schema: FAILED -- kqvm --descriptor-keys"; exit 1; }
status=0
"$KQVM" --heap-size 256M "$PROG" cases "$LIB" "$WORK/keys.txt" "$WORK/cases" "$REPO/tests/lang/modules/time/data/spans.txt" || status=1
# One VM for every file of a kind; a refusal is an answer, not a failure of the step.
xargs "$KQVM" --check-descriptor <"$WORK/cases/descriptors.txt" >"$WORK/vm_descriptors.txt"
xargs "$KQVM" --check-runtime-config <"$WORK/cases/configs.txt" >"$WORK/vm_configs.txt"
"$KQVM" --heap-size 256M "$PROG" compare "$LIB" "$WORK/cases" "$WORK/vm_descriptors.txt" "$WORK/vm_configs.txt" || status=1
[ $status -eq 0 ] || echo "runtime schema: FAILED"
exit $status
