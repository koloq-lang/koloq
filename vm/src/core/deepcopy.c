/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* Deep-copying a heap object graph.
 *
 * ONE walker serves two callers that differ only in where the copy lands:
 *
 *   - `clone <expr>` (OBJ_CLONE_REG_REG): source and destination are the SAME
 *     heap. The caller wants an object it can hand off without aliasing its
 *     own.
 *   - the actor boundary: destination is ANOTHER actor's heap. This VM gives
 *     every actor its own heap starting at the same numeric offset, so a
 *     reference that crosses without being copied names the right offset in
 *     the wrong bytes. (With one heap shared by every actor nothing would
 *     be copied: `clone`/`mov` would be pure ownership discipline.
 *     Copying is the price this VM pays for
 *     per-actor heaps and independent collection.)
 *
 * Shape: raw-copy the
 * whole block, then fix up the nested references so the copy owns its own
 * sub-objects. A `seen` map makes the copy preserve SHARING and terminate on
 * CYCLES -- two references to one object in the source stay two references to
 * one object in the copy.
 *
 * An ACTOR class instance is never duplicated: an actor is an identity, not a
 * value. The loader keeps the kind byte that says so
 * (kqvm_type_desc_t.is_actor), which is what lets `clone` copy every
 * other class safely.
 */

#include "kqvm/reflect_boxes.h"
#include "kqvm/cpu.h"

#include <stdlib.h>
#include <string.h>

#include "kqvm/frozen.h"
#include "kqvm/memory.h"
#include "kqvm/rtti.h"
#include "kqvm/map_layout.h"

/* How deep a TYPE may nest inline composites (a struct inside a struct inside
 * ...). Bounded by the program's own declarations, not by its data, so a small
 * constant is right here -- unlike the object GRAPH, which is data-shaped and
 * gets the worklist below instead of C recursion.
 *
 * An earlier version recursed over the graph too, with a depth cap of 64. A
 * linked list of 80 nodes crossing an actor boundary was then copied for 64
 * nodes and the tail silently left pointing into the sender's heap: the
 * receiver walked 70 hops and got a WRONG ANSWER, with no fault and no
 * diagnostic. A copy that can quietly truncate is worse than one that cannot
 * run, so the limit is gone rather than raised.
 */
#define KQVM_COPY_MAX_TYPE_DEPTH 32

/* src -> dst for everything copied so far: what makes the copy preserve
 * SHARING (two references to one object stay two references to one object)
 * and terminate on CYCLES. Grows with the graph. Looked up through `index`,
 * open addressing on the source address (entry i + 1, 0 = empty): the linear
 * scan it replaces made a copy of n objects cost n^2 / 2 comparisons -- 17 ms
 * to clone a decoded library of 3,600 objects. */
typedef struct kqvm_copy_seen {
    uint64_t* src;
    uint64_t* dst;
    uint32_t count;
    uint32_t capacity;
    uint32_t* index;
    uint32_t index_cap; /* a power of two, more than twice `count` */
    /* Objects copied but whose own reference fields are not fixed up yet. */
    uint64_t* pending_src;
    uint64_t* pending_dst;
    uint32_t pending_count;
    uint32_t pending_capacity;
    int failed; /* an allocation failed; the copy is abandoned, never truncated */
    int mode;   /* KQVM_COPY_PLAIN, KQVM_COPY_CLONE (an exclusive object refused), KQVM_COPY_MOVE (noted) */
    int refused;                           /* an exclusive object met by a clone: `why` says which */
    char why[256];
    const kqvm_type_desc_t* ctx_owner;      /* the class or struct whose field is being copied, and its field */
    uint32_t ctx_field;
    uint64_t* moved;                       /* KQVM_COPY_MOVE: the exclusive originals copied, emptied after */
    uint32_t moved_count;
    uint32_t moved_capacity;
    int want_rebuilt;                      /* the copies of classes with `transient` fields, listed */
    uint64_t* rebuilt;
    uint32_t rebuilt_count;
    uint32_t rebuilt_capacity;
    int want_region_refs;                  /* the addresses of the frozen region the copy shares, listed */
    uint64_t* region_refs;
    uint32_t region_ref_count;
    uint32_t region_ref_capacity;
} kqvm_copy_seen_t;

static void kqvm_copy_seen_init(kqvm_copy_seen_t* s) {
    memset(s, 0, sizeof(*s));
}

static void kqvm_copy_seen_destroy(kqvm_copy_seen_t* s) {
    free(s->region_refs);
    free(s->moved);
    free(s->rebuilt);
    free(s->src);
    free(s->dst);
    free(s->index);
    free(s->pending_src);
    free(s->pending_dst);
    memset(s, 0, sizeof(*s));
}

static uint32_t kqvm_copy_seen_hash(uint64_t addr, uint32_t cap) {
    uint64_t h = addr * 0x9E3779B97F4A7C15ull;   /* Fibonacci hashing: heap addresses are 8-aligned */
    return (uint32_t)(h >> 32) & (cap - 1u);
}

static uint64_t kqvm_copy_seen_find(const kqvm_copy_seen_t* s, uint64_t addr, int* found) {
    if (s->index_cap != 0) {
        uint32_t i = kqvm_copy_seen_hash(addr, s->index_cap);
        for (;;) {
            uint32_t e = s->index[i];
            if (e == 0) break;
            if (s->src[e - 1u] == addr) {
                *found = 1;
                return s->dst[e - 1u];
            }
            i = (i + 1u) & (s->index_cap - 1u);
        }
    }
    *found = 0;
    return 0;
}

/* Puts entry `k` (0-based) into the index. */
static void kqvm_copy_seen_index_put(kqvm_copy_seen_t* s, uint32_t k) {
    uint32_t i = kqvm_copy_seen_hash(s->src[k], s->index_cap);
    while (s->index[i] != 0) i = (i + 1u) & (s->index_cap - 1u);
    s->index[i] = k + 1u;
}

/* Keeps the index at most half full: rebuilt twice as large when it would not be. */
static int kqvm_copy_seen_index_room(kqvm_copy_seen_t* s) {
    if ((uint64_t)(s->count + 1u) * 2u < s->index_cap) return 1;
    uint32_t cap = s->index_cap == 0 ? 64u : s->index_cap * 2u;
    uint32_t* index = (uint32_t*)calloc(cap, sizeof(uint32_t));
    if (index == NULL) return 0;
    free(s->index);
    s->index = index;
    s->index_cap = cap;
    for (uint32_t k = 0; k < s->count; k++) kqvm_copy_seen_index_put(s, k);
    return 1;
}

static int kqvm_copy_grow(uint64_t** a, uint64_t** b, uint32_t* cap) {
    uint32_t next = (*cap == 0) ? 16u : *cap * 2u;
    uint64_t* ga = (uint64_t*)realloc(*a, next * sizeof(uint64_t));
    if (ga == NULL) {
        return 0;
    }
    *a = ga;
    uint64_t* gb = (uint64_t*)realloc(*b, next * sizeof(uint64_t));
    if (gb == NULL) {
        return 0;
    }
    *b = gb;
    *cap = next;
    return 1;
}

static void kqvm_copy_seen_add(kqvm_copy_seen_t* s, uint64_t src, uint64_t dst) {
    if ((s->count == s->capacity && !kqvm_copy_grow(&s->src, &s->dst, &s->capacity)) ||
        !kqvm_copy_seen_index_room(s)) {
        s->failed = 1;
        return;
    }
    s->src[s->count] = src;
    s->dst[s->count] = dst;
    kqvm_copy_seen_index_put(s, s->count);
    s->count++;
}

static void kqvm_copy_pending_add(kqvm_copy_seen_t* s, uint64_t src, uint64_t dst) {
    if (s->pending_count == s->pending_capacity &&
        !kqvm_copy_grow(&s->pending_src, &s->pending_dst, &s->pending_capacity)) {
        s->failed = 1;
        return;
    }
    s->pending_src[s->pending_count] = src;
    s->pending_dst[s->pending_count] = dst;
    s->pending_count++;
}

