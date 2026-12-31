/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
#ifndef KQVM_CPU_H
#define KQVM_CPU_H

/* Register bank, dispatch loop entry point. The opcodes are those of
 * doc/format/opcodes.md.
 *
 * Dispatch is a computed goto (GCC/Clang) with a switch-based fallback,
 * both generated from the SAME opcode-body source via the
 * TARGET()/DISPATCH() macros in cpu.c -- no duplicated logic between
 * the two paths.
 */

#include <stdint.h>
#include <stdio.h> /* FILE, for kqvm_io_register_open_file's own declaration */

#include "kqvm/debuginfo.h"
#include "kqvm/memory.h"
#include "kqvm/rtti.h"
#include "kqvm/types.h"

enum {
    KQVM_REG_R0 = 0,
    KQVM_REG_R15 = 15,
    KQVM_REG_FP = 16,
    KQVM_REG_SP = 17,
    KQVM_REG_EXC = 18,
    KQVM_REG_COUNT = 19
};

/* Sentinel for `kqvm_cpu_t.current_sender`: "not processing a message
 * with a real sender right now" -- `nil`, numerically identical to
 * kqvm/actor.h's KQVM_ACTOR_NO_SENDER (0), and KQVM_CPU_ROOT_ID to its
 * KQVM_ACTOR_ROOT_ID (1). Duplicated here rather than shared because
 * actor.h includes this header (embeds kqvm_cpu_t by value), so this
 * header cannot include actor.h back.
 */
#define KQVM_CPU_NO_SENDER ((uint64_t)0)
#define KQVM_CPU_NIL_ACTOR KQVM_CPU_NO_SENDER
#define KQVM_CPU_ROOT_ID ((uint64_t)1)
/* The most arguments a call may lend (kqvm_value_transfer_lend): a message's, KQVM_MAX_ACTOR_MSG_ARGS. */
#define KQVM_CPU_LENT_MAX 32

/* Opaque forward declaration: kqvm_cpu_t only ever holds a POINTER to
 * the registry (below), never dereferences it itself -- ACTOR_SPAWN's
 * handler in cpu.c needs the full kqvm_actor_registry_t definition to
 * actually call kqvm_actor_spawn, and gets it by including kqvm/actor.h
 * directly there (safe: actor.h including this header back is already
 * resolved by the include guard by the time cpu.c's own "kqvm/actor.h"
 * #include runs -- the circularity this header itself must avoid is
 * the other direction, since actor.h embeds kqvm_cpu_t by value and so
 * needs this header's FULL definition first).
 */
struct kqvm_actor_registry;

/* Same reason as `struct kqvm_actor_registry` just above -- `self_actor`
 * below needs only a pointer, not the full kqvm_actor_t definition,
 * which would pull actor.h in here and create the circularity actor.h
 * itself already resolves in the other direction.
 */
struct kqvm_actor;

typedef enum kqvm_status {
    KQVM_STATUS_RUNNING,
    KQVM_STATUS_HALTED,
    KQVM_STATUS_FAULTED,

    /* Suspended mid-program, not finished: `kqvm_cpu_run` stopped cleanly
     * at an instruction boundary (cpu->pc already points at the NEXT
     * instruction to execute, exactly as if this were any other pause)
     * because something requested a yield (kqvm_cpu_request_yield) --
     * the actor runtime's continuation-suspension mechanism.
     * Every register, the stack, and the try-stack are already in their
     * normal mid-execution state -- kqvm_cpu_t IS the continuation, so
     * resuming needs nothing beyond calling kqvm_cpu_run again on this
     * same kqvm_cpu_t. Set when a worker actor waits without blocking its
     * OS thread: ACTOR_CALL_WAIT/FUTURE_WAIT (kqvm_actor_wait_for_correlation),
     * the waiting natives (awaitAll/awaitAny and their timeout variants),
     * and blocking natives started through kqvm_cpu_blocking_start.
     */
    KQVM_STATUS_YIELDED,

    /* An actor stopped from outside (kqvm_actor_terminate: the debugger's
     * `terminateThreads`): the message it was running is abandoned where
     * it stood, a caller waiting on it gets an ActorException, and it
     * never runs again. Set only on the actor's own thread. */
    KQVM_STATUS_TERMINATED
} kqvm_status_t;

#define KQVM_MAX_NATIVE_ROOTS 16

/* Fixed capacity for the per-CPU vtable cache -- plenty for any real
 * program's number of distinct classes.
 */
#define KQVM_MAX_VTABLE_CACHE 64
/* Power of two: the index is `class_id & (KQVM_VTABLE_INDEX_SIZE - 1)`. A
 * class id 0 never occurs (ids start at KQVM_USER_TYPE_ID_START), so 0 marks
 * an empty slot and needs no separate valid flag. */
#define KQVM_VTABLE_INDEX_SIZE 64


