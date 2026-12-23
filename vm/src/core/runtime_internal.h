/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* What the parts of the runtime share (runtime.c and the rt_*.c beside it): the
 * functions and data one part defines and another uses. Internal to the runtime. */
#ifndef KQVM_RUNTIME_INTERNAL_H
#define KQVM_RUNTIME_INTERNAL_H

#include "kqvm/cpu.h"
#include "kqvm/actor.h"
#include "kqvm/pal.h"

/* Macros. */
/* Sentinel `await_reply_delta` value meaning "this blocking call had no
 * reply" (a void-returning native like `sys_sleep`) -- `await_reply_delta`
 * is otherwise always a real, small stack offset, so this reuses the
 * field rather than adding a dedicated flag to kqvm_actor_t. Shared by the
 * blocking calls (runtime.c) and the reactor's (io_reactor.c). */
#define KQVM_BLOCKING_NO_REPLY ((size_t)-1)
#define KQVM_NATIVE_ID_ACTOR_AWAIT_ALL 0x0501u
#define KQVM_NATIVE_ID_ACTOR_AWAIT_ALL_TIMEOUT 0x0504u
#define KQVM_NATIVE_ID_ACTOR_AWAIT_ANY 0x0502u
#define KQVM_NATIVE_ID_ACTOR_AWAIT_ANY_TIMEOUT 0x0505u

/* Functions one part defines and another calls. */
void kqvm_actor_abandon_message(kqvm_actor_registry_t* reg, kqvm_actor_t* actor);
void kqvm_actor_await_record_failure(kqvm_actor_t* self, kqvm_val_t failure);
void kqvm_actor_drive(kqvm_actor_registry_t* reg, kqvm_actor_t* actor);
void kqvm_actor_drop_await_results(kqvm_actor_t* self);
/* A message not run: its caller, if it waits, fails -- with ActorStoppedException when `stopped`. */
void kqvm_actor_fail_skipped_message(kqvm_actor_registry_t* reg, const kqvm_actor_message_t* msg, int stopped);
int kqvm_actor_hook_target(kqvm_actor_t* actor, uint64_t vtable_addr, const char* hook, uint64_t* out_target);
uint64_t kqvm_actor_hook_vtable(kqvm_actor_t* actor);
kqvm_val_t kqvm_actor_open_reply(kqvm_cpu_t* cpu, kqvm_val_t reply);
void kqvm_actor_release_if_stopped(kqvm_actor_registry_t* reg, kqvm_actor_t* actor);
uint64_t kqvm_actor_resolve_method_target(kqvm_actor_t* target, uint64_t method_id);
int kqvm_actor_restart(kqvm_actor_registry_t* reg, kqvm_actor_t* actor, const char* reason, uint32_t reason_len, int already_owned);
void kqvm_actor_restart_complete(kqvm_actor_registry_t* reg, kqvm_actor_t* actor, const char* reason, uint32_t reason_len, int release_claim);
void kqvm_actor_resume_message(kqvm_actor_registry_t* reg, kqvm_actor_t* actor, int stopped);
void kqvm_actor_run_one_message(kqvm_actor_registry_t* reg, kqvm_actor_t* actor, const kqvm_actor_message_t* msg);
int kqvm_actor_scheduler_run_until(kqvm_actor_registry_t* reg, uint64_t correlation_id, kqvm_val_t* out_value);
void kqvm_actor_setup_message_frame(kqvm_actor_registry_t* reg, kqvm_actor_t* actor, const kqvm_actor_message_t* msg);
void kqvm_actor_store_reply_elem(kqvm_cpu_t* cpu, size_t elem_addr, kqvm_val_t value, size_t elem_size);
int kqvm_actor_supervise_crash(kqvm_actor_registry_t* reg, kqvm_actor_t* actor);
int kqvm_actor_supervise_crash_group(kqvm_actor_registry_t* reg, kqvm_actor_t* actor, kqvm_supervision_config_t* cfg, const char* reason);
int kqvm_actor_supervise_crash_one_for_one(kqvm_actor_registry_t* reg, kqvm_actor_t* actor, kqvm_supervision_config_t* cfg, const char* reason);
int kqvm_cast_value(kqvm_cpu_t* cpu, kqvm_val_t src, kqvm_type_id_t dst_type, kqvm_val_t* out);
/* Why the actor `actor_id` is refused as `target` by a cast, into `out`: its class and the class
 * or actor interface it is not -- the TypeCastException's message. */
