/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* JSON tree for the DAP server -- see include/kqvm/dap_json.h. */

#include "kqvm/kqvm_config.h"

#if KQVM_ENABLE_DEBUG

#include "kqvm/dap_json.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- Construction -------------------------------------------------------- */

static kqvm_json_t* kqvm_json_new(kqvm_json_kind_t kind) {
    kqvm_json_t* v = (kqvm_json_t*)calloc(1, sizeof(kqvm_json_t));
    if (v != NULL) {
        v->kind = kind;
    }
    return v;
}

kqvm_json_t* kqvm_json_null(void) { return kqvm_json_new(KQVM_JSON_NULL); }

kqvm_json_t* kqvm_json_bool(int b) {
    kqvm_json_t* v = kqvm_json_new(KQVM_JSON_BOOL);
    if (v != NULL) {
        v->boolean = b ? 1 : 0;
    }
    return v;
}

kqvm_json_t* kqvm_json_int(int64_t i) {
    kqvm_json_t* v = kqvm_json_new(KQVM_JSON_NUMBER);
    if (v != NULL) {
        v->is_int = 1;
        v->i64 = i;
        v->num = (double)i;
    }
    return v;
}

kqvm_json_t* kqvm_json_double(double d) {
    kqvm_json_t* v = kqvm_json_new(KQVM_JSON_NUMBER);
    if (v != NULL) {
        v->num = d;
    }
    return v;
}

kqvm_json_t* kqvm_json_string_n(const char* s, size_t len) {
    kqvm_json_t* v = kqvm_json_new(KQVM_JSON_STRING);
    if (v == NULL) {
        return NULL;
    }
    v->str = (char*)malloc(len + 1);
    if (v->str == NULL) {
        free(v);
        return NULL;
    }
    if (len > 0) {
        memcpy(v->str, s, len);
    }
    v->str[len] = '\0';
    v->len = len;
    return v;
}

kqvm_json_t* kqvm_json_string(const char* s) {
    return kqvm_json_string_n(s != NULL ? s : "", s != NULL ? strlen(s) : 0);
}

kqvm_json_t* kqvm_json_array(void) { return kqvm_json_new(KQVM_JSON_ARRAY); }
kqvm_json_t* kqvm_json_object(void) { return kqvm_json_new(KQVM_JSON_OBJECT); }

static int kqvm_json_grow(kqvm_json_t* c) {
    if (c->count < c->capacity) {
        return 1;
    }
    size_t cap = c->capacity == 0 ? 4 : c->capacity * 2;
    kqvm_json_t** items = (kqvm_json_t**)realloc(c->items, cap * sizeof(kqvm_json_t*));
    if (items == NULL) {
        return 0;
    }
    c->items = items;
    if (c->kind == KQVM_JSON_OBJECT) {
        char** keys = (char**)realloc(c->keys, cap * sizeof(char*));
        if (keys == NULL) {
            return 0;
        }
        c->keys = keys;
    }
    c->capacity = cap;
    return 1;
}

void kqvm_json_push(kqvm_json_t* array, kqvm_json_t* value) {
    if (array == NULL || value == NULL || array->kind != KQVM_JSON_ARRAY || !kqvm_json_grow(array)) {
        kqvm_json_free(value);
        return;
    }
    array->items[array->count++] = value;
}

void kqvm_json_set(kqvm_json_t* object, const char* key, kqvm_json_t* value) {
    if (object == NULL || key == NULL || value == NULL || object->kind != KQVM_JSON_OBJECT) {
        kqvm_json_free(value);
        return;
    }
    for (size_t i = 0; i < object->count; i++) {
        if (strcmp(object->keys[i], key) == 0) {
            kqvm_json_free(object->items[i]);
            object->items[i] = value;
            return;
        }
    }
    if (!kqvm_json_grow(object)) {
        kqvm_json_free(value);
        return;
    }
    size_t klen = strlen(key);
    char* k = (char*)malloc(klen + 1);
    if (k == NULL) {
        kqvm_json_free(value);
        return;
    }
    memcpy(k, key, klen + 1);
    object->keys[object->count] = k;
    object->items[object->count] = value;
    object->count++;
}

/* ---- Reading ------------------------------------------------------------- */

