/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
#ifndef KQVM_TYPES_H
#define KQVM_TYPES_H

/* Value representation (the type ids: doc/format/rtti.md).
 *
 * kqvm_val_t is a compact tagged struct, NOT a NaN-boxed 48-bit-payload
 * word: Koloq has real INT64/UINT64 primitives used pervasively (hashes,
 * timestamps, sizes) that a 48-bit payload would silently truncate, so
 * classic NaN-boxing is not viable here. `tag` is the files' type id
 * numbering (0-18 for the primitives a compiler emits, 19-20 for the
 * runtime-only INTERIOR and OBJREF, 255 for NONE, >=0x100 for a
 * user/composite type id) rather than a coarser VM-level kind, because
 * compiled bytecode embeds these exact numeric ids in its operands.
 */

#include <stddef.h>
#include <stdint.h>
#include <string.h>

typedef uint32_t kqvm_type_id_t;

enum {
    KQVM_TYPE_INT8      = 0,
    KQVM_TYPE_INT16     = 1,
    KQVM_TYPE_INT32     = 2,
    KQVM_TYPE_INT64     = 3,
    KQVM_TYPE_UINT8     = 4,
    KQVM_TYPE_UINT16    = 5,
    KQVM_TYPE_UINT32    = 6,
    KQVM_TYPE_UINT64    = 7,
    KQVM_TYPE_FLOAT32   = 8,
    KQVM_TYPE_FLOAT64   = 9,
    KQVM_TYPE_BOOL      = 10,
    KQVM_TYPE_CHAR      = 11,
    KQVM_TYPE_STRING    = 12,  /* 8-byte heap-address reference to a STR_VALUE block */
    KQVM_TYPE_STR_VALUE = 13,  /* variable-length heap-block kind; never a slot/register tag itself */
    KQVM_TYPE_POOL      = 14,
    KQVM_TYPE_ADDRESS   = 15,
    KQVM_TYPE_WCHAR     = 16,
    KQVM_TYPE_ACTOR_REF = 17,
    KQVM_TYPE_FUTURE    = 18,
    /* An address INSIDE an object -- what `lea` through a register,
     * `array_item_addr` and a `self` adjusted into a second parent produce.
     * Never a root (its owner holds the object), never read as an object by
     * the collector or the debugger; the compactor moves it with its
     * block. Runtime-only: it never reaches a file, and a typed store
     * into an `address` cell turns it into a plain ADDRESS -- which the
     * root validation build reports if it ever happens. */
    KQVM_TYPE_INTERIOR  = 19,
    /* A reference to the START of a heap object that VM code
     * holds -- a native's temporary root in its reply slot (reflection),
     * whatever the object's type (a class, or a box of a value). Traced by
     * the object's header, like a heap `ptr` field. Runtime-only, never
     * emitted by a compiler: `address` itself is opaque as a root. */
    KQVM_TYPE_OBJREF    = 20,

    KQVM_TYPE_NONE      = 255,  /* unset register/type sentinel */

    KQVM_USER_TYPE_ID_START = 0x100  /* struct/class/enum/variant/actor ids start here */
};

/* The most entries a program's type table can have: the user type ids are below
 * KQVM_USER_TYPE_ID_START + KQVM_TYPE_TABLE_MAX. A type id is 32 bits, as in the files; the
 * table is allocated once, when the program loads (`kqvm --type-table`), never moved. */
#define KQVM_TYPE_TABLE_MAX (1u << 20)

/* Whether a file may name the type `t`: as a type operand (`cast`, `istype`, `narrow`, a map's
 * value type) or as the type of a constant. The VM's own tags are refused -- a string block's
 * kind, a pool string, an address inside an object, an object a native holds, the unset
 * sentinel, the ids nothing defines, a message's transfer (KQVM_TYPE_TRANSFER): a value retagged with one
 * is read as what it is not, a transfer as a C pointer the receiver frees. */
static inline int kqvm_type_id_nameable(uint32_t t) {
    if (t >= KQVM_USER_TYPE_ID_START) {
        return t - KQVM_USER_TYPE_ID_START < KQVM_TYPE_TABLE_MAX;
    }
    return t <= KQVM_TYPE_STRING || (t >= KQVM_TYPE_ADDRESS && t <= KQVM_TYPE_FUTURE);
}

typedef struct kqvm_val {
    kqvm_type_id_t tag;
    union {
        int64_t  i64;
        uint64_t u64;
        double   f64;
        float    f32;
    } as;
} kqvm_val_t;

