/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* DAP server of `kqvm-dbg`: Stops (on the VM thread) and the stack trace (on the request thread, while stopped).
 * Part of the DAP server (dap_server.c and the dap_*.c beside it); what the parts share
 * is in dap_internal.h. */

#include "kqvm/kqvm_config.h"

#if KQVM_ENABLE_DEBUG

#include "kqvm/cpu.h"
#include "kqvm/opcode.h"
#include "kqvm/dap.h"
#include "kqvm/vm.h"   /* the frames are read from the VM's structures, with no call into core */
#include "kqvm/dap_json.h"
#include "kqvm/debuginfo.h"
#include "kqvm/pal.h"
#include "kqvm/memory.h"
#include "kqvm/actor.h"
#include "kqvm/rtti.h"
#include "kqvm/verify.h"
#include "kqvm/program.h" /* the receivers table: a step into an `emit` */

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include "dap_internal.h"

/* ---- Stops (VM thread) ------------------------------------------------------------ */


/* The VM a CPU runs, NULL for a CPU that runs no code. */
const kqvm_vm_t* kqvm_dap_vm(const kqvm_cpu_t* cpu) {
    return (const kqvm_vm_t*)cpu->vm;
}

/* The TEXT word of the instruction `cpu` is about to run, when it is one of the program's
 * own (not a library's) -- the line table's unit. 0 when there is none. */
int kqvm_dap_cur_offset(const kqvm_cpu_t* cpu, uint32_t* out) {
    const kqvm_vm_t* vm = kqvm_dap_vm(cpu);
    if (vm == NULL) {
        return 0;
    }
    if (cpu == KQVM_DBG_LOAD(&g_dap.throw_cpu)) {
        *out = KQVM_DBG_LOAD(&g_dap.throw_word);
        return 1;
    }
    const kqvm_fn_t* fn = vm->fn;
    if (fn == NULL || vm->pc == NULL || fn->code == NULL || (fn->module != NULL && fn->module != vm->prog)) {
        return 0;
    }
    if (cpu->self_actor != NULL &&
        (vm->message_done || vm->depth == 0 || vm->calls[0].ret_pc != &vm->sentinel_word)) {
        return 0;                      /* an actor between two messages (or not started): the VM keeps an old position */
    }
    if (vm->pc < fn->code || vm->pc >= fn->code + fn->count) {
        return 0;                      /* the root's sentinel word, a message's root */
    }
    *out = fn->start + (uint32_t)(vm->pc - fn->code);
    return 1;
}

static void kqvm_dap_park(kqvm_cpu_t* cpu);

/* Whether a CPU other than `self` still runs Koloq code: a thread runs it (kqvm_dap_on_exec) and
 * it has not parked. mx taken. */
static int kqvm_dap_others_run(const kqvm_cpu_t* self) {
    for (size_t i = 0; i < g_dap.exec_len; i++) {
        if (g_dap.exec[i].cpu != self && g_dap.exec[i].depth > 0 && !kqvm_dap_cpu_readable(g_dap.exec[i].cpu)) {
            return 1;
        }
    }
    return 0;
}

/* Reports the stop of `cpu` (`text` for an exception), then parks the VM
 * thread until a resume request. */
static void kqvm_dap_stop_ex(kqvm_cpu_t* cpu, const char* reason, const char* text,
                            const char* description, const int* hit_ids, size_t hit_count);

void kqvm_dap_stop_at(kqvm_cpu_t* cpu, const char* reason, const char* text) {
    kqvm_dap_stop_ex(cpu, reason, text, text, NULL, 0);
}

/* The stop, with a `description` of its own (e.g. "Data
 * breakpoint #N hit") and the breakpoints that caused it
 * (hitBreakpointIds, none when hit_count is 0). */
