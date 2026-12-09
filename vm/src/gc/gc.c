/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
#include "kqvm/gc.h"

#include <stdlib.h>
#include <string.h>

#include "kqvm/memory.h"
#include "kqvm/pal.h"

/* ---- GC stress build ------------------------------------------------
 * -DKQVM_GC_STRESS=<n> pins young_gc_threshold to <n> allocations and
 * stops kqvm_gc_adapt_young_threshold from ever raising it, so a young
 * collection runs roughly every <n> allocations instead of every
 * 10000+live. Nothing else changes, and an ordinary build defines
 * nothing, so this costs the release binary nothing.
 *
 * What it is FOR: a GC root that only holds while a value happens to be
 * on the stack, or a value the precise register scan mis-tags, is
 * invisible under the normal policy -- a collection simply never lands
 * in the window where it matters. Running the conformance sweep against
 * a stress binary (vm/bin/kqvm_gcstress) puts
 * a collection inside almost every such window instead. The compiler does
 * not push live registers around native calls, so no incidental stack
 * copy keeps such a value alive: only a real root does, and a missing
 * one shows up under stress.
 */
#ifdef KQVM_GC_STRESS
#define KQVM_GC_INITIAL_YOUNG_THRESHOLD ((uint32_t)(KQVM_GC_STRESS))
#else
#define KQVM_GC_INITIAL_YOUNG_THRESHOLD KQVM_GC_YOUNG_THRESHOLD_DEFAULT
#endif

void kqvm_gc_init(kqvm_gc_t* gc) {
    memset(gc, 0, sizeof(*gc));

    gc->auto_enabled = 1;

    gc->young_gc_threshold = KQVM_GC_INITIAL_YOUNG_THRESHOLD;
    gc->mature_gc_threshold = KQVM_GC_MATURE_THRESHOLD_DEFAULT;
    gc->old_gc_threshold = KQVM_GC_OLD_THRESHOLD_DEFAULT;
}

/* Adds to a counter the actor's own thread alone writes and another thread may read (the
 * administration's statistics): stored relaxed, so that the read sees a whole value. */
static void kqvm_gc_stat_add(uint64_t* p, uint64_t v) {
#if defined(_MSC_VER)
    *(volatile uint64_t*)p = *p + v;
#else
    __atomic_store_n(p, *p + v, __ATOMIC_RELAXED);
#endif
}

int kqvm_gc_on_alloc(kqvm_gc_t* gc, const kqvm_obj_header_t* header) {
    kqvm_gc_stat_add(&gc->stats.total_allocated, header->payload_size);
    gc->stats.allocation_count += 1;
    gc->stats.objects_young += 1;

    gc->allocation_since_gc += 1;

    return gc->auto_enabled && gc->allocation_since_gc >= gc->young_gc_threshold;
}

int kqvm_gc_idle_collection_due(const kqvm_gc_t* gc) {
    uint64_t since = gc->stats.total_allocated - gc->idle_allocated_mark;
    return gc->auto_enabled && since >= KQVM_GC_IDLE_MIN_BYTES && since >= 2u * gc->idle_live_mark;
}

void kqvm_gc_on_free(kqvm_gc_t* gc, const kqvm_obj_header_t* header) {
    kqvm_gc_stat_add(&gc->stats.total_freed, header->payload_size);

    switch (header->generation) {
        case KQVM_GC_GEN_YOUNG:
            gc->stats.objects_young -= 1;
            break;
        case KQVM_GC_GEN_MATURE:
            gc->stats.objects_mature -= 1;
            break;
        default:
            gc->stats.objects_old -= 1;
            break;
    }
}

void kqvm_gc_on_grow(kqvm_gc_t* gc, size_t payload_bytes_gained) {
    gc->stats.total_allocated += payload_bytes_gained;
}

void kqvm_gc_note_survivor(kqvm_obj_header_t* header) {
    if ((header->gc_survived & KQVM_GC_SURVIVED_MASK) < KQVM_GC_SURVIVED_MASK) {
        header->gc_survived += 1;                 /* the count, below the remembered bit */
    }
}