void kqvm_actor_cast_refusal(kqvm_cpu_t* cpu, uint64_t actor_id, kqvm_type_id_t target, char* out, size_t cap);
/* Whether a cast takes the actor `actor_id` as any actor class or interface unchecked: a proxy, an
 * actor of another node whose class this node does not know -- its node refuses a method it does
 * not have when it is called, as for a reference by identity (net.link.remote). */
int kqvm_actor_cast_unchecked(kqvm_cpu_t* cpu, uint64_t actor_id);
int kqvm_composites_structurally_equal(kqvm_cpu_t* cpu, const kqvm_type_desc_t* ad, const kqvm_type_desc_t* bd, uint64_t a_addr, uint64_t b_addr, int depth);
size_t kqvm_cpu_stack_push_composite_aware(kqvm_cpu_t* cpu, size_t sp, kqvm_val_t v);
size_t kqvm_cpu_stack_reserve_composite_aware(kqvm_cpu_t* cpu, size_t sp, kqvm_type_id_t reserved_type);
uint64_t kqvm_cpu_virtual_slot_target(const kqvm_rtti_table_t* rtti, struct kqvm_dynlib_registry* dynlibs, kqvm_type_id_t class_id, uint32_t method_name_idx);
size_t kqvm_exception_headline(kqvm_cpu_t* cpu, uint64_t exc_addr, char* out, size_t cap);
int kqvm_lang_equal(kqvm_cpu_t* cpu, kqvm_val_t a, kqvm_val_t b);
int kqvm_name_matches_hook(const char* name, const char* hook);
int kqvm_native_await_all_root(kqvm_cpu_t* cpu);
int kqvm_native_await_all_timeout_root(kqvm_cpu_t* cpu);
int kqvm_native_await_all_timeout_worker(kqvm_cpu_t* cpu);
int kqvm_native_await_all_worker(kqvm_cpu_t* cpu);
int kqvm_native_await_any_root(kqvm_cpu_t* cpu);
int kqvm_native_await_any_timeout_root(kqvm_cpu_t* cpu);
int kqvm_native_await_any_timeout_worker(kqvm_cpu_t* cpu);
int kqvm_native_await_any_worker(kqvm_cpu_t* cpu);
int kqvm_native_throw_await_timeout(kqvm_cpu_t* cpu, const char* message);
const char* kqvm_actor_exception_kind(kqvm_cpu_t* cpu, const char* mangled_name);
/* rt_watch.c: lang.actor.watch */
void kqvm_actor_gone(kqvm_actor_registry_t* reg, kqvm_actor_t* actor, uint8_t reason);
int kqvm_actor_gone_message_runs(kqvm_actor_registry_t* reg, kqvm_actor_t* actor, const kqvm_actor_message_t* msg);
int kqvm_actor_gone_event(kqvm_cpu_t* cpu, const kqvm_actor_message_t* msg, uint8_t* out, size_t cap,
                         kqvm_type_id_t* out_type);
int kqvm_native_actor_watch(kqvm_cpu_t* cpu);
int kqvm_native_actor_unwatch(kqvm_cpu_t* cpu);
int kqvm_raise_or_propagate(kqvm_cpu_t* cpu, uint64_t exc_obj_addr);
int kqvm_throw_msg(kqvm_cpu_t* cpu, uint8_t opcode, const char* mangled_name, const char* fmt, ...);
int kqvm_throw_null(kqvm_cpu_t* cpu, uint8_t opcode);
uint64_t kqvm_type_bit_mask(kqvm_type_id_t type_id);
kqvm_val_t kqvm_val_decode_scalar_aware(kqvm_cpu_t* cpu, kqvm_type_id_t type_id, uint64_t addr);
int kqvm_val_is_int(kqvm_val_t v);
int kqvm_variants_structurally_equal(kqvm_cpu_t* cpu, kqvm_type_id_t at, kqvm_type_id_t bt, uint64_t a_addr, uint64_t b_addr, int depth);

