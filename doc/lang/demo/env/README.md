# Demo: `env` — Typed Environment Access & Dotenv Loader

## Overview
This demo explores strongly-typed configuration from environment variables and `.env` files using the `env` module:
1. **Typed Environment Reads**: Parsing integers (`env.get_int`), booleans (`env.get_bool`), and floating-point numbers (`env.get_float`) with explicit fallback values if the variable is not set.
2. **Fail-Fast Validation**: Using `env.require()` to demand mandatory application credentials and catching `env.EnvException` when absent.
3. **Dotenv File Loading**: Ingesting environment variables from files formatted as `KEY=value` with `env.load_dotenv()`.

## Structure
- `src/main.kq`: Source program.

## Building and Running

This demo is a package of the demos workspace (see [the demos README](../README.md#running-the-demos)).
With the Koloq environment initialized, from this directory:

```bash
koloq run
```

or from `doc/lang/demo/`: `koloq run -p env_demo`. koloq builds the demo (and what it depends on)
into `doc/lang/demo/target/debug/`, then runs it.

