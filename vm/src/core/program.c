/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* program.c -- the .kqx loader (program.h; doc/format/kqx.md).
 *
 * loader.c's functions (loader_internal.h) parse the header, the string pool,
 * the type registry, the globals, the pool constants and the arena. This file
 * reads the 112-byte header's ABI identity, TEXT as words, the functions table
 * with its slots, live ranges, K[] and tries (part 3), and the fields table
 * (part 4).
 */
#include <stdlib.h>
#include <string.h>

#include "kqvm/program.h"
#include "kqvm/dynlib.h"
#include "kqvm/frozen.h"
#include "kqvm/metadata.h"
#include "kqvm/loader_internal.h"
#include "kqvm/version.h"
#include "kqvm/verify.h"
#include "kqvm/pal.h"

/* ---- the functions table (doc/format/rtti.md) ---------------------------- */

/* Bytes of a K[] constant's value for its type (part 3: "the type's width"): a
 * primitive its size, a pool string (type POOL) or a function reference (a user
 * type of kind FUNCTION, or any user type: the loader does not check the kind)
 * four bytes. 0: a type that cannot be a constant. */
static size_t kqvm_k_width(kqvm_type_id_t type_id) {
    if (type_id == KQVM_TYPE_POOL) {
        return 4;
    }
    if (type_id >= KQVM_USER_TYPE_ID_START) {
        return 4;
    }
    switch (type_id) {
        case KQVM_TYPE_INT8: case KQVM_TYPE_INT16: case KQVM_TYPE_INT32: case KQVM_TYPE_INT64:
        case KQVM_TYPE_UINT8: case KQVM_TYPE_UINT16: case KQVM_TYPE_UINT32: case KQVM_TYPE_UINT64:
        case KQVM_TYPE_FLOAT32: case KQVM_TYPE_FLOAT64: case KQVM_TYPE_BOOL: case KQVM_TYPE_CHAR:
            return kqvm_primitive_size(type_id);
        default:
            return 0;
    }
}

/* Reads one K[] entry into a slot: an integer sign- or zero-extended to 64 bits,
 * a float widened, a pool string as its absolute address tagged STRING (the
 * decoder's POOL -> STRING retag), a function reference as its index. */
static int kqvm_read_k(kqvm_reader_t* r, kqvm_slot_t* k, uint64_t pool_base) {
    uint32_t raw = kqvm_reader_u32(r);
    /* a pool string is a constant's type, not a type a program names; the rest as
     * kqvm_type_id_nameable: never a VM tag, and never a 32-bit id cut to 16 bits */
    kqvm_type_id_t t = (kqvm_type_id_t)raw;
    size_t width = raw == KQVM_TYPE_POOL || kqvm_type_id_nameable(raw) ? kqvm_k_width(t) : 0;
    if (r->error || width == 0) {
        r->error = 1;
        return 0;
    }
    const uint8_t* b = kqvm_reader_bytes(r, width);
    if (b == NULL) {
        return 0;
    }
    k->aux = 0;
    k->tag = t;
    switch (t) {
        case KQVM_TYPE_INT8: k->v.i = (int8_t)b[0]; break;
        case KQVM_TYPE_UINT8: case KQVM_TYPE_BOOL: case KQVM_TYPE_CHAR: k->v.i = b[0]; break; /* a char is one byte */
        case KQVM_TYPE_INT16: k->v.i = (int16_t)((uint16_t)b[0] | ((uint16_t)b[1] << 8)); break;
        case KQVM_TYPE_UINT16: k->v.i = (uint16_t)((uint16_t)b[0] | ((uint16_t)b[1] << 8)); break;
        case KQVM_TYPE_INT32: k->v.i = (int32_t)((uint32_t)b[0] | ((uint32_t)b[1] << 8) | ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24)); break;
        case KQVM_TYPE_UINT32:
            k->v.i = (int64_t)((uint32_t)b[0] | ((uint32_t)b[1] << 8) | ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24)); break;
        case KQVM_TYPE_FLOAT32: {
            uint32_t u = (uint32_t)b[0] | ((uint32_t)b[1] << 8) | ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
            float f; memcpy(&f, &u, 4); k->v.f = (double)f; break;
        }
        case KQVM_TYPE_INT64: case KQVM_TYPE_UINT64: case KQVM_TYPE_FLOAT64: {
            uint64_t u = 0;
            for (int i = 7; i >= 0; i--) u = (u << 8) | b[i];
            if (t == KQVM_TYPE_FLOAT64) memcpy(&k->v.f, &u, 8); else k->v.u = u;
            break;
        }
        case KQVM_TYPE_POOL: {
            uint32_t off = (uint32_t)b[0] | ((uint32_t)b[1] << 8) | ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
            k->tag = KQVM_TYPE_STRING;
            k->v.u = pool_base + off;
            break;
        }
        default: /* a function reference: its index */
            k->v.u = (uint32_t)b[0] | ((uint32_t)b[1] << 8) | ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
            break;
    }
    return 1;
}

static void kqvm_fn_free(kqvm_fn_t* fn) {
    pal_free((void*)fn->k);
    pal_free((void*)fn->tries);
    pal_free((void*)fn->locals);
    fn->k = NULL; fn->tries = NULL; fn->locals = NULL;
}

/* Reads `count` functions. `text_words` bounds every start/end; `pool_base` is
 * the address of POOL in the arena (data_size). */
