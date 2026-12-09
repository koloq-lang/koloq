/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* compat.c -- the compatibility section (`COMPAT`, doc/format/compat.md): read, and compared
 * when a dynamic library is loaded. */
#include "kqvm/compat.h"

#include <stdio.h>
#include <string.h>

#include "kqvm/pal.h"

typedef struct {
    const uint8_t* p;
    size_t left;
    int bad;
} compat_reader_t;

static uint32_t rd_u32(compat_reader_t* r) {
    if (r->bad || r->left < 4) { r->bad = 1; return 0; }
    uint32_t v = (uint32_t)r->p[0] | ((uint32_t)r->p[1] << 8) | ((uint32_t)r->p[2] << 16) | ((uint32_t)r->p[3] << 24);
    r->p += 4;
    r->left -= 4;
    return v;
}

static uint16_t rd_u16(compat_reader_t* r) {
    if (r->bad || r->left < 2) { r->bad = 1; return 0; }
    uint16_t v = (uint16_t)(r->p[0] | (r->p[1] << 8));
    r->p += 2;
    r->left -= 2;
    return v;
}

/* A string index of the section: the string, NULL for KQVM_COMPAT_NONE when `none_ok`; marks
 * the reader bad for an index out of the strings. */
static const char* rd_string(compat_reader_t* r, const kqvm_compat_t* c, int none_ok) {
    uint32_t i = rd_u32(r);
    if (r->bad) return NULL;
    if (i == KQVM_COMPAT_NONE && none_ok) return NULL;
    if (i >= c->string_count) { r->bad = 1; return NULL; }
    return c->string_at[i];
}

static void compat_fail(char* why, size_t why_size, const char* what) {
    if (why != NULL && why_size > 0) {
        snprintf(why, why_size, "error[KQVM-E203]: malformed COMPAT section: %s", what);
    }
}

void kqvm_compat_free(kqvm_compat_t* c) {
    if (c == NULL) return;
    for (uint32_t i = 0; c->deps != NULL && i < c->dep_count; i++) {
        pal_free((void*)c->deps[i].decls);
    }
    pal_free(c->deps);
    pal_free(c->linked);
    pal_free(c->offers);
    pal_free((void*)c->string_at);
    pal_free(c->strings);
    memset(c, 0, sizeof(*c));
}