typedef struct kqvm_cpu {
    kqvm_val_t r[KQVM_REG_COUNT];

    /* The program's source-location table, or NULL when it carries no DEBUG
     * section. Read only by the uncaught-exception stack trace (syscall 0xFE),
     * which degrades to bare function names without it. */
    const kqvm_debug_t* debug;


    kqvm_mem_t* mem;

    /* NULL until the loader (or a test) populates one -- opcodes that
     * need it (array element-type resolution, CAST/MEM's remaining
     * RTTI-gated cases) fault cleanly rather than dereference NULL.
     */
    const kqvm_rtti_table_t* rtti;

    kqvm_status_t status;
    uint8_t fault_opcode;   /* set when status == KQVM_STATUS_FAULTED */
    int32_t halt_code;      /* set by HALT */

    /* The real exception object address a THROW_REG/RETHROW/FINALLY_END
     * unwind-continuation (or the actor_await_*_timeout natives' own
     * ActorException throw) found NO handler for anywhere in the frame
     * chain -- set by kqvm_raise_or_propagate's own single "frame chain
     * exhausted" return path (cpu.c), right before the caller faults.
     * 0 (memset's own default -- 0 is never a valid heap address) means
     * either no exception was ever thrown at all, or the FAULTED status
     * came from a raw VM-level fault (a bad opcode, an unregistered
     * CALN, ...) with no real Koloq-level exception object behind it --
     * `onError` (vm/dev 16.7, actor.h) only ever fires for the former,
     * a deliberately narrow scope: no generic exception object is
     * synthesized for the latter case, because this VM has no
     * field-name-based string write
     * path yet to give such a synthesized object a message, the same
     * limitation kqvm_native_throw_actor_exception's own doc comment
     * already accepts for its exception's `cause` field).
     */
    uint64_t last_uncaught_exc_addr;
    /* An actor made from an image (`__image_spawn`): the objects rebuilt whose classes have
     * `transient` fields, given again by their initialisers when its first message has its frame
     * (actor_glue.c), as the arguments of a message are; roots meanwhile (trace.c, compact.c).
     * NULL otherwise. */
    uint64_t* resume_rebuilt;
    uint32_t resume_rebuilt_count;
    /* An actor made from an image in progress: the message its resume finishes owes a reply when
     * `resume_expects_reply`, under `resume_correlation`, to `resume_sender` (actor_glue.c). */
    uint8_t resume_expects_reply;
    uint64_t resume_correlation;
    uint64_t resume_sender;

    /* Actor identity. `actor_id`
     * is this CPU's own actor id -- KQVM_CPU_ROOT_ID (1, KQVM_ACTOR_ROOT_ID in
     * kqvm/actor.h) for
     * the root CPU main.c builds directly, or whatever kqvm_actor_spawn
     * assigned for a spawned actor's own CPU. ACTOR_SELF reads this
     * directly. `current_sender` is the sender_id of the mailbox
     * message this CPU is currently processing, or KQVM_CPU_NO_SENDER
     * when it isn't processing one (root running main, for instance;
     * kqvm_actor_setup_message_frame sets it per message). ACTOR_SENDER
     * reads this directly. kqvm_cpu_init sets actor_id to the root's id and
     * current_sender to `nil`.
     */
    uint64_t actor_id;
    uint64_t current_sender;

    /* The mask of a limited actor (native_mask.h), NULL for an ordinary one: tested where a
     * call leaves for a native or the runtime, and when it writes a global. Given when the
     * actor is created, never changed. */
    const struct kqvm_native_mask* native_mask;
    /* The mask the next actor this CPU creates gets, NULL for this CPU's own. */
    const struct kqvm_native_mask* next_spawn_mask;

    /* The program's loaded `.kqd` libraries (dynlib.h), shared by every
     * actor's CPU; NULL when the program cannot load one. A code address
     * with KQVM_CODE_LIB_BIT set names an instruction in one of their
     * streams (kqvm_cpu_code_at). */
    struct kqvm_dynlib_registry* dynlibs;
    /* The registry's unload_generation this CPU's vtable cache was built
     * under: once a library is unloaded, a cached vtable may hold its code
     * addresses, so the cache is dropped and rebuilt on next use. */
    uint32_t vtable_generation;

    /* Self-validating cache (eight entries, `str_cache` below) for sequential UTF-8 codepoint-
     * index resolution (kqvm_utf8_byte_offset, rt_values.c): resolving "byte
     * offset of codepoint i" in a variable-width encoding is inherently
     * O(i) from a cold start (nothing shorter than a full scan from byte
     * 0 can know where codepoint i begins) -- but STR_GET/STR_SLICE are
     * overwhelmingly called in a loop walking the SAME string with i
     * increasing by exactly 1 each time (the natural, idiomatic way to
     * iterate a string; also how the stdlib's own map key hashing walks
     * a string), which turns a naive per-call full rescan into O(n^2)
     * for the whole loop. This cache remembers the last (string, index,
     * byte offset) resolved; the next call for the SAME string at index
     * last_index+1 advances from last_byte_off by one codepoint's own
     * width -- O(1) -- instead of rescanning from 0. Any other call
     * (a different string, a non-sequential index, or a stale entry --
     * see `gc_epoch` below) falls back to the correct full scan
     * and reseeds the cache from its result, so this can never return a
     * wrong offset, only occasionally miss a cache hit it could have
     * had.
     *
     * An `addr` of 0 doubles as "entry is empty" (0 is never a valid
     * string payload address) so kqvm_cpu_init's zero-init needs no
     * explicit setup here.
     *
     * Address reuse is the one real hazard a naive version of this cache
     * would have: this allocator's free list can hand the SAME address
     * back out for a completely different, unrelated string once the
     * cached one is collected, and immutability guarantees a LIVE
     * string's bytes never change -- but says nothing about an address
     * whose original string has already been freed. `gc_epoch`
     * (the sum of every generation's own collection counter,
     * kqvm_gc_stats_t, at the moment this entry was seeded) closes that
     * gap: any collection at all could have freed-and-recycled the
     * cached address, so a mismatch against the CURRENT sum invalidates
     * the entry before it's ever trusted, even though the cached address
     * bytes themselves give no other sign anything changed.
     */
    /* MEASURED, 2026-09-29: ONE slot is not enough: instrumenting it while `kqa` assembled the corpus
     * counted 33 190 hits against 42 698 misses caused purely by the address
     * changing -- the slot thrashing between a handful of live strings. The
     * other miss reasons were noise (4 132 same-index, 372 backward, and ZERO
     * from the GC epoch), and the fallback rescanned 10 490 286 code points,
     * ~222 per miss. `kqvm_cpu_utf8_byte_offset_cached` was 48,5 % of that
     * program's entire runtime.
     *
     * Eight ways, fully associative; a miss replaces the entry cheapest to
     * rebuild, the smallest byte offset (round-robin lets a few short
     * strings evict a long text read deep inside). Eight because
     * the pattern is a lexer holding a few strings at once (source, token,
     * symbol name), not a large working set -- and a linear probe over eight
     * entries is cheaper than one 222-code-point rescan by two orders of
     * magnitude. `addr` 0 means the entry is empty; the epoch check is kept
     * even though it never fired here, because a compaction genuinely can
     * move a string under the cache. */
    struct {
        uint64_t addr;
        uint32_t index;
        uint32_t byte_off;
        /* Four known code-point boundaries below the position: the last
         * backward accesses, and byte 0 until they replace it. A backward
         * index advances from the closest one at or below it (cpu.c; with
         * one anchor, a reader stepping back past its previous step back
         * would rescan from byte 0). */
        uint32_t anchor_index[4];
        uint32_t anchor_off[4];
        /* The string's bytes [0, ascii_end) are all ASCII, as far as the counts
         * so far saw: a code point index below it IS its byte
         * offset, served without counting -- a reader that comes back to any
         * place it already passed (kqdis's lookups in kqtc's 12 000-character
         * opcode table, `find` from a start) does not count from an anchor. */
        uint32_t ascii_end;
        uint64_t gc_epoch;
    } str_cache[8];

    /* Separate single-entry cache for STR_LEN_REG_REG (cpu.c's own
     * kqvm_utf8_codepoint_count is a full O(byte_len) scan, same cost
     * class as kqvm_utf8_byte_offset's cold path above) -- a plain
     * memoization, not sequential-access dependent like the cache just
     * above, since a string's own codepoint count is one fixed value for
     * its whole lifetime, not a per-index query. Kept fully separate
     * from `str_cache` rather than
     * folded into the same slot: sharing one address field between "the
     * last string walked by index" and "the last string whose length was
     * asked for" would let one update the OTHER's stale index/byte-
     * offset pair look validly matched by coincidence -- two independent
     * slots have no such interaction to reason about. Same
     * KQVM_HEAP_FREE_NIL-style "0 means empty" convention (len_cache[].addr)
     * and the same GC-epoch invalidation (len_cache[].gc_epoch) as above,
     * for the same reason (address reuse after a collection).
     *
     * `while i < s.len() { ...s.char_at(i)... }` -- the natural way to
     * iterate a string's whole length -- calls STR_LEN once per
     * iteration; without this, that alone would keep the WHOLE loop
     * O(n^2) even with char_at itself now O(1) per call.
     */
    /* MEASURED, 2026-10-15: one entry is not enough.
     * `__koloq_string_find` takes the length of the text AND of the
     * pattern on every call, so with one entry `split`'s loop over a large
     * text alternates the slot between the two and recounts the text at
     * each piece: splitting 0.47 MB into 7 274 pieces took 6 s, two thirds
     * of them in this count (the rest: the slice's step back, see
     * str_cache's anchor in cpu.c); 0.02 s with both caches. Four ways, fully associative,
     * the cheapest entry replaced (as str_cache's), the same validity rule. */
    struct {
        uint64_t addr;
        uint32_t value;
        uint64_t gc_epoch;
    } len_cache[4];

    /* The last texts found valid UTF-8 (regex_natives.c).
     * PCRE2 checks the subject at EVERY match, from the start offset to the
     * end, so `find_iter` -- one match per call -- would pay the rest of the
     * text per match. A text checked here once is matched with
     * PCRE2_NO_UTF_CHECK. Same validity rule as the two caches above: the
     * GC epoch, and kqvm_cpu_forget_string_caches on an in-place write. Only
     * valid texts are kept: an invalid one is left to PCRE2's own check. */
    struct {
        uint64_t addr;
        uint32_t len;
        uint64_t gc_epoch;
    } utf8_valid_cache[2];

    /* Actor runtime hooks ACTOR_SPAWN needs. Both NULL by
     * default (kqvm_cpu_init doesn't touch either -- memset already
     * zeroes them), which is a completely ordinary, unconfigured state:
     * every existing test/program that never spawns an actor is
     * unaffected, and ACTOR_SPAWN faults cleanly with `actor_registry
     * == NULL` (nowhere to register a spawned actor) rather than
     * dereferencing NULL -- the same "fault on an unconfigured
     * dependency" pattern already used for `rtti == NULL`. `globals`
     * may legitimately stay NULL even with a real registry set: a
     * program that spawns actors without ever sharing process-wide
     * globals with them is a valid, if unusual, configuration (every
     * spawned actor just gets its own empty, private DATA/POOL/BSS --
     * see memory.h's own kqvm_globals_t doc comment).
     */
    struct kqvm_actor_registry* actor_registry;
    const kqvm_globals_t* globals;

    /* NULL for the root CPU main.c builds directly (never a registry
     * entry, see actor.h's own KQVM_ACTOR_ROOT_ID doc comment) or any
     * standalone test CPU; set to the owning kqvm_actor_t by
     * kqvm_actor_spawn for a spawned actor's own CPU (vm/dev 15.9). Lets
     * ACTOR_CALL_WAIT/FUTURE_WAIT's handler (cpu.c) tell, from `cpu`
     * alone, whether it's running ON one of kqvm_scheduler_t's own
     * worker threads (self_actor != NULL -- must never block the OS
     * thread itself, see pending_wait_* below) or on some thread that
     * ISN'T scheduler-managed (self_actor == NULL -- root, typically,
     * which safely CAN block its own OS thread since nothing else is
     * multiplexed onto it) -- without a registry lookup.
     */
    struct kqvm_actor* self_actor;

    /* Set by ACTOR_CALL_WAIT/FUTURE_WAIT's handler (cpu.c) immediately
     * before requesting a yield (kqvm_cpu_request_yield), ONLY on the
     * worker-thread path (self_actor != NULL) -- vm/dev 15.9's real
     * continuation-suspension consumer, the first opcode to actually
     * use KQVM_STATUS_YIELDED for something. `pending_wait_dest_reg` is
     * where the eventual reply value belongs; `pending_wait_opcode` is
     * the yielding opcode's own byte (ACTOR_CALL_WAIT or FUTURE_WAIT),
     * remembered for fault_opcode reporting since a fault detected on
     * resume (pending_wait_faulted) happens outside that opcode's own
     * TARGET() block, from kqvm_actor_resume_message instead.
     * `pending_wait_faulted` is set (by kqvm_actor_registry_fail_reply's
     * wake path, actor.c) when the correlation this CPU yielded on will
     * never produce a real reply -- its target faulted first -- so
     * kqvm_actor_resume_message knows to fault this CPU too instead of
     * writing a reply value and continuing, rather than leaving it
     * blocked forever with no supervision/timeout to notice (not built
     * yet -- see vm/dev 15.9 item 4).
     */
    uint64_t pending_wait_correlation_id;
    /* Why the last copy to another actor was refused (a future met on the way: it crosses no
     * actor); empty when none was. Read by the send that made the copy, which raises it. */
    char crossing_refused[512];   /* as long as an actor's identity (KQVM_REMOTE_URL_MAX), which an exception's `target` gives whole */
    /* The arguments of the call being waited for that its receiver copies from this heap
     * (kqvm_value_transfer_lend), taken back before this CPU runs again (kqvm_cpu_settle_lent). */
    struct kqvm_value_transfer* lent[KQVM_CPU_LENT_MAX];
    uint32_t lent_count;
    /* What the last send refused, when it gave KQVM_POST_UNCROSSABLE: KQVM_REFUSAL_CROSSING (the
     * copy, `crossing_refused` says why), KQVM_REFUSAL_UNREACHABLE or KQVM_REFUSAL_STALE (a proxy:
     * `crossing_refused` holds its identity). */
    uint8_t post_refusal;
    /* The proxy of the last send refused as KQVM_REFUSAL_UNREACHABLE: the class its exception is of. */
    uint64_t refused_proxy;
    /* The time limit of the `await` being sent, in ms (0: none): a call to another node carries it as
     * its delay (A.9 r. 19). Set by the send, read by kqvm_remote_post. */
    uint32_t post_delay_ms;
    /* Its own limit, before the deadline it runs under bounds it (0: none): which of the two set the
     * delay. */
    uint32_t post_own_ms;
    /* Set while an `await ... within` is sent: `post_delay_ms` is then a limit the program wrote, which
     * the message of a callee in this process gets as its deadline (kqvm.md 11); the default limit of
     * a plain `await` stays the caller's own. */
    uint8_t post_within;
    /* Set on the CPU a message from another node is read in: what it freezes again counts in the
     * region's remote share (kqvm_frozen_block_open_remote). */
    uint8_t frozen_remote;
    /* What the last freeze of this CPU was refused for (kqvm_frozen_status_t; KQVM_FROZEN_OK for none):
     * the reader of a message tells the region from the share. */
    uint8_t frozen_refused;
    /* a transfer's CPU (rt_actors.c): a copy into its transit heap notes no type in the census --
     * the transfer holds the types of its objects until it is freed (rtti.h) */
    uint8_t transit;
    /* The deadline of the message this CPU runs (kqvm_actor_message_t.deadline_ns; 0 for none): no
     * wait of its handling lasts past it (kqvm_cpu_call_limit_ms). */
    uint64_t call_deadline_ns;
    /* The call id of the message this CPU runs (lang.actor.message_id, guide 88.9):
     * `msg_call_id_state` 0 for none (outside a message, a signal, a lifecycle message), 1 not drawn
     * yet (drawn when first read), 2 in `msg_call_id`. */
    uint8_t msg_call_id[16];
    uint8_t msg_call_id_state;
    /* Its trace (call_context.h; malloc'd, NULL for none): the calls it sends carry it on, each under
     * a span of its own. The program's own, outside any message, set by lang.actor.trace_begin. */
    char* msg_trace;
    uint8_t pending_wait_dest_reg;
    uint8_t pending_wait_opcode;
    int has_pending_wait;

    /* How many nested runs (kqvm_nested_call_hook: reflection, an FFI
     * callback, a library's init) are active on this CPU. While one is, a worker actor must not yield: the native that
     * started the nested run still has C frames on this thread's stack, and a
     * yield would return to the scheduler through them. Its waits (`=>`,
     * FUTURE_WAIT, awaitAll/awaitAny, blocking natives) block the thread in
     * place instead, so no yield ever crosses those C frames. */
    uint32_t nested_call_depth;
    int pending_wait_faulted;
    /* With pending_wait_faulted: the callee's exception, as a
     * kqvm_value_transfer_t* in `.as.u64` (0 when the callee faulted without
     * one). Consumed by kqvm_actor_raise_callee_failure. */
    kqvm_val_t pending_wait_failure;

    /* Non-zero: kqvm_cpu_heap_alloc never collects. Set around a deep copy
     * INTO this CPU's heap, whose partial results no root holds yet. */
    int gc_suspended;

    /* Non-zero: an allocation that fails even after a full collection may
     * COMPACT this heap and retry (src/gc/compact.c), instead of
     * reporting exhaustion. Raised only around code audited to hold no
     * movable heap offset in a C local across its allocations -- whatever
     * it keeps is a root (a stack argument, its reply slot), so pinned, or
     * re-read after the allocation. Anywhere else, compacting would move
     * an object under a C local (compact.h, rule 2). */
    int alloc_may_compact;


    /* Set when an allocation fails while collections are suspended -- where
     * kqvm_cpu_heap_alloc returns 0 WITHOUT flagging exhaustion, because the
     * caller (a deep copy, the serialize decoder) must first abandon its
     * work. The caller then reports the exhaustion itself
     * (kqvm_cpu_signal_heap_exhausted), which lets the instruction be retried
     * after a compaction instead of silently degrading. */
    uint8_t suspended_alloc_failed;

    /* Why the last `deserialize` or image restore of this CPU refused its bytes: a reason of
     * serialize.UnreadableReason (0: it refused for none of them), the type where reading
     * stopped and its field ("" for the value itself). serialize.kq reads it with
     * serialize_last_refusal when it catches the refusal. */
    uint8_t serialize_refusal;
    char serialize_refusal_type[128];
    char serialize_refusal_field[64];

#ifdef KQVM_GC_COMPACT_STRESS
    /* bin/kqvm_compactstress only (Makefile): a compaction falls due every
     * KQVM_GC_COMPACT_STRESS allocations and runs at the next instruction
     * boundary with no nested call below it -- a real safepoint -- so the
     * conformance sweep sees objects move all the time. */
    uint32_t compact_stress_count;
    uint8_t compact_stress_due;
#endif

    /* Delivery target for a NATIVE call's own wait (CALN_IMM's
     * actor_await_all/any, cpu.c) instead of `pending_wait_dest_reg`
     * above -- a native reads/writes its arguments/result via the STACK,
     * never a bytecode register (kqvm_native_read_stack/_write_stack), so
     * there is no `r[dest_reg]` a resolved future's value could safely
     * land in without risking a live, caller-visible register some OTHER
     * in-flight computation still needs across this call. Written by
     * kqvm_actor_registry_complete_reply exactly like `r[dest_reg]` would
     * be, but only when the registered waiter asked for NATIVE delivery
     * (kqvm_actor_registry_register_native_waiter, actor.c) instead of
     * REGISTER delivery (kqvm_actor_registry_register_waiter) -- see
     * kqvm_actor_pending_reply_t.waiter_is_native's own doc comment.
     */
    kqvm_val_t pending_wait_native_value;

    /* Set by kqvm_timer_deliver_timeout (rt_scheduler.c, the deadline of a
     * _timeout await) instead of `pending_wait_faulted` when an internal
     * deadline-wake (KQVM_TIMER_KIND_INTERNAL_WAIT) wins its race against
     * the correlation it was bounding (kqvm_actor_registry_timeout_waiter)
     * -- a TIMEOUT is not a CPU fault (kqvm_actor_resume_message leaves
     * `status` at RUNNING either way, exactly like an ordinary native
     * resume), it is a condition the resumed native itself is expected to
     * turn into a catchable `koloq_actor_exception` throw. Checked (and
     * cleared) by the two _timeout natives themselves on resume, and by
     * kqvm_actor_resume_message for a `=>` whose call_wait_timeout_ms
     * passed (`pending_wait_timeout_ms`, for its message) -- meaningless
     * otherwise.
     */
    int pending_wait_timed_out;
    uint32_t pending_wait_timeout_ms;
    /* what set that limit, which an ActorTimeoutException says: 0 its own delay, 1 the deadline
     * inherited from the chain of callers, 2 the remote default (a wait on another node's actor) */
    uint8_t pending_wait_inherited;
    /* and the actor (or proxy) the wait is on, which the exception names last in its chain */
    uint64_t pending_wait_target;
    /* A sender waiting for room in a bounded mailbox ("wait"): the actor its message waits to
     * enter, which a time limit takes it back from (kqvm_actor_withdraw_queued). */
    uint64_t space_wait_target;

    /* Heap objects C code holds across an allocation: the collector does not
     * scan the C stack, so an object held only in a C local is swept (or
     * moved) by a collection the next allocation runs. Pushed by
     * kqvm_cpu_root_push, marked by kqvm_gc_collect_roots, patched by the
     * compactor -- read the address back with kqvm_cpu_root_get after any
     * allocation. LIFO. */
    uint64_t native_roots[KQVM_MAX_NATIVE_ROOTS];
    size_t native_root_count;

    /* A VM whose frames are not this CPU's FP/SP chain (the
     * frame-register VM, src/core) walks its own roots. When set,
     * kqvm_gc_walk_stack hands the sink to it instead of walking cpu->r[FP]. */
    int (*stack_walk)(struct kqvm_cpu* cpu, void (*sink)(struct kqvm_cpu*, kqvm_type_id_t, uint64_t, void*), void* sink_ctx, void* walk_ctx);
    void* stack_walk_ctx;
    /* The frame-register VM (kqvm_vm_t) running on this CPU, NULL when none runs on it.
     * A native that runs Koloq code (lang.reflect, an FFI callback) asks it
     * through kqvm_nested_find_hook / kqvm_nested_call_hook instead of kqvm_cpu_call_nested. */
    void* vm;

    /* Set by kqvm_cpu_request_yield; consumed at the top of kqvm_cpu_run's
     * dispatch loop, BEFORE fetching the next instruction -- see
     * KQVM_STATUS_YIELDED's own doc comment for why that ordering is what
     * makes resuming a clean no-op.
     */
    int has_pending_yield;

    /* Lazily-built-and-cached per-class vtable, one heap block per
     * class_id, reused across every instance -- a linearly scanned
     * fixed array keyed by class_id, fine at this program scale
     * (a program declares few classes). Built once
     * by CLASS_INIT the first time a given class is instantiated.
     */
    kqvm_type_id_t vtable_cache_class[KQVM_MAX_VTABLE_CACHE];
    uint64_t vtable_cache_addr[KQVM_MAX_VTABLE_CACHE];
    size_t vtable_cache_count;


    /* RTTI ids of base/map.kqa's four `.export required` map types,
     * resolved by name on the first root_map_* native call
     * (src/native/map_natives.c): 0 = not resolved yet, 1 =
     * resolved, -1 = not linked into this program (every map native
     * faults). Zeroed by kqvm_cpu_init_common's memset.
     */
    kqvm_type_id_t map_type_header;
    kqvm_type_id_t map_type_entry;
    kqvm_type_id_t map_type_buckets;
    kqvm_type_id_t map_type_keys;
    int map_types_resolved;
    /* Direct-mapped index over vtable_cache_*, so a hit costs one masked
     * index and one compare instead of scanning it. The scan was 21 entries
     * deep on average in a real program (kqdis: 410,071 lookups, 8.6M
     * compares): a program with many classes fills the cache, and CLASS_INIT
     * hits it once per instantiation. A collision falls through to the scan,
     * which is what keeps this correct.
     *
     * LAST in the struct on purpose: it is 1.25KB, and inserting it in the
     * middle shifted every field after it, which cost 2.7% on `fib` -- a
     * program with no classes at all, so it can only have been the layout.
     */
    kqvm_type_id_t vtable_index_class[KQVM_VTABLE_INDEX_SIZE];
    uint64_t vtable_index_addr[KQVM_VTABLE_INDEX_SIZE];

    /* Set by kqvm_cpu_heap_alloc when the heap is genuinely exhausted (a young
     * collection AND a full one have both run and still nothing fits). Every
     * allocation site degrades to a null result rather than writing at
     * `buf + 0` -- the DATA/POOL section -- so the instruction in flight
     * finishes harmlessly; this is what then STOPS the program instead of
     * letting it carry on producing quietly wrong output. It is read in the
     * `has_pending_yield` branch, which the dispatch loop already tests once
     * per instruction, because a test of its own cost 5 % on `fib` (measured
     * against an otherwise identical binary -- a branch in the hottest loop
     * of the VM is not free).
     *
     * LAST in the struct on purpose, like the vtable index above and for the
     * same measured reason: a byte added mid-struct pushes the hot fields
     * apart and cost 1,3 % on `fib` before being moved here. */
    uint8_t heap_exhausted;
    /* Set by a call that would leave SP under the stack limit
     * (kqvm_cpu_check_stack): the loop faults at its next test, as for the
     * heap. After `heap_exhausted`, for the same reason it is last. */
    uint8_t stack_exhausted;
    /* Set with the fault of a CALN_IMM whose id no module of this VM has
     * main names the id. Last, as the flags above. */
    uint8_t unknown_native;
    /* The id of the native whose CALN_IMM faulted, for main's message. */
    uint32_t fault_native_id;
    /* Set by os.exit from the root with its HALT (os_natives.c): the program asked to end
     * at once, so main does not wait for the actors -- one blocked in a native `accept`
     * would keep the process alive. Last, as the flags above. */
    uint8_t exit_requested;
    /* Set by the signal manager's thread when a signal this CPU's code asked to be interrupted
     * by (os.signal.interrupt) arrives; read and cleared by the interpreter at a call and at a
     * taken backward jump, which then raises os.signal.InterruptedException (koloq-repl's Ctrl-C, R3).
     * Written by another thread: through KQVM_FLAG_LOAD / KQVM_FLAG_STORE only. Last, as the
     * flags above. */
    uint8_t interrupt_pending;
    /* The last call was refused by the node's arrival policy, not by a full mailbox: what
     * kqvm_actor_throw_mailbox_full raises then (ArrivalRefusedException). */
    uint8_t arrival_refused;
    /* The message faulted past its longest (KQVM_INTERRUPT_DEADLINE): what its supervision and its
     * waiting caller are told. Cleared as a message begins. */
    uint8_t deadline_exceeded;
    /* The longest a message of this actor may run (0: no bound), set at its spawn from its class's
     * (kqvm_actor_registry_set_max_message); and when its message began, on kqvm_clock_monotonic_ns,
     * written by its worker as a message begins and read by the watchdog (relaxed). The interpreter
     * checks both before it faults on KQVM_INTERRUPT_DEADLINE: a flag raised for a message that ended
     * meanwhile is dropped. */
    uint64_t max_message_ns;
    uint64_t message_started_ns;
    /* The call context and the cancellation token of the message this CPU runs (call_context.h), a
     * reference held on each, NULL for none: what the messages it sends carry. Set as a message
     * leaves the mailbox, under the actor's mailbox_mutex, which a cancellation from another
     * thread takes to read it. */
    struct kqvm_call_context* call_ctx;
    struct kqvm_cancel_token* call_token;
/* interrupt_pending's values: 1 raises os.signal.InterruptedException; KQVM_INTERRUPT_STOP ends the
 * actor's message without a handler (lang.actor.stop); KQVM_INTERRUPT_DEADLINE faults it, past the
 * longest its class lets a message run (the watchdog, kqvm_actor_registry_set_max_message) */
#define KQVM_INTERRUPT_STOP 2
#define KQVM_INTERRUPT_DEADLINE 3
    /* The cause of the last native's failure, for os_error: a kind of pal.h's PAL_OSERR_*
     * and the system's own code. A native that can fail on a system call clears it when it
     * starts and fills it right after the call fails, on the thread that made it (a worker's
     * for a blocking native, while this CPU waits for it). */
    int32_t os_error_kind;
    int32_t os_error_code;

#if KQVM_ENABLE_PROFILE
    /* kqvm-prof, sampled: bytes until this CPU's next allocation sample (profile.h's
     * KQVM_PROFILE_ALLOC tests it inline: no thread-local read per allocation). Only in the
     * profiler's binary: kqvm's layout is unchanged. */
    uint64_t prof_alloc_left;
    /* the allocation sample in progress: its birthplace (a site + 1, 0: none) and the bytes it
     * stands for, given to the object KQVM_PROFILE_ALLOCATED sees allocated */
    uint32_t prof_alloc_site;
    uint64_t prof_alloc_weight;
    uint64_t prof_alloc_seed;            /* its intervals' random draw */
#endif
    /* The StringBuilder's byte-array type as this CPU last checked it in full (text_natives.c,
     * kqvm_text_buf_view): the type id its header stores (0: none yet) and what kqvm_array_load
     * resolved it to. An append then reads a matching header directly, without the three RTTI
     * lookups. Per CPU, not per thread: a thread-local read is a call under macOS. */
    uint32_t text_buf_type_raw;
    kqvm_type_id_t text_buf_array_type;
    kqvm_type_id_t text_buf_element_type;
} kqvm_cpu_t;

