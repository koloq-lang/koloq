#!/usr/bin/env bash
#########################################################################################
# Relocation: the same project built from two prefixes gives the same bytes
# (koloq specification 9.2 rule 2).
#
# A workspace (tests/reloc/fixture: a library built as .kqs and .kqd, a library linked
# dynamically, a program, resources) and a git dependency (tests/reloc/relgit, built in
# koloq's store, from a repository of each prefix) are built by the native koloq of this tree, with
# the debug then the release profile, twice: each time from a prefix of its own -- the
# project, koloq's home and the standard library copied there, the second prefix much
# longer than the first. Every .kqo, .kqx, .kqs and .kqd of the two builds must be
# byte-identical, the two lists the same, and no binary may hold the path of its prefix.
#
# The standard library too, except at N0 and N1 (KQ_LEVEL): its
# sources copied under a long prefix and built there by build/build_stdlib.sh, each
# file it makes compared with the one installed in KOLOQ_STD_LIB, and none may hold the
# prefix. A library records the libraries it imports by file name, name and version only
# (format kqo.md, `dependency_data`): nothing of where it was built.
#
# Requires an active development environment with a built standard library.
# Exit code is the aggregate (0 = identical). KEEP_WORK=1 keeps the work directory.
#########################################################################################

set -uo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
TOOLCHAIN_DIR="$(cd "$HERE/../.." && pwd)"
REPO_ROOT="$(cd "$TOOLCHAIN_DIR/.." && pwd)"
cd "$REPO_ROOT" || exit 1
. "$TOOLCHAIN_DIR/tests/lib/common.sh"

KQVM="${KOLOQ_C_VM:-$REPO_ROOT/vm/bin/kqvm}"
[ -x "$KQVM" ] || { echo "error: the C VM is not built: $KQVM (make -C vm)" >&2; exit 1; }

WORK="$(mktemp -d "${TMPDIR:-/tmp}/reloc.XXXXXX")"
# The store repeats the repository's path under the prefix, and Windows stops a path at
# 260 characters: beside the repository, not under the temporary directory.
case "$(uname -s)" in
    MINGW*|MSYS*|CYGWIN*) rm -rf "$WORK"; WORK="$(mktemp -d "$(dirname "$REPO_ROOT")/.rl.XXXXXX")" ;;
esac
[ "${KEEP_WORK:-0}" = 1 ] && echo "work dir: $WORK" || trap 'rm -rf "$WORK"' EXIT

# The native koloq of this tree, as selfhost builds it.
kq_prepare_lib "$WORK/lib" >"$WORK/prep.log" 2>&1 || { echo "cannot build kqtc.kqs:"; tail -20 "$WORK/prep.log"; exit 1; }
KOLOQ="$(kq_build_program "$TOOLCHAIN_DIR/tools/koloq" "$WORK/lib" "$WORK" 2>"$WORK/koloq.log")" || { echo "cannot build tools/koloq"; tail -20 "$WORK/koloq.log"; exit 1; }

PREFIXES=("$WORK/p" "$WORK/a-much-longer-prefix-that-moves-every-offset/of/the/second/build")
FAILED=0

