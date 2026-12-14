# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# Initial cache for FuzzTest (cmake -C), whose project is
# layers/deps/fuzztest/: the libraries of its unit-test mode, in which umbra's
# tests run their property tests, without its fuzzing mode, its libFuzzer
# compatibility mode, its tests or its FlatBuffers domains. The common
# settings of the layer come from layers/deps.cmake.
#
# Its libraries are built with exceptions and RTTI, as their default build
# is; code built without either, as umbra's tests are, includes its headers
# and links them.

set(FUZZTEST_FUZZING_MODE OFF CACHE BOOL "")
set(FUZZTEST_COMPATIBILITY_MODE "" CACHE STRING "")
set(FUZZTEST_BUILD_TESTING OFF CACHE BOOL "")
set(FUZZTEST_BUILD_FLATBUFFERS OFF CACHE BOOL "")
