// Copyright (c) 2026 Koloq contributors
// SPDX-License-Identifier: MIT OR Apache-2.0
//
// The playground: the source is compiled by kqc.kqx on the WebAssembly VM, then the program it
// wrote runs on a second VM. Each run is a worker of its own (worker.js), stopped by the Stop
// button, by a time limit, or when its output grows past a limit. Everything stays in the
// browser: no server compiles or runs anything.
//
// The site (build.sh) holds the page, the examples and manifest.json; the assets (the worker,
// kqvm.js and kqvm.wasm, kqc.kqx, the libraries listed in the manifest) are in the directory the
// manifest names, a/<hash of their content>/.
//
// The editor is a text area over a coloured copy of its text (highlight.js, with the grammar of
// the VS Code extension), with the line numbers beside it. A position the compiler or the VM
// reports in main.kq is a link to that place, and its line is marked.

"use strict";

// The VM's options. Its defaults reserve for a machine, not a page: what a reservation asks
// is WebAssembly memory taken at once. The heap per actor (kqc's launcher asks for 2G, more
// than a WebAssembly memory gives), the frozen region (64M by default), the type table (its
// maximum by default), no dynamic library, two threads for the actors.
const VM_OPTIONS = ["--workers", "2", "--frozen-size", "4M", "--dynlib-size", "0", "--type-table", "16384"];
const COMPILE_HEAP = "64M";
const RUN_HEAP = "32M";
const COMPILE_SECONDS = 60;
const RUN_SECONDS = 20;
const OUTPUT_LIMIT = 256 * 1024;
const INDENT = "    ";

const $ = (id) => document.getElementById(id);
const editor = $("source");
const highlight = $("highlight");
const gutter = $("gutter");
const stdinBox = $("stdin");
const output = $("output");
const status = $("status");
const runButton = $("run");
const stopButton = $("stop");
const examples = $("examples");

let manifest = null;
let assets = null;            // {path in the VM's FS: bytes}, fetched once
let current = null;           // {worker, timer, resolve} of the run in progress
let grammar = null;           // the compiled grammar, once fetched
let example = null;           // {file, text} of the example last loaded
let marked = [];              // the lines marked by the last run (1-based)

// ---- The editor ---------------------------------------------------------------------------

function lineHeight() { return parseFloat(getComputedStyle(highlight).lineHeight) || 21.6; }

// The coloured copy, the line numbers and the marks, from the text area's text.
function refresh() {
  const text = editor.value;
  const lines = text.split("\n").length;
  let html = grammar ? Highlight.html(grammar, text) : text.replace(/&/g, "&amp;").replace(/</g, "&lt;");
  const top = parseFloat(getComputedStyle(highlight).paddingTop) || 12;
  const marks = marked.filter((n) => n <= lines)
    .map((n) => `<span class="line-mark" style="top:${top + (n - 1) * lineHeight()}px;height:${lineHeight()}px"></span>`).join("");
  // A last empty line, as the text area keeps one: both then scroll as far.
  highlight.innerHTML = marks + html + "\n ";
  let numbers = "";
  for (let i = 1; i <= lines; i++) numbers += (marked.includes(i) ? `<span class="error">${i}</span>` : i) + "\n";
  gutter.innerHTML = numbers + " ";
  syncScroll();
  followExample();
}

function syncScroll() {
  highlight.scrollTop = editor.scrollTop;
  highlight.scrollLeft = editor.scrollLeft;
  gutter.scrollTop = editor.scrollTop;
}

function setSource(text) {
  editor.value = text;
  marked = [];
  refresh();
}

// The examples list names the example in the editor, and nothing once the program is no
// longer that example.
function followExample() {
  const same = example && editor.value === example.text;
  examples.value = same ? example.file : "";
}

// Puts the cursor at a line and column of the source, and shows it.
function goTo(line, column) {
  const lines = editor.value.split("\n");
  let at = 0;
  for (let i = 0; i < Math.min(line - 1, lines.length); i++) at += lines[i].length + 1;
  at += Math.max(0, Math.min(column - 1, (lines[line - 1] || "").length));
  editor.focus();
  editor.setSelectionRange(at, at);
  const y = (line - 1) * lineHeight();
  if (y < editor.scrollTop || y > editor.scrollTop + editor.clientHeight - 2 * lineHeight()) {
    editor.scrollTop = Math.max(0, y - editor.clientHeight / 3);
  }
  syncScroll();
}

