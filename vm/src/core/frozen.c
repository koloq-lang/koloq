/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* The frozen region's blocks. See include/kqvm/frozen.h for the rules. */
#include "kqvm/frozen.h"

#include <stdlib.h>
#include <string.h>

#include "kqvm/memory.h"
#include "kqvm/rtti.h"
#include "kqvm/kqvm_config.h"

static size_t g_region_size = KQVM_FROZEN_DEFAULT_REGION_SIZE;
static unsigned g_remote_share = KQVM_FROZEN_DEFAULT_REMOTE_SHARE;
static kqvm_frozen_region_t* g_process_region;

void kqvm_frozen_set_process_region(kqvm_frozen_region_t* region) {
    g_process_region = region;
}

kqvm_frozen_region_t* kqvm_frozen_process_region(void) {
    return g_process_region;
}

size_t kqvm_frozen_region_size(void) {
    return g_region_size;
}

void kqvm_frozen_set_region_size(size_t size) {
    g_region_size = size;
}

unsigned kqvm_frozen_remote_share(void) {
    return g_remote_share;
}

void kqvm_frozen_set_remote_share(unsigned percent) {
    g_remote_share = percent > 100u ? 100u : percent;
}

int kqvm_frozen_region_init(kqvm_frozen_region_t* region, uint8_t* buf, uint64_t base, uint64_t size) {
    memset(region, 0, sizeof(*region));
    region->buf = buf;
    region->base = base;
    region->size = size;
    region->page = pal_mem_page_size();
    region->epoch = 1;
    region->remote_limit = size / 100u * g_remote_share + size % 100u * g_remote_share / 100u;
    region->remote_bytes = 0;
    region->mutex = pal_mutex_create();
    if (region->mutex == NULL) {
        return 0;
    }
    region->page_count = size > 0 ? (size_t)(size / region->page) : 0;
    if (region->page_count > 0) {
        region->page_block = (uint32_t*)calloc(region->page_count, sizeof(uint32_t));
        region->reached = (uint64_t*)calloc(region->page_count, sizeof(uint64_t));
        region->held = (uint32_t*)calloc(region->page_count, sizeof(uint32_t));
        if (region->page_block == NULL || region->reached == NULL || region->held == NULL) {
            kqvm_frozen_region_destroy(region);
            return 0;
        }
    }
    return 1;
}

void kqvm_frozen_region_destroy(kqvm_frozen_region_t* region) {
    if (region->mutex != NULL) {
        pal_mutex_destroy(region->mutex);
    }
    for (size_t i = 0; i < region->block_count; i++) {
        free(region->blocks[i].refs);
        free(region->blocks[i].types);
    }
    free(region->cpus);
    free(region->cpu_serials);
    free(region->cpu_actor_ids);
    free(region->cycle_serials);
    free(region->free_ranges);
    free(region->free_entries);
    pal_free(region->blocks);
    free(region->page_block);
    free(region->reached);
    free(region->held);
    memset(region, 0, sizeof(*region));
}

int kqvm_frozen_block_set_types(kqvm_frozen_region_t* region, size_t index, const struct kqvm_mem* mem,
                                const struct kqvm_rtti_table* rtti) {
    uint32_t* types = NULL;
    uint32_t n = 0, cap = 0;
    size_t cursor = mem->heap_base;
    size_t end = mem->heap_base + mem->heap_used;
    while (cursor < end) {
        const kqvm_obj_header_t* h = (const kqvm_obj_header_t*)(mem->buf + cursor);
        if (h->block_size == 0 || cursor + h->block_size > end) {
            break;
        }
        if (h->type_id != KQVM_HEAP_FREE_TYPE_ID && kqvm_rtti_census_follows(rtti, h->type_id)) {
            uint32_t k = 0;
            while (k < n && types[k] != h->type_id) {
                k++;
            }
            if (k == n) {
                if (n == cap) {
                    cap = cap == 0 ? 8u : cap * 2u;
                    uint32_t* grown = (uint32_t*)realloc(types, cap * sizeof(uint32_t));
                    if (grown == NULL) {
                        free(types);
                        return 0;
                    }
                    types = grown;
                }
                types[n++] = h->type_id;
            }
        }
        cursor += h->block_size;
    }
    pal_mutex_lock(region->mutex);
    if (region->rtti == NULL) {
        region->rtti = rtti;
    }
    if (index < region->block_count) {
        free(region->blocks[index].types);
        region->blocks[index].types = types;
        region->blocks[index].type_count = n;
        types = NULL;
    }
    pal_mutex_unlock(region->mutex);
    free(types);
    return 1;
}

