/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* The admin and introspection syscalls (0x200-0x23F, vm/dev 16.8), and driving an actor's
 * messages: the frame a message runs in.
 * Part of the runtime (runtime.c and the rt_*.c beside it); what the parts share is in
 * runtime_internal.h. */
#include "kqvm/cpu.h"
#include "kqvm/link.h"
#include "kqvm/profile.h"
#include "kqvm/remote.h"

#include <math.h>
#include <stdarg.h>
#include <stdint.h> /* INT64_MIN, for kqvm_int_binop's own DIV/MOD guard */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "kqvm/actor.h"
#include "kqvm/compact.h"
#include "kqvm/debug.h"
#include "kqvm/determinism.h"
#include "kqvm/dynlib.h"
#include "kqvm/native.h"
#include "kqvm/actor_glue.h"
#include "kqvm/opcode.h"
#include "kqvm/pal.h"
#include "runtime_internal.h"

/* A counter another thread writes, read relaxed (a statistic, not a synchronisation). */
static uint64_t kqvm_stat_load(const uint64_t* p) {
#if defined(_MSC_VER)
    return *(volatile const uint64_t*)p;
#else
    return __atomic_load_n(p, __ATOMIC_RELAXED);
#endif
}

/* One heap's share of the program's metrics: its stops for a collection, and its size and use
 * when `held`. */
static void kqvm_vm_metrics_add_heap(kqvm_vm_metrics_t* out, const kqvm_gc_stats_t* s, size_t heap_size, int held) {
    out->gc_count += kqvm_stat_load(&s->pause_count);
    out->gc_time_ns += kqvm_stat_load(&s->pause_total_ns);
    uint64_t pause_max = kqvm_stat_load(&s->pause_max_ns);
    if (pause_max > out->gc_pause_max_ns) {
        out->gc_pause_max_ns = pause_max;
    }
    if (held) {
        uint64_t allocated = kqvm_stat_load(&s->total_allocated);
        uint64_t freed = kqvm_stat_load(&s->total_freed);
        out->heap_size += (uint64_t)heap_size;
        out->heap_used += allocated > freed ? allocated - freed : 0;
    }
}

/* The links' share of the program's metrics: the process's, whatever actor reads them. */
static void kqvm_vm_metrics_add_links(kqvm_vm_metrics_t* out) {
    kqvm_link_counts_t c;
    kqvm_link_counts(&c);
    out->link_sent = c.sent;
    out->link_received = c.received;
    for (int i = 0; i < 8; i++) {
        out->link_refused[i] = c.refused[i];
    }
    out->link_expired_dropped = kqvm_remote_expired_dropped();
    out->link_late_dropped = kqvm_remote_late_dropped();
    out->link_opened = c.opened;
    out->link_lost = c.lost;
}

int kqvm_vm_metrics_collect(kqvm_cpu_t* cpu, kqvm_vm_metrics_t* out) {
    memset(out, 0, sizeof(*out));
    kqvm_vm_metrics_add_links(out);
    const kqvm_globals_t* g = cpu->mem->globals;
    kqvm_cpu_t* root = g != NULL && g->root_cpu != NULL ? g->root_cpu : cpu;
    kqvm_vm_metrics_add_heap(out, &root->mem->gc.stats, root->mem->heap_size, 1);
    kqvm_actor_registry_t* reg = cpu->actor_registry;
    if (reg == NULL) {
        return 1;
    }
    /* The actors are never freed before the end of the program: the list is copied under the
     * registry's lock, then each actor read under its mailbox_mutex, which guards
     * `heap_released` (the order the other readers keep). */
    pal_mutex_lock(reg->mutex);
    size_t count = reg->count;
    kqvm_actor_t** all = (kqvm_actor_t**)pal_alloc(sizeof(kqvm_actor_t*) * (count > 0 ? count : 1));
    if (all != NULL && count > 0) {
        memcpy(all, reg->actors, sizeof(kqvm_actor_t*) * count);
    }
    pal_mutex_unlock(reg->mutex);
    if (all == NULL) {
        return 0;
    }
    for (size_t i = 0; i < count; i++) {
        kqvm_actor_t* a = all[i];
        if (a == NULL) {
            continue;
        }
        if (kqvm_actor_is_alive(reg, a)) {
            out->actors++;
        }
        pal_mutex_lock(a->mailbox_mutex);
        int held = !a->heap_released;
        out->heaps_held += held ? 1u : 0u;
        kqvm_vm_metrics_add_heap(out, held ? &a->mem.gc.stats : &a->released_stats, a->mem.heap_size, held);
        uint64_t waiting = (uint64_t)a->mailbox_count + (uint64_t)a->overflow_count;
        pal_mutex_unlock(a->mailbox_mutex);
        out->mailbox_total += waiting;
        if (waiting > out->mailbox_max) {
            out->mailbox_max = waiting > 0x7FFFFFFFu ? 0x7FFFFFFFu : (uint32_t)waiting;   /* an int32 in lang.vm */
        }
    }
    pal_free(all);
    return 1;
}

void kqvm_vm_metrics_own(kqvm_cpu_t* cpu, kqvm_vm_metrics_t* out) {
    memset(out, 0, sizeof(*out));
    kqvm_vm_metrics_add_heap(out, &cpu->mem->gc.stats, cpu->mem->heap_size, 1);
    kqvm_actor_t* self = cpu->self_actor;
    if (self != NULL) {
        out->actors = 1;
        out->heaps_held = 1;
        pal_mutex_lock(self->mailbox_mutex);
        uint64_t waiting = (uint64_t)self->mailbox_count + (uint64_t)self->overflow_count;
        pal_mutex_unlock(self->mailbox_mutex);
        out->mailbox_total = waiting;
        out->mailbox_max = waiting > 0x7FFFFFFFu ? 0x7FFFFFFFu : (uint32_t)waiting;   /* an int32 in lang.vm */
    }
}

/* ---- Admin/introspection SYSCALLs (0x200-0x23F, vm/dev 16.8) --------------
 * The `Actor.*`/`Supervision.*`/
 * `Runtime.*` families of the admin modules. Convention: `arg1` is
 * USUALLY a heap string address (a name) or a raw actor id/pool index;
 * `arg2` is USUALLY the destination register index (`< KQVM_REG_COUNT`,
 * matching the GC syscall's own convention above) -- `Actor.register`
 * (`0x203`), `Runtime.setMailboxLimit` (`0x22E`) and `Runtime.setMaxMessage` (`0x234`) are the
 * exceptions (`arg2` is the actor id, the bound or the duration itself, the result always lands in
 * R0, matching the real KQA wrapper's own `fn_ret R0`). A STRING result is always freshly
 * materialised on the CALLING cpu's own heap (`kqvm_syscall_write_
 * string`, below) -- never a pointer into this registry's own owned
 * storage, the same "never hand back a pointer another thread could
 * free out from under the caller" reasoning kqvm_actor_registry_
 * registered_name_of's own doc comment (actor.h) explains for the
 * lookup this reads from.
 */

static void kqvm_syscall_write_bool(kqvm_cpu_t* cpu, uint64_t dest, int value) {
    if (dest < KQVM_REG_COUNT) {
        cpu->r[(uint8_t)dest] = kqvm_val_i64(KQVM_TYPE_BOOL, value ? 1 : 0);
    }
}

static void kqvm_syscall_write_int32(kqvm_cpu_t* cpu, uint64_t dest, int32_t value) {
    if (dest < KQVM_REG_COUNT) {
        cpu->r[(uint8_t)dest] = kqvm_val_i64(KQVM_TYPE_INT32, (int64_t)value);
    }
}

static void kqvm_syscall_write_int64(kqvm_cpu_t* cpu, uint64_t dest, int64_t value) {
    if (dest < KQVM_REG_COUNT) {
        cpu->r[(uint8_t)dest] = kqvm_val_i64(KQVM_TYPE_INT64, value);
    }
}

static void kqvm_syscall_write_actor_ref(kqvm_cpu_t* cpu, uint64_t dest, uint64_t actor_id) {
    if (dest < KQVM_REG_COUNT) {
        cpu->r[(uint8_t)dest] = kqvm_val_address(KQVM_TYPE_ACTOR_REF, actor_id);
    }
}

