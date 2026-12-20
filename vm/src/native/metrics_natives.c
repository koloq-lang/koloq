/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* `metrics` (0x2001-0x200A): the counters, gauges and histograms of the process, and its
 * health. They live here, outside every heap, so that each actor updates the same series: a
 * Koloq handle is only the number of a family or of a series, plain data an actor may hold
 * in a module `val` or receive in a message. One lock guards the whole store; an update holds
 * it for a few instructions. The names, label names and bounds are checked by metrics.kq
 * before they come here. The text is the Prometheus text exposition format, version 0.0.4. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "kqvm/cpu.h"
#include "kqvm/native.h"
#include "kqvm/opcode.h"
#include "kqvm/pal.h"

#define KQVM_NATIVE_ID_METRICS_REGISTER 0x2001u
#define KQVM_NATIVE_ID_METRICS_SERIES 0x2002u
#define KQVM_NATIVE_ID_METRICS_ADD 0x2003u
#define KQVM_NATIVE_ID_METRICS_SET 0x2004u
#define KQVM_NATIVE_ID_METRICS_OBSERVE 0x2005u
#define KQVM_NATIVE_ID_METRICS_VALUE 0x2006u
#define KQVM_NATIVE_ID_METRICS_TEXT 0x2007u
#define KQVM_NATIVE_ID_HEALTH_SET 0x2008u
#define KQVM_NATIVE_ID_HEALTH_REPORT 0x2009u
#define KQVM_NATIVE_ID_METRICS_FIND 0x200Au

/* The kinds, as metrics.kq numbers them. */
#define KQVM_METRIC_COUNTER 0
#define KQVM_METRIC_GAUGE 1
#define KQVM_METRIC_HISTOGRAM 2

/* The bounds of the store: a label whose values have no end (a user id, a path) would
 * otherwise grow it without bound. */
#define KQVM_METRICS_MAX_FAMILIES 4096u
#define KQVM_METRICS_MAX_SERIES 65536u

/* What metrics_register and metrics_series answer instead of a number. */
#define KQVM_METRICS_CONFLICT (-1)   /* the name is taken by another kind, labels or bounds */
#define KQVM_METRICS_FULL (-2)       /* the bound of the store is reached */
#define KQVM_METRICS_NO_MEMORY (-3)
#define KQVM_METRICS_BAD_LABELS (-4) /* not one value per label name */

typedef struct {
    char* name;
    char* help;
    int kind;
    uint32_t label_count;
    char** label_names;
    uint32_t bound_count;     /* histogram: the upper bounds, +Inf aside */
    double* bounds;
} kqvm_metric_family_t;

typedef struct {
    uint32_t family;
    char** label_values;      /* label_count of the family */
    double value;             /* counter, gauge; histogram: the sum */
    uint64_t count;           /* histogram: the observations */
    uint64_t* buckets;        /* histogram: per bound, not cumulative; +Inf is count */
} kqvm_metric_series_t;

typedef struct {
    char* component;          /* "" for the program as a whole */
    int ok;
    char* reason;
} kqvm_health_entry_t;

static pal_mutex_t* g_metrics_mutex = NULL;
static kqvm_metric_family_t* g_families = NULL;
static uint32_t g_family_count = 0;
static uint32_t g_family_cap = 0;
static kqvm_metric_series_t* g_series = NULL;
static uint32_t g_series_count = 0;
static uint32_t g_series_cap = 0;
/* [0]: readiness, one entry per component; [1]: liveness */
static kqvm_health_entry_t* g_health[2] = {NULL, NULL};
static uint32_t g_health_count[2] = {0, 0};
static uint32_t g_health_cap[2] = {0, 0};

/* The lock, made by the first native that needs it: two actors may race to make it, the
 * loser frees its own. */
#if defined(_MSC_VER)
#include <intrin.h>
#define KQVM_METRICS_CAS(p, fresh) \
    (_InterlockedCompareExchangePointer((void* volatile*)(p), (void*)(fresh), NULL) == NULL)
