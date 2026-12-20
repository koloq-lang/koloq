/* test_vm_actors_hooks.c -- onBeforeMessage / onAfterMessage on the frame-register
 * VM: the two hooks wrap
 * every application message of an actor whose class overrides them, with the
 * handler's compiled name and, after, whether it completed; lifecycle messages
 * (init, onStart) are not wrapped; an actor whose class does not override them
 * resolves them once to "none" and never calls the base's empty bodies. A crashing
 * message runs onAfterMessage(ok = false) on the crashed instance; nobody waiting for it,
 * the unsupervised actor then stops and gives its heap back.
 * Exit 0 = PASS.
 *
 * Base (plays root's Actor): onBeforeMessage(method) {}; onAfterMessage(method, ok) {}
 * Logger extends Base: calls, oks, fails, cmp : int64;
 *   onBeforeMessage(method) { calls += 1; cmp = str_cmp(method, "Logger@work") }
 *   onAfterMessage(method, ok) { oks += ok; fails += 1 - ok }
 *   init() {}; onStart() {}; work(x) -> int64 { return x + x }; boom() { throw new Boom }
 * Quiet extends Base: ping() -> int64 { return 7 }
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

#define BASE   ((kqvm_type_id_t)(KQVM_USER_TYPE_ID_START + 0))
#define LOGGER ((kqvm_type_id_t)(KQVM_USER_TYPE_ID_START + 1))
#define QUIET  ((kqvm_type_id_t)(KQVM_USER_TYPE_ID_START + 2))
#define BOOM   ((kqvm_type_id_t)(KQVM_USER_TYPE_ID_START + 3))
enum { S_BASE, S_LOGGER, S_QUIET, S_BOOM, S_MESSAGE, S_BEFORE, S_AFTER, S_INIT, S_ONSTART, S_WORK, S_BOOMM, S_PING,
       S_B_BEFORE, S_B_AFTER, S_L_BEFORE, S_L_AFTER, S_L_INIT, S_L_ONSTART, S_L_WORK, S_L_BOOM, S_Q_PING, S_COUNT };
static const char* const strings[S_COUNT] = {
    "Base", "Logger", "Quiet", "Boom", "message", "onBeforeMessage", "onAfterMessage", "init", "onStart", "work", "boom", "ping",
    "Base@onBeforeMessage", "Base@onAfterMessage", "Logger@onBeforeMessage", "Logger@onAfterMessage", "Logger@init",
    "Logger@onStart", "Logger@work", "Logger@boom", "Quiet@ping" };
/* fields table: 0 calls, 1 oks, 2 fails, 3 name (the last `method` seen), 4 Boom.message */
static const kqvm_field_t fields[] = {
    { LOGGER, 0, 8, KQVM_TYPE_INT64 }, { LOGGER, 0, 16, KQVM_TYPE_INT64 }, { LOGGER, 0, 24, KQVM_TYPE_INT64 },
    { LOGGER, 0, 32, KQVM_TYPE_STRING }, { BOOM, S_MESSAGE, 8, KQVM_TYPE_STRING } };

/* functions: 0 main_work, 1 main_boom, 2 main_quiet, 3 Base@before, 4 Base@after, 5 Logger@before,
 *            6 Logger@after, 7 Logger@init, 8 Logger@onStart, 9 Logger@work, 10 Logger@boom, 11 Quiet@ping,
 *            12 main_boom_wait */
