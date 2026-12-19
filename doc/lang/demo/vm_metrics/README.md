# Koloq VM Metrics Demonstrator

This demonstrator reads, from the program itself, the measures of the VM it runs in with
`lang.vm` ([guide chapter 144](../../guide/144-lang.vm.md)).

---

## Key Concepts Demonstrated

1. **One snapshot of the whole program (`VmMetrics`)**: `lang.vm.metrics()` adds up `main`'s
   heap and each actor's: their size and use, the collections since the start and the
   longest pause, the actors alive, the messages waiting in their mailboxes.
2. **Actors seen grow**: four `Store` actors are spawned and sent batches; the snapshot
   counts their heaps, and the messages still waiting while they work.
3. **An actor's own share (`lang.vm.own()`)**: a store reads its own heap, without walking
   the others.
4. **A health rule**: `healthy()` is what a service could check every second -- no actor
   falling behind, no heap close to its quota.

The figures depend on the machine and on the moment: each run prints other numbers.

---

## Building and Running

This demo is a package of the demos workspace (see [the demos README](../README.md#running-the-demos)).
With the Koloq environment initialized, from this directory:

```bash
koloq run
```
