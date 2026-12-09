/* Heap compaction: PLAN -- which blocks move where, which are pinned,
 * nothing written to the heap -- PATCH, MOVE and the whole compaction. */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "kqvm/compact.h"
#include "kqvm/dynlib.h"
#include "kqvm/pal.h"
#include "kqvm/map_layout.h"
#include "kqvm/cpu.h"
#include "kqvm/memory.h"
#include "kqvm/rtti.h"

#define HDR ((uint64_t)sizeof(kqvm_obj_header_t))

static size_t alloc_string(kqvm_mem_t* mem, const char* s) {
    uint32_t len = (uint32_t)strlen(s);
    size_t p = kqvm_heap_alloc(mem, KQVM_TYPE_STR_VALUE, 4 + len);
    assert(p != 0);
    memcpy(mem->buf + p, &len, sizeof(len));
    memcpy(mem->buf + p + 4, s, len);
    return p;
}

static int string_is(kqvm_mem_t* mem, uint64_t addr, const char* want);
static int heap_consistent(kqvm_mem_t* mem);
static void compact_all(kqvm_cpu_t* cpu, kqvm_compact_plan_t* plan);

static uint32_t block_of(kqvm_mem_t* mem, size_t payload) {
    return kqvm_heap_header(mem, payload)->block_size;
}

static void init_isolated_cpu(kqvm_cpu_t* cpu, kqvm_mem_t* mem, const kqvm_rtti_table_t* rtti) {
    kqvm_cpu_init(cpu, mem, rtti);
    cpu->r[KQVM_REG_SP].as.u64 = mem->stack_top; /* empty operand stack */
    cpu->r[KQVM_REG_FP].as.u64 = 0;
}

/* Five objects, the 2nd and 4th freed: A | free | C | free | E. */
typedef struct {
    size_t a, b, c, d, e;
} five_t;

static five_t five_with_holes(kqvm_mem_t* mem) {
    five_t f;
    f.a = alloc_string(mem, "aaaaaaaa");
    f.b = alloc_string(mem, "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb");
    f.c = alloc_string(mem, "cccccccccccc");
    f.d = alloc_string(mem, "dddddddddddddddddddddddd");
    f.e = alloc_string(mem, "eeee");
    kqvm_heap_free(mem, f.b);
    kqvm_heap_free(mem, f.d);
    return f;
}

/* A heap with no hole plans no move, and PLAN writes nothing. */
static void test_packed_heap_plans_no_move(void) {
    kqvm_mem_t mem;
    assert(kqvm_mem_init(&mem, 65536, 4096));
    alloc_string(&mem, "one");
    alloc_string(&mem, "two, a bit longer");
    alloc_string(&mem, "three");
    uint8_t before[1024];
    memcpy(before, mem.buf + mem.heap_base, mem.heap_used);

    kqvm_compact_plan_t plan;
    kqvm_compact_plan_init(&plan);
    assert(kqvm_compact_plan_collect(&mem, &plan));
    kqvm_compact_plan_layout(&mem, &plan);

    assert(plan.count == 3);
    assert(plan.moved == 0 && plan.bytes_moved == 0);
    assert(plan.new_heap_used == mem.heap_used);
    for (size_t i = 0; i < plan.count; i++) {
        assert(plan.entries[i].new_header == plan.entries[i].old_header);
    }
    assert(memcmp(before, mem.buf + mem.heap_base, mem.heap_used) == 0);

    kqvm_compact_plan_free(&plan);
    kqvm_mem_destroy(&mem);
}

/* Movable blocks slide down, packed, in address order; free blocks drop
 * out of the plan; interior addresses translate with their block. */
static void test_holes_slide_down(void) {
    kqvm_mem_t mem;
    assert(kqvm_mem_init(&mem, 65536, 4096));
    five_t f = five_with_holes(&mem);
    uint32_t sa = block_of(&mem, f.a), sc = block_of(&mem, f.c), se = block_of(&mem, f.e);

    kqvm_compact_plan_t plan;
    kqvm_compact_plan_init(&plan);
    assert(kqvm_compact_plan_collect(&mem, &plan));
    assert(plan.count == 3);
    kqvm_compact_plan_layout(&mem, &plan);

    /* A is already at the bottom; C lands where B was; E right after C. */
    assert(kqvm_compact_translate(&plan, f.a) == f.a);
    assert(kqvm_compact_translate(&plan, f.c) == f.b);
    assert(kqvm_compact_translate(&plan, f.e) == f.b + sc);
    assert(kqvm_compact_translate(&plan, f.c + 7) == f.b + 7); /* interior */
    assert(plan.moved == 2);
    assert(plan.bytes_moved == (size_t)sc + se);
    assert(plan.new_heap_used == (size_t)sa + sc + se);

    /* An address in no live block translates to itself. */
    assert(kqvm_compact_translate(&plan, f.d) == f.d);
    assert(kqvm_compact_plan_find(&plan, f.d) == NULL);

    kqvm_compact_plan_free(&plan);
    kqvm_mem_destroy(&mem);
}

/* A pinned block stays, the gap in front of it stays free, and the blocks
 * after it pack behind it. Pinned through an interior address. */
static void test_pinned_block_stays(void) {
    kqvm_mem_t mem;
    assert(kqvm_mem_init(&mem, 65536, 4096));
    five_t f = five_with_holes(&mem);
    uint32_t sc = block_of(&mem, f.c), se = block_of(&mem, f.e);

    kqvm_compact_plan_t plan;
    kqvm_compact_plan_init(&plan);
    assert(kqvm_compact_plan_collect(&mem, &plan));
    assert(kqvm_compact_pin_address(&plan, f.c + 3));
    assert(kqvm_compact_pin_address(&plan, f.c)); /* twice: counted once */
    assert(!kqvm_compact_pin_address(&plan, f.b)); /* a free block pins nothing */
    kqvm_compact_plan_layout(&mem, &plan);

    assert(plan.pinned == 1);
    assert(kqvm_compact_translate(&plan, f.c) == f.c);
    assert(kqvm_compact_translate(&plan, f.e) == f.c - HDR + sc + HDR);
    assert(plan.moved == 1 && plan.bytes_moved == se);
    assert(plan.new_heap_used == (size_t)(f.c - HDR - mem.heap_base) + sc + se);

    kqvm_compact_plan_free(&plan);
    kqvm_mem_destroy(&mem);
}

