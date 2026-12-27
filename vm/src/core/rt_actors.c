/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* Actors: their lifecycle hooks found by name, the values transferred between them, their
 * restarts and supervision.
 * Part of the runtime (runtime.c and the rt_*.c beside it); what the parts share is in
 * runtime_internal.h. */
#include "kqvm/determinism.h"
#include "kqvm/cpu.h"
#include "kqvm/frozen.h"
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
#include "kqvm/opcode.h"
#include "kqvm/pal.h"
#include "runtime_internal.h"

/* ---- Actor spawn (ACTOR_SPAWN) --------------------------------------------
 * Resolving a lifecycle hook (`__init_fields__`/`init`/`onStart`)
 * matches a virtual-method slot's name
 * against the bare hook name: the name AS WRITTEN
 * or its DEMANGLED form -- a method carries
 * at most one compiler-appended mangling suffix (a signature key
 * `s<10 lowercase hex>`, or a bare numeric id; the compiler's
 * mangling rule is not reimplemented here beyond exactly this
 * one comparison, since this is the only place a hook name needs to
 * survive a name that MIGHT be mangled).
 */
int kqvm_name_matches_hook(const char* name, const char* hook) {
    if (strcmp(name, hook) == 0) {
        return 1;
    }
    const char* last_us = strrchr(name, '_');
    if (last_us == NULL) {
        return 0;
    }
    const char* suffix = last_us + 1;
    size_t suffix_len = strlen(suffix);
    int suffix_is_mangled = 0;
    if (suffix_len > 0) {
        int all_digits = 1;
        for (size_t i = 0; i < suffix_len; i++) {
            if (suffix[i] < '0' || suffix[i] > '9') {
                all_digits = 0;
                break;
            }
        }
        if (all_digits) {
            suffix_is_mangled = 1;
        } else if (suffix_len == 11 && suffix[0] == 's') {
            int all_hex = 1;
            for (size_t i = 1; i < suffix_len; i++) {
                char c = suffix[i];
                int is_hex = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
                if (!is_hex) {
                    all_hex = 0;
                    break;
                }
            }
            suffix_is_mangled = all_hex;
        }
    }
    if (!suffix_is_mangled) {
        return 0;
    }
    size_t head_len = (size_t)(last_us - name);
    return strlen(hook) == head_len && memcmp(name, hook, head_len) == 0;
}

/* Slot index of `hook` in `class_id`'s virtual-method table, or -1 if
 * this class doesn't implement it -- the vtable-slot half of
 * kqvm_actor_lifecycle_target, split out
 * so a caller needing the
 * target BEFORE knowing the message it'll post (init's own explicit
 * arg count, resolved from its RTTI signature) doesn't duplicate this.
 */
int kqvm_actor_lifecycle_slot(const kqvm_rtti_table_t* rtti, kqvm_type_id_t class_id, const char* hook) {
    uint32_t count = 0;
    uint32_t* slots = kqvm_rtti_virtual_method_slots(rtti, class_id, &count);
    int found = -1;
    for (uint32_t i = 0; i < count; i++) {
        const char* name = kqvm_rtti_string(rtti, slots[i]);
        /* The LAST slot of the name: the methods of the classes the actor
         * extends come before its own, and an override of a hook of the
         * root has a slot of its own. */
        if (name != NULL && kqvm_name_matches_hook(name, hook)) {
            found = (int)i;
        }
    }
    if (slots != NULL) {
        pal_free(slots);
    }
    return found;
}

/* Resolves `hook`'s text-relative code offset through `actor_cpu`'s
 * OWN (already vtable-installed) instance -- reads the SAME vtable
 * CLASS_INIT/ACTOR_SPAWN itself just built via
 * kqvm_cpu_get_or_build_vtable, never re-resolves a symbol. Returns 0
 * (not found) or 1 with *out_target set -- a code offset of 0 is
 * itself a valid address (the very first function in TEXT), so the
 * caller must check the return value, not treat 0 as "absent" ("not
 * found" and "found at offset 0" are distinct outcomes).
 */
int kqvm_actor_lifecycle_target(const kqvm_rtti_table_t* rtti, const kqvm_mem_t* actor_mem,
                                       uint64_t vtable_addr, kqvm_type_id_t class_id,
                                       const char* hook, uint64_t* out_target) {
    int slot = kqvm_actor_lifecycle_slot(rtti, class_id, hook);
    if (slot < 0 || vtable_addr == 0) { /* 0: the vtable could not be built, heap exhausted */
        return 0;
    }
    /* The vtable itself is always a heap allocation on actor_mem (never
     * a global) -- plain buf+offset, matching kqvm_calc_dispatch's own
     * vtable-content read.
     */
    kqvm_val_t target = kqvm_val_decode(KQVM_TYPE_UINT64, actor_mem->buf + vtable_addr + (size_t)slot * 8);
    *out_target = target.as.u64;
    return 1;
}

/* The lifecycle hook `hook` of `actor`'s class: through the CPU's vtable
 * (`vtable_addr`, the instance's first word), or, for an actor the frame-register
 * VM runs, through that VM's own tables (actor_glue.h). */
int kqvm_actor_hook_target(kqvm_actor_t* actor, uint64_t vtable_addr, const char* hook, uint64_t* out_target) {
    if (actor->vm != NULL) {
        return kqvm_actor_vm_hooks.lifecycle_target != NULL && kqvm_actor_vm_hooks.lifecycle_target(actor, hook, out_target);
    }
    return kqvm_actor_lifecycle_target(actor->cpu.rtti, &actor->mem, vtable_addr, actor->class_type_id, hook, out_target);
}

/* The CPU's vtable of `actor`'s class, for kqvm_actor_hook_target's call sites
 * that build it on the spot; 0 for an actor the frame-register VM runs, whose
 * hooks resolve through its own tables (a CPU vtable build would read
 * function offsets its program does not have). */
uint64_t kqvm_actor_hook_vtable(kqvm_actor_t* actor) {
    return actor->vm != NULL ? 0 : kqvm_cpu_get_or_build_vtable(&actor->cpu, actor->class_type_id);
}

/* Cross-actor value marshalling, both directions.
 *
 * Every actor owns its heap, and every heap starts at the SAME numeric offset
 * (kqvm_mem_init_shared), so an address captured on one side names the right
 * offset in the other side's bytes. Anything below `heap_base` -- the DATA /
 * POOL / BSS the actors genuinely share -- is already valid everywhere and is
 * left alone, which is why a returned string LITERAL always worked and only a
 * BUILT one did not.
 *
 * The compiler's `clone`/`mov` discipline does not do this work: `clone`
 * copies within the sender's own heap, and `mov` emits NO opcode at all (it
 * is a static ownership claim -- the analyser checks the source is not used
 * afterwards). Both therefore leave the bytes where they were, and the
 * message path is the only place that can move them: every actor has a
 * private heap, so an argument left in the sender's would dangle.
 */
int kqvm_actor_relocate_args(kqvm_cpu_t* src_cpu, kqvm_actor_t* target, kqvm_val_t* args, uint32_t count) {
    /* Not copied into `target`'s heap from here: `target` may be running on
     * another thread, and a queued argument would be held by no GC root.
     * Wrapped instead, and opened by `target` itself when the message runs
     * (kqvm_actor_setup_message_frame). */
    (void)target;
    src_cpu->crossing_refused[0] = '\0';
    for (uint32_t i = 0; i < count; i++) {
        args[i] = kqvm_value_transfer_wrap(src_cpu, args[i]);
        if (src_cpu->crossing_refused[0] != '\0') {
            return 0;
        }
    }
    return 1;
}

/* ---- Value transfer between actors (cpu.h) --------------------------------
 * A private heap that belongs to neither side: the sender fills it on its own
 * thread, the receiver empties it on its own thread, so no thread ever
 * allocates in, collects, or reads a heap another thread may be running on.
 * Its CPU drives no code and never collects (gc_suspended): the copy is the
 * only thing it ever holds. Heaps are reserved and committed as used (pal.h), so a
 * generous size costs only the pages actually written. */
struct kqvm_value_transfer {
    kqvm_mem_t mem;
    kqvm_cpu_t cpu;
    kqvm_val_t val; /* the copy, in `mem`, with the value's own tag */
    uint64_t* frozen;      /* the frozen values it shares, their blocks held until it is freed */
    uint32_t frozen_count;
    /* its objects' types imported at run time held (kqvm_value_transfer_hold_types): no marker walks a
     * transit heap, and an entry held is never freed (rtti.h, kqvm_rtti_census_hold) */
    int types_held;
    /* A loan (kqvm_value_transfer_lend), NULL `lender` otherwise: `val` is in the lender's heap,
     * which does not change while the lender waits for the call, and the receiver copies it from
     * there -- one copy, no transit heap. Taken back before the lender runs again
     * (kqvm_cpu_settle_lent): copied then into `inner`, an ordinary transfer, when the message
     * still holds it. Under `lend_mutex`: the state, the count of holders, `inner`, `refused`. */
    kqvm_cpu_t* lender;
    pal_mutex_t* lend_mutex;
    int lend_state;
    int lend_refs;                         /* the message and the lender */
    kqvm_value_transfer_t* inner;
    char* refused;                         /* why the copy was refused (a future met on the way) */
    /* A value already in its receiver's heap (kqvm_value_transfer_place), NULL `placed_in` otherwise:
     * `val` is the copy there, opened by that CPU alone; the copies with `transient` fields listed. */
    kqvm_cpu_t* placed_in;
    uint64_t* placed_rebuilt;
    uint32_t placed_rebuilt_count;
};

/* Each object of `t`'s transit heap holds (`delta` 1) or lets go of (-1) its type, one for one: the
 * heap does not change between the two (a copy out only reads it). */
static void kqvm_value_transfer_hold_types(kqvm_value_transfer_t* t, int delta) {
    const kqvm_mem_t* mem = &t->mem;
    size_t cursor = mem->heap_base;
    size_t end = mem->heap_base + mem->heap_used;
    while (cursor < end) {
        const kqvm_obj_header_t* h = (const kqvm_obj_header_t*)(mem->buf + cursor);
        if (h->block_size == 0 || cursor + h->block_size > end) {
            break;
        }
        if (h->type_id != KQVM_HEAP_FREE_TYPE_ID) {
            kqvm_rtti_census_hold(t->cpu.rtti, h->type_id, delta);
        }
        cursor += h->block_size;
    }
    kqvm_rtti_census_hold(t->cpu.rtti, t->val.tag, delta);   /* a value composite given by value */
    t->types_held = delta > 0;
}

/* A loan's states: lent, waiting for its copy; copied by the receiver; taken back by the lender
 * (copied into `inner`, refused, or not wanted any more). */
enum { KQVM_LEND_PENDING = 1, KQVM_LEND_OPENED = 2, KQVM_LEND_TAKEN = 3 };

/* Whether `v` is itself a frozen value, given as it is (no transfer): its block is held while
 * it is in transit, as a transfer holds what it shares. */
static int kqvm_value_is_frozen_raw(kqvm_val_t v) {
    kqvm_frozen_region_t* region = kqvm_frozen_process_region();
    if (region == NULL || v.as.u64 == 0 || v.tag == KQVM_TYPE_ACTOR_REF || v.tag == KQVM_TYPE_TRANSFER) {
        return 0;
    }
    if (v.tag != KQVM_TYPE_STRING && v.tag != KQVM_TYPE_ADDRESS && v.tag != KQVM_TYPE_OBJREF && v.tag < KQVM_USER_TYPE_ID_START) {
        return 0;
    }
    return kqvm_frozen_contains(region, v.as.u64);
}

