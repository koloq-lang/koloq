/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* kqvm_proto -- the frame-register model's interpreter core, for ONE measurement:
 * the speed of the model alone on the seven compare programs, hand-encoded,
 * against the target `min(0.5x CPython, Lua 5.4)`, with no compiler, collector
 * or checks in the way.
 *
 * What it is: 16-byte tagged slots as registers (a window per call), 32-bit
 * instructions in Lua's forms (op:8 A:8 B:8 C:8 | Bx:16 | sBx:16), a C-side call
 * stack, typed integer opcodes, the seven programs of vm/bench/programs/compare
 * hand-encoded below. What it is NOT: a VM. No GC (a bump arena, never freed), no
 * bounds or type checks, no exceptions, no actors, no strings beyond what
 * cmp_string needs. Built on demand (`make bin/kqvm_proto`), never by `all`, never
 * in the gate, never shipped.
 *
 *     bin/kqvm_proto <loop|fib|class|array|string|map|struct> <n>
 *
 * prints exactly what cmp_<x>.py prints for the same n.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- slots and values ------------------------------------------------- */

typedef struct slot {
    uint32_t tag;          /* a type id; the prototype reads it nowhere on the hot path */
    uint32_t x;            /* a by-value composite's payload starts here: bytes 4..15 */
    union { int64_t i; double f; void* p; } v;
} slot_t;                  /* 16 bytes */

enum { T_EMPTY = 0, T_INT = 2, T_REF = 15, T_STRUCT = 0x100 };

/* A by-value struct of up to three int32 fields lives in one slot: field k at byte 4+4k. */
#define SFIELD(s, k) (*(int32_t*)((char*)(s) + 4 + 4 * (k)))
/* the two-slot layout: the payload is the next slot, fields at its bytes 0.. */
#define SFIELD2(s, k) (*(int32_t*)((char*)((s) + 1) + 4 * (k)))

/* ---- the instruction set ----------------------------------------------- */

enum op {
    OP_MOVE, OP_LOADI, OP_LOADK,
    OP_ADDI, OP_SUBI, OP_MULI, OP_DIVI, OP_ANDI, OP_SHRI,
    OP_ADDK, OP_ANDK, OP_SHRK,           /* R[A] = R[B] op sC */
    OP_JMP, OP_JLT, OP_JGE, OP_JEQ, OP_JNE,   /* JMP sBx ; Jcc A B sC : if R[A] cc R[B] then pc += sC */
    OP_CALLK, OP_RET, OP_RET0,
    OP_NEWOBJ, OP_GETF, OP_SETF,         /* heap objects of slots */
    OP_NEWARR, OP_APPEND, OP_GETI, OP_SETI, OP_LEN,
    OP_NEWMAP, OP_MAPSET, OP_MAPGET, OP_MAPHAS,
    OP_STRBUF, OP_STRAPPK, OP_STRFIN, OP_STRLEN, OP_STRAT,
    OP_SGETF, OP_SSETF,                  /* int32 fields of a by-value struct in a slot */
    OP_PRINTS, OP_PRINTI, OP_HALT,
    /* a by-value struct on TWO slots (tag slot, then a 16-byte payload slot), measured against
     * the one-slot layout above */
    OP_MOVE2, OP_APPEND2, OP_GETI2, OP_SETI2, OP_RET2, OP_SGETF2, OP_SSETF2,
    OP_COUNT
};

#define I_ABC(op, a, b, c) ((uint32_t)(op) | ((uint32_t)(uint8_t)(a) << 8) | ((uint32_t)(uint8_t)(b) << 16) | ((uint32_t)(uint8_t)(c) << 24))
#define I_ABx(op, a, bx)   ((uint32_t)(op) | ((uint32_t)(uint8_t)(a) << 8) | ((uint32_t)(uint16_t)(bx) << 16))
#define I_AsBx(op, a, sbx) I_ABx(op, a, (int)(sbx) + 32767)
#define I_sBx(op, sbx)     I_AsBx(op, 0, sbx)

#define GET_OP(w) ((w) & 0xFFu)
#define GET_A(w)  (((w) >> 8) & 0xFFu)
#define GET_B(w)  (((w) >> 16) & 0xFFu)
#define GET_C(w)  (((w) >> 24) & 0xFFu)
#define GET_sC(w) ((int32_t)(int8_t)GET_C(w))
#define GET_Bx(w) (((w) >> 16) & 0xFFFFu)
#define GET_sBx(w) ((int32_t)GET_Bx(w) - 32767)

typedef struct fn {
    const uint32_t* code;
    int nparams;
    int frame_size;       /* slots the function may touch, callee windows excluded */
} fn_t;

typedef struct program {
    const fn_t* fns;      /* fns[0] is main; main's slot 0 receives n */
    const char* const* strings;
} program_t;

/* ---- the runtime the programs need ------------------------------------ */

static char* arena_cur;
static char* arena_end;
static void* arena_alloc(size_t n) {
    n = (n + 15u) & ~(size_t)15u;
    if (arena_cur + n > arena_end) {
        size_t chunk = n > (64u << 20) ? n : (64u << 20);
        arena_cur = (char*)malloc(chunk);
        if (arena_cur == NULL) { fprintf(stderr, "kqvm_proto: out of memory\n"); exit(2); }
        arena_end = arena_cur + chunk;
    }
    void* p = arena_cur;
    arena_cur += n;
    return p;
}

typedef struct obj { uint32_t nfields; uint32_t pad; slot_t f[]; } obj_t;
typedef struct arr { int64_t len, cap; slot_t* items; } arr_t;
typedef struct map { int64_t count, cap; int64_t* keys; int64_t* vals; uint8_t* used; } map_t;
typedef struct sbuf { int64_t len, cap; char* data; } sbuf_t;
typedef struct str { int64_t len; const char* data; } str_t;