/* The roots are rewritten, not pinned. A string register, an
 * `address` register pointing inside an object, a
 * pushed slot and the vtable cache all follow their block; an integer
 * register equal to an address is an integer and neither pins nor moves
 * anything; nothing is pinned, everything slides into the hole. */
static void test_roots_are_rewritten(void) {
    kqvm_mem_t mem;
    assert(kqvm_mem_init(&mem, 65536, 4096));
    kqvm_rtti_table_t rtti;
    assert(kqvm_rtti_init(&rtti, 16));
    size_t lead = alloc_string(&mem, "lead, freed below to open a hole");
    size_t in_reg = alloc_string(&mem, "held in a string register");
    size_t on_stack = alloc_string(&mem, "held on the stack");
    size_t in_cache = alloc_string(&mem, "held by the vtable cache");
    size_t as_int = alloc_string(&mem, "named by an integer only");
    kqvm_heap_free(&mem, lead);
    uint32_t lead_block = block_of(&mem, lead);

    kqvm_cpu_t cpu;
    init_isolated_cpu(&cpu, &mem, &rtti);
    cpu.r[5].tag = KQVM_TYPE_STRING;
    cpu.r[5].as.u64 = in_reg;
    cpu.r[6].tag = KQVM_TYPE_ADDRESS; /* interior: 5 bytes into in_reg's payload */
    cpu.r[6].as.u64 = in_reg + 5;
    cpu.r[7].tag = KQVM_TYPE_INT64;
    cpu.r[7].as.u64 = as_int;
    kqvm_val_t pushed = { .tag = KQVM_TYPE_STRING, .as.u64 = (uint64_t)on_stack };
    size_t sp = kqvm_stack_push(&mem, mem.stack_top, pushed);
    cpu.r[KQVM_REG_SP].as.u64 = sp;
    cpu.vtable_cache_addr[0] = in_cache;
    cpu.vtable_cache_count = 1;

    kqvm_compact_plan_t plan;
    kqvm_compact_plan_init(&plan);
    assert(kqvm_compact_plan_collect(&mem, &plan));
    kqvm_compact_pin_roots(&cpu, &plan);
    assert(plan.pinned == 0);
    assert(!plan.stack_walk_failed);
    kqvm_compact_plan_layout(&mem, &plan);
    assert(plan.moved == 4); /* everything behind the hole slides down */
    assert(kqvm_compact_translate(&plan, in_reg) == in_reg - lead_block);

    kqvm_compact_patch_roots(&cpu, &plan);
    assert(cpu.r[5].as.u64 == in_reg - lead_block);
    assert(cpu.r[6].as.u64 == in_reg - lead_block + 5);
    assert(cpu.r[7].as.u64 == as_int); /* an integer */
    assert(kqvm_slot_decode(mem.buf + sp).as.u64 == on_stack - lead_block);
    assert(cpu.vtable_cache_addr[0] == in_cache - lead_block);
    assert(plan.rewritten == 4);

    kqvm_compact_move(&mem, &plan);
    assert(string_is(&mem, cpu.r[5].as.u64, "held in a string register"));
    assert(string_is(&mem, kqvm_slot_decode(mem.buf + sp).as.u64, "held on the stack"));
    assert(string_is(&mem, cpu.vtable_cache_addr[0], "held by the vtable cache"));
    assert(heap_consistent(&mem));

    kqvm_rtti_destroy(&rtti);
    kqvm_mem_destroy(&mem);
    kqvm_compact_plan_free(&plan);
}

/* The globals are the root heap's. In an actor's heap a global
 * word that happens to fall into a block neither pins it nor is rewritten
 * when the block moves. */
static void test_globals_are_left_alone_by_an_actor(void) {
    uint8_t gbytes[64];
    memset(gbytes, 0, sizeof(gbytes));
    kqvm_globals_t globals;
    memset(&globals, 0, sizeof(globals));
    globals.buf = gbytes;
    globals.data_size = sizeof(gbytes);
    globals.total_size = sizeof(gbytes);

    kqvm_mem_t mem;
    assert(kqvm_mem_init_shared(&mem, &globals, 65536, 4096));
    kqvm_rtti_table_t rtti;
    assert(kqvm_rtti_init(&rtti, 16));
    size_t lead = alloc_string(&mem, "lead, freed below to open a hole");
    size_t named = alloc_string(&mem, "named by a global word");
    kqvm_heap_free(&mem, lead);
    uint64_t word = named;
    memcpy(gbytes + 13, &word, sizeof(word));

    kqvm_cpu_t cpu;
    init_isolated_cpu(&cpu, &mem, &rtti);

    kqvm_compact_plan_t plan;
    kqvm_compact_plan_init(&plan);
    assert(kqvm_compact_plan_collect(&mem, &plan));
    kqvm_compact_pin_roots(&cpu, &plan);
    assert(plan.pinned == 0);
    kqvm_compact_plan_layout(&mem, &plan);
    assert(plan.moved == 1);
    kqvm_compact_patch_roots(&cpu, &plan);
    memcpy(&word, gbytes + 13, sizeof(word));
    assert(word == named); /* not the actor's to rewrite */

    kqvm_compact_plan_free(&plan);
    kqvm_rtti_destroy(&rtti);
    kqvm_mem_destroy(&mem);
}

/* The root rewrites a reference-typed global by the RTTI globals table,
 * and walks a struct global's reference field in place. */
