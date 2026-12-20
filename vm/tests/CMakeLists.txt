add_executable(test_pal test_pal.c)
target_link_libraries(test_pal PRIVATE kqvm_pal)
add_test(NAME pal_smoke COMMAND test_pal)

add_executable(test_poller test_poller.c)
target_link_libraries(test_poller PRIVATE kqvm_pal)
add_test(NAME pal_poller COMMAND test_poller)

add_executable(test_value test_value.c)
target_link_libraries(test_value PRIVATE kqvm_core)
add_test(NAME value_unit COMMAND test_value)

# The Makefile's `bin/test_rtti_facts`. This file is kept in step with the
# Makefile by hand: a test target added there must be added here too, and
# nothing flags one that is missing unless a CMake build runs the tests.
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

# Keep assert() live for every test target, whatever the build type.
#
# These tests drive the VM from INSIDE the assertion -- the files here
# open with `assert(kqvm_mem_init(&mem, 16384, 4096));` and
# `assert(kqvm_rtti_init(&rtti, 16));`. A build that defines NDEBUG therefore
# deletes the SETUP, not just the check: the test then runs against an
# uninitialised kqvm_mem_t and takes SIGBUS before printing its first line.
# The frame-register VM's tests: the bin/test_vm_* of `make test`, each against the
# core its Makefile variant is built with.
function(kqvm_vm_test name source core)
  add_executable(${name} ${source})
  target_link_libraries(${name} PRIVATE ${core})
  add_test(NAME ${name} COMMAND ${name})
endfunction()
foreach(t vm_core vm_loader vm_objects vm_gc vm_exceptions vm_actors vm_actors_sched
          vm_actors_timers vm_actors_pool vm_actors_supervision vm_actors_hooks vm_streams vm_views vm_modules)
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

# `-DCMAKE_BUILD_TYPE=Release` defines NDEBUG, so every test binary this file
# produces crashed on contact -- undetected until 2026-09-24, because cmake
# was unavailable in the environment where this file was written and kept in
# step with the Makefile (which passes no NDEBUG, and whose 56 binaries have
# always been the ones actually run).
#
# Undefining it per target is the right layer: the fix has to survive whatever
# CMAKE_BUILD_TYPE the caller picks, and the VM's own sources contain no
# assert() at all, so nothing about the code under test changes -- only the
# tests keep their assertions. The alternative, rewriting 55 files to hoist
# the call out of the assert, is the better long-term shape but is not what
# makes this build correct today.
get_property(kqvm_test_targets DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
foreach(kqvm_test_target IN LISTS kqvm_test_targets)
  # Only what compiles: the target that copies the ASan runtime compiles nothing.
  get_target_property(kqvm_test_target_type ${kqvm_test_target} TYPE)
  if(kqvm_test_target_type STREQUAL "UTILITY")
    continue()
  endif()
  if(MSVC)
    target_compile_options(${kqvm_test_target} PRIVATE /UNDEBUG)
  else()
    target_compile_options(${kqvm_test_target} PRIVATE -UNDEBUG)
  endif()
endforeach()