#define KQVM_METRICS_READ(p) ((pal_mutex_t*)_InterlockedCompareExchangePointer((void* volatile*)(p), NULL, NULL))
#else
static int kqvm_metrics_cas(pal_mutex_t** p, pal_mutex_t* fresh) {
    pal_mutex_t* expected = NULL;
    return __atomic_compare_exchange_n(p, &expected, fresh, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
}
#define KQVM_METRICS_CAS(p, fresh) kqvm_metrics_cas((p), (fresh))
#define KQVM_METRICS_READ(p) __atomic_load_n((p), __ATOMIC_ACQUIRE)
#endif

static pal_mutex_t* kqvm_metrics_lock(void) {
    pal_mutex_t* m = KQVM_METRICS_READ(&g_metrics_mutex);
    if (m == NULL) {
        pal_mutex_t* fresh = pal_mutex_create();
        if (!KQVM_METRICS_CAS(&g_metrics_mutex, fresh)) {
            pal_mutex_destroy(fresh);
        }
        m = KQVM_METRICS_READ(&g_metrics_mutex);
    }
    pal_mutex_lock(m);
    return m;
}

/* ---- Reading the arguments ------------------------------------------------------------------ */

/* A string of the heap as a fresh NUL-terminated copy; "" for nil; NULL out of memory. */
static char* kqvm_metrics_copy_string(kqvm_cpu_t* cpu, uint64_t str) {
    uint32_t len = 0;
    const uint8_t* bytes = str != 0 ? kqvm_string_bytes(cpu->mem, str, &len) : NULL;
    char* out = (char*)pal_alloc((size_t)len + 1);
    if (out == NULL) {
        return NULL;
    }
    if (len > 0) {
        memcpy(out, bytes, len);
    }
    out[len] = '\0';
    return out;
}

static void kqvm_metrics_free_strings(char** strs, uint32_t count) {
    if (strs == NULL) {
        return;
    }
    for (uint32_t i = 0; i < count; i++) {
        pal_free(strs[i]);
    }
    pal_free(strs);
}

/* The strings of an `array<string>` as copies; 0 out of memory. An empty array gives NULL. */
static int kqvm_metrics_copy_strings(kqvm_cpu_t* cpu, uint64_t array, char*** out, uint32_t* out_count) {
    *out = NULL;
    *out_count = 0;
    kqvm_array_view_t view;
    if (array == 0 || !kqvm_array_load(cpu, array, &view) || view.size == 0) {
        return 1;
    }
    char** strs = (char**)pal_alloc(sizeof(char*) * view.size);
    if (strs == NULL) {
        return 0;
    }
    for (uint32_t i = 0; i < view.size; i++) {
        uint64_t str = 0;
        memcpy(&str, kqvm_mem_ptr(cpu->mem, view.elements_off + (uint64_t)i * view.elem_size), 8);
        strs[i] = kqvm_metrics_copy_string(cpu, str);
        if (strs[i] == NULL) {
            kqvm_metrics_free_strings(strs, i);
            return 0;
        }
    }
    *out = strs;
    *out_count = view.size;
    return 1;
}

/* The numbers of an `array<float64>` as a copy; 0 out of memory. */
static int kqvm_metrics_copy_floats(kqvm_cpu_t* cpu, uint64_t array, double** out, uint32_t* out_count) {
    *out = NULL;
    *out_count = 0;
    kqvm_array_view_t view;
    if (array == 0 || !kqvm_array_load(cpu, array, &view) || view.size == 0) {
        return 1;
    }
    double* values = (double*)pal_alloc(sizeof(double) * view.size);
    if (values == NULL) {
        return 0;
    }
    for (uint32_t i = 0; i < view.size; i++) {
        memcpy(&values[i], kqvm_mem_ptr(cpu->mem, view.elements_off + (uint64_t)i * view.elem_size), 8);
    }
    *out = values;
    *out_count = view.size;
    return 1;
}

static int kqvm_metrics_same_strings(char** a, char** b, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        if (strcmp(a[i], b[i]) != 0) {
            return 0;
        }
    }
    return 1;
}

/* ---- The store, under the lock ------------------------------------------------------------- */

static int kqvm_metrics_grow(void** items, uint32_t* cap, uint32_t count, size_t size) {
    if (count < *cap) {
        return 1;
    }
    uint32_t want = *cap == 0 ? 16u : *cap * 2u;
    void* grown = realloc(*items, size * want);
    if (grown == NULL) {
        return 0;
    }
    *items = grown;
    *cap = want;
    return 1;
}

/* The family `name`, made if new; its number, or a KQVM_METRICS_* code. Takes the copies it
 * keeps (help, label names, bounds): the caller frees what is left in them. */
