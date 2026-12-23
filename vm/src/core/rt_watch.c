/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* rt_watch.c -- watching an actor (lang.actor.watch, unwatch; spec 11.12).
 *
 * A watcher learns once, surely, that an actor it watches is gone: stopped, or failed and not
 * restarted. The state:
 * - the watched actor's list of watchers (mark, watcher, the function of its class's `gone`),
 *   detached and told when the actor is gone;
 * - the watcher's set of marks not told yet: `Watcher.gone` runs only when its mark is still
 *   there, and takes it -- `unwatch` taking the mark first is what makes "nothing after
 *   unwatch" exact;
 * - the registry's table mark -> (watcher, watched), by which `unwatch` finds both; a watch of an
 *   actor of another node (a proxy) lives there alone, with the watcher's `gone`, until the
 *   actor's node is declared lost (kqvm_actor_node_lost).
 * Locks: the registry's, then one actor's mailbox_mutex at a time, never two actors' together:
 * two watches crossed from two threads cannot deadlock. */
#include <string.h>

#include "kqvm/actor.h"
#include "kqvm/actor_glue.h"
#include "kqvm/cpu.h"
#include "kqvm/link.h"
#include "kqvm/native.h"
#include "kqvm/pal.h"
#include "kqvm/rtti.h"
#include "kqvm/vm.h"

#include "runtime_internal.h"

/* ---- the registry's table ------------------------------------------------------------------ */

/* Under reg->mutex: a new mark, in the table. 0 when the table cannot grow. */
static uint64_t watch_table_add_locked(kqvm_actor_registry_t* reg, uint64_t watcher_id, uint64_t target_id) {
    if (reg->watch_mark_count == reg->watch_mark_capacity) {
        size_t cap = reg->watch_mark_capacity == 0 ? 16 : reg->watch_mark_capacity * 2;
        kqvm_watch_mark_t* grown = (kqvm_watch_mark_t*)pal_alloc(sizeof(kqvm_watch_mark_t) * cap);
        if (grown == NULL) {
            return 0;
        }
        if (reg->watch_mark_count > 0) {
            memcpy(grown, reg->watch_marks, sizeof(kqvm_watch_mark_t) * reg->watch_mark_count);
        }
        pal_free(reg->watch_marks);
        reg->watch_marks = grown;
        reg->watch_mark_capacity = cap;
    }
    uint64_t mark = reg->next_watch_mark++;
    kqvm_watch_mark_t* e = &reg->watch_marks[reg->watch_mark_count++];
    e->mark = mark;
    e->watcher_id = watcher_id;
    e->target_id = target_id;
    e->gone_target = 0;
    return mark;
}

/* `mark` out of the table; 1 with its watcher and watched actor when it was there. */
static int watch_table_take(kqvm_actor_registry_t* reg, uint64_t mark, uint64_t* watcher_id, uint64_t* target_id) {
    int found = 0;
    pal_mutex_lock(reg->mutex);
    for (size_t i = 0; i < reg->watch_mark_count; i++) {
        if (reg->watch_marks[i].mark == mark) {
            if (watcher_id != NULL) *watcher_id = reg->watch_marks[i].watcher_id;
            if (target_id != NULL) *target_id = reg->watch_marks[i].target_id;
            reg->watch_marks[i] = reg->watch_marks[--reg->watch_mark_count];
            found = 1;
            break;
        }
    }
    pal_mutex_unlock(reg->mutex);
    return found;
}

/* The marks a watcher gone holds: out of the table (its entries at the actors it watched are
 * dropped when those go, a `gone` to an actor stopped being lost as any message). */
static void watch_table_forget_watcher(kqvm_actor_registry_t* reg, uint64_t watcher_id) {
    pal_mutex_lock(reg->mutex);
    for (size_t i = 0; i < reg->watch_mark_count;) {
        if (reg->watch_marks[i].watcher_id == watcher_id) {
            reg->watch_marks[i] = reg->watch_marks[--reg->watch_mark_count];
        } else {
            i++;
        }
    }
    pal_mutex_unlock(reg->mutex);
}

/* ---- an actor's set of marks, under its mailbox_mutex -------------------------------------- */

