/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* `freeze`: a value copied once into the frozen region (frozen.h), then read in place by every
 * actor of the process.
 *
 * Two copies, as freezing is rare and a block cannot grow: the value is first copied into a
 * scratch heap (KQVM_COPY_FREEZE: what cannot be frozen is refused there, nothing is written in
 * the region), which gives its exact size; a block of that size is opened, and the scratch copy
 * is copied again into a view of the block as a heap -- same allocator, same order, so it fits --
 * where its objects take their final addresses. The block is then sealed read-only. A value that
 * holds an object of a class with `transient` fields is cloned first, its initializers run. */
#include "kqvm/frozen.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "kqvm/actor.h"
#include "kqvm/actor_glue.h"
#include "kqvm/cpu.h"
#include "kqvm/gc.h"
#include "kqvm/memory.h"
#include "kqvm/pal.h"
#include "kqvm/profile.h"

/* Whether `v` names an object a freeze copies: any reference -- into this CPU's heap, or into the
 * program's data (a constant array is a writable global) --, but a value already frozen and a
 * string of the constant pool, which nothing writes. A number, a bool is frozen as it is. */
static int kqvm_frozen_needs_copy(const kqvm_cpu_t* cpu, const kqvm_frozen_region_t* region, kqvm_val_t v) {
    if (v.as.u64 == 0) {
        return 0;
    }
    if (v.tag != KQVM_TYPE_STRING && v.tag != KQVM_TYPE_ADDRESS && v.tag != KQVM_TYPE_OBJREF &&
        v.tag < KQVM_USER_TYPE_ID_START) {
        return 0;
    }
    if (kqvm_frozen_contains(region, v.as.u64)) {
        return 0;
    }
    const kqvm_globals_t* g = cpu->mem->globals;
    if (v.tag == KQVM_TYPE_STRING && g != NULL && v.as.u64 >= g->pool_base && v.as.u64 < g->pool_base + g->pool_size) {
        return 0;
    }
    return 1;
}

static kqvm_frozen_status_t kqvm_frozen_value_given(kqvm_cpu_t* cpu, kqvm_val_t v, kqvm_val_t* out, char* why,
                                                  size_t why_size, int transients_given);

kqvm_frozen_status_t kqvm_frozen_value(kqvm_cpu_t* cpu, kqvm_val_t v, kqvm_val_t* out, char* why, size_t why_size) {
    return kqvm_frozen_value_given(cpu, v, out, why, why_size, 0);
}

/* `transients_given`: `v` is a `clone` whose `transient` fields were just given by their
 * initializers. Otherwise the scratch copy lists the objects of classes that have such fields;
 * when there is one, `v` is cloned (its initializers run, in `cpu`'s heap) and the clone frozen
 * -- `freeze e` freezes `clone e` --, and when there is none, `v` itself: no copy of it in the
 * heap of the actor that freezes. */
