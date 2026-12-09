/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* A link's loss told to the actor that holds it (`net.link`'s `Link`): its method
 * `__on_link_lost(status)` posted to its mailbox, from the thread that saw the loss -- as a
 * system signal is posted (rt_signal.c). The method is found on the actor's own thread, when it
 * starts to watch the link: its VM's tables are that thread's alone. */
#include <stdlib.h>

#include "kqvm/actor.h"
#include "kqvm/actor_glue.h"
#include "kqvm/cpu.h"
#include "kqvm/link.h"
#include "runtime_internal.h"

typedef struct {
    kqvm_actor_registry_t* reg;
    uint64_t actor_id;
    uint64_t target;
} kqvm_link_watcher_t;

static void kqvm_link_tell_actor(uint64_t link, int status, void* raw) {
    (void)link;
    kqvm_link_watcher_t* w = (kqvm_link_watcher_t*)raw;
    kqvm_actor_t* actor = kqvm_actor_lookup(w->reg, w->actor_id);
    if (actor == NULL) {
        return;   /* gone: nobody to tell */
    }
    pal_mutex_lock(actor->mailbox_mutex);
    int alive = !actor->heap_released;
    pal_mutex_unlock(actor->mailbox_mutex);
    if (!alive) {
        return;
    }
    kqvm_val_t arg = kqvm_val_i64(KQVM_TYPE_INT32, status);
    (void)kqvm_actor_mailbox_post_and_schedule(kqvm_actor_dispatch_scheduler(w->reg, actor), actor, w->target, &arg, 1,
                                              KQVM_ACTOR_NO_SENDER, KQVM_ACTOR_MSG_CALL, 0, 0, 0);
}

int kqvm_link_watch_by_actor(struct kqvm_cpu* cpu, uint64_t link) {
    if (cpu->actor_registry == NULL || cpu->actor_id == 0) {
        return 0;
    }
    kqvm_actor_t* self = kqvm_actor_lookup(cpu->actor_registry, cpu->actor_id);
    if (self == NULL) {
        return 0;
    }
    uint64_t target = 0;
    if (!kqvm_actor_hook_target(self, kqvm_actor_hook_vtable(self), "__on_link_lost", &target)) {
        return 0;
    }
    /* one per link, kept as long as the process: a link is watched once */
    kqvm_link_watcher_t* w = (kqvm_link_watcher_t*)malloc(sizeof *w);
    if (w == NULL) {
        return 0;
    }
    w->reg = cpu->actor_registry;
    w->actor_id = cpu->actor_id;
    w->target = target;
    if (!kqvm_link_watch(link, kqvm_link_tell_actor, w)) {
        free(w);
        return 0;
    }
    return 1;
}
