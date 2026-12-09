# Demo: `os` — Platform Discovery & Process Environment

## Overview
This demo explores operating system host inspection and environment variable manipulation using the `os` standard module:
1. **Platform Detection**: Querying `os.platform()` to detect whether the application is executing on macOS (`darwin`), Linux (`linux`), or Windows (`windows`).
2. **Command-Line Arguments**: Inspecting program invocation arguments via `os.args()`.
3. **Environment Queries**: Accessing environment variables safely with `os.has_env()` and `os.get_env_or()`.
4. **Environment Mutation**: Setting process-scoped environment variables using `os.set_env()` and enumerating all exported keys via `os.env_keys()`.

## Structure
- `src/main.kq`: Source program.

## Building and Running

This demo is a package of the demos workspace (see [the demos README](../README.md#running-the-demos)).
With the Koloq environment initialized, from this directory:

```bash
koloq run
```

or from `doc/lang/demo/`: `koloq run -p os_demo`. koloq builds the demo (and what it depends on)
into `doc/lang/demo/target/debug/`, then runs it.

