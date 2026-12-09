# Demo: `io` — Console I/O & Streaming Pipelines

## Overview
This demo demonstrates console channels and streaming abstractions provided by the `io` and `io.stream` modules:
1. **Console Channels**: Using `io.println()` for standard output and `io.eprintln()` for standard error diagnostic output.
2. **Streaming Interfaces**: Implementing custom stream sources and sinks by extending `io.stream.ReaderBase` and `io.stream.WriterBase` (which implement the `Reader`/`Writer` interfaces).
3. **Stream Piping**: Piping data from reader to writer in fixed chunk buffers using `io.stream.copy(src, dst)`.
4. **Chunked Reading**: Iterating over data streams in fixed-size batches until reaching EOF (`""`).

## Structure
- `src/main.kq`: Source program.

## Building and Running

This demo is a package of the demos workspace (see [the demos README](../README.md#running-the-demos)).
With the Koloq environment initialized, from this directory:

```bash
koloq run
```

or from `doc/lang/demo/`: `koloq run -p io_demo`. koloq builds the demo (and what it depends on)
into `doc/lang/demo/target/debug/`, then runs it.

