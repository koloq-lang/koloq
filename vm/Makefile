# Copyright (c) 2026 Koloq contributors
# SPDX-License-Identifier: MIT OR Apache-2.0
CC ?= cc
# -O2 by default: bin/kqvm is what every conformance sweep, benchmark and
# real program run uses: a build with no optimization level would make the
# harness (bench/run_bench.py builds its own -O2 binary) and the binary
# people actually run disagree, and every measurement of it would be
# meaningless.
#
# -flto as well: the VM is split across ~40 translation units and the
# dispatch loop calls into most of them per instruction (the tagged-stack
# codec in memory.h/types.h, the RTTI predicates in rtti.c, the heap in
# memory.c), so the boundaries are exactly where the hot calls sit.
# Measured 7-8 % on every comparison row at a 28 % build-time cost, with
# no source change. `CFLAGS ?=` so a toolchain without working LTO can
# override the whole line; keep it in sync with bench/run_bench.py's own
# --c99-cflags default, which builds its own binary.
CFLAGS ?= -std=c99 -O2 -flto -Wall -Wextra -Wpedantic -Iinclude
CFLAGS += $(KQVM_EXTERN_CFLAGS)
# An append hook, for a caller that needs to add one define without restating
# the whole CFLAGS line. A command-line `CFLAGS=...` OVERRIDES the `+=` above
# and so silently drops every third-party include path -- which is why the
# per-module footprint measurement (tools/footprint.py) uses this instead.
KQVM_EXTRA_CFLAGS ?=
CFLAGS += $(KQVM_EXTRA_CFLAGS)
# gcc does not duplicate the dispatch of
# `kqvm_vm_run` -- each `NEXT()` is past its limit of 8 instructions for duplicating a computed
# `goto`, and every opcode jumps back to one shared, badly predicted dispatch (2 `jmp *` against
# 144 indirect branches under clang). At 50, under gcc on x86_64: the seven programs of
# bench/programs/compare -3.3 % (geometric mean; fib -7, loop -8, class +2 %), .text +2.8 %.
# Nothing under gcc arm64, nothing to do for clang. `make KQVM_DISPATCH_CFLAGS=` turns it off.
KQVM_CC_DEFINES := $(shell echo | $(CC) -E -dM - 2>/dev/null)
ifeq ($(findstring __clang__,$(KQVM_CC_DEFINES)),)
ifneq ($(findstring __GNUC__,$(KQVM_CC_DEFINES)),)
ifneq ($(findstring __x86_64__,$(KQVM_CC_DEFINES)),)
KQVM_DISPATCH_CFLAGS ?= --param max-goto-duplication-insns=50
endif
endif
endif
KQVM_DISPATCH_CFLAGS ?=
CFLAGS += $(KQVM_DISPATCH_CFLAGS)
# glibc declares strdup, strtok_r and struct ucred under -std=c99 only with _GNU_SOURCE; macOS
# and the BSDs declare them by default. `make KQVM_OS_CFLAGS=` turns it off.
# With it, glibc 2.43 and later define strchr, memchr, bsearch and their kin as _Generic macros
# that keep a const argument const: clang in -std=c99 -Wpedantic reports each use as a C11
# extension (gcc does not), an error under -Werror. The macros are glibc's, not this code's.
ifeq ($(shell uname -s),Linux)
ifneq ($(findstring __clang__,$(KQVM_CC_DEFINES)),)
KQVM_OS_CFLAGS ?= -D_GNU_SOURCE -Wno-c11-extensions
else
KQVM_OS_CFLAGS ?= -D_GNU_SOURCE
endif
endif
KQVM_OS_CFLAGS ?=
# gcc's -Wformat-truncation (in -Wall) warns where an snprintf may cut its output to the buffer:
# the VM's messages and names do that on purpose, and what gcc sees depends on the optimisation
# (-O1 for the sanitizers and -O3 for CMake's Release report sites -O2 -flto does not).
KQVM_CC_WARN_CFLAGS :=
# gcc's -flto alone links in one job and says so at each link ("lto-wrapper: warning: using
# serial compilation of N LTRANS jobs") when make runs without -j, as build.sh does:
# -flto=auto takes make's jobs, or the machine's. Only where CFLAGS asks for LTO.
KQVM_CC_LTO_CFLAGS :=
ifeq ($(findstring __clang__,$(KQVM_CC_DEFINES)),)
ifneq ($(findstring __GNUC__,$(KQVM_CC_DEFINES)),)
KQVM_CC_WARN_CFLAGS := -Wno-format-truncation
ifneq ($(findstring -flto,$(CFLAGS)),)
KQVM_CC_LTO_CFLAGS := -flto=auto
endif
endif
endif
CFLAGS += $(KQVM_OS_CFLAGS) $(KQVM_CC_WARN_CFLAGS) $(KQVM_CC_LTO_CFLAGS)
# `regex` is the first module here that needs a third-party
# library. Both variables are `?=` so a build can point them at whatever
# prefix its PCRE2 lives under (Homebrew keeps it out of the default
# include path), and a target without PCRE2 at all builds with
# `make KQVM_PCRE2_CFLAGS= KQVM_PCRE2_LDFLAGS= CFLAGS="... -DKQVM_ENABLE_REGEX=0"`.
# Discovery order, widest to narrowest: pkg-config if the machine has it, then
# `brew --prefix` (which answers /usr/local on an Intel Mac and /opt/homebrew on
# Apple Silicon -- hard-coding either is wrong on the other), then the Apple
# Silicon path as a last guess. On Linux the headers are on the default include
# path and an -I at a nonexistent prefix is harmless.
KQVM_PCRE2_PREFIX ?= $(shell pkg-config --variable=prefix libpcre2-8 2>/dev/null \
                      || brew --prefix pcre2 2>/dev/null \
                      || echo /opt/homebrew/opt/pcre2)
# `-isystem`, not `-I`, for every third-party include path below: it tells the
# compiler these headers are not ours, so OUR -Wall -Wextra -Wpedantic stops
# firing on THEIR code. Concretely, on a non-ARM Mac libffi's own ffi.h uses an
# anonymous union (its ARM branch does not, which is why this only shows up on
# Intel), and -Wpedantic reports it as "anonymous unions are a C11 extension" --
# a warning about a file this project must not edit, in a build whose standard
# is zero warnings. It is the same principle the vendored BLAKE3 sources already
# get by being built into their own archive, applied to headers instead of
# sources.
KQVM_PCRE2_CFLAGS ?= -isystem $(KQVM_PCRE2_PREFIX)/include
KQVM_PCRE2_LDFLAGS ?= -L$(KQVM_PCRE2_PREFIX)/lib -lpcre2-8

# `crypto`: OpenSSL 3.2 or later (OSSL_set_max_threads), plus the
# vendored portable BLAKE3 under
# third_party/blake3 (OpenSSL has no BLAKE3 at all -- see that directory's
# README.koloq.md). Same `?=` overridability as PCRE2 above; a target
# without OpenSSL builds with KQVM_OPENSSL_* emptied and
# CFLAGS="... -DKQVM_ENABLE_CRYPTO=0".
KQVM_OPENSSL_PREFIX ?= $(shell pkg-config --variable=prefix libcrypto 2>/dev/null \
                        || brew --prefix openssl@3 2>/dev/null \
                        || echo /opt/homebrew/opt/openssl@3)
