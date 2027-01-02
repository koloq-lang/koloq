#!/usr/bin/env bash
# Copyright (c) 2026 Koloq contributors
# SPDX-License-Identifier: MIT OR Apache-2.0
#
# Builds the quick card proposals: first checks that every example compiles with kqc
# (or fails with the announced code), then renders each proposal to pages/<name>.pdf and
# one PNG a page, pages/<name>-<page>.png.
#
# Needs: kqc and kqvm on PATH (an installed toolchain or an active development
# environment), typst, pdftoppm (poppler) and pdftotext.
#
# Usage: build.sh
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "$HERE"
for tool in typst pdftoppm pdftotext; do
    command -v "$tool" >/dev/null || { echo "$tool not found on PATH" >&2; exit 2; }
done

"$HERE/check-examples.sh"

mkdir -p pages
for src in a-sheet b-booklet c-table d-annotated; do
    typst compile --root . "$src.typ" "pages/$src.pdf"
    rm -f "pages/$src"-*.png
    pdftoppm -r 110 -png "pages/$src.pdf" "pages/$src"
    # no internal marker (task or decision number) may reach a page
    if pdftotext "pages/$src.pdf" - | grep -qE '\b[TDMP][0-9]{2,}\b'; then
        echo "FAILED $src: an internal reference is on a page" >&2; exit 1
    fi
    echo "built  pages/$src.pdf ($(pdfinfo "pages/$src.pdf" | sed -n 's/^Pages: *//p') pages)"
done
