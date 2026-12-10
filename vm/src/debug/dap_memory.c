/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* DAP server of `kqvm-dbg`: readMemory, disassemble, and data breakpoints.
 * Part of the DAP server (dap_server.c and the dap_*.c beside it); what the parts share
 * is in dap_internal.h. */

#include "kqvm/kqvm_config.h"

#if KQVM_ENABLE_DEBUG

#define KQVM_OPCODE_TABLE         /* kqvm's opcode table (opcode.h, through vm.h): `disassemble` */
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

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include "dap_internal.h"

/* ---- readMemory / disassemble --------------------------------------------- */

static uint64_t kqvm_dap_parse_address(const char* ref) {
    if (ref == NULL) return 0;
    return (uint64_t)strtoull(ref, NULL, 0); /* "0x..." or decimal */
}

/* Whether [addr, addr+1) is backed by memory: the globals, or this CPU's
 * own buffer (heap, stack). */
static int kqvm_dap_readable(const kqvm_mem_t* mem, uint64_t addr) {
    if (mem->globals != NULL && addr < (uint64_t)mem->globals->total_size) return 1;
    return addr >= (mem->globals != NULL ? (uint64_t)mem->globals->total_size : 0) && addr < mem->size;
}

static void kqvm_dap_on_read_memory(const kqvm_json_t* req) {
    kqvm_json_t* args = kqvm_json_get(req, "arguments");
    uint64_t base = kqvm_dap_parse_address(kqvm_json_get_string(args, "memoryReference"));
    int64_t offset = kqvm_json_get_int(args, "offset", 0);
    int64_t count = kqvm_json_get_int(args, "count", 64);
    if (count < 0) count = 0;
    if (count > 1 << 20) count = 1 << 20;
    uint64_t addr = (uint64_t)((int64_t)base + offset);
    pal_mutex_lock(g_dap.mx);
    if (!KQVM_DBG_LOAD(&g_dap.stopped)) {
        pal_mutex_unlock(g_dap.mx);
        kqvm_dap_respond(req, 0, NULL, "The program is running");
        return;
    }
    kqvm_mem_t* mem = (KQVM_DBG_LOAD(&g_dap.stop_cpu) != NULL ? KQVM_DBG_LOAD(&g_dap.stop_cpu) : g_dap.root_cpu)->mem;
    unsigned char* bytes = (unsigned char*)malloc((size_t)count + 1);
    int64_t readable = 0;
    while (bytes != NULL && readable < count && kqvm_dap_readable(mem, addr + (uint64_t)readable)) {
        bytes[readable] = *kqvm_mem_ptr(mem, addr + (uint64_t)readable);
        readable++;
    }
    pal_mutex_unlock(g_dap.mx);
    static const char b64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t outcap = ((size_t)readable + 2) / 3 * 4 + 1;
    char* enc = (char*)malloc(outcap);
    size_t o = 0;
    for (int64_t i = 0; enc != NULL && i < readable; i += 3) {
        uint32_t v = (uint32_t)bytes[i] << 16;
        if (i + 1 < readable) v |= (uint32_t)bytes[i + 1] << 8;
        if (i + 2 < readable) v |= bytes[i + 2];
        enc[o++] = b64[(v >> 18) & 63];
        enc[o++] = b64[(v >> 12) & 63];
        enc[o++] = i + 1 < readable ? b64[(v >> 6) & 63] : '=';
        enc[o++] = i + 2 < readable ? b64[v & 63] : '=';
    }
    if (enc != NULL) enc[o] = '\0';
    char address[32];
    snprintf(address, sizeof(address), "0x%08llX", (unsigned long long)addr);
    kqvm_json_t* body = kqvm_json_object();
    kqvm_json_set(body, "address", kqvm_json_string(address));
    kqvm_json_set(body, "unreadableBytes", kqvm_json_int(count - readable));
    kqvm_json_set(body, "data", kqvm_json_string(enc != NULL ? enc : ""));
    free(bytes);
    free(enc);
    kqvm_dap_respond(req, 1, body, NULL);
}

/* kqvm: whether the instruction `op` is followed by an extension word (iAx: opcodes.md's "+ iAx"). */
static int kqvm_dap_op_extended(uint8_t op) {
    return kqvm_op_extended(op);              /* verify.h: the instructions of two words */
}

/* kqvm: the function whose words hold word `index`, NULL when none. */
static const kqvm_fn_t* kqvm_dap_fn2_at(const kqvm_vm_t* vm, uint64_t index) {
    for (uint32_t i = 0; vm->prog != NULL && i < vm->prog->fn_count; i++) {
        const kqvm_fn_t* f = &vm->prog->fns[i];
        if (index >= f->start && index < (uint64_t)f->start + f->count) return f;
    }
    return NULL;
}

/* kqvm: the function that ends last at or before word `index`, NULL when none. */
static const kqvm_fn_t* kqvm_dap_fn2_before(const kqvm_vm_t* vm, uint64_t index) {
    const kqvm_fn_t* best = NULL;
    for (uint32_t i = 0; vm->prog != NULL && i < vm->prog->fn_count; i++) {
        const kqvm_fn_t* f = &vm->prog->fns[i];
        if (f->count > 0 && (uint64_t)f->start + f->count <= index && (best == NULL || f->start > best->start)) best = f;
    }
    return best;
}

/* kqvm: the function that starts first at or after word `index`, NULL when none. */
static const kqvm_fn_t* kqvm_dap_fn2_from(const kqvm_vm_t* vm, uint64_t index) {
    const kqvm_fn_t* best = NULL;
    for (uint32_t i = 0; vm->prog != NULL && i < vm->prog->fn_count; i++) {
        const kqvm_fn_t* f = &vm->prog->fns[i];
        if (f->count > 0 && f->start >= index && (best == NULL || f->start < best->start)) best = f;
    }
    return best;
}

/* kqvm: the words of the instruction at word `at` of `f`: 2 with its extension word (iAx). */
static uint64_t kqvm_dap_insn_words(const kqvm_fn_t* f, uint64_t at) {
    return kqvm_dap_op_extended((uint8_t)(f->code[at - f->start] & 0xFFu)) && at + 1 < (uint64_t)f->start + f->count ? 2u : 1u;
}