static void test_root_rewrites_its_typed_globals(void) {
    kqvm_mem_t mem;
    assert(kqvm_mem_init(&mem, 65536, 4096));
    kqvm_rtti_table_t rtti;
    assert(kqvm_rtti_init(&rtti, 16));
    kqvm_type_id_t pair = KQVM_USER_TYPE_ID_START; /* struct { n: int32, s: string } */
    kqvm_type_id_t fields[2] = { KQVM_TYPE_INT32, KQVM_TYPE_STRING };
    assert(kqvm_rtti_set_struct(&rtti, pair, 0, fields, 2));
    assert(kqvm_rtti_reserve_globals(&rtti, 2));

    size_t lead = alloc_string(&mem, "lead, freed below to open a hole");
    size_t by_string = alloc_string(&mem, "held by a string global");
    size_t by_field = alloc_string(&mem, "held by a struct global's field");
    kqvm_heap_free(&mem, lead);
    uint32_t lead_block = block_of(&mem, lead);

    /* globals anywhere outside the heap: the test parks them in the stack region */
    uint64_t g_string = mem.stack_base + 16;
    uint64_t g_pair = mem.stack_base + 32;
    uint64_t ref = by_string;
    memcpy(mem.buf + g_string, &ref, sizeof(ref));
    int32_t n = 7;
    memcpy(mem.buf + g_pair, &n, sizeof(n));
    ref = by_field;
    memcpy(mem.buf + g_pair + 4, &ref, sizeof(ref));
    rtti.globals[0].address = g_string;
    rtti.globals[0].type_id = KQVM_TYPE_STRING;
    rtti.globals[0].size = 8;
    rtti.globals[1].address = g_pair;
    rtti.globals[1].type_id = pair;
    rtti.globals[1].size = 12;

    kqvm_cpu_t cpu;
    init_isolated_cpu(&cpu, &mem, &rtti);
    cpu.r[KQVM_REG_SP].as.u64 = mem.stack_top; /* nothing on the stack: the globals live below SP's reach */

    kqvm_compact_plan_t plan;
    kqvm_compact_plan_init(&plan);
    assert(kqvm_compact_plan_collect(&mem, &plan));
    kqvm_compact_pin_roots(&cpu, &plan);
    assert(plan.pinned == 0);
    kqvm_compact_plan_layout(&mem, &plan);
    assert(plan.moved == 2);
    kqvm_compact_patch_roots(&cpu, &plan);
    memcpy(&ref, mem.buf + g_string, sizeof(ref));
    assert(ref == by_string - lead_block);
    memcpy(&ref, mem.buf + g_pair + 4, sizeof(ref));
    assert(ref == by_field - lead_block);
    memcpy(&n, mem.buf + g_pair, sizeof(n));
    assert(n == 7);
    assert(plan.rewritten == 2);

    kqvm_compact_plan_free(&plan);
    kqvm_rtti_destroy(&rtti);
    kqvm_mem_destroy(&mem);
}

/* A function value is the handle of its funcobj record `{env, code}`: a
 * field typed with the FUNCTION type and a register tagged with the
 * record's `pointer<tuple>` (what ALLOC leaves; the record is
 * an ordinary tuple, no name rule) are both rewritten, the
 * record moves like any block, and its code word -- a code address, far
 * beyond the heap -- is left alone. */
static void test_reference_tuple_handles_are_rewritten(void) {
    kqvm_mem_t mem;
    assert(kqvm_mem_init(&mem, 65536, 4096));
    kqvm_rtti_table_t rtti;
    assert(kqvm_rtti_init(&rtti, 16));
    rtti.strings = (char**)pal_alloc(sizeof(char*));
    rtti.strings[0] = (char*)pal_alloc(16);
    strcpy(rtti.strings[0], "__nx_funcobj");
    rtti.string_count = 1;
    kqvm_type_id_t funcobj = KQVM_USER_TYPE_ID_START;
    kqvm_type_id_t owner = KQVM_USER_TYPE_ID_START + 1;
    kqvm_type_id_t words[2] = {KQVM_TYPE_ADDRESS, KQVM_TYPE_INT64};
    assert(kqvm_rtti_set_tuple(&rtti, funcobj, 0, words, 2));
    assert(kqvm_rtti_is_value_composite(&rtti, funcobj)); /* an ordinary tuple */
    kqvm_type_id_t funcobj_ptr = KQVM_USER_TYPE_ID_START + 3;
    kqvm_rtti_set_pointer(&rtti, funcobj_ptr, funcobj);
    kqvm_type_id_t fn_type = KQVM_USER_TYPE_ID_START + 2; /* `fn(int32) -> int32`: what a fn slot is typed with */
    assert(kqvm_rtti_set_function(&rtti, fn_type, 0));
    kqvm_type_id_t fields[1] = {fn_type};
    assert(kqvm_rtti_set_class(&rtti, owner, 0, NULL, 0, fields, 1, NULL, 0));

    size_t lead = alloc_string(&mem, "lead, freed below to open a hole");
    size_t record = kqvm_heap_alloc(&mem, funcobj, 16);
    uint64_t zero = 0, code = KQVM_CODE_MAIN_ADDR(0x30AE);
    memcpy(mem.buf + record, &zero, 8);
    memcpy(mem.buf + record + 8, &code, 8);
    size_t holder = kqvm_heap_alloc(&mem, owner, 16);
    memcpy(mem.buf + holder, &zero, 8); /* no vtable */
    uint64_t ref = record;
    memcpy(mem.buf + holder + 8, &ref, 8);
    kqvm_heap_free(&mem, lead);
    uint32_t lead_block = block_of(&mem, lead);

    kqvm_cpu_t cpu;
    init_isolated_cpu(&cpu, &mem, &rtti);
    cpu.r[3].tag = funcobj_ptr;
    cpu.r[3].as.u64 = record;

    kqvm_compact_plan_t plan;
    compact_all(&cpu, &plan);
    assert(plan.pinned == 0);
    assert(cpu.r[3].as.u64 == record - lead_block);
    uint64_t now_holder = holder - lead_block;
    memcpy(&ref, mem.buf + now_holder + 8, 8);
    assert(ref == record - lead_block);
    memcpy(&code, mem.buf + ref + 8, 8);
    assert(code == KQVM_CODE_MAIN_ADDR(0x30AE)); /* a code address: not a heap address, untouched */
    assert(heap_consistent(&mem));

    kqvm_compact_plan_free(&plan);
    kqvm_rtti_destroy(&rtti);
    kqvm_mem_destroy(&mem);
}

/* A compaction entered from inside an instruction (alloc_may_compact
 * raised, the heap exhausted) pins what the instruction may hold in C:
 * every register, whatever its tag, and every value of the innermost
 * frame. An outer frame's value and a global are rewritten as usual. */