static void kqvm_dap_stop_ex(kqvm_cpu_t* cpu, const char* reason, const char* text,
                            const char* description, const int* hit_ids, size_t hit_count) {
    pal_mutex_lock(g_dap.mx);
    /* Another actor holds the stop: this one is reported once it is over
     * (DAP has one `stopped` at a time for an all-threads stop). */
    while (KQVM_DBG_LOAD(&g_dap.stopped)) {
        pal_mutex_unlock(g_dap.mx);
        kqvm_dap_park(cpu);
        pal_mutex_lock(g_dap.mx);
    }
    KQVM_DBG_STORE(&g_dap.step_mode, KQVM_DAP_STEP_NONE); /* whatever stopped us ends a step */
    KQVM_DBG_STORE(&g_dap.step_cpu, NULL);
    KQVM_DBG_STORE(&g_dap.step_signal, 0);
    KQVM_DBG_STORE(&g_dap.step_call, 0);
    KQVM_DBG_STORE(&g_dap.step_reply, 0);
    KQVM_DBG_STORE(&g_dap.pause_requested, 0);
    KQVM_DBG_STORE(&g_dap.stopped, 1);
    g_dap.stop_reported = 0;
    KQVM_DBG_STORE(&g_dap.stop_cpu, cpu);
    pal_cond_broadcast(g_dap.cv); /* a pause waiting for its stop */
    /* An all-threads stop is reported once the other CPUs that run Koloq code have parked at
     * their next instruction: a request that follows the event reads a program at rest (a thread
     * named PAUSED, not RUNNING). One in a long native call parks only when it returns: the wait
     * is bounded, as a pause's, and that CPU is then shown running. */
    uint64_t deadline = pal_time_monotonic_ns() + 200ull * 1000000ull;
    while (kqvm_dap_others_run(cpu) && pal_time_monotonic_ns() < deadline) {
        pal_cond_timedwait(g_dap.cv, g_dap.mx, deadline);
    }
    pal_mutex_unlock(g_dap.mx);

    /* The bodies clients expect: `entry` and `pause` without
     * allThreadsStopped, `step` without preserveFocusHint. */
    kqvm_json_t* body = kqvm_json_object();
    kqvm_json_set(body, "reason", kqvm_json_string(reason));
    kqvm_json_set(body, "threadId", kqvm_json_int((int64_t)cpu->actor_id));
    int is_entry = strcmp(reason, "entry") == 0;
    int is_pause = strcmp(reason, "pause") == 0;
    if (!is_entry && !is_pause) {
        kqvm_json_set(body, "allThreadsStopped", kqvm_json_bool(1));
    }
    if (text != NULL) {
        kqvm_json_set(body, "text", kqvm_json_string(text));
    }
    if (description != NULL) {
        kqvm_json_set(body, "description", kqvm_json_string(description));
    }
    if (hit_count > 0) {
        kqvm_json_t* ids = kqvm_json_array();
        for (size_t i = 0; i < hit_count; i++) kqvm_json_push(ids, kqvm_json_int(hit_ids[i]));
        kqvm_json_set(body, "hitBreakpointIds", ids);
    }
    if (strcmp(reason, "breakpoint") == 0 || strcmp(reason, "function breakpoint") == 0 ||
        strcmp(reason, "exception") == 0 || strcmp(reason, "data breakpoint") == 0 || is_entry) {
        kqvm_json_set(body, "preserveFocusHint", kqvm_json_bool(0));
    }
    kqvm_dap_event("stopped", body);

    pal_mutex_lock(g_dap.mx);
    g_dap.stop_reported = 1;
    pal_cond_broadcast(g_dap.cv); /* configurationDone, answered after this event */
    /* Until resumed -- or until another CPU, waiting to report its own
     * stop, took over at once: this one then parks at its next
     * instruction. */
    while (KQVM_DBG_LOAD(&g_dap.stopped) && KQVM_DBG_LOAD(&g_dap.stop_cpu) == cpu) {
        pal_cond_wait(g_dap.resume_cv, g_dap.mx);
    }
    pal_mutex_unlock(g_dap.mx);
}

static void kqvm_dap_stop(kqvm_cpu_t* cpu, const char* reason) {
    kqvm_dap_stop_at(cpu, reason, NULL);
}


/* Stop decision at a breakpoint address (conditions, logpoints): below. */

/* Call depth: the VM's call stack (a callee's first word is in its own frame already). */
static int kqvm_dap_depth(const kqvm_cpu_t* cpu) {
    const kqvm_vm_t* vm = kqvm_dap_vm(cpu);
    return vm != NULL ? (int)vm->depth : 0;
}


/* Whether the step in progress ends at `pc`. */
static int kqvm_dap_step_done(const kqvm_cpu_t* cpu, uint32_t offset) {
    const char* file;
    uint32_t line, column;
    if (g_dap.step_instr) {
        /* granularity "instruction": the next instruction run, whatever its line (the
         * Disassembly view). A CPU parked before its current instruction meets it first. */
        if (g_dap.step_skip_first) {
            g_dap.step_skip_first = 0;
            return 0;
        }
        switch (KQVM_DBG_LOAD(&g_dap.step_mode)) {
            case KQVM_DAP_STEP_IN:
                return 1;
            case KQVM_DAP_STEP_OVER:
                return kqvm_dap_depth(cpu) <= g_dap.step_depth;
            case KQVM_DAP_STEP_OUT:
                return kqvm_dap_depth(cpu) <= g_dap.step_depth - 1;
            default:
                return 0;
        }
    }
    if (!kqvm_dap_source_of(offset, &file, &line, &column)) {
        return 0; /* only ever stop on a known source line */
    }
    /* Never on a function's declaration line (its ENTER, its frame
     * reservation): a step into a function lands on the first line of its
     * body, never on its header. */
    const kqvm_function_desc_t* fn = kqvm_dap_function_at(offset);
    if (fn != NULL && offset >= fn->start_offset && offset < kqvm_dap_function_body(fn)) {
        return 0;
    }
    int moved = line != g_dap.step_line || file == NULL || g_dap.step_file == NULL ||
                strcmp(file, g_dap.step_file) != 0;
    switch (KQVM_DBG_LOAD(&g_dap.step_mode)) {
        case KQVM_DAP_STEP_IN:
            return moved;
        case KQVM_DAP_STEP_OVER:
            return moved && kqvm_dap_depth(cpu) <= g_dap.step_depth;
        case KQVM_DAP_STEP_OUT:
            return kqvm_dap_depth(cpu) <= g_dap.step_depth - 1;
        default:
            return 0;
    }
}

/* The instruction at `p` read for its constant: a wide form is reported as its short one, its
 * K index taken from the extension word that follows (`end` bounds the code); any other, as it
 * is, with B. */