/* Whether a value of `type_id` stored in a field or element is a heap
 * REFERENCE that itself needs copying, as opposed to inline bytes.
 * STRUCT/TUPLE/VARIANT are stored INLINE inside their owner, so they are not
 * separate objects -- their own nested references are walked in place.
 *
 * A `map<K,V>` is a typedef to `__koloq_map_ptr`, a POINTER to the map's
 * header: a map held in a field, an element or a variant arm is a reference
 * too. Left out, its address crossed the actor boundary as it was, into the
 * sender's heap, and the receiver faulted on its first use of the map (the
 * same gap rtti.c's kqvm_rtti_is_reference_field closed for the GC). Any other
 * pointer cannot cross an actor boundary: the compiler refuses it. */
static int kqvm_copy_is_ref_type(kqvm_cpu_t* cpu, kqvm_type_id_t type_id) {
    if (type_id == KQVM_TYPE_STRING) {
        return 1;
    }
    /* an actor class or a future: the 8 bytes are an id, never an address (the collector reads
     * them the same way, kqvm_rtti_holds_id); an id can equal an object's address in this heap */
    if (type_id >= KQVM_USER_TYPE_ID_START && kqvm_rtti_holds_id(cpu->rtti, type_id)) {
        return 0;
    }
    const kqvm_type_desc_t* d = kqvm_rtti_get_true(cpu->rtti, type_id);
    if (d == NULL) {
        return 0;
    }
    if (d->kind == KQVM_TDK_POINTER) {
        return kqvm_map_types(cpu) && d->element_type_id == cpu->map_type_header;
    }
    return d->kind == KQVM_TDK_CLASS || d->kind == KQVM_TDK_ARRAY;
}

/* A type's name as the program writes it (`fs.File`): kqvm_rtti_display_type. */
static void kqvm_copy_type_name(const kqvm_rtti_table_t* rtti, const kqvm_type_desc_t* d, char* out, size_t cap) {
    kqvm_rtti_display_type(rtti, d, out, cap);
}

/* A copy to another actor met a future: a future is awaited by the actor that made it, and
 * crosses no actor (specification 11.5 rule 6). The compiler refuses it where the type it sees
 * holds one; this is what it cannot see -- one held by a subclass reached through its base, an
 * interface or a reflection box. The copy is abandoned; `why` names the field. */
static void kqvm_copy_refuse_future(kqvm_cpu_t* cpu, kqvm_copy_seen_t* seen) {
    if (seen->refused) {
        return;
    }
    if (seen->ctx_owner != NULL && seen->ctx_field < seen->ctx_owner->field_count) {
        char owner[96];
        kqvm_copy_type_name(cpu->rtti, seen->ctx_owner, owner, sizeof owner);
        const char* field = kqvm_rtti_string(cpu->rtti, seen->ctx_owner->fields[seen->ctx_field].name_idx);
        snprintf(seen->why, sizeof seen->why, "a future crosses no actor: `%s.%s` holds one", owner,
                 field != NULL ? field : "?");
    } else {
        snprintf(seen->why, sizeof seen->why, "a future crosses no actor: an array holds one");
    }
    seen->refused = 1;
    seen->failed = 1;
}

int kqvm_portable_kind(kqvm_cpu_t* cpu, kqvm_type_id_t type_id) {
    if (type_id == KQVM_TYPE_ACTOR_REF) {
        return KQVM_HELD_ACTOR_REF;
    }
    if (type_id == KQVM_TYPE_FUTURE) {
        return KQVM_HELD_FUTURE;
    }
    if (type_id < KQVM_USER_TYPE_ID_START) {
        return KQVM_HELD_PLAIN;
    }
    if (kqvm_rtti_is_actor_class(cpu->rtti, type_id)) {
        return KQVM_HELD_ACTOR;
    }
    const kqvm_type_desc_t* d = kqvm_rtti_get_true(cpu->rtti, type_id);
    if (d == NULL) {
        return KQVM_HELD_PLAIN;
    }
    switch (d->kind) {
        case KQVM_TDK_FUNCTION: return KQVM_HELD_FUNCTION;
        case KQVM_TDK_FUTURE: return KQVM_HELD_FUTURE;
        case KQVM_TDK_POINTER:
            return kqvm_map_types(cpu) && d->element_type_id == cpu->map_type_header ? KQVM_HELD_PLAIN : KQVM_HELD_POINTER;
        case KQVM_TDK_CLASS: return kqvm_rtti_is_exclusive(cpu->rtti, type_id) ? KQVM_HELD_EXCLUSIVE : KQVM_HELD_PLAIN;
        default: return KQVM_HELD_PLAIN;
    }
}

int kqvm_portable_refuses(int kind, int op) {
    /* a copy to another actor (CROSS) moves an exclusive object (KQVM_COPY_MOVE) and passes an
     * actor, an actor reference or a function value as they are: only a future stays behind */
    static const uint8_t table[KQVM_HELD_KINDS][KQVM_PORTABLE_OPS] = {
        /*                    clone freeze serialize cross */
        [KQVM_HELD_PLAIN]     = { 0, 0, 0, 0 },
        [KQVM_HELD_EXCLUSIVE] = { 1, 1, 1, 0 },
        [KQVM_HELD_ACTOR]     = { 0, 1, 1, 0 },
        [KQVM_HELD_ACTOR_REF] = { 0, 1, 1, 0 },
        [KQVM_HELD_FUNCTION]  = { 0, 1, 1, 0 },
        [KQVM_HELD_FUTURE]    = { 0, 1, 1, 1 },
        [KQVM_HELD_POINTER]   = { 0, 1, 1, 0 },
    };
    return kind >= 0 && kind < KQVM_HELD_KINDS && op >= 0 && op < KQVM_PORTABLE_OPS && table[kind][op] != 0;
}

/* The words a refusal names a kind by. */
static const char* kqvm_copy_held_noun(int kind) {
    switch (kind) {
        case KQVM_HELD_ACTOR: return "an actor";
        case KQVM_HELD_ACTOR_REF: return "an actor reference";
        case KQVM_HELD_FUNCTION: return "a function value";
        case KQVM_HELD_FUTURE: return "a future";
        case KQVM_HELD_POINTER: return "a pointer";
        default: return "a value";
    }
}

/* What a frozen value cannot hold, by the table, `what` says it; 0 for anything it may hold. An
 * exclusive object is refused where the walk meets it (kqvm_copy_refuse_exclusive). */
static int kqvm_copy_freeze_refuses(kqvm_cpu_t* cpu, kqvm_type_id_t type_id, const char** what) {
    int kind = kqvm_portable_kind(cpu, type_id);
    if (kind == KQVM_HELD_EXCLUSIVE || !kqvm_portable_refuses(kind, KQVM_PORTABLE_FREEZE)) {
        return 0;
    }
    *what = kqvm_copy_held_noun(kind);
    return 1;
}

/* Whether a copy to another actor's heap leaves behind a value of `type_id`, by the table. */
static int kqvm_copy_cross_refuses(kqvm_cpu_t* cpu, kqvm_type_id_t type_id) {
    return kqvm_portable_refuses(kqvm_portable_kind(cpu, type_id), KQVM_PORTABLE_CROSS);
}

/* A freeze met what a frozen value cannot hold: the copy is abandoned, `why` names it and the field
 * it was reached through (FrozenException). */
static void kqvm_copy_refuse_freeze(kqvm_cpu_t* cpu, kqvm_copy_seen_t* seen, const char* what) {
    if (seen->refused) {
        return;
    }
    if (seen->ctx_owner != NULL && seen->ctx_field < seen->ctx_owner->field_count) {
        char owner[96];
        kqvm_copy_type_name(cpu->rtti, seen->ctx_owner, owner, sizeof owner);
        const char* field = kqvm_rtti_string(cpu->rtti, seen->ctx_owner->fields[seen->ctx_field].name_idx);
        snprintf(seen->why, sizeof seen->why, "%s cannot be frozen: `%s.%s` holds it", what, owner,
                 field != NULL ? field : "?");
    } else {
        snprintf(seen->why, sizeof seen->why, "%s cannot be frozen", what);
    }
    seen->refused = 1;
    seen->failed = 1;
}

/* A clone met an object of an exclusive class: the copy is abandoned, `why` names the class and
 * the field it was reached through (CloneException, specification 8). */
