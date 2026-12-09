#include <assert.h>
#include <string.h>

#include "kqvm/cpu.h"
#include "kqvm/gc.h"
#include "kqvm/memory.h"
#include "kqvm/rtti.h"

#define STRUCT_TYPE ((kqvm_type_id_t)KQVM_USER_TYPE_ID_START)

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

/* An empty CPU (no frames, no globals, every register zeroed) must
 * scan cleanly with nothing marked and no crash -- the baseline every
 * other test's setup builds on.
 */
static void test_collect_roots_empty_cpu_is_a_noop(void) {
    kqvm_mem_t mem;
    assert(kqvm_mem_init(&mem, 65536, 4096));
    kqvm_rtti_table_t rtti;
    assert(kqvm_rtti_init(&rtti, 16));

    size_t unreachable = alloc_string(&mem, "nobody points at me");

    kqvm_cpu_t cpu;
    kqvm_cpu_init(&cpu, &mem, &rtti);
    cpu.r[KQVM_REG_SP].as.u64 = mem.stack_top; /* empty stack: sp == top */
    cpu.r[KQVM_REG_FP].as.u64 = 0;             /* no frames */

    kqvm_gc_collect_roots(&cpu);

    assert(!is_marked(&mem, unreachable));

    kqvm_rtti_destroy(&rtti);
    kqvm_mem_destroy(&mem);
}

/* A heap reference sitting in an ordinary register must be marked (and
 * transitively traced); FP and SP themselves are addressing state, not
 * Koloq values, and must be skipped even though they hold "address-
 * shaped" numbers.
 */
static void test_collect_roots_marks_register_value(void) {
    kqvm_mem_t mem;
    assert(kqvm_mem_init(&mem, 65536, 4096));
    kqvm_rtti_table_t rtti;
    assert(kqvm_rtti_init(&rtti, 16));

    size_t str = alloc_string(&mem, "reachable via a register");

    kqvm_cpu_t cpu;
    kqvm_cpu_init(&cpu, &mem, &rtti);
    cpu.r[KQVM_REG_SP].as.u64 = mem.stack_top;
    cpu.r[KQVM_REG_FP].as.u64 = 0;
    cpu.r[3].tag = KQVM_TYPE_STRING;
    cpu.r[3].as.u64 = (uint64_t)str;

    kqvm_gc_collect_roots(&cpu);

    assert(is_marked(&mem, str));

    kqvm_rtti_destroy(&rtti);
    kqvm_mem_destroy(&mem);
}

/* What a blocking native's work allocated for it on its own thread waits in
 * pending_wait_native_value from the wake-up until the native runs again: only
 * that field holds it. Unmarked, the first safepoint's compaction slides other
 * objects over it and a pipe read gives "" (tests/vm/lang/programs/354_spawn_pipes_private.kq).
 */
static void test_collect_roots_marks_pending_native_value(void) {
    kqvm_mem_t mem;
    assert(kqvm_mem_init(&mem, 65536, 4096));
    kqvm_rtti_table_t rtti;
    assert(kqvm_rtti_init(&rtti, 16));

    size_t str = alloc_string(&mem, "x\n");

    kqvm_cpu_t cpu;
    kqvm_cpu_init(&cpu, &mem, &rtti);
    cpu.r[KQVM_REG_SP].as.u64 = mem.stack_top;
    cpu.r[KQVM_REG_FP].as.u64 = 0;
    cpu.pending_wait_native_value = kqvm_val_address(KQVM_TYPE_STRING, (uint64_t)str);

    kqvm_gc_collect_roots(&cpu);

    assert(is_marked(&mem, str));

    kqvm_rtti_destroy(&rtti);
    kqvm_mem_destroy(&mem);
}

/* A value of an ENUM is a number, never followed: the frame-register VM's slots keep the
 * enum's own type (`cast r, Ordering`), and the marker took them for references -- LESS,
 * -1, crashed the collector, and a value that fell on an object marked it. Here the
 * number is an object's address: the object stays unmarked.
 */
static void test_collect_roots_does_not_follow_an_enum_value(void) {
    kqvm_mem_t mem;
    assert(kqvm_mem_init(&mem, 65536, 4096));
    kqvm_rtti_table_t rtti;
    assert(kqvm_rtti_init(&rtti, 16));
    const kqvm_type_id_t enum_type = (kqvm_type_id_t)(KQVM_USER_TYPE_ID_START + 1);
    assert(kqvm_rtti_set_enum(&rtti, enum_type, 0));

    size_t str = alloc_string(&mem, "not referenced");

    kqvm_cpu_t cpu;
    kqvm_cpu_init(&cpu, &mem, &rtti);
    cpu.r[KQVM_REG_SP].as.u64 = mem.stack_top;
    cpu.r[KQVM_REG_FP].as.u64 = 0;
    cpu.pending_wait_native_value = kqvm_val_address(enum_type, (uint64_t)str);

    kqvm_gc_collect_roots(&cpu);

    assert(!is_marked(&mem, str));

    kqvm_rtti_destroy(&rtti);
    kqvm_mem_destroy(&mem);
}

