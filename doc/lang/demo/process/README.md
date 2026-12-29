# Demo: `process` — External Subprocess Execution & I/O Capture

## Overview
This demo illustrates how to spawn and communicate with OS-level subprocesses using the `process` module:
1. **Command Construction**: Using `process.Command.create("cmd")` with builder configuration (`.arg()`, `.current_dir()`).
2. **Synchronous Execution & Output Capture**: Running commands to completion with `.output()` and reading structured return codes (`Output.code`).
3. **Stream Decoding**: Decoding standard output with `process.stdout_string()` and standard error with `process.stderr_string()`.
4. **Exit Status Diagnostics**: Detecting non-zero status codes from failing subprocesses and handling error diagnostics.
5. **A Program on a Pseudo-Terminal**: Starting a shell with `start_pty(cols, rows)`, giving the terminal's `PtyReader` to an actor by `mov` while the main types (`write_text`) and resizes (`resize`), and reading the exit code once the output ended.

## Structure
- `src/main.kq`: Source program.

## Building and Running

This demo is a package of the demos workspace (see [the demos README](../README.md#running-the-demos)).
With the Koloq environment initialized, from this directory:

```bash
koloq run
```

or from `doc/lang/demo/`: `koloq run -p process_demo`. koloq builds the demo (and what it depends on)
into `doc/lang/demo/target/debug/`, then runs it.

