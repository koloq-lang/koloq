/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
#include "kqvm/loader.h"
#include "kqvm/loader_internal.h"
#include "kqvm/opcode.h"
#include "kqvm/dynlib.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "kqvm/pal.h"
#include "kqvm/version.h"
#include "kqvm/names.h"

/* ---- Bounds-checked byte reader ------------------------------------------
 * Every multi-byte read assembles little-endian explicitly (doc/format/
 * kqx.md, rtti.md: "All primitive values are encoded in little-endian
 * byte order"), never a native-order memcpy -- correct on any host.
 * `error` latches permanently on the first out-of-bounds read so callers
 * can do a batch of reads and check once at the end of a record.
 */
void kqvm_reader_init(kqvm_reader_t* r, const uint8_t* data, size_t size) {
    r->data = data;
    r->size = size;
    r->pos = 0;
    r->error = 0;
}

const uint8_t* kqvm_reader_bytes(kqvm_reader_t* r, size_t n) {
    if (r->error || r->pos + n > r->size) {
        r->error = 1;
        return NULL;
    }
    const uint8_t* p = r->data + r->pos;
    r->pos += n;
    return p;
}

uint8_t kqvm_reader_u8(kqvm_reader_t* r) {
    const uint8_t* p = kqvm_reader_bytes(r, 1);
    return (p != NULL) ? p[0] : 0;
}

