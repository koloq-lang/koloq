/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "kqvm/reflect_boxes.h"
#include "kqvm/actor.h"
#include "kqvm/cpu.h"
#include "kqvm/gc.h"
#include "kqvm/dynlib.h"
#include "kqvm/profile.h"
#include "kqvm/map_layout.h"
#include "kqvm/memory.h"
#include "kqvm/frozen.h"
#include "kqvm/pal.h"

/* Per-thread state and the relaxed counters of KQVM_GC_REPORT: GCC/Clang builtins, or what
 * MSVC offers for them (no __thread, no __atomic_*). */
#if defined(_MSC_VER)
#include <intrin.h>
#define KQVM_THREAD_LOCAL __declspec(thread)
#define KQVM_ATOMIC_ADD(p, v) ((void)_InterlockedExchangeAdd64((volatile __int64*)(p), (__int64)(v)))
#else
#define KQVM_THREAD_LOCAL __thread
#define KQVM_ATOMIC_ADD(p, v) ((void)__atomic_fetch_add((p), (v), __ATOMIC_RELAXED))
#endif

/* KQVM_GC_REPORT: the phases of the collection in progress on this thread (kqvm_gc_collect_roots
 * sets them, kqvm_gc_try_mark_header counts the objects it marks) */
static KQVM_THREAD_LOCAL uint64_t gc_cur_reset_ns, gc_cur_mark_ns, gc_cur_marked;

/* The generational marks and the write barrier, per thread -- each actor collects its own heap:
 *   gc_young_only  a young mark: an object that is not young counts as marked (not entered);
 *                  what it holds is reached through the remembered set
 *   gc_rebuild     a full mark rebuilds the remembered set: an object that is not young and
 *                  holds a young one joins it
 *   gc_container   the payload of the heap object whose content is being walked (0 for a root),
 *                  the one a young object found in it is remembered under */
static KQVM_THREAD_LOCAL int gc_young_only;
static KQVM_THREAD_LOCAL int gc_rebuild;
static KQVM_THREAD_LOCAL uint64_t gc_container;
/* The census of a full mark (rtti.h, kqvm_rtti_census_note): the types imported at run time that it
 * reaches, noted for the release cycle `gc_census_epoch` (0: not a full mark, nothing noted) */
static KQVM_THREAD_LOCAL const kqvm_rtti_table_t* gc_census_rtti;
static KQVM_THREAD_LOCAL uint32_t gc_census_epoch;
/* KQVM_GC_REPORT: the remembered objects young marks walk, and the time of those walks */
static uint64_t gc_rep_remembered;      /* remembered objects walked by young marks, summed */
static uint64_t gc_rep_remembered_ns;   /* the time of those walks */
#include "kqvm/rtti.h"

static void kqvm_gc_scan_content(kqvm_mem_t* mem, const kqvm_rtti_table_t* rtti,
                                 kqvm_type_id_t type_id, uint64_t addr);

/* `[addr, addr + size)` within `[lo, hi)`, written so that an address near 2^64 (a slot
 * holding -1 under a reference type) does not wrap `addr + size` into the range. */
static int kqvm_gc_range_within(uint64_t addr, size_t size, uint64_t lo, uint64_t hi) {
    return addr >= lo && addr <= hi && size <= hi - addr;
}

static int kqvm_gc_in_heap(const kqvm_mem_t* mem, uint64_t addr, size_t size) {
    return kqvm_gc_range_within(addr, size, mem->heap_base, mem->heap_base + mem->heap_used);
}

/* Like kqvm_gc_in_heap, but ALSO accepts an address fully within the
 * shared globals range -- for the two content-scan bounds
 * checks that can genuinely be rooted at a global's own address (a
 * struct/class field, or a variant's own tag), not just at a heap
 * object's. Deliberately NOT used for array-element bounds (an array's
 * own value is always a heap reference, per the VM's ARRAY
 * sizing convention, so its elements can never be global addresses, and widening
 * that check would only obscure the real invariant there).
 */
static int kqvm_gc_in_heap_or_globals(const kqvm_mem_t* mem, uint64_t addr, size_t size) {
    if (mem->globals != NULL && kqvm_gc_range_within(addr, size, 0, (uint64_t)mem->globals->total_size)) {
        return 1;
    }
    /* A composite local or a pushed composite is scanned in
     * place on the stack, so its reference fields are stack addresses. */
    if (kqvm_gc_range_within(addr, size, (uint64_t)mem->stack_base, (uint64_t)mem->stack_top)) {
        return 1;
    }
    return kqvm_gc_in_heap(mem, addr, size);
}

typedef enum {
    KQVM_GC_NOT_AN_OBJECT,  /* `address` isn't exactly a live top-level object's start */
    KQVM_GC_ALREADY_MARKED, /* it is, but a prior step on this same walk already marked it */
    KQVM_GC_FRESHLY_MARKED  /* it is, and this call just marked it for the first time */
} kqvm_gc_mark_result_t;

/* Tries to mark the header at `address` live. On KQVM_GC_FRESHLY_MARKED,
 * *out_type is the object's OWN type (read from its header, never a
 * caller-supplied static type -- see gc.h's file comment on why that
 * correctly handles polymorphism). KQVM_GC_NOT_AN_OBJECT covers both an
 * out-of-range address AND an in-range one that isn't exactly a live
 * object's start (an interior pointer, a stray non-pointer word, or --
 * deliberately -- a value-composite offset nested inline inside another
 * container, which has no header of its own at all).
 */
#ifdef KQVM_HEAP_VALIDATE
/* What the marker is following when it reads a header: set by every root
 * scanner and by the content walk, printed when a typed reference turns out
 * not to be an object start. */
static char g_mark_context[160] = "(none)";
#define KQVM_MARK_CONTEXT(...) snprintf(g_mark_context, sizeof(g_mark_context), __VA_ARGS__)
#else
#define KQVM_MARK_CONTEXT(...) ((void)0)
#endif

static kqvm_gc_mark_result_t kqvm_gc_try_mark_header(kqvm_mem_t* mem, uint64_t address, kqvm_type_id_t* out_type) {
    if (address < mem->heap_base || address >= mem->heap_base + mem->heap_used) {
        /* a frozen value, below heap_base: not traced (it holds nothing of this heap), its block
         * noted as held (for their release) */
        if (address < mem->heap_base && mem->globals != NULL) {
            kqvm_frozen_note_reached(mem->globals->frozen, address);
        }
        return KQVM_GC_NOT_AN_OBJECT;
    }
    /* A typed reference is an object start by construction --
     * every root carries its type, every local is zeroed at its scope's
     * entry (memset after the reservation), an interior address carries
     * KQVM_TYPE_INTERIOR and never comes here -- so the header is read, not
     * looked up: bounds, alignment, a free block. The object-start table is
     * gone from the shipped VM; a validation build keeps it and checks every
     * answer against it. */
    kqvm_type_id_t obj_type;
    if (!kqvm_heap_object_type_at(mem, address, &obj_type)) {
        return KQVM_GC_NOT_AN_OBJECT;
    }
#ifdef KQVM_HEAP_VALIDATE
    {
        kqvm_type_id_t exact;
        if (!kqvm_heap_resolve_object_type(mem, address, &exact)) {
            fprintf(stderr, "[heap] mark: typed reference 0x%llx is not an object start (header says type %u) -- %s\n",
                    (unsigned long long)address, (unsigned)obj_type, g_mark_context);
            abort();
        }
    }
#endif
    kqvm_obj_header_t* h = kqvm_heap_header(mem, (size_t)address);
    if (h->generation == KQVM_GC_GEN_YOUNG) {
        if (gc_container != 0) {
            kqvm_obj_header_t* ch = kqvm_heap_header(mem, (size_t)gc_container);
            ch->gc_survived |= KQVM_GC_HOLDS_YOUNG;    /* the container holds a young object */
            if (gc_rebuild) {
                kqvm_gc_remember(mem, gc_container);  /* young in an older object: remembered */
            }
        }
    } else if (gc_young_only) {
        return KQVM_GC_ALREADY_MARKED;               /* not young: its content is not walked */
    }
    if (h->mark) {
        return KQVM_GC_ALREADY_MARKED;
    }
    h->mark = 1;
    gc_cur_marked++;
    *out_type = obj_type;
    kqvm_rtti_census_note(gc_census_rtti, obj_type, gc_census_epoch);
    return KQVM_GC_FRESHLY_MARKED;
}

/* Marks `address` live and recurses into its content using the type
 * resolved from its OWN header. Always reference-kind: ARRAY, CLASS,
 * and TYPEDEF fields/elements/values are always an 8-byte address to a
 * separately (and independently) allocated object in this VM.
 */
/* How deep the mark descends from object to object before it queues instead: about 200
 * bytes of C stack a level, well inside an actor's thread. */
#define KQVM_GC_MARK_DEPTH 256u

/* Queues an object marked but not scanned; 0 when no memory is left for it. */
static int kqvm_gc_mark_push(kqvm_mem_t* mem, uint64_t address, kqvm_type_id_t type) {
    kqvm_gc_t* gc = &mem->gc;
    if (gc->mark_count + 2u > gc->mark_cap) {
        uint32_t cap = gc->mark_cap > 0 ? gc->mark_cap * 2u : 1024u;
        uint64_t* grown = (uint64_t*)realloc(gc->mark_stack, sizeof(uint64_t) * cap);
        if (grown == NULL) {
            return 0;
        }
        gc->mark_stack = grown;
        gc->mark_cap = cap;
    }
    gc->mark_stack[gc->mark_count++] = address;
    gc->mark_stack[gc->mark_count++] = type;
    return 1;
}

