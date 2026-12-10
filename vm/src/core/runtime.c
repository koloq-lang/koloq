/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
#include "kqvm/determinism.h"
#include "kqvm/cpu.h"
#include "kqvm/profile.h"

#include <math.h>
#include <stdarg.h>
#include <stdint.h> /* INT64_MIN, for kqvm_int_binop's own DIV/MOD guard */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "kqvm/actor.h"
#include "kqvm/compact.h"
#include "kqvm/debug.h"
#include "kqvm/dynlib.h"
#include "kqvm/native.h"
#include "kqvm/actor_glue.h"

/* The frame-register VM's actor glue, installed by src/core/actor_glue.c on its
 * first spawn (actor_glue.h). */
kqvm_vm_actor_hooks_t kqvm_actor_vm_hooks = { NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL };
#include "kqvm/opcode.h"
#include "kqvm/pal.h"
#include "runtime_internal.h"

/* Helpers the runtime defines below and uses before. */
static int kqvm_compare_string_bytes(kqvm_cpu_t* cpu, kqvm_val_t a, kqvm_val_t b);


/* `==`/`!=`/`<`/... on two STRING (or STR_VALUE) operands compare the
 * strings' TEXT, not their addresses -- every comparison opcode
 * dereferences a string operand,
 * so two distinct heap strings with the same bytes
 * are equal. This matters because the compiler only emits STR_CMP when
 * comparing against a NAMED string; `s != "x-{i}"` (an inline
 * interpolated/concatenated temporary) is emitted as a plain
 * NE_REG_REG on two STRING-tagged registers: comparing the two heap
 * addresses there would make `!=` ALWAYS true, and so for every
 * `==`/`!=` against a runtime-built string. A STRING
 * against a non-string is "incompatible types":
 * never equal. Ordering compares bytes with a length tiebreak, which
 * on valid UTF-8 is exactly code-point order.
 * Both helpers take `cpu` only for cpu->mem (kqvm_string_bytes).
 */
static inline int kqvm_val_is_string(kqvm_val_t v) {
    return v.tag == KQVM_TYPE_STRING || v.tag == KQVM_TYPE_STR_VALUE;
}

/* -DKQVM_FIELD_CACHE_STATS=1: counts the field-type inline cache's hits,
 * misses and first fills and prints them at exit. Off by default and
 * compiled to nothing.
 *
 * It exists because the cache's FIRST version was measured as "neutral,
 * revert it" twice, on three different benchmarks, and written up as a
 * negative result -- when in fact it had never worked at all. The fetch
 * returned the operand BY VALUE, so every cache write went into a stack
 * temporary. These counters say so in one line: 38 M lookups, 0 hits,
 * 38 M first fills. After the fix: 38 M lookups, 99.8 % hits. Anyone
 * tempted to delete this cache should run them before believing a timing.
 */
#ifdef KQVM_FIELD_CACHE_STATS
#include <stdio.h>
#include <stdlib.h>

unsigned long long kqvm_fc_hit = 0, kqvm_fc_miss = 0, kqvm_fc_empty = 0;
void kqvm_fc_report(void) {
    unsigned long long tot = kqvm_fc_hit + kqvm_fc_miss + kqvm_fc_empty;
    if (tot == 0) return;
    fprintf(stderr, "[fieldcache] lookups=%llu hit=%llu (%.1f%%) miss=%llu (%.1f%%) first-fill=%llu\n",
            tot, kqvm_fc_hit, 100.0 * (double)kqvm_fc_hit / (double)tot,
            kqvm_fc_miss, 100.0 * (double)kqvm_fc_miss / (double)tot, kqvm_fc_empty);
}
#endif

void kqvm_cpu_init(kqvm_cpu_t* cpu, kqvm_mem_t* mem, const kqvm_rtti_table_t* rtti) {
    memset(cpu, 0, sizeof(*cpu));
    for (int i = 0; i < KQVM_REG_COUNT; i++) {
        cpu->r[i] = kqvm_val_none();
    }
    cpu->r[KQVM_REG_SP] = kqvm_val_address(KQVM_TYPE_ADDRESS, (uint64_t)mem->stack_top);
    cpu->r[KQVM_REG_FP] = kqvm_val_address(KQVM_TYPE_ADDRESS, (uint64_t)mem->stack_top);
    cpu->mem = mem;
    cpu->rtti = rtti;
    cpu->status = KQVM_STATUS_RUNNING;
    cpu->actor_id = KQVM_CPU_ROOT_ID; /* kqvm_actor_spawn overwrites this for a spawned actor's own CPU */
    cpu->current_sender = KQVM_CPU_NO_SENDER;
    cpu->lent_count = 0;   /* no loan before its first wait */
}


void kqvm_cpu_request_yield(kqvm_cpu_t* cpu) {
    cpu->has_pending_yield = 1;
}

/* Background-thread job for kqvm_cpu_blocking_start's own worker-
 * dispatched-actor path -- see cpu.h's own doc comment on this whole
 * mechanism for the full design. Heap-allocated by kqvm_cpu_blocking_start,
 * freed here once `work` (and the resolve/fail_reply it feeds) finish --
 * nothing else ever touches a job after it's handed to
 * pal_thread_create_detached.
 */
typedef struct {
    kqvm_actor_registry_t* reg;
    uint64_t correlation_id;
    kqvm_blocking_work_fn work;
    void* ctx;
    kqvm_cpu_t* cpu;
} kqvm_blocking_job_t;

static void kqvm_blocking_job_run(void* raw) {
    kqvm_blocking_job_t* job = (kqvm_blocking_job_t*)raw;
    int det = kqvm_det_on(); /* the job ends what kqvm_det_external_begin began */
    int faulted = 0;
    /* errno and GetLastError belong to this thread: what `work`'s system call left is read
     * here and travels with the value to the waiting CPU (os_error), which `work` must not
     * write -- a stopped actor's CPU runs on without waiting for it. */
    pal_os_error_clear();
    kqvm_val_t value = job->work(job->cpu, job->ctx, &faulted);
    pal_os_error_t cause = pal_os_error_take();
    if (faulted) {
        kqvm_actor_registry_fail_reply(job->reg, job->correlation_id);
    } else {
        kqvm_actor_registry_resolve_native_reply(job->reg, job->correlation_id, value, cause.kind, cause.code);
    }
    pal_free(job);
    if (det) {
        kqvm_det_external_end();
    }
}

