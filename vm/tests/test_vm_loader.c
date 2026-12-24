/* test_vm_loader.c -- the .kqx loader (program.h).
 *
 * A small writer builds .kqx files in memory from a description
 * (doc/format/kqx.md and rtti.md); the tests load them with kqvm_load_kqx_bytes
 * and run them on kqvm, and check the refusals: a file of another major
 * version, another ABI identity, a truncated file. `test_vm_loader --write
 * <path>` writes the fib program for bin/kqvm. Exit 0 = PASS.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "kqvm/loader.h"
#include "kqvm/program.h"
#include "kqvm/vm.h"
#include "kqvm/cpu.h"
#include "kqvm/dynlib.h"
#include "kqvm/rtti.h"
#include "kqvm/version.h"
#include "kqvm/compat.h"
#include "kqvm/verify.h"
#include "kqvm/frozen.h"
#include "kqvm/metadata.h"
#include "kqvm/pal.h"

static int failures = 0;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; printf("  FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

/* ---- a byte writer ------------------------------------------------------- */

typedef struct buf {
    uint8_t* data;
    size_t size, cap;
} buf_t;

static void put_bytes(buf_t* b, const void* p, size_t n) {
    if (b->size + n > b->cap) {
        b->cap = (b->size + n) * 2 + 64;
        b->data = (uint8_t*)realloc(b->data, b->cap);
    }
    memcpy(b->data + b->size, p, n);
    b->size += n;
}
static void put_u8(buf_t* b, uint8_t v) { put_bytes(b, &v, 1); }
static void put_u16(buf_t* b, uint16_t v) { uint8_t x[2] = { (uint8_t)v, (uint8_t)(v >> 8) }; put_bytes(b, x, 2); }
static void put_u32(buf_t* b, uint32_t v) { uint8_t x[4] = { (uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24) }; put_bytes(b, x, 4); }
static void put_u64(buf_t* b, uint64_t v) { put_u32(b, (uint32_t)v); put_u32(b, (uint32_t)(v >> 32)); }
static void put_str(buf_t* b, const char* s) { size_t n = strlen(s); put_u32(b, (uint32_t)n); put_bytes(b, s, n); }
static void patch_u32(buf_t* b, size_t at, uint32_t v) { uint8_t x[4] = { (uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24) }; memcpy(b->data + at, x, 4); }

/* ---- the program description -------------------------------------------- */

typedef struct k_desc { kqvm_type_id_t type; int64_t i; double f; } k_desc_t;

typedef struct fn_desc {
    const char* name;
    const uint32_t* code;
    uint32_t count;
    kqvm_type_id_t return_type;
    uint8_t param_count, frame_size;
    const k_desc_t* k;
    uint16_t k_count;
    const kqvm_try_t* tries;     /* start, end, handler, finally_ relative to the function (UINT32_MAX: no finally) */
    uint16_t try_count;
} fn_desc_t;

/* Writes a version 2 executable: the 112-byte header, no DATA, no POOL, TEXT (the
 * functions' words in order), an RTTI section with the names, no types, no
 * globals, the functions table of part 3 and an empty fields table. `abi` is the
 * identity written; `major` the version (2, or 1 to produce a refused file). */
static buf_t write_kqx(const fn_desc_t* fns, unsigned fn_count, unsigned entry, const char* abi, uint8_t major) {
    buf_t b = { NULL, 0, 0 };
    /* header */
    put_bytes(&b, "KQEX", 4);
    put_u8(&b, major); put_u8(&b, 0); put_u8(&b, 0); put_u8(&b, 0);
    size_t h_entry = b.size; put_u32(&b, 0);
    uint32_t header_size = (major == 2) ? 0x70u : 0x50u;
    put_u32(&b, header_size);          /* data_offset */
    put_u32(&b, 0);                    /* data_size */
    put_u32(&b, 0);                    /* bss_size */
    put_u32(&b, header_size);          /* pool_offset */
    put_u32(&b, 0);                    /* pool_size */
    size_t h_text = b.size; put_u32(&b, 0); put_u32(&b, 0);
    size_t h_rtti = b.size; put_u32(&b, 0); put_u32(&b, 0);
    put_u32(&b, 0); put_u32(&b, 0);    /* debug */
    put_u64(&b, 0); put_u64(&b, 0);    /* heap, stack */
    put_u32(&b, 0); put_u32(&b, 0);    /* metadata */
    if (major == 2) {
        char field[32];
        memset(field, 0, sizeof field);
        strncpy(field, abi, sizeof field - 1);
        put_bytes(&b, field, 32);
    }
    /* TEXT */
    size_t text_off = b.size;
    uint32_t* starts = (uint32_t*)calloc(fn_count, sizeof(uint32_t));
    uint32_t w = 0;
    for (unsigned f = 0; f < fn_count; f++) {
        starts[f] = w;
        for (uint32_t i = 0; i < fns[f].count; i++) {
            put_u32(&b, fns[f].code[i]);
        }
        w += fns[f].count;
    }
    patch_u32(&b, h_text, (uint32_t)text_off);
    patch_u32(&b, h_text + 4, (uint32_t)(b.size - text_off));
    patch_u32(&b, h_entry, starts[entry]);
    /* RTTI */
    size_t rtti_off = b.size;
    put_bytes(&b, "RTTI", 4);
    put_u32(&b, 0);                    /* globals */
    put_u32(&b, fn_count);
    put_u32(&b, 0);                    /* pool constants */
    put_u32(&b, fn_count);             /* string pool: the names */
    for (unsigned f = 0; f < fn_count; f++) put_str(&b, fns[f].name);
    put_u32(&b, 0);                    /* type registry: type_count */
    for (unsigned f = 0; f < fn_count; f++) {
        const fn_desc_t* fn = &fns[f];
        put_u32(&b, starts[f]);
        put_u32(&b, starts[f] + fn->count);
        put_u32(&b, f);                /* name_idx */
        put_u32(&b, fn->return_type);
        put_u8(&b, fn->param_count);
        put_u8(&b, fn->frame_size);
        put_u16(&b, 0);                /* flags */
        put_u32(&b, 0);                /* field_base */
        for (unsigned p = 0; p < fn->param_count; p++) {
            put_u32(&b, f); put_u32(&b, KQVM_TYPE_INT64); put_u8(&b, (uint8_t)p);
        }
        put_u32(&b, 0);                /* local_count */
        put_u16(&b, fn->k_count);
        for (unsigned i = 0; i < fn->k_count; i++) {
            put_u32(&b, fn->k[i].type);
            switch (fn->k[i].type) {
                case KQVM_TYPE_INT32: put_u32(&b, (uint32_t)fn->k[i].i); break;
                case KQVM_TYPE_INT64: put_u64(&b, (uint64_t)fn->k[i].i); break;
                case KQVM_TYPE_FLOAT64: { uint64_t u; memcpy(&u, &fn->k[i].f, 8); put_u64(&b, u); break; }
                case KQVM_TYPE_INT8: case KQVM_TYPE_UINT8: case KQVM_TYPE_BOOL: case KQVM_TYPE_CHAR:
                    put_u8(&b, (uint8_t)fn->k[i].i); break;
                default: put_u32(&b, (uint32_t)fn->k[i].i); break;
            }
        }
        put_u16(&b, fn->try_count);    /* tries */
        for (unsigned i = 0; i < fn->try_count; i++) {
            const kqvm_try_t* t = &fn->tries[i];
            put_u32(&b, starts[f] + t->start); put_u32(&b, starts[f] + t->end); put_u32(&b, starts[f] + t->handler);
            put_u32(&b, t->finally_ == UINT32_MAX ? UINT32_MAX : starts[f] + t->finally_); put_u32(&b, t->exc_type);
        }
    }
    put_u32(&b, 0);                    /* fields table */
    patch_u32(&b, h_rtti, (uint32_t)rtti_off);
    patch_u32(&b, h_rtti + 4, (uint32_t)(b.size - rtti_off));
    free(starts);
    return b;
}

/* ---- the programs -------------------------------------------------------- */

/* main(): r2 = 27; r1 = fib(r2); halt r1 */
static const uint32_t fib_main[] = {
    KQVM_ASBX(KQVM_OP_LOADI, 2, 27),
    KQVM_ABX(KQVM_OP_CALLK, 1, 1),
    KQVM_ABC(KQVM_OP_HALT, 1, 0, 0),
};
static const uint32_t fib_fn[] = {
    KQVM_ABC(KQVM_OP_JGEIK, 0, 2, 1),
    KQVM_ABC(KQVM_OP_RET, 0, 0, 0),
    KQVM_ABC(KQVM_OP_ADDLK, 3, 0, -1),
    KQVM_ABX(KQVM_OP_CALLK, 2, 1),
    KQVM_ABC(KQVM_OP_ADDLK, 5, 0, -2),
    KQVM_ABX(KQVM_OP_CALLK, 4, 1),
    KQVM_ABC(KQVM_OP_ADDL, 0, 2, 4),
    KQVM_ABC(KQVM_OP_RET, 0, 0, 0),
};
static const fn_desc_t fib_fns[] = {
    { "main", fib_main, 3, KQVM_TYPE_INT64, 0, 3, NULL, 0, NULL, 0 },
    { "fib", fib_fn, 8, KQVM_TYPE_INT64, 1, 6, NULL, 0, NULL, 0 },
};

/* K[]: r0 = K[0] (100000, beyond loadi's 16 bits); r1 = K[1] (2.5); r1 = r1 * r1;
 * r2 = K[2] (int32 -7); r3 = K[3] (a char, ONE byte: the entry after it must still be
 * read at its place); r4 = K[4] (int32 0x12345678); halt r0 */
static const k_desc_t k_consts[] = {
    { KQVM_TYPE_INT64, 100000, 0 },
    { KQVM_TYPE_FLOAT64, 0, 2.5 },
    { KQVM_TYPE_INT32, -7, 0 },
    { KQVM_TYPE_CHAR, 200, 0 },
    { KQVM_TYPE_INT32, 0x12345678, 0 },
};
static const uint32_t k_main[] = {
    KQVM_ABX(KQVM_OP_LOADK, 0, 0),
    KQVM_ABX(KQVM_OP_LOADK, 1, 1),
    KQVM_ABC(KQVM_OP_MULF, 1, 1, 1),
    KQVM_ABX(KQVM_OP_LOADK, 2, 2),
    KQVM_ABX(KQVM_OP_LOADK, 3, 3),
    KQVM_ABX(KQVM_OP_LOADK, 4, 4),
    KQVM_ABC(KQVM_OP_HALT, 0, 0, 0),
};
static const fn_desc_t k_fns[] = { { "main", k_main, 7, KQVM_TYPE_INT64, 0, 5, k_consts, 5, NULL, 0 } };

/* Loads `b`, runs it, returns the status; `*vm` keeps the entry window. */
static kqvm_load_status_t load_and_run(const buf_t* b, kqvm_program_t* program, kqvm_cpu_t* cpu, kqvm_vm_t* vm,
                                      kqvm_status_t* run_status) {
    kqvm_load_status_t st = kqvm_load_kqx_bytes(program, b->data, b->size, 1u << 20, 1u << 20);
    if (st != KQVM_LOAD_OK) {
        return st;
    }
    kqvm_cpu_init(cpu, &program->mem, &program->rtti);
    if (!kqvm_vm_init(vm, cpu, &program->prog)) {
        *run_status = KQVM_STATUS_FAULTED;
        return st;
    }
    *run_status = kqvm_vm_run(vm, 0);
    return st;
}


