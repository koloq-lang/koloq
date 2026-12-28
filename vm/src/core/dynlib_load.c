/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* `.kqd` loader: parse a dynamic library, place its
 * segments in the program's `.kqd` region, resolve its imports, apply its
 * relocations; the frame-register VM reads its TEXT (program.c). See include/kqvm/dynlib.h and
 * doc/format/kqd.md.
 */
#include "kqvm/dynlib.h"
#include "kqvm/frozen.h"
#include "kqvm/loader.h"
#include "kqvm/program.h"
#include "kqvm/loader_internal.h"

#include <stdio.h>
#include <string.h>

#include "kqvm/pal.h"
#include "kqvm/types.h"
#include "kqvm/names.h"

/* ---- Bounded little-endian reader (same discipline as loader.c's) ------- */

typedef struct dl_reader {
    const uint8_t* data;
    size_t size;
    size_t pos;
    int error;
} dl_reader_t;

static void dl_reader_at(dl_reader_t* r, const uint8_t* data, size_t size, size_t pos) {
    r->data = data;
    r->size = size;
    r->pos = pos;
    r->error = pos > size;
}

static uint64_t dl_read(dl_reader_t* r, size_t n) {
    if (r->error || r->pos + n > r->size) {
        r->error = 1;
        return 0;
    }
    uint64_t v = 0;
    for (size_t i = 0; i < n; i++) {
        v |= (uint64_t)r->data[r->pos + i] << (8 * i);
    }
    r->pos += n;
    return v;
}

static uint8_t dl_u8(dl_reader_t* r) { return (uint8_t)dl_read(r, 1); }
static uint16_t dl_u16(dl_reader_t* r) { return (uint16_t)dl_read(r, 2); }
static uint32_t dl_u32(dl_reader_t* r) { return (uint32_t)dl_read(r, 4); }

static void dl_write_le(uint8_t* dst, uint64_t v, size_t n) {
    for (size_t i = 0; i < n; i++) {
        dst[i] = (uint8_t)(v >> (8 * i));
    }
}

static uint64_t dl_read_le(const uint8_t* src, size_t n) {
    uint64_t v = 0;
    for (size_t i = 0; i < n; i++) {
        v |= (uint64_t)src[i] << (8 * i);
    }
    return v;
}

static char* dl_strdup(const char* s) {
    size_t n = strlen(s);
    char* copy = (char*)pal_alloc(n + 1);
    if (copy != NULL) {
        memcpy(copy, s, n + 1);
    }
    return copy;
}

void kqvm_binary_file_note(kqvm_binary_file_t* f, const char* path, size_t size) {
    memset(f, 0, sizeof(*f));
    if (path == NULL || path[0] == '\0') {
        return;
    }
    char absolute[4096];
    char cwd[4096];
    if (pal_path_is_absolute(path)) {
        if (strlen(path) >= sizeof absolute) {
            return;
        }
        memcpy(absolute, path, strlen(path) + 1);
    } else if (!pal_cwd(cwd, sizeof cwd) || !pal_path_join(cwd, path, absolute, sizeof absolute)) {
        return;
    }
    pal_file_info_t info;
    if (!pal_file_info(absolute, 1, &info) || info.type != PAL_FILE_TYPE_FILE || info.size != (int64_t)size) {
        return;
    }
    f->path = dl_strdup(absolute);
    f->size = info.size;
    f->mtime_ns = info.mtime_ns;
}

void kqvm_binary_file_free(kqvm_binary_file_t* f) {
    pal_free(f->path);
    memset(f, 0, sizeof(*f));
}

/* ---- Header (doc/format/kqd.md) ----------------------------------------- */

typedef kqvm_dynlib_header_t dl_header_t;
kqvm_dynlib_load_fn kqvm_dynlib_load_hook = NULL;

static int dl_section_ok(uint32_t off, uint32_t size, size_t file_size) {
    return (uint64_t)off + size <= file_size;
}

static kqvm_dynlib_status_t dl_parse_header(const uint8_t* data, size_t size, dl_header_t* h) {
    dl_reader_t r;
    dl_reader_at(&r, data, size, 0);
    if (size < 4 || !kqvm_names_is_magic(data, KQVM_NAMES_DYNAMIC_MAGIC, 4)) {
        return KQVM_DYNLIB_ERR_BAD_FORMAT;
    }
    r.pos = 4;
    uint8_t major = dl_u8(&r);
    (void)dl_u8(&r); /* minor */
    uint8_t endian = dl_u8(&r);
    h->flags = dl_u8(&r);
    if (r.error || major != 2 || endian != 0) {
        return KQVM_DYNLIB_ERR_BAD_FORMAT;
    }
    h->version = major;
    h->num_exports = dl_u32(&r);
    h->export_off = dl_u32(&r);
    h->export_size = dl_u32(&r);
    h->num_imports = dl_u32(&r);
    h->import_off = dl_u32(&r);
    h->import_size = dl_u32(&r);
    h->reloc_off = dl_u32(&r);
    h->reloc_size = dl_u32(&r);
    h->deps_off = dl_u32(&r);
    h->deps_size = dl_u32(&r);
    h->got_off = dl_u32(&r);
    h->got_size = dl_u32(&r);
    h->plt_off = dl_u32(&r);
    h->plt_size = dl_u32(&r);
    h->data_off = dl_u32(&r);
    h->data_size = dl_u32(&r);
    h->bss_size = dl_u32(&r);
    h->pool_off = dl_u32(&r);
    h->pool_size = dl_u32(&r);
    h->text_off = dl_u32(&r);
    h->text_size = dl_u32(&r);
    h->rtti_off = dl_u32(&r);
    h->rtti_size = dl_u32(&r);
    h->strpool_off = dl_u32(&r);
    h->strpool_size = dl_u32(&r);
    h->debug_off = dl_u32(&r);
    h->debug_size = dl_u32(&r);
    h->meta_off = dl_u32(&r);
    h->meta_size = dl_u32(&r);
    h->init_offset = dl_u32(&r);
    h->fini_offset = dl_u32(&r);
    h->abi_idx = major == 2 ? dl_u32(&r) : 0;
    /* the compatibility section, from the revision f6: a header of 0x90 bytes, which the first
     * table, the exports, follows */
    h->compat_off = 0;
    h->compat_size = 0;
    if (major == 2 && h->export_off >= 0x90) {
        h->compat_off = dl_u32(&r);
        h->compat_size = dl_u32(&r);
    }
    if (r.error) {
        return KQVM_DYNLIB_ERR_BAD_FORMAT;
    }
    if (!dl_section_ok(h->export_off, h->export_size, size) ||
        !dl_section_ok(h->import_off, h->import_size, size) ||
        !dl_section_ok(h->reloc_off, h->reloc_size, size) ||
        !dl_section_ok(h->deps_off, h->deps_size, size) ||
        !dl_section_ok(h->got_off, h->got_size, size) ||
        !dl_section_ok(h->plt_off, h->plt_size, size) ||
        !dl_section_ok(h->data_off, h->data_size, size) ||
        !dl_section_ok(h->pool_off, h->pool_size, size) ||
        !dl_section_ok(h->text_off, h->text_size, size) ||
        !dl_section_ok(h->rtti_off, h->rtti_size, size) ||
        !dl_section_ok(h->strpool_off, h->strpool_size, size) ||
        !dl_section_ok(h->compat_off, h->compat_size, size)) {
        return KQVM_DYNLIB_ERR_BAD_FORMAT;
    }
    return KQVM_DYNLIB_OK;
}

/* ---- Tables ------------------------------------------------------------- */

/* The string pool: a uint32 count, then per string a uint32 length and its
 * UTF-8 bytes. (doc/format/kqd.md section 13 says the length is a uint16;
 * the linker writes, and this reader expects,
 * four bytes.) */
static kqvm_dynlib_status_t dl_parse_strings(kqvm_dynlib_t* lib, const uint8_t* data, const dl_header_t* h) {
    dl_reader_t r;
    dl_reader_at(&r, data, (size_t)h->strpool_off + h->strpool_size, h->strpool_off);
    if (h->strpool_size == 0) {
        return KQVM_DYNLIB_OK;
    }
    uint32_t count = dl_u32(&r);
    if (r.error || count > h->strpool_size) {
        return KQVM_DYNLIB_ERR_BAD_FORMAT;
    }
    lib->strings = (char**)pal_alloc(sizeof(char*) * (count > 0 ? count : 1));
    if (lib->strings == NULL) {
        return KQVM_DYNLIB_ERR_OUT_OF_MEMORY;
    }
    for (uint32_t i = 0; i < count; i++) {
        uint32_t len = dl_u32(&r);
        if (r.error || r.pos + len > r.size) {
            return KQVM_DYNLIB_ERR_BAD_FORMAT;
        }
        char* str = (char*)pal_alloc((size_t)len + 1);
        if (str == NULL) {
            return KQVM_DYNLIB_ERR_OUT_OF_MEMORY;
        }
        memcpy(str, data + r.pos, len);
        str[len] = '\0';
        r.pos += len;
        lib->strings[lib->string_count++] = str;
    }
    return KQVM_DYNLIB_OK;
}

/* LibraryHandle.get_string: an out-of-range index is "", never an error. */
static const char* dl_string(const kqvm_dynlib_t* lib, uint32_t index) {
    return index < lib->string_count ? lib->strings[index] : "";
}

static kqvm_dynlib_status_t dl_parse_exports(kqvm_dynlib_t* lib, const uint8_t* data, size_t size,
                                            const dl_header_t* h) {
    if (h->num_exports == 0) {
        return KQVM_DYNLIB_OK;
    }
    if ((uint64_t)h->num_exports * 20u > size) {
        return KQVM_DYNLIB_ERR_BAD_FORMAT;
    }
    lib->exports = (kqvm_dynlib_export_t*)pal_alloc(sizeof(kqvm_dynlib_export_t) * h->num_exports);
    if (lib->exports == NULL) {
        return KQVM_DYNLIB_ERR_OUT_OF_MEMORY;
    }
    dl_reader_t r;
    dl_reader_at(&r, data, size, h->export_off);
    for (uint32_t i = 0; i < h->num_exports; i++) {
        kqvm_dynlib_export_t* e = &lib->exports[i];
        uint32_t name_idx = dl_u32(&r);
        e->symbol_type = dl_u8(&r);
        e->visibility = dl_u8(&r);
        (void)dl_u16(&r);
        e->offset = dl_u32(&r);
        e->size = dl_u32(&r);
        e->type_id = dl_u32(&r);
        if (r.error) {
            return KQVM_DYNLIB_ERR_BAD_FORMAT;
        }
        e->name = dl_string(lib, name_idx);
        lib->export_count++;
    }
    return KQVM_DYNLIB_OK;
}

static kqvm_dynlib_status_t dl_parse_imports(kqvm_dynlib_t* lib, const uint8_t* data, size_t size,
                                            const dl_header_t* h) {
    if (h->num_imports == 0) {
        return KQVM_DYNLIB_OK;
    }
    if ((uint64_t)h->num_imports * 20u > size) {
        return KQVM_DYNLIB_ERR_BAD_FORMAT;
    }
    lib->imports = (kqvm_dynlib_import_t*)pal_alloc(sizeof(kqvm_dynlib_import_t) * h->num_imports);
    if (lib->imports == NULL) {
        return KQVM_DYNLIB_ERR_OUT_OF_MEMORY;
    }
    dl_reader_t r;
    dl_reader_at(&r, data, size, h->import_off);
    for (uint32_t i = 0; i < h->num_imports; i++) {
        kqvm_dynlib_import_t* m = &lib->imports[i];
        uint32_t name_idx = dl_u32(&r);
        uint32_t lib_idx = dl_u32(&r);
        m->symbol_type = dl_u8(&r);
        m->binding = dl_u8(&r);
        (void)dl_u16(&r);
        m->type_id = dl_u32(&r);
        m->got_offset = dl_u32(&r);
        m->resolved_address = 0;
        if (r.error) {
            return KQVM_DYNLIB_ERR_BAD_FORMAT;
        }
        m->name = dl_string(lib, name_idx);
        m->lib_name = lib_idx == 0xFFFFFFFFu ? "" : dl_string(lib, lib_idx);
        lib->import_count++;
    }
    return KQVM_DYNLIB_OK;
}

static kqvm_dynlib_status_t dl_parse_relocs(kqvm_dynlib_t* lib, const uint8_t* data, size_t size,
                                           const dl_header_t* h) {
    if (h->reloc_size == 0) {
        return KQVM_DYNLIB_OK;
    }
    dl_reader_t r;
    dl_reader_at(&r, data, size, h->reloc_off);
    uint32_t count = dl_u32(&r);
    if (r.error || (uint64_t)count * 16u > h->reloc_size) {
        return KQVM_DYNLIB_ERR_BAD_FORMAT;
    }
    if (count == 0) {
        return KQVM_DYNLIB_OK;
    }
    lib->relocs = (kqvm_dynlib_reloc_t*)pal_alloc(sizeof(kqvm_dynlib_reloc_t) * count);
    if (lib->relocs == NULL) {
        return KQVM_DYNLIB_ERR_OUT_OF_MEMORY;
    }
    for (uint32_t i = 0; i < count; i++) {
        kqvm_dynlib_reloc_t* x = &lib->relocs[i];
        x->reloc_type = dl_u8(&r);
        x->section = dl_u8(&r);
        (void)dl_u16(&r);
        x->offset = dl_u32(&r);
        x->symbol_idx = dl_u32(&r);
        x->addend = (int32_t)dl_u32(&r);
        if (r.error) {
            return KQVM_DYNLIB_ERR_BAD_FORMAT;
        }
        lib->reloc_count++;
    }
    return KQVM_DYNLIB_OK;
}

static kqvm_dynlib_status_t dl_parse_deps(kqvm_dynlib_t* lib, const uint8_t* data, size_t size,
                                         const dl_header_t* h) {
    if (h->deps_size == 0) {
        return KQVM_DYNLIB_OK;
    }
    dl_reader_t r;
    dl_reader_at(&r, data, size, h->deps_off);
    uint32_t count = dl_u32(&r);
    if (r.error || (uint64_t)count * 16u > h->deps_size) {
        return KQVM_DYNLIB_ERR_BAD_FORMAT;
    }
    if (count == 0) {
        return KQVM_DYNLIB_OK;
    }
    lib->deps = (kqvm_dynlib_dep_t*)pal_alloc(sizeof(kqvm_dynlib_dep_t) * count);
    if (lib->deps == NULL) {
        return KQVM_DYNLIB_ERR_OUT_OF_MEMORY;
    }
    for (uint32_t i = 0; i < count; i++) {
        kqvm_dynlib_dep_t* d = &lib->deps[i];
        uint32_t name_idx = dl_u32(&r);
        d->min_version = dl_u32(&r);
        d->flags = dl_u32(&r);
        (void)dl_u32(&r);
        if (r.error) {
            return KQVM_DYNLIB_ERR_BAD_FORMAT;
        }
        d->name = dl_string(lib, name_idx);
        lib->dep_count++;
    }
    return KQVM_DYNLIB_OK;
}

/* ---- Region allocator ----------------------------------------------------
 * First fit over a sorted, coalesced list of free ranges. Libraries are
 * few and loaded rarely; simplicity wins. (The reference never reclaims a
 * library's memory -- alloc_dynlib only bumps; reclaiming it is not
 * observable and keeps a load/unload loop from exhausting the region.) */

#define DL_ALIGN 16u

static int dl_ranges_reserve(kqvm_dynlib_registry_t* reg, size_t need) {
    if (need <= reg->free_capacity) {
        return 1;
    }
    size_t cap = reg->free_capacity == 0 ? 8 : reg->free_capacity * 2;
    while (cap < need) {
        cap *= 2;
    }
    kqvm_dynlib_range_t* grown = (kqvm_dynlib_range_t*)pal_alloc(sizeof(kqvm_dynlib_range_t) * cap);
    if (grown == NULL) {
        return 0;
    }
    if (reg->free_count > 0) {
        memcpy(grown, reg->free_ranges, sizeof(kqvm_dynlib_range_t) * reg->free_count);
    }
    pal_free(reg->free_ranges);
    reg->free_ranges = grown;
    reg->free_capacity = cap;
    return 1;
}

static int dl_region_alloc(kqvm_dynlib_registry_t* reg, size_t size, uint64_t* out_addr) {
    size_t want = (size + (DL_ALIGN - 1)) & ~(size_t)(DL_ALIGN - 1);
    if (want == 0) {
        want = DL_ALIGN;
    }
    for (size_t i = 0; i < reg->free_count; i++) {
        kqvm_dynlib_range_t* fr = &reg->free_ranges[i];
        if (fr->size >= want) {
            *out_addr = fr->addr;
            fr->addr += want;
            fr->size -= want;
            if (fr->size == 0) {
                memmove(fr, fr + 1, sizeof(*fr) * (reg->free_count - i - 1));
                reg->free_count--;
            }
            return 1;
        }
    }
    return 0;
}

static void dl_region_free(kqvm_dynlib_registry_t* reg, uint64_t addr, size_t size) {
    size_t len = (size + (DL_ALIGN - 1)) & ~(size_t)(DL_ALIGN - 1);
    if (len == 0) {
        len = DL_ALIGN;
    }
    if (!dl_ranges_reserve(reg, reg->free_count + 1)) {
        return; /* leaks the range: only possible when the host is out of memory */
    }
    size_t i = 0;
    while (i < reg->free_count && reg->free_ranges[i].addr < addr) {
        i++;
    }
    memmove(&reg->free_ranges[i + 1], &reg->free_ranges[i], sizeof(kqvm_dynlib_range_t) * (reg->free_count - i));
    reg->free_ranges[i].addr = addr;
    reg->free_ranges[i].size = len;
    reg->free_count++;
    /* Coalesce with the next, then with the previous. */
    if (i + 1 < reg->free_count && reg->free_ranges[i].addr + reg->free_ranges[i].size == reg->free_ranges[i + 1].addr) {
        reg->free_ranges[i].size += reg->free_ranges[i + 1].size;
        memmove(&reg->free_ranges[i + 1], &reg->free_ranges[i + 2],
                sizeof(kqvm_dynlib_range_t) * (reg->free_count - i - 2));
        reg->free_count--;
    }
    if (i > 0 && reg->free_ranges[i - 1].addr + reg->free_ranges[i - 1].size == reg->free_ranges[i].addr) {
        reg->free_ranges[i - 1].size += reg->free_ranges[i].size;
        memmove(&reg->free_ranges[i], &reg->free_ranges[i + 1],
                sizeof(kqvm_dynlib_range_t) * (reg->free_count - i - 1));
        reg->free_count--;
    }
}

