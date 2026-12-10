# Copyright (c) 2026 Koloq contributors
# SPDX-License-Identifier: MIT OR Apache-2.0
# The libraries of the Linux binaries a release distributes (arm64): static, so that the VM needs
# nothing beyond the C library, built in the image of the oldest glibc the toolchain supports
# (Ubuntu 20.04, glibc 2.31; doc/BUILDING.md, the release's dependencies).
set(VCPKG_TARGET_ARCHITECTURE arm64)
set(VCPKG_CRT_LINKAGE dynamic)
set(VCPKG_LIBRARY_LINKAGE static)
set(VCPKG_CMAKE_SYSTEM_NAME Linux)
set(VCPKG_BUILD_TYPE release)