editor.addEventListener("input", () => { if (marked.length) marked = []; refresh(); });
editor.addEventListener("scroll", syncScroll);

// Replaces the selection by `text` as typing would, so that Undo takes it back; then selects
// it when `select`, else puts the cursor after it.
function insert(text, select = false) {
  const s = editor.selectionStart;
  if (!document.execCommand || !document.execCommand("insertText", false, text)) {
    editor.setRangeText(text, s, editor.selectionEnd, "end");
    editor.dispatchEvent(new Event("input"));
  }
  if (select) editor.setSelectionRange(s, s + text.length);
}

editor.addEventListener("keydown", (event) => {
  if (event.key === "Enter" && (event.ctrlKey || event.metaKey)) {
    event.preventDefault();
    if (!runButton.disabled) run();
    return;
  }
  if (event.key === "Tab" && !event.ctrlKey && !event.metaKey && !event.altKey) {
    // Tab indents, Shift+Tab takes an indent off: the selected lines, or the cursor's.
    event.preventDefault();
    const text = editor.value;
    const s = editor.selectionStart, e = editor.selectionEnd;
    if (!event.shiftKey && s === e) { insert(INDENT); return; }
    const from = text.lastIndexOf("\n", s - 1) + 1;
    const to = e > from && text[e - 1] === "\n" ? e - 1 : e;
    const block = text.substring(from, to).split("\n");
    const changed = block.map((l) => (event.shiftKey ? l.replace(/^ {1,4}|^\t/, "") : INDENT + l)).join("\n");
    if (changed === block.join("\n")) return;
    editor.setSelectionRange(from, to);
    insert(changed, s !== e);
    if (s === e) {
      const at = Math.max(from, s + (changed.split("\n")[0].length - block[0].length));
      editor.setSelectionRange(at, at);
    }
    return;
  }
  if (event.key === "Enter" && !event.shiftKey && !event.altKey && !event.isComposing) {
    // A new line keeps the indent of its line, one more after an opening `{`, `(` or `[`;
    // a closing one right after the cursor goes to a line of its own.
    const text = editor.value;
    const s = editor.selectionStart;
    const lineStart = text.lastIndexOf("\n", s - 1) + 1;
    const indent = /^[ \t]*/.exec(text.substring(lineStart, s))[0];
    const before = text.substring(lineStart, s).trimEnd();
    const more = /[{([]$/.test(before) ? INDENT : "";
    const closing = more && /^[ \t]*[}\])]/.test(text.substring(editor.selectionEnd)) ? "\n" + indent : "";
    event.preventDefault();
    insert("\n" + indent + more + closing);
    if (closing) {
      const at = editor.selectionStart - closing.length;
      editor.setSelectionRange(at, at);
    }
  }
});

// ---- The output ---------------------------------------------------------------------------

// A position in main.kq: in kqc's diagnostics (./main.kq:3:5: error[…]) and in the VM's
// stack traces (main.kq:4:5 > …).
const POSITION = /(?:\.\/)?main\.kq:(\d+):(\d+)/g;

function show(text, cls) {
  const span = document.createElement("span");
  if (cls) span.className = cls;
  let last = 0;
  for (const m of text.matchAll(POSITION)) {
    span.appendChild(document.createTextNode(text.substring(last, m.index)));
    const link = document.createElement("span");
    link.className = "at";
    link.textContent = m[0];
    link.title = "Go to line " + m[1];
    const line = Number(m[1]), column = Number(m[2]);
    link.addEventListener("click", () => goTo(line, column));
    span.appendChild(link);
    last = m.index + m[0].length;
  }
  span.appendChild(document.createTextNode(text.substring(last) + "\n"));
  output.appendChild(span);
  output.scrollTop = output.scrollHeight;
}

// The lines to mark after a run: each error of the compiler, or where the exception was thrown
// (the first position of the VM's stack trace).
function markFrom(text, compiling) {
  const lines = [];
  for (const m of text.matchAll(/(?:\.\/)?main\.kq:(\d+):\d+: error/g)) lines.push(Number(m[1]));
  if (!compiling && !lines.length) {
    const m = /Stack Trace[^\n]*\n(?:[^\n]*\n)*?\s+main\.kq:(\d+):\d+/.exec(text);
    if (m) lines.push(Number(m[1]));
  }
  marked = [...new Set(lines)];
  refresh();
}

