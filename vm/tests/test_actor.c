#include <assert.h>
#include <stdio.h>
#include <string.h>

#if defined(__linux__)
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#include "kqvm/actor.h"
#include "kqvm/pal.h"
#include "kqvm/rtti.h"

static kqvm_globals_t make_globals(size_t data_size, size_t pool_size, size_t bss_size) {
    kqvm_globals_t g;
    memset(&g, 0, sizeof g);   /* every field a test does not set: NULL, 0 */
    g.total_size = data_size + pool_size + bss_size;
    g.buf = (uint8_t*)pal_alloc(g.total_size > 0 ? g.total_size : 1);
    memset(g.buf, 0, g.total_size > 0 ? g.total_size : 1);
    g.data_base = 0;
    g.data_size = data_size;
    g.pool_base = data_size;
    g.pool_size = pool_size;
    g.bss_base = data_size + pool_size;
    g.bss_size = bss_size;
    g.mutex = NULL;
    g.root_cpu = NULL;
    return g;
}

/* Spawned actors get monotonically increasing ids starting at
 * KQVM_ACTOR_ROOT_ID + 1 (root itself is not a registry entry: the
 * registry's first id is KQVM_ACTOR_ROOT_ID + 1), and each gets its own independent kqvm_mem_t/kqvm_cpu_t.
 */
static void test_spawn_assigns_monotonic_ids(void) {
    kqvm_actor_registry_t reg;
    kqvm_actor_registry_init(&reg);
    kqvm_rtti_table_t rtti;
    assert(kqvm_rtti_init(&rtti, 16));

    kqvm_actor_t* a = kqvm_actor_spawn(&reg, &rtti, KQVM_USER_TYPE_ID_START, NULL, 4096, 4096);
    kqvm_actor_t* b = kqvm_actor_spawn(&reg, &rtti, KQVM_USER_TYPE_ID_START, NULL, 4096, 4096);
    kqvm_actor_t* c = kqvm_actor_spawn(&reg, &rtti, KQVM_USER_TYPE_ID_START, NULL, 4096, 4096);

    assert(a != NULL && b != NULL && c != NULL);
    assert(a->id == KQVM_ACTOR_ROOT_ID + 1);
    assert(b->id == a->id + 1);
    assert(c->id == b->id + 1);
    assert(a->state == KQVM_ACTOR_RUNNABLE);

    kqvm_rtti_destroy(&rtti);
    kqvm_actor_registry_destroy(&reg);
}

/* An allocation in one actor's heap must not be visible in -- or
 * change the used-space accounting of -- a sibling's heap. Proves the
 * "own private kqvm_mem_t" isolation is real, not just structurally
 * declared.
 */
static void test_actors_have_independent_heaps(void) {
    kqvm_actor_registry_t reg;
    kqvm_actor_registry_init(&reg);
    kqvm_rtti_table_t rtti;
    assert(kqvm_rtti_init(&rtti, 16));

    kqvm_actor_t* a = kqvm_actor_spawn(&reg, &rtti, KQVM_USER_TYPE_ID_START, NULL, 65536, 4096);
    kqvm_actor_t* b = kqvm_actor_spawn(&reg, &rtti, KQVM_USER_TYPE_ID_START, NULL, 65536, 4096);
    assert(a != NULL && b != NULL);

    size_t b_used_before = b->mem.heap_used;
    size_t addr = kqvm_heap_alloc(&a->mem, 0x100, 64);
    assert(addr != 0);

    assert(a->mem.heap_used > 0);
    assert(b->mem.heap_used == b_used_before); /* untouched by a's allocation */
    assert(a->mem.buf != b->mem.buf); /* genuinely separate buffers, not aliased */

    kqvm_rtti_destroy(&rtti);
    kqvm_actor_registry_destroy(&reg);
}

