/* test_vm_proxies.c -- references to actors of other processes (Actor Mesh 3.4) on the
 * frame-register VM: a proxy's id carries KQVM_ACTOR_REMOTE_BIT and is looked up only when no local
 * actor has the id. With no link to its node yet, nothing leaves: a call that waits for its reply
 * (await, async) raises ActorUnreachableException naming the actor, a call without a reply is
 * dropped and counted, and a proxy forgotten raises StaleReferenceException. A call to a local
 * actor is untouched. One proxy per identity and epoch.
 * Exit 0 = PASS.
 *
 * Gen: ping() -> 20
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

#define GEN     ((kqvm_type_id_t)(KQVM_USER_TYPE_ID_START + 0))
#define UNREACH ((kqvm_type_id_t)(KQVM_USER_TYPE_ID_START + 1))
#define STALE   ((kqvm_type_id_t)(KQVM_USER_TYPE_ID_START + 2))
enum { S_GEN, S_UNREACH, S_STALE, S_MESSAGE, S_TARGET, S_DETAIL, S_PING, S_G_PING, S_COUNT };
static const char* const strings[S_COUNT] = {
    "Gen", "root_ActorUnreachableException", "root_StaleReferenceException", "message", "target", "detail",
    "ping", "Gen@ping" };
static const kqvm_field_t fields[] = {
    { UNREACH, S_MESSAGE, 8, KQVM_TYPE_STRING }, { UNREACH, S_TARGET, 16, KQVM_TYPE_STRING },
    { UNREACH, S_DETAIL, 24, KQVM_TYPE_STRING },
    { STALE, S_MESSAGE, 8, KQVM_TYPE_STRING }, { STALE, S_TARGET, 16, KQVM_TYPE_STRING },
    { STALE, S_DETAIL, 24, KQVM_TYPE_STRING } };

/* functions: 0 main_await, 1 main_call, 2 main_async, 3 main_local, 4 Gen@ping */
static kqvm_slot_t k[3];   /* K[0] GEN, K[1] fn ping, K[2] the proxy */
static const uint32_t f_main_await[] = {      /* p = the proxy; halt p.ping() */
    KQVM_ABX(KQVM_OP_LOADK, 1, 2),            /* 0 */
    KQVM_ABC(KQVM_OP_ACALLW, 1, 1, 0),        /* 1 */
    KQVM_ABC(KQVM_OP_HALT, 1, 0, 0),          /* 2 */
};
static const uint32_t f_main_call[] = {       /* p = the proxy; p.ping() without a reply, twice; halt 7 */
    KQVM_ABX(KQVM_OP_LOADK, 1, 2),            /* 0 */
    KQVM_ABC(KQVM_OP_ACALL, 1, 1, 0),         /* 1 */
    KQVM_ABC(KQVM_OP_ACALL, 1, 1, 0),         /* 2 */
    KQVM_ASBX(KQVM_OP_LOADI, 2, 7),           /* 3 */
    KQVM_ABC(KQVM_OP_HALT, 2, 0, 0),          /* 4 */
};
static const uint32_t f_main_async[] = {      /* p = the proxy; f = async p.ping(); halt 7 */
    KQVM_ABX(KQVM_OP_LOADK, 1, 2),            /* 0 */
    KQVM_ABC(KQVM_OP_ACALLA, 1, 1, 0),        /* 1 */
    KQVM_ASBX(KQVM_OP_LOADI, 2, 7),           /* 2 */
    KQVM_ABC(KQVM_OP_HALT, 2, 0, 0),          /* 3 */
};
static const uint32_t f_main_local[] = {      /* g = spawn Gen; halt g.ping() -> 20 */
    KQVM_ABC(KQVM_OP_ASPAWN, 1, 0, 0),        /* 0 */
    KQVM_ABC(KQVM_OP_ACALLW, 1, 1, 0),        /* 1 */
    KQVM_ABC(KQVM_OP_HALT, 1, 0, 0),          /* 2 */
};
static const uint32_t f_g_ping[] = { KQVM_ASBX(KQVM_OP_LOADI, 1, 20), KQVM_ABC(KQVM_OP_RET, 1, 0, 0) };
static const kqvm_fn_t fns[] = {
    { f_main_await, 0, 3, 0, KQVM_TYPE_INT64, 0, 3, 0, 0, k, 3, NULL, 0, NULL, 0, NULL, 0 },
    { f_main_call, 3, 5, 0, KQVM_TYPE_INT64, 0, 3, 0, 0, k, 3, NULL, 0, NULL, 0, NULL, 0 },
    { f_main_async, 8, 4, 0, KQVM_TYPE_INT64, 0, 3, 0, 0, k, 3, NULL, 0, NULL, 0, NULL, 0 },
    { f_main_local, 12, 3, 0, KQVM_TYPE_INT64, 0, 3, 0, 0, k, 3, NULL, 0, NULL, 0, NULL, 0 },
    { f_g_ping, 15, 2, S_G_PING, KQVM_TYPE_INT64, 1, 2, 0, 0, NULL, 0, NULL, 0, NULL, 0, NULL, 0 },
};