static arr_t* arr_new(void) { arr_t* a = (arr_t*)arena_alloc(sizeof *a); a->len = 0; a->cap = 8; a->items = (slot_t*)malloc(8 * sizeof(slot_t)); return a; }
static void arr_append(arr_t* a, const slot_t* s) {
    if (a->len == a->cap) { a->cap *= 2; a->items = (slot_t*)realloc(a->items, (size_t)a->cap * sizeof(slot_t)); }
    a->items[a->len++] = *s;
}
static uint64_t hash64(int64_t k) { uint64_t h = (uint64_t)k * 0x9E3779B97F4A7C15ull; return h ^ (h >> 29); }
static map_t* map_new(void) {
    map_t* m = (map_t*)arena_alloc(sizeof *m);
    m->count = 0; m->cap = 16;
    m->keys = (int64_t*)calloc(16, 8); m->vals = (int64_t*)calloc(16, 8); m->used = (uint8_t*)calloc(16, 1);
    return m;
}
static void map_set(map_t* m, int64_t k, int64_t v);
static void map_grow(map_t* m) {
    int64_t ocap = m->cap; int64_t* ok = m->keys; int64_t* ov = m->vals; uint8_t* ou = m->used;
    m->cap *= 2; m->count = 0;
    m->keys = (int64_t*)calloc((size_t)m->cap, 8); m->vals = (int64_t*)calloc((size_t)m->cap, 8); m->used = (uint8_t*)calloc((size_t)m->cap, 1);
    for (int64_t i = 0; i < ocap; i++) if (ou[i]) map_set(m, ok[i], ov[i]);
    free(ok); free(ov); free(ou);
}
static void map_set(map_t* m, int64_t k, int64_t v) {
    if (m->count * 4 >= m->cap * 3) map_grow(m);
    uint64_t mask = (uint64_t)m->cap - 1; uint64_t i = hash64(k) & mask;
    while (m->used[i] && m->keys[i] != k) i = (i + 1) & mask;
    if (!m->used[i]) { m->used[i] = 1; m->keys[i] = k; m->count++; }
    m->vals[i] = v;
}
static int map_find(const map_t* m, int64_t k, int64_t* out) {
    uint64_t mask = (uint64_t)m->cap - 1; uint64_t i = hash64(k) & mask;
    while (m->used[i]) { if (m->keys[i] == k) { *out = m->vals[i]; return 1; } i = (i + 1) & mask; }
    return 0;
}
static sbuf_t* sbuf_new(void) { sbuf_t* b = (sbuf_t*)arena_alloc(sizeof *b); b->len = 0; b->cap = 64; b->data = (char*)malloc(64); return b; }
static void sbuf_append(sbuf_t* b, const char* s, int64_t n) {
    if (b->len + n > b->cap) { while (b->len + n > b->cap) b->cap *= 2; b->data = (char*)realloc(b->data, (size_t)b->cap); }
    memcpy(b->data + b->len, s, (size_t)n); b->len += n;
}

/* ---- the interpreter --------------------------------------------------- */

typedef struct ci { const uint32_t* ret_pc; slot_t* base; int ret_slot; const fn_t* fn; } ci_t;

#define STACK_SLOTS (1u << 20)
#define MAX_CALLS 100000