void kqvm_gc_remember_slow(struct kqvm_mem* mem, uint64_t payload) {
    kqvm_gc_t* gc = &mem->gc;
    kqvm_obj_header_t* h = (kqvm_obj_header_t*)(mem->buf + payload - sizeof(kqvm_obj_header_t));
    if (gc->remembered_count == gc->remembered_cap) {
        uint32_t cap = gc->remembered_cap == 0 ? 256u : gc->remembered_cap * 2u;
        uint64_t* grown = (uint64_t*)realloc(gc->remembered, (size_t)cap * sizeof(uint64_t));
        if (grown == NULL) {
            gc->remembered_stale = 1;             /* no room: the next collection marks in full */
            return;
        }
        gc->remembered = grown;
        gc->remembered_cap = cap;
    }
    h->gc_survived |= KQVM_GC_REMEMBERED;
    gc->remembered[gc->remembered_count++] = payload;
}

void kqvm_gc_prune_remembered(struct kqvm_mem* mem) {
    kqvm_gc_t* gc = &mem->gc;
    uint32_t kept = 0;
    for (uint32_t i = 0; i < gc->remembered_count; i++) {
        uint64_t p = gc->remembered[i];
        kqvm_obj_header_t* h = (kqvm_obj_header_t*)(mem->buf + p - sizeof(kqvm_obj_header_t));
        if (h->gc_survived & KQVM_GC_HOLDS_YOUNG) {
            h->gc_survived &= (uint16_t)(~KQVM_GC_HOLDS_YOUNG & 0xFFFFu);
            gc->remembered[kept++] = p;
        } else {
            h->gc_survived &= (uint16_t)(~KQVM_GC_REMEMBERED & 0xFFFFu);
        }
    }
    gc->remembered_count = kept;
}

void kqvm_gc_forget_all(struct kqvm_mem* mem) {
    kqvm_gc_t* gc = &mem->gc;
    for (uint32_t i = 0; i < gc->remembered_count; i++) {
        uint64_t p = gc->remembered[i];
        if (p >= mem->heap_base + sizeof(kqvm_obj_header_t) && p < mem->heap_base + mem->heap_used) {
            kqvm_obj_header_t* h = (kqvm_obj_header_t*)(mem->buf + p - sizeof(kqvm_obj_header_t));
            h->gc_survived &= (uint16_t)(~KQVM_GC_REMEMBERED & 0xFFFFu);
        }
    }
    gc->remembered_count = 0;
}

int kqvm_gc_try_promote(kqvm_gc_t* gc, kqvm_obj_header_t* header) {
    if (header->generation == KQVM_GC_GEN_OLD) {
        return 0; /* can't promote from old -- matches _promote_survivors's early return */
    }
    if ((header->gc_survived & KQVM_GC_SURVIVED_MASK) < KQVM_GC_PROMOTION_THRESHOLD) {
        return 0;
    }

    if (header->generation == KQVM_GC_GEN_YOUNG) {
        gc->stats.objects_young -= 1;
        gc->stats.objects_mature += 1;
        header->generation = KQVM_GC_GEN_MATURE;
    } else {
        gc->stats.objects_mature -= 1;
        gc->stats.objects_old += 1;
        header->generation = KQVM_GC_GEN_OLD;
    }
    header->gc_survived &= KQVM_GC_KEPT_FLAGS;   /* the count restarts; the flags stay */
    return 1;
}

