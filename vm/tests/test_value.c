#include <assert.h>
#include <string.h>

#include "kqvm/memory.h"
#include "kqvm/types.h"

static void test_primitive_sizes(void) {
    assert(kqvm_primitive_size(KQVM_TYPE_INT8) == 1);
    assert(kqvm_primitive_size(KQVM_TYPE_INT32) == 4);
    assert(kqvm_primitive_size(KQVM_TYPE_INT64) == 8);
    assert(kqvm_primitive_size(KQVM_TYPE_FLOAT64) == 8);
    assert(kqvm_primitive_size(KQVM_TYPE_BOOL) == 1);
    assert(kqvm_primitive_size(KQVM_TYPE_STR_VALUE) == 0);
}

/* A user/composite type id (>= KQVM_USER_TYPE_ID_START, e.g. an array's
 * own type) is a reference type whose root type is ADDRESS -- 8 bytes on
 * the wire (doc/format/rtti.md section 5.3). Found missing via a real
 * nxc-compiled program: an array-typed local variable's declared type id
 * fell into kqvm_primitive_size/kqvm_val_decode's unhandled default case,
 * silently reading/writing ZERO bytes instead of the 8-byte heap
 * address, corrupting every array (or other composite-typed) local.
 */
static void test_composite_type_id_is_address_width(void) {
    assert(kqvm_primitive_size((kqvm_type_id_t)KQVM_USER_TYPE_ID_START) == 8);
    assert(kqvm_primitive_size((kqvm_type_id_t)(KQVM_USER_TYPE_ID_START + 42)) == 8);

    uint8_t buf[8];
    kqvm_val_t v = kqvm_val_address((kqvm_type_id_t)KQVM_USER_TYPE_ID_START, 0x1234ULL);
    kqvm_val_encode(v, buf);
    kqvm_val_t back = kqvm_val_decode((kqvm_type_id_t)KQVM_USER_TYPE_ID_START, buf);
    assert(back.tag == (kqvm_type_id_t)KQVM_USER_TYPE_ID_START);
    assert(back.as.u64 == 0x1234ULL);
}

static void test_slot_sizes_match_reference_packing(void) {
    /* the tag (KQVM_SLOT_TAG_BYTES) + value, rounded up to 4 bytes -- the stack
     * packing: an address and an int64 are both stored as 12-byte stack slots
     * (4-byte type tag + 8-byte ADDRESS/INT64).
     */
    assert(KQVM_SLOT_TAG_BYTES == 4);
    assert(kqvm_primitive_slot_size(KQVM_TYPE_INT8) == 8);   /* 4+1 -> 8 */
    assert(kqvm_primitive_slot_size(KQVM_TYPE_INT16) == 8);  /* 4+2 -> 8 */
    assert(kqvm_primitive_slot_size(KQVM_TYPE_BOOL) == 8);   /* 4+1 -> 8 */
    assert(kqvm_primitive_slot_size(KQVM_TYPE_INT32) == 8);  /* 4+4 -> 8 */
    assert(kqvm_primitive_slot_size(KQVM_TYPE_INT64) == 12); /* 4+8 -> 12 */
    assert(kqvm_primitive_slot_size(KQVM_TYPE_ADDRESS) == 12);
    assert(kqvm_primitive_slot_size(KQVM_TYPE_FLOAT64) == 12);
}

/* A slot keeps a type id past 16 bits whole: a tag is 4 bytes. */
static void test_a_slot_keeps_a_32_bit_tag(void) {
    uint8_t buf[16];
    kqvm_val_t v;
    v.tag = (kqvm_type_id_t)(KQVM_USER_TYPE_ID_START + 80000u);
    v.as.u64 = 0x1122334455667788ULL;
    kqvm_slot_encode(buf, v);
    assert(kqvm_slot_tag(buf) == v.tag);
    kqvm_val_t back = kqvm_slot_decode(buf);
    assert(back.tag == v.tag);
    assert(back.as.u64 == v.as.u64);
    kqvm_val_t i8 = kqvm_val_i64(KQVM_TYPE_INT8, -3);
    kqvm_slot_encode(buf, i8);
    back = kqvm_slot_decode(buf);
    assert(back.tag == KQVM_TYPE_INT8 && back.as.i64 == -3);
}