static void test_lookup_finds_spawned_and_rejects_unknown(void) {
    kqvm_actor_registry_t reg;
    kqvm_actor_registry_init(&reg);
    kqvm_rtti_table_t rtti;
    assert(kqvm_rtti_init(&rtti, 16));

    kqvm_actor_t* a = kqvm_actor_spawn(&reg, &rtti, KQVM_USER_TYPE_ID_START, NULL, 4096, 4096);
    assert(kqvm_actor_lookup(&reg, a->id) == a);
    assert(kqvm_actor_lookup(&reg, a->id + 999) == NULL);
    assert(kqvm_actor_lookup(&reg, KQVM_ACTOR_ROOT_ID) == NULL); /* root is never a registry entry here */

    kqvm_rtti_destroy(&rtti);
    kqvm_actor_registry_destroy(&reg);
}

/* A destroyed actor's id is never reused, and a stale pointer to it
 * must no longer resolve via lookup.
 */
static void test_destroy_leaves_a_hole_id_never_reused(void) {
    kqvm_actor_registry_t reg;
    kqvm_actor_registry_init(&reg);
    kqvm_rtti_table_t rtti;
    assert(kqvm_rtti_init(&rtti, 16));

    kqvm_actor_t* a = kqvm_actor_spawn(&reg, &rtti, KQVM_USER_TYPE_ID_START, NULL, 4096, 4096);
    uint64_t a_id = a->id;
    kqvm_actor_destroy(&reg, a);
    assert(kqvm_actor_lookup(&reg, a_id) == NULL);

    kqvm_actor_t* b = kqvm_actor_spawn(&reg, &rtti, KQVM_USER_TYPE_ID_START, NULL, 4096, 4096);
    assert(b->id == a_id + 1); /* not a_id again */

    kqvm_rtti_destroy(&rtti);
    kqvm_actor_registry_destroy(&reg);
}

/* Mailbox is strict FIFO; NO_SENDER and every field round-trip exactly. */
static void test_mailbox_fifo_order_and_fields(void) {
    kqvm_actor_registry_t reg;
    kqvm_actor_registry_init(&reg);
    kqvm_rtti_table_t rtti;
    assert(kqvm_rtti_init(&rtti, 16));
    kqvm_actor_t* a = kqvm_actor_spawn(&reg, &rtti, KQVM_USER_TYPE_ID_START, NULL, 4096, 4096);

    kqvm_val_t args1[2] = {kqvm_val_i64(KQVM_TYPE_INT32, 111), kqvm_val_i64(KQVM_TYPE_INT32, 222)};
    assert(kqvm_actor_mailbox_post(a, 1, args1, 2, KQVM_ACTOR_NO_SENDER, KQVM_ACTOR_MSG_CALL, 0, 0, 1));
    kqvm_val_t args2[1] = {kqvm_val_i64(KQVM_TYPE_INT32, 333)};
    assert(kqvm_actor_mailbox_post(a, 2, args2, 1, 7, KQVM_ACTOR_MSG_WAIT, 42, 0, 0));

    assert(a->mailbox_count == 2);

    kqvm_actor_message_t* m1 = kqvm_actor_mailbox_pop(a);
    assert(m1 != NULL);
    assert(m1->method_id == 1);
    assert(m1->arg_count == 2);
    assert(m1->args[0].as.i64 == 111 && m1->args[1].as.i64 == 222);
    assert(m1->sender_id == KQVM_ACTOR_NO_SENDER);
    assert(m1->kind == KQVM_ACTOR_MSG_CALL);
    assert(m1->is_lifecycle == 1);
    kqvm_actor_message_destroy(m1);

    kqvm_actor_message_t* m2 = kqvm_actor_mailbox_pop(a);
    assert(m2 != NULL);
    assert(m2->method_id == 2);
    assert(m2->sender_id == 7);
    assert(m2->kind == KQVM_ACTOR_MSG_WAIT);
    assert(m2->correlation_id == 42);
    assert(m2->is_lifecycle == 0);
    kqvm_actor_message_destroy(m2);

    assert(a->mailbox_count == 0);
    assert(kqvm_actor_mailbox_pop(a) == NULL);

    kqvm_rtti_destroy(&rtti);
    kqvm_actor_registry_destroy(&reg);
}

/* A message posted with zero arguments must round-trip cleanly (no
 * spurious allocation attempted for a zero-length args array).
 */
