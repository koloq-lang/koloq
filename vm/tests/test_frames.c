/* test_frames.c -- the frames of a link between two nodes (kqvm/frame.h): each one written then
 * read back the same; a frame's head checked before its content (too long, incomplete, a kind
 * unknown and skipped); a MESSAGE cut short at every length refused, never read past its end; a
 * field added after a MESSAGE's arguments skipped; values out of their range refused; a large
 * frame cut in CHUNKs and put back together.
 * Exit 0 = PASS.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "kqvm/frame.h"
#include "kqvm/cpu.h"
#include "kqvm/memory.h"
#include "kqvm/native.h"
#include "kqvm/pal.h"
#include "kqvm/rtti.h"

static int failures = 0;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; printf("  FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static kqvm_frame_str_t S(const char* s) {
    kqvm_frame_str_t v = {s, (uint32_t)strlen(s)};
    return v;
}

static int same(kqvm_frame_str_t a, const char* b) {
    return a.len == strlen(b) && memcmp(a.bytes, b, a.len) == 0;
}

/* The head of the single frame at the start of `b`, checked; its body and kind. */
static const uint8_t* body_of(const kqvm_frame_buf_t* b, size_t at, uint8_t* kind, size_t* body_len) {
    uint32_t n = 0;
    kqvm_frame_status_t st = kqvm_frame_head(b->data + at, b->len - at, 1u << 30, kind, &n);
    CHECK(st == KQVM_FRAME_OK, "head: status %d", (int)st);
    *body_len = n - 5;
    return b->data + at + 5;
}

static void fill_message(kqvm_frame_message_t* m, const uint8_t* args, size_t args_len) {
    memset(m, 0, sizeof *m);
    m->frame = 7;
    m->target = S("cnx://prod.acme.example/shop/cart/ada");
    m->target_epoch = 3;
    m->sender = S("cnx://prod.acme.example/shop/till/1");
    m->sender_epoch = 9;
    m->sequence = 42;
    m->type = S("shop_Cart");
    m->method = S("add");
    for (int i = 0; i < 16; i++) m->signature[i] = (uint8_t)(0xA0 + i);
    m->call_kind = 2;
    m->correlation = 1001;
    m->delay_ms = 2500;
    m->chain_count = 2;
    m->chain[0] = S("cnx://prod.acme.example/shop/till/1");
    m->chain[1] = S("cnx://prod.acme.example/shop/desk/2");
    m->name_count = 2;
    m->names[0] = S("cnx://prod.acme.example/shop/till/1");
    m->names[1] = S("shop.Desk");
    m->origin = S("cnx://prod.acme.example/shop/cart/ada");
    m->origin_ms = 2000;
    m->caller.kind = 1;
    m->caller.package = S("shop");
    m->caller.application = S("acme/store");
    m->caller.signer = S("acme");
    m->caller.node = S("node-a");
    m->caller.actor = S("cnx://prod.acme.example/shop/till/1");
    m->call_id = S("c-123");
    m->cancelled = 0;
    m->value_count = 1;
    m->keys[0] = S("tenant");
    m->values[0] = S("acme");
    m->traceparent = S("00-0af7651916cd43dd8448eb211c80319c-b7ad6b7169203331-01");
    m->age_ms = 15;
    m->arg_count = 2;
    m->args = args;
    m->args_len = args_len;
}


/* ---- The values of a frame, written as an image writes them ------------------------------- */

#define NODE ((kqvm_type_id_t)(KQVM_USER_TYPE_ID_START + 0))
#define INTS ((kqvm_type_id_t)(KQVM_USER_TYPE_ID_START + 1))   /* array<int64> */
enum { V_NODE, V_VALUE, V_NAME, V_NEXT, V_COUNT };
static const char* const v_strings[V_COUNT] = {"Node", "value", "name", "next"};

