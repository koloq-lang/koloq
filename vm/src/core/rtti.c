/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
#include "kqvm/rtti.h"

#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include "kqvm/names.h"
#include "kqvm/pal.h"
#if defined(_MSC_VER)
#include <intrin.h>
#endif

/* A table of this size or more is reserved, its pages committed as its entries are written:
 * the program's (`kqvm --type-table`, 2^20 entries by default) would otherwise be charged in
 * full where the system does not over-commit (Windows). */
#define KQVM_RTTI_RESERVE_BYTES ((size_t)1 << 20)
#define KQVM_RTTI_COMMIT_STEP ((size_t)64 << 10)

static const kqvm_type_desc_t kqvm_rtti_none_desc = {0};

static size_t kqvm_rtti_round_up(size_t bytes, size_t limit) {
    size_t r = (bytes + KQVM_RTTI_COMMIT_STEP - 1) / KQVM_RTTI_COMMIT_STEP * KQVM_RTTI_COMMIT_STEP;
    return r < limit ? r : limit;
}

static void kqvm_rtti_release_entries(kqvm_rtti_table_t* table) {
    if (table->entries == NULL) {
        return;
    }
    if (table->reserved) {
        pal_mem_release(table->entries, sizeof(kqvm_type_desc_t) * table->capacity);
    } else {
        pal_free(table->entries);
    }
    table->entries = NULL;
}

static void kqvm_rtti_release_facts(kqvm_rtti_table_t* table) {
    if (table->facts == NULL) {
        return;
    }
    if (table->reserved) {
        pal_mem_release(table->facts, sizeof(kqvm_type_facts_t) * table->capacity);
    } else {
        pal_free(table->facts);
    }
    table->facts = NULL;
}

int kqvm_rtti_commit(kqvm_rtti_table_t* table, size_t count) {
    if (count > table->capacity) {
        count = table->capacity;
    }
    if (!table->reserved || count <= table->committed) {
        return 1;
    }
    size_t bytes = kqvm_rtti_round_up(sizeof(kqvm_type_desc_t) * count, sizeof(kqvm_type_desc_t) * table->capacity);
    if (!pal_mem_commit(table->entries, 0, bytes)) {
        return 0;
    }
    size_t committed = bytes / sizeof(kqvm_type_desc_t);
    if (committed > table->capacity) {
        committed = table->capacity;
    }
    if (table->facts != NULL &&
        !pal_mem_commit(table->facts, 0,
                        kqvm_rtti_round_up(sizeof(kqvm_type_facts_t) * committed,
                                          sizeof(kqvm_type_facts_t) * table->capacity))) {
        return 0;
    }
    KQVM_RTTI_COMMITTED_SET(table, committed);
    return 1;
}

int kqvm_rtti_init(kqvm_rtti_table_t* table, size_t capacity) {
    table->fsigs = NULL;
    table->fsig_count = 0;
    table->fsig_cap = 0;
    table->functions = NULL;
    table->function_count = 0;
    table->globals = NULL;
    table->global_count = 0;
    table->strings = NULL;
    table->string_count = 0;
    table->facts = NULL;
    table->facts_valid = 0;
    KQVM_RTTI_FACTS_SET(table, 0);
    table->name_index = NULL;
    table->name_index_size = 0;
    table->trace_slots = NULL;
    table->trace_slot_count = 0;
    table->trace_ranges = NULL;
    table->trace_range_count = 0;
    table->hidden_words = NULL;
    table->hidden_ranges = NULL;
    table->hidden_range_count = 0;
    table->string_ext = NULL;
    table->string_ext_ctx = NULL;
    table->reflect_any_class = 0;
    table->map_buckets_type_id = 0;
    table->map_header_type_id = 0;
    table->reflect_any_addr_offset = 0;
    for (size_t i = 0; i < KQVM_USER_TYPE_ID_START; i++) {
        table->prim_pointer_to[i] = 0;
    }

    if (capacity == 0) {
        /* Valid (e.g. no RTTI section present) -- avoid calling
         * pal_alloc(0), whose success/failure is implementation-defined
         * per C99 and must not be treated as an allocation failure here.
         */
        table->entries = NULL;
        table->capacity = 0;
        table->used = 0;
        table->committed = 0;
        table->reserved = 0;
        return 1;
    }
    /* Zeroed by the system either way; a large table (`kqvm --type-table`) costs only the
     * pages its types write. */
    size_t bytes = sizeof(kqvm_type_desc_t) * capacity;
    table->reserved = bytes >= KQVM_RTTI_RESERVE_BYTES;
    table->entries = table->reserved ? (kqvm_type_desc_t*)pal_mem_reserve(bytes)
                                     : (kqvm_type_desc_t*)pal_alloc_zeroed(bytes);
    if (table->entries == NULL) {
        table->reserved = 0;
        return 0;
    }
    table->capacity = capacity;
    table->used = 0;
    table->committed = table->reserved ? 0 : capacity;
    return 1;
}

void kqvm_rtti_destroy(kqvm_rtti_table_t* table) {
    kqvm_rtti_release_facts(table);
    table->facts_valid = 0;
    pal_free(table->name_index);
    table->name_index = NULL;
    table->name_index_size = 0;
    if (table->trace_slots != NULL) {
        pal_free(table->trace_slots);
        table->trace_slots = NULL;
    }
    if (table->hidden_words != NULL) {
        pal_free(table->hidden_words);
        table->hidden_words = NULL;
    }
    if (table->hidden_ranges != NULL) {
        pal_free(table->hidden_ranges);
        table->hidden_ranges = NULL;
    }
    table->hidden_range_count = 0;
    table->trace_slot_count = 0;
    if (table->trace_ranges != NULL) {
        pal_free(table->trace_ranges);
        table->trace_ranges = NULL;
    }
    pal_free(table->fsigs);
    table->fsigs = NULL;
    table->fsig_count = 0;
    table->fsig_cap = 0;
    table->trace_range_count = 0;
    if (table->entries != NULL) {
        for (size_t i = 0; i < table->used; i++) {
            if (table->entries[i].parent_type_ids != NULL) {
                pal_free(table->entries[i].parent_type_ids);
            }
            if (table->entries[i].fields != NULL) {
                pal_free(table->entries[i].fields);
            }
            if (table->entries[i].methods != NULL) {
                pal_free(table->entries[i].methods);
            }
            if (table->entries[i].variant_arms != NULL) {
                pal_free(table->entries[i].variant_arms);
            }
            if (table->entries[i].enum_members != NULL) {
                pal_free(table->entries[i].enum_members);
            }
        }
        kqvm_rtti_release_entries(table);
    }
    if (table->functions != NULL) {
        for (size_t i = 0; i < table->function_count; i++) {
            if (table->functions[i].locals != NULL) {
                pal_free(table->functions[i].locals);
            }
        }
        pal_free(table->functions);
    }
    if (table->globals != NULL) {
        pal_free(table->globals);
    }
    if (table->strings != NULL) {
        for (uint32_t i = 0; i < table->string_count; i++) {
            if (table->strings[i] != NULL) {
                pal_free(table->strings[i]);
            }
        }
        pal_free(table->strings);
    }
    table->entries = NULL;
    table->capacity = 0;
    table->committed = 0;
    table->reserved = 0;
    table->functions = NULL;
    table->function_count = 0;
    table->globals = NULL;
    table->global_count = 0;
    table->strings = NULL;
    table->string_count = 0;
}

/* Make room for entry `idx` of the table: it doubles (at least up to
 * idx + 1) when a type id lies past its capacity. The ids of a program are
 * not dense -- linked against kqtc, they pass 5,000 -- and a fixed capacity
 * made the loader refuse such a program (a class past the end) or silently
 * drop its array and pointer types. Only ever called while a table is being
 * filled: a running program's table is never reallocated (dynlib_load.c
 * writes the free entries past its last type in place). */
static int kqvm_rtti_reserve_index(kqvm_rtti_table_t* table, size_t idx) {
    if (idx < table->capacity) {
        if (!kqvm_rtti_commit(table, idx + 1)) {
            return 0;
        }
        if (idx >= table->used) {
            table->used = idx + 1;
        }
        return 1;
    }
    if (idx >= KQVM_TYPE_TABLE_MAX) {
        return 0; /* past the most a table holds -- no addition: an id below the user ones wraps idx (a corrupt file) */
    }
    size_t cap = table->capacity == 0 ? 64 : table->capacity * 2;
    if (cap <= idx) {
        cap = idx + 1;
    }
    if (cap > KQVM_TYPE_TABLE_MAX) {
        cap = KQVM_TYPE_TABLE_MAX;
    }
    kqvm_type_desc_t* grown = (kqvm_type_desc_t*)pal_alloc(sizeof(kqvm_type_desc_t) * cap);
    if (grown == NULL) {
        return 0;
    }
    memset(grown, 0, sizeof(kqvm_type_desc_t) * cap);
    if (table->entries != NULL) {
        memcpy(grown, table->entries, sizeof(kqvm_type_desc_t) * table->committed);
    }
    /* the facts are sized by the old capacity (kqvm_rtti_freeze allocates them anew) */
    kqvm_rtti_release_facts(table);
    kqvm_rtti_release_entries(table);
    table->entries = grown;
    table->capacity = cap;
    table->committed = cap;
    table->reserved = 0;
    table->used = idx + 1;
    table->facts_valid = 0;
    return 1;
}

void kqvm_rtti_set_array(kqvm_rtti_table_t* table, kqvm_type_id_t array_type_id,
                         kqvm_type_id_t element_type_id, uint32_t fixed_size) {
    table->facts_valid = 0; /* see kqvm_type_facts_t */
    size_t idx = (size_t)array_type_id - KQVM_USER_TYPE_ID_START;
    if (!kqvm_rtti_reserve_index(table, idx)) {
        return;
    }
    table->entries[idx].kind = KQVM_TDK_ARRAY;
    table->entries[idx].element_type_id = element_type_id;
    table->entries[idx].fixed_size = fixed_size;
}

void kqvm_rtti_set_type_name(kqvm_rtti_table_t* table, kqvm_type_id_t type_id, uint32_t name_idx) {
    table->facts_valid = 0; /* see kqvm_type_facts_t */
    size_t idx = (size_t)type_id - KQVM_USER_TYPE_ID_START;
    if (type_id < KQVM_USER_TYPE_ID_START || !kqvm_rtti_reserve_index(table, idx)) {
        return;
    }
    table->entries[idx].name_idx = name_idx;
}

int kqvm_rtti_set_written_name(kqvm_rtti_table_t* table, kqvm_type_id_t type_id, uint32_t name_idx) {
    size_t idx = (size_t)type_id - KQVM_USER_TYPE_ID_START;
    if (type_id < KQVM_USER_TYPE_ID_START || idx >= table->capacity || idx >= KQVM_RTTI_COMMITTED(table) ||
        table->entries[idx].kind == KQVM_TDK_NONE || name_idx == 0 || name_idx >= table->string_count) {
        return 0;
    }
    table->entries[idx].written_idx = name_idx;
    return 1;
}

void kqvm_rtti_set_future(kqvm_rtti_table_t* table, kqvm_type_id_t future_type_id,
                          kqvm_type_id_t element_type_id) {
    table->facts_valid = 0; /* see kqvm_type_facts_t */
    size_t idx = (size_t)future_type_id - KQVM_USER_TYPE_ID_START;
    if (!kqvm_rtti_reserve_index(table, idx)) {
        return;
    }
    table->entries[idx].kind = KQVM_TDK_FUTURE;
    table->entries[idx].element_type_id = element_type_id;
    table->entries[idx].fixed_size = 0;
    table->entries[idx].is_stream = 0;
}

void kqvm_rtti_set_stream(kqvm_rtti_table_t* table, kqvm_type_id_t stream_type_id, kqvm_type_id_t element_type_id) {
    kqvm_rtti_set_future(table, stream_type_id, element_type_id);
    size_t idx = (size_t)stream_type_id - KQVM_USER_TYPE_ID_START;
    if (kqvm_rtti_reserve_index(table, idx)) {
        table->entries[idx].is_stream = 1;
    }
}

void kqvm_rtti_set_pointer(kqvm_rtti_table_t* table, kqvm_type_id_t pointer_type_id,
                           kqvm_type_id_t pointee_type_id) {
    table->facts_valid = 0; /* see kqvm_type_facts_t */
    size_t idx = (size_t)pointer_type_id - KQVM_USER_TYPE_ID_START;
    if (!kqvm_rtti_reserve_index(table, idx)) {
        return;
    }
    table->entries[idx].kind = KQVM_TDK_POINTER;
    table->entries[idx].element_type_id = pointee_type_id;
    table->entries[idx].fixed_size = 0;
}

const kqvm_type_desc_t* kqvm_rtti_get(const kqvm_rtti_table_t* table, kqvm_type_id_t type_id) {
    if (table == NULL || type_id < KQVM_USER_TYPE_ID_START) {
        return NULL;
    }
    size_t idx = (size_t)type_id - KQVM_USER_TYPE_ID_START;
    if (idx >= table->capacity) {
        return NULL;
    }
    if (idx >= KQVM_RTTI_COMMITTED(table)) {
        return &kqvm_rtti_none_desc; /* never written: zero, as every entry past `used` */
    }
    return &table->entries[idx];
}

static uint32_t kqvm_rtti_name_hash(const char* name) {
    uint32_t h = 2166136261u; /* FNV-1a */
    for (const unsigned char* p = (const unsigned char*)name; *p != 0; p++) {
        h = (h ^ *p) * 16777619u;
    }
    return h;
}

/* The program's types by name (rtti.h). Not fatal when the block cannot be had: a search
 * then scans the entries. */
static void kqvm_rtti_build_name_index(kqvm_rtti_table_t* table, size_t used) {
    pal_free(table->name_index);
    table->name_index = NULL;
    table->name_index_size = 0;
    size_t size = 16;
    while (size < used * 2) {
        size *= 2;
    }
    uint32_t* index = (uint32_t*)pal_alloc_zeroed(sizeof(uint32_t) * size);
    if (index == NULL) {
        return;
    }
    for (size_t idx = 0; idx < used; idx++) {
        const kqvm_type_desc_t* desc = &table->entries[idx];
        const char* name = desc->kind != KQVM_TDK_NONE ? kqvm_rtti_string(table, desc->name_idx) : NULL;
        if (name == NULL) {
            continue;
        }
        size_t at = kqvm_rtti_name_hash(name) & (size - 1);
        while (index[at] != 0) {
            const char* held = kqvm_rtti_string(table, table->entries[index[at] - 1].name_idx);
            if (strcmp(held, name) == 0) {
                break; /* the first of a name stays */
            }
            at = (at + 1) & (size - 1);
        }
        if (index[at] == 0) {
            index[at] = (uint32_t)(idx + 1);
        }
    }
    table->name_index = index;
    table->name_index_size = size;
}