kqvm_json_t* kqvm_json_get(const kqvm_json_t* object, const char* key) {
    if (object == NULL || object->kind != KQVM_JSON_OBJECT) {
        return NULL;
    }
    for (size_t i = 0; i < object->count; i++) {
        if (strcmp(object->keys[i], key) == 0) {
            return object->items[i];
        }
    }
    return NULL;
}

const char* kqvm_json_get_string(const kqvm_json_t* object, const char* key) {
    kqvm_json_t* v = kqvm_json_get(object, key);
    return (v != NULL && v->kind == KQVM_JSON_STRING) ? v->str : NULL;
}

int64_t kqvm_json_get_int(const kqvm_json_t* object, const char* key, int64_t fallback) {
    kqvm_json_t* v = kqvm_json_get(object, key);
    if (v == NULL || v->kind != KQVM_JSON_NUMBER) {
        return fallback;
    }
    return v->is_int ? v->i64 : (int64_t)v->num;
}

int kqvm_json_get_bool(const kqvm_json_t* object, const char* key, int fallback) {
    kqvm_json_t* v = kqvm_json_get(object, key);
    return (v != NULL && v->kind == KQVM_JSON_BOOL) ? v->boolean : fallback;
}

void kqvm_json_free(kqvm_json_t* v) {
    if (v == NULL) {
        return;
    }
    for (size_t i = 0; i < v->count; i++) {
        kqvm_json_free(v->items[i]);
        if (v->keys != NULL) {
            free(v->keys[i]);
        }
    }
    free(v->items);
    free(v->keys);
    free(v->str);
    free(v);
}

/* ---- Parsing ------------------------------------------------------------- */

typedef struct {
    const char* p;
    const char* end;
    int depth;
} kqvm_json_in_t;

#define KQVM_JSON_MAX_DEPTH 128

static void kqvm_json_ws(kqvm_json_in_t* in) {
    while (in->p < in->end && (*in->p == ' ' || *in->p == '\t' || *in->p == '\n' || *in->p == '\r')) {
        in->p++;
    }
}

static kqvm_json_t* kqvm_json_value(kqvm_json_in_t* in);

/* Growable byte buffer used by the string decoder and the writer. */
typedef struct {
    char* data;
    size_t len;
    size_t cap;
    int failed;
} kqvm_json_buf_t;

static void kqvm_json_buf_put(kqvm_json_buf_t* b, const char* s, size_t n) {
    if (b->failed) {
        return;
    }
    if (b->len + n + 1 > b->cap) {
        size_t cap = b->cap == 0 ? 64 : b->cap;
        while (b->len + n + 1 > cap) {
            cap *= 2;
        }
        char* d = (char*)realloc(b->data, cap);
        if (d == NULL) {
            b->failed = 1;
            return;
        }
        b->data = d;
        b->cap = cap;
    }
    if (n > 0) {
        /* an empty text may be a null pointer, which memcpy may not be given */
        memcpy(b->data + b->len, s, n);
    }
    b->len += n;
    b->data[b->len] = '\0';
}

static void kqvm_json_buf_putc(kqvm_json_buf_t* b, char c) {
    kqvm_json_buf_put(b, &c, 1);
}

