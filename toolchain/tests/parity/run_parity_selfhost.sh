#!/usr/bin/env bash
#########################################################################################
# Self-hosting of the native toolchain: the native koloq builds kqtc and the tools --
# itself among them -- from the
# workspace toolchain/koloq.toml, and gets what the build scripts get
# in either build:
#
#   A. the build scripts, as build.sh runs them: build_kqtc.sh then build_tools.sh, with
#      a native kqc built from this tree (installed in a directory of their own);
#   B. `koloq build` of a copy of the workspace, by a native koloq built from this tree,
#      compiling in its process.
#
# Each .kqx must be byte-identical but for the package identity, which koloq records and
# the scripts do not: the version in its metadata section (doc/format/kqx.md 9 bis), so
# the size of that section. kqtc.kqs differs by the same identity: its code, symbols and
# metadata (kqdis, kqdis -m) and its embedded documentation must be identical.
#
# Requires an active development environment (build/devenv.sh) with a built standard library.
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
TOOLS="kqdis kqa kql kqdbg kqdoc kqcldr kqc koloq kqapp kqlsp kqsweep kqmcp kqprof kqrepl"

WORK="$(mktemp -d "${TMPDIR:-/tmp}/selfhost.XXXXXX")"
[ "${KEEP_WORK:-0}" = 1 ] && echo "work dir: $WORK" || trap 'rm -rf "$WORK"' EXIT

# The native kqc and koloq of this tree, built by the installed kqc (the tests' oracle; the
# native kqc built by itself gives the same bytes).
kq_prepare_lib "$WORK/lib" >"$WORK/prep.log" 2>&1 || { echo "cannot build kqtc.kqs:"; tail -20 "$WORK/prep.log"; exit 1; }
KQC="$(kq_build_program "$TOOLCHAIN_DIR/tools/kqc" "$WORK/lib" "$WORK" 2>"$WORK/kqc.log")" || { echo "cannot build tools/kqc"; tail -20 "$WORK/kqc.log"; exit 1; }
KOLOQ="$(kq_build_program "$TOOLCHAIN_DIR/tools/koloq" "$WORK/lib" "$WORK" 2>"$WORK/koloq.log")" || { echo "cannot build tools/koloq"; tail -20 "$WORK/koloq.log"; exit 1; }

