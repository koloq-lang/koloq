// Copyright (c) 2026 Koloq contributors
// SPDX-License-Identifier: MIT OR Apache-2.0
//
// One run of the VM (kqvm.js, the WebAssembly build of vm), in a worker of its own so that
// the page can stop it at any moment (Worker.terminate ends the VM and every thread it started).
//
// In:  {args, files: {path: Uint8Array}, cwd: path, stdin: string, want: path or null,
//       outputLimit: bytes}
// Out: {kind: "out", text, err} for each line of its standard output, or of its error (err true),
//      {kind: "truncated"} once the output passed outputLimit (the page then stops the run),
//      {kind: "exit", code, file, memory} at the end, `file` the bytes of `want` when the run
//      wrote it, `memory` the bytes of WebAssembly memory the VM reached.

// The VM's memory, kept to tell its size at the end: the page shows what each run used.
const WasmMemory = WebAssembly.Memory;
let memory = null;
WebAssembly.Memory = function (descriptor) { memory = new WasmMemory(descriptor); return memory; };
WebAssembly.Memory.prototype = WasmMemory.prototype;

// The VM's own threads are workers started from this same script (Emscripten starts each one
// from the script that loaded kqvm.js, named "em-pthread"): there kqvm.js alone answers.
importScripts("kqvm.js");

if (self.name !== "em-pthread") self.onmessage = (event) => {
  const job = event.data;
  const input = new TextEncoder().encode(job.stdin || "");
  let inputAt = 0;
  let written = 0;
  let truncated = false;
  let instance = null;
  const line = (text, err) => {
    if (truncated) return;
    written += text.length + 1;
    if (written > job.outputLimit) {
      truncated = true;
      self.postMessage({ kind: "truncated" });
      return;
    }
    self.postMessage({ kind: "out", text, err });
  };
  createKqvm({
    arguments: job.args,
    print: (text) => line(text, false),
    printErr: (text) => line(text, true),
    stdin: () => (inputAt < input.length ? input[inputAt++] : null),
    preRun: [(m) => {
      instance = m;
      for (const [path, bytes] of Object.entries(job.files)) {
        const dir = path.substring(0, path.lastIndexOf("/"));
        if (dir) m.FS.mkdirTree(dir);
        m.FS.writeFile(path, bytes);
      }
      if (job.cwd) m.FS.chdir(job.cwd);
    }],
    onExit: (code) => {
      let file = null;
      if (job.want && code === 0) {
        try { file = instance.FS.readFile(job.want); } catch (e) { file = null; }
      }
      self.postMessage({ kind: "exit", code, file, memory: memory ? memory.buffer.byteLength : 0 });
    },
  });
};