static int64_t kqvm_metrics_family_of(char** name, int kind, char** help, char*** labels, uint32_t label_count,
                                      double** bounds, uint32_t bound_count) {
    for (uint32_t i = 0; i < g_family_count; i++) {
        kqvm_metric_family_t* f = &g_families[i];
        if (strcmp(f->name, *name) != 0) {
            continue;
        }
        if (f->kind != kind || f->label_count != label_count || f->bound_count != bound_count ||
            !kqvm_metrics_same_strings(f->label_names, *labels, label_count)) {
            return KQVM_METRICS_CONFLICT;
        }
        for (uint32_t k = 0; k < bound_count; k++) {
            if (f->bounds[k] != (*bounds)[k]) {
                return KQVM_METRICS_CONFLICT;
            }
        }
        return (int64_t)i;
    }
    if (g_family_count >= KQVM_METRICS_MAX_FAMILIES) {
        return KQVM_METRICS_FULL;
    }
    if (!kqvm_metrics_grow((void**)&g_families, &g_family_cap, g_family_count, sizeof(kqvm_metric_family_t))) {
        return KQVM_METRICS_NO_MEMORY;
    }
    kqvm_metric_family_t* f = &g_families[g_family_count];
    f->name = *name;
    f->help = *help;
    f->kind = kind;
    f->label_count = label_count;
    f->label_names = *labels;
    f->bound_count = bound_count;
    f->bounds = *bounds;
    *name = NULL;
    *help = NULL;
    *labels = NULL;
    *bounds = NULL;
    return (int64_t)g_family_count++;
}

/* The series of `family` with these label values, made if new; its number, or a code. Takes
 * `values` when it keeps them. */
static int64_t kqvm_metrics_series_of(uint32_t family, char*** values, uint32_t value_count) {
    kqvm_metric_family_t* f = &g_families[family];
    if (value_count != f->label_count) {
        return KQVM_METRICS_BAD_LABELS;
    }
    for (uint32_t i = 0; i < g_series_count; i++) {
        kqvm_metric_series_t* s = &g_series[i];
        if (s->family == family && kqvm_metrics_same_strings(s->label_values, *values, value_count)) {
            return (int64_t)i;
        }
    }
    if (g_series_count >= KQVM_METRICS_MAX_SERIES) {
        return KQVM_METRICS_FULL;
    }
    if (!kqvm_metrics_grow((void**)&g_series, &g_series_cap, g_series_count, sizeof(kqvm_metric_series_t))) {
        return KQVM_METRICS_NO_MEMORY;
    }
    uint64_t* buckets = NULL;
    if (f->kind == KQVM_METRIC_HISTOGRAM && f->bound_count > 0) {
        buckets = (uint64_t*)calloc(f->bound_count, sizeof(uint64_t));
        if (buckets == NULL) {
            return KQVM_METRICS_NO_MEMORY;
        }
    }
    kqvm_metric_series_t* s = &g_series[g_series_count];
    s->family = family;
    s->label_values = *values;
    s->value = 0.0;
    s->count = 0;
    s->buckets = buckets;
    *values = NULL;
    return (int64_t)g_series_count++;
}

/* ---- The text ------------------------------------------------------------------------------ */

typedef struct {
    char* data;
    size_t len;
    size_t cap;
    int failed;
} kqvm_metrics_buf_t;

static void kqvm_metrics_put(kqvm_metrics_buf_t* b, const char* s, size_t n) {
    if (b->failed) {
        return;
    }
    if (b->len + n + 1 > b->cap) {
        size_t want = b->cap == 0 ? 1024 : b->cap;
        while (b->len + n + 1 > want) {
            want *= 2;
        }
        char* grown = (char*)realloc(b->data, want);
        if (grown == NULL) {
            b->failed = 1;
            return;
        }
        b->data = grown;
        b->cap = want;
    }
    memcpy(b->data + b->len, s, n);
    b->len += n;
    b->data[b->len] = '\0';
}

static void kqvm_metrics_puts(kqvm_metrics_buf_t* b, const char* s) {
    kqvm_metrics_put(b, s, strlen(s));
}

/* `s` with `\` and a line break escaped, and `"` too in a label value (format 0.0.4). */
static void kqvm_metrics_put_escaped(kqvm_metrics_buf_t* b, const char* s, int quote) {
    for (const char* p = s; *p != '\0'; p++) {
        if (*p == '\\') {
            kqvm_metrics_put(b, "\\\\", 2);
        } else if (*p == '\n') {
            kqvm_metrics_put(b, "\\n", 2);
        } else if (quote && *p == '"') {
            kqvm_metrics_put(b, "\\\"", 2);
        } else {
            kqvm_metrics_put(b, p, 1);
        }
    }
}

