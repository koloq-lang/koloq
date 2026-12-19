#!/usr/bin/env bash
# Copyright (c) 2026 Koloq contributors
# SPDX-License-Identifier: MIT OR Apache-2.0
#########################################################################################
# The toolchain: the installed toolchain as one directory and one archive per target.
#
#   build/dist.sh [--runtime] [--no-check] [<out-dir>]   (build.sh dist ...; out-dir: dist)
#
# From the toolchain built in the active development environment (build/build.sh
# all), it assembles <out-dir>/koloq-<version>-<target>/ (koloq-<version>-b<N>.dev-<target>
# between two published builds):
#
#   bin/       kqvm, kqvm-dbg, kqvm-prof, the tools' launchers, koloq-dap, bin/kqx/
#   lib/       the standard library, unicode_names.dat, resources/
#   doc/       the documentation site, koloq-doc-md.zip, skills/
#   LICENSE-MIT, LICENSE-APACHE, THIRD_PARTY_LICENSES, AUTHORS, VERSION
#
# The VM finds the toolchain from its own path (vm/include/kqvm/kit.h): the directory runs
# wherever it is unpacked, with no variable. Then, beside it:
#
#   koloq-<version>-<target>.tar.gz      (.zip under Windows) the archive
#   koloq-<version>-<target>.common.sha256
#       the SHA-256 of every file of the common part -- bin/kqx/, lib/, doc/ -- which is
#       bytecode and data, the same on every target: two targets' lists must be identical
#       (`diff` them); a difference is a defect of the build, not of the platform.
#
#   kqp/<tool>-<version>-debug.kqp      each tool as a package (koloq pack, the toolchain's profile):
#       the program inside is the toolchain's bin/kqx/<tool>.kqx, byte for byte (checked). The
#       bootstrap seed and kqapp take them. --no-kqp skips them.
#
# Before the archive, the toolchain is checked: no file outside the layout above, no path of
# this machine in any file, and the native suite's `kit` stage
# (toolchain/tests/kit/run_kit_checks.sh) run on it as it was assembled. --no-check skips
# the `kit` stage.
#
# --runtime assembles Koloq Runtime instead, for running programs only:
# <out-dir>/koloq-runtime-<version>-<target>/ -- bin/kqvm, bin/kqapp (and bin/kqx/kqapp.kqx),
# lib/root.kqs (the mark the VM finds its toolchain by), lib/unicode_names.dat, lib/resources/,
# the licenses, VERSION (its version, its target and its ABI identity). A program carries its standard library, linked in: the runtime
# holds only the data files unicode, datetime and locale read. Checked by the `kit` stage
# in its runtime mode; no .common.sha256.
#
# --native <dir> takes the native binaries a release distributes instead of the
# environment's: <dir>/kqvm, kqvm-dbg, kqvm-prof and koloq-launcher (every tool's launcher is a
# copy of it), and the DLLs beside them under Windows -- under macOS, those of vm/build/build_release_macos.sh, universal and
# statically linked; the target is then macos-universal.
#
# --from-kit <dir> takes bin/, lib/ and doc/ from a toolchain already assembled instead of the
# development environment -- a release builds the common part once and each target puts
# its own --native binaries around it. The packages (kqp/) are not rebuilt then.
#
# --target <name> names the target when uname cannot tell it.
#
# The target: macos-arm64, macos-x86_64, linux-x86_64, linux-arm64, linux-x86_64-musl,
# linux-arm64-musl, windows-x86_64, windows-arm64 (from uname, and the C library under Linux).
#########################################################################################
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$HERE/.." && pwd)"

