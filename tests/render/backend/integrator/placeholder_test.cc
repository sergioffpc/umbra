// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the placeholder integrator's pixel (see
// include/umbra/render/backend/integrator/placeholder.h). The pixel's color is
// the base colors of its samples' hits, each seen at the wavelengths of its
// path. A miss's normal has unit length, as every normal has. Nothing reads it,
// and it adds nothing to the pixel's normal.
//
// A pixel's value is right when it is the mean of its samples, each of
// weight 1. Filter importance sampling makes the Monte Carlo estimate that
// mean. The samples may come in one batch or in several. The tests trace
// with a stand-in whose hits they choose, so the mean is known.
//
// A color is known only in the limit, since each sample sees it at four
// wavelengths. ConvergesToTheBaseColor says how far from the color N
// samples may lie.

#include "umbra/render/backend/integrator/placeholder.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "spectral_noise.h"
#include "umbra/base/colorimetry/color.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/values.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/render/backend/camera/camera_rays.h"
#include "umbra/render/backend/pixel/accumulation.h"
#include "umbra/render/backend/sampler/sampler.h"
#include "umbra/render/backend/spectrum/spectral_tables.h"
#include "umbra/render/backend/spectrum/uplift.h"

namespace umbra::render::backend::integrator {
namespace {

// The batch of the passes from `first` up to, and not including, `end`.
contract::film::PassBatch Passes(std::uint32_t first, std::uint32_t end) {
  return {.first = base::quantity::PassIndex(first),
          .end = base::quantity::PassIndex(end)};
}

// A camera that looks down −Z through an image of 4 × 4 pixels.
camera::CameraModel TestCamera() {
  return {
      .resolution = {4.0F, 4.0F},
      .screen_min = {-1.0F, -1.0F},
      .screen_size = {2.0F, 2.0F},
      .near = base::quantity::Meters<float>(0.1F),
      .far = base::quantity::Meters<float>(100.0F),
  };
}

// A sampler cache, initialized (see
// include/umbra/render/backend/sampler/sampler.h).
std::vector<std::byte> SamplerCache() {
  std::vector<std::byte> cache(sampler::kSamplerCacheSize);
  sampler::InitializeSamplerCache(cache);
  return cache;
}

// The spectral tables, initialized once for every test.
const spectrum::SpectralTables& Tables() {
  static const std::vector<spectrum::SpectralTables> tables = [] {
    std::vector<spectrum::SpectralTables> made(1);
    spectrum::InitializeSpectralTables(made.front());
    return made;
  }();
  return tables.front();
}

// +Z, the normal of the hits whose normal a test does not look at.
base::math::Normalf<base::math::World> Up() {
  return base::math::Normalf<base::math::World>::Along({0.0F, 0.0F, 1.0F});
}

// A miss is told by its distance, kNoHitDistance. Its normal is a
// placeholder that nothing reads. The normal has unit length, as every
// normal has.
TEST(FirstHitTest, AMissHasANormalOfUnitLength) {
  const FirstHit miss;
  EXPECT_EQ(miss.distance, kNoHitDistance);
  EXPECT_FLOAT_EQ(base::math::Length(miss.normal.AsVector()), 1.0F);
}

// The normal render var sums the normals of hits only. Where every sample
// of four misses, the normal is 0, whatever a miss's normal is.
TEST(PlaceholderPixelTest, HasNoNormalWhereEveryRayMeetsNothing) {
  const camera::CameraModel camera = TestCamera();
  const std::vector<std::byte> cache = SamplerCache();
  const PixelSampling sampling{
      .camera = &camera,
      .sampler_cache = cache.data(),
      .spectral_tables = &Tables(),
      .frame = base::quantity::FrameIndex(0),
      .passes = Passes(0, 4),
  };
  const auto trace = [](const camera::CameraRay&) { return FirstHit{}; };
  EXPECT_EQ(PlaceholderPixel(sampling, 0, 0, trace).Mean().normal,
            base::math::Vectorf<base::math::World>());
}

// A pixel is the mean of its samples, each of weight 1. Four hits alternate
// at 1 m and 3 m, on red and blue. So the depth is 2 m, the normals average
// to (0.5, 0.5, 0), and the albedo to (0.5, 0, 0.5). Every ray looks toward
// −Z.
TEST(PlaceholderPixelTest, IsTheMeanOfItsSamples) {
  const camera::CameraModel camera = TestCamera();
  const std::vector<std::byte> cache = SamplerCache();
  const PixelSampling sampling{
      .camera = &camera,
      .sampler_cache = cache.data(),
      .spectral_tables = &Tables(),
      .frame = base::quantity::FrameIndex(0),
      .passes = Passes(0, 4),
  };
  int traced = 0;
  float towards = 0.0F;
  const auto trace = [&traced, &towards](const camera::CameraRay& ray) {
    ++traced;
    towards = ray.direction.z();
    // Half the hits lie at 1 m and half at 3 m, with normals along X and
    // then Y.
    const bool first = traced % 2 == 1;
    return FirstHit{
        .distance = base::quantity::Meters<float>(first ? 1.0F : 3.0F),
        .normal = base::math::Normalf<base::math::World>::Along(
            first ? base::math::Vectorf<base::math::World>(1.0F, 0.0F, 0.0F)
                  : base::math::Vectorf<base::math::World>(0.0F, 1.0F, 0.0F)),
        .base_color = first
                          ? base::colorimetry::Color{.rgb = {1.0F, 0.0F, 0.0F}}
                          : base::colorimetry::Color{.rgb = {0.0F, 0.0F, 1.0F}},
    };
  };
  const pixel::PixelValue value =
      PlaceholderPixel(sampling, 1, 2, trace).Mean();
  EXPECT_EQ(traced, 4);
  EXPECT_LT(towards, 0.0F);
  EXPECT_FLOAT_EQ(value.depth.Value(), 2.0F);
  EXPECT_FLOAT_EQ(value.normal.x(), 0.5F);
  EXPECT_FLOAT_EQ(value.normal.y(), 0.5F);
  EXPECT_FLOAT_EQ(value.normal.z(), 0.0F);
  EXPECT_EQ(value.alpha, 1.0F);
  EXPECT_EQ(value.albedo.rgb, (std::array{0.5F, 0.0F, 0.5F}));
}

// A ray that meets nothing adds black. Of four samples, only the first
// meets white. The pixel holds a quarter of the light that sample sees
// alone, and an albedo of a quarter gray.
TEST(PlaceholderPixelTest, IsBlackWhereRaysMeetNothing) {
  const camera::CameraModel camera = TestCamera();
  const std::vector<std::byte> cache = SamplerCache();
  const PixelSampling sampling{
      .camera = &camera,
      .sampler_cache = cache.data(),
      .spectral_tables = &Tables(),
      .frame = base::quantity::FrameIndex(0),
      .passes = Passes(0, 4),
  };
  PixelSampling first_alone = sampling;
  first_alone.passes = Passes(0, 1);
  int traced = 0;
  const auto trace = [&traced](const camera::CameraRay&) {
    ++traced;
    return traced == 1
               ? FirstHit{.distance = base::quantity::Meters<float>(1.0F),
                          .normal = Up(),
                          .base_color = {.rgb = {1.0F, 1.0F, 1.0F}}}
               : FirstHit{};
  };
  const pixel::PixelValue value =
      PlaceholderPixel(sampling, 0, 0, trace).Mean();
  traced = 0;
  const pixel::PixelValue alone =
      PlaceholderPixel(first_alone, 0, 0, trace).Mean();
  for (std::size_t channel = 0; channel < 3; ++channel) {
    EXPECT_FLOAT_EQ(value.color.xyz.at(channel),
                    0.25F * alone.color.xyz.at(channel));
    EXPECT_GT(alone.color.xyz.at(channel), 0.0F);
  }
  EXPECT_EQ(value.alpha, 1.0F);
  EXPECT_EQ(value.albedo.rgb, (std::array{0.25F, 0.25F, 0.25F}));
}

// One ray that meets nothing makes the depth kNoHitDistance, however the
// other rays hit. The second ray of three misses, and the third hit does
// not bring the depth back.
TEST(PlaceholderPixelTest, IsAtNoHitWhenARayMeetsNothing) {
  const camera::CameraModel camera = TestCamera();
  const std::vector<std::byte> cache = SamplerCache();
  const PixelSampling sampling{
      .camera = &camera,
      .sampler_cache = cache.data(),
      .spectral_tables = &Tables(),
      .frame = base::quantity::FrameIndex(0),
      .passes = Passes(0, 3),
  };
  int traced = 0;
  const auto trace = [&traced](const camera::CameraRay&) {
    ++traced;
    return traced == 2 ? FirstHit{}
                       : FirstHit{
                             .distance = base::quantity::Meters<float>(1.0F),
                             .normal = Up(),
                             .base_color = {.rgb = {0.0F, 0.0F, 0.0F}},
                         };
  };
  EXPECT_EQ(PlaceholderPixel(sampling, 0, 0, trace).Mean().depth,
            kNoHitDistance);
}

// A pixel whose every ray meets one color converges to that color. The
// mean of 1024 samples lies near the color's XYZ, within the samples' noise
// and the uplift's error (tests/render/backend/integrator/spectral_noise.h).
// The cases are five reflectances and two illuminants.
TEST(PlaceholderPixelTest, ConvergesToTheBaseColor) {
  struct Case {
    base::colorimetry::Color color;
    spectrum::SpectralKind kind = spectrum::SpectralKind::kReflectance;
  };
  using enum spectrum::SpectralKind;
  const std::array<Case, 7> cases = {
      {
          {.color = {.rgb = {1.0F, 1.0F, 1.0F}}, .kind = kReflectance},
          {.color = {.rgb = {0.18F, 0.18F, 0.18F}}, .kind = kReflectance},
          {.color = {.rgb = {0.6F, 0.15F, 0.1F}}, .kind = kReflectance},
          {.color = {.rgb = {0.2F, 0.6F, 0.15F}}, .kind = kReflectance},
          {.color = {.rgb = {0.1F, 0.2F, 0.6F}}, .kind = kReflectance},
          {.color = {.rgb = {1.0F, 1.0F, 1.0F}}, .kind = kIlluminant},
          {.color = {.rgb = {12.0F, 8.0F, 5.0F}}, .kind = kIlluminant},
      },
  };
  constexpr std::uint32_t kSamples = 1024;
  const camera::CameraModel camera = TestCamera();
  const std::vector<std::byte> cache = SamplerCache();
  const PixelSampling sampling{
      .camera = &camera,
      .sampler_cache = cache.data(),
      .spectral_tables = &Tables(),
      .frame = base::quantity::FrameIndex(0),
      .passes = Passes(0, kSamples),
  };
  for (const Case& test : cases) {
    const auto trace = [&test](const camera::CameraRay&) {
      return FirstHit{
          .distance = base::quantity::Meters<float>(1.0F),
          .normal = Up(),
          .base_color = test.color,
          .kind = test.kind,
      };
    };
    const pixel::PixelValue value =
        PlaceholderPixel(sampling, 1, 1, trace).Mean();
    const testing::SpectralNoise noise =
        testing::NoiseOf(test.color, test.kind);
    const auto largest = static_cast<double>(std::ranges::max(test.color.rgb));
    for (std::size_t channel = 0; channel < 3; ++channel) {
      EXPECT_GT(noise.deviations.at(channel), 0.0);
      EXPECT_NEAR(value.color.xyz.at(channel), noise.limit.xyz.at(channel),
                  testing::ToleranceOf(noise, channel, largest, kSamples))
          << "channel " << channel << " of " << test.color.rgb.at(0) << ", "
          << test.color.rgb.at(1) << ", " << test.color.rgb.at(2);
    }
  }
}

// The light, in XYZ, of the pixel's samples over `passes` of the run's
// frame `frame`. Every ray hits a surface of base color 0.5·ω + 0.5, with ω
// the ray's direction. So each sample's color tells which ray it traced.
std::array<float, 3> ColorOver(const contract::film::PassBatch& passes,
                               std::uint32_t frame = 0) {
  const camera::CameraModel camera = TestCamera();
  const std::vector<std::byte> cache = SamplerCache();
  const PixelSampling sampling{
      .camera = &camera,
      .sampler_cache = cache.data(),
      .spectral_tables = &Tables(),
      .frame = base::quantity::FrameIndex(frame),
      .passes = passes,
  };
  const auto trace = [](const camera::CameraRay& ray) {
    return FirstHit{
        .distance = base::quantity::Meters<float>(1.0F),
        .normal = Up(),
        .base_color = {.rgb = {(0.5F * ray.direction.x()) + 0.5F,
                               (0.5F * ray.direction.y()) + 0.5F,
                               (0.5F * ray.direction.z()) + 0.5F}},
    };
  };
  const pixel::PixelValue value =
      PlaceholderPixel(sampling, 2, 1, trace).Mean();
  return value.color.xyz;
}

// Pass s draws sample s of the pixel's sequence, whichever batch holds it.
// The running mean of two batches, [0, 3) then [3, 8), is the mean of the
// eight samples drawn in one batch, up to rounding.
TEST(PlaceholderPixelTest, DrawsTheSamplesOfItsPasses) {
  const std::array<float, 3> whole = ColorOver(Passes(0, 8));
  const std::array<float, 3> first = ColorOver(Passes(0, 3));
  const std::array<float, 3> rest = ColorOver(Passes(3, 8));
  for (std::size_t channel = 0; channel < whole.size(); ++channel) {
    const float merged =
        contract::film::UpdateMean(first.at(channel), rest.at(channel),
                                   {.before = base::quantity::SampleCount(3),
                                    .batch = base::quantity::SampleCount(5)});
    EXPECT_NEAR(merged, whole.at(channel), 1e-6F);
  }
  // A later batch draws other samples than the first.
  EXPECT_NE(ColorOver(Passes(0, 1)), ColorOver(Passes(1, 2)));
}

// Consecutive frames of a run draw other samples for the same pixel and the
// same pass. The case checks passes 0, 1 and 7 at frames 0, 1 and 2.
TEST(PlaceholderPixelTest, DrawsOtherSamplesAtAnotherFrame) {
  for (const std::uint32_t pass : {0U, 1U, 7U}) {
    const contract::film::PassBatch passes = Passes(pass, pass + 1);
    EXPECT_NE(ColorOver(passes, 0), ColorOver(passes, 1)) << "pass " << pass;
    EXPECT_NE(ColorOver(passes, 1), ColorOver(passes, 2)) << "pass " << pass;
  }
}

// An empty batch traces nothing and gives zeros. contract::film::UpdateMean
// ignores a batch of no passes. The case is the batch [4, 4).
TEST(PlaceholderPixelTest, TracesNothingForAnEmptyBatch) {
  const camera::CameraModel camera = TestCamera();
  const std::vector<std::byte> cache = SamplerCache();
  const PixelSampling sampling{
      .camera = &camera,
      .sampler_cache = cache.data(),
      .spectral_tables = &Tables(),
      .frame = base::quantity::FrameIndex(0),
      .passes = Passes(4, 4),
  };
  int traced = 0;
  const auto trace = [&traced](const camera::CameraRay&) {
    ++traced;
    return FirstHit{
        .distance = base::quantity::Meters<float>(2.0F),
        .normal = Up(),
        .base_color = {.rgb = {0.0F, 0.0F, 0.0F}},
    };
  };
  EXPECT_EQ(PlaceholderPixel(sampling, 3, 3, trace).Mean().depth,
            base::quantity::Meters<float>());
  EXPECT_EQ(traced, 0);
}

}  // namespace
}  // namespace umbra::render::backend::integrator