/* A number as the format writes it: a whole number under 2^53 in full (`100`, not `1e+02`),
 * another in the shortest form that reads back the same; `+Inf`, `-Inf`, `NaN`. */
static void kqvm_metrics_put_number(kqvm_metrics_buf_t* b, double v) {
    char text[40];
    if (isnan(v)) {
        kqvm_metrics_puts(b, "NaN");
        return;
    }
    if (isinf(v)) {
        kqvm_metrics_puts(b, v > 0 ? "+Inf" : "-Inf");
        return;
    }
    if (v == floor(v) && fabs(v) < 9007199254740992.0) {
        snprintf(text, sizeof(text), "%.0f", v);
        kqvm_metrics_puts(b, text);
        return;
    }
    for (int digits = 1; digits <= 17; digits++) {
        snprintf(text, sizeof(text), "%.*g", digits, v);
        if (strtod(text, NULL) == v) {
            break;
        }
    }
    kqvm_metrics_puts(b, text);
}

static void kqvm_metrics_put_count(kqvm_metrics_buf_t* b, uint64_t n) {
    char text[24];
    snprintf(text, sizeof(text), "%llu", (unsigned long long)n);
    kqvm_metrics_puts(b, text);
}

/* `{a="x",b="y"}`, with `le` last for a bucket; nothing without a label. */
static void kqvm_metrics_put_labels(kqvm_metrics_buf_t* b, const kqvm_metric_family_t* f,
                                    const kqvm_metric_series_t* s, const double* le) {
    if (f->label_count == 0 && le == NULL) {
        return;
    }
    kqvm_metrics_put(b, "{", 1);
    for (uint32_t i = 0; i < f->label_count; i++) {
        if (i > 0) {
            kqvm_metrics_put(b, ",", 1);
        }
        kqvm_metrics_puts(b, f->label_names[i]);
        kqvm_metrics_put(b, "=\"", 2);
        kqvm_metrics_put_escaped(b, s->label_values[i], 1);
        kqvm_metrics_put(b, "\"", 1);
    }
    if (le != NULL) {
        if (f->label_count > 0) {
            kqvm_metrics_put(b, ",", 1);
        }
        kqvm_metrics_put(b, "le=\"", 4);
        kqvm_metrics_put_number(b, *le);
        kqvm_metrics_put(b, "\"", 1);
    }
    kqvm_metrics_put(b, "}", 1);
}

static void kqvm_metrics_put_sample(kqvm_metrics_buf_t* b, const kqvm_metric_family_t* f,
                                    const kqvm_metric_series_t* s, const char* suffix, const double* le) {
    kqvm_metrics_puts(b, f->name);
    kqvm_metrics_puts(b, suffix);
    kqvm_metrics_put_labels(b, f, s, le);
    kqvm_metrics_put(b, " ", 1);
}

/* Every family in the order it was registered, each series in the order it was made; a family
 * with labels and no series yet gives its HELP and TYPE alone. */
static void kqvm_metrics_write_text(kqvm_metrics_buf_t* b) {
    static const char* const kinds[] = {"counter", "gauge", "histogram"};
    for (uint32_t i = 0; i < g_family_count; i++) {
        const kqvm_metric_family_t* f = &g_families[i];
        kqvm_metrics_put(b, "# HELP ", 7);
        kqvm_metrics_puts(b, f->name);
        kqvm_metrics_put(b, " ", 1);
        kqvm_metrics_put_escaped(b, f->help, 0);
        kqvm_metrics_put(b, "\n# TYPE ", 8);
        kqvm_metrics_puts(b, f->name);
        kqvm_metrics_put(b, " ", 1);
        kqvm_metrics_puts(b, kinds[f->kind]);
        kqvm_metrics_put(b, "\n", 1);
        for (uint32_t k = 0; k < g_series_count; k++) {
            const kqvm_metric_series_t* s = &g_series[k];
            if (s->family != i) {
                continue;
            }
            if (f->kind != KQVM_METRIC_HISTOGRAM) {
                kqvm_metrics_put_sample(b, f, s, "", NULL);
                kqvm_metrics_put_number(b, s->value);
                kqvm_metrics_put(b, "\n", 1);
                continue;
            }
            uint64_t below = 0;
            for (uint32_t j = 0; j < f->bound_count; j++) {
                below += s->buckets[j];
                kqvm_metrics_put_sample(b, f, s, "_bucket", &f->bounds[j]);
                kqvm_metrics_put_count(b, below);
                kqvm_metrics_put(b, "\n", 1);
            }
            double inf = INFINITY;
            kqvm_metrics_put_sample(b, f, s, "_bucket", &inf);
            kqvm_metrics_put_count(b, s->count);
            kqvm_metrics_put(b, "\n", 1);
            kqvm_metrics_put_sample(b, f, s, "_sum", NULL);
            kqvm_metrics_put_number(b, s->value);
            kqvm_metrics_put(b, "\n", 1);
            kqvm_metrics_put_sample(b, f, s, "_count", NULL);
            kqvm_metrics_put_count(b, s->count);
            kqvm_metrics_put(b, "\n", 1);
        }
    }
}