void kqvm_gc_adapt_young_threshold(kqvm_gc_t* gc, uint64_t live_objects) {
#ifdef KQVM_GC_STRESS
    (void)live_objects;
    gc->young_gc_threshold = KQVM_GC_INITIAL_YOUNG_THRESHOLD;
    return;
#else
    uint64_t base = KQVM_GC_YOUNG_THRESHOLD_DEFAULT;
    uint64_t target = base + live_objects;

    if (target < base) {
        target = base; /* overflow guard; unreachable in practice */
    }

    /* Cap the FLOATING GARBAGE the nursery may hold, in bytes, rather than
     * the object count (see KQVM_GC_NURSERY_BUDGET_BYTES). The average
     * payload is the program's own, measured over its whole run, so a
     * program allocating a few large objects gets a small count and one
     * allocating many small ones gets a large count -- both bounded by the
     * same amount of memory.
     */
    uint64_t allocated = gc->stats.allocation_count;
    uint64_t average = (allocated > 0) ? (gc->stats.total_allocated / allocated) : 0;
    if (average == 0) {
        average = 1; /* before the first allocation, or all zero-payload */
    }
    uint64_t budget = KQVM_GC_NURSERY_BUDGET_BYTES / average;
    if (budget < base) {
        budget = base; /* never collect more often than the floor */
    }
    if (target > budget) {
        target = budget;
    }
    if (target > UINT32_MAX) {
        target = UINT32_MAX;
    }
    gc->young_gc_threshold = (uint32_t)target;
#endif
}

/* Minimal growable size_t array -- just enough for kqvm_gc_sweep_generation's
 * own two-pass need (classify, then free); no other consumer in this
 * codebase needs a general-purpose vector yet, so this stays private
 * and un-generalized rather than becoming a premature shared utility.
 */
typedef struct kqvm_gc_offset_list {
    size_t* items;
    size_t count;
    size_t capacity;
} kqvm_gc_offset_list_t;

static int kqvm_gc_offset_list_push(kqvm_gc_offset_list_t* list, size_t offset) {
    if (list->count == list->capacity) {
        size_t new_cap = (list->capacity == 0) ? 16 : list->capacity * 2;
        size_t* grown = (size_t*)pal_alloc(sizeof(size_t) * new_cap);
        if (grown == NULL) {
            return 0;
        }
        if (list->items != NULL) {
            memcpy(grown, list->items, sizeof(size_t) * list->count);
            pal_free(list->items);
        }
        list->items = grown;
        list->capacity = new_cap;
    }
    list->items[list->count++] = offset;
    return 1;
}

size_t kqvm_gc_sweep_generation(struct kqvm_mem* mem, kqvm_gc_t* gc, uint8_t target_gen, int clear_others) {
    kqvm_gc_offset_list_t to_free;
    memset(&to_free, 0, sizeof(to_free));

    size_t cursor = mem->heap_base;
    size_t end = mem->heap_base + mem->heap_used;
    while (cursor < end) {
        kqvm_obj_header_t* h = (kqvm_obj_header_t*)(mem->buf + cursor);
        if (h->block_size == 0 || cursor + h->block_size > end) {
            break; /* corrupt/zero-size guard, matches kqvm_heap_resolve_object_type */
        }
        if (h->type_id != KQVM_HEAP_FREE_TYPE_ID && h->generation == target_gen) {
            if (h->mark) {
                h->mark = 0;
                kqvm_gc_note_survivor(h);
                if (kqvm_gc_try_promote(gc, h) && target_gen == KQVM_GC_GEN_YOUNG && (h->gc_survived & KQVM_GC_HOLDS_YOUNG)) {
                    /* no longer young, and its content held young objects at the mark: remembered */
                    kqvm_gc_remember(mem, (uint64_t)(cursor + sizeof(kqvm_obj_header_t)));
                }
                if (target_gen == KQVM_GC_GEN_YOUNG && !(h->gc_survived & KQVM_GC_REMEMBERED)) {
                    h->gc_survived &= (uint16_t)(~KQVM_GC_HOLDS_YOUNG & 0xFFFFu);   /* read: the next mark sets it again */
                }
            } else {
                size_t payload_offset = cursor + sizeof(kqvm_obj_header_t);
                if (!kqvm_gc_offset_list_push(&to_free, payload_offset)) {
                    /* OOM building the free list: leave this object alone
                     * rather than free it unsafely -- it survives one
                     * extra cycle and is reconsidered on the next sweep. */
                }
            }
        } else if (clear_others) {
            h->mark = 0;
        }
        cursor += h->block_size;
    }

#ifdef KQVM_HEAP_VALIDATE
    kqvm_heap_validate(mem, "sweep-before", to_free.count);
#endif
    for (size_t i = 0; i < to_free.count; i++) {
#ifdef KQVM_HEAP_VALIDATE
        kqvm_heap_check_payload(mem, to_free.items[i], "sweep-entry");
#endif
        if (mem->gc.final_count != 0) {
            kqvm_gc_final_on_free(&mem->gc, to_free.items[i]);   /* an owner of a native state: the state is freed */
        }
        kqvm_heap_free(mem, to_free.items[i]);
#ifdef KQVM_HEAP_VALIDATE
        kqvm_heap_validate(mem, "sweep-after-free", to_free.items[i]);
#endif
    }
    size_t freed = to_free.count;
    if (to_free.items != NULL) {
        pal_free(to_free.items);
    }
    return freed;
}

