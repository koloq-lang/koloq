# Koloq Metrics Demonstrator

This demonstrator is a small HTTP service that measures itself with `metrics` and says how
it is with `metrics.health` ([guide chapter 145](../../guide/145-metrics.md)). Its own
client then asks it, as a supervisor and Prometheus would.

---

## Key Concepts Demonstrated

1. **Metrics shared by every actor**: the counter, the histogram and the gauge are module
   `val`s. Each connection of the server is served in an actor of its own, and all of them
   update the same values, which live in the VM.
2. **Labels**: `demo_requests_total` counts the requests by route, `labels(["/hello"])`.
3. **A timer**: `LATENCY.start_timer()` ... `stop()` observes the time of each request in
   seconds.
4. **Readiness**: the store says it is not ready while it loads; `/readyz` answers `503`, then
   `200` once it is.
5. **Liveness**: `set_live(false, ...)` turns `/livez` to `503`, for a supervisor to restart the
   service.
6. **The VM's metrics**: `metrics.register_vm()` adds the heaps, collections, actors and
   mailboxes of `lang.vm`, read again at each scrape.
7. **The text format**: `/metrics` answers what Prometheus scrapes, with its content type.

The latency buckets depend on the machine: some counts may differ from one run to the next.

---

## Building and Running

This demo is a package of the demos workspace (see [the demos README](../README.md#running-the-demos)).
With the Koloq environment initialized, from this directory:

```bash
koloq run
```
