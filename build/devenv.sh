#!/usr/bin/env bash
# Copyright (c) 2026 Koloq contributors
# SPDX-License-Identifier: MIT OR Apache-2.0
#########################################################################################
# The development environment of Koloq: where a contributor's builds of the VM, the
# native tools, the standard library and the documentation are installed, and the files
# that activate it in a shell.
#
#   <prefix>/bin  lib  doc       what build/build.sh installs (KOLOQ_STD_BIN/LIB/DOC)
#   <prefix>/koloq.source        activation for bash, zsh and Git Bash
#   <prefix>/koloq.ps1           activation for PowerShell
#   <prefix>/koloq.cmd           activation for cmd.exe (koloq_deactivate.cmd undoes it)
#   <prefix>/devenv.toml         the repository it is built from, and from which commit
#
# Activating sets KOLOQ_STD_BIN, KOLOQ_STD_LIB, KOLOQ_STD_DOC, KOLOQ_DEVENV (the prefix)
# and KOLOQ_REPO (the repository), puts <prefix>/bin first on PATH, and over Windows
# KOLOQ_C_VM (the VM the tests run); it overrides what the machine sets, and
# `koloq_deactivate` gives the shell back as it was. For a development machine only: an
# installed Koloq finds its own files.
#
# Usage: build/devenv.sh <command> [--prefix DIR] [--yes]
#   setup [--build]   create the environment: asks where (default: ./koloq, from the
#                     directory it is run in), creates bin/, lib/ and doc/, writes the
#                     activation files; --build then builds everything into it
#   update            rebuild everything into it (build/build.sh all) and write the
#                     activation files again
#   clean [--all]     empty bin/, lib/ and doc/; --all removes the environment itself
#   status            where it is, what it is built from, whether the sources moved on
# The environment is the one --prefix names, else the active one (KOLOQ_DEVENV), else
# the one the developer is asked for. --yes answers every question with its default.
#########################################################################################
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"            # build
REPO="$(cd "$HERE/.." && pwd)"
MARK="devenv.toml"

die() { echo "devenv: $*" >&2; exit 1; }

COMMAND="${1:-}"
[ -n "$COMMAND" ] || die "usage: devenv.sh setup|update|clean|status [--prefix DIR] [--yes] [--build] [--all]"
shift
PREFIX=""
YES=0
BUILD=0
ALL=0
while [ $# -gt 0 ]; do
    case "$1" in
        --prefix) [ $# -ge 2 ] || die "--prefix needs a directory"; PREFIX="$2"; shift 2 ;;
        --prefix=*) PREFIX="${1#--prefix=}"; shift ;;
        --yes|-y) YES=1; shift ;;
        --build) BUILD=1; shift ;;
        --all) ALL=1; shift ;;
        *) die "unknown option: $1" ;;
    esac
done

ON_WINDOWS=0
case "$(uname -s)" in MINGW*|MSYS*|CYGWIN*) ON_WINDOWS=1 ;; esac

# ask <question> <default>: the answer, or the default (--yes, or no terminal).
ask() {
    local answer=""
    if [ "$YES" = 0 ] && [ -t 0 ]; then
        read -r -p "$1 [$2]: " answer
    fi
    echo "${answer:-$2}"
}