static uint8_t* dl_host(const kqvm_dynlib_registry_t* reg, uint64_t addr) {
    return reg->region + (addr - reg->region_addr);
}

/* ---- Registry ----------------------------------------------------------- */

void kqvm_dynlib_registry_init(kqvm_dynlib_registry_t* reg, uint8_t* region, uint64_t region_addr,
                              size_t region_size) {
    memset(reg, 0, sizeof(*reg));
    reg->region = region;
    reg->region_addr = region_addr;
    reg->region_size = region_size;
    reg->next_id = 1; /* per-registry counter: the first dl_open returns 1 */
    reg->mutex = NULL;
    if (region_size >= DL_ALIGN && dl_ranges_reserve(reg, 1)) {
        reg->free_ranges[0].addr = region_addr;
        reg->free_ranges[0].size = region_size & ~(size_t)(DL_ALIGN - 1);
        reg->free_count = 1;
    }
}

/* ---- What the actors read without the lock --------------------------------------------------
 * A view (kqvm_dynlib_view_t, kqvm_dynlib_strings_t) is made whole, then published by a releasing
 * store of its pointer; an actor reads the pointer with an acquiring load and walks what it
 * points to, which no one writes again. The view a load or an unload replaces stays allocated, as
 * an actor may still be walking it: the registry frees them all when it is destroyed. Under MSVC,
 * the interlocked intrinsics, which order on ARM64 as well as on x64. */
#if defined(_MSC_VER)
#include <intrin.h>
#define DL_PUBLISH(p, v) ((void)_InterlockedExchangePointer((void* volatile*)(p), (void*)(v)))
#define DL_READ(p) _InterlockedCompareExchangePointer((void* volatile*)(p), NULL, NULL)
#else
#define DL_PUBLISH(p, v) __atomic_store_n((p), (v), __ATOMIC_RELEASE)
#define DL_READ(p) __atomic_load_n((p), __ATOMIC_ACQUIRE)
#endif

/* Publishes `libs` as it stands; 0 when out of memory (the view before stays). */
static int dl_publish_libs(kqvm_dynlib_registry_t* reg) {
    size_t n = reg->lib_count;
    kqvm_dynlib_view_t* v = (kqvm_dynlib_view_t*)pal_alloc(sizeof(kqvm_dynlib_view_t) +
                                                           sizeof(kqvm_dynlib_t*) * (n > 0 ? n - 1 : 0));
    if (v == NULL) {
        return 0;
    }
    v->older = reg->view;
    v->count = n;
    v->libs[0] = NULL;
    if (n > 0) {
        memcpy(v->libs, reg->libs, sizeof(kqvm_dynlib_t*) * n);
    }
    DL_PUBLISH(&reg->view, v);
    return 1;
}

const kqvm_dynlib_view_t* kqvm_dynlib_loaded(const kqvm_dynlib_registry_t* reg) {
    return reg != NULL ? (const kqvm_dynlib_view_t*)DL_READ(&reg->view) : NULL;
}

/* Publishes the strings of every typeset, by program string index; 0 when out of memory. */
static int dl_publish_strings(kqvm_dynlib_registry_t* reg) {
    uint32_t base = reg->program_rtti != NULL ? reg->program_rtti->string_count : 0;
    uint32_t n = reg->string_next > base ? reg->string_next - base : 0;
    kqvm_dynlib_strings_t* v = (kqvm_dynlib_strings_t*)pal_alloc(sizeof(kqvm_dynlib_strings_t) +
                                                                 sizeof(const char*) * (n > 0 ? n - 1 : 0));
    if (v == NULL) {
        return 0;
    }
    v->older = reg->string_view;
    v->base = base;
    v->count = n;
    for (uint32_t i = 0; i < (n > 0 ? n : 1); i++) {
        v->strings[i] = NULL;
    }
    for (size_t i = 0; i < reg->typeset_count; i++) {
        const kqvm_dynlib_typeset_t* t = &reg->typesets[i];
        for (uint32_t k = 0; k < t->string_count; k++) {
            uint32_t idx = t->string_base + k;
            if (idx >= base && idx - base < n) {
                v->strings[idx - base] = t->strings[k];
            }
        }
    }
    DL_PUBLISH(&reg->string_view, v);
    return 1;
}

static void dl_lib_free(kqvm_dynlib_t* lib) {
    if (lib == NULL) {
        return;
    }
    if (lib->free_program != NULL) {
        lib->free_program(lib);
    }
    if (!lib->rtti_shared) {
        kqvm_rtti_destroy(&lib->rtti);
    }
    kqvm_debug_destroy(&lib->debug);
    if (lib->pool_consts) pal_free(lib->pool_consts);
    if (lib->type_map) pal_free(lib->type_map);
    if (lib->global_home) pal_free(lib->global_home);
    if (lib->adopted_addr) pal_free(lib->adopted_addr);
    if (lib->adopted_size) pal_free(lib->adopted_size);
    if (lib->text) pal_free(lib->text);
    for (size_t i = 0; i < lib->string_count; i++) {
        pal_free(lib->strings[i]);
    }
    if (lib->strings) pal_free(lib->strings);
    if (lib->exports) pal_free(lib->exports);
    if (lib->imports) pal_free(lib->imports);
    if (lib->relocs) pal_free(lib->relocs);
    if (lib->deps) pal_free(lib->deps);
    if (lib->name) pal_free(lib->name);
    if (lib->path) pal_free(lib->path);
    kqvm_meta_destroy(&lib->meta);
    kqvm_compat_free(&lib->compat);
    kqvm_binary_file_free(&lib->file);
    pal_free(lib);
}

static void dl_free_desc_arrays(kqvm_type_desc_t* d);

void kqvm_dynlib_registry_destroy(kqvm_dynlib_registry_t* reg) {
    for (size_t i = 0; i < reg->lib_count; i++) {
        dl_lib_free(reg->libs[i]);
    }
    if (reg->libs) pal_free(reg->libs);
    if (reg->free_ranges) pal_free(reg->free_ranges);
    for (size_t i = 0; i < reg->typeset_count; i++) {
        /* The imported types live past the program's own entries, which are
         * the only ones kqvm_rtti_destroy frees: their copied arrays go here,
         * those of an unloaded library's types too. */
        if (reg->program_rtti != NULL) {
            for (size_t e = reg->typesets[i].lo; e < reg->typesets[i].hi; e++) {
                if (e >= reg->program_rtti->used) {
                    dl_free_desc_arrays(&reg->program_rtti->entries[e]);
                }
            }
        }
        for (uint32_t k = 0; k < reg->typesets[i].string_count; k++) pal_free(reg->typesets[i].strings[k]);
        pal_free(reg->typesets[i].strings);
        pal_free(reg->typesets[i].path);
    }
    if (reg->free_types) pal_free(reg->free_types);
    if (reg->typesets) pal_free(reg->typesets);
    if (reg->type_index_keys) pal_free(reg->type_index_keys);
    if (reg->type_index_entries) pal_free(reg->type_index_entries);
    while (reg->view != NULL) {
        kqvm_dynlib_view_t* older = reg->view->older;
        pal_free(reg->view);
        reg->view = older;
    }
    while (reg->string_view != NULL) {
        kqvm_dynlib_strings_t* older = reg->string_view->older;
        pal_free(reg->string_view);
        reg->string_view = older;
    }
    if (reg->mutex) pal_mutex_destroy(reg->mutex);
    kqvm_meta_destroy(&reg->program_meta);
    kqvm_compat_free(&reg->program_compat);
    kqvm_binary_file_free(&reg->program_file);
    if (reg->program_name) pal_free(reg->program_name);
    memset(reg, 0, sizeof(*reg));
}

/* Asked by any actor (a module's code by its id), the lock held or not: the published view. */
kqvm_dynlib_t* kqvm_dynlib_by_id(const kqvm_dynlib_registry_t* reg, uint32_t id) {
    const kqvm_dynlib_view_t* v = kqvm_dynlib_loaded(reg);
    for (size_t i = 0; v != NULL && i < v->count; i++) {
        if (v->libs[i]->id == id) {
            return v->libs[i];
        }
    }
    return NULL;
}

kqvm_dynlib_t* kqvm_dynlib_by_name(const kqvm_dynlib_registry_t* reg, const char* name) {
    for (size_t i = 0; i < reg->lib_count; i++) {
        if (strcmp(reg->libs[i]->name, name) == 0) {
            return reg->libs[i];
        }
    }
    return NULL;
}

kqvm_dynlib_t* kqvm_dynlib_by_module(const kqvm_dynlib_registry_t* reg, const char* name) {
    kqvm_dynlib_t* lib = kqvm_dynlib_by_name(reg, name);
    if (lib != NULL) {
        return lib;
    }
    size_t nlen = strlen(name);
    if (nlen > 4 && kqvm_names_is_dynamic_ext(name + nlen - 4)) {
        nlen -= 4;                      /* a dependency is named with its extension */
    }
    for (size_t i = 0; i < reg->lib_count; i++) {
        const char* file = reg->libs[i]->path != NULL ? kqvm_meta_base_name(reg->libs[i]->path) : NULL;
        if (file != NULL && strncmp(file, name, nlen) == 0 && kqvm_names_is_dynamic_ext(file + nlen)) {
            return reg->libs[i];
        }
    }
    return NULL;
}

const kqvm_dynlib_export_t* kqvm_dynlib_find_export(const kqvm_dynlib_t* lib, const char* name) {
    /* The reference keeps exports in a dict keyed by name, so a duplicate
     * name keeps the LAST entry; scanning backwards matches that. */
    for (size_t i = lib->export_count; i > 0; i--) {
        if (strcmp(lib->exports[i - 1].name, name) == 0) {
            return &lib->exports[i - 1];
        }
    }
    return NULL;
}

uint64_t kqvm_dynlib_export_address(const kqvm_dynlib_t* lib, const kqvm_dynlib_export_t* exp) {
    switch (exp->symbol_type) {
        case KQVM_DYNSYM_FUNCTION:
        case KQVM_DYNSYM_LABEL:
            if (lib->prog != NULL) {
                return (1ull << 60) | ((uint64_t)lib->id << 32) | exp->offset; /* KQVM_FNREF: bit 60, the function's index in its module */
            }
            return KQVM_CODE_ADDR(lib->id, exp->offset);
        case KQVM_DYNSYM_DATA:
            return lib->data_address + exp->offset;
        default:
            return lib->block_addr + exp->offset;
    }
}

int kqvm_dynlib_resolve_symbol(const kqvm_dynlib_registry_t* reg, const char* name, const char* lib_hint,
                              uint64_t* out_addr, kqvm_dynlib_t** out_owner,
                              const kqvm_dynlib_export_t** out_export) {
    if (lib_hint != NULL && lib_hint[0] != '\0') {
        kqvm_dynlib_t* hinted = kqvm_dynlib_by_module(reg, lib_hint);
        if (hinted != NULL) {
            const kqvm_dynlib_export_t* e = kqvm_dynlib_find_export(hinted, name);
            if (e != NULL && e->visibility == KQVM_DYNVIS_PUBLIC) {
                if (out_addr) *out_addr = kqvm_dynlib_export_address(hinted, e);
                if (out_owner) *out_owner = hinted;
                if (out_export) *out_export = e;
                return 1;
            }
        }
    }
    for (size_t i = 0; i < reg->lib_count; i++) {
        kqvm_dynlib_t* lib = reg->libs[i];
        const kqvm_dynlib_export_t* e = kqvm_dynlib_find_export(lib, name);
        if (e != NULL && e->visibility == KQVM_DYNVIS_PUBLIC) {
            if (out_addr) *out_addr = kqvm_dynlib_export_address(lib, e);
            if (out_owner) *out_owner = lib;
            if (out_export) *out_export = e;
            return 1;
        }
    }
    return 0;
}

/* ---- Type import (doc/vm/dev/17, 17.7) --------------------------------------
 * TypeRegistry.import_library_types, for the C tables. Every type of the
 * library gets a program id: a named type the program already has (the
 * library's own exports, seen by the program when it was compiled against
 * the library, and every stdlib type the library links in) and a library
 * `external` placeholder map onto the program's type of that name; any
 * other type is copied into a free entry of the program's table, every
 * type id and name inside it translated. The program's table is shared by
 * every actor, so it is only ever written in entries no id refers to yet,
 * and never reallocated: the free entries are those past its last type,
 * up to the capacity it was parsed with. */

static const char* dl_lib_string(const kqvm_dynlib_t* lib, uint32_t idx) {
    return idx < lib->rtti.string_count ? lib->rtti.strings[idx] : NULL;
}

/* Read by any actor (kqvm_rtti_string): the published strings, never the typesets. */
static const char* dl_string_ext(const void* ctx, uint32_t idx) {
    const kqvm_dynlib_registry_t* reg = (const kqvm_dynlib_registry_t*)ctx;
    const kqvm_dynlib_strings_t* v = (const kqvm_dynlib_strings_t*)DL_READ(&reg->string_view);
    if (v == NULL || idx < v->base || idx - v->base >= v->count) {
        return NULL;
    }
    return v->strings[idx - v->base];
}

static kqvm_dynlib_typeset_t* dl_typeset_for(kqvm_dynlib_registry_t* reg, const char* path) {
    for (size_t i = 0; i < reg->typeset_count; i++) {
        if (reg->typesets[i].path != NULL && strcmp(reg->typesets[i].path, path) == 0) {
            return &reg->typesets[i];
        }
    }
    return NULL;
}

static void dl_index_range(kqvm_dynlib_registry_t* reg, size_t lo, size_t hi);
static void dl_empty_entries(kqvm_dynlib_registry_t* reg, size_t lo, size_t hi);
static int dl_free_types_add(kqvm_dynlib_registry_t* reg, size_t lo, size_t count);

void kqvm_dynlib_registry_attach_program(kqvm_dynlib_registry_t* reg, kqvm_rtti_table_t* rtti) {
    reg->program_rtti = rtti;
    size_t used = 0;
    for (size_t i = 0; i < rtti->used; i++) {
        if (rtti->entries[i].kind != KQVM_TDK_NONE) {
            used = i + 1;
        }
    }
    reg->program_type_limit = used;
    reg->type_next = used;
    reg->string_next = rtti->string_count;
    dl_index_range(reg, 0, used);
    rtti->string_ext = dl_string_ext;
    rtti->string_ext_ctx = reg;
}

/* Whether a type name is numbered per registry (`array#3`, `ptr#1`): the
 * same such name means a DIFFERENT type in another registry. */
static int dl_synthetic_name(const char* name) {
    return name == NULL || strchr(name, '#') != NULL;
}


/* ---- the index of the program's type table ------------------------------------------
 * Every lookup of the loader by a name or by a shape walked the whole table, and loading a
 * library cost as much as everything loaded before it: twenty libraries of a few thousand
 * types took minutes. The index gives the entries that have a key; each lookup checks them
 * against the table as before, and keeps the lowest entry, as the walk did. */

#define DL_INDEX_NAME 0x9E3779B97F4A7C15ull
#define DL_INDEX_SHAPE 0xC2B2AE3D27D4EB4Full

static uint64_t dl_mix(uint64_t h, uint64_t v) {
    h ^= v + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2);
    h *= 0xFF51AFD7ED558CCDull;
    return h ^ (h >> 33);
}

/* A key is never 0: 0 marks an empty slot. */
static uint64_t dl_key(uint64_t h) {
    return h == 0 ? 1 : h;
}

static uint64_t dl_name_key(const char* name) {
    uint64_t h = DL_INDEX_NAME;
    for (const unsigned char* c = (const unsigned char*)name; *c != '\0'; c++) {
        h = (h ^ *c) * 0x100000001B3ull;
    }
    return dl_key(h);
}

/* The shape key of an array or a pointer (its element and fixed size), a typedef of one
 * parent (it). The types are program ids, as dl_table_*_like compare them. */
static uint64_t dl_shape_key_of(int kind, kqvm_type_id_t element, uint32_t fixed) {
    return dl_key(dl_mix(dl_mix(dl_mix(DL_INDEX_SHAPE, (uint64_t)kind), element), fixed));
}

/* A tuple's key: its fields' types; a variant's: its arms' tags and types (program ids). */
static uint64_t dl_fields_key(int kind, uint32_t count) {
    return dl_mix(dl_mix(DL_INDEX_SHAPE, (uint64_t)kind + 1000u), count);
}

/* A table entry's shape key (dl_shape_key_of, dl_fields_key), 0 for a kind with none. */
static uint64_t dl_shape_key(const kqvm_type_desc_t* d) {
    uint64_t h;
    switch (d->kind) {
        case KQVM_TDK_TUPLE:
            if (d->field_count == 0) return 0;
            h = dl_fields_key((int)d->kind, d->field_count);
            for (uint32_t k = 0; k < d->field_count; k++) h = dl_mix(h, d->fields[k].type_id);
            return dl_key(h);
        case KQVM_TDK_VARIANT:
            if (d->variant_arm_count == 0) return 0;
            h = dl_fields_key((int)d->kind, d->variant_arm_count);
            for (uint32_t k = 0; k < d->variant_arm_count; k++) {
                h = dl_mix(dl_mix(h, d->variant_arms[k].tag_value), d->variant_arms[k].type_id);
            }
            return dl_key(h);
        case KQVM_TDK_ARRAY:
        case KQVM_TDK_POINTER:
            return dl_shape_key_of((int)d->kind, d->element_type_id, d->fixed_size);
        case KQVM_TDK_TYPEDEF:
            return d->parent_count == 1 ? dl_shape_key_of((int)d->kind, d->parent_type_ids[0], 0) : 0;
        default:
            break;
    }
    return 0;
}