static uint8_t kqvm_dap_k_op(const uint32_t* p, const uint32_t* end, uint32_t* k) {
    uint8_t op = (uint8_t)KQVM_OP(*p);
    uint8_t short_op;
    switch (op) {
        case KQVM_OP_ACALLX: short_op = KQVM_OP_ACALL; break;
        case KQVM_OP_ACALLWX: short_op = KQVM_OP_ACALLW; break;
        case KQVM_OP_ACALLAX: short_op = KQVM_OP_ACALLA; break;
        case KQVM_OP_ACALLWWX: short_op = KQVM_OP_ACALLWW; break;
        case KQVM_OP_AEMITX: short_op = KQVM_OP_AEMIT; break;
        default:
            *k = KQVM_B(*p);
            return op;
    }
    if (p + 1 >= end) {
        *k = UINT32_MAX;
        return 0;
    }
    *k = p[1] >> 8;
    return short_op;
}

/* The signal the line of `cpu` emits from its current instruction on (an AEMIT before the
 * line ends): its constant pair -- the rank with bits 63 and 59, then the declaring type. */
static int kqvm_dap_line_emits(kqvm_cpu_t* cpu, const char* file, uint32_t line, kqvm_type_id_t* type,
                              uint32_t* rank) {
    const kqvm_vm_t* vm = kqvm_dap_vm(cpu);
    if (vm == NULL || vm->fn == NULL || vm->pc == NULL || file == NULL) {
        return 0;
    }
    const kqvm_fn_t* fn = vm->fn;
    if (fn->code == NULL || vm->pc < fn->code || vm->pc >= fn->code + fn->count) {
        return 0;
    }
    for (const uint32_t* p = vm->pc; p < fn->code + fn->count; p += kqvm_op_extended((uint8_t)KQVM_OP(*p)) ? 2 : 1) {
        const char* f;
        uint32_t l, c;
        uint32_t off = fn->start + (uint32_t)(p - fn->code);
        if (kqvm_dap_source_of(off, &f, &l, &c) && (l != line || f == NULL || strcmp(f, file) != 0)) {
            return 0;
        }
        uint32_t k;
        if (kqvm_dap_k_op(p, fn->code + fn->count, &k) != KQVM_OP_AEMIT || k + 1u >= fn->k_count) {
            continue;
        }
        uint64_t v = fn->k[k].v.u;
        if ((v & KQVM_METHOD_SLOT_BIT) == 0 || (v & KQVM_METHOD_VIA_BIT) == 0) {
            continue;
        }
        *rank = (uint32_t)(v & 0xFFFFFFu);
        *type = (kqvm_type_id_t)fn->k[k + 1u].v.u;
        return 1;
    }
    return 0;
}

/* The actor call the line of `cpu` makes from its current instruction on (an ACALL, ACALLW,
 * ACALLA or ACALLWW before the line ends): its TEXT word and the slot that will hold the actor --
 * read when the call runs, the line loading it first -- and the function its method constant
 * names: NULL when the method is reached through an interface or a slot of the receiver's
 * table, or lives in another module. */
static int kqvm_dap_line_calls(kqvm_cpu_t* cpu, const char* file, uint32_t line, uint32_t* at, uint32_t* slot,
                              const struct kqvm_fn** target) {
    const kqvm_vm_t* vm = kqvm_dap_vm(cpu);
    if (vm == NULL || vm->fn == NULL || vm->pc == NULL || vm->base == NULL || file == NULL) {
        return 0;
    }
    const kqvm_fn_t* fn = vm->fn;
    if (fn->code == NULL || vm->pc < fn->code || vm->pc >= fn->code + fn->count) {
        return 0;
    }
    for (const uint32_t* p = vm->pc; p < fn->code + fn->count; p += kqvm_op_extended((uint8_t)KQVM_OP(*p)) ? 2 : 1) {
        const char* f;
        uint32_t l, c;
        uint32_t off = fn->start + (uint32_t)(p - fn->code);
        if (kqvm_dap_source_of(off, &f, &l, &c) && (l != line || f == NULL || strcmp(f, file) != 0)) {
            return 0;
        }
        uint32_t k;
        uint8_t op = kqvm_dap_k_op(p, fn->code + fn->count, &k);
        if (op != KQVM_OP_ACALL && op != KQVM_OP_ACALLW && op != KQVM_OP_ACALLA && op != KQVM_OP_ACALLWW) {
            continue;
        }
        uint32_t a = KQVM_A(*p);
        if (a >= fn->frame_size || k >= fn->k_count) {
            return 0;
        }
        *at = off;
        *slot = a;
        *target = NULL;
        uint64_t m = fn->k[k].v.u;
        if ((m & KQVM_METHOD_SLOT_BIT) == 0) {
            uint32_t module = (m & KQVM_FNREF_BIT) ? KQVM_FNREF_MODULE(m) : 0;
            uint32_t index = KQVM_FNREF_INDEX(m);
            if (module == 0 && vm->prog != NULL && index < vm->prog->fn_count) {
                *target = &vm->prog->fns[index];
            }
        }
        return 1;
    }
    return 0;
}

/* Whether `cpu`, at `offset`, is the actor a step into a call waits for, starting the body of
 * the message: the function the call names, or any when it names none. */
static int kqvm_dap_call_entry(kqvm_cpu_t* cpu, uint32_t offset) {
    const kqvm_vm_t* vm = kqvm_dap_vm(cpu);
    if (vm == NULL || vm->fn == NULL || cpu->actor_id != KQVM_DBG_LOAD(&g_dap.step_call_actor) || vm->depth != 1) {
        return 0;
    }
    if (g_dap.step_call_fn != NULL && vm->fn != g_dap.step_call_fn) {
        return 0;
    }
    const kqvm_function_desc_t* desc = kqvm_dap_function_at(offset);
    return desc != NULL && offset == kqvm_dap_function_body(desc);
}

