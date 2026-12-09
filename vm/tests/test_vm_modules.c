/* test_vm_modules.c -- modules and function references on the frame-register VM
 * (doc/format/kqd.md): a program (module 0) and a library
 * (module 1) loaded beside it, each with its functions, fields and RTTI globals;
 * a function reference packs the module's id and the function's index
 * (KQVM_FNREF), `callr` runs a function of any module, a library function calls
 * back a program function through a reference it received, a library class's
 * virtual method is reached through `callm` from the program, the library's
 * global is stored through the library's own RTTI. Exit 0 = PASS.
 *
 * Library L: class Lib { x : int64; virtual get() -> int64 { x } };
 *   make(v) -> Lib { g = v; o = new Lib; o.x = v; return o }   (g: L's global)
 *   twice(f, v) -> int64 { return f(v) + f(v) }
 * Program P: double(v) -> int64 { v + v }
 *   main: o = make(21); r3 = o.get(); r4 = twice(double, 5); halt r3 + r4 -> 21 + 20 = 41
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

#define LIB_CLASS ((kqvm_type_id_t)(KQVM_USER_TYPE_ID_START + 0))
enum { S_LIB, S_GET, S_LIB_GET, S_MAKE, S_TWICE, S_DOUBLE, S_MAIN, S_COUNT };
static const char* const strings[S_COUNT] = { "Lib", "get", "Lib@get", "make", "twice", "double", "main" };

/* the library's fields table: 0 Lib.x */
static const kqvm_field_t l_fields[] = { { LIB_CLASS, 0, 8, KQVM_TYPE_INT64 } };
static kqvm_slot_t l_k[1];                     /* K[0] Lib */
static const uint32_t l_make[] = {            /* make(v): storeg g = v; o = new Lib; o.x = v; ret o */
    KQVM_ABX(KQVM_OP_STOREG, 0, 0),           /* 0 g = v */
    KQVM_ABX(KQVM_OP_NEWOBJ, 1, 0),           /* 1 o = new Lib */
    KQVM_ABC(KQVM_OP_SETF, 1, 0, 0),          /* 2 o.x = v */
    KQVM_ABC(KQVM_OP_RET, 1, 0, 0),           /* 3 */
};
static const uint32_t l_get[] = { KQVM_ABC(KQVM_OP_GETF, 1, 0, 0), KQVM_ABC(KQVM_OP_RET, 1, 0, 0) };
static const uint32_t l_twice[] = {           /* twice(f, v): r3 = v; r2 = f(r3) [call at r2]; r5 = v; r4 = f(r5); ret r2 + r4 */
    KQVM_ABC(KQVM_OP_MOVE, 3, 1, 0),          /* 0 */
    KQVM_ABC(KQVM_OP_CALLR, 2, 0, 0),         /* 1 r2 = f(v): callr A=2 (window at r3), B=0 (f) */
    KQVM_ABC(KQVM_OP_MOVE, 5, 1, 0),          /* 2 */
    KQVM_ABC(KQVM_OP_CALLR, 4, 0, 0),         /* 3 r4 = f(v) */
    KQVM_ABC(KQVM_OP_ADDL, 2, 2, 4),          /* 4 */
    KQVM_ABC(KQVM_OP_RET, 2, 0, 0),           /* 5 */
};
static kqvm_prog_t lib_prog;                  /* module 1 */
static const kqvm_fn_t l_fns[] = {
    { l_make, 0, 4, S_MAKE, LIB_CLASS, 1, 2, 0, 0, l_k, 1, NULL, 0, NULL, 0, &lib_prog, 0 },
    { l_get, 4, 2, S_LIB_GET, KQVM_TYPE_INT64, 1, 2, 0, 0, NULL, 0, NULL, 0, NULL, 0, &lib_prog, 0 },
    { l_twice, 6, 6, S_TWICE, KQVM_TYPE_INT64, 2, 6, 0, 0, NULL, 0, NULL, 0, NULL, 0, &lib_prog, 0 },
};

