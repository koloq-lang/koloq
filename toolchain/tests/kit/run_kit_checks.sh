#!/usr/bin/env bash
# Copyright (c) 2026 Koloq contributors
# SPDX-License-Identifier: MIT OR Apache-2.0
#########################################################################################
# The installed toolchain, copied anywhere, runs with no KOLOQ_* variable.
#
# The installed toolchain (bin/, lib/, and the documentation the tools read: doc/skills/
# and doc/koloq-doc-md.zip) is copied into a directory whose name has a space and a
# non-ASCII letter, with this tree's C VM as its bin/kqvm. Every command then runs with
# the KOLOQ_STD_* variables removed: the VM finds its toolchain from its own path and sets
# them (vm/include/kqvm/kit.h). koloq's store goes to the work directory.
#
# Checks: kqvm --version; kqc then kqvm on a program that reads unicode's name data;
# koloq new, build, test and run; a koloq-repl --json entry; koloq-mcp's initialize and
# tools/list; koloq-doc build; koloq skills list; kqc started through a symbolic link (not
# under Windows); a KOLOQ_STD_LIB that is set wins over the toolchain.
#
# Then Koloq Runtime, the toolchain for running programs only (build/dist.sh --runtime,
# assembled here from the same files): kqvm --version; kqvm on a program built beforehand
# that reads unicode's name data; no kqc; kqapp run, then kqapp install of an application
# (.kqp) built beforehand, and its command.
#
# Both, as install/install.sh puts them in use (not under Windows): its commands linked,
# an application installed by kqapp -- with a dynamic library of its own -- reads a character's
# name, a named time zone and a language's dates with no variable; a file of ~/.koloq/bin that
# is not a link of the script's is kept; the help, from a pipe. The toolchain installed from an
# archive with a KOLOQ_HOME of its own writes nothing outside it, its skills not linked but with
# --skills. With GITHUB_TOKEN, --pre gives it to the GitHub API alone, never in an argument
# nor an output. Two builds of a version installed side by side, --use by a build's full name or by
# the version alone, and a directory of an earlier install.sh renamed for its build. install.sh
# --app on a home with no Koloq: the runtime, then the application, whose command runs.
#
# The development environment's bin/ and the suite's own tools are taken off PATH, and
# koloq's store and kqapp's installs go to the work directory.
#
# Requires an active development environment (KOLOQ_STD_BIN, KOLOQ_STD_LIB): it builds the
# program and the application the runtime runs. KIT_SRC=<dir> checks a toolchain already
# assembled (build/dist.sh) instead, as it is: its own VM and its own documentation;
# with KIT_RUNTIME=1, a runtime. Exit code: 0 when every check passed. KEEP_WORK=1 keeps
# the work directory.
#########################################################################################

set -uo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
TOOLCHAIN_DIR="$(cd "$HERE/../.." && pwd)"
REPO_ROOT="$(cd "$TOOLCHAIN_DIR/.." && pwd)"
cd "$REPO_ROOT" || exit 1

EXE=""
WINDOWS=0
case "$(uname -s)" in MINGW*|MSYS*|CYGWIN*) EXE=".exe"; WINDOWS=1 ;; esac
KQVM="${KOLOQ_C_VM:-$REPO_ROOT/vm/bin/kqvm$EXE}"
if [ -n "${KIT_SRC:-}" ]; then
    [ -d "$KIT_SRC/bin" ] && [ -d "$KIT_SRC/lib" ] || { echo "error: KIT_SRC is not a toolchain: $KIT_SRC" >&2; exit 1; }
    SRC="$(cd "$KIT_SRC" && pwd)"
else
    [ -x "$KQVM" ] || { echo "error: the C VM is not built: $KQVM (make -C vm)" >&2; exit 1; }
    [ -n "${KOLOQ_STD_BIN:-}" ] && [ -d "$KOLOQ_STD_BIN" ] || { echo "error: KOLOQ_STD_BIN is not set (an active development environment)" >&2; exit 1; }
    SRC="$(cd "$KOLOQ_STD_BIN/.." && pwd)"
