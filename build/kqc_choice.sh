# Copyright (c) 2026 Koloq contributors
# SPDX-License-Identifier: MIT OR Apache-2.0
#########################################################################################
# Koloq Lang
# ----------
#
# The compiler the build scripts build with, sourced by build_stdlib.sh,
# build/build_nxtc.sh and build/build_tools.sh: it sets
# KQC_CMD, a command to run as "${KQC_CMD[@]}" <kqc arguments>, and KQA_CMD and
# KQL_CMD, the assembler and the linker that go with it (build_stdlib.sh: base, actor).
#
#   KOLOQ_NXC=native  (default) the native kqc that build_tools.sh installs,
#                     $KOLOQ_STD_BIN/kqc (a launcher of kqx/kqc.kqx on the VM)
#   KOLOQ_NXC=seed    the published seed, KOLOQ_SEED_DIR (build/seed.sh), on the
#                     tree's C VM: build.sh seed builds the first native kqc with it
#
# The native kqc is built by a compiler: on a fresh checkout there is none, and
# `build/build.sh seed` builds the first one with the published seed
# (build/seed.txt, build b1 and later). A
# native kqc older than its own sources (nxc_sources: built from others, by the sum of their
# bytes recorded beside it; by their dates for a toolchain installed before the sum) may not
# compile them: build.sh all builds the seed stage again first, and tests/run_checks.sh stops
# at once with such an nxc.
#########################################################################################

# The toolchain's workspace, from where this file is (bash: the build scripts source it).
KQC_CHOICE_TOOLCHAIN="$(cd "$(dirname "${BASH_SOURCE[0]}")/../toolchain" && pwd)"

# The sources of the native kqc: toolchain/kqtc but kqtc.lsp, kqtc.pkg, kqtc.check,
# kqtc.asm and kqtc.argparse, and toolchain/tools/kqc -- tools/kqc does not import those five,
# nor does what it imports (the assembler serves kqa and kql; kqc writes its objects itself).
# Their paths relative to toolchain, sorted.
nxc_sources() {
    (cd "$KQC_CHOICE_TOOLCHAIN" && find kqtc tools/kqc \( -path kqtc/lsp -o -path kqtc/pkg \
        -o -path kqtc/check -o -path kqtc/asm -o -path kqtc/argparse \) -prune -o -name '*.kq' -print |
        LC_ALL=C sort)
}

# The SHA-256 of those sources, their paths and contents: what the native kqc was built from,
# written beside it (kqx/kqc.srcsum) when it is installed, compared by nxc_choose -- a checkout
# or a new worktree, which change the files' dates and not their bytes, does not age it.
nxc_sources_sum() {
    local sum=(shasum -a 256)
    command -v shasum >/dev/null 2>&1 || sum=(sha256sum)
    nxc_sources | (cd "$KQC_CHOICE_TOOLCHAIN" && tr '\n' '\0' | xargs -0 "${sum[@]}") | "${sum[@]}" | cut -d' ' -f1
}

