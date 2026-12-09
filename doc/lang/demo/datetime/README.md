# Koloq Standard Library Demo: `datetime`

This demonstration highlights the **`datetime`** standard library module in Koloq, providing civil dates, civil times, IANA timezone conversions, leap-year calculations, and date validation.

---

## Features Covered

1. **Civil Date (`Date`)**:
   - Creating dates with `datetime.Date(year, month, day)`.
   - Leap year verification via `is_leap_year()`.
   - Day of year computation via `day_of_year()`.
   - Date arithmetic with a `datetime.Period` (`date + Period(0, 1, 0)` adds a month).
2. **Civil Time (`Time`)**:
   - Creating wall-clock times with `datetime.Time(hour, minute, second, microsecond)`.
   - Extracting individual components (`hour()`, `minute()`, `second()`).
3. **World Clocks & IANA Time Zones (`DateTime` & `TimeZone`)**:
   - The current instant as a `DateTime`, in a given zone: `DateTime.from_walltime(time.now(), zone)`.
   - Time zones by name or UTC: `TimeZone.named("Europe/Paris")`, `TimeZone.named("America/New_York")`, `TimeZone.named("Asia/Tokyo")`, `TimeZone.utc()`.
   - ISO-8601 formatting with offsets via `to_iso8601()`.
4. **Calendar Validation**:
   - Checking valid calendar combinations using `Date.is_valid(year, month, day)`.

---

## Building and Running

This demo is a package of the demos workspace (see [the demos README](../README.md#running-the-demos)).
With the Koloq environment initialized, from this directory:

```bash
koloq run
```

or from `doc/lang/demo/`: `koloq run -p datetime_demo`. koloq builds the demo (and what it depends on)
into `doc/lang/demo/target/debug/`, then runs it.