static int marks_add_locked(kqvm_actor_t* actor, uint64_t mark) {
    if (actor->watch_mark_count == actor->watch_mark_capacity) {
        uint32_t cap = actor->watch_mark_capacity == 0 ? 4 : actor->watch_mark_capacity * 2;
        uint64_t* grown = (uint64_t*)pal_alloc(sizeof(uint64_t) * cap);
        if (grown == NULL) {
            return 0;
        }
        if (actor->watch_mark_count > 0) {
            memcpy(grown, actor->watch_marks, sizeof(uint64_t) * actor->watch_mark_count);
        }
        pal_free(actor->watch_marks);
        actor->watch_marks = grown;
        actor->watch_mark_capacity = cap;
    }
    actor->watch_marks[actor->watch_mark_count++] = mark;
    return 1;
}

static int marks_take_locked(kqvm_actor_t* actor, uint64_t mark) {
    for (uint32_t i = 0; i < actor->watch_mark_count; i++) {
        if (actor->watch_marks[i] == mark) {
            actor->watch_marks[i] = actor->watch_marks[--actor->watch_mark_count];
            return 1;
        }
    }
    return 0;
}

/* ---- telling a watcher ------------------------------------------------------------------------ */

/* `Watcher.gone` posted to `watcher_id`, with its `detail` (NULL: empty), and scheduled; nothing for
 * an actor unknown. */
static void post_gone(kqvm_actor_registry_t* reg, uint64_t watcher_id, uint64_t gone_target, uint64_t mark,
                      uint64_t gone_actor, uint8_t reason, const char* detail) {
    kqvm_actor_t* watcher = kqvm_actor_lookup(reg, watcher_id);
    if (watcher == NULL) {
        return;
    }
    kqvm_scheduler_t* sched = kqvm_actor_dispatch_scheduler(reg, watcher);
    if (sched == NULL) {
        (void)kqvm_actor_mailbox_post_gone(watcher, gone_target, mark, gone_actor, reason, detail);
        return;
    }
    pal_mutex_lock(sched->mutex);
    if (kqvm_actor_mailbox_post_gone(watcher, gone_target, mark, gone_actor, reason, detail)) {
        sched->pending++;
        kqvm_scheduler_enqueue_locked(sched, watcher);
    }
    pal_mutex_unlock(sched->mutex);
}

void kqvm_actor_gone(kqvm_actor_registry_t* reg, kqvm_actor_t* actor, uint8_t reason) {
    if (reg == NULL || actor == NULL) {
        return;
    }
    pal_mutex_lock(actor->mailbox_mutex);
    if (actor->gone_reason != 0) {
        pal_mutex_unlock(actor->mailbox_mutex);
        return;
    }
    actor->gone_reason = reason;
    kqvm_watch_entry_t* list = actor->watchers;   /* a stop without a watcher: this test, no more */
    actor->watchers = NULL;
    int watched_any = actor->watch_mark_count > 0;
    actor->watch_mark_count = 0;                 /* a watcher gone is told nothing more */
    pal_mutex_unlock(actor->mailbox_mutex);
    if (watched_any) {
        watch_table_forget_watcher(reg, actor->id);
    }
    kqvm_actor_signals_forget(reg, actor->id, 1);   /* its subscriptions, and those to its reference */
    /* in the order of the watches; each `gone` after every message this actor sent its watcher,
     * already in that watcher's mailbox */
    kqvm_watch_entry_t* reversed = NULL;
    while (list != NULL) {
        kqvm_watch_entry_t* next = list->next;
        list->next = reversed;
        reversed = list;
        list = next;
    }
    while (reversed != NULL) {
        kqvm_watch_entry_t* next = reversed->next;
        post_gone(reg, reversed->watcher_id, reversed->gone_target, reversed->mark, actor->id, reason, NULL);
        pal_free(reversed);
        reversed = next;
    }
}

int kqvm_actor_gone_message_runs(kqvm_actor_registry_t* reg, kqvm_actor_t* actor, const kqvm_actor_message_t* msg) {
    if (msg->gone_mark == 0) {
        return 1;
    }
    pal_mutex_lock(actor->mailbox_mutex);
    int held = marks_take_locked(actor, msg->gone_mark);
    pal_mutex_unlock(actor->mailbox_mutex);
    if (held) {
        (void)watch_table_take(reg, msg->gone_mark, NULL, NULL);
    }
    return held;
}