/* the program: K[0] make, K[1] twice, K[2] Lib (for callm's class), K[3] fn double */
static kqvm_slot_t p_k[4];
static const uint32_t p_double[] = { KQVM_ABC(KQVM_OP_ADDL, 1, 0, 0), KQVM_ABC(KQVM_OP_RET, 1, 0, 0) };
static const uint32_t p_main[] = {
    KQVM_ASBX(KQVM_OP_LOADI, 2, 21),          /* 0 arg */
    KQVM_ABX(KQVM_OP_LOADK, 5, 0),            /* 1 r5 = make */
    KQVM_ABC(KQVM_OP_CALLR, 1, 5, 0),         /* 2 o = make(21): window at r2 */
    KQVM_ABC(KQVM_OP_MOVE, 4, 1, 0),          /* 3 */
    KQVM_ABX(KQVM_OP_CALLM, 3, 0),            /* 4 r3 = o.get() (slot 0 of Lib) */
    KQVM_ABX(KQVM_OP_LOADFN, 5, 1),           /* 5 r5 = double (a reference of module 0) */
    KQVM_ASBX(KQVM_OP_LOADI, 6, 5),           /* 6 */
    KQVM_ABX(KQVM_OP_LOADK, 7, 1),            /* 7 r7 = twice */
    KQVM_ABC(KQVM_OP_CALLR, 4, 7, 0),         /* 8 r4 = twice(double, 5): window at r5 */
    KQVM_ABC(KQVM_OP_ADDL, 3, 3, 4),          /* 9 */
    KQVM_ABC(KQVM_OP_HALT, 3, 0, 0),          /* 10 */
};
static kqvm_prog_t prog;                      /* module 0 */
static const kqvm_fn_t p_fns[] = {
    { p_main, 0, 11, S_MAIN, KQVM_TYPE_INT64, 0, 8, 0, 0, p_k, 4, NULL, 0, NULL, 0, &prog, 0 },
    { p_double, 11, 2, S_DOUBLE, KQVM_TYPE_INT64, 1, 2, 0, 0, NULL, 0, NULL, 0, NULL, 0, &prog, 0 },
};
static const kqvm_prog_t* modules[2];

