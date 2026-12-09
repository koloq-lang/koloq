/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* timespan.h -- a duration written as systemd.time(7) writes one: "55s", "2h",
 * "5day 20s", "1h 30min", "1.5h", "500ms".
 *
 * The descriptors of actors (`.actor`, runtime.toml) write their times so; the standard
 * library's `time.span` and `time.Duration.parse` read the same grammar, and both are tested
 * on one set of cases (tests/lang/modules/time/data/spans.txt).
 *
 * A duration is one or more `<number><unit>`, with or without blanks between them and
 * between a number and its unit; a number is digits with an optional fraction. The units,
 * case-sensitive: `nsec` `ns`; `usec` `us` `µs` `μs`; `msec` `ms`; `seconds` `second` `sec`
 * `s`; `minutes` `minute` `min` `m`; `hours` `hour` `hr` `h`; `days` `day` `d`; `weeks`
 * `week` `w`; `months` `month` `M` (30.44 days); `years` `year` `y` (365.25 days). Refused,
 * where systemd accepts them: a number without a unit (systemd reads seconds), and
 * `infinity`. Refused too: an empty text, a sign, and a duration past what an int64 of
 * nanoseconds holds (some 292 years).
 */
#ifndef KQVM_TIMESPAN_H
#define KQVM_TIMESPAN_H

#include <stddef.h>
#include <stdint.h>

/* The duration `text` (`len` bytes, not NUL-terminated) in nanoseconds: 1 and `*out_ns`
 * set, or 0 when the text is no duration. */
int kqvm_timespan_parse_ns(const char* text, size_t len, int64_t* out_ns);

#endif
