/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* `lang.ffi` (13 ids, `0x1701`-`0x170D`) -- dynamic calls into native shared
 * libraries: load one, resolve a symbol, and call it with marshalled
 * arguments.
 *
 * Two dependencies, both already on every target this VM builds for:
 * the PAL's own pal_dynlib_* for the library side (not `dlopen`/`dlsym`
 * directly, which would make this file unportable),
 * and libffi for the call itself --
 * there is no portable way to synthesise a call with a signature known only
 * at run time, which is exactly what libffi exists for. Both are
 * the standard means for this, used directly rather than through
 * another binding layer.
 *
 * FAILURE IS SOFT, as everywhere else in this directory: -1 for a library
 * handle, 0 for an unresolved symbol, `false` for a predicate, and -- for a
 * call -- a `CValue` whose `_ctype` is -1, a value no real CType ordinal can
 * take. `ffi.kq` checks that sentinel before the value ever reaches user code
 * and raises `FfiException` there. A native here cannot raise one.
 *
 * ALLOCATION ORDER MATTERS IN THIS FILE. Building a `CValue` means allocating
 * a class instance and then, for a string-typed value, a heap string. The GC
 * roots the registers, the VM stack, the globals and the vtable cache, never
 * the C stack, so the second allocation would collect the first. Every
 * CValue is therefore written into its reply slot BEFORE its string field is
 * filled -- see kqvm_ffi_write_cvalue.
 */

#include "kqvm/native.h"

#if KQVM_ENABLE_FFI

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <ffi.h>

#include "kqvm/cpu.h"
#include "kqvm/memory.h"
#include "kqvm/opcode.h"
#include "kqvm/pal.h"
#include "kqvm/rtti.h"
#include "kqvm/names.h"

#define KQVM_NATIVE_ID_FFI_LOAD            0x1701u
#define KQVM_NATIVE_ID_FFI_IS_AVAILABLE    0x1702u
#define KQVM_NATIVE_ID_FFI_CLOSE           0x1703u
#define KQVM_NATIVE_ID_FFI_HAS             0x1704u
#define KQVM_NATIVE_ID_FFI_SYMBOL          0x1705u
#define KQVM_NATIVE_ID_FFI_CALL            0x1706u
#define KQVM_NATIVE_ID_FFI_MARSHAL_STRUCT   0x1708u
#define KQVM_NATIVE_ID_FFI_UNMARSHAL_STRUCT 0x1709u
#define KQVM_NATIVE_ID_FFI_MARSHAL_ARRAY    0x170Au
#define KQVM_NATIVE_ID_FFI_UNMARSHAL_ARRAY  0x170Bu
#define KQVM_NATIVE_ID_FFI_CALLBACK         0x170Cu
#define KQVM_NATIVE_ID_FFI_READ_BYTES       0x170Du
#define KQVM_NATIVE_ID_FFI_TO_ADDRESS       0x170Eu
#define KQVM_NATIVE_ID_FFI_FROM_ADDRESS     0x170Fu

/* lang.ffi.CType ordinals, as ffi.kq declares them. */
#define KQVM_CT_VOID   0
#define KQVM_CT_I8     1
#define KQVM_CT_I16    2
#define KQVM_CT_I32    3
#define KQVM_CT_I64    4
#define KQVM_CT_U8     5
#define KQVM_CT_U16    6
#define KQVM_CT_U32    7
#define KQVM_CT_U64    8
#define KQVM_CT_F32    9
#define KQVM_CT_F64    10
#define KQVM_CT_BOOL   11
#define KQVM_CT_STRING 12
#define KQVM_CT_PTR    13
#define KQVM_CT_STRUCT 14
#define KQVM_CT_ARRAY  15
#define KQVM_CT_OUT    16

/* The `_ctype` a failed call boxes. ffi.kq's own __is_failure() tests for it. */
#define KQVM_CT_FAILURE (-1)

/* CValue's own field order, as ffi.kq declares it. */
#define KQVM_CV_CTYPE 0
#define KQVM_CV_INT   1
#define KQVM_CV_FLOAT 2
#define KQVM_CV_STR   3
#define KQVM_CV_PTR   4

#define KQVM_FFI_MAX_ARGS 32

/* ---- Library handle table ----------------------------------------------
 * 1-based, never reclaimed -- `close` empties a slot without reusing its
 * index, the same shape as `net`, `regex` and `crypto`.
 */
typedef struct kqvm_ffi_lib {
    void* handle; /* NULL when the slot is free */
} kqvm_ffi_lib_t;

static pal_mutex_t* g_kqvm_ffi_mutex = NULL;
static kqvm_ffi_lib_t* g_kqvm_ffi_libs = NULL;
static size_t g_kqvm_ffi_lib_count = 0;
static size_t g_kqvm_ffi_lib_capacity = 0;

void kqvm_ffi_module_init(void) {
    if (g_kqvm_ffi_mutex == NULL) {
        g_kqvm_ffi_mutex = pal_mutex_create();
    }
}

void kqvm_ffi_module_destroy(void) {
    if (g_kqvm_ffi_mutex == NULL) {
        return;
    }
    pal_mutex_lock(g_kqvm_ffi_mutex);
    for (size_t i = 0; i < g_kqvm_ffi_lib_count; i++) {
        if (g_kqvm_ffi_libs[i].handle != NULL) {
            pal_dynlib_close(g_kqvm_ffi_libs[i].handle);
            g_kqvm_ffi_libs[i].handle = NULL;
        }
    }
    free(g_kqvm_ffi_libs);
    g_kqvm_ffi_libs = NULL;
    g_kqvm_ffi_lib_count = 0;
    g_kqvm_ffi_lib_capacity = 0;
    pal_mutex_unlock(g_kqvm_ffi_mutex);
    pal_mutex_destroy(g_kqvm_ffi_mutex);
    g_kqvm_ffi_mutex = NULL;
}

/* Caller holds the mutex. 1-based handle, or 0. */
static int64_t kqvm_ffi_store_locked(void* handle) {
    if (g_kqvm_ffi_lib_count == g_kqvm_ffi_lib_capacity) {
        size_t new_cap = (g_kqvm_ffi_lib_capacity == 0) ? 4 : g_kqvm_ffi_lib_capacity * 2;
        kqvm_ffi_lib_t* grown =
            (kqvm_ffi_lib_t*)realloc(g_kqvm_ffi_libs, new_cap * sizeof(kqvm_ffi_lib_t));
        if (grown == NULL) {
            return 0;
        }
        g_kqvm_ffi_libs = grown;
        g_kqvm_ffi_lib_capacity = new_cap;
    }
    g_kqvm_ffi_libs[g_kqvm_ffi_lib_count].handle = handle;
    g_kqvm_ffi_lib_count++;
    return (int64_t)g_kqvm_ffi_lib_count;
}

static void* kqvm_ffi_handle_of(int64_t lib_id) {
    if (g_kqvm_ffi_mutex == NULL) {
        return NULL;
    }
    pal_mutex_lock(g_kqvm_ffi_mutex);
    void* h = NULL;
    if (lib_id >= 1 && (uint64_t)lib_id <= (uint64_t)g_kqvm_ffi_lib_count) {
        h = g_kqvm_ffi_libs[lib_id - 1].handle;
    }
    pal_mutex_unlock(g_kqvm_ffi_mutex);
    return h;
}

/* ---- Library name resolution -------------------------------------------
 * `load("m")` must find libm, as a C linker's `-lm`
 * would -- a Koloq program names a library
 * LOGICALLY, not by filename. A name containing a path separator or already
 * carrying a shared-object extension is taken as given; anything else is
 * tried in the platform's usual spellings, then under the name the system
 * installed it as (Linux: the versioned soname, pal_dynlib_open_installed).
 */
static void* kqvm_ffi_open_logical(const char* name) {
    if (name == NULL || name[0] == '\0') {
        return NULL;
    }
    /* A name carrying a separator is a FILENAME, taken as given. Which
     * characters separate is the platform's business, not this file's --
     * Windows accepts both '/' and '\\', which is why this is a PAL call and
     * not a strchr here. */
    if (pal_path_has_separator(name)) {
        return pal_dynlib_open(name);
    }
    {
        const char* const* patterns;
        size_t n = pal_dynlib_name_patterns(&patterns);
        char buf[512];
        size_t i;
        for (i = 0; i < n; i++) {
            if ((size_t)snprintf(buf, sizeof(buf), patterns[i], name) >= sizeof(buf)) {
                continue;
            }
            {
                void* h = pal_dynlib_open(buf);
                if (h != NULL) {
                    return h;
                }
            }
        }
    }
    /* Linux installs a library under its versioned soname only (pal.h). */
    return pal_dynlib_open_installed(name);
}

/* KOLOQ_FFI_ALLOWLIST, matched against the name AS THE PROGRAM PASSED IT --
 * not a resolved path, so one entry covers every platform; everything is
 * allowed when the variable is unset. */
static int kqvm_ffi_name_allowed(const char* name) {
    char* allowlist = kqvm_names_env_get("FFI_ALLOWLIST");   /* UTF-8, Windows included */
    if (allowlist == NULL || allowlist[0] == '\0') {
        pal_free(allowlist);
        return 1;
    }
    size_t name_len = strlen(name);
    int allowed = 0;
    const char* p = allowlist;
    while (*p != '\0') {
        const char* comma = strchr(p, ',');
        size_t seg = (comma != NULL) ? (size_t)(comma - p) : strlen(p);
        if (seg == name_len && memcmp(p, name, seg) == 0) {
            allowed = 1;
            break;
        }
        if (comma == NULL) {
            break;
        }
        p = comma + 1;
    }
    pal_free(allowlist);
    return allowed;
}

/* ---- Stack marshalling -------------------------------------------------- */

static void kqvm_ffi_read_text(kqvm_cpu_t* cpu, uint64_t str_addr, char* out, size_t out_cap) {
    uint32_t len = 0;
    const uint8_t* bytes = kqvm_string_bytes(cpu->mem, str_addr, &len);
    if (bytes == NULL || (size_t)len >= out_cap) {
        len = (bytes != NULL && out_cap > 0) ? (uint32_t)(out_cap - 1) : 0;
    }
    if (bytes != NULL && len > 0) {
        memcpy(out, bytes, len);
    }
    out[len] = '\0';
}

/* ---- CValue ------------------------------------------------------------- */

