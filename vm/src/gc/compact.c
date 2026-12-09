/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "kqvm/reflect_boxes.h"
#include "kqvm/actor.h"
#include "kqvm/compact.h"
#include "kqvm/cpu.h"
#include "kqvm/debug.h"
#include "kqvm/dynlib.h"
#include "kqvm/gc.h"
#include "kqvm/profile.h"
#include "kqvm/map_layout.h"
#include "kqvm/memory.h"
#include "kqvm/rtti.h"

/* ---- PLAN -------------------------------------------------------
 * See include/kqvm/compact.h for the design. */

void kqvm_compact_plan_init(kqvm_compact_plan_t* plan) {
    memset(plan, 0, sizeof(*plan));
}

void kqvm_compact_plan_free(kqvm_compact_plan_t* plan) {
    free(plan->entries);
    free(plan->page_first);
    memset(plan, 0, sizeof(*plan));
}

static int kqvm_compact_plan_push(kqvm_compact_plan_t* plan, uint64_t header, uint32_t block_size) {
    if (plan->count == plan->capacity) {
        size_t next = plan->capacity == 0 ? 256 : plan->capacity * 2;
        kqvm_compact_entry_t* grown = (kqvm_compact_entry_t*)realloc(plan->entries, next * sizeof(*grown));
        if (grown == NULL) {
            plan->failed = 1;
            return 0;
        }
        plan->entries = grown;
        plan->capacity = next;
    }
    kqvm_compact_entry_t* e = &plan->entries[plan->count++];
    e->old_header = header;
    e->new_header = header;
    e->block_size = block_size;
    e->pinned = 0;
    e->is_buffer = 0;
    return 1;
}

/* The page index of kqvm_compact_plan_find. Every reference the patch pass
 * rewrites, and every word the pin pass pins, is looked up in the plan: a binary search over all
 * its entries -- 500 000 for 80 000 live items, 12 MiB, about 19 probes and as many cache misses --
 * made 31 of the 55 ms of such a compaction. The block holding an address in page p starts at or
 * after page_first[p] and at or before page_first[p + 1]: the search covers that span, a few
 * entries. 4 bytes per 4 KiB of heap. Without host memory for it, the whole table is searched. */
#define KQVM_COMPACT_PAGE_SHIFT 12

static void kqvm_compact_plan_index(kqvm_compact_plan_t* plan, uint64_t lo, uint64_t hi) {
    free(plan->page_first);
    plan->page_first = NULL;
    plan->page_count = 0;
    if (plan->count == 0 || hi <= lo || plan->count > UINT32_MAX) {
        return;
    }
    size_t pages = (size_t)((hi - lo - 1) >> KQVM_COMPACT_PAGE_SHIFT) + 1;
    uint32_t* first = (uint32_t*)malloc(pages * sizeof(*first));
    if (first == NULL) {
        return;
    }
    size_t i = 0;
    for (size_t p = 0; p < pages; p++) {
        uint64_t start = lo + ((uint64_t)p << KQVM_COMPACT_PAGE_SHIFT);
        while (i + 1 < plan->count && plan->entries[i + 1].old_header <= start) {
            i++;
        }
        first[p] = (uint32_t)i;
    }
    plan->page_first = first;
    plan->page_count = pages;
    plan->page_lo = lo;
}

int kqvm_compact_plan_collect(kqvm_mem_t* mem, kqvm_compact_plan_t* plan) {
    size_t cursor = mem->heap_base;
    size_t end = mem->heap_base + mem->heap_used;
    while (cursor < end) {
        const kqvm_obj_header_t* h = (const kqvm_obj_header_t*)(mem->buf + cursor);
        if (h->block_size == 0 || cursor + h->block_size > end) {
            break; /* corrupt/zero-size guard, as every heap walk has */
        }
        if (h->type_id != KQVM_HEAP_FREE_TYPE_ID && !kqvm_compact_plan_push(plan, cursor, h->block_size)) {
            return 0;
        }
        cursor += h->block_size;
    }
    plan->new_heap_used = mem->heap_used;
    kqvm_compact_plan_index(plan, mem->heap_base, end);
    return 1;
}

kqvm_compact_entry_t* kqvm_compact_plan_find(const kqvm_compact_plan_t* plan, uint64_t addr) {
    size_t lo = 0, hi = plan->count;
    if (plan->page_first != NULL) {
        if (addr < plan->page_lo) {
            return NULL; /* a global, a stack slot, the pool: below every block */
        }
        uint64_t page = (addr - plan->page_lo) >> KQVM_COMPACT_PAGE_SHIFT;
        if (page >= plan->page_count) {
            return NULL; /* past the last block: a code address, a host pointer */
        }
        lo = plan->page_first[page];
        hi = page + 1 < plan->page_count ? (size_t)plan->page_first[page + 1] + 1 : plan->count;
    }
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        const kqvm_compact_entry_t* e = &plan->entries[mid];
        if (addr < e->old_header) {
            hi = mid;
        } else if (addr >= e->old_header + e->block_size) {
            lo = mid + 1;
        } else {
            return (kqvm_compact_entry_t*)e;
        }
    }
    return NULL;
}

int kqvm_compact_pin_address(kqvm_compact_plan_t* plan, uint64_t addr) {
    kqvm_compact_entry_t* e = kqvm_compact_plan_find(plan, addr);
    if (e == NULL) {
        return 0;
    }
    if (!e->pinned) {
        e->pinned = 1;
        plan->pinned++;
    }
    return 1;
}

/* Pins the block holding `addr` and charges a NEW pin to `counter`. */
static void kqvm_compact_pin_counted(kqvm_compact_plan_t* plan, uint64_t addr, size_t* counter) {
    size_t before = plan->pinned;
    kqvm_compact_pin_address(plan, addr);
    if (plan->pinned != before) {
        (*counter)++;
    }
}