static int dl_index_grow(kqvm_dynlib_registry_t* reg) {
    size_t cap = reg->type_index_capacity == 0 ? 4096 : reg->type_index_capacity * 2;
    uint64_t* keys = (uint64_t*)pal_alloc_zeroed(cap * sizeof(uint64_t));
    uint32_t* entries = (uint32_t*)pal_alloc(cap * sizeof(uint32_t));
    if (keys == NULL || entries == NULL) {
        if (keys) pal_free(keys);
        if (entries) pal_free(entries);
        return 0;
    }
    for (size_t i = 0; i < reg->type_index_capacity; i++) {
        uint64_t k = reg->type_index_keys[i];
        if (k == 0) continue;
        size_t h = (size_t)k & (cap - 1);
        while (keys[h] != 0) h = (h + 1) & (cap - 1);
        keys[h] = k;
        entries[h] = reg->type_index_entries[i];
    }
    if (reg->type_index_keys) pal_free(reg->type_index_keys);
    if (reg->type_index_entries) pal_free(reg->type_index_entries);
    reg->type_index_keys = keys;
    reg->type_index_entries = entries;
    reg->type_index_capacity = cap;
    return 1;
}

/* Adds (key, entry). Out of memory, the entry is not indexed: a lookup then misses it, as a
 * type the table lacks -- a second slot for it, never a wrong one. */
static void dl_index_put(kqvm_dynlib_registry_t* reg, uint64_t key, size_t entry) {
    if ((reg->type_index_count + 1) * 2 > reg->type_index_capacity && !dl_index_grow(reg)) {
        return;
    }
    size_t mask = reg->type_index_capacity - 1;
    size_t h = (size_t)key & mask;
    while (reg->type_index_keys[h] != 0) h = (h + 1) & mask;
    reg->type_index_keys[h] = key;
    reg->type_index_entries[h] = (uint32_t)entry;
    reg->type_index_count++;
}

/* Indexes the program table's entries [lo, hi): by name, and by shape. */
static void dl_index_range(kqvm_dynlib_registry_t* reg, size_t lo, size_t hi) {
    const kqvm_rtti_table_t* p = reg->program_rtti;
    if (p == NULL) return;
    for (size_t i = lo; i < hi && i < p->capacity; i++) {
        const kqvm_type_desc_t* d = &p->entries[i];
        if (d->kind == KQVM_TDK_NONE) continue;
        const char* n = kqvm_rtti_string(p, d->name_idx);
        if (n != NULL) dl_index_put(reg, dl_name_key(n), i);
        uint64_t shape = dl_shape_key(d);
        if (shape != 0) dl_index_put(reg, shape, i);
    }
}

/* The next entry of `key` from slot `*at` on (start at `*at` = (size_t)-1), or (size_t)-1. */
static size_t dl_index_next(const kqvm_dynlib_registry_t* reg, uint64_t key, size_t* at) {
    if (reg->type_index_capacity == 0) return (size_t)-1;
    size_t mask = reg->type_index_capacity - 1;
    size_t h = *at == (size_t)-1 ? ((size_t)key & mask) : ((*at + 1) & mask);
    while (reg->type_index_keys[h] != 0) {
        if (reg->type_index_keys[h] == key) {
            *at = h;
            return reg->type_index_entries[h];
        }
        h = (h + 1) & mask;
    }
    return (size_t)-1;
}

/* The search for an entry a library may share: the lowest live one, else the lowest retired one
 * of the same identity (an unloaded library's), which the import then takes up again
 * (dl_take_up_retired) rather than making a new slot each time a library is loaded after
 * another one's unload. */
#define DL_BEST_DECL() size_t best = (size_t)-1, best_retired = (size_t)-1, at = (size_t)-1, i
#define DL_PREFER_LIVE(d, i) do {                                                    \
        if (!(d)->retired) { if ((i) < best) best = (i); }                           \
        else if ((i) < best_retired) best_retired = (i);                             \
    } while (0)
#define DL_FOUND() (best != (size_t)-1 ? (kqvm_type_id_t)(best + KQVM_USER_TYPE_ID_START) :              \
                    best_retired != (size_t)-1 ? (kqvm_type_id_t)(best_retired + KQVM_USER_TYPE_ID_START) : 0)

/* The program's OWN type named `name` (not one imported from a library),
 * of kind `kind` (KQVM_TDK_NONE = any), or 0. */
static kqvm_type_id_t dl_program_type_named(const kqvm_dynlib_registry_t* reg, const char* name, int kind) {
    const kqvm_rtti_table_t* p = reg->program_rtti;
    size_t best = (size_t)-1, at = (size_t)-1, i;
    while ((i = dl_index_next(reg, dl_name_key(name), &at)) != (size_t)-1) {
        if (i >= reg->program_type_limit || i >= best) continue;
        const kqvm_type_desc_t* d = &p->entries[i];
        if (d->kind == KQVM_TDK_NONE || (kind != KQVM_TDK_NONE && (int)d->kind != kind)) continue;
        const char* n = d->name_idx < p->string_count ? p->strings[d->name_idx] : NULL;
        if (n != NULL && strcmp(n, name) == 0) best = i;
    }
    return best == (size_t)-1 ? 0 : (kqvm_type_id_t)(best + KQVM_USER_TYPE_ID_START);
}

/* A type named `name` that a loaded library brought into the program's
 * table (one of its own, not one it mapped onto another's), or 0. */
/* A type named `name` that a loaded library created (its own slot in the program's table), of
 * the kind `kind` (-1: any); 0 when there is none. */
static kqvm_type_id_t dl_loaded_type_named_kind(const kqvm_dynlib_registry_t* reg, const char* name, int kind) {
    /* A slot a library created: past the program's own types; a live one first, else a retired
     * one (an unloaded library's). */
    const kqvm_rtti_table_t* p = reg->program_rtti;
    if (p == NULL) return 0;
    DL_BEST_DECL();
    while ((i = dl_index_next(reg, dl_name_key(name), &at)) != (size_t)-1) {
        if (i < reg->program_type_limit || i >= reg->type_next) continue;
        const kqvm_type_desc_t* d = &p->entries[i];
        if (d->kind == KQVM_TDK_NONE || (kind >= 0 && (int)d->kind != kind)) continue;
        const char* n = kqvm_rtti_string(p, d->name_idx);
        if (n != NULL && strcmp(n, name) == 0) DL_PREFER_LIVE(d, i);
    }
    return DL_FOUND();
}

static kqvm_type_id_t dl_loaded_type_named(const kqvm_dynlib_registry_t* reg, const char* name) {
    return dl_loaded_type_named_kind(reg, name, -1);
}

/* Whether `name` is a type `lib` declares, for a library without the block `OWNT` (written
 * before it, or by hand): a type of one of the modules its metadata lists (`module_data`), or an
 * instance of a generic with one of them among its arguments; a library without that list is
 * judged by its file's name (`repl_3.kqd`: module `repl_3`). */
static int dl_own_type_name(const kqvm_dynlib_t* lib, const char* name) {
    if (lib->meta.module_count > 0) {
        return kqvm_meta_names_own_type(&lib->meta, name);
    }
    const char* file = lib->path != NULL ? kqvm_meta_base_name(lib->path) : NULL;
    if (file == NULL) {
        return 1;                       /* unknown: as before, a slot of its own */
    }
    size_t n = strlen(file);
    if (n > 4 && kqvm_names_is_dynamic_ext(file + n - 4)) {
        n -= 4;
    }
    for (size_t k = 0; k < n; k++) {
        char c = file[k] == '.' ? '_' : file[k];
        if (name[k] != c) {
            return 0;
        }
    }
    return name[n] == '_';
}

/* Whether the library's type `i` (its id `i + KQVM_USER_TYPE_ID_START`, named `name`) is one `lib`
 * declares: listed by its block `OWNT` (doc/format/rtti.md section 9 bis), which the linker writes
 * from what it links; judged by the metadata or the file's name for a library without it. Such a
 * type gets entries of its own at each load, never joined by name with another load's: two
 * versions of one module loaded together are two sets of types. Any other type is one it imports,
 * joined by name. */
static int dl_owns(const kqvm_dynlib_t* lib, size_t i, const char* name) {
    const struct kqvm_program* p = lib->prog;
    if (p != NULL && p->has_owned) {
        kqvm_type_id_t id = (kqvm_type_id_t)(i + KQVM_USER_TYPE_ID_START);
        uint32_t lo = 0, hi = p->owned_count;
        while (lo < hi) {
            uint32_t mid = lo + (hi - lo) / 2;
            if (p->owned[mid] == id) {
                return 1;
            }
            if (p->owned[mid] < id) lo = mid + 1; else hi = mid;
        }
        return 0;
    }
    return name != NULL && dl_own_type_name(lib, name);
}

/* The program id of the library's type id `id`: a primitive as it is, one of the library's types
 * once mapped, else 0. */
static kqvm_type_id_t dl_mapped_id(const kqvm_dynlib_t* lib, kqvm_type_id_t id) {
    if (id < KQVM_USER_TYPE_ID_START) {
        return id;
    }
    size_t idx = (size_t)id - KQVM_USER_TYPE_ID_START;
    return idx < lib->type_map_count ? lib->type_map[idx] : 0;
}

/* A type of the program's table (its own, or one a loaded library brought) of kind `kind`
 * (an array or a pointer), element `element` (a program id) and fixed size `fixed`, or 0.
 * Their names are positions (`array#2`), not identities: two libraries' `array<string>` are
 * one type. */
static kqvm_type_id_t dl_table_type_like(const kqvm_dynlib_registry_t* reg, int kind, kqvm_type_id_t element, uint32_t fixed) {
    const kqvm_rtti_table_t* p = reg->program_rtti;
    DL_BEST_DECL();
    uint64_t key = dl_shape_key_of(kind, element, fixed);
    while ((i = dl_index_next(reg, key, &at)) != (size_t)-1) {
        if (i >= reg->type_next || i >= p->capacity) continue;
        const kqvm_type_desc_t* d = &p->entries[i];
        if ((int)d->kind == kind && d->element_type_id == element && d->fixed_size == fixed) DL_PREFER_LIVE(d, i);
    }
    return DL_FOUND();
}

/* A tuple of the program's table with the fields of the library's tuple `d` (their types
 * mapped): a tuple is structural, `tuple<int32, int32>` the same type whichever library names
 * it (`tuple#2`, `map#1_map_def`). 0 when there is none, or a field is not mapped yet. */
static kqvm_type_id_t dl_table_tuple_like(const kqvm_dynlib_registry_t* reg, const kqvm_dynlib_t* lib,
                                         const kqvm_type_desc_t* d) {
    if (d->field_count == 0) {
        return 0;
    }
    for (uint32_t k = 0; k < d->field_count; k++) {
        if (dl_mapped_id(lib, d->fields[k].type_id) == 0) {
            return 0;
        }
    }
    const kqvm_rtti_table_t* p = reg->program_rtti;
    uint64_t key = dl_fields_key(KQVM_TDK_TUPLE, d->field_count);
    for (uint32_t f = 0; f < d->field_count; f++) key = dl_mix(key, dl_mapped_id(lib, d->fields[f].type_id));
    key = dl_key(key);
    DL_BEST_DECL();
    while ((i = dl_index_next(reg, key, &at)) != (size_t)-1) {
        if (i >= reg->type_next || i >= p->capacity) continue;
        const kqvm_type_desc_t* t = &p->entries[i];
        if (t->kind != KQVM_TDK_TUPLE || t->field_count != d->field_count) continue;
        uint32_t f = 0;
        while (f < d->field_count && t->fields[f].type_id == dl_mapped_id(lib, d->fields[f].type_id)) f++;
        if (f == d->field_count) DL_PREFER_LIVE(t, i);
    }
    return DL_FOUND();
}

/* A variant of the program's table with the same arms as the library's `d`: the same count, and
 * each arm the same tag and the same type (a program id). A variant is named by its position
 * (`variant#1`), not by an identity: two libraries' `variant<int16, bool>` are one type. */
static kqvm_type_id_t dl_table_variant_like(const kqvm_dynlib_registry_t* reg, const kqvm_dynlib_t* lib,
                                           const kqvm_type_desc_t* d) {
    if (d->variant_arm_count == 0) {
        return 0;
    }
    for (uint32_t k = 0; k < d->variant_arm_count; k++) {
        if (dl_mapped_id(lib, d->variant_arms[k].type_id) == 0) {
            return 0;
        }
    }
    const kqvm_rtti_table_t* p = reg->program_rtti;
    uint64_t key = dl_fields_key(KQVM_TDK_VARIANT, d->variant_arm_count);
    for (uint32_t a = 0; a < d->variant_arm_count; a++) {
        key = dl_mix(dl_mix(key, d->variant_arms[a].tag_value), dl_mapped_id(lib, d->variant_arms[a].type_id));
    }
    key = dl_key(key);
    DL_BEST_DECL();
    while ((i = dl_index_next(reg, key, &at)) != (size_t)-1) {
        if (i >= reg->type_next || i >= p->capacity) continue;
        const kqvm_type_desc_t* t = &p->entries[i];
        if (t->kind != KQVM_TDK_VARIANT || t->variant_arm_count != d->variant_arm_count) continue;
        uint32_t a = 0;
        while (a < d->variant_arm_count && t->variant_arms[a].tag_value == d->variant_arms[a].tag_value &&
               t->variant_arms[a].type_id == dl_mapped_id(lib, d->variant_arms[a].type_id)) {
            a++;
        }
        if (a == d->variant_arm_count) DL_PREFER_LIVE(t, i);
    }
    return DL_FOUND();
}

/* Whether `name` is a position (`array#2`, `variant#1`: digits after the `#`) rather than an
 * identity (`la_struct#P`, the anonymous struct of `typedef P` in module `la`). */
static int dl_positional_name(const char* name) {
    const char* h = name != NULL ? strchr(name, '#') : NULL;
    if (h == NULL) {
        return 0;
    }
    for (h++; *h != '\0'; h++) {
        if (*h < '0' || *h > '9') {
            return 0;
        }
    }
    return 1;
}

/* The program's type named `name`, any kind, 0 when none. */
static kqvm_type_id_t dl_table_type_named(const kqvm_dynlib_registry_t* reg, const char* name) {
    const kqvm_rtti_table_t* p = reg->program_rtti;
    DL_BEST_DECL();
    while ((i = dl_index_next(reg, dl_name_key(name), &at)) != (size_t)-1) {
        if (i >= reg->type_next || i >= p->capacity) continue;
        const kqvm_type_desc_t* t = &p->entries[i];
        if (t->kind == KQVM_TDK_NONE) continue;
        const char* n = kqvm_rtti_string(p, t->name_idx);
        if (n != NULL && strcmp(n, name) == 0) DL_PREFER_LIVE(t, i);
    }
    return DL_FOUND();
}

/* A map type of the program's table like the library's synthetic `map#N` (`d`, an alias of
 * the map pointer): the same base, and its companion `<name>_map_def` (the tuple of its key and
 * value types) the same tuple as `map#N_map_def`'s, so map<string, int32> never meets
 * map<int32, string>. 0 when there is none. */
static kqvm_type_id_t dl_table_map_alias_like(const kqvm_dynlib_registry_t* reg, const kqvm_dynlib_t* lib,
                                             const kqvm_type_desc_t* d, const char* name) {
    if (d->parent_count != 1 || dl_mapped_id(lib, d->parent_type_ids[0]) == 0) {
        return 0;
    }
    char companion[256];
    if (snprintf(companion, sizeof companion, "%s_map_def", name) >= (int)sizeof companion) {
        return 0;
    }
    kqvm_type_id_t def = 0;
    for (size_t j = 0; j < lib->type_map_count; j++) {
        const char* n = dl_lib_string(lib, lib->rtti.entries[j].name_idx);
        if (n != NULL && strcmp(n, companion) == 0) {
            def = lib->type_map[j];
            break;
        }
    }
    if (def == 0) {
        return 0;
    }
    kqvm_type_id_t base = dl_mapped_id(lib, d->parent_type_ids[0]);
    const kqvm_rtti_table_t* p = reg->program_rtti;
    DL_BEST_DECL();
    while ((i = dl_index_next(reg, dl_shape_key_of(KQVM_TDK_TYPEDEF, base, 0), &at)) != (size_t)-1) {
        if (i >= reg->type_next || i >= p->capacity) continue;
        const kqvm_type_desc_t* t = &p->entries[i];
        if (t->kind != KQVM_TDK_TYPEDEF || t->parent_count != 1 || t->parent_type_ids[0] != base) {
            continue;
        }
        const char* tn = kqvm_rtti_string(p, t->name_idx);
        if (tn == NULL || !dl_synthetic_name(tn) ||
            snprintf(companion, sizeof companion, "%s_map_def", tn) >= (int)sizeof companion) {
            continue;
        }
        if (dl_table_type_named(reg, companion) == def) {
            DL_PREFER_LIVE(t, i);
        }
    }
    return DL_FOUND();
}

/* Whether the library's entry `i` is an `external` placeholder: a type it
 * names but does not define. */
static int dl_named_placeholder(const kqvm_dynlib_t* lib, size_t i) {
    const kqvm_type_desc_t* d = &lib->rtti.entries[i];
    if (d->kind != KQVM_TDK_NONE || d->name_idx == 0) {
        return 0;
    }
    return !dl_synthetic_name(dl_lib_string(lib, d->name_idx));
}

static kqvm_type_id_t dl_map_type(const kqvm_dynlib_t* lib, kqvm_type_id_t id) {
    if (id < KQVM_USER_TYPE_ID_START) {
        return id;
    }
    size_t i = (size_t)id - KQVM_USER_TYPE_ID_START;
    if (i < lib->type_map_count && lib->type_map[i] != 0) {
        return lib->type_map[i];
    }
    return id;
}

/* A library string index as a program-table string index: the program's
 * own index for an identical string (so method names compare equal across
 * a program class and a library subclass), else the library's range. */
static uint32_t dl_map_name(const kqvm_dynlib_registry_t* reg, const kqvm_dynlib_t* lib, uint32_t idx) {
    const char* str = dl_lib_string(lib, idx);
    if (str == NULL) {
        return idx;
    }
    uint32_t own = kqvm_rtti_find_string(reg->program_rtti, str);
    return own != UINT32_MAX ? own : lib->string_base + idx;
}

static void dl_free_desc_arrays(kqvm_type_desc_t* d) {
    if (d->parent_type_ids) pal_free(d->parent_type_ids);
    if (d->fields) pal_free(d->fields);
    if (d->methods) pal_free(d->methods);
    if (d->variant_arms) pal_free(d->variant_arms);
    if (d->enum_members) pal_free(d->enum_members);
    memset(d, 0, sizeof(*d));
}