static void store_u64(kqvm_cpu_t* cpu, uint64_t obj, kqvm_type_id_t cls, const char* field, uint64_t v) {
    int64_t off = -1;
    if (!kqvm_rtti_field_offset_by_name(cpu->rtti, cls, field, &off)) {
        CHECK(0, "no field %s", field);
        return;
    }
    memcpy(kqvm_mem_ptr(cpu->mem, obj + (uint64_t)off), &v, sizeof v);
}

static uint64_t load_u64(kqvm_cpu_t* cpu, uint64_t obj, kqvm_type_id_t cls, const char* field) {
    int64_t off = -1;
    uint64_t v = 0;
    if (kqvm_rtti_field_offset_by_name(cpu->rtti, cls, field, &off)) {
        memcpy(&v, kqvm_mem_ptr(cpu->mem, obj + (uint64_t)off), sizeof v);
    }
    return v;
}

static int text_is(kqvm_cpu_t* cpu, uint64_t str, const char* want) {
    uint32_t len = 0;
    const uint8_t* b = str != 0 ? kqvm_string_bytes(cpu->mem, str, &len) : NULL;
    return b != NULL && len == strlen(want) && memcmp(b, want, len) == 0;
}

static void test_values(void) {
    kqvm_rtti_table_t rtti;
    kqvm_mem_t mem_a, mem_b;
    if (!kqvm_rtti_init(&rtti, 8) || !kqvm_mem_init(&mem_a, 4u << 20, 1u << 20) || !kqvm_mem_init(&mem_b, 4u << 20, 1u << 20)) {
        CHECK(0, "init");
        return;
    }
    kqvm_rtti_reserve_strings(&rtti, V_COUNT);
    for (unsigned i = 0; i < V_COUNT; i++) kqvm_rtti_set_string(&rtti, i, (const uint8_t*)v_strings[i], (uint32_t)strlen(v_strings[i]));
    kqvm_type_id_t node_fields[3] = {KQVM_TYPE_INT64, KQVM_TYPE_STRING, NODE};
    CHECK(kqvm_rtti_set_class(&rtti, NODE, V_NODE, NULL, 0, node_fields, 3, NULL, 0), "Node");
    kqvm_rtti_set_field_meta(&rtti, NODE, 0, V_VALUE, 0);
    kqvm_rtti_set_field_meta(&rtti, NODE, 1, V_NAME, 0);
    kqvm_rtti_set_field_meta(&rtti, NODE, 2, V_NEXT, 0);
    kqvm_rtti_set_array(&rtti, INTS, KQVM_TYPE_INT64, 0);
    kqvm_rtti_freeze(&rtti);

    kqvm_cpu_t a, b;
    kqvm_cpu_init(&a, &mem_a, &rtti);
    kqvm_cpu_init(&b, &mem_b, &rtti);

    /* in A: 7, a short string, a long one, [1, 2, 3], and two nodes that name each other */
    a.gc_suspended++;
    kqvm_val_t vals[5];
    vals[0] = kqvm_val_i64(KQVM_TYPE_INT64, 7);
    vals[1] = kqvm_val_address(KQVM_TYPE_STRING, kqvm_cpu_alloc_string_result(&a, "hello", 5));
    char long_text[101];
    memset(long_text, 'x', 100);
    long_text[100] = '\0';
    vals[2] = kqvm_val_address(KQVM_TYPE_STRING, kqvm_cpu_alloc_string_result(&a, long_text, 100));
    CHECK(kqvm_array_create(&a, INTS, 3, 3, 1, &vals[3]), "array");
    kqvm_array_view_t view;
    kqvm_array_load(&a, vals[3].as.u64, &view);
    for (int64_t i = 0; i < 3; i++) memcpy(kqvm_mem_ptr(a.mem, view.elements_off + (uint64_t)i * 8), &(int64_t){i + 1}, 8);
    uint64_t n1 = kqvm_cpu_new_class_instance(&a, NODE), n2 = kqvm_cpu_new_class_instance(&a, NODE);
    CHECK(n1 != 0 && n2 != 0, "nodes");
    store_u64(&a, n1, NODE, "value", 1);
    store_u64(&a, n1, NODE, "name", kqvm_cpu_alloc_string_result(&a, "one", 3));
    store_u64(&a, n1, NODE, "next", n2);
    store_u64(&a, n2, NODE, "value", 2);
    store_u64(&a, n2, NODE, "next", n1);
    vals[4] = kqvm_val_address(NODE, n1);
    uint8_t* bytes = NULL;
    size_t len = 0;
    char why[256] = "";
    int written = kqvm_frame_values_write(&a, vals, 5, &bytes, &len, why, sizeof why);
    a.gc_suspended--;
    CHECK(written && len > 0, "values written: %s", why);

    /* in B: the same values */
    kqvm_val_t got[5];
    b.gc_suspended++;
    int read = written && kqvm_frame_values_read(&b, 0, bytes, len, 5, NULL, got, why, sizeof why);
    CHECK(read, "values read: %s", why);
    if (read) {
        CHECK(got[0].as.i64 == 7, "int64: %lld", (long long)got[0].as.i64);
        CHECK(text_is(&b, got[1].as.u64, "hello"), "a short string");
        CHECK(text_is(&b, got[2].as.u64, long_text), "a long string");
        kqvm_array_view_t gv;
        int64_t e[3] = {0, 0, 0};
        if (got[3].as.u64 != 0 && kqvm_array_load(&b, got[3].as.u64, &gv) && gv.size == 3) {
            memcpy(e, kqvm_mem_ptr(b.mem, gv.elements_off), sizeof e);
        }
        CHECK(e[0] == 1 && e[1] == 2 && e[2] == 3, "the array: %lld %lld %lld", (long long)e[0], (long long)e[1], (long long)e[2]);
        uint64_t m1 = got[4].as.u64;
        uint64_t m2 = m1 != 0 ? load_u64(&b, m1, NODE, "next") : 0;
        CHECK(m1 != 0 && load_u64(&b, m1, NODE, "value") == 1 && text_is(&b, load_u64(&b, m1, NODE, "name"), "one") &&
              m2 != 0 && load_u64(&b, m2, NODE, "value") == 2 && load_u64(&b, m2, NODE, "next") == m1,
              "the two nodes, each naming the other");
    }
    b.gc_suspended--;

    /* a value with a byte changed in a record: refused, nothing made */
    if (written && len > 8) {
        uint8_t* bad = (uint8_t*)malloc(len);
        memcpy(bad, bytes, len);
        bad[4 + 16 + 4 + 2] ^= 0x5A;               /* inside the first record's bytes */
        b.gc_suspended++;
        CHECK(!kqvm_frame_values_read(&b, 0, bad, len, 5, NULL, got, why, sizeof why), "a record changed is refused");
        CHECK(!kqvm_frame_values_read(&b, 0, bytes, len - 1, 5, NULL, got, why, sizeof why), "cut short is refused");
        b.gc_suspended--;
        free(bad);
    }
    pal_free(bytes);
    kqvm_mem_destroy(&mem_a);
    kqvm_mem_destroy(&mem_b);
    kqvm_rtti_destroy(&rtti);
}