int kqvm_frozen_block_set_refs(kqvm_frozen_region_t* region, size_t index, const uint64_t* refs, size_t count) {
    if (count == 0) {
        return 1;
    }
    uint32_t* kept = (uint32_t*)malloc(count * sizeof(uint32_t));
    if (kept == NULL) {
        return 0;
    }
    uint32_t n = 0;
    for (size_t i = 0; i < count; i++) {
        int64_t b = kqvm_frozen_block_index(region, refs[i]);
        if (b < 0 || (size_t)b == index) {
            continue;
        }
        uint32_t k = 0;
        while (k < n && kept[k] != (uint32_t)b) {
            k++;
        }
        if (k == n) {
            kept[n++] = (uint32_t)b;
        }
    }
    pal_mutex_lock(region->mutex);
    if (index < region->block_count && n > 0) {
        free(region->blocks[index].refs);
        region->blocks[index].refs = kept;
        region->blocks[index].ref_count = n;
        kept = NULL;
    }
    pal_mutex_unlock(region->mutex);
    free(kept);
    return 1;
}

void kqvm_frozen_counts(kqvm_frozen_region_t* region, size_t* blocks, size_t* reached, size_t* refs, size_t* held,
                       size_t* released) {
    *blocks = 0;
    *reached = 0;
    *refs = 0;
    *held = 0;
    *released = 0;
    if (region == NULL || region->mutex == NULL) {
        return;
    }
    pal_mutex_lock(region->mutex);
    for (size_t i = 0; i < region->block_count; i++) {
        if (region->blocks[i].released) {
            continue;
        }
        (*blocks)++;
#if defined(_MSC_VER)
        uint64_t r = *(volatile const uint64_t*)&region->reached[i];
        uint32_t h = *(volatile const uint32_t*)&region->held[i];
#else
        uint64_t r = __atomic_load_n(&region->reached[i], __ATOMIC_RELAXED);
        uint32_t h = __atomic_load_n(&region->held[i], __ATOMIC_SEQ_CST);
#endif
        if (r == region->epoch) {
            (*reached)++;
        }
        *refs += region->blocks[i].ref_count;
        if (h != 0) {
            (*held)++;
        }
    }
    *released = (size_t)region->released_blocks;
    pal_mutex_unlock(region->mutex);
}

static void kqvm_frozen_enter_pages(kqvm_frozen_region_t* region, uint64_t start, uint64_t size, uint32_t entry);

/* ---- The release -------------------------------------------------------------------------- */

/* A one-byte flag another thread reads (frozen_collect_wanted), as KQVM_FLAG_STORE (cpu.h). */
#if defined(_MSC_VER)
#define KQVM_FROZEN_FLAG_STORE(p, v) ((void)(*(volatile uint8_t*)(p) = (uint8_t)(v)))
#else
#define KQVM_FROZEN_FLAG_STORE(p, v) __atomic_store_n((p), (uint8_t)(v), __ATOMIC_RELAXED)
#endif

static uint64_t g_cycle_bytes;
static int g_cycle_bytes_read;

/* The bytes opened since the last cycle that begin the next one (KQVM_FROZEN_CYCLE_BYTES). */
static uint64_t kqvm_frozen_cycle_bytes(void) {
    if (!g_cycle_bytes_read) {
        const char* e = getenv("KQVM_FROZEN_CYCLE_BYTES");
        g_cycle_bytes = (e != NULL && e[0] != '\0') ? (uint64_t)strtoull(e, NULL, 10) : ((uint64_t)1 << 20);
        g_cycle_bytes_read = 1;
    }
    return g_cycle_bytes;
}

