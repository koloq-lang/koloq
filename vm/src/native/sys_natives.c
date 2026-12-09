/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* `sys` (12 ids, 0x0410-0x041B): system metrics and
 * process/user identity -- logical CPU count, physical/available RAM,
 * per-filesystem disk usage, page size, and the current user/host/process
 * identity. Every wrapper here follows one shared contract:
 * natives never raise/fault on an unavailable value -- an unknown number
 * is `-1`, an unknown string is `""` -- the pure-Koloq `sys` module turns
 * the genuine "not available on this platform" cases into a real
 * `SysException` itself (same "validity is a separate, non-throwing
 * concern" shape already established by `convert`).
 *
 * Every platform-specific detail (there's no single portable POSIX
 * sysconf name for physical memory; macOS needs sysctl/Mach APIs where
 * Linux has sysconf/proc) lives in the new pal_sys_* primitives (pal.h,
 * pal_posix.c), not here -- this file is pure ABI plumbing (read args,
 * call PAL, write the result).
 */
#include "kqvm/native.h"

#if KQVM_ENABLE_SYS
#include "kqvm/opcode.h"
#include "kqvm/pal.h"

#include <stdlib.h>
#include <string.h>

#define KQVM_NATIVE_ID_SYS_CPU_COUNT 0x0410u
#define KQVM_NATIVE_ID_SYS_TOTAL_MEMORY 0x0411u
#define KQVM_NATIVE_ID_SYS_AVAILABLE_MEMORY 0x0412u
#define KQVM_NATIVE_ID_SYS_DISK_TOTAL 0x0413u
#define KQVM_NATIVE_ID_SYS_DISK_FREE 0x0414u
#define KQVM_NATIVE_ID_SYS_DISK_USED 0x0415u
#define KQVM_NATIVE_ID_SYS_USER_NAME 0x0416u
#define KQVM_NATIVE_ID_SYS_USER_ID 0x0417u
#define KQVM_NATIVE_ID_SYS_HOME_DIR 0x0418u
#define KQVM_NATIVE_ID_SYS_HOSTNAME 0x0419u
#define KQVM_NATIVE_ID_SYS_PROCESS_ID 0x041Au
#define KQVM_NATIVE_ID_SYS_PAGE_SIZE 0x041Bu

static int kqvm_native_sys_cpu_count(kqvm_cpu_t* cpu) {
    kqvm_native_write_stack(cpu, 0, kqvm_val_i64(KQVM_TYPE_INT32, (int64_t)pal_sys_cpu_count()));
    return 1;
}

static int kqvm_native_sys_total_memory(kqvm_cpu_t* cpu) {
    kqvm_native_write_stack(cpu, 0, kqvm_val_i64(KQVM_TYPE_INT64, pal_sys_total_memory()));
    return 1;
}

static int kqvm_native_sys_available_memory(kqvm_cpu_t* cpu) {
    kqvm_native_write_stack(cpu, 0, kqvm_val_i64(KQVM_TYPE_INT64, pal_sys_available_memory()));
    return 1;
}

static int kqvm_native_sys_page_size(kqvm_cpu_t* cpu) {
    kqvm_native_write_stack(cpu, 0, kqvm_val_i64(KQVM_TYPE_INT64, pal_sys_page_size()));
    return 1;
}

static int kqvm_native_sys_user_id(kqvm_cpu_t* cpu) {
    kqvm_native_write_stack(cpu, 0, kqvm_val_i64(KQVM_TYPE_INT64, pal_sys_user_id()));
    return 1;
}

static int kqvm_native_sys_process_id(kqvm_cpu_t* cpu) {
    kqvm_native_write_stack(cpu, 0, kqvm_val_i64(KQVM_TYPE_INT64, pal_sys_process_id()));
    return 1;
}

/* Shared (path: string) -> int64 shape for disk_total/free/used --
 * `field` selects which of pal_sys_disk_usage's three outputs to return.
 * A path that can't be statted (or a non-STRING argument) yields -1, not
 * a fault -- a native never raises here (a
 * bad PATH is an expected, common runtime condition here, unlike a bad
 * ARGUMENT TYPE, which every other module in this catalog still faults
 * on as a "shouldn't happen for a real compiled caller" case).
 */
static int kqvm_native_sys_disk(kqvm_cpu_t* cpu, int field) {
    size_t d0;
    kqvm_val_t path_v = kqvm_native_read_stack(cpu, 0, &d0);
    if (path_v.tag != KQVM_TYPE_STRING) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    uint32_t len;
    const uint8_t* bytes = kqvm_string_bytes(cpu->mem, path_v.as.u64, &len);
    /* A NUL-terminated copy of the path, on the heap, not a VLA
     * (`char path_buf[len + 1]`) -- MSVC has no VLAs, and a
     * string-sized VLA could overflow the C stack on POSIX too. Out of memory
     * is reported like a failed heap allocation, not answered with -1. */
    char* path_buf = (char*)malloc((size_t)len + 1);
    if (path_buf == NULL) {
        kqvm_cpu_signal_heap_exhausted(cpu);
        return 1;
    }
    memcpy(path_buf, bytes, len);
    path_buf[len] = '\0';

    int64_t total = -1, free_bytes = -1, used = -1;
    int64_t result = -1;
    if (pal_sys_disk_usage(path_buf, &total, &free_bytes, &used)) {
        result = (field == 0) ? total : (field == 1) ? free_bytes : used;
    }
    free(path_buf);
    kqvm_native_write_stack(cpu, d0, kqvm_val_i64(KQVM_TYPE_INT64, result));
    return 1;
}

static int kqvm_native_sys_disk_total(kqvm_cpu_t* cpu) {
    return kqvm_native_sys_disk(cpu, 0);
}

static int kqvm_native_sys_disk_free(kqvm_cpu_t* cpu) {
    return kqvm_native_sys_disk(cpu, 1);
}

static int kqvm_native_sys_disk_used(kqvm_cpu_t* cpu) {
    return kqvm_native_sys_disk(cpu, 2);
}

static int kqvm_native_sys_user_name(kqvm_cpu_t* cpu) {
    char buf[256];
    size_t len = pal_sys_user_name(buf, sizeof(buf));
    uint64_t addr = kqvm_cpu_alloc_string_result(cpu, buf, len);
    kqvm_native_write_stack(cpu, 0, kqvm_val_address(KQVM_TYPE_STRING, addr));
    return 1;
}

static int kqvm_native_sys_home_dir(kqvm_cpu_t* cpu) {
    char buf[1024];
    size_t len = pal_sys_home_dir(buf, sizeof(buf));
    uint64_t addr = kqvm_cpu_alloc_string_result(cpu, buf, len);
    kqvm_native_write_stack(cpu, 0, kqvm_val_address(KQVM_TYPE_STRING, addr));
    return 1;
}

static int kqvm_native_sys_hostname(kqvm_cpu_t* cpu) {
    char buf[256];
    size_t len = pal_sys_hostname(buf, sizeof(buf));
    uint64_t addr = kqvm_cpu_alloc_string_result(cpu, buf, len);
    kqvm_native_write_stack(cpu, 0, kqvm_val_address(KQVM_TYPE_STRING, addr));
    return 1;
}

int kqvm_native_dispatch_sys(kqvm_cpu_t* cpu, uint32_t native_id) {
    switch (native_id) {
        case KQVM_NATIVE_ID_SYS_CPU_COUNT: return kqvm_native_sys_cpu_count(cpu);
        case KQVM_NATIVE_ID_SYS_TOTAL_MEMORY: return kqvm_native_sys_total_memory(cpu);
        case KQVM_NATIVE_ID_SYS_AVAILABLE_MEMORY: return kqvm_native_sys_available_memory(cpu);
        case KQVM_NATIVE_ID_SYS_DISK_TOTAL: return kqvm_native_sys_disk_total(cpu);
        case KQVM_NATIVE_ID_SYS_DISK_FREE: return kqvm_native_sys_disk_free(cpu);
        case KQVM_NATIVE_ID_SYS_DISK_USED: return kqvm_native_sys_disk_used(cpu);
        case KQVM_NATIVE_ID_SYS_USER_NAME: return kqvm_native_sys_user_name(cpu);
        case KQVM_NATIVE_ID_SYS_USER_ID: return kqvm_native_sys_user_id(cpu);
        case KQVM_NATIVE_ID_SYS_HOME_DIR: return kqvm_native_sys_home_dir(cpu);
        case KQVM_NATIVE_ID_SYS_HOSTNAME: return kqvm_native_sys_hostname(cpu);
        case KQVM_NATIVE_ID_SYS_PROCESS_ID: return kqvm_native_sys_process_id(cpu);
        case KQVM_NATIVE_ID_SYS_PAGE_SIZE: return kqvm_native_sys_page_size(cpu);
        default:
            cpu->fault_opcode = KQVM_OP_CALLN;
            cpu->status = KQVM_STATUS_FAULTED;
            return 0;
    }
}
#endif /* KQVM_ENABLE_SYS */
