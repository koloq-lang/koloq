/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* The call context: what a message carries to the messages it sends -- at most
 * KQVM_CALL_CONTEXT_VALUES string values, each key and value of at most KQVM_CALL_CONTEXT_BYTES
 * bytes -- and a cancellation token, which a call's future cancels and whose descendants see
 * it at their next `await`.
 *
 * A context is immutable once made and shared by counting: a message holds one reference, the
 * actor that runs it another (its current context), each message it sends one more. A value
 * set makes a new context (copy on write). A message holds its token apart from its context: a
 * call a future waits for gets a token of its own, a child of its sender's, and keeps sharing
 * its sender's values -- one allocation per such call. A token is shared by counting too; it
 * is cancelled at most once (an atomic flag), and a token is cancelled when it or one of its
 * parents is.
 * Neither lives in an actor's heap: a context crosses actors as it is. */
#ifndef KQVM_CALL_CONTEXT_H
#define KQVM_CALL_CONTEXT_H

#include <stddef.h>
#include <stdint.h>

#define KQVM_CALL_CONTEXT_VALUES 8
#define KQVM_CALL_CONTEXT_BYTES 256

typedef struct kqvm_cancel_token {
    uint32_t refs;      /* atomic */
    uint8_t cancelled;  /* atomic: 0, then 1 for good */
    uint64_t correlation;   /* the call whose future cancels it; 0 for none */
    struct kqvm_cancel_token* parent;   /* a reference held, or NULL */
} kqvm_cancel_token_t;

typedef struct kqvm_call_value {
    char* key;
    uint16_t key_len;
    char* value;
    uint16_t value_len;
} kqvm_call_value_t;

typedef struct kqvm_call_context {
    uint32_t refs;      /* atomic */
    uint8_t count;
    kqvm_call_value_t values[KQVM_CALL_CONTEXT_VALUES];
} kqvm_call_context_t;

/* A token for the call `correlation` (0 for none) whose parent is `parent` (a reference taken; NULL
 * for none); NULL when out of memory. */
kqvm_cancel_token_t* kqvm_cancel_token_new(kqvm_cancel_token_t* parent, uint64_t correlation);
void kqvm_cancel_token_retain(kqvm_cancel_token_t* token);
void kqvm_cancel_token_release(kqvm_cancel_token_t* token);
/* 1 when another reference than the caller's holds `token` (a message or a call still has it); 0 for
 * NULL. */
int kqvm_cancel_token_shared(kqvm_cancel_token_t* token);
/* Cancels `token` (its descendants see it); 1 when it was not cancelled yet. */
int kqvm_cancel_token_cancel(kqvm_cancel_token_t* token);
/* 1 when `token` or one of its parents is cancelled; 0 for NULL. */
int kqvm_cancel_token_cancelled(const kqvm_cancel_token_t* token);

void kqvm_call_context_retain(kqvm_call_context_t* ctx);
void kqvm_call_context_release(kqvm_call_context_t* ctx);

/* The value of `key` in `ctx` (NULL for none), its length in `*len`. */
const char* kqvm_call_context_get(const kqvm_call_context_t* ctx, const char* key, size_t key_len, size_t* len);

/* A new context: `ctx`'s values (NULL: none) with `key` set to `value` -- replaced when there,
 * added otherwise. NULL when there would be more than
 * KQVM_CALL_CONTEXT_VALUES values, a key or value is longer than KQVM_CALL_CONTEXT_BYTES bytes or
 * empty for a key, or out of memory. */
kqvm_call_context_t* kqvm_call_context_with(const kqvm_call_context_t* ctx, const char* key, size_t key_len,
                                          const char* value, size_t value_len);

#endif /* KQVM_CALL_CONTEXT_H */