static void run(const program_t* prog, int64_t n) {
    slot_t* stack = (slot_t*)calloc(STACK_SLOTS, sizeof(slot_t));
    ci_t* calls = (ci_t*)malloc(MAX_CALLS * sizeof(ci_t));
    int depth = 0;
    const fn_t* fn = &prog->fns[0];
    slot_t* base = stack;
    const uint32_t* pc = fn->code;
    base[0].tag = T_INT; base[0].v.i = n;

    static const void* const table[OP_COUNT] = {
        [OP_MOVE] = &&L_MOVE, [OP_LOADI] = &&L_LOADI, [OP_LOADK] = &&L_LOADK,
        [OP_ADDI] = &&L_ADDI, [OP_SUBI] = &&L_SUBI, [OP_MULI] = &&L_MULI, [OP_DIVI] = &&L_DIVI,
        [OP_ANDI] = &&L_ANDI, [OP_SHRI] = &&L_SHRI, [OP_ADDK] = &&L_ADDK, [OP_ANDK] = &&L_ANDK, [OP_SHRK] = &&L_SHRK,
        [OP_JMP] = &&L_JMP, [OP_JLT] = &&L_JLT, [OP_JGE] = &&L_JGE, [OP_JEQ] = &&L_JEQ, [OP_JNE] = &&L_JNE,
        [OP_CALLK] = &&L_CALLK, [OP_RET] = &&L_RET, [OP_RET0] = &&L_RET0,
        [OP_NEWOBJ] = &&L_NEWOBJ, [OP_GETF] = &&L_GETF, [OP_SETF] = &&L_SETF,
        [OP_NEWARR] = &&L_NEWARR, [OP_APPEND] = &&L_APPEND, [OP_GETI] = &&L_GETI, [OP_SETI] = &&L_SETI, [OP_LEN] = &&L_LEN,
        [OP_NEWMAP] = &&L_NEWMAP, [OP_MAPSET] = &&L_MAPSET, [OP_MAPGET] = &&L_MAPGET, [OP_MAPHAS] = &&L_MAPHAS,
        [OP_STRBUF] = &&L_STRBUF, [OP_STRAPPK] = &&L_STRAPPK, [OP_STRFIN] = &&L_STRFIN, [OP_STRLEN] = &&L_STRLEN, [OP_STRAT] = &&L_STRAT,
        [OP_SGETF] = &&L_SGETF, [OP_SSETF] = &&L_SSETF,
        [OP_PRINTS] = &&L_PRINTS, [OP_PRINTI] = &&L_PRINTI, [OP_HALT] = &&L_HALT,
        [OP_MOVE2] = &&L_MOVE2, [OP_APPEND2] = &&L_APPEND2, [OP_GETI2] = &&L_GETI2, [OP_SETI2] = &&L_SETI2,
        [OP_RET2] = &&L_RET2, [OP_SGETF2] = &&L_SGETF2, [OP_SSETF2] = &&L_SSETF2,
    };
    uint32_t w;
#define R(k) base[(k)]
#define NEXT() do { w = *pc++; goto *table[GET_OP(w)]; } while (0)
    NEXT();

L_MOVE:  R(GET_A(w)) = R(GET_B(w)); NEXT();
L_LOADI: R(GET_A(w)).tag = T_INT; R(GET_A(w)).v.i = GET_sBx(w); NEXT();
L_LOADK: R(GET_A(w)).tag = T_INT; R(GET_A(w)).v.i = (int64_t)GET_Bx(w); NEXT();   /* the prototype's K[] holds small ints only */
L_ADDI:  R(GET_A(w)).v.i = R(GET_B(w)).v.i + R(GET_C(w)).v.i; R(GET_A(w)).tag = T_INT; NEXT();
L_SUBI:  R(GET_A(w)).v.i = R(GET_B(w)).v.i - R(GET_C(w)).v.i; R(GET_A(w)).tag = T_INT; NEXT();
L_MULI:  R(GET_A(w)).v.i = R(GET_B(w)).v.i * R(GET_C(w)).v.i; R(GET_A(w)).tag = T_INT; NEXT();
L_DIVI:  R(GET_A(w)).v.i = R(GET_B(w)).v.i / R(GET_C(w)).v.i; R(GET_A(w)).tag = T_INT; NEXT();
L_ANDI:  R(GET_A(w)).v.i = R(GET_B(w)).v.i & R(GET_C(w)).v.i; R(GET_A(w)).tag = T_INT; NEXT();
L_SHRI:  R(GET_A(w)).v.i = R(GET_B(w)).v.i >> R(GET_C(w)).v.i; R(GET_A(w)).tag = T_INT; NEXT();
L_ADDK:  R(GET_A(w)).v.i = R(GET_B(w)).v.i + GET_sC(w); R(GET_A(w)).tag = T_INT; NEXT();
L_ANDK:  R(GET_A(w)).v.i = R(GET_B(w)).v.i & GET_sC(w); R(GET_A(w)).tag = T_INT; NEXT();
L_SHRK:  R(GET_A(w)).v.i = R(GET_B(w)).v.i >> GET_sC(w); R(GET_A(w)).tag = T_INT; NEXT();
L_JMP:   pc += GET_sBx(w); NEXT();
L_JLT:   if (R(GET_A(w)).v.i <  R(GET_B(w)).v.i) pc += GET_sC(w); NEXT();
L_JGE:   if (R(GET_A(w)).v.i >= R(GET_B(w)).v.i) pc += GET_sC(w); NEXT();
L_JEQ:   if (R(GET_A(w)).v.i == R(GET_B(w)).v.i) pc += GET_sC(w); NEXT();
L_JNE:   if (R(GET_A(w)).v.i != R(GET_B(w)).v.i) pc += GET_sC(w); NEXT();
L_CALLK: {
    const fn_t* callee = &prog->fns[GET_Bx(w)];
    ci_t* ci = &calls[depth++];
    ci->ret_pc = pc; ci->base = base; ci->ret_slot = (int)GET_A(w); ci->fn = fn;
    base = base + GET_A(w) + 1;      /* the window starts at the first argument */
    fn = callee;
    pc = callee->code;
    NEXT();
}
L_RET: {
    slot_t result = R(GET_A(w));
    ci_t* ci = &calls[--depth];
    base = ci->base; pc = ci->ret_pc; fn = ci->fn;
    R(ci->ret_slot) = result;
    NEXT();
}
L_RET0: {
    ci_t* ci = &calls[--depth];
    base = ci->base; pc = ci->ret_pc; fn = ci->fn;
    NEXT();
}
L_NEWOBJ: {
    uint32_t nf = GET_Bx(w);
    obj_t* o = (obj_t*)arena_alloc(sizeof(obj_t) + nf * sizeof(slot_t));
    o->nfields = nf;
    R(GET_A(w)).tag = T_REF; R(GET_A(w)).v.p = o;
    NEXT();
}
L_GETF:  R(GET_A(w)) = ((obj_t*)R(GET_B(w)).v.p)->f[GET_C(w)]; NEXT();
L_SETF:  ((obj_t*)R(GET_A(w)).v.p)->f[GET_B(w)] = R(GET_C(w)); NEXT();
L_NEWARR: R(GET_A(w)).tag = T_REF; R(GET_A(w)).v.p = arr_new(); NEXT();
L_APPEND: arr_append((arr_t*)R(GET_A(w)).v.p, &R(GET_B(w))); NEXT();
L_GETI:  R(GET_A(w)) = ((arr_t*)R(GET_B(w)).v.p)->items[R(GET_C(w)).v.i]; NEXT();
L_SETI:  ((arr_t*)R(GET_A(w)).v.p)->items[R(GET_B(w)).v.i] = R(GET_C(w)); NEXT();
L_LEN:   R(GET_A(w)).tag = T_INT; R(GET_A(w)).v.i = ((arr_t*)R(GET_B(w)).v.p)->len; NEXT();
L_NEWMAP: R(GET_A(w)).tag = T_REF; R(GET_A(w)).v.p = map_new(); NEXT();
L_MAPSET: map_set((map_t*)R(GET_A(w)).v.p, R(GET_B(w)).v.i, R(GET_C(w)).v.i); NEXT();
L_MAPGET: { int64_t v = 0; map_find((const map_t*)R(GET_B(w)).v.p, R(GET_C(w)).v.i, &v); R(GET_A(w)).tag = T_INT; R(GET_A(w)).v.i = v; NEXT(); }
L_MAPHAS: { int64_t v; R(GET_A(w)).tag = T_INT; R(GET_A(w)).v.i = map_find((const map_t*)R(GET_B(w)).v.p, R(GET_C(w)).v.i, &v); NEXT(); }
L_STRBUF: R(GET_A(w)).tag = T_REF; R(GET_A(w)).v.p = sbuf_new(); NEXT();
L_STRAPPK: { const char* s = prog->strings[GET_Bx(w)]; sbuf_append((sbuf_t*)R(GET_A(w)).v.p, s, (int64_t)strlen(s)); NEXT(); }
L_STRFIN: { sbuf_t* b = (sbuf_t*)R(GET_B(w)).v.p; str_t* s = (str_t*)arena_alloc(sizeof *s); s->len = b->len; s->data = b->data; R(GET_A(w)).tag = T_REF; R(GET_A(w)).v.p = s; NEXT(); }
L_STRLEN: R(GET_A(w)).tag = T_INT; R(GET_A(w)).v.i = ((str_t*)R(GET_B(w)).v.p)->len; NEXT();
L_STRAT:  R(GET_A(w)).tag = T_INT; R(GET_A(w)).v.i = (unsigned char)((str_t*)R(GET_B(w)).v.p)->data[R(GET_C(w)).v.i]; NEXT();
L_SGETF:  R(GET_A(w)).tag = T_INT; R(GET_A(w)).v.i = SFIELD(&R(GET_B(w)), GET_C(w)); NEXT();
L_SSETF:  SFIELD(&R(GET_A(w)), GET_B(w)) = (int32_t)R(GET_C(w)).v.i; R(GET_A(w)).tag = T_STRUCT; NEXT();
L_PRINTS: fputs(prog->strings[GET_Bx(w)], stdout); NEXT();
L_PRINTI: printf("%lld\n", (long long)R(GET_A(w)).v.i); NEXT();
L_MOVE2:  R(GET_A(w)) = R(GET_B(w)); R(GET_A(w) + 1) = R(GET_B(w) + 1); NEXT();
L_APPEND2: arr_append((arr_t*)R(GET_A(w)).v.p, &R(GET_B(w))); arr_append((arr_t*)R(GET_A(w)).v.p, &R(GET_B(w) + 1)); NEXT();
L_GETI2: { arr_t* a = (arr_t*)R(GET_B(w)).v.p; int64_t i = R(GET_C(w)).v.i * 2; R(GET_A(w)) = a->items[i]; R(GET_A(w) + 1) = a->items[i + 1]; NEXT(); }
L_SETI2: { arr_t* a = (arr_t*)R(GET_A(w)).v.p; int64_t i = R(GET_B(w)).v.i * 2; a->items[i] = R(GET_C(w)); a->items[i + 1] = R(GET_C(w) + 1); NEXT(); }
L_RET2: {
    slot_t r0 = R(GET_A(w)), r1 = R(GET_A(w) + 1);
    ci_t* ci = &calls[--depth];
    base = ci->base; pc = ci->ret_pc; fn = ci->fn;
    R(ci->ret_slot) = r0; R(ci->ret_slot + 1) = r1;
    NEXT();
}
L_SGETF2: R(GET_A(w)).tag = T_INT; R(GET_A(w)).v.i = SFIELD2(&R(GET_B(w)), GET_C(w)); NEXT();
L_SSETF2: SFIELD2(&R(GET_A(w)), GET_B(w)) = (int32_t)R(GET_C(w)).v.i; R(GET_A(w)).tag = T_STRUCT; NEXT();
L_HALT:
    free(stack); free(calls);
    return;
}

