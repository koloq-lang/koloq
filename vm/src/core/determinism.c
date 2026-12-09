/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* The deterministic mode's seed and its streams (include/kqvm/determinism.h). */
#include "kqvm/determinism.h"
#include "kqvm/pal.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_kqvm_det_on = 0;
static uint64_t g_kqvm_det_seed = 0;
static uint64_t g_kqvm_det_streams[8];

/* The virtual monotonic clock: one second at the start, so that no deadline computed from it is
 * the 0 that some callers read as "none". */
#define KQVM_DET_MONOTONIC_START_NS 1000000000ULL
static uint64_t g_kqvm_det_clock_ns = KQVM_DET_MONOTONIC_START_NS;

/* SplitMix64's finaliser: a bijection that spreads every input bit over the output. */
static uint64_t kqvm_det_mix(uint64_t z) {
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

static pal_mutex_t* g_kqvm_det_external_mutex = NULL;
static uint32_t g_kqvm_det_external = 0;

void kqvm_det_configure(uint64_t seed) {
    g_kqvm_det_seed = seed;
    g_kqvm_det_on = 1;
    if (g_kqvm_det_external_mutex == NULL) {
        g_kqvm_det_external_mutex = pal_mutex_create();
    }
    for (uint32_t k = 0; k < sizeof g_kqvm_det_streams / sizeof g_kqvm_det_streams[0]; k++) {
        g_kqvm_det_streams[k] = kqvm_det_stream_start((kqvm_det_stream_t)k);
    }
    g_kqvm_det_clock_ns = KQVM_DET_MONOTONIC_START_NS;
}

int kqvm_det_on(void) {
    return g_kqvm_det_on;
}

uint64_t kqvm_det_seed(void) {
    return g_kqvm_det_seed;
}

uint64_t kqvm_det_stream_start(kqvm_det_stream_t stream) {
    return kqvm_det_mix(g_kqvm_det_seed + 0x9E3779B97F4A7C15ULL * (uint64_t)stream);
}

uint64_t kqvm_det_draw_seed(void) {
    return kqvm_det_mix(pal_time_wall_ns() ^ (pal_time_monotonic_ns() << 17));
}

uint64_t kqvm_det_next(kqvm_det_stream_t stream) {
    uint64_t* state = &g_kqvm_det_streams[(uint32_t)stream & 7u];
    *state += 0x9E3779B97F4A7C15ULL;
    return kqvm_det_mix(*state);
}

uint64_t kqvm_clock_monotonic_ns(void) {
    return g_kqvm_det_on ? g_kqvm_det_clock_ns : pal_time_monotonic_ns();
}

uint64_t kqvm_clock_wall_ns(void) {
    return g_kqvm_det_on ? KQVM_DET_WALL_START_NS + (g_kqvm_det_clock_ns - KQVM_DET_MONOTONIC_START_NS)
                        : pal_time_wall_ns();
}

void kqvm_det_clock_advance_to(uint64_t monotonic_ns) {
    if (monotonic_ns > g_kqvm_det_clock_ns) {
        g_kqvm_det_clock_ns = monotonic_ns;
    }
}

void kqvm_det_clock_advance_by(uint64_t ns) {
    g_kqvm_det_clock_ns += ns;
}

void kqvm_det_external_begin(void) {
    pal_mutex_lock(g_kqvm_det_external_mutex);
    g_kqvm_det_external++;
    pal_mutex_unlock(g_kqvm_det_external_mutex);
}

void kqvm_det_external_end(void) {
    pal_mutex_lock(g_kqvm_det_external_mutex);
    g_kqvm_det_external--;
    pal_mutex_unlock(g_kqvm_det_external_mutex);
}

int kqvm_det_external_pending(void) {
    pal_mutex_lock(g_kqvm_det_external_mutex);
    int pending = g_kqvm_det_external > 0;
    pal_mutex_unlock(g_kqvm_det_external_mutex);
    return pending;
}

void kqvm_det_fill(kqvm_det_stream_t stream, uint8_t* out, size_t n) {
    while (n > 0) {
        uint64_t word = kqvm_det_next(stream);
        size_t take = n < sizeof word ? n : sizeof word;
        for (size_t k = 0; k < take; k++) {
            out[k] = (uint8_t)(word >> (8u * k));
        }
        out += take;
        n -= take;
    }
}

int g_kqvm_det_faults_any = 0;
static double g_kqvm_det_fault_p[KQVM_DET_FAULT_COUNT];
static uint64_t g_kqvm_det_delay_ns = 10000000ULL;   /* `delay=P` alone: 10 ms */

uint64_t kqvm_det_fault_delay_ns(void) {
    return g_kqvm_det_delay_ns;
}

int kqvm_det_faults_configure(const char* spec, char* why, size_t why_size) {
    static const char* const names[KQVM_DET_FAULT_COUNT] = { "drop", "full", "reorder", "delay", "kill" };
    const char* p = spec;
    while (*p != '\0') {
        const char* eq = strchr(p, '=');
        const char* end = strchr(p, ',');
        if (end == NULL) end = p + strlen(p);
        if (eq == NULL || eq > end) {
            snprintf(why, why_size, "a fault is written name=probability: '%.*s'", (int)(end - p), p);
            return 0;
        }
        int which = -1;
        for (int k = 0; k < KQVM_DET_FAULT_COUNT; k++) {
            if ((size_t)(eq - p) == strlen(names[k]) && strncmp(p, names[k], (size_t)(eq - p)) == 0) which = k;
        }
        if (which < 0) {
            snprintf(why, why_size, "no fault is named '%.*s' (drop, full, reorder, delay, kill)", (int)(eq - p), p);
            return 0;
        }
        char number[32];
        size_t len = (size_t)(end - eq - 1);
        if (len == 0 || len >= sizeof number) {
            snprintf(why, why_size, "the probability of %s is missing or too long", names[which]);
            return 0;
        }
        memcpy(number, eq + 1, len);
        number[len] = '\0';
        char* colon = strchr(number, ':');
        if (colon != NULL) {
            char* stop_ms;
            unsigned long long ms = strtoull(colon + 1, &stop_ms, 10);
            if (which != KQVM_DET_FAULT_DELAY || colon[1] == '\0' || *stop_ms != '\0' || ms == 0) {
                snprintf(why, why_size, "only delay takes a duration, in milliseconds above 0: '%s'", number);
                return 0;
            }
            g_kqvm_det_delay_ns = (uint64_t)ms * 1000000ULL;
            *colon = '\0';
        }
        char* stop;
        double v = strtod(number, &stop);
        if (*stop != '\0' || !(v >= 0.0 && v <= 1.0)) {
            snprintf(why, why_size, "the probability of %s is a number from 0 to 1: '%s'", names[which], number);
            return 0;
        }
        g_kqvm_det_fault_p[which] = v;
        if (v > 0.0) g_kqvm_det_faults_any = 1;
        p = *end == ',' ? end + 1 : end;
    }
    return 1;
}

int kqvm_det_fault(kqvm_det_fault_t fault) {
    double p = g_kqvm_det_fault_p[fault];
    if (p <= 0.0) {
        return 0;
    }
    double u = (double)(kqvm_det_next(KQVM_DET_STREAM_FAULTS) >> 11) * (1.0 / 9007199254740992.0);
    return u < p;
}

uint64_t kqvm_det_fault_pick(uint64_t n) {
    return kqvm_det_next(KQVM_DET_STREAM_FAULTS) % n;
}

int g_kqvm_det_logging = 0;
static FILE* g_kqvm_det_log = NULL;

int kqvm_det_log_open(const char* path) {
    g_kqvm_det_log = fopen(path, "w");
    g_kqvm_det_logging = g_kqvm_det_log != NULL;
    return g_kqvm_det_logging;
}

void kqvm_det_log(const char* fmt, ...) {
    if (g_kqvm_det_log == NULL) {
        return;
    }
    fprintf(g_kqvm_det_log, "%llu ", (unsigned long long)(g_kqvm_det_clock_ns - KQVM_DET_MONOTONIC_START_NS));
    va_list ap;
    va_start(ap, fmt);
    vfprintf(g_kqvm_det_log, fmt, ap);
    va_end(ap);
    fputc('\n', g_kqvm_det_log);
    fflush(g_kqvm_det_log);
}
