#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "kqvm/gc.h"
#include "kqvm/memory.h"
#include "kqvm/rtti.h"

#define STRUCT_TYPE ((kqvm_type_id_t)KQVM_USER_TYPE_ID_START)
#define ARRAY_TYPE ((kqvm_type_id_t)(KQVM_USER_TYPE_ID_START + 1))
#define BASE_CLASS ((kqvm_type_id_t)(KQVM_USER_TYPE_ID_START + 2))
#define DERIVED_CLASS ((kqvm_type_id_t)(KQVM_USER_TYPE_ID_START + 3))
#define NODE_CLASS ((kqvm_type_id_t)(KQVM_USER_TYPE_ID_START + 4))
#define VARIANT_TYPE ((kqvm_type_id_t)(KQVM_USER_TYPE_ID_START + 5))
#define ENUM_TYPE ((kqvm_type_id_t)(KQVM_USER_TYPE_ID_START + 6))
#define ENUM_FIELD_CLASS ((kqvm_type_id_t)(KQVM_USER_TYPE_ID_START + 7))

static int is_marked(kqvm_mem_t* mem, size_t payload_offset) {
    return kqvm_heap_header(mem, payload_offset)->mark != 0;
}

static size_t alloc_string(kqvm_mem_t* mem, const char* s) {
    uint32_t len = (uint32_t)strlen(s);
    size_t p = kqvm_heap_alloc(mem, KQVM_TYPE_STR_VALUE, 4 + len);
    memcpy(mem->buf + p, &len, sizeof(len));
    memcpy(mem->buf + p + 4, s, len);
    return p;
}

/* STRUCT{ tag: int32, name: string } -- a string field mixed with a
 * plain primitive (checks field-offset alignment, not just "the one
 * field"), reached through a standalone ALLOC'd struct instance.
 */
static void test_trace_struct_with_string_field(void) {
    kqvm_mem_t mem;
    assert(kqvm_mem_init(&mem, 65536, 256));
    kqvm_rtti_table_t rtti;
    assert(kqvm_rtti_init(&rtti, 16));

    kqvm_type_id_t fields[2] = {KQVM_TYPE_INT32, KQVM_TYPE_STRING};
    assert(kqvm_rtti_set_struct(&rtti, STRUCT_TYPE, 0, fields, 2));

    size_t str_addr = alloc_string(&mem, "hello");
    size_t unrelated_str = alloc_string(&mem, "unreachable");

    size_t s = kqvm_heap_alloc(&mem, STRUCT_TYPE, 8); /* int32 (4, aligned) + string (8) */
    int32_t tag = 42;
    memcpy(mem.buf + s, &tag, sizeof(tag));
    uint64_t ref = (uint64_t)str_addr;
    memcpy(mem.buf + s + 4, &ref, sizeof(ref));

    kqvm_gc_mark_value(&mem, &rtti, STRUCT_TYPE, (uint64_t)s);

    assert(is_marked(&mem, s));
    assert(is_marked(&mem, str_addr));
    assert(!is_marked(&mem, unrelated_str)); /* never referenced -- must stay unmarked */

    kqvm_rtti_destroy(&rtti);
    kqvm_mem_destroy(&mem);
}

/* ARRAY<STRUCT{name: string}> (INLINE layout): each element is a
 * value-composite embedded directly in the array's own allocation (no
 * header of its own) -- exercises kqvm_gc_mark_field's value-composite
 * "scan in place, no read" branch from inside an array element loop.
 */