/* Object header: precedes every heap-allocated object's payload address.
 * `type_id` indexes the RTTI descriptor table: an object's type is read
 * from the object itself, in O(1), with no side table keyed by address.
 * The free-list allocator keeps its metadata in band the same way:
 * KQVM_HEAP_FREE_TYPE_ID (below) marks a FREE block, whose payload holds
 * the allocator's intrusive free-list links (see memory.c), not object
 * data.
 *
 * `block_size` is the total byte span of this block -- header, payload
 * capacity (which may exceed `payload_size` if the allocator didn't
 * split a matching free block's slack, or was rounded up to the minimum
 * free-list-node size), and the 4-byte boundary-tag footer at the very
 * end (a copy of `block_size`, letting `kqvm_heap_free` find the
 * immediately-preceding block in O(1) for backward coalescing). Advancing a heap walk by `block_size` (not
 * header+payload_size) is what lets it skip cleanly over free blocks;
 * see cpu.c's kqvm_resolve_heap_value_type.
 *
 * `payload_size` is the logical/requested size (what the object's own
 * semantics -- array length, string length, struct size -- actually
 * use). `generation` (young, mature, old), `mark` and `gc_survived` belong
 * to the collector (gc.h): `gc_survived` counts the collections the object
 * survived in its low bits (KQVM_GC_SURVIVED_MASK) and carries the write
 * barrier's flags in its high bits (KQVM_GC_REMEMBERED, KQVM_GC_HOLDS_YOUNG).
 */
typedef struct kqvm_obj_header {
    uint32_t type_id;
    uint32_t block_size;
    uint32_t payload_size;
    uint8_t  generation;
    uint8_t  mark;
    uint16_t gc_survived;
} kqvm_obj_header_t;

/* The `type_id` a heap block carries while it sits on a free list.
 *
 * It must be a value NO LIVE BLOCK CAN EVER HOLD, and 0 was not one: this
 * enum's own first member is KQVM_TYPE_INT8 = 0, so an `array<int8>` element
 * buffer was allocated with `type_id` 0 and was therefore indistinguishable
 * from a free block. The allocator's coalescing reads exactly that field to
 * decide whether a neighbour can be absorbed, so a live int8 buffer next to a
 * freed block was merged INTO it -- the array's own bytes then being read as
 * free-list links. It crashed inside the collector's sweep, several
 * allocations later, with nothing left to point at the array.
 *
 * 0xFFFFFFFF cannot collide: primitive ids stop at KQVM_TYPE_OBJREF (20),
 * KQVM_TYPE_NONE is 255, and user ids run upward from KQVM_USER_TYPE_ID_START
 * (0x100) but are 16-bit on the wire (kqvm_array_load reads the array type as
 * a uint16), so no id reaches anywhere near it.
 */
#define KQVM_HEAP_FREE_TYPE_ID 0xFFFFFFFFu

/* Byte size of a primitive type's VALUE portion only. Returns 0 for
 * STR_VALUE (variable length) and for any non-primitive id (>=0x100: a
 * composite's size comes from its RTTI descriptor).
 */
static inline size_t kqvm_primitive_size(kqvm_type_id_t type_id) {
    /* Table for the 20 primitive ids (asked on every stack slot
     * and every typed memory access). */
    static const uint8_t table[21] = {
        1, 2, 4, 8,   /* INT8 INT16 INT32 INT64 */
        1, 2, 4, 8,   /* UINT8 UINT16 UINT32 UINT64 */
        4, 8,         /* FLOAT32 FLOAT64 */
        1, 1,         /* BOOL CHAR */
        8, 0,         /* STRING STR_VALUE */
        8, 8,         /* POOL ADDRESS */
        4,            /* WCHAR */
        8, 8,         /* ACTOR_REF FUTURE */
        8,            /* INTERIOR */
        8,            /* OBJREF */
    };
    if (type_id < 21) {
        return table[type_id];
    }
    /* User/composite type ids: every registered kind is a reference type
     * whose root type is ADDRESS -- 8 bytes on the wire (rtti.md 5.3).
     * Not correct for a composite VALUE type, which kqvm_rtti_type_size
     * sizes from its own layout -- callers that can meet one ask RTTI. */
    return (type_id >= KQVM_USER_TYPE_ID_START) ? 8 : 0;
}

/* A value in the arena's stack slots (a native's arguments and reply, the start of an
 * actor's message): its type tag, KQVM_SLOT_TAG_BYTES bytes, then its value. */