/* Every 8-byte word of [base, base+len), at every `stride` offset. */
static void kqvm_compact_pin_words(kqvm_compact_plan_t* plan, const uint8_t* base, size_t len, size_t stride,
                                  size_t* counter) {
    if (len < sizeof(uint64_t)) {
        return;
    }
    for (size_t off = 0; off + sizeof(uint64_t) <= len; off += stride) {
        uint64_t word;
        memcpy(&word, base + off, sizeof(word));
        kqvm_compact_pin_counted(plan, word, counter);
    }
}

void kqvm_compact_plan_layout(kqvm_mem_t* mem, kqvm_compact_plan_t* plan) {
    uint64_t cursor = mem->heap_base;
    plan->moved = 0;
    plan->bytes_moved = 0;
    for (size_t i = 0; i < plan->count; i++) {
        kqvm_compact_entry_t* e = &plan->entries[i];
        if (e->pinned) {
            /* Whatever lies between the cursor and a pinned block is free
             * blocks only, each >= KQVM_HEAP_MIN_BLOCK_SIZE: the gap can be
             * made one free block again. */
            assert(cursor <= e->old_header);
            assert(e->old_header - cursor == 0 || e->old_header - cursor >= KQVM_HEAP_MIN_BLOCK_SIZE);
            e->new_header = e->old_header;
        } else {
            e->new_header = cursor;
            if (e->new_header != e->old_header) {
                plan->moved++;
                plan->bytes_moved += e->block_size;
            }
        }
        cursor = e->new_header + e->block_size;
    }
    plan->new_heap_used = (size_t)(cursor - mem->heap_base);
}

uint64_t kqvm_compact_translate(const kqvm_compact_plan_t* plan, uint64_t addr) {
    const kqvm_compact_entry_t* e = kqvm_compact_plan_find(plan, addr);
    if (e == NULL || e->new_header == e->old_header) {
        return addr;
    }
    return addr - e->old_header + e->new_header;
}


/* ---- The heap walk shared by the pin pass and PATCH --------------------------
 *
 * Visits every reference slot of every live block, in place, by the same
 * layout rules as the tracer (src/gc/trace.c): struct/tuple fields 4-byte
 * aligned at kqvm_rtti_field_storage_size, class parents before own fields
 * after the 8-byte vtable slot, array elements at elem_size, a variant's
 * active arm after its 4-byte tag, value composites walked inline. Each slot
 * is classified; the pin pass pins AMBIGUOUS targets, PATCH rewrites
 * PRECISE ones. Nothing here allocates. */

typedef enum { KQVM_SLOT_NONE, KQVM_SLOT_PRECISE, KQVM_SLOT_AMBIGUOUS } kqvm_slot_kind_t;

typedef struct {
    kqvm_cpu_t* cpu;
    kqvm_compact_plan_t* plan;
    int patch;
    size_t* counter;           /* the pin pass: which plan counter a pin from this walk charges */
    kqvm_type_id_t slot_type;   /* the static type of the slot being visited (the report's histogram) */
    kqvm_type_id_t map_ptr;     /* the `__koloq_map_ptr` typedef: always a map header or 0 */
    kqvm_type_id_t map_header;
    kqvm_type_id_t map_buckets;
} kqvm_walk_t;

static void kqvm_walk_field(kqvm_walk_t* w, kqvm_type_id_t type_id, uint64_t addr, int depth);

/* A reference-kind type, as the kind of slot it makes. */
static kqvm_slot_kind_t kqvm_walk_classify(const kqvm_walk_t* w, kqvm_type_id_t type_id) {
    const kqvm_rtti_table_t* rtti = w->cpu->rtti;
    for (int hops = 0; hops < 16; hops++) {
        if (type_id == KQVM_TYPE_STRING) {
            return KQVM_SLOT_PRECISE;
        }
        if (type_id < KQVM_USER_TYPE_ID_START) {
            /* `address` is precise: a heap address, interior
             * or not, follows its block (kqvm_compact_translate); a stack or
             * global address lies below or above every block; a code address
             * carries KQVM_CODE_MAIN_BIT/KQVM_CODE_LIB_BIT and a host pointer
             * (FFI) its high bits -- none of them inside the plan. Until then
             * every `address` slot pinned: 134 blocks on the corpus, under
             * kqvm_compactstress, all of them map values and funcobj
             * environments. */
            return (type_id == KQVM_TYPE_ADDRESS || type_id == KQVM_TYPE_INTERIOR || type_id == KQVM_TYPE_OBJREF)
                       ? KQVM_SLOT_PRECISE : KQVM_SLOT_NONE;
        }
        if (w->map_ptr != 0 && type_id == w->map_ptr) {
            return KQVM_SLOT_PRECISE;
        }
        const kqvm_type_desc_t* desc = kqvm_rtti_get(rtti, type_id);
        if (desc == NULL) {
            return KQVM_SLOT_AMBIGUOUS;
        }
        switch (desc->kind) {
            case KQVM_TDK_TYPEDEF:
                if (desc->parent_count == 0) {
                    return KQVM_SLOT_AMBIGUOUS;
                }
                type_id = desc->parent_type_ids[0];
                continue;
            case KQVM_TDK_ARRAY:
                return KQVM_SLOT_PRECISE;
            case KQVM_TDK_CLASS:
                /* an actor-typed field holds an actor id, not an address */
                return desc->is_actor ? KQVM_SLOT_NONE : KQVM_SLOT_PRECISE;
            case KQVM_TDK_STRUCT:
            case KQVM_TDK_TUPLE:
            case KQVM_TDK_VARIANT:
                /* inline, walked in place; a record reached by its address
                 * is held as `pointer<tuple>` (no tuple is a reference
                 * by its name) */
                return KQVM_SLOT_NONE;
            case KQVM_TDK_ENUM:
                return KQVM_SLOT_NONE;
            case KQVM_TDK_FUTURE:
                return KQVM_SLOT_NONE; /* a correlation id, never an address */
            case KQVM_TDK_FUNCTION:
                /* a function value is the handle of its funcobj record (a heap
                 * object of its own): a heap address or 0, never a code address --
                 * the code lives in the record's own int64 word */
                return KQVM_SLOT_PRECISE;
            case KQVM_TDK_POINTER:
                /* a pointer value is an address (CAST reads it as one): a cell
                 * or an object, an interior field, a stack or global address --
                 * each of which kqvm_compact_translate handles */
                return KQVM_SLOT_PRECISE;
            default:
                return KQVM_SLOT_AMBIGUOUS; /* unknown */
        }
    }
    return KQVM_SLOT_AMBIGUOUS;
}

