/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
#include "kqvm/determinism.h"
#include "kqvm/opcode.h"
#include "kqvm/actor.h"
#include "kqvm/call_context.h"
#include "kqvm/frozen.h"
#include "kqvm/actor_glue.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "kqvm/debug.h"
#include "kqvm/profile.h"
#include "kqvm/pal.h"

/* The address space the actors' arenas reserve (T566). An arena is reserved, not committed, so
 * a program linked with --heap-size 2G costs 2 GiB of addresses per actor: on a 39-bit address
 * space (512 GiB: Raspberry Pi OS, some arm64 kernels) about 250 actors took it all, the mmap
 * failed and the spawn faulted, with memory to spare.
 *
 * Where the address space is that small (Linux, its width read from where the stack sits: below
 * 47 bits), the arenas share a budget of half of it: an actor gets at most a sixteenth of what
 * is left of the budget, never less than KQVM_ACTOR_BUDGET_MIN_HEAP (256 MiB) -- a program that
 * spawns few actors keeps its heap size, one that spawns hundreds gets smaller heaps for the
 * last ones. Measured on kqtc's build (T566): 423 actors, whose heaps peak at 164 MiB, most at
 * 1 MiB; with 2G asked, the first 112 get 2G, the next 32 from 2G down to 256 MiB, the rest
 * 256 MiB. A floor of 16 MiB there made kqtc's later units run out of heap. On 47 and 48 bits
 * (x86-64, arm64 with 48 bits, macOS, Windows) there is no budget: nothing is counted, a spawn
 * does what it did. */
#if defined(__linux__)
static size_t g_arena_budget;     /* 0: not computed yet; (size_t)-1: no budget */
static size_t g_arena_reserved;   /* bytes, under __atomic: the arenas counted in the budget */

static size_t kqvm_arena_budget(void) {
    size_t budget = __atomic_load_n(&g_arena_budget, __ATOMIC_RELAXED);
    if (budget != 0) {
        return budget;
    }
    budget = (size_t)-1;
    if (sizeof(void*) == 8) {
        char here;
        uintptr_t top = (uintptr_t)&here;
        size_t bits = 0;
        while (top != 0) { bits++; top >>= 1; }
        if (bits >= 32 && bits < 47) {                  /* 47: an x86-64 Linux's, plenty */
            budget = (size_t)1 << (bits - 1);           /* half of the address space */
        }
    }
    __atomic_store_n(&g_arena_budget, budget, __ATOMIC_RELAXED);   /* the same value whoever wins */
    return budget;
}
#endif

void kqvm_actor_set_address_budget(size_t bytes) {
#if defined(__linux__)
    __atomic_store_n(&g_arena_budget, bytes, __ATOMIC_RELAXED);
#else
    (void)bytes;
#endif
}

/* The heap an actor that asked for `heap_size` gets, given what the arenas reserved already. */
static size_t kqvm_arena_heap(size_t heap_size) {
#if defined(__linux__)
    size_t budget = kqvm_arena_budget();
    if (budget == (size_t)-1) {
        return heap_size;
    }
    if (heap_size <= KQVM_ACTOR_BUDGET_MIN_HEAP) {
        return heap_size;
    }
    size_t used = __atomic_load_n(&g_arena_reserved, __ATOMIC_RELAXED);
    size_t left = used < budget ? budget - used : 0;
    size_t room = (left / 16) & ~(size_t)0xFFFF;        /* a multiple of 64 KiB */
    if (room < KQVM_ACTOR_BUDGET_MIN_HEAP) room = KQVM_ACTOR_BUDGET_MIN_HEAP;
    return heap_size < room ? heap_size : room;
#else
    return heap_size;
#endif
}

static void kqvm_arena_count(kqvm_actor_t* actor) {
#if defined(__linux__)
    if (kqvm_arena_budget() != (size_t)-1) {
        actor->arena_bytes = actor->mem.size - actor->mem.unreserved_below;
        (void)__atomic_add_fetch(&g_arena_reserved, actor->arena_bytes, __ATOMIC_RELAXED);
    }
#else
    (void)actor;
#endif
}

/* An actor's heap given back: first out of the frozen region's list of the CPUs a cycle waits
 * for (it holds nothing any more), then out of the arenas' budget. */
static void kqvm_actor_mem_destroy(kqvm_actor_t* actor) {
    kqvm_frozen_cpu_leave(actor->mem.globals != NULL ? actor->mem.globals->frozen : NULL, &actor->mem);
    kqvm_mem_destroy(&actor->mem);
#if defined(__linux__)
    if (actor->arena_bytes != 0) {
        (void)__atomic_sub_fetch(&g_arena_reserved, actor->arena_bytes, __ATOMIC_RELAXED);
        actor->arena_bytes = 0;
    }
#endif
}

static void kqvm_actor_stream_free(kqvm_actor_stream_t* st);
static void kqvm_actor_stream_complete(kqvm_actor_registry_t* reg, uint64_t correlation, kqvm_val_t value, int faulted);

#if defined(_MSC_VER)
#include <intrin.h>
static volatile long g_background_work;
void kqvm_background_work_add(int delta) {
    (void)_InterlockedExchangeAdd(&g_background_work, (long)delta);
}
int kqvm_background_work_pending(void) {
    return (int)_InterlockedCompareExchange(&g_background_work, 0, 0);
}
#else
static int g_background_work;
void kqvm_background_work_add(int delta) {
    (void)__atomic_add_fetch(&g_background_work, delta, __ATOMIC_ACQ_REL);
}
int kqvm_background_work_pending(void) {
    return __atomic_load_n(&g_background_work, __ATOMIC_ACQUIRE);
}
#endif

void kqvm_actor_registry_init(kqvm_actor_registry_t* reg) {
    reg->mutex = pal_mutex_create();
    reg->wait_collect_wanted = NULL;
    reg->wait_collect = NULL;
    reg->wait_collect_arg = NULL;
    reg->actors = NULL;
    reg->count = 0;
    reg->capacity = 0;
    reg->next_id = KQVM_ACTOR_ROOT_ID + 1;
    reg->next_watch_mark = 1;
    reg->watch_marks = NULL;
    reg->watch_mark_count = 0;
    reg->watch_mark_capacity = 0;
    reg->subscriptions = NULL;
    reg->subscription_count = 0;
    reg->subscription_capacity = 0;
    reg->pending_replies = NULL;
    reg->pending_reply_count = 0;
    reg->pending_reply_capacity = 0;
    reg->next_correlation_id = 1;
    reg->scheduler = NULL;
    reg->restarts = NULL;
    reg->reply_cond = pal_cond_create();
    reg->reply_generation = 0;
    reg->named_pools = NULL;
    reg->named_pool_count = 0;
    reg->named_pool_capacity = 0;
    reg->timers = NULL;
    reg->peek_waiters = NULL;
    reg->peek_waiter_count = 0;
    reg->peek_waiter_capacity = 0;
    reg->group_supervision_mutex = pal_mutex_create();
    reg->registered_names = NULL;
    reg->registered_name_count = 0;
    reg->registered_name_capacity = 0;
    reg->fatal_error = 0;
    reg->fatal_actor_id = 0;
    reg->fatal_reason[0] = '\0';
    reg->fatal_reason_len = 0;
    reg->fatal_stops_actor = 0;
    reg->supervision_config_cache = NULL;
    reg->supervision_config_cache_count = 0;
    reg->supervision_config_cache_capacity = 0;
    reg->mailbox_limit_overrides = NULL;
    reg->mailbox_limit_override_count = 0;
    reg->mailbox_limit_override_capacity = 0;
    reg->max_messages = NULL;
    reg->max_message_count = 0;
    reg->max_message_capacity = 0;
    reg->watchdog = NULL;
    reg->watchdog_stop = 0;
    reg->arrival_mutex = pal_mutex_create();
    reg->refusals = NULL;
    reg->refusal_count = 0;
    reg->refusal_capacity = 0;
    reg->refusal_rules = 0;
    reg->stream_mutex = pal_mutex_create();
    reg->streams = NULL;
    reg->proxy_mutex = pal_mutex_create();
    reg->proxies = NULL;
    reg->next_proxy = 0;
    kqvm_value_transfer_pool_init();
}

/* What `actor` holds for lang.actor.watch: its watchers' entries and its set of marks. */
static void kqvm_actor_free_watching(kqvm_actor_t* actor) {
    while (actor->watchers != NULL) {
        kqvm_watch_entry_t* next = actor->watchers->next;
        pal_free(actor->watchers);
        actor->watchers = next;
    }
    pal_free(actor->watch_marks);
    actor->watch_marks = NULL;
    actor->watch_mark_count = 0;
    actor->watch_mark_capacity = 0;
}

void kqvm_actor_registry_destroy(kqvm_actor_registry_t* reg) {
    /* The watchdog first: it reads the actors this function frees. */
    if (reg->watchdog != NULL) {
        pal_mutex_lock(reg->mutex);
        reg->watchdog_stop = 1;
        pal_mutex_unlock(reg->mutex);
        pal_thread_join(reg->watchdog);
        reg->watchdog = NULL;
    }
    for (size_t i = 0; i < reg->max_message_count; i++) {
        pal_free(reg->max_messages[i].class_name);
    }
    pal_free(reg->max_messages);
    reg->max_messages = NULL;
    reg->max_message_count = 0;
    reg->max_message_capacity = 0;
    /* Named pools are OWNED by this registry (unlike reg->scheduler,
     * the default -- never ours to tear down) -- shut each one's
     * workers down and destroy it before touching a single actor below,
     * so no worker can still be mid-kqvm_actor_run_one_message against
     * an actor this function is about to free out from under it.
     */
    for (size_t i = 0; i < reg->named_pool_count; i++) {
        /* The DEFAULT pool's scheduler is main()'s own, and main shuts it
         * down and destroys it BEFORE calling us -- touching it again here
         * is a double destroy. Only the entry itself is ours to release. */
        if (reg->named_pools[i].owns_sched) {
            kqvm_scheduler_t* sched = (kqvm_scheduler_t*)reg->named_pools[i].sched;
            kqvm_scheduler_shutdown(sched);
            kqvm_scheduler_destroy(sched);
            pal_free(sched);
        }
        pal_free(reg->named_pools[i].name);
    }
    if (reg->named_pools != NULL) {
        pal_free(reg->named_pools);
    }
    reg->named_pools = NULL;
    reg->named_pool_count = 0;
    reg->named_pool_capacity = 0;

    for (size_t i = 0; i < reg->count; i++) {
        kqvm_actor_t* actor = reg->actors[i];
        if (actor == NULL) {
            continue;
        }
        if (actor->vm != NULL && kqvm_actor_vm_hooks.release != NULL) {
            kqvm_actor_vm_hooks.release(actor);   /* an actor alive at the end: its VM, as kqvm_actor_destroy gives it back */
        }
        while (actor->mailbox_head != NULL) {
            kqvm_actor_message_t* msg = actor->mailbox_head;
            actor->mailbox_head = msg->next;
            kqvm_actor_message_destroy(msg);
        }
        while (actor->overflow_head != NULL) {
            kqvm_actor_message_t* msg = actor->overflow_head;
            actor->overflow_head = msg->next;
            kqvm_actor_message_destroy(msg);
        }
        while (actor->held_head != NULL) {
            kqvm_actor_message_t* msg = actor->held_head;
            actor->held_head = msg->next;
            kqvm_actor_message_destroy(msg);
        }
        pal_mutex_destroy(actor->mailbox_mutex);
        kqvm_actor_mem_destroy(actor);
        pal_free(actor->checkpoint);
        kqvm_call_context_release(actor->cpu.call_ctx);
        kqvm_cancel_token_release(actor->cpu.call_token);
        free(actor->msg_caller);
        free(actor->cpu.msg_trace);
        pal_free(actor->restart_times);
        for (uint32_t a = 0; actor->init_args != NULL && a < actor->init_arg_count; a++) {
            kqvm_value_transfer_drop(actor->init_args[a]);
        }
        pal_free(actor->init_args);
        kqvm_actor_free_watching(actor);
        pal_free(actor);
    }
    if (reg->actors != NULL) {
        pal_free(reg->actors);
    }
    reg->actors = NULL;
    reg->count = 0;
    reg->capacity = 0;

    if (reg->pending_replies != NULL) {
        /* Replies and failures nobody consumed (an awaitAny leaves the other
         * futures, a `~>` may never be awaited) still own their transfers. */
        for (size_t i = 0; i < reg->pending_reply_count; i++) {
            kqvm_actor_pending_reply_t* e = &reg->pending_replies[i];
            kqvm_value_transfer_free((kqvm_value_transfer_t*)(uintptr_t)e->reply_timeout);   /* a `within` not reached */
            if (!e->resolved) {
                continue;
            }
            if (e->faulted) {
                kqvm_value_transfer_free((kqvm_value_transfer_t*)(uintptr_t)e->value.as.u64);
            } else {
                kqvm_value_transfer_drop(e->value);
            }
        }
        pal_free(reg->pending_replies);
    }
    reg->pending_replies = NULL;
    reg->pending_reply_count = 0;
    reg->pending_reply_capacity = 0;

    if (reg->peek_waiters != NULL) {
        pal_free(reg->peek_waiters);
    }
    reg->peek_waiters = NULL;
    reg->peek_waiter_count = 0;
    reg->peek_waiter_capacity = 0;

    pal_mutex_destroy(reg->group_supervision_mutex);
    reg->group_supervision_mutex = NULL;

    for (size_t i = 0; i < reg->registered_name_count; i++) {
        pal_free(reg->registered_names[i].name);
    }
    if (reg->registered_names != NULL) {
        pal_free(reg->registered_names);
    }
    reg->registered_names = NULL;
    reg->registered_name_count = 0;
    reg->registered_name_capacity = 0;

    for (size_t i = 0; i < reg->supervision_config_cache_count; i++) {
        kqvm_supervision_config_t* cfg = reg->supervision_config_cache[i].config;
        if (cfg != NULL) {
            pal_free(cfg->group_restart_times);
            pal_free(cfg);
        }
        pal_free(reg->supervision_config_cache[i].actor_name);
        pal_free(reg->supervision_config_cache[i].class_name);
    }
    if (reg->supervision_config_cache != NULL) {
        pal_free(reg->supervision_config_cache);
    }
    reg->supervision_config_cache = NULL;
    reg->supervision_config_cache_count = 0;
    reg->supervision_config_cache_capacity = 0;
    for (size_t i = 0; i < reg->mailbox_limit_override_count; i++) {
        pal_free(reg->mailbox_limit_overrides[i].class_name);
    }
    pal_free(reg->mailbox_limit_overrides);
    reg->mailbox_limit_overrides = NULL;
    pal_free(reg->refusals);
    reg->refusals = NULL;
    reg->refusal_count = 0;
    reg->refusal_capacity = 0;
    if (reg->arrival_mutex != NULL) {
        pal_mutex_destroy(reg->arrival_mutex);
        reg->arrival_mutex = NULL;
    }
    while (reg->streams != NULL) {
        kqvm_actor_stream_t* next = reg->streams->next;
        kqvm_actor_stream_free(reg->streams);
        reg->streams = next;
    }
    if (reg->stream_mutex != NULL) {
        pal_mutex_destroy(reg->stream_mutex);
        reg->stream_mutex = NULL;
    }
    while (reg->proxies != NULL) {
        kqvm_actor_proxy_t* next = reg->proxies->next;
        free(reg->proxies->url);
        free(reg->proxies->lost_detail);
        free(reg->proxies->contract);
        free(reg->proxies);
        reg->proxies = next;
    }
    if (reg->proxy_mutex != NULL) {
        pal_mutex_destroy(reg->proxy_mutex);
        reg->proxy_mutex = NULL;
    }
    kqvm_value_transfer_pool_release();
    reg->mailbox_limit_override_count = 0;
    reg->mailbox_limit_override_capacity = 0;

    for (size_t i = 0; i < reg->subscription_count; i++) {
        pal_free(reg->subscriptions[i].name);
    }
    pal_free(reg->subscriptions);
    reg->subscriptions = NULL;
    reg->subscription_count = 0;
    pal_free(reg->watch_marks);
    reg->watch_marks = NULL;
    reg->watch_mark_count = 0;
    reg->watch_mark_capacity = 0;

    pal_mutex_destroy(reg->mutex);
    reg->mutex = NULL;

    pal_cond_destroy(reg->reply_cond);
    reg->reply_cond = NULL;
}