/* ---- Finalisers (gc.h) ---------------------------------------------------------------- */

typedef struct {
    kqvm_gc_finalizer_fn release;
    kqvm_gc_finalizer_fn retain;
} kqvm_gc_final_kind_t;

static kqvm_gc_final_kind_t g_kqvm_gc_final_kinds[KQVM_GC_FINAL_KINDS];
/* Guards every heap's registry: a copy reads another heap's (an actor copying a module `val` of
 * the root, a message's transfer). Created by the first kqvm_gc_final_set_kind, at a module's init,
 * before any thread; without it nothing is ever registered. */
static pal_mutex_t* g_kqvm_gc_final_mutex = NULL;

void kqvm_gc_final_set_kind(uint32_t kind, kqvm_gc_finalizer_fn release, kqvm_gc_finalizer_fn retain) {
    if (g_kqvm_gc_final_mutex == NULL) {
        g_kqvm_gc_final_mutex = pal_mutex_create();
    }
    if (kind < KQVM_GC_FINAL_KINDS) {
        g_kqvm_gc_final_kinds[kind].release = release;
        g_kqvm_gc_final_kinds[kind].retain = retain;
    }
}

static void kqvm_gc_final_lock(void) {
    if (g_kqvm_gc_final_mutex != NULL) pal_mutex_lock(g_kqvm_gc_final_mutex);
}

static void kqvm_gc_final_unlock(void) {
    if (g_kqvm_gc_final_mutex != NULL) pal_mutex_unlock(g_kqvm_gc_final_mutex);
}

/* the kind's release or retain, run outside the lock */
static void kqvm_gc_final_release(uint32_t kind, uint64_t handle) {
    if (kind < KQVM_GC_FINAL_KINDS && g_kqvm_gc_final_kinds[kind].release != NULL) {
        g_kqvm_gc_final_kinds[kind].release(handle);
    }
}

static void kqvm_gc_final_retain(uint32_t kind, uint64_t handle) {
    if (kind < KQVM_GC_FINAL_KINDS && g_kqvm_gc_final_kinds[kind].retain != NULL) {
        g_kqvm_gc_final_kinds[kind].retain(handle);
    }
}

static size_t kqvm_gc_final_slot(uint64_t addr, uint32_t size) {
    uint64_t h = addr * 0x9E3779B97F4A7C15ull;   /* Fibonacci hashing of the offset */
    return (size_t)(h >> 32) & (size - 1u);
}

/* Lock held. Rebuilt at `size`, the removed entries dropped. */
static int kqvm_gc_final_rehash(kqvm_gc_t* gc, uint32_t size) {
    kqvm_gc_final_t* table = (kqvm_gc_final_t*)calloc(size, sizeof(kqvm_gc_final_t));
    if (table == NULL) {
        return 0;
    }
    for (uint32_t i = 0; i < gc->final_size; i++) {
        kqvm_gc_final_t e = gc->finals[i];
        if (e.addr > KQVM_GC_FINAL_GONE) {
            size_t j = kqvm_gc_final_slot(e.addr, size);
            while (table[j].addr != 0) j = (j + 1) & (size - 1u);
            table[j] = e;
        }
    }
    free(gc->finals);
    gc->finals = table;
    gc->final_size = size;
    gc->final_used = gc->final_count;
    return 1;
}