static int kqvm_parse_functions(kqvm_reader_t* r, uint32_t count, kqvm_program_t* p, uint64_t pool_base) {
    if (count > 0) {
        if ((size_t)count > (r->size - r->pos) / 24u) { /* 24 bytes is the smallest record */
            return 0;
        }
        p->fns = (kqvm_fn_t*)pal_alloc_zeroed(sizeof(kqvm_fn_t) * count);
        if (p->fns == NULL) {
            return 0;
        }
    }
    p->prog.fns = p->fns;
    p->prog.fn_count = count;
    for (uint32_t f = 0; f < count; f++) {
        kqvm_fn_t* fn = &p->fns[f];
        uint32_t start = kqvm_reader_u32(r);
        uint32_t end = kqvm_reader_u32(r);
        fn->name_idx = kqvm_reader_u32(r);
        fn->return_type = (kqvm_type_id_t)kqvm_reader_u32(r);
        fn->params = kqvm_reader_u8(r);                 /* the records; the slots come with the types */
        fn->param_count = fn->params;
        fn->frame_size = kqvm_reader_u8(r);
        uint16_t flags = kqvm_reader_u16(r);
        fn->field_base = kqvm_reader_u32(r);
        if (r->error || start > end || end > p->text_words || fn->frame_size < fn->param_count) {
            return 0;
        }
        fn->code = p->text + start;
        fn->start = start;
        fn->count = end - start;
        fn->module = &p->prog;
        /* a by-value composite result travels in 1 + ceil(width / 16) slots (bit 0 of flags
         * says so; the width comes from the registry, read after the types are parsed) */
        fn->ret_slots = (uint8_t)(flags & 1u);

        /* parameters, then locals, in one list */
        uint32_t pc = fn->params;
        size_t pos_after_params = r->pos + (size_t)pc * 9u;
        if (pos_after_params + 4u > r->size) {
            return 0;
        }
        kqvm_reader_t peek = *r;
        peek.pos = pos_after_params;
        uint32_t lc = kqvm_reader_u32(&peek);
        if (peek.error || (size_t)lc > (r->size - peek.pos) / 17u) {
            return 0;
        }
        uint32_t n = pc + lc;
        if (n > 0) {
            kqvm_local_t* locals = (kqvm_local_t*)pal_alloc_zeroed(sizeof(kqvm_local_t) * n);
            if (locals == NULL) {
                return 0;
            }
            fn->locals = locals;
            for (uint32_t i = 0; i < pc; i++) {
                locals[i].name_idx = kqvm_reader_u32(r);
                locals[i].type_id = (kqvm_type_id_t)kqvm_reader_u32(r);
                locals[i].slot = kqvm_reader_u8(r);
                locals[i].start = 0;
                locals[i].end = UINT32_MAX;
            }
            (void)kqvm_reader_u32(r); /* local_count, read above */
            for (uint32_t i = pc; i < n; i++) {
                locals[i].name_idx = kqvm_reader_u32(r);
                locals[i].type_id = (kqvm_type_id_t)kqvm_reader_u32(r);
                locals[i].slot = kqvm_reader_u8(r);
                locals[i].start = kqvm_reader_u32(r);
                locals[i].end = kqvm_reader_u32(r);
            }
        } else {
            (void)kqvm_reader_u32(r);
        }
        fn->local_count = n;
        if (r->error) {
            return 0;
        }

        /* K[] */
        uint16_t kc = kqvm_reader_u16(r);
        if (r->error || (size_t)kc > (r->size - r->pos) / 5u) {
            return 0;
        }
        if (kc > 0) {
            kqvm_slot_t* k = (kqvm_slot_t*)pal_alloc_zeroed(sizeof(kqvm_slot_t) * kc);
            if (k == NULL) {
                return 0;
            }
            fn->k = k;
            for (uint16_t i = 0; i < kc; i++) {
                if (!kqvm_read_k(r, &k[i], pool_base)) {
                    return 0;
                }
            }
        }
        fn->k_count = kc;

        /* tries */
        uint16_t tc = kqvm_reader_u16(r);
        if (r->error || (size_t)tc > (r->size - r->pos) / 20u) {
            return 0;
        }
        if (tc > 0) {
            kqvm_try_t* tries = (kqvm_try_t*)pal_alloc_zeroed(sizeof(kqvm_try_t) * tc);
            if (tries == NULL) {
                return 0;
            }
            fn->tries = tries;
            for (uint16_t i = 0; i < tc; i++) {
                tries[i].start = kqvm_reader_u32(r);
                tries[i].end = kqvm_reader_u32(r);
                tries[i].handler = kqvm_reader_u32(r);
                tries[i].finally_ = kqvm_reader_u32(r);
                tries[i].exc_type = (kqvm_type_id_t)kqvm_reader_u32(r);
            }
        }
        fn->try_count = tc;
        if (r->error) {
            return 0;
        }
    }
    return 1;
}

/* ---- the fields table (doc/format/rtti.md) ------------------------------- */

static int kqvm_parse_fields(kqvm_reader_t* r, kqvm_program_t* p) {
    uint32_t count = kqvm_reader_u32(r);
    if (r->error || (size_t)count > (r->size - r->pos) / 16u) {
        return 0;
    }
    if (count > 0) {
        p->fields = (kqvm_field_t*)pal_alloc_zeroed(sizeof(kqvm_field_t) * count);
        if (p->fields == NULL) {
            return 0;
        }
        for (uint32_t i = 0; i < count; i++) {
            p->fields[i].owner_type = (kqvm_type_id_t)kqvm_reader_u32(r);
            p->fields[i].name_idx = kqvm_reader_u32(r);
            p->fields[i].offset = kqvm_reader_u32(r);
            p->fields[i].type_id = (kqvm_type_id_t)kqvm_reader_u32(r);
        }
    }
    p->prog.fields = p->fields;
    p->prog.field_count = count;
    /* a function's block starts within the table (its entries are checked at each access) */
    for (uint32_t f = 0; f < p->prog.fn_count; f++) {
        if (p->fns[f].field_base > count) {
            return 0;
        }
    }
    return !r->error;
}

/* The content of an `IMPT` block (doc/format/kqx.md section 8.1): the dependencies (count,
 * pool indexes), the imported functions (count, pool indexes), the K[] references (count;
 * fn, k, import). */
static int kqvm_parse_imports(kqvm_reader_t* r, kqvm_program_t* p) {
    uint32_t deps = kqvm_reader_u32(r);
    if (r->error || (size_t)deps > (r->size - r->pos) / 4u) return 0;
    if (deps > 0) {
        p->dep_names = (const char**)pal_alloc_zeroed(sizeof(char*) * deps);
        if (p->dep_names == NULL) return 0;
        for (uint32_t i = 0; i < deps; i++) {
            const char* name = kqvm_rtti_string(&p->rtti, kqvm_reader_u32(r));
            if (name == NULL) return 0;
            p->dep_names[i] = name;
        }
    }
    p->dep_count = deps;
    uint32_t imports = kqvm_reader_u32(r);
    if (r->error || (size_t)imports > (r->size - r->pos) / 4u) return 0;
    if (imports > 0) {
        p->import_names = (const char**)pal_alloc_zeroed(sizeof(char*) * imports);
        if (p->import_names == NULL) return 0;
        for (uint32_t i = 0; i < imports; i++) {
            const char* name = kqvm_rtti_string(&p->rtti, kqvm_reader_u32(r));
            if (name == NULL) return 0;
            p->import_names[i] = name;
        }
    }
    p->import_count = imports;
    uint32_t relocs = kqvm_reader_u32(r);
    if (r->error || (size_t)relocs > (r->size - r->pos) / 12u) return 0;
    if (relocs > 0) {
        p->krelocs = (kqvm_kreloc_t*)pal_alloc_zeroed(sizeof(kqvm_kreloc_t) * relocs);
        if (p->krelocs == NULL) return 0;
        for (uint32_t i = 0; i < relocs; i++) {
            p->krelocs[i].fn = kqvm_reader_u32(r);
            p->krelocs[i].k = kqvm_reader_u32(r);
            p->krelocs[i].import = kqvm_reader_u32(r);
        }
    }
    p->kreloc_count = relocs;
    return !r->error;
}

/* The content of an `RCVR` block (doc/format/rtti.md section 9 bis): count, then per entry the
 * class, the function index, the type declaring the signal and the signal's rank. */
