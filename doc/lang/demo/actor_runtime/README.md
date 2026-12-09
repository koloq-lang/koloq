# Demo: `runtime` — Checking an Actor Deployment

## Overview
This demo checks the files that tell the virtual machine how to run a program's actors, the way
a deployment tool would before shipping them, with the `runtime` standard module:
1. **The worker pools and the `await` timeout** of a `runtime.toml`, read with
   `runtime.read_runtime_config()`: `call_wait_timeout_ms()`, `pool_names()`, `threads_for()`.
2. **The supervision of each actor class**, from the `.actor` descriptors of a `runtime/`
   directory and of its package sub-directories, read with `runtime.read_dir()`: the pool, the
   registered name, the strategy and its restart budget, the restart policy and the delays its
   backoff gives the first restarts.
3. **What the VM would refuse**: a class described twice, a restart policy it does not know, a
   misspelled key in `runtime.toml` — reported by `runtime.check_dir()`, or thrown as
   `RuntimeConfigException` with the VM's own message.

The files are written into a temporary directory, so the demo needs no setup and leaves nothing
behind.

## Structure
- `src/main.kq`: Source program.

The demo's directory is `actor_runtime/`, not `runtime/`: at the root of the demos workspace,
`koloq` reads a `runtime/` directory as the actors' configuration of a package.

## Building and Running

This demo is a package of the demos workspace (see [the demos README](../README.md#running-the-demos)).
With the Koloq environment initialized, from this directory:

```bash
koloq run
```

or from `doc/lang/demo/`: `koloq run -p runtime_demo`. koloq builds the demo (and what it depends on)
into `doc/lang/demo/target/debug/`, then runs it.
