/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* `resources`'s host (0x1E01-0x1E04): whether a host serves this process's package
 * resources, and its three answers -- a resource's size or kind, a range of its bytes, the
 * entries of a directory. The host is attached by the embedder (include/kqvm/resource_host.h),
 * never by Koloq code; `resources` checks the names it hands over. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "kqvm/cpu.h"
#include "kqvm/native.h"
#include "kqvm/opcode.h"
#include "kqvm/pal.h"
#include "kqvm/resource_host.h"

#define KQVM_NATIVE_ID_RESOURCE_HOST_ATTACHED 0x1E01u
#define KQVM_NATIVE_ID_RESOURCE_HOST_STAT 0x1E02u
#define KQVM_NATIVE_ID_RESOURCE_HOST_READ 0x1E03u
#define KQVM_NATIVE_ID_RESOURCE_HOST_LIST 0x1E04u

/* Set before the program runs and cleared after it stops: read without a lock. */
static kqvm_resource_host_t g_host;
static int g_attached = 0;

int kqvm_resource_host_attach(const kqvm_resource_host_t* host) {
    if (g_attached || host == NULL || host->stat == NULL || host->read == NULL || host->list == NULL) {
        return 0;
    }
    g_host = *host;
    g_attached = 1;
    return 1;
}

void kqvm_resource_host_detach(void) {
    g_attached = 0;
    memset(&g_host, 0, sizeof g_host);
}

int kqvm_resource_host_is_attached(void) {
    return g_attached;
}

int64_t kqvm_resource_host_read_range(const char* package, const char* rel, int64_t offset, void* buf, int64_t length) {
    if (!g_attached || offset < 0 || length < 0) {
        return -1;
    }
    return length == 0 ? 0 : g_host.read(g_host.ctx, package, rel, offset, (uint8_t*)buf, length);
}

/* ---- The VM's own host: a directory served as a cluster serves a package's files ---- */

/* `<root>/<package>/<rel>` (`<root>/<package>` for ""), a fresh string; NULL without memory. */
static char* kqvm_resource_dir_path(void* ctx, const char* package, const char* rel) {
    const char* root = (const char*)ctx;
    size_t cap = strlen(root) + strlen(package) + strlen(rel) + 3;
    char* path = (char*)pal_alloc(cap);
    if (path != NULL) {
        snprintf(path, cap, rel[0] != '\0' ? "%s/%s/%s" : "%s/%s", root, package, rel);
    }
    return path;
}

static int64_t kqvm_resource_dir_stat(void* ctx, const char* package, const char* rel) {
    char* path = kqvm_resource_dir_path(ctx, package, rel);
    if (path == NULL) {
        return KQVM_RESOURCE_ERROR;
    }
    pal_file_info_t info;
    int64_t out = KQVM_RESOURCE_ABSENT;
    if (pal_file_info(path, 1, &info)) {
        if (info.type == PAL_FILE_TYPE_DIRECTORY) {
            out = KQVM_RESOURCE_DIRECTORY;
        } else if (info.type == PAL_FILE_TYPE_FILE) {
            out = info.size;
        }
    }
    pal_free(path);
    return out;
}

static int64_t kqvm_resource_dir_read(void* ctx, const char* package, const char* rel, int64_t offset, uint8_t* buf,
                                     int64_t length) {
    char* path = kqvm_resource_dir_path(ctx, package, rel);
    if (path == NULL) {
        return -1;
    }
    FILE* fh = pal_fopen(path, "rb");
    pal_free(path);
    if (fh == NULL) {
        return -1;
    }
    long long n = length > 0 ? pal_file_read_at(fh, (uint64_t)offset, buf, (size_t)length) : 0;
    fclose(fh);
    return n < 0 ? -1 : (int64_t)n;
}

