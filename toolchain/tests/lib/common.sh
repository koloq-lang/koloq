# shellcheck shell=bash
#########################################################################################
# Shared helpers of the native toolchain's test scripts (sourced, not run).
#
# Building kqtc.kqs takes a minute and every script needed it: each built its own.
# The helpers build it -- and the native test programs -- once, into a cache keyed by
# a fingerprint of what they are built from: the kqtc sources, the compiler that builds
# them and the installed standard library. A rebuilt or edited piece changes the
# fingerprint, so a stale build is never reused.
#
#   kq_prepare_lib <dir>        the stdlib libraries and kqtc.kqs, in <dir>
#   kq_build_program <src> <lib dir> <work dir>
#                               the .kqx of a native test program (printed)
#   kq_prepare_tools <lib dir> <bin dir>
#                               the native tools and their launchers (build_tools.sh)
#   kq_reference_dir / kq_reference_ready / kq_reference_done
#                               a directory for what a stage builds once from a corpus
#                               (fixtures), kept while the toolchain and the corpus stand
#   kq_vm_libs <work dir>       the libraries of tests/vm/lang/programs (printed)
#   kq_test_programs            the programs of the tests
#   kq_jobs                     how many processes to run side by side
#   kq_run_jobs <job list> <out dir> <command...>
#                               a command on every job of a list, side by side
#
# A tool is built from its directory (`kqc <dir>/`), like tools/kqdis.
#
# KOLOQ_TEST_CACHE sets the cache directory (default: $TMPDIR/koloq-test-cache);
# KOLOQ_TEST_NO_CACHE=1 disables it.
#########################################################################################

KQ_TESTS_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"   # toolchain/tests
KQ_TOOLCHAIN_DIR="$(cd "$KQ_TESTS_DIR/.." && pwd)"                     # toolchain
KQ_REPO_ROOT="$(cd "$KQ_TOOLCHAIN_DIR/.." && pwd)"
KQ_CACHE="${KOLOQ_TEST_CACHE:-${TMPDIR:-/tmp}/koloq-test-cache}"
# Git's automatic maintenance off for every git the tests run: since Git 2.47 a commit or a
# fetch starts it detached, and it creates and removes its lock in the repository while a
# test may already be removing the fixture's directory, which then fails now and then.
KQ_GIT_N="${GIT_CONFIG_COUNT:-0}"
export "GIT_CONFIG_KEY_$KQ_GIT_N=maintenance.auto" "GIT_CONFIG_VALUE_$KQ_GIT_N=false"
export GIT_CONFIG_COUNT=$((KQ_GIT_N + 1))
# The C VM of the tree first on PATH: the tools' launchers look for kqvm beside them,
# then on PATH, where another `kqvm` may come first. A
# link beside the launchers (`ln -s`) is a copy without `.exe` nor the VM's DLLs under
# Windows.
case "$(uname -s)" in
    MINGW*|MSYS*|CYGWIN*)
        if [ -n "${KOLOQ_C_VM:-}" ]; then
            PATH="$(cygpath -u "$(dirname "$KOLOQ_C_VM")"):$PATH"
            export PATH
        fi ;;
    *)
        PATH="$(dirname "${KOLOQ_C_VM:-$KQ_REPO_ROOT/vm/bin/kqvm}"):$PATH"
        export PATH ;;
esac
# The compiler the tests build kqtc.kqs, the tools and their programs with: the native
# kqc, like the build scripts.
export KOLOQ_KQC="${KOLOQ_KQC:-native}"
# shellcheck source=../../../build/kqc_choice.sh
source "$KQ_REPO_ROOT/build/kqc_choice.sh"
kqc_choose || return 1 2>/dev/null || exit 1
KQ_KQC_CMD=("${KQC_CMD[@]}")

# The fingerprint of what kqtc.kqs is built from -- the kqtc sources, the installed
# standard library and the compiler that builds it --, computed once per process tree.
kq_fingerprint() {
    if [ -z "${KQ_FINGERPRINT:-}" ]; then
        KQ_FINGERPRINT="$(
            {
                find "$KQ_TOOLCHAIN_DIR/kqtc" -name '*.kq' -print0 | sort -z | xargs -0 shasum
                find "$KOLOQ_STD_LIB" -maxdepth 1 -name '*.kqs' ! -name 'kqtc.kqs' -print0 | sort -z | xargs -0 shasum
                echo "$KOLOQ_KQC"
                shasum "$KOLOQ_STD_BIN/kqx/kqc.kqx" "$KOLOQ_STD_BIN/kqx/kqa.kqx" "$KOLOQ_STD_BIN/kqx/kql.kqx" 2>/dev/null
            } | shasum | cut -c1-16
        )"
        export KQ_FINGERPRINT
    fi
    echo "$KQ_FINGERPRINT"
}

