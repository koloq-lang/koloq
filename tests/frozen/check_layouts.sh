#!/usr/bin/env bash
# Copyright (c) 2026 Koloq contributors
# SPDX-License-Identifier: MIT OR Apache-2.0
#########################################################################################
# The layouts a 1.x keeps (spec 14.6): the fields (name, type, offset) and the
# virtual slots of each class the standard library exports, the fields of each struct, the
# values of each enum -- what a binary an earlier 1.x built relies on, through the natives
# that read an object's fields and the libraries that share a class.
#   layouts.txt  `kqvm --layouts` of a probe program that names every exported class, struct
#                and enum of the standard library, and one instance of each generic class or
#                struct, every type parameter `int64` (a reference's size: the offsets of a
#                class or a string argument are the same).
# The list of types comes from the libraries themselves (their API index, as
# check_frozen_references.sh reads it), when the step runs: an exported type the probe's
# output lacks fails the step, named. The layouts are the VM's own, the same on every
# platform: one reference. Until the first release candidate it follows the tree: UPDATE=1
# rewrites it (review the diff); from the release candidate on it is frozen.
#
# Usage: tests/frozen/check_layouts.sh <lib dir> <bin dir>
#########################################################################################
set -uo pipefail
export LC_ALL=C
LIB="${1:?usage: check_layouts.sh <lib dir> <bin dir>}"
BIN="${2:?usage: check_layouts.sh <lib dir> <bin dir>}"
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$HERE/../.." && pwd)"
WORK="$(mktemp -d "${TMPDIR:-/tmp}/nxlayouts.XXXXXX")"
trap 'rm -rf "$WORK"' EXIT
KQVM="${KOLOQ_C_VM:-$REPO/vm/bin/kqvm}"
export PATH="$BIN:$(dirname "$KQVM"):$PATH"
export KOLOQ_STD_LIB="$LIB"
source "$REPO/toolchain/tests/lib/common.sh"

# The exported types, from each library's API index: `<name> <kind> <parameters> <module>`. A
# case of a sum type is named under its typedef (`template.Node.Text`): its module is the
# typedef's.
DUMP="$(kq_build_program "$HERE/api_reference.kq" "$LIB" "$WORK")" || { echo "layouts: FAILED -- cannot build api_reference"; exit 1; }
for lib in "$LIB"/*.kqs; do
    name="$(basename "$lib" .kqs)"
    case "$name" in kqtc|base|actor) continue ;; esac
    "$KQVM" --heap-size 512M "$DUMP" "$lib" 2>/dev/null
done | awk '{
    entry = $1; sub(/#.*/, "", entry)
    kind = $2; for (i = 3; i <= NF; i++) kind = kind " " $i
    if (kind == "typedef") typedefs[entry] = 1
    else if (kind == "class" || kind == "struct" || kind == "enum") types[++n] = entry " " kind " 0"
    else if (kind ~ /^generic (class|struct) [0-9]+$/) types[++n] = entry " " $3 " " $4
}
END {
    for (i = 1; i <= n; i++) {
        split(types[i], f, " ")
        module = f[1]; sub(/\.[^.]*$/, "", module)
        if (module in typedefs) sub(/\.[^.]*$/, "", module)
        print types[i], module
    }
}' | sort -u >"$WORK/types.txt"