static int kqvm_parse_receivers(kqvm_reader_t* r, kqvm_program_t* p) {
    uint32_t count = kqvm_reader_count(r, 16);
    if (r->error) return 0;
    if (count > 0) {
        p->receivers = (kqvm_receiver_t*)pal_alloc_zeroed(sizeof(kqvm_receiver_t) * count);
        if (p->receivers == NULL) return 0;
        for (uint32_t i = 0; i < count; i++) {
            p->receivers[i].class_type = (kqvm_type_id_t)kqvm_reader_u32(r);
            p->receivers[i].function_index = kqvm_reader_u32(r);
            p->receivers[i].signal_type = (kqvm_type_id_t)kqvm_reader_u32(r);
            p->receivers[i].signal_rank = kqvm_reader_u32(r);
            if (!r->error && p->receivers[i].function_index >= p->prog.fn_count) return 0;
        }
    }
    p->receiver_count = count;
    p->prog.receivers = p->receivers;
    p->prog.receiver_count = count;
    return !r->error;
}

/* The content of an `XCLS` block (doc/format/rtti.md section 9 bis): count, then per class its type
 * id and its kind, 1 (exclusive) -- the only kind of this version: another is refused, for it
 * would change what a copy of such an object means. */
static int kqvm_parse_exclusives(kqvm_reader_t* r, kqvm_program_t* p) {
    uint32_t count = kqvm_reader_count(r, 5);
    if (r->error) return 0;
    if (count > 0) {
        p->exclusives = (kqvm_type_id_t*)pal_alloc_zeroed(sizeof(kqvm_type_id_t) * count);
        if (p->exclusives == NULL) return 0;
        for (uint32_t i = 0; i < count; i++) {
            p->exclusives[i] = (kqvm_type_id_t)kqvm_reader_u32(r);
            uint8_t kind = kqvm_reader_u8(r);
            if (r->error || kind != 1 || p->exclusives[i] < KQVM_USER_TYPE_ID_START) return 0;
        }
    }
    p->exclusive_count = count;
    return !r->error;
}

/* The content of an `OWNT` block (doc/format/rtti.md section 9 bis): count, then the type ids of
 * the file's registry that the library defines, each greater than the one before. */
static int kqvm_parse_owned(kqvm_reader_t* r, kqvm_program_t* p) {
    uint32_t count = kqvm_reader_count(r, 4);
    if (r->error) return 0;
    if (count > 0) {
        p->owned = (kqvm_type_id_t*)pal_alloc_zeroed(sizeof(kqvm_type_id_t) * count);
        if (p->owned == NULL) return 0;
        for (uint32_t i = 0; i < count; i++) {
            p->owned[i] = (kqvm_type_id_t)kqvm_reader_u32(r);
            if (r->error || p->owned[i] < KQVM_USER_TYPE_ID_START || (i > 0 && p->owned[i] <= p->owned[i - 1])) return 0;
        }
    }
    p->owned_count = count;
    p->has_owned = 1;
    return !r->error;
}

/* The content of an `fsig` block (doc/format/rtti.md section 9 bis): count, then per entry the type
 * that holds the value, the member and the FUNCTION type of its signature. */
static int kqvm_parse_fsigs(kqvm_reader_t* r, kqvm_program_t* p) {
    uint32_t count = kqvm_reader_count(r, 12);
    if (r->error) return 0;
    if (count > 0) {
        p->fsigs = (kqvm_fsig_t*)pal_alloc_zeroed(sizeof(kqvm_fsig_t) * count);
        if (p->fsigs == NULL) return 0;
        for (uint32_t i = 0; i < count; i++) {
            p->fsigs[i].owner = (kqvm_type_id_t)kqvm_reader_u32(r);
            p->fsigs[i].member = kqvm_reader_u32(r);
            p->fsigs[i].function_type = (kqvm_type_id_t)kqvm_reader_u32(r);
            if (r->error || p->fsigs[i].owner < KQVM_USER_TYPE_ID_START || p->fsigs[i].function_type < KQVM_USER_TYPE_ID_START) return 0;
        }
    }
    p->fsig_count = count;
    return !r->error;
}

/* The content of a `tnam` block (doc/format/rtti.md section 9 bis): count, then per entry, in
 * increasing type id, the type and the name the source writes for it, in the string pool. For
 * display only: an entry for a type the table does not hold is dropped (kqvm_rtti_set_written_name);
 * only a block cut short, or ids out of order, is malformed. */
static int kqvm_parse_written_names(kqvm_reader_t* r, kqvm_program_t* p) {
    uint32_t count = kqvm_reader_count(r, 8);
    if (r->error) return 0;
    uint32_t last = 0;
    for (uint32_t i = 0; i < count; i++) {
        uint32_t type_id = kqvm_reader_u32(r);
        uint32_t name_idx = kqvm_reader_u32(r);
        if (r->error || (i > 0 && type_id <= last)) return 0;
        last = type_id;
        (void)kqvm_rtti_set_written_name(&p->rtti, (kqvm_type_id_t)type_id, name_idx);
    }
    return !r->error;
}

/* The tagged blocks after the fields table, up to the end of the section (doc/format/rtti.md
 * section 9 bis): a tag of 4 ASCII bytes, a u32 length, the content. A known block is read
 * within its length and what it holds past what this reader knows is skipped; an unknown
 * block is skipped when its tag starts with a lowercase letter (optional) and refuses the
 * section otherwise (required: it changes what the code means). A known block twice is
 * malformed. */
static int kqvm_parse_blocks(kqvm_reader_t* r, kqvm_program_t* p) {
    int seen_impt = 0, seen_rcvr = 0, seen_xcls = 0, seen_ownt = 0, seen_fsig = 0, seen_tnam = 0;
    while (r->pos < r->size) {
        const uint8_t* tag = kqvm_reader_bytes(r, 4);
        uint32_t length = kqvm_reader_u32(r);
        if (r->error || tag == NULL || (size_t)length > r->size - r->pos) {
            return 0;
        }
        kqvm_reader_t block;
        kqvm_reader_init(&block, r->data + r->pos, length);
        r->pos += length;
        if (memcmp(tag, "IMPT", 4) == 0) {
            if (seen_impt++ || !kqvm_parse_imports(&block, p)) return 0;
        } else if (memcmp(tag, "RCVR", 4) == 0) {
            if (seen_rcvr++ || !kqvm_parse_receivers(&block, p)) return 0;
        } else if (memcmp(tag, "XCLS", 4) == 0) {
            if (seen_xcls++ || !kqvm_parse_exclusives(&block, p)) return 0;
        } else if (memcmp(tag, "OWNT", 4) == 0) {
            if (seen_ownt++ || !kqvm_parse_owned(&block, p)) return 0;
        } else if (memcmp(tag, "fsig", 4) == 0) {
            if (seen_fsig++ || !kqvm_parse_fsigs(&block, p)) return 0;
        } else if (memcmp(tag, "tnam", 4) == 0) {
            if (seen_tnam++ || !kqvm_parse_written_names(&block, p)) return 0;
        } else if (!(tag[0] >= 'a' && tag[0] <= 'z')) {
            return 0;
        }
    }
    return 1;
}

