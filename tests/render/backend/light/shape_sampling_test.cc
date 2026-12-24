// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the points drawn on the lights' shapes (see
// include/umbra/render/backend/light/shape_sampling.h).
//
// Each point comes with the density it was drawn with: how thickly the points
// fall there. A wrong density renders the light too bright or too dark, and
// nothing else looks amiss. So a test draws a million points on each shape,
// counts how many fall in each cell of a grid, and compares the counts with
// those that the density foretells. That is the chi-square test of
// tests/render/backend/integrator/chi_square.h. Its grid is flat, so each
// surface is laid out flat first, in a chart that keeps equal areas equal:
//
// - a rect and a disk are flat already;
// - a sphere is laid out by the height z and the angle φ around it. A cell of
//   height dz and angle dφ holds the area dA = R dz dφ;
// - a cylinder is laid out by the length x along it and the angle φ around it,
//   with dA = R dx dφ.
//
// Other tests check that each point lies on the surface, with the normal of
// the side that emits. They include the corners of the unit square, where the
// random numbers are exactly 0 or 1. The last test tells a shape without an
// area from one that can be sampled.

#include "umbra/render/backend/light/shape_sampling.h"

#include <gtest/gtest.h>

#include <array>
#include <cmath>
#include <cstddef>
#include <numbers>

#include "chi_square.h"
#include "seeded_uniforms.h"
#include "umbra/base/math/plane.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/values.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/render/backend/light/light_shapes.h"

