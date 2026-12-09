# Demo: `os.signal` — POSIX Signal Handling with Actor Message Routing

## Overview
This demo explores operating system signal handling in Koloq through the actor model:
1. **Actor-Based Signal Routing**: Unlike traditional signal handlers that execute in reentrant C contexts with concurrency hazards, Koloq routes signals directly as messages to an actor's mailbox via `virtual fn on_os_signal(sig: enum os.signal.Signal)`.
2. **Signal Notification**: Registering signal delivery targets with `os.signal.notify(sig, actor)`.
3. **Signal Emission**: Raising signals within the current process with `os.signal.raise(sig)` for testing lifecycle handlers.
4. **Dispositions & Masking**: Masking signals safely with `os.signal.ignore()` and restoring standard operating system defaults using `os.signal.reset()`.

> **Note**: `SIGUSR1` is reserved internally by the Koloq VM runtime for thread unblocking and fault watching. Application handlers should utilize `SIGUSR2`, `SIGINT`, `SIGTERM`, or `SIGHUP`.

## Structure
- `src/main.kq`: Source program.

## Building and Running

This demo is a package of the demos workspace (see [the demos README](../README.md#running-the-demos)).
With the Koloq environment initialized, from this directory:

```bash
koloq run
```

or from `doc/lang/demo/`: `koloq run -p os_signal_demo`. koloq builds the demo (and what it depends on)
into `doc/lang/demo/target/debug/`, then runs it.