#define KQVM_DAP_NO_INSN UINT64_MAX

/* kqvm: the instruction just before the one at word `at` (across functions), or KQVM_DAP_NO_INSN. */
static uint64_t kqvm_dap_insn_before(const kqvm_vm_t* vm, uint64_t at) {
    const kqvm_fn_t* f = at > 0 ? kqvm_dap_fn2_at(vm, at - 1) : NULL;
    if (f == NULL) f = kqvm_dap_fn2_before(vm, at);
    if (f == NULL) return KQVM_DAP_NO_INSN;
    uint64_t end = (uint64_t)f->start + f->count < at ? (uint64_t)f->start + f->count : at;
    uint64_t p = f->start, prev = KQVM_DAP_NO_INSN;
    while (p < end) {
        prev = p;
        p += kqvm_dap_insn_words(f, p);
    }
    return prev;
}

/* kqvm: the instruction just after the one at word `at` (across functions), or KQVM_DAP_NO_INSN. */
static uint64_t kqvm_dap_insn_after(const kqvm_vm_t* vm, uint64_t at) {
    const kqvm_fn_t* f = kqvm_dap_fn2_at(vm, at);
    if (f == NULL) return KQVM_DAP_NO_INSN;
    uint64_t next = at + kqvm_dap_insn_words(f, at);
    if (next < (uint64_t)f->start + f->count) return next;
    const kqvm_fn_t* g = kqvm_dap_fn2_from(vm, next);
    return g != NULL ? g->start : KQVM_DAP_NO_INSN;
}

/* kqvm: one instruction of `disassemble`, the one at word `at`: the typed name and the operands
 * (opcodes.md: `s` a slot, `k` a small constant, `K` a constant, `J` a jump offset), its words,
 * its source line. */
static void kqvm_dap_disassemble_one(const kqvm_vm_t* vm, const kqvm_rtti_table_t* rtti, uint64_t at, kqvm_json_t* list) {
    const kqvm_fn_t* fn = kqvm_dap_fn2_at(vm, at);
    if (fn == NULL) return;
    uint32_t w = fn->code[at - fn->start];
    uint8_t op = (uint8_t)(w & 0xFFu);
    int ext = kqvm_dap_op_extended(op) && at + 1 < (uint64_t)fn->start + fn->count;
    const kqvm_op_sig_t* sig = &kqvm_op_sig[op];
    kqvm_dap_text_t text = {{0}, 0};
    kqvm_dap_text(&text, "%-10s", sig->valid ? sig->name : "???");
    if (sig->valid) {
        /* the operands in their order: A, then B and C (iABC/iABk), Bx (iABx), sBx (iAsBx) */
        const char* o = sig->operands;
        int field = 0;
        while (o != NULL && *o != '\0') {
            while (*o == ' ') o++;
            if (*o == '\0') break;
            char tok[8] = {0};
            size_t tl = 0;
            while (*o != '\0' && *o != ' ' && tl < sizeof tok - 1) tok[tl++] = *o++;
            long long value;
            if (sig->form == KQVM_FORM_AX) value = (long long)(w >> 8);
            else if (field == 0) value = KQVM_A(w);
            else if (sig->form == KQVM_FORM_ABX) value = KQVM_BX(w);
            else if (sig->form == KQVM_FORM_ASBX) value = KQVM_SBX(w);
            else if (field == 1) value = KQVM_B(w);
            else value = sig->form == KQVM_FORM_ABK || tok[0] == 'J' ? (long long)KQVM_SC(w) : (long long)KQVM_C(w);  /* not ?: of int and uint32_t: -1 read 4294967295 */
            if (sig->form == KQVM_FORM_ASBX && tok[0] == 'J' && field == 0) value = KQVM_SBX(w);  /* `jmp`: no A */
            kqvm_dap_text(&text, field == 0 ? " " : ", ");
            if (strcmp(tok, "s") == 0) kqvm_dap_text(&text, "r%lld", value);     /* a slot (`sBx` is a number) */
            else if (strcmp(tok, "K") == 0) kqvm_dap_text(&text, "K[%lld]", value);
            else kqvm_dap_text(&text, "%lld", value);
            field++;
        }
        if (ext) kqvm_dap_text(&text, ", %u", (unsigned)(fn->code[at + 1 - fn->start] >> 8));
    }
    size_t tl = text.len;
    while (tl > 0 && text.buf[tl - 1] == ' ') text.buf[--tl] = '\0';
    kqvm_json_t* item = kqvm_json_object();
    char address[24];
    snprintf(address, sizeof(address), "0x%08llX", (unsigned long long)at);
    kqvm_json_set(item, "address", kqvm_json_string(address));
    kqvm_dap_text_t bytes = {{0}, 0};
    for (int b = 0; b < (ext ? 8 : 4); b++) {
        uint32_t word = fn->code[at - fn->start + (uint64_t)(b / 4)];
        kqvm_dap_text(&bytes, b == 0 ? "%02X" : " %02X", (unsigned)((word >> (8 * (b % 4))) & 0xFFu));
    }
    kqvm_json_set(item, "instructionBytes", kqvm_json_string(bytes.buf));
    kqvm_json_set(item, "instruction", kqvm_json_string(text.buf));
    if (at == fn->start) {
        kqvm_json_set(item, "symbol", kqvm_json_string(kqvm_rtti_string(rtti, fn->name_idx)));
    }
    const char* file;
    uint32_t line, col;
    if (kqvm_dap_source_of((uint32_t)at, &file, &line, &col)) {
        kqvm_json_t* loc = kqvm_json_object();
        kqvm_json_set(loc, "path", kqvm_json_string(file));
        kqvm_json_set(item, "location", loc);
        kqvm_json_set(item, "line", kqvm_json_int(line));
    }
    kqvm_json_push(list, item);
}

/* kqvm: `disassemble` (DAP): `count` instructions, always, the first `ioff` instructions away
 * from the one holding word `target` (ioff may be negative: VS Code's Disassembly view asks
 * for the code around the current instruction and places it by that index). Functions follow
 * one another; a position outside the code is an invalid instruction at address -1, which
 * VS Code skips. mx held. */
