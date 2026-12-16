#!/usr/bin/env bash
#########################################################################################
# build/devenv.sh without a build: an environment created in a temporary prefix
# holds bin/, lib/, doc/ and its activation files; activated in an empty shell (bash,
# and zsh when there is one) it sets the variables and puts its bin first on PATH, a
# second activation does not stack, and koloq_deactivate gives everything back; an
# installation made before devenv.sh (bin/, lib/, doc/ alone, a .DS_Store aside) is adopted, any other
# directory refused; `build/build.sh stdlib` alone leaves kqtc.kqs in the library
# directory. A few seconds; run by tests/run_checks.sh at every level.
#
# Usage: tests/devenv/check_devenv.sh   Prints `devenv: N checks passed` or what failed; exit 0/1.
#########################################################################################
set -uo pipefail
REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
DEVENV="$REPO/build/devenv.sh"
WORK="$(cd "$(mktemp -d "${TMPDIR:-/tmp}/nxdevenv.XXXXXX")" && pwd -P)"
trap 'rm -rf "$WORK"' EXIT
passed=0
failed=0
check() {  # <what> <command...>
    local what="$1"
    shift
    if "$@" >/dev/null 2>&1; then
        passed=$((passed + 1))
    else
        echo "  FAILED: $what"
        failed=$((failed + 1))
    fi
}

P="$WORK/env"
# The forms the activation files write under Windows: $M C:/... for the programs, $N
# C:\... for PowerShell and cmd.exe. Elsewhere the path itself.
M="$P"
N_LIB="$P/lib"
case "$(uname -s)" in
    MINGW*|MSYS*|CYGWIN*)
        M="$(cygpath -m "$P")"
        N_LIB="$(cygpath -w "$P/lib")"
        ;;
esac
check "setup --prefix --yes" bash "$DEVENV" setup --prefix "$P" --yes
for f in bin lib doc koloq.source koloq.ps1 koloq.cmd koloq_deactivate.cmd devenv.toml; do
    check "setup made $f" test -e "$P/$f"
done
check "koloq.ps1 sets KOLOQ_STD_LIB" grep -qF "KOLOQ_STD_LIB = '$N_LIB'" "$P/koloq.ps1"
check "koloq.cmd sets KOLOQ_STD_LIB" grep -qF "set \"KOLOQ_STD_LIB=$N_LIB\"" "$P/koloq.cmd"

# In an empty shell: activate twice, check, deactivate, compare with before.
probe='
before="$PATH"
. "'"$P"'/koloq.source" >/dev/null
. "'"$P"'/koloq.source" >/dev/null
[ "$KOLOQ_STD_LIB" = "'"$M"'/lib" ] || { echo lib; exit 1; }
[ "$KOLOQ_STD_BIN" = "'"$M"'/bin" ] || { echo bin; exit 1; }
[ "$KOLOQ_DEVENV" = "'"$M"'" ] || { echo devenv; exit 1; }
[ "${PATH%%:*}" = "'"$P"'/bin" ] || { echo first; exit 1; }
[ "$(printf "%s" "$PATH" | tr ":" "\n" | grep -c "'"$P"'/bin")" = 1 ] || { echo stacked; exit 1; }
koloq_deactivate
[ "$PATH" = "$before" ] || { echo path; exit 1; }
[ "$KOLOQ_STD_LIB" = /machine/lib ] || { echo restored; exit 1; }
[ -z "${KOLOQ_DEVENV+x}" ] || { echo unset; exit 1; }
! command -v koloq_deactivate >/dev/null || { echo function; exit 1; }
'
check "activation and deactivation in bash" env -i HOME="$HOME" PATH=/usr/bin:/bin KOLOQ_STD_LIB=/machine/lib bash -c "$probe"
if command -v zsh >/dev/null; then
    check "activation and deactivation in zsh" env -i HOME="$HOME" PATH=/usr/bin:/bin KOLOQ_STD_LIB=/machine/lib zsh -c "$probe"
fi
check "status of an environment not built" bash "$DEVENV" status --prefix "$P"