static void test_trace_inline_array_of_structs(void) {
    kqvm_mem_t mem;
    assert(kqvm_mem_init(&mem, 65536, 256));
    kqvm_rtti_table_t rtti;
    assert(kqvm_rtti_init(&rtti, 16));

    kqvm_type_id_t sfields[1] = {KQVM_TYPE_STRING};
    assert(kqvm_rtti_set_struct(&rtti, STRUCT_TYPE, 0, sfields, 1));
    kqvm_rtti_set_array(&rtti, ARRAY_TYPE, STRUCT_TYPE, 2); /* fixed array<STRUCT,2> */

    size_t str0 = alloc_string(&mem, "a");
    size_t str1 = alloc_string(&mem, "b");

    size_t elem_size = kqvm_rtti_array_element_size(&rtti, STRUCT_TYPE);
    assert(elem_size == 8); /* the struct's own inline size: one STRING field */
    size_t arr = kqvm_heap_alloc(&mem, ARRAY_TYPE, KQVM_ARR_INLINE_HEADER_SIZE + elem_size * 2);

    uint32_t size = 2, capacity = 2;
    uint16_t type_id16 = ARRAY_TYPE;
    memcpy(mem.buf + arr + KQVM_ARR_OFF_SIZE, &size, sizeof(size));
    memcpy(mem.buf + arr + KQVM_ARR_OFF_CAPACITY, &capacity, sizeof(capacity));
    memcpy(mem.buf + arr + KQVM_ARR_OFF_TYPE_ID, &type_id16, sizeof(type_id16));
    mem.buf[arr + KQVM_ARR_OFF_IS_DYNAMIC] = 0;
    mem.buf[arr + KQVM_ARR_OFF_LAYOUT] = KQVM_ARR_LAYOUT_INLINE;

    uint64_t ref0 = (uint64_t)str0, ref1 = (uint64_t)str1;
    size_t elements = arr + KQVM_ARR_INLINE_HEADER_SIZE;
    memcpy(mem.buf + elements + 0 * elem_size, &ref0, sizeof(ref0));
    memcpy(mem.buf + elements + 1 * elem_size, &ref1, sizeof(ref1));

    kqvm_gc_mark_value(&mem, &rtti, ARRAY_TYPE, (uint64_t)arr);

    assert(is_marked(&mem, arr));
    assert(is_marked(&mem, str0));
    assert(is_marked(&mem, str1));

    kqvm_rtti_destroy(&rtti);
    kqvm_mem_destroy(&mem);
}

/* INDIRECT array<int32> whose separately-allocated element buffer must
 * be protected from sweep (marked) WITHOUT being mis-scanned as if it
 * were a single object of the element type -- the exact distinction
 * kqvm_gc_mark_header_only exists for (a real bug caught while designing
 * this, not a hypothetical).
 */
static void test_trace_indirect_array_protects_element_buffer(void) {
    kqvm_mem_t mem;
    assert(kqvm_mem_init(&mem, 65536, 256));
    kqvm_rtti_table_t rtti;
    assert(kqvm_rtti_init(&rtti, 16));

    kqvm_rtti_set_array(&rtti, ARRAY_TYPE, KQVM_TYPE_INT32, 0); /* dynamic array<int32> */

    size_t header = kqvm_heap_alloc(&mem, ARRAY_TYPE, KQVM_ARR_INDIRECT_HEADER_SIZE);
    size_t buf = kqvm_heap_alloc(&mem, KQVM_TYPE_INT32, 4 * 3); /* kqvm_array_grow's own convention: type_id = element type */

    uint32_t size = 3, capacity = 3;
    uint16_t type_id16 = ARRAY_TYPE;
    memcpy(mem.buf + header + KQVM_ARR_OFF_SIZE, &size, sizeof(size));
    memcpy(mem.buf + header + KQVM_ARR_OFF_CAPACITY, &capacity, sizeof(capacity));
    memcpy(mem.buf + header + KQVM_ARR_OFF_TYPE_ID, &type_id16, sizeof(type_id16));
    mem.buf[header + KQVM_ARR_OFF_IS_DYNAMIC] = 1;
    mem.buf[header + KQVM_ARR_OFF_LAYOUT] = KQVM_ARR_LAYOUT_INDIRECT;
    uint64_t elements_off = (uint64_t)buf;
    memcpy(mem.buf + header + KQVM_ARR_OFF_ELEMENTS_PTR, &elements_off, sizeof(elements_off));

    int32_t vals[3] = {10, 20, 30};
    memcpy(mem.buf + buf, vals, sizeof(vals));

    kqvm_gc_mark_value(&mem, &rtti, ARRAY_TYPE, (uint64_t)header);

    assert(is_marked(&mem, header));
    assert(is_marked(&mem, buf)); /* the separate element buffer must survive a sweep too */

    kqvm_rtti_destroy(&rtti);
    kqvm_mem_destroy(&mem);
}