static void kqvm_dap_disassemble(const kqvm_vm_t* vm, uint64_t target, int64_t ioff, int64_t count, kqvm_json_t* list) {
    const kqvm_rtti_table_t* rtti = kqvm_dap_rtti();
    if (count > 1 << 16) count = 1 << 16;
    uint64_t at = KQVM_DAP_NO_INSN;
    const kqvm_fn_t* fn = kqvm_dap_fn2_at(vm, target);
    if (fn != NULL) {
        /* the instruction holding `target`, from the function's first word (an extension word is not one) */
        at = fn->start;
        while (at + kqvm_dap_insn_words(fn, at) <= target) at += kqvm_dap_insn_words(fn, at);
    }
    int64_t lead = 0; /* invalid instructions before the first word of the code */
    while (at != KQVM_DAP_NO_INSN && ioff < 0) {
        uint64_t p = kqvm_dap_insn_before(vm, at);
        if (p == KQVM_DAP_NO_INSN) break;
        at = p;
        ioff++;
    }
    if (ioff < 0) lead = -ioff;
    while (at != KQVM_DAP_NO_INSN && ioff > 0) {
        at = kqvm_dap_insn_after(vm, at);
        ioff--;
    }
    for (int64_t k = 0; k < count; k++) {
        if (k < lead || at == KQVM_DAP_NO_INSN) {
            kqvm_json_t* item = kqvm_json_object();
            kqvm_json_set(item, "address", kqvm_json_string("-1"));
            kqvm_json_set(item, "instruction", kqvm_json_string("??"));
            kqvm_json_set(item, "presentationHint", kqvm_json_string("invalid"));
            kqvm_json_push(list, item);
            continue;
        }
        kqvm_dap_disassemble_one(vm, rtti, at, list);
        at = kqvm_dap_insn_after(vm, at);
    }
}

static void kqvm_dap_on_disassemble(const kqvm_json_t* req) {
    kqvm_json_t* args = kqvm_json_get(req, "arguments");
    uint64_t target = kqvm_dap_parse_address(kqvm_json_get_string(args, "memoryReference")) +
                      (uint64_t)kqvm_json_get_int(args, "offset", 0);
    int64_t ioff = kqvm_json_get_int(args, "instructionOffset", 0);
    int64_t count = kqvm_json_get_int(args, "instructionCount", 50);
    kqvm_json_t* list = kqvm_json_array();
    pal_mutex_lock(g_dap.mx);
    kqvm_cpu_t* cpu = g_dap.root_cpu;
    if (cpu != NULL && kqvm_dap_vm(cpu) != NULL) {
        kqvm_dap_disassemble(kqvm_dap_vm(cpu), target, ioff, count, list);
    }
    pal_mutex_unlock(g_dap.mx);
    kqvm_json_t* body = kqvm_json_object();
    kqvm_json_set(body, "instructions", list);
    kqvm_dap_respond(req, 1, body, NULL);
}

/* ---- Data breakpoints ------------------------------------------------------
 *
 * A watch on a local ends with its frame; one can be set on
 * a field or an array element through its variablesReference, on an
 * address with `asAddress`/`bytes`; conditions and hit conditions apply;
 * every actor is watched (each on its own heap). The memory hook sits on
 * the VM's loads and stores behind kqvm_debug_mem_watch, set only while a
 * watch exists.
 */

/* Memory hook: any thread, while a watch exists. */
void kqvm_dap_on_mem_access(kqvm_mem_t* mem, size_t address, size_t size, int is_write) {
    if (address >= KQVM_DBG_LOAD(&g_dap.watch_hi) || address + size <= KQVM_DBG_LOAD(&g_dap.watch_lo)) {
        return; /* nowhere near a watch: no lock */
    }
    int want = is_write ? KQVM_DAP_ACCESS_WRITE : KQVM_DAP_ACCESS_READ;
    pal_mutex_lock(g_dap.mx);
    for (size_t i = 0; i < g_dap.watch_len; i++) {
        const struct kqvm_dap_watch* w = &g_dap.watches[i];
        if (!(w->access & want)) continue;
        if (w->mem != NULL ? w->mem != mem : address >= g_dap.globals_end) continue;
        if (!(address < w->addr + w->size && w->addr < address + size)) continue;
        size_t k = 0;
        while (k < g_dap.hit_len && !(g_dap.hits[k].mem == mem && g_dap.hits[k].id == w->id)) k++;
        if (k == g_dap.hit_len && g_dap.hit_len < sizeof(g_dap.hits) / sizeof(g_dap.hits[0])) {
            g_dap.hits[g_dap.hit_len].mem = mem;
            g_dap.hits[g_dap.hit_len].id = w->id;
            g_dap.hit_len++;
            KQVM_DBG_STORE(&g_dap.hit_pending, 1);
        }
    }
    pal_mutex_unlock(g_dap.mx);
}

static void kqvm_dap_free_watch(struct kqvm_dap_watch* w) {
    free(w->condition);
    free(w->hit_condition);
    free(w->snapshot);
}

/* After any change to the watches (mx held): the hooks' switch and the
 * pre-filter range. */
static void kqvm_dap_update_mem_watch(void) {
    uint64_t lo = UINT64_MAX, hi = 0;
    for (size_t i = 0; i < g_dap.watch_len; i++) {
        const struct kqvm_dap_watch* w = &g_dap.watches[i];
        if (w->addr < lo) lo = w->addr;
        if (w->addr + w->size > hi) hi = w->addr + w->size;
    }
    KQVM_DBG_STORE(&g_dap.watch_lo, g_dap.watch_len > 0 ? lo : 0);
    KQVM_DBG_STORE(&g_dap.watch_hi, g_dap.watch_len > 0 ? hi : 0);
    KQVM_DBG_STORE(&kqvm_debug_mem_watch, g_dap.watch_len > 0);
}

/* The heap block holding `addr`: its payload start, 0 when none (a walk
 * of the heap's blocks, once per watch). */
