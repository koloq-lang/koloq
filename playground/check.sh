#!/usr/bin/env bash
# Copyright (c) 2026 Koloq contributors
# SPDX-License-Identifier: MIT OR Apache-2.0
# The playground in real browsers: the site assembled (build.sh), served with its isolation
# headers (serve.mjs), opened in each browser present and driven by check.mjs. In each one,
# the source must be coloured; every example is compiled and run in the page and must print
# what the native VM prints with the same input; a program with a compile error must show
# kqc's diagnostic; an endless loop must stop when Stop is pressed.
#
#   playground/check.sh <work-dir>
#
# The browsers:
#   chrome   headless Chrome through the DevTools protocol: KQ_CHROME, else the usual places
#            (KQ_CHROME_FLAGS adds flags: --no-sandbox in a container running as root);
#   firefox  Playwright's Firefox, headless: KQ_PLAYWRIGHT names a directory holding
#            node_modules/playwright, its browsers in its ms-playwright/ (or
#            PLAYWRIGHT_BROWSERS_PATH);
#   safari   Safari through safaridriver (macOS), once Safari allows remote automation
#            (Develop > Allow Remote Automation); it opens a window.
# A browser that is not there prints its own SKIP line, never counted. Its count ends the
# output:
#
#   playground: 30 cases in 3 browser(s), 0 that differ
#
# Run from the repository's root, with the development environment. Emscripten's emcc is taken
# from PATH, else from the emsdk KQ_EMSDK names (Node with it). Without emcc or Node, or with no
# browser at all, the check prints `playground: SKIP (...)` and no count.
set -u
work="${1:?usage: playground/check.sh <work-dir>}"
here="$(cd "$(dirname "$0")" && pwd)"
if ! command -v emcc > /dev/null 2>&1 && [ -n "${KQ_EMSDK:-}" ] && [ -f "$KQ_EMSDK/emsdk_env.sh" ]; then
    # shellcheck disable=SC1091
    source "$KQ_EMSDK/emsdk_env.sh" > /dev/null 2>&1
fi
if ! command -v emcc > /dev/null 2>&1; then echo "playground: SKIP (no emcc)"; exit 0; fi
if ! command -v node > /dev/null 2>&1; then echo "playground: SKIP (no node)"; exit 0; fi

# The browsers present.
browsers=""
chrome="${KQ_CHROME:-}"
if [ -z "$chrome" ]; then
    for c in "/Applications/Google Chrome.app/Contents/MacOS/Google Chrome" google-chrome chromium chromium-browser; do
        if [ -x "$c" ] || command -v "$c" > /dev/null 2>&1; then chrome="$c"; break; fi
    done
fi
if [ -n "$chrome" ]; then browsers="$browsers chrome"; else echo "playground: SKIP chrome (not found)"; fi
playwright="${KQ_PLAYWRIGHT:-}"
if [ -n "$playwright" ] && [ -f "$playwright/node_modules/playwright/index.mjs" ]; then
    if [ -z "${PLAYWRIGHT_BROWSERS_PATH:-}" ] && [ -d "$playwright/ms-playwright" ]; then
        export PLAYWRIGHT_BROWSERS_PATH="$playwright/ms-playwright"
    fi
    browsers="$browsers firefox"
else
    echo "playground: SKIP firefox (no Playwright: KQ_PLAYWRIGHT)"
fi
if [ "$(uname -s)" = Darwin ] && [ -x /usr/bin/safaridriver ]; then
    browsers="$browsers safari"
else
    echo "playground: SKIP safari (no safaridriver)"
fi
if [ -z "$browsers" ]; then echo "playground: SKIP (no browser)"; exit 0; fi

rm -rf "$work"
mkdir -p "$work/native"
if ! bash "$here/build.sh" "$work/site" > "$work/build.out" 2>&1; then
    echo "playground: FAILED: the site does not build (see $work/build.out)"
    exit 1
fi

# The cases: every example with the same input, a compile error, and an endless loop stopped.
stdin=$'one\ntwo\n'
node -e '
const fs = require("fs");
const [dir, stdin, out] = process.argv.slice(1);
const cases = fs.readdirSync(dir).filter((f) => f.endsWith(".kq")).sort()
  .map((f) => ({ name: f.replace(/\.kq$/, ""), source: fs.readFileSync(dir + "/" + f, "utf8"), stdin }));
cases.push({ name: "compile_error", source: "fn main() {\n    undefined_name()\n}\n" });
cases.push({ name: "stopped", source: "fn main() {\n    while true { }\n}\n", stopAfterMs: 3000 });
fs.writeFileSync(out, JSON.stringify(cases));
' "$here/examples" "$stdin" "$work/cases.json"