void kqvm_frozen_cpu_join(kqvm_frozen_region_t* region, struct kqvm_mem* mem, uint64_t actor_id) {
    if (region == NULL || region->mutex == NULL || mem == NULL) {
        return;
    }
    pal_mutex_lock(region->mutex);
    if (region->cpu_count == region->cpu_capacity) {
        size_t cap = region->cpu_capacity == 0 ? 16u : region->cpu_capacity * 2u;
        struct kqvm_mem** cpus = (struct kqvm_mem**)realloc(region->cpus, cap * sizeof *cpus);
        uint64_t* serials = (uint64_t*)realloc(region->cpu_serials, cap * sizeof *serials);
        uint64_t* ids = (uint64_t*)realloc(region->cpu_actor_ids, cap * sizeof *ids);
        if (cpus != NULL) {
            region->cpus = cpus;
        }
        if (serials != NULL) {
            region->cpu_serials = serials;
        }
        if (ids != NULL) {
            region->cpu_actor_ids = ids;
        }
        if (cpus != NULL && serials != NULL && ids != NULL) {
            region->cpu_capacity = cap;
        }
    }
    if (region->cpu_count < region->cpu_capacity) {
        mem->frozen_serial = ++region->next_serial;
        mem->frozen_reported = 0;
        mem->frozen_collect_wanted = 0;
        region->cpus[region->cpu_count] = mem;
        region->cpu_serials[region->cpu_count] = mem->frozen_serial;
        region->cpu_actor_ids[region->cpu_count] = actor_id;
        region->cpu_count++;
    } else {
        /* out of memory: no serial, so every cycle waits for it -- it never reports, nothing is
         * released, the safe side */
        mem->frozen_serial = 0;
    }
    pal_mutex_unlock(region->mutex);
}

void kqvm_frozen_cpu_leave(kqvm_frozen_region_t* region, struct kqvm_mem* mem) {
    if (region == NULL || region->mutex == NULL || mem == NULL) {
        return;
    }
    pal_mutex_lock(region->mutex);
    for (size_t i = 0; i < region->cpu_count; i++) {
        if (region->cpus[i] == mem && region->cpu_serials[i] == mem->frozen_serial) {
            region->cpus[i] = region->cpus[region->cpu_count - 1];
            region->cpu_serials[i] = region->cpu_serials[region->cpu_count - 1];
            region->cpu_actor_ids[i] = region->cpu_actor_ids[region->cpu_count - 1];
            region->cpu_count--;
            break;
        }
    }
    pal_mutex_unlock(region->mutex);
}

/* A cycle begins: the epoch advances, and every CPU alive is to report. Under the mutex. */
static void kqvm_frozen_cycle_begin(kqvm_frozen_region_t* region) {
    uint64_t* serials = region->cpu_count > 0 ? (uint64_t*)malloc(region->cpu_count * sizeof(uint64_t)) : NULL;
    if (region->cpu_count > 0 && serials == NULL) {
        return;
    }
    if (region->cpu_count > 0) {
        memcpy(serials, region->cpu_serials, region->cpu_count * sizeof(uint64_t));
    }
    free(region->cycle_serials);
    region->cycle_serials = serials;
    region->cycle_count = region->cpu_count;
#if defined(_MSC_VER)
    *(volatile uint64_t*)&region->epoch = region->epoch + 1;
#else
    __atomic_store_n(&region->epoch, region->epoch + 1, __ATOMIC_SEQ_CST);
#endif
    region->cycle_epoch = region->epoch;
    region->cycle_active = 1;
    region->opened_since_cycle = 0;
    if (region->helper_cond != NULL) {
        region->requests_pending = 1;      /* the helper asks the CPUs that do not report */
        pal_cond_signal(region->helper_cond);
    }
}

size_t kqvm_frozen_cycle_laggards(kqvm_frozen_region_t* region, uint64_t* ids, size_t cap) {
    size_t n = 0;
    if (!region->cycle_active) {
        return 0;
    }
    for (size_t k = 0; k < region->cycle_count; k++) {
        for (size_t i = 0; i < region->cpu_count; i++) {
            if (region->cpu_serials[i] == region->cycle_serials[k]) {
                if (region->cpus[i]->frozen_reported < region->cycle_epoch && n < cap) {
                    KQVM_FROZEN_FLAG_STORE(&region->cpus[i]->frozen_collect_wanted, 1);
                    ids[n++] = region->cpu_actor_ids[i];
                }
                break;
            }
        }
    }
    return n;
}

