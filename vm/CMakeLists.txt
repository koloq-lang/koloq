# Copyright (c) 2026 Koloq contributors
# SPDX-License-Identifier: MIT OR Apache-2.0
cmake_minimum_required(VERSION 3.16)
project(kqvm C)

set(CMAKE_C_STANDARD 99)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Debug)
endif()

# MSVC rejects the GCC/Clang warning flags outright, so they are
# conditional. /utf-8 because the sources are UTF-8 and MSVC would otherwise
# read them in the ANSI code page. The CMake build is the MSVC path; the
# Makefile stays the POSIX one.
if(MSVC)
  add_compile_options(/W4 /permissive- /utf-8)
  # fopen/strcpy/getenv "deprecated" in favour of the non-portable _s forms:
  # C99 code has no business following that advice.
  add_compile_definitions(_CRT_SECURE_NO_WARNINGS _CRT_NONSTDC_NO_WARNINGS)
  # Not /w, which cl reports as overriding /W4 (D9025).
  set(KQVM_THIRD_PARTY_NO_WARNINGS "/FI${CMAKE_CURRENT_SOURCE_DIR}/src/no_warnings_msvc.h")
  # MSVC stamps a time into every object and executable, so two builds of one
  # tree differ. /Brepro removes it -- what tools/check_release_seams_windows.sh
  # needs to compare two builds byte for byte. Off by default.
  option(KQVM_REPRODUCIBLE "Byte-reproducible MSVC build (/Brepro)" OFF)
  if(KQVM_REPRODUCIBLE)
    add_compile_options(/Brepro)
    add_link_options(/Brepro)
    # Ninja compiles absolute paths, and OpenSSL's allocation macros embed
    # __FILE__ (tls_natives.c, crypto_pkey_natives.c): the source directory
    # would end up in kqvm.exe. The Makefile compiles relative paths, so POSIX
    # never had the problem. Trim the prefix, as there.
    file(TO_NATIVE_PATH "${CMAKE_SOURCE_DIR}/" KQVM_SOURCE_PREFIX)
    add_compile_options("/d1trimfile:${KQVM_SOURCE_PREFIX}")
  endif()
