// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the record a GPU's programs read a light from (see
// src/device/gpu/backend/light_record.h). Each field holds one unit whatever
// the light's shape, since a program that reads a field in the wrong unit
// compiles and renders a light of the wrong size. It is right when a distant
// light's angle, which the render data gives in degrees, is in the angular
// diameter in radians, 180 degrees being π, and never among the sizes, and
// when a shape's dimensions, in meters, are in the sizes and leave the
// angular diameter 0.

#include "light_record.h"

#include <gtest/gtest.h>

#include <array>
#include <numbers>

#include "umbra/device/render_data.h"

namespace umbra::device::gpu::backend {
namespace {

// The record of a light of `shape`, every other member at its default.
LightRecord RecordOfShape(const device::Light::Shape& shape) {
  device::Light light;
  light.shape = shape;
  return RecordOf(light);
}

// The sun's angle, 0.53 degrees, is 0.53·π/180 radians, in a field of its
// own.
TEST(LightRecordTest, HoldsADistantLightsAngleInRadiansApartFromTheSizes) {
  const LightRecord record =
      RecordOfShape(device::Light::Distant{.angle = 0.53});
  EXPECT_FLOAT_EQ(record.angular_diameter,
                  static_cast<float>(0.53 * std::numbers::pi / 180.0));
  EXPECT_EQ(record.size, (std::array{0.0F, 0.0F}));
}

// A cylinder's length and radius are its sizes, and it has no angle.
TEST(LightRecordTest, HoldsAShapesDimensionsInMetersAndNoAngle) {
  const LightRecord record =
      RecordOfShape(device::Light::Cylinder{.length = 2.0, .radius = 0.25});
  EXPECT_EQ(record.size, (std::array{2.0F, 0.25F}));
  EXPECT_EQ(record.angular_diameter, 0.0F);
}

}  // namespace
}  // namespace umbra::device::gpu::backend