static int kqvm_ffi_cvalue_field(kqvm_cpu_t* cpu, kqvm_type_id_t class_id, uint32_t index,
                                 int64_t* out_offset) {
    const kqvm_type_desc_t* desc = kqvm_rtti_get(cpu->rtti, class_id);
    return kqvm_rtti_own_field_offset(cpu->rtti, desc, index, out_offset);
}

static void kqvm_ffi_write_field(kqvm_cpu_t* cpu, kqvm_type_id_t class_id, uint64_t addr,
                                 uint32_t index, kqvm_val_t value) {
    int64_t offset;
    if (!kqvm_ffi_cvalue_field(cpu, class_id, index, &offset)) {
        return;
    }
    size_t width = kqvm_primitive_size(value.tag);
    kqvm_mem_global_lock(cpu->mem, addr + (uint64_t)offset);
    memcpy(kqvm_mem_ptr(cpu->mem, addr + (uint64_t)offset), &value.as, width);
    kqvm_mem_global_unlock(cpu->mem, addr + (uint64_t)offset);
}

static kqvm_val_t kqvm_ffi_read_field(kqvm_cpu_t* cpu, kqvm_type_id_t class_id, uint64_t addr,
                                     uint32_t index, kqvm_type_id_t tag) {
    kqvm_val_t v = kqvm_val_i64(tag, 0);
    int64_t offset;
    if (!kqvm_ffi_cvalue_field(cpu, class_id, index, &offset)) {
        return v;
    }
    size_t width = kqvm_primitive_size(tag);
    kqvm_mem_global_lock(cpu->mem, addr + (uint64_t)offset);
    memcpy(&v.as, kqvm_mem_ptr(cpu->mem, addr + (uint64_t)offset), width);
    kqvm_mem_global_unlock(cpu->mem, addr + (uint64_t)offset);
    v.tag = tag;
    return v;
}

/* The class of the values the natives return; 0 when the program does not define it (a
 * program assembled by hand that calls the natives without linking the library that does),
 * told once on stderr. */
static kqvm_type_id_t kqvm_ffi_cvalue_class(kqvm_cpu_t* cpu) {
    kqvm_type_id_t id = kqvm_rtti_find_type_by_name(cpu->rtti, "lang_ffi_CValue");
    if (id == 0) {
        static int told = 0;
        if (!told) {
            told = 1;
            fprintf(stderr, "kqvm: an ffi_ native returns a lang_ffi_CValue, which the program does not define: "
                            "link the lang library (lang.kqs, module lang.ffi)\n");
        }
    }
    return id;
}

/* Builds a CValue and writes it to the reply slot at `delta`.
 *
 * The instance goes into that slot BEFORE the string field is filled, because
 * allocating the string can collect an instance that is reachable only from
 * this C frame -- see this file's header. `str` may be NULL for every
 * non-STRING value, which is the common case.
 */
static void kqvm_ffi_write_cvalue(kqvm_cpu_t* cpu, size_t delta, int32_t ctype, int64_t int_val,
                                  double float_val, const char* str, size_t str_len,
                                  uint64_t ptr_val) {
    kqvm_type_id_t class_id = kqvm_ffi_cvalue_class(cpu);
    if (class_id == 0) {
        kqvm_native_write_stack(cpu, delta, kqvm_val_address(KQVM_TYPE_ADDRESS, 0));
        return;
    }
    uint64_t addr = kqvm_cpu_new_class_instance(cpu, class_id);
    if (addr == 0) {
        kqvm_native_write_stack(cpu, delta, kqvm_val_address(KQVM_TYPE_ADDRESS, 0));
        return;
    }
    kqvm_native_write_stack(cpu, delta, kqvm_val_address(class_id, addr));

    kqvm_ffi_write_field(cpu, class_id, addr, KQVM_CV_CTYPE, kqvm_val_i64(KQVM_TYPE_INT32, ctype));
    kqvm_ffi_write_field(cpu, class_id, addr, KQVM_CV_INT, kqvm_val_i64(KQVM_TYPE_INT64, int_val));
    kqvm_val_t f = kqvm_val_i64(KQVM_TYPE_FLOAT64, 0);
    f.as.f64 = float_val;
    kqvm_ffi_write_field(cpu, class_id, addr, KQVM_CV_FLOAT, f);
    kqvm_ffi_write_field(cpu, class_id, addr, KQVM_CV_PTR,
                         kqvm_val_i64(KQVM_TYPE_UINT64, (int64_t)ptr_val));

    uint64_t str_addr = kqvm_cpu_alloc_string_result(cpu, (str != NULL) ? str : "",
                                                     (str != NULL) ? str_len : 0);
    kqvm_ffi_write_field(cpu, class_id, addr, KQVM_CV_STR,
                         kqvm_val_address(KQVM_TYPE_STRING, str_addr));
}

static void kqvm_ffi_write_failure(kqvm_cpu_t* cpu, size_t delta) {
    kqvm_ffi_write_cvalue(cpu, delta, KQVM_CT_FAILURE, 0, 0.0, NULL, 0, 0);
}

/* ---- C ABI layout -------------------------------------------------------
 * Koloq lays every struct field out on a 4-BYTE boundary regardless of its
 * width (kqvm_rtti_own_field_offset); C uses natural alignment. The two
 * disagree the moment a struct mixes widths -- `struct { a: int8, b: int64 }`
 * puts `b` at 4 in Koloq and at 8 in C -- so a struct crossing the FFI
 * boundary has to be rewritten field by field, not memcpy'd. That rewriting
 * is all this section does, from the struct's RTTI, computing C's
 * natural alignment for each field.
 *
 * Only a flat, fixed-shape value is representable: a field must be a
 * primitive, a `string`, or another struct (nested, any depth). An
 * array/map/class/pointer/variant/tuple/enum field makes the whole marshal
 * fail, which ffi.kq turns into FfiException.
 */
#define KQVM_FFI_MAX_STRUCT_DEPTH 8

static int kqvm_ffi_c_size_align(kqvm_cpu_t* cpu, kqvm_type_id_t type_id, uint32_t* out_size,
                                 uint32_t* out_align, int depth);

/* A primitive's C size/alignment, or 0 if it has no C representation. */
static int kqvm_ffi_prim_size_align(kqvm_type_id_t t, uint32_t* out_size, uint32_t* out_align) {
    uint32_t sz = 0;
    switch (t) {
        case KQVM_TYPE_INT8: case KQVM_TYPE_UINT8: case KQVM_TYPE_BOOL: sz = 1; break;
        case KQVM_TYPE_INT16: case KQVM_TYPE_UINT16: sz = 2; break;
        case KQVM_TYPE_INT32: case KQVM_TYPE_UINT32: case KQVM_TYPE_FLOAT32: sz = 4; break;
        case KQVM_TYPE_INT64: case KQVM_TYPE_UINT64: case KQVM_TYPE_FLOAT64: sz = 8; break;
        case KQVM_TYPE_STRING: sz = sizeof(void*); break; /* char* */
        default: return 0;
    }
    *out_size = sz;
    *out_align = sz;
    return 1;
}

static int kqvm_ffi_c_size_align(kqvm_cpu_t* cpu, kqvm_type_id_t type_id, uint32_t* out_size,
                                 uint32_t* out_align, int depth) {
    if (depth > KQVM_FFI_MAX_STRUCT_DEPTH) {
        return 0;
    }
    if (kqvm_ffi_prim_size_align(type_id, out_size, out_align)) {
        return 1;
    }
    const kqvm_type_desc_t* desc = kqvm_rtti_get_true(cpu->rtti, type_id);
    if (desc == NULL || desc->kind != KQVM_TDK_STRUCT) {
        return 0;
    }
    uint32_t off = 0, max_align = 1;
    for (uint32_t i = 0; i < desc->field_count; i++) {
        uint32_t fsz, fal;
        if (!kqvm_ffi_c_size_align(cpu, desc->fields[i].type_id, &fsz, &fal, depth + 1)) {
            return 0;
        }
        off = (off + fal - 1u) & ~(fal - 1u);
        off += fsz;
        if (fal > max_align) {
            max_align = fal;
        }
    }
    *out_align = max_align;
    *out_size = (off + max_align - 1u) & ~(max_align - 1u);
    return 1;
}

/* The C offset of a struct's `index`-th field, alongside its size/alignment. */
static int kqvm_ffi_c_field_offset(kqvm_cpu_t* cpu, const kqvm_type_desc_t* desc, uint32_t index,
                                   uint32_t* out_off, uint32_t* out_size) {
    uint32_t off = 0;
    for (uint32_t i = 0; i <= index && i < desc->field_count; i++) {
        uint32_t fsz, fal;
        if (!kqvm_ffi_c_size_align(cpu, desc->fields[i].type_id, &fsz, &fal, 0)) {
            return 0;
        }
        off = (off + fal - 1u) & ~(fal - 1u);
        if (i == index) {
            *out_off = off;
            *out_size = fsz;
            return 1;
        }
        off += fsz;
    }
    return 0;
}

/* ---- Marshalled-buffer table -------------------------------------------
 * A CValue of CType.STRUCT/ARRAY carries a buffer id in `_int_val` rather
 * than the bytes themselves -- the bytes live here, in C memory, which is
 * what a native call can be handed a pointer to. Each entry also owns the
 * `char*` copies its string fields point at: C sees a pointer, and something
 * has to keep the target alive for as long as the buffer.
 */
typedef struct kqvm_ffi_buf {
    uint8_t* data;        /* NULL when the slot is free */
    uint32_t size;
    kqvm_type_id_t type_id;   /* the struct type, or the element type for an array */
    uint32_t length;         /* element count for an array, 0 for a struct */
    int is_array;
    char** strings;
    uint32_t string_count;
} kqvm_ffi_buf_t;

static kqvm_ffi_buf_t* g_kqvm_ffi_bufs = NULL;
static size_t g_kqvm_ffi_buf_count = 0;
static size_t g_kqvm_ffi_buf_capacity = 0;

static void kqvm_ffi_buf_free_fields(kqvm_ffi_buf_t* b) {
    for (uint32_t i = 0; i < b->string_count; i++) {
        free(b->strings[i]);
    }
    free(b->strings);
    free(b->data);
    b->strings = NULL;
    b->string_count = 0;
    b->data = NULL;
}