/* DERIVED_CLASS extends BASE_CLASS: BASE has an int32 field, DERIVED
 * adds a string field placed AFTER the inherited field -- checks the
 * parent-then-own offset walk lands on the right byte, not just that
 * inheritance is walked at all.
 */
static void test_trace_class_inheritance_field_offset(void) {
    kqvm_mem_t mem;
    assert(kqvm_mem_init(&mem, 65536, 256));
    kqvm_rtti_table_t rtti;
    assert(kqvm_rtti_init(&rtti, 16));

    kqvm_type_id_t base_fields[1] = {KQVM_TYPE_INT32};
    assert(kqvm_rtti_set_class(&rtti, BASE_CLASS, 0, NULL, 0, base_fields, 1, NULL, 0));
    kqvm_type_id_t derived_parents[1] = {BASE_CLASS};
    kqvm_type_id_t derived_fields[1] = {KQVM_TYPE_STRING};
    assert(kqvm_rtti_set_class(&rtti, DERIVED_CLASS, 0, derived_parents, 1, derived_fields, 1, NULL, 0));

    size_t str = alloc_string(&mem, "derived name");
    uint32_t size = kqvm_rtti_class_size(&rtti, DERIVED_CLASS);
    size_t obj = kqvm_heap_alloc(&mem, DERIVED_CLASS, size);
    memset(mem.buf + obj, 0, size); /* vtable=0, base.x=0 */

    kqvm_type_id_t name_field_type;
    assert(kqvm_rtti_class_field_at_offset(&rtti, DERIVED_CLASS, 12, &name_field_type));
    assert(name_field_type == KQVM_TYPE_STRING); /* confirms where the test must write the ref */
    uint64_t ref = (uint64_t)str;
    memcpy(mem.buf + obj + 12, &ref, sizeof(ref));

    kqvm_gc_mark_value(&mem, &rtti, DERIVED_CLASS, (uint64_t)obj);

    assert(is_marked(&mem, obj));
    assert(is_marked(&mem, str));

    kqvm_rtti_destroy(&rtti);
    kqvm_mem_destroy(&mem);
}

/* CLASS{ kind: ENUM, name: STRING } -- an ENUM field followed by a
 * reference field, the layout of kqtc.format.rtti's own RttiType class
 * (kind: enum RttiKind, ...12 more fields), which kqdis (the native
 * disassembler) walks; the conformance suite has no such class, since
 * kqdis/kqtc are tools, not conformance programs.
 * The trap: advancing the field
 * cursor by kqvm_primitive_size(field_type), which gives ANY user type
 * id (including ENUM) a uniform 8 bytes -- wrong, since an ENUM's real
 * storage is 4 bytes (kqvm_rtti_field_storage_size's own KQVM_TDK_ENUM
 * case, confirmed independently below via kqvm_rtti_class_field_at_offset,
 * the SAME helper real field reads/writes already use). The 4-byte drift
 * would scan `name` at the WRONG offset -- silently failing to
 * mark its real string reference (or reading garbage as if it were one).
 */
