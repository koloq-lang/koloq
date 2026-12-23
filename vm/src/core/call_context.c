/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* The call context and its cancellation token (call_context.h). */
#include "kqvm/call_context.h"

#include <stdlib.h>
#include <string.h>

#include "kqvm/pal.h"

#if defined(_MSC_VER)
#include <windows.h>
static uint32_t kqvm_cc_add(uint32_t* p, int32_t d) {
    return (uint32_t)InterlockedExchangeAdd((volatile LONG*)p, (LONG)d) + (uint32_t)d;
}
static uint8_t kqvm_cc_load8(const uint8_t* p) {
    return *(volatile const uint8_t*)p;
}
static uint8_t kqvm_cc_swap8(uint8_t* p, uint8_t v) {
    return (uint8_t)InterlockedExchange8((volatile char*)p, (char)v);
}
#else
static uint32_t kqvm_cc_add(uint32_t* p, int32_t d) {
    return __atomic_add_fetch(p, (uint32_t)d, __ATOMIC_ACQ_REL);
}
static uint8_t kqvm_cc_load8(const uint8_t* p) {
    return __atomic_load_n(p, __ATOMIC_ACQUIRE);
}
static uint8_t kqvm_cc_swap8(uint8_t* p, uint8_t v) {
    return __atomic_exchange_n(p, v, __ATOMIC_ACQ_REL);
}
#endif

kqvm_cancel_token_t* kqvm_cancel_token_new(kqvm_cancel_token_t* parent, uint64_t correlation) {
    kqvm_cancel_token_t* t = (kqvm_cancel_token_t*)pal_alloc(sizeof(kqvm_cancel_token_t));
    if (t == NULL) {
        return NULL;
    }
    t->refs = 1;
    t->cancelled = 0;
    t->correlation = correlation;
    t->parent = parent;
    if (parent != NULL) {
        kqvm_cancel_token_retain(parent);
    }
    return t;
}

void kqvm_cancel_token_retain(kqvm_cancel_token_t* token) {
    if (token != NULL) {
        (void)kqvm_cc_add(&token->refs, 1);
    }
}

void kqvm_cancel_token_release(kqvm_cancel_token_t* token) {
    while (token != NULL && kqvm_cc_add(&token->refs, -1) == 0) {
        kqvm_cancel_token_t* parent = token->parent;
        pal_free(token);
        token = parent;   /* the reference this one held */
    }
}

int kqvm_cancel_token_shared(kqvm_cancel_token_t* token) {
    return token != NULL && kqvm_cc_add(&token->refs, 0) > 1u;
}

int kqvm_cancel_token_cancel(kqvm_cancel_token_t* token) {
    return token != NULL && kqvm_cc_swap8(&token->cancelled, 1) == 0;
}

int kqvm_cancel_token_cancelled(const kqvm_cancel_token_t* token) {
    for (; token != NULL; token = token->parent) {
        if (kqvm_cc_load8(&token->cancelled)) {
            return 1;
        }
    }
    return 0;
}

void kqvm_call_context_retain(kqvm_call_context_t* ctx) {
    if (ctx != NULL) {
        (void)kqvm_cc_add(&ctx->refs, 1);
    }
}

void kqvm_call_context_release(kqvm_call_context_t* ctx) {
    if (ctx == NULL || kqvm_cc_add(&ctx->refs, -1) != 0) {
        return;
    }
    for (uint8_t i = 0; i < ctx->count; i++) {
        pal_free(ctx->values[i].key);
        pal_free(ctx->values[i].value);
    }
    pal_free(ctx);
}

const char* kqvm_call_context_get(const kqvm_call_context_t* ctx, const char* key, size_t key_len, size_t* len) {
    for (uint8_t i = 0; ctx != NULL && i < ctx->count; i++) {
        const kqvm_call_value_t* v = &ctx->values[i];
        if (v->key_len == key_len && memcmp(v->key, key, key_len) == 0) {
            *len = v->value_len;
            return v->value;
        }
    }
    *len = 0;
    return NULL;
}

static char* kqvm_cc_dup(const char* s, size_t n) {
    char* d = (char*)pal_alloc(n > 0 ? n : 1);
    if (d != NULL && n > 0) {
        memcpy(d, s, n);
    }
    return d;
}