/* ---- the RTTI section ---------------------------------------------------- */

/* A global given a string constant (`var base : string = ""`) is typed POOL by the linker: its
 * datum is the constant's address. The program may store a heap string there: as a POOL slot
 * the collector neither marks nor moves it (fs/permissions lost its base directory). Typed
 * STRING, it is a root like any string global; a pool address in it is no heap object, which
 * the marker and the compactor leave alone. */
static int kqvm_retype_pool_globals(kqvm_rtti_table_t* rtti) {
    for (size_t i = 0; i < rtti->global_count; i++) {
        if (rtti->globals[i].type_id == KQVM_TYPE_POOL) {
            ((kqvm_global_desc_t*)rtti->globals)[i].type_id = KQVM_TYPE_STRING;
        }
    }
    return 1;
}

/* `capacity`: the table's first capacity -- the program's, `kqvm --type-table` (it is not
 * reallocated once the program runs); a library's own table, which only its import reads,
 * the default, grown as its ids need. */
static kqvm_load_status_t kqvm_parse_rtti(const uint8_t* data, size_t size, kqvm_program_t* p,
                                         uint64_t data_base, uint64_t bss_base, uint64_t pool_base, size_t capacity) {
    kqvm_reader_t r;
    kqvm_reader_init(&r, data, size);
    if (!kqvm_reader_magic(&r, "RTTI")) {
        return KQVM_LOAD_ERR_BAD_RTTI;
    }
    uint32_t globals_count = kqvm_reader_u32(&r);
    uint32_t functions_count = kqvm_reader_u32(&r);
    uint32_t pool_constants_count = kqvm_reader_u32(&r);
    if (r.error) {
        return KQVM_LOAD_ERR_BAD_RTTI;
    }
    if (!kqvm_rtti_init(&p->rtti, capacity)) {                    /* larger as the ids need */
        return KQVM_LOAD_ERR_OUT_OF_MEMORY;
    }
    /* A global's address is its segment base plus its offset: DATA at 0, BSS
     * after DATA and POOL (rtti.md section 6); the pool constants table is
     * not needed (K[] carries the addresses). */
    if (!kqvm_parse_string_pool(&r, &p->rtti) ||
        !kqvm_parse_type_registry(&r, &p->rtti) ||
        !kqvm_rtti_sizes_acyclic(&p->rtti) ||          /* before any size is computed */
        !kqvm_parse_globals_table(&r, globals_count, &p->rtti, data_base, bss_base) ||
        !kqvm_retype_pool_globals(&p->rtti) ||
        !kqvm_read_pool_constants_table(&r, pool_constants_count, NULL, NULL) ||
        !kqvm_parse_functions(&r, functions_count, p, pool_base) ||
        !kqvm_parse_fields(&r, p) ||
        !kqvm_rtti_class_parents_ok(&p->rtti) ||
        !kqvm_parse_blocks(&r, p)) {
        return KQVM_LOAD_ERR_BAD_RTTI;
    }
    char why[512];
    if (!kqvm_rtti_interfaces_filled(&p->rtti, 0, p->rtti.used, why, sizeof(why))) {
        char msg[600];
        snprintf(msg, sizeof(msg), "kqvm: %s\n", why);
        pal_print_err(msg);
        return KQVM_LOAD_ERR_BAD_RTTI;
    }
    return KQVM_LOAD_OK;
}

/* The functions `module` holds at `fnref` (module id, index), among the program's
 * libraries; NULL when the reference names nothing loaded. */
static const kqvm_fn_t* kqvm_fn_of_fnref(kqvm_dynlib_registry_t* reg, uint64_t fnref) {
    uint32_t id = KQVM_FNREF_MODULE(fnref), idx = KQVM_FNREF_INDEX(fnref);
    kqvm_dynlib_t* lib = id != 0 ? kqvm_dynlib_by_id(reg, id) : NULL;
    if (lib == NULL || lib->prog == NULL || idx >= lib->prog->prog.fn_count) {
        return NULL;
    }
    return &lib->prog->fns[idx];
}

int kqvm_program_bind_imports(kqvm_program_t* prog, kqvm_dynlib_registry_t* reg, char* why, size_t why_size) {
    if (prog->import_count == 0) {
        return 1;
    }
    if (prog->imports == NULL) {
        prog->imports = (const kqvm_fn_t**)pal_alloc_zeroed(sizeof(kqvm_fn_t*) * prog->import_count);
        if (prog->imports == NULL) {
            snprintf(why, why_size, "out of memory");
            return 0;
        }
    }
    uint64_t* refs = (uint64_t*)pal_alloc_zeroed(sizeof(uint64_t) * prog->import_count);
    if (refs == NULL) {
        snprintf(why, why_size, "out of memory");
        return 0;
    }
    for (uint32_t i = 0; i < prog->import_count; i++) {
        uint64_t addr = 0;
        kqvm_dynlib_t* owner = NULL;
        const kqvm_dynlib_export_t* exp = NULL;
        if (reg == NULL || !kqvm_dynlib_resolve_symbol(reg, prog->import_names[i], "", &addr, &owner, &exp) ||
            exp->symbol_type != KQVM_DYNSYM_FUNCTION || owner->prog == NULL) {
            snprintf(why, why_size, "the function '%s' is exported by no library loaded", prog->import_names[i]);
            pal_free(refs);
            return 0;
        }
        const kqvm_fn_t* fn = kqvm_fn_of_fnref(reg, addr);
        if (fn == NULL) {
            snprintf(why, why_size, "the function '%s' of %s is out of its table", prog->import_names[i], owner->name);
            pal_free(refs);
            return 0;
        }
        prog->imports[i] = fn;
        refs[i] = addr;
    }
    for (uint32_t i = 0; i < prog->kreloc_count; i++) {
        const kqvm_kreloc_t* x = &prog->krelocs[i];
        if (x->fn >= prog->prog.fn_count || x->k >= prog->fns[x->fn].k_count || x->import >= prog->import_count) {
            snprintf(why, why_size, "a K[] relocation names no entry");
            pal_free(refs);
            return 0;
        }
        kqvm_slot_t* k = (kqvm_slot_t*)&prog->fns[x->fn].k[x->k];
        k->tag = KQVM_TYPE_ADDRESS;
        k->v.u = refs[x->import];
    }
    pal_free(refs);
    prog->prog.imports = prog->imports;
    prog->prog.import_count = prog->import_count;
    return 1;
}

/* A K[] constant of a function type holds the function's index (doc/format/rtti.md): made the
 * reference KQVM_FNREF(module_id, index), bit 60 set, as `loadfn` makes one -- a function value is
 * then never 0, which is nil (`callr` throws NullPointerException on it). A nil constant of a
 * reference type (`k_nil`, value 0) is not of a function type and stays 0. */
