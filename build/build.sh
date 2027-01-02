#!/usr/bin/env bash
# Copyright (c) 2026 Koloq contributors
# SPDX-License-Identifier: MIT OR Apache-2.0
#########################################################################################
# Koloq Top-Level Builder
# ------------------------
#
# Orchestrates the per-implementation build scripts (vm, toolchain)
# to produce a complete, installed Koloq toolchain under KOLOQ_STD_BIN / KOLOQ_STD_LIB /
# KOLOQ_STD_DOC. Each action below just calls the existing, more specific script that
# already knows how to build its own piece -- this script never builds anything itself.
#
# Requires an active development environment (build/devenv.sh), which sets
# KOLOQ_STD_BIN, KOLOQ_STD_LIB and KOLOQ_STD_DOC.
#
# Usage:
#   build/build.sh [action] [api|guide]   (the second word: `doc` only)
#
# Actions:
#   all      (default) kqvm, the seed when the native kqc is missing or older than its
#            sources, then stdlib, then tools, then doc: the documentation is built by
#            the native koloq-doc, one of the tools.
#   kqvm      Build the C99 VM (bin/kqvm) and install it into KOLOQ_STD_BIN.
#              -> vm/build/build.sh
#   seed     Build the native kqc with the published seed (build/seed.txt,
#            build/seed.sh): the standard library, kqtc.kqs, then tools/kqc, kqa
#            and kql, installed in KOLOQ_STD_BIN. The other actions build with the
#            native kqc; a fresh checkout, or a change to the compiler's sources,
#            needs the seed first.
#            Across a new ABI (a new version or a new format revision: build/
#            version.sh set-version, bump-format), the
#            seed's tools do not run on the tree's VM: the seed stage then runs in two
#            stages on the VM of the seed's build, built from its tag and cached, and `all`
#            takes that path too when the installed VM is of another ABI.
#              -> build/build_stdlib.sh, build/build_tools.sh
#   stdlib   Build every standard-library module into KOLOQ_STD_LIB, then kqtc.kqs again
#            against it (the stdlib's build removes it; `all` leaves it to tools).
#              -> build/build_stdlib.sh, build/build_kqtc.sh
#   doc      Build the documentation into KOLOQ_STD_DOC: the API reference of every
#            module the stdlib step compiles, with the native koloq-doc (the tools must be
#            built), then the portals and guides. `doc api` / `doc guide` build one half.
#              -> build/build_doc.sh
#   tools    Build the native Koloq tools (kqdis, kqa, kql, koloq-dbg, koloq-doc, koloq-cldr, kqc,
#            koloq, kqapp, koloq-lsp, koloq-sweep, koloq-mcp, koloq-prof, koloq-repl, and the kqtc.kqs prerequisite) and install them into
#            KOLOQ_STD_BIN: by koloq (`koloq build -C toolchain`, into toolchain/target:
#            only what changed is rebuilt), directly by kqc when no koloq
#            is installed yet (a fresh checkout's seed). Each tool is a Koloq PROGRAM, so it
#            lands as two pieces: the program in KOLOQ_STD_BIN/kqx/<tool>.kqx, and a
#            generated KOLOQ_STD_BIN/<tool> launcher that runs it on the VM -- so
#            `kqdis file.kqx` works like any other command.
#              -> build/build_tools.sh
#   dist     The toolchain of this target, from what `all` installed: <dir>/koloq-<version>-<target>/,
#            its archive and the digests of its common part (`dist <dir>`, default dist);
#            `dist --runtime <dir>`: Koloq Runtime, for running programs only.
#              -> build/dist.sh
#   clean    Remove everything under KOLOQ_STD_BIN, KOLOQ_STD_LIB and KOLOQ_STD_DOC, plus
#            vm's own local build artifacts (vm/bin).
#########################################################################################

set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$HERE/.." && pwd)"

ACTION="${1:-all}"
DOC_PART="${2:-all}"

# One build at a time, and none while a check runs (build/env_lock.sh): the
# environment it rewrites is shared by the sessions of this machine.
# shellcheck source=env_lock.sh
source "$HERE/env_lock.sh"
kq_build_lock
# The standard library's module graph, computed once for the whole build
# (build/stdlib_modules.sh): in the build's mark, removed with it.
KOLOQ_STDLIB_CACHE="$(kq_lock_root)/build/stdlib-$$"
export KOLOQ_STDLIB_CACHE

do_kqvm() {
    echo "=========================================="
    echo " [kqvm] Building the C99 VM"
    echo "=========================================="
    "$REPO_ROOT/vm/build/build.sh"
}