static int kqvm_actor_registry_grow(kqvm_actor_registry_t* reg) {
    size_t new_cap = (reg->capacity == 0) ? 8 : reg->capacity * 2;
    kqvm_actor_t** grown = (kqvm_actor_t**)pal_alloc(sizeof(kqvm_actor_t*) * new_cap);
    if (grown == NULL) {
        return 0;
    }
    if (reg->actors != NULL) {
        memcpy(grown, reg->actors, sizeof(kqvm_actor_t*) * reg->count);
        pal_free(reg->actors);
    }
    reg->actors = grown;
    reg->capacity = new_cap;
    return 1;
}

kqvm_actor_t* kqvm_actor_spawn(kqvm_actor_registry_t* reg, const kqvm_rtti_table_t* rtti,
                              kqvm_type_id_t class_type_id, const kqvm_globals_t* globals, size_t heap_size, size_t stack_size) {
    return kqvm_actor_spawn_sized(reg, rtti, class_type_id, globals, heap_size, stack_size, NULL);
}

kqvm_actor_t* kqvm_actor_spawn_sized(kqvm_actor_registry_t* reg, const kqvm_rtti_table_t* rtti,
                                    kqvm_type_id_t class_type_id, const kqvm_globals_t* globals, size_t heap_size,
                                    size_t stack_size, int* no_room) {
    if (no_room != NULL) *no_room = 0;
    /* Heap/stack/CPU setup happens BEFORE the lock -- it touches only
     * this soon-to-be-registered actor's own, not-yet-shared memory, so
     * there's nothing to race against yet; only the registry's own
     * array/id-counter mutations below need it.
     */
    kqvm_actor_t* actor = (kqvm_actor_t*)pal_alloc(sizeof(kqvm_actor_t));
    if (actor == NULL) {
        return NULL;
    }
    memset(actor, 0, sizeof(*actor));
    actor->epoch = 1;
    actor->msg_chain = NULL;
    actor->msg_caller_sender = KQVM_ACTOR_NO_SENDER;
    actor->msg_caller = NULL;

    /* A reservation that fails (a ulimit -v, an address space full) is tried again with a heap
     * half as large, down to KQVM_ACTOR_MIN_HEAP: the actor gets a smaller heap, and one that
     * really needs more fails its message out of heap. Below that, the spawn is refused with
     * *no_room set: the spawner raises ActorException (actor_glue.c), never a fault. */
    heap_size = kqvm_arena_heap(heap_size);
    while (!kqvm_mem_init_shared(&actor->mem, globals, heap_size, stack_size)) {
        if (heap_size / 2 < KQVM_ACTOR_MIN_HEAP) {
            pal_free(actor);
            if (no_room != NULL) *no_room = 1;
            return NULL;
        }
        heap_size = (heap_size / 2) & ~(size_t)0xFFFF;   /* stays a multiple of 64 KiB */
    }
    kqvm_arena_count(actor);
    kqvm_cpu_init(&actor->cpu, &actor->mem, rtti);
    actor->cpu.self_actor = actor; /* cpu.h's own doc comment on self_actor: lets ACTOR_CALL_WAIT/
                                     * FUTURE_WAIT (cpu.c) tell a worker-dispatched actor's own CPU
                                     * apart from root's, without a registry lookup */
    /* A spawned actor's own message handler can itself use ACTOR_SPAWN/
     * ACTOR_CALL/ACTOR_CALL_WAIT/ACTOR_CALL_ASYNC/FUTURE_WAIT (nothing
     * about those opcodes' handlers assumes the caller is root) -- they
     * all read `cpu->actor_registry` (every one of them) and, for
     * ACTOR_SPAWN specifically, `cpu->globals` too (to pass the SAME
     * shared globals along to whatever it spawns, not a fresh private
     * set) -- both must be set here, not left at kqvm_cpu_init's own
     * NULL default, or the very first actor-family opcode a spawned
     * actor's own code executes faults on an "unconfigured dependency"
     * exactly like an unconfigured root CPU would.
     */
    actor->cpu.actor_registry = reg;
    actor->cpu.globals = globals;
    actor->mailbox_mutex = pal_mutex_create();
    if (actor->mailbox_mutex == NULL) {
        kqvm_actor_mem_destroy(actor);
        pal_free(actor);
        return NULL;
    }

    pal_mutex_lock(reg->mutex);
    if ((reg->next_id & KQVM_ACTOR_REMOTE_BIT) != 0 ||
        (reg->count == reg->capacity && !kqvm_actor_registry_grow(reg))) {
        pal_mutex_unlock(reg->mutex);
        pal_mutex_destroy(actor->mailbox_mutex);
        kqvm_actor_mem_destroy(actor);
        pal_free(actor);
        return NULL;
    }

    actor->id = reg->next_id++;
    actor->cpu.actor_id = actor->id; /* ACTOR_SELF reads this once this actor's CPU runs */
    actor->class_type_id = class_type_id;
    actor->state = KQVM_ACTOR_RUNNABLE;
    actor->mailbox_head = NULL;
    actor->mailbox_tail = NULL;
    actor->mailbox_count = 0;
    actor->sched_queued = 0;
    actor->sched_running = 0;
    actor->stop_requested = 0;
    actor->stop_target = 0;
    actor->sched_next = NULL;
    actor->sched_blocked = 0;
    actor->sched_resume_pending = 0;
    actor->sched_wake_asked_id = 0;
    actor->sched_timeout_asked_id = 0;
    actor->supervision = NULL;
    actor->restart_times = NULL;
    actor->restart_time_count = 0;
    actor->restart_time_capacity = 0;
    actor->init_args = NULL;
    actor->init_arg_count = 0;

    reg->actors[reg->count++] = actor;
    pal_mutex_unlock(reg->mutex);
    /* a CPU each cycle of the frozen region's release waits for */
    kqvm_frozen_cpu_join(globals != NULL ? globals->frozen : NULL, &actor->mem, actor->id);
    KQVM_DEBUG_ACTOR_SPAWN_HOOK(&actor->cpu);
    return actor;
}

/* Under the registry's mutex: the actor `id`, or NULL. An actor's place in `actors` is its id
 * less the first one: kqvm_actor_spawn gives the next id and the next place together, under the
 * mutex, and a destroyed actor leaves a hole, never moved. */
static kqvm_actor_t* kqvm_actor_at_locked(const kqvm_actor_registry_t* reg, uint64_t id) {
    if (id <= KQVM_ACTOR_ROOT_ID || id - (KQVM_ACTOR_ROOT_ID + 1) >= reg->count) {
        return NULL;
    }
    kqvm_actor_t* actor = reg->actors[id - (KQVM_ACTOR_ROOT_ID + 1)];
    return actor != NULL && actor->id == id ? actor : NULL;
}

kqvm_actor_t* kqvm_actor_lookup(const kqvm_actor_registry_t* reg, uint64_t id) {
    pal_mutex_lock(reg->mutex);
    kqvm_actor_t* found = kqvm_actor_at_locked(reg, id);
    pal_mutex_unlock(reg->mutex);
    return found;
}

int kqvm_actor_class_of(const kqvm_actor_registry_t* reg, uint64_t id, kqvm_type_id_t* out) {
    pal_mutex_lock(reg->mutex);
    kqvm_actor_t* found = kqvm_actor_at_locked(reg, id);
    if (found != NULL) {
        *out = found->class_type_id;
    }
    pal_mutex_unlock(reg->mutex);
    return found != NULL;
}

int kqvm_actor_registry_has_concurrent_scheduler(kqvm_actor_registry_t* reg) {
    if (reg->scheduler != NULL) {
        return 1;
    }
    pal_mutex_lock(reg->mutex);
    int has_pool = reg->named_pool_count > 0;
    pal_mutex_unlock(reg->mutex);
    return has_pool;
}

struct kqvm_scheduler* kqvm_actor_registry_get_or_create_pool(kqvm_actor_registry_t* reg, const char* name,
                                                              size_t name_len, size_t worker_count) {
    pal_mutex_lock(reg->mutex);
    for (size_t i = 0; i < reg->named_pool_count; i++) {
        if (reg->named_pools[i].name_len == name_len &&
            memcmp(reg->named_pools[i].name, name, name_len) == 0) {
            struct kqvm_scheduler* existing = reg->named_pools[i].sched;
            pal_mutex_unlock(reg->mutex);
            return existing;
        }
    }

    if (reg->named_pool_count == reg->named_pool_capacity) {
        size_t new_cap = (reg->named_pool_capacity == 0) ? 4 : reg->named_pool_capacity * 2;
        kqvm_actor_named_pool_t* grown =
            (kqvm_actor_named_pool_t*)pal_alloc(sizeof(kqvm_actor_named_pool_t) * new_cap);
        if (grown == NULL) {
            pal_mutex_unlock(reg->mutex);
            return NULL;
        }
        if (reg->named_pools != NULL) {
            memcpy(grown, reg->named_pools, sizeof(kqvm_actor_named_pool_t) * reg->named_pool_count);
            pal_free(reg->named_pools);
        }
        reg->named_pools = grown;
        reg->named_pool_capacity = new_cap;
    }

    char* name_copy = (char*)pal_alloc(name_len > 0 ? name_len : 1);
    if (name_copy == NULL) {
        pal_mutex_unlock(reg->mutex);
        return NULL;
    }
    if (name_len > 0) {
        memcpy(name_copy, name, name_len);
    }

    kqvm_scheduler_t* sched = (kqvm_scheduler_t*)pal_alloc(sizeof(kqvm_scheduler_t));
    if (sched == NULL) {
        pal_free(name_copy);
        pal_mutex_unlock(reg->mutex);
        return NULL;
    }

    if (!kqvm_scheduler_init(sched, reg)) {
        pal_free(sched);
        pal_free(name_copy);
        pal_mutex_unlock(reg->mutex);
        return NULL;
    }
    /* Asked for, else runtime.toml's [runtime.pools.<name>].threads, else
     * one per core. */
    size_t actual_workers = worker_count;
    if (actual_workers == 0) {
        actual_workers = kqvm_runtime_config_pool_threads(name, name_len);
    }
    if (actual_workers == 0) {
        actual_workers = pal_hardware_concurrency();
    }
    if (kqvm_det_on()) {
        actual_workers = 1; /* the deterministic mode runs one worker per pool */
    }
    if (!kqvm_scheduler_start(sched, actual_workers)) {
        kqvm_scheduler_destroy(sched);
        pal_free(sched);
        pal_free(name_copy);
        pal_mutex_unlock(reg->mutex);
        return NULL;
    }

    reg->named_pools[reg->named_pool_count].name = name_copy;
    reg->named_pools[reg->named_pool_count].name_len = name_len;
    reg->named_pools[reg->named_pool_count].sched = sched;
    reg->named_pools[reg->named_pool_count].owns_sched = 1;
    reg->named_pool_count++;

    pal_mutex_unlock(reg->mutex);
    return sched;
}

int kqvm_actor_registry_publish_default_pool(kqvm_actor_registry_t* reg, const char* name,
                                             size_t name_len) {
    if (reg == NULL || reg->scheduler == NULL || name_len == 0) {
        return 0;
    }
    pal_mutex_lock(reg->mutex);
    for (size_t i = 0; i < reg->named_pool_count; i++) {
        if (reg->named_pools[i].name_len == name_len &&
            memcmp(reg->named_pools[i].name, name, name_len) == 0) {
            pal_mutex_unlock(reg->mutex);
            return 1; /* already published */
        }
    }
    if (reg->named_pool_count == reg->named_pool_capacity) {
        size_t new_cap = (reg->named_pool_capacity == 0) ? 4 : reg->named_pool_capacity * 2;
        kqvm_actor_named_pool_t* grown =
            (kqvm_actor_named_pool_t*)pal_alloc(sizeof(kqvm_actor_named_pool_t) * new_cap);
        if (grown == NULL) {
            pal_mutex_unlock(reg->mutex);
            return 0;
        }
        if (reg->named_pools != NULL) {
            memcpy(grown, reg->named_pools, sizeof(kqvm_actor_named_pool_t) * reg->named_pool_count);
            pal_free(reg->named_pools);
        }
        reg->named_pools = grown;
        reg->named_pool_capacity = new_cap;
    }
    char* name_copy = (char*)pal_alloc(name_len);
    if (name_copy == NULL) {
        pal_mutex_unlock(reg->mutex);
        return 0;
    }
    memcpy(name_copy, name, name_len);
    reg->named_pools[reg->named_pool_count].name = name_copy;
    reg->named_pools[reg->named_pool_count].name_len = name_len;
    reg->named_pools[reg->named_pool_count].sched = reg->scheduler;
    reg->named_pools[reg->named_pool_count].owns_sched = 0;
    reg->named_pool_count++;
    pal_mutex_unlock(reg->mutex);
    return 1;
}

void kqvm_actor_destroy(kqvm_actor_registry_t* reg, kqvm_actor_t* actor) {
    pal_mutex_lock(reg->mutex);
    if (kqvm_actor_at_locked(reg, actor->id) == actor) {
        reg->actors[actor->id - (KQVM_ACTOR_ROOT_ID + 1)] = NULL; /* id never reused: leave a hole, don't compact */
    }
    pal_mutex_unlock(reg->mutex);
    if (actor->vm != NULL && kqvm_actor_vm_hooks.release != NULL) {
        kqvm_actor_vm_hooks.release(actor);   /* the frame-register VM of the actor (actor_glue.h) */
    }
    while (actor->held_head != NULL) {             /* held by the arrival policy, never released */
        kqvm_actor_message_t* msg = actor->held_head;
        actor->held_head = msg->next;
        kqvm_actor_message_destroy(msg);
    }
    pal_mutex_destroy(actor->mailbox_mutex);
    kqvm_actor_mem_destroy(actor);
    pal_free(actor->checkpoint);
    kqvm_call_context_release(actor->cpu.call_ctx);
    kqvm_cancel_token_release(actor->cpu.call_token);
    pal_free(actor->restart_times);
    free(actor->msg_chain);
    free(actor->msg_caller);
    free(actor->cpu.msg_trace);
    for (uint32_t i = 0; actor->init_args != NULL && i < actor->init_arg_count; i++) {
        kqvm_value_transfer_drop(actor->init_args[i]);
    }
    pal_free(actor->init_args);
    kqvm_actor_free_watching(actor);
    pal_free(actor);
}

void kqvm_actor_release_heap(kqvm_actor_t* actor) {
    pal_mutex_lock(actor->mailbox_mutex);
    if (!actor->heap_released) {
        actor->heap_released = 1;
        kqvm_cpu_settle_lent(&actor->cpu);   /* a loan still out reads this heap: taken back before it goes */
        actor->released_stats = actor->mem.gc.stats;
        kqvm_actor_mem_destroy(actor);
        for (uint32_t i = 0; actor->init_args != NULL && i < actor->init_arg_count; i++) {
            kqvm_value_transfer_drop(actor->init_args[i]);
        }
        pal_free(actor->init_args);
        actor->init_args = NULL;
        actor->init_arg_count = 0;
        pal_free(actor->checkpoint);
        actor->checkpoint = NULL;
        actor->checkpoint_len = 0;
        free(actor->cpu.resume_rebuilt);             /* an image's state that never ran a message */
        actor->cpu.resume_rebuilt = NULL;
        actor->cpu.resume_rebuilt_count = 0;
    }
    pal_mutex_unlock(actor->mailbox_mutex);
}

