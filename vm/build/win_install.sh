#!/usr/bin/env bash
# Copyright (c) 2026 Koloq contributors
# SPDX-License-Identifier: MIT OR Apache-2.0
#########################################################################################
# win_install <file> <dest>: installs <file> as <dest> under Windows, sourced by the build
# scripts. Windows refuses to overwrite a program that runs, or a library it has loaded,
# but lets it be renamed: an update with an editor open, whose language server runs on
# this very VM, puts the old one aside. It goes when nothing runs it any more, at the
# next install.
#########################################################################################

win_install() {
    local dest="$2"
    if ! cp "$1" "$dest" 2>/dev/null; then
        mv "$dest" "$dest.$$.old"
        cp "$1" "$dest"
    fi
    rm -f "$dest".*.old 2>/dev/null || true
}
