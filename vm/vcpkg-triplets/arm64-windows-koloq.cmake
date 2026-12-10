# Copyright (c) 2026 Koloq contributors
# SPDX-License-Identifier: MIT OR Apache-2.0
# The libraries of the Windows binaries a release distributes (arm64): static, with the static
# C runtime (/MT), so that the VM needs nothing beyond the system's DLLs -- but SQLite, which
# the db module loads at run time (lang.ffi): sqlite3.dll, with the static C runtime too,
# goes beside kqvm.exe in the toolchain.
set(VCPKG_TARGET_ARCHITECTURE arm64)
set(VCPKG_CRT_LINKAGE static)
set(VCPKG_LIBRARY_LINKAGE static)
if(PORT STREQUAL "sqlite3")
    set(VCPKG_LIBRARY_LINKAGE dynamic)
endif()
set(VCPKG_BUILD_TYPE release)