static void kqvm_gc_mark_object(kqvm_mem_t* mem, const kqvm_rtti_table_t* rtti, uint64_t address) {
    kqvm_type_id_t obj_type;
    kqvm_gc_mark_result_t r = kqvm_gc_try_mark_header(mem, address, &obj_type);
    if (r == KQVM_GC_NOT_AN_OBJECT) {
        /* Model B (rtti.h): a view of an object as one of its later bases -- the
         * hidden word it points at gives the object back. Only on the miss:
         * an object start costs what it always did. */
        uint64_t start;
        if (!kqvm_heap_object_start(mem, address, &start) || start == address) {
            return;
        }
        address = start;
        r = kqvm_gc_try_mark_header(mem, address, &obj_type);
    }
    if (r != KQVM_GC_FRESHLY_MARKED) {
        return;
    }
    kqvm_gc_t* gc = &mem->gc;
    if (gc->mark_depth >= KQVM_GC_MARK_DEPTH && kqvm_gc_mark_push(mem, address, obj_type)) {
        return;                                  /* scanned by the outermost mark */
    }
    KQVM_MARK_CONTEXT("content of object 0x%llx of type %u", (unsigned long long)address, (unsigned)obj_type);
    uint64_t outer = gc_container;
    gc_container = address;
    gc->mark_depth++;
    kqvm_gc_scan_content(mem, rtti, obj_type, address);
    gc->mark_depth--;
    gc_container = outer;
    if (gc->mark_depth > 0) {
        return;
    }
    /* the outermost mark: what deeper ones queued, each scanned from depth 1 */
    while (gc->mark_count >= 2u) {
        gc->mark_count -= 2u;
        uint64_t queued = gc->mark_stack[gc->mark_count];
        kqvm_type_id_t queued_type = (kqvm_type_id_t)gc->mark_stack[gc->mark_count + 1u];
        KQVM_MARK_CONTEXT("content of queued object 0x%llx of type %u", (unsigned long long)queued,
                         (unsigned)queued_type);
        gc_container = queued;
        gc->mark_depth++;
        kqvm_gc_scan_content(mem, rtti, queued_type, queued);
        gc->mark_depth--;
        gc_container = outer;
    }
}

void kqvm_gc_mark_value(struct kqvm_mem* mem, const struct kqvm_rtti_table* rtti,
                        kqvm_type_id_t type_id, uint64_t value) {
    kqvm_rtti_census_note(gc_census_rtti, type_id, gc_census_epoch);   /* a typed value: a composite in place */
    if (type_id < KQVM_USER_TYPE_ID_START) {
        if (type_id == KQVM_TYPE_STRING || type_id == KQVM_TYPE_ADDRESS || type_id == KQVM_TYPE_OBJREF) {
            kqvm_gc_mark_object(mem, rtti, value);
        }
        return; /* every other primitive carries no reference */
    }
    if (kqvm_rtti_is_value_composite(rtti, type_id)) {
        /* STRUCT/TUPLE/VARIANT: `value` is the ADDRESS of the composite
         * (a register never holds one). It is either a block of its
         * own, with a header (an `alloc`, a boxed map value), or a
         * composite lying in place with no header at all (a local on
         * the stack, reached from kqvm_gc_stack_mark_sink). Try to mark a
         * header if one exists; ALREADY_MARKED means this exact
         * standalone instance was already fully traced elsewhere on
         * this walk (stop -- cycle/dedup guard). Both FRESHLY_MARKED
         * (a real header, now marked) and NOT_AN_OBJECT (no header --
         * genuinely nested inline) proceed to scan content the same
         * way, since either way nothing has scanned it yet.
         */
        kqvm_type_id_t unused;
        kqvm_gc_mark_result_t r = kqvm_gc_try_mark_header(mem, value, &unused);
        if (r == KQVM_GC_ALREADY_MARKED) {
            return;
        }
        uint64_t outer = gc_container;
        if (r == KQVM_GC_FRESHLY_MARKED) {
            gc_container = value;                  /* a block of its own: the container of what it holds */
        }
        kqvm_gc_scan_content(mem, rtti, type_id, value);
        gc_container = outer;
        return;
    }
    if (kqvm_rtti_holds_id(rtti, type_id)) {
        /* A `future<T>` or a value of an actor class: an identifier (1, 2,
         * 3...), not an address. Followed, an id that falls in the heap had
         * the mark bit written wherever it pointed. */
        return;
    }
    if (!kqvm_rtti_is_reference_field(rtti, type_id)) {
        /* An ENUM, or a typedef of a number: a value, not an address. The
         * frame-register VM's slots keep the enum's own type (`cast r, Ordering`):
         * LESS, -1, was followed as an address, and a slot holding it under the
         * comparator's frame crashed the collector (kqc on kqvm under load). */
        return;
    }
    /* ARRAY / CLASS / TYPEDEF: reference-kind, `value` is the heap
     * address of a separately-allocated object.
     */
    kqvm_gc_mark_object(mem, rtti, value);
}

/* A ROOT value (a register, a stack slot or cell) tagged
 * `address` is opaque -- never followed: a stack, global, code or host
 * address designates no heap object, an interior one is INTERIOR (its owner
 * held by a typed root), and an object is held by a typed root -- its
 * class, `pointer<T>`, or OBJREF for VM code's own temporary roots. A heap
 * or global `ptr` field is not a root: it is still traced by the object it
 * points at. Validated on the corpus with the release, gcstress,
 * compactstress and asan builds before it became the rule. */
static void kqvm_gc_mark_root_value(struct kqvm_mem* mem, const struct kqvm_rtti_table* rtti,
                                   kqvm_type_id_t type_id, uint64_t value) {
    if (type_id == KQVM_TYPE_ADDRESS) {
        return;
    }
    kqvm_gc_mark_value(mem, rtti, type_id, value);
}

/* Reference-kind fields only: whatever kqvm_rtti_is_reference_field says,
 * which is derived from kqvm_rtti_field_storage_size's own layout rule --
 * an 8-byte handle is an address to follow, ENUM (4 bytes) and
 * STRUCT/TUPLE/VARIANT (their own inline size) are not. The rule lives
 * in rtti.c, next to the sizing function it must agree with, and is
 * precomputed per type id once the table is frozen: this walk asks it
 * once per field of every live object on every collection.
 * STRUCT/TUPLE/VARIANT never reach here anyway -- kqvm_gc_mark_field
 * routes them to kqvm_gc_mark_value first. A plain primitive field
 * (INT32, BOOL, ...) is a no-op with no read at all.
 */
static void kqvm_gc_mark_reference_field(kqvm_mem_t* mem, const kqvm_rtti_table_t* rtti,
                                         kqvm_type_id_t field_type_id, uint64_t field_addr) {
    if (!kqvm_rtti_is_reference_field(rtti, field_type_id) || kqvm_rtti_holds_id(rtti, field_type_id) ||
        !kqvm_gc_in_heap_or_globals(mem, field_addr, sizeof(uint64_t))) {
        return;
    }
    uint64_t ref;
    memcpy(&ref, kqvm_mem_ptr(mem, field_addr), sizeof(ref));
    kqvm_gc_mark_object(mem, rtti, ref);
}

/* ARRAY elements and VARIANT payloads: UNLIKE struct/class fields, a
 * value-composite (STRUCT/TUPLE/VARIANT) element/payload IS embedded
 * inline at its own full size (kqvm_rtti_array_element_size; a variant's
 * [tag][payload] layout) -- scanned in place at `field_addr` with no
 * read at all, via kqvm_gc_mark_value (which itself handles "might have
 * its own header (a standalone element) or might not (nested inline)"
 * correctly either way). Everything else (a plain primitive, or any
 * reference-kind type -- STRING/ADDRESS/ARRAY/CLASS/TYPEDEF) reads its
 * stored value first, the same as kqvm_gc_mark_reference_field.
 */
static void kqvm_gc_mark_field(kqvm_mem_t* mem, const kqvm_rtti_table_t* rtti,
                               kqvm_type_id_t field_type_id, uint64_t field_addr) {
    KQVM_MARK_CONTEXT("field of type %u at 0x%llx", (unsigned)field_type_id, (unsigned long long)field_addr);
    if (field_type_id >= KQVM_USER_TYPE_ID_START && kqvm_rtti_is_value_composite(rtti, field_type_id)) {
        /* An inline composite -- a struct field, an array element, a variant
         * payload, a struct local on the stack -- has no header of its own:
         * scanned in place, never offered to the header test. Were it
         * passed to kqvm_gc_mark_value, which tries the header "in
         * case this is a standalone copy", nothing would say no:
         * the bytes before the composite would read as a header and the
         * mark bit would land in data (185_dynlib_own_types, 236_array_extend). */
        kqvm_gc_scan_content(mem, rtti, field_type_id, field_addr);
        return;
    }
    kqvm_gc_mark_reference_field(mem, rtti, field_type_id, field_addr);
}

/* STRUCT/TUPLE: each field's storage size comes from
 * kqvm_rtti_field_storage_size (NOT kqvm_primitive_size -- that gives
 * every user type id a uniform 8 bytes, wrong for ENUM=4 and for
 * STRUCT/TUPLE/VARIANT's own true inline size), align-then-add --
 * matches kqvm_rtti_type_size's own STRUCT/TUPLE case and
 * kqvm_rtti_struct_field_at_offset exactly (both already use the same
 * helper; this walk needs the identical field offsets to land on the
 * same bytes). Uses kqvm_gc_mark_field, not kqvm_gc_mark_reference_field
 * directly, so a STRUCT/TUPLE/VARIANT field is scanned in place at its
 * own offset (kqvm_gc_mark_value) instead of being misread as an 8-byte
 * pointer.
 */
