/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* timespan.c -- a duration written as systemd.time(7) writes one (timespan.h). */
#include "kqvm/timespan.h"

#include <string.h>

typedef struct {
    const char* name;
    uint64_t ns;
} kqvm_timespan_unit_t;

/* Every name of every unit; a name is matched whole, so `m` is no prefix of `ms`. */
static const kqvm_timespan_unit_t g_units[] = {
    {"nsec", 1ULL},
    {"ns", 1ULL},
    {"usec", 1000ULL},
    {"us", 1000ULL},
    {"\xC2\xB5s", 1000ULL}, /* MICRO SIGN */
    {"\xCE\xBCs", 1000ULL}, /* GREEK SMALL LETTER MU */
    {"msec", 1000000ULL},
    {"ms", 1000000ULL},
    {"seconds", 1000000000ULL},
    {"second", 1000000000ULL},
    {"sec", 1000000000ULL},
    {"s", 1000000000ULL},
    {"minutes", 60000000000ULL},
    {"minute", 60000000000ULL},
    {"min", 60000000000ULL},
    {"m", 60000000000ULL},
    {"hours", 3600000000000ULL},
    {"hour", 3600000000000ULL},
    {"hr", 3600000000000ULL},
    {"h", 3600000000000ULL},
    {"days", 86400000000000ULL},
    {"day", 86400000000000ULL},
    {"d", 86400000000000ULL},
    {"weeks", 604800000000000ULL},
    {"week", 604800000000000ULL},
    {"w", 604800000000000ULL},
    {"months", 2629800000000000ULL}, /* 30.44 days */
    {"month", 2629800000000000ULL},
    {"M", 2629800000000000ULL},
    {"years", 31557600000000000ULL}, /* 365.25 days */
    {"year", 31557600000000000ULL},
    {"y", 31557600000000000ULL},
};

static int kqvm_timespan_blank(char c) {
    return c == ' ' || c == '\t';
}

static int kqvm_timespan_digit(char c) {
    return c >= '0' && c <= '9';
}

/* A letter of a unit's name: ASCII letters, and the bytes of the two micro signs. */
static int kqvm_timespan_letter(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (unsigned char)c >= 0x80;
}

int kqvm_timespan_parse_ns(const char* text, size_t len, int64_t* out_ns) {
    const uint64_t limit = (uint64_t)INT64_MAX;
    uint64_t total = 0;
    size_t i = 0;
    int parts = 0;
    while (i < len && kqvm_timespan_blank(text[i])) {
        i++;
    }
    while (i < len) {
        /* the number: digits, then an optional fraction of up to 9 digits */
        uint64_t whole = 0;
        size_t digits = 0;
        while (i < len && kqvm_timespan_digit(text[i])) {
            if (whole > (limit - (uint64_t)(text[i] - '0')) / 10u) {
                return 0;
            }
            whole = whole * 10u + (uint64_t)(text[i] - '0');
            digits++;
            i++;
        }
        uint64_t frac = 0;
        uint64_t scale = 1;
        size_t frac_digits = 0;
        if (i < len && text[i] == '.') {
            i++;
            while (i < len && kqvm_timespan_digit(text[i])) {
                if (frac_digits < 9) {
                    frac = frac * 10u + (uint64_t)(text[i] - '0');
                    scale *= 10u;
                }
                frac_digits++;
                i++;
            }
            if (frac_digits == 0) {
                return 0;
            }
        }
        if (digits == 0 && frac_digits == 0) {
            return 0;
        }
        while (i < len && kqvm_timespan_blank(text[i])) {
            i++;
        }
        /* the unit, whole */
        size_t start = i;
        while (i < len && kqvm_timespan_letter(text[i])) {
            i++;
        }
        size_t name_len = i - start;
        uint64_t unit = 0;
        for (size_t u = 0; u < sizeof(g_units) / sizeof(g_units[0]); u++) {
            if (strlen(g_units[u].name) == name_len && memcmp(g_units[u].name, text + start, name_len) == 0) {
                unit = g_units[u].ns;
                break;
            }
        }
        if (unit == 0) {
            return 0; /* no unit, or a name no unit has */
        }
        if (whole > limit / unit) {
            return 0;
        }
        /* the fraction, below one unit: (unit / scale) * frac + (unit % scale) * frac / scale,
         * each product under 10^18 */
        uint64_t fraction = (unit / scale) * frac + ((unit % scale) * frac) / scale;
        if (whole * unit > limit - fraction) {
            return 0;
        }
        uint64_t part = whole * unit + fraction;
        if (part > limit - total) {
            return 0;
        }
        total += part;
        parts++;
        while (i < len && kqvm_timespan_blank(text[i])) {
            i++;
        }
    }
    if (parts == 0) {
        return 0;
    }
    *out_ns = (int64_t)total;
    return 1;
}
