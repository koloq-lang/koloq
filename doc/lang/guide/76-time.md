# 76. `time`

`time` covers clocks, durations, and interval measurement — nanosecond-precision
instants and spans. Calendar handling (dates, time zones, ISO-8601 formatting/parsing)
belongs to [`datetime`](77-datetime.md), which consumes a `WallTime` from this module.

```koloq
import time
```

## 76.1 `Duration` — a Span of Time

```koloq no-check
time.Duration.from_nanos(ns: int64) -> Duration
time.Duration.from_micros(us: int64) -> Duration
time.Duration.from_millis(ms: int64) -> Duration
time.Duration.from_seconds(s: int64) -> Duration

fn as_nanos() -> int64 / as_millis() -> int64 / as_seconds() -> float64
```

`Duration` overloads `+`, `-`, `<`, `>` and `==`; `<=`, `>=` and `!=` come from them
([34.7](34-operator-overloading.md#347-comparisons-derived-from--and-)). It is `Comparable` and
`Equatable` ([138.12](138-interfaces.md#13812-the-interfaces-of-the-kernel)):

```koloq
var d : time.Duration = time.Duration.from_seconds(5) + time.Duration.from_millis(500)
io.println("{d.as_millis()}")   // 5500
if d > time.Duration.from_seconds(1) { io.println("more than a second") }
```

## 76.2 `Instant` — Measuring an Interval

A point on the **monotonic** clock (never goes backwards) — for measuring elapsed time,
never for wall-clock display. Kept deliberately distinct from `WallTime` (below) so an
instant and a wall-clock reading can never be accidentally mixed:

```koloq
var start : time.Instant = time.monotonic()
// ... do work ...
var d : time.Duration = start.elapsed()

var t0 : time.Instant = time.monotonic()
var t1 : time.Instant = time.monotonic()
var gap : time.Duration = t1.since(t0)
```

`time.Instant.from_nanos(ns)` builds an instant from a raw monotonic reading.

## 76.3 `WallTime` — a Point on the Calendar Clock

The wall clock, with its UTC offset — this is what `now()` returns and what
[`datetime`](77-datetime.md) builds calendar dates from:

```koloq
var now : time.WallTime = time.now()
```

```koloq no-check
fn since_epoch() -> Duration     // time since 1970-01-01T00:00:00Z
fn utc_offset() -> Duration      // local UTC offset at that instant
fn since(earlier: WallTime) -> Duration
```

`time.WallTime.from_nanos(epoch_nanos, offset_nanos)` builds one from nanoseconds since the
epoch (UTC) and a UTC offset in nanoseconds (positive east of UTC).

## 76.4 Sleeping

```koloq
time.sleep(time.Duration.from_millis(500))
```

## 76.5 `Deadline` — a Point to Finish By

A `Deadline` is passed **explicitly** down a call chain so each layer can bound
its own waits and stop once time is up. It is the cooperative alternative to an
ambient cancellation object (which the actor runtime has no way to enforce).

```koloq no-check
time.Deadline.after(span: Duration) -> Deadline   // now + span
time.Deadline.at(instant: Instant) -> Deadline

fn expired() -> bool
fn remaining() -> Duration          // clamped to zero once passed, never negative
fn remaining_millis() -> int64      // the form net.socket.set_timeout / all_responses(…, ms) want
fn instant() -> Instant
```

```koloq
import net
import net.addr

class BudgetExhausted extends Exception {
    fn init() { super.init() }
}

fn fetch_all(addrs : array<struct net.addr.SocketAddr, 0>, dl : time.Deadline) {
    for var a in addrs {
        if dl.expired() { throw BudgetExhausted() }
        // each connection gets only the time still left on the shared budget
        var conn : net.TcpStream = net.TcpStream.connect(a, dl.remaining())
        // ... read the response ...
    }
}

var addrs : array<struct net.addr.SocketAddr, 0> = []   // the servers to query
fetch_all(addrs, time.Deadline.after(time.Duration.from_seconds(2)))
```

**Cooperative only** — a `Deadline` carries no signal; it never interrupts a
blocked syscall or a running loop. Callers test it at their own suspension
points.

## 76.6 Writing a Duration

`time.span` and `time.Duration.parse` read a duration as systemd.time(7) writes one: one
or more numbers, each with its unit, blanks allowed between them, a fraction allowed
(`"1.5h"`). `span` gives milliseconds -- what a timer takes -- and `parse` a `Duration`,
to the nanosecond; `to_span` writes a `Duration` back in that form.

```koloq no-check
time.span(text: string) -> int64                 // milliseconds; throws TimeException
time.Duration.parse(text: string) -> Duration    // throws TimeException
fn to_span() -> string                           // "1h 30min", "0s"
```

```koloq
io.println("{time.span("5day 20s")}")                      // 432020000
io.println("{time.span("1h 30min")}")                      // 5400000
io.println(time.Duration.parse("90min").to_span())         // 1h 30min
io.println("{time.Duration.parse("250us").as_nanos()}")    // 250000
```

The units: `ns`, `us` (`µs`), `ms`, `s`, `min` (`m`), `h`, `d`, `w`, `M` (a month, 30.44
days) and `y` (a year, 365.25 days), each with its long names (`sec`, `seconds`,
`minutes`, `hr`, `hours`, `days`, `weeks`, `months`, `years`, ...). Case counts: `M` is a
month, `m` a minute. Unlike systemd, a number without a unit is refused, and so are
`infinity`, a sign and a duration beyond an `int64` of nanoseconds (some 292 years):

```koloq
try {
    _ = time.span("30")
} catch (e : time.TimeException) {
    io.println(e.message)   // not a duration: '30' (a number and its unit: "30s", "1h 30min")
}
```

The descriptors of actors write their times in the same form (`within = "1min"`,
[chapter 44](44-supervision-pools.md)), and the VM reads them with the same cases.

---

## Example Demonstrator

A complete, runnable demonstrator program is available in [`doc/lang/demo/time/`](../demo/time/):
- [`main.kq`](../demo/time/src/main.kq)
- [`README.md`](../demo/time/README.md)

---

Continue to [`datetime`](77-datetime.md).