fi
DOC="$SRC/doc"
[ -z "${KIT_SRC:-}" ] && DOC="${KOLOQ_STD_DOC:-$SRC/doc}"

WORK="$(mktemp -d "${TMPDIR:-/tmp}/kit.XXXXXX")"
[ "${KEEP_WORK:-0}" = 1 ] && echo "work dir: $WORK" || trap 'rm -rf "$WORK"' EXIT
mkdir -p "$WORK/home" "$WORK/tmp" "$WORK/empty" "$WORK/run" "$WORK/install"

# Every KOLOQ_* variable removed; PATH the toolchain's bin/ first, without the development
# environment's nor the suite's own tools; koloq's store and kqapp's installs in the work directory.
UNSET=()
for v in $(env | sed -n 's/^\(KOLOQ_[A-Za-z0-9_]*\)=.*/\1/p'); do UNSET+=(-u "$v"); done
CLEAN_PATH="$PATH"
# without_dir <dir>: CLEAN_PATH without <dir>; under Windows also without its /c/x form, the
# one bash gives a C:/x directory in PATH.
without_dir() {
    CLEAN_PATH="$(printf '%s' "$CLEAN_PATH" | tr ':' '\n' | grep -v -x -F "$1" | paste -sd: -)"
}
for d in "${KOLOQ_STD_BIN:-}" "${KQ_SUITE_BIN:-}" "$SRC/bin"; do
    [ -n "$d" ] || continue
    without_dir "$d"
    if [ "$WINDOWS" = 1 ]; then without_dir "$(cygpath -u "$d")"; fi
done
KIT=""
kit_env() {
    env ${UNSET[@]+"${UNSET[@]}"} KOLOQ_HOME="$WORK/home/.koloq" KOLOQ_INSTALL_ROOT="$WORK/install" \
        TMPDIR="$WORK/tmp" PATH="$KIT/bin:$CLEAN_PATH" "$@"
}

PASSED=0
FAILED=0
# check <name> <expected text> <command...>: the command's output (stdout and stderr) holds the text.
# Matched by the shell, not by `printf | grep -q`: grep -q leaves at the first match, and the
# printf still writing the lines after it then dies of SIGPIPE (141) -- with pipefail, a check
# failed whose output held the text (now and then, on a loaded machine).
check() {
    local name="$1" want="$2" out
    shift 2
    out="$(cd "$WORK/run" && kit_env "$@" 2>&1)"
    if case "$out" in *"$want"*) true ;; *) false ;; esac; then
        PASSED=$((PASSED + 1))
    else
        FAILED=$((FAILED + 1))
        echo "FAILED kit: $name: expected '$want' in:"
        printf '%s\n' "$out" | head -15 | sed 's/^/    /'
    fi
}

