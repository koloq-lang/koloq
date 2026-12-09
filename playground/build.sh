#!/usr/bin/env bash
# Copyright (c) 2026 Koloq contributors
# SPDX-License-Identifier: MIT OR Apache-2.0
# Assembles the playground's site in <out-dir>: the page (with its colouring, the grammar of the
# VS Code extension, and the brand's fonts), the WebAssembly VM (built here by
# `make -C vm wasm` when absent or older than its sources), kqc.kqx and the libraries of
# libraries.txt from the development environment, the examples, and manifest.json (the
# toolchain's version, the libraries, the examples with their titles, where the assets are).
#
# The assets -- the VM (kqvm.js, kqvm.wasm), the worker that runs it, kqc.kqx and the libraries --
# go in a directory named by a hash of their content, a/<hash>/: a new build is a new path, so
# a browser or a CDN may keep a copy as long as it likes (_headers). The site needs the
# isolation headers: _headers gives them on Cloudflare Pages, serve.mjs locally.
#
#   playground/build.sh <out-dir>
#
# Run from the repository's root, with the development environment and Emscripten's emcc
# on PATH.
set -eu
out="${1:?usage: playground/build.sh <out-dir>}"
here="$(cd "$(dirname "$0")" && pwd)"
bin="${KOLOQ_STD_BIN:?KOLOQ_STD_BIN is not set}"
lib="${KOLOQ_STD_LIB:?KOLOQ_STD_LIB is not set}"
make -s -C vm bin/wasm/web/kqvm.js
rm -rf "$out/a"
staged="$out/a/staged"
mkdir -p "$staged/lib" "$out/examples"
cp "$here/index.html" "$here/playground.css" "$here/playground.js" "$here/highlight.js" \
    "$here/koloq.tmLanguage.json" "$here/_headers" "$out/"
# The brand's fonts, the ones the documentation serves (their licenses beside them).
mkdir -p "$out/fonts"
cp toolchain/tools/kqdoc/fonts/plus-jakarta-sans.woff2 toolchain/tools/kqdoc/fonts/jetbrains-mono.woff2 \
    toolchain/tools/kqdoc/fonts/OFL-plus-jakarta-sans.txt toolchain/tools/kqdoc/fonts/OFL-jetbrains-mono.txt "$out/fonts/"
cp "$here/worker.js" vm/bin/wasm/web/kqvm.js vm/bin/wasm/web/kqvm.wasm "$staged/"
cp "$bin/kqx/kqc.kqx" "$staged/"
libs=""
while IFS= read -r m; do
    case "$m" in ''|'#'*) continue ;; esac
    cp "$lib/$m.kqs" "$staged/lib/"
    libs="$libs${libs:+, }\"$m.kqs\""
done < "$here/libraries.txt"
sha256() { if command -v sha256sum > /dev/null 2>&1; then sha256sum; else shasum -a 256; fi; }
hash="$(cd "$staged" && find . -type f | LC_ALL=C sort | while IFS= read -r f; do
    printf '%s %s\n' "$f" "$(sha256 < "$f" | cut -c1-64)"; done | sha256 | cut -c1-16)"
mv "$staged" "$out/a/$hash"
examples=""
for f in "$here"/examples/*.kq; do
    name="$(basename "$f")"
    cp "$f" "$out/examples/"
    # The title: the first comment line after the license header, without its final period.
    title="$(sed -n '3s#^// *##p' "$f" | sed 's/\.$//; s/"/\\"/g')"
    examples="$examples${examples:+,
    }{\"file\": \"$name\", \"title\": \"$title\"}"
done
version="$("$bin/kqvm" --version | sed -n '1s/^kqvm //p')"
cat > "$out/manifest.json" <<JSON
{
  "version": "$version",
  "assets": "a/$hash/",
  "libraries": [$libs],
  "examples": [
    $examples
  ]
}
JSON
echo "playground: $out ($(ls "$out/a/$hash/lib" | wc -l | tr -d ' ') libraries, $(ls "$out/examples" | wc -l | tr -d ' ') examples, assets a/$hash)"
