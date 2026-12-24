// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks the polar decomposition, which splits a transform into a stretch, a
// rotation and a translation (include/umbra/base/math/decomposition.h). The
// transforms are built by hand, so their parts are known:
//
// - A stretch, a quarter turn and a translation decompose into those three,
//   and compose back.
// - The rotation of a transform that mirrors does not mirror. The mirror goes
//   into the stretch, and the parts compose back.
// - A singular transform, which flattens space, has no decomposition.
// - Stretches interpolate number by number.

#include "umbra/base/math/decomposition.h"

#include <gtest/gtest.h>

#include <cmath>
#include <cstddef>
#include <numbers>
#include <optional>

#include "umbra/base/math/rotation.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/transform.h"
#include "umbra/base/math/values.h"

namespace umbra::base::math {
namespace {

using ObjectToWorld = Transformd<Object, World>;

// Gives the quarter turn about +Z, which carries +X to +Y.
Transformd<Object, World> QuarterTurn() {
  const double half = std::sin(0.25 * std::numbers::pi);
  return Rotationd<Object, World>::OfQuaternion(half, 0.0, 0.0, half)
      .AsTransform();
}

// Expects the numbers of `actual` to equal those of `expected` within
// double rounding.
void ExpectNear(const ObjectToWorld& actual, const ObjectToWorld& expected) {
  for (std::size_t index = 0; index < 16; ++index) {
    EXPECT_NEAR(actual.Rows().at(index), expected.Rows().at(index), 1e-12)
        << "number " << index;
  }
}

// A transform splits into a stretch, a rotation and a translation, which
// compose back to it. The case scales by (2, 3, 4), turns a quarter about
// +Z, then translates by (1, 2, 3).
TEST(DecompositionTest, SplitsIntoAStretchARotationAndATranslation) {
  const ObjectToWorld transform =
      Transformd<Object, Object>::Scaling(2.0, 3.0, 4.0) * QuarterTurn() *
      Transformd<World, World>::Translation(1.0, 2.0, 3.0);
  const std::optional<Decomposition<Object, World, double>> parts =
      Decompose(transform);
  ASSERT_TRUE(parts.has_value());
  EXPECT_EQ(parts->translation, Vectord<World>(1.0, 2.0, 3.0));
  ExpectNear(parts->rotation.AsTransform(), QuarterTurn());
  ExpectNear(Recompose(*parts), transform);
}

// The rotation of a decomposition never mirrors, even when the transform does.
// A matrix that mirrors has a negative determinant, so the test asks for a
// positive one. The case mirrors x, then turns a quarter about +Z.
TEST(DecompositionTest, KeepsAProperRotationForAMirror) {
  const ObjectToWorld transform =
      Transformd<Object, Object>::Scaling(-1.0, 1.0, 1.0) * QuarterTurn();
  const std::optional<Decomposition<Object, World, double>> parts =
      Decompose(transform);
  ASSERT_TRUE(parts.has_value());
  EXPECT_GT(Determinant(parts->rotation.AsTransform()), 0.0);
  ExpectNear(Recompose(*parts), transform);
}

// A singular transform has no decomposition. The case scales z by 0, which
// flattens space onto a plane.
TEST(DecompositionTest, HasNoneForASingularTransform) {
  EXPECT_FALSE(
      Decompose(Transformd<Object, World>::Scaling(1.0, 1.0, 0.0)).has_value());
}

// Stretches interpolate number by number. Half-way between uniform scales
// of 1 and 3 lies the uniform scale of 2.
TEST(DecompositionTest, InterpolatesStretchesNumberByNumber) {
  const auto stretch_of = [](double factor) {
    return Decompose(Transformd<Object, World>::Scaling(factor, factor, factor))
        ->stretch;
  };
  const Stretch<Object, double> middle =
      Lerp(stretch_of(1.0), stretch_of(3.0), 0.5);
  ExpectNear(Recompose(Decomposition<Object, World, double>{
                 .stretch = middle, .rotation = {}, .translation = {}}),
             Transformd<Object, World>::Scaling(2.0, 2.0, 2.0));
}

}  // namespace
}  // namespace umbra::base::math