# ---- The ABI identity ---------------------------------------------------------------------
# A binary carries the ABI identity of the toolchain that linked it -- its version and the
# format revision, <version>+f<format> (build/version.sh abi) -- and kqvm refuses another. A
# new version (version.sh set-version) or a new format revision (version.sh bump-format) is
# therefore a new ABI: the published seed, and the tools installed before, no longer run on
# the tree's VM.
EXE=""
case "$(uname -s)" in MINGW*|MSYS*|CYGWIN*) EXE=".exe" ;; esac
# abi_of <VERSION file's text on stdin>: its identity, as build/version.sh abi writes it
# (whole for an alpha or a beta, reduced from the first release candidate); a VERSION without
# a format line (the builds before the revision) is the version alone, as its VM was.
abi_of() {
    local vf v f
    vf="$(awk -F' = ' '$1 == "version" { v = $2 } $1 == "format" { f = $2 } END { print v "|" f }')"
    v="${vf%%|*}"
    f="${vf#*|}"
    [ -n "$v" ] || return 0
    if [ -n "$f" ]; then bash "$HERE/version.sh" abi-of "$v" "$f"; else echo "$v"; fi
}
tree_abi() { abi_of <"$REPO_ROOT/VERSION"; }
# tree_accepts <identity>: 0 when the tree's VM runs a binary of that identity -- the same one,
# or a reduced one of the same major and format whose version is not newer (the VM's own
# reading, `kqvm --accepts-abi`; a VM without that option accepts only its own identity).
tree_accepts() {
    [ "$1" = "$(tree_abi)" ] && return 0
    local vm="$REPO_ROOT/vm/bin/kqvm$EXE"
    [ -x "$vm" ] || vm="${KOLOQ_STD_BIN:-}/kqvm$EXE"
    [ -x "$vm" ] && "$vm" --accepts-abi "$1" >/dev/null 2>&1
}
installed_abi() {   # the identity of the VM installed in KOLOQ_STD_BIN, "" when there is none
    local v="${KOLOQ_STD_BIN:-}/kqvm$EXE" a
    [ -x "$v" ] || return 0
    # `kqvm --abi`; a VM before the revision has no such option: its version, up to the build.
    if a="$("$v" --abi 2>/dev/null)" && [ -n "$a" ]; then echo "$a"; return 0; fi
    "$v" --version 2>/dev/null | awk '{print $2}' | sed 's/+.*//'
}
seed_tag() { sed -n 's/^tag = //p' "$HERE/seed.txt"; }
seed_abi() {        # the identity of the seed: VERSION at its build's tag
    local tag
    tag="$(seed_tag)"
    if ! git -C "$REPO_ROOT" rev-parse -q --verify "refs/tags/$tag^{commit}" >/dev/null 2>&1; then
        {
            echo "build.sh: the seed's tag '$tag' (build/seed.txt) is not in this repository:"
            echo "  its VERSION gives the seed's ABI identity. Fetch the tags (git fetch --tags);"
            echo "  for a local seed (KOLOQ_SEED_FILE) not published yet, tag the commit it was built"
            echo "  from with '$tag' (build/version.sh cut does) before building."
        } >&2
        exit 1
    fi
    git -C "$REPO_ROOT" show "$tag:VERSION" 2>/dev/null | abi_of
}

# The VM of the seed's build, built once from its tag and kept beside the seed in the
# cache: the seed's tools run on it, and only on it, when the tree has a new ABI.
seed_vm() {
    local tag dir log vm sub=vm
    tag="$(seed_tag)"
    dir="${KOLOQ_SEED_CACHE:-$HOME/.cache/koloq/seed}/$tag/vm"
    if [ -x "$dir/kqvm$EXE" ]; then echo "$dir/kqvm$EXE"; return 0; fi
    rm -rf "$dir" && mkdir -p "$dir/src"
    log="$dir/build.log"
    git -C "$REPO_ROOT" archive "$tag" "$sub" | tar -x -C "$dir/src" ||
        { echo "Error: cannot take $sub at $tag from this repository (git fetch --tags)" >&2; return 1; }
    if [ -n "$EXE" ]; then
        # Windows (untested): the CMake build of that tree, MSVC from the environment.
        # The extracted tree has no vcpkg beside it: hand it this checkout's, the one
        # cmake_windows.sh would find here (it looks beside the tree it builds).
        KOLOQ_VCPKG_ROOT="${KOLOQ_VCPKG_ROOT:-$(cd "$REPO_ROOT/.." && pwd)/vcpkg}" \
            bash "$dir/src/$sub/build/cmake_windows.sh" "$dir/src/$sub" "$dir/build" >"$log" 2>&1 ||
            { echo "Error: the VM of $tag does not build (log: $log)" >&2; return 1; }
        vm="$(find "$dir/build" -name kqvm.exe | head -1)"
    else
        make -C "$dir/src/$sub" -j"$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 4)" bin/kqvm >"$log" 2>&1 ||
            { echo "Error: the VM of $tag does not build (log: $log)" >&2; return 1; }
        vm="$dir/src/$sub/bin/kqvm"
    fi
    [ -x "$vm" ] || { echo "Error: no VM built for $tag (log: $log)" >&2; return 1; }
    cp "$vm" "$dir/kqvm$EXE"
    echo "$dir/kqvm$EXE"
}

