#!/usr/bin/env bash
# Copyright (c) 2026 Koloq contributors
# SPDX-License-Identifier: MIT OR Apache-2.0
#########################################################################################
# The MSVC of this machine, from Git Bash: sourced by cmake_windows.sh and the Windows
# checks, so the plumbing lives in one place.
#
#   - the target is the machine's architecture, x64 or ARM64, read from the registry
#     (the shell's own PROCESSOR_ARCHITECTURE is an emulated Git Bash's);
#   - Visual Studio is located with vswhere (needs that architecture's C++ tools).
#
# It sets VS_DIR, VCVARS, the vcvars of that architecture, and TRIPLET, its vcpkg triplet.
# msvc_export puts the compiler in this shell's environment, for what runs `cl` itself.
#########################################################################################

ARCH="$(reg.exe query 'HKLM\SYSTEM\CurrentControlSet\Control\Session Manager\Environment' \
    //v PROCESSOR_ARCHITECTURE | tr -d '\r' | sed -n 's/.*REG_SZ *//p')"
case "$ARCH" in
    AMD64)
        VS_TOOLS=VC.Tools.x86.x64
        VCVARS=vcvars64.bat
        TRIPLET=x64-windows
        ;;
    ARM64)
        VS_TOOLS=VC.Tools.ARM64
        VCVARS=vcvarsarm64.bat
        TRIPLET=arm64-windows
        ;;
    *)
        echo "Error: unsupported Windows architecture '$ARCH' (x64 or ARM64)" >&2
        exit 1
        ;;
esac

VSWHERE="/c/Program Files (x86)/Microsoft Visual Studio/Installer/vswhere.exe"
if [ ! -x "$VSWHERE" ]; then
    echo "Error: vswhere.exe not found -- install VS Build Tools with the $ARCH C++ tools" >&2
    exit 1
fi
VS_DIR="$("$VSWHERE" -latest -products '*' -requires "Microsoft.VisualStudio.Component.$VS_TOOLS" \
    -property installationPath | tr -d '\r')"
if [ -z "$VS_DIR" ]; then
    echo "Error: no Visual Studio with the $ARCH C++ tools ($VS_TOOLS)" >&2
    exit 1
fi

msvc_export() {
    command -v cl >/dev/null 2>&1 && return 0
    local bat name value
    bat="$(mktemp --suffix=.bat)"
    {
        echo "@echo off"
        echo "call \"$VS_DIR\\VC\\Auxiliary\\Build\\$VCVARS\" >nul 2>nul || exit /b 1"
        echo "echo PATH=%PATH%"
        echo "echo INCLUDE=%INCLUDE%"
        echo "echo LIB=%LIB%"
        echo "echo LIBPATH=%LIBPATH%"
    } > "$bat"
    while IFS='=' read -r name value; do
        case "$name" in
            PATH) PATH="$(cygpath -up "$value")"; export PATH ;;
            INCLUDE|LIB|LIBPATH) export "$name=$value" ;;
        esac
    done < <(cmd //c "$(cygpath -w "$bat")" | tr -d '\r')
    rm -f "$bat"
    command -v cl >/dev/null 2>&1
}