static void test_trace_class_enum_then_reference_field(void) {
    kqvm_mem_t mem;
    assert(kqvm_mem_init(&mem, 65536, 256));
    kqvm_rtti_table_t rtti;
    assert(kqvm_rtti_init(&rtti, 16));

    assert(kqvm_rtti_set_enum(&rtti, ENUM_TYPE, 0));
    kqvm_type_id_t fields[2] = {ENUM_TYPE, KQVM_TYPE_STRING};
    assert(kqvm_rtti_set_class(&rtti, ENUM_FIELD_CLASS, 0, NULL, 0, fields, 2, NULL, 0));

    size_t str = alloc_string(&mem, "rtti type name");
    size_t unrelated_str = alloc_string(&mem, "unreachable");

    uint32_t size = kqvm_rtti_class_size(&rtti, ENUM_FIELD_CLASS);
    size_t obj = kqvm_heap_alloc(&mem, ENUM_FIELD_CLASS, size);
    memset(mem.buf + obj, 0, size); /* vtable=0, kind=0 (a valid enum ordinal) */

    kqvm_type_id_t name_field_type;
    assert(kqvm_rtti_class_field_at_offset(&rtti, ENUM_FIELD_CLASS, 12, &name_field_type));
    assert(name_field_type == KQVM_TYPE_STRING); /* confirms the real offset: vtable(8) + enum(4) = 12, NOT 16 */
    uint64_t ref = (uint64_t)str;
    memcpy(mem.buf + obj + 12, &ref, sizeof(ref));

    kqvm_gc_mark_value(&mem, &rtti, ENUM_FIELD_CLASS, (uint64_t)obj);

    assert(is_marked(&mem, obj));
    assert(is_marked(&mem, str));           /* the string field, read at its real offset 12, is marked */
    assert(!is_marked(&mem, unrelated_str));

    kqvm_rtti_destroy(&rtti);
    kqvm_mem_destroy(&mem);
}

/* NODE{ next: NODE } -- a 2-cycle (a.next=b, b.next=a). Must terminate
 * and mark both exactly once (the header `mark` bit is the cycle
 * guard); a naive unguarded recursion would loop forever.
 */
static void test_trace_class_cycle_terminates(void) {
    kqvm_mem_t mem;
    assert(kqvm_mem_init(&mem, 65536, 256));
    kqvm_rtti_table_t rtti;
    assert(kqvm_rtti_init(&rtti, 16));

    kqvm_type_id_t fields[1] = {NODE_CLASS};
    assert(kqvm_rtti_set_class(&rtti, NODE_CLASS, 0, NULL, 0, fields, 1, NULL, 0));

    uint32_t size = kqvm_rtti_class_size(&rtti, NODE_CLASS);
    size_t a = kqvm_heap_alloc(&mem, NODE_CLASS, size);
    size_t b = kqvm_heap_alloc(&mem, NODE_CLASS, size);
    memset(mem.buf + a, 0, size);
    memset(mem.buf + b, 0, size);

    uint64_t ref_b = (uint64_t)b, ref_a = (uint64_t)a;
    memcpy(mem.buf + a + 8, &ref_b, sizeof(ref_b)); /* a.next = b */
    memcpy(mem.buf + b + 8, &ref_a, sizeof(ref_a)); /* b.next = a */

    kqvm_gc_mark_value(&mem, &rtti, NODE_CLASS, (uint64_t)a); /* would hang here if unguarded */

    assert(is_marked(&mem, a));
    assert(is_marked(&mem, b));

    kqvm_rtti_destroy(&rtti);
    kqvm_mem_destroy(&mem);
}

/* VARIANT<1: string, 2: int32>: only the ACTIVE arm's payload is
 * traced; a variant holding tag 0 (no value) traces nothing beyond
 * itself, and an inactive arm's would-be reference is never touched.
 */
