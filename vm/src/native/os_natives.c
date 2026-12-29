/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* `os` (7 ids, 0x0901-0x0907): command-line arguments,
 * environment variables, platform name, and process exit -- covers the
 * CURRENT process only (sub-processes are `process`).
 * `os_args`/`os_env_keys` return a single
 * newline-joined string rather than a native-built `array<string>` (the
 * real `os.kq` splits it in pure Koloq via `string.split`): it keeps these natives
 * simple and avoids constructing heap arrays from C for something pure
 * Koloq already does just as well.
 */
#include "kqvm/profile.h"
#include "kqvm/native.h"

/* The program's arguments are kept with the module off too: main.c sets them
 * whatever the build, and the module's natives read them when it is on. */
#include "kqvm/opcode.h"
#include "kqvm/pal.h"

#include <stdlib.h>
#include <string.h>

#define KQVM_NATIVE_ID_OS_ARGS 0x0901u
#define KQVM_NATIVE_ID_OS_GET_ENV 0x0902u
#define KQVM_NATIVE_ID_OS_SET_ENV 0x0903u
#define KQVM_NATIVE_ID_OS_ENV_KEYS 0x0904u
#define KQVM_NATIVE_ID_OS_PLATFORM 0x0905u
#define KQVM_NATIVE_ID_OS_EXIT 0x0906u
#define KQVM_NATIVE_ID_OS_HAS_ENV 0x0907u
#define KQVM_NATIVE_ID_OS_ERROR 0x0908u

/* Set once, single-threaded, from main.c's own argv before any worker
 * starts (see cpu.h's own doc comment on kqvm_os_set_program_args) -- read-
 * only afterward, so os_args() needs no mutex, unlike random/text/hash's
 * own genuinely mutable module-global state.
 */
static char* g_kqvm_os_args_joined = NULL;
static size_t g_kqvm_os_args_joined_len = 0;

void kqvm_os_set_program_args(const char* file_path, const char* const* passthrough, int passthrough_count) {
    size_t total = strlen(file_path);
    for (int i = 0; i < passthrough_count; i++) {
        total += 1 + strlen(passthrough[i]); /* +1 for the '\n' separator */
    }
    char* buf = (char*)malloc(total + 1);
    size_t pos = strlen(file_path);
    memcpy(buf, file_path, pos);
    for (int i = 0; i < passthrough_count; i++) {
        buf[pos++] = '\n';
        size_t len = strlen(passthrough[i]);
        memcpy(buf + pos, passthrough[i], len);
        pos += len;
    }
    buf[pos] = '\0';

    free(g_kqvm_os_args_joined);
    g_kqvm_os_args_joined = buf;
    g_kqvm_os_args_joined_len = pos;
}

#if KQVM_ENABLE_OS

static int kqvm_native_os_args(kqvm_cpu_t* cpu) {
    uint64_t addr = g_kqvm_os_args_joined
                        ? kqvm_cpu_alloc_string_result(cpu, g_kqvm_os_args_joined, g_kqvm_os_args_joined_len)
                        : kqvm_cpu_alloc_string_result(cpu, "", 0);
    kqvm_native_write_stack(cpu, 0, kqvm_val_address(KQVM_TYPE_STRING, addr));
    return 1;
}

/* Reads a STRING argument's bytes into a malloc'd, NUL-terminated copy
 * (freed by the caller) -- the environment PAL calls need a real C string,
 * and a Koloq string's own raw bytes are never NUL-terminated.
 */
static int kqvm_native_os_read_cstr_arg(kqvm_cpu_t* cpu, size_t sp_delta, size_t* out_delta, const char** out_cstr) {
    kqvm_val_t arg = kqvm_native_read_stack(cpu, sp_delta, out_delta);
    if (arg.tag != KQVM_TYPE_STRING) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    uint32_t len;
    const uint8_t* bytes = kqvm_string_bytes(cpu->mem, arg.as.u64, &len);
    char* buf = (char*)malloc(len + 1);
    memcpy(buf, bytes, len);
    buf[len] = '\0';
    *out_cstr = buf;
    return 1;
}

