# Koloq Actor Concurrency & Registry Demonstrator

This demonstrator provides an end-to-end operational example of asynchronous actor-based concurrency, global named registration, and runtime introspection using `lang.actor`.

---

## Key Concepts Demonstrated

1. **Actor Spawning**:
   - Spawning typed actor nodes using `spawn<ComputeWorker>()`.
   - Asynchronous message passing without shared memory.

2. **Global Actor Registry**:
   - Dynamic binding using `lang.actor.register(name, ref)`.
   - Registry presence check with `lang.actor.is_registered(name)`.
   - Actor lookup with `lang.actor.lookup(name)`.
   - Deregistration with `lang.actor.unregister(name)`.
   - Handling `ActorException` on collisions and missing lookups.

3. **Asynchronous Futures & Fan-Out Orchestration**:
   - Dispatching tasks with `async` to obtain non-blocking `future<T>` references.
   - Preserving task order and fanning out computations with `await all_responses(futures)`.
   - Speculative/redundant execution handling with `await first_response(futures)` for first-finished results.

4. **Runtime & Pool Introspection**:
   - Extracting actor metadata using `lang.actor.info_of(actor)` and `ActorInfo`.
   - Liveness verification via `lang.actor.alive(actor)`.
   - Inspecting thread pool topology with `lang.actor.pool_names()` and `lang.actor.pool_size(name)`.

---

## Building and Running

This demo is a package of the demos workspace (see [the demos README](../README.md#running-the-demos)).
With the Koloq environment initialized, from this directory:

```bash
koloq run
```

or from `doc/lang/demo/`: `koloq run -p vm_actor_demo`. koloq builds the demo (and what it depends on)
into `doc/lang/demo/target/debug/`, then runs it.

