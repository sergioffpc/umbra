// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests the tilt factor, the inclination and the TILT parser of
// include/umbra/render/frontend/ies/ies_tilt.h, which explains all three.
//
// - The tilt factor is right when it has three properties. At a tilt angle, it
//   is the file's factor. Between two angles, it changes in a straight line.
//   Before the first angle and beyond the last, it stays the same. Every
//   inclination falls in one of these cases, so together they leave no other
//   answer.
// - The inclination is right when it is the angle between the light's −Z
//   axis and straight down. Lights turned by 0, 60, 90 and 180 degrees, on
//   stages whose up is Y and Z, have answers known by hand. Moving or scaling
//   the light changes nothing.
// - The parser is right when it reads each form of the TILT line: NONE,
//   INCLUDE and a file name. It must also refuse each way data can break
//   LM-63: the geometry, the angles' order and range, negative factors, and
//   counts that do not match the values.

#include "umbra/render/frontend/ies/ies_tilt.h"

#include <gtest/gtest.h>

#include <array>
#include <format>
#include <string>
#include <string_view>

#include "umbra/base/math/spaces.h"
#include "umbra/base/math/transform.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/render/frontend/delegate/gf.h"

namespace umbra::render::frontend::ies {
namespace {

// Converts `degrees`, as a file and these tests write angles, into
// radians.
constexpr base::quantity::Radians<double> Angle(double degrees) {
  return base::quantity::ToRadians(base::quantity::Degrees<double>(degrees));
}

// A lamp whose output falls from 1 when it hangs down, to 0.6 when level,
// to 0.2 when it points up.
const IesTilt kTilt{
    .geometry = LampGeometry::kVertical,
    .angles = {Angle(0.0), Angle(90.0), Angle(180.0)},
    .factors = {1.0F, 0.6F, 0.2F},
};

// The factor at a tilt angle is the file's, with no interpolation error.
// The case is each of the three angles.
TEST(IesTiltFactorTest, IsTheFactorOfATiltAngle) {
  EXPECT_FLOAT_EQ(IesTiltFactor(kTilt, Angle(0.0)), 1.0F);
  EXPECT_FLOAT_EQ(IesTiltFactor(kTilt, Angle(90.0)), 0.6F);
  EXPECT_FLOAT_EQ(IesTiltFactor(kTilt, Angle(180.0)), 0.2F);
}

// The factor is linear between two angles. Midway and a quarter of the way
// between two angles, it is midway and a quarter of the way between theirs.
TEST(IesTiltFactorTest, InterpolatesLinearlyBetweenTiltAngles) {
  EXPECT_FLOAT_EQ(IesTiltFactor(kTilt, Angle(45.0)), 0.8F);
  EXPECT_FLOAT_EQ(IesTiltFactor(kTilt, Angle(135.0)), 0.4F);
  EXPECT_FLOAT_EQ(IesTiltFactor(kTilt, Angle(22.5)), 0.9F);
}

// The factor holds outside the angles. Below 30° it is the first factor,
// and above 60° the last.
TEST(IesTiltFactorTest, HoldsTheFactorOfTheFirstOrLastAngleBeyondThem) {
  const IesTilt tilt{
      .geometry = LampGeometry::kVertical,
      .angles = {Angle(30.0), Angle(60.0)},
      .factors = {0.5F, 0.7F},
  };
  EXPECT_FLOAT_EQ(IesTiltFactor(tilt, Angle(0.0)), 0.5F);
  EXPECT_FLOAT_EQ(IesTiltFactor(tilt, Angle(180.0)), 0.7F);
}

// A table of one angle gives one factor at every inclination. The case is
// 0° and 120°, on either side of the single angle at 45°.
TEST(IesTiltFactorTest, IsConstantForASingleAngle) {
  const IesTilt tilt{.geometry = LampGeometry::kHorizontalAlongAxis,
                     .angles = {Angle(45.0)},
                     .factors = {0.8F}};
  EXPECT_FLOAT_EQ(IesTiltFactor(tilt, Angle(0.0)), 0.8F);
  EXPECT_FLOAT_EQ(IesTiltFactor(tilt, Angle(120.0)), 0.8F);
}

// A light's placement in the world, as the delegate samples it.
using LightToWorld =
    base::math::Transformd<base::math::Light, base::math::World>;

// Builds the transform whose four rows of four numbers are `numbers`, one row
// after another. The first three rows say where the transform carries +X, +Y
// and +Z, and the last where it carries the origin
// (include/umbra/base/math/transform.h). So the third row, negated, is where
// the light's −Z axis aims.
LightToWorld Rows(const std::array<double, 16>& numbers) {
  return delegate::TransformOfRows<base::math::Light, base::math::World>(
      numbers);
}

// The transform that changes nothing: the light is as its own space has it.
constexpr LightToWorld kIdentity;

// A rotation by 90° about X: −Z turns to +Y.
constexpr std::array<double, 16> kRotateXBy90{
    1.0, 0.0,  0.0, 0.0,  //
    0.0, 0.0,  1.0, 0.0,  //
    0.0, -1.0, 0.0, 0.0,  //
    0.0, 0.0,  0.0, 1.0,
};

// A rotation by −90° about X: −Z turns to −Y. The transform also scales by 2
// and moves the light, and neither changes where it aims.
constexpr std::array<double, 16> kRotateXByMinus90{
    2.0, 0.0, 0.0,  0.0,  //
    0.0, 0.0, -2.0, 0.0,  //
    0.0, 2.0, 0.0,  0.0,  //
    5.0, 6.0, 7.0,  1.0,
};

// A rotation by 60° about Y: −Z turns to (−sin 60°, 0, −cos 60°).
constexpr double kCos60 = 0.5;
constexpr double kSin60 = 0.8660254037844386;
constexpr std::array<double, 16> kRotateYBy60{
    kCos60, 0.0, -kSin60, 0.0,  //
    0.0,    0.0, 1.0,     0.0,  //
    kSin60, 0.0, kCos60,  0.0,  //
    0.0,    0.0, 0.0,     1.0,
};

// Returns the inclination, in degrees, of a light placed by
// `light_to_world` on a stage whose up is `up_axis`.
double InclinationInDegrees(const LightToWorld& light_to_world,
                            UpAxis up_axis) {
  return base::quantity::ToDegrees(IesInclination(light_to_world, up_axis))
      .Value();
}

// The inclination is 0 when the nadir points down. The case is an unrotated
// light on a Z-up stage, where its −Z axis is the down direction.
TEST(IesInclinationTest, IsZeroForALightFacingDownAZUpStage) {
  EXPECT_NEAR(InclinationInDegrees(kIdentity, UpAxis::kZ), 0.0, 1e-9);
}

// The inclination is 90° when the light aims level. The case is an unrotated
// light on a Y-up stage, where its −Z axis is horizontal.
TEST(IesInclinationTest, IsLevelForAnUnrotatedLightOnAYUpStage) {
  EXPECT_NEAR(InclinationInDegrees(kIdentity, UpAxis::kY), 90.0, 1e-9);
}

// The inclination follows the light's rotation, and only the rotation. The
// cases are rotations whose inclination is known by hand. One of them also
// scales and moves the light, which leaves the angle as it is.
TEST(IesInclinationTest, FollowsTheLightsRotation) {
  EXPECT_NEAR(InclinationInDegrees(Rows(kRotateXBy90), UpAxis::kY), 180.0,
              1e-9);
  EXPECT_NEAR(InclinationInDegrees(Rows(kRotateXByMinus90), UpAxis::kY), 0.0,
              1e-9);
  EXPECT_NEAR(InclinationInDegrees(Rows(kRotateYBy60), UpAxis::kZ), 60.0, 1e-9);
  EXPECT_NEAR(InclinationInDegrees(Rows(kRotateYBy60), UpAxis::kY), 90.0, 1e-9);
}

// A light whose nadir has no length has an inclination of 0. Dividing by that
// length would give 0 / 0, a NaN. The case is a transform that flattens the
// light along Z, so that its −Z axis is the zero vector.
TEST(IesInclinationTest, IsZeroWhenTheNadirHasNoLength) {
  // The third row, where +Z goes, is all zeros.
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

// The photometry that follows the TILT data of a profile.
constexpr std::string_view kPhotometry =
    "1 1000 1 2 1 1 2 0 0 0\n1 1 100\n0 90\n0\n100 50\n";

// TILT=NONE reads as no TILT data. The line ends with \r\n, as the
// header's lines do.
TEST(ParseIesTiltLineTest, ReadsNone) {
  const std::string profile =
      std::format("{}TILT=NONE\r\n{}", kHeader, kPhotometry);
  const auto line = ParseIesTiltLine(profile);
  ASSERT_TRUE(line.has_value()) << line.error();
  EXPECT_EQ(*line, IesTiltLine(IesTiltNone{}));
}

// Included data reads whatever separates its values. Commas, spaces and
// line breaks all separate values, and the data may break its lines
// anywhere. The photometry after the data is left alone.
TEST(ParseIesTiltLineTest, ReadsIncludedData) {
  const std::string profile = std::format(
      "{}TILT=INCLUDE\r\n1\r\n3\r\n0, 90 ,180\r\n1.0 0.6\r\n0.2\r\n{}", kHeader,
      kPhotometry);
  const auto line = ParseIesTiltLine(profile);
  ASSERT_TRUE(line.has_value()) << line.error();
  EXPECT_EQ(*line, IesTiltLine(kTilt));
}

// A TILT file's name is the rest of the line, trimmed. The spaces inside
// the name are kept.
TEST(ParseIesTiltLineTest, ReadsTheNameOfATiltFile) {
  const std::string profile =
      std::format("{}TILT= lamp tilt.dat \r\n{}", kHeader, kPhotometry);
  const auto line = ParseIesTiltLine(profile);
  ASSERT_TRUE(line.has_value()) << line.error();
  EXPECT_EQ(*line, IesTiltLine(IesTiltFile{.name = "lamp tilt.dat"}));
}

// A profile must have a TILT line. The case is a header alone.
TEST(ParseIesTiltLineTest, FailsWithoutATiltLine) {
  EXPECT_FALSE(ParseIesTiltLine(kHeader).has_value());
}

// The geometry must be 1, 2 or 3. The case is a geometry of 4.
TEST(ParseIesTiltLineTest, FailsOnAGeometryOutsideOneToThree) {
  const std::string profile =
      std::format("{}TILT=INCLUDE\n4\n2\n0 90\n1 1\n{}", kHeader, kPhotometry);
  const auto line = ParseIesTiltLine(profile);
  ASSERT_FALSE(line.has_value());
  EXPECT_TRUE(line.error().contains("geometry")) << line.error();
}

// The angles must strictly ascend within 0 and 180. The cases are
// descending, repeated, above 180 and negative angles. Each would break the
// binary search or the range of an inclination.
TEST(ParseIesTiltLineTest, FailsOnAnglesThatDoNotAscendWithinZeroAnd180) {
  for (const std::string_view angles : {"90 0", "0 0", "0 190", "-5 90"}) {
    const std::string profile = std::format("{}TILT=INCLUDE\n1\n2\n{}\n1 1\n{}",
                                            kHeader, angles, kPhotometry);
    const auto line = ParseIesTiltLine(profile);
    ASSERT_FALSE(line.has_value()) << angles;
    EXPECT_TRUE(line.error().contains("angles")) << line.error();
  }
}

// A factor must not be negative. The case is a factor of -0.5.
TEST(ParseIesTiltLineTest, FailsOnANegativeFactor) {
  const std::string profile = std::format(
      "{}TILT=INCLUDE\n1\n2\n0 90\n1 -0.5\n{}", kHeader, kPhotometry);
  const auto line = ParseIesTiltLine(profile);
  ASSERT_FALSE(line.has_value());
  EXPECT_TRUE(line.error().contains("factors")) << line.error();
}

// The count must match the values that follow. The cases are a count of 0,
// a negative count, and a count above the values left.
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

// The count must be an integer. The case is a count of 2.0.
TEST(ParseIesTiltLineTest, FailsOnACountThatIsNotAnInteger) {
  const std::string profile = std::format(
      "{}TILT=INCLUDE\n1\n2.0\n0 90\n1 1\n{}", kHeader, kPhotometry);
  const auto line = ParseIesTiltLine(profile);
  ASSERT_FALSE(line.has_value());
  EXPECT_TRUE(line.error().contains("integer")) << line.error();
}

// INCLUDE means included data only when it follows the equals sign at
// once. After a space, INCLUDE reads as the name of a TILT file.
TEST(ParseIesTiltLineTest, ReadsIncludeAfterASpaceAsTheNameOfAFile) {
  const std::string profile =
      std::format("{}TILT= INCLUDE\n{}", kHeader, kPhotometry);
  const auto line = ParseIesTiltLine(profile);
  ASSERT_TRUE(line.has_value()) << line.error();
  EXPECT_EQ(*line, IesTiltLine(IesTiltFile{.name = "INCLUDE"}));
}

// A TILT file reads as the data alone. The case is the data of kTilt.
TEST(ParseIesTiltFileTest, ReadsItsData) {
  const auto tilt = ParseIesTiltFile("1\n3\n0 90 180\n1 0.6 0.2\n");
  ASSERT_TRUE(tilt.has_value()) << tilt.error();
  EXPECT_EQ(*tilt, kTilt);
}

// A TILT file holds its data alone. So values short of the count and
// values beyond it both fail.
TEST(ParseIesTiltFileTest, FailsOnACountThatDoesNotMatchItsValues) {
  for (const std::string_view text :
       {"1\n3\n0 90 180\n1 0.6\n", "1\n2\n0 90 180\n1 0.6 0.2\n"}) {
    const auto tilt = ParseIesTiltFile(text);
    ASSERT_FALSE(tilt.has_value()) << text;
    EXPECT_TRUE(tilt.error().contains("count")) << tilt.error();
  }
}

// Every value must be a number. The case is an angle written as a word.
TEST(ParseIesTiltFileTest, FailsOnAValueThatIsNotANumber) {
  EXPECT_FALSE(ParseIesTiltFile("1\n2\n0 ninety\n1 1\n").has_value());
}

}  // namespace
}  // namespace umbra::render::frontend::ies