static void kqvm_walk_slot(kqvm_walk_t* w, uint64_t slot_addr, kqvm_slot_kind_t kind) {
    if (kind == KQVM_SLOT_NONE) {
        return;
    }
    uint8_t* p = w->cpu->mem->buf + slot_addr;
    uint64_t value;
    memcpy(&value, p, sizeof(value));
    if (!w->patch) {
        if (kind == KQVM_SLOT_AMBIGUOUS) {
            size_t before = w->plan->pinned;
            kqvm_compact_pin_counted(w->plan, value, w->counter);
            if (w->plan->pinned != before && w->counter == &w->plan->pins_heap_ambiguous) {
                for (size_t k = 0; k < 8; k++) {
                    if (w->plan->ambiguous_types[k].pins == 0 || w->plan->ambiguous_types[k].type_id == w->slot_type) {
                        w->plan->ambiguous_types[k].type_id = w->slot_type;
                        w->plan->ambiguous_types[k].pins++;
                        break;
                    }
                }
            }
        }
        return;
    }
    if (kind == KQVM_SLOT_PRECISE) {
        uint64_t moved = kqvm_compact_translate(w->plan, value);
        if (moved != value) {
            memcpy(p, &moved, sizeof(moved));
            w->plan->rewritten++;
        }
    }
}

static void kqvm_walk_struct(kqvm_walk_t* w, const kqvm_type_desc_t* desc, uint64_t addr, int depth) {
    uint32_t current = 0;
    for (uint32_t i = 0; i < desc->field_count; i++) {
        current = (current + 3u) & ~3u;
        kqvm_type_id_t field_type = desc->fields[i].type_id;
        kqvm_walk_field(w, field_type, addr + current, depth);
        current += kqvm_rtti_field_storage_size(w->cpu->rtti, field_type);
    }
}

static void kqvm_walk_variant(kqvm_walk_t* w, kqvm_type_id_t variant_id, uint64_t addr, int depth) {
    uint32_t tag;
    memcpy(&tag, w->cpu->mem->buf + addr, sizeof(tag));
    kqvm_type_id_t arm;
    /* a variant named by a typedef (a sum type, `typedef Node variant<...>`): its arms are the
     * variant's, as the tracer finds them -- the typedef has none */
    variant_id = kqvm_rtti_true_type_id(w->cpu->rtti, variant_id);
    if (tag != 0 && kqvm_rtti_variant_type_by_tag(w->cpu->rtti, variant_id, tag, &arm)) {
        kqvm_walk_field(w, arm, addr + sizeof(uint32_t), depth);
    }
}

/* A value composite's own content, in place: a STRUCT/TUPLE/VARIANT held
 * inline in a field, an array element or a variant payload. */
static void kqvm_walk_inline(kqvm_walk_t* w, kqvm_type_id_t type_id, uint64_t addr, int depth) {
    if (depth > 64) {
        return;
    }
    const kqvm_type_desc_t* desc = kqvm_rtti_get_true(w->cpu->rtti, type_id);
    if (desc == NULL) {
        return;
    }
    if (desc->kind == KQVM_TDK_STRUCT || desc->kind == KQVM_TDK_TUPLE) {
        kqvm_walk_struct(w, desc, addr, depth + 1);
    } else if (desc->kind == KQVM_TDK_VARIANT) {
        kqvm_walk_variant(w, type_id, addr, depth + 1);
    }
}

static void kqvm_walk_field(kqvm_walk_t* w, kqvm_type_id_t type_id, uint64_t addr, int depth) {
    if (type_id >= KQVM_USER_TYPE_ID_START && kqvm_rtti_is_value_composite(w->cpu->rtti, type_id)) {
        kqvm_walk_inline(w, type_id, addr, depth);
        return;
    }
    if (!kqvm_rtti_is_reference_field(w->cpu->rtti, type_id)) {
        return;
    }
    w->slot_type = type_id;
    kqvm_walk_slot(w, addr, kqvm_walk_classify(w, type_id));
}

static void kqvm_walk_class_fields_from(kqvm_walk_t* w, kqvm_type_id_t class_id, uint64_t obj, uint32_t* current,
                                        int depth) {
    const kqvm_type_desc_t* desc = kqvm_rtti_get(w->cpu->rtti, class_id);
    if (desc == NULL || desc->kind != KQVM_TDK_CLASS || depth > 64) {
        return;
    }
    int later = 0;
    for (uint32_t i = 0; i < desc->parent_count; i++) {
        const kqvm_type_desc_t* pd = kqvm_rtti_get(w->cpu->rtti, desc->parent_type_ids[i]);
        if (pd == NULL || pd->kind != KQVM_TDK_CLASS) {
            continue;
        }
        if (later) { /* the hidden word of a later parent (kqvm_rtti_place_parent): not a reference */
            *current = ((*current + 7u) & ~7u) + 8u;
        }
        kqvm_walk_class_fields_from(w, desc->parent_type_ids[i], obj, current, depth + 1);
        later = 1;
    }
    for (uint32_t i = 0; i < desc->field_count; i++) {
        *current = (*current + 3u) & ~3u;
        kqvm_type_id_t field_type = desc->fields[i].type_id;
        kqvm_walk_field(w, field_type, obj + *current, depth);
        *current += kqvm_rtti_field_storage_size(w->cpu->rtti, field_type);
    }
}

static void kqvm_walk_class(kqvm_walk_t* w, kqvm_type_id_t class_id, uint64_t addr) {
    kqvm_walk_slot(w, addr, KQVM_SLOT_PRECISE); /* the vtable, offset 0 */
    uint32_t current = 8;
    kqvm_walk_class_fields_from(w, class_id, addr, &current, 0);
}