int kqvm_compat_read(const uint8_t* data, size_t size, kqvm_compat_t* out, char* why, size_t why_size) {
    memset(out, 0, sizeof(*out));
    compat_reader_t r = {data, size, 0};
    uint16_t version = rd_u16(&r);
    (void)rd_u16(&r);                                   /* flags: none in this version */
    if (r.bad) { compat_fail(why, why_size, "truncated header"); return 0; }
    if (version == 0 || version > KQVM_COMPAT_VERSION) {
        if (why != NULL && why_size > 0) {
            snprintf(why, why_size, "error[KQVM-E203]: COMPAT section of version %u, this VM reads %u", (unsigned)version,
                     (unsigned)KQVM_COMPAT_VERSION);
        }
        return 0;
    }
    out->present = 1;
    /* the strings: one block, each copy NUL-terminated */
    uint32_t count = rd_u32(&r);
    if (r.bad || count > r.left / 4) { compat_fail(why, why_size, "string count"); kqvm_compat_free(out); return 0; }
    out->string_at = (const char**)pal_alloc(sizeof(char*) * (count > 0 ? count : 1));
    out->strings = (char*)pal_alloc(r.left + count + 1);
    if (out->string_at == NULL || out->strings == NULL) { compat_fail(why, why_size, "out of memory"); kqvm_compat_free(out); return 0; }
    size_t used = 0;
    for (uint32_t i = 0; i < count; i++) {
        uint32_t len = rd_u32(&r);
        if (r.bad || len > r.left) { compat_fail(why, why_size, "a string past the section's end"); kqvm_compat_free(out); return 0; }
        memcpy(out->strings + used, r.p, len);
        out->strings[used + len] = '\0';
        out->string_at[i] = out->strings + used;
        used += (size_t)len + 1;
        r.p += len;
        r.left -= len;
    }
    out->string_count = count;
    /* offers */
    out->package_name = rd_string(&r, out, 1);
    out->package_version = rd_string(&r, out, 1);
    uint32_t offers = rd_u32(&r);
    if (r.bad || offers > r.left / 8) { compat_fail(why, why_size, "offers"); kqvm_compat_free(out); return 0; }
    out->offers = (kqvm_compat_offer_t*)pal_alloc(sizeof(kqvm_compat_offer_t) * (offers > 0 ? offers : 1));
    if (out->offers == NULL) { compat_fail(why, why_size, "out of memory"); kqvm_compat_free(out); return 0; }
    for (uint32_t i = 0; i < offers; i++) {
        out->offers[i].kind = rd_u32(&r);
        out->offers[i].decl = rd_string(&r, out, 0);
        if (r.bad || (i > 0 && strcmp(out->offers[i - 1].decl, out->offers[i].decl) >= 0)) {
            compat_fail(why, why_size, r.bad ? "an offer" : "the offers are not sorted");
            kqvm_compat_free(out);
            return 0;
        }
    }
    out->offer_count = offers;
    /* depends */
    uint32_t deps = rd_u32(&r);
    if (r.bad || deps > r.left / 20) { compat_fail(why, why_size, "depends"); kqvm_compat_free(out); return 0; }
    out->deps = (kqvm_compat_dep_t*)pal_alloc(sizeof(kqvm_compat_dep_t) * (deps > 0 ? deps : 1));
    if (out->deps == NULL) { compat_fail(why, why_size, "out of memory"); kqvm_compat_free(out); return 0; }
    memset(out->deps, 0, sizeof(kqvm_compat_dep_t) * (deps > 0 ? deps : 1));
    out->dep_count = deps;
    for (uint32_t i = 0; i < deps; i++) {
        kqvm_compat_dep_t* d = &out->deps[i];
        d->library = rd_string(&r, out, 0);
        d->package_name = rd_string(&r, out, 1);
        d->package_version = rd_string(&r, out, 1);
        d->flags = rd_u32(&r);
        uint32_t n = rd_u32(&r);
        if (r.bad || n > r.left / 4) { compat_fail(why, why_size, "a library of depends"); kqvm_compat_free(out); return 0; }
        d->decls = (const char**)pal_alloc(sizeof(char*) * (n > 0 ? n : 1));
        if (d->decls == NULL) { compat_fail(why, why_size, "out of memory"); kqvm_compat_free(out); return 0; }
        for (uint32_t k = 0; k < n; k++) {
            d->decls[k] = rd_string(&r, out, 0);
            if (r.bad) { compat_fail(why, why_size, "a declaration of depends"); kqvm_compat_free(out); return 0; }
        }
        d->decl_count = n;
    }
    /* linked: absent from a section written before it */
    if (r.left >= 4) {
        uint32_t linked = rd_u32(&r);
        if (r.bad || linked > r.left / 48) { compat_fail(why, why_size, "linked"); kqvm_compat_free(out); return 0; }
        out->linked = (kqvm_compat_linked_t*)pal_alloc(sizeof(kqvm_compat_linked_t) * (linked > 0 ? linked : 1));
        if (out->linked == NULL) { compat_fail(why, why_size, "out of memory"); kqvm_compat_free(out); return 0; }
        memset(out->linked, 0, sizeof(kqvm_compat_linked_t) * (linked > 0 ? linked : 1));
        for (uint32_t i = 0; i < linked; i++) {
            kqvm_compat_linked_t* l = &out->linked[i];
            l->library = rd_string(&r, out, 0);
            l->package_name = rd_string(&r, out, 1);
            l->package_version = rd_string(&r, out, 1);
            l->offers = rd_string(&r, out, 0);
            if (r.bad || r.left < 32) { compat_fail(why, why_size, "a library of linked"); kqvm_compat_free(out); return 0; }
            memcpy(l->content, r.p, 32);
            r.p += 32;
            r.left -= 32;
        }
        out->linked_count = linked;
    }
    return 1;
}

int kqvm_compat_check_linked(const kqvm_compat_t* loaded, const char* loaded_name, const kqvm_compat_t* host,
                            const char* host_name, char* why, size_t why_size) {
    for (uint32_t i = 0; i < loaded->linked_count; i++) {
        const kqvm_compat_linked_t* a = &loaded->linked[i];
        for (uint32_t k = 0; k < host->linked_count; k++) {
            const kqvm_compat_linked_t* b = &host->linked[k];
            if (strcmp(a->library, b->library) != 0) continue;
            int same_version = (a->package_version == NULL) == (b->package_version == NULL) &&
                               (a->package_version == NULL || strcmp(a->package_version, b->package_version) == 0);
            if (same_version && strcmp(a->offers, b->offers) == 0) break;
            char ca[17], cb[17];
            for (int j = 0; j < 8; j++) {
                snprintf(ca + 2 * j, 3, "%02x", a->content[j]);
                snprintf(cb + 2 * j, 3, "%02x", b->content[j]);
            }
            snprintf(why, why_size,
                     "error[KQVM-E218]: %s links `%s` %s, %s links `%s` %s: %s (contents %s and %s): rebuild one against the other",
                     loaded_name, a->library, a->package_version != NULL ? a->package_version : "(no version)",
                     host_name, b->library, b->package_version != NULL ? b->package_version : "(no version)",
                     same_version ? "the same version, other offers" : "two versions", ca, cb);
            return 0;
        }
    }
    return 1;
}

/* The offer of exactly `decl`, by a binary search of the sorted offers. */
static const kqvm_compat_offer_t* compat_offer(const kqvm_compat_t* c, const char* decl) {
    uint32_t lo = 0, hi = c->offer_count;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        int cmp = strcmp(c->offers[mid].decl, decl);
        if (cmp == 0) return &c->offers[mid];
        if (cmp < 0) lo = mid + 1; else hi = mid;
    }
    return NULL;
}