static void kqvm_copy_refuse_exclusive(kqvm_cpu_t* cpu, kqvm_type_id_t type_id, kqvm_copy_seen_t* seen) {
    char cls[96];
    const char* verb = seen->mode == KQVM_COPY_FREEZE ? "frozen" : "cloned";
    const kqvm_type_desc_t* d = kqvm_rtti_get(cpu->rtti, type_id);
    kqvm_copy_type_name(cpu->rtti, d, cls, sizeof cls);
    if (seen->ctx_owner != NULL && seen->ctx_field < seen->ctx_owner->field_count) {
        char owner[96];
        const char* field = kqvm_rtti_string(cpu->rtti, seen->ctx_owner->fields[seen->ctx_field].name_idx);
        kqvm_copy_type_name(cpu->rtti, seen->ctx_owner, owner, sizeof owner);
        snprintf(seen->why, sizeof seen->why, "`%s` is an exclusive class: it is not %s (`%s.%s`)", cls, verb, owner,
                 field != NULL ? field : "?");
    } else {
        snprintf(seen->why, sizeof seen->why, "`%s` is an exclusive class: it is not %s", cls, verb);
    }
    size_t used = strlen(seen->why);
    kqvm_rtti_exclusive_reason(cpu->rtti, type_id, seen->why + used, sizeof seen->why - used);
    seen->refused = 1;
    seen->failed = 1;
}

/* A move met an object of an exclusive class: noted, its original emptied once the copy has
 * succeeded (kqvm_deep_copy_value_mode). 0 when out of host memory: the copy is abandoned. */
static int kqvm_copy_note_moved(kqvm_copy_seen_t* seen, uint64_t addr) {
    if (seen->moved_count == seen->moved_capacity) {
        uint32_t cap = seen->moved_capacity ? seen->moved_capacity * 2 : 8;
        uint64_t* grown = (uint64_t*)realloc(seen->moved, sizeof(uint64_t) * cap);
        if (grown == NULL) {
            seen->failed = 1;
            return 0;
        }
        seen->moved = grown;
        seen->moved_capacity = cap;
    }
    seen->moved[seen->moved_count++] = addr;
    return 1;
}

/* Shallow-copies `addr` into the destination heap and queues it for field
 * fixup. Returns the copy's address, or `addr` unchanged when there is nothing
 * to copy (a pool literal, an interior address, an actor identity).
 *
 * NOT recursive: the graph is followed by kqvm_copy_drain below, so a chain of
 * any length costs heap, never C stack.
 */
static uint64_t kqvm_copy_enqueue(kqvm_cpu_t* src_cpu, kqvm_cpu_t* dst_cpu, uint64_t addr,
                                  kqvm_copy_seen_t* seen) {
    if (addr == 0 || seen->failed) {
        return addr;
    }
    /* Not the base of a real heap object -- a primitive, an interior address,
     * an actor id, or a constant-pool literal. A pool address is already
     * reachable from every actor (it resolves through the SHARED globals
     * buffer), so leaving it alone is correct as well as cheap. */
    /* A frozen value is shared as itself (a message, a move, a freeze), but `clone` makes a copy
     * that may change, read through the region. */
    int from_region = src_cpu->mem->globals != NULL && kqvm_frozen_contains(src_cpu->mem->globals->frozen, addr);
    if (from_region && seen->mode != KQVM_COPY_CLONE) {
        /* shared: its block is held by whoever gets the copy -- a message, a reply, a global read,
         * a new frozen value (for their release) */
        kqvm_frozen_note_reached(src_cpu->mem->globals->frozen, addr);
        if (seen->want_region_refs) {
            if (seen->region_ref_count == seen->region_ref_capacity) {
                uint32_t cap = seen->region_ref_capacity ? seen->region_ref_capacity * 2 : 8;
                uint64_t* grown = (uint64_t*)realloc(seen->region_refs, sizeof(uint64_t) * cap);
                if (grown == NULL) {
                    seen->failed = 1;
                    return addr;
                }
                seen->region_refs = grown;
                seen->region_ref_capacity = cap;
            }
            seen->region_refs[seen->region_ref_count++] = addr;
        }
        return addr;
    }
    if (!from_region && (addr < src_cpu->mem->heap_base ||
                         addr >= src_cpu->mem->heap_base + src_cpu->mem->heap_size)) {
        return addr;
    }
    /* Reached through a reference-typed slot, field or element (kqvm_copy_is_ref_type
     * gates every caller), so it is an object start: its header is the type -- or,
     * model B (rtti.h), a view of an object as one of its later bases: the whole
     * object is copied, and the copy's view at the same offset is the answer. */
    kqvm_type_id_t type_id;
    if (!kqvm_heap_object_type_at(src_cpu->mem, addr, &type_id)) {
        uint64_t start;
        if (kqvm_heap_object_start(src_cpu->mem, addr, &start) && start != addr) {
            uint64_t copy = kqvm_copy_enqueue(src_cpu, dst_cpu, start, seen);
            return copy == start ? addr : copy + (addr - start);
        }
        return addr;
    }
    int found;
    uint64_t already = kqvm_copy_seen_find(seen, addr, &found);
    if (found) {
        return already; /* sharing and cycles preserved */
    }
    /* An actor instance is an identity, never a value. */
    int kind = kqvm_portable_kind(src_cpu, type_id);
    if (kind == KQVM_HELD_ACTOR) {
        if (seen->mode == KQVM_COPY_FREEZE && kqvm_portable_refuses(kind, KQVM_PORTABLE_FREEZE)) {
            kqvm_copy_refuse_freeze(src_cpu, seen, kqvm_copy_held_noun(kind));
        }
        return addr;
    }
    if (seen->mode != KQVM_COPY_PLAIN && kind == KQVM_HELD_EXCLUSIVE) {
        if ((seen->mode == KQVM_COPY_CLONE && kqvm_portable_refuses(kind, KQVM_PORTABLE_CLONE)) ||
            (seen->mode == KQVM_COPY_FREEZE && kqvm_portable_refuses(kind, KQVM_PORTABLE_FREEZE))) {
            kqvm_copy_refuse_exclusive(src_cpu, type_id, seen);
            return addr;
        }
        if (!kqvm_copy_note_moved(seen, addr)) {
            return addr;
        }
    }
    kqvm_obj_header_t* header = from_region
        ? (kqvm_obj_header_t*)kqvm_mem_ptr(src_cpu->mem, addr - sizeof(kqvm_obj_header_t))
        : kqvm_heap_header(src_cpu->mem, (size_t)addr);
    if (header == NULL || header->payload_size == 0) {
        return addr;
    }
    uint32_t size = header->payload_size;
    size_t copy = kqvm_cpu_heap_alloc(dst_cpu, type_id, size);
    if (copy == 0) {
        seen->failed = 1;
        return addr;
    }
    /* a type imported at run time crosses: reached in the current release cycle (rtti.h) -- a copy
     * made after its source's heap reported, into one that already had, would hide it from them */
    if (!dst_cpu->transit) {   /* into a transit heap: the transfer holds the type instead */
        kqvm_rtti_census_note(src_cpu->rtti, type_id,
                              kqvm_frozen_census_epoch(src_cpu->mem->globals != NULL ? src_cpu->mem->globals->frozen : NULL));
    }
    memcpy(kqvm_mem_ptr(dst_cpu->mem, (uint64_t)copy), kqvm_mem_ptr(src_cpu->mem, addr), size);
    /* an object that owns a native state (a socket, a file): the copy owns it too (gc.h) */
    kqvm_gc_final_copy(&src_cpu->mem->gc, addr, &dst_cpu->mem->gc, (uint64_t)copy);
    if (src_cpu->mem != dst_cpu->mem || from_region) {
        /* A class instance's first word is its vtable, a block of the SOURCE
         * heap: meaningless in the destination, where a virtual call through
         * it read garbage (an object moved into an actor could not have a
         * virtual method called on it). Cleared here, rebuilt by the owning
         * CPU on its first virtual call (kqvm_calc_dispatch). Not built here:
         * this may run on the sender's thread, and the vtable cache belongs
         * to the destination CPU. */
        const kqvm_type_desc_t* d = kqvm_rtti_get_true(src_cpu->rtti, type_id);
        if (d != NULL && d->kind == KQVM_TDK_CLASS && size >= 8) {
            memset(kqvm_mem_ptr(dst_cpu->mem, (uint64_t)copy), 0, 8);
        }
    }
    kqvm_copy_seen_add(seen, addr, (uint64_t)copy);
    kqvm_copy_pending_add(seen, addr, (uint64_t)copy);
    if (seen->want_rebuilt && kqvm_rtti_class_has_transient(src_cpu->rtti, type_id)) {
        if (seen->rebuilt_count == seen->rebuilt_capacity) {
            uint32_t cap = seen->rebuilt_capacity ? seen->rebuilt_capacity * 2 : 8;
            uint64_t* grown = (uint64_t*)realloc(seen->rebuilt, sizeof(uint64_t) * cap);
            if (grown == NULL) {
                seen->failed = 1;
                return addr;
            }
            seen->rebuilt = grown;
            seen->rebuilt_capacity = cap;
        }
        seen->rebuilt[seen->rebuilt_count++] = (uint64_t)copy;
    }
    return (uint64_t)copy;
}