/* ---- the seven programs, hand-encoded ---------------------------------- */
/* Jump offsets count from the instruction after the jump. Each program's main
 * receives n in r0. The register use follows what kqc would emit from the same
 * source: a slot per local, temporaries above them. */

/* loop: sum += i & 7 */
static const uint32_t loop_main[] = {
    I_AsBx(OP_LOADI, 1, 0),          /* 0: sum = 0 */
    I_AsBx(OP_LOADI, 2, 0),          /* 1: i = 0 */
    I_ABC(OP_JGE, 2, 0, 4),          /* 2: if i >= n goto 7 */
    I_ABC(OP_ANDK, 3, 2, 7),         /* 3: t = i & 7 */
    I_ABC(OP_ADDI, 1, 1, 3),         /* 4: sum += t */
    I_ABC(OP_ADDK, 2, 2, 1),         /* 5: i += 1 */
    I_sBx(OP_JMP, -5),               /* 6: goto 2 */
    I_ABx(OP_PRINTS, 0, 0),          /* 7: "sum=" */
    I_ABC(OP_PRINTI, 1, 0, 0),       /* 8 */
    I_ABC(OP_HALT, 0, 0, 0),
};
static const fn_t loop_fns[] = { { loop_main, 1, 4 } };
static const char* const loop_strings[] = { "sum=" };

