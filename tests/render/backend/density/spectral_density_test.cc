// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks include/umbra/render/backend/density/spectral_density.h. A sample has
// four densities, one for each wavelength of its path. The test checks that:
//
// - the four are of one measure and one space;
// - they keep the order of the path's wavelengths;
// - their mean, by which every wavelength divides, is right;
// - they lie in memory as four floats, as a GPU and a SIMD register read them.

#include "umbra/render/backend/density/spectral_density.h"

#include <gtest/gtest.h>

#include <array>
#include <type_traits>

#include "umbra/base/math/spaces.h"
#include "umbra/render/backend/density/density.h"

namespace umbra::render::backend::density {
namespace {

using Directional = SolidAngleDensity<base::math::World>;
using Surface = AreaDensity<base::math::World>;

// Whether SpectralDensity<`Held`> is a type.
template <typename Held>
concept HasSpectralDensity = requires { typename SpectralDensity<Held>; };

// Four densities are densities, of one measure and space, and neither raw
// numbers nor probabilities.
static_assert(HasSpectralDensity<Directional>);
static_assert(HasSpectralDensity<WavelengthDensity>);
static_assert(!HasSpectralDensity<float>);
static_assert(!HasSpectralDensity<Probability>);
static_assert(!std::is_constructible_v<SpectralDensity<Directional>, Surface>);
static_assert(!std::is_constructible_v<SpectralDensity<Directional>,
                                       SpectralDensity<Surface>>);

// One density is not four by accident: a sampler that does not depend on
// wavelength says so.
static_assert(
    !std::is_convertible_v<Directional, SpectralDensity<Directional>>);
static_assert(!std::is_convertible_v<float, SpectralWeight>);

static_assert(sizeof(SpectralDensity<Directional>) == 4 * sizeof(float));
static_assert(sizeof(SpectralWeight) == 4 * sizeof(float));

// One density given for all the wavelengths is held four times, and is the
// mean.
TEST(SpectralDensityTest, RepeatsADensityThatDoesNotDependOnWavelength) {
  const SpectralDensity<Directional> density(Directional(0.5F));
  for (const Directional lane : density.Lanes()) {
    EXPECT_EQ(lane, Directional(0.5F));
  }
  EXPECT_EQ(density.Mean(), Directional(0.5F));
}

// Four different densities come back in the order given. Their mean is
// (1 + 0 + 2 + 5) / 4 = 2.
TEST(SpectralDensityTest, KeepsTheOrderOfTheWavelengths) {
  const std::array lanes{Directional(1.0F), Directional(0.0F),
                         Directional(2.0F), Directional(5.0F)};
  const SpectralDensity<Directional> density(lanes);
  EXPECT_EQ(density.Lanes(), lanes);
  EXPECT_EQ(density.Mean(), Directional(2.0F));
}

// Four weights come back in the order given, and one weight fills all four.
TEST(SpectralWeightTest, HoldsAWeightPerWavelength) {
  const std::array lanes{0.25F, 0.5F, 0.75F, 1.0F};
  EXPECT_EQ(SpectralWeight(lanes).Lanes(), lanes);
  EXPECT_EQ(SpectralWeight(1.0F).Lanes(), (std::array{1.0F, 1.0F, 1.0F, 1.0F}));
}

}  // namespace
}  // namespace umbra::render::backend::density