static kqvm_frozen_status_t kqvm_frozen_value_given(kqvm_cpu_t* cpu, kqvm_val_t v, kqvm_val_t* out, char* why,
                                                  size_t why_size, int transients_given) {
    if (why_size > 0) {
        why[0] = '\0';
    }
    *out = v;
    if (v.tag == KQVM_TYPE_ACTOR_REF && v.as.u64 != 0) {
        snprintf(why, why_size, "an actor reference cannot be frozen");
        return KQVM_FROZEN_REFUSED;
    }
    if (v.tag >= KQVM_USER_TYPE_ID_START && kqvm_rtti_is_value_composite(cpu->rtti, v.tag)) {
        snprintf(why, why_size, "a struct or a tuple value is frozen by the object or the array that holds it");
        return KQVM_FROZEN_REFUSED;
    }
    kqvm_frozen_region_t* region = cpu->mem->globals != NULL ? cpu->mem->globals->frozen : NULL;
    if (!kqvm_frozen_needs_copy(cpu, region, v)) {
        return KQVM_FROZEN_OK;
    }
    if (region == NULL || region->size == 0) {
        cpu->frozen_refused = (uint8_t)KQVM_FROZEN_FULL;
        return KQVM_FROZEN_FULL;
    }

    /* 1. the scratch copy, its size and the refusals */
    kqvm_mem_t scratch;
    memset(&scratch, 0, sizeof scratch);    /* set by the loop whenever `copied`; MSVC cannot see it (C4701) */
    kqvm_cpu_t scratch_cpu;
    kqvm_val_t scratch_val = v;
    int copied = 0;
    for (size_t heap = (size_t)1 << 16; heap <= ((size_t)1 << 30) && !copied; heap <<= 3) {
        if (!kqvm_mem_init_shared(&scratch, cpu->mem->globals, heap, 4096)) {
            return KQVM_FROZEN_NO_MEMORY;
        }
        kqvm_cpu_init(&scratch_cpu, &scratch, cpu->rtti);
        scratch_cpu.gc_suspended = 1;
        int failed = 0;
        uint64_t* rebuilt = NULL;
        uint32_t rebuilt_count = 0;
        scratch_val = kqvm_deep_copy_value_mode(cpu, &scratch_cpu, v, KQVM_COPY_FREEZE, &failed, why, why_size,
                                               transients_given ? NULL : &rebuilt, transients_given ? NULL : &rebuilt_count);
        free(rebuilt);
        if (!failed && rebuilt_count > 0) {
            /* a `transient` field: what freezes is `clone v`, its initializers run */
            kqvm_mem_destroy(&scratch);
            int clone_failed = 0;
            kqvm_val_t cloned = kqvm_vm_clone_value(cpu, v, &clone_failed, why, why_size);
            if (clone_failed) {
                if (why_size > 0 && why[0] != '\0') {
                    return KQVM_FROZEN_REFUSED;
                }
                return KQVM_FROZEN_NO_MEMORY;
            }
            kqvm_frozen_status_t status = kqvm_frozen_value_given(cpu, cloned, out, why, why_size, 1);
            if (status != KQVM_FROZEN_OK) {
                *out = v;
            }
            return status;
        }
        if (!failed) {
            copied = 1;
            break;
        }
        kqvm_mem_destroy(&scratch);
        if (why_size > 0 && why[0] != '\0') {
            return KQVM_FROZEN_REFUSED;          /* refused, not too small */
        }
    }
    if (!copied) {
        return KQVM_FROZEN_NO_MEMORY;
    }

    /* 2. its block */
    size_t index = 0;
    int share_full = 0;
    uint64_t start = cpu->frozen_remote ? kqvm_frozen_block_open_remote(region, scratch.heap_used, &index, &share_full)
                                        : kqvm_frozen_block_open(region, scratch.heap_used, &index);
    if (start == 0) {
        kqvm_mem_destroy(&scratch);
        cpu->frozen_refused = (uint8_t)(share_full ? KQVM_FROZEN_SHARE_FULL : KQVM_FROZEN_FULL);
        return share_full ? KQVM_FROZEN_SHARE_FULL : KQVM_FROZEN_FULL;
    }

    /* 3. the copy into the block, seen as a heap of the root's buffer (addresses are offsets in it) */
    kqvm_mem_t block;
    memset(&block, 0, sizeof block);
    block.buf = region->buf;
    block.size = (size_t)(region->base + region->size);
    block.heap_base = (size_t)start;
    block.heap_size = (size_t)region->blocks[index].size;
    block.heap_committed = block.heap_size;
    kqvm_heap_free_lists_init(&block);
    kqvm_gc_init(&block.gc);
    kqvm_frozen_status_t status = KQVM_FROZEN_OK;
    if (!kqvm_heap_starts_init(&block)) {
        status = KQVM_FROZEN_NO_MEMORY;
    } else {
        kqvm_cpu_t block_cpu;
        kqvm_cpu_init(&block_cpu, &block, cpu->rtti);
        block_cpu.gc_suspended = 1;
        int failed = 0;
        /* FREEZE again: PLAIN would zero what the `transient` fields hold; the frozen values of
         * older blocks it holds are listed, the block's references */
        uint64_t* refs = NULL;
        uint32_t ref_count = 0;
        kqvm_val_t frozen = kqvm_deep_copy_value_region_refs(&scratch_cpu, &block_cpu, scratch_val, KQVM_COPY_FREEZE,
                                                           &failed, NULL, 0, NULL, NULL, &refs, &ref_count);
        if (failed || !kqvm_frozen_block_set_refs(region, index, refs, ref_count) ||
            !kqvm_frozen_block_set_types(region, index, &block, cpu->rtti)) {
            status = KQVM_FROZEN_NO_MEMORY;
        } else {
            frozen.tag = v.tag;
            *out = frozen;
        }
        free(refs);
    }

    /* 4. sealed, and the views gone (the block's bytes stay: they are the root's) */
    if (status == KQVM_FROZEN_OK && !kqvm_frozen_block_seal(region, index)) {
        status = KQVM_FROZEN_NO_MEMORY;
    }
    if (status == KQVM_FROZEN_OK) {
        KQVM_PROFILE_FROZEN(cpu, start, block.heap_size);
    }
    free(block.gc.remembered);
#ifdef KQVM_HEAP_VALIDATE
    if (block.block_starts != NULL) {
        pal_mem_release(block.block_starts, block.block_starts_size);
    }
#endif
    kqvm_mem_destroy(&scratch);
    if (status != KQVM_FROZEN_OK) {
        *out = v;
    }
    return status;
}