static uint64_t kqvm_dap_enclosing_object(const kqvm_mem_t* mem, uint64_t addr) {
    size_t cursor = mem->heap_base;
    size_t end = mem->heap_base + mem->heap_used;
    while (cursor < end) {
        const kqvm_obj_header_t* h = (const kqvm_obj_header_t*)(mem->buf + cursor);
        if (h->block_size == 0 || cursor + h->block_size > end) return 0;
        if (addr >= cursor + sizeof(kqvm_obj_header_t) && addr < cursor + h->block_size) {
            return h->type_id != KQVM_HEAP_FREE_TYPE_ID ? cursor + sizeof(kqvm_obj_header_t) : 0;
        }
        cursor += h->block_size;
    }
    return 0;
}

/* GC roots, and compaction pins: the heap objects watched in `mem` (gc/trace.c, gc/compact.c, through
 * kqvm_debug_gc_pins). */
size_t kqvm_dap_gc_pins(kqvm_mem_t* mem, uint64_t* out, size_t cap) {
    size_t n = 0;
    pal_mutex_lock(g_dap.mx);
    for (size_t i = 0; i < g_dap.watch_len && n < cap; i++) {
        if (g_dap.watches[i].mem != mem) {
            continue;
        }
        if (g_dap.watches[i].pin != 0) out[n++] = g_dap.watches[i].pin;
        /* An element's array header too: the watch keeps its address to
         * follow the array into new storage, and a compaction must not move
         * it from under that address. */
        if (g_dap.watches[i].array != 0 && n < cap) out[n++] = g_dap.watches[i].array;
    }
    pal_mutex_unlock(g_dap.mx);
    return n;
}

/* Whether the frame a watched local lives in is still on `cpu`'s stack: its window of slots
 * (its offset in the VM's memory) running the same function. mx held. */
static int kqvm_dap_frame_alive(kqvm_cpu_t* cpu, const struct kqvm_dap_watch* w) {
    g_dap.view_cpu = cpu;
    kqvm_dap_frame_t frames[64];
    int n = kqvm_dap_walk(frames, 64);
    for (int i = 0; i < n; i++) {
        if (frames[i].fn != NULL && frames[i].base != NULL && frames[i].fn->start == w->fn_start &&
            (uint64_t)((const uint8_t*)frames[i].base - cpu->mem->buf) == w->frame_fp) {
            return 1;
        }
    }
    return 0;
}

/* A watch that cannot go on: removed, and the client told (mx held; the
 * event is sent by the caller once mx is released). */
static void kqvm_dap_end_watch(size_t i, int* ended, size_t* ended_len, size_t cap) {
    if (*ended_len < cap) ended[(*ended_len)++] = g_dap.watches[i].id;
    kqvm_dap_free_watch(&g_dap.watches[i]);
    g_dap.watches[i] = g_dap.watches[--g_dap.watch_len];
}

static int kqvm_dap_owns(const kqvm_cpu_t* cpu, const struct kqvm_dap_watch* w) {
    return w->mem != NULL ? w->mem == cpu->mem : 1;
}

/* Before `cpu` runs its next instruction: its watches follow their arrays, compare their
 * bytes, and every hit on its heap is decided (frame, hit condition,
 * condition). Returns how many watches stop it (their ids in hit_ids). */
size_t kqvm_dap_data_hit(kqvm_cpu_t* cpu, int* hit_ids, size_t cap) {
    size_t stop = 0;
    int ended[16];
    size_t ended_len = 0;
    const char* ended_why[16];
    pal_mutex_lock(g_dap.mx);
    int moved = 0;
    for (size_t i = 0; i < g_dap.watch_len;) {
        struct kqvm_dap_watch* w = &g_dap.watches[i];
        if (!kqvm_dap_owns(cpu, w)) {
            i++;
            continue;
        }
        if (w->frame_fp != 0 && !kqvm_dap_frame_alive(cpu, w)) {
            /* a watched local ends when its frame returns -- its slots may not be written
             * again, so it is checked here */
            if (ended_len < 16) ended_why[ended_len] = "The variable's frame has returned";
            kqvm_dap_end_watch(i, ended, &ended_len, 16);
            moved = 1;
            continue;
        }
        if (w->array != 0) {
            kqvm_array_view_t view;
            if (!kqvm_array_load(cpu, w->array, &view) || w->index >= view.size) {
                if (ended_len < 16) ended_why[ended_len] = "The element is no longer in the array";
                kqvm_dap_end_watch(i, ended, &ended_len, 16);
                moved = 1;
                continue;
            }
            uint64_t addr = view.elements_off + w->index * view.elem_size;
            if (addr != w->addr) {
                w->addr = addr; /* the array grew into new storage */
                moved = 1;
            }
        }
        const uint8_t* now = kqvm_mem_ptr(cpu->mem, w->addr);
        if (now != NULL && w->snapshot != NULL && memcmp(now, w->snapshot, w->size) != 0) {
            memcpy(w->snapshot, now, w->size);
            if (w->access & KQVM_DAP_ACCESS_WRITE) {
                /* a store no hook reported: record it like one */
                size_t k = 0;
                while (k < g_dap.hit_len && !(g_dap.hits[k].mem == cpu->mem && g_dap.hits[k].id == w->id)) k++;
                if (k == g_dap.hit_len && g_dap.hit_len < sizeof(g_dap.hits) / sizeof(g_dap.hits[0])) {
                    g_dap.hits[g_dap.hit_len].mem = cpu->mem;
                    g_dap.hits[g_dap.hit_len].id = w->id;
                    g_dap.hit_len++;
                }
            }
        }
        i++;
    }
    if (moved) kqvm_dap_update_mem_watch();
    /* The hits on this CPU's heap, in the order they came. */
    int ids[64];
    size_t id_len = 0;
    for (size_t k = 0; k < g_dap.hit_len;) {
        if (g_dap.hits[k].mem == cpu->mem) {
            if (id_len < 64) ids[id_len++] = g_dap.hits[k].id;
            for (size_t j = k + 1; j < g_dap.hit_len; j++) g_dap.hits[j - 1] = g_dap.hits[j];
            g_dap.hit_len--;
        } else {
            k++;
        }
    }
    KQVM_DBG_STORE(&g_dap.hit_pending, g_dap.hit_len > 0);
    for (size_t h = 0; h < id_len; h++) {
        for (size_t i = 0; i < g_dap.watch_len; i++) {
            struct kqvm_dap_watch* w = &g_dap.watches[i];
            if (w->id != ids[h]) continue;
            if (w->frame_fp != 0 && !kqvm_dap_frame_alive(cpu, w)) {
                /* Its frame returned: the stack it watched belongs to
                 * someone else now. */
                if (ended_len < 16) ended_why[ended_len] = "The variable's frame has returned";
                kqvm_dap_end_watch(i, ended, &ended_len, 16);
                kqvm_dap_update_mem_watch();
                break;
            }
            w->hit_count++;
            if (w->hit_condition != NULL && !kqvm_dap_hit_matches(w->hit_condition, w->hit_count)) break;
            if (w->condition != NULL) {
                char value[64];
                int truthy = 0;
                size_t var_len = g_dap.var_len;
                g_dap.view_cpu = cpu;
                int ok = kqvm_dap_eval_text(w->condition, value, sizeof(value), &truthy, 0);
                g_dap.var_len = var_len;
                if (!ok || !truthy) break;
            }
            if (stop < cap) hit_ids[stop++] = w->id;
            break;
        }
    }
    /* What it reads now is the baseline from here on. */
    for (size_t i = 0; stop && i < g_dap.watch_len; i++) {
        struct kqvm_dap_watch* w = &g_dap.watches[i];
        const uint8_t* now = kqvm_dap_owns(cpu, w) ? kqvm_mem_ptr(cpu->mem, w->addr) : NULL;
        if (now != NULL && w->snapshot != NULL) memcpy(w->snapshot, now, w->size);
    }
    pal_mutex_unlock(g_dap.mx);
    for (size_t e = 0; e < ended_len; e++) {
        kqvm_json_t* bp = kqvm_json_object();
        kqvm_json_set(bp, "id", kqvm_json_int(ended[e]));
        kqvm_json_set(bp, "verified", kqvm_json_bool(0));
        kqvm_json_set(bp, "message", kqvm_json_string(ended_why[e]));
        kqvm_json_t* body = kqvm_json_object();
        kqvm_json_set(body, "reason", kqvm_json_string("changed"));
        kqvm_json_set(body, "breakpoint", bp);
        kqvm_dap_event("breakpoint", body);
    }
    return stop;
}