/* A message not linked yet, its arguments copied (the caller's buffer is not kept); NULL when
 * an allocation fails. */
static kqvm_actor_message_t* kqvm_actor_message_new(uint64_t method_id, const kqvm_val_t* args, uint32_t arg_count,
                                                  uint64_t sender_id, kqvm_actor_msg_kind_t kind,
                                                  uint64_t correlation_id, uint32_t timer_name_idx, int is_lifecycle) {
    kqvm_actor_message_t* msg = (kqvm_actor_message_t*)pal_alloc(sizeof(kqvm_actor_message_t));
    if (msg == NULL) {
        return NULL;
    }
    msg->args = NULL;
    if (arg_count > 0) {
        msg->args = (kqvm_val_t*)pal_alloc(sizeof(kqvm_val_t) * arg_count);
        if (msg->args == NULL) {
            pal_free(msg);
            return NULL;
        }
        memcpy(msg->args, args, sizeof(kqvm_val_t) * arg_count);
    }
    msg->method_id = method_id;
    msg->arg_count = arg_count;
    msg->sender_id = sender_id;
    msg->kind = kind;
    msg->correlation_id = correlation_id;
    msg->timer_name_idx = timer_name_idx;
    msg->timer_due_ns = 0;
    msg->is_lifecycle = is_lifecycle;
    msg->counted = 0;
    msg->admit_token = 0;
    msg->gone_mark = 0;
    msg->gone_actor = 0;
    msg->gone_reason = 0;
    msg->gone_detail = NULL;
    msg->is_signal = 0;
    msg->signal_type = 0;
    msg->signal_rank = 0;
    msg->first_arrival_ms = kqvm_clock_wall_ns() / 1000000u;   /* its first arrival: now, on the program's clock */
    msg->image_fields = NULL;
    msg->image_fields_len = 0;
    msg->ctx = NULL;
    msg->token = NULL;
    msg->bound_epoch = 0;
    msg->remote_link = 0;
    msg->remote_correlation = 0;
    msg->deadline_ns = 0;
    msg->expire_ns = 0;
    msg->chain = NULL;
    msg->caller = NULL;
    msg->is_hook = 0;
    msg->caller_given = 0;
    memset(msg->call_id, 0, sizeof msg->call_id);
    msg->has_call_id = 0;
    msg->trace = NULL;
    msg->context_given = 0;
    msg->next = NULL;
    return msg;
}

/* Under mailbox_mutex: `msg` at the end of the mailbox. */
static void kqvm_actor_mailbox_append_locked(kqvm_actor_t* actor, kqvm_actor_message_t* msg) {
    if (actor->mailbox_tail != NULL) {
        actor->mailbox_tail->next = msg;
    } else {
        actor->mailbox_head = msg;
    }
    actor->mailbox_tail = msg;
    actor->mailbox_count++;
    if (msg->counted) {
        actor->mailbox_counted++;
    }
}

void kqvm_actor_mailbox_reorder_last(kqvm_actor_t* actor, uint64_t pick) {
    pal_mutex_lock(actor->mailbox_mutex);
    kqvm_actor_message_t* last = actor->mailbox_tail;
    if (last != NULL && last != actor->mailbox_head && last->counted) {
        /* the messages it may overtake: the program's, after the last of the runtime's own */
        size_t before = 0;
        kqvm_actor_message_t* first = NULL;
        for (kqvm_actor_message_t* m = actor->mailbox_head; m != last; m = m->next) {
            if (!m->counted) {
                first = NULL;
                before = 0;
            } else {
                if (first == NULL) first = m;
                before++;
            }
        }
        if (before > 0) {
            size_t at = (size_t)(pick % before);       /* it goes before the at-th of them */
            kqvm_actor_message_t* prev = NULL;
            kqvm_actor_message_t* m = actor->mailbox_head;
            while (m != first) { prev = m; m = m->next; }
            for (size_t k = 0; k < at; k++) { prev = m; m = m->next; }
            kqvm_actor_message_t* before_last = m;
            while (before_last->next != last) before_last = before_last->next;
            before_last->next = NULL;                  /* unlinked from the tail */
            actor->mailbox_tail = before_last;
            last->next = m;                            /* linked before m */
            if (prev != NULL) prev->next = last; else actor->mailbox_head = last;
        }
    }
    pal_mutex_unlock(actor->mailbox_mutex);
}

int kqvm_actor_mailbox_post(kqvm_actor_t* actor, uint64_t method_id, const kqvm_val_t* args,
                            uint32_t arg_count, uint64_t sender_id, kqvm_actor_msg_kind_t kind,
                            uint64_t correlation_id, uint32_t timer_name_idx, int is_lifecycle) {
    /* Allocation happens BEFORE the lock -- it touches only this
     * not-yet-linked message, nothing shared yet. */
    kqvm_actor_message_t* msg = kqvm_actor_message_new(method_id, args, arg_count, sender_id, kind, correlation_id,
                                                     timer_name_idx, is_lifecycle);
    if (msg == NULL) {
        return 0;
    }
    pal_mutex_lock(actor->mailbox_mutex);
    kqvm_actor_mailbox_append_locked(actor, msg);
    pal_mutex_unlock(actor->mailbox_mutex);
    return 1;
}

int kqvm_actor_mailbox_post_remote_unscheduled(kqvm_actor_t* actor, uint64_t method_id, const kqvm_val_t* args,
                                              uint32_t arg_count, kqvm_actor_msg_kind_t kind, uint64_t link,
                                              uint64_t remote_correlation, uint64_t deadline_ns,
                                              struct kqvm_cancel_token* token, struct kqvm_call_context* ctx,
                                              char* chain, char* caller, const uint8_t* call_id, char* trace,
                                              uint64_t sender_id, uint32_t* retry_ms) {
    kqvm_actor_message_t* msg = kqvm_actor_message_new(method_id, args, arg_count, sender_id, kind, 0, 0, 0);
    if (msg == NULL) {
        kqvm_cancel_token_release(token);
        kqvm_call_context_release(ctx);
        free(chain);
        free(caller);
        free(trace);
        return 0;
    }
    memcpy(msg->call_id, call_id, sizeof msg->call_id);
    msg->has_call_id = 1;
    msg->trace = trace;
    msg->remote_link = link;
    msg->remote_correlation = remote_correlation;
    msg->deadline_ns = deadline_ns;
    msg->expire_ns = deadline_ns;
    msg->token = token;   /* the message owns them now: its destruction gives them back */
    msg->ctx = ctx;
    msg->chain = chain;
    msg->caller = caller;
    msg->counted = 1;   /* under the bound, as a call of this process */
    const kqvm_supervision_config_t* cfg = actor->supervision;
    uint32_t limit = cfg != NULL ? cfg->mailbox_limit : 0;
    pal_mutex_lock(actor->mailbox_mutex);
    if (limit != 0 && (actor->mailbox_counted >= limit || actor->overflow_head != NULL)) {
        /* full: refused before it enters, whatever `when_full` says -- a call from a link neither
         * waits for room nor takes another's; one without a reply is counted dropped */
        size_t queued = actor->mailbox_counted + actor->overflow_count;
        if (kind == KQVM_ACTOR_MSG_CALL) actor->mailbox_dropped++;
        pal_mutex_unlock(actor->mailbox_mutex);
        if (retry_ms != NULL) *retry_ms = kqvm_actor_advised_delay_ms(actor, queued);
        msg->arg_count = 0;   /* the arguments stay the caller's */
        kqvm_actor_message_destroy(msg);
        return KQVM_REMOTE_POST_FULL;
    }
    kqvm_actor_mailbox_append_locked(actor, msg);
    pal_mutex_unlock(actor->mailbox_mutex);
    return 1;
}

uint32_t kqvm_actor_advised_delay_ms(const kqvm_actor_t* actor, size_t queued) {
#if defined(_MSC_VER)
    uint64_t busy = *(volatile const uint64_t*)&actor->busy_ns;
    uint64_t ended = *(volatile const uint64_t*)&actor->busy_messages;
#else
    uint64_t busy = __atomic_load_n(&actor->busy_ns, __ATOMIC_RELAXED);
    uint64_t ended = __atomic_load_n(&actor->busy_messages, __ATOMIC_RELAXED);
#endif
    if (ended == 0) return KQVM_ADVISED_DELAY_UNMEASURED_MS;
    double ms = (double)busy / (double)ended / 1e6 * (double)queued;
    if (ms < (double)KQVM_ADVISED_DELAY_MIN_MS) return KQVM_ADVISED_DELAY_MIN_MS;
    if (ms > (double)KQVM_ADVISED_DELAY_MAX_MS) return KQVM_ADVISED_DELAY_MAX_MS;
    return (uint32_t)ms;
}

int kqvm_actor_mailbox_post_recorded(kqvm_actor_t* actor, uint64_t method_id, const kqvm_val_t* args,
                                   uint32_t arg_count, uint64_t sender_id, kqvm_actor_msg_kind_t kind,
                                   uint64_t correlation_id, uint32_t timer_name_idx, uint64_t first_arrival_ms, const uint8_t* fields,
                                   uint32_t fields_len, uint64_t bound_epoch,
                                   struct kqvm_call_context* ctx, struct kqvm_cancel_token* token) {
    kqvm_actor_message_t* msg = kqvm_actor_message_new(method_id, args, arg_count, sender_id, kind, correlation_id,
                                                     timer_name_idx, 0);
    if (msg == NULL) {
        kqvm_call_context_release(ctx);
        kqvm_cancel_token_release(token);
        return 0;
    }
    msg->ctx = ctx;              /* the message owns them now: its destruction gives them back */
    msg->token = token;
    if (fields != NULL && fields_len > 0) {
        msg->image_fields = (uint8_t*)pal_alloc(fields_len);
        if (msg->image_fields == NULL) {
            kqvm_call_context_release(msg->ctx);
            kqvm_cancel_token_release(msg->token);
            pal_free(msg->args);
            pal_free(msg);
            return 0;
        }
        memcpy(msg->image_fields, fields, fields_len);
        msg->image_fields_len = fields_len;
    }
    msg->first_arrival_ms = first_arrival_ms;
    msg->bound_epoch = bound_epoch;
    pal_mutex_lock(actor->mailbox_mutex);
    kqvm_actor_mailbox_append_locked(actor, msg);
    pal_mutex_unlock(actor->mailbox_mutex);
    return 1;
}

int kqvm_actor_mailbox_post_timer(kqvm_actor_t* actor, uint64_t method_id, uint32_t timer_name_idx,
                                  uint64_t first_arrival_ms, uint64_t bound_epoch, uint64_t due_ns, int once_queued) {
    if (once_queued) {
        pal_mutex_lock(actor->mailbox_mutex);
        int waiting = 0;
        for (const kqvm_actor_message_t* m = actor->mailbox_head; m != NULL && !waiting; m = m->next) {
            waiting = m->timer_name_idx == timer_name_idx && m->bound_epoch == bound_epoch;
        }
        pal_mutex_unlock(actor->mailbox_mutex);
        if (waiting) {
            return 0;   /* only the timer thread posts a periodic firing: none can arrive meanwhile */
        }
    }
    kqvm_actor_message_t* msg = kqvm_actor_message_new(method_id, NULL, 0, KQVM_ACTOR_NO_SENDER, KQVM_ACTOR_MSG_CALL, 0,
                                                     timer_name_idx, 0);
    if (msg == NULL) {
        return 0;
    }
    msg->first_arrival_ms = first_arrival_ms;
    msg->bound_epoch = bound_epoch;
    msg->timer_due_ns = due_ns;
    pal_mutex_lock(actor->mailbox_mutex);
    kqvm_actor_message_t* tail = actor->mailbox_tail;
    if (tail == NULL || tail->timer_due_ns <= due_ns) {
        kqvm_actor_mailbox_append_locked(actor, msg);
    } else {
        /* after the last message that is not a firing due later: only the firings at the end
         * move behind it (any other message has no deadline, 0) */
        kqvm_actor_message_t* after = NULL;
        for (kqvm_actor_message_t* m = actor->mailbox_head; m != NULL; m = m->next) {
            if (m->timer_due_ns <= due_ns) {
                after = m;
            }
        }
        if (after == NULL) {
            msg->next = actor->mailbox_head;
            actor->mailbox_head = msg;
        } else {
            msg->next = after->next;
            after->next = msg;
        }
        actor->mailbox_count++;   /* a firing is never counted against the bound */
    }
    pal_mutex_unlock(actor->mailbox_mutex);
    return 1;
}

int kqvm_actor_mailbox_post_gone(kqvm_actor_t* actor, uint64_t method_id, uint64_t mark, uint64_t gone_actor,
                                uint8_t reason, const char* detail) {
    /* outside the mailbox's bound, never dropped for room; an application message, which
     * onBeforeMessage/onAfterMessage wrap (spec 11.6 rule 1) */
    kqvm_actor_message_t* msg = kqvm_actor_message_new(method_id, NULL, 0, KQVM_ACTOR_NO_SENDER, KQVM_ACTOR_MSG_CALL, 0, 0, 0);
    if (msg == NULL) {
        return 0;
    }
    msg->gone_mark = mark;
    msg->gone_actor = gone_actor;
    msg->gone_reason = reason;
    if (detail != NULL && detail[0] != '\0') {
        msg->gone_detail = strdup(detail);
        if (msg->gone_detail == NULL) {
            kqvm_actor_message_destroy(msg);
            return 0;
        }
    }
    pal_mutex_lock(actor->mailbox_mutex);
    kqvm_actor_mailbox_append_locked(actor, msg);
    pal_mutex_unlock(actor->mailbox_mutex);
    return 1;
}

int kqvm_actor_mailbox_post_front(kqvm_actor_t* actor, uint64_t method_id, int is_lifecycle) {
    kqvm_actor_message_t* msg = kqvm_actor_message_new(method_id, NULL, 0, KQVM_ACTOR_NO_SENDER, KQVM_ACTOR_MSG_CALL, 0, 0,
                                                     is_lifecycle);
    if (msg == NULL) {
        return 0;
    }
    pal_mutex_lock(actor->mailbox_mutex);
    msg->next = actor->mailbox_head;
    actor->mailbox_head = msg;
    if (actor->mailbox_tail == NULL) {
        actor->mailbox_tail = msg;
    }
    actor->mailbox_count++;
    pal_mutex_unlock(actor->mailbox_mutex);
    return 1;
}

