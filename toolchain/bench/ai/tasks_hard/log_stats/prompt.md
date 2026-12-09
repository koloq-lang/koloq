Write a Koloq program that summarises a log read from standard input, one entry per line, until the end of the input (no line is empty).

A valid line is `TIMESTAMP [LEVEL] MESSAGE`: TIMESTAMP is an ISO 8601 date and time with seconds and a zone, `2026-03-04T10:15:00Z` or `2026-03-04T12:15:00+02:00` (a real date and time: `2026-02-30T…` is not one); LEVEL is one or more upper-case letters; one space separates the three parts, and MESSAGE is anything, possibly empty. Any other line is malformed. The lines are not in time order.

Print:
- for each level, in alphabetical order, `LEVEL: N` (its number of valid lines);
- `malformed: M`;
- `span: D HH:MM:SS`, the time between the earliest and the latest valid entry, in days, hours, minutes and seconds (`span: 0 00:00:00` with one valid line);
- `busiest hour: YYYY-MM-DDTHH (N)`, the hour, in UTC, holding the most valid entries, the earliest such hour on a tie.

When no line is valid, print only `malformed: M`.