/* ---- The helper of the release ------------------------------------------------------------ */

/* Asks each CPU of `ids` to run a full collection: the root, waiting, by waking its wait (it sees
 * frozen_collect_wanted); an actor by a lifecycle message its worker runs as a collection. */
static void kqvm_frozen_helper_ask(kqvm_actor_registry_t* reg, const uint64_t* ids, size_t n) {
    for (size_t i = 0; i < n; i++) {
        if (ids[i] == KQVM_ACTOR_ROOT_ID) {
            pal_mutex_lock(reg->mutex);
            reg->reply_generation++;
            pal_cond_broadcast(reg->reply_cond);
            pal_mutex_unlock(reg->mutex);
            continue;
        }
        kqvm_actor_t* actor = kqvm_actor_lookup(reg, ids[i]);
        if (actor != NULL) {
            (void)kqvm_actor_mailbox_post_and_schedule(kqvm_actor_dispatch_scheduler(reg, actor), actor,
                                                      KQVM_ACTOR_COLLECT_MARKER, NULL, 0, KQVM_ACTOR_NO_SENDER,
                                                      KQVM_ACTOR_MSG_CALL, 0, 0, 1);
        }
    }
}

static void kqvm_frozen_helper_main(void* arg) {
    kqvm_frozen_region_t* region = (kqvm_frozen_region_t*)arg;
    pal_mutex_lock(region->mutex);
    for (;;) {
        while (!region->requests_pending && !region->helper_stop) {
            pal_cond_wait(region->helper_cond, region->mutex);
        }
        if (region->helper_stop) {
            break;
        }
        region->requests_pending = 0;
        size_t cap = region->cycle_count;
        uint64_t* ids = cap > 0 ? (uint64_t*)malloc(cap * sizeof(uint64_t)) : NULL;
        size_t n = ids != NULL ? kqvm_frozen_cycle_laggards(region, ids, cap) : 0;
        pal_mutex_unlock(region->mutex);
        /* out of the region's lock: posting takes the actors' locks */
        kqvm_frozen_helper_ask((kqvm_actor_registry_t*)region->registry, ids, n);
        free(ids);
        pal_mutex_lock(region->mutex);
    }
    pal_mutex_unlock(region->mutex);
}

int kqvm_frozen_helper_start(kqvm_frozen_region_t* region, struct kqvm_actor_registry* registry) {
    if (region == NULL || region->mutex == NULL || region->size == 0 || registry == NULL) {
        return 0;
    }
    region->helper_cond = pal_cond_create();
    if (region->helper_cond == NULL) {
        return 0;
    }
    region->registry = registry;
    region->helper_stop = 0;
    region->helper = pal_thread_create(kqvm_frozen_helper_main, region);
    if (region->helper == NULL) {
        pal_cond_destroy(region->helper_cond);
        region->helper_cond = NULL;
        return 0;
    }
    return 1;
}

void kqvm_frozen_helper_stop(kqvm_frozen_region_t* region) {
    if (region == NULL || region->helper == NULL) {
        return;
    }
    pal_mutex_lock(region->mutex);
    region->helper_stop = 1;
    pal_cond_signal(region->helper_cond);
    pal_mutex_unlock(region->mutex);
    pal_thread_join(region->helper);
    region->helper = NULL;
    pal_mutex_lock(region->mutex);
    pal_cond_destroy(region->helper_cond);
    region->helper_cond = NULL;      /* a cycle begun later asks nobody: it waits for the CPUs' own */
    pal_mutex_unlock(region->mutex);
}

int kqvm_frozen_wait_collect_wanted(void* arg) {
    kqvm_cpu_t* cpu = (kqvm_cpu_t*)arg;
    return KQVM_FLAG_LOAD(&cpu->mem->frozen_collect_wanted) != 0;
}

void kqvm_frozen_wait_collect(void* arg) {
    kqvm_cpu_t* cpu = (kqvm_cpu_t*)arg;
    if (KQVM_FLAG_LOAD(&cpu->mem->frozen_collect_wanted)) {
        (void)kqvm_gc_collect_old(cpu);
    }
}

