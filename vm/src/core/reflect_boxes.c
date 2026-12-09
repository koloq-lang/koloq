/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* reflect_boxes.c -- the boxes of `lang.reflect` (reflect_boxes.h). */
#include "kqvm/reflect_boxes.h"

#include <stdlib.h>

#include "kqvm/gc.h"
#include "kqvm/pal.h"

typedef struct kqvm_reflect_box {
    const struct kqvm_mem* mem;   /* the heap it lives in; NULL for a free entry */
    uint64_t addr;               /* the boxed value's address */
    uint32_t type;               /* its type */
    uint32_t refs;               /* the `Any` objects that hold its handle */
    uint32_t gen;                /* raised each time the entry is freed */
} kqvm_reflect_box_t;

static pal_mutex_t* g_box_mutex = NULL;
static kqvm_reflect_box_t* g_boxes = NULL;
static uint32_t g_box_count = 0;      /* entries used at least once */
static uint32_t g_box_cap = 0;
static uint32_t g_box_free = 0;       /* a free entry's index + 1, then the next by `addr` */

static void kqvm_box_lock(void) {
    if (g_box_mutex == NULL) g_box_mutex = pal_mutex_create();   /* a host without the start-up */
    if (g_box_mutex != NULL) pal_mutex_lock(g_box_mutex);
}
static void kqvm_box_unlock(void) {
    if (g_box_mutex != NULL) pal_mutex_unlock(g_box_mutex);
}

/* A handle: the entry's index + 1, its generation above. */
static uint64_t kqvm_box_handle(uint32_t index, uint32_t gen) {
    return ((uint64_t)gen << 32) | (uint64_t)(index + 1u);
}

/* The entry `handle` names, live; NULL otherwise. Under the lock. */
static kqvm_reflect_box_t* kqvm_box_at(uint64_t handle) {
    uint32_t low = (uint32_t)(handle & 0xFFFFFFFFu);
    if (low == 0 || low > g_box_count) return NULL;
    kqvm_reflect_box_t* b = &g_boxes[low - 1u];
    if (b->mem == NULL || b->gen != (uint32_t)(handle >> 32)) return NULL;
    return b;
}

uint64_t kqvm_reflect_box_new(struct kqvm_mem* mem, uint64_t addr, uint32_t type) {
    uint64_t handle = 0;
    kqvm_box_lock();
    uint32_t index;
    if (g_box_free != 0) {
        index = g_box_free - 1u;
        g_box_free = (uint32_t)g_boxes[index].addr;
    } else {
        if (g_box_count == g_box_cap) {
            uint32_t cap = g_box_cap == 0 ? 64u : g_box_cap * 2u;
            kqvm_reflect_box_t* grown = (kqvm_reflect_box_t*)realloc(g_boxes, (size_t)cap * sizeof *grown);
            if (grown == NULL) {
                kqvm_box_unlock();
                return 0;
            }
            g_boxes = grown;
            g_box_cap = cap;
        }
        index = g_box_count++;
        g_boxes[index].gen = 1;
    }
    kqvm_reflect_box_t* b = &g_boxes[index];
    b->mem = mem;
    b->addr = addr;
    b->type = type;
    b->refs = 0;   /* its owners come by kqvm_gc_final_own, which retains it */
    handle = kqvm_box_handle(index, b->gen);
    kqvm_box_unlock();
    return handle;
}

int kqvm_reflect_box_get(const struct kqvm_mem* mem, uint64_t handle, uint64_t* addr, uint32_t* type) {
    int ok = 0;
    kqvm_box_lock();
    kqvm_reflect_box_t* b = kqvm_box_at(handle);
    if (b != NULL && b->mem == mem) {
        *addr = b->addr;
        *type = b->type;
        ok = 1;
    }
    kqvm_box_unlock();
    return ok;
}

void kqvm_reflect_box_each(const struct kqvm_mem* mem, void (*visit)(uint64_t* addr, void* ctx), void* ctx) {
    /* under the lock: another actor may make a box meanwhile, and the table move */
    kqvm_box_lock();
    for (uint32_t i = 0; i < g_box_count; i++) {
        if (g_boxes[i].mem == mem && g_boxes[i].addr != 0) visit(&g_boxes[i].addr, ctx);
    }
    kqvm_box_unlock();
}

/* The last `Any` that held the handle is gone: the entry is free, its handle refused from now. */
static void kqvm_reflect_box_release(uint64_t handle) {
    kqvm_box_lock();
    kqvm_reflect_box_t* b = kqvm_box_at(handle);
    if (b != NULL && --b->refs == 0) {
        uint32_t index = (uint32_t)(handle & 0xFFFFFFFFu) - 1u;
        b->mem = NULL;
        b->gen++;
        b->addr = g_box_free;
        g_box_free = index + 1u;
    }
    kqvm_box_unlock();
}

/* A copy of an `Any` holds the handle too. */
static void kqvm_reflect_box_retain(uint64_t handle) {
    kqvm_box_lock();
    kqvm_reflect_box_t* b = kqvm_box_at(handle);
    if (b != NULL) b->refs++;
    kqvm_box_unlock();
}

void kqvm_reflect_box_module_init(void) {
    if (g_box_mutex == NULL) g_box_mutex = pal_mutex_create();
    kqvm_gc_final_set_kind(KQVM_GC_FINAL_REFLECT_BOX, kqvm_reflect_box_release, kqvm_reflect_box_retain);
}