/* Caller holds the mutex. 1-based id, or 0. */
static int64_t kqvm_ffi_buf_store_locked(kqvm_ffi_buf_t entry) {
    if (g_kqvm_ffi_buf_count == g_kqvm_ffi_buf_capacity) {
        size_t new_cap = (g_kqvm_ffi_buf_capacity == 0) ? 8 : g_kqvm_ffi_buf_capacity * 2;
        kqvm_ffi_buf_t* grown =
            (kqvm_ffi_buf_t*)realloc(g_kqvm_ffi_bufs, new_cap * sizeof(kqvm_ffi_buf_t));
        if (grown == NULL) {
            return 0;
        }
        g_kqvm_ffi_bufs = grown;
        g_kqvm_ffi_buf_capacity = new_cap;
    }
    g_kqvm_ffi_bufs[g_kqvm_ffi_buf_count] = entry;
    g_kqvm_ffi_buf_count++;
    return (int64_t)g_kqvm_ffi_buf_count;
}

static kqvm_ffi_buf_t* kqvm_ffi_buf_at(int64_t id) {
    if (id < 1 || (uint64_t)id > (uint64_t)g_kqvm_ffi_buf_count) {
        return NULL;
    }
    kqvm_ffi_buf_t* b = &g_kqvm_ffi_bufs[id - 1];
    return (b->data != NULL) ? b : NULL;
}

/* Appends a NUL-terminated copy of a Koloq string to `b`'s owned list and
 * returns it, or NULL. */
static char* kqvm_ffi_buf_add_string(kqvm_cpu_t* cpu, kqvm_ffi_buf_t* b, uint64_t str_addr) {
    uint32_t len = 0;
    const uint8_t* bytes = (str_addr != 0) ? kqvm_string_bytes(cpu->mem, str_addr, &len) : NULL;
    char* copy = (char*)malloc((size_t)len + 1);
    if (copy == NULL) {
        return NULL;
    }
    if (bytes != NULL && len > 0) {
        memcpy(copy, bytes, len);
    }
    copy[len] = '\0';
    char** grown = (char**)realloc(b->strings, (b->string_count + 1) * sizeof(char*));
    if (grown == NULL) {
        free(copy);
        return NULL;
    }
    b->strings = grown;
    b->strings[b->string_count] = copy;
    b->string_count++;
    return copy;
}

/* Koloq bytes at `kq_addr` -> C ABI bytes at `cbuf`, for `type_id`. */
static int kqvm_ffi_kq_to_c(kqvm_cpu_t* cpu, uint64_t kq_addr, kqvm_type_id_t type_id,
                            uint8_t* cbuf, kqvm_ffi_buf_t* owner, int depth) {
    if (depth > KQVM_FFI_MAX_STRUCT_DEPTH) {
        return 0;
    }
    uint32_t psz, pal;
    if (kqvm_ffi_prim_size_align(type_id, &psz, &pal)) {
        if (type_id == KQVM_TYPE_STRING) {
            uint64_t str_addr;
            memcpy(&str_addr, kqvm_mem_ptr(cpu->mem, kq_addr), sizeof(str_addr));
            char* copy = kqvm_ffi_buf_add_string(cpu, owner, str_addr);
            if (copy == NULL) {
                return 0;
            }
            memcpy(cbuf, &copy, sizeof(copy));
            return 1;
        }
        memcpy(cbuf, kqvm_mem_ptr(cpu->mem, kq_addr), psz);
        return 1;
    }
    const kqvm_type_desc_t* desc = kqvm_rtti_get_true(cpu->rtti, type_id);
    if (desc == NULL || desc->kind != KQVM_TDK_STRUCT) {
        return 0;
    }
    for (uint32_t i = 0; i < desc->field_count; i++) {
        int64_t kq_off;
        uint32_t c_off, c_sz;
        if (!kqvm_rtti_own_field_offset(cpu->rtti, desc, i, &kq_off) ||
            !kqvm_ffi_c_field_offset(cpu, desc, i, &c_off, &c_sz) ||
            !kqvm_ffi_kq_to_c(cpu, kq_addr + (uint64_t)kq_off, desc->fields[i].type_id,
                              cbuf + c_off, owner, depth + 1)) {
            return 0;
        }
    }
    return 1;
}

/* C ABI bytes -> Koloq bytes at `kq_addr`.
 *
 * `kq_addr` must already be ZEROED and reachable by the GC before this runs:
 * a `string` field allocates, and a collection in the middle would otherwise
 * scan the fields not yet written as if they held real references.
 */
static int kqvm_ffi_c_to_kq(kqvm_cpu_t* cpu, const uint8_t* cbuf, kqvm_type_id_t type_id,
                            uint64_t kq_addr, int depth) {
    if (depth > KQVM_FFI_MAX_STRUCT_DEPTH) {
        return 0;
    }
    uint32_t psz, pal;
    if (kqvm_ffi_prim_size_align(type_id, &psz, &pal)) {
        if (type_id == KQVM_TYPE_STRING) {
            char* cstr = NULL;
            memcpy(&cstr, cbuf, sizeof(cstr));
            uint64_t addr = kqvm_cpu_alloc_string_result(cpu, (cstr != NULL) ? cstr : "",
                                                         (cstr != NULL) ? strlen(cstr) : 0);
            memcpy(kqvm_mem_ptr(cpu->mem, kq_addr), &addr, sizeof(addr));
            return 1;
        }
        memcpy(kqvm_mem_ptr(cpu->mem, kq_addr), cbuf, psz);
        return 1;
    }
    const kqvm_type_desc_t* desc = kqvm_rtti_get_true(cpu->rtti, type_id);
    if (desc == NULL || desc->kind != KQVM_TDK_STRUCT) {
        return 0;
    }
    for (uint32_t i = 0; i < desc->field_count; i++) {
        int64_t kq_off;
        uint32_t c_off, c_sz;
        if (!kqvm_rtti_own_field_offset(cpu->rtti, desc, i, &kq_off) ||
            !kqvm_ffi_c_field_offset(cpu, desc, i, &c_off, &c_sz) ||
            !kqvm_ffi_c_to_kq(cpu, cbuf + c_off, desc->fields[i].type_id,
                              kq_addr + (uint64_t)kq_off, depth + 1)) {
            return 0;
        }
    }
    return 1;
}

/* ---- Library natives ---------------------------------------------------- */

static int kqvm_native_ffi_load(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t name_v = kqvm_native_read_stack(cpu, 0, &d0);
    char name[512];
    kqvm_ffi_read_text(cpu, name_v.as.u64, name, sizeof(name));

    int64_t handle = -1;
    if (kqvm_ffi_name_allowed(name)) {
        void* h = kqvm_ffi_open_logical(name);
        if (h != NULL) {
            pal_mutex_lock(g_kqvm_ffi_mutex);
            handle = kqvm_ffi_store_locked(h);
            pal_mutex_unlock(g_kqvm_ffi_mutex);
            if (handle == 0) {
                pal_dynlib_close(h);
                handle = -1;
            }
        }
    } else {
        /* stderr, not stdout: a VM-level diagnostic, never part of the running
         * program's own output. The wording is part of the contract:
         * tests match it. */
        fprintf(stderr,
                "FFI: Library '%s' is not in the configured allowlist (KOLOQ_FFI_ALLOWLIST)\n",
                name);
    }
    kqvm_native_write_stack(cpu, d0, kqvm_val_i64(KQVM_TYPE_INT64, handle));
    return 1;
}

static int kqvm_native_ffi_is_available(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t name_v = kqvm_native_read_stack(cpu, 0, &d0);
    char name[512];
    kqvm_ffi_read_text(cpu, name_v.as.u64, name, sizeof(name));

    int available = 0;
    if (kqvm_ffi_name_allowed(name)) {
        void* h = kqvm_ffi_open_logical(name);
        if (h != NULL) {
            available = 1;
            pal_dynlib_close(h); /* loads then immediately closes: a probe only */
        }
    }
    kqvm_native_write_stack(cpu, d0, kqvm_val_i64(KQVM_TYPE_BOOL, available));
    return 1;
}

static int kqvm_native_ffi_close(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t lib_v = kqvm_native_read_stack(cpu, 0, &d0);
    int closed = 0;
    pal_mutex_lock(g_kqvm_ffi_mutex);
    int64_t id = lib_v.as.i64;
    if (id >= 1 && (uint64_t)id <= (uint64_t)g_kqvm_ffi_lib_count &&
        g_kqvm_ffi_libs[id - 1].handle != NULL) {
        pal_dynlib_close(g_kqvm_ffi_libs[id - 1].handle);
        g_kqvm_ffi_libs[id - 1].handle = NULL;
        closed = 1;
    }
    pal_mutex_unlock(g_kqvm_ffi_mutex);
    kqvm_native_write_stack(cpu, d0, kqvm_val_i64(KQVM_TYPE_BOOL, closed));
    return 1;
}

static void* kqvm_ffi_resolve(kqvm_cpu_t* cpu, int64_t lib_id, uint64_t name_addr) {
    void* h = kqvm_ffi_handle_of(lib_id);
    if (h == NULL) {
        return NULL;
    }
    char sym[256];
    kqvm_ffi_read_text(cpu, name_addr, sym, sizeof(sym));
    /* The stale-error clear POSIX requires before a lookup lives in the PAL
     * now -- it is dlopen's rule, not this file's. */
    return pal_dynlib_symbol(h, sym);
}

static int kqvm_native_ffi_has(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t lib_v = kqvm_native_read_stack(cpu, 0, &d0);
    size_t d1;
    kqvm_val_t name_v = kqvm_native_read_stack(cpu, d0, &d1);
    void* ptr = kqvm_ffi_resolve(cpu, lib_v.as.i64, name_v.as.u64);
    kqvm_native_write_stack(cpu, d0 + d1, kqvm_val_i64(KQVM_TYPE_BOOL, ptr != NULL));
    return 1;
}

static int kqvm_native_ffi_symbol(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t lib_v = kqvm_native_read_stack(cpu, 0, &d0);
    size_t d1;
    kqvm_val_t name_v = kqvm_native_read_stack(cpu, d0, &d1);
    void* ptr = kqvm_ffi_resolve(cpu, lib_v.as.i64, name_v.as.u64);
    kqvm_native_write_stack(cpu, d0 + d1,
                            kqvm_val_i64(KQVM_TYPE_INT64, (int64_t)(intptr_t)ptr));
    return 1;
}

/* ---- Calling ------------------------------------------------------------ */