static kqvm_slot_t k[8];   /* K[0] LOGGER, K[1] QUIET, K[2] BOOM, K[3] "Logger@work", K[4] fn work, K[5] fn boom, K[6] fn ping */
static const uint32_t f_main_work[] = {       /* l = spawn Logger; r2 = l; r3 = 21; r2 = l.work(21); halt r2 -> 42 */
    KQVM_ABC(KQVM_OP_ASPAWN, 1, 0, 0),        /* 0 */
    KQVM_ABC(KQVM_OP_MOVE, 2, 1, 0),          /* 1 */
    KQVM_ASBX(KQVM_OP_LOADI, 3, 21),          /* 2 */
    KQVM_ABC(KQVM_OP_ACALLW, 2, 4, 1),        /* 3 */
    KQVM_ABC(KQVM_OP_HALT, 2, 0, 0),          /* 4 */
};
static const uint32_t f_main_boom[] = {       /* main(l): l.boom(); halt 0 */
    KQVM_ABC(KQVM_OP_ACALL, 0, 5, 0),         /* 0 */
    KQVM_ASBX(KQVM_OP_LOADI, 1, 0),           /* 1 */
    KQVM_ABC(KQVM_OP_HALT, 1, 0, 0),          /* 2 */
};
static const uint32_t f_main_boom_wait[] = {  /* main(l): l.boom() awaited (the root faults); halt 0 */
    KQVM_ABC(KQVM_OP_ACALLW, 0, 5, 0),        /* 0 */
    KQVM_ASBX(KQVM_OP_LOADI, 1, 0),           /* 1 */
    KQVM_ABC(KQVM_OP_HALT, 1, 0, 0),          /* 2 */
};
static const uint32_t f_main_quiet[] = {      /* q = spawn Quiet; r2 = q.ping(); halt r2 -> 7 */
    KQVM_ABC(KQVM_OP_ASPAWN, 1, 1, 0),        /* 0 */
    KQVM_ABC(KQVM_OP_MOVE, 2, 1, 0),          /* 1 */
    KQVM_ABC(KQVM_OP_ACALLW, 2, 6, 0),        /* 2 */
    KQVM_ABC(KQVM_OP_HALT, 2, 0, 0),          /* 3 */
};
static const uint32_t f_ret0[] = { KQVM_ABC(KQVM_OP_RET0, 0, 0, 0) };
static const uint32_t f_l_before[] = {        /* (self, method): calls += 1; name = method */
    KQVM_ABC(KQVM_OP_GETF, 2, 0, 0), KQVM_ABC(KQVM_OP_ADDLK, 2, 2, 1), KQVM_ABC(KQVM_OP_SETF, 0, 0, 2),
    KQVM_ABC(KQVM_OP_SETF, 0, 3, 1),
    KQVM_ABC(KQVM_OP_RET0, 0, 0, 0),
};
static const uint32_t f_l_after[] = {         /* (self, method, ok): oks += ok; fails += 1 - ok */
    KQVM_ABC(KQVM_OP_GETF, 3, 0, 1), KQVM_ABC(KQVM_OP_ADDL, 3, 3, 2), KQVM_ABC(KQVM_OP_SETF, 0, 1, 3),
    KQVM_ASBX(KQVM_OP_LOADI, 4, 1), KQVM_ABC(KQVM_OP_SUBL, 4, 4, 2),
    KQVM_ABC(KQVM_OP_GETF, 3, 0, 2), KQVM_ABC(KQVM_OP_ADDL, 3, 3, 4), KQVM_ABC(KQVM_OP_SETF, 0, 2, 3),
    KQVM_ABC(KQVM_OP_RET0, 0, 0, 0),
};
static const uint32_t f_l_work[] = { KQVM_ABC(KQVM_OP_ADDL, 2, 1, 1), KQVM_ABC(KQVM_OP_RET, 2, 0, 0) };
static const uint32_t f_l_boom[] = { KQVM_ABX(KQVM_OP_NEWOBJ, 1, 2), KQVM_ABC(KQVM_OP_THROW, 1, 0, 0) };
static const uint32_t f_q_ping[] = { KQVM_ASBX(KQVM_OP_LOADI, 1, 7), KQVM_ABC(KQVM_OP_RET, 1, 0, 0) };
static const kqvm_fn_t fns[] = {
    { f_main_work, 0, 5, 0, KQVM_TYPE_INT64, 0, 4, 0, 0, k, 8, NULL, 0, NULL, 0, NULL, 0 },
    { f_main_boom, 5, 3, 0, KQVM_TYPE_INT64, 1, 2, 0, 0, k, 8, NULL, 0, NULL, 0, NULL, 0 },
    { f_main_quiet, 8, 4, 0, KQVM_TYPE_INT64, 0, 3, 0, 0, k, 8, NULL, 0, NULL, 0, NULL, 0 },
    { f_ret0, 12, 1, S_B_BEFORE, KQVM_TYPE_NONE, 2, 2, 0, 0, NULL, 0, NULL, 0, NULL, 0, NULL, 0 },
    { f_ret0, 13, 1, S_B_AFTER, KQVM_TYPE_NONE, 3, 3, 0, 0, NULL, 0, NULL, 0, NULL, 0, NULL, 0 },
    { f_l_before, 14, 5, S_L_BEFORE, KQVM_TYPE_NONE, 2, 3, 0, 0, k, 8, NULL, 0, NULL, 0, NULL, 0 },
    { f_l_after, 19, 9, S_L_AFTER, KQVM_TYPE_NONE, 3, 5, 0, 0, NULL, 0, NULL, 0, NULL, 0, NULL, 0 },
    { f_ret0, 28, 1, S_L_INIT, KQVM_TYPE_NONE, 1, 1, 0, 0, NULL, 0, NULL, 0, NULL, 0, NULL, 0 },
    { f_ret0, 29, 1, S_L_ONSTART, KQVM_TYPE_NONE, 1, 1, 0, 0, NULL, 0, NULL, 0, NULL, 0, NULL, 0 },
    { f_l_work, 30, 2, S_L_WORK, KQVM_TYPE_INT64, 2, 3, 0, 0, NULL, 0, NULL, 0, NULL, 0, NULL, 0 },
    { f_l_boom, 32, 2, S_L_BOOM, KQVM_TYPE_NONE, 1, 2, 0, 0, k, 8, NULL, 0, NULL, 0, NULL, 0 },
    { f_q_ping, 34, 2, S_Q_PING, KQVM_TYPE_INT64, 1, 2, 0, 0, NULL, 0, NULL, 0, NULL, 0, NULL, 0 },
    { f_main_boom_wait, 36, 3, 0, KQVM_TYPE_INT64, 1, 2, 0, 0, k, 8, NULL, 0, NULL, 0, NULL, 0 },
};

