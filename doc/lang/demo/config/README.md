# Demo: `config` — Hierarchical Layered Configuration

## Overview
This demo shows multi-source configuration management using the `config` standard module:
1. **Multi-Source Configuration Parsing**: Loading application configurations from multiple TOML manifests via `config.Config.from_toml()`.
2. **Priority Merging**: Combining base default configurations with local or runtime overrides using `.merge()`, with nested tables merged recursively and conflict values overridden.
3. **Strongly-Typed Key Lookups**: Extracting parameters with type safety using `.get_string()`, `.get_int()`, `.get_bool()`, and `.get_float()`.
4. **Fallback Default Values**: Handling optional configuration options smoothly using `get_int_or()`.

## Structure
- `src/main.kq`: Source program.

## Building and Running

This demo is a package of the demos workspace (see [the demos README](../README.md#running-the-demos)).
With the Koloq environment initialized, from this directory:

```bash
koloq run
```

or from `doc/lang/demo/`: `koloq run -p config_demo`. koloq builds the demo (and what it depends on)
into `doc/lang/demo/target/debug/`, then runs it.

