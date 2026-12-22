# 145. `metrics`

`metrics` gives a program its counters, gauges and histograms, and writes them in the text
format a supervision tool reads: the Prometheus text exposition format, version 0.0.4, which
Prometheus, VictoriaMetrics, Grafana Agent and the OpenTelemetry Collector scrape. Its
sub-module `metrics.health` adds the liveness and readiness probes, and serves them over HTTP
with the metrics.

```koloq
import metrics
import metrics.health as health
```

## 145.1 One store for every actor

Actors share no mutable state ([39.7](39-actor-classes.md#397-module-globals)), and the
handlers of a `net.http.Server` each run in an actor of their own. A counter object would
belong to one heap. So the values of `metrics` live in the VM, outside every heap. A
`Counter`, a `Gauge` or a `Histogram` is a struct of two numbers that names one of them.
Held in a module `val`, it is plain data that every actor reads. Each actor updates the
same value, without a message, and no update is lost.

```koloq no-check
val REQUESTS : struct metrics.Counter = metrics.counter("http_requests_total", "Requests served.")

actor class Handler extends Actor {
    fn handle() {
        REQUESTS.inc()                   // the same counter, from every actor
    }
}
```

A struct can also be passed in a message, and given to a function. Making a metric twice
with the same name, kind, labels and bounds gives the same metric: an actor may make its own
instead of reading a global.

## 145.2 Counters, gauges, histograms

```koloq no-check
metrics.counter(name, help) -> struct Counter          // only goes up
metrics.gauge(name, help) -> struct Gauge              // goes up and down
metrics.histogram(name, help, bounds) -> struct Histogram
metrics.DEFAULT_BUCKETS[:]                             // 5 ms to 10 s, for durations (a module array: sliced)
```

```koloq
val served : struct metrics.Counter = metrics.counter("jobs_total", "Jobs done.")
served.inc()
served.add(2.0)                          // a negative number throws MetricsException

val queue : struct metrics.Gauge = metrics.gauge("queue_length", "Jobs waiting.")
queue.set(10.0)
queue.inc()
queue.dec()
queue.add(-3.0)

val latency : struct metrics.Histogram = metrics.histogram("job_seconds", "Time of a job.", metrics.DEFAULT_BUCKETS[:])
latency.observe(0.042)
val t : struct metrics.Timer = latency.start_timer()
// ... the work ...
val seconds : float64 = t.stop()          // observed, in seconds

io.println("{served.value()} jobs, {queue.value()} waiting, {latency.count()} timed")
```

A histogram counts each value in the first bucket whose bound it is not over; a last bucket,
`+Inf`, takes the rest. The bounds are increasing numbers, fixed when the histogram is made.

**Names.** A metric name is letters, digits, `_` and `:`, not a digit first; a label name is
letters, digits and `_`, not `__` first. By custom, a counter ends in `_total` and a metric
in its unit (`_seconds`, `_bytes`). A name the format refuses throws `MetricsException`, as
does a name already made with another kind, other labels or other bounds.

## 145.3 Labels

A metric `_with` labels has one series per set of values. `labels` gives the series of one
set, made at its first use:

```koloq
val responses : struct metrics.Counter = metrics.counter_with("responses_total", "Answers by code.", ["code"])
responses.labels(["200"]).inc()
responses.labels(["503"]).inc()

val sizes : struct metrics.Histogram = metrics.histogram_with("answer_bytes", "Answer sizes.", [1024.0, 65536.0], ["route"])
sizes.labels(["/search"]).observe(2048.0)
```

`gauge_with` is the same for a gauge. A metric with labels is updated only through `labels`:
`responses.inc()` throws. Each set of values is a series held until the end of the program,
so a label takes few values (a status code, a route), never one per user or per request.
The store holds 4096 metrics and 65536 series; past them, `MetricsException`.

## 145.4 The text

`metrics.text()` writes every metric, in the order it was made: its `# HELP` and `# TYPE`
lines, then one line per series. A histogram gives its buckets cumulated, then its sum and
its count:

```text
# HELP job_seconds Time of a job.
# TYPE job_seconds histogram
job_seconds_bucket{le="0.005"} 0
...
job_seconds_bucket{le="+Inf"} 2
job_seconds_sum 0.0421
job_seconds_count 2
# HELP responses_total Answers by code.
# TYPE responses_total counter
responses_total{code="200"} 1
responses_total{code="503"} 1
```

```koloq
val exposition : string = metrics.text()
io.println("{exposition.len() > 0}")
```

**The VM's metrics.** `metrics.register_vm()` adds those of [`lang.vm`](144-lang.vm.md), read
again at each `text()`: `koloq_vm_heap_size_bytes` and `koloq_vm_heap_used_bytes`,
`koloq_vm_gc_total`, `koloq_vm_gc_seconds_total` and `koloq_vm_gc_pause_max_seconds`,
`koloq_vm_actors`, `koloq_vm_heaps_held`, `koloq_vm_mailbox_messages` and
`koloq_vm_mailbox_max_messages`; then the counters of the links to other nodes, from the
start of the process: `koloq_vm_link_messages_sent_total`,
`koloq_vm_link_messages_received_total`, `koloq_vm_link_refusals_total` (one series per
`reason`: `right`, `expired`, `mailbox_full`, `unknown_method`, `too_large`, `unreadable`,
`stale`, `frozen_full`), `koloq_vm_link_expired_dropped_total`,
`koloq_vm_link_late_dropped_total`, `koloq_vm_link_opened_total` and
`koloq_vm_link_lost_total`. Called again, it changes nothing.

```koloq
metrics.register_vm()
io.println("{metrics.text().contains("koloq_vm_heap_used_bytes")}")   // true
```

Over HTTP, it is answered with `Content-Type: metrics.CONTENT_TYPE`
(`text/plain; version=0.0.4; charset=utf-8`). `metrics.health.mount` (145.6) does that.

## 145.5 Health

A supervisor asks two questions. Kubernetes, systemd watchdogs and load balancers all ask them:

- **Liveness**: is the program alive? If not, restart it.
- **Readiness**: is it ready to serve? If not, send it no traffic yet.

Each part of the program says its own state when it changes. The states live in the VM, as
the metrics do: an actor sets them, and the server's actors read them.

```koloq
health.set_ready("db", false, "connecting to the primary")
health.set_ready("cache", true)
io.println(health.report())               // ready cache / not ready db: connecting to the primary
io.println("{health.is_ready()}")         // false: one component is not ready
health.set_ready("db", true)

io.println("{health.is_live()}")          // true until set_live(false, ...)
```

```koloq no-check
health.set_ready(component, ready, reason = "")   // the last state set holds
health.set_live(live, reason = "")                // false: broken past repair
health.is_ready() -> bool                         // every component ready; true with none
health.is_live() -> bool
health.readiness() -> array<struct Check>         // { component, ok, reason }, in order
health.report() -> string                         // one line per component
```

A component declared once counts until the end of the program. With none declared, the
program is ready.

## 145.6 Serving the probes

`health.mount(server, prefix = "")` adds three routes to a `net.http.Server`, before its
`listen`:

| Route | Answer |
|---|---|
| `GET <prefix>/livez` | `200 ok`; after `set_live(false, reason)`, `503 not live: <reason>` |
| `GET <prefix>/readyz` | `200 ready` and the report; `503` and the report while a component is not ready |
| `GET <prefix>/metrics` | `200` and `metrics.text()`, with `metrics.CONTENT_TYPE` |

Every answer says `Cache-Control: no-store`.

```koloq no-check
var server : net.http.Server = net.http.Server()
server.route(net.http.Method.GET, "/", home)
health.mount(server)                      // or health.mount(server, "/_"): /_/livez, ...
server.listen("0.0.0.0:8080")
```

A Prometheus that scrapes it:

```yaml
scrape_configs:
  - job_name: my-service
    static_configs:
      - targets: ["host:8080"]
```

And a Kubernetes container that is probed:

```yaml
livenessProbe:  { httpGet: { path: /livez,  port: 8080 } }
readinessProbe: { httpGet: { path: /readyz, port: 8080 } }
```

## Example Demonstrator

A fully runnable program, built and run with `koloq run`, demonstrates this module end to
end: an HTTP server that counts and times its requests, adds the VM's metrics, says when it is
ready, and is probed by its own client.

- [`src/main.kq`](../demo/metrics/src/main.kq)
- [`README.md`](../demo/metrics/README.md)

---

Continue to the appendices, from [Appendix A](appendix-a-grammar.md).