kqvm_mailbox_offer_t kqvm_actor_mailbox_offer(kqvm_actor_t* actor, uint64_t method_id, const kqvm_val_t* args,
                                            uint32_t arg_count, uint64_t sender_id, kqvm_actor_msg_kind_t kind,
                                            uint64_t correlation_id, uint64_t admit_token,
                                            kqvm_actor_message_t** out_dropped, const kqvm_actor_signal_t* signal,
                                            struct kqvm_call_context* ctx, struct kqvm_cancel_token* token,
                                            uint64_t deadline_ns, uint64_t expire_ns, char* trace) {
    *out_dropped = NULL;
    kqvm_actor_message_t* msg = kqvm_actor_message_new(method_id, args, arg_count, sender_id, kind, correlation_id,
                                                     0, 0);
    if (msg == NULL) {
        kqvm_call_context_release(ctx);
        kqvm_cancel_token_release(token);
        free(trace);
        return KQVM_MAILBOX_OFFER_FAILED;
    }
    msg->ctx = ctx;
    msg->token = token;
    msg->trace = trace;
    msg->counted = 1;
    msg->deadline_ns = deadline_ns;
    msg->expire_ns = expire_ns;
    if (signal != NULL) {
        msg->is_signal = 1;
        msg->signal_type = signal->type;
        msg->signal_rank = signal->rank;
        msg->bound_epoch = signal->epoch;
    }
    /* the node's arrival policy, refused: not posted -- a call nobody waits for counted dropped */
    kqvm_actor_registry_t* reg = actor->cpu.actor_registry;
    if (reg != NULL && kqvm_actor_arrival_refused(reg, sender_id, actor->id)) {
        if (kind == KQVM_ACTOR_MSG_CALL) {
            pal_mutex_lock(actor->mailbox_mutex);
            actor->mailbox_dropped++;
            pal_mutex_unlock(actor->mailbox_mutex);
        }
        kqvm_actor_message_destroy(msg);
        return KQVM_MAILBOX_OFFER_ARRIVAL_REFUSED;
    }
    const kqvm_supervision_config_t* cfg = actor->supervision;
    uint32_t limit = cfg != NULL ? cfg->mailbox_limit : 0;
    kqvm_mailbox_full_t policy = cfg != NULL ? cfg->when_full : KQVM_MAILBOX_REJECT;
    kqvm_mailbox_offer_t outcome = KQVM_MAILBOX_OFFER_ADMITTED;
    pal_mutex_lock(actor->mailbox_mutex);
    /* a sender already waiting goes first: a later message does not overtake it */
    int full = limit != 0 && (actor->mailbox_counted >= limit || actor->overflow_head != NULL);
    if (actor->arrival_held) {
        /* held by the node's arrival policy: out of the mailbox, in order, until released */
        if (actor->held_tail != NULL) actor->held_tail->next = msg; else actor->held_head = msg;
        actor->held_tail = msg;
        actor->held_count++;
        outcome = KQVM_MAILBOX_OFFER_HELD;
    } else if (!full) {
        kqvm_actor_mailbox_append_locked(actor, msg);
    } else if (policy == KQVM_MAILBOX_DROP_OLDEST) {
        /* the oldest message of a method gives its place; the lifecycle ones stay */
        kqvm_actor_message_t* prev = NULL;
        kqvm_actor_message_t* m = actor->mailbox_head;
        while (m != NULL && (!m->counted || m->remote_link != 0)) {   /* nor a call from a link */
            prev = m;
            m = m->next;
        }
        if (m != NULL) {
            if (prev != NULL) prev->next = m->next; else actor->mailbox_head = m->next;
            if (actor->mailbox_tail == m) actor->mailbox_tail = prev;
            m->next = NULL;
            actor->mailbox_count--;
            actor->mailbox_counted--;
            actor->mailbox_dropped++;
            *out_dropped = m;
            kqvm_actor_mailbox_append_locked(actor, msg);
        } else {
            /* nothing gives its place (the waiting messages all came from a link): the new one is
             * dropped instead, never past the bound */
            actor->mailbox_dropped++;
            outcome = KQVM_MAILBOX_OFFER_REFUSED;
        }
    } else if (policy == KQVM_MAILBOX_WAIT && sender_id != actor->id && signal == NULL) {
        msg->admit_token = admit_token;
        if (actor->overflow_tail != NULL) actor->overflow_tail->next = msg; else actor->overflow_head = msg;
        actor->overflow_tail = msg;
        actor->overflow_count++;
        outcome = KQVM_MAILBOX_OFFER_QUEUED;
    } else {
        /* refused: "reject", an actor that would wait for room in its own mailbox, or a signal,
         * which never waits */
        if (kind == KQVM_ACTOR_MSG_CALL) {
            actor->mailbox_dropped++;
        }
        outcome = KQVM_MAILBOX_OFFER_REFUSED;
    }
    pal_mutex_unlock(actor->mailbox_mutex);
    if (outcome == KQVM_MAILBOX_OFFER_REFUSED) {
        kqvm_actor_message_destroy(msg);   /* the arguments in transit go with it */
    }
    return outcome;
}

/* Under mailbox_mutex: room was made -- the overflow's first messages enter the mailbox while
 * it has room; the tokens their senders wait on are written to `tokens` (at most `cap`). */
static size_t kqvm_actor_admit_overflow_locked(kqvm_actor_t* actor, uint64_t* tokens, size_t cap) {
    size_t n = 0;
    uint32_t limit = actor->supervision != NULL ? actor->supervision->mailbox_limit : 0;
    while (actor->overflow_head != NULL && n < cap && (limit == 0 || actor->mailbox_counted < limit)) {
        kqvm_actor_message_t* m = actor->overflow_head;
        actor->overflow_head = m->next;
        if (actor->overflow_head == NULL) actor->overflow_tail = NULL;
        actor->overflow_count--;
        m->next = NULL;
        if (m->admit_token != 0) tokens[n++] = m->admit_token;
        m->admit_token = 0;
        kqvm_actor_mailbox_append_locked(actor, m);
    }
    return n;
}

kqvm_actor_message_t* kqvm_actor_mailbox_pop(kqvm_actor_t* actor) {
    uint64_t tokens[8];
    size_t admitted = 0;
    pal_mutex_lock(actor->mailbox_mutex);
    kqvm_actor_message_t* msg = actor->mailbox_head;
    if (msg == NULL) {
        pal_mutex_unlock(actor->mailbox_mutex);
        return NULL;
    }
    actor->mailbox_head = msg->next;
    if (actor->mailbox_head == NULL) {
        actor->mailbox_tail = NULL;
    }
    actor->mailbox_count--;
    if (msg->counted) {
        actor->mailbox_counted--;
        admitted = kqvm_actor_admit_overflow_locked(actor, tokens, sizeof(tokens) / sizeof(tokens[0]));
    }
    if (msg->ctx != actor->cpu.call_ctx) {
        /* the context of the message it runs next: what it sends carries it; set under this lock,
         * which a cancellation from another thread takes to read it */
        kqvm_call_context_t* previous = actor->cpu.call_ctx;
        kqvm_call_context_retain(msg->ctx);
        actor->cpu.call_ctx = msg->ctx;
        kqvm_call_context_release(previous);
    }
    actor->cpu.call_deadline_ns = msg->deadline_ns;
    if (msg->token != actor->cpu.call_token) {
        kqvm_cancel_token_t* previous = actor->cpu.call_token;
        kqvm_cancel_token_retain(msg->token);
        actor->cpu.call_token = msg->token;
        kqvm_cancel_token_release(previous);
    }
    pal_mutex_unlock(actor->mailbox_mutex);
    msg->next = NULL;
    /* the senders whose messages entered go on, out of the lock: the resolution wakes them */
    for (size_t i = 0; i < admitted && actor->cpu.actor_registry != NULL; i++) {
        kqvm_actor_registry_resolve_reply(actor->cpu.actor_registry, tokens[i], kqvm_val_i64(KQVM_TYPE_BOOL, 1));
    }
    return msg;
}

void kqvm_actor_message_destroy(kqvm_actor_message_t* msg) {
    if (msg->args != NULL) {
        for (uint32_t i = 0; i < msg->arg_count; i++) {
            kqvm_value_transfer_drop(msg->args[i]); /* arguments in transit it still owns */
        }
        pal_free(msg->args);
    }
    pal_free(msg->image_fields);
    free(msg->chain);
    free(msg->caller);
    free(msg->trace);
    free(msg->gone_detail);
    kqvm_call_context_release(msg->ctx);
    kqvm_cancel_token_release(msg->token);
    pal_free(msg);
}

static int kqvm_actor_registry_grow_pending_replies(kqvm_actor_registry_t* reg) {
    size_t new_cap = (reg->pending_reply_capacity == 0) ? 8 : reg->pending_reply_capacity * 2;
    kqvm_actor_pending_reply_t* grown =
        (kqvm_actor_pending_reply_t*)pal_alloc(sizeof(kqvm_actor_pending_reply_t) * new_cap);
    if (grown == NULL) {
        return 0;
    }
    if (reg->pending_replies != NULL) {
        memcpy(grown, reg->pending_replies, sizeof(kqvm_actor_pending_reply_t) * reg->pending_reply_count);
        pal_free(reg->pending_replies);
    }
    reg->pending_replies = grown;
    reg->pending_reply_capacity = new_cap;
    return 1;
}

uint64_t kqvm_actor_registry_new_correlation_id(kqvm_actor_registry_t* reg) {
    pal_mutex_lock(reg->mutex);
    if (reg->pending_reply_count == reg->pending_reply_capacity &&
        !kqvm_actor_registry_grow_pending_replies(reg)) {
        pal_mutex_unlock(reg->mutex);
        return 0;
    }
    uint64_t id = reg->next_correlation_id++;
    kqvm_actor_pending_reply_t* entry = &reg->pending_replies[reg->pending_reply_count++];
    entry->correlation_id = id;
    entry->resolved = 0;
    entry->value = kqvm_val_none();
    entry->faulted = 0;
    entry->abandoned = 0;
    entry->cancelled = 0;
    entry->os_error_kind = 0;
    entry->os_error_code = 0;
    entry->waiter = NULL;
    entry->waiter_dest_reg = 0;
    entry->waiter_is_native = 0;
    entry->wait_cpu = NULL;
    entry->filling = 0;
    entry->target_actor_id = 0;
    entry->wait_actor_id = 0;
    entry->has_wait_actor = 0;
    entry->has_reply_to = 0;
    entry->reply_actor_id = 0;
    entry->reply_method_id = 0;
    entry->reply_timeout = 0;
    entry->is_stream = 0;
    pal_mutex_unlock(reg->mutex);
    return id;
}

/* Under reg->mutex: the pending entry of `correlation_id`, or NULL. */
static kqvm_actor_pending_reply_t* kqvm_actor_find_pending_locked(kqvm_actor_registry_t* reg, uint64_t correlation_id) {
    for (size_t i = 0; i < reg->pending_reply_count; i++) {
        if (reg->pending_replies[i].correlation_id == correlation_id) {
            return &reg->pending_replies[i];
        }
    }
    return NULL;
}

void kqvm_actor_registry_set_reply_target(kqvm_actor_registry_t* reg, uint64_t correlation_id, uint64_t target_id) {
    pal_mutex_lock(reg->mutex);
    kqvm_actor_pending_reply_t* entry = kqvm_actor_find_pending_locked(reg, correlation_id);
    if (entry != NULL) {
        entry->target_actor_id = target_id;
    }
    pal_mutex_unlock(reg->mutex);
}

/* Under reg->mutex: the cycle that waiting for `entry` from `waiter_id` would
 * close (its length, the ids in `path`), or 0. */
static size_t kqvm_actor_wait_cycle_locked(kqvm_actor_registry_t* reg, const kqvm_actor_pending_reply_t* entry,
                                          uint64_t waiter_id, uint64_t* path, size_t cap) {
    size_t len = 0;
    path[len++] = waiter_id;
    path[len++] = entry->target_actor_id;
    uint64_t cur = entry->target_actor_id;
    /* Each step reaches another actor: more steps than pending replies is a
     * cycle that does not pass through the waiter, closed by someone else. */
    for (size_t step = 0; step <= reg->pending_reply_count; step++) {
        if (cur == waiter_id) {
            return len;
        }
        uint64_t next = 0;
        for (size_t i = 0; i < reg->pending_reply_count; i++) {
            const kqvm_actor_pending_reply_t* e = &reg->pending_replies[i];
            if (e->has_wait_actor && e->wait_actor_id == cur && !e->resolved) {
                next = e->target_actor_id;
                break;
            }
        }
        if (next == 0 || len == cap) {
            break;
        }
        path[len++] = next;
        cur = next;
    }
    return 0;
}

/* Under reg->mutex: `correlation_id`'s entry when waiting for it is a wait on
 * another actor, or NULL. A reply already there is no wait: its callee may be
 * waiting for the waiter again, for another message, without any cycle. */
static kqvm_actor_pending_reply_t* kqvm_actor_waited_entry_locked(kqvm_actor_registry_t* reg, uint64_t correlation_id) {
    kqvm_actor_pending_reply_t* entry = kqvm_actor_find_pending_locked(reg, correlation_id);
    if (entry == NULL || entry->target_actor_id == 0 || entry->resolved) {
        return NULL;
    }
    return entry;
}

size_t kqvm_actor_registry_begin_wait(kqvm_actor_registry_t* reg, uint64_t correlation_id, uint64_t waiter_id,
                                     uint64_t* path, size_t cap) {
    if (cap < 3) {
        return 0;
    }
    pal_mutex_lock(reg->mutex);
    kqvm_actor_pending_reply_t* entry = kqvm_actor_waited_entry_locked(reg, correlation_id);
    size_t found = (entry != NULL) ? kqvm_actor_wait_cycle_locked(reg, entry, waiter_id, path, cap) : 0;
    if (entry != NULL && found == 0) {
        entry->wait_actor_id = waiter_id;
        entry->has_wait_actor = 1;
    }
    pal_mutex_unlock(reg->mutex);
    return found;
}

uint64_t kqvm_actor_registry_reply_target(kqvm_actor_registry_t* reg, uint64_t correlation_id) {
    pal_mutex_lock(reg->mutex);
    const kqvm_actor_pending_reply_t* entry = kqvm_actor_find_pending_locked(reg, correlation_id);
    uint64_t target = entry != NULL ? entry->target_actor_id : 0;
    pal_mutex_unlock(reg->mutex);
    return target;
}

size_t kqvm_actor_registry_waiters_of(kqvm_actor_registry_t* reg, uint64_t actor_id, uint64_t* out, size_t cap) {
    if (cap == 0) {
        return 0;
    }
    size_t len = 0;
    out[len++] = actor_id;
    pal_mutex_lock(reg->mutex);
    for (size_t at = 0; at < len && len < cap; at++) {
        for (size_t i = 0; i < reg->pending_reply_count && len < cap; i++) {
            const kqvm_actor_pending_reply_t* e = &reg->pending_replies[i];
            if (!e->has_wait_actor || e->resolved || e->target_actor_id != out[at]) {
                continue;
            }
            int known = 0;
            for (size_t k = 0; k < len && !known; k++) known = out[k] == e->wait_actor_id;
            if (!known) out[len++] = e->wait_actor_id;
        }
    }
    pal_mutex_unlock(reg->mutex);
    return len;
}

size_t kqvm_actor_registry_check_wait(kqvm_actor_registry_t* reg, uint64_t correlation_id, uint64_t waiter_id,
                                     uint64_t* path, size_t cap) {
    if (cap < 3) {
        return 0;
    }
    pal_mutex_lock(reg->mutex);
    const kqvm_actor_pending_reply_t* entry = kqvm_actor_waited_entry_locked(reg, correlation_id);
    size_t found = (entry != NULL) ? kqvm_actor_wait_cycle_locked(reg, entry, waiter_id, path, cap) : 0;
    pal_mutex_unlock(reg->mutex);
    return found;
}

void kqvm_actor_registry_discard_reply(kqvm_actor_registry_t* reg, uint64_t correlation_id) {
    pal_mutex_lock(reg->mutex);
    kqvm_actor_pending_reply_t* entry = kqvm_actor_find_pending_locked(reg, correlation_id);
    if (entry != NULL) {
        *entry = reg->pending_replies[reg->pending_reply_count - 1];
        reg->pending_reply_count--;
    }
    pal_mutex_unlock(reg->mutex);
}

/* Shared tail for kqvm_actor_registry_resolve_reply/_fail_reply (part
 * vm/dev 15.9): marks `correlation_id`'s entry resolved (`faulted` says
 * which), then either wakes a registered waiter directly (swap-removing
 * the entry itself -- it's fully handled, nothing left for a poller to
 * find) or leaves it sitting resolved for take_reply/wait_reply_blocking
 * to pick up later, when no waiter has
 * registered. `reply_cond` is always broadcast (cheap no-op if root
 * isn't blocked on anything right now) since resolving ANY correlation
 * could be the one root's wait_reply_blocking is sitting on.
 *
 * How the waiter's wait ended is posted to it AFTER releasing `reg->mutex`,
 * deliberately: kqvm_actor_end_wait (called last, only when a waiter
 * exists) itself acquires the scheduler's own mutex, and this function
 * must never hold two locks at once (no fixed order between reg->mutex
 * and a kqvm_scheduler_t's own mutex exists anywhere else in the
 * codebase). This thread writes nothing in the waiter's CPU: the worker
 * that takes the waiter for its resume does (kqvm_actor_t.wait_outcome).
 */