/* A reference pushed as a tagged slot (an argument, a temporary) with no
 * frame around it -- the entry's own pushes -- is marked by the walk
 * from the slot's tag, without the conservative fallback.
 */
static void test_collect_roots_marks_tagged_stack_slot(void) {
    kqvm_mem_t mem;
    assert(kqvm_mem_init(&mem, 65536, 4096));
    kqvm_rtti_table_t rtti;
    assert(kqvm_rtti_init(&rtti, 16));

    size_t str = alloc_string(&mem, "reachable via a pushed slot");

    kqvm_cpu_t cpu;
    kqvm_cpu_init(&cpu, &mem, &rtti);
    cpu.r[KQVM_REG_FP].as.u64 = 0; /* no frames */

    kqvm_val_t v = { .tag = KQVM_TYPE_STRING, .as.u64 = (uint64_t)str };
    size_t sp = kqvm_stack_push(&mem, mem.stack_top, v);
    cpu.r[KQVM_REG_SP].as.u64 = sp;

    kqvm_gc_collect_roots(&cpu);

    assert(is_marked(&mem, str));
    assert(mem.gc.stats.stack_walk_fallbacks == 0);

    kqvm_rtti_destroy(&rtti);
    kqvm_mem_destroy(&mem);
}

/* A stack the walk cannot read (here: tag 200, a primitive id no push ever
 * writes -- not NONE: an empty register is pushed in a slot
 * of its own -- where a slot should start) falls
 * back to the conservative
 * windows for that collection -- counted -- which still find a raw word
 * that exactly equals a live object.
 */
static void test_collect_roots_marks_conservative_stack_word(void) {
    kqvm_mem_t mem;
    assert(kqvm_mem_init(&mem, 65536, 4096));
    kqvm_rtti_table_t rtti;
    assert(kqvm_rtti_init(&rtti, 16));

    size_t str = alloc_string(&mem, "reachable only via a raw stack word");

    kqvm_cpu_t cpu;
    kqvm_cpu_init(&cpu, &mem, &rtti);
    cpu.r[KQVM_REG_FP].as.u64 = 0; /* no frames -- isolates the conservative scan */

    uint64_t sp = mem.stack_base + 64;
    cpu.r[KQVM_REG_SP].as.u64 = sp;
    memset(mem.buf + sp, 0, 256);
    uint64_t ref = (uint64_t)str;
    /* Deliberately NOT 8-byte-aligned relative to sp (sp+2), matching a
     * real pushed value's [2-byte tag][value] layout -- proves the scan
     * really does step by 2, not 4/8.
     */
    memcpy(mem.buf + sp + 2, &ref, sizeof(ref));
    uint16_t unreadable = 200; /* no slot size: the walk gives up here */
    memcpy(mem.buf + sp, &unreadable, sizeof(unreadable));

    kqvm_gc_collect_roots(&cpu);

    assert(is_marked(&mem, str));
    assert(mem.gc.stats.stack_walk_fallbacks == 1);

    kqvm_rtti_destroy(&rtti);
    kqvm_mem_destroy(&mem);
}

/* A global (DATA/BSS) holding a heap reference must be marked. */
static void test_collect_roots_marks_global(void) {
    kqvm_mem_t mem;
    assert(kqvm_mem_init(&mem, 65536, 4096));
    /* Globals live at absolute addresses in DATA/BSS, which this
     * heap-only kqvm_mem_init leaves empty -- carve out a tiny fake DATA
     * region by hand at the very front of the buffer, matching what the
     * loader would otherwise set up (data_base=0, heap_base after it).
     * The heap itself must move past it so the "global" bytes aren't
     * mistaken for -- or overwritten by -- a heap allocation.
     */
    mem.data_base = 0;
    mem.data_size = 16;
    mem.heap_base = 16;
    mem.heap_size -= 16; /* keep heap_base+heap_size within the buffer kqvm_mem_init actually allocated */
    /* Hand-laid-out arena: commit the bytes written below directly, as the
     * loader does (kqvm_mem_commit_fixed -- a no-op on POSIX). */
    assert(kqvm_mem_commit_fixed(&mem, 16));

    kqvm_rtti_table_t rtti;
    assert(kqvm_rtti_init(&rtti, 16));
    assert(kqvm_rtti_reserve_globals(&rtti, 1));
    rtti.globals[0].address = 0;
    rtti.globals[0].type_id = KQVM_TYPE_STRING;
    rtti.globals[0].size = 8;

    size_t str = alloc_string(&mem, "reachable via a global");
    uint64_t ref = (uint64_t)str;
    memcpy(mem.buf + 0, &ref, sizeof(ref));

    kqvm_cpu_t cpu;
    kqvm_cpu_init(&cpu, &mem, &rtti);
    cpu.r[KQVM_REG_SP].as.u64 = mem.stack_top;
    cpu.r[KQVM_REG_FP].as.u64 = 0;

    kqvm_gc_collect_roots(&cpu);

    assert(is_marked(&mem, str));

    kqvm_rtti_destroy(&rtti);
    kqvm_mem_destroy(&mem);
}