cat > "$WORK/run/names.kq" <<'NX'
program names
import io
import unicode
/# The name of a character, from unicode's data file. #/
export fn name_of_e_acute() -> string {
    return unicode.name_of(233)
}
fn main() {
    io.println("name: " + unicode.name_of(233))
}
NX
cat > "$WORK/run/mcp.jsonl" <<'JSONL'
{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-11-25","capabilities":{},"clientInfo":{"name":"kit","version":"1"}}}
{"jsonrpc":"2.0","method":"notifications/initialized"}
{"jsonrpc":"2.0","id":2,"method":"tools/list"}
JSONL

full_kit_checks() {
KIT="$WORK/Koloq toolchain é"
mkdir -p "$KIT/doc"
LIB="$SRC/lib"
[ -z "${KIT_SRC:-}" ] && LIB="$KOLOQ_STD_LIB"
cp -R "$SRC/bin" "$KIT/bin" && cp -R "$LIB" "$KIT/lib" || { echo "FAILED kit: cannot copy the toolchain"; FAILED=$((FAILED + 1)); return; }
rm -f "$KIT/lib/kqtc.kqs"
[ -d "$DOC/skills" ] && cp -R "$DOC/skills" "$KIT/doc/skills"
[ -f "$DOC/koloq-doc-md.zip" ] && cp "$DOC/koloq-doc-md.zip" "$KIT/doc/"
# The tree's VM, unless the toolchain is checked as it was assembled.
[ -z "${KIT_SRC:-}" ] && cp "$KQVM" "$KIT/bin/kqvm$EXE"
check "kqvm --version" "kqvm " kqvm --version
check "kqc then kqvm (unicode's name data)" "name: LATIN SMALL LETTER E WITH ACUTE" \
    bash -c 'kqc names.kq --kqx names.kqx -d out >/dev/null && kqvm out/names.kqx'
check "koloq new" "kitdemo" koloq new kitdemo
check "koloq build" "Finished kitdemo" bash -c 'cd kitdemo && koloq build'
check "koloq test" "1 passed, 0 failed" bash -c 'cd kitdemo && koloq test'
check "koloq run" "Hello, world!" bash -c 'cd kitdemo && koloq run'
check "koloq-repl --json" '"value":"42"' bash -c 'printf "%s\n" "{\"id\": 1, \"entry\": \"41 + 1\"}" | koloq-repl --json'
check "koloq-mcp initialize, tools/list" '"id":2' bash -c 'koloq-mcp --no-project < mcp.jsonl'
check "koloq-doc build" "name_of_e_acute" bash -c 'koloq-doc build --format md -d site names.kq >/dev/null && cat site/*.md site/*/*.md 2>/dev/null'
check "koloq skills list" "koloq-" koloq skills list
if [ "$WINDOWS" = 0 ]; then
    mkdir -p "$WORK/links" && ln -s "$KIT/bin/kqc" "$WORK/links/kqc"
    check "kqc through a symbolic link" "Compilation successful" "$WORK/links/kqc" names.kq --kqx linked.kqx -d out
fi
check "a KOLOQ_STD_LIB that is set wins" "root" \
    env KOLOQ_STD_LIB="$WORK/empty" kqc names.kq --kqx empty.kqx -d out
}

# runtime_checks <runtime dir>: a program and an application built by the development
# environment, run by the runtime alone.
runtime_checks() {
KIT="$1"
[ -z "${KOLOQ_STD_BIN:-}" ] && { echo "FAILED kit: the runtime's program and application need an active development environment"; FAILED=$((FAILED + 1)); return; }
(cd "$WORK/run" && export KOLOQ_HOME="$WORK/home/.koloq" && kqc names.kq --kqx rtnames.kqx -d rt &&
    koloq new rtdemo && cd rtdemo && koloq pack --release -d "$WORK/run/rt") >"$WORK/rt-build.log" 2>&1 ||
    { echo "FAILED kit: cannot build the runtime's program and application:"; tail -15 "$WORK/rt-build.log" | sed 's/^/    /'
      FAILED=$((FAILED + 1)); return; }
check "runtime: kqvm --version" "kqvm " kqvm --version
check "runtime: kqvm on a built program (unicode's name data)" "name: LATIN SMALL LETTER E WITH ACUTE" kqvm rt/rtnames.kqx
check "runtime: no kqc" "no kqc" bash -c 'command -v kqc || echo "no kqc"'
check "runtime: kqapp run" "Hello, world!" kqapp run rt/rtdemo-0.1.0.kqp
check "runtime: kqapp install, list" "rtdemo 0.1.0" bash -c 'kqapp install rt/rtdemo-0.1.0.kqp >/dev/null 2>&1; kqapp list'
# Under Windows the command is rtdemo.exe, the launcher kqapp copied, beside its rtdemo.launch.
check "runtime: the installed command" "Hello, world!" "$WORK/install/bin/rtdemo$EXE"
}

# The application of the install.sh checks, built by the development environment.
data_app() {
    [ -f "$WORK/run/rt/rtdata-0.1.0.kqp" ] && return 0
    local app="$WORK/run/rtdata"
    mkdir -p "$app/src" "$WORK/run/rtlib/src"
    printf '[package]\nname = "rtlib"\nversion = "0.1.0"\ntargets = ["kqd"]\n' > "$WORK/run/rtlib/koloq.toml"
    printf 'module rtlib\nimport unicode\nexport fn name(c : int32) -> string {\n    return unicode.name_of(c)\n}\n' > "$WORK/run/rtlib/src/lib.kq"
    printf '[package]\nname = "rtdata"\nversion = "0.1.0"\ntargets = ["kqx"]\n\n[dependencies]\nrtlib = { path = "../rtlib", link = "dynamic" }\n' > "$app/koloq.toml"
    cat > "$app/src/main.kq" <<'NX'
program main
import datetime
import io
import locale
import rtlib
fn main() {
    var zone : datetime.TimeZone = datetime.TimeZone.named("Asia/Tokyo")
    var format : locale.DateTimeFormat = locale.DateTimeFormat(locale.Locale("fr"), locale.DateTimeStyle.LONG, locale.DateTimeStyle.SHORT)
    io.println(rtlib.name(233) + " | " + zone.name() + " | " + format.format_date(datetime.Date(2026, 7, 4)))
}
NX
    (cd "$app" && export KOLOQ_HOME="$WORK/home/.koloq" && koloq pack --release -d "$WORK/run/rt") >"$WORK/rtdata.log" 2>&1
}

# install_sh_checks <label> <toolchain dir>: the toolchain put in use by install.sh in a home of its own.
install_sh_checks() {
    local label="$1" home="$WORK/inst-$1" sh="$REPO_ROOT/install/install.sh"
    local run=(env -u KOLOQ_HOME -u KOLOQ_INSTALL_ROOT HOME="$home" PATH="$home/.koloq/bin:$CLEAN_PATH")
    KIT="$2"
    if ! data_app; then
        echo "FAILED kit: $label: cannot build the application:"; tail -15 "$WORK/rtdata.log" | sed 's/^/    /'
        FAILED=$((FAILED + 1)); return
    fi
    mkdir -p "$home/.koloq/toolchains" "$home/.koloq/bin"
    ln -s "$KIT" "$home/.koloq/toolchains/v1"
    # A file named as one of the toolchain's commands: kept, and the others linked.
    echo "mine" > "$home/.koloq/bin/kqapp"
    check "$label: install.sh keeps a file that is not its link" "bin/kqapp is not a link of this script" "${run[@]}" sh "$sh" --use v1
    check "$label: install.sh kept it, linked the rest" "mine v1" "${run[@]}" sh -c 'test -L "$HOME/.koloq/bin/kqvm" && echo "$(cat "$HOME/.koloq/bin/kqapp") $(cat "$HOME/.koloq/current")"'
    rm "$home/.koloq/bin/kqapp"
    check "$label: install.sh --use" "v1 is the version in use" "${run[@]}" sh "$sh" --use v1
    check "$label: an installed command reads names, a zone, a language" "LATIN SMALL LETTER E WITH ACUTE | Asia/Tokyo | 4 juillet 2026" \
        "${run[@]}" sh -c 'kqapp install rt/rtdata-0.1.0.kqp >/dev/null 2>&1; rtdata'
    check "$label: the command survives install.sh --use" "LATIN SMALL LETTER E WITH ACUTE" \
        "${run[@]}" sh -c 'sh "$1" --use v1 >/dev/null; rtdata' sh "$sh"
    check "$label: install.sh --help from a pipe" "--uninstall <version>" "${run[@]}" sh -c 'cat "$1" | sh -s -- --help' sh "$sh"
}

# install_home_checks <toolchain dir>: the toolchain installed by install.sh from an archive (--from) with a
# KOLOQ_HOME of its own: nothing is written outside it, the skills are not linked, and
# --skills links them anyway.
install_home_checks() {
    local kit="$1" home="$WORK/inst-home" other="$WORK/inst-elsewhere" arc="$WORK/inst-from" sh="$REPO_ROOT/install/install.sh" t
    # The target install.sh finds for this machine (its own rule).
    case "$(uname -s)" in
        Darwin) t=macos-universal ;;
        *) case "$(uname -m)" in aarch64|arm64) t=linux-arm64 ;; *) t=linux-x86_64 ;; esac
           case "$(ldd --version 2>&1)" in *musl*) t="$t-musl" ;; esac ;;
    esac
    local name="koloq-9.9.9-$t"
    rm -rf "$arc" "$home" "$other"
    mkdir -p "$arc/$name" "$home"
    cp -R "$kit/." "$arc/$name/"
    (cd "$arc" && tar -czf "$name.tar.gz" "$name" && rm -rf "${arc:?}/$name" &&
        { sha256sum "$name.tar.gz" 2>/dev/null || shasum -a 256 "$name.tar.gz"; } > SHA256SUMS)
    local run=(env -u KOLOQ_INSTALL_ROOT HOME="$home" KOLOQ_HOME="$other")
    check "kit: install.sh with KOLOQ_HOME links no skill" "the skills for coding agents are not linked" \
        "${run[@]}" sh "$sh" --from "$arc"
    check "kit: install.sh with KOLOQ_HOME writes nothing outside it" "outside KOLOQ_HOME: 0 file(s), installed: 9.9.9" \
        "${run[@]}" sh -c 'echo "outside KOLOQ_HOME: $(find "$HOME" -mindepth 1 | wc -l | tr -d " ") file(s), installed: $(cat "$KOLOQ_HOME/current")"'
    check "kit: install.sh --skills links them anyway" "the skills for coding agents are linked" \
        "${run[@]}" sh "$sh" --from "$arc" --skills
    check "kit: the skills linked into ~/.claude/skills" "koloq-syntax" "${run[@]}" ls "$home/.claude/skills"
}