/* The size of the stack slot whose tag is `tag`, any tag: a primitive by its
 * table, a by-value composite at its real width (2-byte tag + its bytes,
 * rounded to 4), any other user type (a reference, an enum) 12 -- the rule
 * the collector's stack walk uses too (trace.c, kqvm_gc_slot_size). It is
 * what `drop` steps over, instead of rematerialising the slot on the heap. */
static inline size_t kqvm_cpu_slot_size(kqvm_cpu_t* cpu, kqvm_type_id_t tag) {
    if (tag < KQVM_USER_TYPE_ID_START) {
        return kqvm_primitive_slot_size(tag);
    }
    if (kqvm_rtti_is_value_composite(cpu->rtti, tag)) {
        return KQVM_SLOT_SIZE(kqvm_rtti_type_size(cpu->rtti, tag));
    }
    return 12u;
}

/* Whether a wait on this CPU blocks its own thread rather than yielding:
 * root is never dispatched by a worker, and a worker inside a nested call
 * (nested_call_depth, cpu.h) cannot yield through the native's C frames. */
static inline int kqvm_cpu_waits_in_place(const kqvm_cpu_t* cpu) {
    return cpu->self_actor == NULL || cpu->nested_call_depth > 0;
}

/* A tuple or a struct held by value (not one of the compiler's reference
 * tuples): what `==` compares field by field. */
static inline int kqvm_desc_is_value_record(const kqvm_type_desc_t* d) {
    return d != NULL && (d->kind == KQVM_TDK_STRUCT || d->kind == KQVM_TDK_TUPLE);
}

static inline int kqvm_desc_is_variant(const kqvm_type_desc_t* d) {
    return d != NULL && d->kind == KQVM_TDK_VARIANT;
}

void kqvm_actor_finish_stop(kqvm_actor_registry_t* reg, kqvm_actor_t* actor);
/* What a message does once a hook of its own that waited ends (kqvm_actor_t.hook_wait): its
 * handler (onBeforeMessage), or the rest of its end (kqvm_actor_t.msg_end). */
#define KQVM_HOOK_STEP_HANDLER 1u
#define KQVM_HOOK_STEP_END 2u
/* Each of the following returns 1 when its hook waits: the message waits with it. */
int kqvm_actor_invoke_on_error(kqvm_actor_registry_t* reg, kqvm_actor_t* actor);
int kqvm_actor_invoke_on_failure(kqvm_actor_registry_t* reg, kqvm_actor_t* actor);
/* Ends the hook of the in-flight message that ran or waited, the message's state given back:
 * 1 when it completed, 0 when it raised or faulted (its exception in *out_exc). */
int kqvm_actor_hook_end(kqvm_actor_t* actor, uint64_t* out_exc);
/* The deterministic mode's fault `kill` (determinism.h), as the message's handler is about to run:
 * the message fails as it starts, as if its handler had raised -- onError, the caller's exception
 * or supervision. Called once onBeforeMessage is done, whether it waited or not. */
void kqvm_actor_det_fault_kill(kqvm_actor_t* actor);
/* onBeforeAwait's target for `actor`, KQVM_ACTOR_NO_HOOK when its class does not override it. */
uint64_t kqvm_actor_before_await_target(kqvm_actor_t* actor);
int kqvm_actor_lifecycle_target(const kqvm_rtti_table_t* rtti, const kqvm_mem_t* actor_mem, uint64_t vtable_addr, kqvm_type_id_t class_id, const char* hook, uint64_t* out_target);
int kqvm_actor_run_after_message(kqvm_actor_registry_t* reg, kqvm_actor_t* actor, int ok);
int kqvm_exec_syscall(kqvm_cpu_t* cpu, uint64_t function, uint64_t arg1, uint64_t arg2);
int kqvm_exec_syscall_admin(kqvm_cpu_t* cpu, uint64_t function, uint64_t arg1, uint64_t arg2);
void kqvm_scheduler_enqueue_locked(kqvm_scheduler_t* sched, kqvm_actor_t* actor);
int kqvm_utf8_encode_codepoint(uint32_t cp, char* out);

#endif /* KQVM_RUNTIME_INTERNAL_H */