/* Whether `v` references `cpu`'s heap -- the same decision kqvm_deep_copy_
 * value makes (deepcopy.c): a primitive, an actor id, NONE or an address
 * outside the heap (a pool literal, a global) is valid in every actor. */
static int kqvm_value_needs_transfer(const kqvm_cpu_t* cpu, kqvm_val_t v) {
    if (v.as.u64 == 0 || v.tag == KQVM_TYPE_ACTOR_REF || v.tag == KQVM_TYPE_TRANSFER) {
        return 0;
    }
    /* OBJREF as deepcopy.c: kqvm holds a map the base library made untyped (`__koloq_map_create`) --
     * sent to an actor, it stayed the sender's, and the actor read its own heap at that address */
    if (v.tag != KQVM_TYPE_STRING && v.tag != KQVM_TYPE_ADDRESS && v.tag != KQVM_TYPE_OBJREF && v.tag < KQVM_USER_TYPE_ID_START) {
        return 0;
    }
    if (kqvm_rtti_is_value_composite(cpu->rtti, v.tag)) {
        return 1; /* copied from wherever its bytes sit, stack included */
    }
    return v.as.u64 >= cpu->mem->heap_base && v.as.u64 < cpu->mem->heap_base + cpu->mem->heap_size;
}

/* Transit heaps kept for the next transfers, emptied (kqvm_mem_heap_reset): making one for each
 * message -- its reservation, its first pages -- cost a third of a large message's time. At most
 * KQVM_TRANSIT_KEPT of them, KQVM_TRANSIT_KEPT_BYTES of heap in all, under the pool's mutex, made
 * with the first registry (kqvm_value_transfer_pool_init); without it nothing is kept. */
#define KQVM_TRANSIT_KEPT 4
#define KQVM_TRANSIT_KEPT_BYTES ((size_t)1 << 26)
static pal_mutex_t* g_transit_mutex = NULL;
static kqvm_value_transfer_t* g_transit_kept[KQVM_TRANSIT_KEPT];
static int g_transit_kept_count = 0;
static size_t g_transit_kept_bytes = 0;

void kqvm_value_transfer_pool_init(void) {
    if (g_transit_mutex == NULL) {
        g_transit_mutex = pal_mutex_create();
    }
}

void kqvm_value_transfer_pool_release(void) {
    if (g_transit_mutex == NULL) {
        return;
    }
    pal_mutex_lock(g_transit_mutex);
    while (g_transit_kept_count > 0) {
        kqvm_value_transfer_t* t = g_transit_kept[--g_transit_kept_count];
        g_transit_kept_bytes -= t->mem.heap_size;
        kqvm_mem_destroy(&t->mem);
        pal_free(t);
    }
    pal_mutex_unlock(g_transit_mutex);
}

/* A kept transit heap of `heap` bytes over `globals`, NULL when none is kept. */
static kqvm_value_transfer_t* kqvm_value_transfer_take_kept(size_t heap, const kqvm_globals_t* globals) {
    if (g_transit_mutex == NULL) {
        return NULL;
    }
    kqvm_value_transfer_t* t = NULL;
    pal_mutex_lock(g_transit_mutex);
    for (int i = g_transit_kept_count - 1; i >= 0; i--) {
        if (g_transit_kept[i]->mem.heap_size == heap && g_transit_kept[i]->mem.globals == globals) {
            t = g_transit_kept[i];
            g_transit_kept[i] = g_transit_kept[--g_transit_kept_count];
            g_transit_kept_bytes -= t->mem.heap_size;
            break;
        }
    }
    pal_mutex_unlock(g_transit_mutex);
    return t;
}

/* `t`'s heap kept for a later transfer, emptied (1); 0 when the pool is full. */
static int kqvm_value_transfer_keep(kqvm_value_transfer_t* t) {
    if (g_transit_mutex == NULL || t->mem.heap_size > KQVM_TRANSIT_KEPT_BYTES) {
        return 0;
    }
    kqvm_mem_heap_reset(&t->mem);
    int kept = 0;
    pal_mutex_lock(g_transit_mutex);
    if (g_transit_kept_count < KQVM_TRANSIT_KEPT && g_transit_kept_bytes + t->mem.heap_size <= KQVM_TRANSIT_KEPT_BYTES) {
        g_transit_kept[g_transit_kept_count++] = t;
        g_transit_kept_bytes += t->mem.heap_size;
        kept = 1;
    }
    pal_mutex_unlock(g_transit_mutex);
    return kept;
}

/* An ordinary transfer: no loan. */
static void kqvm_value_transfer_not_lent(kqvm_value_transfer_t* t) {
    t->lender = NULL;
    t->lend_mutex = NULL;
    t->lend_state = 0;
    t->lend_refs = 0;
    t->inner = NULL;
    t->refused = NULL;
    t->placed_in = NULL;
    t->placed_rebuilt = NULL;
    t->placed_rebuilt_count = 0;
    t->types_held = 0;
}

static kqvm_value_transfer_t* kqvm_value_transfer_capture_val(kqvm_cpu_t* src_cpu, kqvm_val_t v) {
    for (size_t heap = (size_t)1 << 16; heap <= ((size_t)1 << 28); heap <<= 3) {
        kqvm_value_transfer_t* t = kqvm_value_transfer_take_kept(heap, src_cpu->mem->globals);
        if (t == NULL) {
            t = (kqvm_value_transfer_t*)pal_alloc(sizeof(kqvm_value_transfer_t));
            if (t == NULL) {
                return NULL;
            }
            if (!kqvm_mem_init_shared(&t->mem, src_cpu->mem->globals, heap, 4096)) {
                pal_free(t);
                return NULL;
            }
        }
        kqvm_cpu_init(&t->cpu, &t->mem, src_cpu->rtti);
        t->cpu.gc_suspended = 1;
        t->cpu.transit = 1;
        kqvm_value_transfer_not_lent(t);
        int failed = 0;
        char why[160] = "";
        t->frozen = NULL;
        t->frozen_count = 0;
        /* given away: an exclusive original is emptied; the frozen values it shares listed */
        t->val = kqvm_deep_copy_value_region_refs(src_cpu, &t->cpu, v, KQVM_COPY_MOVE, &failed, why, sizeof why, NULL, NULL,
                                                 &t->frozen, &t->frozen_count);
        if (!failed) {
            kqvm_frozen_region_t* region = kqvm_frozen_process_region();
            for (uint32_t i = 0; i < t->frozen_count; i++) {
                kqvm_frozen_hold(region, t->frozen[i], 1);
            }
            kqvm_value_transfer_hold_types(t, 1);
            return t;
        }
        kqvm_value_transfer_free(t);
        if (why[0] != '\0') {
            /* refused, not too small: a future crosses no actor */
            snprintf(src_cpu->crossing_refused, sizeof src_cpu->crossing_refused, "%s", why);
            return NULL;
        }
        /* too small: retry with a bigger heap */
    }
    return NULL;
}

/* Into `dst_cpu`'s heap, collections suspended: the copy's partial results
 * are held by no root until the caller stores the result somewhere. */
static kqvm_val_t kqvm_value_transfer_copy_out(kqvm_value_transfer_t* t, kqvm_cpu_t* dst_cpu, int* failed,
                                             uint64_t** rebuilt, uint32_t* rebuilt_count) {
    dst_cpu->gc_suspended++;
    kqvm_val_t out = kqvm_deep_copy_value_mode(&t->cpu, dst_cpu, t->val, KQVM_COPY_PLAIN, failed, NULL, 0, rebuilt,
                                             rebuilt_count);
    dst_cpu->gc_suspended--;
    return out;
}

kqvm_value_transfer_t* kqvm_value_transfer_blank(const kqvm_rtti_table_t* rtti, const kqvm_globals_t* globals, size_t heap) {
    kqvm_value_transfer_t* t = kqvm_value_transfer_take_kept(heap, globals);
    if (t == NULL) {
        t = (kqvm_value_transfer_t*)pal_alloc(sizeof(kqvm_value_transfer_t));
        if (t == NULL) {
            return NULL;
        }
        if (!kqvm_mem_init_shared(&t->mem, globals, heap, 4096)) {
            pal_free(t);
            return NULL;
        }
    }
    kqvm_cpu_init(&t->cpu, &t->mem, rtti);
    t->cpu.gc_suspended = 1;
    t->cpu.transit = 1;
    kqvm_value_transfer_not_lent(t);
    t->val = kqvm_val_none();
    t->frozen = NULL;
    t->frozen_count = 0;
    return t;
}

kqvm_cpu_t* kqvm_value_transfer_cpu(kqvm_value_transfer_t* t) {
    return &t->cpu;
}

kqvm_val_t kqvm_value_transfer_finish(kqvm_value_transfer_t* t, kqvm_val_t v) {
    if (!kqvm_value_needs_transfer(&t->cpu, v)) {
        kqvm_value_transfer_free(t);
        if (kqvm_value_is_frozen_raw(v)) {
            kqvm_frozen_hold(kqvm_frozen_process_region(), v.as.u64, 1);   /* as wrap: let go when opened or dropped */
        }
        return v;
    }
    t->val = v;
    kqvm_val_t out;
    out.tag = KQVM_TYPE_TRANSFER;
    kqvm_value_transfer_hold_types(t, 1);
    out.as.u64 = (uint64_t)(uintptr_t)t;
    return out;
}

kqvm_value_transfer_t* kqvm_value_transfer_capture(kqvm_cpu_t* src_cpu, uint64_t addr) {
    if (src_cpu == NULL || addr == 0) {
        return NULL;
    }
    return kqvm_value_transfer_capture_val(src_cpu, kqvm_val_address(KQVM_TYPE_ADDRESS, addr));
}

uint64_t kqvm_value_transfer_release(kqvm_value_transfer_t* t, kqvm_cpu_t* dst_cpu) {
    if (t == NULL) {
        return 0;
    }
    int failed = 0;
    kqvm_val_t out = kqvm_value_transfer_copy_out(t, dst_cpu, &failed, NULL, NULL);
    kqvm_value_transfer_free(t);
    return failed ? 0 : out.as.u64;
}

/* ---- Loans: one copy for the arguments of a call that is waited for ------------------------
 * While a call is waited for, its caller runs nothing: its actor stays busy with the wait (spec
 * 11.1 rule 2), its heap is not collected (the idle collection skips a waiting actor), and
 * `onBeforeAwait` ran before the send. Its arguments then need no transit heap: the message
 * carries a loan of the value in the caller's heap, and the receiver copies it from there when the
 * message opens (kqvm_value_transfer_open_arg) -- one copy where a transfer makes two. Whatever
 * ends the caller's wait before the message opened (a time limit, a cancellation, a stop, a
 * capture of the waiting actor) takes the loan back first (kqvm_cpu_settle_lent): copied into a
 * transit heap as any argument, so that a message still to run gets the value as it was sent. */

