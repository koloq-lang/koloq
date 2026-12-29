add_executable(test_pal test_pal.c)
target_link_libraries(test_pal PRIVATE kqvm_pal)
add_test(NAME pal_smoke COMMAND test_pal)

add_executable(test_poller test_poller.c)
target_link_libraries(test_poller PRIVATE kqvm_pal)
add_test(NAME pal_poller COMMAND test_poller)

add_executable(test_value test_value.c)
target_link_libraries(test_value PRIVATE kqvm_core)
add_test(NAME value_unit COMMAND test_value)

# The Makefile's `bin/test_rtti_facts`. A test target added to the Makefile
# must be added here too, above the two blocks that end this file and read
# every target defined before them: the last one stops the configure when the
# two lists differ.
add_executable(test_rtti_facts test_rtti_facts.c)
target_link_libraries(test_rtti_facts PRIVATE kqvm_core)
add_test(NAME rtti_facts COMMAND test_rtti_facts)

add_executable(test_gc test_gc.c)
target_link_libraries(test_gc PRIVATE kqvm_core)
add_test(NAME gc_bookkeeping COMMAND test_gc)

add_executable(test_gc_trace test_gc_trace.c)
target_link_libraries(test_gc_trace PRIVATE kqvm_core)
add_test(NAME gc_trace COMMAND test_gc_trace)

add_executable(test_gc_roots test_gc_roots.c)
target_link_libraries(test_gc_roots PRIVATE kqvm_core)
add_test(NAME gc_roots COMMAND test_gc_roots)

add_executable(test_gc_sweep test_gc_sweep.c)
target_link_libraries(test_gc_sweep PRIVATE kqvm_core)
add_test(NAME gc_sweep COMMAND test_gc_sweep)

add_executable(test_gc_collect test_gc_collect.c)
target_link_libraries(test_gc_collect PRIVATE kqvm_core)
add_test(NAME gc_collect COMMAND test_gc_collect)

add_executable(test_gc_compact test_gc_compact.c)
target_link_libraries(test_gc_compact PRIVATE kqvm_core)
add_test(NAME gc_compact COMMAND test_gc_compact)

add_executable(test_gc_wiring test_gc_wiring.c)
target_link_libraries(test_gc_wiring PRIVATE kqvm_core)
add_test(NAME gc_wiring COMMAND test_gc_wiring)

add_executable(test_actor test_actor.c)
target_link_libraries(test_actor PRIVATE kqvm_core)
add_test(NAME actor_family COMMAND test_actor)

add_executable(test_mem_shared test_mem_shared.c)
target_link_libraries(test_mem_shared PRIVATE kqvm_core)
add_test(NAME mem_shared COMMAND test_mem_shared)

add_executable(test_frozen test_frozen.c)
target_link_libraries(test_frozen PRIVATE kqvm_core)
add_test(NAME frozen COMMAND test_frozen)

# The frame-register VM's tests: the bin/test_vm_* of `make test`, each against the
# core its Makefile variant is built with.
function(kqvm_vm_test name source core)
  add_executable(${name} ${source})
  target_link_libraries(${name} PRIVATE ${core})
  add_test(NAME ${name} COMMAND ${name})
endfunction()
foreach(t vm_core vm_loader vm_objects vm_gc vm_exceptions vm_actors vm_actors_sched
          vm_actors_timers vm_actors_pool vm_actors_supervision vm_actors_hooks vm_streams vm_views vm_modules
          frames vm_proxies link vm_remote)
  kqvm_vm_test(test_${t} test_${t}.c kqvm_core)
endforeach()
kqvm_vm_test(test_vm_gc_stress test_vm_gc.c kqvm_core_gcstress)
kqvm_vm_test(test_vm_objects_stress test_vm_objects.c kqvm_core_gcstress)
foreach(t vm_gc vm_objects vm_views)
  kqvm_vm_test(test_${t}_compactstress test_${t}.c kqvm_core_bothstress)
endforeach()
if(MSVC)
  # The ASan runtime DLL beside the tests, copied once by a target both depend on: a copy
  # after each link wrote the same file from two links running at once, and one failed.
  if(KQVM_ASAN_RUNTIME)
    set(KQVM_ASAN_RUNTIME_COPIES)
    foreach(dll ${KQVM_ASAN_RUNTIME})
      get_filename_component(dll_name "${dll}" NAME)
      list(APPEND KQVM_ASAN_RUNTIME_COPIES "${CMAKE_CURRENT_BINARY_DIR}/${dll_name}")
    endforeach()
    add_custom_command(OUTPUT ${KQVM_ASAN_RUNTIME_COPIES}
      COMMAND ${CMAKE_COMMAND} -E copy_if_different ${KQVM_ASAN_RUNTIME} "${CMAKE_CURRENT_BINARY_DIR}"
      DEPENDS ${KQVM_ASAN_RUNTIME})
    add_custom_target(kqvm_tests_asan_runtime DEPENDS ${KQVM_ASAN_RUNTIME_COPIES})
  endif()
  foreach(t vm_gc vm_objects)
    kqvm_vm_test(test_${t}_asan test_${t}.c kqvm_core_asan_validate)
    target_compile_options(test_${t}_asan PRIVATE /fsanitize=address /Zi)
    target_link_options(test_${t}_asan PRIVATE /DEBUG /INCREMENTAL:NO)
    if(KQVM_ASAN_RUNTIME)
      add_dependencies(test_${t}_asan kqvm_tests_asan_runtime)
    endif()
  endforeach()
