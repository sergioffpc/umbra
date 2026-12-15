// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the dicing measure (src/delegate/dicing.h): an edge's length on
// screen, the segments it is cut into, and the viewpoint it is measured
// from. They check that a perspective length is p = (pixels per radian) ·
// ℓ / d with d from the nearer end and clamped at the near plane, that an
// orthographic one ignores distance, that the edge rate is ⌈p / r⌉ within
// [1, kMaxEdgeRate], and that the viewpoint is the closest pair of instance
// and eye over the shutter measured to the instance's world-space bounds.
// Together these show that no segment of any instance can look longer than
// the dicing rate, which is what dicing promises, and that it is no finer
// than the closest view needs.

#include "dicing.h"

#include <gtest/gtest.h>

#include <array>
#include <limits>
#include <span>
#include <vector>

#include "gf.h"
#include "umbra/core/quantity.h"
#include "umbra/device/render_data.h"
#include "umbra/math/spaces.h"
#include "umbra/math/transform.h"
#include "umbra/math/values.h"

namespace umbra::delegate::internal::subdivision {
namespace {

// An instance's transform, as render data holds it.
using ObjectToWorld = math::Transformd<math::Object, math::World>;

// A transform that moves by `offset`, in meters.
ObjectToWorld Translation(double offset_x, double offset_y, double offset_z) {
  const std::array<double, 16> numbers{
      1.0,      0.0,      0.0,      0.0,  //
      0.0,      1.0,      0.0,      0.0,  //
      0.0,      0.0,      1.0,      0.0,  //
      offset_x, offset_y, offset_z, 1.0,
  };
  return TransformOfRows<math::Object, math::World>(numbers);
}

// A perspective camera whose image spans 1000 pixels per radian, with its
// near plane at 0.1 m.
constexpr ImageScale kPerspective{
    .projection = device::Projection::kPerspective,
    .pixels_per_unit = 1000.0,
    .near = core::Meters<double>(0.1),
};

// p = 1000 · ℓ / d: halving the distance doubles the pixels.
TEST(PixelLengthTest, IsTheLengthOverTheDistanceForAPerspectiveCamera) {
  // 0.01 m at 10 m spans a milliradian: a pixel.
  EXPECT_DOUBLE_EQ(PixelLength(kPerspective, {0.0, 0.0, 0.0}, {0.0, 0.0, -10.0},
                               {0.01, 0.0, -10.0}),
                   1.0);
  EXPECT_DOUBLE_EQ(PixelLength(kPerspective, {0.0, 0.0, 0.0}, {0.0, 0.0, -5.0},
                               {0.01, 0.0, -5.0}),
                   2.0);
}

TEST(PixelLengthTest, MeasuresFromTheEndClosestToTheEye) {
  // A segment along the view, from 1 m to 2 m away, is 1 m at 1 m.
  EXPECT_DOUBLE_EQ(PixelLength(kPerspective, {0.0, 0.0, 0.0}, {0.0, 0.0, -2.0},
                               {0.0, 0.0, -1.0}),
                   1000.0);
}

// At 0.01 m, inside the near plane at 0.1 m, d is clamped to 0.1 m: 1 mm
// spans 1000 · 0.001 / 0.1 = 10 pixels, not 100.
TEST(PixelLengthTest, MeasuresNoCloserThanTheNearPlane) {
  EXPECT_DOUBLE_EQ(PixelLength(kPerspective, {0.0, 0.0, 0.0}, {0.0, 0.0, -0.01},
                               {0.001, 0.0, -0.01}),
                   10.0);
}

// Orthographic: 0.5 m at 200 pixels per meter is 100 pixels, however far.
TEST(PixelLengthTest, IsTheLengthTimesThePixelsPerMeterWhenOrthographic) {
  const ImageScale orthographic{
      .projection = device::Projection::kOrthographic,
      .pixels_per_unit = 200.0,
      .near = core::Meters<double>(0.1),
  };
  EXPECT_DOUBLE_EQ(PixelLength(orthographic, {0.0, 0.0, 0.0},
                               {0.0, 0.0, -100.0}, {0.5, 0.0, -100.0}),
                   100.0);
}

// ⌈p / r⌉, rounding up so that no segment exceeds r.
TEST(EdgeRateTest, CutsAnEdgeIntoSegmentsNoLongerThanTheRate) {
  EXPECT_EQ(EdgeRate(10.0, 1.0), 10U);
  EXPECT_EQ(EdgeRate(10.5, 1.0), 11U);
  EXPECT_EQ(EdgeRate(10.0, 4.0), 3U);
  EXPECT_EQ(EdgeRate(0.5, 0.25), 2U);
}

TEST(EdgeRateTest, CutsAnEdgeIntoOneSegmentAtLeast) {
  EXPECT_EQ(EdgeRate(0.0, 1.0), 1U);
  EXPECT_EQ(EdgeRate(0.2, 1.0), 1U);
}

// Huge, infinite and NaN lengths (an edge through the eye) all cap at
// kMaxEdgeRate.
TEST(EdgeRateTest, CutsAnEdgeIntoTheMostSegmentsAtMost) {
  EXPECT_EQ(EdgeRate(1e9, 1.0), kMaxEdgeRate);
  EXPECT_EQ(EdgeRate(std::numeric_limits<double>::infinity(), 1.0),
            kMaxEdgeRate);
  EXPECT_EQ(EdgeRate(std::numeric_limits<double>::quiet_NaN(), 1.0),
            kMaxEdgeRate);
}

// A unit cube's corners, in object space.
const std::vector<device::Float3> kCube{
    {.value = {-0.5F, -0.5F, -0.5F}},
    {.value = {0.5F, 0.5F, 0.5F}},
};

// Of two still instances, the nearer one's transform is chosen.
TEST(ClosestViewpointTest, IsTheInstanceClosestToTheEye) {
  const std::array<ObjectToWorld, 1> far{Translation(0.0, 0.0, -10.0)};
  const std::array<ObjectToWorld, 1> near{Translation(3.0, 0.0, 0.0)};
  const std::array<std::span<const ObjectToWorld>, 2> instances{far, near};
  const std::array<math::Pointd<math::World>, 1> eyes{
      math::Pointd<math::World>(0.0, 0.0, 0.0)};
  const Viewpoint viewpoint = ClosestViewpoint(kCube, instances, eyes);
  EXPECT_EQ(viewpoint.object_to_world, near.at(0));
  EXPECT_EQ(viewpoint.eye, eyes.at(0));
}

// Every motion sample of the instance is paired with every eye, not
// sample i with sample i.
TEST(ClosestViewpointTest, IsTheClosestPairOfSamplesOverTheShutter) {
  // The instance moves toward x, the camera toward -x: they are closest
  // at the instance's first sample and the camera's first.
  const std::array<ObjectToWorld, 2> moving{
      Translation(2.0, 0.0, 0.0),
      Translation(6.0, 0.0, 0.0),
  };
  const std::array<std::span<const ObjectToWorld>, 1> instances{moving};
  const std::array<math::Pointd<math::World>, 2> eyes{
      math::Pointd<math::World>(0.0, 0.0, 0.0),
      math::Pointd<math::World>(-4.0, 0.0, 0.0),
  };
  const Viewpoint viewpoint = ClosestViewpoint(kCube, instances, eyes);
  EXPECT_EQ(viewpoint.object_to_world, moving.at(0));
  EXPECT_EQ(viewpoint.eye, eyes.at(0));
}

// The distance is to the bounds, not to the center: a long box near the eye
// at one end wins over a small box with a nearer center.
TEST(ClosestViewpointTest, MeasuresToTheBoundsOfTheInstance) {
  // A long box whose center is farther than a small one's, but whose end
  // is closer.
  const std::vector<device::Float3> long_box{
      {.value = {-5.0F, -0.5F, -0.5F}},
      {.value = {5.0F, 0.5F, 0.5F}},
  };
  const std::array<ObjectToWorld, 1> far{Translation(6.0, 0.0, 0.0)};
  const std::array<ObjectToWorld, 1> near{Translation(0.0, 3.0, 0.0)};
  const std::array<std::span<const ObjectToWorld>, 2> instances{far, near};
  const std::array<math::Pointd<math::World>, 1> eyes{
      math::Pointd<math::World>(0.0, 0.0, 0.0)};
  EXPECT_EQ(ClosestViewpoint(long_box, instances, eyes).object_to_world,
            far.at(0));
}

// With no camera there is nothing to measure from: the default viewpoint.
TEST(ClosestViewpointTest, IsTheIdentityWithNoEye) {
  const std::array<ObjectToWorld, 1> placed{Translation(1.0, 2.0, 3.0)};
  const std::array<std::span<const ObjectToWorld>, 1> instances{placed};
  const Viewpoint viewpoint = ClosestViewpoint(kCube, instances, {});
  EXPECT_EQ(viewpoint.object_to_world, Viewpoint{}.object_to_world);
  EXPECT_EQ(viewpoint.eye, math::Pointd<math::World>());
}

// The transform is applied to row vectors, translation in the last row: a
// column-vector reading would place the turned box elsewhere and pick the
// other instance.
TEST(ClosestViewpointTest, PlacesThePointsAsRowVectors) {
  // A quarter turn about z, then a move by (1, 2, 3): the box from (0, 0, 0)
  // to (1, 0, 0) turns to (0, 0, 0) to (0, 1, 0), then moves to x = 1, y
  // from 2 to 3. The eye at (1, 3, 3) is on its end, closer than the other
  // instance's.
  const std::array<double, 16> turn_rows{
      0.0,  1.0, 0.0, 0.0,  //
      -1.0, 0.0, 0.0, 0.0,  //
      0.0,  0.0, 1.0, 0.0,  //
      1.0,  2.0, 3.0, 1.0,
  };
  const ObjectToWorld turn =
      TransformOfRows<math::Object, math::World>(turn_rows);
  const std::vector<device::Float3> segment{
      {.value = {0.0F, 0.0F, 0.0F}},
      {.value = {1.0F, 0.0F, 0.0F}},
  };
  const std::array<ObjectToWorld, 1> turned{turn};
  const std::array<ObjectToWorld, 1> moved{Translation(1.0, 3.5, 3.0)};
  const std::array<std::span<const ObjectToWorld>, 2> instances{moved, turned};
  const std::array<math::Pointd<math::World>, 1> eyes{
      math::Pointd<math::World>(1.0, 3.0, 3.0)};
  EXPECT_EQ(ClosestViewpoint(segment, instances, eyes).object_to_world, turn);
}

}  // namespace
}  // namespace umbra::delegate::internal::subdivision
