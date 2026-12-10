/* kqvm_rtti_freeze's precomputed per-type facts (kqvm_type_facts_t) must be
 * indistinguishable from computing the same answers on the spot, and must
 * stop being used the moment the table changes underneath them. A stale
 * entry here would hand the GC a wrong field size or a wrong "is this a
 * reference" answer, which is memory corruption, not a wrong number -- so
 * the invariant gets its own test rather than relying on every future
 * kqvm_rtti_set_* remembering to invalidate.
 */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "kqvm/rtti.h"
#include "kqvm/loader_internal.h"
#include "kqvm/types.h"

#define T_STRUCT (KQVM_USER_TYPE_ID_START + 0)
#define T_TUPLE  (KQVM_USER_TYPE_ID_START + 1)
#define T_ARRAY  (KQVM_USER_TYPE_ID_START + 2)
#define T_CLASS  (KQVM_USER_TYPE_ID_START + 3)
#define T_ENUM   (KQVM_USER_TYPE_ID_START + 4)
#define T_TYPEDEF (KQVM_USER_TYPE_ID_START + 5)
#define T_VARIANT (KQVM_USER_TYPE_ID_START + 6)
#define T_FUTURE  (KQVM_USER_TYPE_ID_START + 7)
#define T_CAPACITY 16

/* One type of every kind the table can hold, so the comparison below
 * covers every branch of all four getters. */
static void build(kqvm_rtti_table_t* rtti) {
    assert(kqvm_rtti_init(rtti, T_CAPACITY));
    assert(kqvm_rtti_reserve_strings(rtti, 8));
    for (uint32_t i = 0; i < 8; i++) {
        char name[8];
        snprintf(name, sizeof(name), "t%u", i);
        assert(kqvm_rtti_set_string(rtti, i, (const uint8_t*)name, (uint32_t)strlen(name)));
    }
    kqvm_type_id_t struct_fields[3] = {KQVM_TYPE_INT32, KQVM_TYPE_STRING, T_ENUM};
    assert(kqvm_rtti_set_struct(rtti, T_STRUCT, 0, struct_fields, 3));
    kqvm_type_id_t tuple_fields[2] = {KQVM_TYPE_INT64, T_STRUCT};
    assert(kqvm_rtti_set_tuple(rtti, T_TUPLE, 1, tuple_fields, 2));
    kqvm_rtti_set_array(rtti, T_ARRAY, KQVM_TYPE_INT32, 0);
    kqvm_rtti_set_type_name(rtti, T_ARRAY, 2);
    kqvm_type_id_t class_fields[2] = {KQVM_TYPE_STRING, T_ARRAY};
    assert(kqvm_rtti_set_class(rtti, T_CLASS, 3, NULL, 0, class_fields, 2, NULL, 0));
    assert(kqvm_rtti_set_enum(rtti, T_ENUM, 4));
    assert(kqvm_rtti_set_typedef(rtti, T_TYPEDEF, 5, T_CLASS));
    kqvm_variant_arm_t arms[2] = {{1, KQVM_TYPE_INT32, 0, 0, 0}, {2, KQVM_TYPE_STRING, 0, 0, 0}};
    assert(kqvm_rtti_set_variant(rtti, T_VARIANT, 6, arms, 2));
    kqvm_rtti_set_future(rtti, T_FUTURE, KQVM_TYPE_INT32);
    kqvm_rtti_set_type_name(rtti, T_FUTURE, 7);
}

/* Every id in range, plus a few primitives and one unregistered id. */
static void snapshot(const kqvm_rtti_table_t* rtti, int* vc, int* rf, uint32_t* ss, uint32_t* ts) {
    for (int i = 0; i < T_CAPACITY; i++) {
        kqvm_type_id_t id = (kqvm_type_id_t)(KQVM_USER_TYPE_ID_START + i);
        vc[i] = kqvm_rtti_is_value_composite(rtti, id);
        rf[i] = kqvm_rtti_is_reference_field(rtti, id);
        ss[i] = kqvm_rtti_field_storage_size(rtti, id);
        ts[i] = kqvm_rtti_type_size(rtti, id);
    }
}

static void test_frozen_answers_match_computed_ones(void) {
    kqvm_rtti_table_t rtti;
    build(&rtti);

    int vc0[T_CAPACITY], rf0[T_CAPACITY];
    uint32_t ss0[T_CAPACITY], ts0[T_CAPACITY];
    assert(rtti.facts_valid == 0); /* never frozen yet: the computing path */
    snapshot(&rtti, vc0, rf0, ss0, ts0);

    kqvm_rtti_freeze(&rtti);
    assert(rtti.facts_valid == 1);

    int vc1[T_CAPACITY], rf1[T_CAPACITY];
    uint32_t ss1[T_CAPACITY], ts1[T_CAPACITY];
    snapshot(&rtti, vc1, rf1, ss1, ts1);

    for (int i = 0; i < T_CAPACITY; i++) {
        assert(vc0[i] == vc1[i]);
        assert(rf0[i] == rf1[i]);
        assert(ss0[i] == ss1[i]);
        assert(ts0[i] == ts1[i]);
    }

    /* Spot-check that the shared answers are the RIGHT ones, not merely
     * consistent: a struct/tuple/variant is a value composite and is NOT a
     * reference field; a class/array/typedef/future is the reverse; an
     * enum is neither (4 bytes, never a pointer). */
    assert(kqvm_rtti_is_value_composite(&rtti, T_STRUCT) == 1);
    assert(kqvm_rtti_is_value_composite(&rtti, T_TUPLE) == 1);
    assert(kqvm_rtti_is_value_composite(&rtti, T_VARIANT) == 1);
    assert(kqvm_rtti_is_value_composite(&rtti, T_CLASS) == 0);
    assert(kqvm_rtti_is_reference_field(&rtti, T_CLASS) == 1);
    assert(kqvm_rtti_is_reference_field(&rtti, T_ARRAY) == 1);
    assert(kqvm_rtti_is_reference_field(&rtti, T_FUTURE) == 1);
    assert(kqvm_rtti_is_reference_field(&rtti, T_TYPEDEF) == 1); /* the map<K,V> case */
    assert(kqvm_rtti_is_reference_field(&rtti, T_STRUCT) == 0);
    assert(kqvm_rtti_is_reference_field(&rtti, T_ENUM) == 0);
    assert(kqvm_rtti_field_storage_size(&rtti, T_ENUM) == 4);
    assert(kqvm_rtti_field_storage_size(&rtti, T_CLASS) == 8);
    assert(kqvm_rtti_field_storage_size(&rtti, T_TYPEDEF) == 8);
    assert(kqvm_rtti_field_storage_size(&rtti, T_STRUCT) == kqvm_rtti_type_size(&rtti, T_STRUCT));

    kqvm_rtti_destroy(&rtti);
    printf("  test_frozen_answers_match_computed_ones OK\n");
}