/* ---- a dynamic library (dynlib.h, doc/format/kqd.md) ------------------------
 * lib_make(v) -> int64 { o = new Lib; o.x = v; return o.x + o.x }, Lib { x : int64 }
 * with the library's local type id LIB_LOCAL for Lib: the loader imports the class
 * into the program's table and remaps the K[] type operand (a KPOOL relocation),
 * the fields table and the return types. */
#define LIB_LOCAL 0x100u
static const uint32_t lib_make[] = {
    KQVM_ABX(KQVM_OP_NEWOBJ, 1, 0),           /* 0 o = new Lib (K[0]) */
    KQVM_ABC(KQVM_OP_SETF, 1, 0, 0),          /* 1 o.x = v */
    KQVM_ABC(KQVM_OP_GETF, 2, 1, 0),          /* 2 */
    KQVM_ABC(KQVM_OP_ADDL, 2, 2, 2),          /* 3 */
    KQVM_ABC(KQVM_OP_RET, 2, 0, 0),           /* 4 */
};
/* `compat`: a compatibility section of `compat_size` bytes, placed after the string pool and named
 * by a header of 144 bytes (NULL: the header of 136 bytes, without one); `blocks`: tagged blocks
 * appended to the RTTI section. */
static buf_t write_kqd_with(const char* abi, uint8_t major, const uint32_t* code, const uint8_t* compat, size_t compat_size,
                            const uint8_t* blocks, size_t blocks_size) {
    buf_t text = { NULL, 0, 0 }, rtti = { NULL, 0, 0 }, strs = { NULL, 0, 0 }, exps = { NULL, 0, 0 }, rel = { NULL, 0, 0 }, deps = { NULL, 0, 0 };
    for (unsigned i = 0; i < 5; i++) put_u32(&text, code[i]);
    /* RTTI: strings "Lib" 0, "x" 1, "lib_make" 2; one class; the functions table; the fields table */
    put_bytes(&rtti, "RTTI", 4);
    put_u32(&rtti, 0); put_u32(&rtti, 1); put_u32(&rtti, 0);
    put_u32(&rtti, 3); put_str(&rtti, "Lib"); put_str(&rtti, "x"); put_str(&rtti, "lib_make");
    put_u32(&rtti, 1);                                   /* type registry: one CLASS */
    put_u8(&rtti, 8); put_u32(&rtti, LIB_LOCAL); put_u32(&rtti, 0);
    put_u32(&rtti, 1); put_u32(&rtti, 1); put_u32(&rtti, KQVM_TYPE_INT64); put_u32(&rtti, 0);   /* field x : int64 */
    put_u32(&rtti, 0);                                   /* methods */
    put_u32(&rtti, 0);                                   /* parents */
    put_u32(&rtti, 0); put_u32(&rtti, 5); put_u32(&rtti, 2); put_u32(&rtti, KQVM_TYPE_INT64);   /* lib_make */
    put_u8(&rtti, 1); put_u8(&rtti, 3); put_u16(&rtti, 0); put_u32(&rtti, 0);                    /* flags, field_base */
    put_u32(&rtti, 2); put_u32(&rtti, KQVM_TYPE_INT64); put_u8(&rtti, 0);                        /* the parameter */
    put_u32(&rtti, 0);                                   /* locals */
    put_u16(&rtti, 1); put_u32(&rtti, KQVM_TYPE_UINT32); put_u32(&rtti, LIB_LOCAL);              /* K[0]: the type */
    put_u16(&rtti, 0);                                   /* tries */
    put_u32(&rtti, 1); put_u32(&rtti, LIB_LOCAL); put_u32(&rtti, 1); put_u32(&rtti, 8); put_u32(&rtti, KQVM_TYPE_INT64); /* fields */
    if (blocks_size > 0) put_bytes(&rtti, blocks, blocks_size);
    /* the library's string pool: 0 "lib_make", 1 the ABI identity */
    put_u32(&strs, 2); put_str(&strs, "lib_make"); put_str(&strs, abi);
    /* exports: lib_make, a PUBLIC function, index 0 */
    put_u32(&exps, 0); put_u8(&exps, KQVM_DYNSYM_FUNCTION); put_u8(&exps, KQVM_DYNVIS_PUBLIC); put_u16(&exps, 0);
    put_u32(&exps, 0); put_u32(&exps, 1); put_u32(&exps, 0);
    /* relocations: K[0] of function 0 is a type id */
    put_u32(&rel, 1);
    put_u8(&rel, KQVM_DYNRELOC_TYPE_ID); put_u8(&rel, KQVM_DYNSECT_KPOOL); put_u16(&rel, 0);
    put_u32(&rel, 0); put_u32(&rel, 0); put_u32(&rel, 0);
    put_u32(&deps, 0);
    const uint32_t H = compat != NULL ? 144u : 136u;
    uint32_t off = H;
    uint32_t exp_off = off; off += (uint32_t)exps.size;
    uint32_t rel_off = off; off += (uint32_t)rel.size;
    uint32_t dep_off = off; off += (uint32_t)deps.size;
    uint32_t text_off = off; off += (uint32_t)text.size;
    uint32_t rtti_off = off; off += (uint32_t)rtti.size;
    uint32_t str_off = off;
    uint32_t compat_off = str_off + (uint32_t)strs.size;
    buf_t f = { NULL, 0, 0 };
    put_bytes(&f, "KQDL", 4);
    put_u8(&f, major); put_u8(&f, 0); put_u8(&f, 0); put_u8(&f, 0);
    put_u32(&f, 1); put_u32(&f, exp_off); put_u32(&f, (uint32_t)exps.size);
    put_u32(&f, 0); put_u32(&f, 0); put_u32(&f, 0);                          /* imports */
    put_u32(&f, rel_off); put_u32(&f, (uint32_t)rel.size);
    put_u32(&f, dep_off); put_u32(&f, (uint32_t)deps.size);
    put_u32(&f, 0); put_u32(&f, 0); put_u32(&f, 0); put_u32(&f, 0);          /* GOT, PLT */
    put_u32(&f, 0); put_u32(&f, 0); put_u32(&f, 0);                          /* DATA, BSS */
    put_u32(&f, 0); put_u32(&f, 0);                                          /* POOL */
    put_u32(&f, text_off); put_u32(&f, (uint32_t)text.size);
    put_u32(&f, rtti_off); put_u32(&f, (uint32_t)rtti.size);
    put_u32(&f, str_off); put_u32(&f, (uint32_t)strs.size);
    put_u32(&f, 0); put_u32(&f, 0); put_u32(&f, 0); put_u32(&f, 0);          /* debug, metadata */
    put_u32(&f, 0); put_u32(&f, 0);                                          /* init, fini */
    put_u32(&f, 1);                                                          /* abi_idx (version 2) */
    if (compat != NULL) { put_u32(&f, compat_off); put_u32(&f, (uint32_t)compat_size); }
    while (f.size < H) put_u8(&f, 0);
    put_bytes(&f, exps.data, exps.size); put_bytes(&f, rel.data, rel.size); put_bytes(&f, deps.data, deps.size);
    put_bytes(&f, text.data, text.size); put_bytes(&f, rtti.data, rtti.size); put_bytes(&f, strs.data, strs.size);
    if (compat != NULL) put_bytes(&f, compat, compat_size);
    free(text.data); free(rtti.data); free(strs.data); free(exps.data); free(rel.data); free(deps.data);
    return f;
}

static buf_t write_kqd(const char* abi, uint8_t major, const uint32_t* code) {
    return write_kqd_with(abi, major, code, NULL, 0, NULL, 0);
}

/* main: r2 = 21; r3 = K[0] (lib_make's reference); r1 = r3(21); halt r1 -> 42 */
static kqvm_slot_t lib_k[1];
static const uint32_t lib_main[] = {
    KQVM_ASBX(KQVM_OP_LOADI, 2, 21),
    KQVM_ABX(KQVM_OP_LOADK, 3, 0),
    KQVM_ABC(KQVM_OP_CALLR, 1, 3, 0),
    KQVM_ABC(KQVM_OP_HALT, 1, 0, 0),
};
static const kqvm_fn_t lib_main_fns[] = { { lib_main, 0, 4, 0, KQVM_TYPE_INT64, 0, 4, 0, 0, lib_k, 1, NULL, 0, NULL, 0, NULL, 0 } };

static void test_kqd(const char* abi) {
    static uint8_t region[65536];
    kqvm_rtti_table_t prtti;
    CHECK(kqvm_rtti_init(&prtti, 16), "program rtti");
    kqvm_rtti_freeze(&prtti);
    kqvm_dynlib_registry_t reg;
    kqvm_dynlib_registry_init(&reg, region, 4096, sizeof region);
    kqvm_dynlib_registry_attach_program(&reg, &prtti);
    kqvm_dynlib_load_hook = kqvm_dynlib_load_program;

    buf_t bad = write_kqd("9.9.9-other", 2, lib_make);
    kqvm_dynlib_t* lib = NULL;
    kqvm_dynlib_status_t ds = kqvm_dynlib_load_bytes(&reg, "bad", "/x/bad.kqd", bad.data, bad.size, &lib);
    CHECK(ds == KQVM_DYNLIB_ERR_BAD_ABI && strstr(reg.error_detail, "9.9.9-other") != NULL, "other abi: %d '%s'", (int)ds, reg.error_detail);
    free(bad.data);

    /* a library whose code the verifier refuses: an unknown opcode where `getf` was */
    uint32_t broken[5];
    memcpy(broken, lib_make, sizeof broken);
    broken[2] = 0x0000000Au;
    buf_t refused = write_kqd(abi, 2, broken);
    ds = kqvm_dynlib_load_bytes(&reg, "broken", "/x/broken.kqd", refused.data, refused.size, &lib);
    CHECK(ds == KQVM_DYNLIB_ERR_BAD_CODE && strstr(reg.error_detail, "V-O1") != NULL && strstr(reg.error_detail, "lib_make") != NULL,
          "refused code: %d '%s'", (int)ds, reg.error_detail);
    CHECK(kqvm_dynlib_by_name(&reg, "broken") == NULL, "a refused library is not registered");
    free(refused.data);

    buf_t b = write_kqd(abi, 2, lib_make);
    ds = kqvm_dynlib_load_bytes(&reg, "lib", "/x/lib.kqd", b.data, b.size, &lib);
    CHECK(ds == KQVM_DYNLIB_OK, "load: %d (%s) '%s'", (int)ds, kqvm_dynlib_status_name(ds), reg.error_detail);
    if (ds == KQVM_DYNLIB_OK) {
        CHECK(lib->prog != NULL && lib->prog->prog.fn_count == 1 && lib->prog->prog.id == lib->id && lib->id == 3, "a version 2 library: its module id is its handle (3: the two refused loads took 1 and 2), one function");
        kqvm_type_id_t mapped = kqvm_dynlib_map_type(lib, (kqvm_type_id_t)LIB_LOCAL);
        const kqvm_type_desc_t* d = kqvm_rtti_get(&prtti, mapped);
        CHECK(mapped >= KQVM_USER_TYPE_ID_START && d != NULL && d->kind == KQVM_TDK_CLASS && d->field_count == 1, "Lib imported as %u", mapped);
        CHECK(lib->prog->fns[0].k[0].v.u == mapped, "K[0] remapped: %llu", (unsigned long long)lib->prog->fns[0].k[0].v.u);
        CHECK(lib->prog->fields[0].owner_type == mapped && lib->prog->fields[0].offset == 8, "the fields table remapped");
        CHECK(kqvm_rtti_class_size(&prtti, mapped) == 16, "Lib's size in the program's table: %u", kqvm_rtti_class_size(&prtti, mapped));
        uint64_t addr = 0;
        CHECK(kqvm_dynlib_resolve_symbol(&reg, "lib_make", NULL, &addr, NULL, NULL) && addr == KQVM_FNREF(lib->id, 0), "lib_make resolves to 0x%llx", (unsigned long long)addr);

        kqvm_mem_t mem;
        kqvm_cpu_t cpu;
        CHECK(kqvm_mem_init(&mem, 1u << 20, 64u << 10), "mem");
        kqvm_cpu_init(&cpu, &mem, &prtti);
        cpu.dynlibs = &reg;
        lib_k[0].tag = KQVM_TYPE_ADDRESS; lib_k[0].v.u = addr;
        kqvm_prog_t prog;
        memset(&prog, 0, sizeof prog);
        prog.fns = lib_main_fns; prog.fn_count = 1; prog.entry = 0; prog.rtti = &prtti; prog.dynlibs = &reg;
        kqvm_vm_t vm;
        CHECK(kqvm_vm_init(&vm, &cpu, &prog), "vm");
        CHECK(kqvm_vm_resolve_fnref(&vm, addr) == &lib->prog->fns[0], "the reference resolves through the registry");
        kqvm_status_t st = kqvm_vm_run(&vm, 0);
        CHECK(st == KQVM_STATUS_HALTED && cpu.halt_code == 42, "lib_make(21) through callr: status %d halt %d", (int)st, cpu.halt_code);
        kqvm_vm_free(&vm);
        kqvm_mem_destroy(&mem);
    }
    free(b.data);
    kqvm_dynlib_registry_destroy(&reg);
    kqvm_rtti_destroy(&prtti);
}