static void test_in_instruction_compaction_pins_the_live_frame(void) {
    kqvm_mem_t mem;
    assert(kqvm_mem_init(&mem, 65536, 4096));
    kqvm_rtti_table_t rtti;
    assert(kqvm_rtti_init(&rtti, 16));
    assert(kqvm_rtti_reserve_globals(&rtti, 1));
    size_t lead = alloc_string(&mem, "lead, freed below to open a hole");
    size_t outer = alloc_string(&mem, "held by the caller's frame");
    size_t in_global = alloc_string(&mem, "held by a global");
    size_t in_reg = alloc_string(&mem, "held in a register, copied to a C local"); /* pinned: the two last */
    size_t in_frame = alloc_string(&mem, "an argument of the running native");
    kqvm_heap_free(&mem, lead);
    uint32_t lead_block = block_of(&mem, lead);

    kqvm_cpu_t cpu;
    init_isolated_cpu(&cpu, &mem, &rtti);
    cpu.r[4].tag = KQVM_TYPE_INT64; /* the tag does not matter on this path */
    cpu.r[4].as.u64 = in_reg;
    /* the outermost frame: its control slots end the stack; `outer` sits in
     * its region, and `in_frame` is pushed below its FP as a native's argument */
    kqvm_val_t v = { .tag = KQVM_TYPE_STRING, .as.u64 = (uint64_t)outer };
    size_t sp = kqvm_stack_push(&mem, mem.stack_top, v);
    uint64_t outer_slot = sp;
    kqvm_val_t saved_fp = { .tag = KQVM_TYPE_ADDRESS, .as.u64 = 0 };
    kqvm_val_t return_addr = { .tag = KQVM_TYPE_INT64, .as.i64 = 0 };
    sp = kqvm_stack_push(&mem, sp, return_addr);
    sp = kqvm_stack_push(&mem, sp, saved_fp);
    uint64_t fp = sp;
    v.as.u64 = (uint64_t)in_frame;
    sp = kqvm_stack_push(&mem, sp, v);
    uint64_t frame_slot = sp;
    cpu.r[KQVM_REG_SP].as.u64 = sp;
    cpu.r[KQVM_REG_FP].as.u64 = fp;
    uint64_t g_addr = mem.stack_base + 16; /* a global, parked below SP's reach */
    uint64_t ref = in_global;
    memcpy(mem.buf + g_addr, &ref, sizeof(ref));
    rtti.globals[0].address = g_addr;
    rtti.globals[0].type_id = KQVM_TYPE_STRING;
    rtti.globals[0].size = 8;

    cpu.alloc_may_compact = 1;
    kqvm_compact_plan_t plan;
    compact_all(&cpu, &plan);
    cpu.alloc_may_compact = 0;

    assert(plan.pins_live_frame == 2 && plan.pinned == 2);
    assert(cpu.r[4].as.u64 == in_reg);
    assert(string_is(&mem, in_reg, "held in a register, copied to a C local"));
    assert(kqvm_slot_decode(mem.buf + frame_slot).as.u64 == in_frame);
    assert(string_is(&mem, in_frame, "an argument of the running native"));
    assert(kqvm_slot_decode(mem.buf + outer_slot).as.u64 == outer - lead_block);
    assert(string_is(&mem, outer - lead_block, "held by the caller's frame"));
    memcpy(&ref, mem.buf + g_addr, sizeof(ref));
    assert(ref == in_global - lead_block);
    assert(heap_consistent(&mem));

    kqvm_compact_plan_free(&plan);
    kqvm_rtti_destroy(&rtti);
    kqvm_mem_destroy(&mem);
}

/* Unpinned, the same three blocks all slide into the hole the lead left. */
static void test_unpinned_run_slides_into_the_first_hole(void) {
    kqvm_mem_t mem;
    assert(kqvm_mem_init(&mem, 65536, 4096));
    size_t lead = alloc_string(&mem, "lead, freed below to open a hole");
    size_t x = alloc_string(&mem, "x");
    size_t y = alloc_string(&mem, "y, longer than x");
    kqvm_heap_free(&mem, lead);

    kqvm_compact_plan_t plan;
    kqvm_compact_plan_init(&plan);
    assert(kqvm_compact_plan_collect(&mem, &plan));
    kqvm_compact_plan_layout(&mem, &plan);

    assert(kqvm_compact_translate(&plan, x) == lead);
    assert(kqvm_compact_translate(&plan, y) == lead + block_of(&mem, x));
    assert(plan.moved == 2);

    kqvm_compact_plan_free(&plan);
    kqvm_mem_destroy(&mem);
}

/* ---- PATCH ------------------------------------------------------------ */

enum { HOLDER_T = KQVM_USER_TYPE_ID_START, STRARR_T, ACTOR_T };

static uint64_t rd64(kqvm_mem_t* mem, uint64_t addr) {
    uint64_t v;
    memcpy(&v, mem->buf + addr, sizeof(v));
    return v;
}

static void wr64(kqvm_mem_t* mem, uint64_t addr, uint64_t v) {
    memcpy(mem->buf + addr, &v, sizeof(v));
}

/* holder: class { s : string, p : ptr, a : array<string>, act : Actor } */
static void holder_rtti(kqvm_rtti_table_t* rtti) {
    assert(kqvm_rtti_init(rtti, 16));
    kqvm_rtti_set_array(rtti, STRARR_T, KQVM_TYPE_STRING, 0);
    assert(kqvm_rtti_set_class(rtti, ACTOR_T, 0, NULL, 0, NULL, 0, NULL, 0));
    kqvm_rtti_set_class_kind(rtti, ACTOR_T, 1, 0);
    kqvm_type_id_t fields[4] = {KQVM_TYPE_STRING, KQVM_TYPE_ADDRESS, STRARR_T, ACTOR_T};
    assert(kqvm_rtti_set_class(rtti, HOLDER_T, 0, NULL, 0, fields, 4, NULL, 0));
}

typedef struct {
    size_t holder, s1, arr, buf, s2, s3, by_ptr, by_actor;
} graph_t;

/* A freed lead, then a holder and everything it references, in an order
 * that makes every one of them slide. The array is INDIRECT, its element
 * buffer typed with the ELEMENT type (kqvm_array_grow's convention). */
static graph_t build_graph(kqvm_mem_t* mem, int hole_after_holder) {
    graph_t g;
    size_t lead = alloc_string(mem, "a lead block, freed to open a hole in front");
    g.holder = kqvm_heap_alloc(mem, HOLDER_T, 8 + 8 + 8 + 8 + 8);
    size_t gap = alloc_string(mem, "freed when the holder is pinned, so its targets still move");
    g.s1 = alloc_string(mem, "the string field");
    g.arr = kqvm_heap_alloc(mem, STRARR_T, KQVM_ARR_INDIRECT_HEADER_SIZE);
    g.buf = kqvm_heap_alloc(mem, KQVM_TYPE_STRING, 8 * 2);
    g.s2 = alloc_string(mem, "element 0");
    g.s3 = alloc_string(mem, "element 1");
    g.by_ptr = alloc_string(mem, "reached through a ptr field");
    g.by_actor = alloc_string(mem, "an actor id that equals my address");
    kqvm_heap_free(mem, lead);
    if (hole_after_holder) {
        kqvm_heap_free(mem, gap);
    }

    uint32_t size = 2, capacity = 2;
    uint16_t t16 = STRARR_T;
    memcpy(mem->buf + g.arr + KQVM_ARR_OFF_SIZE, &size, sizeof(size));
    memcpy(mem->buf + g.arr + KQVM_ARR_OFF_CAPACITY, &capacity, sizeof(capacity));
    memcpy(mem->buf + g.arr + KQVM_ARR_OFF_TYPE_ID, &t16, sizeof(t16));
    mem->buf[g.arr + KQVM_ARR_OFF_IS_DYNAMIC] = 1;
    mem->buf[g.arr + KQVM_ARR_OFF_LAYOUT] = KQVM_ARR_LAYOUT_INDIRECT;
    wr64(mem, g.arr + KQVM_ARR_OFF_ELEMENTS_PTR, g.buf);
    wr64(mem, g.buf, g.s2);
    wr64(mem, g.buf + 8, g.s3);

    wr64(mem, g.holder + 8, g.s1);
    wr64(mem, g.holder + 16, g.by_ptr);
    wr64(mem, g.holder + 24, g.arr);
    wr64(mem, g.holder + 32, g.by_actor);
    return g;
}

