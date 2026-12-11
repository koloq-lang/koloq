/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* `lang.dynlib` (8 ids, 0x1201-0x1208): a thin facade
 * over the `.kqd` loader (dynlib_load.c) and the CPU's open/close
 * (rt_signal.c, kqvm_cpu_dynlib_open/_close -- the same paths DL_OPEN and
 * DL_CLOSE take, init and fini included).
 *
 * Convention: a native never throws. A failed load answers -1, an unknown
 * type MAX_UINT64, and the Koloq wrapper (lib/std/koloq/dynlib/dynlib.kq)
 * turns those into DynLibException.
 */
#include "kqvm/native.h"

#if KQVM_ENABLE_DYNLIB
#include <stdio.h>
#include <string.h>

#include "kqvm/dynlib.h"
#include "kqvm/opcode.h"

#define KQVM_NATIVE_ID_DYNLIB_LOAD 0x1201u
#define KQVM_NATIVE_ID_DYNLIB_IS_LOADED 0x1202u
#define KQVM_NATIVE_ID_DYNLIB_NAME 0x1203u
#define KQVM_NATIVE_ID_DYNLIB_PATH 0x1204u
#define KQVM_NATIVE_ID_DYNLIB_EXPORTS 0x1205u
#define KQVM_NATIVE_ID_DYNLIB_HAS 0x1206u
#define KQVM_NATIVE_ID_DYNLIB_TYPE_BY_NAME 0x1207u
#define KQVM_NATIVE_ID_DYNLIB_UNLOAD 0x1208u
#define KQVM_NATIVE_ID_DYNLIB_LAST_ERROR 0x1209u
#define KQVM_NATIVE_ID_DYNLIB_CALL 0x120Au
#define KQVM_NATIVE_ID_DYNLIB_CALL_VOID 0x120Bu

/* reflect_natives.c: an exported function of `scope` (NULL: any load) with boxed arguments */
int kqvm_reflect_call_in(kqvm_cpu_t* cpu, const kqvm_dynlib_t* scope, uint64_t name_str, uint64_t args_array,
                        int want_return, size_t delta);

static int kqvm_dynlib_fault(kqvm_cpu_t* cpu);

/* `dynlib_call(handle, name, args) -> Any` and `dynlib_call_void(handle, name, args) -> bool`
 * (Module.call, Module.call_void): the function `name` of THIS load, whatever another load of
 * the same module exports under that name. An unknown handle finds nothing. */
static int kqvm_native_dynlib_call(kqvm_cpu_t* cpu, int want_return) {
#if !KQVM_ENABLE_REFLECT
    /* A call by name is reflection's: a VM built without it has no such native. */
    (void)want_return;
    return kqvm_dynlib_fault(cpu);
#else
    size_t d0, d1, d2;
    kqvm_val_t handle_v = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_val_t name_v = kqvm_native_read_stack(cpu, d0, &d1);
    kqvm_val_t args_v = kqvm_native_read_stack(cpu, d0 + d1, &d2);
    const kqvm_dynlib_t* lib = NULL;
    if (cpu->dynlibs != NULL) {
        kqvm_dynlib_lock(cpu->dynlibs);
        lib = kqvm_dynlib_by_id(cpu->dynlibs, (uint32_t)handle_v.as.u64);
        kqvm_dynlib_unlock(cpu->dynlibs);
    }
    static const kqvm_dynlib_t nothing = {0};   /* an unknown handle: a load that exports nothing */
    return kqvm_reflect_call_in(cpu, lib != NULL ? lib : &nothing, name_v.as.u64, args_v.as.u64, want_return,
                               d0 + d1 + d2);
#endif
}

/* uint64 "no such type" -- the wrapper compares against 18446744073709551615. */
#define KQVM_DYNLIB_TYPE_NOT_FOUND UINT64_MAX

