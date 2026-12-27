# 144. `lang.vm`

`lang.vm` gives a program the measures of the VM it runs in: the size and the use of its
heaps, its collections and their pauses, its actors and the messages waiting in their
mailboxes. One call gives a snapshot of the whole program, for a health check, a log line
or an exporter of metrics, without `koloq-prof` (Appendix L).

```koloq
import lang.vm
```

[`lang.gc.stats()`](91-lang.gc.md) reads the calling actor's own heap, and
[`lang.actor.info_of`](88-lang.actor.md) one actor; `lang.vm` adds them up over the program.

## 144.1 A snapshot

```koloq no-check
lang.vm.metrics() -> struct VmMetrics   // the whole program
lang.vm.own() -> struct VmMetrics       // the calling actor's share

export struct VmMetrics {
    heap_size     : int64,    // bytes reserved for the heaps held
    heap_used     : int64,    // bytes of their objects, allocated and not freed yet
    gc_count      : int64,    // collections since the start, in every heap
    gc_time_total : float64,  // seconds they took, added up
    gc_pause_max  : float64,  // seconds of the longest one
    actors        : int32,    // actors alive, main aside
    heaps_held    : int32,    // actors whose heap is still held, main aside
    mailbox_total : int64,    // messages waiting in every mailbox
    mailbox_max   : int32,    // messages waiting in the longest one
    link_sent     : int64,    // messages and replies sent on the links to other nodes
    link_received : int64,    // and received
    link_refused_right          : int64,  // messages this node refused, by reason
    link_refused_expired        : int64,
    link_refused_mailbox_full   : int64,
    link_refused_unknown_method : int64,
    link_refused_too_large      : int64,
    link_refused_unreadable     : int64,
    link_refused_stale          : int64,
    link_refused_frozen_full    : int64,
    link_expired_dropped : int64,  // calls dropped, their delay ended before they ran
    link_late_dropped    : int64,  // messages dropped, older than one already taken
    link_opened   : int64,    // links opened
    link_lost     : int64     // links lost or closed
}
```

```koloq
var m : struct lang.vm.VmMetrics = lang.vm.metrics()
var used : int64 = m.heap_used * 100 / m.heap_size
io.println("heap {used}% of {m.heap_size / 1048576} MB, {m.actors} actors")
var longest_ms : float64 = m.gc_pause_max * 1000.0
io.println("{m.gc_count} collections, longest {longest_ms:.2f} ms")
if m.mailbox_max > 1000 {
    io.println("an actor falls behind: {m.mailbox_max} messages wait for it")
}
```

`own()` reads the calling actor alone, its share of `metrics()`: its heap, its collections
since it started, the messages waiting in its mailbox (`mailbox_max` is that same count);
`actors` and `heaps_held` are 1, the actor and the heap it holds. `main`, which `metrics()`
counts aside from the actors, reads its heap and its collections, and 0 for the actors, the
heaps held and the mailbox. It reads no other actor: an actor can call it at every message,
to say how far behind it is.

```koloq
var me : struct lang.vm.VmMetrics = lang.vm.own()
io.println("main: {me.heap_used} bytes used, {me.gc_count} collections")
```

## 144.2 What is counted