/* 1 when `cpu`'s message has run past its longest (max_message_ns, from message_started_ns, on
 * kqvm_clock_monotonic_ns); 0 without a bound. */
int kqvm_cpu_message_overdue(const kqvm_cpu_t* cpu);

/* The interpreter's KQVM_INTERRUPT_DEADLINE, out of its loop: 1 when the message is overdue -- the
 * fault recorded (deadline_exceeded, fault_opcode), the loop returns KQVM_STATUS_FAULTED --; 0
 * when the flag was raised for a message that ended meanwhile, dropped. */
int kqvm_cpu_deadline_fault(kqvm_cpu_t* cpu);
/* The limit of a wait of `cpu`, in ms (0: none): the shorter of its own `own_ms` (0: none) and what
 * is left of the deadline of the message it runs (call_deadline_ns), at least 1 ms when that has
 * passed. No setting lengthens it (2.4 r. 3). */
uint32_t kqvm_cpu_call_limit_ms(const kqvm_cpu_t* cpu, uint32_t own_ms);

/* Initializes `cpu` over `mem` and `rtti`: its registers empty, its stack
 * empty, running. The frame-register VM (vm.h) runs the code. */
void kqvm_cpu_init(kqvm_cpu_t* cpu, kqvm_mem_t* mem, const kqvm_rtti_table_t* rtti);