/* A copy of `ctx`'s values (NULL: none), one reference; NULL when out of memory. */
static kqvm_call_context_t* kqvm_cc_copy(const kqvm_call_context_t* ctx) {
    kqvm_call_context_t* c = (kqvm_call_context_t*)pal_alloc(sizeof(kqvm_call_context_t));
    if (c == NULL) {
        return NULL;
    }
    memset(c, 0, sizeof(*c));
    c->refs = 1;
    for (uint8_t i = 0; ctx != NULL && i < ctx->count; i++) {
        const kqvm_call_value_t* v = &ctx->values[i];
        char* k = kqvm_cc_dup(v->key, v->key_len);
        char* val = kqvm_cc_dup(v->value, v->value_len);
        if (k == NULL || val == NULL) {
            pal_free(k);
            pal_free(val);
            kqvm_call_context_release(c);
            return NULL;
        }
        c->values[c->count].key = k;
        c->values[c->count].key_len = v->key_len;
        c->values[c->count].value = val;
        c->values[c->count].value_len = v->value_len;
        c->count++;
    }
    return c;
}

kqvm_call_context_t* kqvm_call_context_with(const kqvm_call_context_t* ctx, const char* key, size_t key_len,
                                          const char* value, size_t value_len) {
    if (key_len == 0 || key_len > KQVM_CALL_CONTEXT_BYTES || value_len > KQVM_CALL_CONTEXT_BYTES) {
        return NULL;
    }
    size_t unused;
    int present = kqvm_call_context_get(ctx, key, key_len, &unused) != NULL;
    if (!present && ctx != NULL && ctx->count >= KQVM_CALL_CONTEXT_VALUES) {
        return NULL;
    }
    kqvm_call_context_t* c = kqvm_cc_copy(ctx);
    if (c == NULL) {
        return NULL;
    }
    char* val = kqvm_cc_dup(value, value_len);
    if (val == NULL) {
        kqvm_call_context_release(c);
        return NULL;
    }
    uint8_t i = 0;
    while (i < c->count && !(c->values[i].key_len == key_len && memcmp(c->values[i].key, key, key_len) == 0)) {
        i++;
    }
    if (i < c->count) {
        pal_free(c->values[i].value);
    } else {
        char* k = kqvm_cc_dup(key, key_len);
        if (k == NULL) {
            pal_free(val);
            kqvm_call_context_release(c);
            return NULL;
        }
        c->values[i].key = k;
        c->values[i].key_len = (uint16_t)key_len;
        c->count++;
    }
    c->values[i].value = val;
    c->values[i].value_len = (uint16_t)value_len;
    return c;
}

/* ---- The call id and the trace of a message ---------------------------------------------------- */

static const char kqvm_hex_digits[] = "0123456789abcdef";

static int kqvm_hex_value(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;   /* an upper-case digit too: the forms are lower case */
}

/* 1 when `s` holds `n` lowercase hexadecimal digits, not all zeros when `nonzero`. */
static int kqvm_hex_run(const char* s, size_t n, int nonzero) {
    int any = 0;
    for (size_t i = 0; i < n; i++) {
        int v = kqvm_hex_value(s[i]);
        if (v < 0) return 0;
        any |= v;
    }
    return !nonzero || any != 0;
}

static void kqvm_hex_write(const uint8_t* bytes, size_t n, char* out) {
    for (size_t i = 0; i < n; i++) {
        out[2 * i] = kqvm_hex_digits[bytes[i] >> 4];
        out[2 * i + 1] = kqvm_hex_digits[bytes[i] & 0x0Fu];
    }
}

int kqvm_call_id_draw(uint8_t id[KQVM_CALL_ID_BYTES]) {
    return pal_random_bytes(id, KQVM_CALL_ID_BYTES) ? 1 : 0;
}

void kqvm_call_id_hex(const uint8_t id[KQVM_CALL_ID_BYTES], char out[KQVM_CALL_ID_HEX + 1]) {
    kqvm_hex_write(id, KQVM_CALL_ID_BYTES, out);
    out[KQVM_CALL_ID_HEX] = '\0';
}