static kqvm_cpu_t cpu;
static kqvm_prog_t prog;

static kqvm_status_t run_main(uint32_t entry, int* halt_code) {
    kqvm_vm_t vm;
    prog.entry = entry;
    if (!kqvm_vm_init(&vm, &cpu, &prog)) { printf("FAIL: vm init\n"); failures++; return KQVM_STATUS_FAULTED; }
    cpu.halt_code = -1;
    cpu.status = KQVM_STATUS_RUNNING;
    cpu.last_uncaught_exc_addr = 0;
    kqvm_status_t st = kqvm_vm_run(&vm, 0);
    if (halt_code != NULL) *halt_code = cpu.halt_code;
    kqvm_vm_free(&vm);
    return st;
}

/* The uncaught exception's string field at `off`, into `out`. */
static void exception_text(uint64_t off, char* out, size_t cap) {
    out[0] = '\0';
    uint64_t exc = cpu.last_uncaught_exc_addr, str = 0;
    if (exc == 0) return;
    memcpy(&str, kqvm_mem_ptr(cpu.mem, exc + off), sizeof str);
    if (str == 0) return;
    uint32_t len = 0;
    const uint8_t* bytes = kqvm_string_bytes(cpu.mem, str, &len);
    snprintf(out, cap, "%.*s", (int)len, bytes != NULL ? (const char*)bytes : "");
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
    kqvm_type_id_t exc_fields[3] = { KQVM_TYPE_STRING, KQVM_TYPE_STRING, KQVM_TYPE_STRING };
    kqvm_method_desc_t gm[1];
    memset(gm, 0, sizeof gm);
    gm[0].name_idx = S_PING;
    gm[0].modifiers = KQVM_MODIFIER_VIRTUAL;
    CHECK(kqvm_rtti_set_class(&rtti, GEN, S_GEN, NULL, 0, NULL, 0, gm, 1), "Gen");
    CHECK(kqvm_rtti_set_class(&rtti, UNREACH, S_UNREACH, NULL, 0, exc_fields, 3, NULL, 0), "unreachable");
    CHECK(kqvm_rtti_set_class(&rtti, STALE, S_STALE, NULL, 0, exc_fields, 3, NULL, 0), "stale");
    for (uint32_t f = 0; f < 3; f++) {
        kqvm_rtti_set_field_meta(&rtti, UNREACH, f, S_MESSAGE + f, 0);
        kqvm_rtti_set_field_meta(&rtti, STALE, f, S_MESSAGE + f, 0);
    }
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

    const char* url = "cnx://prod.acme.example/shop/cart/ada";
    uint64_t proxy = kqvm_actor_proxy_open(&reg, url, 3, "shop_Cart");
    CHECK((proxy & KQVM_ACTOR_REMOTE_BIT) != 0, "a proxy's id has the proxy bit: %llx", (unsigned long long)proxy);
    CHECK(kqvm_actor_proxy_open(&reg, url, 3, "shop_Cart") == proxy, "one proxy per identity and epoch");
    uint64_t later = kqvm_actor_proxy_open(&reg, url, 4, "shop_Cart");
    CHECK(later != proxy && later != 0, "another epoch, another proxy");
    char seen[128];
    uint64_t epoch = 0;
    CHECK(kqvm_actor_proxy_describe(&reg, proxy, seen, sizeof seen, &epoch) && strcmp(seen, url) == 0 && epoch == 3,
          "describe: `%s` epoch %llu", seen, (unsigned long long)epoch);
    CHECK(!kqvm_actor_proxy_describe(&reg, 5, NULL, 0, NULL), "a local id is no proxy");

    k[0].tag = KQVM_TYPE_UINT32; k[0].v.u = GEN;
    k[1].tag = KQVM_TYPE_UINT32; k[1].v.u = 4;    /* ping */
    k[2].tag = KQVM_TYPE_ACTOR_REF; k[2].v.u = proxy;
    memset(&prog, 0, sizeof prog);
    prog.rtti = &rtti; prog.fields = fields; prog.field_count = 6;
    prog.fns = fns; prog.fn_count = 5;

    int halt;
    kqvm_status_t st;
    char text[256];

    /* 1. await through a proxy with no link: ActorUnreachableException, naming the actor */
    st = run_main(0, &halt);
    CHECK(st == KQVM_STATUS_FAULTED && halt == -1, "await: status %d halt %d", (int)st, halt);
    kqvm_cpu_exception_headline(&cpu, cpu.last_uncaught_exc_addr, text, sizeof text);
    CHECK(strstr(text, "ActorUnreachableException") != NULL && strstr(text, "cannot be reached") != NULL,
          "await: `%s`", text);
    exception_text(16, text, sizeof text);
    CHECK(strcmp(text, url) == 0, "await: its target `%s`", text);

    /* 2. a call without a reply: dropped and counted, the program goes on */
    st = run_main(1, &halt);
    CHECK(st == KQVM_STATUS_HALTED && halt == 7, "call: status %d halt %d", (int)st, halt);
    uint64_t dropped = 0;
    for (kqvm_actor_proxy_t* p = reg.proxies; p != NULL; p = p->next) {
        if (p->id == proxy) dropped = p->dropped;
    }
    CHECK(dropped == 2, "call: %llu dropped", (unsigned long long)dropped);

    /* 3. async: refused at the call, as an await */
    st = run_main(2, &halt);
    CHECK(st == KQVM_STATUS_FAULTED && halt == -1, "async: status %d halt %d", (int)st, halt);
    kqvm_cpu_exception_headline(&cpu, cpu.last_uncaught_exc_addr, text, sizeof text);
    CHECK(strstr(text, "ActorUnreachableException") != NULL, "async: `%s`", text);

    /* 4. a local actor: untouched */
    st = run_main(3, &halt);
    CHECK(st == KQVM_STATUS_HALTED && halt == 20, "local: status %d halt %d", (int)st, halt);

    /* 5. the proxy forgotten: StaleReferenceException */
    kqvm_actor_proxy_close(&reg, proxy);
    st = run_main(0, &halt);
    CHECK(st == KQVM_STATUS_FAULTED, "stale: status %d", (int)st);
    kqvm_cpu_exception_headline(&cpu, cpu.last_uncaught_exc_addr, text, sizeof text);
    CHECK(strstr(text, "StaleReferenceException") != NULL, "stale: `%s`", text);

    kqvm_actor_registry_destroy(&reg);
    if (root_globals.mutex != NULL) pal_mutex_destroy(root_globals.mutex);
    kqvm_rtti_destroy(&rtti);
    kqvm_mem_destroy(&mem);
    if (failures == 0) {
        printf("test_vm_proxies: all passed\n");
        return 0;
    }
    printf("test_vm_proxies: %d failure(s)\n", failures);
    return 1;
}