/* The size a value of `type_id` takes where it is stored. */
static uint32_t kqvm_dap_storage_size(kqvm_type_id_t type_id) {
    uint32_t size = kqvm_rtti_field_storage_size(kqvm_dap_rtti(), type_id);
    return size != 0 ? size : 8;
}

/* A child of an expandable value, by the name `variables` gave it: a field
 * (`total`), an element (`[2]`). mx held. */
static int kqvm_dap_child_place(const struct kqvm_dap_var* var, const char* name, kqvm_type_id_t* type, uint64_t* place,
                               uint64_t* array, uint64_t* array_index) {
    const kqvm_rtti_table_t* rtti = kqvm_dap_rtti();
    const kqvm_type_desc_t* d = kqvm_rtti_get_true(rtti, var->type_id);
    if (d == NULL) return 0;
    if (d->kind == KQVM_TDK_ARRAY) {
        kqvm_array_view_t view;
        char* end;
        long index = name[0] == '[' ? strtol(name + 1, &end, 10) : -1;
        if (index < 0 || !kqvm_array_load(g_dap.view_cpu, var->place, &view) || (uint64_t)index >= view.size) return 0;
        *type = view.element_type;
        *place = view.elements_off + (uint64_t)index * view.elem_size;
        *array = var->place;
        *array_index = (uint64_t)index;
        return 1;
    }
    int64_t off;
    if (!kqvm_rtti_field_offset_by_name(rtti, var->type_id, name, &off)) return 0;
    *type = 0;
    for (const kqvm_type_desc_t* walk = d; walk != NULL && *type == 0;) {
        for (uint32_t k = 0; k < walk->field_count; k++) {
            const char* fname = kqvm_rtti_string(rtti, walk->fields[k].name_idx);
            if (fname != NULL && strcmp(fname, name) == 0) {
                *type = walk->fields[k].type_id;
                break;
            }
        }
        walk = (*type == 0 && walk->parent_count > 0) ? kqvm_rtti_get_true(rtti, walk->parent_type_ids[0]) : NULL;
    }
    if (*type == 0) return 0;
    *place = var->place + (uint64_t)off;
    return 1;
}

