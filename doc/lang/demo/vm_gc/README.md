# Koloq Generational Garbage Collector & Heap Diagnostics Demonstrator

This demonstrator illustrates direct diagnostic observation and programmatic control over the Koloq Virtual Machine's three-generation generational garbage collector using `lang.gc`.

---

## Key Concepts Demonstrated

1. **Heap & Collector Telemetry (`GcStats`)**:
   - Querying live memory snapshots via `lang.gc.stats()`.
   - Tracking total allocations, bytes allocated, bytes freed, and currently active heap memory.
   - Per-generation object distribution (`objects_young`, `objects_mature`, `objects_old`).
   - Cumulative GC pause times and full vs generational cycle counts.

2. **Full and Targeted Collections**:
   - Forcing explicit full collections with `lang.gc.collect()`.
   - Running targeted generational sweeps with `lang.gc.collect_generation(Generation.YOUNG / MATURE / OLD)`.

3. **Heap Defragmentation**:
   - Manually compacting the heap via `lang.gc.compact()` and measuring relocated byte count.

4. **Latency-Critical Collector Control**:
   - Temporarily suspending automatic background collections via `lang.gc.disable()`.
   - Resuming automatic GC with `lang.gc.enable()`.
   - Querying collector operational status via `lang.gc.is_enabled()`.

5. **Threshold Tuning & Invariant Validation**:
   - Configuring the young-generation collection trigger threshold with `lang.gc.set_young_threshold(count)`.
   - Proving memory balance invariants (`used == alloc - freed`) and object partitioning.

---

## Building and Running

This demo is a package of the demos workspace (see [the demos README](../README.md#running-the-demos)).
With the Koloq environment initialized, from this directory:

```bash
koloq run
```

or from `doc/lang/demo/`: `koloq run -p vm_gc_demo`. koloq builds the demo (and what it depends on)
into `doc/lang/demo/target/debug/`, then runs it.