/* fib */
static const uint32_t fib_main[] = {
    I_ABC(OP_MOVE, 2, 0, 0),         /* 0: arg of the call at r1 goes in r2 */
    I_ABx(OP_CALLK, 1, 1),           /* 1: r1 = fib(r2) */
    I_ABx(OP_PRINTS, 0, 0),
    I_ABC(OP_PRINTI, 1, 0, 0),
    I_ABC(OP_HALT, 0, 0, 0),
};
static const uint32_t fib_fn[] = {
    I_AsBx(OP_LOADI, 1, 2),          /* 0: r1 = 2 */
    I_ABC(OP_JGE, 0, 1, 1),          /* 1: if n >= 2 goto 3 */
    I_ABC(OP_RET, 0, 0, 0),          /* 2: return n */
    I_ABC(OP_ADDK, 3, 0, -1),        /* 3: r3 = n - 1 */
    I_ABx(OP_CALLK, 2, 1),           /* 4: r2 = fib(r3) */
    I_ABC(OP_ADDK, 5, 0, -2),        /* 5: r5 = n - 2 */
    I_ABx(OP_CALLK, 4, 1),           /* 6: r4 = fib(r5) */
    I_ABC(OP_ADDI, 0, 2, 4),         /* 7: r0 = r2 + r4 */
    I_ABC(OP_RET, 0, 0, 0),          /* 8 */
};
static const fn_t fib_fns[] = { { fib_main, 1, 3 }, { fib_fn, 1, 6 } };
static const char* const fib_strings[] = { "fib=" };

/* class: Point(x, y) with init and dot, two objects and a call per iteration */
static const uint32_t class_main[] = {
    I_AsBx(OP_LOADI, 1, 0),          /* 0: acc = 0 */
    I_AsBx(OP_LOADI, 2, 0),          /* 1: i = 0 */
    I_ABC(OP_JGE, 2, 0, 17),         /* 2: if i >= n goto 20 */
    I_ABx(OP_NEWOBJ, 3, 2),          /* 3: p = Point.alloc */
    I_ABC(OP_MOVE, 5, 3, 0),         /* 4: self for init at r5 (call at r4) */
    I_ABC(OP_ANDK, 6, 2, 15),        /* 5: x = i & 15 */
    I_ABC(OP_SHRK, 7, 2, 4),         /* 6: y = i >> 4 */
    I_ABC(OP_ANDK, 7, 7, 15),        /* 7: y &= 15 */
    I_ABx(OP_CALLK, 4, 1),           /* 8: Point.init(p, x, y) */
    I_ABx(OP_NEWOBJ, 8, 2),          /* 9: q = Point.alloc */
    I_ABC(OP_MOVE, 10, 8, 0),        /* 10: self at r10 (call at r9) */
    I_AsBx(OP_LOADI, 11, 3),         /* 11 */
    I_AsBx(OP_LOADI, 12, 4),         /* 12 */
    I_ABx(OP_CALLK, 9, 1),           /* 13: Point.init(q, 3, 4) */
    I_ABC(OP_MOVE, 14, 3, 0),        /* 14: self = p at r14 (call at r13) */
    I_ABC(OP_MOVE, 15, 8, 0),        /* 15: other = q */
    I_ABx(OP_CALLK, 13, 2),          /* 16: r13 = p.dot(q) */
    I_ABC(OP_ADDI, 1, 1, 13),        /* 17: acc += r13 */
    I_ABC(OP_ADDK, 2, 2, 1),         /* 18: i += 1 */
    I_sBx(OP_JMP, -18),              /* 19: goto 2 */
    I_ABx(OP_PRINTS, 0, 0),          /* 20 */
    I_ABC(OP_PRINTI, 1, 0, 0),
    I_ABC(OP_HALT, 0, 0, 0),
};
static const uint32_t point_init[] = {   /* init(self, x, y) */
    I_ABC(OP_SETF, 0, 0, 1),
    I_ABC(OP_SETF, 0, 1, 2),
    I_ABC(OP_RET0, 0, 0, 0),
};
static const uint32_t point_dot[] = {    /* dot(self, other) -> self.x*other.x + self.y*other.y */
    I_ABC(OP_GETF, 2, 0, 0),
    I_ABC(OP_GETF, 3, 1, 0),
    I_ABC(OP_MULI, 2, 2, 3),
    I_ABC(OP_GETF, 3, 0, 1),
    I_ABC(OP_GETF, 4, 1, 1),
    I_ABC(OP_MULI, 3, 3, 4),
    I_ABC(OP_ADDI, 0, 2, 3),
    I_ABC(OP_RET, 0, 0, 0),
};
static const fn_t class_fns[] = { { class_main, 1, 16 }, { point_init, 3, 3 }, { point_dot, 2, 5 } };
static const char* const class_strings[] = { "acc=" };

/* array: append n ints, then sum them */
static const uint32_t array_main[] = {
    I_ABC(OP_NEWARR, 1, 0, 0),       /* 0: a = [] */
    I_AsBx(OP_LOADI, 2, 0),          /* 1: i = 0 */
    I_ABC(OP_JGE, 2, 0, 3),          /* 2: if i >= n goto 6 */
    I_ABC(OP_APPEND, 1, 2, 0),       /* 3: a.append(i) */
    I_ABC(OP_ADDK, 2, 2, 1),         /* 4 */
    I_sBx(OP_JMP, -4),               /* 5: goto 2 */
    I_AsBx(OP_LOADI, 3, 0),          /* 6: sum = 0 */
    I_AsBx(OP_LOADI, 4, 0),          /* 7: j = 0 */
    I_ABC(OP_JGE, 4, 0, 4),          /* 8: if j >= n goto 13 */
    I_ABC(OP_GETI, 5, 1, 4),         /* 9: t = a[j] */
    I_ABC(OP_ADDI, 3, 3, 5),         /* 10 */
    I_ABC(OP_ADDK, 4, 4, 1),         /* 11 */
    I_sBx(OP_JMP, -5),               /* 12: goto 8 */
    I_ABx(OP_PRINTS, 0, 0),          /* 13 */
    I_ABC(OP_PRINTI, 3, 0, 0),
    I_ABC(OP_HALT, 0, 0, 0),
};
static const fn_t array_fns[] = { { array_main, 1, 6 } };
static const char* const array_strings[] = { "sum=" };