OUT=""
CHECK=1
RUNTIME=0
KQP=1
NATIVE=""
FROM_KIT=""
for arg in "$@"; do
    case "$arg" in
        --no-check) CHECK=0 ;;
        --runtime) RUNTIME=1 ;;
        --no-kqp) KQP=0 ;;
        --native) NATIVE_NEXT=1 ;;
        --from-kit) FROM_NEXT=1 ;;
        --target) TARGET_NEXT=1 ;;
        -*) echo "dist: unknown option $arg" >&2; exit 2 ;;
        *) if [ "${NATIVE_NEXT:-0}" = 1 ]; then NATIVE="$arg"; NATIVE_NEXT=0
           elif [ "${FROM_NEXT:-0}" = 1 ]; then FROM_KIT="$arg"; FROM_NEXT=0
           elif [ "${TARGET_NEXT:-0}" = 1 ]; then TARGET_GIVEN="$arg"; TARGET_NEXT=0
           else OUT="$arg"; fi ;;
    esac
done
[ -n "$OUT" ] || OUT=dist
if [ -n "$FROM_KIT" ]; then
    FROM_KIT="$(cd "$FROM_KIT" && pwd)"
    [ -f "$FROM_KIT/lib/root.kqs" ] && [ -d "$FROM_KIT/bin/kqx" ] && [ -d "$FROM_KIT/doc" ] ||
        { echo "dist: --from-kit: $FROM_KIT is not a toolchain (bin/kqx, lib/root.kqs, doc)" >&2; exit 1; }
    [ -n "$NATIVE" ] || { echo "dist: --from-kit needs --native (the target's own binaries)" >&2; exit 1; }
    SRC_BIN="$FROM_KIT/bin"; SRC_LIB="$FROM_KIT/lib"; SRC_DOC="$FROM_KIT/doc"
    KQP=0
else
    for v in KOLOQ_STD_BIN KOLOQ_STD_LIB KOLOQ_STD_DOC; do
        [ -n "${!v:-}" ] && [ -d "${!v}" ] || { echo "dist: $v is not set (an active development environment, built by build/build.sh all)" >&2; exit 1; }
    done
    SRC_BIN="$KOLOQ_STD_BIN"; SRC_LIB="$KOLOQ_STD_LIB"; SRC_DOC="$KOLOQ_STD_DOC"
fi

os="$(uname -s)"
arch="$(uname -m)"
EXE=""
case "$os" in
    Darwin) os=macos ;;
    Linux) os=linux ;;
    MINGW*|MSYS*|CYGWIN*) os=windows; EXE=".exe" ;;
    *) echo "dist: unknown system $os" >&2; exit 1 ;;
esac
case "$arch" in
    arm64|aarch64) arch=arm64 ;;
    x86_64|amd64) arch=x86_64 ;;
    *) echo "dist: unknown architecture $arch" >&2; exit 1 ;;
esac
TARGET="$os-$arch"
# Under musl (Alpine) the binaries are musl's: a target of its own, linux-<arch>-musl.
if [ "$os" = linux ]; then
    case "$(ldd --version 2>&1 || true)" in *musl*) TARGET="$TARGET-musl" ;; esac
fi
# --target names it when uname cannot: Git Bash on Windows ARM64 is an x64 program.
[ -n "${TARGET_GIVEN:-}" ] && TARGET="$TARGET_GIVEN"
if [ -n "$NATIVE" ]; then
    NATIVE="$(cd "$NATIVE" && pwd)"
    for f in kqvm kqvm-dbg kqvm-prof koloq-launcher; do
        [ -x "$NATIVE/$f$EXE" ] || { echo "dist: --native: $NATIVE/$f$EXE is missing" >&2; exit 1; }
    done
    if [ "$os" = macos ] && lipo -archs "$NATIVE/kqvm" 2>/dev/null | grep -q x86_64 && lipo -archs "$NATIVE/kqvm" | grep -q arm64; then
        TARGET=macos-universal
    fi
