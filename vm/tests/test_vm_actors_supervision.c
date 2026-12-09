/* test_vm_actors_supervision.c -- supervision of actors on the frame-register VM:
 * an uncaught exception in a message runs `onError` on
 * the crashed instance, then the engine's supervisor re-instantiates a supervised
 * actor (state back to the spawn's init arguments, `init` -> `onRestart` ->
 * `onStart` replayed in that order) within its restart budget, and leaves an
 * unsupervised one, or one past its budget, FAULTED. The class's `.actor`
 * descriptor (KOLOQ_RUNTIME_DIR) is read by the kqvm spawn: supervision,
 * `[actor].name`, `[actor].pool`. Exit 0 = PASS.
 *
 * Crasher: count : int64; starts : int64; errors : int64;
 *   init(v) { count = v }; onStart() { starts += 1 }; onRestart(reason) { starts += 100 };
 *   onError(exc) { errors += 1 }; bump() { count += 1 }; get() -> count; starts() -> starts;
 *   boom() { throw new Boom("boom") }
 * Boom: message : string.
 */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include "kqvm/vm.h"
#include "kqvm/memory.h"
#include "kqvm/cpu.h"
#include "kqvm/actor.h"
#include "kqvm/pal.h"
#include "kqvm/timespan.h"
#include "kqvm_test_support.h"