/* string: a builder of n "x", then the sum of its character codes */
static const uint32_t string_main[] = {
    I_ABC(OP_STRBUF, 1, 0, 0),       /* 0: sb */
    I_AsBx(OP_LOADI, 2, 0),          /* 1: k = 0 */
    I_ABC(OP_JGE, 2, 0, 3),          /* 2: if k >= n goto 6 */
    I_ABx(OP_STRAPPK, 1, 1),         /* 3: sb.append("x") */
    I_ABC(OP_ADDK, 2, 2, 1),         /* 4 */
    I_sBx(OP_JMP, -4),               /* 5 */
    I_ABC(OP_STRFIN, 3, 1, 0),       /* 6: s = sb.to_string() */
    I_AsBx(OP_LOADI, 4, 0),          /* 7: sum = 0 */
    I_AsBx(OP_LOADI, 5, 0),          /* 8: i = 0 */
    I_ABC(OP_STRLEN, 6, 3, 0),       /* 9: len = s.len() (the loop re-reads it, as the source does) */
    I_ABC(OP_JGE, 5, 6, 4),          /* 10: if i >= len goto 15 */
    I_ABC(OP_STRAT, 7, 3, 5),        /* 11: c = s.char_at(i) */
    I_ABC(OP_ADDI, 4, 4, 7),         /* 12 */
    I_ABC(OP_ADDK, 5, 5, 1),         /* 13 */
    I_sBx(OP_JMP, -6),               /* 14: goto 9 */
    I_ABx(OP_PRINTS, 0, 0),          /* 15 */
    I_ABC(OP_PRINTI, 4, 0, 0),
    I_ABC(OP_HALT, 0, 0, 0),
};
static const fn_t string_fns[] = { { string_main, 1, 8 } };
static const char* const string_strings[] = { "sum=", "x" };

/* map: m[i] = i for i < n, then sum of m[j] where j in m */
static const uint32_t map_main[] = {
    I_ABC(OP_NEWMAP, 1, 0, 0),       /* 0 */
    I_AsBx(OP_LOADI, 2, 0),          /* 1: i = 0 */
    I_ABC(OP_JGE, 2, 0, 3),          /* 2: if i >= n goto 6 */
    I_ABC(OP_MAPSET, 1, 2, 2),       /* 3: m[i] = i */
    I_ABC(OP_ADDK, 2, 2, 1),         /* 4 */
    I_sBx(OP_JMP, -4),               /* 5 */
    I_AsBx(OP_LOADI, 3, 0),          /* 6: sum = 0 */
    I_AsBx(OP_LOADI, 4, 0),          /* 7: j = 0 */
    I_AsBx(OP_LOADI, 8, 0),          /* 8: zero */
    I_ABC(OP_JGE, 4, 0, 6),          /* 9: if j >= n goto 16 */
    I_ABC(OP_MAPHAS, 5, 1, 4),       /* 10: has = j in m */
    I_ABC(OP_JEQ, 5, 8, 2),          /* 11: if not has goto 14 */
    I_ABC(OP_MAPGET, 6, 1, 4),       /* 12: t = m[j] */
    I_ABC(OP_ADDI, 3, 3, 6),         /* 13 */
    I_ABC(OP_ADDK, 4, 4, 1),         /* 14 */
    I_sBx(OP_JMP, -7),               /* 15: goto 9 */
    I_ABx(OP_PRINTS, 0, 0),          /* 16 */
    I_ABC(OP_PRINTI, 3, 0, 0),
    I_ABC(OP_HALT, 0, 0, 0),
};
static const fn_t map_fns[] = { { map_main, 1, 9 } };
static const char* const map_strings[] = { "sum=" };

