/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
#ifndef KQVM_DAP_JSON_H
#define KQVM_DAP_JSON_H

/* A small JSON tree for the DAP server: what the
 * Debug Adapter Protocol needs and no more -- parse a request, build a
 * response or an event, write it out. Only `kqvm-dbg` uses it (KQVM_ENABLE_DEBUG).
 *
 * Numbers keep both views: `num` (double) and, when the text was an integer
 * that fits, `is_int` + `i64`, so ids and line numbers survive exactly.
 * Objects keep insertion order (DAP clients do not care, but diffing a
 * transcript does). Every node is heap-allocated; kqvm_json_free releases a
 * whole tree.
 */

#include <stddef.h>
#include <stdint.h>

typedef enum {
    KQVM_JSON_NULL,
    KQVM_JSON_BOOL,
    KQVM_JSON_NUMBER,
    KQVM_JSON_STRING,
    KQVM_JSON_ARRAY,
    KQVM_JSON_OBJECT
} kqvm_json_kind_t;

typedef struct kqvm_json kqvm_json_t;

struct kqvm_json {
    kqvm_json_kind_t kind;
    int boolean;
    double num;
    int is_int;
    int64_t i64;
    char* str;          /* STRING: NUL-terminated UTF-8 (may contain NULs; see len) */
    size_t len;         /* STRING: byte length */
    /* ARRAY / OBJECT children, in order; `keys` only for OBJECT. */
    kqvm_json_t** items;
    char** keys;
    size_t count;
    size_t capacity;
};

/* Parsing: NULL on malformed input. */
kqvm_json_t* kqvm_json_parse(const char* text, size_t len);

/* Constructors. */
kqvm_json_t* kqvm_json_null(void);
kqvm_json_t* kqvm_json_bool(int b);
kqvm_json_t* kqvm_json_int(int64_t v);
kqvm_json_t* kqvm_json_double(double v);
kqvm_json_t* kqvm_json_string(const char* s);
kqvm_json_t* kqvm_json_string_n(const char* s, size_t len);
kqvm_json_t* kqvm_json_array(void);
kqvm_json_t* kqvm_json_object(void);

/* Building: the container takes ownership of `value`. set replaces a key. */
void kqvm_json_push(kqvm_json_t* array, kqvm_json_t* value);
void kqvm_json_set(kqvm_json_t* object, const char* key, kqvm_json_t* value);

/* Reading: NULL / defaults when absent or of another kind. */
kqvm_json_t* kqvm_json_get(const kqvm_json_t* object, const char* key);
const char* kqvm_json_get_string(const kqvm_json_t* object, const char* key);
int64_t kqvm_json_get_int(const kqvm_json_t* object, const char* key, int64_t fallback);
int kqvm_json_get_bool(const kqvm_json_t* object, const char* key, int fallback);

/* Serialising: a malloc'd NUL-terminated string (caller frees), *out_len its
 * byte length. */
char* kqvm_json_write(const kqvm_json_t* value, size_t* out_len);

void kqvm_json_free(kqvm_json_t* value);

#endif /* KQVM_DAP_JSON_H */