fi
SHOW="$(bash "$REPO/build/version.sh" show)"
# The name: koloq-<version>-<target> for a published build, koloq-<version>-b<N>.dev-<target>
# for the tree between two -- no `+` (SemVer's build metadata), which a release asset's
# name may not keep.
VERSION="$(sed -n 's/^version = //p' "$REPO/VERSION")"
if [ "$(sed -n 's/^status = //p' "$REPO/VERSION")" != release ]; then
    VERSION="$VERSION-b$(sed -n 's/^build = //p' "$REPO/VERSION").dev"
fi
NAME="koloq-$VERSION-$TARGET"
[ "$RUNTIME" = 1 ] && NAME="koloq-runtime-$VERSION-$TARGET"

# The installed tools must be those of these sources (the check run_checks.sh makes); a toolchain
# given by --from-kit was checked when it was assembled.
if [ -z "$FROM_KIT" ]; then
    (source "$REPO/build/kqc_choice.sh" && KOLOQ_KQC=native kqc_choose) ||
        { echo "dist: the installed tools are older than their sources: build/build.sh all" >&2; exit 1; }
    [ -x "$SRC_BIN/kqvm$EXE" ] && [ -f "$SRC_LIB/root.kqs" ] && [ -f "$SRC_DOC/koloq-doc-md.zip" ] ||
        { echo "dist: the environment is not fully built (kqvm, the standard library, the documentation): build/build.sh all" >&2; exit 1; }
    # Nor older documentation: a guide or a module changed since the last `build.sh doc` would
    # ship a page that differs from another target's. The runtime ships no documentation.
    newer=""
    [ "$RUNTIME" = 1 ] || newer="$(find "$REPO/doc" "$REPO/std" -type f -newer "$SRC_DOC/koloq-doc-md.zip" 2>/dev/null | head -3)"
    [ -z "$newer" ] || { echo "dist: the installed documentation is older than its sources ($(echo "$newer" | head -1 | sed "s#$REPO/##")): build/build.sh doc" >&2; exit 1; }
fi

mkdir -p "$OUT"
OUT="$(cd "$OUT" && pwd)"
KIT="$OUT/$NAME"
rm -rf "$KIT" "$OUT/$NAME.tar.gz" "$OUT/$NAME.zip" "$OUT/$NAME.common.sha256"
[ "$RUNTIME" = 1 ] || rm -rf "$OUT/kqp"
mkdir -p "$KIT"
echo "== dist: $NAME"

if [ "$RUNTIME" = 1 ]; then
    mkdir -p "$KIT/bin/kqx" "$KIT/lib"
    # The VM and kqapp's launcher: the target's own (--native), else the environment's.
    if [ -n "$NATIVE" ]; then
        cp "$NATIVE/kqvm$EXE" "$NATIVE/koloq-launcher$EXE" "$KIT/bin/"
        [ -e "$SRC_BIN/kqapp.launch" ] && cp "$SRC_BIN/kqapp.launch" "$KIT/bin/"
    else
        cp "$SRC_BIN/kqvm$EXE" "$KIT/bin/"
        # Windows: the DLLs beside kqvm.exe (OpenSSL, libffi, sqlite...), without which it
        # does not start where the environment's bin is not on the PATH.
        for dll in "$SRC_BIN"/*.dll; do
            [ -e "$dll" ] && cp "$dll" "$KIT/bin/"
        done
        for f in kqapp kqapp.exe kqapp.launch; do
            [ -e "$SRC_BIN/$f" ] && cp "$SRC_BIN/$f" "$KIT/bin/"
        done
    fi
    cp "$SRC_BIN/kqx/kqapp.kqx" "$KIT/bin/kqx/"
    cp "$SRC_LIB/root.kqs" "$SRC_LIB/unicode_names.dat" "$KIT/lib/"
    cp -R "$SRC_LIB/resources" "$KIT/lib/resources"
else
    cp -R "$SRC_BIN" "$KIT/bin"
    cp -R "$SRC_LIB" "$KIT/lib"
    cp -R "$SRC_DOC" "$KIT/doc"
    # The compiler's own library is built for the tools, not shipped with the standard library.
    rm -f "$KIT/lib/kqtc.kqs"
fi
# The files a desktop leaves in the folders it shows (Finder, Explorer) are not the toolchain's.
find "$KIT" \( -name .DS_Store -o -name Thumbs.db -o -name desktop.ini \) -type f -delete
for f in LICENSE-MIT LICENSE-APACHE THIRD_PARTY_LICENSES AUTHORS; do
    cp "$REPO/$f" "$KIT/$f"
done
# The release's native binaries: the VM, and every launcher (each tool beside its .launch).
# A toolchain given by --from-kit may come from another system (a release builds the common part
# under Linux): its native files go, whatever their name, and the target's take their place.
if [ -n "$NATIVE" ]; then
    for f in kqvm kqvm-dbg kqvm-prof koloq-launcher kqvm-confine; do
        # kqvm-confine: the target's own when its release built one
        [ "$f" = kqvm-confine ] && [ ! -e "$NATIVE/$f$EXE" ] && continue
        had=0
        for old in "$KIT/bin/$f" "$KIT/bin/$f.exe"; do
            [ -e "$old" ] && { rm -f "$old"; had=1; }
        done
        [ "$had" = 1 ] && cp "$NATIVE/$f$EXE" "$KIT/bin/$f$EXE"
    done
    # The same binaries under their Koloq names, when the toolchain has them.
    for pair in kqvm:kqvm kqvm-dbg:kqvm-dbg kqvm-prof:kqvm-prof kqvm-confine:kqvm-confine koloq-launcher:koloq-launcher; do
        f="${pair%%:*}"
        to="${pair##*:}"
        [ -e "$NATIVE/$f$EXE" ] || continue
        had=0
        for old in "$KIT/bin/$to" "$KIT/bin/$to.exe"; do
            [ -e "$old" ] && { rm -f "$old"; had=1; }
        done
        [ "$had" = 1 ] && cp "$NATIVE/$f$EXE" "$KIT/bin/$to$EXE"
    done
    for launch in "$KIT"/bin/*.launch; do
        [ -e "$launch" ] || continue
        rm -f "${launch%.launch}" "${launch%.launch}.exe"
        cp "$NATIVE/koloq-launcher$EXE" "${launch%.launch}$EXE"
    done
    # The runtime runs kqapp only: no launcher of its own beside it.
    [ "$RUNTIME" = 1 ] && rm -f "$KIT/bin/koloq-launcher$EXE"
    rm -f "$KIT"/bin/*.dll
    # The DLLs the binaries come with (Windows: sqlite3.dll, which the db module loads).
    for dll in "$NATIVE"/*.dll; do
        [ -e "$dll" ] && cp "$dll" "$KIT/bin/"
    done
fi
# The ABI identity its kqvm carries (`kqvm --abi`): what kqapp export reads, for a target whose
# VM it cannot run.
printf 'koloq %s\ntarget %s\nabi %s\n' "$SHOW" "$TARGET" "$(bash "$REPO/build/version.sh" abi)" >"$KIT/VERSION"

# Nothing outside the layout.
extra="$(cd "$KIT" && ls -A | grep -v -x -E 'bin|lib|doc|LICENSE-MIT|LICENSE-APACHE|THIRD_PARTY_LICENSES|AUTHORS|VERSION' || true)"
[ -z "$extra" ] || { echo "dist: FAILED: unexpected entries at the toolchain's root: $extra" >&2; exit 1; }
if [ "$RUNTIME" = 1 ]; then
    REQUIRED="kqvm"
else
    REQUIRED="kqvm kqvm-dbg kqvm-prof"
fi
for f in $REQUIRED; do
    [ -x "$KIT/bin/$f$EXE" ] || { echo "dist: FAILED: bin/$f$EXE is missing" >&2; exit 1; }
done
# No path of this machine: a file under the user's home, the checkout or the environment -- the
# path whole, followed by `/`. Not a part of a longer name, nor the path alone: a short home (a
# container's /root) is inside lib/root.kqs, and is the end of an XML tag, </root>.
for p in "$HOME" "$REPO" "$(cd "$SRC_BIN/.." && pwd)"; do
    re="$(printf '%s' "$p" | sed 's/[][\\.*^$+?(){}|]/\\&/g')"
    hits="$(cd "$KIT" && LC_ALL=C grep -r -l -a -E "(^|[^A-Za-z0-9._-])$re/" . 2>/dev/null || true)"
    [ -z "$hits" ] || { echo "dist: FAILED: files that hold the path $p:" >&2; echo "$hits" | head -10 >&2; exit 1; }
done

# The common part's digests, sorted by path: the same list on every target.
[ "$RUNTIME" = 1 ] || (
    cd "$KIT"
    find bin/kqx lib doc -type f | LC_ALL=C sort | while IFS= read -r f; do
        if command -v sha256sum >/dev/null 2>&1; then
            sha256sum "$f"
        else
            shasum -a 256 "$f"
        fi
    done | sed 's/ \*/  /'
) >"$OUT/$NAME.common.sha256"
[ "$RUNTIME" = 1 ] || echo "   common part: $(grep -c "" "$OUT/$NAME.common.sha256") files -> $NAME.common.sha256"

