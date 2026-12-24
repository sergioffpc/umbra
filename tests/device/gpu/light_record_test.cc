// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the record that a GPU's programs read a light from
// (src/device/gpu/backend/light_record.h). One plain record serves every shape
// of light. So a number put into the wrong field, or in the wrong unit, still
// compiles, and renders a light of the wrong size. The record is right when
// four things hold:
// - a distant light's angle is in the angular diameter, in radians, and never
//   among the sizes (180 degrees is π);
// - a shape's dimensions, in meters, are in the sizes, and the angular diameter
//   stays 0;
// - the emission keeps its units: nits, stops and an ACEScg color;
// - a field beside the color temperature says whether the light has one, so no
//   temperature stands for none.

#include "light_record.h"

#include <gtest/gtest.h>

#include <array>
#include <numbers>

#include "umbra/base/colorimetry/color.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/contract/prim/render_data.h"

namespace umbra::device::gpu::backend {
namespace {

// Makes the record of a light of `shape`, every other member at its
// default.
LightRecord RecordOfShape(const contract::prim::Light::Shape& shape) {
  contract::prim::Light light;
  light.shape = shape;
  return RecordOf(light);
}

// A distant light's angle is in radians, in a field of its own. The sun's
// angle, 0.53 degrees, becomes 0.53·π/180 radians, and the sizes stay 0.
TEST(LightRecordTest, HoldsADistantLightsAngleInRadiansApartFromTheSizes) {
  const LightRecord record = RecordOfShape(contract::prim::Light::Distant{
      .angular_diameter =
          base::quantity::ToRadians(base::quantity::Degrees<double>(0.53))});
  EXPECT_FLOAT_EQ(record.angular_diameter.Value(),
                  static_cast<float>(0.53 * std::numbers::pi / 180.0));
  EXPECT_EQ(record.size, (std::array{base::quantity::Meters<float>(),
                                     base::quantity::Meters<float>()}));
}

// A shape's dimensions are its sizes, and it has no angle. A cylinder's
// length and radius, 2 m and 0.25 m, are its sizes.
TEST(LightRecordTest, HoldsAShapesDimensionsInMetersAndNoAngle) {
  const LightRecord record = RecordOfShape(contract::prim::Light::Cylinder{
      .length = base::quantity::Meters<double>(2.0),
      .radius = base::quantity::Meters<double>(0.25),
  });
  EXPECT_EQ(record.size, (std::array{base::quantity::Meters<float>(2.0F),
                                     base::quantity::Meters<float>(0.25F)}));
  EXPECT_EQ(record.angular_diameter, base::quantity::Radians<float>());
}

// The emission is held as the light gives it. A light of 5 nits, exposed
// 2 stops up, of color (0.25, 0.5, 1), gives those three to the record.
TEST(LightRecordTest, HoldsTheEmissionInItsUnits) {
  contract::prim::Light light;
  light.intensity = base::quantity::Nits<float>(5.0F);
  light.exposure = base::quantity::Stops<float>(2.0F);
  light.color = {.rgb = {0.25F, 0.5F, 1.0F}};
  const LightRecord record = RecordOf(light);
  EXPECT_EQ(record.intensity, base::quantity::Nits<float>(5.0F));
  EXPECT_EQ(record.exposure, base::quantity::Stops<float>(2.0F));
  EXPECT_EQ(record.color.rgb, (std::array{0.25F, 0.5F, 1.0F}));
}

// A light without a color temperature says so in its tint. A light at
// 2700 K holds that temperature, beside a tint of kBlackbody.
TEST(LightRecordTest, SaysWhetherABlackbodyTintsTheColor) {
  contract::prim::Light light;
  EXPECT_EQ(RecordOf(light).tint, Tint::kNone);
  light.color_temperature = base::quantity::Kelvins<float>(2700.0F);
  const LightRecord record = RecordOf(light);
  EXPECT_EQ(record.tint, Tint::kBlackbody);
  EXPECT_EQ(record.color_temperature, base::quantity::Kelvins<float>(2700.0F));
}

}  // namespace
}  // namespace umbra::device::gpu::backend