static void test_a_later_registration_invalidates_the_facts(void) {
    kqvm_rtti_table_t rtti;
    build(&rtti);
    kqvm_rtti_freeze(&rtti);
    assert(rtti.facts_valid == 1);

    /* Re-register T_STRUCT with a DIFFERENT field list. If the frozen
     * answers survived this, every consumer would keep sizing the old
     * layout -- the failure mode this test exists for. */
    uint32_t before = kqvm_rtti_type_size(&rtti, T_STRUCT);
    kqvm_type_id_t wider[4] = {KQVM_TYPE_INT64, KQVM_TYPE_INT64, KQVM_TYPE_INT64, KQVM_TYPE_INT64};
    assert(kqvm_rtti_set_struct(&rtti, T_STRUCT, 0, wider, 4));
    assert(rtti.facts_valid == 0);

    uint32_t after = kqvm_rtti_type_size(&rtti, T_STRUCT);
    assert(after == 32);
    assert(after != before);

    /* Freezing again picks up the new layout. */
    kqvm_rtti_freeze(&rtti);
    assert(rtti.facts_valid == 1);
    assert(kqvm_rtti_type_size(&rtti, T_STRUCT) == 32);

    kqvm_rtti_destroy(&rtti);
    printf("  test_a_later_registration_invalidates_the_facts OK\n");
}

/* Freezing is optional: a table that is never frozen must behave exactly
 * as it always did, and freezing twice must be harmless. */
static void test_freeze_is_optional_and_idempotent(void) {
    kqvm_rtti_table_t rtti;
    build(&rtti);
    uint32_t s = kqvm_rtti_type_size(&rtti, T_TUPLE);
    kqvm_rtti_freeze(&rtti);
    kqvm_rtti_freeze(&rtti);
    assert(kqvm_rtti_type_size(&rtti, T_TUPLE) == s);
    kqvm_rtti_destroy(&rtti);

    kqvm_rtti_table_t empty;
    assert(kqvm_rtti_init(&empty, 0));
    kqvm_rtti_freeze(&empty); /* capacity 0: must not allocate or crash */
    assert(kqvm_rtti_is_value_composite(&empty, T_STRUCT) == 0);
    kqvm_rtti_destroy(&empty);
    printf("  test_freeze_is_optional_and_idempotent OK\n");
}

/* A typedef to a by-value type (a struct, an enum, a tuple) is laid out
 * exactly like its target -- `typedef P struct Point` as a field is a Point,
 * inline -- while a typedef to a reference (a class; a pointer to a record)
 * stays an 8-byte handle. A tuple named like the compiler's records
 * (`__kq_...`) is an ordinary tuple: the record is held through
 * its `pointer<tuple>`. Both before and after the facts are frozen. */