static void test_trace_variant_active_arm_only(void) {
    kqvm_mem_t mem;
    assert(kqvm_mem_init(&mem, 65536, 256));
    kqvm_rtti_table_t rtti;
    assert(kqvm_rtti_init(&rtti, 16));

    kqvm_variant_arm_t arms[2] = {
        {1, KQVM_TYPE_STRING, 0, 0, 0},
        {2, KQVM_TYPE_INT32, 0, 0, 0},
    };
    assert(kqvm_rtti_set_variant(&rtti, VARIANT_TYPE, 0, arms, 2));

    size_t str = alloc_string(&mem, "active");
    uint32_t vsize = kqvm_rtti_type_size(&rtti, VARIANT_TYPE);
    size_t v = kqvm_heap_alloc(&mem, VARIANT_TYPE, vsize);
    uint32_t tag = 1;
    memcpy(mem.buf + v, &tag, sizeof(tag));
    uint64_t ref = (uint64_t)str;
    memcpy(mem.buf + v + 4, &ref, sizeof(ref));

    kqvm_gc_mark_value(&mem, &rtti, VARIANT_TYPE, (uint64_t)v);

    assert(is_marked(&mem, v));
    assert(is_marked(&mem, str));

    kqvm_mem_destroy(&mem);
    assert(kqvm_mem_init(&mem, 65536, 256)); /* fresh heap for the tag==0 case */

    size_t v2 = kqvm_heap_alloc(&mem, VARIANT_TYPE, vsize);
    memset(mem.buf + v2, 0, vsize); /* tag = 0: no active value */
    kqvm_gc_mark_value(&mem, &rtti, VARIANT_TYPE, (uint64_t)v2);
    assert(is_marked(&mem, v2)); /* the variant itself is still live */

    kqvm_rtti_destroy(&rtti);
    kqvm_mem_destroy(&mem);
}

/* A plain primitive value (never a heap reference) and a null/zero
 * ADDRESS must both be safe no-ops -- no crash, nothing marked.
 */
static void test_trace_primitive_and_null_are_noops(void) {
    kqvm_mem_t mem;
    assert(kqvm_mem_init(&mem, 65536, 256));
    kqvm_rtti_table_t rtti;
    assert(kqvm_rtti_init(&rtti, 16));

    kqvm_gc_mark_value(&mem, &rtti, KQVM_TYPE_INT32, 0x1234);
    kqvm_gc_mark_value(&mem, &rtti, KQVM_TYPE_ADDRESS, 0);

    kqvm_rtti_destroy(&rtti);
    kqvm_mem_destroy(&mem);
}

/* An address inside an object is not an object, whatever the bytes around it
 * say. The data of an int32 array -- three values 12 in a row, a syntax
 * tree's columns -- reads as a header 4 bytes before the first: block_size
 * 12, and the footer found at +8 is 12 too. Marking through such an address
 * (a stack word of the conservative scan) would write the mark into the third
 * value: 12 would become 268. The shipped VM has no object-start table to
 * reject it: an interior address reaches the
 * collector under its own tag, KQVM_TYPE_INTERIOR, which marks nothing, and
 * the exact lookup an untrusted word gets walks the blocks.
 */
static void test_trace_address_inside_an_object_is_not_marked(void) {
    kqvm_mem_t mem;
    assert(kqvm_mem_init(&mem, 65536, 256));
    kqvm_rtti_table_t rtti;
    assert(kqvm_rtti_init(&rtti, 16));

    int32_t columns[16];
    for (size_t i = 0; i < 16; i++) {
        columns[i] = 12;
    }
    size_t block = kqvm_heap_alloc(&mem, KQVM_TYPE_INT32, sizeof(columns));
    memcpy(mem.buf + block, columns, sizeof(columns));

    for (size_t inside = block + 16; inside < block + sizeof(columns); inside += 16) {
        kqvm_type_id_t type;
        assert(!kqvm_heap_resolve_object_type(&mem, inside, &type));
        assert(!kqvm_heap_find_object_type_slow(&mem, inside, &type));
        kqvm_gc_mark_value(&mem, &rtti, KQVM_TYPE_INTERIOR, (uint64_t)inside);
    }
    assert(memcmp(mem.buf + block, columns, sizeof(columns)) == 0);
    assert(!is_marked(&mem, block));

    /* The object itself is still one, and stops being one once freed. */
    kqvm_type_id_t type;
    assert(kqvm_heap_resolve_object_type(&mem, block, &type) && type == KQVM_TYPE_INT32);
    kqvm_gc_mark_value(&mem, &rtti, KQVM_TYPE_ADDRESS, (uint64_t)block);
    assert(is_marked(&mem, block));
    kqvm_heap_free(&mem, block);
    assert(!kqvm_heap_resolve_object_type(&mem, block, &type));

    kqvm_rtti_destroy(&rtti);
    kqvm_mem_destroy(&mem);
}