# absolute <dir>: the directory as an absolute path, ~ expanded (it need not exist).
absolute() {
    local d="$1"
    case "$d" in "~"|"~/"*) d="$HOME${d#\~}" ;; esac
    # KOLOQ_DEVENV and --prefix come as C:/... on Windows: the shell's own form here.
    if [ "$ON_WINDOWS" = 1 ]; then d="$(cygpath -u "$d")"; fi
    case "$d" in /*) ;; *) d="$PWD/$d" ;; esac
    echo "$d"
}

# The forms a path takes on Windows: mixed (C:/...) for the programs, native (C:\...)
# for PowerShell and cmd.exe. Elsewhere the path itself.
mixed() { if [ "$ON_WINDOWS" = 1 ]; then cygpath -m "$1"; else echo "$1"; fi; }
native() { if [ "$ON_WINDOWS" = 1 ]; then cygpath -w "$1"; else echo "$1"; fi; }

# The environment the command works on (see the header).
find_prefix() {
    if [ -z "$PREFIX" ] && [ -n "${KOLOQ_DEVENV:-}" ]; then
        PREFIX="$KOLOQ_DEVENV"
    fi
    if [ -z "$PREFIX" ]; then
        PREFIX="$(ask "Koloq development environment" "$PWD/koloq")"
    fi
    PREFIX="$(absolute "$PREFIX")"
}

require_environment() {
    [ -f "$PREFIX/$MARK" ] || die "$PREFIX is not a Koloq development environment (no $MARK): run devenv.sh setup"
}

commit_of() { git -C "$REPO" rev-parse --short=12 HEAD 2>/dev/null || echo unknown; }

write_mark() {  # <built-from commit>
    cat >"$PREFIX/$MARK" <<EOF
# The Koloq development environment (build/devenv.sh): do not edit.
repository = "$(mixed "$REPO")"
built_from = "$1"
EOF
}

# The activation files. KOLOQ_C_VM, the VM the tests run, only on Windows: elsewhere
# they default to the tree's vm/bin/kqvm.
write_activation() {
    local bin lib doc vm wbin wlib wdoc wprefix wrepo wvm
    bin="$(mixed "$PREFIX/bin")"; lib="$(mixed "$PREFIX/lib")"; doc="$(mixed "$PREFIX/doc")"
    vm=""
    [ "$ON_WINDOWS" = 1 ] && vm="$(mixed "$REPO/vm/build/win/kqvm.exe")"
    wbin="$(native "$PREFIX/bin")"; wlib="$(native "$PREFIX/lib")"; wdoc="$(native "$PREFIX/doc")"
    wprefix="$(native "$PREFIX")"; wrepo="$(native "$REPO")"; wvm=""
    [ "$ON_WINDOWS" = 1 ] && wvm="$(native "$REPO/vm/build/win/kqvm.exe")"

    cat >"$PREFIX/koloq.source" <<EOF
# Activates the Koloq development environment $(mixed "$PREFIX") in bash, zsh or Git Bash:
#     source $(mixed "$PREFIX")/koloq.source
# koloq_deactivate gives the shell back as it was. Written by build/devenv.sh: do not
# edit, \`devenv.sh update\` writes it again.
if [ -n "\${KOLOQ_DEVENV:-}" ] && command -v koloq_deactivate >/dev/null 2>&1; then
    koloq_deactivate
fi
_koloq_keep() {  # <name>: remember the variable as it is, set or not
    if eval "[ -n \"\\\${\$1+x}\" ]"; then eval "_KOLOQ_OLD_\$1=\"\\\${\$1}\"; _KOLOQ_HAD_\$1=1"; else eval "_KOLOQ_HAD_\$1=0"; fi
}
for _koloq_v in PATH PS1 KOLOQ_STD_BIN KOLOQ_STD_LIB KOLOQ_STD_DOC KOLOQ_DEVENV KOLOQ_REPO KOLOQ_C_VM; do
    _koloq_keep "\$_koloq_v"
done
unset _koloq_v
export KOLOQ_DEVENV="$(mixed "$PREFIX")"
export KOLOQ_REPO="$(mixed "$REPO")"
export KOLOQ_STD_BIN="$bin"
export KOLOQ_STD_LIB="$lib"
export KOLOQ_STD_DOC="$doc"
EOF
    if [ -n "$vm" ]; then
        echo "export KOLOQ_C_VM=\"$vm\"" >>"$PREFIX/koloq.source"
    fi
    cat >>"$PREFIX/koloq.source" <<EOF
export PATH="$PREFIX/bin:\$PATH"
PS1="(koloq-dev) \${PS1:-}"
koloq_deactivate() {
    local _koloq_v
    for _koloq_v in PATH PS1 KOLOQ_STD_BIN KOLOQ_STD_LIB KOLOQ_STD_DOC KOLOQ_DEVENV KOLOQ_REPO KOLOQ_C_VM; do
        if eval "[ \"\\\${_KOLOQ_HAD_\$_koloq_v:-0}\" = 1 ]"; then
            eval "\$_koloq_v=\"\\\${_KOLOQ_OLD_\$_koloq_v}\""
            [ "\$_koloq_v" = PS1 ] || export "\$_koloq_v"
        else
            unset "\$_koloq_v"
        fi
        unset "_KOLOQ_OLD_\$_koloq_v" "_KOLOQ_HAD_\$_koloq_v"
    done
    unset -f koloq_deactivate _koloq_keep
}
echo "koloq dev environment: $(mixed "$PREFIX")"
EOF

    cat >"$PREFIX/koloq.ps1" <<EOF
# Activates the Koloq development environment $wprefix in PowerShell:
#     . $wprefix\\koloq.ps1
# koloq_deactivate gives the session back as it was. Written by build/devenv.sh: do
# not edit, \`devenv.sh update\` writes it again.
if (Get-Command koloq_deactivate -ErrorAction SilentlyContinue) { koloq_deactivate }
\$global:_KoloqOld = @{}
foreach (\$n in 'PATH','KOLOQ_STD_BIN','KOLOQ_STD_LIB','KOLOQ_STD_DOC','KOLOQ_DEVENV','KOLOQ_REPO','KOLOQ_C_VM') {
    \$global:_KoloqOld[\$n] = [Environment]::GetEnvironmentVariable(\$n, 'Process')
}
\$global:_KoloqOldPrompt = \$function:prompt
\$env:KOLOQ_DEVENV = '$wprefix'
\$env:KOLOQ_REPO = '$wrepo'
\$env:KOLOQ_STD_BIN = '$wbin'
\$env:KOLOQ_STD_LIB = '$wlib'
\$env:KOLOQ_STD_DOC = '$wdoc'
EOF
    if [ -n "$wvm" ]; then
        echo "\$env:KOLOQ_C_VM = '$wvm'" >>"$PREFIX/koloq.ps1"
    fi
    cat >>"$PREFIX/koloq.ps1" <<EOF
\$env:PATH = '$wbin' + [IO.Path]::PathSeparator + \$env:PATH
function global:prompt { "(koloq-dev) " + (& \$global:_KoloqOldPrompt) }
function global:koloq_deactivate {
    foreach (\$n in \$global:_KoloqOld.Keys) {
        [Environment]::SetEnvironmentVariable(\$n, \$global:_KoloqOld[\$n], 'Process')
    }
    \$function:prompt = \$global:_KoloqOldPrompt
    Remove-Variable -Scope Global _KoloqOld, _KoloqOldPrompt
    Remove-Item function:koloq_deactivate
}
Write-Host "koloq dev environment: $wprefix"
EOF

    cat >"$PREFIX/koloq.cmd" <<EOF
@echo off
rem Activates the Koloq development environment $wprefix in cmd.exe:
rem     $wprefix\\koloq.cmd
rem $wprefix\\koloq_deactivate.cmd gives the session back as it was. Written by
rem build/devenv.sh: do not edit, "devenv.sh update" writes it again.
if defined KOLOQ_DEVENV if defined _KOLOQ_OLD_SET call "%KOLOQ_DEVENV%\\koloq_deactivate.cmd"
set "_KOLOQ_OLD_SET=1"
set "_KOLOQ_OLD_PATH=%PATH%"
set "_KOLOQ_OLD_PROMPT=%PROMPT%"
set "_KOLOQ_OLD_KOLOQ_STD_BIN=%KOLOQ_STD_BIN%"
set "_KOLOQ_OLD_KOLOQ_STD_LIB=%KOLOQ_STD_LIB%"
set "_KOLOQ_OLD_KOLOQ_STD_DOC=%KOLOQ_STD_DOC%"
set "_KOLOQ_OLD_KOLOQ_C_VM=%KOLOQ_C_VM%"
set "KOLOQ_DEVENV=$wprefix"
set "KOLOQ_REPO=$wrepo"
set "KOLOQ_STD_BIN=$wbin"
set "KOLOQ_STD_LIB=$wlib"
set "KOLOQ_STD_DOC=$wdoc"
EOF
    if [ -n "$wvm" ]; then
        echo "set \"KOLOQ_C_VM=$wvm\"" >>"$PREFIX/koloq.cmd"
    fi
    cat >>"$PREFIX/koloq.cmd" <<EOF
set "PATH=$wbin;%PATH%"
set "PROMPT=(koloq-dev) %PROMPT%"
echo koloq dev environment: $wprefix
EOF
    cat >"$PREFIX/koloq_deactivate.cmd" <<EOF
@echo off
rem Gives cmd.exe back as it was before koloq.cmd. Written by build/devenv.sh.
if not defined _KOLOQ_OLD_SET exit /b 0
set "PATH=%_KOLOQ_OLD_PATH%"
set "PROMPT=%_KOLOQ_OLD_PROMPT%"
set "KOLOQ_STD_BIN=%_KOLOQ_OLD_KOLOQ_STD_BIN%"
set "KOLOQ_STD_LIB=%_KOLOQ_OLD_KOLOQ_STD_LIB%"
set "KOLOQ_STD_DOC=%_KOLOQ_OLD_KOLOQ_STD_DOC%"
set "KOLOQ_C_VM=%_KOLOQ_OLD_KOLOQ_C_VM%"
set "KOLOQ_DEVENV="
set "KOLOQ_REPO="
set "_KOLOQ_OLD_SET="
set "_KOLOQ_OLD_PATH="
set "_KOLOQ_OLD_PROMPT="
set "_KOLOQ_OLD_KOLOQ_STD_BIN="
set "_KOLOQ_OLD_KOLOQ_STD_LIB="
set "_KOLOQ_OLD_KOLOQ_STD_DOC="
set "_KOLOQ_OLD_KOLOQ_C_VM="
EOF
}

# build: build/build.sh all, with the environment's variables.
build() {
    (
        export KOLOQ_STD_BIN KOLOQ_STD_LIB KOLOQ_STD_DOC
        KOLOQ_STD_BIN="$(mixed "$PREFIX/bin")"
        KOLOQ_STD_LIB="$(mixed "$PREFIX/lib")"
        KOLOQ_STD_DOC="$(mixed "$PREFIX/doc")"
        if [ "$ON_WINDOWS" = 1 ]; then
            export KOLOQ_C_VM; KOLOQ_C_VM="$(mixed "$REPO/vm/build/win/kqvm.exe")"
        fi
        export PATH="$PREFIX/bin:$PATH"
        "$REPO/build/build.sh" all
    )
    write_mark "$(commit_of)"
}

case "$COMMAND" in
    setup)
        if [ -z "$PREFIX" ]; then
            PREFIX="$(ask "Where should the Koloq development environment be created" "$PWD/koloq")"
        fi
        PREFIX="$(absolute "$PREFIX")"
        # A new or empty directory, an environment already, or an installation made
        # before devenv.sh -- bin/, lib/ and doc/ alone: adopted as it is.
        if [ -e "$PREFIX" ] && [ ! -f "$PREFIX/$MARK" ]; then
            for entry in "$PREFIX"/* "$PREFIX"/.[!.]*; do
                [ -e "$entry" ] || continue
                case "$(basename "$entry")" in
                    # what the system leaves in a folder it shows (macOS's Finder, Windows'
                    # Explorer) is no content of the directory
                    bin|lib|doc|.DS_Store|Thumbs.db|desktop.ini) ;;
                    *) die "$PREFIX holds $(basename "$entry"): not a Koloq development environment; choose an empty or new directory" ;;
                esac
            done
        fi
        mkdir -p "$PREFIX/bin" "$PREFIX/lib" "$PREFIX/doc"
        [ -f "$PREFIX/$MARK" ] || write_mark "not built"
        write_activation
        echo "devenv: environment ready in $(mixed "$PREFIX")"
        if [ "$BUILD" = 1 ]; then
            build
        else
            echo "devenv: build it with   build/devenv.sh update --prefix $(mixed "$PREFIX")"
        fi
        echo "devenv: activate it with  source $(mixed "$PREFIX")/koloq.source"
        echo "        (PowerShell: . $(native "$PREFIX")\\koloq.ps1   cmd.exe: $(native "$PREFIX")\\koloq.cmd)"
        ;;
    update)
        find_prefix
        require_environment
        write_activation
        build
        echo "devenv: $(mixed "$PREFIX") built from $(commit_of)"
        ;;
    clean)
        find_prefix
        require_environment
        if [ "$ALL" = 1 ]; then
            [ "$(ask "Remove the whole environment $PREFIX? (yes/no)" "no")" = yes ] || [ "$YES" = 1 ] || die "nothing removed"
            rm -rf "${PREFIX:?}"
            echo "devenv: $PREFIX removed (deactivate it in the shells it is active in: koloq_deactivate)"
        else
            [ "$(ask "Empty bin/, lib/ and doc/ of $PREFIX? (yes/no)" "yes")" = yes ] || die "nothing removed"
            rm -rf "${PREFIX:?}/bin" "${PREFIX:?}/lib" "${PREFIX:?}/doc"
            mkdir -p "$PREFIX/bin" "$PREFIX/lib" "$PREFIX/doc"
            write_mark "not built"
            echo "devenv: $PREFIX emptied; build it again with devenv.sh update"
        fi
        ;;
    status)
        find_prefix
        require_environment
        built="$(sed -n 's/^built_from = "\(.*\)"$/\1/p' "$PREFIX/$MARK")"
        head="$(commit_of)"
        echo "environment: $(mixed "$PREFIX")"
        echo "repository:  $(sed -n 's/^repository = "\(.*\)"$/\1/p' "$PREFIX/$MARK")"
        echo "active:      $([ "${KOLOQ_DEVENV:-}" = "$(mixed "$PREFIX")" ] && echo yes || echo no)"
        if [ -x "$PREFIX/bin/kqc" ]; then
            echo "toolchain:   $("$PREFIX/bin/kqc" --version 2>/dev/null | head -1)"
        else
            echo "toolchain:   not built"
        fi
        echo "built from:  $built"
        if [ "$built" != "$head" ]; then
            echo "sources:     at $head -- devenv.sh update builds them"
        elif [ -n "$(git -C "$REPO" status --porcelain -- vm std toolchain build 2>/dev/null)" ]; then
            echo "sources:     changed since the build (vm, std, toolchain, build) -- devenv.sh update builds them"
        else
            echo "sources:     up to date"
        fi
        ;;
    *)
        die "unknown command: $COMMAND (setup, update, clean or status)"
        ;;
esac