KQVM_OPENSSL_CFLAGS ?= -isystem $(KQVM_OPENSSL_PREFIX)/include
# On macOS, OpenSSL is linked statically when its two static libraries are in the prefix
# (Homebrew ships them): loading libcrypto and libssl as shared libraries costs about 1.3 ms at
# every start of kqvm, a static link nothing that measures. Without them, the shared libraries.
# Linux keeps the shared libraries: a distribution's static libcrypto needs what that
# distribution built it with (zlib, zstd, brotli...); KQVM_OPENSSL_LDFLAGS links it by hand.
# The release builds give their own flags.
ifeq ($(shell uname -s),Darwin)
ifneq ($(wildcard $(KQVM_OPENSSL_PREFIX)/lib/libssl.a),)
ifneq ($(wildcard $(KQVM_OPENSSL_PREFIX)/lib/libcrypto.a),)
KQVM_OPENSSL_LDFLAGS ?= $(KQVM_OPENSSL_PREFIX)/lib/libssl.a $(KQVM_OPENSSL_PREFIX)/lib/libcrypto.a
endif
endif
endif
KQVM_OPENSSL_LDFLAGS ?= -L$(KQVM_OPENSSL_PREFIX)/lib -lcrypto -lssl
# Only the include path and the portable-path selection go into CFLAGS; the
# vendored sources themselves are built SEPARATELY, into their own archive,
# so that this project's -Wall -Wextra -Wpedantic never applies to code it
# does not own and must not edit. (Concretely: blake3.c leaves `num_cvs`
# unused once NDEBUG removes the assert that reads it, which a CMake Release
# build surfaces and an -O2 Makefile build does not. Silencing that warning
# project-wide would have hidden our own.)
KQVM_BLAKE3_CFLAGS ?= -isystem third_party/blake3 -DBLAKE3_NO_SSE2 -DBLAKE3_NO_SSE41 \
                     -DBLAKE3_NO_AVX2 -DBLAKE3_NO_AVX512 -DBLAKE3_USE_NEON=0
KQVM_BLAKE3_SRC := third_party/blake3/blake3.c third_party/blake3/blake3_dispatch.c \
                  third_party/blake3/blake3_portable.c
KQVM_BLAKE3_LIB := bin/libblake3.a

# Every third-party include path in ONE place. bin/kqvm_asan below cannot use
# $(CFLAGS) (it needs its own -O1 -g -fsanitize set instead of -O2 -flto), so
# it spells its flags out -- and the first time a dependency was added after
# that rule existed, it was the one build that stopped compiling. Anything
# that needs the external headers references this, never a fresh copy.
# libffi: on macOS the headers live inside the SDK rather than on the default
# include path, so ask xcrun rather than hard-coding a path. A target without
# libffi builds with KQVM_ENABLE_FFI=0 and needs neither.
KQVM_LIBFFI_CFLAGS ?= $(shell test -d "$$(xcrun --show-sdk-path 2>/dev/null)/usr/include/ffi" && echo -isystem "$$(xcrun --show-sdk-path)/usr/include/ffi")
KQVM_LIBFFI_LDFLAGS ?= -lffi

KQVM_EXTERN_CFLAGS := $(KQVM_PCRE2_CFLAGS) $(KQVM_OPENSSL_CFLAGS) $(KQVM_BLAKE3_CFLAGS) $(KQVM_LIBFFI_CFLAGS)

# The flags every sanitizer build shares (ASan, UBSan, TSan, the fuzzing harness). They
# cannot use $(CFLAGS) -- -O1 -g instead of -O2 -flto, since sanitizer reports need frames
# -- so they restate it here, once, with the third-party paths and the caller's
# $(KQVM_EXTRA_CFLAGS), and $(KQVM_OS_CFLAGS): a glibc build under -std=c99 needs -D_GNU_SOURCE,
# and a rule that spelled its flags out without it was the one build that stopped compiling there.
KQVM_SANITIZER_CFLAGS = -std=c99 -O1 -g -fno-omit-frame-pointer -Wall -Wextra -Wpedantic \
  -Iinclude $(KQVM_EXTERN_CFLAGS) $(KQVM_EXTRA_CFLAGS) $(KQVM_OS_CFLAGS) $(KQVM_CC_WARN_CFLAGS)
# The ASan builds stop at the first error UBSan reports (-fno-sanitize-recover): a sweep then
# sees it as a fault, on every platform, rather than a line on the error output it ignores.
# On macOS the memory functions are declared again `nonnull` (include/kqvm/sanitize_nonnull.h),
# so that UBSan reports a null pointer given with a length of zero, as glibc's do on Linux.
ifeq ($(shell uname -s),Darwin)
KQVM_SANITIZER_CFLAGS += -include include/kqvm/sanitize_nonnull.h
endif

# AddressSanitizer and UBSan, when this compiler can link them: Alpine's gcc has no libasan
# on aarch64. Without them the ASan tests are left out of `test`, which says so; the gate
# asks the same question (make -s print-KQVM_HAVE_ASAN) for its ASan sweep and leaks step.
KQVM_HAVE_ASAN := $(shell printf 'int main(void) { return 0; }\n' | \
    $(CC) -x c -fsanitize=address,undefined -o /dev/null - >/dev/null 2>&1 && echo 1)
ifeq ($(KQVM_HAVE_ASAN),1)
KQVM_ASAN_TESTS = bin/test_vm_gc_asan bin/test_vm_objects_asan
else
KQVM_ASAN_TESTS =
endif

LDFLAGS ?= -lpthread -lm -lz $(KQVM_PCRE2_LDFLAGS) $(KQVM_OPENSSL_LDFLAGS) $(KQVM_LIBFFI_LDFLAGS)