/* Whether `cpu`, at `offset`, is the sender a step out of a handler waits for, starting the body of
 * the message that hands it the reply: its one argument is the future of that correlation. */
static int kqvm_dap_reply_entry(kqvm_cpu_t* cpu, uint32_t offset) {
    const kqvm_vm_t* vm = kqvm_dap_vm(cpu);
    if (vm == NULL || vm->fn == NULL || vm->base == NULL || cpu->actor_id != g_dap.step_reply_actor || vm->depth != 1 ||
        vm->fn->frame_size < 2u) {
        return 0;
    }
    const kqvm_function_desc_t* desc = kqvm_dap_function_at(offset);
    if (desc == NULL || offset != kqvm_dap_function_body(desc)) {
        return 0;
    }
    return vm->base[1].tag == KQVM_TYPE_FUTURE && vm->base[1].v.u == g_dap.step_reply_correlation;
}

/* Whether `cpu`, at `offset`, starts the body of a method receiving the signal a step into an
 * `emit` waits for: the receivers table of the program names it for that signal. */
static int kqvm_dap_receiver_entry(kqvm_cpu_t* cpu, uint32_t offset) {
    const kqvm_vm_t* vm = kqvm_dap_vm(cpu);
    if (vm == NULL || vm->prog == NULL || vm->fn == NULL) {
        return 0;
    }
    const kqvm_prog_t* prog = vm->prog;
    int receives = 0;
    for (uint32_t i = 0; i < prog->receiver_count && !receives; i++) {
        const kqvm_receiver_t* r = &prog->receivers[i];
        receives = r->signal_type == g_dap.step_signal_type && r->signal_rank == g_dap.step_signal_rank &&
                   r->function_index < prog->fn_count && &prog->fns[r->function_index] == vm->fn;
    }
    if (!receives) {
        return 0;
    }
    const kqvm_function_desc_t* desc = kqvm_dap_function_at(offset);
    return desc != NULL && offset == kqvm_dap_function_body(desc);
}

/* Stop-the-world: while the program is stopped, every other CPU waits here,
 * before its next instruction. A CPU blocked elsewhere (a reply wait, a
 * blocking call, a worker between messages) runs no instruction, so it is
 * stopped already -- and parks here if it wakes up. The VM has no
 * safepoint of its own to reuse: each actor collects its own heap. */
static void kqvm_dap_park(kqvm_cpu_t* cpu) {
    pal_mutex_lock(g_dap.mx);
    int slot = g_dap.parked_len < sizeof(g_dap.parked) / sizeof(g_dap.parked[0]);
    if (slot) g_dap.parked[g_dap.parked_len++] = cpu;
    pal_cond_broadcast(g_dap.cv); /* a stop waiting for the others to park */
    while (KQVM_DBG_LOAD(&g_dap.stopped) && cpu != KQVM_DBG_LOAD(&g_dap.stop_cpu)) {
        pal_cond_wait(g_dap.resume_cv, g_dap.mx);
    }
    for (size_t i = 0; slot && i < g_dap.parked_len; i++) {
        if (g_dap.parked[i] == cpu) {
            g_dap.parked[i] = g_dap.parked[--g_dap.parked_len];
            break;
        }
    }
    pal_mutex_unlock(g_dap.mx);
}

static void kqvm_dap_instruction(kqvm_cpu_t* cpu);

int kqvm_dap_on_instruction(kqvm_cpu_t* cpu) {
    kqvm_dap_instruction(cpu);
    if (!KQVM_DBG_LOAD(&g_dap.terminate_pending)) {
        return 0;
    }
    /* Checked after any park or stop: a terminateThreads served meanwhile
     * applies before this instruction runs. */
    int terminated = 0;
    pal_mutex_lock(g_dap.mx);
    for (size_t i = 0; i < g_dap.terminating_len; i++) {
        if (g_dap.terminating[i] == cpu) {
            g_dap.terminating[i] = g_dap.terminating[--g_dap.terminating_len];
            KQVM_DBG_STORE(&g_dap.terminate_pending, g_dap.terminating_len > 0);
            cpu->status = KQVM_STATUS_TERMINATED;
            terminated = 1;
            break;
        }
    }
    pal_mutex_unlock(g_dap.mx);
    return terminated;
}