static int kqvm_resource_dir_list(void* ctx, const char* package, const char* rel,
                                 void (*each)(void* each_ctx, const char* name, int is_dir), void* each_ctx) {
    char* path = kqvm_resource_dir_path(ctx, package, rel);
    if (path == NULL) {
        return 0;
    }
    pal_dir_t* dir = pal_dir_open(path);
    if (dir == NULL) {
        pal_free(path);
        return 0;
    }
    const char* name;
    while ((name = pal_dir_next(dir)) != NULL) {
        size_t cap = strlen(path) + strlen(name) + 2;
        char* entry = (char*)pal_alloc(cap);
        int is_dir = 0;
        if (entry != NULL) {
            pal_file_info_t info;
            snprintf(entry, cap, "%s/%s", path, name);
            is_dir = pal_file_info(entry, 1, &info) && info.type == PAL_FILE_TYPE_DIRECTORY;
            pal_free(entry);
        }
        each(each_ctx, name, is_dir);
    }
    pal_dir_close(dir);
    pal_free(path);
    return 1;
}

int kqvm_resource_host_attach_directory(const char* root) {
    size_t len = root != NULL ? strlen(root) : 0;
    if (len == 0) {
        return 0;
    }
    char* copy = (char*)pal_alloc(len + 1);
    if (copy == NULL) {
        return 0;
    }
    memcpy(copy, root, len + 1);
    kqvm_resource_host_t host;
    host.stat = kqvm_resource_dir_stat;
    host.read = kqvm_resource_dir_read;
    host.list = kqvm_resource_dir_list;
    host.ctx = copy;
    if (!kqvm_resource_host_attach(&host)) {
        pal_free(copy);
        return 0;
    }
    return 1;
}

/* ---- The natives ---- */