static int dl_copy_desc(const kqvm_dynlib_registry_t* reg, const kqvm_dynlib_t* lib, const kqvm_type_desc_t* src,
                        kqvm_type_desc_t* dst) {
    memset(dst, 0, sizeof(*dst));
    dst->kind = src->kind;
    dst->is_actor = src->is_actor;
    dst->is_interface = src->is_interface;
    /* a stream's type stays one: a call whose result it is opens a stream, held until its first
     * read (kqvm_vm_call_gives_stream) -- a plain future here, a method of the library's class
     * started when its stream was opened */
    dst->is_stream = src->is_stream;
    /* a `#flags` enum stays one: RTTI reports its own kind, FLAGS_ENUM */
    dst->is_flags = src->is_flags;
    dst->exclusive = src->exclusive;
    {
        const char* own = dl_lib_string(lib, src->name_idx);
        dst->owner_load = own != NULL && dl_owns(lib, (size_t)(src - lib->rtti.entries), own) ? lib->id : 0u;
    }
    dst->name_idx = dl_map_name(reg, lib, src->name_idx);
    /* the name the source writes, for display: the library's string, as its own name's */
    dst->written_idx = src->written_idx != 0 ? dl_map_name(reg, lib, src->written_idx) : 0u;
    dst->element_type_id = dl_map_type(lib, src->element_type_id);
    dst->fixed_size = src->fixed_size;
    if (src->parent_count > 0) {
        dst->parent_type_ids = (kqvm_type_id_t*)pal_alloc(sizeof(kqvm_type_id_t) * src->parent_count);
        if (dst->parent_type_ids == NULL) return 0;
        for (uint32_t k = 0; k < src->parent_count; k++) {
            dst->parent_type_ids[k] = dl_map_type(lib, src->parent_type_ids[k]);
        }
        dst->parent_count = src->parent_count;
    }
    if (src->field_count > 0) {
        dst->fields = (kqvm_field_desc_t*)pal_alloc(sizeof(kqvm_field_desc_t) * src->field_count);
        if (dst->fields == NULL) return 0;
        for (uint32_t k = 0; k < src->field_count; k++) {
            dst->fields[k] = src->fields[k];
            dst->fields[k].type_id = dl_map_type(lib, src->fields[k].type_id);
            dst->fields[k].name_idx = dl_map_name(reg, lib, src->fields[k].name_idx);
        }
        dst->field_count = src->field_count;
    }
    if (src->method_count > 0) {
        dst->methods = (kqvm_method_desc_t*)pal_alloc(sizeof(kqvm_method_desc_t) * src->method_count);
        if (dst->methods == NULL) return 0;
        for (uint32_t k = 0; k < src->method_count; k++) {
            dst->methods[k] = src->methods[k];
            dst->methods[k].signature_type_id = dl_map_type(lib, src->methods[k].signature_type_id);
            dst->methods[k].name_idx = dl_map_name(reg, lib, src->methods[k].name_idx);
        }
        dst->method_count = src->method_count;
    }
    if (src->variant_arm_count > 0) {
        dst->variant_arms = (kqvm_variant_arm_t*)pal_alloc(sizeof(kqvm_variant_arm_t) * src->variant_arm_count);
        if (dst->variant_arms == NULL) return 0;
        for (uint32_t k = 0; k < src->variant_arm_count; k++) {
            dst->variant_arms[k] = src->variant_arms[k];
            dst->variant_arms[k].type_id = dl_map_type(lib, src->variant_arms[k].type_id);
            /* the library's ids: resolved in the program's table */
            dst->variant_arms[k].boxed_pointer = 0;
            dst->variant_arms[k].boxed_type = 0;
            dst->variant_arms[k].boxed_size = 0;
        }
        dst->variant_arm_count = src->variant_arm_count;
    }
    /* an enum's members: what `serialize` writes and reads a value of it by, and folds into
     * its schema */
    if (src->enum_member_count > 0) {
        dst->enum_members = (kqvm_enum_member_t*)pal_alloc(sizeof(kqvm_enum_member_t) * src->enum_member_count);
        if (dst->enum_members == NULL) return 0;
        for (uint32_t k = 0; k < src->enum_member_count; k++) {
            dst->enum_members[k].value = src->enum_members[k].value;
            dst->enum_members[k].name_idx = dl_map_name(reg, lib, src->enum_members[k].name_idx);
        }
        dst->enum_member_count = src->enum_member_count;
    }
    return 1;
}

/* Marks the types a library's import brought as retired (unload), or
 * clears the mark (a reload of the same file). */
static void dl_retire_types(kqvm_dynlib_registry_t* reg, const kqvm_dynlib_t* lib, uint8_t retired) {
    if (reg->program_rtti == NULL) {
        return;
    }
    for (size_t i = lib->type_lo; i < lib->type_hi; i++) {
        reg->program_rtti->entries[i].retired = retired;
    }
}

/* Whether the program id `id` names an entry of the libraries' part of the table outside `lib`'s
 * own range: one an earlier library made, which `lib` shares, or took up again once retired. */
static int dl_taken_entry(const kqvm_dynlib_registry_t* reg, const kqvm_dynlib_t* lib, kqvm_type_id_t id, size_t* g) {
    if (id == 0) return 0;
    *g = (size_t)id - KQVM_USER_TYPE_ID_START;
    return *g >= reg->program_type_limit && *g < reg->type_next && (*g < lib->type_lo || *g >= lib->type_hi);
}

/* A retired entry the import maps to is in use again: never a second slot for a type an
 * unloaded library brought (a type of the standard library, a function type, an array). */
static void dl_take_up_retired(kqvm_dynlib_registry_t* reg, const kqvm_dynlib_t* lib) {
    size_t g;
    for (size_t i = 0; i < lib->type_map_count; i++) {
        if (dl_taken_entry(reg, lib, lib->type_map[i], &g)) reg->program_rtti->entries[g].retired = 0;
    }
}

/* What `lib` stops using -- unloaded, or its load failed: the entries it took from other
 * libraries retired, but for the ones a loaded library still maps (its own range, when it is
 * unloaded, retired by the caller first). */
static void dl_retire_taken(kqvm_dynlib_registry_t* reg, const kqvm_dynlib_t* lib) {
    size_t g;
    for (size_t i = 0; i < lib->type_map_count; i++) {
        if (dl_taken_entry(reg, lib, lib->type_map[i], &g)) reg->program_rtti->entries[g].retired = 1;
    }
    for (size_t l = 0; l < reg->lib_count; l++) {
        const kqvm_dynlib_t* other = reg->libs[l];
        if (other == lib) continue;
        for (size_t i = 0; i < other->type_map_count; i++) {
            g = other->type_map[i] != 0 ? (size_t)other->type_map[i] - KQVM_USER_TYPE_ID_START : 0;
            if (other->type_map[i] != 0 && g >= reg->program_type_limit && g < reg->type_next) {
                reg->program_rtti->entries[g].retired = 0;
            }
        }
    }
}

/* Undoes the import of a load that failed afterwards: a typeset created by
 * this very load is dropped with its entries; a reused one is retired again. */
static void dl_release_types(kqvm_dynlib_registry_t* reg, kqvm_dynlib_t* lib, int created) {
    if (reg->program_rtti == NULL) {
        return;
    }
    dl_retire_taken(reg, lib);
    if (lib->type_hi <= lib->type_lo) {
        return;
    }
    if (!created) {
        dl_retire_types(reg, lib, 1);
        return;
    }
    if (reg->type_next == lib->type_hi) {
        for (size_t i = lib->type_lo; i < lib->type_hi; i++) {
            dl_free_desc_arrays(&reg->program_rtti->entries[i]);
        }
        reg->type_next = lib->type_lo;
    } else {
        /* a range taken from the freed ones (dl_reclaim_types): emptied, and given back */
        dl_empty_entries(reg, lib->type_lo, lib->type_hi);
        (void)dl_free_types_add(reg, lib->type_lo, lib->type_hi - lib->type_lo);
    }
    size_t facts = KQVM_RTTI_FACTS(reg->program_rtti);
    if (facts > lib->type_lo && facts <= lib->type_hi) {
        KQVM_RTTI_FACTS_SET(reg->program_rtti, lib->type_lo);
    }
    kqvm_dynlib_typeset_t* t = dl_typeset_for(reg, lib->path);
    if (t != NULL) {
        kqvm_dynlib_typeset_t gone = *t;
        if (reg->string_next == t->string_base + t->string_count) {
            reg->string_next = t->string_base;
        }
        *t = reg->typesets[--reg->typeset_count];
        /* its strings are freed once a view without them is published; out of memory, they stay */
        if (dl_publish_strings(reg)) {
            for (uint32_t i = 0; i < gone.string_count; i++) pal_free(gone.strings[i]);
            pal_free(gone.strings);
        }
        pal_free(gone.path);
    }
    lib->type_lo = lib->type_hi = 0;
}

static int dl_new_typeset(kqvm_dynlib_registry_t* reg, const kqvm_dynlib_t* lib) {
    if (reg->typeset_count == reg->typeset_capacity) {
        size_t cap = reg->typeset_capacity == 0 ? 4 : reg->typeset_capacity * 2;
        kqvm_dynlib_typeset_t* grown = (kqvm_dynlib_typeset_t*)pal_alloc(sizeof(kqvm_dynlib_typeset_t) * cap);
        if (grown == NULL) return 0;
        if (reg->typeset_count > 0) memcpy(grown, reg->typesets, sizeof(kqvm_dynlib_typeset_t) * reg->typeset_count);
        if (reg->typesets) pal_free(reg->typesets);
        reg->typesets = grown;
        reg->typeset_capacity = cap;
    }
    kqvm_dynlib_typeset_t* t = &reg->typesets[reg->typeset_count];
    memset(t, 0, sizeof(*t));
    t->path = dl_strdup(lib->path);
    t->lo = lib->type_lo;
    t->hi = lib->type_hi;
    t->string_base = lib->string_base;
    t->string_count = lib->rtti.string_count;
    t->strings = (char**)pal_alloc(sizeof(char*) * (t->string_count > 0 ? t->string_count : 1));
    if (t->path == NULL || t->strings == NULL) {
        if (t->path) pal_free(t->path);
        if (t->strings) pal_free(t->strings);
        return 0;
    }
    for (uint32_t i = 0; i < t->string_count; i++) {
        const char* src = lib->rtti.strings[i] != NULL ? lib->rtti.strings[i] : "";
        t->strings[i] = dl_strdup(src);
    }
    reg->typeset_count++;
    if (!dl_publish_strings(reg)) {
        reg->typeset_count--;
        for (uint32_t i = 0; i < t->string_count; i++) pal_free(t->strings[i]);
        pal_free(t->strings);
        pal_free(t->path);
        return 0;
    }
    return 1;
}

/* ---- The reclaim of an unloaded library's type entries (doc/vm/dev/17) -----------------------
 *
 * An unloaded library's own range stays described while a value of one of its types may live.
 * The census of the frozen region's release cycles (rtti.h, kqvm_rtti_census_note) says when none
 * does: a range retired before a cycle that ended, whose entries that cycle did not reach, that
 * nothing in transit holds and that no load took up again, is freed -- unless an entry that stays
 * names one of its types (a parent, a field, an element, a case, a signature: the closure below).
 * Its entries are emptied (kind NONE, skipped by every search), their generation moved on (a
 * TypeInfo kept from before is refused), and its range is taken by a later load. Its strings stay:
 * a program type's written name may be one of them. */

/* Whether `census` (an epoch's low 32 bits) is of the cycle `done` or a later one. */
static int dl_census_since(uint32_t census, uint64_t done) {
    return census != 0 && (int32_t)(census - (uint32_t)done) >= 0;
}

/* The pending ranges a reclaim weighs: typeset index, sorted by `lo`. */
typedef struct dl_pending {
    size_t set;
    size_t lo, hi;
    int keep;
} dl_pending_t;

static int dl_pending_cmp(const void* a, const void* b) {
    const dl_pending_t* x = (const dl_pending_t*)a;
    const dl_pending_t* y = (const dl_pending_t*)b;
    return x->lo < y->lo ? -1 : x->lo > y->lo ? 1 : 0;
}

/* The pending range holding the entry of `id`, or NULL. */
static dl_pending_t* dl_pending_of(dl_pending_t* p, size_t n, kqvm_type_id_t id) {
    if (id < KQVM_USER_TYPE_ID_START) {
        return NULL;
    }
    size_t e = (size_t)id - KQVM_USER_TYPE_ID_START;
    size_t lo = 0, hi = n;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (e < p[mid].lo) {
            hi = mid;
        } else if (e >= p[mid].hi) {
            lo = mid + 1;
        } else {
            return &p[mid];
        }
    }
    return NULL;
}

/* Keeps the pending range of `id`; 1 when it was not kept yet. */
static int dl_keep_id(dl_pending_t* p, size_t n, kqvm_type_id_t id) {
    dl_pending_t* r = dl_pending_of(p, n, id);
    if (r == NULL || r->keep) {
        return 0;
    }
    r->keep = 1;
    return 1;
}

/* Keeps the pending ranges of every type the descriptor `d` names; 1 when one more was kept. */
static int dl_keep_named(dl_pending_t* p, size_t n, const kqvm_type_desc_t* d) {
    int more = 0;
    if (d->kind == KQVM_TDK_NONE) {
        return 0;
    }
    more |= dl_keep_id(p, n, d->element_type_id);
    for (uint32_t k = 0; k < d->parent_count && d->parent_type_ids != NULL; k++) {
        more |= dl_keep_id(p, n, d->parent_type_ids[k]);
    }
    for (uint32_t k = 0; k < d->field_count && d->fields != NULL; k++) {
        more |= dl_keep_id(p, n, d->fields[k].type_id);
    }
    for (uint32_t k = 0; k < d->method_count && d->methods != NULL; k++) {
        more |= dl_keep_id(p, n, d->methods[k].signature_type_id);
    }
    for (uint32_t k = 0; k < d->variant_arm_count && d->variant_arms != NULL; k++) {
        more |= dl_keep_id(p, n, d->variant_arms[k].type_id);
        more |= dl_keep_id(p, n, d->variant_arms[k].boxed_pointer);
        more |= dl_keep_id(p, n, d->variant_arms[k].boxed_type);
    }
    return more;
}

/* A freed range, `count` entries from `lo`, for later loads: sorted, coalesced. 0 out of memory
 * (the range is then lost to this process, never handed out twice). */
static int dl_free_types_add(kqvm_dynlib_registry_t* reg, size_t lo, size_t count) {
    if (reg->free_type_count == reg->free_type_capacity) {
        size_t cap = reg->free_type_capacity == 0 ? 16 : reg->free_type_capacity * 2;
        kqvm_dynlib_range_t* grown = (kqvm_dynlib_range_t*)pal_alloc(sizeof(kqvm_dynlib_range_t) * cap);
        if (grown == NULL) {
            return 0;
        }
        if (reg->free_type_count > 0) {
            memcpy(grown, reg->free_types, sizeof(kqvm_dynlib_range_t) * reg->free_type_count);
        }
        if (reg->free_types) pal_free(reg->free_types);
        reg->free_types = grown;
        reg->free_type_capacity = cap;
    }
    size_t i = 0;
    while (i < reg->free_type_count && reg->free_types[i].addr < lo) {
        i++;
    }
    memmove(&reg->free_types[i + 1], &reg->free_types[i], sizeof(kqvm_dynlib_range_t) * (reg->free_type_count - i));
    reg->free_types[i].addr = lo;
    reg->free_types[i].size = count;
    reg->free_type_count++;
    if (i + 1 < reg->free_type_count && reg->free_types[i].addr + reg->free_types[i].size == reg->free_types[i + 1].addr) {
        reg->free_types[i].size += reg->free_types[i + 1].size;
        memmove(&reg->free_types[i + 1], &reg->free_types[i + 2],
                sizeof(kqvm_dynlib_range_t) * (reg->free_type_count - i - 2));
        reg->free_type_count--;
    }
    if (i > 0 && reg->free_types[i - 1].addr + reg->free_types[i - 1].size == reg->free_types[i].addr) {
        reg->free_types[i - 1].size += reg->free_types[i].size;
        memmove(&reg->free_types[i], &reg->free_types[i + 1],
                sizeof(kqvm_dynlib_range_t) * (reg->free_type_count - i - 1));
        reg->free_type_count--;
    }
    return 1;
}

/* `count` entries from a freed range (first fit): the first entry's index, or SIZE_MAX. */
static size_t dl_free_types_take(kqvm_dynlib_registry_t* reg, size_t count) {
    for (size_t i = 0; i < reg->free_type_count; i++) {
        if (reg->free_types[i].size >= count) {
            size_t lo = (size_t)reg->free_types[i].addr;
            reg->free_types[i].addr += count;
            reg->free_types[i].size -= count;
            if (reg->free_types[i].size == 0) {
                memmove(&reg->free_types[i], &reg->free_types[i + 1],
                        sizeof(kqvm_dynlib_range_t) * (reg->free_type_count - i - 1));
                reg->free_type_count--;
            }
            return lo;
        }
    }
    return SIZE_MAX;
}

/* Empties the entries [lo, hi): kind NONE, still retired (every search skips them), their
 * generation moved on; the function signatures they own dropped. */
static void dl_empty_entries(kqvm_dynlib_registry_t* reg, size_t lo, size_t hi) {
    kqvm_rtti_table_t* p = reg->program_rtti;
    for (size_t i = lo; i < hi; i++) {
        uint32_t generation = p->entries[i].generation + 1;
        dl_free_desc_arrays(&p->entries[i]);
        memset(&p->entries[i], 0, sizeof(p->entries[i]));
        p->entries[i].retired = 1;
        p->entries[i].generation = generation;
    }
    uint32_t kept = 0;
    for (uint32_t k = 0; k < p->fsig_count; k++) {
        size_t owner = p->fsigs[k].owner >= KQVM_USER_TYPE_ID_START ? (size_t)p->fsigs[k].owner - KQVM_USER_TYPE_ID_START : SIZE_MAX;
        if (owner >= lo && owner < hi) {
            continue;
        }
        p->fsigs[kept++] = p->fsigs[k];
    }
    p->fsig_count = kept;
}