int main(void) {
    kqvm_mem_t mem;
    kqvm_cpu_t cpu;
    kqvm_rtti_table_t rtti, lib_rtti;
    if (!kqvm_mem_init(&mem, 4u << 20, 1u << 20) || !kqvm_rtti_init(&rtti, 16) || !kqvm_rtti_init(&lib_rtti, 4)) {
        printf("FAIL: init\n");
        return 1;
    }
    /* the program's table knows the types (the loader imports a library's); the
     * library's own table holds its functions' names and its global */
    kqvm_rtti_reserve_strings(&rtti, S_COUNT);
    for (unsigned i = 0; i < S_COUNT; i++) kqvm_rtti_set_string(&rtti, i, (const uint8_t*)strings[i], (uint32_t)strlen(strings[i]));
    kqvm_rtti_reserve_strings(&lib_rtti, S_COUNT);
    for (unsigned i = 0; i < S_COUNT; i++) kqvm_rtti_set_string(&lib_rtti, i, (const uint8_t*)strings[i], (uint32_t)strlen(strings[i]));
    kqvm_type_id_t one_i64[1] = { KQVM_TYPE_INT64 };
    kqvm_method_desc_t m[1];
    memset(m, 0, sizeof m);
    m[0].name_idx = S_GET; m[0].modifiers = KQVM_MODIFIER_VIRTUAL;
    CHECK(kqvm_rtti_set_class(&rtti, LIB_CLASS, S_LIB, NULL, 0, one_i64, 1, m, 1), "Lib");
    kqvm_rtti_freeze(&rtti);
    /* the library's global `g`: an int64 at byte 64 of the memory image (the test owns it) */
    kqvm_global_desc_t lib_globals[1] = { { 64, KQVM_TYPE_INT64, 8, 0, 0 } };
    /* its bytes committed, as the loader does (kqvm_mem_commit_fixed -- a no-op on POSIX,
     * where an untouched page of the arena is there all the same) */
    CHECK(kqvm_mem_commit_fixed(&mem, 72), "commit the global");
    lib_rtti.globals = lib_globals;
    lib_rtti.global_count = 1;
    kqvm_cpu_init(&cpu, &mem, &rtti);

    l_k[0].tag = KQVM_TYPE_UINT32; l_k[0].v.u = LIB_CLASS;
    memset(&lib_prog, 0, sizeof lib_prog);
    lib_prog.fns = l_fns; lib_prog.fn_count = 3; lib_prog.entry = 0;
    lib_prog.fields = l_fields; lib_prog.field_count = 1;
    lib_prog.rtti = &lib_rtti;
    lib_prog.id = 1;

    p_k[0].tag = KQVM_TYPE_ADDRESS; p_k[0].v.u = KQVM_FNREF(1, 0);   /* make */
    p_k[1].tag = KQVM_TYPE_ADDRESS; p_k[1].v.u = KQVM_FNREF(1, 2);   /* twice */
    p_k[2].tag = KQVM_TYPE_UINT32; p_k[2].v.u = LIB_CLASS;
    p_k[3].tag = KQVM_TYPE_ADDRESS; p_k[3].v.u = KQVM_FNREF(0, 1);   /* double */
    memset(&prog, 0, sizeof prog);
    prog.fns = p_fns; prog.fn_count = 2; prog.entry = 0;
    prog.rtti = &rtti;
    prog.id = 0;
    modules[0] = &prog; modules[1] = &lib_prog;
    prog.modules = modules; prog.module_count = 2;
    lib_prog.modules = modules; lib_prog.module_count = 2;

    kqvm_vm_t vm;
    CHECK(kqvm_vm_init(&vm, &cpu, &prog), "init");
    CHECK(kqvm_vm_resolve_fnref(&vm, KQVM_FNREF(1, 2)) == &l_fns[2], "resolve a library function");
    CHECK(kqvm_vm_resolve_fnref(&vm, KQVM_FNREF(2, 0)) == NULL && kqvm_vm_resolve_fnref(&vm, KQVM_FNREF(1, 3)) == NULL, "unknown module or index");
    CHECK(kqvm_vm_fnref_of(&vm, &l_fns[1]) == KQVM_FNREF(1, 1) && kqvm_vm_fnref_of(&vm, &p_fns[1]) == KQVM_FNREF(0, 1), "fnref_of");
    kqvm_status_t st = kqvm_vm_run(&vm, 0);
    CHECK(st == KQVM_STATUS_HALTED, "status %d, fault 0x%02X at word %ld", (int)st, vm.fault_opcode, (long)(vm.pc - vm.fn->code - 1));
    CHECK(cpu.halt_code == 41, "halt %d, expected 41 (21 + 20)", cpu.halt_code);
    CHECK(kqvm_vm_root_slot(&vm, 5).tag == KQVM_TYPE_ADDRESS && kqvm_vm_root_slot(&vm, 5).v.u == KQVM_FNREF(0, 1),
          "loadfn packs module 0: 0x%llx", (unsigned long long)kqvm_vm_root_slot(&vm, 5).v.u);
    {
        int64_t g = 0; memcpy(&g, mem.buf + 64, 8);
        CHECK(g == 21, "the library's global through its own RTTI: %lld", (long long)g);
        CHECK(kqvm_vm_root_slot(&vm, 1).tag == LIB_CLASS, "make's result tagged Lib: %u", kqvm_vm_root_slot(&vm, 1).tag);
    }
    kqvm_vm_free(&vm);
    lib_rtti.globals = NULL; lib_rtti.global_count = 0;
    kqvm_rtti_destroy(&lib_rtti);
    kqvm_rtti_destroy(&rtti);
    kqvm_mem_destroy(&mem);
    if (failures == 0) {
        printf("test_vm_modules: all passed\n");
        return 0;
    }
    printf("test_vm_modules: %d failure(s)\n", failures);
    return 1;
}
