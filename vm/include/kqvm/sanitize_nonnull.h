/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* Forced into the sanitizer builds on macOS (Makefile, KQVM_SANITIZER_CFLAGS): the SDK declares
 * the memory functions without `nonnull` (and memcpy as a checking macro), so UBSan's
 * nonnull-attribute check never fires there, while glibc's declarations make it fire on
 * Linux. Declared again with the attribute, a null pointer passed with a length of zero --
 * undefined in C -- is reported on macOS too. */
#ifndef KQVM_SANITIZE_NONNULL_H
#define KQVM_SANITIZE_NONNULL_H
#include <string.h>
#undef memcpy
#undef memmove
#undef memset
#undef memcmp
void* memcpy(void*, const void*, size_t) __attribute__((nonnull(1, 2)));
void* memmove(void*, const void*, size_t) __attribute__((nonnull(1, 2)));
void* memset(void*, int, size_t) __attribute__((nonnull(1)));
int memcmp(const void*, const void*, size_t) __attribute__((nonnull(1, 2)));
#endif