static void kqvm_gc_scan_struct_fields(kqvm_mem_t* mem, const kqvm_rtti_table_t* rtti,
                                       const kqvm_type_desc_t* desc, uint64_t addr) {
    uint32_t current = 0;
    for (uint32_t i = 0; i < desc->field_count; i++) {
        current = (current + 3u) & ~3u;
        kqvm_type_id_t field_type = desc->fields[i].type_id;
        kqvm_gc_mark_field(mem, rtti, field_type, addr + current);
        current += kqvm_rtti_field_storage_size(rtti, field_type);
    }
}

/* ARRAY: INLINE elements sit right after the header in the same
 * allocation (no separate root needed); INDIRECT elements live in a
 * separately-allocated buffer whose header's type_id is the ELEMENT
 * type (kqvm_array_grow allocates it that way), not "one object of that
 * type" -- so it is marked live via kqvm_gc_try_mark_header (protecting
 * it from being swept) rather than kqvm_gc_mark_object (which would
 * misinterpret the buffer's first bytes as a single element's own
 * fields). Either way, every element is then walked individually by the
 * loop below, corrupt-header guarded (stop
 * as soon as an element would read past the carved heap).
 */
static void kqvm_gc_scan_map_entry(kqvm_mem_t* mem, const kqvm_rtti_table_t* rtti, uint64_t addr);

static void kqvm_gc_scan_array(kqvm_mem_t* mem, const kqvm_rtti_table_t* rtti, uint64_t addr) {
    kqvm_array_header_view_t view;
    if (!kqvm_rtti_array_read_header(rtti, mem->buf, addr, &view)) {
        return;
    }

    if (view.is_indirect) {
        uint64_t inline_after_header = addr + KQVM_ARR_INDIRECT_HEADER_SIZE;
        if (view.elements_off != inline_after_header) {
            kqvm_type_id_t unused;
            kqvm_gc_try_mark_header(mem, view.elements_off, &unused);
        }
    }

    if (view.elem_size == 0) {
        return;
    }
    int map_slots = rtti->map_buckets_type_id != 0 && view.array_type == rtti->map_buckets_type_id;
    size_t stride = map_slots ? KQVM_MAP_ENTRY_SIZE : view.elem_size;   /* a map's slots: its own stride */
    for (uint32_t i = 0; i < view.size; i++) {
        uint64_t elem_addr = view.elements_off + (uint64_t)i * stride;
        if (!kqvm_gc_in_heap(mem, elem_addr, stride)) {
            break; /* corrupt size/header guard -- never read past the carved heap */
        }
        if (map_slots) {
            kqvm_gc_scan_map_entry(mem, rtti, elem_addr); /* a map's slot, by its own rules */
        } else {
            kqvm_gc_mark_field(mem, rtti, view.element_type, elem_addr);
        }
    }
}

/* VARIANT: [4-byte tag][payload]; tag 0 means no active value. Reuses
 * kqvm_rtti_variant_type_by_tag (the same lookup CALCB/field-resolution
 * already relies on) instead of re-walking the arm list here.
 */
static void kqvm_gc_scan_variant(kqvm_mem_t* mem, const kqvm_rtti_table_t* rtti,
                                 kqvm_type_id_t variant_id, uint64_t addr) {
    /* addr can be a global's own address (a variant-typed global
     * variable, scanned in place from kqvm_gc_scan_globals) as well as a
     * heap one -- see kqvm_gc_mark_reference_field's identical reasoning. */
    if (!kqvm_gc_in_heap_or_globals(mem, addr, sizeof(uint32_t))) {
        return;
    }
    uint32_t tag;
    memcpy(&tag, kqvm_mem_ptr(mem, addr), sizeof(tag));
    if (tag == 0) {
        return;
    }
    kqvm_type_id_t arm_type;
    if (!kqvm_rtti_variant_type_by_tag(rtti, variant_id, tag, &arm_type)) {
        return;
    }
    kqvm_gc_mark_field(mem, rtti, arm_type, addr + sizeof(uint32_t));
}

/* CLASS: recursively walks `class_id`'s direct parents (each parent's
 * OWN fields, which recurses again into ITS parents, so a multi-level
 * `extends` chain is handled depth-first) THEN `class_id`'s own fields,
 * advancing one shared `*current` cursor the whole way -- exactly
 * mirroring kqvm_rtti_class_size's parent-then-own layout (each parent
 * contributes kqvm_rtti_class_size(parent)-8 bytes, contiguous) and
 * therefore landing on the SAME offsets kqvm_rtti_class_field_at_offset
 * would resolve, by construction (same algorithm, walked forward
 * instead of a point lookup). The leading 8-byte vtable slot is handled
 * once by the caller (kqvm_gc_scan_class), never here -- a parent
 * sub-object contributes its OWN fields only, no vtable slot of its
 * own (there is exactly one vtable pointer per object, at offset 0).
 * Each field's storage size comes from kqvm_rtti_field_storage_size (NOT
 * kqvm_primitive_size -- see kqvm_gc_scan_struct_fields's own updated
 * comment: wrong for ENUM=4 and for STRUCT/TUPLE/VARIANT's own true
 * inline size), matching kqvm_rtti_class_field_at_offset/
 * kqvm_rtti_class_own_fields_size exactly. A class field is routed
 * through kqvm_gc_mark_field (not kqvm_gc_mark_reference_field directly)
 * so a STRUCT/TUPLE/VARIANT field scans in place at its own offset
 * instead of being misread as an 8-byte pointer -- same reasoning as
 * kqvm_gc_scan_struct_fields.
 *
 * Found via a real, previously-undiscovered GC bug: any class with an
 * ENUM field followed by further fields (kqtc's RttiType, the disassembler
 * toolchain library) drifted this cursor by the 4-byte gap between
 * kqvm_primitive_size's wrong uniform 8 and the real 4-byte ENUM storage
 * size for every field from there on -- silently failing to mark (or
 * misreading as a bogus pointer) everything after the enum, until a
 * young GC cycle mid-construction swept a still-live object whose only
 * remaining reference was one of those never-correctly-marked fields.
 * Never caught by the existing test suite: no prior program combined an
 * ENUM class field with enough allocation volume to actually trigger a
 * collection at the right moment -- kqdis.kqx (toolchain/tools/kqdis),
 * never part of the regression corpus, was the first real one to.
 */
static void kqvm_gc_scan_class_fields_from(kqvm_mem_t* mem, const kqvm_rtti_table_t* rtti,
                                           kqvm_type_id_t class_id, uint64_t obj_addr,
                                           uint32_t* current) {
    const kqvm_type_desc_t* desc = kqvm_rtti_get(rtti, class_id);
    if (desc == NULL || desc->kind != KQVM_TDK_CLASS) {
        return;
    }

    int later = 0;
    for (uint32_t i = 0; i < desc->parent_count; i++) {
        const kqvm_type_desc_t* pd = kqvm_rtti_get(rtti, desc->parent_type_ids[i]);
        if (pd == NULL || pd->kind != KQVM_TDK_CLASS) {
            continue;
        }
        if (later) { /* the hidden word of a later parent (kqvm_rtti_place_parent): not a reference */
            *current = ((*current + 7u) & ~7u) + 8u;
        }
        kqvm_gc_scan_class_fields_from(mem, rtti, desc->parent_type_ids[i], obj_addr, current);
        later = 1;
    }
    for (uint32_t i = 0; i < desc->field_count; i++) {
        *current = (*current + 3u) & ~3u;
        kqvm_type_id_t field_type = desc->fields[i].type_id;
        kqvm_gc_mark_field(mem, rtti, field_type, obj_addr + *current);
        *current += kqvm_rtti_field_storage_size(rtti, field_type);
    }
}

/* P8.2: the walk above and kqvm_gc_scan_struct_fields' replayed from the
 * type's trace list (rtti.h, kqvm_trace_slot_t), built once by
 * kqvm_rtti_freeze from the same rules: no per-field RTTI question, no
 * parent recursion, nothing at all for a field that is neither a reference
 * nor an inline composite. 0 when the type has no list (a table not frozen,
 * a type a `.kqd` import added): the caller walks the fields. */
static int kqvm_gc_scan_trace(kqvm_mem_t* mem, const kqvm_rtti_table_t* rtti,
                             kqvm_type_id_t type_id, uint64_t addr) {
    if (!rtti->facts_valid) {
        return 0;
    }
    size_t idx = (size_t)type_id - KQVM_USER_TYPE_ID_START;
    if (idx >= rtti->trace_range_count || rtti->trace_ranges[idx].count == KQVM_TRACE_NONE) {
        return 0;
    }
    if (rtti->trace_ranges[idx].count == 0) {
        return 1; /* nothing in it to follow */
    }
    const kqvm_trace_slot_t* slot = rtti->trace_slots + rtti->trace_ranges[idx].first;
    const kqvm_trace_slot_t* end = slot + rtti->trace_ranges[idx].count;
    for (; slot < end; slot++) {
        uint64_t field_addr = addr + slot->offset;
        if (slot->inline_type != 0) {
            KQVM_MARK_CONTEXT("field of type %u at 0x%llx", (unsigned)slot->inline_type,
                             (unsigned long long)field_addr);
            kqvm_gc_scan_content(mem, rtti, slot->inline_type, field_addr);
        } else if (kqvm_gc_in_heap_or_globals(mem, field_addr, sizeof(uint64_t))) {
            KQVM_MARK_CONTEXT("field at 0x%llx", (unsigned long long)field_addr);
            uint64_t ref;
            memcpy(&ref, kqvm_mem_ptr(mem, field_addr), sizeof(ref));
            kqvm_gc_mark_object(mem, rtti, ref);
        }
    }
    return 1;
}