static void test_typedef_to_a_by_value_type_is_laid_out_like_it(void) {
    enum { S = KQVM_USER_TYPE_ID_START, E, TD_S, TD_E, K, TD_K, REC, TD_REC, P_REC, TD_P_REC, CAP };
    kqvm_rtti_table_t rtti;
    assert(kqvm_rtti_init(&rtti, CAP - KQVM_USER_TYPE_ID_START));
    assert(kqvm_rtti_reserve_strings(&rtti, 2));
    assert(kqvm_rtti_set_string(&rtti, 0, (const uint8_t*)"t", 1));
    assert(kqvm_rtti_set_string(&rtti, 1, (const uint8_t*)"__kq_record", 11));
    kqvm_type_id_t point[2] = {KQVM_TYPE_INT32, KQVM_TYPE_INT32};
    assert(kqvm_rtti_set_struct(&rtti, S, 0, point, 2));
    assert(kqvm_rtti_set_enum(&rtti, E, 0));
    assert(kqvm_rtti_set_typedef(&rtti, TD_S, 0, S));
    assert(kqvm_rtti_set_typedef(&rtti, TD_E, 0, E));
    assert(kqvm_rtti_set_class(&rtti, K, 0, NULL, 0, NULL, 0, NULL, 0));
    assert(kqvm_rtti_set_typedef(&rtti, TD_K, 0, K));
    kqvm_type_id_t rec[2] = {KQVM_TYPE_INT64, KQVM_TYPE_INT64};
    assert(kqvm_rtti_set_tuple(&rtti, REC, 1, rec, 2)); /* a record, by value */
    assert(kqvm_rtti_set_typedef(&rtti, TD_REC, 0, REC));
    kqvm_rtti_set_pointer(&rtti, P_REC, REC);
    assert(kqvm_rtti_set_typedef(&rtti, TD_P_REC, 0, P_REC));

    for (int frozen = 0; frozen < 2; frozen++) {
        if (frozen) {
            kqvm_rtti_freeze(&rtti);
        }
        assert(kqvm_rtti_is_value_composite(&rtti, TD_S) && !kqvm_rtti_is_reference_field(&rtti, TD_S));
        assert(kqvm_rtti_field_storage_size(&rtti, TD_S) == 8 && kqvm_rtti_type_size(&rtti, TD_S) == 8);
        assert(!kqvm_rtti_is_value_composite(&rtti, TD_E) && !kqvm_rtti_is_reference_field(&rtti, TD_E));
        assert(kqvm_rtti_field_storage_size(&rtti, TD_E) == 4 && kqvm_rtti_is_enum(&rtti, TD_E));
        assert(!kqvm_rtti_is_value_composite(&rtti, TD_K) && kqvm_rtti_is_reference_field(&rtti, TD_K));
        assert(kqvm_rtti_field_storage_size(&rtti, TD_K) == 8);
        assert(kqvm_rtti_is_value_composite(&rtti, TD_REC) && !kqvm_rtti_is_reference_field(&rtti, TD_REC));
        assert(kqvm_rtti_field_storage_size(&rtti, TD_REC) == 16);
        assert(!kqvm_rtti_is_value_composite(&rtti, TD_P_REC) && kqvm_rtti_is_reference_field(&rtti, TD_P_REC));
        assert(kqvm_rtti_field_storage_size(&rtti, TD_P_REC) == 8);
    }
    kqvm_rtti_destroy(&rtti);
}

/* A class's parents are laid out one after the other after its vtable: a
 * field of the SECOND parent is past the first parent's fields. */
static void test_field_offset_of_a_second_parent(void) {
    enum { A = KQVM_USER_TYPE_ID_START, B, D, CAP };
    kqvm_rtti_table_t rtti;
    assert(kqvm_rtti_init(&rtti, CAP - KQVM_USER_TYPE_ID_START));
    assert(kqvm_rtti_reserve_strings(&rtti, 4));
    const char* names[4] = {"a1", "a2", "b1", "d1"};
    for (uint32_t i = 0; i < 4; i++) {
        assert(kqvm_rtti_set_string(&rtti, i, (const uint8_t*)names[i], 2));
    }
    kqvm_type_id_t a_fields[2] = {KQVM_TYPE_INT64, KQVM_TYPE_INT64};
    assert(kqvm_rtti_set_class(&rtti, A, 0, NULL, 0, a_fields, 2, NULL, 0));
    assert(kqvm_rtti_set_field_meta(&rtti, A, 0, 0, 0));
    assert(kqvm_rtti_set_field_meta(&rtti, A, 1, 1, 0));
    kqvm_type_id_t b_fields[1] = {KQVM_TYPE_INT64};
    assert(kqvm_rtti_set_class(&rtti, B, 0, NULL, 0, b_fields, 1, NULL, 0));
    assert(kqvm_rtti_set_field_meta(&rtti, B, 0, 2, 0));
    kqvm_type_id_t parents[2] = {A, B};
    kqvm_type_id_t d_fields[1] = {KQVM_TYPE_INT64};
    assert(kqvm_rtti_set_class(&rtti, D, 0, parents, 2, d_fields, 1, NULL, 0));
    assert(kqvm_rtti_set_field_meta(&rtti, D, 0, 3, 0));

    /* Model B (kqvm_rtti_place_parent): A's fields at 8 and 16; B, a later
     * parent, gets a hidden word at 24 and its field at 32; D's own at 40. */
    int64_t off = -1;
    assert(kqvm_rtti_field_offset_by_name(&rtti, D, "a1", &off) && off == 8);
    assert(kqvm_rtti_field_offset_by_name(&rtti, D, "a2", &off) && off == 16);
    assert(kqvm_rtti_field_offset_by_name(&rtti, D, "b1", &off) && off == 32);
    assert(kqvm_rtti_field_offset_by_name(&rtti, D, "d1", &off) && off == 40);
    assert(kqvm_rtti_class_size(&rtti, D) == 48);
    uint32_t sub = 0;
    assert(kqvm_rtti_subobject_offset(&rtti, D, A, &sub) && sub == 8);
    assert(kqvm_rtti_subobject_offset(&rtti, D, B, &sub) && sub == 32);  /* its first field; the view is at 24 */
    kqvm_type_id_t ft = 0;
    assert(kqvm_rtti_class_field_at_offset(&rtti, D, 24, &ft) && ft == KQVM_TYPE_UINT64); /* the hidden word: a number */
    assert(kqvm_rtti_class_field_at_offset(&rtti, D, 32, &ft) && ft == KQVM_TYPE_INT64);
    for (int frozen = 0; frozen < 2; frozen++) {
        if (frozen) {
            kqvm_rtti_freeze(&rtti);
        }
        uint32_t words[4];
        assert(kqvm_rtti_hidden_words(&rtti, D, words, 4) == 1 && words[0] == 24);
        assert(kqvm_rtti_hidden_words(&rtti, A, words, 4) == 0);
        assert(KQVM_HIDDEN_WORD(24) == 49 && KQVM_IS_HIDDEN_WORD(49) && KQVM_HIDDEN_WORD_OFFSET(49) == 24);
    }
    kqvm_rtti_destroy(&rtti);
}

