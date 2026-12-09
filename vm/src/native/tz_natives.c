/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* `datetime`/`tz` (3 ids, `0x1801`-`0x1803`; `0x1803` is
 * tz_data_status): IANA named-timezone
 * support (`TimeZone.named`, DST-aware `offset_at`), reading TZif files
 * directly (a small, self-contained RFC 8536 parser).
 *
 * Where the zones come from. The
 * HOST's own system tzdata whenever one of KQVM_TZ_SEARCH_DIRS exists --
 * how virtually every POSIX C program gets it, macOS and Linux
 * included. Where none exists (Windows), the database the
 * standard library ships, KOLOQ_STD_LIB/resources/datetime/tzdata.dat (include/kqvm/tz_data.h,
 * written by tools/gen_tzdata.py from the `tzdata` PyPI package). Never a
 * mix.
 *
 * Zone directory search order: the usual POSIX list (the table below,
 * /usr/share/zoneinfo first, then /usr/lib, /usr/share/lib and /etc),
 * the directories tz-aware runtimes search by default
 * -- the first candidate directory containing the named zone's own
 * file wins, without needing a `TZDIR`-style
 * search-path override (unexercised by any real conformance
 * program, no evidence a real deployment target needs it here).
 *
 * Parses ONLY what `offset_at` actually needs: the transition-time
 * array, each transition's own UTC offset (`ttinfo.utoff`), and the V2+
 * footer's POSIX TZ rule -- never the abbreviation strings, leap-second
 * table, or std/UT indicators, all skipped over by their own documented
 * byte counts (RFC 8536's own header, section 3.1) rather than parsed.
 * Always uses the V2+ 64-bit data block (every version-'2'/'3' TZif
 * file carries one after its own legacy 32-bit V1 block); a bare
 * V1-only file (version byte 0x00, vanishingly rare) falls back to the
 * 32-bit block directly, sign-extended, with no footer.
 *
 * The footer rule (RFC 8536 section 3.3) decides every instant at or
 * after the LAST listed transition, as zoneinfo does. Without it, the
 * last transition's offset would be reused, wrong past ~2037 on a "fat"
 * system file; and tzdata.dat cannot do without it: its
 * files are "slim", their transitions stop at the last rule CHANGE
 * (Europe/Paris: 1996), and every later DST switch comes from the rule.
 */
#include "kqvm/native.h"

#if KQVM_ENABLE_TZ
#include "kqvm/opcode.h"
#include "kqvm/pal.h"
#include "kqvm/tz_data.h"
#include "kqvm/names.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define KQVM_NATIVE_ID_TZ_LOAD 0x1801u
#define KQVM_NATIVE_ID_TZ_OFFSET_AT 0x1802u
#define KQVM_NATIVE_ID_TZ_DATA_STATUS 0x1803u
#define KQVM_NATIVE_ID_TZ_LOCAL_NAME 0x1804u

static const char* const KQVM_TZ_SEARCH_DIRS[] = {
    "/usr/share/zoneinfo",
    "/usr/lib/zoneinfo",
    "/usr/share/lib/zoneinfo",
    "/etc/zoneinfo",
};
#define KQVM_TZ_SEARCH_DIRS_LEN (sizeof(KQVM_TZ_SEARCH_DIRS) / sizeof(KQVM_TZ_SEARCH_DIRS[0]))

/* One date of a POSIX TZ rule (RFC 8536 section 3.3.1): `Jn` (1-365, Feb 29
 * never counted), `n` (0-365, Feb 29 counted) or `Mm.w.d` (day d -- 0 is
 * Sunday -- of week w of month m, 5 meaning the last). `time` is seconds
 * after local midnight, -167h..167h per the RFC's extension. */
typedef struct {
    char kind; /* 'J', 'n' or 'M' */
    int32_t n;
    int32_t month, week, wday;
    int32_t time;
} kqvm_tz_date_rule_t;

/* The TZif footer's rule, e.g. "CET-1CEST,M3.5.0,M10.5.0/3": what applies
 * AFTER the last explicit transition. Slim files (the tzdata package's,
 * hence tzdata.dat's) stop their transitions at the last rule CHANGE --
 * Europe/Paris at 1996 -- so every later DST switch comes from here. */
typedef struct {
    int32_t std_utoff; /* seconds east of UTC */
    int32_t dst_utoff;
    int has_dst;
    kqvm_tz_date_rule_t start, end;
} kqvm_tz_rule_t;

typedef struct {
    int64_t* trans_times; /* ascending */
    uint8_t* trans_types; /* one per transition, index into ttinfo_utoff */
    uint32_t trans_count;
    int32_t* ttinfo_utoff; /* seconds east of UTC, one per type */
    uint32_t ttinfo_count;
    int32_t before_utoff; /* before the first transition: see kqvm_tz_parse_data_block */
    kqvm_tz_rule_t rule;
    int has_rule; /* a V2+ footer was present and parsed */
} kqvm_tz_zone_t;

static void kqvm_tz_zone_free(kqvm_tz_zone_t* z) {
    free(z->trans_times);
    free(z->trans_types);
    free(z->ttinfo_utoff);
    z->trans_times = NULL;
    z->trans_types = NULL;
    z->ttinfo_utoff = NULL;
    z->trans_count = 0;
    z->ttinfo_count = 0;
}

static uint32_t kqvm_tz_read_u32be(const uint8_t* p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static int32_t kqvm_tz_read_i32be(const uint8_t* p) {
    return (int32_t)kqvm_tz_read_u32be(p);
}

static int64_t kqvm_tz_read_i64be(const uint8_t* p) {
    uint64_t v = 0;
    for (int i = 0; i < 8; i++) {
        v = (v << 8) | (uint64_t)p[i];
    }
    return (int64_t)v;
}

/* One TZif header (RFC 8536 section 3.1): "TZif" + version + 15
 * reserved bytes + six big-endian uint32 counts = 44 bytes total.
 */
typedef struct {
    uint8_t version;
    uint32_t isutcnt, isstdcnt, leapcnt, timecnt, typecnt, charcnt;
} kqvm_tz_header_t;

static int kqvm_tz_parse_header(const uint8_t* p, size_t len, kqvm_tz_header_t* h) {
    if (len < 44 || memcmp(p, "TZif", 4) != 0) {
        return 0;
    }
    h->version = p[4];
    h->isutcnt = kqvm_tz_read_u32be(p + 20);
    h->isstdcnt = kqvm_tz_read_u32be(p + 24);
    h->leapcnt = kqvm_tz_read_u32be(p + 28);
    h->timecnt = kqvm_tz_read_u32be(p + 32);
    h->typecnt = kqvm_tz_read_u32be(p + 36);
    h->charcnt = kqvm_tz_read_u32be(p + 40);
    return 1;
}

/* Parses the transitions+ttinfo out of a V1 (32-bit times) or V2+
 * (64-bit times) data block starting right after its own 44-byte
 * header, given that header's own counts. `time_width` is 4 or 8.
 */
static int kqvm_tz_parse_data_block(const uint8_t* p, size_t len, const kqvm_tz_header_t* h, int time_width,
                                    kqvm_tz_zone_t* out) {
    size_t need = (size_t)h->timecnt * (size_t)time_width + (size_t)h->timecnt + (size_t)h->typecnt * 6u;
    if (len < need || h->typecnt == 0) {
        return 0;
    }
    size_t pos = 0;

    int64_t* times = (int64_t*)malloc((h->timecnt == 0 ? 1 : h->timecnt) * sizeof(int64_t));
    for (uint32_t i = 0; i < h->timecnt; i++) {
        times[i] = (time_width == 8) ? kqvm_tz_read_i64be(p + pos) : (int64_t)kqvm_tz_read_i32be(p + pos);
        pos += (size_t)time_width;
    }

    uint8_t* types = (uint8_t*)malloc((h->timecnt == 0 ? 1 : h->timecnt) * sizeof(uint8_t));
    for (uint32_t i = 0; i < h->timecnt; i++) {
        uint8_t t = p[pos];
        types[i] = (t < h->typecnt) ? t : 0;
        pos += 1;
    }

    /* Before the first transition, zoneinfo uses the FIRST standard-time
     * (isdst == 0) type of the table, or else the first transition's own
     * type -- Antarctica/Rothera before 1976 is "-00", not -03. */
    int32_t* utoff = (int32_t*)malloc(h->typecnt * sizeof(int32_t));
    int before_found = 0;
    for (uint32_t i = 0; i < h->typecnt; i++) {
        utoff[i] = kqvm_tz_read_i32be(p + pos);
        if (!before_found && p[pos + 4] == 0) {
            out->before_utoff = utoff[i];
            before_found = 1;
        }
        pos += 6; /* utoff(4) + isdst(1) + desigidx(1) */
    }
    if (!before_found) {
        out->before_utoff = utoff[(h->timecnt > 0) ? types[0] : 0];
    }

    out->trans_times = times;
    out->trans_types = types;
    out->trans_count = h->timecnt;
    out->ttinfo_utoff = utoff;
    out->ttinfo_count = h->typecnt;
    return 1;
}

/* ---- POSIX TZ rule (the TZif footer, RFC 8536 section 3.3) ------------------ */

/* A zone abbreviation: 3+ letters, or anything between '<' and '>'. Returns
 * the position after it, or NULL. */
static const char* kqvm_tz_rule_name(const char* p) {
    if (*p == '<') {
        const char* close = strchr(p, '>');
        return (close != NULL && close > p + 1) ? close + 1 : NULL;
    }
    const char* start = p;
    while ((*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z')) {
        p++;
    }
    return (p - start >= 3) ? p : NULL;
}

/* [+-]hh[:mm[:ss]] -> seconds, hours at most `max_hours`. */
static const char* kqvm_tz_rule_hms(const char* p, int32_t max_hours, int32_t* out) {
    int32_t sign = 1;
    if (*p == '+' || *p == '-') {
        sign = (*p == '-') ? -1 : 1;
        p++;
    }
    int32_t parts[3] = {0, 0, 0};
    for (int i = 0; i < 3; i++) {
        if (i > 0) {
            if (*p != ':') {
                break;
            }
            p++;
        }
        if (*p < '0' || *p > '9') {
            return NULL;
        }
        int32_t v = 0;
        for (int digits = 0; *p >= '0' && *p <= '9'; digits++) {
            if (digits == 3) {
                return NULL;
            }
            v = v * 10 + (*p++ - '0');
        }
        parts[i] = v;
    }
    if (parts[0] > max_hours || parts[1] > 59 || parts[2] > 59) {
        return NULL;
    }
    *out = sign * (parts[0] * 3600 + parts[1] * 60 + parts[2]);
    return p;
}

static const char* kqvm_tz_rule_num(const char* p, int32_t lo, int32_t hi, int32_t* out) {
    if (p == NULL || *p < '0' || *p > '9') {
        return NULL;
    }
    int32_t v = 0;
    for (int digits = 0; *p >= '0' && *p <= '9'; digits++) {
        if (digits == 3) {
            return NULL;
        }
        v = v * 10 + (*p++ - '0');
    }
    if (v < lo || v > hi) {
        return NULL;
    }
    *out = v;
    return p;
}

static const char* kqvm_tz_rule_date(const char* p, kqvm_tz_date_rule_t* r) {
    if (*p == 'M') {
        r->kind = 'M';
        p = kqvm_tz_rule_num(p + 1, 1, 12, &r->month);
        p = (p != NULL && *p == '.') ? kqvm_tz_rule_num(p + 1, 1, 5, &r->week) : NULL;
        p = (p != NULL && *p == '.') ? kqvm_tz_rule_num(p + 1, 0, 6, &r->wday) : NULL;
    } else if (*p == 'J') {
        r->kind = 'J';
        p = kqvm_tz_rule_num(p + 1, 1, 365, &r->n);
    } else {
        r->kind = 'n';
        p = kqvm_tz_rule_num(p, 0, 365, &r->n);
    }
    if (p == NULL) {
        return NULL;
    }
    r->time = 2 * 3600; /* POSIX default: 02:00 */
    if (*p == '/') {
        p = kqvm_tz_rule_hms(p + 1, 167, &r->time);
    }
    return p;
}

/* "STDoffset[DST[offset],start[/time],end[/time]]". 1/0. */
static int kqvm_tz_parse_rule(const char* s, kqvm_tz_rule_t* r) {
    int32_t posix_off;
    const char* p = kqvm_tz_rule_name(s);
    if (p == NULL || (p = kqvm_tz_rule_hms(p, 24, &posix_off)) == NULL) {
        return 0;
    }
    r->std_utoff = -posix_off; /* POSIX counts hours WEST of UTC */
    r->has_dst = 0;
    if (*p == '\0') {
        return 1;
    }
    if ((p = kqvm_tz_rule_name(p)) == NULL) {
        return 0;
    }
    r->dst_utoff = r->std_utoff + 3600;
    if (*p != ',' && *p != '\0') {
        if ((p = kqvm_tz_rule_hms(p, 24, &posix_off)) == NULL) {
            return 0;
        }
        r->dst_utoff = -posix_off;
    }
    /* A DST name without its dates has no portable meaning; zic always
     * writes them. */
    if (*p != ',' || (p = kqvm_tz_rule_date(p + 1, &r->start)) == NULL || *p != ',' ||
        (p = kqvm_tz_rule_date(p + 1, &r->end)) == NULL || *p != '\0') {
        return 0;
    }
    r->has_dst = 1;
    return 1;
}

static int64_t kqvm_tz_floor_div(int64_t a, int64_t b) {
    int64_t q = a / b;
    return (a % b != 0 && ((a < 0) != (b < 0))) ? q - 1 : q;
}

/* Howard Hinnant's days_from_civil / civil_from_days (proleptic Gregorian),
 * the same algorithm datetime.kq uses. */
static int64_t kqvm_tz_days_from_civil(int64_t y, int32_t m, int32_t d) {
    y -= (m <= 2);
    int64_t era = kqvm_tz_floor_div(y, 400);
    int64_t yoe = y - era * 400;
    int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

static int64_t kqvm_tz_year_from_days(int64_t z) {
    z += 719468;
    int64_t era = kqvm_tz_floor_div(z, 146097);
    int64_t doe = z - era * 146097;
    int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    int64_t mp = (5 * doy + 2) / 153;
    int64_t m = mp < 10 ? mp + 3 : mp - 9;
    return yoe + era * 400 + (m <= 2);
}

static int kqvm_tz_is_leap(int64_t y) {
    return (y % 4 == 0 && y % 100 != 0) || y % 400 == 0;
}

/* Days since the epoch of `r`'s date in year `y`. */
static int64_t kqvm_tz_rule_day(const kqvm_tz_date_rule_t* r, int64_t y) {
    int64_t jan1 = kqvm_tz_days_from_civil(y, 1, 1);
    if (r->kind == 'J') {
        return jan1 + (r->n - 1) + ((kqvm_tz_is_leap(y) && r->n >= 60) ? 1 : 0);
    }
    if (r->kind == 'n') {
        return jan1 + r->n;
    }
    static const int32_t month_days[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    int64_t first = kqvm_tz_days_from_civil(y, r->month, 1);
    int32_t first_wday = (int32_t)(((first % 7) + 7 + 4) % 7); /* 1970-01-01 was a Thursday */
    int64_t day = first + (r->wday - first_wday + 7) % 7 + (int64_t)(r->week - 1) * 7;
    int64_t last = first + month_days[r->month - 1] - 1 + ((r->month == 2 && kqvm_tz_is_leap(y)) ? 1 : 0);
    while (day > last) {
        day -= 7;
    }
    return day;
}

/* The rule's offset at `t`. The start date is in local STANDARD time, the end
 * date in local DAYLIGHT time; a southern-hemisphere rule (start after end
 * in the year) has DST across the new year. */
static int32_t kqvm_tz_rule_offset(const kqvm_tz_rule_t* r, int64_t t) {
    if (!r->has_dst) {
        return r->std_utoff;
    }
    int64_t y = kqvm_tz_year_from_days(kqvm_tz_floor_div(t + r->std_utoff, 86400));
    int64_t start = kqvm_tz_rule_day(&r->start, y) * 86400 + r->start.time - r->std_utoff;
    int64_t end = kqvm_tz_rule_day(&r->end, y) * 86400 + r->end.time - r->dst_utoff;
    int in_dst = (start <= end) ? (t >= start && t < end) : !(t >= end && t < start);
    return in_dst ? r->dst_utoff : r->std_utoff;
}

/* The footer after a V2+ data block: "\n<rule>\n". Leaves `out->has_rule`
 * at 0 when it is absent or not understood -- the zone then keeps its last
 * transition's offset, the behaviour before the footer was read. */
static void kqvm_tz_parse_footer(const uint8_t* p, size_t len, kqvm_tz_zone_t* out) {
    if (len < 2 || p[0] != '\n') {
        return;
    }
    char rule[256];
    size_t n = 0;
    for (size_t i = 1; i < len && p[i] != '\n'; i++) {
        if (n + 1 >= sizeof(rule)) {
            return;
        }
        rule[n++] = (char)p[i];
    }
    rule[n] = '\0';
    if (n > 0 && kqvm_tz_parse_rule(rule, &out->rule)) {
        out->has_rule = 1;
    }
}

/* Full TZif file -> zone. Uses the V2+ 64-bit block when present
 * (every version byte other than 0x00), else the V1 32-bit block
 * directly -- see this file's own top comment.
 */
static int kqvm_tz_parse_file_bytes(const uint8_t* data, size_t len, kqvm_tz_zone_t* out) {
    kqvm_tz_header_t h1;
    if (!kqvm_tz_parse_header(data, len, &h1)) {
        return 0;
    }
    size_t v1_data_size = (size_t)h1.timecnt * 4u + (size_t)h1.timecnt + (size_t)h1.typecnt * 6u + h1.charcnt +
                           (size_t)h1.leapcnt * 8u + h1.isstdcnt + h1.isutcnt;
    size_t after_v1 = 44u + v1_data_size;

    if (h1.version == 0 || after_v1 > len) {
        if (44u + v1_data_size > len) {
            return 0;
        }
        return kqvm_tz_parse_data_block(data + 44, len - 44, &h1, 4, out);
    }

    kqvm_tz_header_t h2;
    if (after_v1 + 44u > len || !kqvm_tz_parse_header(data + after_v1, len - after_v1, &h2)) {
        /* Malformed/truncated V2 header -- fall back to the V1 block
         * rather than failing the whole zone outright.
         */
        return kqvm_tz_parse_data_block(data + 44, len - 44, &h1, 4, out);
    }
    size_t v2_start = after_v1 + 44u;
    if (!kqvm_tz_parse_data_block(data + v2_start, len - v2_start, &h2, 8, out)) {
        return 0;
    }
    size_t v2_data_size = (size_t)h2.timecnt * 9u + (size_t)h2.typecnt * 6u + h2.charcnt + (size_t)h2.leapcnt * 12u +
                          h2.isstdcnt + h2.isutcnt;
    if (v2_start + v2_data_size < len) {
        kqvm_tz_parse_footer(data + v2_start + v2_data_size, len - v2_start - v2_data_size, out);
    }
    return 1;
}

/* ---- tzdata.dat: the database shipped with the standard library -------------
 * Used only where no system zoneinfo directory exists (include/kqvm/tz_data.h);
 * the layout is documented by tools/gen_tzdata.py, which writes it.
 */
#define KQVM_TZ_DATA_FORMAT 1u
#define KQVM_TZ_DATA_HEADER 36u
#define KQVM_TZ_DATA_INDEX_ENTRY 16u
/* Sanity bounds, far above the real file (598 zones, ~10 KB of names, the
 * largest zone ~3 KB): a corrupt count must not become a huge allocation. */
#define KQVM_TZ_DATA_MAX_ZONES 16384u
#define KQVM_TZ_DATA_MAX_NAMES (1u << 20)
#define KQVM_TZ_DATA_MAX_ZONE_SIZE (1u << 20)

static uint32_t kqvm_tz_read_u32le(const uint8_t* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

int kqvm_tz_system_available(void) {
    for (size_t i = 0; i < KQVM_TZ_SEARCH_DIRS_LEN; i++) {
        pal_file_info_t info;
        if (pal_file_info(KQVM_TZ_SEARCH_DIRS[i], 1, &info) && info.type == PAL_FILE_TYPE_DIRECTORY) {
            return 1;
        }
    }
    return 0;
}

/* KOLOQ_STD_LIB/resources/datetime/tzdata.dat (pal_free it) -- datetime's
 * resource, as build/build_stdlib.sh installs it -- or NULL when
 * KOLOQ_STD_LIB is not set. One place, no search path -- the unicode_names.dat
 * decision. */
static char* kqvm_tz_data_path(void) {
    char* dir = kqvm_names_env_get("STD_LIB");
    if (dir == NULL || dir[0] == '\0') {
        pal_free(dir);
        return NULL;
    }
    size_t dlen = strlen(dir);
    const char* sep = pal_path_separator();
    int need_sep = (dir[dlen - 1] != '/' && dir[dlen - 1] != sep[0]);
    static const char leaf[] = "resources/datetime/tzdata.dat";
    char* p = (char*)pal_alloc(dlen + 1u + sizeof(leaf));
    if (p != NULL) {
        memcpy(p, dir, dlen);
        if (need_sep) {
            p[dlen++] = sep[0];
        }
        memcpy(p + dlen, leaf, sizeof(leaf));
        /* The leaf's separators, the platform's. */
        for (size_t k = dlen; p[k] != '\0'; k++) {
            if (p[k] == '/') {
                p[k] = sep[0];
            }
        }
    }
    pal_free(dir);
    return p;
}

/* Where tzdata.dat is read from: `read` fills `buf` with the `len` bytes at `offset`, 1 when
 * all of them are there. A file of the machine, or the file a resource host serves. */
typedef struct {
    int (*read)(void* src, uint64_t offset, void* buf, size_t len);
    void* src;
} kqvm_tz_source_t;

static int kqvm_tz_file_read(void* src, uint64_t offset, void* buf, size_t len) {
    FILE* f = (FILE*)src;
    return offset <= 0x7FFFFFFFu && fseek(f, (long)offset, SEEK_SET) == 0 && fread(buf, 1, len, f) == len;
}

static int kqvm_tz_host_read(void* src, uint64_t offset, void* buf, size_t len) {
    (void)src;
    return kqvm_resource_host_read_range("datetime", "tzdata.dat", (int64_t)offset, buf, (int64_t)len) == (int64_t)len;
}

/* Checks the header of the tzdata.dat `in` reads: KQVM_TZ_DATA_OK with the zone count and the
 * names size. */
static int kqvm_tz_data_header(const kqvm_tz_source_t* in, uint32_t* out_count, uint32_t* out_names_size) {
    uint8_t h[KQVM_TZ_DATA_HEADER];
    if (!in->read(in->src, 0, h, sizeof(h)) || !kqvm_names_is_magic(h, KQVM_NAMES_TZ_MAGIC, 8) ||
        kqvm_tz_read_u32le(h + 8) != KQVM_TZ_DATA_FORMAT) {
        return KQVM_TZ_DATA_BAD_FILE;
    }
    uint32_t count = kqvm_tz_read_u32le(h + 28);
    uint32_t names_size = kqvm_tz_read_u32le(h + 32);
    if (count == 0 || count > KQVM_TZ_DATA_MAX_ZONES || names_size > KQVM_TZ_DATA_MAX_NAMES) {
        return KQVM_TZ_DATA_BAD_FILE;
    }
    *out_count = count;
    *out_names_size = names_size;
    return KQVM_TZ_DATA_OK;
}

/* `name` in the tzdata.dat `in` reads; as kqvm_tz_data_read_zone. */
static int kqvm_tz_data_find_zone(const kqvm_tz_source_t* in, const char* name, uint8_t** out_data, size_t* out_len) {
    *out_data = NULL;
    *out_len = 0;
    uint32_t count, names_size;
    int status = kqvm_tz_data_header(in, &count, &names_size);
    if (status != KQVM_TZ_DATA_OK) {
        return status;
    }
    /* The index and the names blob follow the header back to back. */
    size_t meta_size = (size_t)count * KQVM_TZ_DATA_INDEX_ENTRY + names_size;
    uint8_t* meta = (uint8_t*)pal_alloc(meta_size);
    if (meta == NULL || !in->read(in->src, KQVM_TZ_DATA_HEADER, meta, meta_size)) {
        pal_free(meta);
        return KQVM_TZ_DATA_BAD_FILE;
    }
    const uint8_t* names = meta + (size_t)count * KQVM_TZ_DATA_INDEX_ENTRY;
    size_t name_len = strlen(name);

    /* Binary search over the name-sorted index (bytewise, as the generator
     * sorts). */
    size_t lo = 0, hi = count;
    const uint8_t* hit = NULL;
    while (lo < hi && status == KQVM_TZ_DATA_OK) {
        size_t mid = lo + (hi - lo) / 2;
        const uint8_t* e = meta + mid * KQVM_TZ_DATA_INDEX_ENTRY;
        uint32_t off = kqvm_tz_read_u32le(e);
        uint32_t len = kqvm_tz_read_u32le(e + 4);
        if ((uint64_t)off + len > names_size) {
            status = KQVM_TZ_DATA_BAD_FILE;
            break;
        }
        size_t common = (len < name_len) ? len : name_len;
        int cmp = memcmp(names + off, name, common);
        if (cmp == 0) {
            cmp = (len < name_len) ? -1 : (len > name_len) ? 1 : 0;
        }
        if (cmp == 0) {
            hit = e;
            break;
        }
        if (cmp < 0) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }

    if (hit != NULL) {
        uint32_t data_off = kqvm_tz_read_u32le(hit + 8);
        uint32_t data_len = kqvm_tz_read_u32le(hit + 12);
        uint8_t* data = (data_len > 0 && data_len <= KQVM_TZ_DATA_MAX_ZONE_SIZE && data_off <= 0x7FFFFFFFu)
                            ? (uint8_t*)pal_alloc(data_len)
                            : NULL;
        if (data == NULL || !in->read(in->src, data_off, data, data_len)) {
            pal_free(data);
            status = KQVM_TZ_DATA_BAD_FILE;
        } else {
            *out_data = data;
            *out_len = data_len;
        }
    }
    pal_free(meta);
    return status;
}

int kqvm_tz_data_read_zone(const char* path, const char* name, uint8_t** out_data, size_t* out_len) {
    *out_data = NULL;
    *out_len = 0;
    FILE* f = pal_fopen(path, "rb");
    if (f == NULL) {
        return KQVM_TZ_DATA_NO_FILE;
    }
    kqvm_tz_source_t in = {kqvm_tz_file_read, f};
    int status = kqvm_tz_data_find_zone(&in, name, out_data, out_len);
    fclose(f);
    return status;
}

/* Under a resource host, the zones come from the tzdata.dat it serves as `datetime`'s resource,
 * never from the system: every node of a cluster then answers from the same IANA release. */
static int kqvm_tz_from_host(void) {
    return kqvm_resource_host_is_attached();
}

int kqvm_tz_data_status(void) {
    if (kqvm_tz_from_host()) {
        uint8_t first;
        if (!kqvm_tz_host_read(NULL, 0, &first, 1)) {
            return KQVM_TZ_DATA_HOST_NO_FILE;
        }
        kqvm_tz_source_t in = {kqvm_tz_host_read, NULL};
        uint32_t count, names_size;
        return kqvm_tz_data_header(&in, &count, &names_size) == KQVM_TZ_DATA_OK ? KQVM_TZ_DATA_OK : KQVM_TZ_DATA_HOST_BAD_FILE;
    }
    if (kqvm_tz_system_available()) {
        return KQVM_TZ_DATA_OK;
    }
    char* path = kqvm_tz_data_path();
    if (path == NULL) {
        return KQVM_TZ_DATA_NO_FILE;
    }
    int status = KQVM_TZ_DATA_NO_FILE;
    FILE* f = pal_fopen(path, "rb");
    if (f != NULL) {
        kqvm_tz_source_t in = {kqvm_tz_file_read, f};
        uint32_t count, names_size;
        status = kqvm_tz_data_header(&in, &count, &names_size);
        fclose(f);
    }
    pal_free(path);
    return status;
}

/* `name` from tzdata.dat -- the host's, else the standard library's. 1/0, like kqvm_tz_load_zone. */
static int kqvm_tz_load_zone_shipped(const char* name, kqvm_tz_zone_t* out) {
    uint8_t* data = NULL;
    size_t len = 0;
    int status;
    if (kqvm_tz_from_host()) {
        kqvm_tz_source_t in = {kqvm_tz_host_read, NULL};
        status = kqvm_tz_data_find_zone(&in, name, &data, &len);
    } else {
        char* path = kqvm_tz_data_path();
        if (path == NULL) {
            return 0;
        }
        status = kqvm_tz_data_read_zone(path, name, &data, &len);
        pal_free(path);
    }
    int ok = (status == KQVM_TZ_DATA_OK && data != NULL) && kqvm_tz_parse_file_bytes(data, len, out);
    pal_free(data);
    return ok;
}

/* Resolves `name` and parses it: against KQVM_TZ_SEARCH_DIRS when the system
 * has a database, otherwise from tzdata.dat. Returns 1 on success (caller
 * must kqvm_tz_zone_free(out) when done), 0 if the zone isn't found or fails
 * to parse.
 */
static int kqvm_tz_load_zone(const char* name, kqvm_tz_zone_t* out) {
    size_t name_len = strlen(name);
    if (name_len == 0 || name_len > 200) {
        return 0;
    }
    if (kqvm_tz_from_host() || !kqvm_tz_system_available()) {
        return kqvm_tz_load_zone_shipped(name, out);
    }
    for (size_t i = 0; i < KQVM_TZ_SEARCH_DIRS_LEN; i++) {
        char path[512];
        int n = snprintf(path, sizeof(path), "%s/%s", KQVM_TZ_SEARCH_DIRS[i], name);
        if (n < 0 || (size_t)n >= sizeof(path)) {
            continue;
        }
        uint8_t* data = NULL;
        size_t len = 0;
        if (!pal_read_file(path, &data, &len)) {
            continue;
        }
        int ok = kqvm_tz_parse_file_bytes(data, len, out);
        pal_free(data);
        if (ok) {
            return 1;
        }
    }
    return 0;
}

/* Binary search: the UTC offset (seconds) applicable at `epoch_seconds`
 * -- the type of the LAST transition at or before it, or, if
 * `epoch_seconds` precedes every transition, zoneinfo's own choice (the
 * first standard-time type, `before_utoff`), or 0 if the zone has no
 * transitions and no types at all (never happens for a real tzdata file). At or after the last
 * transition, the footer's rule decides when there is one -- as zoneinfo's
 * own lookup does.
 */
static int64_t kqvm_tz_offset_at_zone(const kqvm_tz_zone_t* z, int64_t epoch_seconds) {
    if (z->has_rule && (z->trans_count == 0 || epoch_seconds >= z->trans_times[z->trans_count - 1])) {
        return (int64_t)kqvm_tz_rule_offset(&z->rule, epoch_seconds);
    }
    if (z->trans_count == 0) {
        return (z->ttinfo_count > 0) ? (int64_t)z->ttinfo_utoff[0] : 0;
    }
    if (epoch_seconds < z->trans_times[0]) {
        return (int64_t)z->before_utoff;
    }
    size_t lo = 0, hi = z->trans_count;
    while (lo + 1 < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (z->trans_times[mid] <= epoch_seconds) {
            lo = mid;
        } else {
            hi = mid;
        }
    }
    return (int64_t)z->ttinfo_utoff[z->trans_types[lo]];
}

/* tz_load(name: string) -> bool. */
static int kqvm_native_tz_load(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t name_v = kqvm_native_read_stack(cpu, 0, &d0);
    if (name_v.tag != KQVM_TYPE_STRING) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    uint32_t len;
    const uint8_t* bytes = kqvm_string_bytes(cpu->mem, name_v.as.u64, &len);
    char name[256];
    int ok = 0;
    if (bytes != NULL && len < sizeof(name)) {
        memcpy(name, bytes, len);
        name[len] = '\0';
        kqvm_tz_zone_t z;
        memset(&z, 0, sizeof(z));
        ok = kqvm_tz_load_zone(name, &z);
        if (ok) {
            kqvm_tz_zone_free(&z);
        }
    }
    kqvm_native_write_stack(cpu, d0, kqvm_val_bool(ok));
    return 1;
}

/* tz_offset_at(name: string, epoch_seconds: int64) -> int64. 0 (UTC)
 * for an unrecognized zone -- the documented
 * fallback (a caller that already validated via tz_load never sees
 * this; datetime.kq's own DateTimeException is raised at the Koloq
 * level).
 */
static int kqvm_native_tz_offset_at(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t name_v = kqvm_native_read_stack(cpu, 0, &d0);
    size_t d1;
    kqvm_val_t epoch_v = kqvm_native_read_stack(cpu, d0, &d1);
    size_t delta = d0 + d1;
    if (name_v.tag != KQVM_TYPE_STRING) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    uint32_t len;
    const uint8_t* bytes = kqvm_string_bytes(cpu->mem, name_v.as.u64, &len);
    int64_t offset = 0;
    if (bytes != NULL && len < 256) {
        char name[256];
        memcpy(name, bytes, len);
        name[len] = '\0';
        kqvm_tz_zone_t z;
        memset(&z, 0, sizeof(z));
        if (kqvm_tz_load_zone(name, &z)) {
            offset = kqvm_tz_offset_at_zone(&z, epoch_v.as.i64);
            kqvm_tz_zone_free(&z);
        }
    }
    kqvm_native_write_stack(cpu, delta, kqvm_val_i64(KQVM_TYPE_INT64, offset));
    return 1;
}

/* tz_data_status() -> int32: KQVM_TZ_DATA_* (include/kqvm/tz_data.h). */
static int kqvm_native_tz_data_status(kqvm_cpu_t* cpu) {
    kqvm_native_write_stack(cpu, 0, kqvm_val_i64(KQVM_TYPE_INT32, (int32_t)kqvm_tz_data_status()));
    return 1;
}

#include "tz_windows_zones.inc"

/* tz_local_name() -> string: the IANA name of the system's zone where the system names it
 * otherwise -- Windows, by CLDR's windowsZones (territory 001); "" when unknown, and on a
 * POSIX system, whose `TZ` and /etc/localtime `datetime` reads itself. */
static int kqvm_native_tz_local_name(kqvm_cpu_t* cpu) {
    char key[256];
    size_t len = pal_tz_windows_key(key, sizeof(key) - 1);
    const char* iana = "";
    if (len > 0) {
        key[len] = '\0';
        size_t lo = 0, hi = KQVM_TZ_WINDOWS_ZONE_COUNT;
        while (lo < hi) {
            size_t mid = lo + (hi - lo) / 2;
            int c = strcmp(kqvm_tz_windows_zones[mid].windows, key);   /* the table is sorted by bytes */
            if (c == 0) {
                iana = kqvm_tz_windows_zones[mid].iana;
                break;
            }
            if (c < 0) lo = mid + 1;
            else hi = mid;
        }
    }
    uint64_t addr = kqvm_cpu_alloc_string_result(cpu, iana, strlen(iana));
    kqvm_native_write_stack(cpu, 0, kqvm_val_address(KQVM_TYPE_STRING, addr));
    return 1;
}

int kqvm_native_dispatch_tz(kqvm_cpu_t* cpu, uint32_t native_id) {
    switch (native_id) {
        case KQVM_NATIVE_ID_TZ_LOAD: return kqvm_native_tz_load(cpu);
        case KQVM_NATIVE_ID_TZ_OFFSET_AT: return kqvm_native_tz_offset_at(cpu);
        case KQVM_NATIVE_ID_TZ_DATA_STATUS: return kqvm_native_tz_data_status(cpu);
        case KQVM_NATIVE_ID_TZ_LOCAL_NAME: return kqvm_native_tz_local_name(cpu);
        default:
            cpu->fault_opcode = KQVM_OP_CALLN;
            cpu->status = KQVM_STATUS_FAULTED;
            return 0;
    }
}
#endif /* KQVM_ENABLE_TZ */