/* The pin pass: nothing typed pins -- an `address` field is a
 * precise reference, an actor-typed field holds an id -- the element
 * buffer is flagged (never read as a block of strings), and every target
 * stays movable. */
static void test_heap_pin_pass_pins_nothing_typed(void) {
    kqvm_mem_t mem;
    assert(kqvm_mem_init(&mem, 65536, 4096));
    kqvm_rtti_table_t rtti;
    holder_rtti(&rtti);
    graph_t g = build_graph(&mem, 0);
    kqvm_cpu_t cpu;
    init_isolated_cpu(&cpu, &mem, &rtti);

    kqvm_compact_plan_t plan;
    kqvm_compact_plan_init(&plan);
    assert(kqvm_compact_plan_collect(&mem, &plan));
    kqvm_compact_pin_roots(&cpu, &plan);
    kqvm_compact_pin_heap(&cpu, &plan);

    assert(!kqvm_compact_plan_find(&plan, g.by_ptr)->pinned);
    assert(!kqvm_compact_plan_find(&plan, g.by_actor)->pinned);
    assert(kqvm_compact_plan_find(&plan, g.buf)->is_buffer);
    assert(!kqvm_compact_plan_find(&plan, g.buf)->pinned);
    assert(!kqvm_compact_plan_find(&plan, g.s1)->pinned);
    assert(!kqvm_compact_plan_find(&plan, g.s2)->pinned);
    assert(!kqvm_compact_plan_find(&plan, g.holder)->pinned);
    assert(plan.pinned == 0);

    kqvm_compact_plan_free(&plan);
    kqvm_rtti_destroy(&rtti);
    kqvm_mem_destroy(&mem);
}

/* PATCH rewrites each precise slot to where its target will be, in place
 * (nothing has moved yet); an actor id keeps its value. */
static void test_patch_rewrites_precise_slots(void) {
    kqvm_mem_t mem;
    assert(kqvm_mem_init(&mem, 65536, 4096));
    kqvm_rtti_table_t rtti;
    holder_rtti(&rtti);
    graph_t g = build_graph(&mem, 0);
    kqvm_cpu_t cpu;
    init_isolated_cpu(&cpu, &mem, &rtti);

    kqvm_compact_plan_t plan;
    kqvm_compact_plan_init(&plan);
    assert(kqvm_compact_plan_collect(&mem, &plan));
    kqvm_compact_pin_roots(&cpu, &plan);
    kqvm_compact_pin_heap(&cpu, &plan);
    kqvm_compact_plan_layout(&mem, &plan);
    /* everything in front of the first pin slides */
    assert(kqvm_compact_translate(&plan, g.s1) != g.s1);
    assert(kqvm_compact_translate(&plan, g.buf) != g.buf);

    size_t n = kqvm_compact_patch(&cpu, &plan);

    assert(rd64(&mem, g.holder + 8) == kqvm_compact_translate(&plan, g.s1));
    assert(rd64(&mem, g.holder + 24) == kqvm_compact_translate(&plan, g.arr));
    assert(rd64(&mem, g.arr + KQVM_ARR_OFF_ELEMENTS_PTR) == kqvm_compact_translate(&plan, g.buf));
    assert(rd64(&mem, g.buf) == kqvm_compact_translate(&plan, g.s2));
    assert(rd64(&mem, g.buf + 8) == kqvm_compact_translate(&plan, g.s3));
    /* the `address` field follows its target; the actor id is a number */
    assert(rd64(&mem, g.holder + 16) == kqvm_compact_translate(&plan, g.by_ptr));
    assert(rd64(&mem, g.holder + 32) == g.by_actor);
    /* the holder's vtable slot (0) points nowhere live: untouched */
    assert(rd64(&mem, g.holder) == 0);
    assert(n == 6 && plan.rewritten == 6);

    kqvm_compact_plan_free(&plan);
    kqvm_rtti_destroy(&rtti);
    kqvm_mem_destroy(&mem);
}

/* A pinned block's own fields are patched too. */
static void test_patch_reaches_into_pinned_blocks(void) {
    kqvm_mem_t mem;
    assert(kqvm_mem_init(&mem, 65536, 4096));
    kqvm_rtti_table_t rtti;
    holder_rtti(&rtti);
    graph_t g = build_graph(&mem, 1);
    kqvm_cpu_t cpu;
    init_isolated_cpu(&cpu, &mem, &rtti);
    kqvm_compact_plan_t plan;
    kqvm_compact_plan_init(&plan);
    assert(kqvm_compact_plan_collect(&mem, &plan));
    kqvm_compact_pin_roots(&cpu, &plan);
    kqvm_compact_pin_heap(&cpu, &plan);
    assert(kqvm_compact_pin_address(&plan, g.holder)); /* pinned as an ambiguous slot's target would be (no root pins) */
    kqvm_compact_plan_layout(&mem, &plan);
    assert(kqvm_compact_translate(&plan, g.holder) == g.holder);
    /* the hole after the holder lets its targets move */
    assert(kqvm_compact_translate(&plan, g.s1) != g.s1);
    assert(kqvm_compact_translate(&plan, g.arr) != g.arr);
    kqvm_compact_patch(&cpu, &plan);
    assert(rd64(&mem, g.holder + 8) == kqvm_compact_translate(&plan, g.s1));
    assert(rd64(&mem, g.holder + 24) == kqvm_compact_translate(&plan, g.arr));

    kqvm_compact_plan_free(&plan);
    kqvm_rtti_destroy(&rtti);
    kqvm_mem_destroy(&mem);
}

