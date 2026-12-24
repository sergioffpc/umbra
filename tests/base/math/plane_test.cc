// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks the points and vectors in two dimensions
// (include/umbra/base/math/plane.h).
//
// At compile time, two points do not add, and values of two planes do not
// mix. At run time, on values worked by hand:
//
// - The difference of two points is a vector.
// - A point plus a vector is a point.
// - Vectors add and scale.
// - A vector's length is the one Pythagoras gives.
// - A point of the unit square is told from a point outside.

#include "umbra/base/math/plane.h"

#include <gtest/gtest.h>

#include "umbra/base/math/spaces.h"

namespace umbra::base::math {
namespace {

// Whether `left + right` compiles.
template <typename Left, typename Right>
concept Addable =
    requires(const Left& left, const Right& right) { left + right; };

static_assert(!Addable<Point2f<Screen>, Point2f<Screen>>);
static_assert(Addable<Point2f<Screen>, Vector2f<Screen>>);
static_assert(!Addable<Point2f<Screen>, Vector2f<Raster>>);
static_assert(!Addable<Vector2f<Lens>, Vector2f<UnitSquare>>);

// The difference of two points is the vector between them. (3, 5) minus
// (1, 1) is the vector (2, 4).
TEST(PlaneTest, GivesTheVectorBetweenTwoPoints) {
  EXPECT_EQ(Point2f<Raster>(3.0F, 5.0F) - Point2f<Raster>(1.0F, 1.0F),
            Vector2f<Raster>(2.0F, 4.0F));
}

// A point plus a vector is the point moved by the vector. (1, −1) plus
// (0.5, 2) is the point (1.5, 1).
TEST(PlaneTest, MovesAPointByAVector) {
  EXPECT_EQ(Point2f<Screen>(1.0F, -1.0F) + Vector2f<Screen>(0.5F, 2.0F),
            Point2f<Screen>(1.5F, 1.0F));
}

// Vectors add and scale coordinate by coordinate. (1, 2) + (3, −4) is
// (4, −2), and 2 · (1, −3) is (2, −6).
TEST(PlaneTest, AddsAndScalesVectors) {
  EXPECT_EQ(Vector2d<Lens>(1.0, 2.0) + Vector2d<Lens>(3.0, -4.0),
            Vector2d<Lens>(4.0, -2.0));
  EXPECT_EQ(2.0 * Vector2d<Lens>(1.0, -3.0), Vector2d<Lens>(2.0, -6.0));
}

// A vector's length is the one Pythagoras gives. The vector (3, 4) has length
// √(3² + 4²) = 5.
TEST(PlaneTest, GivesAVectorsLength) {
  EXPECT_DOUBLE_EQ(Length(Vector2d<Raster>(3.0, 4.0)), 5.0);
}

// IsWithinUnit holds for a point of the closed unit square [0, 1]².
// (0, 1) lies on its edge and passes. (0.5, 1.5) and (−0.5, 0.5) do not.
TEST(PlaneTest, TellsAPointOfTheUnitSquare) {
  EXPECT_TRUE(IsWithinUnit(Point2f<UnitSquare>(0.0F, 1.0F)));
  EXPECT_FALSE(IsWithinUnit(Point2f<UnitSquare>(0.5F, 1.5F)));
  EXPECT_FALSE(IsWithinUnit(Point2f<UnitSquare>(-0.5F, 0.5F)));
}

}  // namespace
}  // namespace umbra::base::math