# The fingerprint of the toolchain a stage builds its fixtures with: kqtc.kqs's and the
# tools' sources (the suite's own kqa and kql build them).
kq_reference_fingerprint() {
    if [ -z "${KQ_REF_FINGERPRINT:-}" ]; then
        KQ_REF_FINGERPRINT="$(
            {
                kq_fingerprint
                find "$KQ_TOOLCHAIN_DIR/tools" -name '*.kq' -print0 | sort -z | xargs -0 shasum
            } | shasum | cut -c1-16
        )"
        export KQ_REF_FINGERPRINT
    fi
    echo "$KQ_REF_FINGERPRINT"
}

# kq_hash_tree <path>...: a hash of the files under the paths (their names and contents).
kq_hash_tree() {
    find "$@" -type f ! -name '.DS_Store' ! -path '*/__pycache__/*' ! -path '*/.koloq-cache/*' -print0 \
        | sort -z | xargs -0 shasum | shasum | cut -c1-16
}

# What a stage builds once from a corpus is kept from one run to the next:
#
#   dir="$(kq_reference_dir <kind> <key> <fallback dir>)"
#   if ! kq_reference_ready "$dir"; then <build into $dir>; kq_reference_done "$dir"; fi
#
# <kind> names what is built and <key> hashes its sources (kq_hash_tree); the
# directory is the same for a given reference toolchain and sources, so what is
# built there may hold its own absolute paths. A build that did not finish is
# started again from an empty directory. Without the cache, the directory is
# <fallback dir>, built on every run.
kq_reference_dir() {
    if [ "${KOLOQ_TEST_NO_CACHE:-0}" = 1 ]; then
        echo "$3"
    else
        echo "$KQ_CACHE/ref-$1-$(kq_reference_fingerprint)-$2"
    fi
}

kq_reference_ready() {
    if [ -f "$1/.complete" ]; then
        return 0
    fi
    [ -n "$1" ] || return 1
    rm -rf "$1"
    mkdir -p "$1"
    return 1
}

kq_reference_done() {
    : >"$1/.complete"
}

