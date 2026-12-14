# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# The fuzztest CMake package, which CMakeLists.txt installs beside the
# targets it exports: FuzzTest's libraries, as fuzztest::<name>, with the
# packages they link, Abseil, GoogleTest and RE2, found first.

include(CMakeFindDependencyMacro)
find_dependency(absl CONFIG)
find_dependency(GTest CONFIG)
find_dependency(re2 CONFIG)

include("${CMAKE_CURRENT_LIST_DIR}/fuzztest-targets.cmake")