static void kqvm_syscall_write_string(kqvm_cpu_t* cpu, uint64_t dest, const uint8_t* bytes, uint32_t len) {
    if (dest >= KQVM_REG_COUNT) {
        return;
    }
    size_t str_addr = kqvm_cpu_heap_alloc(cpu, KQVM_TYPE_STR_VALUE, 4 + len);
    if (str_addr == 0) {
        /* heap exhausted: kqvm_cpu_heap_alloc returns 0, and `buf + 0` is the DATA/POOL section at the very front of the arena -- writing there corrupts constants that surface much later as an unrelated fault (see kqvm_array_grow's own comment, which documents this exact failure mode from a real workload) */
        cpu->r[(uint8_t)dest] = kqvm_val_address(KQVM_TYPE_STRING, 0);
        return;
    }
    memcpy(cpu->mem->buf + str_addr, &len, sizeof(len));
    if (len > 0) {
        memcpy(cpu->mem->buf + str_addr + 4, bytes, len);
    }
    cpu->r[(uint8_t)dest] = kqvm_val_address(KQVM_TYPE_STRING, (uint64_t)str_addr);
}

/* `nil`, what `Actor.get` gives for an unknown name: the reference that designates no actor. */
#define KQVM_SYSCALL_NO_ACTOR KQVM_ACTOR_NIL

