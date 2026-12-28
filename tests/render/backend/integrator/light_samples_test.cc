// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the light samples that the bounces of a path keep in a learning
// phase (include/umbra/render/backend/integrator/light_samples.h). The tests
// check that:
// - a record keeps where its bounce was, the direction it drew, the mean
//   density of that direction, and β after the bounce;
// - the light of a sample is what the path gained after the record, over β,
//   taken as the mean of the wavelengths whose β is above 0;
// - a record whose numbers break the rules of a light sample gives none.
//
// The expected values are worked out by hand.

#include "umbra/render/backend/integrator/light_samples.h"

#include <gtest/gtest.h>

#include <array>
#include <limits>
#include <optional>

#include "umbra/base/math/direction.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/values.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/contract/pass/learning.h"
#include "umbra/render/backend/density/density.h"
#include "umbra/render/backend/density/sampled_density.h"
#include "umbra/render/backend/density/spectral_density.h"
#include "umbra/render/backend/integrator/indirect_light.h"
#include "umbra/render/backend/integrator/path_throughput.h"
#include "umbra/render/backend/spectrum/sampled_spectrum.h"

namespace umbra::render::backend::integrator {
namespace {

using base::math::World;
using spectrum::SampledSpectrum;

// A ray drawn from (1, 2, 3) toward +z, with the densities 0.5, 1, 1.5 and 2
// at the four wavelengths, which carries β = (0.5, 0.5, 0, 0.25) along.
Continuation NextRay() {
  const std::array<DirectionDensity, density::kPathWavelengths> densities = {
      DirectionDensity(0.5F), DirectionDensity(1.0F), DirectionDensity(1.5F),
      DirectionDensity(2.0F)};
  return {
      .origin = base::math::Pointf<World>(1.0F, 2.0F, 3.0F),
      .direction = base::math::Directionf<World>::FromUnit({0.0F, 0.0F, 1.0F}),
      .bounce =
          {
              .path = {.throughput = SampledSpectrum({0.5F, 0.5F, 0.0F, 0.25F}),
                       .ratios = {}},
              .scattering =
                  {
                      .before = {},
                      .density = density::SampledDensity<DirectionDensity>(
                          density::SpectralDensity<DirectionDensity>(
                              densities)),
                  },
          },
  };
}

// The record of the bounce that drew NextRay.
BounceRecord RecordOfNextRay() {
  const Continuation next = NextRay();
  return RecordOf(next.origin, next.direction.AsVector(),
                  next.bounce.scattering, next.bounce.path.throughput);
}

// The record of NextRay, which met a surface 4 m away once the path held the
// light (1, 1, 1, 1).
BounceRecord RecordAtFourMeters() {
  BounceRecord record = RecordOfNextRay();
  record.distance = base::quantity::Meters<float>(4.0F);
  record.light = SampledSpectrum(1.0F);
  return record;
}

// A record keeps the ray's start, its direction, the mean of its densities,
// and β after the bounce.
TEST(LightSamplesTest, ARecordKeepsTheRayItsDensityAndItsThroughput) {
  const BounceRecord record = RecordOfNextRay();

  EXPECT_EQ(record.position, base::math::Pointf<World>(1.0F, 2.0F, 3.0F));
  EXPECT_EQ(record.direction, base::math::Vectorf<World>(0.0F, 0.0F, 1.0F));
  EXPECT_FLOAT_EQ(record.density.Value(), 1.25F);
  EXPECT_EQ(record.throughput.Lanes(), (std::array{0.5F, 0.5F, 0.0F, 0.25F}));
}

// The path gained (2, 2, 2, 2) after the record: over β, that is 4, 4 and 8
// at the wavelengths whose β is above 0, whose mean is 16 / 3.
TEST(LightSamplesTest, TheLightIsWhatThePathGainedOverItsThroughput) {
  const std::optional<contract::pass::LightSample> sample =
      LightSampleOf(RecordAtFourMeters(), SampledSpectrum(3.0F));

  ASSERT_TRUE(sample.has_value());
  EXPECT_FLOAT_EQ(sample->light, 16.0F / 3.0F);
  EXPECT_FLOAT_EQ(sample->density, 1.25F);
  EXPECT_EQ(sample->distance, base::quantity::Meters<float>(4.0F));
  EXPECT_EQ(sample->position, base::math::Pointf<World>(1.0F, 2.0F, 3.0F));
  EXPECT_EQ(sample->direction, base::math::Vectorf<World>(0.0F, 0.0F, 1.0F));
}

// A path that gained nothing after the record keeps a sample of no light: the
// direction is known to bring none.
TEST(LightSamplesTest, APathThatGainedNothingKeepsASampleOfNoLight) {
  const std::optional<contract::pass::LightSample> sample =
      LightSampleOf(RecordAtFourMeters(), SampledSpectrum(1.0F));

  ASSERT_TRUE(sample.has_value());
  EXPECT_EQ(sample->light, 0.0F);
}

// Light from nowhere, such as a dome's, comes from infinitely far.
TEST(LightSamplesTest, LightFromNoSurfaceComesFromInfinitelyFar) {
  BounceRecord record = RecordAtFourMeters();
  record.distance =
      base::quantity::Meters<float>(std::numeric_limits<float>::infinity());

  const std::optional<contract::pass::LightSample> sample =
      LightSampleOf(record, SampledSpectrum(3.0F));

  ASSERT_TRUE(sample.has_value());
  EXPECT_EQ(sample->distance.Value(), std::numeric_limits<float>::infinity());
}

// A record gives no sample when no wavelength carries light, when its density
// is that of a delta, or when its ray met nothing at a distance above 0.
TEST(LightSamplesTest, ARecordThatBreaksTheRulesGivesNoSample) {
  BounceRecord dark = RecordAtFourMeters();
  dark.throughput = SampledSpectrum(0.0F);
  BounceRecord delta = RecordAtFourMeters();
  delta.density = DirectionDensity();
  BounceRecord touching = RecordAtFourMeters();
  touching.distance = base::quantity::Meters<float>(0.0F);

  EXPECT_FALSE(LightSampleOf(dark, SampledSpectrum(3.0F)).has_value());
  EXPECT_FALSE(LightSampleOf(delta, SampledSpectrum(3.0F)).has_value());
  EXPECT_FALSE(LightSampleOf(touching, SampledSpectrum(3.0F)).has_value());
}

}  // namespace
}  // namespace umbra::render::backend::integrator