/* lang.dynlib.ExportKind -- MUST match `export enum ExportKind` in
 * dynlib.kq. A LABEL export has no ExportKind and is left out of exports(). */
#define KQVM_EXPORT_KIND_FUNCTION 0
#define KQVM_EXPORT_KIND_TYPE 1
#define KQVM_EXPORT_KIND_DATA 2

static int kqvm_dynlib_fault(kqvm_cpu_t* cpu) {
    cpu->fault_opcode = KQVM_OP_CALLN;
    cpu->status = KQVM_STATUS_FAULTED;
    return 0;
}

/* A Koloq string argument as a NUL-terminated C string (truncated to fit). */
static void kqvm_dynlib_arg_string(kqvm_cpu_t* cpu, uint64_t addr, char* out, size_t cap) {
    uint32_t len = 0;
    const uint8_t* bytes = kqvm_string_bytes(cpu->mem, addr, &len);
    size_t n = (bytes != NULL) ? ((size_t)len < cap - 1 ? (size_t)len : cap - 1) : 0;
    if (n > 0) {
        memcpy(out, bytes, n);
    }
    out[n] = '\0';
}

static void kqvm_dynlib_return_string(kqvm_cpu_t* cpu, size_t delta, const char* text) {
    uint64_t addr = kqvm_cpu_alloc_string_result(cpu, text, strlen(text));
    kqvm_native_write_stack(cpu, delta, kqvm_val_address(KQVM_TYPE_STRING, addr));
}

/* dynlib_load(path: string) -> int64: the handle id, or -1 on any load error. */
static int kqvm_native_dynlib_load(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t path_v = kqvm_native_read_stack(cpu, 0, &d0);
    char path[4096];
    kqvm_dynlib_arg_string(cpu, path_v.as.u64, path, sizeof(path));
    uint32_t id = 0;
    int st = KQVM_DYNLIB_OK;
    if (!kqvm_cpu_dynlib_open(cpu, path, &id, &st)) {
        return 0; /* the library's init faulted or halted */
    }
    int64_t result = (st == KQVM_DYNLIB_OK) ? (int64_t)id : -1;
    kqvm_native_write_stack(cpu, d0, kqvm_val_i64(KQVM_TYPE_INT64, result));
    return 1;
}

/* dynlib_last_error() -> string: why the last load failed, "" when it did not -- the status, and
 * the detail when there is one (a dependency, an API, an ABI, a refused function). */
static int kqvm_native_dynlib_last_error(kqvm_cpu_t* cpu) {
    char text[1200];
    text[0] = '\0';
    if (cpu->dynlibs != NULL) {
        kqvm_dynlib_lock(cpu->dynlibs);
        int st = cpu->dynlibs->last_status;
        if (st != KQVM_DYNLIB_OK) {
            const char* detail = cpu->dynlibs->error_detail;
            snprintf(text, sizeof(text), "%s%s%s", kqvm_dynlib_status_name((kqvm_dynlib_status_t)st),
                     detail[0] != '\0' ? " (" : "", detail);
            if (detail[0] != '\0') {
                strncat(text, ")", sizeof(text) - strlen(text) - 1);
            }
        }
        kqvm_dynlib_unlock(cpu->dynlibs);
    }
    kqvm_dynlib_return_string(cpu, 0, text);
    return 1;
}

/* dynlib_is_loaded(path: string) -> bool: loaded under exactly that name. */
static int kqvm_native_dynlib_is_loaded(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t path_v = kqvm_native_read_stack(cpu, 0, &d0);
    char path[4096];
    kqvm_dynlib_arg_string(cpu, path_v.as.u64, path, sizeof(path));
    int loaded = 0;
    if (cpu->dynlibs != NULL) {
        kqvm_dynlib_lock(cpu->dynlibs);
        loaded = kqvm_dynlib_by_name(cpu->dynlibs, path) != NULL;
        kqvm_dynlib_unlock(cpu->dynlibs);
    }
    kqvm_native_write_stack(cpu, d0, kqvm_val_i64(KQVM_TYPE_BOOL, loaded));
    return 1;
}