static void kqvm_walk_map_entry(kqvm_walk_t* w, uint64_t addr);

static void kqvm_walk_array(kqvm_walk_t* w, uint64_t addr) {
    kqvm_array_header_view_t view;
    if (!kqvm_rtti_array_read_header(w->cpu->rtti, w->cpu->mem->buf, addr, &view)) {
        return;
    }
    kqvm_mem_t* mem = w->cpu->mem;
    uint64_t heap_end = mem->heap_base + mem->heap_used;
    if (view.elem_size != 0) {
        int links = view.array_type == w->map_buckets && w->map_buckets != 0;
        size_t stride = links ? KQVM_MAP_ENTRY_SIZE : view.elem_size;   /* a map's slots: its own stride */
        for (uint32_t i = 0; i < view.size; i++) {
            uint64_t elem = view.elements_off + (uint64_t)i * stride;
            if (elem < mem->heap_base || elem + stride > heap_end) {
                break; /* corrupt size guard, as the tracer */
            }
            if (links) {
                kqvm_walk_map_entry(w, elem); /* a map's slot, by its own rules (map_layout.h) */
            } else {
                kqvm_walk_field(w, view.element_type, elem, 0);
            }
        }
    }
    if (view.is_indirect) {
        /* The element pointer: the block's own interior when the elements
         * are inline, else the separate buffer. Read into `view` above, so
         * rewriting it last changes nothing for this walk. */
        kqvm_walk_slot(w, addr + KQVM_ARR_OFF_ELEMENTS_PTR, KQVM_SLOT_PRECISE);
    }
}

/* A map slot (map_layout.h): nothing when `meta` says it is empty; `key` a
 * string or 0, `value` a reference only when `val_kind` says so. */
static void kqvm_walk_map_entry(kqvm_walk_t* w, uint64_t addr) {
    uint32_t meta;
    memcpy(&meta, w->cpu->mem->buf + addr + KQVM_MAP_ENTRY_OFF_META, sizeof(meta));
    if (meta == 0) {
        return;
    }
    uint32_t key_kind, val_kind;
    memcpy(&key_kind, w->cpu->mem->buf + addr + KQVM_MAP_ENTRY_OFF_KEY_KIND, sizeof(key_kind));
    memcpy(&val_kind, w->cpu->mem->buf + addr + KQVM_MAP_ENTRY_OFF_VAL_KIND, sizeof(val_kind));
    /* the key: a string, or the integer itself */
    kqvm_walk_slot(w, addr + KQVM_MAP_ENTRY_OFF_KEY, key_kind == KQVM_TYPE_STRING ? KQVM_SLOT_PRECISE : KQVM_SLOT_NONE);
    kqvm_type_id_t vk = (kqvm_type_id_t)val_kind;
    kqvm_slot_kind_t kind;
    if (vk >= KQVM_USER_TYPE_ID_START && kqvm_rtti_is_value_composite(w->cpu->rtti, vk)) {
        kind = KQVM_SLOT_PRECISE; /* a value composite is held boxed */
    } else if (vk >= KQVM_USER_TYPE_ID_START && !kqvm_rtti_is_reference_field(w->cpu->rtti, vk)) {
        kind = KQVM_SLOT_NONE; /* an enum, held as its number */
    } else {
        kind = kqvm_walk_classify(w, vk);
    }
    w->slot_type = vk;
    kqvm_walk_slot(w, addr + KQVM_MAP_ENTRY_OFF_VALUE, kind);
}

static void kqvm_walk_block(kqvm_walk_t* w, const kqvm_compact_entry_t* e) {
    kqvm_mem_t* mem = w->cpu->mem;
    const kqvm_obj_header_t* h = (const kqvm_obj_header_t*)(mem->buf + e->old_header);
    uint64_t payload = e->old_header + sizeof(kqvm_obj_header_t);
    kqvm_type_id_t type_id = (kqvm_type_id_t)h->type_id; /* the header widens it to 32 bits */

    if (type_id == KQVM_TYPE_STR_VALUE) {
        return; /* bytes */
    }
    if (w->map_header != 0 && type_id == w->map_header) {
        kqvm_walk_slot(w, payload + KQVM_MAP_OFF_BUCKETS, KQVM_SLOT_PRECISE);
        kqvm_walk_slot(w, payload + KQVM_MAP_OFF_INDEX, KQVM_SLOT_PRECISE);
        return;
    }
    const kqvm_type_desc_t* desc = type_id >= KQVM_USER_TYPE_ID_START ? kqvm_rtti_get(w->cpu->rtti, type_id) : NULL;
    for (int hops = 0; desc != NULL && desc->kind == KQVM_TDK_TYPEDEF && hops < 16; hops++) {
        type_id = desc->parent_count > 0 ? desc->parent_type_ids[0] : 0;
        desc = type_id >= KQVM_USER_TYPE_ID_START ? kqvm_rtti_get(w->cpu->rtti, type_id) : NULL;
    }
    if (desc != NULL) {
        switch (desc->kind) {
            case KQVM_TDK_STRUCT:
            case KQVM_TDK_TUPLE:
                kqvm_walk_struct(w, desc, payload, 0);
                return;
            case KQVM_TDK_VARIANT:
                kqvm_walk_variant(w, type_id, payload, 0);
                return;
            case KQVM_TDK_CLASS:
                kqvm_walk_class(w, type_id, payload);
                return;
            case KQVM_TDK_ARRAY:
                kqvm_walk_array(w, payload);
                return;
            case KQVM_TDK_ENUM:
                return;
            default:
                break;
        }
    }
    /* A block the tracer never walks -- a primitive-typed box, a future,
     * an unknown type: whatever its words point into must not move, since
     * nothing can rewrite them. A vtable (the only ADDRESS-typed block,
     * kqvm_cpu_get_or_build_vtable) holds code offsets only: nothing to
     * pin through. */
    if (!w->patch && type_id != KQVM_TYPE_ADDRESS) {
        size_t before = w->plan->pins_untyped_block;
        kqvm_compact_pin_words(w->plan, mem->buf + payload, h->payload_size, 1, &w->plan->pins_untyped_block);
        if (w->plan->pins_untyped_block != before) {
            kqvm_compact_plan_t* plan = w->plan;
            for (size_t k = 0; k < 8; k++) {
                if (plan->untyped_types[k].pins == 0 || plan->untyped_types[k].type_id == h->type_id) {
                    plan->untyped_types[k].type_id = h->type_id;
                    plan->untyped_types[k].pins += (uint32_t)(plan->pins_untyped_block - before);
                    break;
                }
            }
        }
    }
}

