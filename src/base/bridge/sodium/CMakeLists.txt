# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# libsodium installs a pkg-config file and no CMake package. pkg-config finds
# its shared library and its header. It searches PKG_CONFIG_PATH and the
# prefixes of CMAKE_PREFIX_PATH. The header is C, and seen as a system header.

find_package(PkgConfig REQUIRED)
pkg_check_modules(sodium REQUIRED IMPORTED_TARGET libsodium)

umbra_add_bridge(
  sodium
  SOURCES
  sodium.cc
  DEPENDS
  base::core
  base::diagnostic
  LINK
  PkgConfig::sodium)