/* struct: Vec{x,y,z} by value in one slot; dot(a, b) and bump(v, d) are calls */
static const uint32_t struct_main[] = {
    I_AsBx(OP_LOADI, 1, 0),          /* 0: acc = 0 */
    I_ABC(OP_NEWARR, 2, 0, 0),       /* 1: table = [] */
    I_AsBx(OP_LOADI, 3, 0),          /* 2: k = 0 */
    I_AsBx(OP_LOADI, 4, 16),         /* 3: r4 = 16 */
    I_ABC(OP_JGE, 3, 4, 8),          /* 4: if k >= 16 goto 13 */
    I_ABC(OP_SSETF, 5, 0, 3),        /* 5: e.x = k */
    I_ABC(OP_ADDK, 6, 3, 1),         /* 6 */
    I_ABC(OP_SSETF, 5, 1, 6),        /* 7: e.y = k + 1 */
    I_ABC(OP_ADDK, 6, 3, 2),         /* 8 */
    I_ABC(OP_SSETF, 5, 2, 6),        /* 9: e.z = k + 2 */
    I_ABC(OP_APPEND, 2, 5, 0),       /* 10: table.append(e) */
    I_ABC(OP_ADDK, 3, 3, 1),         /* 11: k += 1 */
    I_sBx(OP_JMP, -9),               /* 12: goto 4 */
    I_AsBx(OP_LOADI, 7, 0),          /* 13: i = 0 */
    I_ABC(OP_JGE, 7, 0, 26),         /* 14: if i >= n goto 41 */
    I_ABC(OP_ANDK, 8, 7, 15),        /* 15: px = i & 15 */
    I_ABC(OP_SHRK, 9, 7, 4),         /* 16: py = (i >> 4) */
    I_ABC(OP_ANDK, 9, 9, 15),        /* 17: py &= 15 */
    I_ABC(OP_SSETF, 10, 0, 8),       /* 18: p.x = px */
    I_ABC(OP_SSETF, 10, 1, 9),       /* 19: p.y = py */
    I_AsBx(OP_LOADI, 6, 3),          /* 20: r6 = 3 */
    I_ABC(OP_SSETF, 10, 2, 6),       /* 21: p.z = 3 */
    I_ABC(OP_MOVE, 11, 10, 0),       /* 22: q = p */
    I_ABC(OP_MOVE, 13, 11, 0),       /* 23: bump's v at r13 (call at r12) */
    I_AsBx(OP_LOADI, 14, 1),         /* 24: d = 1 */
    I_ABx(OP_CALLK, 12, 2),          /* 25: r = bump(q, 1) -> r12 */
    I_ABC(OP_ANDK, 15, 7, 15),       /* 26: si = i & 15 */
    I_ABC(OP_ADDK, 16, 7, 1),        /* 27: di = i + 1 */
    I_ABC(OP_ANDK, 16, 16, 15),      /* 28: di &= 15 */
    I_ABC(OP_GETI, 17, 2, 15),       /* 29: s = table[si] */
    I_ABC(OP_SETI, 2, 16, 12),       /* 30: table[di] = r */
    I_ABC(OP_SGETF, 18, 17, 0),      /* 31: t0 = s.x */
    I_ABC(OP_SGETF, 19, 12, 2),      /* 32: t1 = r.z */
    I_ABC(OP_ADDI, 20, 18, 19),      /* 33: w = t0 + t1 */
    I_ABC(OP_MOVE, 22, 10, 0),       /* 34: dot's a = p at r22 (call at r21) */
    I_ABC(OP_MOVE, 23, 17, 0),       /* 35: dot's b = s */
    I_ABx(OP_CALLK, 21, 1),          /* 36: r21 = dot(p, s) */
    I_ABC(OP_ADDI, 1, 1, 21),        /* 37: acc += dot */
    I_ABC(OP_ADDI, 1, 1, 20),        /* 38: acc += w */
    I_ABC(OP_ADDK, 7, 7, 1),         /* 39: i += 1 */
    I_sBx(OP_JMP, -27),              /* 40: goto 14 */
    I_ABx(OP_PRINTS, 0, 0),          /* 41 */
    I_ABC(OP_PRINTI, 1, 0, 0),       /* 42 */
    I_ABC(OP_HALT, 0, 0, 0),         /* 43 */
};
static const uint32_t vec_dot[] = {     /* dot(a, b) = a.x*b.x + a.y*b.y + a.z*b.z */
    I_ABC(OP_SGETF, 2, 0, 0), I_ABC(OP_SGETF, 3, 1, 0), I_ABC(OP_MULI, 4, 2, 3),
    I_ABC(OP_SGETF, 2, 0, 1), I_ABC(OP_SGETF, 3, 1, 1), I_ABC(OP_MULI, 2, 2, 3), I_ABC(OP_ADDI, 4, 4, 2),
    I_ABC(OP_SGETF, 2, 0, 2), I_ABC(OP_SGETF, 3, 1, 2), I_ABC(OP_MULI, 2, 2, 3), I_ABC(OP_ADDI, 4, 4, 2),
    I_ABC(OP_RET, 4, 0, 0),
};
static const uint32_t vec_bump[] = {    /* bump(v, d) = {v.x + d, v.y, v.z - d} */
    I_ABC(OP_SGETF, 2, 0, 0), I_ABC(OP_ADDI, 2, 2, 1), I_ABC(OP_SSETF, 3, 0, 2),
    I_ABC(OP_SGETF, 2, 0, 1), I_ABC(OP_SSETF, 3, 1, 2),
    I_ABC(OP_SGETF, 2, 0, 2), I_ABC(OP_SUBI, 2, 2, 1), I_ABC(OP_SSETF, 3, 2, 2),
    I_ABC(OP_RET, 3, 0, 0),
};
static const fn_t struct_fns[] = { { struct_main, 1, 24 }, { vec_dot, 2, 5 }, { vec_bump, 2, 4 } };
static const char* const struct_strings[] = { "acc=" };


