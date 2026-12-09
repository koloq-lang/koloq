/* test_vm_views.c -- model B of multiple inheritance on the frame-register VM:
 * a reference to a later base is a view of the object,
 * the hidden word before that base's fields (rtti.h, KQVM_HIDDEN_WORD). `cast`
 * to a base gives the sub-object (the object itself for the first chain, the
 * view for a later base) and back; a virtual call through a view dispatches on
 * the real class, `self` shifted to the sub-object that implements the method
 * (the class's secondary table for that base); `is`/`isfrom` and `==` see the
 * object through a view. Exit 0 = PASS.
 *
 * A { a : int64 }; B { b : int64; virtual get() -> int64 { b }; virtual bump() { b += 10 } }
 * C extends A, B { c : int64; override get() -> int64 { b + 100 } }
 *   layout of C: vtable @0, a @8, B's hidden word @16, b @24, c @32 (size 40)
 * main: c = new C; c.a = 1; c.b = 2; c.c = 3; v = cast<B>(c)       -- v = c + 16
 *       r4 = v.get() -> C.get, self = c -> 102;  v.bump() -> B.bump, self = v -> b = 12
 *       isfrom(v, C) -> true; w = cast<C>(v) == c -> true; v == c -> true
 *       r11 = c.get() -> 112;  halt r4 + r11 + 100 * (3 bools) -> 514
 */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include "kqvm/vm.h"
#include "kqvm/memory.h"
#include "kqvm/cpu.h"
#include "kqvm/rtti.h"