int main(void) {
    test_values();

    /* 1. the handshake */
    {
        kqvm_frame_buf_t b;
        kqvm_frame_buf_init(&b);
        kqvm_link_hello_t h = {KQVM_LINK_MAJOR, KQVM_LINK_MINOR, KQVM_LANE_DATA, {"node-a", 6}, 1u << 20, {0}};
        for (int i = 0; i < 16; i++) h.link[i] = (uint8_t)i;
        kqvm_link_hello_write(&b, &h);
        kqvm_link_hello_t g;
        size_t used = 0;
        CHECK(kqvm_link_hello_read(b.data, b.len, &g, &used) == KQVM_FRAME_OK && used == b.len, "hello read");
        CHECK(g.major == 1 && g.minor == 0 && g.lane == KQVM_LANE_DATA && same(g.node, "node-a") && g.max_frame == (1u << 20) &&
              memcmp(g.link, h.link, 16) == 0, "hello the same");
        CHECK(kqvm_link_hello_read(b.data, b.len - 1, &g, &used) == KQVM_FRAME_INCOMPLETE, "hello incomplete");
        b.data[8] = 3;    /* the lane */
        CHECK(kqvm_link_hello_read(b.data, b.len, &g, &used) == KQVM_FRAME_MALFORMED, "hello: a lane 3");
        b.data[0] = 'X';
        CHECK(kqvm_link_hello_read(b.data, b.len, &g, &used) == KQVM_FRAME_MALFORMED, "hello: not KQT1");
        kqvm_frame_buf_free(&b);
    }

    /* 2. a MESSAGE, read back the same */
    const uint8_t args[] = {0x05, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x14, 0x01, 0x02, 0, 0, 0, 'h', 'i'};
    kqvm_frame_buf_t b;
    kqvm_frame_buf_init(&b);
    kqvm_frame_message_t m;
    fill_message(&m, args, sizeof args);
    kqvm_frame_write_message(&b, &m);
    CHECK(!b.failed, "written");
    uint8_t kind = 0;
    size_t body_len = 0;
    const uint8_t* body = body_of(&b, 0, &kind, &body_len);
    kqvm_frame_message_t g;
    CHECK(kind == KQVM_FRAME_MESSAGE && kqvm_frame_lane(kind) == KQVM_LANE_DATA, "a MESSAGE on the data lane");
    CHECK(kqvm_frame_read_message(body, body_len, &g) == KQVM_FRAME_OK, "message read");
    CHECK(g.frame == 7 && same(g.target, "cnx://prod.acme.example/shop/cart/ada") && g.target_epoch == 3 && g.sender_epoch == 9 &&
          g.sequence == 42 && same(g.type, "shop_Cart") && same(g.method, "add") && g.signature[15] == 0xAF &&
          g.call_kind == 2 && g.correlation == 1001 && g.delay_ms == 2500, "message head the same");
    CHECK(g.chain_count == 2 && same(g.chain[1], "cnx://prod.acme.example/shop/desk/2"), "the chain");
    CHECK(g.caller.kind == 1 && same(g.caller.package, "shop") && same(g.caller.application, "acme/store") &&
              same(g.caller.signer, "acme") && same(g.caller.node, "node-a") && g.caller.user.len == 0,
          "the caller, its application after its package");
    CHECK(same(g.call_id, "c-123") && g.cancelled == 0 && g.value_count == 1 && same(g.keys[0], "tenant") &&
          same(g.values[0], "acme") && g.traceparent.len == 55 && g.tracestate.len == 0 && g.age_ms == 15, "context, trace, age");
    CHECK(g.arg_count == 2 && g.args_len == sizeof args && memcmp(g.args, args, sizeof args) == 0, "the arguments");
    CHECK(g.name_count == 2 && same(g.names[1], "shop.Desk") && same(g.origin, "cnx://prod.acme.example/shop/cart/ada") &&
              g.origin_ms == 2000, "the chain's names and the deadline's origin");

    /* 3. cut short at every length: refused, never read past the end (asan says so) -- but right after
     * its arguments, where a writer of an earlier minor version ends it */
    {
        int refused = 1;
        size_t args_end = (size_t)(g.args - body) + g.args_len;
        for (size_t n = 0; n < body_len; n++) {
            if (n == args_end) continue;
            uint8_t* cut = (uint8_t*)malloc(n > 0 ? n : 1);
            memcpy(cut, body, n);
            kqvm_frame_message_t x;
            if (kqvm_frame_read_message(cut, n, &x) != KQVM_FRAME_MALFORMED) refused = 0;
            free(cut);
        }
        CHECK(refused, "a MESSAGE cut short is refused at every length");
        kqvm_frame_message_t old;
        CHECK(kqvm_frame_read_message(body, args_end, &old) == KQVM_FRAME_OK && old.name_count == 0 && old.origin.len == 0 &&
                  old.origin_ms == 0,
              "one that ends after its arguments, as an earlier minor version writes it: read, without names nor origin");
    }

    /* 4. a field of a later minor version, after the arguments: skipped */
    {
        kqvm_frame_buf_t e;
        kqvm_frame_buf_init(&e);
        kqvm_frame_write_message(&e, &m);
        const uint8_t extra[] = {9, 9, 9, 9};
        size_t old = e.len;
        e.data = (uint8_t*)realloc(e.data, e.len + sizeof extra);
        memcpy(e.data + e.len, extra, sizeof extra);
        e.len += sizeof extra;
        uint32_t n = (uint32_t)(old - 4 + sizeof extra);
        for (int i = 0; i < 4; i++) e.data[i] = (uint8_t)(n >> (8 * i));
        uint8_t k;
        size_t bl;
        const uint8_t* eb = body_of(&e, 0, &k, &bl);
        kqvm_frame_message_t x;
        CHECK(kqvm_frame_read_message(eb, bl, &x) == KQVM_FRAME_OK && x.args_len == sizeof args &&
              memcmp(x.args, args, sizeof args) == 0, "a field added at the end is skipped");
        kqvm_frame_buf_free(&e);
    }

    /* 5. values out of their range */
    {
        const struct { const char* what; int field; } bad[] = {
            {"call kind 4", 0}, {"caller kind 0", 1}, {"cancelled 2", 2}, {"33 arguments", 3},
            {"a reply-less call with a correlation", 4}, {"9 inherited values", 5}};
        for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
            kqvm_frame_message_t v;
            fill_message(&v, args, sizeof args);
            switch (bad[i].field) {
            case 0: v.call_kind = 4; break;
            case 1: v.caller.kind = 0; break;
            case 2: v.cancelled = 2; break;
            case 3: v.arg_count = 33; break;
            case 4: v.call_kind = 1; break;
            default: break;
            }
            kqvm_frame_buf_t e;
            kqvm_frame_buf_init(&e);
            if (bad[i].field == 5) {
                /* the writer writes 8 at most: 8 written, then their count patched to 9 */
                v.value_count = 8;
                for (int j = 0; j < 8; j++) { v.keys[j] = S("k"); v.values[j] = S("v"); }
                kqvm_frame_write_message(&e, &v);
                /* `cancelled` 0, the count 8, then the first key's length 1 and its `k` */
                for (size_t p = 0; p + 7 <= e.len; p++) {
                    if (e.data[p] == 0 && e.data[p + 1] == 8 && e.data[p + 2] == 1 && e.data[p + 6] == 'k') {
                        e.data[p + 1] = 9;
                        break;
                    }
                }
            } else {
                kqvm_frame_write_message(&e, &v);
            }
            uint8_t k;
            size_t bl;
            const uint8_t* eb = body_of(&e, 0, &k, &bl);
            kqvm_frame_message_t x;
            CHECK(kqvm_frame_read_message(eb, bl, &x) == KQVM_FRAME_MALFORMED, "refused: %s", bad[i].what);
            kqvm_frame_buf_free(&e);
        }
    }

    /* 6. a frame's head: too long before anything is read, incomplete, a kind unknown */
    {
        uint32_t n;
        CHECK(kqvm_frame_head(b.data, b.len, (uint32_t)(b.len - 5), &kind, &n) == KQVM_FRAME_TOO_LONG, "too long");
        CHECK(kqvm_frame_head(b.data, 3, 1u << 20, &kind, &n) == KQVM_FRAME_INCOMPLETE, "incomplete head");
        CHECK(kqvm_frame_head(b.data, b.len - 1, 1u << 20, &kind, &n) == KQVM_FRAME_INCOMPLETE, "incomplete body");
        const uint8_t unknown[] = {3, 0, 0, 0, 99, 1, 2};
        CHECK(kqvm_frame_head(unknown, sizeof unknown, 1u << 20, &kind, &n) == KQVM_FRAME_UNKNOWN && n == 7 && kind == 99,
              "a kind unknown, skipped by its length");
    }

    /* 7. a REPLY: a value, then an exception */
    {
        kqvm_frame_buf_t r;
        kqvm_frame_buf_init(&r);
        kqvm_frame_reply_t v = {8, 1001, {"c-123", 5}, 0, {"", 0}, {"", 0}, args, sizeof args};
        kqvm_frame_write_reply(&r, &v);
        size_t first = r.len;
        kqvm_frame_reply_t e = {9, 1002, {"", 0}, 1, {"shop_OutOfStock", 15}, {"no more", 7}, args, 3};
        kqvm_frame_write_reply(&r, &e);
        uint8_t k;
        size_t bl;
        const uint8_t* rb = body_of(&r, 0, &k, &bl);
        kqvm_frame_reply_t x;
        CHECK(k == KQVM_FRAME_REPLY && kqvm_frame_read_reply(rb, bl, &x) == KQVM_FRAME_OK && x.frame == 8 && x.correlation == 1001 &&
              same(x.call_id, "c-123") && x.outcome == 0 && x.value_len == sizeof args, "a reply with a value");
        rb = body_of(&r, first, &k, &bl);
        CHECK(kqvm_frame_read_reply(rb, bl, &x) == KQVM_FRAME_OK && x.outcome == 1 && same(x.class_name, "shop_OutOfStock") &&
              same(x.text, "no more") && x.value_len == 3, "a reply with an exception");
        kqvm_frame_buf_free(&r);
    }

    /* 8. CHUNKs: a frame of 200 KiB in four, put back together */
    {
        size_t big_len = 200u * 1024u;
        uint8_t* big_args = (uint8_t*)malloc(big_len);
        for (size_t i = 0; i < big_len; i++) big_args[i] = (uint8_t)(i * 31u);
        kqvm_frame_message_t bm;
        fill_message(&bm, big_args, big_len);
        kqvm_frame_buf_t whole, chunks;
        kqvm_frame_buf_init(&whole);
        kqvm_frame_buf_init(&chunks);
        kqvm_frame_write_message(&whole, &bm);
        kqvm_frame_write_chunks(&chunks, 7, whole.data, whole.len);
        kqvm_frame_buf_t back;
        kqvm_frame_buf_init(&back);
        size_t at = 0;
        uint32_t expect = 0;
        int ok = 1, last = 0;
        uint8_t whole_kind = 0;
        while (at < chunks.len && ok) {
            uint8_t k;
            uint32_t n;
            if (kqvm_frame_head(chunks.data + at, chunks.len - at, 1u << 20, &k, &n) != KQVM_FRAME_OK || k != KQVM_FRAME_CHUNK) {
                ok = 0;
                break;
            }
            kqvm_frame_chunk_t c;
            if (kqvm_frame_read_chunk(chunks.data + at + 5, n - 5, &c) != KQVM_FRAME_OK || c.rank != expect || c.frame != 7) {
                ok = 0;
                break;
            }
            if (c.rank == 0) whole_kind = c.kind;
            back.data = (uint8_t*)realloc(back.data, back.len + c.len + 1);
            memcpy(back.data + back.len, c.bytes, c.len);
            back.len += c.len;
            last = c.last;
            expect++;
            at += n;
        }
        CHECK(ok && last && expect == 4 && whole_kind == KQVM_FRAME_MESSAGE, "chunks: %u, last %d", expect, last);
        kqvm_frame_message_t x;
        CHECK(back.len == whole.len - 5 && kqvm_frame_read_message(back.data, back.len, &x) == KQVM_FRAME_OK &&
              x.args_len == big_len && memcmp(x.args, big_args, big_len) == 0, "the message put back together");
        free(back.data);
        kqvm_frame_buf_free(&whole);
        kqvm_frame_buf_free(&chunks);
        free(big_args);
    }

    /* 9. the control lane */
    {
        kqvm_frame_buf_t c;
        kqvm_frame_buf_init(&c);
        kqvm_frame_write_ack(&c, 77);
        kqvm_frame_write_not_here(&c, 78, "node-b", 6);
        kqvm_frame_write_cancel(&c, "c-123", 5);
        kqvm_frame_write_refusal(&c, 79, KQVM_REFUSED_UNKNOWN_METHOD, "add", 3, 700);
        kqvm_frame_write_close(&c);
        size_t at = 0;
        uint8_t kinds[5] = {0};
        for (int i = 0; i < 5; i++) {
            uint32_t n;
            CHECK(kqvm_frame_head(c.data + at, c.len - at, 1u << 20, &kinds[i], &n) == KQVM_FRAME_OK, "control %d", i);
            CHECK(kqvm_frame_lane(kinds[i]) == KQVM_LANE_CONTROL, "control lane %d", i);
            const uint8_t* cb = c.data + at + 5;
            size_t bl = n - 5;
            uint64_t f = 0;
            kqvm_frame_str_t s;
            uint8_t reason;
            switch (i) {
            case 0: CHECK(kqvm_frame_read_ack(cb, bl, &f) == KQVM_FRAME_OK && f == 77, "ack"); break;
            case 1: CHECK(kqvm_frame_read_not_here(cb, bl, &f, &s) == KQVM_FRAME_OK && f == 78 && same(s, "node-b"), "not here"); break;
            case 2: CHECK(kqvm_frame_read_cancel(cb, bl, &s) == KQVM_FRAME_OK && same(s, "c-123"), "cancel"); break;
            case 3: {
                uint64_t retry = 0;
                CHECK(kqvm_frame_read_refusal(cb, bl, &f, &reason, &s, &retry) == KQVM_FRAME_OK && f == 79 &&
                          reason == KQVM_REFUSED_UNKNOWN_METHOD && same(s, "add") && retry == 700, "refusal");
                /* a writer of an earlier version, without the delay: read as none */
                CHECK(kqvm_frame_read_refusal(cb, bl - 8, &f, &reason, &s, &retry) == KQVM_FRAME_OK && retry == 0,
                      "refusal without its delay");
                break;
            }
            default: CHECK(n == 5 && kinds[i] == KQVM_FRAME_CLOSE, "close"); break;
            }
            at += n;
        }
        CHECK(at == c.len, "five control frames, nothing more");
        kqvm_frame_buf_t r;
        kqvm_frame_buf_init(&r);
        kqvm_frame_write_refusal(&r, 1, 9, "", 0, 0);
        uint64_t f;
        uint8_t reason;
        kqvm_frame_str_t s;
        CHECK(kqvm_frame_read_refusal(r.data + 5, r.len - 5, &f, &reason, &s, NULL) == KQVM_FRAME_MALFORMED, "a refusal reason 9");
        kqvm_frame_buf_free(&r);
        kqvm_frame_buf_init(&r);
        kqvm_frame_write_refusal(&r, 2, KQVM_REFUSED_FROZEN_FULL, "full", 4, 0);
        CHECK(kqvm_frame_read_refusal(r.data + 5, r.len - 5, &f, &reason, &s, NULL) == KQVM_FRAME_OK && f == 2 &&
                  reason == KQVM_REFUSED_FROZEN_FULL && same(s, "full"), "a refusal reason 8: a frozen value finds no room");
        kqvm_frame_buf_free(&r);
        kqvm_frame_buf_free(&c);
    }

    kqvm_frame_buf_free(&b);
    if (failures == 0) {
        printf("test_frames: all passed\n");
        return 0;
    }
    printf("test_frames: %d failure(s)\n", failures);
    return 1;
}
