/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
#ifndef KQVM_CONFIG_H
#define KQVM_CONFIG_H

/* ---- Value representation -----------------------------------------------
 * 64-bit targets default to NaN-boxing: kqvm_val_t fits in one uint64_t and
 * heap objects carry an inline {type_id, gc_bits} header (types.h,
 * memory.h). 32-bit /
 * MCU targets default to a tagged union instead. Override by defining one
 * of KQVM_VALUE_REPR_NANBOX / KQVM_VALUE_REPR_TAGGED (e.g. via a compiler -D
 * flag) before this header is first included if the pointer-width default
 * is wrong for a given target.
 */
#if !defined(KQVM_VALUE_REPR_NANBOX) && !defined(KQVM_VALUE_REPR_TAGGED)
    #include <stdint.h>
    #if UINTPTR_MAX == 0xFFFFFFFFFFFFFFFFULL
        #define KQVM_VALUE_REPR_NANBOX 1
    #else
        #define KQVM_VALUE_REPR_TAGGED 1
    #endif
#endif

/* ---- Native module catalog -----------------------------------------------
 * One independent compile-time gate per native module; native.h lists
 * the id range each flag controls. All default to enabled: the
 * reference build is the full catalog, and a constrained target (MCU, a
 * sandboxed desktop build, etc.) disables what it doesn't need through
 * these flags rather than through a hardcoded platform tier baked into
 * the architecture.
 *
 * `root` (the compiler-internal map-index intrinsic backing `m[key]`) has
 * no flag here: it is not a discoverable module, it is always compiled in
 * as part of core.
 */
#ifndef KQVM_ENABLE_MATH
#define KQVM_ENABLE_MATH 1
#endif
#ifndef KQVM_ENABLE_IO
#define KQVM_ENABLE_IO 1
#endif
#ifndef KQVM_ENABLE_CONVERT
#define KQVM_ENABLE_CONVERT 1
#endif
#ifndef KQVM_ENABLE_TEXT
#define KQVM_ENABLE_TEXT 1
#endif
#ifndef KQVM_ENABLE_RANDOM
#define KQVM_ENABLE_RANDOM 1
#endif
#ifndef KQVM_ENABLE_TIME
#define KQVM_ENABLE_TIME 1
#endif
#ifndef KQVM_ENABLE_OS
#define KQVM_ENABLE_OS 1
#endif
#ifndef KQVM_ENABLE_FS
#define KQVM_ENABLE_FS 1
#endif
#ifndef KQVM_ENABLE_FS_WATCH
#define KQVM_ENABLE_FS_WATCH 1
#endif
#ifndef KQVM_ENABLE_HASH
#define KQVM_ENABLE_HASH 1
#endif
#ifndef KQVM_ENABLE_RTTI
#define KQVM_ENABLE_RTTI 1
#endif
#ifndef KQVM_ENABLE_SERIALIZE
#define KQVM_ENABLE_SERIALIZE 1
#endif
#ifndef KQVM_ENABLE_NET_TLS
#define KQVM_ENABLE_NET_TLS 1
#endif
#ifndef KQVM_ENABLE_REGEX
#define KQVM_ENABLE_REGEX 1
#endif

/* `lang.ffi` (Tier 2). Needs libffi (a call whose signature is only
 * known at run time cannot be synthesised portably) plus dlopen/dlsym. Same
 * opt-out shape as the others: a target without libffi builds with
 * -DKQVM_ENABLE_FFI=0, and every ffi id then faults cleanly on CALN. */
#ifndef KQVM_ENABLE_FFI
#define KQVM_ENABLE_FFI 1
#endif

/* `crypto` core (Tier 2). Needs OpenSSL 3.x (libcrypto) plus the
 * vendored BLAKE3 under third_party/blake3. Same opt-out reasoning as
 * KQVM_ENABLE_REGEX above: a target without OpenSSL needs
 * -DKQVM_ENABLE_CRYPTO=0 to link.
 */
#ifndef KQVM_ENABLE_CRYPTO
#define KQVM_ENABLE_CRYPTO 1
#endif

/* The digests SHA-256 and BLAKE3 with no OpenSSL, for a build where
 * KQVM_ENABLE_CRYPTO is 0 (WebAssembly): crypto_lite_natives.c answers
 * crypto.sha256 and crypto.blake3 -- the compiler's only crypto need -- and
 * every other crypto native stays unknown, faulting at its call. Off by
 * default; ignored when KQVM_ENABLE_CRYPTO is 1.
 */