int kqvm_dynlib_reclaim_types(kqvm_dynlib_registry_t* reg) {
    kqvm_rtti_table_t* p = reg->program_rtti;
    uint64_t done = kqvm_frozen_census_done(kqvm_frozen_process_region());
    if (p == NULL || done == 0 || done == reg->reclaimed_at) {
        return 0;
    }
    reg->reclaimed_at = done;
    size_t n = 0;
    for (size_t i = 0; i < reg->typeset_count; i++) {
        const kqvm_dynlib_typeset_t* t = &reg->typesets[i];
        n += t->retired_epoch != 0 && t->retired_epoch < done && t->hi > t->lo;
    }
    if (n == 0) {
        return 0;
    }
    dl_pending_t* pend = (dl_pending_t*)pal_alloc(sizeof(dl_pending_t) * n);
    if (pend == NULL) {
        return 0;
    }
    size_t m = 0;
    for (size_t i = 0; i < reg->typeset_count; i++) {
        const kqvm_dynlib_typeset_t* t = &reg->typesets[i];
        if (t->retired_epoch != 0 && t->retired_epoch < done && t->hi > t->lo) {
            pend[m].set = i;
            pend[m].lo = t->lo;
            pend[m].hi = t->hi;
            pend[m].keep = 0;
            m++;
        }
    }
    qsort(pend, n, sizeof(dl_pending_t), dl_pending_cmp);
    /* kept: an entry taken up again by a load, reached in the cycle, or held in transit */
    for (size_t k = 0; k < n; k++) {
        for (size_t e = pend[k].lo; e < pend[k].hi && !pend[k].keep; e++) {
            const kqvm_type_desc_t* d = &p->entries[e];
#if defined(_MSC_VER)
            uint32_t census = *(volatile const uint32_t*)&d->census;
            uint32_t held = *(volatile const uint32_t*)&d->held;
#else
            uint32_t census = __atomic_load_n(&d->census, __ATOMIC_RELAXED);
            uint32_t held = __atomic_load_n(&d->held, __ATOMIC_SEQ_CST);
#endif
            if (!d->retired || held != 0 || dl_census_since(census, done)) {
                pend[k].keep = 1;
            }
        }
    }
    /* and every range an entry that stays names: the other libraries' entries, then the kept
     * ranges' own, until nothing more is kept; a function signature of an owner that stays */
    for (size_t e = reg->program_type_limit; e < reg->type_next; e++) {
        if (dl_pending_of(pend, n, (kqvm_type_id_t)(e + KQVM_USER_TYPE_ID_START)) == NULL) {
            (void)dl_keep_named(pend, n, &p->entries[e]);
        }
    }
    int more = 1;
    while (more) {
        more = 0;
        for (size_t k = 0; k < n; k++) {
            if (pend[k].keep == 1) {
                pend[k].keep = 2;   /* its entries' names walked */
                for (size_t e = pend[k].lo; e < pend[k].hi; e++) {
                    more |= dl_keep_named(pend, n, &p->entries[e]);
                }
                more = 1;
            }
        }
        for (uint32_t f = 0; f < p->fsig_count; f++) {
            dl_pending_t* owner = dl_pending_of(pend, n, p->fsigs[f].owner);
            if (owner == NULL || owner->keep) {
                more |= dl_keep_id(pend, n, p->fsigs[f].function_type);
            }
        }
    }
    int freed = 0;
    for (size_t k = 0; k < n; k++) {
        if (pend[k].keep) {
            continue;
        }
        kqvm_dynlib_typeset_t* t = &reg->typesets[pend[k].set];
        dl_empty_entries(reg, t->lo, t->hi);
        (void)dl_free_types_add(reg, t->lo, t->hi - t->lo);
        pal_free(t->path);
        t->path = NULL;      /* no reload takes these ids again: a load of its file makes a new set */
        t->lo = t->hi = 0;
        t->retired_epoch = 0;
        freed++;
    }
    pal_free(pend);
    if (freed > 0) {
        reg->unload_generation++;   /* every cache keyed by a type id is dropped (rt_objects.c) */
    }
    return freed;
}

/* An instance of a generic class or struct: the compiler names it after its generic, with its
 * type arguments (`collections_Stack<int32>`); `<` is in no name a programmer writes. Every unit
 * that uses the instance carries its own copy of it. */
static int dl_instance_name(const char* name) {
    return name != NULL && strchr(name, '<') != NULL;
}

/* The program id a loaded library gave the instance `name` of kind `kind` -- a slot of its own or
 * the one it shares with the program or an earlier library -- or 0. */
static kqvm_type_id_t dl_loaded_instance_named(const kqvm_dynlib_registry_t* reg, const char* name, int kind) {
    /* the slots of the table a library's instance maps to, of that kind: a live one first, else
     * a retired one */
    const kqvm_rtti_table_t* p = reg->program_rtti;
    if (p == NULL) return 0;
    DL_BEST_DECL();
    while ((i = dl_index_next(reg, dl_name_key(name), &at)) != (size_t)-1) {
        if (i >= reg->type_next || i >= p->capacity) continue;
        const kqvm_type_desc_t* d = &p->entries[i];
        if ((int)d->kind != kind) continue;
        const char* n = kqvm_rtti_string(p, d->name_idx);
        if (n != NULL && strcmp(n, name) == 0) DL_PREFER_LIVE(d, i);
    }
    return DL_FOUND();
}

/* Whether two types of the program's table are made alike: the same id, or two copies of one
 * shape -- an array, a pointer, a tuple, a variant that two loads each brought, whatever their
 * names (synthetic ones are numbered per unit, and one may carry a name of the standard
 * library's: `__koloq_map_keys_array` is an array<string>), made of alike types; a class, a
 * struct, an enum or a typedef by its name. */
static int dl_table_same_type(const kqvm_rtti_table_t* p, kqvm_type_id_t x, kqvm_type_id_t y, int depth) {
    if (x == y) {
        return 1;
    }
    if (x < KQVM_USER_TYPE_ID_START || y < KQVM_USER_TYPE_ID_START) {
        return 0;
    }
    if (depth == 0) {
        return 1;
    }
    const kqvm_type_desc_t* a = kqvm_rtti_get(p, x);
    const kqvm_type_desc_t* b = kqvm_rtti_get(p, y);
    if (a == NULL || b == NULL || a->kind != b->kind || a->fixed_size != b->fixed_size ||
        a->field_count != b->field_count || a->parent_count != b->parent_count ||
        a->variant_arm_count != b->variant_arm_count) {
        return 0;
    }
    if (a->kind != KQVM_TDK_ARRAY && a->kind != KQVM_TDK_POINTER && a->kind != KQVM_TDK_TUPLE &&
        a->kind != KQVM_TDK_VARIANT) {
        const char* an = kqvm_rtti_string(p, a->name_idx);
        const char* bn = kqvm_rtti_string(p, b->name_idx);
        if (!dl_synthetic_name(an) || !dl_synthetic_name(bn)) {
            return an != NULL && bn != NULL && strcmp(an, bn) == 0;
        }
        /* two types the compiler named (`map#6`): each unit numbers its own, so they are
         * compared by their shape, as an array is */
    }
    if ((a->element_type_id != 0 || b->element_type_id != 0) &&
        !dl_table_same_type(p, a->element_type_id, b->element_type_id, depth - 1)) {
        return 0;
    }
    for (uint32_t k = 0; k < a->field_count; k++) {
        if (!dl_table_same_type(p, a->fields[k].type_id, b->fields[k].type_id, depth - 1)) {
            return 0;
        }
    }
    for (uint32_t k = 0; k < a->parent_count; k++) {
        if (!dl_table_same_type(p, a->parent_type_ids[k], b->parent_type_ids[k], depth - 1)) {
            return 0;
        }
    }
    for (uint32_t k = 0; k < a->variant_arm_count; k++) {
        if (!dl_table_same_type(p, a->variant_arms[k].type_id, b->variant_arms[k].type_id, depth - 1)) {
            return 0;
        }
    }
    return 1;
}

/* Whether the library's type `lib_id` is made like the table's type `id`, for a layout: one
 * already mapped compares by its shape in the table (the same array<string> two loads brought
 * under two ids is one layout); one not mapped yet (it will take a fresh entry) by its own
 * shape, as dl_table_same_type does, its parts compared the same way. */
static int dl_same_layout_type_at(const kqvm_dynlib_registry_t* reg, const kqvm_dynlib_t* lib, kqvm_type_id_t lib_id,
                                  kqvm_type_id_t id, int depth) {
    if (lib_id < KQVM_USER_TYPE_ID_START || id < KQVM_USER_TYPE_ID_START) {
        return lib_id == id;
    }
    kqvm_type_id_t mapped = dl_mapped_id(lib, lib_id);
    if (mapped != 0) {
        return dl_table_same_type(reg->program_rtti, mapped, id, depth);
    }
    if (depth == 0) {
        return 1;
    }
    size_t li = (size_t)lib_id - KQVM_USER_TYPE_ID_START;
    const kqvm_type_desc_t* a = li < lib->rtti.capacity ? &lib->rtti.entries[li] : NULL;
    const kqvm_type_desc_t* b = kqvm_rtti_get(reg->program_rtti, id);
    if (a == NULL || b == NULL || a->kind != b->kind || a->fixed_size != b->fixed_size ||
        a->field_count != b->field_count || a->parent_count != b->parent_count ||
        a->variant_arm_count != b->variant_arm_count) {
        return 0;
    }
    if (a->kind != KQVM_TDK_ARRAY && a->kind != KQVM_TDK_POINTER && a->kind != KQVM_TDK_TUPLE &&
        a->kind != KQVM_TDK_VARIANT) {
        const char* an = dl_lib_string(lib, a->name_idx);
        const char* bn = kqvm_rtti_string(reg->program_rtti, b->name_idx);
        if (!dl_synthetic_name(an) || !dl_synthetic_name(bn)) {
            return an != NULL && bn != NULL && strcmp(an, bn) == 0;
        }
        /* two types the compiler named: compared by their shape (dl_table_same_type) */
    }
    if ((a->element_type_id != 0 || b->element_type_id != 0) &&
        !dl_same_layout_type_at(reg, lib, a->element_type_id, b->element_type_id, depth - 1)) {
        return 0;
    }
    for (uint32_t k = 0; k < a->field_count; k++) {
        if (!dl_same_layout_type_at(reg, lib, a->fields[k].type_id, b->fields[k].type_id, depth - 1)) {
            return 0;
        }
    }
    for (uint32_t k = 0; k < a->parent_count; k++) {
        if (!dl_same_layout_type_at(reg, lib, a->parent_type_ids[k], b->parent_type_ids[k], depth - 1)) {
            return 0;
        }
    }
    for (uint32_t k = 0; k < a->variant_arm_count; k++) {
        if (!dl_same_layout_type_at(reg, lib, a->variant_arms[k].type_id, b->variant_arms[k].type_id, depth - 1)) {
            return 0;
        }
    }
    return 1;
}

static int dl_same_layout_type(const kqvm_dynlib_registry_t* reg, const kqvm_dynlib_t* lib, kqvm_type_id_t lib_id,
                               kqvm_type_id_t id) {
    return dl_same_layout_type_at(reg, lib, lib_id, id, 8);
}

static int dl_same_string(const kqvm_dynlib_registry_t* reg, const kqvm_dynlib_t* lib, uint32_t lib_idx,
                          uint32_t idx) {
    const char* a = dl_lib_string(lib, lib_idx);
    const char* b = kqvm_rtti_string(reg->program_rtti, idx);
    return (a == NULL && b == NULL) || (a != NULL && b != NULL && strcmp(a, b) == 0);
}

/* The same field name, the number the compiler gives a name it makes (`it#10568`) left out:
 * each unit numbers its own. */
static int dl_same_field_name(const kqvm_dynlib_registry_t* reg, const kqvm_dynlib_t* lib, uint32_t lib_idx,
                              uint32_t idx) {
    const char* a = dl_lib_string(lib, lib_idx);
    const char* b = kqvm_rtti_string(reg->program_rtti, idx);
    if (a == NULL || b == NULL) {
        return a == b;
    }
    size_t an = strcspn(a, "#"), bn = strcspn(b, "#");
    return an == bn && memcmp(a, b, an) == 0 && (a[an] == '#') == (b[bn] == '#');
}

/* A method that takes a vtable slot: a virtual one, a signal excepted (it has no code). */
static int dl_slot_method(const kqvm_method_desc_t* m) {
    return (m->modifiers & KQVM_MODIFIER_VIRTUAL) != 0 && (m->modifiers & KQVM_MODIFIER_SIGNAL) == 0;
}

/* The same methods taking a slot, in the same order, by name (its signature key included): a
 * vtable call's slot is fixed when its unit is linked, from that unit's copy of the class. An
 * interface's methods are compared all, its dispatch table being in their order. */
static int dl_same_slots(const kqvm_dynlib_registry_t* reg, const kqvm_dynlib_t* lib, const kqvm_type_desc_t* a,
                         const kqvm_type_desc_t* b) {
    int all = a->is_interface;
    uint32_t i = 0, j = 0;
    for (;;) {
        while (i < a->method_count && !all && !dl_slot_method(&a->methods[i])) {
            i++;
        }
        while (j < b->method_count && !all && !dl_slot_method(&b->methods[j])) {
            j++;
        }
        if (i == a->method_count || j == b->method_count) {
            return i == a->method_count && j == b->method_count;
        }
        if (!dl_same_string(reg, lib, a->methods[i].name_idx, b->methods[j].name_idx)) {
            return 0;
        }
        i++;
        j++;
    }
}

/* Whether the library's parent `lib_id` and the table's `id` are laid out alike, their own
 * parents included: the same name, the same fields (name and type, in order) and the same
 * methods taking a slot. A subclass's fields and slots start after its parents', so a class of
 * one name built from two versions of its module -- one copy in the library, one in the table --
 * moves every field and slot of the subclasses below it. `*differs` gets the table's name of the
 * class found different. */
static int dl_same_chain(const kqvm_dynlib_registry_t* reg, const kqvm_dynlib_t* lib, kqvm_type_id_t lib_id,
                         kqvm_type_id_t id, int depth, const char** differs) {
    if (lib_id < KQVM_USER_TYPE_ID_START || id < KQVM_USER_TYPE_ID_START) {
        return lib_id == id;
    }
    kqvm_type_id_t mapped = dl_mapped_id(lib, lib_id);
    if (mapped != 0 && mapped == id) {
        return 1; /* the table's own type: checked where it is mapped */
    }
    size_t li = (size_t)lib_id - KQVM_USER_TYPE_ID_START;
    const kqvm_type_desc_t* a = li < lib->rtti.capacity ? &lib->rtti.entries[li] : NULL;
    const kqvm_type_desc_t* b = kqvm_rtti_get(reg->program_rtti, id);
    if (a == NULL || b == NULL || a->kind != KQVM_TDK_CLASS) {
        return dl_same_layout_type(reg, lib, lib_id, id);
    }
    if (depth == 0) {
        return 1;
    }
    int same = a->kind == b->kind && a->is_interface == b->is_interface &&
               dl_same_string(reg, lib, a->name_idx, b->name_idx) && a->field_count == b->field_count &&
               a->parent_count == b->parent_count && dl_same_slots(reg, lib, a, b);
    for (uint32_t k = 0; same && k < a->field_count; k++) {
        same = dl_same_field_name(reg, lib, a->fields[k].name_idx, b->fields[k].name_idx) &&
               dl_same_layout_type(reg, lib, a->fields[k].type_id, b->fields[k].type_id);
    }
    if (!same) {
        *differs = kqvm_rtti_string(reg->program_rtti, b->name_idx);
        return 0;
    }
    for (uint32_t k = 0; k < a->parent_count; k++) {
        if (!dl_same_chain(reg, lib, a->parent_type_ids[k], b->parent_type_ids[k], depth - 1, differs)) {
            return 0;
        }
    }
    return 1;
}

/* Whether the library's copy `d` of a class or struct has the layout of the one the table has,
 * `id`: its fields (name and type, in order) and its parents' whole chain -- what an object's
 * size and its fields' offsets come from -- and the methods taking a vtable slot, its own and its
 * parents', in order; with `methods`, all its methods by name. Two copies differ when they were
 * made from two versions of a module or of a generic. A method without a slot is not compared:
 * each unit reaches its own by its symbol. `*differs` gets the name of a parent found different,
 * and stays NULL when the class itself differs. */
static int dl_same_instance_layout(const kqvm_dynlib_registry_t* reg, const kqvm_dynlib_t* lib,
                                   const kqvm_type_desc_t* d, kqvm_type_id_t id, int methods, const char** differs) {
    *differs = NULL;
    const kqvm_type_desc_t* t = kqvm_rtti_get(reg->program_rtti, id);
    if (t == NULL || t->kind != d->kind || t->field_count != d->field_count ||
        t->parent_count != d->parent_count || (methods && t->method_count != d->method_count) ||
        (d->kind == KQVM_TDK_CLASS && !dl_same_slots(reg, lib, d, t))) {
        return 0;
    }
    for (uint32_t k = 0; k < d->field_count; k++) {
        if (!dl_same_field_name(reg, lib, d->fields[k].name_idx, t->fields[k].name_idx) ||
            !dl_same_layout_type(reg, lib, d->fields[k].type_id, t->fields[k].type_id)) {
            return 0;
        }
    }
    for (uint32_t k = 0; methods && k < d->method_count; k++) {
        if (!dl_same_string(reg, lib, d->methods[k].name_idx, t->methods[k].name_idx)) {
            return 0;
        }
    }
    for (uint32_t k = 0; k < d->parent_count; k++) {
        if (!dl_same_chain(reg, lib, d->parent_type_ids[k], t->parent_type_ids[k], 16, differs)) {
            return 0;
        }
    }
    return 1;
}

/* The prefix `<instance>@__template_s` of a template marker -- the function of one `ret` every unit
 * that makes an instance exports, its name ending with a key made from the generic's declaration --
 * or 0 when `name` is not one. */
static size_t dl_template_marker_prefix(const char* name) {
    static const char tag[] = "@__template_s";
    const char* at = name != NULL ? strstr(name, tag) : NULL;
    if (at == NULL || memchr(name, '<', (size_t)(at - name)) == NULL) {
        return 0;
    }
    return (size_t)(at - name) + sizeof(tag) - 1;
}

/* The name of the function `f` of `module`, its strings in its own table or else in `names`. */
static const char* dl_fn_name(const kqvm_prog_t* module, const kqvm_rtti_table_t* names, uint32_t f) {
    return kqvm_rtti_string(module->rtti != NULL ? module->rtti : names, module->fns[f].name_idx);
}