/* A value whose inline composites (or a class's parents) nest past KQVM_COPY_MAX_TYPE_DEPTH: the
 * references below that depth would keep the source's addresses, which name other objects in the
 * destination heap. The copy is refused, never handed back with them. */
static void kqvm_copy_refuse_too_deep(kqvm_copy_seen_t* seen) {
    if (seen->refused) {
        return;
    }
    snprintf(seen->why, sizeof seen->why,
             "a value whose types nest more than %d levels deep cannot be copied", KQVM_COPY_MAX_TYPE_DEPTH);
    seen->refused = 1;
    seen->failed = 1;
}

static void kqvm_copy_fixup_fields(kqvm_cpu_t* src_cpu, kqvm_cpu_t* dst_cpu, uint64_t base,
                                   const kqvm_type_desc_t* desc, kqvm_copy_seen_t* seen, int depth);

/* Whether `desc` is the function value's tuple: its code and the block of its captured values. By its
 * name, not by the first type of that name: each module of a library declares its own, and a program
 * that links two holds two of them. */
static int kqvm_copy_is_funcobj(kqvm_cpu_t* cpu, const kqvm_type_desc_t* desc, kqvm_copy_seen_t* seen) {
    (void)seen;
    if (desc == NULL || desc->kind != KQVM_TDK_TUPLE) {
        return 0;
    }
    const char* name = kqvm_rtti_string(cpu->rtti, desc->name_idx);
    /* `__nx_funcobj`: the name before the tool rename, in binaries built before it; remove once a seed writes `__kq_*`. */
    return name != NULL && (strcmp(name, "__kq_funcobj") == 0 || strcmp(name, "__nx_funcobj") == 0);
}
static void kqvm_copy_fixup_inline(kqvm_cpu_t* src_cpu, kqvm_cpu_t* dst_cpu, uint64_t addr,
                                   kqvm_type_id_t type_id, kqvm_copy_seen_t* seen, int depth);

/* Rewrites every reference held by the class/struct-like object at `base` (in
 * the DESTINATION heap) to point at its own copy. */
static void kqvm_copy_fixup_fields(kqvm_cpu_t* src_cpu, kqvm_cpu_t* dst_cpu, uint64_t base,
                                   const kqvm_type_desc_t* desc, kqvm_copy_seen_t* seen, int depth) {
    if (desc == NULL) {
        return;
    }
    if (depth > KQVM_COPY_MAX_TYPE_DEPTH) {
        kqvm_copy_refuse_too_deep(seen);
        return;
    }
    for (uint32_t i = 0; i < desc->parent_count; i++) {
        const kqvm_type_desc_t* pd = kqvm_rtti_get_true(dst_cpu->rtti, desc->parent_type_ids[i]);
        kqvm_copy_fixup_fields(src_cpu, dst_cpu, base, pd, seen, depth + 1);
    }
    for (uint32_t i = 0; i < desc->field_count; i++) {
        int64_t off;
        if (!kqvm_rtti_own_field_offset(dst_cpu->rtti, desc, i, &off)) {
            continue;
        }
        kqvm_type_id_t ft = desc->fields[i].type_id;
        if (seen->mode == KQVM_COPY_FREEZE) {
            const char* what = NULL;
            seen->ctx_owner = desc;
            seen->ctx_field = i;
            if (i == 0 && kqvm_copy_is_funcobj(dst_cpu, desc, seen) && kqvm_portable_refuses(KQVM_HELD_FUNCTION, KQVM_PORTABLE_FREEZE)) {
                what = kqvm_copy_held_noun(KQVM_HELD_FUNCTION);
            }
            if (what != NULL || kqvm_copy_freeze_refuses(dst_cpu, ft, &what)) {
                kqvm_copy_refuse_freeze(dst_cpu, seen, what);
                return;
            }
        }
        if ((desc->fields[i].modifiers & KQVM_MODIFIER_TRANSIENT) && seen->mode != KQVM_COPY_FREEZE) {
            /* not copied: zero, its initializer runs again in the copy (Class@__init_transient__); a
             * freeze keeps what it holds: a value with such a field is frozen from its `clone`, whose
             * initializers just ran (rt_frozen.c) */
            uint32_t width = kqvm_rtti_field_storage_size(dst_cpu->rtti, ft);
            if (width > 0) {
                memset(kqvm_mem_ptr(dst_cpu->mem, base + (uint64_t)off), 0, width);
            }
            continue;
        }
        seen->ctx_owner = desc;
        seen->ctx_field = i;
        if (src_cpu->mem != dst_cpu->mem && kqvm_copy_cross_refuses(dst_cpu, ft)) {
            kqvm_copy_refuse_future(dst_cpu, seen);
            return;
        }
        if (i == 0 && src_cpu->mem != dst_cpu->mem && kqvm_copy_is_funcobj(dst_cpu, desc, seen)) {
            /* A function value given to another heap: its captured values (field 0, an untyped
             * reference to their block) are copied as an argument is -- left as it was, the
             * receiver read the sender's heap. A clone in the same heap shares them. */
            uint64_t env = 0;
            memcpy(&env, kqvm_mem_ptr(dst_cpu->mem, base + (uint64_t)off), sizeof(env));
            uint64_t copied = kqvm_copy_enqueue(src_cpu, dst_cpu, env, seen);
            memcpy(kqvm_mem_ptr(dst_cpu->mem, base + (uint64_t)off), &copied, sizeof(copied));
            continue;
        }
        if (kqvm_copy_is_ref_type(dst_cpu, ft)) {
            uint64_t ref = 0;
            memcpy(&ref, kqvm_mem_ptr(dst_cpu->mem, base + (uint64_t)off), sizeof(ref));
            uint64_t copied = kqvm_copy_enqueue(src_cpu, dst_cpu, ref, seen);
            memcpy(kqvm_mem_ptr(dst_cpu->mem, base + (uint64_t)off), &copied, sizeof(copied));
        } else {
            /* A value composite sits INLINE inside its owner: not a separate
             * object, but it may hold references of its own. */
            kqvm_copy_fixup_inline(src_cpu, dst_cpu, base + (uint64_t)off, ft, seen, depth + 1);
        }
    }
}

/* A VARIANT is [4-byte tag][payload]; tag 0 means no active arm. Only the tag
 * names the payload's type, so the arm is resolved the same way the GC tracer
 * and field resolution do -- kqvm_rtti_variant_type_by_tag -- rather than by
 * re-walking the arm list here. Without this an active arm holding a
 * reference crossed an actor boundary as a raw address into the SENDER's
 * heap, which the receiver read as garbage. */
static void kqvm_copy_fixup_variant(kqvm_cpu_t* src_cpu, kqvm_cpu_t* dst_cpu, uint64_t addr,
                                    kqvm_type_id_t variant_id, kqvm_copy_seen_t* seen, int depth) {
    uint32_t tag = 0;
    memcpy(&tag, kqvm_mem_ptr(dst_cpu->mem, addr), sizeof(tag));
    if (tag == 0) {
        return;
    }
    kqvm_type_id_t arm_type;
    /* a variant named by a typedef (a sum type): its arms are the variant's */
    variant_id = kqvm_rtti_true_type_id(dst_cpu->rtti, variant_id);
    if (!kqvm_rtti_variant_type_by_tag(dst_cpu->rtti, variant_id, tag, &arm_type)) {
        return;
    }
    uint64_t payload = addr + sizeof(uint32_t);
    if (kqvm_copy_is_ref_type(dst_cpu, arm_type)) {
        uint64_t ref = 0;
        memcpy(&ref, kqvm_mem_ptr(dst_cpu->mem, payload), sizeof(ref));
        uint64_t copied = kqvm_copy_enqueue(src_cpu, dst_cpu, ref, seen);
        memcpy(kqvm_mem_ptr(dst_cpu->mem, payload), &copied, sizeof(copied));
    } else {
        kqvm_copy_fixup_inline(src_cpu, dst_cpu, payload, arm_type, seen, depth + 1);
    }
}

