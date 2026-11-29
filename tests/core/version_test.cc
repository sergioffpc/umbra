// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks that the version umbra reports is the one the CMake project
// declares: the release process checks the project's version against the
// tag, and a binary that reported another version would misname the release
// it belongs to.

#include "umbra/core/version.h"

#include <gtest/gtest.h>

namespace umbra::core {
namespace {

// UMBRA_EXPECTED_VERSION is the version declared in the CMake project,
// defined by tests/core/CMakeLists.txt.
TEST(VersionTest, EqualsTheCMakeProjectVersion) {
  EXPECT_EQ(Version(), UMBRA_EXPECTED_VERSION);
}

}  // namespace
}  // namespace umbra::core