static int failures = 0;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; printf("  FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

#define A_CLASS ((kqvm_type_id_t)(KQVM_USER_TYPE_ID_START + 0))
#define B_CLASS ((kqvm_type_id_t)(KQVM_USER_TYPE_ID_START + 1))
#define C_CLASS ((kqvm_type_id_t)(KQVM_USER_TYPE_ID_START + 2))
enum { S_A, S_B, S_C, S_GET, S_BUMP, S_B_GET, S_B_BUMP, S_C_GET, S_COUNT };
static const char* const strings[S_COUNT] = { "A", "B", "C", "get", "bump", "B@get", "B@bump", "C@get" };
/* fields table: 0 C.a @8, 1 C.b @24, 2 C.c @32, 3 B.b @8 (through a view, or B's own self) */
static const kqvm_field_t fields[] = {
    { C_CLASS, 0, 8, KQVM_TYPE_INT64 }, { C_CLASS, 0, 24, KQVM_TYPE_INT64 }, { C_CLASS, 0, 32, KQVM_TYPE_INT64 },
    { B_CLASS, 0, 8, KQVM_TYPE_INT64 } };

/* functions: 0 main, 1 B@get, 2 B@bump, 3 C@get */
static kqvm_slot_t k[3];   /* K[0] C, K[1] B, K[2] "ab" */
static const uint32_t f_main[] = {
    KQVM_ABX(KQVM_OP_NEWOBJ, 1, 0),           /* 0 c = new C */
    KQVM_ASBX(KQVM_OP_LOADI, 2, 1), KQVM_ABC(KQVM_OP_SETF, 1, 0, 2),     /* 1-2 c.a = 1 */
    KQVM_ASBX(KQVM_OP_LOADI, 2, 2), KQVM_ABC(KQVM_OP_SETF, 1, 1, 2),     /* 3-4 c.b = 2 */
    KQVM_ASBX(KQVM_OP_LOADI, 2, 3), KQVM_ABC(KQVM_OP_SETF, 1, 2, 2),     /* 5-6 c.c = 3 */
    KQVM_ABC(KQVM_OP_MOVE, 3, 1, 0), KQVM_ABX(KQVM_OP_CAST, 3, 1),        /* 7-8 v = cast<B>(c) */
    KQVM_ABC(KQVM_OP_MOVE, 5, 3, 0), KQVM_ABX(KQVM_OP_CALLM, 4, 0),       /* 9-10 r4 = v.get() (B's slot 0) */
    KQVM_ABC(KQVM_OP_MOVE, 6, 3, 0), KQVM_ABX(KQVM_OP_CALLM, 5, 1),       /* 11-12 v.bump() (B's slot 1) */
    KQVM_ABC(KQVM_OP_MOVE, 7, 3, 0), KQVM_ABX(KQVM_OP_ISFROM, 7, 0),      /* 13-14 r7 = isfrom(v, C) */
    KQVM_ABC(KQVM_OP_MOVE, 8, 3, 0), KQVM_ABX(KQVM_OP_CAST, 8, 0),        /* 15-16 w = cast<C>(v) */
    KQVM_ABC(KQVM_OP_EQR, 9, 8, 1),           /* 17 r9 = w == c */
    KQVM_ABC(KQVM_OP_EQR, 10, 3, 1),          /* 18 r10 = v == c */
    KQVM_ABC(KQVM_OP_MOVE, 12, 1, 0), KQVM_ABX(KQVM_OP_CALLM, 11, 0),     /* 19-20 r11 = c.get() (C's slot 0) */
    KQVM_ABC(KQVM_OP_ADDL, 13, 4, 11),        /* 21 */
    KQVM_ABC(KQVM_OP_ADDL, 7, 7, 9),          /* 22 bools */
    KQVM_ABC(KQVM_OP_ADDL, 7, 7, 10),         /* 23 */
    KQVM_ABC(KQVM_OP_MULIK, 7, 7, 100),       /* 24 */
    KQVM_ABC(KQVM_OP_ADDL, 13, 13, 7),        /* 25 */
    KQVM_ABC(KQVM_OP_HALT, 13, 0, 0),         /* 26 */
};
static const uint32_t f_b_get[] = { KQVM_ABC(KQVM_OP_GETF, 1, 0, 3), KQVM_ABC(KQVM_OP_RET, 1, 0, 0) };
static const uint32_t f_b_bump[] = { KQVM_ABC(KQVM_OP_GETF, 1, 0, 3), KQVM_ABC(KQVM_OP_ADDLK, 1, 1, 10), KQVM_ABC(KQVM_OP_SETF, 0, 3, 1), KQVM_ABC(KQVM_OP_RET0, 0, 0, 0) };
static const uint32_t f_c_get[] = { KQVM_ABC(KQVM_OP_GETF, 1, 0, 1), KQVM_ABC(KQVM_OP_ADDLK, 1, 1, 100), KQVM_ABC(KQVM_OP_RET, 1, 0, 0) };
/* main2(n): the object held only through its view while n garbage strings are allocated
 * (collections, and compactions in the stress build): c = new C; c.b = 7; v = cast<B>(c);
 * c = 0; churn; halt v.b -> 7 */
static const uint32_t f_main2[] = {
    KQVM_ABX(KQVM_OP_NEWOBJ, 1, 0),           /* 0 c = new C */
    KQVM_ASBX(KQVM_OP_LOADI, 3, 7), KQVM_ABC(KQVM_OP_SETF, 1, 1, 3),     /* 1-2 c.b = 7 */
    KQVM_ABC(KQVM_OP_MOVE, 2, 1, 0), KQVM_ABX(KQVM_OP_CAST, 2, 1),        /* 3-4 v = cast<B>(c) */
    KQVM_ASBX(KQVM_OP_LOADI, 1, 0),           /* 5 c = 0: the view is the only root */
    KQVM_ASBX(KQVM_OP_LOADI, 4, 0),           /* 6 i */
    KQVM_ABC(KQVM_OP_JLEI, 0, 4, 4),          /* 7 if n <= i goto 12 */
    KQVM_ABX(KQVM_OP_LOADK, 5, 2),            /* 8 "ab" */
    KQVM_ABC(KQVM_OP_SCAT, 6, 5, 5),          /* 9 garbage */
    KQVM_ABC(KQVM_OP_ADDLK, 4, 4, 1),         /* 10 */
    KQVM_ASBX(KQVM_OP_JMP, 0, -5),            /* 11 goto 7 */
    KQVM_ABC(KQVM_OP_GETF, 3, 2, 3),          /* 12 r3 = v.b (B's field, through the view) */
    KQVM_ABC(KQVM_OP_HALT, 3, 0, 0),          /* 13 */
};
static const kqvm_fn_t fns[] = {
    { f_main, 0, 27, 0, KQVM_TYPE_INT64, 0, 14, 0, 0, k, 3, NULL, 0, NULL, 0, NULL, 0 },
    { f_b_get, 27, 2, S_B_GET, KQVM_TYPE_INT64, 1, 2, 0, 0, NULL, 0, NULL, 0, NULL, 0, NULL, 0 },
    { f_b_bump, 29, 4, S_B_BUMP, KQVM_TYPE_NONE, 1, 2, 0, 0, NULL, 0, NULL, 0, NULL, 0, NULL, 0 },
    { f_c_get, 33, 3, S_C_GET, KQVM_TYPE_INT64, 1, 2, 0, 0, NULL, 0, NULL, 0, NULL, 0, NULL, 0 },
    { f_main2, 36, 14, 0, KQVM_TYPE_INT64, 1, 7, 0, 0, k, 3, NULL, 0, NULL, 0, NULL, 0 },
};

int main(void) {
    kqvm_mem_t mem;
    kqvm_cpu_t cpu;
    kqvm_rtti_table_t rtti;
    if (!kqvm_mem_init(&mem, 4u << 20, 1u << 20) || !kqvm_rtti_init(&rtti, 16)) {
        printf("FAIL: init\n");
        return 1;
    }
    kqvm_rtti_reserve_strings(&rtti, S_COUNT);
    for (unsigned i = 0; i < S_COUNT; i++) kqvm_rtti_set_string(&rtti, i, (const uint8_t*)strings[i], (uint32_t)strlen(strings[i]));
    kqvm_type_id_t one_i64[1] = { KQVM_TYPE_INT64 };
    kqvm_type_id_t parents[2] = { A_CLASS, B_CLASS };
    kqvm_method_desc_t bm[2], cm[1];
    memset(bm, 0, sizeof bm); memset(cm, 0, sizeof cm);
    bm[0].name_idx = S_GET; bm[1].name_idx = S_BUMP; cm[0].name_idx = S_GET;
    bm[0].modifiers = bm[1].modifiers = cm[0].modifiers = KQVM_MODIFIER_VIRTUAL;
    CHECK(kqvm_rtti_set_class(&rtti, A_CLASS, S_A, NULL, 0, one_i64, 1, NULL, 0), "A");
    CHECK(kqvm_rtti_set_class(&rtti, B_CLASS, S_B, NULL, 0, one_i64, 1, bm, 2), "B");
    CHECK(kqvm_rtti_set_class(&rtti, C_CLASS, S_C, parents, 2, one_i64, 1, cm, 1), "C");
    kqvm_rtti_freeze(&rtti);
    CHECK(kqvm_rtti_class_size(&rtti, C_CLASS) == 40, "C size %u", kqvm_rtti_class_size(&rtti, C_CLASS));
    {
        uint32_t sub = 0;
        CHECK(kqvm_rtti_subobject_offset(&rtti, C_CLASS, B_CLASS, &sub) && sub == 24, "B in C at %u", sub);
    }
    kqvm_cpu_init(&cpu, &mem, &rtti);
    k[0].tag = KQVM_TYPE_UINT32; k[0].v.u = C_CLASS;
    k[1].tag = KQVM_TYPE_UINT32; k[1].v.u = B_CLASS;
    k[2].tag = KQVM_TYPE_STRING; k[2].v.u = kqvm_cpu_alloc_string_result(&cpu, "ab", 2);
    kqvm_cpu_root_push(&cpu, k[2].v.u);
    kqvm_prog_t prog;
    memset(&prog, 0, sizeof prog);
    prog.rtti = &rtti; prog.fields = fields; prog.field_count = 4;
    prog.fns = fns; prog.fn_count = 5; prog.entry = 0;
    kqvm_vm_t vm;
    CHECK(kqvm_vm_init(&vm, &cpu, &prog), "init");
    kqvm_status_t st = kqvm_vm_run(&vm, 0);
    CHECK(st == KQVM_STATUS_HALTED, "status %d, fault 0x%02X at word %ld of fn %ld", (int)st, vm.fault_opcode,
          (long)(vm.pc - vm.fn->code - 1), (long)(vm.fn - fns));
    CHECK(cpu.halt_code == 514, "halt %d, expected 514 (102 + 112 + 300)", cpu.halt_code);
    {
        uint64_t c = kqvm_vm_root_slot(&vm, 1).v.u, v = kqvm_vm_root_slot(&vm, 3).v.u, w = kqvm_vm_root_slot(&vm, 8).v.u;
        CHECK(v == c + 16 && kqvm_vm_root_slot(&vm, 3).tag == B_CLASS, "the view: c + 16 (c 0x%llx, v 0x%llx)", (unsigned long long)c, (unsigned long long)v);
        CHECK(w == c && kqvm_vm_root_slot(&vm, 8).tag == C_CLASS, "cast back: the object (w 0x%llx)", (unsigned long long)w);
        uint64_t word = 0; memcpy(&word, mem.buf + v, 8);
        CHECK(word == KQVM_HIDDEN_WORD(16), "the hidden word reads 0x%llx", (unsigned long long)word);
        uint64_t start = 0;
        CHECK(kqvm_heap_object_start(&mem, v, &start) && start == c, "kqvm_heap_object_start of the view");
        int64_t b = 0; memcpy(&b, mem.buf + c + 24, 8);
        CHECK(b == 12, "b after bump through the view: %lld", (long long)b);
        CHECK(kqvm_vm_root_slot(&vm, 4).v.i == 102 && kqvm_vm_root_slot(&vm, 11).v.i == 112, "get: %lld / %lld",
              (long long)kqvm_vm_root_slot(&vm, 4).v.i, (long long)kqvm_vm_root_slot(&vm, 11).v.i);
    }
    kqvm_vm_free(&vm);

    /* the object alive through its view only, across collections (and compactions under stress) */
    prog.entry = 4;
    uint64_t collections_before = mem.gc.stats.gc_young_count;
    CHECK(kqvm_vm_init(&vm, &cpu, &prog), "init 2");
    vm.stack[0].tag = KQVM_TYPE_INT64; vm.stack[0].v.i = 100000;
    st = kqvm_vm_run(&vm, 0);
    CHECK(st == KQVM_STATUS_HALTED, "2: status %d, fault 0x%02X at word %ld of fn %ld", (int)st, vm.fault_opcode,
          (long)(vm.pc - vm.fn->code - 1), (long)(vm.fn - fns));
    CHECK(cpu.halt_code == 7, "2: v.b after the churn = %d, expected 7", cpu.halt_code);
    CHECK(mem.gc.stats.gc_young_count > collections_before, "2: no collection ran");
#ifdef KQVM_GC_COMPACT_STRESS
    CHECK(mem.gc.stats.compaction_count > 0, "2: no compaction ran");
#endif
    kqvm_vm_free(&vm);
    kqvm_rtti_destroy(&rtti);
    kqvm_mem_destroy(&mem);
    if (failures == 0) {
        printf("test_vm_views: all passed\n");
        return 0;
    }
    printf("test_vm_views: %d failure(s)\n", failures);
    return 1;
}