static void kqvm_value_lend_release(kqvm_value_transfer_t* t) {
    pal_mutex_lock(t->lend_mutex);
    int last = --t->lend_refs == 0;
    pal_mutex_unlock(t->lend_mutex);
    if (!last) {
        return;
    }
    kqvm_value_transfer_free(t->inner);
    free(t->refused);
    pal_mutex_destroy(t->lend_mutex);
    pal_free(t);
}

kqvm_val_t kqvm_value_transfer_lend(kqvm_cpu_t* src_cpu, kqvm_val_t v) {
    if (g_transit_mutex == NULL || src_cpu == NULL || src_cpu->lent_count >= KQVM_CPU_LENT_MAX ||
        kqvm_value_is_frozen_raw(v) || !kqvm_value_needs_transfer(src_cpu, v)) {
        return kqvm_value_transfer_wrap(src_cpu, v);
    }
    kqvm_value_transfer_t* t = (kqvm_value_transfer_t*)pal_alloc(sizeof(kqvm_value_transfer_t));
    pal_mutex_t* m = t != NULL ? pal_mutex_create() : NULL;
    if (m == NULL) {
        pal_free(t);
        return kqvm_value_transfer_wrap(src_cpu, v);
    }
    t->val = v;
    t->frozen = NULL;
    t->frozen_count = 0;
    t->lender = src_cpu;
    t->lend_mutex = m;
    t->lend_state = KQVM_LEND_PENDING;
    t->lend_refs = 2;
    t->inner = NULL;
    t->refused = NULL;
    t->placed_in = NULL;
    t->placed_rebuilt = NULL;
    t->placed_rebuilt_count = 0;
    t->types_held = 0;
    src_cpu->lent[src_cpu->lent_count++] = t;
    kqvm_val_t out;
    out.tag = KQVM_TYPE_TRANSFER;
    out.as.u64 = (uint64_t)(uintptr_t)t;
    return out;
}

/* `t`, still lent, copied into a transit heap of its own (`inner`) on the lender's behalf -- by the
 * lender taking it back, or by a reader that is not the message (an image of the mailbox) -- the
 * lender's heap read while it waits. Under `lend_mutex`. */
static void kqvm_value_lend_take_back_locked(kqvm_value_transfer_t* t) {
    kqvm_cpu_t* lender = t->lender;
    char saved[sizeof lender->crossing_refused];
    memcpy(saved, lender->crossing_refused, sizeof saved);
    lender->crossing_refused[0] = '\0';
    t->inner = kqvm_value_transfer_capture_val(lender, t->val);
    if (t->inner == NULL && lender->crossing_refused[0] != '\0') {
        size_t len = strlen(lender->crossing_refused);
        t->refused = (char*)malloc(len + 1);
        if (t->refused != NULL) memcpy(t->refused, lender->crossing_refused, len + 1);
    }
    memcpy(lender->crossing_refused, saved, sizeof saved);
    t->lend_state = KQVM_LEND_TAKEN;
}

void kqvm_cpu_settle_lent(kqvm_cpu_t* cpu) {
    for (uint32_t i = 0; i < cpu->lent_count; i++) {
        kqvm_value_transfer_t* t = cpu->lent[i];
        pal_mutex_lock(t->lend_mutex);
        if (t->lend_state == KQVM_LEND_PENDING) {
            if (t->lend_refs > 1) {
                kqvm_value_lend_take_back_locked(t);   /* a message still holds it: it gets a copy */
            } else {
                t->lend_state = KQVM_LEND_TAKEN;       /* dropped unopened: nothing to copy */
            }
        }
        pal_mutex_unlock(t->lend_mutex);
        cpu->lent[i] = NULL;
        kqvm_value_lend_release(t);
    }
    cpu->lent_count = 0;
}

/* Opens a loan into `dst_cpu`. `own` for the message's own opening of its arguments: the one copy,
 * straight from the lender's heap; otherwise the loan is taken back first, and its transit copy
 * opened, so that the message still gets its own. */
static kqvm_val_t kqvm_value_lend_open(kqvm_value_transfer_t* t, kqvm_cpu_t* dst_cpu, int own, uint64_t** rebuilt,
                                     uint32_t* rebuilt_count) {
    kqvm_val_t out = kqvm_val_none();
    pal_mutex_lock(t->lend_mutex);
    if (t->lend_state == KQVM_LEND_PENDING && own) {
        int failed = 0;
        char why[sizeof dst_cpu->crossing_refused] = "";
        dst_cpu->gc_suspended++;
        out = kqvm_deep_copy_value_mode(t->lender, dst_cpu, t->val, KQVM_COPY_MOVE, &failed, why, sizeof why, rebuilt,
                                       rebuilt_count);
        dst_cpu->gc_suspended--;
        if (!failed) {
            t->lend_state = KQVM_LEND_OPENED;
        } else {
            out = kqvm_val_none();
            if (why[0] != '\0') {
                /* refused (a future crosses no actor): the message runs nothing, its caller is told */
                snprintf(dst_cpu->crossing_refused, sizeof dst_cpu->crossing_refused, "%s", why);
                t->lend_state = KQVM_LEND_TAKEN;
            }
            /* no room: still lent, for a second try after a collection */
        }
        pal_mutex_unlock(t->lend_mutex);
        return out;
    }
    if (t->lend_state == KQVM_LEND_PENDING) {
        kqvm_value_lend_take_back_locked(t);
    }
    kqvm_value_transfer_t* inner = t->lend_state == KQVM_LEND_TAKEN ? t->inner : NULL;
    if (inner == NULL && t->refused != NULL && own) {
        snprintf(dst_cpu->crossing_refused, sizeof dst_cpu->crossing_refused, "%s", t->refused);
    }
    pal_mutex_unlock(t->lend_mutex);
    if (inner != NULL) {
        kqvm_val_t iv;
        iv.tag = KQVM_TYPE_TRANSFER;
        iv.as.u64 = (uint64_t)(uintptr_t)inner;
        out = kqvm_value_transfer_open_rebuilt(dst_cpu, iv, 0, rebuilt, rebuilt_count);
    }
    return out;
}

kqvm_val_t kqvm_value_transfer_place(kqvm_cpu_t* src_cpu, kqvm_cpu_t* dst_cpu, kqvm_val_t v) {
    if (kqvm_value_is_frozen_raw(v) || !kqvm_value_needs_transfer(src_cpu, v)) {
        return kqvm_value_transfer_wrap(src_cpu, v);
    }
    kqvm_value_transfer_t* t = (kqvm_value_transfer_t*)pal_alloc(sizeof(kqvm_value_transfer_t));
    if (t == NULL) {
        return kqvm_value_transfer_wrap(src_cpu, v);
    }
    int failed = 0;
    char why[sizeof src_cpu->crossing_refused] = "";
    uint64_t* rebuilt = NULL;
    uint32_t rebuilt_count = 0;
    dst_cpu->gc_suspended++;
    kqvm_val_t out = kqvm_deep_copy_value_mode(src_cpu, dst_cpu, v, KQVM_COPY_MOVE, &failed, why, sizeof why, &rebuilt,
                                             &rebuilt_count);
    dst_cpu->gc_suspended--;
    if (failed) {
        pal_free(t);
        free(rebuilt);
        if (why[0] != '\0') {
            /* refused (a future crosses no actor): said as a transfer would say it */
            snprintf(src_cpu->crossing_refused, sizeof src_cpu->crossing_refused, "%s", why);
            return kqvm_val_none();
        }
        return kqvm_value_transfer_wrap(src_cpu, v);   /* no room there: a transfer, opened after a collection */
    }
    kqvm_value_transfer_not_lent(t);
    t->val = out;
    t->frozen = NULL;
    t->frozen_count = 0;
    t->types_held = 0;
    t->placed_in = dst_cpu;
    t->placed_rebuilt = rebuilt;
    t->placed_rebuilt_count = rebuilt_count;
    kqvm_val_t tv;
    tv.tag = KQVM_TYPE_TRANSFER;
    tv.as.u64 = (uint64_t)(uintptr_t)t;
    return tv;
}

void kqvm_value_transfer_free(kqvm_value_transfer_t* t) {
    if (t == NULL) {
        return;
    }
    if (t->placed_in != NULL) {
        free(t->placed_rebuilt);   /* the copy stays where it is, the heap's to keep or collect */
        pal_free(t);
        return;
    }
    if (t->lender != NULL) {
        kqvm_value_lend_release(t);
        return;
    }
    kqvm_frozen_region_t* region = kqvm_frozen_process_region();
    for (uint32_t i = 0; i < t->frozen_count; i++) {
        kqvm_frozen_hold(region, t->frozen[i], -1);
    }
    if (t->types_held) {
        kqvm_value_transfer_hold_types(t, -1);
    }
    free(t->frozen);
    t->frozen = NULL;
    t->frozen_count = 0;
    if (kqvm_value_transfer_keep(t)) {
        return;
    }
    kqvm_mem_destroy(&t->mem);
    pal_free(t);
}

kqvm_val_t kqvm_value_transfer_wrap(kqvm_cpu_t* src_cpu, kqvm_val_t v) {
    if (kqvm_value_is_frozen_raw(v)) {
        kqvm_frozen_hold(kqvm_frozen_process_region(), v.as.u64, 1);   /* let go when opened or dropped */
        return v;
    }
    if (src_cpu == NULL || !kqvm_value_needs_transfer(src_cpu, v)) {
        return v;
    }
    kqvm_value_transfer_t* t = kqvm_value_transfer_capture_val(src_cpu, v);
    if (t == NULL) {
        return kqvm_val_none(); /* out of host memory: nothing safe to hand over */
    }
    kqvm_val_t out;
    out.tag = KQVM_TYPE_TRANSFER;
    out.as.u64 = (uint64_t)(uintptr_t)t;
    return out;
}

kqvm_val_t kqvm_value_transfer_open(kqvm_cpu_t* dst_cpu, kqvm_val_t v, int consume) {
    return kqvm_value_transfer_open_rebuilt(dst_cpu, v, consume, NULL, NULL);
}

/* kqvm_value_transfer_open_rebuilt and kqvm_value_transfer_open_arg: `own` for a message's opening of
 * its own arguments, which copies a loan straight from its lender's heap. */
static kqvm_val_t kqvm_value_transfer_open_as(kqvm_cpu_t* dst_cpu, kqvm_val_t v, int consume, int own, uint64_t** rebuilt,
                                            uint32_t* rebuilt_count) {
    if (rebuilt != NULL) {
        *rebuilt = NULL;
        *rebuilt_count = 0;
    }
    if (v.tag != KQVM_TYPE_TRANSFER) {
        if (kqvm_value_is_frozen_raw(v)) {
            /* in the receiver now: its block reached in this epoch, before the transit lets go */
            kqvm_frozen_region_t* region = kqvm_frozen_process_region();
            kqvm_frozen_note_reached(region, v.as.u64);
            if (consume) {
                kqvm_frozen_hold(region, v.as.u64, -1);
            }
        }
        return v;
    }
    kqvm_value_transfer_t* t = (kqvm_value_transfer_t*)(uintptr_t)v.as.u64;
    if (t == NULL) {
        return kqvm_val_none();
    }
    if (t->placed_in != NULL) {
        /* already in this heap: given as it is, once (a copy for another CPU has no meaning) */
        kqvm_val_t placed = t->placed_in == dst_cpu ? t->val : kqvm_val_none();
        if (rebuilt != NULL && t->placed_in == dst_cpu) {
            *rebuilt = t->placed_rebuilt;
            *rebuilt_count = t->placed_rebuilt_count;
            t->placed_rebuilt = NULL;
            t->placed_rebuilt_count = 0;
        }
        if (consume) {
            kqvm_value_transfer_free(t);
        }
        return placed;
    }
    if (t->lender != NULL) {
        kqvm_val_t lent = kqvm_value_lend_open(t, dst_cpu, own, rebuilt, rebuilt_count);
        if (consume) {
            kqvm_value_transfer_free(t);
        }
        return lent;
    }
    int failed = 0;
    kqvm_val_t out = kqvm_value_transfer_copy_out(t, dst_cpu, &failed, rebuilt, rebuilt_count);
    if (consume) {
        kqvm_value_transfer_free(t);
    }
    return failed ? kqvm_val_none() : out;
}