static void kqvm_walk_init(kqvm_walk_t* w, kqvm_cpu_t* cpu, kqvm_compact_plan_t* plan, int patch) {
    memset(w, 0, sizeof(*w));
    w->cpu = cpu;
    w->plan = plan;
    w->patch = patch;
    w->counter = &plan->pins_heap_ambiguous;
    if (cpu->rtti != NULL && kqvm_map_types(cpu)) {
        w->map_header = cpu->map_type_header;
        w->map_buckets = cpu->map_type_buckets;
        w->map_ptr = kqvm_rtti_find_type_by_name(cpu->rtti, "__koloq_map_ptr");
    }
}

/* ---- The roots: pinned only when nameless, rewritten otherwise -------------
 *
 * The same visitor serves the pin pass (patch == 0) and the patch pass
 * (patch == 1), as the heap walk above does. A root value is classified by
 * its own type: the kinds kqvm_walk_classify calls PRECISE are translated;
 * `address` too, since a root holds only what the VM wrote there (a stack
 * or global address, outside the plan; a heap address, interior or not,
 * which kqvm_compact_translate moves with its block; a host pointer from
 * the FFI, far outside the heap), and a pointer cell likewise; an inline
 * composite is walked in place by kqvm_walk_inline. A future, an actor
 * reference, a function value, an enum and every other primitive hold no
 * heap address and are left alone. Only a value whose type the table does
 * not know pins. */

static kqvm_slot_kind_t kqvm_root_classify(const kqvm_walk_t* w, kqvm_type_id_t type_id) {
    const kqvm_rtti_table_t* rtti = w->cpu->rtti;
    for (int hops = 0; hops < 16; hops++) {
        if (type_id < KQVM_USER_TYPE_ID_START) {
            return (type_id == KQVM_TYPE_STRING || type_id == KQVM_TYPE_ADDRESS || type_id == KQVM_TYPE_INTERIOR ||
                    type_id == KQVM_TYPE_OBJREF)
                       ? KQVM_SLOT_PRECISE : KQVM_SLOT_NONE; /* an interior address moves with its block */
        }
        const kqvm_type_desc_t* desc = kqvm_rtti_get(rtti, type_id);
        if (desc == NULL) {
            return KQVM_SLOT_AMBIGUOUS;
        }
        switch (desc->kind) {
            case KQVM_TDK_TYPEDEF:
                if (desc->parent_count == 0) {
                    return KQVM_SLOT_AMBIGUOUS;
                }
                type_id = desc->parent_type_ids[0];
                continue;
            case KQVM_TDK_ARRAY:
            case KQVM_TDK_POINTER:
            case KQVM_TDK_FUNCTION: /* the handle of a funcobj record, as in kqvm_walk_classify */
                return KQVM_SLOT_PRECISE;
            case KQVM_TDK_CLASS:
                return desc->is_actor ? KQVM_SLOT_NONE : KQVM_SLOT_PRECISE;
            case KQVM_TDK_FUTURE:
            case KQVM_TDK_ENUM:
                return KQVM_SLOT_NONE;
            case KQVM_TDK_STRUCT:
            case KQVM_TDK_TUPLE:
            case KQVM_TDK_VARIANT:
                return KQVM_SLOT_NONE; /* inline: walked in place */
            default:
                return KQVM_SLOT_AMBIGUOUS;
        }
    }
    return KQVM_SLOT_AMBIGUOUS;
}

/* One root value in memory (a stack cell or slot, a global): a composite in
 * place, a reference by its kind. */
static void kqvm_root_value_at(kqvm_walk_t* w, kqvm_type_id_t type_id, uint64_t value_addr) {
    if (type_id >= KQVM_USER_TYPE_ID_START && kqvm_rtti_is_value_composite(w->cpu->rtti, type_id)) {
        kqvm_walk_inline(w, type_id, value_addr, 0);
        return;
    }
    kqvm_walk_slot(w, value_addr, kqvm_root_classify(w, type_id));
}

/* One root value held in C (a register, a C field of the CPU): a composite
 * tag means a standalone heap copy, a reference like any other. */
static void kqvm_root_value_in_c(kqvm_walk_t* w, kqvm_val_t* v) {
    kqvm_slot_kind_t kind;
    if (v->tag >= KQVM_USER_TYPE_ID_START && kqvm_rtti_is_value_composite(w->cpu->rtti, v->tag)) {
        kind = KQVM_SLOT_PRECISE;
    } else {
        kind = kqvm_root_classify(w, v->tag);
    }
    if (kind == KQVM_SLOT_NONE) {
        return;
    }
    if (!w->patch) {
        if (kind == KQVM_SLOT_AMBIGUOUS) {
            kqvm_compact_pin_counted(w->plan, v->as.u64, w->counter);
        }
        return;
    }
    if (kind == KQVM_SLOT_PRECISE) {
        uint64_t moved = kqvm_compact_translate(w->plan, v->as.u64);
        if (moved != v->as.u64) {
            v->as.u64 = moved;
            w->plan->rewritten++;
        }
    }
}

/* A heap address the CPU keeps in C: an object start by construction. */
static void kqvm_root_c_address(kqvm_walk_t* w, uint64_t* addr) {
    if (!w->patch || *addr == 0) {
        return;
    }
    uint64_t moved = kqvm_compact_translate(w->plan, *addr);
    if (moved != *addr) {
        *addr = moved;
        w->plan->rewritten++;
    }
}