#ifndef KQVM_ENABLE_CRYPTO_LITE
#define KQVM_ENABLE_CRYPTO_LITE 0
#endif

/* `net.socket` (Tier 2). Direct BSD-socket syscalls, no
 * third-party library -- the flag exists for a target that has no sockets
 * at all (a microcontroller) rather than for a missing dependency.
 */
#ifndef KQVM_ENABLE_NET
#define KQVM_ENABLE_NET 1
#endif
#ifndef KQVM_ENABLE_CRYPTO
#define KQVM_ENABLE_CRYPTO 1
#endif
#ifndef KQVM_ENABLE_SIGNAL
#define KQVM_ENABLE_SIGNAL 1
#endif
#ifndef KQVM_ENABLE_GC
#define KQVM_ENABLE_GC 1
#endif
#ifndef KQVM_ENABLE_DYNLIB
#define KQVM_ENABLE_DYNLIB 1
#endif
#ifndef KQVM_ENABLE_REFLECT
#define KQVM_ENABLE_REFLECT 1
#endif
#ifndef KQVM_ENABLE_FFI
#define KQVM_ENABLE_FFI 1
#endif
#ifndef KQVM_ENABLE_PROCESS
#define KQVM_ENABLE_PROCESS 1
#endif
#ifndef KQVM_ENABLE_COMPRESS
#define KQVM_ENABLE_COMPRESS 1
#endif
#ifndef KQVM_ENABLE_TERM
#define KQVM_ENABLE_TERM 1
#endif
#ifndef KQVM_ENABLE_UNICODE
#define KQVM_ENABLE_UNICODE 1
#endif
/* Character NAMES only (`unicode.name`, `unicode.lookup`), separately from
 * the rest of `unicode`. They are the one part of the module that is not a
 * text-processing primitive, and linked in they are 79 % of it: 1 589 257 bytes
 * of linked table for two API calls, ~64 % of the whole shipped binary. They
 * live in an external `unicode_names.dat` found through KOLOQ_STD_LIB
 * (include/kqvm/unicode_names.h), so at 1 the VM costs no flash for them and
 * loads the file only if a program actually asks for a name.
 *
 * Set to 0 for a target that has no filesystem to load it FROM -- a
 * microcontroller, where reserving is occupying and there is no file to read. The two
 * calls then report a DISTINCT status (KQVM_UNI_NAMES_NOT_BUILT) that the
 * standard library turns into its own message, rather than being confused
 * with "this code point has no name". Everything else in `unicode` --
 * normalization, categories, widths, grapheme segmentation, the 424 KB that
 * real text processing actually uses -- is unaffected. */
#ifndef KQVM_ENABLE_UNICODE_NAMES
#define KQVM_ENABLE_UNICODE_NAMES 1
#endif
#ifndef KQVM_ENABLE_SYS
#define KQVM_ENABLE_SYS 1
#endif
#ifndef KQVM_ENABLE_TZ
#define KQVM_ENABLE_TZ 1
#endif

/* `regex` (Tier 2). Unlike every Tier 1 module above, this one
 * pulls in a third-party library (PCRE2) -- so it is the first flag here
 * that a target may genuinely have to turn OFF rather than merely choose
 * to: a microcontroller target excludes `regex` outright, and any build
 * without libpcre2-8 available needs -DKQVM_ENABLE_REGEX=0 to link at all.
 */
#ifndef KQVM_ENABLE_REGEX
#define KQVM_ENABLE_REGEX 1
#endif

/* ---- The frozen region ---------------------------------------------------
 * KQVM_FROZEN_DEFAULT_REGION_SIZE is the address space the .kqx loader reserves for the values
 * `freeze` copies once and every actor reads in place, after the `.kqd` region and before the
 * heap (include/kqvm/frozen.h). `kqvm --frozen-size` overrides it. Reserved, committed block by
 * block as values are frozen: an unused region costs address space only. 0 on a target that
 * reserves nothing.
 */
/* The region's alignment and the unit of its size: the largest page of the hosts the VM runs on
 * (64 KiB: Linux on ARM64 can use it), so the addresses after it are the same on every host. */
