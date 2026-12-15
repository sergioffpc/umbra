// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the placeholder integrator's pixel (see
// include/umbra/integrator/placeholder.h): the base colors of its samples'
// hits. A miss's normal, which nothing reads, is of unit length as every
// normal is, and adds nothing to the pixel's normal.
//
// A pixel's value is right when it is the mean of its samples, each of
// weight 1, which is what filter importance sampling makes the Monte Carlo
// estimate, whether they come in one batch of passes or in several; the
// tests trace with a stand-in whose hits they choose, so the mean is known.

#include "umbra/integrator/placeholder.h"

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "umbra/camera/camera_rays.h"
#include "umbra/core/quantity.h"
#include "umbra/device/color.h"
#include "umbra/device/film_layout.h"
#include "umbra/film/accumulation.h"
#include "umbra/math/spaces.h"
#include "umbra/math/values.h"
#include "umbra/sampling/sampler.h"

namespace umbra::integrator {
namespace {

// A camera that looks down -Z through a 4×4 image.
camera::CameraModel TestCamera() {
  return {
      .resolution = {4.0F, 4.0F},
      .screen_min = {-1.0F, -1.0F},
      .screen_size = {2.0F, 2.0F},
      .near = core::Meters<float>(0.1F),
      .far = core::Meters<float>(100.0F),
  };
}

// A sampler cache, initialized.
std::vector<std::byte> SamplerCache() {
  std::vector<std::byte> cache(sampling::kSamplerCacheSize);
  sampling::InitializeSamplerCache(cache);
  return cache;
}

// +Z, the normal of the hits whose normal a test does not look at.
math::Normalf<math::World> Up() {
  return math::Normalf<math::World>::Along({0.0F, 0.0F, 1.0F});
}

// A miss is told by its distance; its normal is a placeholder, of unit
// length as every normal is, which nothing reads.
TEST(FirstHitTest, AMissHasANormalOfUnitLength) {
  const FirstHit miss;
  EXPECT_EQ(miss.distance, kNoHitDistance);
  EXPECT_FLOAT_EQ(math::Length(miss.normal.AsVector()), 1.0F);
}

// The normal var sums the normals of hits only: where every sample
// misses, it is 0, whatever a miss's normal is.
TEST(PlaceholderPixelTest, HasNoNormalWhereEveryRayMeetsNothing) {
  const camera::CameraModel camera = TestCamera();
  const std::vector<std::byte> cache = SamplerCache();
  const PixelSampling sampling{
      .camera = &camera,
      .sampler_cache = cache.data(),
      .frame = 0,
      .passes = {.first = 0, .end = 4},
  };
  const auto trace = [](const camera::CameraRay&) { return FirstHit{}; };
  EXPECT_EQ(PlaceholderPixel(sampling, 0, 0, trace).normal,
            (std::array{0.0F, 0.0F, 0.0F}));
}

// Every sample weighs 1: with hits alternating at 1 and 3 m, on red and
// blue, the depth is 2, the normals average to (0.5, 0.5, 0) and the color
// and the albedo to (0.5, 0, 0.5); every ray looks toward -Z.
TEST(PlaceholderPixelTest, IsTheMeanOfItsSamples) {
  const camera::CameraModel camera = TestCamera();
  const std::vector<std::byte> cache = SamplerCache();
  const PixelSampling sampling{
      .camera = &camera,
      .sampler_cache = cache.data(),
      .frame = 0,
      .passes = {.first = 0, .end = 4},
  };
  int traced = 0;
  float towards = 0.0F;
  const auto trace = [&traced, &towards](const camera::CameraRay& ray) {
    ++traced;
    towards = ray.direction.z();
    // Half the hits at 1, half at 3, with normals along X and then Y.
    const bool first = traced % 2 == 1;
    return FirstHit{
        .distance = core::Meters<float>(first ? 1.0F : 3.0F),
        .normal = math::Normalf<math::World>::Along(
            first ? math::Vectorf<math::World>(1.0F, 0.0F, 0.0F)
                  : math::Vectorf<math::World>(0.0F, 1.0F, 0.0F)),
        .base_color = first ? device::Color{.rgb = {1.0F, 0.0F, 0.0F}}
                            : device::Color{.rgb = {0.0F, 0.0F, 1.0F}},
    };
  };
  const film::PixelValue value = PlaceholderPixel(sampling, 1, 2, trace);
  EXPECT_EQ(traced, 4);
  EXPECT_LT(towards, 0.0F);
  EXPECT_FLOAT_EQ(value.depth.Value(), 2.0F);
  EXPECT_FLOAT_EQ(value.normal.at(0), 0.5F);
  EXPECT_FLOAT_EQ(value.normal.at(1), 0.5F);
  EXPECT_FLOAT_EQ(value.normal.at(2), 0.0F);
  EXPECT_EQ(value.color, (std::array{0.5F, 0.0F, 0.5F, 1.0F}));
  EXPECT_EQ(value.albedo, (std::array{0.5F, 0.0F, 0.5F}));
}

// A ray that meets nothing adds black: one hit on white among four samples
// is a quarter gray.
TEST(PlaceholderPixelTest, IsBlackWhereRaysMeetNothing) {
  const camera::CameraModel camera = TestCamera();
  const std::vector<std::byte> cache = SamplerCache();
  const PixelSampling sampling{
      .camera = &camera,
      .sampler_cache = cache.data(),
      .frame = 0,
      .passes = {.first = 0, .end = 4},
  };
  int traced = 0;
  const auto trace = [&traced](const camera::CameraRay&) {
    ++traced;
    return traced == 1 ? FirstHit{.distance = core::Meters<float>(1.0F),
                                  .normal = Up(),
                                  .base_color = {.rgb = {1.0F, 1.0F, 1.0F}}}
                       : FirstHit{};
  };
  const film::PixelValue value = PlaceholderPixel(sampling, 0, 0, trace);
  EXPECT_EQ(value.color, (std::array{0.25F, 0.25F, 0.25F, 1.0F}));
  EXPECT_EQ(value.albedo, (std::array{0.25F, 0.25F, 0.25F}));
}

// One ray of three meeting nothing makes the depth infinite, however the
// others hit, and a later hit does not bring it back.
TEST(PlaceholderPixelTest, IsAtNoHitWhenARayMeetsNothing) {
  const camera::CameraModel camera = TestCamera();
  const std::vector<std::byte> cache = SamplerCache();
  const PixelSampling sampling{
      .camera = &camera,
      .sampler_cache = cache.data(),
      .frame = 0,
      .passes = {.first = 0, .end = 3},
  };
  int traced = 0;
  const auto trace = [&traced](const camera::CameraRay&) {
    ++traced;
    return traced == 2 ? FirstHit{}
                       : FirstHit{
                             .distance = core::Meters<float>(1.0F),
                             .normal = Up(),
                             .base_color = {.rgb = {0.0F, 0.0F, 0.0F}},
                         };
  };
  EXPECT_EQ(PlaceholderPixel(sampling, 0, 0, trace).depth, kNoHitDistance);
}

// The RGB color of the pixel's samples over `passes` of the run's frame
// `frame`, with every ray hitting a surface whose base color is 0.5·ω + 0.5 of
// the ray's direction ω, so that each sample's color tells which ray it traced.
std::array<float, 3> ColorOver(const device::PassBatch& passes,
                               std::uint32_t frame = 0) {
  const camera::CameraModel camera = TestCamera();
  const std::vector<std::byte> cache = SamplerCache();
  const PixelSampling sampling{
      .camera = &camera,
      .sampler_cache = cache.data(),
      .frame = frame,
      .passes = passes,
  };
  const auto trace = [](const camera::CameraRay& ray) {
    return FirstHit{
        .distance = core::Meters<float>(1.0F),
        .normal = Up(),
        .base_color = {.rgb = {(0.5F * ray.direction.x()) + 0.5F,
                               (0.5F * ray.direction.y()) + 0.5F,
                               (0.5F * ray.direction.z()) + 0.5F}},
    };
  };
  const film::PixelValue value = PlaceholderPixel(sampling, 2, 1, trace);
  return {value.color.at(0), value.color.at(1), value.color.at(2)};
}

// Pass s draws sample s of the pixel's sequence, whichever batch holds it:
// the running mean of two batches, [0, 3) then [3, 8), is the mean of the
// eight samples drawn in one, up to rounding.
TEST(PlaceholderPixelTest, DrawsTheSamplesOfItsPasses) {
  const std::array<float, 3> whole = ColorOver({.first = 0, .end = 8});
  const std::array<float, 3> first = ColorOver({.first = 0, .end = 3});
  const std::array<float, 3> rest = ColorOver({.first = 3, .end = 8});
  for (std::size_t channel = 0; channel < whole.size(); ++channel) {
    const float merged = device::UpdateMean(first.at(channel), rest.at(channel),
                                            {.before = 3, .batch = 5});
    EXPECT_NEAR(merged, whole.at(channel), 1e-6F);
  }
  // A later batch draws other samples than the first.
  EXPECT_NE(ColorOver({.first = 0, .end = 1}),
            ColorOver({.first = 1, .end = 2}));
}

// Consecutive frames of a run draw other samples for the same pixel and the
// same pass.
TEST(PlaceholderPixelTest, DrawsOtherSamplesAtAnotherFrame) {
  for (const std::uint32_t pass : {0U, 1U, 7U}) {
    const device::PassBatch passes{.first = pass, .end = pass + 1};
    EXPECT_NE(ColorOver(passes, 0), ColorOver(passes, 1)) << "pass " << pass;
    EXPECT_NE(ColorOver(passes, 1), ColorOver(passes, 2)) << "pass " << pass;
  }
}

// An empty batch traces nothing and gives zeros, which device::UpdateMean
// ignores.
TEST(PlaceholderPixelTest, TracesNothingForAnEmptyBatch) {
  const camera::CameraModel camera = TestCamera();
  const std::vector<std::byte> cache = SamplerCache();
  const PixelSampling sampling{
      .camera = &camera,
      .sampler_cache = cache.data(),
      .frame = 0,
      .passes = {.first = 4, .end = 4},
  };
  int traced = 0;
  const auto trace = [&traced](const camera::CameraRay&) {
    ++traced;
    return FirstHit{
        .distance = core::Meters<float>(2.0F),
        .normal = Up(),
        .base_color = {.rgb = {0.0F, 0.0F, 0.0F}},
    };
  };
  EXPECT_EQ(PlaceholderPixel(sampling, 3, 3, trace).depth,
            core::Meters<float>());
  EXPECT_EQ(traced, 0);
}

}  // namespace
}  // namespace umbra::integrator
