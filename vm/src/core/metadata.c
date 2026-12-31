/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* The API records of a metadata section: see include/kqvm/metadata.h.
 *
 * Every record is framed (doc/format/kqo.md section 5): its tag, its length,
 * then its content. The VM keeps the API records (api_data, api_index_data)
 * and steps over every other one by its length, a tag it does not know
 * included: a record added, or a record grown at its end, by a newer
 * toolchain is skipped, never misread. A content that runs past its length,
 * or a length past the section, is malformed.
 */
#include "kqvm/metadata.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "kqvm/pal.h"

/* The record tags this reader uses (doc/format/kqo.md section 5); the others are skipped. */
enum { TAG_MODULE = 13, TAG_TERMINATOR = 15, TAG_PACKAGE = 18, TAG_API = 20, TAG_API_INDEX = 21, TAG_BUS = 23 };

typedef struct meta_reader {
    const unsigned char* data;
    size_t size;
    size_t pos;
    int error;
    char* why;
    size_t why_size;
    kqvm_meta_t* out;
    const char* context; /* the record a fault is told in (`bus_data: `), or NULL */
} meta_reader_t;

static int meta_fail(meta_reader_t* r, const char* reason) {
    if (!r->error && r->why != NULL && r->why_size > 0) {
        snprintf(r->why, r->why_size, "metadata: %s%s at byte %zu", r->context != NULL ? r->context : "", reason, r->pos);
    }
    r->error = 1;
    return 0;
}

static uint64_t meta_le(meta_reader_t* r, size_t n) {
    if (r->error || r->size - r->pos < n) {
        meta_fail(r, "truncated");
        return 0;
    }
    uint64_t v = 0;
    for (size_t i = 0; i < n; i++) {
        v |= (uint64_t)r->data[r->pos + i] << (8 * i);
    }
    r->pos += n;
    return v;
}

/* A `str`: a u32 length and its bytes. Kept as a NUL-terminated copy when
 * `keep` is not NULL. */
static int meta_text(meta_reader_t* r, char** keep) {
    uint32_t len = (uint32_t)meta_le(r, 4);
    if (r->error || r->size - r->pos < len) {
        return meta_fail(r, "string truncated");
    }
    if (keep != NULL) {
        char* s = (char*)pal_alloc((size_t)len + 1);
        if (s == NULL) {
            return meta_fail(r, "out of memory");
        }
        memcpy(s, r->data + r->pos, len);
        s[len] = '\0';
        *keep = s;
    }
    r->pos += len;
    return 1;
}

static int meta_grow(void** items, size_t count, size_t* capacity, size_t elem) {
    if (count < *capacity) {
        return 1;
    }
    size_t cap = *capacity == 0 ? 8 : *capacity * 2;
    void* bigger = pal_alloc(cap * elem);
    if (bigger == NULL) {
        return 0;
    }
    if (*items != NULL) {
        memcpy(bigger, *items, count * elem);
        pal_free(*items);
    }
    *items = bigger;
    *capacity = cap;
    return 1;
}

static int meta_api(meta_reader_t* r, size_t* capacity) {
    kqvm_meta_t* m = r->out;
    if (!meta_grow((void**)&m->apis, m->api_count, capacity, sizeof(kqvm_meta_api_t))) {
        return meta_fail(r, "out of memory");
    }
    kqvm_meta_api_t* f = &m->apis[m->api_count++];
    memset(f, 0, sizeof(*f));
    if (!meta_text(r, &f->library) || !meta_text(r, NULL)) { /* library, fingerprint */
        return 0;
    }
    uint16_t count = (uint16_t)meta_le(r, 2);
    if (r->error) {
        return 0;
    }
    f->items = (char**)pal_alloc((count > 0 ? count : 1) * sizeof(char*));
    if (f->items == NULL) {
        return meta_fail(r, "out of memory");
    }
    memset(f->items, 0, (count > 0 ? count : 1) * sizeof(char*));
    for (uint16_t i = 0; i < count; i++) {
        if (!meta_text(r, &f->items[i])) {
            return 0;
        }
        f->item_count = (size_t)i + 1;
    }
    return 1;
}