/* Snapshots+clears the registry's own broadcast-wake list, then wakes
 * each entry on whichever scheduler actually dispatches it -- called by
 * kqvm_actor_registry_complete_reply on EVERY resolution (for the _timeout
 * awaits): a WORKER-side timeout native's own non-consuming
 * peek can't register against ONE specific correlation the way the
 * ordinary register_waiter path does (it may be watching several, in
 * order, without consuming any of them), so instead it just asks to be
 * re-driven whenever ANYTHING resolves, and re-checks its own condition
 * from scratch each time. Must be called with reg->mutex NOT held
 * (kqvm_scheduler_wake acquires its own scheduler mutex, and reg->mutex/a
 * scheduler's mutex are never held at the same time by the same thread
 * anywhere in this file -- see kqvm_actor_registry_complete_reply's own
 * doc comment above). An allocation failure leaves the list untouched
 * (never drops a registered waiter silently) rather than clearing it
 * without actually waking anyone -- a later resolution, or the waiter's
 * own internal-wait deadline, gets another chance.
 */
static void kqvm_actor_registry_wake_peek_waiters(kqvm_actor_registry_t* reg) {
    pal_mutex_lock(reg->mutex);
    size_t count = reg->peek_waiter_count;
    if (count == 0) {
        pal_mutex_unlock(reg->mutex);
        return;
    }
    kqvm_peek_waiter_t* snapshot = (kqvm_peek_waiter_t*)pal_alloc(sizeof(kqvm_peek_waiter_t) * count);
    if (snapshot == NULL) {
        pal_mutex_unlock(reg->mutex);
        return;
    }
    memcpy(snapshot, reg->peek_waiters, sizeof(kqvm_peek_waiter_t) * count);
    reg->peek_waiter_count = 0;
    pal_mutex_unlock(reg->mutex);

    /* Each one from the wait it listed itself for, and from that wait only: its deadline may
     * have ended that wait since the snapshot, and the actor be running on, or waiting for
     * the reply of a call -- which this wake must not resume. */
    for (size_t i = 0; i < count; i++) {
        kqvm_actor_t* waiter = snapshot[i].actor;
        struct kqvm_scheduler* dispatch = (waiter->pool != NULL) ? waiter->pool : reg->scheduler;
        if (dispatch != NULL) {
            kqvm_scheduler_wake_wait(dispatch, waiter, snapshot[i].wake_id);
        }
    }
    pal_free(snapshot);
}

static void kqvm_actor_registry_complete_reply(kqvm_actor_registry_t* reg, uint64_t correlation_id,
                                               kqvm_val_t value, int faulted, int32_t os_error_kind,
                                               int32_t os_error_code) {
    pal_mutex_lock(reg->mutex);
    for (size_t i = 0; i < reg->pending_reply_count; i++) {
        if (reg->pending_replies[i].correlation_id != correlation_id) {
            continue;
        }
        if (reg->pending_replies[i].has_reply_to && reg->pending_replies[i].resolved) {
            /* a reply call answered already -- by its `within`: this later reply is dropped */
            break;
        }
        if (reg->pending_replies[i].is_stream) {
            /* a stream's method ended: the end goes to the stream, its reader takes it there */
            reg->pending_replies[i] = reg->pending_replies[reg->pending_reply_count - 1];
            reg->pending_reply_count--;
            pal_mutex_unlock(reg->mutex);
            kqvm_actor_stream_complete(reg, correlation_id, value, faulted);
            return;
        }
        kqvm_actor_t* waiter = reg->pending_replies[i].waiter;
        uint8_t dest_reg = reg->pending_replies[i].waiter_dest_reg;
        int is_native = reg->pending_replies[i].waiter_is_native;
        if (waiter != NULL) {
            reg->pending_replies[i] = reg->pending_replies[reg->pending_reply_count - 1];
            reg->pending_reply_count--;
            reg->reply_generation++;
            pal_mutex_unlock(reg->mutex);
            pal_cond_broadcast(reg->reply_cond);
            kqvm_actor_registry_wake_peek_waiters(reg);

            kqvm_wait_outcome_t outcome = {0};
            outcome.kind = faulted ? KQVM_WAIT_FAILED : is_native ? KQVM_WAIT_NATIVE_REPLY : KQVM_WAIT_REPLY;
            outcome.dest_reg = dest_reg;
            outcome.value = value;
            outcome.os_error_kind = os_error_kind;
            outcome.os_error_code = os_error_code;
            /* Wake `waiter` on whichever scheduler actually dispatches
             * it -- its own named pool if ACTOR_SPAWN_POOL routed it to
             * one (vm/dev 15.6), else the registry's default. Waking it
             * on the WRONG scheduler would enqueue it onto a run-queue
             * none of its own workers ever service.
             */
            kqvm_actor_end_wait((waiter->pool != NULL) ? waiter->pool : reg->scheduler, waiter, &outcome);
            return;
        }
        reg->pending_replies[i].resolved = 1;
        reg->pending_replies[i].value = value;
        reg->pending_replies[i].faulted = faulted;
        reg->pending_replies[i].os_error_kind = os_error_kind;
        reg->pending_replies[i].os_error_code = os_error_code;
        int routed = reg->pending_replies[i].has_reply_to;
        uint64_t reply_actor = reg->pending_replies[i].reply_actor_id;
        uint64_t reply_method = reg->pending_replies[i].reply_method_id;
        uint64_t unused_timeout = reg->pending_replies[i].reply_timeout;
        reg->pending_replies[i].reply_timeout = 0;
        reg->reply_generation++;
        pal_mutex_unlock(reg->mutex);
        pal_cond_broadcast(reg->reply_cond);
        kqvm_actor_registry_wake_peek_waiters(reg);
        if (routed) {
            /* a reply call: the reply stays here, resolved, and its method is told */
            if (unused_timeout != 0 && unused_timeout != value.as.u64) {
                kqvm_value_transfer_free((kqvm_value_transfer_t*)(uintptr_t)unused_timeout);
            }
            kqvm_actor_post_reply(reg, reply_actor, reply_method, correlation_id);
        }
        return;
    }
    pal_mutex_unlock(reg->mutex);
    /* No one waits for it any more (a `=>` that timed out): nothing else
     * will ever free it. */
    if (faulted) {
        kqvm_value_transfer_free((kqvm_value_transfer_t*)(uintptr_t)value.as.u64);
    } else {
        kqvm_value_transfer_drop(value);
    }
}

void kqvm_actor_registry_resolve_reply(kqvm_actor_registry_t* reg, uint64_t correlation_id, kqvm_val_t value) {
    kqvm_actor_registry_complete_reply(reg, correlation_id, value, 0, 0, 0);
}

void kqvm_actor_registry_resolve_native_reply(kqvm_actor_registry_t* reg, uint64_t correlation_id, kqvm_val_t value,
                                             int32_t os_error_kind, int32_t os_error_code) {
    kqvm_actor_registry_complete_reply(reg, correlation_id, value, 0, os_error_kind, os_error_code);
}

void kqvm_actor_registry_fail_reply(kqvm_actor_registry_t* reg, uint64_t correlation_id) {
    kqvm_actor_registry_complete_reply(reg, correlation_id, kqvm_val_none(), 1, 0, 0);
}

void kqvm_actor_registry_fail_reply_stopped(kqvm_actor_registry_t* reg, uint64_t correlation_id) {
    /* no exception in transit (a transfer pointer of 0, which every path frees as nothing): the
     * waiter raises ActorStoppedException itself (kqvm_actor_raise_callee_failure) */
    kqvm_actor_registry_complete_reply(reg, correlation_id, kqvm_val_address(KQVM_TYPE_ACTOR_REF, 0), 1, 0, 0);
}

int kqvm_actor_registry_set_reply_to(kqvm_actor_registry_t* reg, uint64_t correlation_id, uint64_t actor_id,
                                    uint64_t method_id, uint64_t timeout, uint64_t deadline_ns) {
    pal_mutex_lock(reg->mutex);
    kqvm_actor_pending_reply_t* entry = kqvm_actor_find_pending_locked(reg, correlation_id);
    if (entry == NULL) {
        pal_mutex_unlock(reg->mutex);
        return 0;
    }
    entry->has_reply_to = 1;
    entry->reply_actor_id = actor_id;
    entry->reply_method_id = method_id;
    int already = entry->resolved;
    if (!already) {
        entry->reply_timeout = timeout;
    }
    pal_mutex_unlock(reg->mutex);
    if (already) {
        /* the callee answered between the call and this routing */
        kqvm_value_transfer_free((kqvm_value_transfer_t*)(uintptr_t)timeout);
        kqvm_actor_post_reply(reg, actor_id, method_id, correlation_id);
    } else if (timeout != 0 && (reg->timers == NULL ||
                                  !kqvm_timer_manager_arm_reply_deadline(reg->timers, correlation_id, deadline_ns))) {
        /* no timer to bound it: the reply is waited for without a limit */
        pal_mutex_lock(reg->mutex);
        entry = kqvm_actor_find_pending_locked(reg, correlation_id);
        uint64_t kept = 0;
        if (entry != NULL) {
            kept = entry->reply_timeout;
            entry->reply_timeout = 0;
        }
        pal_mutex_unlock(reg->mutex);
        kqvm_value_transfer_free((kqvm_value_transfer_t*)(uintptr_t)kept);
    }
    return 1;
}

void kqvm_actor_registry_expire_reply(kqvm_actor_registry_t* reg, uint64_t correlation_id) {
    pal_mutex_lock(reg->mutex);
    kqvm_actor_pending_reply_t* entry = kqvm_actor_find_pending_locked(reg, correlation_id);
    if (entry == NULL || entry->resolved || entry->reply_timeout == 0) {
        pal_mutex_unlock(reg->mutex);   /* the reply came first */
        return;
    }
    uint64_t failure = entry->reply_timeout;
    entry->reply_timeout = 0;
    pal_mutex_unlock(reg->mutex);
    /* a reply that comes now finds the entry answered, and is dropped */
    kqvm_actor_registry_complete_reply(reg, correlation_id, kqvm_val_u64(KQVM_TYPE_UINT64, failure), 1, 0, 0);
}

void kqvm_actor_registry_fail_reply_with(kqvm_actor_registry_t* reg, uint64_t correlation_id, kqvm_val_t failure) {
    kqvm_actor_registry_complete_reply(reg, correlation_id, failure, 1, 0, 0);
}

static int kqvm_actor_registry_register_waiter_impl(kqvm_actor_registry_t* reg, uint64_t correlation_id,
                                                     kqvm_actor_t* waiter, uint8_t dest_reg, int is_native,
                                                     kqvm_val_t* out_value, int* out_faulted) {
    pal_mutex_lock(reg->mutex);
    for (size_t i = 0; i < reg->pending_reply_count; i++) {
        if (reg->pending_replies[i].correlation_id != correlation_id) {
            continue;
        }
        if (reg->pending_replies[i].resolved) {
            *out_value = reg->pending_replies[i].value;
            *out_faulted = reg->pending_replies[i].faulted;
            if (is_native) {
                waiter->cpu.os_error_kind = reg->pending_replies[i].os_error_kind;
                waiter->cpu.os_error_code = reg->pending_replies[i].os_error_code;
            }
            reg->pending_replies[i] = reg->pending_replies[reg->pending_reply_count - 1];
            reg->pending_reply_count--;
            pal_mutex_unlock(reg->mutex);
            return 1;
        }
        reg->pending_replies[i].waiter = waiter;
        reg->pending_replies[i].waiter_dest_reg = dest_reg;
        reg->pending_replies[i].waiter_is_native = is_native;
        pal_mutex_unlock(reg->mutex);
        return 0;
    }
    /* Correlation not found -- shouldn't happen, see this function's own
     * doc comment (actor.h). Nothing to register against; the caller
     * yields anyway and is never woken, the same "shouldn't happen"
     * tolerance kqvm_actor_registry_resolve_reply's own no-op-if-missing
     * case already has.
     */
    pal_mutex_unlock(reg->mutex);
    return 0;
}

int kqvm_actor_registry_register_waiter(kqvm_actor_registry_t* reg, uint64_t correlation_id,
                                        kqvm_actor_t* waiter, uint8_t dest_reg,
                                        kqvm_val_t* out_value, int* out_faulted) {
    return kqvm_actor_registry_register_waiter_impl(reg, correlation_id, waiter, dest_reg, 0, out_value, out_faulted);
}

int kqvm_actor_registry_register_native_waiter(kqvm_actor_registry_t* reg, uint64_t correlation_id,
                                               kqvm_actor_t* waiter, kqvm_val_t* out_value, int* out_faulted) {
    return kqvm_actor_registry_register_waiter_impl(reg, correlation_id, waiter, 0, 1, out_value, out_faulted);
}

void kqvm_actor_registry_abandon_reply(kqvm_actor_registry_t* reg, uint64_t correlation_id) {
    pal_mutex_lock(reg->mutex);
    for (size_t i = 0; i < reg->pending_reply_count; i++) {
        if (reg->pending_replies[i].correlation_id == correlation_id) {
            reg->pending_replies[i].abandoned = 1;
            break;
        }
    }
    pal_mutex_unlock(reg->mutex);
}

int kqvm_actor_registry_has_correlation(kqvm_actor_registry_t* reg, uint64_t correlation_id) {
    int found = 0;
    pal_mutex_lock(reg->mutex);
    for (size_t i = 0; i < reg->pending_reply_count; i++) {
        if (reg->pending_replies[i].correlation_id == correlation_id) {
            found = 1;
            break;
        }
    }
    pal_mutex_unlock(reg->mutex);
    return found;
}


/* A wait woke: the root collects, the registry's lock released, when a release cycle of the
 * frozen region waits for it. Under the lock; returns under it. */
static void kqvm_actor_wait_collect(kqvm_actor_registry_t* reg) {
    if (reg->wait_collect != NULL && reg->wait_collect_wanted(reg->wait_collect_arg)) {
        pal_mutex_unlock(reg->mutex);
        reg->wait_collect(reg->wait_collect_arg);
        pal_mutex_lock(reg->mutex);
    }
}

/* Waits for the replies to change, `reg->mutex` held, until `deadline_ns` (0: none): on the
 * condition; under the deterministic mode, by running the program one step (kqvm_det_wait), the
 * lock let go meanwhile -- no other thread would ever change them. */
static void kqvm_actor_reply_wait(kqvm_actor_registry_t* reg, uint64_t deadline_ns) {
    if (kqvm_det_on()) {
        uint64_t seen = reg->reply_generation;
        pal_mutex_unlock(reg->mutex);
        kqvm_det_wait_since(reg, deadline_ns, seen);
        pal_mutex_lock(reg->mutex);
    } else {
        /* a blocked thread runs no instruction: the profiler marks the wait (KQVM_PROFILE_WAIT_BEGIN) */
        uint64_t prof_began = KQVM_PROFILE_WAIT_BEGIN();
        if (deadline_ns == 0) {
            pal_cond_wait(reg->reply_cond, reg->mutex);
        } else {
            pal_cond_timedwait(reg->reply_cond, reg->mutex, deadline_ns);
        }
        KQVM_PROFILE_WAIT_END(prof_began);
    }
}

int kqvm_actor_registry_wait_reply_blocking(kqvm_actor_registry_t* reg, uint64_t correlation_id,
                                            kqvm_val_t* out_value, int* out_faulted) {
    pal_mutex_lock(reg->mutex);
    for (;;) {
        for (size_t i = 0; i < reg->pending_reply_count; i++) {
            if (reg->pending_replies[i].correlation_id != correlation_id) {
                continue;
            }
            if (reg->pending_replies[i].resolved) {
                *out_value = reg->pending_replies[i].value;
                *out_faulted = reg->pending_replies[i].faulted;
                reg->pending_replies[i] = reg->pending_replies[reg->pending_reply_count - 1];
                reg->pending_reply_count--;
                pal_mutex_unlock(reg->mutex);
                return 1;
            }
            break;
        }
        kqvm_actor_reply_wait(reg, 0);
        kqvm_actor_wait_collect(reg);
    }
}

