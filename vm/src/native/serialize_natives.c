/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* `serialize` (0x1600-0x160C): the object graph of a value to a portable binary stream and
 * back, driven by the RTTI. The format is doc/format/serialize.md: a header, a table of the
 * types the value reaches -- each by its canonical name, a class or a struct with the names
 * and shapes of its fields --, the root's shape, then the values. It holds no number of this
 * VM's type table: another program with the same types, on another machine, reads it.
 *
 * The reader matches the stream's types with its own BY NAME: a field the stream has and the
 * reader's type has not is read and dropped; a field the reader's type has and the stream has
 * not keeps the value its declaration gives it (the class's `__init_fields__`, run before the
 * fields read are written); a field whose shape changed refuses the stream, naming it. Enum
 * members go by name, variant arms by shape. Maps are written entry by entry, each key and
 * value with its own shape, as the VM keeps them.
 *
 * Every refusal throws a serialize.SerializeException that says what and where. A function,
 * a pointer, a future or an actor has no shape: the writer refuses it, naming the type and
 * the field. `transient` fields are neither written nor read.
 *
 * The decoder runs with collections suspended: every object it made is held only by its
 * table of objects until the result is on the stack (the rule a transfer's copy follows).
 */
#include "kqvm/determinism.h"
#include "kqvm/native.h"

#if KQVM_ENABLE_SERIALIZE
#include "kqvm/opcode.h"
#include "kqvm/map_layout.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "blake3.h"
#include "kqvm/dynlib.h"
#if KQVM_ENABLE_CRYPTO
#include <openssl/evp.h>
#endif
#include "kqvm/frozen.h"
#include "kqvm/actor.h"
#include "kqvm/actor_glue.h"
#include "kqvm/call_context.h"
#include "kqvm/remote.h"
#include "kqvm/vm.h"
#include "kqvm/names.h"

#define KQVM_NATIVE_ID_SERIALIZE_ENCODE 0x1600u
#define KQVM_NATIVE_ID_SERIALIZE_DECODE 0x1601u
#define KQVM_NATIVE_ID_SERIALIZE_PEEK_TYPE_NAME 0x1603u
#define KQVM_NATIVE_ID_SERIALIZE_IMAGE_CAPTURE 0x1604u
#define KQVM_NATIVE_ID_SERIALIZE_IMAGE_NEW_BYTES 0x1605u
#define KQVM_NATIVE_ID_SERIALIZE_IMAGE_RESTORE 0x1606u
#define KQVM_NATIVE_ID_SERIALIZE_IMAGE_STACK_REPORT 0x1607u
#define KQVM_NATIVE_ID_SERIALIZE_LAST_REFUSAL 0x1608u
#define KQVM_NATIVE_ID_SERIALIZE_IMAGE_CAPTURE_ACTOR 0x1609u
#define KQVM_NATIVE_ID_SERIALIZE_IMAGE_SPAWN 0x160Au
#define KQVM_NATIVE_ID_SERIALIZE_IMAGE_CHECKPOINT 0x160Bu
#define KQVM_NATIVE_ID_SERIALIZE_IMAGE_CAPTURE_WAITING 0x160Cu
#define KQVM_NATIVE_ID_SERIALIZE_IMAGE_HASHES 0x160Du
#define KQVM_NATIVE_ID_SERIALIZE_IMAGE_WITHOUT 0x160Eu
#define KQVM_NATIVE_ID_SERIALIZE_IMAGE_MERGE 0x160Fu
#define KQVM_NATIVE_ID_SERIALIZE_IMAGE_REACHED 0x1610u

#define KQVM_SERIALIZE_FORMAT_VERSION 1u
/* In place of an enum member's index: a `#flags` value that is no member, written as the count
 * of its members and their indices (doc/format/serialize.md, section 4). */
#define KQVM_SERIALIZE_ENUM_SET 0xFFFFFFFFu
#define KQVM_SERIALIZE_MAX_DEPTH 64
/* An image is an actor's whole state: deeper, as far as the C stack allows. */
#define IMG_MAX_DEPTH 1024
#define KQVM_SERIALIZE_MAX_OBJECTS (1u << 20)
#define KQVM_SERIALIZE_MAX_TYPES (1u << 16)
#define KQVM_SERIALIZE_MAX_SHAPES (1u << 20)

/* The type table's kinds and the shapes' codes (doc/format/serialize.md, sections 2 and 3):
 * fixed by the format, not the VM's own numbers. */
enum { SZ_CLASS = 1, SZ_STRUCT = 2, SZ_TUPLE = 3, SZ_ENUM = 4, SZ_VARIANT = 5 };
enum {
    SH_BOOL = 1, SH_INT8 = 2, SH_INT16 = 3, SH_INT32 = 4, SH_INT64 = 5,
    SH_UINT8 = 6, SH_UINT16 = 7, SH_UINT32 = 8, SH_UINT64 = 9,
    SH_FLOAT32 = 10, SH_FLOAT64 = 11, SH_CHAR = 12, SH_WCHAR = 13,
    SH_STRING = 20, SH_ARRAY = 21, SH_MAP = 22, SH_TYPE = 23,
    SH_ACTOR = 24, SH_FUNCTION = 25          /* an image's only: an actor reference, a function value */
};

/* A primitive's shape code, 0 for anything else. */
static uint8_t kqvm_serialize_prim_code(kqvm_type_id_t t) {
    switch (t) {
        case KQVM_TYPE_BOOL: return SH_BOOL;
        case KQVM_TYPE_INT8: return SH_INT8;
        case KQVM_TYPE_INT16: return SH_INT16;
        case KQVM_TYPE_INT32: return SH_INT32;
        case KQVM_TYPE_INT64: return SH_INT64;
        case KQVM_TYPE_UINT8: return SH_UINT8;
        case KQVM_TYPE_UINT16: return SH_UINT16;
        case KQVM_TYPE_UINT32: return SH_UINT32;
        case KQVM_TYPE_UINT64: return SH_UINT64;
        case KQVM_TYPE_FLOAT32: return SH_FLOAT32;
        case KQVM_TYPE_FLOAT64: return SH_FLOAT64;
        case KQVM_TYPE_CHAR: return SH_CHAR;
        case KQVM_TYPE_WCHAR: return SH_WCHAR;
        default: return 0;
    }
}

/* The primitive of a shape code, 0 when the code is no primitive. */
static kqvm_type_id_t kqvm_serialize_code_prim(uint8_t code) {
    switch (code) {
        case SH_BOOL: return KQVM_TYPE_BOOL;
        case SH_INT8: return KQVM_TYPE_INT8;
        case SH_INT16: return KQVM_TYPE_INT16;
        case SH_INT32: return KQVM_TYPE_INT32;
        case SH_INT64: return KQVM_TYPE_INT64;
        case SH_UINT8: return KQVM_TYPE_UINT8;
        case SH_UINT16: return KQVM_TYPE_UINT16;
        case SH_UINT32: return KQVM_TYPE_UINT32;
        case SH_UINT64: return KQVM_TYPE_UINT64;
        case SH_FLOAT32: return KQVM_TYPE_FLOAT32;
        case SH_FLOAT64: return KQVM_TYPE_FLOAT64;
        case SH_CHAR: return KQVM_TYPE_CHAR;
        case SH_WCHAR: return KQVM_TYPE_WCHAR;
        default: return 0;
    }
}

/* A primitive's width in a stream (section 4). */
static size_t kqvm_serialize_prim_width(uint8_t code) {
    switch (code) {
        case SH_BOOL: case SH_INT8: case SH_UINT8: case SH_CHAR: return 1;
        case SH_INT16: case SH_UINT16: return 2;
        case SH_INT32: case SH_UINT32: case SH_FLOAT32: case SH_WCHAR: return 4;
        default: return 8;
    }
}
/* ---- Growable output buffer (encoder) -------------------------------- */

typedef struct {
    uint8_t* buf;
    size_t len;
    size_t cap;
    int failed; /* unsupported kind, depth exceeded, or allocation failure */
} kqvm_sbuf_t;

static void kqvm_sbuf_init(kqvm_sbuf_t* b) {
    b->buf = NULL;
    b->len = 0;
    b->cap = 0;
    b->failed = 0;
}

static void kqvm_sbuf_free(kqvm_sbuf_t* b) {
    if (b->buf != NULL) {
        pal_free(b->buf);
    }
    b->buf = NULL;
}

static void kqvm_sbuf_reserve(kqvm_sbuf_t* b, size_t extra) {
    if (b->failed) {
        return;
    }
    if (b->len + extra <= b->cap) {
        return;
    }
    size_t new_cap = (b->cap > 0) ? b->cap * 2 : 256;
    while (new_cap < b->len + extra) {
        new_cap *= 2;
    }
    uint8_t* nb = (uint8_t*)pal_alloc(new_cap);
    if (nb == NULL) {
        b->failed = 1;
        return;
    }
    if (b->buf != NULL) {
        memcpy(nb, b->buf, b->len);
        pal_free(b->buf);
    }
    b->buf = nb;
    b->cap = new_cap;
}

static void kqvm_sbuf_bytes(kqvm_sbuf_t* b, const void* data, size_t n) {
    /* nothing to copy: an empty text's bytes may be a null pointer, and memcpy may not be
     * given one, even for no byte */
    if (n == 0) {
        return;
    }
    kqvm_sbuf_reserve(b, n);
    if (!b->failed) {
        memcpy(b->buf + b->len, data, n);
        b->len += n;
    }
}

/* Little-endian, whatever the host: a stream goes from one machine to
 * another. */
static void kqvm_sbuf_u8(kqvm_sbuf_t* b, uint8_t v) {
    kqvm_sbuf_bytes(b, &v, 1);
}
static void kqvm_sbuf_u16(kqvm_sbuf_t* b, uint16_t v) {
    uint8_t t[2] = { (uint8_t)v, (uint8_t)(v >> 8) };
    kqvm_sbuf_bytes(b, t, 2);
}
static void kqvm_sbuf_u32(kqvm_sbuf_t* b, uint32_t v) {
    uint8_t t[4] = { (uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24) };
    kqvm_sbuf_bytes(b, t, 4);
}
static void kqvm_sbuf_u64(kqvm_sbuf_t* b, uint64_t v) {
    kqvm_sbuf_u32(b, (uint32_t)v);
    kqvm_sbuf_u32(b, (uint32_t)(v >> 32));
}

/* ---- Bounds-checked input reader (decoder) ----------------------------- */

typedef struct {
    const uint8_t* buf;
    size_t len;
    size_t pos;
    int failed; /* truncated/corrupt payload, unsupported kind, or depth exceeded */
} kqvm_sreader_t;

static uint8_t kqvm_sread_u8(kqvm_sreader_t* r) {
    if (r->failed || r->pos + 1 > r->len) {
        r->failed = 1;
        return 0;
    }
    uint8_t v = r->buf[r->pos];
    r->pos += 1;
    return v;
}
static uint32_t kqvm_sread_u32(kqvm_sreader_t* r) {
    if (r->failed || r->pos + 4 > r->len) {
        r->failed = 1;
        return 0;
    }
    const uint8_t* p = r->buf + r->pos;
    r->pos += 4;
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t kqvm_sread_u64(kqvm_sreader_t* r) {
    uint64_t lo = kqvm_sread_u32(r);
    uint64_t hi = kqvm_sread_u32(r);
    return lo | (hi << 32);
}
static const uint8_t* kqvm_sread_bytes(kqvm_sreader_t* r, size_t n) {
    if (r->failed || r->pos + n > r->len) {
        r->failed = 1;
        return NULL;
    }
    const uint8_t* p = r->buf + r->pos;
    r->pos += n;
    return p;
}

/* ---- The fields of a class or a struct, with their names --------------------
 * A class's fields, its parents' first (recursively, in the order of its layout) then its
 * own, each with its offset from the object's start (the header word at 0): the walk every
 * class walk uses (the deep copy too). A later parent's hidden word (kqvm_rtti_place_parent)
 * is not a field; a parent without fields takes no room. A struct's fields, at their offsets.
 * A `transient` field is left out: it is neither written nor read. */
typedef struct {
    uint32_t name_idx;
    kqvm_type_id_t type_id;
    uint64_t offset;
    kqvm_type_id_t owner;     /* the type that declares it, and its rank among that type's own */
    uint32_t member;         /*   fields: what `fsig` names a member by */
} kqvm_sz_field_t;

typedef struct {
    kqvm_sz_field_t* items;
    uint32_t count;
    uint32_t cap;
    int failed;
} kqvm_sz_fields_t;

static void kqvm_sz_fields_add(kqvm_sz_fields_t* f, uint32_t name_idx, kqvm_type_id_t type_id, uint64_t offset,
                              kqvm_type_id_t owner, uint32_t member) {
    if (f->failed) {
        return;
    }
    if (f->count == f->cap) {
        uint32_t cap = f->cap > 0 ? f->cap * 2u : 8u;
        kqvm_sz_field_t* grown = (kqvm_sz_field_t*)pal_alloc(sizeof(kqvm_sz_field_t) * cap);
        if (grown == NULL) {
            f->failed = 1;
            return;
        }
        if (f->items != NULL) {
            memcpy(grown, f->items, sizeof(kqvm_sz_field_t) * f->count);
            pal_free(f->items);
        }
        f->items = grown;
        f->cap = cap;
    }
    f->items[f->count].name_idx = name_idx;
    f->items[f->count].type_id = type_id;
    f->items[f->count].offset = offset;
    f->items[f->count].owner = owner;
    f->items[f->count].member = member;
    f->count++;
}

static void kqvm_sz_class_fields_at(const kqvm_rtti_table_t* rtti, kqvm_type_id_t id, const kqvm_type_desc_t* desc,
                                   uint32_t base, kqvm_sz_fields_t* out, int depth) {
    if (depth > KQVM_SERIALIZE_MAX_DEPTH) {
        out->failed = 1;
        return;
    }
    uint32_t current = base;
    int later = 0;
    for (uint32_t i = 0; i < desc->parent_count; i++) {
        const kqvm_type_desc_t* parent = kqvm_rtti_get(rtti, desc->parent_type_ids[i]);
        if (parent == NULL || parent->kind != KQVM_TDK_CLASS) {
            continue;
        }
        uint32_t first = kqvm_rtti_place_parent(rtti, desc->parent_type_ids[i], later, &current, NULL);
        kqvm_sz_class_fields_at(rtti, desc->parent_type_ids[i], parent, first, out, depth + 1);
        later = 1;
    }
    /* an exception's `cause` is an address of this process, and its `stack_trace` the frames of this
     * process's code: neither is written, both read back as none, so that the exception's other
     * fields cross (a reply over a link, serialize, an image); raised again, it gets the trace of
     * the place it is raised at */
    const char* cname = kqvm_rtti_string(rtti, desc->name_idx);
    int root_exception = cname != NULL && strcmp(cname, "koloq_exception") == 0;
    for (uint32_t i = 0; i < desc->field_count; i++) {
        current = (current + 3u) & ~3u;
        const char* fname = root_exception ? kqvm_rtti_string(rtti, desc->fields[i].name_idx) : NULL;
        int cause = fname != NULL && (strcmp(fname, "cause") == 0 || strcmp(fname, "stack_trace") == 0);
        if (!(desc->fields[i].modifiers & KQVM_MODIFIER_TRANSIENT) && !cause) {
            kqvm_sz_fields_add(out, desc->fields[i].name_idx, desc->fields[i].type_id, current, id, i);
        }
        current += kqvm_rtti_field_storage_size(rtti, desc->fields[i].type_id);
    }
}

/* The serialized fields of a class (from the object's start) or a struct (from its first
 * byte). The caller frees `out->items`. */
static int kqvm_sz_fields_of(const kqvm_rtti_table_t* rtti, const kqvm_type_desc_t* desc, kqvm_sz_fields_t* out) {
    memset(out, 0, sizeof(*out));
    /* its id, from its place in the table: what a member's `fsig` entry names */
    kqvm_type_id_t id = desc >= rtti->entries && desc < rtti->entries + rtti->used
                           ? (kqvm_type_id_t)(desc - rtti->entries) + KQVM_USER_TYPE_ID_START : 0;
    if (desc->kind == KQVM_TDK_CLASS) {
        kqvm_sz_class_fields_at(rtti, id, desc, 8, out, 0);
    } else {
        for (uint32_t i = 0; i < desc->field_count && !out->failed; i++) {
            int64_t offset;
            if (!kqvm_rtti_own_field_offset(rtti, desc, i, &offset)) {
                out->failed = 1;
                break;
            }
            if (!(desc->fields[i].modifiers & KQVM_MODIFIER_TRANSIENT)) {
                kqvm_sz_fields_add(out, desc->fields[i].name_idx, desc->fields[i].type_id, (uint64_t)offset, id, i);
            }
        }
    }
    return !out->failed;
}

/* Whether `type_id` is a map: a pointer to the map header (map_layout.h). */
static int kqvm_sz_is_map(kqvm_cpu_t* cpu, kqvm_type_id_t type_id) {
    const kqvm_type_desc_t* d = type_id >= KQVM_USER_TYPE_ID_START ? kqvm_rtti_get_true(cpu->rtti, type_id) : NULL;
    return d != NULL && d->kind == KQVM_TDK_POINTER && kqvm_map_types(cpu) && d->element_type_id == cpu->map_type_header;
}

/* The type of a reference that arrives untyped (`objref`, `address`: a map handed to a native,
 * a class parameter): a map by its header's type, an object by its class; `type_id` itself
 * otherwise. */
static kqvm_type_id_t kqvm_sz_refine(kqvm_cpu_t* cpu, kqvm_type_id_t type_id, uint64_t ref) {
    if ((type_id != KQVM_TYPE_OBJREF && type_id != KQVM_TYPE_ADDRESS) || ref == 0) {
        return type_id;
    }
    kqvm_type_id_t t;
    uint64_t start = 0;
    if (!kqvm_heap_object_start(cpu->mem, ref, &start) || start == 0 || !kqvm_heap_object_type_at(cpu->mem, start, &t)) {
        return type_id;
    }
    if (kqvm_map_types(cpu) && t == cpu->map_type_header) {
        kqvm_type_id_t map = kqvm_rtti_pointer_to(cpu->rtti, cpu->map_type_header);
        return map != 0 ? map : type_id;
    }
    const kqvm_type_desc_t* d = kqvm_rtti_get_true(cpu->rtti, t);
    return d != NULL && (d->kind == KQVM_TDK_CLASS || d->kind == KQVM_TDK_ARRAY) ? t : type_id;
}

/* An 8-byte reference stored at `addr`. */
static uint64_t kqvm_sz_load_ref(kqvm_cpu_t* cpu, uint64_t addr) {
    uint64_t v;
    kqvm_mem_global_lock(cpu->mem, addr);
    memcpy(&v, kqvm_mem_ptr(cpu->mem, addr), 8);
    kqvm_mem_global_unlock(cpu->mem, addr);
    return v;
}

static void kqvm_sz_store_ref(kqvm_cpu_t* cpu, uint64_t addr, uint64_t v) {
    kqvm_mem_global_lock(cpu->mem, addr);
    memcpy(kqvm_mem_ptr(cpu->mem, addr), &v, 8);
    kqvm_mem_global_unlock(cpu->mem, addr);
}

/* The object a class reference designates: the reference, or the start of the object whose
 * view it is (a later base's or an interface's hidden word). */
static uint64_t kqvm_sz_object_start(kqvm_cpu_t* cpu, uint64_t ref) {
    uint64_t start = 0;
    if (ref != 0 && kqvm_heap_object_start(cpu->mem, ref, &start) && start != 0) {
        return start;
    }
    return ref;
}

/* The reference of class `target` to the object at `start` of class `real`: the object, or
 * its view as `target` when `target` is a later base or an interface (what `cast` gives). */
static uint64_t kqvm_sz_view_as(const kqvm_rtti_table_t* rtti, uint64_t start, kqvm_type_id_t real, kqvm_type_id_t target) {
    uint32_t sub;
    if (start == 0 || real == target || !kqvm_rtti_subobject_offset(rtti, real, target, &sub)) {
        return start;
    }
    return start + sub - 8u;
}
/* The byte-array (`array<uint8, 0>`) type -- no stable typedef name to
 * look it up by (the module's own generic bindings don't have one
 * either), so this
 * reuses the existing "find a dynamic array of a given element type"
 * scan already shared with `text`'s own encode_utf8 (cpu.h).
 */
static int kqvm_serialize_byte_array_type(const kqvm_rtti_table_t* rtti, kqvm_type_id_t* out_type_id) {
    return kqvm_find_dynamic_array_type(rtti, KQVM_TYPE_UINT8, out_type_id);
}

/* ---- Canonical names (the portable format) ------------------------------
 * What another program, or another machine, computes for the same source: a
 * type's canonical name, never its RTTI number.
 *
 * The canonical name: a primitive's Koloq name (`int32`, `string`); an
 * array's `array<element,size>` (size 0 = dynamic); an anonymous tuple's
 * `tuple<a,b>` and an anonymous variant's `variant<a,b>` (the compiler names
 * them `tuple#3`, `variant#4`, numbered per program); any other type its RTTI
 * name (`Point`, `module_Type`, `Box<Point>`). A typedef is the type it names.
 */
static const char* kqvm_serialize_primitive_name(kqvm_type_id_t t) {
    switch (t) {
        case KQVM_TYPE_INT8: return "int8";
        case KQVM_TYPE_UINT8: return "uint8";
        case KQVM_TYPE_INT16: return "int16";
        case KQVM_TYPE_UINT16: return "uint16";
        case KQVM_TYPE_INT32: return "int32";
        case KQVM_TYPE_UINT32: return "uint32";
        case KQVM_TYPE_INT64: return "int64";
        case KQVM_TYPE_UINT64: return "uint64";
        case KQVM_TYPE_FLOAT32: return "float32";
        case KQVM_TYPE_FLOAT64: return "float64";
        case KQVM_TYPE_BOOL: return "bool";
        case KQVM_TYPE_CHAR: return "char";
        case KQVM_TYPE_WCHAR: return "wchar";
        case KQVM_TYPE_STRING: return "string";
        default: return "unsupported";
    }
}

static void kqvm_sbuf_str(kqvm_sbuf_t* b, const char* s) {
    kqvm_sbuf_bytes(b, s, strlen(s));
}

/* Appends `type_id`'s canonical name to `out` (not terminated). */
static void kqvm_serialize_canon(kqvm_cpu_t* cpu, kqvm_type_id_t type_id, kqvm_sbuf_t* out, int depth) {
    if (depth > KQVM_SERIALIZE_MAX_DEPTH) {
        out->failed = 1;
        return;
    }
    if (type_id < KQVM_USER_TYPE_ID_START) {
        kqvm_sbuf_str(out, kqvm_serialize_primitive_name(type_id));
        return;
    }
    const kqvm_type_desc_t* desc = kqvm_rtti_get_true(cpu->rtti, type_id);
    if (desc == NULL) {
        kqvm_sbuf_str(out, "unknown");
        return;
    }
    const char* name = kqvm_rtti_string(cpu->rtti, desc->name_idx);
    int anonymous = (name == NULL || strchr(name, '#') != NULL);
    if (desc->kind == KQVM_TDK_POINTER && kqvm_map_types(cpu) && desc->element_type_id == cpu->map_type_header) {
        kqvm_sbuf_str(out, "map");
    } else if (desc->kind == KQVM_TDK_ARRAY) {
        char size[24];
        kqvm_sbuf_str(out, "array<");
        kqvm_serialize_canon(cpu, desc->element_type_id, out, depth + 1);
        snprintf(size, sizeof(size), ",%u>", (unsigned)desc->fixed_size);
        kqvm_sbuf_str(out, size);
    } else if (desc->kind == KQVM_TDK_TUPLE && anonymous) {
        kqvm_sbuf_str(out, "tuple<");
        for (uint32_t i = 0; i < desc->field_count; i++) {
            if (i > 0) {
                kqvm_sbuf_str(out, ",");
            }
            kqvm_serialize_canon(cpu, desc->fields[i].type_id, out, depth + 1);
        }
        kqvm_sbuf_str(out, ">");
    } else if (desc->kind == KQVM_TDK_VARIANT && anonymous) {
        kqvm_sbuf_str(out, "variant<");
        for (uint32_t i = 0; i < desc->variant_arm_count; i++) {
            if (i > 0) {
                kqvm_sbuf_str(out, ",");
            }
            kqvm_serialize_canon(cpu, desc->variant_arms[i].type_id, out, depth + 1);
        }
        kqvm_sbuf_str(out, ">");
    } else {
        kqvm_sbuf_str(out, name != NULL ? name : "unknown");
    }
}

/* The canonical name, as a fresh string (caller-owned, pal_free), or NULL. */
static char* kqvm_serialize_canon_name(kqvm_cpu_t* cpu, kqvm_type_id_t type_id) {
    kqvm_sbuf_t b;
    kqvm_sbuf_init(&b);
    kqvm_serialize_canon(cpu, type_id, &b, 0);
    kqvm_sbuf_u8(&b, 0);
    if (b.failed) {
        kqvm_sbuf_free(&b);
        return NULL;
    }
    return (char*)b.buf;
}

/* ---- Encoder -------------------------------------------------------------- */

typedef struct {
    kqvm_cpu_t* cpu;
    kqvm_sbuf_t out;               /* the root's shape and the values */
    /* The objects written, in order: an object met again is written as its number. */
    uint64_t* objects;
    uint32_t object_count;
    uint32_t object_cap;
    /* The type table: the VM's type of each entry, in order; a shape names its index. */
    kqvm_type_id_t* types;
    uint32_t type_count;
    uint32_t type_cap;
    /* An image's capture (doc/format/image.md): the objects become records, NULL for a stream. */
    struct kqvm_image* img;
    /* Where the walk is, for the message: the type and the field being written. */
    kqvm_type_id_t where_type;
    uint32_t where_field;         /* a string index, 0 when none */
    /* the member whose shape is being written (`fsig`): its type and rank, 0 when none */
    kqvm_type_id_t sig_owner;
    uint32_t sig_member;
    char why[384];
    int failed;
    /* the actor whose message runs the walk, NULL when none: its deadline is tested every
     * KQVM_SZ_TICK values (sz_past_deadline) -- not `cpu`, the actor captured, which may be another */
    kqvm_cpu_t* caller;
    uint32_t steps;
} kqvm_encoder_t;

/* How many values a walk writes or reads between two tests of its message's deadline. */
#define KQVM_SZ_TICK 1024u

/* Whether the message of `caller` ran past its longest (Actor Mesh 7.4 rule 5 bis), tested every
 * KQVM_SZ_TICK steps counted in `*steps`: 1, the actor faulted (kqvm_native_past_deadline). */
static int sz_past_deadline(kqvm_cpu_t* caller, uint32_t* steps) {
    return caller != NULL && (++*steps & (KQVM_SZ_TICK - 1u)) == 0 && kqvm_native_past_deadline(caller);
}

/* SerializeException with `why` -- unless the message ran past its longest while the native ran:
 * the actor faulted, which nothing catches, and the native returns 0. */
static int sz_throw(kqvm_cpu_t* cpu, const char* why, size_t len) {
    if (cpu->deadline_exceeded && cpu->status == KQVM_STATUS_FAULTED) {
        return 0;
    }
    return kqvm_cpu_throw_exception_with_message(cpu, KQVM_OP_CALLN, "serialize_SerializeException", why, len);
}

static void enc_fail(kqvm_encoder_t* enc, const char* what) {
    if (enc->failed) {
        return;
    }
    enc->failed = 1;
    char* type = enc->where_type != 0 ? kqvm_serialize_canon_name(enc->cpu, enc->where_type) : NULL;
    const char* field = enc->where_field != 0 ? kqvm_rtti_string(enc->cpu->rtti, enc->where_field) : NULL;
    if (type != NULL && field != NULL) {
        snprintf(enc->why, sizeof(enc->why), "%s.%s: %s", type, field, what);
    } else if (type != NULL) {
        snprintf(enc->why, sizeof(enc->why), "%s: %s", type, what);
    } else {
        snprintf(enc->why, sizeof(enc->why), "%s", what);
    }
    pal_free(type);
}

/* The index of `type_id` in the type table, added when new. */
static uint32_t enc_type_index(kqvm_encoder_t* enc, kqvm_type_id_t type_id) {
    for (uint32_t i = 0; i < enc->type_count; i++) {
        if (enc->types[i] == type_id) {
            return i;
        }
    }
    if (enc->type_count >= KQVM_SERIALIZE_MAX_TYPES) {
        enc_fail(enc, "more types than a stream holds");
        return 0;
    }
    if (enc->type_count == enc->type_cap) {
        uint32_t cap = enc->type_cap > 0 ? enc->type_cap * 2u : 16u;
        kqvm_type_id_t* grown = (kqvm_type_id_t*)pal_alloc(sizeof(kqvm_type_id_t) * cap);
        if (grown == NULL) {
            enc_fail(enc, "out of memory");
            return 0;
        }
        if (enc->types != NULL) {
            memcpy(grown, enc->types, sizeof(kqvm_type_id_t) * enc->type_count);
            pal_free(enc->types);
        }
        enc->types = grown;
        enc->type_cap = cap;
    }
    enc->types[enc->type_count] = type_id;
    return enc->type_count++;
}

static void img_type_ensure(kqvm_encoder_t* enc, kqvm_type_id_t type_id);
static int enc_image_self(const kqvm_encoder_t* enc, kqvm_type_id_t type_id);

static int enc_is_funcobj(kqvm_cpu_t* cpu, const kqvm_type_desc_t* d);

/* Whether `serialize` refuses a value of `kind`, by the table of portable values (cpu.h); an image
 * writes an actor by its class's name (and a function value, the tuple `__kq_funcobj`, by its
 * function's: enc_shape). */
static int enc_refuses(const kqvm_encoder_t* enc, int kind) {
    if (enc->img != NULL && kind == KQVM_HELD_ACTOR) {
        return 0;
    }
    return kqvm_portable_refuses(kind, KQVM_PORTABLE_SERIALIZE);
}

/* The refusal of a value of `kind` (of type `type_id`), in the words a stream's reader is given. */
static void enc_fail_held(kqvm_encoder_t* enc, int kind, kqvm_type_id_t type_id) {
    switch (kind) {
        case KQVM_HELD_ACTOR: enc_fail(enc, "an actor cannot be serialized"); return;
        case KQVM_HELD_ACTOR_REF: enc_fail(enc, "an actor reference cannot be serialized"); return;
        case KQVM_HELD_FUNCTION: enc_fail(enc, "a function cannot be serialized"); return;
        case KQVM_HELD_FUTURE: enc_fail(enc, "a future cannot be serialized"); return;
        case KQVM_HELD_POINTER:
            if (kqvm_rtti_holds_id(enc->cpu->rtti, type_id) && !enc->failed) {
                /* pointer<__ffi_native>: an address in this process only (rtti.md section 5.2) */
                const kqvm_type_desc_t* owner = enc->where_type != 0 ? kqvm_rtti_get(enc->cpu->rtti, enc->where_type) : NULL;
                const char* field = enc->where_field != 0 ? kqvm_rtti_string(enc->cpu->rtti, enc->where_field) : NULL;
                char cls[160];
                kqvm_rtti_display_type(enc->cpu->rtti, owner, cls, sizeof cls);
                enc->failed = 1;
                snprintf(enc->why, sizeof(enc->why), "`%s` of `%s` is a native address: it is not serialized",
                         field != NULL ? field : "?", cls);
                return;
            }
            enc_fail(enc, "a pointer cannot be serialized");
            return;
        default: enc_fail(enc, "a value of this type cannot be serialized"); return;
    }
}

/* The name of the signature `fsig` gives the member `member` of `owner` here (`fnobj(int32)->int32`),
 * NULL when none does: a value that is no member, a binary without the block. */
static const char* sz_member_signature(kqvm_cpu_t* cpu, kqvm_type_id_t owner, uint32_t member) {
    if (owner == 0) {
        return NULL;
    }
    kqvm_dynlib_registry_t* reg = cpu->dynlibs;   /* a library loaded meanwhile adds entries */
    if (reg != NULL) {
        kqvm_dynlib_lock(reg);
    }
    kqvm_type_id_t f = kqvm_rtti_member_signature(cpu->rtti, owner, member);
    if (reg != NULL) {
        kqvm_dynlib_unlock(reg);
    }
    const kqvm_type_desc_t* d = f != 0 ? kqvm_rtti_get(cpu->rtti, f) : NULL;
    return d != NULL && d->kind == KQVM_TDK_FUNCTION ? kqvm_rtti_string(cpu->rtti, d->name_idx) : NULL;
}

/* The shape of `type_id` (section 3) into `b`; refuses a type without one. */
static void enc_shape(kqvm_encoder_t* enc, kqvm_sbuf_t* b, kqvm_type_id_t type_id, int depth) {
    if (enc->failed) {
        return;
    }
    if (depth > KQVM_SERIALIZE_MAX_DEPTH) {
        enc_fail(enc, "a type nested too deep");
        return;
    }
    uint8_t code = kqvm_serialize_prim_code(type_id);
    if (code != 0) {
        kqvm_sbuf_u8(b, code);
        return;
    }
    if (type_id == KQVM_TYPE_STRING) {
        kqvm_sbuf_u8(b, SH_STRING);
        return;
    }
    if (kqvm_sz_is_map(enc->cpu, type_id)) {
        kqvm_sbuf_u8(b, SH_MAP);
        return;
    }
    /* what the table of portable values refuses (an exclusive class is judged by its object) */
    int kind = kqvm_portable_kind(enc->cpu, type_id);
    if (kind != KQVM_HELD_EXCLUSIVE && enc_refuses(enc, kind)) {
        enc_fail_held(enc, kind, type_id);
        return;
    }
    const kqvm_type_desc_t* d = type_id >= KQVM_USER_TYPE_ID_START ? kqvm_rtti_get_true(enc->cpu->rtti, type_id) : NULL;
    if (d == NULL) {
        enc_fail(enc, "a value of this type cannot be serialized");
        return;
    }
    if (enc_is_funcobj(enc->cpu, d)) {
        /* a function value is the VM's tuple `__kq_funcobj`; an image writes it by its function's
         * name, and the shape its signature: the one `fsig` gives the member (empty when none) */
        if (enc->img == NULL && enc_refuses(enc, KQVM_HELD_FUNCTION)) {
            enc_fail_held(enc, KQVM_HELD_FUNCTION, type_id);
            return;
        }
        const char* sig = sz_member_signature(enc->cpu, enc->sig_owner, enc->sig_member);
        uint32_t len = sig != NULL ? (uint32_t)strlen(sig) : 0;
        kqvm_sbuf_u8(b, SH_FUNCTION);
        kqvm_sbuf_u32(b, len);
        kqvm_sbuf_bytes(b, sig != NULL ? sig : "", len);
        return;
    }
    switch (d->kind) {
        case KQVM_TDK_ARRAY:
            kqvm_sbuf_u8(b, SH_ARRAY);
            kqvm_type_id_t was_owner = enc->sig_owner;
            uint32_t was_member = enc->sig_member;
            enc->sig_owner = type_id;     /* its element: member 0 of the array type */
            enc->sig_member = 0;
            enc_shape(enc, b, d->element_type_id, depth + 1);
            enc->sig_owner = was_owner;
            enc->sig_member = was_member;
            kqvm_sbuf_u32(b, d->fixed_size);
            return;
        case KQVM_TDK_CLASS:
            if (d->is_actor && !(enc->img != NULL && enc_image_self(enc, type_id))) {
                /* another actor (refused above outside an image): an image writes a reference to
                 * it, by its class's name */
                char* name = kqvm_serialize_canon_name(enc->cpu, type_id);
                uint32_t len = name != NULL ? (uint32_t)strlen(name) : 0;
                kqvm_sbuf_u8(b, SH_ACTOR);
                kqvm_sbuf_u32(b, len);
                kqvm_sbuf_bytes(b, name != NULL ? name : "", len);
                pal_free(name);
                return;
            }
            /* fallthrough */
        case KQVM_TDK_STRUCT:
        case KQVM_TDK_TUPLE:
        case KQVM_TDK_ENUM:
        case KQVM_TDK_VARIANT: {
            /* the type itself (a typedef is the type it names) */
            kqvm_type_id_t t = type_id;
            const kqvm_type_desc_t* own = kqvm_rtti_get(enc->cpu->rtti, t);
            while (own != NULL && own->kind == KQVM_TDK_TYPEDEF && own->parent_count > 0) {
                t = own->parent_type_ids[0];
                own = kqvm_rtti_get(enc->cpu->rtti, t);
            }
            kqvm_sbuf_u8(b, SH_TYPE);
            if (enc->img != NULL) {
                /* an image names a type, and holds its record: its records share no table */
                char* name = kqvm_serialize_canon_name(enc->cpu, t);
                uint32_t len = name != NULL ? (uint32_t)strlen(name) : 0;
                kqvm_sbuf_u32(b, len);
                kqvm_sbuf_bytes(b, name != NULL ? name : "", len);
                pal_free(name);
                img_type_ensure(enc, t);
                return;
            }
            kqvm_sbuf_u32(b, enc_type_index(enc, t));
            return;
        }
        default:        /* a function, a future, a pointer: refused above */
            enc_fail(enc, "a value of this type cannot be serialized");
            return;
    }
}

static void enc_value(kqvm_encoder_t* enc, uint64_t addr, kqvm_type_id_t type_id, int depth);
static void img_object(kqvm_encoder_t* enc, uint64_t start, kqvm_type_id_t real, const kqvm_type_desc_t* desc, int depth);
static void img_array(kqvm_encoder_t* enc, uint64_t ref, kqvm_type_id_t element_type, int depth);
static void img_map(kqvm_encoder_t* enc, uint64_t m, int depth);
static void img_long_string(kqvm_encoder_t* enc, uint64_t str, const uint8_t* bytes, uint32_t len);
static int img_discovering(const kqvm_encoder_t* enc);
static uint64_t img_process_identity(void);
static void img_actor_value(kqvm_encoder_t* enc, uint64_t id);
static void img_function_value(kqvm_encoder_t* enc, uint64_t addr);

/* A primitive held as a VM value (a map's entry, the root). */
static void enc_prim_val(kqvm_encoder_t* enc, kqvm_val_t v, uint8_t code) {
    switch (code) {
        case SH_BOOL: case SH_INT8: case SH_UINT8: case SH_CHAR:
            kqvm_sbuf_u8(&enc->out, (uint8_t)v.as.i64);
            break;
        case SH_INT16: case SH_UINT16:
            kqvm_sbuf_u16(&enc->out, (uint16_t)v.as.i64);
            break;
        case SH_INT32: case SH_UINT32: case SH_WCHAR:
            kqvm_sbuf_u32(&enc->out, (uint32_t)v.as.i64);
            break;
        case SH_FLOAT32: {
            uint32_t bits;
            memcpy(&bits, &v.as.f32, 4);
            kqvm_sbuf_u32(&enc->out, bits);
            break;
        }
        case SH_FLOAT64: {
            uint64_t bits;
            memcpy(&bits, &v.as.f64, 8);
            kqvm_sbuf_u64(&enc->out, bits);
            break;
        }
        default:
            kqvm_sbuf_u64(&enc->out, (uint64_t)v.as.i64);
            break;
    }
}

static void enc_string(kqvm_encoder_t* enc, uint64_t str) {
    if (str == 0) {
        kqvm_sbuf_u8(&enc->out, 0);
        return;
    }
    uint32_t len = 0;
    const uint8_t* bytes = kqvm_string_bytes(enc->cpu->mem, str, &len);
    if (enc->img != NULL && len > 64) {
        if (!img_discovering(enc)) {
            img_long_string(enc, str, bytes, len);   /* a record of its own */
        }
        return;
    }
    kqvm_sbuf_u8(&enc->out, 1);
    kqvm_sbuf_u32(&enc->out, len);
    kqvm_sbuf_bytes(&enc->out, bytes, len);
}

/* The fields of a struct or an object at `base`, in the table's order. */
static void enc_fields(kqvm_encoder_t* enc, uint64_t base, kqvm_type_id_t type_id, const kqvm_type_desc_t* desc,
                       int depth) {
    kqvm_sz_fields_t fields;
    if (!kqvm_sz_fields_of(enc->cpu->rtti, desc, &fields)) {
        pal_free(fields.items);
        enc_fail(enc, "out of memory");
        return;
    }
    kqvm_type_id_t was_type = enc->where_type;
    uint32_t was_field = enc->where_field;
    for (uint32_t i = 0; i < fields.count && !enc->failed; i++) {
        enc->where_type = type_id;
        enc->where_field = fields.items[i].name_idx;
        enc_value(enc, base + fields.items[i].offset, fields.items[i].type_id, depth + 1);
    }
    enc->where_type = was_type;
    enc->where_field = was_field;
    pal_free(fields.items);
}

static void enc_object(kqvm_encoder_t* enc, uint64_t ref, int depth) {
    if (ref == 0) {
        kqvm_sbuf_u8(&enc->out, 0);
        return;
    }
    uint64_t start = kqvm_sz_object_start(enc->cpu, ref);
    for (uint32_t i = 0; enc->img == NULL && i < enc->object_count; i++) {
        if (enc->objects[i] == start) {
            kqvm_sbuf_u8(&enc->out, 2);
            kqvm_sbuf_u32(&enc->out, i);
            return;
        }
    }
    kqvm_type_id_t real = 0;
    const kqvm_type_desc_t* desc = NULL;
    if (kqvm_heap_object_type_at(enc->cpu->mem, start, &real)) {
        desc = kqvm_rtti_get_true(enc->cpu->rtti, real);
    }
    if (desc == NULL || desc->kind != KQVM_TDK_CLASS) {
        enc_fail(enc, "a reference to no object");
        return;
    }
    int kind = kqvm_portable_kind(enc->cpu, real);
    if (kind == KQVM_HELD_ACTOR && !(enc->img != NULL && enc_image_self(enc, real))) {
        enc_fail_held(enc, kind, real);     /* an image writes another actor as a reference, never as an object */
        return;
    }
    if (kind == KQVM_HELD_EXCLUSIVE && kqvm_portable_refuses(kind, KQVM_PORTABLE_SERIALIZE)) {
        /* an object that holds what one process owns (a file, a socket): not written */
        char cls[96], reason[256], what[400];
        kqvm_rtti_display_type(enc->cpu->rtti, desc, cls, sizeof cls);
        kqvm_rtti_exclusive_reason(enc->cpu->rtti, real, reason, sizeof reason);
        snprintf(what, sizeof what, "`%s` is an exclusive class: it is not serialized%s", cls, reason);
        enc_fail(enc, what);
        return;
    }
    if (enc->img != NULL) {
        img_object(enc, start, real, desc, depth);
        return;
    }
    if (enc->object_count >= KQVM_SERIALIZE_MAX_OBJECTS) {
        enc_fail(enc, "more objects than a stream holds");
        return;
    }
    if (enc->object_count == enc->object_cap) {
        uint32_t cap = enc->object_cap > 0 ? enc->object_cap * 2u : 64u;
        uint64_t* grown = (uint64_t*)pal_alloc(sizeof(uint64_t) * cap);
        if (grown == NULL) {
            enc_fail(enc, "out of memory");
            return;
        }
        if (enc->objects != NULL) {
            memcpy(grown, enc->objects, sizeof(uint64_t) * enc->object_count);
            pal_free(enc->objects);
        }
        enc->objects = grown;
        enc->object_cap = cap;
    }
    enc->objects[enc->object_count++] = start;
    kqvm_sbuf_u8(&enc->out, 1);
    kqvm_sbuf_u32(&enc->out, enc_type_index(enc, real));
    enc_fields(enc, start, real, desc, depth);
}

static void enc_array(kqvm_encoder_t* enc, uint64_t ref, kqvm_type_id_t element_type, int depth) {
    if (ref == 0) {
        kqvm_sbuf_u8(&enc->out, 0);
        return;
    }
    if (enc->img != NULL) {
        img_array(enc, ref, element_type, depth);
        return;
    }
    kqvm_array_view_t view;
    if (!kqvm_array_load(enc->cpu, ref, &view)) {
        enc_fail(enc, "a corrupt array");
        return;
    }
    kqvm_sbuf_u8(&enc->out, 1);
    kqvm_sbuf_u32(&enc->out, view.size);
    for (uint32_t i = 0; i < view.size && !enc->failed; i++) {
        enc_value(enc, view.elements_off + (uint64_t)i * view.elem_size, element_type, depth + 1);
    }
}

static void enc_map(kqvm_encoder_t* enc, uint64_t m, int depth);

/* A reference value of type `type_id` (a string, an object, an array, a map). */
static void enc_ref(kqvm_encoder_t* enc, uint64_t ref, kqvm_type_id_t type_id, int depth) {
    if (sz_past_deadline(enc->caller, &enc->steps)) {
        enc_fail(enc, "the message ran past its longest");
        return;
    }
    if (type_id == KQVM_TYPE_STRING) {
        enc_string(enc, ref);
        return;
    }
    if (kqvm_sz_is_map(enc->cpu, type_id)) {
        enc_map(enc, ref, depth);
        return;
    }
    const kqvm_type_desc_t* d = kqvm_rtti_get_true(enc->cpu->rtti, type_id);
    if (d != NULL && d->kind == KQVM_TDK_CLASS && d->is_actor) {
        /* an id, not an address: read as one, it could designate any object of this heap */
        if (enc->img != NULL && !enc_image_self(enc, type_id)) {
            img_actor_value(enc, ref);
        } else if (kqvm_portable_refuses(KQVM_HELD_ACTOR, KQVM_PORTABLE_SERIALIZE)) {
            enc_fail(enc, "an actor reference cannot be serialized");
        }
    } else if (d != NULL && d->kind == KQVM_TDK_CLASS) {
        enc_object(enc, ref, depth);
    } else if (d != NULL && d->kind == KQVM_TDK_ARRAY) {
        enc_array(enc, ref, d->element_type_id, depth);
    } else {
        enc_fail(enc, "a value of this type cannot be serialized");
    }
}

/* The members that name the `#flags` value `v`, in the declaration's order: each one whose bits
 * are all in `v` and that adds a bit. Their count, their indices written when `out` is given, the
 * bits they hold in `covered`. */
static uint32_t enc_flags_members(const kqvm_type_desc_t* d, uint32_t v, kqvm_sbuf_t* out, uint32_t* covered) {
    uint32_t n = 0;
    *covered = 0;
    for (uint32_t i = 0; i < d->enum_member_count; i++) {
        uint32_t m = (uint32_t)d->enum_members[i].value;
        if ((m & ~v) == 0 && (m & ~*covered) != 0) {
            *covered |= m;
            n++;
            if (out != NULL) {
                kqvm_sbuf_u32(out, i);
            }
        }
    }
    return n;
}

/* An enum's value: the index of the member that has it, else, for a `#flags` enum, the set of
 * the members that name its bits. */
static void enc_enum(kqvm_encoder_t* enc, const kqvm_type_desc_t* d, int32_t v) {
    for (uint32_t i = 0; i < d->enum_member_count; i++) {
        if (d->enum_members[i].value == v) {
            kqvm_sbuf_u32(&enc->out, i);
            return;
        }
    }
    if (!d->is_flags) {
        enc_fail(enc, "an enum value that is none of its members");
        return;
    }
    uint32_t covered = 0;
    uint32_t n = enc_flags_members(d, (uint32_t)v, NULL, &covered);
    if (covered != (uint32_t)v) {
        const char* name = kqvm_rtti_string(enc->cpu->rtti, d->name_idx);
        char why[256];
        snprintf(why, sizeof why, "the value %d of the enum %s has bits (%d) that no member can name", (int)v,
                 name != NULL ? name : "?", (int)((uint32_t)v & ~covered));
        enc_fail(enc, why);
        return;
    }
    kqvm_sbuf_u32(&enc->out, KQVM_SERIALIZE_ENUM_SET);
    kqvm_sbuf_u32(&enc->out, n);
    enc_flags_members(d, (uint32_t)v, &enc->out, &covered);
}

/* One of a map's entries' keys or values: a VM value with its tag (map_layout.h). */
static void enc_map_value(kqvm_encoder_t* enc, kqvm_val_t v, int depth) {
    kqvm_type_id_t t = kqvm_sz_refine(enc->cpu, v.tag, v.as.u64);
    /* a struct, a tuple or a variant is held boxed, by a pointer to it: the value it points to */
    const kqvm_type_desc_t* pd = t >= KQVM_USER_TYPE_ID_START ? kqvm_rtti_get_true(enc->cpu->rtti, t) : NULL;
    if (pd != NULL && pd->kind == KQVM_TDK_POINTER && !kqvm_sz_is_map(enc->cpu, t) &&
        kqvm_rtti_is_value_composite(enc->cpu->rtti, pd->element_type_id)) {
        t = pd->element_type_id;
    }
    enc_shape(enc, &enc->out, t, depth + 1);
    if (enc->failed) {
        return;
    }
    uint8_t code = kqvm_serialize_prim_code(t);
    if (code != 0) {
        enc_prim_val(enc, v, code);
        return;
    }
    if (t == KQVM_TYPE_STRING) {
        enc_string(enc, v.as.u64);
        return;
    }
    const kqvm_type_desc_t* d = kqvm_rtti_get_true(enc->cpu->rtti, t);
    if (d != NULL && d->kind == KQVM_TDK_ENUM) {
        enc_enum(enc, d, (int32_t)v.as.i64);
        return;
    }
    if (d != NULL && (d->kind == KQVM_TDK_STRUCT || d->kind == KQVM_TDK_TUPLE || d->kind == KQVM_TDK_VARIANT)) {
        enc_value(enc, v.as.u64, t, depth);       /* a composite value is held boxed */
        return;
    }
    enc_ref(enc, v.as.u64, t, depth);
}

static void enc_map(kqvm_encoder_t* enc, uint64_t m, int depth) {
    if (m == 0) {
        kqvm_sbuf_u8(&enc->out, 0);
        return;
    }
    if (enc->img != NULL) {
        img_map(enc, m, depth);
        return;
    }
    kqvm_cpu_t* cpu = enc->cpu;
    uint64_t entries = kqvm_sz_load_ref(cpu, m + KQVM_MAP_OFF_BUCKETS);
    uint32_t used = 0, size = 0;
    memcpy(&used, kqvm_mem_ptr(cpu->mem, m + KQVM_MAP_OFF_USED), 4);
    memcpy(&size, kqvm_mem_ptr(cpu->mem, m + KQVM_MAP_OFF_SIZE), 4);
    kqvm_sbuf_u8(&enc->out, 1);
    kqvm_sbuf_u32(&enc->out, size);
    if (entries == 0 || size == 0) {
        return;
    }
    kqvm_array_view_t view;
    if (!kqvm_array_load(cpu, entries, &view)) {
        enc_fail(enc, "a corrupt map");
        return;
    }
    uint32_t written = 0;
    for (uint32_t i = 0; i < used && !enc->failed; i++) {
        uint64_t e = view.elements_off + (uint64_t)i * KQVM_MAP_ENTRY_SIZE;
        uint32_t meta, key_kind, val_kind;
        uint64_t key, value;
        memcpy(&meta, kqvm_mem_ptr(cpu->mem, e + KQVM_MAP_ENTRY_OFF_META), 4);
        if ((meta & KQVM_MAP_META_USED) == 0) {
            continue;
        }
        memcpy(&key, kqvm_mem_ptr(cpu->mem, e + KQVM_MAP_ENTRY_OFF_KEY), 8);
        memcpy(&value, kqvm_mem_ptr(cpu->mem, e + KQVM_MAP_ENTRY_OFF_VALUE), 8);
        memcpy(&key_kind, kqvm_mem_ptr(cpu->mem, e + KQVM_MAP_ENTRY_OFF_KEY_KIND), 4);
        memcpy(&val_kind, kqvm_mem_ptr(cpu->mem, e + KQVM_MAP_ENTRY_OFF_VAL_KIND), 4);
        kqvm_val_t k, v;
        k.tag = (kqvm_type_id_t)key_kind;
        k.as.u64 = key;
        v.tag = (kqvm_type_id_t)val_kind;
        v.as.u64 = value;                         /* the bits as the VM stored them */
        enc_map_value(enc, k, depth);
        enc_map_value(enc, v, depth);
        written++;
    }
    if (!enc->failed && written != size) {
        enc_fail(enc, "a corrupt map");
    }
}

/* The value of type `type_id` stored at `addr` (a field, an element, a scratch cell). */
static void enc_value(kqvm_encoder_t* enc, uint64_t addr, kqvm_type_id_t type_id, int depth) {
    if (enc->failed) {
        return;
    }
    if (sz_past_deadline(enc->caller, &enc->steps)) {
        enc_fail(enc, "the message ran past its longest");
        return;
    }
    if (depth > (enc->img != NULL ? IMG_MAX_DEPTH : KQVM_SERIALIZE_MAX_DEPTH)) {
        enc_fail(enc, enc->img != NULL ? "a value nested deeper than 1024 levels" : "a value nested deeper than 64 levels");
        return;
    }
    kqvm_cpu_t* cpu = enc->cpu;
    uint8_t code = kqvm_serialize_prim_code(type_id);
    if (code != 0) {
        kqvm_mem_global_lock(cpu->mem, addr);
        kqvm_val_t v = kqvm_val_decode(type_id, kqvm_mem_ptr(cpu->mem, addr));
        kqvm_mem_global_unlock(cpu->mem, addr);
        enc_prim_val(enc, v, code);
        return;
    }
    if (type_id == KQVM_TYPE_STRING) {
        enc_string(enc, kqvm_sz_load_ref(cpu, addr));
        return;
    }
    if (kqvm_sz_is_map(cpu, type_id)) {
        enc_map(enc, kqvm_sz_load_ref(cpu, addr), depth);
        return;
    }
    const kqvm_type_desc_t* d = type_id >= KQVM_USER_TYPE_ID_START ? kqvm_rtti_get_true(cpu->rtti, type_id) : NULL;
    if (d == NULL) {
        kqvm_sbuf_t ignore;
        kqvm_sbuf_init(&ignore);
        enc_shape(enc, &ignore, type_id, depth);  /* says why */
        kqvm_sbuf_free(&ignore);
        if (!enc->failed) {
            enc_fail(enc, "a value of this type cannot be serialized");
        }
        return;
    }
    switch (d->kind) {
        case KQVM_TDK_ENUM: {
            int32_t v;
            kqvm_mem_global_lock(cpu->mem, addr);
            memcpy(&v, kqvm_mem_ptr(cpu->mem, addr), 4);
            kqvm_mem_global_unlock(cpu->mem, addr);
            enc_enum(enc, d, v);
            return;
        }
        case KQVM_TDK_TUPLE: {
            if (enc->img != NULL && enc_is_funcobj(cpu, d)) {
                img_function_value(enc, addr);
                return;
            }
            kqvm_sbuf_t ignore;
            kqvm_sbuf_init(&ignore);
            enc_shape(enc, &ignore, type_id, depth);   /* a function value is refused here */
            kqvm_sbuf_free(&ignore);
            if (!enc->failed) {
                enc_fields(enc, addr, type_id, d, depth);
            }
            return;
        }
        case KQVM_TDK_STRUCT:
            enc_fields(enc, addr, type_id, d, depth);
            return;
        case KQVM_TDK_VARIANT: {
            uint32_t tag;
            kqvm_mem_global_lock(cpu->mem, addr);
            memcpy(&tag, kqvm_mem_ptr(cpu->mem, addr), 4);
            kqvm_mem_global_unlock(cpu->mem, addr);
            for (uint32_t i = 0; i < d->variant_arm_count; i++) {
                if (d->variant_arms[i].tag_value == tag) {
                    kqvm_sbuf_u32(&enc->out, i);
                    enc_value(enc, addr + 4, d->variant_arms[i].type_id, depth + 1);
                    return;
                }
            }
            enc_fail(enc, "a variant with no arm of its tag");
            return;
        }
        case KQVM_TDK_CLASS:
            if (d->is_actor) {
                /* an id, not an address: read as one, it could designate any object of this heap --
                 * except, in an image, the actor's own object, found at its address */
                uint64_t word = kqvm_sz_load_ref(cpu, addr);
                kqvm_type_id_t held = 0;
                if (enc->img != NULL && enc_image_self(enc, type_id) && word != 0 &&
                    kqvm_heap_object_type_at(cpu->mem, word, &held) && held == type_id) {
                    enc_object(enc, word, depth);
                    return;
                }
                if (enc->img != NULL && !enc_image_self(enc, type_id)) {
                    img_actor_value(enc, word);
                    return;
                }
                enc_fail(enc, "an actor reference cannot be serialized");
                return;
            }
            enc_object(enc, kqvm_sz_load_ref(cpu, addr), depth);
            return;
        case KQVM_TDK_ARRAY:
            enc_array(enc, kqvm_sz_load_ref(cpu, addr), d->element_type_id, depth);
            return;
        default: {
            kqvm_sbuf_t ignore;
            kqvm_sbuf_init(&ignore);
            enc_shape(enc, &ignore, type_id, depth);
            kqvm_sbuf_free(&ignore);
            if (!enc->failed) {
                enc_fail(enc, "a value of this type cannot be serialized");
            }
            return;
        }
    }
}

/* One entry of the type table (section 2) into `body`: its kind, its canonical name, and its
 * fields' names and shapes, its members, or its arms. */
static void enc_type_entry(kqvm_encoder_t* enc, kqvm_sbuf_t* body, kqvm_type_id_t type_id) {
    kqvm_cpu_t* cpu = enc->cpu;
    const kqvm_type_desc_t* d = kqvm_rtti_get_true(cpu->rtti, type_id);
    if (d == NULL) {
        enc_fail(enc, "a type unknown to its own program");
        return;
    }
    uint8_t kind = d->kind == KQVM_TDK_CLASS ? SZ_CLASS : d->kind == KQVM_TDK_STRUCT ? SZ_STRUCT
                 : d->kind == KQVM_TDK_TUPLE ? SZ_TUPLE : d->kind == KQVM_TDK_ENUM ? SZ_ENUM : SZ_VARIANT;
    kqvm_sbuf_u8(body, kind);
    if (kind == SZ_TUPLE && enc->img == NULL) {
        kqvm_sbuf_u32(body, 0);
    } else {
        char* name = kqvm_serialize_canon_name(cpu, type_id);
        uint32_t len = name != NULL ? (uint32_t)strlen(name) : 0;
        kqvm_sbuf_u32(body, len);
        kqvm_sbuf_bytes(body, name != NULL ? name : "", len);
        pal_free(name);
    }
    if (enc->img != NULL) {
        kqvm_sbuf_u32(body, 0);    /* its package: "" until the image knows it */
    }
    kqvm_type_id_t was_type = enc->where_type;
    uint32_t was_field = enc->where_field;
    kqvm_type_id_t was_owner = enc->sig_owner;
    uint32_t was_member = enc->sig_member;
    enc->where_type = type_id;
    if (kind == SZ_CLASS || kind == SZ_STRUCT || kind == SZ_TUPLE) {
        kqvm_sz_fields_t fields;
        if (!kqvm_sz_fields_of(cpu->rtti, d, &fields)) {
            pal_free(fields.items);
            enc_fail(enc, "out of memory");
            return;
        }
        kqvm_sbuf_u32(body, fields.count);
        for (uint32_t i = 0; i < fields.count && !enc->failed; i++) {
            if (kind != SZ_TUPLE) {
                const char* fname = kqvm_rtti_string(cpu->rtti, fields.items[i].name_idx);
                uint32_t flen = fname != NULL ? (uint32_t)strlen(fname) : 0;
                kqvm_sbuf_u32(body, flen);
                kqvm_sbuf_bytes(body, fname != NULL ? fname : "", flen);
            }
            enc->where_field = fields.items[i].name_idx;
            enc->sig_owner = fields.items[i].owner;
            enc->sig_member = fields.items[i].member;
            enc_shape(enc, body, fields.items[i].type_id, 0);
        }
        pal_free(fields.items);
    } else if (kind == SZ_ENUM) {
        kqvm_sbuf_u32(body, d->enum_member_count);
        for (uint32_t i = 0; i < d->enum_member_count; i++) {
            const char* mname = kqvm_rtti_string(cpu->rtti, d->enum_members[i].name_idx);
            uint32_t mlen = mname != NULL ? (uint32_t)strlen(mname) : 0;
            kqvm_sbuf_u32(body, mlen);
            kqvm_sbuf_bytes(body, mname != NULL ? mname : "", mlen);
        }
    } else {
        kqvm_sbuf_u32(body, d->variant_arm_count);
        for (uint32_t i = 0; i < d->variant_arm_count && !enc->failed; i++) {
            enc->sig_owner = type_id;
            enc->sig_member = i;
            enc_shape(enc, body, d->variant_arms[i].type_id, 0);
        }
    }
    enc->sig_owner = was_owner;
    enc->sig_member = was_member;
    enc->where_type = was_type;
    enc->where_field = was_field;
}

/* The type table (section 2), written once the values are: writing a type's fields' shapes
 * may add types, written after it. */
static void enc_type_table(kqvm_encoder_t* enc, kqvm_sbuf_t* head) {
    kqvm_sbuf_t body;
    kqvm_sbuf_init(&body);
    for (uint32_t t = 0; t < enc->type_count && !enc->failed; t++) {
        enc_type_entry(enc, &body, enc->types[t]);
    }
    kqvm_sbuf_u32(head, enc->type_count);
    kqvm_sbuf_bytes(head, body.buf, body.len);
    if (body.failed) {
        head->failed = 1;
    }
    kqvm_sbuf_free(&body);
}

/* ---- An actor's image (doc/format/image.md) --------------------------------------------------
 *
 * A capture writes the same values as a stream, but every object, array, map and long string
 * becomes a record addressed by the BLAKE3 hash of its bytes, truncated to 16 bytes; a
 * reference is the hash of what it designates. A strongly connected component (a cycle and
 * what holds to it, found by Tarjan's algorithm as the walk goes) is one group record. A long
 * array or map is cut into chunk records -- IMG_CHUNK_BYTES of primitives, IMG_CHUNK_REFS
 * references (a reference is a 16-byte hash: a changed object rewrites the chunk that holds
 * it, so these chunks are kept small), IMG_CHUNK_ITEMS elements or entries otherwise --, so
 * that changing one element rewrites its chunk and the array's record only.
 *
 * A record: kind u8, flags u8, rank u32, content. The rank tells apart two distinct objects of
 * the same content (twins): the n-th one finished with a given content has rank n. A chunk, a
 * type, a long string and a frozen value have no identity of their own: their rank is 0.
 */

#define IMG_HASH 16
#define IMG_CHUNK_BYTES 4096u
#define IMG_CHUNK_ITEMS 256u
#define IMG_CHUNK_REFS 64u
#define IMG_SHORT_STRING 64u
#define IMG_NONE 0xFFFFFFFFu

#define IMG_K_TYPE 1
#define IMG_K_OBJECT 2
#define IMG_K_ARRAY 3
#define IMG_K_CHUNK 4
#define IMG_K_MAP 5
#define IMG_K_ENTRIES 6
#define IMG_K_LONG_STRING 7
#define IMG_K_GROUP 8

#define IMG_F_FROZEN 0x01

#define IMG_V_NIL 0
#define IMG_V_LONG_STRING 2
#define IMG_V_REF 3
#define IMG_V_IN_GROUP 4
#define IMG_V_ACTOR 5
#define IMG_V_GROUP_MEMBER 6
#define IMG_V_FUNCTION 7

#define IMG_ROOT_VERSION 1u

typedef struct {
    uint32_t offset;   /* where the reference goes in the node's content */
    uint32_t target;   /* the node it designates, of the same group */
} img_patch_t;

typedef struct {
    uint64_t addr;            /* 0 for a chunk */
    uint8_t kind;
    uint8_t flags;
    uint32_t index;
    uint32_t low;
    uint8_t on_stack;
    uint8_t done;
    kqvm_sbuf_t body;          /* its content, without the references still unknown */
    img_patch_t* patches;
    uint32_t patch_count;
    uint32_t patch_cap;
    uint8_t hash[IMG_HASH];   /* its record's, or its group's */
    uint32_t member;          /* its rank in its group, IMG_NONE for a record of its own */
    kqvm_type_id_t type;       /* an object's class, an array's element type */
    uint32_t* edges;          /* the nodes its content refers to, in order */
    uint32_t edge_count;
    uint32_t edge_cap;
} img_node_t;

/* A set of 16-byte keys, each with a count. */
typedef struct {
    uint8_t* keys;
    uint32_t* counts;
    uint8_t* used;
    uint32_t cap;
    uint32_t count;
} img_set_t;

struct kqvm_image {
    img_node_t* nodes;
    uint32_t node_count;
    uint32_t node_cap;
    /* address -> node + 1 */
    uint64_t* addr_keys;
    uint32_t* addr_vals;
    uint32_t addr_cap;
    uint32_t addr_count;
    uint32_t* stack;          /* Tarjan's stack */
    uint32_t sp;
    uint32_t stack_cap;
    int discover;             /* the graph is being discovered: references draw edges */
    uint32_t* queue;          /* the nodes discovered, to read */
    uint32_t queue_count;
    uint32_t queue_cap;
    uint32_t* extra;          /* the chunks that join the component being written */
    uint32_t extra_count;
    uint32_t extra_cap;
    uint32_t cur;             /* the node whose content is being read or written */
    img_set_t twins;          /* content -> twins finished so far */
    img_set_t records;        /* the records in the bundle */
    kqvm_type_id_t* type_ids;  /* the types whose record is written */
    uint8_t* type_hashes;
    char** type_names;        /* their canonical names: one type to a name in an image */
    uint32_t type_count;
    uint32_t type_cap;
    kqvm_sbuf_t bundle;        /* [hash, len u32, bytes]... */
    uint32_t record_count;
    const kqvm_frozen_region_t* frozen;
    /* the class of the actor whose image this is: its own object, the only one of an actor
     * class its heap holds, is the image's state; 0 for none */
    kqvm_type_id_t self_type;
    /* the values of a link's frame, not an image: an actor reference is written by its identity
     * and its epoch (3.4 r. 12), and one without identity does not leave (r. 13) */
    int frame;
};

/* Whether the walk is discovering the graph: nothing it writes is kept. */
static int img_discovering(const kqvm_encoder_t* enc) {
    return enc->img->discover;
}

/* Whether `type_id` is the class of the actor whose image this is. */
static int enc_image_self(const kqvm_encoder_t* enc, kqvm_type_id_t type_id) {
    return enc->img->self_type != 0 && enc->img->self_type == type_id;
}

static void img_hash(const uint8_t* bytes, size_t len, uint8_t out[IMG_HASH]) {
    blake3_hasher h;
    blake3_hasher_init(&h);
    blake3_hasher_update(&h, bytes, len);
    blake3_hasher_finalize(&h, out, IMG_HASH);
}

static int img_set_grow(img_set_t* s) {
    uint32_t cap = s->cap > 0 ? s->cap * 2u : 256u;
    uint8_t* keys = (uint8_t*)pal_alloc((size_t)cap * IMG_HASH);
    uint32_t* counts = (uint32_t*)pal_alloc(sizeof(uint32_t) * cap);
    uint8_t* used = (uint8_t*)pal_alloc(cap);
    if (keys == NULL || counts == NULL || used == NULL) {
        pal_free(keys);
        pal_free(counts);
        pal_free(used);
        return 0;
    }
    memset(used, 0, cap);
    for (uint32_t i = 0; i < s->cap; i++) {
        if (!s->used[i]) {
            continue;
        }
        uint32_t h;
        memcpy(&h, s->keys + (size_t)i * IMG_HASH, 4);
        uint32_t j = h & (cap - 1u);
        while (used[j]) {
            j = (j + 1u) & (cap - 1u);
        }
        used[j] = 1;
        memcpy(keys + (size_t)j * IMG_HASH, s->keys + (size_t)i * IMG_HASH, IMG_HASH);
        counts[j] = s->counts[i];
    }
    pal_free(s->keys);
    pal_free(s->counts);
    pal_free(s->used);
    s->keys = keys;
    s->counts = counts;
    s->used = used;
    s->cap = cap;
    return 1;
}

/* The count of `key`, added with 0 when new; NULL when out of memory. */
static uint32_t* img_set_slot(img_set_t* s, const uint8_t key[IMG_HASH], int* added) {
    if ((s->count + 1u) * 2u > s->cap && !img_set_grow(s)) {
        return NULL;
    }
    uint32_t h;
    memcpy(&h, key, 4);
    uint32_t j = h & (s->cap - 1u);
    while (s->used[j]) {
        if (memcmp(s->keys + (size_t)j * IMG_HASH, key, IMG_HASH) == 0) {
            *added = 0;
            return &s->counts[j];
        }
        j = (j + 1u) & (s->cap - 1u);
    }
    s->used[j] = 1;
    memcpy(s->keys + (size_t)j * IMG_HASH, key, IMG_HASH);
    s->counts[j] = 0;
    s->count++;
    *added = 1;
    return &s->counts[j];
}

static void img_set_free(img_set_t* s) {
    pal_free(s->keys);
    pal_free(s->counts);
    pal_free(s->used);
}

static uint32_t img_addr_find(struct kqvm_image* img, uint64_t addr) {
    if (img->addr_cap == 0) {
        return IMG_NONE;
    }
    uint32_t j = (uint32_t)((addr >> 3) * 0x9E3779B1u) & (img->addr_cap - 1u);
    while (img->addr_keys[j] != 0) {
        if (img->addr_keys[j] == addr) {
            return img->addr_vals[j];
        }
        j = (j + 1u) & (img->addr_cap - 1u);
    }
    return IMG_NONE;
}

static int img_addr_put(struct kqvm_image* img, uint64_t addr, uint32_t node) {
    if ((img->addr_count + 1u) * 2u > img->addr_cap) {
        uint32_t cap = img->addr_cap > 0 ? img->addr_cap * 2u : 1024u;
        uint64_t* keys = (uint64_t*)pal_alloc(sizeof(uint64_t) * cap);
        uint32_t* vals = (uint32_t*)pal_alloc(sizeof(uint32_t) * cap);
        if (keys == NULL || vals == NULL) {
            pal_free(keys);
            pal_free(vals);
            return 0;
        }
        memset(keys, 0, sizeof(uint64_t) * cap);
        for (uint32_t i = 0; i < img->addr_cap; i++) {
            if (img->addr_keys[i] == 0) {
                continue;
            }
            uint32_t j = (uint32_t)((img->addr_keys[i] >> 3) * 0x9E3779B1u) & (cap - 1u);
            while (keys[j] != 0) {
                j = (j + 1u) & (cap - 1u);
            }
            keys[j] = img->addr_keys[i];
            vals[j] = img->addr_vals[i];
        }
        pal_free(img->addr_keys);
        pal_free(img->addr_vals);
        img->addr_keys = keys;
        img->addr_vals = vals;
        img->addr_cap = cap;
    }
    uint32_t j = (uint32_t)((addr >> 3) * 0x9E3779B1u) & (img->addr_cap - 1u);
    while (img->addr_keys[j] != 0) {
        j = (j + 1u) & (img->addr_cap - 1u);
    }
    img->addr_keys[j] = addr;
    img->addr_vals[j] = node;
    img->addr_count++;
    return 1;
}

/* Puts a record into the bundle, once. */
static void img_add_record(kqvm_encoder_t* enc, const uint8_t hash[IMG_HASH], const uint8_t* bytes, size_t len) {
    struct kqvm_image* img = enc->img;
    int added = 0;
    if (img_set_slot(&img->records, hash, &added) == NULL) {
        enc_fail(enc, "out of memory");
        return;
    }
    if (!added) {
        return;
    }
    kqvm_sbuf_bytes(&img->bundle, hash, IMG_HASH);
    kqvm_sbuf_u32(&img->bundle, (uint32_t)len);
    kqvm_sbuf_bytes(&img->bundle, bytes, len);
    img->record_count++;
}

/* A record of `kind` over `content`: its twin rank when it has an identity, its hash, and its
 * place in the bundle. */
static void img_seal(kqvm_encoder_t* enc, uint8_t kind, uint8_t flags, int has_identity, const uint8_t* content,
                     size_t len, uint8_t out[IMG_HASH]) {
    uint32_t rank = 0;
    kqvm_sbuf_t rec;
    kqvm_sbuf_init(&rec);
    kqvm_sbuf_u8(&rec, kind);
    kqvm_sbuf_u8(&rec, flags);
    kqvm_sbuf_u32(&rec, 0);
    kqvm_sbuf_bytes(&rec, content, len);
    if (rec.failed) {
        kqvm_sbuf_free(&rec);
        enc_fail(enc, "out of memory");
        return;
    }
    if (has_identity && (flags & IMG_F_FROZEN) == 0) {
        uint8_t key[IMG_HASH];
        img_hash(rec.buf, rec.len, key);         /* the content, rank 0 */
        int added = 0;
        uint32_t* twins = img_set_slot(&enc->img->twins, key, &added);
        if (twins == NULL) {
            kqvm_sbuf_free(&rec);
            enc_fail(enc, "out of memory");
            return;
        }
        rank = (*twins)++;
        memcpy(rec.buf + 2, &rank, 4);
    }
    img_hash(rec.buf, rec.len, out);
    img_add_record(enc, out, rec.buf, rec.len);
    kqvm_sbuf_free(&rec);
}

/* The hash of the record of type `type_id`, written once per capture. A type is listed before
 * its record is written: a field's shape that names it again (a class holding itself) finds it
 * and writes its name only. */
static void img_type_hash(kqvm_encoder_t* enc, kqvm_type_id_t type_id, uint8_t out[IMG_HASH]) {
    struct kqvm_image* img = enc->img;
    for (uint32_t i = 0; i < img->type_count; i++) {
        if (img->type_ids[i] == type_id) {
            memcpy(out, img->type_hashes + (size_t)i * IMG_HASH, IMG_HASH);
            return;
        }
    }
    if (img->type_count == img->type_cap) {
        uint32_t cap = img->type_cap > 0 ? img->type_cap * 2u : 16u;
        kqvm_type_id_t* ids = (kqvm_type_id_t*)pal_alloc(sizeof(kqvm_type_id_t) * cap);
        uint8_t* hashes = (uint8_t*)pal_alloc((size_t)cap * IMG_HASH);
        char** names = (char**)pal_alloc(sizeof(char*) * cap);
        if (ids == NULL || hashes == NULL || names == NULL) {
            pal_free(ids);
            pal_free(hashes);
            pal_free(names);
            enc_fail(enc, "out of memory");
            return;
        }
        if (img->type_count > 0) {
            memcpy(ids, img->type_ids, sizeof(kqvm_type_id_t) * img->type_count);
            memcpy(hashes, img->type_hashes, (size_t)img->type_count * IMG_HASH);
            memcpy(names, img->type_names, sizeof(char*) * img->type_count);
        }
        pal_free(img->type_ids);
        pal_free(img->type_hashes);
        pal_free(img->type_names);
        img->type_names = names;
        img->type_ids = ids;
        img->type_hashes = hashes;
        img->type_cap = cap;
    }
    /* Two loads of two versions of one module give two types of one name: an image names a type
     * by its name, and would read both as one. */
    char* name = kqvm_serialize_canon_name(enc->cpu, type_id);
    for (uint32_t i = 0; name != NULL && i < img->type_count; i++) {
        if (img->type_names[i] != NULL && strcmp(img->type_names[i], name) == 0) {
            char why[320];
            snprintf(why, sizeof why, "two types named %s: two versions of its module, loaded together, cannot be in one image", name);
            pal_free(name);
            enc_fail(enc, why);
            return;
        }
    }
    uint32_t at = img->type_count++;
    img->type_ids[at] = type_id;
    img->type_names[at] = name;
    memset(img->type_hashes + (size_t)at * IMG_HASH, 0, IMG_HASH);
    kqvm_sbuf_t body;
    kqvm_sbuf_init(&body);
    enc_type_entry(enc, &body, type_id);
    if (!enc->failed) {
        img_seal(enc, IMG_K_TYPE, 0, 0, body.buf, body.len, out);
        memcpy(img->type_hashes + (size_t)at * IMG_HASH, out, IMG_HASH);
    }
    kqvm_sbuf_free(&body);
}

/* The record of a type a shape names: written once. */
static void img_type_ensure(kqvm_encoder_t* enc, kqvm_type_id_t type_id) {
    uint8_t ignored[IMG_HASH];
    img_type_hash(enc, type_id, ignored);
}

static int img_hash_order(const void* a, const void* b) {
    return memcmp(a, b, IMG_HASH);
}

/* A new node, entered on Tarjan's stack. */
/* A new node, not yet visited: its address (0 for a chunk), its kind, and what its content is
 * read as -- an object's class, an array's element type. */
static uint32_t img_node_new(kqvm_encoder_t* enc, uint64_t addr, uint8_t kind, kqvm_type_id_t type) {
    struct kqvm_image* img = enc->img;
    if (img->node_count == img->node_cap) {
        uint32_t cap = img->node_cap > 0 ? img->node_cap * 2u : 256u;
        img_node_t* grown = (img_node_t*)pal_alloc(sizeof(img_node_t) * cap);
        if (grown == NULL) {
            enc_fail(enc, "out of memory");
            return IMG_NONE;
        }
        if (img->node_count > 0) {
            memcpy(grown, img->nodes, sizeof(img_node_t) * img->node_count);
        }
        pal_free(img->nodes);
        img->nodes = grown;
        img->node_cap = cap;
    }
    uint32_t n = img->node_count;
    if (addr != 0 && !img_addr_put(img, addr, n)) {
        enc_fail(enc, "out of memory");
        return IMG_NONE;
    }
    img_node_t* node = &img->nodes[n];
    memset(node, 0, sizeof(*node));
    node->addr = addr;
    node->kind = kind;
    node->type = type;
    node->flags = (addr != 0 && kqvm_frozen_contains(img->frozen, addr)) ? IMG_F_FROZEN : 0;
    node->index = IMG_NONE;
    node->member = IMG_NONE;
    kqvm_sbuf_init(&node->body);
    img->node_count++;
    return n;
}

/* Appends `v` to a growable list of node numbers. */
static int img_list_push(uint32_t** items, uint32_t* count, uint32_t* cap, uint32_t v) {
    if (*count == *cap) {
        uint32_t grown_cap = *cap > 0 ? *cap * 2u : 8u;
        uint32_t* grown = (uint32_t*)pal_alloc(sizeof(uint32_t) * grown_cap);
        if (grown == NULL) {
            return 0;
        }
        if (*count > 0) {
            memcpy(grown, *items, sizeof(uint32_t) * *count);
        }
        pal_free(*items);
        *items = grown;
        *cap = grown_cap;
    }
    (*items)[(*count)++] = v;
    return 1;
}

/* Writes into the current content a reference to `target`: its hash when its record is
 * finished, a patch otherwise -- it is then of the group being written. */
static void img_write_ref(kqvm_encoder_t* enc, uint32_t target) {
    struct kqvm_image* img = enc->img;
    img_node_t* t = &img->nodes[target];
    if (t->done) {
        if (t->member == IMG_NONE) {
            kqvm_sbuf_u8(&enc->out, IMG_V_REF);
            kqvm_sbuf_bytes(&enc->out, t->hash, IMG_HASH);
        } else {
            kqvm_sbuf_u8(&enc->out, IMG_V_GROUP_MEMBER);
            kqvm_sbuf_bytes(&enc->out, t->hash, IMG_HASH);
            kqvm_sbuf_u32(&enc->out, t->member);
        }
        return;
    }
    if (img->cur == IMG_NONE) {
        enc_fail(enc, "a reference outside any record");
        return;
    }
    img_node_t* cur = &img->nodes[img->cur];
    if (cur->patch_count == cur->patch_cap) {
        uint32_t cap = cur->patch_cap > 0 ? cur->patch_cap * 2u : 4u;
        img_patch_t* grown = (img_patch_t*)pal_alloc(sizeof(img_patch_t) * cap);
        if (grown == NULL) {
            enc_fail(enc, "out of memory");
            return;
        }
        if (cur->patch_count > 0) {
            memcpy(grown, cur->patches, sizeof(img_patch_t) * cur->patch_count);
        }
        pal_free(cur->patches);
        cur->patches = grown;
        cur->patch_cap = cap;
    }
    cur->patches[cur->patch_count].offset = (uint32_t)enc->out.len;
    cur->patches[cur->patch_count].target = target;
    cur->patch_count++;
}

/* A node's content with its references to its group written: rank in the group. */
static void img_materialize(kqvm_encoder_t* enc, const img_node_t* node, kqvm_sbuf_t* out) {
    size_t at = 0;
    for (uint32_t i = 0; i < node->patch_count; i++) {
        const img_patch_t* p = &node->patches[i];
        kqvm_sbuf_bytes(out, node->body.buf + at, p->offset - at);
        kqvm_sbuf_u8(out, IMG_V_IN_GROUP);
        kqvm_sbuf_u32(out, enc->img->nodes[p->target].member);
        at = p->offset;
    }
    kqvm_sbuf_bytes(out, node->body.buf + at, node->body.len - at);
}

static int img_has_identity(uint8_t kind) {
    return kind == IMG_K_OBJECT || kind == IMG_K_ARRAY || kind == IMG_K_MAP;
}

static void img_node_release(img_node_t* node) {
    kqvm_sbuf_free(&node->body);
    pal_free(node->patches);
    node->patches = NULL;
    node->patch_count = 0;
    node->patch_cap = 0;
    pal_free(node->edges);
    node->edges = NULL;
    node->edge_count = 0;
    node->edge_cap = 0;
}

/* Seals a component: one record when it is one node that holds no reference to itself, else
 * one group record whose members are numbered in the given order. */
static void img_seal_component(kqvm_encoder_t* enc, const uint32_t* members, uint32_t count) {
    struct kqvm_image* img = enc->img;
    img_node_t* first = &img->nodes[members[0]];
    if (count == 1 && first->patch_count == 0) {
        img_seal(enc, first->kind, first->flags, img_has_identity(first->kind), first->body.buf, first->body.len,
                 first->hash);
        first->done = 1;
        img_node_release(first);
        return;
    }
    for (uint32_t i = 0; i < count; i++) {
        img->nodes[members[i]].member = i;
    }
    kqvm_sbuf_t group;
    kqvm_sbuf_init(&group);
    kqvm_sbuf_u32(&group, count);
    uint8_t flags = IMG_F_FROZEN;
    for (uint32_t i = 0; i < count; i++) {
        img_node_t* m = &img->nodes[members[i]];
        kqvm_sbuf_u8(&group, m->kind);
        kqvm_sbuf_u8(&group, m->flags);
        size_t len_at = group.len;
        kqvm_sbuf_u32(&group, 0);
        img_materialize(enc, m, &group);
        if (!group.failed) {
            uint32_t len = (uint32_t)(group.len - len_at - 4);
            memcpy(group.buf + len_at, &len, 4);
        }
        flags &= m->flags;
    }
    uint8_t hash[IMG_HASH];
    if (group.failed) {
        enc_fail(enc, "out of memory");
    } else {
        img_seal(enc, IMG_K_GROUP, flags, 1, group.buf, group.len, hash);
    }
    kqvm_sbuf_free(&group);
    for (uint32_t i = 0; i < count; i++) {
        img_node_t* m = &img->nodes[members[i]];
        memcpy(m->hash, hash, IMG_HASH);
        m->done = 1;
        img_node_release(m);
    }
}

/* A reference to the object, array or map at `addr`. While the graph is discovered, the node
 * is made if new, queued, and an edge drawn from the node being read; once it is written, the
 * reference is the node's hash, or its rank in the group being written. */
static void img_ref_node(kqvm_encoder_t* enc, uint64_t addr, uint8_t kind, kqvm_type_id_t type) {
    struct kqvm_image* img = enc->img;
    uint32_t n = img_addr_find(img, addr);
    if (!img->discover) {
        if (n == IMG_NONE) {
            enc_fail(enc, "a value the walk did not meet");
            return;
        }
        img_write_ref(enc, n);
        return;
    }
    if (n == IMG_NONE) {
        n = img_node_new(enc, addr, kind, type);
        if (enc->failed || !img_list_push(&img->queue, &img->queue_count, &img->queue_cap, n)) {
            enc_fail(enc, "out of memory");
            return;
        }
    }
    if (img->cur != IMG_NONE) {
        img_node_t* cur = &img->nodes[img->cur];
        if (!img_list_push(&cur->edges, &cur->edge_count, &cur->edge_cap, n)) {
            enc_fail(enc, "out of memory");
        }
    }
}

static void img_object(kqvm_encoder_t* enc, uint64_t start, kqvm_type_id_t real, const kqvm_type_desc_t* desc, int depth) {
    (void)desc;
    (void)depth;
    uint8_t type_hash[IMG_HASH];
    img_type_hash(enc, real, type_hash);
    if (!enc->failed) {
        img_ref_node(enc, start, IMG_K_OBJECT, real);
    }
}

static void img_array(kqvm_encoder_t* enc, uint64_t ref, kqvm_type_id_t element_type, int depth) {
    (void)depth;
    img_ref_node(enc, ref, IMG_K_ARRAY, element_type);
}

static void img_map(kqvm_encoder_t* enc, uint64_t m, int depth) {
    (void)depth;
    img_ref_node(enc, m, IMG_K_MAP, 0);
}

/* Elements [from, to) of an array: raw little-endian bytes for primitives. */
static void img_elements(kqvm_encoder_t* enc, const kqvm_array_view_t* view, kqvm_type_id_t element_type, uint32_t from,
                         uint32_t to) {
    uint8_t code = kqvm_serialize_prim_code(element_type);
    if (code != 0 && kqvm_serialize_prim_width(code) == view->elem_size) {
        if (!enc->img->discover) {
            kqvm_sbuf_bytes(&enc->out, kqvm_mem_ptr(enc->cpu->mem, view->elements_off + (uint64_t)from * view->elem_size),
                           (size_t)(to - from) * view->elem_size);
        }
        return;
    }
    for (uint32_t i = from; i < to && !enc->failed; i++) {
        enc_value(enc, view->elements_off + (uint64_t)i * view->elem_size, element_type, 1);
    }
}

/* Entries of a map's used slots from `slot`, the free ones skipped, at most `wanted`; gives
 * the next slot. */
static uint32_t img_entries(kqvm_encoder_t* enc, const kqvm_array_view_t* view, uint32_t used, uint32_t slot,
                            uint32_t wanted, uint32_t* written) {
    kqvm_cpu_t* cpu = enc->cpu;
    uint32_t got = 0;
    while (slot < used && got < wanted && !enc->failed) {
        uint64_t e = view->elements_off + (uint64_t)slot * KQVM_MAP_ENTRY_SIZE;
        slot++;
        uint32_t meta, key_kind, val_kind;
        uint64_t key, value;
        memcpy(&meta, kqvm_mem_ptr(cpu->mem, e + KQVM_MAP_ENTRY_OFF_META), 4);
        if ((meta & KQVM_MAP_META_USED) == 0) {
            continue;
        }
        memcpy(&key, kqvm_mem_ptr(cpu->mem, e + KQVM_MAP_ENTRY_OFF_KEY), 8);
        memcpy(&value, kqvm_mem_ptr(cpu->mem, e + KQVM_MAP_ENTRY_OFF_VALUE), 8);
        memcpy(&key_kind, kqvm_mem_ptr(cpu->mem, e + KQVM_MAP_ENTRY_OFF_KEY_KIND), 4);
        memcpy(&val_kind, kqvm_mem_ptr(cpu->mem, e + KQVM_MAP_ENTRY_OFF_VAL_KIND), 4);
        kqvm_val_t k, v;
        k.tag = (kqvm_type_id_t)key_kind;
        k.as.u64 = key;
        v.tag = (kqvm_type_id_t)val_kind;
        v.as.u64 = value;
        enc_map_value(enc, k, 0);
        enc_map_value(enc, v, 0);
        got++;
    }
    *written += got;
    return slot;
}

/* A chunk of a long array or map, written as a node of its own: sealed at once when it holds
 * no reference into the group being written, else a member of that group. */
static uint32_t img_chunk_begin(kqvm_encoder_t* enc, uint8_t kind, kqvm_sbuf_t* saved_out, uint32_t* saved_cur) {
    uint32_t k = img_node_new(enc, 0, kind, 0);
    if (enc->failed) {
        return IMG_NONE;
    }
    *saved_out = enc->out;
    *saved_cur = enc->img->cur;
    kqvm_sbuf_init(&enc->out);
    enc->img->cur = k;
    return k;
}

static void img_chunk_end(kqvm_encoder_t* enc, uint32_t k, kqvm_sbuf_t* saved_out, uint32_t saved_cur) {
    struct kqvm_image* img = enc->img;
    if (enc->out.failed) {
        enc_fail(enc, "out of memory");
    }
    img->nodes[k].body = enc->out;
    enc->out = *saved_out;
    img->cur = saved_cur;
    if (enc->failed) {
        return;
    }
    if (img->nodes[k].patch_count == 0) {
        img_seal_component(enc, &k, 1);
    } else if (!img_list_push(&img->extra, &img->extra_count, &img->extra_cap, k)) {
        enc_fail(enc, "out of memory");
        return;
    }
    img_write_ref(enc, k);
}

/* The content of node `n`: read for its references while the graph is discovered, written
 * once every node it reaches outside its component is sealed. */
static void img_content(kqvm_encoder_t* enc, uint32_t n) {
    struct kqvm_image* img = enc->img;
    kqvm_cpu_t* cpu = enc->cpu;
    img_node_t node = img->nodes[n];             /* a copy: chunks may grow the table */
    switch (node.kind) {
        case IMG_K_OBJECT: {
            const kqvm_type_desc_t* desc = kqvm_rtti_get_true(cpu->rtti, node.type);
            uint8_t type_hash[IMG_HASH];
            img_type_hash(enc, node.type, type_hash);
            kqvm_sbuf_bytes(&enc->out, type_hash, IMG_HASH);
            enc_fields(enc, node.addr, node.type, desc, 0);
            return;
        }
        case IMG_K_ARRAY: {
            kqvm_array_view_t view;
            if (!kqvm_array_load(cpu, node.addr, &view)) {
                enc_fail(enc, "a corrupt array");
                return;
            }
            const kqvm_type_desc_t* ad = kqvm_rtti_get_true(cpu->rtti, view.array_type);
            enc_shape(enc, &enc->out, node.type, 0);
            kqvm_sbuf_u32(&enc->out, ad != NULL ? ad->fixed_size : 0);
            kqvm_sbuf_u64(&enc->out, view.size);
            /* primitives by their width, references by 64, anything else by 256 */
            uint8_t code = kqvm_serialize_prim_code(node.type);
            uint32_t per = code != 0 && view.elem_size > 0 ? IMG_CHUNK_BYTES / (uint32_t)view.elem_size
                           : kqvm_rtti_is_reference_field(cpu->rtti, node.type) ? IMG_CHUNK_REFS
                                                                                : IMG_CHUNK_ITEMS;
            if (view.size <= per || img->discover) {
                kqvm_sbuf_u32(&enc->out, 0);          /* no chunk: the elements follow */
                img_elements(enc, &view, node.type, 0, view.size);
                return;
            }
            uint32_t chunks = (view.size + per - 1u) / per;
            kqvm_sbuf_u32(&enc->out, chunks);
            kqvm_sbuf_u32(&enc->out, per);
            for (uint32_t c = 0; c < chunks && !enc->failed; c++) {
                kqvm_sbuf_t saved;
                uint32_t saved_cur;
                uint32_t k = img_chunk_begin(enc, IMG_K_CHUNK, &saved, &saved_cur);
                if (k == IMG_NONE) {
                    return;
                }
                uint32_t to = c * per + per < view.size ? c * per + per : view.size;
                img_elements(enc, &view, node.type, c * per, to);
                img_chunk_end(enc, k, &saved, saved_cur);
            }
            return;
        }
        case IMG_K_MAP: {
            uint64_t entries = kqvm_sz_load_ref(cpu, node.addr + KQVM_MAP_OFF_BUCKETS);
            uint32_t used = 0, size = 0;
            memcpy(&used, kqvm_mem_ptr(cpu->mem, node.addr + KQVM_MAP_OFF_USED), 4);
            memcpy(&size, kqvm_mem_ptr(cpu->mem, node.addr + KQVM_MAP_OFF_SIZE), 4);
            kqvm_array_view_t view;
            memset(&view, 0, sizeof(view));
            if (entries != 0 && size > 0 && !kqvm_array_load(cpu, entries, &view)) {
                enc_fail(enc, "a corrupt map");
                return;
            }
            if (entries == 0) {
                size = 0;
            }
            kqvm_sbuf_u64(&enc->out, size);
            uint32_t written = 0;
            if (size <= IMG_CHUNK_ITEMS || img->discover) {
                kqvm_sbuf_u32(&enc->out, 0);          /* no chunk: the entries follow */
                img_entries(enc, &view, used, 0, size, &written);
            } else {
                uint32_t chunks = (size + IMG_CHUNK_ITEMS - 1u) / IMG_CHUNK_ITEMS;
                kqvm_sbuf_u32(&enc->out, chunks);
                kqvm_sbuf_u32(&enc->out, IMG_CHUNK_ITEMS);
                uint32_t slot = 0;
                for (uint32_t c = 0; c < chunks && !enc->failed; c++) {
                    kqvm_sbuf_t saved;
                    uint32_t saved_cur;
                    uint32_t k = img_chunk_begin(enc, IMG_K_ENTRIES, &saved, &saved_cur);
                    if (k == IMG_NONE) {
                        return;
                    }
                    slot = img_entries(enc, &view, used, slot, IMG_CHUNK_ITEMS, &written);
                    img_chunk_end(enc, k, &saved, saved_cur);
                }
            }
            if (!enc->failed && written != size) {
                enc_fail(enc, "a corrupt map");
            }
            return;
        }
        default:
            enc_fail(enc, "a node of no kind");
            return;
    }
}

/* Writes the content of node `n` into its body. */
static void img_write_node(kqvm_encoder_t* enc, uint32_t n) {
    struct kqvm_image* img = enc->img;
    kqvm_sbuf_t saved = enc->out;
    uint32_t saved_cur = img->cur;
    kqvm_sbuf_init(&enc->out);
    img->cur = n;
    img_content(enc, n);
    if (enc->out.failed) {
        enc_fail(enc, "out of memory");
    }
    img->nodes[n].body = enc->out;
    enc->out = saved;
    img->cur = saved_cur;
}

/* A component found: its members written, then sealed -- every node it reaches outside it
 * is sealed already. */
static void img_component(kqvm_encoder_t* enc, const uint32_t* members, uint32_t count) {
    struct kqvm_image* img = enc->img;
    img->extra_count = 0;
    for (uint32_t i = 0; i < count && !enc->failed; i++) {
        img_write_node(enc, members[i]);
    }
    if (enc->failed) {
        return;
    }
    if (img->extra_count == 0) {
        img_seal_component(enc, members, count);
        return;
    }
    /* chunks that refer into the component are members of its group, after its nodes */
    uint32_t total = count + img->extra_count;
    uint32_t* all = (uint32_t*)pal_alloc(sizeof(uint32_t) * total);
    if (all == NULL) {
        enc_fail(enc, "out of memory");
        return;
    }
    memcpy(all, members, sizeof(uint32_t) * count);
    memcpy(all + count, img->extra, sizeof(uint32_t) * img->extra_count);
    img_seal_component(enc, all, total);
    pal_free(all);
}

/* Tarjan's algorithm, without recursion, over the nodes from `first` on: each strongly
 * connected component, as it closes, is written and sealed. A node before `first` was sealed
 * by an earlier walk. */
static void img_components(kqvm_encoder_t* enc, uint32_t first) {
    struct kqvm_image* img = enc->img;
    uint32_t next_index = 0;
    uint32_t* frames = NULL;                     /* (node, next edge) pairs */
    uint32_t frame_count = 0, frame_cap = 0;
    img->sp = 0;
    for (uint32_t root = first; root < img->node_count && !enc->failed; root++) {
        if (img->nodes[root].index != IMG_NONE || img->nodes[root].addr == 0) {
            continue;
        }
        uint32_t v = root;
        for (;;) {
            if (img->nodes[v].index == IMG_NONE) {
                img->nodes[v].index = next_index;
                img->nodes[v].low = next_index;
                next_index++;
                if (!img_list_push(&img->stack, &img->sp, &img->stack_cap, v) ||
                    !img_list_push(&frames, &frame_count, &frame_cap, v) ||
                    !img_list_push(&frames, &frame_count, &frame_cap, 0)) {
                    enc_fail(enc, "out of memory");
                    break;
                }
                img->nodes[v].on_stack = 1;
            }
            uint32_t top = frames[frame_count - 2];
            uint32_t e = frames[frame_count - 1];
            img_node_t* t = &img->nodes[top];
            if (e < t->edge_count) {
                frames[frame_count - 1] = e + 1;
                uint32_t w = t->edges[e];
                img_node_t* wn = &img->nodes[w];
                if (w < first || wn->done) {
                    continue;
                }
                if (wn->index == IMG_NONE) {
                    v = w;                       /* down */
                    continue;
                }
                if (wn->on_stack && wn->index < t->low) {
                    t->low = wn->index;
                }
                continue;
            }
            /* every edge of `top` followed: up */
            frame_count -= 2;
            if (t->low == t->index) {
                uint32_t at = img->sp;
                do {
                    at--;
                } while (img->stack[at] != top);
                for (uint32_t i = at; i < img->sp; i++) {
                    img->nodes[img->stack[i]].on_stack = 0;
                }
                img_component(enc, img->stack + at, img->sp - at);
                img->sp = at;
                if (enc->failed) {
                    break;
                }
            }
            if (frame_count == 0) {
                break;
            }
            img_node_t* parent = &img->nodes[frames[frame_count - 2]];
            if (img->nodes[top].low < parent->low) {
                parent->low = img->nodes[top].low;
            }
            v = frames[frame_count - 2];
        }
    }
    pal_free(frames);
}

/* Forgets the nodes from `first` on: a walk that failed leaves none half made. */
static void img_rollback(struct kqvm_image* img, uint32_t first) {
    for (uint32_t i = first; i < img->node_count; i++) {
        img_node_release(&img->nodes[i]);
    }
    img->node_count = first;
    if (img->addr_cap > 0) {
        memset(img->addr_keys, 0, sizeof(uint64_t) * img->addr_cap);
    }
    img->addr_count = 0;
    for (uint32_t i = 0; i < first; i++) {
        if (img->nodes[i].addr != 0) {
            img_addr_put(img, img->nodes[i].addr, i);
        }
    }
    img->queue_count = 0;
    img->sp = 0;
    img->cur = IMG_NONE;
    img->discover = 0;
}

/* Writes a value into `enc->out` (`write` does it, from `arg`), every object, array and map
 * it reaches sealed first: the graph is discovered without recursion, its components found,
 * then each written. The only recursion left is that of a value written in place -- a struct
 * in a struct --, as deep as its types nest. */
static void img_walk(kqvm_encoder_t* enc, void (*write)(kqvm_encoder_t*, void*), void* arg) {
    struct kqvm_image* img = enc->img;
    uint32_t first = img->node_count;
    kqvm_sbuf_t out = enc->out;
    kqvm_sbuf_init(&enc->out);                    /* what discovering writes is dropped */
    img->discover = 1;
    img->cur = IMG_NONE;
    img->queue_count = 0;
    write(enc, arg);
    for (uint32_t q = 0; q < img->queue_count && !enc->failed; q++) {
        img->cur = img->queue[q];
        img_content(enc, img->queue[q]);
    }
    kqvm_sbuf_free(&enc->out);
    enc->out = out;
    img->cur = IMG_NONE;
    img->discover = 0;
    if (!enc->failed) {
        img_components(enc, first);
    }
    if (!enc->failed) {
        write(enc, arg);
    }
}

static void img_long_string(kqvm_encoder_t* enc, uint64_t str, const uint8_t* bytes, uint32_t len) {
    (void)str;
    kqvm_sbuf_t content;
    kqvm_sbuf_init(&content);
    kqvm_sbuf_u32(&content, len);
    kqvm_sbuf_bytes(&content, bytes, len);
    uint8_t hash[IMG_HASH];
    if (content.failed) {
        enc_fail(enc, "out of memory");
    } else {
        img_seal(enc, IMG_K_LONG_STRING, 0, 0, content.buf, content.len, hash);
    }
    kqvm_sbuf_free(&content);
    if (!enc->failed) {
        kqvm_sbuf_u8(&enc->out, IMG_V_LONG_STRING);
        kqvm_sbuf_bytes(&enc->out, hash, IMG_HASH);
    }
}

static void img_free(struct kqvm_image* img) {
    for (uint32_t i = 0; i < img->node_count; i++) {
        img_node_release(&img->nodes[i]);
    }
    pal_free(img->nodes);
    pal_free(img->addr_keys);
    pal_free(img->addr_vals);
    pal_free(img->stack);
    pal_free(img->queue);
    pal_free(img->extra);
    img_set_free(&img->twins);
    img_set_free(&img->records);
    for (uint32_t i = 0; img->type_names != NULL && i < img->type_count; i++) {
        pal_free(img->type_names[i]);
    }
    pal_free(img->type_names);
    pal_free(img->type_ids);
    pal_free(img->type_hashes);
    kqvm_sbuf_free(&img->bundle);
}

/* img_walk's writer of an image's state: the reference to the object. */
static void img_write_state(kqvm_encoder_t* enc, void* arg) {
    enc_object(enc, ((const kqvm_val_t*)arg)->as.u64, 0);
}

/* The SHA-256 of the file `f` names, computed at the first call and kept; zeros when it cannot be
 * known: a binary loaded from memory, a file changed since it was loaded, a VM built without
 * OpenSSL. The registry's lock held. */
static void img_file_sha256(kqvm_binary_file_t* f, uint8_t out[32]) {
    if (f->sha256_state == 0) {
        f->sha256_state = -1;
#if KQVM_ENABLE_CRYPTO
        pal_file_info_t info;
        uint8_t* data = NULL;
        size_t size = 0;
        if (f->path != NULL && pal_file_info(f->path, 1, &info) && info.size == f->size &&
            info.mtime_ns == f->mtime_ns && pal_read_file(f->path, &data, &size)) {
            unsigned int n = 0;
            if ((int64_t)size == f->size && EVP_Digest(data, size, f->sha256, &n, EVP_sha256(), NULL) == 1 && n == 32) {
                f->sha256_state = 1;
            }
            pal_free(data);
        }
#endif
    }
    if (f->sha256_state == 1) {
        memcpy(out, f->sha256, 32);
    } else {
        memset(out, 0, 32);
    }
}

/* The package of the class `cls` -- that of the binary defining it: the program, or the library
 * whose own type it is -- and that package's version, into `name` and `version` ("" when the
 * binary names none); with `kqd`, the binary's SHA-256 there. */
static void img_class_package(kqvm_cpu_t* cpu, kqvm_type_id_t cls, char* name, size_t name_cap, char* version,
                              size_t version_cap, uint8_t* kqd) {
    name[0] = '\0';
    version[0] = '\0';
    if (kqd != NULL) {
        memset(kqd, 0, 32);
    }
    kqvm_dynlib_registry_t* reg = cpu->dynlibs;
    if (reg == NULL) {
        return;
    }
    kqvm_dynlib_lock(reg);
    kqvm_dynlib_t* lib = kqvm_dynlib_owner_of(reg, cls);
    const kqvm_compat_t* compat = lib != NULL ? &lib->compat : &reg->program_compat;
    if (compat->package_name != NULL) {
        snprintf(name, name_cap, "%s", compat->package_name);
    }
    if (compat->package_version != NULL) {
        snprintf(version, version_cap, "%s", compat->package_version);
    }
    if (kqd != NULL) {
        img_file_sha256(lib != NULL ? &lib->file : &reg->program_file, kqd);
    }
    kqvm_dynlib_unlock(reg);
}

/* The actor `id` named in its process (`local:<process>:<id>`, image.md 4) into `out`: its length. */
static int img_local_name(uint64_t id, char* out, size_t cap) {
    int n = snprintf(out, cap, "local:%016llx:%llu", (unsigned long long)img_process_identity(), (unsigned long long)id);
    return n > 0 && (size_t)n < cap ? n : 0;
}

int kqvm_actor_local_name(uint64_t id, char* out, size_t cap) {
    return img_local_name(id, out, cap);
}

/* The root's fields after its version (image.md 3): the actor's identity in its process's form
 * (`local:<process>:<id>`; "" for the image of an object that is no actor), the epoch of its
 * instance (0 for an object that is no actor's), its class's package and that package's version, and the SHA-256 of the
 * binary that defines the class. */
static void img_root_head(kqvm_sbuf_t* b, kqvm_cpu_t* cpu, kqvm_type_id_t cls, uint64_t actor_id, uint64_t epoch) {
    char text[64];
    int n = actor_id != KQVM_ACTOR_NIL ? img_local_name(actor_id, text, sizeof text) : 0;
    kqvm_sbuf_u32(b, (uint32_t)n);
    kqvm_sbuf_bytes(b, text, (size_t)n);
    kqvm_sbuf_u64(b, epoch);
    char package[512];
    char version[128];
    uint8_t kqd[32];
    img_class_package(cpu, cls, package, sizeof package, version, sizeof version, kqd);
    kqvm_sbuf_u32(b, (uint32_t)strlen(package));
    kqvm_sbuf_bytes(b, package, strlen(package));
    kqvm_sbuf_u32(b, (uint32_t)strlen(version));
    kqvm_sbuf_bytes(b, version, strlen(version));
    kqvm_sbuf_bytes(b, kqd, sizeof kqd);
}

/* `__image_capture<T>(state: T) -> array<uint8, 0>`: the image of an object at rest, as a
 * bundle -- record count u32, then each record (hash, length u32, bytes), the root last, then
 * the root's hash. Throws a SerializeException saying what cannot be written, and where. */
static int kqvm_native_serialize_image_capture(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t value = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_encoder_t* enc = (kqvm_encoder_t*)pal_alloc(sizeof(kqvm_encoder_t));
    struct kqvm_image* img = (struct kqvm_image*)pal_alloc(sizeof(struct kqvm_image));
    if (enc == NULL || img == NULL) {
        pal_free(enc);
        pal_free(img);
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    memset(enc, 0, sizeof(*enc));
    memset(img, 0, sizeof(*img));
    enc->cpu = cpu;
    enc->caller = cpu;   /* its message's deadline, tested as it walks */
    enc->img = img;
    img->cur = IMG_NONE;
    img->frozen = kqvm_frozen_process_region();
    kqvm_sbuf_init(&enc->out);
    kqvm_sbuf_init(&img->bundle);
    kqvm_sbuf_u32(&img->bundle, 0);               /* the record count, known at the end */

    /* Nothing allocates while the graph is walked: an allocation could collect, and move,
     * the objects already met. */
    kqvm_type_id_t root = kqvm_sz_refine(cpu, value.tag, value.as.u64);
    const kqvm_type_desc_t* rd = root >= KQVM_USER_TYPE_ID_START ? kqvm_rtti_get_true(cpu->rtti, root) : NULL;
    uint64_t start = 0;
    if (value.as.u64 != 0 && (root == KQVM_TYPE_ADDRESS || (rd != NULL && rd->kind == KQVM_TDK_CLASS))) {
        start = kqvm_sz_object_start(cpu, value.as.u64);
    }
    kqvm_type_id_t real = 0;
    const kqvm_type_desc_t* desc = NULL;
    if (start != 0 && kqvm_heap_object_type_at(cpu->mem, start, &real)) {
        desc = kqvm_rtti_get_true(cpu->rtti, real);
    }
    if (desc != NULL && desc->kind == KQVM_TDK_CLASS && desc->is_actor) {
        /* an actor's own object: in its heap, an object of an actor class is the actor itself
         * (another actor is reached by its identity, never by an address) */
        img->self_type = real;
    }
    if (desc == NULL || desc->kind != KQVM_TDK_CLASS) {
        enc_fail(enc, "an image's state is an object");
    } else {
        img_walk(enc, img_write_state, &value);  /* its reference, into the root's content */
    }
    if (!enc->failed) {
        uint8_t class_hash[IMG_HASH];
        img_type_hash(enc, real, class_hash);
        kqvm_sbuf_t rec;                          /* the root record (`root` names its type above) */
        kqvm_sbuf_init(&rec);
        kqvm_sbuf_u32(&rec, kqvm_names_image_magic());
        kqvm_sbuf_u32(&rec, IMG_ROOT_VERSION);
        img_root_head(&rec, cpu, real, img->self_type != 0 ? cpu->actor_id : KQVM_ACTOR_NIL,
                      img->self_type != 0 && cpu->self_actor != NULL ? kqvm_actor_epoch_of(cpu->self_actor) : 0);
        kqvm_sbuf_u8(&rec, 1);                   /* at rest */
        kqvm_sbuf_bytes(&rec, class_hash, IMG_HASH);
        kqvm_sbuf_bytes(&rec, enc->out.buf, enc->out.len);   /* the state's reference */
        /* every type record, in the order of their hashes: what names them is a shape */
        qsort(img->type_hashes, img->type_count, IMG_HASH, img_hash_order);
        kqvm_sbuf_u32(&rec, img->type_count);
        kqvm_sbuf_bytes(&rec, img->type_hashes, (size_t)img->type_count * IMG_HASH);
        kqvm_sbuf_u32(&rec, 0);                  /* no section */
        uint8_t root_hash[IMG_HASH];
        img_hash(rec.buf, rec.len, root_hash);
        img_add_record(enc, root_hash, rec.buf, rec.len);
        kqvm_sbuf_bytes(&img->bundle, root_hash, IMG_HASH);
        if (rec.failed) {
            enc_fail(enc, "out of memory");
        }
        kqvm_sbuf_free(&rec);
    }
    if (!enc->failed && (enc->out.failed || img->bundle.failed)) {
        enc_fail(enc, "out of memory");
    }
    kqvm_sbuf_free(&enc->out);
    if (enc->failed) {
        char why[sizeof(enc->why)];
        memcpy(why, enc->why, sizeof(why));
        img_free(img);
        pal_free(img);
        pal_free(enc);
        return sz_throw(cpu, why, strlen(why));
    }
    memcpy(img->bundle.buf, &img->record_count, 4);
    kqvm_type_id_t byte_array_type;
    kqvm_val_t result;
    uint32_t total = (uint32_t)img->bundle.len;
    if (!kqvm_serialize_byte_array_type(cpu->rtti, &byte_array_type) ||
        !kqvm_array_create(cpu, byte_array_type, total, total, 1, &result)) {
        img_free(img);
        pal_free(img);
        pal_free(enc);
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    kqvm_array_view_t view;
    kqvm_array_load(cpu, result.as.u64, &view);
    memcpy(kqvm_mem_ptr(cpu->mem, view.elements_off), img->bundle.buf, total);
    img_free(img);
    pal_free(img);
    pal_free(enc);
    kqvm_native_write_stack(cpu, d0, result);
    return 1;
}

/* The records of a bundle, one call per record; 0 when the bundle is malformed. */
static int img_bundle_each(const uint8_t* buf, uint32_t len, int (*each)(void*, const uint8_t*, uint32_t), void* arg) {
    kqvm_sreader_t r;
    r.buf = buf;
    r.len = len;
    r.pos = 0;
    r.failed = 0;
    uint32_t count = kqvm_sread_u32(&r);
    for (uint32_t i = 0; i < count && !r.failed; i++) {
        const uint8_t* hash = kqvm_sread_bytes(&r, IMG_HASH);
        uint32_t rec_len = kqvm_sread_u32(&r);
        kqvm_sread_bytes(&r, rec_len);
        if (!r.failed && !each(arg, hash, rec_len)) {
            return 0;
        }
    }
    return !r.failed;
}

static int img_collect_hash(void* arg, const uint8_t* hash, uint32_t len) {
    (void)len;
    int added = 0;
    return img_set_slot((img_set_t*)arg, hash, &added) != NULL;
}

typedef struct {
    img_set_t* old;
    int64_t bytes;
} img_new_bytes_t;

static int img_count_new(void* arg, const uint8_t* hash, uint32_t len) {
    img_new_bytes_t* nb = (img_new_bytes_t*)arg;
    int added = 0;
    uint32_t* slot = img_set_slot(nb->old, hash, &added);
    if (slot == NULL) {
        return 0;
    }
    if (added) {
        nb->bytes += IMG_HASH + 4 + (int64_t)len;   /* written as the bundle writes it */
    }
    return 1;
}

/* `__image_new_bytes(old: array<uint8, 0>, new: array<uint8, 0>) -> int64`: what writing the
 * image `new` costs to a store that holds `old`: the bytes of its records `old` has not; -1
 * when either is no bundle. */
static int kqvm_native_serialize_image_new_bytes(kqvm_cpu_t* cpu) {
    size_t d0, d1;
    kqvm_val_t old_val = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_val_t new_val = kqvm_native_read_stack(cpu, d0, &d1);
    int64_t result = -1;
    kqvm_array_view_t old_view, new_view;
    if (old_val.as.u64 != 0 && new_val.as.u64 != 0 && kqvm_array_load(cpu, old_val.as.u64, &old_view) &&
        kqvm_array_load(cpu, new_val.as.u64, &new_view)) {
        img_set_t seen;
        memset(&seen, 0, sizeof(seen));
        img_new_bytes_t nb;
        nb.old = &seen;
        nb.bytes = 0;
        if (img_bundle_each(kqvm_mem_ptr(cpu->mem, old_view.elements_off), old_view.size, img_collect_hash, &seen) &&
            img_bundle_each(kqvm_mem_ptr(cpu->mem, new_view.elements_off), new_view.size, img_count_new, &nb)) {
            result = nb.bytes;
        }
        img_set_free(&seen);
    }
    kqvm_native_write_stack(cpu, d0 + d1, kqvm_val_i64(KQVM_TYPE_INT64, result));
    return 1;
}

/* ---- Partial images: what a store keeps of an actor ------------------------------------------
 *
 * A record is named by the hash of its content: one that did not change since the image a store
 * holds keeps its hash, and the store has it already. The VM tracks no change: a capture is
 * whole, and these say what of it a store needs.
 */

/* A copy of the bytes of the array `v` (pal_alloc'd, `*len` of them), taken before anything is
 * allocated on the heap that holds them: NULL when `v` is no array or out of memory. */
static uint8_t* img_copy_array(kqvm_cpu_t* cpu, kqvm_val_t v, uint32_t* len) {
    kqvm_array_view_t view;
    *len = 0;
    if (v.as.u64 == 0 || !kqvm_array_load(cpu, v.as.u64, &view)) {
        return NULL;
    }
    uint8_t* copy = (uint8_t*)pal_alloc(view.size > 0 ? view.size : 1);
    if (copy != NULL) {
        memcpy(copy, kqvm_mem_ptr(cpu->mem, view.elements_off), view.size);
        *len = view.size;
    }
    return copy;
}

/* `len` bytes as an `array<uint8, 0>`, the native's result at `delta`. 0 (a fault) when no array
 * can be made. */
static int img_return_bytes(kqvm_cpu_t* cpu, size_t delta, const uint8_t* bytes, uint32_t len) {
    kqvm_type_id_t byte_array_type;
    kqvm_val_t result;
    if (!kqvm_serialize_byte_array_type(cpu->rtti, &byte_array_type) ||
        !kqvm_array_create(cpu, byte_array_type, len, len, 1, &result)) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    kqvm_array_view_t view;
    kqvm_array_load(cpu, result.as.u64, &view);
    if (len > 0) {
        memcpy(kqvm_mem_ptr(cpu->mem, view.elements_off), bytes, len);
    }
    kqvm_native_write_stack(cpu, delta, result);
    return 1;
}

/* The root's hash of a bundle: its last bytes. NULL for a bundle too short to have one. */
static const uint8_t* img_bundle_root(const uint8_t* buf, uint32_t len) {
    return len >= 4u + IMG_HASH ? buf + len - IMG_HASH : NULL;
}

typedef struct {
    const uint8_t* root;
    kqvm_sbuf_t out;
} img_hashes_t;

static int img_append_hash(void* arg, const uint8_t* hash, uint32_t len) {
    (void)len;
    img_hashes_t* h = (img_hashes_t*)arg;
    if (memcmp(hash, h->root, IMG_HASH) != 0) {
        kqvm_sbuf_bytes(&h->out, hash, IMG_HASH);
    }
    return !h->out.failed;
}

/* `__image_hashes(bundle: array<uint8, 0>) -> array<uint8, 0>`: the hashes of a bundle's records,
 * 16 bytes each, in its order, its root aside -- what a store keeps of the actor. Throws a
 * SerializeException for a bytes that are no bundle. */
static int kqvm_native_serialize_image_hashes(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t bundle_val = kqvm_native_read_stack(cpu, 0, &d0);
    uint32_t len = 0;
    uint8_t* bundle = img_copy_array(cpu, bundle_val, &len);
    img_hashes_t h;
    kqvm_sbuf_init(&h.out);
    h.root = bundle != NULL ? img_bundle_root(bundle, len) : NULL;
    int ok = h.root != NULL && img_bundle_each(bundle, len - IMG_HASH, img_append_hash, &h);
    if (!ok) {
        pal_free(bundle);
        kqvm_sbuf_free(&h.out);
        static const char why[] = "not an image";
        return sz_throw(cpu, why, sizeof why - 1);
    }
    int done = img_return_bytes(cpu, d0, h.out.buf, (uint32_t)h.out.len);
    pal_free(bundle);
    kqvm_sbuf_free(&h.out);
    return done;
}

typedef struct {
    const uint8_t* root;
    img_set_t* known;
    const uint8_t* bundle;
    uint32_t at;               /* where the next record starts in `bundle` */
    kqvm_sbuf_t out;
    uint32_t kept;
} img_without_t;

static int img_keep_new(void* arg, const uint8_t* hash, uint32_t len) {
    img_without_t* w = (img_without_t*)arg;
    uint32_t start = (uint32_t)(hash - w->bundle);
    int added = 0;
    int is_root = memcmp(hash, w->root, IMG_HASH) == 0;
    uint32_t* slot = is_root ? NULL : img_set_slot(w->known, hash, &added);
    if (!is_root && slot == NULL) {
        return 0;
    }
    if (is_root || added) {
        /* a record the store has not -- and the root, always: the hash, the length, the bytes */
        kqvm_sbuf_bytes(&w->out, w->bundle + start, IMG_HASH + 4u + len);
        w->kept++;
    }
    return !w->out.failed;
}

/* `__image_without(bundle: array<uint8, 0>, known: array<uint8, 0>) -> array<uint8, 0>`: the
 * partial image -- the bundle without the records whose hashes `known` holds (16 bytes each:
 * what the store has of the actor), its root always kept, in the bundle's order. Throws a
 * SerializeException for bytes that are no bundle, or a `known` that is no list of hashes. */
static int kqvm_native_serialize_image_without(kqvm_cpu_t* cpu) {
    size_t d0, d1;
    kqvm_val_t bundle_val = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_val_t known_val = kqvm_native_read_stack(cpu, d0, &d1);
    uint32_t len = 0, known_len = 0;
    uint8_t* bundle = img_copy_array(cpu, bundle_val, &len);
    uint8_t* known = img_copy_array(cpu, known_val, &known_len);
    img_set_t set;
    memset(&set, 0, sizeof(set));
    img_without_t w;
    memset(&w, 0, sizeof(w));
    kqvm_sbuf_init(&w.out);
    w.known = &set;
    w.bundle = bundle;
    w.root = bundle != NULL ? img_bundle_root(bundle, len) : NULL;
    const char* why = NULL;
    if (w.root == NULL) {
        why = "not an image";
    } else if (known == NULL || known_len % IMG_HASH != 0) {
        why = "the hashes a store has are 16 bytes each";
    } else {
        for (uint32_t i = 0; i < known_len && why == NULL; i += IMG_HASH) {
            int added = 0;
            if (img_set_slot(&set, known + i, &added) == NULL) why = "out of memory";
        }
        kqvm_sbuf_u32(&w.out, 0);                 /* the record count, known at the end */
        if (why == NULL && !img_bundle_each(bundle, len - IMG_HASH, img_keep_new, &w)) {
            why = "not an image";
        }
        kqvm_sbuf_bytes(&w.out, w.root, IMG_HASH);
        if (why == NULL && w.out.failed) {
            why = "out of memory";
        }
    }
    int done = 0;
    if (why != NULL) {
        done = sz_throw(cpu, why, strlen(why));
    } else {
        memcpy(w.out.buf, &w.kept, 4);
        done = img_return_bytes(cpu, d0 + d1, w.out.buf, (uint32_t)w.out.len);
    }
    img_set_free(&set);
    kqvm_sbuf_free(&w.out);
    pal_free(bundle);
    pal_free(known);
    return done;
}

/* ---- An image of the stack ----------------------------------------------------------------
 *
 * What an image in progress would hold of the frames of the actor that waits: each frame's
 * function and word, then each live value of it with its slot, its shape and its value, the
 * objects it reaches becoming records as a capture's do. A value the image cannot write is
 * counted, with why, instead of refused: what the walk finds is the measure.
 */

typedef struct {
    kqvm_encoder_t* enc;
    kqvm_sbuf_t rec;              /* the stack record's content */
    size_t count_at;             /* where the current frame's value count goes */
    uint32_t frame_values;
    uint32_t frames;
    uint32_t values;
    uint32_t refused;
    char reasons[640];
    kqvm_sbuf_t functions;        /* the frames' functions, oldest first, for the report */
    /* An image in progress writes every slot of a frame, not its live values alone: its numbers
     * are part of where the frame is. The current frame's slots, and each live value's bytes
     * (its shape, then the value) by slot, written when the frame closes. */
    int full;
    const uint8_t* slots;
    uint32_t slot_count;
    kqvm_sbuf_t* live;
    /* by slot, the payload slots of a live composite that begins there: its bytes, not slots of
     * their own, written with it */
    uint8_t* span;
    /* the VM whose frames these are, in the full mode: each frame's base and return slot are read
     * from it, and the last frame's word is that of its call wait */
    kqvm_vm_t* vm;
} img_stack_t;

/* The slot cases of a frame of an image in progress. */
#define IMG_SLOT_EMPTY 0         /* nothing, or a reference no longer live */
#define IMG_SLOT_NUMBER 1        /* its tag u32, then its 8 bytes */
#define IMG_SLOT_VALUE 2         /* a live value: its shape, then the value, as a field's */
#define IMG_SLOT_CONTINUED 3     /* a slot of the composite the slots before it begin */

/* Whether a slot of this tag holds a number, read as its 8 bytes wherever the frame is made
 * again: what it holds designates nothing of the heap. */
static int img_slot_number(uint32_t tag) {
    return tag <= KQVM_TYPE_CHAR || tag == KQVM_TYPE_WCHAR;
}

static void img_stack_refuse(img_stack_t* st, const char* reason) {
    st->refused++;
    if (strstr(st->reasons, reason) == NULL && strlen(st->reasons) + strlen(reason) + 3 < sizeof st->reasons) {
        if (st->reasons[0] != '\0') strcat(st->reasons, "; ");
        strcat(st->reasons, reason);
    }
}

/* Writes the slots of the frame being closed, in the full mode. */
static void img_stack_write_slots(img_stack_t* st) {
    kqvm_sbuf_u32(&st->rec, st->slot_count);
    uint32_t payload = 0;                        /* the slots left of a composite's payload */
    for (uint32_t k = 0; k < st->slot_count; k++) {
        uint32_t tag;
        uint64_t word;
        memcpy(&tag, st->slots + 16u * k, 4);
        memcpy(&word, st->slots + 16u * k + 8u, 8);
        if (payload > 0) {
            payload--;
            kqvm_sbuf_u8(&st->rec, IMG_SLOT_CONTINUED);
            kqvm_sbuf_free(&st->live[k]);
            continue;
        }
        if (st->live[k].len > 0 && st->span != NULL) {
            payload = st->span[k];
        }
        if (st->live[k].len > 0) {
            kqvm_sbuf_u8(&st->rec, IMG_SLOT_VALUE);
            kqvm_sbuf_u32(&st->rec, tag);         /* the slot's own tag: its value's is the shape's */
            kqvm_sbuf_bytes(&st->rec, st->live[k].buf, st->live[k].len);
        } else if (tag == KQVM_SLOT_CONTINUED) {
            kqvm_sbuf_u8(&st->rec, IMG_SLOT_CONTINUED);
        } else if (tag != KQVM_SLOT_EMPTY && img_slot_number(tag)) {
            kqvm_sbuf_u8(&st->rec, IMG_SLOT_NUMBER);
            kqvm_sbuf_u32(&st->rec, tag);
            kqvm_sbuf_u64(&st->rec, word);
        } else {
            if (tag == KQVM_TYPE_INTERIOR) {
                char reason[96];
                snprintf(reason, sizeof reason, "an address inside an object (slot %u)", (unsigned)k);
                img_stack_refuse(st, reason);
            } else if (tag == KQVM_TYPE_FUTURE) {
                char reason[96];
                snprintf(reason, sizeof reason, "a future (slot %u)", (unsigned)k);
                img_stack_refuse(st, reason);
            }
            kqvm_sbuf_u8(&st->rec, IMG_SLOT_EMPTY);
        }
        kqvm_sbuf_free(&st->live[k]);
    }
    pal_free(st->live);
    st->live = NULL;
    pal_free(st->span);
    st->span = NULL;
    st->slots = NULL;
    st->slot_count = 0;
}

static void img_stack_close_frame(img_stack_t* st) {
    if (st->full) {
        if (st->live != NULL) {
            img_stack_write_slots(st);
        }
        return;
    }
    if (st->frames > 0 && !st->rec.failed) {
        memcpy(st->rec.buf + st->count_at, &st->frame_values, 4);
    }
}

static void img_stack_frame(void* ctx, const char* function, uint32_t word, const void* slots, uint32_t slot_count) {
    img_stack_t* st = (img_stack_t*)ctx;
    img_stack_close_frame(st);
    st->frames++;
    st->frame_values = 0;
    kqvm_sbuf_u32(&st->rec, 0);                   /* its package: "" until the image knows it */
    uint32_t len = (uint32_t)strlen(function);
    kqvm_sbuf_u32(&st->rec, len);
    kqvm_sbuf_bytes(&st->rec, function, len);
    if (st->full && st->vm != NULL) {
        /* where the frame is in the stack, and the slot its call returns into; the last frame is
         * at its call wait, which its resume runs again */
        kqvm_vm_t* vm = st->vm;
        uint32_t index = st->frames - 1u;        /* the frames below the message's root, oldest first */
        int last = (size_t)index + 1u >= vm->depth;
        if (last && vm->wait_pc != NULL && vm->fn != NULL && vm->wait_pc >= vm->fn->code &&
            vm->wait_pc < vm->fn->code + vm->fn->count) {
            word = (uint32_t)(vm->wait_pc - vm->fn->code);
        }
        kqvm_sbuf_u32(&st->rec, word);
        kqvm_sbuf_u32(&st->rec, (uint32_t)((const kqvm_slot_t*)slots - vm->stack));
        kqvm_sbuf_u32(&st->rec, last ? 0u : (uint32_t)vm->calls[index + 1u].ret_slot);
    } else {
        kqvm_sbuf_u32(&st->rec, word);
    }
    if (st->full) {
        st->slots = (const uint8_t*)slots;
        st->slot_count = slot_count;
        st->live = (kqvm_sbuf_t*)pal_alloc(sizeof(kqvm_sbuf_t) * (slot_count > 0 ? slot_count : 1));
        if (st->live == NULL) {
            st->rec.failed = 1;
            st->slot_count = 0;
        } else {
            for (uint32_t k = 0; k < slot_count; k++) {
                kqvm_sbuf_init(&st->live[k]);
            }
            st->span = (uint8_t*)pal_alloc(slot_count > 0 ? slot_count : 1);
            if (st->span != NULL) {
                memset(st->span, 0, slot_count > 0 ? slot_count : 1);
            }
        }
    } else {
        st->count_at = st->rec.len;
        kqvm_sbuf_u32(&st->rec, 0);
    }
    char demangled[160];
    kqvm_rtti_demangle_name(function, demangled, sizeof demangled);
    if (st->functions.len > 0) {
        kqvm_sbuf_bytes(&st->functions, " < ", 3);
    }
    kqvm_sbuf_bytes(&st->functions, demangled, strlen(demangled));
}

/* One value of a frame, for img_walk: its shape, then the value. */
typedef struct {
    uint64_t addr;
    kqvm_type_id_t type_id;
    int full;
    int instance;            /* the actor's own instance (`self`), its state: not a reference to it */
} img_stack_slot_t;

static void img_stack_write(kqvm_encoder_t* enc, void* arg) {
    const img_stack_slot_t* one = (const img_stack_slot_t*)arg;
    const kqvm_type_desc_t* od = one->type_id >= KQVM_USER_TYPE_ID_START ? kqvm_rtti_get_true(enc->cpu->rtti, one->type_id) : NULL;
    int actor_class = od != NULL && od->kind == KQVM_TDK_CLASS && od->is_actor;
    if (one->full && (one->type_id == KQVM_TYPE_ACTOR_REF || (actor_class && !one->instance))) {
        /* an actor reference the frame holds untyped: the shape of its actor's class, then the
         * reference, as a field of that class writes them */
        uint64_t id = 0;
        memcpy(&id, kqvm_mem_ptr(enc->cpu->mem, one->addr), 8);
        kqvm_actor_registry_t* reg = enc->cpu->actor_registry;
        kqvm_actor_t* other = reg != NULL && id != KQVM_ACTOR_NIL ? kqvm_actor_lookup(reg, id) : NULL;
        char url[512], contract[512];
        uint64_t link = 0, epoch = 0;
        if (other == NULL && reg != NULL && (id & KQVM_ACTOR_REMOTE_BIT) != 0 &&
            kqvm_actor_proxy_route(reg, id, &link, url, contract, sizeof contract, &epoch)) {
            /* an actor of another node, by its proxy: the shape of the contract it is held by */
            uint32_t len = (uint32_t)strlen(contract);
            kqvm_sbuf_u8(&enc->out, SH_ACTOR);
            kqvm_sbuf_u32(&enc->out, len);
            kqvm_sbuf_bytes(&enc->out, contract, len);
            img_actor_value(enc, id);
            return;
        }
        if (other == NULL) {
            kqvm_sbuf_u8(&enc->out, SH_ACTOR);
            kqvm_sbuf_u32(&enc->out, 0);
            kqvm_sbuf_u8(&enc->out, IMG_V_NIL);
            return;
        }
        /* the shape of a reference to an actor of that class, even the actor captured's own
         * class: its state is the record the root names, a reference to it is the actor */
        kqvm_type_id_t self_type = enc->img->self_type;
        enc->img->self_type = 0;
        enc_shape(enc, &enc->out, other->class_type_id, 0);
        enc->img->self_type = self_type;
        if (!enc->failed) {
            img_actor_value(enc, id);
        }
        return;
    }
    enc_shape(enc, &enc->out, one->type_id, 0);
    if (!enc->failed) {
        enc_value(enc, one->addr, one->type_id, 0);
    }
}

static void img_stack_value(void* ctx, uint32_t slot, kqvm_type_id_t type_id, uint64_t addr) {
    img_stack_t* st = (img_stack_t*)ctx;
    kqvm_encoder_t* enc = st->enc;
    kqvm_sbuf_t saved = enc->out;
    kqvm_sbuf_init(&enc->out);
    enc->failed = 0;
    enc->why[0] = '\0';
    enc->where_type = 0;
    enc->where_field = 0;
    int instance = 0;
    if (type_id == KQVM_TYPE_ADDRESS || type_id == KQVM_TYPE_OBJREF) {
        /* a reference the frame does not type: the object's own class */
        uint64_t word = 0;
        kqvm_type_id_t held = 0;
        memcpy(&word, kqvm_mem_ptr(enc->cpu->mem, addr), 8);
        const kqvm_type_desc_t* hd = NULL;
        if (word != 0 && kqvm_heap_object_type_at(enc->cpu->mem, word, &held)) {
            hd = kqvm_rtti_get_true(enc->cpu->rtti, held);
        }
        if (hd != NULL && hd->kind == KQVM_TDK_CLASS) {
            if (hd->is_actor) {
                enc->img->self_type = held;   /* `self`: the actor whose image this is */
                instance = 1;
            }
            type_id = held;
        } else if (hd != NULL && kqvm_map_types(enc->cpu) && held == enc->cpu->map_type_header) {
            type_id = kqvm_rtti_pointer_to(enc->cpu->rtti, enc->cpu->map_type_header);   /* a map */
        }
    }
    uint32_t first = enc->img->node_count;
    img_stack_slot_t one = { addr, type_id, st->full, instance };
    img_walk(enc, img_stack_write, &one);
    if (enc->failed) {
        img_rollback(enc->img, first);
        char reason[200];
        uint64_t word = 0;
        memcpy(&word, kqvm_mem_ptr(enc->cpu->mem, addr), 8);
        kqvm_type_id_t held = 0;
        int object = (type_id == KQVM_TYPE_ADDRESS || type_id == KQVM_TYPE_OBJREF || type_id >= KQVM_USER_TYPE_ID_START) &&
                     kqvm_heap_object_type_at(enc->cpu->mem, word, &held);
        char* held_name = object ? kqvm_serialize_canon_name(enc->cpu, held) : NULL;
        snprintf(reason, sizeof reason, "%s (slot %u, type %u%s%s)", enc->why, (unsigned)slot, (unsigned)type_id,
                 held_name != NULL ? ", an object of " : "", held_name != NULL ? held_name : "");
        pal_free(held_name);
        img_stack_refuse(st, reason);
        enc->failed = 0;                         /* the walk goes on with the next value */
    } else if (st->full) {
        st->values++;
        if (slot < st->slot_count && st->live != NULL) {
            kqvm_sbuf_bytes(&st->live[slot], enc->out.buf, enc->out.len);
            if (st->span != NULL && type_id >= KQVM_USER_TYPE_ID_START &&
                kqvm_rtti_is_value_composite(enc->cpu->rtti, type_id)) {
                uint32_t width = kqvm_rtti_type_size(enc->cpu->rtti, type_id);
                uint32_t n = (width + 15u) / 16u;
                st->span[slot] = (uint8_t)(n < 255u ? n : 255u);
            }
        }
    } else {
        st->values++;
        st->frame_values++;
        kqvm_sbuf_u32(&st->rec, slot);
        kqvm_sbuf_bytes(&st->rec, enc->out.buf, enc->out.len);
    }
    kqvm_sbuf_free(&enc->out);
    enc->out = saved;
}

/* `__image_stack_report() -> string`: what an image of the caller's stack holds -- its frames
 * (oldest first), the live values written, the bytes of the stack record and of the records it
 * reaches, and the values it could not write, with why. */
static int kqvm_native_serialize_image_stack_report(kqvm_cpu_t* cpu) {
    char text[1400];
    if (kqvm_vm_stack_each_hook == NULL) {
        snprintf(text, sizeof text, "no frame");
    } else {
        kqvm_encoder_t* enc = (kqvm_encoder_t*)pal_alloc(sizeof(kqvm_encoder_t));
        struct kqvm_image* img = (struct kqvm_image*)pal_alloc(sizeof(struct kqvm_image));
        img_stack_t* st = (img_stack_t*)pal_alloc(sizeof(img_stack_t));
        if (enc == NULL || img == NULL || st == NULL) {
            pal_free(enc);
            pal_free(img);
            pal_free(st);
            cpu->fault_opcode = KQVM_OP_CALLN;
            cpu->status = KQVM_STATUS_FAULTED;
            return 0;
        }
        memset(enc, 0, sizeof(*enc));
        memset(img, 0, sizeof(*img));
        memset(st, 0, sizeof(*st));
        enc->cpu = cpu;
        enc->caller = cpu;   /* its message's deadline, tested as it walks */
        enc->img = img;
        img->cur = IMG_NONE;
        img->frozen = kqvm_frozen_process_region();
        kqvm_sbuf_init(&enc->out);
        kqvm_sbuf_init(&img->bundle);
        kqvm_sbuf_init(&st->rec);
        kqvm_sbuf_init(&st->functions);
        st->enc = enc;
        kqvm_sbuf_u32(&st->rec, 0);               /* the frame count, known at the end */
        kqvm_vm_stack_each_hook(cpu, img_stack_frame, img_stack_value, st);
        img_stack_close_frame(st);
        if (!st->rec.failed) {
            memcpy(st->rec.buf, &st->frames, 4);
        }
        uint8_t hash[IMG_HASH];
        img_seal(enc, 9, 0, 0, st->rec.buf, st->rec.len, hash);
        kqvm_sbuf_u8(&st->functions, 0);
        snprintf(text, sizeof text, "frames %u: %s; values %u written, %u refused%s%s; stack record %zu B, records %u, %zu B",
                 (unsigned)st->frames, st->functions.buf != NULL ? (const char*)st->functions.buf : "",
                 (unsigned)st->values, (unsigned)st->refused, st->refused > 0 ? ": " : "", st->reasons,
                 st->rec.len + 6, (unsigned)img->record_count, img->bundle.len);
        kqvm_sbuf_free(&st->rec);
        kqvm_sbuf_free(&st->functions);
        kqvm_sbuf_free(&enc->out);
        img_free(img);
        pal_free(img);
        pal_free(enc);
        pal_free(st);
    }
    uint64_t str = kqvm_cpu_alloc_string_result(cpu, text, strlen(text));
    kqvm_native_write_stack(cpu, 0, kqvm_val_address(KQVM_TYPE_STRING, str));
    return 1;
}

/* `serialize_encode<T>(value: T) -> array<uint8, 0>`; throws a SerializeException saying
 * what cannot be written, and where. */
static int kqvm_native_serialize_encode(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t value = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_encoder_t* enc = (kqvm_encoder_t*)pal_alloc(sizeof(kqvm_encoder_t));
    if (enc == NULL) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    memset(enc, 0, sizeof(*enc));
    enc->cpu = cpu;
    enc->caller = cpu;   /* its message's deadline, tested as it walks */
    kqvm_sbuf_init(&enc->out);

    /* The root, stored in a cell of its own, read back as any field is: its static type, a
     * class refined to its real one. */
    kqvm_type_id_t root = kqvm_sz_refine(cpu, value.tag, value.as.u64);
    const kqvm_type_desc_t* rd = root >= KQVM_USER_TYPE_ID_START ? kqvm_rtti_get_true(cpu->rtti, root) : NULL;
    if (value.as.u64 != 0 && (root == KQVM_TYPE_ADDRESS || (rd != NULL && rd->kind == KQVM_TDK_CLASS))) {
        kqvm_type_id_t real;
        uint64_t start = kqvm_sz_object_start(cpu, value.as.u64);
        if (kqvm_heap_object_type_at(cpu->mem, start, &real) && real >= KQVM_USER_TYPE_ID_START) {
            root = real;
            value.as.u64 = start;
            rd = kqvm_rtti_get_true(cpu->rtti, root);
        }
    }
    /* Nothing allocates while the graph is walked: an allocation could collect, and move,
     * the objects already numbered. */
    kqvm_sbuf_t root_shape;
    kqvm_sbuf_init(&root_shape);
    enc_shape(enc, &root_shape, root, 0);
    if (!enc->failed) {
        uint8_t code = kqvm_serialize_prim_code(root);
        if (code != 0) {
            enc_prim_val(enc, value, code);
        } else if (rd != NULL && (rd->kind == KQVM_TDK_STRUCT || rd->kind == KQVM_TDK_TUPLE || rd->kind == KQVM_TDK_VARIANT)) {
            enc_value(enc, value.as.u64, root, 0);     /* a composite arrives boxed */
        } else if (rd != NULL && rd->kind == KQVM_TDK_ENUM) {
            enc_enum(enc, rd, (int32_t)value.as.i64);
        } else {
            enc_ref(enc, value.as.u64, root, 0);
        }
    }

    kqvm_sbuf_t head;
    kqvm_sbuf_init(&head);
    if (!enc->failed) {
        char* root_name = kqvm_serialize_canon_name(cpu, root);
        uint32_t len = root_name != NULL ? (uint32_t)strlen(root_name) : 0;
        kqvm_sbuf_u32(&head, kqvm_names_serialize_magic());
        kqvm_sbuf_u32(&head, KQVM_SERIALIZE_FORMAT_VERSION);
        kqvm_sbuf_u32(&head, len);
        kqvm_sbuf_bytes(&head, root_name != NULL ? root_name : "", len);
        pal_free(root_name);
        enc_type_table(enc, &head);
        kqvm_sbuf_bytes(&head, root_shape.buf, root_shape.len);
    }
    if (!enc->failed && (enc->out.failed || head.failed || root_shape.failed)) {
        enc_fail(enc, "out of memory");
    }
    kqvm_sbuf_free(&root_shape);
    pal_free(enc->objects);
    pal_free(enc->types);
    if (enc->failed) {
        char why[sizeof(enc->why)];
        memcpy(why, enc->why, sizeof(why));
        kqvm_sbuf_free(&enc->out);
        kqvm_sbuf_free(&head);
        pal_free(enc);
        return sz_throw(cpu, why, strlen(why));
    }
    kqvm_type_id_t byte_array_type;
    kqvm_val_t result;
    uint32_t total = (uint32_t)(head.len + enc->out.len);
    if (!kqvm_serialize_byte_array_type(cpu->rtti, &byte_array_type) ||
        !kqvm_array_create(cpu, byte_array_type, total, total, 1, &result)) {
        kqvm_sbuf_free(&enc->out);
        kqvm_sbuf_free(&head);
        pal_free(enc);
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    kqvm_array_view_t view;
    kqvm_array_load(cpu, result.as.u64, &view);
    uint8_t* dst = kqvm_mem_ptr(cpu->mem, view.elements_off);
    memcpy(dst, head.buf, head.len);
    if (enc->out.len > 0) {
        memcpy(dst + head.len, enc->out.buf, enc->out.len);
    }
    kqvm_sbuf_free(&enc->out);
    kqvm_sbuf_free(&head);
    pal_free(enc);
    kqvm_native_write_stack(cpu, d0, result);
    return 1;
}
/* ---- Decoder -------------------------------------------------------------- */

/* A shape read from the stream (section 3); `elem` is the element's shape (an array). */
typedef struct {
    uint8_t code;
    uint32_t index;   /* SH_TYPE: the type table's index */
    char* name;       /* SH_ACTOR, SH_FUNCTION: the complement (the class's name, the signature) */
    uint32_t fixed;   /* SH_ARRAY */
    uint32_t elem;    /* SH_ARRAY */
} kqvm_sz_shape_t;

/* A type of the stream's table, and what it is here once matched. */
typedef struct {
    uint8_t kind;
    char* name;
    uint32_t count;            /* fields, elements, members or arms */
    char** names;              /* fields' or members' names */
    uint32_t* shapes;          /* fields', elements' or arms' shapes */
    /* matched with this program's type `local` (a class or a struct: once, by name) */
    int matched;
    kqvm_type_id_t local;
    int64_t* offsets;          /* per field: its offset here, -1 when dropped */
    kqvm_type_id_t* local_types;
    int needs_init;            /* a field here the stream does not give: run the initialisers */
    kqvm_type_id_t tuple;      /* a tuple: this program's type of that name, once looked for */
} kqvm_sz_stype_t;

typedef struct {
    kqvm_cpu_t* cpu;
    kqvm_sreader_t r;
    uint8_t* copy;             /* the stream, out of the VM's heap */
    kqvm_sz_shape_t* shapes;
    uint32_t shape_count;
    uint32_t shape_cap;
    kqvm_sz_stype_t* types;
    uint32_t type_count;
    uint64_t* objects;         /* by number: the object made, 0 for one only a dropped field held */
    uint32_t object_count;
    uint32_t object_cap;
    const char* where_type;    /* the stream's names, for the message */
    const char* where_field;
    /* the member of this program a shape is compared with (`fsig`): its type and rank, 0 when none */
    kqvm_type_id_t sig_owner;
    uint32_t sig_member;
    char why[384];
    int failed;
    int nested_failed;         /* an initialiser threw or faulted: its status stands */
    struct img_dec* img;       /* an image's records, NULL for a stream */
    /* why it refused, as serialize.UnreadableReason numbers it (0: none of them), and where */
    uint8_t reason;
    char reason_type[128];
    char reason_field[64];
    /* the values of a link's frame, not an image: an actor reference is an identity and an epoch,
     * made a reference of this node -- its actor, or a proxy that goes by `link` (3.4 r. 12) */
    int frame;
    uint64_t link;
    /* an actor's image: the name its root gives the actor captured, and the actor made from it --
     * a reference to the one is a reference to the other (a frame's `self()`, a field) */
    char own_name[64];
    uint64_t own_actor;
    /* as the encoder's: the actor whose message runs the walk, NULL when none, and its count */
    kqvm_cpu_t* caller;
    uint32_t steps;
} kqvm_decoder_t;

/* serialize.UnreadableReason */
#define SZ_REASON_TRUNCATED 1
#define SZ_REASON_CORRUPT 2
#define SZ_REASON_FORMAT_VERSION 3
#define SZ_REASON_OTHER_TYPE 4
#define SZ_REASON_UNKNOWN_TYPE 5
#define SZ_REASON_FIELD_CHANGED 6
#define SZ_REASON_UNKNOWN_MEMBER 7

/* The reason of a refusal, from what the decoder says: a value the bytes do not hold whole
 * (truncated), one a later format writes, another type than the one asked, a type, a field's
 * type or a member this program does not have; any other fault of the bytes is a corrupt
 * value; an allocation, an initialiser or a depth is no fault of the bytes (0). */
static uint8_t dec_reason_of(const char* what) {
    static const struct { const char* text; uint8_t reason; } reasons[] = {
        { "a truncated", SZ_REASON_TRUNCATED },
        { "format version", SZ_REASON_FORMAT_VERSION },
        { "image version", SZ_REASON_FORMAT_VERSION },
        { "this version does not know", SZ_REASON_FORMAT_VERSION },
        { "the stream holds", SZ_REASON_OTHER_TYPE },
        { "not the field's here", SZ_REASON_OTHER_TYPE },
        { "of another class", SZ_REASON_OTHER_TYPE },
        { "of another type here", SZ_REASON_OTHER_TYPE },
        { "has no map", SZ_REASON_OTHER_TYPE },
        { "not restored as an object", SZ_REASON_OTHER_TYPE },
        { "whose state is no object", SZ_REASON_OTHER_TYPE },
        { "this class is not known here", SZ_REASON_UNKNOWN_TYPE },
        { "of a type not known here", SZ_REASON_UNKNOWN_TYPE },
        { "is not known here", SZ_REASON_UNKNOWN_TYPE },          /* a variant's arm */
        { "its type is not the same here", SZ_REASON_FIELD_CHANGED },
        { "this member is not known here", SZ_REASON_UNKNOWN_MEMBER },
        { "out of memory", 0 },
        { "initialiser failed", 0 },
        { "nested deeper", 0 },
        { "cannot be frozen", 0 },
        { "an image in progress", 0 },
        { "an image of the package", 0 },
        { "later than this one", 0 },
        { "two versions of its module are loaded", 0 },
    };
    if (what == NULL) {
        return SZ_REASON_CORRUPT;
    }
    /* the member's message first: "is not known here" ends both */
    if (strstr(what, "this member is not known here") != NULL) {
        return SZ_REASON_UNKNOWN_MEMBER;
    }
    for (size_t i = 0; i < sizeof reasons / sizeof reasons[0]; i++) {
        if (strstr(what, reasons[i].text) != NULL) {
            return reasons[i].reason;
        }
    }
    return SZ_REASON_CORRUPT;
}

/* Records why and where the decoder refused (the type and field being read). */
static void dec_note_reason(kqvm_decoder_t* dec, uint8_t reason, const char* type, const char* field) {
    dec->reason = reason;
    snprintf(dec->reason_type, sizeof dec->reason_type, "%s", type != NULL ? type : "");
    snprintf(dec->reason_field, sizeof dec->reason_field, "%s", field != NULL ? field : "");
}

/* Hands the decoder's refusal to its CPU, for serialize_last_refusal. */
static void dec_publish_reason(kqvm_cpu_t* cpu, const kqvm_decoder_t* dec, int failed) {
    cpu->serialize_refusal = failed ? dec->reason : 0;
    snprintf(cpu->serialize_refusal_type, sizeof cpu->serialize_refusal_type, "%s", failed ? dec->reason_type : "");
    snprintf(cpu->serialize_refusal_field, sizeof cpu->serialize_refusal_field, "%s", failed ? dec->reason_field : "");
}

/* An image's reading: what the stream's reader does differently (below). */
static uint32_t imgd_type_named(kqvm_decoder_t* dec, const char* name);
static int imgd_ref(kqvm_decoder_t* dec, uint8_t tag, kqvm_type_id_t local, uint64_t addr, int depth);
static void imgd_reach_note(kqvm_decoder_t* dec, const uint8_t* hash);
static void imgd_long_string(kqvm_decoder_t* dec, uint64_t addr);

static void dec_fail(kqvm_decoder_t* dec, const char* what) {
    if (dec->failed) {
        return;
    }
    dec->failed = 1;
    dec_note_reason(dec, dec_reason_of(what), dec->where_type, dec->where_field);
    if (dec->where_type != NULL && dec->where_field != NULL) {
        snprintf(dec->why, sizeof(dec->why), "%s.%s: %s", dec->where_type, dec->where_field, what);
    } else if (dec->where_type != NULL) {
        snprintf(dec->why, sizeof(dec->why), "%s: %s", dec->where_type, what);
    } else {
        snprintf(dec->why, sizeof(dec->why), "%s", what);
    }
}

static int dec_ok(kqvm_decoder_t* dec) {
    if (dec->r.failed && !dec->failed) {
        dec_fail(dec, dec->img != NULL ? "a truncated or corrupt image" : "a truncated or corrupt stream");
    }
    return !dec->failed;
}

/* A `str` of the stream, as a fresh NUL-terminated copy. */
static char* dec_str(kqvm_decoder_t* dec) {
    uint32_t len = kqvm_sread_u32(&dec->r);
    const uint8_t* bytes = kqvm_sread_bytes(&dec->r, len);
    if (bytes == NULL) {
        return NULL;
    }
    char* s = (char*)pal_alloc((size_t)len + 1);
    if (s == NULL) {
        dec_fail(dec, "out of memory");
        return NULL;
    }
    memcpy(s, bytes, len);
    s[len] = '\0';
    return s;
}

/* A count of the stream, each item at least `min_wire` bytes: more than the bytes left is
 * a corrupt stream, refused before anything is allocated for it. */
static uint32_t dec_count(kqvm_decoder_t* dec, size_t min_wire) {
    uint32_t n = kqvm_sread_u32(&dec->r);
    if (!dec->r.failed && min_wire > 0 && (size_t)n > (dec->r.len - dec->r.pos) / min_wire) {
        dec->r.failed = 1;
    }
    return dec->r.failed ? 0 : n;
}

static uint32_t dec_shape(kqvm_decoder_t* dec, int depth) {
    if (depth > KQVM_SERIALIZE_MAX_DEPTH) {
        dec_fail(dec, "a type nested deeper than 64 levels");
        return 0;
    }
    if (dec->shape_count >= KQVM_SERIALIZE_MAX_SHAPES) {
        dec_fail(dec, "a corrupt type table");
        return 0;
    }
    if (dec->shape_count == dec->shape_cap) {
        uint32_t cap = dec->shape_cap > 0 ? dec->shape_cap * 2u : 64u;
        kqvm_sz_shape_t* grown = (kqvm_sz_shape_t*)pal_alloc(sizeof(kqvm_sz_shape_t) * cap);
        if (grown == NULL) {
            dec_fail(dec, "out of memory");
            return 0;
        }
        if (dec->shapes != NULL) {
            memcpy(grown, dec->shapes, sizeof(kqvm_sz_shape_t) * dec->shape_count);
            pal_free(dec->shapes);
        }
        dec->shapes = grown;
        dec->shape_cap = cap;
    }
    uint32_t at = dec->shape_count++;
    kqvm_sz_shape_t sh;
    memset(&sh, 0, sizeof(sh));
    sh.code = kqvm_sread_u8(&dec->r);
    if (sh.code == SH_ARRAY) {
        dec->shapes[at] = sh;
        uint32_t elem = dec_shape(dec, depth + 1);
        sh.elem = elem;
        sh.fixed = kqvm_sread_u32(&dec->r);
    } else if (sh.code == SH_TYPE && dec->img != NULL) {
        char* name = dec_str(dec);                /* an image names the type */
        if (name != NULL) {
            sh.index = imgd_type_named(dec, name);
            pal_free(name);
        }
    } else if (sh.code == SH_TYPE) {
        sh.index = kqvm_sread_u32(&dec->r);
    } else if ((sh.code == SH_ACTOR || sh.code == SH_FUNCTION) && dec->img != NULL) {
        sh.name = dec_str(dec);
    } else if (sh.code != SH_STRING && sh.code != SH_MAP && kqvm_serialize_code_prim(sh.code) == 0 && !dec->r.failed) {
        dec_fail(dec, "a shape this version does not know");
    }
    dec->shapes[at] = sh;
    return at;
}

static void dec_table(kqvm_decoder_t* dec) {
    uint32_t count = dec_count(dec, 9);
    if (dec->r.failed) {
        dec_fail(dec, "a corrupt type table");
        return;
    }
    if (count > KQVM_SERIALIZE_MAX_TYPES) {
        dec_fail(dec, "a corrupt type table");
        return;
    }
    dec->types = (kqvm_sz_stype_t*)pal_alloc(sizeof(kqvm_sz_stype_t) * (count > 0 ? count : 1));
    if (dec->types == NULL) {
        dec_fail(dec, "out of memory");
        return;
    }
    memset(dec->types, 0, sizeof(kqvm_sz_stype_t) * (count > 0 ? count : 1));
    for (uint32_t t = 0; t < count && dec_ok(dec); t++) {
        kqvm_sz_stype_t* st = &dec->types[t];
        dec->type_count = t + 1;
        st->kind = kqvm_sread_u8(&dec->r);
        st->name = dec_str(dec);
        if (dec->r.failed || st->name == NULL) {
            dec_fail(dec, "a truncated type table");
            return;
        }
        if (st->kind < SZ_CLASS || st->kind > SZ_VARIANT) {
            dec_fail(dec, "a type kind this version does not know");
            return;
        }
        st->count = dec_count(dec, 1);
        uint32_t n = st->count > 0 ? st->count : 1;
        int named = st->kind == SZ_CLASS || st->kind == SZ_STRUCT || st->kind == SZ_ENUM;
        int shaped = st->kind != SZ_ENUM;
        if (named) {
            st->names = (char**)pal_alloc(sizeof(char*) * n);
            if (st->names != NULL) memset(st->names, 0, sizeof(char*) * n);
        }
        if (shaped) {
            st->shapes = (uint32_t*)pal_alloc(sizeof(uint32_t) * n);
        }
        if ((named && st->names == NULL) || (shaped && st->shapes == NULL)) {
            dec_fail(dec, "out of memory");
            return;
        }
        for (uint32_t i = 0; i < st->count && !dec->failed && !dec->r.failed; i++) {
            if (named) {
                st->names[i] = dec_str(dec);
            }
            if (shaped) {
                st->shapes[i] = dec_shape(dec, 0);
            }
        }
        if (dec->r.failed) {
            dec_fail(dec, "a truncated type table");
            return;
        }
    }
    /* every type index a shape gives is in the table */
    for (uint32_t i = 0; i < dec->shape_count && dec_ok(dec); i++) {
        if (dec->shapes[i].code == SH_TYPE && dec->shapes[i].index >= dec->type_count) {
            dec_fail(dec, "a corrupt type table");
        }
    }
}

static void dec_free(kqvm_decoder_t* dec) {
    for (uint32_t t = 0; t < dec->type_count; t++) {
        kqvm_sz_stype_t* st = &dec->types[t];
        pal_free(st->name);
        if (st->names != NULL) {
            for (uint32_t i = 0; i < st->count; i++) pal_free(st->names[i]);
            pal_free(st->names);
        }
        pal_free(st->shapes);
        pal_free(st->offsets);
        pal_free(st->local_types);
    }
    pal_free(dec->types);
    for (uint32_t i = 0; i < dec->shape_count; i++) {
        pal_free(dec->shapes[i].name);
    }
    pal_free(dec->shapes);
    pal_free(dec->objects);
    pal_free(dec->copy);
}

/* This program's type named `name`, 0 when it has none. A library's own type whose name another
 * load's own type has too -- two versions of one module loaded together -- is not chosen between:
 * the stream names a type by its name only, and is refused. */
static kqvm_type_id_t dec_local_named(kqvm_decoder_t* dec, const char* name) {
    if (name == NULL || name[0] == '\0') {
        return 0;
    }
    const kqvm_rtti_table_t* table = dec->cpu->rtti;
    kqvm_type_id_t id = kqvm_rtti_find_type_by_name(table, name);
    const kqvm_type_desc_t* found = id != 0 ? kqvm_rtti_get(table, id) : NULL;
    if (found == NULL || found->owner_load == 0) {
        return id;
    }
    size_t committed = KQVM_RTTI_COMMITTED(table);
    for (size_t idx = (size_t)(id - KQVM_USER_TYPE_ID_START) + 1; idx < committed; idx++) {
        const kqvm_type_desc_t* d = &table->entries[idx];
        if (d->kind == KQVM_TDK_NONE || d->retired || d->owner_load == found->owner_load) {
            continue;
        }
        const char* other = kqvm_rtti_string(table, d->name_idx);
        if (other != NULL && strcmp(other, name) == 0) {
            char why[320];
            snprintf(why, sizeof why, "two types named %s here: two versions of its module are loaded", name);
            dec_fail(dec, why);
            return 0;
        }
    }
    return id;
}

/* Whether `local`'s canonical name is `name`. */
static int dec_same_name(kqvm_decoder_t* dec, kqvm_type_id_t local, const char* name) {
    char* own = kqvm_serialize_canon_name(dec->cpu, local);
    int same = own != NULL && name != NULL && strcmp(own, name) == 0;
    pal_free(own);
    return same;
}

/* Whether the stream's shape `s` is the type `local` here (section 6). */
/* The stream's shape `s` as a type is written: a primitive's keyword, `string`, `map`,
 * `array<...>`, a named type's name -- what a refusal names. */
static void dec_shape_text(kqvm_decoder_t* dec, uint32_t s, char* out, size_t cap, int depth) {
    static const char* const prims[] = {
        [KQVM_TYPE_BOOL] = "bool", [KQVM_TYPE_INT8] = "int8", [KQVM_TYPE_INT16] = "int16",
        [KQVM_TYPE_INT32] = "int32", [KQVM_TYPE_INT64] = "int64", [KQVM_TYPE_UINT8] = "uint8",
        [KQVM_TYPE_UINT16] = "uint16", [KQVM_TYPE_UINT32] = "uint32", [KQVM_TYPE_UINT64] = "uint64",
        [KQVM_TYPE_FLOAT32] = "float32", [KQVM_TYPE_FLOAT64] = "float64", [KQVM_TYPE_CHAR] = "char",
    };
    if (s >= dec->shape_count || depth > 8) {
        snprintf(out, cap, "?");
        return;
    }
    const kqvm_sz_shape_t* sh = &dec->shapes[s];
    kqvm_type_id_t prim = kqvm_serialize_code_prim(sh->code);
    if (prim != 0 && prim < sizeof prims / sizeof prims[0] && prims[prim] != NULL) {
        snprintf(out, cap, "%s", prims[prim]);
    } else if (sh->code == SH_STRING) {
        snprintf(out, cap, "string");
    } else if (sh->code == SH_MAP) {
        snprintf(out, cap, "map");
    } else if (sh->code == SH_ARRAY) {
        char inner[96];
        dec_shape_text(dec, sh->elem, inner, sizeof inner, depth + 1);
        snprintf(out, cap, "array<%s>", inner);
    } else if (sh->code == SH_TYPE && sh->index < dec->type_count && dec->types[sh->index].name != NULL) {
        snprintf(out, cap, "%s", dec->types[sh->index].name);
    } else {
        snprintf(out, cap, "?");
    }
}

static int dec_shape_is(kqvm_decoder_t* dec, uint32_t s, kqvm_type_id_t local, int depth);

/* dec_shape_is for the member `member` of `owner` here, whose type is `local`: a function value's
 * signature is that member's. */
static int dec_member_is(kqvm_decoder_t* dec, uint32_t s, kqvm_type_id_t local, kqvm_type_id_t owner, uint32_t member,
                         int depth) {
    kqvm_type_id_t was_owner = dec->sig_owner;
    uint32_t was_member = dec->sig_member;
    dec->sig_owner = owner;
    dec->sig_member = member;
    int same = dec_shape_is(dec, s, local, depth);
    dec->sig_owner = was_owner;
    dec->sig_member = was_member;
    return same;
}

static int dec_shape_is(kqvm_decoder_t* dec, uint32_t s, kqvm_type_id_t local, int depth) {
    if (depth > KQVM_SERIALIZE_MAX_DEPTH || s >= dec->shape_count) {
        return 0;
    }
    const kqvm_sz_shape_t* sh = &dec->shapes[s];
    kqvm_type_id_t prim = kqvm_serialize_code_prim(sh->code);
    if (prim != 0) {
        return local == prim;
    }
    if (sh->code == SH_STRING) {
        return local == KQVM_TYPE_STRING;
    }
    if (sh->code == SH_MAP) {
        return kqvm_sz_is_map(dec->cpu, local);
    }
    const kqvm_type_desc_t* d = local >= KQVM_USER_TYPE_ID_START ? kqvm_rtti_get_true(dec->cpu->rtti, local) : NULL;
    if (d == NULL) {
        return 0;
    }
    if (sh->code == SH_ARRAY) {
        if (d->kind != KQVM_TDK_ARRAY || d->fixed_size != sh->fixed) {
            return 0;
        }
        return dec_member_is(dec, sh->elem, d->element_type_id, local, 0, depth + 1);
    }
    if (sh->code == SH_ACTOR) {
        /* a reference to an actor of that class, or of a class that extends it */
        kqvm_type_id_t named = dec_local_named(dec, sh->name);
        return d->kind == KQVM_TDK_CLASS && d->is_actor && named != 0 && kqvm_rtti_is_from(dec->cpu->rtti, named, local);
    }
    if (sh->code == SH_FUNCTION) {
        /* a function value; when the image and this member both have a signature, the same one */
        if (!enc_is_funcobj(dec->cpu, d)) {
            return 0;
        }
        const char* mine = sz_member_signature(dec->cpu, dec->sig_owner, dec->sig_member);
        return sh->name == NULL || sh->name[0] == '\0' || mine == NULL || strcmp(sh->name, mine) == 0;
    }
    if (sh->code != SH_TYPE) {
        return 0;
    }
    const kqvm_sz_stype_t* st = &dec->types[sh->index];
    switch (st->kind) {
        case SZ_CLASS: {
            kqvm_type_id_t named = dec_local_named(dec, st->name);
            return d->kind == KQVM_TDK_CLASS && named != 0 && kqvm_rtti_is_from(dec->cpu->rtti, named, local);
        }
        case SZ_STRUCT:
            return d->kind == KQVM_TDK_STRUCT && dec_same_name(dec, local, st->name);
        case SZ_ENUM:
            return d->kind == KQVM_TDK_ENUM && dec_same_name(dec, local, st->name);
        case SZ_VARIANT:
            /* any variant: its arms are matched by their shapes when a value is read, whatever
             * their rank -- an arm added elsewhere, an order changed, an arm the value does not use
             * removed (specification 10.5) */
            return d->kind == KQVM_TDK_VARIANT;
        case SZ_TUPLE:
            if (d->kind != KQVM_TDK_TUPLE || d->field_count != st->count) {
                return 0;
            }
            for (uint32_t i = 0; i < st->count; i++) {
                if (!dec_member_is(dec, st->shapes[i], d->fields[i].type_id, local, i, depth + 1)) {
                    return 0;
                }
            }
            return 1;
        default:
            return 0;
    }
}

/* Matches the stream's class or struct `t` with this program's `local`: each field of the
 * stream to the field of that name here (its offset), or dropped; a field whose shape changed
 * refuses the stream. Done once per type. */
static void dec_match_fields(kqvm_decoder_t* dec, uint32_t t, kqvm_type_id_t local) {
    kqvm_sz_stype_t* st = &dec->types[t];
    if (st->matched) {
        if (st->local != local) {
            dec_fail(dec, "a type read as two types");
        }
        return;
    }
    const kqvm_type_desc_t* d = kqvm_rtti_get_true(dec->cpu->rtti, local);
    kqvm_sz_fields_t fields;
    memset(&fields, 0, sizeof(fields));
    if (d == NULL || !kqvm_sz_fields_of(dec->cpu->rtti, d, &fields)) {
        pal_free(fields.items);
        dec_fail(dec, "out of memory");
        return;
    }
    uint32_t n = st->count > 0 ? st->count : 1;
    st->offsets = (int64_t*)pal_alloc(sizeof(int64_t) * n);
    st->local_types = (kqvm_type_id_t*)pal_alloc(sizeof(kqvm_type_id_t) * n);
    if (st->offsets == NULL || st->local_types == NULL) {
        pal_free(fields.items);
        dec_fail(dec, "out of memory");
        return;
    }
    uint32_t matched = 0;
    for (uint32_t i = 0; i < st->count && !dec->failed; i++) {
        st->offsets[i] = -1;
        st->local_types[i] = 0;
        for (uint32_t k = 0; k < fields.count; k++) {
            const char* own = kqvm_rtti_string(dec->cpu->rtti, fields.items[k].name_idx);
            if (own == NULL || st->names[i] == NULL || strcmp(own, st->names[i]) != 0) {
                continue;
            }
            if (!dec_member_is(dec, st->shapes[i], fields.items[k].type_id, fields.items[k].owner, fields.items[k].member, 0)) {
                dec->where_type = st->name;
                dec->where_field = st->names[i];
                dec_fail(dec, "its type is not the same here");
                break;
            }
            st->offsets[i] = (int64_t)fields.items[k].offset;
            st->local_types[i] = fields.items[k].type_id;
            matched++;
            break;
        }
    }
    /* a field here the stream does not give: the initialisers (a `transient` field is never given:
     * its own initialiser runs once everything is read) */
    st->needs_init = matched < fields.count;
    st->matched = 1;
    st->local = local;
    pal_free(fields.items);
}

static void dec_value(kqvm_decoder_t* dec, uint32_t s, kqvm_type_id_t local, uint64_t addr, int depth);

/* Runs the field initialisers of the object at `start` of class `cls`, its parents' first:
 * each class's `__init_fields__`, with `self` the object seen as that class. */
static void dec_init_fields(kqvm_decoder_t* dec, kqvm_type_id_t real, kqvm_type_id_t cls, uint64_t start, int depth) {
    const kqvm_type_desc_t* d = kqvm_rtti_get(dec->cpu->rtti, cls);
    if (d == NULL || d->kind != KQVM_TDK_CLASS || depth > KQVM_SERIALIZE_MAX_DEPTH || dec->failed) {
        return;
    }
    for (uint32_t i = 0; i < d->parent_count; i++) {
        dec_init_fields(dec, real, d->parent_type_ids[i], start, depth + 1);
    }
    const char* name = kqvm_rtti_string(dec->cpu->rtti, d->name_idx);
    if (name == NULL || kqvm_nested_find_hook == NULL || kqvm_nested_call_hook == NULL || dec->failed) {
        return;
    }
    char symbol[512];
    snprintf(symbol, sizeof(symbol), "%s@__init_fields__", name);
    kqvm_nested_target_t target;
    if (!kqvm_nested_find_hook(dec->cpu, symbol, &target)) {
        return;                                    /* no attribute of this class has a value */
    }
    kqvm_val_t ret = kqvm_val_none();
    uint64_t self = kqvm_sz_view_as(dec->cpu->rtti, start, real, cls);
    if (!kqvm_nested_call_hook(dec->cpu, target.fnref, 1, self, NULL, 0, KQVM_TYPE_NONE, &ret)) {
        dec->nested_failed = 1;
        dec_fail(dec, "a field initialiser failed");
    }
}

static int dec_add_object(kqvm_decoder_t* dec, uint64_t obj) {
    if (dec->object_count >= KQVM_SERIALIZE_MAX_OBJECTS) {
        dec_fail(dec, "more objects than a stream holds");
        return 0;
    }
    if (dec->object_count == dec->object_cap) {
        uint32_t cap = dec->object_cap > 0 ? dec->object_cap * 2u : 64u;
        uint64_t* grown = (uint64_t*)pal_alloc(sizeof(uint64_t) * cap);
        if (grown == NULL) {
            dec_fail(dec, "out of memory");
            return 0;
        }
        if (dec->objects != NULL) {
            memcpy(grown, dec->objects, sizeof(uint64_t) * dec->object_count);
            pal_free(dec->objects);
        }
        dec->objects = grown;
        dec->object_cap = cap;
    }
    dec->objects[dec->object_count++] = obj;
    return 1;
}

/* The fields of a struct (at `base`) or an object (from its start), in the stream's order:
 * each to its offset here, or read and dropped. */
static void dec_fields(kqvm_decoder_t* dec, uint32_t t, uint64_t base, int depth) {
    kqvm_sz_stype_t* st = &dec->types[t];
    const char* was_type = dec->where_type;
    const char* was_field = dec->where_field;
    for (uint32_t i = 0; i < st->count && dec_ok(dec); i++) {
        dec->where_type = st->name;
        dec->where_field = st->names != NULL ? st->names[i] : NULL;
        if (base != 0 && st->offsets != NULL && st->offsets[i] >= 0) {
            dec_value(dec, st->shapes[i], st->local_types[i], base + (uint64_t)st->offsets[i], depth + 1);
        } else {
            dec_value(dec, st->shapes[i], 0, 0, depth + 1);
        }
    }
    if (!dec->failed) {
        dec->where_type = was_type;
        dec->where_field = was_field;
    }
}

static void dec_object(kqvm_decoder_t* dec, kqvm_type_id_t local, uint64_t addr, int depth) {
    uint8_t tag = kqvm_sread_u8(&dec->r);
    if (!dec_ok(dec)) {
        return;
    }
    if (sz_past_deadline(dec->caller, &dec->steps)) {
        dec_fail(dec, "the message ran past its longest");
        return;
    }
    if (dec->img != NULL && tag != 0) {
        imgd_ref(dec, tag, local, addr, depth);
        return;
    }
    if (tag == 0) {
        if (addr != 0) kqvm_sz_store_ref(dec->cpu, addr, 0);
        return;
    }
    if (tag == 2) {
        uint32_t n = kqvm_sread_u32(&dec->r);
        if (!dec_ok(dec)) {
            return;
        }
        if (n >= dec->object_count) {
            dec_fail(dec, "a reference to an object not written yet");
            return;
        }
        if (addr == 0) {
            return;
        }
        uint64_t obj = dec->objects[n];
        kqvm_type_id_t real;
        if (obj == 0 || !kqvm_heap_object_type_at(dec->cpu->mem, obj, &real)) {
            dec_fail(dec, "a reference to an object only a dropped field held");
            return;
        }
        if (!kqvm_rtti_is_from(dec->cpu->rtti, real, local)) {
            dec_fail(dec, "a reference to an object of another class");
            return;
        }
        kqvm_sz_store_ref(dec->cpu, addr, kqvm_sz_view_as(dec->cpu->rtti, obj, real, local));
        return;
    }
    if (tag != 1) {
        dec_fail(dec, "a corrupt object");
        return;
    }
    uint32_t t = kqvm_sread_u32(&dec->r);
    if (!dec_ok(dec)) {
        return;
    }
    if (t >= dec->type_count || dec->types[t].kind != SZ_CLASS) {
        dec_fail(dec, "a corrupt object");
        return;
    }
    kqvm_sz_stype_t* st = &dec->types[t];
    if (addr == 0) {                              /* only a dropped field holds it */
        if (dec_add_object(dec, 0)) {
            dec_fields(dec, t, 0, depth);
        }
        return;
    }
    kqvm_type_id_t real = dec_local_named(dec, st->name);
    const kqvm_type_desc_t* rd = real != 0 ? kqvm_rtti_get_true(dec->cpu->rtti, real) : NULL;
    if (rd == NULL || rd->kind != KQVM_TDK_CLASS) {
        dec->where_type = st->name;
        dec->where_field = NULL;
        dec_fail(dec, "this class is not known here");
        return;
    }
    if (!kqvm_rtti_is_from(dec->cpu->rtti, real, local)) {
        dec->where_type = st->name;
        dec->where_field = NULL;
        dec_fail(dec, "an object of a class that is not the field's here");
        return;
    }
    dec_match_fields(dec, t, real);
    if (dec->failed) {
        return;
    }
    uint64_t obj = kqvm_cpu_new_class_instance(dec->cpu, real);
    if (obj == 0) {
        dec_fail(dec, "out of memory");
        return;
    }
    if (!dec_add_object(dec, obj)) {
        return;
    }
    if (st->needs_init) {
        dec_init_fields(dec, real, real, obj, 0);
    }
    kqvm_sz_store_ref(dec->cpu, addr, kqvm_sz_view_as(dec->cpu->rtti, obj, real, local));
    dec_fields(dec, t, obj, depth);
}

static void dec_array(kqvm_decoder_t* dec, const kqvm_sz_shape_t* sh, kqvm_type_id_t local, uint64_t addr, int depth) {
    uint8_t present = kqvm_sread_u8(&dec->r);
    if (!dec_ok(dec)) {
        return;
    }
    if (!present) {
        if (addr != 0) kqvm_sz_store_ref(dec->cpu, addr, 0);
        return;
    }
    if (dec->img != NULL) {
        (void)sh;
        imgd_ref(dec, present, local, addr, depth);
        return;
    }
    uint32_t count = dec_count(dec, 0);
    if (!dec_ok(dec)) {
        return;
    }
    if (addr == 0) {
        for (uint32_t i = 0; i < count && dec_ok(dec); i++) {
            dec_value(dec, sh->elem, 0, 0, depth + 1);
        }
        return;
    }
    const kqvm_type_desc_t* d = kqvm_rtti_get_true(dec->cpu->rtti, local);
    kqvm_val_t arr;
    if (d == NULL || !kqvm_array_create(dec->cpu, local, count, count, 1, &arr)) {
        dec_fail(dec, "out of memory");
        return;
    }
    kqvm_sz_store_ref(dec->cpu, addr, arr.as.u64);
    for (uint32_t i = 0; i < count && dec_ok(dec); i++) {
        kqvm_array_view_t view;
        kqvm_array_load(dec->cpu, arr.as.u64, &view);  /* again: an element may allocate */
        dec_value(dec, sh->elem, d->element_type_id, view.elements_off + (uint64_t)i * view.elem_size, depth + 1);
    }
}

/* This program's tuple of the canonical name the stream gives its type `t` (`tuple<string,bool>`),
 * 0 when it has none: a tuple has no name of its own, each program numbers it in the order it meets
 * it. A stream that is no link's frame nor image gives no name. */
static kqvm_type_id_t dec_local_tuple(kqvm_decoder_t* dec, uint32_t t) {
    kqvm_sz_stype_t* st = &dec->types[t];
    if (st->tuple != 0 || st->name == NULL || st->name[0] == '\0') {
        return st->tuple;
    }
    const kqvm_rtti_table_t* table = dec->cpu->rtti;
    size_t committed = KQVM_RTTI_COMMITTED(table);
    for (size_t idx = 0; idx < committed && st->tuple == 0; idx++) {
        const kqvm_type_desc_t* d = &table->entries[idx];
        kqvm_type_id_t id = (kqvm_type_id_t)(KQVM_USER_TYPE_ID_START + idx);
        if (d->kind == KQVM_TDK_TUPLE && !d->retired && d->field_count == st->count && dec_same_name(dec, id, st->name)) {
            st->tuple = id;
        }
    }
    return st->tuple;
}

/* This program's first array of maps of any key and value types, 0 when it has none: an array
 * declared `array<map<K, V>>` holds its program's `map#N`, never the untyped map a shape names,
 * and each of its maps reads the types of its entries from the stream. */
static kqvm_type_id_t dec_local_map_array(kqvm_decoder_t* dec) {
    const kqvm_rtti_table_t* table = dec->cpu->rtti;
    size_t committed = KQVM_RTTI_COMMITTED(table);
    for (size_t idx = 0; idx < committed; idx++) {
        const kqvm_type_desc_t* d = &table->entries[idx];
        if (d->kind == KQVM_TDK_ARRAY && d->fixed_size == 0 && !d->retired && kqvm_sz_is_map(dec->cpu, d->element_type_id)) {
            return (kqvm_type_id_t)(KQVM_USER_TYPE_ID_START + idx);
        }
    }
    return 0;
}

/* This program's type for a value the stream writes with shape `s` where nothing types it
 * statically (a map's key or value); 0 when it has none. */
static kqvm_type_id_t dec_local_of_shape(kqvm_decoder_t* dec, uint32_t s, int depth) {
    const kqvm_sz_shape_t* sh = &dec->shapes[s];
    kqvm_type_id_t prim = kqvm_serialize_code_prim(sh->code);
    if (prim != 0) return prim;
    if (sh->code == SH_STRING) return KQVM_TYPE_STRING;
    if (sh->code == SH_MAP) {
        return kqvm_map_types(dec->cpu) ? kqvm_rtti_pointer_to(dec->cpu->rtti, dec->cpu->map_type_header) : 0;
    }
    if (sh->code == SH_ARRAY && sh->fixed == 0 && depth < KQVM_SERIALIZE_MAX_DEPTH) {
        kqvm_type_id_t elem = dec_local_of_shape(dec, sh->elem, depth + 1);
        kqvm_type_id_t arr = 0;
        if (elem != 0 && kqvm_find_dynamic_array_type(dec->cpu->rtti, elem, &arr)) {
            return arr;
        }
        return dec->shapes[sh->elem].code == SH_MAP ? dec_local_map_array(dec) : 0;
    }
    if (sh->code == SH_TYPE) {
        return dec->types[sh->index].kind == SZ_TUPLE ? dec_local_tuple(dec, sh->index)
                                                      : dec_local_named(dec, dec->types[sh->index].name);
    }
    if (sh->code == SH_ACTOR) {
        return dec_local_named(dec, sh->name);
    }
    if (sh->code == SH_FUNCTION) {
        return kqvm_rtti_find_type_by_name(dec->cpu->rtti, "__kq_funcobj");
    }
    return 0;
}

/* One of a map's keys or values: its shape, then the value, as a VM value tagged with its
 * type here (map_layout.h). `cell` is an 8-byte cell to read a scalar or a reference into. */
static kqvm_val_t dec_map_value(kqvm_decoder_t* dec, uint64_t cell, int keep, kqvm_type_id_t declared, int depth) {
    kqvm_val_t v = kqvm_val_none();
    uint32_t s = dec_shape(dec, depth + 1);
    if (!dec_ok(dec)) {
        return v;
    }
    kqvm_type_id_t local = keep ? dec_local_of_shape(dec, s, 0) : 0;
    /* a shape that names no type by itself -- a tuple, an array of a fixed size, an array of these --
     * is read as the type declared for it */
    if (keep && local == 0 && declared != 0 && dec_shape_is(dec, s, declared, 0)) {
        local = kqvm_rtti_true_type_id(dec->cpu->rtti, declared);
    }
    if (keep && declared != 0 && dec->shapes[s].code == SH_TYPE && dec->types[dec->shapes[s].index].kind == SZ_VARIANT) {
        /* a variant the map's type declares (its companion tuple): its arms are matched by shape */
        const kqvm_type_desc_t* dd = kqvm_rtti_get_true(dec->cpu->rtti, declared);
        if (dd != NULL && dd->kind == KQVM_TDK_VARIANT) {
            local = declared;
        }
    }
    if (keep && local == 0) {
        dec_fail(dec, "a map entry of a type not known here");
        return v;
    }
    if (!keep) {
        dec_value(dec, s, 0, 0, depth + 1);
        return v;
    }
    const kqvm_type_desc_t* d = local >= KQVM_USER_TYPE_ID_START ? kqvm_rtti_get_true(dec->cpu->rtti, local) : NULL;
    if (d != NULL && (d->kind == KQVM_TDK_STRUCT || d->kind == KQVM_TDK_TUPLE || d->kind == KQVM_TDK_VARIANT)) {
        uint32_t size = kqvm_rtti_type_size(dec->cpu->rtti, local);
        uint64_t box = kqvm_cpu_heap_alloc(dec->cpu, local, size > 0 ? size : 1);
        if (box == 0) {
            dec_fail(dec, "out of memory");
            return v;
        }
        memset(kqvm_mem_ptr(dec->cpu->mem, box), 0, size);
        dec_value(dec, s, local, box, depth + 1);
        kqvm_type_id_t boxed = kqvm_rtti_pointer_to(dec->cpu->rtti, local);   /* held as the map holds it */
        return kqvm_val_address(boxed != 0 ? boxed : local, box);
    }
    kqvm_sz_store_ref(dec->cpu, cell, 0);
    dec_value(dec, s, local, cell, depth + 1);
    if (d != NULL && d->kind == KQVM_TDK_ENUM) {
        int32_t e;
        memcpy(&e, kqvm_mem_ptr(dec->cpu->mem, cell), 4);
        v = kqvm_val_i64(local, e);
    } else if (kqvm_serialize_prim_code(local) != 0) {
        v = kqvm_val_decode(local, kqvm_mem_ptr(dec->cpu->mem, cell));
    } else {
        v = kqvm_val_address(local, kqvm_sz_load_ref(dec->cpu, cell));
        /* A map held as a value is tagged untyped, as the program holds its own: a register
         * tagged with the pointer type of its header is not one the map's natives can read. */
        if (v.as.u64 != 0 && kqvm_sz_is_map(dec->cpu, local)) {
            v.tag = KQVM_TYPE_OBJREF;
        }
    }
    return v;
}

/* The key and value types a map type `local` declares, by its companion tuple `<name>_map_def`
 * (the compiler writes it beside each `map#N`); 0 for each when unknown. */
static void dec_map_declared(kqvm_decoder_t* dec, kqvm_type_id_t local, kqvm_type_id_t* key, kqvm_type_id_t* value) {
    *key = 0;
    *value = 0;
    const kqvm_type_desc_t* d = local >= KQVM_USER_TYPE_ID_START ? kqvm_rtti_get(dec->cpu->rtti, local) : NULL;
    const char* name = d != NULL ? kqvm_rtti_string(dec->cpu->rtti, d->name_idx) : NULL;
    char companion[160];
    if (name == NULL || snprintf(companion, sizeof companion, "%s_map_def", name) >= (int)sizeof companion) {
        return;
    }
    kqvm_type_id_t c = kqvm_rtti_find_type_by_name(dec->cpu->rtti, companion);
    const kqvm_type_desc_t* cd = c != 0 ? kqvm_rtti_get(dec->cpu->rtti, c) : NULL;
    if (cd != NULL && cd->kind == KQVM_TDK_TUPLE && cd->field_count == 2) {
        *key = cd->fields[0].type_id;
        *value = cd->fields[1].type_id;
    }
}

static void dec_map(kqvm_decoder_t* dec, kqvm_type_id_t local, uint64_t addr, int depth) {
    kqvm_type_id_t key_type, value_type;
    dec_map_declared(dec, local, &key_type, &value_type);
    uint8_t present = kqvm_sread_u8(&dec->r);
    if (!dec_ok(dec)) {
        return;
    }
    if (!present) {
        if (addr != 0) kqvm_sz_store_ref(dec->cpu, addr, 0);
        return;
    }
    if (dec->img != NULL) {
        imgd_ref(dec, present, local, addr, depth);
        return;
    }
    uint32_t count = dec_count(dec, 2);
    if (!dec_ok(dec)) {
        return;
    }
    uint64_t m = 0, cell = 0;
    if (addr != 0) {
        m = kqvm_map_new(dec->cpu);
        cell = kqvm_cpu_heap_alloc(dec->cpu, KQVM_TYPE_UINT64, 8);
        if (m == 0 || cell == 0) {
            dec_fail(dec, "out of memory");
            return;
        }
        kqvm_sz_store_ref(dec->cpu, addr, m);
    }
    for (uint32_t i = 0; i < count && dec_ok(dec); i++) {
        kqvm_val_t key = dec_map_value(dec, cell, addr != 0, key_type, depth);
        if (addr != 0 && dec_ok(dec) && !(key.tag == KQVM_TYPE_STRING || kqvm_type_is_signed_int(key.tag) ||
                                           kqvm_type_is_unsigned_int(key.tag))) {
            dec_fail(dec, "a map key that is neither an integer nor a string");
            return;
        }
        kqvm_val_t value = dec_map_value(dec, cell, addr != 0, value_type, depth);
        if (addr != 0 && dec_ok(dec) && !kqvm_map_put_value(dec->cpu, m, key, value)) {
            dec_fail(dec, "out of memory");
        }
    }
}

/* The value of the stream's shape `s` into the storage at `addr`, of type `local` here --
 * or, with `addr` 0, read and dropped. */
/* A reference to another actor, read into `addr` (0: read and dropped): nil, or an actor of this
 * process. One named in another process designates nothing here: the image is refused rather
 * than read with a reference that changed. */
static void imgd_actor_value(kqvm_decoder_t* dec, kqvm_type_id_t local, uint64_t addr) {
    uint8_t tag = kqvm_sread_u8(&dec->r);
    uint64_t id = KQVM_ACTOR_NIL;
    if (dec_ok(dec) && tag == IMG_V_ACTOR) {
        char* text = dec_str(dec);
        uint64_t epoch = kqvm_sread_u64(&dec->r);
        unsigned long long identity = 0, number = 0;
        char tail = 0;
        if (text == NULL || text[0] == '\0' || !dec_ok(dec)) {
            if (dec_ok(dec)) dec_fail(dec, "a corrupt actor reference");
        } else if (dec->own_actor != KQVM_ACTOR_NIL && dec->own_name[0] != '\0' && strcmp(text, dec->own_name) == 0) {
            id = dec->own_actor;                 /* the actor captured: the one made from its image */
        } else if (strncmp(text, "local:", 6) == 0) {
            /* an actor without identity, named in the process that wrote it: an image's only */
            if (!dec->frame && sscanf(text, "local:%16llx:%llu%c", &identity, &number, &tail) == 2 && number != 0 &&
                (uint64_t)identity == img_process_identity()) {
                id = (uint64_t)number;
            } else {
                dec_fail(dec, "an actor reference that names no actor of this process");
            }
        } else {
            /* an identity: the actor bound to it here, or its proxy (3.4 r. 12) */
            const kqvm_type_desc_t* d = kqvm_rtti_get(dec->cpu->rtti, local);
            const char* contract = d != NULL ? kqvm_rtti_string(dec->cpu->rtti, d->name_idx) : NULL;
            id = kqvm_remote_reference(dec->cpu->actor_registry, dec->link, text, epoch, contract != NULL ? contract : "");
            if (id == KQVM_ACTOR_NIL) dec_fail(dec, "out of memory");
        }
        pal_free(text);
    } else if (dec_ok(dec) && tag != IMG_V_NIL) {
        dec_fail(dec, "a corrupt actor reference");
    }
    if (addr != 0 && dec_ok(dec)) {
        kqvm_sz_store_ref(dec->cpu, addr, id);
    }
}

/* A function value, read into its two words at `addr` (0: read and dropped): nil, or the
 * function of that compiled name in the program that reads it; a name it has not refuses the
 * image (A.8 r. 15 ter). */
static void imgd_function_value(kqvm_decoder_t* dec, uint64_t addr) {
    uint8_t tag = kqvm_sread_u8(&dec->r);
    uint64_t code = 0;
    if (dec_ok(dec) && tag == IMG_V_FUNCTION) {
        char* name = dec_str(dec);
        kqvm_nested_target_t target;
        memset(&target, 0, sizeof target);
        if (name != NULL && kqvm_nested_find_hook != NULL && kqvm_nested_find_hook(dec->cpu, name, &target)) {
            code = target.fnref;
        } else if (dec_ok(dec)) {
            dec_fail(dec, "a function value whose function this program has not");
        }
        pal_free(name);
    } else if (dec_ok(dec) && tag != IMG_V_NIL) {
        dec_fail(dec, "a corrupt function value");
    }
    if (addr != 0 && dec_ok(dec)) {
        uint64_t words[2] = { 0, code };
        kqvm_mem_global_lock(dec->cpu->mem, addr);
        memcpy(kqvm_mem_ptr(dec->cpu->mem, addr), words, sizeof words);
        kqvm_mem_global_unlock(dec->cpu->mem, addr);
    }
}

/* An enum's value: one member by its name, or the set of a `#flags` value, the OR of the values
 * this program gives the members it names. Read and dropped when `addr` is 0. */
static void dec_enum(kqvm_decoder_t* dec, const kqvm_sz_stype_t* st, kqvm_type_id_t local, uint64_t addr) {
    kqvm_cpu_t* cpu = dec->cpu;
    uint32_t index = kqvm_sread_u32(&dec->r);
    int set = index == KQVM_SERIALIZE_ENUM_SET;
    uint32_t n = set ? dec_count(dec, 4) : 1;
    if (!dec_ok(dec)) {
        return;
    }
    const kqvm_type_desc_t* d = addr != 0 ? kqvm_rtti_get_true(cpu->rtti, local) : NULL;
    if (set && d != NULL && !d->is_flags) {
        dec->where_type = st->name;
        dec->where_field = NULL;
        dec_fail(dec, "its type is not the same here: a set of members, and the enum is not #flags");
        return;
    }
    int32_t v = 0;
    for (uint32_t k = 0; k < n; k++) {
        if (set) {
            index = kqvm_sread_u32(&dec->r);
        }
        if (!dec_ok(dec)) {
            return;
        }
        if (addr == 0) {
            continue;
        }
        if (index >= st->count || st->names[index] == NULL) {
            dec_fail(dec, "a corrupt enum value");
            return;
        }
        uint32_t i = 0;
        for (; d != NULL && i < d->enum_member_count; i++) {
            const char* own = kqvm_rtti_string(cpu->rtti, d->enum_members[i].name_idx);
            if (own != NULL && strcmp(own, st->names[index]) == 0) {
                break;
            }
        }
        if (d == NULL || i == d->enum_member_count) {
            dec->where_type = st->name;
            dec->where_field = st->names[index];
            dec_fail(dec, "this member is not known here");
            return;
        }
        v |= d->enum_members[i].value;
    }
    if (addr != 0) {
        kqvm_mem_global_lock(cpu->mem, addr);
        memcpy(kqvm_mem_ptr(cpu->mem, addr), &v, 4);
        kqvm_mem_global_unlock(cpu->mem, addr);
    }
}

static void dec_value(kqvm_decoder_t* dec, uint32_t s, kqvm_type_id_t local, uint64_t addr, int depth) {
    if (!dec_ok(dec)) {
        return;
    }
    if (sz_past_deadline(dec->caller, &dec->steps)) {
        dec_fail(dec, "the message ran past its longest");
        return;
    }
    if (depth > (dec->img != NULL ? IMG_MAX_DEPTH : KQVM_SERIALIZE_MAX_DEPTH)) {
        dec_fail(dec, dec->img != NULL ? "a value nested deeper than 1024 levels" : "a value nested deeper than 64 levels");
        return;
    }
    if (s >= dec->shape_count) {
        dec_fail(dec, "a corrupt stream");
        return;
    }
    kqvm_cpu_t* cpu = dec->cpu;
    const kqvm_sz_shape_t sh = dec->shapes[s];
    kqvm_type_id_t prim = kqvm_serialize_code_prim(sh.code);
    if (prim != 0) {
        size_t width = kqvm_serialize_prim_width(sh.code);
        const uint8_t* p = kqvm_sread_bytes(&dec->r, width);
        if (p == NULL || addr == 0) {
            return;
        }
        kqvm_val_t v;
        v.tag = prim;
        v.as.u64 = 0;
        uint64_t raw = 0;
        for (size_t i = 0; i < width; i++) raw |= (uint64_t)p[i] << (8 * i);
        switch (sh.code) {
            case SH_INT8: v.as.i64 = (int8_t)raw; break;
            case SH_INT16: v.as.i64 = (int16_t)raw; break;
            case SH_INT32: v.as.i64 = (int32_t)raw; break;
            case SH_FLOAT32: { uint32_t bits = (uint32_t)raw; memcpy(&v.as.f32, &bits, 4); break; }
            case SH_FLOAT64: memcpy(&v.as.f64, &raw, 8); break;
            default: v.as.u64 = raw; break;
        }
        kqvm_mem_global_lock(cpu->mem, addr);
        kqvm_val_encode(v, kqvm_mem_ptr(cpu->mem, addr));
        kqvm_mem_global_unlock(cpu->mem, addr);
        return;
    }
    switch (sh.code) {
        case SH_STRING: {
            uint8_t present = kqvm_sread_u8(&dec->r);
            uint64_t str = 0;
            if (dec->img != NULL && present == IMG_V_LONG_STRING) {
                imgd_long_string(dec, addr);
                return;
            }
            if (dec_ok(dec) && present) {
                uint32_t len = kqvm_sread_u32(&dec->r);
                const uint8_t* bytes = kqvm_sread_bytes(&dec->r, len);
                if (bytes != NULL && addr != 0) {
                    str = kqvm_cpu_alloc_string_result(cpu, (const char*)bytes, len);
                    if (str == 0) dec_fail(dec, "out of memory");
                }
            }
            if (addr != 0 && dec_ok(dec)) kqvm_sz_store_ref(cpu, addr, str);
            return;
        }
        case SH_ARRAY:
            dec_array(dec, &sh, local, addr, depth);
            return;
        case SH_MAP:
            dec_map(dec, local, addr, depth);
            return;
        case SH_ACTOR:
            imgd_actor_value(dec, local, addr);
            return;
        case SH_FUNCTION:
            imgd_function_value(dec, addr);
            return;
        case SH_TYPE:
            break;
        default:
            dec_fail(dec, "a corrupt stream");
            return;
    }
    kqvm_sz_stype_t* st = &dec->types[sh.index];
    switch (st->kind) {
        case SZ_CLASS:
            dec_object(dec, local, addr, depth);
            return;
        case SZ_STRUCT:
            if (addr != 0) {
                dec_match_fields(dec, sh.index, local);
            }
            dec_fields(dec, sh.index, addr, depth);
            return;
        case SZ_TUPLE: {
            const kqvm_type_desc_t* d = addr != 0 ? kqvm_rtti_get_true(cpu->rtti, local) : NULL;
            for (uint32_t i = 0; i < st->count && dec_ok(dec); i++) {
                int64_t offset = -1;
                if (d != NULL && i < d->field_count && !kqvm_rtti_own_field_offset(cpu->rtti, d, i, &offset)) {
                    offset = -1;
                }
                if (d != NULL && offset >= 0) {
                    dec_value(dec, st->shapes[i], d->fields[i].type_id, addr + (uint64_t)offset, depth + 1);
                } else {
                    dec_value(dec, st->shapes[i], 0, 0, depth + 1);
                }
            }
            return;
        }
        case SZ_ENUM:
            dec_enum(dec, st, local, addr);
            return;
        case SZ_VARIANT: {
            uint32_t arm = kqvm_sread_u32(&dec->r);
            if (!dec_ok(dec)) {
                return;
            }
            if (arm >= st->count) {
                dec_fail(dec, "a corrupt variant");
                return;
            }
            if (addr == 0) {
                dec_value(dec, st->shapes[arm], 0, 0, depth + 1);
                return;
            }
            const kqvm_type_desc_t* d = kqvm_rtti_get_true(cpu->rtti, local);
            for (uint32_t i = 0; d != NULL && i < d->variant_arm_count; i++) {
                if (dec_member_is(dec, st->shapes[arm], d->variant_arms[i].type_id, local, i, 0)) {
                    uint32_t tag = d->variant_arms[i].tag_value;
                    kqvm_mem_global_lock(cpu->mem, addr);
                    memcpy(kqvm_mem_ptr(cpu->mem, addr), &tag, 4);
                    kqvm_mem_global_unlock(cpu->mem, addr);
                    dec_value(dec, st->shapes[arm], d->variant_arms[i].type_id, addr + 4, depth + 1);
                    return;
                }
            }
            char arm_text[128], what[320];
            dec_shape_text(dec, st->shapes[arm], arm_text, sizeof arm_text, 0);
            snprintf(what, sizeof what, "the arm `%s` of `%s` is not known here", arm_text,
                     st->name != NULL ? st->name : "variant");
            dec_fail(dec, what);
            return;
        }
        default:
            dec_fail(dec, "a corrupt stream");
            return;
    }
}

/* ---- An image's reading ---------------------------------------------------------------------
 *
 * The bundle's records are indexed by hash; the type records become the decoder's type table
 * (a shape names its type, matched by name as a stream's are). An object, an array or a map is
 * made once per record -- and per member, in a group --: its shell first, remembered, then its
 * content, so that a cycle finds it and two references to it stay one. A record marked frozen
 * is frozen again once made.
 */

typedef struct {
    const uint8_t* hash;
    uint32_t off;              /* its bytes in the copy of the bundle */
    uint32_t len;
    uint32_t* members;         /* a group: each member's content offset, read once */
    uint32_t* member_lens;
    uint8_t* member_kinds;
    uint8_t* member_flags;
    uint32_t member_count;
} imgd_rec_t;

typedef struct {
    uint32_t rec;
    uint32_t member;           /* IMG_NONE: the record itself */
    uint64_t addr;
} imgd_made_t;

typedef struct {
    uint32_t rec;
    uint32_t member;
    kqvm_type_id_t local;       /* the type it is made as here */
    uint64_t addr;             /* the shell */
    int bare;                  /* an actor's own state, made bare: no initialiser has run on it */
} imgd_fill_t;

struct img_dec {
    imgd_rec_t* recs;
    uint32_t rec_count;
    img_set_t by_hash;         /* hash -> record index */
    uint32_t* type_recs;       /* the type table's entries, by record */
    imgd_made_t* made;
    uint32_t made_count;
    uint32_t made_cap;
    uint32_t* made_slots;      /* (record, member) -> made + 1, open addressing */
    uint32_t made_slot_cap;
    /* what is made but not yet filled: a shell first, its content after, without recursion */
    imgd_fill_t* fills;
    uint32_t fill_count;
    uint32_t fill_cap;
    int defer;                 /* a reference makes a shell and queues its content */
    uint32_t group;            /* the group whose member is being read, IMG_NONE when none */
    /* the walk of what a root reaches (imgd_reach): nothing is made, every hash met is noted --
     * the records it names queued, the first one the bundle lacks kept */
    img_set_t* reach;
    uint32_t* reach_queue;
    uint32_t reach_count;
    uint32_t reach_cap;
    uint8_t missing[IMG_HASH];
    int has_missing;
};

static uint32_t imgd_find(kqvm_decoder_t* dec, const uint8_t* hash) {
    struct img_dec* im = dec->img;
    if (im->by_hash.cap == 0) {
        return IMG_NONE;
    }
    uint32_t h;
    memcpy(&h, hash, 4);
    uint32_t j = h & (im->by_hash.cap - 1u);
    while (im->by_hash.used[j]) {
        if (memcmp(im->by_hash.keys + (size_t)j * IMG_HASH, hash, IMG_HASH) == 0) {
            return im->by_hash.counts[j];
        }
        j = (j + 1u) & (im->by_hash.cap - 1u);
    }
    return IMG_NONE;
}

static uint32_t imgd_type_named(kqvm_decoder_t* dec, const char* name) {
    for (uint32_t t = 0; t < dec->type_count; t++) {
        if (dec->types[t].name != NULL && strcmp(dec->types[t].name, name) == 0) {
            return t;
        }
    }
    dec_fail(dec, "a type the image does not describe");
    return 0;
}

/* Reads the decoder from `off` for `len` bytes; gives back where it was. */
static kqvm_sreader_t imgd_seek(kqvm_decoder_t* dec, uint32_t off, uint32_t len) {
    kqvm_sreader_t was = dec->r;
    dec->r.buf = dec->copy + off;
    dec->r.len = len;
    dec->r.pos = 0;
    dec->r.failed = 0;
    return was;
}

static void imgd_back(kqvm_decoder_t* dec, kqvm_sreader_t was) {
    int failed = dec->r.failed;
    dec->r = was;
    if (failed) {
        dec->r.failed = 1;
    }
}

/* A group's members, found once: each is kind u8, flags u8, length u32, content. */
static int imgd_members(kqvm_decoder_t* dec, imgd_rec_t* rec) {
    if (rec->members != NULL) {
        return 1;
    }
    kqvm_sreader_t was = imgd_seek(dec, rec->off, rec->len);
    kqvm_sread_u8(&dec->r);
    kqvm_sread_u8(&dec->r);
    kqvm_sread_u32(&dec->r);
    uint32_t count = dec_count(dec, 6);
    uint32_t n = count > 0 ? count : 1;
    rec->members = (uint32_t*)pal_alloc(sizeof(uint32_t) * n);
    rec->member_lens = (uint32_t*)pal_alloc(sizeof(uint32_t) * n);
    rec->member_kinds = (uint8_t*)pal_alloc(n);
    rec->member_flags = (uint8_t*)pal_alloc(n);
    if (rec->members == NULL || rec->member_lens == NULL || rec->member_kinds == NULL || rec->member_flags == NULL) {
        imgd_back(dec, was);
        dec_fail(dec, "out of memory");
        return 0;
    }
    for (uint32_t i = 0; i < count && !dec->r.failed; i++) {
        rec->member_kinds[i] = kqvm_sread_u8(&dec->r);
        rec->member_flags[i] = kqvm_sread_u8(&dec->r);
        uint32_t len = kqvm_sread_u32(&dec->r);
        rec->members[i] = rec->off + (uint32_t)dec->r.pos;
        rec->member_lens[i] = len;
        kqvm_sread_bytes(&dec->r, len);
    }
    rec->member_count = dec->r.failed ? 0 : count;
    imgd_back(dec, was);
    return dec_ok(dec);
}

/* The content of a record, or of a member of a group: its kind, flags, offset and length. */
static int imgd_content(kqvm_decoder_t* dec, uint32_t r, uint32_t member, uint8_t* kind, uint8_t* flags, uint32_t* off,
                        uint32_t* len) {
    imgd_rec_t* rec = &dec->img->recs[r];
    if (rec->len < 6) {
        dec_fail(dec, "a corrupt image");
        return 0;
    }
    if (member == IMG_NONE) {
        *kind = dec->copy[rec->off];
        *flags = dec->copy[rec->off + 1];
        *off = rec->off + 6;
        *len = rec->len - 6;
        return 1;
    }
    if (dec->copy[rec->off] != IMG_K_GROUP || !imgd_members(dec, rec) || member >= rec->member_count) {
        dec_fail(dec, "a reference to no member of a group");
        return 0;
    }
    *kind = rec->member_kinds[member];
    *flags = rec->member_flags[member];
    *off = rec->members[member];
    *len = rec->member_lens[member];
    return 1;
}

static uint32_t imgd_made_hash(uint32_t r, uint32_t member, uint32_t cap) {
    return (uint32_t)((((uint64_t)r << 32) | member) * 0x9E3779B97F4A7C15ull >> 32) & (cap - 1u);
}

/* The slot of (r, member): its entry, or the free slot it would take. */
static uint32_t imgd_made_slot(struct img_dec* im, uint32_t r, uint32_t member) {
    uint32_t j = imgd_made_hash(r, member, im->made_slot_cap);
    while (im->made_slots[j] != 0) {
        const imgd_made_t* m = &im->made[im->made_slots[j] - 1u];
        if (m->rec == r && m->member == member) {
            break;
        }
        j = (j + 1u) & (im->made_slot_cap - 1u);
    }
    return j;
}

/* Indexes every made entry again, in a table of at least `cap` slots. */
static int imgd_made_reindex(struct img_dec* im, uint32_t cap) {
    uint32_t* slots = (uint32_t*)pal_alloc(sizeof(uint32_t) * cap);
    if (slots == NULL) {
        return 0;
    }
    memset(slots, 0, sizeof(uint32_t) * cap);
    pal_free(im->made_slots);
    im->made_slots = slots;
    im->made_slot_cap = cap;
    for (uint32_t i = 0; i < im->made_count; i++) {
        im->made_slots[imgd_made_slot(im, im->made[i].rec, im->made[i].member)] = i + 1u;
    }
    return 1;
}

static uint64_t imgd_made(kqvm_decoder_t* dec, uint32_t r, uint32_t member) {
    struct img_dec* im = dec->img;
    if (im->made_slot_cap == 0) {
        return 0;
    }
    uint32_t at = im->made_slots[imgd_made_slot(im, r, member)];
    return at != 0 ? im->made[at - 1u].addr : 0;
}

static int imgd_remember(kqvm_decoder_t* dec, uint32_t r, uint32_t member, uint64_t addr) {
    struct img_dec* im = dec->img;
    if (im->made_count == im->made_cap) {
        uint32_t cap = im->made_cap > 0 ? im->made_cap * 2u : 64u;
        imgd_made_t* grown = (imgd_made_t*)pal_alloc(sizeof(imgd_made_t) * cap);
        if (grown == NULL) {
            dec_fail(dec, "out of memory");
            return 0;
        }
        if (im->made_count > 0) {
            memcpy(grown, im->made, sizeof(imgd_made_t) * im->made_count);
        }
        pal_free(im->made);
        im->made = grown;
        im->made_cap = cap;
    }
    if ((im->made_count + 1u) * 2u > im->made_slot_cap &&
        !imgd_made_reindex(im, im->made_slot_cap > 0 ? im->made_slot_cap * 2u : 256u)) {
        dec_fail(dec, "out of memory");
        return 0;
    }
    im->made[im->made_count].rec = r;
    im->made[im->made_count].member = member;
    im->made[im->made_count].addr = addr;
    im->made_count++;
    im->made_slots[imgd_made_slot(im, r, member)] = im->made_count;
    return 1;
}

/* The content of a chunk a reference designates (tag 3 or 4, read here). */
static int imgd_chunk(kqvm_decoder_t* dec, uint8_t want, uint32_t* off, uint32_t* len) {
    uint8_t tag = kqvm_sread_u8(&dec->r);
    uint32_t r = IMG_NONE, member = IMG_NONE;
    if (tag == IMG_V_REF) {
        const uint8_t* hash = kqvm_sread_bytes(&dec->r, IMG_HASH);
        if (hash != NULL && dec->img->reach != NULL) {
            imgd_reach_note(dec, hash);
        }
        r = hash != NULL ? imgd_find(dec, hash) : IMG_NONE;
    } else if (tag == IMG_V_IN_GROUP) {
        member = kqvm_sread_u32(&dec->r);
        r = dec->img->group;
    }
    uint8_t kind = 0, flags = 0;
    if (!dec_ok(dec) || r == IMG_NONE || !imgd_content(dec, r, member, &kind, &flags, off, len) || kind != want) {
        dec_fail(dec, "a reference to no chunk");
        return 0;
    }
    return 1;
}

/* Queues the content of a shell just made, to be read once the walk comes back to the queue. */
static int imgd_defer(kqvm_decoder_t* dec, uint32_t r, uint32_t member, kqvm_type_id_t local, uint64_t addr) {
    struct img_dec* im = dec->img;
    if (im->fill_count == im->fill_cap) {
        uint32_t cap = im->fill_cap > 0 ? im->fill_cap * 2u : 64u;
        imgd_fill_t* grown = (imgd_fill_t*)pal_alloc(sizeof(imgd_fill_t) * cap);
        if (grown == NULL) {
            dec_fail(dec, "out of memory");
            return 0;
        }
        if (im->fill_count > 0) {
            memcpy(grown, im->fills, sizeof(imgd_fill_t) * im->fill_count);
        }
        pal_free(im->fills);
        im->fills = grown;
        im->fill_cap = cap;
    }
    imgd_fill_t* f = &im->fills[im->fill_count++];
    f->rec = r;
    f->member = member;
    f->local = local;
    f->addr = addr;
    f->bare = 0;
    return 1;
}

/* An array record into a new array of type `local` -- or, `shell` given, into that array,
 * made before. While reading defers, a new array is only made and its content queued. */
static uint64_t imgd_array(kqvm_decoder_t* dec, kqvm_type_id_t local, uint32_t r, uint32_t member, int depth,
                           uint64_t shell) {
    kqvm_cpu_t* cpu = dec->cpu;
    const kqvm_type_desc_t* d = local >= KQVM_USER_TYPE_ID_START ? kqvm_rtti_get_true(cpu->rtti, local) : NULL;
    uint32_t elem = dec_shape(dec, depth + 1);
    uint32_t fixed = kqvm_sread_u32(&dec->r);
    uint64_t count = 0;
    const uint8_t* cb = kqvm_sread_bytes(&dec->r, 8);
    if (cb != NULL) {
        memcpy(&count, cb, 8);
    }
    uint32_t chunks = kqvm_sread_u32(&dec->r);
    uint32_t per = chunks > 0 ? kqvm_sread_u32(&dec->r) : 0;
    if (!dec_ok(dec)) {
        return 0;
    }
    if (d == NULL || d->kind != KQVM_TDK_ARRAY || d->fixed_size != fixed || !dec_member_is(dec, elem, d->element_type_id, local, 0, 0)) {
        dec_fail(dec, "an array of another type here");
        return 0;
    }
    if (count > 0xFFFFFFFFu || (chunks > 0 && (per == 0 || (uint64_t)chunks * per < count)) ||
        (chunks == 0 && count > dec->r.len - dec->r.pos)) {
        dec_fail(dec, "a corrupt array");
        return 0;
    }
    kqvm_val_t arr;
    arr.as.u64 = shell;
    if (shell == 0) {
        if (!kqvm_array_create(cpu, local, (uint32_t)count, (uint32_t)count, 1, &arr)) {
            dec_fail(dec, "out of memory");
            return 0;
        }
        if (!imgd_remember(dec, r, member, arr.as.u64)) {
            return 0;
        }
        if (dec->img->defer) {
            imgd_defer(dec, r, member, local, arr.as.u64);
            return arr.as.u64;
        }
    }
    uint32_t i = 0;
    for (uint32_t c = 0; c <= chunks && dec_ok(dec); c++) {
        uint32_t upto = chunks == 0 ? (uint32_t)count : (c * per + per < count ? c * per + per : (uint32_t)count);
        kqvm_sreader_t was;
        memset(&was, 0, sizeof was);             /* set whenever `moved`; MSVC cannot see it (C4701) */
        int moved = 0;
        if (chunks > 0) {
            if (c == chunks) {
                break;
            }
            uint32_t off, len;
            if (!imgd_chunk(dec, IMG_K_CHUNK, &off, &len)) {
                return 0;
            }
            was = imgd_seek(dec, off, len);
            moved = 1;
        }
        for (; i < upto && dec_ok(dec); i++) {
            kqvm_array_view_t view;
            kqvm_array_load(cpu, arr.as.u64, &view);   /* again: an element may allocate */
            dec_value(dec, elem, d->element_type_id, view.elements_off + (uint64_t)i * view.elem_size, depth + 1);
        }
        if (moved) {
            imgd_back(dec, was);
        }
        if (chunks == 0) {
            break;
        }
    }
    return arr.as.u64;
}

/* A map record into a new map of type `local`. */
static uint64_t imgd_map(kqvm_decoder_t* dec, kqvm_type_id_t local, uint32_t r, uint32_t member, int depth,
                         uint64_t shell) {
    kqvm_cpu_t* cpu = dec->cpu;
    if (!kqvm_sz_is_map(cpu, local)) {
        dec_fail(dec, "a map where this program has no map");
        return 0;
    }
    kqvm_type_id_t key_type, value_type;
    dec_map_declared(dec, local, &key_type, &value_type);
    uint64_t count = 0;
    const uint8_t* cb = kqvm_sread_bytes(&dec->r, 8);
    if (cb != NULL) {
        memcpy(&count, cb, 8);
    }
    uint32_t chunks = kqvm_sread_u32(&dec->r);
    uint32_t per = chunks > 0 ? kqvm_sread_u32(&dec->r) : 0;
    if (!dec_ok(dec)) {
        return 0;
    }
    if (count > 0xFFFFFFFFu || (chunks > 0 && (per == 0 || (uint64_t)chunks * per < count))) {
        dec_fail(dec, "a corrupt map");
        return 0;
    }
    uint64_t m = shell;
    if (shell == 0) {
        m = kqvm_map_new(cpu);
        if (m == 0) {
            dec_fail(dec, "out of memory");
            return 0;
        }
        if (!imgd_remember(dec, r, member, m)) {
            return 0;
        }
        if (dec->img->defer) {
            imgd_defer(dec, r, member, local, m);
            return m;
        }
    }
    uint64_t cell = kqvm_cpu_heap_alloc(cpu, KQVM_TYPE_UINT64, 8);
    if (cell == 0) {
        dec_fail(dec, "out of memory");
        return 0;
    }
    uint64_t i = 0;
    for (uint32_t c = 0; dec_ok(dec); c++) {
        uint64_t upto = chunks == 0 ? count : (c * (uint64_t)per + per < count ? c * (uint64_t)per + per : count);
        kqvm_sreader_t was;
        memset(&was, 0, sizeof was);             /* set whenever `moved`; MSVC cannot see it (C4701) */
        int moved = 0;
        if (chunks > 0) {
            if (c == chunks) {
                break;
            }
            uint32_t off, len;
            if (!imgd_chunk(dec, IMG_K_ENTRIES, &off, &len)) {
                return 0;
            }
            was = imgd_seek(dec, off, len);
            moved = 1;
        }
        for (; i < upto && dec_ok(dec); i++) {
            kqvm_val_t key = dec_map_value(dec, cell, 1, key_type, depth);
            if (dec_ok(dec) && !(key.tag == KQVM_TYPE_STRING || kqvm_type_is_signed_int(key.tag) ||
                                 kqvm_type_is_unsigned_int(key.tag))) {
                dec_fail(dec, "a map key that is neither an integer nor a string");
                break;
            }
            kqvm_val_t value = dec_map_value(dec, cell, 1, value_type, depth);
            if (dec_ok(dec) && !kqvm_map_put_value(cpu, m, key, value)) {
                dec_fail(dec, "out of memory");
            }
        }
        if (moved) {
            imgd_back(dec, was);
        }
        if (chunks == 0) {
            break;
        }
    }
    return m;
}

/* An object record: an object of its class here, seen as `local`; its start. */
static uint64_t imgd_object(kqvm_decoder_t* dec, kqvm_type_id_t local, uint32_t r, uint32_t member, int depth,
                            uint64_t shell, int bare) {
    const uint8_t* type_hash = kqvm_sread_bytes(&dec->r, IMG_HASH);
    uint32_t tr = type_hash != NULL ? imgd_find(dec, type_hash) : IMG_NONE;
    uint32_t t = IMG_NONE;
    for (uint32_t k = 0; tr != IMG_NONE && k < dec->type_count; k++) {
        if (dec->img->type_recs[k] == tr) {
            t = k;
            break;
        }
    }
    if (!dec_ok(dec) || t == IMG_NONE || dec->types[t].kind != SZ_CLASS) {
        dec_fail(dec, "an object of no class of the image");
        return 0;
    }
    kqvm_sz_stype_t* st = &dec->types[t];
    kqvm_type_id_t real = dec_local_named(dec, st->name);
    const kqvm_type_desc_t* rd = real != 0 ? kqvm_rtti_get_true(dec->cpu->rtti, real) : NULL;
    if (rd == NULL || rd->kind != KQVM_TDK_CLASS) {
        dec->where_type = st->name;
        dec->where_field = NULL;
        dec_fail(dec, "this class is not known here");
        return 0;
    }
    if (!kqvm_rtti_is_from(dec->cpu->rtti, real, local)) {
        dec->where_type = st->name;
        dec->where_field = NULL;
        dec_fail(dec, "an object of a class that is not the field's here");
        return 0;
    }
    if (rd->is_actor && shell == 0) {
        /* an actor is made by spawning it, not as an object */
        dec->where_type = st->name;
        dec->where_field = NULL;
        dec_fail(dec, "an actor's image is not restored as an object");
        return 0;
    }
    dec_match_fields(dec, t, real);
    if (dec->failed) {
        return 0;
    }
    uint64_t obj = shell;
    if (shell == 0) {
        obj = kqvm_cpu_new_class_instance(dec->cpu, real);
        if (obj == 0) {
            dec_fail(dec, "out of memory");
            return 0;
        }
        if (!imgd_remember(dec, r, member, obj) || !dec_add_object(dec, obj)) {
            return 0;
        }
        if (st->needs_init) {
            dec_init_fields(dec, real, real, obj, 0);
        }
        if (dec->img->defer) {
            imgd_defer(dec, r, member, local, obj);
            return obj;
        }
    } else if (bare && st->needs_init) {
        /* the actor's own state, made bare (no initialiser ran): a field the image does not give
         * gets its initialiser, as a nested object's does, then the image's values over it */
        dec_init_fields(dec, real, real, obj, 0);
    }
    dec_fields(dec, t, obj, depth);
    return obj;
}

/* Makes the value of record `r` (or of its member) as type `local`, or finds it made. */
static uint64_t imgd_make(kqvm_decoder_t* dec, uint32_t r, uint32_t member, kqvm_type_id_t local, int depth) {
    uint64_t made = imgd_made(dec, r, member);
    if (made != 0) {
        return made;
    }
    if (depth > IMG_MAX_DEPTH) {
        dec_fail(dec, "a value nested deeper than 1024 levels");
        return 0;
    }
    uint8_t kind, flags;
    uint32_t off, len;
    if (!imgd_content(dec, r, member, &kind, &flags, &off, &len)) {
        return 0;
    }
    uint32_t was_group = dec->img->group;
    dec->img->group = member != IMG_NONE ? r : IMG_NONE;
    /* a frozen record is made whole, then frozen: what it holds is frozen too, made here */
    int was_defer = dec->img->defer;
    if (flags & IMG_F_FROZEN) {
        dec->img->defer = 0;
    }
    int deferred = dec->img->defer;
    kqvm_sreader_t was = imgd_seek(dec, off, len);
    uint64_t addr = 0;
    switch (kind) {
        case IMG_K_OBJECT: addr = imgd_object(dec, local, r, member, depth, 0, 0); break;
        case IMG_K_ARRAY: addr = imgd_array(dec, local, r, member, depth, 0); break;
        case IMG_K_MAP: addr = imgd_map(dec, local, r, member, depth, 0); break;
        default: dec_fail(dec, "a reference to no object, array or map"); break;
    }
    if (!deferred && dec_ok(dec) && dec->r.pos != dec->r.len) {
        dec_fail(dec, "bytes after a record's content");
    }
    imgd_back(dec, was);
    dec->img->group = was_group;
    dec->img->defer = was_defer;
    /* A frozen group is frozen whole, from the member it is entered by, once all of it is
     * made: a member frozen alone would hold the others' shells, which may still change. */
    int entry = member == IMG_NONE || was_group != r;
    if (!dec_ok(dec) || (flags & IMG_F_FROZEN) == 0 || addr == 0 || !entry) {
        return addr;
    }
    /* frozen again: the frozen copy stands for the record from now on */
    kqvm_type_id_t type = local;
    kqvm_type_id_t real;
    if (kind == IMG_K_OBJECT && kqvm_heap_object_type_at(dec->cpu->mem, addr, &real)) {
        type = real;
    }
    kqvm_val_t frozen;
    char why[256];
    if (kqvm_frozen_value(dec->cpu, kqvm_val_address(type, addr), &frozen, why, sizeof why) != KQVM_FROZEN_OK) {
        dec_fail(dec, why[0] != '\0' ? why : "a frozen value cannot be frozen again");
        return 0;
    }
    uint64_t start = kind == IMG_K_OBJECT ? kqvm_sz_object_start(dec->cpu, frozen.as.u64) : frozen.as.u64;
    /* the copy stands for its record; the group's other members made on the way are not
     * frozen: they are made again, and frozen, if something outside the group reaches them */
    struct img_dec* im = dec->img;
    uint32_t kept = 0;
    for (uint32_t i = 0; i < im->made_count; i++) {
        if (im->made[i].rec == r && im->made[i].member != member) {
            continue;
        }
        im->made[kept] = im->made[i];
        if (im->made[kept].rec == r && im->made[kept].member == member) {
            im->made[kept].addr = start;
        }
        kept++;
    }
    im->made_count = kept;
    if (!imgd_made_reindex(im, im->made_slot_cap)) {
        dec_fail(dec, "out of memory");
        return 0;
    }
    return start;
}

/* Reads the content of a shell the walk made and queued. */
static void imgd_fill(kqvm_decoder_t* dec, const imgd_fill_t* f) {
    uint8_t kind, flags;
    uint32_t off, len;
    if (!imgd_content(dec, f->rec, f->member, &kind, &flags, &off, &len)) {
        return;
    }
    dec->img->group = f->member != IMG_NONE ? f->rec : IMG_NONE;
    kqvm_sreader_t was = imgd_seek(dec, off, len);
    switch (kind) {
        case IMG_K_OBJECT: imgd_object(dec, f->local, f->rec, f->member, 0, f->addr, f->bare); break;
        case IMG_K_ARRAY: imgd_array(dec, f->local, f->rec, f->member, 0, f->addr); break;
        case IMG_K_MAP: imgd_map(dec, f->local, f->rec, f->member, 0, f->addr); break;
        default: dec_fail(dec, "a reference to no object, array or map"); break;
    }
    if (dec_ok(dec) && dec->r.pos != dec->r.len) {
        dec_fail(dec, "bytes after a record's content");
    }
    imgd_back(dec, was);
    dec->img->group = IMG_NONE;
}

/* A reference of the image (its tag read: 3, 4 or 6) into the storage at `addr`, of type
 * `local` here; with `addr` 0, read and dropped. */
static int imgd_ref(kqvm_decoder_t* dec, uint8_t tag, kqvm_type_id_t local, uint64_t addr, int depth) {
    uint32_t r = IMG_NONE, member = IMG_NONE;
    if (tag == IMG_V_REF || tag == IMG_V_GROUP_MEMBER) {
        const uint8_t* hash = kqvm_sread_bytes(&dec->r, IMG_HASH);
        if (tag == IMG_V_GROUP_MEMBER) {
            member = kqvm_sread_u32(&dec->r);
        }
        if (hash != NULL && dec->img->reach != NULL) {
            imgd_reach_note(dec, hash);
        }
        if (hash != NULL && addr != 0) {
            r = imgd_find(dec, hash);
            if (r == IMG_NONE) {
                dec_fail(dec, "a record the image does not hold");
                return 0;
            }
        }
    } else if (tag == IMG_V_IN_GROUP) {
        member = kqvm_sread_u32(&dec->r);
        r = dec->img->group;
        if (r == IMG_NONE && addr != 0) {
            dec_fail(dec, "a reference into a group outside one");
            return 0;
        }
    } else {
        dec_fail(dec, "a corrupt reference");
        return 0;
    }
    if (!dec_ok(dec) || addr == 0) {
        return dec_ok(dec);
    }
    uint64_t made = imgd_make(dec, r, member, local, depth + 1);
    if (!dec_ok(dec)) {
        return 0;
    }
    kqvm_type_id_t real;
    const kqvm_type_desc_t* ld = local >= KQVM_USER_TYPE_ID_START ? kqvm_rtti_get_true(dec->cpu->rtti, local) : NULL;
    if (ld != NULL && ld->kind == KQVM_TDK_CLASS && kqvm_heap_object_type_at(dec->cpu->mem, made, &real)) {
        if (!kqvm_rtti_is_from(dec->cpu->rtti, real, local)) {
            dec_fail(dec, "a reference to an object of another class");
            return 0;
        }
        made = kqvm_sz_view_as(dec->cpu->rtti, made, real, local);
    }
    kqvm_sz_store_ref(dec->cpu, addr, made);
    return 1;
}

/* A long string (tag 2 read): its record's bytes. */
static void imgd_long_string(kqvm_decoder_t* dec, uint64_t addr) {
    const uint8_t* hash = kqvm_sread_bytes(&dec->r, IMG_HASH);
    if (hash != NULL && dec->img->reach != NULL) {
        imgd_reach_note(dec, hash);
    }
    if (!dec_ok(dec) || addr == 0) {
        return;
    }
    uint32_t r = imgd_find(dec, hash);
    uint8_t kind, flags;
    uint32_t off, len;
    if (r == IMG_NONE || !imgd_content(dec, r, IMG_NONE, &kind, &flags, &off, &len) || kind != IMG_K_LONG_STRING) {
        dec_fail(dec, "a reference to no string");
        return;
    }
    kqvm_sreader_t was = imgd_seek(dec, off, len);
    uint32_t n = kqvm_sread_u32(&dec->r);
    const uint8_t* bytes = kqvm_sread_bytes(&dec->r, n);
    imgd_back(dec, was);
    if (bytes == NULL) {
        dec_fail(dec, "a corrupt string");
        return;
    }
    uint64_t str = kqvm_cpu_alloc_string_result(dec->cpu, (const char*)bytes, n);
    if (str == 0) {
        dec_fail(dec, "out of memory");
        return;
    }
    kqvm_sz_store_ref(dec->cpu, addr, str);
}

/* Indexes the bundle's records, and reads its type records into the type table: their names
 * first, so that a shape finds a type whose record comes later. Gives the root's record. */
/* The records of the image at the reader, indexed by their hashes, and its types read; the root's
 * place. `rootless`: the records of a link's frame (Actor Mesh A.9), which have no root and may be
 * none -- the reader is left after them, at the values that follow; IMG_NONE is then no failure. */
static uint32_t imgd_index_of(kqvm_decoder_t* dec, int rootless) {
    struct img_dec* im = dec->img;
    kqvm_sreader_t* rd = &dec->r;
    uint32_t count = dec_count(dec, IMG_HASH + 4);
    if (!dec_ok(dec) || (count == 0 && !rootless)) {
        dec_fail(dec, "not an image");
        return IMG_NONE;
    }
    im->recs = (imgd_rec_t*)pal_alloc(sizeof(imgd_rec_t) * (count > 0 ? count : 1));
    if (im->recs == NULL) {
        dec_fail(dec, "out of memory");
        return IMG_NONE;
    }
    memset(im->recs, 0, sizeof(imgd_rec_t) * (count > 0 ? count : 1));
    uint32_t types = 0;
    for (uint32_t i = 0; i < count && dec_ok(dec); i++) {
        imgd_rec_t* rec = &im->recs[i];
        rec->hash = kqvm_sread_bytes(rd, IMG_HASH);
        rec->len = kqvm_sread_u32(rd);
        rec->off = (uint32_t)rd->pos;
        const uint8_t* bytes = kqvm_sread_bytes(rd, rec->len);
        if (bytes == NULL || !dec_ok(dec)) {
            break;
        }
        /* a record is named by the hash of its bytes (A.8, Q-10): one that is not is refused,
         * whatever changed it -- the image is read whole or not at all */
        uint8_t computed[IMG_HASH];
        img_hash(bytes, rec->len, computed);
        if (memcmp(computed, rec->hash, IMG_HASH) != 0) {
            dec_fail(dec, "a record whose bytes are not those its hash names");
            break;
        }
        int added = 0;
        uint32_t* slot = img_set_slot(&im->by_hash, rec->hash, &added);
        if (slot == NULL) {
            dec_fail(dec, "out of memory");
            break;
        }
        *slot = i;
        im->rec_count = i + 1;
        if (rec->len >= 6 && dec->copy[rec->off] == IMG_K_TYPE) {
            types++;
        }
    }
    uint32_t root = IMG_NONE;
    if (!rootless) {
        const uint8_t* root_hash = kqvm_sread_bytes(rd, IMG_HASH);
        if (!dec_ok(dec) || rd->pos != rd->len) {
            dec_fail(dec, "a corrupt image");
            return IMG_NONE;
        }
        root = imgd_find(dec, root_hash);
        if (root == IMG_NONE) {
            dec_fail(dec, "an image without its root");
            return IMG_NONE;
        }
    } else if (!dec_ok(dec)) {
        return IMG_NONE;
    }
    /* a flag this reader does not know refuses the image (A.8): it may change what the record means */
    for (uint32_t i = 0; i < im->rec_count; i++) {
        imgd_rec_t* rec = &im->recs[i];
        if (i != root && rec->len >= 2 && (dec->copy[rec->off + 1] & (uint8_t)~IMG_F_FROZEN) != 0) {
            dec_fail(dec, "a record with a flag this reader does not know");
            return IMG_NONE;
        }
    }
    uint32_t n = types > 0 ? types : 1;
    dec->types = (kqvm_sz_stype_t*)pal_alloc(sizeof(kqvm_sz_stype_t) * n);
    im->type_recs = (uint32_t*)pal_alloc(sizeof(uint32_t) * n);
    if (dec->types == NULL || im->type_recs == NULL) {
        dec_fail(dec, "out of memory");
        return IMG_NONE;
    }
    memset(dec->types, 0, sizeof(kqvm_sz_stype_t) * n);
    /* the names */
    for (uint32_t i = 0; i < im->rec_count && dec_ok(dec); i++) {
        imgd_rec_t* rec = &im->recs[i];
        if (rec->len < 6 || dec->copy[rec->off] != IMG_K_TYPE) {
            continue;
        }
        kqvm_sreader_t was = imgd_seek(dec, rec->off + 6, rec->len - 6);
        kqvm_sz_stype_t* st = &dec->types[dec->type_count];
        im->type_recs[dec->type_count] = i;
        dec->type_count++;
        st->kind = kqvm_sread_u8(rd);
        st->name = dec_str(dec);
        imgd_back(dec, was);
        if (st->name == NULL || st->kind < SZ_CLASS || st->kind > SZ_VARIANT) {
            dec_fail(dec, "a corrupt type record");
        }
    }
    /* the fields, members and arms */
    for (uint32_t t = 0; t < dec->type_count && dec_ok(dec); t++) {
        imgd_rec_t* rec = &im->recs[im->type_recs[t]];
        kqvm_sz_stype_t* st = &dec->types[t];
        kqvm_sreader_t was = imgd_seek(dec, rec->off + 6, rec->len - 6);
        kqvm_sread_u8(rd);
        pal_free(dec_str(dec));                   /* its name, read above */
        pal_free(dec_str(dec));                   /* its package */
        st->count = dec_count(dec, 1);
        uint32_t m = st->count > 0 ? st->count : 1;
        int named = st->kind == SZ_CLASS || st->kind == SZ_STRUCT || st->kind == SZ_ENUM;
        int shaped = st->kind != SZ_ENUM;
        if (named) {
            st->names = (char**)pal_alloc(sizeof(char*) * m);
            if (st->names != NULL) memset(st->names, 0, sizeof(char*) * m);
        }
        if (shaped) {
            st->shapes = (uint32_t*)pal_alloc(sizeof(uint32_t) * m);
        }
        if ((named && st->names == NULL) || (shaped && st->shapes == NULL)) {
            imgd_back(dec, was);
            dec_fail(dec, "out of memory");
            break;
        }
        for (uint32_t i = 0; i < st->count && dec_ok(dec); i++) {
            if (named) {
                st->names[i] = dec_str(dec);
            }
            if (shaped) {
                st->shapes[i] = dec_shape(dec, 0);
            }
        }
        if (dec_ok(dec) && rd->pos != rd->len) {
            dec_fail(dec, "a corrupt type record");
        }
        imgd_back(dec, was);
    }
    return root;
}

static uint32_t imgd_index(kqvm_decoder_t* dec) {
    return imgd_index_of(dec, 0);
}

static void imgd_free(struct img_dec* im) {
    if (im->reach != NULL) {
        img_set_free(im->reach);
        pal_free(im->reach);
        im->reach = NULL;
    }
    pal_free(im->reach_queue);
    im->reach_queue = NULL;
    for (uint32_t i = 0; i < im->rec_count; i++) {
        pal_free(im->recs[i].members);
        pal_free(im->recs[i].member_lens);
        pal_free(im->recs[i].member_kinds);
        pal_free(im->recs[i].member_flags);
    }
    pal_free(im->recs);
    img_set_free(&im->by_hash);
    pal_free(im->type_recs);
    pal_free(im->made);
    pal_free(im->made_slots);
    pal_free(im->fills);
}

/* The SemVer precedence of the versions `a` and `b`, -1, 0 or 1 (semver.org 11): their three
 * numbers, then a release after its pre-releases, whose identifiers compare one by one -- a
 * number before a word, fewer before more; the build metadata does not count. */
static int img_version_order(const char* a, const char* b) {
    for (int part = 0; part < 3; part++) {
        char* end_a;
        char* end_b;
        unsigned long long x = strtoull(a, &end_a, 10);
        unsigned long long y = strtoull(b, &end_b, 10);
        if (x != y) {
            return x < y ? -1 : 1;
        }
        a = *end_a == '.' ? end_a + 1 : end_a;
        b = *end_b == '.' ? end_b + 1 : end_b;
    }
    int pre_a = *a == '-', pre_b = *b == '-';
    if (!pre_a || !pre_b) {
        return pre_a == pre_b ? 0 : pre_a ? -1 : 1;
    }
    a++;
    b++;
    for (;;) {
        size_t la = strcspn(a, ".+"), lb = strcspn(b, ".+");
        if (la == 0 || lb == 0) {
            return (la == 0) == (lb == 0) ? 0 : la == 0 ? -1 : 1;
        }
        int num_a = strspn(a, "0123456789") >= la, num_b = strspn(b, "0123456789") >= lb;
        int c;
        if (num_a && num_b) {
            c = la != lb ? (la < lb ? -1 : 1) : memcmp(a, b, la);
        } else if (num_a != num_b) {
            c = num_a ? -1 : 1;
        } else {
            c = memcmp(a, b, la < lb ? la : lb);
            if (c == 0 && la != lb) {
                c = la < lb ? -1 : 1;
            }
        }
        if (c != 0) {
            return c < 0 ? -1 : 1;
        }
        a += la;
        b += lb;
        a += *a == '.';
        b += *b == '.';
    }
}

/* Reads the root's fields after its version (img_root_head). With `cls`, the class the image is
 * read as: an image of another package is refused, and one written by a later version of this
 * package (A.8 r. 56); a binary that names no package, or no version, checks neither. The
 * actor's identity is for who resumes it to check, the epoch is not checked, and the binary's
 * hash only for an image in progress. */
static void imgd_root_head(kqvm_decoder_t* dec, kqvm_type_id_t cls, uint8_t* kqd) {
    kqvm_sreader_t* rd = &dec->r;
    char* own = dec_str(dec);                     /* the actor */
    if (own != NULL && strlen(own) < sizeof dec->own_name) {
        memcpy(dec->own_name, own, strlen(own) + 1);
    }
    pal_free(own);
    kqvm_sread_bytes(rd, 8);                       /* its epoch */
    char* package = dec_str(dec);
    char* version = dec_str(dec);
    const uint8_t* sha = kqvm_sread_bytes(rd, 32); /* the binary's SHA-256 */
    if (kqd != NULL) {
        if (sha != NULL) memcpy(kqd, sha, 32);
        else memset(kqd, 0, 32);
    }
    if (dec_ok(dec) && cls != 0 && package != NULL && version != NULL) {
        char own_package[512];
        char own_version[128];
        img_class_package(dec->cpu, cls, own_package, sizeof own_package, own_version, sizeof own_version, NULL);
        char what[sizeof own_package + 160];
        if (own_package[0] != '\0' && package[0] != '\0' && strcmp(own_package, package) != 0) {
            snprintf(what, sizeof what, "an image of the package %s, read in the package %s", package, own_package);
            dec_fail(dec, what);
        } else if (own_version[0] != '\0' && version[0] != '\0' && img_version_order(version, own_version) > 0) {
            snprintf(what, sizeof what, "an image written by version %s of its package, later than this one, %s",
                     version, own_version);
            dec_fail(dec, what);
        }
    }
    pal_free(package);
    pal_free(version);
}

/* `__image_restore<T>(bundle: array<uint8>, probe: array<T, 0>) -> T`: the state an image
 * holds, made again here: its types matched by name as a stream's are, every object, array
 * and map once, the frozen ones frozen again. Throws a SerializeException saying what is
 * wrong, and where. */
static int kqvm_native_serialize_image_restore(kqvm_cpu_t* cpu) {
    size_t d0, d1;
    kqvm_val_t data_val = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_val_t probe_val = kqvm_native_read_stack(cpu, d0, &d1);
    size_t delta = d0 + d1;
    const kqvm_type_desc_t* probe = kqvm_rtti_get(cpu->rtti, probe_val.tag);
    kqvm_type_id_t target = probe != NULL ? probe->element_type_id : 0;
    const kqvm_type_desc_t* td = target >= KQVM_USER_TYPE_ID_START ? kqvm_rtti_get_true(cpu->rtti, target) : NULL;
    kqvm_array_view_t data;
    if (td == NULL || td->kind != KQVM_TDK_CLASS || data_val.as.u64 == 0 || !kqvm_array_load(cpu, data_val.as.u64, &data)) {
        static const char why[] = "no image of an object";
        cpu->serialize_refusal = data_val.as.u64 == 0 ? SZ_REASON_CORRUPT : SZ_REASON_OTHER_TYPE;
        cpu->serialize_refusal_type[0] = '\0';
        cpu->serialize_refusal_field[0] = '\0';
        return sz_throw(cpu, why,
                                                   sizeof(why) - 1);
    }
    if (td->is_actor) {
        /* an actor is made by spawning it, not as an object */
        static const char why[] = "an actor's image is not restored as an object";
        cpu->serialize_refusal = SZ_REASON_OTHER_TYPE;
        cpu->serialize_refusal_type[0] = '\0';
        cpu->serialize_refusal_field[0] = '\0';
        return sz_throw(cpu, why,
                                                   sizeof(why) - 1);
    }
    kqvm_decoder_t* dec = (kqvm_decoder_t*)pal_alloc(sizeof(kqvm_decoder_t));
    struct img_dec* im = (struct img_dec*)pal_alloc(sizeof(struct img_dec));
    uint8_t* copy = (uint8_t*)pal_alloc(data.size > 0 ? data.size : 1);
    if (dec == NULL || im == NULL || copy == NULL) {
        pal_free(dec);
        pal_free(im);
        pal_free(copy);
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    memset(dec, 0, sizeof(*dec));
    memset(im, 0, sizeof(*im));
    im->group = IMG_NONE;
    memcpy(copy, kqvm_mem_ptr(cpu->mem, data.elements_off), data.size);
    dec->cpu = cpu;
    dec->caller = cpu;   /* its message's deadline, tested as it walks */
    dec->img = im;
    dec->copy = copy;
    dec->r.buf = copy;
    dec->r.len = data.size;

    uint32_t root = imgd_index(dec);
    uint32_t state_off = 0, state_len = 0;
    if (dec_ok(dec)) {
        imgd_rec_t* rec = &im->recs[root];
        kqvm_sreader_t* rd = &dec->r;
        imgd_seek(dec, rec->off, rec->len);
        uint32_t magic = kqvm_sread_u32(rd);
        uint32_t version = kqvm_sread_u32(rd);
        if (!dec_ok(dec) || magic != KQVM_NAMES_IMAGE_MAGIC) {
            dec_fail(dec, "not an image");
        } else if (version != IMG_ROOT_VERSION) {
            snprintf(dec->why, sizeof(dec->why), "image version %u, not %u", (unsigned)version, (unsigned)IMG_ROOT_VERSION);
            dec->failed = 1;
            dec_note_reason(dec, SZ_REASON_FORMAT_VERSION, NULL, NULL);
        } else {
            imgd_root_head(dec, target, NULL);
            uint8_t kind = kqvm_sread_u8(rd);
            kqvm_sread_bytes(rd, IMG_HASH);        /* its class: the state's record names it */
            if (dec_ok(dec) && kind != 1) {
                dec_fail(dec, "an image in progress is not read here");
            }
            state_off = (uint32_t)rd->pos;
            state_len = (uint32_t)(rd->len - rd->pos);
        }
    }

    /* Collections suspended until the result is on the stack: what is made is held only by
     * the table of what is made and C locals while the rest allocates. */
    cpu->gc_suspended++;
    cpu->suspended_alloc_failed = 0;
    kqvm_val_t result = kqvm_val_address(target, 0);
    if (dec_ok(dec)) {
        uint64_t cell = kqvm_cpu_heap_alloc(cpu, KQVM_TYPE_UINT64, 8);
        if (cell == 0) {
            dec_fail(dec, "out of memory");
        } else {
            kqvm_sz_store_ref(cpu, cell, 0);
            imgd_seek(dec, im->recs[root].off + state_off, state_len);
            uint8_t tag = kqvm_sread_u8(&dec->r);
            if (dec_ok(dec) && (tag == IMG_V_REF || tag == IMG_V_GROUP_MEMBER)) {
                im->defer = 1;
                imgd_ref(dec, tag, target, cell, 0);
                /* the shells made, filled in turn: each may make more */
                for (uint32_t i = 0; i < im->fill_count && dec_ok(dec); i++) {
                    imgd_fill_t f = im->fills[i];
                    imgd_fill(dec, &f);
                }
            } else {
                dec_fail(dec, "an image whose state is no object");
            }
            if (dec_ok(dec)) {
                result = kqvm_val_address(target, kqvm_sz_load_ref(cpu, cell));
            }
        }
    }
    if (!dec->failed && !cpu->suspended_alloc_failed) {
        /* the objects made whose classes have `transient` fields: their initializers run now */
        uint64_t* rebuilt = (uint64_t*)pal_alloc(sizeof(uint64_t) * (dec->object_count > 0 ? dec->object_count : 1));
        uint32_t rebuilt_count = 0;
        for (uint32_t i = 0; rebuilt != NULL && i < dec->object_count; i++) {
            kqvm_type_id_t cls;
            if (kqvm_heap_object_type_at(cpu->mem, dec->objects[i], &cls) && kqvm_rtti_class_has_transient(cpu->rtti, cls)) {
                rebuilt[rebuilt_count++] = dec->objects[i];
            }
        }
        if (rebuilt_count > 0 && !kqvm_vm_init_transients_on(cpu, rebuilt, rebuilt_count)) {
            dec->nested_failed = 1;
            dec_fail(dec, "a transient field's initialiser failed");
        }
        pal_free(rebuilt);
    }
    int failed = dec->failed;
    int nested_failed = dec->nested_failed;
    char why[sizeof(dec->why)];
    memcpy(why, dec->why, sizeof(why));
    dec_publish_reason(cpu, dec, failed);
    imgd_free(im);
    pal_free(im);
    dec->img = NULL;
    dec_free(dec);
    pal_free(dec);
    cpu->gc_suspended--;
    if (cpu->suspended_alloc_failed) {
        kqvm_cpu_signal_heap_exhausted(cpu);
        return 1;
    }
    if (nested_failed && cpu->status != KQVM_STATUS_RUNNING) {
        return 0;
    }
    if (failed) {
        return sz_throw(cpu, why, strlen(why));
    }
    kqvm_native_write_stack(cpu, delta, result);
    return 1;
}

/* ---- A whole actor at rest --------------------------------------------------------------------
 *
 * The image of an actor: its state, and the root's sections `mailbox` (the messages it has not
 * run yet, oldest first) and `timers` (its timers, each with its deadline on the wall clock).
 * The capture holds the actor between two messages while it reads its heap; the restore makes
 * an actor of the class whose state is filled from the image before anything runs it, then
 * posts its messages again and arms its timers again. A sender is named only in its process:
 * a restored message is a plain call, its reply, if one was due, dropped.
 */

#define IMG_MSG_CALL 1
#define IMG_MSG_WAIT 2
#define IMG_MSG_ASYNC 3

/* img_walk's writer of one value of a message: its shape, then the value. */
static void img_write_val(kqvm_encoder_t* enc, void* arg) {
    enc_map_value(enc, *(const kqvm_val_t*)arg, 0);
}

/* A string value, `shape, value`, from bytes: a record of its own past 64 bytes. */
static void img_write_text(kqvm_encoder_t* enc, const uint8_t* bytes, uint32_t len) {
    kqvm_sbuf_u8(&enc->out, SH_STRING);
    if (len > IMG_SHORT_STRING) {
        img_long_string(enc, 0, bytes, len);
        return;
    }
    kqvm_sbuf_u8(&enc->out, 1);
    kqvm_sbuf_u32(&enc->out, len);
    kqvm_sbuf_bytes(&enc->out, bytes, len);
}

static void img_write_str(kqvm_sbuf_t* b, const char* s, size_t len) {
    kqvm_sbuf_u32(b, (uint32_t)len);
    kqvm_sbuf_bytes(b, s, len);
}

/* Whether `d` is the function value's tuple, `__kq_funcobj`: its captured values, then its code. */
static int enc_is_funcobj(kqvm_cpu_t* cpu, const kqvm_type_desc_t* d) {
    if (d == NULL || d->kind != KQVM_TDK_TUPLE) {
        return 0;
    }
    const char* name = kqvm_rtti_string(cpu->rtti, d->name_idx);
    return name != NULL && strcmp(name, "__kq_funcobj") == 0;
}

/* A reference to another actor, in an image or a link's frame: nil, or its identity and its
 * epoch (image.md 4). */
static void img_actor_value(kqvm_encoder_t* enc, uint64_t id) {
    if (id == KQVM_ACTOR_NIL) {
        kqvm_sbuf_u8(&enc->out, IMG_V_NIL);
        return;
    }
    /* by its identity and its epoch (A.8 r. 15 bis; 3.4 r. 12, 3.1 r. 15 ter); an image keeps an
     * actor that has none by its name in this process, which no other process reads */
    char url[KQVM_REMOTE_URL_MAX];
    uint64_t epoch = 0;
    if (!kqvm_remote_identity_of(enc->cpu->actor_registry, id, url, sizeof url, &epoch)) {
        if (enc->img->frame) {
            enc_fail(enc, "an actor reference without an identity does not leave its node");
            enc->cpu->post_refusal = KQVM_REFUSAL_NO_IDENTITY;   /* NoIdentityException (3.4 r. 13) */
            return;
        }
        (void)img_local_name(id, url, sizeof url);
        epoch = 0;
    }
    kqvm_sbuf_u8(&enc->out, IMG_V_ACTOR);
    img_write_str(&enc->out, url, strlen(url));
    kqvm_sbuf_u64(&enc->out, epoch);
}

/* A function value at `addr` (its two words: captured values, code), in an image: nil, or its
 * function's compiled name. One that captured values has no writing (A.8 r. 15 ter). */
static void img_function_value(kqvm_encoder_t* enc, uint64_t addr) {
    kqvm_cpu_t* cpu = enc->cpu;
    uint64_t env = 0, code = 0;
    if (addr != 0) {
        kqvm_mem_global_lock(cpu->mem, addr);
        memcpy(&env, kqvm_mem_ptr(cpu->mem, addr), 8);
        memcpy(&code, kqvm_mem_ptr(cpu->mem, addr + 8), 8);
        kqvm_mem_global_unlock(cpu->mem, addr);
    }
    if (env == 0 && code == 0) {
        kqvm_sbuf_u8(&enc->out, IMG_V_NIL);
        return;
    }
    if (env != 0) {
        enc_fail(enc, "a function that captured values cannot be written in an image");
        return;
    }
    char name[256];
    if (!kqvm_vm_function_name(cpu, code, name, sizeof name)) {
        enc_fail(enc, "a function value whose function has no name here");
        return;
    }
    kqvm_sbuf_u8(&enc->out, IMG_V_FUNCTION);
    img_write_str(&enc->out, name, strlen(name));
}

/* The section `mailbox` of a held actor, into enc->out; the values of its messages are read
 * into `cpu`'s heap (a message keeps its own), so the walk reads them there. */
/* This process among others: drawn once, from the clock. An image names a sender by it and its
 * id (`local:<identity>:<id>`, image.md 7): read again in this process, the sender is the same
 * actor; in another, it names nothing there. */
static uint64_t img_process_identity(void) {
    static uint64_t identity = 0;
    if (identity == 0) {
        uint64_t z = pal_time_wall_ns() ^ (pal_time_monotonic_ns() << 21) ^ (uint64_t)(uintptr_t)&identity;
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
        identity = (z ^ (z >> 31)) | 1u;
    }
    return identity;
}

/* The fields of a message's record from its caller to its trace, for a message that holds
 * none of them yet (image.md 7): the caller by what the message says of its sender -- the
 * program (the root), another actor, or the runtime when it has no sender (a timer's firing, a
 * signal, a future's completion) -- with every text empty; no deadline, no call id, a context
 * not cancelled and with no value, no trace. */
#define IMG_CALLER_ACTOR 1
#define IMG_CALLER_PROGRAM 2
#define IMG_CALLER_RUNTIME 5
/* the bytes of the smallest message record: its length, an empty method, kind, no sender,
 * correlation, the caller's kind and eight empty texts, deadline, call id, context, trace,
 * no argument, first arrival */
#define IMG_MESSAGE_MIN (4 + 4 + 1 + 1 + 8 + 1 + 8 * 4 + 8 + 4 + 1 + 1 + 4 + 4 + 4 + 8)
/* The fields of a message's record from its caller to its trace: its caller by its sender (every
 * text empty), no deadline nor call id, its call context -- cancelled or not, and its values --,
 * no trace. */
static void img_message_fields(kqvm_sbuf_t* b, const kqvm_actor_message_t* m) {
    kqvm_sbuf_u8(b, m->sender_id == KQVM_ACTOR_NO_SENDER || m->timer_name_idx != 0 ? IMG_CALLER_RUNTIME
                   : m->sender_id == KQVM_ACTOR_ROOT_ID                       ? IMG_CALLER_PROGRAM
                                                                             : IMG_CALLER_ACTOR);
    for (int i = 0; i < 8; i++) {
        img_write_str(b, "", 0);                 /* package .. user */
    }
    kqvm_sbuf_u64(b, 0);                          /* deadline */
    img_write_str(b, "", 0);                     /* call id */
    kqvm_sbuf_u8(b, kqvm_cancel_token_cancelled(m->token) ? 1 : 0);   /* cancelled */
    const kqvm_call_context_t* ctx = m->ctx;
    kqvm_sbuf_u8(b, ctx != NULL ? ctx->count : 0);   /* its values */
    for (uint8_t i = 0; ctx != NULL && i < ctx->count; i++) {
        img_write_str(b, ctx->values[i].key, ctx->values[i].key_len);
        img_write_str(b, ctx->values[i].value, ctx->values[i].value_len);
    }
    img_write_str(b, "", 0);                     /* traceparent */
    img_write_str(b, "", 0);                     /* tracestate */
}

static void img_mailbox(kqvm_encoder_t* enc, kqvm_cpu_t* cpu, kqvm_actor_t* actor) {
    kqvm_actor_registry_t* reg = cpu->actor_registry;
    pal_mutex_lock(actor->mailbox_mutex);
    uint32_t count = 0;
    size_t count_at = enc->out.len;
    kqvm_sbuf_u32(&enc->out, 0);
    for (int queue = 0; queue < 2 && !enc->failed; queue++) {
        for (kqvm_actor_message_t* m = queue == 0 ? actor->mailbox_head : actor->overflow_head; m != NULL && !enc->failed;
             m = m->next) {
            if ((m->is_lifecycle && (m->method_id == KQVM_ACTOR_STOP_MARKER || m->method_id == KQVM_ACTOR_COLLECT_MARKER)) ||
                m->gone_mark != 0) {
                continue;                    /* the runtime's own: no message of the program */
            }
            if (m->is_lifecycle) {
                /* an activation waiting is the runtime's too, and the actor made again is
                 * activated anew; any other (its construction, onStart, onRestart) means it is
                 * not at rest yet */
                if (kqvm_actor_is_activate(actor, m->method_id)) {
                    continue;
                }
                enc_fail(enc, "the actor is not at rest: it runs, waits in a message, restarts or stops");
                break;
            }
            char name[256];
            if (!kqvm_vm_actor_method_name(actor, m->method_id, name, sizeof name)) {
                enc_fail(enc, "a message to no method of the actor");
                break;
            }
            size_t length_at = enc->out.len;
            kqvm_sbuf_u32(&enc->out, 0);
            img_write_str(&enc->out, name, strlen(name));
            kqvm_sbuf_u8(&enc->out, m->kind == KQVM_ACTOR_MSG_WAIT ? IMG_MSG_WAIT
                                   : m->kind == KQVM_ACTOR_MSG_ASYNC ? IMG_MSG_ASYNC : IMG_MSG_CALL);
            if (m->sender_id == KQVM_ACTOR_NO_SENDER) {
                kqvm_sbuf_u8(&enc->out, IMG_V_NIL);
            } else {
                img_actor_value(enc, m->sender_id);   /* by its identity, or in this process */
            }
            kqvm_sbuf_u64(&enc->out, m->correlation_id);
            if (m->image_fields != NULL) {
                kqvm_sbuf_bytes(&enc->out, m->image_fields, m->image_fields_len);
            } else {
                img_message_fields(&enc->out, m);
            }
            if (m->timer_name_idx != 0) {
                /* a timer's firing: onTimer, its name as the argument */
                const uint8_t* tname = NULL;
                uint32_t tlen = 0;
                kqvm_sbuf_u32(&enc->out, 1);
                if (reg->timers == NULL || !kqvm_timer_manager_get_name(reg->timers, m->timer_name_idx, &tname, &tlen)) {
                    tname = (const uint8_t*)"";
                    tlen = 0;
                }
                img_write_text(enc, tname, tlen);
            } else {
                kqvm_sbuf_u32(&enc->out, m->arg_count);
                for (uint32_t i = 0; i < m->arg_count && !enc->failed; i++) {
                    kqvm_val_t v = kqvm_value_transfer_open(cpu, m->args[i], 0);
                    img_walk(enc, img_write_val, &v);
                }
            }
            kqvm_sbuf_u64(&enc->out, m->first_arrival_ms);
            if (!enc->out.failed) {
                uint32_t length = (uint32_t)(enc->out.len - length_at - 4);
                memcpy(enc->out.buf + length_at, &length, 4);
            }
            count++;
        }
    }
    pal_mutex_unlock(actor->mailbox_mutex);
    if (!enc->out.failed) {
        memcpy(enc->out.buf + count_at, &count, 4);
    }
}

/* The section `timers` of an actor, into `b`: each armed timer, its deadline on the wall clock. */
static void img_timers(kqvm_sbuf_t* b, kqvm_actor_registry_t* reg, uint64_t actor_id) {
    kqvm_timer_manager_t* tm = reg->timers;
    uint32_t count = 0;
    size_t count_at = b->len;
    kqvm_sbuf_u32(b, 0);
    if (tm == NULL) {
        return;
    }
    uint64_t mono = kqvm_clock_monotonic_ns();
    uint64_t wall_ms = kqvm_clock_wall_ns() / 1000000ULL;
    pal_mutex_lock(tm->mutex);
    for (size_t i = 0; i < tm->active_count; i++) {
        const kqvm_timer_entry_t* e = tm->active[i];
        if (e->actor_id != actor_id || e->cancelled || e->name_idx == 0 || e->name_idx >= tm->name_count) {
            continue;
        }
        img_write_str(b, (const char*)tm->names[e->name_idx], tm->name_lens[e->name_idx]);
        kqvm_sbuf_u8(b, e->periodic ? 1 : 0);
        kqvm_sbuf_u64(b, e->interval_ms);
        uint64_t due_ms = e->deadline_ns > mono ? (e->deadline_ns - mono) / 1000000u : 0;
        kqvm_sbuf_u64(b, wall_ms + due_ms);
        count++;
    }
    pal_mutex_unlock(tm->mutex);
    if (!b->failed) {
        memcpy(b->buf + count_at, &count, 4);
    }
}

/* `__image_capture_actor(actor: Actor) -> array<uint8, 0>`: the image of an actor at rest,
 * held between two messages while it is read. Throws a SerializeException when it is not at
 * rest (running, in the middle of a message, restarting, stopping: try again) or gone, or holds
 * what an image cannot write. */
static int img_capture_actor(kqvm_cpu_t* cpu, int waiting);

static int kqvm_native_serialize_image_capture_actor(kqvm_cpu_t* cpu) {
    return img_capture_actor(cpu, 0);
}

/* `__image_capture_waiting(actor: Actor) -> array<uint8, 0>`: the image in progress of an actor
 * parked on an `await` of one reply (6.1 rule 5): its state, its frames, the wait and the reply
 * its message owes, read while it is held. Throws a SerializeException when it waits on no
 * single reply, its reply has come, or its frames hold what an image cannot write. */
static int kqvm_native_serialize_image_capture_waiting(kqvm_cpu_t* cpu) {
    return img_capture_actor(cpu, 1);
}

/* The frames of the held actor `actor`, the wait it is parked on and the reply its message owes,
 * as the stack record (kind 9) of `enc`'s image; its hash in `out`. 0, with why in `enc`, when a
 * frame holds what the image cannot write. */
static int img_capture_stack(kqvm_encoder_t* enc, kqvm_actor_t* actor, uint8_t out[IMG_HASH]) {
    img_stack_t* st = (img_stack_t*)pal_alloc(sizeof(img_stack_t));
    if (st == NULL) {
        enc_fail(enc, "out of memory");
        return 0;
    }
    memset(st, 0, sizeof(*st));
    st->enc = enc;
    st->full = 1;
    st->vm = (kqvm_vm_t*)actor->vm;
    kqvm_sbuf_init(&st->rec);
    kqvm_sbuf_init(&st->functions);
    kqvm_sbuf_u32(&st->rec, 0);                   /* the frame count, known at the end */
    int walked = kqvm_vm_stack_each_hook != NULL && kqvm_vm_stack_each_hook(&actor->cpu, img_stack_frame, img_stack_value, st);
    img_stack_close_frame(st);
    kqvm_vm_t* vm = (kqvm_vm_t*)actor->vm;
    kqvm_cpu_t* acpu = &actor->cpu;
    int ok = 1;
    if (!walked || st->frames == 0) {
        enc_fail(enc, "the actor has no frame to capture");
        ok = 0;
    } else if (st->refused > 0) {
        char why[sizeof(enc->why)];
        snprintf(why, sizeof why, "its frames hold what an image in progress cannot write: %s", st->reasons);
        enc_fail(enc, why);
        ok = 0;
    } else {
        memcpy(st->rec.buf, &st->frames, 4);
        kqvm_sbuf_u8(&st->rec, acpu->pending_wait_opcode);
        kqvm_sbuf_u32(&st->rec, vm != NULL ? vm->wait_slot : 0);
        kqvm_sbuf_u64(&st->rec, acpu->pending_wait_correlation_id);
        kqvm_sbuf_u8(&st->rec, actor->msg_expects_reply ? 1 : 0);
        if (actor->msg_expects_reply) {
            char text[64];
            int n = acpu->current_sender != KQVM_ACTOR_NIL ? img_local_name(acpu->current_sender, text, sizeof text) : 0;
            kqvm_sbuf_u32(&st->rec, (uint32_t)n);
            kqvm_sbuf_bytes(&st->rec, text, (size_t)n);
            kqvm_sbuf_u64(&st->rec, actor->msg_correlation_id);
        }
        if (st->rec.failed) {
            enc_fail(enc, "out of memory");
            ok = 0;
        } else {
            img_seal(enc, 9, 0, 0, st->rec.buf, st->rec.len, out);
            ok = !enc->failed;
        }
    }
    if (st->live != NULL) {
        for (uint32_t k = 0; k < st->slot_count; k++) kqvm_sbuf_free(&st->live[k]);
        pal_free(st->live);
    }
    pal_free(st->span);
    kqvm_sbuf_free(&st->rec);
    kqvm_sbuf_free(&st->functions);
    pal_free(st);
    return ok;
}

static int img_capture_actor(kqvm_cpu_t* cpu, int waiting) {
    size_t d0;
    kqvm_val_t ref = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_actor_registry_t* reg = cpu->actor_registry;
    kqvm_actor_t* actor = reg != NULL && ref.as.u64 != KQVM_ACTOR_NIL ? kqvm_actor_lookup(reg, ref.as.u64) : NULL;
    if (actor == NULL || actor->vm == NULL) {
        static const char why[] = "no actor to capture";
        return sz_throw(cpu, why, sizeof why - 1);
    }
    struct kqvm_scheduler* sched = kqvm_actor_dispatch_scheduler(reg, actor);
    if (!waiting && !kqvm_scheduler_hold(sched, actor)) {
        static const char why[] = "the actor is not at rest: it runs, waits in a message, restarts or stops";
        return sz_throw(cpu, why, sizeof why - 1);
    }
    if (waiting && !kqvm_scheduler_hold_waiting(sched, actor)) {
        static const char why[] = "the actor is not parked on an await: it is at rest, runs, has its reply, restarts or stops";
        return sz_throw(cpu, why, sizeof why - 1);
    }
    if (waiting) {
        /* the arguments it lent to the call it waits for: taken back into transit copies first, the
         * message keeps them -- the image holds its heap, which a restore makes again elsewhere */
        kqvm_cpu_settle_lent(&actor->cpu);
        /* what an image in progress of this version does not write, refused by name (6.1) */
        const char* refused = NULL;
        kqvm_vm_t* avm = (kqvm_vm_t*)actor->vm;
        uint8_t op = actor->cpu.pending_wait_opcode;
        if (op == KQVM_OP_CALLN) {
            refused = "the actor waits on several replies (awaitAll, awaitAny): an image in progress holds one wait";
        } else if (op == KQVM_OP_FWAIT || op == KQVM_OP_FWAITW) {
            refused = "the actor waits on a future: an image in progress holds a call wait, which its resume makes again";
        } else if (op != KQVM_OP_ACALLW && op != KQVM_OP_ACALLWW) {
            refused = "the actor waits on what an image in progress does not hold";
        } else if (avm == NULL || avm->finally_count > 0 || avm->parked_count > 0) {
            refused = "the actor waits inside a `finally`: an image in progress does not hold one being run";
        } else if (actor->hook_wait.step != 0) {
            refused = "the actor waits inside a lifecycle hook: an image in progress does not hold one";
        }
        if (refused != NULL) {
            kqvm_scheduler_release_waiting(sched, actor);
            return sz_throw(cpu, refused,
                                                        strlen(refused));
        }
    }
    kqvm_encoder_t* enc = (kqvm_encoder_t*)pal_alloc(sizeof(kqvm_encoder_t));
    struct kqvm_image* img = (struct kqvm_image*)pal_alloc(sizeof(struct kqvm_image));
    if (enc == NULL || img == NULL) {
        if (waiting) kqvm_scheduler_release_waiting(sched, actor);
        else kqvm_scheduler_release_hold(sched, actor);
        pal_free(enc);
        pal_free(img);
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    memset(enc, 0, sizeof(*enc));
    memset(img, 0, sizeof(*img));
    enc->cpu = &actor->cpu;                      /* the state is read in the actor's own heap */
    enc->caller = cpu;   /* its message's deadline, tested as it walks */
    enc->img = img;
    img->cur = IMG_NONE;
    img->frozen = kqvm_frozen_process_region();
    img->self_type = actor->class_type_id;
    kqvm_sbuf_init(&enc->out);
    kqvm_sbuf_init(&img->bundle);
    kqvm_sbuf_u32(&img->bundle, 0);
    kqvm_val_t state = kqvm_val_address(actor->class_type_id, actor->instance_addr);
    img_walk(enc, img_write_state, &state);
    kqvm_sbuf_t state_ref = enc->out;
    kqvm_sbuf_init(&enc->out);
    uint8_t class_hash[IMG_HASH];
    if (!enc->failed) {
        img_type_hash(enc, actor->class_type_id, class_hash);
    }
    /* the frames, read in the actor's heap as its state is: an object both reach is one record */
    uint8_t stack_hash[IMG_HASH];
    if (waiting && !enc->failed) {
        (void)img_capture_stack(enc, actor, stack_hash);
    }
    /* the messages' values are read in the capturing heap: the nodes of the actor's are done */
    kqvm_sbuf_t mailbox;
    kqvm_sbuf_init(&mailbox);
    if (!enc->failed) {
        img_rollback(img, 0);
        enc->cpu = cpu;
        enc->caller = cpu;   /* its message's deadline, tested as it walks */
        img->self_type = 0;
        cpu->gc_suspended++;
        img_mailbox(enc, cpu, actor);
        cpu->gc_suspended--;
        mailbox = enc->out;
        kqvm_sbuf_init(&enc->out);
    }
    kqvm_sbuf_t timers;
    kqvm_sbuf_init(&timers);
    img_timers(&timers, reg, actor->id);
    if (waiting) kqvm_scheduler_release_waiting(sched, actor);
    else kqvm_scheduler_release_hold(sched, actor);
    if (!enc->failed) {
        kqvm_sbuf_t root;
        kqvm_sbuf_init(&root);
        kqvm_sbuf_u32(&root, kqvm_names_image_magic());
        kqvm_sbuf_u32(&root, IMG_ROOT_VERSION);
        img_root_head(&root, &actor->cpu, actor->class_type_id, actor->id, kqvm_actor_epoch_of(actor));
        kqvm_sbuf_u8(&root, waiting ? 2 : 1);     /* in progress, at rest */
        kqvm_sbuf_bytes(&root, class_hash, IMG_HASH);
        kqvm_sbuf_bytes(&root, state_ref.buf, state_ref.len);
        qsort(img->type_hashes, img->type_count, IMG_HASH, img_hash_order);
        kqvm_sbuf_u32(&root, img->type_count);
        kqvm_sbuf_bytes(&root, img->type_hashes, (size_t)img->type_count * IMG_HASH);
        kqvm_sbuf_u32(&root, waiting ? 3 : 2);
        img_write_str(&root, "mailbox", 7);
        kqvm_sbuf_u32(&root, (uint32_t)mailbox.len);
        kqvm_sbuf_bytes(&root, mailbox.buf, mailbox.len);
        img_write_str(&root, "timers", 6);
        kqvm_sbuf_u32(&root, (uint32_t)timers.len);
        kqvm_sbuf_bytes(&root, timers.buf, timers.len);
        if (waiting) {
            img_write_str(&root, "stack", 5);    /* its content: the value `03 hash` */
            kqvm_sbuf_u32(&root, 1 + IMG_HASH);
            kqvm_sbuf_u8(&root, IMG_V_REF);
            kqvm_sbuf_bytes(&root, stack_hash, IMG_HASH);
        }
        uint8_t root_hash[IMG_HASH];
        img_hash(root.buf, root.len, root_hash);
        img_add_record(enc, root_hash, root.buf, root.len);
        kqvm_sbuf_bytes(&img->bundle, root_hash, IMG_HASH);
        if (root.failed || mailbox.failed || timers.failed || state_ref.failed || img->bundle.failed) {
            enc_fail(enc, "out of memory");
        }
        kqvm_sbuf_free(&root);
    }
    kqvm_sbuf_free(&state_ref);
    kqvm_sbuf_free(&mailbox);
    kqvm_sbuf_free(&timers);
    kqvm_sbuf_free(&enc->out);
    if (enc->failed) {
        char why[sizeof(enc->why)];
        memcpy(why, enc->why, sizeof(why));
        img_free(img);
        pal_free(img);
        pal_free(enc);
        return sz_throw(cpu, why, strlen(why));
    }
    memcpy(img->bundle.buf, &img->record_count, 4);
    kqvm_type_id_t byte_array_type;
    kqvm_val_t result;
    uint32_t total = (uint32_t)img->bundle.len;
    if (!kqvm_serialize_byte_array_type(cpu->rtti, &byte_array_type) ||
        !kqvm_array_create(cpu, byte_array_type, total, total, 1, &result)) {
        img_free(img);
        pal_free(img);
        pal_free(enc);
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    kqvm_array_view_t view;
    kqvm_array_load(cpu, result.as.u64, &view);
    memcpy(kqvm_mem_ptr(cpu->mem, view.elements_off), img->bundle.buf, total);
    img_free(img);
    pal_free(img);
    pal_free(enc);
    kqvm_native_write_stack(cpu, d0, result);
    return 1;
}

/* ---- The capture stress (IC-3) --------------------------------------------------------------
 *
 * kqvm_capstress captures each actor after each message, drops its state and makes it again from
 * the image, in place (Actor Mesh 19.7 rule 1): the image is the state's whole truth, or a program
 * says otherwise. The state alone -- the mailbox and the timers stay where they are, the actor
 * keeps its id, and the references the others hold stay good. */

static void imgd_drain(kqvm_decoder_t* dec, uint32_t from);

/* The image of `actor`'s state alone (no section), in `*out` (pal_alloc, the caller frees it); 0
 * with `why` when the image cannot hold it. The actor at rest, its worker's. */
static void imgd_stack(kqvm_decoder_t* dec, kqvm_actor_t* actor, uint32_t r, int in_place);

/* `waiting`: the actor is parked on a call wait, held by its worker; its frames are written too,
 * as the section `stack` of an image in progress. */
static int img_capture_state(kqvm_actor_t* actor, int waiting, uint8_t** out, size_t* out_len, char* why,
                             size_t why_size) {
    kqvm_encoder_t* enc = (kqvm_encoder_t*)pal_alloc(sizeof(kqvm_encoder_t));
    struct kqvm_image* img = (struct kqvm_image*)pal_alloc(sizeof(struct kqvm_image));
    if (enc == NULL || img == NULL) {
        pal_free(enc);
        pal_free(img);
        snprintf(why, why_size, "out of memory");
        return 0;
    }
    memset(enc, 0, sizeof(*enc));
    memset(img, 0, sizeof(*img));
    enc->cpu = &actor->cpu;
    enc->img = img;
    img->cur = IMG_NONE;
    img->frozen = kqvm_frozen_process_region();
    img->self_type = actor->class_type_id;
    kqvm_sbuf_init(&enc->out);
    kqvm_sbuf_init(&img->bundle);
    kqvm_sbuf_u32(&img->bundle, 0);
    kqvm_val_t state = kqvm_val_address(actor->class_type_id, actor->instance_addr);
    img_walk(enc, img_write_state, &state);
    kqvm_sbuf_t state_ref = enc->out;
    kqvm_sbuf_init(&enc->out);
    uint8_t class_hash[IMG_HASH];
    if (!enc->failed) {
        img_type_hash(enc, actor->class_type_id, class_hash);
    }
    uint8_t stack_hash[IMG_HASH];
    if (waiting && !enc->failed) {
        (void)img_capture_stack(enc, actor, stack_hash);
    }
    if (!enc->failed) {
        kqvm_sbuf_t root;
        kqvm_sbuf_init(&root);
        kqvm_sbuf_u32(&root, kqvm_names_image_magic());
        kqvm_sbuf_u32(&root, IMG_ROOT_VERSION);
        img_root_head(&root, &actor->cpu, actor->class_type_id, actor->id, kqvm_actor_epoch_of(actor));
        kqvm_sbuf_u8(&root, waiting ? 2 : 1);     /* in progress, at rest */
        kqvm_sbuf_bytes(&root, class_hash, IMG_HASH);
        kqvm_sbuf_bytes(&root, state_ref.buf, state_ref.len);
        qsort(img->type_hashes, img->type_count, IMG_HASH, img_hash_order);
        kqvm_sbuf_u32(&root, img->type_count);
        kqvm_sbuf_bytes(&root, img->type_hashes, (size_t)img->type_count * IMG_HASH);
        if (waiting) {
            kqvm_sbuf_u32(&root, 1);
            img_write_str(&root, "stack", 5);    /* its content: the value `03 hash` */
            kqvm_sbuf_u32(&root, 1 + IMG_HASH);
            kqvm_sbuf_u8(&root, IMG_V_REF);
            kqvm_sbuf_bytes(&root, stack_hash, IMG_HASH);
        } else {
            kqvm_sbuf_u32(&root, 0);              /* no section */
        }
        uint8_t root_hash[IMG_HASH];
        img_hash(root.buf, root.len, root_hash);
        img_add_record(enc, root_hash, root.buf, root.len);
        kqvm_sbuf_bytes(&img->bundle, root_hash, IMG_HASH);
        if (root.failed || state_ref.failed || img->bundle.failed) {
            enc_fail(enc, "out of memory");
        }
        kqvm_sbuf_free(&root);
    }
    kqvm_sbuf_free(&state_ref);
    kqvm_sbuf_free(&enc->out);
    int ok = !enc->failed;
    if (ok) {
        memcpy(img->bundle.buf, &img->record_count, 4);
        *out_len = img->bundle.len;
        *out = (uint8_t*)pal_alloc(img->bundle.len > 0 ? img->bundle.len : 1);
        if (*out == NULL) {
            snprintf(why, why_size, "out of memory");
            ok = 0;
        } else {
            memcpy(*out, img->bundle.buf, img->bundle.len);
        }
    } else {
        snprintf(why, why_size, "%s", enc->why);
    }
    img_free(img);
    pal_free(img);
    pal_free(enc);
    return ok;
}

/* `actor`'s state made again from the image `bundle` over its fresh instance, in its own heap; the
 * objects rebuilt whose classes have `transient` fields listed for its next message
 * (resume_rebuilt). 0 with `why` when it could not. */
static int img_restore_state(kqvm_actor_t* actor, const uint8_t* bundle, size_t len, char* why, size_t why_size) {
    kqvm_cpu_t* cpu = &actor->cpu;
    kqvm_decoder_t* dec = (kqvm_decoder_t*)pal_alloc(sizeof(kqvm_decoder_t));
    struct img_dec* im = (struct img_dec*)pal_alloc(sizeof(struct img_dec));
    uint8_t* copy = (uint8_t*)pal_alloc(len > 0 ? len : 1);
    if (dec == NULL || im == NULL || copy == NULL) {
        pal_free(dec);
        pal_free(im);
        pal_free(copy);
        snprintf(why, why_size, "out of memory");
        return 0;
    }
    memset(dec, 0, sizeof(*dec));
    memset(im, 0, sizeof(*im));
    im->group = IMG_NONE;
    memcpy(copy, bundle, len);
    dec->cpu = cpu;
    dec->own_actor = actor->id;                  /* in place: a reference to itself stays one */
    dec->img = im;
    dec->copy = copy;
    dec->r.buf = copy;
    dec->r.len = len;
    uint32_t root = imgd_index(dec);
    uint32_t state_rec = IMG_NONE, state_member = IMG_NONE, stack_rec = IMG_NONE;
    if (dec_ok(dec)) {
        imgd_rec_t* rec = &im->recs[root];
        kqvm_sreader_t* rd = &dec->r;
        imgd_seek(dec, rec->off, rec->len);
        kqvm_sread_u32(rd);                       /* magic and version: this VM wrote them */
        kqvm_sread_u32(rd);
        imgd_root_head(dec, 0, NULL);
        uint8_t kind = kqvm_sread_u8(rd);
        kqvm_sread_bytes(rd, IMG_HASH);
        uint8_t tag = kqvm_sread_u8(rd);
        const uint8_t* hash = kqvm_sread_bytes(rd, IMG_HASH);
        if (tag == IMG_V_GROUP_MEMBER) {
            state_member = kqvm_sread_u32(rd);
        }
        if (dec_ok(dec) && (tag == IMG_V_REF || tag == IMG_V_GROUP_MEMBER) && hash != NULL) {
            state_rec = imgd_find(dec, hash);
        }
        if (dec_ok(dec) && state_rec == IMG_NONE) {
            dec_fail(dec, "an image whose state is no object");
        }
        if (dec_ok(dec) && kind == 2) {
            /* in progress: its stack, the one section such an image of the runtime has */
            uint32_t types = dec_count(dec, IMG_HASH);
            kqvm_sread_bytes(rd, (size_t)types * IMG_HASH);
            uint32_t sections = dec_count(dec, 8);
            for (uint32_t i = 0; i < sections && dec_ok(dec); i++) {
                char* name = dec_str(dec);
                uint32_t slen = kqvm_sread_u32(rd);
                const uint8_t* content = kqvm_sread_bytes(rd, slen);
                if (name != NULL && strcmp(name, "stack") == 0 && content != NULL && slen == 1 + IMG_HASH &&
                    content[0] == IMG_V_REF) {
                    stack_rec = imgd_find(dec, content + 1);
                }
                pal_free(name);
            }
            if (dec_ok(dec) && stack_rec == IMG_NONE) {
                dec_fail(dec, "an image in progress whose stack is not in it");
            }
        }
    }
    if (dec_ok(dec) && actor->instance_addr == 0) {
        dec_fail(dec, "the actor's heap is too small for a fresh instance");
    }
    if (dec_ok(dec)) {
        cpu->gc_suspended++;
        cpu->suspended_alloc_failed = 0;
        im->defer = 1;
        if (imgd_remember(dec, state_rec, state_member, actor->instance_addr)) {
            imgd_fill_t f = { state_rec, state_member, actor->class_type_id, actor->instance_addr, 1 };
            imgd_fill(dec, &f);
            imgd_drain(dec, 0);
        }
        if (dec_ok(dec) && stack_rec != IMG_NONE) {
            imgd_stack(dec, actor, stack_rec, 1);   /* the actor captured, parked on its wait */
        }
        cpu->gc_suspended--;
        if (cpu->suspended_alloc_failed) {
            dec_fail(dec, "the actor's heap is too small for its state");
        }
    }
    if (dec_ok(dec)) {
        uint64_t* rebuilt = (uint64_t*)malloc(sizeof(uint64_t) * ((size_t)dec->object_count + 1u));
        uint32_t rebuilt_count = 0;
        if (rebuilt != NULL && kqvm_rtti_class_has_transient(cpu->rtti, actor->class_type_id)) {
            rebuilt[rebuilt_count++] = actor->instance_addr;
        }
        for (uint32_t i = 0; rebuilt != NULL && i < dec->object_count; i++) {
            kqvm_type_id_t cls;
            if (dec->objects[i] != 0 && dec->objects[i] != actor->instance_addr &&
                kqvm_heap_object_type_at(cpu->mem, dec->objects[i], &cls) && kqvm_rtti_class_has_transient(cpu->rtti, cls)) {
                rebuilt[rebuilt_count++] = dec->objects[i];
            }
        }
        free(cpu->resume_rebuilt);
        cpu->resume_rebuilt = rebuilt_count > 0 ? rebuilt : NULL;
        cpu->resume_rebuilt_count = rebuilt_count;
        if (rebuilt_count == 0) {
            free(rebuilt);
        }
    }
    int ok = dec_ok(dec);
    if (!ok) {
        snprintf(why, why_size, "%s", dec->why);
    }
    imgd_free(im);
    pal_free(im);
    dec->img = NULL;
    dec_free(dec);
    pal_free(dec);
    return ok;
}

int kqvm_image_roundtrip_actor(kqvm_actor_t* actor, char* why, size_t why_size) {
    uint8_t* bundle = NULL;
    size_t len = 0;
    if (!img_capture_state(actor, 0, &bundle, &len, why, why_size)) {
        return 0;
    }
    (void)kqvm_actor_fresh_instance(actor);       /* the state dropped: only the image holds it */
    int ok = img_restore_state(actor, bundle, len, why, why_size);
    pal_free(bundle);
    return ok ? 1 : -1;
}

int kqvm_image_roundtrip_waiting(kqvm_actor_t* actor, char* why, size_t why_size) {
    kqvm_vm_t* vm = (kqvm_vm_t*)actor->vm;
    uint8_t op = actor->cpu.pending_wait_opcode;
    if (vm == NULL || vm->fn == NULL || vm->pc == NULL || !actor->cpu.has_pending_wait ||
        (op != KQVM_OP_ACALLW && op != KQVM_OP_ACALLWW)) {
        snprintf(why, why_size, "the actor waits on what an image in progress does not hold");
        return 0;
    }
    if (vm->finally_count > 0 || vm->parked_count > 0 || actor->cpu.nested_call_depth > 0) {
        snprintf(why, why_size, "the actor waits inside a `finally` or a nested call");
        return 0;
    }
    if (actor->hook_wait.step != 0) {
        snprintf(why, why_size, "the actor waits inside a lifecycle hook: an image in progress does not hold one");
        return 0;
    }
    kqvm_cpu_settle_lent(&actor->cpu);   /* its heap is made again: the loans taken back first */
    uint8_t* bundle = NULL;
    size_t len = 0;
    if (!img_capture_state(actor, 1, &bundle, &len, why, why_size)) {
        return 0;
    }
    /* where it goes on when its reply comes: past its call wait, in the same function */
    uint32_t after = (uint32_t)(vm->pc - vm->fn->code);
    uint8_t wait_slot = vm->wait_slot;
    (void)kqvm_actor_fresh_instance(actor);       /* the state and the frames dropped: only the image holds them */
    int ok = img_restore_state(actor, bundle, len, why, why_size);
    pal_free(bundle);
    if (ok) {
        vm->pc = vm->fn->code + after;
        vm->wait_slot = wait_slot;
    }
    return ok ? 1 : -1;
}

int kqvm_image_restore_actor(kqvm_actor_t* actor, const uint8_t* bundle, size_t len, char* why, size_t why_size) {
    return img_restore_state(actor, bundle, len, why, why_size);
}

/* `serialize.image_checkpoint(actor, image) -> bool`: the image the runtime keeps of `actor`, which
 * a restart in place makes its state again from (its constructor otherwise); an empty image
 * forgets it. The bytes are copied, not read: a wrong image is refused at the restart, which
 * then starts from the constructor. false for no actor, or out of memory. */
static int kqvm_native_serialize_image_checkpoint(kqvm_cpu_t* cpu) {
    size_t d0, d1;
    kqvm_val_t ref = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_val_t data_val = kqvm_native_read_stack(cpu, d0, &d1);
    kqvm_actor_registry_t* reg = cpu->actor_registry;
    kqvm_actor_t* actor = reg != NULL && ref.as.u64 != KQVM_ACTOR_NIL ? kqvm_actor_lookup(reg, ref.as.u64) : NULL;
    kqvm_array_view_t data;
    memset(&data, 0, sizeof data); /* read only when ok, which MSVC (C4701) cannot see */
    int ok = actor != NULL && data_val.as.u64 != 0 && kqvm_array_load(cpu, data_val.as.u64, &data);
    if (ok) {
        uint8_t* copy = NULL;
        if (data.size > 0) {
            copy = (uint8_t*)pal_alloc(data.size);
            if (copy == NULL) {
                ok = 0;
            } else {
                memcpy(copy, kqvm_mem_ptr(cpu->mem, data.elements_off), data.size);
            }
        }
        if (ok) {
            pal_mutex_lock(actor->mailbox_mutex);
            pal_free(actor->checkpoint);
            actor->checkpoint = copy;
            actor->checkpoint_len = data.size;
            pal_mutex_unlock(actor->mailbox_mutex);
        }
    }
    kqvm_native_write_stack(cpu, d0 + d1, kqvm_val_i64(KQVM_TYPE_BOOL, ok ? 1 : 0));
    return 1;
}

/* Fills every shell queued since `from`, in turn: each may queue more. */
static void imgd_drain(kqvm_decoder_t* dec, uint32_t from) {
    for (uint32_t i = from; i < dec->img->fill_count && dec_ok(dec); i++) {
        imgd_fill_t f = dec->img->fills[i];
        imgd_fill(dec, &f);
    }
}

/* Forgets what was made: the decoder goes on in another heap. */
static void imgd_forget(kqvm_decoder_t* dec) {
    struct img_dec* im = dec->img;
    im->made_count = 0;
    im->fill_count = 0;
    if (im->made_slot_cap > 0) {
        memset(im->made_slots, 0, sizeof(uint32_t) * im->made_slot_cap);
    }
}

/* A text of a message's record, `max` bytes at most (0: no bound); 0 when it is longer. */
static int imgd_message_text_at(kqvm_decoder_t* dec, uint32_t max, const uint8_t** out, uint32_t* out_len) {
    uint32_t len = kqvm_sread_u32(&dec->r);
    const uint8_t* bytes = kqvm_sread_bytes(&dec->r, len);
    if (out != NULL) {
        *out = bytes;
        *out_len = bytes != NULL ? len : 0;
    }
    return max == 0 || len <= max;
}

static int imgd_message_text(kqvm_decoder_t* dec, uint32_t max) {
    return imgd_message_text_at(dec, max, NULL, NULL);
}

/* Reads the fields of a message's record from its caller to its trace (image.md 7) and returns
 * its deadline (0 for none); its call context in `*out_ctx` (NULL for none; a reference for the
 * caller) and whether it was cancelled in `*out_cancelled`. The VM keeps the fields as they are,
 * to write them back. */
static uint64_t imgd_message_fields(kqvm_decoder_t* dec, kqvm_call_context_t** out_ctx, int* out_cancelled) {
    *out_ctx = NULL;
    kqvm_sreader_t* rd = &dec->r;
    uint8_t caller = kqvm_sread_u8(rd);
    if (dec_ok(dec) && (caller < IMG_CALLER_ACTOR || caller > IMG_CALLER_RUNTIME)) {
        dec_fail(dec, "a message whose caller has a kind no caller has");
    }
    for (int i = 0; i < 8; i++) {
        (void)imgd_message_text(dec, 0);         /* package .. user */
    }
    uint64_t deadline = 0;
    const uint8_t* p = kqvm_sread_bytes(rd, 8);
    if (p != NULL) {
        memcpy(&deadline, p, 8);
    }
    (void)imgd_message_text(dec, 0);             /* call id */
    uint8_t cancelled = kqvm_sread_u8(rd);
    uint8_t values = kqvm_sread_u8(rd);
    if (dec_ok(dec) && (cancelled > 1 || values > 8)) {
        dec_fail(dec, cancelled > 1 ? "a message whose call is neither cancelled nor not"
                                    : "a message whose context holds more than 8 values");
    }
    for (uint8_t k = 0; k < values && dec_ok(dec); k++) {
        const uint8_t *key = NULL, *value = NULL;
        uint32_t key_len = 0, value_len = 0;
        if (!imgd_message_text_at(dec, 256, &key, &key_len) || !imgd_message_text_at(dec, 256, &value, &value_len)) {
            if (dec_ok(dec)) {
                dec_fail(dec, "a message whose context holds a text longer than 256 bytes");
            }
        } else if (dec_ok(dec) && key != NULL && value != NULL) {
            kqvm_call_context_t* next =
                kqvm_call_context_with(*out_ctx, (const char*)key, key_len, (const char*)value, value_len);
            kqvm_call_context_release(*out_ctx);
            *out_ctx = next;           /* NULL: an empty key, or out of memory -- the values dropped */
        }
    }
    *out_cancelled = cancelled == 1;
    (void)imgd_message_text(dec, 0);             /* traceparent */
    (void)imgd_message_text(dec, 0);             /* tracestate */
    return deadline;
}

/* Reads the section `mailbox` and posts each message again to `actor` with its kind, but for a
 * message whose deadline has passed, dropped as one already expired when it arrived. A
 * message's record is read within its length: one shorter than its fields is truncated, and
 * the fields after those this reader knows are skipped. */
static void imgd_mailbox(kqvm_decoder_t* dec, kqvm_actor_t* actor, uint64_t cell) {
    kqvm_cpu_t* cpu = dec->cpu;
    kqvm_sreader_t* rd = &dec->r;
    struct kqvm_scheduler* dispatch = kqvm_actor_dispatch_scheduler(cpu->actor_registry, actor);
    uint32_t count = dec_count(dec, IMG_MESSAGE_MIN);
    uint64_t now_ms = pal_time_wall_ms();
    for (uint32_t i = 0; i < count && dec_ok(dec); i++) {
        uint32_t length = kqvm_sread_u32(rd);
        if (!rd->failed && length > rd->len - rd->pos) {
            rd->failed = 1;
        }
        if (!dec_ok(dec)) {
            break;
        }
        size_t section_len = rd->len;
        size_t end = rd->pos + length;
        rd->len = end;
        char* method = dec_str(dec);
        uint8_t kind = kqvm_sread_u8(rd);
        uint8_t sender = kqvm_sread_u8(rd);
        uint64_t sender_id = KQVM_ACTOR_NO_SENDER;
        int here = 0;                            /* the sender is an actor of this process */
        if (sender == IMG_V_ACTOR) {
            char* name = dec_str(dec);
            (void)kqvm_sread_u64(rd);             /* its epoch */
            unsigned long long identity = 0, id = 0;
            char tail = 0;
            if (name != NULL && sscanf(name, "local:%16llx:%llu%c", &identity, &id, &tail) == 2 &&
                (uint64_t)identity == img_process_identity()) {
                sender_id = (uint64_t)id;
                here = 1;
            } else if (name != NULL && (sender_id = kqvm_remote_bound(name)) != KQVM_ACTOR_NIL) {
                here = 1;                        /* an actor bound here to that identity */
            } else {
                sender_id = KQVM_ACTOR_NO_SENDER;
            }
            pal_free(name);
        }
        uint64_t correlation = 0;
        const uint8_t* corr_bytes = kqvm_sread_bytes(rd, 8);
        if (corr_bytes != NULL) {
            memcpy(&correlation, corr_bytes, 8);
        }
        size_t fields_at = rd->pos;
        kqvm_call_context_t* ctx = NULL;
        int cancelled = 0;
        uint64_t deadline = imgd_message_fields(dec, &ctx, &cancelled);
        const uint8_t* fields = rd->buf + fields_at;
        uint32_t fields_len = (uint32_t)(rd->pos - fields_at);
        /* The message is posted again with its kind (A.8 r. 59). In this process, with its sender
         * and the reply its caller waits for, which the new actor now owes. Read in another, its
         * sender names nothing there (until the cluster's identities): the reply it owes is
         * abandoned -- computed, and given to no one. */
        kqvm_actor_msg_kind_t msg_kind = kind == IMG_MSG_WAIT    ? KQVM_ACTOR_MSG_WAIT
                                      : kind == IMG_MSG_ASYNC ? KQVM_ACTOR_MSG_ASYNC
                                                              : KQVM_ACTOR_MSG_CALL;
        if (!here || msg_kind == KQVM_ACTOR_MSG_CALL ||
            (correlation != 0 && !kqvm_actor_registry_has_correlation(cpu->actor_registry, correlation))) {
            correlation = 0;
        }
        uint32_t n = dec_count(dec, 1);
        kqvm_val_t args[KQVM_MAX_ACTOR_MSG_ARGS];
        if (n > KQVM_MAX_ACTOR_MSG_ARGS) {
            dec_fail(dec, "a message with more arguments than a message holds");
        }
        uint32_t from = dec->img->fill_count;
        for (uint32_t k = 0; k < n && dec_ok(dec); k++) {
            args[k] = dec_map_value(dec, cell, 1, 0, 0);
        }
        imgd_drain(dec, from);
        uint64_t first_arrival = 0;
        const uint8_t* arrival_bytes = kqvm_sread_bytes(rd, 8);
        if (arrival_bytes != NULL) {
            memcpy(&first_arrival, arrival_bytes, 8);
        }
        int expired = deadline != 0 && deadline <= now_ms;
        kqvm_nested_target_t target;
        memset(&target, 0, sizeof target);       /* set by the hook whenever it is read; MSVC cannot see it (C4701) */
        if (dec_ok(dec) && (method == NULL || kqvm_nested_find_hook == NULL || !kqvm_nested_find_hook(cpu, method, &target))) {
            dec->where_type = method;
            dec->where_field = NULL;
            dec_fail(dec, "a message to a method this class has not here");
        }
        if (dec_ok(dec) && !expired) {
            for (uint32_t k = 0; k < n; k++) {
                args[k] = kqvm_value_transfer_wrap(cpu, args[k]);
            }
            if (correlation != 0) {
                kqvm_actor_registry_set_reply_target(cpu->actor_registry, correlation, actor->id);
            }
            /* its context again; a token of its own for a call a future waits for here (its `cancel()`
             * reaches it), cancelled as the image says */
            kqvm_cancel_token_t* token = NULL;
            if (cancelled || correlation != 0) {
                token = kqvm_cancel_token_new(NULL, correlation);
                if (token != NULL && cancelled) {
                    (void)kqvm_cancel_token_cancel(token);
                }
            }
            kqvm_actor_mailbox_post_recorded_and_schedule(dispatch, actor, target.fnref, n > 0 ? args : NULL, n,
                                                        sender_id, msg_kind, correlation, 0, first_arrival, fields,
                                                        fields_len, 0, ctx, token);
            ctx = NULL;
        }
        kqvm_call_context_release(ctx);          /* a message not posted again: its context dropped */
        if (dec_ok(dec)) {
            rd->pos = end;                       /* past the fields a later version adds */
        }
        rd->len = section_len;
        if (dec->failed) {
            dec->where_type = NULL;              /* the name is freed below */
        }
        pal_free(method);
    }
}

/* Reads the section `timers` and arms each again, due when it was due. */
static void imgd_timers(kqvm_decoder_t* dec, kqvm_actor_registry_t* reg, uint64_t actor_id) {
    kqvm_sreader_t* rd = &dec->r;
    uint32_t count = dec_count(dec, 21);
    uint64_t wall_ms = kqvm_clock_wall_ns() / 1000000ULL;
    for (uint32_t i = 0; i < count && dec_ok(dec); i++) {
        uint32_t len = kqvm_sread_u32(rd);
        const uint8_t* name = kqvm_sread_bytes(rd, len);
        uint8_t periodic = kqvm_sread_u8(rd);
        uint64_t interval = 0, due = 0;
        const uint8_t* p = kqvm_sread_bytes(rd, 8);
        if (p != NULL) memcpy(&interval, p, 8);
        p = kqvm_sread_bytes(rd, 8);
        if (p != NULL) memcpy(&due, p, 8);
        if (dec_ok(dec) && reg->timers != NULL) {
            /* a deadline gone by while the actor slept fires once, at once, on its own grid */
            if (due > wall_ms) {
                kqvm_timer_manager_schedule_delayed(reg->timers, actor_id, name, len, interval, periodic, due - wall_ms);
            } else {
                kqvm_timer_manager_schedule_late(reg->timers, actor_id, name, len, interval, periodic, wall_ms - due);
            }
        }
    }
}

/* `__image_spawn<T>(bundle: array<uint8>, probe: array<T, 0>) -> T`: an actor of class `T` made
 * from an image: its state filled before anything runs it -- no field initialiser, no `init`,
 * no `onStart` --, its messages posted again, oldest first, and its timers armed again. Throws a
 * SerializeException saying what is wrong, and where. */
/* The actor a name of the form `local:<process>:<id>` designates in this process -- or one bound
 * here to that identity --, KQVM_ACTOR_NO_SENDER when it names none here. */
static uint64_t img_sender_here(const char* name) {
    unsigned long long identity = 0, id = 0;
    char tail = 0;
    if (sscanf(name, "local:%16llx:%llu%c", &identity, &id, &tail) == 2 && (uint64_t)identity == img_process_identity()) {
        return (uint64_t)id;
    }
    uint64_t bound = kqvm_remote_bound(name);
    return bound != KQVM_ACTOR_NIL ? bound : KQVM_ACTOR_NO_SENDER;
}

/* ---- What a root reaches --------------------------------------------------------------------
 *
 * The records a root reaches, by its references: its class's type, the types it lists, its state,
 * its sections (the messages' values, the stack's frames), and from each record what its values
 * name -- the type of an object, the values of its fields, the elements of an array and the
 * entries of a map with their chunks, a long string. Read as a reading reads them, in the same
 * shapes, but nothing is made: each hash met is noted, a record not walked yet is queued, and the
 * first one the bundle lacks is kept (A.8 r. 53, r. 54).
 */

static void imgd_reach_note(kqvm_decoder_t* dec, const uint8_t* hash) {
    struct img_dec* im = dec->img;
    int added = 0;
    if (img_set_slot(im->reach, hash, &added) == NULL) {
        dec_fail(dec, "out of memory");
        return;
    }
    if (!added) {
        return;
    }
    uint32_t r = imgd_find(dec, hash);
    if (r == IMG_NONE) {
        if (!im->has_missing) {
            memcpy(im->missing, hash, IMG_HASH);
            im->has_missing = 1;
        }
        return;
    }
    if (im->reach_count == im->reach_cap) {
        uint32_t cap = im->reach_cap > 0 ? im->reach_cap * 2u : 64u;
        uint32_t* grown = (uint32_t*)pal_alloc(sizeof(uint32_t) * cap);
        if (grown == NULL) {
            dec_fail(dec, "out of memory");
            return;
        }
        if (im->reach_count > 0) {
            memcpy(grown, im->reach_queue, sizeof(uint32_t) * im->reach_count);
        }
        pal_free(im->reach_queue);
        im->reach_queue = grown;
        im->reach_cap = cap;
    }
    im->reach_queue[im->reach_count++] = r;
}

/* The elements of an array record's content, the reader at its start: what they name noted. */
static void imgd_reach_array(kqvm_decoder_t* dec) {
    uint32_t elem = dec_shape(dec, 1);
    kqvm_sread_u32(&dec->r);                       /* its fixed size */
    uint64_t count = 0;
    const uint8_t* cb = kqvm_sread_bytes(&dec->r, 8);
    if (cb != NULL) {
        memcpy(&count, cb, 8);
    }
    uint32_t chunks = kqvm_sread_u32(&dec->r);
    uint32_t per = chunks > 0 ? kqvm_sread_u32(&dec->r) : 0;
    if (!dec_ok(dec) || count > 0xFFFFFFFFu || (chunks > 0 && (per == 0 || (uint64_t)chunks * per < count))) {
        if (dec_ok(dec)) dec_fail(dec, "a corrupt array");
        return;
    }
    uint64_t i = 0;
    for (uint32_t c = 0; dec_ok(dec); c++) {
        uint64_t upto = chunks == 0 ? count : (c * (uint64_t)per + per < count ? c * (uint64_t)per + per : count);
        kqvm_sreader_t was;
        memset(&was, 0, sizeof was);
        int moved = 0;
        if (chunks > 0) {
            if (c == chunks) {
                break;
            }
            uint32_t off, len;
            if (!imgd_chunk(dec, IMG_K_CHUNK, &off, &len)) {
                return;
            }
            was = imgd_seek(dec, off, len);
            moved = 1;
        }
        for (; i < upto && dec_ok(dec); i++) {
            dec_value(dec, elem, 0, 0, 1);
        }
        if (moved) {
            imgd_back(dec, was);
        }
        if (chunks == 0) {
            break;
        }
    }
}

/* The entries of a map record's content, the reader at its start: what they name noted. */
static void imgd_reach_map(kqvm_decoder_t* dec) {
    uint64_t count = 0;
    const uint8_t* cb = kqvm_sread_bytes(&dec->r, 8);
    if (cb != NULL) {
        memcpy(&count, cb, 8);
    }
    uint32_t chunks = kqvm_sread_u32(&dec->r);
    uint32_t per = chunks > 0 ? kqvm_sread_u32(&dec->r) : 0;
    if (!dec_ok(dec) || count > 0xFFFFFFFFu || (chunks > 0 && (per == 0 || (uint64_t)chunks * per < count))) {
        if (dec_ok(dec)) dec_fail(dec, "a corrupt map");
        return;
    }
    uint64_t i = 0;
    for (uint32_t c = 0; dec_ok(dec); c++) {
        uint64_t upto = chunks == 0 ? count : (c * (uint64_t)per + per < count ? c * (uint64_t)per + per : count);
        kqvm_sreader_t was;
        memset(&was, 0, sizeof was);
        int moved = 0;
        if (chunks > 0) {
            if (c == chunks) {
                break;
            }
            uint32_t off, len;
            if (!imgd_chunk(dec, IMG_K_ENTRIES, &off, &len)) {
                return;
            }
            was = imgd_seek(dec, off, len);
            moved = 1;
        }
        for (; i < upto && dec_ok(dec); i++) {
            (void)dec_map_value(dec, 0, 0, 0, 0);    /* its key, read and dropped */
            (void)dec_map_value(dec, 0, 0, 0, 0);    /* its value */
        }
        if (moved) {
            imgd_back(dec, was);
        }
        if (chunks == 0) {
            break;
        }
    }
}

/* One object, array or map of a record (a member of a group, or the record itself). */
static void imgd_reach_content(kqvm_decoder_t* dec, uint32_t r, uint32_t member) {
    uint8_t kind, flags;
    uint32_t off, len;
    if (!imgd_content(dec, r, member, &kind, &flags, &off, &len)) {
        return;
    }
    kqvm_sreader_t was = imgd_seek(dec, off, len);
    if (kind == IMG_K_OBJECT) {
        const uint8_t* type_hash = kqvm_sread_bytes(&dec->r, IMG_HASH);
        uint32_t t = IMG_NONE;
        if (type_hash != NULL) {
            imgd_reach_note(dec, type_hash);
            uint32_t tr = imgd_find(dec, type_hash);
            for (uint32_t k = 0; tr != IMG_NONE && k < dec->type_count; k++) {
                if (dec->img->type_recs[k] == tr) {
                    t = k;
                    break;
                }
            }
        }
        if (dec_ok(dec) && (t == IMG_NONE || dec->types[t].kind != SZ_CLASS)) {
            dec_fail(dec, "an object of no class of the image");
        }
        if (dec_ok(dec)) {
            dec_fields(dec, t, 0, 0);
        }
    } else if (kind == IMG_K_ARRAY) {
        imgd_reach_array(dec);
    } else if (kind == IMG_K_MAP) {
        imgd_reach_map(dec);
    }
    /* a type, a long string: nothing named; a chunk or a map's entries: read with their array or
     * map, whose shapes they need */
    imgd_back(dec, was);
}

/* A record reached: its content, each member's for a group. */
static void imgd_reach_record(kqvm_decoder_t* dec, uint32_t r) {
    imgd_rec_t* rec = &dec->img->recs[r];
    if (rec->len < 6) {
        dec_fail(dec, "a corrupt image");
        return;
    }
    uint8_t kind = dec->copy[rec->off];
    if (kind == IMG_K_GROUP) {
        if (!imgd_members(dec, rec)) {
            return;
        }
        for (uint32_t m = 0; m < rec->member_count && dec_ok(dec); m++) {
            dec->img->group = r;
            imgd_reach_content(dec, r, m);
            dec->img->group = IMG_NONE;
        }
    } else if (kind == 9) {
        /* an image in progress's stack: each frame's live values, by their shapes */
        kqvm_sreader_t was = imgd_seek(dec, rec->off + 6, rec->len - 6);
        uint32_t frames = dec_count(dec, 4 * 6);
        for (uint32_t i = 0; i < frames && dec_ok(dec); i++) {
            pal_free(dec_str(dec));               /* its package */
            pal_free(dec_str(dec));               /* its function */
            kqvm_sread_bytes(&dec->r, 12);         /* word, base, return slot */
            uint32_t size = kqvm_sread_u32(&dec->r);
            for (uint32_t k = 0; k < size && dec_ok(dec); k++) {
                uint8_t c = kqvm_sread_u8(&dec->r);
                if (c == IMG_SLOT_NUMBER) {
                    kqvm_sread_bytes(&dec->r, 12);
                } else if (c == IMG_SLOT_VALUE) {
                    kqvm_sread_u32(&dec->r);       /* the slot's tag */
                    (void)dec_map_value(dec, 0, 0, 0, 0);
                } else if (c != IMG_SLOT_EMPTY && c != IMG_SLOT_CONTINUED) {
                    dec_fail(dec, "a slot of an unknown kind");
                }
            }
        }
        imgd_back(dec, was);
    } else {
        imgd_reach_content(dec, r, IMG_NONE);
    }
}

/* The messages of a root's section `mailbox`, the reader at its start: their values. */
static void imgd_reach_mailbox(kqvm_decoder_t* dec) {
    kqvm_sreader_t* rd = &dec->r;
    uint32_t count = dec_count(dec, IMG_MESSAGE_MIN);
    for (uint32_t i = 0; i < count && dec_ok(dec); i++) {
        uint32_t length = kqvm_sread_u32(rd);
        if (!rd->failed && length > rd->len - rd->pos) {
            rd->failed = 1;
        }
        if (!dec_ok(dec)) {
            break;
        }
        size_t section_len = rd->len;
        size_t end = rd->pos + length;
        rd->len = end;
        pal_free(dec_str(dec));                   /* its method */
        kqvm_sread_u8(rd);                         /* its kind */
        if (kqvm_sread_u8(rd) == IMG_V_ACTOR) {
            pal_free(dec_str(dec));               /* its sender */
            kqvm_sread_u64(rd);
        }
        kqvm_sread_u64(rd);                        /* its correlation */
        kqvm_call_context_t* ctx = NULL;
        int cancelled = 0;
        (void)imgd_message_fields(dec, &ctx, &cancelled);
        kqvm_call_context_release(ctx);
        uint32_t n = dec_count(dec, 1);
        for (uint32_t k = 0; k < n && dec_ok(dec); k++) {
            (void)dec_map_value(dec, 0, 0, 0, 0);
        }
        if (dec_ok(dec)) {
            rd->pos = end;
        }
        rd->len = section_len;
    }
}

/* Every record the root `root` reaches noted in a reach set (allocated here), each walked once;
 * the first hash the bundle lacks in im->missing. 0 when the bundle cannot be read. */
static int imgd_reach(kqvm_decoder_t* dec, uint32_t root) {
    struct img_dec* im = dec->img;
    im->reach = (img_set_t*)pal_alloc(sizeof(img_set_t));
    if (im->reach == NULL) {
        dec_fail(dec, "out of memory");
        return 0;
    }
    memset(im->reach, 0, sizeof(img_set_t));
    imgd_rec_t* rec = &im->recs[root];
    kqvm_sreader_t* rd = &dec->r;
    kqvm_sreader_t was = imgd_seek(dec, rec->off, rec->len);
    uint32_t magic = kqvm_sread_u32(rd);
    uint32_t version = kqvm_sread_u32(rd);
    if (!dec_ok(dec) || magic != KQVM_NAMES_IMAGE_MAGIC || version != IMG_ROOT_VERSION) {
        dec_fail(dec, "not an image of this version");
    } else {
        imgd_root_head(dec, 0, NULL);
        kqvm_sread_u8(rd);                         /* at rest or in progress */
        const uint8_t* class_hash = kqvm_sread_bytes(rd, IMG_HASH);
        if (class_hash != NULL) {
            imgd_reach_note(dec, class_hash);
        }
        uint8_t tag = kqvm_sread_u8(rd);
        const uint8_t* state = kqvm_sread_bytes(rd, IMG_HASH);
        if (tag == IMG_V_GROUP_MEMBER) {
            kqvm_sread_u32(rd);
        }
        if (dec_ok(dec) && (tag != IMG_V_REF && tag != IMG_V_GROUP_MEMBER)) {
            dec_fail(dec, "an image whose state is no object");
        } else if (state != NULL) {
            imgd_reach_note(dec, state);
        }
        uint32_t types = dec_count(dec, IMG_HASH);
        for (uint32_t i = 0; i < types && dec_ok(dec); i++) {
            const uint8_t* h = kqvm_sread_bytes(rd, IMG_HASH);
            if (h != NULL) {
                imgd_reach_note(dec, h);
            }
        }
        uint32_t sections = dec_count(dec, 8);
        for (uint32_t i = 0; i < sections && dec_ok(dec); i++) {
            char* name = dec_str(dec);
            uint32_t len = kqvm_sread_u32(rd);
            uint32_t at = rec->off + (uint32_t)rd->pos;
            kqvm_sread_bytes(rd, len);
            if (dec_ok(dec) && name != NULL && strcmp(name, "mailbox") == 0) {
                kqvm_sreader_t back = imgd_seek(dec, at, len);
                imgd_reach_mailbox(dec);
                imgd_back(dec, back);
            } else if (dec_ok(dec) && name != NULL && strcmp(name, "stack") == 0 && len == 1 + IMG_HASH &&
                       dec->copy[at] == IMG_V_REF) {
                imgd_reach_note(dec, dec->copy + at + 1);
            }
            pal_free(name);                       /* the timers, and a section unknown here, name no record */
        }
    }
    imgd_back(dec, was);
    for (uint32_t i = 0; i < im->reach_count && dec_ok(dec); i++) {
        imgd_reach_record(dec, im->reach_queue[i]);
    }
    return dec_ok(dec);
}

/* The hash `h` as 32 hex digits, into `out` (33 bytes). */
static void img_hash_hex(const uint8_t* h, char* out) {
    static const char digits[] = "0123456789abcdef";
    for (int i = 0; i < IMG_HASH; i++) {
        out[2 * i] = digits[h[i] >> 4];
        out[2 * i + 1] = digits[h[i] & 15];
    }
    out[2 * IMG_HASH] = '\0';
}

/* A decoder over a copy of `bundle` (taken by the decoder, which frees it), its records indexed;
 * the root's index in `*root`. NULL, with why in `why`, when it is no bundle. */
static kqvm_decoder_t* img_reach_open(kqvm_cpu_t* cpu, uint8_t* bundle, uint32_t len, uint32_t* root, char* why,
                                     size_t why_cap) {
    kqvm_decoder_t* dec = (kqvm_decoder_t*)pal_alloc(sizeof(kqvm_decoder_t));
    struct img_dec* im = (struct img_dec*)pal_alloc(sizeof(struct img_dec));
    if (dec == NULL || im == NULL) {
        pal_free(dec);
        pal_free(im);
        pal_free(bundle);
        snprintf(why, why_cap, "out of memory");
        return NULL;
    }
    memset(dec, 0, sizeof(*dec));
    memset(im, 0, sizeof(*im));
    im->group = IMG_NONE;
    dec->cpu = cpu;
    dec->caller = cpu;   /* its message's deadline, tested as it walks */
    dec->img = im;
    dec->copy = bundle;
    dec->r.buf = bundle;
    dec->r.len = len;
    *root = imgd_index(dec);
    if (!dec_ok(dec)) {
        snprintf(why, why_cap, "%s", dec->why[0] != '\0' ? dec->why : "not an image");
    }
    return dec;
}

static void img_reach_close(kqvm_decoder_t* dec) {
    imgd_free(dec->img);
    pal_free(dec->img);
    dec->img = NULL;
    dec_free(dec);
    pal_free(dec);
}

typedef struct {
    struct img_dec* im;
    const uint8_t* bundle;
    const uint8_t* root;
    kqvm_sbuf_t* out;
    img_set_t* written;        /* the hashes written already: a record of both bundles once */
    uint32_t count;
    int hashes_only;           /* `__image_reached`: the hashes alone */
} img_emit_t;

/* Writes a record of a bundle when the root reaches it (and it is not the root, nor written). */
static int img_emit_reached(void* arg, const uint8_t* hash, uint32_t len) {
    img_emit_t* e = (img_emit_t*)arg;
    if (memcmp(hash, e->root, IMG_HASH) == 0) {
        return 1;
    }
    int added = 0;
    uint32_t* in_reach = img_set_slot(e->im->reach, hash, &added);
    if (in_reach == NULL) {
        return 0;
    }
    if (added) {
        return 1;                                 /* not reached: a lookup only */
    }
    uint32_t* seen = img_set_slot(e->written, hash, &added);
    if (seen == NULL) {
        return 0;
    }
    if (!added) {
        return 1;
    }
    if (e->hashes_only) {
        kqvm_sbuf_bytes(e->out, hash, IMG_HASH);
    } else {
        kqvm_sbuf_bytes(e->out, hash, IMG_HASH + 4u + len);
    }
    e->count++;
    return !e->out->failed;
}

/* `__image_reached(bundle: array<uint8, 0>) -> array<uint8, 0>`: the hashes of the records its
 * root reaches, 16 bytes each, in the bundle's order, the root aside -- what a store keeps for
 * this image. Throws a SerializeException for bytes that are no bundle, or a root that reaches a
 * record the bundle lacks (named by its hash). */
static int kqvm_native_serialize_image_reached(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t bundle_val = kqvm_native_read_stack(cpu, 0, &d0);
    uint32_t len = 0;
    uint8_t* bundle = img_copy_array(cpu, bundle_val, &len);
    char why[256];
    why[0] = '\0';
    if (bundle == NULL || img_bundle_root(bundle, len) == NULL) {
        pal_free(bundle);
        static const char no[] = "not an image";
        return sz_throw(cpu, no, sizeof no - 1);
    }
    uint32_t root = IMG_NONE;
    kqvm_decoder_t* dec = img_reach_open(cpu, bundle, len, &root, why, sizeof why);
    kqvm_sbuf_t out;
    kqvm_sbuf_init(&out);
    img_set_t written;
    memset(&written, 0, sizeof(written));
    if (dec != NULL && why[0] == '\0') {
        if (!imgd_reach(dec, root)) {
            snprintf(why, sizeof why, "%s", dec->why[0] != '\0' ? dec->why : "not an image");
        } else if (dec->img->has_missing) {
            char hex[2 * IMG_HASH + 1];
            img_hash_hex(dec->img->missing, hex);
            snprintf(why, sizeof why, "the image lacks a record its root reaches: %s", hex);
        } else {
            img_emit_t e = { dec->img, bundle, img_bundle_root(bundle, len), &out, &written, 0, 1 };
            if (!img_bundle_each(bundle, len - IMG_HASH, img_emit_reached, &e) || out.failed) {
                snprintf(why, sizeof why, "out of memory");
            }
        }
    }
    int done;
    if (why[0] != '\0') {
        done = sz_throw(cpu, why, strlen(why));
    } else {
        done = img_return_bytes(cpu, d0, out.buf, (uint32_t)out.len);
    }
    if (dec != NULL) {
        img_reach_close(dec);                     /* frees the bundle's copy */
    }
    img_set_free(&written);
    kqvm_sbuf_free(&out);
    return done;
}

typedef struct {
    kqvm_sbuf_t* out;
    uint32_t count;
    const uint8_t* skip_root;  /* the stored bundle's root: not part of the merge */
} img_concat_t;

static int img_concat_record(void* arg, const uint8_t* hash, uint32_t len) {
    img_concat_t* c = (img_concat_t*)arg;
    if (c->skip_root != NULL && memcmp(hash, c->skip_root, IMG_HASH) == 0) {
        return 1;
    }
    kqvm_sbuf_bytes(c->out, hash, IMG_HASH + 4u + len);
    c->count++;
    return !c->out->failed;
}

/* `__image_merge(stored: array<uint8, 0>, partial: array<uint8, 0>) -> array<uint8, 0>`: the whole
 * image a reader is given -- the root of `partial`, and of both bundles the records it reaches,
 * the stored ones first (a record names only records sealed before it), then the root. Throws a
 * SerializeException for bytes that are no bundle, or a root that reaches a record neither holds
 * (named by its hash): an image missing a record is never read (A.8 r. 53). */
static int kqvm_native_serialize_image_merge(kqvm_cpu_t* cpu) {
    size_t d0, d1;
    kqvm_val_t stored_val = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_val_t partial_val = kqvm_native_read_stack(cpu, d0, &d1);
    uint32_t slen = 0, plen = 0;
    uint8_t* stored = img_copy_array(cpu, stored_val, &slen);
    uint8_t* partial = img_copy_array(cpu, partial_val, &plen);
    char why[256];
    why[0] = '\0';
    const uint8_t* sroot = stored != NULL ? img_bundle_root(stored, slen) : NULL;
    const uint8_t* proot = partial != NULL ? img_bundle_root(partial, plen) : NULL;
    /* both bundles' records in one, the partial one's root last, to walk what that root reaches */
    kqvm_sbuf_t both;
    kqvm_sbuf_init(&both);
    uint32_t root = IMG_NONE;
    kqvm_decoder_t* dec = NULL;
    if (sroot == NULL || proot == NULL) {
        snprintf(why, sizeof why, "not an image");
    } else {
        kqvm_sbuf_u32(&both, 0);
        img_concat_t c = { &both, 0, sroot };
        img_concat_t p = { &both, 0, NULL };
        if (!img_bundle_each(stored, slen - IMG_HASH, img_concat_record, &c) ||
            !img_bundle_each(partial, plen - IMG_HASH, img_concat_record, &p)) {
            snprintf(why, sizeof why, "not an image");
        } else {
            kqvm_sbuf_bytes(&both, proot, IMG_HASH);
            uint32_t n = c.count + p.count;
            if (!both.failed) {
                memcpy(both.buf, &n, 4);
            }
            uint8_t* copy = both.failed ? NULL : (uint8_t*)pal_alloc(both.len > 0 ? both.len : 1);
            if (copy == NULL) {
                snprintf(why, sizeof why, "out of memory");
            } else {
                memcpy(copy, both.buf, both.len);
                dec = img_reach_open(cpu, copy, (uint32_t)both.len, &root, why, sizeof why);
            }
        }
    }
    kqvm_sbuf_t out;
    kqvm_sbuf_init(&out);
    img_set_t written;
    memset(&written, 0, sizeof(written));
    if (dec != NULL && why[0] == '\0') {
        if (!imgd_reach(dec, root)) {
            snprintf(why, sizeof why, "%s", dec->why[0] != '\0' ? dec->why : "not an image");
        } else if (dec->img->has_missing) {
            char hex[2 * IMG_HASH + 1];
            img_hash_hex(dec->img->missing, hex);
            snprintf(why, sizeof why, "the image lacks a record its root reaches: %s", hex);
        } else {
            kqvm_sbuf_u32(&out, 0);
            img_emit_t e = { dec->img, stored, proot, &out, &written, 0, 0 };
            int ok = img_bundle_each(stored, slen - IMG_HASH, img_emit_reached, &e);
            e.bundle = partial;
            ok = ok && img_bundle_each(partial, plen - IMG_HASH, img_emit_reached, &e);
            /* then the root, as the partial bundle holds it */
            kqvm_sreader_t r;
            r.buf = partial;
            r.len = plen - IMG_HASH;
            r.pos = 0;
            r.failed = 0;
            uint32_t count = kqvm_sread_u32(&r);
            for (uint32_t i = 0; i < count && !r.failed && ok; i++) {
                const uint8_t* h = kqvm_sread_bytes(&r, IMG_HASH);
                uint32_t rl = kqvm_sread_u32(&r);
                kqvm_sread_bytes(&r, rl);
                if (!r.failed && memcmp(h, proot, IMG_HASH) == 0) {
                    kqvm_sbuf_bytes(&out, h, IMG_HASH + 4u + rl);
                    e.count++;
                }
            }
            kqvm_sbuf_bytes(&out, proot, IMG_HASH);
            if (!ok || out.failed) {
                snprintf(why, sizeof why, "out of memory");
            } else {
                memcpy(out.buf, &e.count, 4);
            }
        }
    }
    int done;
    if (why[0] != '\0') {
        done = sz_throw(cpu, why, strlen(why));
    } else {
        done = img_return_bytes(cpu, d0 + d1, out.buf, (uint32_t)out.len);
    }
    if (dec != NULL) {
        img_reach_close(dec);
    }
    img_set_free(&written);
    kqvm_sbuf_free(&out);
    kqvm_sbuf_free(&both);
    pal_free(stored);
    pal_free(partial);
    return done;
}

/* A composite value of a frame, laid into its slots once the objects it reaches are made. */
typedef struct {
    uint32_t slot;
    kqvm_type_id_t type;
    uint64_t box;
} imgd_composite_t;

/* The stack record `r` (kind 9) of an image in progress, made again on the idle VM of `actor`
 * (image.md 6): each frame's function found by its compiled name, its slots written where the
 * frame was in the stack -- a number as it was, a value of the heap made in the actor's heap --,
 * the frames laid (kqvm_vm_lay_frames), and the reply the message owes kept for its resume. A
 * frame of another function or size than the binary's is refused: the image is of another one.
 * `in_place`: the actor is the one captured, still parked on its wait -- its reply and the
 * reply it owes are its own already, and are left as they are. */
static void imgd_stack(kqvm_decoder_t* dec, kqvm_actor_t* actor, uint32_t r, int in_place) {
    struct img_dec* im = dec->img;
    kqvm_vm_t* vm = (kqvm_vm_t*)actor->vm;
    kqvm_cpu_t* acpu = &actor->cpu;
    imgd_rec_t* rec = &im->recs[r];
    kqvm_sreader_t was = imgd_seek(dec, rec->off, rec->len);
    kqvm_sreader_t* rd = &dec->r;
    uint8_t kind = kqvm_sread_u8(rd);
    kqvm_sread_u8(rd);                             /* its flags */
    kqvm_sread_bytes(rd, 4);                       /* its rank */
    if (dec_ok(dec) && kind != 9) {
        dec_fail(dec, "a stack that is no stack record");
    }
    uint32_t count = dec_count(dec, 4 * 6);
    kqvm_vm_resume_frame_t* frames =
        (kqvm_vm_resume_frame_t*)pal_alloc(sizeof(kqvm_vm_resume_frame_t) * (count > 0 ? count : 1));
    uint32_t composite_cap = 8, composite_count = 0;
    imgd_composite_t* composites = (imgd_composite_t*)pal_alloc(sizeof(imgd_composite_t) * composite_cap);
    uint64_t cell = vm != NULL ? kqvm_cpu_heap_alloc(acpu, KQVM_TYPE_UINT64, 8) : 0;
    if (frames == NULL || composites == NULL || cell == 0) {
        dec_fail(dec, vm == NULL ? "the actor has no VM to resume on" : "out of memory");
    }
    uint32_t from = im->fill_count;
    for (uint32_t i = 0; i < count && dec_ok(dec); i++) {
        pal_free(dec_str(dec));                   /* its package */
        char* name = dec_str(dec);
        uint32_t word = kqvm_sread_u32(rd);
        uint32_t base = kqvm_sread_u32(rd);
        uint32_t ret_slot = kqvm_sread_u32(rd);
        uint32_t size = kqvm_sread_u32(rd);
        const kqvm_fn_t* fn = dec_ok(dec) && name != NULL ? kqvm_vm_function_named(vm, name) : NULL;
        if (dec_ok(dec) && fn == NULL) {
            char what[320];
            snprintf(what, sizeof what, "a frame of %s, a function the binary does not have", name != NULL ? name : "?");
            dec_fail(dec, what);
        } else if (dec_ok(dec) && (size != fn->frame_size || (size_t)base + size > vm->stack_slots || base == 0)) {
            dec_fail(dec, "a frame that does not fit its function or the actor's stack");
        }
        pal_free(name);
        if (!dec_ok(dec)) {
            break;
        }
        frames[i].fn = fn;
        frames[i].word = word;
        frames[i].base = base;
        frames[i].ret_slot = ret_slot;
        kqvm_slot_t* slots = vm->stack + base;
        for (uint32_t k = 0; k < size && dec_ok(dec); k++) {
            uint8_t c = kqvm_sread_u8(rd);
            kqvm_slot_t* d = &slots[k];
            if (c == IMG_SLOT_EMPTY) {
                d->tag = KQVM_SLOT_EMPTY; d->aux = 0; d->v.u = 0;
            } else if (c == IMG_SLOT_NUMBER) {
                uint32_t tag = kqvm_sread_u32(rd);
                uint64_t bytes = kqvm_sread_u64(rd);
                d->tag = tag; d->aux = 0; d->v.u = bytes;
            } else if (c == IMG_SLOT_CONTINUED) {
                /* written with the composite the slots before it begin */
            } else if (c == IMG_SLOT_VALUE) {
                uint32_t tag = kqvm_sread_u32(rd);
                kqvm_val_t v = dec_map_value(dec, cell, 1, 0, 0);
                if (!dec_ok(dec)) {
                    break;
                }
                const kqvm_type_desc_t* vd = v.tag >= KQVM_USER_TYPE_ID_START ? kqvm_rtti_get(acpu->rtti, v.tag) : NULL;
                /* a struct or a tuple comes in a box of its own: by its type, or a pointer to it */
                kqvm_type_id_t held = vd != NULL && vd->kind == KQVM_TDK_POINTER ? vd->element_type_id
                                     : vd != NULL                            ? v.tag
                                                                             : 0;
                if (held != 0 && kqvm_rtti_is_value_composite(acpu->rtti, held)) {
                    if (composite_count == composite_cap) {
                        imgd_composite_t* grown = (imgd_composite_t*)pal_alloc(sizeof(imgd_composite_t) * composite_cap * 2u);
                        if (grown == NULL) {
                            dec_fail(dec, "out of memory");
                            break;
                        }
                        memcpy(grown, composites, sizeof(imgd_composite_t) * composite_count);
                        pal_free(composites);
                        composites = grown;
                        composite_cap *= 2u;
                    }
                    composites[composite_count].slot = (uint32_t)(d - vm->stack);
                    composites[composite_count].type = held;
                    composites[composite_count].box = v.as.u64;
                    composite_count++;
                } else {
                    d->tag = tag; d->aux = 0; d->v.u = v.as.u64;
                }
            } else {
                dec_fail(dec, "a slot of an unknown kind");
            }
        }
    }
    imgd_drain(dec, from);
    for (uint32_t i = 0; i < composite_count && dec_ok(dec); i++) {
        if (!kqvm_vm_composite_to_slots(vm, vm->stack + composites[i].slot, composites[i].type,
                                       kqvm_mem_ptr(acpu->mem, composites[i].box))) {
            dec_fail(dec, "a value of a frame that does not fit its slots");
        }
    }
    /* the wait, then the reply the message owes */
    uint8_t opcode = kqvm_sread_u8(rd);
    kqvm_sread_u32(rd);                            /* the slot the reply goes to: the wait run again names it */
    kqvm_sread_u64(rd);                            /* the correlation of the reply awaited: a new call has its own */
    uint8_t due = kqvm_sread_u8(rd);
    if (!in_place) {
        acpu->resume_expects_reply = 0;
        acpu->resume_correlation = 0;
        acpu->resume_sender = KQVM_ACTOR_NO_SENDER;
    }
    if (dec_ok(dec) && due) {
        char* caller = dec_str(dec);
        uint64_t correlation = kqvm_sread_u64(rd);
        /* the caller is in this process: the new actor owes it the reply; in another, it names
         * nothing here (until the cluster's identities), and the reply is given to no one */
        uint64_t sender = caller != NULL ? img_sender_here(caller) : KQVM_ACTOR_NO_SENDER;
        pal_free(caller);
        kqvm_actor_registry_t* reg = dec->cpu->actor_registry;
        if (dec_ok(dec) && !in_place && sender != KQVM_ACTOR_NO_SENDER && correlation != 0 &&
            kqvm_actor_registry_has_correlation(reg, correlation)) {
            acpu->resume_expects_reply = 1;
            acpu->resume_correlation = correlation;
            acpu->resume_sender = sender;
            kqvm_actor_registry_set_reply_target(reg, correlation, actor->id);
        }
    }
    if (dec_ok(dec) && opcode != KQVM_OP_ACALLW && opcode != KQVM_OP_ACALLWW) {
        dec_fail(dec, "a stack parked on what an image in progress does not resume");
    }
    if (dec_ok(dec)) {
        const char* why = kqvm_vm_lay_frames(vm, frames, count);
        if (why != NULL) {
            char what[200];
            snprintf(what, sizeof what, "the frames of the image cannot be laid: %s", why);
            dec_fail(dec, what);
        }
    }
    pal_free(frames);
    pal_free(composites);
    imgd_back(dec, was);
}

static int kqvm_native_serialize_image_spawn(kqvm_cpu_t* cpu) {
    size_t d0, d1;
    kqvm_val_t data_val = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_val_t probe_val = kqvm_native_read_stack(cpu, d0, &d1);
    size_t delta = d0 + d1;
    const kqvm_type_desc_t* probe = kqvm_rtti_get(cpu->rtti, probe_val.tag);
    kqvm_type_id_t target = probe != NULL ? probe->element_type_id : 0;
    const kqvm_type_desc_t* td = target >= KQVM_USER_TYPE_ID_START ? kqvm_rtti_get_true(cpu->rtti, target) : NULL;
    kqvm_array_view_t data;
    if (td == NULL || td->kind != KQVM_TDK_CLASS || !td->is_actor || data_val.as.u64 == 0 ||
        !kqvm_array_load(cpu, data_val.as.u64, &data)) {
        static const char why[] = "no image of an actor";
        return sz_throw(cpu, why, sizeof why - 1);
    }
    kqvm_decoder_t* dec = (kqvm_decoder_t*)pal_alloc(sizeof(kqvm_decoder_t));
    struct img_dec* im = (struct img_dec*)pal_alloc(sizeof(struct img_dec));
    uint8_t* copy = (uint8_t*)pal_alloc(data.size > 0 ? data.size : 1);
    if (dec == NULL || im == NULL || copy == NULL) {
        pal_free(dec);
        pal_free(im);
        pal_free(copy);
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    memset(dec, 0, sizeof(*dec));
    memset(im, 0, sizeof(*im));
    im->group = IMG_NONE;
    memcpy(copy, kqvm_mem_ptr(cpu->mem, data.elements_off), data.size);
    dec->cpu = cpu;
    dec->caller = cpu;   /* its message's deadline, tested as it walks */
    dec->img = im;
    dec->copy = copy;
    dec->r.buf = copy;
    dec->r.len = data.size;

    /* the root: the state's reference, then the types, then the sections */
    uint32_t root = imgd_index(dec);
    uint32_t state_rec = IMG_NONE, state_member = IMG_NONE;
    uint32_t mailbox_off = 0, mailbox_len = 0, timers_off = 0, timers_len = 0, stack_off = 0, stack_len = 0;
    int has_mailbox = 0, has_timers = 0, has_stack = 0, in_progress = 0;
    uint8_t written_kqd[32];
    memset(written_kqd, 0, sizeof written_kqd);
    if (dec_ok(dec)) {
        imgd_rec_t* rec = &im->recs[root];
        kqvm_sreader_t* rd = &dec->r;
        imgd_seek(dec, rec->off, rec->len);
        uint32_t magic = kqvm_sread_u32(rd);
        uint32_t version = kqvm_sread_u32(rd);
        if (!dec_ok(dec) || magic != KQVM_NAMES_IMAGE_MAGIC || version != IMG_ROOT_VERSION) {
            dec_fail(dec, "not an image of this version");
        } else {
            imgd_root_head(dec, target, written_kqd);
            uint8_t kind = kqvm_sread_u8(rd);
            kqvm_sread_bytes(rd, IMG_HASH);
            if (dec_ok(dec) && kind != 1 && kind != 2) {
                dec_fail(dec, "an image neither at rest nor in progress");
            }
            in_progress = kind == 2;
            uint8_t tag = kqvm_sread_u8(rd);
            const uint8_t* hash = kqvm_sread_bytes(rd, IMG_HASH);
            if (tag == IMG_V_GROUP_MEMBER) {
                state_member = kqvm_sread_u32(rd);
            }
            if (dec_ok(dec) && (tag == IMG_V_REF || tag == IMG_V_GROUP_MEMBER) && hash != NULL) {
                state_rec = imgd_find(dec, hash);
            }
            if (dec_ok(dec) && state_rec == IMG_NONE) {
                dec_fail(dec, "an image whose state is no object");
            }
            uint32_t types = dec_count(dec, IMG_HASH);
            kqvm_sread_bytes(rd, (size_t)types * IMG_HASH);
            uint32_t sections = dec_count(dec, 8);
            for (uint32_t i = 0; i < sections && dec_ok(dec); i++) {
                char* name = dec_str(dec);
                uint32_t len = kqvm_sread_u32(rd);
                uint32_t at = rec->off + (uint32_t)rd->pos;
                kqvm_sread_bytes(rd, len);
                if (name != NULL && strcmp(name, "mailbox") == 0) {
                    mailbox_off = at;
                    mailbox_len = len;
                    has_mailbox = 1;
                } else if (name != NULL && strcmp(name, "timers") == 0) {
                    timers_off = at;
                    timers_len = len;
                    has_timers = 1;
                } else if (name != NULL && strcmp(name, "stack") == 0) {
                    stack_off = at;
                    stack_len = len;
                    has_stack = 1;
                }
                pal_free(name);                  /* a section this reader does not know: skipped */
            }
        }
    }
    /* an image in progress is resumed on the binary that wrote it, and nowhere else (6.1 r. 5) */
    uint32_t stack_rec = IMG_NONE;
    if (dec_ok(dec) && in_progress) {
        uint8_t own[32];
        char package[512], version[128];
        img_class_package(cpu, target, package, sizeof package, version, sizeof version, own);
        if (memcmp(own, written_kqd, sizeof own) != 0) {
            dec_fail(dec, "an image in progress written by another binary than the one loaded: it resumes on that one only");
        } else if (!has_stack) {
            dec_fail(dec, "an image in progress without its stack");
        } else {
            kqvm_sreader_t was = imgd_seek(dec, stack_off, stack_len);
            uint8_t tag = kqvm_sread_u8(&dec->r);
            const uint8_t* hash = kqvm_sread_bytes(&dec->r, IMG_HASH);
            if (dec_ok(dec) && tag == IMG_V_REF && hash != NULL) {
                stack_rec = imgd_find(dec, hash);
            }
            imgd_back(dec, was);
            if (dec_ok(dec) && stack_rec == IMG_NONE) {
                dec_fail(dec, "an image in progress whose stack is not in it");
            }
        }
    }
    uint64_t id = 0;
    kqvm_actor_t* actor = NULL;
    if (dec_ok(dec)) {
        id = kqvm_vm_actor_spawn_bare(cpu, target);
        dec->own_actor = id;
        actor = id != 0 ? kqvm_actor_lookup(cpu->actor_registry, id) : NULL;
        if (actor == NULL) {
            dec_fail(dec, "the actor could not be made");
        }
    }
    /* its state, in its own heap, before any message runs it */
    if (dec_ok(dec)) {
        dec->cpu = &actor->cpu;
        dec->caller = cpu;   /* its message's deadline, tested as it walks */
        actor->cpu.gc_suspended++;
        actor->cpu.suspended_alloc_failed = 0;
        im->defer = 1;
        if (imgd_remember(dec, state_rec, state_member, actor->instance_addr)) {
            imgd_fill_t f = { state_rec, state_member, target, actor->instance_addr, 1 };
            imgd_fill(dec, &f);
            imgd_drain(dec, 0);
        }
        /* its frames, in the same heap and the same reading: an object the state and a frame
         * both reach is one object again */
        if (dec_ok(dec) && stack_rec != IMG_NONE) {
            imgd_stack(dec, actor, stack_rec, 0);
        }
        actor->cpu.gc_suspended--;
        if (actor->cpu.suspended_alloc_failed) {
            dec_fail(dec, "the actor's heap is too small for its state");
        }
        dec->cpu = cpu;
        dec->caller = cpu;   /* its message's deadline, tested as it walks */
    }
    /* the objects rebuilt whose classes have `transient` fields, the actor's own state among them:
     * their initialisers run on the actor's thread, its first message's frame there (cpu.h) */
    if (dec_ok(dec)) {
        uint64_t* rebuilt = (uint64_t*)malloc(sizeof(uint64_t) * ((size_t)dec->object_count + 1u));
        uint32_t rebuilt_count = 0;
        if (rebuilt != NULL && kqvm_rtti_class_has_transient(actor->cpu.rtti, target)) {
            rebuilt[rebuilt_count++] = actor->instance_addr;
        }
        for (uint32_t i = 0; rebuilt != NULL && i < dec->object_count; i++) {
            kqvm_type_id_t cls;
            if (dec->objects[i] != 0 && dec->objects[i] != actor->instance_addr &&
                kqvm_heap_object_type_at(actor->cpu.mem, dec->objects[i], &cls) &&
                kqvm_rtti_class_has_transient(actor->cpu.rtti, cls)) {
                rebuilt[rebuilt_count++] = dec->objects[i];
            }
        }
        if (rebuilt_count > 0) {
            actor->cpu.resume_rebuilt = rebuilt;
            actor->cpu.resume_rebuilt_count = rebuilt_count;
        } else {
            free(rebuilt);
        }
    }
    /* onActivate first (A.8 r. 58): its frame gives the transient fields again, then it runs, then
     * the messages that waited */
    if (dec_ok(dec) && in_progress) {
        /* its message goes on, with no hook (6.1 r. 5 bis): the resume before what waited */
        if (!kqvm_actor_mailbox_post_and_schedule(kqvm_actor_dispatch_scheduler(cpu->actor_registry, actor), actor,
                                                 KQVM_ACTOR_RESUME_MARKER, NULL, 0, KQVM_ACTOR_NO_SENDER,
                                                 KQVM_ACTOR_MSG_CALL, 0, 0, 1)) {
            dec_fail(dec, "out of memory");
        }
    } else if (dec_ok(dec) && !kqvm_actor_post_activate(cpu->actor_registry, actor, 0)) {
        dec_fail(dec, "out of memory");
    }
    /* its messages, read in this heap and posted again */
    cpu->gc_suspended++;
    cpu->suspended_alloc_failed = 0;
    if (dec_ok(dec) && has_mailbox) {
        imgd_forget(dec);
        uint64_t cell = kqvm_cpu_heap_alloc(cpu, KQVM_TYPE_UINT64, 8);
        if (cell == 0) {
            dec_fail(dec, "out of memory");
        } else {
            kqvm_sreader_t was = imgd_seek(dec, mailbox_off, mailbox_len);
            imgd_mailbox(dec, actor, cell);
            imgd_back(dec, was);
        }
    }
    if (dec_ok(dec) && has_timers) {
        kqvm_sreader_t was = imgd_seek(dec, timers_off, timers_len);
        imgd_timers(dec, cpu->actor_registry, id);
        imgd_back(dec, was);
    }
    int failed = dec->failed;
    char why[sizeof(dec->why)];
    memcpy(why, dec->why, sizeof(why));
    dec_publish_reason(cpu, dec, failed);
    imgd_free(im);
    pal_free(im);
    dec->img = NULL;
    dec_free(dec);
    pal_free(dec);
    cpu->gc_suspended--;
    if (cpu->suspended_alloc_failed) {
        kqvm_cpu_signal_heap_exhausted(cpu);
        return 1;
    }
    if (failed) {
        return sz_throw(cpu, why, strlen(why));
    }
    kqvm_native_write_stack(cpu, delta, kqvm_val_address(KQVM_TYPE_ACTOR_REF, id));
    return 1;
}

/* `serialize_decode<T>(data: array<uint8>, probe: array<T, 0>) -> T`; throws a
 * SerializeException saying what is wrong, and where. */
static int kqvm_native_serialize_decode(kqvm_cpu_t* cpu) {
    size_t d0, d1;
    kqvm_val_t data_val = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_val_t probe_val = kqvm_native_read_stack(cpu, d0, &d1);
    size_t delta = d0 + d1;
    const kqvm_type_desc_t* probe = kqvm_rtti_get(cpu->rtti, probe_val.tag);
    kqvm_type_id_t target = probe != NULL ? probe->element_type_id : 0;
    kqvm_array_view_t data;
    if (target == 0 || data_val.as.u64 == 0 || !kqvm_array_load(cpu, data_val.as.u64, &data)) {
        static const char why[] = "no stream";
        cpu->serialize_refusal = SZ_REASON_CORRUPT;
        cpu->serialize_refusal_type[0] = '\0';
        cpu->serialize_refusal_field[0] = '\0';
        return sz_throw(cpu, why,
                                                   sizeof(why) - 1);
    }
    kqvm_decoder_t* dec = (kqvm_decoder_t*)pal_alloc(sizeof(kqvm_decoder_t));
    uint8_t* copy = (uint8_t*)pal_alloc(data.size > 0 ? data.size : 1);
    if (dec == NULL || copy == NULL) {
        pal_free(dec);
        pal_free(copy);
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    memset(dec, 0, sizeof(*dec));
    memcpy(copy, kqvm_mem_ptr(cpu->mem, data.elements_off), data.size);
    dec->cpu = cpu;
    dec->caller = cpu;   /* its message's deadline, tested as it walks */
    dec->copy = copy;
    dec->r.buf = copy;
    dec->r.len = data.size;

    uint32_t magic = kqvm_sread_u32(&dec->r);
    uint32_t version = kqvm_sread_u32(&dec->r);
    if (dec->r.failed || magic != KQVM_NAMES_SERIALIZE_MAGIC) {
        dec_fail(dec, "not a serialize stream");
    } else if (version != KQVM_SERIALIZE_FORMAT_VERSION) {
        snprintf(dec->why, sizeof(dec->why), "format version %u, not %u", (unsigned)version,
                 (unsigned)KQVM_SERIALIZE_FORMAT_VERSION);
        dec->failed = 1;
        dec_note_reason(dec, SZ_REASON_FORMAT_VERSION, NULL, NULL);
    }
    char* root_name = NULL;
    uint32_t root_shape = 0;
    if (!dec->failed) {
        root_name = dec_str(dec);
        dec_table(dec);
        if (dec_ok(dec)) {
            root_shape = dec_shape(dec, 0);
        }
        if (dec_ok(dec) && !dec_shape_is(dec, root_shape, target, 0)) {
            char* expected = kqvm_serialize_canon_name(cpu, target);
            snprintf(dec->why, sizeof(dec->why), "the stream holds '%s', not '%s'", root_name != NULL ? root_name : "?",
                     expected != NULL ? expected : "?");
            dec->failed = 1;
            dec_note_reason(dec, SZ_REASON_OTHER_TYPE, root_name, NULL);
            pal_free(expected);
        }
    }
    pal_free(root_name);

    /* Collections suspended until the result is on the stack: what is decoded is held only
     * by the table of objects and C locals while the rest allocates. */
    cpu->gc_suspended++;
    cpu->suspended_alloc_failed = 0;
    kqvm_val_t result = kqvm_val_i64(target, 0);
    if (!dec->failed) {
        const kqvm_type_desc_t* td = target >= KQVM_USER_TYPE_ID_START ? kqvm_rtti_get_true(cpu->rtti, target) : NULL;
        int composite = td != NULL && (td->kind == KQVM_TDK_STRUCT || td->kind == KQVM_TDK_TUPLE || td->kind == KQVM_TDK_VARIANT);
        uint32_t size = composite ? kqvm_rtti_type_size(cpu->rtti, target) : 8u;
        uint64_t cell = kqvm_cpu_heap_alloc(cpu, composite ? target : KQVM_TYPE_UINT64, size > 0 ? size : 1);
        if (cell == 0) {
            dec_fail(dec, "out of memory");
        } else {
            memset(kqvm_mem_ptr(cpu->mem, cell), 0, size > 0 ? size : 1);
            dec_value(dec, root_shape, target, cell, 0);
            if (dec_ok(dec) && dec->r.pos != dec->r.len) {
                dec_fail(dec, "bytes after the value");
            }
            if (!dec->failed) {
                if (composite) {
                    result = kqvm_val_address(target, cell);
                } else if (kqvm_serialize_prim_code(target) != 0) {
                    result = kqvm_val_decode(target, kqvm_mem_ptr(cpu->mem, cell));
                } else if (td != NULL && td->kind == KQVM_TDK_ENUM) {
                    int32_t v;
                    memcpy(&v, kqvm_mem_ptr(cpu->mem, cell), 4);
                    result = kqvm_val_i64(KQVM_TYPE_INT32, v);
                } else {
                    result = kqvm_val_address(target, kqvm_sz_load_ref(cpu, cell));
                }
            }
        }
    }
    if (!dec->failed && !cpu->suspended_alloc_failed) {
        /* the objects read whose classes have `transient` fields: their initializers run now, after
         * `__init_fields__` and the fields read (Class@__init_transient__, parents first) */
        uint64_t* rebuilt = (uint64_t*)pal_alloc(sizeof(uint64_t) * (dec->object_count > 0 ? dec->object_count : 1));
        uint32_t rebuilt_count = 0;
        for (uint32_t i = 0; rebuilt != NULL && i < dec->object_count; i++) {
            kqvm_type_id_t cls;
            if (kqvm_heap_object_type_at(cpu->mem, dec->objects[i], &cls) && kqvm_rtti_class_has_transient(cpu->rtti, cls)) {
                rebuilt[rebuilt_count++] = dec->objects[i];
            }
        }
        if (rebuilt_count > 0 && !kqvm_vm_init_transients_on(cpu, rebuilt, rebuilt_count)) {
            dec->nested_failed = 1;
            dec_fail(dec, "a transient field's initialiser failed");
        }
        pal_free(rebuilt);
    }
    int failed = dec->failed;
    int nested_failed = dec->nested_failed;
    char why[sizeof(dec->why)];
    memcpy(why, dec->why, sizeof(why));
    dec_publish_reason(cpu, dec, failed);
    dec_free(dec);
    pal_free(dec);
    cpu->gc_suspended--;
    if (cpu->suspended_alloc_failed) {
        /* Out of heap, not a malformed stream: the call is retried after a compaction
         * (rt_natives.c, kqvm_native_is_pure). */
        kqvm_cpu_signal_heap_exhausted(cpu);
        return 1;
    }
    if (nested_failed && cpu->status != KQVM_STATUS_RUNNING) {
        return 0;                                  /* the initialiser's exception or fault stands */
    }
    if (failed) {
        return sz_throw(cpu, why, strlen(why));
    }
    kqvm_native_write_stack(cpu, delta, result);
    return 1;
}

/* `serialize_last_refusal() -> string`: why this CPU's last `deserialize` or image restore
 * refused its bytes, as `<reason>\t<type>\t<field>` -- the reason a number of
 * serialize.UnreadableReason (0 when it refused for none of them, or did not refuse), the type
 * where reading stopped and its field, each "" when none. */
static int kqvm_native_serialize_last_refusal(kqvm_cpu_t* cpu) {
    char text[16 + sizeof cpu->serialize_refusal_type + sizeof cpu->serialize_refusal_field];
    int n = snprintf(text, sizeof text, "%u\t%s\t%s", (unsigned)cpu->serialize_refusal, cpu->serialize_refusal_type,
                     cpu->serialize_refusal_field);
    uint64_t str = kqvm_cpu_alloc_string_result(cpu, text, n > 0 ? (size_t)n : 0);
    kqvm_native_write_stack(cpu, 0, kqvm_val_address(KQVM_TYPE_STRING, str));
    return 1;
}

/* `serialize_peek_type_name(data: array<uint8>) -> string`: the canonical name of the
 * stream's root type, from its header; "" when `data` is not a stream of this version
 * (serialize.kq throws then). */
static int kqvm_native_serialize_peek_type_name(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t data_val = kqvm_native_read_stack(cpu, 0, &d0);
    char copy[512];
    size_t len = 0;
    kqvm_array_view_t view;
    if (data_val.as.u64 != 0 && kqvm_array_load(cpu, data_val.as.u64, &view)) {
        kqvm_sreader_t r;
        r.buf = kqvm_mem_ptr(cpu->mem, view.elements_off);
        r.len = view.size;
        r.pos = 0;
        r.failed = 0;
        uint32_t magic = kqvm_sread_u32(&r);
        uint32_t version = kqvm_sread_u32(&r);
        uint32_t name_len = kqvm_sread_u32(&r);
        const uint8_t* name = kqvm_sread_bytes(&r, name_len);
        if (!r.failed && magic == KQVM_NAMES_SERIALIZE_MAGIC && version == KQVM_SERIALIZE_FORMAT_VERSION &&
            name_len < sizeof(copy)) {
            memcpy(copy, name, name_len);         /* out first: the string's allocation may move the array */
            len = name_len;
        }
    }
    uint64_t str = kqvm_cpu_alloc_string_result(cpu, copy, len);
    kqvm_native_write_stack(cpu, d0, kqvm_val_address(KQVM_TYPE_STRING, str));
    return 1;
}

/* ---- The values of a link's frame (Actor Mesh A.9 r. 4, r. 18, r. 22) -------------------------- */

/* The type an actor reference held without one is written as: its actor's class, its proxy's
 * contract, and the actor root for nil. */
static kqvm_type_id_t frame_actor_type(kqvm_cpu_t* cpu, uint64_t id) {
    kqvm_type_id_t cls = 0;
    if ((id & KQVM_ACTOR_REMOTE_BIT) != 0) {
        uint64_t link = 0, epoch = 0;
        char url[KQVM_REMOTE_URL_MAX], contract[KQVM_REMOTE_URL_MAX];
        if (kqvm_actor_proxy_route(cpu->actor_registry, id, &link, url, contract, sizeof url, &epoch)) {
            cls = kqvm_rtti_find_type_by_name(cpu->rtti, contract);
        }
    } else if (id != KQVM_ACTOR_NIL && cpu->actor_registry != NULL) {
        (void)kqvm_actor_class_of(cpu->actor_registry, id, &cls);
    }
    if (cls == 0) cls = kqvm_rtti_find_type_by_name(cpu->rtti, "koloq_actor");
    return cls != 0 ? cls : KQVM_TYPE_ACTOR_REF;
}

int kqvm_frame_values_write(kqvm_cpu_t* cpu, const kqvm_val_t* vals, uint32_t n, uint8_t** out, size_t* out_len, char* why,
                           size_t why_size) {
    *out = NULL;
    *out_len = 0;
    kqvm_encoder_t* enc = (kqvm_encoder_t*)pal_alloc(sizeof(kqvm_encoder_t));
    struct kqvm_image* img = (struct kqvm_image*)pal_alloc(sizeof(struct kqvm_image));
    if (enc == NULL || img == NULL) {
        pal_free(enc);
        pal_free(img);
        snprintf(why, why_size, "out of memory");
        return 0;
    }
    memset(enc, 0, sizeof(*enc));
    memset(img, 0, sizeof(*img));
    enc->cpu = cpu;
    enc->img = img;
    img->cur = IMG_NONE;
    img->frame = 1;
    img->frozen = kqvm_frozen_process_region();
    kqvm_sbuf_init(&enc->out);
    kqvm_sbuf_init(&img->bundle);
    kqvm_sbuf_u32(&img->bundle, 0);               /* the record count, known at the end */
    /* nothing allocates while the values are walked: an allocation could move what was met */
    for (uint32_t k = 0; k < n && !enc->failed; k++) {
        kqvm_val_t v = vals[k];
        if (v.tag == KQVM_TYPE_ACTOR_REF) v.tag = frame_actor_type(cpu, v.as.u64);
        img_walk(enc, img_write_val, (void*)&v);
    }
    if (!enc->failed && (enc->out.failed || img->bundle.failed)) {
        enc_fail(enc, "out of memory");
    }
    int ok = !enc->failed;
    if (ok) {
        memcpy(img->bundle.buf, &img->record_count, 4);
        size_t total = img->bundle.len + enc->out.len;
        uint8_t* bytes = (uint8_t*)pal_alloc(total > 0 ? total : 1);
        if (bytes == NULL) {
            snprintf(why, why_size, "out of memory");
            ok = 0;
        } else {
            /* the records first: the values that follow name them */
            memcpy(bytes, img->bundle.buf, img->bundle.len);
            if (enc->out.len > 0) memcpy(bytes + img->bundle.len, enc->out.buf, enc->out.len);
            *out = bytes;
            *out_len = total;
        }
    } else {
        snprintf(why, why_size, "%s", enc->why);
    }
    kqvm_sbuf_free(&enc->out);
    img_free(img);
    pal_free(img);
    pal_free(enc);
    return ok;
}

int kqvm_frame_values_read(kqvm_cpu_t* cpu, uint64_t link, const uint8_t* bytes, size_t len, uint32_t n,
                          const kqvm_type_id_t* declared, kqvm_val_t* vals, char* why, size_t why_size) {
    for (uint32_t k = 0; k < n; k++) {
        vals[k] = kqvm_val_none();
    }
    kqvm_decoder_t* dec = (kqvm_decoder_t*)pal_alloc(sizeof(kqvm_decoder_t));
    struct img_dec* im = (struct img_dec*)pal_alloc(sizeof(struct img_dec));
    uint8_t* copy = (uint8_t*)pal_alloc(len > 0 ? len : 1);
    if (dec == NULL || im == NULL || copy == NULL) {
        pal_free(dec);
        pal_free(im);
        pal_free(copy);
        snprintf(why, why_size, "out of memory");
        return 0;
    }
    memset(dec, 0, sizeof(*dec));
    memset(im, 0, sizeof(*im));
    im->group = IMG_NONE;
    memcpy(copy, bytes, len);
    dec->cpu = cpu;
    dec->img = im;
    dec->copy = copy;
    dec->frame = 1;
    dec->link = link;
    dec->r.buf = copy;
    dec->r.len = len;
    (void)imgd_index_of(dec, 1);                 /* the records; the reader left at the values */
    if (dec_ok(dec)) {
        uint64_t cell = kqvm_cpu_heap_alloc(cpu, KQVM_TYPE_UINT64, 8);
        if (cell == 0) {
            dec_fail(dec, "out of memory");
        } else {
            kqvm_sz_store_ref(cpu, cell, 0);
            uint32_t from = im->fill_count;
            for (uint32_t k = 0; k < n && dec_ok(dec); k++) {
                vals[k] = dec_map_value(dec, cell, 1, declared != NULL ? declared[k] : 0, 0);
            }
            imgd_drain(dec, from);
            if (dec_ok(dec) && dec->r.pos != dec->r.len) {
                dec_fail(dec, "bytes after the values");
            }
        }
    }
    if (!dec->failed && !cpu->suspended_alloc_failed) {
        /* the objects made whose classes have `transient` fields: their initializers run now */
        uint64_t* rebuilt = (uint64_t*)pal_alloc(sizeof(uint64_t) * (dec->object_count > 0 ? dec->object_count : 1));
        uint32_t rebuilt_count = 0;
        for (uint32_t i = 0; rebuilt != NULL && i < dec->object_count; i++) {
            kqvm_type_id_t cls;
            if (kqvm_heap_object_type_at(cpu->mem, dec->objects[i], &cls) && kqvm_rtti_class_has_transient(cpu->rtti, cls)) {
                rebuilt[rebuilt_count++] = dec->objects[i];
            }
        }
        if (rebuilt_count > 0 && !kqvm_vm_init_transients_on(cpu, rebuilt, rebuilt_count)) {
            dec_fail(dec, "a transient field's initialiser failed");
        }
        pal_free(rebuilt);
    }
    int ok = !dec->failed && !cpu->suspended_alloc_failed;
    if (!ok) {
        snprintf(why, why_size, "%s", dec->failed ? dec->why : "out of heap");
        for (uint32_t k = 0; k < n; k++) {
            vals[k] = kqvm_val_none();
        }
    }
    imgd_free(im);
    pal_free(im);
    dec->img = NULL;
    dec_free(dec);
    pal_free(dec);
    return ok;
}

int kqvm_native_dispatch_serialize(kqvm_cpu_t* cpu, uint32_t native_id) {
    switch (native_id) {
        case KQVM_NATIVE_ID_SERIALIZE_ENCODE: return kqvm_native_serialize_encode(cpu);
        case KQVM_NATIVE_ID_SERIALIZE_DECODE: return kqvm_native_serialize_decode(cpu);
        case KQVM_NATIVE_ID_SERIALIZE_PEEK_TYPE_NAME: return kqvm_native_serialize_peek_type_name(cpu);
        case KQVM_NATIVE_ID_SERIALIZE_IMAGE_CAPTURE: return kqvm_native_serialize_image_capture(cpu);
        case KQVM_NATIVE_ID_SERIALIZE_IMAGE_NEW_BYTES: return kqvm_native_serialize_image_new_bytes(cpu);
        case KQVM_NATIVE_ID_SERIALIZE_IMAGE_RESTORE: return kqvm_native_serialize_image_restore(cpu);
        case KQVM_NATIVE_ID_SERIALIZE_IMAGE_STACK_REPORT: return kqvm_native_serialize_image_stack_report(cpu);
        case KQVM_NATIVE_ID_SERIALIZE_LAST_REFUSAL: return kqvm_native_serialize_last_refusal(cpu);
        case KQVM_NATIVE_ID_SERIALIZE_IMAGE_CAPTURE_ACTOR: return kqvm_native_serialize_image_capture_actor(cpu);
        case KQVM_NATIVE_ID_SERIALIZE_IMAGE_SPAWN: return kqvm_native_serialize_image_spawn(cpu);
        case KQVM_NATIVE_ID_SERIALIZE_IMAGE_CHECKPOINT: return kqvm_native_serialize_image_checkpoint(cpu);
        case KQVM_NATIVE_ID_SERIALIZE_IMAGE_CAPTURE_WAITING: return kqvm_native_serialize_image_capture_waiting(cpu);
        case KQVM_NATIVE_ID_SERIALIZE_IMAGE_HASHES: return kqvm_native_serialize_image_hashes(cpu);
        case KQVM_NATIVE_ID_SERIALIZE_IMAGE_WITHOUT: return kqvm_native_serialize_image_without(cpu);
        case KQVM_NATIVE_ID_SERIALIZE_IMAGE_MERGE: return kqvm_native_serialize_image_merge(cpu);
        case KQVM_NATIVE_ID_SERIALIZE_IMAGE_REACHED: return kqvm_native_serialize_image_reached(cpu);
        default:
            cpu->fault_opcode = KQVM_OP_CALLN;
            cpu->status = KQVM_STATUS_FAULTED;
            return 0;
    }
}
#else /* !KQVM_ENABLE_SERIALIZE */

/* A VM built without serialize writes no value of a link's frame: a link (rt_remote.c) then
 * refuses to send it, and says why. */
int kqvm_frame_values_write(kqvm_cpu_t* cpu, const kqvm_val_t* vals, uint32_t n, uint8_t** out, size_t* out_len, char* why,
                           size_t why_size) {
    (void)cpu;
    (void)vals;
    (void)n;
    *out = NULL;
    *out_len = 0;
    snprintf(why, why_size, "this VM is built without serialize: no value crosses a link");
    return 0;
}

int kqvm_frame_values_read(kqvm_cpu_t* cpu, uint64_t link, const uint8_t* bytes, size_t len, uint32_t n,
                          const kqvm_type_id_t* declared, kqvm_val_t* vals, char* why, size_t why_size) {
    (void)declared;
    (void)cpu;
    (void)link;
    (void)bytes;
    (void)len;
    for (uint32_t k = 0; k < n; k++) {
        vals[k] = kqvm_val_none();
    }
    snprintf(why, why_size, "this VM is built without serialize: no value crosses a link");
    return 0;
}

int kqvm_actor_local_name(uint64_t id, char* out, size_t cap) {
    (void)id;
    (void)out;
    (void)cap;
    return 0;   /* the process has no identity of an image without serialize */
}
#endif /* KQVM_ENABLE_SERIALIZE */