/* struct2: the same program with by-value structs on two slots (the two-slot measurement). */
static const uint32_t struct2_main[] = {
    I_AsBx(OP_LOADI, 1, 0),  /* 0 */
    I_ABC(OP_NEWARR, 2, 0, 0),  /* 1 */
    I_AsBx(OP_LOADI, 3, 0),  /* 2 */
    I_AsBx(OP_LOADI, 4, 16),  /* 3 */
    I_ABC(OP_JGE, 3, 4, 8),  /* 4: fill */
    I_ABC(OP_SSETF2, 5, 0, 3),  /* 5 */
    I_ABC(OP_ADDK, 7, 3, 1),  /* 6 */
    I_ABC(OP_SSETF2, 5, 1, 7),  /* 7 */
    I_ABC(OP_ADDK, 7, 3, 2),  /* 8 */
    I_ABC(OP_SSETF2, 5, 2, 7),  /* 9 */
    I_ABC(OP_APPEND2, 2, 5, 0),  /* 10 */
    I_ABC(OP_ADDK, 3, 3, 1),  /* 11 */
    I_sBx(OP_JMP, -9),  /* 12 */
    I_AsBx(OP_LOADI, 8, 0),  /* 13: fill_end */
    I_ABC(OP_JGE, 8, 0, 26),  /* 14: loop */
    I_ABC(OP_ANDK, 9, 8, 15),  /* 15 */
    I_ABC(OP_SHRK, 10, 8, 4),  /* 16 */
    I_ABC(OP_ANDK, 10, 10, 15),  /* 17 */
    I_ABC(OP_SSETF2, 12, 0, 9),  /* 18 */
    I_ABC(OP_SSETF2, 12, 1, 10),  /* 19 */
    I_AsBx(OP_LOADI, 11, 3),  /* 20 */
    I_ABC(OP_SSETF2, 12, 2, 11),  /* 21 */
    I_ABC(OP_MOVE2, 14, 12, 0),  /* 22 */
    I_ABC(OP_MOVE2, 17, 14, 0),  /* 23 */
    I_AsBx(OP_LOADI, 19, 1),  /* 24 */
    I_ABx(OP_CALLK, 16, 2),  /* 25 */
    I_ABC(OP_ANDK, 22, 8, 15),  /* 26 */
    I_ABC(OP_ADDK, 23, 8, 1),  /* 27 */
    I_ABC(OP_ANDK, 23, 23, 15),  /* 28 */
    I_ABC(OP_GETI2, 20, 2, 22),  /* 29 */
    I_ABC(OP_SETI2, 2, 23, 16),  /* 30 */
    I_ABC(OP_SGETF2, 24, 20, 0),  /* 31 */
    I_ABC(OP_SGETF2, 25, 16, 2),  /* 32 */
    I_ABC(OP_ADDI, 26, 24, 25),  /* 33 */
    I_ABC(OP_MOVE2, 28, 12, 0),  /* 34 */
    I_ABC(OP_MOVE2, 30, 20, 0),  /* 35 */
    I_ABx(OP_CALLK, 27, 1),  /* 36 */
    I_ABC(OP_ADDI, 1, 1, 27),  /* 37 */
    I_ABC(OP_ADDI, 1, 1, 26),  /* 38 */
    I_ABC(OP_ADDK, 8, 8, 1),  /* 39 */
    I_sBx(OP_JMP, -27),  /* 40 */
    I_ABx(OP_PRINTS, 0, 0),  /* 41: done */
    I_ABC(OP_PRINTI, 1, 0, 0),  /* 42 */
    I_ABC(OP_HALT, 0, 0, 0),  /* 43 */
};
static const uint32_t vec2_dot[] = {
    I_ABC(OP_SGETF2, 4, 0, 0),  /* 0 */
    I_ABC(OP_SGETF2, 5, 2, 0),  /* 1 */
    I_ABC(OP_MULI, 6, 4, 5),  /* 2 */
    I_ABC(OP_SGETF2, 4, 0, 1),  /* 3 */
    I_ABC(OP_SGETF2, 5, 2, 1),  /* 4 */
    I_ABC(OP_MULI, 4, 4, 5),  /* 5 */
    I_ABC(OP_ADDI, 6, 6, 4),  /* 6 */
    I_ABC(OP_SGETF2, 4, 0, 2),  /* 7 */
    I_ABC(OP_SGETF2, 5, 2, 2),  /* 8 */
    I_ABC(OP_MULI, 4, 4, 5),  /* 9 */
    I_ABC(OP_ADDI, 6, 6, 4),  /* 10 */
    I_ABC(OP_RET, 6, 0, 0),  /* 11 */
};
static const uint32_t vec2_bump[] = {
    I_ABC(OP_SGETF2, 3, 0, 0),  /* 0 */
    I_ABC(OP_ADDI, 3, 3, 2),  /* 1 */
    I_ABC(OP_SSETF2, 4, 0, 3),  /* 2 */
    I_ABC(OP_SGETF2, 3, 0, 1),  /* 3 */
    I_ABC(OP_SSETF2, 4, 1, 3),  /* 4 */
    I_ABC(OP_SGETF2, 3, 0, 2),  /* 5 */
    I_ABC(OP_SUBI, 3, 3, 2),  /* 6 */
    I_ABC(OP_SSETF2, 4, 2, 3),  /* 7 */
    I_ABC(OP_RET2, 4, 0, 0),  /* 8 */
};
static const fn_t struct2_fns[] = { { struct2_main, 1, 32 }, { vec2_dot, 4, 7 }, { vec2_bump, 3, 6 } };

int main(int argc, char** argv) {
    if (argc != 3) { fprintf(stderr, "usage: kqvm_proto <loop|fib|class|array|string|map|struct> <n>\n"); return 2; }
    int64_t n = strtoll(argv[2], NULL, 10);
    program_t p;
    if (!strcmp(argv[1], "loop")) { p.fns = loop_fns; p.strings = loop_strings; }
    else if (!strcmp(argv[1], "fib")) { p.fns = fib_fns; p.strings = fib_strings; }
    else if (!strcmp(argv[1], "class")) { p.fns = class_fns; p.strings = class_strings; }
    else if (!strcmp(argv[1], "array")) { p.fns = array_fns; p.strings = array_strings; }
    else if (!strcmp(argv[1], "string")) { p.fns = string_fns; p.strings = string_strings; }
    else if (!strcmp(argv[1], "map")) { p.fns = map_fns; p.strings = map_strings; }
    else if (!strcmp(argv[1], "struct")) { p.fns = struct_fns; p.strings = struct_strings; }
    else if (!strcmp(argv[1], "struct2")) { p.fns = struct2_fns; p.strings = struct_strings; }
    else { fprintf(stderr, "kqvm_proto: unknown program %s\n", argv[1]); return 2; }
    run(&p, n);
    return 0;
}