static void kqvm_dap_on_data_breakpoint_info(const kqvm_json_t* req) {
    kqvm_json_t* args = kqvm_json_get(req, "arguments");
    const char* name = kqvm_json_get_string(args, "name");
    int64_t ref = kqvm_json_get_int(args, "variablesReference", 0);
    int64_t frame_id = kqvm_json_get_int(args, "frameId", -1);
    int as_address = kqvm_json_get_bool(args, "asAddress", 0);
    int64_t bytes = kqvm_json_get_int(args, "bytes", 0);
    if (name == NULL) name = "";

    int found = 0;
    kqvm_cpu_t* cpu = NULL;
    uint64_t place = 0, frame_fp = 0;
    uint32_t size = 0, fn_start = 0;
    uint64_t array = 0, array_index = 0;
    pal_mutex_lock(g_dap.mx);
    if (KQVM_DBG_LOAD(&g_dap.stopped)) {
        if (as_address) {
            /* An address in the stopped thread's heap (or the globals). */
            char* end;
            place = strtoull(name, &end, 0);
            cpu = KQVM_DBG_LOAD(&g_dap.stop_cpu) != NULL ? KQVM_DBG_LOAD(&g_dap.stop_cpu) : g_dap.root_cpu;
            size = bytes > 0 && bytes <= 4096 ? (uint32_t)bytes : 1;
            found = end != name && *end == '\0' && kqvm_mem_span_in(cpu->mem->size, place, size);
        } else if (ref >= KQVM_DAP_VAR_BASE) {
            size_t idx = (size_t)(ref - KQVM_DAP_VAR_BASE);
            if (idx < g_dap.var_len) {
                struct kqvm_dap_var var = g_dap.vars[idx];
                kqvm_type_id_t type;
                g_dap.view_cpu = var.cpu;
                found = kqvm_dap_child_place(&var, name, &type, &place, &array, &array_index);
                cpu = var.cpu;
                size = found ? kqvm_dap_storage_size(type) : 0;
            }
        } else {
            /* A name in a scope (variablesReference = frame * 1000 +
             * scope) or an expression in a frame: what `evaluate` reads. */
            int64_t frame = ref > 0 ? ref / 1000 : (frame_id >= 0 ? frame_id : 0);
            int in_code = kqvm_dap_view_thread(frame / 1000 + 1);
            cpu = g_dap.view_cpu;
            kqvm_ev_t v;
            kqvm_ev_ctx_t ctx;
            if (cpu != NULL && kqvm_dap_eval(name, in_code ? (int)(frame % 1000) : -1, &v, &ctx)) {
                if (v.kind == EV_PLACE) {
                    found = 1;
                    place = v.place;
                    if (ctx.elem_array != 0 && ctx.elem_place == v.place) {
                        array = ctx.elem_array;
                        array_index = ctx.elem_index;
                    }
                    size = kqvm_dap_storage_size(v.type);
                    /* On this CPU's stack: a local of that frame. */
                    kqvm_dap_frame_t frames[50];
                    int n = in_code ? kqvm_dap_walk(frames, 50) : 0;
                    int index = (int)(frame % 1000);
                    if (place >= cpu->mem->stack_base && place < cpu->mem->stack_top && index < n &&
                        frames[index].fn != NULL && frames[index].base != NULL) {
                        /* a local of that frame, known by its window and its function */
                        frame_fp = (uint64_t)((const uint8_t*)frames[index].base - cpu->mem->buf);
                        fn_start = frames[index].fn->start;
                    }
                }
                kqvm_ev_free(&v);
            }
        }
    }
    int global = found && place < g_dap.globals_end;
    int frozen = found && cpu != NULL && kqvm_dap_is_frozen(cpu->mem, place);
    pal_mutex_unlock(g_dap.mx);

    kqvm_json_t* body = kqvm_json_object();
    if (frozen) {
        /* a frozen value is read-only, sealed: a watch on it would never fire */
        char description[300];
        snprintf(description, sizeof(description), "'%s' is a frozen value: it never changes", name);
        kqvm_json_set(body, "dataId", kqvm_json_null());
        kqvm_json_set(body, "description", kqvm_json_string(description));
        kqvm_json_set(body, "accessTypes", kqvm_json_array());
        kqvm_json_set(body, "canPersist", kqvm_json_bool(0));
    } else if (!found) {
        char description[300];
        snprintf(description, sizeof(description), "Variable or address '%s' could not be resolved for watchpoint", name);
        kqvm_json_set(body, "dataId", kqvm_json_null());
        kqvm_json_set(body, "description", kqvm_json_string(description));
        kqvm_json_set(body, "accessTypes", kqvm_json_array());
        kqvm_json_set(body, "canPersist", kqvm_json_bool(0));
    } else {
        /* `0xADDR:size`, then whose heap and which frame. */
        char data_id[192], description[400];
        snprintf(data_id, sizeof(data_id), "0x%08llX:%u:%lld:%llu:%u:%llu:%llu", (unsigned long long)place,
                 size, global ? -1LL : (long long)cpu->actor_id, (unsigned long long)frame_fp, fn_start,
                 (unsigned long long)array, (unsigned long long)array_index);
        snprintf(description, sizeof(description), "%s at 0x%08llX (%u bytes)", name, (unsigned long long)place, size);
        kqvm_json_set(body, "dataId", kqvm_json_string(data_id));
        kqvm_json_set(body, "description", kqvm_json_string(description));
        kqvm_json_t* access = kqvm_json_array();
        kqvm_json_push(access, kqvm_json_string("write"));
        kqvm_json_push(access, kqvm_json_string("read"));
        kqvm_json_push(access, kqvm_json_string("readWrite"));
        kqvm_json_set(body, "accessTypes", access);
        kqvm_json_set(body, "canPersist", kqvm_json_bool(global)); /* a heap or stack address is this run's */
    }
    kqvm_dap_respond(req, 1, body, NULL);
}