/* ---- The natives ---------------------------------------------------------------------------- */

static void kqvm_metrics_write_i64(kqvm_cpu_t* cpu, size_t delta, int64_t v) {
    kqvm_native_write_stack(cpu, delta, kqvm_val_i64(KQVM_TYPE_INT64, v));
}

static void kqvm_metrics_write_string(kqvm_cpu_t* cpu, size_t delta, const char* s, size_t len) {
    uint64_t addr = kqvm_cpu_alloc_string_result(cpu, s, len);
    kqvm_native_write_stack(cpu, delta, kqvm_val_address(KQVM_TYPE_STRING, addr));
}

/* metrics_register(name: string, kind: int32, help: string, label_names: array<string>,
 * bounds: array<float64>) -> int64: the family's number, or a KQVM_METRICS_* code. The same
 * name, kind, label names and bounds give the same family. */
static int kqvm_native_metrics_register(kqvm_cpu_t* cpu) {
    size_t d0, d1, d2, d3, d4;
    kqvm_val_t name_v = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_val_t kind_v = kqvm_native_read_stack(cpu, d0, &d1);
    kqvm_val_t help_v = kqvm_native_read_stack(cpu, d0 + d1, &d2);
    kqvm_val_t labels_v = kqvm_native_read_stack(cpu, d0 + d1 + d2, &d3);
    kqvm_val_t bounds_v = kqvm_native_read_stack(cpu, d0 + d1 + d2 + d3, &d4);
    size_t reply = d0 + d1 + d2 + d3 + d4;

    char* name = kqvm_metrics_copy_string(cpu, name_v.as.u64);
    char* help = kqvm_metrics_copy_string(cpu, help_v.as.u64);
    char** labels = NULL;
    uint32_t label_count = 0;
    double* bounds = NULL;
    uint32_t bound_count = 0;
    int64_t result = KQVM_METRICS_NO_MEMORY;
    int kind = (int)kind_v.as.i64;
    if (name != NULL && help != NULL && kind >= KQVM_METRIC_COUNTER && kind <= KQVM_METRIC_HISTOGRAM &&
        kqvm_metrics_copy_strings(cpu, labels_v.as.u64, &labels, &label_count) &&
        kqvm_metrics_copy_floats(cpu, bounds_v.as.u64, &bounds, &bound_count)) {
        if (kind != KQVM_METRIC_HISTOGRAM) {
            pal_free(bounds);
            bounds = NULL;
            bound_count = 0;
        }
        pal_mutex_t* m = kqvm_metrics_lock();
        result = kqvm_metrics_family_of(&name, kind, &help, &labels, label_count, &bounds, bound_count);
        pal_mutex_unlock(m);
    }
    pal_free(name);
    pal_free(help);
    kqvm_metrics_free_strings(labels, label_count);
    pal_free(bounds);
    kqvm_metrics_write_i64(cpu, reply, result);
    return 1;
}

/* metrics_series(family: int64, label_values: array<string>) -> int64: the series' number, or
 * a KQVM_METRICS_* code. */