kqvm_val_t kqvm_value_transfer_open_rebuilt(kqvm_cpu_t* dst_cpu, kqvm_val_t v, int consume, uint64_t** rebuilt,
                                          uint32_t* rebuilt_count) {
    return kqvm_value_transfer_open_as(dst_cpu, v, consume, 0, rebuilt, rebuilt_count);
}

kqvm_val_t kqvm_value_transfer_open_arg(kqvm_cpu_t* dst_cpu, kqvm_val_t v, uint64_t** rebuilt, uint32_t* rebuilt_count) {
    return kqvm_value_transfer_open_as(dst_cpu, v, 0, 1, rebuilt, rebuilt_count);
}

void kqvm_value_transfer_drop(kqvm_val_t v) {
    if (v.tag == KQVM_TYPE_TRANSFER) {
        kqvm_value_transfer_free((kqvm_value_transfer_t*)(uintptr_t)v.as.u64);
    } else if (kqvm_value_is_frozen_raw(v)) {
        kqvm_frozen_hold(kqvm_frozen_process_region(), v.as.u64, -1);
    }
}

kqvm_val_t kqvm_value_transfer_dup(kqvm_val_t v) {
    if (kqvm_value_is_frozen_raw(v)) {
        kqvm_frozen_hold(kqvm_frozen_process_region(), v.as.u64, 1);
        return v;
    }
    if (v.tag != KQVM_TYPE_TRANSFER || v.as.u64 == 0) {
        return v;
    }
    kqvm_value_transfer_t* t = (kqvm_value_transfer_t*)(uintptr_t)v.as.u64;
    if (t->placed_in != NULL) {
        return kqvm_val_none();   /* a value placed in its receiver's heap is given once, never copied */
    }
    if (t->lender != NULL) {
        /* a loan: taken back into its transit copy, which is copied */
        pal_mutex_lock(t->lend_mutex);
        if (t->lend_state == KQVM_LEND_PENDING) kqvm_value_lend_take_back_locked(t);
        kqvm_value_transfer_t* inner = t->lend_state == KQVM_LEND_TAKEN ? t->inner : NULL;
        pal_mutex_unlock(t->lend_mutex);
        kqvm_val_t iv = kqvm_val_none();
        if (inner != NULL) {
            iv.tag = KQVM_TYPE_TRANSFER;
            iv.as.u64 = (uint64_t)(uintptr_t)inner;
        }
        return inner != NULL ? kqvm_value_transfer_dup(iv) : iv;
    }
    kqvm_value_transfer_t* copy = kqvm_value_transfer_capture_val(&t->cpu, t->val);
    kqvm_val_t out;
    out.tag = copy != NULL ? KQVM_TYPE_TRANSFER : KQVM_TYPE_NONE;
    out.as.u64 = (uint64_t)(uintptr_t)copy;
    return out;
}

/* Resolves an ACTOR_CALL-family `method_id` operand to a text-relative
 * code offset, against the TARGET actor's OWN instance/vtable --
 * the same decoding as
 * kqvm_calc_dispatch exactly (same high-bit-tagged virtual-vs-direct
 * split), but reads through `target`'s own `mem` rather than the
 * calling CPU's: an actor reference is always an opaque id resolved
 * via the registry (kqvm_actor_lookup), never a raw self_addr the
 * caller could hold a global-vs-heap-ambiguous pointer to (unlike
 * kqvm_calc_dispatch's self_addr, which for an ordinary, non-actor
 * CLASS_INIT_ADR_IMM/CALC_ADR_IMM call CAN be a `.bss`-resident global
 * instance) -- instance_addr is always heap-internal on the target's
 * OWN mem, so plain buf+offset reads, no kqvm_mem_ptr needed.
 */
/* Which scheduler dispatches `actor`'s mailbox (vm/dev 15.6, named
 * pools): `actor->pool` if ACTOR_SPAWN_POOL routed it to one, else the
 * registry's own default (`reg->scheduler`, NULL if no concurrent
 * scheduler is active for this registry at all -- every existing
 * single-threaded caller). The one place every mailbox-post call site
 * (ACTOR_SPAWN's lifecycle posts, ACTOR_CALL, ACTOR_CALL_WAIT/ASYNC's
 * shared kqvm_actor_post_reply_expecting_call) asks "which scheduler
 * actually owns this target", so a pooled actor's messages never touch
 * the default pool's run-queue/workers.
 */
/* Forward declaration: defined below (vm/dev 15.10's own concurrent-
 * scheduler section), but needed here already by kqvm_actor_restart
 * (vm/dev 16.4/16.5, further down but still before that section) for
 * its own final "did mail arrive while state was RESTARTING" re-check.
 */

/* Forward declaration: kqvm_restart_scheduler_schedule is implemented much
 * further down in this same file (vm/dev 16.6's own restart-scheduler
 * section, needs kqvm_actor_restart_complete already in scope), but
 * needed here already by kqvm_actor_restart_schedule (vm/dev 16.4/16.5,
 * further up but still before that section) to arm a deferred restart.
 */
void kqvm_restart_scheduler_schedule(kqvm_restart_scheduler_t* rs, uint32_t delay_ms, kqvm_actor_t* actor,
                                     const char* reason, uint32_t reason_len);

kqvm_scheduler_t* kqvm_actor_dispatch_scheduler(const kqvm_actor_registry_t* reg, const kqvm_actor_t* actor) {
    return actor->pool != NULL ? actor->pool : reg->scheduler;
}

/* A virtual method is read from the target's vtable, in its heap, under its
 * mailbox_mutex: the caller runs on another thread, and a stopped actor's heap
 * is given back (kqvm_actor_release_heap). For a stopped actor
 * the same address comes from the RTTI: the caller still needs it to take the
 * call's arguments off its own stack, even though the message will fail. */
uint64_t kqvm_actor_resolve_method_target(kqvm_actor_t* target, uint64_t method_id) {
    if ((method_id & (1ULL << 63)) && (method_id & (1ULL << 59))) {
        return 0;   /* a rank in a named type: only the frame-register VM translates it (actor_glue.c) */
    }
    if (method_id & (1ULL << 63)) {
        uint64_t slot = method_id & ~(1ULL << 63);
        uint64_t resolved = 0;
        pal_mutex_lock(target->mailbox_mutex);
        if (!target->heap_released) {
            kqvm_val_t vtable_ptr = kqvm_val_decode(KQVM_TYPE_UINT64, target->mem.buf + target->instance_addr);
            resolved = kqvm_val_decode(KQVM_TYPE_UINT64, target->mem.buf + vtable_ptr.as.u64 + slot * 8).as.u64;
        }
        int released = target->heap_released;
        pal_mutex_unlock(target->mailbox_mutex);
        if (released) {
            uint32_t slot_count = 0;
            uint32_t* slots = kqvm_rtti_virtual_method_slots(target->cpu.rtti, target->class_type_id, &slot_count);
            if (slots != NULL && slot < slot_count) {
                resolved = kqvm_cpu_virtual_slot_target(target->cpu.rtti, target->cpu.dynlibs, target->class_type_id,
                                                       slots[slot]);
            }
            if (slots != NULL) {
                pal_free(slots);
            }
        }
        return resolved;
    }
    return method_id;
}

/* Shared setup for ACTOR_CALL_WAIT/ACTOR_CALL_ASYNC: resolves the
 * target actor, captures the call's explicit arguments from THIS
 * (caller's) stack, mints a correlation id, and posts a WAIT/ASYNC-
 * kind message -- the one shared path
 * for the two
 * reply-expecting call opcodes. Returns 0 (caller should fault) on any
 * failure -- unconfigured registry, unknown target, an arg-capture
 * overflow, or allocation failure -- leaving `*out_correlation_id`
 * untouched; 1 with it set on success.
 */
/* kqvm_wait_cycle_t: cpu.h (the frame-register VM records its waits too). */

/* Raises ActorDeadlockException for `cycle` in this CPU -- the one whose wait would
 * close it -- naming it by the actors' classes: "deadlock: A -> B -> A"
 * (specification 11.3). Returns what the throw returned: 1 = a handler takes
 * it, 0 = the CPU has stopped. */
int kqvm_actor_throw_deadlock(kqvm_cpu_t* cpu, const kqvm_wait_cycle_t* cycle, uint8_t opcode) {
    char msg[1024];
    size_t used = (size_t)snprintf(msg, sizeof(msg), "deadlock:");
    for (size_t i = 0; i < cycle->len && used < sizeof(msg); i++) {
        kqvm_type_id_t cls;
        const char* name = "?";
        if (kqvm_actor_class_of(cpu->actor_registry, cycle->path[i], &cls)) {
            const kqvm_type_desc_t* desc = kqvm_rtti_get(cpu->rtti, cls);
            const char* s = (desc != NULL) ? kqvm_rtti_string(cpu->rtti, desc->name_idx) : NULL;
            if (s != NULL) {
                name = s;
            }
        }
        used += (size_t)snprintf(msg + used, sizeof(msg) - used, "%s%s", i == 0 ? " " : " -> ", name);
    }
    if (used >= sizeof(msg)) {
        used = sizeof(msg) - 1;
    }
    return kqvm_cpu_throw_exception_with_message(cpu, opcode, kqvm_actor_exception_kind(cpu, "koloq_actor_deadlock_exception"),
                                                msg, used);
}

/* ---- Single-threaded actor scheduler --------------------------------------
 * Deliberately NOT the work-stealing, multi-threaded scheduler the full
 * actor model calls for --
 * exactly the same "prove the mechanism single-threaded first" choice
 * already made for the mailbox itself (a plain FIFO, not yet lock-free
 * MPSC, since there was no worker pool to make concurrency meaningful
 * against). This is that worker pool's simplest possible stand-in: one
 * synchronous loop, on the SAME thread as whatever calls it, draining
 * every actor's mailbox to completion before returning. Programs run
 * by main.c use the real, OS-thread-backed worker pool instead
 * (kqvm_scheduler_t, further below); this function serves the unit
 * tests that drive a registry single-threaded.
 *
 * A pointer value no real `cpu->pc` can ever equal (text_base is never
 * NULL for a loaded program) -- pushed as the synthetic return address
 * so RET's own `cpu->pc = (const uint8_t*)(intptr_t)ret.as.i64` lands
 * on something kqvm_actor_run_one_message's own driving loop can compare
 * against directly: a recognizable "this call is
 * over" PC. `cpu->pc` is always a real
 * pointer into a loaded TEXT, so NULL is a
 * value no genuine return address can take,
 * and no fake text offset (which would have
 * to be kept out of every real program's
 * range) is needed.
 */