/* The type named exactly `name`, 0 when none. */
static kqvm_type_id_t kqvm_rtti_find_type_named(const kqvm_rtti_table_t* table, const char* name) {
    size_t first = 0;
    if (table->facts_valid && table->name_index_size != 0) {
        size_t at = kqvm_rtti_name_hash(name) & (table->name_index_size - 1);
        while (table->name_index[at] != 0) {
            size_t idx = table->name_index[at] - 1;
            const kqvm_type_desc_t* desc = &table->entries[idx];
            if (strcmp(kqvm_rtti_string(table, desc->name_idx), name) == 0) {
                if (!desc->retired) {
                    return (kqvm_type_id_t)(idx + KQVM_USER_TYPE_ID_START);
                }
                break;
            }
            at = (at + 1) & (table->name_index_size - 1);
        }
        /* A name the program has no type of; a retired entry leaves the others of its name. */
        first = table->name_index[at] == 0 ? table->frozen_used : 0;
    }
    size_t committed = KQVM_RTTI_COMMITTED(table);
    for (size_t idx = first; idx < committed; idx++) {
        const kqvm_type_desc_t* desc = &table->entries[idx];
        if (desc->kind == KQVM_TDK_NONE || desc->retired) {
            continue;
        }
        const char* type_name = kqvm_rtti_string(table, desc->name_idx);
        if (type_name != NULL && strcmp(type_name, name) == 0) {
            return (kqvm_type_id_t)(idx + KQVM_USER_TYPE_ID_START);
        }
    }
    return 0;
}

kqvm_type_id_t kqvm_rtti_find_type_by_name(const kqvm_rtti_table_t* table, const char* name) {
    if (table == NULL || name == NULL) {
        return 0;
    }
    return kqvm_rtti_find_type_named(table, name);
}

/* Binary search over table->functions, sorted by start_offset ascending
 * (kqvm_parse_functions_table, loader.c -- the only place this array is
 * ever populated). Finds the last entry whose start_offset is <=
 * pc_offset, then confirms pc_offset actually falls before that entry's
 * own end_offset (a gap between functions -- padding/alignment bytes,
 * or an offset that isn't really inside any function at all -- is a
 * real "not found" case, not a bug in the search itself).
 *
 * Replaces an OLDER linear scan of every registered function -- called
 * once per stack frame by kqvm_gc_walk_stack on EVERY root scan
 * (gc/trace.c), and by MOV_REG_MEM's own "no override" case (cpu.c) on
 * every such read -- confirmed via a real program (kqdis.kqx, the native
 * disassembler, several hundred functions once kqtc and its own
 * transitive stdlib imports are counted) to dominate a whole profiled
 * run: kqvm_rtti_find_function alone outweighed kqvm_cpu_run itself by
 * roughly 4x in a stack sample, the single largest cost in the entire
 * interpreter for that workload.
 */
const kqvm_function_desc_t* kqvm_rtti_find_function(const kqvm_rtti_table_t* table, uint32_t pc_offset) {
    if (table == NULL || table->function_count == 0) {
        return NULL;
    }
    size_t lo = 0;
    size_t hi = table->function_count; /* exclusive */
    while (lo + 1 < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (table->functions[mid].start_offset <= pc_offset) {
            lo = mid;
        } else {
            hi = mid;
        }
    }
    const kqvm_function_desc_t* fn = &table->functions[lo];
    /* end_offset is INCLUSIVE: the producer writes the offset of the function's
     * last instruction (its end marker - 1), so the
     * comparison must be <=: a strict < drops the last instruction from the range, which the
     * fused LEAVE_RET epilogue makes reachable as a call's return address. */
    if (pc_offset >= fn->start_offset && pc_offset <= fn->end_offset) {
        return fn;
    }
    return NULL;
}


int kqvm_rtti_reserve_globals(kqvm_rtti_table_t* table, size_t count) {
    if (count == 0) {
        table->globals = NULL;
        table->global_count = 0;
        return 1;
    }
    table->globals = (kqvm_global_desc_t*)pal_alloc(sizeof(kqvm_global_desc_t) * count);
    if (table->globals == NULL) {
        return 0;
    }
    memset(table->globals, 0, sizeof(kqvm_global_desc_t) * count);
    table->global_count = count;
    return 1;
}

int kqvm_rtti_set_class(kqvm_rtti_table_t* table, kqvm_type_id_t class_type_id, uint32_t name_idx,
                        const kqvm_type_id_t* parent_type_ids, uint32_t parent_count,
                        const kqvm_type_id_t* field_type_ids, uint32_t field_count,
                        const kqvm_method_desc_t* methods, uint32_t method_count) {
    table->facts_valid = 0; /* see kqvm_type_facts_t */
    size_t idx = (size_t)class_type_id - KQVM_USER_TYPE_ID_START;
    if (!kqvm_rtti_reserve_index(table, idx)) {
        return 0;
    }
    kqvm_type_desc_t* desc = &table->entries[idx];

    kqvm_type_id_t* parents = NULL;
    if (parent_count > 0) {
        parents = (kqvm_type_id_t*)pal_alloc(sizeof(kqvm_type_id_t) * parent_count);
        if (parents == NULL) {
            return 0;
        }
        memcpy(parents, parent_type_ids, sizeof(kqvm_type_id_t) * parent_count);
    }

    kqvm_field_desc_t* fields = NULL;
    if (field_count > 0) {
        fields = (kqvm_field_desc_t*)pal_alloc(sizeof(kqvm_field_desc_t) * field_count);
        if (fields == NULL) {
            if (parents != NULL) {
                pal_free(parents);
            }
            return 0;
        }
        for (uint32_t i = 0; i < field_count; i++) {
            fields[i].type_id = field_type_ids[i];
            fields[i].name_idx = 0;
            fields[i].modifiers = 0;
        }
    }

    kqvm_method_desc_t* methods_copy = NULL;
    if (method_count > 0) {
        methods_copy = (kqvm_method_desc_t*)pal_alloc(sizeof(kqvm_method_desc_t) * method_count);
        if (methods_copy == NULL) {
            if (parents != NULL) {
                pal_free(parents);
            }
            if (fields != NULL) {
                pal_free(fields);
            }
            return 0;
        }
        memcpy(methods_copy, methods, sizeof(kqvm_method_desc_t) * method_count);
    }

    desc->kind = KQVM_TDK_CLASS;
    desc->name_idx = name_idx;
    desc->parent_type_ids = parents;
    desc->parent_count = parent_count;
    desc->fields = fields;
    desc->field_count = field_count;
    desc->methods = methods_copy;
    desc->method_count = method_count;
    return 1;
}

int kqvm_rtti_set_field_meta(kqvm_rtti_table_t* table, kqvm_type_id_t type_id, uint32_t field_index,
                             uint32_t name_idx, uint32_t modifiers) {
    table->facts_valid = 0; /* see kqvm_type_facts_t */
    const kqvm_type_desc_t* cdesc = kqvm_rtti_get(table, type_id);
    if (cdesc == NULL || field_index >= cdesc->field_count) {
        return 0;
    }
    size_t idx = (size_t)type_id - KQVM_USER_TYPE_ID_START;
    table->entries[idx].fields[field_index].name_idx = name_idx;
    table->entries[idx].fields[field_index].modifiers = modifiers;
    return 1;
}

/* Sum of this class's OWN fields' storage sizes, each 4-byte aligned --
 * the compiler lays a class's fields out the same way (align
 * AFTER adding each field, so the running total -- and the function's
 * return value -- is always a multiple of 4).
 */
static uint32_t kqvm_rtti_class_own_fields_size(const kqvm_rtti_table_t* table, const kqvm_type_desc_t* desc) {
    uint32_t size = 0;
    for (uint32_t i = 0; i < desc->field_count; i++) {
        size += kqvm_rtti_field_storage_size(table, desc->fields[i].type_id);
        size = (size + 3u) & ~3u;
    }
    return size;
}

uint32_t kqvm_rtti_class_size(const kqvm_rtti_table_t* table, kqvm_type_id_t class_id) {
    const kqvm_type_desc_t* desc = kqvm_rtti_get(table, class_id);
    if (desc == NULL || desc->kind != KQVM_TDK_CLASS) {
        return 0;
    }
    /* Total fields size: parents recursively, each contribution
     * re-aligned to 4 (always a no-op in practice, since a parent's own
     * total is already 4-aligned -- see the size function itself -- kept
     * so the rule holds without relying on that), then this class's own
     * fields on top. The vtable's 8 bytes are NOT included here (the
     * caller, kqvm_rtti_class_size's own contract / ALLOC, adds it).
     *
     * A parent_type_id below KQVM_USER_TYPE_ID_START (e.g. the built-in
     * `Actor` base every actor class extends, confirmed via a real
     * compiled program's own disassembly emitting `extends array#2`
     * as ITS class's parent entry) has no RTTI entry of its own --
     * kqvm_rtti_get returns NULL for it, so kqvm_rtti_class_size(table,
     * that id) is 0, and an unguarded `- 8u` below would underflow
     * to a huge uint32 (no vtable slot to subtract from a base that was
     * never given a real size at all). That single wrapped value would
     * make EVERY field access on any actor class with a declared field
     * fail to resolve (kqvm_rtti_class_field_at_offset's identical parent
     * walk, below, would believe the "parent" occupies the entire rest
     * of the address space and never reach the class's own fields) --
     * an actor class's field initializer would fault on its very
     * first field. Skipping a parent with no real RTTI entry (it
     * contributes no fields to inherit) avoids both.
     */
    uint32_t current = 8;
    int later = 0;
    for (uint32_t i = 0; i < desc->parent_count; i++) {
        kqvm_type_id_t parent_id = desc->parent_type_ids[i];
        const kqvm_type_desc_t* parent_desc = kqvm_rtti_get(table, parent_id);
        if (parent_desc == NULL || parent_desc->kind != KQVM_TDK_CLASS) {
            continue;
        }
        kqvm_rtti_place_parent(table, parent_id, later, &current, NULL);
        later = 1;
    }
    return current + kqvm_rtti_class_own_fields_size(table, desc);
}

uint32_t kqvm_rtti_place_parent(const kqvm_rtti_table_t* table, kqvm_type_id_t parent_id, int later,
                               uint32_t* current, uint32_t* out_hidden) {
    uint32_t hidden = 0;
    if (later) {
        *current = (*current + 7u) & ~7u;
        hidden = *current;
        *current += 8u;
    }
    uint32_t first = *current;
    *current += kqvm_rtti_class_size(table, parent_id) - 8u;
    *current = (*current + 3u) & ~3u;
    if (out_hidden != NULL) {
        *out_hidden = hidden;
    }
    return first;
}

static void kqvm_rtti_hidden_words_from(const kqvm_rtti_table_t* table, kqvm_type_id_t class_id, uint32_t base,
                                       uint32_t* out, size_t cap, size_t* n, int depth) {
    const kqvm_type_desc_t* desc = kqvm_rtti_get(table, class_id);
    if (desc == NULL || desc->kind != KQVM_TDK_CLASS || depth > 64) {
        return;
    }
    uint32_t current = 8;
    int later = 0;
    for (uint32_t i = 0; i < desc->parent_count; i++) {
        kqvm_type_id_t parent_id = desc->parent_type_ids[i];
        const kqvm_type_desc_t* pd = kqvm_rtti_get(table, parent_id);
        if (pd == NULL || pd->kind != KQVM_TDK_CLASS) {
            continue;
        }
        uint32_t hidden;
        uint32_t first = kqvm_rtti_place_parent(table, parent_id, later, &current, &hidden);
        if (hidden != 0) {
            if (*n < cap) {
                out[*n] = base + hidden;
            }
            (*n)++;
        }
        kqvm_rtti_hidden_words_from(table, parent_id, base + first - 8u, out, cap, n, depth + 1);
        later = 1;
    }
}

size_t kqvm_rtti_hidden_words(const kqvm_rtti_table_t* table, kqvm_type_id_t class_id, uint32_t* out, size_t cap) {
    size_t n = 0;
    if (table->hidden_ranges != NULL && class_id >= KQVM_USER_TYPE_ID_START &&
        (size_t)(class_id - KQVM_USER_TYPE_ID_START) < table->hidden_range_count) {
        const kqvm_trace_range_t* r = &table->hidden_ranges[class_id - KQVM_USER_TYPE_ID_START];
        if (r->count != KQVM_TRACE_NONE) { /* frozen: the list, the common answer being 0 */
            for (size_t i = 0; i < r->count && i < cap; i++) {
                out[i] = table->hidden_words[r->first + i];
            }
            return r->count;
        }
    }
    kqvm_rtti_hidden_words_from(table, class_id, 0, out, cap, &n, 0);
    return n;
}

/* Byte offset at which `ancestor`'s own sub-object begins inside
 * `derived`, measured exactly the way kqvm_rtti_class_field_at_offset walks
 * a layout: the vtable occupies [0,8), the FIRST parent's fields start at
 * 8, each later parent's start where the previous one ended.
 *
 * `derived == ancestor` answers 8: a class addresses its own first field
 * at 8, so "no shift" is 8, not 0. That is why every caller subtracts 8 to
 * get a DELTA -- it is zero for a class's own methods and for anything
 * inherited down the first-parent chain, and non-zero only for a method
 * that came from a second or later parent.
 *
 * Returns 0 if `ancestor` is not reachable from `derived`.
 */
int kqvm_rtti_subobject_offset(const kqvm_rtti_table_t* table, kqvm_type_id_t derived,
                               kqvm_type_id_t ancestor, uint32_t* out_offset) {
    if (derived == ancestor) {
        *out_offset = 8u;
        return 1;
    }
    const kqvm_type_desc_t* desc = kqvm_rtti_get(table, derived);
    if (desc == NULL || desc->kind != KQVM_TDK_CLASS) {
        return 0;
    }
    uint32_t current = 8u;
    int later = 0;
    for (uint32_t i = 0; i < desc->parent_count; i++) {
        kqvm_type_id_t parent_id = desc->parent_type_ids[i];
        const kqvm_type_desc_t* parent_desc = kqvm_rtti_get(table, parent_id);
        if (parent_desc == NULL || parent_desc->kind != KQVM_TDK_CLASS) {
            continue; /* the built-in Actor base contributes no fields */
        }
        uint32_t first = kqvm_rtti_place_parent(table, parent_id, later, &current, NULL);
        uint32_t inner;
        if (kqvm_rtti_subobject_offset(table, parent_id, ancestor, &inner)) {
            *out_offset = first + (inner - 8u);
            return 1;
        }
        later = 1;
    }
    return 0;
}

