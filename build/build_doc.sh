#!/usr/bin/env bash
# Copyright (c) 2026 Koloq contributors
# SPDX-License-Identifier: MIT OR Apache-2.0
#########################################################################################
# Koloq Documentation Builder
# ---------------------------
#
# Builds the documentation tree into KOLOQ_STD_DOC:
#
#   1. the API reference of every standard-library module, with the NATIVE koloq-doc
#      (KOLOQ_STD_BIN/koloq-doc, installed by build/build_tools.sh) --
#      stdlib/<module>/ for a module, stdlib/<module>/<sub>/ for each of its
#      sub-modules, and a hub page for a namespace that has only sub-modules
#      (`encoding`, `net`, ...);
#   2. the portals, the language, standard-library and assembly guides, the
#      tutorials, the binary formats and the demos, with the same native koloq-doc
#      (`koloq-doc guides`, kqtc.doc.guides).
#   3. the Markdown archive, koloq-doc-md.zip: the Markdown sources of the user guide
#      and the language specification in one zip, which koloq-mcp reads (`koloq-doc markdown`;
#      doc/tools/spec/koloq-mcp). It is an optional part of the toolchain: a toolchain
#      installer may leave it out, and koloq-mcp works without it.
#   4. the skills of an agent that writes Koloq, skills/: doc/skills/ of this repository,
#      one folder a skill (SKILL.md), as they are; `koloq skills install` links them
#      into the directories coding agents read (doc/tools/spec/koloq, 6.33).
#
# The modules are not listed here: they are those build/build_stdlib.sh
# compiles, as build/stdlib_modules.sh finds them (every directory of the
# standard library holding .kq files), so a new module is documented with no
# other change. base and actorlib, of .kqa files alone, have nothing to document.
#
# Requires an active development environment (build/devenv.sh), which sets
# KOLOQ_STD_BIN, KOLOQ_STD_LIB and KOLOQ_STD_DOC; the tools must be built first
# (build/build.sh tools). No Python is involved.
#
# Usage:
#   build/build_doc.sh [all|api|guide]
#     all    (default) the API reference, then the guides, the portals, the Markdown archive
#            and the skills
#     api    the API reference alone
#     guide  the guides and portals, the Markdown archive and the skills, alone
#########################################################################################

set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$HERE/.." && pwd)"
# Relative to the repository's root, where koloq-doc runs: the "Source:" line of
# each page then reads `std/<module>/<file>.kq:<line>` on every
# machine, not the absolute path of the one that built it.
SRC_DIR="${KOLOQ_SRC_DIR:-std}"
FONTS_DIR="$REPO_ROOT/toolchain/tools/kqdoc/fonts"   # the titles' and the code's fonts (OFL-1.1)
ROOT_LABEL="Standard Library"
# The version the API pages show: the toolchain's, as the toolchains name it (build/dist.sh)
DOC_VERSION="$(sed -n 's/^version = //p' "$REPO_ROOT/VERSION")"
if [ "$(sed -n 's/^status = //p' "$REPO_ROOT/VERSION")" != release ]; then
    DOC_VERSION="$DOC_VERSION-b$(sed -n 's/^build = //p' "$REPO_ROOT/VERSION").dev"
fi

ACTION="${1:-all}"
case "$ACTION" in
    all|api|guide) ;;
    *) echo "Usage: $0 [all|api|guide]" >&2; exit 1 ;;
esac

if [ -z "${KOLOQ_STD_DOC:-}" ] || [ -z "${KOLOQ_STD_BIN:-}" ]; then
    echo "Error: KOLOQ_STD_DOC/KOLOQ_STD_BIN are not set (activate the development environment first: build/devenv.sh, doc/BUILDING.md section 2)" >&2
    exit 1
fi
KQDOC="${KQDOC:-$KOLOQ_STD_BIN/koloq-doc}"
if [ ! -x "$KQDOC" ]; then
    echo "Error: $KQDOC is missing -- build the tools first: build/build.sh tools" >&2
    exit 1
fi

# The modules build/build_stdlib.sh compiles, in its order.
modules() {
    "$HERE/stdlib_modules.sh" "$REPO_ROOT/std"
}