static void kqvm_program_function_refs(kqvm_program_t* prog, const kqvm_rtti_table_t* rtti, uint32_t module_id) {
    for (uint32_t f = 0; f < prog->prog.fn_count; f++) {
        kqvm_fn_t* fn = &prog->fns[f];
        for (uint32_t i = 0; i < fn->k_count; i++) {
            kqvm_slot_t* k = (kqvm_slot_t*)&fn->k[i];
            if (k->tag < KQVM_USER_TYPE_ID_START || (k->v.u & KQVM_FNREF_BIT) != 0) continue;
            const kqvm_type_desc_t* d = kqvm_rtti_get_true(rtti, (kqvm_type_id_t)k->tag);
            if (d != NULL && d->kind == KQVM_TDK_FUNCTION) k->v.u = KQVM_FNREF(module_id, (uint32_t)k->v.u);
        }
    }
}

/* The slot counts that depend on the types, read from `rtti` (the program's own table; a
 * library's once its types are imported) once the types are known: the payload slots of
 * each composite result, and the parameter slots of each function -- the record counts
 * the parameters (`fn->params`), the VM zeroes the window from the slot after the last
 * parameter's slots (`fn->param_count`): a by-value composite parameter takes its tag
 * slot and its payload slots. 0: a width unknown, or a parameter beyond the frame. */
static int kqvm_program_is_variant(const kqvm_rtti_table_t* rtti, kqvm_type_id_t t) {
    const kqvm_type_desc_t* d = kqvm_rtti_get_true(rtti, t);
    return d != NULL && d->kind == KQVM_TDK_VARIANT;
}

static int kqvm_program_slot_counts(kqvm_program_t* prog, const kqvm_rtti_table_t* rtti) {
    for (uint32_t f = 0; f < prog->prog.fn_count; f++) {
        kqvm_fn_t* fn = &prog->fns[f];
        static int trace_sc = -1;
        if (trace_sc < 0) trace_sc = getenv("KQVM_TRACE_DYNLIB") != NULL;
        if (fn->ret_slots != 0) {
            uint32_t width = kqvm_rtti_type_size(rtti, fn->return_type);
            if (width == 0) {
                if (trace_sc) fprintf(stderr, "kqvm: slot counts: function %u (%s) returns type %u of no size\n", (unsigned)f, kqvm_rtti_string(&prog->rtti, fn->name_idx), (unsigned)fn->return_type);
                return 0;
            }
            fn->ret_slots = (uint8_t)((width + 15u) / 16u);
        }
        uint32_t slots = 0;
        for (uint32_t i = 0; i < fn->params; i++) {
            const kqvm_local_t* p = &fn->locals[i];
            uint32_t n = 1;
            /* a struct or a tuple takes its payload slots after its tag slot; a variant is a value
             * composite to the RTTI but lives in one slot (its arm's value tagged by the arm) */
            if (p->type_id >= KQVM_USER_TYPE_ID_START && kqvm_rtti_is_value_composite(rtti, p->type_id) &&
                !kqvm_program_is_variant(rtti, p->type_id)) {
                uint32_t width = kqvm_rtti_type_size(rtti, p->type_id);
                if (width == 0) {
                    if (trace_sc) fprintf(stderr, "kqvm: slot counts: function %u (%s) parameter %u of type %u of no size\n", (unsigned)f, kqvm_rtti_string(&prog->rtti, fn->name_idx), (unsigned)i, (unsigned)p->type_id);
                    return 0;
                }
                n += (width + 15u) / 16u;
            }
            if ((uint32_t)p->slot + n > slots) {
                slots = (uint32_t)p->slot + n;
            }
        }
        if (slots > fn->frame_size) {
            if (trace_sc) fprintf(stderr, "kqvm: slot counts: function %u (%s): %u parameter slots in a frame of %u\n", (unsigned)f, kqvm_rtti_string(&prog->rtti, fn->name_idx), (unsigned)slots, (unsigned)fn->frame_size);
            return 0;
        }
        fn->param_count = (uint8_t)slots;
    }
    return 1;
}

/* The heap of a program that declares none, run without --heap-size nor KOLOQ_VM_HEAP_SIZE. */
#define KQVM_PROGRAM_DEFAULT_HEAP_SIZE (1024u * 1024u)

/* ---- the load ------------------------------------------------------------ */

/* `name\nversion` of the first `package_data` record ("" without one), and the `bus_data`
 * record's lines ("" without one), copied from `meta` into `prog`. Returns 0 out of memory. */
static int kqvm_program_keep_identity(kqvm_program_t* prog, const kqvm_meta_t* meta) {
    const char* name = meta->package_name != NULL ? meta->package_name : "";
    const char* version = meta->package_version != NULL ? meta->package_version : "";
    size_t name_len = strlen(name);
    size_t version_len = strlen(version);
    size_t len = meta->package_name != NULL ? name_len + 1 + version_len : 0;
    prog->package_text = (char*)pal_alloc(len + 1);
    if (prog->package_text == NULL) {
        return 0;
    }
    if (meta->package_name != NULL) {
        memcpy(prog->package_text, name, name_len);
        prog->package_text[name_len] = '\n';
        memcpy(prog->package_text + name_len + 1, version, version_len);
    }
    prog->package_text[len] = '\0';
    const char* bus = meta->bus_names != NULL ? meta->bus_names : "";
    size_t bus_len = strlen(bus);
    prog->bus_text = (char*)pal_alloc(bus_len + 1);
    if (prog->bus_text == NULL) {
        return 0;
    }
    memcpy(prog->bus_text, bus, bus_len + 1);
    prog->prog.package = prog->package_text;
    prog->prog.bus_names = prog->bus_text;
    return 1;
}