/* Whether every CPU the cycle waits for has reported its epoch, or is gone. Under the mutex. */
static int kqvm_frozen_cycle_reported(kqvm_frozen_region_t* region) {
    for (size_t k = 0; k < region->cycle_count; k++) {
        for (size_t i = 0; i < region->cpu_count; i++) {
            if (region->cpu_serials[i] == region->cycle_serials[k]) {
                if (region->cpus[i]->frozen_reported < region->cycle_epoch) {
                    return 0;
                }
                break;
            }
        }
    }
    return 1;
}

/* The block `i` released: writable again, its pages given back, free for the next blocks.
 * Under the mutex. */
static void kqvm_frozen_release(kqvm_frozen_region_t* region, size_t i) {
    kqvm_frozen_block_t* b = &region->blocks[i];
    if (b->sealed && !pal_mem_protect(region->buf, (size_t)b->start, (size_t)b->size, 1)) {
        return;   /* still sealed: kept, rather than handed out read-only */
    }
    b->sealed = 0;
    (void)pal_mem_discard(region->buf, (size_t)b->start, (size_t)b->size);
    kqvm_frozen_enter_pages(region, b->start, b->size, 0);
    if (region->free_range_count == region->free_range_capacity) {
        size_t cap = region->free_range_capacity == 0 ? 16u : region->free_range_capacity * 2u;
        kqvm_frozen_range_t* grown = (kqvm_frozen_range_t*)realloc(region->free_ranges, cap * sizeof *grown);
        if (grown == NULL) {
            return;   /* the range is not reused: lost to this process, never handed out twice */
        }
        region->free_ranges = grown;
        region->free_range_capacity = cap;
    }
    region->free_ranges[region->free_range_count].start = b->start;
    region->free_ranges[region->free_range_count].size = b->size;
    region->free_range_count++;
    size_t* entries = (size_t*)realloc(region->free_entries, (region->free_entry_count + 1) * sizeof(size_t));
    if (entries != NULL) {
        region->free_entries = entries;
        region->free_entries[region->free_entry_count++] = i;
    }
    free(b->refs);
    b->refs = NULL;
    b->ref_count = 0;
    free(b->types);
    b->types = NULL;
    b->type_count = 0;
    b->released = 1;
    region->live_bytes -= b->size;
    if (b->remote) {
        region->remote_bytes -= b->size;
        b->remote = 0;
    }
    region->released_blocks++;
}

/* The cycle ends: what it may release is released. Under the mutex. */
static void kqvm_frozen_cycle_end(kqvm_frozen_region_t* region) {
    uint64_t epoch = region->cycle_epoch;
    region->cycle_active = 0;
    size_t n = region->block_count;
    uint8_t* kept = n > 0 ? (uint8_t*)calloc(n, 1) : NULL;
    size_t* work = n > 0 ? (size_t*)malloc(n * sizeof(size_t)) : NULL;
    if (n > 0 && (kept == NULL || work == NULL)) {
        free(kept);
        free(work);
        return;
    }
    size_t top = 0;
    for (size_t i = 0; i < n; i++) {
        const kqvm_frozen_block_t* b = &region->blocks[i];
        if (b->released) {
            continue;
        }
#if defined(_MSC_VER)
        uint64_t r = *(volatile const uint64_t*)&region->reached[i];
        uint32_t h = *(volatile const uint32_t*)&region->held[i];
#else
        uint64_t r = __atomic_load_n(&region->reached[i], __ATOMIC_SEQ_CST);
        uint32_t h = __atomic_load_n(&region->held[i], __ATOMIC_SEQ_CST);
#endif
        if (b->born >= epoch || r >= epoch || h != 0) {
            kept[i] = 1;
            work[top++] = i;
        }
    }
    while (top > 0) {
        const kqvm_frozen_block_t* b = &region->blocks[work[--top]];
        for (uint32_t k = 0; k < b->ref_count; k++) {
            uint32_t r = b->refs[k];
            if (r < n && !kept[r] && !region->blocks[r].released) {
                kept[r] = 1;
                work[top++] = r;
            }
        }
    }
    for (size_t i = 0; i < n; i++) {
        if (!kept[i] && !region->blocks[i].released) {
            kqvm_frozen_release(region, i);
        } else if (kept[i]) {
            /* the types its value holds are still some value's: reached in this cycle (the census) */
            const kqvm_frozen_block_t* b = &region->blocks[i];
            for (uint32_t k = 0; k < b->type_count; k++) {
                kqvm_rtti_census_note(region->rtti, (kqvm_type_id_t)b->types[k], (uint32_t)epoch);
            }
        }
    }
    free(kept);
    free(work);
#if defined(_MSC_VER)
    *(volatile uint64_t*)&region->census_done = epoch;
#else
    __atomic_store_n(&region->census_done, epoch, __ATOMIC_SEQ_CST);
#endif
}