static void kqvm_dap_instruction(kqvm_cpu_t* cpu) {
    if (KQVM_DBG_LOAD(&g_dap.stopped) && cpu != KQVM_DBG_LOAD(&g_dap.stop_cpu)) {
        kqvm_dap_park(cpu);
    }
    const char* src_file;
    uint32_t src_line, src_col;
    uint32_t data_off = 0;
    if (KQVM_DBG_LOAD(&kqvm_debug_mem_watch) && kqvm_dap_cur_offset(cpu, &data_off) &&
        kqvm_dap_source_of(data_off, &src_file, &src_line, &src_col)) {
        /* An instruction of this CPU touched a watched range. Reported on
         * a source line: a store inside a runtime helper (an array insert)
         * stops where the program's own code resumes, as a step would. */
        int ids[16];
        size_t n = kqvm_dap_data_hit(cpu, ids, 16);
        if (n > 0) {
            char description[64];
            snprintf(description, sizeof(description), "Data breakpoint #%d hit", ids[0]);
            kqvm_dap_stop_ex(cpu, "data breakpoint", NULL, description, ids, n);
            return;
        }
    }
    if (KQVM_DBG_LOAD(&g_dap.bp_count) == 0 && !KQVM_DBG_LOAD(&g_dap.entry_pending) && KQVM_DBG_LOAD(&g_dap.step_mode) == KQVM_DAP_STEP_NONE &&
        !KQVM_DBG_LOAD(&g_dap.pause_requested)) {
        return;
    }
    uint32_t offset;
    if (!kqvm_dap_cur_offset(cpu, &offset)) {
        return;
    }
    if (KQVM_DBG_LOAD(&g_dap.entry_pending) && cpu == g_dap.root_cpu && offset == g_dap.entry_offset) {
        KQVM_DBG_STORE(&g_dap.entry_pending, 0);
        kqvm_dap_stop(cpu, "entry");
        return;
    }
    if (offset < g_dap.text_size && KQVM_DBG_LOAD(&g_dap.bp_mark[offset]) != 0) {
        const char* reason = kqvm_dap_breakpoint_decision(cpu, offset);
        if (reason != NULL) {
            kqvm_dap_stop(cpu, reason);
            return;
        }
    }
    if (KQVM_DBG_LOAD(&g_dap.pause_requested)) {
        kqvm_dap_stop(cpu, "pause");
        return;
    }
    if (KQVM_DBG_LOAD(&g_dap.step_mode) == KQVM_DAP_STEP_NONE) {
        return;
    }
    if (KQVM_DBG_LOAD(&g_dap.step_signal)) {
        /* a step into an `emit`: on whichever actor first starts a receiver of the signal; the
         * emitter's own step does not end it */
        if (kqvm_dap_receiver_entry(cpu, offset)) {
            kqvm_dap_stop(cpu, "step");
        }
        return;
    }
    if (KQVM_DBG_LOAD(&g_dap.step_reply)) {
        /* a step out of a handler whose reply a reply call routes: in the sender, at the method
         * that receives it; the handler's own end does not end it */
        if (kqvm_dap_reply_entry(cpu, offset)) {
            kqvm_dap_stop(cpu, "step");
        }
        return;
    }
    if (KQVM_DBG_LOAD(&g_dap.step_call)) {
        /* a step into a call to another actor: the actor read when the caller makes the call (a
         * call to nil, or to itself, is then an ordinary step); stopped when it starts the message */
        if (KQVM_DBG_LOAD(&g_dap.step_call_actor) == 0 && cpu == KQVM_DBG_LOAD(&g_dap.step_cpu) && offset == g_dap.step_call_at) {
            const kqvm_vm_t* vm = kqvm_dap_vm(cpu);
            uint64_t callee = vm != NULL && vm->base != NULL ? vm->base[g_dap.step_call_slot].v.u : 0;
            if (callee == 0 || callee == cpu->actor_id) {
                KQVM_DBG_STORE(&g_dap.step_call, 0);
                return;
            }
            KQVM_DBG_STORE(&g_dap.step_call_actor, callee);
        }
        if (kqvm_dap_call_entry(cpu, offset)) {
            kqvm_dap_stop(cpu, "step");
        }
        return;
    }
    if (cpu == KQVM_DBG_LOAD(&g_dap.step_cpu) && kqvm_dap_step_done(cpu, offset)) {
        kqvm_dap_stop(cpu, "step");
    }
}

static void kqvm_dap_resume(void) {
    pal_mutex_lock(g_dap.mx);
    g_dap.var_len = 0; /* every handed-out reference dies with the stop */
    g_dap.hit_line = 0;
    KQVM_DBG_STORE(&g_dap.throw_cpu, NULL);
    KQVM_DBG_STORE(&g_dap.stopped, 0);
    KQVM_DBG_STORE(&g_dap.stop_cpu, NULL);
    pal_cond_broadcast(g_dap.resume_cv);
    pal_mutex_unlock(g_dap.mx);
}

void kqvm_dap_on_continue(const kqvm_json_t* req) {
    kqvm_json_t* body = kqvm_json_object();
    kqvm_json_set(body, "allThreadsContinued", kqvm_json_bool(1));
    kqvm_dap_respond(req, 1, body, NULL);
    kqvm_dap_resume();
}