int kqvm_rtti_class_field_at_offset(const kqvm_rtti_table_t* table, kqvm_type_id_t class_id,
                                    uint32_t offset, kqvm_type_id_t* out_type) {
    if (offset < 8) {
        *out_type = KQVM_TYPE_ADDRESS; /* the vtable slot itself */
        return 1;
    }
    const kqvm_type_desc_t* desc = kqvm_rtti_get(table, class_id);
    if (desc == NULL || desc->kind != KQVM_TDK_CLASS) {
        return 0;
    }

    /* Parent sub-objects first (each parent's OWN total-fields-size
     * worth of space, the same span the class layout gives it -- deliberately
     * NOT re-aligned between parents here, and need not be: each
     * parent's total is already guaranteed a multiple of 4). A parent
     * with no real RTTI entry of its own (the built-in `Actor` base --
     * see kqvm_rtti_class_size's own doc comment for the underflow it
     * would otherwise cause) contributes no fields to walk past.
     */
    uint32_t current = 8;
    int later = 0;
    for (uint32_t i = 0; i < desc->parent_count; i++) {
        kqvm_type_id_t parent_id = desc->parent_type_ids[i];
        const kqvm_type_desc_t* parent_desc = kqvm_rtti_get(table, parent_id);
        if (parent_desc == NULL || parent_desc->kind != KQVM_TDK_CLASS) {
            continue;
        }
        uint32_t hidden;
        uint32_t first = kqvm_rtti_place_parent(table, parent_id, later, &current, &hidden);
        if (hidden != 0 && offset >= hidden && offset < hidden + 8u) {
            *out_type = KQVM_TYPE_UINT64; /* the hidden word of a later parent: a number, not a reference */
            return 1;
        }
        uint32_t parent_size = kqvm_rtti_class_size(table, parent_id) - 8u;
        if (offset >= first && offset < first + parent_size) {
            return kqvm_rtti_class_field_at_offset(table, parent_id, (offset - first) + 8, out_type);
        }
        later = 1;
    }

    /* Then this class's own fields, each 4-byte aligned before its own
     * range check (matching get_field_containing_offset exactly). */
    for (uint32_t i = 0; i < desc->field_count; i++) {
        current = (current + 3u) & ~3u;
        uint32_t field_size = kqvm_rtti_field_storage_size(table, desc->fields[i].type_id);
        if (offset >= current && offset < current + field_size) {
            *out_type = desc->fields[i].type_id;
            return 1;
        }
        current += field_size;
    }
    return 0;
}

int kqvm_rtti_set_typedef(kqvm_rtti_table_t* table, kqvm_type_id_t type_id, uint32_t name_idx,
                          kqvm_type_id_t base_type_id) {
    table->facts_valid = 0; /* see kqvm_type_facts_t */
    size_t idx = (size_t)type_id - KQVM_USER_TYPE_ID_START;
    if (!kqvm_rtti_reserve_index(table, idx)) {
        return 0;
    }
    kqvm_type_id_t* parents = (kqvm_type_id_t*)pal_alloc(sizeof(kqvm_type_id_t));
    if (parents == NULL) {
        return 0;
    }
    parents[0] = base_type_id;

    kqvm_type_desc_t* desc = &table->entries[idx];
    desc->kind = KQVM_TDK_TYPEDEF;
    desc->name_idx = name_idx;
    desc->parent_type_ids = parents;
    desc->parent_count = 1;
    return 1;
}

int kqvm_rtti_set_struct(kqvm_rtti_table_t* table, kqvm_type_id_t type_id, uint32_t name_idx,
                         const kqvm_type_id_t* field_type_ids, uint32_t field_count) {
    table->facts_valid = 0; /* see kqvm_type_facts_t */
    size_t idx = (size_t)type_id - KQVM_USER_TYPE_ID_START;
    if (!kqvm_rtti_reserve_index(table, idx)) {
        return 0;
    }
    kqvm_field_desc_t* fields = NULL;
    if (field_count > 0) {
        fields = (kqvm_field_desc_t*)pal_alloc(sizeof(kqvm_field_desc_t) * field_count);
        if (fields == NULL) {
            return 0;
        }
        for (uint32_t i = 0; i < field_count; i++) {
            fields[i].type_id = field_type_ids[i];
            fields[i].name_idx = 0;
            fields[i].modifiers = 0;
        }
    }
    kqvm_type_desc_t* desc = &table->entries[idx];
    desc->kind = KQVM_TDK_STRUCT;
    desc->name_idx = name_idx;
    desc->fields = fields;
    desc->field_count = field_count;
    return 1;
}

int kqvm_rtti_set_tuple(kqvm_rtti_table_t* table, kqvm_type_id_t type_id, uint32_t name_idx,
                        const kqvm_type_id_t* element_type_ids, uint32_t element_count) {
    table->facts_valid = 0; /* see kqvm_type_facts_t */
    if (!kqvm_rtti_set_struct(table, type_id, name_idx, element_type_ids, element_count)) {
        return 0;
    }
    size_t idx = (size_t)type_id - KQVM_USER_TYPE_ID_START;
    table->entries[idx].kind = KQVM_TDK_TUPLE;

    const char* name = kqvm_rtti_string(table, name_idx);
    /* No tuple is a reference by its NAME: a compiler record reached by its
     * address (a function object, a closure environment, an iterator state,
     * a map key/value pair) is held as `pointer<tuple>`, the tag `alloc`
     * gives it, so its tuple type needs no special case here. */
    (void)name;
    return 1;
}

int kqvm_rtti_set_variant(kqvm_rtti_table_t* table, kqvm_type_id_t type_id, uint32_t name_idx,
                          const kqvm_variant_arm_t* arms, uint32_t arm_count) {
    table->facts_valid = 0; /* see kqvm_type_facts_t */
    size_t idx = (size_t)type_id - KQVM_USER_TYPE_ID_START;
    if (!kqvm_rtti_reserve_index(table, idx)) {
        return 0;
    }
    kqvm_variant_arm_t* copy = NULL;
    if (arm_count > 0) {
        copy = (kqvm_variant_arm_t*)pal_alloc(sizeof(kqvm_variant_arm_t) * arm_count);
        if (copy == NULL) {
            return 0;
        }
        memcpy(copy, arms, sizeof(kqvm_variant_arm_t) * arm_count);
    }
    kqvm_type_desc_t* desc = &table->entries[idx];
    desc->kind = KQVM_TDK_VARIANT;
    desc->name_idx = name_idx;
    desc->variant_arms = copy;
    desc->variant_arm_count = arm_count;
    return 1;
}

int kqvm_rtti_set_enum(kqvm_rtti_table_t* table, kqvm_type_id_t type_id, uint32_t name_idx) {
    table->facts_valid = 0; /* see kqvm_type_facts_t */
    size_t idx = (size_t)type_id - KQVM_USER_TYPE_ID_START;
    if (!kqvm_rtti_reserve_index(table, idx)) {
        return 0;
    }
    kqvm_type_desc_t* desc = &table->entries[idx];
    desc->kind = KQVM_TDK_ENUM;
    desc->name_idx = name_idx;
    desc->is_flags = 0;
    return 1;
}

void kqvm_rtti_set_enum_flags(kqvm_rtti_table_t* table, kqvm_type_id_t type_id) {
    size_t idx = (size_t)type_id - KQVM_USER_TYPE_ID_START;
    if (type_id >= KQVM_USER_TYPE_ID_START && idx < table->committed && table->entries[idx].kind == KQVM_TDK_ENUM) {
        table->entries[idx].is_flags = 1;
    }
}

int kqvm_rtti_set_enum_members(kqvm_rtti_table_t* table, kqvm_type_id_t type_id, const kqvm_enum_member_t* members,
                              uint32_t count) {
    size_t idx = (size_t)type_id - KQVM_USER_TYPE_ID_START;
    if (type_id < KQVM_USER_TYPE_ID_START || idx >= table->committed) {
        return 0;
    }
    kqvm_type_desc_t* desc = &table->entries[idx];
    kqvm_enum_member_t* copy = NULL;
    if (count > 0) {
        copy = (kqvm_enum_member_t*)pal_alloc(sizeof(kqvm_enum_member_t) * count);
        if (copy == NULL) {
            return 0;
        }
        memcpy(copy, members, sizeof(kqvm_enum_member_t) * count);
    }
    if (desc->enum_members != NULL) {
        pal_free(desc->enum_members);
    }
    desc->enum_members = copy;
    desc->enum_member_count = count;
    return 1;
}

int kqvm_rtti_set_function(kqvm_rtti_table_t* table, kqvm_type_id_t type_id, uint32_t name_idx) {
    table->facts_valid = 0; /* see kqvm_type_facts_t */
    size_t idx = (size_t)type_id - KQVM_USER_TYPE_ID_START;
    if (!kqvm_rtti_reserve_index(table, idx)) {
        return 0;
    }
    kqvm_type_desc_t* desc = &table->entries[idx];
    desc->kind = KQVM_TDK_FUNCTION;
    desc->name_idx = name_idx;
    desc->element_type_id = KQVM_TYPE_NONE;   /* its result, until its signature is set */
    return 1;
}

int kqvm_rtti_set_function_signature(kqvm_rtti_table_t* table, kqvm_type_id_t type_id, const kqvm_type_id_t* params,
                                    uint32_t param_count, kqvm_type_id_t result) {
    kqvm_type_desc_t* desc = (type_id >= KQVM_USER_TYPE_ID_START && (size_t)type_id - KQVM_USER_TYPE_ID_START < table->used)
                                ? &table->entries[(size_t)type_id - KQVM_USER_TYPE_ID_START]
                                : NULL;
    if (desc == NULL || desc->kind != KQVM_TDK_FUNCTION) {
        return 0;
    }
    kqvm_field_desc_t* fields = NULL;
    if (param_count > 0) {
        fields = (kqvm_field_desc_t*)pal_alloc(sizeof(kqvm_field_desc_t) * param_count);
        if (fields == NULL) {
            return 0;
        }
        memset(fields, 0, sizeof(kqvm_field_desc_t) * param_count);
        for (uint32_t i = 0; i < param_count; i++) {
            fields[i].type_id = params[i];
        }
    }
    pal_free(desc->fields);
    desc->fields = fields;
    desc->field_count = param_count;
    desc->element_type_id = result;
    return 1;
}

int kqvm_rtti_is_enum_slow(const kqvm_rtti_table_t* table, kqvm_type_id_t type_id) {
    const kqvm_type_desc_t* desc = kqvm_rtti_get_true(table, type_id); /* a typedef to an enum is one */
    return desc != NULL && desc->kind == KQVM_TDK_ENUM;
}

int kqvm_rtti_holds_id_slow(const kqvm_rtti_table_t* table, kqvm_type_id_t type_id) {
    const kqvm_type_desc_t* desc = kqvm_rtti_get_true(table, type_id);
    if (desc != NULL && desc->kind == KQVM_TDK_POINTER) {
        /* pointer<__ffi_native> (`lang_ffi___ffi_native`, the name lang.ffi gives it): an address
         * outside the VM's heap (a native library's), which the collector, the compaction and
         * the copy leave as it is (rtti.md section 5.2) */
        const kqvm_type_desc_t* target = kqvm_rtti_get(table, desc->element_type_id);
        const char* name = target != NULL ? kqvm_rtti_string(table, target->name_idx) : NULL;
        return name != NULL && (strcmp(name, "__ffi_native") == 0 || strcmp(name, "lang_ffi___ffi_native") == 0);
    }
    return desc != NULL && (desc->kind == KQVM_TDK_FUTURE || (desc->kind == KQVM_TDK_CLASS && desc->is_actor));
}

/* Past 32 inline levels the answer is "it may": the copy then walks the value and refuses it at
 * its own bound, where "no" would have left the deeper arrays shared between two values. */
static int kqvm_rtti_holds_arrays_at(const kqvm_rtti_table_t* table, kqvm_type_id_t type_id, int depth) {
    if (type_id < KQVM_USER_TYPE_ID_START) {
        return 0;
    }
    if (depth > 32) {
        return 1;
    }
    const kqvm_type_desc_t* desc = kqvm_rtti_get_true(table, type_id);
    if (desc == NULL) {
        return 0;
    }
    if (desc->kind == KQVM_TDK_STRUCT || desc->kind == KQVM_TDK_TUPLE) {
        for (uint32_t i = 0; i < desc->field_count; i++) {
            const kqvm_type_desc_t* fd = kqvm_rtti_get_true(table, desc->fields[i].type_id);
            if (fd != NULL && (fd->kind == KQVM_TDK_ARRAY ||
                               kqvm_rtti_holds_arrays_at(table, desc->fields[i].type_id, depth + 1))) {
                return 1;
            }
        }
    } else if (desc->kind == KQVM_TDK_VARIANT) {
        for (uint32_t i = 0; i < desc->variant_arm_count; i++) {
            const kqvm_type_desc_t* ad = kqvm_rtti_get_true(table, desc->variant_arms[i].type_id);
            if (ad != NULL && (ad->kind == KQVM_TDK_ARRAY ||
                               kqvm_rtti_holds_arrays_at(table, desc->variant_arms[i].type_id, depth + 1))) {
                return 1;
            }
        }
    }
    return 0;
}

int kqvm_rtti_holds_arrays_slow(const kqvm_rtti_table_t* table, kqvm_type_id_t type_id) {
    return kqvm_rtti_holds_arrays_at(table, type_id, 0);
}

const kqvm_type_desc_t* kqvm_rtti_get_true(const kqvm_rtti_table_t* table, kqvm_type_id_t type_id) {
    const kqvm_type_desc_t* desc = kqvm_rtti_get(table, type_id);
    int guard = 0;
    while (desc != NULL && desc->kind == KQVM_TDK_TYPEDEF && desc->parent_count > 0 && guard < 32) {
        desc = kqvm_rtti_get(table, desc->parent_type_ids[0]);
        guard++;
    }
    return desc;
}

/* The id a (possibly chained) TYPEDEF ultimately names, or `type_id` itself
 * when it names nothing else. kqvm_rtti_get_true resolves the DESCRIPTOR;
 * this resolves the ID, which is what anything storing a type id in a heap
 * header needs -- an array created through `typedef X array<T,0>` must record
 * the array's own id, not the typedef's, or every later reader has to know
 * about the indirection too. */
kqvm_type_id_t kqvm_rtti_true_type_id(const kqvm_rtti_table_t* table, kqvm_type_id_t type_id) {
    const kqvm_type_desc_t* desc = kqvm_rtti_get(table, type_id);
    int guard = 0;
    while (desc != NULL && desc->kind == KQVM_TDK_TYPEDEF && desc->parent_count > 0 && guard < 32) {
        type_id = desc->parent_type_ids[0];
        desc = kqvm_rtti_get(table, type_id);
        guard++;
    }
    return type_id;
}