/* ---- the load-time verifier (verify.h) ---------------------------------- */

/* Loads a one-function program and gives the status; a program that loads is run and its
 * halt code checked against `halt` (when `halt` >= 0). */
static kqvm_load_status_t verify_case_k(const char* what, const uint32_t* code, uint32_t count, uint8_t frame,
                                       const k_desc_t* k, uint16_t k_count, const kqvm_try_t* tries, uint16_t try_count,
                                       const char* abi, int halt) {
    fn_desc_t fns[1] = { { "main", code, count, KQVM_TYPE_INT64, 0, frame, k, k_count, tries, try_count } };
    buf_t b = write_kqx(fns, 1, 0, abi, 2);
    kqvm_program_t program;
    kqvm_cpu_t cpu;
    kqvm_vm_t vm;
    kqvm_status_t run = KQVM_STATUS_RUNNING;
    kqvm_load_status_t st = load_and_run(&b, &program, &cpu, &vm, &run);
    if (st == KQVM_LOAD_OK) {
        if (halt >= 0) {
            CHECK(run == KQVM_STATUS_HALTED && cpu.halt_code == halt, "%s: status %d halt %d", what, (int)run, cpu.halt_code);
        }
        kqvm_vm_free(&vm);
        kqvm_program_destroy(&program);
    }
    free(b.data);
    return st;
}

static kqvm_load_status_t verify_case(const char* what, const uint32_t* code, uint32_t count, uint8_t frame,
                                     const kqvm_try_t* tries, uint16_t try_count, const char* abi, int halt) {
    return verify_case_k(what, code, count, frame, NULL, 0, tries, try_count, abi, halt);
}

/* The program's type table, which loaded libraries share: the most (2^20 entries) by default;
 * else the capacity `kqvm --type-table` asks, 4096 at the least and the most at the most. */
static void test_type_table_capacity(const char* abi) {
    CHECK(kqvm_dynlib_type_table() == KQVM_DYNLIB_PROGRAM_TYPE_TABLE, "default type table %zu, expected %u",
          kqvm_dynlib_type_table(), (unsigned)KQVM_DYNLIB_PROGRAM_TYPE_TABLE);
    static const uint32_t halt[] = { KQVM_ASBX(KQVM_OP_LOADI, 0, 3), KQVM_ABC(KQVM_OP_HALT, 0, 0, 0) };
    fn_desc_t fns[1] = { { "main", halt, 2, KQVM_TYPE_INT64, 0, 1, NULL, 0, NULL, 0 } };
    static const struct { size_t asked, got; } cases[] = {
        { 0, 4096 }, { 100, 4096 }, { 20000, 20000 }, { KQVM_DYNLIB_MAX_TYPE_TABLE, KQVM_DYNLIB_MAX_TYPE_TABLE },
        { 1000000, 1000000 }, { 4000000, KQVM_DYNLIB_MAX_TYPE_TABLE },
    };
    for (size_t c = 0; c < sizeof cases / sizeof cases[0]; c++) {
        kqvm_dynlib_set_type_table(cases[c].asked);
        buf_t b = write_kqx(fns, 1, 0, abi, 2);
        kqvm_program_t program;
        kqvm_cpu_t cpu;
        kqvm_vm_t vm;
        kqvm_status_t run = KQVM_STATUS_RUNNING;
        kqvm_load_status_t st = load_and_run(&b, &program, &cpu, &vm, &run);
        CHECK(st == KQVM_LOAD_OK && run == KQVM_STATUS_HALTED && cpu.halt_code == 3, "type table %zu: load %d run %d", cases[c].asked, (int)st, (int)run);
        if (st == KQVM_LOAD_OK) {
            CHECK(program.rtti.capacity == cases[c].got, "type table %zu: capacity %zu, expected %zu", cases[c].asked, program.rtti.capacity, cases[c].got);
            kqvm_vm_free(&vm);
            kqvm_program_destroy(&program);
        }
        free(b.data);
    }
    kqvm_dynlib_set_type_table(KQVM_DYNLIB_PROGRAM_TYPE_TABLE);
}

