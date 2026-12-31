// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the samples of the room and of the small bright spot are drawn. Each is
// drawn from a Mersenne Twister of its seed, so the same seed gives the same
// samples on every machine.

#include "training_samples.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <numbers>
#include <random>
#include <vector>

#include "umbra/base/bridge/openpgl/field.h"
#include "umbra/base/math/direction.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/values.h"
#include "umbra/base/quantity/quantity.h"

namespace umbra::render::backend::guiding::testing {

std::vector<base::bridge::openpgl::Sample> RoomWithAWindow(std::size_t count,
                                                           unsigned seed) {
  using base::math::World;
  std::mt19937 generator(seed);
  std::uniform_real_distribution<float> uniform(0, 1);
  const std::array<float, 3> size = {10, 3, 10};
  std::vector<base::bridge::openpgl::Sample> samples;
  samples.reserve(count);
  for (std::size_t i = 0; i < count; ++i) {
    std::array<float, 3> from = {10 * uniform(generator),
                                 3 * uniform(generator),
                                 10 * uniform(generator)};
    const auto face = std::min<std::size_t>(
        static_cast<std::size_t>(6 * uniform(generator)), 5);
    from.at(face / 2) = face % 2 == 0 ? 0.0F : size.at(face / 2);
    std::array<float, 3> to{};
    float light = 0;
    if (uniform(generator) < 0.2F) {
      to = {0, 1 + uniform(generator), 4.5F + uniform(generator)};
      light = 50;
    } else {
      to = {10 * uniform(generator), 3 * uniform(generator),
            10 * uniform(generator)};
      light = 0.3F * (1 + (std::sin(to[0]) * std::cos(to[2])));
    }
    const base::math::Normalization<World, float> toward(
        base::math::Vectorf<World>(to[0] - from[0], to[1] - from[1],
                                   to[2] - from[2]));
    samples.push_back({
        .position = base::math::Pointf<World>(from[0], from[1], from[2]),
        .direction = toward.direction,
        .light = (light * uniform(generator)) + 1e-3F,
        .density = 0.1F + (0.3F * uniform(generator)),
        .distance = base::quantity::Meters<float>(toward.length + 1e-4F),
    });
  }
  return samples;
}

base::math::Directionf<base::math::World> AroundUp(float cosine, float turn) {
  const float sine = std::sqrt(std::max(0.0F, 1 - (cosine * cosine)));
  return base::math::Normalized(
             base::math::Vectorf<base::math::World>(
                 sine * std::cos(turn), cosine, sine * std::sin(turn)))
      .direction;
}

std::vector<base::bridge::openpgl::Sample> SmallBrightSpot(std::size_t count,
                                                           unsigned seed) {
  using base::math::World;
  std::mt19937 generator(seed);
  std::uniform_real_distribution<float> uniform(0, 1);
  const float spot = 1 / (2 * std::numbers::pi_v<float> * (1 - kSpotCosine));
  std::vector<base::bridge::openpgl::Sample> samples;
  samples.reserve(count);
  for (std::size_t i = 0; i < count; ++i) {
    const base::math::Pointf<World> position(10 * uniform(generator),
                                             10 * uniform(generator),
                                             10 * uniform(generator));
    const float cosine = uniform(generator) < 0.5F
                             ? 1 - (uniform(generator) * (1 - kSpotCosine))
                             : 1 - (2 * uniform(generator));
    const base::math::Directionf<World> direction =
        AroundUp(cosine, 2 * std::numbers::pi_v<float> * uniform(generator));
    const bool inside = direction.y() >= kSpotCosine;
    samples.push_back({
        .position = position,
        .direction = direction,
        .light = inside ? 1'000.0F : 0.01F,
        .density = (0.5F * kUniformDensity) + (inside ? 0.5F * spot : 0.0F),
        .distance = base::quantity::Meters<float>(1'000),
    });
  }
  return samples;
}

}  // namespace umbra::render::backend::guiding::testing