/* Strips ONE trailing compiler-mangling suffix (`_<digits>` or
 * `_s<10 lowercase hex>`) if present, else copies `name` unchanged --
 * Exported because both `lang.rtti`'s own introspection and a stack
 * trace's frame names need it. The exact same detection rule kqvm_name_matches_hook (rt_actors.c, the
 * actor-lifecycle-hook matching) uses, just producing the
 * demangled STRING itself rather than a boolean match. Truncates
 * (never overflows) if `name` doesn't fit `out_cap`.
 */
void kqvm_rtti_demangle_name(const char* name, char* out, size_t out_cap) {
    size_t len = strlen(name);
    size_t keep = len;
    const char* last_us = strrchr(name, '_');
    if (last_us != NULL) {
        const char* suffix = last_us + 1;
        size_t suffix_len = strlen(suffix);
        int mangled = 0;
        if (suffix_len > 0) {
            int all_digits = 1;
            for (size_t i = 0; i < suffix_len; i++) {
                if (suffix[i] < '0' || suffix[i] > '9') {
                    all_digits = 0;
                    break;
                }
            }
            if (all_digits) {
                mangled = 1;
            } else if (suffix_len == 11 && suffix[0] == 's') {
                int all_hex = 1;
                for (size_t i = 1; i < suffix_len; i++) {
                    char c = suffix[i];
                    if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) {
                        all_hex = 0;
                        break;
                    }
                }
                mangled = all_hex;
            }
        }
        if (mangled) {
            keep = (size_t)(last_us - name);
        }
    }
    if (keep >= out_cap) {
        keep = out_cap - 1;
    }
    memcpy(out, name, keep);
    out[keep] = '\0';
}

const char* kqvm_rtti_written_name(const kqvm_rtti_table_t* table, const kqvm_type_desc_t* d) {
    uint32_t idx = d != NULL ? KQVM_RTTI_WRITTEN(d) : 0u;
    if (table == NULL || idx == 0) {
        return NULL;
    }
    const char* w = kqvm_rtti_string(table, idx);
    return w != NULL && w[0] != '\0' ? w : NULL;
}

void kqvm_rtti_display_type(const kqvm_rtti_table_t* table, const kqvm_type_desc_t* d, char* out, size_t out_cap) {
    if (out_cap == 0) {
        return;
    }
    const char* written = kqvm_rtti_written_name(table, d);
    if (written != NULL) {
        snprintf(out, out_cap, "%s", written);
        return;
    }
    const char* raw = d != NULL ? kqvm_rtti_string(table, d->name_idx) : NULL;
    kqvm_rtti_demangle_name(raw != NULL ? raw : "?", out, out_cap);
}

/* The byte offset of a class field looked up BY NAME, walking parents first
 * so an inherited field resolves the same way the compiler laid it out.
 * Returns 0 if there is no such field. Needed wherever the VM itself has to
 * touch a field the standard library declares -- an exception's `cause` and
 * `stack_trace` are the two. */


void kqvm_rtti_set_class_kind(kqvm_rtti_table_t* table, kqvm_type_id_t type_id, int is_actor, int is_interface) {
    kqvm_type_desc_t* desc = (kqvm_type_desc_t*)kqvm_rtti_get(table, type_id);
    if (desc != NULL) {
        desc->is_actor = is_actor ? 1u : 0u;
        desc->is_interface = is_interface ? 1u : 0u;
    }
}

uint8_t kqvm_rtti_file_kind(const kqvm_type_desc_t* desc) {
    if (desc == NULL) {
        return 0;
    }
    switch (desc->kind) {
        case KQVM_TDK_TYPEDEF: return 1;
        case KQVM_TDK_ARRAY: return 2;
        case KQVM_TDK_POINTER: return 3;
        case KQVM_TDK_STRUCT: return 4;
        case KQVM_TDK_ENUM: return desc->is_flags ? 18 : 5;
        case KQVM_TDK_TUPLE: return 6;
        case KQVM_TDK_VARIANT: return 7;
        case KQVM_TDK_FUNCTION: return 9;
        case KQVM_TDK_FUTURE: return desc->is_stream ? 17 : 14;
        case KQVM_TDK_CLASS:
            if (desc->is_interface) {
                return desc->is_actor ? 16 : 15;
            }
            return desc->is_actor ? 13 : 8;
        default: return 0;
    }
}

void kqvm_rtti_set_expected_kind(kqvm_rtti_table_t* table, kqvm_type_id_t type_id, uint8_t file_kind) {
    kqvm_type_desc_t* desc = (kqvm_type_desc_t*)kqvm_rtti_get(table, type_id);
    if (desc != NULL) {
        desc->expected_kind = file_kind;
    }
}

int kqvm_rtti_is_actor_class(const kqvm_rtti_table_t* table, kqvm_type_id_t type_id) {
    const kqvm_type_desc_t* desc = kqvm_rtti_get_true(table, type_id);
    return desc != NULL && desc->kind == KQVM_TDK_CLASS && desc->is_actor != 0;
}

int kqvm_rtti_field_offset_by_name(const kqvm_rtti_table_t* table, kqvm_type_id_t type_id,
                                   const char* name, int64_t* out_offset) {
    const kqvm_type_desc_t* desc = kqvm_rtti_get_true(table, type_id);
    if (desc == NULL || name == NULL) {
        return 0;
    }
    /* A class's parents are laid out one after the other after its vtable
     * (kqvm_rtti_own_field_offset): a field found in a later parent is at
     * its offset in that parent plus the fields of the parents before it. */
    uint32_t current = 8;
    int later = 0;
    for (uint32_t i = 0; i < desc->parent_count; i++) {
        const kqvm_type_desc_t* pd = kqvm_rtti_get(table, desc->parent_type_ids[i]);
        int class_parent = desc->kind == KQVM_TDK_CLASS && pd != NULL && pd->kind == KQVM_TDK_CLASS;
        uint32_t first = class_parent ? kqvm_rtti_place_parent(table, desc->parent_type_ids[i], later, &current, NULL) : 8u;
        if (kqvm_rtti_field_offset_by_name(table, desc->parent_type_ids[i], name, out_offset)) {
            *out_offset += (int64_t)first - 8;
            return 1;
        }
        if (class_parent) {
            later = 1;
        }
    }
    for (uint32_t i = 0; i < desc->field_count; i++) {
        const char* fname = kqvm_rtti_string(table, desc->fields[i].name_idx);
        if (fname != NULL && strcmp(fname, name) == 0) {
            return kqvm_rtti_own_field_offset(table, desc, i, out_offset);
        }
    }
    return 0;
}

int kqvm_rtti_own_field_offset(const kqvm_rtti_table_t* table, const kqvm_type_desc_t* desc, uint32_t field_index,
                               int64_t* out_offset) {
    if (desc == NULL || field_index >= desc->field_count) {
        return 0;
    }
    uint32_t current;
    if (desc->kind == KQVM_TDK_CLASS) {
        current = 8;
        int later = 0;
        for (uint32_t i = 0; i < desc->parent_count; i++) {
            const kqvm_type_desc_t* pd = kqvm_rtti_get(table, desc->parent_type_ids[i]);
            if (pd == NULL || pd->kind != KQVM_TDK_CLASS) {
                continue;
            }
            kqvm_rtti_place_parent(table, desc->parent_type_ids[i], later, &current, NULL);
            later = 1;
        }
    } else if (desc->kind == KQVM_TDK_STRUCT || desc->kind == KQVM_TDK_TUPLE) {
        current = 0;
    } else {
        return 0;
    }
    for (uint32_t i = 0; i < field_index; i++) {
        current = (current + 3u) & ~3u;
        current += kqvm_rtti_field_storage_size(table, desc->fields[i].type_id);
    }
    current = (current + 3u) & ~3u;
    *out_offset = (int64_t)current;
    return 1;
}

int kqvm_rtti_variant_type_by_tag(const kqvm_rtti_table_t* table, kqvm_type_id_t variant_id,
                                  uint32_t tag_value, kqvm_type_id_t* out_type) {
    const kqvm_type_desc_t* desc = kqvm_rtti_get(table, variant_id);
    if (desc == NULL || desc->kind != KQVM_TDK_VARIANT) {
        return 0;
    }
    for (uint32_t i = 0; i < desc->variant_arm_count; i++) {
        if (desc->variant_arms[i].tag_value == tag_value) {
            *out_type = desc->variant_arms[i].type_id;
            return 1;
        }
    }
    return 0;
}

/* A typedef whose target is laid out BY VALUE -- a primitive, an enum, a
 * struct, a variant, a by-value tuple -- is laid out exactly like that target, as a
 * field, an element or a value: `typedef P struct Point` is a Point. Its
 * target is returned. Any other type comes back unchanged: a non-typedef,
 * and a typedef to a reference (a class, an array, `map<K,V>`, whose target
 * is a reference record) keeps the 8-byte handle. */
static kqvm_type_id_t kqvm_rtti_by_value_target(const kqvm_rtti_table_t* table, kqvm_type_id_t type_id) {
    const kqvm_type_desc_t* desc = kqvm_rtti_get(table, type_id);
    if (desc == NULL || desc->kind != KQVM_TDK_TYPEDEF) {
        return type_id;
    }
    kqvm_type_id_t target = kqvm_rtti_true_type_id(table, type_id);
    if (target < KQVM_USER_TYPE_ID_START) {
        return target; /* `typedef Id int32`: an int32 */
    }
    const kqvm_type_desc_t* td = kqvm_rtti_get(table, target);
    if (td == NULL) {
        return type_id;
    }
    switch (td->kind) {
        case KQVM_TDK_ENUM:
        case KQVM_TDK_STRUCT:
        case KQVM_TDK_VARIANT:
        case KQVM_TDK_TUPLE:
            return target;
        default:
            return type_id;
    }
}

int kqvm_rtti_is_value_composite_slow(const kqvm_rtti_table_t* table, kqvm_type_id_t type_id) {
    if (table != NULL && table->facts_valid && type_id >= KQVM_USER_TYPE_ID_START) {
        size_t idx = (size_t)type_id - KQVM_USER_TYPE_ID_START;
        if (idx < KQVM_RTTI_FACTS(table)) {
            return table->facts[idx].value_composite;
        }
    }
    type_id = kqvm_rtti_by_value_target(table, type_id);
    if (type_id < KQVM_USER_TYPE_ID_START) {
        return 0; /* a typedef to a primitive */
    }
    const kqvm_type_desc_t* desc = kqvm_rtti_get(table, type_id);
    if (desc == NULL) {
        return 0;
    }
    if (desc->kind != KQVM_TDK_STRUCT && desc->kind != KQVM_TDK_TUPLE && desc->kind != KQVM_TDK_VARIANT) {
        return 0;
    }
    /* No tuple is special-cased by its NAME: a compiler record reached by
     * its address (a function object, a closure environment, an iterator
     * state, a map key/value pair) is held in a register tagged
     * `pointer<tuple>` by `alloc`, so the pointer, not the tuple, is what
     * stays an 8-byte reference on the stack. */
    return 1;
}

size_t kqvm_rtti_array_element_size(const kqvm_rtti_table_t* table, kqvm_type_id_t element_type_id) {
    if (kqvm_rtti_is_value_composite(table, element_type_id)) {
        return (size_t)kqvm_rtti_type_size(table, element_type_id);
    }
    /* `typedef Id int16` as an element is an int16 (section 3.7 of the VM
     * guide: a typedef to a primitive is its target in every column) -- the
     * typedef's own id would fall into kqvm_primitive_size's 8-byte default
     * for user types, which the storage-size table test caught. */
    kqvm_type_id_t target = kqvm_rtti_by_value_target(table, element_type_id);
    if (target < KQVM_USER_TYPE_ID_START) {
        return kqvm_primitive_size(target);
    }
    return kqvm_primitive_size(element_type_id);
}

int kqvm_rtti_array_read_header(const kqvm_rtti_table_t* table, const uint8_t* buf,
                                uint64_t header_addr, kqvm_array_header_view_t* out_view) {
    uint32_t type_id32;
    uint8_t layout;
    memcpy(&out_view->size, buf + header_addr + KQVM_ARR_OFF_SIZE, sizeof(out_view->size));
    memcpy(&out_view->capacity, buf + header_addr + KQVM_ARR_OFF_CAPACITY, sizeof(out_view->capacity));
    memcpy(&type_id32, buf + header_addr + KQVM_ARR_OFF_TYPE_ID, sizeof(type_id32));
    layout = buf[header_addr + KQVM_ARR_OFF_LAYOUT];
    out_view->array_type = type_id32;
    out_view->is_indirect = (layout == KQVM_ARR_LAYOUT_INDIRECT);
    if (out_view->is_indirect) {
        memcpy(&out_view->elements_off, buf + header_addr + KQVM_ARR_OFF_ELEMENTS_PTR, sizeof(out_view->elements_off));
    } else {
        out_view->elements_off = header_addr + KQVM_ARR_INLINE_HEADER_SIZE;
    }

    const kqvm_type_desc_t* desc = kqvm_rtti_get(table, out_view->array_type);
    if (desc == NULL) {
        return 0;
    }
    out_view->element_type = desc->element_type_id;
    out_view->elem_size = kqvm_rtti_array_element_size(table, out_view->element_type);
    return out_view->elem_size != 0;
}

/* Whether two class entries are the same class under two ids. A program that
 * links a `.kqd` holds a copy of the classes the library brings (its own
 * `koloq_exception` among them) next to its own: a class name carries its
 * module, so one name is one class -- unless the two are the own types of two
 * loads (two versions of one module loaded together): two classes. */
static int kqvm_rtti_same_class(const kqvm_rtti_table_t* table, const kqvm_type_desc_t* a,
                               kqvm_type_id_t b_id) {
    const kqvm_type_desc_t* b = kqvm_rtti_get(table, b_id);
    if (b == NULL || a->kind != KQVM_TDK_CLASS || b->kind != KQVM_TDK_CLASS) {
        return 0;
    }
    if (a->owner_load != 0 && b->owner_load != 0 && a->owner_load != b->owner_load) {
        return 0;
    }
    const char* an = kqvm_rtti_string(table, a->name_idx);
    const char* bn = kqvm_rtti_string(table, b->name_idx);
    return an != NULL && bn != NULL && an[0] != '\0' && strcmp(an, bn) == 0;
}

int kqvm_rtti_is_from(const kqvm_rtti_table_t* table, kqvm_type_id_t data_type_id,
                      kqvm_type_id_t target_type_id) {
    if (data_type_id == target_type_id) {
        return 1;
    }
    const kqvm_type_desc_t* desc = kqvm_rtti_get(table, data_type_id);
    if (desc == NULL) {
        return 0;
    }
    if (kqvm_rtti_same_class(table, desc, target_type_id)) {
        return 1;
    }
    for (uint32_t i = 0; i < desc->parent_count; i++) {
        if (kqvm_rtti_is_from(table, desc->parent_type_ids[i], target_type_id)) {
            return 1;
        }
    }
    return 0;
}

