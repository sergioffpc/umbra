// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks the polar decomposition of include/umbra/math/decomposition.h on
// transforms built by hand: a stretch, a quarter turn and a translation
// decompose into those three and compose back; a mirroring transform keeps
// a proper rotation, its mirror in the stretch, and composes back; a
// singular transform has no decomposition; and stretches interpolate
// number by number.

#include "umbra/math/decomposition.h"

#include <gtest/gtest.h>

#include <cmath>
#include <cstddef>
#include <numbers>
#include <optional>

#include "umbra/math/rotation.h"
#include "umbra/math/spaces.h"
#include "umbra/math/transform.h"
#include "umbra/math/values.h"

namespace umbra::math {
namespace {

using ObjectToWorld = Transformd<Object, World>;

// The quarter turn about +Z, which carries +X to +Y.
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

TEST(DecompositionTest, KeepsAProperRotationForAMirror) {
  const ObjectToWorld transform =
      Transformd<Object, Object>::Scaling(-1.0, 1.0, 1.0) * QuarterTurn();
  const std::optional<Decomposition<Object, World, double>> parts =
      Decompose(transform);
  ASSERT_TRUE(parts.has_value());
  EXPECT_GT(Determinant(parts->rotation.AsTransform()), 0.0);
  ExpectNear(Recompose(*parts), transform);
}

TEST(DecompositionTest, HasNoneForASingularTransform) {
  EXPECT_FALSE(
      Decompose(Transformd<Object, World>::Scaling(1.0, 1.0, 0.0)).has_value());
}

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
}  // namespace umbra::math