/* A value `lang.reflect` boxed (reflect_boxes.h): its address follows the compaction. */
static void kqvm_root_box(uint64_t* addr, void* ctx) {
    kqvm_root_c_address((kqvm_walk_t*)ctx, addr);
}

/* The pin pass of an in-instruction compaction: the instruction may hold
 * any value of the innermost frame in a C local, so each is pinned by
 * value -- an inline composite by every aligned word of it. */
static void kqvm_root_pin_live(kqvm_walk_t* w, kqvm_type_id_t type_id, uint64_t value_addr) {
    kqvm_mem_t* mem = w->cpu->mem;
    size_t width = 8;
    if (type_id >= KQVM_USER_TYPE_ID_START && kqvm_rtti_is_value_composite(w->cpu->rtti, type_id)) {
        width = kqvm_rtti_type_size(w->cpu->rtti, type_id);
    } else if (type_id < KQVM_USER_TYPE_ID_START) {
        width = kqvm_primitive_size(type_id);
    }
    if (width < 8 || value_addr + width > (uint64_t)mem->stack_top) {
        return; /* a short primitive holds no address */
    }
    kqvm_compact_pin_words(w->plan, mem->buf + value_addr, width, 4, &w->plan->pins_live_frame);
}

typedef struct kqvm_root_stack_ctx {
    kqvm_walk_t* w;
    uint64_t live_bound; /* pin every value below it (the innermost frame), 0 to pin none */
} kqvm_root_stack_ctx_t;

static void kqvm_root_stack_sink(kqvm_cpu_t* cpu, kqvm_type_id_t type_id, uint64_t value_addr, void* ctx) {
    (void)cpu;
    kqvm_root_stack_ctx_t* c = (kqvm_root_stack_ctx_t*)ctx;
    if (c->live_bound != 0 && value_addr < c->live_bound) {
        kqvm_root_pin_live(c->w, type_id, value_addr);
        return;
    }
    kqvm_root_value_at(c->w, type_id, value_addr);
}

/* The root's globals, by the RTTI tables (the program's and every loaded
 * library's). An actor's compaction skips them: they are the root heap's. */
static void kqvm_root_globals(kqvm_walk_t* w) {
    kqvm_cpu_t* cpu = w->cpu;
    kqvm_mem_t* mem = cpu->mem;
    if (cpu->rtti == NULL || (mem->globals != NULL && mem->globals->buf != mem->buf)) {
        return;
    }
    for (size_t i = 0; i < cpu->rtti->global_count; i++) {
        const kqvm_global_desc_t* g = &cpu->rtti->globals[i];
        kqvm_root_value_at(w, g->type_id, g->address);
    }
    if (cpu->dynlibs != NULL) {
        kqvm_dynlib_lock(cpu->dynlibs);
        for (size_t l = 0; l < cpu->dynlibs->lib_count; l++) {
            const kqvm_rtti_table_t* lrtti = &cpu->dynlibs->libs[l]->rtti;
            for (size_t i = 0; i < lrtti->global_count; i++) {
                if (kqvm_dynlib_global_shared(cpu->dynlibs->libs[l], i)) {
                    continue;
                }
                const kqvm_global_desc_t* g = &lrtti->globals[i];
                kqvm_root_value_at(w, g->type_id, g->address);
            }
        }
        kqvm_dynlib_unlock(cpu->dynlibs);
    }
}

static void kqvm_compact_visit_roots(kqvm_cpu_t* cpu, kqvm_compact_plan_t* plan, int patch) {
    kqvm_mem_t* mem = cpu->mem;
    kqvm_walk_t w;
    kqvm_walk_init(&w, cpu, plan, patch);
    w.counter = &plan->pins_roots_unknown;

    /* Entered from inside an instruction (an allocation under
     * alloc_may_compact exhausted the heap): the instruction's C locals may
     * hold any register and any value of the innermost frame -- pinned, in
     * the pin pass; the patch pass then leaves them where they are. */
    int live = !patch && cpu->alloc_may_compact > 0;

    /* Registers by their tag. FP/SP are stack addresses. */
    for (uint32_t i = 0; i < KQVM_REG_COUNT; i++) {
        if (i == KQVM_REG_FP || i == KQVM_REG_SP) {
            continue;
        }
        if (live) {
            kqvm_compact_pin_counted(plan, cpu->r[i].as.u64, &plan->pins_live_frame);
            continue;
        }
        kqvm_root_value_in_c(&w, &cpu->r[i]);
    }

    /* The stack by its own description. A stack the walk cannot read is
     * pinned word by word, conservatively, and counted. */
    kqvm_root_stack_ctx_t sctx = { &w, live ? cpu->r[KQVM_REG_FP].as.u64 + 24 : 0 };
    if (live && (sctx.live_bound > (uint64_t)mem->stack_top || cpu->r[KQVM_REG_FP].as.u64 == 0)) {
        sctx.live_bound = (uint64_t)mem->stack_top; /* no frame: everything pushed is the instruction's */
    }
    if (!kqvm_gc_walk_stack(cpu, kqvm_root_stack_sink, &sctx)) {
        plan->stack_walk_failed = 1;
        if (!patch) {
            uint64_t sp = cpu->r[KQVM_REG_SP].as.u64;
            if (sp < mem->stack_top) {
                kqvm_compact_pin_words(plan, mem->buf + sp, (size_t)(mem->stack_top - sp), 2, &plan->pins_stack_fallback);
            }
        }
    }

    kqvm_root_globals(&w);

    /* Heap addresses the CPU keeps in C. */
    for (size_t i = 0; i < cpu->vtable_cache_count; i++) {
        kqvm_root_c_address(&w, &cpu->vtable_cache_addr[i]);
    }
    for (size_t i = 0; i < sizeof(cpu->vtable_index_addr) / sizeof(cpu->vtable_index_addr[0]); i++) {
        if (cpu->vtable_index_class[i] != 0) {
            kqvm_root_c_address(&w, &cpu->vtable_index_addr[i]);
        }
    }
    for (size_t i = 0; i < cpu->native_root_count; i++) {
        kqvm_root_c_address(&w, &cpu->native_roots[i]);
    }
    kqvm_reflect_box_each(cpu->mem, kqvm_root_box, &w);
    kqvm_root_c_address(&w, &cpu->last_uncaught_exc_addr);
    for (uint32_t i = 0; i < cpu->resume_rebuilt_count; i++) {
        kqvm_root_c_address(&w, &cpu->resume_rebuilt[i]);
    }
    kqvm_root_value_in_c(&w, &cpu->pending_wait_native_value);
    if (cpu->self_actor != NULL && cpu->mem == &cpu->self_actor->mem) {
        kqvm_root_c_address(&w, &cpu->self_actor->instance_addr);
    }

#if KQVM_ENABLE_DEBUG
    /* An object a data breakpoint watches: its address is in the client's
     * hands (dataId), which nothing here could rewrite. */
    if (!patch) {
        uint64_t pins[64];
        size_t n = kqvm_debug_gc_pins(mem, pins, sizeof(pins) / sizeof(pins[0]));
        for (size_t i = 0; i < n; i++) {
            kqvm_compact_pin_counted(plan, pins[i], &plan->pins_debugger);
        }
    }
#endif
}