uint16_t kqvm_reader_u16(kqvm_reader_t* r) {
    const uint8_t* p = kqvm_reader_bytes(r, 2);
    if (p == NULL) {
        return 0;
    }
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

uint32_t kqvm_reader_u32(kqvm_reader_t* r) {
    const uint8_t* p = kqvm_reader_bytes(r, 4);
    if (p == NULL) {
        return 0;
    }
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* A count the file gives, of entries of `min_wire` bytes at least: one the bytes left cannot hold
 * is a corrupt file (r->error), not a loop of four billion reads or an allocation of that many
 * entries. */
uint32_t kqvm_reader_count(kqvm_reader_t* r, size_t min_wire) {
    uint32_t n = kqvm_reader_u32(r);
    if (!r->error && min_wire > 0 && (size_t)n > (r->size - r->pos) / min_wire) {
        r->error = 1;
    }
    return r->error ? 0u : n;
}

uint64_t kqvm_reader_u64(kqvm_reader_t* r) {
    uint64_t lo = kqvm_reader_u32(r);
    uint64_t hi = kqvm_reader_u32(r);
    return lo | (hi << 32);
}

int32_t kqvm_reader_i32(kqvm_reader_t* r) {
    return (int32_t)kqvm_reader_u32(r);
}

int kqvm_reader_magic(kqvm_reader_t* r, const char* expected4) {
    const uint8_t* p = kqvm_reader_bytes(r, 4);
    if (p == NULL) {
        return 0;
    }
    return memcmp(p, expected4, 4) == 0;
}

/* ---- Executable header (doc/format/kqx.md section 3) ---------------------
 */
kqvm_load_status_t kqvm_parse_header(kqvm_reader_t* r, kqvm_kqx_header_t* h) {
    const uint8_t* magic = kqvm_reader_bytes(r, 4);
    if (magic == NULL || !kqvm_names_is_magic(magic, KQVM_NAMES_PROGRAM_MAGIC, 4)) {
        return KQVM_LOAD_ERR_BAD_MAGIC;
    }
    h->version_major = kqvm_reader_u8(r);
    h->version_minor = kqvm_reader_u8(r);
    h->endianness = kqvm_reader_u8(r);
    (void)kqvm_reader_u8(r); /* reserved */
    h->entry_point = kqvm_reader_u32(r);
    h->data_offset = kqvm_reader_u32(r);
    h->data_size = kqvm_reader_u32(r);
    h->bss_size = kqvm_reader_u32(r);
    h->pool_offset = kqvm_reader_u32(r);
    h->pool_size = kqvm_reader_u32(r);
    h->text_offset = kqvm_reader_u32(r);
    h->text_size = kqvm_reader_u32(r);
    h->rtti_offset = kqvm_reader_u32(r);
    h->rtti_size = kqvm_reader_u32(r);
    h->debug_offset = kqvm_reader_u32(r);
    h->debug_size = kqvm_reader_u32(r);
    h->heap_size = kqvm_reader_u64(r);
    h->stack_size = kqvm_reader_u64(r);
    /* The data section follows the header: a data_offset of 0x48 is the
     * 72-byte header the toolchain wrote up to the b4 seed, without the
     * metadata fields; 0x50 or more, the 80-byte one (doc/format/kqx.md
     * section 3). */
    h->metadata_offset = 0;
    h->metadata_size = 0;
    memset(h->abi, 0, sizeof h->abi);
    h->compat_offset = 0;
    h->compat_size = 0;
    if (h->data_offset >= 0x50) {
        h->metadata_offset = kqvm_reader_u32(r);
        h->metadata_size = kqvm_reader_u32(r);
    } else if (h->data_offset != 0x48 && !r->error) {
        return KQVM_LOAD_ERR_BAD_METADATA;
    }
    /* Major version 2: the 112-byte header carries the ABI identity (doc/format/kqx.md). */
    if (h->version_major == 2) {
        if (h->data_offset < 0x70 && !r->error) {
            return KQVM_LOAD_ERR_BAD_METADATA;
        }
        const uint8_t* abi = kqvm_reader_bytes(r, KQVM_KQX_ABI_SIZE);
        if (abi != NULL) {
            memcpy(h->abi, abi, KQVM_KQX_ABI_SIZE);
        }
        if (h->data_offset >= 0x78) {
            h->compat_offset = kqvm_reader_u32(r);
            h->compat_size = kqvm_reader_u32(r);
        }
    }

    if (r->error) {
        return KQVM_LOAD_ERR_TRUNCATED;
    }
    if (h->endianness != 0) {
        return KQVM_LOAD_ERR_BAD_ENDIAN;
    }
    if (h->version_major != 1 && h->version_major != 2) {
        return KQVM_LOAD_ERR_BAD_VERSION;
    }
    return KQVM_LOAD_OK;
}

/* ---- RTTI section (doc/format/rtti.md) ------------------------------------
 * Every type kind (TYPEDEF, ARRAY, POINTER, FUTURE, STRUCT, TUPLE, ENUM,
 * VARIANT, FUNCTION, CLASS/ACTOR, and EXTERNAL as a named placeholder) is
 * registered into the runtime kqvm_rtti_table_t by kqvm_parse_one_type.
 * STRING entries are parsed (to advance the cursor) but not registered;
 * PRIMITIVE or an unknown kind byte fails the load.
 */
typedef enum kqvm_type_kind {
    KQVM_TK_PRIMITIVE = 0,
    KQVM_TK_TYPEDEF = 1,
    KQVM_TK_ARRAY = 2,
    KQVM_TK_POINTER = 3,
    KQVM_TK_STRUCT = 4,
    KQVM_TK_ENUM = 5,
    KQVM_TK_TUPLE = 6,
    KQVM_TK_VARIANT = 7,
    KQVM_TK_CLASS = 8,
    KQVM_TK_FUNCTION = 9,
    KQVM_TK_EXTERNAL = 11,
    KQVM_TK_STRING = 12,
    KQVM_TK_ACTOR = 13,
    KQVM_TK_FUTURE = 14,
    KQVM_TK_INTERFACE = 15,
    KQVM_TK_ACTOR_INTERFACE = 16,
    KQVM_TK_STREAM = 17,
    KQVM_TK_FLAGS_ENUM = 18
} kqvm_type_kind_t;

/* Retained (not just skipped) for the class vtables: type,
 * function, and method names are all string-pool indices, needed to
 * construct "ClassName@methodName" symbols and resolve them against the
 * Functions Table (kqvm_rtti_find_function_by_name).
 *
 * Per-string length is a 4-byte (uint32) prefix, NOT the 2-byte
 * "length (uint16)" doc/format/rtti.md section 4 documents --
 * confirmed against what the encoder
 * actually writes (a uint32 length before each
 * string's bytes) after this
 * mismatch made a real kqc-compiled program's RTTI section fail to
 * parse. A doc bug worth fixing upstream in Koloq, not
 * something to guess past.
 */
int kqvm_parse_string_pool(kqvm_reader_t* r, kqvm_rtti_table_t* rtti) {
    uint32_t count = kqvm_reader_count(r, 4);              /* a length per string */
    if (r->error) {
        return 0;
    }
    if (!kqvm_rtti_reserve_strings(rtti, count)) {
        return 0;
    }
    for (uint32_t i = 0; i < count; i++) {
        uint32_t len = kqvm_reader_u32(r);
        const uint8_t* bytes = kqvm_reader_bytes(r, len);
        if (r->error || !kqvm_rtti_set_string(rtti, i, bytes, len)) {
            return 0;
        }
    }
    return !r->error;
}

/* Reads a modifier list (a count-prefixed list of individual uint32
 * flag values, e.g. [PUBLIC, VIRTUAL]) and combines it into one
 * bitmask, matching how KQVM_MODIFIER_* is checked (`combined &
 * KQVM_MODIFIER_VIRTUAL`) rather than by searching the list.
 */
static int kqvm_read_modifier_list(kqvm_reader_t* r, uint32_t* out_mask) {
    uint32_t count = kqvm_reader_count(r, 4);
    uint32_t mask = 0;
    for (uint32_t i = 0; i < count; i++) {
        mask |= kqvm_reader_u32(r);
    }
    if (r->error) {
        return 0;
    }
    *out_mask = mask;
    return 1;
}

/* A zeroed scratch list of `nb` entries for one type entry's fields,
 * elements, arms, methods or parents, sized by the count the file announces.
 * Fixed buffers (256 fields, 128 methods, 32 parents) refused a program the
 * compiler accepts. A count
 * that the bytes left cannot hold (`min_wire` bytes an entry at least) is a
 * corrupt file: refused before allocating. NULL with r->error set. */
static void* kqvm_type_scratch(kqvm_reader_t* r, uint32_t nb, size_t elem_size, size_t min_wire) {
    if (r->error || (size_t)nb > (r->size - r->pos) / min_wire) {
        r->error = 1;
        return NULL;
    }
    void* p = pal_alloc_zeroed(elem_size * (nb > 0 ? nb : 1));
    if (p == NULL) {
        r->error = 1;
    }
    return p;
}

static int kqvm_parse_one_type(kqvm_reader_t* r, kqvm_rtti_table_t* rtti) {
    uint8_t kind = kqvm_reader_u8(r);
    uint32_t type_id = kqvm_reader_u32(r);
    uint32_t name_idx = kqvm_reader_u32(r);
    if (r->error) {
        return 0;
    }

    switch ((kqvm_type_kind_t)kind) {
        case KQVM_TK_EXTERNAL: {
            /* The common header and the kind it stands for (rtti.md section 5.2). The
             * entry stays KQVM_TDK_NONE (a placeholder, never a real type -- lookups by
             * name skip it) but keeps its name and that kind: a `.kqd` import maps it to
             * the program's type of that name, of that kind when it is not 0
             * (dynlib_load.c). */
            uint8_t expected = kqvm_reader_u8(r);
            if (r->error) {
                return 0;
            }
            kqvm_rtti_set_type_name(rtti, (kqvm_type_id_t)type_id, name_idx);
            kqvm_rtti_set_expected_kind(rtti, (kqvm_type_id_t)type_id, expected);
            break;
        }

        case KQVM_TK_TYPEDEF: {
            uint32_t base_type_id = kqvm_reader_u32(r);
            if (r->error) {
                return 0;
            }
            if (!kqvm_rtti_set_typedef(rtti, (kqvm_type_id_t)type_id, name_idx, (kqvm_type_id_t)base_type_id)) {
                return 0;
            }
            break;
        }

        case KQVM_TK_ARRAY: {
            uint32_t element_type_id = kqvm_reader_u32(r);
            uint32_t fixed_size = kqvm_reader_u32(r);
            if (r->error) {
                return 0;
            }
            kqvm_rtti_set_array(rtti, (kqvm_type_id_t)type_id, (kqvm_type_id_t)element_type_id, fixed_size);
            kqvm_rtti_set_type_name(rtti, (kqvm_type_id_t)type_id, name_idx); /* see kqvm_rtti_set_type_name */
            break;
        }

        case KQVM_TK_POINTER: {
            uint32_t pointee_type_id = kqvm_reader_u32(r);
            if (r->error) {
                return 0;
            }
            kqvm_rtti_set_pointer(rtti, (kqvm_type_id_t)type_id, (kqvm_type_id_t)pointee_type_id);
            kqvm_rtti_set_type_name(rtti, (kqvm_type_id_t)type_id, name_idx);
            break;
        }

        case KQVM_TK_FUTURE:
        case KQVM_TK_STREAM: {
            /* a stream's handle is a future's: the correlation of the call that opened it */
            uint32_t element_type_id = kqvm_reader_u32(r);
            if (r->error) {
                return 0;
            }
            if (kind == KQVM_TK_STREAM) {
                kqvm_rtti_set_stream(rtti, (kqvm_type_id_t)type_id, (kqvm_type_id_t)element_type_id);
            } else {
                kqvm_rtti_set_future(rtti, (kqvm_type_id_t)type_id, (kqvm_type_id_t)element_type_id);
            }
            kqvm_rtti_set_type_name(rtti, (kqvm_type_id_t)type_id, name_idx);
            break;
        }

        case KQVM_TK_STRING:
            (void)kqvm_reader_u32(r); /* max_size */
            break;

        case KQVM_TK_STRUCT: {
            uint32_t nb = kqvm_reader_u32(r);
            kqvm_type_id_t* field_types = (kqvm_type_id_t*)kqvm_type_scratch(r, nb, sizeof(kqvm_type_id_t), 8);
            uint32_t* field_names = (uint32_t*)kqvm_type_scratch(r, nb, sizeof(uint32_t), 8);
            for (uint32_t i = 0; i < nb && !r->error; i++) {
                field_names[i] = kqvm_reader_u32(r);
                field_types[i] = (kqvm_type_id_t)kqvm_reader_u32(r);
            }
            if (r->error || !kqvm_rtti_set_struct(rtti, (kqvm_type_id_t)type_id, name_idx, field_types, nb)) {
                pal_free(field_types);
                pal_free(field_names);
                return 0;
            }
            /* Fill in each field's own name (lang.rtti's own
             * rtti_field_name) -- see kqvm_rtti_set_field_meta's
             * doc comment for why this is a separate call rather than a
             * parameter of kqvm_rtti_set_struct itself. A STRUCT field has
             * no modifier list on the wire (only CLASS fields do, below).
             */
            for (uint32_t i = 0; i < nb; i++) {
                kqvm_rtti_set_field_meta(rtti, (kqvm_type_id_t)type_id, i, field_names[i], 0);
            }
            pal_free(field_types);
            pal_free(field_names);
            break;
        }

        case KQVM_TK_TUPLE: {
            uint32_t nb = kqvm_reader_u32(r);
            kqvm_type_id_t* element_types = (kqvm_type_id_t*)kqvm_type_scratch(r, nb, sizeof(kqvm_type_id_t), 4);
            for (uint32_t i = 0; i < nb && !r->error; i++) {
                element_types[i] = (kqvm_type_id_t)kqvm_reader_u32(r);
            }
            int ok = !r->error && kqvm_rtti_set_tuple(rtti, (kqvm_type_id_t)type_id, name_idx, element_types, nb);
            pal_free(element_types);
            if (!ok) {
                return 0;
            }
            break;
        }

        case KQVM_TK_ENUM:
        case KQVM_TK_FLAGS_ENUM: {
            uint32_t nb = kqvm_reader_count(r, 8);   /* a name and a value each */
            /* Kept for `serialize`'s schema hash only: it sees an enum's members. */
            kqvm_enum_member_t* members = NULL;
            if (nb > 0 && nb <= (1u << 20)) {
                members = (kqvm_enum_member_t*)pal_alloc(sizeof(kqvm_enum_member_t) * nb);
            }
            for (uint32_t i = 0; i < nb; i++) {
                uint32_t value_name_idx = kqvm_reader_u32(r);
                int32_t value = kqvm_reader_i32(r);
                if (members != NULL) {
                    members[i].name_idx = value_name_idx;
                    members[i].value = value;
                }
            }
            if (r->error || (nb > 0 && members == NULL)) {
                pal_free(members);
                return 0;
            }
            /* An enum's own value-name pairs are compile-time/introspection
             * metadata only (read-and-discard above, matching every other
             * kind's own file-format layout); its RUNTIME storage is a
             * plain int32 -- kqvm_rtti_set_enum just marks the type_id so
             * value decode/encode/cast treat it that way instead of the
             * generic 8-byte-reference default every other user type id
             * gets (see kqvm_val_decode_scalar_aware, runtime.c).
             */
            if (!kqvm_rtti_set_enum(rtti, (kqvm_type_id_t)type_id, name_idx) ||
                !kqvm_rtti_set_enum_members(rtti, (kqvm_type_id_t)type_id, members, nb)) {
                pal_free(members);
                return 0;
            }
            if (kind == KQVM_TK_FLAGS_ENUM) {
                kqvm_rtti_set_enum_flags(rtti, (kqvm_type_id_t)type_id);
            }
            pal_free(members);
            break;
        }

        case KQVM_TK_VARIANT: {
            uint32_t nb = kqvm_reader_u32(r);
            kqvm_variant_arm_t* arms = (kqvm_variant_arm_t*)kqvm_type_scratch(r, nb, sizeof(kqvm_variant_arm_t), 8);
            for (uint32_t i = 0; i < nb && !r->error; i++) {
                arms[i].tag_value = kqvm_reader_u32(r);
                arms[i].type_id = (kqvm_type_id_t)kqvm_reader_u32(r);
            }
            int ok = !r->error && kqvm_rtti_set_variant(rtti, (kqvm_type_id_t)type_id, name_idx, arms, nb);
            pal_free(arms);
            if (!ok) {
                return 0;
            }
            break;
        }

        case KQVM_TK_FUNCTION: {
            /* Parameters and return type are still skipped (byte-correct,
             * cursor alignment only): nothing in this VM reads them, and
             * `lang.rtti` exposes no accessor for them. The type ITSELF is
             * registered, which is what a method's signature id needs in
             * order to resolve to anything -- unregistered, every
             * lang.rtti.signature(...).name() would answer "unknown". */
            uint32_t nb_params = kqvm_reader_count(r, 4);
            for (uint32_t i = 0; i < nb_params; i++) {
                (void)kqvm_reader_u32(r);
            }
            (void)kqvm_reader_u32(r); /* return_type_id */
            if (r->error) {
                return 0;
            }
            if (!kqvm_rtti_set_function(rtti, (kqvm_type_id_t)type_id, name_idx)) {
                return 0;
            }
            break;
        }

        case KQVM_TK_CLASS:
        case KQVM_TK_ACTOR:
        case KQVM_TK_INTERFACE:
        case KQVM_TK_ACTOR_INTERFACE: {
            /* The two share a layout but not an identity: `clone` must copy a
             * plain class and must never duplicate an actor. The kind byte is
             * the only place that distinction exists: it must be kept, not
             * dropped here. */
            const int is_actor_kind = (kind == KQVM_TK_ACTOR || kind == KQVM_TK_ACTOR_INTERFACE);
            /* An interface is a class without fields, loaded as one: placed as a parent
             * (with its hidden word when it is not the first), traced and dispatched the
             * same way. */
            const int is_interface_kind = (kind == KQVM_TK_INTERFACE || kind == KQVM_TK_ACTOR_INTERFACE);
            /* Fields, parents, and methods are all activated into the
             * RTTI table: a
             * method's own name + modifiers are exactly what's needed to
             * build a class's vtable (kqvm_rtti_virtual_method_slots /
             * kqvm_rtti_resolve_virtual_impl), and its own FUNCTION type id
             * is what `lang.rtti.signature(MethodInfo)` hands back. The
             * param/return types of that function type are still
             * parsed-and-discarded where it is DECLARED (the KQVM_TK_FUNCTION
             * case above), since nothing reads them.
             */
            kqvm_type_id_t* field_types = NULL;
            uint32_t* field_names = NULL;
            uint32_t* field_mods = NULL;
            kqvm_method_desc_t* methods = NULL;
            kqvm_type_id_t* parent_types = NULL;
            int ok = 0;
            uint32_t nb_fields = kqvm_reader_u32(r);
            field_types = (kqvm_type_id_t*)kqvm_type_scratch(r, nb_fields, sizeof(kqvm_type_id_t), 12);
            field_names = (uint32_t*)kqvm_type_scratch(r, nb_fields, sizeof(uint32_t), 12);
            field_mods = (uint32_t*)kqvm_type_scratch(r, nb_fields, sizeof(uint32_t), 12);
            for (uint32_t i = 0; i < nb_fields && !r->error; i++) {
                field_names[i] = kqvm_reader_u32(r);
                field_types[i] = (kqvm_type_id_t)kqvm_reader_u32(r);
                if (!kqvm_read_modifier_list(r, &field_mods[i])) {
                    r->error = 1;
                }
            }
            uint32_t nb_methods = r->error ? 0 : kqvm_reader_u32(r);
            methods = (kqvm_method_desc_t*)kqvm_type_scratch(r, nb_methods, sizeof(kqvm_method_desc_t), 16);
            for (uint32_t i = 0; i < nb_methods && !r->error; i++) {
                uint32_t method_name_idx = kqvm_reader_u32(r);
                uint32_t method_type_id = kqvm_reader_u32(r);
                uint32_t mods;
                if (!kqvm_read_modifier_list(r, &mods)) {
                    r->error = 1;
                    break;
                }
                uint32_t nb_params = kqvm_reader_count(r, 4);
                /* kept for the signature's name: all of them, its fingerprint is taken from them */
                kqvm_type_id_t* params = nb_params > 0 ? (kqvm_type_id_t*)pal_alloc(sizeof(kqvm_type_id_t) * nb_params) : NULL;
                if (nb_params > 0 && params == NULL) {
                    r->error = 1;
                    break;
                }
                for (uint32_t p = 0; p < nb_params && !r->error; p++) {
                    params[p] = (kqvm_type_id_t)kqvm_reader_u32(r);
                }
                kqvm_type_id_t result = (kqvm_type_id_t)kqvm_reader_u32(r);
                if (r->error) {
                    pal_free(params);
                    break;
                }
                /* A method's signature is written INLINE here (params and
                 * return type above) and carries its own `method_type_id`,
                 * but NO standalone FUNCTION entry is emitted in the type
                 * registry for it -- left alone, that id names an empty slot,
                 * and lang.rtti.signature(...).name() answers "unknown" for
                 * every method of every class. Register it, so every
                 * method has a FUNCTION type of its own
                 * (allocated here and inserted
                 * into the registry). Named after the METHOD, whose name_idx
                 * is the mangled `init_s374d49c239` form that rtti_name
                 * demangles back for a FUNCTION type. */
                if (method_type_id >= KQVM_USER_TYPE_ID_START) {
                    kqvm_rtti_set_function(rtti, (kqvm_type_id_t)method_type_id, method_name_idx);
                    (void)kqvm_rtti_set_function_signature(rtti, (kqvm_type_id_t)method_type_id, params, nb_params,
                                                          result);
                }
                pal_free(params);
                methods[i].name_idx = method_name_idx;
                methods[i].modifiers = mods;
                methods[i].signature_type_id = (kqvm_type_id_t)method_type_id;
            }
            uint32_t nb_parents = r->error ? 0 : kqvm_reader_u32(r);
            parent_types = (kqvm_type_id_t*)kqvm_type_scratch(r, nb_parents, sizeof(kqvm_type_id_t), 4);
            for (uint32_t i = 0; i < nb_parents && !r->error; i++) {
                parent_types[i] = (kqvm_type_id_t)kqvm_reader_u32(r);
            }
            if (!r->error && kqvm_rtti_set_class(rtti, (kqvm_type_id_t)type_id, name_idx, parent_types, nb_parents,
                                                 field_types, nb_fields, methods, nb_methods)) {
                ok = 1;
                /* Fill in each OWN field's name/modifiers (lang.rtti's own
                 * rtti_field_name/_field_visibility) -- see
                 * kqvm_rtti_set_field_meta's doc comment.
                 */
                for (uint32_t i = 0; i < nb_fields; i++) {
                    kqvm_rtti_set_field_meta(rtti, (kqvm_type_id_t)type_id, i, field_names[i], field_mods[i]);
                }
            }
            pal_free(field_types);
            pal_free(field_names);
            pal_free(field_mods);
            pal_free(methods);
            pal_free(parent_types);
            if (!ok) {
                return 0;
            }
            kqvm_rtti_set_class_kind(rtti, (kqvm_type_id_t)type_id, is_actor_kind, is_interface_kind);
            break;
        }

        case KQVM_TK_PRIMITIVE:
        default:
            /* PRIMITIVE is never stored in the registry (rtti.md section
             * 5); an unrecognized kind byte means either a corrupt file
             * or a kind this parser doesn't know about yet -- fail
             * rather than silently misalign every subsequent entry.
             */
            return 0;
    }

    return !r->error;
}

int kqvm_parse_type_registry(kqvm_reader_t* r, kqvm_rtti_table_t* rtti) {
    uint32_t type_count = kqvm_reader_count(r, 9);   /* a kind, an id, a name at least */
    if (r->error) {
        return 0;
    }
    for (uint32_t i = 0; i < type_count && !r->error; i++) {
        if (!kqvm_parse_one_type(r, rtti)) {
            return 0;
        }
    }
    return 1;
}

/* Segment ids per doc/format/rtti.md section 6. */
#define KQVM_GLOBAL_SEGMENT_DATA 0
#define KQVM_GLOBAL_SEGMENT_BSS 1

/* Stores each global's fully-resolved runtime address (segment base +
 * offset -- section 6: "For .bss, the base is data_size + pool_size")
 * so MOV_REG_MEM/MOV_MEM_REG's absolute-address operand (the SAME
 * resolved address, baked into the bytecode by the linker) can look it
 * up directly via kqvm_rtti_find_global, with no per-access recomputation.
 */
int kqvm_parse_globals_table(kqvm_reader_t* r, uint32_t count, kqvm_rtti_table_t* rtti,
                                    uint64_t data_base, uint64_t bss_base) {
    if ((size_t)count > (r->size - r->pos) / 18u) {     /* 18 bytes a global: refused before reserving */
        return 0;
    }
    if (!kqvm_rtti_reserve_globals(rtti, count)) {
        return 0;
    }
    for (uint32_t i = 0; i < count; i++) {
        uint32_t offset = kqvm_reader_u32(r);
        uint32_t type_id = kqvm_reader_u32(r);
        uint32_t size = kqvm_reader_u32(r);
        uint8_t segment = kqvm_reader_u8(r);
        uint8_t flags = kqvm_reader_u8(r);
        uint32_t name_idx = kqvm_reader_u32(r);
        if (r->error) {
            return 0;
        }
        rtti->globals[i].name_idx = name_idx;
        rtti->globals[i].flags = flags;
        uint64_t base = (segment == KQVM_GLOBAL_SEGMENT_BSS) ? bss_base : data_base;
        rtti->globals[i].address = base + offset;
        rtti->globals[i].type_id = (kqvm_type_id_t)type_id;
        rtti->globals[i].size = size;
    }
    return 1;
}

/* Reads the pool constants table into a new pal_alloc'd array when `out`
 * is non-NULL, else skips it. A linked .kqx never needs it: the static
 * linker already turned each pool immediate into an absolute address. A
 * `.kqd` does, because its pool immediates keep library-local offsets
 * (dynlib.c resolves them at decode time, once, rather than
 * on every access at run time). */
int kqvm_read_pool_constants_table(kqvm_reader_t* r, uint32_t count,
                                         kqvm_pool_const_t** out, size_t* out_count) {
    kqvm_pool_const_t* consts = NULL;
    if ((size_t)count > (r->size - r->pos) / 8u) {      /* 8 bytes a constant */
        return 0;
    }
    if (out != NULL && count > 0) {
        consts = (kqvm_pool_const_t*)pal_alloc(sizeof(kqvm_pool_const_t) * count);
        if (consts == NULL) {
            return 0;
        }
    }
    for (uint32_t i = 0; i < count; i++) {
        uint32_t offset = kqvm_reader_u32(r);
        uint32_t type_id = kqvm_reader_u32(r);
        if (r->error) {
            if (consts != NULL) pal_free(consts);
            return 0;
        }
        if (consts != NULL) {
            consts[i].offset = offset;
            consts[i].type_id = (kqvm_type_id_t)type_id;
        }
    }
    if (out != NULL) {
        *out = consts;
        *out_count = consts != NULL ? count : 0;
    }
    return 1;
}

/* Every parent of a class is a class, or a placeholder for one another file
 * defines (an `external`, kind NONE). A parent of another kind is a type id
 * the linker did not translate (`class extends init`): the
 * file is refused, naming the class, instead of a run where an instance is not
 * `isfrom` its base. */
int kqvm_rtti_class_parents_ok(const kqvm_rtti_table_t* rtti) {
    for (size_t i = 0; i < rtti->used; i++) {
        const kqvm_type_desc_t* d = &rtti->entries[i];
        if (d->kind != KQVM_TDK_CLASS) {
            continue;
        }
        for (uint32_t p = 0; p < d->parent_count; p++) {
            const kqvm_type_desc_t* parent = kqvm_rtti_get(rtti, d->parent_type_ids[p]);
            if (parent == NULL || (parent->kind != KQVM_TDK_CLASS && parent->kind != KQVM_TDK_NONE)) {
                const char* name = kqvm_rtti_string(rtti, d->name_idx);
                char msg[512];
                snprintf(msg, sizeof(msg), "kqvm: class %s has a parent that is not a class (type id %u, kind %d, name %s)\n",
                         name != NULL ? name : "?", (unsigned)d->parent_type_ids[p], parent != NULL ? (int)parent->kind : -1,
                         parent != NULL ? kqvm_rtti_string(rtti, parent->name_idx) : "?");
                pal_print_err(msg);
                return 0;
            }
        }
    }
    return 1;
}

/* The first interface among the ancestors of `cls` (`depth` levels at most) one of whose slots
 * the class does not fill: the real class's virtual method of that name is the interface's own
 * entry, which has no code. A name that resolves nowhere (a placeholder on the way, defined by
 * a file not loaded yet) is not decided here. 1 with `*iface` and `*method` set when found. */
static int kqvm_rtti_unfilled_slot(const kqvm_rtti_table_t* rtti, kqvm_type_id_t cls, kqvm_type_id_t at, int depth,
                                  kqvm_type_id_t* iface, uint32_t* method) {
    const kqvm_type_desc_t* d = kqvm_rtti_get(rtti, at);
    if (d == NULL || d->kind != KQVM_TDK_CLASS || depth > 64) {
        return 0;
    }
    if (d->is_interface) {
        uint32_t count = 0;
        uint32_t* slots = kqvm_rtti_virtual_method_slots(rtti, at, &count);
        for (uint32_t s = 0; s < count; s++) {
            kqvm_type_id_t impl;
            if (!kqvm_rtti_resolve_virtual_impl(rtti, cls, kqvm_rtti_slot_name(rtti, cls, at, slots[s]), &impl)) {
                continue;
            }
            const kqvm_type_desc_t* id = kqvm_rtti_get(rtti, impl);
            if (id != NULL && id->is_interface) {
                *iface = at;
                *method = slots[s];
                pal_free(slots);
                return 1;
            }
        }
        pal_free(slots);
    }
    for (uint32_t p = 0; p < d->parent_count; p++) {
        if (kqvm_rtti_unfilled_slot(rtti, cls, d->parent_type_ids[p], depth + 1, iface, method)) {
            return 1;
        }
    }
    return 0;
}

/* Whether a placeholder (a type another file defines, kind NONE) is among the ancestors of `at`:
 * the class's methods are not all known in this table. */
static int kqvm_rtti_placeholder_ancestor(const kqvm_rtti_table_t* rtti, kqvm_type_id_t at, int depth) {
    const kqvm_type_desc_t* d = kqvm_rtti_get(rtti, at);
    if (d == NULL || d->kind == KQVM_TDK_NONE) {
        return 1;
    }
    if (d->kind != KQVM_TDK_CLASS || depth > 64) {
        return 0;
    }
    for (uint32_t p = 0; p < d->parent_count; p++) {
        if (kqvm_rtti_placeholder_ancestor(rtti, d->parent_type_ids[p], depth + 1)) {
            return 1;
        }
    }
    return 0;
}

int kqvm_rtti_interfaces_filled(const kqvm_rtti_table_t* rtti, size_t lo, size_t hi, char* why, size_t why_size) {
    for (size_t i = lo; i < hi && i < rtti->used; i++) {
        const kqvm_type_desc_t* d = &rtti->entries[i];
        if (d->kind != KQVM_TDK_CLASS || d->is_interface || d->retired) {
            continue;
        }
        kqvm_type_id_t cls = (kqvm_type_id_t)(KQVM_USER_TYPE_ID_START + i);
        if (d->parent_count == 0 || kqvm_rtti_placeholder_ancestor(rtti, cls, 0)) {
            continue; /* checked once the file that defines it is loaded (dynlib_load.c) */
        }
        /* an interface implemented explicitly is never the first parent (rtti.md section 5.3):
         * the first parent's slots are the class's own table, where the class's method and the
         * explicit one cannot both be */
        const kqvm_type_desc_t* first = kqvm_rtti_get(rtti, d->parent_type_ids[0]);
        const char* first_name = first != NULL && first->kind == KQVM_TDK_CLASS && first->is_interface
                                     ? kqvm_rtti_string(rtti, first->name_idx) : NULL;
        size_t first_len = first_name != NULL ? strlen(first_name) : 0;
        for (uint32_t m = 0; first_len > 0 && m < d->method_count; m++) {
            const char* mn = kqvm_rtti_string(rtti, d->methods[m].name_idx);
            if (mn != NULL && strncmp(mn, first_name, first_len) == 0 && mn[first_len] == '.') {
                const char* cn = kqvm_rtti_string(rtti, d->name_idx);
                snprintf(why, why_size,
                         "class %s implements interface %s explicitly (%s): an interface implemented explicitly "
                         "is not the first parent",
                         cn != NULL ? cn : "?", first_name, mn);
                return 0;
            }
        }
        kqvm_type_id_t iface = 0;
        uint32_t method = 0;
        if (kqvm_rtti_unfilled_slot(rtti, cls, cls, 0, &iface, &method)) {
            const kqvm_type_desc_t* idesc = kqvm_rtti_get(rtti, iface);
            const char* cn = kqvm_rtti_string(rtti, d->name_idx);
            const char* in = idesc != NULL ? kqvm_rtti_string(rtti, idesc->name_idx) : NULL;
            const char* mn = kqvm_rtti_string(rtti, method);
            snprintf(why, why_size, "class %s does not hold method %s of interface %s: no virtual method of that name",
                     cn != NULL ? cn : "?", mn != NULL ? mn : "?", in != NULL ? in : "?");
            return 0;
        }
    }
    return 1;
}

/* A type whose size depends on itself -- a struct or a tuple holding itself by value, a
 * variant arm, a class's parent or by-value field leading back to it -- would make
 * kqvm_rtti_type_size recurse until the C stack overflows. The edges are the
 * ones the size computation follows: a struct's or tuple's by-value fields, a variant's arms, a
 * class's parents and by-value fields (typedefs resolved). Iterative: no recursion of its own. */
static int kqvm_rtti_size_edge(const kqvm_rtti_table_t* rtti, const kqvm_type_desc_t* d, uint32_t k, kqvm_type_id_t* out) {
    kqvm_type_id_t t = 0;
    int by_value_only = 1;
    uint32_t parents = d->kind == KQVM_TDK_CLASS ? d->parent_count : 0u;
    if (k < parents) {
        t = d->parent_type_ids[k];
        by_value_only = 0;
    } else if (d->kind == KQVM_TDK_VARIANT) {
        if (k >= d->variant_arm_count) return 0;
        t = d->variant_arms[k].type_id;
        by_value_only = 0;
    } else if (d->kind == KQVM_TDK_STRUCT || d->kind == KQVM_TDK_TUPLE || d->kind == KQVM_TDK_CLASS) {
        if (k - parents >= d->field_count) return 0;
        t = d->fields[k - parents].type_id;
    } else {
        return 0;
    }
    *out = 0;
    if (t < KQVM_USER_TYPE_ID_START) return 1;
    const kqvm_type_desc_t* od = kqvm_rtti_get(rtti, t);
    if (od != NULL && od->kind == KQVM_TDK_TYPEDEF) {
        /* as kqvm_rtti_by_value_target: a typedef is followed to a struct, tuple or variant only */
        t = kqvm_rtti_true_type_id(rtti, t);
        const kqvm_type_desc_t* rd = t >= KQVM_USER_TYPE_ID_START ? kqvm_rtti_get(rtti, t) : NULL;
        if (rd == NULL || (rd->kind != KQVM_TDK_STRUCT && rd->kind != KQVM_TDK_TUPLE && rd->kind != KQVM_TDK_VARIANT)) return 1;
    }
    const kqvm_type_desc_t* td = kqvm_rtti_get(rtti, t);
    if (td == NULL) return 1;
    if (by_value_only && td->kind != KQVM_TDK_STRUCT && td->kind != KQVM_TDK_TUPLE && td->kind != KQVM_TDK_VARIANT) return 1;
    *out = t;
    return 1;
}

int kqvm_rtti_sizes_acyclic(const kqvm_rtti_table_t* rtti) {
    size_t n = rtti->used;
    if (n == 0) return 1;
    uint8_t* color = (uint8_t*)pal_alloc_zeroed(n);            /* 0 new, 1 on the path, 2 done */
    uint32_t* stack = (uint32_t*)pal_alloc(n * sizeof(uint32_t));
    uint32_t* edge = (uint32_t*)pal_alloc(n * sizeof(uint32_t));
    int ok = color != NULL && stack != NULL && edge != NULL;
    for (size_t root = 0; ok && root < n; root++) {
        if (color[root] != 0 || rtti->entries[root].kind == KQVM_TDK_NONE) continue;
        size_t top = 0;
        stack[top] = (uint32_t)root; edge[top] = 0; top++;
        color[root] = 1;
        while (ok && top > 0) {
            uint32_t i = stack[top - 1];
            kqvm_type_id_t next;
            if (!kqvm_rtti_size_edge(rtti, &rtti->entries[i], edge[top - 1]++, &next)) {
                color[i] = 2;
                top--;
                continue;
            }
            if (next == 0) continue;
            size_t j = (size_t)next - KQVM_USER_TYPE_ID_START;
            if (j >= n) continue;
            if (color[j] == 1) {
                const char* name = kqvm_rtti_string(rtti, rtti->entries[j].name_idx);
                char msg[256];
                snprintf(msg, sizeof msg, "kqvm: type %s (id %u) contains itself: its size has no end\n",
                         name != NULL ? name : "?", (unsigned)next);
                pal_print_err(msg);
                ok = 0;
            } else if (color[j] == 0) {
                color[j] = 1;
                stack[top] = (uint32_t)j; edge[top] = 0; top++;
            }
        }
    }
    int alloc_failed = color == NULL || stack == NULL || edge == NULL;
    pal_free(color); pal_free(stack); pal_free(edge);
    return ok && !alloc_failed;
}

/* ---- the ABI identity ----------------------------------------------------- */

/* KQVM_ABI (version.h, written by build/version.sh abi): <version>+f<revision> for an
 * alpha or a beta, <major>+f<revision>;<version> from the first release candidate. Which
 * binaries this VM runs is kqvm_abi_accepts's answer. */
const char* kqvm_abi_identity(void) {
    return KQVM_ABI;
}

/* One SemVer 2.0 version without build metadata, compared by precedence (semver.org,
 * item 11): the three numbers, then a pre-release, which comes before its version; its
 * identifiers one by one, numbers numerically and before words, fewer before more. Sets
 * `*order` to -1, 0 or 1 and returns 1; 0 when either is not such a version. */
static int abi_number(const char** p, uint64_t* out) {
    const char* s = *p;
    uint64_t v = 0;
    if (*s < '0' || *s > '9') return 0;
    if (*s == '0' && s[1] >= '0' && s[1] <= '9') return 0;
    while (*s >= '0' && *s <= '9') {
        if (v > (UINT64_MAX - 9u) / 10u) return 0;
        v = v * 10u + (uint64_t)(*s - '0');
        s++;
    }
    *p = s;
    *out = v;
    return 1;
}

static int abi_identifier_end(const char* s) {
    return *s == '\0' || *s == '.';
}

/* A SemVer 2.0 version without build metadata: three numbers, then an optional pre-release
 * of identifiers of [0-9A-Za-z-], none empty, a number without a leading zero. */
static int abi_semver_valid(const char* s) {
    for (int part = 0; part < 3; part++) {
        uint64_t v;
        if (!abi_number(&s, &v)) return 0;
        if (part < 2 && *s++ != '.') return 0;
    }
    if (*s == '\0') return 1;
    if (*s++ != '-') return 0;
    for (;;) {
        const char* start = s;
        int numeric = 1;
        while (!abi_identifier_end(s)) {
            char c = *s;
            if (!((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '-')) return 0;
            if (c < '0' || c > '9') numeric = 0;
            s++;
        }
        if (s == start || (numeric && *start == '0' && s - start > 1)) return 0;
        if (*s == '\0') return 1;
        s++;
    }
}

static int abi_semver_order(const char* a, const char* b, int* order) {
    for (int part = 0; part < 3; part++) {
        uint64_t x, y;
        if (!abi_number(&a, &x) || !abi_number(&b, &y)) return 0;
        if (part < 2 && (*a++ != '.' || *b++ != '.')) return 0;
        if (x != y) { *order = x < y ? -1 : 1; return 1; }
    }
    if (*a != '\0' && *a != '-') return 0;
    if (*b != '\0' && *b != '-') return 0;
    if (*a == '\0' || *b == '\0') {
        *order = (*a == *b) ? 0 : (*a == '\0' ? 1 : -1);   /* a pre-release comes before its version */
        return 1;
    }
    a++; b++;
    for (;;) {
        const char* ea = a; const char* eb = b;
        int na = 1, nb = 1;
        while (!abi_identifier_end(ea)) { if (*ea < '0' || *ea > '9') na = 0; ea++; }
        while (!abi_identifier_end(eb)) { if (*eb < '0' || *eb > '9') nb = 0; eb++; }
        if (ea == a || eb == b) return 0;
        size_t la = (size_t)(ea - a), lb = (size_t)(eb - b);
        int c;
        if (na && nb) {
            c = la != lb ? (la < lb ? -1 : 1) : memcmp(a, b, la);   /* no leading zeros: length first */
        } else if (na != nb) {
            c = na ? -1 : 1;
        } else {
            c = memcmp(a, b, la < lb ? la : lb);
            if (c == 0 && la != lb) c = la < lb ? -1 : 1;
        }
        if (c != 0) { *order = c < 0 ? -1 : 1; return 1; }
        if (*ea == '\0' || *eb == '\0') {
            *order = (*ea == *eb) ? 0 : (*ea == '\0' ? -1 : 1);
            return 1;
        }
        a = ea + 1; b = eb + 1;
    }
}

int kqvm_abi_accepts(const char* reader, const char* binary) {
    if (reader == NULL || binary == NULL) return 0;
    if (strcmp(reader, binary) == 0) return 1;
    const char* rs = strchr(reader, ';');
    const char* bs = strchr(binary, ';');
    if (rs == NULL || bs == NULL) return 0;
    if (rs - reader != bs - binary || memcmp(reader, binary, (size_t)(rs - reader)) != 0) return 0;
    int order;
    return abi_semver_valid(bs + 1) && abi_semver_valid(rs + 1) &&
           abi_semver_order(bs + 1, rs + 1, &order) && order <= 0;
}

/* ---- The arena (shared with program.c's loader) --------------------------
 */
kqvm_load_status_t kqvm_mem_arena_init(kqvm_mem_t* mem,
                                     const uint8_t* data, size_t data_size,
                                     const uint8_t* pool, size_t pool_size,
                                     size_t bss_size, size_t dynlib_size, size_t frozen_size,
                                     size_t heap_size, size_t stack_size) {
    /* the frozen region on a boundary of KQVM_FROZEN_ALIGN, its size a multiple of it: whole pages
     * on every host (its blocks are sealed page by page), and the heap that follows at the same
     * address everywhere -- not shifted by the host's page size. None: the layout as without it. */
    size_t globals_end = data_size + pool_size + bss_size + dynlib_size;
    size_t frozen_base = globals_end, frozen_room = 0;
    if (frozen_size > 0) {
        frozen_base = (globals_end + KQVM_FROZEN_ALIGN - 1u) / KQVM_FROZEN_ALIGN * KQVM_FROZEN_ALIGN;
        frozen_room = (frozen_size + KQVM_FROZEN_ALIGN - 1u) / KQVM_FROZEN_ALIGN * KQVM_FROZEN_ALIGN;
    }
    size_t below_heap_total = frozen_base + frozen_room;
    size_t total = below_heap_total + heap_size + stack_size;
    memset(mem, 0, sizeof(*mem));
    mem->buf = (uint8_t*)pal_mem_reserve(total); /* reserved; committed as used, see pal.h */
    if (mem->buf == NULL) {
        memset(mem, 0, sizeof(*mem));
        return KQVM_LOAD_ERR_OUT_OF_MEMORY;
    }
    mem->size = total;

    /* Reserved, not committed (pal.h): commit the globals -- DATA/POOL/BSS
     * and the .kqd region, about to be filled -- and, once placed below, the
     * stack. The heap commits itself as it grows (kqvm_mem_commit_heap). */
    if (!pal_mem_commit(mem->buf, 0, globals_end) ||
        !pal_mem_commit(mem->buf, below_heap_total + heap_size, stack_size)) {
        pal_mem_release(mem->buf, mem->size);
        memset(mem, 0, sizeof(*mem));
        return KQVM_LOAD_ERR_OUT_OF_MEMORY;
    }

    mem->data_base = 0;
    mem->data_size = data_size;
    if (data_size > 0) {
        memcpy(mem->buf + mem->data_base, data, data_size);
    }

    mem->pool_base = mem->data_base + mem->data_size;
    mem->pool_size = pool_size;
    if (pool_size > 0) {
        memcpy(mem->buf + mem->pool_base, pool, pool_size);
    }

    mem->bss_base = mem->pool_base + mem->pool_size;
    mem->bss_size = bss_size; /* zero: the arena is allocated zero-filled */

    /* The .kqd region (dynlib.h) sits between BSS and the heap: below
     * heap_base, so every actor shares it the way it shares BSS. */
    mem->dynlib_base = mem->bss_base + mem->bss_size;
    mem->dynlib_size = dynlib_size;

    /* The frozen region (frozen.h) after it, reserved only: its blocks commit themselves. */
    mem->frozen_base = frozen_base;
    mem->frozen_size = frozen_room;

    mem->heap_base = frozen_base + frozen_room;
    mem->heap_size = heap_size;
    mem->heap_used = 0;
    mem->heap_committed = 0;
    kqvm_heap_free_lists_init(mem);
    kqvm_gc_init(&mem->gc);
    if (!kqvm_heap_starts_init(mem)) {
        kqvm_mem_destroy(mem);
        memset(mem, 0, sizeof(*mem));
        return KQVM_LOAD_ERR_OUT_OF_MEMORY;
    }

    mem->stack_base = mem->heap_base + mem->heap_size;
    mem->stack_top = mem->stack_base + stack_size;
    return KQVM_LOAD_OK;
}