# The page of a namespace without top-level symbols: a card per sub-module.
hub_page() {
    local module="$1" submodules="$2" cards="" submodule
    for submodule in $submodules; do
        cards="$cards<a class=\"kq-card\" href=\"$submodule/index.html\"><div class=\"kq-card-header\"><span class=\"kq-card-badge\">sub-module</span><span class=\"kq-card-arrow\">→</span></div><h3 class=\"kq-card-title\"><code>$module.$submodule</code></h3><p class=\"kq-card-desc\">Standard sub-module of the $module namespace.</p></a>"
    done
    cat <<HTMLEOF
<!DOCTYPE html>
<html lang="en" data-theme="light">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<script>(function(){try{var t=localStorage.getItem('theme');if(t!=='light'&&t!=='dark'){t=matchMedia('(prefers-color-scheme: dark)').matches?'dark':'light';}document.documentElement.setAttribute('data-theme',t);}catch(e){}})();</script>
<title>$module — $ROOT_LABEL</title>
<link rel="icon" type="image/svg+xml" href="../../assets/koloq_favicon.svg">
<link rel="stylesheet" href="../../assets/koloq_doc.css">
</head>
<body>
<button type="button" class="kq-theme-toggle" aria-label="Switch between the light and the dark theme" title="Light or dark" onclick="var r=document.documentElement,t=r.getAttribute('data-theme')==='dark'?'light':'dark';r.setAttribute('data-theme',t);try{localStorage.setItem('theme',t);}catch(e){}">◐</button>
<header class="kq-header">
  <div class="kq-header-inner">
    <a href="../../index.html" class="kq-brand">
      <img src="../../assets/koloq_logo_mark.svg" alt="" class="kq-brand-mark"><span class="kq-brand-name">Koloq</span>
      <span class="kq-brand-pill">DOCS</span>
    </a>
    <nav class="kq-header-nav" style="display: flex; gap: 1rem; align-items: center; margin-left: auto;">
      <a href="../../lang/index.html" class="kq-header-link" style="color: var(--text-secondary); text-decoration: none; font-size: 0.88rem; font-weight: 600;">Language</a>
      <a href="../index.html" class="kq-header-link active" style="color: var(--accent); text-decoration: none; font-size: 0.88rem; font-weight: 600;">Standard Library</a>
      <a href="../../kqa/index.html" class="kq-header-link" style="color: var(--text-secondary); text-decoration: none; font-size: 0.88rem; font-weight: 600;">Assembly & VM</a>
    </nav>
  </div>
</header>
<main>
<nav class="breadcrumb"><a href="../../index.html">Koloq Docs</a> › <a href="../index.html">$ROOT_LABEL</a> › $module</nav>
<h1><span class="kind">namespace</span><code>$module</code></h1>
<p class="kq-lead">$module has no top-level documented symbols of its own — it groups the following sub-modules:</p>
<div class="kq-module-grid">$cards</div>
</main>
<footer class="kq-footer">
  <div class="kq-footer-inner">
    <span>Koloq, the language and its ecosystem</span>
    <span class="kq-footer-dot">·</span>
    <span>Official Documentation</span>
  </div>
</footer>
</body>
</html>
HTMLEOF
}

# The API reference of `module`: its own site, one per sub-module, a hub page
# when it has sub-modules only.
build_module() {
    local module="$1" dir="$SRC_DIR/$1" out="$KOLOQ_STD_DOC/stdlib/$1" sub submodules=""
    local has_top_level=false
    if ls "$dir"/*.kq >/dev/null 2>&1; then
        has_top_level=true
        echo "-> $module documentation"
        "$KQDOC" build "$dir" --format html --out-dir "$out" --name "$module" --version "$DOC_VERSION" \
            --doc-dir "$dir/doc" --assets ../../assets --ancestor "Koloq Docs" ../../index.html \
            --ancestor "$ROOT_LABEL" ../index.html \
            >/dev/null
    fi
    for sub in "$dir"/*/; do
        [ -d "$sub" ] || continue
        if ls "$sub"*.kq >/dev/null 2>&1; then
            submodules="$submodules $(basename "$sub")"
        fi
    done
    if [ "$has_top_level" = false ] && [ -n "$submodules" ]; then
        echo "-> $module hub page"
        mkdir -p "$out"
        hub_page "$module" "$submodules" >"$out/index.html"
    fi
    for sub in $submodules; do
        echo "-> $module.$sub documentation"
        "$KQDOC" build "$dir/$sub" --format html --out-dir "$out/$sub" --name "$module.$sub" --version "$DOC_VERSION" \
            --doc-dir "$dir/$sub/doc" --assets ../../../assets --ancestor "Koloq Docs" ../../../index.html \
            --ancestor "$ROOT_LABEL" ../../index.html \
            --ancestor "$module" ../index.html >/dev/null
    done
}