static int kqvm_native_metrics_series(kqvm_cpu_t* cpu) {
    size_t d0, d1;
    kqvm_val_t family_v = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_val_t values_v = kqvm_native_read_stack(cpu, d0, &d1);
    char** values = NULL;
    uint32_t value_count = 0;
    int64_t result = KQVM_METRICS_NO_MEMORY;
    if (kqvm_metrics_copy_strings(cpu, values_v.as.u64, &values, &value_count)) {
        pal_mutex_t* m = kqvm_metrics_lock();
        if (family_v.as.i64 < 0 || (uint64_t)family_v.as.i64 >= g_family_count) {
            result = KQVM_METRICS_BAD_LABELS;
        } else {
            result = kqvm_metrics_series_of((uint32_t)family_v.as.i64, &values, value_count);
        }
        pal_mutex_unlock(m);
    }
    kqvm_metrics_free_strings(values, value_count);
    kqvm_metrics_write_i64(cpu, d0 + d1, result);
    return 1;
}

/* metrics_find(name: string) -> int64: the family `name`, -1 when none was registered; makes
 * nothing. */
static int kqvm_native_metrics_find(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t name_v = kqvm_native_read_stack(cpu, 0, &d0);
    int64_t result = -1;
    char* name = kqvm_metrics_copy_string(cpu, name_v.as.u64);
    if (name != NULL) {
        pal_mutex_t* m = kqvm_metrics_lock();
        for (uint32_t i = 0; i < g_family_count; i++) {
            if (strcmp(g_families[i].name, name) == 0) {
                result = (int64_t)i;
                break;
            }
        }
        pal_mutex_unlock(m);
    }
    pal_free(name);
    kqvm_metrics_write_i64(cpu, d0, result);
    return 1;
}

/* The series `id` under the lock, NULL for a number no series has. */
static kqvm_metric_series_t* kqvm_metrics_series_at(int64_t id) {
    if (id < 0 || (uint64_t)id >= g_series_count) {
        return NULL;
    }
    return &g_series[id];
}

/* metrics_add(series: int64, delta: float64), metrics_set(series: int64, value: float64),
 * metrics_observe(series: int64, value: float64). */
static int kqvm_native_metrics_update(kqvm_cpu_t* cpu, uint32_t native_id) {
    size_t d0, d1;
    kqvm_val_t id_v = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_val_t value_v = kqvm_native_read_stack(cpu, d0, &d1);
    double v = value_v.as.f64;
    pal_mutex_t* m = kqvm_metrics_lock();
    kqvm_metric_series_t* s = kqvm_metrics_series_at(id_v.as.i64);
    if (s != NULL) {
        const kqvm_metric_family_t* f = &g_families[s->family];
        if (native_id == KQVM_NATIVE_ID_METRICS_ADD) {
            s->value += v;
        } else if (native_id == KQVM_NATIVE_ID_METRICS_SET) {
            s->value = v;
        } else if (f->kind == KQVM_METRIC_HISTOGRAM) {
            /* the first bound the value is not over; past the last, the +Inf bucket alone */
            for (uint32_t j = 0; j < f->bound_count; j++) {
                if (v <= f->bounds[j]) {
                    s->buckets[j]++;
                    break;
                }
            }
            s->count++;
            s->value += v;
        }
    }
    pal_mutex_unlock(m);
    return 1;
}

/* metrics_value(series: int64) -> float64: a counter's or a gauge's value; a histogram's
 * count of observations. */
static int kqvm_native_metrics_value(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t id_v = kqvm_native_read_stack(cpu, 0, &d0);
    double v = 0.0;
    pal_mutex_t* m = kqvm_metrics_lock();
    kqvm_metric_series_t* s = kqvm_metrics_series_at(id_v.as.i64);
    if (s != NULL) {
        v = g_families[s->family].kind == KQVM_METRIC_HISTOGRAM ? (double)s->count : s->value;
    }
    pal_mutex_unlock(m);
    kqvm_native_write_stack(cpu, d0, kqvm_val_f64(v));
    return 1;
}

/* metrics_text() -> string: every family in the text exposition format. */
static int kqvm_native_metrics_text(kqvm_cpu_t* cpu) {
    kqvm_metrics_buf_t b = {NULL, 0, 0, 0};
    pal_mutex_t* m = kqvm_metrics_lock();
    kqvm_metrics_write_text(&b);
    pal_mutex_unlock(m);
    if (b.failed) {
        b.len = 0;
    }
    kqvm_metrics_write_string(cpu, 0, b.data != NULL ? b.data : "", b.len);
    free(b.data);
    return 1;
}

/* health_set(probe: int32, component: string, ok: bool, reason: string): the state of a
 * component for a probe (0 readiness, 1 liveness); the last one set holds. */
