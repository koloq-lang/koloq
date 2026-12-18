# 91. `lang.gc`

`lang.gc` is a control surface for the VM's generational garbage collector. Memory
management is automatic — this module is for the sharp edges: forcing a collection at a
controlled point (before a measurement, after freeing something large), diagnosing
memory use, or trading latency for throughput.

```koloq
import lang.gc
```

## 91.1 Triggering Collection

```koloq no-check
export enum Generation { YOUNG = 0, MATURE = 1, OLD = 2 }

lang.gc.collect() -> int32                          // full collection, every generation
lang.gc.collect_generation(gen: enum Generation) -> int32
lang.gc.compact() -> int64                           // relocates live objects; returns bytes moved
```

Both `collect*` functions return the number of objects collected.

## 91.2 Automatic Collection

```koloq no-check
lang.gc.enable()
lang.gc.disable()
lang.gc.is_enabled() -> bool
lang.gc.set_young_threshold(count: int32)   // allocations before a young-gen collection triggers
```

## 91.3 Statistics

```koloq
var s : struct lang.gc.GcStats = lang.gc.stats()
io.println("used={s.currently_used} objects={s.total_objects}")
```

```koloq no-check
export struct GcStats {
    total_allocated  : int64,   // cumulative bytes allocated since startup
    total_freed      : int64,
    currently_used   : int64,   // total_allocated - total_freed
    allocation_count : int64,
    gc_young_count   : int64,   // collections per generation
    gc_mature_count  : int64,
    gc_old_count     : int64,
    gc_full_count    : int64,
    gc_time_total    : float64, // cumulative seconds spent in GC
    compaction_count : int64,
    objects_young    : int64,   // live objects per generation
    objects_mature   : int64,
    objects_old      : int64,
    total_objects    : int64
}
```

These are the calling actor's own heap. [`lang.vm.metrics()`](144-lang.vm.md) adds up every
heap of the program, with the longest pause of a collection, the actors and their mailboxes.


---

## Example Demonstrator

A complete, runnable demonstrator program is available in [`doc/lang/demo/vm_gc/`](../demo/vm_gc/):
- [`main.kq`](../demo/vm_gc/src/main.kq)
- [`README.md`](../demo/vm_gc/README.md)

---

Continue to [`lang.reflect`](92-lang.reflect.md).