/* Defined in cpu.h -- `lang.ffi`'s callback trampoline plants the same
 * sentinel for the same reason, so the convention lives in one place. */

/* kqvm_actor_begin_message/kqvm_actor_run_one_message/kqvm_actor_drive/
 * kqvm_actor_resume_message (this whole group, below) are four functions,
 * not one, because splitting frame setup (a FRESH
 * message only) from the drive loop (shared by a fresh message AND a
 * resumed one) is what vm/dev 15.9's yield/resume mechanism needed: a
 * yield returns all the way out to the scheduler's worker loop, so any
 * state the drive loop still needs once resuming finally reaches the
 * sentinel return (whether THIS message expects a reply, its return
 * type, its reply slot address, its own correlation id) has to live on
 * `actor` itself, not as this-function-call-local variables that
 * wouldn't survive that round trip -- see kqvm_actor_t's own msg_* field
 * doc comments (actor.h) for the exact same reasoning stated there.
 *
 * onBeforeMessage/onAfterMessage wrap every application message
 * (kqvm_actor_begin_message / kqvm_actor_run_after_message).
 * `self` is adjusted to the method's defining sub-object
 * for a multiply-inheriting actor class (see kqvm_actor_setup_message_frame). A crashed message runs the
 * actor's `onError` (kqvm_actor_invoke_on_error); a fire-and-forget
 * crash then attempts supervision (vm/dev 16.4/16.5,
 * kqvm_actor_supervise_crash below) if `actor->supervision` is set
 * (from the class's `.actor` TOML config, resolved at spawn) -- an
 * UNSUPERVISED actor (`supervision == NULL`) that FAULTED just stops
 * being scheduled.
 */

/* Grows `actor->restart_times` by one slot (doubling capacity), same
 * shape as every other growable array in this codebase (e.g.
 * kqvm_actor_registry_grow_pending_replies, actor.c). Returns 0 on
 * allocation failure, leaving the array untouched.
 */
static int kqvm_actor_restart_times_append(kqvm_actor_t* actor, uint64_t now_ns) {
    if (actor->restart_time_count == actor->restart_time_capacity) {
        size_t new_cap = (actor->restart_time_capacity == 0) ? 4 : actor->restart_time_capacity * 2;
        uint64_t* grown = (uint64_t*)pal_alloc(sizeof(uint64_t) * new_cap);
        if (grown == NULL) {
            return 0;
        }
        if (actor->restart_times != NULL) {
            memcpy(grown, actor->restart_times, sizeof(uint64_t) * actor->restart_time_count);
            pal_free(actor->restart_times);
        }
        actor->restart_times = grown;
        actor->restart_time_capacity = new_cap;
    }
    actor->restart_times[actor->restart_time_count++] = now_ns;
    return 1;
}

/* Reinstantiates `actor` on its OWN private heap (a fresh object at a
 * NEW address -- the crashed instance simply becomes garbage, this
 * VM's bump-allocator/GC model needs no explicit free: a restarted
 * actor is always a brand new heap object)
 * and replays its lifecycle exactly like a fresh ACTOR_SPAWN would --
 * `__init_fields__` -> `init(same args this actor was originally
 * spawned with)` -> `onRestart(reason)` -> `onStart` -- then moves
 * whatever mail queued DURING the crash-to-restart window to the BACK
 * of the now-freshly-lifecycle-primed mailbox, preserving its own
 * relative order. Runs inline, with no delay of its own: any backoff
 * delay is applied before this is called
 * (by the restart scheduler, see
 * kqvm_actor_restart_schedule).
 *
 * Needs NO lock beyond the existing `mailbox_mutex` (for the swap,
 * against a concurrent post from some OTHER actor's thread) and
 * `actor`'s own DISPATCHING scheduler's mutex, briefly, at the very
 * start and very end (see the `already_owned` parameter's own doc
 * comment right below) -- `instance_addr`/`state`/`init_args` are
 * touched ONLY by this actor's own owning worker thread for the WHOLE
 * REST of this function, the same single-owner invariant every other
 * per-actor field already relies on (kqvm_timer_deliver_fire's own doc
 * comment states the general rule this follows).
 *
 * `already_owned`: true for the crashed actor itself (both ONE_FOR_ONE
 * and, within a GROUP restart, this specific candidate) -- this call is
 * running ON that actor's own `kqvm_actor_drive` chain, so its
 * `sched_running` is ALREADY true for the whole duration of this
 * function (only ever cleared by the worker's own post-run tail, which
 * cannot run until this call returns all the way out) -- nothing to
 * claim. False for every OTHER sibling a GROUP restart (vm/dev 16.5)
 * sweeps in: this function CLAIMS `sched_running` for itself, under
 * that candidate's OWN dispatching scheduler's mutex, as the FIRST
 * thing it does, EXACTLY as if a real worker had just dequeued it --
 * and only releases it again as the VERY LAST thing, mirroring
 * `kqvm_scheduler_worker_main`'s own dequeue/post-run pair. A first
 * attempt at this instead flipped `state` back to RUNNABLE partway
 * through (right after the mailbox swap, before posting any lifecycle
 * message) on the theory that `state` alone could gate re-dispatch --
 * TSan caught the real race that opened: the FIRST lifecycle post's own
 * `kqvm_actor_mailbox_post_and_schedule` call enqueues successfully the
 * moment `state` is RUNNABLE again, and a DIFFERENT worker can dequeue
 * and start running it -- on the SAME cpu/heap this function is STILL
 * actively using to post the REMAINING lifecycle messages. Holding
 * `sched_running` (not `state`) for the true FULL duration is what the
 * already-`already_owned` case already relies on and is already proven
 * safe; this makes the NOT-`already_owned` case identical instead of a
 * second, subtly different mechanism. `state` itself is now purely
 * observational (RESTARTING while this runs, RUNNABLE once it's fully
 * done) -- `kqvm_scheduler_enqueue_locked`'s own `sched_running` check
 * is what ACTUALLY blocks re-dispatch throughout, for both cases alike.
 * Returns 0 (nothing touched, caller should treat this candidate as
 * skipped) if the claim finds it busy after all; 1 once genuinely
 * restarted.
 *
 * Split into `kqvm_actor_restart_claim` (the atomic check-and-claim step
 * above) and `kqvm_actor_restart_complete` (everything from here on) as
 * of vm/dev 16.6 (deferred/backoff restarts): a NON-zero backoff delay
 * needs the claim taken NOW, synchronously, on the crashing/deciding
 * thread (so nothing can slip in during the delay), but the actual
 * reinstantiation completed LATER, on the restart scheduler's own
 * background thread once the deadline fires -- two genuinely separate
 * points in time, no longer one atomic call. `kqvm_actor_restart` itself
 * (below) still exists, unchanged in signature and behavior, as a thin
 * wrapper for every INLINE (zero-delay) caller that has no reason to
 * care about the split.
 */
/* `defer`: a group restart -- an actor busy with a message is marked for its
 * worker to restart once that message is done (`restart_pending`), in the same
 * locked step, so that the worker cannot leave in between. */
static int kqvm_actor_restart_claim_ex(kqvm_actor_registry_t* reg, kqvm_actor_t* actor, const char* reason,
                                      uint32_t reason_len, int defer) {
    struct kqvm_scheduler* dispatch = kqvm_actor_dispatch_scheduler(reg, actor);
    if (dispatch != NULL) {
        pal_mutex_lock(dispatch->mutex);
        /* A stopped actor is never restarted (a group restart chose it before
         * it stopped, an admin restart names it): its heap is given back once
         * its last message ends (kqvm_scheduler_worker_main). */
        int busy = actor->sched_running || actor->sched_queued || actor->sched_blocked ||
                   actor->state == KQVM_ACTOR_STOPPED;
        if (!busy) {
            actor->sched_running = 1;
            actor->state = KQVM_ACTOR_RESTARTING;
        } else if (defer && actor->state != KQVM_ACTOR_STOPPED && actor->state != KQVM_ACTOR_RESTARTING) {
            uint32_t n = reason_len < sizeof(actor->restart_pending_reason) ? reason_len
                                                                             : (uint32_t)sizeof(actor->restart_pending_reason);
            memcpy(actor->restart_pending_reason, reason, n);
            actor->restart_pending_reason_len = n;
            actor->restart_pending = 1;
        }
        pal_mutex_unlock(dispatch->mutex);
        return !busy;
    }
    if (actor->state == KQVM_ACTOR_STOPPED) {
        return 0;
    }
    actor->state = KQVM_ACTOR_RESTARTING;
    return 1;
}

static int kqvm_actor_restart_claim(kqvm_actor_registry_t* reg, kqvm_actor_t* actor) {
    return kqvm_actor_restart_claim_ex(reg, actor, NULL, 0, 0);
}

/* `release_claim`: true for every candidate that went through
 * `kqvm_actor_restart_claim` above (a not-`already_owned` INLINE sibling,
 * or ANY deferred restart -- self or sibling alike, since a deferred
 * self-restart no longer has the crashing call's own live stack frame
 * to release it naturally, see kqvm_scheduler_worker_main's own
 * KQVM_ACTOR_RESTARTING check, vm/dev 16.6). False ONLY for the one case
 * that was always `already_owned` AND stays inline (zero delay): the
 * crashing actor's own synchronous self-restart, released naturally
 * later when this whole call chain returns out to the REAL worker's own
 * post-run tail, exactly as before this split.
 */
uint64_t kqvm_actor_fresh_instance(kqvm_actor_t* actor) {
    kqvm_cpu_t* cpu = &actor->cpu;
    /* The timer and signal threads read the instance's first word under mailbox_mutex: the
     * instance changes under it, and is published only once whole -- between the two, they see 0
     * and read nothing (the heap's base is no mapped address). */
    pal_mutex_lock(actor->mailbox_mutex);
    actor->instance_addr = 0;
    pal_mutex_unlock(actor->mailbox_mutex);
    if (!actor->heap_released) {
        if (kqvm_actor_vm_hooks.discard_frames != NULL) {
            kqvm_actor_vm_hooks.discard_frames(actor);
        }
        (void)kqvm_gc_collect_all(cpu);
    }
    uint32_t instance_size = kqvm_rtti_class_size(cpu->rtti, actor->class_type_id);
    /* before the instance: see kqvm_cpu_new_class_instance; an actor the frame-register
     * VM runs has no CPU vtable, its instance word comes from its own tables */
    uint64_t vtable_addr = kqvm_actor_hook_vtable(actor);
    size_t instance_addr = kqvm_cpu_heap_alloc(cpu, actor->class_type_id, instance_size);
    if (instance_addr != 0) { /* 0: heap exhausted, the actor faults on its next message */
        /* the VM's vtable word, and the hidden words of the bases after the first (model B,
         * rtti.md) as NEWOBJ writes them: a fresh instance is a whole one, not its first word */
        uint64_t word = kqvm_actor_vm_hooks.instance_vtable != NULL ? kqvm_actor_vm_hooks.instance_vtable(actor) : 0;
        kqvm_cpu_write_hidden_words(actor->cpu.rtti, &actor->mem, (uint64_t)instance_addr, actor->class_type_id);
        memcpy(actor->mem.buf + instance_addr, &word, sizeof(word));
    }
    pal_mutex_lock(actor->mailbox_mutex);
    actor->instance_addr = (uint64_t)instance_addr;
    pal_mutex_unlock(actor->mailbox_mutex);
    return vtable_addr;
}