/* The libffi type for a CType ordinal, or NULL if this pass does not marshal
 * it. BOOL is a single byte, matching C's own `_Bool` ABI; STRING and PTR are
 * both plain pointers. */
static ffi_type* kqvm_ffi_type_of(int32_t ctype) {
    switch (ctype) {
        case KQVM_CT_VOID:   return &ffi_type_void;
        case KQVM_CT_I8:     return &ffi_type_sint8;
        case KQVM_CT_I16:    return &ffi_type_sint16;
        case KQVM_CT_I32:    return &ffi_type_sint32;
        case KQVM_CT_I64:    return &ffi_type_sint64;
        case KQVM_CT_U8:     return &ffi_type_uint8;
        case KQVM_CT_U16:    return &ffi_type_uint16;
        case KQVM_CT_U32:    return &ffi_type_uint32;
        case KQVM_CT_U64:    return &ffi_type_uint64;
        case KQVM_CT_F32:    return &ffi_type_float;
        case KQVM_CT_F64:    return &ffi_type_double;
        case KQVM_CT_BOOL:   return &ffi_type_uint8;
        case KQVM_CT_STRING: return &ffi_type_pointer;
        case KQVM_CT_PTR:    return &ffi_type_pointer;
        default:            return NULL;
    }
}

/* ---- Dynamic ffi_type for a struct ---------------------------------------
 * Passing a struct BY VALUE through libffi needs an `ffi_type` describing its
 * members; libffi then computes size, alignment and the ABI's own
 * register/memory classification from them. Those descriptors are built per
 * call and released with the call -- caching them would mean keeping them
 * alive across a program that can unload and reload a library, for no
 * measurable gain on calls that already cross into native code.
 *
 * `size`/`alignment` are left ZERO on purpose: ffi_prep_cif fills them, and
 * pre-filling them with this file's own C-layout numbers would silently
 * override libffi's ABI knowledge with a second, independent opinion.
 */
#define KQVM_FFI_ARENA_MAX 64

typedef struct kqvm_ffi_arena {
    ffi_type* types[KQVM_FFI_ARENA_MAX];
    ffi_type** lists[KQVM_FFI_ARENA_MAX];
    size_t type_count;
    size_t list_count;
} kqvm_ffi_arena_t;

static void kqvm_ffi_arena_free(kqvm_ffi_arena_t* a) {
    for (size_t i = 0; i < a->type_count; i++) {
        free(a->types[i]);
    }
    for (size_t i = 0; i < a->list_count; i++) {
        free(a->lists[i]);
    }
    a->type_count = 0;
    a->list_count = 0;
}

static ffi_type* kqvm_ffi_build_type(kqvm_cpu_t* cpu, kqvm_type_id_t type_id, kqvm_ffi_arena_t* arena,
                                     int depth) {
    if (depth > KQVM_FFI_MAX_STRUCT_DEPTH) {
        return NULL;
    }
    switch (type_id) {
        case KQVM_TYPE_INT8:   return &ffi_type_sint8;
        case KQVM_TYPE_INT16:  return &ffi_type_sint16;
        case KQVM_TYPE_INT32:  return &ffi_type_sint32;
        case KQVM_TYPE_INT64:  return &ffi_type_sint64;
        case KQVM_TYPE_UINT8:  return &ffi_type_uint8;
        case KQVM_TYPE_UINT16: return &ffi_type_uint16;
        case KQVM_TYPE_UINT32: return &ffi_type_uint32;
        case KQVM_TYPE_UINT64: return &ffi_type_uint64;
        case KQVM_TYPE_FLOAT32: return &ffi_type_float;
        case KQVM_TYPE_FLOAT64: return &ffi_type_double;
        case KQVM_TYPE_BOOL:   return &ffi_type_uint8;
        case KQVM_TYPE_STRING: return &ffi_type_pointer;
        default: break;
    }
    const kqvm_type_desc_t* desc = kqvm_rtti_get_true(cpu->rtti, type_id);
    if (desc == NULL || desc->kind != KQVM_TDK_STRUCT || desc->field_count == 0 ||
        arena->type_count >= KQVM_FFI_ARENA_MAX || arena->list_count >= KQVM_FFI_ARENA_MAX) {
        return NULL;
    }
    ffi_type** elems = (ffi_type**)calloc(desc->field_count + 1u, sizeof(ffi_type*));
    if (elems == NULL) {
        return NULL;
    }
    arena->lists[arena->list_count++] = elems;
    for (uint32_t i = 0; i < desc->field_count; i++) {
        elems[i] = kqvm_ffi_build_type(cpu, desc->fields[i].type_id, arena, depth + 1);
        if (elems[i] == NULL) {
            return NULL;
        }
    }
    elems[desc->field_count] = NULL;

    ffi_type* st = (ffi_type*)calloc(1, sizeof(ffi_type));
    if (st == NULL) {
        return NULL;
    }
    arena->types[arena->type_count++] = st;
    st->size = 0;
    st->alignment = 0;
    st->type = FFI_TYPE_STRUCT;
    st->elements = elems;
    return st;
}

/* One argument's storage, big enough for any scalar libffi may read back. */
typedef union kqvm_ffi_slot {
    int8_t i8; int16_t i16; int32_t i32; int64_t i64;
    uint8_t u8; uint16_t u16; uint32_t u32; uint64_t u64;
    float f32; double f64;
    void* ptr;
} kqvm_ffi_slot_t;