#define KQVM_SLOT_TAG_BYTES 4u
/* A slot's size for a value of `width` bytes: the tag and the value, rounded up to 4. */
#define KQVM_SLOT_SIZE(width) ((KQVM_SLOT_TAG_BYTES + (size_t)(width) + 3u) & ~(size_t)3u)

/* Byte size of a primitive value's full on-stack slot: KQVM_SLOT_SIZE of its value. Only the
 * VM reads these slots (no instruction addresses them). A composite's (>=0x100) slot size
 * comes from its RTTI descriptor.
 */
static inline size_t kqvm_primitive_slot_size(kqvm_type_id_t type_id) {
    static const uint8_t table[20] = {
        8, 8, 8, 12,  8, 8, 8, 12,  8, 12,  8, 8,  12, 4,  12, 12,  8,  12, 12,  12,
    };
    if (type_id < 20) {
        return table[type_id];
    }
    if (type_id == KQVM_TYPE_NONE) {
        /* A register never written holds no value, and is still pushed and
         * popped -- saved around a call made while a result register is
         * reserved but not yet assigned (`a or f(x)`). Its slot is the tag
         * alone, KQVM_SLOT_TAG_BYTES. Sized 0, the push wrote that
         * tag over the tag of the slot above, and every pop that followed
         * read the same slot again. */
        return KQVM_SLOT_TAG_BYTES;
    }
    size_t value_size = kqvm_primitive_size(type_id);
    if (value_size == 0) {
        return 0; /* unknown / composite: not resolvable here */
    }
    return KQVM_SLOT_SIZE(value_size);
}

/* Little-endian value codec, inline (out of line, in value.c, they
 * were ~10% of a call-heavy profile, one call per stack slot
 * pushed/popped). Semantics: kqvm_val_decode
 * sign-/zero-extends `kqvm_primitive_size(type_id)` bytes at `src` into a
 * properly typed kqvm_val_t (a naive fixed-width memcpy would read a
 * negative int32 back as a large positive int64); kqvm_val_encode writes
 * the same bytes back. Both are shared by the IMM operand decoder, the
 * stack-slot codec (memory.c) and every MEM access, so they never drift.
 * On a little-endian host the wire order IS the host order: the fixed-
 * width memcpy in each case compiles to a single (possibly unaligned)
 * load/store; the byte loops stay the portable path for big-endian hosts.
 */
#if defined(__BYTE_ORDER__) && defined(__ORDER_LITTLE_ENDIAN__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
#define KQVM_HOST_LITTLE_ENDIAN 1
#else
#define KQVM_HOST_LITTLE_ENDIAN 0
#endif

static inline uint64_t kqvm_read_le(const uint8_t* src, size_t width) {
    uint64_t v = 0;
#if KQVM_HOST_LITTLE_ENDIAN
    memcpy(&v, src, width);
#else
    for (size_t i = 0; i < width; i++) {
        v |= ((uint64_t)src[i]) << (8 * i);
    }
#endif
    return v;
}

static inline void kqvm_write_le(uint8_t* dst, uint64_t bits, size_t width) {
#if KQVM_HOST_LITTLE_ENDIAN
    memcpy(dst, &bits, width);
#else
    for (size_t i = 0; i < width; i++) {
        dst[i] = (uint8_t)(bits >> (8 * i));
    }
#endif
}