kqvm_load_status_t kqvm_load_kqx_bytes(kqvm_program_t* prog, const uint8_t* data, size_t size,
                                       size_t heap_size, size_t stack_size) {
    memset(prog, 0, sizeof(*prog));

    kqvm_reader_t r;
    kqvm_reader_init(&r, data, size);
    kqvm_kqx_header_t h;
    kqvm_load_status_t st = kqvm_parse_header(&r, &h);
    if (st != KQVM_LOAD_OK) {
        return st;
    }
    if (h.version_major != 2) {
        return KQVM_LOAD_ERR_BAD_VERSION; /* another major version is not this VM's format */
    }
    memcpy(prog->abi, h.abi, sizeof prog->abi);
    if (!kqvm_abi_accepts(kqvm_abi_identity(), h.abi)) {
        return KQVM_LOAD_ERR_BAD_ABI;
    }
    if (heap_size == 0) {
        /* no heap given: the one the program declares (kqc --heap-size), else the VM's default */
        heap_size = h.heap_size > 0 ? (size_t)h.heap_size : KQVM_PROGRAM_DEFAULT_HEAP_SIZE;
    }
    if (h.stack_size > stack_size) {
        stack_size = (size_t)h.stack_size;
    }
    if ((size_t)h.data_offset + h.data_size > size ||
        (size_t)h.pool_offset + h.pool_size > size ||
        (size_t)h.text_offset + h.text_size > size ||
        (h.rtti_size > 0 && (size_t)h.rtti_offset + h.rtti_size > size) ||
        (h.metadata_size > 0 && (size_t)h.metadata_offset + h.metadata_size > size)) {
        return KQVM_LOAD_ERR_TRUNCATED;
    }
    if ((h.text_size & 3u) != 0) {
        return KQVM_LOAD_ERR_BAD_TEXT; /* TEXT is words */
    }

    /* TEXT: words, read little-endian into host order */
    prog->text_words = h.text_size / 4u;
    prog->text = (uint32_t*)pal_alloc(h.text_size > 0 ? h.text_size : 4);
    if (prog->text == NULL) {
        memset(prog, 0, sizeof(*prog));
        return KQVM_LOAD_ERR_OUT_OF_MEMORY;
    }
    for (size_t i = 0; i < prog->text_words; i++) {
        const uint8_t* b = data + h.text_offset + 4u * i;
        prog->text[i] = (uint32_t)b[0] | ((uint32_t)b[1] << 8) | ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
    }
    prog->entry_point = h.entry_point;

    if (h.rtti_size > 0) {
        st = kqvm_parse_rtti(data + h.rtti_offset, h.rtti_size, prog, 0, (uint64_t)h.data_size + h.pool_size, h.data_size,
                            kqvm_dynlib_type_table());
        if (st != KQVM_LOAD_OK) {
            char abi[sizeof prog->abi];
            memcpy(abi, prog->abi, sizeof abi);
            kqvm_program_destroy(prog);
            memcpy(prog->abi, abi, sizeof abi);
            return st;
        }
    } else if (!kqvm_rtti_init(&prog->rtti, 0)) {
        pal_free(prog->text);
        memset(prog, 0, sizeof(*prog));
        return KQVM_LOAD_ERR_OUT_OF_MEMORY;
    }
    kqvm_rtti_mark_exclusive(&prog->rtti, prog->exclusives, prog->exclusive_count, 0, prog->rtti.used);
    if (!kqvm_rtti_add_fsigs(&prog->rtti, prog->fsigs, prog->fsig_count)) {
        kqvm_program_destroy(prog);
        return KQVM_LOAD_ERR_OUT_OF_MEMORY;
    }
    kqvm_rtti_freeze(&prog->rtti);
    prog->prog.rtti = &prog->rtti;
    if (!kqvm_program_slot_counts(prog, &prog->rtti)) {
        kqvm_program_destroy(prog);
        return KQVM_LOAD_ERR_BAD_RTTI;
    }
    kqvm_program_function_refs(prog, &prog->rtti, 0);

    /* the entry function: the one that starts at entry_point */
    prog->prog.entry = UINT32_MAX;
    for (uint32_t f = 0; f < prog->prog.fn_count; f++) {
        if (prog->fns[f].start == prog->entry_point) {
            prog->prog.entry = f;
            break;
        }
    }
    if (prog->prog.entry == UINT32_MAX) {
        kqvm_program_destroy(prog);
        return KQVM_LOAD_ERR_BAD_TEXT;
    }
    {
        char why[600];
        if (!kqvm_verify_load(&prog->prog, prog->import_count, (uint32_t)prog->rtti.global_count, "the program", why, sizeof why)) {
            pal_print_err("kqvm: ");
            pal_print_err(why);
            pal_print_err("\n");
            kqvm_program_destroy(prog);
            return KQVM_LOAD_ERR_BAD_CODE;
        }
    }

    if (h.debug_size > 0 && (size_t)h.debug_offset + (size_t)h.debug_size <= size) {
        kqvm_debug_parse(data + h.debug_offset, h.debug_size, &prog->debug);
    }

    /* The arena, with the `.kqd` region (--dynlib-size) and its registry: a dynamic
     * library's types are imported into this program's table, its functions reached
     * by references of its module id (doc/format/kqd.md). */
    size_t dynlib_size = kqvm_dynlib_region_size();
    st = kqvm_mem_arena_init(&prog->mem, data + h.data_offset, h.data_size, data + h.pool_offset, h.pool_size,
                            h.bss_size, dynlib_size, kqvm_frozen_region_size(), heap_size, stack_size);
    if (st != KQVM_LOAD_OK) {
        kqvm_program_destroy(prog);
        if (st == KQVM_LOAD_ERR_OUT_OF_MEMORY) {
            prog->refused_heap = heap_size; /* the message says which heap the machine refused */
        }
        return st;
    }
    if (dynlib_size > 0) {
        prog->dynlibs = (kqvm_dynlib_registry_t*)pal_alloc(sizeof(kqvm_dynlib_registry_t));
        pal_mutex_t* mutex = pal_mutex_create();
        if (prog->dynlibs == NULL || mutex == NULL) {
            if (mutex != NULL) pal_mutex_destroy(mutex);
            pal_free(prog->dynlibs);
            prog->dynlibs = NULL;
            kqvm_program_destroy(prog);
            return KQVM_LOAD_ERR_OUT_OF_MEMORY;
        }
        kqvm_dynlib_registry_init(prog->dynlibs, prog->mem.buf + prog->mem.dynlib_base,
                                 (uint64_t)prog->mem.dynlib_base, prog->mem.dynlib_size);
        prog->dynlibs->mutex = mutex;
        kqvm_dynlib_registry_attach_program(prog->dynlibs, &prog->rtti);
        prog->dynlibs->program_module = &prog->prog;
        prog->prog.dynlibs = prog->dynlibs;
    }
    /* The APIs the program was compiled against (L8), checked against every `.kqd` it
     * loads (dynlib_load.c's dl_check_apis), as loader.c reads them: a malformed section
     * is refused, with or without a `.kqd` region. */
    kqvm_meta_t meta;
    char why[512];
    if (!kqvm_meta_read(data + h.metadata_offset, h.metadata_size, &meta, why, sizeof(why))) {
        pal_print_err("kqvm: ");
        pal_print_err(why);
        pal_print_err("\n");
        kqvm_program_destroy(prog);
        return KQVM_LOAD_ERR_BAD_METADATA;
    }
    /* The package and the names on the bus `lang.vm` gives (vm_natives.c), kept by the program. */
    if (!kqvm_program_keep_identity(prog, &meta)) {
        kqvm_meta_destroy(&meta);
        kqvm_program_destroy(prog);
        return KQVM_LOAD_ERR_OUT_OF_MEMORY;
    }
    if (prog->dynlibs != NULL) {
        prog->dynlibs->program_meta = meta;
    } else {
        kqvm_meta_destroy(&meta);
    }
    /* What the program depends on of each library (doc/format/compat.md), checked when that
     * library is loaded: read now, so that a malformed section, or one of a later version,
     * refuses the program before it runs, with or without a `.kqd` region. */
    if (h.compat_size > 0) {
        kqvm_compat_t compat;
        if ((uint64_t)h.compat_offset + h.compat_size > size) {
            snprintf(why, sizeof why, "error[KQVM-E203]: malformed COMPAT section: out of the file");
        }
        if ((uint64_t)h.compat_offset + h.compat_size > size ||
            !kqvm_compat_read(data + h.compat_offset, h.compat_size, &compat, why, sizeof why)) {
            pal_print_err("kqvm: ");
            pal_print_err(why);
            pal_print_err("\n");
            kqvm_program_destroy(prog);
            return KQVM_LOAD_ERR_BAD_METADATA;
        }
        if (prog->dynlibs != NULL) {
            prog->dynlibs->program_compat = compat;
        } else {
            kqvm_compat_free(&compat);
        }
    }
    kqvm_dynlib_load_hook = kqvm_dynlib_load_program;
    return KQVM_LOAD_OK;
}

