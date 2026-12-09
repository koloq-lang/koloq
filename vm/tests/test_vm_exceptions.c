/* test_vm_exceptions.c -- exceptions on the frame-register VM: the
 * static try table in word indexes, unwinding through the C call stack, EXC,
 * finally with the exception parked, the standard exceptions the VM raises
 * (division by zero, an index out of bounds, a nil object). Exit 0 = PASS.
 *
 * Classes: Base (message: string), Derived extends Base, Other extends Base, and
 * the VM's own koloq_division_by_zero_exception / koloq_index_out_of_bounds_exception
 * / koloq_null_pointer_exception, all with a `message` field.
 */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include "kqvm/vm.h"
#include "kqvm/memory.h"
#include "kqvm/cpu.h"

static int failures = 0;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; printf("  FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

#define BASE    ((kqvm_type_id_t)(KQVM_USER_TYPE_ID_START + 0))
#define DERIVED ((kqvm_type_id_t)(KQVM_USER_TYPE_ID_START + 1))
#define OTHER   ((kqvm_type_id_t)(KQVM_USER_TYPE_ID_START + 2))
#define DIVZERO ((kqvm_type_id_t)(KQVM_USER_TYPE_ID_START + 3))
#define OOB     ((kqvm_type_id_t)(KQVM_USER_TYPE_ID_START + 4))
#define NIL     ((kqvm_type_id_t)(KQVM_USER_TYPE_ID_START + 5))
#define ARR_I64 ((kqvm_type_id_t)(KQVM_USER_TYPE_ID_START + 6))

enum { S_BASE, S_DERIVED, S_OTHER, S_DIVZERO, S_OOB, S_NIL, S_MESSAGE, S_COUNT };
static const char* const strings[S_COUNT] = {
    "Base", "Derived", "Other", "koloq_division_by_zero_exception", "koloq_index_out_of_bounds_exception",
    "koloq_null_pointer_exception", "message",
};
static const kqvm_field_t fields[] = { { BASE, S_MESSAGE, 8, KQVM_TYPE_STRING } };   /* 0: Base.message */

static kqvm_slot_t k[4];   /* K[0] = DERIVED, K[1] = OTHER, K[2] = BASE, K[3] = array<int64> */

/* ---- 1: thrown in a callee, caught in the caller by a base-class clause ----------
 * main(): r1 = 0; try { callk thrower(); r1 = 100 } catch Other { r1 = 2 } catch Base { e = exc; r1 = 3 }; halt r1
 * thrower(): o = new Derived; throw o */
static const uint32_t p1_main[] = {
    KQVM_ASBX(KQVM_OP_LOADI, 1, 0),           /* 0 */
    KQVM_ABX(KQVM_OP_TRY, 0, 0),              /* 1 try region [2, 5) */
    KQVM_ABX(KQVM_OP_CALLK, 2, 1),            /* 2 thrower() */
    KQVM_ASBX(KQVM_OP_LOADI, 1, 100),         /* 3 */
    KQVM_ABC(KQVM_OP_TRYEND, 0, 0, 0),        /* 4 */
    KQVM_ASBX(KQVM_OP_JMP, 0, 5),             /* 5 goto 11 */
    KQVM_ASBX(KQVM_OP_LOADI, 1, 2),           /* 6 handler Other */
    KQVM_ASBX(KQVM_OP_JMP, 0, 3),             /* 7 goto 11 */
    KQVM_ABC(KQVM_OP_EXC, 3, 0, 0),           /* 8 handler Base: e = exc */
    KQVM_ASBX(KQVM_OP_LOADI, 1, 3),           /* 9 */
    KQVM_ASBX(KQVM_OP_JMP, 0, 0),             /* 10 goto 11 */
    KQVM_ABC(KQVM_OP_HALT, 1, 0, 0),          /* 11 */
};
static const uint32_t p1_thrower[] = {
    KQVM_ABX(KQVM_OP_NEWOBJ, 0, 0),           /* 12 o = new Derived */
    KQVM_ABC(KQVM_OP_THROW, 0, 0, 0),         /* 13 */
    KQVM_ABC(KQVM_OP_RET0, 0, 0, 0),          /* 14 */
};
static const kqvm_try_t p1_tries[] = { { 2, 5, 6, UINT32_MAX, OTHER }, { 2, 5, 8, UINT32_MAX, BASE } };
static const kqvm_fn_t p1_fns[] = {
    { p1_main, 0, 12, 0, KQVM_TYPE_INT64, 0, 4, 0, 0, k, 4, p1_tries, 2, NULL, 0, NULL, 0 },
    { p1_thrower, 12, 3, 0, KQVM_TYPE_NONE, 0, 1, 0, 0, k, 4, NULL, 0, NULL, 0, NULL, 0 },
};

/* ---- 2: finally on the exception path, then the outer handler ------------------
 * main(): r1 = 0; try { try { throw new Other } finally { r1 += 10 } } catch Base { r1 += 1 }; halt r1  -> 11
 * and 3: the same finally on the normal path (no throw) -> 10 */
static const uint32_t p2_main[] = {
    KQVM_ASBX(KQVM_OP_LOADI, 1, 0),           /* 0 */
    KQVM_ABX(KQVM_OP_TRY, 0, 1),              /* 1 outer [2, 10) */
    KQVM_ABX(KQVM_OP_TRY, 0, 0),              /* 2 inner [3, 6), finally at 7 */
    KQVM_ABX(KQVM_OP_NEWOBJ, 2, 1),           /* 3 new Other */
    KQVM_ABC(KQVM_OP_THROW, 2, 0, 0),         /* 4 */
    KQVM_ABC(KQVM_OP_TRYEND, 0, 0, 0),        /* 5 */
    KQVM_ASBX(KQVM_OP_JMP, 0, 0),             /* 6 (normal path falls into the finally) */
    KQVM_ABX(KQVM_OP_FINALLY, 0, 0),          /* 7 finally of try 0 */
    KQVM_ABC(KQVM_OP_ADDLK, 1, 1, 10),        /* 8 */
    KQVM_ABC(KQVM_OP_FINALLYEND, 0, 0, 0),    /* 9 (rethrows the parked exception) */
    KQVM_ABC(KQVM_OP_TRYEND, 0, 0, 0),        /* 10 */
    KQVM_ASBX(KQVM_OP_JMP, 0, 1),             /* 11 goto 13 */
    KQVM_ABC(KQVM_OP_ADDLK, 1, 1, 1),         /* 12 outer handler */
    KQVM_ABC(KQVM_OP_HALT, 1, 0, 0),          /* 13 */
};
static const kqvm_try_t p2_tries[] = { { 3, 6, 10, 7, 0 }, { 2, 11, 12, UINT32_MAX, BASE } };
/* the inner try has no catch clause of its own: its "handler" is never used (exc_type 0 would
 * catch all -- so the inner entry's type is set to a type nothing derives from) */
static kqvm_try_t p2_tries_fixed[2];
static const kqvm_fn_t p2_fns[] = { { p2_main, 0, 14, 0, KQVM_TYPE_INT64, 0, 3, 0, 0, k, 4, p2_tries_fixed, 2, NULL, 0, NULL, 0 } };
static const uint32_t p3_main[] = {           /* no throw: 1 then the finally's 10, the outer handler never runs */
    KQVM_ASBX(KQVM_OP_LOADI, 1, 0),           /* 0 */
    KQVM_ABX(KQVM_OP_TRY, 0, 1),              /* 1 */
    KQVM_ABX(KQVM_OP_TRY, 0, 0),              /* 2 */
    KQVM_ABC(KQVM_OP_ADDLK, 1, 1, 1),         /* 3 */
    KQVM_ABC(KQVM_OP_NOP, 0, 0, 0),           /* 4 */
    KQVM_ABC(KQVM_OP_TRYEND, 0, 0, 0),        /* 5 */
    KQVM_ASBX(KQVM_OP_JMP, 0, 0),             /* 6 */
    KQVM_ABX(KQVM_OP_FINALLY, 0, 0),          /* 7 */
    KQVM_ABC(KQVM_OP_ADDLK, 1, 1, 10),        /* 8 */
    KQVM_ABC(KQVM_OP_FINALLYEND, 0, 0, 0),    /* 9 */
    KQVM_ABC(KQVM_OP_TRYEND, 0, 0, 0),        /* 10 */
    KQVM_ASBX(KQVM_OP_JMP, 0, 1),             /* 11 */
    KQVM_ABC(KQVM_OP_ADDLK, 1, 1, 100),       /* 12 outer handler: must not run */
    KQVM_ABC(KQVM_OP_HALT, 1, 0, 0),          /* 13 */
};
static const kqvm_fn_t p3_fns[] = { { p3_main, 0, 14, 0, KQVM_TYPE_INT64, 0, 3, 0, 0, k, 4, p2_tries_fixed, 2, NULL, 0, NULL, 0 } };

/* ---- 4: uncaught: the run ends FAULTED with the exception recorded ------------- */
static const uint32_t p4_main[] = { KQVM_ABX(KQVM_OP_NEWOBJ, 0, 1), KQVM_ABC(KQVM_OP_THROW, 0, 0, 0), KQVM_ABC(KQVM_OP_HALT, 0, 0, 0) };
static const kqvm_fn_t p4_fns[] = { { p4_main, 0, 3, 0, KQVM_TYPE_INT64, 0, 1, 0, 0, k, 4, NULL, 0, NULL, 0, NULL, 0 } };

/* ---- 5: the VM's own exceptions: 1 / 0, a[5] of a 2-element array, nil.x, each caught by type --
 * main(): r1 = 0; try { r2 = 1; r3 = 0; r4 = r2 / r3 } catch divzero { r1 += 1 };
 *         a = [7, 8]; try { r5 = 5; r6 = a[r5] } catch oob { r1 += 10 };
 *         r7 = nil; try { r8 = r7.message } catch nil { r1 += 100 }; halt r1  -> 111 */
static const uint32_t p5_main[] = {
    KQVM_ASBX(KQVM_OP_LOADI, 1, 0),           /* 0 */
    KQVM_ABX(KQVM_OP_TRY, 0, 0),              /* 1 [2, 5) */
    KQVM_ASBX(KQVM_OP_LOADI, 2, 1),           /* 2 */
    KQVM_ASBX(KQVM_OP_LOADI, 3, 0),           /* 3 */
    KQVM_ABC(KQVM_OP_DIVL, 4, 2, 3),          /* 4 */
    KQVM_ABC(KQVM_OP_TRYEND, 0, 0, 0),        /* 5 */
    KQVM_ASBX(KQVM_OP_JMP, 0, 1),             /* 6 goto 8 */
    KQVM_ABC(KQVM_OP_ADDLK, 1, 1, 1),         /* 7 handler divzero */
    KQVM_ASBX(KQVM_OP_LOADI, 9, 0),           /* 8 */
    KQVM_ABC(KQVM_OP_NEWARR, 10, 3, 9),       /* 9 a = [] */
    KQVM_ASBX(KQVM_OP_LOADI, 9, 7), KQVM_ABC(KQVM_OP_APUSH, 10, 9, 0),     /* 10-11 */
    KQVM_ASBX(KQVM_OP_LOADI, 9, 8), KQVM_ABC(KQVM_OP_APUSH, 10, 9, 0),     /* 12-13 */
    KQVM_ABX(KQVM_OP_TRY, 0, 1),              /* 14 [15, 18) */
    KQVM_ASBX(KQVM_OP_LOADI, 5, 5),           /* 15 */
    KQVM_ABC(KQVM_OP_GETI, 6, 10, 5),         /* 16 */
    KQVM_ABC(KQVM_OP_NOP, 0, 0, 0),           /* 17 */
    KQVM_ABC(KQVM_OP_TRYEND, 0, 0, 0),        /* 18 */
    KQVM_ASBX(KQVM_OP_JMP, 0, 1),             /* 19 goto 21 */
    KQVM_ABC(KQVM_OP_ADDLK, 1, 1, 10),        /* 20 handler oob */
    KQVM_ASBX(KQVM_OP_LOADI, 7, 0),           /* 21 r7 = nil (an int 0: the slot's value is what counts) */
    KQVM_ABX(KQVM_OP_TRY, 0, 2),              /* 22 [23, 25) */
    KQVM_ABC(KQVM_OP_GETF, 8, 7, 0),          /* 23 r8 = r7.message */
    KQVM_ABC(KQVM_OP_NOP, 0, 0, 0),           /* 24 */
    KQVM_ABC(KQVM_OP_TRYEND, 0, 0, 0),        /* 25 */
    KQVM_ASBX(KQVM_OP_JMP, 0, 1),             /* 26 goto 28 */
    KQVM_ABC(KQVM_OP_ADDLK, 1, 1, 100),       /* 27 handler nil */
    KQVM_ABC(KQVM_OP_HALT, 1, 0, 0),          /* 28 */
};
static const kqvm_try_t p5_tries[] = { { 2, 5, 7, UINT32_MAX, DIVZERO }, { 15, 18, 20, UINT32_MAX, OOB }, { 23, 25, 27, UINT32_MAX, NIL } };
static const kqvm_fn_t p5_fns[] = { { p5_main, 0, 29, 0, KQVM_TYPE_INT64, 0, 11, 0, 0, k, 4, p5_tries, 3, NULL, 0, NULL, 0 } };

int main(void) {
    kqvm_mem_t mem;
    kqvm_cpu_t cpu;
    kqvm_rtti_table_t rtti;
    kqvm_vm_t vm;
    kqvm_prog_t prog;
    if (!kqvm_mem_init(&mem, 4u << 20, 1u << 20) || !kqvm_rtti_init(&rtti, 16)) {
        printf("FAIL: init\n");
        return 1;
    }
    kqvm_rtti_reserve_strings(&rtti, S_COUNT);
    for (unsigned i = 0; i < S_COUNT; i++) kqvm_rtti_set_string(&rtti, i, (const uint8_t*)strings[i], (uint32_t)strlen(strings[i]));
    kqvm_type_id_t message_field[1] = { KQVM_TYPE_STRING };
    kqvm_type_id_t base_parent[1] = { BASE };
    CHECK(kqvm_rtti_set_class(&rtti, BASE, S_BASE, NULL, 0, message_field, 1, NULL, 0), "Base");
    CHECK(kqvm_rtti_set_class(&rtti, DERIVED, S_DERIVED, base_parent, 1, NULL, 0, NULL, 0), "Derived");
    CHECK(kqvm_rtti_set_class(&rtti, OTHER, S_OTHER, base_parent, 1, NULL, 0, NULL, 0), "Other");
    CHECK(kqvm_rtti_set_class(&rtti, DIVZERO, S_DIVZERO, NULL, 0, message_field, 1, NULL, 0), "divzero");
    CHECK(kqvm_rtti_set_class(&rtti, OOB, S_OOB, NULL, 0, message_field, 1, NULL, 0), "oob");
    CHECK(kqvm_rtti_set_class(&rtti, NIL, S_NIL, NULL, 0, message_field, 1, NULL, 0), "nil");
    kqvm_rtti_set_field_meta(&rtti, BASE, 0, S_MESSAGE, 0);
    kqvm_rtti_set_field_meta(&rtti, DIVZERO, 0, S_MESSAGE, 0);
    kqvm_rtti_set_field_meta(&rtti, OOB, 0, S_MESSAGE, 0);
    kqvm_rtti_set_field_meta(&rtti, NIL, 0, S_MESSAGE, 0);
    kqvm_rtti_set_array(&rtti, ARR_I64, KQVM_TYPE_INT64, 0);
    kqvm_rtti_freeze(&rtti);
    kqvm_cpu_init(&cpu, &mem, &rtti);
    k[0].tag = KQVM_TYPE_UINT32; k[0].v.u = DERIVED;
    k[1].tag = KQVM_TYPE_UINT32; k[1].v.u = OTHER;
    k[2].tag = KQVM_TYPE_UINT32; k[2].v.u = BASE;
    k[3].tag = KQVM_TYPE_UINT32; k[3].v.u = ARR_I64;
    p2_tries_fixed[0] = p2_tries[0]; p2_tries_fixed[0].exc_type = ARR_I64;   /* no clause matches: finally only */
    p2_tries_fixed[1] = p2_tries[1];
    memset(&prog, 0, sizeof prog);
    prog.rtti = &rtti; prog.fields = fields; prog.field_count = 1;

    struct { const char* name; const kqvm_fn_t* fns; uint32_t count; kqvm_status_t status; int halt; } cases[] = {
        { "callee throw, caught by base clause", p1_fns, 2, KQVM_STATUS_HALTED, 3 },
        { "finally on the exception path", p2_fns, 1, KQVM_STATUS_HALTED, 11 },
        { "finally on the normal path", p3_fns, 1, KQVM_STATUS_HALTED, 11 },
        { "uncaught", p4_fns, 1, KQVM_STATUS_FAULTED, 0 },
        { "the VM's own exceptions", p5_fns, 1, KQVM_STATUS_HALTED, 111 },
    };
    for (unsigned c = 0; c < sizeof cases / sizeof cases[0]; c++) {
        prog.fns = cases[c].fns; prog.fn_count = cases[c].count; prog.entry = 0;
        CHECK(kqvm_vm_init(&vm, &cpu, &prog), "%s: init", cases[c].name);
        kqvm_status_t st = kqvm_vm_run(&vm, 0);
        CHECK(st == cases[c].status, "%s: status %d, fault 0x%02X at word %ld of fn %ld", cases[c].name, (int)st, vm.fault_opcode,
              (long)(vm.pc - vm.fn->code - 1), (long)(vm.fn - prog.fns));
        if (cases[c].status == KQVM_STATUS_HALTED) {
            CHECK(cpu.halt_code == cases[c].halt, "%s: halt %d, expected %d", cases[c].name, cpu.halt_code, cases[c].halt);
        } else {
            kqvm_type_id_t t = 0;
            CHECK(vm.uncaught != 0 && kqvm_heap_object_type_at(&mem, vm.uncaught, &t) && t == OTHER, "%s: uncaught %llu type %u", cases[c].name,
                  (unsigned long long)vm.uncaught, t);
            CHECK(cpu.last_uncaught_exc_addr == vm.uncaught, "%s: recorded on the CPU", cases[c].name);
        }
        if (c == 0 && st == KQVM_STATUS_HALTED) {
            kqvm_type_id_t t = 0;
            kqvm_slot_t e = kqvm_vm_root_slot(&vm, 3);
            CHECK(e.tag == DERIVED && kqvm_heap_object_type_at(&mem, e.v.u, &t) && t == DERIVED, "exc: tag %u", e.tag);
            CHECK(vm.depth == 0, "the thrower's frame was popped (depth %zu)", vm.depth);
        }
        if (c == 4 && st == KQVM_STATUS_HALTED) {
            uint32_t len; const uint8_t* b;
            int64_t off = -1;
            kqvm_slot_t e = vm.regs[0];
            CHECK(e.tag == NIL, "last exception is the nil one: tag %u", e.tag);
            CHECK(kqvm_rtti_field_offset_by_name(&rtti, NIL, "message", &off) && off == 8, "message offset %lld", (long long)off);
            uint64_t str; memcpy(&str, mem.buf + e.v.u + 8, 8);
            b = kqvm_string_bytes(&mem, str, &len);
            CHECK(b != NULL && len > 0 && memcmp(b, "null reference", len) == 0, "message: %.*s", (int)(b ? len : 0), b ? (const char*)b : "");
        }
        kqvm_vm_free(&vm);
    }

    kqvm_rtti_destroy(&rtti);
    kqvm_mem_destroy(&mem);
    if (failures == 0) {
        printf("test_vm_exceptions: all passed\n");
        return 0;
    }
    printf("test_vm_exceptions: %d failure(s)\n", failures);
    return 1;
}
