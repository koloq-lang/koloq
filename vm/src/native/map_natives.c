/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* Native map<K,V> runtime -- the `root_map_*` natives.
 *
 * This is base/map.kqa's hash map executed as C: as interpreted NXA
 * (map_hash / map_find_entry / __koloq_map_put / map_rehash ...) it costs
 * ~40-100 dispatched instructions per operation. The heap layout and every
 * observable behavior are kept byte for byte -- the NXA file's `.type`
 * block remains the single source of truth for the layout, and its four
 * `.export required` types are what this file allocates, so the GC keeps
 * tracing a map through RTTI exactly as before (nothing here is special-
 * cased in gc/trace.c):
 *
 *   __koloq_map_entry  : struct { key: string @0, value: ptr @8,
 *                                 hash: int32 @16, next: ptr @20,
 *                                 key_int: int64 @28, key_kind: int32 @36,
 *                                 val_kind: int32 @40 }              44 bytes
 *   __koloq_map_header : struct { buckets: ptr @0, capacity: int32 @8,
 *                                 size: int32 @12 }                  16 bytes
 *   __koloq_map_buckets    : array<ptr, 0>    size == capacity, chain heads
 *   __koloq_map_keys_array : array<string, 0> the keys() result
 *
 * Semantics preserved from the NXA version (they decide keys() order,
 * which real programs print): FNV-1a 32-bit over the key's Unicode CODE
 * POINTS (map_hash hashed `str_get` results, which are code points, not
 * bytes), masked to a non-negative int32; bucket = hash % capacity;
 * insert prepends to the chain; rehash doubles the capacity once
 * size > capacity * 3 / 4 and re-prepends every entry walking the old
 * buckets in order (reversing each chain); remove/clear/destroy free
 * their nodes explicitly (FREE_REG's own kqvm_heap_free), the old bucket
 * array is freed by rehash.
 *
 * GC safety: every allocation here may trigger a collection
 * (kqvm_cpu_heap_alloc's own policy). Arguments live in pushed stack
 * slots (tagged, so roots by their type); the only object that is
 * ever unreferenced across a second allocation is the fresh header in
 * root_map_create, which is parked in the caller's RESV'd reply slot
 * under a reference tag (the slot's own, or OBJREF: an `address` root is
 * opaque to the collector) before the bucket array is allocated.
 * Addresses are always re-based on cpu->mem->buf at each access, never
 * cached as raw pointers across an allocation.
 */

#include "kqvm/native.h"
#include "kqvm/cpu.h"
#include "kqvm/memory.h"
#include "kqvm/opcode.h"
#include "kqvm/rtti.h"
#include "kqvm/map_layout.h"
#include "kqvm/vm.h"

#include <string.h>

#define KQVM_NATIVE_ID_ROOT_MAP_CREATE 0x0510u
#define KQVM_NATIVE_ID_ROOT_MAP_DESTROY 0x0511u
#define KQVM_NATIVE_ID_ROOT_MAP_PUT 0x0512u
#define KQVM_NATIVE_ID_ROOT_MAP_GET 0x0513u
#define KQVM_NATIVE_ID_ROOT_MAP_CONTAINS 0x0514u
#define KQVM_NATIVE_ID_ROOT_MAP_REMOVE 0x0515u
#define KQVM_NATIVE_ID_ROOT_MAP_SIZE 0x0516u
#define KQVM_NATIVE_ID_ROOT_MAP_CLEAR 0x0517u
#define KQVM_NATIVE_ID_ROOT_MAP_KEYS 0x0518u
#define KQVM_NATIVE_ID_ROOT_MAP_GET_REQUIRE 0x0519u

/* The layout itself lives in kqvm/map_layout.h, shared with the actor-
 * boundary deep copy; these are the local spellings this file has always
 * used. */
#define MAP_OFF_BUCKETS KQVM_MAP_OFF_BUCKETS
#define MAP_OFF_CAPACITY KQVM_MAP_OFF_CAPACITY
#define MAP_OFF_SIZE KQVM_MAP_OFF_SIZE
#define MAP_OFF_INDEX KQVM_MAP_OFF_INDEX
#define MAP_OFF_USED KQVM_MAP_OFF_USED
#define MAP_OFF_ENTRY_CAP KQVM_MAP_OFF_ENTRY_CAP
#define MAP_HEADER_SIZE KQVM_MAP_HEADER_SIZE
#define ENTRY_OFF_KEY KQVM_MAP_ENTRY_OFF_KEY
#define ENTRY_OFF_VALUE KQVM_MAP_ENTRY_OFF_VALUE
#define ENTRY_OFF_META KQVM_MAP_ENTRY_OFF_META
#define ENTRY_OFF_KEY_KIND KQVM_MAP_ENTRY_OFF_KEY_KIND
#define ENTRY_OFF_VAL_KIND KQVM_MAP_ENTRY_OFF_VAL_KIND
#define ENTRY_SIZE KQVM_MAP_ENTRY_SIZE
#define MAP_DEFAULT_CAPACITY 8      /* the index of a new map: 8 slots, room for 4 entries (yaml makes many small maps) */

/* ---- Raw heap accessors (offsets into cpu->mem->buf, re-based per access): for the natives that
 * change a map, which is in this heap (a frozen map is never changed). A native that only reads
 * one resolves its buffer once (kqvm_obj_base) and reads through mb_rd64 / mb_rd32. */

static inline uint64_t map_rd64(const kqvm_cpu_t* cpu, uint64_t addr) {
    uint64_t v;
    memcpy(&v, cpu->mem->buf + addr, sizeof(v));
    return v;
}

/* A read from the buffer `b` of the map being walked (kqvm_obj_base): no test per word. */
static inline uint64_t mb_rd64(const uint8_t* b, uint64_t addr) {
    uint64_t v;
    memcpy(&v, b + addr, sizeof(v));
    return v;
}

static inline uint32_t mb_rd32(const uint8_t* b, uint64_t addr) {
    uint32_t v;
    memcpy(&v, b + addr, sizeof(v));
    return v;
}

static inline void map_wr64(kqvm_cpu_t* cpu, uint64_t addr, uint64_t v) {
    memcpy(cpu->mem->buf + addr, &v, sizeof(v));
}

static inline int32_t map_rd32(const kqvm_cpu_t* cpu, uint64_t addr) {
    int32_t v;
    memcpy(&v, cpu->mem->buf + addr, sizeof(v));
    return v;
}

static inline void map_wr32(kqvm_cpu_t* cpu, uint64_t addr, int32_t v) {
    memcpy(cpu->mem->buf + addr, &v, sizeof(v));
}

static int map_fault(kqvm_cpu_t* cpu) {
    cpu->fault_opcode = KQVM_OP_CALLN;
    cpu->status = KQVM_STATUS_FAULTED;
    return 0;
}

/* A map argument that is not a map: a null one -- a map field no initializer
 * or constructor assigned -- raises NullPointerException, which the program
 * can catch, as a null class reference does (specification 8.3);
 * anything else is bytecode the VM cannot trust, and faults. */
static int map_bad_handle(kqvm_cpu_t* cpu, uint64_t m) {
    if (m == 0) {
        static const char msg[] = "null reference";
        return kqvm_cpu_throw_exception_with_message(cpu, KQVM_OP_CALLN, "koloq_null_pointer_exception", msg,
                                                    sizeof(msg) - 1);
    }
    return map_fault(cpu);
}

/* Element 0's offset of a bucket/keys array -- both are dynamic arrays,
 * whose element storage this VM lays out INDIRECT (a pointer at header
 * +16); the INLINE case is kept for robustness against a differently
 * built array. Mirrors kqvm_array_load without its per-call RTTI lookups.
 */
static inline uint64_t map_array_elements(const kqvm_cpu_t* cpu, uint64_t header) {
    if (cpu->mem->buf[header + KQVM_ARR_OFF_LAYOUT] == KQVM_ARR_LAYOUT_INDIRECT) {
        return map_rd64(cpu, header + KQVM_ARR_OFF_ELEMENTS_PTR);
    }
    return header + KQVM_ARR_INLINE_HEADER_SIZE;
}

/* Resolves (once per CPU) the four map types by their base/map.kqa names.
 * They are `.export required` there, so they survive the linker's dead-
 * type elimination whenever map.kqo is linked at all -- which it is for
 * any program that has a map (its `__koloq_map_ptr` type / create wrapper
 * reference the object).
 */
int kqvm_map_types(kqvm_cpu_t* cpu) {
    if (cpu->map_types_resolved == 0) {
        cpu->map_type_header = kqvm_rtti_find_type_by_name(cpu->rtti, "__koloq_map_header");
        cpu->map_type_entry = kqvm_rtti_find_type_by_name(cpu->rtti, "__koloq_map_entry");
        cpu->map_type_buckets = kqvm_rtti_find_type_by_name(cpu->rtti, "__koloq_map_buckets");
        cpu->map_type_keys = kqvm_rtti_find_type_by_name(cpu->rtti, "__koloq_map_keys_array");
        cpu->map_types_resolved = (cpu->map_type_header != 0 && cpu->map_type_entry != 0 &&
                                   cpu->map_type_buckets != 0 && cpu->map_type_keys != 0)
                                      ? 1
                                      : -1;
    }
    return cpu->map_types_resolved == 1;
}

/* ---- Keys ----------------------------------------------------------------
 * A key is EITHER a string (hashed and compared by its bytes, stored as a
 * pointer in the entry's `key`) OR a signed/unsigned integer (hashed and
 * compared as a 64-bit number, stored raw in `key_int` with its tag in
 * `key_kind`, and `key` left 0). `is_int` is the discriminator everywhere.
 *
 * Only integers take the numeric path. char/bool/float keys still arrive
 * already converted to a string by the caller (MapOperand only skips its
 * `cast<string>` for integer key types), so their hashing, their ordering
 * and what keys() returns for them are all bit-for-bit what they were.
 * That is deliberate: `cast<string>` of a char is the character itself and
 * of a bool is "true"/"false", so an integer-style round trip through
 * key_int would not reproduce them, whereas decimal formatting of an
 * integer does exactly.
 */
typedef struct map_key {
    int is_int;
    int64_t ival;
    uint32_t kind;         /* the integer key's own VM type tag */
    uint64_t saddr;        /* string key: its heap address */
    const uint8_t* bytes;  /* string key: its bytes */
    uint32_t len;          /* string key: its byte length */
    uint32_t hash;
} map_key_t;

/* An integer key's hash is the key itself (its two halves folded), an identity hash:
 * consecutive keys land in consecutive index slots, which a loop over 0..n reads
 * in order (the index stays in cache); the perturbed probe below (map_probe_next)
 * keeps keys that share their low bits from piling up in one run. */
static uint32_t map_hash_int(int64_t key) {
    uint64_t u = (uint64_t)key;
    return ((uint32_t)u ^ (uint32_t)(u >> 32)) & 0x7FFFFFFFu;
}

/* FNV-1a over code points, decoded exactly like STR_GET's
 * kqvm_utf8_decode_at (an invalid/truncated lead byte counts as its own
 * 1-byte code point), masked to a non-negative int32 -- map.kqa's
 * map_hash to the bit. The uint32 wrap-around is the NXA version's
 * explicit `and 0xFFFFFFFF` after each xor/mul.
 */
static uint32_t map_hash(const uint8_t* bytes, uint32_t len) {
    uint32_t h = 0x811C9DC5u;
    uint32_t i = 0;
    while (i < len) {
        uint8_t lead = bytes[i];
        uint32_t cp;
        if (lead < 0x80u) {
            cp = lead;
            i++;
        } else {
            int n = ((lead & 0xE0u) == 0xC0u) ? 2 : ((lead & 0xF0u) == 0xE0u) ? 3 : ((lead & 0xF8u) == 0xF0u) ? 4 : 0;
            if (n == 0 || i + (uint32_t)n > len) {
                cp = lead;
                i++;
            } else {
                cp = (uint32_t)(lead & (0xFFu >> (n + 1)));
                for (int k = 1; k < n; k++) {
                    cp = (cp << 6) | (uint32_t)(bytes[i + (uint32_t)k] & 0x3Fu);
                }
                i += (uint32_t)n;
            }
        }
        h ^= cp;
        h *= 0x01000193u;
    }
    return h & 0x7FFFFFFFu;
}

/* ---- The compact dictionary (map_layout.h) ---------------------------------
 * Entries in insertion order in one array; an index of int32 probed from
 * `hash & (capacity - 1)` (map_probe_next): 0 empty, KQVM_MAP_INDEX_FREED a removed entry's slot,
 * else the entry's position + 1. The index is rebuilt (and the removed entries
 * squeezed out) when the entries appended reach 2/3 of its slots, so a probe
 * always meets an empty slot. */

/* The probe sequence (perturbed open addressing): from `hash & mask`, then `5 i + 1 + perturb`
 * with `perturb` the hash shifted right by 5 at each step -- every slot is reached
 * once the perturbation is spent, and the high bits of the hash take part early.
 * Lookups, insertions and the rebuild follow the same sequence. */
static inline uint32_t map_probe_next(uint32_t i, uint32_t* perturb, uint32_t mask) {
    *perturb >>= 5;
    return (i * 5u + 1u + *perturb) & mask;
}

static inline uint64_t map_entry_at(uint64_t elements, uint32_t pos) {
    return elements + (uint64_t)pos * ENTRY_SIZE;
}

static inline uint32_t* map_index(const kqvm_cpu_t* cpu, uint64_t m) {
    return (uint32_t*)(void*)(cpu->mem->buf + map_rd64(cpu, m + MAP_OFF_INDEX));
}

static int map_entry_holds(kqvm_cpu_t* cpu, const uint8_t* b, uint64_t e, const map_key_t* key) {
    uint32_t kind = mb_rd32(b, e + ENTRY_OFF_KEY_KIND);
    uint64_t e_key = mb_rd64(b, e + ENTRY_OFF_KEY);
    if (key->is_int) {
        /* An integer key matches only an integer entry; int32 5 and int64 5 are
         * the same key (key_kind only decides how keys() formats it back). */
        return kind != KQVM_TYPE_STRING && e_key == (uint64_t)key->ival;
    }
    if (kind != KQVM_TYPE_STRING || e_key == 0) {
        return 0;
    }
    uint32_t l2;
    const uint8_t* b2 = kqvm_string_bytes(cpu->mem, e_key, &l2);
    return b2 != NULL && l2 == key->len && memcmp(b2, key->bytes, key->len) == 0;
}

/* The entry holding `key`: *out_found 1, its address and its index slot; else
 * *out_found 0 and the empty index slot where it would go. -1 on a corrupt
 * header, which the callers fault on. */
static int map_find(kqvm_cpu_t* cpu, uint64_t m, const map_key_t* key,
                    uint64_t* out_entry, uint32_t* out_slot, int* out_found) {
    const uint8_t* b = kqvm_obj_base(cpu->mem, m);
    uint64_t entries = mb_rd64(b, m + MAP_OFF_BUCKETS);
    int32_t cap = (int32_t)mb_rd32(b, m + MAP_OFF_CAPACITY);
    uint64_t index_at = mb_rd64(b, m + MAP_OFF_INDEX);
    if (entries == 0 && index_at == 0) {
        *out_entry = 0;                             /* a map nothing was ever put in: no arrays yet */
        *out_slot = 0;
        *out_found = 0;
        return 0;
    }
    if (entries == 0 || index_at == 0 || cap <= 0 || (cap & (cap - 1)) != 0) {
        return -1;
    }
    const uint32_t* index = (const uint32_t*)(const void*)(b + index_at);
    uint32_t mask = (uint32_t)cap - 1u;
    uint32_t want = key->hash | KQVM_MAP_META_USED;
    uint64_t el = b[entries + KQVM_ARR_OFF_LAYOUT] == KQVM_ARR_LAYOUT_INDIRECT ? mb_rd64(b, entries + KQVM_ARR_OFF_ELEMENTS_PTR)
                                                                         : entries + KQVM_ARR_INLINE_HEADER_SIZE;
    uint32_t i = key->hash & mask;
    uint32_t perturb = key->hash;
    for (uint32_t n = 0; n <= (uint32_t)cap + 32u; n++) {     /* a bound: once perturb is spent, every slot in turn */
        uint32_t v = index[i];
        if (v == 0) {
            *out_entry = 0;
            *out_slot = i;
            *out_found = 0;
            return 0;
        }
        if (v != KQVM_MAP_INDEX_FREED) {
            uint64_t e = map_entry_at(el, v - 1u);
            if (mb_rd32(b, e + ENTRY_OFF_META) == want && map_entry_holds(cpu, b, e, key)) {
                *out_entry = e;
                *out_slot = i;
                *out_found = 1;
                return 0;
            }
        }
        i = map_probe_next(i, &perturb, mask);
    }
    return -1; /* no empty slot: the rebuild at 2/3 never lets it happen */
}

/* An entries array of `cap` unused entries (size == capacity == cap), inline at the
 * entry stride whatever element type a base library declares (map_layout.h). */
/* The write barrier after a put: the header (its entries array and index may be new, young
 * blocks) and the entries array (the key and the value written in it) are remembered when older. */
static void map_barrier(kqvm_cpu_t* cpu, uint64_t m) {
    kqvm_gc_remember(cpu->mem, m);
    uint64_t entries = map_rd64(cpu, m + MAP_OFF_BUCKETS);
    if (entries != 0) {
        kqvm_gc_remember(cpu->mem, entries);
    }
}

static int map_new_entries(kqvm_cpu_t* cpu, uint32_t cap, uint64_t* out) {
    size_t payload = KQVM_ARR_INLINE_HEADER_SIZE + (size_t)cap * ENTRY_SIZE;
    size_t arr = kqvm_cpu_heap_alloc(cpu, cpu->map_type_buckets, payload);
    if (arr == 0) {
        return 0;
    }
    uint8_t* p = cpu->mem->buf + arr;
    memset(p, 0, payload);
    uint32_t t32 = (uint32_t)cpu->map_type_buckets;
    memcpy(p + KQVM_ARR_OFF_SIZE, &cap, sizeof(cap));
    memcpy(p + KQVM_ARR_OFF_CAPACITY, &cap, sizeof(cap));
    memcpy(p + KQVM_ARR_OFF_TYPE_ID, &t32, sizeof(t32));
    p[KQVM_ARR_OFF_LAYOUT] = KQVM_ARR_LAYOUT_INLINE;
    *out = (uint64_t)arr;
    return 1;
}

/* An index of `cap` empty slots: a block of bytes the collector does not scan. */
static int map_new_index(kqvm_cpu_t* cpu, uint32_t cap, uint64_t* out) {
    size_t bytes = (size_t)cap * sizeof(uint32_t);
    size_t idx = kqvm_cpu_heap_alloc(cpu, KQVM_TYPE_STR_VALUE, bytes);
    if (idx == 0) {
        return 0;
    }
    memset(cpu->mem->buf + idx, 0, bytes);
    *out = (uint64_t)idx;
    return 1;
}

/* The index rebuilt with `cap` slots, the removed entries squeezed out of the
 * entries array first (its order kept). `m` is a stack argument (pinned); every
 * address is re-read after the allocation, which may collect or compact. */
static int map_reindex(kqvm_cpu_t* cpu, uint64_t m, uint32_t cap) {
    uint64_t index;
    if (!map_new_index(cpu, cap, &index)) {
        return 0;
    }
    uint64_t el = map_array_elements(cpu, map_rd64(cpu, m + MAP_OFF_BUCKETS));
    uint32_t used = (uint32_t)map_rd32(cpu, m + MAP_OFF_USED);
    uint32_t live = 0;
    for (uint32_t p = 0; p < used; p++) {
        uint64_t e = map_entry_at(el, p);
        if (map_rd32(cpu, e + ENTRY_OFF_META) == 0) {
            continue;
        }
        if (live != p) {
            memcpy(cpu->mem->buf + map_entry_at(el, live), cpu->mem->buf + e, ENTRY_SIZE);
        }
        live++;
    }
    if (live < used) {
        memset(cpu->mem->buf + map_entry_at(el, live), 0, (size_t)(used - live) * ENTRY_SIZE);
    }
    uint32_t* slots = (uint32_t*)(void*)(cpu->mem->buf + index);
    uint32_t mask = cap - 1u;
    for (uint32_t p = 0; p < live; p++) {
        uint32_t hash = (uint32_t)map_rd32(cpu, map_entry_at(el, p) + ENTRY_OFF_META) & ~KQVM_MAP_META_USED;
        uint32_t i = hash & mask;
        uint32_t perturb = hash;
        while (slots[i] != 0) {
            i = map_probe_next(i, &perturb, mask);
        }
        slots[i] = p + 1u;
    }
    uint64_t old = map_rd64(cpu, m + MAP_OFF_INDEX);
    map_wr64(cpu, m + MAP_OFF_INDEX, index);
    kqvm_gc_remember(cpu->mem, m);   /* the header names a new block */
    if (old != 0) {
        kqvm_heap_free(cpu->mem, (size_t)old);
    }
    map_wr32(cpu, m + MAP_OFF_CAPACITY, (int32_t)cap);
    map_wr32(cpu, m + MAP_OFF_USED, (int32_t)live);
    return 1;
}

/* The entries array grown to `cap` entries, the used ones copied in place
 * (their positions, which the index names, unchanged). */
static int map_grow_entries(kqvm_cpu_t* cpu, uint64_t m, uint32_t cap) {
    uint64_t fresh;
    if (!map_new_entries(cpu, cap, &fresh)) {
        return 0;
    }
    uint64_t old = map_rd64(cpu, m + MAP_OFF_BUCKETS);
    uint32_t used = (uint32_t)map_rd32(cpu, m + MAP_OFF_USED);
    memcpy(cpu->mem->buf + map_array_elements(cpu, fresh), cpu->mem->buf + map_array_elements(cpu, old),
           (size_t)used * ENTRY_SIZE);
    map_wr64(cpu, m + MAP_OFF_BUCKETS, fresh);
    kqvm_gc_remember(cpu->mem, m);   /* the header names a new block */
    map_wr32(cpu, m + MAP_OFF_ENTRY_CAP, (int32_t)cap);
    kqvm_heap_free(cpu->mem, (size_t)old);
    return 1;
}

/* Room for one more entry: the entries array doubles when full (by half it left
 * 298 MB of peak memory on 3 M entries against 155 MB doubling: each freed array
 * stays touched in the heap), the index is rebuilt when the entries appended reach
 * 2/3 of its slots (the removed ones squeezed out then). */
static int map_make_room(kqvm_cpu_t* cpu, uint64_t m) {
    if (map_rd64(cpu, m + MAP_OFF_INDEX) == 0) {
        /* the first entry: the arrays a new map does not allocate (a yaml document
         * makes a map per value, most of them never filled) */
        uint32_t want = (uint32_t)map_rd32(cpu, m + MAP_OFF_CAPACITY);
        if (want < MAP_DEFAULT_CAPACITY) {
            want = MAP_DEFAULT_CAPACITY;
        }
        uint64_t entries, index;
        if (!map_new_entries(cpu, want / 2u, &entries)) {
            return 0;
        }
        map_wr64(cpu, m + MAP_OFF_BUCKETS, entries);          /* reachable through the header from here */
        kqvm_gc_remember(cpu->mem, m);   /* the header names a new block */
        map_wr32(cpu, m + MAP_OFF_ENTRY_CAP, (int32_t)(want / 2u));
        if (!map_new_index(cpu, want, &index)) {
            return 0;
        }
        map_wr64(cpu, m + MAP_OFF_INDEX, index);
        kqvm_gc_remember(cpu->mem, m);   /* the header names a new block */
        map_wr32(cpu, m + MAP_OFF_CAPACITY, (int32_t)want);
        return 1;
    }
    uint32_t used = (uint32_t)map_rd32(cpu, m + MAP_OFF_USED);
    uint32_t size = (uint32_t)map_rd32(cpu, m + MAP_OFF_SIZE);
    uint32_t cap = (uint32_t)map_rd32(cpu, m + MAP_OFF_CAPACITY);
    uint32_t entry_cap = (uint32_t)map_rd32(cpu, m + MAP_OFF_ENTRY_CAP);
    if ((used + 1u) * 3u > cap * 2u) {
        uint32_t want = MAP_DEFAULT_CAPACITY;
        while ((size + 1u) * 2u > want && want < (1u << 30)) {
            want *= 2u;                                 /* the live entries at most half of it: room to grow */
        }
        if (!map_reindex(cpu, m, want)) {
            return 0;
        }
        used = (uint32_t)map_rd32(cpu, m + MAP_OFF_USED);
    }
    if (used >= entry_cap) {
        uint32_t grown = entry_cap * 2u + 8u;
        if (!map_grow_entries(cpu, m, grown)) {
            return 0;
        }
    }
    return 1;
}

/* Empties the map; the arrays are kept. */
static void map_clear_entries(kqvm_cpu_t* cpu, uint64_t m) {
    uint64_t entries = map_rd64(cpu, m + MAP_OFF_BUCKETS);
    if (entries == 0 || map_rd64(cpu, m + MAP_OFF_INDEX) == 0) {
        return;
    }
    uint32_t used = (uint32_t)map_rd32(cpu, m + MAP_OFF_USED);
    memset(cpu->mem->buf + map_array_elements(cpu, entries), 0, (size_t)used * ENTRY_SIZE);
    memset(map_index(cpu, m), 0, (size_t)(uint32_t)map_rd32(cpu, m + MAP_OFF_CAPACITY) * sizeof(uint32_t));
    map_wr32(cpu, m + MAP_OFF_SIZE, 0);
    map_wr32(cpu, m + MAP_OFF_USED, 0);
}

/* ---- Argument decoding ---------------------------------------------------
 * Arguments are pushed right-to-left, so the map is always at SP+0, the
 * key (if any) right above it, the value (put) above that; the reply slot
 * (RESV'd by the caller before pushing) is at the sum of the slot sizes.
 */

/* The map argument at stack offset `at`. 0 -- the caller faults -- unless
 * the word is the address of a live map header: every native here goes on
 * to read the buckets through it, and a word that is not one (bytecode
 * that dereferenced a map once too many handed the first field of the
 * header itself) sent map_array_elements reading outside the VM's memory.
 * The header check is the typed-reference one: bounds, alignment, not a
 * free block.
 */
/* Whether `m` is the address of a live map header. */
static int map_is_map(kqvm_cpu_t* cpu, uint64_t m) {
    kqvm_type_id_t held = 0;
    if (m == 0 || !kqvm_map_types(cpu)) {
        return 0;
    }
    return kqvm_heap_object_type_at(cpu->mem, m, &held) && held == cpu->map_type_header;
}

static int map_read_m(kqvm_cpu_t* cpu, size_t at, uint64_t* out_m, size_t* out_size) {
    kqvm_val_t v = kqvm_native_read_stack(cpu, at, out_size);
    *out_m = v.as.u64;
    return map_is_map(cpu, *out_m);
}

/* The key `v` as the map keys it: an integer by its value, a string by its bytes. */
static int map_key_of(kqvm_cpu_t* cpu, kqvm_val_t v, map_key_t* out_key) {
    if (kqvm_type_is_signed_int(v.tag) || kqvm_type_is_unsigned_int(v.tag)) {
        out_key->is_int = 1;
        out_key->ival = v.as.i64;
        out_key->kind = (uint32_t)v.tag;
        out_key->saddr = 0;
        out_key->bytes = NULL;
        out_key->len = 0;
        out_key->hash = map_hash_int(v.as.i64);
        return 1;
    }
    if (v.tag != KQVM_TYPE_STRING || v.as.u64 == 0) {
        return 0;
    }
    out_key->is_int = 0;
    out_key->ival = 0;
    out_key->kind = KQVM_TYPE_STRING;
    out_key->saddr = v.as.u64;
    out_key->bytes = kqvm_string_bytes(cpu->mem, v.as.u64, &out_key->len);
    if (out_key->bytes == NULL) {
        return 0;
    }
    out_key->hash = map_hash(out_key->bytes, out_key->len);
    return 1;
}

static int map_read_key(kqvm_cpu_t* cpu, size_t at, map_key_t* out_key, size_t* out_size) {
    return map_key_of(cpu, kqvm_native_read_stack(cpu, at, out_size), out_key);
}

/* (m, key) prologue shared by get/get_require/contains/remove. */
typedef struct map_lookup {
    uint64_t m;
    uint64_t entry;           /* the entry holding the key, 0 when it is absent */
    uint32_t slot;            /* its index slot (or where the key would go) */
    size_t delta;
    int result; /* what the native returns when the lookup failed */
} map_lookup_t;

/* 1 when the entry was looked up; 0 otherwise, the native then returning
 * lk->result: 1 when a null map raised NullPointerException, 0 on a fault. */
static int map_lookup(kqvm_cpu_t* cpu, map_lookup_t* lk) {
    size_t d0, d1;
    map_key_t key;
    if (!map_read_m(cpu, 0, &lk->m, &d0)) {
        lk->result = map_bad_handle(cpu, lk->m);
        return 0;
    }
    lk->result = 0;
    if (!map_read_key(cpu, d0, &key, &d1)) {
        return map_fault(cpu);
    }
    lk->delta = d0 + d1;
    int found;
    if (map_find(cpu, lk->m, &key, &lk->entry, &lk->slot, &found) < 0) {
        return map_fault(cpu);
    }
    return 1;
}

/* ---- Natives ------------------------------------------------------------- */

static int kqvm_native_map_create(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t cap_v = kqvm_native_read_stack(cpu, 0, &d0);
    int32_t asked = (int32_t)cap_v.as.i64;
    uint32_t cap = MAP_DEFAULT_CAPACITY;
    while (asked > 0 && cap < (uint32_t)asked * 2u && cap < (1u << 30)) {
        cap *= 2u;                                  /* a power of two, the entries at most half of it */
    }
    if (!kqvm_map_types(cpu)) {
        return map_fault(cpu);
    }
    size_t m = kqvm_cpu_heap_alloc(cpu, cpu->map_type_header, MAP_HEADER_SIZE);
    if (m == 0) {
        return map_fault(cpu);
    }
    memset(cpu->mem->buf + m, 0, MAP_HEADER_SIZE);
    /* The reply, under the type the caller's `resv` gave that slot (`__koloq_map_ptr`,
     * a pointer the collector follows): an ADDRESS slot is opaque to it. */
    size_t reply = (size_t)cpu->r[KQVM_REG_SP].as.u64 + d0;
    kqvm_type_id_t reply_type = (kqvm_type_id_t)((uint16_t)cpu->mem->buf[reply] |
                                               ((uint16_t)cpu->mem->buf[reply + 1] << 8));
    if (reply_type < KQVM_USER_TYPE_ID_START) {
        reply_type = KQVM_TYPE_OBJREF;
    }
    kqvm_native_write_stack(cpu, d0, kqvm_val_address(reply_type, (uint64_t)m));
    /* the header only: the index and the entries come with the first put
     * (map_make_room), at the capacity asked here when it is more than the default */
    map_wr32(cpu, (uint64_t)m + MAP_OFF_CAPACITY, asked > 0 ? (int32_t)cap : 0);
    return 1;
}

static int kqvm_native_map_destroy(kqvm_cpu_t* cpu) {
    size_t d0;
    uint64_t m;
    if (!map_read_m(cpu, 0, &m, &d0)) {
        return map_bad_handle(cpu, m);
    }
    uint64_t entries = map_rd64(cpu, m + MAP_OFF_BUCKETS);
    uint64_t index = map_rd64(cpu, m + MAP_OFF_INDEX);
    if (entries != 0) {
        kqvm_heap_free(cpu->mem, (size_t)entries);
    }
    if (index != 0) {
        kqvm_heap_free(cpu->mem, (size_t)index);
    }
    kqvm_heap_free(cpu->mem, (size_t)m);
    return 1;
}

static int kqvm_native_map_put(kqvm_cpu_t* cpu) {
    size_t d0, d1, d2;
    uint64_t m;
    map_key_t key;
    if (!map_read_m(cpu, 0, &m, &d0)) {
        return map_bad_handle(cpu, m);
    }
    if (!map_read_key(cpu, d0, &key, &d1)) {
        return map_fault(cpu);
    }
    kqvm_val_t value_v = kqvm_native_read_stack(cpu, d0 + d1, &d2);
    size_t delta = d0 + d1 + d2;

    uint64_t entry;
    uint32_t slot;
    int found;
    if (map_find(cpu, m, &key, &entry, &slot, &found) < 0) {
        return map_fault(cpu);
    }
    if (found) {
        map_wr64(cpu, entry + ENTRY_OFF_VALUE, value_v.as.u64);
        map_wr32(cpu, entry + ENTRY_OFF_VAL_KIND, (int32_t)value_v.tag);
        map_barrier(cpu, m);
        kqvm_native_write_stack(cpu, delta, kqvm_val_bool(0));
        return 1;
    }
    /* m/key/value are rooted by their own argument slots across the growth; the
     * slot is looked up again when it moved the entries or rebuilt the index. */
    uint64_t was_entries = map_rd64(cpu, m + MAP_OFF_BUCKETS);
    uint64_t was_index = map_rd64(cpu, m + MAP_OFF_INDEX);
    if (!map_make_room(cpu, m)) {
        return map_fault(cpu);
    }
    if (map_rd64(cpu, m + MAP_OFF_INDEX) != was_index || map_rd64(cpu, m + MAP_OFF_BUCKETS) != was_entries) {
        /* the key's string may have moved too: its bytes are read again */
        if (!key.is_int) {
            size_t unused;
            if (!map_read_key(cpu, d0, &key, &unused)) {
                return map_fault(cpu);
            }
        }
        if (map_find(cpu, m, &key, &entry, &slot, &found) < 0) {
            return map_fault(cpu);
        }
    }
    uint32_t pos = (uint32_t)map_rd32(cpu, m + MAP_OFF_USED);
    uint64_t e = map_entry_at(map_array_elements(cpu, map_rd64(cpu, m + MAP_OFF_BUCKETS)), pos);
    map_wr64(cpu, e + ENTRY_OFF_KEY, key.is_int ? (uint64_t)key.ival : key.saddr);
    map_wr64(cpu, e + ENTRY_OFF_VALUE, value_v.as.u64);
    map_wr32(cpu, e + ENTRY_OFF_KEY_KIND, (int32_t)key.kind);
    map_wr32(cpu, e + ENTRY_OFF_VAL_KIND, (int32_t)value_v.tag);
    map_wr32(cpu, e + ENTRY_OFF_META, (int32_t)(key.hash | KQVM_MAP_META_USED));
    map_index(cpu, m)[slot] = pos + 1u;
    map_wr32(cpu, m + MAP_OFF_USED, (int32_t)(pos + 1u));
    map_wr32(cpu, m + MAP_OFF_SIZE, map_rd32(cpu, m + MAP_OFF_SIZE) + 1);
    map_barrier(cpu, m);
    kqvm_native_write_stack(cpu, delta, kqvm_val_bool(1));
    return 1;
}

/* ---- The map from C (serialize's decoder) ---------------------------------- */

uint64_t kqvm_map_new(kqvm_cpu_t* cpu) {
    if (!kqvm_map_types(cpu)) {
        return 0;
    }
    size_t m = kqvm_cpu_heap_alloc(cpu, cpu->map_type_header, MAP_HEADER_SIZE);
    if (m != 0) {
        memset(cpu->mem->buf + m, 0, MAP_HEADER_SIZE);
    }
    return (uint64_t)m;
}

int kqvm_map_put_value(kqvm_cpu_t* cpu, uint64_t m, kqvm_val_t key_v, kqvm_val_t value_v) {
    map_key_t key;
    if (!map_is_map(cpu, m) || !map_key_of(cpu, key_v, &key)) {
        return 0;
    }
    uint64_t entry;
    uint32_t slot;
    int found;
    if (map_find(cpu, m, &key, &entry, &slot, &found) < 0) {
        return 0;
    }
    if (found) {
        map_wr64(cpu, entry + ENTRY_OFF_VALUE, value_v.as.u64);
        map_wr32(cpu, entry + ENTRY_OFF_VAL_KIND, (int32_t)value_v.tag);
        map_barrier(cpu, m);
        return 1;
    }
    uint64_t was_entries = map_rd64(cpu, m + MAP_OFF_BUCKETS);
    uint64_t was_index = map_rd64(cpu, m + MAP_OFF_INDEX);
    if (!map_make_room(cpu, m)) {
        return 0;
    }
    if (map_rd64(cpu, m + MAP_OFF_INDEX) != was_index || map_rd64(cpu, m + MAP_OFF_BUCKETS) != was_entries) {
        if (!key.is_int && !map_key_of(cpu, key_v, &key)) {
            return 0;
        }
        if (map_find(cpu, m, &key, &entry, &slot, &found) < 0) {
            return 0;
        }
    }
    uint32_t pos = (uint32_t)map_rd32(cpu, m + MAP_OFF_USED);
    uint64_t e = map_entry_at(map_array_elements(cpu, map_rd64(cpu, m + MAP_OFF_BUCKETS)), pos);
    map_wr64(cpu, e + ENTRY_OFF_KEY, key.is_int ? (uint64_t)key.ival : key.saddr);
    map_wr64(cpu, e + ENTRY_OFF_VALUE, value_v.as.u64);
    map_wr32(cpu, e + ENTRY_OFF_KEY_KIND, (int32_t)key.kind);
    map_wr32(cpu, e + ENTRY_OFF_VAL_KIND, (int32_t)value_v.tag);
    map_wr32(cpu, e + ENTRY_OFF_META, (int32_t)(key.hash | KQVM_MAP_META_USED));
    map_index(cpu, m)[slot] = pos + 1u;
    map_wr32(cpu, m + MAP_OFF_USED, (int32_t)(pos + 1u));
    map_wr32(cpu, m + MAP_OFF_SIZE, map_rd32(cpu, m + MAP_OFF_SIZE) + 1);
    map_barrier(cpu, m);
    return 1;
}

static int kqvm_native_map_get(kqvm_cpu_t* cpu) {
    map_lookup_t lk;
    if (!map_lookup(cpu, &lk)) {
        return lk.result;
    }
    /* ADDRESS, deliberately: reached through base/map.kqa's `__koloq_map_get`,
     * whose declared contract is `-> ptr`. */
    uint64_t value = (lk.entry != 0) ? mb_rd64(kqvm_obj_base(cpu->mem, lk.m), lk.entry + ENTRY_OFF_VALUE) : 0;
    kqvm_native_write_stack(cpu, lk.delta, kqvm_val_address(KQVM_TYPE_ADDRESS, value));
    return 1;
}

static int kqvm_native_map_get_require(kqvm_cpu_t* cpu) {
    map_lookup_t lk;
    if (!map_lookup(cpu, &lk)) {
        return lk.result;
    }
    /* Absence is the missing ENTRY, not a zero value (`m[k] = 0` is a value). */
    if (lk.entry == 0) {
        return kqvm_cpu_throw_exception_with_message(cpu, KQVM_OP_CALLN, "koloq_key_not_found_exception",
                                                    "key not found", 13);
    }
    const uint8_t* b = kqvm_obj_base(cpu->mem, lk.m);
    uint64_t value = mb_rd64(b, lk.entry + ENTRY_OFF_VALUE);
    kqvm_type_id_t tag = (kqvm_type_id_t)mb_rd32(b, lk.entry + ENTRY_OFF_VAL_KIND);
    kqvm_native_write_stack(cpu, lk.delta, kqvm_val_address(tag, value));
    return 1;
}

static int kqvm_native_map_contains(kqvm_cpu_t* cpu) {
    map_lookup_t lk;
    if (!map_lookup(cpu, &lk)) {
        return lk.result;
    }
    kqvm_native_write_stack(cpu, lk.delta, kqvm_val_bool(lk.entry != 0));
    return 1;
}

static int kqvm_native_map_remove(kqvm_cpu_t* cpu) {
    map_lookup_t lk;
    if (!map_lookup(cpu, &lk)) {
        return lk.result;
    }
    if (lk.entry == 0) {
        kqvm_native_write_stack(cpu, lk.delta, kqvm_val_bool(0));
        return 1;
    }
    /* the entry emptied in place (keys() keeps the others' order), its index slot
     * marked freed so the probes go on past it; both reclaimed at the next rebuild */
    memset(cpu->mem->buf + lk.entry, 0, ENTRY_SIZE);
    map_index(cpu, lk.m)[lk.slot] = KQVM_MAP_INDEX_FREED;
    map_wr32(cpu, lk.m + MAP_OFF_SIZE, map_rd32(cpu, lk.m + MAP_OFF_SIZE) - 1);
    kqvm_native_write_stack(cpu, lk.delta, kqvm_val_bool(1));
    return 1;
}

static int kqvm_native_map_size(kqvm_cpu_t* cpu) {
    size_t d0;
    uint64_t m;
    if (!map_read_m(cpu, 0, &m, &d0)) {
        return map_bad_handle(cpu, m);
    }
    kqvm_native_write_stack(cpu, d0, kqvm_val_i64(KQVM_TYPE_INT32, (int32_t)mb_rd32(kqvm_obj_base(cpu->mem, m), m + MAP_OFF_SIZE)));
    return 1;
}

static int kqvm_native_map_clear(kqvm_cpu_t* cpu) {
    size_t d0;
    uint64_t m;
    if (!map_read_m(cpu, 0, &m, &d0)) {
        return map_bad_handle(cpu, m);
    }
    map_clear_entries(cpu, m);
    return 1;
}

/* The keys in insertion order: a string key is the entry's own string (shared),
 * an integer key formatted back to the decimal `cast<string>` gives. */
static int kqvm_native_map_keys(kqvm_cpu_t* cpu) {
    size_t d0;
    uint64_t m;
    if (!map_read_m(cpu, 0, &m, &d0)) {
        return map_bad_handle(cpu, m);
    }
    const uint8_t* b = kqvm_obj_base(cpu->mem, m);   /* the map read where it lives */
    int32_t n = (int32_t)mb_rd32(b, m + MAP_OFF_SIZE);
    if (n < 0) {
        n = 0;
    }
    kqvm_val_t arr;
    if (!kqvm_array_create(cpu, cpu->map_type_keys, (uint32_t)n, (uint32_t)n, 1, &arr) || arr.as.u64 == 0) {
        return map_fault(cpu);
    }
    /* Zeroed FIRST, then parked in the reply slot: an integer key's string below
     * allocates, and a collection there must see an array of nil strings that the
     * reply slot keeps alive (the GC-stress sweep found both). */
    memset(cpu->mem->buf + map_array_elements(cpu, arr.as.u64), 0, (size_t)n * 8u);
    kqvm_native_write_stack(cpu, d0, arr);

    uint32_t used = mb_rd32(b, m + MAP_OFF_USED);
    uint32_t k = 0;
    for (uint32_t p = 0; p < used && k < (uint32_t)n; p++) {
        /* re-read each time: an allocation below may collect (it cannot compact here) */
        uint64_t entries = mb_rd64(b, m + MAP_OFF_BUCKETS);
        uint64_t e = map_entry_at(b[entries + KQVM_ARR_OFF_LAYOUT] == KQVM_ARR_LAYOUT_INDIRECT ? mb_rd64(b, entries + KQVM_ARR_OFF_ELEMENTS_PTR) : entries + KQVM_ARR_INLINE_HEADER_SIZE, p);
        if (mb_rd32(b, e + ENTRY_OFF_META) == 0) {
            continue;
        }
        uint32_t kind = mb_rd32(b, e + ENTRY_OFF_KEY_KIND);
        uint64_t key_addr = mb_rd64(b, e + ENTRY_OFF_KEY);
        if (kind != KQVM_TYPE_STRING) {
            char buf[24];
            int len = kqvm_type_is_unsigned_int((kqvm_type_id_t)kind) ? kqvm_format_u64(key_addr, buf)
                                                                    : kqvm_format_i64((int64_t)key_addr, buf);
            key_addr = kqvm_cpu_alloc_string_result(cpu, buf, (size_t)len);
            if (key_addr == 0) {
                return map_fault(cpu);
            }
        }
        uint64_t out_el = map_array_elements(cpu, arr.as.u64);
        map_wr64(cpu, out_el + (uint64_t)k * 8u, key_addr);
        k++;
    }
    return 1;
}

/* ---- The direct path --------------------------------------------------------
 * put, contains, the `m[k]` read and size called with their arguments in the
 * VM's slots (`args[0]` the map, then the key, then the value) and their result
 * given back in `*out`, without the native stack the adapter builds for every
 * other native (the map compare program made 9 M of these calls). The slots are
 * the frame's: the collector marks them and the compactor patches them, so the
 * map and the key are read again from them after an allocation. 1 when the call
 * ran (a thrown exception included: cpu->status says), 0 on a fault. */
int kqvm_map_native_slots(kqvm_cpu_t* cpu, uint32_t native_id, kqvm_slot_t* const* slots, unsigned n, kqvm_val_t* out) {
    uint64_t m = n > 0 ? kqvm_slot_val(slots[0]).as.u64 : 0;
    if (!map_is_map(cpu, m)) {
        return map_bad_handle(cpu, m);
    }
    if (native_id == KQVM_NATIVE_ID_ROOT_MAP_SIZE) {
        *out = kqvm_val_i64(KQVM_TYPE_INT32, (int32_t)mb_rd32(kqvm_obj_base(cpu->mem, m), m + MAP_OFF_SIZE));
        return 1;
    }
    map_key_t key;
    if (n < 2 || !map_key_of(cpu, kqvm_slot_val(slots[1]), &key)) {
        return map_fault(cpu);
    }
    uint64_t entry;
    uint32_t slot;
    int found;
    if (map_find(cpu, m, &key, &entry, &slot, &found) < 0) {
        return map_fault(cpu);
    }
    if (native_id == KQVM_NATIVE_ID_ROOT_MAP_CONTAINS) {
        *out = kqvm_val_bool(found);
        return 1;
    }
    if (native_id == KQVM_NATIVE_ID_ROOT_MAP_GET_REQUIRE) {
        if (!found) {
            return kqvm_cpu_throw_exception_with_message(cpu, KQVM_OP_CALLN, "koloq_key_not_found_exception",
                                                        "key not found", 13);
        }
        const uint8_t* eb = kqvm_obj_base(cpu->mem, m);
        *out = kqvm_val_address((kqvm_type_id_t)mb_rd32(eb, entry + ENTRY_OFF_VAL_KIND), mb_rd64(eb, entry + ENTRY_OFF_VALUE));
        return 1;
    }
    /* put */
    if (n < 3) {
        return map_fault(cpu);
    }
    kqvm_val_t value_v = kqvm_slot_val(slots[2]);
    if (found) {
        map_wr64(cpu, entry + ENTRY_OFF_VALUE, value_v.as.u64);
        map_wr32(cpu, entry + ENTRY_OFF_VAL_KIND, (int32_t)value_v.tag);
        map_barrier(cpu, m);
        *out = kqvm_val_bool(0);
        return 1;
    }
    uint64_t was_entries = map_rd64(cpu, m + MAP_OFF_BUCKETS);
    uint64_t was_index = map_rd64(cpu, m + MAP_OFF_INDEX);
    cpu->alloc_may_compact++;
    int room = map_make_room(cpu, m);
    cpu->alloc_may_compact--;
    if (!room) {
        return map_fault(cpu);
    }
    /* a compaction during the growth moved the map, the key's string, the value: the slots say
     * where they are now */
    m = kqvm_slot_val(slots[0]).as.u64;
    value_v = kqvm_slot_val(slots[2]);
    if (map_rd64(cpu, m + MAP_OFF_INDEX) != was_index || map_rd64(cpu, m + MAP_OFF_BUCKETS) != was_entries) {
        if (!map_key_of(cpu, kqvm_slot_val(slots[1]), &key) || map_find(cpu, m, &key, &entry, &slot, &found) < 0) {
            return map_fault(cpu);
        }
    }
    uint32_t pos = (uint32_t)map_rd32(cpu, m + MAP_OFF_USED);
    uint64_t e = map_entry_at(map_array_elements(cpu, map_rd64(cpu, m + MAP_OFF_BUCKETS)), pos);
    map_wr64(cpu, e + ENTRY_OFF_KEY, key.is_int ? (uint64_t)key.ival : key.saddr);
    map_wr64(cpu, e + ENTRY_OFF_VALUE, value_v.as.u64);
    map_wr32(cpu, e + ENTRY_OFF_KEY_KIND, (int32_t)key.kind);
    map_wr32(cpu, e + ENTRY_OFF_VAL_KIND, (int32_t)value_v.tag);
    map_wr32(cpu, e + ENTRY_OFF_META, (int32_t)(key.hash | KQVM_MAP_META_USED));
    map_index(cpu, m)[slot] = pos + 1u;
    map_wr32(cpu, m + MAP_OFF_USED, (int32_t)(pos + 1u));
    map_wr32(cpu, m + MAP_OFF_SIZE, map_rd32(cpu, m + MAP_OFF_SIZE) + 1);
    map_barrier(cpu, m);
    *out = kqvm_val_bool(1);
    return 1;
}

static int map_compacting(kqvm_cpu_t* cpu, int (*native)(kqvm_cpu_t*)) {
    cpu->alloc_may_compact++;
    int r = native(cpu);
    cpu->alloc_may_compact--;
    return r;
}

int kqvm_native_dispatch_map(kqvm_cpu_t* cpu, uint32_t native_id) {
    switch (native_id) {
        /* create and put may compact on exhaustion (cpu.h, alloc_may_compact):
         * the map, key and value are stack arguments, so pinned; the header
         * create allocates is rooted in its reply slot before the second
         * allocation; everything else is re-read after each allocation. */
        case KQVM_NATIVE_ID_ROOT_MAP_CREATE: return map_compacting(cpu, kqvm_native_map_create);
        case KQVM_NATIVE_ID_ROOT_MAP_DESTROY: return kqvm_native_map_destroy(cpu);
        case KQVM_NATIVE_ID_ROOT_MAP_PUT: return map_compacting(cpu, kqvm_native_map_put);
        case KQVM_NATIVE_ID_ROOT_MAP_GET: return kqvm_native_map_get(cpu);
        case KQVM_NATIVE_ID_ROOT_MAP_CONTAINS: return kqvm_native_map_contains(cpu);
        case KQVM_NATIVE_ID_ROOT_MAP_REMOVE: return kqvm_native_map_remove(cpu);
        case KQVM_NATIVE_ID_ROOT_MAP_SIZE: return kqvm_native_map_size(cpu);
        case KQVM_NATIVE_ID_ROOT_MAP_CLEAR: return kqvm_native_map_clear(cpu);
        case KQVM_NATIVE_ID_ROOT_MAP_KEYS: return kqvm_native_map_keys(cpu);
        case KQVM_NATIVE_ID_ROOT_MAP_GET_REQUIRE: return kqvm_native_map_get_require(cpu);
        default:
            return map_fault(cpu);
    }
}