/* Walks a VALUE COMPOSITE stored inline at `addr` -- a struct/tuple's fields,
 * a variant's active arm. Anything else holds no references of its own and is
 * already correct from the byte copy. The one place that decides what "walk
 * this in place" means, shared by fields, array elements and the top-level
 * value composite in kqvm_deep_copy_value_ex. */
static void kqvm_copy_fixup_inline(kqvm_cpu_t* src_cpu, kqvm_cpu_t* dst_cpu, uint64_t addr,
                                   kqvm_type_id_t type_id, kqvm_copy_seen_t* seen, int depth) {
    if (depth > KQVM_COPY_MAX_TYPE_DEPTH) {
        kqvm_copy_refuse_too_deep(seen);
        return;
    }
    const kqvm_type_desc_t* d = kqvm_rtti_get_true(dst_cpu->rtti, type_id);
    if (d == NULL) {
        return;
    }
    if (d->kind == KQVM_TDK_STRUCT || d->kind == KQVM_TDK_TUPLE) {
        kqvm_copy_fixup_fields(src_cpu, dst_cpu, addr, d, seen, depth);
    } else if (d->kind == KQVM_TDK_VARIANT) {
        kqvm_copy_fixup_variant(src_cpu, dst_cpu, addr, type_id, seen, depth);
    }
}

/* The element buffer of a dynamic array that outgrew its first block: its
 * bytes, in a block of the destination heap, the slots fixed up by the
 * caller. Not through kqvm_copy_enqueue: the buffer's header carries the
 * ELEMENT type (kqvm_array_grow), so an array of actors took its buffer for an
 * actor identity and left it in the source heap (the receiver read zeros), and
 * an array of class instances took it for one instance -- fixed up as such,
 * its first eight bytes cleared as a vtable. */
static uint64_t kqvm_copy_element_buffer(kqvm_cpu_t* src_cpu, kqvm_cpu_t* dst_cpu, uint64_t old_ptr,
                                        kqvm_copy_seen_t* seen) {
    kqvm_type_id_t type_id;
    /* a frozen array's buffer is in the region, below heap_base: read through the globals'
     * buffer, as an actor's own `buf` does not cover it */
    int from_region = src_cpu->mem->globals != NULL && kqvm_frozen_contains(src_cpu->mem->globals->frozen, old_ptr);
    kqvm_obj_header_t* header = from_region
        ? (kqvm_obj_header_t*)kqvm_mem_ptr(src_cpu->mem, old_ptr - sizeof(kqvm_obj_header_t))
        : kqvm_heap_header(src_cpu->mem, (size_t)old_ptr);
    if (!kqvm_heap_object_type_at(src_cpu->mem, old_ptr, &type_id) || header == NULL || header->payload_size == 0) {
        seen->failed = 1;
        return old_ptr;
    }
    size_t copy = kqvm_cpu_heap_alloc(dst_cpu, type_id, header->payload_size);
    if (copy == 0) {
        seen->failed = 1;
        return old_ptr;
    }
    memcpy(kqvm_mem_ptr(dst_cpu->mem, (uint64_t)copy), kqvm_mem_ptr(src_cpu->mem, old_ptr), header->payload_size);
    return (uint64_t)copy;
}

/* An array's storage: elements that lived INLINE in the source block rebase onto the copy's
 * own; a standalone buffer is duplicated so the copy owns it. */
static void kqvm_copy_fixup_array_storage(kqvm_cpu_t* src_cpu, kqvm_cpu_t* dst_cpu, uint64_t old_addr,
                                         uint64_t new_addr, kqvm_copy_seen_t* seen) {
    uint8_t layout = dst_cpu->mem->buf[new_addr + KQVM_ARR_OFF_LAYOUT];
    if (layout == KQVM_ARR_LAYOUT_INDIRECT) {
        uint64_t old_ptr = 0;
        memcpy(&old_ptr, kqvm_mem_ptr(src_cpu->mem, old_addr + KQVM_ARR_OFF_ELEMENTS_PTR),
               sizeof(old_ptr));
        /* Storage that lived INLINE in the source block rebases onto the
         * copy's own; a standalone buffer is duplicated so the copy owns it. */
        uint64_t elements = (old_ptr == old_addr + KQVM_ARR_INDIRECT_HEADER_SIZE)
                                ? new_addr + KQVM_ARR_INDIRECT_HEADER_SIZE
                                : kqvm_copy_element_buffer(src_cpu, dst_cpu, old_ptr, seen);
        memcpy(kqvm_mem_ptr(dst_cpu->mem, new_addr + KQVM_ARR_OFF_ELEMENTS_PTR), &elements,
               sizeof(elements));
    }
}

static void kqvm_copy_fixup_array(kqvm_cpu_t* src_cpu, kqvm_cpu_t* dst_cpu, uint64_t old_addr,
                                  uint64_t new_addr, kqvm_copy_seen_t* seen) {
    kqvm_copy_fixup_array_storage(src_cpu, dst_cpu, old_addr, new_addr, seen);
    kqvm_array_view_t view;
    if (!kqvm_array_load(dst_cpu, new_addr, &view)) {
        return;
    }
    if (view.size > 0 && src_cpu->mem != dst_cpu->mem && kqvm_copy_cross_refuses(dst_cpu, view.element_type)) {
        seen->ctx_owner = NULL;
        kqvm_copy_refuse_future(dst_cpu, seen);
        return;
    }
    if (view.size > 0 && seen->mode == KQVM_COPY_FREEZE) {
        const char* what = NULL;
        if (kqvm_copy_freeze_refuses(dst_cpu, view.element_type, &what)) {
            seen->ctx_owner = NULL;
            kqvm_copy_refuse_freeze(dst_cpu, seen, what);
            return;
        }
    }
    int elem_is_ref = kqvm_copy_is_ref_type(dst_cpu, view.element_type);
    for (uint32_t i = 0; i < view.size; i++) {
        uint64_t slot = view.elements_off + (uint64_t)i * view.elem_size;
        if (elem_is_ref) {
            uint64_t ref = 0;
            memcpy(&ref, kqvm_mem_ptr(dst_cpu->mem, slot), sizeof(ref));
            uint64_t copied = kqvm_copy_enqueue(src_cpu, dst_cpu, ref, seen);
            memcpy(kqvm_mem_ptr(dst_cpu->mem, slot), &copied, sizeof(copied));
        } else {
            kqvm_copy_fixup_inline(src_cpu, dst_cpu, slot, view.element_type, seen, 0);
        }
    }
}

static kqvm_val_t kqvm_copy_value_with_seen(kqvm_cpu_t* src_cpu, kqvm_cpu_t* dst_cpu, kqvm_val_t v,
                                           kqvm_copy_seen_t* seen);

/* ---- MAP ------------------------------------------------------------------
 *
 * The native map is the one structure whose RTTI describes its fields but not
 * their meaning: `buckets` and a slot's `value` are declared `ptr`, and a slot
 * counts only when its `meta` says so (map_layout.h), so the generic walk above
 * would read them wrong and a copied map would still point into the SENDER's
 * heap. The GC can afford to be conservative about a `ptr` (marking something
 * extra only keeps it alive); a copy cannot, because `value` holds the value
 * ITSELF -- a heap reference or a plain number, told apart only by the
 * `val_kind` tag stored beside it.
 *
 * So the two map blocks are relocated explicitly, each as its own step of the
 * worklist: the header rebases its slots array, and the slots array (copied as
 * bytes, its storage rebased like any array's) rebases each used slot's key
 * string and value. Nothing recurses -- a map whose values are maps costs
 * worklist entries rather than C stack.
 */