static void test_verifier(const char* abi) {
    /* accepted: dead code after a halt, not held to the rules -- except that its jumps land in
     * the function (G1) */
    static const uint32_t dead[] = {
        KQVM_ASBX(KQVM_OP_LOADI, 0, 7), KQVM_ABC(KQVM_OP_HALT, 0, 0, 0), KQVM_ASBX(KQVM_OP_JMP, 0, -3),
    };
    CHECK(verify_case("dead code", dead, 3, 1, NULL, 0, abi, 7) == KQVM_LOAD_OK, "dead code: refused");
    /* refused (G1): a dead jump to the function's end -- what a compiler may leave after each
     * `ret` of an if/else chain */
    static const uint32_t dead_end[] = {
        KQVM_ASBX(KQVM_OP_LOADI, 0, 7), KQVM_ABC(KQVM_OP_HALT, 0, 0, 0), KQVM_ASBX(KQVM_OP_JMP, 0, 0),
    };
    CHECK(verify_case("G1", dead_end, 3, 1, NULL, 0, abi, -1) == KQVM_LOAD_ERR_BAD_CODE, "G1: a dead jump to the function's end loaded");

    /* accepted: a finally entered from the table ends at its finally_end (it raises again),
     * so the pc does not run past the end there */
    static const uint32_t fin[] = {
        KQVM_ABX(KQVM_OP_TRY, 0, 0), KQVM_ASBX(KQVM_OP_LOADI, 0, 5), KQVM_ABC(KQVM_OP_HALT, 0, 0, 0),
        KQVM_ABX(KQVM_OP_FINALLY, 0, 0), KQVM_ABC(KQVM_OP_FINALLYEND, 0, 0, 0),
    };
    static const kqvm_try_t fin_try[] = { { 1, 3, 3, 3, KQVM_TYPE_NONE } };
    CHECK(verify_case("finally", fin, 5, 1, fin_try, 1, abi, 5) == KQVM_LOAD_OK, "finally from the table: refused");

    /* accepted: a try of two clauses sharing one finally, which names the first clause (13_exceptions) */
    static const kqvm_try_t fin2_try[] = { { 1, 3, 3, 3, KQVM_TYPE_NONE }, { 1, 3, 3, 3, KQVM_TYPE_NONE } };
    CHECK(verify_case("two clauses", fin, 5, 1, fin2_try, 2, abi, 5) == KQVM_LOAD_OK, "a finally shared by two clauses: refused");

    /* refused, one rule each */
    static const uint32_t o1[] = { 0x0000000Au, KQVM_ABC(KQVM_OP_HALT, 0, 0, 0) };
    CHECK(verify_case("V-O1", o1, 2, 1, NULL, 0, abi, -1) == KQVM_LOAD_ERR_BAD_CODE, "V-O1: an unknown opcode loaded");
    static const uint32_t o1b[] = { KQVM_ASBX(KQVM_OP_LOADI, 0, 1), KQVM_ABX(KQVM_OP_CALLN, 0, 1) };
    CHECK(verify_case("V-O1 cut", o1b, 2, 2, NULL, 0, abi, -1) == KQVM_LOAD_ERR_BAD_CODE, "V-O1: an instruction cut by the end loaded");
    static const uint32_t o2[] = { KQVM_ASBX(KQVM_OP_LOADI, 0, 1) };
    CHECK(verify_case("V-O2", o2, 1, 1, NULL, 0, abi, -1) == KQVM_LOAD_ERR_BAD_CODE, "V-O2: running past the end loaded");
    static const uint32_t s1[] = { KQVM_ABC(KQVM_OP_MOVE, 5, 0, 0), KQVM_ABC(KQVM_OP_HALT, 0, 0, 0) };
    CHECK(verify_case("V-S1", s1, 2, 2, NULL, 0, abi, -1) == KQVM_LOAD_ERR_BAD_CODE, "V-S1: a slot past the frame loaded");
    static const uint32_t s2[] = { KQVM_ABX(KQVM_OP_CALLN, 0, 1), 5u << 8, KQVM_ABC(KQVM_OP_HALT, 0, 0, 0) };
    CHECK(verify_case("V-S2", s2, 3, 2, NULL, 0, abi, -1) == KQVM_LOAD_ERR_BAD_CODE, "V-S2: a native's window past the frame loaded");
    static const uint32_t j1[] = { KQVM_ASBX(KQVM_OP_JZ, 0, 100), KQVM_ABC(KQVM_OP_HALT, 0, 0, 0) };
    CHECK(verify_case("V-J1", j1, 2, 1, NULL, 0, abi, -1) == KQVM_LOAD_ERR_BAD_CODE, "V-J1: a jump out of the function loaded");
    static const uint32_t j1b[] = { KQVM_ASBX(KQVM_OP_JMP, 0, 1), KQVM_ABX(KQVM_OP_CALLN, 0, 1), 1u << 8, KQVM_ABC(KQVM_OP_HALT, 0, 0, 0) };
    CHECK(verify_case("V-J1 middle", j1b, 4, 3, NULL, 0, abi, -1) == KQVM_LOAD_ERR_BAD_CODE, "V-J1: a jump into an instruction loaded");
    /* a native this VM has not: refused at load, not at the call (V-N1) */
    static const uint32_t n1[] = { KQVM_ABX(KQVM_OP_CALLN, 0, 0x7FFF), 0u << 8, KQVM_ABC(KQVM_OP_HALT, 0, 0, 0) };
    CHECK(verify_case("V-N1", n1, 3, 1, NULL, 0, abi, -1) == KQVM_LOAD_ERR_BAD_CODE, "V-N1: a call to a native the VM does not have loaded");
    CHECK(kqvm_native_known(0x0001u) && !kqvm_native_known(0x7FFFu) && !kqvm_native_known(0x0000u), "the native ids: math_sqrt not known, or 0x7FFF known");
    static const uint32_t k1[] = { KQVM_ABX(KQVM_OP_LOADK, 0, 3), KQVM_ABC(KQVM_OP_HALT, 0, 0, 0) };
    CHECK(verify_case("V-K1", k1, 2, 1, NULL, 0, abi, -1) == KQVM_LOAD_ERR_BAD_CODE, "V-K1: a constant index past K[] loaded");
    /* a wide form: its constant index in the extension word, checked as the short form's B */
    static const uint32_t k1x[] = { KQVM_ABC(KQVM_OP_NEWARRX, 0, 0, 0), 300u << 8, KQVM_ABC(KQVM_OP_HALT, 0, 0, 0) };
    CHECK(verify_case("V-K1 wide", k1x, 3, 1, NULL, 0, abi, -1) == KQVM_LOAD_ERR_BAD_CODE, "V-K1: a wide form's constant index past K[] loaded");
    static const uint32_t k1cut[] = { KQVM_ABC(KQVM_OP_HALT, 0, 0, 0), KQVM_ABC(KQVM_OP_ACALLX, 0, 0, 0) };
    CHECK(verify_case("wide form cut", k1cut, 2, 1, NULL, 0, abi, -1) == KQVM_LOAD_ERR_BAD_CODE, "a wide form without its extension word loaded");
    /* a type a file may name, and the VM's own: a cast to int64 runs; a cast to the transfer
     * tag (a C pointer the receiver of a message frees), a map value made an interior address
     * and a narrow to an object a native holds are refused (V-K2) */
    static const uint32_t k2_ok[] = { KQVM_ASBX(KQVM_OP_LOADI, 0, 5), KQVM_ABX(KQVM_OP_CAST, 0, 0), KQVM_ABC(KQVM_OP_HALT, 0, 0, 0) };
    static const k_desc_t k2_int64[] = { { KQVM_TYPE_INT32, KQVM_TYPE_INT64, 0 } };
    CHECK(verify_case_k("cast to int64", k2_ok, 3, 1, k2_int64, 1, NULL, 0, abi, 5) == KQVM_LOAD_OK, "a cast to int64: refused");
    static const k_desc_t k2_transfer[] = { { KQVM_TYPE_UINT32, (int64_t)KQVM_TYPE_TRANSFER, 0 } };
    CHECK(verify_case_k("V-K2 cast", k2_ok, 3, 1, k2_transfer, 1, NULL, 0, abi, -1) == KQVM_LOAD_ERR_BAD_CODE, "V-K2: a cast to the transfer tag loaded");
    static const uint32_t k2_mget[] = { KQVM_ABC(KQVM_OP_MGET, 0, 0, 0), 0u << 8, KQVM_ABC(KQVM_OP_HALT, 0, 0, 0) };
    static const k_desc_t k2_interior[] = { { KQVM_TYPE_INT32, KQVM_TYPE_INTERIOR, 0 } };
    CHECK(verify_case_k("V-K2 map_get", k2_mget, 3, 1, k2_interior, 1, NULL, 0, abi, -1) == KQVM_LOAD_ERR_BAD_CODE, "V-K2: a map value made an interior address loaded");
    static const uint32_t k2_narrow[] = { KQVM_ABC(KQVM_OP_NARROW, 0, 0, KQVM_TYPE_OBJREF), KQVM_ABC(KQVM_OP_HALT, 0, 0, 0) };
    CHECK(verify_case("V-K2 narrow", k2_narrow, 2, 1, NULL, 0, abi, -1) == KQVM_LOAD_ERR_BAD_CODE, "V-K2: a narrow to a held object loaded");
    /* a constant whose type is the VM's own is refused as it is read */
    static const uint32_t kt[] = { KQVM_ABX(KQVM_OP_LOADK, 0, 0), KQVM_ABC(KQVM_OP_HALT, 0, 0, 0) };
    static const k_desc_t kt_transfer[] = { { KQVM_TYPE_TRANSFER, 0x41424344, 0 } };
    CHECK(verify_case_k("transfer constant", kt, 2, 1, kt_transfer, 1, NULL, 0, abi, -1) != KQVM_LOAD_OK, "a constant tagged as a transfer loaded");
    static const uint32_t i1[] = { KQVM_ABX(KQVM_OP_CALLK, 0, 9), KQVM_ABC(KQVM_OP_HALT, 0, 0, 0) };
    CHECK(verify_case("V-I1 function", i1, 2, 1, NULL, 0, abi, -1) == KQVM_LOAD_ERR_BAD_CODE, "V-I1: a function index past the table loaded");
    static const uint32_t i1g[] = { KQVM_ABX(KQVM_OP_LOADG, 0, 0), KQVM_ABC(KQVM_OP_HALT, 0, 0, 0) };
    CHECK(verify_case("V-I1 global", i1g, 2, 1, NULL, 0, abi, -1) == KQVM_LOAD_ERR_BAD_CODE, "V-I1: a global of a program without globals loaded");
    static const uint32_t t1[] = { KQVM_ABX(KQVM_OP_TRY, 0, 0), KQVM_ASBX(KQVM_OP_LOADI, 0, 5), KQVM_ABC(KQVM_OP_HALT, 0, 0, 0) };
    static const kqvm_try_t t1_try[] = { { 1, 2, 2, 2, KQVM_TYPE_NONE } };   /* its finally is a halt, not `finally 0` */
    CHECK(verify_case("V-T1", t1, 3, 1, t1_try, 1, abi, -1) == KQVM_LOAD_ERR_BAD_CODE, "V-T1: a finally that does not start with `finally T` loaded");
    static const kqvm_try_t t1b_try[] = { { 1, 2, 7, UINT32_MAX, 0 } };     /* its handler past the function */
    CHECK(verify_case("V-T1 handler", t1, 3, 1, t1b_try, 1, abi, -1) == KQVM_LOAD_ERR_BAD_CODE, "V-T1: a handler outside the function loaded");
}

/* A module large enough to be verified by several threads, each taking a part of its functions:
 * the violations of later parts are counted, and the one given first is the first function's,
 * as one pass in order gives it -- whatever part found it, and whichever thread ends first. */
static void test_verifier_in_parts(void) {
    enum { FNS = 64, WORDS = 4096 };
    static const uint32_t bad_fns[] = { 50, 20, 63 };     /* in different parts, the first not first in the table */
    uint32_t* code = (uint32_t*)calloc((size_t)FNS * WORDS, sizeof(uint32_t));
    kqvm_fn_t* fns = (kqvm_fn_t*)calloc(FNS, sizeof(kqvm_fn_t));
    CHECK(code != NULL && fns != NULL, "out of memory");
    if (code == NULL || fns == NULL) {
        free(code);
        free(fns);
        return;
    }
    for (uint32_t f = 0; f < FNS; f++) {
        uint32_t* w = code + (size_t)f * WORDS;
        for (uint32_t i = 0; i + 1 < WORDS; i++) w[i] = KQVM_ABC(KQVM_OP_NOP, 0, 0, 0);
        w[WORDS - 1] = KQVM_ABC(KQVM_OP_HALT, 0, 0, 0);
        fns[f].code = w;
        fns[f].start = f * WORDS;
        fns[f].count = WORDS;
        fns[f].frame_size = 1;
    }
    for (size_t i = 0; i < sizeof bad_fns / sizeof bad_fns[0]; i++) {
        code[(size_t)bad_fns[i] * WORDS + 7] = 0x0000000Au;    /* an unknown opcode (V-O1) */
    }
    kqvm_prog_t mod;
    memset(&mod, 0, sizeof mod);
    mod.fns = fns;
    mod.fn_count = FNS;
    char why[600];
    why[0] = '\0';
    CHECK(!kqvm_verify_load(&mod, 0, 0, "the program", why, sizeof why), "a module with three violations loaded");
    CHECK(strcmp(why, "error[KQVM-E101]: the program: function 20 (?), word 7: V-O1 opcode 0x0a unknown (and 2 more)") == 0,
          "the first violation of a module verified in parts: '%s'", why);
    kqvm_verify_report_t rep;
    memset(&rep, 0, sizeof rep);
    CHECK(kqvm_verify_module(&mod, 0, 0, "the program", &rep, 0) == 3 && rep.functions == FNS &&
          rep.words == (uint64_t)FNS * WORDS && rep.counts[KQVM_V_O1] == 3,
          "the counts of a module verified in parts: %u functions, %llu words, %llu V-O1", (unsigned)rep.functions,
          (unsigned long long)rep.words, (unsigned long long)rep.counts[KQVM_V_O1]);
    free(code);
    free(fns);
}

/* Which identities a VM runs: its own; and between two reduced identities, the same
 * major and format with a version that is not newer, in SemVer order. */
static void test_abi_accepts(void) {
    static const char* const order[] = {
        "1.0.0-alpha", "1.0.0-alpha.1", "1.0.0-alpha.beta", "1.0.0-beta", "1.0.0-beta.2",
        "1.0.0-beta.11", "1.0.0-rc.1", "1.0.0", "1.0.1", "1.1.0", "1.10.0"
    };
    size_t n = sizeof order / sizeof order[0];
    for (size_t i = 0; i < n; i++) {
        for (size_t j = 0; j < n; j++) {
            char reader[64], binary[64];
            snprintf(reader, sizeof reader, "1+f4;%s", order[i]);
            snprintf(binary, sizeof binary, "1+f4;%s", order[j]);
            CHECK(kqvm_abi_accepts(reader, binary) == (j <= i), "reader %s, binary %s", reader, binary);
        }
    }
    CHECK(kqvm_abi_accepts("1.0.0-beta.5+f4", "1.0.0-beta.5+f4"), "a whole identity runs on its own VM");
    CHECK(!kqvm_abi_accepts("1.0.0-beta.6+f4", "1.0.0-beta.5+f4"), "a whole identity runs on its own VM only");
    CHECK(!kqvm_abi_accepts("1+f5;1.1.0", "1+f4;1.0.0"), "another format revision is refused");
    CHECK(!kqvm_abi_accepts("2+f4;2.0.0", "1+f4;1.0.0"), "another major version is refused");
    CHECK(!kqvm_abi_accepts("1+f4;1.0.0-rc.1", "1.0.0-beta.5+f4"), "a beta's binary is refused by a release candidate");
    CHECK(!kqvm_abi_accepts("1.0.0-beta.5+f4", "1+f4;1.0.0-rc.1"), "a release candidate's binary is refused by a beta");
    CHECK(!kqvm_abi_accepts("1+f4;1.1.0", "1+f4;1.0"), "a version of two numbers is refused");
    CHECK(!kqvm_abi_accepts("1+f4;1.1.0", "1+f4;01.0.0"), "a number with a leading zero is refused");
    CHECK(!kqvm_abi_accepts("1+f4;1.1.0", "1+f4;1.0.0-"), "an empty pre-release is refused");
}