static int kqvm_native_os_get_env(kqvm_cpu_t* cpu) {
    size_t d0;
    const char* name;
    if (!kqvm_native_os_read_cstr_arg(cpu, 0, &d0, &name)) {
        return 0;
    }
    char* value = pal_env_get(name);
    uint64_t addr = kqvm_cpu_alloc_string_result(cpu, value ? value : "", value ? strlen(value) : 0);
    pal_free(value);
    free((void*)name);
    kqvm_native_write_stack(cpu, d0, kqvm_val_address(KQVM_TYPE_STRING, addr));
    return 1;
}

/* (name: string, value: string) -> void -- no RESV_IMM at the call site. */
static int kqvm_native_os_set_env(kqvm_cpu_t* cpu) {
    size_t d0, d1;
    const char* name;
    if (!kqvm_native_os_read_cstr_arg(cpu, 0, &d0, &name)) {
        return 0;
    }
    const char* value;
    if (!kqvm_native_os_read_cstr_arg(cpu, d0, &d1, &value)) {
        free((void*)name);
        return 0;
    }
    pal_env_set(name, value);
    free((void*)name);
    free((void*)value);
    return 1;
}

/* The names, '\n'-joined, built in two passes over pal_env_for_each_name:
 * one to size the buffer, one to fill it. `cap` guards the fill pass in case
 * the environment grew in between. */
typedef struct {
    char* buf;
    size_t cap;
    size_t pos;
    size_t count;
} kqvm_os_env_keys_t;

static void kqvm_os_env_keys_measure(const char* name, size_t len, void* ctx) {
    kqvm_os_env_keys_t* k = (kqvm_os_env_keys_t*)ctx;
    (void)name;
    k->pos += len + (k->count > 0 ? 1 : 0);
    k->count++;
}

static void kqvm_os_env_keys_fill(const char* name, size_t len, void* ctx) {
    kqvm_os_env_keys_t* k = (kqvm_os_env_keys_t*)ctx;
    size_t need = len + (k->count > 0 ? 1 : 0);
    if (k->pos + need > k->cap) {
        return;
    }
    if (k->count > 0) {
        k->buf[k->pos++] = '\n';
    }
    memcpy(k->buf + k->pos, name, len);
    k->pos += len;
    k->count++;
}

static int kqvm_native_os_env_keys(kqvm_cpu_t* cpu) {
    kqvm_os_env_keys_t k = {NULL, 0, 0, 0};
    pal_env_for_each_name(kqvm_os_env_keys_measure, &k);
    k.cap = k.pos;
    k.buf = (char*)malloc(k.cap > 0 ? k.cap : 1);
    if (k.buf == NULL) {
        kqvm_cpu_signal_heap_exhausted(cpu);
        return 1;
    }
    k.pos = 0;
    k.count = 0;
    pal_env_for_each_name(kqvm_os_env_keys_fill, &k);
    uint64_t addr = kqvm_cpu_alloc_string_result(cpu, k.buf, k.pos);
    free(k.buf);
    kqvm_native_write_stack(cpu, 0, kqvm_val_address(KQVM_TYPE_STRING, addr));
    return 1;
}

/* os_error() -> string: why the last native that failed on a system call failed, "" when it
 * gave no cause -- "no such file or directory (ENOENT)". Read by the standard library right
 * after the failure, on the same CPU. */
static int kqvm_native_os_error(kqvm_cpu_t* cpu) {
    char text[96];
    kqvm_native_os_error_describe(cpu->os_error_kind, cpu->os_error_code, text, sizeof(text));
    uint64_t addr = kqvm_cpu_alloc_string_result(cpu, text, strlen(text));
    kqvm_native_write_stack(cpu, 0, kqvm_val_address(KQVM_TYPE_STRING, addr));
    return 1;
}