# install_app_checks <runtime dir>: install.sh --app on a home with no Koloq: the runtime from an
# archive (--from), then its kqapp installs the application, whose command runs from the
# home's bin with no variable; --signer without --app is refused.
install_app_checks() {
    local rt="$1" home="$WORK/inst-app" arc="$WORK/inst-app-from" sh="$REPO_ROOT/install/install.sh" t
    case "$(uname -s)" in
        Darwin) t=macos-universal ;;
        *) case "$(uname -m)" in aarch64|arm64) t=linux-arm64 ;; *) t=linux-x86_64 ;; esac
           case "$(ldd --version 2>&1)" in *musl*) t="$t-musl" ;; esac ;;
    esac
    local name="koloq-runtime-9.9.9-$t"
    rm -rf "$arc" "$home"
    mkdir -p "$arc/$name" "$home"
    cp -R "$rt/." "$arc/$name/"
    (cd "$arc" && tar -czf "$name.tar.gz" "$name" && rm -rf "${arc:?}/$name" &&
        { sha256sum "$name.tar.gz" 2>/dev/null || shasum -a 256 "$name.tar.gz"; } > SHA256SUMS)
    local run=(env -u KOLOQ_HOME -u KOLOQ_INSTALL_ROOT HOME="$home" PATH="$CLEAN_PATH")
    check "kit: install.sh --signer without --app" "--signer and --checksum go with --app" \
        "${run[@]}" sh "$sh" --from "$arc" --signer ed25519:00
    check "kit: install.sh --app installs the runtime, then the application" "rt/rtdemo-0.1.0.kqp installed" \
        "${run[@]}" sh "$sh" --from "$arc" --app rt/rtdemo-0.1.0.kqp
    check "kit: the application's command, from the home's bin" "Hello, world!" "$home/.koloq/bin/rtdemo$EXE"
    check "kit: the runtime's kqapp lists it" "rtdemo 0.1.0" env -u KOLOQ_HOME -u KOLOQ_INSTALL_ROOT HOME="$home" PATH="$home/.koloq/bin:$CLEAN_PATH" kqapp list
}