/* A map's entries array (map_layout.h: the entries in place, at their own
 * stride): a used entry's key is a link only when its key_kind is a string (an
 * integer key is the number itself); its value is rewritten only when
 * `val_kind` says it is a reference -- an INT64 value equal to a moved block's
 * address is a number and stays one; an unused entry (meta 0) is not read at
 * all, whatever bytes it holds. */
static void test_patch_map_entry_by_val_kind(void) {
    kqvm_mem_t mem;
    assert(kqvm_mem_init(&mem, 65536, 4096));
    kqvm_rtti_table_t rtti;
    assert(kqvm_rtti_init(&rtti, 16));
    enum { ENTRY_T = KQVM_USER_TYPE_ID_START, HEADER_T, BUCKETS_T, KEYS_T };
    kqvm_type_id_t ef[4] = {KQVM_TYPE_ADDRESS, KQVM_TYPE_ADDRESS, KQVM_TYPE_INT32, KQVM_TYPE_INT32};
    assert(kqvm_rtti_set_struct(&rtti, ENTRY_T, 0, ef, 4));
    kqvm_type_id_t hf[6] = {KQVM_TYPE_ADDRESS, KQVM_TYPE_INT32, KQVM_TYPE_INT32, KQVM_TYPE_ADDRESS, KQVM_TYPE_INT32,
                           KQVM_TYPE_INT32};
    assert(kqvm_rtti_set_struct(&rtti, HEADER_T, 0, hf, 6));
    kqvm_rtti_set_array(&rtti, BUCKETS_T, ENTRY_T, 0);
    kqvm_rtti_set_array(&rtti, KEYS_T, KQVM_TYPE_STRING, 0);
    rtti.map_buckets_type_id = BUCKETS_T;

    size_t lead = alloc_string(&mem, "a lead block, freed to open a hole in front");
    enum { SLOTS = 4 };
    size_t arr = kqvm_heap_alloc(&mem, BUCKETS_T, KQVM_ARR_INLINE_HEADER_SIZE + SLOTS * KQVM_MAP_ENTRY_SIZE);
    memset(mem.buf + arr, 0, KQVM_ARR_INLINE_HEADER_SIZE + SLOTS * KQVM_MAP_ENTRY_SIZE);
    uint32_t n32 = SLOTS;
    uint16_t t16 = BUCKETS_T;
    memcpy(mem.buf + arr + KQVM_ARR_OFF_SIZE, &n32, sizeof(n32));
    memcpy(mem.buf + arr + KQVM_ARR_OFF_CAPACITY, &n32, sizeof(n32));
    memcpy(mem.buf + arr + KQVM_ARR_OFF_TYPE_ID, &t16, sizeof(t16));
    mem.buf[arr + KQVM_ARR_OFF_LAYOUT] = KQVM_ARR_LAYOUT_INLINE;
    size_t key = alloc_string(&mem, "k");
    size_t val = alloc_string(&mem, "v");
    kqvm_heap_free(&mem, lead);
    uint64_t s_num = arr + KQVM_ARR_INLINE_HEADER_SIZE;            /* entry 0: string key, number value */
    uint64_t s_str = s_num + KQVM_MAP_ENTRY_SIZE;                  /* entry 1: integer key, string value */
    uint64_t s_empty = s_str + KQVM_MAP_ENTRY_SIZE;                /* entry 2: unused */
    uint32_t used = KQVM_MAP_META_USED | 7u;
    uint16_t kind;
    wr64(&mem, s_num + KQVM_MAP_ENTRY_OFF_KEY, key);
    kind = KQVM_TYPE_STRING;
    memcpy(mem.buf + s_num + KQVM_MAP_ENTRY_OFF_KEY_KIND, &kind, sizeof(kind));
    wr64(&mem, s_num + KQVM_MAP_ENTRY_OFF_VALUE, val);
    kind = KQVM_TYPE_INT64;
    memcpy(mem.buf + s_num + KQVM_MAP_ENTRY_OFF_VAL_KIND, &kind, sizeof(kind));
    memcpy(mem.buf + s_num + KQVM_MAP_ENTRY_OFF_META, &used, sizeof(used));
    wr64(&mem, s_str + KQVM_MAP_ENTRY_OFF_KEY, key);               /* an int64 key equal to an address */
    kind = KQVM_TYPE_INT64;
    memcpy(mem.buf + s_str + KQVM_MAP_ENTRY_OFF_KEY_KIND, &kind, sizeof(kind));
    wr64(&mem, s_str + KQVM_MAP_ENTRY_OFF_VALUE, val);
    kind = KQVM_TYPE_STRING;
    memcpy(mem.buf + s_str + KQVM_MAP_ENTRY_OFF_VAL_KIND, &kind, sizeof(kind));
    memcpy(mem.buf + s_str + KQVM_MAP_ENTRY_OFF_META, &used, sizeof(used));
    wr64(&mem, s_empty + KQVM_MAP_ENTRY_OFF_KEY, key);
    wr64(&mem, s_empty + KQVM_MAP_ENTRY_OFF_VALUE, val);
    memcpy(mem.buf + s_empty + KQVM_MAP_ENTRY_OFF_KEY_KIND, &kind, sizeof(kind));
    memcpy(mem.buf + s_empty + KQVM_MAP_ENTRY_OFF_VAL_KIND, &kind, sizeof(kind));

    kqvm_cpu_t cpu;
    init_isolated_cpu(&cpu, &mem, &rtti);
    cpu.map_type_entry = ENTRY_T;
    cpu.map_type_header = HEADER_T;
    cpu.map_type_buckets = BUCKETS_T;
    cpu.map_type_keys = KEYS_T;
    cpu.map_types_resolved = 1;

    kqvm_compact_plan_t plan;
    kqvm_compact_plan_init(&plan);
    assert(kqvm_compact_plan_collect(&mem, &plan));
    kqvm_compact_pin_roots(&cpu, &plan);
    kqvm_compact_pin_heap(&cpu, &plan);
    assert(!kqvm_compact_plan_find(&plan, val)->pinned); /* an INT64 is not ambiguous */
    kqvm_compact_plan_layout(&mem, &plan);
    assert(kqvm_compact_translate(&plan, val) != val);
    assert(kqvm_compact_translate(&plan, key) != key);
    kqvm_compact_patch(&cpu, &plan);

    /* patched in place, before the move */
    assert(rd64(&mem, s_num + KQVM_MAP_ENTRY_OFF_KEY) == kqvm_compact_translate(&plan, key));
    assert(rd64(&mem, s_num + KQVM_MAP_ENTRY_OFF_VALUE) == val);  /* a number: untouched */
    assert(rd64(&mem, s_str + KQVM_MAP_ENTRY_OFF_KEY) == key);    /* an integer key: untouched */
    assert(rd64(&mem, s_str + KQVM_MAP_ENTRY_OFF_VALUE) == kqvm_compact_translate(&plan, val));
    assert(rd64(&mem, s_empty + KQVM_MAP_ENTRY_OFF_KEY) == key);  /* unused: not read */
    assert(rd64(&mem, s_empty + KQVM_MAP_ENTRY_OFF_VALUE) == val);

    kqvm_compact_plan_free(&plan);
    kqvm_rtti_destroy(&rtti);
    kqvm_mem_destroy(&mem);
}