/* A register never written (tag NONE) is saved and restored like any other,
 * around a call made while a result register is reserved and not yet assigned
 * (`if a < 0 or not m.contains(a)`). Its slot is the tag alone, 4 bytes like any
 * other: sized 0, the push wrote its tag over the slot above and the
 * pops that followed all read that slot again, so the saved registers came
 * back empty (a loop counter no longer an integer: fault at its increment).
 */
static void test_an_empty_register_has_a_slot_of_its_own(void) {
    assert(kqvm_primitive_slot_size(KQVM_TYPE_NONE) == 4);

    uint8_t buf[64];
    memset(buf, 0xAA, sizeof(buf));
    kqvm_mem_t mem;
    memset(&mem, 0, sizeof(mem));
    mem.buf = buf;

    size_t sp = sizeof(buf);
    sp = kqvm_stack_push(&mem, sp, kqvm_val_i64(KQVM_TYPE_INT64, 7));
    sp = kqvm_stack_push(&mem, sp, kqvm_val_none());
    assert(sp == sizeof(buf) - 16);
    assert(kqvm_slot_tag(buf + sp) == KQVM_TYPE_NONE); /* the tag alone, no register bytes */

    kqvm_val_t empty = kqvm_stack_pop(&mem, &sp);
    assert(empty.tag == KQVM_TYPE_NONE);
    kqvm_val_t counter = kqvm_stack_pop(&mem, &sp);
    assert(counter.tag == KQVM_TYPE_INT64);
    assert(counter.as.i64 == 7);
    assert(sp == sizeof(buf));
}

static void test_slot_encode_decode_roundtrip_negative(void) {
    uint8_t buf[16];
    kqvm_val_t v = kqvm_val_i64(KQVM_TYPE_INT32, -12345);
    kqvm_slot_encode(buf, v);
    kqvm_val_t back = kqvm_slot_decode(buf);
    assert(back.tag == KQVM_TYPE_INT32);
    assert(back.as.i64 == -12345);
}

static void test_slot_encode_decode_roundtrip_unsigned(void) {
    uint8_t buf[16];
    kqvm_val_t v = kqvm_val_u64(KQVM_TYPE_UINT64, 0xFFFFFFFFFFFFFFFFULL);
    kqvm_slot_encode(buf, v);
    kqvm_val_t back = kqvm_slot_decode(buf);
    assert(back.tag == KQVM_TYPE_UINT64);
    assert(back.as.u64 == 0xFFFFFFFFFFFFFFFFULL);
}

/* Every tag whose value is an address or an identifier comes back whole
 * from a slot: a register saved by `push` and restored by `pop` keeps its
 * value. KQVM_TYPE_INTERIOR had no case in kqvm_val_decode and came back 0. */
static void test_slot_encode_decode_roundtrip_address_tags(void) {
    static const kqvm_type_id_t tags[] = {KQVM_TYPE_STRING, KQVM_TYPE_ADDRESS, KQVM_TYPE_INTERIOR,
                                         KQVM_TYPE_OBJREF, KQVM_TYPE_ACTOR_REF, KQVM_TYPE_FUTURE};
    for (size_t i = 0; i < sizeof(tags) / sizeof(tags[0]); i++) {
        uint8_t buf[16];
        kqvm_val_t v = kqvm_val_address(tags[i], 0x0000123456789ABCULL);
        kqvm_slot_encode(buf, v);
        kqvm_val_t back = kqvm_slot_decode(buf);
        assert(back.tag == tags[i]);
        assert(back.as.u64 == 0x0000123456789ABCULL);
    }
}