void kqvm_compact_pin_roots(kqvm_cpu_t* cpu, kqvm_compact_plan_t* plan) {
    kqvm_compact_visit_roots(cpu, plan, 0);
}

void kqvm_compact_patch_roots(kqvm_cpu_t* cpu, kqvm_compact_plan_t* plan) {
    kqvm_compact_visit_roots(cpu, plan, 1);
}

/* Flags every INDIRECT array's separate element buffer: its header carries
 * the ELEMENT type, not a description of the block, so it is walked through
 * its array and never as a block of its own. */
static void kqvm_compact_flag_buffers(kqvm_cpu_t* cpu, kqvm_compact_plan_t* plan) {
    kqvm_mem_t* mem = cpu->mem;
    for (size_t i = 0; i < plan->count; i++) {
        const kqvm_compact_entry_t* e = &plan->entries[i];
        const kqvm_obj_header_t* h = (const kqvm_obj_header_t*)(mem->buf + e->old_header);
        const kqvm_type_desc_t* desc = h->type_id >= KQVM_USER_TYPE_ID_START ? kqvm_rtti_get_true(cpu->rtti, (kqvm_type_id_t)h->type_id) : NULL;
        if (desc == NULL || desc->kind != KQVM_TDK_ARRAY) {
            continue;
        }
        uint64_t payload = e->old_header + sizeof(kqvm_obj_header_t);
        kqvm_array_header_view_t view;
        if (!kqvm_rtti_array_read_header(cpu->rtti, mem->buf, payload, &view) || !view.is_indirect ||
            view.elements_off == payload + KQVM_ARR_INDIRECT_HEADER_SIZE) {
            continue;
        }
        kqvm_compact_entry_t* buffer = kqvm_compact_plan_find(plan, view.elements_off);
        if (buffer != NULL && buffer->old_header + sizeof(kqvm_obj_header_t) == view.elements_off) {
            buffer->is_buffer = 1;
        }
    }
}

void kqvm_compact_pin_heap(kqvm_cpu_t* cpu, kqvm_compact_plan_t* plan) {
    kqvm_compact_flag_buffers(cpu, plan);
    kqvm_walk_t w;
    kqvm_walk_init(&w, cpu, plan, 0);
    for (size_t i = 0; i < plan->count; i++) {
        if (!plan->entries[i].is_buffer) {
            kqvm_walk_block(&w, &plan->entries[i]);
        }
    }
}

size_t kqvm_compact_patch(kqvm_cpu_t* cpu, kqvm_compact_plan_t* plan) {
    kqvm_walk_t w;
    kqvm_walk_init(&w, cpu, plan, 1);
    plan->rewritten = 0;
    for (size_t i = 0; i < plan->count; i++) {
        if (!plan->entries[i].is_buffer) {
            kqvm_walk_block(&w, &plan->entries[i]);
        }
    }
    return plan->rewritten;
}

/* ---- MOVE -------------------------------------------------------- */

size_t kqvm_compact_move(kqvm_mem_t* mem, kqvm_compact_plan_t* plan) {
    size_t old_end = mem->heap_base + mem->heap_used;
    kqvm_heap_free_lists_init(mem);
    kqvm_heap_starts_reset(mem); /* every block of the plan is laid out again below */
    uint64_t cursor = mem->heap_base;
    for (size_t i = 0; i < plan->count; i++) {
        kqvm_compact_entry_t* e = &plan->entries[i];
        if (e->new_header > cursor) {
            /* In front of a pinned block: only bytes of blocks already moved
             * down, or freed ones. At least KQVM_HEAP_MIN_BLOCK_SIZE (layout). */
            kqvm_heap_add_free_block(mem, (size_t)cursor, (uint32_t)(e->new_header - cursor));
        }
        if (e->new_header != e->old_header) {
            /* header, payload, slack and footer: the whole block */
            memmove(mem->buf + e->new_header, mem->buf + e->old_header, e->block_size);
            KQVM_PROFILE_MOVED(mem, e->old_header, e->new_header);
        }
        kqvm_heap_start_set(mem, (size_t)e->new_header);
        cursor = e->new_header + e->block_size;
    }
    if (cursor < old_end) {
        /* Bump allocation takes this tail as zero (kqvm_heap_alloc). Its whole
         * pages go back to the system, which gives them back zero; the edges,
         * within a page of either end, are zeroed here. */
        size_t len = (size_t)(old_end - cursor);
        size_t edge = 64u * 1024u; /* at least a page on every system */
        if (len <= 2 * edge || pal_mem_discard(mem->buf, (size_t)cursor, len) == 0) {
            memset(mem->buf + cursor, 0, len);
        } else {
            memset(mem->buf + cursor, 0, edge);
            memset(mem->buf + old_end - edge, 0, edge);
        }
    }
    KQVM_HEAP_USED_SET(mem, (size_t)(cursor - mem->heap_base));
    mem->gc.stats.compaction_count++;
#ifdef KQVM_HEAP_VALIDATE
    kqvm_heap_validate(mem, "compact_move", plan->moved);
#endif
    return plan->bytes_moved;
}