# install_builds_checks: two builds of a version installed by install.sh (--from) live side by
# side, each in its directory <version>+b<N>; --use takes a build's full name, or the version
# alone when one build of it is installed; a directory an earlier install.sh named by the version
# alone, in use, is renamed for its build, and stays in use. Archives of a toolchain reduced to a
# kqvm that says its build.
install_builds_checks() {
    local dir="$WORK/builds" sh="$REPO_ROOT/install/install.sh" t b
    case "$(uname -s)" in
        Darwin) t=macos-universal ;;
        *) case "$(uname -m)" in aarch64|arm64) t=linux-arm64 ;; *) t=linux-x86_64 ;; esac
           case "$(ldd --version 2>&1)" in *musl*) t="$t-musl" ;; esac ;;
    esac
    rm -rf "$dir"
    # build_kit <version> <build> <dir>: the toolchain koloq-<version>-<target> of that build in <dir>
    build_kit() {
        mkdir -p "$3/koloq-$1-$t/bin"
        printf '#!/bin/sh\necho "kqvm %s+b%s"\n' "$1" "$2" > "$3/koloq-$1-$t/bin/kqvm"
        chmod +x "$3/koloq-$1-$t/bin/kqvm"
        printf 'koloq %s+b%s (build %s)\ntarget %s\n' "$1" "$2" "$2" "$t" > "$3/koloq-$1-$t/VERSION"
    }
    for b in 1 2; do
        build_kit 9.9.9 "$b" "$dir/b$b"
        (cd "$dir/b$b" && tar -czf "koloq-9.9.9-$t.tar.gz" "koloq-9.9.9-$t" && rm -rf "koloq-9.9.9-$t" &&
            { sha256sum "koloq-9.9.9-$t.tar.gz" 2>/dev/null || shasum -a 256 "koloq-9.9.9-$t.tar.gz"; } > SHA256SUMS)
    done
    local run=(env -u KOLOQ_INSTALL_ROOT HOME="$dir/home" KOLOQ_HOME="$dir/home/.koloq" PATH="$dir/home/.koloq/bin:$CLEAN_PATH")
    check "install.sh: two builds of a version side by side" "[   9.9.9+b1 * 9.9.9+b2 ] kqvm 9.9.9+b2" \
        "${run[@]}" sh -c 'sh "$1" --from "$2/b1" >/dev/null && sh "$1" --from "$2/b2" >/dev/null && echo "[ $(sh "$1" --list | tr "\n" " ")] $(kqvm)"' sh "$sh" "$dir"
    check "install.sh --use: the version alone names one build" "9.9.9 has several builds installed: 9.9.9+b1 9.9.9+b2 -- name one" \
        "${run[@]}" sh "$sh" --use 9.9.9
    check "install.sh --use: a build by its full name" "9.9.9+b1 kqvm 9.9.9+b1" \
        "${run[@]}" sh -c 'sh "$1" --use 9.9.9+b1 >/dev/null && echo "$(cat "$KOLOQ_HOME/current") $(kqvm)"' sh "$sh"
    check "install.sh --use: the version alone, one build left" "9.9.9+b2 is the version in use" \
        "${run[@]}" sh -c 'sh "$1" --uninstall 9.9.9+b1 >/dev/null && sh "$1" --use 9.9.9' sh "$sh"
    # The layout of an earlier install.sh: 9.8.0/ (its build 7), in use, its commands linked.
    build_kit 9.8.0 7 "$dir/old"
    mkdir -p "$dir/home2/.koloq/toolchains" "$dir/home2/.koloq/bin"
    mv "$dir/old/koloq-9.8.0-$t" "$dir/home2/.koloq/toolchains/9.8.0"
    ln -s "$dir/home2/.koloq/toolchains/9.8.0/bin/kqvm" "$dir/home2/.koloq/bin/kqvm"
    echo 9.8.0 > "$dir/home2/.koloq/current"
    local run2=(env -u KOLOQ_INSTALL_ROOT HOME="$dir/home2" KOLOQ_HOME="$dir/home2/.koloq" PATH="$dir/home2/.koloq/bin:$CLEAN_PATH")
    check "install.sh: an earlier directory renamed for its build, still in use" "9.8.0 renamed 9.8.0+b7, for its build [* 9.8.0+b7   9.9.9+b2 ] kqvm 9.8.0+b7" \
        "${run2[@]}" sh -c 'o="$(sh "$1" --from "$2/b2" --no-use | grep renamed)"; echo "${o#koloq: } [$(sh "$1" --list | tr "\n" " ")] $(kqvm)"' sh "$sh" "$dir"
}

