#!/usr/bin/env bash
# Copyright (c) 2026 Koloq contributors
# SPDX-License-Identifier: MIT OR Apache-2.0
#########################################################################################
# The standard-library modules, in build order
# --------------------------------------------
#
# Prints one module per line, each after every module it needs, so that building
# them in this order finds each dependency's .kqs already built. Shared by
# build_stdlib.sh (which compiles them), build_doc.sh (which documents them) and
# the tests that walk the standard library.
#
# A module is a directory of std holding .kq files, at its top or in
# its sub-directories (a namespace such as `encoding` compiles its sub-modules in
# one .kqs). base and actorlib, assembled from .kqa files, are not modules here:
# build_stdlib.sh builds them first, as the prerequisites of every module.
#
# A module needs:
#   - the modules it imports (`import net.url` -> net), in any of its files;
#   - the libraries it requires (`#require(library="io.kqs")` -> io);
#   - root and stdext, always: they are implicit (a module may use them without
#     importing them -- build_stdlib.sh's IMPLICIT_LIBS).
# The order is tsort's over that graph; a cycle is an error.
#
# The sources are walked once for all the modules, and once per build: build.sh sets
# KOLOQ_STDLIB_CACHE, a directory of the build's own where the graph is kept, so that
# build_stdlib.sh and build_doc.sh read it instead of the sources.
#
# Usage: build/stdlib_modules.sh [--edges] [<source dir>]   (default: std)
#   --edges   the graph instead of the order: one line `<dependency> <module>` per edge, and
#             `<module> <module>` for each module (build_stdlib.sh builds side by side from it)
#
# KOLOQ_STDLIB_FOR="<dir> ...": only the modules the sources of those directories need, with
# the modules those need in turn (build/build.sh seed: the published seed builds only what
# kqtc and its own tools import, so that the other modules may use what the seed does not know).
#########################################################################################

set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
EDGES=0
if [ "${1:-}" = --edges ]; then
    EDGES=1
    shift
fi
SRC_DIR="${1:-${KOLOQ_SRC_DIR:-$HERE/../std}}"
cd "$SRC_DIR"

# grep over the .kq files under the directories given, in as many runs as find makes of them
# (long paths or many files make several). A run where no line matches is no error (grep's
# status 1); a file or a directory that cannot be read is one.
kq_grep() {   # <grep options> <pattern> <dir>...
    local options="$1" pattern="$2"
    shift 2
    find "$@" -name '*.kq' -exec sh -c 'grep "$@"; [ $? -le 1 ]' sh "$options" -e "$pattern" {} +
}

# The first names of what the .kq files under the directories given import or require.
# `|| exit`: set -e does not hold inside $(...), where this is called.
imported() {
    { kq_grep -ahE '^import [a-z_]' "$@" | awk '{print $2}' | cut -d. -f1 || exit
      kq_grep -ahoE '#require\(library="[a-z_]+\.kqs"' "$@" \
          | sed -E 's/.*"([a-z_]+)\.kqs"/\1/' || exit; } | sort -u
}

# The same for every top directory of the current one at once, one line `<directory> <name>`
# each, sorted by directory then name: one walk of the sources, whatever the number of modules.
imports_by_module() {
    { kq_grep -aHE '^import [a-z_]' . \
          | awk '{ i = index($0, ":"); split(substr($0, 1, i - 1), path, "/")
                   split(substr($0, i + 1), word); sub(/\..*/, "", word[2])
                   print path[2], word[2] }' || exit
      kq_grep -aHoE '#require\(library="[a-z_]+\.kqs"' . \
          | sed -E 's|^\./([^/]+)/.*"([a-z_]+)\.kqs"$|\1 \2|' || exit; } | sort -u -k1,1 -k2,2
}

# Prints the edges `dependency module`, and `module module` so that a module without
# dependencies is listed too.
scan() {
    local modules="" dir files imports needed=""
    # The directories holding a .kq file, in the order of `*/`.
    files="$(find . -name '*.kq')" || exit
    files=$'\n'"$files"
    for dir in */; do
        dir="${dir%/}"
        case "$dir" in base|actorlib) continue ;; esac
        case "$files" in
            *$'\n'"./$dir/"*) modules="$modules $dir" ;;
        esac
    done
    imports="$(imports_by_module)" || exit

    # With KOLOQ_STDLIB_FOR, the modules kept: root, stdext and what the directories import,
    # then what those import, until nothing is added.
    if [ -n "${KOLOQ_STDLIB_FOR:-}" ]; then
        # shellcheck disable=SC2086 # a list of directories
        needed="$(imported $KOLOQ_STDLIB_FOR)" || exit
        needed="root stdext ${needed//$'\n'/ }"
    fi

    printf '%s\n' "$imports" | awk -v modules="$modules" -v needed="$needed" '
        NF == 2 { deps[$1] = deps[$1] " " $2 }
        END {
            n = split(modules, module, " ")
            for (i = 1; i <= n; i++) known[module[i]] = 1
            w = split(needed, name, " ")
            for (i = 1; i <= w; i++) wanted[name[i]] = 1
            do {
                added = 0
                for (i = 1; i <= n; i++) {
                    if (!(module[i] in wanted)) continue
                    d = split(deps[module[i]], dep, " ")
                    for (j = 1; j <= d; j++)
                        if ((dep[j] in known) && !(dep[j] in wanted)) { wanted[dep[j]] = 1; added = 1 }
                }
            } while (added)
            if (w)
                for (i = 1; i <= n; i++)
                    if (!(module[i] in wanted)) delete known[module[i]]
            for (i = 1; i <= n; i++) {
                m = module[i]
                if (!(m in known)) continue
                print m, m
                if (m != "root") print "root", m
                if (m != "root" && m != "stdext") print "stdext", m
                d = split(deps[m], dep, " ")
                for (j = 1; j <= d; j++)
                    if (dep[j] != m && (dep[j] in known)) print dep[j], m
            }
        }'
}

# With KOLOQ_STDLIB_CACHE, the graph of a source directory and of a KOLOQ_STDLIB_FOR is kept
# there, and the next calls read it. A cache that cannot be made is done without.
cache=""
if [ -n "${KOLOQ_STDLIB_CACHE:-}" ]; then
    mkdir "$KOLOQ_STDLIB_CACHE" 2>/dev/null || true
    if [ -d "$KOLOQ_STDLIB_CACHE" ]; then
        key="$(printf '%s\n%s' "$(pwd -P)" "${KOLOQ_STDLIB_FOR:-}" | cksum)"
        cache="$KOLOQ_STDLIB_CACHE/graph-${key// /-}"
    fi
fi
read_cache=0
if [ -n "$cache" ] && [ -f "$cache" ]; then
    graph="$(cat "$cache")"
    read_cache=1
else
    graph="$(scan)"
fi

if ! order="$(echo "$graph" | tsort 2>&1)" || echo "$order" | grep -qiE "cycle|loop"; then
    echo "Error: the standard-library modules depend on each other in a cycle:" >&2
    echo "$order" >&2
    exit 1
fi
# Only a graph that has an order, written whole then renamed.
if [ -n "$cache" ] && [ "$read_cache" = 0 ]; then
    echo "$graph" >"$cache.$$"
    mv -f "$cache.$$" "$cache"
fi
if [ "$EDGES" = 1 ]; then
    echo "$graph"
else
    echo "$order"
fi
