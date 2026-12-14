# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# Initial cache for RE2 (cmake -C): the shared libre2 and its re2 CMake
# package, built against the layer's Abseil, without the tests, the
# benchmarks or ICU. The common settings of the layer come from
# layers/deps.cmake.
#
# Only FuzzTest links it, for its regular expression domain
# (layers/deps/fuzztest/), which also reads headers that RE2 does not
# install from its source: so it is a test-only dependency, which no release
# carries.

set(RE2_INSTALL ON CACHE BOOL "")
set(RE2_BUILD_TESTING OFF CACHE BOOL "")
set(RE2_TEST OFF CACHE BOOL "")
set(RE2_BENCHMARK OFF CACHE BOOL "")
set(RE2_USE_ICU OFF CACHE BOOL "")
set(RE2_BUILD_FRAMEWORK OFF CACHE BOOL "")