/* A blocking call of root (or of an actor inside a nested call) under the deterministic mode: on a
 * thread of its own, while this thread runs the program until it ends (kqvm_det_wait), as a worker
 * would run the other actors. */
typedef struct {
    kqvm_actor_registry_t* reg;
    kqvm_blocking_work_fn work;
    void* ctx;
    kqvm_cpu_t* cpu;
    int done;                 /* under reg->mutex */
    int faulted;
    kqvm_val_t value;
    pal_os_error_t cause;
} kqvm_det_blocking_job_t;

static void kqvm_det_blocking_job_run(void* raw) {
    kqvm_det_blocking_job_t* job = (kqvm_det_blocking_job_t*)raw;
    int faulted = 0;
    pal_os_error_clear();
    kqvm_val_t value = job->work(job->cpu, job->ctx, &faulted);
    pal_os_error_t cause = pal_os_error_take();
    kqvm_actor_registry_t* reg = job->reg;
    pal_mutex_lock(reg->mutex);
    job->value = value;
    job->faulted = faulted;
    job->cause = cause;
    job->done = 1;            /* the waiter frees the job from here: not touched again */
    pal_cond_broadcast(reg->reply_cond);
    pal_mutex_unlock(reg->mutex);
    /* the waiter ends the outside wait once it has seen `done`: ended here, a step between its
     * reading `done` and this would find nothing to wait for, and stop the run */
}

static int kqvm_cpu_blocking_run_det(kqvm_cpu_t* cpu, int has_reply, size_t reply_delta, kqvm_blocking_work_fn work,
                                    void* ctx) {
    kqvm_actor_registry_t* reg = cpu->actor_registry;
    kqvm_det_blocking_job_t* job = (kqvm_det_blocking_job_t*)pal_alloc(sizeof(kqvm_det_blocking_job_t));
    if (job == NULL) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    memset(job, 0, sizeof *job);
    job->reg = reg;
    job->work = work;
    job->ctx = ctx;
    job->cpu = cpu;
    kqvm_det_external_begin();
    if (!pal_thread_create_detached(kqvm_det_blocking_job_run, job)) {
        kqvm_det_external_end();
        pal_free(job);
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    for (;;) {
        pal_mutex_lock(reg->mutex);
        int done = job->done;
        pal_mutex_unlock(reg->mutex);
        if (done) {
            break;
        }
        kqvm_det_wait(reg, 0);
    }
    kqvm_det_external_end();
    kqvm_val_t value = job->value;
    int faulted = job->faulted;
    cpu->os_error_kind = job->cause.kind;
    cpu->os_error_code = job->cause.code;
    pal_free(job);
    if (faulted) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    if (has_reply) {
        kqvm_native_write_stack(cpu, reply_delta, value);
    }
    return 1;
}

/* Sentinel `await_reply_delta` value meaning "this blocking call had no
 * reply" (a void-returning native like `sys_sleep`) -- `await_reply_delta`
 * is otherwise always a real, small stack offset, so this reuses the
 * field rather than adding a dedicated flag to kqvm_actor_t.
 */
#define KQVM_BLOCKING_NO_REPLY ((size_t)-1)


int kqvm_cpu_blocking_resume(kqvm_cpu_t* cpu, uint32_t native_id) {
    kqvm_actor_t* self = cpu->self_actor;
    if (self == NULL || !self->await_active || self->await_native_id != native_id) {
        return 0;
    }
    self->await_active = 0;
    self->blocking_correlation_id = 0;
    if (self->await_reply_delta != KQVM_BLOCKING_NO_REPLY) {
        kqvm_native_write_stack(cpu, self->await_reply_delta, cpu->pending_wait_native_value);
    }
    return 1;
}

int kqvm_cpu_blocking_start(kqvm_cpu_t* cpu, uint32_t native_id, int has_reply, size_t reply_delta,
                            kqvm_blocking_work_fn work, void* ctx) {
    /* No concurrent scheduler, or this is root's own CPU: nothing else
     * is multiplexed onto this OS thread (kqvm_actor_wait_for_correlation's
     * own first two branches, above, rely on exactly the same reasoning
     * for ACTOR_CALL_WAIT/FUTURE_WAIT) -- a plain synchronous call is
     * exactly as safe as the flat blocking call this replaces, no
     * background thread or yield machinery needed at all -- except under
     * the deterministic mode, where this thread runs every actor: the call
     * goes to a thread of its own, as an actor's (kqvm_cpu_blocking_run_det).
     */
    if (kqvm_det_on() && cpu->actor_registry != NULL && kqvm_cpu_waits_in_place(cpu)) {
        return kqvm_cpu_blocking_run_det(cpu, has_reply, reply_delta, work, ctx);
    }
    if (kqvm_cpu_waits_in_place(cpu) || cpu->actor_registry == NULL ||
        !kqvm_actor_registry_has_concurrent_scheduler(cpu->actor_registry)) {
        int faulted = 0;
        pal_os_error_clear();
        KQVM_DEBUG_WAIT_HOOK(cpu, 1);   /* the blocking work runs on this thread: its position holds */
        kqvm_val_t value = work(cpu, ctx, &faulted);
        KQVM_DEBUG_WAIT_HOOK(cpu, 0);
        pal_os_error_t cause = pal_os_error_take();
        cpu->os_error_kind = cause.kind;
        cpu->os_error_code = cause.code;
        if (faulted) {
            cpu->fault_opcode = KQVM_OP_CALLN;
            cpu->status = KQVM_STATUS_FAULTED;
            return 0;
        }
        if (has_reply) {
            kqvm_native_write_stack(cpu, reply_delta, value);
        }
        return 1;
    }

    kqvm_actor_t* self = cpu->self_actor;
    uint64_t corr = kqvm_actor_registry_new_correlation_id(cpu->actor_registry);
    if (corr == 0) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }

    kqvm_blocking_job_t* job = (kqvm_blocking_job_t*)pal_alloc(sizeof(kqvm_blocking_job_t));
    if (job == NULL) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    job->reg = cpu->actor_registry;
    job->correlation_id = corr;
    job->work = work;
    job->ctx = ctx;
    job->cpu = cpu;

    /* Set BEFORE spawning the thread -- once spawned, `work` could run
     * and resolve almost immediately, on some OTHER thread, and the
     * register_native_waiter call below needs `await_active`/
     * `await_native_id` already correct for the (rare, fast-`work`)
     * case where it comes back already-resolved and this function
     * consumes it synchronously instead of yielding.
     */
    self->await_active = 1;
    self->await_native_id = native_id;
    self->await_reply_delta = has_reply ? reply_delta : KQVM_BLOCKING_NO_REPLY;
    self->blocking_correlation_id = corr;

    if (kqvm_det_on()) {
        kqvm_det_external_begin();
    }
    if (!pal_thread_create_detached(kqvm_blocking_job_run, job)) {
        if (kqvm_det_on()) {
            kqvm_det_external_end();
        }
        self->await_active = 0;
        pal_free(job);
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }

    kqvm_val_t value;
    int faulted;
    if (kqvm_actor_registry_register_native_waiter(cpu->actor_registry, corr, self, &value, &faulted)) {
        /* Already resolved by the time this registered -- `work` raced
         * ahead of us on its own thread (e.g. sleep(0)). Consume right
         * here, no yield.
         */
        self->await_active = 0;
        if (faulted) {
            cpu->fault_opcode = KQVM_OP_CALLN;
            cpu->status = KQVM_STATUS_FAULTED;
            return 0;
        }
        if (has_reply) {
            kqvm_native_write_stack(cpu, reply_delta, value);
        }
        return 1;
    }
    kqvm_cpu_request_yield(cpu);
    return 1;
}

