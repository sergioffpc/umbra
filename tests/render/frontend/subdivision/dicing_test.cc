// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the dicing measure
// (include/umbra/render/frontend/subdivision/dicing.h). Dicing promises that a
// segment of an edge looks no longer than the dicing rate from the view
// that shows the surface largest, and is no finer than that view needs. The
// tests check the four parts that the promise is made of:
//
// 1. For a perspective camera, a length on screen is the pixels per radian
//    times ℓ / d. d is the distance to the nearer end, and no less than the
//    near clipping distance.
// 2. For an orthographic camera, the distance plays no part.
// 3. The edge rate is p / r rounded up, from 1 to kMaxEdgeRate.
// 4. The viewpoint is the pair of an instance and an eye that shows the
//    instance largest over the shutter:
//    a. Instances of one scale compare by their distance to the eye. It is
//       measured to the box around the instance, in world space.
//    b. Instances of different scales compare by scale over distance.
//    c. For an orthographic camera, they compare by scale alone.

#include "umbra/render/frontend/subdivision/dicing.h"

#include <gtest/gtest.h>

#include <array>
#include <limits>
#include <numbers>
#include <span>
#include <vector>

#include "umbra/base/math/spaces.h"
#include "umbra/base/math/transform.h"
#include "umbra/base/math/values.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/contract/prim/render_data.h"
#include "umbra/render/frontend/delegate/gf.h"