#ifndef KQVM_FROZEN_ALIGN
#define KQVM_FROZEN_ALIGN (64u * 1024u)
#endif
#ifndef KQVM_FROZEN_DEFAULT_REGION_SIZE
#define KQVM_FROZEN_DEFAULT_REGION_SIZE (64u * 1024u * 1024u)
#endif
/* The share of the region, in percent, that the values frozen again for messages from other nodes
 * may hold while they live (`kqvm --frozen-remote-share` overrides it): a peer that sends frozen
 * values cannot fill the region this node's own `freeze` needs. */
#ifndef KQVM_FROZEN_DEFAULT_REMOTE_SHARE
#define KQVM_FROZEN_DEFAULT_REMOTE_SHARE 25u
#endif

/* ---- Dynamic libraries ---------------------------------------------------
 * KQVM_ENABLE_DYNLIB gates `.kqd` loading. KQVM_DYNLIB_DEFAULT_REGION_SIZE is
 * the default size of the region every loaded library's DATA/POOL/BSS/GOT
 * is placed in, reserved between BSS and the heap of the program's
 * globals (doc/format/kqd.md). `kqvm
 * --dynlib-size` overrides it. The arena is allocated lazily zeroed, so an
 * unused region costs address space only. 0 when dynlib is disabled: a
 * microcontroller target reserves nothing.
 */
#ifndef KQVM_ENABLE_DYNLIB
#define KQVM_ENABLE_DYNLIB 1
#endif
#ifndef KQVM_DYNLIB_DEFAULT_REGION_SIZE
#if KQVM_ENABLE_DYNLIB
#define KQVM_DYNLIB_DEFAULT_REGION_SIZE (1024u * 1024u)
#else
#define KQVM_DYNLIB_DEFAULT_REGION_SIZE 0u
#endif
#endif

/* ---- Debug build -----------------------------------------------------------
 * Selects between the release VM (`kqvm`, zero debug overhead) and the
 * DAP-capable debug VM (`kqvm-dbg`), built from the exact same source
 * (debug.h, dap.h). Never a second implementation; only this flag
 * differs between the two binaries.
 */
#ifndef KQVM_ENABLE_DEBUG
#define KQVM_ENABLE_DEBUG 0
#endif

/* Deliberately NO flag for the following: a flag that nothing in src/
 * consults changes nothing when set to 0, and a flag that cannot be
 * honoured is worse than no flag -- it advertises an option the build
 * does not have, and a constrained target is configured through exactly
 * these opt-outs.
 *
 *   KQVM_ENABLE_ACTOR -- not a module. `kqvm_cpu_t` IS the actor continuation
 *     and the main program is itself the root actor; cpu.c holds 994 actor
 *     references and the instruction set 14 actor opcodes. A VM without
 *     actors would be a different VM, not a configured one. A
 *     microcontroller target keeps actors (a cooperative scheduler); what
 *     it can simplify is SUPERVISION, which is a separate question.
 *
 *   KQVM_ENABLE_CRYPTO_{CIPHER,KDF,PKEY,SIGN,X509}, KQVM_ENABLE_NET_SOCKET --
 *     sub-modules already covered by their parent. KQVM_ENABLE_CRYPTO=0
 *     removes 61 KB and KQVM_ENABLE_NET=0 removes 21 KB, which is the
 *     granularity a constrained target needs (net.tls and crypto.*
 *     excluded by configuration). KQVM_ENABLE_NET_TLS is NOT in this list: it is real,
 *     consulted in four files, and removes 3.7 KB on its own.
 */


/* `fs` needs `io`: fs.open registers its file handle in io's own handle table
 * (kqvm_io_register_open_file, called from fs_natives.c). Stated here rather
 * than discovered as "undefined symbol _kqvm_io_register_open_file" at link
 * time, which is what KQVM_ENABLE_IO=0 alone produces.
 */
#if KQVM_ENABLE_FS && !KQVM_ENABLE_IO
#error "KQVM_ENABLE_FS=1 requires KQVM_ENABLE_IO=1 (fs.open registers its handle with io)"
#endif
#if KQVM_ENABLE_UNICODE_NAMES && !KQVM_ENABLE_UNICODE
#error "KQVM_ENABLE_UNICODE_NAMES=1 requires KQVM_ENABLE_UNICODE=1 (unicode.name/lookup are unicode natives)"
#endif


#endif /* KQVM_CONFIG_H */