static int meta_index(meta_reader_t* r) {
    kqvm_meta_t* m = r->out;
    if (m->has_index) {
        return meta_fail(r, "two api_index_data records");
    }
    uint16_t count = (uint16_t)meta_le(r, 2);
    if (r->error) {
        return 0;
    }
    size_t n = count > 0 ? count : 1;
    m->index_decls = (char**)pal_alloc(n * sizeof(char*));
    m->index_kinds = (char**)pal_alloc(n * sizeof(char*));
    if (m->index_decls == NULL || m->index_kinds == NULL) {
        return meta_fail(r, "out of memory");
    }
    memset(m->index_decls, 0, n * sizeof(char*));
    memset(m->index_kinds, 0, n * sizeof(char*));
    m->has_index = 1;
    for (uint16_t i = 0; i < count; i++) {
        if (!meta_text(r, &m->index_kinds[i]) || !meta_text(r, &m->index_decls[i])) {
            return 0;
        }
        m->index_count = (size_t)i + 1;
    }
    return 1;
}

/* A `package_data` record: the name and the version of the first one (each unit of a program
 * carries it); the checksum is not kept. */
static int meta_package(meta_reader_t* r) {
    kqvm_meta_t* m = r->out;
    if (m->package_name != NULL) {
        return 1;
    }
    return meta_text(r, &m->package_name) && meta_text(r, &m->package_version);
}

/* Appends `len` bytes of `s` to the text `*buf` holds (`*used` of `*cap` bytes), kept NUL-ended. */
static int meta_append(char** buf, size_t* used, size_t* cap, const char* s, size_t len) {
    if (*used + len + 1 > *cap) {
        size_t bigger = *cap == 0 ? 64 : *cap;
        while (*used + len + 1 > bigger) {
            bigger *= 2;
        }
        char* grown = (char*)pal_alloc(bigger);
        if (grown == NULL) {
            return 0;
        }
        if (*buf != NULL) {
            memcpy(grown, *buf, *used);
            pal_free(*buf);
        }
        *buf = grown;
        *cap = bigger;
    }
    memcpy(*buf + *used, s, len);
    *used += len;
    (*buf)[*used] = '\0';
    return 1;
}

/* A `str` of a `bus_data` record, kept: none of the bytes `lang.vm.bus_names()` splits its
 * text on (tab, line feed, comma) nor a NUL, which would cut it short. */
static int meta_bus_text(meta_reader_t* r, char** keep) {
    size_t from = r->pos + 4;
    if (!meta_text(r, keep)) {
        return 0;
    }
    for (size_t i = from; i < r->pos; i++) {
        unsigned char c = r->data[i];
        if (c == '\t' || c == '\n' || c == ',' || c == '\0') {
            if (keep != NULL) {
                pal_free(*keep);
                *keep = NULL;
            }
            r->pos = i;
            return meta_fail(r, "a name, a kind or a contract holds a tab, a line feed, a comma or a NUL");
        }
    }
    return 1;
}

/* A `bus_data` record: the names a program declares, kept as `lang.vm` gives them, one line
 * `name\tkind\tcontract,contract` per name, the lines joined by `\n`; none for a count of 0.
 * A fault met within it is told as the record's: `bus_data: ...`. */
static int meta_bus(meta_reader_t* r) {
    kqvm_meta_t* m = r->out;
    if (m->has_bus) {
        return meta_fail(r, "two bus_data records");
    }
    m->has_bus = 1;
    char* text = NULL;
    size_t used = 0;
    size_t cap = 0;
    int ok = meta_append(&text, &used, &cap, "", 0);
    const char* outer = r->context;
    r->context = "bus_data: ";
    uint16_t count = (uint16_t)meta_le(r, 2);
    for (uint16_t i = 0; ok && !r->error && i < count; i++) {
        char* name = NULL;
        char* kind = NULL;
        if (!meta_bus_text(r, &name) || !meta_bus_text(r, &kind)) {
            pal_free(name);
            pal_free(kind);
            break;
        }
        ok = (i == 0 || meta_append(&text, &used, &cap, "\n", 1)) && meta_append(&text, &used, &cap, name, strlen(name)) &&
             meta_append(&text, &used, &cap, "\t", 1) && meta_append(&text, &used, &cap, kind, strlen(kind)) &&
             meta_append(&text, &used, &cap, "\t", 1);
        pal_free(name);
        pal_free(kind);
        uint16_t contracts = (uint16_t)meta_le(r, 2);
        for (uint16_t c = 0; ok && !r->error && c < contracts; c++) {
            char* contract = NULL;
            if (!meta_bus_text(r, &contract)) {
                break;
            }
            ok = (c == 0 || meta_append(&text, &used, &cap, ",", 1)) && meta_append(&text, &used, &cap, contract, strlen(contract));
            pal_free(contract);
        }
    }
    m->bus_names = text;
    if (!ok) {
        r->context = outer;
        return meta_fail(r, "out of memory");
    }
    /* Read whole: the names a program may publish, never grown at its end. */
    if (!r->error && r->pos != r->size) {
        meta_fail(r, "bytes past the names");
    }
    r->context = outer;
    return !r->error;
}