# Across a new ABI, in two stages, the seed's VM installed in KOLOQ_STD_BIN meanwhile (the
# tool launchers run the VM beside them): (1) the seed builds the standard library and
# kqc, kqa, kql and koloq from the tree's sources -- binaries of the seed's ABI, which
# write the tree's; (2) those build them again -- binaries of the tree's ABI. The tree's VM
# then goes back, and the rest of the build runs on it as usual. Needed once per version
# change (beta.2, a release candidate, 1.0), until a seed of the new ABI is published.
# What the seed builds of the standard library: the modules kqtc and the tools it builds (kqc,
# kqa, kql, koloq) import, and theirs. The others are left to the kqc it builds, so that they
# may use what the published seed does not know; `build.sh stdlib` builds them all.
seed_needs() {
    local n="$REPO_ROOT/toolchain"
    echo "$n/kqtc $n/tools/kqc $n/tools/kqa $n/tools/kql $n/tools/koloq"
}

do_seed_across_abi() {
    local seed_dir="$1" old_vm installed="${KOLOQ_STD_BIN:?}/kqvm$EXE"
    echo " [seed] The tree's ABI ($(tree_abi)) is not the seed's ($(seed_abi)): two stages on the VM of $(seed_tag)"
    old_vm="$(seed_vm)" || exit 1
    cp "$old_vm" "$installed"
    # Whatever happens next, the tree's VM goes back into the environment it shares with
    # the other sessions: a failed stage must not leave tools that do not run.
    trap '"$REPO_ROOT/vm/build/build.sh" >/dev/null 2>&1 || true' EXIT
    echo " [seed] Stage 1: the seed ($(seed_tag)) builds the tools of the tree"
    KOLOQ_C_VM="$old_vm" KOLOQ_KQC=seed KOLOQ_SEED_DIR="$seed_dir" KOLOQ_STDLIB_FOR="$(seed_needs)" "$HERE/build_stdlib.sh"
    KOLOQ_C_VM="$old_vm" KOLOQ_KQC=seed KOLOQ_SEED_DIR="$seed_dir" KOLOQ_TOOLS_ONLY="kqc kqa kql koloq" \
        "$HERE/build_tools.sh"
    echo " [seed] Stage 2: those build them again, for the ABI $(tree_abi)"
    KOLOQ_KQC=native "$HERE/build_stdlib.sh"
    KOLOQ_KQC=native KOLOQ_TOOLS_ONLY="kqc kqa kql koloq" "$HERE/build_tools.sh"
    trap - EXIT
    do_kqvm   # the tree's VM back in place
}

# The first native kqc: built by the published seed (build/seed.txt, fetched and
# checked by build/seed.sh) on the C VM.
do_seed() {
    local with=seed seed_dir sabi
    seed_dir="$("$HERE/seed.sh" fetch)" || exit 1
    sabi="$(seed_abi)"
    if [ -n "$sabi" ] && ! tree_accepts "$sabi"; then
        do_seed_across_abi "$seed_dir"
        return
    fi
    echo "=========================================="
    echo " [seed] Building the native kqc with the published seed ($(sed -n 's/^tag = //p' "$HERE/seed.txt"))"
    echo "=========================================="
    KOLOQ_KQC=$with KOLOQ_SEED_DIR="$seed_dir" KOLOQ_STDLIB_FOR="$(seed_needs)" "$HERE/build_stdlib.sh"
    # kqa and kql with it: the next stdlib build assembles base and actor with them. And
    # koloq, which builds the tools next: an older one cannot read the metadata the new
    # kqc writes into the stdlib (a record tag added, api_data for L8).
    KOLOQ_KQC=$with KOLOQ_SEED_DIR="$seed_dir" KOLOQ_TOOLS_ONLY="kqc kqa kql koloq" "$HERE/build_tools.sh"
}