/* Allocates `payload_size` bytes tagged `type_id`, exactly like
 * kqvm_heap_alloc (same 0-on-exhaustion contract, so every existing
 * 0-check at a call site keeps working unchanged), but retries through
 * a real GC cycle instead of giving up outright. This is the real
 * allocation entry point every opcode handler should call instead of
 * kqvm_heap_alloc directly -- it needs `cpu` (for root scanning) rather
 * than just `kqvm_mem_t*`, which kqvm_heap_alloc deliberately still
 * doesn't take (see memory.h) so the allocator itself stays usable
 * without a full CPU (as every existing gc/gc.c and gc/trace.c unit
 * test already does).
 *
 * Allocation policy: 1)
 * if auto-collection is enabled and the young threshold was already
 * reached (by an EARLIER allocation), collect young BEFORE attempting
 * this one -- collecting here, never right after a successful
 * allocation, is what keeps a not-yet-stored fresh object from being
 * swept by its own trigger; 2) attempt the allocation; 3) on failure,
 * young-collect and retry; 4) on failure again, a full collect (and,
 * where alloc_may_compact allows, a compaction) and retry; 5) on failure again,
 * return 0 -- genuinely out of memory.
 */
size_t kqvm_cpu_heap_alloc(kqvm_cpu_t* cpu, uint32_t type_id, size_t payload_size);

/* Reports heap exhaustion for the instruction in flight, as a failed
 * kqvm_cpu_heap_alloc does: the loop stops at its next test -- or retries the
 * instruction after a compaction, when it can be re-run. */
void kqvm_cpu_signal_heap_exhausted(kqvm_cpu_t* cpu);
/* Whether the native `id` may run twice (reads only, builds its result): after a compaction,
 * a call of it that exhausted the heap is run again (cpu.c; the frame-register VM too). */
int kqvm_native_is_pure(uint32_t id);
/* Whether this VM has the native `id` (native_ids.c, written from the natives' dispatchers by
 * tools/gen_native_ids.sh): the load-time verifier refuses a call to one it has not (V-N1). */
int kqvm_native_known(uint32_t id);

/* Reports a stack overflow for the call in flight: the loop faults at its
 * next test. Nothing was written under the stack: the limit is a guard above
 * its base. */
void kqvm_cpu_signal_stack_exhausted(kqvm_cpu_t* cpu);

/* Returns (building and caching on first use, per-CPU) the vtable address
 * for `class_id` -- installs it at a fresh instance's own offset-0 slot
 * the same way CLASS_INIT_REG_IMM/ACTOR_SPAWN already do. Declared here
 * (not just static to cpu.c) since native code that constructs a class
 * instance from scratch (e.g. lang.rtti's own TypeInfo/FieldInfo/
 * MethodInfo wrapper objects) needs it too, the same "shared
 * with src/native/ files" convention kqvm_array_create/kqvm_cpu_heap_alloc
 * already follow.
 */
uint64_t kqvm_cpu_get_or_build_vtable(kqvm_cpu_t* cpu, kqvm_type_id_t class_id);

/* Allocates and fully initializes (vtable installed via
 * kqvm_cpu_get_or_build_vtable, same path CLASS_INIT_REG_IMM/ACTOR_SPAWN
 * use) a fresh, empty instance of `class_id`. 0 on failure (unregistered
 * class id or allocation failure). Declared here (not static to any one
 * src/native/ file) since more than one module needs to construct a
 * class instance from scratch, entirely from native code: `lang.rtti`'s
 * own TypeInfo/FieldInfo/MethodInfo wrapper objects, and `serialize`'s
 * own decoder reconstructing an arbitrary class instance from a byte
 * stream.
 */
/* Model B: writes the hidden words of a fresh instance (rtti.h, kqvm_rtti_hidden_words). */
void kqvm_cpu_write_hidden_words(const kqvm_rtti_table_t* rtti, kqvm_mem_t* mem, uint64_t addr, kqvm_type_id_t class_id);
uint64_t kqvm_cpu_new_class_instance(kqvm_cpu_t* cpu, kqvm_type_id_t class_id);

/* The tag `alloc R, T` gives R. Always an address; for a T
 * stored by value (struct, tuple, variant, enum) or a scalar it is
 * `pointer<T>` -- a register never holds the bytes of a T -- and for a
 * reference type (class, array, string, map...) it is T itself, the
 * language having no other value of a T than its object's address. A
 * program that registers no `pointer<T>` (hand-written KQA) keeps the tag
 * T: the consumers accept both forms. Here, not
 * static to cpu.c, since the frame-register VM's `newobj` (src/core) tags
 * its slots the same way. */
static inline kqvm_type_id_t kqvm_cpu_alloc_tag(const kqvm_cpu_t* cpu, kqvm_type_id_t type_id) {
    if (type_id >= KQVM_USER_TYPE_ID_START && !kqvm_rtti_is_value_composite(cpu->rtti, type_id) &&
        !kqvm_rtti_is_enum(cpu->rtti, type_id)) {
        return type_id;
    }
    if (type_id == KQVM_TYPE_STRING || type_id == KQVM_TYPE_STR_VALUE || type_id == KQVM_TYPE_ADDRESS) {
        return type_id; /* references, though primitive ids */
    }
    kqvm_type_id_t ptr = kqvm_rtti_pointer_to(cpu->rtti, type_id);
    return ptr != 0 ? ptr : type_id;
}


/* ---- Array view, shared with src/native/ files ----------------------------
 * A loaded view of a heap-resident array (fixed or dynamic) -- see cpu.c's
 * own doc comment right above kqvm_array_load's definition for the full
 * on-heap layout (INLINE vs. INDIRECT). `elements_off` is where element 0
 * starts; element `i` is at `elements_off + i * elem_size`. Declared here
 * (not local to cpu.c) because native modules that consume/produce arrays
 * (`text`'s `encode_utf8`/`decode_utf8`/`join`, ...) need it too.
 */
typedef struct kqvm_array_view {
    uint32_t size;
    uint32_t capacity;
    kqvm_type_id_t array_type;
    kqvm_type_id_t element_type;
    size_t elem_size;
    uint64_t elements_off;
    int is_indirect;
} kqvm_array_view_t;

/* The synthetic return address planted under a frame this VM enters from C
 * rather than from a CALL: an actor message handler, and `lang.ffi`'s
 * callback trampoline. RET writes it back into `cpu->pc`, so the driving loop
 * can recognise "this call is over" by comparing against it. NULL is a value
 * no real `cpu->pc` can take -- a loaded program's text base is never NULL --
 * so the sentinel lives in the address space `cpu->pc` actually lives in
 * and can never collide with a real return address.
 */
/* One live call frame, as both `lang.rtti.stack_trace()` and an exception's
 * own throw-site capture see it. `fn_name` is already demangled. */
typedef struct kqvm_call_frame {
    uint64_t fn_offset;
    uint64_t call_offset;
    uint64_t fp;
    char fn_name[256];
} kqvm_call_frame_t;

/* Materialises captured frames as an `array<stack_trace_entry, 0>`. Returns 0
 * only if the array itself could not be allocated. */
int kqvm_cpu_build_stack_trace_array(kqvm_cpu_t* cpu, const kqvm_call_frame_t* frames,
                                     uint32_t count, kqvm_type_id_t array_type_id,
                                     kqvm_val_t* out);

/* An independent deep copy of `v`'s object graph, allocated in `dst_cpu`'s
 * heap. Serves both `clone` (same heap) and the actor boundary (another
 * actor's heap) -- see deepcopy.c for why this VM must copy where the
 * reference does not. Sharing and cycles are preserved; an actor instance is
 * never duplicated; a value that names no heap object is returned unchanged.
 * An allocation failure is reported in `*failed` (the result is then `v`). */
kqvm_val_t kqvm_deep_copy_value_ex(kqvm_cpu_t* src_cpu, kqvm_cpu_t* dst_cpu, kqvm_val_t v, int* failed);
/* What a deep copy does with an object of an exclusive class (rtti.h, kqvm_rtti_is_exclusive):
 * PLAIN copies it, CLONE refuses it (the copy fails, `why` names the class and the field it was
 * reached through: CloneException), MOVE copies it and then empties the original (its fields zero,
 * a class's vtable word kept): the transfer of a value to an actor, how `mov` gives it away. A
 * `transient` field is left zero in every copy; with `rebuilt`, the copies of classes that have
 * such fields are listed (in `dst_cpu`'s heap, a malloc'd array the caller frees), for their
 * `Class@__init_transient__` to run where they now live. */
/* FREEZE copies into the frozen region (frozen.h): it refuses what CLONE refuses, and what no
 * actor can share -- an actor, an actor reference, a function value; it keeps what a `transient`
 * field holds (kqvm_frozen_value freezes a `clone` of a value that has such fields, whose
 * initializers ran), refused like any value. */
enum { KQVM_COPY_PLAIN = 0, KQVM_COPY_CLONE = 1, KQVM_COPY_MOVE = 2, KQVM_COPY_FREEZE = 3 };