namespace umbra::render::frontend::subdivision {
namespace {

// An instance's transform, as render data holds it.
using ObjectToWorld =
    base::math::Transformd<base::math::Object, base::math::World>;

// A transform that moves by `offset`, in meters.
ObjectToWorld Translation(double offset_x, double offset_y, double offset_z) {
  const std::array<double, 16> numbers{
      1.0,      0.0,      0.0,      0.0,  //
      0.0,      1.0,      0.0,      0.0,  //
      0.0,      0.0,      1.0,      0.0,  //
      offset_x, offset_y, offset_z, 1.0,
  };
  return delegate::TransformOfRows<base::math::Object, base::math::World>(
      numbers);
}

// A perspective camera whose image spans 1000 pixels per radian, with its
// near plane at 0.1 m.
constexpr ImageScale kPerspective{
    .projection = contract::prim::Projection::kPerspective,
    .pixels_per_unit = Pixels<double>(1000.0),
    .near = base::quantity::Meters<double>(0.1),
};

// An orthographic camera whose image spans 200 pixels per meter.
constexpr ImageScale kOrthographic{
    .projection = contract::prim::Projection::kOrthographic,
    .pixels_per_unit = Pixels<double>(200.0),
    .near = base::quantity::Meters<double>(0.1),
};

// A perspective length is p = 1000 · ℓ / d here. So halving the distance
// doubles the pixels.
TEST(PixelLengthTest, IsTheLengthOverTheDistanceForAPerspectiveCamera) {
  // 0.01 m at 10 m spans a milliradian, which is a pixel.
  EXPECT_DOUBLE_EQ(PixelLength(kPerspective, {0.0, 0.0, 0.0}, {0.0, 0.0, -10.0},
                               {0.01, 0.0, -10.0})
                       .Value(),
                   1.0);
  EXPECT_DOUBLE_EQ(PixelLength(kPerspective, {0.0, 0.0, 0.0}, {0.0, 0.0, -5.0},
                               {0.01, 0.0, -5.0})
                       .Value(),
                   2.0);
}

// A segment is measured from its end nearer the eye, so its length is not
// underestimated. A segment along the view shows it.
TEST(PixelLengthTest, MeasuresFromTheEndClosestToTheEye) {
  // A segment along the view, from 1 m to 2 m away, counts as 1 m at 1 m.
  EXPECT_DOUBLE_EQ(PixelLength(kPerspective, {0.0, 0.0, 0.0}, {0.0, 0.0, -2.0},
                               {0.0, 0.0, -1.0})
                       .Value(),
                   1000.0);
}

// The distance is clamped at the near plane. A segment at 0.01 m lies
// inside the near plane at 0.1 m, so d is 0.1 m. Then 1 mm spans
// 1000 · 0.001 / 0.1 = 10 pixels, not 100.
TEST(PixelLengthTest, MeasuresNoCloserThanTheNearPlane) {
  EXPECT_DOUBLE_EQ(PixelLength(kPerspective, {0.0, 0.0, 0.0}, {0.0, 0.0, -0.01},
                               {0.001, 0.0, -0.01})
                       .Value(),
                   10.0);
}

// An orthographic length ignores distance. 0.5 m at 200 pixels per meter is
// 100 pixels, however far away.
TEST(PixelLengthTest, IsTheLengthTimesThePixelsPerMeterWhenOrthographic) {
  EXPECT_DOUBLE_EQ(PixelLength(kOrthographic, {0.0, 0.0, 0.0},
                               {0.0, 0.0, -100.0}, {0.5, 0.0, -100.0})
                       .Value(),
                   100.0);
}

// The edge rate is p / r rounded up, so that no segment is longer than r. An
// edge of 10.5 pixels at a rate of 1 takes 11 segments.
TEST(EdgeRateTest, CutsAnEdgeIntoSegmentsNoLongerThanTheRate) {
  EXPECT_EQ(EdgeRate(Pixels<double>(10.0), Pixels<double>(1.0)),
            SegmentCount(10));
  EXPECT_EQ(EdgeRate(Pixels<double>(10.5), Pixels<double>(1.0)),
            SegmentCount(11));
  EXPECT_EQ(EdgeRate(Pixels<double>(10.0), Pixels<double>(4.0)),
            SegmentCount(3));
  EXPECT_EQ(EdgeRate(Pixels<double>(0.5), Pixels<double>(0.25)),
            SegmentCount(2));
}

// The edge rate is at least 1, so every edge survives. An edge of 0 pixels,
// or shorter than the rate, is one segment.
TEST(EdgeRateTest, CutsAnEdgeIntoOneSegmentAtLeast) {
  EXPECT_EQ(EdgeRate(Pixels<double>(0.0), Pixels<double>(1.0)),
            SegmentCount(1));
  EXPECT_EQ(EdgeRate(Pixels<double>(0.2), Pixels<double>(1.0)),
            SegmentCount(1));
}

// The edge rate is at most kMaxEdgeRate. Huge, infinite and NaN lengths all
// get kMaxEdgeRate. An edge through the eye has such a length.
TEST(EdgeRateTest, CutsAnEdgeIntoTheMostSegmentsAtMost) {
  EXPECT_EQ(EdgeRate(Pixels<double>(1e9), Pixels<double>(1.0)), kMaxEdgeRate);
  EXPECT_EQ(EdgeRate(Pixels<double>(std::numeric_limits<double>::infinity()),
                     Pixels<double>(1.0)),
            kMaxEdgeRate);
  EXPECT_EQ(EdgeRate(Pixels<double>(std::numeric_limits<double>::quiet_NaN()),
                     Pixels<double>(1.0)),
            kMaxEdgeRate);
}

// A unit cube's corners, in object space.
const std::vector<contract::prim::Float3> kCube{
    {.value = {-0.5F, -0.5F, -0.5F}},
    {.value = {0.5F, 0.5F, 0.5F}},
};

// Of instances of one scale, the closest to the eye looks largest. Of two
// still instances, the nearer one's transform is chosen.
TEST(LargestViewpointTest, IsTheClosestOfInstancesOfOneScale) {
  const std::array<ObjectToWorld, 1> far{Translation(0.0, 0.0, -10.0)};
  const std::array<ObjectToWorld, 1> near{Translation(3.0, 0.0, 0.0)};
  const std::array<std::span<const ObjectToWorld>, 2> instances{far, near};
  const std::array<base::math::Pointd<base::math::World>, 1> eyes{
      base::math::Pointd<base::math::World>(0.0, 0.0, 0.0)};
  const Viewpoint viewpoint =
      LargestViewpoint(kPerspective, kCube, instances, eyes);
  EXPECT_EQ(viewpoint.object_to_world, near.at(0));
  EXPECT_EQ(viewpoint.eye, eyes.at(0));
}

// Of one scale, the viewpoint is the closest pair over the shutter. Every
// motion sample of the instance pairs with every eye, not sample i with sample
// i.
TEST(LargestViewpointTest, IsTheClosestPairOfSamplesOverTheShutter) {
  // The instance moves toward +x, and the camera toward −x. They are
  // closest at the instance's first sample and the camera's first.
  const std::array<ObjectToWorld, 2> moving{
      Translation(2.0, 0.0, 0.0),
      Translation(6.0, 0.0, 0.0),
  };
  const std::array<std::span<const ObjectToWorld>, 1> instances{moving};
  const std::array<base::math::Pointd<base::math::World>, 2> eyes{
      base::math::Pointd<base::math::World>(0.0, 0.0, 0.0),
      base::math::Pointd<base::math::World>(-4.0, 0.0, 0.0),
  };
  const Viewpoint viewpoint =
      LargestViewpoint(kPerspective, kCube, instances, eyes);
  EXPECT_EQ(viewpoint.object_to_world, moving.at(0));
  EXPECT_EQ(viewpoint.eye, eyes.at(0));
}

// The distance is measured to the bounds, not to the center. A long box with
// one end near the eye wins over a small box with a nearer center.
TEST(LargestViewpointTest, MeasuresToTheBoundsOfTheInstance) {
  // A long box whose center is farther than a small one's, but whose end is
  // closer.
  const std::vector<contract::prim::Float3> long_box{
      {.value = {-5.0F, -0.5F, -0.5F}},
      {.value = {5.0F, 0.5F, 0.5F}},
  };
  const std::array<ObjectToWorld, 1> far{Translation(6.0, 0.0, 0.0)};
  const std::array<ObjectToWorld, 1> near{Translation(0.0, 3.0, 0.0)};
  const std::array<std::span<const ObjectToWorld>, 2> instances{far, near};
  const std::array<base::math::Pointd<base::math::World>, 1> eyes{
      base::math::Pointd<base::math::World>(0.0, 0.0, 0.0)};
  EXPECT_EQ(
      LargestViewpoint(kPerspective, long_box, instances, eyes).object_to_world,
      far.at(0));
}

// A transform that scales by `scale` along every axis, and then moves by
// `offset_z` along z, in meters.
ObjectToWorld ScaledAndPlaced(double scale, double offset_z) {
  const std::array<double, 16> numbers{
      scale, 0.0,   0.0,      0.0,  //
      0.0,   scale, 0.0,      0.0,  //
      0.0,   0.0,   scale,    0.0,  //
      0.0,   0.0,   offset_z, 1.0,
  };
  return delegate::TransformOfRows<base::math::Object, base::math::World>(
      numbers);
}

// A square of 0.2 m that faces the eye, in object space. It has no depth, so
// a scale leaves its distance along z as it is.
const std::vector<contract::prim::Float3> kSquare{
    {.value = {-0.1F, -0.1F, 0.0F}},
    {.value = {0.1F, 0.1F, 0.0F}},
};

// A larger instance may look larger from farther away. At 2 m with a scale of
// 1, a length of 1 m spans 1000 · 1 / 2 = 500 pixels. At 4 m with a scale of
// 10, it spans 1000 · 10 / 4 = 2500.
TEST(LargestViewpointTest, IsAFartherInstanceThatLooksLarger) {
  const std::array<ObjectToWorld, 1> near{ScaledAndPlaced(1.0, -2.0)};
  const std::array<ObjectToWorld, 1> large{ScaledAndPlaced(10.0, -4.0)};
  const std::array<std::span<const ObjectToWorld>, 2> instances{near, large};
  const std::array<base::math::Pointd<base::math::World>, 1> eyes{
      base::math::Pointd<base::math::World>(0.0, 0.0, 0.0)};
  EXPECT_EQ(
      LargestViewpoint(kPerspective, kSquare, instances, eyes).object_to_world,
      large.at(0));
}

// An orthographic camera shows an instance in one size at every distance. So
// the largest is chosen, however far away.
TEST(LargestViewpointTest, IsTheLargestInstanceWhenOrthographic) {
  const std::array<ObjectToWorld, 1> near{ScaledAndPlaced(1.0, -2.0)};
  const std::array<ObjectToWorld, 1> large{ScaledAndPlaced(2.0, -1000.0)};
  const std::array<std::span<const ObjectToWorld>, 2> instances{near, large};
  const std::array<base::math::Pointd<base::math::World>, 1> eyes{
      base::math::Pointd<base::math::World>(0.0, 0.0, 0.0)};
  EXPECT_EQ(
      LargestViewpoint(kOrthographic, kSquare, instances, eyes).object_to_world,
      large.at(0));
}

// The scale of an instance is the most that its transform stretches a length,
// in any direction. One instance turns by 45° about z, and then stretches by 4
// along the world's x. No axis of the mesh lies along the stretch, and each
// grows by less than 3. A length along (1, −1, 0) grows by 4. So the instance
// looks larger than one that grows by 3 along every axis.
TEST(LargestViewpointTest, TakesTheLargestScaleOfAnUnevenTransform) {
  const std::array<ObjectToWorld, 1> even{ScaledAndPlaced(3.0, -2.0)};
  constexpr double kHalf = std::numbers::sqrt2 / 2.0;
  const std::array<double, 16> uneven_rows{
      4.0 * kHalf,  kHalf, 0.0,  0.0,  //
      -4.0 * kHalf, kHalf, 0.0,  0.0,  //
      0.0,          0.0,   1.0,  0.0,  //
      0.0,          0.0,   -2.0, 1.0,
  };
  const std::array<ObjectToWorld, 1> uneven{
      delegate::TransformOfRows<base::math::Object, base::math::World>(
          uneven_rows)};
  const std::array<std::span<const ObjectToWorld>, 2> instances{even, uneven};
  const std::array<base::math::Pointd<base::math::World>, 1> eyes{
      base::math::Pointd<base::math::World>(0.0, 0.0, 0.0)};
  EXPECT_EQ(
      LargestViewpoint(kPerspective, kSquare, instances, eyes).object_to_world,
      uneven.at(0));
}

// Nothing is measured closer than the near plane, at 0.1 m. An instance at
// 0.01 m counts as one at 0.1 m, and spans 1000 · 1 / 0.1 = 10,000 pixels per
// meter. One at 0.2 m with a scale of 3 spans 1000 · 3 / 0.2 = 15,000.
TEST(LargestViewpointTest, MeasuresNoCloserThanTheNearPlane) {
  const std::array<ObjectToWorld, 1> near{ScaledAndPlaced(1.0, -0.01)};
  const std::array<ObjectToWorld, 1> large{ScaledAndPlaced(3.0, -0.2)};
  const std::array<std::span<const ObjectToWorld>, 2> instances{near, large};
  const std::array<base::math::Pointd<base::math::World>, 1> eyes{
      base::math::Pointd<base::math::World>(0.0, 0.0, 0.0)};
  EXPECT_EQ(
      LargestViewpoint(kPerspective, kSquare, instances, eyes).object_to_world,
      large.at(0));
}

// Of two instances of one scale within the near plane, which look equally
// large, the closer one is chosen.
TEST(LargestViewpointTest, IsTheClosestWithinTheNearPlane) {
  const std::array<ObjectToWorld, 1> farther{ScaledAndPlaced(1.0, -0.05)};
  const std::array<ObjectToWorld, 1> closer{ScaledAndPlaced(1.0, -0.01)};
  const std::array<std::span<const ObjectToWorld>, 2> instances{farther,
                                                                closer};
  const std::array<base::math::Pointd<base::math::World>, 1> eyes{
      base::math::Pointd<base::math::World>(0.0, 0.0, 0.0)};
  EXPECT_EQ(
      LargestViewpoint(kPerspective, kSquare, instances, eyes).object_to_world,
      closer.at(0));
}

// With no camera there is nothing to measure from. The viewpoint is the
// default one.
TEST(LargestViewpointTest, IsTheIdentityWithNoEye) {
  const std::array<ObjectToWorld, 1> placed{Translation(1.0, 2.0, 3.0)};
  const std::array<std::span<const ObjectToWorld>, 1> instances{placed};
  const Viewpoint viewpoint =
      LargestViewpoint(kPerspective, kCube, instances, {});
  EXPECT_EQ(viewpoint.object_to_world, Viewpoint{}.object_to_world);
  EXPECT_EQ(viewpoint.eye, base::math::Pointd<base::math::World>());
}

// The transform applies to row vectors, with the translation in the last
// row (include/umbra/base/math/transform.h). Reading it for column vectors
// would place the turned segment elsewhere, and pick the other instance.
TEST(LargestViewpointTest, PlacesThePointsAsRowVectors) {
  // A quarter turn about z, then a move by (1, 2, 3). The turn takes the
  // segment's end from (1, 0, 0) to (0, 1, 0), and the move takes it to
  // (1, 3, 3). The eye is right there, at a distance of 0. The other
  // instance lies half a meter away.
  const std::array<double, 16> turn_rows{
      0.0,  1.0, 0.0, 0.0,  //
      -1.0, 0.0, 0.0, 0.0,  //
      0.0,  0.0, 1.0, 0.0,  //
      1.0,  2.0, 3.0, 1.0,
  };
  const ObjectToWorld turn =
      delegate::TransformOfRows<base::math::Object, base::math::World>(
          turn_rows);
  const std::vector<contract::prim::Float3> segment{
      {.value = {0.0F, 0.0F, 0.0F}},
      {.value = {1.0F, 0.0F, 0.0F}},
  };
  const std::array<ObjectToWorld, 1> turned{turn};
  const std::array<ObjectToWorld, 1> moved{Translation(1.0, 3.5, 3.0)};
  const std::array<std::span<const ObjectToWorld>, 2> instances{moved, turned};
  const std::array<base::math::Pointd<base::math::World>, 1> eyes{
      base::math::Pointd<base::math::World>(1.0, 3.0, 3.0)};
  EXPECT_EQ(
      LargestViewpoint(kPerspective, segment, instances, eyes).object_to_world,
      turn);
}

}  // namespace
}  // namespace umbra::render::frontend::subdivision
