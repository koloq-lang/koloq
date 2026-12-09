# Demo: `fs.temp` — Temporary Files & Workspace Directories

## Overview
This demo explores secure temporary file and directory management provided by the `fs.temp` standard module:
1. **System Temp Discovery**: Querying the platform temporary directory path via `fs.temp.temp_dir()`.
2. **Auto-Removal Semantics**: Creating managed temporary files (`NamedTempFile`) that automatically delete themselves from the filesystem when closed via `.close()`.
3. **Temporary Working Directories**: Generating isolated workspaces using `fs.temp.create_dir()` and generating nested paths using `.path_in()`.
4. **Persistent Detachment**: Using `.keep()` to cancel auto-removal and preserve generated files or directories for downstream processing.

## Structure
- `src/main.kq`: Source program.

## Building and Running

This demo is a package of the demos workspace (see [the demos README](../README.md#running-the-demos)).
With the Koloq environment initialized, from this directory:

```bash
koloq run
```

or from `doc/lang/demo/`: `koloq run -p fs_temp_demo`. koloq builds the demo (and what it depends on)
into `doc/lang/demo/target/debug/`, then runs it.