1. **The heaps** are those held when the snapshot is taken: `main`'s, and each actor's not
   given back yet. An actor stopped gives its heap back once its last message has ended
   ([`lang.actor.heaps_held`](88-lang.actor.md)); `heap_size` is the sum of the quotas
   (`kqvm --heap-size`, `kqc --heap-size`, an actor's `heap_size`), `heap_used` the bytes
   of the objects in them, as `lang.gc.stats().currently_used` counts them.
2. **A collection** is one stop of the heap it runs in, timed from its start to its end:
   a young collection that goes on into the mature and old generations counts once.
   `gc_count` and `gc_time_total` count from the start of the program, the collections of
   the actors stopped included: they never go down, and a rate is their difference
   between two snapshots.
3. **The actors** are those `lang.actor.list()` gives: spawned and not stopped, `main`
   aside.
4. **The mailboxes**: `mailbox_total` counts the messages waiting in every mailbox, those
   whose senders wait for room (`[mailbox] when_full = "wait"`) included, not the message
   an actor is running; `mailbox_max` the longest mailbox.
5. **The links** to other nodes ([`net.link`](141-net.link.md)) are the process's: the
   `link_` fields count from its start, the same whatever actor reads them, and are 0 in
   `own()` and in a program that never opened a link. `link_sent` counts the messages and
   replies handed to a link, `link_received` those received whole (a message refused as
   too large is not among them: it counts in `link_refused_too_large` alone); the eight
   `link_refused_` fields the messages this node refused, by the reason its refusal gave
   (the refusals it received fail the calls that wait for them). This VM does not send the
   refusal for an expired call yet: `link_refused_expired` stays 0, and a call whose delay
   ended before it ran counts in `link_expired_dropped`. `link_late_dropped` counts the
   messages older than one already taken from the same sender; `link_opened` the links
   opened, both handshakes done, and `link_lost` those lost or closed, each once. Their
   difference is the links open now.

## 144.3 The program's package and its names on the bus

A program built by `koloq build` knows the package it comes from, and the names its manifest
declares on the bus (`[[bus.actor]]`): `koloq` writes them into the program, and `lang.vm`
reads them back. A name is published only if it is declared.

```koloq no-check
lang.vm.package_name() -> string                  // "" without a package (kqc alone)
lang.vm.package_version() -> string
lang.vm.bus_names() -> array<BusName>             // sorted by name; empty without any

export struct BusName {
    name      : string,          // the name, without kam:: ("shop.carts")
    kind      : string,          // "single", "group", "on-demand", "private", "actor-pool"
    contracts : array<string>    // the actor interfaces its class implements, sorted
}
```

```koloq
io.println("{lang.vm.package_name()} {lang.vm.package_version()}")
for var n in lang.vm.bus_names() {
    var contracts : string = n.contracts.join(", ")
    io.println("{n.name} ({n.kind}): {contracts}")
}
```

With `name = "shop.carts"`, `class = "Holder"`, `kind = "group"` in the manifest of the
package `app` 0.3.1, and `Holder` implementing the actor interface `Store`, which extends
`Cart`, it prints `app 0.3.1` then `shop.carts (group): app.Cart, app.Store`. The package
is what the manifest says: the VM does not prove it.

What the manifest declares, `koloq build` checks against the code before anything runs. A
name `kind = "on-demand"` of a program without `[mesh]` names its `factory`, the function that
makes the actor of a key: one the package exports, `fn (key : string) -> <the class>` (for
`"actor-pool"`, `fn () -> <the class>`).

```koloq no-check
/# Makes the holder of a key. @param key The key. @returns The holder. #/
export fn new_holder(key : string) -> Holder {
    return spawn<Holder>()
}
```

A factory the package does not have, does not export, or of another signature is refused
with `KAM-E102`, the package, the name and the signature expected in the message:

```text
error[KAM-E102]: koloq.toml:13: [[bus.actor]] name = "shop.sessions": factory: new_holder is a function the package app does not export, expected export fn (string) -> app.Holder
```

## 144.4 Limitations

- Each actor is read in turn, under its own lock, while the others run: the figures are
  statistics, not one instant of the whole program.
- A snapshot walks every actor: cheap enough for a periodic check (every second), not for
  every message.
- `lang.vm` is of the class `process` of an actor's mask, as `lang.gc`: an actor limited by
  `lang.actor.spawn_limited` that refuses it cannot read the program's metrics.

## Example Demonstrator

A complete, runnable demonstrator program is available in [`doc/lang/demo/vm_metrics/`](../demo/vm_metrics/):
- [`main.kq`](../demo/vm_metrics/src/main.kq)
- [`README.md`](../demo/vm_metrics/README.md)

---

Continue to [`metrics`](145-metrics.md).
