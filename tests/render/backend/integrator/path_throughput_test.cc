// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of what a path carries, and of how much each light that it finds counts
// (see include/umbra/render/backend/integrator/path_throughput.h):
//
// - Both ways of finding a light give one direction the same light. Next event
//   estimation draws the light, or the ray that the BSDF drew meets it. Each
//   adds β f |cos θ| L over the sum of the two mixed densities, whatever the
//   path's hero ratios are.
// - The hero ratios after a vertex follow from what the ray of the vertex
//   keeps.
// - A light that only one of the two ways can find counts whole for that way.
// - A delta divides by the mean of the ratios alone.
// - Russian roulette keeps the mean of the path throughput.
// - Russian roulette never ends a path before kBouncesBeforeRoulette. It always
//   ends a path that carries nothing. It lets a path go on at most
//   kMostSurvival of the time.
// - No light is ever infinite or not a number.

#include "umbra/render/backend/integrator/path_throughput.h"

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <limits>
#include <optional>

#include "umbra/base/math/direction.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/quantity/uniform_number.h"
#include "umbra/render/backend/density/hero_ratios.h"
#include "umbra/render/backend/density/sampled_density.h"
#include "umbra/render/backend/density/spectral_density.h"
#include "umbra/render/backend/material/bsdf_sample.h"
#include "umbra/render/backend/spectrum/sampled_spectrum.h"