/* dynlib_name / dynlib_path(handle: int64) -> string ("" for an unknown handle). */
static int kqvm_native_dynlib_name_or_path(kqvm_cpu_t* cpu, int want_path) {
    size_t d0;
    kqvm_val_t handle_v = kqvm_native_read_stack(cpu, 0, &d0);
    char text[4096];
    text[0] = '\0';
    if (cpu->dynlibs != NULL) {
        kqvm_dynlib_lock(cpu->dynlibs);
        const kqvm_dynlib_t* lib = kqvm_dynlib_by_id(cpu->dynlibs, (uint32_t)handle_v.as.u64);
        if (lib != NULL) {
            const char* src = want_path ? lib->path : lib->name;
            size_t n = strlen(src);
            if (n >= sizeof(text)) {
                n = sizeof(text) - 1;
            }
            memcpy(text, src, n);
            text[n] = '\0';
        }
        kqvm_dynlib_unlock(cpu->dynlibs);
    }
    /* Copied out first: allocating the result may collect, and must not
     * run while the registry lock is held. */
    kqvm_dynlib_return_string(cpu, d0, text);
    return 1;
}

/* dynlib_has(handle: int64, symbol: string) -> bool: exported under that
 * name, whatever its kind or visibility (LibraryHandle.get_export). */
static int kqvm_native_dynlib_has(kqvm_cpu_t* cpu) {
    size_t d0, d1;
    kqvm_val_t handle_v = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_val_t sym_v = kqvm_native_read_stack(cpu, d0, &d1);
    char sym[4096];
    kqvm_dynlib_arg_string(cpu, sym_v.as.u64, sym, sizeof(sym));
    int has = 0;
    if (cpu->dynlibs != NULL) {
        kqvm_dynlib_lock(cpu->dynlibs);
        const kqvm_dynlib_t* lib = kqvm_dynlib_by_id(cpu->dynlibs, (uint32_t)handle_v.as.u64);
        has = lib != NULL && kqvm_dynlib_find_export(lib, sym) != NULL;
        kqvm_dynlib_unlock(cpu->dynlibs);
    }
    kqvm_native_write_stack(cpu, d0 + d1, kqvm_val_i64(KQVM_TYPE_BOOL, has));
    return 1;
}

/* dynlib_type_by_name(handle: int64, type_name: string) -> uint64: the
 * PROGRAM's id of a type the library exports as a TYPE, MAX_UINT64
 * otherwise. Every type of a library is imported when it loads
 * (doc/vm/dev/17, 17.7), so this is a lookup: the same id every time. */
static int kqvm_native_dynlib_type_by_name(kqvm_cpu_t* cpu) {
    size_t d0, d1;
    kqvm_val_t handle_v = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_val_t name_v = kqvm_native_read_stack(cpu, d0, &d1);
    char name[4096];
    kqvm_dynlib_arg_string(cpu, name_v.as.u64, name, sizeof(name));
    uint64_t result = KQVM_DYNLIB_TYPE_NOT_FOUND;
    if (cpu->dynlibs != NULL) {
        kqvm_dynlib_lock(cpu->dynlibs);
        const kqvm_dynlib_t* lib = kqvm_dynlib_by_id(cpu->dynlibs, (uint32_t)handle_v.as.u64);
        if (lib != NULL) {
            const kqvm_dynlib_export_t* e = kqvm_dynlib_find_export(lib, name);
            if (e != NULL && e->symbol_type == KQVM_DYNSYM_TYPE) {
                kqvm_type_id_t id = kqvm_dynlib_type_by_name(lib, name);
                if (id != 0) {
                    result = (uint64_t)id;
                }
            }
        }
        kqvm_dynlib_unlock(cpu->dynlibs);
    }
    kqvm_native_write_stack(cpu, d0 + d1, kqvm_val_i64(KQVM_TYPE_UINT64, (int64_t)kqvm_rtti_id_value(cpu->rtti, result)));
    return 1;
}