static void test_mailbox_post_with_no_args(void) {
    kqvm_actor_registry_t reg;
    kqvm_actor_registry_init(&reg);
    kqvm_rtti_table_t rtti;
    assert(kqvm_rtti_init(&rtti, 16));
    kqvm_actor_t* a = kqvm_actor_spawn(&reg, &rtti, KQVM_USER_TYPE_ID_START, NULL, 4096, 4096);

    assert(kqvm_actor_mailbox_post(a, 99, NULL, 0, KQVM_ACTOR_NO_SENDER, KQVM_ACTOR_MSG_ASYNC, 0, 0, 0));
    kqvm_actor_message_t* m = kqvm_actor_mailbox_pop(a);
    assert(m != NULL);
    assert(m->arg_count == 0);
    assert(m->args == NULL);
    kqvm_actor_message_destroy(m);

    kqvm_rtti_destroy(&rtti);
    kqvm_actor_registry_destroy(&reg);
}

/* Destroying the registry while an actor still has queued messages
 * must not leak or crash (test itself would abort under ASan/valgrind
 * on a real leak -- run this suite under those tools too, not just
 * plain execution).
 */
static void test_registry_destroy_frees_pending_mailbox(void) {
    kqvm_actor_registry_t reg;
    kqvm_actor_registry_init(&reg);
    kqvm_rtti_table_t rtti;
    assert(kqvm_rtti_init(&rtti, 16));
    kqvm_actor_t* a = kqvm_actor_spawn(&reg, &rtti, KQVM_USER_TYPE_ID_START, NULL, 4096, 4096);
    kqvm_val_t args[1] = {kqvm_val_i64(KQVM_TYPE_INT32, 1)};
    assert(kqvm_actor_mailbox_post(a, 1, args, 1, KQVM_ACTOR_NO_SENDER, KQVM_ACTOR_MSG_CALL, 0, 0, 0));
    assert(kqvm_actor_mailbox_post(a, 2, NULL, 0, KQVM_ACTOR_NO_SENDER, KQVM_ACTOR_MSG_CALL, 0, 0, 0));

    kqvm_rtti_destroy(&rtti);
    kqvm_actor_registry_destroy(&reg); /* must not leak either queued message */
}

/* Registry growth past its initial capacity must not invalidate
 * previously-returned actor pointers (the array-of-pointers design's
 * whole point).
 */
static void test_registry_growth_keeps_pointers_stable(void) {
    kqvm_actor_registry_t reg;
    kqvm_actor_registry_init(&reg);
    kqvm_rtti_table_t rtti;
    assert(kqvm_rtti_init(&rtti, 16));

    kqvm_actor_t* first = kqvm_actor_spawn(&reg, &rtti, KQVM_USER_TYPE_ID_START, NULL, 4096, 4096);
    for (int i = 0; i < 50; i++) {
        assert(kqvm_actor_spawn(&reg, &rtti, KQVM_USER_TYPE_ID_START, NULL, 4096, 4096) != NULL);
    }
    /* `first` must still be a valid, correctly-identified actor. */
    assert(kqvm_actor_lookup(&reg, first->id) == first);
    assert(first->id == KQVM_ACTOR_ROOT_ID + 1);

    kqvm_rtti_destroy(&rtti);
    kqvm_actor_registry_destroy(&reg);
}

/* Each spawned actor's own CPU must carry its actor id -- ACTOR_SELF
 * (cpu.c) reads cpu->actor_id directly, with no registry lookup, so
 * kqvm_actor_spawn setting it correctly is exactly the mechanism that
 * opcode depends on.
 */
