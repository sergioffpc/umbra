// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the parse of an IES profile's photometry,
// src/delegate/ies_photometry.h. Its counts size the arrays pxrIES reads
// into, so a profile is refused by its counts alone, before anything is read
// into memory, when its text has too few values for them, and one whose
// values are as many as it counts still reads, whatever separates them.

#include "ies_photometry.h"

#include <gtest/gtest.h>

#include <format>
#include <string>
#include <string_view>

namespace umbra::delegate::internal {
namespace {

// A profile of `vertical` and `horizontal` angles of the photometric type
// `type`, after the TILT line and data `tilt`, with the values of 2 and 1.
std::string ProfileOf(std::string_view tilt, std::string_view vertical,
                      std::string_view horizontal, std::string_view type) {
  return std::format(
      "IESNA:LM-63-2002\nTILT={}\n1 1000 1 {} {} {} 2 0 0 0\n1 1 100\n0 90\n"
      "0\n100 50\n",
      tilt, vertical, horizontal, type);
}

// The count says 2 TILT angles and has their 2 factors, and the text ends
// at the last candela: nothing is left over.
TEST(ParseIesPhotometryTest, ReadsAsManyValuesAsItCounts) {
  for (const std::string_view tilt :
       {"NONE", "lamp.dat", "INCLUDE\n1\n2\n0, 90\n1,0.5"}) {
    const auto profile = ParseIesPhotometry(ProfileOf(tilt, "2", "1", "1"));
    ASSERT_TRUE(profile.has_value()) << tilt << ": " << profile.error();
    EXPECT_EQ(profile->vertical_angles.size(), 2U) << tilt;
    EXPECT_EQ(profile->candelas.front(), 100.0F) << tilt;
    EXPECT_EQ(profile->candelas.at(1), 50.0F) << tilt;
  }
}

// A negative count of TILT angles spoils the TILT data alone, which its own
// parser refuses: the photometry after it is still read.
TEST(ParseIesPhotometryTest, ReadsPastANegativeTiltCount) {
  const auto profile =
      ParseIesPhotometry(ProfileOf("INCLUDE\n1\n-2", "2", "1", "1"));
  ASSERT_TRUE(profile.has_value()) << profile.error();
  EXPECT_EQ(profile->candelas.front(), 100.0F);
}

TEST(ParseIesPhotometryTest, RefusesCountsBeyondItsValues) {
  for (const std::string& text :
       {ProfileOf("NONE", "2000000000", "1", "1"),
        ProfileOf("NONE", "2", "2000000000", "1"),
        ProfileOf("NONE", "-2", "1", "1"), ProfileOf("NONE", "2", "-1", "1"),
        ProfileOf("INCLUDE\n1\n2000000000\n0 90\n1 0.5", "2", "1", "1")}) {
    const auto profile = ParseIesPhotometry(text);
    ASSERT_FALSE(profile.has_value()) << text;
    EXPECT_TRUE(profile.error().contains("fewer values")) << profile.error();
  }
}

TEST(ParseIesPhotometryTest, RefusesAPhotometricTypeLm63DoesNotHave) {
  for (const std::string_view type : {"0", "4", "180"}) {
    EXPECT_FALSE(
        ParseIesPhotometry(ProfileOf("NONE", "2", "1", type)).has_value())
        << type;
  }
}

}  // namespace
}  // namespace umbra::delegate::internal