int kqvm_exec_syscall_admin(kqvm_cpu_t* cpu, uint64_t function, uint64_t arg1, uint64_t arg2) {
    kqvm_actor_registry_t* reg = cpu->actor_registry;
    if (reg == NULL) {
        return 0;
    }
    switch (function) {
        case 0x200: { /* Actor.get(name) -> ACTOR_REF, NO_ACTOR if unknown */
            uint32_t name_len;
            const uint8_t* name = kqvm_string_bytes(cpu->mem, arg1, &name_len);
            uint64_t actor_id;
            if (name != NULL && kqvm_actor_registry_lookup_name(reg, (const char*)name, name_len, &actor_id)) {
                kqvm_syscall_write_actor_ref(cpu, arg2, actor_id);
            } else {
                kqvm_syscall_write_actor_ref(cpu, arg2, KQVM_SYSCALL_NO_ACTOR);
            }
            return 1;
        }
        case 0x201: /* Actor.list() -> INT32 count of REGISTERED (named) actors */
            kqvm_syscall_write_int32(cpu, arg2, (int32_t)kqvm_actor_registry_registered_count(reg));
            return 1;
        case 0x202: { /* Actor.exists(name) -> BOOL */
            uint32_t name_len;
            const uint8_t* name = kqvm_string_bytes(cpu->mem, arg1, &name_len);
            uint64_t actor_id;
            int found = name != NULL && kqvm_actor_registry_lookup_name(reg, (const char*)name, name_len, &actor_id);
            kqvm_syscall_write_bool(cpu, arg2, found);
            return 1;
        }
        case 0x203: { /* Actor.register(name, actor_id) -> BOOL, ALWAYS to R0 (arg2 is the actor id, not a dest reg) */
            uint32_t name_len;
            const uint8_t* name = kqvm_string_bytes(cpu->mem, arg1, &name_len);
            int ok = name != NULL &&
                     kqvm_actor_registry_register_name_exclusive(reg, (const char*)name, name_len, arg2);
            cpu->r[0] = kqvm_val_i64(KQVM_TYPE_BOOL, ok ? 1 : 0);
            return 1;
        }
        case 0x204: { /* Actor.unregister(name) -> BOOL */
            uint32_t name_len;
            const uint8_t* name = kqvm_string_bytes(cpu->mem, arg1, &name_len);
            int ok = name != NULL && kqvm_actor_registry_unregister_name(reg, (const char*)name, name_len);
            kqvm_syscall_write_bool(cpu, arg2, ok);
            return 1;
        }
        case 0x205: { /* Actor.className(actor_id) -> STRING, "" if unknown */
            kqvm_actor_t* target = kqvm_actor_lookup(reg, arg1);
            const kqvm_type_desc_t* desc = (target != NULL) ? kqvm_rtti_get(cpu->rtti, target->class_type_id) : NULL;
            const char* class_name = (desc != NULL) ? kqvm_rtti_string(cpu->rtti, desc->name_idx) : NULL;
            if (class_name != NULL) {
                kqvm_syscall_write_string(cpu, arg2, (const uint8_t*)class_name, (uint32_t)strlen(class_name));
            } else {
                kqvm_syscall_write_string(cpu, arg2, NULL, 0);
            }
            return 1;
        }
        case 0x206: { /* Actor.registeredName(actor_id) -> STRING, "" if never registered under a name */
            char buf[256];
            size_t len = kqvm_actor_registry_registered_name_of(reg, arg1, buf, sizeof(buf));
            uint32_t copy_len = (uint32_t)((len < sizeof(buf)) ? len : sizeof(buf));
            kqvm_syscall_write_string(cpu, arg2, (const uint8_t*)buf, copy_len);
            return 1;
        }
        case 0x207: { /* Actor.isAlive(actor_id) -> BOOL */
            kqvm_actor_t* target = kqvm_actor_lookup(reg, arg1);
            kqvm_syscall_write_bool(cpu, arg2, target != NULL && kqvm_actor_is_alive(reg, target));
            return 1;
        }
        case 0x208: { /* Actor.poolOf(actor_id) -> STRING, "" for an unknown actor.
                        * An actor with no EXPLICIT pool runs on the registry's default
                        * scheduler, which main() publishes under the
                        * default-pool name "actors" -- so it
                        * resolves through the same named_pools[] lookup as any other pool
                        * rather than being a special case here. A mono-thread registry
                        * (reg->scheduler == NULL, every C unit test in this directory) has no
                        * scheduler to name, and still answers "". */
            kqvm_actor_t* target = kqvm_actor_lookup(reg, arg1);
            char buf[256];
            size_t copy_len = 0;
            /* No explicit pool means the default one. */
            void* pool = (target != NULL && target->pool != NULL) ? target->pool
                                                                   : (void*)reg->scheduler;
            if (target != NULL && pool != NULL) {
                pal_mutex_lock(reg->mutex);
                for (size_t i = 0; i < reg->named_pool_count; i++) {
                    if (reg->named_pools[i].sched == pool) {
                        size_t len = reg->named_pools[i].name_len;
                        copy_len = (len < sizeof(buf)) ? len : sizeof(buf);
                        if (copy_len > 0) {
                            memcpy(buf, reg->named_pools[i].name, copy_len);
                        }
                        break;
                    }
                }
                pal_mutex_unlock(reg->mutex);
            }
            kqvm_syscall_write_string(cpu, arg2, (const uint8_t*)buf, (uint32_t)copy_len);
            return 1;
        }
        case 0x210: { /* Supervision.getStats(name) -> INT32 restart count, -1 if unknown */
            uint32_t name_len;
            const uint8_t* name = kqvm_string_bytes(cpu->mem, arg1, &name_len);
            uint64_t actor_id;
            kqvm_actor_t* target = (name != NULL && kqvm_actor_registry_lookup_name(reg, (const char*)name, name_len,
                                                                                   &actor_id))
                                       ? kqvm_actor_lookup(reg, actor_id)
                                       : NULL;
            if (target == NULL) {
                kqvm_syscall_write_int32(cpu, arg2, -1);
                return 1;
            }
            int32_t count;
            if (target->supervision == NULL) {
                count = 0;
            } else if (target->supervision->strategy == KQVM_SUPERVISION_ONE_FOR_ONE) {
                count = (int32_t)target->restart_time_count;
            } else {
                count = (int32_t)target->supervision->group_restart_time_count;
            }
            kqvm_syscall_write_int32(cpu, arg2, count);
            return 1;
        }
        case 0x211: { /* Supervision.restart(name) -> BOOL -- an immediate, forced restart via the
                        * SAME full-fidelity kqvm_actor_restart the crash path uses (init/hooks
                        * replayed, mailbox preserved): a forced restart behaves exactly
                        * like a supervised one, rather than dropping the mailbox or
                        * skipping init/onRestart, so the two paths cannot disagree
                        * on what a restarted actor looks like.
                        * Declines (false) for an unknown name or a genuinely
                        * busy target (mid-message on another worker), same as a group restart
                        * skipping a busy sibling. */
            uint32_t name_len;
            const uint8_t* name = kqvm_string_bytes(cpu->mem, arg1, &name_len);
            uint64_t actor_id;
            kqvm_actor_t* target = (name != NULL && kqvm_actor_registry_lookup_name(reg, (const char*)name, name_len,
                                                                                   &actor_id))
                                       ? kqvm_actor_lookup(reg, actor_id)
                                       : NULL;
            if (target == NULL) {
                kqvm_syscall_write_bool(cpu, arg2, 0);
                return 1;
            }
            static const char reason[] = "admin restart";
            int ok = kqvm_actor_restart(reg, target, reason, (uint32_t)(sizeof(reason) - 1),
                                        target == cpu->self_actor);
            kqvm_syscall_write_bool(cpu, arg2, ok);
            return 1;
        }
        case 0x220: { /* Runtime.getPoolStats(name) -> INT32 worker count, -1 if no such pool */
            uint32_t name_len;
            const uint8_t* name = kqvm_string_bytes(cpu->mem, arg1, &name_len);
            int32_t worker_count = -1;
            if (name != NULL) {
                pal_mutex_lock(reg->mutex);
                for (size_t i = 0; i < reg->named_pool_count; i++) {
                    if (reg->named_pools[i].name_len == name_len &&
                        memcmp(reg->named_pools[i].name, name, name_len) == 0) {
                        worker_count = (int32_t)((kqvm_scheduler_t*)reg->named_pools[i].sched)->worker_count;
                        break;
                    }
                }
                pal_mutex_unlock(reg->mutex);
                /* The default pool is not a named one here; programs
                 * know it by the name "actors". */
                if (worker_count < 0 && reg->scheduler != NULL && name_len == 6 && memcmp(name, "actors", 6) == 0) {
                    worker_count = (int32_t)reg->scheduler->worker_count;
                }
            }
            kqvm_syscall_write_int32(cpu, arg2, worker_count);
            return 1;
        }
        case 0x222: { /* Runtime.createPool(name) -> BOOL, false only for an empty name (or allocation failure) */
            uint32_t name_len;
            const uint8_t* name = kqvm_string_bytes(cpu->mem, arg1, &name_len);
            int ok = name != NULL && name_len > 0 &&
                     kqvm_actor_registry_get_or_create_pool(reg, (const char*)name, name_len, 0) != NULL;
            kqvm_syscall_write_bool(cpu, arg2, ok);
            return 1;
        }
        case 0x221: { /* Runtime.heapsHeld() -> INT32: the actors (root aside) whose heap is still held --
                        * every one not stopped, and a stopped one until its last message ends.
                        * Read under each actor's mailbox_mutex, the lock that guards
                        * `heap_released`, after the registry's: the actors are never freed before
                        * the end of the program. */
            pal_mutex_lock(reg->mutex);
            size_t count = reg->count;
            kqvm_actor_t** all = (kqvm_actor_t**)pal_alloc(sizeof(kqvm_actor_t*) * (count > 0 ? count : 1));
            if (all != NULL) {
                memcpy(all, reg->actors, sizeof(kqvm_actor_t*) * count);
            }
            pal_mutex_unlock(reg->mutex);
            int32_t held = 0;
            for (size_t i = 0; all != NULL && i < count; i++) {
                if (all[i] == NULL) {
                    continue;
                }
                pal_mutex_lock(all[i]->mailbox_mutex);
                held += all[i]->heap_released ? 0 : 1;
                pal_mutex_unlock(all[i]->mailbox_mutex);
            }
            pal_free(all);
            kqvm_syscall_write_int32(cpu, arg2, all != NULL ? held : -1);
            return 1;
        }
        case 0x223: { /* Runtime.getPoolCount() -> INT32 */
            pal_mutex_lock(reg->mutex);
            int32_t count = (int32_t)reg->named_pool_count;
            pal_mutex_unlock(reg->mutex);
            kqvm_syscall_write_int32(cpu, arg2, count);
            return 1;
        }
        case 0x224: { /* Runtime.getPoolNameAt(i) -> STRING, "" if out of bounds */
            char buf[256];
            size_t copy_len = 0;
            pal_mutex_lock(reg->mutex);
            if (arg1 < reg->named_pool_count) {
                size_t len = reg->named_pools[arg1].name_len;
                copy_len = (len < sizeof(buf)) ? len : sizeof(buf);
                if (copy_len > 0) {
                    memcpy(buf, reg->named_pools[arg1].name, copy_len);
                }
            }
            pal_mutex_unlock(reg->mutex);
            kqvm_syscall_write_string(cpu, arg2, (const uint8_t*)buf, (uint32_t)copy_len);
            return 1;
        }
        case 0x227: { /* Actor.stop(actor_id) -> BOOL: false for an unknown actor, one stopped or
                        * already asked to stop. Another actor's stop: a marker first in its mailbox,
                        * which its worker turns into `stop()`; a message running is ended at its next
                        * call or backward jump (KQVM_INTERRUPT_STOP), one waiting is woken; the root's
                        * own `stop` of itself is as `stop()`. */
            kqvm_actor_t* target = kqvm_actor_lookup(reg, arg1);
            int ok = 0;
            if (target != NULL && target->id == cpu->actor_id) {
                kqvm_scheduler_t* dispatch = kqvm_actor_dispatch_scheduler(reg, target);
                if (dispatch != NULL) pal_mutex_lock(dispatch->mutex);   /* others' stops read `stop_marked` */
                ok = target->state != KQVM_ACTOR_STOPPED && target->stop_requested == 0 && !target->stop_marked;
                if (ok) {
                    target->stop_marked = 1;
                    target->stop_requested = 1;
                }
                if (dispatch != NULL) pal_mutex_unlock(dispatch->mutex);
            } else if (target != NULL) {
                kqvm_scheduler_t* dispatch = kqvm_actor_dispatch_scheduler(reg, target);
                uint64_t wake = 0;
                if (dispatch != NULL) pal_mutex_lock(dispatch->mutex);
                ok = target->state != KQVM_ACTOR_STOPPED && !target->stop_marked;
                if (ok && kqvm_actor_mailbox_post_front(target, KQVM_ACTOR_STOP_MARKER, 1)) {
                    target->stop_marked = 1;
                    /* queued to resume, it is in its message too: its resume may wait again */
                    int busy = target->sched_running || target->sched_blocked || target->sched_resume_pending;
                    if (busy) {
                        target->stop_interrupted = 1;
                        KQVM_FLAG_STORE(&target->cpu.interrupt_pending, KQVM_INTERRUPT_STOP);
                        /* Parked: what ends its wait is published. Running: its wait, if it
                         * takes one, is its own business until it parks, where it sees
                         * `stop_interrupted` (kqvm_scheduler_park_locked). */
                        if (target->sched_blocked) wake = target->wait_wake_id;
                    }
                    if (dispatch != NULL) {
                        dispatch->pending++;
                        if (!busy) kqvm_scheduler_enqueue_locked(dispatch, target);
                    }
                } else {
                    ok = 0;
                }
                if (dispatch != NULL) pal_mutex_unlock(dispatch->mutex);
                if (wake != 0) {
                    kqvm_actor_wake_stopped(reg, target, wake);   /* its wait ends: abandoned on resume */
                }
            }
            kqvm_syscall_write_bool(cpu, arg2, ok);
            return 1;
        }
        case 0x228: /* Actor.slotCount() -> INT32: the actors spawned so far, the root aside -- the
                       * registry only grows, in the order of creation */
        case 0x229: /* Actor.aliveAt(i) -> BOOL: the i-th actor spawned is not stopped */
        case 0x22A: { /* Actor.actorAt(i) -> ACTOR_REF: the i-th actor spawned */
            pal_mutex_lock(reg->mutex);
            size_t count = reg->count;
            kqvm_actor_t* a = (function != 0x228 && arg1 < count) ? reg->actors[arg1] : NULL;
            uint64_t id = a != NULL ? a->id : KQVM_SYSCALL_NO_ACTOR;
            pal_mutex_unlock(reg->mutex);
            int alive = a != NULL && function == 0x229 && kqvm_actor_is_alive(reg, a);   /* entries stay */
            if (function == 0x228) {
                kqvm_syscall_write_int32(cpu, arg2, count > 0x7FFFFFFF ? 0x7FFFFFFF : (int32_t)count);
            } else if (function == 0x229) {
                kqvm_syscall_write_bool(cpu, arg2, alive);
            } else {
                kqvm_syscall_write_actor_ref(cpu, arg2, id);
            }
            return 1;
        }
        case 0x225: /* Actor.mailboxSize(actor_id) -> INT32: the messages waiting, those waiting
                       * for room ("wait") included; -1 for an unknown actor */
        case 0x226: { /* Actor.dropped(actor_id) -> INT64: the messages dropped because the
                        * mailbox was full; -1 for an unknown actor */
            kqvm_actor_t* target = kqvm_actor_lookup(reg, arg1);
            int64_t value = -1;
            if (target != NULL) {
                pal_mutex_lock(target->mailbox_mutex);
                value = function == 0x225 ? (int64_t)(target->mailbox_count + target->overflow_count)
                                          : (int64_t)target->mailbox_dropped;
                pal_mutex_unlock(target->mailbox_mutex);
            }
            if (function == 0x225) {
                kqvm_syscall_write_int32(cpu, arg2, value > 0x7FFFFFFF ? 0x7FFFFFFF : (int32_t)value);
            } else {
                kqvm_syscall_write_int64(cpu, arg2, value);
            }
            return 1;
        }
        case 0x22B: /* Actor.mailboxLimit(actor_id) -> INT32: the bound of its mailbox, 0 for none;
                       * -1 for an unknown actor */
        case 0x22C: { /* Actor.waitingForRoom(actor_id) -> INT32: the messages waiting for room
                        * ("wait"), not yet in the mailbox; -1 for an unknown actor */
            kqvm_actor_t* target = kqvm_actor_lookup(reg, arg1);
            int64_t value = -1;
            if (target != NULL) {
                if (function == 0x22B) {
                    value = target->supervision != NULL ? (int64_t)target->supervision->mailbox_limit : 0;
                } else {
                    pal_mutex_lock(target->mailbox_mutex);
                    value = (int64_t)target->overflow_count;
                    pal_mutex_unlock(target->mailbox_mutex);
                }
            }
            kqvm_syscall_write_int32(cpu, arg2, value > 0x7FFFFFFF ? 0x7FFFFFFF : (int32_t)value);
            return 1;
        }
        case 0x22D: { /* Actor.lastServed(actor_id) -> INT64: when it last began a message, in ms
                        * since the Unix epoch on the program's clock; 0 if it never did, -1 for an
                        * unknown actor */
            kqvm_actor_t* target = kqvm_actor_lookup(reg, arg1);
            int64_t value = -1;
            if (target != NULL) {
                uint64_t served = kqvm_actor_last_served_of(target);
                value = 0;
                if (served != 0) {
                    uint64_t now = kqvm_clock_monotonic_ns();
                    uint64_t ago = now > served ? now - served : 0;
                    uint64_t wall = kqvm_clock_wall_ns();
                    value = (int64_t)((wall > ago ? wall - ago : 0) / 1000000u);
                }
            }
            kqvm_syscall_write_int64(cpu, arg2, value);
            return 1;
        }
        case 0x22E: { /* Runtime.setMailboxLimit(class_name, limit) -> BOOL, ALWAYS to R0 (arg2 is
                        * the bound, not a dest reg): the class's mailbox bound in place of its
                        * descriptor's, for the instances spawned from then on; false for a bound
                        * under 1 and once an instance of the class was spawned */
            uint32_t name_len;
            const uint8_t* name = kqvm_string_bytes(cpu->mem, arg1, &name_len);
            int64_t limit = (int64_t)arg2;
            int ok = name != NULL && limit >= 1 && limit <= 0x7FFFFFFF &&
                     kqvm_actor_registry_override_mailbox_limit(reg, (const char*)name, name_len, (uint32_t)limit);
            cpu->r[0] = kqvm_val_i64(KQVM_TYPE_BOOL, ok ? 1 : 0);
            return 1;
        }
        case 0x230: /* Actor.heapUsed(actor_id) -> INT64: the bytes of the objects in its heap, allocated
                       and not freed yet (the payloads, as lang.gc's stats count them) -- read while it
                       runs, a statistic; -1 for an unknown actor or one whose heap was given back */
        case 0x231: { /* Actor.heapSize(actor_id) -> INT64: the size of its heap, its quota; -1 as above */
            kqvm_actor_t* target = kqvm_actor_lookup(reg, arg1);
            int64_t value = -1;
            if (target != NULL) {
                pal_mutex_lock(target->mailbox_mutex);   /* the heap is not given back meanwhile */
                if (!target->heap_released) {
                    if (function == 0x230) {
                        uint64_t allocated = kqvm_stat_load(&target->mem.gc.stats.total_allocated);
                        uint64_t freed = kqvm_stat_load(&target->mem.gc.stats.total_freed);
                        value = allocated > freed ? (int64_t)(allocated - freed) : 0;
                    } else {
                        value = (int64_t)target->mem.heap_size;
                    }
                }
                pal_mutex_unlock(target->mailbox_mutex);
            }
            kqvm_syscall_write_int64(cpu, arg2, value);
            return 1;
        }
        case 0x232: { /* Actor.timerCount(actor_id) -> INT32: its timers armed (not the deadlines of its
                        * waits); -1 for an unknown actor */
            kqvm_actor_t* target = kqvm_actor_lookup(reg, arg1);
            int64_t value = -1;
            if (target != NULL) {
                value = reg->timers != NULL ? (int64_t)kqvm_timer_manager_count(reg->timers, target->id) : 0;
            }
            kqvm_syscall_write_int32(cpu, arg2, value > 0x7FFFFFFF ? 0x7FFFFFFF : (int32_t)value);
            return 1;
        }
        case 0x233: { /* Actor.sentWaiting(actor_id) -> INT32: the messages it sent that wait in a
                        * mailbox, those waiting for room included, not yet run; -1 for an unknown
                        * actor. Counted as it is read: every mailbox walked, each under its lock. */
            kqvm_actor_t* target = kqvm_actor_lookup(reg, arg1);
            int64_t value = -1;
            if (target != NULL) {
                value = (int64_t)kqvm_actor_registry_count_sent(reg, target->id);
            }
            kqvm_syscall_write_int32(cpu, arg2, value > 0x7FFFFFFF ? 0x7FFFFFFF : (int32_t)value);
            return 1;
        }
        case 0x234: { /* Runtime.setMaxMessage(class_name, ms) -> BOOL, ALWAYS to R0 (arg2 is the
                        * duration, not a dest reg): the longest a message of the class may run, for
                        * the instances spawned from then on; false for a duration under 1 ms and
                        * once an instance of the class was spawned */
            uint32_t name_len;
            const uint8_t* name = kqvm_string_bytes(cpu->mem, arg1, &name_len);
            int64_t ms = (int64_t)arg2;
            int ok = name != NULL && ms >= 1 && ms <= (int64_t)(UINT64_MAX / 1000000u) &&
                     kqvm_actor_registry_set_max_message(reg, (const char*)name, name_len, (uint64_t)ms * 1000000u);
            cpu->r[0] = kqvm_val_i64(KQVM_TYPE_BOOL, ok ? 1 : 0);
            return 1;
        }
        default:
            return 0;
    }
}