static int kqvm_native_os_platform(kqvm_cpu_t* cpu) {
    const char* name = pal_platform_name();
    uint64_t addr = kqvm_cpu_alloc_string_result(cpu, name, strlen(name));
    kqvm_native_write_stack(cpu, 0, kqvm_val_address(KQVM_TYPE_STRING, addr));
    return 1;
}

static int kqvm_native_os_has_env(kqvm_cpu_t* cpu) {
    size_t d0;
    const char* name;
    if (!kqvm_native_os_read_cstr_arg(cpu, 0, &d0, &name)) {
        return 0;
    }
    char* value = pal_env_get(name);
    int present = (value != NULL);
    pal_free(value);
    free((void*)name);
    kqvm_native_write_stack(cpu, d0, kqvm_val_bool(present));
    return 1;
}

/* (code: int32) -> void, but really: terminate the whole VM run, exactly
 * like the HALT opcode (TARGET(HALT), cpu.c) does. Setting cpu->status to
 * KQVM_STATUS_HALTED (not FAULTED) and returning 0 is a deliberate, dual
 * use of TARGET(CALN_IMM)'s own "native returned 0 -> return cpu->status
 * to the caller of kqvm_cpu_run" contract -- every OTHER native that
 * returns 0 does so on a genuine fault, but the contract itself is
 * agnostic to WHICH terminal status the native sets before returning 0,
 * and this is the only clean way to unwind out of the whole dispatch
 * loop from inside a native (matching os_exit's own reference contract:
 * "terminate the process").
 */
static int kqvm_native_os_exit(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t code_v = kqvm_native_read_stack(cpu, 0, &d0);
    if (cpu->self_actor != NULL) {
        /* From an actor, halting its own CPU would stop only the actor: the
         * root would go on, and the process end later with the root's status.
         * The guide promises the end of the process, at once:
         * every output stream is flushed (the program's files included), then
         * the process ends with `code` -- the other actors get no onStop: no actor
         * is shut down first. */
#if KQVM_ENABLE_PROFILE
        kqvm_profile_dump();
#endif
        kqvm_gc_report();
        kqvm_io_flush_outputs();
        pal_process_exit_now(pal_console_close((int)(int32_t)code_v.as.i64));
    }
    /* From the root: the halt below ends the run, and main ends the process at once
     * (exit_requested) -- an orderly end would wait for every running message and join
     * the workers, and an actor blocked in a native `accept` would keep the process
     * alive. */
    cpu->exit_requested = 1;
    cpu->halt_code = (int32_t)code_v.as.i64;
    cpu->status = KQVM_STATUS_HALTED;
    return 0;
}

int kqvm_native_dispatch_os(kqvm_cpu_t* cpu, uint32_t native_id) {
    switch (native_id) {
        case KQVM_NATIVE_ID_OS_ARGS: return kqvm_native_os_args(cpu);
        case KQVM_NATIVE_ID_OS_GET_ENV: return kqvm_native_os_get_env(cpu);
        case KQVM_NATIVE_ID_OS_SET_ENV: return kqvm_native_os_set_env(cpu);
        case KQVM_NATIVE_ID_OS_ENV_KEYS: return kqvm_native_os_env_keys(cpu);
        case KQVM_NATIVE_ID_OS_PLATFORM: return kqvm_native_os_platform(cpu);
        case KQVM_NATIVE_ID_OS_EXIT: return kqvm_native_os_exit(cpu);
        case KQVM_NATIVE_ID_OS_HAS_ENV: return kqvm_native_os_has_env(cpu);
        case KQVM_NATIVE_ID_OS_ERROR: return kqvm_native_os_error(cpu);
        default:
            cpu->fault_opcode = KQVM_OP_CALLN;
            cpu->status = KQVM_STATUS_FAULTED;
            return 0;
    }
}
#endif /* KQVM_ENABLE_OS */