/* next / stepIn / stepOut: answered at once; the stop comes as an event. */
void kqvm_dap_on_step(const kqvm_json_t* req, int mode) {
    int64_t tid = kqvm_json_get_int(kqvm_json_get(req, "arguments"), "threadId", 1);
    const char* granularity = kqvm_json_get_string(kqvm_json_get(req, "arguments"), "granularity");
    int by_instruction = granularity != NULL && strcmp(granularity, "instruction") == 0;
    const char* error = NULL;
    pal_mutex_lock(g_dap.mx);
    if (!KQVM_DBG_LOAD(&g_dap.stopped)) {
        error = "The program is not stopped";
    } else if (!kqvm_dap_view_thread(tid)) {
        error = g_dap.view_native ? KQVM_DAP_RUNS_NATIVE : "This thread is not running any code (an actor waiting for a message)";
    } else {
        /* The step belongs to the requested thread: the others run until it
         * ends, then stop with it. */
        const char* file = NULL;
        uint32_t line = 0, column;
        uint32_t view_off = 0;
        if (!kqvm_dap_view_offset(&view_off) || !kqvm_dap_source_of(view_off, &file, &line, &column)) {
            file = NULL;
            line = 0;
        }
        g_dap.step_file = file;
        g_dap.step_line = line;
        g_dap.step_depth = kqvm_dap_depth(g_dap.view_cpu);
        KQVM_DBG_STORE(&g_dap.step_cpu, g_dap.view_cpu);
        g_dap.step_instr = by_instruction;
        KQVM_DBG_STORE(&g_dap.step_signal, 0);
        kqvm_type_id_t signal_type;
        uint32_t signal_rank;
        uint64_t subscriber;
        if (mode == KQVM_DAP_STEP_IN && !by_instruction && g_dap.view_cpu->actor_registry != NULL &&
            kqvm_dap_line_emits(g_dap.view_cpu, file, line, &signal_type, &signal_rank) &&
            kqvm_actor_signal_subscribers(g_dap.view_cpu->actor_registry, g_dap.view_cpu->actor_id, signal_type,
                                         signal_rank, &subscriber, NULL, 1) > 0) {
            /* into the receiver of the signal the line emits; with no subscriber in place, the
             * step goes on to the next line as any step into a line without a call */
            KQVM_DBG_STORE(&g_dap.step_signal, 1);
            g_dap.step_signal_type = signal_type;
            g_dap.step_signal_rank = signal_rank;
        }
        KQVM_DBG_STORE(&g_dap.step_call, 0);
        uint32_t call_at = 0, call_slot = 0;
        const struct kqvm_fn* target = NULL;
        if (mode == KQVM_DAP_STEP_IN && !by_instruction && !KQVM_DBG_LOAD(&g_dap.step_signal) &&
            kqvm_dap_line_calls(g_dap.view_cpu, file, line, &call_at, &call_slot, &target)) {
            /* into the method the line calls on another actor (a call to itself waits in its own
             * mailbox until the running message ends: an ordinary step) */
            KQVM_DBG_STORE(&g_dap.step_call, 1);
            KQVM_DBG_STORE(&g_dap.step_call_actor, 0);
            g_dap.step_call_at = call_at;
            g_dap.step_call_slot = call_slot;
            g_dap.step_call_fn = target;
        }
        KQVM_DBG_STORE(&g_dap.step_reply, 0);
        kqvm_actor_t* handler = g_dap.view_cpu->self_actor;
        if (mode == KQVM_DAP_STEP_OUT && !by_instruction && handler != NULL && kqvm_dap_depth(g_dap.view_cpu) == 1 &&
            handler->msg_expects_reply && handler->msg_correlation_id != 0 &&
            g_dap.view_cpu->current_sender != KQVM_ACTOR_NO_SENDER &&
            g_dap.view_cpu->actor_registry != NULL &&
            kqvm_actor_registry_reply_unclaimed(g_dap.view_cpu->actor_registry, handler->msg_correlation_id)) {
            /* out of a handler whose reply no one waits for (a reply call, its routing made just after
             * the call): the step ends where the sender starts the method receiving it */
            KQVM_DBG_STORE(&g_dap.step_reply, 1);
            g_dap.step_reply_actor = g_dap.view_cpu->current_sender;
            g_dap.step_reply_correlation = handler->msg_correlation_id;
        }
        g_dap.step_skip_first = g_dap.view_cpu != KQVM_DBG_LOAD(&g_dap.stop_cpu);
        KQVM_DBG_STORE(&g_dap.step_mode, mode);
    }
    pal_mutex_unlock(g_dap.mx);
    if (error != NULL) {
        kqvm_dap_respond(req, 0, NULL, error);
        return;
    }
    kqvm_dap_respond(req, 1, NULL, NULL);
    kqvm_dap_resume();
}

void kqvm_dap_on_pause(const kqvm_json_t* req) {
    /* A running program stops at its next instruction, whichever actor runs
     * it; a stopped one already is. */
    pal_mutex_lock(g_dap.mx);
    int declare = 0;
    if (!KQVM_DBG_LOAD(&g_dap.stopped) && g_dap.program_state == 1) {
        KQVM_DBG_STORE(&g_dap.pause_requested, 1);
        /* Nothing may be running at all: every actor waiting for a message
         * and the program in a reply wait or a blocking call. Then nothing
         * reaches the hook, and the stop is declared here: every CPU that
         * wakes up parks. */
        uint64_t deadline = pal_time_monotonic_ns() + 200ull * 1000000ull;
        while (!KQVM_DBG_LOAD(&g_dap.stopped) && KQVM_DBG_LOAD(&g_dap.pause_requested) && pal_time_monotonic_ns() < deadline) {
            pal_cond_timedwait(g_dap.cv, g_dap.mx, deadline);
        }
        if (!KQVM_DBG_LOAD(&g_dap.stopped) && KQVM_DBG_LOAD(&g_dap.pause_requested)) {
            KQVM_DBG_STORE(&g_dap.pause_requested, 0);
            KQVM_DBG_STORE(&g_dap.stopped, 1);
            KQVM_DBG_STORE(&g_dap.stop_cpu, NULL);
            declare = 1;
        }
    }
    pal_mutex_unlock(g_dap.mx);
    kqvm_dap_respond(req, 1, NULL, NULL);
    if (declare) {
        kqvm_json_t* body = kqvm_json_object();
        kqvm_json_set(body, "reason", kqvm_json_string("pause"));
        kqvm_json_set(body, "threadId", kqvm_json_int(1));
        kqvm_dap_event("stopped", body);
    }
}

