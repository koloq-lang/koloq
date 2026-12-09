# Demo: `iter` — Lazy Stream Pipelines

## Overview
This demo demonstrates zero-allocation lazy stream transformations using the `iter` standard module:
1. **Pipelined Evaluation**: Constructing multi-stage processing chains (`iter.range`, `.filter()`, `.transform<U>()`, `.skip()`, `.take()`) where items are evaluated on-demand.
2. **Terminal Aggregations**: Efficiently reducing streams without full materialization using `.all()`, `.any()`, and `.find()`.
3. **Stream Enumeration**: Pairing stream items with sequential zero-based indices via `.enumerate()` yielding `tuple<int64, T>`.
4. **Stream Concatenation & Deduplication**: Merging multiple stream sources with `.chain()` and collecting unique values directly into a `collections.Set` via `.collect_set()`.

## Structure
- `src/main.kq`: Source program.

## Building and Running

This demo is a package of the demos workspace (see [the demos README](../README.md#running-the-demos)).
With the Koloq environment initialized, from this directory:

```bash
koloq run
```

or from `doc/lang/demo/`: `koloq run -p iter_demo`. koloq builds the demo (and what it depends on)
into `doc/lang/demo/target/debug/`, then runs it.