/* `alloc R, T` tags R `pointer<T>` -- the id the table answers
 * for T, frozen or not, for a user type and a primitive; 0 when the
 * program registers no pointer to T (the VM then keeps the tag T). */
static void test_pointer_to(void) {
    kqvm_rtti_table_t rtti;
    build(&rtti);
    kqvm_type_id_t p_struct = KQVM_USER_TYPE_ID_START + 8;
    kqvm_type_id_t p_int = KQVM_USER_TYPE_ID_START + 9;
    kqvm_type_id_t p_struct_again = KQVM_USER_TYPE_ID_START + 10;
    kqvm_rtti_set_pointer(&rtti, p_struct, T_STRUCT);
    kqvm_rtti_set_pointer(&rtti, p_int, KQVM_TYPE_INT32);
    kqvm_rtti_set_pointer(&rtti, p_struct_again, T_STRUCT); /* a second one: the first wins */

    for (int frozen = 0; frozen < 2; frozen++) {
        if (frozen) {
            kqvm_rtti_freeze(&rtti);
            assert(rtti.facts_valid == 1);
        }
        assert(kqvm_rtti_pointer_to(&rtti, T_STRUCT) == p_struct);
        assert(kqvm_rtti_pointer_to(&rtti, KQVM_TYPE_INT32) == p_int);
        assert(kqvm_rtti_pointer_to(&rtti, T_TUPLE) == 0);       /* none registered */
        assert(kqvm_rtti_pointer_to(&rtti, KQVM_TYPE_INT64) == 0);
        assert(kqvm_rtti_pointer_to(&rtti, T_CLASS) == 0);
    }
    kqvm_rtti_destroy(&rtti);
    printf("  test_pointer_to OK\n");
}

/* A type id past the table's capacity grows the table instead of being
 * refused (a class: the loader rejected the whole program) or dropped (an
 * array: silently): the ids of a program linked against kqtc pass 5,000. The
 * entries already set survive the growth, and facts frozen before it are
 * recomputed for the larger table. */
static void test_a_type_past_the_capacity_grows_the_table(void) {
    kqvm_rtti_table_t rtti;
    assert(kqvm_rtti_init(&rtti, 4));
    kqvm_type_id_t fields[2] = {KQVM_TYPE_INT32, KQVM_TYPE_INT64};
    assert(kqvm_rtti_set_struct(&rtti, KQVM_USER_TYPE_ID_START + 1, 0, fields, 2));
    kqvm_rtti_freeze(&rtti);
    assert(kqvm_rtti_type_size(&rtti, KQVM_USER_TYPE_ID_START + 1) == 12);

    kqvm_type_id_t class_id = (kqvm_type_id_t)(KQVM_USER_TYPE_ID_START + 5000);
    kqvm_type_id_t class_fields[1] = {KQVM_TYPE_STRING};
    assert(kqvm_rtti_set_class(&rtti, class_id, 0, NULL, 0, class_fields, 1, NULL, 0));
    kqvm_type_id_t array_id = (kqvm_type_id_t)(KQVM_USER_TYPE_ID_START + 9000);
    kqvm_rtti_set_array(&rtti, array_id, KQVM_TYPE_INT32, 0);
    assert(rtti.capacity > 9000);

    const kqvm_type_desc_t* c = kqvm_rtti_get(&rtti, class_id);
    assert(c != NULL && c->kind == KQVM_TDK_CLASS && c->field_count == 1);
    const kqvm_type_desc_t* a = kqvm_rtti_get(&rtti, array_id);
    assert(a != NULL && a->kind == KQVM_TDK_ARRAY && a->element_type_id == KQVM_TYPE_INT32);
    const kqvm_type_desc_t* s = kqvm_rtti_get(&rtti, KQVM_USER_TYPE_ID_START + 1);
    assert(s != NULL && s->kind == KQVM_TDK_STRUCT && s->field_count == 2);

    kqvm_rtti_freeze(&rtti);
    assert(kqvm_rtti_type_size(&rtti, KQVM_USER_TYPE_ID_START + 1) == 12);
    assert(kqvm_rtti_is_reference_field(&rtti, class_id));
    kqvm_rtti_destroy(&rtti);
    printf("  test_a_type_past_the_capacity_grows_the_table OK\n");
}

/* The program's table holds 2^20 entries; only the pages its types write are committed (a system
 * that does not over-commit charges the rest otherwise). Past them every entry reads as zero, a
 * walk stops there, and a writer that fills entries in place commits them first. */
static void test_a_large_table_backs_only_what_is_written(void) {
    kqvm_rtti_table_t rtti;
    assert(kqvm_rtti_init(&rtti, (size_t)1 << 20));
    assert(rtti.capacity == ((size_t)1 << 20) && rtti.committed == 0);
    kqvm_type_id_t fields[2] = {KQVM_TYPE_INT32, KQVM_TYPE_INT64};
    assert(kqvm_rtti_set_struct(&rtti, KQVM_USER_TYPE_ID_START + 1, 0, fields, 2));
    assert(rtti.committed >= 2 && rtti.committed < rtti.capacity);

    const kqvm_type_desc_t* far = kqvm_rtti_get(&rtti, (kqvm_type_id_t)(KQVM_USER_TYPE_ID_START + 500000));
    assert(far != NULL && far->kind == KQVM_TDK_NONE);
    assert(kqvm_rtti_get(&rtti, (kqvm_type_id_t)(KQVM_USER_TYPE_ID_START + ((size_t)1 << 20))) == NULL);
    assert(kqvm_rtti_find_type_by_name(&rtti, "nothing") == 0);
    kqvm_rtti_freeze(&rtti);
    assert(kqvm_rtti_type_size(&rtti, KQVM_USER_TYPE_ID_START + 1) == 12);

    assert(kqvm_rtti_commit(&rtti, 600000));
    assert(rtti.committed >= 600000 && rtti.committed < rtti.capacity);
    const kqvm_type_desc_t* filled = kqvm_rtti_get(&rtti, (kqvm_type_id_t)(KQVM_USER_TYPE_ID_START + 599999));
    assert(filled == &rtti.entries[599999] && filled->kind == KQVM_TDK_NONE);
    kqvm_rtti_compute_facts_range(&rtti, 2, 600000);
    kqvm_rtti_destroy(&rtti);
    printf("  test_a_large_table_backs_only_what_is_written OK\n");
}