static int failures = 0;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; printf("  FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

#define CRASHER ((kqvm_type_id_t)(KQVM_USER_TYPE_ID_START + 0))
#define BOOM    ((kqvm_type_id_t)(KQVM_USER_TYPE_ID_START + 1))
enum { S_CRASHER, S_BOOM, S_MESSAGE, S_INIT, S_ONSTART, S_ONRESTART, S_ONERROR, S_BUMP, S_GET, S_STARTS, S_BOOMM,
       S_C_INIT, S_C_ONSTART, S_C_ONRESTART, S_C_ONERROR, S_C_BUMP, S_C_GET, S_C_STARTS, S_C_BOOM, S_COUNT };
static const char* const strings[S_COUNT] = {
    "Crasher", "Boom", "message", "init", "onStart", "onRestart", "onError", "bump", "get", "starts", "boom",
    "Crasher@init", "Crasher@onStart", "Crasher@onRestart", "Crasher@onError", "Crasher@bump", "Crasher@get",
    "Crasher@starts", "Crasher@boom" };
/* fields table: 0 count, 1 starts, 2 errors, 3 Boom.message */
static const kqvm_field_t fields[] = {
    { CRASHER, 0, 8, KQVM_TYPE_INT64 }, { CRASHER, 0, 16, KQVM_TYPE_INT64 }, { CRASHER, 0, 24, KQVM_TYPE_INT64 },
    { BOOM, S_MESSAGE, 8, KQVM_TYPE_STRING } };

/* functions: 0 main_spawn, 1 main_boom, 2 main_read, 3 init, 4 onStart, 5 onRestart, 6 onError,
 *            7 bump, 8 get, 9 starts, 10 boom */
static kqvm_slot_t k[8];   /* K[0] CRASHER, K[1] BOOM, K[2] "boom", K[3] fn bump, K[4] fn get, K[5] fn starts, K[6] fn boom */
static const uint32_t f_main_spawn[] = {      /* a = spawn Crasher(5); a.bump(); a.bump(); r3 = a.get(); halt r3 -> 7 */
    KQVM_ASBX(KQVM_OP_LOADI, 2, 5),           /* 0 */
    KQVM_ABC(KQVM_OP_ASPAWN, 1, 0, 1),        /* 1 */
    KQVM_ABC(KQVM_OP_ACALL, 1, 3, 0),         /* 2 a.bump() */
    KQVM_ABC(KQVM_OP_ACALL, 1, 3, 0),         /* 3 a.bump() */
    KQVM_ABC(KQVM_OP_MOVE, 3, 1, 0),          /* 4 */
    KQVM_ABC(KQVM_OP_ACALLW, 3, 4, 0),        /* 5 r3 = a.get() */
    KQVM_ABC(KQVM_OP_HALT, 3, 0, 0),          /* 6 */
};
static const uint32_t f_main_boom[] = {       /* main(a): a.boom(); halt 0 -- the crash settles in the drain */
    KQVM_ABC(KQVM_OP_ACALL, 0, 6, 0),         /* 0 */
    KQVM_ASBX(KQVM_OP_LOADI, 1, 0),           /* 1 */
    KQVM_ABC(KQVM_OP_HALT, 1, 0, 0),          /* 2 */
};
static const uint32_t f_main_read[] = {       /* main(a): r1 = a.get(); r2 = a.starts(); halt r1 + r2 */
    KQVM_ABC(KQVM_OP_MOVE, 1, 0, 0),          /* 0 */
    KQVM_ABC(KQVM_OP_ACALLW, 1, 4, 0),        /* 1 */
    KQVM_ABC(KQVM_OP_MOVE, 2, 0, 0),          /* 2 */
    KQVM_ABC(KQVM_OP_ACALLW, 2, 5, 0),        /* 3 */
    KQVM_ABC(KQVM_OP_ADDL, 3, 1, 2),          /* 4 */
    KQVM_ABC(KQVM_OP_HALT, 3, 0, 0),          /* 5 */
};
static const uint32_t f_init[] = { KQVM_ABC(KQVM_OP_SETF, 0, 0, 1), KQVM_ABC(KQVM_OP_RET0, 0, 0, 0) };
static const uint32_t f_onstart[] = { KQVM_ABC(KQVM_OP_GETF, 1, 0, 1), KQVM_ABC(KQVM_OP_ADDLK, 1, 1, 1), KQVM_ABC(KQVM_OP_SETF, 0, 1, 1), KQVM_ABC(KQVM_OP_RET0, 0, 0, 0) };
static const uint32_t f_onrestart[] = { KQVM_ABC(KQVM_OP_GETF, 2, 0, 1), KQVM_ABC(KQVM_OP_ADDLK, 2, 2, 100), KQVM_ABC(KQVM_OP_SETF, 0, 1, 2), KQVM_ABC(KQVM_OP_RET0, 0, 0, 0) };
static const uint32_t f_onerror[] = { KQVM_ABC(KQVM_OP_GETF, 2, 0, 2), KQVM_ABC(KQVM_OP_ADDLK, 2, 2, 1), KQVM_ABC(KQVM_OP_SETF, 0, 2, 2), KQVM_ABC(KQVM_OP_RET0, 0, 0, 0) };
static const uint32_t f_bump[] = { KQVM_ABC(KQVM_OP_GETF, 1, 0, 0), KQVM_ABC(KQVM_OP_ADDLK, 1, 1, 1), KQVM_ABC(KQVM_OP_SETF, 0, 0, 1), KQVM_ABC(KQVM_OP_RET0, 0, 0, 0) };
static const uint32_t f_get[] = { KQVM_ABC(KQVM_OP_GETF, 1, 0, 0), KQVM_ABC(KQVM_OP_RET, 1, 0, 0) };
static const uint32_t f_starts[] = { KQVM_ABC(KQVM_OP_GETF, 1, 0, 1), KQVM_ABC(KQVM_OP_RET, 1, 0, 0) };
static const uint32_t f_boom[] = {            /* boom(self): e = new Boom; e.message = "boom"; throw e */
    KQVM_ABX(KQVM_OP_NEWOBJ, 1, 1),
    KQVM_ABX(KQVM_OP_LOADK, 2, 2),
    KQVM_ABC(KQVM_OP_SETF, 1, 3, 2),
    KQVM_ABC(KQVM_OP_THROW, 1, 0, 0),
};
static const kqvm_fn_t fns[] = {
    { f_main_spawn, 0, 7, 0, KQVM_TYPE_INT64, 0, 4, 0, 0, k, 8, NULL, 0, NULL, 0, NULL, 0 },
    { f_main_boom, 7, 3, 0, KQVM_TYPE_INT64, 1, 2, 0, 0, k, 8, NULL, 0, NULL, 0, NULL, 0 },
    { f_main_read, 10, 6, 0, KQVM_TYPE_INT64, 1, 4, 0, 0, k, 8, NULL, 0, NULL, 0, NULL, 0 },
    { f_init, 16, 2, S_C_INIT, KQVM_TYPE_NONE, 2, 2, 0, 0, NULL, 0, NULL, 0, NULL, 0, NULL, 0 },
    { f_onstart, 18, 4, S_C_ONSTART, KQVM_TYPE_NONE, 1, 2, 0, 0, NULL, 0, NULL, 0, NULL, 0, NULL, 0 },
    { f_onrestart, 22, 4, S_C_ONRESTART, KQVM_TYPE_NONE, 2, 3, 0, 0, NULL, 0, NULL, 0, NULL, 0, NULL, 0 },
    { f_onerror, 26, 4, S_C_ONERROR, KQVM_TYPE_NONE, 2, 3, 0, 0, NULL, 0, NULL, 0, NULL, 0, NULL, 0 },
    { f_bump, 30, 4, S_C_BUMP, KQVM_TYPE_NONE, 1, 2, 0, 0, NULL, 0, NULL, 0, NULL, 0, NULL, 0 },
    { f_get, 34, 2, S_C_GET, KQVM_TYPE_INT64, 1, 2, 0, 0, NULL, 0, NULL, 0, NULL, 0, NULL, 0 },
    { f_starts, 36, 2, S_C_STARTS, KQVM_TYPE_INT64, 1, 2, 0, 0, NULL, 0, NULL, 0, NULL, 0, NULL, 0 },
    { f_boom, 38, 4, S_C_BOOM, KQVM_TYPE_NONE, 1, 3, 0, 0, k, 8, NULL, 0, NULL, 0, NULL, 0 },
};

static kqvm_cpu_t cpu;
static kqvm_prog_t prog;

/* Runs `entry` on a fresh root VM over `cpu`, `actor_id` in slot 0 when not 0;
 * the status and the halt code come back, the VM is freed. */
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

/* The durations a descriptor writes: every case of the set the time module reads too
 * (tests/lang/modules/time/data/spans.txt), from the repository's root (the gate), vm (make),
 * a CMake build directory (ctest in vm/<dir>/tests) or the Windows gate's
 * (vm/build/win/tests, a level deeper). */
static void test_spans(void) {
    static const char* const where[] = {
        "tests/lang/modules/time/data/spans.txt",
        "../tests/lang/modules/time/data/spans.txt",
        "../../tests/lang/modules/time/data/spans.txt",
        "../../../tests/lang/modules/time/data/spans.txt",
        "../../../../tests/lang/modules/time/data/spans.txt",
        "../../../../../tests/lang/modules/time/data/spans.txt",
    };
    uint8_t* data = NULL;
    size_t size = 0;
    for (size_t w = 0; w < sizeof where / sizeof where[0] && data == NULL; w++) {
        if (!pal_read_file(where[w], &data, &size)) {
            data = NULL;
        }
    }
    CHECK(data != NULL, "spans: the cases file is not found");
    if (data == NULL) {
        return;
    }
    int cases = 0;
    size_t i = 0;
    while (i < size) {
        size_t start = i;
        while (i < size && data[i] != '\n') i++;
        const char* line = (const char*)data + start;
        size_t len = i - start;
        if (i < size) i++;
        if (len > 0 && line[len - 1] == '\r') len--;
        if (len == 0 || line[0] == '#') continue;
        const char* tab = (const char*)memchr(line, '\t', len);
        CHECK(tab != NULL, "spans: a line without a tab: %.*s", (int)len, line);
        if (tab == NULL) continue;
        size_t text_len = (size_t)(tab - line);
        const char* want = tab + 1;
        size_t want_len = len - text_len - 1;
        int64_t got = 0;
        int ok = kqvm_timespan_parse_ns(line, text_len, &got);
        if (want_len == 7 && memcmp(want, "refused", 7) == 0) {
            CHECK(!ok, "spans: '%.*s' read as %lld, expected refused", (int)text_len, line, (long long)got);
        } else {
            char num[32];
            size_t n = want_len < sizeof num - 1 ? want_len : sizeof num - 1;
            memcpy(num, want, n);
            num[n] = '\0';
            long long expected = strtoll(num, NULL, 10);
            CHECK(ok && got == expected, "spans: '%.*s' read as %s%lld, expected %lld", (int)text_len, line,
                  ok ? "" : "refused, ", (long long)got, expected);
        }
        cases++;
    }
    CHECK(cases >= 60, "spans: %d cases read", cases);
    pal_free(data);
}

int main(void) {
    test_spans();
    kqvm_mem_t mem;
    kqvm_rtti_table_t rtti;
    if (!kqvm_mem_init(&mem, 4u << 20, 1u << 20) || !kqvm_rtti_init(&rtti, 16)) {
        printf("FAIL: init\n");
        return 1;
    }
    kqvm_rtti_reserve_strings(&rtti, S_COUNT);
    for (unsigned i = 0; i < S_COUNT; i++) kqvm_rtti_set_string(&rtti, i, (const uint8_t*)strings[i], (uint32_t)strlen(strings[i]));
    kqvm_type_id_t c_fields[3] = { KQVM_TYPE_INT64, KQVM_TYPE_INT64, KQVM_TYPE_INT64 };
    kqvm_type_id_t message_field[1] = { KQVM_TYPE_STRING };
    kqvm_method_desc_t m[8];
    memset(m, 0, sizeof m);
    const int names[8] = { S_INIT, S_ONSTART, S_ONRESTART, S_ONERROR, S_BUMP, S_GET, S_STARTS, S_BOOMM };
    for (int i = 0; i < 8; i++) { m[i].name_idx = (uint32_t)names[i]; m[i].modifiers = KQVM_MODIFIER_VIRTUAL; }
    CHECK(kqvm_rtti_set_class(&rtti, CRASHER, S_CRASHER, NULL, 0, c_fields, 3, m, 8), "Crasher");
    CHECK(kqvm_rtti_set_class(&rtti, BOOM, S_BOOM, NULL, 0, message_field, 1, NULL, 0), "Boom");
    kqvm_rtti_set_field_meta(&rtti, BOOM, 0, S_MESSAGE, 0);
    kqvm_rtti_set_class_kind(&rtti, CRASHER, 1, 0);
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

    k[0].tag = KQVM_TYPE_UINT32; k[0].v.u = CRASHER;
    k[1].tag = KQVM_TYPE_UINT32; k[1].v.u = BOOM;
    k[2].tag = KQVM_TYPE_STRING; k[2].v.u = kqvm_cpu_alloc_string_result(&cpu, "boom", 4);
    kqvm_cpu_root_push(&cpu, k[2].v.u);
    k[3].tag = KQVM_TYPE_UINT32; k[3].v.u = 7;    /* bump */
    k[4].tag = KQVM_TYPE_UINT32; k[4].v.u = 8;    /* get */
    k[5].tag = KQVM_TYPE_UINT32; k[5].v.u = 9;    /* starts */
    k[6].tag = KQVM_TYPE_UINT32; k[6].v.u = 10;   /* boom */
    memset(&prog, 0, sizeof prog);
    prog.rtti = &rtti; prog.fields = fields; prog.field_count = 4;
    prog.fns = fns; prog.fn_count = 11;

    int halt; uint64_t id; kqvm_status_t st;

    /* 1. unsupervised: onError runs on the crashed instance, the actor stays FAULTED */
    st = run_main(0, 0, &halt, &id);
    CHECK(st == KQVM_STATUS_HALTED && halt == 7, "spawn+bumps: status %d halt %d", (int)st, halt);
    kqvm_actor_t* a = kqvm_actor_lookup(&reg, id);
    CHECK(a != NULL && a->vm != NULL && a->supervision == NULL, "an kqvm actor, unsupervised");
    st = run_main(1, id, &halt, NULL);
    CHECK(st == KQVM_STATUS_HALTED, "boom posted: status %d", (int)st);
    kqvm_actor_scheduler_run(&reg);                /* the crash and what follows settle */
    CHECK(a->cpu.status == KQVM_STATUS_FAULTED, "unsupervised crash leaves the actor FAULTED: status %d", (int)a->cpu.status);
    CHECK(field_i64(a, 24) == 1, "onError ran once on the crashed instance: errors = %lld", (long long)field_i64(a, 24));
    CHECK(field_i64(a, 8) == 7, "the crashed instance keeps its state: count = %lld", (long long)field_i64(a, 8));
    st = run_main(2, id, &halt, NULL);
    CHECK(st == KQVM_STATUS_FAULTED, "a wait on a dead actor fails: status %d", (int)st);

    /* 2. supervised, one-for-one, budget 2: two restarts replay init/onRestart/onStart, the third crash is declined */
    st = run_main(0, 0, &halt, &id);
    CHECK(st == KQVM_STATUS_HALTED && halt == 7, "spawn+bumps (2): status %d halt %d", (int)st, halt);
    a = kqvm_actor_lookup(&reg, id);
    kqvm_supervision_config_t cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.strategy = KQVM_SUPERVISION_ONE_FOR_ONE;
    cfg.max_restarts = 2;
    cfg.within_ns = 60000000000ULL;
    cfg.backoff = KQVM_SUPERVISION_BACKOFF_NONE;
    a->supervision = &cfg;
    for (int round = 1; round <= 2; round++) {
        st = run_main(1, id, &halt, NULL);
        kqvm_actor_scheduler_run(&reg);
        CHECK(a->cpu.status != KQVM_STATUS_FAULTED && a->state == KQVM_ACTOR_RUNNABLE, "restart %d: status %d state %d", round, (int)a->cpu.status, (int)a->state);
        st = run_main(2, id, &halt, NULL);      /* a fresh instance each time: 5 + (100 onRestart + 1 onStart) */
        CHECK(st == KQVM_STATUS_HALTED && halt == 106, "after restart %d: status %d, count + starts = %d (expected 106)",
              round, (int)st, halt);
    }
    st = run_main(1, id, &halt, NULL);
    kqvm_actor_scheduler_run(&reg);
    CHECK(a->cpu.status == KQVM_STATUS_FAULTED, "third crash within the window: budget exhausted, left FAULTED (status %d)", (int)a->cpu.status);
    a->supervision = NULL;
    kqvm_actor_registry_destroy(&reg);

    /* 3. the class's `.actor` descriptor: supervision, name and pool read by the kqvm spawn */
    char dir[512], path[600];
    kqvm_test_make_scratch_dir(dir, sizeof dir, "kqvm_actor_toml_");
    kqvm_test_join(path, sizeof path, dir, "crasher.actor");
    {
        FILE* f = pal_fopen(path, "wb");
        CHECK(f != NULL, "write %s", path);
        if (f != NULL) {
            fputs("[actor]\nclass = \"Crasher\"\nname = \"svc\"\npool = \"sup-pool\"\n\n"
                  "[supervision]\nstrategy = \"one-for-one\"\nmax_restarts = 3\nwithin = \"1min\"\n", f);
            fclose(f);
        }
    }
    CHECK(pal_env_set("KOLOQ_RUNTIME_DIR", dir), "env");
    kqvm_actor_runtime_dir_reset();
    kqvm_actor_registry_t reg2;
    kqvm_actor_registry_init(&reg2);
    cpu.actor_registry = &reg2;
    st = run_main(0, 0, &halt, &id);              /* the actor's messages run on the pool "sup-pool"; the root blocks */
    CHECK(st == KQVM_STATUS_HALTED && halt == 7, "spawn from the descriptor: status %d halt %d", (int)st, halt);
    a = kqvm_actor_lookup(&reg2, id);
    CHECK(a != NULL && a->supervision != NULL && a->supervision->max_restarts == 3, "supervision read from crasher.actor");
    CHECK(a != NULL && a->pool != NULL && strcmp(a->supervision->pool, "sup-pool") == 0, "[actor].pool routes the actor to its pool");
    {
        uint64_t named = 0;
        CHECK(kqvm_actor_registry_lookup_name(&reg2, "svc", 3, &named) && named == id, "[actor].name registered the instance");
    }
    st = run_main(1, id, &halt, NULL);            /* crash on the pool's worker: restarted there */
    CHECK(st == KQVM_STATUS_HALTED, "boom posted (pool): status %d", (int)st);
    st = run_main(2, id, &halt, NULL);            /* queued behind the crash: runs on the fresh instance */
    CHECK(st == KQVM_STATUS_HALTED && halt == 106, "after the pooled restart: status %d, count + starts = %d (expected 106)", (int)st, halt);
    pal_env_unset("KOLOQ_RUNTIME_DIR");
    kqvm_actor_registry_destroy(&reg2);
    kqvm_test_remove_tree(dir);

    if (root_globals.mutex != NULL) pal_mutex_destroy(root_globals.mutex);
    kqvm_rtti_destroy(&rtti);
    kqvm_mem_destroy(&mem);
    if (failures == 0) {
        printf("test_vm_actors_supervision: all passed\n");
        return 0;
    }
    printf("test_vm_actors_supervision: %d failure(s)\n", failures);
    return 1;
}
