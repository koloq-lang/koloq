/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* `log`'s host (0x1C01-0x1C02): whether a host takes this process's entries, and the hand-off
 * of one entry to it, before any formatting. The host is attached by the embedder
 * (include/kqvm/log_host.h), never by Koloq code. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "kqvm/cpu.h"
#include "kqvm/log_host.h"
#include "kqvm/native.h"
#include "kqvm/opcode.h"
#include "kqvm/pal.h"

#define KQVM_NATIVE_ID_LOG_HOST_ATTACHED 0x1C01u
#define KQVM_NATIVE_ID_LOG_HOST_TAKE 0x1C02u

/* Set before the program runs and cleared after it stops: read without a lock. */
static kqvm_log_host_take_fn g_log_take = NULL;
static void* g_log_ctx = NULL;

int kqvm_log_host_attach(kqvm_log_host_take_fn take, void* ctx) {
    if (take == NULL || g_log_take != NULL) {
        return 0;
    }
    g_log_ctx = ctx;
    g_log_take = take;
    return 1;
}

void kqvm_log_host_detach(void) {
    g_log_take = NULL;
    g_log_ctx = NULL;
}

static void kqvm_log_host_stderr(void* ctx, const kqvm_log_entry_t* entry) {
    (void)ctx;
    /* one write per entry: the lines of two actors do not interleave */
    size_t cap = 96 + strlen(entry->message);
    for (uint32_t i = 0; i < entry->field_count; i++) {
        cap += strlen(entry->keys[i]) + strlen(entry->values[i]) + 2;
    }
    char* line = (char*)pal_alloc(cap);
    if (line == NULL) {
        return;
    }
    int n = snprintf(line, cap, "log host: %d %lld actor %llu", (int)entry->level, (long long)entry->epoch_ms,
                     (unsigned long long)entry->actor_id);
    size_t at = n > 0 ? (size_t)n : 0;
    for (uint32_t i = 0; i < entry->field_count && at < cap; i++) {
        n = snprintf(line + at, cap - at, " %s=%s", entry->keys[i], entry->values[i]);
        at += n > 0 ? (size_t)n : 0;
    }
    if (at < cap) {
        n = snprintf(line + at, cap - at, " | %s\n", entry->message);
        at += n > 0 ? (size_t)n : 0;
    }
    fwrite(line, 1, at < cap ? at : cap - 1, stderr);
    fflush(stderr);
    pal_free(line);
}

int kqvm_log_host_attach_stderr(void) {
    return kqvm_log_host_attach(kqvm_log_host_stderr, NULL);
}

/* `log_host_attached() -> bool`: whether a host takes this process's entries. */
static int kqvm_native_log_host_attached(kqvm_cpu_t* cpu) {
    kqvm_val_t v;
    v.tag = KQVM_TYPE_BOOL;
    v.as.u64 = g_log_take != NULL ? 1u : 0u;
    kqvm_native_write_stack(cpu, 0, v);
    return 1;
}

/* A string of the heap as a fresh NUL-terminated copy; "" for nil. */
static char* kqvm_log_copy_string(kqvm_cpu_t* cpu, uint64_t str) {
    uint32_t len = 0;
    const uint8_t* bytes = str != 0 ? kqvm_string_bytes(cpu->mem, str, &len) : NULL;
    char* out = (char*)pal_alloc((size_t)len + 1);
    if (out == NULL) {
        return NULL;
    }
    if (len > 0) {
        memcpy(out, bytes, len);
    }
    out[len] = '\0';
    return out;
}

/* The strings of an `array<string>` as copies; their count in `out_count`, 0 for nil. */
static char** kqvm_log_copy_strings(kqvm_cpu_t* cpu, uint64_t array, uint32_t* out_count) {
    *out_count = 0;
    kqvm_array_view_t view;
    if (array == 0 || !kqvm_array_load(cpu, array, &view) || view.size == 0) {
        return NULL;
    }
    char** out = (char**)pal_alloc(sizeof(char*) * view.size);
    if (out == NULL) {
        return NULL;
    }
    for (uint32_t i = 0; i < view.size; i++) {
        uint64_t str = 0;
        memcpy(&str, kqvm_mem_ptr(cpu->mem, view.elements_off + (uint64_t)i * view.elem_size), 8);
        out[i] = kqvm_log_copy_string(cpu, str);
        if (out[i] == NULL) {
            for (uint32_t k = 0; k < i; k++) pal_free(out[k]);
            pal_free(out);
            return NULL;
        }
    }
    *out_count = view.size;
    return out;
}

/* `log_host_take(level: int32, epoch_ms: int64, keys: array<string>, values: array<string>,
 * message: string)`: hands one entry to the host, with the actor that wrote it; nothing
 * without a host. The keys and values pair up to the shorter of the two. */
static int kqvm_native_log_host_take(kqvm_cpu_t* cpu) {
    kqvm_log_host_take_fn take = g_log_take;
    if (take == NULL) {
        return 1;
    }
    size_t d0, d1, d2, d3, d4;
    kqvm_val_t level = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_val_t epoch = kqvm_native_read_stack(cpu, d0, &d1);
    kqvm_val_t keys = kqvm_native_read_stack(cpu, d0 + d1, &d2);
    kqvm_val_t values = kqvm_native_read_stack(cpu, d0 + d1 + d2, &d3);
    kqvm_val_t message = kqvm_native_read_stack(cpu, d0 + d1 + d2 + d3, &d4);
    uint32_t key_count = 0, value_count = 0;
    char** key_strs = kqvm_log_copy_strings(cpu, keys.as.u64, &key_count);
    char** value_strs = kqvm_log_copy_strings(cpu, values.as.u64, &value_count);
    char* text = kqvm_log_copy_string(cpu, message.as.u64);
    if (text != NULL) {
        kqvm_log_entry_t entry;
        entry.level = (int32_t)level.as.i64;
        entry.epoch_ms = epoch.as.i64;
        entry.field_count = key_count < value_count ? key_count : value_count;
        entry.keys = (const char* const*)key_strs;
        entry.values = (const char* const*)value_strs;
        entry.message = text;
        entry.actor_id = cpu->actor_id;
        take(g_log_ctx, &entry);
    }
    for (uint32_t i = 0; i < key_count; i++) pal_free(key_strs[i]);
    for (uint32_t i = 0; i < value_count; i++) pal_free(value_strs[i]);
    pal_free(key_strs);
    pal_free(value_strs);
    pal_free(text);
    return 1;
}

int kqvm_native_dispatch_log(kqvm_cpu_t* cpu, uint32_t native_id) {
    switch (native_id) {
        case KQVM_NATIVE_ID_LOG_HOST_ATTACHED: return kqvm_native_log_host_attached(cpu);
        case KQVM_NATIVE_ID_LOG_HOST_TAKE: return kqvm_native_log_host_take(cpu);
        default:
            cpu->fault_opcode = KQVM_OP_CALLN;
            cpu->status = KQVM_STATUS_FAULTED;
            return 0;
    }
}