static kqvm_cpu_t cpu;
static kqvm_prog_t prog;

static kqvm_status_t run_main(uint32_t entry, uint64_t actor_id, int* halt_code, uint64_t* out_slot1) {
    kqvm_vm_t vm;
    prog.entry = entry;
    if (!kqvm_vm_init(&vm, &cpu, &prog)) { printf("FAIL: vm init\n"); failures++; return KQVM_STATUS_FAULTED; }
    if (actor_id != 0) { vm.stack[0].tag = KQVM_TYPE_ACTOR_REF; vm.stack[0].v.u = actor_id; }
    cpu.halt_code = -1;
    kqvm_status_t st = kqvm_vm_run(&vm, 0);
    if (halt_code != NULL) *halt_code = cpu.halt_code;
    if (out_slot1 != NULL) *out_slot1 = kqvm_vm_root_slot(&vm, 1).v.u;
    kqvm_vm_free(&vm);
    return st;
}

static int64_t field_i64(const kqvm_actor_t* a, uint32_t offset) {
    int64_t v; memcpy(&v, a->mem.buf + a->instance_addr + offset, 8); return v;
}

/* Whether the string field at `offset` of the actor's instance reads `expected`. */
static int field_str_is(kqvm_actor_t* a, uint32_t offset, const char* expected) {
    uint64_t addr = (uint64_t)field_i64(a, offset);
    uint32_t len = 0;
    const uint8_t* bytes = addr != 0 ? kqvm_string_bytes(&a->mem, addr, &len) : NULL;
    return bytes != NULL && len == strlen(expected) && memcmp(bytes, expected, len) == 0;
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
    kqvm_type_id_t l_fields[4] = { KQVM_TYPE_INT64, KQVM_TYPE_INT64, KQVM_TYPE_INT64, KQVM_TYPE_INT64 };
    kqvm_type_id_t message_field[1] = { KQVM_TYPE_STRING };
    kqvm_type_id_t base_parent[1] = { BASE };
    kqvm_method_desc_t bm[2], lm[6], qm[1];
    memset(bm, 0, sizeof bm); memset(lm, 0, sizeof lm); memset(qm, 0, sizeof qm);
    bm[0].name_idx = S_BEFORE; bm[1].name_idx = S_AFTER;
    const int lnames[6] = { S_BEFORE, S_AFTER, S_INIT, S_ONSTART, S_WORK, S_BOOMM };
    for (int i = 0; i < 6; i++) lm[i].name_idx = (uint32_t)lnames[i];
    qm[0].name_idx = S_PING;
    for (int i = 0; i < 2; i++) bm[i].modifiers = KQVM_MODIFIER_VIRTUAL;
    for (int i = 0; i < 6; i++) lm[i].modifiers = KQVM_MODIFIER_VIRTUAL;
    qm[0].modifiers = KQVM_MODIFIER_VIRTUAL;
    CHECK(kqvm_rtti_set_class(&rtti, BASE, S_BASE, NULL, 0, NULL, 0, bm, 2), "Base");
    CHECK(kqvm_rtti_set_class(&rtti, LOGGER, S_LOGGER, base_parent, 1, l_fields, 4, lm, 6), "Logger");
    CHECK(kqvm_rtti_set_class(&rtti, QUIET, S_QUIET, base_parent, 1, NULL, 0, qm, 1), "Quiet");
    CHECK(kqvm_rtti_set_class(&rtti, BOOM, S_BOOM, NULL, 0, message_field, 1, NULL, 0), "Boom");
    kqvm_rtti_set_field_meta(&rtti, BOOM, 0, S_MESSAGE, 0);
    kqvm_rtti_set_class_kind(&rtti, BASE, 1, 0);
    kqvm_rtti_set_class_kind(&rtti, LOGGER, 1, 0);
    kqvm_rtti_set_class_kind(&rtti, QUIET, 1, 0);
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

    k[0].tag = KQVM_TYPE_UINT32; k[0].v.u = LOGGER;
    k[1].tag = KQVM_TYPE_UINT32; k[1].v.u = QUIET;
    k[2].tag = KQVM_TYPE_UINT32; k[2].v.u = BOOM;
    k[3].tag = KQVM_TYPE_STRING; k[3].v.u = kqvm_cpu_alloc_string_result(&cpu, "Logger@work", 11);
    kqvm_cpu_root_push(&cpu, k[3].v.u);
    k[4].tag = KQVM_TYPE_UINT32; k[4].v.u = 9;    /* work */
    k[5].tag = KQVM_TYPE_UINT32; k[5].v.u = 10;   /* boom */
    k[6].tag = KQVM_TYPE_UINT32; k[6].v.u = 11;   /* ping */
    memset(&prog, 0, sizeof prog);
    prog.rtti = &rtti; prog.fields = fields; prog.field_count = 5;
    prog.fns = fns; prog.fn_count = 13;

    int halt; uint64_t id; kqvm_status_t st;

    /* 1. a reply-expecting message wrapped: before (name seen), after (ok); init/onStart not wrapped */
    st = run_main(0, 0, &halt, &id);
    CHECK(st == KQVM_STATUS_HALTED && halt == 42, "work: status %d halt %d", (int)st, halt);
    kqvm_actor_t* l = kqvm_actor_lookup(&reg, id);
    CHECK(l != NULL && l->vm != NULL, "a kqvm actor");
    CHECK(l->hooks_resolved && l->hook_before != KQVM_ACTOR_NO_HOOK && l->hook_after != KQVM_ACTOR_NO_HOOK, "Logger's overrides resolved");
    CHECK(field_i64(l, 8) == 1, "onBeforeMessage once (init and onStart not wrapped): calls = %lld", (long long)field_i64(l, 8));
    CHECK(field_str_is(l, 32, "Logger@work"), "method is the handler's compiled name");
    CHECK(field_i64(l, 16) == 1 && field_i64(l, 24) == 0, "onAfterMessage(ok = true): oks %lld fails %lld", (long long)field_i64(l, 16), (long long)field_i64(l, 24));

    /* 2. a crashing message its caller waits for: after (ok = false), on the crashed instance,
     * which goes on (the failure is the caller's) */
    st = run_main(12, id, &halt, NULL);
    CHECK(st == KQVM_STATUS_FAULTED, "an awaited boom fails the caller: status %d", (int)st);
    CHECK(l->state == KQVM_ACTOR_RUNNABLE && !l->heap_released, "the actor goes on: state %d", (int)l->state);
    CHECK(field_i64(l, 8) == 2 && field_str_is(l, 32, "Logger@boom"), "before boom: calls %lld", (long long)field_i64(l, 8));
    CHECK(field_i64(l, 16) == 1 && field_i64(l, 24) == 1, "onAfterMessage(ok = false): oks %lld fails %lld", (long long)field_i64(l, 16), (long long)field_i64(l, 24));

    /* 3. a crashing fire-and-forget message: nobody takes the failure, the unsupervised actor
     * stops and its heap is given back */
    st = run_main(1, id, &halt, NULL);
    CHECK(st == KQVM_STATUS_HALTED, "boom posted: status %d", (int)st);
    kqvm_actor_scheduler_run(&reg);
    CHECK(l->state == KQVM_ACTOR_STOPPED && l->heap_released, "unsupervised: stopped, heap given back (state %d, released %d)",
          (int)l->state, l->heap_released);

    /* 4. a class that does not override them: resolved to none once, the base's empty bodies never run */
    st = run_main(2, 0, &halt, &id);
    CHECK(st == KQVM_STATUS_HALTED && halt == 7, "ping: status %d halt %d", (int)st, halt);
    kqvm_actor_t* q = kqvm_actor_lookup(&reg, id);
    CHECK(q != NULL && q->hooks_resolved && q->hook_before == KQVM_ACTOR_NO_HOOK && q->hook_after == KQVM_ACTOR_NO_HOOK,
          "Quiet: no hook (resolved %d, before %llx, after %llx)", q ? q->hooks_resolved : -1,
          q ? (unsigned long long)q->hook_before : 0, q ? (unsigned long long)q->hook_after : 0);

    kqvm_actor_registry_destroy(&reg);
    if (root_globals.mutex != NULL) pal_mutex_destroy(root_globals.mutex);
    kqvm_rtti_destroy(&rtti);
    kqvm_mem_destroy(&mem);
    if (failures == 0) {
        printf("test_vm_actors_hooks: all passed\n");
        return 0;
    }
    printf("test_vm_actors_hooks: %d failure(s)\n", failures);
    return 1;
}