# kq_prepare_lib <dir>: the standard library and a fresh kqtc.kqs in <dir>.
# KQ_KQTC_DOCS=0 (the targeted levels of tests/run_checks.sh): kqtc.kqs without its
# embedded documentation, cached apart.
kq_prepare_lib() {
    local dir="$1" key cached
    mkdir -p "$dir"
    cp "$KOLOQ_STD_LIB"/*.kqs "$dir/" 2>/dev/null || true
    # the data files beside the libraries (unicode_names.dat: unicode.name_of reads it there)
    cp "$KOLOQ_STD_LIB"/*.dat "$dir/" 2>/dev/null || true
    # and the modules' resources (datetime's time zones: Windows has no system database
    # to fall back on, so a library without them knows no zone there)
    if [ -d "$KOLOQ_STD_LIB/resources" ]; then
        rm -rf "$dir/resources" && cp -R "$KOLOQ_STD_LIB/resources" "$dir/resources"
    fi
    if [ "${KQ_KQTC_DOCS:-1}" = 0 ]; then
        export KQTC_NO_DOCS=1
    fi
    if [ "${KOLOQ_TEST_NO_CACHE:-0}" = 1 ]; then
        "$KQ_TOOLCHAIN_DIR/../build/build_kqtc.sh" "$dir"
        return
    fi
    key="$(kq_fingerprint)"
    if [ "${KQ_KQTC_DOCS:-1}" = 0 ]; then
        key="$key-nodocs"
    fi
    cached="$KQ_CACHE/kqtc-$key/kqtc.kqs"
    if [ ! -f "$cached" ]; then
        local tmp="$KQ_CACHE/kqtc-$key.tmp.$$"
        mkdir -p "$tmp"
        cp "$KOLOQ_STD_LIB"/*.kqs "$tmp/" 2>/dev/null || true
        "$KQ_TOOLCHAIN_DIR/../build/build_kqtc.sh" "$tmp" || { rm -rf "$tmp"; return 1; }
        mkdir -p "$KQ_CACHE/kqtc-$key"
        mv "$tmp/kqtc.kqs" "$cached.$$" && mv "$cached.$$" "$cached"
        rm -rf "$tmp"
    fi
    cp "$cached" "$dir/kqtc.kqs"
}

# kq_build_program <src.kq | tool dir> <lib dir> <work dir>: build a native test
# program, or a tool from its directory, against <lib dir> (prepared by
# kq_prepare_lib) and print the path of its .kqx.
kq_build_program() {
    local src="${1%/}" lib="$2" work="$3" name key cached sources
    name="$(basename "$src" .kq)"
    if [ "${KOLOQ_TEST_NO_CACHE:-0}" != 1 ]; then
        if [ -d "$src" ]; then
            sources="$(find "$src" -name '*.kq' -print0 | sort -z | xargs -0 shasum | shasum | cut -c1-16)"
            src="$src/"
        else
            sources="$(shasum "$src" | cut -c1-16)"
        fi
        key="$(kq_fingerprint)-$sources"
        cached="$KQ_CACHE/prog-$key/$name.kqx"
        if [ -f "$cached" ]; then
            echo "$cached"
            return 0
        fi
    fi
    "${KQ_KQC_CMD[@]}" "$src" -f -c "$work/cache/$name" -d "$work/build/$name" -l "$lib" --kqx "$name.kqx" \
        >"$work/$name.build.log" 2>&1 || { cat "$work/$name.build.log" >&2; return 1; }
    local kqx
    kqx="$(find "$work/build/$name" -name "$name.kqx" | head -1)"
    [ -n "$kqx" ] || { echo "no $name.kqx produced" >&2; return 1; }
    if [ "${KOLOQ_TEST_NO_CACHE:-0}" != 1 ]; then
        mkdir -p "$KQ_CACHE/prog-$key"
        cp "$kqx" "$cached.$$" && mv "$cached.$$" "$cached"
        echo "$cached"
    else
        echo "$kqx"
    fi
}

# The libraries and tools every stage that builds "all of them" means: the standard
# library but `actorlib` and `base` (assembly), `kqtc`, and the tools.
kq_corpus_libs() {
    echo "$(ls "$KQ_TOOLCHAIN_DIR/../std" | grep -v -x -e actorlib -e base | tr '\n' ' ')kqtc kqdis kqa kqc kqdbg kql"
}

# kq_lib_src <lib>: the directory its source directory is in.
kq_lib_src() {
    case "$1" in
        kqtc) echo "$KQ_TOOLCHAIN_DIR" ;;
        kqdis|kqa|kqc|kqdbg|kql) echo "$KQ_TOOLCHAIN_DIR/tools" ;;
        *) echo "$KQ_TOOLCHAIN_DIR/../std" ;;
    esac
}

# kq_lib_flags <lib>: the libraries the implicit imports are made of are built without them.
kq_lib_flags() {
    case "$1" in root|stdext) echo "--no-implicit-libs" ;; esac
}

# kq_is_tool <lib>: a tool is a program -- one unit, compiled against the libraries.
kq_is_tool() {
    case "$1" in kqdis|kqa|kqc|koloq-dbg|kql) return 0 ;; esac
    return 1
}

# kq_vm_libs <work dir>: the libraries of tests/vm/lang/programs (its sub-directories),
# built by the kqc on PATH into a directory kept from one run to the next -- in
# several rounds, a library may import another; one that does not build is left
# out. Prints the directory.
kq_vm_libs() {
    local work="$1" dir round lib name
    dir="$(kq_reference_dir vmlibs "$(find "$KQ_REPO_ROOT/tests/vm/lang/programs" -mindepth 2 -name '*.kq' -print0 | sort -z | xargs -0 shasum | shasum | cut -c1-16)" "$work/vmlibs")"
    if ! kq_reference_ready "$dir"; then
        for round in 1 2 3; do
            for lib in "$KQ_REPO_ROOT"/tests/vm/lang/programs/*/; do
                name="$(basename "$lib")"
                [ -f "$dir/$name.kqs" ] && continue
                ls "$lib"*.kq >/dev/null 2>&1 || continue
                (cd "$KQ_REPO_ROOT/tests/vm/lang/programs" && kqc "$name" -f -c "$work/vmlibcache" -d "$dir" -l "$dir" \
                    -l "$KOLOQ_STD_LIB" --kqs "$name.kqs" --clean-objects) >/dev/null 2>&1 || true
            done
        done
        kq_reference_done "$dir"
    fi
    echo "$dir"
}