/* A COMPAT section built by hand (doc/format/compat.md 2): its strings, then offers, then
 * depends, each declaration a string index. */
typedef struct { uint8_t b[2048]; size_t n; } compat_buf_t;
static void cb_u16(compat_buf_t* c, uint16_t v) { c->b[c->n++] = (uint8_t)v; c->b[c->n++] = (uint8_t)(v >> 8); }
static void cb_u32(compat_buf_t* c, uint32_t v) { for (int i = 0; i < 4; i++) c->b[c->n++] = (uint8_t)(v >> (8 * i)); }
static void cb_strings(compat_buf_t* c, const char* const* s, uint32_t n) {
    cb_u32(c, n);
    for (uint32_t i = 0; i < n; i++) {
        uint32_t len = (uint32_t)strlen(s[i]);
        cb_u32(c, len);
        memcpy(c->b + c->n, s[i], len);
        c->n += len;
    }
}

static void test_compat(void) {
    /* strings: 0 geo, 1 1.2.0, 2-4 the library's offers, 5 the program's use of a field gone,
     * 6 its use of the class with another fingerprint, 7 its use of a function as offered */
    static const char* const strings[] = {
        "geo", "1.2.0", "geo_Point#00000000000000aa", "geo_Point.y#00000000000000bb", "geo_area_s01#00000000000000cc",
        "geo_Point.x#0000000000000011", "geo_Point#0000000000000022", "geo_area_s01#00000000000000cc"
    };
    /* the library: offers geo_Point, geo_Point.y and geo_area, no depends */
    compat_buf_t lib = {{0}, 0};
    cb_u16(&lib, 1); cb_u16(&lib, 0);
    cb_strings(&lib, strings, 8);
    cb_u32(&lib, 0); cb_u32(&lib, 1);                       /* package geo 1.2.0 */
    cb_u32(&lib, 3);
    cb_u32(&lib, KQVM_COMPAT_CLASS); cb_u32(&lib, 2);
    cb_u32(&lib, KQVM_COMPAT_FIELD); cb_u32(&lib, 3);
    cb_u32(&lib, KQVM_COMPAT_FUNCTION); cb_u32(&lib, 4);
    cb_u32(&lib, 0);
    kqvm_compat_t offered;
    char why[512] = "";
    CHECK(kqvm_compat_read(lib.b, lib.n, &offered, why, sizeof why) && offered.present, "compat: the library's section read: %s", why);
    CHECK(offered.offer_count == 3 && strcmp(offered.package_name, "geo") == 0 && strcmp(offered.package_version, "1.2.0") == 0,
          "compat: the offers and the package");

    /* a program that uses geo_area as offered: accepted */
    compat_buf_t ok = {{0}, 0};
    cb_u16(&ok, 1); cb_u16(&ok, 0);
    cb_strings(&ok, strings, 8);
    cb_u32(&ok, KQVM_COMPAT_NONE); cb_u32(&ok, KQVM_COMPAT_NONE); cb_u32(&ok, 0);
    cb_u32(&ok, 1);
    cb_u32(&ok, 0); cb_u32(&ok, 0); cb_u32(&ok, 1); cb_u32(&ok, 0);   /* depends on geo 1.2.0 */
    cb_u32(&ok, 1); cb_u32(&ok, 7);
    kqvm_compat_t user;
    CHECK(kqvm_compat_read(ok.b, ok.n, &user, why, sizeof why), "compat: the program's section read: %s", why);
    CHECK(kqvm_compat_check(&user, "the program", "geo", &offered, why, sizeof why), "compat: what is offered as used passes: %s", why);
    CHECK(kqvm_compat_check(&user, "the program", "core", &offered, why, sizeof why), "compat: another library is not checked");
    kqvm_compat_free(&user);

    /* a program that uses geo_Point with another fingerprint and its field x, gone: the member says why */
    compat_buf_t bad = {{0}, 0};
    cb_u16(&bad, 1); cb_u16(&bad, 0);
    cb_strings(&bad, strings, 8);
    cb_u32(&bad, KQVM_COMPAT_NONE); cb_u32(&bad, KQVM_COMPAT_NONE); cb_u32(&bad, 0);
    cb_u32(&bad, 1);
    cb_u32(&bad, 0); cb_u32(&bad, KQVM_COMPAT_NONE); cb_u32(&bad, KQVM_COMPAT_NONE); cb_u32(&bad, 0);
    cb_u32(&bad, 2); cb_u32(&bad, 6); cb_u32(&bad, 5);
    CHECK(kqvm_compat_read(bad.b, bad.n, &user, why, sizeof why), "compat: a section read: %s", why);
    CHECK(!kqvm_compat_check(&user, "the program", "geo", &offered, why, sizeof why) &&
              strcmp(why, "error[KQVM-E201]: the program: compiled against another API of geo (geo.Point.x is gone)") == 0,
          "compat: a member gone is named before its class: '%s'", why);
    kqvm_compat_free(&user);

    /* the class alone, changed */
    compat_buf_t changed = {{0}, 0};
    cb_u16(&changed, 1); cb_u16(&changed, 0);
    cb_strings(&changed, strings, 8);
    cb_u32(&changed, KQVM_COMPAT_NONE); cb_u32(&changed, KQVM_COMPAT_NONE); cb_u32(&changed, 0);
    cb_u32(&changed, 1);
    cb_u32(&changed, 0); cb_u32(&changed, KQVM_COMPAT_NONE); cb_u32(&changed, KQVM_COMPAT_NONE); cb_u32(&changed, 0);
    cb_u32(&changed, 1); cb_u32(&changed, 6);
    CHECK(kqvm_compat_read(changed.b, changed.n, &user, why, sizeof why), "compat: a section read: %s", why);
    CHECK(!kqvm_compat_check(&user, "the program", "geo", &offered, why, sizeof why) &&
              strcmp(why, "error[KQVM-E202]: the program: compiled against another API of geo (class geo.Point changed)") == 0,
          "compat: a class changed: '%s'", why);
    kqvm_compat_free(&user);

    /* a library both link in: the same version and offers pass; other offers or another version
     * refuse, the module and both named */
    {
        kqvm_compat_linked_t mine = {"mesh", "mesh", "1.2.0", "00000000000000aa", {0x10}};
        kqvm_compat_linked_t same = {"mesh", "mesh", "1.2.0", "00000000000000aa", {0x10}};
        kqvm_compat_linked_t other = {"mesh", "mesh", "1.2.0", "00000000000000bb", {0x20}};
        kqvm_compat_linked_t older = {"mesh", "mesh", "1.1.0", "00000000000000cc", {0x30}};
        kqvm_compat_t loaded, host;
        memset(&loaded, 0, sizeof loaded);
        memset(&host, 0, sizeof host);
        loaded.linked = &mine;
        loaded.linked_count = 1;
        host.linked = &same;
        host.linked_count = 1;
        CHECK(kqvm_compat_check_linked(&loaded, "cart.kqd", &host, "the program", why, sizeof why),
              "compat: the same library linked in both passes: %s", why);
        host.linked = &other;
        CHECK(!kqvm_compat_check_linked(&loaded, "cart.kqd", &host, "the program", why, sizeof why) &&
                  strstr(why, "the same version, other offers") != NULL && strstr(why, "`mesh` 1.2.0") != NULL,
              "compat: other offers refused: '%s'", why);
        host.linked = &older;
        CHECK(!kqvm_compat_check_linked(&loaded, "cart.kqd", &host, "the program", why, sizeof why) &&
                  strstr(why, "two versions") != NULL && strstr(why, "1.1.0") != NULL,
              "compat: another version refused, both named: '%s'", why);
    }

    /* a binary without a section checks nothing */
    kqvm_compat_t none;
    memset(&none, 0, sizeof none);
    CHECK(kqvm_compat_check(&none, "the program", "geo", &offered, why, sizeof why), "compat: no section, nothing checked");

    /* refused: a later version, offers not sorted, a string index out of the strings, a cut section */
    compat_buf_t later = {{0}, 0};
    cb_u16(&later, 2); cb_u16(&later, 0);
    CHECK(!kqvm_compat_read(later.b, later.n, &user, why, sizeof why) &&
              strcmp(why, "error[KQVM-E203]: COMPAT section of version 2, this VM reads 1") == 0,
          "compat: a later version is refused: '%s'", why);
    compat_buf_t unsorted = {{0}, 0};
    cb_u16(&unsorted, 1); cb_u16(&unsorted, 0);
    cb_strings(&unsorted, strings, 8);
    cb_u32(&unsorted, KQVM_COMPAT_NONE); cb_u32(&unsorted, KQVM_COMPAT_NONE);
    cb_u32(&unsorted, 2);
    cb_u32(&unsorted, KQVM_COMPAT_FIELD); cb_u32(&unsorted, 3);
    cb_u32(&unsorted, KQVM_COMPAT_CLASS); cb_u32(&unsorted, 2);
    cb_u32(&unsorted, 0);
    CHECK(!kqvm_compat_read(unsorted.b, unsorted.n, &user, why, sizeof why) && strstr(why, "KQVM-E203") != NULL &&
              strstr(why, "not sorted") != NULL,
          "compat: unsorted offers are refused: '%s'", why);
    compat_buf_t out_of = {{0}, 0};
    cb_u16(&out_of, 1); cb_u16(&out_of, 0);
    cb_strings(&out_of, strings, 8);
    cb_u32(&out_of, 99); cb_u32(&out_of, KQVM_COMPAT_NONE); cb_u32(&out_of, 0); cb_u32(&out_of, 0);
    CHECK(!kqvm_compat_read(out_of.b, out_of.n, &user, why, sizeof why) && strstr(why, "KQVM-E203") != NULL,
          "compat: a string index out of the strings is refused: '%s'", why);
    CHECK(!kqvm_compat_read(lib.b, lib.n - 3, &user, why, sizeof why) && strstr(why, "KQVM-E203") != NULL,
          "compat: a cut section is refused: '%s'", why);
    kqvm_compat_free(&offered);
}

/* A section offering `offers` (sorted, each of kind `kinds`), and depending on the library
 * `dep` (NULL: none, `optional` its flag) for the declarations `uses`. */