/* terminateThreads: stops actors for good. Each one's
 * messages fail from then on, so whoever waits on one gets an
 * ActorException; one running a message abandons it at its next
 * instruction. The program itself (thread 1) is not an actor that can be
 * stopped alone: `terminate` ends it. */
void kqvm_dap_on_terminate_threads(const kqvm_json_t* req) {
    kqvm_json_t* ids = kqvm_json_get(kqvm_json_get(req, "arguments"), "threadIds");
    const char* error = NULL;
    int64_t done[64];
    size_t done_len = 0;
    pal_mutex_lock(g_dap.mx);
    kqvm_actor_registry_t* reg = kqvm_dap_registry();
    size_t n = ids != NULL && ids->kind == KQVM_JSON_ARRAY ? ids->count : 0;
    /* All or nothing: every id is checked before any actor is stopped. */
    for (size_t i = 0; i < n && error == NULL; i++) {
        const kqvm_json_t* id = ids->items[i];
        if (id->kind != KQVM_JSON_NUMBER || !id->is_int) error = "A thread id is not a number";
        else if (id->i64 == (int64_t)KQVM_ACTOR_ROOT_ID) error = "The program's own thread cannot be terminated alone: use `terminate`";
        else if (reg == NULL || kqvm_dap_thread_cpu(id->i64) == NULL) error = "Unknown thread";
    }
    for (size_t i = 0; i < n && error == NULL; i++) {
        kqvm_actor_t* a = kqvm_actor_lookup(reg, (uint64_t)ids->items[i]->i64);
        if (a->state == KQVM_ACTOR_STOPPED) continue;
        int r = kqvm_actor_terminate(reg, a);
        if (r == 0) {
            error = "The actor is being restarted";
            continue;
        }
        if (r == 2 && g_dap.terminating_len < sizeof(g_dap.terminating) / sizeof(g_dap.terminating[0])) {
            g_dap.terminating[g_dap.terminating_len++] = &a->cpu;
            KQVM_DBG_STORE(&g_dap.terminate_pending, 1);
        }
        for (size_t k = 0; k < g_dap.started_len; k++) {
            if (g_dap.started[k] == a->id) {
                g_dap.started[k] = g_dap.started[--g_dap.started_len]; /* its `exited` is sent now */
                break;
            }
        }
        if (done_len < 64) done[done_len++] = (int64_t)a->id;
    }
    pal_mutex_unlock(g_dap.mx);
    kqvm_dap_respond(req, error == NULL, NULL, error);
    for (size_t i = 0; i < done_len; i++) {
        kqvm_json_t* body = kqvm_json_object();
        kqvm_json_set(body, "reason", kqvm_json_string("exited"));
        kqvm_json_set(body, "threadId", kqvm_json_int(done[i]));
        kqvm_dap_event("thread", body);
    }
}

/* ---- Stack trace (request thread, while stopped) ---------------------------------- */

const kqvm_function_desc_t* kqvm_dap_function_at(uint32_t offset) {
    if (g_dap.fns != NULL) {
        /* kqvm: the function whose words hold `offset` */
        size_t lo = 0, hi = g_dap.fns_len;
        while (lo < hi) {
            size_t mid = lo + (hi - lo) / 2;
            if (g_dap.fns[mid].start_offset <= offset) lo = mid + 1;
            else hi = mid;
        }
        if (lo == 0 || offset > g_dap.fns[lo - 1].end_offset) return NULL;
        return &g_dap.fns[lo - 1];
    }
    return kqvm_rtti_find_function(g_dap.root_cpu->rtti, offset);
}

/* Source location of `offset`, only when it lies in the same function as
 * the line entry covering it (no line borrowed from a neighbour). */
int kqvm_dap_source_of(uint32_t offset, const char** path, uint32_t* line, uint32_t* column) {
    const kqvm_debug_t* d = g_dap.debug;
    if (d == NULL || d->line_count == 0) {
        return 0;
    }
    /* The entry with the greatest offset at or below `offset`. */
    uint32_t lo = 0, hi = d->line_count;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        if (d->lines[mid].offset <= offset) lo = mid + 1;
        else hi = mid;
    }
    if (lo == 0) {
        return 0;
    }
    const kqvm_debug_line_t* e = &d->lines[lo - 1];
    const kqvm_function_desc_t* fn_pc = kqvm_dap_function_at(offset);
    const kqvm_function_desc_t* fn_entry = kqvm_dap_function_at(e->offset);
    if (fn_entry != NULL && fn_pc != fn_entry) {
        return 0;
    }
    *path = kqvm_dap_file_path(e->file_index);
    *line = e->line;
    *column = e->column;
    return *path != NULL;
}


/* The DEBUG file of the line entry covering `offset`, -1 for none. */
static int kqvm_dap_file_of(uint32_t offset) {
    const kqvm_debug_t* d = g_dap.debug;
    if (d == NULL || d->line_count == 0) {
        return -1;
    }
    uint32_t lo = 0, hi = d->line_count;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        if (d->lines[mid].offset <= offset) lo = mid + 1;
        else hi = mid;
    }
    return lo == 0 ? -1 : (int)d->lines[lo - 1].file_index;
}