static void kqvm_gc_scan_class(kqvm_mem_t* mem, const kqvm_rtti_table_t* rtti,
                               kqvm_type_id_t class_id, uint64_t addr) {
    if (!kqvm_gc_scan_trace(mem, rtti, class_id, addr)) {
        kqvm_gc_mark_reference_field(mem, rtti, KQVM_TYPE_ADDRESS, addr); /* the vtable pointer, offset 0 */
        uint32_t current = 8;
        kqvm_gc_scan_class_fields_from(mem, rtti, class_id, addr, &current);
    }

}

/* A map slot (map_layout.h): used when `meta` says so; `key` a string or 0,
 * `value` the value ITSELF -- a reference only when `val_kind` says so, a
 * number otherwise. Its RTTI declares `value` as `ptr`: read that way, a
 * plain number went to the header test, which reads whatever sits at that
 * address as a header (197_compaction_fragmented_heap). The
 * compactor reads slots the same way (compact.c, kqvm_walk_map_entry). */
static void kqvm_gc_scan_map_entry(kqvm_mem_t* mem, const kqvm_rtti_table_t* rtti, uint64_t addr) {
    uint64_t key, value;
    uint32_t key_kind, val_kind;
    uint32_t meta;
    if (!kqvm_gc_in_heap(mem, addr, KQVM_MAP_ENTRY_SIZE)) {
        return;
    }
    memcpy(&meta, mem->buf + addr + KQVM_MAP_ENTRY_OFF_META, sizeof(meta));
    if (meta == 0) {
        return; /* removed, or not used yet */
    }
    memcpy(&key, mem->buf + addr + KQVM_MAP_ENTRY_OFF_KEY, sizeof(key));
    memcpy(&value, mem->buf + addr + KQVM_MAP_ENTRY_OFF_VALUE, sizeof(value));
    memcpy(&key_kind, mem->buf + addr + KQVM_MAP_ENTRY_OFF_KEY_KIND, sizeof(key_kind));
    memcpy(&val_kind, mem->buf + addr + KQVM_MAP_ENTRY_OFF_VAL_KIND, sizeof(val_kind));
    if (key_kind == KQVM_TYPE_STRING && key != 0) {
        kqvm_gc_mark_object(mem, rtti, key); /* an integer key is the number itself */
    }
    kqvm_type_id_t vk = (kqvm_type_id_t)val_kind;
    int is_ref;
    if (vk >= KQVM_USER_TYPE_ID_START) {
        /* a value composite is held boxed (an object of its own); an enum is
         * its number; a class, an array, a typedef to one: a reference */
        is_ref = kqvm_rtti_is_value_composite(rtti, vk) ||
                 (kqvm_rtti_is_reference_field(rtti, vk) && !kqvm_rtti_holds_id(rtti, vk));
    } else {
        /* OBJREF too: kqvm holds a map made by the base library's `__koloq_map_create` untyped, and a map
         * that is another map's value was swept while that map still held it (the compactor reads OBJREF
         * as precise already, kqvm_walk_classify) */
        is_ref = vk == KQVM_TYPE_STRING || vk == KQVM_TYPE_ADDRESS || vk == KQVM_TYPE_OBJREF;
    }
    if (is_ref && value != 0) {
        kqvm_gc_mark_object(mem, rtti, value);
    }
}

static void kqvm_gc_scan_content(kqvm_mem_t* mem, const kqvm_rtti_table_t* rtti,
                                 kqvm_type_id_t type_id, uint64_t addr) {
    if (type_id != 0 && type_id == rtti->map_header_type_id) {
        /* a map's header (map_layout.h): its entries array and its index */
        uint64_t entries = 0, index = 0;
        if (kqvm_gc_in_heap(mem, addr, KQVM_MAP_HEADER_SIZE)) {
            memcpy(&entries, mem->buf + addr + KQVM_MAP_OFF_BUCKETS, sizeof(entries));
            memcpy(&index, mem->buf + addr + KQVM_MAP_OFF_INDEX, sizeof(index));
            if (entries != 0) {
                kqvm_gc_mark_object(mem, rtti, entries);
            }
            if (index != 0) {
                kqvm_gc_mark_object(mem, rtti, index);
            }
        }
        return;
    }
    const kqvm_type_desc_t* desc = kqvm_rtti_get(rtti, type_id);
    if (desc == NULL) {
        return;
    }

    switch (desc->kind) {
        case KQVM_TDK_TYPEDEF:
            /* Continues the SAME content-scan under the aliased type --
             * not kqvm_gc_mark_value: our caller (kqvm_gc_mark_object or
             * kqvm_gc_mark_value's own value-composite branch) already
             * handled this address's header, so re-entering the
             * mark-header logic here would see "already marked" and
             * wrongly stop before ever actually walking any content.
             */
            if (desc->parent_count > 0) {
                kqvm_gc_scan_content(mem, rtti, desc->parent_type_ids[0], addr);
            }
            break;
        case KQVM_TDK_STRUCT:
        case KQVM_TDK_TUPLE:
            if (!kqvm_gc_scan_trace(mem, rtti, type_id, addr)) {
                kqvm_gc_scan_struct_fields(mem, rtti, desc, addr);
            }
            break;
        case KQVM_TDK_ARRAY:
            kqvm_gc_scan_array(mem, rtti, addr);
            break;
        case KQVM_TDK_VARIANT:
            kqvm_gc_scan_variant(mem, rtti, type_id, addr);
            break;
        case KQVM_TDK_CLASS:
            kqvm_gc_scan_class(mem, rtti, type_id, addr);
            break;
        default:
            break; /* KQVM_TDK_NONE, or a kind the RTTI table doesn't register at all */
    }
}

/* ---- Root scanning --------------------------------------------------- */

static void kqvm_gc_scan_registers(kqvm_cpu_t* cpu) {
    for (uint32_t i = 0; i < KQVM_REG_COUNT; i++) {
        if (i == KQVM_REG_FP || i == KQVM_REG_SP) {
            continue;
        }
        KQVM_MARK_CONTEXT("register R%u tag %u", (unsigned)i, (unsigned)cpu->r[i].tag);
        kqvm_gc_mark_root_value(cpu->mem, cpu->rtti, cpu->r[i].tag, cpu->r[i].as.u64);
    }
    /* The exception that ended the last message uncaught, which the reply
     * and the onError hook still read. */
    if (cpu->last_uncaught_exc_addr != 0) {
        kqvm_gc_mark_object(cpu->mem, cpu->rtti, cpu->last_uncaught_exc_addr);
    }
    /* The objects an image rebuilt, until its first message gives their `transient` fields again. */
    for (uint32_t i = 0; i < cpu->resume_rebuilt_count; i++) {
        kqvm_gc_mark_object(cpu->mem, cpu->rtti, cpu->resume_rebuilt[i]);
    }
    /* What a blocking native's work made for it on its own thread (a string it
     * read), held here from the wake-up until the native runs again and takes
     * it. The compaction patched it (compact.c) but nothing marked it: the first
     * safepoint after the wake-up slid other objects over it, and a pipe read
     * gave "" under the compaction stress. */
    KQVM_MARK_CONTEXT("pending native value tag %u", (unsigned)cpu->pending_wait_native_value.tag);
    kqvm_gc_mark_root_value(cpu->mem, cpu->rtti, cpu->pending_wait_native_value.tag,
                           cpu->pending_wait_native_value.as.u64);
    /* An actor's state object. A running message holds it as `self` on the
     * stack, but between the allocation of a restarted actor's fresh
     * instance and the messages that initialise it, only this field does. */
    if (cpu->self_actor != NULL && cpu->self_actor->instance_addr != 0 &&
        cpu->mem == &cpu->self_actor->mem) {
        kqvm_gc_mark_object(cpu->mem, cpu->rtti, cpu->self_actor->instance_addr);
    }
}


/* Conservatively scans every 2-byte-aligned word from SP to the stack's
 * top for a value that exactly equals some live heap object's base
 * address -- catching a spilled register or compiler scratch slot the
 * precise walk above can't see (it only knows about NAMED locals/
 * parameters, not anonymous intermediate values). Step size is 2, not
 * 4/8: a pushed slot is [2-byte tag][value] rounded to a 4-byte total,
 * so the VALUE itself starts 2 bytes into its slot -- never on a 4-byte
 * boundary -- and a 4-byte-stepped scan would silently skip every
 * pushed/spilled value while never actually landing on one. A match is
 * promoted to a root only when it is EXACTLY a live object's start
 * (kqvm_heap_resolve_object_type); interior pointers and non-pointer
 * words that don't happen to equal one are ignored. Safe: this can only
 * over-retain (an object kept alive one extra cycle because a stray word
 * equals its address), never free something reachable -- and never write
 * anywhere but in a real object's header, the lookup being exact.
 */
static void kqvm_gc_scan_stack_conservative(kqvm_cpu_t* cpu) {
    kqvm_mem_t* mem = cpu->mem;
    uint64_t sp = cpu->r[KQVM_REG_SP].as.u64;
    uint64_t stack_top = (uint64_t)mem->stack_top;

    for (uint64_t addr = sp; addr + sizeof(uint64_t) <= stack_top; addr += 2) {
        uint64_t word;
        memcpy(&word, mem->buf + addr, sizeof(word));
        /* A word nobody vouches for: exact, by the table or the walk of the
         * blocks -- never the header read a typed reference
         * gets, which would mark data. */
        kqvm_type_id_t t;
        if (kqvm_heap_resolve_object_type(mem, word, &t)) {
            kqvm_gc_mark_object(mem, cpu->rtti, word);
        }
    }
}

