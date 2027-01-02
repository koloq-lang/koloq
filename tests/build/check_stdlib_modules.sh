#!/usr/bin/env bash
# Copyright (c) 2026 Koloq contributors
# SPDX-License-Identifier: MIT OR Apache-2.0
#########################################################################################
# build/stdlib_modules.sh on made-up source trees
# -----------------------------------------------
#
#   tests/build/check_stdlib_modules.sh [<stdlib_modules.sh>]   (default: build/'s)
#
# Above all, sources that find hands to grep in several runs, most of them with no line that
# matches: enough long paths to pass the length of one command line on every system (the
# largest is macOS's, 1 MB). And the errors that must stay errors: a directory that is not
# there, one that cannot be read, a grep that fails. Status 1 when a case differs.
#########################################################################################
set -uo pipefail

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
SCRIPT="${1:-$REPO/build/stdlib_modules.sh}"
WORK="$(mktemp -d "${TMPDIR:-/tmp}/kqstdmod.XXXXXX")"
trap 'chmod -R u+rwx "${WORK:?}" 2>/dev/null; rm -rf "${WORK:?}"' EXIT

FAILS=0
CASES=0
# expect <case> <status: ok|error> <output, one line> <command...>
expect() {
    local name="$1" want="$2" output="$3" got status=ok
    shift 3
    got="$("$@" 2>"$WORK/err")" || status=error
    got="$(printf '%s' "$got" | tr '\n' ' ')"
    CASES=$((CASES + 1))
    [ "$status" = "$want" ] && { [ "$want" = error ] || [ "$got" = "$output" ]; } && return
    echo "stdlib modules: FAILED: $name: $status '$got', expected $want '$output'"
    sed 's/^/    | /' "$WORK/err" | head -5
    FAILS=$((FAILS + 1))
}

# module <name> [<line>]: a module of the made-up standard library.
module() {
    mkdir -p "$WORK/std/$1"
    printf '%s\n' "${2:-}" > "$WORK/std/$1/$1.kq"
}
module root
module stdext
module b
module a '#require(library="b.kqs")'
module unused

# The sources that need modules: one import among 3000 files of 400-byte paths, no #require.
long="$(printf '%0190d' 0)"
many="$WORK/needs/$long"
mkdir -p "$many"
i=0
while [ "$i" -lt 3000 ]; do
    : > "$many/$long$i.kq"
    i=$((i + 1))
done
echo "import a.sub" > "$many/${long}0.kq"
runs="$(cd "$WORK" && find needs -name '*.kq' -exec sh -c 'echo run' sh {} + | grep -c run)"
CASES=$((CASES + 1))
if [ "$runs" -lt 2 ]; then
    echo "stdlib modules: FAILED: find made $runs run of the files: the tree is too small for this system"
    FAILS=$((FAILS + 1))
fi

needs() { KOLOQ_STDLIB_FOR="$1" bash "$SCRIPT" "$WORK/std"; }

# tsort may place a module that needs none of the others anywhere: the set is compared.
every() { bash "$SCRIPT" "$WORK/std" | LC_ALL=C sort; }
expect "every module" ok "a b root stdext unused" every
# find's paths are relative to std, as long on every system.
expect "several runs, most with no match" ok "root stdext b a" needs ../needs
mkdir "$WORK/none"
: > "$WORK/none/none.kq"
expect "no match at all" ok "root stdext" needs ../none
expect "a directory that is not there" error "" needs ../absent

# A grep that fails (status 2) stays an error: a stand-in for it, on the sources' two patterns only.
mkdir "$WORK/bin"
real="$(command -v grep)"
printf '#!/bin/sh\ncase "$1" in -a[hH]*) exit 2 ;; esac\nexec "%s" "$@"\n' "$real" > "$WORK/bin/grep"
chmod +x "$WORK/bin/grep"
failing() { PATH="$WORK/bin:$PATH" "$@"; }
expect "grep fails on a module" error "" failing bash "$SCRIPT" "$WORK/std"
expect "grep fails on the sources" error "" failing needs ../none

# A directory that cannot be read, where the system can make one (not Windows, not as root).
mkdir "$WORK/std/a/closed"
chmod 000 "$WORK/std/a/closed"
if ! ls "$WORK/std/a/closed" >/dev/null 2>&1; then
    expect "a module with an unreadable directory" error "" bash "$SCRIPT" "$WORK/std"
fi

# With a cache, the sources are read once: a module added since is not seen, another
# KOLOQ_STDLIB_FOR has its own graph, and a failure leaves nothing.
chmod 755 "$WORK/std/a/closed" && rmdir "$WORK/std/a/closed"
cache() { KOLOQ_STDLIB_CACHE="$WORK/cache" "$@"; }
expect "grep fails, with a cache" error "" cache failing bash "$SCRIPT" "$WORK/std"
expect "cache, first call" ok "a b root stdext unused" cache every
expect "cache, a subset of its own" ok "root stdext b a" cache needs ../needs
module later
expect "cache, second call" ok "a b root stdext unused" cache every
expect "no cache sees the sources" ok "a b later root stdext unused" every
KOLOQ_STDLIB_CACHE="$WORK/absent/cache"
export KOLOQ_STDLIB_CACHE
expect "a cache that cannot be made" ok "a b later root stdext unused" every
unset KOLOQ_STDLIB_CACHE

echo "stdlib modules: $((CASES - FAILS)) of $CASES cases as expected"
[ "$FAILS" -eq 0 ]
