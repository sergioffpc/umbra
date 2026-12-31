// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests that the version umbra reports is the one the CMake project
// declares. The release process checks only the CMake project's version. If the
// binary reported another one, a release would carry the wrong name, and
// nobody would notice.

#include "umbra/base/core/version.h"

#include <gtest/gtest.h>

namespace umbra::base::core {
namespace {

// Version() equals the CMake project's version. UMBRA_EXPECTED_VERSION is
// that version, and tests/base/core/CMakeLists.txt defines it.
TEST(VersionTest, EqualsTheCMakeProjectVersion) {
  EXPECT_EQ(Version(), UMBRA_EXPECTED_VERSION);
}

}  // namespace
}  // namespace umbra::base::core
