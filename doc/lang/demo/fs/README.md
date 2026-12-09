# Demo: `fs` — Filesystem Tree Crawler & Operations

## Overview
This demo explores filesystem tree exploration and file operations in the `fs` module:
1. **Directory Tree Construction**: Creating nested folder structures with `fs.mkdir_all()` and file content with `io.file.write_file()`.
2. **Recursive Traversal & Metadata**: Scanning directory hierarchies with `fs.list_dir()`, determining entry types with `fs.is_dir()` / `fs.is_file()`, and querying file sizes in bytes using `fs.metadata(path).size`.
3. **Filesystem Globbing**: Using `fs.glob_in(root, "**/*.kq")` to find all source code files across nested subdirectories in depth-first order.
4. **Safety & Cleanup**: Checking file existence with `fs.exists()` and recursively removing scratch trees with `fs.remove_dir(path, recursive=true)`.

## Structure
- `src/main.kq`: Source program.

## Building and Running

This demo is a package of the demos workspace (see [the demos README](../README.md#running-the-demos)).
With the Koloq environment initialized, from this directory:

```bash
koloq run
```

or from `doc/lang/demo/`: `koloq run -p fs_demo`. koloq builds the demo (and what it depends on)
into `doc/lang/demo/target/debug/`, then runs it.