static void test_spawn_sets_actor_id_on_its_own_cpu(void) {
    kqvm_actor_registry_t reg;
    kqvm_actor_registry_init(&reg);
    kqvm_rtti_table_t rtti;
    assert(kqvm_rtti_init(&rtti, 16));

    kqvm_actor_t* a = kqvm_actor_spawn(&reg, &rtti, KQVM_USER_TYPE_ID_START, NULL, 4096, 4096);
    kqvm_actor_t* b = kqvm_actor_spawn(&reg, &rtti, KQVM_USER_TYPE_ID_START, NULL, 4096, 4096);
    assert(a != NULL && b != NULL);

    assert(a->cpu.actor_id == a->id);
    assert(b->cpu.actor_id == b->id);
    assert(a->cpu.actor_id != b->cpu.actor_id);
    /* A freshly-spawned actor's own CPU isn't mid-message either --
     * matches root's own default (cpu.h's KQVM_CPU_NO_SENDER doc
     * comment): nothing has posted anything to it yet.
     */
    assert(a->cpu.current_sender == KQVM_CPU_NO_SENDER);

    kqvm_rtti_destroy(&rtti);
    kqvm_actor_registry_destroy(&reg);
}

/* The real point of extending kqvm_actor_spawn with a globals parameter:
 * two actors spawned with the SAME kqvm_globals_t see each other's
 * writes to a shared global immediately, while their private heaps
 * stay fully isolated -- test_mem_shared.c's key property, checked
 * here through the actual spawn path rather than
 * through kqvm_mem_init_shared alone (the spawn path must hand each actor
 * the registry's kqvm_globals_t, not a private copy, for this to
 * hold).
 */
static void test_spawned_actors_share_globals_but_not_heaps(void) {
    kqvm_actor_registry_t reg;
    kqvm_actor_registry_init(&reg);
    kqvm_rtti_table_t rtti;
    assert(kqvm_rtti_init(&rtti, 16));

    kqvm_globals_t globals = make_globals(8, 0, 0); /* one int64-sized "global" slot */
    kqvm_actor_t* a = kqvm_actor_spawn(&reg, &rtti, KQVM_USER_TYPE_ID_START, &globals, 65536, 4096);
    kqvm_actor_t* b = kqvm_actor_spawn(&reg, &rtti, KQVM_USER_TYPE_ID_START, &globals, 65536, 4096);
    assert(a != NULL && b != NULL);
    assert(a->mem.globals == &globals && b->mem.globals == &globals);

    int64_t value = 99887766;
    memcpy(kqvm_mem_ptr(&a->mem, 0), &value, sizeof(value));
    int64_t read_back;
    memcpy(&read_back, kqvm_mem_ptr(&b->mem, 0), sizeof(read_back));
    assert(read_back == value); /* b sees a's write to the shared global */

    size_t b_used_before = b->mem.heap_used;
    assert(kqvm_heap_alloc(&a->mem, 0x100, 64) != 0);
    assert(b->mem.heap_used == b_used_before); /* heaps still fully isolated */
    assert(a->mem.buf != b->mem.buf);

    kqvm_rtti_destroy(&rtti);
    kqvm_actor_registry_destroy(&reg);
    pal_free(globals.buf);
}

/* The subscriptions to signals: one per subscriber, signal and emitter (twice changes nothing);
 * by a reference or by a name the emitter holds now; told once even when subscribed both ways;
 * unsubscribe ends one; a stopped actor's own subscriptions and those to its reference end,
 * those to a name stay; a restarted one keeps only those of others to it. */