/* A DAP `source` for the DEBUG file of the line entry covering `offset`:
 * its path on this machine when found (the package's root, else the
 * program's directory), the recorded one otherwise. */
kqvm_json_t* kqvm_dap_source_json(uint32_t offset, const char* path) {
    int found = 0;
    int file = kqvm_dap_file_of(offset);
    const char* resolved = file >= 0 ? kqvm_dap_resolved_path((uint16_t)file, &found) : path;
    kqvm_json_t* src = kqvm_json_object();
    kqvm_json_set(src, "name", kqvm_json_string(kqvm_dap_basename(path)));
    kqvm_json_set(src, "path", kqvm_json_string(found ? resolved : path));
    return src;
}

/* kqvm: a function has no prologue -- its declaration's line entry and its first statement's share
 * its first word, and the lookup gives the statement's. A stop there on a breakpoint set on the
 * declaration's line shows that line (the line, else 0). */
static int kqvm_dap_declaration_line(uint32_t offset, uint32_t* column) {
    const kqvm_function_desc_t* fn = kqvm_dap_function_at(offset);
    const kqvm_debug_t* d = g_dap.debug;
    if (g_dap.fns == NULL || g_dap.hit_line <= 0 || fn == NULL || fn->start_offset != offset || d == NULL) {
        return 0;
    }
    for (uint32_t i = 0; i < d->line_count && d->lines[i].offset <= offset; i++) {
        if (d->lines[i].offset == offset && (int)d->lines[i].line == g_dap.hit_line) {
            *column = d->lines[i].column;
            return g_dap.hit_line;
        }
    }
    return 0;
}

static kqvm_json_t* kqvm_dap_frame(int64_t id, uint32_t offset) {
    kqvm_json_t* f = kqvm_json_object();
    kqvm_json_set(f, "id", kqvm_json_int(id)); /* actor * 1000 + index */
    const kqvm_function_desc_t* fn = kqvm_dap_function_at(offset);
    char name[256];
    const char* raw = fn != NULL ? kqvm_rtti_string(g_dap.root_cpu->rtti, fn->name_idx) : NULL;
    if (raw != NULL) {
        kqvm_rtti_demangle_name(raw, name, sizeof(name));
    } else {
        snprintf(name, sizeof(name), "<unknown@0x%08X>", offset);
    }
    kqvm_json_set(f, "name", kqvm_json_string(name));
    kqvm_json_set(f, "pc", kqvm_json_int(offset));
    char ip[24];
    snprintf(ip, sizeof(ip), "0x%08X", offset);
    kqvm_json_set(f, "instructionPointerReference", kqvm_json_string(ip));
    const char* path;
    uint32_t line, column;
    if (kqvm_dap_source_of(offset, &path, &line, &column)) {
        int declared = id % 1000 == 0 ? kqvm_dap_declaration_line(offset, &column) : 0;
        if (declared > 0) line = (uint32_t)declared;
        kqvm_json_set(f, "line", kqvm_json_int(line));
        kqvm_json_set(f, "column", kqvm_json_int(column));
        kqvm_json_set(f, "source", kqvm_dap_source_json(offset, path));
    } else {
        kqvm_json_set(f, "line", kqvm_json_int(0));
        kqvm_json_set(f, "column", kqvm_json_int(0));
    }
    return f;
}


void kqvm_dap_on_stack_trace(const kqvm_json_t* req) {
    int64_t tid = kqvm_json_get_int(kqvm_json_get(req, "arguments"), "threadId", 1);
    kqvm_json_t* frames = kqvm_json_array();
    pal_mutex_lock(g_dap.mx);
    if (KQVM_DBG_LOAD(&g_dap.stopped)) {
        int64_t base = (tid - 1) * 1000;
        if (kqvm_dap_view_thread(tid)) {
            kqvm_dap_frame_t walk[50];
            int n = kqvm_dap_walk(walk, 50);
            for (int i = 0; i < n; i++) {
                kqvm_json_push(frames, kqvm_dap_frame(base + i, walk[i].offset));
            }
        } else if (tid > 1 && g_dap.view_cpu != NULL) {
            /* Between two messages: no frame of its own, a
             * placeholder frame. */
            kqvm_json_t* f = kqvm_json_object();
            kqvm_json_set(f, "id", kqvm_json_int(base));
            kqvm_json_set(f, "name", kqvm_json_string("Actor.receive() [Waiting for message]"));
            kqvm_json_set(f, "pc", kqvm_json_int(0));
            kqvm_json_set(f, "line", kqvm_json_int(0));
            kqvm_json_set(f, "column", kqvm_json_int(0));
            kqvm_json_push(frames, f);
        }
    }
    pal_mutex_unlock(g_dap.mx);
    if (KQVM_DBG_LOAD(&g_dap.stopped) && g_dap.view_native) {
        kqvm_json_free(frames);
        kqvm_dap_respond(req, 0, NULL, KQVM_DAP_RUNS_NATIVE);
        return;
    }
    kqvm_json_t* body = kqvm_json_object();
    int64_t total = (int64_t)frames->count;
    kqvm_json_set(body, "stackFrames", frames);
    kqvm_json_set(body, "totalFrames", kqvm_json_int(total));
    kqvm_dap_respond(req, 1, body, NULL);
}

#endif /* KQVM_ENABLE_DEBUG */
