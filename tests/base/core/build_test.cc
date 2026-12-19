// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks include/umbra/base/core/build.h: this binary's build, how a build
// is abbreviated for a checkpoint and a report, and how it is written.

#include "umbra/base/core/build.h"

#include <gtest/gtest.h>

#include "umbra/base/core/version.h"

namespace umbra::base::core {
namespace {

// This build's version is the CMake project's, and its commit is known to
// the build: a hash, or "unknown" outside a git checkout, never empty.
TEST(BuildTest, ThisBuildHoldsTheVersionAndTheCommit) {
  const Build build = ThisBuild();
  EXPECT_EQ(build.version, Version());
  EXPECT_FALSE(build.commit.empty());
  EXPECT_EQ(build, ThisBuild());
}

// Two builds are the same when both the version and the commit are.
TEST(BuildTest, ComparesTheVersionAndTheCommit) {
  const Build build{.version = "1.4.0", .commit = "8bf805a"};
  EXPECT_EQ(build, (Build{.version = "1.4.0", .commit = "8bf805a"}));
  EXPECT_NE(build, (Build{.version = "1.5.0", .commit = "8bf805a"}));
  EXPECT_NE(build, (Build{.version = "1.4.0", .commit = "a3d21a9"}));
}

// A full hash of 40 digits is cut to its first 12. The version stays.
TEST(BuildTest, AbbreviatedCutsTheCommitToTwelveDigits) {
  const Build abbreviated =
      Abbreviated({.version = "1.4.0",
                   .commit = "0123456789abcdef0123456789abcdef01234567"});
  EXPECT_EQ(abbreviated.version, "1.4.0");
  EXPECT_EQ(abbreviated.commit, "0123456789ab");
}

// The mark of uncommitted changes follows the 12 digits.
TEST(BuildTest, AbbreviatedKeepsTheDirtyMark) {
  EXPECT_EQ(
      Abbreviated({.version = "1.4.0",
                   .commit = "0123456789abcdef0123456789abcdef01234567-dirty"})
          .commit,
      "0123456789ab-dirty");
}

// A build outside a git checkout has no commit to record: "unknown"
// becomes empty, and empty stays empty.
TEST(BuildTest, AbbreviatedHasNoCommitWhenUnknown) {
  EXPECT_EQ(Abbreviated({.version = "1.4.0", .commit = "unknown"}).commit, "");
  EXPECT_EQ(Abbreviated({.version = "1.4.0", .commit = ""}).commit, "");
}

// A commit already abbreviated stays as it is, so a build read back from a
// checkpoint compares with this build's. A hash shorter than 12 digits is
// kept whole, with its mark.
TEST(BuildTest, AbbreviatedChangesNoAbbreviatedCommit) {
  EXPECT_EQ(Abbreviated({.version = "1.4.0", .commit = "0123456789ab"}).commit,
            "0123456789ab");
  EXPECT_EQ(
      Abbreviated({.version = "1.4.0", .commit = "0123456789ab-dirty"}).commit,
      "0123456789ab-dirty");
  EXPECT_EQ(Abbreviated({.version = "1.4.0", .commit = "8bf805a-dirty"}).commit,
            "8bf805a-dirty");
}

// A build is written with its version, then its commit in full.
TEST(BuildTest, IsWrittenWithItsVersionAndItsCommit) {
  EXPECT_EQ(FormatBuild({.version = "0.4.0", .commit = "1a2b3c"}),
            "umbra 0.4.0 built from 1a2b3c");
}

}  // namespace
}  // namespace umbra::base::core