/* One record, after its tag: its length, then its content. The VM reads only the API records;
 * every other one, known or not, is skipped by its length. A known record is read within its
 * length, and what its content holds past what this reader knows is skipped: a record may
 * grow at its end. */
/* A `module_data` record: its name, kept once. */
static int meta_module(meta_reader_t* r) {
    kqvm_meta_t* m = r->out;
    char* name = NULL;
    if (!meta_text(r, &name)) {
        return 0;
    }
    for (size_t i = 0; i < m->module_count; i++) {
        if (strcmp(m->modules[i], name) == 0) {
            pal_free(name);
            return 1;
        }
    }
    size_t cap = m->module_count;   /* grown one at a time: a library defines few modules */
    char** grown = (char**)pal_alloc((cap + 1) * sizeof(char*));
    if (grown == NULL) {
        pal_free(name);
        return meta_fail(r, "out of memory");
    }
    if (m->modules != NULL) {
        memcpy(grown, m->modules, cap * sizeof(char*));
        pal_free(m->modules);
    }
    grown[cap] = name;
    m->modules = grown;
    m->module_count = cap + 1;
    return 1;
}

static int meta_record(meta_reader_t* r, uint16_t tag, size_t* api_capacity) {
    uint32_t length = (uint32_t)meta_le(r, 4);
    if (r->error) {
        return 0;
    }
    if (r->size - r->pos < length) {
        return meta_fail(r, "record runs past the section");
    }
    size_t end = r->pos + length;
    if (tag == TAG_API || tag == TAG_API_INDEX || tag == TAG_MODULE || tag == TAG_PACKAGE || tag == TAG_BUS) {
        size_t outer = r->size;
        r->size = end; /* a content that runs past its length is truncated */
        int ok = tag == TAG_API       ? meta_api(r, api_capacity)
                 : tag == TAG_MODULE  ? meta_module(r)
                 : tag == TAG_PACKAGE ? meta_package(r)
                 : tag == TAG_BUS     ? meta_bus(r)
                                      : meta_index(r);
        r->size = outer;
        if (!ok) {
            return 0;
        }
    }
    r->pos = end;
    return 1;
}

static int meta_cmp_text(const void* a, const void* b) {
    return strcmp(*(char* const*)a, *(char* const*)b);
}

/* Sorts the index by declaration, keeping each kind with its declaration. */
static int meta_sort_index(kqvm_meta_t* m) {
    if (m->index_count < 2) {
        return 1;
    }
    char** pairs = (char**)pal_alloc(m->index_count * 2 * sizeof(char*));
    if (pairs == NULL) {
        return 0;
    }
    for (size_t i = 0; i < m->index_count; i++) {
        pairs[2 * i] = m->index_decls[i];
        pairs[2 * i + 1] = m->index_kinds[i];
    }
    qsort(pairs, m->index_count, 2 * sizeof(char*), meta_cmp_text);
    for (size_t i = 0; i < m->index_count; i++) {
        m->index_decls[i] = pairs[2 * i];
        m->index_kinds[i] = pairs[2 * i + 1];
    }
    pal_free(pairs);
    return 1;
}

