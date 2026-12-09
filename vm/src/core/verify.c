/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* verify.c -- the load-time verifier (verify.h).
 *
 * One pass per function, driven by the opcode table: each operand letter of
 * doc/format/opcodes.md says what its field must be. A file that breaks a rule is refused.
 */
#define KQVM_OPCODE_TABLE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "kqvm/verify.h"
#include "kqvm/pal.h"

static const char* const kqvm_verify_rule_names[KQVM_V_RULES] = {
    "V-O1", "V-O2", "V-S1", "V-S2", "V-J1", "V-K1", "V-K2", "V-I1", "V-T1", "V-F1", "V-N1", "V-G1",
};

const char* kqvm_verify_rule_name(int rule) {
    return rule >= 0 && rule < KQVM_V_RULES ? kqvm_verify_rule_names[rule] : "?";
}

#define KQVM_VERIFY_MAX_LINES 40u

/* where the report goes: stderr, or the file KQVM_VERIFY_REPORT names (the V0 survey of a whole corpus) */
static FILE* kqvm_verify_out;

typedef struct kqvm_verify_ctx {
    const kqvm_prog_t* mod;
    const kqvm_fn_t* fn;
    uint32_t fn_index;
    uint32_t import_count;
    uint32_t global_count;
    int in_init;                /* the function is a module's __init__: it may write a CONSTANT global */
    const char* what;
    kqvm_verify_report_t* rep;
    int print;
    uint8_t* starts;            /* one byte per word of the function: 1 on an instruction's first word */
    uint8_t* reach;             /* one byte per word: 1 on an instruction that can run */
    uint32_t* work;             /* the reachability pass's work list */
    uint64_t found;
    char* first;                /* the first violation, written here when not NULL */
    int probe;                  /* the fast path: a violation only sets probe_hit */
    int probe_hit;
    uint32_t last;              /* the function's last instruction */
    size_t first_size;
    /* the opcode table's operand letters, decoded once per module: n, the letters, has a `J` */
    struct { uint8_t n; uint8_t jump; uint8_t words; uint8_t term; char l[4]; } shape[256];   /* words: 1 or 2; term: no fall-through */
} kqvm_verify_ctx_t;

static void kqvm_verify_fail(kqvm_verify_ctx_t* c, int rule, uint32_t at, const char* fmt, unsigned long long x, unsigned long long y) {
    if (c->probe) {
        c->probe_hit = 1;
        return;
    }
    c->rep->counts[rule]++;
    c->found++;
    int want_first = c->first != NULL && c->found == 1;
    if (!want_first && (!c->print || c->rep->printed >= KQVM_VERIFY_MAX_LINES)) return;
    char detail[160];
    snprintf(detail, sizeof detail, fmt, x, y);
    const char* name = "?";
    if (c->mod->rtti != NULL) {
        name = kqvm_rtti_string(c->mod->rtti, c->fn->name_idx);
        if (name == NULL) name = "?";
    }
    char line[512];
    /* each rule has its code, KQVM-E101 for the first (kqvm.md 6.2) */
    snprintf(line, sizeof line, "error[KQVM-E%d]: %s: function %u (%s), word %u: %s %s", 101 + rule, c->what,
             (unsigned)c->fn_index, name, (unsigned)at, kqvm_verify_rule_name(rule), detail);
    if (want_first) snprintf(c->first, c->first_size, "%s", line);
    if (!c->print || c->rep->printed >= KQVM_VERIFY_MAX_LINES) return;
    c->rep->printed++;
    fprintf(kqvm_verify_out != NULL ? kqvm_verify_out : stderr, "kqvm verify: %s\n", line);
}

/* the operand letters of an instruction, in order ("s s J" -> "ssJ"; "sBx" -> 'x') */
static int kqvm_verify_letters(const char* operands, char out[4]) {
    int n = 0;
    for (const char* p = operands; *p != '\0' && n < 4;) {
        while (*p == ' ') p++;
        if (*p == '\0') break;
        if (strncmp(p, "sBx", 3) == 0) { out[n++] = 'x'; p += 3; continue; }
        out[n++] = *p++;
        while (*p != '\0' && *p != ' ') p++;
    }
    return n;
}

