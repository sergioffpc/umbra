# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# Initial cache for Abseil (cmake -C): its shared libraries, in the absl
# CMake package, without the tests. The common settings of the layer come
# from layers/deps.cmake.
#
# umbra links absl::symbolize alone, which names the frames of its crash
# report and thread stacks
# (docs/adr/0034-stack-reports-name-their-functions.md); the libraries it
# needs, and no other, end up in what umbra ships. Abseil is built whole all
# the same: its install takes every library it defines, and fails on one not
# built. Abseil's types depend on the C++ standard it is compiled with, which
# is umbra's: C++23, propagated to whoever links it.

set(CMAKE_CXX_STANDARD 23 CACHE STRING "")
set(CMAKE_CXX_STANDARD_REQUIRED ON CACHE BOOL "")
set(ABSL_PROPAGATE_CXX_STD ON CACHE BOOL "")
set(ABSL_ENABLE_INSTALL ON CACHE BOOL "")
set(ABSL_BUILD_TESTING OFF CACHE BOOL "")
set(ABSL_BUILD_TEST_HELPERS OFF CACHE BOOL "")
set(BUILD_TESTING OFF CACHE BOOL "")