int kqvm_actor_registry_wait_reply_until(kqvm_actor_registry_t* reg, uint64_t correlation_id, uint64_t deadline_ns,
                                         kqvm_val_t* out_value, int* out_faulted, int keep) {
    pal_mutex_lock(reg->mutex);
    for (;;) {
        size_t i = 0;
        while (i < reg->pending_reply_count && reg->pending_replies[i].correlation_id != correlation_id) {
            i++;
        }
        if (i == reg->pending_reply_count) {
            pal_mutex_unlock(reg->mutex);
            return 0;
        }
        if (reg->pending_replies[i].resolved) {
            *out_value = reg->pending_replies[i].value;
            *out_faulted = reg->pending_replies[i].faulted;
            reg->pending_replies[i] = reg->pending_replies[reg->pending_reply_count - 1];
            reg->pending_reply_count--;
            pal_mutex_unlock(reg->mutex);
            return 1;
        }
        if (reg->pending_replies[i].filling) {
            kqvm_actor_reply_wait(reg, 0);   /* its callee copies the reply into this heap: it follows at once */
            kqvm_actor_wait_collect(reg);
            continue;
        }
        if (kqvm_clock_monotonic_ns() >= deadline_ns) {
            /* A call: forgotten under the same lock its reply takes -- either the reply was
             * stored first (taken above) or it finds nothing. A future (`keep`): kept, no one
             * waiting on it now; its reply is stored for a later wait. */
            if (keep) {
                reg->pending_replies[i].has_wait_actor = 0;
            } else {
                reg->pending_replies[i] = reg->pending_replies[reg->pending_reply_count - 1];
                reg->pending_reply_count--;
            }
            pal_mutex_unlock(reg->mutex);
            return 0;
        }
        kqvm_actor_reply_wait(reg, deadline_ns);
        kqvm_actor_wait_collect(reg);
    }
}

void kqvm_actor_registry_note_wait_cpu(kqvm_actor_registry_t* reg, uint64_t correlation_id, struct kqvm_cpu* cpu) {
    pal_mutex_lock(reg->mutex);
    kqvm_actor_pending_reply_t* entry = kqvm_actor_find_pending_locked(reg, correlation_id);
    if (entry != NULL) entry->wait_cpu = cpu;
    pal_mutex_unlock(reg->mutex);
}

struct kqvm_cpu* kqvm_actor_registry_begin_fill(kqvm_actor_registry_t* reg, uint64_t correlation_id,
                                              kqvm_actor_t** out_waiter) {
    *out_waiter = NULL;
    struct kqvm_cpu* cpu = NULL;
    pal_mutex_lock(reg->mutex);
    kqvm_actor_pending_reply_t* entry = kqvm_actor_find_pending_locked(reg, correlation_id);
    if (entry != NULL && !entry->resolved && !entry->has_reply_to && !entry->is_stream && !entry->cancelled &&
        !entry->abandoned && !entry->filling) {
        if (entry->waiter != NULL) {
            if (!entry->waiter_is_native) {
                *out_waiter = entry->waiter;
                cpu = &entry->waiter->cpu;
            }
        } else if (entry->wait_cpu != NULL) {
            entry->filling = 1;
            cpu = entry->wait_cpu;
        }
    }
    pal_mutex_unlock(reg->mutex);
    return cpu;
}

int kqvm_actor_registry_peek_reply_ready(kqvm_actor_registry_t* reg, uint64_t correlation_id, int* out_faulted) {
    pal_mutex_lock(reg->mutex);
    for (size_t i = 0; i < reg->pending_reply_count; i++) {
        if (reg->pending_replies[i].correlation_id != correlation_id) {
            continue;
        }
        if (reg->pending_replies[i].resolved) {
            *out_faulted = reg->pending_replies[i].faulted;
            pal_mutex_unlock(reg->mutex);
            return 1;
        }
        break;
    }
    pal_mutex_unlock(reg->mutex);
    return 0;
}

int kqvm_actor_registry_peek_reply_blocking(kqvm_actor_registry_t* reg, uint64_t correlation_id, uint64_t deadline_ns) {
    for (;;) {
        int faulted;
        if (kqvm_actor_registry_peek_reply_ready(reg, correlation_id, &faulted)) {
            return 1;
        }
        pal_mutex_lock(reg->mutex);
        if (kqvm_clock_monotonic_ns() >= deadline_ns) {
            pal_mutex_unlock(reg->mutex);
            return 0;
        }
        kqvm_actor_reply_wait(reg, deadline_ns);
        kqvm_actor_wait_collect(reg);
        pal_mutex_unlock(reg->mutex);
    }
}

int kqvm_actor_registry_take_reply_any(kqvm_actor_registry_t* reg, uint64_t correlation_id, kqvm_val_t* out_value,
                                       int* out_faulted) {
    pal_mutex_lock(reg->mutex);
    for (size_t i = 0; i < reg->pending_reply_count; i++) {
        if (reg->pending_replies[i].correlation_id != correlation_id) {
            continue;
        }
        if (!reg->pending_replies[i].resolved) {
            pal_mutex_unlock(reg->mutex);
            return 0;
        }
        *out_value = reg->pending_replies[i].value;
        *out_faulted = reg->pending_replies[i].faulted;
        reg->pending_replies[i] = reg->pending_replies[reg->pending_reply_count - 1];
        reg->pending_reply_count--;
        pal_mutex_unlock(reg->mutex);
        return 1;
    }
    pal_mutex_unlock(reg->mutex);
    return 0;
}

static int kqvm_actor_registry_grow_peek_waiters(kqvm_actor_registry_t* reg) {
    size_t new_cap = (reg->peek_waiter_capacity == 0) ? 8 : reg->peek_waiter_capacity * 2;
    kqvm_peek_waiter_t* grown = (kqvm_peek_waiter_t*)pal_alloc(sizeof(kqvm_peek_waiter_t) * new_cap);
    if (grown == NULL) {
        return 0;
    }
    if (reg->peek_waiters != NULL) {
        memcpy(grown, reg->peek_waiters, sizeof(kqvm_peek_waiter_t) * reg->peek_waiter_count);
        pal_free(reg->peek_waiters);
    }
    reg->peek_waiters = grown;
    reg->peek_waiter_capacity = new_cap;
    return 1;
}

void kqvm_actor_registry_add_peek_waiter(kqvm_actor_registry_t* reg, kqvm_actor_t* waiter, uint64_t wake_id) {
    pal_mutex_lock(reg->mutex);
    if (reg->peek_waiter_count < reg->peek_waiter_capacity || kqvm_actor_registry_grow_peek_waiters(reg)) {
        reg->peek_waiters[reg->peek_waiter_count].actor = waiter;
        reg->peek_waiters[reg->peek_waiter_count].wake_id = wake_id;
        reg->peek_waiter_count++;
    }
    pal_mutex_unlock(reg->mutex);
}

void kqvm_actor_registry_remove_peek_waiter(kqvm_actor_registry_t* reg, const kqvm_actor_t* waiter) {
    pal_mutex_lock(reg->mutex);
    size_t kept = 0;
    for (size_t i = 0; i < reg->peek_waiter_count; i++) {
        if (reg->peek_waiters[i].actor != waiter) {
            reg->peek_waiters[kept++] = reg->peek_waiters[i];
        }
    }
    reg->peek_waiter_count = kept;
    pal_mutex_unlock(reg->mutex);
}

int kqvm_actor_registry_timeout_waiter(kqvm_actor_registry_t* reg, uint64_t correlation_id,
                                       kqvm_actor_t* expected_waiter, int keep) {
    pal_mutex_lock(reg->mutex);
    for (size_t i = 0; i < reg->pending_reply_count; i++) {
        if (reg->pending_replies[i].correlation_id != correlation_id) {
            continue;
        }
        if (reg->pending_replies[i].resolved || reg->pending_replies[i].waiter != expected_waiter) {
            pal_mutex_unlock(reg->mutex);
            return 0;
        }
        if (keep < 0) {
            /* asked of the waiter, which set its wait's opcode before it registered under this lock */
            keep = expected_waiter != NULL && (expected_waiter->cpu.pending_wait_opcode == KQVM_OP_FWAITW ||
                                               expected_waiter->cpu.pending_wait_opcode == KQVM_OP_SNEXTW);
        }
        if (keep) {
            /* a future waited for with a time limit: still valid, its reply stored for a later wait */
            reg->pending_replies[i].waiter = NULL;
            reg->pending_replies[i].has_wait_actor = 0;
        } else {
            reg->pending_replies[i] = reg->pending_replies[reg->pending_reply_count - 1];
            reg->pending_reply_count--;
        }
        pal_mutex_unlock(reg->mutex);
        return 1;
    }
    pal_mutex_unlock(reg->mutex);
    return 0;
}

static int kqvm_actor_registry_grow_registered_names(kqvm_actor_registry_t* reg) {
    size_t new_cap = (reg->registered_name_capacity == 0) ? 8 : reg->registered_name_capacity * 2;
    kqvm_actor_registered_name_t* grown =
        (kqvm_actor_registered_name_t*)pal_alloc(sizeof(kqvm_actor_registered_name_t) * new_cap);
    if (grown == NULL) {
        return 0;
    }
    if (reg->registered_names != NULL) {
        memcpy(grown, reg->registered_names, sizeof(kqvm_actor_registered_name_t) * reg->registered_name_count);
        pal_free(reg->registered_names);
    }
    reg->registered_names = grown;
    reg->registered_name_capacity = new_cap;
    return 1;
}

/* `exclusive` selects which of the two registration semantics this VM needs.
 *
 * `lang.actor.register()` must REFUSE a name already taken -- registration
 * fails on a conflict with any actor, the caller included, and actor.kq
 * turns that into an ActorException the conformance program asserts
 * (modules/lang.actor/basics). Overwriting would let a second actor
 * silently steal a name its first owner still answers to, so this path
 * never replaces an entry: the name stays with whoever registered it
 * first.
 *
 * The `.actor` TOML `[actor].name` path genuinely does want last-spawn-wins,
 * for SINGLETON-style classes, so it keeps overwriting.
 */
static int kqvm_actor_registry_register_name_ex(kqvm_actor_registry_t* reg, const char* name,
                                                size_t name_len, uint64_t actor_id, int exclusive) {
    if (name_len == 0) {
        return 0;
    }
    pal_mutex_lock(reg->mutex);
    for (size_t i = 0; i < reg->registered_name_count; i++) {
        if (reg->registered_names[i].name_len == name_len &&
            memcmp(reg->registered_names[i].name, name, name_len) == 0) {
            if (exclusive) {
                pal_mutex_unlock(reg->mutex);
                return 0;
            }
            reg->registered_names[i].actor_id = actor_id;
            pal_mutex_unlock(reg->mutex);
            return 1;
        }
    }
    if (reg->registered_name_count == reg->registered_name_capacity && !kqvm_actor_registry_grow_registered_names(reg)) {
        pal_mutex_unlock(reg->mutex);
        return 0;
    }
    char* copy = (char*)pal_alloc(name_len);
    if (copy == NULL) {
        pal_mutex_unlock(reg->mutex);
        return 0;
    }
    memcpy(copy, name, name_len);
    reg->registered_names[reg->registered_name_count].name = copy;
    reg->registered_names[reg->registered_name_count].name_len = name_len;
    reg->registered_names[reg->registered_name_count].actor_id = actor_id;
    reg->registered_name_count++;
    pal_mutex_unlock(reg->mutex);
    return 1;
}

int kqvm_actor_registry_register_name(kqvm_actor_registry_t* reg, const char* name, size_t name_len,
                                      uint64_t actor_id) {
    return kqvm_actor_registry_register_name_ex(reg, name, name_len, actor_id, 0);
}

int kqvm_actor_registry_register_name_exclusive(kqvm_actor_registry_t* reg, const char* name,
                                                size_t name_len, uint64_t actor_id) {
    return kqvm_actor_registry_register_name_ex(reg, name, name_len, actor_id, 1);
}

int kqvm_actor_registry_unregister_name(kqvm_actor_registry_t* reg, const char* name, size_t name_len) {
    pal_mutex_lock(reg->mutex);
    for (size_t i = 0; i < reg->registered_name_count; i++) {
        if (reg->registered_names[i].name_len == name_len &&
            memcmp(reg->registered_names[i].name, name, name_len) == 0) {
            pal_free(reg->registered_names[i].name);
            reg->registered_names[i] = reg->registered_names[reg->registered_name_count - 1];
            reg->registered_name_count--;
            pal_mutex_unlock(reg->mutex);
            return 1;
        }
    }
    pal_mutex_unlock(reg->mutex);
    return 0;
}

int kqvm_actor_registry_lookup_name(const kqvm_actor_registry_t* reg, const char* name, size_t name_len,
                                    uint64_t* out_actor_id) {
    pal_mutex_lock(reg->mutex);
    for (size_t i = 0; i < reg->registered_name_count; i++) {
        if (reg->registered_names[i].name_len == name_len &&
            memcmp(reg->registered_names[i].name, name, name_len) == 0) {
            *out_actor_id = reg->registered_names[i].actor_id;
            pal_mutex_unlock(reg->mutex);
            return 1;
        }
    }
    pal_mutex_unlock(reg->mutex);
    return 0;
}

size_t kqvm_actor_registry_registered_name_of(const kqvm_actor_registry_t* reg, uint64_t actor_id, char* out_buf,
                                              size_t out_buf_cap) {
    pal_mutex_lock(reg->mutex);
    for (size_t i = 0; i < reg->registered_name_count; i++) {
        if (reg->registered_names[i].actor_id == actor_id) {
            size_t len = reg->registered_names[i].name_len;
            size_t copy_len = (len < out_buf_cap) ? len : out_buf_cap;
            if (copy_len > 0) {
                memcpy(out_buf, reg->registered_names[i].name, copy_len);
            }
            pal_mutex_unlock(reg->mutex);
            return len;
        }
    }
    pal_mutex_unlock(reg->mutex);
    return 0;
}

size_t kqvm_actor_registry_registered_count(const kqvm_actor_registry_t* reg) {
    pal_mutex_lock(reg->mutex);
    size_t count = reg->registered_name_count;
    pal_mutex_unlock(reg->mutex);
    return count;
}

void kqvm_actor_registry_record_fatal(kqvm_actor_registry_t* reg, uint64_t actor_id, const char* reason,
                                      size_t reason_len) {
    pal_mutex_lock(reg->mutex);
    if (!reg->fatal_error) {
        reg->fatal_error = 1;
        reg->fatal_actor_id = actor_id;
        size_t cap = sizeof(reg->fatal_reason) - 1;
        size_t copy_len = (reason_len < cap) ? reason_len : cap;
        if (copy_len > 0) {
            memcpy(reg->fatal_reason, reason, copy_len);
        }
        reg->fatal_reason[copy_len] = '\0';
        reg->fatal_reason_len = copy_len;
    }
    pal_mutex_unlock(reg->mutex);
}

int kqvm_actor_registry_reply_unclaimed(kqvm_actor_registry_t* reg, uint64_t correlation_id) {
    pal_mutex_lock(reg->mutex);
    const kqvm_actor_pending_reply_t* entry = kqvm_actor_find_pending_locked(reg, correlation_id);
    int unclaimed = entry != NULL && (entry->has_reply_to || (entry->waiter == NULL && !entry->has_wait_actor));
    pal_mutex_unlock(reg->mutex);
    return unclaimed;
}