/* A function of `module` that marks the same instance as `marker` with another key, or NULL. */
static const char* dl_other_marker(const kqvm_prog_t* module, const kqvm_rtti_table_t* names, const char* marker,
                                   size_t prefix) {
    for (uint32_t f = 0; module != NULL && f < module->fn_count; f++) {
        const char* n = dl_fn_name(module, names, f);
        if (n != NULL && strncmp(n, marker, prefix) == 0 && strcmp(n, marker) != 0) {
            return n;
        }
    }
    return NULL;
}

/* Every instance `lib` makes was made from the shape of its generic the program and the loaded
 * libraries used: their markers carry one key. Two versions would share one type and the first
 * one's methods, whatever the layout says, so the load is refused, its reason in error_detail. */
static int dl_check_template_markers(kqvm_dynlib_registry_t* reg, const kqvm_dynlib_t* lib) {
    const kqvm_prog_t* own = lib->prog != NULL ? &lib->prog->prog : NULL;
    for (uint32_t f = 0; own != NULL && f < own->fn_count; f++) {
        const char* marker = dl_fn_name(own, &lib->rtti, f);
        size_t prefix = dl_template_marker_prefix(marker);
        if (prefix == 0) {
            continue;
        }
        const char* who = NULL;
        if (dl_other_marker(reg->program_module, reg->program_rtti, marker, prefix) != NULL) {
            who = reg->program_name != NULL ? reg->program_name : "the program";
        }
        for (size_t l = 0; who == NULL && l < reg->lib_count; l++) {
            const kqvm_dynlib_t* other = reg->libs[l];
            if (other->prog != NULL && dl_other_marker(&other->prog->prog, &other->rtti, marker, prefix) != NULL) {
                who = kqvm_meta_base_name(other->path);
            }
        }
        if (who != NULL) {
            int instance = (int)(strstr(marker, "@__template_s") - marker);
            snprintf(reg->error_detail, sizeof(reg->error_detail),
                     "%s: the generic instance %.*s was made from another shape of its generic than in %s",
                     kqvm_meta_base_name(lib->path), instance, marker, who);
            return 0;
        }
    }
    return 1;
}

/* ---- One state per module ----------------------------------------------------
 * A module linked statically into several units -- the program and its `.kqd`, or two `.kqd` (each
 * koloq-repl entry is one) -- has a copy of its globals in each. Its state is the process's, as a
 * program linked in one piece has it: a library being loaded uses the globals of a unit loaded
 * before it (the program first, then the libraries in load order) for every module that unit
 * has, its `__initialized__<module>` flag included, so that the copy is not initialized again.
 * A global is reached through its unit's table of addresses (rtti globals), so pointing the
 * library's entry at the other unit's global is all it takes. A module is shared whole or not
 * at all: the other unit must have each of the library's globals of the module, by name and
 * type (a global the linker dropped from the program, another version of the module), else the
 * library keeps its own copy. */

#define DL_INIT_FLAG "__initialized__"

static const char* dl_global_name(const kqvm_rtti_table_t* table, const kqvm_dynlib_t* owner, size_t g) {
    uint32_t idx = table->globals[g].name_idx;
    return owner != NULL ? dl_lib_string(owner, idx) : kqvm_rtti_string(table, idx);
}

/* The module of the global `name` of `lib`: the longest module whose flag `lib` has and whose
 * name followed by `_` starts it (`io_fmt_width` is io.fmt's, not io's); NULL when none, and for a
 * static variable of a generic instance, which goes with its instance (dl_share_instance_statics). */
static const char* dl_global_module(const kqvm_dynlib_t* lib, const char* name, size_t* module_len) {
    const char* best = NULL;
    size_t best_len = 0;
    *module_len = 0;
    if (strchr(name, '<') != NULL) {
        return NULL; /* a static variable of a generic instance: shared on its own */
    }
    size_t flag_len = sizeof(DL_INIT_FLAG) - 1;
    for (size_t g = 0; g < lib->rtti.global_count; g++) {
        const char* flag = dl_global_name(&lib->rtti, lib, g);
        if (flag == NULL || strncmp(flag, DL_INIT_FLAG, flag_len) != 0) {
            continue;
        }
        const char* m = flag + flag_len;
        size_t n = strlen(m);
        if (n > best_len && strncmp(name, m, n) == 0 && name[n] == '_') {
            best = m;
            best_len = n;
        }
    }
    *module_len = best_len;
    return best;
}

/* The index of the global `name` in `table` when its type has the shape of `type_id` (compared in
 * the program's table: a type the compiler made gets an id of its own in each unit), or -1. */
static long dl_global_named(const kqvm_rtti_table_t* program, const kqvm_rtti_table_t* table, const kqvm_dynlib_t* owner,
                            const char* name, kqvm_type_id_t type_id) {
    for (size_t g = 0; g < table->global_count; g++) {
        const char* n = dl_global_name(table, owner, g);
        if (n != NULL && strcmp(n, name) == 0) {
            return dl_table_same_type(program, table->globals[g].type_id, type_id, 8) ? (long)g : -1;
        }
    }
    return -1;
}

/* A global of `lib` of the module `m` that `table` has under the same name with another type, or
 * NULL. Two copies of one module whose globals differ in type are two versions of it: one state
 * for both would be read at two types. The types are compared in the program's table (the
 * library's are mapped there), by their shape: a type the compiler made (a map, an array) gets
 * an id of its own in each unit. */
static const char* dl_module_global_conflict(const kqvm_rtti_table_t* program, const kqvm_dynlib_t* lib, const char* m,
                                             size_t m_len, const kqvm_rtti_table_t* table, const kqvm_dynlib_t* owner) {
    for (size_t g = 0; g < lib->rtti.global_count; g++) {
        const char* n = dl_global_name(&lib->rtti, lib, g);
        size_t len = 0;
        const char* gm = n != NULL ? dl_global_module(lib, n, &len) : NULL;
        if (gm == NULL || len != m_len || strncmp(gm, m, m_len) != 0) {
            continue;
        }
        for (size_t t = 0; t < table->global_count; t++) {
            const char* tn = dl_global_name(table, owner, t);
            if (tn != NULL && strcmp(tn, n) == 0) {
                if (!dl_table_same_type(program, table->globals[t].type_id, lib->rtti.globals[g].type_id, 8)) {
                    return n;
                }
                break;
            }
        }
    }
    return NULL;
}

/* Whether every global `lib` has of the module `m` (its flag included) is in `table`, same name
 * and type. */
static int dl_unit_has_module(const kqvm_rtti_table_t* program, const kqvm_dynlib_t* lib, const char* m, size_t m_len,
                              const kqvm_rtti_table_t* table, const kqvm_dynlib_t* owner) {
    for (size_t g = 0; g < lib->rtti.global_count; g++) {
        const char* n = dl_global_name(&lib->rtti, lib, g);
        size_t len = 0;
        const char* gm = NULL;
        if (n == NULL) {
            continue;
        }
        if (strncmp(n, DL_INIT_FLAG, sizeof(DL_INIT_FLAG) - 1) == 0) {
            gm = n + sizeof(DL_INIT_FLAG) - 1;
            len = strlen(gm);
        } else {
            gm = dl_global_module(lib, n, &len);
        }
        if (gm != NULL && len == m_len && strncmp(gm, m, m_len) == 0 &&
            dl_global_named(program, table, owner, n, lib->rtti.globals[g].type_id) < 0) {
            return 0;
        }
    }
    return 1;
}

/* Points every global of the module `m` of `lib` at the same global of `table`. */
static void dl_alias_module(const kqvm_rtti_table_t* program, kqvm_dynlib_t* lib, const char* m, size_t m_len,
                            const kqvm_rtti_table_t* table, const kqvm_dynlib_t* owner) {
    for (size_t g = 0; g < lib->rtti.global_count; g++) {
        const char* n = dl_global_name(&lib->rtti, lib, g);
        size_t len = 0;
        const char* gm = NULL;
        if (n == NULL) {
            continue;
        }
        if (strncmp(n, DL_INIT_FLAG, sizeof(DL_INIT_FLAG) - 1) == 0) {
            gm = n + sizeof(DL_INIT_FLAG) - 1;
            len = strlen(gm);
        } else {
            gm = dl_global_module(lib, n, &len);
        }
        if (gm != NULL && len == m_len && strncmp(gm, m, m_len) == 0) {
            long at = dl_global_named(program, table, owner, n, lib->rtti.globals[g].type_id);
            if (at >= 0) {
                lib->rtti.globals[g].address = table->globals[at].address;
            }
        }
    }
}

/* Remembers where each global of `lib` is in its own block, before the first is shared; 0 when
 * there is no room (the library then keeps its copies). */
static int dl_keep_global_homes(kqvm_dynlib_t* lib) {
    if (lib->global_home != NULL) {
        return 1;
    }
    lib->global_home = (uint64_t*)pal_alloc(sizeof(uint64_t) * lib->rtti.global_count);
    if (lib->global_home == NULL) {
        return 0;
    }
    for (size_t k = 0; k < lib->rtti.global_count; k++) {
        lib->global_home[k] = lib->rtti.globals[k].address;
    }
    return 1;
}

#define DL_GIVEN_GUARD "@given"

/* A static variable of an instance of a generic class (`gi_K<int32>_made`) is in every unit that
 * makes the instance, with the guard that has it given its value once (`gi_K<int32>_made@given`).
 * Like a module's state, it is the process's: the library uses the pair of the first unit (the
 * program, then the libraries in load order) that has both, same names and types. */
static void dl_share_instance_statics(const kqvm_dynlib_registry_t* reg, kqvm_dynlib_t* lib) {
    size_t tag = sizeof(DL_GIVEN_GUARD) - 1;
    for (size_t g = 0; g < lib->rtti.global_count; g++) {
        const char* guard = dl_global_name(&lib->rtti, lib, g);
        size_t n = guard != NULL ? strlen(guard) : 0;
        if (n <= tag || strcmp(guard + n - tag, DL_GIVEN_GUARD) != 0 || memchr(guard, '<', n) == NULL) {
            continue;
        }
        char var[512];
        if (n - tag >= sizeof(var)) {
            continue;
        }
        memcpy(var, guard, n - tag);
        var[n - tag] = '\0';
        long own_var = -1;
        for (size_t k = 0; own_var < 0 && k < lib->rtti.global_count; k++) {
            const char* vn = dl_global_name(&lib->rtti, lib, k);
            if (vn != NULL && strcmp(vn, var) == 0) {
                own_var = (long)k;
            }
        }
        if (own_var < 0) {
            continue;
        }
        kqvm_type_id_t var_type = lib->rtti.globals[own_var].type_id;
        kqvm_type_id_t guard_type = lib->rtti.globals[g].type_id;
        const kqvm_rtti_table_t* table = NULL;
        long at_var = -1;
        long at_guard = -1;
        if (reg->program_rtti != NULL) {
            at_var = dl_global_named(reg->program_rtti, reg->program_rtti, NULL, var, var_type);
            at_guard = dl_global_named(reg->program_rtti, reg->program_rtti, NULL, guard, guard_type);
            if (at_var >= 0 && at_guard >= 0) {
                table = reg->program_rtti;
            }
        }
        for (size_t l = 0; table == NULL && l < reg->lib_count; l++) {
            const kqvm_dynlib_t* other = reg->libs[l];
            at_var = dl_global_named(reg->program_rtti, &other->rtti, other, var, var_type);
            at_guard = dl_global_named(reg->program_rtti, &other->rtti, other, guard, guard_type);
            if (at_var >= 0 && at_guard >= 0) {
                table = &other->rtti;
            }
        }
        if (table == NULL || !dl_keep_global_homes(lib)) {
            continue;
        }
        lib->rtti.globals[own_var].address = table->globals[at_var].address;
        lib->rtti.globals[g].address = table->globals[at_guard].address;
    }
}

/* Shares each module `lib` links with the unit loaded before that has it (one state per module).
 * Returns 0, with reg->error_detail set, when that unit has a global of the module under the same
 * name with another type: another version of the module, refused rather than given two states. */
static int dl_share_module_globals(kqvm_dynlib_registry_t* reg, kqvm_dynlib_t* lib) {
    size_t flag_len = sizeof(DL_INIT_FLAG) - 1;
    for (size_t g = 0; g < lib->rtti.global_count; g++) {
        const char* flag = dl_global_name(&lib->rtti, lib, g);
        if (flag == NULL || strncmp(flag, DL_INIT_FLAG, flag_len) != 0) {
            continue;
        }
        const char* m = flag + flag_len;
        size_t m_len = strlen(m);
        const kqvm_rtti_table_t* table = NULL;
        const kqvm_dynlib_t* owner = NULL;
        if (reg->program_rtti != NULL &&
            dl_global_named(reg->program_rtti, reg->program_rtti, NULL, flag, lib->rtti.globals[g].type_id) >= 0) {
            table = reg->program_rtti;
        }
        for (size_t l = 0; table == NULL && l < reg->lib_count; l++) {
            const kqvm_dynlib_t* other = reg->libs[l];
            if (dl_global_named(reg->program_rtti, &other->rtti, other, flag, lib->rtti.globals[g].type_id) >= 0) {
                table = &other->rtti;
                owner = other;
            }
        }
        if (table == NULL) {
            continue;
        }
        const char* conflict = dl_module_global_conflict(reg->program_rtti, lib, m, m_len, table, owner);
        if (conflict != NULL) {
            snprintf(reg->error_detail, sizeof(reg->error_detail),
                     "%s: the global %s of the module %.*s has another type than in %s: another version of the module",
                     lib->path != NULL ? kqvm_meta_base_name(lib->path) : "library", conflict, (int)m_len, m,
                     owner != NULL && owner->path != NULL ? kqvm_meta_base_name(owner->path) : "the program");
            return 0;
        }
        if (!dl_unit_has_module(reg->program_rtti, lib, m, m_len, table, owner)) {
            continue;
        }
        if (!dl_keep_global_homes(lib)) {
            return 1; /* no room to remember its own: it keeps its copies */
        }
        dl_alias_module(reg->program_rtti, lib, m, m_len, table, owner);
    }
    dl_share_instance_statics(reg, lib);
    return 1;
}


/* The block [addr, addr + size) of a library being unloaded: freed, unless a remaining library
 * shares globals in it. Then the first such library adopts it -- those globals become its own,
 * walked as its roots -- and frees it when it goes in turn; the others go on sharing. The state
 * stays where it is, with the pool constants its objects may name. */
static void dl_release_block(kqvm_dynlib_registry_t* reg, uint64_t addr, size_t size) {
    for (size_t l = 0; l < reg->lib_count; l++) {
        kqvm_dynlib_t* lib = reg->libs[l];
        int adopts = 0;
        for (size_t g = 0; lib->global_home != NULL && g < lib->rtti.global_count; g++) {
            uint64_t at = lib->rtti.globals[g].address;
            if (at >= addr && at < addr + size) {
                lib->global_home[g] = at;
                adopts = 1;
            }
        }
        if (!adopts) {
            continue;
        }
        uint64_t* a = (uint64_t*)pal_alloc(sizeof(uint64_t) * (lib->adopted_count + 1));
        size_t* s = (size_t*)pal_alloc(sizeof(size_t) * (lib->adopted_count + 1));
        if (a == NULL || s == NULL) {
            /* no room to note it: the block is never freed, which only costs its bytes */
            if (a) pal_free(a);
            if (s) pal_free(s);
            return;
        }
        if (lib->adopted_count > 0) {
            memcpy(a, lib->adopted_addr, sizeof(uint64_t) * lib->adopted_count);
            memcpy(s, lib->adopted_size, sizeof(size_t) * lib->adopted_count);
            pal_free(lib->adopted_addr);
            pal_free(lib->adopted_size);
        }
        a[lib->adopted_count] = addr;
        s[lib->adopted_count] = size;
        lib->adopted_addr = a;
        lib->adopted_size = s;
        lib->adopted_count++;
        return;
    }
    dl_region_free(reg, addr, size);
}

