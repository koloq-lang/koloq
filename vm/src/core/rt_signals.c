/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* rt_signals.c -- the subscriptions to signals (`subscribe`, `unsubscribe`, `emit`; spec 11.13).
 *
 * One table, the registry's, under its mutex: who subscribes to which signal, of which
 * emitter -- by its reference, or by a name of the program, the actor that holds it now or
 * later. `emit` reads it to find the subscribers in place; the posting itself is the frame-
 * register VM's (kqvm_vm_actor_emit, actor_glue.c). An actor's own subscriptions end when it
 * stops or is restarted; the subscriptions to its reference end when it stops, those to a name
 * stay. */
#include <string.h>

#include "kqvm/actor.h"
#include "kqvm/pal.h"

#include "runtime_internal.h"

static int same_emitter(const kqvm_subscription_t* s, uint64_t emitter, const char* name, uint32_t name_len) {
    if (name != NULL) {
        return s->name != NULL && s->name_len == name_len && memcmp(s->name, name, name_len) == 0;
    }
    return s->name == NULL && s->emitter == emitter;
}

int kqvm_actor_subscribe(kqvm_actor_registry_t* reg, uint64_t subscriber, kqvm_type_id_t signal_type, uint32_t signal_rank,
                        uint64_t emitter, const char* name, uint32_t name_len) {
    /* its epoch, read before the registry's lock (kqvm_actor_lookup takes it) */
    kqvm_actor_t* who = kqvm_actor_lookup(reg, subscriber);
    uint64_t epoch = who != NULL ? kqvm_actor_epoch_of(who) : 0;
    pal_mutex_lock(reg->mutex);
    for (size_t i = 0; i < reg->subscription_count; i++) {
        kqvm_subscription_t* s = &reg->subscriptions[i];
        if (s->subscriber == subscriber && s->signal_type == signal_type && s->signal_rank == signal_rank &&
            same_emitter(s, emitter, name, name_len)) {
            pal_mutex_unlock(reg->mutex);
            return 1;   /* subscribing twice changes nothing */
        }
    }
    if (reg->subscription_count == reg->subscription_capacity) {
        size_t cap = reg->subscription_capacity == 0 ? 16 : reg->subscription_capacity * 2;
        kqvm_subscription_t* grown = (kqvm_subscription_t*)pal_alloc(sizeof(kqvm_subscription_t) * cap);
        if (grown == NULL) {
            pal_mutex_unlock(reg->mutex);
            return 0;
        }
        if (reg->subscription_count > 0) {
            memcpy(grown, reg->subscriptions, sizeof(kqvm_subscription_t) * reg->subscription_count);
        }
        pal_free(reg->subscriptions);
        reg->subscriptions = grown;
        reg->subscription_capacity = cap;
    }
    char* copy = NULL;
    if (name != NULL) {
        copy = (char*)pal_alloc(name_len + 1u);
        if (copy == NULL) {
            pal_mutex_unlock(reg->mutex);
            return 0;
        }
        memcpy(copy, name, name_len);
        copy[name_len] = '\0';
    }
    kqvm_subscription_t* s = &reg->subscriptions[reg->subscription_count++];
    s->subscriber = subscriber;
    s->subscriber_epoch = epoch;
    s->signal_type = signal_type;
    s->signal_rank = signal_rank;
    s->emitter = name != NULL ? 0 : emitter;
    s->name = copy;
    s->name_len = name != NULL ? name_len : 0;
    pal_mutex_unlock(reg->mutex);
    return 1;
}

int kqvm_actor_unsubscribe(kqvm_actor_registry_t* reg, uint64_t subscriber, kqvm_type_id_t signal_type,
                          uint32_t signal_rank, uint64_t emitter, const char* name, uint32_t name_len) {
    int removed = 0;
    pal_mutex_lock(reg->mutex);
    for (size_t i = 0; i < reg->subscription_count; i++) {
        kqvm_subscription_t* s = &reg->subscriptions[i];
        if (s->subscriber == subscriber && s->signal_type == signal_type && s->signal_rank == signal_rank &&
            same_emitter(s, emitter, name, name_len)) {
            pal_free(s->name);
            *s = reg->subscriptions[--reg->subscription_count];
            removed = 1;
            break;
        }
    }
    pal_mutex_unlock(reg->mutex);
    return removed;
}

void kqvm_actor_signals_forget(kqvm_actor_registry_t* reg, uint64_t actor_id, int stopped) {
    if (reg == NULL) {
        return;
    }
    pal_mutex_lock(reg->mutex);
    for (size_t i = 0; i < reg->subscription_count;) {
        kqvm_subscription_t* s = &reg->subscriptions[i];
        if (s->subscriber == actor_id || (stopped && s->name == NULL && s->emitter == actor_id)) {
            pal_free(s->name);
            *s = reg->subscriptions[--reg->subscription_count];
        } else {
            i++;
        }
    }
    pal_mutex_unlock(reg->mutex);
}

/* Under reg->mutex: whether the program's name `name` is held by `actor_id` now. */
static int holds_name_locked(const kqvm_actor_registry_t* reg, uint64_t actor_id, const char* name, uint32_t len) {
    for (size_t i = 0; i < reg->registered_name_count; i++) {
        const kqvm_actor_registered_name_t* r = &reg->registered_names[i];
        if (r->actor_id == actor_id && r->name_len == len && memcmp(r->name, name, len) == 0) {
            return 1;
        }
    }
    return 0;
}

size_t kqvm_actor_signal_subscribers(kqvm_actor_registry_t* reg, uint64_t emitter, kqvm_type_id_t signal_type,
                                    uint32_t signal_rank, uint64_t* out, uint64_t* epochs, size_t cap) {
    size_t n = 0;
    pal_mutex_lock(reg->mutex);
    for (size_t i = 0; i < reg->subscription_count; i++) {
        const kqvm_subscription_t* s = &reg->subscriptions[i];
        if (s->signal_type != signal_type || s->signal_rank != signal_rank) {
            continue;
        }
        int from_it = s->name != NULL ? holds_name_locked(reg, emitter, s->name, s->name_len) : s->emitter == emitter;
        if (!from_it) {
            continue;
        }
        int already = 0;   /* subscribed by its reference and by its name: told once */
        for (size_t k = 0; k < n; k++) {
            if (out[k] == s->subscriber) {
                already = 1;
                break;
            }
        }
        if (!already) {
            if (n == cap) {
                break;
            }
            if (epochs != NULL) {
                epochs[n] = s->subscriber_epoch;
            }
            out[n++] = s->subscriber;
        }
    }
    pal_mutex_unlock(reg->mutex);
    return n;
}