uint32_t kqvm_rtti_type_size(const kqvm_rtti_table_t* table, kqvm_type_id_t type_id) {
    if (type_id < KQVM_USER_TYPE_ID_START) {
        return (uint32_t)kqvm_primitive_size(type_id);
    }
    if (table != NULL && table->facts_valid) {
        size_t idx = (size_t)type_id - KQVM_USER_TYPE_ID_START;
        if (idx < KQVM_RTTI_FACTS(table)) {
            return table->facts[idx].type_size;
        }
    }
    type_id = kqvm_rtti_by_value_target(table, type_id);
    if (type_id < KQVM_USER_TYPE_ID_START) {
        return (uint32_t)kqvm_primitive_size(type_id); /* a typedef to a primitive */
    }
    const kqvm_type_desc_t* desc = kqvm_rtti_get(table, type_id);
    if (desc == NULL) {
        return 0;
    }
    switch (desc->kind) {
        case KQVM_TDK_CLASS:
            return kqvm_rtti_class_size(table, type_id);
        case KQVM_TDK_ARRAY:
            /* An array's own size AS A VALUE is the 8-byte ADDRESS
             * handle it's always referenced through -- NOT
             * element_size*capacity+header (ARRAY_CREATE_*'s own,
             * different sizing rule): an array is sized exactly like
             * an ADDRESS.
             */
            return 8;
        case KQVM_TDK_POINTER:
            /* A pointer is the address it holds, sized as an ADDRESS:
             * `new pointer<T>(a)` -- a cell allocated to hold a pointer --
             * faults at its ALLOC if this case answers 0. */
            return 8;
        case KQVM_TDK_STRUCT:
        case KQVM_TDK_TUPLE: {
            /* Sum of every field's storage size, each 4-byte aligned
             * BEFORE being added (align-then-add, unlike a class's own
             * fields, which align AFTER: the two rules differ, so a
             * struct's size must not be computed by analogy to a
             * class's). No vtable slot.
             * TUPLE uses the identical algorithm (a tuple and a struct
             * with the same field types share the layout byte for byte).
             */
            uint32_t size = 0;
            for (uint32_t i = 0; i < desc->field_count; i++) {
                size = (size + 3u) & ~3u;
                size += kqvm_rtti_field_storage_size(table, desc->fields[i].type_id);
            }
            /* A struct without fields (a case without data of a sum type) takes one byte, as
             * the compiler counts it: an object has a block, a value a payload, and a size of
             * 0 stays what it means everywhere else -- an unknown type. */
            return size == 0 ? 1u : size;
        }
        case KQVM_TDK_VARIANT: {
            /* 4-byte discriminant + the largest arm, 4-byte aligned, so
             * any arm fits in place without resizing the variant.
             */
            uint32_t big = 0;
            for (uint32_t i = 0; i < desc->variant_arm_count; i++) {
                uint32_t arm_size = kqvm_rtti_type_size(table, desc->variant_arms[i].type_id);
                if (arm_size > big) {
                    big = arm_size;
                }
            }
            return 4u + ((big + 3u) & ~3u);
        }
        case KQVM_TDK_ENUM:
            /* Every enum is backed by a plain int32, so it is sized as
             * an INT32: 4 bytes. Without this case (falling to `default:
             * return 0`), kqvm_rtti_field_storage_size's own fallback to
             * this function would answer 0 for an enum-typed field, not
             * 4, which shifts every LATER field's own offset in any
             * class/struct with an enum field. kqvm_primitive_size cannot
             * size an enum either: it has no RTTI, and its table-less
             * default gives an enum a wrong 8-byte size -- see that
             * function's own doc comment. Field sizes therefore go
             * through kqvm_rtti_field_storage_size, which consults this
             * table first.
             */
            return 4u;
        default:
            return 0;
    }
}

uint32_t kqvm_rtti_field_storage_size(const kqvm_rtti_table_t* table, kqvm_type_id_t type_id) {
    if (type_id < KQVM_USER_TYPE_ID_START) {
        return kqvm_rtti_type_size(table, type_id); /* a true primitive -- its own exact width */
    }
    if (table != NULL && table->facts_valid) {
        size_t idx = (size_t)type_id - KQVM_USER_TYPE_ID_START;
        if (idx < KQVM_RTTI_FACTS(table)) {
            return table->facts[idx].storage_size;
        }
    }
    type_id = kqvm_rtti_by_value_target(table, type_id);
    if (type_id < KQVM_USER_TYPE_ID_START) {
        return (uint32_t)kqvm_primitive_size(type_id); /* a typedef to a primitive */
    }
    const kqvm_type_desc_t* desc = kqvm_rtti_get(table, type_id);
    if (desc == NULL) {
        /* Unregistered, or a user type the RTTI doesn't model with
         * its own KQVM_TDK_* kind (function types, map types -- e.g.
         * PriorityQueue.cmp, a `fn(int32,int32)->int32` class field,
         * and `map<K,V>`-typed fields, which kqvm_rtti_type_size()'s
         * own `default: return 0` would size 0, shifting every later
         * field). 8 bytes is the safe reference-semantics default, the
         * same one kqvm_primitive_size()'s own table-less `default`
         * branch gives every user type id; it applies to anything
         * this function doesn't have a MORE PRECISE answer for below.
         * A field of such a type holds an address, never the value
         * itself.
         */
        return 8u;
    }
    switch (desc->kind) {
        case KQVM_TDK_CLASS:
        case KQVM_TDK_ARRAY:
        case KQVM_TDK_FUTURE:
            return 8u; /* reference semantics: always an 8-byte ADDRESS handle */
        case KQVM_TDK_ENUM:
            return 4u; /* its own int32 backing */
        case KQVM_TDK_STRUCT:
        case KQVM_TDK_TUPLE:
        case KQVM_TDK_VARIANT:
            return kqvm_rtti_type_size(table, type_id); /* value semantics: its own true inline size */
        default:
            /* TYPEDEF, NONE, or any other kind without its own explicit
             * case above -- same safe 8-byte default as the unregistered
             * case, for the identical reason.
             */
            return 8u;
    }
}

/* The GC's "must I follow this field?" predicate, kept next to the sizing
 * rule it is derived from so the two cannot drift: ENUM (4 bytes) and
 * STRUCT/TUPLE/VARIANT (their own inline size) are the ONLY user-type
 * field kinds kqvm_rtti_field_storage_size lays out at anything other than
 * an 8-byte handle, so every other kind -- TYPEDEF included, and a type
 * the RTTI does not model at all (desc == NULL, which that
 * function also gives 8 bytes) -- holds an address.
 *
 * Deriving it rather than listing the kinds is the whole point: a list
 * of CLASS/ARRAY/FUTURE would silently drop every TYPEDEF field -- and
 * `map<K,V>` is exactly that, a typedef to `__koloq_map_ptr`. A map held
 * in a CLASS FIELD would then never be marked through that field and
 * would survive only when kqvm_gc_scan_stack_conservative happens to find
 * its address in some frame, which it does most of the time; so no
 * ordinary run shows the trap, and the GC-stress build
 * (`make bin/kqvm_gcstress`) is the one that catches it (on
 * collections/orderedmap).
 */
int kqvm_rtti_is_reference_field(const kqvm_rtti_table_t* table, kqvm_type_id_t type_id) {
    if (type_id < KQVM_USER_TYPE_ID_START) {
        return type_id == KQVM_TYPE_STRING || type_id == KQVM_TYPE_ADDRESS;
    }
    if (table != NULL && table->facts_valid) {
        size_t idx = (size_t)type_id - KQVM_USER_TYPE_ID_START;
        if (idx < KQVM_RTTI_FACTS(table)) {
            return table->facts[idx].reference_field;
        }
    }
    type_id = kqvm_rtti_by_value_target(table, type_id);
    if (type_id < KQVM_USER_TYPE_ID_START) {
        return type_id == KQVM_TYPE_STRING || type_id == KQVM_TYPE_ADDRESS; /* a typedef to a primitive */
    }
    const kqvm_type_desc_t* desc = kqvm_rtti_get(table, type_id);
    if (desc == NULL) {
        return 1;
    }
    return desc->kind != KQVM_TDK_ENUM && desc->kind != KQVM_TDK_STRUCT &&
           desc->kind != KQVM_TDK_TUPLE && desc->kind != KQVM_TDK_VARIANT;
}

/* The first registered POINTER whose pointee is `type_id`, by a scan of
 * entries [lo, hi); 0 if none. */
static kqvm_type_id_t kqvm_rtti_scan_pointer_to(const kqvm_rtti_table_t* table, kqvm_type_id_t type_id,
                                              size_t lo, size_t hi) {
    size_t committed = KQVM_RTTI_COMMITTED(table);
    for (size_t i = lo; i < hi && i < committed; i++) {
        if (table->entries[i].kind == KQVM_TDK_POINTER && table->entries[i].element_type_id == type_id &&
            !table->entries[i].retired) {
            return (kqvm_type_id_t)(i + KQVM_USER_TYPE_ID_START);
        }
    }
    return 0;
}

/* Links every POINTER of entries [lo, hi) to its pointee's fact when that
 * pointee is itself in [lo, hi) (or, with `prims`, a primitive): an import
 * never writes a fact other actors may be reading. First pointer wins. */
static void kqvm_rtti_link_pointers(kqvm_rtti_table_t* table, size_t lo, size_t hi, int prims) {
    for (size_t i = lo; i < hi; i++) {
        table->facts[i].pointer_to = 0;
    }
    for (size_t i = lo; i < hi; i++) {
        if (table->entries[i].kind != KQVM_TDK_POINTER) {
            continue;
        }
        kqvm_type_id_t ptr = (kqvm_type_id_t)(i + KQVM_USER_TYPE_ID_START);
        kqvm_type_id_t pointee = table->entries[i].element_type_id;
        if (pointee < KQVM_USER_TYPE_ID_START) {
            if (prims && table->prim_pointer_to[pointee] == 0) {
                table->prim_pointer_to[pointee] = ptr;
            }
            continue;
        }
        size_t p = (size_t)pointee - KQVM_USER_TYPE_ID_START;
        if (p >= lo && p < hi && table->facts[p].pointer_to == 0) {
            table->facts[p].pointer_to = ptr;
        }
    }
}

kqvm_type_id_t kqvm_rtti_pointer_to(const kqvm_rtti_table_t* table, kqvm_type_id_t type_id) {
    if (table == NULL) {
        return 0;
    }
    if (type_id < KQVM_USER_TYPE_ID_START) {
        if (table->facts_valid) {
            kqvm_type_id_t prim = table->prim_pointer_to[type_id];
            return prim != 0 ? prim : kqvm_rtti_scan_pointer_to(table, type_id, table->frozen_used, KQVM_RTTI_FACTS(table));
        }
        return kqvm_rtti_scan_pointer_to(table, type_id, 0, table->used);
    }
    size_t idx = (size_t)type_id - KQVM_USER_TYPE_ID_START;
    if (table->facts_valid && table->facts != NULL && idx < KQVM_RTTI_FACTS(table)) {
        /* A library loaded at run time may bring the pointer to a type of the program or of a
         * library loaded before it, whose fact is not written then (see above). */
        kqvm_type_id_t known = table->facts[idx].pointer_to;
        return known != 0 ? known : kqvm_rtti_scan_pointer_to(table, type_id, table->frozen_used, KQVM_RTTI_FACTS(table));
    }
    return kqvm_rtti_scan_pointer_to(table, type_id, 0, table->used);
}

/* P8.2 (kqvm_trace_slot_t): one field of a trace list -- the decision
 * trace.c's kqvm_gc_mark_field takes at run time, taken here. `out` NULL
 * only counts. */
static void kqvm_rtti_trace_field(const kqvm_rtti_table_t* table, kqvm_type_id_t t, uint32_t offset,
                                 kqvm_trace_slot_t* out, size_t* n) {
    kqvm_type_id_t inline_type;
    if (t >= KQVM_USER_TYPE_ID_START && kqvm_rtti_is_value_composite(table, t)) {
        inline_type = t;
    } else if (kqvm_rtti_is_reference_field(table, t) && !kqvm_rtti_holds_id(table, t)) {
        inline_type = 0;
    } else {
        return;
    }
    if (out != NULL) {
        out[*n].offset = offset;
        out[*n].inline_type = inline_type;
    }
    (*n)++;
}

/* The walk of trace.c's kqvm_gc_scan_class_fields_from: parents first, one
 * cursor, each field aligned to 4 then advanced by its storage size. */
static void kqvm_rtti_trace_class_fields(const kqvm_rtti_table_t* table, kqvm_type_id_t class_id,
                                        uint32_t* current, kqvm_trace_slot_t* out, size_t* n) {
    const kqvm_type_desc_t* desc = kqvm_rtti_get(table, class_id);
    if (desc == NULL || desc->kind != KQVM_TDK_CLASS) {
        return;
    }
    int later = 0;
    for (uint32_t i = 0; i < desc->parent_count; i++) {
        const kqvm_type_desc_t* pd = kqvm_rtti_get(table, desc->parent_type_ids[i]);
        if (pd == NULL || pd->kind != KQVM_TDK_CLASS) {
            continue;
        }
        if (later) { /* the hidden word of a later parent (kqvm_rtti_place_parent): nothing to trace in it */
            *current = ((*current + 7u) & ~7u) + 8u;
        }
        kqvm_rtti_trace_class_fields(table, desc->parent_type_ids[i], current, out, n);
        later = 1;
    }
    for (uint32_t i = 0; i < desc->field_count; i++) {
        *current = (*current + 3u) & ~3u;
        kqvm_type_id_t t = desc->fields[i].type_id;
        kqvm_rtti_trace_field(table, t, *current, out, n);
        *current += kqvm_rtti_field_storage_size(table, t);
    }
}

/* One type's list: a CLASS is its vtable pointer at 0 then its fields from
 * 8 (kqvm_gc_scan_class), a STRUCT/TUPLE its fields from 0
 * (kqvm_gc_scan_struct_fields). Returns 0 for any other kind. */