static void kqvm_json_utf8(kqvm_json_buf_t* b, uint32_t cp) {
    char out[4];
    size_t n;
    if (cp < 0x80) {
        out[0] = (char)cp;
        n = 1;
    } else if (cp < 0x800) {
        out[0] = (char)(0xC0 | (cp >> 6));
        out[1] = (char)(0x80 | (cp & 0x3F));
        n = 2;
    } else if (cp < 0x10000) {
        out[0] = (char)(0xE0 | (cp >> 12));
        out[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[2] = (char)(0x80 | (cp & 0x3F));
        n = 3;
    } else {
        out[0] = (char)(0xF0 | (cp >> 18));
        out[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
        out[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[3] = (char)(0x80 | (cp & 0x3F));
        n = 4;
    }
    kqvm_json_buf_put(b, out, n);
}

static int kqvm_json_hex4(kqvm_json_in_t* in, uint32_t* out) {
    if (in->end - in->p < 4) {
        return 0;
    }
    uint32_t v = 0;
    for (int i = 0; i < 4; i++) {
        char c = in->p[i];
        v <<= 4;
        if (c >= '0' && c <= '9') v |= (uint32_t)(c - '0');
        else if (c >= 'a' && c <= 'f') v |= (uint32_t)(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') v |= (uint32_t)(c - 'A' + 10);
        else return 0;
    }
    in->p += 4;
    *out = v;
    return 1;
}

static kqvm_json_t* kqvm_json_string_value(kqvm_json_in_t* in) {
    in->p++; /* opening quote */
    kqvm_json_buf_t b = {0};
    while (in->p < in->end && *in->p != '"') {
        char c = *in->p++;
        if ((unsigned char)c < 0x20) {
            free(b.data);
            return NULL;
        }
        if (c != '\\') {
            kqvm_json_buf_putc(&b, c);
            continue;
        }
        if (in->p >= in->end) {
            free(b.data);
            return NULL;
        }
        char e = *in->p++;
        switch (e) {
            case '"': kqvm_json_buf_putc(&b, '"'); break;
            case '\\': kqvm_json_buf_putc(&b, '\\'); break;
            case '/': kqvm_json_buf_putc(&b, '/'); break;
            case 'b': kqvm_json_buf_putc(&b, '\b'); break;
            case 'f': kqvm_json_buf_putc(&b, '\f'); break;
            case 'n': kqvm_json_buf_putc(&b, '\n'); break;
            case 'r': kqvm_json_buf_putc(&b, '\r'); break;
            case 't': kqvm_json_buf_putc(&b, '\t'); break;
            case 'u': {
                uint32_t cp;
                if (!kqvm_json_hex4(in, &cp)) {
                    free(b.data);
                    return NULL;
                }
                if (cp >= 0xD800 && cp <= 0xDBFF && in->end - in->p >= 6 && in->p[0] == '\\' && in->p[1] == 'u') {
                    in->p += 2;
                    uint32_t lo;
                    if (!kqvm_json_hex4(in, &lo) || lo < 0xDC00 || lo > 0xDFFF) {
                        free(b.data);
                        return NULL;
                    }
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                }
                kqvm_json_utf8(&b, cp);
                break;
            }
            default:
                free(b.data);
                return NULL;
        }
    }
    if (in->p >= in->end || b.failed) {
        free(b.data);
        return NULL;
    }
    in->p++; /* closing quote */
    kqvm_json_t* v = kqvm_json_string_n(b.data != NULL ? b.data : "", b.len);
    free(b.data);
    return v;
}

static kqvm_json_t* kqvm_json_number_value(kqvm_json_in_t* in) {
    const char* start = in->p;
    int is_int = 1;
    if (in->p < in->end && *in->p == '-') in->p++;
    while (in->p < in->end && *in->p >= '0' && *in->p <= '9') in->p++;
    if (in->p < in->end && *in->p == '.') {
        is_int = 0;
        in->p++;
        while (in->p < in->end && *in->p >= '0' && *in->p <= '9') in->p++;
    }
    if (in->p < in->end && (*in->p == 'e' || *in->p == 'E')) {
        is_int = 0;
        in->p++;
        if (in->p < in->end && (*in->p == '+' || *in->p == '-')) in->p++;
        while (in->p < in->end && *in->p >= '0' && *in->p <= '9') in->p++;
    }
    size_t n = (size_t)(in->p - start);
    if (n == 0 || n > 63) {
        return NULL;
    }
    char tmp[64];
    memcpy(tmp, start, n);
    tmp[n] = '\0';
    char* endp;
    double d = strtod(tmp, &endp);
    if (endp == tmp) {
        return NULL;
    }
    if (is_int) {
        long long ll = strtoll(tmp, &endp, 10);
        if (*endp == '\0') {
            return kqvm_json_int((int64_t)ll);
        }
    }
    return kqvm_json_double(d);
}

static int kqvm_json_literal(kqvm_json_in_t* in, const char* word) {
    size_t n = strlen(word);
    if ((size_t)(in->end - in->p) < n || memcmp(in->p, word, n) != 0) {
        return 0;
    }
    in->p += n;
    return 1;
}

static kqvm_json_t* kqvm_json_value(kqvm_json_in_t* in) {
    kqvm_json_ws(in);
    if (in->p >= in->end || in->depth > KQVM_JSON_MAX_DEPTH) {
        return NULL;
    }
    char c = *in->p;
    if (c == '{') {
        in->p++;
        in->depth++;
        kqvm_json_t* obj = kqvm_json_object();
        kqvm_json_ws(in);
        if (in->p < in->end && *in->p == '}') {
            in->p++;
            in->depth--;
            return obj;
        }
        for (;;) {
            kqvm_json_ws(in);
            if (in->p >= in->end || *in->p != '"') break;
            kqvm_json_t* key = kqvm_json_string_value(in);
            if (key == NULL) break;
            kqvm_json_ws(in);
            if (in->p >= in->end || *in->p != ':') {
                kqvm_json_free(key);
                break;
            }
            in->p++;
            kqvm_json_t* val = kqvm_json_value(in);
            if (val == NULL) {
                kqvm_json_free(key);
                break;
            }
            kqvm_json_set(obj, key->str, val);
            kqvm_json_free(key);
            kqvm_json_ws(in);
            if (in->p < in->end && *in->p == ',') {
                in->p++;
                continue;
            }
            if (in->p < in->end && *in->p == '}') {
                in->p++;
                in->depth--;
                return obj;
            }
            break;
        }
        kqvm_json_free(obj);
        return NULL;
    }
    if (c == '[') {
        in->p++;
        in->depth++;
        kqvm_json_t* arr = kqvm_json_array();
        kqvm_json_ws(in);
        if (in->p < in->end && *in->p == ']') {
            in->p++;
            in->depth--;
            return arr;
        }
        for (;;) {
            kqvm_json_t* val = kqvm_json_value(in);
            if (val == NULL) break;
            kqvm_json_push(arr, val);
            kqvm_json_ws(in);
            if (in->p < in->end && *in->p == ',') {
                in->p++;
                continue;
            }
            if (in->p < in->end && *in->p == ']') {
                in->p++;
                in->depth--;
                return arr;
            }
            break;
        }
        kqvm_json_free(arr);
        return NULL;
    }
    if (c == '"') return kqvm_json_string_value(in);
    if (c == '-' || (c >= '0' && c <= '9')) return kqvm_json_number_value(in);
    if (kqvm_json_literal(in, "true")) return kqvm_json_bool(1);
    if (kqvm_json_literal(in, "false")) return kqvm_json_bool(0);
    if (kqvm_json_literal(in, "null")) return kqvm_json_null();
    return NULL;
}

kqvm_json_t* kqvm_json_parse(const char* text, size_t len) {
    kqvm_json_in_t in = {text, text + len, 0};
    kqvm_json_t* v = kqvm_json_value(&in);
    if (v == NULL) {
        return NULL;
    }
    kqvm_json_ws(&in);
    if (in.p != in.end) {
        kqvm_json_free(v);
        return NULL;
    }
    return v;
}

/* ---- Writing ------------------------------------------------------------- */

/* A non-ASCII character, written as \uXXXX (a surrogate pair above
 * U+FFFF), never raw UTF-8: the whole message is
 * then ASCII, so its Content-Length counts characters and bytes alike --
 * the koloq-dbg TUI frames by string length, and waited forever on a message
 * holding an accented word in raw UTF-8. An invalid sequence is U+FFFD.
 * Returns the bytes consumed. */
static size_t kqvm_json_write_non_ascii(kqvm_json_buf_t* b, const unsigned char* p, size_t left) {
    uint32_t cp = 0xFFFD;
    size_t n = 1;
    unsigned char c = p[0];
    size_t need = c >= 0xF0 && c < 0xF5 ? 4 : c >= 0xE0 ? 3 : c >= 0xC2 && c < 0xE0 ? 2 : 0;
    if (need != 0 && need <= left) {
        uint32_t v = need == 2 ? (c & 0x1F) : need == 3 ? (c & 0x0F) : (c & 0x07);
        size_t k = 1;
        while (k < need && (p[k] & 0xC0) == 0x80) {
            v = (v << 6) | (p[k] & 0x3F);
            k++;
        }
        int overlong = (need == 3 && v < 0x800) || (need == 4 && v < 0x10000);
        if (k == need && !overlong && v <= 0x10FFFF && !(v >= 0xD800 && v <= 0xDFFF)) {
            cp = v;
            n = need;
        }
    }
    char esc[16];
    if (cp >= 0x10000) {
        cp -= 0x10000;
        snprintf(esc, sizeof(esc), "\\u%04x\\u%04x", 0xD800 + (unsigned)(cp >> 10), 0xDC00 + (unsigned)(cp & 0x3FF));
        kqvm_json_buf_put(b, esc, 12);
    } else {
        snprintf(esc, sizeof(esc), "\\u%04x", (unsigned)cp);
        kqvm_json_buf_put(b, esc, 6);
    }
    return n;
}

static void kqvm_json_write_string(kqvm_json_buf_t* b, const char* s, size_t len) {
    kqvm_json_buf_putc(b, '"');
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        switch (c) {
            case '"': kqvm_json_buf_put(b, "\\\"", 2); break;
            case '\\': kqvm_json_buf_put(b, "\\\\", 2); break;
            case '\n': kqvm_json_buf_put(b, "\\n", 2); break;
            case '\r': kqvm_json_buf_put(b, "\\r", 2); break;
            case '\t': kqvm_json_buf_put(b, "\\t", 2); break;
            case '\b': kqvm_json_buf_put(b, "\\b", 2); break;
            case '\f': kqvm_json_buf_put(b, "\\f", 2); break;
            default:
                if (c < 0x20) {
                    char esc[8];
                    snprintf(esc, sizeof(esc), "\\u%04x", c);
                    kqvm_json_buf_put(b, esc, 6);
                } else if (c < 0x80) {
                    kqvm_json_buf_putc(b, (char)c);
                } else {
                    i += kqvm_json_write_non_ascii(b, (const unsigned char*)s + i, len - i) - 1;
                }
        }
    }
    kqvm_json_buf_putc(b, '"');
}

static void kqvm_json_write_value(kqvm_json_buf_t* b, const kqvm_json_t* v) {
    if (v == NULL) {
        kqvm_json_buf_put(b, "null", 4);
        return;
    }
    switch (v->kind) {
        case KQVM_JSON_NULL: kqvm_json_buf_put(b, "null", 4); break;
        case KQVM_JSON_BOOL: v->boolean ? kqvm_json_buf_put(b, "true", 4) : kqvm_json_buf_put(b, "false", 5); break;
        case KQVM_JSON_NUMBER: {
            char num[40];
            int n;
            if (v->is_int) {
                n = snprintf(num, sizeof(num), "%lld", (long long)v->i64);
            } else if (isfinite(v->num)) {
                n = snprintf(num, sizeof(num), "%.17g", v->num);
            } else {
                n = snprintf(num, sizeof(num), "null"); /* JSON has no NaN/Inf */
            }
            kqvm_json_buf_put(b, num, (size_t)n);
            break;
        }
        case KQVM_JSON_STRING: kqvm_json_write_string(b, v->str, v->len); break;
        case KQVM_JSON_ARRAY:
            kqvm_json_buf_putc(b, '[');
            for (size_t i = 0; i < v->count; i++) {
                if (i > 0) kqvm_json_buf_putc(b, ',');
                kqvm_json_write_value(b, v->items[i]);
            }
            kqvm_json_buf_putc(b, ']');
            break;
        case KQVM_JSON_OBJECT:
            kqvm_json_buf_putc(b, '{');
            for (size_t i = 0; i < v->count; i++) {
                if (i > 0) kqvm_json_buf_putc(b, ',');
                kqvm_json_write_string(b, v->keys[i], strlen(v->keys[i]));
                kqvm_json_buf_putc(b, ':');
                kqvm_json_write_value(b, v->items[i]);
            }
            kqvm_json_buf_putc(b, '}');
            break;
    }
}

char* kqvm_json_write(const kqvm_json_t* value, size_t* out_len) {
    kqvm_json_buf_t b = {0};
    kqvm_json_write_value(&b, value);
    if (b.failed || b.data == NULL) {
        free(b.data);
        return NULL;
    }
    if (out_len != NULL) {
        *out_len = b.len;
    }
    return b.data;
}

#endif /* KQVM_ENABLE_DEBUG */