# nxc_choose: set KQC_CMD; 1 (and a message) when the native kqc is asked for and is
# missing or older than its sources: built from other sources than these, by the sum
# kqx/kqc.srcsum records; without it (a toolchain installed before), by the files' dates.
nxc_choose() {
    local toolchain="$KQC_CHOICE_TOOLCHAIN" want launcher nxe
    want="${KOLOQ_NXC:-native}"
    case "$want" in
        seed)
            # The published seed (build/seed.sh fetch) on the tree's C VM.
            local tool vm
            for tool in kqc kqa kql; do
                if [ ! -f "${KOLOQ_SEED_DIR:-}/$tool.kqx" ]; then
                    echo "Error: KOLOQ_NXC=seed: no $tool.kqx in KOLOQ_SEED_DIR (${KOLOQ_SEED_DIR:-unset})" >&2
                    return 1
                fi
            done
            vm="$toolchain/../vm/bin/kqvm"
            case "$(uname -s)" in MINGW*|MSYS*|CYGWIN*) vm="$toolchain/../vm/build/win/kqvm.exe" ;; esac
            vm=("${KOLOQ_C_VM:-$vm}" --heap-size "${KOLOQ_KQC_HEAP_SIZE:-2G}")
            KQC_CMD=("${vm[@]}" "$KOLOQ_SEED_DIR/kqc.kqx" --)
            KQA_CMD=("${vm[@]}" "$KOLOQ_SEED_DIR/kqa.kqx" --)
            KQL_CMD=("${vm[@]}" "$KOLOQ_SEED_DIR/kql.kqx" --)
            return 0
            ;;
        native) ;;
        *)
            echo "Error: KOLOQ_NXC must be 'native' or 'seed', not '$want'" >&2
            return 1
            ;;
    esac
    launcher="${KOLOQ_STD_BIN:-}/kqc"
    [ -f "$launcher" ] || launcher="$launcher.exe"
    nxe="${KOLOQ_STD_BIN:-}/kqx/kqc.kqx"
    if [ -z "${KOLOQ_STD_BIN:-}" ] || [ ! -f "$launcher" ] || [ ! -f "$nxe" ]; then
        echo "Error: the native kqc is not installed (${KOLOQ_STD_BIN:-KOLOQ_STD_BIN}/kqc):" >&2
        echo "  build it first:  build/build.sh all  (it fetches the published seed)" >&2
        return 1
    fi
    if [ ! -d "$toolchain/kqtc" ] || [ ! -d "$toolchain/tools/kqc" ]; then
        echo "Error: the sources of the native kqc are not under $toolchain" >&2
        return 1
    fi
    # Editing a file nxc_sources leaves out does not age it, and does not rebuild it by the seed.
    local stale=0
    if [ -f "${nxe%.kqx}.srcsum" ]; then
        [ "$(cat "${nxe%.kqx}.srcsum")" = "$(nxc_sources_sum)" ] || stale=1
    elif [ -n "$(find "$toolchain/kqtc" "$toolchain/tools/kqc" \( -path "$toolchain/kqtc/lsp" -o -path "$toolchain/kqtc/pkg" -o -path "$toolchain/kqtc/check" -o -path "$toolchain/kqtc/asm" -o -path "$toolchain/kqtc/argparse" \) -prune -o -name '*.kq' -newer "$nxe" -print -quit)" ]; then
        stale=1
    fi
    if [ "$stale" = 1 ]; then
        echo "Error: the native kqc ($nxe) is older than its sources:" >&2
        echo "  build it again first:  build/build.sh all" >&2
        return 1
    fi
    KQC_CMD=("$launcher")
    # The installed native kqa and kql beside it (build_tools.sh installs them with
    # kqc), else the ones on PATH.
    KQA_CMD=(kqa)
    KQL_CMD=(kql)
    [ -x "${KOLOQ_STD_BIN}/kqa" ] && KQA_CMD=("${KOLOQ_STD_BIN}/kqa")
    [ -x "${KOLOQ_STD_BIN}/kql" ] && KQL_CMD=("${KOLOQ_STD_BIN}/kql")
    return 0
}

# kqc_option_names: the names of the options the build scripts pass, as the compiler, the
# assembler and the linker that nxc_choose set know them, read from their help. A published
# seed from before the renames knows only the earlier ones, and during build.sh all an
# installed kqa or kql may still be one of those while kqc is new. Sets KQC_KQX, KQC_KQS,
# KQC_KQD (the targets), KQC_QUIET, KQC_NO_IMPLICIT, KQA_QUIET and KQL_QUIET. Once the seed
# knows the new names, the build scripts pass them directly and this goes.
kqc_option_names() {
    local help
    help="$("${KQC_CMD[@]}" --help 2>/dev/null)"
    case "$help" in
        *--kqx*) KQC_KQX=--kqx KQC_KQS=--kqs KQC_KQD=--kqd KQC_QUIET=--quiet KQC_NO_IMPLICIT=--no-implicit-libs ;;
        *) KQC_KQX=-kqx KQC_KQS=-kqs KQC_KQD=-kqd KQC_QUIET=--silent KQC_NO_IMPLICIT=--no_implicit_libs ;;
    esac
    help="$("${KQA_CMD[@]}" --help 2>/dev/null)"
    case "$help" in *--quiet*) KQA_QUIET=--quiet ;; *) KQA_QUIET=--silent ;; esac
    help="$("${KQL_CMD[@]}" --help 2>/dev/null)"
    case "$help" in *--quiet*) KQL_QUIET=--quiet ;; *) KQL_QUIET=--silent ;; esac
}