static void kqvm_dap_on_set_data_breakpoints(const kqvm_json_t* req) {
    kqvm_json_t* list = kqvm_json_get(kqvm_json_get(req, "arguments"), "breakpoints");
    kqvm_json_t* result = kqvm_json_array();
    pal_mutex_lock(g_dap.mx);
    for (size_t i = 0; i < g_dap.watch_len; i++) {
        kqvm_dap_free_watch(&g_dap.watches[i]);
    }
    g_dap.watch_len = 0;
    g_dap.hit_len = 0;
    KQVM_DBG_STORE(&g_dap.hit_pending, 0);
    for (size_t i = 0; list != NULL && list->kind == KQVM_JSON_ARRAY && i < list->count; i++) {
        const kqvm_json_t* item = list->items[i];
        const char* data_id = kqvm_json_get_string(item, "dataId");
        const char* access = kqvm_json_get_string(item, "accessType");
        unsigned long long addr = 0, fp = 0;
        unsigned size = 0, fn_start = 0;
        long long actor = -1;
        unsigned long long array = 0, array_index = 0;
        int fields = data_id != NULL ? sscanf(data_id, "%llx:%u:%lld:%llu:%u:%llu:%llu", &addr, &size, &actor, &fp,
                                              &fn_start, &array, &array_index)
                                     : 0;
        kqvm_mem_t* mem = NULL;
        const char* error = NULL;
        if (fields < 1) {
            error = "Invalid dataId";
        } else {
            if (fields < 2 || size == 0) size = 4; /* default: one 32-bit word */
            if (size > 4096) error = "Too many bytes";
            if (fields >= 3 && actor >= 0) {
                kqvm_cpu_t* owner = kqvm_dap_thread_cpu(actor);
                if (owner == NULL) error = "The actor is gone";
                else mem = owner->mem;
            }
        }
        kqvm_json_t* info = kqvm_json_object();
        if (error == NULL && g_dap.watch_len == g_dap.watch_cap) {
            size_t cap = g_dap.watch_cap == 0 ? 8 : g_dap.watch_cap * 2;
            void* grown = realloc(g_dap.watches, cap * sizeof(*g_dap.watches));
            if (grown == NULL) error = "Out of memory";
            else {
                g_dap.watches = grown;
                g_dap.watch_cap = cap;
            }
        }
        if (error != NULL) {
            char message[200];
            snprintf(message, sizeof(message), "%s: %s", error, data_id != NULL ? data_id : "");
            kqvm_json_set(info, "id", kqvm_json_int(0));
            kqvm_json_set(info, "verified", kqvm_json_bool(0));
            kqvm_json_set(info, "message", kqvm_json_string(message));
        } else {
            struct kqvm_dap_watch* w = &g_dap.watches[g_dap.watch_len++];
            memset(w, 0, sizeof(*w));
            w->id = g_dap.next_bp_id++;
            w->mem = mem;
            w->addr = addr;
            w->size = size;
            w->access = access != NULL && strcmp(access, "read") == 0        ? KQVM_DAP_ACCESS_READ
                        : access != NULL && strcmp(access, "readWrite") == 0 ? KQVM_DAP_ACCESS_READ | KQVM_DAP_ACCESS_WRITE
                                                                            : KQVM_DAP_ACCESS_WRITE;
            w->frame_fp = fields >= 4 ? fp : 0;
            w->fn_start = fields >= 5 ? fn_start : 0;
            w->array = fields >= 7 ? array : 0;
            w->index = fields >= 7 ? array_index : 0;
            /* A heap object (not the stack, not a global) stays alive while
             * watched: the array itself for an element. */
            kqvm_mem_t* heap = mem != NULL ? mem : g_dap.root_cpu->mem;
            uint64_t target = w->array != 0 ? w->array : w->addr;
            if (w->addr >= g_dap.globals_end && !(w->addr >= heap->stack_base && w->addr < heap->stack_top)) {
                w->mem = heap;
                w->pin = kqvm_dap_enclosing_object(heap, target);
            }
            w->snapshot = (uint8_t*)malloc(w->size);
            const uint8_t* now = kqvm_mem_ptr(heap, w->addr);
            if (w->snapshot != NULL && now != NULL) memcpy(w->snapshot, now, w->size);
            w->condition = kqvm_dap_dup_opt(item, "condition");
            w->hit_condition = kqvm_dap_dup_opt(item, "hitCondition");
            kqvm_json_set(info, "id", kqvm_json_int(w->id));
            kqvm_json_set(info, "verified", kqvm_json_bool(1));
        }
        kqvm_json_push(result, info);
    }
    kqvm_dap_update_mem_watch();
    pal_mutex_unlock(g_dap.mx);
    kqvm_json_t* body = kqvm_json_object();
    kqvm_json_set(body, "breakpoints", result);
    kqvm_dap_respond(req, 1, body, NULL);
}


/* The client attached by `--dap-listen` goes (`disconnect`, or its connection closed): what it
 * set is removed -- breakpoints, data breakpoints, exception filters, a step, a pause -- and a
 * stopped program resumes. The program runs on as if no client had come; another may attach. */
void kqvm_dap_detach(void) {
    pal_mutex_lock(g_dap.mx);
    kqvm_dap_clear_all_bps();
    for (size_t i = 0; i < g_dap.watch_len; i++) {
        kqvm_dap_free_watch(&g_dap.watches[i]);
    }
    g_dap.watch_len = 0;
    g_dap.hit_len = 0;
    KQVM_DBG_STORE(&g_dap.hit_pending, 0);
    kqvm_dap_update_mem_watch();
    KQVM_DBG_STORE(&g_dap.step_mode, KQVM_DAP_STEP_NONE);
    KQVM_DBG_STORE(&g_dap.step_cpu, NULL);
    KQVM_DBG_STORE(&g_dap.step_signal, 0);
    KQVM_DBG_STORE(&g_dap.step_call, 0);
    KQVM_DBG_STORE(&g_dap.step_reply, 0);
    KQVM_DBG_STORE(&g_dap.pause_requested, 0);
    KQVM_DBG_STORE(&g_dap.entry_pending, 0);
    g_dap.configuration_done = 0;
    g_dap.var_len = 0;
    g_dap.hit_line = 0;
    KQVM_DBG_STORE(&g_dap.throw_cpu, NULL);
    KQVM_DBG_STORE(&g_dap.stopped, 0);
    KQVM_DBG_STORE(&g_dap.stop_cpu, NULL);
    pal_cond_broadcast(g_dap.resume_cv);
    pal_cond_broadcast(g_dap.cv);
    pal_mutex_unlock(g_dap.mx);
}

/* loadedSources: the program's source files, as its DEBUG section names
 * them (each one's `name` and recorded `path`). */
static void kqvm_dap_on_loaded_sources(const kqvm_json_t* req) {
    kqvm_json_t* list = kqvm_json_array();
    pal_mutex_lock(g_dap.mx);
    const kqvm_debug_t* d = g_dap.debug;
    for (uint32_t i = 0; d != NULL && i < d->file_count; i++) {
        const char* path = kqvm_dap_file_path((uint16_t)i);
        if (path == NULL || path[0] == '\0') continue;
        int found = 0;
        const char* resolved = kqvm_dap_resolved_path((uint16_t)i, &found);
        kqvm_json_t* src = kqvm_json_object();
        kqvm_json_set(src, "name", kqvm_json_string(kqvm_dap_basename(path)));
        kqvm_json_set(src, "path", kqvm_json_string(found ? resolved : path));
        kqvm_json_push(list, src);
    }
    pal_mutex_unlock(g_dap.mx);
    kqvm_json_t* body = kqvm_json_object();
    kqvm_json_set(body, "sources", list);
    kqvm_dap_respond(req, 1, body, NULL);
}

