/* test_vm_actors_pool.c -- actor_spawn_pool on the frame-register VM:
 * two actors spawned in a named pool run their messages on that
 * pool's own scheduler; the root blocks on its waits. Exit 0 = PASS.
 *
 * Worker: n : int64; init(v) { n = v }; twice() -> int64 { return n * 2 }.
 * main: a = spawn_pool Worker(21) in "pool"; b = spawn_pool Worker(5) in "pool";
 *       halt a.twice() + b.twice()  -> 52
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

#define WORKER ((kqvm_type_id_t)(KQVM_USER_TYPE_ID_START + 0))
enum { S_WORKER, S_INIT, S_TWICE, S_W_INIT, S_W_TWICE, S_COUNT };
static const char* const strings[S_COUNT] = { "Worker", "init", "twice", "Worker@init", "Worker@twice" };
static const kqvm_field_t fields[] = { { WORKER, 0, 8, KQVM_TYPE_INT64 } };

static kqvm_slot_t k[3];   /* K[0] WORKER, K[1] "pool", K[2] fn twice */
static const uint32_t f_main[] = {
    KQVM_ASBX(KQVM_OP_LOADI, 2, 21),          /* 0 init argument */
    KQVM_ABX(KQVM_OP_LOADK, 3, 1),            /* 1 the pool's name, after the arguments */
    KQVM_ABC(KQVM_OP_ASPAWNP, 1, 0, 1),       /* 2 a = spawn_pool Worker(21) in "pool" */
    KQVM_ASBX(KQVM_OP_LOADI, 5, 5),           /* 3 */
    KQVM_ABX(KQVM_OP_LOADK, 6, 1),            /* 4 */
    KQVM_ABC(KQVM_OP_ASPAWNP, 4, 0, 1),       /* 5 b = spawn_pool Worker(5) in "pool" */
    KQVM_ABC(KQVM_OP_MOVE, 7, 1, 0),          /* 6 */
    KQVM_ABC(KQVM_OP_ACALLW, 7, 2, 0),        /* 7 r7 = a.twice() -> 42 */
    KQVM_ABC(KQVM_OP_MOVE, 8, 4, 0),          /* 8 */
    KQVM_ABC(KQVM_OP_ACALLW, 8, 2, 0),        /* 9 r8 = b.twice() -> 10 */
    KQVM_ABC(KQVM_OP_ADDL, 9, 7, 8),          /* 10 */
    KQVM_ABC(KQVM_OP_HALT, 9, 0, 0),          /* 11 */
};
static const uint32_t f_init[] = { KQVM_ABC(KQVM_OP_SETF, 0, 0, 1), KQVM_ABC(KQVM_OP_RET0, 0, 0, 0) };
static const uint32_t f_twice[] = { KQVM_ABC(KQVM_OP_GETF, 1, 0, 0), KQVM_ABC(KQVM_OP_ADDL, 1, 1, 1), KQVM_ABC(KQVM_OP_RET, 1, 0, 0) };
static const kqvm_fn_t fns[] = {
    { f_main, 0, 12, 0, KQVM_TYPE_INT64, 0, 10, 0, 0, k, 3, NULL, 0, NULL, 0, NULL, 0 },
    { f_init, 12, 2, S_W_INIT, KQVM_TYPE_NONE, 2, 2, 0, 0, NULL, 0, NULL, 0, NULL, 0, NULL, 0 },
    { f_twice, 14, 3, S_W_TWICE, KQVM_TYPE_INT64, 1, 2, 0, 0, NULL, 0, NULL, 0, NULL, 0, NULL, 0 },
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
    kqvm_method_desc_t m[2];
    memset(m, 0, sizeof m);
    m[0].name_idx = S_INIT; m[1].name_idx = S_TWICE;
    m[0].modifiers = m[1].modifiers = KQVM_MODIFIER_VIRTUAL;
    CHECK(kqvm_rtti_set_class(&rtti, WORKER, S_WORKER, NULL, 0, n_field, 1, m, 2), "Worker");
    kqvm_rtti_set_class_kind(&rtti, WORKER, 1, 0);
    kqvm_rtti_freeze(&rtti);

    kqvm_cpu_init(&cpu, &mem, &rtti);
    kqvm_globals_t root_globals;
    memset(&root_globals, 0, sizeof root_globals);
    root_globals.buf = mem.buf;
    root_globals.total_size = mem.heap_base;
    root_globals.root_cpu = &cpu;
    kqvm_actor_registry_t reg;
    kqvm_actor_registry_init(&reg);
    kqvm_scheduler_t sched;                      /* the default scheduler, so that the named pool counts as concurrent */
    CHECK(kqvm_scheduler_init(&sched, &reg) && kqvm_scheduler_start(&sched, 1), "scheduler");
    cpu.actor_registry = &reg;
    cpu.globals = &root_globals;
    mem.globals = &root_globals;

    k[0].tag = KQVM_TYPE_UINT32; k[0].v.u = WORKER;
    k[1].tag = KQVM_TYPE_STRING; k[1].v.u = kqvm_cpu_alloc_string_result(&cpu, "pool", 4);
    kqvm_cpu_root_push(&cpu, k[1].v.u);
    k[2].tag = KQVM_TYPE_UINT32; k[2].v.u = 2;
    kqvm_prog_t prog;
    memset(&prog, 0, sizeof prog);
    prog.rtti = &rtti; prog.fields = fields; prog.field_count = 1;
    prog.fns = fns; prog.fn_count = 3; prog.entry = 0;
    kqvm_vm_t vm;
    CHECK(kqvm_vm_init(&vm, &cpu, &prog), "init");
    kqvm_status_t st = kqvm_vm_run(&vm, 0);
    CHECK(st == KQVM_STATUS_HALTED, "status %d, fault 0x%02X at word %ld of fn %ld", (int)st, vm.fault_opcode,
          (long)(vm.pc - vm.fn->code - 1), (long)(vm.fn - fns));
    CHECK(cpu.halt_code == 52, "halt %d, expected 52", cpu.halt_code);
    {
        kqvm_actor_t* a = kqvm_actor_lookup(&reg, kqvm_vm_root_slot(&vm, 1).v.u);
        kqvm_actor_t* b = kqvm_actor_lookup(&reg, kqvm_vm_root_slot(&vm, 4).v.u);
        CHECK(a != NULL && b != NULL && a->pool != NULL && a->pool == b->pool && a->pool != &sched, "both actors on the named pool");
    }
    kqvm_vm_free(&vm);
    kqvm_scheduler_shutdown(&sched);
    kqvm_scheduler_destroy(&sched);
    kqvm_actor_registry_destroy(&reg);
    if (root_globals.mutex != NULL) pal_mutex_destroy(root_globals.mutex);
    kqvm_rtti_destroy(&rtti);
    kqvm_mem_destroy(&mem);
    if (failures == 0) {
        printf("test_vm_actors_pool: all passed\n");
        return 0;
    }
    printf("test_vm_actors_pool: %d failure(s)\n", failures);
    return 1;
}