/* ---- The tagged slots of the stack ---------------------------------------
 *
 * What a native call pushed on the CPU's stack: each slot [2-byte tag][value]
 * rounded to 4 (memory.h's slot codec; a value composite inline at its RTTI
 * size), so the region parses from SP up with no guessing.
 */
static size_t kqvm_gc_slot_size(const kqvm_rtti_table_t* rtti, kqvm_type_id_t tag) {
    if (tag < KQVM_USER_TYPE_ID_START) {
        return kqvm_primitive_slot_size(tag);
    }
    if (kqvm_rtti_get(rtti, tag) == NULL) {
        return 0; /* no such type: not a slot this VM pushed */
    }
    if (kqvm_rtti_is_value_composite(rtti, tag)) {
        return KQVM_SLOT_SIZE(kqvm_rtti_type_size(rtti, tag));
    }
    return 12u; /* a reference: an 8-byte handle */
}

/* kqvm_gc_stack_sink_t (gc.h): the walk hands every value of the region to a
 * sink with its type and the address of its bytes. Returns 0 when a slot has
 * no size. */
int kqvm_gc_walk_tagged_region(kqvm_cpu_t* cpu, uint64_t lo, uint64_t hi, kqvm_gc_stack_sink_t sink, void* ctx) {
    uint64_t addr = lo;
    while (addr < hi) {
        if (addr + KQVM_SLOT_TAG_BYTES > hi) {
            return 0;
        }
        kqvm_type_id_t tag = kqvm_slot_tag(cpu->mem->buf + addr);
        size_t size = kqvm_gc_slot_size(cpu->rtti, tag);
        if (size == 0 || addr + size > hi) {
            return 0;
        }
        sink(cpu, tag, addr + KQVM_SLOT_TAG_BYTES, ctx);
        addr += size;
    }
    return 1;
}

/* Walks the live stack. The frame-register VM walks its own frames
 * (cpu->stack_walk, vm.h); a CPU without one -- the scratch CPU of a value
 * transfer, a test's -- holds only the tagged slots a native call pushed,
 * walked from SP to the top. Returns 0 when a slot could not be parsed. */
int kqvm_gc_walk_stack(kqvm_cpu_t* cpu, kqvm_gc_stack_sink_t sink, void* ctx) {
    if (cpu->stack_walk != NULL) {
        return cpu->stack_walk(cpu, sink, ctx, cpu->stack_walk_ctx);
    }
    return kqvm_gc_walk_tagged_region(cpu, cpu->r[KQVM_REG_SP].as.u64, (uint64_t)cpu->mem->stack_top, sink, ctx);
}

/* Marks one value of the stack as the register scan marks a register:
 * an inline composite is scanned where it lies (its reference fields are
 * stack addresses, admitted by kqvm_gc_in_heap_or_globals), anything else
 * is read at its width and handed to kqvm_gc_mark_value with its tag,
 * which follows STRING, ADDRESS and every reference-kind user type. */
static void kqvm_gc_stack_mark_sink(kqvm_cpu_t* cpu, kqvm_type_id_t type_id, uint64_t value_addr, void* ctx) {
    (void)ctx;
    KQVM_MARK_CONTEXT("stack value of type %u at sp+%lld", (unsigned)type_id,
                     (long long)(value_addr - cpu->r[KQVM_REG_SP].as.u64));
    if (type_id >= KQVM_USER_TYPE_ID_START && kqvm_rtti_is_value_composite(cpu->rtti, type_id)) {
        kqvm_gc_mark_value(cpu->mem, cpu->rtti, type_id, value_addr);
        return;
    }
    size_t width = (type_id < KQVM_USER_TYPE_ID_START) ? kqvm_primitive_size(type_id) : 8u;
    if (width == 0 || width > 8) {
        width = 8;
    }
    uint64_t w = 0;
    memcpy(&w, cpu->mem->buf + value_addr, width);
    kqvm_gc_mark_root_value(cpu->mem, cpu->rtti, type_id, w);
}


/* Each class's vtable is a lazily-allocated, heap-tracked block (see
 * kqvm_cpu_get_or_build_vtable/CLASS_INIT), but the ONLY reference to
 * it once built lives in cpu->vtable_cache_addr[] -- a plain C array
 * on kqvm_cpu_t, invisible to every other root scanner above (a class
 * instance's slot-0 vtable pointer keeps the vtable alive for AS LONG
 * AS that instance is reachable, but nothing keeps it alive once every
 * instance of that class becomes unreachable, even though the cache
 * entry itself still points at it). Without pinning it here, a GC
 * cycle frees the vtable, a later allocation reuses that memory, and
 * the next virtual call through the (still cached, now-stale) pointer
 * jumps into garbage. Every cached vtable is therefore a root for as
 * long as it stays in the cache, whether or not an instance of its
 * class is still reachable.
 */
static void kqvm_gc_scan_vtable_cache(kqvm_cpu_t* cpu) {
    for (size_t i = 0; i < cpu->vtable_cache_count; i++) {
        kqvm_gc_mark_object(cpu->mem, cpu->rtti, cpu->vtable_cache_addr[i]);
    }
}

/* One global, by its declared type. A by-value composite (struct, tuple,
 * variant) is stored in place in DATA/BSS: its reference fields are scanned
 * at the global's own address, with no header test, as any inline composite
 * is (kqvm_gc_mark_field). Decoded as a value it would hand the composite's
 * first 8 bytes to the marker as an address, and nothing its fields hold
 * would be marked. */
static void kqvm_gc_mark_global(kqvm_cpu_t* cpu, const kqvm_global_desc_t* g) {
    if (g->type_id >= KQVM_USER_TYPE_ID_START && kqvm_rtti_is_value_composite(cpu->rtti, g->type_id)) {
        kqvm_gc_mark_field(cpu->mem, cpu->rtti, g->type_id, g->address);
        return;
    }
    kqvm_val_t v = kqvm_val_decode(g->type_id, kqvm_mem_ptr(cpu->mem, g->address));
    kqvm_gc_mark_value(cpu->mem, cpu->rtti, v.tag, v.as.u64);
}

/* The globals are the root heap's: an offset stored in one means nothing in
 * an actor's heap, where the same number may fall on another object or in
 * the middle of one. An actor's collection skips them, as its compaction
 * does (kqvm_root_globals). */
static void kqvm_gc_scan_globals(kqvm_cpu_t* cpu) {
    if (cpu->rtti == NULL || (cpu->mem->globals != NULL && cpu->mem->globals->buf != cpu->mem->buf)) {
        return;
    }
    for (size_t i = 0; i < cpu->rtti->global_count; i++) {
        const kqvm_global_desc_t* g = &cpu->rtti->globals[i];
        KQVM_MARK_CONTEXT("global at 0x%llx of type %u", (unsigned long long)g->address, (unsigned)g->type_id);
        kqvm_gc_mark_global(cpu, g);
    }
    /* Every loaded `.kqd`'s globals are roots too: a library string or
     * object held only by a library global must survive. The load
     * imports the library's types into the program's registry and remaps
     * each global's type id (dynlib_load.c, dl_import_types), so every
     * global is decoded and marked exactly through the program's table. */
    if (cpu->dynlibs != NULL) {
        kqvm_dynlib_lock(cpu->dynlibs);
        for (size_t l = 0; l < cpu->dynlibs->lib_count; l++) {
            const kqvm_rtti_table_t* lrtti = &cpu->dynlibs->libs[l]->rtti;
            for (size_t i = 0; i < lrtti->global_count; i++) {
                if (kqvm_dynlib_global_shared(cpu->dynlibs->libs[l], i)) {
                    continue;
                }
                const kqvm_global_desc_t* g = &lrtti->globals[i];
                KQVM_MARK_CONTEXT("library global at 0x%llx of type %u", (unsigned long long)g->address, (unsigned)g->type_id);
                kqvm_gc_mark_global(cpu, g);
            }
        }
        kqvm_dynlib_unlock(cpu->dynlibs);
    }
}

/* Clears every live object's `mark` bit before a new mark phase begins.
 * Needed because kqvm_gc_sweep_generation only clears `mark` for objects
 * whose CURRENT generation matches the generation it was asked to sweep
 * (kqvm_gc_collect_young only touches YOUNG objects, etc.) -- once an
 * object is promoted to MATURE/OLD (kqvm_gc_try_promote, part of that
 * same sweep), no YOUNG-only sweep ever clears its mark bit again. The
 * NEXT mark phase then finds that stale mark=1 and kqvm_gc_try_mark_header
 * reports KQVM_GC_ALREADY_MARKED -- which kqvm_gc_mark_object treats as
 * "already fully scanned on this walk", skipping kqvm_gc_scan_content
 * entirely. For an object whose OWN fields never change after promotion
 * this is harmless (its content was correctly scanned/protected back
 * when it WAS freshly marked). It is NOT harmless for one whose fields
 * DO change afterward -- e.g. an array's own header, promoted once, later
 * grown to a brand-new element buffer (kqvm_array_grow): every collection
 * after promotion sees ALREADY_MARKED for the header and never re-scans
 * it, so the NEW buffer's address is never discovered as a root and gets
 * swept as garbage on a later young collection, even though the array
 * itself remains genuinely reachable. Found via kqdis.kqx (the native
 * disassembler) corrupting a live array's element buffer: a footer write
 * from an unrelated, legitimately-reused allocation landed inside it
 * because the sweep had freed it out from under a still-reachable,
 * promoted array header whose grown `elements_off` was never re-marked.
 *
 * The real fix is a write barrier (record which promoted objects had a
 * field mutated since their last scan, and re-root just those for the
 * next young collection) -- not yet implemented. This resets EVERY
 * object's mark unconditionally instead, so every mark phase re-walks
 * the full reachable graph from roots regardless of generation (only
 * kqvm_gc_sweep_generation's own reclaim step stays generation-filtered).
 * Correct, and cheap relative to kqvm_heap_resolve_object_type's own
 * linear heap walk already paid on every single mark, but not as
 * targeted as a real write barrier would be.
 */