/* A type is found by its name the same before the freeze (a scan) and after it (the index of the
 * program's types): the first of two of one name, the next one when it is retired, a type written
 * past the program's, and the table as it is after a setter drops the facts. */
static void test_a_type_is_found_by_its_name(void) {
    enum { N_TYPES = 40, N_NAMES = 45 };
    kqvm_rtti_table_t rtti;
    assert(kqvm_rtti_init(&rtti, 64));
    assert(kqvm_rtti_reserve_strings(&rtti, N_NAMES));
    char name[16];
    for (uint32_t i = 0; i < N_NAMES; i++) {
        snprintf(name, sizeof(name), "type%u", i);
        assert(kqvm_rtti_set_string(&rtti, i, (const uint8_t*)name, (uint32_t)strlen(name)));
    }
    kqvm_type_id_t field = KQVM_TYPE_INT32;
    for (uint32_t i = 0; i < N_TYPES; i++) {
        assert(kqvm_rtti_set_struct(&rtti, KQVM_USER_TYPE_ID_START + i, i == 30 ? 7 : i, &field, 1));
    }
    for (int frozen = 0; frozen < 2; frozen++) {
        for (uint32_t i = 0; i < N_NAMES; i++) {
            snprintf(name, sizeof(name), "type%u", i);
            kqvm_type_id_t expected = i < N_TYPES && i != 30 ? KQVM_USER_TYPE_ID_START + i : 0;
            assert(kqvm_rtti_find_type_by_name(&rtti, name) == expected);
        }
        assert(kqvm_rtti_find_type_by_name(&rtti, "") == 0);
        kqvm_rtti_freeze(&rtti);
        assert(rtti.name_index_size >= 2 * N_TYPES);
    }
    rtti.entries[7].retired = 1;
    assert(kqvm_rtti_find_type_by_name(&rtti, "type7") == KQVM_USER_TYPE_ID_START + 30);
    rtti.entries[7].retired = 0;
    assert(kqvm_rtti_find_type_by_name(&rtti, "type7") == KQVM_USER_TYPE_ID_START + 7);
    /* A type of a library: its entry is filled in place, past the program's. */
    rtti.entries[50].kind = KQVM_TDK_ENUM;
    rtti.entries[50].name_idx = 42;
    assert(kqvm_rtti_find_type_by_name(&rtti, "type42") == KQVM_USER_TYPE_ID_START + 50);
    rtti.entries[50].retired = 1;
    assert(kqvm_rtti_find_type_by_name(&rtti, "type42") == 0);
    kqvm_rtti_set_type_name(&rtti, KQVM_USER_TYPE_ID_START + 3, 44);
    assert(kqvm_rtti_find_type_by_name(&rtti, "type3") == 0);
    assert(kqvm_rtti_find_type_by_name(&rtti, "type44") == KQVM_USER_TYPE_ID_START + 3);
    kqvm_rtti_freeze(&rtti);
    assert(kqvm_rtti_find_type_by_name(&rtti, "type3") == 0);
    assert(kqvm_rtti_find_type_by_name(&rtti, "type44") == KQVM_USER_TYPE_ID_START + 3);
    kqvm_rtti_destroy(&rtti);
    printf("  test_a_type_is_found_by_its_name OK\n");
}

/* A class that names an interface fills each of its slots with a virtual method of that name;
 * one that does not -- its method is not virtual, or missing -- is refused, naming the class,
 * the interface and the method. A class whose base is a placeholder is left to the import. */