size_t kqvm_actor_registry_count_sent(kqvm_actor_registry_t* reg, uint64_t sender_id) {
    pal_mutex_lock(reg->mutex);
    size_t count = reg->count;
    kqvm_actor_t** listed = (kqvm_actor_t**)pal_alloc(sizeof(kqvm_actor_t*) * (count > 0 ? count : 1));
    if (listed != NULL && count > 0) {
        memcpy(listed, reg->actors, sizeof(kqvm_actor_t*) * count);
    }
    pal_mutex_unlock(reg->mutex);
    if (listed == NULL) {
        return 0;
    }
    size_t sent = 0;
    for (size_t i = 0; i < count; i++) {
        kqvm_actor_t* a = listed[i];
        if (a == NULL) {
            continue;
        }
        pal_mutex_lock(a->mailbox_mutex);
        for (const kqvm_actor_message_t* m = a->mailbox_head; m != NULL; m = m->next) {
            sent += m->sender_id == sender_id && !m->is_lifecycle;
        }
        for (const kqvm_actor_message_t* m = a->overflow_head; m != NULL; m = m->next) {
            sent += m->sender_id == sender_id;
        }
        pal_mutex_unlock(a->mailbox_mutex);
    }
    pal_free(listed);
    return sent;
}

uint64_t kqvm_actor_registry_cancel_reply(kqvm_actor_registry_t* reg, uint64_t correlation_id) {
    pal_mutex_lock(reg->mutex);
    kqvm_actor_pending_reply_t* entry = kqvm_actor_find_pending_locked(reg, correlation_id);
    uint64_t target = 0;
    if (entry != NULL && !entry->resolved) {
        entry->cancelled = 1;
        target = entry->target_actor_id;
    }
    pal_mutex_unlock(reg->mutex);
    return target;
}

int kqvm_actor_registry_reply_cancelled(kqvm_actor_registry_t* reg, uint64_t correlation_id) {
    pal_mutex_lock(reg->mutex);
    const kqvm_actor_pending_reply_t* entry = kqvm_actor_find_pending_locked(reg, correlation_id);
    int cancelled = entry != NULL && entry->cancelled;
    pal_mutex_unlock(reg->mutex);
    return cancelled;
}

/* ---- The node's arrival policy ----------------------------------------------------------------- */

static uint32_t kqvm_u32_load_relaxed(const uint32_t* p) {
#if defined(_MSC_VER)
    return *(volatile const uint32_t*)p;
#else
    return __atomic_load_n(p, __ATOMIC_RELAXED);
#endif
}

static void kqvm_u32_store_relaxed(uint32_t* p, uint32_t v) {
#if defined(_MSC_VER)
    *(volatile uint32_t*)p = v;
#else
    __atomic_store_n(p, v, __ATOMIC_RELAXED);
#endif
}

int kqvm_actor_arrival_hold(kqvm_actor_t* actor) {
    if (actor == NULL) {
        return 0;
    }
    pal_mutex_lock(actor->mailbox_mutex);
    actor->arrival_held = 1;
    pal_mutex_unlock(actor->mailbox_mutex);
    return 1;
}

size_t kqvm_actor_arrival_release(kqvm_actor_t* actor) {
    if (actor == NULL) {
        return 0;
    }
    pal_mutex_lock(actor->mailbox_mutex);
    actor->arrival_held = 0;
    size_t n = actor->held_count;
    while (actor->held_head != NULL) {
        kqvm_actor_message_t* msg = actor->held_head;
        actor->held_head = msg->next;
        msg->next = NULL;
        kqvm_actor_mailbox_append_locked(actor, msg);   /* counted in the bound, never refused */
    }
    actor->held_tail = NULL;
    actor->held_count = 0;
    pal_mutex_unlock(actor->mailbox_mutex);
    return n;
}

int kqvm_actor_arrival_refuse(kqvm_actor_registry_t* reg, uint64_t sender, uint64_t target, uint64_t until_ms) {
    int ok = 1;
    pal_mutex_lock(reg->arrival_mutex);
    size_t i = 0;
    while (i < reg->refusal_count && !(reg->refusals[i].sender == sender && reg->refusals[i].target == target)) {
        i++;
    }
    if (i == reg->refusal_count) {
        if (reg->refusal_count == reg->refusal_capacity) {
            size_t cap = reg->refusal_capacity == 0 ? 4 : reg->refusal_capacity * 2;
            kqvm_arrival_refusal_t* grown = (kqvm_arrival_refusal_t*)pal_alloc(sizeof(kqvm_arrival_refusal_t) * cap);
            if (grown == NULL) {
                ok = 0;
            } else {
                if (reg->refusal_count > 0) {
                    memcpy(grown, reg->refusals, sizeof(kqvm_arrival_refusal_t) * reg->refusal_count);
                }
                pal_free(reg->refusals);
                reg->refusals = grown;
                reg->refusal_capacity = cap;
            }
        }
        if (ok) {
            reg->refusals[reg->refusal_count].sender = sender;
            reg->refusals[reg->refusal_count].target = target;
            reg->refusal_count++;
        }
    }
    if (ok) {
        reg->refusals[i].until_ms = until_ms;
        kqvm_u32_store_relaxed(&reg->refusal_rules, (uint32_t)reg->refusal_count);
    }
    pal_mutex_unlock(reg->arrival_mutex);
    return ok;
}

/* Under arrival_mutex: the refusal at `i` removed (the last one takes its place). */
static void kqvm_actor_arrival_remove_locked(kqvm_actor_registry_t* reg, size_t i) {
    reg->refusals[i] = reg->refusals[reg->refusal_count - 1];
    reg->refusal_count--;
    kqvm_u32_store_relaxed(&reg->refusal_rules, (uint32_t)reg->refusal_count);
}

int kqvm_actor_arrival_allow(kqvm_actor_registry_t* reg, uint64_t sender, uint64_t target) {
    int found = 0;
    pal_mutex_lock(reg->arrival_mutex);
    for (size_t i = 0; i < reg->refusal_count; i++) {
        if (reg->refusals[i].sender == sender && reg->refusals[i].target == target) {
            kqvm_actor_arrival_remove_locked(reg, i);
            found = 1;
            break;
        }
    }
    pal_mutex_unlock(reg->arrival_mutex);
    return found;
}

int kqvm_actor_arrival_refused(kqvm_actor_registry_t* reg, uint64_t sender, uint64_t target) {
    if (kqvm_u32_load_relaxed(&reg->refusal_rules) == 0) {
        return 0;
    }
    uint64_t now_ms = kqvm_clock_wall_ns() / 1000000u;
    int refused = 0;
    pal_mutex_lock(reg->arrival_mutex);
    for (size_t i = 0; i < reg->refusal_count;) {
        const kqvm_arrival_refusal_t* r = &reg->refusals[i];
        if (r->until_ms != 0 && r->until_ms <= now_ms) {
            kqvm_actor_arrival_remove_locked(reg, i);   /* expired: gone */
            continue;
        }
        if ((r->sender == 0 || r->sender == sender) && (r->target == 0 || r->target == target)) {
            refused = 1;
            break;
        }
        i++;
    }
    pal_mutex_unlock(reg->arrival_mutex);
    return refused;
}

/* ---- Streams (`stream<T>`) ------------------------------------------------------------------- */

/* A value in transit, or a failure's exception in transit, let go. */
static void kqvm_actor_stream_drop(kqvm_val_t v, int failure) {
    if (failure) {
        kqvm_value_transfer_free((kqvm_value_transfer_t*)(uintptr_t)v.as.u64);
    } else {
        kqvm_value_transfer_drop(v);
    }
}

/* A held call let go, never sent: its values, its context and its token. */
static void kqvm_actor_held_call_free(kqvm_actor_held_call_t* call) {
    for (uint32_t i = 0; i < call->n; i++) {
        kqvm_value_transfer_drop(call->vals[i]);
    }
    pal_free(call->vals);
    kqvm_call_context_release(call->ctx);
    kqvm_cancel_token_release(call->token);
    call->vals = NULL;
    call->n = 0;
    call->ctx = NULL;
    call->token = NULL;
    call->target_id = 0;
}

static void kqvm_actor_stream_free(kqvm_actor_stream_t* st) {
    if (st->held.target_id != 0) {
        kqvm_actor_held_call_free(&st->held);
    }
    for (size_t i = 0; i < st->count; i++) {
        kqvm_actor_stream_drop(st->values[(st->head + i) % st->cap], 0);
    }
    if (st->done == 2) {
        kqvm_actor_stream_drop(st->failure, 1);
    }
    pal_free(st->values);
    pal_free(st);
}

/* Under stream_mutex: the stream of `correlation`, or NULL. */
static kqvm_actor_stream_t* kqvm_actor_stream_find_locked(kqvm_actor_registry_t* reg, uint64_t correlation) {
    for (kqvm_actor_stream_t* st = reg->streams; st != NULL; st = st->next) {
        if (st->correlation == correlation) {
            return st;
        }
    }
    return NULL;
}

/* Under stream_mutex: `st` out of the list and freed. */
static void kqvm_actor_stream_remove_locked(kqvm_actor_registry_t* reg, kqvm_actor_stream_t* st) {
    kqvm_actor_stream_t** link = &reg->streams;
    while (*link != NULL && *link != st) {
        link = &(*link)->next;
    }
    if (*link == st) {
        *link = st->next;
    }
    kqvm_actor_stream_free(st);
}

/* The pending call `correlation` marked as a stream's, under the registry's mutex, so that the
 * end of its method and the stream's first use never miss each other: 1 marked; 2 its method
 * ended already, its reply taken out into *out_value and *out_faulted; 0 no such call. */
static int kqvm_actor_registry_mark_stream(kqvm_actor_registry_t* reg, uint64_t correlation, kqvm_val_t* out_value,
                                          int* out_faulted) {
    pal_mutex_lock(reg->mutex);
    kqvm_actor_pending_reply_t* entry = kqvm_actor_find_pending_locked(reg, correlation);
    if (entry == NULL || entry->has_reply_to) {
        pal_mutex_unlock(reg->mutex);
        return 0;
    }
    if (entry->resolved) {
        *out_value = entry->value;
        *out_faulted = entry->faulted;
        *entry = reg->pending_replies[reg->pending_reply_count - 1];
        reg->pending_reply_count--;
        pal_mutex_unlock(reg->mutex);
        return 2;
    }
    entry->is_stream = 1;
    pal_mutex_unlock(reg->mutex);
    return 1;
}

/* Under stream_mutex: the stream of `correlation`, made at its first use by either side; NULL
 * when `correlation` is no pending call (or an allocation failed). */
static kqvm_actor_stream_t* kqvm_actor_stream_get_locked(kqvm_actor_registry_t* reg, uint64_t correlation) {
    kqvm_actor_stream_t* st = kqvm_actor_stream_find_locked(reg, correlation);
    if (st != NULL) {
        return st;
    }
    kqvm_val_t ended = kqvm_val_none();
    int faulted = 0;
    int marked = kqvm_actor_registry_mark_stream(reg, correlation, &ended, &faulted);
    if (marked == 0) {
        return NULL;
    }
    st = (kqvm_actor_stream_t*)pal_alloc(sizeof(kqvm_actor_stream_t));
    if (st == NULL) {
        if (marked == 2) kqvm_actor_stream_drop(ended, faulted);
        return NULL;
    }
    st->correlation = correlation;
    st->values = NULL;
    st->head = 0;
    st->count = 0;
    st->cap = 0;
    st->credits = KQVM_STREAM_CREDITS_DEFAULT;
    st->drop_oldest = 0;
    st->reader_wait = 0;
    st->reader_wait_filled = 0;
    st->producer_wait = 0;
    st->done = 0;
    st->failure = kqvm_val_none();
    st->cancelled = 0;
    st->held.target_id = 0;
    st->held.method = 0;
    st->held.vals = NULL;
    st->held.n = 0;
    st->held.ctx = NULL;
    st->held.token = NULL;
    if (marked == 2) {
        /* its method ended before either side came: nothing given, the end (or its failure) */
        st->done = faulted ? 2 : 1;
        if (faulted) st->failure = ended; else kqvm_actor_stream_drop(ended, 0);
    }
    st->next = reg->streams;
    reg->streams = st;
    return st;
}

static int kqvm_actor_stream_push_locked(kqvm_actor_stream_t* st, kqvm_val_t v) {
    if (st->count == st->cap) {
        size_t cap = st->cap == 0 ? 16 : st->cap * 2;
        kqvm_val_t* grown = (kqvm_val_t*)pal_alloc(cap * sizeof(kqvm_val_t));
        if (grown == NULL) {
            return 0;
        }
        for (size_t i = 0; i < st->count; i++) {
            grown[i] = st->values[(st->head + i) % st->cap];
        }
        pal_free(st->values);
        st->values = grown;
        st->cap = cap;
        st->head = 0;
    }
    st->values[(st->head + st->count) % st->cap] = v;
    st->count++;
    return 1;
}

static kqvm_val_t kqvm_actor_stream_pop_locked(kqvm_actor_stream_t* st) {
    kqvm_val_t v = st->values[st->head];
    st->head = (st->head + 1) % st->cap;
    st->count--;
    return v;
}

int kqvm_actor_stream_next(kqvm_actor_registry_t* reg, uint64_t correlation, uint64_t* out_wait) {
    *out_wait = 0;
    pal_mutex_lock(reg->stream_mutex);
    kqvm_actor_stream_t* st = kqvm_actor_stream_get_locked(reg, correlation);
    if (st == NULL) {
        pal_mutex_unlock(reg->stream_mutex);
        return -1;
    }
    if (st->reader_wait != 0) {
        /* a wait that ended by its time limit stays valid: what came to it since is the next */
        if (kqvm_actor_registry_has_correlation(reg, st->reader_wait)) {
            *out_wait = st->reader_wait;
            pal_mutex_unlock(reg->stream_mutex);
            return 1;
        }
        st->reader_wait = 0;
        st->reader_wait_filled = 0;
    }
    if (st->count > 0) {
        uint64_t wait = kqvm_actor_registry_new_correlation_id(reg);
        if (wait == 0) {
            pal_mutex_unlock(reg->stream_mutex);
            return -1;
        }
        kqvm_val_t v = kqvm_actor_stream_pop_locked(st);
        uint64_t room = 0;
        if (st->producer_wait != 0 && st->count < st->credits) {
            room = st->producer_wait;
            st->producer_wait = 0;
        }
        pal_mutex_unlock(reg->stream_mutex);
        kqvm_actor_registry_complete_reply(reg, wait, v, 0, 0, 0);
        if (room != 0) {
            kqvm_actor_registry_complete_reply(reg, room, kqvm_val_none(), 0, 0, 0);
        }
        *out_wait = wait;
        return 1;
    }
    if (st->done != 0) {
        uint64_t wait = 0;
        kqvm_val_t failure = st->failure;
        if (st->done == 2) {
            wait = kqvm_actor_registry_new_correlation_id(reg);
            st->done = 1;                       /* the failure goes to the reader: not freed with the stream */
        }
        kqvm_actor_stream_remove_locked(reg, st);
        pal_mutex_unlock(reg->stream_mutex);
        if (wait == 0) {
            return 0;
        }
        kqvm_actor_registry_complete_reply(reg, wait, failure, 1, 0, 0);
        *out_wait = wait;
        return 1;
    }
    uint64_t wait = kqvm_actor_registry_new_correlation_id(reg);
    if (wait == 0) {
        pal_mutex_unlock(reg->stream_mutex);
        return -1;
    }
    st->reader_wait = wait;
    st->reader_wait_filled = 0;
    pal_mutex_unlock(reg->stream_mutex);
    *out_wait = wait;
    return 1;
}

