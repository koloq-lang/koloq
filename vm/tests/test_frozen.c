/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* The frozen region's blocks (frozen.h): opened whole pages, committed and writable, sealed
 * read-only, refused once the region is full. */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "kqvm/frozen.h"
#include "kqvm/kqvm_config.h"
#include "kqvm/pal.h"

/* A region of `pages` pages starting two pages into a reserved buffer, as the loader places it
 * after the globals. */
static uint8_t* make_region(kqvm_frozen_region_t* r, size_t pages, size_t* out_total) {
    size_t page = pal_mem_page_size();
    size_t total = page * (2u + pages);
    uint8_t* buf = (uint8_t*)pal_mem_reserve(total);
    assert(buf != NULL);
    assert(kqvm_frozen_region_init(r, buf, page * 2u, page * pages));
    *out_total = total;
    return buf;
}

static void test_a_block_is_whole_pages_committed_and_writable(void) {
    kqvm_frozen_region_t r;
    size_t total;
    uint8_t* buf = make_region(&r, 4, &total);
    size_t index = 99;
    uint64_t at = kqvm_frozen_block_open(&r, 1, &index);
    assert(at == r.base);
    assert(index == 0);
    assert(r.blocks[0].size == r.page);
    assert(!r.blocks[0].sealed);
    memset(buf + at, 0x5A, r.page);                 /* the whole page is writable */
    size_t second;
    uint64_t next = kqvm_frozen_block_open(&r, r.page + 1u, &second);
    assert(next == r.base + r.page);                /* the next block on the next page */
    assert(second == 1 && r.blocks[1].size == 2u * r.page);
    kqvm_frozen_region_destroy(&r);
    pal_mem_release(buf, total);
}

static void test_a_sealed_block_is_still_read(void) {
    kqvm_frozen_region_t r;
    size_t total;
    uint8_t* buf = make_region(&r, 2, &total);
    size_t index;
    uint64_t at = kqvm_frozen_block_open(&r, 16, &index);
    memcpy(buf + at, "frozen", 7);
    assert(kqvm_frozen_block_seal(&r, index));
    assert(r.blocks[index].sealed);
    assert(strcmp((const char*)(buf + at), "frozen") == 0);
    assert(kqvm_frozen_block_seal(&r, index));        /* sealing again changes nothing */
    assert(!kqvm_frozen_block_seal(&r, index + 1));   /* no such block */
    assert(pal_mem_protect(buf, (size_t)at, r.page, 1));   /* writable again before the release */
    kqvm_frozen_region_destroy(&r);
    pal_mem_release(buf, total);
}

static void test_a_full_region_refuses_a_block(void) {
    kqvm_frozen_region_t r;
    size_t total;
    uint8_t* buf = make_region(&r, 3, &total);
    size_t index;
    assert(kqvm_frozen_block_open(&r, 2u * r.page, &index) != 0);
    assert(kqvm_frozen_block_open(&r, r.page + 1u, &index) == 0);   /* two pages asked, one left */
    assert(kqvm_frozen_block_open(&r, r.page, &index) != 0);        /* the last page */
    assert(kqvm_frozen_block_open(&r, 1, &index) == 0);
    assert(r.block_count == 2 && r.used == r.size);
    kqvm_frozen_region_destroy(&r);
    pal_mem_release(buf, total);
}

static void test_an_empty_region_refuses_every_block(void) {
    kqvm_frozen_region_t r;
    assert(kqvm_frozen_region_init(&r, NULL, 4096, 0));
    size_t index;
    assert(kqvm_frozen_block_open(&r, 1, &index) == 0);
    assert(!kqvm_frozen_contains(&r, 4096));
    kqvm_frozen_region_destroy(&r);
}

static void test_contains_is_the_region_only(void) {
    kqvm_frozen_region_t r;
    size_t total;
    uint8_t* buf = make_region(&r, 2, &total);
    assert(kqvm_frozen_contains(&r, r.base));
    assert(kqvm_frozen_contains(&r, r.base + r.size - 1u));
    assert(!kqvm_frozen_contains(&r, r.base - 1u));
    assert(!kqvm_frozen_contains(&r, r.base + r.size));
    assert(!kqvm_frozen_contains(NULL, r.base));
    kqvm_frozen_region_destroy(&r);
    pal_mem_release(buf, total);
}

static void test_the_remote_share_bounds_its_blocks(void) {
    kqvm_frozen_set_remote_share(50);
    kqvm_frozen_region_t r;
    size_t total;
    uint8_t* buf = make_region(&r, 4, &total);     /* a share of two pages */
    kqvm_frozen_set_remote_share(KQVM_FROZEN_DEFAULT_REMOTE_SHARE);
    assert(r.remote_limit == 2u * r.page);
    size_t index;
    int share_full = -1;
    assert(kqvm_frozen_block_open_remote(&r, 3u * r.page, &index, &share_full) == 0 && share_full == 1);
    assert(kqvm_frozen_block_open_remote(&r, r.page, &index, &share_full) != 0 && share_full == 0);
    assert(r.blocks[index].remote && r.remote_bytes == r.page);
    assert(kqvm_frozen_block_open_remote(&r, r.page + 1u, &index, &share_full) == 0 && share_full == 1);
    assert(kqvm_frozen_block_open(&r, 2u * r.page, &index) != 0);   /* a freeze of this node: not counted */
    assert(!r.blocks[index].remote && r.remote_bytes == r.page);
    /* one page left in the region and in the share: the region refuses first */
    assert(kqvm_frozen_block_open_remote(&r, r.page, &index, &share_full) != 0);
    assert(r.remote_bytes == 2u * r.page);
    /* the region and the share both full: the region is said */
    assert(kqvm_frozen_block_open_remote(&r, 1, &index, &share_full) == 0 && share_full == 0);
    kqvm_frozen_region_destroy(&r);
    pal_mem_release(buf, total);
}

static void test_a_full_region_refuses_a_remote_block_as_full(void) {
    kqvm_frozen_region_t r;
    size_t total;
    uint8_t* buf = make_region(&r, 8, &total);     /* a share of two pages (25 %) */
    size_t index;
    int share_full = -1;
    assert(kqvm_frozen_block_open(&r, 7u * r.page, &index) != 0);
    assert(kqvm_frozen_block_open_remote(&r, r.page, &index, &share_full) != 0);
    assert(kqvm_frozen_block_open_remote(&r, r.page, &index, &share_full) == 0 && share_full == 0);
    kqvm_frozen_region_destroy(&r);
    pal_mem_release(buf, total);
}

int main(void) {
    test_a_block_is_whole_pages_committed_and_writable();
    test_a_sealed_block_is_still_read();
    test_a_full_region_refuses_a_block();
    test_an_empty_region_refuses_every_block();
    test_contains_is_the_region_only();
    test_the_remote_share_bounds_its_blocks();
    test_a_full_region_refuses_a_remote_block_as_full();
    printf("test_frozen: all passed\n");
    return 0;
}
