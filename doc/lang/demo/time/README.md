# Demo: `time` — Monotonic Clock, Durations & Profiling

## Overview
This demo demonstrates high-resolution time measurements, durations, and clocks provided by the `time` standard module:
1. **Time Spans & Arithmetic**: Constructing `time.Duration` instances from nanoseconds, microseconds, milliseconds, and seconds, performing duration addition (`+`), and comparing durations (`<`, `>`).
2. **Monotonic Clocks & Benchmarking**: Capturing monotonic timestamps using `time.monotonic()` to measure execution time via `.elapsed()` without vulnerability to system wall-clock adjustments.
3. **Thread Suspension**: Pausing execution for precise intervals using `time.sleep()`.
4. **Calendar WallTime**: Querying the system wall-clock with `time.now()`, inspecting seconds elapsed since Unix Epoch, and reading the local UTC timezone offset.

## Structure
- `src/main.kq`: Source program.

## Building and Running

This demo is a package of the demos workspace (see [the demos README](../README.md#running-the-demos)).
With the Koloq environment initialized, from this directory:

```bash
koloq run
```

or from `doc/lang/demo/`: `koloq run -p time_demo`. koloq builds the demo (and what it depends on)
into `doc/lang/demo/target/debug/`, then runs it.

