/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* `sys` (15 ids, 0x0410-0x041E): system metrics and
 * process/user identity -- logical CPU count, physical/available RAM,
 * per-filesystem disk usage, page size, the current user/host/process
 * identity, and the machine's load and network counters. The first twelve
 * follow one shared contract:
 * natives never raise/fault on an unavailable value -- an unknown number
 * is `-1`, an unknown string is `""` -- the pure-Koloq `sys` module turns
 * the genuine "not available on this platform" cases into a real
 * `SysException` itself (same "validity is a separate, non-throwing
 * concern" shape already established by `convert`).
 * The last three (load average, CPU times, network counters) raise
 * `SysException` themselves, with the system's reason as its message: an
 * empty network table is then a real answer, not a failure in disguise.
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
#define KQVM_NATIVE_ID_SYS_LOAD_AVERAGE 0x041Cu
#define KQVM_NATIVE_ID_SYS_CPU_TIMES 0x041Du
#define KQVM_NATIVE_ID_SYS_NET_COUNTERS_ALL 0x041Eu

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

/* The `SysException` of these natives, with the PAL's reason. */
static int kqvm_native_sys_raise(kqvm_cpu_t* cpu, const char* why) {
    return kqvm_cpu_throw_exception_with_message(cpu, KQVM_OP_CALLN, "sys_SysException", why, strlen(why));
}

static int kqvm_native_sys_fault(kqvm_cpu_t* cpu) {
    cpu->fault_opcode = KQVM_OP_CALLN;
    cpu->status = KQVM_STATUS_FAULTED;
    return 0;
}

/* sys_load_average() -> array<float64>: [1 min, 5 min, 15 min]. */
static int kqvm_native_sys_load_average(kqvm_cpu_t* cpu) {
    double load[3];
    char why[256];
    if (!pal_sys_load_average(load, why, sizeof(why))) {
        return kqvm_native_sys_raise(cpu, why);
    }
    kqvm_type_id_t array_type;
    kqvm_val_t result;
    if (!kqvm_find_dynamic_array_type(cpu->rtti, KQVM_TYPE_FLOAT64, &array_type) ||
        !kqvm_array_create(cpu, array_type, 3, 3, 1, &result)) {
        return kqvm_native_sys_fault(cpu);
    }
    kqvm_array_view_t view;
    kqvm_array_load(cpu, result.as.u64, &view);
    memcpy(kqvm_mem_ptr(cpu->mem, view.elements_off), load, sizeof(load));
    kqvm_native_write_stack(cpu, 0, result);
    return 1;
}

/* sys_cpu_times() -> array<int64>: [user, system, idle], milliseconds. */
static int kqvm_native_sys_cpu_times(kqvm_cpu_t* cpu) {
    int64_t times[3];
    char why[256];
    if (!pal_sys_cpu_times(times, why, sizeof(why))) {
        return kqvm_native_sys_raise(cpu, why);
    }
    kqvm_type_id_t array_type;
    kqvm_val_t result;
    if (!kqvm_find_dynamic_array_type(cpu->rtti, KQVM_TYPE_INT64, &array_type) ||
        !kqvm_array_create(cpu, array_type, 3, 3, 1, &result)) {
        return kqvm_native_sys_fault(cpu);
    }
    kqvm_array_view_t view;
    kqvm_array_load(cpu, result.as.u64, &view);
    memcpy(kqvm_mem_ptr(cpu->mem, view.elements_off), times, sizeof(times));
    kqvm_native_write_stack(cpu, 0, result);
    return 1;
}

/* sys_net_counters_all() -> array<struct NetCounters>: every interface, in one
 * reading of the system's table, built natively. The struct's fields are found
 * by name, so their order in sys.kq is free. */
static int kqvm_native_sys_net_counters_all(kqvm_cpu_t* cpu) {
    pal_net_counters_t* rows = NULL;
    uint32_t count = 0;
    char why[256];
    if (!pal_sys_net_counters(&rows, &count, why, sizeof(why))) {
        return kqvm_native_sys_raise(cpu, why);
    }
    static const char* const names[6] = {"name", "loopback", "bytes_received", "bytes_sent", "packets_received",
                                         "packets_sent"};
    int64_t offsets[6];
    kqvm_type_id_t struct_type = kqvm_rtti_find_type_by_name(cpu->rtti, "sys_NetCounters");
    kqvm_type_id_t array_type = 0;
    kqvm_val_t result = kqvm_val_none(); /* read only once created; MSVC C4701 */
    int ok = struct_type != 0 && kqvm_find_dynamic_array_type(cpu->rtti, struct_type, &array_type);
    for (int f = 0; ok && f < 6; f++) {
        ok = kqvm_rtti_field_offset_by_name(cpu->rtti, struct_type, names[f], &offsets[f]);
    }
    if (ok) {
        ok = kqvm_array_create(cpu, array_type, count, count, 1, &result);
    }
    if (!ok) {
        pal_free(rows);
        return kqvm_native_sys_fault(cpu);
    }
    /* Zeroed and published BEFORE the loop, which allocates a name per row:
     * the GC never scans this C frame, and may move the array. */
    kqvm_array_view_t view;
    kqvm_array_load(cpu, result.as.u64, &view);
    if (count > 0) {
        memset(kqvm_mem_ptr(cpu->mem, view.elements_off), 0, (size_t)count * view.elem_size);
    }
    kqvm_native_write_stack(cpu, 0, result);
    for (uint32_t i = 0; i < count; i++) {
        uint64_t name_addr = kqvm_cpu_alloc_string_result(cpu, rows[i].name, strlen(rows[i].name));
        size_t d0;
        kqvm_val_t array_now = kqvm_native_read_stack(cpu, 0, &d0);
        kqvm_array_load(cpu, array_now.as.u64, &view);
        uint64_t entry = view.elements_off + (uint64_t)i * view.elem_size;
        int64_t counters[4] = {rows[i].bytes_received, rows[i].bytes_sent, rows[i].packets_received,
                               rows[i].packets_sent};
        kqvm_val_encode(kqvm_val_address(KQVM_TYPE_STRING, name_addr),
                        kqvm_mem_ptr(cpu->mem, entry + (uint64_t)offsets[0]));
        kqvm_val_encode(kqvm_val_i64(KQVM_TYPE_BOOL, rows[i].loopback ? 1 : 0),
                        kqvm_mem_ptr(cpu->mem, entry + (uint64_t)offsets[1]));
        for (int f = 0; f < 4; f++) {
            kqvm_val_encode(kqvm_val_i64(KQVM_TYPE_INT64, counters[f]),
                            kqvm_mem_ptr(cpu->mem, entry + (uint64_t)offsets[2 + f]));
        }
    }
    pal_free(rows);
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
        case KQVM_NATIVE_ID_SYS_LOAD_AVERAGE: return kqvm_native_sys_load_average(cpu);
        case KQVM_NATIVE_ID_SYS_CPU_TIMES: return kqvm_native_sys_cpu_times(cpu);
        case KQVM_NATIVE_ID_SYS_NET_COUNTERS_ALL: return kqvm_native_sys_net_counters_all(cpu);
        default:
            cpu->fault_opcode = KQVM_OP_CALLN;
            cpu->status = KQVM_STATUS_FAULTED;
            return 0;
    }
}
#endif /* KQVM_ENABLE_SYS */