PAL_SRC := src/pal/pal_posix.c
# Every public header, as a prerequisite of every binary below.
#
# These recipes compile straight from .c to an executable with no .o files,
# so make has no way to learn about #include edges on its own: before this,
# changing a header rebuilt NOTHING. That is the same staleness that made
# `make test` necessary before running bin/test_* (see verify2.sh), except
# quieter -- a header-only change would be measured against binaries that
# predated it, and the measurement would look clean. The recipes filter
# these back out of `$^`, since the compiler must not be handed a header.
#
# bin/build-flags.h holds the compile command (compiler, CFLAGS, LDFLAGS) in a comment, rewritten
# only when it changes: every binary depends on it, so an option that changes -- in this Makefile
# (KQVM_DISPATCH_CFLAGS), on the command line or in the environment -- rebuilds them. Without it,
# a binary depends on its sources and headers only, and a pulled option change leaves the VM built
# without it, saying it is up to date. A header by name, so the recipes drop it.
KQVM_BUILD_FLAGS := $(CC) $(CFLAGS) $(LDFLAGS)
KQVM_FLAGS_STAMP := bin/build-flags.h
$(shell mkdir -p bin && printf '/* kqvm built with: %s */\n' '$(subst ','\'',$(KQVM_BUILD_FLAGS))' > $(KQVM_FLAGS_STAMP).new && { cmp -s $(KQVM_FLAGS_STAMP).new $(KQVM_FLAGS_STAMP) || mv $(KQVM_FLAGS_STAMP).new $(KQVM_FLAGS_STAMP); }; rm -f $(KQVM_FLAGS_STAMP).new)
KQVM_HEADERS := $(wildcard include/kqvm/*.h) $(KQVM_FLAGS_STAMP)
# The OpenSSL archives named in KQVM_OPENSSL_LDFLAGS (the prefix's on macOS, or given by hand): a
# prerequisite of every binary, so that `build/deps_openssl.sh` rebuilding them relinks kqvm (the
# recipes drop them from the link line: LDFLAGS says how OpenSSL is linked).
KQVM_OPENSSL_DEPS := $(wildcard $(filter %.a,$(KQVM_OPENSSL_LDFLAGS)))
KQVM_HEADERS += $(KQVM_OPENSSL_DEPS)

CORE_SRC := src/core/value.c src/core/memory.c src/core/rtti.c src/core/loader.c src/core/dynlib.c src/core/dynlib_load.c src/core/frozen.c src/core/rt_frozen.c src/core/determinism.c src/core/metadata.c src/core/compat.c src/core/timespan.c src/core/debuginfo.c src/core/deepcopy.c src/core/runtime.c src/core/io_reactor.c src/core/rt_values.c src/core/rt_objects.c src/core/rt_actors.c src/core/call_context.c src/core/rt_admin.c src/core/rt_hooks.c src/core/rt_natives.c src/core/rt_await.c src/core/rt_scheduler.c src/core/rt_signal.c src/core/rt_watch.c src/core/rt_reply.c src/core/rt_signals.c src/core/cpu.c src/core/program.c src/core/verify.c src/core/native_ids.c src/core/native_mask.c src/core/reflect_boxes.c src/core/actor_glue.c src/core/frame.c src/core/link.c src/core/rt_link.c src/core/rt_remote.c src/core/profile.c src/core/kit.c src/core/debug.c src/debug/dap_json.c src/debug/dap_server.c src/debug/dap_breakpoints.c src/debug/dap_stops.c src/debug/dap_variables.c src/debug/dap_evaluate.c src/debug/dap_memory.c src/gc/gc.c src/gc/trace.c src/gc/compact.c src/actor/actor.c src/actor/actor_config.c src/native/math_natives.c src/native/io_natives.c src/native/random_natives.c src/native/convert_natives.c src/native/text_natives.c src/native/hash_natives.c src/native/time_natives.c src/native/os_natives.c src/native/sys_natives.c src/native/signal_natives.c src/native/rtti_natives.c src/native/serialize_natives.c src/native/log_natives.c src/native/resource_natives.c src/native/vm_natives.c src/native/metrics_natives.c src/native/fs_natives.c src/native/fs_watch_natives.c src/native/compress_natives.c src/native/process_natives.c src/native/unicode_natives.c src/native/unicode_data/unicode_table_category.c src/native/unicode_data/unicode_table_width.c src/native/unicode_data/unicode_table_combining.c src/native/unicode_data/unicode_table_decimal.c src/native/unicode_data/unicode_table_decomp.c src/native/unicode_data/unicode_table_case.c src/native/unicode_names.c src/native/term_natives.c src/native/tz_natives.c src/native/gc_natives.c src/native/map_natives.c src/native/regex_natives.c src/native/crypto_natives.c src/native/crypto_adv_natives.c src/native/crypto_pkey_natives.c src/native/crypto_lite_natives.c src/native/net_natives.c src/native/tls_natives.c src/native/link_natives.c src/native/ffi_natives.c src/native/dynlib_natives.c src/native/reflect_natives.c $(KQVM_BLAKE3_LIB)


.PHONY: all test clean check-deps wasm

# `make print-CORE_SRC` echoes a variable's EXPANDED value. For any tool that
# needs this build's real file list or link line -- bench/run_bench.py builds
# its own binary from it. Text-parsing this file instead hands the compiler a
# literal `$(KQVM_PCRE2_LDFLAGS)`: only make expands its own
# variables. Asking make removes the whole class of problem: there is one
# source of truth and it is expanded by the thing that owns it.
print-%:
	@echo '$($*)'

# `all` must stay the first real target: make's default goal is whichever
# target it reads first, so a rule inserted above this line silently turns
# `make` into that rule. Adding check-deps above it did exactly that -- `make`
# checked the dependencies and built nothing, and the failure was invisible
# because nothing it printed contained the word "error".
.DEFAULT_GOAL := all

all: bin/kqvm bin/kqvm-dbg bin/koloq-launcher bin/kqvm-confine

# Diagnose the four external dependencies before a compile does it forty lines
# in with "pcre2.h: No such file or directory". Run by build/build.sh, and
# worth running by hand on a machine the VM has never been built on. The flags
# are passed through so the probe and the build agree on where to look --
# there is one source of truth for that, and it is above.
check-deps:
	@CC="$(CC)" \
	 KQVM_PCRE2_CFLAGS="$(KQVM_PCRE2_CFLAGS)" KQVM_PCRE2_LDFLAGS="$(KQVM_PCRE2_LDFLAGS)" \
	 KQVM_OPENSSL_CFLAGS="$(KQVM_OPENSSL_CFLAGS)" KQVM_OPENSSL_LDFLAGS="$(KQVM_OPENSSL_LDFLAGS)" \
	 KQVM_LIBFFI_CFLAGS="$(KQVM_LIBFFI_CFLAGS)" KQVM_LIBFFI_LDFLAGS="$(KQVM_LIBFFI_LDFLAGS)" \
	 bash tools/check_deps.sh

# Release: KQVM_ENABLE_DEBUG=0 (kqvm_config.h default) -- debug hook seams
# compile to nothing.
# Vendored BLAKE3, built with ITS OWN flags (no -W*, see above) and linked as
# an archive. It lands in each binary's `$^` like any other prerequisite.
$(KQVM_BLAKE3_LIB): $(KQVM_BLAKE3_SRC)
	@mkdir -p bin/blake3obj
	$(CC) -std=c99 -O2 $(KQVM_BLAKE3_CFLAGS) -c third_party/blake3/blake3.c -o bin/blake3obj/blake3.o
	$(CC) -std=c99 -O2 $(KQVM_BLAKE3_CFLAGS) -c third_party/blake3/blake3_dispatch.c -o bin/blake3obj/blake3_dispatch.o
	$(CC) -std=c99 -O2 $(KQVM_BLAKE3_CFLAGS) -c third_party/blake3/blake3_portable.c -o bin/blake3obj/blake3_portable.o
	ar rcs $@ bin/blake3obj/blake3.o bin/blake3obj/blake3_dispatch.o bin/blake3obj/blake3_portable.o

bin/kqvm: src/main.c $(PAL_SRC) $(CORE_SRC) $(KQVM_HEADERS)
	@mkdir -p bin
	$(CC) $(CFLAGS) -o $@ $(filter-out %.h $(KQVM_OPENSSL_DEPS),$^) $(LDFLAGS)

# Debug: identical sources, KQVM_ENABLE_DEBUG=1. One codebase, two
# binaries, never two implementations.
bin/kqvm-dbg: src/main.c $(PAL_SRC) $(CORE_SRC) $(KQVM_HEADERS)
	@mkdir -p bin
	$(CC) $(CFLAGS) -DKQVM_ENABLE_DEBUG=1 -o $@ $(filter-out %.h $(KQVM_OPENSSL_DEPS),$^) $(LDFLAGS)

# Profiler: identical sources, KQVM_ENABLE_PROFILE=1 (include/kqvm/profile.h): a calling context
# tree -- per function its inclusive and self time, instructions, calls and allocations, natives
# and collections as frames of their own ([native 0x0202], [gc young]); per opcode, per native, and
# opcode pairs with KQVM_PROFILE_NGRAMS=1. The report on stderr at exit (KQVM_PROFILE_OUT=file,
# KQVM_PROFILE_TOP=n, 0: every function); KQVM_PROFILE_CALLERS=<function> gives its callers and its
# callees; KQVM_PROFILE_STACKS=<file> writes the folded stacks (flamegraph.pl, speedscope);
# KQVM_PROFILE_CPU=1 each native's CPU time. Each worker thread has its own state, merged at the
# end: exact with any number of workers, a line per thread, a worker's idle time nobody's. It
# costs about twice a plain run; KQVM_PROFILE_MODE=sampled (what `koloq-prof run` asks by default)
# samples the stack every KQVM_PROFILE_PERIOD_US (500) instead, about 10 % slower than a plain run.
# Built by vm/build/build.sh and installed for `koloq-prof` (doc/tools/spec/koloq-prof/), never
# by `all`, never in the gate.
bin/kqvm-prof: src/main.c $(PAL_SRC) $(CORE_SRC) $(KQVM_HEADERS)
	@mkdir -p bin
	$(CC) $(CFLAGS) -DKQVM_ENABLE_PROFILE=1 -o $@ $(filter-out %.h $(KQVM_OPENSSL_DEPS),$^) $(LDFLAGS)

# The measuring helper of the signing bench (bench/signature/, see its
# README.md): runs a command for its wall time, peak RSS and status,
# and reads an executable's code and read-only data. Not part of the VM; built on demand.
bin/kqmeasure: tools/kqmeasure.c
	@mkdir -p bin
	$(CC) -std=c99 -O2 -Wall -Wextra -Wpedantic -o $@ tools/kqmeasure.c

# Prototype of the frame-register interpreter, outside the VM: the seven compare
# programs hand-encoded, no GC, no checks. A measurement
# tool, built on demand, never by `all`, never in the gate.
bin/kqvm_proto: proto/kqvm_proto.c
	@mkdir -p bin
	$(CC) -std=gnu99 -O2 -Wall -Wextra -o $@ proto/kqvm_proto.c

bin/test_vm_core: tests/test_vm_core.c $(PAL_SRC) $(CORE_SRC) $(KQVM_HEADERS)
	@mkdir -p bin
	$(CC) $(CFLAGS) -o $@ $(filter-out %.h $(KQVM_OPENSSL_DEPS),$^) $(LDFLAGS)

bin/test_vm_loader: tests/test_vm_loader.c $(PAL_SRC) $(CORE_SRC) $(KQVM_HEADERS)
	@mkdir -p bin
	$(CC) $(CFLAGS) -o $@ $(filter-out %.h $(KQVM_OPENSSL_DEPS),$^) $(LDFLAGS)

bin/test_vm_objects: tests/test_vm_objects.c $(PAL_SRC) $(CORE_SRC) $(KQVM_HEADERS)
	@mkdir -p bin
	$(CC) $(CFLAGS) -o $@ $(filter-out %.h $(KQVM_OPENSSL_DEPS),$^) $(LDFLAGS)

bin/test_vm_gc: tests/test_vm_gc.c $(PAL_SRC) $(CORE_SRC) $(KQVM_HEADERS)
	@mkdir -p bin
	$(CC) $(CFLAGS) -o $@ $(filter-out %.h $(KQVM_OPENSSL_DEPS),$^) $(LDFLAGS)

# The same two under GC stress (a young collection every 64 allocations, as
# bin/kqvm_gcstress): the frames' roots are walked at nearly every allocation.
bin/test_vm_gc_stress: tests/test_vm_gc.c $(PAL_SRC) $(CORE_SRC) $(KQVM_HEADERS)
	@mkdir -p bin
	$(CC) $(CFLAGS) -DKQVM_GC_STRESS=64 -o $@ $(filter-out %.h $(KQVM_OPENSSL_DEPS),$^) $(LDFLAGS)

bin/test_vm_objects_stress: tests/test_vm_objects.c $(PAL_SRC) $(CORE_SRC) $(KQVM_HEADERS)
	@mkdir -p bin
	$(CC) $(CFLAGS) -DKQVM_GC_STRESS=64 -o $@ $(filter-out %.h $(KQVM_OPENSSL_DEPS),$^) $(LDFLAGS)

# The frame-register VM under the compaction stress of bin/kqvm_compactstress
# (the heap compacted every 128 allocations: a slot the compactor fails to
# patch, or a C local of a handler holding an address across an allocation,
# shows up) and under ASan with the heap validator, as bin/kqvm_asan_compactstress.
bin/test_vm_gc_compactstress: tests/test_vm_gc.c $(PAL_SRC) $(CORE_SRC) $(KQVM_HEADERS)
	@mkdir -p bin
	$(CC) $(CFLAGS) -DKQVM_GC_STRESS=64 -DKQVM_GC_COMPACT_STRESS=128 -o $@ $(filter-out %.h $(KQVM_OPENSSL_DEPS),$^) $(LDFLAGS)

bin/test_vm_objects_compactstress: tests/test_vm_objects.c $(PAL_SRC) $(CORE_SRC) $(KQVM_HEADERS)
	@mkdir -p bin
	$(CC) $(CFLAGS) -DKQVM_GC_STRESS=64 -DKQVM_GC_COMPACT_STRESS=128 -o $@ $(filter-out %.h $(KQVM_OPENSSL_DEPS),$^) $(LDFLAGS)

bin/test_vm_gc_asan: tests/test_vm_gc.c $(PAL_SRC) $(CORE_SRC) $(KQVM_HEADERS)
	@mkdir -p bin
	$(CC) $(KQVM_SANITIZER_CFLAGS) -fsanitize=address,undefined -fno-sanitize-recover=undefined \
	  -DKQVM_GC_STRESS=64 -DKQVM_GC_COMPACT_STRESS=128 -DKQVM_HEAP_VALIDATE \
	  -o $@ $(filter-out %.h $(KQVM_OPENSSL_DEPS),$^) $(LDFLAGS)
	@rm -rf $@.dSYM

bin/test_vm_objects_asan: tests/test_vm_objects.c $(PAL_SRC) $(CORE_SRC) $(KQVM_HEADERS)
	@mkdir -p bin
	$(CC) $(KQVM_SANITIZER_CFLAGS) -fsanitize=address,undefined -fno-sanitize-recover=undefined \
	  -DKQVM_GC_STRESS=64 -DKQVM_GC_COMPACT_STRESS=128 -DKQVM_HEAP_VALIDATE \
	  -o $@ $(filter-out %.h $(KQVM_OPENSSL_DEPS),$^) $(LDFLAGS)
	@rm -rf $@.dSYM

bin/test_vm_exceptions: tests/test_vm_exceptions.c $(PAL_SRC) $(CORE_SRC) $(KQVM_HEADERS)
	@mkdir -p bin
	$(CC) $(CFLAGS) -o $@ $(filter-out %.h $(KQVM_OPENSSL_DEPS),$^) $(LDFLAGS)

bin/test_vm_actors: tests/test_vm_actors.c $(PAL_SRC) $(CORE_SRC) $(KQVM_HEADERS)
	@mkdir -p bin
	$(CC) $(CFLAGS) -o $@ $(filter-out %.h $(KQVM_OPENSSL_DEPS),$^) $(LDFLAGS)

bin/test_vm_actors_sched: tests/test_vm_actors_sched.c $(PAL_SRC) $(CORE_SRC) $(KQVM_HEADERS)
	@mkdir -p bin
	$(CC) $(CFLAGS) -o $@ $(filter-out %.h $(KQVM_OPENSSL_DEPS),$^) $(LDFLAGS)

bin/test_vm_actors_timers: tests/test_vm_actors_timers.c $(PAL_SRC) $(CORE_SRC) $(KQVM_HEADERS)
	@mkdir -p bin
	$(CC) $(CFLAGS) -o $@ $(filter-out %.h $(KQVM_OPENSSL_DEPS),$^) $(LDFLAGS)

bin/test_vm_actors_pool: tests/test_vm_actors_pool.c $(PAL_SRC) $(CORE_SRC) $(KQVM_HEADERS)
	@mkdir -p bin
	$(CC) $(CFLAGS) -o $@ $(filter-out %.h $(KQVM_OPENSSL_DEPS),$^) $(LDFLAGS)

bin/test_vm_actors_supervision: tests/test_vm_actors_supervision.c tests/kqvm_test_support.h $(PAL_SRC) $(CORE_SRC) $(KQVM_HEADERS)
	@mkdir -p bin
	$(CC) $(CFLAGS) -o $@ $(filter-out %.h $(KQVM_OPENSSL_DEPS),$^) $(LDFLAGS)

bin/test_vm_actors_hooks: tests/test_vm_actors_hooks.c $(PAL_SRC) $(CORE_SRC) $(KQVM_HEADERS)
	@mkdir -p bin
	$(CC) $(CFLAGS) -o $@ $(filter-out %.h $(KQVM_OPENSSL_DEPS),$^) $(LDFLAGS)

bin/test_vm_streams: tests/test_vm_streams.c $(PAL_SRC) $(CORE_SRC) $(KQVM_HEADERS)
	@mkdir -p bin
	$(CC) $(CFLAGS) -o $@ $(filter-out %.h $(KQVM_OPENSSL_DEPS),$^) $(LDFLAGS)

# The frames of a link between two nodes, and their values written as an image writes them.
bin/test_frames: tests/test_frames.c $(PAL_SRC) $(CORE_SRC) $(KQVM_HEADERS)
	@mkdir -p bin
	$(CC) $(CFLAGS) -o $@ $(filter-out %.h $(KQVM_OPENSSL_DEPS),$^) $(LDFLAGS)

# A link to another node over two pairs of local sockets, the other node played by hand.
bin/test_link: tests/test_link.c tests/test_socketpair.h $(PAL_SRC) $(CORE_SRC) $(KQVM_HEADERS)
	@mkdir -p bin
	$(CC) $(CFLAGS) -o $@ $(filter-out %.h $(KQVM_OPENSSL_DEPS),$^) $(LDFLAGS)

bin/test_vm_proxies: tests/test_vm_proxies.c $(PAL_SRC) $(CORE_SRC) $(KQVM_HEADERS)
	@mkdir -p bin
	$(CC) $(CFLAGS) -o $@ $(filter-out %.h $(KQVM_OPENSSL_DEPS),$^) $(LDFLAGS)

bin/test_vm_remote: tests/test_vm_remote.c tests/test_socketpair.h $(PAL_SRC) $(CORE_SRC) $(KQVM_HEADERS)
	@mkdir -p bin
	$(CC) $(CFLAGS) -o $@ $(filter-out %.h $(KQVM_OPENSSL_DEPS),$^) $(LDFLAGS)

bin/test_vm_views: tests/test_vm_views.c $(PAL_SRC) $(CORE_SRC) $(KQVM_HEADERS)
	@mkdir -p bin
	$(CC) $(CFLAGS) -o $@ $(filter-out %.h $(KQVM_OPENSSL_DEPS),$^) $(LDFLAGS)

bin/test_vm_modules: tests/test_vm_modules.c $(PAL_SRC) $(CORE_SRC) $(KQVM_HEADERS)
	@mkdir -p bin
	$(CC) $(CFLAGS) -o $@ $(filter-out %.h $(KQVM_OPENSSL_DEPS),$^) $(LDFLAGS)

bin/test_vm_views_compactstress: tests/test_vm_views.c $(PAL_SRC) $(CORE_SRC) $(KQVM_HEADERS)
	@mkdir -p bin
	$(CC) $(CFLAGS) -DKQVM_GC_STRESS=64 -DKQVM_GC_COMPACT_STRESS=128 -o $@ $(filter-out %.h $(KQVM_OPENSSL_DEPS),$^) $(LDFLAGS)

# GC stress: identical sources, a young collection every 64 allocations
# (src/gc/gc.c's own KQVM_GC_STRESS comment says what this is for). Built on
# demand for `koloq-sweep --vm vm/bin/kqvm_gcstress`, never by `all`.
bin/kqvm_gcstress: src/main.c $(PAL_SRC) $(CORE_SRC) $(KQVM_HEADERS)
	@mkdir -p bin
	$(CC) $(CFLAGS) -DKQVM_GC_STRESS=64 -o $@ $(filter-out %.h $(KQVM_OPENSSL_DEPS),$^) $(LDFLAGS)

# The capture stress (Actor Mesh 19.7 rule 1): identical sources, each actor captured after
# each message, its state dropped and made again from the image, in place; and each actor parked
# on a call wait captured in progress, its state and frames dropped and made again from the image,
# still waiting for its reply. Built on demand for
# `koloq-sweep --vm vm/bin/kqvm_capstress`, never by `all`.
bin/kqvm_capstress: src/main.c $(PAL_SRC) $(CORE_SRC) $(KQVM_HEADERS)
	@mkdir -p bin
	$(CC) $(CFLAGS) -DKQVM_CAPTURE_STRESS=1 -o $@ $(filter-out %.h $(KQVM_OPENSSL_DEPS),$^) $(LDFLAGS)

# The write barrier's verifier: the GC stress build
# whose young collections also make the young mark and stop on a young object it missed and the
# full mark reached (a write the barrier does not see), naming it and what holds it.
bin/kqvm_gcverify: src/main.c $(PAL_SRC) $(CORE_SRC) $(KQVM_HEADERS)
	@mkdir -p bin
	$(CC) $(CFLAGS) -DKQVM_GC_STRESS=64 -DKQVM_GC_VERIFY=1 -o $@ $(filter-out %.h $(KQVM_OPENSSL_DEPS),$^) $(LDFLAGS)

# The same verifier at the release's collection rate: for the tools (kqc on kqtc, kqdis, koloq),
# whose heaps make a collection every 64 allocations too slow to run.
bin/kqvm_gcverify_tools: src/main.c $(PAL_SRC) $(CORE_SRC) $(KQVM_HEADERS)
	@mkdir -p bin
	$(CC) $(CFLAGS) -DKQVM_GC_VERIFY=1 -o $@ $(filter-out %.h $(KQVM_OPENSSL_DEPS),$^) $(LDFLAGS)

# ASan+UBSan: identical sources again, the third binary the verification
# sweep runs (`koloq-sweep --vm vm/bin/kqvm_asan`). A target rather
# than a command someone retypes: it was previously built by an ad-hoc
# invocation carrying its own copy of the source list, which is exactly how
# a sweep ends up reporting on a binary that is missing whatever was added
# last (the same staleness that made `make test` necessary before running
# bin/test_*). Deriving it from CORE_SRC means it cannot drift again.
# -O1 -g, not -O2 -flto: sanitizer reports need frames, and LTO loses them.
bin/kqvm_asan: src/main.c $(PAL_SRC) $(CORE_SRC) $(KQVM_HEADERS)
	@mkdir -p bin
	$(CC) $(KQVM_SANITIZER_CFLAGS) -fsanitize=address,undefined -fno-sanitize-recover=undefined -o $@ $(filter-out %.h $(KQVM_OPENSSL_DEPS),$^) $(LDFLAGS)

# The fuzzing harness of the loader and the load-time verifier (fuzz/fuzz_loader.c):
# ASan + UBSan like bin/kqvm_asan, not in `all` nor `test` -- a campaign is run by hand.
bin/fuzz_loader: fuzz/fuzz_loader.c $(PAL_SRC) $(CORE_SRC) $(KQVM_HEADERS)
	@mkdir -p bin
	$(CC) $(KQVM_SANITIZER_CFLAGS) -fsanitize=address,undefined -fno-sanitize-recover=undefined -o $@ $(filter-out %.h $(KQVM_OPENSSL_DEPS),$^) $(LDFLAGS)

# ASan+UBSan AND GC stress together -- the combination neither of the two
# binaries above gives you. A collector bug that only fires under stress is
# invisible to bin/kqvm_asan (which never collects often enough to reach it)
# and opaque under bin/kqvm_gcstress (which reports a bare SIGSEGV inside the
# sweep rather than naming the block that was already freed).
bin/kqvm_asan_gcstress: src/main.c $(PAL_SRC) $(CORE_SRC) $(KQVM_HEADERS)
	@mkdir -p bin
	$(CC) $(KQVM_SANITIZER_CFLAGS) -fsanitize=address,undefined -fno-sanitize-recover=undefined \
	  -DKQVM_GC_STRESS=64 \
	  -o $@ $(filter-out %.h $(KQVM_OPENSSL_DEPS),$^) $(LDFLAGS)

# ThreadSanitizer: the races between the actors' workers, the
# supervision and the registry. On demand, never by `all`; TSan cannot be
# combined with ASan. Run with TSAN_OPTIONS="halt_on_error=0 log_path=<dir>/r".
bin/kqvm_tsan: src/main.c $(PAL_SRC) $(CORE_SRC) $(KQVM_HEADERS)
	@mkdir -p bin
	$(CC) $(KQVM_SANITIZER_CFLAGS) -fsanitize=thread -o $@ $(filter-out %.h $(KQVM_OPENSSL_DEPS),$^) $(LDFLAGS)

# kqvm-dbg under ThreadSanitizer: the debug adapter's threads (tests/vm/tsan/run.sh, the DAP sessions).
bin/kqvm-dbg_tsan: src/main.c $(PAL_SRC) $(CORE_SRC) $(KQVM_HEADERS)
	@mkdir -p bin
	$(CC) $(KQVM_SANITIZER_CFLAGS) -fsanitize=thread -DKQVM_ENABLE_DEBUG=1 -o $@ $(filter-out %.h $(KQVM_OPENSSL_DEPS),$^) $(LDFLAGS)

# The frame-register VM's actor tests under ThreadSanitizer:
# workers, timers, named pools, supervision, message hooks. `make tsan2` builds
# them under bin/tsan2/ (not bin/test_*: the gate runs those) and runs each;
# on demand, never by `all`.
TSAN2_TESTS := test_vm_actors_sched test_vm_actors_timers test_vm_actors_pool test_vm_actors_supervision test_vm_actors_hooks
bin/tsan2/%: tests/%.c $(PAL_SRC) $(CORE_SRC) $(KQVM_HEADERS)
	@mkdir -p bin/tsan2
	$(CC) $(KQVM_SANITIZER_CFLAGS) -fsanitize=thread -o $@ $(filter-out %.h $(KQVM_OPENSSL_DEPS),$^) $(LDFLAGS)
tsan2: $(addprefix bin/tsan2/,$(TSAN2_TESTS))
	@for t in $(TSAN2_TESTS); do ./bin/tsan2/$$t || exit 1; done

# Compaction stress: the heap is compacted every
# 128 allocations, at the next instruction boundary that is a safepoint
# (cpu.h, compact_stress_due). Objects move all the time, so any pointer the
# compaction fails to patch -- or any C local holding one across an
# allocation that is allowed to compact -- shows up in the sweep.
# `koloq-sweep --vm vm/bin/kqvm_compactstress`. The ASan variant adds
# a young collection every 64 allocations and the heap validator.
bin/kqvm_compactstress: src/main.c $(PAL_SRC) $(CORE_SRC) $(KQVM_HEADERS)
	@mkdir -p bin
	$(CC) $(CFLAGS) -DKQVM_GC_COMPACT_STRESS=128 -o $@ $(filter-out %.h $(KQVM_OPENSSL_DEPS),$^) $(LDFLAGS)

bin/kqvm_asan_compactstress: src/main.c $(PAL_SRC) $(CORE_SRC) $(KQVM_HEADERS)
	@mkdir -p bin
	$(CC) $(KQVM_SANITIZER_CFLAGS) -fsanitize=address,undefined -fno-sanitize-recover=undefined \
	  -DKQVM_GC_STRESS=64 -DKQVM_GC_COMPACT_STRESS=128 -DKQVM_HEAP_VALIDATE \
	  -o $@ $(filter-out %.h $(KQVM_OPENSSL_DEPS),$^) $(LDFLAGS)

# The launcher of the tools that run on the VM (macOS, Linux), copied under each tool's
# name by the tools step; standalone, libc only (src/launcher/koloq_launcher_posix.c).
bin/koloq-launcher: src/launcher/koloq_launcher_posix.c
	@mkdir -p bin
	$(CC) $(CFLAGS) -o $@ $<

# The confined start of kqvm (doc/tools/spec/kqvm-confine.md); standalone, libc and the system only.
bin/kqvm-confine: src/launcher/kqvm_confine_posix.c
	@mkdir -p bin
	$(CC) $(CFLAGS) -o $@ $<

bin/confine_probe: tests/confine_probe.c
	@mkdir -p bin
	$(CC) $(CFLAGS) -o $@ $<

bin/test_confine_posix: tests/test_confine_posix.c bin/kqvm-confine bin/confine_probe bin/kqvm
	@mkdir -p bin
	$(CC) $(CFLAGS) -DKQVM_TEST_CONFINE='"$(abspath bin/kqvm-confine)"' -DKQVM_TEST_PROBE='"$(abspath bin/confine_probe)"' \
	  -DKQVM_TEST_KQVM='"$(abspath bin/kqvm)"' -o $@ tests/test_confine_posix.c

bin/test_launcher_posix: tests/test_launcher_posix.c bin/koloq-launcher
	@mkdir -p bin
	$(CC) $(CFLAGS) -DKQVM_TEST_LAUNCHER='"$(abspath bin/koloq-launcher)"' -o $@ tests/test_launcher_posix.c

bin/test_pal: tests/test_pal.c $(PAL_SRC) $(KQVM_HEADERS)
	@mkdir -p bin
	$(CC) $(CFLAGS) -o $@ $(filter-out %.h $(KQVM_OPENSSL_DEPS),$^) $(LDFLAGS)

bin/test_poller: tests/test_poller.c $(PAL_SRC) $(KQVM_HEADERS)
	@mkdir -p bin
	$(CC) $(CFLAGS) -o $@ $(filter-out %.h $(KQVM_OPENSSL_DEPS),$^) $(LDFLAGS)

bin/test_rtti_facts: tests/test_rtti_facts.c $(PAL_SRC) $(CORE_SRC) $(KQVM_HEADERS)
	@mkdir -p bin
	$(CC) $(CFLAGS) -o $@ $(filter-out %.h $(KQVM_OPENSSL_DEPS),$^) $(LDFLAGS)

bin/test_value: tests/test_value.c $(PAL_SRC) $(CORE_SRC) $(KQVM_HEADERS)
	@mkdir -p bin
	$(CC) $(CFLAGS) -o $@ $(filter-out %.h $(KQVM_OPENSSL_DEPS),$^) $(LDFLAGS)

bin/test_gc: tests/test_gc.c $(PAL_SRC) $(CORE_SRC) $(KQVM_HEADERS)
	@mkdir -p bin
	$(CC) $(CFLAGS) -o $@ $(filter-out %.h $(KQVM_OPENSSL_DEPS),$^) $(LDFLAGS)

bin/test_gc_trace: tests/test_gc_trace.c $(PAL_SRC) $(CORE_SRC) $(KQVM_HEADERS)
	@mkdir -p bin
	$(CC) $(CFLAGS) -o $@ $(filter-out %.h $(KQVM_OPENSSL_DEPS),$^) $(LDFLAGS)

bin/test_gc_roots: tests/test_gc_roots.c $(PAL_SRC) $(CORE_SRC) $(KQVM_HEADERS)
	@mkdir -p bin
	$(CC) $(CFLAGS) -o $@ $(filter-out %.h $(KQVM_OPENSSL_DEPS),$^) $(LDFLAGS)

bin/test_gc_sweep: tests/test_gc_sweep.c $(PAL_SRC) $(CORE_SRC) $(KQVM_HEADERS)
	@mkdir -p bin
	$(CC) $(CFLAGS) -o $@ $(filter-out %.h $(KQVM_OPENSSL_DEPS),$^) $(LDFLAGS)

bin/test_gc_collect: tests/test_gc_collect.c $(PAL_SRC) $(CORE_SRC) $(KQVM_HEADERS)
	@mkdir -p bin
	$(CC) $(CFLAGS) -o $@ $(filter-out %.h $(KQVM_OPENSSL_DEPS),$^) $(LDFLAGS)

bin/test_gc_compact: tests/test_gc_compact.c $(PAL_SRC) $(CORE_SRC) $(KQVM_HEADERS)
	@mkdir -p bin
	$(CC) $(CFLAGS) -o $@ $(filter-out %.h $(KQVM_OPENSSL_DEPS),$^) $(LDFLAGS)

bin/test_gc_wiring: tests/test_gc_wiring.c $(PAL_SRC) $(CORE_SRC) $(KQVM_HEADERS)
	@mkdir -p bin
	$(CC) $(CFLAGS) -o $@ $(filter-out %.h $(KQVM_OPENSSL_DEPS),$^) $(LDFLAGS)

bin/test_actor: tests/test_actor.c $(PAL_SRC) $(CORE_SRC) $(KQVM_HEADERS)
	@mkdir -p bin
	$(CC) $(CFLAGS) -o $@ $(filter-out %.h $(KQVM_OPENSSL_DEPS),$^) $(LDFLAGS)

bin/test_mem_shared: tests/test_mem_shared.c $(PAL_SRC) $(CORE_SRC) $(KQVM_HEADERS)
	@mkdir -p bin
	$(CC) $(CFLAGS) -o $@ $(filter-out %.h $(KQVM_OPENSSL_DEPS),$^) $(LDFLAGS)

bin/test_frozen: tests/test_frozen.c $(PAL_SRC) $(CORE_SRC) $(KQVM_HEADERS)
	@mkdir -p bin
	$(CC) $(CFLAGS) -o $@ $(filter-out %.h $(KQVM_OPENSSL_DEPS),$^) $(LDFLAGS)

# The character names live in an external file (unicode_names.dat) that the VM
# finds through KOLOQ_STD_LIB. This test must read the COMMITTED data, not
# whatever is installed, and it must work whatever directory it is run from --
# the verification gate runs vm/bin/test_* from the REPOSITORY ROOT, not
# from here. So the source directory is baked in as an ABSOLUTE path rather
# than guessed from the working directory.

# Reads the COMMITTED tzdata.dat (where the system has no zoneinfo, and in its
# own reader test) from its source directory, baked in as an absolute path for
# the same reason as KQVM_TEST_UNICODE_DATA_DIR above.

test: bin/test_launcher_posix bin/test_confine_posix bin/test_pal bin/test_poller bin/test_rtti_facts bin/test_value bin/test_gc bin/test_gc_trace bin/test_gc_roots bin/test_gc_sweep bin/test_gc_collect bin/test_gc_compact bin/test_gc_wiring bin/test_actor bin/test_mem_shared bin/test_frozen bin/test_vm_core bin/test_vm_loader bin/test_vm_objects bin/test_vm_gc bin/test_vm_gc_stress bin/test_vm_objects_stress bin/test_vm_exceptions bin/test_vm_actors bin/test_vm_actors_sched bin/test_vm_actors_timers bin/test_vm_actors_pool bin/test_vm_actors_supervision bin/test_vm_actors_hooks bin/test_vm_streams bin/test_frames bin/test_link bin/test_vm_proxies bin/test_vm_remote bin/test_vm_gc_compactstress bin/test_vm_objects_compactstress $(KQVM_ASAN_TESTS) bin/test_vm_views bin/test_vm_views_compactstress bin/test_vm_modules
	./tools/gen_native_ids.sh --check
	./bin/test_pal
	./bin/test_poller
	./bin/test_rtti_facts
	./bin/test_value
	./bin/test_gc
	./bin/test_gc_trace
	./bin/test_gc_roots
	./bin/test_gc_sweep
	./bin/test_gc_collect
	./bin/test_gc_compact
	./bin/test_gc_wiring
	./bin/test_actor
	./bin/test_mem_shared
	./bin/test_frozen
	./bin/test_vm_core
	./bin/test_vm_loader
	./bin/test_vm_objects
	./bin/test_vm_gc
	./bin/test_vm_gc_stress
	./bin/test_vm_objects_stress
	./bin/test_vm_exceptions
	./bin/test_vm_actors
	./bin/test_vm_actors_sched
	./bin/test_vm_actors_timers
	./bin/test_vm_actors_pool
	./bin/test_vm_actors_supervision
	./bin/test_vm_actors_hooks
	./bin/test_vm_streams
	./bin/test_frames
	./bin/test_link
	./bin/test_vm_proxies
	./bin/test_vm_remote
	./bin/test_vm_gc_compactstress
	./bin/test_vm_objects_compactstress
	@for t in $(KQVM_ASAN_TESTS); do echo "./$$t"; ./$$t || exit 1; done
	@[ -n "$(KQVM_ASAN_TESTS)" ] || echo "asan: SKIP (no libasan on this platform): test_vm_gc_asan, test_vm_objects_asan"
	./bin/test_vm_views
	./bin/test_vm_views_compactstress
	./bin/test_vm_modules

# WebAssembly (Emscripten's emcc on PATH): the VM for a browser playground. No module that
# needs a third-party library or the host system -- sockets, processes, signals, the terminal,
# FFI, dynamic libraries, file watching, PCRE2, OpenSSL -- and the crypto digests in portable C
# (KQVM_ENABLE_CRYPTO_LITE), which is all the compiler asks of `crypto`. zlib is Emscripten's.
# The runtime keeps its threads (pthreads over SharedArrayBuffer): a page that loads it must be
# cross-origin isolated (COOP and COEP headers). Two builds of the same sources:
#   bin/wasm/node/kqvm.js  for Node, the host's files seen as they are (NODERAWFS): tests, CI;
#   bin/wasm/web/kqvm.js   for a page: createKqvm({arguments, preRun, print, onExit}) makes one
#                         instance per run, its files written into the in-memory FS first.
EMCC ?= emcc
KQVM_WASM_MODULES := -DKQVM_ENABLE_NET=0 -DKQVM_ENABLE_NET_TLS=0 -DKQVM_ENABLE_CRYPTO=0 \
                    -DKQVM_ENABLE_CRYPTO_LITE=1 -DKQVM_ENABLE_FFI=0 -DKQVM_ENABLE_DYNLIB=0 \
                    -DKQVM_ENABLE_PROCESS=0 -DKQVM_ENABLE_SIGNAL=0 -DKQVM_ENABLE_TERM=0 \
                    -DKQVM_ENABLE_FS_WATCH=0 -DKQVM_ENABLE_REGEX=0
# The recipes add -D_DEFAULT_SOURCE: musl declares strdup and its kin under -std=c99 only with it.
KQVM_WASM_CFLAGS ?= -std=c99 -O2 -Wall -Wextra -Wpedantic
KQVM_WASM_LDFLAGS ?= -pthread -sUSE_ZLIB=1 -sALLOW_MEMORY_GROWTH=1 -sINITIAL_MEMORY=64MB \
                    -sMAXIMUM_MEMORY=2GB -sSTACK_SIZE=8MB -sPROXY_TO_PTHREAD -sEXIT_RUNTIME=1
KQVM_WASM_SRC := src/main.c $(PAL_SRC) $(filter-out $(KQVM_BLAKE3_LIB),$(CORE_SRC))
KQVM_WASM_WEB := -sMODULARIZE=1 -sEXPORT_NAME=createKqvm -sENVIRONMENT=web,worker \
                -sFORCE_FILESYSTEM=1 -sEXPORTED_RUNTIME_METHODS=FS

wasm: bin/wasm/node/kqvm.js bin/wasm/web/kqvm.js

bin/wasm/blake3.a: $(KQVM_BLAKE3_SRC)
	@mkdir -p bin/wasm/blake3obj
	$(EMCC) -std=c99 -O2 -pthread $(KQVM_BLAKE3_CFLAGS) -c third_party/blake3/blake3.c -o bin/wasm/blake3obj/blake3.o
	$(EMCC) -std=c99 -O2 -pthread $(KQVM_BLAKE3_CFLAGS) -c third_party/blake3/blake3_dispatch.c -o bin/wasm/blake3obj/blake3_dispatch.o
	$(EMCC) -std=c99 -O2 -pthread $(KQVM_BLAKE3_CFLAGS) -c third_party/blake3/blake3_portable.c -o bin/wasm/blake3obj/blake3_portable.o
	emar rcs $@ bin/wasm/blake3obj/blake3.o bin/wasm/blake3obj/blake3_dispatch.o bin/wasm/blake3obj/blake3_portable.o

bin/wasm/node/kqvm.js: $(KQVM_WASM_SRC) bin/wasm/blake3.a $(KQVM_HEADERS)
	@mkdir -p $(dir $@)
	$(EMCC) $(KQVM_WASM_CFLAGS) -Iinclude -isystem third_party/blake3 -D_DEFAULT_SOURCE= $(KQVM_WASM_MODULES) \
	    $(KQVM_WASM_LDFLAGS) -sNODERAWFS=1 -o $@ $(filter-out %.h $(KQVM_OPENSSL_DEPS),$^)

bin/wasm/web/kqvm.js: $(KQVM_WASM_SRC) bin/wasm/blake3.a $(KQVM_HEADERS)
	@mkdir -p $(dir $@)
	$(EMCC) $(KQVM_WASM_CFLAGS) -Iinclude -isystem third_party/blake3 -D_DEFAULT_SOURCE= $(KQVM_WASM_MODULES) \
	    $(KQVM_WASM_LDFLAGS) $(KQVM_WASM_WEB) -o $@ $(filter-out %.h $(KQVM_OPENSSL_DEPS),$^)

clean:
	rm -rf bin

# Prints one Makefile variable, for ad-hoc builds that must use the SAME
# source list rather than a glob (a glob picks up files CORE_SRC excludes).
print-%:
	@echo $($*)