static void test_slot_encode_decode_roundtrip_float(void) {
    uint8_t buf[16];
    kqvm_val_t v = kqvm_val_f32(-3.5f);
    kqvm_slot_encode(buf, v);
    kqvm_val_t back = kqvm_slot_decode(buf);
    assert(back.tag == KQVM_TYPE_FLOAT32);
    assert(back.as.f32 == -3.5f);
}

static void test_heap_bump_alloc(void) {
    kqvm_mem_t mem;
    assert(kqvm_mem_init(&mem, 256, 256));

    size_t a = kqvm_heap_alloc(&mem, 0x100, 16);
    assert(a != 0);
    size_t b = kqvm_heap_alloc(&mem, 0x101, 16);
    assert(b != 0);
    assert(b > a);

    kqvm_obj_header_t* ha = kqvm_heap_header(&mem, a);
    assert(ha->type_id == 0x100);

    kqvm_mem_destroy(&mem);
}

/* Freeing an exact-fit block puts it on the free list; the next alloc
 * of the same size reuses that exact address (first-fit, no split since
 * there's no leftover slack) instead of bump-extending further.
 */
static void test_heap_free_exact_reuse(void) {
    kqvm_mem_t mem;
    assert(kqvm_mem_init(&mem, 4096, 256));

    size_t a = kqvm_heap_alloc(&mem, 0x10, 16);
    size_t b = kqvm_heap_alloc(&mem, 0x11, 16);
    size_t high_water_before_free = mem.heap_used;

    kqvm_heap_free(&mem, a);
    size_t c = kqvm_heap_alloc(&mem, 0x12, 16);

    assert(c == a); /* reused a's freed block, not a fresh bump-extend */
    assert(mem.heap_used == high_water_before_free); /* no growth needed */
    assert(kqvm_heap_header(&mem, c)->type_id == 0x12);
    assert(kqvm_heap_header(&mem, b)->type_id == 0x11); /* b untouched */

    kqvm_mem_destroy(&mem);
}

/* Freeing a block whose immediately FOLLOWING neighbor is already free
 * merges them into one bigger free block in place (no free-list growth).
 */
static void test_heap_free_coalesces_forward(void) {
    kqvm_mem_t mem;
    assert(kqvm_mem_init(&mem, 4096, 256));

    size_t a = kqvm_heap_alloc(&mem, 0x10, 16);
    size_t b = kqvm_heap_alloc(&mem, 0x11, 16);
    size_t c = kqvm_heap_alloc(&mem, 0x12, 16);
    (void)a;

    kqvm_heap_free(&mem, c); /* c has no next neighbor (it's the last block) */
    kqvm_heap_free(&mem, b); /* b's next neighbor (c) is free -> merge forward */

    /* The merged block should be big enough for a payload that needs
     * both b's and c's original capacity combined (2 * 16-byte blocks'
     * worth, each block == header+16+footer rounded up).
     */
    size_t big = kqvm_heap_alloc(&mem, 0x13, 48);
    assert(big == b); /* reused the merged block's address */

    kqvm_mem_destroy(&mem);
}

/* Freeing a block whose immediately PRECEDING neighbor is already free
 * merges them via the boundary-tag footer (backward coalescing).
 */
static void test_heap_free_coalesces_backward(void) {
    kqvm_mem_t mem;
    assert(kqvm_mem_init(&mem, 4096, 256));

    size_t a = kqvm_heap_alloc(&mem, 0x10, 16);
    size_t b = kqvm_heap_alloc(&mem, 0x11, 16);
    kqvm_heap_alloc(&mem, 0x12, 16); /* c: keeps b from being the last block */

    kqvm_heap_free(&mem, a); /* a has no prev neighbor -- just freed alone */
    kqvm_heap_free(&mem, b); /* b's prev neighbor (a) is free -> merge backward */

    size_t big = kqvm_heap_alloc(&mem, 0x13, 48);
    assert(big == a); /* reused the merged block, starting at a's old address */

    kqvm_mem_destroy(&mem);
}

/* A free block bigger than what's needed gets split: the allocated
 * portion is handed back, and the leftover remainder becomes its own
 * free block available for a subsequent smaller allocation.
 */