function setStatus(text) { status.textContent = text; }

// ---- Running ------------------------------------------------------------------------------

async function bytes(url) {
  const response = await fetch(url);
  if (!response.ok) throw new Error(url + ": " + response.status);
  return new Uint8Array(await response.arrayBuffer());
}

// kqc.kqx and the libraries, fetched in parallel on the first run (the browser caches them).
async function loadAssets() {
  if (assets) return assets;
  setStatus("Loading the compiler and the libraries…");
  const files = {};
  const jobs = [bytes(manifest.assets + "kqc.kqx").then((b) => { files["/kqc.kqx"] = b; })];
  for (const lib of manifest.libraries) {
    jobs.push(bytes(manifest.assets + "lib/" + lib).then((b) => { files["/lib/" + lib] = b; }));
  }
  await Promise.all(jobs);
  assets = files;
  return assets;
}

// One VM run in a fresh worker; resolves {code, file, memory, stopped}.
function runVm(args, files, cwd, stdin, want, seconds) {
  return new Promise((resolve) => {
    // The worker beside kqvm.js: kqvm.js finds kqvm.wasm, and starts its threads, from there.
    const worker = new Worker(manifest.assets + "worker.js");
    const run = { worker, timer: null, resolve, done: false };
    const finish = (result) => {
      if (run.done) return;
      run.done = true;
      clearTimeout(run.timer);
      worker.terminate();
      current = null;
      resolve(result);
    };
    run.finish = finish;
    run.timer = setTimeout(() => finish({ code: -1, stopped: "time" }), seconds * 1000);
    worker.onmessage = (event) => {
      const m = event.data;
      if (m.kind === "out") { run.text = (run.text || "") + m.text + "\n"; show(m.text, m.err ? "err" : null); }
      else if (m.kind === "truncated") finish({ code: -1, stopped: "output", text: run.text });
      else if (m.kind === "exit") finish({ code: m.code, file: m.file, memory: m.memory, text: run.text || "" });
    };
    worker.onerror = (event) => {
      show("error: " + event.message, "err");
      finish({ code: -1, stopped: "error" });
    };
    current = run;
    worker.postMessage({ args, files, cwd, stdin, want, outputLimit: OUTPUT_LIMIT });
  });
}

function stoppedText(result, seconds) {
  if (result.stopped === "time") return "stopped: more than " + seconds + " s";
  if (result.stopped === "output") return "stopped: more than " + (OUTPUT_LIMIT / 1024) + " KB of output";
  if (result.stopped === "user") return "stopped";
  return null;
}

// "1234 ms (12 MB)", the memory left out when the VM did not end by itself (stopped, it
// tells none).
function took(ms, result) {
  const memory = result.memory ? " (" + Math.round(result.memory / 1048576) + " MB)" : "";
  return Math.round(ms) + " ms" + memory;
}

async function run() {
  runButton.disabled = true;
  stopButton.disabled = false;
  output.textContent = "";
  marked = [];
  refresh();
  try {
    const files = Object.assign({}, await loadAssets());
    files["/w/main.kq"] = new TextEncoder().encode(editor.value);
    setStatus("Compiling…");
    const t0 = performance.now();
    const compiled = await runVm(
      [...VM_OPTIONS, "--heap-size", COMPILE_HEAP, "/kqc.kqx", "main.kq", "--std-dir", "/lib", "-d", ".", "--kqx", "main"],
      files, "/w", "", "/w/main.kqx", COMPILE_SECONDS);
    const t1 = performance.now();
    const stopped = stoppedText(compiled, COMPILE_SECONDS);
    if (stopped || compiled.code !== 0 || !compiled.file) {
      show(stopped || "compilation failed", "err");
      setStatus(stopped ? "Compilation stopped after " + took(t1 - t0, compiled) : "Compilation failed");
      markFrom(compiled.text || "", true);
      return;
    }
    output.textContent = "";
    setStatus("Running…");
    const program = {};
    for (const lib of manifest.libraries) program["/lib/" + lib] = files["/lib/" + lib];
    program["/w/main.kqx"] = compiled.file;
    // The source beside the program: the VM's stack traces quote its lines.
    program["/w/main.kq"] = files["/w/main.kq"];
    const result = await runVm([...VM_OPTIONS, "--heap-size", RUN_HEAP, "-l", "/lib", "/w/main.kqx"],
      program, "/w", stdinBox.value, null, RUN_SECONDS);
    const t2 = performance.now();
    const end = stoppedText(result, RUN_SECONDS);
    if (end) show(end, "err");
    else if (result.code !== 0) show("exit status " + result.code, "err");
    if (!end && result.code === 0 && !output.textContent) show("(the program printed nothing)", "note");
    if (!end && result.code !== 0) markFrom(result.text || "", false);
    setStatus("Compiled in " + took(t1 - t0, compiled) + ", " + (end ? "stopped after " : "ran in ") + took(t2 - t1, result));
  } catch (e) {
    show(String(e), "err");
    setStatus("Error");
  } finally {
    runButton.disabled = false;
    stopButton.disabled = true;
  }
}

