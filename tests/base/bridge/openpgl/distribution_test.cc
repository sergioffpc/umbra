// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks how the Open PGL bridge reads a trained guiding field with Open PGL's
// own code (include/umbra/base/bridge/openpgl/distribution.h). The tests check
// that:
// - a field that has learned nothing cannot be read;
// - a field trained on light from straight up has a high density toward it,
//   and draws most of its directions upward;
// - a point outside the field's box has no answer.

#include "umbra/base/bridge/openpgl/distribution.h"

#include <gtest/gtest.h>

#include <cmath>
#include <cstddef>
#include <numbers>
#include <optional>
#include <random>
#include <vector>

#include "umbra/base/bridge/openpgl/field.h"
#include "umbra/base/core/error.h"
#include "umbra/base/math/box.h"
#include "umbra/base/math/direction.h"
#include "umbra/base/math/plane.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/values.h"
#include "umbra/base/quantity/quantity.h"

namespace umbra::base::bridge::openpgl {
namespace {

using ::umbra::base::core::ErrorCode;
using ::umbra::base::math::Boxf;
using ::umbra::base::math::Directionf;
using ::umbra::base::math::Point2f;
using ::umbra::base::math::Pointf;
using ::umbra::base::math::UnitSquare;
using ::umbra::base::math::Vectorf;
using ::umbra::base::math::World;
using ::umbra::base::quantity::Meters;

// The density per steradian of a field that sends bounces the same way in
// every direction: 1 over the 4π steradians of the sphere.
constexpr float kUniformDensity = 1.0F / (4.0F * std::numbers::pi_v<float>);

// A box of 10 m on each side, from the origin.
Boxf<World> Cube() {
  return {Pointf<World>(0, 0, 0), Pointf<World>(10, 10, 10)};
}

// The direction straight up, +z.
Directionf<World> Up() { return Directionf<World>::FromUnit({0, 0, 1}); }

// `count` samples at points of the cube, of directions drawn uniformly. Light
// of 100 comes from within about 18 degrees of straight up, and none from
// anywhere else.
std::vector<Sample> LightFromAbove(std::size_t count) {
  std::mt19937 generator(1);
  std::uniform_real_distribution<float> uniform(0, 1);
  std::vector<Sample> samples;
  samples.reserve(count);
  for (std::size_t i = 0; i < count; ++i) {
    const Pointf<World> position(10 * uniform(generator),
                                 10 * uniform(generator),
                                 10 * uniform(generator));
    const float z = 1 - (2 * uniform(generator));
    const float ring = std::sqrt(1 - (z * z));
    const float angle = 2 * std::numbers::pi_v<float> * uniform(generator);
    const Directionf<World> direction =
        math::Normalized(
            Vectorf<World>(ring * std::cos(angle), ring * std::sin(angle), z))
            .direction;
    samples.push_back({
        .position = position,
        .direction = direction,
        .light = direction.z() > 0.95F ? 100.0F : 0.0F,
        .density = kUniformDensity,
        .distance = Meters<float>(5),
    });
  }
  return samples;
}

// A field that has learned nothing has nothing to read: Of fails with
// kFailedPrecondition.
TEST(DistributionTest, CannotReadAFieldThatLearnedNothing) {
  const auto field = Field::Create(Cube());
  ASSERT_TRUE(field.has_value()) << field.error().message();
  const auto distribution = Distribution::Of(*field);
  ASSERT_FALSE(distribution.has_value());
  EXPECT_EQ(distribution.error().code(), ErrorCode::kFailedPrecondition);
}

// In the middle of the cube, a field trained on light from straight up has a
// density toward +z over 10 times the uniform density. It draws most of its
// directions upward, and gives each the density that Open PGL computes for it.
// Outside the cube, it has no answer.
TEST(DistributionTest, AnswersAsTheFieldLearned) {
  auto field = Field::Create(Cube());
  ASSERT_TRUE(field.has_value()) << field.error().message();
  ASSERT_TRUE(field->Train(LightFromAbove(100'000)).has_value());
  auto distribution = Distribution::Of(*field);
  ASSERT_TRUE(distribution.has_value()) << distribution.error().message();

  const Pointf<World> middle(5, 5, 5);
  int upward = 0;
  constexpr int kDraws = 1'000;
  for (int draw = 0; draw < kDraws; ++draw) {
    const float u = (static_cast<float>(draw) + 0.5F) / kDraws;
    const std::optional<Answer> answer =
        distribution->At(middle, 0.5F, Up(), Point2f<UnitSquare>(u, 1 - u));
    ASSERT_TRUE(answer.has_value());
    EXPECT_GT(answer->density, 10 * kUniformDensity);
    EXPECT_GT(answer->drawn_density, 0.0F);
    upward += answer->drawn.z() > 0.5F ? 1 : 0;
  }
  EXPECT_GT(upward, kDraws / 2);

  EXPECT_FALSE(distribution
                   ->At(Pointf<World>(5, 5, 11), 0.5F, Up(),
                        Point2f<UnitSquare>(0.5F, 0.5F))
                   .has_value());
}

}  // namespace
}  // namespace umbra::base::bridge::openpgl