static void kqvm_verify_slot(kqvm_verify_ctx_t* c, uint32_t at, uint32_t slot) {
    if (slot < c->fn->frame_size) return;
    uint32_t over = slot - c->fn->frame_size + 1u;
    if (over > c->rep->s1_max_over) c->rep->s1_max_over = over;
    kqvm_verify_fail(c, KQVM_V_S1, at, "slot %llu outside a frame of %llu", slot, c->fn->frame_size);
}

/* a window of `n` slots from slot `from`: arguments of a native, an actor's message, a result */
static void kqvm_verify_window(kqvm_verify_ctx_t* c, uint32_t at, uint32_t from, uint32_t n) {
    if ((uint64_t)from + n <= c->fn->frame_size) return;
    uint32_t over = (uint32_t)((uint64_t)from + n - c->fn->frame_size);
    if (over > c->rep->s2_max_over) c->rep->s2_max_over = over;
    kqvm_verify_fail(c, KQVM_V_S2, at, "window ending at slot %llu outside a frame of %llu", (unsigned long long)from + n - 1u, c->fn->frame_size);
}

static void kqvm_verify_k(kqvm_verify_ctx_t* c, uint32_t at, uint32_t k) {
    if (k >= c->fn->k_count) kqvm_verify_fail(c, KQVM_V_K1, at, "K index %llu of %llu constants", k, c->fn->k_count);
}

/* an actor call's method operand: K[k], and, when K[k] has bits 63 and 59 (a call through an
 * interface: the rank in the interface's table), K[k + 1] the interface's type id (V-K1, V-K2) */
static void kqvm_verify_type_k(kqvm_verify_ctx_t* c, uint32_t at, uint32_t k);
static void kqvm_verify_actor_method(kqvm_verify_ctx_t* c, uint32_t at, uint32_t k) {
    kqvm_verify_k(c, at, k);
    if (k < c->fn->k_count && (c->fn->k[k].v.u >> 63) != 0 && ((c->fn->k[k].v.u >> 59) & 1u) != 0) {
        kqvm_verify_type_k(c, at, k + 1u);
    }
}

/* a type operand: K[k] holds the type id (V-K1, then V-K2) */
static void kqvm_verify_type_k(kqvm_verify_ctx_t* c, uint32_t at, uint32_t k) {
    if (k >= c->fn->k_count) {
        kqvm_verify_k(c, at, k);
    } else if (c->fn->k[k].v.u > UINT32_MAX || !kqvm_type_id_nameable((uint32_t)c->fn->k[k].v.u)) {
        kqvm_verify_fail(c, KQVM_V_K2, at, "type operand K[%llu] names type %llu, a type of the VM's own", k, c->fn->k[k].v.u);
    }
}

static void kqvm_verify_field(kqvm_verify_ctx_t* c, uint32_t at, uint32_t idx) {
    uint64_t f = (uint64_t)c->fn->field_base + idx;
    if (f >= c->mod->field_count) kqvm_verify_fail(c, KQVM_V_I1, at, "field %llu of a table of %llu", f, c->mod->field_count);
}

/* a jump from the instruction at `at` (of `words` words) by `off` words */
static void kqvm_verify_jump(kqvm_verify_ctx_t* c, uint32_t at, uint32_t words, int32_t off) {
    int64_t target = (int64_t)at + words + off;
    if (target < 0 || target >= (int64_t)c->fn->count || !c->starts[target]) {
        kqvm_verify_fail(c, KQVM_V_J1, at, "jump to word %lld of a function of %llu words", (unsigned long long)target, c->fn->count);
    }
}

