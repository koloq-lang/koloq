/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* compat.h -- the compatibility section of a binary (`COMPAT`, doc/format/compat.md).
 *
 * What a binary offers -- its package's identity and its declarations, each
 * `<qualified name>#<fingerprint>` -- and what it depends on: for each library, the
 * declarations it uses. The VM compares them when it loads a dynamic library: a declaration a
 * module depends on that the library no longer offers, or offers changed, refuses the library
 * before any of its code runs. The VM reads no metadata for this.
 */
#ifndef KQVM_COMPAT_H
#define KQVM_COMPAT_H

#include <stddef.h>
#include <stdint.h>

/* The section's version this VM reads; a greater one is refused. */
#define KQVM_COMPAT_VERSION 1u
/* A string index meaning "none". */
#define KQVM_COMPAT_NONE 0xFFFFFFFFu
/* depends: bit 0 of a library's flags, the binary runs without it. */
#define KQVM_COMPAT_OPTIONAL 0x1u

/* The kinds of declaration (doc/format/compat.md 2.1). */
enum {
    KQVM_COMPAT_FUNCTION = 1,
    KQVM_COMPAT_STRUCT = 2,
    KQVM_COMPAT_ENUM = 3,
    KQVM_COMPAT_CLASS = 4,
    KQVM_COMPAT_TYPEDEF = 5,
    KQVM_COMPAT_GLOBAL = 6,
    KQVM_COMPAT_FIELD = 7,
    KQVM_COMPAT_METHOD = 8,
    KQVM_COMPAT_ENUM_VALUE = 9
};

typedef struct kqvm_compat_offer {
    uint32_t kind;
    const char* decl;           /* `<qualified name>#<fingerprint>` */
} kqvm_compat_offer_t;

typedef struct kqvm_compat_dep {
    const char* library;        /* the module's name: `core`, `net.http` */
    const char* package_name;   /* NULL when unknown */
    const char* package_version;
    uint32_t flags;
    const char** decls;         /* sorted */
    uint32_t decl_count;
} kqvm_compat_dep_t;

/* A library of `linked`, linked into the binary: its module, its package, the fingerprint of its
 * offers, the SHA-256 of its file. */
typedef struct kqvm_compat_linked {
    const char* library;
    const char* package_name;   /* NULL when unknown */
    const char* package_version;
    const char* offers;         /* 16 hexadecimal digits */
    uint8_t content[32];
} kqvm_compat_linked_t;

typedef struct kqvm_compat {
    int present;                /* 0: the binary has no section, which promises and checks nothing */
    const char* package_name;   /* NULL: none */
    const char* package_version;
    kqvm_compat_offer_t* offers; /* sorted by their declaration */
    uint32_t offer_count;
    kqvm_compat_dep_t* deps;
    uint32_t dep_count;
    kqvm_compat_linked_t* linked;
    uint32_t linked_count;
    char* strings;              /* the section's strings, each NUL-terminated, owned here */
    const char** string_at;
    uint32_t string_count;
} kqvm_compat_t;

/* Reads the section of `size` bytes at `data` into `out`, which owns copies of its strings.
 * 0 when it is malformed or of a later version, with `why` naming the fault (KQVM-E203). */
int kqvm_compat_read(const uint8_t* data, size_t size, kqvm_compat_t* out, char* why, size_t why_size);

/* Frees what kqvm_compat_read made; `c` is then empty. */
void kqvm_compat_free(kqvm_compat_t* c);

/* Whether each declaration `importer` depends on in the library of module `library` is in
 * `offered`'s offers, the same; 1 when `importer` or `offered` has no section, or does not
 * depend on that library. Otherwise 0, with `why`: the first declaration that differs -- a
 * member of a type rather than the type -- `error[KQVM-E201]: <importer_name>: compiled against
 * another API of <library> (<decl> is gone)`, or `error[KQVM-E202]: … (<kind> <decl> changed)`. */
int kqvm_compat_check(const kqvm_compat_t* importer, const char* importer_name, const char* library,
                     const kqvm_compat_t* offered, char* why, size_t why_size);
/* Whether the libraries `loaded` links in are those `host` links in, wherever both link the same
 * module: the same package version and the same offers. 0 at the first that differs, `why`
 * naming the module, both versions and both contents. */
int kqvm_compat_check_linked(const kqvm_compat_t* loaded, const char* loaded_name, const kqvm_compat_t* host,
                            const char* host_name, char* why, size_t why_size);

#endif /* KQVM_COMPAT_H */