# Whether the build scripts can build with the native kqc as it is installed
# (build/kqc_choice.sh): asked for, there, not older than its sources.
native_kqc_ready() {
    [ "${KOLOQ_KQC:-native}" != native ] && return 0
    # shellcheck source=kqc_choice.sh
    source "$HERE/kqc_choice.sh"
    kqc_choose 2>/dev/null
}

do_stdlib() {
    echo "=========================================="
    echo " [stdlib] Building the standard library"
    echo "=========================================="
    "$HERE/build_stdlib.sh"
    # a lib2 directory an older build left beside it is no longer read
    rm -rf "$(dirname "$KOLOQ_STD_LIB")/lib2"
}

# `build.sh stdlib` alone: build_stdlib.sh removes every library of KOLOQ_STD_LIB, kqtc.kqs
# with them, and kqtc.kqs is linked against the standard library's symbols: it is built
# again against the new one, so that the directory holds everything the checks read (the
# gate's frozen references import kqtc). `all` leaves it to its tools step.
do_stdlib_alone() {
    do_stdlib
    "$HERE/build_kqtc.sh" "$KOLOQ_STD_LIB"
}

do_doc() {
    echo "=========================================="
    echo " [doc] Building the documentation (native koloq-doc, guides)"
    echo "=========================================="
    "$HERE/build_doc.sh" "$DOC_PART"
}

do_tools() {
    echo "=========================================="
    echo " [tools] Building native Koloq tools (kqdis, kqa, kql, koloq-dbg, koloq-doc, kqc, kqtc)"
    echo "=========================================="
    "$HERE/build_tools.sh"
}

do_clean() {
    echo "=========================================="
    echo " [clean] Cleaning installed bin/lib/doc + local c99 build artifacts"
    echo "=========================================="

    if [ -z "${KOLOQ_STD_BIN:-}" ] || [ -z "${KOLOQ_STD_LIB:-}" ] || [ -z "${KOLOQ_STD_DOC:-}" ]; then
        echo "Error: KOLOQ_STD_BIN/KOLOQ_STD_LIB/KOLOQ_STD_DOC are not all set (activate the development environment first: build/devenv.sh, doc/BUILDING.md section 2)" >&2
        exit 1
    fi

    echo "==> Cleaning $KOLOQ_STD_BIN"
    if [ -d "$KOLOQ_STD_BIN" ]; then rm -rf "$KOLOQ_STD_BIN"/*; fi
    mkdir -p "$KOLOQ_STD_BIN"

    echo "==> Cleaning $KOLOQ_STD_LIB"
    if [ -d "$KOLOQ_STD_LIB" ]; then rm -rf "$KOLOQ_STD_LIB"/*; fi
    mkdir -p "$KOLOQ_STD_LIB"

    echo "==> Cleaning $KOLOQ_STD_DOC"
    if [ -d "$KOLOQ_STD_DOC" ]; then rm -rf "$KOLOQ_STD_DOC"/*; fi
    mkdir -p "$KOLOQ_STD_DOC"

    echo "==> Cleaning vm local build artifacts (bin/)"
    make -C "$REPO_ROOT/vm" clean

    echo "=========================================="
    echo " Clean complete!"
    echo "=========================================="
}

do_all() {
    # Read before do_kqvm replaces it: an installed VM of another ABI means installed tools of
    # that ABI too, which the tree's VM refuses -- the seed stage builds them again.
    local before
    before="$(installed_abi)"
    do_kqvm
    if { [ -n "$before" ] && ! tree_accepts "$before"; } || ! native_kqc_ready; then
        do_seed
    fi
    do_stdlib
    do_tools
    do_doc
    echo "=========================================="
    echo " All builds complete!"
    echo "   kqvm + tool launchers -> ${KOLOQ_STD_BIN:-<KOLOQ_STD_BIN>}"
    echo "   tool programs        -> ${KOLOQ_STD_BIN:-<KOLOQ_STD_BIN>}/kqx"
    echo "   stdlib               -> ${KOLOQ_STD_LIB:-<KOLOQ_STD_LIB>}"
    echo "   docs                 -> ${KOLOQ_STD_DOC:-<KOLOQ_STD_DOC>}"
    echo "=========================================="
}

case "$ACTION" in
    all)    do_all ;;
    kqvm)   do_kqvm ;;
    seed)   do_seed ;;
    stdlib) do_stdlib_alone ;;
    doc)    do_doc ;;
    tools)  do_tools ;;
    clean)  do_clean ;;
    dist)   shift; "$HERE/dist.sh" "$@" ;;
    *)
        echo "Error: unknown action '$ACTION'" >&2
        echo "Usage: $0 [all|kqvm|seed|stdlib|doc [api|guide]|tools|dist [--runtime] [dir]|clean]" >&2
        exit 1
        ;;
esac
