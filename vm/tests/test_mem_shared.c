#include <assert.h>
#include <string.h>

#include "kqvm/memory.h"
#include "kqvm/pal.h"

/* kqvm_mem_init_shared(mem, NULL, ...) must behave EXACTLY like
 * kqvm_mem_init -- heap_base 0, no redirection -- so every existing
 * call site/test stays correct by construction, not by coincidence.
 */
static void test_shared_init_with_null_globals_matches_plain_init(void) {
    kqvm_mem_t plain, shared;
    assert(kqvm_mem_init(&plain, 4096, 256));
    assert(kqvm_mem_init_shared(&shared, NULL, 4096, 256));

    assert(shared.globals == NULL);
    assert(shared.heap_base == plain.heap_base);
    assert(shared.heap_size == plain.heap_size);
    assert(shared.stack_base == plain.stack_base);
    assert(shared.stack_top == plain.stack_top);

    /* kqvm_mem_ptr must be a pure `buf + addr` pass-through here. */
    assert(kqvm_mem_ptr(&shared, 10) == shared.buf + 10);

    kqvm_mem_destroy(&plain);
    kqvm_mem_destroy(&shared);
}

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

/* With a real shared globals buffer, heap_base must be offset by
 * exactly its total size -- so every address below that is
 * unambiguously a global, in this or any other actor sharing the same
 * kqvm_globals_t.
 */
static void test_shared_init_offsets_heap_base_by_globals_size(void) {
    kqvm_globals_t globals = make_globals(16, 8, 24); /* total_size = 48 */
    kqvm_mem_t mem;
    assert(kqvm_mem_init_shared(&mem, &globals, 4096, 256));

    assert(mem.globals == &globals);
    assert(mem.heap_base == 48);
    assert(mem.heap_size == 4096);
    assert(mem.stack_base == 48 + 4096);
    assert(mem.stack_top == 48 + 4096 + 256);
    /* This actor's own data/pool/bss fields stay empty -- it carries no
     * globals bytes of its own. */
    assert(mem.data_size == 0 && mem.pool_size == 0 && mem.bss_size == 0);

    kqvm_mem_destroy(&mem);
    pal_free(globals.buf);
}

/* kqvm_mem_ptr redirects any address below globals->total_size to the
 * shared buffer, and anything at or above it to this mem's own buf --
 * the core disambiguation the whole mechanism exists for.
 */
static void test_mem_ptr_redirects_below_globals_size_only(void) {
    kqvm_globals_t globals = make_globals(16, 8, 24); /* total_size = 48 */
    kqvm_mem_t mem;
    assert(kqvm_mem_init_shared(&mem, &globals, 4096, 256));

    assert(kqvm_mem_ptr(&mem, 0) == globals.buf + 0);
    assert(kqvm_mem_ptr(&mem, 47) == globals.buf + 47); /* last global byte */
    assert(kqvm_mem_ptr(&mem, 48) == mem.buf + 48);       /* first byte of THIS actor's own heap */
    assert(kqvm_mem_ptr(&mem, 1000) == mem.buf + 1000);

    kqvm_mem_destroy(&mem);
    pal_free(globals.buf);
}

/* The real point of all this: two actors (two independent kqvm_mem_t,
 * independent heaps) sharing ONE kqvm_globals_t see each other's writes
 * to a "global" immediately, while their OWN heaps stay completely
 * isolated -- allocating in one is invisible to the other, exactly as
 * already proven in test_actor.c, now re-confirmed with shared globals
 * in the picture too (this is the property that would break first if
 * the redirect logic were subtly wrong).
 */
static void test_two_actors_share_globals_but_not_heaps(void) {
    kqvm_globals_t globals = make_globals(8, 0, 0); /* one int64-sized "global" slot */
    kqvm_mem_t actor_a, actor_b;
    assert(kqvm_mem_init_shared(&actor_a, &globals, 65536, 256));
    assert(kqvm_mem_init_shared(&actor_b, &globals, 65536, 256));

    int64_t value = 424242;
    memcpy(kqvm_mem_ptr(&actor_a, 0), &value, sizeof(value));

    int64_t read_back;
    memcpy(&read_back, kqvm_mem_ptr(&actor_b, 0), sizeof(read_back));
    assert(read_back == value); /* actor B sees actor A's write to the shared global */

    /* Heaps stay independent: an allocation in A doesn't touch B's
     * used-space accounting, and the two buffers are genuinely
     * separate allocations.
     */
    size_t b_used_before = actor_b.heap_used;
    assert(kqvm_heap_alloc(&actor_a, 0x100, 64) != 0);
    assert(actor_b.heap_used == b_used_before);
    assert(actor_a.buf != actor_b.buf);

    kqvm_mem_destroy(&actor_a);
    kqvm_mem_destroy(&actor_b);
    pal_free(globals.buf);
}

int main(void) {
    test_shared_init_with_null_globals_matches_plain_init();
    test_shared_init_offsets_heap_base_by_globals_size();
    test_mem_ptr_redirects_below_globals_size_only();
    test_two_actors_share_globals_but_not_heaps();
    return 0;
}