int kqvm_call_id_parse(const char* s, size_t len, uint8_t id[KQVM_CALL_ID_BYTES]) {
    if (s == NULL || len != KQVM_CALL_ID_HEX || !kqvm_hex_run(s, len, 0)) return 0;
    for (size_t i = 0; i < KQVM_CALL_ID_BYTES; i++) {
        id[i] = (uint8_t)((kqvm_hex_value(s[2 * i]) << 4) | kqvm_hex_value(s[2 * i + 1]));
    }
    return 1;
}

int kqvm_traceparent_valid(const char* s, size_t len) {
    /* 00-<32>-<16>-<2>: version, trace id, parent id, flags */
    return s != NULL && len == KQVM_TRACEPARENT_LEN && s[0] == '0' && s[1] == '0' && s[2] == '-' &&
           kqvm_hex_run(s + 3, 32, 1) && s[35] == '-' && kqvm_hex_run(s + 36, 16, 1) && s[52] == '-' &&
           kqvm_hex_run(s + 53, 2, 0);
}

char* kqvm_trace_make(const char* traceparent, size_t traceparent_len, const char* tracestate, size_t tracestate_len) {
    if (!kqvm_traceparent_valid(traceparent, traceparent_len)) return NULL;
    int keep = tracestate != NULL && tracestate_len <= KQVM_TRACESTATE_MAX;
    for (size_t i = 0; keep && i < tracestate_len; i++) {
        unsigned char c = (unsigned char)tracestate[i];
        if (c < 0x20u || c > 0x7Eu) keep = 0;
    }
    size_t state_len = keep ? tracestate_len : 0;
    char* trace = (char*)malloc(KQVM_TRACEPARENT_LEN + 1u + state_len + 1u);
    if (trace == NULL) return NULL;
    memcpy(trace, traceparent, KQVM_TRACEPARENT_LEN);
    trace[KQVM_TRACEPARENT_LEN] = '\n';
    if (state_len > 0) memcpy(trace + KQVM_TRACEPARENT_LEN + 1u, tracestate, state_len);
    trace[KQVM_TRACEPARENT_LEN + 1u + state_len] = '\0';
    return trace;
}

/* A span's parent id needs to be unique, not secret: each thread draws it from its own generator
 * (splitmix64), seeded once from the system's secure one -- a call id still comes from that one,
 * at each call. */
#if defined(_MSC_VER)
#define KQVM_SPAN_THREAD_LOCAL __declspec(thread)
#else
#define KQVM_SPAN_THREAD_LOCAL __thread
#endif
static KQVM_SPAN_THREAD_LOCAL uint64_t kqvm_span_state;
static KQVM_SPAN_THREAD_LOCAL uint8_t kqvm_span_seeded;

static int kqvm_span_draw(uint8_t span[8]) {
    if (!kqvm_span_seeded) {
        if (!pal_random_bytes(&kqvm_span_state, sizeof kqvm_span_state)) return 0;
        kqvm_span_seeded = 1;
    }
    uint64_t z;
    do {
        kqvm_span_state += 0x9E3779B97F4A7C15u;
        z = kqvm_span_state;
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9u;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBu;
        z ^= z >> 31;
    } while (z == 0);
    for (int i = 0; i < 8; i++) span[i] = (uint8_t)(z >> (8 * i));
    return 1;
}

char* kqvm_trace_child(const char* trace) {
    if (trace == NULL) return NULL;
    uint8_t span[8];
    if (!kqvm_span_draw(span)) return NULL;
    size_t len = strlen(trace);
    char* child = (char*)malloc(len + 1u);
    if (child == NULL) return NULL;
    memcpy(child, trace, len + 1u);
    kqvm_hex_write(span, sizeof span, child + 36);   /* the parent id, between the trace id and the flags */
    return child;
}

const char* kqvm_trace_state(const char* trace, size_t* tracestate_len) {
    if (trace == NULL) {
        *tracestate_len = 0;
        return "";
    }
    const char* state = trace + KQVM_TRACEPARENT_LEN + 1u;
    *tracestate_len = strlen(state);
    return state;
}