/* Unset: a restart in place gives the next epoch after the abandoned instance's. */
uint64_t (*kqvm_actor_epoch_hook)(kqvm_actor_t* actor) = NULL;


void kqvm_actor_restart_complete(kqvm_actor_registry_t* reg, kqvm_actor_t* actor, const char* reason,
                                        uint32_t reason_len, int release_claim) {
    struct kqvm_scheduler* dispatch = kqvm_actor_dispatch_scheduler(reg, actor);
    if (dispatch != NULL) {
        /* The others read the state under this lock. A
         * deferred restart of a crashed actor first waits for its worker to
         * leave it: both would touch its CPU and heap. */
        pal_mutex_lock(dispatch->mutex);
        while (actor->restart_waits_worker) {
            pal_cond_wait(dispatch->cond, dispatch->mutex);
        }
        actor->state = KQVM_ACTOR_RESTARTING;
        actor->restart_pending = 0;
        pal_mutex_unlock(dispatch->mutex);
    } else {
        actor->state = KQVM_ACTOR_RESTARTING;
        actor->restart_pending = 0;
    }
    actor->stop_requested = 0; /* a fresh instance: a stop the crashed one asked for is forgotten */
    kqvm_actor_signals_forget(reg, actor->id, 0);   /* it starts again without a subscription */
    /* A fresh instance, under an epoch of its own, given before its first message: the timers the
     * abandoned one armed are cancelled, and what they or its subscriptions still post runs under
     * the old epoch -- not at all (kqvm_actor_run_one_message). */
    kqvm_actor_epoch_set(actor, kqvm_actor_epoch_hook != NULL ? kqvm_actor_epoch_hook(actor) : actor->epoch + 1);
    if (reg->timers != NULL) {
        (void)kqvm_timer_manager_cancel_all(reg->timers, actor->id);
    }

    kqvm_cpu_t* cpu = &actor->cpu;
    /* The crashed instance and what it held are garbage now -- its frames dropped, they are
     * collected before the fresh instance is made: an actor that crashed by filling its heap
     * would find it still full, and fault at once, restart after restart. */
    uint64_t vtable_addr = kqvm_actor_fresh_instance(actor);
    /* The image the runtime keeps of it (serialize.image_checkpoint): its state made again from
     * it, its `transient` fields given again by its next message; then `onRestart`, `onActivate`,
     * neither `init` nor `onStart`. An image that cannot be read: from its constructor. */
    int from_image = 0;
#if KQVM_ENABLE_SERIALIZE
    uint8_t* image = NULL;
    size_t image_len = 0;
    pal_mutex_lock(actor->mailbox_mutex);
    if (actor->checkpoint != NULL) {
        image = (uint8_t*)pal_alloc(actor->checkpoint_len);
        if (image != NULL) {
            memcpy(image, actor->checkpoint, actor->checkpoint_len);
            image_len = actor->checkpoint_len;
        }
    }
    pal_mutex_unlock(actor->mailbox_mutex);
    if (image != NULL) {
        char why[256];
        from_image = kqvm_image_restore_actor(actor, image, image_len, why, sizeof why);
        pal_free(image);
        if (!from_image) {
            fprintf(stderr, "kqvm: actor %llu: its image is not made again (%s): it starts again from its constructor\n",
                    (unsigned long long)actor->id, why);
            vtable_addr = kqvm_actor_fresh_instance(actor);
        }
    }
#endif

    pal_mutex_lock(actor->mailbox_mutex);
    kqvm_actor_message_t* queued_head = actor->mailbox_head;
    kqvm_actor_message_t* queued_tail = actor->mailbox_tail;
    size_t queued_count = actor->mailbox_count;
    actor->mailbox_head = NULL;
    actor->mailbox_tail = NULL;
    actor->mailbox_count = 0;
    pal_mutex_unlock(actor->mailbox_mutex);

    cpu->status = KQVM_STATUS_RUNNING;
    if (dispatch != NULL) {
        pal_mutex_lock(dispatch->mutex);
        actor->state = KQVM_ACTOR_RUNNABLE;
        pal_mutex_unlock(dispatch->mutex);
    } else {
        actor->state = KQVM_ACTOR_RUNNABLE;
    }

    /* The methods posted below, in order: the final mailbox rebuild puts
     * their messages first (see there). */
    uint64_t posted[4];
    uint32_t posted_count = 0;
    uint64_t target;
    if (!from_image && kqvm_actor_hook_target(actor, vtable_addr, "__init_fields__",
                                    &target)) {
        posted[posted_count++] = target;
        kqvm_actor_mailbox_post_and_schedule(dispatch, actor, target, NULL, 0, KQVM_ACTOR_NO_SENDER,
                                             KQVM_ACTOR_MSG_CALL, 0, 0, 1);
    }
    if (!from_image && kqvm_actor_hook_target(actor, vtable_addr, "init", &target)) {
        posted[posted_count++] = target;
        /* The replayed message owns copies of the transfers, not init_args'. */
        kqvm_val_t replay[KQVM_MAX_ACTOR_MSG_ARGS];
        uint32_t replay_count = actor->init_arg_count <= KQVM_MAX_ACTOR_MSG_ARGS ? actor->init_arg_count : 0;
        for (uint32_t i = 0; i < replay_count; i++) {
            replay[i] = kqvm_value_transfer_dup(actor->init_args[i]);
        }
        kqvm_actor_mailbox_post_and_schedule(dispatch, actor, target, replay_count > 0 ? replay : NULL,
                                             replay_count, KQVM_ACTOR_NO_SENDER, KQVM_ACTOR_MSG_CALL, 0, 0, 1);
    }
    if (kqvm_actor_hook_target(actor, vtable_addr, "onRestart",
                                    &target)) {
        /* Built here, then carried as a transfer like any message argument:
         * posted as a raw heap string, it waited in the mailbox with no root
         * while `__init_fields__` and `init` ran first and allocated, and
         * onRestart read whatever those allocations put there (test 195). */
        cpu->gc_suspended++;
        size_t str_addr = kqvm_cpu_heap_alloc(cpu, KQVM_TYPE_STR_VALUE, 4 + reason_len);
        /* Heap exhausted: the hook is skipped rather than posted a corrupt
         * reason (`buf + 0` is the DATA/POOL section). It must not `return`
         * here: that would skip reattaching the queued mail and releasing
         * the claim below, and the actor would never run again. */
        if (str_addr != 0) {
            memcpy(actor->mem.buf + str_addr, &reason_len, sizeof(reason_len));
            if (reason_len > 0) {
                memcpy(actor->mem.buf + str_addr + 4, reason, reason_len);
            }
            kqvm_val_t reason_arg =
                kqvm_value_transfer_wrap(cpu, kqvm_val_address(KQVM_TYPE_STRING, (uint64_t)str_addr));
            posted[posted_count++] = target;
            kqvm_actor_mailbox_post_and_schedule(dispatch, actor, target, &reason_arg, 1, KQVM_ACTOR_NO_SENDER,
                                                 KQVM_ACTOR_MSG_CALL, 0, 0, 1);
        }
        cpu->gc_suspended--;
    }
    if (kqvm_actor_hook_target(actor, vtable_addr, from_image ? "onActivate" : "onStart", &target)) {
        posted[posted_count++] = target;
        kqvm_actor_mailbox_post_and_schedule(dispatch, actor, target, NULL, 0, KQVM_ACTOR_NO_SENDER,
                                             KQVM_ACTOR_MSG_CALL, 0, 0, 1);
    }

    /* One rebuild, under the mailbox lock: this restart's own lifecycle
     * messages, then the mail queued before it, then whatever other threads
     * posted meanwhile, each in its own order. Posted one by one into the
     * live mailbox, the lifecycle messages could be overtaken by a message
     * another thread posted between the swap above and the first of them --
     * a `ping` then ran on the fresh instance before `init` had (seen under
     * load: `ping 0`). Nothing runs this actor before the claim is released
     * below, so the order only has to be right by then. A timer message is a
     * lifecycle message too but not one of `posted`: it stays in arrival
     * order, after the restart's own. */
    pal_mutex_lock(actor->mailbox_mutex);
    kqvm_actor_message_t* own_head = NULL;
    kqvm_actor_message_t* own_tail = NULL;
    kqvm_actor_message_t* late_head = NULL;
    kqvm_actor_message_t* late_tail = NULL;
    uint32_t next_posted = 0;
    kqvm_actor_message_t* m = actor->mailbox_head;
    while (m != NULL) {
        kqvm_actor_message_t* following = m->next;
        m->next = NULL;
        int own = next_posted < posted_count && m->is_lifecycle && m->method_id == posted[next_posted];
        if (own) {
            next_posted++;
            if (own_tail != NULL) own_tail->next = m; else own_head = m;
            own_tail = m;
        } else {
            if (late_tail != NULL) late_tail->next = m; else late_head = m;
            late_tail = m;
        }
        m = following;
    }
    kqvm_actor_message_t* head = own_head;
    kqvm_actor_message_t* tail = own_tail;
    if (queued_head != NULL) {
        if (tail != NULL) tail->next = queued_head; else head = queued_head;
        tail = queued_tail;
    }
    if (late_head != NULL) {
        if (tail != NULL) tail->next = late_head; else head = late_head;
        tail = late_tail;
    }
    actor->mailbox_head = head;
    actor->mailbox_tail = tail;
    actor->mailbox_count += queued_count;
    pal_mutex_unlock(actor->mailbox_mutex);

    if (release_claim && dispatch != NULL) {
        /* Release the `sched_running` claim taken above -- mirrors
         * kqvm_scheduler_worker_main's own post-run tail EXACTLY (clear
         * ownership, THEN re-check for mail that arrived meanwhile and
         * enqueue if so): every lifecycle post above already had its
         * OWN enqueue attempt refused by `sched_running` still being
         * claimed, matching a class with NO lifecycle hooks at all, or
         * the reattached `queued_head` mail (whose own original post,
         * while still claimed, was refused the same way) -- this single
         * recheck picks up whichever of those actually happened, exactly
         * once, right here, instead of needing a real worker to notice.
         * For the one `!release_claim` case (the crashed actor's own
         * synchronous, zero-delay self-restart), this same release/
         * recheck instead happens naturally, LATER, when this whole call
         * chain finally returns out to the REAL worker's own post-run
         * tail -- nothing extra needed here for that case.
         */
        pal_mutex_lock(dispatch->mutex);
        actor->sched_running = 0;
        pal_mutex_lock(actor->mailbox_mutex);
        int has_mail = actor->mailbox_count > 0;
        pal_mutex_unlock(actor->mailbox_mutex);
        if (has_mail) {
            kqvm_scheduler_enqueue_locked(dispatch, actor);
        } else {
            pal_cond_broadcast(dispatch->cond);
        }
        pal_mutex_unlock(dispatch->mutex);
    }
}

/* Thin, unchanged-signature wrapper over the claim/complete split above,
 * for every caller that always restarts INLINE (zero delay) -- the
 * admin `Supervision.restart` SYSCALL (0x211) and both supervision
 * paths' own zero-backoff case. `already_owned`: see
 * kqvm_actor_restart_complete's own `release_claim` doc comment --
 * `already_owned` here means exactly `!release_claim`. Returns 0 if a
 * not-`already_owned` claim finds the candidate busy (skipped, nothing
 * touched); 1 once genuinely restarted.
 */