/* Shared "drive to next stop" loop (vm/dev 15.9): single-steps `actor`'s
 * cpu until it reaches the sentinel return (this message is fully
 * done), yields (ACTOR_CALL_WAIT/FUTURE_WAIT on a worker thread), or
 * faults. On a clean sentinel return, resolves the IN-FLIGHT message's
 * own reply, if it expects one, using `actor->msg_*` (set by
 * kqvm_actor_begin_message at frame-setup time -- still valid here even
 * after a yield/resume round-trip, since those live on `actor` itself,
 * not this function's own locals, which don't survive returning all the
 * way out to the scheduler's worker loop between a yield and whatever
 * later kqvm_actor_resume_message call actually finishes the message).
 * On a fault, likewise fails it (kqvm_actor_registry_fail_reply) instead
 * of silently leaving any registered waiter blocked forever -- see that
 * function's own doc comment (actor.h) for why the OLD drain-based
 * callers (kqvm_actor_scheduler_run/run_until, which also reach this via
 * kqvm_actor_begin_message below) are unaffected by this even though
 * they go through the exact same code path. ANY fault -- fire-and-forget
 * or reply-expecting alike -- invokes `onError` first (vm/dev 16.7,
 * `kqvm_actor_invoke_on_error`, below): it fires on EVERY crash, before
 * either branch. A
 * FAULTED fire-and-forget message THEN gets one extra step:
 * `kqvm_actor_supervise_crash` (vm/dev 16.2) -- a reply-expecting crash
 * never reaches supervision at all, by the
 * "supervision only for messages nobody's waiting on" rule (a waiter
 * always gets ITS OWN failure signal instead, via fail_reply below) --
 * onError itself is the one exception to that rule, since it fires
 * regardless of `msg_expects_reply`.
 */