kqvm_load_status_t kqvm_load_kqx_file(kqvm_program_t* prog, const char* path,
                                      size_t heap_size, size_t stack_size) {
    uint8_t* data = NULL;
    size_t size = 0;
    memset(prog, 0, sizeof(*prog));
    if (!pal_read_file(path, &data, &size)) {
        return KQVM_LOAD_ERR_FILE;
    }
    kqvm_load_status_t st = kqvm_load_kqx_bytes(prog, data, size, heap_size, stack_size);
    pal_free(data);
    if (st == KQVM_LOAD_OK && prog->dynlibs != NULL) {
        kqvm_binary_file_note(&prog->dynlibs->program_file, path, size);
        /* the name the API messages give the program (loader.c) */
        const char* base = kqvm_meta_base_name(path);
        prog->dynlibs->program_name = (char*)pal_alloc(strlen(base) + 1);
        if (prog->dynlibs->program_name != NULL) {
            memcpy(prog->dynlibs->program_name, base, strlen(base) + 1);
        }
    }
    return st;
}

void kqvm_program_destroy(kqvm_program_t* prog) {
    kqvm_debug_destroy(&prog->debug);
    if (prog->dynlibs != NULL) {
        kqvm_dynlib_registry_destroy(prog->dynlibs);
        pal_free(prog->dynlibs);
        prog->dynlibs = NULL;
    }
    if (prog->mem.buf != NULL) {
        kqvm_mem_destroy(&prog->mem);
    }
    if (prog->fns != NULL) {
        for (uint32_t f = 0; f < prog->prog.fn_count; f++) {
            kqvm_fn_free(&prog->fns[f]);
        }
        pal_free(prog->fns);
    }
    pal_free(prog->fields);
    pal_free(prog->text);
    pal_free(prog->dep_names);
    pal_free(prog->import_names);
    pal_free(prog->krelocs);
    pal_free(prog->imports);
    pal_free(prog->receivers);
    pal_free(prog->exclusives);
    pal_free(prog->fsigs);
    pal_free(prog->owned);
    pal_free(prog->package_text);
    pal_free(prog->bus_text);
    kqvm_rtti_destroy(&prog->rtti);
    memset(prog, 0, sizeof(*prog));
}

/* ---- a dynamic library (dynlib.h, doc/format/kqd.md) ----------------------- */

static void kqvm_dynlib_free_program(kqvm_dynlib_t* lib) {
    if (lib->prog != NULL) {
        kqvm_program_destroy(lib->prog);
        pal_free(lib->prog);
        lib->prog = NULL;
    }
}