# The tools as packages: the same build as the toolchain's (the debug profile build.sh installs),
# so each .kqp holds the toolchain's program byte for byte.
if [ "$RUNTIME" = 0 ] && [ "$KQP" = 1 ]; then
    mkdir -p "$OUT/kqp"
    for kqx in "$KIT"/bin/kqx/*.kqx; do
        tool="$(basename "$kqx" .kqx)"
        "$KOLOQ_STD_BIN/koloq$EXE" pack -C "$REPO/toolchain" -p "$tool" --profile debug -d "$OUT/kqp" \
            >"$OUT/kqp/$tool.log" 2>&1 || { echo "dist: FAILED: koloq pack $tool:" >&2; tail -5 "$OUT/kqp/$tool.log" >&2; exit 1; }
        kqp="$(ls "$OUT/kqp/$tool"-*.kqp 2>/dev/null | head -1)"
        [ -n "$kqp" ] && tar -xzOf "$kqp" "bin/$tool.kqx" | cmp -s - "$kqx" ||
            { echo "dist: FAILED: $(basename "${kqp:-$tool.kqp}") does not hold the toolchain's bin/kqx/$tool.kqx" >&2; exit 1; }
        rm -f "$OUT/kqp/$tool.log"
    done
    echo "   tools as packages: $(ls "$OUT/kqp"/*.kqp | wc -l | tr -d ' ') .kqp in $OUT/kqp, each the toolchain's program"
fi

if [ "$CHECK" = 1 ]; then
    KIT_RUNTIME="$RUNTIME" KIT_SRC="$KIT" bash "$REPO/toolchain/tests/kit/run_kit_checks.sh" ||
        { echo "dist: FAILED: the kit stage on $KIT" >&2; exit 1; }
fi

if [ "$os" = windows ]; then
    # build/zip_dir.ps1, not Compress-Archive: Windows PowerShell 5.1's names the entries with
    # "\", which unzip refuses (status 1); this one writes "/" and checks it.
    (cd "$OUT" && powershell.exe -NoProfile -ExecutionPolicy Bypass -File "$(cygpath -w "$REPO/build/zip_dir.ps1")" \
        -Dir "$NAME" -Zip "$NAME.zip") ||
        { echo "dist: FAILED: cannot write $NAME.zip" >&2; exit 1; }
    echo "   archive: $OUT/$NAME.zip"
else
    (cd "$OUT" && tar -czf "$NAME.tar.gz" "$NAME")
    echo "   archive: $OUT/$NAME.tar.gz ($(du -h "$OUT/$NAME.tar.gz" | cut -f1))"
fi