/* Forward declaration: kqvm_actor_invoke_on_error is implemented further
 * down in this same file (needs kqvm_actor_setup_message_frame, defined
 * after kqvm_actor_drive), but needed here already so onError can fire
 * before EITHER branch below, once for every crash
 * alike.
 */

/* A message a FAULTED actor will never run: if someone waits on its reply,
 * fail that reply, so the caller gets an ActorException instead of waiting
 * forever. */
void kqvm_actor_fail_skipped_message(kqvm_actor_registry_t* reg, const kqvm_actor_message_t* msg, int stopped) {
    if (msg->kind != KQVM_ACTOR_MSG_CALL && msg->correlation_id != 0) {
        if (stopped) {
            kqvm_actor_registry_fail_reply_stopped(reg, msg->correlation_id);   /* ActorStoppedException */
        } else {
            kqvm_actor_registry_fail_reply(reg, msg->correlation_id);
        }
    }
}

/* The message a terminated actor was running (kqvm_actor_terminate) is
 * dropped where it stood: no onError, no supervision, and a caller waiting
 * on it gets an ActorException. */
static void kqvm_actor_end_release(kqvm_actor_t* actor);

void kqvm_actor_abandon_message(kqvm_actor_registry_t* reg, kqvm_actor_t* actor) {
    if (actor->hook_wait.step != 0) {
        /* stopped while a hook of the message waited: the message's own state back, its
         * caller's failure below */
        uint64_t hook_exc;
        (void)kqvm_actor_hook_end(actor, &hook_exc);
    }
    kqvm_actor_end_release(actor);
    actor->cpu.status = KQVM_STATUS_TERMINATED;
    if (actor->msg_expects_reply) {
        kqvm_actor_registry_fail_reply_stopped(reg, actor->msg_correlation_id);
        actor->msg_expects_reply = 0;
    }
}

static void kqvm_actor_drive_message(kqvm_actor_registry_t* reg, kqvm_actor_t* actor);

/* A stopped actor that no longer waits runs nothing again: its heap goes back
 * now, not at the end of the program. Here only without a
 * concurrent scheduler (one thread runs everything); with one, the worker
 * does it while it still owns the actor, under its scheduler's lock
 * (kqvm_scheduler_worker_main), so that no restart claims it meanwhile. */
void kqvm_actor_release_if_stopped(kqvm_actor_registry_t* reg, kqvm_actor_t* actor) {
    if (kqvm_actor_dispatch_scheduler(reg, actor) == NULL && actor->state == KQVM_ACTOR_STOPPED &&
        actor->cpu.status != KQVM_STATUS_YIELDED) {
        kqvm_actor_release_heap(actor);
        kqvm_remote_holder_gone(actor->id);
    }
}

/* Runs the actor's current message until it ends or waits, then stops the
 * actor if the message asked for it (`self.stop()`). */
void kqvm_actor_drive(kqvm_actor_registry_t* reg, kqvm_actor_t* actor) {
    kqvm_actor_drive_message(reg, actor);
    if (actor->stop_requested != 0) {
        kqvm_actor_finish_stop(reg, actor);
    }
    kqvm_actor_release_if_stopped(reg, actor);
}

/* The reply `reply` of `actor`'s message out of its heap. Copied once, straight into the heap of
 * the caller that waits for it, when that caller runs nothing meanwhile: an actor parked on the call,
 * held here (`*held`, released once the reply is given: kqvm_scheduler_release_waiting) so that no
 * time limit or stop resumes it while the copy is made; or the root, waiting in place, whose time
 * limit waits for the copy (kqvm_actor_registry_begin_fill). Otherwise, and when the class has an
 * `onAfterMessage`, which runs before the caller sees the reply, a transfer, opened by the caller. */
static kqvm_val_t kqvm_actor_reply_out(kqvm_actor_registry_t* reg, kqvm_actor_t* actor, kqvm_val_t reply,
                                     kqvm_actor_t** held, kqvm_scheduler_t** held_sched) {
    *held = NULL;
    *held_sched = NULL;
    actor->cpu.crossing_refused[0] = '\0';
    int no_hook = actor->msg_is_lifecycle || (actor->hooks_resolved && actor->hook_after == KQVM_ACTOR_NO_HOOK);
    kqvm_actor_t* waiter = NULL;
    kqvm_cpu_t* dst = no_hook ? kqvm_actor_registry_begin_fill(reg, actor->msg_correlation_id, &waiter) : NULL;
    if (dst != NULL && waiter != NULL) {
        kqvm_scheduler_t* sched = kqvm_actor_dispatch_scheduler(reg, waiter);
        if (sched == NULL || !kqvm_scheduler_hold_waiting(sched, waiter)) {
            dst = NULL;
        } else if (waiter->cpu.pending_wait_opcode != KQVM_OP_ACALLW &&
                   waiter->cpu.pending_wait_opcode != KQVM_OP_ACALLWW) {
            kqvm_scheduler_release_waiting(sched, waiter);   /* a future's wait: its reply goes as before */
            dst = NULL;
        } else {
            *held = waiter;
            *held_sched = sched;
        }
    }
    if (dst == NULL) {
        return kqvm_value_transfer_wrap(&actor->cpu, reply);
    }
    return kqvm_value_transfer_place(&actor->cpu, dst, reply);
}

/* The steps of a message's end (kqvm_actor_t.msg_end.step). Each runs a hook that may wait on an
 * `await`; the message then waits with it, and goes on at the next step once it ends. */
enum {
    KQVM_END_NONE = 0,
    KQVM_END_ON_ERROR,       /* a failed message: onError, */
    KQVM_END_ON_FAILURE,     /* then onFailure, */
    KQVM_END_AFTER_FAILED,   /* then onAfterMessage(method, false), */
    KQVM_END_FAILED,         /* then its caller's exception, or its supervision */
    KQVM_END_AFTER_DONE,     /* a message with no reply: onAfterMessage(method, true), and done */
    KQVM_END_AFTER_REMOTE,   /* a reply to another node, written: onAfterMessage(method, true), */
    KQVM_END_REMOTE,         /* then sent */
    KQVM_END_AFTER_REPLY,    /* a reply, out of the frame: onAfterMessage(method, true), */
    KQVM_END_REPLY           /* then given to its caller */
};

/* What the end of the message prepared and nobody took: let go. */
static void kqvm_actor_end_release(kqvm_actor_t* actor) {
    if (actor->msg_end.step == KQVM_END_REPLY) {
        kqvm_value_transfer_drop(actor->msg_end.reply);   /* a reply never given */
    }
    if (actor->msg_end.held != NULL) {
        kqvm_scheduler_release_waiting(actor->msg_end.held_sched, actor->msg_end.held);
    }
    kqvm_value_transfer_free(actor->msg_end.failure); /* captured but not delivered: nobody waits */
    free(actor->msg_end.remote_frame);                 /* written and not sent: no reply was due after all */
    memset(&actor->msg_end, 0, sizeof actor->msg_end);
}

/* The end of the in-flight message, from the step actor->msg_end.step says, until it is done or
 * one of its hooks waits (kqvm_actor_drive_message goes on from there once the hook ends). */