/* Lock held. */
static kqvm_gc_final_t* kqvm_gc_final_lookup(const kqvm_gc_t* gc, uint64_t addr) {
    if (gc->final_count == 0 || addr <= KQVM_GC_FINAL_GONE) {
        return NULL;
    }
    for (size_t j = kqvm_gc_final_slot(addr, gc->final_size);; j = (j + 1) & (gc->final_size - 1u)) {
        kqvm_gc_final_t* e = &gc->finals[j];
        if (e->addr == 0) {
            return NULL;
        }
        if (e->addr == addr) {
            return e;
        }
    }
}

/* Lock held. The state `e` stood for is released at the next drain (kqvm_gc_final_drain), never
 * here: this may run inside an allocation a native makes holding its module's lock. Without host
 * memory for the queue, the state is kept (a leak, never a deadlock). */
static void kqvm_gc_final_defer_locked(kqvm_gc_t* gc, const kqvm_gc_final_t* e) {
    if (gc->final_pending_count == gc->final_pending_cap) {
        uint32_t cap = gc->final_pending_cap == 0 ? 16u : gc->final_pending_cap * 2u;
        kqvm_gc_final_t* grown = (kqvm_gc_final_t*)realloc(gc->final_pending, cap * sizeof(kqvm_gc_final_t));
        if (grown == NULL) {
            return;
        }
        gc->final_pending = grown;
        gc->final_pending_cap = cap;
    }
    gc->final_pending[gc->final_pending_count++] = *e;
}

/* Lock held. A new entry, or the one of `addr` updated: 1, with the state it stood for in
 * `*former` (its kind 0 when none); 0 when out of host memory. */
static int kqvm_gc_final_put_locked(kqvm_gc_t* gc, uint64_t addr, uint32_t kind, uint64_t handle, kqvm_gc_final_t* former) {
    former->kind = 0;
    kqvm_gc_final_t* same = kqvm_gc_final_lookup(gc, addr);
    if (same != NULL) {
        if (same->handle != handle || same->kind != kind) {
            *former = *same;
        }
        same->kind = kind;
        same->handle = handle;
        return 1;
    }
    if ((gc->final_used + 1u) * 2u > gc->final_size) {
        uint32_t size = gc->final_size < 16u ? 16u : gc->final_size;
        while ((gc->final_count + 1u) * 2u > size) size *= 2u;
        if ((gc->final_used + 1u) * 2u > size) size *= 2u;
        if (!kqvm_gc_final_rehash(gc, size)) {
            return 0;
        }
    }
    size_t j = kqvm_gc_final_slot(addr, gc->final_size);
    while (gc->finals[j].addr > KQVM_GC_FINAL_GONE) j = (j + 1) & (gc->final_size - 1u);
    if (gc->finals[j].addr == 0) {
        gc->final_used++;
    }
    gc->finals[j].addr = addr;
    gc->finals[j].handle = handle;
    gc->finals[j].kind = kind;
    gc->final_count++;
    return 1;
}

int kqvm_gc_final_add(kqvm_gc_t* gc, uint64_t addr, uint32_t kind, uint64_t handle) {
    if (addr <= KQVM_GC_FINAL_GONE) {
        return 0;
    }
    kqvm_gc_final_t former;
    kqvm_gc_final_lock();
    int ok = kqvm_gc_final_put_locked(gc, addr, kind, handle, &former);
    if (former.kind != 0) {
        kqvm_gc_final_defer_locked(gc, &former);   /* the object stands for another state now (a reset) */
    }
    kqvm_gc_final_unlock();
    return ok;
}

int kqvm_gc_final_find(const kqvm_gc_t* gc, uint64_t addr, uint32_t kind, uint64_t* handle) {
    kqvm_gc_final_lock();
    const kqvm_gc_final_t* e = kqvm_gc_final_lookup(gc, addr);
    int found = e != NULL && e->kind == kind;
    if (found) {
        *handle = e->handle;
    }
    kqvm_gc_final_unlock();
    return found;
}