/* An inline composite -- here the elements of an array of
 * structs -- is scanned in place, never offered to the header test. The
 * bytes of element 1 form a plausible header for element 2 (type_id 1, a
 * block_size of 32, its footer planted in element 2): offered as "maybe a
 * standalone copy", the old marker set a mark bit inside the array's data. */
static void test_trace_inline_composite_is_never_read_as_a_header(void) {
    kqvm_mem_t mem;
    assert(kqvm_mem_init(&mem, 65536, 256));
    kqvm_rtti_table_t rtti;
    assert(kqvm_rtti_init(&rtti, 16));
    kqvm_type_id_t fields[2] = {KQVM_TYPE_INT64, KQVM_TYPE_STRING}; /* 16 bytes inline */
    assert(kqvm_rtti_set_struct(&rtti, STRUCT_TYPE, 0, fields, 2));
    kqvm_rtti_set_array(&rtti, ARRAY_TYPE, STRUCT_TYPE, 3); /* fixed array<STRUCT,3> */
    kqvm_rtti_freeze(&rtti);
    size_t elem_size = kqvm_rtti_array_element_size(&rtti, STRUCT_TYPE);
    assert(elem_size == 16);

    size_t name = alloc_string(&mem, "held by element 0");
    size_t arr = kqvm_heap_alloc(&mem, ARRAY_TYPE, KQVM_ARR_INLINE_HEADER_SIZE + elem_size * 3);
    uint32_t size = 3, capacity = 3;
    uint16_t type_id16 = ARRAY_TYPE;
    memcpy(mem.buf + arr + KQVM_ARR_OFF_SIZE, &size, sizeof(size));
    memcpy(mem.buf + arr + KQVM_ARR_OFF_CAPACITY, &capacity, sizeof(capacity));
    memcpy(mem.buf + arr + KQVM_ARR_OFF_TYPE_ID, &type_id16, sizeof(type_id16));
    mem.buf[arr + KQVM_ARR_OFF_IS_DYNAMIC] = 0;
    mem.buf[arr + KQVM_ARR_OFF_LAYOUT] = KQVM_ARR_LAYOUT_INLINE;
    uint8_t* elems = mem.buf + arr + KQVM_ARR_INLINE_HEADER_SIZE;
    memset(elems, 0, elem_size * 3);
    uint64_t ref = (uint64_t)name;
    memcpy(elems + 8, &ref, 8);               /* element 0 names the string */
    uint32_t fake_type = 1, fake_block = 32, fake_payload = 16;
    memcpy(elems + 16, &fake_type, 4);        /* element 1 reads as a header for element 2... */
    memcpy(elems + 20, &fake_block, 4);
    memcpy(elems + 24, &fake_payload, 4);
    memcpy(elems + 32 + 12, &fake_block, 4);  /* ...with its footer at the end of element 2 */
    uint8_t before[48];
    memcpy(before, elems, 48);

    kqvm_gc_mark_value(&mem, &rtti, ARRAY_TYPE, (uint64_t)arr);
    assert(is_marked(&mem, arr));
    assert(is_marked(&mem, name));
    assert(memcmp(before, elems, 48) == 0); /* no mark bit landed in the elements */

    kqvm_rtti_destroy(&rtti);
    kqvm_mem_destroy(&mem);
}

int main(void) {
    test_trace_address_inside_an_object_is_not_marked();
    test_trace_inline_composite_is_never_read_as_a_header();
    test_trace_struct_with_string_field();
    test_trace_inline_array_of_structs();
    test_trace_indirect_array_protects_element_buffer();
    test_trace_class_inheritance_field_offset();
    test_trace_class_enum_then_reference_field();
    test_trace_class_cycle_terminates();
    test_trace_variant_active_arm_only();
    test_trace_primitive_and_null_are_noops();
    return 0;
}