# The probes: an import per module, a local per type, and each type's name in the RTTI
# printed (`module_path_Name`, `Name<int64,int64>`, or the runtime's own name of a type the
# standard library declares `#extern`, an exception of root): `<entry> <name>`. A hundred
# types per probe: one function naming them all is past the 256 types an 8-bit operand of
# `newarr` names (`kqx.md` 6.2), which the compiler refuses.
split -l 100 "$WORK/types.txt" "$WORK/chunk."
: >"$WORK/names.txt"
: >"$WORK/all.txt"
for chunk in "$WORK"/chunk.*; do
    probe="$chunk.kq"
    awk '
        {
            entry = $1; kind = $2; params = $3; module = $4
            if (module != "io" && module != "lang.rtti") imports[module] = 1
            args = ""
            for (i = 0; i < params; i++) args = args (i > 0 ? ", " : "") "int64"
            type = (kind == "struct" ? "struct " : kind == "enum" ? "enum " : "") entry (params > 0 ? "<" args ">" : "")
            lines[NR] = "    var v" NR " : array<" type "> = []\n    io.println(\"" entry " \" + lang.rtti.type_of(v" NR ").element_type().name())"
        }
        END {
            print "program layout_probe\n\nimport io\nimport lang.rtti"
            n = 0; for (m in imports) sorted[++n] = m
            for (i = 1; i <= n; i++) for (j = i + 1; j <= n; j++) if (sorted[j] < sorted[i]) { t = sorted[i]; sorted[i] = sorted[j]; sorted[j] = t }
            for (i = 1; i <= n; i++) print "import " sorted[i]
            print "\nfn main() {"
            for (i = 1; i <= NR; i++) print lines[i]
            print "}"
        }' "$chunk" >"$probe"
    mkdir -p "$WORK/build.$(basename "$chunk")"
    PROBE="$(kq_build_program "$probe" "$LIB" "$WORK/build.$(basename "$chunk")")" || { echo "layouts: FAILED -- a probe does not build ($probe)"; exit 1; }
    "$KQVM" "$PROBE" >>"$WORK/names.txt" || { echo "layouts: FAILED -- a probe does not run ($probe)"; exit 1; }
    "$KQVM" --layouts "$PROBE" >>"$WORK/all.txt" || { echo "layouts: FAILED -- kqvm --layouts"; exit 1; }
done
awk '{ print $2 }' "$WORK/names.txt" | sort -u >"$WORK/expected.txt"

# The layouts of the exported types only, each block once, from its header to the next, in the
# order of their names (not the probes': a type added elsewhere moves the probes' boundaries);
# a type whose name has no block is named.
awk -v names="$WORK/names.txt" '
    BEGIN { while ((getline line < names) > 0) { split(line, f, " "); want[f[2]] = f[1] } }
    /^[a-z]/ { split($0, w, " "); name = (w[1] == "actor" ? w[3] : w[2]); keep = (name in want) && !(name in seen); if (keep) seen[name] = 1 }
    keep { printf("%s\t%d\t%s\n", name, NR, $0) }
    END { for (n in want) if (!(n in seen)) print want[n] " (" n ")" > "/dev/stderr" }
' "$WORK/all.txt" 2>"$WORK/missing.txt" | sort -t "$(printf '\t')" -k1,1 -k2,2n | cut -f3- >"$WORK/layouts.txt"

types="$(wc -l <"$WORK/expected.txt" | tr -d ' ')"
if [ -s "$WORK/missing.txt" ]; then
    sort "$WORK/missing.txt" | head -20 | sed 's|^|  layouts: an exported type the probe does not have: |'
    echo "layouts: FAILED -- $(wc -l <"$WORK/missing.txt" | tr -d ' ') of $types exported types missing"
    exit 1
fi
if [ "${UPDATE:-0}" = 1 ]; then
    cp "$WORK/layouts.txt" "$HERE/layouts.txt"
    echo "layouts: rewritten ($types types, $(wc -l <"$HERE/layouts.txt" | tr -d ' ') lines)"
    exit 0
fi
if ! diff -u "$HERE/layouts.txt" "$WORK/layouts.txt" >"$WORK/diff.txt"; then
    head -40 "$WORK/diff.txt" | sed 's|^|  |'
    echo "layouts: FAILED -- the layouts differ from tests/frozen/layouts.txt (UPDATE=1 rewrites it before the release candidate)"
    exit 1
fi
echo "layouts: $types types, the same layouts"