/* dynlib_unload(handle: int64) -> bool: true only when it was actually
 * unloaded (its ref count reached zero); its fini runs first. */
static int kqvm_native_dynlib_unload(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t handle_v = kqvm_native_read_stack(cpu, 0, &d0);
    int32_t unloaded = 0;
    if (!kqvm_cpu_dynlib_close(cpu, handle_v.as.u64, &unloaded)) {
        return 0; /* the library's fini faulted or halted */
    }
    kqvm_native_write_stack(cpu, d0, kqvm_val_i64(KQVM_TYPE_BOOL, unloaded != 0));
    return 1;
}

/* One entry of the exports() result, copied out of the registry so no
 * allocation happens while its lock is held. */
typedef struct kqvm_dynlib_export_row {
    char* name;
    int32_t kind;
} kqvm_dynlib_export_row_t;

/* Writes `value` into own field `index` of the instance at `addr`. */
static void kqvm_dynlib_write_field(kqvm_cpu_t* cpu, kqvm_type_id_t class_id, uint64_t addr, uint32_t index,
                                   kqvm_val_t value) {
    const kqvm_type_desc_t* desc = kqvm_rtti_get(cpu->rtti, class_id);
    int64_t offset;
    if (desc == NULL || !kqvm_rtti_own_field_offset(cpu->rtti, desc, index, &offset)) {
        return;
    }
    size_t width = kqvm_primitive_size(value.tag);
    memcpy(kqvm_mem_ptr(cpu->mem, addr + (uint64_t)offset), &value.as, width);
}

/* dynlib_exports(handle: int64) -> array<Export,0>, one Export(name, kind)
 * per FUNCTION/TYPE/DATA export in table order (a LABEL is skipped), built
 * natively. A name exported twice appears once, at
 * its first position: the result is a set of names, in table order. */
