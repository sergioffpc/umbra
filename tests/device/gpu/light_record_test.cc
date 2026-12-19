// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the record that a GPU's programs read a light from (see
// src/device/gpu/backend/light_record.h). Each field holds one unit,
// whatever the light's shape. A program that reads a field in the wrong
// unit still compiles, and renders a light of the wrong size. The record is
// right when two things hold:
// - a distant light's angle is in the angular diameter, in radians, and
//   never among the sizes (180 degrees is π);
// - a shape's dimensions, in meters, are in the sizes, and the angular
//   diameter stays 0.

#include "light_record.h"

#include <gtest/gtest.h>

#include <array>
#include <numbers>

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

}  // namespace
}  // namespace umbra::device::gpu::backend
