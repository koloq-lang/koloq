/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* verify.h -- the load-time verifier.
 *
 * One pass over each function of a loaded module, before any of its code runs: every
 * opcode known, every instruction whole inside its function, every slot operand inside
 * the frame, every jump inside the function and on an instruction's first word, the
 * index operands inside their tables, the try table on instruction starts. It reads
 * the operand shapes from the opcode table (opcode.h, from doc/format/opcodes.md).
 *
 * The loaders refuse a module with a violation in code that can run (KQVM_LOAD_ERR_BAD_CODE,
 * KQVM_DYNLIB_ERR_BAD_CODE) before any of its code runs. KQVM_VERIFY_REPORT (1: stderr; a
 * path: appended there) also prints every violation and the cost; KQVM_NO_VERIFY skips the
 * check (the VM's own development only, undocumented).
 */
#ifndef KQVM_VERIFY_H
#define KQVM_VERIFY_H

#include <stdint.h>
#include "kqvm/vm.h"
#include "kqvm/opcode.h"

/* The instructions of two words: their second word carries an operand above 255 in its
 * upper 24 bits (doc/format/kqx.md). The debugger and the verifier both read it here. */
static inline int kqvm_op_extended(uint8_t op) {
    switch (op) {
        case KQVM_OP_CALLN: case KQVM_OP_GETFX: case KQVM_OP_SETFX: case KQVM_OP_SGETFX:
        case KQVM_OP_SSETFX: case KQVM_OP_AGETRANGE: case KQVM_OP_ASETRANGE: case KQVM_OP_SSLICE:
        case KQVM_OP_MGET: case KQVM_OP_NEWARRX: case KQVM_OP_ASPAWNX: case KQVM_OP_ASPAWNPX: case KQVM_OP_ASPAWNWX:
        case KQVM_OP_ACALLX: case KQVM_OP_ACALLWX: case KQVM_OP_ACALLAX: case KQVM_OP_ACALLWWX: case KQVM_OP_AEMITX:
        case KQVM_OP_ASUBX: case KQVM_OP_ASUBFROMX: case KQVM_OP_AUNSUBX:
            return 1;
        default:
            return 0;
    }
}

/* The rules, in the order of the plan's table. */
enum kqvm_verify_rule {
    KQVM_V_O1 = 0,   /* an opcode unknown, or an instruction cut by the function's end */
    KQVM_V_O2,       /* the last instruction lets the pc run past the function's end */
    KQVM_V_S1,       /* a slot operand outside the frame */
    KQVM_V_S2,       /* a call's or a count's window outside the frame */
    KQVM_V_J1,       /* a jump outside the function, or into the middle of an instruction */
    KQVM_V_K1,       /* a K[] index outside the function's constants */
    KQVM_V_K2,       /* a type operand that names a type of the VM's own (kqvm_type_id_nameable) */
    KQVM_V_I1,       /* a function, global, field, import or try index outside its table */
    KQVM_V_T1,       /* a try entry: its range, handler or finally not on the function's instructions */
    KQVM_V_F1,       /* the function record: a local's slot outside the frame */
    KQVM_V_N1,       /* a call to a native this VM does not have */
    KQVM_V_G1,       /* a write to a CONSTANT global outside a module's __init__ */
    KQVM_V_RULES
};

typedef struct kqvm_verify_report {
    uint32_t functions;
    uint64_t words;
    uint64_t counts[KQVM_V_RULES];
    uint32_t printed;           /* lines printed so far (bounded) */
    /* V0 survey: how far past the frame the slot operands reach */
    uint32_t s1_max_over;       /* the largest (slot - frame_size + 1) of a V-S1 */
    uint32_t s2_max_over;       /* the largest overshoot of a V-S2 window */
    uint64_t dead_words;        /* words no path reaches (not held to the rules) */
} kqvm_verify_report_t;

const char* kqvm_verify_rule_name(int rule);

/* Verifies the functions of `mod` (its fns, fields, globals and the import count it is
 * given); `what` names the module in the messages. Returns the number of violations. */
uint64_t kqvm_verify_module(const kqvm_prog_t* mod, uint32_t import_count, uint32_t global_count,
                           const char* what, kqvm_verify_report_t* rep, int print);

/* The loaders' entry: 1 when the module may run; 0 with `why` saying the first violation
 * ("<what>: function N (name), word W: V-xx ..."). */
int kqvm_verify_load(const kqvm_prog_t* mod, uint32_t import_count, uint32_t global_count, const char* what,
                    char* why, size_t why_size);

/* The loader's entry: runs kqvm_verify_module when KQVM_VERIFY_REPORT is set and prints a
 * summary line (and the time it took) on stderr. */
void kqvm_verify_report_module(const kqvm_prog_t* mod, uint32_t import_count, uint32_t global_count, const char* what);

#endif /* KQVM_VERIFY_H */