static uint64_t kqvm_copy_rd64(kqvm_cpu_t* cpu, uint64_t addr) {
    uint64_t v = 0;
    memcpy(&v, kqvm_mem_ptr(cpu->mem, addr), sizeof(v));
    return v;
}

static void kqvm_copy_wr64(kqvm_cpu_t* cpu, uint64_t addr, uint64_t v) {
    memcpy(kqvm_mem_ptr(cpu->mem, addr), &v, sizeof(v));
}

static void kqvm_copy_fixup_map_header(kqvm_cpu_t* src_cpu, kqvm_cpu_t* dst_cpu, uint64_t new_addr,
                                       kqvm_copy_seen_t* seen) {
    uint64_t buckets = kqvm_copy_rd64(dst_cpu, new_addr + KQVM_MAP_OFF_BUCKETS);
    kqvm_copy_wr64(dst_cpu, new_addr + KQVM_MAP_OFF_BUCKETS,
                  kqvm_copy_enqueue(src_cpu, dst_cpu, buckets, seen));
    uint64_t index = kqvm_copy_rd64(dst_cpu, new_addr + KQVM_MAP_OFF_INDEX);   /* bytes: copied as they are */
    kqvm_copy_wr64(dst_cpu, new_addr + KQVM_MAP_OFF_INDEX,
                  kqvm_copy_enqueue(src_cpu, dst_cpu, index, seen));
}

static void kqvm_copy_fixup_map_buckets(kqvm_cpu_t* src_cpu, kqvm_cpu_t* dst_cpu, uint64_t new_addr,
                                        kqvm_copy_seen_t* seen) {
    /* The slots of a map (map_layout.h), copied as bytes with the array: each
     * used one has its key string copied, and its VALUE reconstructed with the
     * tag the native stored beside it -- the same kqvm_val_address(val_kind,
     * value) root_map_get hands back -- so a reference is copied and a number
     * is left alone. Read through the COPY's own header, already rebased onto
     * the destination heap (kqvm_copy_fixup_array_storage). */
    kqvm_array_header_view_t view;
    if (!kqvm_rtti_array_read_header(dst_cpu->rtti, dst_cpu->mem->buf, new_addr, &view)) {
        return;
    }
    for (uint32_t i = 0; i < view.size; i++) {
        uint64_t slot = view.elements_off + (uint64_t)i * KQVM_MAP_ENTRY_SIZE;   /* the slots' own stride */
        uint32_t meta = 0;
        memcpy(&meta, kqvm_mem_ptr(dst_cpu->mem, slot + KQVM_MAP_ENTRY_OFF_META), sizeof(meta));
        if (meta == 0) {
            continue;
        }
        uint32_t key_kind = 0;
        memcpy(&key_kind, kqvm_mem_ptr(dst_cpu->mem, slot + KQVM_MAP_ENTRY_OFF_KEY_KIND), sizeof(key_kind));
        uint64_t key = kqvm_copy_rd64(dst_cpu, slot + KQVM_MAP_ENTRY_OFF_KEY);
        if (key_kind == KQVM_TYPE_STRING && key != 0) {
            kqvm_copy_wr64(dst_cpu, slot + KQVM_MAP_ENTRY_OFF_KEY, kqvm_copy_enqueue(src_cpu, dst_cpu, key, seen));
        }
        uint32_t kind = 0;
        memcpy(&kind, kqvm_mem_ptr(dst_cpu->mem, slot + KQVM_MAP_ENTRY_OFF_VAL_KIND), sizeof(kind));
        kqvm_val_t value = kqvm_val_address((kqvm_type_id_t)kind, kqvm_copy_rd64(dst_cpu, slot + KQVM_MAP_ENTRY_OFF_VALUE));
        kqvm_val_t copied = kqvm_copy_value_with_seen(src_cpu, dst_cpu, value, seen);
        kqvm_copy_wr64(dst_cpu, slot + KQVM_MAP_ENTRY_OFF_VALUE, copied.as.u64);
    }
}

/* Fixes up every queued object, queuing whatever they reference in turn, until
 * the graph is exhausted. This is what replaces recursion over the data. */
static void kqvm_copy_drain(kqvm_cpu_t* src_cpu, kqvm_cpu_t* dst_cpu, kqvm_copy_seen_t* seen) {
    /* Resolved once here, not per object: a program that links no map at all
     * never pays for the name lookup more than once per CPU. */
    int has_map = kqvm_map_types(dst_cpu);
    uint32_t next = 0;
    while (next < seen->pending_count && !seen->failed) {
        uint64_t old_addr = seen->pending_src[next];
        uint64_t new_addr = seen->pending_dst[next];
        next++;
        kqvm_type_id_t type_id;
        if (!kqvm_heap_object_type_at(src_cpu->mem, old_addr, &type_id)) {
            continue;
        }
        const kqvm_type_desc_t* desc = kqvm_rtti_get_true(dst_cpu->rtti, type_id);
        if (desc == NULL) {
            continue;
        }
        if (has_map && type_id == dst_cpu->map_type_buckets) {
            /* a map's slots: not a plain array of structs (its `value` may be a number) */
            kqvm_copy_fixup_array_storage(src_cpu, dst_cpu, old_addr, new_addr, seen);
        } else if (desc->kind == KQVM_TDK_ARRAY) {
            kqvm_copy_fixup_array(src_cpu, dst_cpu, old_addr, new_addr, seen);
        } else if (desc->kind == KQVM_TDK_CLASS || desc->kind == KQVM_TDK_STRUCT ||
                   desc->kind == KQVM_TDK_TUPLE) {
            kqvm_copy_fixup_fields(src_cpu, dst_cpu, new_addr, desc, seen, 0);
        } else if (desc->kind == KQVM_TDK_VARIANT) {
            kqvm_copy_fixup_variant(src_cpu, dst_cpu, new_addr, type_id, seen, 0);
        }
        /* A reflection box (lang.reflect.Any) holds the handle of the VM's box of its value
         * (reflect_boxes.h): the copy gets a box of its own, holding a copy of the value in the
         * destination's heap -- so that a clone of a box copies what it holds, and refuses an
         * exclusive object in it, and a box crossing to an actor names a value of that actor. */
        if (type_id == dst_cpu->rtti->reflect_any_class && type_id != 0) {
            uint64_t handle = 0, boxed = 0;
            uint32_t boxed_type = 0;
            uint64_t at = new_addr + dst_cpu->rtti->reflect_any_addr_offset;
            memcpy(&handle, kqvm_mem_ptr(dst_cpu->mem, at), sizeof(handle));
            if (kqvm_reflect_box_get(src_cpu->mem, handle, &boxed, &boxed_type)) {
                seen->ctx_owner = NULL;
                uint64_t copied = kqvm_copy_enqueue(src_cpu, dst_cpu, boxed, seen);
                uint64_t own = kqvm_reflect_box_new(dst_cpu->mem, copied, boxed_type);
                /* the copy owns its own box: the handle it was copied with is given back */
                if (own == 0 || !kqvm_gc_final_own(&dst_cpu->mem->gc, new_addr, KQVM_GC_FINAL_REFLECT_BOX, own)) {
                    seen->failed = 1;
                } else {
                    memcpy(kqvm_mem_ptr(dst_cpu->mem, at), &own, sizeof(own));
                }
            }
        }
        /* STR_VALUE holds no references of its own. */

        /* The map's own `ptr` fields, which no field kind describes. */
        if (has_map) {
            if (type_id == dst_cpu->map_type_header) {
                kqvm_copy_fixup_map_header(src_cpu, dst_cpu, new_addr, seen);
            } else if (type_id == dst_cpu->map_type_buckets) {
                kqvm_copy_fixup_map_buckets(src_cpu, dst_cpu, new_addr, seen);
            }
        }
    }
}

/* One value, copied against an EXISTING `seen` set -- so a map entry's value
 * shares whatever the rest of the graph already copied, instead of starting a
 * second, disconnected copy of it. The queue is NOT drained here: the caller
 * owns that loop. */