static kqvm_dynlib_status_t dl_import_types(kqvm_dynlib_registry_t* reg, kqvm_dynlib_t* lib) {
    lib->type_map_count = lib->rtti.used;
    if (lib->type_map_count == 0) {
        return KQVM_DYNLIB_OK;
    }
    lib->type_map = (kqvm_type_id_t*)pal_alloc(sizeof(kqvm_type_id_t) * lib->type_map_count);
    if (lib->type_map == NULL) {
        return KQVM_DYNLIB_ERR_OUT_OF_MEMORY;
    }
    memset(lib->type_map, 0, sizeof(kqvm_type_id_t) * lib->type_map_count);
    if (reg->program_rtti == NULL) {
        return KQVM_DYNLIB_OK; /* no program table (unit tests): ids stay as they are */
    }
    kqvm_rtti_table_t* p = reg->program_rtti;

    /* Pass 1: decide every mapping, counting the types that need a slot. */
    size_t fresh = 0;
    for (size_t i = 0; i < lib->type_map_count; i++) {
        const kqvm_type_desc_t* d = &lib->rtti.entries[i];
        const char* name = dl_lib_string(lib, d->name_idx);
        if (d->kind == KQVM_TDK_NONE) {
            /* An `external` placeholder (named) or an unused id: the
             * program's type of that name, else the one a library loaded
             * before brought -- a dependency, which is loaded first (an
             * enum or a struct of `core.kqd` that `zl.kqd` uses). */
            if (dl_named_placeholder(lib, i)) {
                lib->type_map[i] = dl_program_type_named(reg, name, KQVM_TDK_NONE);
                if (lib->type_map[i] == 0) {
                    lib->type_map[i] = dl_loaded_type_named(reg, name);
                }
                if (lib->type_map[i] == 0) {
                    /* Defined by no one (a type of root the program does not
                     * use, `koloq_actor`): an empty slot of its own. Left
                     * unmapped, the library's id would name another type of
                     * the program's table, read with the wrong layout; in a
                     * slot of its own, no value has it and
                     * `is` is false. */
                    fresh++;
                }
            }
            continue;
        }
        if (!dl_synthetic_name(name)) {
            kqvm_type_id_t own = dl_program_type_named(reg, name, (int)d->kind);
            /* An instance of a generic the program or an earlier library made too: one type, so
             * that `is` and `isfrom` agree on an object whichever unit built it. */
            if (own == 0 && dl_instance_name(name) && (d->kind == KQVM_TDK_CLASS || d->kind == KQVM_TDK_STRUCT) &&
                !dl_owns(lib, i, name)) {
                own = dl_loaded_instance_named(reg, name, (int)d->kind);
            }
            if (own != 0) {
                lib->type_map[i] = own;
                continue;
            }
            /* A function type another library brought already: its name is its signature's
             * hash, so the same name is the same type. Each of koloq-repl's entries copies the
             * function types of root's methods (about 28 an entry), and the table, never
             * grown, would fill up after a few entries. */
            if (d->kind == KQVM_TDK_FUNCTION) {
                own = dl_loaded_type_named(reg, name);
                if (own != 0) {
                    lib->type_map[i] = own;
                    continue;
                }
            }
            /* A class, struct or enum another library declared and brought in already: this
             * library imports it (its name is not of this library's module) -- the same type,
             * not a second slot. Each of koloq-repl's entries imports every earlier declaration, and
             * the table would fill up after about 140 entries. */
            if ((d->kind == KQVM_TDK_CLASS || d->kind == KQVM_TDK_STRUCT || d->kind == KQVM_TDK_ENUM) &&
                strchr(name, '<') == NULL && !dl_owns(lib, i, name)) {
                own = dl_loaded_type_named_kind(reg, name, (int)d->kind);
                if (own != 0) {
                    lib->type_map[i] = own;
                    continue;
                }
            }
        }
        /* The struct or enum a typedef names (`typedef P struct {...}` in module `la` is
         * `la_struct#P`): an identity, its module first. Declared by another library and brought
         * in already, it is that type -- each koloq-repl entry imports every earlier declaration, and
         * a slot each time would fill the table in a dozen entries. */
        if (name != NULL && strchr(name, '#') != NULL && !dl_positional_name(name) &&
            (d->kind == KQVM_TDK_STRUCT || d->kind == KQVM_TDK_ENUM) && !dl_owns(lib, i, name)) {
            kqvm_type_id_t own = dl_program_type_named(reg, name, (int)d->kind);
            if (own == 0) {
                own = dl_loaded_type_named_kind(reg, name, (int)d->kind);
            }
            if (own != 0) {
                lib->type_map[i] = own;
                continue;
            }
        }
        /* A variant with the same arms already in the table: the same type. */
        if (d->kind == KQVM_TDK_VARIANT) {
            kqvm_type_id_t like = dl_table_variant_like(reg, lib, d);
            if (like != 0) {
                lib->type_map[i] = like;
                continue;
            }
        }
        if (d->kind == KQVM_TDK_ARRAY || d->kind == KQVM_TDK_POINTER) {
            kqvm_type_id_t element = dl_mapped_id(lib, d->element_type_id);
            kqvm_type_id_t like = element != 0 ? dl_table_type_like(reg, (int)d->kind, element, d->fixed_size) : 0;
            if (like != 0) {
                lib->type_map[i] = like;
                continue;
            }
        }
        /* A tuple, and a map's synthetic alias, already in the table: the same type (VM defect
         * 157 -- each koloq-repl entry imports the earlier ones, and their maps and tuples came back
         * with every entry, a full table after eleven entries declaring maps). */
        if (d->kind == KQVM_TDK_TUPLE) {
            kqvm_type_id_t like = dl_table_tuple_like(reg, lib, d);
            if (like != 0) {
                lib->type_map[i] = like;
                continue;
            }
        }
        if (d->kind == KQVM_TDK_TYPEDEF && dl_synthetic_name(name) && name != NULL) {
            kqvm_type_id_t like = dl_table_map_alias_like(reg, lib, d, name);
            if (like != 0) {
                lib->type_map[i] = like;
                continue;
            }
        }
        fresh++;
    }
    /* A class or struct taken from the table by its name -- an instance of a generic, a type of
     * the program, a type an earlier library brought -- has the layout of this library's copy,
     * or the load fails: never an object allocated at one type's size and read at another's
     * offsets (a second version of a module, loaded beside the first, would read and write
     * past its objects). Checked once every mapping is decided, since a field may name a type
     * the library lists after it. */
    for (size_t i = 0; i < lib->type_map_count; i++) {
        const kqvm_type_desc_t* d = &lib->rtti.entries[i];
        const char* name = dl_lib_string(lib, d->name_idx);
        if ((d->kind != KQVM_TDK_CLASS && d->kind != KQVM_TDK_STRUCT) || name == NULL ||
            dl_synthetic_name(name) || lib->type_map[i] == 0) {
            continue;
        }
        const char* differs = NULL;
        if (!dl_same_instance_layout(reg, lib, d, lib->type_map[i], dl_instance_name(name), &differs)) {
            snprintf(reg->error_detail, sizeof(reg->error_detail),
                     "%s: %s %s has another layout than the one already loaded%s%s%s",
                     lib->path != NULL ? kqvm_meta_base_name(lib->path) : "library",
                     dl_instance_name(name) ? "the generic instance" : "the type", name,
                     differs != NULL ? " (its parent " : "", differs != NULL ? differs : "",
                     differs != NULL ? ")" : "");
            return KQVM_DYNLIB_ERR_API;
        }
    }
    /* A placeholder that names the kind it stands for (rtti.md section 5.2) is mapped to a type
     * of that kind: a class where an interface was expected is placed without the hidden word
     * the library's code reads. 0 is matched by name alone. */
    for (size_t i = 0; i < lib->type_map_count; i++) {
        const kqvm_type_desc_t* d = &lib->rtti.entries[i];
        if (d->kind != KQVM_TDK_NONE || d->expected_kind == 0 || lib->type_map[i] == 0) {
            continue;
        }
        const kqvm_type_desc_t* found = kqvm_rtti_get(p, lib->type_map[i]);
        uint8_t kind = kqvm_rtti_file_kind(found);
        if (kind != d->expected_kind) {
            snprintf(reg->error_detail, sizeof(reg->error_detail),
                     "%s: the type %s is expected of kind %u, the one loaded is of kind %u",
                     lib->path != NULL ? kqvm_meta_base_name(lib->path) : "library",
                     dl_lib_string(lib, d->name_idx) != NULL ? dl_lib_string(lib, d->name_idx) : "?",
                     (unsigned)d->expected_kind, (unsigned)kind);
            return KQVM_DYNLIB_ERR_API;
        }
    }
    dl_take_up_retired(reg, lib);
    /* The same file loaded before: its types are still in the table
     * (retired by the unload), at the same ids, with the same content. */
    kqvm_dynlib_typeset_t* previous = dl_typeset_for(reg, lib->path);
    int reuse = previous != NULL && previous->hi - previous->lo == fresh &&
                previous->string_count == lib->rtti.string_count;
    int from_free = 0;
    if (reuse) {
        lib->type_lo = previous->lo;
        lib->type_hi = previous->hi;
        lib->string_base = previous->string_base;
        previous->retired_epoch = 0;   /* in use again: not freed */
    } else {
        /* a range an unloaded library left, which no value holds any more, before a new one */
        (void)kqvm_dynlib_reclaim_types(reg);
        size_t lo = fresh > 0 ? dl_free_types_take(reg, fresh) : SIZE_MAX;
        if (lo != SIZE_MAX) {
            from_free = 1;
            lib->type_lo = lo;
            lib->type_hi = lo + fresh;
        } else {
            if (reg->type_next + fresh > p->capacity ||
                reg->type_next + fresh > KQVM_TYPE_TABLE_MAX) {
                return KQVM_DYNLIB_ERR_TYPES_FULL;
            }
            if (!kqvm_rtti_commit(p, reg->type_next + fresh)) {
                return KQVM_DYNLIB_ERR_OUT_OF_MEMORY;
            }
            lib->type_lo = reg->type_next;
            lib->type_hi = reg->type_next + fresh;
        }
        lib->string_base = reg->string_next;
    }
    lib->types_created = !reuse;
    {
        size_t k = lib->type_lo;
        for (size_t i = 0; i < lib->type_map_count; i++) {
            if (lib->type_map[i] == 0 && (lib->rtti.entries[i].kind != KQVM_TDK_NONE || dl_named_placeholder(lib, i))) {
                lib->type_map[i] = (kqvm_type_id_t)(k + KQVM_USER_TYPE_ID_START);
                k++;
            }
        }
    }
    if (reuse) {
        dl_retire_types(reg, lib, 0);
    } else {
        if (!from_free) {
            reg->type_next = lib->type_hi;
        }
        reg->string_next = lib->string_base + lib->rtti.string_count;
        if (!dl_new_typeset(reg, lib)) {
            if (from_free) {
                (void)dl_free_types_add(reg, lib->type_lo, lib->type_hi - lib->type_lo);
            } else {
                reg->type_next = lib->type_lo;
            }
            reg->string_next = lib->string_base;
            lib->type_lo = lib->type_hi = 0;
            return KQVM_DYNLIB_ERR_OUT_OF_MEMORY;
        }
    }

    /* Pass 2: copy the fresh types, translated (not on a reuse: they are
     * already there, identical). */
    for (size_t i = 0; !reuse && i < lib->type_map_count; i++) {
        const kqvm_type_desc_t* d = &lib->rtti.entries[i];
        if (d->kind == KQVM_TDK_NONE) {
            continue;
        }
        size_t g = (size_t)lib->type_map[i] - KQVM_USER_TYPE_ID_START;
        if (g < lib->type_lo || g >= lib->type_hi) {
            /* mapped onto one of the program's own types: one the program took from this
             * library when it was linked has no written name of its own -- it gets the
             * library's, once (read by any actor: KQVM_RTTI_WRITTEN) */
            if (d->written_idx != 0 && g < KQVM_RTTI_COMMITTED(p) && KQVM_RTTI_WRITTEN(&p->entries[g]) == 0) {
                KQVM_RTTI_WRITTEN_SET(&p->entries[g], dl_map_name(reg, lib, d->written_idx));
            }
            continue;
        }
        uint32_t generation = p->entries[g].generation;   /* a freed entry taken again keeps its count */
        if (!dl_copy_desc(reg, lib, d, &p->entries[g])) {
            dl_release_types(reg, lib, 1);
            return KQVM_DYNLIB_ERR_OUT_OF_MEMORY;
        }
        p->entries[g].generation = generation;
    }

    /* The library's own tables now speak the program's ids too: its
     * functions' locals and return types, its globals. */
    for (size_t f = 0; f < lib->rtti.function_count; f++) {
        kqvm_function_desc_t* fn = &lib->rtti.functions[f];
        fn->return_type_id = dl_map_type(lib, (kqvm_type_id_t)fn->return_type_id);
        for (uint32_t k = 0; k < fn->local_count; k++) {
            fn->locals[k].type_id = dl_map_type(lib, fn->locals[k].type_id);
        }
    }
    for (size_t g = 0; g < lib->rtti.global_count; g++) {
        lib->rtti.globals[g].type_id = dl_map_type(lib, lib->rtti.globals[g].type_id);
    }
    if (!dl_share_module_globals(reg, lib)) {
        return KQVM_DYNLIB_ERR_API;
    }

    if (!reuse) {
        /* a freed range taken again lies below facts_count: its old facts are not read while its
         * new ones are computed -- every getter computes from the descriptors above facts_count */
        size_t facts_had = KQVM_RTTI_FACTS(p);
        if (from_free && facts_had > lib->type_lo) {
            KQVM_RTTI_FACTS_SET(p, lib->type_lo);
        }
        kqvm_rtti_compute_facts_range(p, lib->type_lo, lib->type_hi);
        if (KQVM_RTTI_FACTS(p) < facts_had) {
            KQVM_RTTI_FACTS_SET(p, facts_had);
        }
        dl_index_range(reg, lib->type_lo, lib->type_hi);
    }
    /* Its classes in the program's table, their parents mapped: each fills the slots of its
     * interfaces, wherever they and its bases come from. */
    char why[512];
    if (!kqvm_rtti_interfaces_filled(p, lib->type_lo, lib->type_hi, why, sizeof(why))) {
        snprintf(reg->error_detail, sizeof(reg->error_detail), "%s: %s",
                 lib->path != NULL ? kqvm_meta_base_name(lib->path) : "library", why);
        return KQVM_DYNLIB_ERR_API;
    }
    return KQVM_DYNLIB_OK;
}

kqvm_dynlib_t* kqvm_dynlib_owner_of(const kqvm_dynlib_registry_t* reg, kqvm_type_id_t id) {
    if (reg == NULL || id < KQVM_USER_TYPE_ID_START) {
        return NULL;
    }
    size_t idx = (size_t)id - KQVM_USER_TYPE_ID_START;
    const kqvm_dynlib_view_t* v = kqvm_dynlib_loaded(reg);   /* any actor asks */
    for (size_t i = 0; v != NULL && i < v->count; i++) {
        kqvm_dynlib_t* lib = v->libs[i];
        if (lib != NULL && idx >= lib->type_lo && idx < lib->type_hi) {
            return lib;
        }
    }
    return NULL;
}

kqvm_type_id_t kqvm_dynlib_map_type(const kqvm_dynlib_t* lib, kqvm_type_id_t id) {
    return dl_map_type(lib, id);
}

kqvm_type_id_t kqvm_dynlib_type_by_name(const kqvm_dynlib_t* lib, const char* name) {
    kqvm_type_id_t local = kqvm_rtti_find_type_by_name(&lib->rtti, name);
    if (local == 0) {
        return 0;
    }
    return dl_map_type(lib, local);
}

uint64_t kqvm_dynlib_function_by_name(const kqvm_dynlib_registry_t* reg, const char* name) {
    for (size_t i = 0; i < reg->lib_count; i++) {
        const kqvm_function_desc_t* fn = kqvm_rtti_find_function_by_name(&reg->libs[i]->rtti, name);
        if (fn != NULL) {
            return KQVM_CODE_ADDR(reg->libs[i]->id, fn->start_offset);
        }
    }
    return 0;
}

/* ---- Load ---------------------------------------------------------------- */

static int dl_registry_add(kqvm_dynlib_registry_t* reg, kqvm_dynlib_t* lib) {
    if (reg->lib_count == reg->lib_capacity) {
        size_t cap = reg->lib_capacity == 0 ? 4 : reg->lib_capacity * 2;
        kqvm_dynlib_t** grown = (kqvm_dynlib_t**)pal_alloc(sizeof(kqvm_dynlib_t*) * cap);
        if (grown == NULL) {
            return 0;
        }
        if (reg->lib_count > 0) {
            memcpy(grown, reg->libs, sizeof(kqvm_dynlib_t*) * reg->lib_count);
        }
        if (reg->libs) pal_free(reg->libs);
        reg->libs = grown;
        reg->lib_capacity = cap;
    }
    reg->libs[reg->lib_count++] = lib;
    if (!dl_publish_libs(reg)) {
        reg->lib_count--;
        return 0;
    }
    return 1;
}

/* _resolve_imports: the library's own export first (a self-reference),
 * then its named library, else any library; a STRONG miss fails the load,
 * a WEAK one stays 0. */
static kqvm_dynlib_status_t dl_resolve_imports(kqvm_dynlib_registry_t* reg, kqvm_dynlib_t* lib) {
    for (size_t i = 0; i < lib->import_count; i++) {
        kqvm_dynlib_import_t* m = &lib->imports[i];
        const kqvm_dynlib_export_t* own = kqvm_dynlib_find_export(lib, m->name);
        if (own != NULL) {
            m->resolved_address = kqvm_dynlib_export_address(lib, own);
            continue;
        }
        uint64_t addr = 0;
        if (kqvm_dynlib_resolve_symbol(reg, m->name, m->lib_name, &addr, NULL, NULL)) {
            m->resolved_address = addr;
        } else if (m->binding == KQVM_DYNBIND_STRONG) {
            return KQVM_DYNLIB_ERR_SYMBOL;
        } else {
            m->resolved_address = 0;
        }
    }
    return KQVM_DYNLIB_OK;
}

/* _apply_relocations. The TEXT holds indexes, never addresses: no relocation
 * reaches it. DATA takes DATA_BASE_OFFSET, a pool reference the linker wrote
 * into an initialized global (a string's value) as an offset into the DATA |
 * POOL | BSS block, and TEXT_BASE_OFFSET, a global holding a
 * function (its index, made the function's reference); KPOOL
 * ones are the frame-register loader's,
 * applied once the types are imported (program.c). Any other section or kind
 * fails the load instead of being dropped silently. */
static kqvm_dynlib_status_t dl_apply_relocations(kqvm_dynlib_registry_t* reg, kqvm_dynlib_t* lib) {
    for (size_t i = 0; i < lib->reloc_count; i++) {
        const kqvm_dynlib_reloc_t* x = &lib->relocs[i];
        if (x->section == KQVM_DYNSECT_KPOOL) {
            continue;
        }
        if (x->section == KQVM_DYNSECT_DATA && x->reloc_type == KQVM_DYNRELOC_DATA_BASE_OFFSET) {
            if ((uint64_t)x->offset + 8 > lib->data_size) {
                return KQVM_DYNLIB_ERR_BAD_FORMAT;
            }
            uint8_t* word = dl_host(reg, lib->data_address + x->offset);
            int64_t stored = (int64_t)dl_read_le(word, 8);
            dl_write_le(word, lib->data_address + (uint64_t)(stored + x->addend), 8);
            continue;
        }
        if (x->section == KQVM_DYNSECT_DATA && x->reloc_type == KQVM_DYNRELOC_TEXT_BASE_OFFSET) {
            /* a global holding a function of the library (its index) or of an import: its reference */
            if ((uint64_t)x->offset + 8 > lib->data_size) {
                return KQVM_DYNLIB_ERR_BAD_FORMAT;
            }
            uint8_t* word = dl_host(reg, lib->data_address + x->offset);
            uint64_t index = dl_read_le(word, 8);
            uint64_t ref;
            if (x->symbol_idx < lib->import_count) {
                ref = lib->imports[x->symbol_idx].resolved_address;
            } else if (index <= 0xFFFFFFFFu) {
                ref = (1ull << 60) | ((uint64_t)lib->id << 32) | index;   /* KQVM_FNREF(lib, index) */
            } else {
                return KQVM_DYNLIB_ERR_BAD_FORMAT;
            }
            dl_write_le(word, ref, 8);
            continue;
        }
        return KQVM_DYNLIB_ERR_UNSUPPORTED;
    }
    return KQVM_DYNLIB_OK;
}