# build <prefix>: the fixture built there with both profiles, then run once.
build() {
    local p="$1" profile
    mkdir -p "$p/std"
    for f in "$KOLOQ_STD_LIB"/*; do
        [ "$(basename "$f")" = kqtc.kqs ] || cp -R "$f" "$p/std/"
    done
    kq_copy_tree "$HERE/fixture" "$p/ws" target .koloq
    # The git dependency, from a repository of the prefix: its URL differs, its bytes not.
    kq_copy_tree "$HERE/relgit" "$p/repos/relgit" target .koloq
    (
        cd "$p/repos/relgit" && git init -q && git add -A &&
            git -c user.name=reloc -c user.email=reloc@example.com commit -qm relgit &&
            git tag v0.1.0
    ) >>"$p.log" 2>&1 || { echo "FAILED reloc: cannot make the git repository in $p"; return 1; }
    printf 'relgit = { git = "file://%s/repos/relgit", tag = "v0.1.0" }\n' "$p" >>"$p/ws/app/koloq.toml"
    for profile in "" --release; do
        (
            export KOLOQ_STD_LIB="$p/std" KOLOQ_COMPILE_MODE=in-process
            "$KQVM" --heap-size 2G -l "$WORK/lib" -l "$p/std" "$KOLOQ" build -C "$p/ws" --home "$p/home" $profile
        ) >>"$p.log" 2>&1 || { echo "FAILED reloc: koloq build $profile in $p"; tail -20 "$p.log"; return 1; }
    done
    # The program runs: the check is about working binaries.
    (
        export KOLOQ_STD_LIB="$p/std" KOLOQ_RESOURCE_PATH="$p/ws/target/release/resources"
        "$KQVM" -l "$p/ws/target/release" -l "$p/std" "$p/ws/target/release/relapp.kqx"
    ) >"$p.out" 2>&1
    [ "$(cat "$p.out")" = "hello, world 18 2" ] || { echo "FAILED reloc: relapp printed:"; cat "$p.out"; return 1; }
}

# binaries <prefix>: the relative paths of its binaries, sorted.
binaries() {
    (cd "$1" && find ws/target home/build -type f \( -name '*.kqo' -o -name '*.kqx' -o -name '*.kqs' -o -name '*.kqd' \) | LC_ALL=C sort)
}

# The standard library rebuilt from a prefix of its own, at N2 and N3.
STD_PREFIX="$WORK/the-standard-library-under-a-long-prefix/moves/every/offset"
case "${KQ_LEVEL:-}" in n0|n1) STDLIB=0 ;; *) STDLIB=1 ;; esac

# build_std: the standard library's sources copied under STD_PREFIX, built there.
build_std() {
    mkdir -p "$STD_PREFIX/src" "$STD_PREFIX/lib"
    kq_copy_tree "$TOOLCHAIN_DIR/../std" "$STD_PREFIX/src" .koloq-cache
    (
        export KOLOQ_SRC_DIR="$STD_PREFIX/src" KOLOQ_STD_LIB="$STD_PREFIX/lib"
        bash "$REPO_ROOT/build/build_stdlib.sh"
    ) >"$STD_PREFIX.log" 2>&1 || { echo "FAILED reloc: the standard library does not build under $STD_PREFIX"; tail -20 "$STD_PREFIX.log"; return 1; }
}

# The builds side by side: they share nothing.
for p in "${PREFIXES[@]}"; do
    echo "== build in $p =="
    mkdir -p "$p"
    build "$p" >"$p.result" 2>&1 &
done
if [ "$STDLIB" = 1 ]; then
    echo "== the standard library built in $STD_PREFIX =="
    mkdir -p "$STD_PREFIX"
    build_std >"$STD_PREFIX.result" 2>&1 &
fi
for job in $(jobs -p); do wait "$job" || FAILED=1; done
for p in "${PREFIXES[@]}"; do cat "$p.result"; done
[ "$STDLIB" = 1 ] && cat "$STD_PREFIX.result"
[ "$FAILED" = 0 ] || exit 1

A="${PREFIXES[0]}" B="${PREFIXES[1]}"
binaries "$A" >"$WORK/a.list"
binaries "$B" >"$WORK/b.list"
if ! diff "$WORK/a.list" "$WORK/b.list" >"$WORK/lists.diff"; then
    echo "MISMATCH reloc: the two builds made different files"
    cat "$WORK/lists.diff"
    FAILED=1
fi
COUNT=0
while IFS= read -r f; do
    COUNT=$((COUNT + 1))
    [ -f "$B/$f" ] || continue
    if ! cmp -s "$A/$f" "$B/$f"; then
        echo "MISMATCH reloc: $f differs between the two prefixes"
        FAILED=1
    fi
    for p in "$A" "$B"; do
        if grep -qaF "$p" "$p/$f"; then
            echo "MISMATCH reloc: $f holds the path of its prefix ($p)"
            FAILED=1
        fi
    done
done <"$WORK/a.list"
# The binaries the builds make: 9 per profile -- 7 in the workspace's target (relapp.kqx
# and its .kqo, relcore.kqs, relcore.kqd and their .kqo, relplug.kqd and its .kqo) and 2
# of relgit in koloq's store (relgit.kqs and its .kqo, under one build key). Any other
# count fails, with the binaries expected and those built: a binary no longer built is not
# compared, one built in a new place is not looked for.
EXPECTED_COUNT=18
echo "== reloc: $COUNT binaries compared (expected $EXPECTED_COUNT) =="
if [ "$COUNT" -ne "$EXPECTED_COUNT" ]; then
    echo "FAILED reloc: $COUNT binaries built, $EXPECTED_COUNT expected"
    echo "  expected, per profile: ws/target/<profile>/{relapp.kqx, relapp/relapp.kqo, relcore.kqs, relcore.kqd, relcore/_relcore.kqo, relplug.kqd, relplug/_relplug.kqo}"
    echo "                         home/build/relgit/<version>/<profile>-<key>/{relgit.kqs, relgit/_relgit.kqo}"
    echo "  built:"
    sed 's/^/    /' "$WORK/a.list"
    FAILED=1
fi

# Every file of the rebuilt standard library is the installed one, and holds no prefix.
if [ "$STDLIB" = 1 ]; then
    STD_COUNT=0
    while IFS= read -r f; do
        STD_COUNT=$((STD_COUNT + 1))
        if [ ! -f "$KOLOQ_STD_LIB/$f" ]; then
            echo "MISMATCH reloc: the standard library built $f, not installed in $KOLOQ_STD_LIB"
            FAILED=1
        elif ! cmp -s "$STD_PREFIX/lib/$f" "$KOLOQ_STD_LIB/$f"; then
            echo "MISMATCH reloc: the standard library's $f differs from the installed one"
            FAILED=1
        fi
        if grep -qaF "$STD_PREFIX" "$STD_PREFIX/lib/$f"; then
            echo "MISMATCH reloc: the standard library's $f holds the path of its prefix"
            FAILED=1
        fi
    done < <(cd "$STD_PREFIX/lib" && find . -type f | sed 's|^\./||' | LC_ALL=C sort)
    echo "== reloc: $STD_COUNT files of the standard library compared with the installed ones =="
    [ "$STD_COUNT" -gt 0 ] || { echo "FAILED reloc: the standard library built nothing"; FAILED=1; }
else
    echo "   (level ${KQ_LEVEL}: the standard library's rebuild runs at N2 and N3)"
fi
exit $FAILED