static void kqvm_gc_reset_all_marks(kqvm_mem_t* mem, int forget) {
    size_t cursor = mem->heap_base;
    size_t end = mem->heap_base + mem->heap_used;
    while (cursor < end) {
        kqvm_obj_header_t* h = (kqvm_obj_header_t*)(mem->buf + cursor);
        if (h->block_size == 0 || cursor + h->block_size > end) {
            break; /* corrupt/zero-size guard, matches kqvm_heap_resolve_object_type */
        }
        h->mark = 0;
        if (forget) {
            h->gc_survived &= (uint16_t)(~KQVM_GC_REMEMBERED & 0xFFFFu);   /* the full mark rebuilds the set */
        }
        cursor += h->block_size;
    }
    if (forget) {
        mem->gc.remembered_count = 0;
        mem->gc.remembered_stale = 0;
    }
}

#if KQVM_ENABLE_DEBUG
/* kqvm-dbg: an object a data breakpoint watches stays alive, so its memory
 * never becomes another object's while the watch lasts. */
static void kqvm_gc_scan_debugger_pins(kqvm_cpu_t* cpu) {
    uint64_t pins[64];
    size_t n = kqvm_debug_gc_pins(cpu->mem, pins, sizeof(pins) / sizeof(pins[0]));
    for (size_t i = 0; i < n; i++) {
        kqvm_gc_mark_object(cpu->mem, cpu->rtti, pins[i]);
    }
}
#endif

/* One boxed value of `lang.reflect` (reflect_boxes.h): a root of its heap. */
static void kqvm_gc_mark_box(uint64_t* addr, void* ctx) {
    kqvm_cpu_t* cpu = (kqvm_cpu_t*)ctx;
    kqvm_gc_mark_object(cpu->mem, cpu->rtti, *addr);
}

/* Marks from the roots: the registers, the stack, the globals, what C code holds. */
static void kqvm_gc_scan_roots(struct kqvm_cpu* cpu) {
    gc_container = 0;
    kqvm_gc_scan_registers(cpu);
    /* The stack by its own description, every value marked with its own
     * type. The 2-byte windows stay as the fallback for a stack the walk
     * cannot parse, and every fallback is counted. */
    if (!kqvm_gc_walk_stack(cpu, kqvm_gc_stack_mark_sink, NULL)) {
        cpu->mem->gc.stats.stack_walk_fallbacks += 1;
        kqvm_gc_scan_stack_conservative(cpu);
    }
    kqvm_gc_scan_globals(cpu);
    kqvm_gc_scan_vtable_cache(cpu);
    /* What C code holds across an allocation (kqvm_cpu_root_push) */
    for (size_t i = 0; i < cpu->native_root_count; i++) {
        kqvm_gc_mark_object(cpu->mem, cpu->rtti, cpu->native_roots[i]);
    }
    /* the values `lang.reflect` boxed, while an `Any` holds them */
    kqvm_reflect_box_each(cpu->mem, kqvm_gc_mark_box, cpu);
#if KQVM_ENABLE_DEBUG
    kqvm_gc_scan_debugger_pins(cpu);
#endif
}

/* The full mark: every mark cleared, every object reached from the roots marked; the remembered
 * set is rebuilt from what the walk finds unless `rebuild` is 0 (the verifier's second mark,
 * which must not repair what it checks). */
static void kqvm_gc_full_mark(struct kqvm_cpu* cpu, int rebuild) {
    uint64_t t0 = pal_time_monotonic_ns();
    kqvm_gc_reset_all_marks(cpu->mem, rebuild);
    uint64_t t1 = pal_time_monotonic_ns();
    gc_cur_reset_ns = t1 - t0;
    gc_cur_marked = 0;
    gc_rebuild = rebuild;
    kqvm_gc_scan_roots(cpu);
    gc_rebuild = 0;
    gc_cur_mark_ns = pal_time_monotonic_ns() - t1;
}

void kqvm_gc_collect_roots(struct kqvm_cpu* cpu) {
    kqvm_gc_full_mark(cpu, 1);
}

#ifndef KQVM_GC_VERIFY
#define KQVM_GC_VERIFY 0
#endif
/* KQVM_GC_YOUNG_MARK: a young collection marks the young objects only; the verifier
 * (bin/kqvm_gcverify) checks that choice. -DKQVM_GC_YOUNG_MARK=0 builds a full mark into
 * every collection. */
#ifndef KQVM_GC_YOUNG_MARK
#define KQVM_GC_YOUNG_MARK 1
#endif

#if KQVM_GC_VERIFY || KQVM_GC_YOUNG_MARK
/* The young mark: the marks of young objects are all clear (every sweep clears what it does
 * not sweep); from the roots and the content of the remembered objects, every young object
 * reachable is marked, and no object that is not young is entered. */
static void kqvm_gc_young_mark(struct kqvm_cpu* cpu) {
    kqvm_mem_t* mem = cpu->mem;
    uint64_t t1 = pal_time_monotonic_ns();
    gc_cur_reset_ns = 0;
    gc_cur_marked = 0;
    gc_young_only = 1;
    kqvm_gc_scan_roots(cpu);
    uint64_t r0 = pal_time_monotonic_ns();
    KQVM_ATOMIC_ADD(&gc_rep_remembered, (uint64_t)mem->gc.remembered_count);
    for (uint32_t i = 0; i < mem->gc.remembered_count; i++) {
        uint64_t p = mem->gc.remembered[i];
        kqvm_obj_header_t* h = kqvm_heap_header(mem, (size_t)p);
        gc_container = p;
        kqvm_gc_scan_content(mem, cpu->rtti, (kqvm_type_id_t)h->type_id, p);
    }
    KQVM_ATOMIC_ADD(&gc_rep_remembered_ns, pal_time_monotonic_ns() - r0);
    gc_container = 0;
    gc_young_only = 0;
    gc_cur_mark_ns = pal_time_monotonic_ns() - t1;
}
#endif


#if KQVM_GC_VERIFY
/* The objects of `payload`'s heap whose content holds `target` (the 8-byte words of their
 * payload), for the verifier's report. */
/* Whether `target` is held by an object that is not young (the frontier of a missed chain: the
 * object a write put it in without the barrier); with `print`, those holders are named. */
static const char* kqvm_gc_verify_name(const kqvm_rtti_table_t* rtti, uint32_t t) {
    const kqvm_type_desc_t* d = t >= KQVM_USER_TYPE_ID_START ? kqvm_rtti_get(rtti, (kqvm_type_id_t)t) : NULL;
    const char* n = d != NULL ? kqvm_rtti_string(rtti, d->name_idx) : NULL;
    return n != NULL ? n : "(builtin)";
}

static int kqvm_gc_verify_holders(kqvm_mem_t* mem, const kqvm_rtti_table_t* rtti, uint64_t target, int print) {
    size_t cursor = mem->heap_base;
    size_t end = mem->heap_base + mem->heap_used;
    int shown = 0, old_holder = 0;
    while (cursor < end && shown < 5) {
        kqvm_obj_header_t* h = (kqvm_obj_header_t*)(mem->buf + cursor);
        if (h->block_size == 0 || cursor + h->block_size > end) break;
        if (h->type_id != KQVM_HEAP_FREE_TYPE_ID) {
            size_t payload = cursor + sizeof(kqvm_obj_header_t);
            for (size_t o = 0; o + 8 <= h->payload_size; o += 4) {
                uint64_t w;
                memcpy(&w, mem->buf + payload + o, 8);
                if (w == target && h->mark) {
                    if (h->generation != KQVM_GC_GEN_YOUNG) old_holder = 1;
                    if (print) {
                        fprintf(stderr, "kqvm gc verify:   held at +%zu by object 0x%zx type %u %s generation %u%s\n", o, payload,
                                (unsigned)h->type_id, kqvm_gc_verify_name(rtti, h->type_id), (unsigned)h->generation,
                                (h->gc_survived & KQVM_GC_REMEMBERED) ? " remembered" : "");
                    }
                    shown++;
                    break;
                }
            }
        }
        cursor += h->block_size;
    }
    return old_holder;
}

/* The verifier (`bin/kqvm_gcverify`): the young mark, then the full mark; a young object the
 * full mark reaches and the young mark did not is a write the barrier missed -- named, then the
 * run stops. The collection goes on with the full mark's marks. */