static kqvm_val_t kqvm_copy_value_with_seen(kqvm_cpu_t* src_cpu, kqvm_cpu_t* dst_cpu, kqvm_val_t v,
                                           kqvm_copy_seen_t* seen) {
    /* Only a reference-shaped tag can name a heap object. A primitive, an
     * ACTOR_REF (an opaque id, never a heap base) and NONE all pass through. */
    if (v.tag == KQVM_TYPE_ACTOR_REF && v.as.u64 != 0 && seen->mode == KQVM_COPY_FREEZE &&
        kqvm_portable_refuses(KQVM_HELD_ACTOR_REF, KQVM_PORTABLE_FREEZE)) {
        seen->ctx_owner = NULL;
        kqvm_copy_refuse_freeze(src_cpu, seen, kqvm_copy_held_noun(KQVM_HELD_ACTOR_REF));   /* a map's value */
        return v;
    }
    if (v.as.u64 == 0 || v.tag == KQVM_TYPE_ACTOR_REF) {
        return v;
    }
    /* OBJREF too: kqvm holds a map the base library made untyped (`__koloq_map_create`); one that is a
     * map's value stayed the sender's, shared across the actor boundary */
    if (v.tag != KQVM_TYPE_STRING && v.tag != KQVM_TYPE_ADDRESS && v.tag != KQVM_TYPE_OBJREF && v.tag < KQVM_USER_TYPE_ID_START) {
        return v;
    }
    kqvm_val_t out = v;

    if (kqvm_rtti_is_value_composite(src_cpu->rtti, v.tag)) {
        /* A VALUE COMPOSITE (struct/tuple/variant) is addressed by where its
         * bytes happen to sit, which for a local is the STACK -- not a heap
         * block with a header kqvm_copy_enqueue could resolve. Its size comes
         * from the RTTI instead, and the copy always lands on the destination
         * heap, which is what makes it reachable from the other side. */
        uint32_t size = kqvm_rtti_type_size(src_cpu->rtti, v.tag);
        if (size == 0) {
            
            return v;
        }
        size_t copy = kqvm_cpu_heap_alloc(dst_cpu, v.tag, size);
        if (copy == 0) {
            seen->failed = 1;
            return v;
        }
        memcpy(kqvm_mem_ptr(dst_cpu->mem, (uint64_t)copy), kqvm_mem_ptr(src_cpu->mem, v.as.u64), size);
        kqvm_copy_seen_add(seen, v.as.u64, (uint64_t)copy);
        kqvm_copy_fixup_inline(src_cpu, dst_cpu, (uint64_t)copy, v.tag, seen, 0);
        out.as.u64 = (uint64_t)copy;
    } else {
        out.as.u64 = kqvm_copy_enqueue(src_cpu, dst_cpu, v.as.u64, seen);
    }
    return out;
}

kqvm_val_t kqvm_deep_copy_value_ex(kqvm_cpu_t* src_cpu, kqvm_cpu_t* dst_cpu, kqvm_val_t v, int* out_failed) {
    return kqvm_deep_copy_value_mode(src_cpu, dst_cpu, v, KQVM_COPY_PLAIN, out_failed, NULL, 0, NULL, NULL);
}

kqvm_val_t kqvm_deep_copy_value_mode(kqvm_cpu_t* src_cpu, kqvm_cpu_t* dst_cpu, kqvm_val_t v, int mode, int* out_failed,
                                   char* why, size_t why_size, uint64_t** rebuilt, uint32_t* rebuilt_count) {
    return kqvm_deep_copy_value_region_refs(src_cpu, dst_cpu, v, mode, out_failed, why, why_size, rebuilt, rebuilt_count,
                                           NULL, NULL);
}

kqvm_val_t kqvm_deep_copy_value_region_refs(kqvm_cpu_t* src_cpu, kqvm_cpu_t* dst_cpu, kqvm_val_t v, int mode, int* out_failed,
                                          char* why, size_t why_size, uint64_t** rebuilt, uint32_t* rebuilt_count,
                                          uint64_t** region_refs, uint32_t* region_ref_count) {
    kqvm_copy_seen_t seen;
    kqvm_copy_seen_init(&seen);
    seen.mode = mode;
    seen.want_region_refs = region_refs != NULL;
    if (region_refs != NULL) {
        *region_refs = NULL;
        *region_ref_count = 0;
    }
    seen.want_rebuilt = rebuilt != NULL;
    if (rebuilt != NULL) {
        *rebuilt = NULL;
        *rebuilt_count = 0;
    }
    if (!dst_cpu->transit) {   /* a value composite given by value */
        kqvm_rtti_census_note(src_cpu->rtti, v.tag,
                              kqvm_frozen_census_epoch(src_cpu->mem->globals != NULL ? src_cpu->mem->globals->frozen : NULL));
    }
    kqvm_val_t out = kqvm_copy_value_with_seen(src_cpu, dst_cpu, v, &seen);
    kqvm_copy_drain(src_cpu, dst_cpu, &seen);

    /* An allocation failure abandons the copy rather than handing back a
     * half-copied graph: the original is still intact and still the sender's,
     * which is wrong across an actor boundary but VISIBLY so, where a
     * truncated copy would be silently wrong. */
    int failed = seen.failed;
    if (why != NULL && why_size > 0) {
        snprintf(why, why_size, "%s", seen.refused ? seen.why : "");
    }
    if (!failed && mode == KQVM_COPY_MOVE) {
        /* the exclusive objects moved: their originals emptied, their fields zero (a class's vtable
         * word kept), so that an alias kept by the sender reads a null handle, not a shared one */
        for (uint32_t k = 0; k < seen.moved_count; k++) {
            kqvm_obj_header_t* header = kqvm_heap_header(src_cpu->mem, (size_t)seen.moved[k]);
            if (header != NULL && header->payload_size > 8) {
                memset(kqvm_mem_ptr(src_cpu->mem, seen.moved[k] + 8), 0, header->payload_size - 8);
            }
        }
    }
    if (!failed && rebuilt != NULL) {
        *rebuilt = seen.rebuilt;          /* the caller's now: it frees it */
        *rebuilt_count = seen.rebuilt_count;
        seen.rebuilt = NULL;
    }
    if (!failed && region_refs != NULL) {
        *region_refs = seen.region_refs;  /* the caller's now: it frees it */
        *region_ref_count = seen.region_ref_count;
        seen.region_refs = NULL;
    }
    kqvm_copy_seen_destroy(&seen);
    *out_failed = failed;
    return failed ? v : out;
}

/* ---- The arrays inside a copied value ------------------------------------
 *
 * An array is a value wherever it sits (09-arrays.md 9.1): copying a value
 * copies every array it holds, through struct
 * and tuple fields and a variant's active arm, at any depth, and an array of
 * arrays copies its elements the same way. A class instance, a map and a
 * string held inside stay shared.
 *
 * Not the walker above. That one follows every reference and keeps a `seen`
 * table so that sharing and cycles survive a `clone`. Following arrays only,
 * the walk is a tree: an array cannot hold itself through structs, tuples and
 * variants, so there is no cycle to detect. Its depth is the DATA's, though: a
 * recursive variant (`struct Add { args : array<Expr> }`) nests an array in an
 * array's element as deep as the tree it holds. So each array copied goes to a
 * worklist, its elements walked when it is taken from it, and the C recursion
 * only follows the inline composites of one element or one value -- bounded by
 * how deep the declarations nest (KQVM_COPY_MAX_TYPE_DEPTH), counted from 0
 * again for each array. Past that bound the walk answers KQVM_ARRCOPY_TOO_DEEP.
 *
 * The caller suspends collections (gc_suspended) for the whole walk: the
 * copies are held only by the value being built until it is stored. An
 * allocation that fails (an array, or the worklist) returns KQVM_ARRCOPY_HEAP,
 * the caller drops what it built, signals the exhaustion and retries its
 * instruction after a compaction, as OBJ_CLONE does. */

/* The arrays copied whose elements are still the originals' (LIFO): in `local` until it is
 * full, then on the C heap. */
#define KQVM_ARRCOPY_LOCAL 32
typedef struct kqvm_arrcopy_work {
    uint64_t* arrays;
    uint32_t count;
    uint32_t capacity;
    uint64_t local[KQVM_ARRCOPY_LOCAL];
} kqvm_arrcopy_work_t;