static int kqvm_native_dynlib_exports(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t handle_v = kqvm_native_read_stack(cpu, 0, &d0);

    kqvm_dynlib_export_row_t* rows = NULL;
    uint32_t count = 0;
    if (cpu->dynlibs != NULL) {
        kqvm_dynlib_lock(cpu->dynlibs);
        const kqvm_dynlib_t* lib = kqvm_dynlib_by_id(cpu->dynlibs, (uint32_t)handle_v.as.u64);
        if (lib != NULL && lib->export_count > 0) {
            rows = (kqvm_dynlib_export_row_t*)pal_alloc(sizeof(kqvm_dynlib_export_row_t) * lib->export_count);
            for (size_t i = 0; rows != NULL && i < lib->export_count; i++) {
                const kqvm_dynlib_export_t* e = &lib->exports[i];
                int32_t kind;
                switch (e->symbol_type) {
                    case KQVM_DYNSYM_FUNCTION: kind = KQVM_EXPORT_KIND_FUNCTION; break;
                    case KQVM_DYNSYM_TYPE: kind = KQVM_EXPORT_KIND_TYPE; break;
                    case KQVM_DYNSYM_DATA: kind = KQVM_EXPORT_KIND_DATA; break;
                    default: continue;
                }
                int seen = 0;
                for (uint32_t k = 0; k < count; k++) {
                    if (strcmp(rows[k].name, e->name) == 0) {
                        seen = 1;
                        break;
                    }
                }
                if (seen) {
                    continue;
                }
                size_t n = strlen(e->name);
                rows[count].name = (char*)pal_alloc(n + 1);
                if (rows[count].name == NULL) {
                    break;
                }
                memcpy(rows[count].name, e->name, n + 1);
                rows[count].kind = kind;
                count++;
            }
        }
        kqvm_dynlib_unlock(cpu->dynlibs);
    }

    int ok = 1;
    kqvm_type_id_t export_class = kqvm_rtti_find_type_by_name(cpu->rtti, "lang_dynlib_Export");
    kqvm_type_id_t array_type = 0;
    kqvm_val_t array_val = kqvm_val_none(); /* read only once created (`ok`); MSVC C4701 */
    if (export_class == 0 || !kqvm_find_dynamic_array_type(cpu->rtti, export_class, &array_type) ||
        !kqvm_array_create(cpu, array_type, count, count, 1, &array_val)) {
        ok = kqvm_dynlib_fault(cpu);
    }
    if (ok) {
        /* Zeroed and published BEFORE the loop, which allocates twice per
         * entry (the name, the Export): the GC never scans this C frame. */
        kqvm_array_view_t view;
        kqvm_array_load(cpu, array_val.as.u64, &view);
        if (count > 0) {
            memset(kqvm_mem_ptr(cpu->mem, view.elements_off), 0, (size_t)count * view.elem_size);
        }
        kqvm_native_write_stack(cpu, d0, array_val);

        for (uint32_t i = 0; i < count; i++) {
            uint64_t instance = kqvm_cpu_new_class_instance(cpu, export_class);
            if (instance == 0) {
                ok = kqvm_dynlib_fault(cpu);
                break;
            }
            kqvm_array_load(cpu, array_val.as.u64, &view);
            kqvm_val_encode(kqvm_val_address(export_class, instance),
                           kqvm_mem_ptr(cpu->mem, view.elements_off + (uint64_t)i * view.elem_size));
            /* Rooted through the array now; the name string may collect. */
            uint64_t name_addr = kqvm_cpu_alloc_string_result(cpu, rows[i].name, strlen(rows[i].name));
            kqvm_dynlib_write_field(cpu, export_class, instance, 0, kqvm_val_address(KQVM_TYPE_STRING, name_addr));
            kqvm_dynlib_write_field(cpu, export_class, instance, 1, kqvm_val_i64(KQVM_TYPE_INT32, rows[i].kind));
        }
    }
    for (uint32_t i = 0; i < count; i++) {
        pal_free(rows[i].name);
    }
    if (rows != NULL) {
        pal_free(rows);
    }
    return ok;
}

int kqvm_native_dispatch_dynlib(kqvm_cpu_t* cpu, uint32_t native_id) {
    switch (native_id) {
        case KQVM_NATIVE_ID_DYNLIB_LOAD: return kqvm_native_dynlib_load(cpu);
        case KQVM_NATIVE_ID_DYNLIB_IS_LOADED: return kqvm_native_dynlib_is_loaded(cpu);
        case KQVM_NATIVE_ID_DYNLIB_NAME: return kqvm_native_dynlib_name_or_path(cpu, 0);
        case KQVM_NATIVE_ID_DYNLIB_PATH: return kqvm_native_dynlib_name_or_path(cpu, 1);
        case KQVM_NATIVE_ID_DYNLIB_EXPORTS: return kqvm_native_dynlib_exports(cpu);
        case KQVM_NATIVE_ID_DYNLIB_HAS: return kqvm_native_dynlib_has(cpu);
        case KQVM_NATIVE_ID_DYNLIB_TYPE_BY_NAME: return kqvm_native_dynlib_type_by_name(cpu);
        case KQVM_NATIVE_ID_DYNLIB_UNLOAD: return kqvm_native_dynlib_unload(cpu);
        case KQVM_NATIVE_ID_DYNLIB_LAST_ERROR: return kqvm_native_dynlib_last_error(cpu);
        case KQVM_NATIVE_ID_DYNLIB_CALL: return kqvm_native_dynlib_call(cpu, 1);
        case KQVM_NATIVE_ID_DYNLIB_CALL_VOID: return kqvm_native_dynlib_call(cpu, 0);
        default: return kqvm_dynlib_fault(cpu);
    }
}
#endif /* KQVM_ENABLE_DYNLIB */