/* ---- the natives ------------------------------------------------------------------------------- */

static int watch_refused(kqvm_cpu_t* cpu, const char* why) {
    return kqvm_cpu_throw_exception_with_message(cpu, KQVM_OP_CALLN, "koloq_actor_exception", why, strlen(why));
}

/* watch(watcher: Watcher, target: Actor) -> int64. */
int kqvm_native_actor_watch(kqvm_cpu_t* cpu) {
    size_t d0, d1;
    kqvm_val_t watcher_v = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_val_t target_v = kqvm_native_read_stack(cpu, d0, &d1);
    size_t delta = d0 + d1;
    kqvm_actor_registry_t* reg = cpu->actor_registry;
    uint64_t watcher_id = watcher_v.as.u64;
    uint64_t target_id = target_v.as.u64;
    if (watcher_id == KQVM_ACTOR_NIL) {
        return watch_refused(cpu, "watch: the watcher is nil");
    }
    if (target_id == KQVM_ACTOR_NIL) {
        return watch_refused(cpu, "watch: the actor to watch is nil");
    }
    kqvm_actor_t* watcher = reg != NULL ? kqvm_actor_lookup(reg, watcher_id) : NULL;
    if (watcher == NULL) {
        return watch_refused(cpu, "watch: the watcher is not an actor of this program");
    }
    pal_mutex_lock(reg->mutex);
    uint64_t mark = watch_table_add_locked(reg, watcher_id, target_id);
    pal_mutex_unlock(reg->mutex);
    if (mark == 0) {
        cpu->heap_exhausted = 1;
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    /* the watcher's `gone`, read as a timer reads its `onTimer`: under its lock, its heap held */
    uint64_t gone_target = 0;
    int found = 0;
    int listening = 0;
    pal_mutex_lock(watcher->mailbox_mutex);
    if (!watcher->heap_released && watcher->gone_reason == 0) {
        found = kqvm_actor_hook_target(watcher, kqvm_actor_hook_vtable(watcher), "gone", &gone_target);
        listening = found && marks_add_locked(watcher, mark);
    }
    pal_mutex_unlock(watcher->mailbox_mutex);
    if (!listening) {
        /* a watcher already stopped: the mark is given, nothing will be told */
        (void)watch_table_take(reg, mark, NULL, NULL);
        kqvm_native_write_stack(cpu, delta, kqvm_val_i64(KQVM_TYPE_INT64, (int64_t)mark));
        return 1;
    }
    if (target_id == KQVM_ACTOR_ROOT_ID) {
        /* `main` is gone with the program, when no message runs any more */
        kqvm_native_write_stack(cpu, delta, kqvm_val_i64(KQVM_TYPE_INT64, (int64_t)mark));
        return 1;
    }
    if ((target_id & KQVM_ACTOR_REMOTE_BIT) != 0 && kqvm_actor_proxy_describe(reg, target_id, NULL, 0, NULL)) {
        /* an actor of another node: the watch is held here, in the table, until its node is
         * declared lost; a link cut alone tells nothing (Actor Mesh 2.10 r. 10) */
        int kept = 0;
        pal_mutex_lock(reg->mutex);
        for (size_t i = 0; i < reg->watch_mark_count; i++) {
            if (reg->watch_marks[i].mark == mark) {
                reg->watch_marks[i].gone_target = gone_target;
                kept = 1;
                break;
            }
        }
        pal_mutex_unlock(reg->mutex);
        if (kept) {
            /* its node declared lost already: told at once (2.10 r. 15). Read after the mark is
             * kept, so that a declaration between the two finds it; if both tell, the watcher's
             * `gone` runs once, for the mark it still holds. */
            char detail[KQVM_LINK_REASON_MAX + KQVM_LINK_NODE_MAX + 32];
            if (kqvm_actor_proxy_lost_detail(reg, target_id, detail, sizeof detail)) {
                post_gone(reg, watcher_id, gone_target, mark, target_id, KQVM_GONE_LOST, detail);
            }
            kqvm_native_write_stack(cpu, delta, kqvm_val_i64(KQVM_TYPE_INT64, (int64_t)mark));
            return 1;
        }
    }
    kqvm_actor_t* target = kqvm_actor_lookup(reg, target_id);
    uint8_t told_now = KQVM_GONE_STOPPED;          /* an id no actor has: as an actor stopped */
    if (target != NULL) {
        kqvm_watch_entry_t* entry = (kqvm_watch_entry_t*)pal_alloc(sizeof(kqvm_watch_entry_t));
        pal_mutex_lock(target->mailbox_mutex);
        if (target->gone_reason != 0) {
            told_now = target->gone_reason;
        } else if (entry != NULL) {
            entry->mark = mark;
            entry->watcher_id = watcher_id;
            entry->gone_target = gone_target;
            entry->next = target->watchers;
            target->watchers = entry;
            entry = NULL;
            told_now = 0;
        }
        pal_mutex_unlock(target->mailbox_mutex);
        if (entry != NULL && told_now == 0) {
            told_now = KQVM_GONE_STOPPED;
        }
        pal_free(entry);
    }
    if (told_now != 0) {
        post_gone(reg, watcher_id, gone_target, mark, target_id, told_now, NULL);
    }
    kqvm_native_write_stack(cpu, delta, kqvm_val_i64(KQVM_TYPE_INT64, (int64_t)mark));
    return 1;
}

/* unwatch(mark: int64) -> bool: false for a mark unknown, already told, or already taken. */
int kqvm_native_actor_unwatch(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t mark_v = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_actor_registry_t* reg = cpu->actor_registry;
    uint64_t mark = mark_v.as.u64;
    uint64_t watcher_id = 0, target_id = 0;
    int taken = 0;
    if (reg != NULL && mark != 0 && watch_table_take(reg, mark, &watcher_id, &target_id)) {
        kqvm_actor_t* watcher = kqvm_actor_lookup(reg, watcher_id);
        if (watcher != NULL) {
            pal_mutex_lock(watcher->mailbox_mutex);
            taken = marks_take_locked(watcher, mark);
            pal_mutex_unlock(watcher->mailbox_mutex);
        }
        kqvm_actor_t* target = kqvm_actor_lookup(reg, target_id);
        if (target != NULL) {
            kqvm_watch_entry_t* gone = NULL;
            pal_mutex_lock(target->mailbox_mutex);
            for (kqvm_watch_entry_t** at = &target->watchers; *at != NULL; at = &(*at)->next) {
                if ((*at)->mark == mark) {
                    gone = *at;
                    *at = gone->next;
                    break;
                }
            }
            pal_mutex_unlock(target->mailbox_mutex);
            pal_free(gone);
        }
    }
    kqvm_native_write_stack(cpu, d0, kqvm_val_bool(taken));
    return 1;
}

/* ---- a node declared lost ---------------------------------------------------------------------- */

/* A watch of a proxy whose node is lost, taken from the table to be told. */
typedef struct {
    uint64_t watcher_id, gone_target, mark, target_id;
} kqvm_lost_watch_t;

size_t kqvm_actor_node_lost(kqvm_actor_registry_t* reg, const char* node, const char* detail) {
    if (reg == NULL || reg->proxy_mutex == NULL || node == NULL || node[0] == '\0') {
        return 0;
    }
    /* the proxies of that node, marked: a watch made after is told at once */
    size_t marked = 0, cap = 0;
    uint64_t* ids = NULL;
    pal_mutex_lock(reg->proxy_mutex);
    for (kqvm_actor_proxy_t* p = reg->proxies; p != NULL; p = p->next) {
        char peer[KQVM_LINK_NODE_MAX + 1];
        if (p->lost_detail != NULL || p->link == 0 || !kqvm_link_peer(p->link, peer, sizeof peer) ||
            strcmp(peer, node) != 0) {
            continue;
        }
        if (marked == cap) {
            size_t grown_cap = cap == 0 ? 8 : cap * 2;
            uint64_t* grown = (uint64_t*)pal_alloc(sizeof(uint64_t) * grown_cap);
            if (grown == NULL) {
                break;
            }
            if (marked > 0) {
                memcpy(grown, ids, sizeof(uint64_t) * marked);
            }
            pal_free(ids);
            ids = grown;
            cap = grown_cap;
        }
        p->lost_detail = strdup(detail != NULL ? detail : "");
        if (p->lost_detail == NULL) {
            break;
        }
        ids[marked++] = p->id;
    }
    pal_mutex_unlock(reg->proxy_mutex);
    if (marked == 0) {
        pal_free(ids);
        return 0;
    }
    /* their watches, in the order they were made; each stays in the table until its `gone` runs */
    kqvm_lost_watch_t* told = NULL;
    size_t count = 0;
    pal_mutex_lock(reg->mutex);
    for (size_t i = 0; i < reg->watch_mark_count; i++) {
        const kqvm_watch_mark_t* e = &reg->watch_marks[i];
        if (e->gone_target == 0) {
            continue;
        }
        for (size_t k = 0; k < marked; k++) {
            if (ids[k] == e->target_id) {
                if (told == NULL) {
                    told = (kqvm_lost_watch_t*)pal_alloc(sizeof(kqvm_lost_watch_t) * reg->watch_mark_count);
                }
                if (told != NULL) {
                    told[count].watcher_id = e->watcher_id;
                    told[count].gone_target = e->gone_target;
                    told[count].mark = e->mark;
                    told[count].target_id = e->target_id;
                    count++;
                }
                break;
            }
        }
    }
    pal_mutex_unlock(reg->mutex);
    /* the table is unordered: by mark, the order of the watches */
    for (size_t i = 1; i < count; i++) {
        kqvm_lost_watch_t w = told[i];
        size_t j = i;
        while (j > 0 && told[j - 1].mark > w.mark) {
            told[j] = told[j - 1];
            j--;
        }
        told[j] = w;
    }
    for (size_t i = 0; i < count; i++) {
        post_gone(reg, told[i].watcher_id, told[i].gone_target, told[i].mark, told[i].target_id, KQVM_GONE_LOST, detail);
    }
    pal_free(told);
    pal_free(ids);
    return marked;
}

/* ---- the event --------------------------------------------------------------------------------- */

int kqvm_actor_gone_event(kqvm_cpu_t* cpu, const kqvm_actor_message_t* msg, uint8_t* out, size_t cap,
                         kqvm_type_id_t* out_type) {
    kqvm_type_id_t t = kqvm_rtti_find_type_by_name(cpu->rtti, "lang_actor_Gone");
    const kqvm_type_desc_t* desc = t != 0 ? kqvm_rtti_get_true(cpu->rtti, t) : NULL;
    uint32_t size = t != 0 ? kqvm_rtti_type_size(cpu->rtti, t) : 0;
    if (desc == NULL || size == 0 || size > cap) {
        return 0;
    }
    memset(out, 0, size);
    for (uint32_t i = 0; i < desc->field_count; i++) {
        const char* name = kqvm_rtti_string(cpu->rtti, desc->fields[i].name_idx);
        int64_t offset = 0;
        if (name == NULL || !kqvm_rtti_own_field_offset(cpu->rtti, desc, i, &offset)) {
            continue;
        }
        uint32_t width = kqvm_rtti_field_storage_size(cpu->rtti, desc->fields[i].type_id);
        uint64_t value;
        if (strcmp(name, "actor") == 0) {
            value = msg->gone_actor;
        } else if (strcmp(name, "mark") == 0) {
            value = msg->gone_mark;
        } else if (strcmp(name, "reason") == 0) {
            value = msg->gone_reason;
        } else if (strcmp(name, "detail") == 0) {
            /* empty but for a node declared lost: the node and the cause */
            const char* detail = msg->gone_detail != NULL ? msg->gone_detail : "";
            value = kqvm_cpu_alloc_string_result(cpu, detail, strlen(detail));
        } else {
            continue;
        }
        if (width > 8 || (uint64_t)offset + width > size) {
            continue;
        }
        kqvm_write_le(out + offset, value, width);
    }
    *out_type = t;
    return 1;
}
