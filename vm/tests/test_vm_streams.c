/* test_vm_streams.c -- streams (`stream<T>`) on the frame-register VM, without a scheduler (the
 * root's waits drain inline): an actor method gives values with SYIELD to the reader of its
 * async call, which takes them in order with SNEXT -- R[A] whether one came, R[A+1] the value,
 * R[A] false at the end --; a method that ended before the first SNEXT leaves its values and its
 * end; a method that fails after a value fails the reader's next SNEXT. A method whose result is a
 * `stream<T>` (a STREAM descriptor) is cold: its call is held until the first SNEXT, and a stream
 * cancelled before any read never sends it. No stream is left open.
 * Exit 0 = PASS.
 *
 * Gen (runs : int64): count(n) { for i in 0 ..< n: yield i }; ping() -> 20; fail(n) { yield n; throw Boom };
 *   cold(n) -> stream<int64> { runs += 1; for i in 0 ..< n: yield i }; runs() -> runs
 */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include "kqvm/vm.h"
#include "kqvm/memory.h"
#include "kqvm/cpu.h"
#include "kqvm/actor.h"
#include "kqvm/pal.h"

static int failures = 0;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; printf("  FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

#define GEN  ((kqvm_type_id_t)(KQVM_USER_TYPE_ID_START + 0))
#define BOOM ((kqvm_type_id_t)(KQVM_USER_TYPE_ID_START + 1))
#define INTS ((kqvm_type_id_t)(KQVM_USER_TYPE_ID_START + 2))   /* stream<int64> */
enum { S_GEN, S_BOOM, S_MESSAGE, S_COUNT_M, S_PING, S_FAIL, S_COLD, S_RUNS, S_G_COUNT, S_G_PING, S_G_FAIL, S_G_COLD,
       S_G_RUNS, S_COUNT };
static const char* const strings[S_COUNT] = {
    "Gen", "Boom", "message", "count", "ping", "fail", "cold", "runs", "Gen@count", "Gen@ping", "Gen@fail", "Gen@cold",
    "Gen@runs" };
/* fields table: 0 Boom.message, 1 Gen.runs */
static const kqvm_field_t fields[] = { { BOOM, S_MESSAGE, 8, KQVM_TYPE_STRING }, { GEN, S_RUNS, 8, KQVM_TYPE_INT64 } };

/* functions: 0 main_sum, 1 main_late, 2 main_fail, 3 Gen@count, 4 Gen@ping, 5 Gen@fail, 6 Gen@cold,
 *            7 Gen@runs, 8 main_cold, 9 main_open */
static kqvm_slot_t k[7];   /* K[0] GEN, K[1] fn count, K[2] fn ping, K[3] fn fail, K[4] BOOM, K[5] fn cold, K[6] fn runs */
static const uint32_t f_main_sum[] = {        /* s = async g.count(5); for await v in s: sum += v; halt sum -> 10 */
    KQVM_ABC(KQVM_OP_ASPAWN, 1, 0, 0),        /* 0 */
    KQVM_ABC(KQVM_OP_MOVE, 2, 1, 0),          /* 1 */
    KQVM_ASBX(KQVM_OP_LOADI, 3, 5),           /* 2 */
    KQVM_ABC(KQVM_OP_ACALLA, 2, 1, 1),        /* 3: r2 = the stream */
    KQVM_ASBX(KQVM_OP_LOADI, 4, 0),           /* 4 */
    KQVM_ABC(KQVM_OP_SNEXT, 5, 2, 0),         /* 5: r5 = whether a value came, r6 = it */
    KQVM_ASBX(KQVM_OP_JZ, 5, 2),              /* 6: -> 9 */
    KQVM_ABC(KQVM_OP_ADDL, 4, 4, 6),          /* 7 */
    KQVM_ASBX(KQVM_OP_JMP, 0, -4),            /* 8: -> 5 */
    KQVM_ABC(KQVM_OP_HALT, 4, 0, 0),          /* 9 */
};
static const uint32_t f_main_late[] = {       /* s = async g.count(3); p = g.ping() (count ends first); sum + p -> 23 */
    KQVM_ABC(KQVM_OP_ASPAWN, 1, 0, 0),        /* 0 */
    KQVM_ABC(KQVM_OP_MOVE, 2, 1, 0),          /* 1 */
    KQVM_ASBX(KQVM_OP_LOADI, 3, 3),           /* 2 */
    KQVM_ABC(KQVM_OP_ACALLA, 2, 1, 1),        /* 3 */
    KQVM_ABC(KQVM_OP_MOVE, 7, 1, 0),          /* 4 */
    KQVM_ABC(KQVM_OP_ACALLW, 7, 2, 0),        /* 5: r7 = 20 */
    KQVM_ASBX(KQVM_OP_LOADI, 4, 0),           /* 6 */
    KQVM_ABC(KQVM_OP_SNEXT, 5, 2, 0),         /* 7 */
    KQVM_ASBX(KQVM_OP_JZ, 5, 2),              /* 8: -> 11 */
    KQVM_ABC(KQVM_OP_ADDL, 4, 4, 6),          /* 9 */
    KQVM_ASBX(KQVM_OP_JMP, 0, -4),            /* 10: -> 7 */
    KQVM_ABC(KQVM_OP_ADDL, 4, 4, 7),          /* 11 */
    KQVM_ABC(KQVM_OP_HALT, 4, 0, 0),          /* 12 */
};
static const uint32_t f_main_fail[] = {       /* s = async g.fail(4); v = next (4); next raises: FAULTED, no halt */
    KQVM_ABC(KQVM_OP_ASPAWN, 1, 0, 0),        /* 0 */
    KQVM_ABC(KQVM_OP_MOVE, 2, 1, 0),          /* 1 */
    KQVM_ASBX(KQVM_OP_LOADI, 3, 4),           /* 2 */
    KQVM_ABC(KQVM_OP_ACALLA, 2, 3, 1),        /* 3 */
    KQVM_ABC(KQVM_OP_SNEXT, 5, 2, 0),         /* 4: r6 = 4 */
    KQVM_ABC(KQVM_OP_SNEXT, 7, 2, 0),         /* 5: the failure */
    KQVM_ABC(KQVM_OP_HALT, 6, 0, 0),          /* 6 */
};
static const uint32_t f_g_count[] = {         /* (self, n) */
    KQVM_ASBX(KQVM_OP_LOADI, 2, 0),           /* 0: i = 0 */
    KQVM_ABC(KQVM_OP_JLEI, 1, 2, 3),          /* 1: n <= i -> 5 */
    KQVM_ABC(KQVM_OP_SYIELD, 2, 0, 0),        /* 2 */
    KQVM_ABC(KQVM_OP_ADDLK, 2, 2, 1),         /* 3 */
    KQVM_ASBX(KQVM_OP_JMP, 0, -4),            /* 4: -> 1 */
    KQVM_ABC(KQVM_OP_RET0, 0, 0, 0),          /* 5 */
};
static const uint32_t f_g_cold[] = {          /* (self, n) -> stream<int64>: runs += 1; for i in 0 ..< n: yield i */
    KQVM_ABC(KQVM_OP_GETF, 2, 0, 1),          /* 0 */
    KQVM_ABC(KQVM_OP_ADDLK, 2, 2, 1),         /* 1 */
    KQVM_ABC(KQVM_OP_SETF, 0, 1, 2),          /* 2 */
    KQVM_ASBX(KQVM_OP_LOADI, 2, 0),           /* 3 */
    KQVM_ABC(KQVM_OP_JLEI, 1, 2, 3),          /* 4: n <= i -> 8 */
    KQVM_ABC(KQVM_OP_SYIELD, 2, 0, 0),        /* 5 */
    KQVM_ABC(KQVM_OP_ADDLK, 2, 2, 1),         /* 6 */
    KQVM_ASBX(KQVM_OP_JMP, 0, -4),            /* 7: -> 4 */
    KQVM_ABC(KQVM_OP_RET0, 0, 0, 0),          /* 8 */
};
static const uint32_t f_g_runs[] = { KQVM_ABC(KQVM_OP_GETF, 1, 0, 1), KQVM_ABC(KQVM_OP_RET, 1, 0, 0) };
static const uint32_t f_main_cold[] = {       /* s = g.cold(3) (held); a = g.runs() -> 0; sum s; b = g.runs() -> 1; sum + 10 b + 100 a -> 13 */
    KQVM_ABC(KQVM_OP_ASPAWN, 1, 0, 0),        /* 0 */
    KQVM_ABC(KQVM_OP_MOVE, 2, 1, 0),          /* 1 */
    KQVM_ASBX(KQVM_OP_LOADI, 3, 3),           /* 2 */
    KQVM_ABC(KQVM_OP_ACALLA, 2, 5, 1),        /* 3: nothing sent */
    KQVM_ABC(KQVM_OP_MOVE, 7, 1, 0),          /* 4 */
    KQVM_ABC(KQVM_OP_ACALLW, 7, 6, 0),        /* 5: r7 = 0, cold has not run */
    KQVM_ASBX(KQVM_OP_LOADI, 4, 0),           /* 6 */
    KQVM_ABC(KQVM_OP_SNEXT, 5, 2, 0),         /* 7: the first sends the call */
    KQVM_ASBX(KQVM_OP_JZ, 5, 2),              /* 8: -> 11 */
    KQVM_ABC(KQVM_OP_ADDL, 4, 4, 6),          /* 9 */
    KQVM_ASBX(KQVM_OP_JMP, 0, -4),            /* 10: -> 7 */
    KQVM_ABC(KQVM_OP_MOVE, 8, 1, 0),          /* 11 */
    KQVM_ABC(KQVM_OP_ACALLW, 8, 6, 0),        /* 12: r8 = 1 */
    KQVM_ABC(KQVM_OP_MULLK, 9, 8, 10),        /* 13 */
    KQVM_ABC(KQVM_OP_ADDL, 4, 4, 9),          /* 14 */
    KQVM_ABC(KQVM_OP_MULLK, 10, 7, 100),      /* 15 */
    KQVM_ABC(KQVM_OP_ADDL, 4, 4, 10),         /* 16 */
    KQVM_ABC(KQVM_OP_HALT, 4, 0, 0),          /* 17 */
};
static const uint32_t f_main_open[] = {       /* s = g.cold(3), never read: halt s */
    KQVM_ABC(KQVM_OP_ASPAWN, 1, 0, 0),
    KQVM_ABC(KQVM_OP_MOVE, 2, 1, 0),
    KQVM_ASBX(KQVM_OP_LOADI, 3, 3),
    KQVM_ABC(KQVM_OP_ACALLA, 2, 5, 1),
    KQVM_ABC(KQVM_OP_HALT, 2, 0, 0),
};
static const uint32_t f_g_ping[] = { KQVM_ASBX(KQVM_OP_LOADI, 1, 20), KQVM_ABC(KQVM_OP_RET, 1, 0, 0) };
static const uint32_t f_g_fail[] = {          /* (self, n) */
    KQVM_ABC(KQVM_OP_SYIELD, 1, 0, 0), KQVM_ABX(KQVM_OP_NEWOBJ, 2, 4), KQVM_ABC(KQVM_OP_THROW, 2, 0, 0) };
static const kqvm_fn_t fns[] = {
    { f_main_sum, 0, 10, 0, KQVM_TYPE_INT64, 0, 7, 0, 0, k, 7, NULL, 0, NULL, 0, NULL, 0 },
    { f_main_late, 10, 13, 0, KQVM_TYPE_INT64, 0, 8, 0, 0, k, 7, NULL, 0, NULL, 0, NULL, 0 },
    { f_main_fail, 23, 7, 0, KQVM_TYPE_INT64, 0, 9, 0, 0, k, 7, NULL, 0, NULL, 0, NULL, 0 },
    { f_g_count, 30, 6, S_G_COUNT, KQVM_TYPE_NONE, 2, 3, 0, 0, NULL, 0, NULL, 0, NULL, 0, NULL, 0 },
    { f_g_ping, 36, 2, S_G_PING, KQVM_TYPE_INT64, 1, 2, 0, 0, NULL, 0, NULL, 0, NULL, 0, NULL, 0 },
    { f_g_fail, 38, 3, S_G_FAIL, KQVM_TYPE_NONE, 2, 3, 0, 0, k, 7, NULL, 0, NULL, 0, NULL, 0 },
    { f_g_cold, 41, 9, S_G_COLD, INTS, 2, 3, 0, 0, NULL, 0, NULL, 0, NULL, 0, NULL, 0 },
    { f_g_runs, 50, 2, S_G_RUNS, KQVM_TYPE_INT64, 1, 2, 0, 0, NULL, 0, NULL, 0, NULL, 0, NULL, 0 },
    { f_main_cold, 52, 18, 0, KQVM_TYPE_INT64, 0, 11, 0, 0, k, 7, NULL, 0, NULL, 0, NULL, 0 },
    { f_main_open, 70, 5, 0, KQVM_TYPE_INT64, 0, 4, 0, 0, k, 7, NULL, 0, NULL, 0, NULL, 0 },
};

static kqvm_cpu_t cpu;
static kqvm_prog_t prog;

static kqvm_status_t run_main(uint32_t entry, int* halt_code) {
    kqvm_vm_t vm;
    prog.entry = entry;
    if (!kqvm_vm_init(&vm, &cpu, &prog)) { printf("FAIL: vm init\n"); failures++; return KQVM_STATUS_FAULTED; }
    cpu.halt_code = -1;
    cpu.status = KQVM_STATUS_RUNNING;
    kqvm_status_t st = kqvm_vm_run(&vm, 0);
    if (halt_code != NULL) *halt_code = cpu.halt_code;
    kqvm_vm_free(&vm);
    return st;
}

int main(void) {
    kqvm_mem_t mem;
    kqvm_rtti_table_t rtti;
    if (!kqvm_mem_init(&mem, 4u << 20, 1u << 20) || !kqvm_rtti_init(&rtti, 16)) {
        printf("FAIL: init\n");
        return 1;
    }
    kqvm_rtti_reserve_strings(&rtti, S_COUNT);
    for (unsigned i = 0; i < S_COUNT; i++) kqvm_rtti_set_string(&rtti, i, (const uint8_t*)strings[i], (uint32_t)strlen(strings[i]));
    kqvm_type_id_t message_field[1] = { KQVM_TYPE_STRING };
    kqvm_type_id_t gen_fields[1] = { KQVM_TYPE_INT64 };
    kqvm_method_desc_t gm[5];
    memset(gm, 0, sizeof gm);
    gm[0].name_idx = S_COUNT_M; gm[1].name_idx = S_PING; gm[2].name_idx = S_FAIL; gm[3].name_idx = S_COLD;
    gm[4].name_idx = S_RUNS;
    for (int i = 0; i < 5; i++) gm[i].modifiers = KQVM_MODIFIER_VIRTUAL;
    CHECK(kqvm_rtti_set_class(&rtti, GEN, S_GEN, NULL, 0, gen_fields, 1, gm, 5), "Gen");
    kqvm_rtti_set_stream(&rtti, INTS, KQVM_TYPE_INT64);
    CHECK(kqvm_rtti_set_class(&rtti, BOOM, S_BOOM, NULL, 0, message_field, 1, NULL, 0), "Boom");
    kqvm_rtti_set_field_meta(&rtti, BOOM, 0, S_MESSAGE, 0);
    kqvm_rtti_set_class_kind(&rtti, GEN, 1, 0);
    kqvm_rtti_freeze(&rtti);

    kqvm_cpu_init(&cpu, &mem, &rtti);
    kqvm_globals_t root_globals;
    memset(&root_globals, 0, sizeof root_globals);
    root_globals.buf = mem.buf;
    root_globals.total_size = mem.heap_base;
    root_globals.root_cpu = &cpu;
    kqvm_actor_registry_t reg;
    kqvm_actor_registry_init(&reg);                /* no scheduler: the root's waits drain inline */
    cpu.actor_registry = &reg;
    cpu.globals = &root_globals;
    mem.globals = &root_globals;

    k[0].tag = KQVM_TYPE_UINT32; k[0].v.u = GEN;
    k[1].tag = KQVM_TYPE_UINT32; k[1].v.u = 3;    /* count */
    k[2].tag = KQVM_TYPE_UINT32; k[2].v.u = 4;    /* ping */
    k[3].tag = KQVM_TYPE_UINT32; k[3].v.u = 5;    /* fail */
    k[4].tag = KQVM_TYPE_UINT32; k[4].v.u = BOOM;
    k[5].tag = KQVM_TYPE_UINT32; k[5].v.u = 6;    /* cold */
    k[6].tag = KQVM_TYPE_UINT32; k[6].v.u = 7;    /* runs */
    memset(&prog, 0, sizeof prog);
    prog.rtti = &rtti; prog.fields = fields; prog.field_count = 2;
    prog.fns = fns; prog.fn_count = 10;

    int halt;
    kqvm_status_t st;

    /* 1. five values in order, then the end */
    st = run_main(0, &halt);
    CHECK(st == KQVM_STATUS_HALTED && halt == 10, "sum: status %d halt %d", (int)st, halt);

    /* 2. the method ended before the first SNEXT: its values and its end wait for the reader */
    st = run_main(1, &halt);
    CHECK(st == KQVM_STATUS_HALTED && halt == 23, "late: status %d halt %d", (int)st, halt);

    /* 3. a value, then the failure at the next SNEXT, uncaught */
    st = run_main(2, &halt);
    CHECK(st == KQVM_STATUS_FAULTED && halt == -1, "fail: status %d halt %d", (int)st, halt);

    /* 4. a cold stream: its method runs from the first read, not at the call */
    st = run_main(8, &halt);
    CHECK(st == KQVM_STATUS_HALTED && halt == 13, "cold: status %d halt %d", (int)st, halt);

    /* 5. a cold stream never read, cancelled: its call never sent, the stream and its entry gone */
    st = run_main(9, &halt);
    CHECK(st == KQVM_STATUS_HALTED && halt > 0 && reg.streams != NULL, "open: status %d halt %d", (int)st, halt);
    kqvm_actor_stream_cancel(&reg, (uint64_t)halt);
    CHECK(!kqvm_actor_registry_has_correlation(&reg, (uint64_t)halt), "the cancelled call's entry is gone");

    CHECK(reg.streams == NULL, "no stream left open");

    kqvm_actor_registry_destroy(&reg);
    if (root_globals.mutex != NULL) pal_mutex_destroy(root_globals.mutex);
    kqvm_rtti_destroy(&rtti);
    kqvm_mem_destroy(&mem);
    if (failures == 0) {
        printf("test_vm_streams: all passed\n");
        return 0;
    }
    printf("test_vm_streams: %d failure(s)\n", failures);
    return 1;
}