static int kqvm_rtti_trace_type(const kqvm_rtti_table_t* table, size_t idx, kqvm_trace_slot_t* out, size_t* n) {
    const kqvm_type_desc_t* desc = &table->entries[idx];
    if (desc->kind == KQVM_TDK_CLASS) {
        kqvm_rtti_trace_field(table, KQVM_TYPE_ADDRESS, 0, out, n);
        uint32_t current = 8;
        kqvm_rtti_trace_class_fields(table, (kqvm_type_id_t)(idx + KQVM_USER_TYPE_ID_START), &current, out, n);
        return 1;
    }
    if (desc->kind == KQVM_TDK_STRUCT || desc->kind == KQVM_TDK_TUPLE) {
        uint32_t current = 0;
        for (uint32_t i = 0; i < desc->field_count; i++) {
            current = (current + 3u) & ~3u;
            kqvm_type_id_t t = desc->fields[i].type_id;
            kqvm_rtti_trace_field(table, t, current, out, n);
            current += kqvm_rtti_field_storage_size(table, t);
        }
        return 1;
    }
    return 0;
}

/* Builds every trace list of entries [0, used): a counting pass, one block,
 * a filling pass. Not fatal when the block cannot be had: no type then has
 * a list, and the collector walks fields as it always did. */
static void kqvm_rtti_build_traces(kqvm_rtti_table_t* table, size_t used) {
    if (table->trace_slots != NULL) {
        pal_free(table->trace_slots);
        table->trace_slots = NULL;
    }
    if (table->hidden_words != NULL) {
        pal_free(table->hidden_words);
        table->hidden_words = NULL;
    }
    if (table->hidden_ranges != NULL) {
        pal_free(table->hidden_ranges);
        table->hidden_ranges = NULL;
    }
    table->hidden_range_count = 0;
    table->trace_slot_count = 0;
    if (table->trace_ranges != NULL) {
        pal_free(table->trace_ranges);
        table->trace_ranges = NULL;
    }
    table->trace_range_count = 0;
    if (used == 0) {
        return;
    }
    kqvm_trace_range_t* ranges = (kqvm_trace_range_t*)pal_alloc(sizeof(kqvm_trace_range_t) * used);
    if (ranges == NULL) {
        return;
    }
    size_t total = 0;
    for (size_t i = 0; i < used; i++) {
        (void)kqvm_rtti_trace_type(table, i, NULL, &total);
    }
    if (total > 0) {
        table->trace_slots = (kqvm_trace_slot_t*)pal_alloc(sizeof(kqvm_trace_slot_t) * total);
        if (table->trace_slots == NULL) {
            pal_free(ranges);
            return;
        }
    }
    size_t n = 0;
    for (size_t i = 0; i < used; i++) {
        size_t first = n;
        ranges[i].first = (uint32_t)first;
        ranges[i].count = KQVM_TRACE_NONE;
        if (kqvm_rtti_trace_type(table, i, table->trace_slots, &n)) {
            ranges[i].count = (uint32_t)(n - first);
        }
    }
    table->trace_slot_count = n;
    table->trace_ranges = ranges;
    table->trace_range_count = used;

    /* the hidden words (model B), the same two passes */
    size_t hidden_total = 0;
    for (size_t i = 0; i < used; i++) {
        if (table->entries[i].kind == KQVM_TDK_CLASS) {
            hidden_total += kqvm_rtti_hidden_words(table, (kqvm_type_id_t)(i + KQVM_USER_TYPE_ID_START), NULL, 0);
        }
    }
    kqvm_trace_range_t* hranges = (kqvm_trace_range_t*)pal_alloc(sizeof(kqvm_trace_range_t) * used);
    uint32_t* hwords = hidden_total > 0 ? (uint32_t*)pal_alloc(sizeof(uint32_t) * hidden_total) : NULL;
    if (hranges == NULL || (hidden_total > 0 && hwords == NULL)) {
        pal_free(hranges);
        pal_free(hwords);
        return;
    }
    size_t hn = 0;
    for (size_t i = 0; i < used; i++) {
        hranges[i].first = (uint32_t)hn;
        hranges[i].count = KQVM_TRACE_NONE;
        if (table->entries[i].kind == KQVM_TDK_CLASS) {
            /* `hwords` is NULL when no class has a hidden word: NULL + 0 is undefined
             * behaviour, which Apple clang 17's UBSan reports on every program. */
            size_t c = kqvm_rtti_hidden_words(table, (kqvm_type_id_t)(i + KQVM_USER_TYPE_ID_START), hwords != NULL ? hwords + hn : NULL, hidden_total - hn);
            hranges[i].count = (uint32_t)c;
            hn += c;
        }
    }
    table->hidden_words = hwords;
    table->hidden_ranges = hranges;
    table->hidden_range_count = used;
}

/* The array facts of `id` (kqvm_type_facts_t), computed as kqvm_array_load does. */
static void kqvm_rtti_array_facts(const kqvm_rtti_table_t* table, kqvm_type_id_t id, kqvm_type_facts_t* f) {
    f->array_ok = 0;
    f->array_type = 0;
    f->array_element_type = 0;
    f->array_elem_size = 0;
    kqvm_type_id_t t = kqvm_rtti_true_type_id(table, id);
    const kqvm_type_desc_t* desc = kqvm_rtti_get(table, t);
    if (desc == NULL) {
        return;
    }
    size_t size = kqvm_rtti_array_element_size(table, desc->element_type_id);
    if (size == 0 || size > UINT32_MAX) {
        return;
    }
    f->array_ok = 1;
    f->array_type = t;
    f->array_element_type = desc->element_type_id;
    f->array_elem_size = (uint32_t)size;
}

/* Resolves the cases of the variants of entries [lo, hi), whose facts are known (kqvm_variant_arm_t). */
static void kqvm_rtti_resolve_cases(kqvm_rtti_table_t* table, size_t lo, size_t hi) {
    for (size_t i = lo; i < hi; i++) {
        kqvm_type_desc_t* d = &table->entries[i];
        for (uint32_t k = 0; d->kind == KQVM_TDK_VARIANT && k < d->variant_arm_count; k++) {
            kqvm_variant_arm_t* arm = &d->variant_arms[k];
            arm->boxed_pointer = 0;
            if (arm->type_id < KQVM_USER_TYPE_ID_START) continue;
            kqvm_type_id_t held = kqvm_rtti_true_type_id(table, arm->type_id);
            const kqvm_type_desc_t* hd = kqvm_rtti_get(table, held);
            if (hd == NULL || (hd->kind != KQVM_TDK_STRUCT && hd->kind != KQVM_TDK_TUPLE) ||
                !kqvm_rtti_is_value_composite(table, held)) {
                continue;
            }
            kqvm_type_id_t ptr = kqvm_rtti_pointer_to(table, held);
            arm->boxed_type = held;
            arm->boxed_size = kqvm_rtti_type_size(table, arm->type_id);
            arm->boxed_pointer = ptr != 0 ? ptr : kqvm_rtti_pointer_to(table, arm->type_id);
        }
    }
}

void kqvm_rtti_freeze(kqvm_rtti_table_t* table) {
    if (table == NULL || table->capacity == 0) {
        return;
    }
    if (table->facts == NULL) {
        size_t bytes = sizeof(kqvm_type_facts_t) * table->capacity;
        if (table->reserved) {
            table->facts = (kqvm_type_facts_t*)pal_mem_reserve(bytes);
            if (table->facts != NULL &&
                !pal_mem_commit(table->facts, 0,
                                kqvm_rtti_round_up(sizeof(kqvm_type_facts_t) * table->committed, bytes))) {
                pal_mem_release(table->facts, bytes);
                table->facts = NULL;
            }
        } else {
            table->facts = (kqvm_type_facts_t*)pal_alloc(bytes);
        }
        if (table->facts == NULL) {
            return; /* not fatal: every getter still computes its own answer */
        }
    }
    /* Deliberately still 0 while filling, so each getter below takes its
     * ordinary computing path instead of reading a half-written table. */
    table->facts_valid = 0;
    KQVM_RTTI_FACTS_SET(table, 0);
    /* The facts of the entries the program's types take; a library loaded later computes its
     * own range (kqvm_rtti_compute_facts_range). A large table is not walked whole. */
    size_t used = 0;
    for (size_t i = 0; i < table->used; i++) {
        if (table->entries[i].kind != KQVM_TDK_NONE) {
            used = i + 1;
        }
    }
    for (size_t i = 0; i < used; i++) {
        kqvm_type_id_t id = (kqvm_type_id_t)(i + KQVM_USER_TYPE_ID_START);
        table->facts[i].value_composite = (uint8_t)kqvm_rtti_is_value_composite(table, id);
        table->facts[i].is_enum = (uint8_t)kqvm_rtti_is_enum_slow(table, id);
        table->facts[i].holds_id = (uint8_t)kqvm_rtti_holds_id_slow(table, id);
        table->facts[i].holds_arrays = (uint8_t)kqvm_rtti_holds_arrays_slow(table, id);
        table->facts[i].reference_field = (uint8_t)kqvm_rtti_is_reference_field(table, id);
        table->facts[i].storage_size = kqvm_rtti_field_storage_size(table, id);
        table->facts[i].type_size = kqvm_rtti_type_size(table, id);
        kqvm_rtti_array_facts(table, id, &table->facts[i]);
    }
    for (size_t i = 0; i < KQVM_USER_TYPE_ID_START; i++) {
        table->prim_pointer_to[i] = 0;
    }
    kqvm_rtti_link_pointers(table, 0, used, 1);
    table->frozen_used = used;
    kqvm_rtti_build_name_index(table, used);
    kqvm_rtti_build_traces(table, used);
    KQVM_RTTI_FACTS_SET(table, used);
    table->facts_valid = 1;
    kqvm_rtti_resolve_cases(table, 0, used);

    /* See reflect_any_class in rtti.h. */
    table->reflect_any_class = 0;
    table->map_buckets_type_id = kqvm_rtti_find_type_by_name(table, "__koloq_map_buckets"); /* see rtti.h */
    table->map_header_type_id = kqvm_rtti_find_type_by_name(table, "__koloq_map_header");
    kqvm_type_id_t any = kqvm_rtti_find_type_by_name(table, "lang_reflect_Any");
    int64_t off = 0;
    if (any != 0 && kqvm_rtti_field_offset_by_name(table, any, "_box", &off) && off >= 0) {
        table->reflect_any_class = any;
        table->reflect_any_addr_offset = (uint32_t)off;
    }
}

void kqvm_rtti_compute_facts_range(kqvm_rtti_table_t* table, size_t lo, size_t hi) {
    if (table == NULL || table->facts == NULL || !table->facts_valid) {
        return; /* never frozen: every getter computes its own answer anyway */
    }
    if (hi > table->capacity) {
        hi = table->capacity;
    }
    /* facts_count is still <= lo here, so each getter below computes these
     * ids from their descriptors instead of reading the slots being filled. */
    for (size_t i = lo; i < hi; i++) {
        kqvm_type_id_t id = (kqvm_type_id_t)(i + KQVM_USER_TYPE_ID_START);
        table->facts[i].value_composite = (uint8_t)kqvm_rtti_is_value_composite(table, id);
        table->facts[i].is_enum = (uint8_t)kqvm_rtti_is_enum_slow(table, id);
        table->facts[i].holds_id = (uint8_t)kqvm_rtti_holds_id_slow(table, id);
        table->facts[i].holds_arrays = (uint8_t)kqvm_rtti_holds_arrays_slow(table, id);
        table->facts[i].reference_field = (uint8_t)kqvm_rtti_is_reference_field(table, id);
        table->facts[i].storage_size = kqvm_rtti_field_storage_size(table, id);
        table->facts[i].type_size = kqvm_rtti_type_size(table, id);
        kqvm_rtti_array_facts(table, id, &table->facts[i]);
        if (i < table->trace_range_count) {
            table->trace_ranges[i].count = KQVM_TRACE_NONE; /* only kqvm_rtti_freeze builds trace lists */
        }
    }
    kqvm_rtti_link_pointers(table, lo, hi, 0);
    if (hi > KQVM_RTTI_FACTS(table)) {
        KQVM_RTTI_FACTS_SET(table, hi);
    }
    /* before any code that names these types runs */
    kqvm_rtti_resolve_cases(table, lo, hi);
}

uint32_t kqvm_rtti_find_string(const kqvm_rtti_table_t* table, const char* s) {
    if (table == NULL || s == NULL) {
        return UINT32_MAX;
    }
    for (uint32_t i = 0; i < table->string_count; i++) {
        if (table->strings[i] != NULL && strcmp(table->strings[i], s) == 0) {
            return i;
        }
    }
    return UINT32_MAX;
}

int kqvm_rtti_reserve_strings(kqvm_rtti_table_t* table, uint32_t count) {
    if (count == 0) {
        table->strings = NULL;
        table->string_count = 0;
        return 1;
    }
    table->strings = (char**)pal_alloc(sizeof(char*) * count);
    if (table->strings == NULL) {
        return 0;
    }
    memset(table->strings, 0, sizeof(char*) * count);
    table->string_count = count;
    return 1;
}

int kqvm_rtti_set_string(kqvm_rtti_table_t* table, uint32_t idx, const uint8_t* utf8, uint32_t len) {
    if (idx >= table->string_count) {
        return 0;
    }
    char* copy = (char*)pal_alloc((size_t)len + 1);
    if (copy == NULL) {
        return 0;
    }
    if (len > 0) {
        memcpy(copy, utf8, len);
    }
    copy[len] = '\0';
    table->strings[idx] = copy;
    return 1;
}

const char* kqvm_rtti_string(const kqvm_rtti_table_t* table, uint32_t idx) {
    if (table == NULL) {
        return NULL;
    }
    if (idx >= table->string_count) {
        return table->string_ext != NULL ? table->string_ext(table->string_ext_ctx, idx) : NULL;
    }
    return table->strings[idx];
}

const kqvm_function_desc_t* kqvm_rtti_find_function_by_name(const kqvm_rtti_table_t* table, const char* name) {
    if (table == NULL || name == NULL) {
        return NULL;
    }
    for (size_t i = 0; i < table->function_count; i++) {
        const char* fn_name = kqvm_rtti_string(table, table->functions[i].name_idx);
        if (fn_name != NULL && strcmp(fn_name, name) == 0) {
            return &table->functions[i];
        }
    }
    return NULL;
}

/* The virtual method slots of one class hierarchy, collected into a list
 * that grows as needed (vtable construction only, not a hot path): a fixed
 * size would refuse a hierarchy with more slots than it holds. */
typedef struct {
    uint32_t* items;
    uint32_t count;
    uint32_t cap;
} kqvm_vtable_slots_t;

/* Appends class_id's own contribution to a virtual-method-slot list
 * (parents first, recursively, then this class's own newly-introduced
 * virtual methods), deduping by STRING content -- the slot order the
 * compiler assumes for every vtable call, using the
 * DECODED name for membership (not raw name_idx equality: safe either
 * way if the string pool dedupes identical text to one index, but this
 * doesn't depend on that guarantee). Returns 0 when out of host memory.
 */