static int kqvm_native_health_set(kqvm_cpu_t* cpu) {
    size_t d0, d1, d2, d3;
    kqvm_val_t probe_v = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_val_t component_v = kqvm_native_read_stack(cpu, d0, &d1);
    kqvm_val_t ok_v = kqvm_native_read_stack(cpu, d0 + d1, &d2);
    kqvm_val_t reason_v = kqvm_native_read_stack(cpu, d0 + d1 + d2, &d3);
    int probe = probe_v.as.i64 == 1 ? 1 : 0;
    char* component = kqvm_metrics_copy_string(cpu, component_v.as.u64);
    char* reason = kqvm_metrics_copy_string(cpu, reason_v.as.u64);
    if (component != NULL && reason != NULL) {
        pal_mutex_t* m = kqvm_metrics_lock();
        kqvm_health_entry_t* e = NULL;
        for (uint32_t i = 0; i < g_health_count[probe]; i++) {
            if (strcmp(g_health[probe][i].component, component) == 0) {
                e = &g_health[probe][i];
                break;
            }
        }
        if (e == NULL && kqvm_metrics_grow((void**)&g_health[probe], &g_health_cap[probe], g_health_count[probe],
                                           sizeof(kqvm_health_entry_t))) {
            e = &g_health[probe][g_health_count[probe]++];
            e->component = component;
            e->reason = NULL;
            component = NULL;
        }
        if (e != NULL) {
            pal_free(e->reason);
            e->reason = reason;
            e->ok = ok_v.as.u64 != 0;
            reason = NULL;
        }
        pal_mutex_unlock(m);
    }
    pal_free(component);
    pal_free(reason);
    return 1;
}

/* A field of a line of health_report: its line breaks and tabs as spaces. */
static void kqvm_health_put_field(kqvm_metrics_buf_t* b, const char* s) {
    for (const char* p = s; *p != '\0'; p++) {
        kqvm_metrics_put(b, (*p == '\n' || *p == '\r' || *p == '\t') ? " " : p, 1);
    }
}

/* health_report(probe: int32) -> string: one line per component, in the order they were first
 * set: `1` or `0`, a tab, the component, a tab, the reason (their tabs and line breaks as
 * spaces). */
static int kqvm_native_health_report(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t probe_v = kqvm_native_read_stack(cpu, 0, &d0);
    int probe = probe_v.as.i64 == 1 ? 1 : 0;
    kqvm_metrics_buf_t b = {NULL, 0, 0, 0};
    pal_mutex_t* m = kqvm_metrics_lock();
    for (uint32_t i = 0; i < g_health_count[probe]; i++) {
        const kqvm_health_entry_t* e = &g_health[probe][i];
        kqvm_metrics_put(&b, e->ok ? "1\t" : "0\t", 2);
        kqvm_health_put_field(&b, e->component);
        kqvm_metrics_put(&b, "\t", 1);
        kqvm_health_put_field(&b, e->reason);
        kqvm_metrics_put(&b, "\n", 1);
    }
    pal_mutex_unlock(m);
    if (b.failed) {
        b.len = 0;
    }
    kqvm_metrics_write_string(cpu, d0, b.data != NULL ? b.data : "", b.len);
    free(b.data);
    return 1;
}

int kqvm_native_dispatch_metrics(kqvm_cpu_t* cpu, uint32_t native_id) {
    switch (native_id) {
        case KQVM_NATIVE_ID_METRICS_REGISTER: return kqvm_native_metrics_register(cpu);
        case KQVM_NATIVE_ID_METRICS_SERIES: return kqvm_native_metrics_series(cpu);
        case KQVM_NATIVE_ID_METRICS_ADD:
        case KQVM_NATIVE_ID_METRICS_SET:
        case KQVM_NATIVE_ID_METRICS_OBSERVE: return kqvm_native_metrics_update(cpu, native_id);
        case KQVM_NATIVE_ID_METRICS_VALUE: return kqvm_native_metrics_value(cpu);
        case KQVM_NATIVE_ID_METRICS_TEXT: return kqvm_native_metrics_text(cpu);
        case KQVM_NATIVE_ID_HEALTH_SET: return kqvm_native_health_set(cpu);
        case KQVM_NATIVE_ID_HEALTH_REPORT: return kqvm_native_health_report(cpu);
        case KQVM_NATIVE_ID_METRICS_FIND: return kqvm_native_metrics_find(cpu);
        default:
            cpu->fault_opcode = KQVM_OP_CALLN;
            cpu->status = KQVM_STATUS_FAULTED;
            return 0;
    }
}
