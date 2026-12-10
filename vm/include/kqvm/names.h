/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* The names the VM gives to what it reads and writes -- the extension of a dynamic library, the
 * standard library that marks a toolchain, the prefix of its environment variables, the magic tags of
 * the formats. The toolchain's library has the same table (kqtc.names). */
#ifndef KQVM_NAMES_H
#define KQVM_NAMES_H

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "kqvm/pal.h"

/* The extension of a dynamic library. */
static inline const char* kqvm_names_dynamic_ext(void) {
    return ".kqd";
}

/* Whether the four characters at `ext` are the extension of a dynamic library. */
static inline int kqvm_names_is_dynamic_ext(const char* ext) {
    return strcmp(ext, ".kqd") == 0;
}

/* The file whose presence under a prefix marks a toolchain. */
static inline const char* kqvm_names_kit_marker(void) {
    return "lib/root.kqs";
}

/* The value of the environment variable `suffix` (`STD_LIB`), KOLOQ_<suffix>; as pal_env_get
 * gives it (to free), NULL when unset. */
static inline char* kqvm_names_env_get(const char* suffix) {
    char name[96];
    snprintf(name, sizeof name, "KOLOQ_%s", suffix);
    return pal_env_get(name);
}

/* The name of the environment variable `suffix`, into `out`. */
static inline const char* kqvm_names_env_name(const char* suffix, char* out, size_t out_size) {
    snprintf(out, out_size, "KOLOQ_%s", suffix);
    return out;
}

/* Whether the `n` bytes at `p` are the magic tag `tag`. */
static inline int kqvm_names_is_magic(const void* p, const char* tag, size_t n) {
    return memcmp(p, tag, n) == 0;
}

#define KQVM_NAMES_PROGRAM_MAGIC "KQEX"
#define KQVM_NAMES_DYNAMIC_MAGIC "KQDL"
#define KQVM_NAMES_LINK_MAGIC "KQT1"
#define KQVM_NAMES_TZ_MAGIC "KQTZDAT\0"
#define KQVM_NAMES_UNI_MAGIC "KQUNAME\0"
/* serialize's value and image tags, read as little-endian u32: "KQZ1", "KQIM" */
#define KQVM_NAMES_SERIALIZE_MAGIC 0x4B515A31u
#define KQVM_NAMES_IMAGE_MAGIC 0x4B51494Du

/* The tag of a link frame, of a serialised value, of an image. */
static inline const char* kqvm_names_link_magic(void) {
    return KQVM_NAMES_LINK_MAGIC;
}
static inline uint32_t kqvm_names_serialize_magic(void) {
    return KQVM_NAMES_SERIALIZE_MAGIC;
}
static inline uint32_t kqvm_names_image_magic(void) {
    return KQVM_NAMES_IMAGE_MAGIC;
}

#endif