static int kqvm_native_ffi_call(kqvm_cpu_t* cpu) {
    size_t d0, d1, d2, d3, d4, d5;
    kqvm_val_t lib_v = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_val_t fn_v = kqvm_native_read_stack(cpu, d0, &d1);
    kqvm_val_t ret_v = kqvm_native_read_stack(cpu, d0 + d1, &d2);
    kqvm_val_t params_v = kqvm_native_read_stack(cpu, d0 + d1 + d2, &d3);
    kqvm_val_t args_v = kqvm_native_read_stack(cpu, d0 + d1 + d2 + d3, &d4);
    kqvm_val_t retstruct_v = kqvm_native_read_stack(cpu, d0 + d1 + d2 + d3 + d4, &d5);
    size_t delta = d0 + d1 + d2 + d3 + d4 + d5;

    int32_t ret_ctype = (int32_t)ret_v.as.i64;
    kqvm_type_id_t ret_struct_type = (kqvm_type_id_t)retstruct_v.as.u64;
    void (*fn)(void) = (void (*)(void))(intptr_t)fn_v.as.i64;

    /* A symbol outlives its library's `close`; its pointer then lands in
     * unmapped code. Checked per call, not held: a callback
     * may re-enter, and a close racing a call on another thread is the
     * program's own race. */
    kqvm_array_view_t params_view, args_view;
    if (fn == NULL || kqvm_ffi_handle_of(lib_v.as.i64) == NULL ||
        params_v.as.u64 == 0 || args_v.as.u64 == 0 ||
        !kqvm_array_load(cpu, params_v.as.u64, &params_view) ||
        !kqvm_array_load(cpu, args_v.as.u64, &args_view) ||
        params_view.size != args_view.size || params_view.size > KQVM_FFI_MAX_ARGS) {
        kqvm_ffi_write_failure(cpu, delta);
        return 1;
    }
    kqvm_type_id_t cvalue_class = kqvm_ffi_cvalue_class(cpu);
    if (cvalue_class == 0) {
        return 0;                                   /* a fault: the result cannot be built (told above) */
    }

    kqvm_ffi_arena_t arena;
    memset(&arena, 0, sizeof(arena));

    /* An ARRAY or OUT return has no meaning: C has no array-by-value return
     * at the ABI level, and an out-parameter is a parameter. A STRUCT return
     * needs the type it returns, which only symbol_struct_ret<T> carries. */
    ffi_type* ret_type = NULL;
    uint32_t ret_size = 0, ret_align = 0;
    if (ret_ctype == KQVM_CT_STRUCT) {
        if (ret_struct_type != 0 &&
            kqvm_ffi_c_size_align(cpu, ret_struct_type, &ret_size, &ret_align, 0)) {
            ret_type = kqvm_ffi_build_type(cpu, ret_struct_type, &arena, 0);
        }
    } else if (ret_ctype != KQVM_CT_ARRAY && ret_ctype != KQVM_CT_OUT) {
        ret_type = kqvm_ffi_type_of(ret_ctype);
    }
    if (ret_type == NULL) {
        kqvm_ffi_arena_free(&arena);
        kqvm_ffi_write_failure(cpu, delta);
        return 1;
    }

    uint32_t n = params_view.size;
    ffi_type* arg_types[KQVM_FFI_MAX_ARGS];
    kqvm_ffi_slot_t slots[KQVM_FFI_MAX_ARGS];
    void* arg_values[KQVM_FFI_MAX_ARGS];
    char* str_copies[KQVM_FFI_MAX_ARGS];
    /* An OUT position keeps its argument CValue's address and inner type so
     * the value the callee writes can be handed back through it. */
    uint64_t out_cvalue[KQVM_FFI_MAX_ARGS];
    int32_t out_inner[KQVM_FFI_MAX_ARGS];
    kqvm_ffi_slot_t out_scratch[KQVM_FFI_MAX_ARGS];
    memset(str_copies, 0, sizeof(str_copies));
    memset(out_cvalue, 0, sizeof(out_cvalue));

    int ok = 1;
    for (uint32_t i = 0; i < n && ok; i++) {
        int32_t pc;
        memcpy(&pc, kqvm_mem_ptr(cpu->mem, params_view.elements_off + (uint64_t)i * params_view.elem_size),
               sizeof(pc));
        uint64_t cv_addr;
        memcpy(&cv_addr, kqvm_mem_ptr(cpu->mem, args_view.elements_off + (uint64_t)i * args_view.elem_size),
               sizeof(cv_addr));
        if (cv_addr == 0) {
            ok = 0;
            break;
        }
        int32_t actual = (int32_t)kqvm_ffi_read_field(cpu, cvalue_class, cv_addr, KQVM_CV_CTYPE,
                                                      KQVM_TYPE_INT32).as.i64;
        if (actual != pc) {
            ok = 0; /* the declared position and the value handed to it disagree */
            break;
        }
        int64_t iv = kqvm_ffi_read_field(cpu, cvalue_class, cv_addr, KQVM_CV_INT, KQVM_TYPE_INT64).as.i64;
        double fv = kqvm_ffi_read_field(cpu, cvalue_class, cv_addr, KQVM_CV_FLOAT, KQVM_TYPE_FLOAT64).as.f64;
        uint64_t pv = kqvm_ffi_read_field(cpu, cvalue_class, cv_addr, KQVM_CV_PTR, KQVM_TYPE_UINT64).as.u64;
        uint64_t sv = kqvm_ffi_read_field(cpu, cvalue_class, cv_addr, KQVM_CV_STR, KQVM_TYPE_STRING).as.u64;

        if (pc == KQVM_CT_OUT) {
            /* `_int_val` names the INNER scalar type. A scratch of that type
             * is passed BY ADDRESS, and whatever the callee writes there is
             * pushed back into this same CValue after the call. */
            if (kqvm_ffi_type_of((int32_t)iv) == NULL || iv == KQVM_CT_VOID) {
                ok = 0;
                break;
            }
            memset(&out_scratch[i], 0, sizeof(out_scratch[i]));
            out_cvalue[i] = cv_addr;
            out_inner[i] = (int32_t)iv;
            arg_types[i] = &ffi_type_pointer;
            slots[i].ptr = &out_scratch[i];
            arg_values[i] = &slots[i];
            continue;
        }
        if (pc == KQVM_CT_STRUCT || pc == KQVM_CT_ARRAY) {
            pal_mutex_lock(g_kqvm_ffi_mutex);
            kqvm_ffi_buf_t* b = kqvm_ffi_buf_at(iv);
            uint8_t* data = (b != NULL) ? b->data : NULL;
            kqvm_type_id_t btype = (b != NULL) ? b->type_id : 0;
            int barray = (b != NULL) ? b->is_array : 0;
            pal_mutex_unlock(g_kqvm_ffi_mutex);
            if (data == NULL || (pc == KQVM_CT_ARRAY) != (barray != 0)) {
                ok = 0;
                break;
            }
            if (pc == KQVM_CT_ARRAY) {
                /* C has no array-by-value argument: it decays to a pointer,
                 * which is exactly what the marshalled buffer already is. */
                arg_types[i] = &ffi_type_pointer;
                slots[i].ptr = data;
                arg_values[i] = &slots[i];
            } else {
                arg_types[i] = kqvm_ffi_build_type(cpu, btype, &arena, 0);
                if (arg_types[i] == NULL) {
                    ok = 0;
                    break;
                }
                /* By value: libffi reads the struct's bytes straight from the
                 * marshalled buffer, so the buffer IS the argument slot. */
                arg_values[i] = data;
            }
            continue;
        }

        arg_types[i] = kqvm_ffi_type_of(pc);
        if (arg_types[i] == NULL) {
            ok = 0;
            break;
        }
        switch (pc) {
            case KQVM_CT_I8:   slots[i].i8 = (int8_t)iv; break;
            case KQVM_CT_I16:  slots[i].i16 = (int16_t)iv; break;
            case KQVM_CT_I32:  slots[i].i32 = (int32_t)iv; break;
            case KQVM_CT_I64:  slots[i].i64 = iv; break;
            case KQVM_CT_U8:   slots[i].u8 = (uint8_t)iv; break;
            case KQVM_CT_U16:  slots[i].u16 = (uint16_t)iv; break;
            case KQVM_CT_U32:  slots[i].u32 = (uint32_t)iv; break;
            case KQVM_CT_U64:  slots[i].u64 = (uint64_t)iv; break;
            case KQVM_CT_F32:  slots[i].f32 = (float)fv; break;
            case KQVM_CT_F64:  slots[i].f64 = fv; break;
            case KQVM_CT_BOOL: slots[i].u8 = iv ? 1 : 0; break;
            case KQVM_CT_PTR:  slots[i].ptr = (void*)(uintptr_t)pv; break;
            case KQVM_CT_STRING: {
                uint32_t slen = 0;
                const uint8_t* sbytes = kqvm_string_bytes(cpu->mem, sv, &slen);
                char* copy = (char*)malloc((size_t)slen + 1);
                if (copy == NULL) {
                    ok = 0;
                    break;
                }
                if (slen > 0) {
                    memcpy(copy, sbytes, slen);
                }
                copy[slen] = '\0';
                str_copies[i] = copy;
                slots[i].ptr = copy;
                break;
            }
            default: ok = 0; break;
        }
        arg_values[i] = &slots[i];
    }

    ffi_cif cif;
    if (ok && ffi_prep_cif(&cif, FFI_DEFAULT_ABI, n, ret_type, arg_types) != FFI_OK) {
        ok = 0;
    }

    kqvm_ffi_slot_t ret_slot;
    memset(&ret_slot, 0, sizeof(ret_slot));
    uint8_t* struct_ret = NULL;
    if (ok && ret_ctype == KQVM_CT_STRUCT) {
        /* libffi may write a full register's worth even for a smaller
         * struct, so the buffer is never shorter than ffi_arg. */
        size_t need = (ret_type->size > sizeof(ffi_arg)) ? ret_type->size : sizeof(ffi_arg);
        struct_ret = (uint8_t*)calloc(1, need);
        ok = struct_ret != NULL;
    }
    if (ok) {
        if (ret_ctype == KQVM_CT_STRUCT) {
            ffi_call(&cif, fn, struct_ret, arg_values);
        } else {
            /* Any integer return is widened to at least ffi_arg; reading it
             * into a narrower field would leave the rest undefined. */
            ffi_arg raw = 0;
            void* store = (ret_type == &ffi_type_float || ret_type == &ffi_type_double)
                              ? (void*)&ret_slot
                              : (void*)&raw;
            ffi_call(&cif, fn, store, arg_values);
            if (store == (void*)&raw) {
                ret_slot.i64 = (int64_t)raw;
            }
        }
    }

    /* A returned string may be one of the argument copies (`return s;`):
     * copy it out before they are freed. */
    char* ret_str = NULL;
    if (ok && ret_ctype == KQVM_CT_STRING && ret_slot.i64 != 0) {
        const char* src = (const char*)(uintptr_t)ret_slot.i64;
        size_t len = strlen(src);
        ret_str = (char*)malloc(len + 1);
        if (ret_str == NULL) {
            ok = 0;
        } else {
            memcpy(ret_str, src, len + 1);
        }
    }
    for (uint32_t i = 0; i < n; i++) {
        free(str_copies[i]);
    }
    kqvm_ffi_arena_free(&arena);

    if (!ok) {
        free(struct_ret);
        kqvm_ffi_write_failure(cpu, delta);
        return 1;
    }

    /* Hand each out-parameter's written value back through the very CValue
     * the caller's own out_param(...) variable still references -- its ctype
     * becomes the inner one, so the ordinary as_int()/as_float() accessors
     * work on it afterwards. */
    for (uint32_t i = 0; i < n; i++) {
        if (out_cvalue[i] == 0) {
            continue;
        }
        int64_t iv = 0;
        double fv = 0.0;
        uint64_t pv = 0;
        switch (out_inner[i]) {
            case KQVM_CT_I8:   iv = out_scratch[i].i8; break;
            case KQVM_CT_I16:  iv = out_scratch[i].i16; break;
            case KQVM_CT_I32:  iv = out_scratch[i].i32; break;
            case KQVM_CT_I64:  iv = out_scratch[i].i64; break;
            case KQVM_CT_U8:   iv = (int64_t)out_scratch[i].u8; break;
            case KQVM_CT_U16:  iv = (int64_t)out_scratch[i].u16; break;
            case KQVM_CT_U32:  iv = (int64_t)out_scratch[i].u32; break;
            case KQVM_CT_U64:  iv = (int64_t)out_scratch[i].u64; break;
            case KQVM_CT_BOOL: iv = out_scratch[i].u8 ? 1 : 0; break;
            case KQVM_CT_F32:  fv = (double)out_scratch[i].f32; break;
            case KQVM_CT_F64:  fv = out_scratch[i].f64; break;
            case KQVM_CT_PTR:  pv = (uint64_t)(uintptr_t)out_scratch[i].ptr; break;
            default: break;
        }
        kqvm_ffi_write_field(cpu, cvalue_class, out_cvalue[i], KQVM_CV_CTYPE,
                             kqvm_val_i64(KQVM_TYPE_INT32, out_inner[i]));
        kqvm_ffi_write_field(cpu, cvalue_class, out_cvalue[i], KQVM_CV_INT,
                             kqvm_val_i64(KQVM_TYPE_INT64, iv));
        kqvm_val_t f = kqvm_val_i64(KQVM_TYPE_FLOAT64, 0);
        f.as.f64 = fv;
        kqvm_ffi_write_field(cpu, cvalue_class, out_cvalue[i], KQVM_CV_FLOAT, f);
        kqvm_ffi_write_field(cpu, cvalue_class, out_cvalue[i], KQVM_CV_PTR,
                             kqvm_val_i64(KQVM_TYPE_UINT64, (int64_t)pv));
    }

    if (ret_ctype == KQVM_CT_STRUCT) {
        kqvm_ffi_buf_t entry;
        memset(&entry, 0, sizeof(entry));
        entry.data = struct_ret;
        entry.size = ret_size;
        entry.type_id = ret_struct_type;
        pal_mutex_lock(g_kqvm_ffi_mutex);
        int64_t buf_id = kqvm_ffi_buf_store_locked(entry);
        pal_mutex_unlock(g_kqvm_ffi_mutex);
        if (buf_id == 0) {
            free(struct_ret);
            kqvm_ffi_write_failure(cpu, delta);
            return 1;
        }
        kqvm_ffi_write_cvalue(cpu, delta, KQVM_CT_STRUCT, buf_id, 0.0, NULL, 0,
                              (uint64_t)ret_struct_type);
        return 1;
    }

    switch (ret_ctype) {
        case KQVM_CT_VOID:
            kqvm_ffi_write_cvalue(cpu, delta, KQVM_CT_VOID, 0, 0.0, NULL, 0, 0);
            break;
        case KQVM_CT_I8:
            kqvm_ffi_write_cvalue(cpu, delta, ret_ctype, (int8_t)ret_slot.i64, 0.0, NULL, 0, 0);
            break;
        case KQVM_CT_I16:
            kqvm_ffi_write_cvalue(cpu, delta, ret_ctype, (int16_t)ret_slot.i64, 0.0, NULL, 0, 0);
            break;
        case KQVM_CT_I32:
            kqvm_ffi_write_cvalue(cpu, delta, ret_ctype, (int32_t)ret_slot.i64, 0.0, NULL, 0, 0);
            break;
        case KQVM_CT_I64:
            kqvm_ffi_write_cvalue(cpu, delta, ret_ctype, ret_slot.i64, 0.0, NULL, 0, 0);
            break;
        case KQVM_CT_U8:
            kqvm_ffi_write_cvalue(cpu, delta, ret_ctype, (int64_t)(uint8_t)ret_slot.i64, 0.0, NULL, 0, 0);
            break;
        case KQVM_CT_U16:
            kqvm_ffi_write_cvalue(cpu, delta, ret_ctype, (int64_t)(uint16_t)ret_slot.i64, 0.0, NULL, 0, 0);
            break;
        case KQVM_CT_U32:
            kqvm_ffi_write_cvalue(cpu, delta, ret_ctype, (int64_t)(uint32_t)ret_slot.i64, 0.0, NULL, 0, 0);
            break;
        case KQVM_CT_U64:
            kqvm_ffi_write_cvalue(cpu, delta, ret_ctype, (int64_t)(uint64_t)ret_slot.i64, 0.0, NULL, 0, 0);
            break;
        case KQVM_CT_BOOL:
            kqvm_ffi_write_cvalue(cpu, delta, ret_ctype, (ret_slot.i64 & 0xFF) ? 1 : 0, 0.0, NULL, 0, 0);
            break;
        case KQVM_CT_F32:
            kqvm_ffi_write_cvalue(cpu, delta, ret_ctype, 0, (double)ret_slot.f32, NULL, 0, 0);
            break;
        case KQVM_CT_F64:
            kqvm_ffi_write_cvalue(cpu, delta, ret_ctype, 0, ret_slot.f64, NULL, 0, 0);
            break;
        case KQVM_CT_PTR:
            kqvm_ffi_write_cvalue(cpu, delta, ret_ctype, 0, 0.0, NULL, 0, (uint64_t)ret_slot.i64);
            break;
        case KQVM_CT_STRING:
            kqvm_ffi_write_cvalue(cpu, delta, ret_ctype, 0, 0.0, (ret_str != NULL) ? ret_str : "",
                                  (ret_str != NULL) ? strlen(ret_str) : 0, 0);
            free(ret_str);
            break;
        default:
            kqvm_ffi_write_failure(cpu, delta);
            break;
    }
    return 1;
}