/* ---- The whole compaction ----------------------------------------- */

/* KQVM_COMPACT_REPORT=<file>: one line per compaction, appended -- what the
 * plan pinned and why, what moved, the heap before and after. The stress
 * build's way of answering "what still pins on the corpus". */
static void kqvm_compact_report(kqvm_cpu_t* cpu, const kqvm_compact_plan_t* plan, size_t heap_used_before) {
    static char* path = NULL;                     /* read once, kept for the process */
    static int looked = 0;
    if (!looked) {
        path = pal_env_get("KQVM_COMPACT_REPORT");   /* a UTF-8 path, Windows included */
        looked = 1;
    }
    if (path == NULL) {
        return;
    }
    FILE* f = pal_fopen(path, "a");
    if (f == NULL) {
        return;
    }
    fprintf(f, "compact blocks=%zu pinned=%zu unknown=%zu stack_fallback=%zu debugger=%zu heap_ambiguous=%zu untyped=%zu"
               " live_frame=%zu walk_failed=%d moved=%zu rewritten=%zu heap_used %zu -> %zu actor=%d\n",
            plan->count, plan->pinned, plan->pins_roots_unknown, plan->pins_stack_fallback, plan->pins_debugger,
            plan->pins_heap_ambiguous, plan->pins_untyped_block, plan->pins_live_frame, plan->stack_walk_failed, plan->moved,
            plan->rewritten, heap_used_before, cpu->mem->heap_used, cpu->self_actor != NULL && cpu->mem == &cpu->self_actor->mem);
    for (size_t k = 0; k < 8 && plan->untyped_types[k].pins != 0; k++) {
        fprintf(f, "   untyped pins: type %u x%u\n", (unsigned)plan->untyped_types[k].type_id, (unsigned)plan->untyped_types[k].pins);
    }
    for (size_t k = 0; k < 8 && plan->ambiguous_types[k].pins != 0; k++) {
        const kqvm_type_desc_t* d = kqvm_rtti_get(cpu->rtti, plan->ambiguous_types[k].type_id);
        fprintf(f, "   ambiguous pins: type %u kind %d x%u\n", (unsigned)plan->ambiguous_types[k].type_id,
                d != NULL ? (int)d->kind : -1, (unsigned)plan->ambiguous_types[k].pins);
    }
    fclose(f);
}

/* kqvm_gc_final_move's callback: an owner's new offset. */
static uint64_t kqvm_compact_final_move(const void* ctx, uint64_t addr) {
    return kqvm_compact_translate((const kqvm_compact_plan_t*)ctx, addr);
}

static int kqvm_gc_compact_body(kqvm_cpu_t* cpu, size_t* out_objects, size_t* out_bytes) {
    if (out_objects != NULL) {
        *out_objects = 0;
    }
    if (out_bytes != NULL) {
        *out_bytes = 0;
    }
    if (cpu->nested_call_depth > 0 || cpu->gc_suspended) {
        return 0;
    }
    /* The root moves objects that globals hold, and an actor may be copying
     * one of them (runtime.c, kqvm_actor_import_global): the whole compaction runs
     * under the globals lock, which that copy also holds. Address 0 is a
     * global whenever a view is set; an actor's lock call does nothing here,
     * since only the root's heap is reachable from a global. */
    int root_locks = cpu->mem->globals != NULL && cpu->mem->globals->buf == cpu->mem->buf;
    if (root_locks) {
        kqvm_mem_global_lock(cpu->mem, 0);
    }
    kqvm_gc_collect_all(cpu); /* after it, every block still allocated is live */
    kqvm_compact_plan_t plan;
    kqvm_compact_plan_init(&plan);
    if (!kqvm_compact_plan_collect(cpu->mem, &plan)) {
        kqvm_compact_plan_free(&plan);
        if (root_locks) {
            kqvm_mem_global_unlock(cpu->mem, 0);
        }
        return 0; /* out of host memory for the plan: nothing touched */
    }
    kqvm_compact_pin_roots(cpu, &plan);
    kqvm_compact_pin_heap(cpu, &plan);
    kqvm_compact_plan_layout(cpu->mem, &plan);
    kqvm_compact_patch(cpu, &plan);
    kqvm_compact_patch_roots(cpu, &plan);
    kqvm_gc_final_move(&cpu->mem->gc, kqvm_compact_final_move, &plan);   /* the owners' entries follow them */
    size_t heap_used_before = cpu->mem->heap_used;
    size_t bytes = kqvm_compact_move(cpu->mem, &plan);
    /* the remembered set names objects by where they were: dropped, the next collection marks
     * in full and rebuilds it (the headers' remembered bits moved with them, and that full
     * mark clears them) */
    cpu->mem->gc.remembered_count = 0;
    cpu->mem->gc.remembered_stale = 1;
    kqvm_compact_report(cpu, &plan, heap_used_before);
    if (root_locks) {
        kqvm_mem_global_unlock(cpu->mem, 0);
    }
    if (out_objects != NULL) {
        *out_objects = plan.moved;
    }
    if (out_bytes != NULL) {
        *out_bytes = bytes;
    }
    kqvm_compact_plan_free(&plan);
    return 1;
}

/* The profiler sees a collection as a frame `[gc compact]` on the stack that triggered it
 * (KQVM_ENABLE_PROFILE only; nothing in any other binary). */
int kqvm_gc_compact(kqvm_cpu_t* cpu, size_t* out_objects, size_t* out_bytes) {
    KQVM_PROFILE_GC_BEGIN(KQVM_PROFILE_GC_COMPACT);
    int r = kqvm_gc_compact_body(cpu, out_objects, out_bytes);
    KQVM_PROFILE_HEAP(cpu, KQVM_PROFILE_GC_COMPACT);
    KQVM_PROFILE_GC_END();
    return r;
}