endif()

# Windows only: the tool launcher, run for real beside a fake VM.
if(WIN32)
  add_executable(launcher_fake_vm launcher_fake_vm_win32.c)
  add_executable(test_launcher_win32 test_launcher_win32.c)
  add_dependencies(test_launcher_win32 koloq-launcher launcher_fake_vm)
  target_compile_definitions(test_launcher_win32 PRIVATE
    KQVM_TEST_LAUNCHER="$<TARGET_FILE:koloq-launcher>"
    KQVM_TEST_FAKE_VM="$<TARGET_FILE:launcher_fake_vm>")
  target_link_libraries(test_launcher_win32 PRIVATE advapi32)
  add_test(NAME launcher_win32 COMMAND test_launcher_win32)

  # kqvm-confine.exe, run for real: confine_probe_win32 in kqvm's place, then the real kqvm.
  add_executable(confine_probe_win32 confine_probe_win32.c)
  target_link_libraries(confine_probe_win32 PRIVATE ws2_32)
  add_executable(test_confine_win32 test_confine_win32.c)
  target_compile_definitions(test_confine_win32 PRIVATE _CRT_SECURE_NO_WARNINGS
    KQVM_TEST_CONFINE="$<TARGET_FILE:kqvm-confine>"
    KQVM_TEST_PROBE="$<TARGET_FILE:confine_probe_win32>"
    KQVM_TEST_KQVM="$<TARGET_FILE:kqvm>")
  target_link_libraries(test_confine_win32 PRIVATE ws2_32 advapi32)
  add_dependencies(test_confine_win32 kqvm-confine confine_probe_win32 kqvm)
  add_test(NAME confine_win32 COMMAND test_confine_win32)
endif()

# Keep assert() live for every test target, whatever the build type.
#
# These tests drive the VM from INSIDE the assertion -- the files here
# open with `assert(kqvm_mem_init(&mem, 16384, 4096));` and
# `assert(kqvm_rtti_init(&rtti, 16));`. A build that defines NDEBUG therefore
# deletes the SETUP, not just the check: the test then runs against an
# uninitialised kqvm_mem_t and takes SIGBUS before printing its first line.
#
# `-DCMAKE_BUILD_TYPE=Release` defines NDEBUG, so every test binary this file
# produces crashed on contact -- undetected until 2026-09-24, because cmake
# was unavailable in the environment where this file was written and kept in
# step with the Makefile (which passes no NDEBUG, and whose 56 binaries have
# always been the ones actually run).
#
# Removing it for these targets alone is the right layer: the fix has to survive whatever
# CMAKE_BUILD_TYPE the caller picks, and the VM's own sources contain no
# assert() at all, so nothing about the code under test changes -- only the
# tests keep their assertions. The alternative, rewriting 55 files to hoist
# the call out of the assert, is the better long-term shape but is not what
# makes this build correct today.
# Under MSVC, NDEBUG is taken out of this directory's flags rather than undefined per
# target: /UNDEBUG after the configuration's /DNDEBUG makes cl warn (D9025). Every
# configuration's flags, for a multi-config generator builds any of them. The variables
# are this directory's, so the cores and the tools keep their flags.
if(MSVC)
  set(kqvm_flags_variables CMAKE_C_FLAGS)
  foreach(kqvm_config IN ITEMS Debug Release RelWithDebInfo MinSizeRel
          ${CMAKE_CONFIGURATION_TYPES} ${CMAKE_BUILD_TYPE})
    string(TOUPPER "${kqvm_config}" kqvm_config)
    list(APPEND kqvm_flags_variables CMAKE_C_FLAGS_${kqvm_config})
  endforeach()
  list(REMOVE_DUPLICATES kqvm_flags_variables)
  foreach(kqvm_flags IN LISTS kqvm_flags_variables)
    string(REGEX REPLACE "(^| )[/-]DNDEBUG( |$)" " " ${kqvm_flags} "${${kqvm_flags}}")
  endforeach()