/* ---- Struct / array marshalling ----------------------------------------- */

/* __ffi_marshal_struct<T>(value: T) -> CValue -- cstruct<T>.
 *
 * A struct argument arrives BY VALUE: the stack slot holds its raw field
 * bytes, not a heap address, so the conversion reads straight from the slot.
 * The resulting CValue carries the buffer id in `_int_val` and T's own
 * type_id in `_ptr_val` -- as_struct<T> checks that id against T before
 * unmarshalling, so a mismatched T fails cleanly instead of reinterpreting
 * the wrong bytes.
 */
static int kqvm_native_ffi_marshal_struct(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t value = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_type_id_t type_id = value.tag;

    uint32_t size, align;
    const kqvm_type_desc_t* desc = kqvm_rtti_get_true(cpu->rtti, type_id);
    if (desc == NULL || desc->kind != KQVM_TDK_STRUCT ||
        !kqvm_ffi_c_size_align(cpu, type_id, &size, &align, 0) || size == 0) {
        kqvm_ffi_write_failure(cpu, d0);
        return 1;
    }

    kqvm_ffi_buf_t entry;
    memset(&entry, 0, sizeof(entry));
    entry.data = (uint8_t*)calloc(1, size);
    entry.size = size;
    entry.type_id = type_id;
    /* A value composite reaches a native as the address of its bytes in
     * its stack slot (kqvm_native_read_stack): read in place, no
     * scratch copy of its bytes is made before converting them
     * field by field. */
    if (entry.data == NULL || value.as.u64 == 0 ||
        !kqvm_ffi_kq_to_c(cpu, value.as.u64, type_id, entry.data, &entry, 0)) {
        kqvm_ffi_buf_free_fields(&entry);
        kqvm_ffi_write_failure(cpu, d0);
        return 1;
    }
    pal_mutex_lock(g_kqvm_ffi_mutex);
    int64_t buf_id = kqvm_ffi_buf_store_locked(entry);
    pal_mutex_unlock(g_kqvm_ffi_mutex);
    if (buf_id == 0) {
        kqvm_ffi_buf_free_fields(&entry);
        kqvm_ffi_write_failure(cpu, d0);
        return 1;
    }
    kqvm_ffi_write_cvalue(cpu, d0, KQVM_CT_STRUCT, buf_id, 0.0, NULL, 0, (uint64_t)type_id);
    return 1;
}

/* __ffi_unmarshal_struct<T>(buf_id: int64, probe: array<T,0>) -> T.
 *
 * `probe` is the "type-only, always empty" idiom serialize.kq already uses to
 * hand a bare return-position T's type_id to a native: T is read off the
 * probe array's element type, never from a value. */
static int kqvm_native_ffi_unmarshal_struct(kqvm_cpu_t* cpu) {
    size_t d0, d1;
    kqvm_val_t buf_v = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_val_t probe_v = kqvm_native_read_stack(cpu, d0, &d1);
    size_t delta = d0 + d1;

    kqvm_array_view_t probe;
    kqvm_type_id_t target = 0;
    if (probe_v.as.u64 != 0 && kqvm_array_load(cpu, probe_v.as.u64, &probe)) {
        target = probe.element_type;
    }
    const kqvm_type_desc_t* desc = kqvm_rtti_get_true(cpu->rtti, target);
    uint32_t kq_size = (desc != NULL) ? kqvm_rtti_type_size(cpu->rtti, target) : 0;

    if (desc == NULL || desc->kind != KQVM_TDK_STRUCT || kq_size == 0) {
        kqvm_native_write_stack(cpu, delta, kqvm_val_i64(KQVM_TYPE_INT64, 0));
        return 1;
    }

    /* A value composite is RETURNED boxed too: build it in a heap block and
     * hand back its address, which kqvm_native_write_stack then copies inline
     * into the slot. Because that write is a snapshot rather than a
     * reference, the block is unreachable from the GC's roots while it is
     * being filled -- and filling a `string` field allocates. So the address
     * goes into the reply slot FIRST, where the stack scan can see it, and
     * the real composite value replaces it once every field is written --
     * tagged OBJREF, the VM's own temporary root: an ADDRESS slot is opaque
     * to the collector, and the block would be swept under the
     * string fields' allocations. */
    size_t scratch = kqvm_cpu_heap_alloc(cpu, target, kq_size);
    if (scratch == 0) {
        kqvm_native_write_stack(cpu, delta, kqvm_val_i64(KQVM_TYPE_INT64, 0));
        return 1;
    }
    memset(kqvm_mem_ptr(cpu->mem, scratch), 0, kq_size);
    kqvm_native_write_stack(cpu, delta, kqvm_val_address(KQVM_TYPE_OBJREF, (uint64_t)scratch));

    pal_mutex_lock(g_kqvm_ffi_mutex);
    kqvm_ffi_buf_t* b = kqvm_ffi_buf_at(buf_v.as.i64);
    int ok = (b != NULL && !b->is_array && b->type_id == target);
    uint8_t* data = ok ? b->data : NULL;
    pal_mutex_unlock(g_kqvm_ffi_mutex);

    if (ok && data != NULL) {
        kqvm_ffi_c_to_kq(cpu, data, target, (uint64_t)scratch, 0);
    }
    /* A miss leaves the zeroed T, defensively -- ffi.kq has already checked
     * ctype() and the type_id before calling here. */
    kqvm_native_write_stack(cpu, delta, kqvm_val_address(target, (uint64_t)scratch));
    return 1;
}

/* __ffi_marshal_array<T>(value: array<T>) -> CValue -- carray<T>. */
static int kqvm_native_ffi_marshal_array(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t arr_v = kqvm_native_read_stack(cpu, 0, &d0);

    kqvm_array_view_t view;
    if (arr_v.as.u64 == 0 || !kqvm_array_load(cpu, arr_v.as.u64, &view)) {
        kqvm_ffi_write_failure(cpu, d0);
        return 1;
    }
    uint32_t esz, eal;
    if (!kqvm_ffi_c_size_align(cpu, view.element_type, &esz, &eal, 0) || esz == 0) {
        kqvm_ffi_write_failure(cpu, d0);
        return 1;
    }
    kqvm_ffi_buf_t entry;
    memset(&entry, 0, sizeof(entry));
    entry.size = esz * ((view.size > 0) ? view.size : 1u);
    entry.data = (uint8_t*)calloc(1, entry.size);
    entry.type_id = view.element_type;
    entry.length = view.size;
    entry.is_array = 1;
    int ok = entry.data != NULL;
    for (uint32_t i = 0; i < view.size && ok; i++) {
        ok = kqvm_ffi_kq_to_c(cpu, view.elements_off + (uint64_t)i * view.elem_size,
                              view.element_type, entry.data + (size_t)i * esz, &entry, 0);
    }
    if (!ok) {
        kqvm_ffi_buf_free_fields(&entry);
        kqvm_ffi_write_failure(cpu, d0);
        return 1;
    }
    pal_mutex_lock(g_kqvm_ffi_mutex);
    int64_t buf_id = kqvm_ffi_buf_store_locked(entry);
    pal_mutex_unlock(g_kqvm_ffi_mutex);
    if (buf_id == 0) {
        kqvm_ffi_buf_free_fields(&entry);
        kqvm_ffi_write_failure(cpu, d0);
        return 1;
    }
    kqvm_ffi_write_cvalue(cpu, d0, KQVM_CT_ARRAY, buf_id, 0.0, NULL, 0, (uint64_t)view.element_type);
    return 1;
}