uint64_t kqvm_frozen_census_done(kqvm_frozen_region_t* region) {
    if (region == NULL) {
        return 0;
    }
#if defined(_MSC_VER)
    return *(volatile const uint64_t*)&region->census_done;
#else
    return __atomic_load_n(&region->census_done, __ATOMIC_SEQ_CST);
#endif
}

void kqvm_frozen_request_cycle(kqvm_frozen_region_t* region) {
    if (region == NULL || region->mutex == NULL || region->size == 0) {
        return;
    }
    pal_mutex_lock(region->mutex);
    if (!region->cycle_active) {
        kqvm_frozen_cycle_begin(region);
    }
    pal_mutex_unlock(region->mutex);
}

uint64_t kqvm_frozen_collection_begins(kqvm_frozen_region_t* region) {
    if (region == NULL || region->mutex == NULL || region->size == 0) {
        return 0;
    }
    pal_mutex_lock(region->mutex);
    if (!region->cycle_active && region->opened_since_cycle > 0 &&
        region->opened_since_cycle >= kqvm_frozen_cycle_bytes()) {
        kqvm_frozen_cycle_begin(region);
    }
    uint64_t epoch = region->epoch;
    pal_mutex_unlock(region->mutex);
    return epoch;
}

void kqvm_frozen_collection_ends(kqvm_frozen_region_t* region, struct kqvm_mem* mem, uint64_t epoch) {
    if (region == NULL || region->mutex == NULL || region->size == 0 || epoch == 0) {
        return;
    }
    pal_mutex_lock(region->mutex);
    if (mem->frozen_reported < epoch) {
        mem->frozen_reported = epoch;
    }
    KQVM_FROZEN_FLAG_STORE(&mem->frozen_collect_wanted, 0);
    if (region->cycle_active && kqvm_frozen_cycle_reported(region)) {
        kqvm_frozen_cycle_end(region);
    }
    pal_mutex_unlock(region->mutex);
}

/* One more entry in the block table; 0 when it cannot grow. */
static int kqvm_frozen_table_room(kqvm_frozen_region_t* region) {
    if (region->block_count < region->block_capacity) {
        return 1;
    }
    size_t cap = region->block_capacity == 0 ? 16u : region->block_capacity * 2u;
    kqvm_frozen_block_t* grown = (kqvm_frozen_block_t*)pal_alloc(cap * sizeof(kqvm_frozen_block_t));
    if (grown == NULL) {
        return 0;
    }
    if (region->block_count > 0) {
        memcpy(grown, region->blocks, region->block_count * sizeof(kqvm_frozen_block_t));
    }
    pal_free(region->blocks);
    region->blocks = grown;
    region->block_capacity = cap;
    return 1;
}

/* The pages [start, start + size) entered as the block `index`'s (0: as no block's). */
static void kqvm_frozen_enter_pages(kqvm_frozen_region_t* region, uint64_t start, uint64_t size, uint32_t entry) {
    size_t first = (size_t)((start - region->base) / region->page);
    size_t count = (size_t)(size / region->page);
    for (size_t p = first; p < first + count && p < region->page_count; p++) {
#if defined(_MSC_VER)
        *(volatile uint32_t*)&region->page_block[p] = entry;
#else
        __atomic_store_n(&region->page_block[p], entry, __ATOMIC_RELAXED);
#endif
    }
}

/* A free range of at least `pages` bytes, taken (the rest kept free); 0 for none. */
static uint64_t kqvm_frozen_take_range(kqvm_frozen_region_t* region, uint64_t pages) {
    for (size_t i = 0; i < region->free_range_count; i++) {
        kqvm_frozen_range_t* r = &region->free_ranges[i];
        if (r->size >= pages) {
            uint64_t start = r->start;
            r->start += pages;
            r->size -= pages;
            if (r->size == 0) {
                region->free_ranges[i] = region->free_ranges[--region->free_range_count];
            }
            return start;
        }
    }
    return 0;
}

