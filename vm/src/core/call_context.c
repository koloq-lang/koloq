/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* The call context and its cancellation token (call_context.h). */
#include "kqvm/call_context.h"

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