mkdir -p "$WORK/old/bin" "$WORK/old/lib" "$WORK/old/doc" "$WORK/other"
# the Finder's .DS_Store in it is no content of the directory (it refused /Users/.../devenv/koloq)
touch "$WORK/old/bin/kqvm" "$WORK/old/.DS_Store" "$WORK/other/notes.txt"
check "an installation made before is adopted" bash "$DEVENV" setup --prefix "$WORK/old" --yes
check "its bin/ is kept" test -f "$WORK/old/bin/kqvm"
check "another directory is refused" bash -c "! bash '$DEVENV' setup --prefix '$WORK/other' --yes"
check "clean --all removes it" bash "$DEVENV" clean --all --yes --prefix "$P"
check "nothing left" test ! -e "$P"

# The native kqc is judged by the sum of its sources (build/kqc_choice.sh), not by their
# dates: a copy of its sources and of kqc_choice.sh, an installed kqc of no content with the sum
# recorded beside it. A checkout that gives the files new dates and the same bytes does not age
# it; without the sum, the dates do; a byte changed does; a file of kqtc.lsp does not.
S="$WORK/sum"
mkdir -p "$S/build" "$S/toolchain/tools" "$S/bin/kqx"
cp "$REPO/build/kqc_choice.sh" "$S/build/"
cp -R "$REPO/toolchain/kqtc" "$S/toolchain/"
cp -R "$REPO/toolchain/tools/kqc" "$S/toolchain/tools/"
: >"$S/bin/kqc"
: >"$S/bin/kqx/kqc.kqx"
chosen="source '$S/build/kqc_choice.sh' && KOLOQ_STD_BIN='$S/bin' KOLOQ_KQC=native kqc_choose"
bash -c "source '$S/build/kqc_choice.sh' && kqc_sources_sum" >"$S/bin/kqx/kqc.srcsum"
find "$S/toolchain" -name '*.kq' -exec touch -t 203001010000 {} +
check "sources of new dates, the same bytes: kqc not older" bash -c "$chosen"
mv "$S/bin/kqx/kqc.srcsum" "$S/srcsum"
check "without the sum, the dates: kqc older" bash -c "! ($chosen)"
mv "$S/srcsum" "$S/bin/kqx/kqc.srcsum"
echo "// a change" >>"$S/toolchain/kqtc/lsp/lsp.kq"
check "a file of kqtc.lsp changed: kqc not older" bash -c "$chosen"
echo "// a change" >>"$S/toolchain/tools/kqc/main.kq"
check "a source of kqc changed: kqc older" bash -c "! ($chosen)"

# `build.sh stdlib` alone leaves kqtc.kqs in the library directory, built after the
# standard library: build_stdlib.sh removes every library there, and the gate's frozen
# references import kqtc. build.sh runs with stand-ins for the two scripts it calls.
B="$WORK/stdlib"
mkdir -p "$B/build" "$B/env/bin" "$B/env/lib"
cp "$REPO/build/build.sh" "$REPO/build/env_lock.sh" "$B/build/"
cat >"$B/build/build_stdlib.sh" <<'EOF'
rm -f "$KOLOQ_STD_LIB"/*.kqs
echo stdlib >"$KOLOQ_STD_LIB/stdext.kqs"
EOF
cat >"$B/build/build_kqtc.sh" <<'EOF'
[ -f "$1/stdext.kqs" ] && echo kqtc >"$1/kqtc.kqs"
EOF
chmod +x "$B/build/build_stdlib.sh" "$B/build/build_kqtc.sh"
echo old >"$B/env/lib/kqtc.kqs"
KOLOQ_STD_BIN="$B/env/bin" KOLOQ_STD_LIB="$B/env/lib" bash "$B/build/build.sh" stdlib >/dev/null 2>&1
check "build.sh stdlib alone builds kqtc.kqs again after the stdlib" grep -qx kqtc "$B/env/lib/kqtc.kqs"

echo "devenv: $passed checks passed, $failed failed"
[ "$failed" -eq 0 ]