# What the native VM prints for each example.
for src in "$here"/examples/*.kq; do
    name="$(basename "$src" .kq)"
    "$KOLOQ_STD_BIN/kqc" "$src" -d "$work/native" --kqx "$name" > /dev/null 2>&1
    printf '%s' "$stdin" | "$KOLOQ_STD_BIN/kqvm" "$work/native/$name.kqx" > "$work/native/$name.out" 2>&1
done

port=$((20000 + RANDOM % 20000))
node "$here/serve.mjs" "$work/site" "$port" > "$work/serve.out" 2>&1 &
server=$!
helper=""
trap 'kill $server $helper 2> /dev/null' EXIT
# Waits up to 10 s for an answer on 127.0.0.1:<port>/<path>, through Node (no curl needed).
wait_port() {
    node -e '
const [port, where] = process.argv.slice(1);
(async () => {
  for (let i = 0; i < 100; i++) {
    try { await fetch(`http://127.0.0.1:${port}/${where}`); process.exit(0); } catch {}
    await new Promise((r) => setTimeout(r, 100));
  }
  process.exit(1);
})();
' "$1" "$2"
}
wait_port "$port" "" || { echo "playground: FAILED: the site is not served (see $work/serve.out)"; exit 1; }

n=0
differ=0
ran=0
fail() { echo "playground: FAILED: $1"; differ=$((differ + 1)); }
for browser in $browsers; do
    out="$work/$browser.out"
    helper=""
    case "$browser" in
        chrome)
            dport=$((port + 1))
            # shellcheck disable=SC2086
            "$chrome" --headless=new --disable-gpu --no-first-run ${KQ_CHROME_FLAGS:-} --user-data-dir="$work/chrome" \
                --remote-debugging-port="$dport" about:blank > "$work/chrome.log" 2>&1 &
            helper=$!
            wait_port "$dport" json/version
            node "$here/check.mjs" chrome "http://127.0.0.1:$port/" "$work/cases.json" "$dport" > "$out" 2>&1
            ;;
        firefox)
            node "$here/check.mjs" firefox "http://127.0.0.1:$port/" "$work/cases.json" "$playwright" > "$out" 2>&1
            ;;
        safari)
            sport=$((port + 2))
            /usr/bin/safaridriver -p "$sport" > "$work/safaridriver.log" 2>&1 &
            helper=$!
            wait_port "$sport" status
            node "$here/check.mjs" safari "http://127.0.0.1:$port/" "$work/cases.json" "$sport" > "$out" 2>&1
            ;;
    esac
    [ -n "$helper" ] && kill "$helper" 2> /dev/null
    # Safari refuses a session until remote automation is allowed: a skip, not a failure.
    if [ "$browser" = safari ] && grep -q 'Allow remote automation\|remote automation' "$out"; then
        echo "playground: SKIP safari (remote automation is off: Develop > Allow Remote Automation)"
        continue
    fi
    ran=$((ran + 1))
    # A driver that ended before the page answered: the browser did not start, or it lost the
    # page. Its cases are not counted; it is one failure, named as such.
    if ! grep -q '^isolated ' "$out"; then
        fail "$browser: the browser did not start or the driver failed (see $out)"
        continue
    fi
    section() { awk -v n="$1" '$0 == "=== " n {on=1; next} /^=== status / {if (on) exit} on' "$out"; }
    grep -q '^isolated true$' "$out" || fail "$browser: the page is not cross-origin isolated (see $out)"
    n=$((n + 1))
    grep -q '^highlight [1-9]' "$out" || fail "$browser: highlight: the source is not coloured (see $out)"
    for src in "$here"/examples/*.kq; do
        name="$(basename "$src" .kq)"
        n=$((n + 1))
        section "$name" > "$work/$browser.$name.page"
        cmp -s "$work/native/$name.out" "$work/$browser.$name.page" \
            || fail "$browser: $name: the page shows another output: diff $work/native/$name.out $work/$browser.$name.page"
    done
    n=$((n + 1))
    section compile_error | grep -q 'KQC-E' || fail "$browser: compile_error: no diagnostic shown (see $out)"
    n=$((n + 1))
    section stopped | grep -q '^stopped$' || fail "$browser: stopped: Stop did not stop the run (see $out)"
done
if [ "$ran" -eq 0 ]; then echo "playground: SKIP (no browser could run)"; exit 0; fi
echo "playground: $n cases in $ran browser(s), $differ that differ"
[ "$differ" -eq 0 ]