/* an absolute word index of TEXT (a try entry) on one of the function's instructions; `end_ok`: its end too */
static int kqvm_verify_on_start(const kqvm_verify_ctx_t* c, uint32_t word, int end_ok) {
    if (word < c->fn->start) return 0;
    uint32_t rel = word - c->fn->start;
    if (rel == c->fn->count) return end_ok;
    return rel < c->fn->count && c->starts[rel];
}

static int kqvm_verify_terminal(uint8_t op) {
    return op == KQVM_OP_RET || op == KQVM_OP_RET0 || op == KQVM_OP_THROW || op == KQVM_OP_RETHROW ||
           op == KQVM_OP_HALT || op == KQVM_OP_JMP;
}

/* the offset of a jump instruction (its `J` operand), 0 when `op` has none */
static int kqvm_verify_jump_offset(const kqvm_verify_ctx_t* c, uint8_t op, uint32_t w, int32_t* off) {
    if (!c->shape[op].jump) return 0;
    *off = kqvm_op_sig[op].form == KQVM_FORM_ASBX ? KQVM_SBX(w) : KQVM_SC(w);
    return 1;
}

static void kqvm_verify_instruction(kqvm_verify_ctx_t* c, uint32_t at, uint32_t words) {
    const kqvm_fn_t* fn = c->fn;
    uint32_t w = fn->code[at];
    uint8_t op = (uint8_t)KQVM_OP(w);
    const kqvm_op_sig_t* sig = &kqvm_op_sig[op];
    const char* l = c->shape[op].l;
    int n = c->shape[op].n;
    uint32_t a = KQVM_A(w), b = KQVM_B(w), cc = KQVM_C(w), bx = KQVM_BX(w);
    uint32_t field[4];
    /* the fields the letters take, by form */
    switch (sig->form) {
        case KQVM_FORM_ABX: case KQVM_FORM_ASBX:
            if (n == 1) { field[0] = bx; }                       /* `try T`, `jmp J` */
            else { field[0] = a; field[1] = bx; }
            break;
        default:
            field[0] = a; field[1] = b; field[2] = cc;
            break;
    }
    for (int i = 0; i < n; i++) {
        uint32_t v = field[i];
        switch (l[i]) {
            case 's': kqvm_verify_slot(c, at, v); break;
            case 'K': kqvm_verify_k(c, at, v); break;
            case 'g':
                if (v >= c->global_count) {
                    kqvm_verify_fail(c, KQVM_V_I1, at, "global %llu of %llu", v, c->global_count);
                } else if (op == KQVM_OP_STOREG && !c->in_init && c->mod->rtti != NULL && v < c->mod->rtti->global_count &&
                           (c->mod->rtti->globals[v].flags & KQVM_GLOBAL_CONSTANT) != 0) {
                    /* a `val`: only its module's __init__ gives it its value, before any actor reads it
                     * without the globals' lock */
                    kqvm_verify_fail(c, KQVM_V_G1, at, "storeg to global %llu, a CONSTANT one, outside a module's __init__", v, 0);
                }
                break;
            case 'f':
                if (v >= c->mod->fn_count) kqvm_verify_fail(c, KQVM_V_I1, at, "function %llu of %llu", v, c->mod->fn_count);
                else if (op == KQVM_OP_CALLK || op == KQVM_OP_CALLB) {
                    kqvm_verify_window(c, at, a + 1u, c->mod->fns[v].param_count);
                }
                break;
            case 'F': kqvm_verify_field(c, at, v); break;
            case 't':
                if (op != KQVM_OP_NARROW) {
                    kqvm_verify_type_k(c, at, v);
                } else if (!kqvm_type_id_nameable(v)) {                  /* `narrow` holds the type id itself */
                    kqvm_verify_fail(c, KQVM_V_K2, at, "narrow to type %llu, a type of the VM's own", v, 0);
                }
                break;
            case 'm':
                if (sig->form == KQVM_FORM_ABX) kqvm_verify_slot(c, at, a + 1u);  /* callm: self in A+1; Bx a vtable slot */
                else kqvm_verify_actor_method(c, at, v);                         /* an actor call: a K[] index */
                break;
            case 'i':
                if (v >= c->import_count) kqvm_verify_fail(c, KQVM_V_I1, at, "import %llu of %llu", v, c->import_count);
                break;
            case 'T':
                if (v >= fn->try_count) kqvm_verify_fail(c, KQVM_V_I1, at, "try %llu of %llu", v, fn->try_count);
                break;
            case 'n': kqvm_verify_window(c, at, a + 1u, v); break;
            case 'J':
                kqvm_verify_jump(c, at, words, sig->form == KQVM_FORM_ASBX ? KQVM_SBX(w) : KQVM_SC(w));
                break;
            case 'N':
                if (!kqvm_native_known(v)) {
                    kqvm_verify_fail(c, KQVM_V_N1, at, "native 0x%04llX, which this VM does not have: update the runtime", v, 0);
                }
                break;
            default: break;                                     /* k, x (sBx): any value */
        }
    }
    if (op == KQVM_OP_RET) kqvm_verify_window(c, at, a, 1u + fn->ret_slots);
    /* one slot past the arguments: the pool's name, the configuration, the time limit */
    if (op == KQVM_OP_ASPAWNP || op == KQVM_OP_ASPAWNW || op == KQVM_OP_ACALLWW) kqvm_verify_slot(c, at, a + 1u + cc);
    if (op == KQVM_OP_ASPAWNPX || op == KQVM_OP_ASPAWNWX || op == KQVM_OP_ACALLWWX) kqvm_verify_slot(c, at, a + 1u + b);
    if (words == 2) {
        uint32_t x = fn->code[at + 1u] >> 8;
        switch (op) {
            case KQVM_OP_CALLN: kqvm_verify_window(c, at, a + 1u, x); break;
            case KQVM_OP_GETFX: case KQVM_OP_SETFX: case KQVM_OP_SGETFX: case KQVM_OP_SSETFX:
                kqvm_verify_field(c, at, x); break;
            case KQVM_OP_AGETRANGE: case KQVM_OP_ASETRANGE: case KQVM_OP_SSLICE:
                kqvm_verify_slot(c, at, x); break;
            case KQVM_OP_MGET:
                if (x != 0xFFFFFFu) kqvm_verify_type_k(c, at, x);
                break;
            case KQVM_OP_NEWARRX: case KQVM_OP_ASPAWNX: case KQVM_OP_ASPAWNPX: case KQVM_OP_ASPAWNWX:
                kqvm_verify_type_k(c, at, x); break;
            case KQVM_OP_ACALLX: case KQVM_OP_ACALLWX: case KQVM_OP_ACALLAX: case KQVM_OP_ACALLWWX: case KQVM_OP_AEMITX:
            case KQVM_OP_ASUBX: case KQVM_OP_ASUBFROMX: case KQVM_OP_AUNSUBX:
                kqvm_verify_actor_method(c, at, x); break;
            default: break;
        }
    }
}

