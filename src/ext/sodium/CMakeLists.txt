# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# libsodium installs a pkg-config file and no CMake package: its header and
# its shared library are found in the prefixes. It is C, and seen as a
# system header.

find_path(UMBRA_SODIUM_INCLUDE_DIR sodium.h REQUIRED)
find_library(UMBRA_SODIUM_LIBRARY sodium REQUIRED)

umbra_add_ext_module(sodium SOURCES sodium.cc DEPENDS core
                     LINK "${UMBRA_SODIUM_LIBRARY}")
target_include_directories(umbra_ext_sodium SYSTEM PRIVATE
                           "${UMBRA_SODIUM_INCLUDE_DIR}")