static void kqvm_actor_end_message(kqvm_actor_registry_t* reg, kqvm_actor_t* actor) {
    kqvm_cpu_t* cpu = &actor->cpu;
    for (;;) {
        if (cpu->status == KQVM_STATUS_TERMINATED) {
            /* lang.actor.stop reached the hook that just ran: the message ends where it stood,
             * its caller gets the stop, not a reply */
            (void)kqvm_actor_take_stop_interrupted(reg, actor);
            kqvm_actor_abandon_message(reg, actor);
            return;
        }
        switch (actor->msg_end.step) {
        case KQVM_END_ON_ERROR:
            actor->msg_end.step = KQVM_END_ON_FAILURE;
            if (kqvm_actor_invoke_on_error(reg, actor)) return;
            break;
        case KQVM_END_ON_FAILURE:
            actor->msg_end.step = KQVM_END_AFTER_FAILED;
            if (kqvm_actor_invoke_on_failure(reg, actor)) return;
            break;
        case KQVM_END_AFTER_FAILED:
            actor->msg_end.step = KQVM_END_FAILED;
            if (kqvm_actor_run_after_message(reg, actor, 0)) return;   /* before any restart */
            break;
        case KQVM_END_FAILED:
            actor->msg_end.step = KQVM_END_NONE;
            if (!actor->msg_expects_reply) {
                kqvm_actor_supervise_crash(reg, actor);
            } else {
                if (actor->msg_end.remote) {
                    /* after onError and onFailure */
                    kqvm_remote_reply_send(actor->msg_end.remote_link, actor->msg_end.remote_frame,
                                          actor->msg_end.remote_len);
                    actor->msg_end.remote_frame = NULL;
                } else {
                    kqvm_actor_registry_fail_reply_with(reg, actor->msg_correlation_id,
                                                       kqvm_val_u64(KQVM_TYPE_UINT64,
                                                                    (uint64_t)(uintptr_t)actor->msg_end.failure));
                    actor->msg_end.failure = NULL;
                }
                /* The failure went to the caller, which is where it belongs: this
                 * actor stays usable, like after any message (it keeps
                 * serving its mailbox). Supervision only ever sees a crash nobody waited on
                 * (the branch above). */
                cpu->status = KQVM_STATUS_RUNNING;
                cpu->fault_opcode = 0;
            }
            kqvm_actor_end_release(actor);
            return;
        case KQVM_END_AFTER_DONE:
            actor->msg_end.step = KQVM_END_NONE;
            if (kqvm_actor_run_after_message(reg, actor, 1)) return;
            break;
        case KQVM_END_AFTER_REMOTE:
            actor->msg_end.step = KQVM_END_REMOTE;
            if (kqvm_actor_run_after_message(reg, actor, 1)) return;
            break;
        case KQVM_END_REMOTE:
            actor->msg_end.step = KQVM_END_NONE;
            kqvm_remote_reply_send(actor->msg_end.remote_link, actor->msg_end.remote_frame, actor->msg_end.remote_len);
            actor->msg_end.remote_frame = NULL;
            kqvm_actor_end_release(actor);
            return;
        case KQVM_END_AFTER_REPLY:
            /* onAfterMessage(method, true) once the reply is out of the frame (the hook
             * reuses it) and before the caller sees the reply. */
            actor->msg_end.step = KQVM_END_REPLY;
            if (kqvm_actor_run_after_message(reg, actor, 1)) return;
            break;
        case KQVM_END_REPLY:
            actor->msg_end.step = KQVM_END_NONE;
            if (actor->cpu.crossing_refused[0] != '\0') {
                /* the reply holds a future, which crosses no actor: the caller's await raises it */
                uint64_t exc = kqvm_cpu_new_exception(&actor->cpu, "koloq_actor_exception", actor->cpu.crossing_refused,
                                                     strlen(actor->cpu.crossing_refused));
                actor->cpu.crossing_refused[0] = '\0';
                kqvm_value_transfer_t* t = exc != 0 ? kqvm_value_transfer_capture(&actor->cpu, exc) : NULL;
                if (t != NULL) {
                    kqvm_actor_registry_fail_reply_with(reg, actor->msg_correlation_id,
                                                       kqvm_val_u64(KQVM_TYPE_UINT64, (uint64_t)(uintptr_t)t));
                } else {
                    kqvm_actor_registry_fail_reply(reg, actor->msg_correlation_id);
                }
            } else {
                kqvm_actor_registry_resolve_reply(reg, actor->msg_correlation_id, actor->msg_end.reply);
            }
            kqvm_actor_end_release(actor);   /* the held caller, if any, resumes: the reply is given */
            return;
        default:
            kqvm_actor_end_release(actor);
            return;
        }
    }
}