static inline kqvm_val_t kqvm_val_decode(kqvm_type_id_t type_id, const uint8_t* src) {
    kqvm_val_t v;
    v.tag = type_id;
    v.as.u64 = 0;
    switch (type_id) {
        case KQVM_TYPE_INT8:  v.as.i64 = (int8_t)kqvm_read_le(src, 1);  break;
        case KQVM_TYPE_INT16: v.as.i64 = (int16_t)kqvm_read_le(src, 2); break;
        case KQVM_TYPE_INT32: v.as.i64 = (int32_t)kqvm_read_le(src, 4); break;
        case KQVM_TYPE_INT64: v.as.i64 = (int64_t)kqvm_read_le(src, 8); break;
        case KQVM_TYPE_UINT8:  v.as.u64 = kqvm_read_le(src, 1); break;
        case KQVM_TYPE_UINT16: v.as.u64 = kqvm_read_le(src, 2); break;
        case KQVM_TYPE_UINT32: v.as.u64 = kqvm_read_le(src, 4); break;
        case KQVM_TYPE_UINT64: v.as.u64 = kqvm_read_le(src, 8); break;
        case KQVM_TYPE_FLOAT32: { uint32_t bits = (uint32_t)kqvm_read_le(src, 4); memcpy(&v.as.f32, &bits, 4); break; }
        case KQVM_TYPE_FLOAT64: { uint64_t bits = kqvm_read_le(src, 8); memcpy(&v.as.f64, &bits, 8); break; }
        case KQVM_TYPE_BOOL:  v.as.u64 = kqvm_read_le(src, 1); break;
        case KQVM_TYPE_CHAR:  v.as.u64 = kqvm_read_le(src, 1); break;
        case KQVM_TYPE_WCHAR: v.as.u64 = kqvm_read_le(src, 4); break;
        case KQVM_TYPE_STRING:
        case KQVM_TYPE_POOL:
        case KQVM_TYPE_ADDRESS:
        case KQVM_TYPE_INTERIOR: /* an address inside an object: 8 bytes, as kqvm_val_encode writes it */
        case KQVM_TYPE_OBJREF:
        case KQVM_TYPE_ACTOR_REF:
        case KQVM_TYPE_FUTURE:
            v.as.u64 = kqvm_read_le(src, 8);
            break;
        default:
            /* User/composite type ids (>= KQVM_USER_TYPE_ID_START): an 8-byte
             * heap address (every registered kind is a reference type).
             * STR_VALUE (variable-length, size 0) decodes nothing. */
            if (type_id >= KQVM_USER_TYPE_ID_START) {
                v.as.u64 = kqvm_read_le(src, 8);
            }
            break;
    }
    return v;
}

/* Inlined into every caller under gcc: left a call there, it was 16 % of an allocating loop's
 * time (`cmp_class` under perf). */
#if defined(__GNUC__) && !defined(__clang__)
__attribute__((always_inline))
#endif
static inline void kqvm_val_encode(kqvm_val_t v, uint8_t* dst) {
    switch (v.tag) {
        case KQVM_TYPE_FLOAT32: { uint32_t bits; memcpy(&bits, &v.as.f32, 4); kqvm_write_le(dst, bits, 4); break; }
        case KQVM_TYPE_FLOAT64: { uint64_t bits; memcpy(&bits, &v.as.f64, 8); kqvm_write_le(dst, bits, 8); break; }
        case KQVM_TYPE_INT8: case KQVM_TYPE_UINT8: case KQVM_TYPE_BOOL: case KQVM_TYPE_CHAR:
            kqvm_write_le(dst, v.as.u64, 1); break;
        case KQVM_TYPE_INT16: case KQVM_TYPE_UINT16:
            kqvm_write_le(dst, v.as.u64, 2); break;
        case KQVM_TYPE_INT32: case KQVM_TYPE_UINT32: case KQVM_TYPE_WCHAR:
            kqvm_write_le(dst, v.as.u64, 4); break;
        case KQVM_TYPE_STR_VALUE:
            break;
        default:
            kqvm_write_le(dst, v.as.u64, kqvm_primitive_size(v.tag));
            break;
    }
}

kqvm_val_t kqvm_val_none(void);
kqvm_val_t kqvm_val_bool(int b);
kqvm_val_t kqvm_val_i64(kqvm_type_id_t exact_int_tag, int64_t v);
kqvm_val_t kqvm_val_u64(kqvm_type_id_t exact_uint_tag, uint64_t v);
kqvm_val_t kqvm_val_f32(float v);
kqvm_val_t kqvm_val_f64(double v);
kqvm_val_t kqvm_val_address(kqvm_type_id_t tag, uint64_t offset);

/* Range tests over the contiguous primitive id layout above (signed 0-3,
 * unsigned 4-7, float 8-9) -- inline, because the arithmetic, compare
 * and cast paths ask these on every execution: out-of-line switch
 * versions were three of the top-ten entries in a tight integer loop's
 * profile. */
static inline int kqvm_type_is_signed_int(kqvm_type_id_t type_id) {
    return type_id <= KQVM_TYPE_INT64;
}
static inline int kqvm_type_is_unsigned_int(kqvm_type_id_t type_id) {
    return type_id >= KQVM_TYPE_UINT8 && type_id <= KQVM_TYPE_UINT64;
}
static inline int kqvm_type_is_float(kqvm_type_id_t type_id) {
    return type_id == KQVM_TYPE_FLOAT32 || type_id == KQVM_TYPE_FLOAT64;
}

/* Human-readable name for debugging/tests; "user#<id>" for composite ids. */
const char* kqvm_type_name(kqvm_type_id_t type_id);

#endif /* KQVM_TYPES_H */