kqvm_dynlib_status_t kqvm_dynlib_load(kqvm_dynlib_registry_t* reg, const char* name, kqvm_dynlib_t** out);

/* The module a library is to the compatibility sections of its users (doc/format/compat.md 2):
 * its file's name without `.kqd` (`geo` for `lib/geo.kqd`), as the compiler names the library
 * it was built against. */
static void dl_compat_module(const kqvm_dynlib_t* lib, char* out, size_t out_size) {
    const char* file = lib->path != NULL ? kqvm_meta_base_name(lib->path) : kqvm_meta_base_name(lib->name);
    size_t n = strlen(file);
    if (n > 4 && kqvm_names_is_dynamic_ext(file + n - 4)) {
        n -= 4;
    }
    snprintf(out, out_size, "%.*s", (int)n, file);
}

/* Whether the section `c` depends on the library `module`. */
static int dl_compat_depends_on(const kqvm_compat_t* c, const char* module) {
    for (uint32_t i = 0; c->present && i < c->dep_count; i++) {
        if (strcmp(c->deps[i].library, module) == 0) {
            return 1;
        }
    }
    return 0;
}

/* One importer -- the program, or a loaded library -- against the library `offered`, by their
 * compatibility sections when the importer names that library (doc/format/compat.md 4.2): every
 * binary of this format has one, and a file written before it is refused by its ABI identity.
 * `name` is how a refusal names the importer. */
static int dl_check_importer(const kqvm_compat_t* compat, const char* name, const kqvm_dynlib_t* offered,
                             char* why, size_t why_size) {
    char module[256];
    dl_compat_module(offered, module, sizeof module);
    return !offered->compat.present || !dl_compat_depends_on(compat, module) ||
           kqvm_compat_check(compat, name, module, &offered->compat, why, why_size);
}

/* The API check of a library being loaded, before any of its code runs (doc/format/compat.md
 * 4.2, `koloq` specification 9.9 rule 3), both ways: what `lib` was built against among the
 * libraries already loaded (its dependencies, loaded just before), and what the loaded
 * libraries and the program were built against of `lib`. A dependency not loaded -- an
 * optional one -- is not checked. The first difference fails the load, its message in
 * reg->error_detail. */
static int dl_check_apis(kqvm_dynlib_registry_t* reg, const kqvm_dynlib_t* lib) {
    const char* file = kqvm_meta_base_name(lib->path);
    char* why = reg->error_detail;
    size_t why_size = sizeof(reg->error_detail);
    for (size_t i = 0; i < reg->lib_count; i++) {
        const kqvm_dynlib_t* other = reg->libs[i];
        const char* other_file = kqvm_meta_base_name(other->path);
        if (!dl_check_importer(&lib->compat, file, other, why, why_size) ||
            !dl_check_importer(&other->compat, other_file, lib, why, why_size)) {
            return 0;
        }
        /* a library both link in is the same library: its types are taken for the host's */
        if (!kqvm_compat_check_linked(&lib->compat, file, &other->compat, other_file, why, why_size)) {
            return 0;
        }
    }
    if (!kqvm_compat_check_linked(&lib->compat, file, &reg->program_compat, "the program", why, why_size)) {
        return 0;
    }
    return dl_check_importer(&reg->program_compat, "the program", lib, why, why_size);
}

static kqvm_dynlib_status_t dl_load_new(kqvm_dynlib_registry_t* reg, const char* name, const char* path,
                                       const uint8_t* data, size_t size, kqvm_dynlib_t** out) {
    /* The id is taken first, before the header
     * is even parsed: a found-but-malformed file still
     * consumes an id, and a library gets a smaller id than the
     * dependencies it pulls in below. */
    if (reg->next_id > KQVM_CODE_LIB_MAX_ID) {
        return KQVM_DYNLIB_ERR_OUT_OF_MEMORY;
    }
    uint32_t id = reg->next_id++;

    dl_header_t h;
    kqvm_dynlib_status_t st = dl_parse_header(data, size, &h);
    if (st != KQVM_DYNLIB_OK) {
        return st;
    }

    kqvm_dynlib_t* lib = (kqvm_dynlib_t*)pal_alloc(sizeof(kqvm_dynlib_t));
    if (lib == NULL) {
        return KQVM_DYNLIB_ERR_OUT_OF_MEMORY;
    }
    memset(lib, 0, sizeof(*lib));
    lib->name = dl_strdup(name);
    lib->path = dl_strdup(path);
    if (lib->name == NULL || lib->path == NULL) {
        dl_lib_free(lib);
        return KQVM_DYNLIB_ERR_OUT_OF_MEMORY;
    }
    kqvm_binary_file_note(&lib->file, path, size);
    lib->id = id;
    lib->ref_count = 1;
    lib->flags = h.flags;
    lib->init_offset = h.init_offset;
    lib->fini_offset = h.fini_offset;

    if ((st = dl_parse_strings(lib, data, &h)) != KQVM_DYNLIB_OK ||
        (st = dl_parse_exports(lib, data, size, &h)) != KQVM_DYNLIB_OK ||
        (st = dl_parse_imports(lib, data, size, &h)) != KQVM_DYNLIB_OK ||
        (st = dl_parse_relocs(lib, data, size, &h)) != KQVM_DYNLIB_OK ||
        (st = dl_parse_deps(lib, data, size, &h)) != KQVM_DYNLIB_OK) {
        dl_lib_free(lib);
        return st;
    }
    if (!kqvm_abi_accepts(kqvm_abi_identity(), dl_string(lib, h.abi_idx))) {
        snprintf(reg->error_detail, sizeof(reg->error_detail), "%s: built for ABI %s, this VM is %s",
                 kqvm_meta_base_name(path), dl_string(lib, h.abi_idx), kqvm_abi_identity());
        dl_lib_free(lib);
        return KQVM_DYNLIB_ERR_BAD_ABI;
    }
    if (h.meta_size > 0) {
        char why[512];
        if (!dl_section_ok(h.meta_off, h.meta_size, size) ||
            !kqvm_meta_read(data + h.meta_off, h.meta_size, &lib->meta, why, sizeof(why))) {
            snprintf(reg->error_detail, sizeof(reg->error_detail), "%s: %s", kqvm_meta_base_name(path),
                     dl_section_ok(h.meta_off, h.meta_size, size) ? why : "metadata section out of the file");
            dl_lib_free(lib);
            return KQVM_DYNLIB_ERR_BAD_FORMAT;
        }
    }
    /* Its compatibility section: malformed, or of a later version, the file is (KQVM-E203). */
    if (h.compat_size > 0 &&
        !kqvm_compat_read(data + h.compat_off, h.compat_size, &lib->compat, reg->error_detail, sizeof(reg->error_detail))) {
        dl_lib_free(lib);
        return KQVM_DYNLIB_ERR_BAD_FORMAT;
    }

    /* Dependencies first: a required one that cannot
     * be found fails this load; an optional one is skipped. */
    for (size_t i = 0; i < lib->dep_count; i++) {
        if (kqvm_dynlib_by_module(reg, lib->deps[i].name) != NULL) {
            continue;
        }
        kqvm_dynlib_t* dep = NULL;
        kqvm_dynlib_status_t ds = kqvm_dynlib_load(reg, lib->deps[i].name, &dep);
        if (ds == KQVM_DYNLIB_ERR_NOT_FOUND || ds == KQVM_DYNLIB_ERR_DENIED) {
            if (lib->deps[i].flags & 0x01u) {
                snprintf(reg->error_detail, sizeof(reg->error_detail), "%s: requires %s, found nowhere", kqvm_meta_base_name(path), lib->deps[i].name);
                dl_lib_free(lib);
                return KQVM_DYNLIB_ERR_DEPENDENCY;
            }
        } else if (ds != KQVM_DYNLIB_OK) {
            dl_lib_free(lib);
            return ds;
        }
    }

    /* The APIs: before anything is placed, so that
     * a refused library leaves nothing behind but the dependencies it
     * loaded, as any other failure here does. */
    if (!dl_check_apis(reg, lib)) {
        dl_lib_free(lib);
        return KQVM_DYNLIB_ERR_API;
    }

    /* Segments: DATA | POOL | BSS | GOT in one block of the region. */
    lib->data_size = h.data_size;
    lib->pool_size = h.pool_size;
    lib->bss_size = h.bss_size;
    lib->got_size = h.got_size;
    lib->block_size = (size_t)h.data_size + h.pool_size + h.bss_size + h.got_size;
    if (!dl_region_alloc(reg, lib->block_size, &lib->block_addr)) {
        dl_lib_free(lib);
        return KQVM_DYNLIB_ERR_REGION_FULL;
    }
    lib->data_address = lib->block_addr;
    lib->pool_address = lib->data_address + h.data_size;
    lib->bss_address = lib->pool_address + h.pool_size;
    lib->got_address = lib->bss_address + h.bss_size;
    {
        uint8_t* block = dl_host(reg, lib->block_addr);
        /* A reused range still holds a previous library's bytes: zero the
         * whole block so BSS starts at zero, as in a fresh
         * allocation. */
        memset(block, 0, lib->block_size);
        if (h.data_size > 0) memcpy(block, data + h.data_off, h.data_size);
        if (h.pool_size > 0) memcpy(block + h.data_size, data + h.pool_off, h.pool_size);
        if (h.got_size > 0) {
            memcpy(block + (size_t)h.data_size + h.pool_size + h.bss_size, data + h.got_off, h.got_size);
        }
    }

    lib->text_size = h.text_size;
    lib->text = (uint8_t*)pal_alloc(h.text_size > 0 ? h.text_size : 1);
    if (lib->text == NULL) {
        dl_region_free(reg, lib->block_addr, lib->block_size);
        dl_lib_free(lib);
        return KQVM_DYNLIB_ERR_OUT_OF_MEMORY;
    }
    if (h.text_size > 0) {
        memcpy(lib->text, data + h.text_off, h.text_size);
    }

    /* RTTI: globals at their placed addresses. */
    if (kqvm_dynlib_load_hook == NULL) {
        dl_region_free(reg, lib->block_addr, lib->block_size);
        dl_lib_free(lib);
        return KQVM_DYNLIB_ERR_UNSUPPORTED;
    }
    st = kqvm_dynlib_load_hook(reg, lib, data, size, &h, 0);
    if (st != KQVM_DYNLIB_OK) {
        dl_region_free(reg, lib->block_addr, lib->block_size);
        dl_lib_free(lib);
        return st;
    }
    if (h.debug_size > 0 && (size_t)h.debug_off + h.debug_size <= size) {
        kqvm_debug_parse(data + h.debug_off, h.debug_size, &lib->debug);
    }
    if (!dl_check_template_markers(reg, lib)) {
        dl_region_free(reg, lib->block_addr, lib->block_size);
        dl_lib_free(lib);
        return KQVM_DYNLIB_ERR_API;
    }

    if ((st = dl_import_types(reg, lib)) != KQVM_DYNLIB_OK ||
        (st = dl_resolve_imports(reg, lib)) != KQVM_DYNLIB_OK ||
        (st = dl_apply_relocations(reg, lib)) != KQVM_DYNLIB_OK) {
        dl_release_types(reg, lib, lib->types_created);
        dl_region_free(reg, lib->block_addr, lib->block_size);
        dl_lib_free(lib);
        return st;
    }
    /* The GOT holds each import's resolved address. (The reference writes
     * these into a copy that never reaches VM memory, and DL_GOT answers
     * from the import table instead; nothing reads the GOT bytes, so this
     * is not observable either way, but it is what the table is for.) */
    if ((st = kqvm_dynlib_load_hook(reg, lib, data, size, &h, 1)) != KQVM_DYNLIB_OK) {
        dl_release_types(reg, lib, lib->types_created);
        dl_region_free(reg, lib->block_addr, lib->block_size);
        dl_lib_free(lib);
        return st;
    }
    for (size_t i = 0; i < lib->import_count; i++) {
        const kqvm_dynlib_import_t* m = &lib->imports[i];
        if ((uint64_t)m->got_offset + 8 <= lib->got_size) {
            dl_write_le(dl_host(reg, lib->got_address + m->got_offset), m->resolved_address, 8);
        }
    }

    if (!dl_registry_add(reg, lib)) {
        dl_release_types(reg, lib, lib->types_created);
        dl_region_free(reg, lib->block_addr, lib->block_size);
        dl_lib_free(lib);
        return KQVM_DYNLIB_ERR_OUT_OF_MEMORY;
    }
    *out = lib;
    return KQVM_DYNLIB_OK;
}

kqvm_dynlib_status_t kqvm_dynlib_load_bytes(kqvm_dynlib_registry_t* reg, const char* name, const char* path,
                                          const uint8_t* data, size_t size, kqvm_dynlib_t** out) {
    *out = NULL;
    reg->error_detail[0] = '\0';
    if (!kqvm_dynlib_name_allowed(name)) {
        return KQVM_DYNLIB_ERR_DENIED;
    }
    kqvm_dynlib_t* existing = kqvm_dynlib_by_name(reg, name);
    if (existing != NULL) {
        existing->ref_count++;
        *out = existing;
        return KQVM_DYNLIB_OK;
    }
    return dl_load_new(reg, name, path, data, size, out);
}

kqvm_dynlib_status_t kqvm_dynlib_load(kqvm_dynlib_registry_t* reg, const char* name, kqvm_dynlib_t** out) {
    *out = NULL;
    reg->error_detail[0] = '\0';
    /* Denial wins even over a name already loaded. */
    if (!kqvm_dynlib_name_allowed(name)) {
        return KQVM_DYNLIB_ERR_DENIED;
    }
    kqvm_dynlib_t* existing = kqvm_dynlib_by_name(reg, name);
    if (existing != NULL) {
        existing->ref_count++;
        *out = existing;
        return KQVM_DYNLIB_OK;
    }
    char path[4096];
    if (!kqvm_dynlib_find(name, path, sizeof(path))) {
        return KQVM_DYNLIB_ERR_NOT_FOUND;
    }
    uint8_t* data = NULL;
    size_t size = 0;
    if (!pal_read_file(path, &data, &size)) {
        return KQVM_DYNLIB_ERR_FILE;
    }
    kqvm_dynlib_status_t st = dl_load_new(reg, name, path, data, size, out);
    pal_free(data);
    return st;
}

int kqvm_dynlib_unload(kqvm_dynlib_registry_t* reg, kqvm_dynlib_t* lib) {
    if (lib->ref_count > 0) {
        lib->ref_count--;
    }
    if (lib->ref_count > 0) {
        return 0;
    }
    for (size_t i = 0; i < reg->lib_count; i++) {
        if (reg->libs[i] == lib) {
            memmove(&reg->libs[i], &reg->libs[i + 1], sizeof(kqvm_dynlib_t*) * (reg->lib_count - i - 1));
            reg->lib_count--;
            break;
        }
    }
    /* out of memory, the actors' view still lists it: it is not freed below */
    int listed = !dl_publish_libs(reg);
    /* Its types stay described (retired): objects of them may outlive it, and a library loaded
     * later takes up again the ones it needs. An entry another library still maps -- one of
     * this one's, or one it shared -- stays live: that library goes on using it. */
    if (reg->program_rtti != NULL) {
        dl_retire_types(reg, lib, 1);
        dl_retire_taken(reg, lib);
        /* its own range waits for a census that finds no value of its types (dl_reclaim_types) */
        kqvm_dynlib_typeset_t* t = lib->path != NULL ? dl_typeset_for(reg, lib->path) : NULL;
        kqvm_frozen_region_t* region = kqvm_frozen_process_region();
        if (t != NULL && t->hi > t->lo && kqvm_frozen_epoch_now(region) != 0) {
            t->retired_epoch = kqvm_frozen_epoch_now(region);
            kqvm_frozen_request_cycle(region);
        }
    }
    reg->unload_generation++;
    dl_release_block(reg, lib->block_addr, lib->block_size);
    for (size_t b = 0; b < lib->adopted_count; b++) {
        dl_release_block(reg, lib->adopted_addr[b], lib->adopted_size[b]);
    }
    if (!listed) {
        dl_lib_free(lib);
    }
    return 1;
}

const char* kqvm_dynlib_status_name(kqvm_dynlib_status_t st) {
    switch (st) {
        case KQVM_DYNLIB_OK: return "ok";
        case KQVM_DYNLIB_ERR_NOT_FOUND: return "error[KQVM-E204]: library not found";
        case KQVM_DYNLIB_ERR_DENIED: return "error[KQVM-E205]: library not in the configured allowlist (KOLOQ_DYNLIB_ALLOWLIST)";
        case KQVM_DYNLIB_ERR_FILE: return "error[KQVM-E206]: library file unreadable";
        case KQVM_DYNLIB_ERR_BAD_FORMAT: return "error[KQVM-E207]: malformed .kqd file";
        case KQVM_DYNLIB_ERR_UNSUPPORTED: return "error[KQVM-E208]: unsupported relocation";
        case KQVM_DYNLIB_ERR_REGION_FULL: return "error[KQVM-E209]: no room left for library globals (retry with a larger --dynlib-size)";
        case KQVM_DYNLIB_ERR_SYMBOL: return "error[KQVM-E210]: required symbol not found";
        case KQVM_DYNLIB_ERR_DEPENDENCY: return "error[KQVM-E211]: required dependency not found";
        case KQVM_DYNLIB_ERR_TYPES_FULL: return "error[KQVM-E212]: no room left in the program's type table for the library's types";
        case KQVM_DYNLIB_ERR_OUT_OF_MEMORY: return "error[KQVM-E213]: out of memory";
        case KQVM_DYNLIB_ERR_API: return "compiled against another API";
        case KQVM_DYNLIB_ERR_BAD_ABI: return "error[KQVM-E214]: built for another ABI identity";
        case KQVM_DYNLIB_ERR_BAD_CODE: return "error[KQVM-E215]: code refused by the load-time verifier";
    }
    return "unknown";
}

/* ---- Lookups for the CPU -------------------------------------------------- */

void kqvm_dynlib_lock(kqvm_dynlib_registry_t* reg) {
    if (reg != NULL && reg->mutex != NULL) {
        pal_mutex_lock(reg->mutex);
    }
}

void kqvm_dynlib_unlock(kqvm_dynlib_registry_t* reg) {
    if (reg != NULL && reg->mutex != NULL) {
        pal_mutex_unlock(reg->mutex);
    }
}