function stop() {
  if (current) current.finish({ code: -1, stopped: "user" });
}

// ---- Sharing, examples, theme -------------------------------------------------------------

// The share link: the source, deflated, in the URL's fragment (never sent to a server).
async function encodeSource(text) {
  const stream = new Blob([text]).stream().pipeThrough(new CompressionStream("deflate-raw"));
  const packed = new Uint8Array(await new Response(stream).arrayBuffer());
  let binary = "";
  for (const b of packed) binary += String.fromCharCode(b);
  return btoa(binary).replace(/\+/g, "-").replace(/\//g, "_").replace(/=+$/, "");
}

async function decodeSource(code) {
  const binary = atob(code.replace(/-/g, "+").replace(/_/g, "/"));
  const packed = Uint8Array.from(binary, (c) => c.charCodeAt(0));
  const stream = new Blob([packed]).stream().pipeThrough(new DecompressionStream("deflate-raw"));
  return await new Response(stream).text();
}

async function share() {
  const link = location.origin + location.pathname + "#code=" + await encodeSource(editor.value);
  history.replaceState(null, "", link);
  try {
    await navigator.clipboard.writeText(link);
    setStatus("Link copied");
  } catch (e) {
    setStatus("Link in the address bar");
  }
}

async function loadExample(file) {
  const response = await fetch("examples/" + file);
  const text = await response.text();
  example = { file, text };
  setSource(text);
  output.textContent = "";
  setStatus("");
}

$("theme").addEventListener("click", () => {
  const root = document.documentElement;
  const dark = root.dataset.theme ? root.dataset.theme === "dark" : matchMedia("(prefers-color-scheme: dark)").matches;
  root.dataset.theme = dark ? "light" : "dark";
  try { localStorage.setItem("theme", root.dataset.theme); } catch (e) {}
});

async function start() {
  if (!self.crossOriginIsolated) {
    show("This page needs cross-origin isolation (the headers Cross-Origin-Opener-Policy: " +
      "same-origin and Cross-Origin-Embedder-Policy: require-corp) to run the VM's threads.", "err");
    runButton.disabled = true;
  }
  const [m, g] = await Promise.all([
    fetch("manifest.json").then((r) => r.json()),
    fetch("koloq.tmLanguage.json").then((r) => r.json()).catch(() => null),
  ]);
  manifest = m;
  if (g) grammar = Highlight.compile(g);
  // The first entry names no example: the list shows it once the program is someone's own.
  const own = document.createElement("option");
  own.value = "";
  own.textContent = "Your program";
  own.hidden = true;
  examples.appendChild(own);
  for (const ex of manifest.examples) {
    const option = document.createElement("option");
    option.value = ex.file;
    option.textContent = ex.title;
    examples.appendChild(option);
  }
  examples.addEventListener("change", () => { if (examples.value) loadExample(examples.value); });
  runButton.addEventListener("click", run);
  stopButton.addEventListener("click", stop);
  $("share").addEventListener("click", share);
  $("version").textContent = manifest.version;
  const code = new URLSearchParams(location.hash.substring(1)).get("code");
  if (code) {
    try { setSource(await decodeSource(code)); } catch (e) { await loadExample(manifest.examples[0].file); }
  } else {
    await loadExample(manifest.examples[0].file);
  }
  if (new URLSearchParams(location.search).get("run") === "1") run();
}

start();