static void test_signal_subscriptions(void) {
    kqvm_actor_registry_t reg;
    kqvm_actor_registry_init(&reg);
    const kqvm_type_id_t sig = KQVM_USER_TYPE_ID_START + 3;
    uint64_t out[8];
    assert(kqvm_actor_subscribe(&reg, 10, sig, 0, 20, NULL, 0));
    assert(kqvm_actor_subscribe(&reg, 10, sig, 0, 20, NULL, 0));          /* twice: one */
    assert(kqvm_actor_subscribe(&reg, 11, sig, 0, 0, "player", 6));
    assert(kqvm_actor_subscribe(&reg, 10, sig, 0, 0, "player", 6));
    assert(kqvm_actor_subscribe(&reg, 12, sig, 1, 21, NULL, 0));          /* another signal, another emitter */
    assert(reg.subscription_count == 4);
    /* emitter 20 holds no name yet: only the subscription to its reference */
    assert(kqvm_actor_signal_subscribers(&reg, 20, sig, 0, out, NULL, 8) == 1 && out[0] == 10);
    assert(kqvm_actor_registry_register_name(&reg, "player", 6, 20));
    size_t n = kqvm_actor_signal_subscribers(&reg, 20, sig, 0, out, NULL, 8);
    assert(n == 2);                                                      /* 10 once, and 11 */
    assert((out[0] == 10 && out[1] == 11) || (out[0] == 11 && out[1] == 10));
    assert(kqvm_actor_signal_subscribers(&reg, 21, sig, 0, out, NULL, 8) == 0);
    assert(kqvm_actor_unsubscribe(&reg, 11, sig, 0, 0, "player", 6) == 1);
    assert(kqvm_actor_unsubscribe(&reg, 11, sig, 0, 0, "player", 6) == 0);
    /* emitter 20 stops: the subscription to its reference ends, the one to its name stays */
    kqvm_actor_signals_forget(&reg, 20, 1);
    assert(reg.subscription_count == 2);
    /* subscriber 10 restarted: its own end */
    kqvm_actor_signals_forget(&reg, 10, 0);
    assert(reg.subscription_count == 1 && reg.subscriptions[0].subscriber == 12);
    kqvm_actor_registry_destroy(&reg);
    printf("  signal subscriptions: OK\n");
}

/* Under "drop-oldest", a mailbox whose waiting messages all came from a link has nothing to give:
 * the new message is refused and counted dropped, never past the bound; one local message waiting
 * gives its place as before. */
static void test_drop_oldest_never_past_the_bound(void) {
    kqvm_actor_registry_t reg;
    kqvm_actor_registry_init(&reg);
    kqvm_rtti_table_t rtti;
    assert(kqvm_rtti_init(&rtti, 16));
    kqvm_actor_t* a = kqvm_actor_spawn(&reg, &rtti, KQVM_USER_TYPE_ID_START, NULL, 4096, 4096);
    assert(a != NULL);
    kqvm_supervision_config_t cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.mailbox_limit = 2;
    cfg.when_full = KQVM_MAILBOX_DROP_OLDEST;
    a->supervision = &cfg;
    kqvm_actor_message_t* dropped = NULL;
    for (int i = 0; i < 2; i++) {
        assert(kqvm_actor_mailbox_offer(a, 10, NULL, 0, KQVM_ACTOR_NO_SENDER, KQVM_ACTOR_MSG_CALL, 0, 0, &dropped,
                                        NULL, NULL, NULL, 0, 0, NULL) == KQVM_MAILBOX_OFFER_ADMITTED);
    }
    for (kqvm_actor_message_t* m = a->mailbox_head; m != NULL; m = m->next) m->remote_link = 1;
    assert(kqvm_actor_mailbox_offer(a, 11, NULL, 0, KQVM_ACTOR_NO_SENDER, KQVM_ACTOR_MSG_CALL, 0, 0, &dropped,
                                    NULL, NULL, NULL, 0, 0, NULL) == KQVM_MAILBOX_OFFER_REFUSED);
    assert(dropped == NULL);
    assert(a->mailbox_counted == 2 && a->mailbox_dropped == 1);
    a->mailbox_head->next->remote_link = 0;   /* the second one local: it gives its place */
    assert(kqvm_actor_mailbox_offer(a, 12, NULL, 0, KQVM_ACTOR_NO_SENDER, KQVM_ACTOR_MSG_CALL, 0, 0, &dropped,
                                    NULL, NULL, NULL, 0, 0, NULL) == KQVM_MAILBOX_OFFER_ADMITTED);
    assert(dropped != NULL && dropped->method_id == 10);
    kqvm_actor_message_destroy(dropped);
    assert(a->mailbox_counted == 2 && a->mailbox_dropped == 2);
    assert(a->mailbox_head->remote_link == 1 && a->mailbox_tail->method_id == 12);
    a->supervision = NULL;
    kqvm_rtti_destroy(&rtti);
    kqvm_actor_registry_destroy(&reg);
}

/* The delay advised to a caller refused for a full mailbox: the mean handling time times the
 * messages waiting, from 100 ms to 30 s; 1 s before any handling ended. */