static void kqvm_gc_verified_mark(struct kqvm_cpu* cpu) {
    kqvm_mem_t* mem = cpu->mem;
    if (mem->gc.remembered_stale) {
        kqvm_gc_full_mark(cpu, 1);
        return;
    }
    kqvm_gc_young_mark(cpu);
    size_t cap = 1024, count = 0;
    uint64_t* young = (uint64_t*)malloc(cap * sizeof(uint64_t));
    size_t cursor = mem->heap_base, end = mem->heap_base + mem->heap_used;
    while (cursor < end && young != NULL) {
        kqvm_obj_header_t* h = (kqvm_obj_header_t*)(mem->buf + cursor);
        if (h->block_size == 0 || cursor + h->block_size > end) break;
        if (h->type_id != KQVM_HEAP_FREE_TYPE_ID && h->generation == KQVM_GC_GEN_YOUNG && h->mark) {
            if (count == cap) {
                cap *= 2;
                uint64_t* g = (uint64_t*)realloc(young, cap * sizeof(uint64_t));
                if (g == NULL) { free(young); young = NULL; break; }
                young = g;
            }
            young[count++] = cursor;
        }
        cursor += h->block_size;
    }
    kqvm_gc_full_mark(cpu, 0);
    /* This collection sweeps with the full mark's marks: an object it did not reach is dead, and a
     * young object only it held is freed now -- dropped from the set, it is never walked again
     * (its words would name reused blocks). A live one stays: the check of the next collections
     * still sees a write the barrier missed. (A young collection of its own sweeps with its own
     * marks, and a full mark rebuilds the set from live objects: neither needs this.) */
    uint32_t kept = 0;
    for (uint32_t i = 0; i < mem->gc.remembered_count; i++) {
        uint64_t p = mem->gc.remembered[i];
        kqvm_obj_header_t* rh = kqvm_heap_header(mem, (size_t)p);
        if (rh->mark) {
            mem->gc.remembered[kept++] = p;
        } else {
            rh->gc_survived &= (uint16_t)(~KQVM_GC_REMEMBERED & 0xFFFFu);
        }
    }
    mem->gc.remembered_count = kept;
    if (young == NULL) return;
    size_t k = 0;
    int bad = 0, missed = 0;
    cursor = mem->heap_base;
    while (cursor < end) {
        kqvm_obj_header_t* h = (kqvm_obj_header_t*)(mem->buf + cursor);
        if (h->block_size == 0 || cursor + h->block_size > end) break;
        if (h->type_id != KQVM_HEAP_FREE_TYPE_ID && h->generation == KQVM_GC_GEN_YOUNG && h->mark) {
            while (k < count && young[k] < cursor) k++;
            if (k >= count || young[k] != cursor) {
                uint64_t payload = cursor + sizeof(kqvm_obj_header_t);
                missed++;
                /* the frontier only: a missed object an older one holds (the rest hang from it) */
                if (bad < 3 && kqvm_gc_verify_holders(mem, cpu->rtti, payload, 0)) {
                    fprintf(stderr, "kqvm gc verify: young object 0x%llx type %u %s is live but the young mark missed it "
                            "(a write without the barrier)\n", (unsigned long long)payload, (unsigned)h->type_id,
                            kqvm_gc_verify_name(cpu->rtti, h->type_id));
                    kqvm_gc_verify_holders(mem, cpu->rtti, payload, 1);
                    bad++;
                } else if (missed <= 8) {
                    fprintf(stderr, "kqvm gc verify: missed: young object 0x%llx type %u %s\n", (unsigned long long)payload,
                            (unsigned)h->type_id, kqvm_gc_verify_name(cpu->rtti, h->type_id));
                    kqvm_gc_verify_holders(mem, cpu->rtti, payload, 1);
                }
            }
        }
        cursor += h->block_size;
    }
    free(young);
    if (missed) {
        if (!bad) {
            fprintf(stderr, "kqvm gc verify: %d young objects live and missed by the young mark, none held by an older object "
                    "(held from outside the heap words: a root the young mark does not see?)\n", missed);
        }
        fflush(stderr);
        abort();
    }
}
#endif

/* A young collection's mark. */
static void kqvm_gc_mark_for_young(struct kqvm_cpu* cpu) {
#if KQVM_GC_VERIFY
    kqvm_gc_verified_mark(cpu);
#elif KQVM_GC_YOUNG_MARK
    if (cpu->mem->gc.remembered_stale) {
        kqvm_gc_full_mark(cpu, 1);
    } else {
        kqvm_gc_young_mark(cpu);
    }
#else
    kqvm_gc_full_mark(cpu, 1);
#endif
}

/* ---- Process-wide cost of the collections (KQVM_GC_REPORT) -------------- */

enum { KQVM_GC_KIND_YOUNG, KQVM_GC_KIND_MATURE, KQVM_GC_KIND_OLD, KQVM_GC_KIND_FULL, KQVM_GC_KINDS };
static uint64_t gc_rep_count[KQVM_GC_KINDS];
static uint64_t gc_rep_reset_ns[KQVM_GC_KINDS];
static uint64_t gc_rep_mark_ns[KQVM_GC_KINDS];
static uint64_t gc_rep_sweep_ns[KQVM_GC_KINDS];
static uint64_t gc_rep_heap_bytes[KQVM_GC_KINDS];   /* heap_used summed: what the walks cover */
static uint64_t gc_rep_marked[KQVM_GC_KINDS];       /* objects marked, summed */
static uint64_t gc_rep_young_freed[KQVM_GC_KINDS];

static void kqvm_gc_rep_add(int kind, const kqvm_mem_t* mem, uint64_t sweep_ns, size_t freed) {
    KQVM_ATOMIC_ADD(&gc_rep_count[kind], 1);
    KQVM_ATOMIC_ADD(&gc_rep_reset_ns[kind], gc_cur_reset_ns);
    KQVM_ATOMIC_ADD(&gc_rep_mark_ns[kind], gc_cur_mark_ns);
    KQVM_ATOMIC_ADD(&gc_rep_sweep_ns[kind], sweep_ns);
    KQVM_ATOMIC_ADD(&gc_rep_heap_bytes[kind], (uint64_t)mem->heap_used);
    KQVM_ATOMIC_ADD(&gc_rep_marked[kind], gc_cur_marked);
    KQVM_ATOMIC_ADD(&gc_rep_young_freed[kind], (uint64_t)freed);
}

void kqvm_gc_report(void) {
    static int written = 0;                          /* os.exit writes it before _exit; atexit after a return */
    const char* e = getenv("KQVM_GC_REPORT");
    if (written || e == NULL || e[0] == '\0' || e[0] == '0') return;
    written = 1;
    static const char* names[KQVM_GC_KINDS] = {"young", "mature", "old", "full"};
    fprintf(stderr, "\n=== kqvm gc report (process-wide) ===\n");
    fprintf(stderr, "%-7s %8s %10s %10s %10s %10s %12s %12s %12s\n", "kind", "count", "reset_ms", "mark_ms",
            "sweep_ms", "total_ms", "avg_heap_kb", "avg_marked", "freed");
    uint64_t all = 0;
    for (int k = 0; k < KQVM_GC_KINDS; k++) {
        uint64_t n = gc_rep_count[k];
        uint64_t t = gc_rep_reset_ns[k] + gc_rep_mark_ns[k] + gc_rep_sweep_ns[k];
        all += t;
        fprintf(stderr, "%-7s %8llu %10.1f %10.1f %10.1f %10.1f %12llu %12llu %12llu\n", names[k], (unsigned long long)n,
                gc_rep_reset_ns[k] / 1e6, gc_rep_mark_ns[k] / 1e6, gc_rep_sweep_ns[k] / 1e6, t / 1e6,
                (unsigned long long)(n ? gc_rep_heap_bytes[k] / n / 1024 : 0), (unsigned long long)(n ? gc_rep_marked[k] / n : 0),
                (unsigned long long)gc_rep_young_freed[k]);
    }
    fprintf(stderr, "%-7s %8s %10s %10s %10s %10.1f\n", "all", "", "", "", "", all / 1e6);
    if (gc_rep_count[KQVM_GC_KIND_YOUNG] > 0) {
        fprintf(stderr, "young marks: %llu remembered objects walked on average, %.1f ms in all\n",
                (unsigned long long)(gc_rep_remembered / gc_rep_count[KQVM_GC_KIND_YOUNG]), gc_rep_remembered_ns / 1e6);
    }
}

/* ---- Collection orchestration ----------------------------------------- */

static size_t kqvm_gc_collect_young_body(kqvm_cpu_t* cpu) {
    uint64_t start = pal_time_monotonic_ns();
    kqvm_gc_t* gc = &cpu->mem->gc;

    kqvm_gc_mark_for_young(cpu);
    uint64_t sweep_start = pal_time_monotonic_ns();
    size_t collected = kqvm_gc_sweep_generation(cpu->mem, gc, KQVM_GC_GEN_YOUNG, 1);
    kqvm_gc_rep_add(KQVM_GC_KIND_YOUNG, cpu->mem, pal_time_monotonic_ns() - sweep_start, collected);
#if KQVM_GC_YOUNG_MARK || KQVM_GC_VERIFY
    kqvm_gc_prune_remembered(cpu->mem);
#endif

    gc->stats.gc_young_count += 1;
    gc->stats.gc_time_total += (double)(pal_time_monotonic_ns() - start) / 1e9;

    gc->allocation_since_gc = 0;
    uint64_t live = gc->stats.objects_young + gc->stats.objects_mature + gc->stats.objects_old;
    kqvm_gc_adapt_young_threshold(gc, live);

    gc->young_gc_since_mature += 1;
    if (gc->young_gc_since_mature >= gc->mature_gc_threshold ||
        gc->stats.objects_mature > 2u * gc->mature_after_last + KQVM_GC_YOUNG_THRESHOLD_DEFAULT) {
        kqvm_gc_collect_mature(cpu);
    }

    return collected;
}

/* After a collection that gave the free pages back: where an idle actor counts from (VM defect
 * 165, kqvm_gc_idle_collection_due). */
static void kqvm_gc_mark_pages_given(kqvm_gc_t* gc) {
    gc->idle_allocated_mark = gc->stats.total_allocated;
    gc->idle_live_mark = gc->stats.total_allocated - gc->stats.total_freed;
}

