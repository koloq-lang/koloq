#!/usr/bin/env bash
#########################################################################################
# tests/pkg against the native koloq of the tree: builds kqtc.kqs and tools/koloq into a
# work directory, writes a launcher
# (the C VM, the libraries, the .kqx) and runs `koloq-sweep --suite tests/pkg` with it as
# KOLOQ_NATIVE (the tests are Koloq programs).
#
# Usage: toolchain/tests/pkg/run_native_cli.sh [koloq-sweep arguments...]
#        KOLOQ_TEST_WORKERS=<n> cases side by side (default 4: two modes run at once).
#        KEEP_WORK=1 keeps the work directory (its launcher: <work>/koloq-native).
#########################################################################################
set -uo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$HERE/../../.." && pwd)"
cd "$REPO" || exit 1
. toolchain/tests/lib/common.sh
WORK="$(mktemp -d "${TMPDIR:-/tmp}/koloq-native.XXXXXX")"
[ "${KEEP_WORK:-0}" = 1 ] && echo "work dir: $WORK" || trap 'rm -rf "$WORK"' EXIT
kq_prepare_lib "$WORK/lib" >"$WORK/prep.log" 2>&1 || { echo "cannot build kqtc.kqs:"; tail -20 "$WORK/prep.log"; exit 1; }
kqx="$(kq_build_program toolchain/tools/koloq "$WORK/lib" "$WORK" 2>"$WORK/build.log")" || { echo "cannot build koloq:"; grep -A10 "Compilation failure" "$WORK/build.log"; exit 1; }
# kqapp, which installs and runs applications (doc/tools/spec/kqapp): the tests of
# run, install, upgrade and verify start it as KOLOQ_APP_NATIVE.
app_kqx="$(kq_build_program toolchain/tools/kqapp "$WORK/lib" "$WORK" 2>"$WORK/build-kqapp.log")" || { echo "cannot build kqapp:"; grep -A10 "Compilation failure" "$WORK/build-kqapp.log"; exit 1; }
case "$(uname -s)" in
    MINGW*|MSYS*|CYGWIN*)
        # The tests start it as a process, which runs only a `.exe` there: the tools'
        # launcher (koloq-launcher.exe), as build_tools.sh installs them, with
        # the C VM found on PATH (the tree's, put first below).
        mkdir -p "$WORK/kqx"
        cp "$kqx" "$WORK/kqx/koloq.kqx"
        cp "$KOLOQ_STD_BIN/koloq-launcher.exe" "$WORK/koloq-native.exe"
        printf 'vm=kqvm\nheap=1G\nvm_args=-l "%s" -l "%s"\nkqx=kqx\\koloq.kqx\n' \
            "$(kq_native_path "$WORK/lib")" "$(kq_native_path "$KOLOQ_STD_LIB")" >"$WORK/koloq-native.launch"
        cp "$app_kqx" "$WORK/kqx/kqapp.kqx"
        cp "$KOLOQ_STD_BIN/koloq-launcher.exe" "$WORK/kqapp-native.exe"
        printf 'vm=kqvm\nheap=1G\nvm_args=-l "%s" -l "%s"\nkqx=kqx\\kqapp.kqx\n' \
            "$(kq_native_path "$WORK/lib")" "$(kq_native_path "$KOLOQ_STD_LIB")" >"$WORK/kqapp-native.launch"
        ;;
    *)
        cat >"$WORK/koloq-native" <<LAUNCHER
#!/usr/bin/env bash
exec "${KOLOQ_C_VM:-$REPO/vm/bin/kqvm}" --heap-size 1G -l "$WORK/lib" -l "$KOLOQ_STD_LIB" "$kqx" "\$@"
LAUNCHER
        chmod +x "$WORK/koloq-native"
        cat >"$WORK/kqapp-native" <<LAUNCHER
#!/usr/bin/env bash
exec "${KOLOQ_C_VM:-$REPO/vm/bin/kqvm}" --heap-size 1G -l "$WORK/lib" -l "$KOLOQ_STD_LIB" "$app_kqx" "\$@"
LAUNCHER
        chmod +x "$WORK/kqapp-native"
        ;;
esac
# The native koloq with the native toolchain: in the subprocess mode it runs the kqc
# on PATH, the installed one first -- the one build.sh last installed (the harness builds
# its own kqc from the tree).
[ -x "${KOLOQ_STD_BIN:-}/kqc" ] && PATH="$KOLOQ_STD_BIN:$PATH"
# Under Windows the launchers find their VM on PATH: the tree's comes first, as the POSIX
# launchers above run it, and not the installed one before it -- that one finds its
# toolchain's files by itself, which a test of a koloq outside a toolchain must not see.
case "$(uname -s)" in
    MINGW*|MSYS*|CYGWIN*)
        PATH="$(cygpath -u "$(dirname "${KOLOQ_C_VM:-$REPO/vm/bin/kqvm}")"):$PATH" ;;
esac
KOLOQ_NATIVE="$(kq_native_path "$WORK/koloq-native")"
KOLOQ_APP_NATIVE="$(kq_native_path "$WORK/kqapp-native")"
export KOLOQ_NATIVE KOLOQ_APP_NATIVE
# The tests (tests/pkg/programs, each a program checking one area of koloq or kqapp,
# run by koloq-sweep). The last line is what run_tests.sh reads: `<n> passed`, or
# `FAILED` after the cases that failed.
if "$KOLOQ_STD_BIN/koloq-sweep" --suite tests/pkg --build-dir "$WORK/koloq-sweep" -o "$WORK/kqsweep.json" \
        --workers "${KOLOQ_TEST_WORKERS:-4}" "$@" >"$WORK/kqsweep.out" 2>&1; then
    echo "koloq-sweep: $(grep -c '"status": "PASS"' "$WORK/kqsweep.json") passed (tests/pkg/programs)"
else
    sed 's/^/koloq-sweep: /' "$WORK/kqsweep.out"
    echo "koloq-sweep: FAILED"
    exit 1
fi