static void test_advised_delay(void) {
    static kqvm_actor_t a;
    memset(&a, 0, sizeof a);
    assert(kqvm_actor_advised_delay_ms(&a, 5) == KQVM_ADVISED_DELAY_UNMEASURED_MS);
    assert(KQVM_ADVISED_DELAY_UNMEASURED_MS == 1000u);
    kqvm_actor_busy_add(&a, 4000000000ull, 1);   /* one handling of 4 s */
    kqvm_actor_busy_add(&a, 2000000000ull, 1);   /* and one of 2 s: a mean of 3 s */
    assert(kqvm_actor_advised_delay_ms(&a, 2) == 6000u);
    assert(kqvm_actor_advised_delay_ms(&a, 20) == 30000u);   /* bounded above */
    assert(kqvm_actor_advised_delay_ms(&a, 0) == 100u);      /* bounded below */
    kqvm_actor_busy_add(&a, 1000000000ull, 0);   /* a slice whose handling goes on: time, no end */
    assert(kqvm_actor_advised_delay_ms(&a, 1) == 3500u);
}

/* T566: actors whose heaps, reserved whole (--heap-size 2G), do not fit the address space. A
 * 39-bit machine (Raspberry Pi OS) faulted its ~256th spawn; here, in a child whose address
 * space a ulimit -v (RLIMIT_AS) narrows to a few GiB, every spawn either succeeds with a smaller
 * heap, never under KQVM_ACTOR_MIN_HEAP, or is refused with no_room set -- never a crash --, and
 * the room comes back with the actors. Then the budget of a small address space, simulated: the
 * first actors get the heap they asked for, the later ones smaller ones, all of them fit.
 * Linux only (RLIMIT_AS is not enforced the same elsewhere), and not under a sanitizer, whose
 * shadow memory a ulimit -v refuses. */
#if defined(__SANITIZE_ADDRESS__)
#define KQVM_TEST_NO_RLIMIT_AS 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define KQVM_TEST_NO_RLIMIT_AS 1
#endif
#endif

#if defined(__linux__) && !defined(KQVM_TEST_NO_RLIMIT_AS)
#define SPAWN_HEAP ((size_t)2 << 30)
#define SPAWN_STACK ((size_t)1 << 20)
#define SPAWN_MAX 4096

static size_t address_space_in_use(void) {
    unsigned long pages = 0;
    FILE* f = fopen("/proc/self/statm", "r");
    if (f != NULL) {
        if (fscanf(f, "%lu", &pages) != 1) pages = 0;
        fclose(f);
    }
    return (size_t)pages * (size_t)sysconf(_SC_PAGESIZE);
}

static int spawn_under_a_ulimit_v(void) {
    struct rlimit lim;
    lim.rlim_cur = lim.rlim_max = (rlim_t)(address_space_in_use() + ((size_t)6 << 30));
    if (setrlimit(RLIMIT_AS, &lim) != 0) return 2;
    kqvm_actor_registry_t reg;
    kqvm_actor_registry_init(&reg);
    kqvm_rtti_table_t rtti;
    if (!kqvm_rtti_init(&rtti, 16)) return 3;
    static kqvm_actor_t* actors[SPAWN_MAX];
    int n = 0, no_room = 0, smaller = 0;
    while (n < SPAWN_MAX) {
        kqvm_actor_t* a = kqvm_actor_spawn_sized(&reg, &rtti, KQVM_USER_TYPE_ID_START, NULL, SPAWN_HEAP, SPAWN_STACK, &no_room);
        if (a == NULL) break;
        if (a->mem.heap_size < KQVM_ACTOR_MIN_HEAP || a->mem.heap_size > SPAWN_HEAP) return 4;
        if (a->mem.heap_size < SPAWN_HEAP) smaller++;
        actors[n++] = a;
    }
    /* 6 GiB: two actors or so of 2 GiB, then smaller ones, then a refusal that says why */
    if (n == SPAWN_MAX || !no_room || n < 3 || smaller == 0) {
        printf("FAIL: under a ulimit -v: %d actors, %d smaller, no_room %d\n", n, smaller, no_room);
        return 5;
    }
    if (actors[0]->mem.heap_size != SPAWN_HEAP) return 6;   /* the first one got what it asked */
    for (int i = 0; i < n; i++) kqvm_actor_destroy(&reg, actors[i]);
    kqvm_actor_t* again = kqvm_actor_spawn_sized(&reg, &rtti, KQVM_USER_TYPE_ID_START, NULL, SPAWN_HEAP, SPAWN_STACK, &no_room);
    if (again == NULL || again->mem.heap_size != SPAWN_HEAP || no_room) return 7;   /* the room came back */
    kqvm_rtti_destroy(&rtti);
    kqvm_actor_registry_destroy(&reg);
    return 0;
}