/* ---- MOVE ------------------------------------------------------------- */

/* The allocator's invariants, as a checker that answers instead of
 * printing: blocks tile [heap_base, heap_base+heap_used) 16-aligned with
 * matching footers, and every free block is on exactly one free list. */
static int heap_consistent(kqvm_mem_t* mem) {
    size_t end = mem->heap_base + mem->heap_used;
    size_t cursor = mem->heap_base;
    size_t free_blocks = 0;
    while (cursor < end) {
        kqvm_obj_header_t* h = (kqvm_obj_header_t*)(mem->buf + cursor);
        if (h->block_size < KQVM_HEAP_MIN_BLOCK_SIZE || cursor + h->block_size > end ||
            (cursor - mem->heap_base) % KQVM_HEAP_ALIGN != 0) {
            return 0;
        }
        uint32_t foot;
        memcpy(&foot, mem->buf + cursor + h->block_size - 4, sizeof(foot));
        if (foot != h->block_size) {
            return 0;
        }
        if (h->type_id == KQVM_HEAP_FREE_TYPE_ID) {
            free_blocks++;
        }
        cursor += h->block_size;
    }
    if (cursor != end) {
        return 0;
    }
    size_t listed = 0;
    for (unsigned c = 0; c < KQVM_HEAP_NUM_SIZE_CLASSES; c++) {
        size_t cur = mem->free_list_heads[c];
        while (cur != KQVM_HEAP_FREE_NIL) {
            kqvm_obj_header_t* h = (kqvm_obj_header_t*)(mem->buf + cur);
            if (cur < mem->heap_base || cur >= end || h->type_id != KQVM_HEAP_FREE_TYPE_ID || ++listed > free_blocks) {
                return 0;
            }
            uint32_t next;
            memcpy(&next, mem->buf + cur + sizeof(kqvm_obj_header_t), sizeof(next));
            cur = next == 0xFFFFFFFFu ? KQVM_HEAP_FREE_NIL : (size_t)next;
        }
    }
    return listed == free_blocks;
}

static int string_is(kqvm_mem_t* mem, uint64_t addr, const char* want) {
    uint32_t len;
    memcpy(&len, mem->buf + addr, sizeof(len));
    return len == strlen(want) && memcmp(mem->buf + addr + 4, want, len) == 0;
}

/* A block a test wants pinned, as the target of an ambiguous heap slot
 * would be (no root pins). 0 for none. */
static uint64_t g_extra_pin = 0;

static void compact_all(kqvm_cpu_t* cpu, kqvm_compact_plan_t* plan) {
    kqvm_compact_plan_init(plan);
    assert(kqvm_compact_plan_collect(cpu->mem, plan));
    kqvm_compact_pin_roots(cpu, plan);
    kqvm_compact_pin_heap(cpu, plan);
    if (g_extra_pin != 0) {
        assert(kqvm_compact_pin_address(plan, g_extra_pin));
    }
    kqvm_compact_plan_layout(cpu->mem, plan);
    kqvm_compact_patch(cpu, plan);
    kqvm_compact_patch_roots(cpu, plan);
    kqvm_compact_move(cpu->mem, plan);
}

/* The whole graph slides, every reference still leads to the right
 * object, the heap is consistent, the tail is zero, and the space is
 * reusable. */
static void test_move_whole_graph(void) {
    kqvm_mem_t mem;
    assert(kqvm_mem_init(&mem, 65536, 4096));
    kqvm_rtti_table_t rtti;
    holder_rtti(&rtti);
    graph_t g = build_graph(&mem, 0);
    kqvm_cpu_t cpu;
    init_isolated_cpu(&cpu, &mem, &rtti);
    size_t used_before = mem.heap_used;
    uint64_t count_before = mem.gc.stats.compaction_count;

    kqvm_compact_plan_t plan;
    compact_all(&cpu, &plan);

    assert(heap_consistent(&mem));
    /* nothing pinned: every block slides down, the heap shrinks by the
     * lead's hole, and the vacated tail is zero */
    assert(mem.heap_used == plan.new_heap_used && mem.heap_used < used_before);
    assert(plan.pinned == 0);
    for (size_t i = mem.heap_base + mem.heap_used; i < mem.heap_base + used_before; i++) {
        assert(mem.buf[i] == 0);
    }
    assert(mem.gc.stats.compaction_count == count_before + 1);

    uint64_t holder = kqvm_compact_translate(&plan, g.holder);
    assert(holder == mem.heap_base + HDR); /* first live block: now at the bottom */
    assert(string_is(&mem, rd64(&mem, holder + 8), "the string field"));
    uint64_t arr = rd64(&mem, holder + 24);
    uint64_t buf = rd64(&mem, arr + KQVM_ARR_OFF_ELEMENTS_PTR);
    assert(string_is(&mem, rd64(&mem, buf), "element 0"));
    assert(string_is(&mem, rd64(&mem, buf + 8), "element 1"));
    /* the `address` field followed its target; the actor id did not change
     * and the block it happened to equal moved like any other */
    assert(rd64(&mem, holder + 16) == kqvm_compact_translate(&plan, g.by_ptr));
    assert(string_is(&mem, rd64(&mem, holder + 16), "reached through a ptr field"));
    assert(rd64(&mem, holder + 32) == g.by_actor);
    assert(string_is(&mem, kqvm_compact_translate(&plan, g.by_actor), "an actor id that equals my address"));

    /* reusable: a new allocation lands in the freed space, zeroed */
    size_t fresh = kqvm_heap_alloc(&mem, KQVM_TYPE_STR_VALUE, 24);
    assert(fresh != 0 && heap_consistent(&mem));
    for (size_t i = 0; i < 24; i++) {
        assert(mem.buf[fresh + i] == 0);
    }

    kqvm_compact_plan_free(&plan);
    kqvm_rtti_destroy(&rtti);
    kqvm_mem_destroy(&mem);
}

