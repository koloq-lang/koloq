/* test_vm_actors.c -- actors on the frame-register VM: spawn with
 * init arguments, a fire-and-forget call, a blocking call whose reply lands in
 * the caller's slot, self and sender, an asynchronous call awaited through its
 * future. The root waits in place (no scheduler started: the registry's inline
 * drain runs the mailboxes, as kqvm does without workers). Exit 0 = PASS.
 *
 * Counter (an actor class): n : int64; init(v) { n = v }; add(x) { n += x };
 * get() -> int64 { return n }; who() -> actor_ref { return sender }.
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
enum { S_COUNTER, S_INIT, S_ADD, S_GET, S_WHO, S_C_INIT, S_C_ADD, S_C_GET, S_C_WHO, S_COUNT };
static const char* const strings[S_COUNT] = { "Counter", "init", "add", "get", "who", "Counter@init", "Counter@add", "Counter@get", "Counter@who" };
static const kqvm_field_t fields[] = { { COUNTER, 0, 8, KQVM_TYPE_INT64 } };   /* 0: Counter.n */

/* the functions: 0 main, 1 init, 2 add, 3 get, 4 who */
static kqvm_slot_t k[5];     /* K[0] = COUNTER, K[1] = fn init, K[2] = fn add, K[3] = fn get, K[4] = fn who */
static const uint32_t f_main[] = {
    KQVM_ASBX(KQVM_OP_LOADI, 2, 5),           /* 0 init argument 5 at r2 */
    KQVM_ABC(KQVM_OP_ASPAWN, 1, 0, 1),        /* 1 r1 = spawn Counter(5) */
    KQVM_ASBX(KQVM_OP_LOADI, 2, 3),           /* 2 */
    KQVM_ABC(KQVM_OP_ACALL, 1, 2, 1),         /* 3 r1.add(3), no reply */
    KQVM_ABC(KQVM_OP_MOVE, 3, 1, 0),          /* 4 */
    KQVM_ABC(KQVM_OP_ACALLW, 3, 3, 0),        /* 5 r3 = r1.get() -> 8 */
    KQVM_ABC(KQVM_OP_MOVE, 4, 1, 0),          /* 6 */
    KQVM_ABC(KQVM_OP_ACALLA, 4, 3, 0),        /* 7 r4 = future of r1.get() */
    KQVM_ABC(KQVM_OP_MOVE, 5, 1, 0),          /* 8 */
    KQVM_ABC(KQVM_OP_ACALLW, 5, 4, 0),        /* 9 r5 = r1.who() -> the root's id (the sender) */
    KQVM_ABC(KQVM_OP_FWAIT, 6, 4, 0),         /* 10 r6 = await r4 -> 8 */
    KQVM_ABC(KQVM_OP_ASELF, 7, 0, 0),         /* 11 r7 = self (the root) */
    KQVM_ABC(KQVM_OP_ADDL, 8, 3, 6),          /* 12 r8 = 16 */
    KQVM_ABC(KQVM_OP_HALT, 8, 0, 0),          /* 13 */
};
static const uint32_t f_init[] = { KQVM_ABC(KQVM_OP_SETF, 0, 0, 1), KQVM_ABC(KQVM_OP_RET0, 0, 0, 0) };
static const uint32_t f_add[] = { KQVM_ABC(KQVM_OP_GETF, 2, 0, 0), KQVM_ABC(KQVM_OP_ADDL, 2, 2, 1), KQVM_ABC(KQVM_OP_SETF, 0, 0, 2), KQVM_ABC(KQVM_OP_RET0, 0, 0, 0) };
static const uint32_t f_get[] = { KQVM_ABC(KQVM_OP_GETF, 1, 0, 0), KQVM_ABC(KQVM_OP_RET, 1, 0, 0) };
static const uint32_t f_who[] = { KQVM_ABC(KQVM_OP_ASENDER, 1, 0, 0), KQVM_ABC(KQVM_OP_RET, 1, 0, 0) };
static const kqvm_fn_t fns[] = {
    { f_main, 0, 14, 0, KQVM_TYPE_INT64, 0, 9, 0, 0, k, 5, NULL, 0, NULL, 0, NULL, 0 },
    { f_init, 14, 2, S_C_INIT, KQVM_TYPE_NONE, 2, 2, 0, 0, NULL, 0, NULL, 0, NULL, 0, NULL, 0 },
    { f_add, 16, 4, S_C_ADD, KQVM_TYPE_NONE, 2, 3, 0, 0, NULL, 0, NULL, 0, NULL, 0, NULL, 0 },
    { f_get, 20, 2, S_C_GET, KQVM_TYPE_INT64, 1, 2, 0, 0, NULL, 0, NULL, 0, NULL, 0, NULL, 0 },
    { f_who, 22, 2, S_C_WHO, KQVM_TYPE_ACTOR_REF, 1, 2, 0, 0, NULL, 0, NULL, 0, NULL, 0, NULL, 0 },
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
    kqvm_method_desc_t methods[4];
    memset(methods, 0, sizeof methods);
    methods[0].name_idx = S_INIT; methods[0].modifiers = KQVM_MODIFIER_VIRTUAL;
    methods[1].name_idx = S_ADD; methods[1].modifiers = KQVM_MODIFIER_VIRTUAL;
    methods[2].name_idx = S_GET; methods[2].modifiers = KQVM_MODIFIER_VIRTUAL;
    methods[3].name_idx = S_WHO; methods[3].modifiers = KQVM_MODIFIER_VIRTUAL;
    CHECK(kqvm_rtti_set_class(&rtti, COUNTER, S_COUNTER, NULL, 0, n_field, 1, methods, 4), "Counter");
    kqvm_rtti_set_class_kind(&rtti, COUNTER, 1, 0);
    kqvm_rtti_freeze(&rtti);

    /* the root: its memory as the globals every actor shares, a registry, no scheduler */
    kqvm_cpu_init(&cpu, &mem, &rtti);
    kqvm_globals_t root_globals;
    memset(&root_globals, 0, sizeof root_globals);
    root_globals.buf = mem.buf;
    root_globals.total_size = mem.heap_base;
    kqvm_actor_registry_t reg;
    kqvm_actor_registry_init(&reg);
    cpu.actor_registry = &reg;
    cpu.globals = &root_globals;
    mem.globals = &root_globals;

    k[0].tag = KQVM_TYPE_UINT32; k[0].v.u = COUNTER;
    k[1].tag = KQVM_TYPE_UINT32; k[1].v.u = 1;
    k[2].tag = KQVM_TYPE_UINT32; k[2].v.u = 2;
    k[3].tag = KQVM_TYPE_UINT32; k[3].v.u = 3;
    k[4].tag = KQVM_TYPE_UINT32; k[4].v.u = 4;
    kqvm_prog_t prog;
    memset(&prog, 0, sizeof prog);
    prog.rtti = &rtti; prog.fields = fields; prog.field_count = 1;
    prog.fns = fns; prog.fn_count = 5; prog.entry = 0;
    kqvm_vm_t vm;
    CHECK(kqvm_vm_init(&vm, &cpu, &prog), "init");
    kqvm_status_t st = kqvm_vm_run(&vm, 0);
    CHECK(st == KQVM_STATUS_HALTED, "status %d, fault 0x%02X at word %ld of fn %ld", (int)st, vm.fault_opcode,
          (long)(vm.pc - vm.fn->code - 1), (long)(vm.fn - fns));
    CHECK(cpu.halt_code == 16, "halt %d, expected 16 (8 + 8)", cpu.halt_code);
    CHECK(kqvm_vm_root_slot(&vm, 3).v.i == 8 && kqvm_vm_root_slot(&vm, 3).tag == KQVM_TYPE_INT64, "get: %lld tag %u",
          (long long)kqvm_vm_root_slot(&vm, 3).v.i, kqvm_vm_root_slot(&vm, 3).tag);
    CHECK(kqvm_vm_root_slot(&vm, 6).v.i == 8, "future: %lld", (long long)kqvm_vm_root_slot(&vm, 6).v.i);
    CHECK(kqvm_vm_root_slot(&vm, 1).tag == KQVM_TYPE_ACTOR_REF && kqvm_vm_root_slot(&vm, 1).v.u != 0, "spawn: tag %u id %llu",
          kqvm_vm_root_slot(&vm, 1).tag, (unsigned long long)kqvm_vm_root_slot(&vm, 1).v.u);
    CHECK(kqvm_vm_root_slot(&vm, 5).tag == KQVM_TYPE_ACTOR_REF && kqvm_vm_root_slot(&vm, 5).v.u == kqvm_vm_root_slot(&vm, 7).v.u,
          "who: sender %llu, self %llu", (unsigned long long)kqvm_vm_root_slot(&vm, 5).v.u, (unsigned long long)kqvm_vm_root_slot(&vm, 7).v.u);
    {
        kqvm_actor_t* a = kqvm_actor_lookup(&reg, kqvm_vm_root_slot(&vm, 1).v.u);
        CHECK(a != NULL && a->vm != NULL, "the actor runs on its own kqvm");
        if (a != NULL) {
            int64_t n; memcpy(&n, a->mem.buf + a->instance_addr + 8, 8);
            CHECK(n == 8, "the actor's state: n = %lld", (long long)n);
        }
    }
    kqvm_vm_free(&vm);
    kqvm_actor_registry_destroy(&reg);
    kqvm_rtti_destroy(&rtti);
    kqvm_mem_destroy(&mem);
    if (failures == 0) {
        printf("test_vm_actors: all passed\n");
        return 0;
    }
    printf("test_vm_actors: %d failure(s)\n", failures);
    return 1;
}
