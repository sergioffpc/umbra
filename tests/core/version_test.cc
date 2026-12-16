// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests that the version umbra reports is the one the CMake project
// declares. The release process checks the project's version against the
// release branch's name. A binary that reported another version would
// misname its release.

#include "umbra/core/version.h"

#include <gtest/gtest.h>

namespace umbra::core {
namespace {

// Version() equals the CMake project's version. UMBRA_EXPECTED_VERSION is
// that version, and tests/core/CMakeLists.txt defines it.
TEST(VersionTest, EqualsTheCMakeProjectVersion) {
  EXPECT_EQ(Version(), UMBRA_EXPECTED_VERSION);
}

}  // namespace
}  // namespace umbra::core