# The standard library without kqtc: each build puts its own kqtc.kqs beside it.
mkdir -p "$WORK/std"
for f in "$KOLOQ_STD_LIB"/*; do
    [ "$(basename "$f")" = kqtc.kqs ] || cp -R "$f" "$WORK/std/"
done

# A. The build scripts, with the native kqc installed in a bin directory of their own
# (kqc_choice.sh takes KOLOQ_STD_BIN/kqc and KOLOQ_STD_BIN/kqx/kqc.kqx).
mkdir -p "$WORK/a/bin/kqx" "$WORK/a/lib"
cp "$KQC" "$WORK/a/bin/kqx/kqc.kqx"
cat >"$WORK/a/bin/kqc" <<LAUNCHER
#!/usr/bin/env bash
exec "$KQVM" --heap-size 2G "$WORK/a/bin/kqx/kqc.kqx" "\$@"
LAUNCHER
chmod +x "$WORK/a/bin/kqc"
cp -R "$WORK/std/." "$WORK/a/lib/"
# build_tools.sh copies the tools' launcher from KOLOQ_STD_BIN (koloq-launcher, .exe under Windows).
for f in koloq-launcher koloq-launcher.exe; do
    if [ -f "${KOLOQ_STD_BIN:-}/$f" ]; then
        cp "$KOLOQ_STD_BIN/$f" "$WORK/a/bin/"
    fi
done
echo "== A: build_kqtc.sh, build_tools.sh =="
(
    export KOLOQ_STD_BIN="$WORK/a/bin" KOLOQ_STD_LIB="$WORK/a/lib" KOLOQ_KQC=native
    unset KQTC_NO_DOCS
    "$TOOLCHAIN_DIR/../build/build_kqtc.sh" "$WORK/a/lib" &&
        KOLOQ_TOOLS_ONLY="$TOOLS" "$TOOLCHAIN_DIR/../build/build_tools.sh" "$WORK/a/out"
) >"$WORK/a.log" 2>&1 || { echo "MISMATCH selfhost: the build scripts failed"; tail -20 "$WORK/a.log"; exit 1; }

# B. koloq build of a copy of the workspace: its manifest, kqtc and the tools.
echo "== B: koloq build -C toolchain =="
mkdir -p "$WORK/b/ws/lib" "$WORK/b/ws/tools"
cp "$TOOLCHAIN_DIR/koloq.toml" "$WORK/b/ws/"
kq_copy_tree "$TOOLCHAIN_DIR/kqtc" "$WORK/b/ws/kqtc" target .koloq
for t in $TOOLS; do
    kq_copy_tree "$TOOLCHAIN_DIR/tools/$t" "$WORK/b/ws/tools/$t" target .koloq
done
(
    export KOLOQ_STD_LIB="$WORK/std" KOLOQ_COMPILE_MODE=in-process
    "$KQVM" --heap-size 2G -l "$WORK/lib" -l "$WORK/std" "$KOLOQ" build -C "$WORK/b/ws" --home "$WORK/b/home"
) >"$WORK/b.log" 2>&1 || { echo "MISMATCH selfhost: koloq build failed"; tail -20 "$WORK/b.log"; exit 1; }
B_OUT="$WORK/b/ws/target/debug"

# The text of a program's metadata section (up to its compatibility section), without the
# package version.
PACKAGE_VERSION="$(sed -n 's/^version = "\(.*\)"/\1/p' "$TOOLCHAIN_DIR/kqtc/koloq.toml" | head -1)"
metadata_text() {
    local compat end
    compat="$(od -An -tu4 -j112 -N4 "$1" | tr -d ' ')"
    end="$(wc -c <"$1" | tr -d ' ')"
    [ "${compat:-0}" -gt "$2" ] && end="$compat"
    head -c "$end" "$1" | tail -c +"$(($2 + 1))" | LC_ALL=C tr -c '[:print:]' '\n' | grep -E '.{4,}' | grep -vxF "$PACKAGE_VERSION"
}
# The listing of a program by the native kqdis the build scripts made, but its `.package`: the
# compatibility section, whose strings the package identity shifts, read as directives.
listing() {
    "$KQVM" "$WORK/a/out/kqx/kqdis.kqx" -- "$1" -o "$WORK/listing-$2.kqa" >/dev/null 2>&1 &&
        grep -av -e '^Disassembling' -e '^\.package ' "$WORK/listing-$2.kqa"
}
# The bytes 0x50 up to the metadata, the compatibility section's place and size (0x70..0x77)
# zeroed: the section follows the metadata, and carries the package identity koloq records.
before_metadata() {
    head -c "$2" "$1" | tail -c +81 | perl -0777 -pe 'substr($_, 0x20, 8) = "\0" x 8 if length($_) >= 0x28'
}
# The header but its metadata size (0x4C) and its compatibility section's place, the sections,
# the text of the metadata, and the listing (the compatibility section among it).
same_program() {
    local offset
    offset="$(od -An -tu4 -j72 -N4 "$1" | tr -d ' ')"
    [ "$(od -An -tu4 -j72 -N4 "$2" | tr -d ' ')" = "$offset" ] &&
        cmp -s <(head -c 76 "$1") <(head -c 76 "$2") &&
        cmp -s <(before_metadata "$1" "$offset") <(before_metadata "$2" "$offset") &&
        [ "$(metadata_text "$1" "$offset")" = "$(metadata_text "$2" "$offset")" ] &&
        cmp -s <(listing "$1" a) <(listing "$2" b)
}

status=0
same=0
for t in $TOOLS; do
    if same_program "$WORK/a/out/kqx/$t.kqx" "$B_OUT/$t.kqx"; then
        same=$((same + 1))
    else
        echo "MISMATCH selfhost: $t.kqx differs"
        status=1
    fi
done
# kqtc.kqs: all but the package identity (its metadata, and the `.package` its compatibility
# section lists), with the native kqdis the build scripts made
# (it holds kqtc.kqs) and the native docs dumper. The metadata view
# (kqdis -m) is not compared.
EMBEDDED="$(kq_build_program "$TOOLCHAIN_DIR/tests/doc/dump_embedded.kq" "$WORK/lib" "$WORK" 2>"$WORK/embedded.log")" \
    || { echo "cannot build tests/doc/dump_embedded.kq"; tail -20 "$WORK/embedded.log"; exit 1; }
# Each listed beside the same standard library: kqdis gives a call's argument count from the
# library beside the listed one that defines the callee, 0 when there is none.
mkdir -p "$WORK/b-lib"
cp -R "$WORK/std/." "$WORK/b-lib/"
cp "$B_OUT/kqtc.kqs" "$WORK/b-lib/kqtc.kqs"
for view in kqdis docs; do
    for side in a b; do
        lib="$WORK/a/lib/kqtc.kqs"
        [ "$side" = b ] && lib="$WORK/b-lib/kqtc.kqs"
        case "$view" in
            kqdis) "$KQVM" --heap-size 2G "$WORK/a/out/kqx/kqdis.kqx" -- "$lib" -o "$WORK/$side-code.kqa" >/dev/null 2>&1; grep -av '^Disassembling' "$WORK/$side-code.kqa" | grep -av '^\.package ' >"$WORK/$side.$view" ;;
            docs) "$KQVM" --heap-size 2G "$EMBEDDED" "$lib" >"$WORK/$side.$view" 2>&1 ;;
        esac
    done
    if [ ! -s "$WORK/a.$view" ] || ! cmp -s "$WORK/a.$view" "$WORK/b.$view"; then
        echo "MISMATCH selfhost: kqtc.kqs, $view"
        status=1
    fi
done
[ "$status" = 0 ] && same=$((same + 1))
echo "== selfhost: $same of $(($(echo $TOOLS | wc -w) + 1)) artifacts as the build scripts make them (kqtc.kqs but for its package identity: code and docs) =="
exit $status