int kqvm_actor_restart(kqvm_actor_registry_t* reg, kqvm_actor_t* actor, const char* reason,
                              uint32_t reason_len, int already_owned) {
    if (!already_owned && !kqvm_actor_restart_claim(reg, actor)) {
        return 0;
    }
    kqvm_actor_restart_complete(reg, actor, reason, reason_len, !already_owned);
    return 1;
}

/* Delay (ms) before the `attempt`-th restart (1-based) actually
 * completes, per `cfg->backoff`/`initial_delay_ms`/`max_delay_ms` --
 * with the
 * "`max_delay_ms` unconfigured (0) means no cap, not cap-at-zero"
 * reasoning: a config that sets LINEAR/EXPONENTIAL with only
 * `initial_delay_ms` almost certainly wants real, uncapped growth, not
 * an always-zero delay because it didn't also think to set
 * `max_delay_ms`.
 */
static uint32_t kqvm_supervision_backoff_delay_ms(const kqvm_supervision_config_t* cfg, int attempt) {
    uint64_t delay;
    if (cfg->backoff == KQVM_SUPERVISION_BACKOFF_LINEAR) {
        delay = (uint64_t)cfg->initial_delay_ms * (uint64_t)attempt;
    } else if (cfg->backoff == KQVM_SUPERVISION_BACKOFF_EXPONENTIAL) {
        int shift = (attempt > 0) ? (attempt - 1) : 0;
        delay = (shift < 32) ? (uint64_t)cfg->initial_delay_ms * (1ULL << shift)
                              : (uint64_t)cfg->initial_delay_ms * (1ULL << 31);
    } else { /* NONE (default) or an unrecognized value */
        return 0;
    }
    if (cfg->max_delay_ms > 0 && delay > cfg->max_delay_ms) {
        delay = cfg->max_delay_ms;
    }
    return (delay > 0xFFFFFFFFULL) ? 0xFFFFFFFFu : (uint32_t)delay;
}

/* Completes a single candidate's restart either INLINE (delay <= 0, the
 * common case -- `kqvm_actor_restart`'s own existing already_owned
 * contract, unchanged) or DEFERRED (delay > 0, vm/dev 16.6): claims
 * ownership synchronously right now via `kqvm_actor_restart_claim`
 * (self-crash candidates included -- a deferred restart can no longer
 * rely on the crashing call's own live stack frame to hold it, see
 * kqvm_scheduler_worker_main's own KQVM_ACTOR_RESTARTING check), then
 * hands the actual reinstantiation to `reg->restarts` for later. Falls
 * back to inline (as if delay were 0) when `reg->restarts` is NULL (no
 * restart scheduler wired -- matches every other "unconfigured
 * dependency" fallback on this registry). A claim that finds the
 * candidate busy is silently skipped either way, same as today.
 */
static void kqvm_actor_restart_schedule(kqvm_actor_registry_t* reg, kqvm_actor_t* actor, const char* reason,
                                        uint32_t reason_len, int already_owned, uint32_t delay_ms) {
    if (delay_ms == 0 || reg->restarts == NULL) {
        if (!already_owned && !kqvm_actor_restart_claim_ex(reg, actor, reason, reason_len, 1)) {
            return; /* busy: marked, restarted by its worker */
        }
        kqvm_actor_restart_complete(reg, actor, reason, reason_len, !already_owned);
        return;
    }
    if (already_owned) {
        /* Already implicitly claimed via the crashing actor's own live
         * kqvm_actor_drive call chain (sched_running already 1) -- just
         * mark it RESTARTING so kqvm_scheduler_worker_main's own post-run
         * tail (vm/dev 16.6) knows to leave that claim exactly as it is,
         * instead of calling kqvm_actor_restart_claim below, which would
         * wrongly see this actor as "busy" (itself, mid-dispatch, right
         * now) and decline it. Under the scheduler's lock, with
         * `restart_waits_worker`: the restart waits for that tail, so
         * the two never touch the actor at once.
         */
        struct kqvm_scheduler* dispatch = kqvm_actor_dispatch_scheduler(reg, actor);
        if (dispatch != NULL) {
            pal_mutex_lock(dispatch->mutex);
        }
        actor->state = KQVM_ACTOR_RESTARTING;
        actor->restart_waits_worker = dispatch != NULL;
        if (dispatch != NULL) {
            pal_mutex_unlock(dispatch->mutex);
        }
    } else if (!kqvm_actor_restart_claim_ex(reg, actor, reason, reason_len, 1)) {
        return;
    }
    kqvm_restart_scheduler_schedule(reg->restarts, delay_ms, actor, reason, reason_len);
}

/* ONE_FOR_ONE only: the crashed actor's OWN per-actor sliding-window
 * budget (`kqvm_actor_t.restart_times`) -- see kqvm_actor_supervise_crash's
 * own doc comment for the shared entry point this backs.
 */
int kqvm_actor_supervise_crash_one_for_one(kqvm_actor_registry_t* reg, kqvm_actor_t* actor,
                                                   kqvm_supervision_config_t* cfg, const char* reason) {
    uint64_t now = kqvm_clock_monotonic_ns();
    size_t kept = 0;
    for (size_t i = 0; i < actor->restart_time_count; i++) {
        if (now - actor->restart_times[i] <= cfg->within_ns) {
            actor->restart_times[kept++] = actor->restart_times[i];
        }
    }
    actor->restart_time_count = kept;

    size_t max_restarts = (cfg->max_restarts > 0) ? (size_t)cfg->max_restarts : 1;
    if (actor->restart_time_count >= max_restarts) {
        return 0;
    }
    if (!kqvm_actor_restart_times_append(actor, now)) {
        return 0;
    }

    /* The restart goes with the reason the caller gives (what `onRestart`
     * receives): the header of the exception that ended the message
     * (`<Type>: <message>`), `opcode 0xNN fault`, the message that ran past
     * its longest, or "actor stopped" (the `always` policy).
     */
    uint32_t delay_ms = kqvm_supervision_backoff_delay_ms(cfg, (int)actor->restart_time_count);
    kqvm_actor_restart_schedule(reg, actor, reason, (uint32_t)strlen(reason), /*already_owned=*/1, delay_ms);
    return 1;
}

/* Grows `cfg->group_restart_times` by one slot -- same shape as
 * kqvm_actor_restart_times_append, just on the SHARED config instead of
 * one actor. Caller must already hold `reg->group_supervision_mutex`.
 */
static int kqvm_supervision_config_group_times_append(kqvm_supervision_config_t* cfg, uint64_t now_ns) {
    if (cfg->group_restart_time_count == cfg->group_restart_time_capacity) {
        size_t new_cap = (cfg->group_restart_time_capacity == 0) ? 4 : cfg->group_restart_time_capacity * 2;
        uint64_t* grown = (uint64_t*)pal_alloc(sizeof(uint64_t) * new_cap);
        if (grown == NULL) {
            return 0;
        }
        if (cfg->group_restart_times != NULL) {
            memcpy(grown, cfg->group_restart_times, sizeof(uint64_t) * cfg->group_restart_time_count);
            pal_free(cfg->group_restart_times);
        }
        cfg->group_restart_times = grown;
        cfg->group_restart_time_capacity = new_cap;
    }
    cfg->group_restart_times[cfg->group_restart_time_count++] = now_ns;
    return 1;
}

/* ONE_FOR_ALL/REST_FOR_ONE: restarts every LIVE sibling sharing
 * `actor->class_type_id` (REST_FOR_ONE additionally requires
 * `id >= actor->id`, standing in for "spawned at or after it", ids
 * being minted in strictly increasing spawn order) against a budget
 * SHARED by the whole class (`cfg->group_restart_times`, not any one
 * actor's own). A busy
 * sibling is not skipped: the claim marks it, and its worker restarts it
 * once the message in hand is done (never waited for here).
 * Nor does this pre-filter busy candidates while snapshotting
 * them (under `reg->group_supervision_mutex` nested with `reg->mutex` --
 * see kqvm_actor_registry_t's own doc comment on `group_supervision_mutex`
 * for the lock-ordering rationale): `kqvm_actor_restart` itself now does
 * that check-and-claim ATOMICALLY, right before touching each candidate,
 * closing a window a separate pre-filter here would otherwise leave open
 * between "confirmed not busy" and "actually restarting". The crashed
 * actor itself is always a candidate and always `already_owned` (this
 * very call is running ON its own drive chain); every OTHER candidate is
 * not.
 */
int kqvm_actor_supervise_crash_group(kqvm_actor_registry_t* reg, kqvm_actor_t* actor,
                                            kqvm_supervision_config_t* cfg, const char* reason) {
    pal_mutex_lock(reg->group_supervision_mutex);

    uint64_t now = kqvm_clock_monotonic_ns();
    size_t kept = 0;
    for (size_t i = 0; i < cfg->group_restart_time_count; i++) {
        if (now - cfg->group_restart_times[i] <= cfg->within_ns) {
            cfg->group_restart_times[kept++] = cfg->group_restart_times[i];
        }
    }
    cfg->group_restart_time_count = kept;

    size_t max_restarts = (cfg->max_restarts > 0) ? (size_t)cfg->max_restarts : 1;
    if (cfg->group_restart_time_count >= max_restarts) {
        pal_mutex_unlock(reg->group_supervision_mutex);
        return 0;
    }
    if (!kqvm_supervision_config_group_times_append(cfg, now)) {
        pal_mutex_unlock(reg->group_supervision_mutex);
        return 0;
    }

    pal_mutex_lock(reg->mutex);
    kqvm_actor_t** candidates = (kqvm_actor_t**)pal_alloc(sizeof(kqvm_actor_t*) * (reg->count > 0 ? reg->count : 1));
    size_t candidate_count = 0;
    if (candidates != NULL) {
        for (size_t i = 0; i < reg->count; i++) {
            kqvm_actor_t* c = reg->actors[i];
            /* A stopped one is refused by the claim, under the lock its
             * state is written with. */
            if (c == NULL || c->class_type_id != actor->class_type_id) {
                continue;
            }
            if (cfg->strategy == KQVM_SUPERVISION_REST_FOR_ONE && c->id < actor->id) {
                continue;
            }
            candidates[candidate_count++] = c;
        }
    }
    pal_mutex_unlock(reg->mutex);
    /* Read under the lock: another crash of the group appends to it. */
    uint32_t delay_ms = kqvm_supervision_backoff_delay_ms(cfg, (int)cfg->group_restart_time_count);
    pal_mutex_unlock(reg->group_supervision_mutex);

    if (candidates == NULL) {
        /* Allocation failure: the budget slot appended above is spent
         * for a restart that never happens -- an acceptable, minor
         * side effect of a memory-exhaustion edge case, not worth
         * complicating this function's own control flow to avoid.
         */
        return 0;
    }

    for (size_t i = 0; i < candidate_count; i++) {
        kqvm_actor_restart_schedule(reg, candidates[i], reason, (uint32_t)strlen(reason),
                                    candidates[i] == actor, delay_ms);
    }
    pal_free(candidates);
    return 1;
}