static void kqvm_verify_function(kqvm_verify_ctx_t* c) {
    const kqvm_fn_t* fn = c->fn;
    memset(c->starts, 0, fn->count);
    /* 0. the record */
    for (uint32_t i = 0; i < fn->local_count; i++) {
        if (fn->locals[i].slot >= fn->frame_size) {
            kqvm_verify_fail(c, KQVM_V_F1, 0, "local %llu in slot %llu", i, fn->locals[i].slot);
        }
    }
    if (fn->param_count > fn->frame_size) {
        kqvm_verify_fail(c, KQVM_V_F1, 0, "%llu parameter slots in a frame of %llu", fn->param_count, fn->frame_size);
    }
    /* 1. the instructions: known, whole */
    int whole = fn->count > 0;
    if (!whole) kqvm_verify_fail(c, KQVM_V_O2, 0, "an empty function", 0, 0);
    for (uint32_t p = 0; p < fn->count;) {
        uint8_t op = (uint8_t)KQVM_OP(fn->code[p]);
        if (!kqvm_op_sig[op].valid) {
            kqvm_verify_fail(c, KQVM_V_O1, p, "opcode 0x%02llx unknown", op, 0);
            whole = 0;
        }
        uint32_t words = c->shape[op].words;
        if (p + words > fn->count) {
            kqvm_verify_fail(c, KQVM_V_O1, p, "instruction of %llu words cut by the function's end (%llu words)", words, fn->count);
            whole = 0;
            break;
        }
        c->starts[p] = (uint8_t)words;          /* the instruction's length, read by the steps below */
        c->last = p;
        p += words;
    }
    /* 2. the tries: their range, handler and finally on the function's instructions; the
     * finally a try names starts with `finally T` of that try, so that its `finally_end`
     * finds the exception the VM parked for it and raises it again */
    for (uint32_t i = 0; i < fn->try_count; i++) {
        const kqvm_try_t* t = &fn->tries[i];
        if (t->start > t->end || !kqvm_verify_on_start(c, t->start, 0) || !kqvm_verify_on_start(c, t->end, 1) ||
            !kqvm_verify_on_start(c, t->handler, 0) || (t->finally_ != UINT32_MAX && !kqvm_verify_on_start(c, t->finally_, 0))) {
            kqvm_verify_fail(c, KQVM_V_T1, t->start >= fn->start ? t->start - fn->start : 0, "try %llu (handler at word %llu)", i, t->handler);
        } else if (t->finally_ != UINT32_MAX) {
            /* the clauses of one `try` share its range; the VM parks the exception under the first
             * of them (the innermost try, first in table order), and `finally T` must name it */
            uint32_t first = i;
            for (uint32_t j = 0; j < i; j++) {
                if (fn->tries[j].start == t->start && fn->tries[j].end == t->end) { first = j; break; }
            }
            uint32_t fw = fn->code[t->finally_ - fn->start];
            if (KQVM_OP(fw) != KQVM_OP_FINALLY || KQVM_BX(fw) != first) {
                kqvm_verify_fail(c, KQVM_V_T1, t->finally_ - fn->start, "try %llu: its finally does not start with `finally %llu`", i, first);
            }
        }
    }
    if (!whole) return;
    /* 3 bis. The fast path, exact in the common case: every instruction, dead ones too, checked
     * in one linear pass. Nothing found and a last instruction that cannot fall through: no
     * path can break a rule, and what can run need not be computed. Otherwise (a violation that
     * may lie in dead code, a last instruction that falls through), the steps below decide. The
     * report (print) always takes them: it counts the dead words. */
    if (!c->print) {
        c->probe = 1;
        c->probe_hit = 0;
        for (uint32_t p = 0; p < fn->count && !c->probe_hit; p += c->starts[p]) {
            kqvm_verify_instruction(c, p, c->starts[p]);
        }
        c->probe = 0;
        if (!c->probe_hit && c->shape[(uint8_t)KQVM_OP(fn->code[c->last])].term) return;
    }
    /* 3. what can run: from the first word, the try handlers and finallies, along the fall-throughs
     * and the jumps. Two states: the normal flow (bit 1), and a finally the VM entered with an
     * exception parked (bit 2), where `finally_end` raises it again and does not fall through.
     * Dead code never runs: it is not held to the rules below, except that its jumps land in the
     * function (G1, after the loop). */
    memset(c->reach, 0, fn->count);
    uint32_t top = 0;
    uint32_t reached = 0;
    /* an instruction reached for the first time is checked then (4. the operands), once */
#define KQVM_VERIFY_PUSH(x, m) do { uint32_t x_ = (x); uint8_t m_ = (uint8_t)(m); \
        if (x_ < fn->count && c->starts[x_] && !(c->reach[x_] & m_)) { \
            if (c->reach[x_] == 0) { kqvm_verify_instruction(c, x_, c->starts[x_]); reached += c->starts[x_]; } \
            c->reach[x_] |= m_; c->work[top++] = (x_ << 1) | (m_ == 2u); } } while (0)
    KQVM_VERIFY_PUSH(0u, 1u);
    for (uint32_t i = 0; i < fn->try_count; i++) {
        const kqvm_try_t* t = &fn->tries[i];
        /* a clause of type `none` accepts no exception (a `try` with a finally only): its handler never runs */
        if (t->exc_type != KQVM_TYPE_NONE && t->handler >= fn->start) KQVM_VERIFY_PUSH(t->handler - fn->start, 1u);
        if (t->finally_ != UINT32_MAX && t->finally_ >= fn->start) KQVM_VERIFY_PUSH(t->finally_ - fn->start, 2u);
    }
    while (top > 0) {
        uint32_t item = c->work[--top];
        uint32_t p = item >> 1;
        uint8_t mode = (item & 1u) ? 2u : 1u;
        uint32_t w = fn->code[p];
        uint8_t op = (uint8_t)KQVM_OP(w);
        uint32_t words = c->starts[p];
        int32_t off;
        if (kqvm_verify_jump_offset(c, op, w, &off)) {
            int64_t target = (int64_t)p + words + off;
            if (target >= 0) KQVM_VERIFY_PUSH((uint32_t)target, mode);    /* a bad target is V-J1, below */
        }
        if (!c->shape[op].term && !(mode == 2u && op == KQVM_OP_FINALLYEND)) {
            if (p + words >= fn->count) {
                kqvm_verify_fail(c, KQVM_V_O2, p, "the pc runs past the function's end after this instruction (0x%02llx)", op, 0);
            } else {
                KQVM_VERIFY_PUSH(p + words, mode);
            }
        }
    }
