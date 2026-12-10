# Copyright (c) 2026 Koloq contributors
# SPDX-License-Identifier: MIT OR Apache-2.0
# The libraries of the Linux musl binaries a release distributes (arm64): static, so that the VM
# needs nothing beyond the C library, built in the musl image the toolchain is made in (Alpine;
# doc/BUILDING.md, the release's dependencies). vcpkg has no musl setting: the image's
# compiler and C library make the libraries musl ones.
set(VCPKG_TARGET_ARCHITECTURE arm64)
set(VCPKG_CRT_LINKAGE dynamic)
set(VCPKG_LIBRARY_LINKAGE static)
set(VCPKG_CMAKE_SYSTEM_NAME Linux)
set(VCPKG_BUILD_TYPE release)