/* Whether the region has a range of `pages` free: a range released, or the room after its last
 * block. Under the mutex. */
static int kqvm_frozen_has_room(const kqvm_frozen_region_t* region, uint64_t pages) {
    if (pages <= region->size - region->used) {
        return 1;
    }
    for (size_t i = 0; i < region->free_range_count; i++) {
        if (region->free_ranges[i].size >= pages) {
            return 1;
        }
    }
    return 0;
}

/* Opens a block; `remote`: it counts in the remote share, refused (`*share_full` 1) past it -- when
 * the region itself has room: a region full is said first. */
static uint64_t kqvm_frozen_block_open_as(kqvm_frozen_region_t* region, size_t bytes, size_t* out_index, int remote,
                                         int* share_full) {
    if (share_full != NULL) {
        *share_full = 0;
    }
    if (region == NULL || region->size == 0 || bytes == 0 || region->mutex == NULL) {
        return 0;
    }
    uint64_t pages = ((uint64_t)bytes + region->page - 1u) / region->page * region->page;
    uint64_t start = 0;
    pal_mutex_lock(region->mutex);
    if (remote && (pages > region->remote_limit || region->remote_bytes > region->remote_limit - pages)) {
        if (share_full != NULL && kqvm_frozen_has_room(region, pages)) {
            *share_full = 1;
        }
        pal_mutex_unlock(region->mutex);
        return 0;
    }
    int reusing = region->free_entry_count > 0;
    if (reusing || (region->block_count < region->page_count && kqvm_frozen_table_room(region))) {
        uint64_t at = kqvm_frozen_take_range(region, pages);
        int fresh = at == 0;
        if (fresh && pages <= region->size - region->used) {
            at = region->base + region->used;
        }
        if (at != 0 && pal_mem_commit(region->buf, (size_t)at, (size_t)pages)) {
            start = at;
            if (fresh) {
                region->used += pages;
            }
            size_t index = reusing ? region->free_entries[--region->free_entry_count] : region->block_count++;
            kqvm_frozen_block_t* b = &region->blocks[index];
            b->start = start;
            b->size = pages;
            b->sealed = 0;
            b->refs = NULL;
            b->ref_count = 0;
            b->types = NULL;
            b->type_count = 0;
            b->born = region->epoch;
            b->released = 0;
            b->remote = remote;
            if (remote) {
                region->remote_bytes += pages;
            }
#if defined(_MSC_VER)
            *(volatile uint64_t*)&region->reached[index] = 0;
#else
            __atomic_store_n(&region->reached[index], 0, __ATOMIC_RELAXED);
#endif
            kqvm_frozen_enter_pages(region, start, pages, (uint32_t)index + 1u);
            region->opened_since_cycle += pages;
            region->live_bytes += pages;
            *out_index = index;
        } else if (at != 0 && !fresh) {
            /* not committed: the range stays free */
            if (region->free_range_count < region->free_range_capacity) {
                region->free_ranges[region->free_range_count].start = at;
                region->free_ranges[region->free_range_count].size = pages;
                region->free_range_count++;
            }
        }
    }
    pal_mutex_unlock(region->mutex);
    return start;
}

uint64_t kqvm_frozen_block_open(kqvm_frozen_region_t* region, size_t bytes, size_t* out_index) {
    return kqvm_frozen_block_open_as(region, bytes, out_index, 0, NULL);
}

uint64_t kqvm_frozen_block_open_remote(kqvm_frozen_region_t* region, size_t bytes, size_t* out_index, int* share_full) {
    return kqvm_frozen_block_open_as(region, bytes, out_index, 1, share_full);
}

int kqvm_frozen_block_seal(kqvm_frozen_region_t* region, size_t index) {
    int ok = 0;
    pal_mutex_lock(region->mutex);
    if (index < region->block_count) {
        kqvm_frozen_block_t* b = &region->blocks[index];
        ok = b->sealed || pal_mem_protect(region->buf, (size_t)b->start, (size_t)b->size, 0);
        if (ok) {
            b->sealed = 1;
        }
    }
    pal_mutex_unlock(region->mutex);
    return ok;
}
