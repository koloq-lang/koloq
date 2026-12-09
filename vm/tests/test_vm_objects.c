/* test_vm_objects.c -- the frame-register VM: objects and fields,
 * by-value structs, arrays, strings, globals, natives through the adapter.
 *
 * The programs are in memory (kqvm_prog_t with a hand-built RTTI, as test_class.c
 * and test_array.c build theirs); each is the shape of one compare program of the
 * suite (class, struct, array, string) reduced to a few iterations. Exit 0 = PASS.
 */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include "kqvm/map_layout.h"
#include "kqvm/vm.h"
#include "kqvm/memory.h"
#include "kqvm/cpu.h"
#include "kqvm/native.h"

static int failures = 0;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; printf("  FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static kqvm_mem_t g_mem;
static kqvm_cpu_t g_cpu;
static kqvm_rtti_table_t g_rtti;

#define POINT_CLASS   ((kqvm_type_id_t)(KQVM_USER_TYPE_ID_START + 0))
#define VEC_STRUCT    ((kqvm_type_id_t)(KQVM_USER_TYPE_ID_START + 1))
#define ARR_I64       ((kqvm_type_id_t)(KQVM_USER_TYPE_ID_START + 2))
#define VEC3_STRUCT   ((kqvm_type_id_t)(KQVM_USER_TYPE_ID_START + 3))   /* Vec3 { x, y, z : int32 }, 12 bytes */
#define ARR_VEC3      ((kqvm_type_id_t)(KQVM_USER_TYPE_ID_START + 4))
#define MAP_HEADER    ((kqvm_type_id_t)(KQVM_USER_TYPE_ID_START + 5))   /* the map natives' own types, by name */
#define MAP_ENTRY     ((kqvm_type_id_t)(KQVM_USER_TYPE_ID_START + 6))
#define MAP_BUCKETS   ((kqvm_type_id_t)(KQVM_USER_TYPE_ID_START + 7))
#define MAP_KEYS      ((kqvm_type_id_t)(KQVM_USER_TYPE_ID_START + 8))
#define ARR_U8        ((kqvm_type_id_t)(KQVM_USER_TYPE_ID_START + 9))   /* a StringBuilder's bytes (text natives: they live in the VM heap) */

/* the RTTI string pool: names the vtable builder and the map natives look up */
enum { S_POINT, S_INIT, S_DOT, S_POINT_INIT, S_POINT_DOT, S_MAP_HEADER, S_MAP_ENTRY, S_MAP_BUCKETS, S_MAP_KEYS, S_COUNT };
static const char* const rtti_strings[S_COUNT] = {
    "Point", "init", "dot", "Point@init", "Point@dot",
    "__koloq_map_header", "__koloq_map_entry", "__koloq_map_buckets", "__koloq_map_keys_array",
};

/* Point { x: int64, y: int64 } at offsets 8 and 16 (after the vtable pointer);
 * Vec { a: int32, b: int32 } at 0 and 4 by value. */
static const kqvm_field_t fields[] = {
    { POINT_CLASS, 0, 8, KQVM_TYPE_INT64 },     /* 0: Point.x */
    { POINT_CLASS, 0, 16, KQVM_TYPE_INT64 },    /* 1: Point.y */
    { VEC_STRUCT, 0, 0, KQVM_TYPE_INT32 },      /* 2: Vec.a */
    { VEC_STRUCT, 0, 4, KQVM_TYPE_INT32 },      /* 3: Vec.b */
};

static kqvm_status_t run_program(kqvm_vm_t* vm, kqvm_prog_t* prog, const int64_t* args, unsigned argc) {
    prog->rtti = &g_rtti;
    if (prog->fields == NULL) { prog->fields = fields; prog->field_count = 4; }
    if (!kqvm_vm_init(vm, &g_cpu, prog)) {
        printf("  FAIL: kqvm_vm_init\n");
        failures++;
        return KQVM_STATUS_FAULTED;
    }
    for (unsigned i = 0; i < argc; i++) {
        vm->stack[i].tag = KQVM_TYPE_INT64;
        vm->stack[i].v.i = args[i];
    }
    return kqvm_vm_run(vm, 0);
}

/* ---- class: cmp_class reduced -------------------------------------------------
 * main(n): sum = 0; i = 0; loop: p = newobj Point; p.x = i; p.y = i*2; sum += p.x + p.y; i++ */
static const kqvm_slot_t class_k[] = { { KQVM_TYPE_UINT32, 0, { .u = POINT_CLASS } } };
static const uint32_t class_main[] = {
    KQVM_ASBX(KQVM_OP_LOADI, 1, 0),           /* 0 sum */
    KQVM_ASBX(KQVM_OP_LOADI, 2, 0),           /* 1 i */
    KQVM_ABC(KQVM_OP_JLEI, 0, 2, 10),         /* 2 if n <= i goto 13 */
    KQVM_ABX(KQVM_OP_NEWOBJ, 3, 0),           /* 3 p = new Point */
    KQVM_ABC(KQVM_OP_SETF, 3, 0, 2),          /* 4 p.x = i */
    KQVM_ABC(KQVM_OP_ADDL, 4, 2, 2),          /* 5 r4 = i + i */
    KQVM_ABC(KQVM_OP_SETF, 3, 1, 4),          /* 6 p.y = r4 */
    KQVM_ABC(KQVM_OP_GETF, 5, 3, 0),          /* 7 r5 = p.x */
    KQVM_ABC(KQVM_OP_GETF, 6, 3, 1),          /* 8 r6 = p.y */
    KQVM_ABC(KQVM_OP_ADDL, 1, 1, 5),          /* 9 */
    KQVM_ABC(KQVM_OP_ADDL, 1, 1, 6),          /* 10 */
    KQVM_ABC(KQVM_OP_ADDLK, 2, 2, 1),         /* 11 i++ */
    KQVM_ASBX(KQVM_OP_JMP, 0, -11),           /* 12 goto 2 */
    KQVM_ABC(KQVM_OP_HALT, 1, 0, 0),          /* 13 */
};
static const kqvm_fn_t class_fns[] = { { class_main, 0, 14, 0, KQVM_TYPE_INT64, 1, 7, 0, 0, class_k, 1, NULL, 0, NULL, 0, NULL, 0 } };

/* ---- struct by value: v : Vec in slots 1 (tag) and 2 (payload); sum of a*b over i */
static const uint32_t struct_main[] = {
    KQVM_ASBX(KQVM_OP_LOADI, 3, 0),           /* 0 sum (int32 by first write) */
    KQVM_ASBX(KQVM_OP_LOADI, 4, 0),           /* 1 i */
    KQVM_ABC(KQVM_OP_JLEI, 0, 4, 9),          /* 2 if n <= i goto 12 */
    KQVM_ABC(KQVM_OP_SSETF, 1, 2, 4),         /* 3 v.a = i */
    KQVM_ABC(KQVM_OP_ADDIK, 5, 4, 3),         /* 4 r5 = i + 3 */
    KQVM_ABC(KQVM_OP_SSETF, 1, 3, 5),         /* 5 v.b = r5 */
    KQVM_ABC(KQVM_OP_SGETF, 6, 1, 2),         /* 6 r6 = v.a */
    KQVM_ABC(KQVM_OP_SGETF, 7, 1, 3),         /* 7 r7 = v.b */
    KQVM_ABC(KQVM_OP_MULI, 6, 6, 7),          /* 8 */
    KQVM_ABC(KQVM_OP_ADDI, 3, 3, 6),          /* 9 */
    KQVM_ABC(KQVM_OP_ADDLK, 4, 4, 1),         /* 10 */
    KQVM_ASBX(KQVM_OP_JMP, 0, -10),           /* 11 goto 2 */
    KQVM_ABC(KQVM_OP_HALT, 3, 0, 0),          /* 12 */
};
static const kqvm_fn_t struct_fns[] = { { struct_main, 0, 13, 0, KQVM_TYPE_INT32, 1, 8, 0, 0, NULL, 0, NULL, 0, NULL, 0, NULL, 0 } };

/* ---- array: a = newarr array<int64> n; a[i] = i*i; then sum a[i]; push 7; pop; len */
static const kqvm_slot_t array_k[] = { { KQVM_TYPE_UINT32, 0, { .u = ARR_I64 } } };
static const uint32_t array_main[] = {
    KQVM_ABC(KQVM_OP_MOVE, 2, 0, 0),          /* 0 r2 = n (the count operand cannot be slot 0: C = 0 means "fixed") */
    KQVM_ABC(KQVM_OP_NEWARR, 1, 0, 2),        /* 1 a = array<int64> of K[0]'s type, R[2] elements */
    KQVM_ASBX(KQVM_OP_LOADI, 2, 0),           /* 2 i */
    KQVM_ABC(KQVM_OP_JLEI, 0, 2, 4),          /* 3 if n <= i goto 8 */
    KQVM_ABC(KQVM_OP_MULL, 3, 2, 2),          /* 4 */
    KQVM_ABC(KQVM_OP_SETI, 1, 2, 3),          /* 5 a[i] = i*i */
    KQVM_ABC(KQVM_OP_ADDLK, 2, 2, 1),         /* 6 */
    KQVM_ASBX(KQVM_OP_JMP, 0, -5),            /* 7 goto 3 */
    KQVM_ASBX(KQVM_OP_LOADI, 4, 0),           /* 8 sum */
    KQVM_ASBX(KQVM_OP_LOADI, 2, 0),           /* 9 i */
    KQVM_ABC(KQVM_OP_LEN, 5, 1, 0),           /* 10 r5 = len(a) */
    KQVM_ABC(KQVM_OP_JLEI, 5, 2, 4),          /* 11 if len <= i goto 16 */
    KQVM_ABC(KQVM_OP_GETI, 3, 1, 2),          /* 12 */
    KQVM_ABC(KQVM_OP_ADDL, 4, 4, 3),          /* 13 */
    KQVM_ABC(KQVM_OP_ADDLK, 2, 2, 1),         /* 14 */
    KQVM_ASBX(KQVM_OP_JMP, 0, -5),            /* 15 goto 11 */
    KQVM_ASBX(KQVM_OP_LOADI, 6, 7),           /* 16 */
    KQVM_ABC(KQVM_OP_APUSH, 1, 6, 0),         /* 17 push 7 */
    KQVM_ABC(KQVM_OP_APUSH, 1, 6, 0),         /* 18 push 7 */
    KQVM_ABC(KQVM_OP_APOP, 7, 1, 0),          /* 19 r7 = pop */
    KQVM_ABC(KQVM_OP_LEN, 5, 1, 0),           /* 20 r5 = len */
    KQVM_ABC(KQVM_OP_CAP, 8, 1, 0),           /* 21 r8 = cap */
    KQVM_ABC(KQVM_OP_HALT, 4, 0, 0),          /* 22 */
};
static const kqvm_fn_t array_fns[] = { { array_main, 0, 23, 0, KQVM_TYPE_INT64, 1, 9, 0, 0, array_k, 1, NULL, 0, NULL, 0, NULL, 0 } };

/* ---- strings: s = K[0] ("ab") ++ K[1] ("cd"); len; code point 2; compare; eq */
static kqvm_slot_t string_k[3];
static const uint32_t string_main[] = {
    KQVM_ABX(KQVM_OP_LOADK, 0, 0),            /* 0 r0 = "ab" */
    KQVM_ABX(KQVM_OP_LOADK, 1, 1),            /* 1 r1 = "cd" */
    KQVM_ABC(KQVM_OP_SCAT, 2, 0, 1),          /* 2 r2 = "abcd" */
    KQVM_ABC(KQVM_OP_SLEN, 3, 2, 0),          /* 3 r3 = 4 */
    KQVM_ASBX(KQVM_OP_LOADI, 4, 2),           /* 4 */
    KQVM_ABC(KQVM_OP_SGET, 5, 2, 4),          /* 5 r5 = 'c' */
    KQVM_ABC(KQVM_OP_SCMP, 6, 0, 1),          /* 6 r6 = -1 */
    KQVM_ABX(KQVM_OP_LOADK, 7, 2),            /* 7 r7 = "abcd" (another object) */
    KQVM_ABC(KQVM_OP_EQR, 8, 2, 7),           /* 8 r8 = true (by content) */
    KQVM_ABC(KQVM_OP_LTS, 9, 0, 1),           /* 9 r9 = true */
    KQVM_ABC(KQVM_OP_LEN, 10, 2, 0),          /* 10 r10 = 4 */
    KQVM_ABC(KQVM_OP_HALT, 3, 0, 0),          /* 11 */
};
static const kqvm_fn_t string_fns[] = { { string_main, 0, 12, 0, KQVM_TYPE_INT64, 0, 11, 0, 0, string_k, 3, NULL, 0, NULL, 0, NULL, 0 } };

/* ---- natives: r1 = math.sqrt(r2 = 16.0) through the adapter, then pow(2, 10) */
#define MATH_SQRT 0x0001u
#define MATH_POW 0x0002u
static const kqvm_slot_t native_k[] = { { KQVM_TYPE_FLOAT64, 0, { .f = 16.0 } }, { KQVM_TYPE_FLOAT64, 0, { .f = 2.0 } }, { KQVM_TYPE_FLOAT64, 0, { .f = 10.0 } } };
static const uint32_t native_main[] = {
    KQVM_ABX(KQVM_OP_LOADK, 2, 0),            /* 0 r2 = 16.0 */
    KQVM_ABX(KQVM_OP_CALLN, 1, MATH_SQRT),    /* 1 r1 = sqrt(r2) */
    KQVM_AX(KQVM_OP_NOP, 1),                  /* 2 n = 1 */
    KQVM_ABX(KQVM_OP_LOADK, 4, 1),            /* 3 r4 = 2.0 */
    KQVM_ABX(KQVM_OP_LOADK, 5, 2),            /* 4 r5 = 10.0 */
    KQVM_ABX(KQVM_OP_CALLN, 3, MATH_POW),     /* 5 r3 = pow(r4, r5) */
    KQVM_AX(KQVM_OP_NOP, 2),                  /* 6 n = 2 */
    KQVM_ASBX(KQVM_OP_LOADI, 6, 0),
    KQVM_ABC(KQVM_OP_HALT, 6, 0, 0),
};
static const kqvm_fn_t native_fns[] = { { native_main, 0, 9, 0, KQVM_TYPE_INT64, 0, 7, 0, 0, native_k, 3, NULL, 0, NULL, 0, NULL, 0 } };

/* ---- the compare programs of the prototype (proto/kqvm_proto.c), for the measure ----
 * class: Point(x, y) with init and dot, two objects and a call per iteration;
 * fields are int32 at 8 and 12 (fields table entries 4 and 5). */
static const kqvm_field_t bench_fields[] = {
    { POINT_CLASS, 0, 8, KQVM_TYPE_INT64 }, { POINT_CLASS, 0, 16, KQVM_TYPE_INT64 },
    { VEC_STRUCT, 0, 0, KQVM_TYPE_INT32 }, { VEC_STRUCT, 0, 4, KQVM_TYPE_INT32 },
    { POINT_CLASS, 0, 8, KQVM_TYPE_INT32 }, { POINT_CLASS, 0, 12, KQVM_TYPE_INT32 },   /* 4, 5: the bench's int32 view */
    { VEC3_STRUCT, 0, 0, KQVM_TYPE_INT32 }, { VEC3_STRUCT, 0, 4, KQVM_TYPE_INT32 }, { VEC3_STRUCT, 0, 8, KQVM_TYPE_INT32 }, /* 6, 7, 8 */
};
/* struct: the prototype's struct2 program -- Vec3 by value in two slots, an array of
 * Vec3, dot(a, b) and bump(v, d) -> Vec3 as calls (fields 6, 7, 8 of the table). */
static const kqvm_slot_t struct_k[] = { { KQVM_TYPE_UINT32, 0, { .u = ARR_VEC3 } } };
static const uint32_t bstruct_main[] = {
    KQVM_ASBX(KQVM_OP_LOADI, 1, 0),           /* 0 acc */
    KQVM_ABC(KQVM_OP_NEWARR, 2, 0, 0),        /* 1 table = [] */
    KQVM_ASBX(KQVM_OP_LOADI, 3, 0),           /* 2 k */
    KQVM_ASBX(KQVM_OP_LOADI, 4, 16),          /* 3 */
    KQVM_ABC(KQVM_OP_JLEI, 4, 3, 8),          /* 4 fill: if 16 <= k goto 13 */
    KQVM_ABC(KQVM_OP_SSETF, 5, 6, 3),         /* 5 e.x = k   (e in r5-r6) */
    KQVM_ABC(KQVM_OP_ADDIK, 7, 3, 1),         /* 6 */
    KQVM_ABC(KQVM_OP_SSETF, 5, 7, 7),         /* 7 e.y = k + 1 */
    KQVM_ABC(KQVM_OP_ADDIK, 7, 3, 2),         /* 8 */
    KQVM_ABC(KQVM_OP_SSETF, 5, 8, 7),         /* 9 e.z = k + 2 */
    KQVM_ABC(KQVM_OP_APUSH, 2, 5, 0),         /* 10 table.append(e) */
    KQVM_ABC(KQVM_OP_ADDLK, 3, 3, 1),         /* 11 */
    KQVM_ASBX(KQVM_OP_JMP, 0, -9),            /* 12 goto 4 */
    KQVM_ASBX(KQVM_OP_LOADI, 8, 0),           /* 13 i = 0 */
    KQVM_ABC(KQVM_OP_JLEI, 0, 8, 26),         /* 14 loop: if n <= i goto 41 */
    KQVM_ABC(KQVM_OP_ANDLK, 9, 8, 15),        /* 15 px */
    KQVM_ABC(KQVM_OP_SHRLK, 10, 8, 4),        /* 16 */
    KQVM_ABC(KQVM_OP_ANDLK, 10, 10, 15),      /* 17 py */
    KQVM_ABC(KQVM_OP_SSETF, 12, 6, 9),        /* 18 p.x = px  (p in r12-r13) */
    KQVM_ABC(KQVM_OP_SSETF, 12, 7, 10),       /* 19 p.y = py */
    KQVM_ASBX(KQVM_OP_LOADI, 11, 3),          /* 20 */
    KQVM_ABC(KQVM_OP_SSETF, 12, 8, 11),       /* 21 p.z = 3 */
    KQVM_ABC(KQVM_OP_MOVE, 14, 12, 0),        /* 22 q = p (r14-r15) */
    KQVM_ABC(KQVM_OP_MOVE, 17, 14, 0),        /* 23 arg v = q at r17-r18 (call at r16) */
    KQVM_ASBX(KQVM_OP_LOADI, 19, 1),          /* 24 arg d = 1 */
    KQVM_ABX(KQVM_OP_CALLK, 16, 2),           /* 25 r16-r17 = bump(q, 1) */
    KQVM_ABC(KQVM_OP_ANDLK, 22, 8, 15),       /* 26 si */
    KQVM_ABC(KQVM_OP_ADDLK, 23, 8, 1),        /* 27 */
    KQVM_ABC(KQVM_OP_ANDLK, 23, 23, 15),      /* 28 di */
    KQVM_ABC(KQVM_OP_GETI, 20, 2, 22),        /* 29 s = table[si] (r20-r21) */
    KQVM_ABC(KQVM_OP_SETI, 2, 23, 16),        /* 30 table[di] = r */
    KQVM_ABC(KQVM_OP_SGETF, 24, 20, 6),       /* 31 s.x */
    KQVM_ABC(KQVM_OP_SGETF, 25, 16, 8),       /* 32 r.z */
    KQVM_ABC(KQVM_OP_ADDI, 26, 24, 25),       /* 33 w = s.x + r.z */
    KQVM_ABC(KQVM_OP_MOVE, 28, 12, 0),        /* 34 arg a = p (r28-r29, call at r27) */
    KQVM_ABC(KQVM_OP_MOVE, 30, 20, 0),        /* 35 arg b = s (r30-r31) */
    KQVM_ABX(KQVM_OP_CALLK, 27, 1),           /* 36 r27 = dot(p, s) */
    KQVM_ABC(KQVM_OP_ADDI, 1, 1, 27),         /* 37 */
    KQVM_ABC(KQVM_OP_ADDI, 1, 1, 26),         /* 38 */
    KQVM_ABC(KQVM_OP_ADDLK, 8, 8, 1),         /* 39 */
    KQVM_ASBX(KQVM_OP_JMP, 0, -27),           /* 40 goto 14 */
    KQVM_ABC(KQVM_OP_HALT, 1, 0, 0),          /* 41 */
};
static const uint32_t vec3_dot[] = {          /* dot(a: r0-r1, b: r2-r3) */
    KQVM_ABC(KQVM_OP_SGETF, 4, 0, 6), KQVM_ABC(KQVM_OP_SGETF, 5, 2, 6), KQVM_ABC(KQVM_OP_MULI, 6, 4, 5),
    KQVM_ABC(KQVM_OP_SGETF, 4, 0, 7), KQVM_ABC(KQVM_OP_SGETF, 5, 2, 7), KQVM_ABC(KQVM_OP_MULI, 4, 4, 5), KQVM_ABC(KQVM_OP_ADDI, 6, 6, 4),
    KQVM_ABC(KQVM_OP_SGETF, 4, 0, 8), KQVM_ABC(KQVM_OP_SGETF, 5, 2, 8), KQVM_ABC(KQVM_OP_MULI, 4, 4, 5), KQVM_ABC(KQVM_OP_ADDI, 6, 6, 4),
    KQVM_ABC(KQVM_OP_RET, 6, 0, 0),
};
static const uint32_t vec3_bump[] = {         /* bump(v: r0-r1, d: r2) -> r4-r5 */
    KQVM_ABC(KQVM_OP_SGETF, 3, 0, 6), KQVM_ABC(KQVM_OP_ADDI, 3, 3, 2), KQVM_ABC(KQVM_OP_SSETF, 4, 6, 3),
    KQVM_ABC(KQVM_OP_SGETF, 3, 0, 7), KQVM_ABC(KQVM_OP_SSETF, 4, 7, 3),
    KQVM_ABC(KQVM_OP_SGETF, 3, 0, 8), KQVM_ABC(KQVM_OP_SUBI, 3, 3, 2), KQVM_ABC(KQVM_OP_SSETF, 4, 8, 3),
    KQVM_ABC(KQVM_OP_RET, 4, 0, 0),
};
static const kqvm_fn_t bstruct_fns[] = {
    { bstruct_main, 0, 42, 0, KQVM_TYPE_INT32, 1, 32, 0, 0, struct_k, 1, NULL, 0, NULL, 0, NULL, 0 },
    { vec3_dot, 42, 12, 0, KQVM_TYPE_INT32, 4, 7, 0, 0, NULL, 0, NULL, 0, NULL, 0, NULL, 0 },
    { vec3_bump, 54, 9, 0, VEC3_STRUCT, 3, 6, 1 /* ret_slots */, 0, NULL, 0, NULL, 0, NULL, 0, NULL, 0 },
};

/* string: a builder of n "x" (text natives 0x070F new, 0x0710 append, 0x0711 build: its bytes an
 * array<uint8> of the heap), then the sum of its code points */
static kqvm_slot_t bstring_k[1];
static const uint32_t bstring_main[] = {
    KQVM_ABX(KQVM_OP_CALLN, 1, 0x070F),  KQVM_AX(KQVM_OP_NOP, 0),         /* 0-1 sb = new builder */
    KQVM_ASBX(KQVM_OP_LOADI, 2, 0),                                        /* 2 k */
    KQVM_ABC(KQVM_OP_JLEI, 0, 2, 6),                                       /* 3 if n <= k goto 10 */
    KQVM_ABC(KQVM_OP_MOVE, 4, 1, 0), KQVM_ABX(KQVM_OP_LOADK, 5, 0),        /* 4-5 args: sb, "x" */
    KQVM_ABX(KQVM_OP_CALLN, 3, 0x0710), KQVM_AX(KQVM_OP_NOP, 2),         /* 6-7 append */
    KQVM_ABC(KQVM_OP_ADDLK, 2, 2, 1),                                      /* 8 */
    KQVM_ASBX(KQVM_OP_JMP, 0, -7),                                         /* 9 goto 3 */
    KQVM_ABC(KQVM_OP_MOVE, 4, 1, 0),                                       /* 10 */
    KQVM_ABX(KQVM_OP_CALLN, 3, 0x0711), KQVM_AX(KQVM_OP_NOP, 1),         /* 11-12 s = build(sb) */
    KQVM_ASBX(KQVM_OP_LOADI, 4, 0),                                        /* 13 sum */
    KQVM_ASBX(KQVM_OP_LOADI, 5, 0),                                        /* 14 i */
    KQVM_ABC(KQVM_OP_SLEN, 6, 3, 0),                                       /* 15 len (re-read, as the source does) */
    KQVM_ABC(KQVM_OP_JLEI, 6, 5, 4),                                       /* 16 if len <= i goto 21 */
    KQVM_ABC(KQVM_OP_SGET, 7, 3, 5),                                       /* 17 c = s[i] */
    KQVM_ABC(KQVM_OP_ADDL, 4, 4, 7),                                       /* 18 */
    KQVM_ABC(KQVM_OP_ADDLK, 5, 5, 1),                                      /* 19 */
    KQVM_ASBX(KQVM_OP_JMP, 0, -6),                                         /* 20 goto 15 */
    KQVM_ABC(KQVM_OP_HALT, 4, 0, 0),                                       /* 21 */
};
static const kqvm_fn_t bstring_fns[] = { { bstring_main, 0, 22, 0, KQVM_TYPE_INT64, 1, 8, 0, 0, bstring_k, 1, NULL, 0, NULL, 0, NULL, 0 } };

/* map: m[i] = i for i < n, then sum of m[j] for j in m (natives 0x0510 create,
 * 0x0512 put, 0x0514 contains, 0x0513 get) */
static const uint32_t bmap_main[] = {
    KQVM_ASBX(KQVM_OP_LOADI, 2, 0), KQVM_ABX(KQVM_OP_CALLN, 1, 0x0510), KQVM_AX(KQVM_OP_NOP, 1),  /* 0-2 m = map(0) */
    KQVM_ASBX(KQVM_OP_LOADI, 2, 0),                                        /* 3 i */
    KQVM_ABC(KQVM_OP_JLEI, 0, 2, 7),                                       /* 4 if n <= i goto 12 */
    KQVM_ABC(KQVM_OP_MOVE, 4, 1, 0), KQVM_ABC(KQVM_OP_MOVE, 5, 2, 0), KQVM_ABC(KQVM_OP_MOVE, 6, 2, 0),  /* 5-7 */
    KQVM_ABX(KQVM_OP_CALLN, 3, 0x0512), KQVM_AX(KQVM_OP_NOP, 3),         /* 8-9 put(m, i, i) */
    KQVM_ABC(KQVM_OP_ADDLK, 2, 2, 1),                                      /* 10 */
    KQVM_ASBX(KQVM_OP_JMP, 0, -8),                                         /* 11 goto 4 */
    KQVM_ASBX(KQVM_OP_LOADI, 7, 0),                                        /* 12 sum */
    KQVM_ASBX(KQVM_OP_LOADI, 8, 0),                                        /* 13 j */
    KQVM_ABC(KQVM_OP_JLEI, 0, 8, 12),                                      /* 14 if n <= j goto 27 */
    KQVM_ABC(KQVM_OP_MOVE, 4, 1, 0), KQVM_ABC(KQVM_OP_MOVE, 5, 8, 0),      /* 15-16 */
    KQVM_ABX(KQVM_OP_CALLN, 3, 0x0514), KQVM_AX(KQVM_OP_NOP, 2),         /* 17-18 r3 = contains(m, j) */
    KQVM_ABC(KQVM_OP_JZ, 3, 0, 0) | ((uint32_t)(32767 + 4) << 16),         /* 19 if !r3 goto 24 */
    KQVM_ABC(KQVM_OP_MOVE, 4, 1, 0), KQVM_ABC(KQVM_OP_MOVE, 5, 8, 0),      /* 20-21 */
    KQVM_ABX(KQVM_OP_CALLN, 3, 0x0513), KQVM_AX(KQVM_OP_NOP, 2),         /* 22-23 r3 = get(m, j) (an ADDRESS holding the value) */
    KQVM_ABC(KQVM_OP_ADDL, 7, 7, 3),                                       /* 24 sum += r3 */
    KQVM_ABC(KQVM_OP_ADDLK, 8, 8, 1),                                      /* 25 */
    KQVM_ASBX(KQVM_OP_JMP, 0, -13),                                        /* 26 goto 14 */
    KQVM_ABC(KQVM_OP_HALT, 7, 0, 0),                                       /* 27 */
};
static const kqvm_fn_t bmap_fns[] = { { bmap_main, 0, 28, 0, KQVM_TYPE_INT64, 1, 9, 0, 0, NULL, 0, NULL, 0, NULL, 0, NULL, 0 } };
static const uint32_t bclass_main[] = {
    KQVM_ASBX(KQVM_OP_LOADI, 1, 0),           /* 0 acc = 0 (int32) */
    KQVM_ASBX(KQVM_OP_LOADI, 2, 0),           /* 1 i = 0 */
    KQVM_ABC(KQVM_OP_JLEI, 0, 2, 17),         /* 2 if n <= i goto 20 */
    KQVM_ABX(KQVM_OP_NEWOBJ, 3, 0),           /* 3 p = new Point */
    KQVM_ABC(KQVM_OP_MOVE, 5, 3, 0),          /* 4 self at r5 (call at r4) */
    KQVM_ABC(KQVM_OP_ANDLK, 6, 2, 15),        /* 5 x = i & 15 */
    KQVM_ABC(KQVM_OP_SHRLK, 7, 2, 4),         /* 6 y = i >> 4 */
    KQVM_ABC(KQVM_OP_ANDLK, 7, 7, 15),        /* 7 y &= 15 */
    KQVM_ABX(KQVM_OP_CALLK, 4, 1),            /* 8 Point.init(p, x, y) */
    KQVM_ABX(KQVM_OP_NEWOBJ, 8, 0),           /* 9 q = new Point */
    KQVM_ABC(KQVM_OP_MOVE, 10, 8, 0),         /* 10 self at r10 (call at r9) */
    KQVM_ASBX(KQVM_OP_LOADI, 11, 3),          /* 11 */
    KQVM_ASBX(KQVM_OP_LOADI, 12, 4),          /* 12 */
    KQVM_ABX(KQVM_OP_CALLK, 9, 1),            /* 13 Point.init(q, 3, 4) */
    KQVM_ABC(KQVM_OP_MOVE, 14, 3, 0),         /* 14 self = p at r14 (call at r13) */
    KQVM_ABC(KQVM_OP_MOVE, 15, 8, 0),         /* 15 other = q */
    KQVM_ABX(KQVM_OP_CALLK, 13, 2),           /* 16 r13 = p.dot(q) */
    KQVM_ABC(KQVM_OP_ADDI, 1, 1, 13),         /* 17 acc += r13 */
    KQVM_ABC(KQVM_OP_ADDLK, 2, 2, 1),         /* 18 i++ */
    KQVM_ASBX(KQVM_OP_JMP, 0, -18),           /* 19 goto 2 */
    KQVM_ABC(KQVM_OP_HALT, 1, 0, 0),          /* 20 */
};
static const uint32_t bpoint_init[] = {       /* init(self, x, y) */
    KQVM_ABC(KQVM_OP_SETF, 0, 4, 1),
    KQVM_ABC(KQVM_OP_SETF, 0, 5, 2),
    KQVM_ABC(KQVM_OP_RET0, 0, 0, 0),
};
static const uint32_t bpoint_dot[] = {        /* dot(self, other) -> self.x*other.x + self.y*other.y */
    KQVM_ABC(KQVM_OP_GETF, 2, 0, 4),
    KQVM_ABC(KQVM_OP_GETF, 3, 1, 4),
    KQVM_ABC(KQVM_OP_MULI, 2, 2, 3),
    KQVM_ABC(KQVM_OP_GETF, 3, 0, 5),
    KQVM_ABC(KQVM_OP_GETF, 4, 1, 5),
    KQVM_ABC(KQVM_OP_MULI, 3, 3, 4),
    KQVM_ABC(KQVM_OP_ADDI, 0, 2, 3),
    KQVM_ABC(KQVM_OP_RET, 0, 0, 0),
};
static const kqvm_fn_t bclass_fns[] = {
    { bclass_main, 0, 21, 0, KQVM_TYPE_INT32, 1, 16, 0, 0, class_k, 1, NULL, 0, NULL, 0, NULL, 0 },
    { bpoint_init, 21, 3, 0, KQVM_TYPE_NONE, 3, 3, 0, 0, NULL, 0, NULL, 0, NULL, 0, NULL, 0 },
    { bpoint_dot, 24, 8, 0, KQVM_TYPE_INT32, 2, 5, 0, 0, NULL, 0, NULL, 0, NULL, 0, NULL, 0 },
};
/* the same class program with virtual calls: init is vtable slot 0, dot slot 1 */
static const uint32_t vclass_main[] = {
    KQVM_ASBX(KQVM_OP_LOADI, 1, 0), KQVM_ASBX(KQVM_OP_LOADI, 2, 0), KQVM_ABC(KQVM_OP_JLEI, 0, 2, 17),
    KQVM_ABX(KQVM_OP_NEWOBJ, 3, 0), KQVM_ABC(KQVM_OP_MOVE, 5, 3, 0), KQVM_ABC(KQVM_OP_ANDLK, 6, 2, 15),
    KQVM_ABC(KQVM_OP_SHRLK, 7, 2, 4), KQVM_ABC(KQVM_OP_ANDLK, 7, 7, 15),
    KQVM_ABX(KQVM_OP_CALLM, 4, 0),            /* 8 p.init(x, y) through the vtable */
    KQVM_ABX(KQVM_OP_NEWOBJ, 8, 0), KQVM_ABC(KQVM_OP_MOVE, 10, 8, 0), KQVM_ASBX(KQVM_OP_LOADI, 11, 3), KQVM_ASBX(KQVM_OP_LOADI, 12, 4),
    KQVM_ABX(KQVM_OP_CALLM, 9, 0),            /* 13 q.init(3, 4) */
    KQVM_ABC(KQVM_OP_MOVE, 14, 3, 0), KQVM_ABC(KQVM_OP_MOVE, 15, 8, 0),
    KQVM_ABX(KQVM_OP_CALLM, 13, 1),           /* 16 r13 = p.dot(q) */
    KQVM_ABC(KQVM_OP_ADDI, 1, 1, 13), KQVM_ABC(KQVM_OP_ADDLK, 2, 2, 1), KQVM_ASBX(KQVM_OP_JMP, 0, -18),
    KQVM_ABC(KQVM_OP_HALT, 1, 0, 0),
};
static const kqvm_fn_t vclass_fns[] = {
    { vclass_main, 0, 21, 0, KQVM_TYPE_INT32, 1, 16, 0, 0, class_k, 1, NULL, 0, NULL, 0, NULL, 0 },
    { bpoint_init, 21, 3, S_POINT_INIT, KQVM_TYPE_NONE, 3, 3, 0, 0, NULL, 0, NULL, 0, NULL, 0, NULL, 0 },
    { bpoint_dot, 24, 8, S_POINT_DOT, KQVM_TYPE_INT32, 2, 5, 0, 0, NULL, 0, NULL, 0, NULL, 0, NULL, 0 },
};
/* callr: r1 = (loadfn dot)(p, q) with p, q from newobj + init */
static const uint32_t rclass_main[] = {
    KQVM_ABX(KQVM_OP_NEWOBJ, 3, 0), KQVM_ABC(KQVM_OP_MOVE, 5, 3, 0), KQVM_ASBX(KQVM_OP_LOADI, 6, 2), KQVM_ASBX(KQVM_OP_LOADI, 7, 5),
    KQVM_ABX(KQVM_OP_CALLK, 4, 1),            /* 4 init(p, 2, 5) */
    KQVM_ABX(KQVM_OP_LOADFN, 8, 2),           /* 5 r8 = &dot */
    KQVM_ABC(KQVM_OP_MOVE, 10, 3, 0), KQVM_ABC(KQVM_OP_MOVE, 11, 3, 0),
    KQVM_ABC(KQVM_OP_CALLR, 9, 8, 0),         /* 8 r9 = dot(p, p) = 4 + 25 */
    KQVM_ABC(KQVM_OP_MOVE, 10, 3, 0),         /* 9 (dot computed its result in its r0 = our r10) */
    KQVM_ABX(KQVM_OP_ISTYPE, 10, 0),          /* 10 r10 = p is Point */
    KQVM_ABX(KQVM_OP_ISFROM, 11, 0),          /* 10 r11 = p isfrom Point */
    KQVM_ABX(KQVM_OP_LOADK, 12, 1),           /* 11 r12 = 7.9 */
    KQVM_ABX(KQVM_OP_CAST, 12, 2),            /* 12 r12 = cast<int32>(7.9) = 7 */
    KQVM_ABC(KQVM_OP_HALT, 9, 0, 0),
};
static const kqvm_slot_t rclass_k[] = { { KQVM_TYPE_UINT32, 0, { .u = POINT_CLASS } }, { KQVM_TYPE_FLOAT64, 0, { .f = 7.9 } }, { KQVM_TYPE_UINT32, 0, { .u = KQVM_TYPE_INT32 } } };
static const kqvm_fn_t rclass_fns[] = {
    { rclass_main, 0, 15, 0, KQVM_TYPE_INT32, 0, 13, 0, 0, rclass_k, 3, NULL, 0, NULL, 0, NULL, 0 },
    { bpoint_init, 15, 3, S_POINT_INIT, KQVM_TYPE_NONE, 3, 3, 0, 0, NULL, 0, NULL, 0, NULL, 0, NULL, 0 },
    { bpoint_dot, 18, 8, S_POINT_DOT, KQVM_TYPE_INT32, 2, 5, 0, 0, NULL, 0, NULL, 0, NULL, 0, NULL, 0 },
};

/* array: append n ints, then sum them */
static const uint32_t barray_main[] = {
    KQVM_ASBX(KQVM_OP_LOADI, 6, 0),           /* 0 r6 = 0: the count operand of newarr */
    KQVM_ABC(KQVM_OP_NEWARR, 1, 0, 6),        /* 1 a = [] */
    KQVM_ASBX(KQVM_OP_LOADI, 2, 0),           /* 2 i = 0 */
    KQVM_ABC(KQVM_OP_JLEI, 0, 2, 3),          /* 3 if n <= i goto 7 */
    KQVM_ABC(KQVM_OP_APUSH, 1, 2, 0),         /* 4 a.append(i) */
    KQVM_ABC(KQVM_OP_ADDLK, 2, 2, 1),         /* 5 */
    KQVM_ASBX(KQVM_OP_JMP, 0, -4),            /* 6 goto 3 */
    KQVM_ASBX(KQVM_OP_LOADI, 3, 0),           /* 7 sum = 0 */
    KQVM_ASBX(KQVM_OP_LOADI, 4, 0),           /* 8 j = 0 */
    KQVM_ABC(KQVM_OP_JLEI, 0, 4, 4),          /* 9 if n <= j goto 14 */
    KQVM_ABC(KQVM_OP_GETI, 5, 1, 4),          /* 10 t = a[j] */
    KQVM_ABC(KQVM_OP_ADDL, 3, 3, 5),          /* 11 */
    KQVM_ABC(KQVM_OP_ADDLK, 4, 4, 1),         /* 12 */
    KQVM_ASBX(KQVM_OP_JMP, 0, -5),            /* 13 goto 9 */
    KQVM_ABC(KQVM_OP_HALT, 3, 0, 0),          /* 14 */
};
static const kqvm_fn_t barray_fns[] = { { barray_main, 0, 15, 0, KQVM_TYPE_INT64, 1, 7, 0, 0, array_k, 1, NULL, 0, NULL, 0, NULL, 0 } };

/* ---- the rest of the array and string families, clone and memcpy ----------------
 * a = [10, 20, 30]; insert a, 1, 15 -> [10 15 20 30]; remove a, 0 -> [15 20 30];
 * b = aclone a; r = getrange a, 1, 3 -> [20 30]; setrange b, 0, 2, r -> b = [20 30 30];
 * acopy c (= aclone a), r -> c = [20 30]; p = itemaddr a, 2 (address of 30);
 * s = sslice "abcd", 1, 3 -> "bc"; buf = newstr 8; scopy buf, s; sset buf, 2, 'z' -> "bcz";
 * q = clone(Point{x=5}); q.x = 6 (the original keeps 5); memcpy */
static kqvm_slot_t rest_k[3];
static const uint32_t rest_main[] = {
    KQVM_ASBX(KQVM_OP_LOADI, 20, 0),          /* 0 */
    KQVM_ABC(KQVM_OP_NEWARR, 1, 0, 20),       /* 1 a = [] (K[0] = array<int64>) */
    KQVM_ASBX(KQVM_OP_LOADI, 2, 10), KQVM_ABC(KQVM_OP_APUSH, 1, 2, 0),      /* 2-3 */
    KQVM_ASBX(KQVM_OP_LOADI, 2, 20), KQVM_ABC(KQVM_OP_APUSH, 1, 2, 0),      /* 4-5 */
    KQVM_ASBX(KQVM_OP_LOADI, 2, 30), KQVM_ABC(KQVM_OP_APUSH, 1, 2, 0),      /* 6-7 */
    KQVM_ASBX(KQVM_OP_LOADI, 3, 1), KQVM_ASBX(KQVM_OP_LOADI, 2, 15),
    KQVM_ABC(KQVM_OP_AINSERT, 1, 3, 2),       /* 10 insert a, 1, 15 */
    KQVM_ASBX(KQVM_OP_LOADI, 3, 0), KQVM_ABC(KQVM_OP_AREMOVE, 1, 3, 0),     /* 11-12 remove a, 0 */
    KQVM_ABC(KQVM_OP_ACLONE, 4, 1, 0),        /* 13 b = aclone a */
    KQVM_ASBX(KQVM_OP_LOADI, 5, 1), KQVM_ASBX(KQVM_OP_LOADI, 6, 3),
    KQVM_ABC(KQVM_OP_AGETRANGE, 7, 1, 5), KQVM_AX(KQVM_OP_NOP, 6),         /* 16-17 r = a[1:3] */
    KQVM_ASBX(KQVM_OP_LOADI, 5, 0), KQVM_ASBX(KQVM_OP_LOADI, 6, 2),
    KQVM_ABC(KQVM_OP_ASETRANGE, 4, 5, 6), KQVM_AX(KQVM_OP_NOP, 7),         /* 20-21 b[0:2] = r */
    KQVM_ABC(KQVM_OP_ACLONE, 8, 1, 0),        /* 22 c = aclone a */
    KQVM_ABC(KQVM_OP_ACOPY, 8, 7, 0),         /* 23 c <- r */
    KQVM_ASBX(KQVM_OP_LOADI, 5, 2), KQVM_ABC(KQVM_OP_AITEMADDR, 9, 1, 5),  /* 24-25 p = &a[2] */
    KQVM_ABX(KQVM_OP_LOADK, 10, 1),           /* 26 r10 = "abcd" */
    KQVM_ASBX(KQVM_OP_LOADI, 5, 1), KQVM_ASBX(KQVM_OP_LOADI, 6, 3),
    KQVM_ABC(KQVM_OP_SSLICE, 11, 10, 5), KQVM_AX(KQVM_OP_NOP, 6),          /* 29-30 s = "bc" */
    KQVM_ASBX(KQVM_OP_LOADI, 5, 8), KQVM_ABC(KQVM_OP_NEWSTR, 12, 5, 0),     /* 31-32 buf = newstr 8 */
    KQVM_ABC(KQVM_OP_SCOPY, 12, 11, 0),       /* 33 buf <- "bc" */
    KQVM_ASBX(KQVM_OP_LOADI, 5, 2), KQVM_ASBX(KQVM_OP_LOADI, 6, 'z'),
    KQVM_ABC(KQVM_OP_SSET, 12, 5, 6),         /* 36 buf[2] = 'z' */
    KQVM_ABX(KQVM_OP_NEWOBJ, 13, 2),          /* 37 o = new Point (K[2]) */
    KQVM_ASBX(KQVM_OP_LOADI, 5, 5), KQVM_ABC(KQVM_OP_SETF, 13, 0, 5),      /* 38-39 o.x = 5 */
    KQVM_ABC(KQVM_OP_CLONE, 14, 13, 0),       /* 40 q = clone o */
    KQVM_ASBX(KQVM_OP_LOADI, 5, 6), KQVM_ABC(KQVM_OP_SETF, 14, 0, 5),      /* 41-42 q.x = 6 */
    KQVM_ABC(KQVM_OP_GETF, 15, 13, 0),        /* 43 r15 = o.x (5) */
    KQVM_ABC(KQVM_OP_GETF, 16, 14, 0),        /* 44 r16 = q.x (6) */
    KQVM_ABC(KQVM_OP_LEN, 17, 1, 0),          /* 45 len a = 3 */
    KQVM_ABC(KQVM_OP_HALT, 17, 0, 0),         /* 46 */
};
static const kqvm_fn_t rest_fns[] = { { rest_main, 0, 47, 0, KQVM_TYPE_INT64, 0, 21, 0, 0, rest_k, 3, NULL, 0, NULL, 0, NULL, 0 } };

/* ---- globals: g0 (int64 in BSS) += n; g1 (int32) = 7 */
static const uint32_t global_main[] = {
    KQVM_ABX(KQVM_OP_LOADG, 1, 0),            /* 0 r1 = g0 */
    KQVM_ABC(KQVM_OP_ADDL, 1, 1, 0),          /* 1 */
    KQVM_ABX(KQVM_OP_STOREG, 1, 0),           /* 2 g0 = r1 */
    KQVM_ASBX(KQVM_OP_LOADI, 2, 7),           /* 3 */
    KQVM_ABX(KQVM_OP_STOREG, 2, 1),           /* 4 g1 = 7 */
    KQVM_ABX(KQVM_OP_LOADG, 3, 1),            /* 5 r3 = g1 */
    KQVM_ABC(KQVM_OP_HALT, 3, 0, 0),
};
static const kqvm_fn_t global_fns[] = { { global_main, 0, 7, 0, KQVM_TYPE_INT64, 1, 4, 0, 0, NULL, 0, NULL, 0, NULL, 0, NULL, 0 } };

/* `test_vm_objects <class|array> <n>`: the prototype's program at that size, its
 * result printed, for timing against bin/kqvm_proto class|array n. */
static int run_bench(const char* which, int64_t n) {
    kqvm_vm_t vm;
    kqvm_prog_t prog;
    memset(&prog, 0, sizeof prog);
    prog.rtti = &g_rtti;
    prog.fields = bench_fields;
    prog.field_count = 9;
    if (strcmp(which, "class") == 0) { prog.fns = bclass_fns; prog.fn_count = 3; }
    else if (strcmp(which, "vclass") == 0) { prog.fns = vclass_fns; prog.fn_count = 3; }
    else if (strcmp(which, "struct") == 0) { prog.fns = bstruct_fns; prog.fn_count = 3; }
    else if (strcmp(which, "string") == 0) { prog.fns = bstring_fns; prog.fn_count = 1; }
    else if (strcmp(which, "map") == 0) { prog.fns = bmap_fns; prog.fn_count = 1; }
    else { prog.fns = barray_fns; prog.fn_count = 1; }
    if (!kqvm_vm_init(&vm, &g_cpu, &prog)) {
        printf("kqvm_vm_init failed\n");
        return 1;
    }
    vm.stack[0].tag = KQVM_TYPE_INT64;
    vm.stack[0].v.i = n;
    const char* lim = getenv("KQVM_MAX_STEPS");   /* debugging aid: stop after that many steps and say where */
    kqvm_status_t st = kqvm_vm_run(&vm, lim != NULL ? (uint64_t)strtoull(lim, NULL, 10) : 0);
    if (st != KQVM_STATUS_HALTED) {
        printf("status %d, fault opcode 0x%02X at word %ld of fn %ld, depth %zu\n", (int)st, vm.fault_opcode,
               (long)(vm.pc - vm.fn->code - 1), (long)(vm.fn - prog.fns), vm.depth);
        for (unsigned k = 0; k < vm.fn->frame_size; k++) printf("  r%u: tag %u = %lld\n", k, vm.base[k].tag, (long long)vm.base[k].v.i);
        return 1;
    }
    int is_acc = strncmp(which, "class", 5) == 0 || strcmp(which, "vclass") == 0 || strcmp(which, "struct") == 0;
    long long result = is_acc ? g_cpu.halt_code
                     : strcmp(which, "string") == 0 ? kqvm_vm_root_slot(&vm, 4).v.i
                     : strcmp(which, "map") == 0 ? kqvm_vm_root_slot(&vm, 7).v.i
                     : kqvm_vm_root_slot(&vm, 3).v.i;
    printf("%s=%lld\n", is_acc ? "acc" : "sum", result);
    kqvm_vm_free(&vm);
    return 0;
}

/* ---- V1b: a composite copied past the slot region faults ----------------------------
 * v : Vec tagged in slot 1 by `ssetf`; then `move r7, r1` (2 slots: 7 and 8) or `ssetf` on slot 7
 * (its payload in slot 8). With the region cut to the 8 slots of the frame, both fault; with the
 * whole region, both run to their halt. */
static const uint32_t v1b_move[] = {
    KQVM_ASBX(KQVM_OP_LOADI, 4, 3), KQVM_ABC(KQVM_OP_SSETF, 1, 2, 4), KQVM_ABC(KQVM_OP_MOVE, 7, 1, 0), KQVM_ABC(KQVM_OP_HALT, 4, 0, 0),
};
static const uint32_t v1b_field[] = {
    KQVM_ASBX(KQVM_OP_LOADI, 4, 3), KQVM_ABC(KQVM_OP_SSETF, 7, 2, 4), KQVM_ABC(KQVM_OP_HALT, 4, 0, 0),
};
static const kqvm_fn_t v1b_move_fns[] = { { v1b_move, 0, 4, 0, KQVM_TYPE_INT32, 0, 8, 0, 0, NULL, 0, NULL, 0, NULL, 0, NULL, 0 } };
static const kqvm_fn_t v1b_field_fns[] = { { v1b_field, 0, 3, 0, KQVM_TYPE_INT32, 0, 8, 0, 0, NULL, 0, NULL, 0, NULL, 0, NULL, 0 } };

static void test_v1b(const kqvm_fn_t* fns, const char* what) {
    for (int cut = 0; cut <= 1; cut++) {
        kqvm_prog_t prog;
        memset(&prog, 0, sizeof prog);
        prog.fns = fns; prog.fn_count = 1; prog.entry = 0;
        prog.rtti = &g_rtti; prog.fields = fields; prog.field_count = 4;
        kqvm_vm_t vm;
        if (!kqvm_vm_init(&vm, &g_cpu, &prog)) { CHECK(0, "%s: init", what); return; }
        if (cut) vm.stack_slots = 8;                     /* the region is the frame: slot 8 is past it */
        kqvm_status_t st = kqvm_vm_run(&vm, 0);
        if (cut) CHECK(st == KQVM_STATUS_FAULTED, "%s: a composite past the slot region: status %d", what, (int)st);
        else CHECK(st == KQVM_STATUS_HALTED && g_cpu.halt_code == 3, "%s: the whole region: status %d halt %d", what, (int)st, g_cpu.halt_code);
        kqvm_vm_free(&vm);
    }
}

int main(int argc, char** argv) {
    size_t heap = (argc == 3) ? ((size_t)1 << 30) : (8u << 20);   /* the bench appends millions */
    if (!kqvm_mem_init(&g_mem, heap, 1u << 20)) {
        printf("FAIL: kqvm_mem_init\n");
        return 1;
    }
    if (!kqvm_rtti_init(&g_rtti, 16)) {
        printf("FAIL: kqvm_rtti_init\n");
        return 1;
    }
    kqvm_rtti_reserve_strings(&g_rtti, S_COUNT);
    for (unsigned i = 0; i < S_COUNT; i++) {
        kqvm_rtti_set_string(&g_rtti, i, (const uint8_t*)rtti_strings[i], (uint32_t)strlen(rtti_strings[i]));
    }
    kqvm_type_id_t point_fields[2] = { KQVM_TYPE_INT64, KQVM_TYPE_INT64 };
    kqvm_type_id_t vec_fields[2] = { KQVM_TYPE_INT32, KQVM_TYPE_INT32 };
    kqvm_type_id_t vec3_fields[3] = { KQVM_TYPE_INT32, KQVM_TYPE_INT32, KQVM_TYPE_INT32 };
    kqvm_method_desc_t point_methods[2];
    memset(point_methods, 0, sizeof point_methods);
    point_methods[0].name_idx = S_INIT; point_methods[0].modifiers = KQVM_MODIFIER_VIRTUAL;
    point_methods[1].name_idx = S_DOT; point_methods[1].modifiers = KQVM_MODIFIER_VIRTUAL;
    CHECK(kqvm_rtti_set_class(&g_rtti, POINT_CLASS, S_POINT, NULL, 0, point_fields, 2, point_methods, 2), "set_class");
    CHECK(kqvm_rtti_set_struct(&g_rtti, VEC_STRUCT, 0, vec_fields, 2), "set_struct");
    CHECK(kqvm_rtti_set_struct(&g_rtti, VEC3_STRUCT, 0, vec3_fields, 3), "set_struct vec3");
    kqvm_rtti_set_array(&g_rtti, ARR_I64, KQVM_TYPE_INT64, 0);
    kqvm_rtti_set_array(&g_rtti, ARR_VEC3, VEC3_STRUCT, 0);
    kqvm_rtti_set_array(&g_rtti, ARR_U8, KQVM_TYPE_UINT8, 0);
    /* the map natives' four types, as base/map.kqa declares them (map_natives.c's header) */
    kqvm_type_id_t map_header_fields[6] = { KQVM_TYPE_ADDRESS, KQVM_TYPE_INT32, KQVM_TYPE_INT32, KQVM_TYPE_ADDRESS,
                                           KQVM_TYPE_INT32, KQVM_TYPE_INT32 };
    kqvm_type_id_t map_entry_fields[5] = { KQVM_TYPE_ADDRESS, KQVM_TYPE_ADDRESS, KQVM_TYPE_INT32, KQVM_TYPE_INT32,
                                          KQVM_TYPE_INT32 };
    CHECK(kqvm_rtti_set_struct(&g_rtti, MAP_HEADER, S_MAP_HEADER, map_header_fields, 6), "map header type");
    CHECK(kqvm_rtti_set_struct(&g_rtti, MAP_ENTRY, S_MAP_ENTRY, map_entry_fields, 5), "map entry type");
    kqvm_rtti_set_array(&g_rtti, MAP_BUCKETS, MAP_ENTRY, 0);
    kqvm_rtti_set_type_name(&g_rtti, MAP_BUCKETS, S_MAP_BUCKETS);
    kqvm_rtti_set_array(&g_rtti, MAP_KEYS, KQVM_TYPE_STRING, 0);
    kqvm_rtti_set_type_name(&g_rtti, MAP_KEYS, S_MAP_KEYS);
    CHECK(kqvm_rtti_type_size(&g_rtti, MAP_ENTRY) == KQVM_MAP_ENTRY_SIZE && kqvm_rtti_type_size(&g_rtti, MAP_HEADER) == KQVM_MAP_HEADER_SIZE, "map layouts %u %u",
          kqvm_rtti_type_size(&g_rtti, MAP_ENTRY), kqvm_rtti_type_size(&g_rtti, MAP_HEADER));
    /* two globals in the heap region's first bytes stand for BSS: the test owns the memory */
    kqvm_global_desc_t globals[2] = { { 64, KQVM_TYPE_INT64, 8, 0, 0 }, { 72, KQVM_TYPE_INT32, 4, 0, 0 } };
    g_rtti.globals = globals;
    g_rtti.global_count = 2;
    kqvm_rtti_freeze(&g_rtti);
    kqvm_cpu_init(&g_cpu, &g_mem, &g_rtti);
    /* the K[] strings of these in-memory programs live in the heap, where a real
     * program's live in the pool: root them, as the pool is (a native root each) */
    bstring_k[0].tag = KQVM_TYPE_STRING; bstring_k[0].v.u = kqvm_cpu_alloc_string_result(&g_cpu, "x", 1);
    kqvm_cpu_root_push(&g_cpu, bstring_k[0].v.u);
    if (argc == 3) {
        return run_bench(argv[1], strtoll(argv[2], NULL, 10));
    }
    kqvm_vm_t vm;
    kqvm_prog_t prog;
    memset(&prog, 0, sizeof prog);

    /* class: sum over i < 100 of (i + 2i) = 3 * 4950 = 14850 */
    int64_t n100 = 100;
    prog.fns = class_fns; prog.fn_count = 1; prog.entry = 0;
    kqvm_status_t st = run_program(&vm, &prog, &n100, 1);
    CHECK(st == KQVM_STATUS_HALTED, "class: status %d fault 0x%02X at word %ld", (int)st, vm.fault_opcode, (long)(vm.pc - vm.fn->code - 1));
    CHECK(g_cpu.halt_code == 14850, "class: %d", g_cpu.halt_code);
    CHECK(kqvm_vm_root_slot(&vm, 3).tag == POINT_CLASS, "class: tag of p %u", kqvm_vm_root_slot(&vm, 3).tag);
    kqvm_vm_free(&vm);

    /* struct: sum of i*(i+3) for i < 10 = 285 + 135 = 420 */
    int64_t n10 = 10;
    prog.fns = struct_fns;
    st = run_program(&vm, &prog, &n10, 1);
    CHECK(st == KQVM_STATUS_HALTED, "struct: status %d fault 0x%02X at word %ld", (int)st, vm.fault_opcode, (long)(vm.pc - vm.fn->code - 1));
    CHECK(g_cpu.halt_code == 420, "struct: %d", g_cpu.halt_code);
    kqvm_vm_free(&vm);

    test_v1b(v1b_move_fns, "v1b move");
    test_v1b(v1b_field_fns, "v1b ssetf");

    /* array: sum of i*i for i < 10 = 285; then push, push, pop -> len 11, cap >= 11 */
    prog.fns = array_fns;
    st = run_program(&vm, &prog, &n10, 1);
    CHECK(st == KQVM_STATUS_HALTED, "array: status %d fault 0x%02X at word %ld", (int)st, vm.fault_opcode, (long)(vm.pc - vm.fn->code - 1));
    CHECK(g_cpu.halt_code == 285, "array: sum %d", g_cpu.halt_code);
    CHECK(kqvm_vm_root_slot(&vm, 7).v.i == 7, "array: pop %lld", (long long)kqvm_vm_root_slot(&vm, 7).v.i);
    CHECK(kqvm_vm_root_slot(&vm, 5).v.i == 11, "array: len %lld", (long long)kqvm_vm_root_slot(&vm, 5).v.i);
    CHECK(kqvm_vm_root_slot(&vm, 8).v.i >= 11, "array: cap %lld", (long long)kqvm_vm_root_slot(&vm, 8).v.i);
    kqvm_vm_free(&vm);

    /* strings */
    string_k[0].tag = KQVM_TYPE_STRING; string_k[0].v.u = kqvm_cpu_alloc_string_result(&g_cpu, "ab", 2);
    string_k[1].tag = KQVM_TYPE_STRING; string_k[1].v.u = kqvm_cpu_alloc_string_result(&g_cpu, "cd", 2);
    string_k[2].tag = KQVM_TYPE_STRING; string_k[2].v.u = kqvm_cpu_alloc_string_result(&g_cpu, "abcd", 4);
    for (int i = 0; i < 3; i++) kqvm_cpu_root_push(&g_cpu, string_k[i].v.u);
    prog.fns = string_fns;
    st = run_program(&vm, &prog, NULL, 0);
    CHECK(st == KQVM_STATUS_HALTED, "string: status %d fault 0x%02X at word %ld", (int)st, vm.fault_opcode, (long)(vm.pc - vm.fn->code - 1));
    CHECK(g_cpu.halt_code == 4, "string: len %d", g_cpu.halt_code);
    CHECK(kqvm_vm_root_slot(&vm, 5).v.u == 'c' && kqvm_vm_root_slot(&vm, 5).tag == KQVM_TYPE_WCHAR, "string: sget");
    CHECK(kqvm_vm_root_slot(&vm, 6).v.i == -1, "string: cmp %lld", (long long)kqvm_vm_root_slot(&vm, 6).v.i);
    CHECK(kqvm_vm_root_slot(&vm, 8).v.i == 1, "string: eq by content");
    CHECK(kqvm_vm_root_slot(&vm, 9).v.i == 1, "string: lts");
    CHECK(kqvm_vm_root_slot(&vm, 10).v.i == 4, "string: len opcode");
    {
        uint32_t len; const uint8_t* b = kqvm_string_bytes(&g_mem, kqvm_vm_root_slot(&vm, 2).v.u, &len);
        CHECK(b != NULL && len == 4 && memcmp(b, "abcd", 4) == 0, "string: cat bytes");
    }
    kqvm_vm_free(&vm);

    /* natives */
    prog.fns = native_fns;
    st = run_program(&vm, &prog, NULL, 0);
    CHECK(st == KQVM_STATUS_HALTED, "native: status %d fault 0x%02X at word %ld", (int)st, vm.fault_opcode, (long)(vm.pc - vm.fn->code - 1));
    CHECK(kqvm_vm_root_slot(&vm, 1).tag == KQVM_TYPE_FLOAT64 && kqvm_vm_root_slot(&vm, 1).v.f == 4.0, "native: sqrt %f tag %u", kqvm_vm_root_slot(&vm, 1).v.f, kqvm_vm_root_slot(&vm, 1).tag);
    CHECK(kqvm_vm_root_slot(&vm, 3).v.f == 1024.0, "native: pow %f", kqvm_vm_root_slot(&vm, 3).v.f);
    kqvm_vm_free(&vm);

    /* the bench programs at small sizes, against the prototype's outputs (kqvm_proto <p> 100) */
    {
        struct { const char* name; int64_t n; long long expected; } cases[] = {
            { "class", 100, 3234 }, { "vclass", 100, 3234 }, { "struct", 100, 10079 }, { "array", 100, 4950 },
            { "string", 100, 12000 }, { "map", 100, 4950 },
        };
        for (unsigned c = 0; c < sizeof cases / sizeof cases[0]; c++) {
            kqvm_prog_t bp;
            memset(&bp, 0, sizeof bp);
            bp.rtti = &g_rtti; bp.fields = bench_fields; bp.field_count = 9;
            if (strcmp(cases[c].name, "class") == 0) { bp.fns = bclass_fns; bp.fn_count = 3; }
            else if (strcmp(cases[c].name, "vclass") == 0) { bp.fns = vclass_fns; bp.fn_count = 3; }
            else if (strcmp(cases[c].name, "struct") == 0) { bp.fns = bstruct_fns; bp.fn_count = 3; }
            else if (strcmp(cases[c].name, "string") == 0) { bp.fns = bstring_fns; bp.fn_count = 1; }
            else if (strcmp(cases[c].name, "map") == 0) { bp.fns = bmap_fns; bp.fn_count = 1; }
            else { bp.fns = barray_fns; bp.fn_count = 1; }
            CHECK(kqvm_vm_init(&vm, &g_cpu, &bp), "%s: init", cases[c].name);
            vm.stack[0].tag = KQVM_TYPE_INT64; vm.stack[0].v.i = cases[c].n;
            st = kqvm_vm_run(&vm, 0);
            CHECK(st == KQVM_STATUS_HALTED, "%s: status %d fault 0x%02X at word %ld of fn %ld", cases[c].name, (int)st, vm.fault_opcode,
                  (long)(vm.pc - vm.fn->code - 1), (long)(vm.fn - bp.fns));
            long long got = (strcmp(cases[c].name, "string") == 0) ? kqvm_vm_root_slot(&vm, 4).v.i
                          : (strcmp(cases[c].name, "map") == 0) ? kqvm_vm_root_slot(&vm, 7).v.i
                          : (strcmp(cases[c].name, "array") == 0) ? kqvm_vm_root_slot(&vm, 3).v.i : g_cpu.halt_code;
            CHECK(got == cases[c].expected, "%s: %lld, expected %lld", cases[c].name, got, cases[c].expected);
            kqvm_vm_free(&vm);
        }
    }

    /* callr, loadfn, istype/isfrom, a numeric cast */
    prog.fns = rclass_fns; prog.fn_count = 3; prog.fields = bench_fields; prog.field_count = 9;
    st = run_program(&vm, &prog, NULL, 0);
    CHECK(st == KQVM_STATUS_HALTED, "callr: status %d fault 0x%02X at word %ld", (int)st, vm.fault_opcode, (long)(vm.pc - vm.fn->code - 1));
    CHECK(g_cpu.halt_code == 29, "callr: dot(p, p) = %d", g_cpu.halt_code);
    CHECK(kqvm_vm_root_slot(&vm, 10).v.i == 1 && kqvm_vm_root_slot(&vm, 11).v.i == 1, "istype/isfrom: r10 tag %u = %lld, r11 tag %u = %lld",
          kqvm_vm_root_slot(&vm, 10).tag, (long long)kqvm_vm_root_slot(&vm, 10).v.i, kqvm_vm_root_slot(&vm, 11).tag, (long long)kqvm_vm_root_slot(&vm, 11).v.i);
    CHECK(kqvm_vm_root_slot(&vm, 12).tag == KQVM_TYPE_INT32 && kqvm_vm_root_slot(&vm, 12).v.i == 7, "cast float -> int32: %lld tag %u",
          (long long)kqvm_vm_root_slot(&vm, 12).v.i, kqvm_vm_root_slot(&vm, 12).tag);
    kqvm_vm_free(&vm);
    prog.fn_count = 1;

    /* the rest of the families */
    rest_k[0].tag = KQVM_TYPE_UINT32; rest_k[0].v.u = ARR_I64;
    rest_k[1].tag = KQVM_TYPE_STRING; rest_k[1].v.u = kqvm_cpu_alloc_string_result(&g_cpu, "abcd", 4);
    kqvm_cpu_root_push(&g_cpu, rest_k[1].v.u);
    rest_k[2].tag = KQVM_TYPE_UINT32; rest_k[2].v.u = POINT_CLASS;
    prog.fns = rest_fns; prog.fn_count = 1; prog.fields = bench_fields; prog.field_count = 9;
    st = run_program(&vm, &prog, NULL, 0);
    CHECK(st == KQVM_STATUS_HALTED, "rest: status %d fault 0x%02X at word %ld", (int)st, vm.fault_opcode, (long)(vm.pc - vm.fn->code - 1));
    if (st == KQVM_STATUS_HALTED) {
        kqvm_array_view_t v;
        int64_t e[4];
        CHECK(g_cpu.halt_code == 3, "rest: len a = %d", g_cpu.halt_code);
        CHECK(kqvm_array_load(&g_cpu, kqvm_vm_root_slot(&vm, 1).v.u, &v) && v.size == 3, "rest: a view");
        for (int i = 0; i < 3; i++) memcpy(&e[i], g_mem.buf + v.elements_off + 8u * (size_t)i, 8);
        CHECK(e[0] == 15 && e[1] == 20 && e[2] == 30, "rest: a = %lld %lld %lld", (long long)e[0], (long long)e[1], (long long)e[2]);
        CHECK(kqvm_array_load(&g_cpu, kqvm_vm_root_slot(&vm, 4).v.u, &v) && v.size == 3, "rest: b view");
        for (int i = 0; i < 3; i++) memcpy(&e[i], g_mem.buf + v.elements_off + 8u * (size_t)i, 8);
        CHECK(e[0] == 20 && e[1] == 30 && e[2] == 30, "rest: b = %lld %lld %lld", (long long)e[0], (long long)e[1], (long long)e[2]);
        CHECK(kqvm_array_load(&g_cpu, kqvm_vm_root_slot(&vm, 7).v.u, &v) && v.size == 2, "rest: range size %u", v.size);
        CHECK(kqvm_array_load(&g_cpu, kqvm_vm_root_slot(&vm, 8).v.u, &v) && v.size == 2, "rest: acopy size %u", v.size);
        memcpy(&e[0], g_mem.buf + kqvm_vm_root_slot(&vm, 9).v.u, 8);
        CHECK(kqvm_vm_root_slot(&vm, 9).tag == KQVM_TYPE_INTERIOR && e[0] == 30, "rest: itemaddr -> %lld", (long long)e[0]);
        uint32_t len; const uint8_t* b = kqvm_string_bytes(&g_mem, kqvm_vm_root_slot(&vm, 11).v.u, &len);
        CHECK(b != NULL && len == 2 && memcmp(b, "bc", 2) == 0, "rest: slice");
        b = kqvm_string_bytes(&g_mem, kqvm_vm_root_slot(&vm, 12).v.u, &len);
        CHECK(b != NULL && len == 3 && memcmp(b, "bcz", 3) == 0, "rest: buffer %.*s (%u)", (int)(b ? len : 0), b ? (const char*)b : "", len);
        CHECK(kqvm_vm_root_slot(&vm, 15).v.i == 5 && kqvm_vm_root_slot(&vm, 16).v.i == 6, "rest: clone %lld %lld",
              (long long)kqvm_vm_root_slot(&vm, 15).v.i, (long long)kqvm_vm_root_slot(&vm, 16).v.i);
        CHECK(kqvm_vm_root_slot(&vm, 13).v.u != kqvm_vm_root_slot(&vm, 14).v.u, "rest: clone is another object");
    }
    kqvm_vm_free(&vm);

    /* globals */
    prog.fns = global_fns;
    int64_t zero = 0;
    memcpy(g_mem.buf + 64, &zero, 8);
    st = run_program(&vm, &prog, &n100, 1);
    CHECK(st == KQVM_STATUS_HALTED, "global: status %d fault 0x%02X", (int)st, vm.fault_opcode);
    int64_t g0; memcpy(&g0, g_mem.buf + 64, 8);
    CHECK(g0 == 100 && g_cpu.halt_code == 7, "global: g0 %lld halt %d", (long long)g0, g_cpu.halt_code);
    CHECK(kqvm_vm_root_slot(&vm, 3).tag == KQVM_TYPE_INT32, "global: loadg tag %u", kqvm_vm_root_slot(&vm, 3).tag);
    kqvm_vm_free(&vm);

    g_rtti.globals = NULL;
    g_rtti.global_count = 0;
    kqvm_rtti_destroy(&g_rtti);
    kqvm_mem_destroy(&g_mem);
    if (failures == 0) {
        printf("test_vm_objects: all passed\n");
        return 0;
    }
    printf("test_vm_objects: %d failure(s)\n", failures);
    return 1;
}