static int kqvm_rtti_collect_virtual_methods(const kqvm_rtti_table_t* table, kqvm_type_id_t class_id,
                                             kqvm_vtable_slots_t* slots) {
    const kqvm_type_desc_t* desc = kqvm_rtti_get(table, class_id);
    if (desc == NULL || desc->kind != KQVM_TDK_CLASS) {
        return 1; /* a non-class parent contributes no virtual methods */
    }
    for (uint32_t i = 0; i < desc->parent_count; i++) {
        if (!kqvm_rtti_collect_virtual_methods(table, desc->parent_type_ids[i], slots)) {
            return 0;
        }
    }
    for (uint32_t i = 0; i < desc->method_count; i++) {
        if (!(desc->methods[i].modifiers & KQVM_MODIFIER_VIRTUAL) ||
            (desc->methods[i].modifiers & KQVM_MODIFIER_SIGNAL)) {
            continue; /* a signal has no code: no slot */
        }
        const char* name = kqvm_rtti_string(table, desc->methods[i].name_idx);
        int dup = 0;
        for (uint32_t j = 0; j < slots->count; j++) {
            const char* existing = kqvm_rtti_string(table, slots->items[j]);
            if (name != NULL && existing != NULL && strcmp(name, existing) == 0) {
                dup = 1;
                break;
            }
        }
        if (dup) {
            continue;
        }
        if (slots->count == slots->cap) {
            uint32_t cap = slots->cap > 0 ? slots->cap * 2 : 32;
            uint32_t* grown = (uint32_t*)pal_alloc(sizeof(uint32_t) * cap);
            if (grown == NULL) {
                return 0;
            }
            if (slots->items != NULL) {
                memcpy(grown, slots->items, sizeof(uint32_t) * slots->count);
                pal_free(slots->items);
            }
            slots->items = grown;
            slots->cap = cap;
        }
        slots->items[slots->count++] = desc->methods[i].name_idx;
    }
    return 1;
}

uint32_t* kqvm_rtti_virtual_method_slots(const kqvm_rtti_table_t* table, kqvm_type_id_t class_id,
                                         uint32_t* out_count) {
    *out_count = 0;
    const kqvm_type_desc_t* desc = kqvm_rtti_get(table, class_id);
    if (desc == NULL || desc->kind != KQVM_TDK_CLASS) {
        return NULL;
    }
    kqvm_vtable_slots_t slots = {NULL, 0, 0};
    if (!kqvm_rtti_collect_virtual_methods(table, class_id, &slots) || slots.count == 0) {
        pal_free(slots.items);
        return NULL;
    }
    *out_count = slots.count;
    return slots.items; /* the caller frees it, as it freed the copy before */
}

/* The name index of the virtual method of `class_id` or of one of its parents whose name is
 * `text`, UINT32_MAX when none is. */
static uint32_t rtti_virtual_named(const kqvm_rtti_table_t* table, kqvm_type_id_t class_id, const char* text, int depth) {
    const kqvm_type_desc_t* desc = kqvm_rtti_get(table, class_id);
    if (desc == NULL || desc->kind != KQVM_TDK_CLASS || depth > 64) {
        return UINT32_MAX;
    }
    for (uint32_t i = 0; i < desc->method_count; i++) {
        if (!(desc->methods[i].modifiers & KQVM_MODIFIER_VIRTUAL) || (desc->methods[i].modifiers & KQVM_MODIFIER_SIGNAL)) {
            continue;
        }
        const char* name = kqvm_rtti_string(table, desc->methods[i].name_idx);
        if (name != NULL && strcmp(name, text) == 0) {
            return desc->methods[i].name_idx;
        }
    }
    for (uint32_t i = 0; i < desc->parent_count; i++) {
        uint32_t idx = rtti_virtual_named(table, desc->parent_type_ids[i], text, depth + 1);
        if (idx != UINT32_MAX) {
            return idx;
        }
    }
    return UINT32_MAX;
}

uint32_t kqvm_rtti_slot_name(const kqvm_rtti_table_t* table, kqvm_type_id_t class_id, kqvm_type_id_t base,
                            uint32_t method_name_idx) {
    const kqvm_type_desc_t* bd = kqvm_rtti_get(table, base);
    const char* bn = bd != NULL ? kqvm_rtti_string(table, bd->name_idx) : NULL;
    const char* mn = kqvm_rtti_string(table, method_name_idx);
    char explicit_name[256];
    if (bn == NULL || mn == NULL ||
        snprintf(explicit_name, sizeof explicit_name, "%s.%s", bn, mn) >= (int)sizeof explicit_name) {
        return method_name_idx;
    }
    /* by its text, among the methods of the class and its parents: the name of a library loaded
     * while the program runs is in the table's extension (string_ext), which a search of the
     * table's own strings does not see */
    uint32_t idx = rtti_virtual_named(table, class_id, explicit_name, 0);
    return idx != UINT32_MAX ? idx : method_name_idx;
}

int kqvm_rtti_resolve_virtual_impl(const kqvm_rtti_table_t* table, kqvm_type_id_t class_id,
                                   uint32_t method_name_idx, kqvm_type_id_t* out_impl_class_id) {
    const kqvm_type_desc_t* desc = kqvm_rtti_get(table, class_id);
    if (desc == NULL || desc->kind != KQVM_TDK_CLASS) {
        return 0;
    }
    const char* method_name = kqvm_rtti_string(table, method_name_idx);
    for (uint32_t i = 0; i < desc->method_count; i++) {
        if (!(desc->methods[i].modifiers & KQVM_MODIFIER_VIRTUAL) ||
            (desc->methods[i].modifiers & KQVM_MODIFIER_SIGNAL)) {
            continue; /* a signal has no code: no slot */
        }
        const char* name = kqvm_rtti_string(table, desc->methods[i].name_idx);
        if (method_name != NULL && name != NULL && strcmp(method_name, name) == 0) {
            *out_impl_class_id = class_id;
            return 1;
        }
    }
    for (uint32_t i = 0; i < desc->parent_count; i++) {
        if (kqvm_rtti_resolve_virtual_impl(table, desc->parent_type_ids[i], method_name_idx, out_impl_class_id)) {
            return 1;
        }
    }
    return 0;
}

/* ---- signatures of function values (doc/format/rtti.md section 9 bis, `fsig`) ---------------- */

int kqvm_rtti_add_fsigs(kqvm_rtti_table_t* table, const kqvm_fsig_t* fsigs, uint32_t n) {
    if (n == 0) {
        return 1;
    }
    if (table->fsig_count + n > table->fsig_cap) {
        uint32_t cap = table->fsig_cap > 0 ? table->fsig_cap : 16u;
        while (cap < table->fsig_count + n) {
            cap *= 2u;
        }
        kqvm_fsig_t* grown = (kqvm_fsig_t*)pal_alloc(sizeof(kqvm_fsig_t) * cap);
        if (grown == NULL) {
            return 0;
        }
        if (table->fsig_count > 0) {
            memcpy(grown, table->fsigs, sizeof(kqvm_fsig_t) * table->fsig_count);
        }
        pal_free(table->fsigs);
        table->fsigs = grown;
        table->fsig_cap = cap;
    }
    memcpy(table->fsigs + table->fsig_count, fsigs, sizeof(kqvm_fsig_t) * n);
    table->fsig_count += n;
    return 1;
}

kqvm_type_id_t kqvm_rtti_member_signature(const kqvm_rtti_table_t* table, kqvm_type_id_t owner, uint32_t member) {
    for (uint32_t i = 0; table != NULL && i < table->fsig_count; i++) {
        if (table->fsigs[i].owner == owner && table->fsigs[i].member == member) {
            return table->fsigs[i].function_type;
        }
    }
    return 0;
}

/* ---- exclusive classes (doc/format/rtti.md section 9 bis, `XCLS`) ------------------------ */

/* Whether a value of `type_id` holds an exclusive class's object: the class itself, or one
 * reached through an array's element, a struct's, a tuple's or a variant's members, a typedef's
 * target -- a field marked `transient` excepted. `depth` bounds a chain of value types. */
/* The tuple of a map's key and value types: the compiler writes, beside each `map#N` (a typedef
 * of the map pointer), the tuple `map#N_map_def`, which the RTTI does not otherwise tie to it.
 * 0 when `d` is no map, or its companion is missing. */
static kqvm_type_id_t kqvm_rtti_map_companion(const kqvm_rtti_table_t* table, const kqvm_type_desc_t* d) {
    if (d == NULL || d->kind != KQVM_TDK_TYPEDEF) {
        return 0;
    }
    const char* name = kqvm_rtti_string(table, d->name_idx);
    char companion[160];
    if (name == NULL || name[0] == '\0' ||
        snprintf(companion, sizeof companion, "%s_map_def", name) >= (int)sizeof companion) {
        return 0;
    }
    kqvm_type_id_t id = kqvm_rtti_find_type_by_name(table, companion);
    const kqvm_type_desc_t* c = id != 0 ? kqvm_rtti_get(table, id) : NULL;
    return c != NULL && c->kind == KQVM_TDK_TUPLE ? id : 0;
}

/* The map companion of every typedef of the table, by entry index, found in one walk of the
 * table: the marking runs before the program's table is frozen, when a lookup by name walks the
 * whole table -- once per map, each time rule 4 visits it. A companion is the first live entry
 * of the name `<typedef>_map_def`, kept when it is a tuple (kqvm_rtti_map_companion). NULL when
 * out of memory: each map then finds its companion by name. */
static kqvm_type_id_t* kqvm_rtti_map_companions(const kqvm_rtti_table_t* table) {
    static const char suffix[] = "_map_def";
    const size_t suffix_len = sizeof suffix - 1;
    size_t committed = KQVM_RTTI_COMMITTED(table);
    kqvm_type_id_t* companions = (kqvm_type_id_t*)pal_alloc_zeroed(sizeof(kqvm_type_id_t) * (committed > 0 ? committed : 1));
    if (companions == NULL) {
        return NULL;
    }
    size_t count = 0;
    for (size_t i = 0; i < committed; i++) {
        if (table->entries[i].kind == KQVM_TDK_TYPEDEF) {
            count++;
        }
    }
    if (count == 0) {
        return companions;
    }
    /* the typedefs whose companion name fits (kqvm_rtti_map_companion's buffer), each settled by
     * the first entry of that name */
    size_t* typedefs = (size_t*)pal_alloc(sizeof(size_t) * count);
    uint8_t* settled = (uint8_t*)pal_alloc_zeroed(count);
    if (typedefs == NULL || settled == NULL) {
        pal_free(typedefs);
        pal_free(settled);
        pal_free(companions);
        return NULL;
    }
    size_t open = 0;
    count = 0;
    for (size_t i = 0; i < committed; i++) {
        const kqvm_type_desc_t* d = &table->entries[i];
        if (d->kind != KQVM_TDK_TYPEDEF) {
            continue;
        }
        const char* name = kqvm_rtti_string(table, d->name_idx);
        if (name == NULL || name[0] == '\0' || strlen(name) + suffix_len >= 160) {
            settled[count] = 1;    /* no companion, as the lookup by name finds none */
        } else {
            open++;
        }
        typedefs[count++] = i;
    }
    for (size_t i = 0; i < committed && open > 0; i++) {
        const kqvm_type_desc_t* c = &table->entries[i];
        if (c->kind == KQVM_TDK_NONE || c->retired) {
            continue;
        }
        const char* name = kqvm_rtti_string(table, c->name_idx);
        size_t len = name != NULL ? strlen(name) : 0;
        if (len <= suffix_len || memcmp(name + len - suffix_len, suffix, suffix_len) != 0) {
            continue;
        }
        for (size_t t = 0; t < count; t++) {
            if (settled[t]) {
                continue;
            }
            const char* map = kqvm_rtti_string(table, table->entries[typedefs[t]].name_idx);
            if (strlen(map) == len - suffix_len && memcmp(map, name, len - suffix_len) == 0) {
                settled[t] = 1;
                open--;
                if (c->kind == KQVM_TDK_TUPLE) {
                    companions[typedefs[t]] = (kqvm_type_id_t)(i + KQVM_USER_TYPE_ID_START);
                }
            }
        }
    }
    pal_free(typedefs);
    pal_free(settled);
    return companions;
}

/* `companions`: kqvm_rtti_map_companions' table, or NULL to find each one by name. */
static int kqvm_rtti_holds_exclusive(const kqvm_rtti_table_t* table, const kqvm_type_id_t* companions,
                                    kqvm_type_id_t type_id, int depth) {
    const kqvm_type_desc_t* d = kqvm_rtti_get(table, type_id);
    if (d == NULL || depth == 0) {
        return 0;
    }
    switch (d->kind) {
        case KQVM_TDK_CLASS:
            return d->exclusive;
        case KQVM_TDK_ARRAY:
            return kqvm_rtti_holds_exclusive(table, companions, d->element_type_id, depth - 1);
        case KQVM_TDK_TYPEDEF: {
            /* a map: its keys and values */
            size_t idx = (size_t)type_id - KQVM_USER_TYPE_ID_START;
            kqvm_type_id_t kv = companions != NULL && type_id >= KQVM_USER_TYPE_ID_START && idx < KQVM_RTTI_COMMITTED(table)
                                   ? companions[idx]
                                   : kqvm_rtti_map_companion(table, d);
            if (kv != 0) {
                return kqvm_rtti_holds_exclusive(table, companions, kv, depth - 1);
            }
            return d->parent_count > 0 && kqvm_rtti_holds_exclusive(table, companions, d->parent_type_ids[0], depth - 1);
        }
        case KQVM_TDK_STRUCT:
        case KQVM_TDK_TUPLE:
            for (uint32_t k = 0; k < d->field_count; k++) {
                if (!(d->fields[k].modifiers & KQVM_MODIFIER_TRANSIENT) &&
                    kqvm_rtti_holds_exclusive(table, companions, d->fields[k].type_id, depth - 1)) {
                    return 1;
                }
            }
            return 0;
        case KQVM_TDK_VARIANT:
            for (uint32_t k = 0; k < d->variant_arm_count; k++) {
                if (kqvm_rtti_holds_exclusive(table, companions, d->variant_arms[k].type_id, depth - 1)) {
                    return 1;
                }
            }
            return 0;
        default:
            return 0;
    }
}

/* Whether rule 4 makes the class `d` exclusive from what is marked now: a parent that is, or a
 * field that is not `transient` holding one. */