namespace umbra::render::backend::integrator {
namespace {

using Densities = density::SpectralDensity<DirectionDensity>;
using Spectrum = spectrum::SampledSpectrum;

// The densities of the four wavelengths, per steradian.
Densities Of(const std::array<float, 4>& lanes) {
  return Densities(
      std::array{DirectionDensity(lanes.at(0)), DirectionDensity(lanes.at(1)),
                 DirectionDensity(lanes.at(2)), DirectionDensity(lanes.at(3))});
}

// A path that carries another throughput and another hero ratio at each of its
// four wavelengths. The throughput is (0.5, 0.2, 0.7, 0.1).
PathWeight Uneven() {
  return {
      .throughput = Spectrum({0.5F, 0.2F, 0.7F, 0.1F}),
      .ratios = density::HeroRatios().After(Of({2.0F, 1.0F, 0.5F, 3.0F})),
  };
}

// A direction that a BSDF drew, at an angle to the normal whose cosine is 0.6.
// The BSDF is `value` there, and drew the direction with `density`.
material::BsdfSample<base::math::World> Drawn(
    const Spectrum& value,
    const density::SampledDensity<DirectionDensity>& density) {
  return {
      .incoming = base::math::Directionf<base::math::World>::FromUnit(
          {0.0F, 0.0F, 1.0F}),
      .value = value,
      .cosine = 0.6F,
      .density = density,
  };
}

// Expects `actual` to be `expected` at each wavelength, within 10⁻⁵ of
// `expected`.
void ExpectNear(const Spectrum& actual, const Spectrum& expected) {
  for (std::size_t lane = 0; lane < 4; ++lane) {
    EXPECT_NEAR(actual.Lanes().at(lane), expected.Lanes().at(lane),
                1e-5F * expected.Lanes().at(lane))
        << "lane " << lane;
  }
}

// Both ways of finding a light give it the same weight. The case is two pairs
// of densities. For each, the light that next event estimation draws equals
// the light that the BSDF's ray meets. Both equal β f |cos θ| L over the sum of
// the two mixed densities.
TEST(PathThroughputTest, WeighsBothStrategiesAlike) {
  const PathWeight path = Uneven();
  const Spectrum value({0.3F, 0.1F, 0.2F, 0.25F});
  const Spectrum radiance({4.0F, 1.0F, 2.0F, 8.0F});
  for (const auto& [light, bsdf] : {
           std::array{Of({0.5F, 0.5F, 0.5F, 0.5F}),
                      Of({0.2F, 0.4F, 0.1F, 1.0F})},
           std::array{Of({3.0F, 3.0F, 3.0F, 3.0F}),
                      Of({0.9F, 0.1F, 2.0F, 0.3F})},
       }) {
    const Spectrum sampled =
        LightSampled(path, 0.6F * (value * radiance), light, bsdf);
    const std::optional<Bounce> bounce = Scatter(path, Drawn(value, bsdf));
    ASSERT_TRUE(bounce.has_value());
    const Spectrum met =
        LightMet(bounce->path, bounce->scattering, radiance, light);
    ExpectNear(met, sampled);
    // f |cos θ| L β over D̃_light + D̃_bsdf.
    const float both =
        path.ratios.Mix(light).Value() + path.ratios.Mix(bsdf).Value();
    ExpectNear(sampled,
               1.0F / both * (path.throughput * (0.6F * (value * radiance))));
  }
}

// The scattering of a vertex is enough to find the hero ratios after it. After
// a direction drawn with a density, RatiosAfter gives the ratios that the path
// carries on. After a delta, it gives the ratios before the vertex.
TEST(PathThroughputTest, KeepsTheRatiosInItsScattering) {
  const PathWeight path = Uneven();
  const std::optional<Bounce> drawn =
      Scatter(path, Drawn(Spectrum(1.0F), Of({1.0F, 0.5F, 0.5F, 2.0F})));
  ASSERT_TRUE(drawn.has_value());
  EXPECT_EQ(RatiosAfter(drawn->scattering).Lanes(), drawn->path.ratios.Lanes());
  EXPECT_EQ(
      RatiosAfter({.before = path.ratios, .density = density::Delta{}}).Lanes(),
      path.ratios.Lanes());
}

// One way of finding a light counts it whole where the other way cannot find
// it. Where the BSDF's density is 0, a light that is drawn divides by its own
// mixed density alone. Where the light's density is 0, a light that a ray meets
// divides by the mean of the ratios alone.
TEST(PathThroughputTest, CountsAStrategyWholeWhereTheOtherCannotDraw) {
  const PathWeight path = Uneven();
  const Spectrum carried(1.0F);
  const Densities light = Of({2.0F, 2.0F, 2.0F, 2.0F});
  const Densities none = Of({0.0F, 0.0F, 0.0F, 0.0F});
  ExpectNear(LightSampled(path, carried, light, none),
             1.0F / path.ratios.Mix(light).Value() * path.throughput);
  const Densities bsdf = Of({1.0F, 0.5F, 0.5F, 2.0F});
  const std::optional<Bounce> bounce =
      Scatter(path, Drawn(Spectrum(1.0F), bsdf));
  ASSERT_TRUE(bounce.has_value());
  ExpectNear(LightMet(bounce->path, bounce->scattering, carried, none),
             1.0F / bounce->path.ratios.Mean() * bounce->path.throughput);
}

// A delta divides by the mean of the ratios alone. The case is a delta
// light drawn by next event estimation, and a light met after a delta
// bounce. The delta bounce scales the throughput by f |cos θ| = 0.3 and
// keeps the ratios.
TEST(PathThroughputTest, DividesADeltaByTheRatiosAlone) {
  const PathWeight path = Uneven();
  const Spectrum carried(2.0F);
  const Densities any = Of({1.0F, 1.0F, 1.0F, 1.0F});
  ExpectNear(LightSampled(path, carried, density::Delta{}, any),
             1.0F / path.ratios.Mean() * (path.throughput * carried));
  const std::optional<Bounce> bounce =
      Scatter(path, Drawn(Spectrum(0.5F), density::Delta{}));
  ASSERT_TRUE(bounce.has_value());
  ExpectNear(bounce->path.throughput, 0.3F * path.throughput);
  EXPECT_EQ(bounce->path.ratios.Lanes(), path.ratios.Lanes());
  ExpectNear(LightMet(bounce->path, bounce->scattering, carried, any),
             1.0F / path.ratios.Mean() * (bounce->path.throughput * carried));
  // A camera's ray sees a light whole.
  ExpectNear(LightMet(PathWeight{}, Scattering{}, carried, any), carried);
}

// A light too large for a float adds nothing. The case is a light of 10³⁰ over
// a density of 10⁻³⁰. An infinite density, such as that of a light seen edge
// on, gives nothing either. A bounce ends the path when its throughput is too
// large, or 0.
TEST(PathThroughputTest, GivesNoLightBeyondTheFloats) {
  const PathWeight path;
  const Densities tiny = Of({1e-30F, 1e-30F, 1e-30F, 1e-30F});
  EXPECT_EQ(LightSampled(path, Spectrum(1e30F), tiny, tiny), Spectrum());
  constexpr float kInfinity = std::numeric_limits<float>::infinity();
  const Densities edge_on = Of({kInfinity, kInfinity, kInfinity, kInfinity});
  EXPECT_EQ(LightSampled(path, Spectrum(1.0F), edge_on, tiny), Spectrum());
  EXPECT_EQ(
      LightMet(path, {.before = {}, .density = tiny}, Spectrum(1.0F), edge_on),
      Spectrum());
  EXPECT_FALSE(Scatter(path, Drawn(Spectrum(1e30F), tiny)).has_value());
  EXPECT_FALSE(Scatter(path, Drawn(Spectrum(), tiny)).has_value());
}

// Russian roulette keeps the mean of the path throughput, and lets a path go on
// at most kMostSurvival of the time. The case plays it with 100000 numbers
// spread evenly over [0, 1), instead of random ones, and averages what goes on.
// It does so for three paths. One of them carries 0 at two wavelengths.
TEST(PathThroughputTest, RouletteKeepsTheMean) {
  for (const PathWeight& path : {
           PathWeight{},
           Uneven(),
           PathWeight{.throughput = Spectrum({0.01F, 0.0F, 0.02F, 0.0F}),
                      .ratios = {}},
       }) {
    constexpr int kSteps = 100000;
    std::array<double, 4> sums{};
    int survivors = 0;
    for (int step = 0; step < kSteps; ++step) {
      const base::quantity::UniformNumber uniform(
          (static_cast<float>(step) + 0.5F) / kSteps);
      const std::optional<PathWeight> survivor =
          Roulette(path, kBouncesBeforeRoulette, uniform);
      if (!survivor.has_value()) {
        continue;
      }
      ++survivors;
      for (std::size_t lane = 0; lane < 4; ++lane) {
        sums.at(lane) +=
            static_cast<double>(survivor->throughput.Lanes().at(lane)) / kSteps;
      }
    }
    EXPECT_LE(survivors, static_cast<int>(kMostSurvival * kSteps) + 1);
    for (std::size_t lane = 0; lane < 4; ++lane) {
      const auto expected =
          static_cast<double>(path.throughput.Lanes().at(lane));
      EXPECT_NEAR(sums.at(lane), expected, 1e-3 * expected + 1e-9);
    }
  }
}

// Russian roulette spares the first bounces, and ends a path that carries
// nothing. A dim path survives every bounce before kBouncesBeforeRoulette,
// unchanged. An empty path ends even for a uniform of 0.
TEST(PathThroughputTest, RouletteSparesTheFirstBouncesAndEndsTheEmpty) {
  const PathWeight dim{.throughput = Spectrum(1e-6F), .ratios = {}};
  for (BounceCount bounces; bounces < kBouncesBeforeRoulette;
       bounces += BounceCount(1)) {
    const std::optional<PathWeight> survivor =
        Roulette(dim, bounces, base::quantity::UniformNumber(0.99F));
    ASSERT_TRUE(survivor.has_value());
    EXPECT_EQ(survivor->throughput, dim.throughput);
  }
  const PathWeight empty{.throughput = Spectrum(), .ratios = {}};
  EXPECT_FALSE(
      Roulette(empty, kBouncesBeforeRoulette, base::quantity::UniformNumber())
          .has_value());
}

}  // namespace
}  // namespace umbra::render::backend::integrator