static void kqvm_dap_dispatch(kqvm_json_t* req) {
    const char* type = kqvm_json_get_string(req, "type");
    const char* command = kqvm_json_get_string(req, "command");
    if (type == NULL || strcmp(type, "request") != 0 || command == NULL) {
        kqvm_json_free(req);
        return;
    }
    if (strcmp(command, "initialize") == 0) {
        kqvm_dap_on_initialize(req);
    } else if (strcmp(command, "attach") == 0) {
        kqvm_dap_on_attach(req);
    } else if (strcmp(command, "launch") == 0 && g_dap.listening) {
        kqvm_dap_respond(req, 0, NULL, "The program runs already: attach to it");
    } else if (strcmp(command, "launch") == 0) {
        pal_mutex_lock(g_dap.mx);
        if (g_dap.launch_req == NULL && g_dap.program_state == 0) {
            g_dap.launch_req = req; /* answered by the main thread */
            req = NULL;
            pal_cond_broadcast(g_dap.cv);
        }
        pal_mutex_unlock(g_dap.mx);
        if (req != NULL) {
            kqvm_dap_respond(req, 0, NULL, "A program is already launched");
        }
    } else if (strcmp(command, "configurationDone") == 0) {
        pal_mutex_lock(g_dap.mx);
        g_dap.configuration_done = 1;
        pal_cond_broadcast(g_dap.cv);
        /* With stopOnEntry, answered once the program IS stopped at entry
         * (or ended): a client may act on the entry stop as soon as the
         * handshake is over -- both koloq-dbg clients do, a `continue` sent
         * before the stop resumed nothing and the program then stayed
         * stopped for good. */
        uint64_t deadline = pal_time_monotonic_ns() + 5000ull * 1000000ull;
        while (g_dap.stop_on_entry && !(KQVM_DBG_LOAD(&g_dap.stopped) && g_dap.stop_reported) && g_dap.program_state != 2 &&
               !g_dap.disconnected &&
               pal_time_monotonic_ns() < deadline) {
            pal_cond_timedwait(g_dap.cv, g_dap.mx, deadline);
        }
        pal_mutex_unlock(g_dap.mx);
        kqvm_dap_respond(req, 1, NULL, NULL);
    } else if (strcmp(command, "threads") == 0) {
        kqvm_dap_on_threads(req);
    } else if (strcmp(command, "setBreakpoints") == 0) {
        kqvm_dap_on_set_breakpoints(req);
    } else if (strcmp(command, "setExceptionBreakpoints") == 0) {
        kqvm_dap_on_set_exception_breakpoints(req);
    } else if (strcmp(command, "exceptionInfo") == 0) {
        kqvm_dap_on_exception_info(req);
    } else if (strcmp(command, "setFunctionBreakpoints") == 0) {
        kqvm_dap_on_set_function_breakpoints(req);
    } else if (strcmp(command, "readMemory") == 0) {
        kqvm_dap_on_read_memory(req);
    } else if (strcmp(command, "disassemble") == 0) {
        kqvm_dap_on_disassemble(req);
    } else if (strcmp(command, "continue") == 0) {
        kqvm_dap_on_continue(req);
    } else if (strcmp(command, "next") == 0) {
        kqvm_dap_on_step(req, KQVM_DAP_STEP_OVER);
    } else if (strcmp(command, "stepIn") == 0) {
        kqvm_dap_on_step(req, KQVM_DAP_STEP_IN);
    } else if (strcmp(command, "stepOut") == 0) {
        kqvm_dap_on_step(req, KQVM_DAP_STEP_OUT);
    } else if (strcmp(command, "pause") == 0) {
        kqvm_dap_on_pause(req);
    } else if (strcmp(command, "terminateThreads") == 0) {
        kqvm_dap_on_terminate_threads(req);
    } else if (strcmp(command, "loadedSources") == 0) {
        kqvm_dap_on_loaded_sources(req);
    } else if (strcmp(command, "dataBreakpointInfo") == 0) {
        kqvm_dap_on_data_breakpoint_info(req);
    } else if (strcmp(command, "setDataBreakpoints") == 0) {
        kqvm_dap_on_set_data_breakpoints(req);
    } else if (strcmp(command, "stackTrace") == 0) {
        kqvm_dap_on_stack_trace(req);
    } else if (strcmp(command, "scopes") == 0) {
        kqvm_dap_on_scopes(req);
    } else if (strcmp(command, "variables") == 0) {
        kqvm_dap_on_variables(req);
    } else if (strcmp(command, "evaluate") == 0) {
        kqvm_dap_on_evaluate(req);
    } else if (strcmp(command, "disconnect") == 0 && g_dap.listening) {
        kqvm_dap_respond(req, 1, NULL, NULL);
        g_dap.detach_requested = 1;    /* the client's loop ends here: the program runs on */
    } else if (strcmp(command, "disconnect") == 0) {
        kqvm_dap_on_disconnect(req);
    } else if (strcmp(command, "terminate") == 0 && g_dap.listening) {
        kqvm_dap_respond(req, 0, NULL, "The program is not this client's to end: disconnect to detach");
    } else if (strcmp(command, "terminate") == 0) {
        kqvm_dap_on_terminate(req);
    } else if (strcmp(command, "source") == 0) {
        /* A client asks for the text of a source it could not open: the adapter has no text
         * of its own (the program holds none), so it says where the client should look. */
        const kqvm_json_t* args = kqvm_json_get(req, "arguments");
        const char* path = kqvm_json_get_string(kqvm_json_get(args, "source"), "path");
        char message[512];
        snprintf(message, sizeof(message),
                 "The source '%s' is not on this machine where the debugger looked: give its directory "
                 "in sourceRoots (its package's name, or \"\" for a program compiled outside a package)",
                 path != NULL ? path : "?");
        kqvm_dap_respond(req, 0, NULL, message);
    } else {
        char message[160];
        snprintf(message, sizeof(message), "Unknown command: %s", command);
        kqvm_dap_respond(req, 0, NULL, message);
    }
    kqvm_json_free(req);
}

void kqvm_dap_request_loop(void* arg) {
    (void)arg;
    for (;;) {
        kqvm_json_t* req = kqvm_dap_read_message();
        if (req == NULL) {
            break; /* the client went away */
        }
        kqvm_dap_dispatch(req);
        if (g_dap.detach_requested) {
            break;
        }
    }
    if (g_dap.listening) {
        /* an attached client: it leaves, the program does not */
        kqvm_dap_detach();
        kqvm_dap_client_gone();
        return;
    }
    pal_mutex_lock(g_dap.mx);
    int state = g_dap.program_state;
    g_dap.disconnected = 1;
    pal_cond_broadcast(g_dap.cv);
    pal_mutex_unlock(g_dap.mx);
    if (state != 2) {
        kqvm_dap_exit_now(0);
    }
}

#endif /* KQVM_ENABLE_DEBUG */