kqvm_dynlib_status_t kqvm_dynlib_load_program(kqvm_dynlib_registry_t* reg, kqvm_dynlib_t* lib, const uint8_t* data,
                                     size_t size, const kqvm_dynlib_header_t* h, int phase) {
    (void)reg;
    if (phase == 0) {
        if ((h->text_size & 3u) != 0 || (size_t)h->text_off + h->text_size > size ||
            (h->rtti_size > 0 && (size_t)h->rtti_off + h->rtti_size > size)) {
            return KQVM_DYNLIB_ERR_BAD_FORMAT;
        }
        kqvm_program_t* p = (kqvm_program_t*)pal_alloc_zeroed(sizeof(kqvm_program_t));
        if (p == NULL) {
            return KQVM_DYNLIB_ERR_OUT_OF_MEMORY;
        }
        p->text_words = h->text_size / 4u;
        p->text = (uint32_t*)pal_alloc(h->text_size > 0 ? h->text_size : 4);
        if (p->text == NULL) {
            pal_free(p);
            return KQVM_DYNLIB_ERR_OUT_OF_MEMORY;
        }
        for (size_t i = 0; i < p->text_words; i++) {
            const uint8_t* b = data + h->text_off + 4u * i;
            p->text[i] = (uint32_t)b[0] | ((uint32_t)b[1] << 8) | ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
        }
        kqvm_load_status_t st = KQVM_LOAD_OK;
        if (h->rtti_size > 0) {
            st = kqvm_parse_rtti(data + h->rtti_off, h->rtti_size, p, lib->data_address, lib->bss_address, lib->pool_address,
                                KQVM_DYNLIB_DEFAULT_TYPE_TABLE);
        } else if (!kqvm_rtti_init(&p->rtti, 0)) {
            st = KQVM_LOAD_ERR_OUT_OF_MEMORY;
        }
        if (st != KQVM_LOAD_OK) {
            if (getenv("KQVM_TRACE_DYNLIB") != NULL) fprintf(stderr, "kqvm: dynlib %s first call: RTTI section refused (%d)\n", lib->name, (int)st);
            kqvm_program_destroy(p);
            pal_free(p);
            return st == KQVM_LOAD_ERR_OUT_OF_MEMORY ? KQVM_DYNLIB_ERR_OUT_OF_MEMORY : KQVM_DYNLIB_ERR_BAD_FORMAT;
        }
        kqvm_rtti_freeze(&p->rtti);
        p->prog.rtti = &p->rtti;
        p->prog.id = lib->id;
        p->prog.dynlibs = reg;
        lib->prog = p;
        lib->rtti = p->rtti;          /* the engine's import reads the library's table here */
        lib->rtti_shared = 1;
        lib->free_program = kqvm_dynlib_free_program;
        return KQVM_DYNLIB_OK;
    }
    /* the second call (`phase` == 1): the types are imported (lib->type_map); the program's table is the
     * reference from now on, the library's functions, fields and K[] entries speak
     * its ids */
    kqvm_program_t* p = lib->prog;
    if (p == NULL) {
        return KQVM_DYNLIB_ERR_BAD_FORMAT;
    }
    static int trace_dl = -1;
    if (trace_dl < 0) trace_dl = getenv("KQVM_TRACE_DYNLIB") != NULL;
    if (trace_dl) fprintf(stderr, "kqvm: dynlib %s second call: %u functions, %u imports, %u relocs\n", lib->name,
                          (unsigned)p->prog.fn_count, (unsigned)lib->import_count, (unsigned)lib->reloc_count);
    for (uint32_t f = 0; f < p->prog.fn_count; f++) {
        kqvm_fn_t* fn = &p->fns[f];
        fn->return_type = kqvm_dynlib_map_type(lib, fn->return_type);
        for (uint32_t i = 0; i < fn->local_count; i++) {
            ((kqvm_local_t*)fn->locals)[i].type_id = kqvm_dynlib_map_type(lib, fn->locals[i].type_id);
        }
        for (uint32_t i = 0; i < fn->try_count; i++) {
            if (fn->tries[i].exc_type != 0) {
                ((kqvm_try_t*)fn->tries)[i].exc_type = kqvm_dynlib_map_type(lib, fn->tries[i].exc_type);
            }
        }
    }
    for (uint32_t i = 0; i < p->prog.field_count; i++) {
        p->fields[i].owner_type = kqvm_dynlib_map_type(lib, p->fields[i].owner_type);
        p->fields[i].type_id = kqvm_dynlib_map_type(lib, p->fields[i].type_id);
    }
    for (uint32_t i = 0; i < p->receiver_count; i++) {
        p->receivers[i].class_type = kqvm_dynlib_map_type(lib, p->receivers[i].class_type);
        p->receivers[i].signal_type = kqvm_dynlib_map_type(lib, p->receivers[i].signal_type);
    }
    /* its exclusive classes in the program's table, then what rule 4 adds among its new types (a
     * subclass of a class of the program, a field holding one) */
    for (uint32_t i = 0; i < p->exclusive_count; i++) {
        p->exclusives[i] = kqvm_dynlib_map_type(lib, p->exclusives[i]);
    }
    if (reg != NULL && reg->program_rtti != NULL) {
        kqvm_rtti_mark_exclusive(reg->program_rtti, p->exclusives, p->exclusive_count, lib->type_lo, lib->type_hi);
    }
    /* the signatures of its function values, in the program's table's ids */
    if (reg != NULL && reg->program_rtti != NULL && p->fsig_count > 0) {
        kqvm_fsig_t* mapped = (kqvm_fsig_t*)pal_alloc(sizeof(kqvm_fsig_t) * p->fsig_count);
        if (mapped == NULL) {
            return KQVM_DYNLIB_ERR_OUT_OF_MEMORY;
        }
        for (uint32_t i = 0; i < p->fsig_count; i++) {
            mapped[i].owner = kqvm_dynlib_map_type(lib, p->fsigs[i].owner);
            mapped[i].member = p->fsigs[i].member;
            mapped[i].function_type = kqvm_dynlib_map_type(lib, p->fsigs[i].function_type);
        }
        int added = kqvm_rtti_add_fsigs(reg->program_rtti, mapped, p->fsig_count);
        pal_free(mapped);
        if (!added) {
            return KQVM_DYNLIB_ERR_OUT_OF_MEMORY;
        }
    }
    /* the imports of its KQDL table: `callx` calls them by index; each
     * was resolved by the registry (dl_resolve_imports) to a function reference */
    if (lib->import_count > 0) {
        const kqvm_fn_t** imports = (const kqvm_fn_t**)pal_alloc_zeroed(sizeof(kqvm_fn_t*) * lib->import_count);
        if (imports == NULL) {
            return KQVM_DYNLIB_ERR_OUT_OF_MEMORY;
        }
        for (size_t i = 0; i < lib->import_count; i++) {
            if (lib->imports[i].symbol_type != KQVM_DYNSYM_FUNCTION) {
                pal_free(imports);
                return KQVM_DYNLIB_ERR_UNSUPPORTED;   /* a version 2 library imports functions only */
            }
            uint64_t ref = lib->imports[i].resolved_address;
            imports[i] = KQVM_FNREF_MODULE(ref) == lib->id && KQVM_FNREF_INDEX(ref) < p->prog.fn_count
                       ? &p->fns[(uint32_t)ref] : kqvm_fn_of_fnref(reg, ref);
            if (imports[i] == NULL && lib->imports[i].binding == KQVM_DYNBIND_STRONG) {
                pal_free(imports);
                return KQVM_DYNLIB_ERR_SYMBOL;
            }
        }
        p->imports = imports;
        p->import_count = (uint32_t)lib->import_count;
        p->prog.imports = imports;
        p->prog.import_count = (uint32_t)lib->import_count;
    }
    for (size_t i = 0; i < lib->reloc_count; i++) {
        const kqvm_dynlib_reloc_t* x = &lib->relocs[i];
        if (x->section != KQVM_DYNSECT_KPOOL) {
            continue;
        }
        if (x->offset >= p->prog.fn_count || x->addend < 0 || (uint32_t)x->addend >= p->fns[x->offset].k_count) {
            if (trace_dl) fprintf(stderr, "kqvm: dynlib %s: K[] relocation %u names function %u entry %d (of %u functions)\n", lib->name,
                                  (unsigned)i, (unsigned)x->offset, (int)x->addend, (unsigned)p->prog.fn_count);
            return KQVM_DYNLIB_ERR_BAD_FORMAT;
        }
        kqvm_slot_t* k = (kqvm_slot_t*)&p->fns[x->offset].k[x->addend];
        if (x->reloc_type == KQVM_DYNRELOC_TYPE_ID) {
            k->v.u = kqvm_dynlib_map_type(lib, (kqvm_type_id_t)k->v.u);
        } else if (x->reloc_type == KQVM_DYNRELOC_TEXT_BASE_OFFSET) {
            k->tag = KQVM_TYPE_ADDRESS;
            /* a function of the library (symbol UINT32_MAX: its index in K[]), or an
             * imported one (symbol < import_count: the import's resolved reference) */
            k->v.u = x->symbol_idx < lib->import_count ? lib->imports[x->symbol_idx].resolved_address
                                                       : KQVM_FNREF(lib->id, (uint32_t)k->v.u);
        } else {
            return KQVM_DYNLIB_ERR_UNSUPPORTED;
        }
    }
    const kqvm_rtti_table_t* program_rtti = reg->program_rtti != NULL ? reg->program_rtti : &p->rtti;
    if (!kqvm_program_slot_counts(p, program_rtti)) {
        if (trace_dl) fprintf(stderr, "kqvm: dynlib %s: the slot counts of its functions could not be computed (a type unknown to the program's table)\n", lib->name);
        return KQVM_DYNLIB_ERR_BAD_FORMAT;
    }
    if (!kqvm_verify_load(&p->prog, (uint32_t)lib->import_count, (uint32_t)p->rtti.global_count, lib->name,
                         reg->error_detail, sizeof(reg->error_detail))) {
        return KQVM_DYNLIB_ERR_BAD_CODE;
    }
    return KQVM_DYNLIB_OK;
}