/* Supervision entry point (vm/dev 16.4/16.5): called only for a FAULTED
 * fire-and-forget crash (kqvm_actor_drive, below) -- a reply-expecting
 * crash is delivered to its waiter instead and never reaches here at
 * all: a crash goes to its waiter or to supervision, never both.
 * Declines (returns 0) if unsupervised, or if the relevant restart
 * budget is exhausted: the actor is then stopped and its heap given back,
 * and, outside a host, the crash escalates into a whole-program fatal
 * error (vm/dev 16.3), because
 * an unabsorbed fire-and-forget crash is
 * never just quietly left for later, it brings the whole program down.
 * `kqvm_actor_registry_record_fatal` is itself a first-one-wins latch, so
 * a second unrelated crash after the program is already doomed is a
 * harmless no-op here.
 */
int kqvm_actor_supervise_crash(kqvm_actor_registry_t* reg, kqvm_actor_t* actor) {
    kqvm_supervision_config_t* cfg = actor->supervision;
    int restarted;
    if (cfg == NULL || cfg->restart_policy == KQVM_RESTART_NEVER) {
        restarted = 0;
    } else {
        /* What `onRestart` receives: what the exception says (KQVM known issue
         * 38), or the fault when there is no exception object. */
        char why[256];
        if (actor->cpu.deadline_exceeded) {
            snprintf(why, sizeof(why), "the message ran past its longest (%llu ms)",
                     (unsigned long long)(actor->cpu.max_message_ns / 1000000u));
        } else if (actor->cpu.last_uncaught_exc_addr != 0) {
            (void)kqvm_exception_headline(&actor->cpu, actor->cpu.last_uncaught_exc_addr, why, sizeof(why));
        } else {
            snprintf(why, sizeof(why), "opcode 0x%02X fault", actor->cpu.fault_opcode);
        }
        restarted = (cfg->strategy == KQVM_SUPERVISION_ONE_FOR_ONE)
                        ? kqvm_actor_supervise_crash_one_for_one(reg, actor, cfg, why)
                        : kqvm_actor_supervise_crash_group(reg, actor, cfg, why);
    }
    if (!restarted) {
        char reason[256];
        const char* why = (cfg == NULL) ? "unsupervised"
                          : (cfg->restart_policy == KQVM_RESTART_NEVER) ? "restart policy never"
                                                                      : "restart budget exhausted";
        int n;
        if (actor->cpu.deadline_exceeded) {
            n = snprintf(reason, sizeof(reason), "the message ran past its longest (%llu ms) (%s)",
                         (unsigned long long)(actor->cpu.max_message_ns / 1000000u), why);
        } else         if (actor->cpu.last_uncaught_exc_addr != 0) {
            /* The exception, as the program names it: `Bad: bad`,
             * not the opcode of the throw. */
            char headline[192];
            (void)kqvm_exception_headline(&actor->cpu, actor->cpu.last_uncaught_exc_addr, headline,
                                         sizeof(headline));
            n = snprintf(reason, sizeof(reason), "%s (%s)", headline, why);
        } else {
            n = snprintf(reason, sizeof(reason), "opcode 0x%02X fault (%s)", actor->cpu.fault_opcode, why);
        }
        if (reg->fatal_stops_actor) {
            /* In a host the program goes on without it: said now, not recorded as fatal. */
            fprintf(stderr, "kqvm: actor %llu stopped: %.*s\n", (unsigned long long)actor->id,
                    n > 0 ? n : 0, reason);
        } else {
            kqvm_actor_registry_record_fatal(reg, actor->id, reason, (n > 0) ? (size_t)n : 0);
        }
        /* Nothing brings it back: it stops at once (its crashed instance runs no `onStop`, and
         * `[restart] policy = "always"` or a group restart does not bring it back) -- its watchers
         * told it failed, once, what waits in its mailbox failing with ActorStoppedException. Its
         * heap goes back now, and with it what its objects owned (sockets, files, TLS sessions,
         * child processes): kept until the program ends, a long-running program would hold them
         * for every actor that crashed. */
        kqvm_actor_gone(reg, actor, KQVM_GONE_FAILED);
        actor->cpu.status = KQVM_STATUS_RUNNING;
        KQVM_FLAG_STORE(&actor->cpu.interrupt_pending, 0);
        kqvm_scheduler_t* dispatch = kqvm_actor_dispatch_scheduler(reg, actor);
        if (dispatch != NULL) pal_mutex_lock(dispatch->mutex);   /* lang.actor.stop reads `stop_marked` */
        actor->stop_marked = 1;
        if (dispatch != NULL) pal_mutex_unlock(dispatch->mutex);
        actor->stop_requested = 3;
        kqvm_actor_finish_stop(reg, actor);
        kqvm_actor_release_if_stopped(reg, actor);
    }
    return restarted;
}

/* ---- The longest a message may run (Actor Mesh 5.4, 7.4 rule 5 bis) ---------------------------- */

static uint64_t kqvm_u64_load(const uint64_t* p) {
#if defined(_MSC_VER)
    return *(volatile const uint64_t*)p;
#else
    return __atomic_load_n(p, __ATOMIC_RELAXED);
#endif
}

int kqvm_cpu_message_overdue(const kqvm_cpu_t* cpu) {
    uint64_t max = cpu->max_message_ns;
    if (max == 0) {
        return 0;
    }
    uint64_t started = kqvm_u64_load(&cpu->message_started_ns);
    uint64_t now = kqvm_clock_monotonic_ns();
    return started != 0 && now > started && now - started >= max;
}

uint64_t kqvm_actor_registry_max_message_locked(const kqvm_actor_registry_t* reg, const char* class_name,
                                               size_t class_name_len) {
    for (size_t i = 0; i < reg->max_message_count; i++) {
        const kqvm_max_message_entry_t* e = &reg->max_messages[i];
        if (e->class_name_len == class_name_len && memcmp(e->class_name, class_name, class_name_len) == 0) {
            return e->max_ns;
        }
    }
    return 0;
}

/* The watchdog: every few milliseconds, the actors whose message runs past its longest get
 * KQVM_INTERRUPT_DEADLINE, once per message; the interpreter faults it at its next call or backward
 * jump, a long native in its loop. A message that waits (an await) is flagged too, and faults
 * when it runs again. */
static void kqvm_watchdog_main(void* arg) {
    kqvm_actor_registry_t* reg = (kqvm_actor_registry_t*)arg;
    for (;;) {
        pal_mutex_lock(reg->mutex);
        int stop = reg->watchdog_stop;
        size_t count = reg->count;
        uint64_t period_ns = 0;
        for (size_t i = 0; i < reg->max_message_count; i++) {
            uint64_t p = reg->max_messages[i].max_ns / 10u;
            if (period_ns == 0 || p < period_ns) period_ns = p;
        }
        kqvm_actor_t** listed = stop ? NULL : (kqvm_actor_t**)pal_alloc(sizeof(kqvm_actor_t*) * (count > 0 ? count : 1));
        if (listed != NULL && count > 0) {
            memcpy(listed, reg->actors, sizeof(kqvm_actor_t*) * count);
        }
        pal_mutex_unlock(reg->mutex);
        if (stop) {
            return;
        }
        uint64_t now = kqvm_clock_monotonic_ns();
        for (size_t i = 0; listed != NULL && i < count; i++) {
            kqvm_actor_t* a = listed[i];
            if (a == NULL || a->cpu.max_message_ns == 0) {
                continue;
            }
            uint64_t started = kqvm_u64_load(&a->cpu.message_started_ns);
            if (started == 0 || started == a->deadline_flagged_ns || now <= started ||
                now - started < a->cpu.max_message_ns) {
                continue;
            }
            a->deadline_flagged_ns = started;
            KQVM_FLAG_STORE(&a->cpu.interrupt_pending, KQVM_INTERRUPT_DEADLINE);
        }
        pal_free(listed);
        uint32_t sleep_ms = (uint32_t)(period_ns / 1000000u);
        pal_sleep_ms(sleep_ms < 1 ? 1 : (sleep_ms > 100 ? 100 : sleep_ms));
    }
}

int kqvm_actor_registry_set_max_message(kqvm_actor_registry_t* reg, const char* class_name, size_t class_name_len,
                                       uint64_t max_ns) {
    if (max_ns == 0 || class_name == NULL || class_name_len == 0) {
        return 0;
    }
    int ok = 0;
    pal_mutex_lock(reg->mutex);
    int resolved = 0;
    for (size_t i = 0; i < reg->supervision_config_cache_count; i++) {
        const kqvm_supervision_config_cache_entry_t* e = &reg->supervision_config_cache[i];
        if (e->class_name_len == class_name_len && memcmp(e->class_name, class_name, class_name_len) == 0) {
            resolved = 1;
            break;
        }
    }
    if (!resolved) {
        kqvm_max_message_entry_t* found = NULL;
        for (size_t i = 0; i < reg->max_message_count; i++) {
            kqvm_max_message_entry_t* e = &reg->max_messages[i];
            if (e->class_name_len == class_name_len && memcmp(e->class_name, class_name, class_name_len) == 0) {
                found = e;
                break;
            }
        }
        if (found == NULL) {
            if (reg->max_message_count == reg->max_message_capacity) {
                size_t cap = reg->max_message_capacity == 0 ? 4 : reg->max_message_capacity * 2;
                kqvm_max_message_entry_t* grown =
                    (kqvm_max_message_entry_t*)pal_alloc(sizeof(kqvm_max_message_entry_t) * cap);
                if (grown != NULL) {
                    if (reg->max_message_count > 0) {
                        memcpy(grown, reg->max_messages, sizeof(kqvm_max_message_entry_t) * reg->max_message_count);
                    }
                    pal_free(reg->max_messages);
                    reg->max_messages = grown;
                    reg->max_message_capacity = cap;
                }
            }
            char* name = (char*)pal_alloc(class_name_len);
            if (name != NULL && reg->max_message_count < reg->max_message_capacity) {
                memcpy(name, class_name, class_name_len);
                found = &reg->max_messages[reg->max_message_count++];
                found->class_name = name;
                found->class_name_len = class_name_len;
            } else {
                pal_free(name);
            }
        }
        if (found != NULL) {
            found->max_ns = max_ns;
            ok = 1;
            if (reg->watchdog == NULL) {
                reg->watchdog = pal_thread_create(kqvm_watchdog_main, reg);
                ok = reg->watchdog != NULL;
            }
        }
    }
    pal_mutex_unlock(reg->mutex);
    return ok;
}

int kqvm_native_past_deadline(kqvm_cpu_t* cpu) {
    if (KQVM_FLAG_LOAD(&cpu->interrupt_pending) != KQVM_INTERRUPT_DEADLINE) {
        return 0;
    }
    if (!kqvm_cpu_message_overdue(cpu)) {
        return 0;   /* raised for a message that ended: left for the interpreter, which drops it */
    }
    KQVM_FLAG_STORE(&cpu->interrupt_pending, 0);
    cpu->deadline_exceeded = 1;
    cpu->fault_opcode = KQVM_OP_CALLN;
    cpu->status = KQVM_STATUS_FAULTED;
    return 1;
}

int kqvm_cpu_deadline_fault(kqvm_cpu_t* cpu) {
    if (!kqvm_cpu_message_overdue(cpu)) {
        return 0;
    }
    cpu->deadline_exceeded = 1;
    cpu->fault_opcode = KQVM_OP_JMP;
    return 1;
}