namespace umbra::render::backend::light {
namespace {

using integrator::testing::ChartDensity;
using integrator::testing::ChartPoint;
using integrator::testing::FollowsDensity;
using integrator::testing::SampledRectangle;
// A length of a shape.
using Meters = base::quantity::Meters<float>;
// Two uniforms, as a sampling routine takes them.
using UnitPoint = base::math::Point2f<base::math::UnitSquare>;

// The samples each chi-square test draws.
constexpr std::size_t kSamples = 1000000;

// Each shape with no two sizes alike, so that none passes for another.
constexpr LightShape kSphere{
    .kind = LightShapeKind::kSphere,
    .radius = Meters(0.5F),
};
// See kSphere.
constexpr LightShape kRect{
    .kind = LightShapeKind::kRect,
    .width = Meters(3.0F),
    .height = Meters(0.5F),
};
// See kSphere.
constexpr LightShape kDisk{
    .kind = LightShapeKind::kDisk,
    .radius = Meters(1.5F),
};
// See kSphere.
constexpr LightShape kCylinder{
    .kind = LightShapeKind::kCylinder,
    .radius = Meters(0.25F),
    .length = Meters(4.0F),
};

// Returns the density that the shape's samples claim. It is the same at every
// point.
float DensityOf(const LightShape& shape) {
  return SampleShape(shape, {0.5F, 0.5F}).density.Value();
}

// Returns the angle of the point (`across`, `up`) around the origin, from −π
// to π.
double AngleOf(float across, float up) {
  return std::atan2(static_cast<double>(up), static_cast<double>(across));
}

// The points on a rect follow their density. The rect is charted in its own
// plane.
TEST(SampleShapeTest, FollowsItsDensityOnARect) {
  const auto sampler = [](const UnitPoint& uniform) {
    const ShapeSample sample = SampleShape(kRect, uniform);
    return ChartPoint(static_cast<double>(sample.point.x()),
                      static_cast<double>(sample.point.y()));
  };
  const auto density = [](const ChartPoint& /*point*/) {
    return ChartDensity(DensityOf(kRect));
  };
  EXPECT_TRUE(FollowsDensity(sampler, density,
                             {
                                 .min = {-1.5, -0.25},
                                 .max = {1.5, 0.25},
                                 .columns = 32,
                                 .rows = 32,
                             },
                             kSamples));
}

// The points on a disk follow their density. The disk is charted in its own
// plane, and the density is 0 outside its rim.
TEST(SampleShapeTest, FollowsItsDensityOnADisk) {
  const auto sampler = [](const UnitPoint& uniform) {
    const ShapeSample sample = SampleShape(kDisk, uniform);
    return ChartPoint(static_cast<double>(sample.point.x()),
                      static_cast<double>(sample.point.y()));
  };
  // A little past the rim, where rounding may leave a point.
  constexpr double kRim = 1.5 * (1.0 + 1e-6);
  const auto density = [](const ChartPoint& point) {
    return std::hypot(point.x(), point.y()) <= kRim
               ? ChartDensity(DensityOf(kDisk))
               : ChartDensity();
  };
  EXPECT_TRUE(FollowsDensity(sampler, density,
                             {
                                 .min = {-kRim, -kRim},
                                 .max = {kRim, kRim},
                                 .columns = 32,
                                 .rows = 32,
                             },
                             kSamples));
}

// The points on a sphere follow their density. The sphere is charted by the
// height z and the angle φ around it: dA = R dz dφ.
TEST(SampleShapeTest, FollowsItsDensityOnASphere) {
  const auto sampler = [](const UnitPoint& uniform) {
    const ShapeSample sample = SampleShape(kSphere, uniform);
    return ChartPoint(static_cast<double>(sample.point.z()),
                      AngleOf(sample.point.x(), sample.point.y()));
  };
  const auto density = [](const ChartPoint& /*point*/) {
    return ChartDensity(DensityOf(kSphere) * kSphere.radius.Value());
  };
  EXPECT_TRUE(FollowsDensity(sampler, density,
                             {
                                 .min = {-0.5, -std::numbers::pi},
                                 .max = {0.5, std::numbers::pi},
                                 .columns = 32,
                                 .rows = 32,
                             },
                             kSamples));
}

// The points on a cylinder follow their density. The cylinder is charted by
// the length x and the angle φ around it: dA = R dx dφ.
TEST(SampleShapeTest, FollowsItsDensityOnACylinder) {
  const auto sampler = [](const UnitPoint& uniform) {
    const ShapeSample sample = SampleShape(kCylinder, uniform);
    return ChartPoint(static_cast<double>(sample.point.x()),
                      AngleOf(sample.point.y(), sample.point.z()));
  };
  const auto density = [](const ChartPoint& /*point*/) {
    return ChartDensity(DensityOf(kCylinder) * kCylinder.radius.Value());
  };
  EXPECT_TRUE(FollowsDensity(sampler, density,
                             {
                                 .min = {-2.0, -std::numbers::pi},
                                 .max = {2.0, std::numbers::pi},
                                 .columns = 32,
                                 .rows = 32,
                             },
                             kSamples));
}

// Expects `sample` on the surface of `shape`, within float rounding, with the
// normal of the side it emits from.
void ExpectOnSurface(const LightShape& shape, const ShapeSample& sample) {
  const base::math::Pointf<base::math::Light>& point = sample.point;
  const base::math::Vectorf<base::math::Light> normal =
      sample.normal.AsVector();
  const float radius = shape.radius.Value();
  constexpr float kRounding = 1e-6F;
  EXPECT_NEAR(base::math::Length(normal), 1.0F, kRounding);
  if (shape.kind == LightShapeKind::kRect ||
      shape.kind == LightShapeKind::kDisk) {
    EXPECT_EQ(point.z(), 0.0F);
    EXPECT_FLOAT_EQ(normal.z(), -1.0F);
    return;
  }
  // From the center, or from the axis: R times the outward normal.
  const float along =
      shape.kind == LightShapeKind::kSphere ? point.x() : radius * normal.x();
  EXPECT_NEAR(along, radius * normal.x(), kRounding);
  EXPECT_NEAR(point.y(), radius * normal.y(), kRounding);
  EXPECT_NEAR(point.z(), radius * normal.z(), kRounding);
}

// Every point lies on the surface, with the normal of the side that emits.
// The cases are the corners of the unit square and 1000 random draws, for
// each shape.
TEST(SampleShapeTest, LandsOnTheSurfaceWithItsNormal) {
  integrator::testing::SeededUniforms uniforms;
  for (const LightShape& shape : {kSphere, kRect, kDisk, kCylinder}) {
    for (const UnitPoint& corner : {
             UnitPoint(0.0F, 0.0F),
             UnitPoint(1.0F, 0.0F),
             UnitPoint(0.0F, 1.0F),
             UnitPoint(1.0F, 1.0F),
         }) {
      ExpectOnSurface(shape, SampleShape(shape, corner));
    }
    for (int draw = 0; draw < 1000; ++draw) {
      ExpectOnSurface(shape, SampleShape(shape, uniforms.NextPair()));
    }
  }
}

// HasArea tells a shape that can be sampled by area. A shape of area 0 cannot.
// Nor can a shape whose area overflows, or whose area is so small that 1/A
// overflows.
TEST(HasAreaTest, TellsAShapeWithASurface) {
  for (const LightShape& shape : {kSphere, kRect, kDisk, kCylinder}) {
    EXPECT_TRUE(HasArea(shape));
  }
  EXPECT_FALSE(HasArea({.kind = LightShapeKind::kSphere}));
  EXPECT_FALSE(HasArea({.kind = LightShapeKind::kRect, .width = Meters(1.0F)}));
  EXPECT_FALSE(
      HasArea({.kind = LightShapeKind::kCylinder, .radius = Meters(1.0F)}));
  EXPECT_FALSE(
      HasArea({.kind = LightShapeKind::kDisk, .radius = Meters(1e30F)}));
  EXPECT_FALSE(
      HasArea({.kind = LightShapeKind::kDisk, .radius = Meters(1e-21F)}));
}

}  // namespace
}  // namespace umbra::render::backend::light