# install_token_checks: install.sh --pre with GITHUB_TOKEN, on a curl that records its calls
# (on PATH first): the token reaches the API's call alone, through curl's standard input -- in
# no argument, in no other call, in no output.
install_token_checks() {
    local dir="$WORK/token" sh="$REPO_ROOT/install/install.sh"
    rm -rf "$dir"
    mkdir -p "$dir/bin"
    cat > "$dir/bin/curl" <<'CURL'
#!/bin/sh
# A curl that records each call -- its arguments, and the header read on its standard input --
# and answers the API alone.
log="$(dirname "$0")/../calls"
stdin=""
for a in "$@"; do [ "$a" = "@-" ] && stdin="$(cat)"; done
printf 'call: %s | stdin: %s\n' "$*" "$stdin" >> "$log"
case "$*" in
    *api.github.com*) printf '[{"tag_name": "b99"}]\n' ;;
    *) exit 22 ;;
esac
CURL
    chmod +x "$dir/bin/curl"
    local run=(env HOME="$dir/home" KOLOQ_HOME="$dir/home/.koloq" GITHUB_TOKEN=tok-secret-42 PATH="$dir/bin:$CLEAN_PATH")
    check "install.sh --pre with GITHUB_TOKEN: the API's answer read" "the newest release is b99" "${run[@]}" sh "$sh" --pre
    # One run, its calls counted: the API's with the header on its standard input; the token
    # in no argument, in no other call, in no output.
    check "install.sh --pre: the token in the API's call alone, on standard input" "api 1 argv 0 elsewhere 0 output 0" \
        "${run[@]}" sh -c 'rm -f "$1/calls"; o="$(sh "$2" --pre 2>&1)"; c="$1/calls"
            echo "api $(grep "api.github.com" "$c" | grep -c "stdin: Authorization: Bearer tok-secret-42\$") argv $(cut -d"|" -f1 "$c" | grep -c "tok-secret-42") elsewhere $(grep -v "api.github.com" "$c" | grep -c "tok-secret-42") output $(printf "%s\n" "$o" | grep -c "tok-secret-42")"' \
        sh "$dir" "$sh"
}