static compat_buf_t compat_of(uint16_t version, const char* const* offers, const uint32_t* kinds, uint32_t offer_count,
                              const char* dep, int optional, const char* const* uses, uint32_t use_count) {
    const char* strings[16];
    uint32_t n = 0;
    for (uint32_t i = 0; i < offer_count; i++) strings[n++] = offers[i];
    uint32_t dep_at = n;
    if (dep != NULL) strings[n++] = dep;
    uint32_t uses_at = n;
    for (uint32_t i = 0; i < use_count; i++) strings[n++] = uses[i];
    compat_buf_t c = {{0}, 0};
    cb_u16(&c, version); cb_u16(&c, 0);
    cb_strings(&c, strings, n);
    cb_u32(&c, KQVM_COMPAT_NONE); cb_u32(&c, KQVM_COMPAT_NONE);
    cb_u32(&c, offer_count);
    for (uint32_t i = 0; i < offer_count; i++) { cb_u32(&c, kinds[i]); cb_u32(&c, i); }
    cb_u32(&c, dep != NULL ? 1u : 0u);
    if (dep != NULL) {
        cb_u32(&c, dep_at); cb_u32(&c, KQVM_COMPAT_NONE); cb_u32(&c, KQVM_COMPAT_NONE);
        cb_u32(&c, optional ? KQVM_COMPAT_OPTIONAL : 0u);
        cb_u32(&c, use_count);
        for (uint32_t i = 0; i < use_count; i++) cb_u32(&c, uses_at + i);
    }
    return c;
}

/* A tagged block of the RTTI section: its tag, its length, then a count and the u32 values given. */
static size_t rtti_block(uint8_t* out, const char* tag, const uint32_t* values, uint32_t count) {
    memcpy(out, tag, 4);
    uint32_t len = 4u + 4u * count;
    for (int i = 0; i < 4; i++) out[4 + i] = (uint8_t)(len >> (8 * i));
    for (int i = 0; i < 4; i++) out[8 + i] = (uint8_t)(count >> (8 * i));
    for (uint32_t k = 0; k < count; k++) {
        for (int i = 0; i < 4; i++) out[12 + 4 * k + i] = (uint8_t)(values[k] >> (8 * i));
    }
    return 8u + len;
}

typedef struct kqd_env {
    uint8_t region[65536];
    kqvm_rtti_table_t prtti;
    kqvm_dynlib_registry_t reg;
} kqd_env_t;

static void kqd_env_init(kqd_env_t* e) {
    CHECK(kqvm_rtti_init(&e->prtti, 16), "program rtti");
    kqvm_rtti_freeze(&e->prtti);
    kqvm_dynlib_registry_init(&e->reg, e->region, 4096, sizeof e->region);
    kqvm_dynlib_registry_attach_program(&e->reg, &e->prtti);
    kqvm_dynlib_load_hook = kqvm_dynlib_load_program;
}

static void kqd_env_destroy(kqd_env_t* e) {
    kqvm_dynlib_registry_destroy(&e->reg);
    kqvm_rtti_destroy(&e->prtti);
}

/* Loads `b` as `<name>.kqd` and gives its status, the library in `*lib`. */
static kqvm_dynlib_status_t kqd_load(kqd_env_t* e, const char* name, buf_t* b, kqvm_dynlib_t** lib) {
    char path[64];
    snprintf(path, sizeof path, "/x/%s.kqd", name);
    kqvm_dynlib_status_t st = kqvm_dynlib_load_bytes(&e->reg, name, path, b->data, b->size, lib);
    free(b->data);
    return st;
}

/* The compatibility section of a dynamic library (doc/format/compat.md 1, 4) and the block of the
 * types it owns (doc/format/rtti.md 9 bis), on libraries built by hand. */
static void test_kqd_compat(const char* abi) {
    static const char* const lib_offers[] = { "Lib#0000000000000001", "lib_make#00000000000000aa" };
    static const uint32_t lib_kinds[] = { KQVM_COMPAT_CLASS, KQVM_COMPAT_FUNCTION };
    kqvm_dynlib_t* lib = NULL;
    kqvm_dynlib_status_t st;
    char why[512];

    /* OWNT: a type listed is the library's own, a set of its own at each load; one not listed is
     * one it imports; the block out of order, or a required block unknown, refuses the file */
    {
        kqd_env_t e;
        kqd_env_init(&e);
        uint8_t blocks[64];
        kqvm_type_id_t own_type = 0;
        uint32_t owned[] = { LIB_LOCAL };
        size_t n = rtti_block(blocks, "OWNT", owned, 1);
        buf_t b = write_kqd_with(abi, 2, lib_make, NULL, 0, blocks, n);
        st = kqd_load(&e, "own", &b, &lib);
        CHECK(st == KQVM_DYNLIB_OK && lib->prog->has_owned && lib->prog->owned_count == 1, "OWNT: loads: %d '%s'", (int)st, e.reg.error_detail);
        if (st == KQVM_DYNLIB_OK) {
            own_type = kqvm_dynlib_map_type(lib, (kqvm_type_id_t)LIB_LOCAL);
            const kqvm_type_desc_t* d = kqvm_rtti_get(&e.prtti, kqvm_dynlib_map_type(lib, (kqvm_type_id_t)LIB_LOCAL));
            CHECK(d != NULL && d->owner_load == lib->id, "OWNT: Lib is owned by its load");
        }
        n = rtti_block(blocks, "OWNT", owned, 0);
        b = write_kqd_with(abi, 2, lib_make, NULL, 0, blocks, n);
        st = kqd_load(&e, "named", &b, &lib);
        CHECK(st == KQVM_DYNLIB_OK && lib->prog->has_owned && lib->prog->owned_count == 0, "OWNT empty: loads: %d", (int)st);
        if (st == KQVM_DYNLIB_OK) {
            CHECK(kqvm_dynlib_map_type(lib, (kqvm_type_id_t)LIB_LOCAL) == own_type,
                  "OWNT empty: Lib is a type it imports, joined by name with the one loaded before");
        }
        uint32_t backwards[] = { LIB_LOCAL + 1, LIB_LOCAL };
        n = rtti_block(blocks, "OWNT", backwards, 2);
        b = write_kqd_with(abi, 2, lib_make, NULL, 0, blocks, n);
        st = kqd_load(&e, "backwards", &b, &lib);
        CHECK(st == KQVM_DYNLIB_ERR_BAD_FORMAT, "OWNT out of order: refused: %d", (int)st);
        n = rtti_block(blocks, "ZZZZ", owned, 1);
        b = write_kqd_with(abi, 2, lib_make, NULL, 0, blocks, n);
        st = kqd_load(&e, "unknown", &b, &lib);
        CHECK(st == KQVM_DYNLIB_ERR_BAD_FORMAT, "a required block unknown: refused: %d", (int)st);
        n = rtti_block(blocks, "zzzz", owned, 1);
        b = write_kqd_with(abi, 2, lib_make, NULL, 0, blocks, n);
        st = kqd_load(&e, "optional", &b, &lib);
        CHECK(st == KQVM_DYNLIB_OK, "an optional block unknown: skipped: %d", (int)st);
        kqd_env_destroy(&e);
    }

    /* a header of 144 bytes: its section read; a section of a later version refuses the file */
    {
        kqd_env_t e;
        kqd_env_init(&e);
        compat_buf_t c = compat_of(1, lib_offers, lib_kinds, 2, NULL, 0, NULL, 0);
        buf_t b = write_kqd_with(abi, 2, lib_make, c.b, c.n, NULL, 0);
        st = kqd_load(&e, "lib", &b, &lib);
        CHECK(st == KQVM_DYNLIB_OK && lib->compat.present && lib->compat.offer_count == 2, "a section read: %d '%s'", (int)st, e.reg.error_detail);
        c = compat_of(2, lib_offers, lib_kinds, 2, NULL, 0, NULL, 0);
        b = write_kqd_with(abi, 2, lib_make, c.b, c.n, NULL, 0);
        st = kqd_load(&e, "later", &b, &lib);
        CHECK(st == KQVM_DYNLIB_ERR_BAD_FORMAT && strcmp(e.reg.error_detail, "error[KQVM-E203]: COMPAT section of version 2, this VM reads 1") == 0,
              "a later version: %d '%s'", (int)st, e.reg.error_detail);
        kqd_env_destroy(&e);
    }

    /* the program's depends: a declaration gone, one changed, the same; another library it depends on, optional
     * and not loaded, is not checked */
    {
        static const char* const gone[] = { "lib_gone#0000000000000002" };
        static const char* const changed[] = { "lib_make#00000000000000bb" };
        static const char* const same[] = { "Lib#0000000000000001", "lib_make#00000000000000aa" };
        static const struct { const char* const* uses; uint32_t count; kqvm_dynlib_status_t st; const char* why; } cases[] = {
            { gone, 1, KQVM_DYNLIB_ERR_API, "error[KQVM-E201]: the program: compiled against another API of lib (lib.gone is gone)" },
            { changed, 1, KQVM_DYNLIB_ERR_API, "error[KQVM-E202]: the program: compiled against another API of lib (function lib.make changed)" },
            { same, 2, KQVM_DYNLIB_OK, "" },
        };
        for (unsigned k = 0; k < sizeof cases / sizeof cases[0]; k++) {
            kqd_env_t e;
            kqd_env_init(&e);
            compat_buf_t p = compat_of(1, NULL, NULL, 0, "lib", 0, cases[k].uses, cases[k].count);
            CHECK(kqvm_compat_read(p.b, p.n, &e.reg.program_compat, why, sizeof why), "the program's section: %s", why);
            compat_buf_t c = compat_of(1, lib_offers, lib_kinds, 2, NULL, 0, NULL, 0);
            buf_t b = write_kqd_with(abi, 2, lib_make, c.b, c.n, NULL, 0);
            st = kqd_load(&e, "lib", &b, &lib);
            CHECK(st == cases[k].st && strcmp(e.reg.error_detail, cases[k].why) == 0, "the program's depends %u: %d '%s'", k, (int)st, e.reg.error_detail);
            CHECK(st != KQVM_DYNLIB_OK || kqvm_dynlib_by_name(&e.reg, "lib") == lib, "loaded");
            CHECK(st == KQVM_DYNLIB_OK || kqvm_dynlib_by_name(&e.reg, "lib") == NULL, "a refused library is not registered");
            kqd_env_destroy(&e);
        }
        kqd_env_t e;
        kqd_env_init(&e);
        compat_buf_t p = compat_of(1, NULL, NULL, 0, "zlib", 1, gone, 1);
        CHECK(kqvm_compat_read(p.b, p.n, &e.reg.program_compat, why, sizeof why), "the program's section: %s", why);
        compat_buf_t c = compat_of(1, lib_offers, lib_kinds, 2, NULL, 0, NULL, 0);
        buf_t b = write_kqd_with(abi, 2, lib_make, c.b, c.n, NULL, 0);
        st = kqd_load(&e, "lib", &b, &lib);
        CHECK(st == KQVM_DYNLIB_OK, "an optional dependency not loaded is not checked: %d '%s'", (int)st, e.reg.error_detail);
        kqd_env_destroy(&e);
    }

    /* between libraries: one loaded after the library it depends on, then one loaded before a
     * library that depends on it; a library without a section is checked as before (nothing here) */
    {
        static const char* const changed[] = { "lib_make#00000000000000bb" };
        kqd_env_t e;
        kqd_env_init(&e);
        compat_buf_t c = compat_of(1, lib_offers, lib_kinds, 2, NULL, 0, NULL, 0);
        buf_t b = write_kqd_with(abi, 2, lib_make, c.b, c.n, NULL, 0);
        st = kqd_load(&e, "lib", &b, &lib);
        CHECK(st == KQVM_DYNLIB_OK, "lib: %d '%s'", (int)st, e.reg.error_detail);
        c = compat_of(1, NULL, NULL, 0, "lib", 0, changed, 1);
        b = write_kqd_with(abi, 2, lib_make, c.b, c.n, NULL, 0);
        st = kqd_load(&e, "user", &b, &lib);
        CHECK(st == KQVM_DYNLIB_ERR_API &&
                  strcmp(e.reg.error_detail, "error[KQVM-E202]: user.kqd: compiled against another API of lib (function lib.make changed)") == 0,
              "a library against one loaded before it: %d '%s'", (int)st, e.reg.error_detail);
        b = write_kqd(abi, 2, lib_make);
        st = kqd_load(&e, "plain", &b, &lib);
        CHECK(st == KQVM_DYNLIB_OK, "a library without a section: %d '%s'", (int)st, e.reg.error_detail);
        kqd_env_destroy(&e);

        kqd_env_init(&e);
        c = compat_of(1, NULL, NULL, 0, "late", 0, changed, 1);
        b = write_kqd_with(abi, 2, lib_make, c.b, c.n, NULL, 0);
        st = kqd_load(&e, "early", &b, &lib);
        CHECK(st == KQVM_DYNLIB_OK, "early: %d '%s'", (int)st, e.reg.error_detail);
        c = compat_of(1, lib_offers, lib_kinds, 2, NULL, 0, NULL, 0);
        b = write_kqd_with(abi, 2, lib_make, c.b, c.n, NULL, 0);
        st = kqd_load(&e, "late", &b, &lib);
        CHECK(st == KQVM_DYNLIB_ERR_API &&
                  strcmp(e.reg.error_detail, "error[KQVM-E202]: early.kqd: compiled against another API of late (function lib_make changed)") == 0,
              "a loaded library against one loaded after it: %d '%s'", (int)st, e.reg.error_detail);
        kqd_env_destroy(&e);
    }
}