#undef KQVM_VERIFY_PUSH
    /* a jump lands on an instruction of its function even where no path reaches it. Dead code
     * is not held to the other rules, but the compiler leaves no `jmp` to the function's end
     * after a `ret`: a jump outside the function, dead or not, is never something a compiler
     * writes. */
    for (uint32_t p = 0; p < fn->count; p += c->starts[p]) {
        if (c->reach[p] != 0) continue;
        uint32_t w = fn->code[p];
        int32_t off;
        if (kqvm_verify_jump_offset(c, (uint8_t)KQVM_OP(w), w, &off)) kqvm_verify_jump(c, p, c->starts[p], off);
    }
    c->rep->dead_words += fn->count - reached;   /* the words no path reaches */
}

/* A part of the module's functions, [from, to), verified by one thread: its own context, report
 * and first violation. The functions share nothing the verifier writes. */
typedef struct kqvm_verify_part {
    kqvm_verify_ctx_t c;
    kqvm_verify_report_t rep;
    uint32_t from;
    uint32_t to;
    int out_of_memory;
    char first[512];
} kqvm_verify_part_t;

static void kqvm_verify_part_run(void* arg) {
    kqvm_verify_part_t* part = (kqvm_verify_part_t*)arg;
    kqvm_verify_ctx_t* c = &part->c;
    const kqvm_prog_t* mod = c->mod;
    uint32_t widest = 1;
    for (uint32_t f = part->from; f < part->to; f++) {
        if (mod->fns[f].count > widest) widest = mod->fns[f].count;
    }
    c->starts = (uint8_t*)pal_alloc(widest);
    c->reach = (uint8_t*)pal_alloc(widest);
    c->work = (uint32_t*)pal_alloc((size_t)widest * 2u * sizeof(uint32_t));  /* a word in each state at most */
    if (c->starts == NULL || c->reach == NULL || c->work == NULL) {
        part->out_of_memory = 1;
    } else {
        for (uint32_t f = part->from; f < part->to; f++) {
            c->fn = &mod->fns[f];
            c->fn_index = f;
            {
                const char* name = mod->rtti != NULL ? kqvm_rtti_string(mod->rtti, c->fn->name_idx) : NULL;
                c->in_init = name != NULL && strncmp(name, "__init__", 8) == 0;
            }
            kqvm_verify_function(c);
            c->rep->functions++;
            c->rep->words += c->fn->count;
        }
    }
    pal_free(c->starts);
    pal_free(c->reach);
    pal_free(c->work);
    c->starts = c->reach = NULL;
    c->work = NULL;
}