# kq_test_programs: the programs of the tests -- tests/lang/core, tests/lang/code and
# tests/vm/lang, then those of the module suites -- one path a line.
kq_test_programs() {
    find "$KQ_REPO_ROOT/tests/lang/core/programs" "$KQ_REPO_ROOT/tests/lang/code/programs" \
         "$KQ_REPO_ROOT/tests/vm/lang/programs" -maxdepth 1 -name '*.kq' | sort
    find "$KQ_REPO_ROOT/tests/lang/modules" -path '*/programs/*.kq' | sort
}

# How many processes to run side by side: KOLOQ_TEST_JOBS, else the CPU count.
kq_jobs() {
    if [ -n "${KOLOQ_TEST_JOBS:-}" ]; then
        echo "$KOLOQ_TEST_JOBS"
    else
        sysctl -n hw.ncpu 2>/dev/null || nproc 2>/dev/null || echo 4
    fi
}

# kq_copy_tree <src dir> <dst dir> [<excluded name>...]: the contents of <src dir>
# into <dst dir> (created), without the files or directories of those names --
# `rsync -a --exclude ...` where there is one, tar otherwise (Git for Windows ships
# no rsync).
kq_copy_tree() {
    local src="$1" dst="$2" e
    shift 2
    mkdir -p "$dst"
    if command -v rsync >/dev/null 2>&1; then
        local args=()
        for e in "$@"; do args+=(--exclude "$e"); done
        rsync -a ${args[@]+"${args[@]}"} "$src/" "$dst/"
    else
        local args=()
        for e in "$@"; do args+=("--exclude=$e"); done
        tar -C "$src" ${args[@]+"${args[@]}"} -cf - . | tar -C "$dst" -xf -
    fi
}

# kq_native_path <path>: <path> as a program of the system reads it -- `C:/...`
# under Windows, where Git Bash converts arguments but not a path written inside
# code; unchanged elsewhere.
kq_native_path() {
    case "$(uname -s)" in
        MINGW*|MSYS*|CYGWIN*) cygpath -m "$1" ;;
        *) echo "$1" ;;
    esac
}

# kq_prepare_tools <lib dir> <bin dir>: the native tools as build_tools.sh installs
# them (launchers and kqx/), built against <lib dir> (prepared by kq_prepare_lib).
kq_prepare_tools() {
    local lib="$1" bin="$2" key cached tmp
    mkdir -p "$bin"
    if [ "${KOLOQ_TEST_NO_CACHE:-0}" = 1 ]; then
        KQTC_PREBUILT=1 KOLOQ_STD_LIB="$lib" "$KQ_TOOLCHAIN_DIR/../build/build_tools.sh" "$bin"
        return
    fi
    key="$(kq_fingerprint)-$( { find "$KQ_TOOLCHAIN_DIR/tools" -name '*.kq' -print0 | sort -z | xargs -0 shasum
                                shasum "$KQ_TOOLCHAIN_DIR/../build/build_tools.sh"; } | shasum | cut -c1-16)"
    cached="$KQ_CACHE/tools-$key"
    if [ ! -d "$cached" ]; then
        tmp="$cached.tmp.$$"
        mkdir -p "$tmp"
        KQTC_PREBUILT=1 KOLOQ_STD_LIB="$lib" "$KQ_TOOLCHAIN_DIR/../build/build_tools.sh" "$tmp" || { rm -rf "$tmp"; return 1; }
        mv "$tmp" "$cached" 2>/dev/null || rm -rf "$tmp"
    fi
    cp -R "$cached/." "$bin/"
}

# kq_run_jobs <job list> <out dir> <command...>: run the command on every job of
# the list, kq_jobs of them side by side. A line of the list is `<name>\t<arguments>`;
# the job's standard output goes to <out dir>/<name>.out.
kq_run_jobs() {
    local list="$1" out="$2" n i name args
    shift 2
    n="$(kq_jobs)"
    mkdir -p "$out"
    for ((i = 0; i < n; i++)); do
        (
            awk -v n="$n" -v i="$i" '(NR - 1) % n == i' "$list" | while IFS=$'\t' read -r name args; do
                # shellcheck disable=SC2086
                "$@" $args >"$out/$name.out" 2>/dev/null </dev/null
            done
        ) &
    done
    wait
}