else()
  add_compile_options(-Wall -Wextra -Wpedantic)
  # gcc on x86_64 duplicates the interpreter's dispatch at 50 (the Makefile says why).
  if(CMAKE_C_COMPILER_ID STREQUAL "GNU" AND CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64")
    add_compile_options(--param=max-goto-duplication-insns=50)
  endif()
  set(KQVM_THIRD_PARTY_NO_WARNINGS -w)
  # As the Makefile: an snprintf that cuts a message or a name to its buffer is meant, and gcc's
  # -Wformat-truncation reports such sites at -O3 that it does not at -O2.
  if(CMAKE_C_COMPILER_ID STREQUAL "GNU")
    add_compile_options(-Wno-format-truncation)
  endif()
  # As the Makefile: glibc declares strdup, strtok_r and struct ucred under -std=c99 only with
  # _GNU_SOURCE, and with it (2.43 and later) defines strchr and its kin as _Generic macros,
  # which clang in -Wpedantic reports as a C11 extension in the code that calls them.
  if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_compile_definitions(_GNU_SOURCE)
    if(CMAKE_C_COMPILER_ID MATCHES "Clang")
      add_compile_options(-Wno-c11-extensions)
    endif()
  endif()
endif()

# Extra compile definitions, comma-separated (KQVM_ENABLE_IO=0,KQVM_ENABLE_FS=0):
# the Makefile's KQVM_EXTRA_CFLAGS, for tools/footprint_windows.py, which turns
# one module off per build. Commas, not semicolons, so the value survives a cmd
# command line (cmake_windows.sh). Empty by default.
set(KQVM_EXTRA_DEFINITIONS "" CACHE STRING "extra compile definitions, comma-separated")
if(KQVM_EXTRA_DEFINITIONS)
  string(REPLACE "," ";" KQVM_EXTRA_DEFINITIONS_LIST "${KQVM_EXTRA_DEFINITIONS}")
  add_compile_definitions(${KQVM_EXTRA_DEFINITIONS_LIST})
endif()

find_package(Threads REQUIRED)
if(NOT WIN32)
  find_library(KQVM_LIBM m)
endif()
find_package(ZLIB REQUIRED)

# PCRE2, for `regex` -- the first third-party dependency
# in this build beyond zlib. Found through pkg-config, which is how it is
# packaged on every target (libpcre2-dev, Homebrew's pcre2, vcpkg), with a
# find_library fallback for a toolchain without pkg-config. Set
# KQVM_ENABLE_REGEX=OFF to build a VM without the module at all: that is the
# MCU port's case (it excludes `regex`), and any host without the
# library.
option(KQVM_ENABLE_REGEX "Build the regex native module (requires PCRE2)" ON)
if(KQVM_ENABLE_REGEX)
  find_package(PkgConfig QUIET)
  if(PkgConfig_FOUND)
    pkg_check_modules(PCRE2 QUIET libpcre2-8)
  endif()
  if(NOT PCRE2_FOUND)
    find_path(PCRE2_INCLUDE_DIRS pcre2.h PATH_SUFFIXES pcre2)
    # pcre2-8d: vcpkg's debug spelling.
    find_library(PCRE2_LINK_LIBRARIES NAMES pcre2-8 libpcre2-8 pcre2-8d)
    if(NOT PCRE2_INCLUDE_DIRS OR NOT PCRE2_LINK_LIBRARIES)
      message(FATAL_ERROR
        "PCRE2 (libpcre2-8) not found; install it or configure with -DKQVM_ENABLE_REGEX=OFF")
    endif()
  endif()
endif()

# libffi, for `lang.ffi`. Required whenever KQVM_ENABLE_FFI is on, as in the
# Makefile: kqvm_config.h defaults KQVM_ENABLE_FFI to 1, so a build without
# libffi does not link unless the option is turned off here too. Same
# discovery as PCRE2: pkg-config first, then a plain search (vcpkg, MSVC).
option(KQVM_ENABLE_FFI "Build the lang.ffi native module (requires libffi)" ON)
if(KQVM_ENABLE_FFI)
  find_package(PkgConfig QUIET)
  if(PkgConfig_FOUND)
    pkg_check_modules(LIBFFI QUIET libffi)
  endif()
  if(NOT LIBFFI_FOUND)
    find_path(LIBFFI_INCLUDE_DIRS ffi.h PATH_SUFFIXES ffi)
    find_library(LIBFFI_LINK_LIBRARIES NAMES ffi libffi)
    if(NOT LIBFFI_INCLUDE_DIRS OR NOT LIBFFI_LINK_LIBRARIES)
      message(FATAL_ERROR
        "libffi not found; install it or configure with -DKQVM_ENABLE_FFI=OFF")
    endif()
  endif()
endif()

# OpenSSL, for `crypto` -- plus the vendored portable
# BLAKE3 under third_party/blake3, which OpenSSL does not provide at all.
# Set KQVM_ENABLE_CRYPTO=OFF for a target without OpenSSL.
option(KQVM_ENABLE_CRYPTO "Build the crypto native module (requires OpenSSL 3.2+)" ON)
if(KQVM_ENABLE_CRYPTO)
  # 3.2: OSSL_set_max_threads (openssl/thread.h), Argon2's lanes. Ubuntu
  # 24.04's 3.0 fails here rather than at the #include.
  find_package(OpenSSL 3.2 REQUIRED COMPONENTS Crypto SSL)
  # Portable BLAKE3 only: no SIMD sources are vendored, so every dispatch
  # path must be turned off explicitly. BLAKE3_USE_NEON is a VALUE, not a
  # bare define -- blake3_impl.h autodetects AArch64 and enables NEON unless
  # it is explicitly 0, which would leave blake3_hash_many_neon undefined at
  # link time on Apple silicon. See third_party/blake3/README.koloq.md.
  set(KQVM_BLAKE3_SOURCES
    third_party/blake3/blake3.c
    third_party/blake3/blake3_dispatch.c
    third_party/blake3/blake3_portable.c
  )
  set(KQVM_BLAKE3_DEFS
    BLAKE3_NO_SSE2 BLAKE3_NO_SSE41 BLAKE3_NO_AVX2 BLAKE3_NO_AVX512 BLAKE3_USE_NEON=0
  )
  # This project's -Wall -Wextra -Wpedantic must not apply to code it does
  # not own and must not edit: blake3.c leaves `num_cvs` unused once NDEBUG
  # removes the assert that reads it, which a Release build surfaces.
  # Silencing it project-wide would have hidden our own warnings.
  set_source_files_properties(${KQVM_BLAKE3_SOURCES} PROPERTIES COMPILE_OPTIONS "${KQVM_THIRD_PARTY_NO_WARNINGS}")
endif()

# One PAL per platform, same interface (include/kqvm/pal.h).
if(WIN32)
  add_library(kqvm_pal STATIC src/pal/pal_win32.c)
  target_link_libraries(kqvm_pal PUBLIC ws2_32 ntdll advapi32 bcrypt shell32 iphlpapi)
else()
  add_library(kqvm_pal STATIC src/pal/pal_posix.c)
  target_link_libraries(kqvm_pal PUBLIC ${CMAKE_DL_LIBS})
endif()
target_include_directories(kqvm_pal PUBLIC include)
target_link_libraries(kqvm_pal PUBLIC Threads::Threads)

set(KQVM_CORE_SOURCES
  src/core/value.c
  src/core/memory.c
  src/core/rtti.c
  src/core/loader.c
  src/core/dynlib.c
  src/core/frozen.c
  src/core/rt_frozen.c
  src/core/determinism.c
  src/core/dynlib_load.c
  src/native/dynlib_natives.c
  src/native/reflect_natives.c
  src/core/metadata.c
  src/core/compat.c
  src/core/native_mask.c
  src/core/reflect_boxes.c
  src/core/timespan.c
  src/core/debuginfo.c
  src/core/deepcopy.c
  src/core/runtime.c
  src/core/io_reactor.c
  src/core/rt_values.c
  src/core/rt_objects.c
  src/core/rt_actors.c
  src/core/call_context.c
  src/core/rt_admin.c
  src/core/rt_hooks.c
  src/core/rt_natives.c
  src/core/rt_await.c
  src/core/rt_scheduler.c
  src/core/rt_signal.c
  src/core/rt_watch.c
  src/core/rt_reply.c
  src/core/rt_signals.c
  src/core/cpu.c
  src/core/program.c
  src/core/verify.c
  src/core/native_ids.c
  src/core/actor_glue.c
  src/core/frame.c
  src/core/link.c
  src/core/rt_link.c
  src/core/rt_remote.c
  src/core/profile.c
  src/core/kit.c
  src/core/debug.c
  src/debug/dap_json.c
  src/debug/dap_server.c
  src/debug/dap_breakpoints.c
  src/debug/dap_stops.c
  src/debug/dap_variables.c
  src/debug/dap_evaluate.c
  src/debug/dap_memory.c
  src/gc/gc.c
  src/gc/trace.c
  src/gc/compact.c
  src/actor/actor.c
  src/actor/actor_config.c
  src/native/math_natives.c
  src/native/io_natives.c
  src/native/random_natives.c
  src/native/convert_natives.c
  src/native/text_natives.c
  src/native/hash_natives.c
  src/native/time_natives.c
  src/native/os_natives.c
  src/native/sys_natives.c
  src/native/signal_natives.c
  src/native/rtti_natives.c
  src/native/serialize_natives.c
  src/native/log_natives.c
  src/native/resource_natives.c
  src/native/vm_natives.c
  src/native/metrics_natives.c
  src/native/fs_natives.c
  src/native/fs_watch_natives.c
  src/native/compress_natives.c
  src/native/process_natives.c
  src/native/unicode_natives.c
  src/native/unicode_data/unicode_table_category.c
  src/native/unicode_data/unicode_table_width.c
  src/native/unicode_data/unicode_table_combining.c
  src/native/unicode_data/unicode_table_decimal.c
  src/native/unicode_data/unicode_table_decomp.c
  src/native/unicode_data/unicode_table_case.c
  src/native/unicode_names.c
  src/native/term_natives.c
  src/native/tz_natives.c
  src/native/gc_natives.c
  src/native/map_natives.c
)

if(KQVM_ENABLE_REGEX)
  list(APPEND KQVM_CORE_SOURCES src/native/regex_natives.c)
endif()
if(KQVM_ENABLE_CRYPTO)
  list(APPEND KQVM_CORE_SOURCES src/native/crypto_natives.c src/native/crypto_adv_natives.c src/native/crypto_pkey_natives.c ${KQVM_BLAKE3_SOURCES})
endif()
# `net.socket` needs no third-party library -- direct BSD-socket syscalls.
# The option exists for a target that has no sockets at all.
option(KQVM_ENABLE_NET "Build the net.socket native module" ON)
if(KQVM_ENABLE_NET)
  list(APPEND KQVM_CORE_SOURCES src/native/net_natives.c src/native/link_natives.c)
endif()
# `net.tls` sits on top of BOTH: net.socket's handle table for the socket it
# wraps, and OpenSSL (libssl this time, not just libcrypto) for the protocol.
option(KQVM_ENABLE_NET_TLS "Build the net.tls native module (requires OpenSSL 3.x)" ON)
if(KQVM_ENABLE_NET AND KQVM_ENABLE_NET_TLS AND KQVM_ENABLE_CRYPTO)
  list(APPEND KQVM_CORE_SOURCES src/native/tls_natives.c)
endif()
if(KQVM_ENABLE_FFI)
  list(APPEND KQVM_CORE_SOURCES src/native/ffi_natives.c)
endif()

# Everything a core library needs besides its sources: shared by the release
# core, the debug core and the on-demand stress variants below, so the five can
# never drift apart. An optional second argument replaces kqvm_pal (the
# instrumented PAL of the ASan variant).
function(kqvm_configure_core target)
  set(pal kqvm_pal)
  if(ARGC GREATER 1)
    set(pal ${ARGV1})
  endif()
  target_include_directories(${target} PUBLIC include)
  target_link_libraries(${target} PUBLIC ${pal} ZLIB::ZLIB)
  if(KQVM_ENABLE_REGEX)
    target_include_directories(${target} SYSTEM PUBLIC ${PCRE2_INCLUDE_DIRS})
    target_link_libraries(${target} PUBLIC ${PCRE2_LINK_LIBRARIES})
  else()
    target_compile_definitions(${target} PUBLIC KQVM_ENABLE_REGEX=0)
  endif()
  if(KQVM_ENABLE_CRYPTO)
    target_include_directories(${target} SYSTEM PUBLIC third_party/blake3)
    target_compile_definitions(${target} PRIVATE ${KQVM_BLAKE3_DEFS})
    target_link_libraries(${target} PUBLIC OpenSSL::Crypto OpenSSL::SSL)
  else()
    target_compile_definitions(${target} PUBLIC KQVM_ENABLE_CRYPTO=0)
  endif()
  if(NOT KQVM_ENABLE_NET)
    target_compile_definitions(${target} PUBLIC KQVM_ENABLE_NET=0)
  endif()
  if(KQVM_ENABLE_FFI)
    target_include_directories(${target} SYSTEM PUBLIC ${LIBFFI_INCLUDE_DIRS})
    target_link_libraries(${target} PUBLIC ${LIBFFI_LINK_LIBRARIES})
  else()
    target_compile_definitions(${target} PUBLIC KQVM_ENABLE_FFI=0)
  endif()
  if(KQVM_LIBM)
    target_link_libraries(${target} PUBLIC ${KQVM_LIBM})
  endif()
endfunction()

# Release core (kqvm): KQVM_ENABLE_DEBUG=0 (kqvm_config.h's default) --
# debug hook seams compile to nothing.
add_library(kqvm_core STATIC ${KQVM_CORE_SOURCES})
kqvm_configure_core(kqvm_core)

# Debug core (kqvm-dbg): identical sources, KQVM_ENABLE_DEBUG=1 -- the
# debugger hooks compile in only there, and the release core carries no
# trace of them. One codebase, two
# binaries, never two implementations.
add_library(kqvm_core_dbg STATIC ${KQVM_CORE_SOURCES})
kqvm_configure_core(kqvm_core_dbg)
target_compile_definitions(kqvm_core_dbg PUBLIC KQVM_ENABLE_DEBUG=1)

# Profiling core (kqvm-prof, what `koloq-prof run` starts): identical sources, KQVM_ENABLE_PROFILE=1 --
# the Makefile's bin/nvmprof.
add_library(kqvm_core_prof STATIC ${KQVM_CORE_SOURCES})
kqvm_configure_core(kqvm_core_prof)
target_compile_definitions(kqvm_core_prof PUBLIC KQVM_ENABLE_PROFILE=1)

# The verification gate's stress binaries -- the Makefile's bin/kqvm_gcstress
# and bin/kqvm_compactstress (see its comments for what each catches), built on
# demand only (EXCLUDE_FROM_ALL), exactly as there. The Windows gate
# (tests/run_verification_windows.sh) builds them with CMake.
add_library(kqvm_core_gcstress STATIC EXCLUDE_FROM_ALL ${KQVM_CORE_SOURCES})
kqvm_configure_core(kqvm_core_gcstress)
target_compile_definitions(kqvm_core_gcstress PUBLIC KQVM_GC_STRESS=64)
add_executable(kqvm_gcstress EXCLUDE_FROM_ALL src/main.c)
target_link_libraries(kqvm_gcstress PRIVATE kqvm_core_gcstress)

add_library(kqvm_core_compactstress STATIC EXCLUDE_FROM_ALL ${KQVM_CORE_SOURCES})
kqvm_configure_core(kqvm_core_compactstress)
target_compile_definitions(kqvm_core_compactstress PUBLIC KQVM_GC_COMPACT_STRESS=128)
add_executable(kqvm_compactstress EXCLUDE_FROM_ALL src/main.c)
target_link_libraries(kqvm_compactstress PRIVATE kqvm_core_compactstress)

# The core of the tests the Makefile builds under both stresses (bin/test_vm_*_compactstress).
add_library(kqvm_core_bothstress STATIC EXCLUDE_FROM_ALL ${KQVM_CORE_SOURCES})
kqvm_configure_core(kqvm_core_bothstress)
target_compile_definitions(kqvm_core_bothstress PUBLIC KQVM_GC_STRESS=64 KQVM_GC_COMPACT_STRESS=128)

# AddressSanitizer, MSVC only: POSIX gets bin/kqvm_asan (ASan + UBSan) from the
# Makefile. MSVC has no UBSan, so this is the ASan half of that binary. The
# PAL is rebuilt instrumented too, and the ASan runtime DLL is copied beside the
# executable so that it runs outside a vcvars shell.
if(MSVC)
  add_library(kqvm_pal_asan STATIC EXCLUDE_FROM_ALL src/pal/pal_win32.c)
  target_include_directories(kqvm_pal_asan PUBLIC include)
  target_link_libraries(kqvm_pal_asan PUBLIC ws2_32 ntdll advapi32 bcrypt shell32 iphlpapi Threads::Threads)
  target_compile_options(kqvm_pal_asan PRIVATE /fsanitize=address /Zi)
  add_library(kqvm_core_asan STATIC EXCLUDE_FROM_ALL ${KQVM_CORE_SOURCES})
  kqvm_configure_core(kqvm_core_asan kqvm_pal_asan)
  target_compile_options(kqvm_core_asan PRIVATE /fsanitize=address /Zi)
  add_executable(kqvm_asan EXCLUDE_FROM_ALL src/main.c)
  target_compile_options(kqvm_asan PRIVATE /fsanitize=address /Zi)
  target_link_libraries(kqvm_asan PRIVATE kqvm_core_asan)
  # ASan's frames are several times larger: 64 nested native calls (KQVM_NESTED_CALL_MAX)
  # outgrow Windows' 1 MB main stack under x64. 8 MB, a POSIX stack.
  target_link_options(kqvm_asan PRIVATE /DEBUG /INCREMENTAL:NO /STACK:8388608)
  # The core of the tests the Makefile builds under ASan with the heap validator and both
  # stresses (bin/test_vm_*_asan; ASan only here, as kqvm_asan).
  add_library(kqvm_core_asan_validate STATIC EXCLUDE_FROM_ALL ${KQVM_CORE_SOURCES})
  kqvm_configure_core(kqvm_core_asan_validate kqvm_pal_asan)
  target_compile_options(kqvm_core_asan_validate PRIVATE /fsanitize=address /Zi)
  target_compile_definitions(kqvm_core_asan_validate PUBLIC
    KQVM_GC_STRESS=64 KQVM_GC_COMPACT_STRESS=128 KQVM_HEAP_VALIDATE)
  get_filename_component(KQVM_MSVC_BIN "${CMAKE_C_COMPILER}" DIRECTORY)
  file(GLOB KQVM_ASAN_RUNTIME "${KQVM_MSVC_BIN}/clang_rt.asan_dynamic-*.dll")
  if(KQVM_ASAN_RUNTIME)
    add_custom_command(TARGET kqvm_asan POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E copy_if_different ${KQVM_ASAN_RUNTIME} $<TARGET_FILE_DIR:kqvm_asan>)
  endif()
endif()

# src/core/cpu.c dispatches by computed goto, and by a switch under MSVC,
# which has no address-of-label.
add_executable(kqvm
  src/main.c
)
target_link_libraries(kqvm PRIVATE kqvm_core)

add_executable(kqvm-dbg
  src/main.c
)
target_link_libraries(kqvm-dbg PRIVATE kqvm_core_dbg)

add_executable(kqvm-prof
  src/main.c
)
target_link_libraries(kqvm-prof PRIVATE kqvm_core_prof)

# Windows: the launcher copied under each VM-hosted tool's name (kqdis.exe,
# kqa.exe, ..., koloq-dap.exe); POSIX builds koloq_launcher_posix.c (Makefile).
# Standalone: no VM code, kernel32 and advapi32 (a secret file's security). See
# src/launcher/koloq_launcher_win32.c.
if(WIN32)
  add_executable(koloq-launcher src/launcher/koloq_launcher_win32.c)
  target_compile_definitions(koloq-launcher PRIVATE UNICODE _UNICODE)
  target_link_libraries(koloq-launcher PRIVATE advapi32)

  # kqvm-confine.exe: starts kqvm confined, a job object and an AppContainer
  # (doc/tools/spec/kqvm-confine.md). Standalone: no VM code, the system's calls only.
  add_executable(kqvm-confine src/launcher/kqvm_confine_win32.c)
  target_compile_definitions(kqvm-confine PRIVATE UNICODE _UNICODE _CRT_SECURE_NO_WARNINGS)
  target_link_libraries(kqvm-confine PRIVATE userenv advapi32 ws2_32)

  # sqlite3.dll beside kqvm.exe: the `db` module loads it through lang.ffi (not
  # linked, so vcpkg's own copy of the VM's DLLs leaves it out), and Windows looks
  # for a DLL in the program's directory first.
  # build_windows.sh installs every DLL of this directory into KOLOQ_STD_BIN.
  find_file(KQVM_SQLITE3_DLL sqlite3.dll
    PATHS "${_VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/bin" NO_DEFAULT_PATH)
  if(KQVM_SQLITE3_DLL)
    add_custom_command(TARGET kqvm POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E copy_if_different ${KQVM_SQLITE3_DLL} $<TARGET_FILE_DIR:kqvm>)
  else()
    message(STATUS "sqlite3.dll not found in vcpkg (vcpkg install sqlite3:${VCPKG_TARGET_TRIPLET}): the db module will not load")
  endif()
endif()

# Windows: each executable carries a version resource (src/version.rc.in): the product's name,
# Koloq, and its version from include/kqvm/version.h -- "1.0.0-rc.1+b34" as text, 1,0,0,34 as
# numbers, a dev tree's build counted the same -- as Windows shows them and as a code-signing
# service checks them.
if(WIN32)
  enable_language(RC)
  file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/include/kqvm/version.h" _kqvm_version_line
    REGEX "^#define KQVM_VERSION \"")
  if(NOT _kqvm_version_line MATCHES "\"(([0-9]+)\\.([0-9]+)\\.([0-9]+)[^+ ]*\\+b([0-9]+))")
    message(FATAL_ERROR "include/kqvm/version.h: KQVM_VERSION is not <major>.<minor>.<patch>[-pre]+b<build>")
  endif()
  set(KQVM_RC_TEXT "${CMAKE_MATCH_1}")
  set(KQVM_RC_MAJOR "${CMAKE_MATCH_2}")
  set(KQVM_RC_MINOR "${CMAKE_MATCH_3}")
  set(KQVM_RC_PATCH "${CMAKE_MATCH_4}")
  set(KQVM_RC_BUILD "${CMAKE_MATCH_5}")
  foreach(_kqvm_exe IN ITEMS
      "kqvm|Koloq Virtual Machine"
      "kqvm-dbg|Koloq Virtual Machine, debugger build"
      "kqvm-prof|Koloq Virtual Machine, profiler build"
      "koloq-launcher|Koloq tool launcher"
      "kqvm-confine|Koloq Virtual Machine, confined")
    string(REPLACE "|" ";" _kqvm_pair "${_kqvm_exe}")
    list(GET _kqvm_pair 0 KQVM_RC_NAME)
    list(GET _kqvm_pair 1 KQVM_RC_DESCRIPTION)
    configure_file(src/version.rc.in "${CMAKE_CURRENT_BINARY_DIR}/${KQVM_RC_NAME}.rc" @ONLY)
    target_sources(${KQVM_RC_NAME} PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/${KQVM_RC_NAME}.rc")
  endforeach()
endif()

enable_testing()
add_subdirectory(tests)