int kqvm_actor_stream_yield(kqvm_actor_registry_t* reg, uint64_t correlation, kqvm_val_t value, uint32_t credits,
                           int drop_oldest, int may_wait, uint64_t* out_wait) {
    *out_wait = 0;
    if (correlation == 0) {
        kqvm_actor_stream_drop(value, 0);       /* a call nobody reads: the value goes nowhere */
        return 0;
    }
    pal_mutex_lock(reg->stream_mutex);
    kqvm_actor_stream_t* st = kqvm_actor_stream_get_locked(reg, correlation);
    if (st == NULL) {
        pal_mutex_unlock(reg->stream_mutex);
        kqvm_actor_stream_drop(value, 0);
        return 0;
    }
    if (st->cancelled) {
        pal_mutex_unlock(reg->stream_mutex);
        kqvm_actor_stream_drop(value, 0);
        return -1;
    }
    st->credits = credits != 0 ? credits : KQVM_STREAM_CREDITS_DEFAULT;
    st->drop_oldest = drop_oldest;
    if (st->reader_wait != 0 && !st->reader_wait_filled) {
        uint64_t wait = st->reader_wait;
        st->reader_wait_filled = 1;
        pal_mutex_unlock(reg->stream_mutex);
        kqvm_actor_registry_complete_reply(reg, wait, value, 0, 0, 0);
        return 0;
    }
    if (st->drop_oldest && st->count >= st->credits) {
        kqvm_actor_stream_drop(kqvm_actor_stream_pop_locked(st), 0);
    }
    if (!kqvm_actor_stream_push_locked(st, value)) {
        pal_mutex_unlock(reg->stream_mutex);
        kqvm_actor_stream_drop(value, 0);
        return 0;
    }
    if (!st->drop_oldest && may_wait && st->count >= st->credits) {
        uint64_t wait = kqvm_actor_registry_new_correlation_id(reg);
        if (wait != 0) {
            st->producer_wait = wait;
            *out_wait = wait;
            pal_mutex_unlock(reg->stream_mutex);
            return 1;
        }
    }
    pal_mutex_unlock(reg->stream_mutex);
    return 0;
}

int kqvm_actor_stream_hold_call(kqvm_actor_registry_t* reg, uint64_t correlation, kqvm_actor_held_call_t* call) {
    pal_mutex_lock(reg->stream_mutex);
    kqvm_actor_stream_t* st = kqvm_actor_stream_get_locked(reg, correlation);
    if (st == NULL) {
        pal_mutex_unlock(reg->stream_mutex);
        return 0;
    }
    st->held = *call;
    pal_mutex_unlock(reg->stream_mutex);
    return 1;
}

int kqvm_actor_stream_take_call(kqvm_actor_registry_t* reg, uint64_t correlation, kqvm_actor_held_call_t* out) {
    pal_mutex_lock(reg->stream_mutex);
    kqvm_actor_stream_t* st = kqvm_actor_stream_find_locked(reg, correlation);
    int taken = st != NULL && st->held.target_id != 0;
    if (taken) {
        *out = st->held;
        st->held.target_id = 0;
        st->held.vals = NULL;
        st->held.n = 0;
        st->held.ctx = NULL;
        st->held.token = NULL;
    }
    pal_mutex_unlock(reg->stream_mutex);
    return taken;
}

void kqvm_actor_stream_forget(kqvm_actor_registry_t* reg, uint64_t correlation) {
    pal_mutex_lock(reg->stream_mutex);
    kqvm_actor_stream_t* st = kqvm_actor_stream_find_locked(reg, correlation);
    if (st != NULL) {
        kqvm_actor_stream_remove_locked(reg, st);
    }
    pal_mutex_unlock(reg->stream_mutex);
    kqvm_actor_registry_discard_reply(reg, correlation);
}

void kqvm_actor_stream_cancel(kqvm_actor_registry_t* reg, uint64_t correlation) {
    pal_mutex_lock(reg->stream_mutex);
    kqvm_actor_stream_t* st = kqvm_actor_stream_find_locked(reg, correlation);
    if (st == NULL) {
        pal_mutex_unlock(reg->stream_mutex);
        return;
    }
    if (st->held.target_id != 0) {
        /* never read: its call was never sent, nothing ran -- the stream and its entry go */
        kqvm_actor_stream_remove_locked(reg, st);
        pal_mutex_unlock(reg->stream_mutex);
        kqvm_actor_registry_discard_reply(reg, correlation);
        return;
    }
    uint64_t room = st->producer_wait;
    uint64_t reader = st->reader_wait_filled ? 0 : st->reader_wait;
    st->producer_wait = 0;
    st->reader_wait = 0;
    if (st->done != 0) {
        kqvm_actor_stream_remove_locked(reg, st);     /* its method ended: nothing more comes */
    } else {
        st->cancelled = 1;
        while (st->count > 0) {
            kqvm_actor_stream_drop(kqvm_actor_stream_pop_locked(st), 0);
        }
    }
    pal_mutex_unlock(reg->stream_mutex);
    if (reader != 0) {
        kqvm_actor_registry_discard_reply(reg, reader);
    }
    if (room != 0) {
        kqvm_actor_registry_complete_reply(reg, room, kqvm_val_none(), 0, 0, 0);
    }
}

/* The method of the stream `correlation` ended (`faulted`: failed, `value` its exception in
 * transit): the end goes to a reader waiting for it, else stays for its next SNEXT. */
static void kqvm_actor_stream_complete(kqvm_actor_registry_t* reg, uint64_t correlation, kqvm_val_t value, int faulted) {
    pal_mutex_lock(reg->stream_mutex);
    kqvm_actor_stream_t* st = kqvm_actor_stream_find_locked(reg, correlation);
    if (st == NULL || st->cancelled) {
        if (st != NULL) kqvm_actor_stream_remove_locked(reg, st);
        pal_mutex_unlock(reg->stream_mutex);
        kqvm_actor_stream_drop(value, faulted);
        return;
    }
    if (!faulted) {
        kqvm_actor_stream_drop(value, 0);              /* the method's own return: no value of the stream */
        value = kqvm_val_none();
    }
    if (st->reader_wait != 0 && !st->reader_wait_filled) {
        /* the reader waits with nothing left: the end, or the failure, goes to it at once */
        uint64_t wait = st->reader_wait;
        kqvm_actor_stream_remove_locked(reg, st);
        pal_mutex_unlock(reg->stream_mutex);
        kqvm_actor_registry_complete_reply(reg, wait, value, faulted, 0, 0);
        return;
    }
    st->done = faulted ? 2 : 1;
    st->failure = faulted ? value : kqvm_val_none();
    pal_mutex_unlock(reg->stream_mutex);
}

/* ---- Proxies: references to actors of other processes ---------------------------------------- */

/* Under proxy_mutex: the proxy `id`, or NULL. */
static kqvm_actor_proxy_t* kqvm_actor_proxy_find_locked(kqvm_actor_registry_t* reg, uint64_t id) {
    for (kqvm_actor_proxy_t* p = reg->proxies; p != NULL; p = p->next) {
        if (p->id == id) {
            return p;
        }
    }
    return NULL;
}

static void kqvm_actor_proxy_free(kqvm_actor_proxy_t* p) {
    free(p->url);
    free(p->lost_detail);
    free(p->contract);
    free(p->unreachable_class);
    free(p);
}

uint64_t kqvm_actor_proxy_open(kqvm_actor_registry_t* reg, const char* url, uint64_t epoch, const char* contract) {
    if (reg == NULL || reg->proxy_mutex == NULL || url == NULL || url[0] == '\0') {
        return 0;
    }
    pal_mutex_lock(reg->proxy_mutex);
    for (kqvm_actor_proxy_t* p = reg->proxies; p != NULL; p = p->next) {
        if (p->epoch == epoch && strcmp(p->url, url) == 0) {
            if (p->contract[0] == '\0' && contract != NULL && contract[0] != '\0') {
                /* opened by a message's sender, which names no contract: the first one given */
                char* c = strdup(contract);
                if (c != NULL) {
                    free(p->contract);
                    p->contract = c;
                }
            }
            uint64_t id = p->id;
            pal_mutex_unlock(reg->proxy_mutex);
            return id;
        }
    }
    kqvm_actor_proxy_t* p = (kqvm_actor_proxy_t*)calloc(1, sizeof(kqvm_actor_proxy_t));
    char* u = strdup(url);
    char* c = strdup(contract != NULL ? contract : "");
    if (p == NULL || u == NULL || c == NULL || reg->next_proxy >= KQVM_ACTOR_REMOTE_BIT - 1) {
        pal_mutex_unlock(reg->proxy_mutex);
        free(p);
        free(u);
        free(c);
        return 0;
    }
    p->id = KQVM_ACTOR_REMOTE_BIT | ++reg->next_proxy;
    p->url = u;
    p->epoch = epoch;
    p->contract = c;
    p->link = 0;
    p->dropped = 0;
    p->next = reg->proxies;
    reg->proxies = p;
    uint64_t id = p->id;
    pal_mutex_unlock(reg->proxy_mutex);
    return id;
}

int kqvm_actor_proxy_set_link(kqvm_actor_registry_t* reg, uint64_t id, uint64_t link) {
    if (reg == NULL || reg->proxy_mutex == NULL) {
        return 0;
    }
    pal_mutex_lock(reg->proxy_mutex);
    kqvm_actor_proxy_t* p = kqvm_actor_proxy_find_locked(reg, id);
    if (p != NULL) {
        p->link = link;
    }
    pal_mutex_unlock(reg->proxy_mutex);
    return p != NULL;
}

int kqvm_actor_proxy_set_unreachable_class(kqvm_actor_registry_t* reg, uint64_t id, const char* name) {
    if (reg == NULL || reg->proxy_mutex == NULL || name == NULL || name[0] == '\0') {
        return 0;
    }
    pal_mutex_lock(reg->proxy_mutex);
    kqvm_actor_proxy_t* p = kqvm_actor_proxy_find_locked(reg, id);
    int ok = p != NULL;
    if (ok && p->unreachable_class == NULL) {
        /* the first class given stays, whichever actor gives the next: the same outcome in any order */
        p->unreachable_class = strdup(name);
        ok = p->unreachable_class != NULL;
    }
    pal_mutex_unlock(reg->proxy_mutex);
    return ok;
}

int kqvm_actor_proxy_unreachable_class(kqvm_actor_registry_t* reg, uint64_t id, char* name, size_t cap) {
    if (reg == NULL || reg->proxy_mutex == NULL || (id & KQVM_ACTOR_REMOTE_BIT) == 0 || name == NULL || cap == 0) {
        return 0;
    }
    pal_mutex_lock(reg->proxy_mutex);
    kqvm_actor_proxy_t* p = kqvm_actor_proxy_find_locked(reg, id);
    int has = p != NULL && p->unreachable_class != NULL;
    if (has) {
        snprintf(name, cap, "%s", p->unreachable_class);
    }
    pal_mutex_unlock(reg->proxy_mutex);
    return has;
}

int kqvm_actor_proxy_set_holder(kqvm_actor_registry_t* reg, uint64_t id, uint64_t holder, uint64_t stopped) {
    if (reg == NULL || reg->proxy_mutex == NULL || holder == 0) {
        return 0;
    }
    pal_mutex_lock(reg->proxy_mutex);
    kqvm_actor_proxy_t* p = kqvm_actor_proxy_find_locked(reg, id);
    if (p != NULL && (p->holder == 0 || p->holder == stopped)) {
        p->holder = holder;
    }
    pal_mutex_unlock(reg->proxy_mutex);
    return p != NULL;
}

uint64_t kqvm_actor_proxy_holder(kqvm_actor_registry_t* reg, uint64_t id) {
    if (reg == NULL || reg->proxy_mutex == NULL || (id & KQVM_ACTOR_REMOTE_BIT) == 0) {
        return 0;
    }
    pal_mutex_lock(reg->proxy_mutex);
    kqvm_actor_proxy_t* p = kqvm_actor_proxy_find_locked(reg, id);
    uint64_t holder = p != NULL ? p->holder : 0;
    pal_mutex_unlock(reg->proxy_mutex);
    return holder;
}

int kqvm_actor_proxy_repoint(kqvm_actor_registry_t* reg, uint64_t id, uint64_t link, uint64_t epoch) {
    if (reg == NULL || reg->proxy_mutex == NULL) {
        return 0;
    }
    pal_mutex_lock(reg->proxy_mutex);
    kqvm_actor_proxy_t* p = kqvm_actor_proxy_find_locked(reg, id);
    if (p != NULL) {
        p->link = link;
        p->epoch = epoch;
    }
    pal_mutex_unlock(reg->proxy_mutex);
    return p != NULL;
}

int kqvm_actor_proxy_place(kqvm_actor_registry_t* reg, uint64_t id, uint64_t* link, uint64_t* epoch) {
    if (reg == NULL || reg->proxy_mutex == NULL) {
        return 0;
    }
    pal_mutex_lock(reg->proxy_mutex);
    kqvm_actor_proxy_t* p = kqvm_actor_proxy_find_locked(reg, id);
    if (p != NULL) {
        *link = p->link;
        *epoch = p->epoch;
    }
    pal_mutex_unlock(reg->proxy_mutex);
    return p != NULL;
}

int kqvm_actor_proxy_lost_detail(kqvm_actor_registry_t* reg, uint64_t id, char* detail, size_t cap) {
    if (reg == NULL || reg->proxy_mutex == NULL || (id & KQVM_ACTOR_REMOTE_BIT) == 0) {
        return 0;
    }
    pal_mutex_lock(reg->proxy_mutex);
    kqvm_actor_proxy_t* p = kqvm_actor_proxy_find_locked(reg, id);
    int lost = p != NULL && p->lost_detail != NULL;
    if (lost && detail != NULL && cap > 0) {
        snprintf(detail, cap, "%s", p->lost_detail);
    }
    pal_mutex_unlock(reg->proxy_mutex);
    return lost;
}

int kqvm_actor_proxy_route(kqvm_actor_registry_t* reg, uint64_t id, uint64_t* link, char* url, char* contract, size_t cap,
                          uint64_t* epoch) {
    if (reg == NULL || reg->proxy_mutex == NULL || (id & KQVM_ACTOR_REMOTE_BIT) == 0) {
        return 0;
    }
    pal_mutex_lock(reg->proxy_mutex);
    kqvm_actor_proxy_t* p = kqvm_actor_proxy_find_locked(reg, id);
    if (p != NULL) {
        *link = p->link;
        *epoch = p->epoch;
        snprintf(url, cap, "%s", p->url);
        snprintf(contract, cap, "%s", p->contract);
    }
    pal_mutex_unlock(reg->proxy_mutex);
    return p != NULL;
}

int kqvm_actor_proxy_describe(kqvm_actor_registry_t* reg, uint64_t id, char* url, size_t cap, uint64_t* epoch) {
    if (reg == NULL || reg->proxy_mutex == NULL || (id & KQVM_ACTOR_REMOTE_BIT) == 0) {
        return 0;
    }
    pal_mutex_lock(reg->proxy_mutex);
    kqvm_actor_proxy_t* p = kqvm_actor_proxy_find_locked(reg, id);
    if (p != NULL) {
        if (url != NULL && cap > 0) {
            snprintf(url, cap, "%s", p->url);
        }
        if (epoch != NULL) {
            *epoch = p->epoch;
        }
    }
    pal_mutex_unlock(reg->proxy_mutex);
    return p != NULL;
}

uint64_t kqvm_actor_proxy_count_dropped(kqvm_actor_registry_t* reg, uint64_t id) {
    uint64_t n = 0;
    if (reg == NULL || reg->proxy_mutex == NULL) {
        return 0;
    }
    pal_mutex_lock(reg->proxy_mutex);
    kqvm_actor_proxy_t* p = kqvm_actor_proxy_find_locked(reg, id);
    if (p != NULL) {
        n = ++p->dropped;
    }
    pal_mutex_unlock(reg->proxy_mutex);
    return n;
}

void kqvm_actor_proxy_close(kqvm_actor_registry_t* reg, uint64_t id) {
    if (reg == NULL || reg->proxy_mutex == NULL) {
        return;
    }
    pal_mutex_lock(reg->proxy_mutex);
    kqvm_actor_proxy_t** link = &reg->proxies;
    while (*link != NULL && (*link)->id != id) {
        link = &(*link)->next;
    }
    kqvm_actor_proxy_t* p = *link;
    if (p != NULL) {
        *link = p->next;
    }
    pal_mutex_unlock(reg->proxy_mutex);
    if (p != NULL) {
        kqvm_actor_proxy_free(p);
    }
}
