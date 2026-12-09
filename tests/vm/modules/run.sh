#!/usr/bin/env bash
# Copyright (c) 2026 Koloq contributors
# SPDX-License-Identifier: MIT OR Apache-2.0
#
# The C VM built with each of its modules off (include/kqvm/kqvm_config.h, KQVM_ENABLE_<module>=0),
# one at a time, each in a copy of vm: a module whose absence breaks the build of the rest
# fails the step, named with the first error. The gate's step 7, at N3 only (about 2 minutes on
# 8 cores); the footprint measured for a signature builds the same VMs
# (bench/signature/signature.sh).
#
#   tests/vm/modules/run.sh <work-dir>
#
# The builds are independent: KQVM_MODULES_JOBS of them (default: the cores, at most 8, each
# -flto compiler taking its share of memory) run side by side, each in a copy of its own, since
# bin/kqvm is one compiler command over every source and make's -j does not split it.
#
# The counts end the output:
#
#   modules off: 26 of 26 build
set -u
work="${1:?usage: run.sh <work-dir>}"
src="$(cd "$(dirname "$0")/../../../vm" && pwd)"
cores="$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 4)"
[ "$cores" -gt 8 ] 2>/dev/null && cores=8
jobs="${KQVM_MODULES_JOBS:-$cores}"
mkdir -p "$work"
# The modules and the flags that turn each off.
mods=()
for mod in $(sed -n 's/^#ifndef KQVM_ENABLE_\([A-Z0-9_]*\).*/\1/p' "$src/include/kqvm/kqvm_config.h" | sort -u); do
    # not modules: the debugger's and the profiler's seams, the opcode counts; FS and
    # UNICODE_NAMES go off with IO and UNICODE, which hold them
    case "$mod" in DEBUG|OPCODE_PROFILE|PROFILE|UNICODE_NAMES|FS) continue ;; esac
    mods+=("$mod")
done
# One copy of the sources a slot, without what a build left (bin/).
slot=0
while [ "$slot" -lt "$jobs" ]; do
    copy="$work/c99_$slot"
    rm -rf "$copy"
    mkdir -p "$copy"
    (cd "$src" && tar cf - --exclude ./bin --exclude ./cmake-build . ) | (cd "$copy" && tar xf -)
    slot=$((slot + 1))
done
# build_off <slot> <module>: kqvm built in the slot's copy with the module off; its status in
# <work>/module_<module>.status (ok or failed), its output in <work>/module_<module>.log.
build_off() {
    local copy="$work/c99_$1" mod="$2" extra="-DKQVM_ENABLE_$2=0"
    [ "$mod" = IO ] && extra="$extra -DKQVM_ENABLE_FS=0"
    [ "$mod" = UNICODE ] && extra="$extra -DKQVM_ENABLE_UNICODE_NAMES=0"
    rm -f "$copy/bin/kqvm"
    if make -s -C "$copy" -B bin/kqvm KQVM_EXTRA_CFLAGS="$extra" >"$work/module_$mod.log" 2>&1 && [ -x "$copy/bin/kqvm" ]; then
        echo ok >"$work/module_$mod.status"
    else
        echo failed >"$work/module_$mod.status"
    fi
}
# In batches of <jobs>: a slot's copy is used by one build at a time.
i=0
for mod in "${mods[@]}"; do
    build_off "$((i % jobs))" "$mod" &
    i=$((i + 1))
    [ $((i % jobs)) -eq 0 ] && wait
done
wait
built=0
total=0
for mod in "${mods[@]}"; do
    total=$((total + 1))
    if [ "$(cat "$work/module_$mod.status" 2>/dev/null)" = ok ]; then
        built=$((built + 1))
    else
        echo "modules off: FAILED: $mod: $(grep -m1 -E 'error|Undefined|undefined' "$work/module_$mod.log")"
    fi
done
echo "modules off: $built of $total build"
[ "$built" -eq "$total" ]
