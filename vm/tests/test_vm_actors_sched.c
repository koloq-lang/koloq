/* test_vm_actors_sched.c -- actors on the frame-register VM with the concurrent
 * scheduler: messages run on worker threads, an actor
 * that awaits another's reply yields its VM mid-message (its stack and call
 * stack as they are) and resumes with the reply in the destination slot; the
 * root blocks on its own waits. Exit 0 = PASS.
 *
 * Counter: n : int64; init(v) { n = v }; add(x) { n += x }; get() -> int64 { return n }.
 * Relay: other : actor_ref; init(o) { other = o }; sum(x) -> int64 { return other.get() + x }
 *   -- the await inside `sum` is the worker's yield.
 */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include "kqvm/vm.h"
#include "kqvm/memory.h"
#include "kqvm/cpu.h"
#include "kqvm/actor.h"

static int failures = 0;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; printf("  FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

#define COUNTER ((kqvm_type_id_t)(KQVM_USER_TYPE_ID_START + 0))
#define RELAY   ((kqvm_type_id_t)(KQVM_USER_TYPE_ID_START + 1))
enum { S_COUNTER, S_RELAY, S_INIT, S_ADD, S_GET, S_SUM, S_C_INIT, S_C_ADD, S_C_GET, S_R_INIT, S_R_SUM, S_COUNT };
static const char* const strings[S_COUNT] = { "Counter", "Relay", "init", "add", "get", "sum",
                                              "Counter@init", "Counter@add", "Counter@get", "Relay@init", "Relay@sum" };
static const kqvm_field_t fields[] = { { COUNTER, 0, 8, KQVM_TYPE_INT64 }, { RELAY, 0, 8, KQVM_TYPE_ACTOR_REF } };

/* functions: 0 main, 1 Counter@init, 2 Counter@add, 3 Counter@get, 4 Relay@init, 5 Relay@sum */
static kqvm_slot_t k[6];   /* K[0] COUNTER, K[1] RELAY, K[2] fn add, K[3] fn get, K[4] fn sum, K[5] (unused) */
static const uint32_t f_main[] = {
    KQVM_ASBX(KQVM_OP_LOADI, 2, 5),           /* 0 */
    KQVM_ABC(KQVM_OP_ASPAWN, 1, 0, 1),        /* 1 c = spawn Counter(5) */
    KQVM_ABC(KQVM_OP_MOVE, 4, 1, 0),          /* 2 */
    KQVM_ABC(KQVM_OP_ASPAWN, 3, 1, 1),        /* 3 r = spawn Relay(c) */
    KQVM_ASBX(KQVM_OP_LOADI, 2, 3),           /* 4 */
    KQVM_ABC(KQVM_OP_ACALL, 1, 2, 1),         /* 5 c.add(3) */
    KQVM_ABC(KQVM_OP_MOVE, 5, 3, 0),          /* 6 */
    KQVM_ASBX(KQVM_OP_LOADI, 6, 100),         /* 7 */
    KQVM_ABC(KQVM_OP_ACALLW, 5, 4, 1),        /* 8 r5 = r.sum(100) -> 108: the relay awaits the counter on a worker */
    KQVM_ABC(KQVM_OP_MOVE, 7, 1, 0),          /* 9 */
    KQVM_ABC(KQVM_OP_ACALLW, 7, 3, 0),        /* 10 r7 = c.get() -> 8 */
    KQVM_ABC(KQVM_OP_ADDL, 8, 5, 7),          /* 11 r8 = 116 */
    KQVM_ABC(KQVM_OP_HALT, 8, 0, 0),          /* 12 */
};
static const uint32_t f_c_init[] = { KQVM_ABC(KQVM_OP_SETF, 0, 0, 1), KQVM_ABC(KQVM_OP_RET0, 0, 0, 0) };
static const uint32_t f_c_add[] = { KQVM_ABC(KQVM_OP_GETF, 2, 0, 0), KQVM_ABC(KQVM_OP_ADDL, 2, 2, 1), KQVM_ABC(KQVM_OP_SETF, 0, 0, 2), KQVM_ABC(KQVM_OP_RET0, 0, 0, 0) };
static const uint32_t f_c_get[] = { KQVM_ABC(KQVM_OP_GETF, 1, 0, 0), KQVM_ABC(KQVM_OP_RET, 1, 0, 0) };
static const uint32_t f_r_init[] = { KQVM_ABC(KQVM_OP_SETF, 0, 1, 1), KQVM_ABC(KQVM_OP_RET0, 0, 0, 0) };
static const uint32_t f_r_sum[] = {           /* sum(self, x): r2 = self.other; r2 = r2.get() (await); r2 += x; ret r2 */
    KQVM_ABC(KQVM_OP_GETF, 2, 0, 1),
    KQVM_ABC(KQVM_OP_ACALLW, 2, 3, 0),
    KQVM_ABC(KQVM_OP_ADDL, 2, 2, 1),
    KQVM_ABC(KQVM_OP_RET, 2, 0, 0),
};
static const kqvm_fn_t fns[] = {
    { f_main, 0, 13, 0, KQVM_TYPE_INT64, 0, 9, 0, 0, k, 6, NULL, 0, NULL, 0, NULL, 0 },
    { f_c_init, 13, 2, S_C_INIT, KQVM_TYPE_NONE, 2, 2, 0, 0, NULL, 0, NULL, 0, NULL, 0, NULL, 0 },
    { f_c_add, 15, 4, S_C_ADD, KQVM_TYPE_NONE, 2, 3, 0, 0, NULL, 0, NULL, 0, NULL, 0, NULL, 0 },
    { f_c_get, 19, 2, S_C_GET, KQVM_TYPE_INT64, 1, 2, 0, 0, NULL, 0, NULL, 0, NULL, 0, NULL, 0 },
    { f_r_init, 21, 2, S_R_INIT, KQVM_TYPE_NONE, 2, 2, 0, 0, NULL, 0, NULL, 0, NULL, 0, NULL, 0 },
    { f_r_sum, 23, 4, S_R_SUM, KQVM_TYPE_INT64, 2, 3, 0, 0, k, 6, NULL, 0, NULL, 0, NULL, 0 },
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
    kqvm_type_id_t n_field[1] = { KQVM_TYPE_INT64 };
    kqvm_type_id_t ref_field[1] = { KQVM_TYPE_ACTOR_REF };
    kqvm_method_desc_t cm[3], rm[2];
    memset(cm, 0, sizeof cm); memset(rm, 0, sizeof rm);
    cm[0].name_idx = S_INIT; cm[1].name_idx = S_ADD; cm[2].name_idx = S_GET;
    rm[0].name_idx = S_INIT; rm[1].name_idx = S_SUM;
    for (int i = 0; i < 3; i++) cm[i].modifiers = KQVM_MODIFIER_VIRTUAL;
    for (int i = 0; i < 2; i++) rm[i].modifiers = KQVM_MODIFIER_VIRTUAL;
    CHECK(kqvm_rtti_set_class(&rtti, COUNTER, S_COUNTER, NULL, 0, n_field, 1, cm, 3), "Counter");
    CHECK(kqvm_rtti_set_class(&rtti, RELAY, S_RELAY, NULL, 0, ref_field, 1, rm, 2), "Relay");
    kqvm_rtti_set_class_kind(&rtti, COUNTER, 1, 0);
    kqvm_rtti_set_class_kind(&rtti, RELAY, 1, 0);
    kqvm_rtti_freeze(&rtti);

    kqvm_cpu_init(&cpu, &mem, &rtti);
    kqvm_globals_t root_globals;
    memset(&root_globals, 0, sizeof root_globals);
    root_globals.buf = mem.buf;
    root_globals.total_size = mem.heap_base;
    root_globals.root_cpu = &cpu;
    kqvm_actor_registry_t reg;
    kqvm_actor_registry_init(&reg);
    kqvm_scheduler_t sched;
    CHECK(kqvm_scheduler_init(&sched, &reg) && kqvm_scheduler_start(&sched, 2), "scheduler with 2 workers");
    cpu.actor_registry = &reg;
    cpu.globals = &root_globals;
    mem.globals = &root_globals;

    k[0].tag = KQVM_TYPE_UINT32; k[0].v.u = COUNTER;
    k[1].tag = KQVM_TYPE_UINT32; k[1].v.u = RELAY;
    k[2].tag = KQVM_TYPE_UINT32; k[2].v.u = 2;    /* Counter@add */
    k[3].tag = KQVM_TYPE_UINT32; k[3].v.u = 3;    /* Counter@get */
    k[4].tag = KQVM_TYPE_UINT32; k[4].v.u = 5;    /* Relay@sum */
    kqvm_prog_t prog;
    memset(&prog, 0, sizeof prog);
    prog.rtti = &rtti; prog.fields = fields; prog.field_count = 2;
    prog.fns = fns; prog.fn_count = 6; prog.entry = 0;
    kqvm_vm_t vm;
    CHECK(kqvm_vm_init(&vm, &cpu, &prog), "init");
    kqvm_status_t st = kqvm_vm_run(&vm, 0);
    CHECK(st == KQVM_STATUS_HALTED, "status %d, fault 0x%02X at word %ld of fn %ld", (int)st, vm.fault_opcode,
          (long)(vm.pc - vm.fn->code - 1), (long)(vm.fn - fns));
    CHECK(cpu.halt_code == 116, "halt %d, expected 116 (108 + 8)", cpu.halt_code);
    CHECK(kqvm_vm_root_slot(&vm, 5).v.i == 108, "relay sum: %lld", (long long)kqvm_vm_root_slot(&vm, 5).v.i);
    CHECK(kqvm_vm_root_slot(&vm, 7).v.i == 8, "counter get: %lld", (long long)kqvm_vm_root_slot(&vm, 7).v.i);

    kqvm_vm_free(&vm);
    kqvm_scheduler_shutdown(&sched);
    kqvm_scheduler_destroy(&sched);
    kqvm_actor_registry_destroy(&reg);
    if (root_globals.mutex != NULL) pal_mutex_destroy(root_globals.mutex);
    kqvm_rtti_destroy(&rtti);
    kqvm_mem_destroy(&mem);
    if (failures == 0) {
        printf("test_vm_actors_sched: all passed\n");
        return 0;
    }
    printf("test_vm_actors_sched: %d failure(s)\n", failures);
    return 1;
}