/* A string argument as a fresh NUL-terminated copy; "" for nil; NULL without memory. */
static char* kqvm_resource_copy_string(kqvm_cpu_t* cpu, uint64_t str) {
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

/* The two first arguments, the package and the path, as copies; 0 without memory. */
static int kqvm_resource_names(kqvm_cpu_t* cpu, char** package, char** rel, size_t* delta) {
    size_t d0, d1;
    kqvm_val_t p = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_val_t r = kqvm_native_read_stack(cpu, d0, &d1);
    *delta = d0 + d1;
    *package = kqvm_resource_copy_string(cpu, p.as.u64);
    *rel = kqvm_resource_copy_string(cpu, r.as.u64);
    if (*package == NULL || *rel == NULL) {
        pal_free(*package);
        pal_free(*rel);
        return 0;
    }
    return 1;
}

/* `resource_host_attached() -> bool`: whether a host serves this process's resources. */
static int kqvm_native_resource_host_attached(kqvm_cpu_t* cpu) {
    kqvm_val_t v;
    v.tag = KQVM_TYPE_BOOL;
    v.as.u64 = g_attached ? 1u : 0u;
    kqvm_native_write_stack(cpu, 0, v);
    return 1;
}

/* `resource_host_stat(package: string, rel: string) -> int64`: the size of a file of the
 * package, -1 absent, -2 a directory, -3 when there is no host or it could not tell. */
static int kqvm_native_resource_host_stat(kqvm_cpu_t* cpu) {
    char* package;
    char* rel;
    size_t delta;
    if (!kqvm_resource_names(cpu, &package, &rel, &delta)) {
        return 0;
    }
    int64_t found = g_attached ? g_host.stat(g_host.ctx, package, rel) : KQVM_RESOURCE_ERROR;
    pal_free(package);
    pal_free(rel);
    kqvm_val_t v;
    v.tag = KQVM_TYPE_INT64;
    v.as.i64 = found;
    kqvm_native_write_stack(cpu, delta, v);
    return 1;
}

/* `resource_host_read(package: string, rel: string, offset: int64, length: int32) ->
 * array<uint8>`: at most `length` bytes of a file of the package from `offset`; fewer at the
 * end of the file, none without a host, for a negative offset or length, or an error. */
static int kqvm_native_resource_host_read(kqvm_cpu_t* cpu) {
    char* package;
    char* rel;
    size_t delta, d2, d3;
    if (!kqvm_resource_names(cpu, &package, &rel, &delta)) {
        return 0;
    }
    kqvm_val_t offset_v = kqvm_native_read_stack(cpu, delta, &d2);
    kqvm_val_t length_v = kqvm_native_read_stack(cpu, delta + d2, &d3);
    delta += d2 + d3;
    int64_t offset = offset_v.as.i64;
    int32_t length = (int32_t)length_v.as.i64;
    uint8_t* buf = g_attached && offset >= 0 && length > 0 ? (uint8_t*)pal_alloc((size_t)length) : NULL;
    size_t got = 0;
    if (buf != NULL) {
        int64_t n = g_host.read(g_host.ctx, package, rel, offset, buf, length);
        got = n > 0 ? (size_t)(n < length ? n : length) : 0;
    }
    pal_free(package);
    pal_free(rel);
    kqvm_val_t result;
    int created = kqvm_native_new_byte_array(cpu, buf, got, &result);
    pal_free(buf);
    if (!created) {
        return 0;
    }
    kqvm_native_write_stack(cpu, delta, result);
    return 1;
}

/* The entries a host lists, gathered as `name\n` (a directory's as `name/\n`). */
typedef struct {
    char* text;
    size_t len;
    size_t cap;
    int failed;
} kqvm_resource_names_t;

static void kqvm_resource_take_entry(void* ctx, const char* name, int is_dir) {
    kqvm_resource_names_t* names = (kqvm_resource_names_t*)ctx;
    size_t n = strlen(name);
    if (names->failed || n == 0 || memchr(name, '\n', n) != NULL) {
        return;
    }
    size_t need = names->len + n + 2;
    if (need > names->cap) {
        size_t cap = names->cap * 2 > need ? names->cap * 2 : need + 64;
        char* grown = (char*)pal_alloc(cap);
        if (grown == NULL) {
            names->failed = 1;
            return;
        }
        if (names->len > 0) {
            memcpy(grown, names->text, names->len);
        }
        pal_free(names->text);
        names->text = grown;
        names->cap = cap;
    }
    memcpy(names->text + names->len, name, n);
    names->len += n;
    if (is_dir) {
        names->text[names->len++] = '/';
    }
    names->text[names->len++] = '\n';
}

/* `resource_host_list(package: string, rel: string) -> string`: the entries of a directory of
 * the package, each followed by a line feed, a directory's by `/` then the line feed; ""
 * without a host or when `rel` is no directory of the package. */
static int kqvm_native_resource_host_list(kqvm_cpu_t* cpu) {
    char* package;
    char* rel;
    size_t delta;
    if (!kqvm_resource_names(cpu, &package, &rel, &delta)) {
        return 0;
    }
    kqvm_resource_names_t names = {NULL, 0, 0, 0};
    int listed = g_attached && g_host.list(g_host.ctx, package, rel, kqvm_resource_take_entry, &names);
    pal_free(package);
    pal_free(rel);
    size_t len = listed && !names.failed ? names.len : 0;
    uint64_t addr = kqvm_cpu_alloc_string_result(cpu, len > 0 ? names.text : "", len);
    pal_free(names.text);
    kqvm_native_write_stack(cpu, delta, kqvm_val_address(KQVM_TYPE_STRING, addr));
    return 1;
}

int kqvm_native_dispatch_resource(kqvm_cpu_t* cpu, uint32_t native_id) {
    switch (native_id) {
        case KQVM_NATIVE_ID_RESOURCE_HOST_ATTACHED: return kqvm_native_resource_host_attached(cpu);
        case KQVM_NATIVE_ID_RESOURCE_HOST_STAT: return kqvm_native_resource_host_stat(cpu);
        case KQVM_NATIVE_ID_RESOURCE_HOST_READ: return kqvm_native_resource_host_read(cpu);
        case KQVM_NATIVE_ID_RESOURCE_HOST_LIST: return kqvm_native_resource_host_list(cpu);
        default:
            cpu->fault_opcode = KQVM_OP_CALLN;
            cpu->status = KQVM_STATUS_FAULTED;
            return 0;
    }
}