static void test_a_class_that_does_not_fill_an_interface_is_refused(void) {
    enum { S_SHAPE, S_SQUARE, S_CIRCLE, S_AREA, S_DRAWN, S_COUNT };
    static const char* const names[S_COUNT] = { "Shape", "Square", "Circle", "area", "Drawn" };
    const kqvm_type_id_t SHAPE = KQVM_USER_TYPE_ID_START, SQUARE = SHAPE + 1, CIRCLE = SHAPE + 2,
                        DRAWN = SHAPE + 3, LATER = SHAPE + 4;
    kqvm_rtti_table_t rtti;
    assert(kqvm_rtti_init(&rtti, 16));
    kqvm_rtti_reserve_strings(&rtti, S_COUNT);
    for (unsigned i = 0; i < S_COUNT; i++) {
        kqvm_rtti_set_string(&rtti, i, (const uint8_t*)names[i], (uint32_t)strlen(names[i]));
    }
    kqvm_method_desc_t area;
    memset(&area, 0, sizeof area);
    area.name_idx = S_AREA;
    area.modifiers = KQVM_MODIFIER_VIRTUAL;
    kqvm_type_id_t shape_parent[1] = { SHAPE };
    assert(kqvm_rtti_set_class(&rtti, SHAPE, S_SHAPE, NULL, 0, NULL, 0, &area, 1));
    kqvm_rtti_set_class_kind(&rtti, SHAPE, 0, 1);
    assert(kqvm_rtti_set_class(&rtti, SQUARE, S_SQUARE, shape_parent, 1, NULL, 0, &area, 1));
    char why[256] = "";
    assert(kqvm_rtti_interfaces_filled(&rtti, 0, rtti.used, why, sizeof why));

    kqvm_method_desc_t plain = area;
    plain.modifiers = KQVM_MODIFIER_PUBLIC;                  /* not virtual: no slot */
    assert(kqvm_rtti_set_class(&rtti, CIRCLE, S_CIRCLE, shape_parent, 1, NULL, 0, &plain, 1));
    assert(!kqvm_rtti_interfaces_filled(&rtti, 0, rtti.used, why, sizeof why));
    assert(strstr(why, "Circle") != NULL && strstr(why, "Shape") != NULL && strstr(why, "area") != NULL);

    /* a base another file defines: not decided in this table */
    kqvm_type_id_t later_parents[2] = { LATER, SHAPE };
    kqvm_rtti_set_type_name(&rtti, LATER, S_DRAWN);
    assert(kqvm_rtti_set_class(&rtti, DRAWN, S_DRAWN, later_parents, 2, NULL, 0, NULL, 0));
    assert(kqvm_rtti_interfaces_filled(&rtti, 0, CIRCLE - KQVM_USER_TYPE_ID_START, why, sizeof why));
    assert(kqvm_rtti_interfaces_filled(&rtti, DRAWN - KQVM_USER_TYPE_ID_START, rtti.used, why, sizeof why));
    kqvm_rtti_destroy(&rtti);
    printf("  test_a_class_that_does_not_fill_an_interface_is_refused OK\n");
}

/* The exclusive classes (XCLS): what the block lists, then rule 4 at load -- a class that extends
 * one, has a field holding one (directly or as an array's element); not through a `transient`
 * field, never an actor class. */
static void test_exclusive_classes_follow_rule_4(void) {
    enum { H = KQVM_USER_TYPE_ID_START, SUB, HOLDS, TRANSIENT, ACTOR, ARR, IN_ARRAY, PLAIN, CAP };
    kqvm_rtti_table_t rtti;
    assert(kqvm_rtti_init(&rtti, CAP - KQVM_USER_TYPE_ID_START));
    kqvm_type_id_t h_field[1] = {H};
    kqvm_type_id_t h_parent[1] = {H};
    kqvm_type_id_t arr_field[1] = {ARR};
    kqvm_type_id_t plain_field[1] = {KQVM_TYPE_INT64};
    assert(kqvm_rtti_set_class(&rtti, H, 0, NULL, 0, plain_field, 1, NULL, 0));
    assert(kqvm_rtti_set_class(&rtti, SUB, 0, h_parent, 1, NULL, 0, NULL, 0));
    assert(kqvm_rtti_set_class(&rtti, HOLDS, 0, NULL, 0, h_field, 1, NULL, 0));
    assert(kqvm_rtti_set_class(&rtti, TRANSIENT, 0, NULL, 0, h_field, 1, NULL, 0));
    assert(kqvm_rtti_set_field_meta(&rtti, TRANSIENT, 0, 0, KQVM_MODIFIER_TRANSIENT));
    assert(kqvm_rtti_set_class(&rtti, ACTOR, 0, NULL, 0, h_field, 1, NULL, 0));
    kqvm_rtti_set_class_kind(&rtti, ACTOR, 1, 0);
    kqvm_rtti_set_array(&rtti, ARR, H, 0);
    assert(kqvm_rtti_set_class(&rtti, IN_ARRAY, 0, NULL, 0, arr_field, 1, NULL, 0));
    assert(kqvm_rtti_set_class(&rtti, PLAIN, 0, NULL, 0, plain_field, 1, NULL, 0));

    /* a table without an XCLS block: no exclusive class */
    kqvm_rtti_mark_exclusive(&rtti, NULL, 0, 0, CAP - KQVM_USER_TYPE_ID_START);
    for (kqvm_type_id_t t = H; t < CAP; t++) {
        assert(!kqvm_rtti_is_exclusive(&rtti, t));
    }
    /* the block lists H: rule 4 adds what extends or holds it */
    kqvm_type_id_t listed[1] = {H};
    kqvm_rtti_mark_exclusive(&rtti, listed, 1, 0, CAP - KQVM_USER_TYPE_ID_START);
    assert(kqvm_rtti_is_exclusive(&rtti, H));
    assert(kqvm_rtti_is_exclusive(&rtti, SUB));
    assert(kqvm_rtti_is_exclusive(&rtti, HOLDS));
    assert(kqvm_rtti_is_exclusive(&rtti, IN_ARRAY));
    assert(!kqvm_rtti_is_exclusive(&rtti, TRANSIENT));     /* a transient field is not copied */
    assert(!kqvm_rtti_is_exclusive(&rtti, ACTOR));         /* an actor class never */
    assert(!kqvm_rtti_is_exclusive(&rtti, PLAIN));
    assert(!kqvm_rtti_is_exclusive(&rtti, ARR));           /* only classes are marked */
    /* why HOLDS is: the field that holds H */
    char reason[128];
    kqvm_rtti_exclusive_reason(&rtti, HOLDS, reason, sizeof reason);
    assert(strstr(reason, "it holds") != NULL);
    kqvm_rtti_exclusive_reason(&rtti, H, reason, sizeof reason);
    assert(reason[0] == '\0');                           /* declared so: nothing to add */
    assert(kqvm_rtti_class_has_transient(&rtti, TRANSIENT));
    assert(!kqvm_rtti_class_has_transient(&rtti, HOLDS));
    kqvm_rtti_destroy(&rtti);
    printf("  exclusive classes follow rule 4: OK\n");
}