/* A value in transit is the only holder of an unloaded library's type: no marker walks a
 * transit heap, and a copy into one notes nothing in the census (doc/vm/dev 17.12). Its range
 * is not freed while the transfer lives -- a release cycle ending meanwhile reached nothing --,
 * and is freed by the cycle after the transfer is gone. */
static void test_kqd_reclaim_held_by_a_transfer(const char* abi) {
    kqvm_frozen_region_t region;
    size_t page = pal_mem_page_size();
    uint8_t* buf = (uint8_t*)pal_mem_reserve(page * 6u);
    CHECK(buf != NULL && kqvm_frozen_region_init(&region, buf, page * 2u, page * 4u), "a frozen region");
    kqvm_frozen_set_process_region(&region);
    kqd_env_t e;
    kqd_env_init(&e);
    uint8_t blocks[64];
    uint32_t owned[] = { LIB_LOCAL };
    size_t n = rtti_block(blocks, "OWNT", owned, 1);
    buf_t b = write_kqd_with(abi, 2, lib_make, NULL, 0, blocks, n);
    kqvm_dynlib_t* lib = NULL;
    kqvm_dynlib_status_t st = kqd_load(&e, "own", &b, &lib);
    CHECK(st == KQVM_DYNLIB_OK, "the library loads: %d '%s'", (int)st, e.reg.error_detail);
    if (st != KQVM_DYNLIB_OK) {
        kqd_env_destroy(&e);
        kqvm_frozen_set_process_region(NULL);
        return;
    }
    kqvm_type_id_t own = kqvm_dynlib_map_type(lib, (kqvm_type_id_t)LIB_LOCAL);
    size_t entry = (size_t)own - KQVM_USER_TYPE_ID_START;

    /* an object of its own type in transit, as a message's argument travels */
    kqvm_value_transfer_t* t = kqvm_value_transfer_blank(&e.prtti, NULL, (size_t)1 << 16);
    CHECK(t != NULL, "a transfer");
    kqvm_cpu_t* tc = kqvm_value_transfer_cpu(t);
    size_t obj = kqvm_cpu_heap_alloc(tc, own, 16);
    CHECK(obj != 0, "an object of the library's type in the transit heap");
    kqvm_val_t in_transit = kqvm_value_transfer_finish(t, kqvm_val_address(own, (uint64_t)obj));
    CHECK(in_transit.tag == KQVM_TYPE_TRANSFER && e.prtti.entries[entry].held != 0, "the transfer holds the type");

    kqvm_dynlib_unload(&e.reg, lib);                 /* its range retired, a release cycle begun */
    kqvm_mem_t reporter;
    memset(&reporter, 0, sizeof reporter);
    uint64_t epoch = kqvm_frozen_collection_begins(&region);
    kqvm_frozen_collection_ends(&region, &reporter, epoch);   /* the only CPU: the cycle ends */
    CHECK(kqvm_frozen_census_done(&region) != 0, "a cycle ended");
    CHECK(kqvm_dynlib_reclaim_types(&e.reg) == 0 && e.prtti.entries[entry].kind != KQVM_TDK_NONE,
          "held in transit: not freed");

    kqvm_value_transfer_drop(in_transit);
    CHECK(e.prtti.entries[entry].held == 0, "the transfer freed lets go of the type");
    kqvm_frozen_request_cycle(&region);
    epoch = kqvm_frozen_collection_begins(&region);
    kqvm_frozen_collection_ends(&region, &reporter, epoch);
    CHECK(kqvm_dynlib_reclaim_types(&e.reg) == 1 && e.prtti.entries[entry].kind == KQVM_TDK_NONE &&
          e.prtti.entries[entry].generation == 1,
          "no holder any more: the range freed, the entry's generation raised");
    kqd_env_destroy(&e);
    kqvm_frozen_set_process_region(NULL);
    kqvm_frozen_region_destroy(&region);
    pal_mem_release(buf, page * 6u);
}

/* A section holding one bus_data of `count` names, each with the given name, kind and one
 * contract (none when NULL), the strings given with their lengths so that they may hold a NUL. */
static buf_t write_bus_section(unsigned count, const char* name, size_t name_len, const char* kind, size_t kind_len,
                               const char* contract, size_t contract_len) {
    buf_t payload = {0};
    put_u16(&payload, 23);
    size_t at = payload.size;
    put_u32(&payload, 0);
    put_u16(&payload, (uint16_t)count);
    for (unsigned i = 0; i < count; i++) {
        put_u32(&payload, (uint32_t)name_len);
        put_bytes(&payload, (const unsigned char*)name, name_len);
        put_u32(&payload, (uint32_t)kind_len);
        put_bytes(&payload, kind, kind_len);
        put_u16(&payload, contract != NULL ? 1 : 0);
        if (contract != NULL) {
            put_u32(&payload, (uint32_t)contract_len);
            put_bytes(&payload, (const unsigned char*)contract, contract_len);
        }
    }
    patch_u32(&payload, at, (uint32_t)(payload.size - at - 4));
    put_u16(&payload, 15);
    while (payload.size % 8 != 0) {
        put_u8(&payload, 0);
    }
    buf_t section = {0};
    put_u16(&section, 1);
    put_u8(&section, 1);
    put_u8(&section, 1);
    put_u32(&section, (uint32_t)payload.size);
    put_bytes(&section, payload.data, payload.size);
    free(payload.data);
    return section;
}

/* A metadata section of one block (doc/format/kqo.md section 5): a `package_data` record, then
 * `bus` bus_data records naming "cart" (on-demand, shop.Cart) and "log" (single, no contract);
 * `cut` bytes taken off the end of the last bus_data's content, its length following (the
 * content ends inside the last name), and `extra` bytes added within its length after the names. */
static buf_t write_identity_section(int bus, size_t cut, size_t extra) {
    buf_t payload = {0};
    put_u16(&payload, 18);
    size_t at = payload.size;
    put_u32(&payload, 0);
    put_str(&payload, "app");
    put_str(&payload, "0.3.1");
    put_str(&payload, "kqsum2:x");
    patch_u32(&payload, at, (uint32_t)(payload.size - at - 4));
    for (int i = 0; i < bus; i++) {
        put_u16(&payload, 23);
        at = payload.size;
        put_u32(&payload, 0);
        if (names == NULL) {
            put_u16(&payload, 2);
            put_str(&payload, "cart");
            put_str(&payload, "on-demand");
            put_u16(&payload, 1);
            put_str(&payload, "shop.Cart");
            put_str(&payload, "log");
            put_str(&payload, "single");
            put_u16(&payload, 0);
        } else if (names[0] == '\0') {
            put_u16(&payload, 0);
        } else {
            char text[64];
            snprintf(text, sizeof text, "%s", names);
            char* first = strchr(text, '|');
            char* second = strchr(first + 1, '|');
            *first = '\0';
            if (second != NULL) {
                *second = '\0';
            }
            put_u16(&payload, 1);
            put_str(&payload, text);
            put_str(&payload, first + 1);
            put_u16(&payload, second != NULL ? 1 : 0);
            if (second != NULL) {
                put_str(&payload, second + 1);
            }
        }
        if (i == bus - 1) {
            for (size_t e = 0; e < extra; e++) {
                put_u8(&payload, 7);
            }
        }
        if (i == bus - 1) {
            payload.size -= cut;
        }
        patch_u32(&payload, at, (uint32_t)(payload.size - at - 4));
    }
    put_u16(&payload, 15);
    while (payload.size % 8 != 0) {
        put_u8(&payload, 0);
    }
    buf_t section = {0};
    put_u16(&section, 1);
    put_u8(&section, 1);
    put_u8(&section, 1);
    put_u32(&section, (uint32_t)payload.size);
    put_bytes(&section, payload.data, payload.size);
    free(payload.data);
    return section;
}

/* The package and the names on the bus that `lang.vm` gives: what the reader keeps of
 * `package_data` and `bus_data`, nothing without them, and a malformed or second `bus_data`
 * refused. */