/* A global that is a by-value struct holds its fields in place: the string
 * its field holds must be marked, and its int32 field, which is no reference,
 * must not be followed even when its bytes are an object's address. */
static void test_collect_roots_scans_a_struct_global_in_place(void) {
    kqvm_mem_t mem;
    assert(kqvm_mem_init(&mem, 65536, 4096));

    kqvm_rtti_table_t rtti;
    assert(kqvm_rtti_init(&rtti, 16));
    kqvm_type_id_t pair = KQVM_USER_TYPE_ID_START; /* struct { n: int32, s: string } */
    kqvm_type_id_t fields[2] = {KQVM_TYPE_INT32, KQVM_TYPE_STRING};
    assert(kqvm_rtti_set_struct(&rtti, pair, 0, fields, 2));
    assert(kqvm_rtti_reserve_globals(&rtti, 1));
    /* a global anywhere outside the heap: the test parks it in the stack region */
    uint64_t g_pair = mem.stack_base + 32;
    rtti.globals[0].address = g_pair;
    rtti.globals[0].type_id = pair;
    rtti.globals[0].size = 12;

    size_t decoy = alloc_string(&mem, "its address is the int32 field's value");
    size_t held = alloc_string(&mem, "held by the struct global's field");
    int32_t n = (int32_t)decoy;
    uint64_t ref = (uint64_t)held;
    memcpy(mem.buf + g_pair, &n, sizeof(n));
    memcpy(mem.buf + g_pair + 4, &ref, sizeof(ref));

    kqvm_cpu_t cpu;
    kqvm_cpu_init(&cpu, &mem, &rtti);
    cpu.r[KQVM_REG_SP].as.u64 = mem.stack_top;
    cpu.r[KQVM_REG_FP].as.u64 = 0;

    kqvm_gc_collect_roots(&cpu);

    assert(is_marked(&mem, held));
    assert(!is_marked(&mem, decoy));

    kqvm_rtti_destroy(&rtti);
    kqvm_mem_destroy(&mem);
}

/* A `future<T>` and a value of an actor class are identifiers, not
 * addresses: a global of either type whose number is an object's address
 * must not mark that object. */
static void test_collect_roots_does_not_follow_an_identifier(void) {
    kqvm_mem_t mem;
    assert(kqvm_mem_init(&mem, 65536, 4096));

    kqvm_rtti_table_t rtti;
    assert(kqvm_rtti_init(&rtti, 16));
    kqvm_type_id_t fut = KQVM_USER_TYPE_ID_START;       /* future<int32> */
    kqvm_type_id_t actor = KQVM_USER_TYPE_ID_START + 1; /* actor class */
    kqvm_type_id_t plain = KQVM_USER_TYPE_ID_START + 2; /* class */
    kqvm_rtti_set_future(&rtti, fut, KQVM_TYPE_INT32);
    assert(kqvm_rtti_set_class(&rtti, actor, 0, NULL, 0, NULL, 0, NULL, 0));
    kqvm_rtti_set_class_kind(&rtti, actor, 1, 0);
    assert(kqvm_rtti_set_class(&rtti, plain, 0, NULL, 0, NULL, 0, NULL, 0));
    assert(kqvm_rtti_reserve_globals(&rtti, 3));

    size_t by_future = alloc_string(&mem, "its address is a future's id");
    size_t by_actor = alloc_string(&mem, "its address is an actor's id");
    size_t by_class = alloc_string(&mem, "held by a reference of a class");
    uint64_t values[3] = {by_future, by_actor, by_class};
    kqvm_type_id_t types[3] = {fut, actor, plain};
    for (int i = 0; i < 3; i++) {
        uint64_t g = mem.stack_base + 32 + (uint64_t)i * 8; /* globals parked in the stack region */
        rtti.globals[i].address = g;
        rtti.globals[i].type_id = types[i];
        rtti.globals[i].size = 8;
        memcpy(mem.buf + g, &values[i], sizeof(uint64_t));
    }

    kqvm_cpu_t cpu;
    kqvm_cpu_init(&cpu, &mem, &rtti);
    cpu.r[KQVM_REG_SP].as.u64 = mem.stack_top;
    cpu.r[KQVM_REG_FP].as.u64 = 0;

    kqvm_gc_collect_roots(&cpu);

    assert(!is_marked(&mem, by_future));
    assert(!is_marked(&mem, by_actor));
    assert(is_marked(&mem, by_class));

    kqvm_rtti_destroy(&rtti);
    kqvm_mem_destroy(&mem);
}