/* The offer of the name of `decl` (before its `#`), whatever its fingerprint. */
static const kqvm_compat_offer_t* compat_offer_named(const kqvm_compat_t* c, const char* decl) {
    const char* hash = strchr(decl, '#');
    size_t n = hash != NULL ? (size_t)(hash - decl) : strlen(decl);
    for (uint32_t i = 0; i < c->offer_count; i++) {
        const char* o = c->offers[i].decl;
        if (strncmp(o, decl, n) == 0 && (o[n] == '#' || o[n] == '\0')) return &c->offers[i];
    }
    return NULL;
}

static const char* compat_kind_word(uint32_t kind) {
    switch (kind) {
        case KQVM_COMPAT_FUNCTION: return "function";
        case KQVM_COMPAT_STRUCT: return "struct";
        case KQVM_COMPAT_ENUM: return "enum";
        case KQVM_COMPAT_CLASS: return "class";
        case KQVM_COMPAT_TYPEDEF: return "typedef";
        case KQVM_COMPAT_GLOBAL: return "global";
        case KQVM_COMPAT_FIELD: return "field";
        case KQVM_COMPAT_METHOD: return "method";
        case KQVM_COMPAT_ENUM_VALUE: return "enum value";
        default: return "declaration";
    }
}

/* Whether a signature key (`_s` and 10 lowercase hexadecimal digits) ends a name at `s`, before
 * a dot or the end. */
static int compat_signature_key_at(const char* s) {
    if (s[0] != '_' || s[1] != 's') return 0;
    for (int k = 2; k < 12; k++) {
        char c = s[k];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return 0;
    }
    return s[12] == '\0' || s[12] == '.';
}

/* The name a message shows for the declaration the binary names `name`, of the library
 * `library` (compat.md 2): the source's -- the module's dots back, a member after a dot, no
 * signature key (`geo_Shape@area_s0123456789` of `geo`: `geo.Shape.area`). A name the
 * library's prefix does not start (`__init__geo`, an instance `Box<int32>`) is kept as it is. */
static void compat_readable(const char* name, const char* library, char* out, size_t size) {
    size_t lib_len = strlen(library);
    int prefixed = lib_len > 0 && strlen(name) > lib_len && name[lib_len] == '_';
    for (size_t i = 0; prefixed && i < lib_len; i++) {
        char want = library[i] == '.' ? '_' : library[i];
        if (name[i] != want) prefixed = 0;
    }
    if (!prefixed) {
        snprintf(out, size, "%s", name);
        return;
    }
    size_t n = 0;
    for (size_t i = 0; i < lib_len && n + 1 < size; i++) out[n++] = library[i];
    if (n + 1 < size) out[n++] = '.';
    for (const char* p = name + lib_len + 1; *p != '\0' && n + 1 < size;) {
        if (compat_signature_key_at(p)) {
            p += 12;
            continue;
        }
        out[n++] = *p == '@' ? '.' : *p;
        p++;
    }
    out[n] = '\0';
}

int kqvm_compat_check(const kqvm_compat_t* importer, const char* importer_name, const char* library,
                     const kqvm_compat_t* offered, char* why, size_t why_size) {
    if (importer == NULL || offered == NULL || !importer->present || !offered->present || library == NULL) {
        return 1;
    }
    for (uint32_t i = 0; i < importer->dep_count; i++) {
        const kqvm_compat_dep_t* d = &importer->deps[i];
        if (strcmp(d->library, library) != 0) continue;
        /* the first declaration not offered as it is -- or, when a member of it fails too, that
         * member: a class whose field changed differs by its text, and the field says why */
        char name[512] = "";
        const kqvm_compat_offer_t* changed = NULL;
        int failed = 0;
        for (uint32_t k = 0; k < d->decl_count; k++) {
            const char* decl = d->decls[k];
            if (compat_offer(offered, decl) != NULL) continue;
            const char* hash = strchr(decl, '#');
            size_t len = hash != NULL ? (size_t)(hash - decl) : strlen(decl);
            char this_name[512];
            snprintf(this_name, sizeof this_name, "%.*s", (int)len, decl);
            size_t n = strlen(name);
            if (!failed || (strncmp(this_name, name, n) == 0 && this_name[n] == '.')) {
                snprintf(name, sizeof name, "%s", this_name);
                changed = compat_offer_named(offered, decl);
                if (failed) break;   /* a member of the declaration first refused */
                failed = 1;
            }
        }
        if (failed) {
            if (why != NULL && why_size > 0) {
                char shown[512];
                compat_readable(name, library, shown, sizeof shown);
                if (changed != NULL) {
                    snprintf(why, why_size, "error[KQVM-E202]: %s: compiled against another API of %s (%s %s changed)",
                             importer_name, library, compat_kind_word(changed->kind), shown);
                } else {
                    snprintf(why, why_size, "error[KQVM-E201]: %s: compiled against another API of %s (%s is gone)",
                             importer_name, library, shown);
                }
            }
            return 0;
        }
    }
    return 1;
}