static void kqvm_actor_drive_message(kqvm_actor_registry_t* reg, kqvm_actor_t* actor) {
    kqvm_cpu_t* cpu = &actor->cpu;
    for (;;) {
        kqvm_actor_vm_hooks.run(actor);       /* until the message returns, yields or faults */
        uint8_t hook_step = actor->hook_wait.step;
        if (hook_step == 0) {
            break;
        }
        /* a hook of this message waited, and resumed */
        if (cpu->status == KQVM_STATUS_YIELDED) {
            return;                           /* it waits again */
        }
        uint64_t hook_exc = 0;
        int hook_ok = kqvm_actor_hook_end(actor, &hook_exc);
        if (cpu->status == KQVM_STATUS_TERMINATED) {
            break;                            /* stopped while the hook ran: abandoned below */
        }
        if (hook_step == KQVM_HOOK_STEP_END) {
            kqvm_actor_end_message(reg, actor);
            return;
        }
        if (!hook_ok) {
            /* onBeforeMessage raised: the message fails as its handler would have */
            cpu->status = KQVM_STATUS_FAULTED;
            cpu->last_uncaught_exc_addr = hook_exc;
            break;
        }
        kqvm_vm_actor_enter_handler(actor, actor->hook_wait.handler_done);
        kqvm_actor_det_fault_kill(actor);
        if (cpu->status == KQVM_STATUS_FAULTED) {
            break;                            /* the injected `kill`: the handler never runs */
        }
    }
    if (cpu->status == KQVM_STATUS_TERMINATED) {
        (void)kqvm_actor_take_stop_interrupted(reg, actor);   /* lang.actor.stop: the stop marker follows */
        kqvm_actor_abandon_message(reg, actor);
        return;
    }
    if (cpu->status == KQVM_STATUS_YIELDED) {
        /* this message isn't done yet -- its own reply stays unresolved until a LATER
         * kqvm_actor_drive call (via kqvm_actor_resume_message) ends it */
        return;
    }
    memset(&actor->msg_end, 0, sizeof actor->msg_end);

    /* A caller waiting on this message gets the exception that ended it, to
     * raise in its own code
     * (kqvm_actor_raise_callee_failure). Captured before onError runs, into a transfer
     * of its own: this thread must not write the caller's heap. */
    /* a caller on another node gets it as a REPLY, written from this heap (remote.h) */
    int remote = actor->msg_remote_link != 0 && actor->msg_expects_reply;
    actor->msg_end.remote = (uint8_t)remote;
    if (cpu->status == KQVM_STATUS_FAULTED && actor->msg_expects_reply && cpu->last_uncaught_exc_addr != 0) {
        if (remote) {
            actor->msg_end.remote_link = kqvm_remote_reply_write(actor, 1, kqvm_val_none(), cpu->last_uncaught_exc_addr,
                                                                &actor->msg_end.remote_frame, &actor->msg_end.remote_len);
        } else {
            actor->msg_end.failure = kqvm_value_transfer_capture(cpu, cpu->last_uncaught_exc_addr);
        }
    }
    if (cpu->status == KQVM_STATUS_FAULTED && cpu->last_uncaught_exc_addr == 0) {
        /* A fault of the VM, not an exception: said on the error output as the root's is, and,
         * to a caller waiting on the message, an ActorException that names it -- never an
         * actor that ends in silence. */
        char where[192], cls[96], text[320];
        kqvm_vm_actor_fault_text(actor, where, sizeof where);
        const kqvm_type_desc_t* cd = kqvm_rtti_get(cpu->rtti, actor->class_type_id);
        kqvm_rtti_display_type(cpu->rtti, cd, cls, sizeof cls);
        int n = snprintf(text, sizeof text, "the called actor %s faulted: %s", cls, where);
        char line[400];
        snprintf(line, sizeof line, "kqvm: actor %llu (%s): %s\n", (unsigned long long)actor->id, cls, where);
        pal_print_err(line);
        if (actor->msg_expects_reply && n > 0) {
            uint64_t exc = kqvm_cpu_new_exception(cpu, "koloq_actor_exception", text,
                                                 (size_t)n < sizeof text ? (size_t)n : sizeof text - 1);
            if (exc != 0 && remote) {
                actor->msg_end.remote_link = kqvm_remote_reply_write(actor, 1, kqvm_val_none(), exc,
                                                                    &actor->msg_end.remote_frame,
                                                                    &actor->msg_end.remote_len);
            } else if (exc != 0) {
                actor->msg_end.failure = kqvm_value_transfer_capture(cpu, exc);
            }
        }
    }

    if (cpu->status == KQVM_STATUS_FAULTED) {
        actor->msg_end.step = KQVM_END_ON_ERROR;
    } else if (cpu->status != KQVM_STATUS_RUNNING) {
        kqvm_actor_end_release(actor);
        return;
    } else if (!actor->msg_expects_reply) {
        actor->msg_end.step = KQVM_END_AFTER_DONE;
    } else {
        /* A VALUE COMPOSITE reply is taken from the slot's own bytes exactly
         * as an ARGUMENT of that shape is on the way in (see
         * kqvm_cpu_stack_peek_in_place): the slot holds the whole composite,
         * and decoding it as a scalar would keep only its first 8 bytes. */
        kqvm_val_t reply = kqvm_val_none();
        if (actor->vm != NULL) {
            reply = kqvm_actor_vm_hooks.reply(actor);
        } else if (actor->msg_return_type != KQVM_TYPE_NONE) {
            kqvm_type_id_t rtag = kqvm_slot_tag(actor->mem.buf + actor->msg_reply_slot_addr);
            if (rtag >= KQVM_USER_TYPE_ID_START &&
                kqvm_rtti_is_value_composite(actor->cpu.rtti, (kqvm_type_id_t)rtag)) {
                /* Its bytes in the reply slot: the transfer below copies
                 * them out at once (there is no box on this heap). */
                reply = kqvm_val_address(rtag, (uint64_t)(actor->msg_reply_slot_addr + KQVM_SLOT_TAG_BYTES));
            } else {
                reply = kqvm_slot_decode(actor->mem.buf + actor->msg_reply_slot_addr);
            }
        }
        if (remote) {
            /* out of the frame first (the hook reuses it), sent once onAfterMessage ran */
            actor->msg_end.remote_link = kqvm_remote_reply_write(actor, 0, reply, 0, &actor->msg_end.remote_frame,
                                                                &actor->msg_end.remote_len);
            actor->msg_end.step = KQVM_END_AFTER_REMOTE;
        } else {
            /* Built on THIS actor's heap; the requester cannot read it. Wrapped
             * here, on this thread, and opened by the requester on its own
             * (kqvm_actor_open_reply): writing the requester's heap from this
             * thread raced with the requester itself after a `~>`, and a copied
             * reply waiting to be read was held by no GC root. */
            actor->msg_end.reply = kqvm_actor_reply_out(reg, actor, reply, &actor->msg_end.held,
                                                        &actor->msg_end.held_sched);
            actor->msg_end.step = KQVM_END_AFTER_REPLY;
        }
    }
    kqvm_actor_end_message(reg, actor);
}

/* Frame setup for a FRESH mailbox message -- a
 * "clean stack" reset: an actor keeps NO
 * stack state between messages, only its heap instance. Remembers this
 * message's own reply obligations on `actor` (not locals -- see
 * kqvm_actor_drive's own doc comment for why), exposes the sender via
 * `current_sender` (ACTOR_SENDER, vm/dev 15.5), then rebuilds the callee
 * frame (args in reverse-capture order so the first captured argument
 * ends up nearest `self` again, exactly restoring the shape
 * kqvm_actor_capture_args peeled off at ACTOR_SPAWN/ACTOR_CALL/
 * ACTOR_CALL_WAIT time, then self, then the sentinel return address --
 * the SAME frame shape kqvm_calc_dispatch's own CALC-family push
 * produces), and hands off to kqvm_actor_drive.
 */
/* Everything kqvm_actor_begin_message does EXCEPT the final kqvm_actor_drive
 * call -- split out (vm/dev 16.7, onError) so a SYNCHRONOUS, non-mailbox
 * invocation (onError, run directly from inside kqvm_actor_drive's own
 * FAULTED handling) can set up a fresh call frame for a message without
 * recursing back into kqvm_actor_drive itself. Every other caller
 * (kqvm_actor_begin_message, below) is completely unaffected -- this is a
 * pure extraction, no behavior change.
 */
/* Integer / float / bool / char primitives -- the types for which widening a
 * message argument to a callee's declared parameter type (kqvm_cast_value) is
 * meaningful. References, strings, actor refs and futures are excluded on
 * purpose: they already carry the declared tag, and a "cast" between them
 * would be a semantic change, not a representation fix.
 */
static int kqvm_type_is_scalar_primitive(kqvm_type_id_t t) {
    return kqvm_type_is_signed_int(t) || kqvm_type_is_unsigned_int(t) || kqvm_type_is_float(t) ||
           t == KQVM_TYPE_BOOL || t == KQVM_TYPE_CHAR || t == KQVM_TYPE_WCHAR;
}

