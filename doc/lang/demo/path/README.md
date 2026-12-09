# Demo: `path` — Lexical Path Operations & Pattern Matching

## Overview
This demo explores pure lexical path parsing and glob matching using the `path` standard module:
1. **Path Decomposition**: Parsing string paths into structured immutable `path.Path` objects, querying `.is_absolute()`, `.name()`, `.ext()`, `.stem()`, and listing individual `/` segments with `.components()`.
2. **Lexical Normalization**: Resolving redundant relative segments (`.` and `..`) without accessing the filesystem via `.normalize()`.
3. **Transformations**: Appending segments with `.join()`, changing file extensions with `.with_extension()`, and replacing leaf names with `.with_name()`.
4. **Shell-Style Matching (`fnmatch`)**: Testing filenames and patterns against wildcard filters (`*`, `?`, `[seq]`) using `path.fnmatch()`.

## Structure
- `src/main.kq`: Source program.

## Building and Running

This demo is a package of the demos workspace (see [the demos README](../README.md#running-the-demos)).
With the Koloq environment initialized, from this directory:

```bash
koloq run
```

or from `doc/lang/demo/`: `koloq run -p path_demo`. koloq builds the demo (and what it depends on)
into `doc/lang/demo/target/debug/`, then runs it.