EXPECTED=0
if [ "${KIT_RUNTIME:-0}" = 1 ]; then
    runtime_checks "$SRC"
    EXPECTED=6
else
    full_kit_checks
    EXPECTED=12
    [ "$WINDOWS" = 1 ] && EXPECTED=11
    if [ -z "${KIT_SRC:-}" ]; then
        # The runtime, from the same files, with the tree's VM.
        if bash "$REPO_ROOT/build/dist.sh" --runtime --no-check "$WORK/dist" >"$WORK/dist.log" 2>&1; then
            RT="$(ls -d "$WORK"/dist/koloq-runtime-*/ | head -1)"
            cp "$KQVM" "$RT/bin/kqvm$EXE"
            runtime_checks "${RT%/}"
            EXPECTED=$((EXPECTED + 6))
            if [ "$WINDOWS" = 0 ]; then
                install_sh_checks "runtime" "${RT%/}"
                install_sh_checks "kit" "$WORK/Koloq toolchain é"
                install_home_checks "$WORK/Koloq toolchain é"
                install_token_checks
                install_builds_checks
                install_app_checks "${RT%/}"
                EXPECTED=$((EXPECTED + 27))
            fi
        else
            echo "FAILED kit: dist.sh --runtime:"; tail -5 "$WORK/dist.log" | sed 's/^/    /'
            FAILED=$((FAILED + 1))
        fi
    fi
fi
echo "kit: $PASSED passed, $FAILED failed      (expected: $EXPECTED passed, 0 failed)"
[ "$FAILED" -eq 0 ] && [ "$PASSED" -eq "$EXPECTED" ]