/* __ffi_unmarshal_array<T>(buf_id: int64, probe: array<T,0>) -> array<T>. */
static int kqvm_native_ffi_unmarshal_array(kqvm_cpu_t* cpu) {
    size_t d0, d1;
    kqvm_val_t buf_v = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_val_t probe_v = kqvm_native_read_stack(cpu, d0, &d1);
    size_t delta = d0 + d1;

    kqvm_array_view_t probe;
    if (probe_v.as.u64 == 0 || !kqvm_array_load(cpu, probe_v.as.u64, &probe)) {
        kqvm_native_write_stack(cpu, delta, kqvm_val_address(KQVM_TYPE_ADDRESS, 0));
        return 1;
    }
    kqvm_type_id_t elem = probe.element_type;
    kqvm_type_id_t array_type = probe.array_type;

    pal_mutex_lock(g_kqvm_ffi_mutex);
    kqvm_ffi_buf_t* b = kqvm_ffi_buf_at(buf_v.as.i64);
    int ok = (b != NULL && b->is_array && b->type_id == elem);
    uint32_t length = ok ? b->length : 0;
    uint8_t* data = ok ? b->data : NULL;
    pal_mutex_unlock(g_kqvm_ffi_mutex);

    uint32_t esz, eal;
    if (!ok || !kqvm_ffi_c_size_align(cpu, elem, &esz, &eal, 0)) {
        kqvm_native_write_stack(cpu, delta, kqvm_val_address(KQVM_TYPE_ADDRESS, 0));
        return 1;
    }
    kqvm_val_t result;
    if (!kqvm_array_create(cpu, array_type, length, length, 1, &result)) {
        kqvm_native_write_stack(cpu, delta, kqvm_val_address(KQVM_TYPE_ADDRESS, 0));
        return 1;
    }
    /* Zeroed and published BEFORE any element is converted: an element with a
     * `string` field allocates. Same rule as everywhere else in this VM. */
    kqvm_array_view_t out;
    kqvm_array_load(cpu, result.as.u64, &out);
    if (length > 0) {
        memset(kqvm_mem_ptr(cpu->mem, out.elements_off), 0, (size_t)length * out.elem_size);
    }
    kqvm_native_write_stack(cpu, delta, result);

    for (uint32_t i = 0; i < length; i++) {
        kqvm_array_load(cpu, result.as.u64, &out);
        if (!kqvm_ffi_c_to_kq(cpu, data + (size_t)i * esz, elem,
                              out.elements_off + (uint64_t)i * out.elem_size, 0)) {
            break;
        }
    }
    return 1;
}

/* ---- Callbacks -----------------------------------------------------------
 * A Koloq function handed to C as a function pointer. libffi's CLOSURE side
 * builds the real pointer; the handler below re-enters this CPU to run the
 * Koloq body.
 *
 * WHY THE THREAD GUARD. The handler drives THIS cpu's own pc/sp/fp registers,
 * which is only sound while the invoking OS thread is the one that was
 * running when the closure was built. An kqvm_cpu_t is a bare, unsynchronised
 * container -- every other concurrent unit in this VM (an actor) gets its own
 * PRIVATE cpu, never a shared one. A native library that dispatches the
 * callback from its own worker thread would therefore corrupt execution state
 * rather than merely fail. Checked at invocation, not at registration:
 * registration cannot know where the library will call from. Real
 * cross-thread support needs a reentrant execution model, which is out of
 * scope here.
 */
typedef struct kqvm_ffi_cb {
    ffi_closure* closure;
    void* code;                 /* the executable address handed to C */
    kqvm_cpu_t* cpu;
    uint64_t fnref;           /* the function value's code word (KQVM_FNREF) */
    kqvm_type_id_t args_array_type;
    kqvm_type_id_t return_type;
    int32_t ret_ctype;
    int32_t param_ctypes[KQVM_FFI_MAX_ARGS];
    uint32_t param_count;
    ffi_cif cif;
    ffi_type* arg_types[KQVM_FFI_MAX_ARGS];
    uintptr_t creator_thread;
} kqvm_ffi_cb_t;

/* Runs a bare Koloq function value synchronously, with one array<CValue>
 * argument, and returns the CValue address it produced (0 on failure).
 *
 * The frame-register VM runs it nested inside the native call, as an actor
 * message's hooks run.
 */
static uint64_t kqvm_ffi_run_callback(kqvm_cpu_t* cpu, uint64_t fnref,
                                      kqvm_type_id_t return_type, uint64_t args_array_addr) {
    /* The callback is `fn(array<CValue>) -> CValue`: one argument, the
     * array, and a CValue reference back. The nested run itself is the
     * frame-register VM's reentrant call (kqvm_nested_call_hook), the same
     * one lang.reflect uses. */
    kqvm_val_t arg = kqvm_val_address(KQVM_TYPE_ADDRESS, args_array_addr);
    kqvm_val_t ret = kqvm_val_none();
    int ran = cpu->vm != NULL && kqvm_nested_call_hook != NULL &&
              kqvm_nested_call_hook(cpu, fnref, 0, 0, &arg, 1, return_type, &ret);
    if (!ran) {
        /* A fault inside the callback must not leave the CPU faulted for the
         * code that resumes after the native call returns -- there is no
         * Koloq-level frame here to propagate it to. */
        cpu->status = KQVM_STATUS_RUNNING;
        return 0;
    }
    return ret.as.u64;
}

static void kqvm_ffi_closure_handler(ffi_cif* cif, void* ret, void** args, void* user) {
    (void)cif;
    kqvm_ffi_cb_t* cb = (kqvm_ffi_cb_t*)user;

    if (ret != NULL) {
        memset(ret, 0, sizeof(ffi_arg));
    }
    if (pal_thread_self_id() != cb->creator_thread) {
        fprintf(stderr,
                "FFI: callback() invoked from a different OS thread - refused, not supported "
                "(see lang.ffi's callback() doc-comment). Returning a zeroed value instead of "
                "touching VM state from the wrong thread.\n");
        return;
    }

    kqvm_cpu_t* cpu = cb->cpu;
    kqvm_type_id_t cvalue_class = kqvm_ffi_cvalue_class(cpu);
    if (cvalue_class == 0) {
        return;
    }

    /* The argument array is built and published on the VM stack BEFORE any
     * CValue is allocated into it: allocating one would otherwise collect an
     * array reachable only from this C frame. Same rule as everywhere else. */
    kqvm_val_t arr;
    if (!kqvm_array_create(cpu, cb->args_array_type, cb->param_count, cb->param_count, 1, &arr)) {
        return;
    }
    size_t sp = (size_t)cpu->r[KQVM_REG_SP].as.u64;
    kqvm_array_view_t view;
    kqvm_array_load(cpu, arr.as.u64, &view);
    if (cb->param_count > 0) {
        memset(kqvm_mem_ptr(cpu->mem, view.elements_off), 0,
               (size_t)cb->param_count * view.elem_size);
    }
    size_t root_slot = kqvm_stack_push(cpu->mem, sp, arr);
    cpu->r[KQVM_REG_SP].as.u64 = (uint64_t)root_slot;

    for (uint32_t i = 0; i < cb->param_count; i++) {
        int64_t iv = 0;
        double fv = 0.0;
        uint64_t pv = 0;
        const char* sv = NULL;
        switch (cb->param_ctypes[i]) {
            case KQVM_CT_I8:   iv = *(int8_t*)args[i]; break;
            case KQVM_CT_I16:  iv = *(int16_t*)args[i]; break;
            case KQVM_CT_I32:  iv = *(int32_t*)args[i]; break;
            case KQVM_CT_I64:  iv = *(int64_t*)args[i]; break;
            case KQVM_CT_U8:   iv = (int64_t)*(uint8_t*)args[i]; break;
            case KQVM_CT_U16:  iv = (int64_t)*(uint16_t*)args[i]; break;
            case KQVM_CT_U32:  iv = (int64_t)*(uint32_t*)args[i]; break;
            case KQVM_CT_U64:  iv = (int64_t)*(uint64_t*)args[i]; break;
            case KQVM_CT_BOOL: iv = (*(uint8_t*)args[i]) ? 1 : 0; break;
            case KQVM_CT_F32:  fv = (double)*(float*)args[i]; break;
            case KQVM_CT_F64:  fv = *(double*)args[i]; break;
            case KQVM_CT_PTR:  pv = (uint64_t)(uintptr_t)(*(void**)args[i]); break;
            case KQVM_CT_STRING: sv = *(const char**)args[i]; break;
            default: break;
        }
        /* Each CValue goes straight into the already-rooted array. */
        kqvm_type_id_t cls = cvalue_class;
        uint64_t addr = kqvm_cpu_new_class_instance(cpu, cls);
        if (addr == 0) {
            break;
        }
        kqvm_array_load(cpu, arr.as.u64, &view);
        uint64_t elem = view.elements_off + (uint64_t)i * view.elem_size;
        memcpy(kqvm_mem_ptr(cpu->mem, elem), &addr, sizeof(addr));

        kqvm_ffi_write_field(cpu, cls, addr, KQVM_CV_CTYPE,
                             kqvm_val_i64(KQVM_TYPE_INT32, cb->param_ctypes[i]));
        kqvm_ffi_write_field(cpu, cls, addr, KQVM_CV_INT, kqvm_val_i64(KQVM_TYPE_INT64, iv));
        kqvm_val_t f = kqvm_val_i64(KQVM_TYPE_FLOAT64, 0);
        f.as.f64 = fv;
        kqvm_ffi_write_field(cpu, cls, addr, KQVM_CV_FLOAT, f);
        kqvm_ffi_write_field(cpu, cls, addr, KQVM_CV_PTR,
                             kqvm_val_i64(KQVM_TYPE_UINT64, (int64_t)pv));
        uint64_t str_addr = kqvm_cpu_alloc_string_result(cpu, (sv != NULL) ? sv : "",
                                                         (sv != NULL) ? strlen(sv) : 0);
        kqvm_ffi_write_field(cpu, cls, addr, KQVM_CV_STR,
                             kqvm_val_address(KQVM_TYPE_STRING, str_addr));
    }

    uint64_t result = kqvm_ffi_run_callback(cpu, cb->fnref, cb->return_type, arr.as.u64);
    cpu->r[KQVM_REG_SP] = kqvm_val_address(KQVM_TYPE_ADDRESS, (uint64_t)sp);

    if (cb->ret_ctype == KQVM_CT_VOID || result == 0 || ret == NULL) {
        return;
    }
    int64_t iv = kqvm_ffi_read_field(cpu, cvalue_class, result, KQVM_CV_INT, KQVM_TYPE_INT64).as.i64;
    double fv = kqvm_ffi_read_field(cpu, cvalue_class, result, KQVM_CV_FLOAT, KQVM_TYPE_FLOAT64).as.f64;
    uint64_t pv = kqvm_ffi_read_field(cpu, cvalue_class, result, KQVM_CV_PTR, KQVM_TYPE_UINT64).as.u64;
    switch (cb->ret_ctype) {
        case KQVM_CT_I8: case KQVM_CT_I16: case KQVM_CT_I32: case KQVM_CT_I64:
        case KQVM_CT_U8: case KQVM_CT_U16: case KQVM_CT_U32: case KQVM_CT_U64:
        case KQVM_CT_BOOL:
            *(ffi_arg*)ret = (ffi_arg)iv;
            break;
        case KQVM_CT_F32: *(float*)ret = (float)fv; break;
        case KQVM_CT_F64: *(double*)ret = fv; break;
        case KQVM_CT_PTR: *(void**)ret = (void*)(uintptr_t)pv; break;
        default: break;
    }
}

