// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks include/umbra/render/backend/density/sampled_density.h. A sample's
// strategy gives it a density or a delta, and a delta is no number. Code that
// takes one for a number makes a light too dim, in an image that still looks
// plausible. So the test checks that such code does not compile: nothing is
// divided by a delta, and no MIS weight compares with one. The two cases of a
// sampled density can only be read together, and each runs its own function.

#include "umbra/render/backend/density/sampled_density.h"

#include <gtest/gtest.h>

#include <type_traits>

#include "umbra/base/math/spaces.h"
#include "umbra/render/backend/density/density.h"
#include "umbra/render/backend/density/mis_weight.h"
#include "umbra/render/backend/density/spectral_density.h"

namespace umbra::render::backend::density {
namespace {

using Directional = SolidAngleDensity<base::math::World>;
using Spectral = SpectralDensity<Directional>;
using Sampled = SampledDensity<Directional>;

// Whether `left / right` compiles.
template <typename Left, typename Right>
concept Divisible =
    requires(const Left& left, const Right& right) { left / right; };

// Whether MisWeight(drawn, other) compiles.
template <typename Drawn, typename Other>
concept Weighable = requires(const Drawn& drawn, const Other& other) {
  MisWeight(drawn, other);
};

// Whether a sampled density is read by `Handlers`, one per case.
template <typename... Handlers>
concept Visitable = requires(const Sampled& density, Handlers... handlers) {
  density.Visit(handlers...);
};

// Whether SpectralDensity<`Held`> is a type.
template <typename Held>
concept HasSpectralDensity = requires { typename SpectralDensity<Held>; };

// What handles a density, and what handles a delta.
using OnDensity = float (*)(const Spectral&);
using OnDelta = float (*)(Delta);

// A delta divides nothing, weighs against nothing, and is not one in some
// wavelengths only.
static_assert(Divisible<float, Directional>);
static_assert(!Divisible<float, Delta>);
static_assert(!Divisible<float, Sampled>);
static_assert(!Weighable<Spectral, Delta>);
static_assert(!Weighable<Delta, Delta>);
static_assert(!Weighable<Sampled, Sampled>);
static_assert(!std::is_convertible_v<Delta, Directional>);
static_assert(!HasSpectralDensity<Delta>);

// Both cases are handled, each by its own handler.
static_assert(Visitable<OnDensity, OnDelta>);
static_assert(!Visitable<OnDensity>);
static_assert(!Visitable<OnDelta, OnDelta>);

// A sampler returns either where it returns a sampled density.
static_assert(std::is_convertible_v<Spectral, Sampled>);
static_assert(std::is_convertible_v<Delta, Sampled>);
static_assert(!std::is_convertible_v<
              SpectralDensity<AreaDensity<base::math::World>>, Sampled>);

// The MIS weight, in its first wavelength, of a sample drawn with `density`
// that another strategy draws with a density of 1 in every wavelength.
float FirstWeight(const Sampled& density) {
  return density
      .Visit(
          [](const Spectral& drawn) {
            return MisWeight(drawn, Spectral(Directional(1.0F)));
          },
          [](Delta /*delta*/) { return SpectralWeight(1.0F); })
      .Lanes()
      .front();
}

// A sampled density made from densities runs the first function, with the
// densities it holds. With 3 against 1, the weight is 3 / (3 + 1) = 0.75.
TEST(SampledDensityTest, GivesTheDensityItHolds) {
  EXPECT_FLOAT_EQ(FirstWeight(Spectral(Directional(3.0F))), 0.75F);
}

// A sampled density made from a delta runs the second function, which gives the
// weight 1.
TEST(SampledDensityTest, TellsADeltaApart) {
  EXPECT_EQ(FirstWeight(Delta()), 1.0F);
}

}  // namespace
}  // namespace umbra::render::backend::density
