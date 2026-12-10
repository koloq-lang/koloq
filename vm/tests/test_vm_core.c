/* test_vm_core.c -- the frame-register VM: the scalar families.
 *
 * Programs are built in memory with the KQVM_ABC/ABX/ASBX word macros (doc/format/opcodes.md);
 * each test runs one and reads its result in the entry window. Exit 0 = PASS.
 */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include "kqvm/vm.h"
#include "kqvm/memory.h"
#include "kqvm/cpu.h"
#include "kqvm/kit.h"
#include "kqvm/pal.h"

static int failures = 0;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; printf("  FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static kqvm_mem_t g_mem;
static kqvm_cpu_t g_cpu;

/* Runs `prog` with `argc` int64 arguments in the entry window; returns the VM's status
 * and leaves the entry window readable through `vm`. */
static kqvm_status_t run_program(kqvm_vm_t* vm, const kqvm_prog_t* prog, const int64_t* args, unsigned argc) {
    if (!kqvm_vm_init(vm, &g_cpu, prog)) {
        printf("  FAIL: kqvm_vm_init\n");
        failures++;
        return KQVM_STATUS_FAULTED;
    }
    for (unsigned i = 0; i < argc; i++) {
        vm->stack[i].tag = KQVM_TYPE_INT64;
        vm->stack[i].v.i = args[i];
    }
    kqvm_status_t st = kqvm_vm_run(vm, 0);
    return st;
}

/* ---- fib: the recursion of cmp_fib --------------------------------------- */
/* main(n in slot 0): r2 = n; callk r1 fib; halt r1 */
static const uint32_t fib_main[] = {
    KQVM_ABC(KQVM_OP_MOVE, 2, 0, 0),
    KQVM_ABX(KQVM_OP_CALLK, 1, 1),
    KQVM_ABC(KQVM_OP_HALT, 1, 0, 0),
};
/* fib(n in slot 0): if n >= 2 goto 3; ret n; r3 = n-1; r2 = fib(r3); r5 = n-2; r4 = fib(r5); r0 = r2+r4; ret r0 */
static const uint32_t fib_fn[] = {
    KQVM_ABC(KQVM_OP_JGEIK, 0, 2, 1),         /* 0: if n >= 2 goto 2 */
    KQVM_ABC(KQVM_OP_RET, 0, 0, 0),           /* 1 */
    KQVM_ABC(KQVM_OP_ADDLK, 3, 0, -1),        /* 2 */
    KQVM_ABX(KQVM_OP_CALLK, 2, 1),            /* 3 */
    KQVM_ABC(KQVM_OP_ADDLK, 5, 0, -2),        /* 4 */
    KQVM_ABX(KQVM_OP_CALLK, 4, 1),            /* 5 */
    KQVM_ABC(KQVM_OP_ADDL, 0, 2, 4),          /* 6 */
    KQVM_ABC(KQVM_OP_RET, 0, 0, 0),           /* 7 */
};
static const kqvm_fn_t fib_fns[] = {
    { fib_main, 0, 3, 0, KQVM_TYPE_INT64, 1, 3, 0, 0, NULL, 0, NULL, 0, NULL, 0, NULL, 0 },
    { fib_fn, 3, 8, 0, KQVM_TYPE_INT64, 1, 6, 0, 0, NULL, 0, NULL, 0, NULL, 0, NULL, 0 },
};
static const kqvm_prog_t fib_prog = { .fns = fib_fns, .fn_count = 2 };

/* ---- loop: cmp_loop, sum += i & 7 ------------------------------------------ */
static const uint32_t loop_main[] = {
    KQVM_ASBX(KQVM_OP_LOADI, 1, 0),           /* 0: sum = 0 */
    KQVM_ASBX(KQVM_OP_LOADI, 2, 0),           /* 1: i = 0 */
    KQVM_ABC(KQVM_OP_JLEI, 0, 2, 4),          /* 2: if n <= i goto 7 */
    KQVM_ABC(KQVM_OP_ANDLK, 3, 2, 7),         /* 3 */
    KQVM_ABC(KQVM_OP_ADDL, 1, 1, 3),          /* 4 */
    KQVM_ABC(KQVM_OP_ADDLK, 2, 2, 1),         /* 5 */
    KQVM_ASBX(KQVM_OP_JMP, 0, -5),             /* 6: goto 2 */
    KQVM_ABC(KQVM_OP_HALT, 1, 0, 0),          /* 7 */
};
static const kqvm_fn_t loop_fns[] = { { loop_main, 0, 8, 0, KQVM_TYPE_INT64, 1, 4, 0, 0, NULL, 0, NULL, 0, NULL, 0, NULL, 0 } };
static const kqvm_prog_t loop_prog = { .fns = loop_fns, .fn_count = 1 };

/* ---- the integer widths: wraps, narrow, unsigned ----------------------------- */
static const kqvm_slot_t widths_k[] = {
    { KQVM_TYPE_INT32, 0, { .i = 2147483647 } },        /* K[0] = INT32_MAX */
    { KQVM_TYPE_INT64, 0, { .i = 9223372036854775807LL } },  /* K[1] = INT64_MAX */
    { KQVM_TYPE_INT32, 0, { .i = 127 } },               /* K[2] */
    { KQVM_TYPE_UINT32, 0, { .i = 4294967295LL } },     /* K[3] = UINT32_MAX */
    { KQVM_TYPE_FLOAT64, 0, { .f = 2.5 } },             /* K[4] */
};
static const uint32_t widths_main[] = {
    KQVM_ABX(KQVM_OP_LOADK, 0, 0), KQVM_ABC(KQVM_OP_ADDIK, 0, 0, 1),          /* r0 = INT32_MAX + 1 -> INT32_MIN */
    KQVM_ABX(KQVM_OP_LOADK, 1, 1), KQVM_ABC(KQVM_OP_ADDLK, 1, 1, 1),          /* r1 = INT64_MAX + 1 -> INT64_MIN */
    KQVM_ABX(KQVM_OP_LOADK, 2, 2), KQVM_ABC(KQVM_OP_ADDIK, 2, 2, 1),
    KQVM_ABC(KQVM_OP_NARROW, 2, 2, KQVM_TYPE_INT8),                              /* r2 = int8(127 + 1) -> -128 */
    KQVM_ABX(KQVM_OP_LOADK, 3, 3), KQVM_ASBX(KQVM_OP_LOADI, 4, 2),
    KQVM_ABC(KQVM_OP_DIVU32, 3, 3, 4),                                          /* r3 = UINT32_MAX / 2 unsigned */
    KQVM_ASBX(KQVM_OP_LOADI, 5, -7), KQVM_ASBX(KQVM_OP_LOADI, 6, 2),
    KQVM_ABC(KQVM_OP_FDIVI, 5, 5, 6),                                           /* r5 = floor(-7 / 2) = -4 */
    KQVM_ABX(KQVM_OP_LOADK, 6, 4), KQVM_ABC(KQVM_OP_MULF, 6, 6, 6),             /* r6 = 2.5 * 2.5 */
    KQVM_ABC(KQVM_OP_NARROW, 7, 6, KQVM_TYPE_FLOAT32),                           /* r7 = float32(6.25) */
    KQVM_ASBX(KQVM_OP_LOADI, 8, 0),
    KQVM_ABC(KQVM_OP_HALT, 8, 0, 0),
};
static const kqvm_fn_t widths_fns[] = { { widths_main, 0, 17, 0, KQVM_TYPE_INT64, 0, 9, 0, 0, widths_k, 5, NULL, 0, NULL, 0, NULL, 0 } };
static const kqvm_prog_t widths_prog = { .fns = widths_fns, .fn_count = 1 };

/* ---- a fault: division by zero, and an unimplemented opcode ------------------ */
static const uint32_t divz_main[] = { KQVM_ASBX(KQVM_OP_LOADI, 0, 1), KQVM_ASBX(KQVM_OP_LOADI, 1, 0), KQVM_ABC(KQVM_OP_DIVL, 0, 0, 1), KQVM_ABC(KQVM_OP_HALT, 0, 0, 0) };
static const kqvm_fn_t divz_fns[] = { { divz_main, 0, 4, 0, KQVM_TYPE_INT64, 0, 2, 0, 0, NULL, 0, NULL, 0, NULL, 0, NULL, 0 } };
static const kqvm_prog_t divz_prog = { .fns = divz_fns, .fn_count = 1 };

/* ---- the installed toolchain: its prefix, and the variables set from it ----------- */

/* <tmp>/<name>, malloc'd. */
static char* kit_tmp_path(const char* name) {
    char* base = pal_env_get("TMPDIR");
    if (base == NULL || base[0] == '\0') {
        pal_free(base);
        base = pal_env_get("TEMP");
    }
    const char* dir = base != NULL && base[0] != '\0' ? base : ".";
    size_t cap = strlen(dir) + strlen(name) + 2;
    char* out = (char*)malloc(cap);
    pal_path_join(dir, name, out, cap);
    pal_free(base);
    return out;
}

static char* kit_join2(const char* a, const char* b) {
    size_t cap = strlen(a) + strlen(b) + 2;
    char* out = (char*)malloc(cap);
    pal_path_join(a, b, out, cap);
    return out;
}

static void test_kit(void) {
    /* A prefix with a space and non-ASCII letters, as a user's directory can have. */
    char* prefix = kit_tmp_path("kqvm kit \xc3\xa9t\xc3\xa9");
    char* bin = kit_join2(prefix, "bin");
    char* lib = kit_join2(prefix, "lib");
    char* doc = kit_join2(prefix, "doc");
    char* exe = kit_join2(bin, "kqvm");
    char* marker = kit_join2(lib, "root.kqs");
    pal_fs_rmdir(prefix, 1);
    CHECK(pal_fs_mkdir(bin, 1) && pal_fs_mkdir(lib, 1), "kit: cannot create %s", prefix);

    /* Without the standard library's marker, not a toolchain (a VM built in the tree). */
    char* none = kqvm_kit_prefix(exe);
    CHECK(none == NULL, "kit: a prefix without lib/root.kqs was taken: %s", none ? none : "");
    pal_free(none);
    CHECK(kqvm_kit_prefix("kqvm") == NULL, "kit: a bare name has no prefix");

    FILE* f = pal_fopen(marker, "wb");
    CHECK(f != NULL, "kit: cannot write %s", marker);
    if (f != NULL) {
        fclose(f);
    }
    char* got = kqvm_kit_prefix(exe);
    CHECK(got != NULL && strcmp(got, prefix) == 0, "kit: prefix '%s', expected '%s'", got ? got : "(none)", prefix);

    /* Only what is missing is set: an empty value is missing, a set one wins; doc only
     * when the directory exists. */
    pal_env_unset("KOLOQ_STD_LIB");
    pal_env_set("KOLOQ_STD_BIN", "/elsewhere/bin");
    pal_env_unset("KOLOQ_STD_DOC");
    int set = kqvm_kit_set_env(got);
    char* v_lib = pal_env_get("KOLOQ_STD_LIB");
    char* v_bin = pal_env_get("KOLOQ_STD_BIN");
    char* v_doc = pal_env_get("KOLOQ_STD_DOC");
    CHECK(set == 1, "kit: %d variable(s) set, expected 1 (KOLOQ_STD_LIB)", set);
    CHECK(v_lib != NULL && strcmp(v_lib, lib) == 0, "kit: KOLOQ_STD_LIB '%s', expected '%s'", v_lib ? v_lib : "(unset)", lib);
    CHECK(v_bin != NULL && strcmp(v_bin, "/elsewhere/bin") == 0, "kit: a set KOLOQ_STD_BIN was replaced: '%s'", v_bin ? v_bin : "(unset)");
    CHECK(v_doc == NULL, "kit: KOLOQ_STD_DOC set without a doc directory: '%s'", v_doc ? v_doc : "");
    pal_free(v_lib);
    pal_free(v_bin);
    pal_free(v_doc);

    CHECK(pal_fs_mkdir(doc, 1), "kit: cannot create %s", doc);
    pal_env_unset("KOLOQ_STD_BIN");
    set = kqvm_kit_set_env(got);
    v_bin = pal_env_get("KOLOQ_STD_BIN");
    v_doc = pal_env_get("KOLOQ_STD_DOC");
    CHECK(set == 2, "kit: %d variable(s) set, expected 2 (KOLOQ_STD_BIN, KOLOQ_STD_DOC)", set);
    CHECK(v_bin != NULL && strcmp(v_bin, bin) == 0, "kit: KOLOQ_STD_BIN '%s', expected '%s'", v_bin ? v_bin : "(unset)", bin);
    CHECK(v_doc != NULL && strcmp(v_doc, doc) == 0, "kit: KOLOQ_STD_DOC '%s', expected '%s'", v_doc ? v_doc : "(unset)", doc);
    pal_free(v_bin);
    pal_free(v_doc);

    /* The running executable's path is absolute and names this test. */
    char* self = pal_exe_path();
    CHECK(self != NULL && pal_path_is_absolute(self) && strstr(self, "test_vm_core") != NULL,
          "kit: pal_exe_path gave '%s'", self ? self : "(none)");
    pal_free(self);

    pal_env_unset("KOLOQ_STD_LIB");
    pal_env_unset("KOLOQ_STD_BIN");
    pal_env_unset("KOLOQ_STD_DOC");
    pal_free(got);
    pal_fs_rmdir(prefix, 1);
    free(prefix); free(bin); free(lib); free(doc); free(exe); free(marker);
}

int main(int argc, char** argv) {
    if (!kqvm_mem_init(&g_mem, 1u << 20, 1u << 20)) {
        printf("FAIL: kqvm_mem_init\n");
        return 1;
    }
    kqvm_cpu_init(&g_cpu, &g_mem, NULL);
    kqvm_vm_t vm;

    /* `test_vm_core <fib|loop> <n>`: runs one program at that size and prints the
     * result, for timing against bin/kqvm_proto. */
    if (argc == 3) {
        int64_t n = strtoll(argv[2], NULL, 10);
        const kqvm_prog_t* prog = strcmp(argv[1], "fib") == 0 ? &fib_prog : &loop_prog;
        kqvm_status_t st = run_program(&vm, prog, &n, 1);
        if (st != KQVM_STATUS_HALTED) {
            printf("status %d, fault opcode 0x%02X\n", (int)st, vm.fault_opcode);
            return 1;
        }
        printf("%lld\n", (long long)(prog == &fib_prog ? g_cpu.halt_code : kqvm_vm_root_slot(&vm, 1).v.i));
        return 0;
    }

    /* fib */
    int64_t n27 = 27;
    kqvm_status_t st = run_program(&vm, &fib_prog, &n27, 1);
    CHECK(st == KQVM_STATUS_HALTED, "fib: status %d", (int)st);
    CHECK(g_cpu.halt_code == 196418, "fib(27) = %d, expected 196418", g_cpu.halt_code);
    CHECK(vm.depth == 0, "fib: call stack not empty: %zu", vm.depth);
    kqvm_vm_free(&vm);

    /* loop */
    int64_t n5m = 5000000;
    st = run_program(&vm, &loop_prog, &n5m, 1);
    CHECK(st == KQVM_STATUS_HALTED, "loop: status %d", (int)st);
    CHECK(kqvm_vm_root_slot(&vm, 1).v.i == 17500000, "loop sum = %lld, expected 17500000", (long long)kqvm_vm_root_slot(&vm, 1).v.i);
    kqvm_vm_free(&vm);

    /* widths */
    st = run_program(&vm, &widths_prog, NULL, 0);
    CHECK(st == KQVM_STATUS_HALTED, "widths: status %d (fault opcode 0x%02X)", (int)st, vm.fault_opcode);
    CHECK(kqvm_vm_root_slot(&vm, 0).v.i == -2147483647LL - 1, "int32 wrap: %lld", (long long)kqvm_vm_root_slot(&vm, 0).v.i);
    CHECK(kqvm_vm_root_slot(&vm, 0).tag == KQVM_TYPE_INT32, "int32 tag: %u", kqvm_vm_root_slot(&vm, 0).tag);
    CHECK(kqvm_vm_root_slot(&vm, 1).v.i == (-9223372036854775807LL - 1), "int64 wrap: %lld", (long long)kqvm_vm_root_slot(&vm, 1).v.i);
    CHECK(kqvm_vm_root_slot(&vm, 2).v.i == -128 && kqvm_vm_root_slot(&vm, 2).tag == KQVM_TYPE_INT8, "int8 narrow: %lld tag %u", (long long)kqvm_vm_root_slot(&vm, 2).v.i, kqvm_vm_root_slot(&vm, 2).tag);
    CHECK(kqvm_vm_root_slot(&vm, 3).v.i == 2147483647LL, "divu32: %lld", (long long)kqvm_vm_root_slot(&vm, 3).v.i);
    CHECK(kqvm_vm_root_slot(&vm, 5).v.i == -4, "floordiv -7/2: %lld", (long long)kqvm_vm_root_slot(&vm, 5).v.i);
    CHECK(kqvm_vm_root_slot(&vm, 6).v.f == 6.25, "mulf: %f", kqvm_vm_root_slot(&vm, 6).v.f);
    CHECK(kqvm_vm_root_slot(&vm, 7).tag == KQVM_TYPE_FLOAT32 && kqvm_vm_root_slot(&vm, 7).v.f == 6.25, "float32 narrow");
    kqvm_vm_free(&vm);

    /* faults */
    st = run_program(&vm, &divz_prog, NULL, 0);
    CHECK(st == KQVM_STATUS_FAULTED && vm.fault_opcode == KQVM_OP_DIVL, "div by zero: status %d opcode 0x%02X", (int)st, vm.fault_opcode);
    kqvm_vm_free(&vm);

    kqvm_mem_destroy(&g_mem);
    test_kit();
    if (failures == 0) {
        printf("test_vm_core: all passed\n");
        return 0;
    }
    printf("test_vm_core: %d failure(s)\n", failures);
    return 1;
}
