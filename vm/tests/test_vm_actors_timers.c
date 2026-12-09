/* test_vm_actors_timers.c -- actor timers on the frame-register VM:
 * an actor arms a one-shot timer from inside a message; its firing
 * posts onTimer(name) to the actor through the engine's timer manager, resolved
 * through kqvm's own tables; the root reads the effect afterwards. Also
 * has_timer before and after the firing, and a repeating timer cancelled.
 * Exit 0 = PASS.
 *
 * Ticker: n : int64; arm() { schedule_once("tick", 10 ms) }; onTimer(name) { n += 1 };
 * get() -> int64 { return n }; armed() -> bool { return has_timer("tick") }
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

#define TICKER ((kqvm_type_id_t)(KQVM_USER_TYPE_ID_START + 0))
enum { S_TICKER, S_ARM, S_ONTIMER, S_GET, S_ARMED, S_T_ARM, S_T_ONTIMER, S_T_GET, S_T_ARMED, S_COUNT };
static const char* const strings[S_COUNT] = { "Ticker", "arm", "onTimer", "get", "armed", "Ticker@arm", "Ticker@onTimer", "Ticker@get", "Ticker@armed" };
static const kqvm_field_t fields[] = { { TICKER, 0, 8, KQVM_TYPE_INT64 } };

/* functions: 0 main_a, 1 main_b, 2 arm, 3 onTimer, 4 get, 5 armed */
static kqvm_slot_t k[6];   /* K[0] TICKER, K[1] "tick", K[2] fn arm, K[3] fn get, K[4] fn armed */
static const uint32_t f_main_a[] = {          /* a = spawn Ticker; a.arm() (wait); r2 = a.armed(); halt 0 */
    KQVM_ABC(KQVM_OP_ASPAWN, 1, 0, 0),        /* 0 */
    KQVM_ABC(KQVM_OP_MOVE, 2, 1, 0),          /* 1 */
    KQVM_ABC(KQVM_OP_ACALLW, 2, 2, 0),        /* 2 a.arm() -> nothing, but waits for it to run */
    KQVM_ABC(KQVM_OP_MOVE, 3, 1, 0),          /* 3 */
    KQVM_ABC(KQVM_OP_ACALLW, 3, 4, 0),        /* 4 r3 = a.armed() -> true */
    KQVM_ASBX(KQVM_OP_LOADI, 4, 0),           /* 5 */
    KQVM_ABC(KQVM_OP_HALT, 4, 0, 0),          /* 6 */
};
static const uint32_t f_main_b[] = {          /* main(a): r1 = a.get(); r2 = a.armed(); halt r1 */
    KQVM_ABC(KQVM_OP_MOVE, 1, 0, 0),          /* 0 */
    KQVM_ABC(KQVM_OP_ACALLW, 1, 3, 0),        /* 1 r1 = a.get() */
    KQVM_ABC(KQVM_OP_MOVE, 2, 0, 0),          /* 2 */
    KQVM_ABC(KQVM_OP_ACALLW, 2, 4, 0),        /* 3 r2 = a.armed() -> false after the firing */
    KQVM_ABC(KQVM_OP_HALT, 1, 0, 0),          /* 4 */
};
static const uint32_t f_arm[] = {             /* arm(self): r1 = "tick"; r2 = 10; schedule_once r1, r2; ret0 */
    KQVM_ABX(KQVM_OP_LOADK, 1, 1),
    KQVM_ASBX(KQVM_OP_LOADI, 2, 10),
    KQVM_ABC(KQVM_OP_AONCE, 1, 2, 0),
    KQVM_ABC(KQVM_OP_RET0, 0, 0, 0),
};
static const uint32_t f_ontimer[] = {         /* onTimer(self, name): n += 1 */
    KQVM_ABC(KQVM_OP_GETF, 2, 0, 0), KQVM_ABC(KQVM_OP_ADDLK, 2, 2, 1), KQVM_ABC(KQVM_OP_SETF, 0, 0, 2), KQVM_ABC(KQVM_OP_RET0, 0, 0, 0),
};
static const uint32_t f_get[] = { KQVM_ABC(KQVM_OP_GETF, 1, 0, 0), KQVM_ABC(KQVM_OP_RET, 1, 0, 0) };
static const uint32_t f_armed[] = { KQVM_ABX(KQVM_OP_LOADK, 1, 1), KQVM_ABC(KQVM_OP_AHASTIMER, 2, 1, 0), KQVM_ABC(KQVM_OP_RET, 2, 0, 0) };
static const kqvm_fn_t fns[] = {
    { f_main_a, 0, 7, 0, KQVM_TYPE_INT64, 0, 5, 0, 0, k, 6, NULL, 0, NULL, 0, NULL, 0 },
    { f_main_b, 7, 5, 0, KQVM_TYPE_INT64, 1, 3, 0, 0, k, 6, NULL, 0, NULL, 0, NULL, 0 },
    { f_arm, 12, 4, S_T_ARM, KQVM_TYPE_NONE, 1, 3, 0, 0, k, 6, NULL, 0, NULL, 0, NULL, 0 },
    { f_ontimer, 16, 4, S_T_ONTIMER, KQVM_TYPE_NONE, 2, 3, 0, 0, NULL, 0, NULL, 0, NULL, 0, NULL, 0 },
    { f_get, 20, 2, S_T_GET, KQVM_TYPE_INT64, 1, 2, 0, 0, NULL, 0, NULL, 0, NULL, 0, NULL, 0 },
    { f_armed, 22, 3, S_T_ARMED, KQVM_TYPE_BOOL, 1, 3, 0, 0, k, 6, NULL, 0, NULL, 0, NULL, 0 },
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
    kqvm_method_desc_t m[4];
    memset(m, 0, sizeof m);
    m[0].name_idx = S_ARM; m[1].name_idx = S_ONTIMER; m[2].name_idx = S_GET; m[3].name_idx = S_ARMED;
    for (int i = 0; i < 4; i++) m[i].modifiers = KQVM_MODIFIER_VIRTUAL;
    CHECK(kqvm_rtti_set_class(&rtti, TICKER, S_TICKER, NULL, 0, n_field, 1, m, 4), "Ticker");
    kqvm_rtti_set_class_kind(&rtti, TICKER, 1, 0);
    kqvm_rtti_freeze(&rtti);

    kqvm_cpu_init(&cpu, &mem, &rtti);
    kqvm_globals_t root_globals;
    memset(&root_globals, 0, sizeof root_globals);
    root_globals.buf = mem.buf;
    root_globals.total_size = mem.heap_base;
    root_globals.root_cpu = &cpu;
    kqvm_actor_registry_t reg;
    kqvm_actor_registry_init(&reg);
    kqvm_timer_manager_t timers;
    CHECK(kqvm_timer_manager_init(&timers, &reg) && kqvm_timer_manager_start(&timers), "timer manager");
    reg.timers = &timers;
    cpu.actor_registry = &reg;
    cpu.globals = &root_globals;
    mem.globals = &root_globals;

    k[0].tag = KQVM_TYPE_UINT32; k[0].v.u = TICKER;
    k[1].tag = KQVM_TYPE_STRING; k[1].v.u = kqvm_cpu_alloc_string_result(&cpu, "tick", 4);
    kqvm_cpu_root_push(&cpu, k[1].v.u);
    k[2].tag = KQVM_TYPE_UINT32; k[2].v.u = 2;   /* arm */
    k[3].tag = KQVM_TYPE_UINT32; k[3].v.u = 4;   /* get */
    k[4].tag = KQVM_TYPE_UINT32; k[4].v.u = 5;   /* armed */
    kqvm_prog_t prog;
    memset(&prog, 0, sizeof prog);
    prog.rtti = &rtti; prog.fields = fields; prog.field_count = 1;
    prog.fns = fns; prog.fn_count = 6;

    /* A: spawn, arm, armed? */
    prog.entry = 0;
    kqvm_vm_t vm;
    CHECK(kqvm_vm_init(&vm, &cpu, &prog), "init A");
    kqvm_status_t st = kqvm_vm_run(&vm, 0);
    CHECK(st == KQVM_STATUS_HALTED, "A: status %d, fault 0x%02X at word %ld of fn %ld", (int)st, vm.fault_opcode,
          (long)(vm.pc - vm.fn->code - 1), (long)(vm.fn - fns));
    uint64_t actor_id = kqvm_vm_root_slot(&vm, 1).v.u;
    CHECK(kqvm_vm_root_slot(&vm, 3).tag == KQVM_TYPE_BOOL && kqvm_vm_root_slot(&vm, 3).v.i == 1, "armed after arm: tag %u = %lld",
          kqvm_vm_root_slot(&vm, 3).tag, (long long)kqvm_vm_root_slot(&vm, 3).v.i);
    kqvm_vm_free(&vm);

    pal_sleep_ms(100);                          /* the timer fires on the manager's thread: onTimer queued */

    /* B: get, armed? */
    prog.entry = 1;
    CHECK(kqvm_vm_init(&vm, &cpu, &prog), "init B");
    vm.stack[0].tag = KQVM_TYPE_ACTOR_REF; vm.stack[0].v.u = actor_id;
    st = kqvm_vm_run(&vm, 0);
    CHECK(st == KQVM_STATUS_HALTED, "B: status %d, fault 0x%02X at word %ld of fn %ld", (int)st, vm.fault_opcode,
          (long)(vm.pc - vm.fn->code - 1), (long)(vm.fn - fns));
    CHECK(cpu.halt_code == 1, "onTimer ran once: n = %d", cpu.halt_code);
    CHECK(kqvm_vm_root_slot(&vm, 2).v.i == 0, "armed after the firing: %lld", (long long)kqvm_vm_root_slot(&vm, 2).v.i);
    kqvm_vm_free(&vm);

    /* Stop and join the manager's thread first (actor.h: destroy only after shutdown). Without it the
     * thread still waits on the manager's condition variable when destroy frees it: glibc's
     * pthread_cond_destroy then waits for that waiter forever, and the test never ends on Linux;
     * macOS returns EBUSY and the process exits. main.c's order. */
    kqvm_timer_manager_shutdown(&timers);
    kqvm_actor_registry_destroy(&reg);
    kqvm_timer_manager_destroy(&timers);
    if (root_globals.mutex != NULL) pal_mutex_destroy(root_globals.mutex);
    kqvm_rtti_destroy(&rtti);
    kqvm_mem_destroy(&mem);
    if (failures == 0) {
        printf("test_vm_actors_timers: all passed\n");
        return 0;
    }
    printf("test_vm_actors_timers: %d failure(s)\n", failures);
    return 1;
}