/* A cached vtable (cpu->vtable_cache_addr[]) referenced by NOTHING
 * else -- no register, no stack, no global, no live class instance --
 * must still be marked live. The cache is a root set of its own
 * for exactly this case: without it, the
 * cache would go stale the first time a real collection ran.
 */
static void test_collect_roots_marks_cached_vtable(void) {
    kqvm_mem_t mem;
    assert(kqvm_mem_init(&mem, 65536, 4096));
    kqvm_rtti_table_t rtti;
    assert(kqvm_rtti_init(&rtti, 16));

    size_t vtable = kqvm_heap_alloc(&mem, KQVM_TYPE_ADDRESS, 8);

    kqvm_cpu_t cpu;
    kqvm_cpu_init(&cpu, &mem, &rtti);
    cpu.r[KQVM_REG_SP].as.u64 = mem.stack_top;
    cpu.r[KQVM_REG_FP].as.u64 = 0;
    cpu.vtable_cache_class[0] = STRUCT_TYPE; /* class id is irrelevant here -- only the address matters */
    cpu.vtable_cache_addr[0] = (uint64_t)vtable;
    cpu.vtable_cache_count = 1;

    kqvm_gc_collect_roots(&cpu);

    assert(is_marked(&mem, vtable));

    kqvm_rtti_destroy(&rtti);
    kqvm_mem_destroy(&mem);
}

/* `address` is opaque as a root -- a register or a pushed slot
 * tagged `address` keeps nothing alive -- while OBJREF (VM code's own
 * temporary root) and a typed reference do. Three objects, three roots:
 * only the `address` one is left unmarked. */
static void test_address_root_is_opaque(void) {
    kqvm_mem_t mem;
    assert(kqvm_mem_init(&mem, 65536, 4096));
    kqvm_rtti_table_t rtti;
    assert(kqvm_rtti_init(&rtti, 16));

    size_t by_address = alloc_string(&mem, "held only as an address");
    size_t by_objref = alloc_string(&mem, "held as an objref");
    size_t by_slot = alloc_string(&mem, "pushed as an address");

    kqvm_cpu_t cpu;
    kqvm_cpu_init(&cpu, &mem, &rtti);
    cpu.r[KQVM_REG_FP].as.u64 = 0; /* no frames */
    cpu.r[3].tag = KQVM_TYPE_ADDRESS;
    cpu.r[3].as.u64 = (uint64_t)by_address;
    cpu.r[4].tag = KQVM_TYPE_OBJREF;
    cpu.r[4].as.u64 = (uint64_t)by_objref;
    kqvm_val_t v = { .tag = KQVM_TYPE_ADDRESS, .as.u64 = (uint64_t)by_slot };
    size_t sp = kqvm_stack_push(&mem, mem.stack_top, v);
    cpu.r[KQVM_REG_SP].as.u64 = sp;

    kqvm_gc_collect_roots(&cpu);

    assert(!is_marked(&mem, by_address));
    assert(is_marked(&mem, by_objref));
    assert(!is_marked(&mem, by_slot));
    assert(mem.gc.stats.stack_walk_fallbacks == 0);

    kqvm_rtti_destroy(&rtti);
    kqvm_mem_destroy(&mem);
}

int main(void) {
    test_address_root_is_opaque();
    test_collect_roots_empty_cpu_is_a_noop();
    test_collect_roots_marks_register_value();
    test_collect_roots_marks_pending_native_value();
    test_collect_roots_does_not_follow_an_enum_value();
    test_collect_roots_marks_tagged_stack_slot();
    test_collect_roots_marks_conservative_stack_word();
    test_collect_roots_marks_global();
    test_collect_roots_scans_a_struct_global_in_place();
    test_collect_roots_does_not_follow_an_identifier();
    test_collect_roots_marks_cached_vtable();
    return 0;
}