int kqvm_cpu_sleep_virtual(kqvm_cpu_t* cpu, uint32_t native_id, int64_t ns) {
    if (ns <= 0) {
        return 1;
    }
    kqvm_actor_registry_t* reg = cpu->actor_registry;
    uint64_t deadline = kqvm_clock_monotonic_ns() + (uint64_t)ns;
    if (reg == NULL) {
        kqvm_det_clock_advance_to(deadline);
        return 1;
    }
    if (kqvm_cpu_waits_in_place(cpu) || reg->timers == NULL) {
        KQVM_DEBUG_WAIT_HOOK(cpu, 1);
        while (kqvm_clock_monotonic_ns() < deadline) {
            kqvm_det_wait(reg, deadline);
        }
        KQVM_DEBUG_WAIT_HOOK(cpu, 0);
        return 1;
    }
    kqvm_actor_t* self = cpu->self_actor;
    uint64_t corr = kqvm_actor_registry_new_correlation_id(reg);
    if (corr == 0) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    self->await_active = 1;
    self->await_native_id = native_id;
    self->await_reply_delta = KQVM_BLOCKING_NO_REPLY;
    self->blocking_correlation_id = corr;
    if (!kqvm_timer_manager_arm_native_done(reg->timers, corr, deadline)) {
        self->await_active = 0;
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    kqvm_val_t value;
    int faulted;
    if (kqvm_actor_registry_register_native_waiter(reg, corr, self, &value, &faulted)) {
        self->await_active = 0; /* due already: nothing to wait for */
        return 1;
    }
    kqvm_cpu_request_yield(cpu);
    return 1;
}

static size_t kqvm_cpu_heap_alloc_collecting(kqvm_cpu_t* cpu, uint32_t type_id, size_t payload_size);

size_t kqvm_cpu_heap_alloc(kqvm_cpu_t* cpu, uint32_t type_id, size_t payload_size) {
    KQVM_PROFILE_ALLOC(cpu, payload_size);
    size_t addr = kqvm_cpu_heap_alloc_collecting(cpu, type_id, payload_size);
    KQVM_PROFILE_ALLOCATED(cpu, addr);
#ifdef KQVM_GC_COMPACT_STRESS
    if (addr != 0 && ++cpu->compact_stress_count >= KQVM_GC_COMPACT_STRESS) {
        cpu->compact_stress_count = 0;
        cpu->compact_stress_due = 1;
    }
#endif
    return addr;
}

static size_t kqvm_cpu_heap_alloc_collecting(kqvm_cpu_t* cpu, uint32_t type_id, size_t payload_size) {
    kqvm_gc_t* gc = &cpu->mem->gc;
    if (cpu->gc_suspended) {
        /* A deep copy is filling this heap with objects no root holds yet
         * (cpu.h): collecting now would free them under it. */
        size_t raw = kqvm_heap_alloc(cpu->mem, type_id, payload_size);
        if (raw == 0) {
            cpu->suspended_alloc_failed = 1;
        }
        return raw;
    }
    if (gc->auto_enabled && gc->allocation_since_gc >= gc->young_gc_threshold) {
        kqvm_gc_collect_young(cpu);
    }

    size_t addr = kqvm_heap_alloc(cpu->mem, type_id, payload_size);
    if (addr != 0) {
        return addr;
    }

    kqvm_gc_collect_young(cpu);
    addr = kqvm_heap_alloc(cpu->mem, type_id, payload_size);
    if (addr != 0) {
        return addr;
    }

    kqvm_gc_collect_all(cpu);
    addr = kqvm_heap_alloc(cpu->mem, type_id, payload_size);
    if (addr == 0 && cpu->alloc_may_compact && kqvm_gc_compact(cpu, NULL, NULL)) {
        /* The last tier, compaction: enough free bytes may exist in
         * pieces too small for this request. Only where the caller is
         * audited as a safepoint (cpu.h, alloc_may_compact). */
        addr = kqvm_heap_alloc(cpu->mem, type_id, payload_size);
    }
    if (addr == 0) {
        /* Genuinely out of memory: a young collection and a full one have
         * both run and still nothing fits. Every caller degrades to a null
         * result from here (never a write at `buf + 0`, the DATA/POOL
         * section -- see kqvm_array_grow's comment), so the instruction in
         * flight finishes harmlessly; what must NOT happen is the program
         * carrying on: a null result taken for an empty one lets a tool
         * exit 0 with truncated output (`kqdis` disassembling itself on a
         * small heap wrote a file missing most of its content). So the
         * exhaustion is signalled, and the program stops on it (a pure
         * native is retried first). */
        kqvm_cpu_signal_heap_exhausted(cpu);
    }
    return addr;
}

void kqvm_cpu_signal_heap_exhausted(kqvm_cpu_t* cpu) {
    cpu->heap_exhausted = 1;
    cpu->has_pending_yield = 1; /* arms the test already at the head of the dispatch loop */
    cpu->fault_opcode = 0;
}

/* Throws the standard exception `mangled_name` with a printf-formatted
 * `message`. Returns
 * as kqvm_cpu_throw_exception_with_message does. Only ever on an error path:
 * the formatting costs nothing to the instruction that does not throw. */
int kqvm_throw_msg(kqvm_cpu_t* cpu, uint8_t opcode, const char* mangled_name, const char* fmt, ...) {
    char small[256];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(small, sizeof(small), fmt, ap);
    va_end(ap);
    if (n < 0) {
        return kqvm_cpu_throw_standard_exception_by_name(cpu, opcode, mangled_name);
    }
    if ((size_t)n < sizeof(small)) {
        return kqvm_cpu_throw_exception_with_message(cpu, opcode, mangled_name, small, (size_t)n);
    }
    char* big = (char*)pal_alloc((size_t)n + 1);
    if (big == NULL) {
        return kqvm_cpu_throw_exception_with_message(cpu, opcode, mangled_name, small, sizeof(small) - 1);
    }
    va_start(ap, fmt);
    vsnprintf(big, (size_t)n + 1, fmt, ap);
    va_end(ap);
    int caught = kqvm_cpu_throw_exception_with_message(cpu, opcode, mangled_name, big, (size_t)n);
    pal_free(big);
    return caught;
}

/* Raise koloq_null_pointer_exception: 1 when it was thrown (a handler takes
 * over at the next dispatch), 0 when it could not be (the CPU has stopped). */
int kqvm_throw_null(kqvm_cpu_t* cpu, uint8_t opcode) {
    return kqvm_throw_msg(cpu, opcode, "koloq_null_pointer_exception", "null reference");
}

/* Resolves a MEM operand's READ type: explicit override, else a global
 * (absolute-address operand, looked up by its already-resolved runtime
 * address) or a named local/parameter (FP-relative displacement, looked
 * up via the containing function's RTTI locals table) -- the two "no
 * override" cases every real read compiles to. Returns 0 (fault) if
 * neither resolves. Shared by MOV_REG_MEM/INC_MEM/DEC_MEM: any opcode
 * that needs to know what's already AT a MEM operand, not just write to
 * it blind (a write uses its own source's type, no RTTI needed at all).
 */
/* ---- Address-based value-type resolution (heap + stack) -----------------
 * Used only as a last resort, when a MEM operand has no override, isn't
 * an absolute global address, and isn't a direct FP-relative local --
 * i.e. a raw pointer dereference through a plain `address`-typed
 * register with NO static type information attached to the operand at
 * all. Found via a real kqc-compiled program: a compiler-synthesized
 * generic helper, `__koloq_array_append(a: address, v: address)`,
 * dereferences its `v` parameter this way (`mov R2, [R1]` where R1 was
 * itself loaded from a plain `address`-typed parameter) to read whatever
 * value is being appended, regardless of its type. The address is
 * resolved in order: try the heap first, then a cross-frame
 * stack-variable lookup -- NOT the DATA/BSS-composite-base or
 * class-field-access cases, which need struct/class RTTI this lookup
 * doesn't use (a value living there instead just fails to resolve).
 */

/* ---- `.kqd` code and data (doc/format/kqd.md) -----------------------------
 * The three places where a program is not alone: a code address is a
 * main-TEXT offset, the function a pc is in is described by the program's
 * RTTI, a global lives in the program's globals table -- or the same in a
 * loaded library. The fast path -- no library
 * loaded, or a pc inside the main stream -- is one or two comparisons. */

/* Decodes a value at `addr` for a register: a scalar or a
 * reference decodes normally (an enum, a typedef and a STR_VALUE block as
 * below). A value composite (STRUCT/TUPLE/VARIANT) is NOT a register value:
 * kqvm_val_decode_register refuses it, and the instruction faults -- the
 * compiler never loads one into a register (it copies, pushes or compares it
 * from its address), and this VM has no heap "box" to carry one.
 */
kqvm_val_t kqvm_val_decode_scalar_aware(kqvm_cpu_t* cpu, kqvm_type_id_t type_id, uint64_t addr) {
    /* A STR_VALUE is the variable-length heap BLOCK, never a register
     * tag (types.h says so on the enum itself). It reaches here whenever
     * a bare `[Rn]` dereferences a register that holds a string: the
     * address resolves through the block's own header, which records
     * STR_VALUE, and kqvm_val_decode has no case for it -- its generic
     * "8-byte reference" default would hand back the first eight bytes
     * of the block, i.e. the 4-byte length prefix plus the first four
     * bytes of text, as if they were a value. Silently, with no fault:
     * `io.println("{i:d}")` would print one control character instead
     * of `255`, because the format native's own result is read back
     * exactly this way.
     *
     * What the dereference must yield is the string's TEXT. A
     * register is a tag plus eight bytes and cannot hold the text
     * inline, so the result takes the representation this VM uses
     * everywhere else for a string: tag STRING plus the block's
     * address, never a STR_VALUE register. Every consumer that reads
     * text from a register (STR_CAT, STR_LEN, io_println, ...) goes
     * through kqvm_string_bytes on a STRING, so the observable result
     * is the string's own text -- which is what a program sees, not
     * the tag. The block itself is not copied: the register points at
     * the same block the dereferenced address named.
     */
    if (type_id == KQVM_TYPE_STR_VALUE) {
        return kqvm_val_address(KQVM_TYPE_STRING, addr);
    }
    /* An ENUM's own runtime storage is a plain 4-byte int32 (see
     * kqvm_rtti_set_enum's doc comment) -- but kqvm_val_decode/
     * kqvm_primitive_size have no RTTI access and so fall back to their
     * generic "any user type id is an 8-byte reference" default for it,
     * which would over-read 4 bytes past the actual slot. Retag the
     * DECODE itself to INT32 here (the one place that DOES have RTTI in
     * scope): the resulting register carries tag=INT32 from this point
     * on, so CAST/arithmetic/PUSH downstream need no enum-awareness of
     * their own -- they just see an ordinary int32.
     */
    kqvm_type_id_t decode_type =
        (type_id >= KQVM_USER_TYPE_ID_START && kqvm_rtti_is_enum(cpu->rtti, type_id)) ? KQVM_TYPE_INT32 : type_id;
    /* The same for a typedef to a primitive (`typedef Id int32`): the
     * register gets the primitive's own tag. */
    if (decode_type >= KQVM_USER_TYPE_ID_START) {
        kqvm_type_id_t target = kqvm_rtti_true_type_id(cpu->rtti, decode_type);
        if (target < KQVM_USER_TYPE_ID_START) {
            decode_type = target;
        }
    }
    kqvm_mem_global_lock(cpu->mem, addr);
    kqvm_val_t v = kqvm_val_decode(decode_type, kqvm_mem_ptr(cpu->mem, addr));
    kqvm_mem_global_unlock(cpu->mem, addr);
    return v;
}

/* ---- The tagged operand stack (PUSH/POP/RESV/DROP) and value composites --
 *
 * `kqvm_primitive_slot_size` (value.c) has no RTTI access, so it defaults
 * ANY user type id -- including STRUCT/TUPLE/VARIANT -- to a flat 8-byte
 * slot, the same "reference" width a CLASS/ACTOR/ARRAY/FUTURE genuinely
 * needs. That default is WRONG for a value composite specifically: the
 * compiler's own stack-frame offset arithmetic boxes ONLY a class to 8
 * bytes; every other kind, including STRUCT/TUPLE/VARIANT, occupies its
 * own TRUE size INLINE -- a value composite on the OPERAND STACK is NOT boxed at
 * all -- it's the raw bytes, at their own real width. With the 8-byte
 * default, a multi-field struct passed directly as a function argument
 * (`serialize<struct Simple>(simple)`) puts a RESV'd reply slot's address
 * 4 bytes away from where its tag bytes actually live.
 *
 * A REGISTER never holds a value composite: it holds its
 * ADDRESS (`pointer<T>`, an `address`, a slot's), and a read or a pop that
 * would put one in a register faults (kqvm_val_decode_register,
 * kqvm_cpu_stack_pop_register). A composite reaches the stack from memory
 * (`push (T)[R]`, PUSH_MEM, RESV_IMM at its width) and leaves it into
 * memory (`pop [x]`, `pop (T)[R]`) or by DROP at its width. The helpers
 * below keep accepting a composite-tagged REGISTER on PUSH_REG (an
 * immediate reference, hand-written KQA) and pop one for a native-internal
 * nested call (reflect.invoke), the only places left that see one.
 */

/* `push (T)[m]` / `pop (T)[m]` of a by-value composite: the case's
 * bytes go to a slot of the composite's real width and back, never through a
 * register -- the memory forms the compiler moves composites by.
 * The slot is the one kqvm_cpu_stack_push_composite_aware writes. */

size_t kqvm_cpu_stack_push_composite_aware(kqvm_cpu_t* cpu, size_t sp, kqvm_val_t v) {
    if (v.tag < KQVM_USER_TYPE_ID_START || !kqvm_rtti_is_value_composite(cpu->rtti, v.tag)) {
        return kqvm_stack_push(cpu->mem, sp, v);
    }
    size_t width = (size_t)kqvm_rtti_type_size(cpu->rtti, v.tag);
    size_t slot_size = KQVM_SLOT_SIZE(width);
    size_t new_sp = sp - slot_size;
    memset(cpu->mem->buf + new_sp, 0, slot_size);
    kqvm_slot_put_tag(cpu->mem->buf + new_sp, v.tag);
    if (width > 0) {
        kqvm_mem_global_lock(cpu->mem, v.as.u64);
        memcpy(cpu->mem->buf + new_sp + KQVM_SLOT_TAG_BYTES, kqvm_mem_ptr(cpu->mem, v.as.u64), width);
        kqvm_mem_global_unlock(cpu->mem, v.as.u64);
    }
    return new_sp;
}

/* Reserves a slot for a not-yet-written reply of declared type
 * `reserved_type` (RESV_IMM's own job), correctly sized inline for a
 * value composite instead of kqvm_stack_push's own 8-byte default.
 */
size_t kqvm_cpu_stack_reserve_composite_aware(kqvm_cpu_t* cpu, size_t sp, kqvm_type_id_t reserved_type) {
    if (reserved_type < KQVM_USER_TYPE_ID_START || !kqvm_rtti_is_value_composite(cpu->rtti, reserved_type)) {
        kqvm_val_t slot = kqvm_val_none();
        slot.tag = reserved_type;
        return kqvm_stack_push(cpu->mem, sp, slot);
    }
    size_t width = (size_t)kqvm_rtti_type_size(cpu->rtti, reserved_type);
    size_t slot_size = KQVM_SLOT_SIZE(width);
    size_t new_sp = sp - slot_size;
    memset(cpu->mem->buf + new_sp, 0, slot_size);
    kqvm_slot_put_tag(cpu->mem->buf + new_sp, reserved_type);
    return new_sp;
}

/* Pops the top of the operand stack at its own TRUE size (RTTI), rather
 * than kqvm_stack_pop's RTTI-free 8-byte default, which would advance `*sp`
 * by the wrong amount for a value composite. A composite slot is copied to
 * the heap -- only for a native-internal caller (the nested call's return,
 * kqvm_cpu_call_nested); a register refuses one (kqvm_cpu_stack_pop_register).
 */

/* An actor that reads a global holding an object of the ROOT's heap (a
 * string built at run time, an array, a map) gets a deep copy of it in its
 * own heap. The global holds an offset into the root's heap, and every heap
 * starts at the same heap_base (vm/dev 2.6): read in the actor's own heap,
 * that offset would name whatever the actor had allocated there -- a string's
 * `len()` would read a wrong length, and an array would fault.
 * The language lets an actor read a `val` of plain data (guide 39.7) and the
 * value is immutable, so a copy is what it reads.
 *
 * The slot is read again and copied under the globals lock: the root compacts
 * its heap (moving the object and rewriting the slot) only under the same
 * lock (kqvm_gc_compact). It does not move objects otherwise, and an object
 * a global holds stays live. A pool string or another global (an offset
 * below heap_base) is shared already and stays as it is. Every read copies:
 * no cache, a `var` read the same way sees the value of the moment.
 *
 * 1 when `*v` is ready, 0 when the actor's heap ran out mid-copy: `*v` is
 * untouched and the caller retries the instruction after a compaction, as
 * OBJ_CLONE does. */
int kqvm_actor_import_global(kqvm_cpu_t* cpu, size_t addr, kqvm_type_id_t read_type, kqvm_val_t* v) {
    const kqvm_globals_t* g = cpu->mem->globals;
    if (g == NULL || g->root_cpu == NULL || g->root_cpu == cpu || addr >= g->total_size) {
        return 1;
    }
    if (read_type != KQVM_TYPE_STRING &&
        (read_type < KQVM_USER_TYPE_ID_START || !kqvm_rtti_is_reference_field(cpu->rtti, read_type))) {
        return 1;
    }
    kqvm_mem_global_lock(cpu->mem, addr);
    uint64_t ref;
    memcpy(&ref, kqvm_mem_ptr(cpu->mem, addr), sizeof(ref));
    if (ref < (uint64_t)g->total_size) {
        kqvm_mem_global_unlock(cpu->mem, addr);
        return 1; /* null, the pool, or another global: the same in every actor */
    }
    kqvm_val_t src = *v;
    src.as.u64 = ref;
    cpu->gc_suspended++;
    cpu->suspended_alloc_failed = 0;
    int failed = 0;
    kqvm_val_t copy = kqvm_deep_copy_value_ex(g->root_cpu, cpu, src, &failed);
    cpu->gc_suspended--;
    kqvm_mem_global_unlock(cpu->mem, addr);
    if (failed) {
        kqvm_cpu_signal_heap_exhausted(cpu);
        return 0;
    }
    *v = copy;
    return 1;
}


static int kqvm_compare_string_bytes(kqvm_cpu_t* cpu, kqvm_val_t a, kqvm_val_t b) {
    uint32_t la, lb;
    const uint8_t* ba = kqvm_string_bytes(cpu->mem, a.as.u64, &la);
    const uint8_t* bb = kqvm_string_bytes(cpu->mem, b.as.u64, &lb);
    uint32_t n = (la < lb) ? la : lb;
    int c = (n > 0) ? memcmp(ba, bb, n) : 0;
    if (c != 0) {
        return c;
    }
    return (la < lb) ? -1 : (la > lb) ? 1 : 0;
}

/* Structural equality for two arrays, element by element.
 *
 * The language guide (section 9.6) defines `==`/`!=` on arrays as STRUCTURAL,
 * compared element by element -- strings by content, nested
 * arrays recursively, everything else by its inline bytes. Comparing the two
 * addresses instead makes `a == b` false for every pair of distinct arrays,
 * however identical (vmlang/150_array_structural_equality), while `a == a`
 * still answers true, which is what made it look like a working comparison.
 *
 * `depth` bounds a pathological nesting rather than trusting the RTTI.
 */



/* Two values of the scalar type `t`, `size` bytes at `pa` and `pb`: a float by
 * its value, with which a NaN equals nothing and 0.0 equals -0.0 (spec 5.4
 * rule 4, 5.5 rule 4: two structs holding a NaN are not equal, which a
 * comparison of their bytes would say), anything else by its bytes. */
static int kqvm_scalar_bytes_equal(kqvm_cpu_t* cpu, kqvm_type_id_t t, uint64_t pa, uint64_t pb, uint32_t size) {
    if (t == KQVM_TYPE_FLOAT64 && size == 8) {
        double x, y;
        memcpy(&x, kqvm_mem_ptr(cpu->mem, pa), sizeof(x));
        memcpy(&y, kqvm_mem_ptr(cpu->mem, pb), sizeof(y));
        return x == y;
    }
    if (t == KQVM_TYPE_FLOAT32 && size == 4) {
        float x, y;
        memcpy(&x, kqvm_mem_ptr(cpu->mem, pa), sizeof(x));
        memcpy(&y, kqvm_mem_ptr(cpu->mem, pb), sizeof(y));
        return x == y;
    }
    return memcmp(kqvm_mem_ptr(cpu->mem, pa), kqvm_mem_ptr(cpu->mem, pb), size) == 0;
}

static int kqvm_arrays_structurally_equal(kqvm_cpu_t* cpu, uint64_t a_addr, uint64_t b_addr,
                                          int depth) {
    if (a_addr == b_addr) {
        return 1;
    }
    if (a_addr == 0 || b_addr == 0 || depth > 16) {
        return 0;
    }
    kqvm_array_view_t av, bv;
    if (!kqvm_array_load(cpu, a_addr, &av) || !kqvm_array_load(cpu, b_addr, &bv)) {
        return 0;
    }
    if (av.size != bv.size || av.elem_size != bv.elem_size) {
        return 0;
    }
    const kqvm_type_desc_t* ed = kqvm_rtti_get_true(cpu->rtti, av.element_type);
    const kqvm_type_desc_t* bed = kqvm_rtti_get_true(cpu->rtti, bv.element_type);
    int elem_is_array = (ed != NULL && ed->kind == KQVM_TDK_ARRAY);
    int elem_is_record = kqvm_desc_is_value_record(ed) && kqvm_desc_is_value_record(bed);
    int elem_is_string = (av.element_type == KQVM_TYPE_STRING);
    int elem_is_variant = kqvm_desc_is_variant(ed) && kqvm_desc_is_variant(bed);
    for (uint32_t i = 0; i < av.size; i++) {
        uint64_t ao = av.elements_off + (uint64_t)i * av.elem_size;
        uint64_t bo = bv.elements_off + (uint64_t)i * bv.elem_size;
        if (elem_is_string) {
            uint64_t as_ref, bs_ref;
            memcpy(&as_ref, kqvm_mem_ptr(cpu->mem, ao), sizeof(as_ref));
            memcpy(&bs_ref, kqvm_mem_ptr(cpu->mem, bo), sizeof(bs_ref));
            if (as_ref == bs_ref) {
                continue;
            }
            if (as_ref == 0 || bs_ref == 0) {
                return 0;
            }
            if (kqvm_compare_string_bytes(cpu, kqvm_val_address(KQVM_TYPE_STRING, as_ref),
                                          kqvm_val_address(KQVM_TYPE_STRING, bs_ref)) != 0) {
                return 0;
            }
        } else if (elem_is_array) {
            uint64_t a_ref, b_ref;
            memcpy(&a_ref, kqvm_mem_ptr(cpu->mem, ao), sizeof(a_ref));
            memcpy(&b_ref, kqvm_mem_ptr(cpu->mem, bo), sizeof(b_ref));
            if (!kqvm_arrays_structurally_equal(cpu, a_ref, b_ref, depth + 1)) {
                return 0;
            }
        } else if (elem_is_record) {
            /* A tuple or a struct element is stored inline: its own fields
             * are compared, a string among them by its text. */
            if (!kqvm_composites_structurally_equal(cpu, ed, bed, ao, bo, depth + 1)) {
                return 0;
            }
        } else if (elem_is_variant) {
            if (!kqvm_variants_structurally_equal(cpu, av.element_type, bv.element_type, ao, bo,
                                                 depth + 1)) {
                return 0;
            }
        } else if (!kqvm_scalar_bytes_equal(cpu, kqvm_rtti_true_type_id(cpu->rtti, av.element_type), ao, bo,
                                           (uint32_t)av.elem_size)) {
            return 0;
        }
    }
    return 1;
}

/* The 8-byte reference stored at `off`. */
static inline uint64_t kqvm_load_ref(kqvm_cpu_t* cpu, uint64_t off) {
    uint64_t ref;
    memcpy(&ref, kqvm_mem_ptr(cpu->mem, off), sizeof(ref));
    return ref;
}

/* Structural equality for two tuples, or two structs, held by value.
 *
 * The language guide (section 10.6) gives tuples `==` and `!=`. A register
 * holding one carries the address of its own snapshot of the bytes, so
 * comparing the two registers compared two addresses: `a == c` was false for
 * every pair of tuple variables, and so was `a == a`
 * (vmlang/251_tuple_structural_equality). The fields are compared in turn:
 * a string by its text, an array by its elements, a tuple or a struct stored
 * inline by its own fields, anything else by its bytes.
 *
 * `ad` and `bd` are the true (typedef-resolved) descriptors, of the same kind.
 */
int kqvm_composites_structurally_equal(kqvm_cpu_t* cpu, const kqvm_type_desc_t* ad,
                                              const kqvm_type_desc_t* bd, uint64_t a_addr,
                                              uint64_t b_addr, int depth) {
    if (a_addr == b_addr) {
        return 1;
    }
    if (a_addr == 0 || b_addr == 0 || depth > 16) {
        return 0;
    }
    if (ad->kind != bd->kind || ad->field_count != bd->field_count) {
        return 0;
    }
    for (uint32_t i = 0; i < ad->field_count; i++) {
        int64_t ao = 0, bo = 0;
        if (!kqvm_rtti_own_field_offset(cpu->rtti, ad, i, &ao) ||
            !kqvm_rtti_own_field_offset(cpu->rtti, bd, i, &bo)) {
            return 0;
        }
        kqvm_type_id_t at = kqvm_rtti_true_type_id(cpu->rtti, ad->fields[i].type_id);
        kqvm_type_id_t bt = kqvm_rtti_true_type_id(cpu->rtti, bd->fields[i].type_id);
        uint32_t size = kqvm_rtti_field_storage_size(cpu->rtti, at);
        if (size != kqvm_rtti_field_storage_size(cpu->rtti, bt)) {
            return 0;
        }
        uint64_t fa = a_addr + (uint64_t)ao;
        uint64_t fb = b_addr + (uint64_t)bo;
        const kqvm_type_desc_t* fad = kqvm_rtti_get_true(cpu->rtti, at);
        const kqvm_type_desc_t* fbd = kqvm_rtti_get_true(cpu->rtti, bt);
        if (at == KQVM_TYPE_STRING && bt == KQVM_TYPE_STRING) {
            uint64_t ra = kqvm_load_ref(cpu, fa);
            uint64_t rb = kqvm_load_ref(cpu, fb);
            if (ra == rb) {
                continue;
            }
            if (ra == 0 || rb == 0 ||
                kqvm_compare_string_bytes(cpu, kqvm_val_address(KQVM_TYPE_STRING, ra),
                                          kqvm_val_address(KQVM_TYPE_STRING, rb)) != 0) {
                return 0;
            }
        } else if (fad != NULL && fbd != NULL && fad->kind == KQVM_TDK_ARRAY && fbd->kind == KQVM_TDK_ARRAY) {
            if (!kqvm_arrays_structurally_equal(cpu, kqvm_load_ref(cpu, fa), kqvm_load_ref(cpu, fb), depth + 1)) {
                return 0;
            }
        } else if (kqvm_desc_is_value_record(fad) && kqvm_desc_is_value_record(fbd)) {
            if (!kqvm_composites_structurally_equal(cpu, fad, fbd, fa, fb, depth + 1)) {
                return 0;
            }
        } else if (kqvm_desc_is_variant(fad) && kqvm_desc_is_variant(fbd)) {
            if (!kqvm_variants_structurally_equal(cpu, at, bt, fa, fb, depth + 1)) {
                return 0;
            }
        } else if (!kqvm_scalar_bytes_equal(cpu, at == bt ? at : KQVM_TYPE_ADDRESS, fa, fb, size)) {
            return 0;
        }
    }
    return 1;
}

/* Structural equality for two variants stored inline: a uint32 tag (0 when
 * unset), then the payload at +4 (doc/format/rtti.md). Comparing the bytes
 * would compare a string payload by its address: two tuples holding equal
 * strings built at run time would be unequal. The tags must name
 * the same payload type, and the payloads are then compared as the language
 * compares that type. */
int kqvm_variants_structurally_equal(kqvm_cpu_t* cpu, kqvm_type_id_t at, kqvm_type_id_t bt,
                                           uint64_t a_addr, uint64_t b_addr, int depth) {
    if (a_addr == b_addr) {
        return 1;
    }
    if (a_addr == 0 || b_addr == 0 || depth > 16) {
        return 0;
    }
    uint32_t atag, btag;
    memcpy(&atag, kqvm_mem_ptr(cpu->mem, a_addr), sizeof(atag));
    memcpy(&btag, kqvm_mem_ptr(cpu->mem, b_addr), sizeof(btag));
    if (atag == 0 || btag == 0) {
        return atag == btag;
    }
    kqvm_type_id_t ap, bp;
    if (!kqvm_rtti_variant_type_by_tag(cpu->rtti, kqvm_rtti_true_type_id(cpu->rtti, at), atag, &ap) ||
        !kqvm_rtti_variant_type_by_tag(cpu->rtti, kqvm_rtti_true_type_id(cpu->rtti, bt), btag, &bp)) {
        return 0;
    }
    ap = kqvm_rtti_true_type_id(cpu->rtti, ap);
    bp = kqvm_rtti_true_type_id(cpu->rtti, bp);
    if (ap != bp) {
        return 0;
    }
    uint64_t pa = a_addr + 4;
    uint64_t pb = b_addr + 4;
    if (ap == KQVM_TYPE_STRING) {
        uint64_t ra = kqvm_load_ref(cpu, pa);
        uint64_t rb = kqvm_load_ref(cpu, pb);
        if (ra == rb) {
            return 1;
        }
        return ra != 0 && rb != 0 &&
               kqvm_compare_string_bytes(cpu, kqvm_val_address(KQVM_TYPE_STRING, ra),
                                        kqvm_val_address(KQVM_TYPE_STRING, rb)) == 0;
    }
    const kqvm_type_desc_t* pd = (ap >= KQVM_USER_TYPE_ID_START) ? kqvm_rtti_get_true(cpu->rtti, ap) : NULL;
    if (pd != NULL && pd->kind == KQVM_TDK_ARRAY) {
        return kqvm_arrays_structurally_equal(cpu, kqvm_load_ref(cpu, pa), kqvm_load_ref(cpu, pb), depth + 1);
    }
    if (kqvm_desc_is_value_record(pd)) {
        return kqvm_composites_structurally_equal(cpu, pd, pd, pa, pb, depth + 1);
    }
    if (kqvm_desc_is_variant(pd)) {
        return kqvm_variants_structurally_equal(cpu, ap, bp, pa, pb, depth + 1);
    }
    uint32_t size = kqvm_rtti_field_storage_size(cpu->rtti, ap);
    return kqvm_scalar_bytes_equal(cpu, ap, pa, pb, size);
}

/* The LANGUAGE's equality: strings by text, arrays element by
 * element, structs and tuples field by field, numbers by value. Used only by
 * the runtime natives kqc lowers `==` to (root_equals, root_array_index_of)
 * -- the `eq` instruction is kqvm_compare_eq below, the KQA guide's (11.4). */
int kqvm_lang_equal(kqvm_cpu_t* cpu, kqvm_val_t a, kqvm_val_t b) {
    if (kqvm_val_is_string(a) || kqvm_val_is_string(b)) {
        if (!(kqvm_val_is_string(a) && kqvm_val_is_string(b))) {
            return 0;
        }
        if (a.as.u64 == b.as.u64) {
            return 1;
        }
        if (a.as.u64 == 0 || b.as.u64 == 0) {
            return 0; /* a null string equals only another null */
        }
        return kqvm_compare_string_bytes(cpu, a, b) == 0;
    }
    if (kqvm_type_is_float(a.tag) || kqvm_type_is_float(b.tag)) {
        double av = (a.tag == KQVM_TYPE_FLOAT32) ? (double)a.as.f32 : a.as.f64;
        double bv = (b.tag == KQVM_TYPE_FLOAT32) ? (double)b.as.f32 : b.as.f64;
        return av == bv;
    }
    /* Two arrays compare STRUCTURALLY, not by address -- see
     * kqvm_arrays_structurally_equal. Checked on both tags so a comparison
     * against a null/typeless operand still falls through to the scalar
     * path below rather than being treated as an array. */
    if (a.tag >= KQVM_USER_TYPE_ID_START && b.tag >= KQVM_USER_TYPE_ID_START) {
        const kqvm_type_desc_t* ad = kqvm_rtti_get_true(cpu->rtti, a.tag);
        const kqvm_type_desc_t* bd = kqvm_rtti_get_true(cpu->rtti, b.tag);
        if (ad != NULL && bd != NULL && ad->kind == KQVM_TDK_ARRAY && bd->kind == KQVM_TDK_ARRAY) {
            return kqvm_arrays_structurally_equal(cpu, a.as.u64, b.as.u64, 0);
        }
        /* Two tuples, or two structs, compare by their fields: a register
         * holds the address of its own copy of the bytes. */
        if (kqvm_desc_is_value_record(ad) && kqvm_desc_is_value_record(bd)) {
            return kqvm_composites_structurally_equal(cpu, ad, bd, a.as.u64, b.as.u64, 0);
        }
    }
    if (kqvm_type_is_unsigned_int(a.tag) || kqvm_type_is_unsigned_int(b.tag)) {
        /* A negative signed integer equals no unsigned one: its 64 bits read
         * unsigned are another number. */
        if ((kqvm_type_is_signed_int(a.tag) && a.as.i64 < 0) || (kqvm_type_is_signed_int(b.tag) && b.as.i64 < 0)) {
            return 0;
        }
        return a.as.u64 == b.as.u64;
    }
    return a.as.i64 == b.as.i64;
}

/* ---- Bitwise helpers -----------------------------------------------------
 * AND/OR check operand2's type (only operand2's) for the integer-vs-bool
 * dual mode -- an asymmetric rule, kept as the bytecode's specified
 * behaviour rather than "fixed."
 */
uint64_t kqvm_type_bit_mask(kqvm_type_id_t type_id) {
    switch (kqvm_primitive_size(type_id)) {
        case 1: return 0xFFULL;
        case 2: return 0xFFFFULL;
        case 4: return 0xFFFFFFFFULL;
        default: return 0xFFFFFFFFFFFFFFFFULL;
    }
}

int kqvm_val_is_int(kqvm_val_t v) {
    return kqvm_type_is_signed_int(v.tag) || kqvm_type_is_unsigned_int(v.tag);
}