/* What `clone`, `freeze`, `serialize` and a copy to another actor's heap may hold, at any depth
 * (language specification 10.7): one table for the VM's two judges, the deep copy and
 * `serialize` (deepcopy.c). The compiler applies the same table where the declared types show the
 * value; the VM judges what they hide -- a subclass reached through its base, an interface, a
 * reflection box. kqvm_portable_kind gives the kind of a value by its type (KQVM_HELD_PLAIN for
 * anything the table allows everywhere); kqvm_portable_refuses says whether `op` refuses that kind.
 * A function value stored as the tuple `__kq_funcobj` is KQVM_HELD_FUNCTION too: its caller, which
 * knows the tuple, says so. An image writes actors and function values by their names: it is not
 * `serialize`, and does not ask. */
enum {
    KQVM_HELD_PLAIN = 0,
    KQVM_HELD_EXCLUSIVE,   /* an object of an exclusive class */
    KQVM_HELD_ACTOR,       /* an actor: a reference typed by an actor class */
    KQVM_HELD_ACTOR_REF,   /* a reference typed `Actor` or by an actor interface */
    KQVM_HELD_FUNCTION,    /* a function value */
    KQVM_HELD_FUTURE,      /* a future: the id of a call its actor awaits */
    KQVM_HELD_POINTER,     /* a pointer other than a map's (a map is a value) */
    KQVM_HELD_KINDS
};
enum { KQVM_PORTABLE_CLONE = 0, KQVM_PORTABLE_FREEZE, KQVM_PORTABLE_SERIALIZE, KQVM_PORTABLE_CROSS, KQVM_PORTABLE_OPS };
int kqvm_portable_kind(kqvm_cpu_t* cpu, kqvm_type_id_t type_id);
int kqvm_portable_refuses(int kind, int op);
kqvm_val_t kqvm_deep_copy_value_mode(kqvm_cpu_t* src_cpu, kqvm_cpu_t* dst_cpu, kqvm_val_t v, int mode, int* failed,
                                   char* why, size_t why_size, uint64_t** rebuilt, uint32_t* rebuilt_count);
/* The same; with `region_refs`, the addresses of the frozen region the copy shares (a malloc'd
 * array the caller frees): what a new frozen value holds of older ones. */
kqvm_val_t kqvm_deep_copy_value_region_refs(kqvm_cpu_t* src_cpu, kqvm_cpu_t* dst_cpu, kqvm_val_t v, int mode, int* failed,
                                          char* why, size_t why_size, uint64_t** rebuilt, uint32_t* rebuilt_count,
                                          uint64_t** region_refs, uint32_t* region_ref_count);
/* `clone v` in `cpu`'s heap, as the CLONE opcode makes it: the copies' `transient` fields given
 * again by their initializers, the collections suspended meanwhile. `failed` set when it could
 * not (out of heap, refused: `why`), or an initializer threw. */
kqvm_val_t kqvm_vm_clone_value(kqvm_cpu_t* cpu, kqvm_val_t v, int* failed, char* why, size_t why_size);

/* The arrays inside a copied value (deepcopy.c): copying a
 * value copies every array it holds. kqvm_copy_arrays_in_value replaces each
 * array held by the value composite whose bytes are at `host` with its copy;
 * kqvm_copy_arrays_in_elements does it for each element of the array at
 * `arr`. Both under gc_suspended, returning KQVM_ARRCOPY_OK, KQVM_ARRCOPY_HEAP
 * (an allocation failed: drop the value, retry after a compaction) or
 * KQVM_ARRCOPY_TOO_DEEP (types nested beyond the walker's bound).
 * kqvm_copy_elements_hold_arrays: whether an array of `element_type` needs
 * the second (its elements are arrays, or composites holding one). */
enum { KQVM_ARRCOPY_TOO_DEEP = -1, KQVM_ARRCOPY_HEAP = 0, KQVM_ARRCOPY_OK = 1 };
int kqvm_copy_arrays_in_value(kqvm_cpu_t* cpu, uint8_t* host, kqvm_type_id_t type_id);
int kqvm_copy_arrays_in_elements(kqvm_cpu_t* cpu, uint64_t arr);

/* A value in transit between two actors, held in a private heap of its own
 * so that neither side's heap is touched by the other side's thread: the
 * sender copies into it on ITS thread (capture), the receiver copies out of
 * it on ITS thread (release). Used for a callee's exception crossing a
 * `=>`/`~>`/awaitAll boundary. */
typedef struct kqvm_value_transfer kqvm_value_transfer_t;
kqvm_value_transfer_t* kqvm_value_transfer_capture(kqvm_cpu_t* src_cpu, uint64_t addr);
/* Copies the value into `dst_cpu`'s heap and frees the transfer. Returns the
 * copy's address, 0 if the copy failed. */
uint64_t kqvm_value_transfer_release(kqvm_value_transfer_t* t, kqvm_cpu_t* dst_cpu);

/* At the end of the program, on the root's CPU: reports each future never
 * awaited whose handler failed (spec 11.4); returns how many. */
int kqvm_cpu_report_unawaited_failures(kqvm_cpu_t* cpu);
/* An actor reading a global that holds an object of the root's heap gets a deep copy of it in
 * its own heap (`*v` the value read, of `read_type`, at the global's `addr`; cpu.c): 1 when `*v`
 * is ready (untouched when nothing is to copy), 0 when the actor's heap ran out mid-copy. */
int kqvm_actor_import_global(kqvm_cpu_t* cpu, size_t addr, kqvm_type_id_t read_type, kqvm_val_t* v);
/* A cycle of waits (spec 11.3 rule 4): each actor of it busy in a handler that
 * waits for the next, so none would ever answer -- what kqvm_actor_registry_begin_wait
 * reports; raised as ActorException naming it ("deadlock: A -> B -> A") in the CPU whose
 * wait would close it, through the CPU's throw (cpu.c): 1 = a handler takes it,
 * 0 = the CPU has stopped (the frame-register VM raises it again through its own tries). */
typedef struct kqvm_wait_cycle {
    uint64_t path[64];
    size_t len;
} kqvm_wait_cycle_t;
int kqvm_actor_throw_deadlock(kqvm_cpu_t* cpu, const kqvm_wait_cycle_t* cycle, uint8_t opcode);
void kqvm_value_transfer_free(kqvm_value_transfer_t* t);
/* A transfer to build a value in: an empty transit heap of `heap` bytes over `globals`, typed by
 * `rtti`, its CPU's collections suspended (a value that came from another node is read there).
 * Freed by kqvm_value_transfer_free, or handed out by kqvm_value_transfer_finish. NULL when out of
 * memory. */
kqvm_value_transfer_t* kqvm_value_transfer_blank(const kqvm_rtti_table_t* rtti, const kqvm_globals_t* globals, size_t heap);
kqvm_cpu_t* kqvm_value_transfer_cpu(kqvm_value_transfer_t* t);
/* The value `v`, of `t`'s heap, in transit: `t` as its transfer -- or, for a value that holds
 * nothing of a heap (a primitive), `v` itself, `t` freed; a frozen value is then held in transit
 * until it is opened or dropped, as kqvm_value_transfer_wrap holds it. */
kqvm_val_t kqvm_value_transfer_finish(kqvm_value_transfer_t* t, kqvm_val_t v);
/* The transit heaps kept for later transfers: their mutex made (once, before any actor runs:
 * kqvm_actor_registry_init), and the heaps kept let go (kqvm_actor_registry_destroy). */
void kqvm_value_transfer_pool_init(void);
void kqvm_value_transfer_pool_release(void);

/* Values in transit carry this tag, never a real type (type ids stop below
 * KQVM_USER_TYPE_ID_START + KQVM_TYPE_TABLE_MAX; 0xFFFFFFFF is a free heap block's):
 * `.as.u64` is the kqvm_value_transfer_t*, which
 * remembers the value's own tag. Arguments of an actor message and replies
 * travel this way (doc/vm/dev/15-actors.md, 15.12). */
#define KQVM_TYPE_TRANSFER ((kqvm_type_id_t)0xFFFFFFFEu)
/* On the SENDER's thread: `v` itself when it references nothing in
 * `src_cpu`'s heap (a primitive, an actor id, a pool literal), else a
 * KQVM_TYPE_TRANSFER value holding a private copy of it. */
kqvm_val_t kqvm_value_transfer_wrap(kqvm_cpu_t* src_cpu, kqvm_val_t v);
/* On the RECEIVER's thread: `v` itself unless it is in transit, else its
 * copy in `dst_cpu`'s heap. `consume` frees the transfer. */
kqvm_val_t kqvm_value_transfer_open(kqvm_cpu_t* dst_cpu, kqvm_val_t v, int consume);
/* The same, listing the copies of classes with `transient` fields (a malloc'd array the caller
 * frees): their `Class@__init_transient__` run on this CPU once a frame is there
 * (kqvm_vm_init_transients_on). */
kqvm_val_t kqvm_value_transfer_open_rebuilt(kqvm_cpu_t* dst_cpu, kqvm_val_t v, int consume, uint64_t** rebuilt,
                                          uint32_t* rebuilt_count);
/* Gives again the `transient` fields of the objects a copy rebuilt in `cpu`'s heap (their classes'
 * `Class@__init_transient__`, parents first), the collections suspended meanwhile. 0 when one of
 * them raised (the exception left uncaught on the CPU). */
int kqvm_vm_init_transients_on(kqvm_cpu_t* cpu, const uint64_t* objects, uint32_t count);
/* On the SENDER's thread, for a call it waits for: `v` lent rather than copied -- the receiver
 * copies it from `src_cpu`'s heap when the message opens (kqvm_value_transfer_open_arg), one copy
 * where a transfer makes two; noted in `src_cpu->lent`. As kqvm_value_transfer_wrap when `v`
 * references nothing of the heap, or when no loan can be made. */
kqvm_val_t kqvm_value_transfer_lend(kqvm_cpu_t* src_cpu, kqvm_val_t v);
/* On the RECEIVER's thread, a message opening its own argument `v`: a loan copied straight from
 * its lender's heap; NONE when it found no room (still lent, for a second try), or when the copy
 * was refused (`dst_cpu->crossing_refused` says why). Otherwise as kqvm_value_transfer_open_rebuilt,
 * the transfer kept. */
kqvm_val_t kqvm_value_transfer_open_arg(kqvm_cpu_t* dst_cpu, kqvm_val_t v, uint64_t** rebuilt, uint32_t* rebuilt_count);
/* On the CALLEE's thread, its reply `v` copied straight into the heap of `dst_cpu`, which waits for
 * it and runs nothing meanwhile (the caller holds it: kqvm_actor_registry_begin_fill): one copy where
 * a transfer makes two. A KQVM_TYPE_TRANSFER that only `dst_cpu` opens, at once; a transfer as
 * kqvm_value_transfer_wrap makes it when `dst_cpu` has no room (opened there after a collection);
 * NONE when the copy was refused (`src_cpu->crossing_refused` says why). */
kqvm_val_t kqvm_value_transfer_place(kqvm_cpu_t* src_cpu, kqvm_cpu_t* dst_cpu, kqvm_val_t v);
/* The lender, before it runs again after its wait (whatever ended it): each loan the message did
 * not open is taken back -- copied into a transit heap, which the message still to run opens. */
void kqvm_cpu_settle_lent(kqvm_cpu_t* cpu);
/* Frees `v`'s transfer, if it is in transit. */
void kqvm_value_transfer_drop(kqvm_val_t v);
/* An independent copy of an in-transit `v` (itself otherwise). */
kqvm_val_t kqvm_value_transfer_dup(kqvm_val_t v);