/* A map is a typedef of the map pointer: the RTTI ties it to its key and value types only by its
 * companion tuple `<name>_map_def`, which rule 4 follows -- without the compiler listing the class
 * that holds the map. */
static void test_exclusive_through_a_map(void) {
    enum { H = KQVM_USER_TYPE_ID_START, KV1, MAP1, HOLDS_MAP, KV2, MAP2, HOLDS_OTHER, CAP };
    static const char* const strings[] = {"", "map#1", "map#1_map_def", "map#2", "map#2_map_def", "m"};
    kqvm_rtti_table_t rtti;
    assert(kqvm_rtti_init(&rtti, CAP - KQVM_USER_TYPE_ID_START));
    assert(kqvm_rtti_reserve_strings(&rtti, 6));
    for (uint32_t i = 0; i < 6; i++) {
        assert(kqvm_rtti_set_string(&rtti, i, (const uint8_t*)strings[i], (uint32_t)strlen(strings[i])));
    }
    kqvm_type_id_t plain_field[1] = {KQVM_TYPE_INT64};
    kqvm_type_id_t kv1[2] = {KQVM_TYPE_STRING, H};
    kqvm_type_id_t kv2[2] = {KQVM_TYPE_STRING, KQVM_TYPE_INT64};
    kqvm_type_id_t map1_field[1] = {MAP1};
    kqvm_type_id_t map2_field[1] = {MAP2};
    assert(kqvm_rtti_set_class(&rtti, H, 0, NULL, 0, plain_field, 1, NULL, 0));
    assert(kqvm_rtti_set_tuple(&rtti, KV1, 2, kv1, 2));
    assert(kqvm_rtti_set_typedef(&rtti, MAP1, 1, KQVM_TYPE_ADDRESS));
    assert(kqvm_rtti_set_class(&rtti, HOLDS_MAP, 0, NULL, 0, map1_field, 1, NULL, 0));
    assert(kqvm_rtti_set_field_meta(&rtti, HOLDS_MAP, 0, 5, 0));
    assert(kqvm_rtti_set_tuple(&rtti, KV2, 4, kv2, 2));
    assert(kqvm_rtti_set_typedef(&rtti, MAP2, 3, KQVM_TYPE_ADDRESS));
    assert(kqvm_rtti_set_class(&rtti, HOLDS_OTHER, 0, NULL, 0, map2_field, 1, NULL, 0));

    kqvm_type_id_t listed[1] = {H};
    kqvm_rtti_mark_exclusive(&rtti, listed, 1, 0, CAP - KQVM_USER_TYPE_ID_START);
    assert(kqvm_rtti_is_exclusive(&rtti, HOLDS_MAP));       /* its map's values are H */
    assert(!kqvm_rtti_is_exclusive(&rtti, HOLDS_OTHER));    /* map<string, int64> */
    char reason[128];
    kqvm_rtti_exclusive_reason(&rtti, HOLDS_MAP, reason, sizeof reason);
    assert(strstr(reason, "it holds") != NULL && strstr(reason, ".m`") != NULL);
    kqvm_rtti_destroy(&rtti);
    printf("  rule 4 follows a map by its companion tuple: OK\n");
}

/* An interface implemented explicitly: the slot of `total` in Right's table takes Cart's method
 * `Right.total`, Left's takes `total` (rtti.md section 8.6); a class that implements Right only
 * explicitly fills it; an interface implemented explicitly as the first parent is refused. */
