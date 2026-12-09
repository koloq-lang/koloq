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

# The first names of what the .kq files under the directories given import or require.
imported() {
    { find "$@" -name '*.kq' -exec grep -ahE '^import [a-z_]' {} + | awk '{print $2}' | cut -d. -f1
      find "$@" -name '*.kq' -exec grep -ahoE '#require\(library="[a-z_]+\.kqs"' {} + \
          | sed -E 's/.*"([a-z_]+)\.kqs"/\1/'; } | sort -u
}

modules=""
for dir in */; do
    dir="${dir%/}"
    case "$dir" in base|actorlib) continue ;; esac
    # -print -quit, not `| grep -q`: under pipefail, grep leaving at the first line makes find
    # die of SIGPIPE when it writes more (a smaller stdio buffer, as musl's, is enough).
    if [ -n "$(find "$dir" -name '*.kq' -print -quit)" ]; then
        modules="$modules $dir"
    fi
done

# The edges `dependency module`, and `module module` so that a module without
# dependencies is listed too.
edges() {
    local module dep
    for module in $modules; do
        echo "$module $module"
        [ "$module" != root ] && echo "root $module"
        [ "$module" != root ] && [ "$module" != stdext ] && echo "stdext $module"
        for dep in $( { find "$module" -name '*.kq' -exec grep -ahE '^import [a-z_]' {} + | awk '{print $2}' | cut -d. -f1
                        find "$module" -name '*.kq' -exec grep -ahoE '#require\(library="[a-z_]+\.kqs"' {} + \
                            | sed -E 's/.*"([a-z_]+)\.kqs"/\1/'; } | sort -u ); do
            [ "$dep" = "$module" ] && continue
            case " $modules " in
                *" $dep "*) echo "$dep $module" ;;
            esac
        done
    done
}

# With KOLOQ_STDLIB_FOR, the modules kept: root, stdext and what the directories import,
# then what those import, until nothing is added.
if [ -n "${KOLOQ_STDLIB_FOR:-}" ]; then
    # shellcheck disable=SC2086 # a list of directories
    wanted=" root stdext $(imported $KOLOQ_STDLIB_FOR | tr '\n' ' ')"
    while :; do
        added=0
        for module in $modules; do
            case "$wanted" in *" $module "*) ;; *) continue ;; esac
            for dep in $(imported "$module"); do
                case " $modules " in *" $dep "*) ;; *) continue ;; esac
                case "$wanted" in *" $dep "*) ;; *) wanted="$wanted $dep "; added=1 ;; esac
            done
        done
        [ "$added" = 0 ] && break
    done
    kept=""
    for module in $modules; do
        case "$wanted" in *" $module "*) kept="$kept $module" ;; esac
    done
    modules="$kept"
fi

graph="$(edges)"
if ! order="$(echo "$graph" | tsort 2>&1)" || echo "$order" | grep -qiE "cycle|loop"; then
    echo "Error: the standard-library modules depend on each other in a cycle:" >&2
    echo "$order" >&2
    exit 1
fi
if [ "$EDGES" = 1 ]; then
    echo "$graph"
else
    echo "$order"
fi