static void kqvm_arrcopy_work_init(kqvm_arrcopy_work_t* work) {
    work->arrays = work->local;
    work->count = 0;
    work->capacity = KQVM_ARRCOPY_LOCAL;
}

static int kqvm_arrcopy_push(kqvm_arrcopy_work_t* work, uint64_t arr) {
    if (work->count == work->capacity) {
        uint32_t next = work->capacity * 2u;
        uint64_t* grown;
        if (work->arrays == work->local) {
            grown = (uint64_t*)malloc(next * sizeof(uint64_t));
            if (grown != NULL) {
                memcpy(grown, work->local, sizeof work->local);
            }
        } else {
            grown = (uint64_t*)realloc(work->arrays, next * sizeof(uint64_t));
        }
        if (grown == NULL) {
            return 0;
        }
        work->arrays = grown;
        work->capacity = next;
    }
    work->arrays[work->count++] = arr;
    return 1;
}

static int kqvm_arrcopy_value(kqvm_cpu_t* cpu, uint8_t* host, kqvm_type_id_t type_id, int depth,
                             kqvm_arrcopy_work_t* work);

static int kqvm_arrcopy_is_array(kqvm_cpu_t* cpu, kqvm_type_id_t type_id) {
    if (type_id < KQVM_USER_TYPE_ID_START) {
        return 0;
    }
    const kqvm_type_desc_t* d = kqvm_rtti_get_true(cpu->rtti, type_id);
    return d != NULL && d->kind == KQVM_TDK_ARRAY;
}

/* A new array with `src`'s elements, queued for its own arrays to be copied. */
static int kqvm_arrcopy_array(kqvm_cpu_t* cpu, uint64_t src, uint64_t* out, kqvm_arrcopy_work_t* work) {
    *out = src;
    if (src == 0) {
        return KQVM_ARRCOPY_OK;
    }
    kqvm_array_view_t view;
    if (!kqvm_array_load(cpu, src, &view)) {
        return KQVM_ARRCOPY_OK; /* not an array header: nothing this walk owns */
    }
    kqvm_val_t copy;
    if (!kqvm_array_create(cpu, view.array_type, view.size, view.size, view.is_indirect, &copy)) {
        return KQVM_ARRCOPY_HEAP;
    }
    kqvm_array_view_t dest;
    if (!kqvm_array_load(cpu, copy.as.u64, &dest)) {
        return KQVM_ARRCOPY_HEAP;
    }
    if (view.size > 0) {
        memcpy(kqvm_obj_at(cpu->mem, dest.elements_off), kqvm_obj_at(cpu->mem, view.elements_off),
               (size_t)view.size * view.elem_size);
    }
    /* its elements walked later, unless none of them can hold an array */
    if ((kqvm_arrcopy_is_array(cpu, view.element_type) || kqvm_rtti_holds_arrays(cpu->rtti, view.element_type)) &&
        !kqvm_arrcopy_push(work, copy.as.u64)) {
        return KQVM_ARRCOPY_HEAP;
    }
    *out = copy.as.u64;
    return KQVM_ARRCOPY_OK;
}

/* The array held in the 8 bytes at `slot` replaced by its copy. */
static int kqvm_arrcopy_slot(kqvm_cpu_t* cpu, uint8_t* slot, kqvm_arrcopy_work_t* work) {
    uint64_t ref = 0;
    memcpy(&ref, slot, sizeof(ref));
    uint64_t copied;
    int st = kqvm_arrcopy_array(cpu, ref, &copied, work);
    if (st == KQVM_ARRCOPY_OK) {
        memcpy(slot, &copied, sizeof(copied));
    }
    return st;
}

/* Each element of the array at `arr` that is an array, or a value composite
 * holding one, made the array's own; the copies queued in turn. */
static int kqvm_arrcopy_elements(kqvm_cpu_t* cpu, uint64_t arr, kqvm_arrcopy_work_t* work) {
    kqvm_array_view_t view;
    if (!kqvm_array_load(cpu, arr, &view)) {
        return KQVM_ARRCOPY_OK;
    }
    int elem_is_array = kqvm_arrcopy_is_array(cpu, view.element_type);
    if (!elem_is_array && !kqvm_rtti_holds_arrays(cpu->rtti, view.element_type)) {
        return KQVM_ARRCOPY_OK;
    }
    for (uint32_t i = 0; i < view.size; i++) {
        uint8_t* slot = kqvm_obj_at(cpu->mem, view.elements_off + (uint64_t)i * view.elem_size);
        int st = elem_is_array ? kqvm_arrcopy_slot(cpu, slot, work)
                               : kqvm_arrcopy_value(cpu, slot, view.element_type, 0, work);
        if (st != KQVM_ARRCOPY_OK) {
            return st;
        }
    }
    return KQVM_ARRCOPY_OK;
}

/* The value composite whose bytes are at `host` (a stack slot, a field, an
 * element, or a scratch copy in C memory): each array it holds replaced by
 * its copy. `depth` counts the inline composites crossed, not the arrays. */
static int kqvm_arrcopy_value(kqvm_cpu_t* cpu, uint8_t* host, kqvm_type_id_t type_id, int depth,
                             kqvm_arrcopy_work_t* work) {
    if (depth > KQVM_COPY_MAX_TYPE_DEPTH) {
        return KQVM_ARRCOPY_TOO_DEEP;
    }
    if (!kqvm_rtti_holds_arrays(cpu->rtti, type_id)) {
        return KQVM_ARRCOPY_OK;
    }
    const kqvm_type_desc_t* d = kqvm_rtti_get_true(cpu->rtti, type_id);
    if (d == NULL) {
        return KQVM_ARRCOPY_OK;
    }
    if (d->kind == KQVM_TDK_STRUCT || d->kind == KQVM_TDK_TUPLE) {
        for (uint32_t i = 0; i < d->field_count; i++) {
            int64_t off;
            if (!kqvm_rtti_own_field_offset(cpu->rtti, d, i, &off)) {
                continue;
            }
            kqvm_type_id_t ft = d->fields[i].type_id;
            int st = kqvm_arrcopy_is_array(cpu, ft) ? kqvm_arrcopy_slot(cpu, host + off, work)
                                                   : kqvm_arrcopy_value(cpu, host + off, ft, depth + 1, work);
            if (st != KQVM_ARRCOPY_OK) {
                return st;
            }
        }
    } else if (d->kind == KQVM_TDK_VARIANT) {
        uint32_t tag = 0;
        memcpy(&tag, host, sizeof(tag));
        kqvm_type_id_t arm;
        /* a variant named by a typedef (a sum type): its arms are the variant's */
        if (tag == 0 || !kqvm_rtti_variant_type_by_tag(cpu->rtti, kqvm_rtti_true_type_id(cpu->rtti, type_id), tag, &arm)) {
            return KQVM_ARRCOPY_OK;
        }
        uint8_t* payload = host + sizeof(uint32_t);
        return kqvm_arrcopy_is_array(cpu, arm) ? kqvm_arrcopy_slot(cpu, payload, work)
                                              : kqvm_arrcopy_value(cpu, payload, arm, depth + 1, work);
    }
    return KQVM_ARRCOPY_OK;
}

/* The queued copies' own arrays copied, until none is left or a step fails. */
static int kqvm_arrcopy_drain(kqvm_cpu_t* cpu, kqvm_arrcopy_work_t* work, int st) {
    while (st == KQVM_ARRCOPY_OK && work->count > 0) {
        st = kqvm_arrcopy_elements(cpu, work->arrays[--work->count], work);
    }
    if (work->arrays != work->local) {
        free(work->arrays);
    }
    return st;
}

int kqvm_copy_arrays_in_value(kqvm_cpu_t* cpu, uint8_t* host, kqvm_type_id_t type_id) {
    kqvm_arrcopy_work_t work;
    kqvm_arrcopy_work_init(&work);
    return kqvm_arrcopy_drain(cpu, &work, kqvm_arrcopy_value(cpu, host, type_id, 0, &work));
}

int kqvm_copy_arrays_in_elements(kqvm_cpu_t* cpu, uint64_t arr) {
    kqvm_arrcopy_work_t work;
    kqvm_arrcopy_work_init(&work);
    return kqvm_arrcopy_drain(cpu, &work, kqvm_arrcopy_elements(cpu, arr, &work));
}