static size_t kqvm_gc_collect_mature_body(kqvm_cpu_t* cpu) {
    uint64_t start = pal_time_monotonic_ns();
    kqvm_gc_t* gc = &cpu->mem->gc;

    kqvm_gc_collect_roots(cpu);
    uint64_t sweep_start = pal_time_monotonic_ns();
    size_t collected = kqvm_gc_sweep_generation(cpu->mem, gc, KQVM_GC_GEN_MATURE, 1);
    kqvm_gc_rep_add(KQVM_GC_KIND_MATURE, cpu->mem, pal_time_monotonic_ns() - sweep_start, collected);
    kqvm_heap_discard_free_pages(cpu->mem); /* whole free pages go back to the system */
    kqvm_gc_mark_pages_given(gc);

    gc->stats.gc_mature_count += 1;
    gc->stats.gc_time_total += (double)(pal_time_monotonic_ns() - start) / 1e9;

    gc->young_gc_since_mature = 0;
    gc->mature_after_last = gc->stats.objects_mature;
    gc->mature_gc_since_old += 1;
    if (gc->mature_gc_since_old >= gc->old_gc_threshold) {
        kqvm_gc_collect_old(cpu);
    }

    return collected;
}

static size_t kqvm_gc_collect_old_body(kqvm_cpu_t* cpu) {
    uint64_t start = pal_time_monotonic_ns();
    kqvm_gc_t* gc = &cpu->mem->gc;

    kqvm_gc_collect_roots(cpu);
    uint64_t sweep_start = pal_time_monotonic_ns();
    size_t collected = kqvm_gc_sweep_generation(cpu->mem, gc, KQVM_GC_GEN_OLD, 1);
    kqvm_gc_rep_add(KQVM_GC_KIND_OLD, cpu->mem, pal_time_monotonic_ns() - sweep_start, collected);
    kqvm_heap_discard_free_pages(cpu->mem); /* whole free pages go back to the system */
    kqvm_gc_mark_pages_given(gc);

    gc->stats.gc_old_count += 1;
    gc->stats.gc_time_total += (double)(pal_time_monotonic_ns() - start) / 1e9;

    gc->mature_gc_since_old = 0;

    return collected;
}

static size_t kqvm_gc_collect_all_body(kqvm_cpu_t* cpu) {
    uint64_t start = pal_time_monotonic_ns();
    kqvm_gc_t* gc = &cpu->mem->gc;

    kqvm_gc_collect_roots(cpu);
    /* OLDEST generation first -- the order matters, and it is the
     * opposite of a YOUNG-first loop, which only works when marks live
     * in an external visited set and promotion is a separate pass, so
     * that sweep order is irrelevant. Here
     * kqvm_gc_sweep_generation both CLEARS a survivor's mark bit and
     * PROMOTES it (kqvm_gc_try_promote) in the same walk. Sweeping YOUNG
     * first would hand the MATURE sweep a set of just-promoted,
     * still-reachable objects whose mark it had itself just cleared --
     * and would free every one of them as "unmarked mature" (then the
     * same again MATURE -> OLD). The trap is rare: this path only runs
     * on the allocator's near-OOM retry (kqvm_cpu_heap_alloc), and the
     * victim must be a promotion-age object reachable only through the
     * heap -- such as the native map's old bucket array, which a rehash
     * keeps reachable only through the map header while it allocates
     * the new one: on a small heap the live bucket array would be freed
     * out from under the map, then freed again. Oldest-first, every
     * object is examined exactly once, with the mark the single mark
     * pass above gave it.
     */
    uint64_t sweep_start = pal_time_monotonic_ns();
    size_t collected = kqvm_gc_sweep_generation(cpu->mem, gc, KQVM_GC_GEN_OLD, 0);
    collected += kqvm_gc_sweep_generation(cpu->mem, gc, KQVM_GC_GEN_MATURE, 0);
    collected += kqvm_gc_sweep_generation(cpu->mem, gc, KQVM_GC_GEN_YOUNG, 1);
    kqvm_gc_rep_add(KQVM_GC_KIND_FULL, cpu->mem, pal_time_monotonic_ns() - sweep_start, collected);
    kqvm_heap_discard_free_pages(cpu->mem); /* whole free pages go back to the system */
    kqvm_gc_mark_pages_given(gc);

    gc->stats.gc_full_count += 1;
    gc->stats.gc_time_total += (double)(pal_time_monotonic_ns() - start) / 1e9;

    gc->allocation_since_gc = 0;
    gc->young_gc_since_mature = 0;
    gc->mature_gc_since_old = 0;

    return collected;
}

/* A stop of the program for a collection: from the outermost collection's start to its end,
 * whatever generations it went on into (stats.pause_*). Stored relaxed: another thread reads
 * them for the program's metrics. */
static void kqvm_gc_pause_store(uint64_t* p, uint64_t v) {
#if defined(_MSC_VER)
    *(volatile uint64_t*)p = v;
#else
    __atomic_store_n(p, v, __ATOMIC_RELAXED);
#endif
}

static void kqvm_gc_pause_begin(kqvm_gc_t* gc) {
    if (gc->pause_depth++ == 0) {
        gc->pause_start_ns = pal_time_monotonic_ns();
    }
}

static void kqvm_gc_pause_end(kqvm_gc_t* gc) {
    if (--gc->pause_depth != 0) {
        return;
    }
    uint64_t now = pal_time_monotonic_ns();
    uint64_t ns = now > gc->pause_start_ns ? now - gc->pause_start_ns : 0;
    kqvm_gc_pause_store(&gc->stats.pause_count, gc->stats.pause_count + 1);
    kqvm_gc_pause_store(&gc->stats.pause_total_ns, gc->stats.pause_total_ns + ns);
    if (ns > gc->stats.pause_max_ns) {
        kqvm_gc_pause_store(&gc->stats.pause_max_ns, ns);
    }
}

/* The profiler sees a collection as a frame `[gc young]` on the stack that triggered it
 * (KQVM_ENABLE_PROFILE only; nothing in any other binary). */
size_t kqvm_gc_collect_young(kqvm_cpu_t* cpu) {
    kqvm_gc_t* gc = &cpu->mem->gc;
    kqvm_gc_pause_begin(gc);
    KQVM_PROFILE_GC_BEGIN(KQVM_PROFILE_GC_YOUNG);
    size_t r = kqvm_gc_collect_young_body(cpu);
    KQVM_PROFILE_HEAP(cpu, KQVM_PROFILE_GC_YOUNG);
    KQVM_PROFILE_GC_END();
    if (KQVM_FLAG_LOAD(&cpu->mem->frozen_collect_wanted)) {
        /* a release cycle of the frozen region waits for this CPU: every generation, this once */
        r += kqvm_gc_collect_old(cpu);
    }
    kqvm_gc_pause_end(gc);
    return r;
}

/* The profiler sees a collection as a frame `[gc mature]` on the stack that triggered it
 * (KQVM_ENABLE_PROFILE only; nothing in any other binary). */
size_t kqvm_gc_collect_mature(kqvm_cpu_t* cpu) {
    kqvm_gc_t* gc = &cpu->mem->gc;
    kqvm_gc_pause_begin(gc);
    KQVM_PROFILE_GC_BEGIN(KQVM_PROFILE_GC_MATURE);
    size_t r = kqvm_gc_collect_mature_body(cpu);
    KQVM_PROFILE_HEAP(cpu, KQVM_PROFILE_GC_MATURE);
    KQVM_PROFILE_GC_END();
    kqvm_gc_pause_end(gc);
    return r;
}

/* The profiler sees a collection as a frame `[gc old]` on the stack that triggered it
 * (KQVM_ENABLE_PROFILE only; nothing in any other binary). */
size_t kqvm_gc_collect_old(kqvm_cpu_t* cpu) {
    kqvm_gc_t* gc = &cpu->mem->gc;
    kqvm_gc_pause_begin(gc);
    KQVM_PROFILE_GC_BEGIN(KQVM_PROFILE_GC_OLD);
    /* every generation marked: the frozen blocks it reaches reported for the epoch it began in */
    kqvm_frozen_region_t* frozen = cpu->mem->globals != NULL ? cpu->mem->globals->frozen : NULL;
    uint64_t epoch = kqvm_frozen_collection_begins(frozen);
    gc_census_rtti = epoch != 0 ? cpu->rtti : NULL;
    gc_census_epoch = (uint32_t)epoch;
    size_t r = kqvm_gc_collect_old_body(cpu);
    gc_census_rtti = NULL;
    gc_census_epoch = 0;
    kqvm_frozen_collection_ends(frozen, cpu->mem, epoch);
    KQVM_PROFILE_HEAP(cpu, KQVM_PROFILE_GC_OLD);
    KQVM_PROFILE_GC_END();
    kqvm_gc_pause_end(gc);
    return r;
}

/* The profiler sees a collection as a frame `[gc full]` on the stack that triggered it
 * (KQVM_ENABLE_PROFILE only; nothing in any other binary). */
size_t kqvm_gc_collect_all(kqvm_cpu_t* cpu) {
    kqvm_gc_t* gc = &cpu->mem->gc;
    kqvm_gc_pause_begin(gc);
    KQVM_PROFILE_GC_BEGIN(KQVM_PROFILE_GC_FULL);
    /* every generation marked: the frozen blocks it reaches reported for the epoch it began in */
    kqvm_frozen_region_t* frozen = cpu->mem->globals != NULL ? cpu->mem->globals->frozen : NULL;
    uint64_t epoch = kqvm_frozen_collection_begins(frozen);
    gc_census_rtti = epoch != 0 ? cpu->rtti : NULL;
    gc_census_epoch = (uint32_t)epoch;
    size_t r = kqvm_gc_collect_all_body(cpu);
    gc_census_rtti = NULL;
    gc_census_epoch = 0;
    kqvm_frozen_collection_ends(frozen, cpu->mem, epoch);
    KQVM_PROFILE_HEAP(cpu, KQVM_PROFILE_GC_FULL);
    KQVM_PROFILE_GC_END();
    kqvm_gc_pause_end(gc);
    return r;
}
