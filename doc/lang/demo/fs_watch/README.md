# Demo: `fs.watch` — Real-Time Filesystem Change Monitor

## Overview
This demo shows how to watch and react to filesystem events using the `fs.watch` standard module:
1. **Configurable Watcher Initialization**: Creating a recursive directory watcher with `fs.watch.Watcher.watch_with(path, poll_interval, recursive)`.
2. **Event Polling & Categorization**: Catching creation, modification, and deletion events (`struct fs.watch.Change`, `ChangeKind.CREATED`, `ChangeKind.MODIFIED`, `ChangeKind.DELETED`) using `.poll(timeout)`.
3. **Reactive Hot-Reload Simulation**: Detecting file changes in a watched staging folder and triggering event handlers.
4. **Lifecycle Management**: Terminating filesystem monitoring loops and verifying watcher status with `.is_open()` and `.close()`.

## Structure
- `src/main.kq`: Source program.

## Building and Running

This demo is a package of the demos workspace (see [the demos README](../README.md#running-the-demos)).
With the Koloq environment initialized, from this directory:

```bash
koloq run
```

or from `doc/lang/demo/`: `koloq run -p fs_watch_demo`. koloq builds the demo (and what it depends on)
into `doc/lang/demo/target/debug/`, then runs it.

