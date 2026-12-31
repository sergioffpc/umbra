// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests the parse of an IES profile's photometry,
// include/umbra/render/frontend/ies/ies_photometry.h.
//
// A profile says how many values it holds before it lists them, and pxrIES,
// the parser of OpenUSD that umbra calls, makes room for as many as the counts
// say. A false count would have it ask for gigabytes. So the tests check both
// sides of the count:
//
// - A profile with too few values for its counts is refused, and the reason
//   says so. That reason comes only from the check that runs before pxrIES.
// - A profile with exactly as many values as it counts reads, whatever
//   separates them. So the check refuses no valid file.
//
// They also check that what reads is a whole table, with one candela for each
// pair of angles.

#include "umbra/render/frontend/ies/ies_photometry.h"

#include <gtest/gtest.h>

#include <expected>
#include <format>
#include <string>
#include <string_view>

#include "umbra/base/quantity/quantity.h"

namespace umbra::render::frontend::ies {
namespace {

// Builds a profile that counts `vertical` and `horizontal` angles, of the
// photometric type `type`. `tilt` is what follows "TILT=", with any TILT data.
// Whatever the counts say, the values listed are those of 2 vertical angles, 0
// and 90, and 1 horizontal angle, 0, with 100 and 50 candelas.
std::string ProfileOf(std::string_view tilt, std::string_view vertical,
                      std::string_view horizontal, std::string_view type) {
  return std::format(
      "IESNA:LM-63-2002\nTILT={}\n1 1000 1 {} {} {} 2 0 0 0\n1 1 100\n0 90\n"
      "0\n100 50\n",
      tilt, vertical, horizontal, type);
}

// A profile with exactly as many values as it counts reads, for every form
// of the TILT line. The included count says 2 TILT angles and has their 2
// factors. The text ends at the last candela, so nothing is left over.
TEST(ParseIesPhotometryTest, ReadsAsManyValuesAsItCounts) {
  for (const std::string_view tilt :
       {"NONE", "lamp.dat", "INCLUDE\n1\n2\n0, 90\n1,0.5"}) {
    const auto profile = ParseIesPhotometry(ProfileOf(tilt, "2", "1", "1"));
    ASSERT_TRUE(profile.has_value()) << tilt << ": " << profile.error();
    EXPECT_EQ(profile->vertical_angles.size(), 2U) << tilt;
    EXPECT_EQ(profile->candelas.front(),
              base::quantity::Candelas<float>(100.0F))
        << tilt;
    EXPECT_EQ(profile->candelas.at(1), base::quantity::Candelas<float>(50.0F))
        << tilt;
  }
}

// The photometry holds what the file's photometry gives, and nothing else.
// It has one candela for each pair of angles. Its vertical angles start at
// the nadir, and its power is above 0.
TEST(ParseIesPhotometryTest, GivesACandelaForEachPairOfAngles) {
  const std::expected<IesPhotometry, std::string> photometry =
      ParseIesPhotometry(ProfileOf("NONE", "2", "1", "1"));
  ASSERT_TRUE(photometry.has_value()) << photometry.error();
  EXPECT_EQ(photometry->candelas.size(),
            photometry->vertical_angles.size() *
                photometry->horizontal_angles.size());
  EXPECT_EQ(photometry->vertical_angles.front(),
            base::quantity::Radians<float>(0.0F));
  EXPECT_GT(photometry->power, base::quantity::Candelas<float>(0.0F));
}

// A negative count of TILT angles spoils only the TILT data, which the TILT
// parser refuses. The photometry after the TILT data still reads.
TEST(ParseIesPhotometryTest, ReadsPastANegativeTiltCount) {
  const auto profile =
      ParseIesPhotometry(ProfileOf("INCLUDE\n1\n-2", "2", "1", "1"));
  ASSERT_TRUE(profile.has_value()) << profile.error();
  EXPECT_EQ(profile->candelas.front(), base::quantity::Candelas<float>(100.0F));
}

// The parse refuses a count beyond the values the text holds. The cases
// are huge and negative counts of vertical and horizontal angles, and a
// huge count of TILT angles.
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

// The parse refuses a photometric type other than 1, 2 or 3. The cases are
// 0, 4 and 180.
TEST(ParseIesPhotometryTest, RefusesAPhotometricTypeLm63DoesNotHave) {
  for (const std::string_view type : {"0", "4", "180"}) {
    EXPECT_FALSE(
        ParseIesPhotometry(ProfileOf("NONE", "2", "1", type)).has_value())
        << type;
  }
}

}  // namespace
}  // namespace umbra::render::frontend::ies
