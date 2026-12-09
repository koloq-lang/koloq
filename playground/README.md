<!-- Copyright (c) 2026 Koloq contributors -->
<!-- SPDX-License-Identifier: MIT OR Apache-2.0 -->
# The Koloq playground

A page that compiles and runs Koloq programs in the browser. The compiler `kqc.kqx` runs on the
VM built for WebAssembly (`make -C vm wasm`, see `doc/BUILDING.md`). The program it
writes then runs on a second VM. No server compiles or runs anything: the site is static files.

## Build and try it

```bash
source <emsdk>/emsdk_env.sh            # Emscripten's emcc
playground/build.sh /tmp/site          # the page, the VM, kqc.kqx, the libraries, the examples
node playground/serve.mjs /tmp/site    # http://127.0.0.1:8765/
```

Run these from the repository's root, with the development environment.

`build.sh` assembles the site from the development environment and builds the VM if it needs
to. The site holds:
- the page and the examples in `examples/`;
- `manifest.json`, which gives the toolchain's version, the libraries, the examples (each with
  the title on its third line) and where the assets are;
- the assets in `a/<hash>/`, a directory named by a hash of their content: the VM (`kqvm.js`
  and `kqvm.wasm`), the worker that runs it (`worker.js`), `kqc.kqx` and the libraries named in
  `libraries.txt`;
- `_headers`, the headers Cloudflare Pages gives the site.

## The page

The page has Koloq's look: the logo, colours and fonts of koloq.org (the brand guidelines), a
light and a dark theme (the system's, or the one chosen with ◐, kept in the browser). The
program and its output sit side by side, one above the other on a phone.

- **The colouring** is `highlight.js`, a small TextMate interpreter, and `koloq.tmLanguage.json`,
  a copy of the VS Code extension's grammar: the page and the editor colour a program the same
  way. When the extension's grammar changes, copy it here. Its colours are those the site gives
  its examples.
- **The fonts** are the documentation's (`toolchain/tools/kqdoc/fonts`): `build.sh` copies them,
  with their licenses, into `fonts/`.
- **The editor**: Tab and Shift+Tab indent and unindent, a new line keeps its indent, Ctrl+Enter
  (or Cmd+Enter) runs.
- **Positions**: a position in `main.kq` that kqc or the VM writes (`main.kq:5:3`) is a link to
  that place; the line of each compile error, or where an exception was thrown, is marked.
- **The examples** list names the example in the editor, and "Your program" once the editor
  holds something else.

Nothing is fetched from another site: every file is the site's own.

## How it runs

- Each run of the VM is a worker of its own (`worker.js`). The page writes the files the run
  needs into that worker's in-memory file system, then the run starts. Stopping the worker
  (`Worker.terminate`) ends the VM and all its threads. That is how Stop, the time limits and
  the output limit work.
- **The limits** are in `playground.js`:
  - the heap per actor: 128M for kqc, 32M for the program;
  - the time: 60 s to compile, 20 s to run;
  - the output: 256 KB.
- **kqc's heap.** Its launcher asks for 2G, more than a WebAssembly memory gives, so the page
  always passes `--heap-size`.
- **The share link** holds the source in the URL's fragment, compressed with deflate. A
  fragment is never sent to the server.
- **Standard input** is given beforehand, in the Input box.
- **What a page cannot have:** the modules that need the network, processes, signals, the
  terminal, FFI or dynamic libraries. `regex` and every `crypto` function except `sha256` and
  `blake3` are missing too. A program that calls one of their natives stops with KQVM-E303.
  The file system is in memory, for that run only.

## Hosting

The VM keeps its threads, which need `SharedArrayBuffer`. So the page must be
**cross-origin isolated**: every file is served with

```
Cross-Origin-Opener-Policy: same-origin
Cross-Origin-Embedder-Policy: require-corp
```

`serve.mjs` adds both headers, and `_headers` gives them on Cloudflare Pages. Without them the
page says so and does not run. Serve `.wasm` as `application/wasm`. Compression (brotli or
gzip) cuts the first load to about 2.8 MB, the largest part being `kqc.kqx`.

The assets may be cached for a year (`_headers`: `a/*`): a new build changes their hash and so
their path. The page and `manifest.json`, which names that path, are revalidated at each visit.

The site is published on Cloudflare Pages, at `play.koloq.org`, by the job `deploy` of
`.github/workflows/wasm.yml`, by hand or on a published build `b<N>` (`doc/BUILDING.md`, "The
playground").

## Check

```bash
playground/check.sh <work-dir>
```

This builds the site, serves it, and opens it in each browser present, driven by `check.mjs`:
- headless Chrome, through the DevTools protocol;
- Playwright's Firefox, when `KQ_PLAYWRIGHT` names a directory holding `node_modules/playwright`;
- Safari through `safaridriver` (macOS), once Safari allows remote automation (Develop > Allow
  Remote Automation).

In each browser it checks four things:
- the source in the editor is coloured;
- every example runs in the page and prints what the native VM prints with the same input;
- a compile error shows kqc's diagnostic;
- Stop ends an endless loop.

A browser that is missing prints its own SKIP line, which never counts as a pass. The check
ends with its count, for example `playground: 10 cases in 1 browser(s), 0 that differ`. This
is step 5c of the gate, at N2 and N3.