/* __ffi_callback(f, ret_ctype, param_ctypes) -> CValue boxing the trampoline's
 * function pointer as a CType.PTR, or the failure sentinel. */
/* KQVM_TRACE_FFI: why a callback is refused (the point of refusal, numbered in order). */
static void kqvm_ffi_cb_refused(int at) {
    static int trace = -1;
    if (trace < 0) trace = getenv("KQVM_TRACE_FFI") != NULL;
    if (trace) fprintf(stderr, "kqvm: ffi callback refused at check %d\n", at);
}

static int kqvm_native_ffi_callback(kqvm_cpu_t* cpu) {
    size_t d0, d1, d2;
    kqvm_val_t f_v = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_val_t ret_v = kqvm_native_read_stack(cpu, d0, &d1);
    kqvm_val_t params_v = kqvm_native_read_stack(cpu, d0 + d1, &d2);
    size_t delta = d0 + d1 + d2;

    int32_t ret_ctype = (int32_t)ret_v.as.i64;
    kqvm_array_view_t params_view;
    if (f_v.as.u64 == 0 || params_v.as.u64 == 0 ||
        !kqvm_array_load(cpu, params_v.as.u64, &params_view) ||
        params_view.size > KQVM_FFI_MAX_ARGS) {
        kqvm_ffi_cb_refused(1); kqvm_ffi_write_failure(cpu, delta);
        return 1;
    }

    /* A function VALUE is a 2-word funcobj { env_or_null, code } -- calling
     * one is an ordinary CALL_REG on the `code` word, no opcode of its
     * own. A CAPTURING closure (env != 0) is out of scope:
     * the fixed fn(array<CValue>) -> CValue frame built below has nowhere to
     * pass an environment, so refuse rather than jump into a body expecting
     * one. */
    uint64_t env = 0, code = 0;
    memcpy(&env, kqvm_mem_ptr(cpu->mem, f_v.as.u64), sizeof(env));
    memcpy(&code, kqvm_mem_ptr(cpu->mem, f_v.as.u64 + 8), sizeof(code));
    if (env != 0) {
        kqvm_ffi_cb_refused(2); kqvm_ffi_write_failure(cpu, delta);
        return 1;
    }
    /* the code word is a function reference of the frame-register VM, run through its hook */
    kqvm_type_id_t args_array_type;
    if (cpu->vm == NULL ||
        !kqvm_find_dynamic_array_type(cpu->rtti, kqvm_ffi_cvalue_class(cpu), &args_array_type)) {
        kqvm_ffi_cb_refused(3); kqvm_ffi_write_failure(cpu, delta);
        return 1;
    }

    kqvm_ffi_cb_t* cb = (kqvm_ffi_cb_t*)calloc(1, sizeof(kqvm_ffi_cb_t));
    if (cb == NULL) {
        kqvm_ffi_cb_refused(4); kqvm_ffi_write_failure(cpu, delta);
        return 1;
    }
    cb->cpu = cpu;
    cb->fnref = code;
    cb->args_array_type = args_array_type;
    cb->return_type = kqvm_ffi_cvalue_class(cpu);
    cb->ret_ctype = ret_ctype;
    cb->param_count = params_view.size;
    cb->creator_thread = pal_thread_self_id();

    int ok = 1;
    for (uint32_t i = 0; i < cb->param_count && ok; i++) {
        int32_t pc;
        memcpy(&pc, kqvm_mem_ptr(cpu->mem, params_view.elements_off + (uint64_t)i * params_view.elem_size),
               sizeof(pc));
        /* OUT is rejected alongside STRUCT/ARRAY: an out-parameter is a
         * technique for the CALLER of a native function and means nothing in
         * a callback's own signature. */
        if (pc == KQVM_CT_STRUCT || pc == KQVM_CT_ARRAY || pc == KQVM_CT_OUT ||
            kqvm_ffi_type_of(pc) == NULL) {
            ok = 0;
            break;
        }
        cb->param_ctypes[i] = pc;
        cb->arg_types[i] = kqvm_ffi_type_of(pc);
    }
    ffi_type* cb_ret = (ret_ctype == KQVM_CT_STRUCT || ret_ctype == KQVM_CT_ARRAY ||
                        ret_ctype == KQVM_CT_OUT)
                           ? NULL
                           : kqvm_ffi_type_of(ret_ctype);
    if (!ok || cb_ret == NULL) {
        free(cb);
        kqvm_ffi_cb_refused(5); kqvm_ffi_write_failure(cpu, delta);
        return 1;
    }

    cb->closure = (ffi_closure*)ffi_closure_alloc(sizeof(ffi_closure), &cb->code);
    if (cb->closure == NULL ||
        ffi_prep_cif(&cb->cif, FFI_DEFAULT_ABI, cb->param_count, cb_ret, cb->arg_types) != FFI_OK ||
        ffi_prep_closure_loc(cb->closure, &cb->cif, kqvm_ffi_closure_handler, cb, cb->code) != FFI_OK) {
        if (cb->closure != NULL) {
            ffi_closure_free(cb->closure);
        }
        free(cb);
        kqvm_ffi_cb_refused(6); kqvm_ffi_write_failure(cpu, delta);
        return 1;
    }
    /* The closure is intentionally never freed: a C library may hold the
     * pointer for as long as it likes, and lang.ffi has no unregister call
     * -- so the trampoline lives as long as the
     * program does. */
    kqvm_ffi_write_cvalue(cpu, delta, KQVM_CT_PTR, 0, 0.0, NULL, 0,
                          (uint64_t)(uintptr_t)cb->code);
    return 1;
}

/* ---- Raw bytes ---------------------------------------------------------- */

/* read_bytes(ptr: uint64, length: int32) -> array<uint8,0>. The one narrow
 * exception to "no raw memory exposed": a bounded copy-out from a pointer the
 * caller already holds, for BLOB-shaped C APIs. */
static int kqvm_native_ffi_read_bytes(kqvm_cpu_t* cpu) {
    size_t d0, d1;
    kqvm_val_t ptr_v = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_val_t len_v = kqvm_native_read_stack(cpu, d0, &d1);
    size_t delta = d0 + d1;

    const uint8_t* src = (const uint8_t*)(uintptr_t)ptr_v.as.u64;
    int64_t len = len_v.as.i64;
    uint32_t n = (src != NULL && len > 0) ? (uint32_t)len : 0;

    kqvm_type_id_t byte_array_type;
    kqvm_val_t result;
    if (!kqvm_find_dynamic_array_type(cpu->rtti, KQVM_TYPE_UINT8, &byte_array_type) ||
        !kqvm_array_create(cpu, byte_array_type, n, n, 1, &result)) {
        kqvm_native_write_stack(cpu, delta, kqvm_val_address(KQVM_TYPE_ADDRESS, 0));
        return 1;
    }
    if (n > 0) {
        kqvm_array_view_t view;
        kqvm_array_load(cpu, result.as.u64, &view);
        memcpy(kqvm_mem_ptr(cpu->mem, view.elements_off), src, n);
    }
    kqvm_native_write_stack(cpu, delta, result);
    return 1;
}

/* to_address(addr: uint64) -> NativeAddress and from_address(addr: NativeAddress) -> uint64:
 * the same 8 bytes either way. What makes a native address of the number is the type of the
 * place it is kept in: a field of type `pointer<__ffi_native>`, which the collector, the
 * compaction and the copy leave as it is (rtti.md section 5.2). */
static int kqvm_native_ffi_address(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t addr = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_native_write_stack(cpu, d0, kqvm_val_u64(KQVM_TYPE_UINT64, addr.as.u64));
    return 1;
}

int kqvm_native_dispatch_ffi(kqvm_cpu_t* cpu, uint32_t native_id) {
    switch (native_id) {
        case KQVM_NATIVE_ID_FFI_LOAD:         return kqvm_native_ffi_load(cpu);
        case KQVM_NATIVE_ID_FFI_IS_AVAILABLE: return kqvm_native_ffi_is_available(cpu);
        case KQVM_NATIVE_ID_FFI_CLOSE:        return kqvm_native_ffi_close(cpu);
        case KQVM_NATIVE_ID_FFI_HAS:          return kqvm_native_ffi_has(cpu);
        case KQVM_NATIVE_ID_FFI_SYMBOL:       return kqvm_native_ffi_symbol(cpu);
        case KQVM_NATIVE_ID_FFI_CALL:         return kqvm_native_ffi_call(cpu);
        case KQVM_NATIVE_ID_FFI_MARSHAL_STRUCT:   return kqvm_native_ffi_marshal_struct(cpu);
        case KQVM_NATIVE_ID_FFI_UNMARSHAL_STRUCT: return kqvm_native_ffi_unmarshal_struct(cpu);
        case KQVM_NATIVE_ID_FFI_MARSHAL_ARRAY:    return kqvm_native_ffi_marshal_array(cpu);
        case KQVM_NATIVE_ID_FFI_UNMARSHAL_ARRAY:  return kqvm_native_ffi_unmarshal_array(cpu);
        case KQVM_NATIVE_ID_FFI_CALLBACK:     return kqvm_native_ffi_callback(cpu);
        case KQVM_NATIVE_ID_FFI_READ_BYTES:   return kqvm_native_ffi_read_bytes(cpu);
        case KQVM_NATIVE_ID_FFI_TO_ADDRESS:
        case KQVM_NATIVE_ID_FFI_FROM_ADDRESS: return kqvm_native_ffi_address(cpu);
        default: break;
    }
    cpu->fault_opcode = KQVM_OP_CALLN;
    cpu->status = KQVM_STATUS_FAULTED;
    return 0;
}

#endif /* KQVM_ENABLE_FFI */