static void test_metadata_identity(void) {
    kqvm_meta_t meta;
    char why[256];
    buf_t s = write_identity_section(1, 0, 0, NULL);
    CHECK(kqvm_meta_read(s.data, s.size, &meta, why, sizeof why), "bus_data: %s", why);
    CHECK(meta.package_name != NULL && strcmp(meta.package_name, "app") == 0, "package name");
    CHECK(meta.package_version != NULL && strcmp(meta.package_version, "0.3.1") == 0, "package version");
    CHECK(meta.has_bus && meta.bus_names != NULL && strcmp(meta.bus_names, "cart\ton-demand\tshop.Cart\nlog\tsingle\t") == 0,
          "bus names '%s'", meta.bus_names != NULL ? meta.bus_names : "(null)");
    kqvm_meta_destroy(&meta);
    free(s.data);

    s = write_identity_section(0, 0, 0, NULL);
    CHECK(kqvm_meta_read(s.data, s.size, &meta, why, sizeof why), "no bus_data: %s", why);
    CHECK(!meta.has_bus && meta.bus_names == NULL, "no bus_data: names kept");
    kqvm_meta_destroy(&meta);
    free(s.data);

    s = write_identity_section(2, 0, 0, NULL);
    CHECK(!kqvm_meta_read(s.data, s.size, &meta, why, sizeof why) && strstr(why, "two bus_data") != NULL, "two bus_data: '%s'", why);
    free(s.data);

    s = write_identity_section(1, 3, 0);
    CHECK(!kqvm_meta_read(s.data, s.size, &meta, why, sizeof why) && strstr(why, "string truncated") != NULL,
          "truncated bus_data: refused by reading its names, not by what follows: '%s'", why);
    free(s.data);

    /* count = 0: a bus_data that declares no name is accepted, the program declaring none */
    s = write_bus_section(0, "", 0, "", 0, NULL, 0);
    CHECK(kqvm_meta_read(s.data, s.size, &meta, why, sizeof why), "bus_data, count 0: %s", why);
    CHECK(meta.has_bus && meta.bus_names != NULL && meta.bus_names[0] == '\0', "bus_data, count 0: no names");
    kqvm_meta_destroy(&meta);
    free(s.data);

    /* a tab, a line feed, a comma or a NUL in a name, a kind or a contract: refused (KQVM-E008) */
    static const char* const bad[] = {"a\tb", "a\nb", "a,b", "a\0b"};
    for (size_t i = 0; i < 4; i++) {
        s = write_bus_section(1, bad[i], 3, "single", 6, "x.Y", 3);
        CHECK(!kqvm_meta_read(s.data, s.size, &meta, why, sizeof why) && strstr(why, "holds a tab") != NULL, "bad name %zu: '%s'", i, why);
        free(s.data);
        s = write_bus_section(1, "ok", 2, bad[i], 3, "x.Y", 3);
        CHECK(!kqvm_meta_read(s.data, s.size, &meta, why, sizeof why) && strstr(why, "holds a tab") != NULL, "bad kind %zu: '%s'", i, why);
        free(s.data);
        s = write_bus_section(1, "ok", 2, "single", 6, bad[i], 3);
        CHECK(!kqvm_meta_read(s.data, s.size, &meta, why, sizeof why) && strstr(why, "holds a tab") != NULL, "bad contract %zu: '%s'", i, why);
        free(s.data);
    }
    s = write_bus_section(1, "ok", 2, "single", 6, "x.Y", 3);
    CHECK(kqvm_meta_read(s.data, s.size, &meta, why, sizeof why), "a plain name: %s", why);
    kqvm_meta_destroy(&meta);
    free(s.data);

    /* a content that ends inside a name: refused by the reading of bus_data (its message),
     * not by the frame nor the terminator */
    s = write_identity_section(1, 3, 0, NULL);
    CHECK(!kqvm_meta_read(s.data, s.size, &meta, why, sizeof why) && strstr(why, "string truncated") != NULL,
          "truncated bus_data: '%s'", why);
    free(s.data);

    /* a name, a kind or a contract with a tab, a line feed, a comma or a NUL: refused, so
     * that every line of the names has its three fields */
    const char* separators[] = {"a\tb|k", "a|k\nx", "a|k|c,d", "a|k|c\n", "a|\tk"};
    for (size_t i = 0; i < sizeof separators / sizeof separators[0]; i++) {
        s = write_identity_section(1, 0, 0, separators[i]);
        CHECK(!kqvm_meta_read(s.data, s.size, &meta, why, sizeof why) && strstr(why, "in a text of bus_data") != NULL,
              "separator %zu: '%s'", i, why);
        free(s.data);
    }
    s = write_identity_section(1, 0, 0, "a|k|c");
    CHECK(kqvm_meta_read(s.data, s.size, &meta, why, sizeof why), "one name: %s", why);
    CHECK(meta.bus_names != NULL && strcmp(meta.bus_names, "a\tk\tc") == 0, "one name: '%s'", meta.bus_names);
    kqvm_meta_destroy(&meta);
    free(s.data);

    s = write_identity_section(1, 0, 3, NULL);
    CHECK(!kqvm_meta_read(s.data, s.size, &meta, why, sizeof why) && strstr(why, "bytes past the names") != NULL,
          "bytes past bus_data's names: '%s'", why);
    free(s.data);
}

int main(int argc, char** argv) {
    /* the identity: for an alpha or a beta, the VM's version up to its build metadata, then
     * `+f` and the format revision (1.0.0-beta.5+f4 for 1.0.0-beta.5+b18.dev at format 4);
     * from the first release candidate, the major version, `+f`, the revision, `;` and the
     * version (1+f4;1.0.0-rc.1) */
    const char* abi = kqvm_abi_identity();
    size_t version_len = strcspn(KQVM_VERSION, "+ ");
    const char* semi = strchr(abi, ';');
    const char* plus = strchr(abi, '+');
    if (semi == NULL) {
        CHECK(plus != NULL && (size_t)(plus - abi) == version_len && strncmp(abi, KQVM_VERSION, version_len) == 0 &&
              plus[1] == 'f' && plus[2] >= '1' && plus[2] <= '9' && strspn(plus + 2, "0123456789") == strlen(plus + 2) &&
              strchr(abi, ' ') == NULL,
              "abi identity: '%s'", abi);
    } else {
        size_t major_len = strcspn(KQVM_VERSION, ".");
        CHECK(plus != NULL && (size_t)(plus - abi) == major_len && strncmp(abi, KQVM_VERSION, major_len) == 0 &&
              plus[1] == 'f' && plus[2] >= '1' && plus[2] <= '9' && strspn(plus + 2, "0123456789") == (size_t)(semi - plus - 2) &&
              strlen(semi + 1) == version_len && strncmp(semi + 1, KQVM_VERSION, version_len) == 0,
              "reduced abi identity: '%s'", abi);
    }
    test_abi_accepts();
    test_compat();

    if (argc == 3 && strcmp(argv[1], "--write") == 0) {
        buf_t b = write_kqx(fib_fns, 2, 0, abi, 2);
        FILE* f = fopen(argv[2], "wb");
        if (f == NULL || fwrite(b.data, 1, b.size, f) != b.size) {
            printf("cannot write %s\n", argv[2]);
            return 1;
        }
        fclose(f);
        free(b.data);
        return 0;
    }

    kqvm_program_t program;
    kqvm_cpu_t cpu;
    kqvm_vm_t vm;
    kqvm_status_t run = KQVM_STATUS_RUNNING;

    /* fib through the loader */
    buf_t fib = write_kqx(fib_fns, 2, 0, abi, 2);
    kqvm_load_status_t st = load_and_run(&fib, &program, &cpu, &vm, &run);
    CHECK(st == KQVM_LOAD_OK, "fib: load status %d", (int)st);
    if (st == KQVM_LOAD_OK) {
        CHECK(program.prog.fn_count == 2 && program.prog.entry == 0, "fib: fn_count %u entry %u", program.prog.fn_count, program.prog.entry);
        CHECK(program.fns[1].param_count == 1 && program.fns[1].frame_size == 6 && program.fns[1].count == 8,
              "fib: fn record %u/%u/%u", program.fns[1].param_count, program.fns[1].frame_size, program.fns[1].count);
        CHECK(program.fns[1].local_count == 1 && program.fns[1].locals[0].slot == 0 && program.fns[1].locals[0].end == UINT32_MAX, "fib: param local");
        CHECK(strcmp(kqvm_rtti_string(&program.rtti, program.fns[1].name_idx), "fib") == 0, "fib: name");
        CHECK(run == KQVM_STATUS_HALTED && cpu.halt_code == 196418, "fib: status %d halt %d", (int)run, cpu.halt_code);
        kqvm_vm_free(&vm);
        kqvm_program_destroy(&program);
    }

    /* K[] */
    buf_t kb = write_kqx(k_fns, 1, 0, abi, 2);
    st = load_and_run(&kb, &program, &cpu, &vm, &run);
    CHECK(st == KQVM_LOAD_OK, "k: load status %d", (int)st);
    if (st == KQVM_LOAD_OK) {
        CHECK(program.fns[0].k_count == 5, "k: k_count %u", program.fns[0].k_count);
        CHECK(run == KQVM_STATUS_HALTED && cpu.halt_code == 100000, "k: status %d halt %d", (int)run, cpu.halt_code);
        kqvm_slot_t s1 = kqvm_vm_root_slot(&vm, 1), s2 = kqvm_vm_root_slot(&vm, 2);
        kqvm_slot_t s3 = kqvm_vm_root_slot(&vm, 3), s4 = kqvm_vm_root_slot(&vm, 4);
        CHECK(s1.tag == KQVM_TYPE_FLOAT64 && s1.v.f == 6.25, "k: float constant %f tag %u", s1.v.f, s1.tag);
        CHECK(s2.tag == KQVM_TYPE_INT32 && s2.v.i == -7, "k: int32 constant %lld tag %u", (long long)s2.v.i, s2.tag);
        CHECK(s3.tag == KQVM_TYPE_CHAR && s3.v.i == 200, "k: char constant %lld tag %u", (long long)s3.v.i, s3.tag);
        CHECK(s4.tag == KQVM_TYPE_INT32 && s4.v.i == 0x12345678, "k: the entry after a char %llx tag %u", (long long)s4.v.i, s4.tag);
        kqvm_vm_free(&vm);
        kqvm_program_destroy(&program);
    }
    free(kb.data);

    /* refusals */
    buf_t other = write_kqx(fib_fns, 2, 0, "9.9.9-other", 2);
    st = kqvm_load_kqx_bytes(&program, other.data, other.size, 1u << 20, 1u << 20);
    CHECK(st == KQVM_LOAD_ERR_BAD_ABI && strcmp(program.abi, "9.9.9-other") == 0, "other abi: status %d abi '%s'", (int)st, program.abi);
    free(other.data);

    buf_t v1 = write_kqx(fib_fns, 2, 0, abi, 1);
    st = kqvm_load_kqx_bytes(&program, v1.data, v1.size, 1u << 20, 1u << 20);
    CHECK(st == KQVM_LOAD_ERR_BAD_VERSION, "format 1 file in program: status %d", (int)st);
    free(v1.data);

    st = kqvm_load_kqx_bytes(&program, fib.data, fib.size - 8, 1u << 20, 1u << 20);
    CHECK(st == KQVM_LOAD_ERR_TRUNCATED || st == KQVM_LOAD_ERR_BAD_RTTI, "truncated: status %d", (int)st);
    st = kqvm_load_kqx_bytes(&program, fib.data, 0x40, 1u << 20, 1u << 20);
    CHECK(st == KQVM_LOAD_ERR_TRUNCATED, "truncated header: status %d", (int)st);
    free(fib.data);

    test_metadata_identity();
    test_verifier(abi);
    test_verifier_in_parts();
    test_type_table_capacity(abi);
    test_kqd(abi);
    test_kqd_compat(abi);
    test_kqd_reclaim_held_by_a_transfer(abi);

    if (failures == 0) {
        printf("test_vm_loader: all passed\n");
        return 0;
    }
    printf("test_vm_loader: %d failure(s)\n", failures);
    return 1;
}