/* A pinned block in the middle: the gap in front of it becomes one free
 * block, the next allocation of that size reuses it, and the blocks after
 * the pin pack behind it. */
static void test_move_around_a_pin(void) {
    kqvm_mem_t mem;
    assert(kqvm_mem_init(&mem, 65536, 4096));
    kqvm_rtti_table_t rtti;
    assert(kqvm_rtti_init(&rtti, 16));
    five_t f = five_with_holes(&mem); /* A | free B | C | free D | E */
    uint32_t sb = block_of(&mem, f.b);
    kqvm_cpu_t cpu;
    init_isolated_cpu(&cpu, &mem, &rtti);
    g_extra_pin = f.c; /* C pinned, as an ambiguous slot's target */
    size_t used_before = mem.heap_used;

    kqvm_compact_plan_t plan;
    compact_all(&cpu, &plan);
    g_extra_pin = 0;

    assert(heap_consistent(&mem));
    /* D's hole closed behind C: the heap shrinks, and the vacated tail is
     * zero again, as bump allocation expects */
    assert(mem.heap_used < used_before);
    for (size_t i = mem.heap_base + mem.heap_used; i < mem.heap_base + used_before; i++) {
        assert(mem.buf[i] == 0);
    }
    assert(string_is(&mem, f.a, "aaaaaaaa"));
    assert(string_is(&mem, f.c, "cccccccccccc"));
    uint64_t e = kqvm_compact_translate(&plan, f.e);
    assert(e == f.c + block_of(&mem, f.c)); /* packed right behind C */
    assert(string_is(&mem, e, "eeee"));
    /* B's hole is still exactly one free block, and gets reused */
    kqvm_obj_header_t* hole = (kqvm_obj_header_t*)(mem.buf + f.b - HDR);
    assert(hole->type_id == KQVM_HEAP_FREE_TYPE_ID && hole->block_size == sb);
    size_t again = alloc_string(&mem, "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb");
    assert(again == f.b);
    assert(heap_consistent(&mem));

    kqvm_compact_plan_free(&plan);
    kqvm_rtti_destroy(&rtti);
    kqvm_mem_destroy(&mem);
}

/* Compacting twice in a row: the second finds nothing to move. */
static void test_move_is_idempotent(void) {
    kqvm_mem_t mem;
    assert(kqvm_mem_init(&mem, 65536, 4096));
    kqvm_rtti_table_t rtti;
    holder_rtti(&rtti);
    build_graph(&mem, 1);
    kqvm_cpu_t cpu;
    init_isolated_cpu(&cpu, &mem, &rtti);

    kqvm_compact_plan_t plan;
    compact_all(&cpu, &plan);
    assert(plan.moved > 0);
    size_t used = mem.heap_used;
    kqvm_compact_plan_free(&plan);

    compact_all(&cpu, &plan);
    assert(plan.moved == 0 && plan.rewritten == 0);
    assert(mem.heap_used == used && heap_consistent(&mem));

    kqvm_compact_plan_free(&plan);
    kqvm_rtti_destroy(&rtti);
    kqvm_mem_destroy(&mem);
}

/* ---- The whole compaction --------------------------------------------- */

/* Refused off a safepoint -- under a nested call, whose native frames may
 * hold heap offsets, or with collections suspended -- and then nothing
 * moves; accepted otherwise. */
static void test_whole_compaction_only_at_a_safepoint(void) {
    kqvm_mem_t mem;
    assert(kqvm_mem_init(&mem, 65536, 4096));
    kqvm_rtti_table_t rtti;
    assert(kqvm_rtti_init(&rtti, 16));
    size_t lead = alloc_string(&mem, "a lead block, freed to open a hole in front");
    size_t kept = alloc_string(&mem, "kept alive by a stack word");
    kqvm_heap_free(&mem, lead);
    kqvm_cpu_t cpu;
    init_isolated_cpu(&cpu, &mem, &rtti);
    /* a pushed slot keeps `kept` alive (the stack is read as
     * tagged slots, not scanned for words) and follows it:
     * once accepted, the compaction slides `kept` into the hole, rewrites
     * the slot, and leaves the heap consistent */
    kqvm_val_t held = { .tag = KQVM_TYPE_STRING, .as.u64 = (uint64_t)kept };
    uint64_t sp = kqvm_stack_push(&mem, mem.stack_top, held);
    cpu.r[KQVM_REG_SP].as.u64 = sp;
    size_t objects = 99, bytes = 99;

    cpu.nested_call_depth = 1;
    assert(!kqvm_gc_compact(&cpu, &objects, &bytes));
    assert(objects == 0 && bytes == 0 && mem.gc.stats.compaction_count == 0);
    cpu.nested_call_depth = 0;

    cpu.gc_suspended = 1;
    assert(!kqvm_gc_compact(&cpu, &objects, &bytes));
    assert(mem.gc.stats.compaction_count == 0);
    cpu.gc_suspended = 0;

    assert(kqvm_gc_compact(&cpu, &objects, &bytes));
    assert(mem.gc.stats.compaction_count == 1);
    assert(heap_consistent(&mem));
    assert(objects == 1);
    uint64_t now = kqvm_slot_decode(mem.buf + sp).as.u64;
    assert(now < kept); /* slid into the lead's hole */
    assert(string_is(&mem, now, "kept alive by a stack word"));

    kqvm_rtti_destroy(&rtti);
    kqvm_mem_destroy(&mem);
}

int main(void) {
    test_packed_heap_plans_no_move();
    test_holes_slide_down();
    test_pinned_block_stays();
    test_roots_are_rewritten();
    test_globals_are_left_alone_by_an_actor();
    test_root_rewrites_its_typed_globals();
    test_reference_tuple_handles_are_rewritten();
    test_in_instruction_compaction_pins_the_live_frame();
    test_unpinned_run_slides_into_the_first_hole();
    test_heap_pin_pass_pins_nothing_typed();
    test_patch_rewrites_precise_slots();
    test_patch_reaches_into_pinned_blocks();
    test_patch_map_entry_by_val_kind();
    test_move_whole_graph();
    test_move_around_a_pin();
    test_move_is_idempotent();
    test_whole_compaction_only_at_a_safepoint();
    return 0;
}