int kqvm_meta_read(const unsigned char* section, size_t size, kqvm_meta_t* out, char* why, size_t why_size) {
    memset(out, 0, sizeof(*out));
    if (why != NULL && why_size > 0) {
        why[0] = '\0';
    }
    if (size == 0) {
        return 1;
    }
    meta_reader_t r;
    memset(&r, 0, sizeof(r));
    r.data = section;
    r.size = size;
    r.why = why;
    r.why_size = why_size;
    r.out = out;

    /* The block header (doc/format/kqo.md section 4). */
    uint16_t block_type = (uint16_t)meta_le(&r, 2);
    uint8_t version = (uint8_t)meta_le(&r, 1);
    uint8_t sequence = (uint8_t)meta_le(&r, 1);
    uint32_t payload = (uint32_t)meta_le(&r, 4);
    uint32_t blocks = 1;
    if (sequence == 0xFF) {
        uint32_t optional = (uint32_t)meta_le(&r, 4);
        if (optional > 0) {
            blocks = optional;
        }
    }
    if (!r.error && (block_type != 1 || version != 1)) {
        meta_fail(&r, "not a metadata block");
    }
    size_t base = r.pos;
    if (!r.error && size - base < payload) {
        meta_fail(&r, "payload truncated");
    }
    size_t api_capacity = 0;
    for (uint32_t b = 0; b < blocks && !r.error; b++) {
        while (!r.error) {
            uint16_t tag = (uint16_t)meta_le(&r, 2);
            if (r.error || tag == TAG_TERMINATOR) {
                break;
            }
            meta_record(&r, tag, &api_capacity);
        }
        size_t pad = (8 - (r.pos - base) % 8) % 8;
        for (size_t i = 0; i < pad && !r.error; i++) {
            if (meta_le(&r, 1) != 0) {
                meta_fail(&r, "non-zero padding");
            }
        }
    }
    if (!r.error && r.pos != base + payload) {
        meta_fail(&r, "the last block does not end the payload");
    }
    if (!r.error && !meta_sort_index(out)) {
        meta_fail(&r, "out of memory");
    }
    if (r.error) {
        kqvm_meta_destroy(out);
        return 0;
    }
    return 1;
}

void kqvm_meta_destroy(kqvm_meta_t* m) {
    for (size_t i = 0; i < m->api_count; i++) {
        kqvm_meta_api_t* f = &m->apis[i];
        pal_free(f->library);
        for (size_t k = 0; k < f->item_count; k++) {
            pal_free(f->items[k]);
        }
        pal_free(f->items);
    }
    pal_free(m->apis);
    for (size_t i = 0; i < m->index_count; i++) {
        pal_free(m->index_decls[i]);
        pal_free(m->index_kinds[i]);
    }
    pal_free(m->index_decls);
    pal_free(m->index_kinds);
    for (size_t i = 0; i < m->module_count; i++) {
        pal_free(m->modules[i]);
    }
    pal_free(m->modules);
    pal_free(m->package_name);
    pal_free(m->package_version);
    pal_free(m->bus_names);
    memset(m, 0, sizeof(*m));
}

/* Whether `name` starts at `at` with the module `mod` (its dots as `_`) followed by `_`. */
static int meta_module_prefix(const char* at, const char* mod) {
    size_t i = 0;
    for (; mod[i] != '\0'; i++) {
        char c = mod[i] == '.' ? '_' : mod[i];
        if (at[i] != c) {
            return 0;
        }
    }
    return at[i] == '_';
}

int kqvm_meta_names_own_type(const kqvm_meta_t* m, const char* name) {
    if (m == NULL || name == NULL) {
        return 0;
    }
    for (size_t k = 0; k < m->module_count; k++) {
        /* the type itself, or a generic's argument: after `<` or `,` */
        for (const char* p = name; *p != '\0'; p++) {
            if ((p == name || p[-1] == '<' || p[-1] == ',' || p[-1] == ' ') && meta_module_prefix(p, m->modules[k])) {
                return 1;
            }
        }
    }
    return 0;
}

const char* kqvm_meta_base_name(const char* path) {
    const char* base = path;
    for (const char* p = path; *p != '\0'; p++) {
        if (*p == '/' || *p == '\\') {
            base = p + 1;
        }
    }
    return base;
}