else()
  get_property(kqvm_test_targets DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
  foreach(kqvm_test_target IN LISTS kqvm_test_targets)
    # Only what compiles.
    get_target_property(kqvm_test_target_type ${kqvm_test_target} TYPE)
    if(kqvm_test_target_type STREQUAL "UTILITY")
      continue()
    endif()
    target_compile_options(${kqvm_test_target} PRIVATE -UNDEBUG)
  endforeach()
endif()

# The Makefile's `make test` and this file play the same C tests, checked both ways: each
# bin/test_* the `test` target of vm/Makefile builds is a target here, and each target here
# is a test of `make test`, but for the ones named below with why. A test added to one list
# and not to the other stops the configure.
#   test_launcher_posix  the tool launcher's POSIX exec path; launcher_win32 covers Windows
#   test_confine_posix   kqvm-confine's macOS and Linux confinement; confine_win32 covers Windows
#   test_launcher_win32  the tool launcher's Windows path (CreateProcessW)
#   test_confine_win32   kqvm-confine's AppContainer
# and the targets here that are not tests: the fake VM and the probe those two Windows tests
# start, and the copy of the ASan runtime beside the ASan tests.
set(KQVM_POSIX_ONLY_TESTS test_launcher_posix test_confine_posix)
set(KQVM_WINDOWS_ONLY_TESTS test_launcher_win32 test_confine_win32)
set(KQVM_NOT_TESTS launcher_fake_vm confine_probe_win32 kqvm_tests_asan_runtime)
set(kqvm_makefile_path "${CMAKE_CURRENT_SOURCE_DIR}/../Makefile")
# A change to the Makefile configures again, so that the check sees it.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${kqvm_makefile_path}")
file(READ "${kqvm_makefile_path}" kqvm_makefile)
# A line continued with a backslash is one line for make.
string(REGEX REPLACE "\\\\\r?\n" " " kqvm_makefile "${kqvm_makefile}")
string(REGEX MATCH "\ntest:[^\n]*" kqvm_make_test_line "${kqvm_makefile}")
string(REGEX MATCHALL "bin/test_[A-Za-z0-9_]+" kqvm_make_tests "${kqvm_make_test_line}")
string(REGEX MATCH "\nKQVM_ASAN_TESTS = [^\n]*" kqvm_make_asan_line "${kqvm_makefile}")
string(REGEX MATCHALL "bin/test_[A-Za-z0-9_]+" kqvm_make_asan_tests "${kqvm_make_asan_line}")
if(NOT kqvm_make_tests)
  message(FATAL_ERROR "vm/tests: no `test:` target read from vm/Makefile")
endif()
get_property(kqvm_cmake_tests DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
set(kqvm_test_list_errors)
foreach(kqvm_bin IN LISTS kqvm_make_tests kqvm_make_asan_tests)
  string(REPLACE "bin/" "" kqvm_name "${kqvm_bin}")
  # The ASan variants are built with MSVC's ASan only (above).
  if(kqvm_bin IN_LIST kqvm_make_asan_tests AND NOT MSVC)
    continue()
  endif()
  if(NOT kqvm_name IN_LIST kqvm_cmake_tests AND NOT kqvm_name IN_LIST KQVM_POSIX_ONLY_TESTS)
    list(APPEND kqvm_test_list_errors "${kqvm_name} is in `make test`, not here")
  endif()
endforeach()
foreach(kqvm_name IN LISTS KQVM_POSIX_ONLY_TESTS)
  if(NOT "bin/${kqvm_name}" IN_LIST kqvm_make_tests)
    list(APPEND kqvm_test_list_errors "${kqvm_name} is said POSIX-only, and `make test` has it not")
  endif()
endforeach()
foreach(kqvm_name IN LISTS KQVM_WINDOWS_ONLY_TESTS)
  if("bin/${kqvm_name}" IN_LIST kqvm_make_tests)
    list(APPEND kqvm_test_list_errors "${kqvm_name} is said Windows-only, and `make test` has it")
  endif()
endforeach()
foreach(kqvm_name IN LISTS kqvm_cmake_tests)
  if(kqvm_name IN_LIST KQVM_WINDOWS_ONLY_TESTS OR kqvm_name IN_LIST KQVM_NOT_TESTS)
    continue()
  endif()
  if(NOT "bin/${kqvm_name}" IN_LIST kqvm_make_tests AND NOT "bin/${kqvm_name}" IN_LIST kqvm_make_asan_tests)
    list(APPEND kqvm_test_list_errors "${kqvm_name} is here, not in `make test`")
  endif()
endforeach()
if(kqvm_test_list_errors)
  list(JOIN kqvm_test_list_errors "\n  " kqvm_test_list_text)
  message(FATAL_ERROR "vm/tests: the C tests of CMake and of vm/Makefile differ:\n  ${kqvm_test_list_text}")
endif()
