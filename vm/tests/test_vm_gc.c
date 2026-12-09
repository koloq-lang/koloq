/* test_vm_gc.c -- the collector on the frame-register VM: the roots
 * are the slots of every frame of the call stack, by tag, and the composites the
 * functions table declares, by their payload.
 *
 * Small heaps force collections while the programs run; what the slots keep
 * alive must survive: objects reachable from an array in a slot, a string held
 * only by a by-value struct's field, strings kept across a callee's allocations.
 * Exit 0 = PASS.
 */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include "kqvm/vm.h"
#include "kqvm/memory.h"
#include "kqvm/cpu.h"
#include "kqvm/gc.h"

static int failures = 0;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; printf("  FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

#define POINT_CLASS ((kqvm_type_id_t)(KQVM_USER_TYPE_ID_START + 0))
#define ARR_POINT   ((kqvm_type_id_t)(KQVM_USER_TYPE_ID_START + 1))
#define PAIR_STRUCT ((kqvm_type_id_t)(KQVM_USER_TYPE_ID_START + 2))   /* { s: string @0, v: int64 @8 } */

#define A_CLASS     ((kqvm_type_id_t)(KQVM_USER_TYPE_ID_START + 3))   /* { s: string @8 } */
#define B_CLASS     ((kqvm_type_id_t)(KQVM_USER_TYPE_ID_START + 4))   /* { t: string @8 } */
#define D_CLASS     ((kqvm_type_id_t)(KQVM_USER_TYPE_ID_START + 5))   /* extends A, B; { v: int64 }: s @8, hidden word @16, t @24, v @32 */

static const kqvm_field_t fields[] = {
    { POINT_CLASS, 0, 8, KQVM_TYPE_INT64 },     /* 0: Point.x */
    { PAIR_STRUCT, 0, 0, KQVM_TYPE_STRING },    /* 1: Pair.s */
    { PAIR_STRUCT, 0, 8, KQVM_TYPE_INT64 },     /* 2: Pair.v */
    { D_CLASS, 0, 8, KQVM_TYPE_STRING },        /* 3: D.s (A's) */
    { D_CLASS, 0, 24, KQVM_TYPE_STRING },       /* 4: D.t (B's, past the hidden word) */
    { D_CLASS, 0, 32, KQVM_TYPE_INT64 },        /* 5: D.v */
};

/* ---- A: objects kept alive by an array in a slot, garbage strings beside them ----
 * main(n): arr = []; i = 0; loop: p = new Point; p.x = i; arr.push(p); g = "ab" ++ "cd"; i++;
 * then sum = Σ arr[j].x */
static kqvm_slot_t a_k[3];
static const uint32_t a_main[] = {
    KQVM_ASBX(KQVM_OP_LOADI, 7, 0),           /* 0 */
    KQVM_ABC(KQVM_OP_NEWARR, 1, 0, 7),        /* 1 arr = [] */
    KQVM_ASBX(KQVM_OP_LOADI, 2, 0),           /* 2 i */
    KQVM_ABC(KQVM_OP_JLEI, 0, 2, 7),          /* 3 if n <= i goto 11 */
    KQVM_ABX(KQVM_OP_NEWOBJ, 3, 1),           /* 4 p = new Point */
    KQVM_ABC(KQVM_OP_SETF, 3, 0, 2),          /* 5 p.x = i */
    KQVM_ABC(KQVM_OP_APUSH, 1, 3, 0),         /* 6 arr.push(p) */
    KQVM_ABX(KQVM_OP_LOADK, 4, 2),            /* 7 r4 = "ab" */
    KQVM_ABC(KQVM_OP_SCAT, 5, 4, 4),          /* 8 g = "ab" ++ "ab" (garbage) */
    KQVM_ABC(KQVM_OP_ADDLK, 2, 2, 1),         /* 9 */
    KQVM_ASBX(KQVM_OP_JMP, 0, -8),            /* 10 goto 3 */
    KQVM_ASBX(KQVM_OP_LOADI, 6, 0),           /* 11 sum */
    KQVM_ASBX(KQVM_OP_LOADI, 2, 0),           /* 12 j */
    KQVM_ABC(KQVM_OP_JLEI, 0, 2, 5),          /* 13 if n <= j goto 19 */
    KQVM_ABC(KQVM_OP_GETI, 3, 1, 2),          /* 14 p = arr[j] */
    KQVM_ABC(KQVM_OP_GETF, 4, 3, 0),          /* 15 r4 = p.x */
    KQVM_ABC(KQVM_OP_ADDL, 6, 6, 4),          /* 16 */
    KQVM_ABC(KQVM_OP_ADDLK, 2, 2, 1),         /* 17 */
    KQVM_ASBX(KQVM_OP_JMP, 0, -6),            /* 18 goto 13 */
    KQVM_ABC(KQVM_OP_HALT, 6, 0, 0),          /* 19 */
};
static const kqvm_fn_t a_fns[] = { { a_main, 0, 20, 0, KQVM_TYPE_INT64, 1, 8, 0, 0, a_k, 3, NULL, 0, NULL, 0, NULL, 0 } };

/* ---- B: a string held only by a by-value struct's field, across many allocations ----
 * main(n): pair.s = "x" ++ "y"; pair.v = 7; i = 0; loop: g = "ab" ++ "cd"; i++ (n times);
 * then r5 = pair.s; halt slen(r5)  -- pair in slots 1 (tag) and 2 (payload), declared */
static kqvm_slot_t b_k[2];
static const kqvm_local_t b_locals[] = { { 0, PAIR_STRUCT, 1, 0, UINT32_MAX } };
static const uint32_t b_main[] = {
    KQVM_ABX(KQVM_OP_LOADK, 3, 0),            /* 0 r3 = "x" */
    KQVM_ABX(KQVM_OP_LOADK, 4, 1),            /* 1 r4 = "y" */
    KQVM_ABC(KQVM_OP_SCAT, 3, 3, 4),          /* 2 r3 = "xy" (fresh) */
    KQVM_ABC(KQVM_OP_SSETF, 1, 1, 3),         /* 3 pair.s = r3 */
    KQVM_ASBX(KQVM_OP_LOADI, 3, 7),           /* 4 */
    KQVM_ABC(KQVM_OP_SSETF, 1, 2, 3),         /* 5 pair.v = 7; r3 no longer refers to the string */
    KQVM_ASBX(KQVM_OP_LOADI, 6, 0),           /* 6 i */
    KQVM_ABC(KQVM_OP_JLEI, 0, 6, 4),          /* 7 if n <= i goto 12 */
    KQVM_ABX(KQVM_OP_LOADK, 4, 0),            /* 8 */
    KQVM_ABC(KQVM_OP_SCAT, 5, 4, 4),          /* 9 garbage */
    KQVM_ABC(KQVM_OP_ADDLK, 6, 6, 1),         /* 10 */
    KQVM_ASBX(KQVM_OP_JMP, 0, -5),            /* 11 goto 7 */
    KQVM_ABC(KQVM_OP_SGETF, 5, 1, 1),         /* 12 r5 = pair.s */
    KQVM_ABC(KQVM_OP_SLEN, 7, 5, 0),          /* 13 */
    KQVM_ABC(KQVM_OP_HALT, 7, 0, 0),          /* 14 */
};
static const kqvm_fn_t b_fns[] = { { b_main, 0, 15, 0, KQVM_TYPE_INT64, 1, 8, 0, 0, b_k, 2, NULL, 0, b_locals, 1, NULL, 0 } };

/* ---- C: strings kept in a caller's slots while a callee allocates --------------
 * main(n): s = "ab" ++ "cd" (fresh); r2 = n; callk churn(r2); r4 = slen(s); halt r4
 * churn(n): i = 0; loop: g = "x" ++ "x"; i++; ret0 */
static const uint32_t c_main[] = {
    KQVM_ABX(KQVM_OP_LOADK, 3, 2),            /* 0 r3 = "ab" (K[2] of a_k) */
    KQVM_ABC(KQVM_OP_SCAT, 1, 3, 3),          /* 1 s = "abab" */
    KQVM_ABC(KQVM_OP_MOVE, 3, 0, 0),          /* 2 arg n at r3 (call at r2) */
    KQVM_ABX(KQVM_OP_CALLK, 2, 1),            /* 3 churn(n) */
    KQVM_ABC(KQVM_OP_SLEN, 4, 1, 0),          /* 4 */
    KQVM_ABC(KQVM_OP_HALT, 4, 0, 0),          /* 5 */
};
static const uint32_t c_churn[] = {
    KQVM_ASBX(KQVM_OP_LOADI, 1, 0),           /* 0 i */
    KQVM_ABC(KQVM_OP_JLEI, 0, 1, 4),          /* 1 if n <= i goto 6 */
    KQVM_ABX(KQVM_OP_LOADK, 2, 2),            /* 2 r2 = "ab" */
    KQVM_ABC(KQVM_OP_SCAT, 3, 2, 2),          /* 3 garbage */
    KQVM_ABC(KQVM_OP_ADDLK, 1, 1, 1),         /* 4 */
    KQVM_ASBX(KQVM_OP_JMP, 0, -5),            /* 5 goto 1 */
    KQVM_ABC(KQVM_OP_RET0, 0, 0, 0),          /* 6 */
};
static const kqvm_fn_t c_fns[] = {
    { c_main, 0, 6, 0, KQVM_TYPE_INT64, 1, 5, 0, 0, a_k, 3, NULL, 0, NULL, 0, NULL, 0 },
    { c_churn, 6, 7, 0, KQVM_TYPE_NONE, 1, 4, 0, 0, a_k, 3, NULL, 0, NULL, 0, NULL, 0 },
};

/* ---- D: a class with two parents (model B): references in both sub-objects traced,
 * the hidden word of the later parent kept, through collections and compactions.
 * main(n): d = new D; d.s = "ab" ++ "ab"; d.t = d.s ++ "ab"; d.v = n; churn n garbage strings;
 * halt slen(d.s) + slen(d.t) + d.v  -> 10 + n */
static kqvm_slot_t d_k[2];
static const uint32_t d_main[] = {
    KQVM_ABX(KQVM_OP_NEWOBJ, 1, 0),           /* 0 d = new D */
    KQVM_ABX(KQVM_OP_LOADK, 3, 1),            /* 1 r3 = "ab" */
    KQVM_ABC(KQVM_OP_SCAT, 2, 3, 3),          /* 2 "abab" */
    KQVM_ABC(KQVM_OP_SETF, 1, 3, 2),          /* 3 d.s = r2 */
    KQVM_ABC(KQVM_OP_SCAT, 2, 2, 3),          /* 4 "ababab" */
    KQVM_ABC(KQVM_OP_SETF, 1, 4, 2),          /* 5 d.t = r2 */
    KQVM_ABC(KQVM_OP_SETF, 1, 5, 0),          /* 6 d.v = n */
    KQVM_ASBX(KQVM_OP_LOADI, 6, 0),           /* 7 i */
    KQVM_ABC(KQVM_OP_JLEI, 0, 6, 3),          /* 8 if n <= i goto 12 */
    KQVM_ABC(KQVM_OP_SCAT, 7, 3, 3),          /* 9 garbage */
    KQVM_ABC(KQVM_OP_ADDLK, 6, 6, 1),         /* 10 */
    KQVM_ASBX(KQVM_OP_JMP, 0, -4),            /* 11 goto 8 */
    KQVM_ABC(KQVM_OP_GETF, 7, 1, 3),          /* 12 d.s */
    KQVM_ABC(KQVM_OP_SLEN, 7, 7, 0),          /* 13 */
    KQVM_ABC(KQVM_OP_GETF, 8, 1, 4),          /* 14 d.t */
    KQVM_ABC(KQVM_OP_SLEN, 8, 8, 0),          /* 15 */
    KQVM_ABC(KQVM_OP_ADDL, 7, 7, 8),          /* 16 */
    KQVM_ABC(KQVM_OP_GETF, 8, 1, 5),          /* 17 d.v */
    KQVM_ABC(KQVM_OP_ADDL, 7, 7, 8),          /* 18 */
    KQVM_ABC(KQVM_OP_HALT, 7, 0, 0),          /* 19 */
};
static const kqvm_fn_t d_fns[] = { { d_main, 0, 20, 0, KQVM_TYPE_INT64, 1, 9, 0, 0, d_k, 2, NULL, 0, NULL, 0, NULL, 0 } };

static kqvm_status_t run(kqvm_mem_t* mem, kqvm_cpu_t* cpu, kqvm_rtti_table_t* rtti, kqvm_vm_t* vm, kqvm_prog_t* prog, int64_t n) {
    prog->rtti = rtti;
    prog->fields = fields;
    prog->field_count = 6;
    if (!kqvm_vm_init(vm, cpu, prog)) {
        printf("  FAIL: kqvm_vm_init\n");
        failures++;
        return KQVM_STATUS_FAULTED;
    }
    (void)mem;
    vm->stack[0].tag = KQVM_TYPE_INT64;
    vm->stack[0].v.i = n;
    return kqvm_vm_run(vm, 0);
}

int main(void) {
    kqvm_mem_t mem;
    kqvm_cpu_t cpu;
    kqvm_rtti_table_t rtti;
    kqvm_vm_t vm;
    kqvm_prog_t prog;
    if (!kqvm_mem_init(&mem, 1u << 20, 64u << 10) || !kqvm_rtti_init(&rtti, 16)) {   /* 1 MiB: the garbage exceeds it many times */
        printf("FAIL: init\n");
        return 1;
    }
    kqvm_type_id_t point_fields[1] = { KQVM_TYPE_INT64 };
    kqvm_type_id_t pair_fields[2] = { KQVM_TYPE_STRING, KQVM_TYPE_INT64 };
    CHECK(kqvm_rtti_set_class(&rtti, POINT_CLASS, 0, NULL, 0, point_fields, 1, NULL, 0), "set_class");
    kqvm_rtti_set_array(&rtti, ARR_POINT, POINT_CLASS, 0);
    CHECK(kqvm_rtti_set_struct(&rtti, PAIR_STRUCT, 0, pair_fields, 2), "set_struct");
    CHECK(kqvm_rtti_type_size(&rtti, PAIR_STRUCT) == 16, "pair size %u", kqvm_rtti_type_size(&rtti, PAIR_STRUCT));
    kqvm_type_id_t str_field[1] = { KQVM_TYPE_STRING };
    kqvm_type_id_t ab_parents[2] = { A_CLASS, B_CLASS };
    CHECK(kqvm_rtti_set_class(&rtti, A_CLASS, 0, NULL, 0, str_field, 1, NULL, 0), "A");
    CHECK(kqvm_rtti_set_class(&rtti, B_CLASS, 0, NULL, 0, str_field, 1, NULL, 0), "B");
    CHECK(kqvm_rtti_set_class(&rtti, D_CLASS, 0, ab_parents, 2, point_fields, 1, NULL, 0), "D");
    CHECK(kqvm_rtti_class_size(&rtti, D_CLASS) == 40, "D size %u (model B: s @8, hidden @16, t @24, v @32)", kqvm_rtti_class_size(&rtti, D_CLASS));
    kqvm_rtti_freeze(&rtti);
    kqvm_cpu_init(&cpu, &mem, &rtti);
    memset(&prog, 0, sizeof prog);

    /* the constants: the pool strings stand in the heap for these tests (they are roots
     * through K[] only while an instruction reads them: keep them in a native root) */
    a_k[0].tag = KQVM_TYPE_UINT32; a_k[0].v.u = ARR_POINT;
    a_k[1].tag = KQVM_TYPE_UINT32; a_k[1].v.u = POINT_CLASS;
    a_k[2].tag = KQVM_TYPE_STRING; a_k[2].v.u = kqvm_cpu_alloc_string_result(&cpu, "ab", 2);
    b_k[0].tag = KQVM_TYPE_STRING; b_k[0].v.u = kqvm_cpu_alloc_string_result(&cpu, "x", 1);
    b_k[1].tag = KQVM_TYPE_STRING; b_k[1].v.u = kqvm_cpu_alloc_string_result(&cpu, "y", 1);
    d_k[0].tag = KQVM_TYPE_UINT32; d_k[0].v.u = D_CLASS;
    d_k[1] = a_k[2];                                   /* "ab", rooted below with the others */
    kqvm_cpu_root_push(&cpu, a_k[2].v.u);
    kqvm_cpu_root_push(&cpu, b_k[0].v.u);
    kqvm_cpu_root_push(&cpu, b_k[1].v.u);
    uint64_t collections_before = mem.gc.stats.gc_young_count;

    /* A */
    int64_t n = 10000;                           /* 10000 live Points (400 KiB) and as many garbage strings */
    prog.fns = a_fns; prog.fn_count = 1; prog.entry = 0;
    kqvm_status_t st = run(&mem, &cpu, &rtti, &vm, &prog, n);
    CHECK(st == KQVM_STATUS_HALTED, "A: status %d fault 0x%02X at word %ld", (int)st, vm.fault_opcode, (long)(vm.pc - vm.fn->code - 1));
    CHECK(cpu.halt_code == (int32_t)(n * (n - 1) / 2), "A: sum %d, expected %lld", cpu.halt_code, (long long)(n * (n - 1) / 2));
    CHECK(mem.gc.stats.gc_young_count > collections_before, "A: no collection ran (%llu)", (unsigned long long)mem.gc.stats.gc_young_count);
    kqvm_vm_free(&vm);

    /* B */
    collections_before = mem.gc.stats.gc_young_count;
    prog.fns = b_fns;
    st = run(&mem, &cpu, &rtti, &vm, &prog, 50000);
    CHECK(st == KQVM_STATUS_HALTED, "B: status %d fault 0x%02X at word %ld", (int)st, vm.fault_opcode, (long)(vm.pc - vm.fn->code - 1));
    CHECK(cpu.halt_code == 2, "B: slen %d", cpu.halt_code);
    {
        uint32_t len; const uint8_t* b = kqvm_string_bytes(&mem, kqvm_vm_root_slot(&vm, 5).v.u, &len);
        CHECK(b != NULL && len == 2 && memcmp(b, "xy", 2) == 0, "B: the struct's string survived: %.*s", (int)(b ? len : 0), b ? (const char*)b : "");
    }
    CHECK(mem.gc.stats.gc_young_count > collections_before, "B: no collection ran");
    kqvm_vm_free(&vm);

    /* C */
    collections_before = mem.gc.stats.gc_young_count;
    prog.fns = c_fns; prog.fn_count = 2;
    st = run(&mem, &cpu, &rtti, &vm, &prog, 50000);
    CHECK(st == KQVM_STATUS_HALTED, "C: status %d fault 0x%02X at word %ld", (int)st, vm.fault_opcode, (long)(vm.pc - vm.fn->code - 1));
    CHECK(cpu.halt_code == 4, "C: slen %d", cpu.halt_code);
    {
        uint32_t len; const uint8_t* b = kqvm_string_bytes(&mem, kqvm_vm_root_slot(&vm, 1).v.u, &len);
        CHECK(b != NULL && len == 4 && memcmp(b, "abab", 4) == 0, "C: the caller's string survived");
    }
    CHECK(mem.gc.stats.gc_young_count > collections_before, "C: no collection ran");
    kqvm_vm_free(&vm);

    /* D */
    collections_before = mem.gc.stats.gc_young_count;
    prog.fns = d_fns; prog.fn_count = 1;
    st = run(&mem, &cpu, &rtti, &vm, &prog, 50000);
    CHECK(st == KQVM_STATUS_HALTED, "D: status %d fault 0x%02X at word %ld", (int)st, vm.fault_opcode, (long)(vm.pc - vm.fn->code - 1));
    CHECK(cpu.halt_code == 50010, "D: %d, expected 50010 (both parents' strings alive)", cpu.halt_code);
    {
        uint64_t d_addr = kqvm_vm_root_slot(&vm, 1).v.u;
        uint64_t word = 0;
        memcpy(&word, mem.buf + d_addr + 16, 8);
        CHECK(word == KQVM_HIDDEN_WORD(16), "D: the hidden word of B at 16 reads 0x%llx", (unsigned long long)word);
    }
    CHECK(mem.gc.stats.gc_young_count > collections_before, "D: no collection ran");
    kqvm_vm_free(&vm);
#ifdef KQVM_GC_COMPACT_STRESS
    /* the stress build: compactions ran at kqvm's safepoint, the slots were patched
     * (the checks above read the objects after them) and the stack walk never gave up */
    CHECK(mem.gc.stats.compaction_count > 0, "compactstress: no compaction ran (%llu)", (unsigned long long)mem.gc.stats.compaction_count);
    CHECK(mem.gc.stats.stack_walk_fallbacks == 0, "compactstress: %llu stack walk fallback(s)", (unsigned long long)mem.gc.stats.stack_walk_fallbacks);
#endif

    kqvm_rtti_destroy(&rtti);
    kqvm_mem_destroy(&mem);
    if (failures == 0) {
        printf("test_vm_gc: all passed\n");
        return 0;
    }
    printf("test_vm_gc: %d failure(s)\n", failures);
    return 1;
}
