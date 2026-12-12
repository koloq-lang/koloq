/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
#ifndef KQVM_VERSION_H
#define KQVM_VERSION_H

/* The toolchain version `kqvm --version` prints. Written by build/version.sh
 * from VERSION at the root of the repository: do not edit it by hand. */
#define KQVM_VERSION "1.0.0-rc.2+b37.dev (build 37, dev)"
/* The ABI identity a binary must carry (doc/format/kqx.md): the version and the format revision. */
#define KQVM_ABI "1+f9;1.0.0-rc.2"

#endif
