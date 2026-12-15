// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the tilt factor, the inclination and the TILT parser of
// src/delegate/ies_tilt.h. A tilt factor is right when it is exactly the
// file's factor at a tilt angle, linear between two angles, and held
// beyond the first and the last: these are the three cases of the
// interpolation, so together they fix it everywhere. The inclination is
// right when it is the angle between the light's -Z axis and gravity for
// rotations whose answer is known by hand (0, 60, 90 and 180 degrees, on
// Y-up and Z-up stages), and when a matrix's scale and translation change
// nothing. The parser is right when it reads each form of the TILT line
// (NONE, INCLUDE, a file name) and refuses each way data can break LM-63
// (geometry, angle order and range, negative factors, counts that do not
// match the values).

#include "ies_tilt.h"

#include <gtest/gtest.h>

#include <array>
#include <format>
#include <string>
#include <string_view>

#include "gf.h"
#include "umbra/core/quantity.h"
#include "umbra/math/spaces.h"
#include "umbra/math/transform.h"

namespace umbra::delegate::internal {
namespace {

// The angle of `degrees`, as a file and these tests write it.
constexpr core::Radians<double> Angle(double degrees) {
  return core::ToRadians(core::Degrees<double>(degrees));
}

// A lamp whose output falls from 1 when hanging down to 0.6 when level and
// 0.2 when pointing up.
const IesTilt kTilt{
    .geometry = 1,
    .angles = {Angle(0.0), Angle(90.0), Angle(180.0)},
    .factors = {1.0F, 0.6F, 0.2F},
};

// At a tilt angle the factor is the file's, with no interpolation error.
TEST(IesTiltFactorTest, IsTheFactorOfATiltAngle) {
  EXPECT_FLOAT_EQ(IesTiltFactor(kTilt, Angle(0.0)), 1.0F);
  EXPECT_FLOAT_EQ(IesTiltFactor(kTilt, Angle(90.0)), 0.6F);
  EXPECT_FLOAT_EQ(IesTiltFactor(kTilt, Angle(180.0)), 0.2F);
}

// Midway and a quarter of the way between two angles, the factor is
// midway and a quarter of the way between theirs.
TEST(IesTiltFactorTest, InterpolatesLinearlyBetweenTiltAngles) {
  EXPECT_FLOAT_EQ(IesTiltFactor(kTilt, Angle(45.0)), 0.8F);
  EXPECT_FLOAT_EQ(IesTiltFactor(kTilt, Angle(135.0)), 0.4F);
  EXPECT_FLOAT_EQ(IesTiltFactor(kTilt, Angle(22.5)), 0.9F);
}

TEST(IesTiltFactorTest, HoldsTheFactorOfTheFirstOrLastAngleBeyondThem) {
  const IesTilt tilt{
      .geometry = 1,
      .angles = {Angle(30.0), Angle(60.0)},
      .factors = {0.5F, 0.7F},
  };
  EXPECT_FLOAT_EQ(IesTiltFactor(tilt, Angle(0.0)), 0.5F);
  EXPECT_FLOAT_EQ(IesTiltFactor(tilt, Angle(180.0)), 0.7F);
}

TEST(IesTiltFactorTest, IsConstantForASingleAngle) {
  const IesTilt tilt{.geometry = 2, .angles = {Angle(45.0)}, .factors = {0.8F}};
  EXPECT_FLOAT_EQ(IesTiltFactor(tilt, Angle(0.0)), 0.8F);
  EXPECT_FLOAT_EQ(IesTiltFactor(tilt, Angle(120.0)), 0.8F);
}

// A light's placement in the world, as the delegate samples it.
using LightToWorld = math::Transformd<math::Light, math::World>;

// The transform for row vectors whose numbers, row-major, are `numbers`
// (see include/umbra/math/transform.h): the third row is the image of +Z.
LightToWorld Rows(const std::array<double, 16>& numbers) {
  return TransformOfRows<math::Light, math::World>(numbers);
}

constexpr LightToWorld kIdentity;

// A rotation by 90 degrees about X: -Z turns to +Y.
constexpr std::array<double, 16> kRotateXBy90{
    1.0, 0.0,  0.0, 0.0,  //
    0.0, 0.0,  1.0, 0.0,  //
    0.0, -1.0, 0.0, 0.0,  //
    0.0, 0.0,  0.0, 1.0,
};

// A rotation by -90 degrees about X: -Z turns to -Y. Scaled by 2 and
// translated, which change nothing.
constexpr std::array<double, 16> kRotateXByMinus90{
    2.0, 0.0, 0.0,  0.0,  //
    0.0, 0.0, -2.0, 0.0,  //
    0.0, 2.0, 0.0,  0.0,  //
    5.0, 6.0, 7.0,  1.0,
};

// A rotation by 60 degrees about Y: -Z turns to (-sin 60, 0, -cos 60).
constexpr double kCos60 = 0.5;
constexpr double kSin60 = 0.8660254037844386;
constexpr std::array<double, 16> kRotateYBy60{
    kCos60, 0.0, -kSin60, 0.0,  //
    0.0,    0.0, 1.0,     0.0,  //
    kSin60, 0.0, kCos60,  0.0,  //
    0.0,    0.0, 0.0,     1.0,
};

// The inclination, in degrees, of a light placed by `light_to_world` on a
// stage whose up is `up_axis`.
double InclinationInDegrees(const LightToWorld& light_to_world,
                            UpAxis up_axis) {
  return core::ToDegrees(IesInclination(light_to_world, up_axis)).Value();
}

// An unrotated light's -Z axis is the down direction of a Z-up stage.
TEST(IesInclinationTest, IsZeroForALightFacingDownAZUpStage) {
  EXPECT_NEAR(InclinationInDegrees(kIdentity, UpAxis::kZ), 0.0, 1e-9);
}

// On a Y-up stage, -Z is horizontal: the light aims level.
TEST(IesInclinationTest, IsLevelForAnUnrotatedLightOnAYUpStage) {
  EXPECT_NEAR(InclinationInDegrees(kIdentity, UpAxis::kY), 90.0, 1e-9);
}

// Rotations whose inclination is known by hand, one of them scaled and
// translated: the nadir is a direction, so only the rotation counts.
TEST(IesInclinationTest, FollowsTheLightsRotation) {
  EXPECT_NEAR(InclinationInDegrees(Rows(kRotateXBy90), UpAxis::kY), 180.0,
              1e-9);
  EXPECT_NEAR(InclinationInDegrees(Rows(kRotateXByMinus90), UpAxis::kY), 0.0,
              1e-9);
  EXPECT_NEAR(InclinationInDegrees(Rows(kRotateYBy60), UpAxis::kZ), 60.0, 1e-9);
  EXPECT_NEAR(InclinationInDegrees(Rows(kRotateYBy60), UpAxis::kY), 90.0, 1e-9);
}

// A degenerate matrix gives 0 rather than the NaN of acos(0 / 0).
TEST(IesInclinationTest, IsZeroWhenTheNadirHasNoLength) {
  // Flattened along Z.
  constexpr std::array<double, 16> kFlat{
      1.0, 0.0, 0.0, 0.0,  //
      0.0, 1.0, 0.0, 0.0,  //
      0.0, 0.0, 0.0, 0.0,  //
      0.0, 0.0, 0.0, 1.0,
  };
  EXPECT_EQ(IesInclination(Rows(kFlat), UpAxis::kY), Angle(0.0));
}

// The header of a profile, before its TILT line.
constexpr std::string_view kHeader =
    "IESNA:LM-63-2002\r\n[TEST] tilt\r\n[MANUFAC] umbra\r\n";

// What follows the TILT data of a profile: its photometry.
constexpr std::string_view kPhotometry =
    "1 1000 1 2 1 1 2 0 0 0\n1 1 100\n0 90\n0\n100 50\n";

TEST(ParseIesTiltLineTest, ReadsNone) {
  const std::string profile =
      std::format("{}TILT=NONE\r\n{}", kHeader, kPhotometry);
  const auto line = ParseIesTiltLine(profile);
  ASSERT_TRUE(line.has_value()) << line.error();
  EXPECT_EQ(*line, IesTiltLine(IesTiltNone{}));
}

// Commas, spaces and line breaks all separate values, and the data may
// break its lines anywhere; the photometry after it is left alone.
TEST(ParseIesTiltLineTest, ReadsIncludedData) {
  const std::string profile = std::format(
      "{}TILT=INCLUDE\r\n1\r\n3\r\n0, 90 ,180\r\n1.0 0.6\r\n0.2\r\n{}", kHeader,
      kPhotometry);
  const auto line = ParseIesTiltLine(profile);
  ASSERT_TRUE(line.has_value()) << line.error();
  EXPECT_EQ(*line, IesTiltLine(kTilt));
}

// The name is the rest of the line, trimmed, inner spaces kept.
TEST(ParseIesTiltLineTest, ReadsTheNameOfATiltFile) {
  const std::string profile =
      std::format("{}TILT= lamp tilt.dat \r\n{}", kHeader, kPhotometry);
  const auto line = ParseIesTiltLine(profile);
  ASSERT_TRUE(line.has_value()) << line.error();
  EXPECT_EQ(*line, IesTiltLine(IesTiltFile{.name = "lamp tilt.dat"}));
}

TEST(ParseIesTiltLineTest, FailsWithoutATiltLine) {
  EXPECT_FALSE(ParseIesTiltLine(kHeader).has_value());
}

TEST(ParseIesTiltLineTest, FailsOnAGeometryOutsideOneToThree) {
  const std::string profile =
      std::format("{}TILT=INCLUDE\n4\n2\n0 90\n1 1\n{}", kHeader, kPhotometry);
  const auto line = ParseIesTiltLine(profile);
  ASSERT_FALSE(line.has_value());
  EXPECT_TRUE(line.error().contains("geometry")) << line.error();
}

// Descending, repeated, above 180 and negative angles: each would break
// the binary search or the range of an inclination.
TEST(ParseIesTiltLineTest, FailsOnAnglesThatDoNotAscendWithinZeroAnd180) {
  for (const std::string_view angles : {"90 0", "0 0", "0 190", "-5 90"}) {
    const std::string profile = std::format("{}TILT=INCLUDE\n1\n2\n{}\n1 1\n{}",
                                            kHeader, angles, kPhotometry);
    const auto line = ParseIesTiltLine(profile);
    ASSERT_FALSE(line.has_value()) << angles;
    EXPECT_TRUE(line.error().contains("angles")) << line.error();
  }
}

TEST(ParseIesTiltLineTest, FailsOnANegativeFactor) {
  const std::string profile = std::format(
      "{}TILT=INCLUDE\n1\n2\n0 90\n1 -0.5\n{}", kHeader, kPhotometry);
  const auto line = ParseIesTiltLine(profile);
  ASSERT_FALSE(line.has_value());
  EXPECT_TRUE(line.error().contains("factors")) << line.error();
}

// A count of 0, a negative count, and a count above the values left.
TEST(ParseIesTiltLineTest, FailsOnACountWithoutAsManyValues) {
  for (const std::string_view data :
       {"1\n0\n", "1\n-2\n", "1\n3\n0 90 180\n1"}) {
    const std::string profile =
        std::format("{}TILT=INCLUDE\n{}", kHeader, data);
    const auto line = ParseIesTiltLine(profile);
    ASSERT_FALSE(line.has_value()) << data;
    EXPECT_TRUE(line.error().contains("count")) << line.error();
  }
}

TEST(ParseIesTiltLineTest, FailsOnACountThatIsNotAnInteger) {
  const std::string profile = std::format(
      "{}TILT=INCLUDE\n1\n2.0\n0 90\n1 1\n{}", kHeader, kPhotometry);
  const auto line = ParseIesTiltLine(profile);
  ASSERT_FALSE(line.has_value());
  EXPECT_TRUE(line.error().contains("integer")) << line.error();
}

// The photometry starts after included data only when INCLUDE follows the
// equals sign at once.
TEST(ParseIesTiltLineTest, ReadsIncludeAfterASpaceAsTheNameOfAFile) {
  const std::string profile =
      std::format("{}TILT= INCLUDE\n{}", kHeader, kPhotometry);
  const auto line = ParseIesTiltLine(profile);
  ASSERT_TRUE(line.has_value()) << line.error();
  EXPECT_EQ(*line, IesTiltLine(IesTiltFile{.name = "INCLUDE"}));
}

TEST(ParseIesTiltFileTest, ReadsItsData) {
  const auto tilt = ParseIesTiltFile("1\n3\n0 90 180\n1 0.6 0.2\n");
  ASSERT_TRUE(tilt.has_value()) << tilt.error();
  EXPECT_EQ(*tilt, kTilt);
}

// A TILT file holds its data alone, so values short of the count and
// values beyond it both fail.
TEST(ParseIesTiltFileTest, FailsOnACountThatDoesNotMatchItsValues) {
  for (const std::string_view text :
       {"1\n3\n0 90 180\n1 0.6\n", "1\n2\n0 90 180\n1 0.6 0.2\n"}) {
    const auto tilt = ParseIesTiltFile(text);
    ASSERT_FALSE(tilt.has_value()) << text;
    EXPECT_TRUE(tilt.error().contains("count")) << tilt.error();
  }
}

TEST(ParseIesTiltFileTest, FailsOnAValueThatIsNotANumber) {
  EXPECT_FALSE(ParseIesTiltFile("1\n2\n0 ninety\n1 1\n").has_value());
}

}  // namespace
}  // namespace umbra::delegate::internal