/* A module of fewer words is verified by the calling thread alone: below it, starting the
 * threads costs more than they save. */
#define KQVM_VERIFY_WORDS_PER_THREAD 65536u
#define KQVM_VERIFY_MAX_THREADS 4u

/* -1: out of memory; otherwise the number of violations. A large module's functions are split
 * into consecutive parts of about the same number of words, one thread each; the parts are
 * merged in order, so that the first violation and the counts are those of one pass in order.
 * A printed report (`print`) is one pass in order, its lines in that order. */
static int64_t kqvm_verify_run(const kqvm_prog_t* mod, uint32_t import_count, uint32_t global_count, const char* what,
                              kqvm_verify_report_t* rep, int print, char* first, size_t first_size) {
    if (first != NULL && first_size > 0) first[0] = '\0';
    uint64_t total = 0;
    for (uint32_t f = 0; f < mod->fn_count; f++) {
        total += mod->fns[f].count;
    }
    uint32_t threads = 1;
    if (!print) {
        int32_t cpus = pal_sys_cpu_count();
        uint64_t by_size = total / KQVM_VERIFY_WORDS_PER_THREAD;
        threads = (uint32_t)(by_size < KQVM_VERIFY_MAX_THREADS ? by_size : KQVM_VERIFY_MAX_THREADS);
        if (cpus > 0 && threads > (uint32_t)cpus) threads = (uint32_t)cpus;
        if (threads < 1) threads = 1;
    }
    kqvm_verify_part_t* parts = (kqvm_verify_part_t*)pal_alloc_zeroed(sizeof(kqvm_verify_part_t) * threads);
    if (parts == NULL) {
        return -1;
    }
    /* the parts: consecutive functions, each part closed once it holds its share of the words */
    uint32_t f = 0;
    uint64_t done = 0;
    for (uint32_t t = 0; t < threads; t++) {
        kqvm_verify_part_t* part = &parts[t];
        kqvm_verify_ctx_t* c = &part->c;
        c->mod = mod;
        c->import_count = import_count;
        c->global_count = global_count;
        c->what = what;
        c->print = print;
        c->rep = threads == 1 ? rep : &part->rep;
        c->first = first != NULL ? part->first : NULL;
        c->first_size = sizeof part->first;
        for (unsigned op = 0; op < 256; op++) {
            c->shape[op].words = kqvm_op_extended((uint8_t)op) ? 2u : 1u;
            c->shape[op].term = (uint8_t)kqvm_verify_terminal((uint8_t)op);
            if (!kqvm_op_sig[op].valid) continue;
            c->shape[op].n = (uint8_t)kqvm_verify_letters(kqvm_op_sig[op].operands, c->shape[op].l);
            c->shape[op].jump = strchr(kqvm_op_sig[op].operands, 'J') != NULL;
        }
        part->from = f;
        uint64_t until = t + 1 == threads ? total : total * (t + 1) / threads;
        while (f < mod->fn_count && (t + 1 == threads || done < until)) {
            done += mod->fns[f].count;
            f++;
        }
        part->to = f;
    }
    pal_thread_t* started[KQVM_VERIFY_MAX_THREADS] = {NULL};
    for (uint32_t t = 1; t < threads; t++) {
        started[t] = pal_thread_create(kqvm_verify_part_run, &parts[t]);
        if (started[t] == NULL) {
            kqvm_verify_part_run(&parts[t]);    /* no thread: this one does that part too */
        }
    }
    kqvm_verify_part_run(&parts[0]);
    for (uint32_t t = 1; t < threads; t++) {
        if (started[t] != NULL) pal_thread_join(started[t]);
    }
    int64_t found = 0;
    int out_of_memory = 0;
    for (uint32_t t = 0; t < threads; t++) {
        const kqvm_verify_part_t* part = &parts[t];
        out_of_memory |= part->out_of_memory;
        if (first != NULL && first[0] == '\0' && part->c.found > 0) {
            snprintf(first, first_size, "%s", part->first);
        }
        found += (int64_t)part->c.found;
        if (threads > 1) {
            rep->functions += part->rep.functions;
            rep->words += part->rep.words;
            for (int r = 0; r < KQVM_V_RULES; r++) rep->counts[r] += part->rep.counts[r];
            if (part->rep.s1_max_over > rep->s1_max_over) rep->s1_max_over = part->rep.s1_max_over;
            if (part->rep.s2_max_over > rep->s2_max_over) rep->s2_max_over = part->rep.s2_max_over;
            rep->dead_words += part->rep.dead_words;
        }
    }
    pal_free(parts);
    return out_of_memory ? -1 : found;
}

