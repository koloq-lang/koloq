# 77. `datetime`

`datetime` provides calendar dates and times: civil dates, wall-clock times, zoned
calendar instants, time zones, and ISO-8601 formatting/parsing — built above
[`time`](76-time.md)'s `WallTime`.

```koloq
import datetime
import time
```

## 77.1 `Date`

```koloq
var d : datetime.Date = datetime.Date(2024, 3, 15)
io.println(d.to_iso8601())        // 2024-03-15
```

```koloq no-check
datetime.Date.is_valid(year, month, day) -> bool
fn year() -> int32 / month() -> enum Month / day() -> int32
fn weekday() -> enum Weekday
fn day_of_year() -> int32
fn is_leap_year() -> bool
fn compare(other: Date) -> enum Ordering
fn to_iso8601() -> string
static fn parse_iso8601(s: string) -> Date
```

`Weekday` runs from `MONDAY` (1) to `SUNDAY` (7), as ISO 8601 counts, and `Month` from
`JANUARY` (1) to `DECEMBER` (12). A `Date` is `Comparable` and `Equatable`
([138.12](138-interfaces.md#13812-the-interfaces-of-the-kernel)): `<`, `>`, `<=`, `>=`, `==` and
`!=` compare two dates, and `d2 - d1` is the `time.Duration` between them.

`Period` (calendar duration in years/months/days, not a fixed span like `time.Duration`)
adds to a `Date`:

```koloq
var p : datetime.Period = datetime.Period(0, 1, 0)   // +1 month, calendar-aware
var next : datetime.Date = d + p
io.println(next.to_iso8601())                        // 2024-04-15
io.println("{next > d} {d.weekday()}")              // true FRIDAY
```

A `Period` has `years()`, `months()` and `days()`, and two periods add and subtract
(`+`, `-`); `date - period` goes back.

## 77.2 `Time`

A wall-clock time of day, independent of any date:

```koloq
var t : datetime.Time = datetime.Time(14, 30, 0, 0)
```

```koloq no-check
datetime.Time.is_valid(hour, minute, second, micro) -> bool
fn hour() -> int32 / minute() -> int32 / second() -> int32 / micro() -> int32
fn compare(other: Time) -> enum Ordering
fn to_iso8601() -> string
static fn parse_iso8601(s: string) -> Time
```

A `Time` compares as a `Date` does (`<`, `>`, `<=`, `>=`, `==`, `!=`).

## 77.3 `TimeZone`

```koloq no-check
datetime.TimeZone.utc() -> TimeZone
datetime.TimeZone.local() -> TimeZone
datetime.TimeZone(offset: time.Duration, name: string)   // a fixed custom offset
static fn named(name: string) -> TimeZone                // an IANA zone, e.g. "Europe/Paris"

fn offset() -> time.Duration                       // a convenience snapshot as of now
fn offset_at(at: time.WallTime) -> time.Duration   // the offset AT that instant (DST-aware for a named zone)
fn name() -> string
fn is_named() -> bool
```

```koloq
var paris : datetime.TimeZone = datetime.TimeZone.named("Europe/Paris")
var winter : time.WallTime = time.WallTime.from_nanos(1700000000000000000, 0)
var summer : time.WallTime = time.WallTime.from_nanos(1720000000000000000, 0)
io.println("{paris.offset_at(winter).as_nanos() / 1000000000}")   // 3600  (CET, UTC+1)
io.println("{paris.offset_at(summer).as_nanos() / 1000000000}")   // 7200  (CEST, UTC+2)
```

`named(name)` throws `DateTimeException` if `name` is not a zone the system's IANA
database (tzdata) recognizes. A fixed-offset zone's `offset_at` ignores its argument
and always returns the same constant — only a named zone's offset depends on `at`.

Under a host that serves the resources (a cluster, [126.3](126-resources.md#1263-where-they-are-found)),
the zones come from the `tzdata.dat` the host serves as `datetime`'s resource, never from
the system's database: every machine answers from the same IANA release.

`local()` is the **zone the system names**, so that the local time follows daylight saving
time: `TZ` when it names an IANA zone (`Europe/Paris`, `:Europe/Paris`, or the path of a zone
file), else, without `TZ`, under Windows the system's zone translated to its IANA name (CLDR's
`windowsZones`: `Romance Standard Time` is `Europe/Paris`), elsewhere the zone `/etc/localtime`
links to. When the system names none -- a `TZ` that is a POSIX rule (`CET-1CEST`), a Windows
zone without an IANA name, an actor whose mask refuses `SYSTEM` ([88.5](88-lang.actor.md#885-limited-actors)) -- it is the offset of
the moment, a fixed zone named `local`:

```koloq
var here : datetime.TimeZone = datetime.TimeZone.local()
io.println("{here.name()} {here.is_named()}")   // Europe/Paris true, or local false
```

## 77.4 `DateTime` — a Zoned Calendar Instant

```koloq
var now : datetime.DateTime = datetime.DateTime.now()
var dt : datetime.DateTime = datetime.DateTime(d, t, datetime.TimeZone.utc())
```

```koloq no-check
static fn now() -> DateTime                       // the current instant, in the local zone
fn date() -> Date / time() -> Time / zone() -> TimeZone
fn in_zone(zone: TimeZone) -> DateTime            // reproject to another zone
fn to_walltime() -> time.WallTime
static fn from_walltime(w: time.WallTime, zone: TimeZone) -> DateTime
fn compare(other: DateTime) -> enum Ordering
fn to_iso8601() -> string
static fn parse_iso8601(s: string) -> DateTime    // also accepts a trailing "Z" for UTC
fn format(pattern: string) -> string              // strftime-style, see §77.6
static fn parse(s: string, pattern: string) -> DateTime
```

A `DateTime` compares as a `Date` does, by instant; `dt + duration`, `dt - duration`,
`dt + period` and `dt - period` move it, and `dt2 - dt1` is the `time.Duration` between two.

In a named zone, a local time is not always one instant. One the clocks **jump over**, when
daylight saving time begins, is **moved forward by the length of the jump**; one they **go
back over**, when it ends, is its **first occurrence**:

```koloq
var paris : datetime.TimeZone = datetime.TimeZone.named("Europe/Paris")
var jumped : datetime.DateTime = datetime.DateTime(datetime.Date(2026, 3, 29), datetime.Time(2, 30, 0, 0), paris)
io.println(jumped.in_zone(paris).to_iso8601())    // 2026-03-29T03:30:00+02:00
var twice : datetime.DateTime = datetime.DateTime(datetime.Date(2026, 10, 25), datetime.Time(2, 30, 0, 0), paris)
io.println(twice.in_zone(paris).to_iso8601())     // 2026-10-25T02:30:00+02:00, not +01:00
```

```koloq
io.println(dt.to_iso8601())                          // "2024-03-15T14:30:00+00:00"
io.println(dt.format("%Y-%m-%d %H:%M:%S"))            // "2024-03-15 14:30:00"
var parsed : datetime.DateTime = datetime.DateTime.parse("2024-03-15 14:30:00", "%Y-%m-%d %H:%M:%S")
```

## 77.5 Instants and Calendar Events

`datetime.instant` reads an instant as systemd.time(7) writes one and gives milliseconds
since 1970 (UTC), what `Actor.scheduleAt` takes. A `CalendarEvent` names recurring
instants, and `next_after` gives the next one after an instant (`-1` when there is none).

```koloq no-check
datetime.instant(text: string) -> int64                     // throws DateTimeException
datetime.CalendarEvent.parse(text: string) -> CalendarEvent // throws DateTimeException
fn next_after(at_ms: int64) -> int64                        // -1: no further instant
fn to_string() -> string                                    // the normalized form
```

An instant is `now`, `@<seconds>`, a duration from now (`+3h`, `-3h`, `3h ago`, `3h left`),
or a date and a time with an optional weekday before them and an optional zone after:
`2026-12-01 09:00`, `today`, `tomorrow 09:00`, `Tue 2026-12-01 09:00:00 UTC`,
`2026-12-01 09:00 Europe/Paris`, `2026-12-01 09:00 +01:00`. RFC 3339 is read too
(`2026-12-01T09:00:00Z`). Without a zone, the local one applies.

```koloq
io.println("{datetime.instant("2026-12-01 09:00:00 UTC")}")          // 1796115600000
io.println("{datetime.instant("2026-12-01T09:00:00+01:00")}")        // 1796112000000
io.println("{datetime.instant("@1764576000.25")}")                   // 1764576000250
```

A calendar event is `[weekdays] [year-month-day] [hour:minute[:second]] [zone]`; each
component a value, a list `a,b`, a range `a..b`, a repetition `a/step`, or `*`; a `~`
before the day counts from the end of the month (`*-02~01`, the last day of February).
`minutely`, `hourly`, `daily`, `weekly`, `monthly`, `yearly`, `quarterly` and
`semiannually` are its shorthands.

```koloq
var e : datetime.CalendarEvent = datetime.CalendarEvent.parse("Mon..Fri 08:00 UTC")
io.println(e.to_string())                                    // Mon..Fri *-*-* 08:00:00 UTC
var after : int64 = datetime.instant("2026-11-20 00:00 UTC")  // a Friday
io.println("{e.next_after(after)}")                          // 1795161600000, Fri 08:00
io.println(datetime.CalendarEvent.parse("*-*-01 00:00 UTC").to_string())   // *-*-01 00:00:00 UTC
io.println("{datetime.CalendarEvent.parse("*-02-30 UTC").next_after(after)}")  // -1
```

Around a change of offset, an event follows `DateTime` (77.4): a time the clocks jump over
comes moved forward by the jump (a daily `02:30` comes at 03:30 that day, not skipped), a time
they go back over comes once, at its first occurrence (a daily `02:30` does not run twice; an
event that names every hour comes once in the hour repeated). `next_after` gives the earliest
instant so named: no instant of the event is skipped.

```koloq
var daily : datetime.CalendarEvent = datetime.CalendarEvent.parse("*-*-* 02:30 Europe/Paris")
var paris : datetime.TimeZone = datetime.TimeZone.named("Europe/Paris")
var next : int64 = daily.next_after(datetime.instant("2026-03-28T12:00:00Z"))
io.println(datetime.DateTime.from_walltime(time.WallTime.from_nanos(next * 1000000, 0), paris).to_iso8601())
// 2026-03-29T03:30:00+02:00
```

A timer at the next instant of an event is armed again in `onTimer` ([43.3](43-lifecycle-timers.md#433-timer-api)).

## 77.6 Limitations

- **`format`/`parse` support only `%Y %m %d %H %M %S %f` and `%%`** — not the full
  strftime table (no `%B`/`%A`/`%b`/`%a`/`%z`/`%j`/`%y`/`%p`, ...). `parse` additionally
  assumes a **fixed width** per code (`%Y` = 4 digits, `%m`/`%d`/`%H`/`%M`/`%S` = 2
  digits, `%f` = 6 digits), unlike Python's variable-width `strptime` scanning.
- **`to_iso8601()` only zero-pads the year to 4 digits within `[0, 9999]`.** A proleptic
  year outside that range (negative, or beyond 9999) falls back to a plain decimal
  string, since ISO-8601 does not standardize one extended-year representation.
- **What Koloq leaves out of systemd.time(7).** A second of a calendar event is whole (no
  fraction); a duration needs its unit (systemd reads a bare number as seconds).
- **`parse_iso8601` accepts a trailing `Z` for UTC, but `to_iso8601()` never emits
  one** — it always writes `+00:00` for UTC. Parsing is a superset of what formatting
  produces, by design, not a round-trip bug.


---

## Example Demonstrator

A complete, runnable demonstrator program is available in [`doc/lang/demo/datetime/`](../demo/datetime/):
- [`main.kq`](../demo/datetime/src/main.kq)
- [`README.md`](../demo/datetime/README.md)

---

This closes Part XVII. Continue to Part XVIII, [`net`](78-net.md).