void kqvm_actor_setup_message_frame(kqvm_actor_registry_t* reg, kqvm_actor_t* actor,
                                           const kqvm_actor_message_t* msg) {
    kqvm_cpu_t* cpu = &actor->cpu;
    actor->msg_is_lifecycle = msg->is_lifecycle;
    actor->msg_fn_name_idx = UINT32_MAX;
    actor->msg_fn_names = NULL;
    if (actor->vm != NULL) {                 /* the frame-register VM lays the message out (actor_glue.c) */
        kqvm_actor_vm_hooks.setup_message(reg, actor, msg);
        return;
    }
    uint64_t target_pc = kqvm_actor_resolve_method_target(actor, msg->method_id);
    const kqvm_function_desc_t* target_fn = kqvm_rtti_find_function(cpu->rtti, (uint32_t)target_pc);
    if (target_fn != NULL) {
        actor->msg_fn_name_idx = target_fn->name_idx;
    }
    actor->msg_expects_reply = (msg->kind != KQVM_ACTOR_MSG_CALL);
    actor->msg_is_signal = msg->is_signal;
    actor->msg_signal_type = msg->signal_type;
    actor->msg_signal_rank = msg->signal_rank;
    actor->msg_return_type = KQVM_TYPE_NONE;
    if (actor->msg_expects_reply && target_fn != NULL) {
        actor->msg_return_type = (kqvm_type_id_t)target_fn->return_type_id;
    }
    actor->msg_correlation_id = msg->correlation_id;
    actor->msg_remote_link = msg->remote_link;
    actor->msg_remote_correlation = msg->remote_correlation;
    cpu->last_uncaught_exc_addr = 0; /* never hand a caller an earlier message's exception */
    cpu->r[KQVM_REG_SP] = kqvm_val_address(KQVM_TYPE_ADDRESS, (uint64_t)actor->mem.stack_top);
    cpu->r[KQVM_REG_FP] = kqvm_val_address(KQVM_TYPE_ADDRESS, (uint64_t)actor->mem.stack_top);
    cpu->current_sender = msg->sender_id;

    size_t sp = (size_t)cpu->r[KQVM_REG_SP].as.u64;
    actor->msg_reply_slot_addr = 0;
    if (actor->msg_expects_reply && actor->msg_return_type != KQVM_TYPE_NONE) {
        /* At the reply's real width, as RESV reserves it: a struct or tuple
         * wider than 8 bytes overflowed an 8-byte slot -- at the very top of
         * the actor's memory (a 12-byte tuple reply, found under ASan). */
        sp = kqvm_cpu_stack_reserve_composite_aware(cpu, sp, actor->msg_return_type);
        actor->msg_reply_slot_addr = sp;
    }
    /* A fired timer (vm/dev 15.15) carries its own `name` NOT as a captured
     * arg (posting stays off the timer thread's own heap entirely) but as
     * `timer_name_idx` -- materialise it as a real Koloq STRING now, on
     * THIS actor's own heap (never the timer thread's), and use it as the
     * message's one-and-only explicit argument instead of `msg->args`
     * (always empty for a timer fire). onTimer's name argument is
     * materialised here, in the
     * worker's CPU/heap context, never on the timer thread.
     */
    uint32_t arg_count = msg->arg_count;
    const kqvm_val_t* args = msg->args;
    kqvm_val_t timer_name_arg;
    if (msg->timer_name_idx != 0 && arg_count == 0 && reg->timers != NULL) {
        const uint8_t* name_bytes;
        uint32_t name_len;
        if (kqvm_timer_manager_get_name(reg->timers, msg->timer_name_idx, &name_bytes, &name_len)) {
            size_t str_addr = kqvm_cpu_heap_alloc(cpu, KQVM_TYPE_STR_VALUE, 4 + name_len);
            if (str_addr != 0) { /* 0: heap exhausted, the actor faults at its loop head */
                memcpy(actor->mem.buf + str_addr, &name_len, sizeof(name_len));
                if (name_len > 0) {
                    memcpy(actor->mem.buf + str_addr + 4, name_bytes, name_len);
                }
            }
            timer_name_arg = kqvm_val_address(KQVM_TYPE_STRING, (uint64_t)str_addr);
            args = &timer_name_arg;
            arg_count = 1;
        }
    }
    /* Coerce each argument to the callee's DECLARED parameter type before
     * pushing. A message argument arrives tagged with whatever the SENDER
     * had -- for a literal, "the smallest type it fits" (kqvm_fetch_imm), so
     * `counter.increment(1)` sends an INT8 -- while the compiled handler
     * reads its parameters at FP displacements baked from the declared
     * types, and a pushed slot's byte size follows the value's own tag
     * (kqvm_primitive_slot_size: align4(KQVM_SLOT_TAG_BYTES + width) -- 8 bytes
     * for INT32, 12 for INT64). One narrower-than-declared argument shifts every later
     * slot, and the handler's read of the last parameter straddles
     * stack_top: a heap-buffer-overflow read ASan reported on the
     * conformance suite's own actor programs (23_actor_basic,
     * 24_actor_sequencing -- the latter's wrong output was this). Widening
     * here is exactly the cast the compiler emits before a direct call;
     * only scalar primitives are coerced (references/strings already carry
     * the declared tag, and nothing else has a meaningful cast).
     */
    kqvm_val_t coerced[KQVM_MAX_ACTOR_MSG_ARGS];
    /* Arguments in transit (kqvm_value_transfer_wrap, on the sender's thread)
     * are copied into THIS actor's heap here, on its own thread. The message
     * keeps and later frees its transfers. Nothing may collect until they
     * are on the stack: until then only C locals hold them. */
    kqvm_val_t opened[KQVM_MAX_ACTOR_MSG_ARGS];
    cpu->gc_suspended++;
    if (arg_count <= KQVM_MAX_ACTOR_MSG_ARGS) {
        for (uint32_t ai = 0; ai < arg_count; ai++) {
            opened[ai] = kqvm_value_transfer_open(cpu, args[ai], 0);
        }
        args = opened;
    }
    if (target_fn != NULL && arg_count <= KQVM_MAX_ACTOR_MSG_ARGS) {
        /* Parameters are the locals at non-negative FP offsets, in
         * ascending offset order; the first (lowest) is `self`, the rest
         * are the message arguments in order -- the mirror image of the
         * reverse-order push loop just below. Locals proper sit at
         * negative offsets and are skipped. */
        const kqvm_local_desc_t* params[KQVM_MAX_ACTOR_MSG_ARGS + 1];
        uint32_t nparams = 0;
        for (uint32_t li = 0; li < target_fn->local_count; li++) {
            const kqvm_local_desc_t* d = &target_fn->locals[li];
            if (d->offset < 0 || nparams >= KQVM_MAX_ACTOR_MSG_ARGS + 1) {
                continue;
            }
            uint32_t pos = nparams;
            while (pos > 0 && params[pos - 1]->offset > d->offset) {
                params[pos] = params[pos - 1];
                pos--;
            }
            params[pos] = d;
            nparams++;
        }
        for (uint32_t ai = 0; ai < arg_count; ai++) {
            coerced[ai] = args[ai];
            if (ai + 1 < nparams) {
                kqvm_type_id_t want = params[ai + 1]->type_id;
                kqvm_type_id_t have = args[ai].tag;
                if (want != have && kqvm_type_is_scalar_primitive(want) && kqvm_type_is_scalar_primitive(have)) {
                    kqvm_val_t v;
                    if (kqvm_cast_value(cpu, args[ai], want, &v)) {
                        coerced[ai] = v;
                    }
                }
            }
        }
        args = coerced;
    }
    uint32_t i = arg_count;
    while (i-- > 0) {
        /* Composite-aware, matching how the CALLEE reads its parameters: a
         * value composite occupies its own inline width in the frame, so a
         * plain push -- which writes an 8-byte reference -- left a struct
         * parameter reading the bytes that follow it instead. The symmetric
         * half of kqvm_actor_capture_args' own composite-aware pop. */
        sp = kqvm_cpu_stack_push_composite_aware(&actor->cpu, sp, args[i]);
    }
    cpu->gc_suspended--;
    /* C++-style `this`-adjustment, for a method inherited from a SECOND or
     * later parent. The method at `target_pc` was compiled against its own
     * defining class T, whose first field it addresses at `self+8`. When it
     * runs on an instance of a derived D where T is not the first parent,
     * T's sub-object sits at a non-zero offset inside D, so the `self`
     * pushed here has to be shifted by `subobject_offset(D, T) - 8`.
     *
     * The compiler already emits this shift for a DIRECT call (which is
     * why an ordinary multiply-inheriting class works), but an actor
     * message is dispatched here, from a method id, with no call site to
     * have done it. Pushing the raw instance address made every such
     * method read its own fields at the FIRST parent's offsets:
     * vm/lang/25_actor_inheritance's `getRate()` returned `checks` (3)
     * instead of `rate` (42) -- a wrong answer, not a crash. The
     * adjustment "answers 8 when
     * no shift is needed".
     */
    uint64_t self_ptr = actor->instance_addr;
    if (target_fn != NULL) {
        kqvm_type_id_t derived_id;
        if (kqvm_heap_object_type_at(&actor->mem, actor->instance_addr, &derived_id)) {
            const char* fn_name = kqvm_rtti_string(cpu->rtti, target_fn->name_idx);
            const char* at = (fn_name != NULL) ? strchr(fn_name, '@') : NULL;
            if (at != NULL && at != fn_name && (size_t)(at - fn_name) < 128u) {
                char class_name[128];
                size_t n = (size_t)(at - fn_name);
                memcpy(class_name, fn_name, n);
                class_name[n] = '\0';
                kqvm_type_id_t defining_id = kqvm_rtti_find_type_by_name(cpu->rtti, class_name);
                uint32_t sub_off;
                if (defining_id != 0 &&
                    kqvm_rtti_subobject_offset(cpu->rtti, derived_id, defining_id, &sub_off)) {
                    self_ptr += (uint64_t)sub_off - 8u;
                }
            }
        }
    }
    /* Adjusted into a second parent, `self` is an address inside the
     * instance: INTERIOR, not a root -- the instance is rooted by
     * self_actor->instance_addr. */
    sp = kqvm_stack_push(&actor->mem, sp,
                        kqvm_val_address(self_ptr == actor->instance_addr ? KQVM_TYPE_ADDRESS : KQVM_TYPE_INTERIOR, self_ptr));
    sp = kqvm_stack_push(&actor->mem, sp, kqvm_val_i64(KQVM_TYPE_INT64, 0)); /* the frame's return slot: none */
    cpu->r[KQVM_REG_SP].as.u64 = (uint64_t)sp;
    cpu->status = KQVM_STATUS_RUNNING;
}