int kqvm_array_load(kqvm_cpu_t* cpu, uint64_t header, kqvm_array_view_t* view);
/* Doubles the capacity of the dynamic array at `header` (its elements move);
 * `view` is reloaded. 0 when the heap is exhausted (the array is untouched). */
int kqvm_array_grow(kqvm_cpu_t* cpu, uint64_t header, kqvm_array_view_t* view);
/* Grows the capacity of the dynamic array at `header` to `want` elements at once (nothing when it
 * holds that many): 0, nothing done, for a fixed array or a heap without room. */
int kqvm_array_reserve(kqvm_cpu_t* cpu, uint64_t header, kqvm_array_view_t* view, uint32_t want);
int kqvm_array_create(kqvm_cpu_t* cpu, kqvm_type_id_t array_type, uint32_t size,
                      uint32_t capacity, int is_dynamic, kqvm_val_t* out);

/* Finds an already-registered DYNAMIC array<T> type in `rtti` whose element
 * type is `elem_type_id` -- used by any native that must materialize a
 * fresh dynamic array result (a real compiled caller's own signature
 * guarantees one is registered; see each caller's own doc comment for
 * whether a missing one is treated as a fault or a graceful ADDRESS-0
 * fallback).
 */
int kqvm_find_dynamic_array_type(const kqvm_rtti_table_t* rtti, kqvm_type_id_t elem_type_id,
                                 kqvm_type_id_t* out_type_id);

/* A native's result: a new array<uint8,0> holding a copy of `data` (`len`
 * bytes), in *out. Exhaustion may COMPACT the heap (cpu.h,
 * alloc_may_compact), so a large result fits a fragmented heap whose free
 * bytes suffice. The caller's contract: `data` is NOT in the
 * VM heap (a file read, a C buffer), and the caller holds no heap offset in
 * a C local that it uses after this call -- its arguments are read from the
 * stack again, if at all. Returns 0 when no array type is registered or the
 * heap is exhausted even so. */
int kqvm_native_new_byte_array(kqvm_cpu_t* cpu, const uint8_t* data, size_t len, kqvm_val_t* out);

/* Calls the Koloq function at `target` from inside a native and runs it to
 * completion on this CPU: return slot of `ret_type` (0 = none), `args`
 * pushed last-to-first, `self_addr` when `has_self`, then a sentinel return
 * address. `*out_ret` receives the returned value (a value composite as a
 * fresh heap copy). PC/SP/FP are restored. Returns 0 when the callee
 * faulted or halted (see cpu->status). reflect's invoke/call/create and an
 * FFI callback both go through it. */
/* The nested call on the frame-register VM (src/core): a function found by its
 * symbol ("Class@method_<sig>", a free function's name) with the types of its parameters, then
 * called in a window above the current frame, as a message is. Both hooks are set by kqvm when
 * it binds to its CPU (`cpu->vm`), NULL otherwise, so that bin/kqvm links without core. */
#define KQVM_NESTED_MAX_PARAMS 16
typedef struct kqvm_nested_target {
    uint64_t fnref;                                     /* KQVM_FNREF(module, index) */
    uint32_t param_count;                               /* parameter records, `self` included for a method */
    kqvm_type_id_t param_types[KQVM_NESTED_MAX_PARAMS];
    kqvm_type_id_t return_type;                          /* KQVM_TYPE_NONE: none */
} kqvm_nested_target_t;
typedef int (*kqvm_nested_find_fn)(struct kqvm_cpu* cpu, const char* symbol, kqvm_nested_target_t* out);
typedef int (*kqvm_nested_call_fn)(struct kqvm_cpu* cpu, uint64_t fnref, int has_self, uint64_t self_addr,
                                   const kqvm_val_t* args, size_t nargs, kqvm_type_id_t ret_type, kqvm_val_t* out_ret);
extern kqvm_nested_find_fn kqvm_nested_find_hook;
/* The same, scoped by a load: `lib` searched first (a class's methods: the load that defines
 * it), or `lib` alone with `only` (lang.dynlib's Module.call); `lib` NULL is the search of
 * kqvm_nested_find_hook -- the program, then each load in its order. */
struct kqvm_dynlib;
typedef int (*kqvm_nested_find_in_fn)(struct kqvm_cpu* cpu, const struct kqvm_dynlib* lib, int only,
                                     const char* symbol, kqvm_nested_target_t* out);
extern kqvm_nested_find_in_fn kqvm_nested_find_in_hook;
/* The frames of the frame-register VM running on `cpu`, innermost first then the VM's root
 * ("unknown"), as kqvm_capture_call_frames gives the CPU's (`lang.rtti.stack_trace()` under
 * kqvm); set by kqvm with the other hooks, NULL otherwise. */
typedef uint32_t (*kqvm_vm_frames_fn)(struct kqvm_cpu* cpu, struct kqvm_call_frame* out, uint32_t max);
extern kqvm_vm_frames_fn kqvm_vm_frames_hook;
/* The frames of the frame-register VM running on `cpu`, oldest first, for an image of its stack:
 * `frame` per frame -- its function's name, the word it is at and its slots (`slot_count` of
 * them, 16 bytes each: a tag u32, a word u32, the value u64) --, then `value` per live value of
 * it -- its slot, its type and the address of its bytes, as the collector reads them. Set by kqvm
 * with the other hooks, NULL otherwise; 0 when there is no frame. */
typedef void (*kqvm_vm_frame_sink_t)(void* ctx, const char* function, uint32_t word, const void* slots,
                                    uint32_t slot_count);
typedef void (*kqvm_vm_value_sink_t)(void* ctx, uint32_t slot, kqvm_type_id_t type_id, uint64_t addr);
typedef int (*kqvm_vm_stack_each_fn)(struct kqvm_cpu* cpu, kqvm_vm_frame_sink_t frame, kqvm_vm_value_sink_t value,
                                    void* ctx);
extern kqvm_vm_stack_each_fn kqvm_vm_stack_each_hook;
/* The signals the method named `method` of the class `class_type` receives (`handles`: the
 * receivers tables `RCVR` of the program and of its libraries), at most `cap`: each the type
 * that declares it, in `types`, and its rank, in `ranks`; their count. Set by kqvm with the other
 * hooks (`lang.rtti`'s MethodInfo.handled_signals), NULL otherwise. */
typedef uint32_t (*kqvm_vm_handled_fn)(struct kqvm_cpu* cpu, kqvm_type_id_t class_type, const char* method,
                                      kqvm_type_id_t* types, uint32_t* ranks, uint32_t cap);
extern kqvm_vm_handled_fn kqvm_vm_handled_hook;
extern kqvm_nested_call_fn kqvm_nested_call_hook;

/* Loads (or shares) the `.kqd` named `name` and runs its init once, nested
 * on this CPU -- DL_OPEN and lang.dynlib.load. `*out_status` receives the
 * load status (a kqvm_dynlib_status_t) and `*out_id` the handle id when it
 * is KQVM_DYNLIB_OK. Returns 0 only when the init faulted or halted (see
 * cpu->status); a load that merely failed returns 1 with its status. */
int kqvm_cpu_dynlib_open(kqvm_cpu_t* cpu, const char* name, uint32_t* out_id, int* out_status);

/* Drops one reference to the library `handle`; at zero runs its fini (if
 * its init ran) nested on this CPU, then unloads it. `*out_result` is 1
 * when it was actually unloaded. Returns 0 only when the fini faulted or
 * halted -- DL_CLOSE and lang.dynlib's unload. */
int kqvm_cpu_dynlib_close(kqvm_cpu_t* cpu, uint64_t handle, int32_t* out_result);

/* The global at `addr`: the program's, else a loaded library's. When
 * `out_rtti` is non-NULL it receives the table that describes it. */
const kqvm_global_desc_t* kqvm_cpu_find_global(kqvm_cpu_t* cpu, uint64_t addr, const kqvm_rtti_table_t** out_rtti);

/* Requests that `cpu` suspend at the next instruction boundary: the
 * CURRENTLY EXECUTING opcode handler still finishes normally (this does
 * NOT abort mid-instruction), but kqvm_cpu_run returns KQVM_STATUS_YIELDED
 * before fetching whatever would come next. Nothing about `cpu`'s state
 * is saved specially -- registers/PC/stack/try-stack are already
 * exactly where a normal instruction boundary leaves them, which is the
 * whole point (kqvm_cpu_t already IS a complete continuation -- see
 * KQVM_STATUS_YIELDED). Intended to be called from inside an opcode
 * handler that needs to suspend this actor's execution and hand control
 * back to a scheduler: ACTOR_CALL_WAIT/FUTURE_WAIT, the awaitAll/awaitAny
 * natives (and their timeout variants), and kqvm_cpu_blocking_start.
 */
/* `wake_id`: the correlation by which lang.actor.stop ends this wait (kqvm_actor_t.wait_wake_id). */
void kqvm_cpu_request_yield(kqvm_cpu_t* cpu, uint64_t wake_id);

/* ---- Generic "blocking native call" helper (the blocking-region
 * design; `sys_sleep` is its simplest user).
 *
 * The problem this solves is NOT a blocking call deadlocking a
 * stop-the-world GC across actors sharing ONE process-global heap
 * (the hazard of a shared-heap design) -- this VM gives every actor
 * its OWN private `kqvm_mem_t`
 * and every GC collection (`kqvm_gc_collect_young`/`_mature`/`_old`/
 * `_all`, gc.c/trace.c) only ever touches the ONE `cpu->mem` it was
 * called with, so there is no shared mutator registry to exempt a
 * thread from at all (confirmed by reading every collection entry
 * point -- none acquire a cross-actor lock or wait on anything). The
 * real hazard here is narrower: `kqvm_scheduler_t`'s own worker pool
 * multiplexes MANY actors onto a SMALL, fixed set of OS threads
 * (`kqvm_scheduler_worker_main`) -- a native that blocks its calling
 * thread indefinitely (waiting on stdin, a file lock, a subprocess,
 * raw terminal input) starves every OTHER actor sharing that worker,
 * not a deadlock but real, unbounded latency for everyone else.
 *
 * The fix reuses ACTOR_CALL_WAIT/FUTURE_WAIT/`actor_await_all`/`_any`'s
 * OWN yield/resume continuation machinery rather than inventing a second one: a blocking
 * native runs the ACTUAL blocking work on a fresh, detached background
 * thread (pal_thread_create_detached) instead of the calling worker
 * thread, mints an ordinary correlation id
 * (kqvm_actor_registry_new_correlation_id) for it exactly like
 * ACTOR_CALL_ASYNC does for a real future, and registers as a NATIVE
 * waiter on it (kqvm_actor_registry_register_native_waiter) -- the
 * SAME delivery path `actor_await_any_worker` already uses, just with
 * no OTHER actor's reply on the other end, only this background
 * thread's own eventual `kqvm_actor_registry_resolve_reply`/
 * `_fail_reply` call. `TARGET(CALN_IMM)` (cpu.c) ALREADY rolls `pc`
 * back to re-execute the whole CALN_IMM instruction on ANY native-
 * requested yield, regardless of which native -- nothing about that
 * mechanism needed to change for this to work; a blocking native's own
 * body just has to check for a resume the same way `actor_await_any_
 * worker` already does.
 *
 * A blocking-capable native's own body follows this fixed shape:
 *
 *   static int kqvm_native_whatever(kqvm_cpu_t* cpu) {
 *       if (kqvm_cpu_blocking_resume(cpu, KQVM_NATIVE_ID_WHATEVER)) {
 *           return 1; // reply (if any) already written -- nothing else to do
 *       }
 *       size_t d0;
 *       kqvm_val_t arg = kqvm_native_read_stack(cpu, 0, &d0);
 *       my_ctx_t* ctx = pal_alloc(sizeof(*ctx));   // filled from `arg`
 *       return kqvm_cpu_blocking_start(cpu, KQVM_NATIVE_ID_WHATEVER, 1, d0, my_work_fn, ctx);
 *   }
 *
 * `kqvm_cpu_blocking_start` itself picks the right mechanism the same
 * way `kqvm_actor_wait_for_correlation` (rt_hooks.c) already does for
 * ACTOR_CALL_WAIT/FUTURE_WAIT: no concurrent scheduler, or this is
 * root's own CPU (`self_actor == NULL`, nothing else multiplexed onto
 * its OS thread) -- call `work` synchronously, right here, no thread
 * spawned at all, exactly as safe as it always was; a real worker-
 * dispatched actor -- spawn the background thread and yield.
 *
 * `work`'s own `ctx` is ALWAYS owned by `work` itself (freed there, on
 * whichever thread ends up actually calling it -- the synchronous path
 * above, or the background thread) -- `kqvm_cpu_blocking_start` never
 * touches `ctx` itself. `work` may safely touch `cpu->mem`/`cpu->rtti`
 * (e.g. to heap-allocate a STRING result) even when called from the
 * background thread: this actor is GUARANTEED dormant (no worker
 * thread touches its heap) until this call's own
 * resolve_reply/fail_reply, the same "background thread safely touches
 * a currently-idle actor's own heap" precedent `kqvm_signal_manager_run`/
 * `kqvm_timer_deliver_fire` already rely on.
 */