void kqvm_gc_final_copy(kqvm_gc_t* src, uint64_t src_addr, kqvm_gc_t* dst, uint64_t dst_addr) {
    if (src->final_count == 0 || dst_addr <= KQVM_GC_FINAL_GONE) {
        return;
    }
    kqvm_gc_final_t former;
    former.kind = 0;
    uint32_t kind = 0;
    uint64_t handle = 0;
    kqvm_gc_final_lock();
    const kqvm_gc_final_t* e = kqvm_gc_final_lookup(src, src_addr);
    int owned = e != NULL;
    if (owned) {
        kind = e->kind;
        handle = e->handle;
        owned = kqvm_gc_final_put_locked(dst, dst_addr, kind, handle, &former);
    }
    if (former.kind != 0) {
        kqvm_gc_final_defer_locked(dst, &former);
    }
    kqvm_gc_final_unlock();
    if (owned) {
        kqvm_gc_final_retain(kind, handle);   /* the copy is an owner too */
    }
}

void kqvm_gc_final_on_free(kqvm_gc_t* gc, uint64_t addr) {
    kqvm_gc_final_lock();
    kqvm_gc_final_t* e = kqvm_gc_final_lookup(gc, addr);
    if (e != NULL) {
        kqvm_gc_final_t gone = *e;
        e->addr = KQVM_GC_FINAL_GONE;
        gc->final_count--;
        kqvm_gc_final_defer_locked(gc, &gone);   /* released at the next native call */
    }
    kqvm_gc_final_unlock();
}

void kqvm_gc_final_move(kqvm_gc_t* gc, uint64_t (*move)(const void* ctx, uint64_t addr), const void* ctx) {
    if (gc->final_count == 0) {
        return;
    }
    kqvm_gc_final_lock();
    for (uint32_t i = 0; i < gc->final_size; i++) {
        if (gc->finals[i].addr > KQVM_GC_FINAL_GONE) {
            gc->finals[i].addr = move(ctx, gc->finals[i].addr);
        }
    }
    /* the slots are those of the old addresses: rebuilt in place of the same size */
    (void)kqvm_gc_final_rehash(gc, gc->final_size);
    kqvm_gc_final_unlock();
}

void kqvm_gc_final_drain(kqvm_gc_t* gc) {
    if (gc->final_pending_count == 0) {
        return;
    }
    kqvm_gc_final_lock();
    kqvm_gc_final_t* pending = gc->final_pending;
    uint32_t n = gc->final_pending_count;
    gc->final_pending = NULL;
    gc->final_pending_count = 0;
    gc->final_pending_cap = 0;
    kqvm_gc_final_unlock();
    for (uint32_t i = 0; i < n; i++) {
        kqvm_gc_final_release(pending[i].kind, pending[i].handle);
    }
    free(pending);
}

void kqvm_gc_final_all(kqvm_gc_t* gc) {
    kqvm_gc_final_drain(gc);
    if (gc->finals == NULL) {
        return;
    }
    kqvm_gc_final_lock();
    kqvm_gc_final_t* table = gc->finals;
    uint32_t size = gc->final_size;
    gc->finals = NULL;
    gc->final_size = 0;
    gc->final_count = 0;
    gc->final_used = 0;
    kqvm_gc_final_unlock();
    for (uint32_t i = 0; i < size; i++) {
        if (table[i].addr > KQVM_GC_FINAL_GONE) {
            kqvm_gc_final_release(table[i].kind, table[i].handle);
        }
    }
    free(table);
}

int kqvm_gc_final_own(kqvm_gc_t* gc, uint64_t addr, uint32_t kind, uint64_t handle) {
    if (addr <= KQVM_GC_FINAL_GONE) {
        return 0;
    }
    kqvm_gc_final_t former;
    former.kind = 0;
    kqvm_gc_final_lock();
    const kqvm_gc_final_t* e = kqvm_gc_final_lookup(gc, addr);
    if (e != NULL && e->kind == kind && e->handle == handle) {
        kqvm_gc_final_unlock();
        return 1;   /* an owner already */
    }
    int ok = kqvm_gc_final_put_locked(gc, addr, kind, handle, &former);
    if (former.kind != 0) {
        kqvm_gc_final_defer_locked(gc, &former);
    }
    kqvm_gc_final_unlock();
    if (ok) {
        kqvm_gc_final_retain(kind, handle);
    }
    return ok;
}