static void test_an_explicit_implementation_fills_its_interface(void) {
    enum { S_LEFT, S_RIGHT, S_CART, S_TOTAL, S_RIGHT_TOTAL, S_ONLY, S_BAD, S_EMPTY, S_COUNT };
    static const char* const names[S_COUNT] = { "Left", "Right", "Cart", "total", "Right.total", "Only", "Bad",
                                                "__koloq_explicit_base" };
    const kqvm_type_id_t LEFT = KQVM_USER_TYPE_ID_START, RIGHT = LEFT + 1, CART = LEFT + 2, ONLY = LEFT + 3,
                        BAD = LEFT + 4, EMPTY = LEFT + 5;
    kqvm_rtti_table_t rtti;
    assert(kqvm_rtti_init(&rtti, 16));
    kqvm_rtti_reserve_strings(&rtti, S_COUNT);
    for (unsigned i = 0; i < S_COUNT; i++) {
        kqvm_rtti_set_string(&rtti, i, (const uint8_t*)names[i], (uint32_t)strlen(names[i]));
    }
    kqvm_method_desc_t total, explicit_total;
    memset(&total, 0, sizeof total);
    total.name_idx = S_TOTAL;
    total.modifiers = KQVM_MODIFIER_VIRTUAL;
    explicit_total = total;
    explicit_total.name_idx = S_RIGHT_TOTAL;
    assert(kqvm_rtti_set_class(&rtti, LEFT, S_LEFT, NULL, 0, NULL, 0, &total, 1));
    kqvm_rtti_set_class_kind(&rtti, LEFT, 0, 1);
    assert(kqvm_rtti_set_class(&rtti, RIGHT, S_RIGHT, NULL, 0, NULL, 0, &total, 1));
    kqvm_rtti_set_class_kind(&rtti, RIGHT, 0, 1);
    kqvm_method_desc_t both[2] = { total, explicit_total };
    kqvm_type_id_t left_right[2] = { LEFT, RIGHT };
    assert(kqvm_rtti_set_class(&rtti, CART, S_CART, left_right, 2, NULL, 0, both, 2));
    assert(kqvm_rtti_slot_name(&rtti, CART, RIGHT, S_TOTAL) == S_RIGHT_TOTAL);   /* the explicit one */
    assert(kqvm_rtti_slot_name(&rtti, CART, LEFT, S_TOTAL) == S_TOTAL);          /* the class's own */
    char why[256] = "";
    assert(kqvm_rtti_interfaces_filled(&rtti, 0, rtti.used, why, sizeof why));

    /* Right implemented only explicitly, after an empty first parent: filled by Right.total */
    assert(kqvm_rtti_set_class(&rtti, EMPTY, S_EMPTY, NULL, 0, NULL, 0, NULL, 0));
    kqvm_type_id_t empty_right[2] = { EMPTY, RIGHT };
    assert(kqvm_rtti_set_class(&rtti, ONLY, S_ONLY, empty_right, 2, NULL, 0, &explicit_total, 1));
    assert(kqvm_rtti_slot_name(&rtti, ONLY, RIGHT, S_TOTAL) == S_RIGHT_TOTAL);
    assert(kqvm_rtti_interfaces_filled(&rtti, 0, rtti.used, why, sizeof why));

    /* Right implemented explicitly as the first parent: refused, naming both */
    kqvm_type_id_t right_first[1] = { RIGHT };
    kqvm_method_desc_t bad[2] = { total, explicit_total };
    assert(kqvm_rtti_set_class(&rtti, BAD, S_BAD, right_first, 1, NULL, 0, bad, 2));
    assert(!kqvm_rtti_interfaces_filled(&rtti, 0, rtti.used, why, sizeof why));
    assert(strstr(why, "Bad") != NULL && strstr(why, "Right") != NULL && strstr(why, "first parent") != NULL);
    kqvm_rtti_destroy(&rtti);
    printf("  an explicit implementation fills its interface: OK\n");
}

/* A pointer to the type named `__ffi_native` -- `lang_ffi___ffi_native` as lang.ffi declares it --
 * holds a native library's address: a number for the collector, the compaction and the copy (as
 * an actor reference is), where a pointer to any other type is a reference to follow
 * (rtti.md section 5.2). */
static void test_a_native_address_is_not_followed(void) {
    enum { S_NATIVE, S_MODULE, S_OTHER, S_COUNT };
    static const char* const names[S_COUNT] = { "__ffi_native", "lang_ffi___ffi_native", "Other" };
    const kqvm_type_id_t NATIVE = KQVM_USER_TYPE_ID_START, OTHER = NATIVE + 1, P_NATIVE = NATIVE + 2,
                        P_OTHER = NATIVE + 3, MODULE = NATIVE + 4, P_MODULE = NATIVE + 5;
    kqvm_rtti_table_t rtti;
    assert(kqvm_rtti_init(&rtti, 8));
    kqvm_rtti_reserve_strings(&rtti, S_COUNT);
    for (unsigned i = 0; i < S_COUNT; i++) {
        kqvm_rtti_set_string(&rtti, i, (const uint8_t*)names[i], (uint32_t)strlen(names[i]));
    }
    kqvm_type_id_t byte_field[1] = { KQVM_TYPE_INT8 };
    assert(kqvm_rtti_set_struct(&rtti, NATIVE, S_NATIVE, byte_field, 1));
    assert(kqvm_rtti_set_struct(&rtti, OTHER, S_OTHER, byte_field, 1));
    assert(kqvm_rtti_set_struct(&rtti, MODULE, S_MODULE, byte_field, 1));
    kqvm_rtti_set_pointer(&rtti, P_NATIVE, NATIVE);
    kqvm_rtti_set_pointer(&rtti, P_OTHER, OTHER);
    kqvm_rtti_set_pointer(&rtti, P_MODULE, MODULE);
    assert(kqvm_rtti_holds_id(&rtti, P_NATIVE));
    assert(kqvm_rtti_holds_id(&rtti, P_MODULE));
    assert(!kqvm_rtti_holds_id(&rtti, P_OTHER));
    kqvm_rtti_freeze(&rtti);
    assert(kqvm_rtti_holds_id(&rtti, P_NATIVE));         /* the frozen facts agree */
    assert(kqvm_rtti_holds_id(&rtti, P_MODULE));
    assert(!kqvm_rtti_holds_id(&rtti, P_OTHER));
    kqvm_rtti_destroy(&rtti);
    printf("  a native address is not followed: OK\n");
}

int main(void) {
    printf("test_rtti_facts\n");
    test_a_type_past_the_capacity_grows_the_table();
    test_a_large_table_backs_only_what_is_written();
    test_a_type_is_found_by_its_name();
    test_pointer_to();
    test_frozen_answers_match_computed_ones();
    test_a_later_registration_invalidates_the_facts();
    test_freeze_is_optional_and_idempotent();
    test_typedef_to_a_by_value_type_is_laid_out_like_it();
    test_field_offset_of_a_second_parent();
    test_a_class_that_does_not_fill_an_interface_is_refused();
    test_an_explicit_implementation_fills_its_interface();
    test_exclusive_classes_follow_rule_4();
    test_a_native_address_is_not_followed();
    test_exclusive_through_a_map();
    printf("test_rtti_facts: all OK\n");
    return 0;
}