typedef kqvm_val_t (*kqvm_blocking_work_fn)(kqvm_cpu_t* cpu, void* ctx, int* out_faulted);

/* Called by a blocking-capable native as its VERY FIRST action, before
 * reading any of its own arguments off the stack (a resume must not
 * re-read/re-consume them -- they're still sitting exactly where the
 * original call left them, per TARGET(CALN_IMM)'s own PC-rollback).
 * Returns 1 if `work` (started by an earlier kqvm_cpu_blocking_start
 * call for this SAME `native_id`) has already finished -- the reply is
 * ALREADY WRITTEN (at whichever `reply_delta` that original call
 * passed, remembered internally; nothing for the native itself to do)
 * when that call declared `has_reply`, otherwise nothing was written,
 * matching a void native's own contract. Either way the native should
 * just `return 1;` right after this. Returns 0 for a genuinely fresh
 * call -- proceed to read arguments and eventually call
 * kqvm_cpu_blocking_start. Deliberately does NOT hand the value back to
 * the caller itself (unlike, say, `actor_await_any_worker`'s own
 * manual check) -- every blocking-region caller's own `reply_delta` is
 * a fixed, statically-known offset (the native's own argument shapes
 * never vary at runtime), so there is nothing case-specific for the
 * native to do with it; centralizing the write here removes an easy
 * way to get it wrong (forgetting it, or recomputing the wrong delta)
 * on the resume path specifically, the one path with no fresh
 * arguments to derive it from.
 */
int kqvm_cpu_blocking_resume(kqvm_cpu_t* cpu, uint32_t native_id);

/* Runs `work(cpu, ctx, &faulted)` without stalling any OTHER actor
 * sharing this actor's own worker thread (see this section's own top
 * comment for the full design). `has_reply`/`reply_delta` describe
 * where `work`'s own return value belongs on the tagged stack (a void-
 * returning native like `sys_sleep` passes `has_reply=0`, `reply_delta`
 * then ignored). Always returns exactly what the CALLING native should
 * itself return (CALN_IMM's own contract: 1 = handled -- possibly by
 * yielding, possibly by finishing synchronously -- 0 = already faulted,
 * `cpu->fault_opcode`/`status` already set).
 */
int kqvm_cpu_blocking_start(kqvm_cpu_t* cpu, uint32_t native_id, int has_reply, size_t reply_delta,
                            kqvm_blocking_work_fn work, void* ctx);

/* A `sleep` of `ns` under the deterministic mode, on the virtual clock: an actor yields until the
 * clock reaches its deadline (a NATIVE_DONE timer ends the call, as the blocking call's thread
 * would), and the others run meanwhile; root, or an actor inside a nested call, runs the program
 * until then (kqvm_det_wait). The same contract as kqvm_cpu_blocking_start, the call resumed by
 * kqvm_cpu_blocking_resume. */
int kqvm_cpu_sleep_virtual(kqvm_cpu_t* cpu, uint32_t native_id, int64_t ns);

/* ---- Native catalog module-global state -----------------------------------
 * `random`'s own global SplitMix64 generator (`RANDOM_SEED`/`RANDOM_NEXT`,
 * cpu.c) needs shared,
 * mutable, PROCESS-lifetime state -- one global generator per VM
 * process, reached by `random.seed()`/
 * `random.next()` from ANY actor's worker thread, never just root's. Unlike
 * every native call target itself (all stateless computation), this one
 * needs real synchronization against genuinely concurrent callers -- a
 * hazard a single-threaded interpreter never has to consider.
 * `kqvm_random_module_init` must be called EXACTLY once, single-threaded,
 * before any worker thread could possibly invoke a random native (main.c
 * calls it alongside every other explicit subsystem init, all before
 * kqvm_scheduler_start; a test that exercises random natives directly must
 * do the same). `kqvm_random_module_destroy` releases the mutex it creates
 * -- call once, after every worker thread that could still call a random
 * native has already been joined (same ordering discipline as every other
 * paired init/destroy in this codebase).
 */
void kqvm_random_module_init(void);
void kqvm_random_module_destroy(void);

/* `hash`'s CRC tables, built once before any worker could call a hash native. */
void kqvm_hash_module_init(void);

/* `io.file`'s own open-file handle table (`IO_FILE_OPEN`/`_READ`/`_WRITE`/
 * `_FLUSH`/`_CLOSE`) is the same shape as text's StringBuilder table and
 * hash's streaming-state table -- same lifecycle discipline as every
 * other module-global init/destroy pair above. Handles are monotonic and
 * never reused (a counter that only grows), so a
 * stale handle can never alias a fresh file.
 */
void kqvm_io_module_init(void);
void kqvm_io_module_destroy(void);

/* Flushes what the process has written and not yet sent: stdout, stderr and the files of
 * `io.file` written to. For an end that does not run the C runtime's (pal_process_exit_now).
 * Not `fflush(NULL)`: it takes the lock of every stream, stdin's included, and a thread
 * waiting for input holds that lock until the input comes. */
void kqvm_io_flush_outputs(void);

/* Registers an externally-created, already-open FILE* (e.g. `fs`'s own
 * `fs_mkstemp`, fs_natives.c) into `io.file`'s SAME open-file handle
 * table, so a handle minted outside `__file_open` still works with
 * every other `io.file` primitive (`io/file/file.kq`'s own `File`
 * class, which `fs.temp.NamedTempFile` derives from). Returns the new
 * handle (always >= 1).
 */
int64_t kqvm_io_register_open_file(FILE* fh);

/* `fs_lock`/`fs_unlock`'s own open-lock-fd table (`FS_LOCK`/`FS_UNLOCK`)
 * -- same lifecycle discipline as every other module-global init/
 * destroy pair above.
 */
void kqvm_fs_module_init(void);
void kqvm_fs_module_destroy(void);

/* `fs.watch`'s own open-watcher handle table -- same lifecycle
 * discipline as every other module-global init/destroy pair above.
 */
void kqvm_fs_watch_module_init(void);
void kqvm_fs_watch_module_destroy(void);

/* `process`'s own open-child handle table -- same lifecycle discipline
 * as every other module-global init/destroy pair above.
 */
void kqvm_process_module_init(void);
void kqvm_process_module_destroy(void);

/* `unicode`'s own lazily-built (starter, mark) -> composite map (the
 * Canonical Composition Algorithm, Unicode Standard Annex 15) -- same lifecycle
 * discipline as every other module-global init/destroy pair above.
 */
void kqvm_unicode_module_init(void);
void kqvm_unicode_module_destroy(void);

/* `term`'s own saved-termios handle table and raw-input byte buffer --
 * same lifecycle discipline as every other module-global init/destroy
 * pair above.
 */
void kqvm_term_module_init(void);
void kqvm_term_module_destroy(void);

/* ---- `os.signal` module -----------------------------------------------
 * Delivery model (a signal is delivered as a message to an actor,
 * never as a reentrant handler call):
 * `kqvm_signal_manager_notify` installs a REAL OS handler (via `sigaction`)
 * that does ONLY async-signal-safe work (writes the received signal
 * number to a self-pipe); a dedicated background thread reads that pipe
 * and does the actual mailbox-posting (kqvm_actor_mailbox_post_and_
 * schedule, the same primitive kqvm_timer_deliver_fire already uses from
 * ITS OWN background thread) from ordinary thread context, never from
 * inside the raw signal handler itself, where taking a lock or touching
 * the heap would not be safe. `kqvm_signal_manager_init` must be called
 * once, single-threaded, after the actor registry exists (it needs to
 * look actors up later); `kqvm_signal_manager_destroy` stops the delivery
 * thread and restores every signal this module ever touched to its
 * default disposition.
 *
 * Every `_notify`/`_reset`/`_ignore`/`_raise` function below returns 0/1
 * (never faults), following the "natives never throw; validity is a
 * separate signal" convention (os/signal/signal.kq's own pure-Koloq
 * wrappers turn a false return into `SignalException`) -- `sig_value` is
 * the Koloq `Signal` enum's own value (os/signal/signal.kq), mapped to the host's
 * own named `<signal.h>` constant, never assumed to equal it numerically
 * (signal numbers differ between platforms, even though
 * the two happen to agree on Linux/macOS).
 */
void kqvm_signal_manager_init(struct kqvm_actor_registry* reg);
/* The delivery stopped: every signal back to its default disposition, the delivery thread ended
 * and joined. It posts to the actors: called before their scheduler and their registry go. A
 * `_notify` or an `_interrupt` after it returns 0; `kqvm_signal_manager_destroy` calls it if
 * nobody did. */
void kqvm_signal_manager_stop(void);
void kqvm_signal_manager_destroy(void);
/* Into a file stdout is fully buffered, and a SIGINT or SIGTERM with its
 * default action would end the VM without writing the buffer. Catches both (unless ignored): the delivery thread then writes stdout and
 * stderr out, restores the default action and sends the signal again, so the
 * exit status is the signal's. A program's own `os.signal.notify` comes first. */
void kqvm_signal_manager_flush_on_kill(void);
int kqvm_signal_manager_notify(int32_t sig_value, uint64_t actor_id);
int kqvm_signal_manager_reset(int32_t sig_value);
int kqvm_signal_manager_ignore(int32_t sig_value);
int kqvm_signal_manager_raise(int32_t sig_value);
/* os.signal.interrupt: on `sig_value`, the code `cpu` runs raises os.signal.InterruptedException
 * at its next call or taken backward jump; reset/ignore/notify of the signal end it. */
