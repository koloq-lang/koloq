# Demo: `collections` — Advanced Containers

## Overview
This demo explores specialized generic data structures provided by the `collections` module:
1. **PriorityQueue Job Dispatcher**: Managing a prioritized task queue with a custom 3-way comparator (`fn(Job, Job) -> int32`), ensuring jobs with higher priority (e.g. Critical security patches) execute before background tasks.
2. **Set Deduplication**: Tracking unique elements and rejecting duplicates with `Set<string>`.
3. **OrderedMap Key-Value Storage**: Retaining explicit insertion order across key-value pairs (`OrderedMap<K, V>`) as a promise of the type (the built-in map promises no order).
4. **Deque Sliding Window**: Implementing a rolling breadcrumb / recent activity history with double-ended queue operations (`push_back`, `pop_front`, `front`, `back`).

## Structure
- `src/main.kq`: Source program.

## Building and Running

This demo is a package of the demos workspace (see [the demos README](../README.md#running-the-demos)).
With the Koloq environment initialized, from this directory:

```bash
koloq run
```

or from `doc/lang/demo/`: `koloq run -p collections_demo`. koloq builds the demo (and what it depends on)
into `doc/lang/demo/target/debug/`, then runs it.