static void test_heap_free_block_splits_on_reuse(void) {
    kqvm_mem_t mem;
    assert(kqvm_mem_init(&mem, 4096, 256));

    size_t big = kqvm_heap_alloc(&mem, 0x10, 200);
    kqvm_heap_alloc(&mem, 0x11, 16); /* keeps `big` from being the last block */
    kqvm_heap_free(&mem, big);

    size_t small = kqvm_heap_alloc(&mem, 0x12, 16);
    assert(small == big); /* took the front of the split block */

    /* The split remainder should itself be allocatable, immediately
     * after `small`'s block.
     */
    size_t remainder = kqvm_heap_alloc(&mem, 0x13, 16);
    assert(remainder > small);
    assert(kqvm_heap_header(&mem, remainder)->type_id == 0x13);

    kqvm_mem_destroy(&mem);
}

/* kqvm_heap_try_grow absorbs an immediately-following free neighbor to
 * enlarge a live block IN PLACE (same returned address), and reports
 * failure (no changes made) when there's no usable neighbor to absorb.
 */
static void test_heap_try_grow(void) {
    kqvm_mem_t mem;
    assert(kqvm_mem_init(&mem, 4096, 256));

    size_t a = kqvm_heap_alloc(&mem, 0x10, 16);
    size_t b = kqvm_heap_alloc(&mem, 0x11, 16);
    kqvm_heap_free(&mem, b);

    assert(kqvm_heap_try_grow(&mem, a, 40));
    assert(kqvm_heap_header(&mem, a)->payload_size == 40);
    assert(kqvm_heap_header(&mem, a)->type_id == 0x10); /* still the same object */

    /* Nothing free left to absorb now -- must fail cleanly. */
    assert(!kqvm_heap_try_grow(&mem, a, 1000));
    assert(kqvm_heap_header(&mem, a)->payload_size == 40); /* unchanged on failure */

    kqvm_mem_destroy(&mem);
}

/* kqvm_heap_alloc/free/try_grow must drive the embedded kqvm_gc_t's stats
 * (gc.c's own unit tests cover the hook LOGIC in isolation; this checks
 * the allocator actually CALLS them).
 */
static void test_heap_alloc_drives_gc_stats(void) {
    kqvm_mem_t mem;
    assert(kqvm_mem_init(&mem, 4096, 256));

    size_t a = kqvm_heap_alloc(&mem, 0x10, 16);
    size_t b = kqvm_heap_alloc(&mem, 0x11, 16);
    assert(mem.gc.stats.allocation_count == 2);
    assert(mem.gc.stats.objects_young == 2);
    assert(mem.gc.stats.total_allocated == 32);

    kqvm_heap_free(&mem, a);
    assert(mem.gc.stats.objects_young == 1);
    assert(mem.gc.stats.total_freed == 16);

    kqvm_heap_free(&mem, b); /* frees the last block -- nothing to absorb */
    size_t c = kqvm_heap_alloc(&mem, 0x12, 16);
    assert(kqvm_heap_try_grow(&mem, c, 40)); /* absorbs the merged a+b free span */
    assert(mem.gc.stats.total_allocated == 32 + 16 + 24); /* a + b + (40-16 grown) */

    kqvm_mem_destroy(&mem);
}

int main(void) {
    test_primitive_sizes();
    test_composite_type_id_is_address_width();
    test_slot_sizes_match_reference_packing();
    test_a_slot_keeps_a_32_bit_tag();
    test_an_empty_register_has_a_slot_of_its_own();
    test_slot_encode_decode_roundtrip_negative();
    test_slot_encode_decode_roundtrip_unsigned();
    test_slot_encode_decode_roundtrip_address_tags();
    test_slot_encode_decode_roundtrip_float();
    test_heap_bump_alloc();
    test_heap_free_exact_reuse();
    test_heap_free_coalesces_forward();
    test_heap_free_coalesces_backward();
    test_heap_free_block_splits_on_reuse();
    test_heap_try_grow();
    test_heap_alloc_drives_gc_stats();
    return 0;
}