int kqvm_signal_manager_interrupt(int32_t sig_value, kqvm_cpu_t* cpu);

/* `os`'s own os_args() (0x0901) needs the program's own argv, set ONCE at
 * startup from main.c's own argv (not the general init/destroy lifecycle
 * every other module-global state above follows -- this is read-only after
 * set, no mutex needed). `file_path` is argv[0] (the .kqx path); `passthrough`
 * (may be NULL when `passthrough_count` is 0) is every argument after the
 * program path, one `--` written right after it skipped (main.c; see
 * doc/lang/guide/72-os.md).
 */
void kqvm_os_set_program_args(const char* file_path, const char* const* passthrough, int passthrough_count);

/* ---- Native-call ABI + string helpers, shared with src/native/ files -----
 * Every native module implementation (src/native/<module>_natives.c,
 * see native.h) reads its arguments and writes its result through
 * kqvm_native_read_stack/kqvm_native_write_stack, which address the stack
 * without moving SP: a native never pops its own arguments,
 * whichever caller invoked it (RESV'd a reply slot, then pushed its
 * arguments, vm/dev 15.7's own established convention) is responsible for
 * its own stack cleanup afterward.
 */
kqvm_val_t kqvm_native_read_stack(kqvm_cpu_t* cpu, size_t sp_delta, size_t* out_slot_size);
/* Dispatches native `native_id` on `cpu`'s stack (its arguments pushed, a reply
 * slot reserved above them, as CALN does); 1 handled, 0 the native raised a
 * fault. Shared with the frame-register VM's adapter (src/core). */
int kqvm_native_call(kqvm_cpu_t* cpu, uint32_t native_id);
void kqvm_native_write_stack(kqvm_cpu_t* cpu, size_t sp_delta, kqvm_val_t v);

/* Throws the root standard exception class registered under
 * `mangled_name` (e.g. "koloq_key_not_found_exception") from inside a
 * native or opcode handler: allocates the instance, then reuses
 * THROW_REG's own unwind/catch search. Returns 1 when a handler was
 * found (cpu->pc now points at it -- return 1 from the native without
 * writing a reply), 0 when the class isn't registered or no handler
 * exists anywhere (cpu faulted with `opcode`). Defined in cpu.c (see its
 * definition's doc comment); exported for src/native/map_natives.c's
 * root_map_get_require.
 */
int kqvm_cpu_throw_standard_exception_by_name(kqvm_cpu_t* cpu, uint8_t opcode, const char* mangled_name);

/* Reads a STRING-tagged value's raw, length-prefixed bytes at `str_addr`
 * (via kqvm_mem_ptr, so a globals-resident constant pool string reads
 * correctly too) -- shared by admin SYSCALLs, CAST_REG_REG_IMM's STRING
 * destination, and every native module that consumes a STRING argument
 * (`io`'s print family, `convert`'s parse family).
 */
const uint8_t* kqvm_string_bytes(kqvm_mem_t* mem, uint64_t str_addr, uint32_t* out_len);

/* The two UTF-8 offset primitives the STRING opcodes themselves use
 * (cpu.c) -- a Koloq string is indexed in CODE POINTS, not bytes, so
 * `text.substring(a, b)` means code points a..b. Exposed (for
 * `regex`) because a native that hands positions back to Koloq code
 * has to speak that same unit: PCRE2 matches over UTF-8 BYTES and
 * reports byte offsets, and `regex_find`'s result feeds straight into
 * `substring`. Converting with these, rather than a private copy, is
 * what keeps the two definitions of "position" from drifting apart.
 *
 * kqvm_utf8_codepoint_count(bytes, n) -- code points in the first `n`
 * bytes, so passing a match's BYTE offset as `n` yields its CODE POINT
 * offset. kqvm_utf8_byte_offset(bytes, len, i) -- the inverse: the byte
 * offset of code point `i`, or (uint32_t)-1 if `i` is past the end.
 * Both tolerate malformed sequences the same way the opcodes do (a bad
 * lead byte counts as one code point) rather than rejecting the string.
 */
size_t kqvm_utf8_codepoint_count(const uint8_t* bytes, uint32_t byte_len);
uint32_t kqvm_utf8_byte_offset(const uint8_t* bytes, uint32_t byte_len, size_t index);

/* kqvm_utf8_advance(bytes, len, from, steps) -- the byte offset `steps` code
 * points past the boundary at byte `from`, counted the same way, or
 * (uint32_t)-1 past the end. kqvm_cpu_utf8_byte_offset_cached(cpu, addr, bytes,
 * len, i) -- kqvm_utf8_byte_offset through the CPU's string cache (str_cache
 * above), keyed by the string's address: a native that converts positions
 * in a loop over the same string (`__text_find`) pays the
 * distance moved, not the position, as STR_GET does.
 * kqvm_cpu_utf8_codepoint_count_cached(cpu, addr, bytes, len) --
 * kqvm_utf8_codepoint_count of the whole string through `len_cache` below. */
/* The code point whose sequence starts at byte `offset` (a bad lead byte reads as
 * itself, one byte long), `*out_seq_len` its length in bytes. */
uint32_t kqvm_utf8_decode_at(const uint8_t* bytes, uint32_t byte_len, uint32_t offset, int* out_seq_len);
uint32_t kqvm_utf8_advance(const uint8_t* bytes, uint32_t byte_len, uint32_t from, size_t steps);
uint32_t kqvm_cpu_utf8_byte_offset_cached(kqvm_cpu_t* cpu, uint64_t str_addr,
                                          const uint8_t* bytes, uint32_t byte_len, size_t index);
uint32_t kqvm_cpu_utf8_codepoint_count_cached(kqvm_cpu_t* cpu, uint64_t str_addr,
                                              const uint8_t* bytes, uint32_t byte_len);
/* Whether `bytes` is valid UTF-8, strictly (RFC 3629: no overlong form, no
 * surrogate, nothing past U+10FFFF) -- text_natives.c. */
int kqvm_text_utf8_is_valid(const uint8_t* bytes, uint32_t len);
/* kqvm_text_utf8_is_valid of the string at `str_addr`, through
 * utf8_valid_cache (above): checked once per GC epoch. */
int kqvm_cpu_utf8_valid_cached(kqvm_cpu_t* cpu, uint64_t str_addr, const uint8_t* bytes, uint32_t byte_len);
/* Drops what the three caches above know of the string at `str_addr`: called by an
 * instruction that writes a string buffer in place (`str_set`, `str_copy`): the cached facts
 * would describe the old bytes. */
void kqvm_cpu_forget_string_caches(kqvm_cpu_t* cpu, uint64_t str_addr);

/* Materializes a fresh Koloq STR_VALUE (length-prefixed, never NUL-
 * terminated on its own) on `cpu`'s own heap holding `bytes`/`len`, and
 * returns its address -- shared by CAST_REG_REG_IMM's STRING destination
 * and every native that returns a fresh string (`convert.toRadix`).
 */
uint64_t kqvm_cpu_alloc_string_result(kqvm_cpu_t* cpu, const char* bytes, size_t len);

/* The native root stack (kqvm_cpu_t.native_roots): keep a heap object alive,
 * and its address current, across an allocation. Push returns the slot, or
 * -1 when the stack is full (KQVM_MAX_NATIVE_ROOTS); get reads the slot's
 * address, as the compactor may have moved it; pop releases the last `n`. */
int kqvm_cpu_root_push(kqvm_cpu_t* cpu, uint64_t addr);

/* The syscalls (vm/dev 16.8: 0x10 gc, 0xFE/0xFF dumps, 0x200-0x22F the actor
 * registry): `function` with its two arguments; a result, when the syscall has
 * one, lands in the CPU's register `arg2` (`r[arg2]`, when below the count)
 * or `r[0]`. 0 for an unknown function. kqvm calls it from `syscall`. */
int kqvm_cpu_syscall(kqvm_cpu_t* cpu, uint64_t function, uint64_t arg1, uint64_t arg2);

/* The headline of an uncaught exception (`Class: message`) into `out`; the length written. */
size_t kqvm_cpu_exception_headline(kqvm_cpu_t* cpu, uint64_t exc_addr, char* out, size_t cap);

/* The runtime's conversion of `src` to `dst_type` (strings, characters, numbers
 * read from text): 1 with `out` written, 0 when the conversion does not exist. */
int kqvm_cpu_cast_value(kqvm_cpu_t* cpu, kqvm_val_t src, kqvm_type_id_t dst_type, kqvm_val_t* out);
uint64_t kqvm_cpu_root_get(const kqvm_cpu_t* cpu, int slot);
void kqvm_cpu_root_pop(kqvm_cpu_t* cpu, size_t n);

/* kqvm_cpu_throw_standard_exception_by_name with the exception's `message`
 * field set to `message` (`len` bytes, UTF-8). Returns as that function does. */
int kqvm_cpu_throw_exception_with_message(kqvm_cpu_t* cpu, uint8_t opcode, const char* mangled_name,
                                         const char* message, size_t len);
/* The exception that function throws, made and not thrown: its address on `cpu`'s heap, 0 when
 * the class is unknown or the heap is exhausted. */
uint64_t kqvm_cpu_new_exception(kqvm_cpu_t* cpu, const char* mangled_name, const char* message, size_t len);

/* Decimal formatting of an integer into `out` (needs 21 bytes for the
 * longest result), returning the byte count -- byte-identical to
 * snprintf's "%llu"/"%lld", which is the point: this is what
 * CAST_REG_REG_IMM's STRING destination uses, so anything that has to
 * reproduce `cast<string>(someInteger)` exactly must use the same
 * function. map_natives.c's root_map_keys does, to format an integer key
 * back to the string keys() has always returned. See the fuller comment
 * on the definitions in cpu.c.
 */
/* A one-byte flag one thread sets and another reads (cpu->interrupt_pending): relaxed atomics
 * where the compiler has them, a volatile access under MSVC (which has no __atomic_*; its
 * volatile byte accesses are single, untorn loads and stores). */
#if defined(_MSC_VER)
#define KQVM_FLAG_LOAD(p) (*(volatile uint8_t*)(p))
#define KQVM_FLAG_STORE(p, v) ((void)(*(volatile uint8_t*)(p) = (uint8_t)(v)))
#else
#define KQVM_FLAG_LOAD(p) __atomic_load_n((p), __ATOMIC_RELAXED)
#define KQVM_FLAG_STORE(p, v) __atomic_store_n((p), (uint8_t)(v), __ATOMIC_RELAXED)
#endif

int kqvm_format_u64(uint64_t v, char* out);
int kqvm_format_i64(int64_t v, char* out);

/* String -> int/float parsing core of `convert`'s natives (see
 * convert_natives.c's own doc comments for the exact semantics and
 * limits) -- de-
 * `static`'d and shared here so CAST_REG_REG_IMM's own STRING source
 * (kqvm_cast_value, rt_values.c) can reuse the SAME parsing logic `convert`'s
 * own natives already use, rather than a second implementation.
 * Return 1 (out-params valid) on a successful parse of the WHOLE
 * trimmed string, 0 on any parse failure.
 */
int kqvm_convert_parse_int_core(const uint8_t* text, uint32_t len, int64_t radix_in, int* out_neg,
                                uint64_t* out_magnitude);
int kqvm_convert_parse_float_core(const uint8_t* text, uint32_t len, double* out_value);

#endif /* KQVM_CPU_H */
