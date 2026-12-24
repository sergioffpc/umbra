// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks projections, which carry points onto the flat image
// (include/umbra/base/math/projection.h), on values worked by hand:
//
// - A perspective projection divides by the depth, which it puts in w, the
//   fourth number that its matrix gives.
// - A transform composed before a projection projects as the two applied
//   in turn.
// - The numbers come out row by row, as they went in.
// - The default projection is the identity.

#include "umbra/base/math/projection.h"

#include <gtest/gtest.h>

#include <array>

#include "umbra/base/math/spaces.h"
#include "umbra/base/math/transform.h"
#include "umbra/base/math/values.h"

namespace umbra::base::math {
namespace {

// Gives the projection that divides by the depth in front of the camera.
// The camera looks along its −Z axis, so the depth is w = −z:
//
//   (x, y, z) ↦ (x, y, z) / (−z)
Projectiond<Camera> DivideByDepth() {
  const std::array<double, 16> numbers{
      1.0, 0.0, 0.0, 0.0,   //
      0.0, 1.0, 0.0, 0.0,   //
      0.0, 0.0, 1.0, -1.0,  //
      0.0, 0.0, 0.0, 0.0,
  };
  return Projectiond<Camera>::FromRows(numbers);
}

// A perspective projection divides by the depth it puts in w. The point
// (1, 3, −2) lies at depth 2, so it projects to (0.5, 1.5, −1).
TEST(ProjectionTest, DividesByTheDepthItPutsInW) {
  const Pointd<Ndc> image = DivideByDepth()(Pointd<Camera>(1.0, 3.0, -2.0));
  EXPECT_DOUBLE_EQ(image.x(), 0.5);
  EXPECT_DOUBLE_EQ(image.y(), 1.5);
  EXPECT_DOUBLE_EQ(image.z(), -1.0);
}

// A transform composed before a projection gives the same image as the
// two applied in turn. A world point (2, 2, 0) moves to depth 4 in the
// camera, and its x projects to 0.5.
TEST(ProjectionTest, ComposesWithATransformBeforeIt) {
  const auto world_to_camera =
      Transformd<World, Camera>::Translation(0.0, 0.0, -4.0);
  const Projectiond<World> world_to_ndc = world_to_camera * DivideByDepth();
  const Pointd<World> point(2.0, 2.0, 0.0);
  EXPECT_EQ(world_to_ndc(point), DivideByDepth()(world_to_camera(point)));
  EXPECT_DOUBLE_EQ(world_to_ndc(point).x(), 0.5);
}

// A projection gives its numbers row by row, as they went in. Number 11,
// row 2 and column 3, holds the −1 that puts −z in w.
TEST(ProjectionTest, GivesItsNumbersRowByRow) {
  EXPECT_EQ(DivideByDepth().Rows(), (std::array<double, 16>{
                                        1.0,
                                        0.0,
                                        0.0,
                                        0.0,  //
                                        0.0,
                                        1.0,
                                        0.0,
                                        0.0,  //
                                        0.0,
                                        0.0,
                                        1.0,
                                        -1.0,  //
                                        0.0,
                                        0.0,
                                        0.0,
                                        0.0,
                                    }));
  EXPECT_EQ(RowMajor<float>(DivideByDepth()).at(11), -1.0F);
}

// The default projection is the identity. It maps (1, 2, 3) to itself.
TEST(ProjectionTest, IsTheIdentityByDefault) {
  const Pointd<Ndc> image = Projectiond<World>()(Pointd<World>(1.0, 2.0, 3.0));
  EXPECT_EQ(image, Pointd<Ndc>(1.0, 2.0, 3.0));
}

}  // namespace
}  // namespace umbra::base::math