static int spawn_under_a_budget(void) {
    kqvm_actor_set_address_budget((size_t)64 << 30);   /* as a 37-bit address space would give */
    kqvm_actor_registry_t reg;
    kqvm_actor_registry_init(&reg);
    kqvm_rtti_table_t rtti;
    if (!kqvm_rtti_init(&rtti, 16)) return 3;
    size_t reserved = 0;
    int full = 0;
    for (int i = 0; i < 300; i++) {   /* 300 x 2 GiB asked: 600 GiB, as kqtc's 258 actors */
        int no_room = 0;
        kqvm_actor_t* a = kqvm_actor_spawn_sized(&reg, &rtti, KQVM_USER_TYPE_ID_START, NULL, SPAWN_HEAP, SPAWN_STACK, &no_room);
        if (a == NULL) return 4;
        if (a->mem.heap_size < KQVM_ACTOR_BUDGET_MIN_HEAP) return 5;
        if (a->mem.heap_size == SPAWN_HEAP) full++;
        reserved += a->mem.heap_size + SPAWN_STACK;
    }
    /* the first ones whole (while a sixteenth of what is left holds 2 GiB: 16 of them), and
     * everything within the budget and 300 minimal heaps */
    if (full != 16 || reserved > ((size_t)64 << 30) + 300 * (KQVM_ACTOR_BUDGET_MIN_HEAP + SPAWN_STACK)) {
        printf("FAIL: under a budget: %d whole heaps, %zu bytes reserved\n", full, reserved);
        return 6;
    }
    kqvm_rtti_destroy(&rtti);
    kqvm_actor_registry_destroy(&reg);
    kqvm_actor_set_address_budget(0);
    return 0;
}

static void run_in_a_child(int (*body)(void), const char* what) {
    fflush(stdout);
    pid_t pid = fork();
    assert(pid >= 0);
    if (pid == 0) {
        _exit(body());
    }
    int status = 0;
    assert(waitpid(pid, &status, 0) == pid);
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        printf("FAIL: %s: %s %d\n", what, WIFEXITED(status) ? "exit" : "signal",
               WIFEXITED(status) ? WEXITSTATUS(status) : WTERMSIG(status));
    }
    assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    printf("  %s: OK\n", what);
}

static void test_spawn_beyond_the_address_space(void) {
    run_in_a_child(spawn_under_a_ulimit_v, "spawn under a ulimit -v");
    run_in_a_child(spawn_under_a_budget, "spawn under an address budget");
}
#else
static void test_spawn_beyond_the_address_space(void) {
    printf("  spawn beyond the address space: SKIP (Linux without a sanitizer only)\n");
}
#endif

int main(void) {
    test_spawn_assigns_monotonic_ids();
    test_actors_have_independent_heaps();
    test_lookup_finds_spawned_and_rejects_unknown();
    test_destroy_leaves_a_hole_id_never_reused();
    test_mailbox_fifo_order_and_fields();
    test_mailbox_post_with_no_args();
    test_registry_destroy_frees_pending_mailbox();
    test_registry_growth_keeps_pointers_stable();
    test_spawn_sets_actor_id_on_its_own_cpu();
    test_spawned_actors_share_globals_but_not_heaps();
    test_signal_subscriptions();
    test_drop_oldest_never_past_the_bound();
    test_advised_delay();
    test_spawn_beyond_the_address_space();
    return 0;
}