static int kqvm_rtti_class_made_exclusive(const kqvm_rtti_table_t* table, const kqvm_type_id_t* companions,
                                         const kqvm_type_desc_t* d) {
    for (uint32_t k = 0; k < d->parent_count; k++) {
        const kqvm_type_desc_t* p = kqvm_rtti_get(table, d->parent_type_ids[k]);
        if (p != NULL && p->kind == KQVM_TDK_CLASS && p->exclusive) {
            return 1;
        }
    }
    for (uint32_t k = 0; k < d->field_count; k++) {
        if (!(d->fields[k].modifiers & KQVM_MODIFIER_TRANSIENT) &&
            kqvm_rtti_holds_exclusive(table, companions, d->fields[k].type_id, 8)) {
            return 1;
        }
    }
    return 0;
}

void kqvm_rtti_mark_exclusive(kqvm_rtti_table_t* table, const kqvm_type_id_t* ids, uint32_t n, size_t lo, size_t hi) {
    if (table == NULL) {
        return;
    }
    for (uint32_t i = 0; i < n; i++) {
        size_t idx = (size_t)ids[i] - KQVM_USER_TYPE_ID_START;
        if (ids[i] >= KQVM_USER_TYPE_ID_START && idx < KQVM_RTTI_COMMITTED(table) &&
            table->entries[idx].kind == KQVM_TDK_CLASS && !table->entries[idx].is_actor) {
            table->entries[idx].exclusive = 1;
        }
    }
    size_t committed = KQVM_RTTI_COMMITTED(table);
    if (hi > committed) {
        hi = committed;    /* a reserved table: only the entries written have memory */
    }
    /* rule 4 spreads exclusivity from a class that has it: with none in the table, none is made */
    size_t marked = 0;
    for (size_t i = 0; i < committed && marked == 0; i++) {
        marked = table->entries[i].kind == KQVM_TDK_CLASS && table->entries[i].exclusive;
    }
    if (marked == 0) {
        return;
    }
    kqvm_type_id_t* companions = kqvm_rtti_map_companions(table);
    /* to a fixed point: a class may hold one declared after it, or one its own parent holds */
    for (int changed = 1, pass = 0; changed && pass < 64; pass++) {
        changed = 0;
        for (size_t i = lo; i < hi; i++) {
            kqvm_type_desc_t* d = &table->entries[i];
            if (d->kind == KQVM_TDK_CLASS && !d->is_actor && !d->exclusive &&
                kqvm_rtti_class_made_exclusive(table, companions, d)) {
                d->exclusive = 1;
                changed = 1;
            }
        }
    }
    pal_free(companions);
}

int kqvm_rtti_is_exclusive(const kqvm_rtti_table_t* table, kqvm_type_id_t type_id) {
    const kqvm_type_desc_t* d = kqvm_rtti_get(table, type_id);
    return d != NULL && d->kind == KQVM_TDK_CLASS && d->exclusive;
}

int kqvm_rtti_class_has_transient(const kqvm_rtti_table_t* table, kqvm_type_id_t type_id) {
    const kqvm_type_desc_t* d = kqvm_rtti_get(table, type_id);
    if (d == NULL || d->kind != KQVM_TDK_CLASS) {
        return 0;
    }
    for (uint32_t k = 0; k < d->field_count; k++) {
        if (d->fields[k].modifiers & KQVM_MODIFIER_TRANSIENT) {
            return 1;
        }
    }
    for (uint32_t k = 0; k < d->parent_count; k++) {
        if (d->parent_type_ids[k] != type_id && kqvm_rtti_class_has_transient(table, d->parent_type_ids[k])) {
            return 1;
        }
    }
    return 0;
}

/* The exclusive class a field of `d` (its parents' included), not `transient`, holds -- directly, as
 * an array's element, through a typedef: its type id, the field's owner and index set; 0 when
 * none (the class is exclusive as declared). */
static kqvm_type_id_t kqvm_rtti_exclusive_field(const kqvm_rtti_table_t* table, const kqvm_type_desc_t* d,
                                              const kqvm_type_desc_t** owner, uint32_t* field, int depth) {
    if (d == NULL || depth > 8) {
        return 0;
    }
    for (uint32_t k = 0; k < d->field_count; k++) {
        if (d->fields[k].modifiers & KQVM_MODIFIER_TRANSIENT) {
            continue;
        }
        kqvm_type_id_t t = d->fields[k].type_id;
        for (int hops = 0; hops < 8; hops++) {
            const kqvm_type_desc_t* td = kqvm_rtti_get(table, t);
            if (td == NULL) {
                break;
            }
            if (td->kind == KQVM_TDK_ARRAY) {
                t = td->element_type_id;
                continue;
            }
            if (td->kind == KQVM_TDK_TYPEDEF) {
                const kqvm_type_desc_t* kv = kqvm_rtti_get(table, kqvm_rtti_map_companion(table, td));
                if (kv != NULL) {
                    /* a map: the exclusive class its keys or its values are */
                    kqvm_type_id_t held = 0;
                    for (uint32_t m = 0; m < kv->field_count && held == 0; m++) {
                        kqvm_type_id_t e = kv->fields[m].type_id;
                        const kqvm_type_desc_t* ed = kqvm_rtti_get(table, e);
                        while (ed != NULL && (ed->kind == KQVM_TDK_ARRAY ||
                                              (ed->kind == KQVM_TDK_TYPEDEF && ed->parent_count > 0))) {
                            e = ed->kind == KQVM_TDK_ARRAY ? ed->element_type_id : ed->parent_type_ids[0];
                            ed = kqvm_rtti_get(table, e);
                        }
                        if (ed != NULL && ed->kind == KQVM_TDK_CLASS && ed->exclusive) {
                            held = e;
                        }
                    }
                    if (held != 0) {
                        *owner = d;
                        *field = k;
                        return held;
                    }
                    break;
                }
                if (td->parent_count > 0) {
                    t = td->parent_type_ids[0];
                    continue;
                }
            }
            if (td->kind == KQVM_TDK_CLASS && td->exclusive) {
                *owner = d;
                *field = k;
                return t;
            }
            break;
        }
    }
    for (uint32_t k = 0; k < d->parent_count; k++) {
        kqvm_type_id_t t = kqvm_rtti_exclusive_field(table, kqvm_rtti_get(table, d->parent_type_ids[k]), owner, field, depth + 1);
        if (t != 0) {
            return t;
        }
    }
    return 0;
}

void kqvm_rtti_exclusive_reason(const kqvm_rtti_table_t* table, kqvm_type_id_t type_id, char* out, size_t cap) {
    if (out == NULL || cap == 0) {
        return;
    }
    out[0] = '\0';
    const kqvm_type_desc_t* owner = NULL;
    uint32_t field = 0;
    kqvm_type_id_t held = kqvm_rtti_exclusive_field(table, kqvm_rtti_get(table, type_id), &owner, &field, 0);
    if (held == 0 || held == type_id) {
        return;
    }
    const kqvm_type_desc_t* hd = kqvm_rtti_get(table, held);
    const char* field_name = kqvm_rtti_string(table, owner->fields[field].name_idx);
    char inner[96], owner_name[96];
    kqvm_rtti_display_type(table, hd, inner, sizeof inner);
    kqvm_rtti_display_type(table, owner, owner_name, sizeof owner_name);
    snprintf(out, cap, " (it holds `%s` in `%s.%s`)", inner, owner_name, field_name != NULL ? field_name : "?");
}

/* ---- the layouts a binary carries ------------------------------------------ */

/* A type as the layouts name it: a primitive by its name, a named type by its own, an
 * array, a pointer or a future by what it holds. */
static void layout_type_name(const kqvm_rtti_table_t* table, kqvm_type_id_t id, char* out, size_t cap, int depth) {
    if (id < KQVM_USER_TYPE_ID_START) {
        snprintf(out, cap, "%s", kqvm_type_name(id));
        return;
    }
    const kqvm_type_desc_t* d = kqvm_rtti_get(table, id);
    const char* name = d != NULL ? kqvm_rtti_string(table, d->name_idx) : NULL;
    if (d == NULL || depth > 8) {
        snprintf(out, cap, "?");
    } else if (name != NULL && name[0] != '\0' && strchr(name, '#') == NULL) {
        snprintf(out, cap, "%s", name);
    } else if (d->kind == KQVM_TDK_TYPEDEF && kqvm_rtti_map_companion(table, d) != 0) {
        /* a map, `map#N` by the compiler's count: by its key and value types */
        const kqvm_type_desc_t* kv = kqvm_rtti_get(table, kqvm_rtti_map_companion(table, d));
        char k[128], v[128];
        layout_type_name(table, kv->fields[0].type_id, k, sizeof k, depth + 1);
        layout_type_name(table, kv->fields[1].type_id, v, sizeof v, depth + 1);
        snprintf(out, cap, "map<%s, %s>", k, v);
    } else if (d->kind == KQVM_TDK_TUPLE || d->kind == KQVM_TDK_VARIANT) {
        /* `tuple#N`, `variant#N`, numbered per program: by their members */
        size_t used = (size_t)snprintf(out, cap, "%s<", d->kind == KQVM_TDK_TUPLE ? "tuple" : "variant");
        uint32_t n = d->kind == KQVM_TDK_TUPLE ? d->field_count : d->variant_arm_count;
        for (uint32_t i = 0; i < n && used < cap; i++) {
            char member[128];
            layout_type_name(table, d->kind == KQVM_TDK_TUPLE ? d->fields[i].type_id : d->variant_arms[i].type_id,
                             member, sizeof member, depth + 1);
            used += (size_t)snprintf(out + used, cap - used, "%s%s", i > 0 ? ", " : "", member);
        }
        if (used < cap) snprintf(out + used, cap - used, ">");
    } else if (d->kind == KQVM_TDK_TYPEDEF && d->parent_count > 0) {
        layout_type_name(table, d->parent_type_ids[0], out, cap, depth + 1);
    } else if (d->kind == KQVM_TDK_ARRAY || d->kind == KQVM_TDK_POINTER || d->kind == KQVM_TDK_FUTURE) {
        char inner[256];
        layout_type_name(table, d->element_type_id, inner, sizeof inner, depth + 1);
        const char* what = d->kind == KQVM_TDK_ARRAY ? "array" : d->kind == KQVM_TDK_POINTER ? "pointer" : "future";
        if (d->kind == KQVM_TDK_ARRAY && d->fixed_size > 0) {
            snprintf(out, cap, "%s<%s, %u>", what, inner, (unsigned)d->fixed_size);
        } else {
            snprintf(out, cap, "%s<%s>", what, inner);
        }
    } else {
        snprintf(out, cap, "<kind %d>", (int)d->kind);
    }
}

typedef struct {
    const char* name;
    kqvm_type_id_t id;
} layout_entry_t;

static int layout_entry_cmp(const void* a, const void* b) {
    const layout_entry_t* x = (const layout_entry_t*)a;
    const layout_entry_t* y = (const layout_entry_t*)b;
    int c = strcmp(x->name, y->name);
    return c != 0 ? c : (x->id < y->id ? -1 : x->id > y->id);
}

void kqvm_rtti_print_layouts(const kqvm_rtti_table_t* table, FILE* out) {
    size_t n = table->used;
    layout_entry_t* list = n > 0 ? (layout_entry_t*)pal_alloc(n * sizeof *list) : NULL;
    size_t count = 0;
    for (size_t i = 0; i < n && list != NULL; i++) {
        kqvm_type_id_t id = (kqvm_type_id_t)(KQVM_USER_TYPE_ID_START + i);
        const kqvm_type_desc_t* d = kqvm_rtti_get(table, id);
        if (d == NULL || d->retired || (d->kind != KQVM_TDK_CLASS && d->kind != KQVM_TDK_STRUCT && d->kind != KQVM_TDK_ENUM)) {
            continue;
        }
        const char* name = kqvm_rtti_string(table, d->name_idx);
        if (name == NULL || name[0] == '\0') {
            continue;
        }
        list[count].name = name;
        list[count].id = id;
        count++;
    }
    qsort(list, count, sizeof *list, layout_entry_cmp);
    for (size_t k = 0; k < count; k++) {
        if (k > 0 && strcmp(list[k].name, list[k - 1].name) == 0) {
            continue;   /* one type under one name: the first copy */
        }
        const kqvm_type_desc_t* d = kqvm_rtti_get(table, list[k].id);
        char tn[256];
        if (d->kind == KQVM_TDK_ENUM) {
            fprintf(out, "enum %s\n", list[k].name);
            for (uint32_t m = 0; m < d->enum_member_count; m++) {
                fprintf(out, "  value %s = %d\n", kqvm_rtti_string(table, d->enum_members[m].name_idx),
                        (int)d->enum_members[m].value);
            }
            continue;
        }
        const char* what = d->kind == KQVM_TDK_STRUCT ? "struct"
                         : d->is_interface ? (d->is_actor ? "actor interface" : "interface")
                         : d->is_actor ? "actor class" : "class";
        fprintf(out, "%s %s", what, list[k].name);
        for (uint32_t p = 0; p < d->parent_count; p++) {
            layout_type_name(table, d->parent_type_ids[p], tn, sizeof tn, 0);
            fprintf(out, "%s%s", p == 0 ? " extends " : ", ", tn);
        }
        fputc('\n', out);
        for (uint32_t f = 0; f < d->field_count; f++) {
            int64_t off = -1;
            layout_type_name(table, d->fields[f].type_id, tn, sizeof tn, 0);
            const char* fname = kqvm_rtti_string(table, d->fields[f].name_idx);
            if (!kqvm_rtti_own_field_offset(table, d, f, &off)) off = -1;
            fprintf(out, "  field %s : %s @%lld%s\n", fname != NULL ? fname : "?", tn, (long long)off,
                    (d->fields[f].modifiers & KQVM_MODIFIER_TRANSIENT) ? " transient" : "");
        }
        if (d->kind == KQVM_TDK_CLASS) {
            uint32_t slots = 0;
            uint32_t* names = kqvm_rtti_virtual_method_slots(table, list[k].id, &slots);
            for (uint32_t v = 0; v < slots; v++) {
                fprintf(out, "  virtual %u %s\n", (unsigned)v, kqvm_rtti_string(table, names[v]));
            }
            pal_free(names);
        }
    }
    pal_free(list);
}

void kqvm_rtti_census_hold(const kqvm_rtti_table_t* rtti, kqvm_type_id_t type_id, int delta) {
    if (!kqvm_rtti_census_follows(rtti, type_id)) {
        return;
    }
    uint32_t* held = &rtti->entries[(size_t)type_id - KQVM_USER_TYPE_ID_START].held;
#if defined(_MSC_VER)
    if (delta > 0) {
        (void)_InterlockedIncrement((volatile long*)held);
    } else {
        (void)_InterlockedDecrement((volatile long*)held);
    }
#else
    if (delta > 0) {
        (void)__atomic_add_fetch(held, 1u, __ATOMIC_SEQ_CST);
    } else {
        (void)__atomic_sub_fetch(held, 1u, __ATOMIC_SEQ_CST);
    }
#endif
}