uint64_t kqvm_verify_module(const kqvm_prog_t* mod, uint32_t import_count, uint32_t global_count,
                           const char* what, kqvm_verify_report_t* rep, int print) {
    int64_t n = kqvm_verify_run(mod, import_count, global_count, what, rep, print, NULL, 0);
    return n < 0 ? 0 : (uint64_t)n;
}

int kqvm_verify_load(const kqvm_prog_t* mod, uint32_t import_count, uint32_t global_count, const char* what,
                    char* why, size_t why_size) {
    kqvm_verify_report_module(mod, import_count, global_count, what);
    if (getenv("KQVM_NO_VERIFY") != NULL) return 1;       /* the VM's own development only: undocumented */
    kqvm_verify_report_t rep;
    memset(&rep, 0, sizeof rep);
    char first[512];
    int64_t n = kqvm_verify_run(mod, import_count, global_count, what, &rep, 0, first, sizeof first);
    if (n == 0) return 1;
    if (n < 0) snprintf(why, why_size, "%s: out of memory while verifying its code", what);
    else if (n == 1) snprintf(why, why_size, "%s", first);
    else snprintf(why, why_size, "%s (and %lld more)", first, (long long)(n - 1));
    return 0;
}

void kqvm_verify_report_module(const kqvm_prog_t* mod, uint32_t import_count, uint32_t global_count, const char* what) {
    char* dest = pal_env_get("KQVM_VERIFY_REPORT");   /* a UTF-8 path, Windows included */
    if (dest == NULL) return;
    FILE* out = stderr;
    if (strcmp(dest, "1") != 0) {
        out = pal_fopen(dest, "a");
        if (out == NULL) {
            pal_free(dest);
            return;
        }
    }
    pal_free(dest);
    kqvm_verify_out = out;
    kqvm_verify_report_t rep;
    memset(&rep, 0, sizeof rep);
    uint64_t t0 = pal_time_monotonic_ns();
    uint64_t found = kqvm_verify_module(mod, import_count, global_count, what, &rep, 1);
    uint64_t t1 = pal_time_monotonic_ns();
    fprintf(out, "kqvm verify: %s: %u functions, %llu words, %llu us, %llu violations:", what, (unsigned)rep.functions,
            (unsigned long long)rep.words, (unsigned long long)((t1 - t0) / 1000u), (unsigned long long)found);
    for (int r = 0; r < KQVM_V_RULES; r++) {
        if (rep.counts[r] != 0) fprintf(out, " %s=%llu", kqvm_verify_rule_name(r), (unsigned long long)rep.counts[r]);
    }
    if (rep.dead_words != 0) fprintf(out, " (dead code: %llu words)", (unsigned long long)rep.dead_words);
    if (rep.s1_max_over != 0 || rep.s2_max_over != 0) {
        fprintf(out, " (slots past the frame: S1 %u, S2 %u)", (unsigned)rep.s1_max_over, (unsigned)rep.s2_max_over);
    }
    fputc('\n', out);
    kqvm_verify_out = NULL;
    if (out != stderr) fclose(out);
}