echo "=========================================="
echo " Building the Koloq documentation ($ACTION)"
echo " Output directory: $KOLOQ_STD_DOC"
echo "=========================================="

if [ "$ACTION" = all ]; then
    echo "==> Cleaning $KOLOQ_STD_DOC"
    if [ -d "$KOLOQ_STD_DOC" ]; then rm -rf "${KOLOQ_STD_DOC:?}"/*; fi
fi
mkdir -p "$KOLOQ_STD_DOC"

# One copy of the stylesheet, the logos and the fonts, in assets/ at the root, for every page:
# `koloq-doc guides` writes the stylesheet and the logos there, and each module's `koloq-doc build`
# (--assets) too, when they are missing; the fonts come from the repository.
echo "==> Deploying the fonts"
mkdir -p "$KOLOQ_STD_DOC/assets/fonts"
cp -f "$FONTS_DIR"/*.woff2 "$FONTS_DIR"/OFL-*.txt "$KOLOQ_STD_DOC/assets/fonts/"

if [ "$ACTION" != guide ]; then
    echo "==> API reference with the native koloq-doc ($KQDOC)"
    cd "$REPO_ROOT"
    # Side by side, KOLOQ_STDLIB_JOBS at a time (the processors by default): a module's site is
    # written by its own koloq-doc, which reads only that module's sources. Each one's output is
    # printed in the modules' order once all have ended.
    JOBS="${KOLOQ_STDLIB_JOBS:-$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 4)}"
    LOGS="$(mktemp -d "${TMPDIR:-/tmp}/kqdoc.XXXXXX")"
    trap 'rm -rf "$LOGS"' EXIT
    for module in $(modules); do
        while [ "$(jobs -rp | wc -l)" -ge "$JOBS" ]; do
            sleep 0.05
        done
        ( set +e; build_module "$module" >"$LOGS/$module.log" 2>&1; echo $? >"$LOGS/$module.status" ) &
    done
    wait
    failed=""
    for module in $(modules); do
        cat "$LOGS/$module.log"
        if [ "$(cat "$LOGS/$module.status" 2>/dev/null)" != 0 ]; then
            failed="$failed $module"
        fi
    done
    if [ -n "$failed" ]; then
        echo "Error: the documentation of$failed failed" >&2
        exit 1
    fi
fi

if [ "$ACTION" != api ]; then
    echo "==> Portals and guides with the native koloq-doc ($KQDOC guides)"
    # the links to the tools' specifications, which are not rendered, lead to the repository at
    # this build's tag (main between two published builds)
    ref=main
    if [ "$(sed -n 's/^status = //p' "$REPO_ROOT/VERSION")" = release ]; then
        ref="b$(sed -n 's/^build = //p' "$REPO_ROOT/VERSION")"
    fi
    "$KQDOC" guides --repo "$REPO_ROOT" --out-dir "$KOLOQ_STD_DOC" --source-url "https://github.com/koloq-lang/koloq/blob/$ref"
    echo "==> The Markdown archive ($KQDOC markdown)"
    "$KQDOC" markdown --repo "$REPO_ROOT" --output "$KOLOQ_STD_DOC/koloq-doc-md.zip"
    echo "==> The skills (doc/skills -> skills/)"
    rm -rf "${KOLOQ_STD_DOC:?}/skills"
    mkdir -p "$KOLOQ_STD_DOC/skills"
    cp "$REPO_ROOT/doc/skills/README.md" "$KOLOQ_STD_DOC/skills/"
    for skill in "$REPO_ROOT"/doc/skills/*/; do
        if [ -f "$skill/SKILL.md" ]; then cp -R "${skill%/}" "$KOLOQ_STD_DOC/skills/"; fi
    done
fi

echo "=========================================="
echo " Documentation built in $KOLOQ_STD_DOC"
echo "=========================================="
